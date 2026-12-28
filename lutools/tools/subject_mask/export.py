#!/usr/bin/env python3
# /// script
# requires-python = "==3.12.*"
# dependencies = [
#   "einops==0.8.1", "kornia==0.8.1", "numpy==1.26.4", "onnx==1.17.0", "onnxruntime==1.23.2",
#   "pillow==11.3.0", "safetensors==0.5.3", "timm==0.9.16", "torch==2.6.0", "torchvision==0.21.0", "transformers==4.49.0",
# ]
# ///
"""把 BiRefNet lite 官方权重导出成选择主体用的 ONNX 模型包（每个运行库、每档一个目录）。

    uv run lutools/tools/subject_mask/export.py --source BiRefNet_lite --license BiRefNet/LICENSE \
        --image photo.jpg --output packages

--source 是 https://huggingface.co/ZhengPeng7/BiRefNet_lite 的固定版本，--license 是
https://github.com/ZhengPeng7/BiRefNet 的 LICENSE，摘要都会核对。--image 只用来核对导出结果，不影响模型内容。
"""
import argparse
import hashlib
import importlib.util
import json
import sys
import tempfile
from pathlib import Path

import numpy as np
import onnx
import onnxruntime as ort
import torch
import torch.nn.functional as F
from onnx import TensorProto, helper, numpy_helper
from PIL import Image
from safetensors.torch import load_file

REVISION = "2ae66b9b0d60c56f52edeb37328a1fa5e425bfcc"
SHA256 = {
    "BiRefNet_config.py": "e7b8c2a74f6cea6a59553d517f71d47f2c1d90e670a13416af17c25fe2f3dc52",
    "birefnet.py": "af8568b5be406bf4d2a68a7ed6d72e40f73b37a1fb6fc9ebd71b5b3cbcd069c9",
    "model.safetensors": "4417d89795250e698c3cb0ae8df15743810065f646f48a694fdfa7ca052d0815",
}
LICENSE_SHA256 = "92a7089e0915fc32bc40067560b398f1e6a7a5958abd7d04eda393629a5acefb"
SIZES = (512, 768, 1024)
# DirectML 执行 GridSample 会让显卡挂起，所以 Windows 用按下标取像素的等价写法。
RUNTIMES = {"webgpu": False, "directml": True}
NOTICE = Path(__file__).with_name("BiRefNet-NOTICE.txt")


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def load_official(source):
    for name, expected in SHA256.items():
        if sha256(source / name) != expected:
            raise ValueError(f"{name} is not from BiRefNet_lite revision {REVISION}")
    spec = importlib.util.spec_from_file_location("birefnet_lite", source / "birefnet.py", submodule_search_locations=[str(source)])
    module = importlib.util.module_from_spec(spec)
    sys.modules["birefnet_lite"] = module
    module.__package__ = "birefnet_lite"
    spec.loader.exec_module(module)
    return module


class Mask(torch.nn.Module):
    def __init__(self, model):
        super().__init__()
        self.model = model

    def forward(self, image):
        return self.model(image)[-1].sigmoid()


def load_network(module, source):
    model = module.BiRefNet(bb_pretrained=False)
    model.load_state_dict(load_file(source / "model.safetensors"), strict=True)
    return Mask(model).eval().float()


# ---- 与官方代码数值等价、但能在显卡运行库上执行的写法 ----

def sample_by_index(x, gy, gx):
    """双线性取样，越界按 0；坐标单位是像素。"""
    c, h, w = (int(v) for v in x.shape[1:])
    flat, count, out = x.reshape(c, h * w), int(gy.numel()), None
    y0, x0 = torch.floor(gy), torch.floor(gx)
    fy, fx = gy - y0, gx - x0
    for dy in (0, 1):
        for dx in (0, 1):
            yy, xx = y0 + dy, x0 + dx
            cy, cx = yy.clamp(0, h - 1), xx.clamp(0, w - 1)
            weight = (fy if dy else 1 - fy) * (fx if dx else 1 - fx) * (cy == yy).float() * (cx == xx).float()
            value = flat.index_select(1, (cy * w + cx).to(torch.int32).reshape(count)) * weight.reshape(1, count)
            out = value if out is None else out + value
    return out.reshape(1, c, int(gy.shape[0]) * h, w)


def deformable_conv(by_index):
    """可变形卷积没有对应的显卡算子。按卷积核的行分批取样，避免一次展开成 49 倍大的中间结果。"""
    def forward(self, x):
        offset = self.offset_conv(x)
        modulator = 2 * torch.sigmoid(self.modulator_conv(x))
        weight = self.regular_conv.weight
        kh, kw = weight.shape[2:]
        h, w = int(x.shape[2]), int(x.shape[3])
        pad = self.padding if isinstance(self.padding, int) else self.padding[0]
        assert tuple(self.stride) == (1, 1)
        ys = torch.arange(h, dtype=torch.float32).view(1, h, 1)
        xs = torch.arange(w, dtype=torch.float32).view(1, 1, w)
        columns = torch.arange(kw, dtype=torch.float32).view(kw, 1, 1)
        out = None
        for r in range(kh):
            row = slice(r * kw, (r + 1) * kw)
            o = offset[:, 2 * r * kw:2 * (r + 1) * kw].reshape(kw, 2, h, w)
            if by_index:
                sampled = sample_by_index(x, o[:, 0] + (ys - pad + r), o[:, 1] + (xs - pad + columns))
            else:
                gy = (o[:, 0] + (ys - pad + r)) * (2 / (h - 1)) - 1
                gx = (o[:, 1] + (xs - pad + columns)) * (2 / (w - 1)) - 1
                grid = torch.stack((gx.reshape(1, kw * h, w), gy.reshape(1, kw * h, w)), -1)
                sampled = F.grid_sample(x, grid, mode="bilinear", padding_mode="zeros", align_corners=True)
            value = sampled * modulator[:, row].reshape(1, 1, kw * h, w)
            part = F.conv2d(value.reshape(1, x.shape[1] * kw, h, w), weight[:, :, r].reshape(weight.shape[0], -1, 1, 1))
            out = part if out is None else out + part
        return out if self.regular_conv.bias is None else out + self.regular_conv.bias.view(1, -1, 1, 1)
    return forward


def patches(x, reference):
    c, h, w = x.shape[1], int(reference.shape[2]), int(reference.shape[3])
    a, b = int(x.shape[2]) // h, int(x.shape[3]) // w
    t = x.reshape(c, a * h, b, w).permute(2, 0, 1, 3).reshape(b, c, a, h * w).permute(0, 2, 1, 3)
    return t.reshape(1, b * a * c, h, w)


def attention(self, x, mask=None):
    """ONNX Runtime WebGPU 对大张量的 (0,2,3,1) 转置在 Adreno 730 上结果错误，加载时的优化又会把
    “三维转置 + 变形”合并回这种写法。所以在 (窗口*头, 序列, 通道) 上计算，k 转置后直接相乘。"""
    n, l, c = (int(v) for v in x.shape)
    d = self.num_heads
    m = n * d
    q, k, v = (t.reshape(n, l, d, c // d).transpose(1, 2).reshape(m, l, c // d) for t in self.qkv(x).split(c, -1))
    a = ((q * self.scale) @ k.transpose(1, 2)).reshape(n, d, l, l)
    s = self.window_size[0] * self.window_size[1]
    bias = self.relative_position_bias_table[self.relative_position_index.view(-1)]
    a = a + bias.view(s, s, -1).permute(2, 0, 1).unsqueeze(0)
    if mask is not None:
        a = a + mask.repeat(n // int(mask.shape[0]), 1, 1).unsqueeze(1).to(a.dtype)
    return self.proj((a.softmax(-1).reshape(m, l, l) @ v).reshape(n, d, l, c // d).transpose(1, 2).reshape(n, l, c))


def decode(self, features):
    x, x1, x2, x3, x4 = features

    def up(t, reference):
        return F.interpolate(t, size=reference.shape[2:], mode="bilinear", align_corners=True)

    def gate(p, conv, attn):
        return p * attn(conv(p)).sigmoid()

    p = gate(self.decoder_block4(torch.cat((x4, self.ipt_blk5(patches(x, x4))), 1)), self.gdt_convs_4, self.gdt_convs_attn_4)
    q = up(p, x3) + self.lateral_block4(x3)
    p = gate(self.decoder_block3(torch.cat((q, self.ipt_blk4(patches(x, q))), 1)), self.gdt_convs_3, self.gdt_convs_attn_3)
    q = up(p, x2) + self.lateral_block3(x2)
    p = gate(self.decoder_block2(torch.cat((q, self.ipt_blk3(patches(x, q))), 1)), self.gdt_convs_2, self.gdt_convs_attn_2)
    q = up(p, x1) + self.lateral_block2(x1)
    p = self.decoder_block1(torch.cat((q, self.ipt_blk2(patches(x, q))), 1))
    # 最后一层拆成两半分别卷积再相加：合在一起的输入超过显卡单个缓冲区的上限。
    last, n = self.conv_out1[0], p.shape[1]
    return [up(F.conv2d(p, last.weight[:, :n], last.bias), x) + F.conv2d(self.ipt_blk1(x), last.weight[:, n:])]


# ---- ONNX 图整理与混合精度 ----

def clean_graph(raw, basic):
    options = ort.SessionOptions()
    options.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_BASIC
    options.optimized_model_filepath = str(basic)
    options.log_severity_level = 3
    ort.InferenceSession(str(raw), options, providers=["CPUExecutionProvider"])
    model = onnx.load(basic)
    graph = model.graph
    initializers = {i.name: i for i in graph.initializer}
    for node in graph.node:
        if node.op_type == "Split" and len(node.input) > 1:
            parts = numpy_helper.to_array(initializers[node.input[1]])
            assert len(set(parts.tolist())) == 1
            del node.input[1]
    used = {name for node in graph.node for name in node.input}
    kept = [i for i in graph.initializer if i.name in used]
    del graph.initializer[:]
    graph.initializer.extend(kept)
    opset = [o for o in model.opset_import if o.domain == ""]
    del model.opset_import[:]
    model.opset_import.extend(opset)
    return model


def sampling_coordinates(graph):
    """GridSample 坐标的计算节点：这些常量用 16 位会偏移取样位置。"""
    producer = {o: n for n in graph.node for o in n.output}
    found = set()
    for node in graph.node:
        if node.op_type != "GridSample":
            continue
        pending = [node.input[1]]
        while pending:
            source = producer.get(pending.pop())
            if source is None or source.name in found or "offset_conv" in source.name:
                continue
            found.add(source.name)
            pending.extend(source.input)
    return found


def mixed_precision(model):
    """权重存成 16 位，计算用 32 位，只有原图大小的 ipt_blk1 用 16 位计算：
    全 32 位时它的缓冲区超过手机显卡的上限，全 16 位时约 1% 的像素偏差过大。"""
    keep_exact = sampling_coordinates(model.graph)
    model = onnx.shape_inference.infer_shapes(model)
    graph = model.graph
    floats = {v.name for v in [*graph.value_info, *graph.input, *graph.output] if v.type.tensor_type.elem_type == TensorProto.FLOAT}
    initializers = {i.name: i for i in graph.initializer}
    weights = {name for name, i in initializers.items() if i.data_type == TensorProto.FLOAT}
    floats |= weights
    output = graph.output[0].name

    def width(node):
        return 32 if "/ipt_blk1/" not in node.name or node.op_type in ("GridSample", "Resize") else 16

    home, exact = {graph.input[0].name: 32}, set()
    for node in graph.node:
        for name in node.output:
            home[name] = width(node)
        if node.name in keep_exact:
            exact |= {name for name in node.input if name in weights}
    for name in weights:
        home[name] = 32 if name in exact else 16
        if name not in exact:
            half = np.clip(numpy_helper.to_array(initializers[name]), -65504, 65504).astype(np.float16)
            initializers[name].CopyFrom(numpy_helper.from_array(half, name))
    nodes, casts = [], set()
    for node in graph.node:
        bits = width(node)
        for index, name in enumerate(node.input):
            if name not in floats or home[name] == bits or (node.op_type == "Resize" and index in (1, 2)):
                continue
            converted = f"{name}__{bits}"
            if converted not in casts:
                casts.add(converted)
                kind = TensorProto.FLOAT if bits == 32 else TensorProto.FLOAT16
                nodes.append(helper.make_node("Cast", [name], [converted], name=converted, to=kind))
            node.input[index] = converted
        for attribute in node.attribute:
            if node.op_type == "Cast" and attribute.name == "to" and attribute.i == TensorProto.FLOAT and bits == 16:
                attribute.i = TensorProto.FLOAT16
        assert output not in node.output or bits == 32
        nodes.append(node)
    del graph.node[:]
    graph.node.extend(nodes)
    del graph.value_info[:]
    onnx.checker.check_model(model)
    return model


def network_input(image, size):
    picture = Image.open(image).convert("RGB").resize((size, size), Image.BILINEAR)
    scaled = (np.asarray(picture, np.float32) / 255 - [0.485, 0.456, 0.406]) / [0.229, 0.224, 0.225]
    return scaled.astype(np.float32).transpose(2, 0, 1)[None]


def export(args, runtime, size, work):
    module = load_official(args.source)
    image = network_input(args.image, size)
    # 权重按 2024 年代码的切块顺序训练：先列、再行、最后通道。官方 2025 年改了顺序，结果变差，这里换回来。
    split = module.image2patches
    module.image2patches = lambda x, patch_ref, transformation: split(
        x, patch_ref=patch_ref, transformation="b c (hg h) (wg w) -> b (wg hg c) h w")
    network = load_network(module, args.source)
    tensor = torch.from_numpy(image)
    with torch.no_grad():
        reference = network(tensor).numpy()
        module.DeformableConv2d.forward = deformable_conv(RUNTIMES[runtime])
        module.Decoder.forward = decode
        module.WindowAttention.forward = attention
        torch.onnx.export(network, tensor, str(work / "raw.onnx"), opset_version=17, input_names=["image"],
                          output_names=["mask"], do_constant_folding=True, dynamo=False)
    package = args.output / f"{runtime}-{size}"
    package.mkdir(parents=True)
    path = package / "model.onnx"
    onnx.save(mixed_precision(clean_graph(work / "raw.onnx", work / "basic.onnx")), path)

    options = ort.SessionOptions()
    options.log_severity_level = 3
    result = ort.InferenceSession(str(path), options, providers=["CPUExecutionProvider"]).run(None, {"image": image})[0]
    difference = np.abs(result - reference)
    changed = float((difference > 0.1).mean())
    print(f"{runtime}-{size}: max {difference.max():.5f}, mean {difference.mean():.6f}, over 0.1 {changed:.5%}, "
          f"mask {float((reference > 0.5).mean()):.1%}", flush=True)
    if changed > 0.001:
        raise ValueError("The exported model does not match the official network")

    (package / "BiRefNet-LICENSE.txt").write_bytes(args.license.read_bytes())
    (package / "BiRefNet-NOTICE.txt").write_bytes(NOTICE.read_bytes())
    manifest = {
        "schema_version": 1,
        "protocol": "rawlab-subject-mask-v1",
        "runtime": runtime,
        "input_size": size,
        "model": {"file": "model.onnx", "bytes": path.stat().st_size, "sha256": sha256(path)},
        "source": {"name": "BiRefNet_lite", "repository": "https://huggingface.co/ZhengPeng7/BiRefNet_lite",
                   "revision": REVISION, "weights_sha256": SHA256["model.safetensors"], "license": "MIT"},
    }
    (package / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--license", type=Path, required=True)
    parser.add_argument("--image", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--runtime", choices=RUNTIMES, action="append")
    parser.add_argument("--size", type=int, choices=SIZES, action="append")
    args = parser.parse_args()
    if sha256(args.license) != LICENSE_SHA256:
        raise ValueError("Unexpected BiRefNet licence")
    for runtime in args.runtime or RUNTIMES:
        for size in args.size or SIZES:
            with tempfile.TemporaryDirectory() as work:
                export(args, runtime, size, Path(work))


if __name__ == "__main__":
    main()
