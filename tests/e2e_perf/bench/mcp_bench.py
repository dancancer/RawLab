#!/usr/bin/env python3
"""Isolated MCP stdio benchmark (B5_MCP_ROUNDTRIP) for RawLab."""

import argparse
import asyncio
import json
import math
import os
from pathlib import Path
import shutil
import statistics
import sys
import tempfile
import time


def compute_stats(samples: list[float]) -> dict:
    if not samples:
        return {"n": 0, "min_ms": 0.0, "median_ms": 0.0, "p95_ms": 0.0, "max_ms": 0.0, "mean_ms": 0.0, "samples_ms": []}
    s = sorted(samples)
    n = len(s)
    p95_idx = min(n - 1, max(0, math.ceil(0.95 * n) - 1))
    return {
        "n": n,
        "min_ms": s[0],
        "median_ms": statistics.median(s),
        "p95_ms": s[p95_idx],
        "max_ms": s[-1],
        "mean_ms": statistics.fmean(s),
        "samples_ms": samples,
    }


async def run_bench(repo_root: Path, cli_path: Path, mode: str) -> dict:
    from mcp import Client, StdioServerParameters

    samples_startup: list[float] = []
    capabilities_snapshot: dict = {}

    with tempfile.TemporaryDirectory(prefix="rawlab-e2e-mcp-") as tmp:
        root = Path(tmp).resolve()
        inputs_dir = root / "inputs"
        outputs_dir = root / "outputs"
        inputs_dir.mkdir(parents=True, exist_ok=True)
        outputs_dir.mkdir(parents=True, exist_ok=True)

        src_arw = repo_root / "lutools/examples/DSC06251.ARW"
        if not src_arw.exists():
            import subprocess
            res = subprocess.run(
                ["git", "-C", str(repo_root), "rev-parse", "--path-format=absolute", "--git-common-dir"],
                capture_output=True, text=True, check=False,
            )
            common_root = Path(res.stdout.strip()).parent if res.returncode == 0 and res.stdout.strip() else repo_root
            src_arw = common_root / ".cache/shared/raw/dc280884db9e0d2e1e7389dca1370958ea8fde749cef8169702f64237d98763f.arw"
        src_dng = repo_root / "lutools/examples/DJI_20250602164503_0444_D.DNG"
        arw = inputs_dir / "DSC06251.ARW"
        dng = inputs_dir / "DJI_20250602164503_0444_D.DNG"
        shutil.copyfile(src_arw.resolve(), arw)
        shutil.copyfile(src_dng.resolve(), dng)

        env = {**os.environ, "PYTHONPATH": str(repo_root / "tools/mcp/src")}
        params = StdioServerParameters(
            command=sys.executable,
            args=["-m", "rawlab_mcp", "--cli", str(cli_path), "--read-root", str(root), "--write-root", str(root)],
            env=env,
        )

        # Measure 3 cold startups
        for _ in range(3):
            t0 = time.perf_counter()
            async with Client(params) as client:
                res = await client.call_tool("capabilities")
                if res.is_error:
                    raise RuntimeError(f"capabilities failed: {res}")
                capabilities_snapshot = res.structured_content["result"]
            samples_startup.append((time.perf_counter() - t0) * 1000.0)

        results_by_sample: dict[str, dict] = {}
        async with Client(params) as client:
            for label, photo in (("DSC06251.ARW", arw), ("DJI_20250602164503_0444_D.DNG", dng)):
                info_ms: list[float] = []
                for _ in range(5):
                    t0 = time.perf_counter()
                    r = await client.call_tool("image_info", {"image_path": str(photo)})
                    if r.is_error:
                        raise RuntimeError(f"image_info failed on {label}: {r}")
                    info_ms.append((time.perf_counter() - t0) * 1000.0)

                recipe_path = inputs_dir / f"recipe_{label}.json"
                preview_ms_cold = 0.0
                preview_ms_warm: list[float] = []
                for idx in range(6):
                    out_png = outputs_dir / f"preview_{label}_{idx}.png"
                    recipe_doc = {
                        "schema_version": 5,
                        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                        "input": {"path": str(photo), "type": "raw"},
                        "edits": {
                            "exposure": {"mode": "preview", "ev": 0.1 * idx},
                            "tone": {"contrast": 1.08, "highlights": -0.2, "shadows": 0.2},
                        },
                        "output": {"path": str(outputs_dir / f"unused_{label}_{idx}.jpg"), "format": "jpeg", "jpeg_quality": 95},
                    }
                    recipe_path.write_text(json.dumps(recipe_doc), encoding="utf-8")
                    t0 = time.perf_counter()
                    r = await client.call_tool("render_preview", {
                        "recipe_path": str(recipe_path),
                        "output_path": str(out_png),
                        "long_edge": 1280,
                    })
                    dt = (time.perf_counter() - t0) * 1000.0
                    if r.is_error or not out_png.is_file() or out_png.stat().st_size == 0:
                        raise RuntimeError(f"render_preview failed on {label}: {r}")
                    if idx == 0:
                        preview_ms_cold = dt
                    else:
                        preview_ms_warm.append(dt)

                export_ms: list[float] = []
                for idx in range(3):
                    out_jpg = outputs_dir / f"export_{label}_{idx}.jpg"
                    recipe_doc = {
                        "schema_version": 5,
                        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                        "input": {"path": str(photo), "type": "raw"},
                        "edits": {
                            "exposure": {"mode": "preview", "ev": 0.15},
                            "tone": {"contrast": 1.08, "highlights": -0.2, "shadows": 0.2},
                        },
                        "output": {"path": str(out_jpg), "format": "jpeg", "jpeg_quality": 95},
                    }
                    recipe_path.write_text(json.dumps(recipe_doc), encoding="utf-8")
                    t0 = time.perf_counter()
                    r = await client.call_tool("export_photo", {"recipe_path": str(recipe_path)})
                    dt = (time.perf_counter() - t0) * 1000.0
                    if r.is_error or not out_jpg.is_file() or out_jpg.stat().st_size == 0:
                        raise RuntimeError(f"export_photo failed on {label}: {r}")
                    export_ms.append(dt)

                diag_ms: list[float] = []
                for _ in range(3):
                    t0 = time.perf_counter()
                    r = await client.call_tool("diagnose_image", {
                        "image_path": str(photo),
                        "samples": ["0.5,0.5,center"],
                        "long_edge": 1024,
                    })
                    dt = (time.perf_counter() - t0) * 1000.0
                    if r.is_error:
                        raise RuntimeError(f"diagnose_image failed on {label}: {r}")
                    diag_ms.append(dt)

                results_by_sample[label] = {
                    "image_info": compute_stats(info_ms),
                    "render_preview_cold_ms": preview_ms_cold,
                    "render_preview_repeated": compute_stats(preview_ms_warm),
                    "export_photo": compute_stats(export_ms),
                    "diagnose_image": compute_stats(diag_ms),
                }

    return {
        "scenario": "b5_mcp_roundtrip",
        "mode": mode,
        "startup": compute_stats(samples_startup),
        "capabilities_summary": {
            "recipe_versions": capabilities_snapshot.get("recipe_versions"),
            "hdr": capabilities_snapshot.get("hdr"),
            "atmosphere": capabilities_snapshot.get("atmosphere"),
        },
        "samples": results_by_sample,
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo-root", required=True)
    parser.add_argument("--cli", required=True)
    parser.add_argument("--mode", choices=["baseline", "strict"], default="baseline")
    parser.add_argument("--json-out", required=False)
    args = parser.parse_args()

    result = asyncio.run(run_bench(Path(args.repo_root).resolve(), Path(args.cli).resolve(), args.mode))
    if args.mode == "strict":
        caps = result.get("capabilities_summary", {})
        if (caps.get("hdr") or {}).get("backend") == "cpu":
            print("STRICT FAILURE: MCP capabilities still reports hdr.backend == 'cpu'", file=sys.stderr)
            return 1
        if (caps.get("atmosphere") or {}).get("backend") == "cpu":
            print("STRICT FAILURE: MCP capabilities still reports atmosphere.backend == 'cpu'", file=sys.stderr)
            return 1
        for sample_name, sample_stats in result.get("samples", {}).items():
            cold_ms = float(sample_stats.get("render_preview_cold_ms") or 0.0)
            warm_med = float((sample_stats.get("render_preview_repeated") or {}).get("median_ms") or 0.0)
            if cold_ms <= 0.0 or warm_med > 0.55 * cold_ms:
                print(
                    f"STRICT FAILURE: MCP warm preview reuse missing for {sample_name}: "
                    f"warm_median={warm_med:.2f}ms > 0.55 * cold={cold_ms:.2f}ms",
                    file=sys.stderr,
                )
                return 1
    text = json.dumps(result, indent=2)
    if args.json_out:
        out_path = Path(args.json_out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(text + "\n", encoding="utf-8")
    print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
