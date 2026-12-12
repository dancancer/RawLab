#!/usr/bin/env python3
"""Export optimized FP16 Core ML & ONNX candidate models for RawLab AI Denoise.

Supports:
  - dualdn_320 / dualdn_256 : DualDn Big (RAW + RGB) with algebraically exact
                              NCHW BiasFree_LayerNorm + split-channel GDFN + FP16.
  - restormer_320           : Restormer real-sRGB v1.0 with same NCHW + split GDFN + FP16.
  - ansel_480               : Ansel MSUNet Large (GPL-3.0), unified Bayer (bin=4, 120x120)
                              & X-Trans (bin=6, 80x80) coarse + 480x480 fine (core=384, halo=48).
  - nafnet_w32_512 / _320   : Megvii NAFNet-SIDD-width32 (MIT), pure-NCHW FP16.
  - nafnet_w64_512          : Megvii NAFNet-SIDD-width64 (MIT), pure-NCHW FP16.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import sys
import tempfile
import time

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from export import RawHead, RgbHead, load_model as load_dualdn_model, sha256
from export_restormer import load_model as load_restormer_model


# ---------------------------------------------------------------------------
# Algebraically exact graph rewrites for Restormer / DualDn
# ---------------------------------------------------------------------------

class FastBiasFreeLN(nn.Module):
    """Pure-NCHW BiasFree LayerNorm: exact match to Restormer BiasFree_LayerNorm.

    NOTE: Restormer's BiasFree_LayerNorm computes var(-1, unbiased=False) and
    divides x (NOT x - mu) by sqrt(var + 1e-5) * weight.
    """

    def __init__(self, orig_ln: nn.Module) -> None:
        super().__init__()
        weight = orig_ln.body.weight.detach().view(1, -1, 1, 1)
        self.register_buffer("weight", weight)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        mu = x.mean(dim=1, keepdim=True)
        diff = x - mu
        var = (diff * diff).mean(dim=1, keepdim=True)
        return x * torch.rsqrt(var + 1e-5) * self.weight


class FastGDFN(nn.Module):
    """Split-channel GDFN: halves peak activation tensor size (680ch -> 2x340ch)."""

    def __init__(self, orig_ffn: nn.Module) -> None:
        super().__init__()
        w_in = orig_ffn.project_in.weight.detach()
        h = w_in.shape[0] // 2
        self.p1 = nn.Conv2d(w_in.shape[1], h, 1, bias=False)
        self.p2 = nn.Conv2d(w_in.shape[1], h, 1, bias=False)
        self.p1.weight.data.copy_(w_in[:h])
        self.p2.weight.data.copy_(w_in[h:])

        w_dw = orig_ffn.dwconv.weight.detach()
        self.dw1 = nn.Conv2d(h, h, 3, padding=1, groups=h, bias=False)
        self.dw2 = nn.Conv2d(h, h, 3, padding=1, groups=h, bias=False)
        self.dw1.weight.data.copy_(w_dw[:h])
        self.dw2.weight.data.copy_(w_dw[h:])

        self.project_out = orig_ffn.project_out

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        x1 = F.gelu(self.dw1(self.p1(x)))
        x2 = self.dw2(self.p2(x))
        return self.project_out(x1 * x2)


def patch_restormer_inplace(module: nn.Module) -> None:
    for name, child in list(module.named_children()):
        cls_name = child.__class__.__name__
        if cls_name == "LayerNorm":
            setattr(module, name, FastBiasFreeLN(child))
        elif cls_name == "FeedForward":
            setattr(module, name, FastGDFN(child))
        else:
            patch_restormer_inplace(child)


# ---------------------------------------------------------------------------
# Official Megvii NAFNet architecture (MIT License, pure-NCHW for CoreML/ORT)
# ---------------------------------------------------------------------------

class LayerNorm2d(nn.Module):
    def __init__(self, channels: int, eps: float = 1e-6) -> None:
        super().__init__()
        self.register_parameter("weight", nn.Parameter(torch.ones(channels)))
        self.register_parameter("bias", nn.Parameter(torch.zeros(channels)))
        self.eps = eps

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        mu = x.mean(dim=1, keepdim=True)
        diff = x - mu
        var = (diff * diff).mean(dim=1, keepdim=True)
        return (
            diff * torch.rsqrt(var + self.eps) * self.weight.view(1, -1, 1, 1)
            + self.bias.view(1, -1, 1, 1)
        )


class SimpleGate(nn.Module):
    def forward(self, x: torch.Tensor) -> torch.Tensor:
        x1, x2 = x.chunk(2, dim=1)
        return x1 * x2


class NAFBlock(nn.Module):
    def __init__(self, c: int, dw_expand: int = 2, ffn_expand: int = 2) -> None:
        super().__init__()
        dw_channel = c * dw_expand
        self.conv1 = nn.Conv2d(c, dw_channel, 1, padding=0, stride=1, groups=1, bias=True)
        self.conv2 = nn.Conv2d(dw_channel, dw_channel, 3, padding=1, stride=1, groups=dw_channel, bias=True)
        self.conv3 = nn.Conv2d(dw_channel // 2, c, 1, padding=0, stride=1, groups=1, bias=True)
        self.sca = nn.Sequential(
            nn.AdaptiveAvgPool2d(1),
            nn.Conv2d(dw_channel // 2, dw_channel // 2, 1, padding=0, stride=1, groups=1, bias=True),
        )
        self.sg = SimpleGate()
        ffn_channel = ffn_expand * c
        self.conv4 = nn.Conv2d(c, ffn_channel, 1, padding=0, stride=1, groups=1, bias=True)
        self.conv5 = nn.Conv2d(ffn_channel // 2, c, 1, padding=0, stride=1, groups=1, bias=True)
        self.norm1 = LayerNorm2d(c)
        self.norm2 = LayerNorm2d(c)
        self.beta = nn.Parameter(torch.zeros((1, c, 1, 1)))
        self.gamma = nn.Parameter(torch.zeros((1, c, 1, 1)))

    def forward(self, inp: torch.Tensor) -> torch.Tensor:
        x = self.norm1(inp)
        x = self.conv2(self.conv1(x))
        x = self.sg(x)
        x = x * self.sca(x)
        x = self.conv3(x)
        y = inp + x * self.beta

        x = self.conv4(self.norm2(y))
        x = self.sg(x)
        x = self.conv5(x)
        return y + x * self.gamma


class NAFNet(nn.Module):
    def __init__(
        self,
        img_channel: int = 3,
        width: int = 32,
        middle_blk_num: int = 12,
        enc_blk_nums: tuple[int, ...] = (2, 2, 4, 8),
        dec_blk_nums: tuple[int, ...] = (2, 2, 2, 2),
    ) -> None:
        super().__init__()
        self.intro = nn.Conv2d(img_channel, width, 3, padding=1, stride=1, groups=1, bias=True)
        self.ending = nn.Conv2d(width, img_channel, 3, padding=1, stride=1, groups=1, bias=True)
        self.encoders = nn.ModuleList()
        self.decoders = nn.ModuleList()
        self.ups = nn.ModuleList()
        self.downs = nn.ModuleList()

        chan = width
        for num in enc_blk_nums:
            self.encoders.append(nn.Sequential(*[NAFBlock(chan) for _ in range(num)]))
            self.downs.append(nn.Conv2d(chan, 2 * chan, 2, 2))
            chan *= 2

        self.middle_blks = nn.Sequential(*[NAFBlock(chan) for _ in range(middle_blk_num)])

        for num in dec_blk_nums:
            self.ups.append(
                nn.Sequential(
                    nn.Conv2d(chan, chan * 2, 1, bias=False),
                    nn.PixelShuffle(2),
                )
            )
            chan //= 2
            self.decoders.append(nn.Sequential(*[NAFBlock(chan) for _ in range(num)]))

    def forward(self, inp: torch.Tensor) -> torch.Tensor:
        x = self.intro(inp)
        encs = []
        for encoder, down in zip(self.encoders, self.downs):
            x = encoder(x)
            encs.append(x)
            x = down(x)
        x = self.middle_blks(x)
        for decoder, up, enc_skip in zip(self.decoders, self.ups, encs[::-1]):
            x = up(x) + enc_skip
            x = decoder(x)
        return self.ending(x) + inp


def load_nafnet_model(weights_path: Path, width: int) -> NAFNet:
    model = NAFNet(
        img_channel=3,
        width=width,
        middle_blk_num=12,
        enc_blk_nums=(2, 2, 4, 8),
        dec_blk_nums=(2, 2, 2, 2),
    ).eval()
    ckpt = torch.load(weights_path, map_location="cpu", weights_only=True)
    state = ckpt["params"] if isinstance(ckpt, dict) and "params" in ckpt else ckpt
    model.load_state_dict(state, strict=True)
    return model


# ---------------------------------------------------------------------------
# Export & Parity Helpers
# ---------------------------------------------------------------------------

def dir_files_manifest(directory: Path) -> dict:
    files = []
    for path in sorted(directory.rglob("*")):
        if path.is_file():
            files.append({
                "path": path.relative_to(directory).as_posix(),
                "sha256": sha256(path),
                "bytes": path.stat().st_size,
            })
    return {
        "directory": directory.name,
        "total_bytes": sum(f["bytes"] for f in files),
        "files": files,
    }


def check_parity(actual: np.ndarray, expected: np.ndarray, label: str, max_gate: float, mean_gate: float) -> dict:
    if not np.isfinite(actual).all():
        raise ValueError(f"Non-finite values in {label}")
    diff = np.abs(actual - expected)
    res = {"max_abs": float(diff.max()), "mean_abs": float(diff.mean())}
    if res["max_abs"] > max_gate or res["mean_abs"] > mean_gate:
        raise ValueError(f"Parity gate failed for {label}: {res} (gates: max<={max_gate}, mean<={mean_gate})")
    return res


def export_one_graph(
    name: str,
    model: nn.Module,
    inputs: tuple[torch.Tensor, ...],
    second_inputs: tuple[torch.Tensor, ...],
    input_names: list[str],
    output_name: str,
    out_dir: Path,
    *,
    export_onnx: bool = True,
    max_gate: float = 5e-3,
    mean_gate: float = 5e-4,
    coreml_compute_units: str = "CPU_AND_GPU",
    precision: str = "float16",
) -> dict:
    import coremltools as ct

    started = time.monotonic()
    with torch.inference_mode():
        traced = torch.jit.trace(model.eval(), inputs, check_trace=False)

    ct_prec = ct.precision.FLOAT32 if precision == "float32" else ct.precision.FLOAT16
    ml = ct.convert(
        traced,
        convert_to="mlprogram",
        minimum_deployment_target=ct.target.macOS14,
        inputs=[
            ct.TensorType(name=n, shape=tuple(t.shape), dtype=np.float32)
            for n, t in zip(input_names, inputs)
        ],
        outputs=[ct.TensorType(name=output_name, dtype=np.float32)],
        compute_precision=ct_prec,
        compute_units=getattr(ct.ComputeUnit, coreml_compute_units),
    )
    mlmodelc_dest = out_dir / f"{name}.mlmodelc"
    if mlmodelc_dest.exists():
        shutil.rmtree(mlmodelc_dest)
    shutil.copytree(ml.get_compiled_model_path(), mlmodelc_dest)

    checks = []
    for idx, variant in enumerate((inputs, second_inputs)):
        with torch.inference_mode():
            expected = model(*variant).numpy()
        feed = {n: t.numpy() for n, t in zip(input_names, variant)}
        actual = ml.predict(feed)[output_name]
        checks.append(check_parity(actual, expected, f"{name}/coreml/{idx}", max_gate, mean_gate))
    del ml

    record = {
        "name": name,
        "inputs": [{"name": n, "shape": list(t.shape)} for n, t in zip(input_names, inputs)],
        "output": {"name": output_name, "shape": list(expected.shape)},
        "coreml_fp16": {**dir_files_manifest(mlmodelc_dest), "parity": checks},
        "seconds": round(time.monotonic() - started, 2),
    }

    if export_onnx:
        import onnx
        import onnxruntime as ort
        onnx_path = out_dir / f"{name}.onnx"
        with torch.inference_mode():
            torch.onnx.export(
                model.eval(),
                inputs,
                str(onnx_path),
                input_names=input_names,
                output_names=[output_name],
                opset_version=17,
                do_constant_folding=True,
                dynamo=False,
            )
        onnx.checker.check_model(str(onnx_path))
        sess = ort.InferenceSession(str(onnx_path), providers=["CPUExecutionProvider"])
        onnx_checks = []
        for idx, variant in enumerate((inputs, second_inputs)):
            with torch.inference_mode():
                expected_ort = model(*variant).numpy()
            feed = {n: t.numpy() for n, t in zip(input_names, variant)}
            actual_ort = sess.run([output_name], feed)[0]
            onnx_checks.append(check_parity(actual_ort, expected_ort, f"{name}/onnx/{idx}", 2e-4, 2e-5))
        del sess
        record["onnx_fp32"] = {
            "file": onnx_path.name,
            "sha256": sha256(onnx_path),
            "bytes": onnx_path.stat().st_size,
            "parity": onnx_checks,
        }

    print(json.dumps({"exported": name, "seconds": record["seconds"], "coreml_parity": checks}), flush=True)
    return record


# ---------------------------------------------------------------------------
# Target Builders
# ---------------------------------------------------------------------------

def export_dualdn_opt(size: int, out_root: Path, dualdn_src: Path, dualdn_weights: Path, export_onnx: bool) -> None:
    dest = out_root / f"dualdn_opt_fp16_{size}"
    if dest.exists():
        shutil.rmtree(dest)
    model, _ = load_dualdn_model(dualdn_src, dualdn_weights)
    raw_head = RawHead(model).eval()
    rgb_head = RgbHead(model).eval()

    # Verify exact FP32 rewrite equivalence before patching
    g = torch.Generator().manual_seed(20261212)
    x_raw_chk = torch.rand((1, 4, 128, 128), generator=g) * 0.8 + 0.01
    k_chk, b_chk = torch.tensor([1.824e-3]), torch.tensor([5.15e-6])
    x_skip_chk = torch.rand((1, 3, 128, 128), generator=g) * 0.8 + 0.05
    x_noise_chk = torch.rand((1, 3, 128, 128), generator=g) * 0.1
    with torch.inference_mode():
        ref_raw = raw_head(x_raw_chk, k_chk, b_chk).numpy()
        ref_rgb = rgb_head(x_skip_chk, x_noise_chk).numpy()

    patch_restormer_inplace(raw_head)
    patch_restormer_inplace(rgb_head)

    with torch.inference_mode():
        check_parity(raw_head(x_raw_chk, k_chk, b_chk).numpy(), ref_raw, "dualdn_raw_rewrite_fp32", 1e-5, 1e-6)
        check_parity(rgb_head(x_skip_chk, x_noise_chk).numpy(), ref_rgb, "dualdn_rgb_rewrite_fp32", 1e-5, 1e-6)

    with tempfile.TemporaryDirectory(prefix=f".dualdn-opt-{size}-", dir=out_root) as td:
        tmp = Path(td)
        x_raw = torch.rand((1, 4, size, size), generator=g) * 0.9 + 0.01
        x_skip = torch.rand((1, 3, size, size), generator=g) * 0.9 + 0.02
        x_noise = torch.rand((1, 3, size, size), generator=g) * 0.15
        graphs = {}
        graphs["raw"] = export_one_graph(
            "raw", raw_head, (x_raw, k_chk, b_chk), (x_raw * 0.01, k_chk * 0.01, b_chk * 0.001),
            ["packed_raw", "k", "b"], "denoised_packed", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4,
        )
        graphs["rgb"] = export_one_graph(
            "rgb", rgb_head, (x_skip, x_noise), (x_skip * 0.23, x_noise * 0.1),
            ["skip_rgb", "noise_rgb"], "denoised_rgb", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4,
        )
        manifest = {
            "protocol": f"rawlab-dualdn-opt-fp16-{size}",
            "tile_size": size,
            "raw_halo": 32,
            "rgb_halo": 32,
            "precision": "float16",
            "license": "CC BY-NC 4.0 (DualDn upstream)",
            "graphs": graphs,
        }
        (tmp / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        shutil.move(str(tmp), dest)


def export_restormer_opt(size: int, out_root: Path, restormer_src: Path, restormer_weights: Path, export_onnx: bool) -> None:
    dest = out_root / f"restormer_opt_fp16_{size}"
    if dest.exists():
        shutil.rmtree(dest)
    model = load_restormer_model(restormer_src, restormer_weights)
    g = torch.Generator().manual_seed(20261213)
    x_chk = torch.rand((1, 3, 128, 128), generator=g) * 0.6 + 0.1
    with torch.inference_mode():
        ref = model(x_chk).numpy()
    patch_restormer_inplace(model)
    with torch.inference_mode():
        check_parity(model(x_chk).numpy(), ref, "restormer_rewrite_fp32", 1e-5, 1e-6)

    with tempfile.TemporaryDirectory(prefix=f".restormer-opt-{size}-", dir=out_root) as td:
        tmp = Path(td)
        x = torch.rand((1, 3, size, size), generator=g) * 0.6 + 0.1
        graph = export_one_graph(
            "blind_rgb", model, (x,), (x * 0.15,),
            ["encoded_rgb"], "denoised_rgb", tmp,
            export_onnx=export_onnx, max_gate=3e-3, mean_gate=3e-4,
        )
        manifest = {
            "protocol": f"rawlab-restormer-opt-fp16-{size}",
            "tile_size": size,
            "halo": 32,
            "precision": "float16",
            "license": "Academic Public License (Restormer v1.0)",
            "graphs": {"blind_rgb": graph},
        }
        (tmp / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        shutil.move(str(tmp), dest)


def export_ansel_msunet(out_root: Path, ansel_src: Path, ansel_weights: Path, export_onnx: bool) -> None:
    dest = out_root / "ansel_msunet_large_fp16_480"
    if dest.exists():
        shutil.rmtree(dest)
    if str(ansel_src) not in sys.path:
        sys.path.insert(0, str(ansel_src))
    from ansel_denoise.export import load_model_from_anselnn

    model, cfg = load_model_from_anselnn(ansel_weights)
    g = torch.Generator().manual_seed(20261214)
    with tempfile.TemporaryDirectory(prefix=".ansel-opt-480-", dir=out_root) as td:
        tmp = Path(td)
        x_cb = torch.cat([
            torch.rand((1, 3, 120, 120), generator=g) * 0.5 + 0.01,
            torch.rand((1, 3, 120, 120), generator=g) * 0.04 + 0.002,
        ], dim=1)
        x_cx = torch.cat([
            torch.rand((1, 3, 80, 80), generator=g) * 0.5 + 0.01,
            torch.rand((1, 3, 80, 80), generator=g) * 0.04 + 0.002,
        ], dim=1)
        x_fine = torch.cat([
            torch.rand((1, 1, 480, 480), generator=g) * 0.5 + 0.01,
            torch.rand((1, 1, 480, 480), generator=g) * 0.04 + 0.002,
            torch.rand((1, 3, 480, 480), generator=g) * 0.5 + 0.01,
            torch.rand((1, 3, 480, 480), generator=g),
        ], dim=1)
        graphs = {}
        graphs["coarse_bayer"] = export_one_graph(
            "coarse_bayer", model.coarse.eval(), (x_cb,), (x_cb * 0.2,),
            ["coarse_input"], "coarse_rgb", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4, coreml_compute_units="CPU_AND_GPU",
        )
        graphs["coarse_xtrans"] = export_one_graph(
            "coarse_xtrans", model.coarse.eval(), (x_cx,), (x_cx * 0.2,),
            ["coarse_input"], "coarse_rgb", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4, coreml_compute_units="CPU_AND_GPU",
        )
        graphs["fine"] = export_one_graph(
            "fine", model.fine.eval(), (x_fine,), (x_fine * 0.2,),
            ["fine_input"], "denoised_mosaic", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4, coreml_compute_units="CPU_AND_GPU",
        )
        manifest = {
            "protocol": "rawlab-ansel-msunet-large-fp16-480",
            "tile_size": 480,
            "halo": 48,
            "core": 384,
            "bayer_bin": 4,
            "xtrans_bin": 6,
            "precision": "float16",
            "license": "GPL-3.0",
            "ansel_cfg": cfg,
            "graphs": graphs,
        }
        (tmp / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        shutil.move(str(tmp), dest)


def export_nafnet_opt(width: int, size: int, out_root: Path, weights_path: Path, export_onnx: bool) -> None:
    dest = out_root / f"nafnet_sidd_w{width}_fp16_{size}"
    if dest.exists():
        shutil.rmtree(dest)
    model = load_nafnet_model(weights_path, width=width)
    # Realistic noisy image (smooth gradient + high-contrast box + Gaussian noise)
    # so wide models (width=64) stay in-distribution and do not saturate FP16 LayerNorm variance.
    yy, xx = np.meshgrid(np.linspace(0.0, 1.0, size, dtype=np.float32),
                         np.linspace(0.0, 1.0, size, dtype=np.float32), indexing="ij")
    clean = np.stack([0.2 + 0.4 * xx, 0.3 + 0.3 * yy, 0.25 + 0.25 * (xx + yy) * 0.5], axis=0)
    clean[:, size // 4 : (3 * size) // 4, size // 4 : (3 * size) // 4] = 0.65
    rng = np.random.default_rng(20261215 + width)
    x1 = torch.from_numpy(np.clip(clean + rng.normal(0.0, 0.05, clean.shape).astype(np.float32), 0.0, 1.0)[None, ...])
    x2 = torch.from_numpy(np.clip(clean * 0.25 + rng.normal(0.0, 0.02, clean.shape).astype(np.float32), 0.0, 1.0)[None, ...])
    with tempfile.TemporaryDirectory(prefix=f".nafnet-w{width}-{size}-", dir=out_root) as td:
        tmp = Path(td)
        graph = export_one_graph(
            "blind_rgb", model, (x1,), (x2,),
            ["encoded_rgb"], "denoised_rgb", tmp,
            export_onnx=export_onnx, max_gate=3e-3, mean_gate=3e-4, coreml_compute_units="CPU_AND_GPU", precision="float16",
        )
        manifest = {
            "protocol": f"rawlab-nafnet-sidd-w{width}-fp16-{size}",
            "width": width,
            "tile_size": size,
            "halo": 32,
            "core": size - 64,
            "precision": "float16",
            "license": "MIT (megvii-research/NAFNet)",
            "weights_sha256": sha256(weights_path),
            "graphs": {"blind_rgb": graph},
        }
        (tmp / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        shutil.move(str(tmp), dest)


NAFNET_MIT_LICENSE = """MIT License

Copyright (c) 2022 megvii-model

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
"""

ANSEL_SOURCE_REVISION = "c2b4034f8df17a1af171fa5dee5ef9d17a3afccf"
DUALDN_SOURCE_REVISION = "7ec5f6a21c04321beb0d3297d6e9ac5f50635555"


def _strip_parity(entry: dict) -> dict:
    return {k: v for k, v in entry.items() if k not in ("parity", "total_bytes")}


def export_v2_package(
    dest: Path,
    dualdn_src: Path,
    dualdn_weights: Path,
    ansel_src: Path,
    ansel_weights: Path,
    nafnet_weights: Path,
    export_onnx: bool,
) -> None:
    """Export unified Scheme-1 `rawlab-ai-denoise-v2` source package."""
    if dest.exists():
        shutil.rmtree(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    if str(ansel_src) not in sys.path:
        sys.path.insert(0, str(ansel_src))
    from ansel_denoise.export import load_model_from_anselnn

    ansel_license_src = ansel_src.parent / "LICENSE"
    dualdn_license_src = dualdn_src / "LICENSE"
    if not ansel_license_src.is_file():
        raise FileNotFoundError(f"Missing Ansel LICENSE at {ansel_license_src}")
    if not dualdn_license_src.is_file():
        raise FileNotFoundError(f"Missing DualDn LICENSE at {dualdn_license_src}")

    with tempfile.TemporaryDirectory(prefix=".rawlab-ai-v2-", dir=dest.parent) as td:
        tmp = Path(td)

        # 1. Licenses
        shutil.copyfile(ansel_license_src, tmp / "Ansel-LICENSE.txt")
        shutil.copyfile(dualdn_license_src, tmp / "DualDn-LICENSE.txt")
        (tmp / "NAFNet-LICENSE.txt").write_text(NAFNET_MIT_LICENSE, encoding="utf-8")

        # 2. Ansel MSUNet Large FP16-480 (coarse_bayer 120, coarse_xtrans 80, fine 480)
        ansel_model, _ = load_model_from_anselnn(ansel_weights)
        g_ansel = torch.Generator().manual_seed(20261214)
        x_cb = torch.cat([
            torch.rand((1, 3, 120, 120), generator=g_ansel) * 0.5 + 0.01,
            torch.rand((1, 3, 120, 120), generator=g_ansel) * 0.04 + 0.002,
        ], dim=1)
        x_cx = torch.cat([
            torch.rand((1, 3, 80, 80), generator=g_ansel) * 0.5 + 0.01,
            torch.rand((1, 3, 80, 80), generator=g_ansel) * 0.04 + 0.002,
        ], dim=1)
        x_fine = torch.cat([
            torch.rand((1, 1, 480, 480), generator=g_ansel) * 0.5 + 0.01,
            torch.rand((1, 3, 480, 480), generator=g_ansel),
            torch.rand((1, 1, 480, 480), generator=g_ansel) * 0.04 + 0.002,
            torch.rand((1, 3, 480, 480), generator=g_ansel) * 0.5 + 0.01,
        ], dim=1)
        rec_cb = export_one_graph(
            "ansel_coarse_bayer", ansel_model.coarse.eval(), (x_cb,), (x_cb * 0.2,),
            ["coarse_input"], "coarse_rgb", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4, coreml_compute_units="CPU_AND_GPU",
        )
        rec_cx = export_one_graph(
            "ansel_coarse_xtrans", ansel_model.coarse.eval(), (x_cx,), (x_cx * 0.2,),
            ["coarse_input"], "coarse_rgb", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4, coreml_compute_units="CPU_AND_GPU",
        )
        rec_fine = export_one_graph(
            "ansel_fine", ansel_model.fine.eval(), (x_fine,), (x_fine * 0.2,),
            ["fine_input"], "denoised_mosaic", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4, coreml_compute_units="CPU_AND_GPU",
        )
        del ansel_model

        # 3. DualDn RAW-Only FP16-320 (Stage-1 only, NCHW BiasFreeLN + Split GDFN)
        dualdn_model, _ = load_dualdn_model(dualdn_src, dualdn_weights)
        raw_head = RawHead(dualdn_model).eval()
        g_raw = torch.Generator().manual_seed(20261212)
        x_raw_chk = torch.rand((1, 4, 128, 128), generator=g_raw) * 0.8 + 0.01
        k_chk, b_chk = torch.tensor([1.824e-3]), torch.tensor([5.15e-6])
        with torch.inference_mode():
            ref_raw = raw_head(x_raw_chk, k_chk, b_chk).numpy()
        patch_restormer_inplace(raw_head)
        with torch.inference_mode():
            check_parity(raw_head(x_raw_chk, k_chk, b_chk).numpy(), ref_raw, "dualdn_raw_rewrite_fp32", 1e-5, 1e-6)
        x_raw = torch.rand((1, 4, 320, 320), generator=g_raw) * 0.9 + 0.01
        rec_raw = export_one_graph(
            "raw", raw_head, (x_raw, k_chk, b_chk), (x_raw * 0.01, k_chk * 0.01, b_chk * 0.001),
            ["packed_raw", "k", "b"], "denoised_packed", tmp,
            export_onnx=export_onnx, max_gate=2e-3, mean_gate=2e-4, coreml_compute_units="CPU_AND_GPU",
        )
        del raw_head, dualdn_model

        # 4. NAFNet-SIDD-width32 FP16-512 (Scene RGB / Non-CFA)
        nafnet_model = load_nafnet_model(nafnet_weights, width=32)
        yy, xx = np.meshgrid(np.linspace(0.0, 1.0, 512, dtype=np.float32),
                             np.linspace(0.0, 1.0, 512, dtype=np.float32), indexing="ij")
        clean = np.stack([0.2 + 0.4 * xx, 0.3 + 0.3 * yy, 0.25 + 0.25 * (xx + yy) * 0.5], axis=0)
        clean[:, 128:384, 128:384] = 0.65
        rng = np.random.default_rng(20261215 + 32)
        x_naf1 = torch.from_numpy(np.clip(clean + rng.normal(0.0, 0.05, clean.shape).astype(np.float32), 0.0, 1.0)[None, ...])
        x_naf2 = torch.from_numpy(np.clip(clean * 0.25 + rng.normal(0.0, 0.02, clean.shape).astype(np.float32), 0.0, 1.0)[None, ...])
        rec_naf = export_one_graph(
            "blind_rgb", nafnet_model, (x_naf1,), (x_naf2,),
            ["encoded_rgb"], "denoised_rgb", tmp,
            export_onnx=export_onnx, max_gate=3e-3, mean_gate=3e-4, coreml_compute_units="CPU_AND_GPU",
        )
        del nafnet_model

        ansel_section: dict = {
            "model_id": "ansel-msunet-large-v1",
            "source_revision": ANSEL_SOURCE_REVISION,
            "weights_sha256": sha256(ansel_weights),
            "tile_size": 480,
            "core": 384,
            "halo": 48,
            "bayer_bin": 4,
            "xtrans_bin": 6,
            "coarse_bayer_size": 120,
            "coarse_xtrans_size": 80,
            "sigma_scale": 1.0,
            "fuse_scales": [16, 32, 64],
            "license_file": "Ansel-LICENSE.txt",
            "license_sha256": sha256(tmp / "Ansel-LICENSE.txt"),
            "coreml": {
                "format": "mlmodelc",
                "precision": "float16",
                "coarse_bayer": _strip_parity(rec_cb["coreml_fp16"]),
                "coarse_xtrans": _strip_parity(rec_cx["coreml_fp16"]),
                "fine": _strip_parity(rec_fine["coreml_fp16"]),
            },
        }
        dualdn_section: dict = {
            "model_id": "dualdn-big-raw-only-v2",
            "source_revision": DUALDN_SOURCE_REVISION,
            "weights_sha256": sha256(dualdn_weights),
            "tile_size": 320,
            "core": 256,
            "halo": 32,
            "packed_order": ["R", "G_top", "G_bottom", "B"],
            "input_floor": 1e-8,
            "variance_floor": 1e-7,
            "sigma_semantics": "variance",
            "license_file": "DualDn-LICENSE.txt",
            "license_sha256": sha256(tmp / "DualDn-LICENSE.txt"),
            "coreml": {
                "format": "mlmodelc",
                "precision": "float16",
                **_strip_parity(rec_raw["coreml_fp16"]),
            },
        }
        blind_section: dict = {
            "model_id": "nafnet-sidd-w32-v2",
            "protocol": "rawlab-scene-rgb-v2",
            "weights_sha256": sha256(nafnet_weights),
            "tile_size": 512,
            "core": 448,
            "halo": 32,
            "input": "encoded_rgb",
            "output": "denoised_rgb",
            "license_file": "NAFNet-LICENSE.txt",
            "license_sha256": sha256(tmp / "NAFNet-LICENSE.txt"),
            "coreml": {
                "format": "mlmodelc",
                "precision": "float16",
                **_strip_parity(rec_naf["coreml_fp16"]),
            },
        }
        if export_onnx:
            ansel_section["onnx"] = {
                "coarse_bayer": _strip_parity(rec_cb["onnx_fp32"]),
                "coarse_xtrans": _strip_parity(rec_cx["onnx_fp32"]),
                "fine": _strip_parity(rec_fine["onnx_fp32"]),
            }
            dualdn_section["onnx"] = _strip_parity(rec_raw["onnx_fp32"])
            blind_section["onnx"] = _strip_parity(rec_naf["onnx_fp32"])

        manifest = {
            "format_version": 2,
            "protocol": "rawlab-ai-denoise-v2",
            "model_id": "rawlab-scheme1-v2",
            "ansel": ansel_section,
            "dualdn_raw": dualdn_section,
            "blind_rgb": blind_section,
        }
        (tmp / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        shutil.move(str(tmp), dest)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument(
        "--targets",
        default="dualdn_320,dualdn_256,restormer_320,ansel_480,nafnet_w32_512,nafnet_w32_320,nafnet_w64_512",
        help="Comma-separated export targets",
    )
    parser.add_argument("--dualdn-source", type=Path, default=Path(".cache/shared/native-sources/dualdn-7ec5f6a21c04321beb0d3297d6e9ac5f50635555"))
    parser.add_argument("--dualdn-weights", type=Path, default=Path(".cache/shared/models/raw-ai-candidates-20261022/dualdn-big.pth"))
    parser.add_argument("--restormer-source", type=Path, default=Path(".cache/shared/native-sources/restormer-68dc6ac472db26f16361150cb7a96a1bc87da93f"))
    parser.add_argument("--restormer-weights", type=Path, default=Path(".cache/shared/ai-models/restormer-v1.0/real_denoising.pth"))
    parser.add_argument("--ansel-source", type=Path, default=Path(".cache/shared/native-sources/ansel-denoise-c2b4034f8df17a1af171fa5dee5ef9d17a3afccf/src"))
    parser.add_argument("--ansel-weights", type=Path, default=Path(".cache/shared/models/ansel-denoise-c2b4034f8df17a1af171fa5dee5ef9d17a3afccf/denoise-large-multi-v1.anselnn"))
    parser.add_argument("--nafnet-w32-weights", type=Path, default=Path(".cache/shared/models/nafnet/NAFNet-SIDD-width32.pth"))
    parser.add_argument("--nafnet-w64-weights", type=Path, default=Path(".cache/shared/models/nafnet/NAFNet-SIDD-width64.pth"))
    parser.add_argument("--skip-onnx", action="store_true")
    parser.add_argument("--threads", type=int, default=8)
    args = parser.parse_args()

    torch.set_num_threads(args.threads)
    args.output.mkdir(parents=True, exist_ok=True)
    export_onnx = not args.skip_onnx
    targets = [t.strip() for t in args.targets.split(",") if t.strip()]

    for target in targets:
        print(f"=== Exporting target: {target} ===", flush=True)
        if target == "dualdn_320":
            export_dualdn_opt(320, args.output, args.dualdn_source, args.dualdn_weights, export_onnx)
        elif target == "dualdn_256":
            export_dualdn_opt(256, args.output, args.dualdn_source, args.dualdn_weights, export_onnx)
        elif target == "restormer_320":
            export_restormer_opt(320, args.output, args.restormer_source, args.restormer_weights, export_onnx)
        elif target == "ansel_480":
            export_ansel_msunet(args.output, args.ansel_source, args.ansel_weights, export_onnx)
        elif target == "nafnet_w32_512":
            export_nafnet_opt(32, 512, args.output, args.nafnet_w32_weights, export_onnx)
        elif target == "nafnet_w32_320":
            export_nafnet_opt(32, 320, args.output, args.nafnet_w32_weights, export_onnx)
        elif target == "nafnet_w64_512":
            export_nafnet_opt(64, 512, args.output, args.nafnet_w64_weights, export_onnx)
        elif target == "v2_package":
            export_v2_package(
                args.output,
                args.dualdn_source,
                args.dualdn_weights,
                args.ansel_source,
                args.ansel_weights,
                args.nafnet_w32_weights,
                export_onnx,
            )
        else:
            raise ValueError(f"Unknown target: {target}")

    print("ALL TARGETS EXPORTED SUCCESSFULLY", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
