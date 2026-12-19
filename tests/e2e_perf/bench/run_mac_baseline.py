#!/usr/bin/env python3
"""Reproducible macOS BEFORE/AFTER benchmark runner (B1-B8 + CMake micro-benchmarks)."""

import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time


def resolve_common_shared_cache(repo_root: Path) -> Path:
    res = subprocess.run(
        ["git", "-C", str(repo_root), "rev-parse", "--path-format=absolute", "--git-common-dir"],
        capture_output=True, text=True, check=False,
    )
    if res.returncode == 0 and res.stdout.strip():
        common_root = Path(res.stdout.strip()).parent
        candidate = common_root / ".cache/shared"
        if candidate.is_dir():
            return candidate
    return repo_root / ".cache/shared"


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


def run_with_time_l(cmd: list[str], cwd: Path, env: dict | None = None, timeout: int = 900) -> tuple[str, str, float, float]:
    t0 = time.perf_counter()
    proc = subprocess.run(
        ["/usr/bin/time", "-l", *cmd],
        cwd=str(cwd),
        env=env or os.environ,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    wall_ms = (time.perf_counter() - t0) * 1000.0
    if proc.returncode != 0:
        raise RuntimeError(f"Command failed ({proc.returncode}): {' '.join(cmd)}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}")
    m = re.search(r"^\s*(\d+)\s+maximum resident set size", proc.stderr, re.MULTILINE)
    time_rss_mib = int(m.group(1)) / (1024.0 * 1024.0) if m else 0.0
    return proc.stdout, proc.stderr, wall_ms, time_rss_mib


def run_driver(driver_bin: Path, repo_root: Path, args: list[str], tmp_dir: Path, timeout: int = 900) -> dict:
    json_out = tmp_dir / f"driver_{time.time_ns()}.json"
    stdout, _, wall_ms, time_rss_mib = run_with_time_l(
        [str(driver_bin), "--repo-root", str(repo_root), "--json-out", str(json_out), *args],
        cwd=repo_root,
        timeout=timeout,
    )
    data = json.loads(json_out.read_text(encoding="utf-8"))
    data["time_l_max_rss_mib"] = time_rss_mib
    data["wall_ms"] = wall_ms
    json_out.unlink(missing_ok=True)
    return data


def run_cli_e2e(cli_bin: Path, repo_root: Path, samples: dict[str, Path], tmp_dir: Path, repeats: int = 3) -> dict:
    results = {}
    out_dir = tmp_dir / "cli_e2e"
    out_dir.mkdir(parents=True, exist_ok=True)

    # Capabilities check
    cap_out = subprocess.run([str(cli_bin), "--capabilities", "--json"], capture_output=True, text=True, check=True)
    results["capabilities"] = json.loads(cap_out.stdout)["result"]

    # 1. Legacy CLI
    leg_times = []
    leg_rss = 0.0
    for i in range(repeats):
        out_jpg = out_dir / f"legacy_{i}.jpg"
        _, _, wall_ms, rss_mib = run_with_time_l(
            [str(cli_bin), str(samples["S_ARW_STD"]), "-l", str(samples["LUT_PROVIA"]), "-o", str(out_jpg)],
            cwd=repo_root,
        )
        if not out_jpg.is_file() or out_jpg.stat().st_size == 0:
            raise RuntimeError("CLI legacy output missing")
        out_jpg.unlink()
        leg_times.append(wall_ms)
        leg_rss = max(leg_rss, rss_mib)
    results["legacy_arw_lut_jpeg"] = {"max_rss_mib": leg_rss, "stats": compute_stats(leg_times)}

    # 2. Agent --recipe SDR (schema v5)
    sdr_times = []
    sdr_rss = 0.0
    for i in range(repeats):
        out_jpg = out_dir / f"recipe_sdr_{i}.jpg"
        recipe = out_dir / f"recipe_sdr_{i}.json"
        recipe.write_text(json.dumps({
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(samples["S_ARW_STD"]), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.2},
                "look": {"path": str(samples["LUT_PROVIA"]), "strength": 1.0},
                "tone": {"contrast": 1.1, "highlights": -0.2, "shadows": 0.25},
            },
            "output": {"path": str(out_jpg), "format": "jpeg", "jpeg_quality": 95},
        }), encoding="utf-8")
        _, _, wall_ms, rss_mib = run_with_time_l([str(cli_bin), "--recipe", str(recipe), "--json"], cwd=repo_root)
        if not out_jpg.is_file() or out_jpg.stat().st_size == 0:
            raise RuntimeError("CLI recipe SDR output missing")
        out_jpg.unlink()
        recipe.unlink()
        sdr_times.append(wall_ms)
        sdr_rss = max(sdr_rss, rss_mib)
    results["recipe_v5_sdr_arw"] = {"max_rss_mib": sdr_rss, "stats": compute_stats(sdr_times)}

    # 3. Agent --recipe X3F (schema v7)
    x3f_times = []
    x3f_rss = 0.0
    for i in range(repeats):
        out_jpg = out_dir / f"recipe_x3f_{i}.jpg"
        recipe = out_dir / f"recipe_x3f_{i}.json"
        recipe.write_text(json.dumps({
            "schema_version": 7,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "x3f_mode": "normal-v1",
            "input": {"path": str(samples["S_X3F_1"]), "type": "raw"},
            "edits": {"exposure": {"mode": "preview", "ev": 0.1}},
            "output": {"path": str(out_jpg), "format": "jpeg", "jpeg_quality": 95},
        }), encoding="utf-8")
        _, _, wall_ms, rss_mib = run_with_time_l([str(cli_bin), "--recipe", str(recipe), "--json"], cwd=repo_root)
        if not out_jpg.is_file() or out_jpg.stat().st_size == 0:
            raise RuntimeError("CLI recipe X3F output missing")
        out_jpg.unlink()
        recipe.unlink()
        x3f_times.append(wall_ms)
        x3f_rss = max(x3f_rss, rss_mib)
    results["recipe_v7_x3f"] = {"max_rss_mib": x3f_rss, "stats": compute_stats(x3f_times)}

    # 4. Agent --recipe HDR ProRAW (schema v14)
    hdr_times = []
    hdr_rss = 0.0
    for i in range(repeats):
        out_jpg = out_dir / f"recipe_hdr_{i}.jpg"
        recipe = out_dir / f"recipe_hdr_{i}.json"
        recipe.write_text(json.dumps({
            "schema_version": 14,
            "processing": {"family": "rawlab_hdr", "version": 7, "quality": "standard"},
            "input": {"path": str(samples["S_PRORAW_HDR"]), "type": "proraw"},
            "edits": {
                "exposure": {"ev": 0.25},
                "white_balance": {"mode": "relative", "relative_temperature": 6500, "relative_tint": 0},
                "tone": {"contrast": 1.1, "highlights": -0.2, "shadows": 0.2},
            },
            "output": {"path": str(out_jpg), "format": "hdr_jpeg", "base_color": "display_p3", "jpeg_quality": 93},
        }), encoding="utf-8")
        _, _, wall_ms, rss_mib = run_with_time_l([str(cli_bin), "--recipe", str(recipe), "--json"], cwd=repo_root)
        if not out_jpg.is_file() or out_jpg.stat().st_size == 0:
            raise RuntimeError("CLI recipe HDR output missing")
        out_jpg.unlink()
        recipe.unlink()
        hdr_times.append(wall_ms)
        hdr_rss = max(hdr_rss, rss_mib)
    results["recipe_v14_hdr_proraw"] = {"max_rss_mib": hdr_rss, "stats": compute_stats(hdr_times)}

    return results


def run_micro_benchmarks(repo_root: Path, build_dir: Path, bench_bin_dir: Path, samples: dict[str, Path]) -> dict:
    micro = {}

    # 1. render_benchmark --json-overhead
    out, _, _, rss = run_with_time_l([str(build_dir / "render_benchmark"), "--json-overhead"], cwd=repo_root)
    micro["render_benchmark_json_overhead"] = {"raw_output": out.strip(), "max_rss_mib": rss}

    # 2. raw_decode_benchmark (VNG=1 and Legacy=-1)
    for q_label, q_val in (("vng", "1"), ("legacy", "-1")):
        out, _, _, rss = run_with_time_l(
            [str(build_dir / "raw_decode_benchmark"), str(samples["S_ARW_STD"]), q_val, "3"],
            cwd=repo_root,
        )
        rows = [json.loads(line) for line in out.strip().splitlines() if line.strip().startswith("{")]
        micro[f"raw_decode_{q_label}_arw"] = {
            "max_rss_mib": rss,
            "open_ms": compute_stats([r["open_ms"] for r in rows]),
            "unpack_ms": compute_stats([r["unpack_ms"] for r in rows]),
            "dcraw_process_ms": compute_stats([r["dcraw_process_ms"] for r in rows]),
            "demosaic_and_mix_green_ms": compute_stats([r["demosaic_and_mix_green_ms"] for r in rows]),
            "core_load_ms": compute_stats([r["core_load_ms"] for r in rows]),
            "core_process_without_preview_ms": compute_stats([r["core_process_without_preview_ms"] for r in rows]),
            "core_process_with_preview_ms": compute_stats([r["core_process_with_preview_ms"] for r in rows]),
        }

    # 3. geometry_benchmark
    out, _, _, rss = run_with_time_l([str(build_dir / "geometry_benchmark")], cwd=repo_root)
    geo_rows = []
    for line in out.strip().splitlines():
        if "," in line and not line.startswith("size,"):
            parts = line.split(",")
            if len(parts) >= 5:
                geo_rows.append({
                    "size": parts[0],
                    "case": parts[1],
                    "median_ms": float(parts[2]),
                    "min_ms": float(parts[3]),
                    "max_ms": float(parts[4]),
                })
    micro["geometry_benchmark"] = {"max_rss_mib": rss, "cases": geo_rows}

    # 4. denoise_cache_benchmark (compiled into bench_bin_dir)
    dc_bin = bench_bin_dir / "denoise_cache_benchmark"
    if dc_bin.is_file():
        out, _, _, rss = run_with_time_l([str(dc_bin), str(samples["S_ARW_STD"]), str(samples["LUT_PROVIA"])], cwd=repo_root)
        micro["denoise_cache_benchmark"] = {"max_rss_mib": rss, "raw_output": out.strip()}

    return micro


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", choices=["baseline", "strict"], default="baseline")
    parser.add_argument("--json-out", required=True)
    parser.add_argument("--skip-ai", action="store_true")
    parser.add_argument("--quick", action="store_true", help="Reduced repeats for smoke validation")
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parents[3]
    shared_cache = resolve_common_shared_cache(repo_root)
    build_dir = Path(os.environ.get("RAWLAB_BUILD_DIR", str(repo_root / "lutools/build-macos")))
    cli_bin = build_dir / "sony2fuji"
    bench_bin_dir = Path(os.environ.get("RAWLAB_E2E_BENCH_BIN_DIR", str(repo_root / ".cache/tmp/e2e_perf_bin")))
    driver_bin = bench_bin_dir / "rawlab_perf_driver"
    mac_bench_bin = bench_bin_dir / "mac_perf_bench"

    for p in (cli_bin, driver_bin, mac_bench_bin):
        if not p.is_file():
            raise FileNotFoundError(f"Required binary missing: {p}. Run RawLabMac/build.sh and build_bench.sh first.")

    arw_std = repo_root / "lutools/examples/DSC06251.ARW"
    if not arw_std.exists():
        arw_std = shared_cache / "raw/dc280884db9e0d2e1e7389dca1370958ea8fde749cef8169702f64237d98763f.arw"
    samples = {
        "S_ARW_STD": arw_std,
        "S_DNG_DJI": repo_root / "lutools/examples/DJI_20250602164503_0444_D.DNG",
        "S_ARW_HIRES": shared_cache / "raw/6bc9a7bfcf6f2a1d2ddcd7f4ef298536bc58a3bb40e2317fe771e18938bc9517.arw",
        "S_NEF_HIRES": shared_cache / "raw/88cd0b5f2294087a75d68bde153438ff6c569d034fa872fd11cace2dcbba30df.nef",
        "S_CR3_HIRES": shared_cache / "raw/f1df4ca5f4c38d0d4d98a4d90cd467a0b22f0b42719a3cc67788d66954b63f73.cr3",
        "S_RAF_XTRANS": shared_cache / "raw/4c2ece48dce581363e1b36cba0ab125e27a36b71a35b0f6645ace48473c5f027.raf",
        "S_DNG_HIRES": shared_cache / "raw/17fea9f743bfef1be308b20fc8e69578024c1ab97a1f308c2cee40211ab7b57b.dng",
        "S_PRORAW_HDR": shared_cache / "proraw-hdr/iphone12pro-12.dng",
        "S_X3F_1": shared_cache / "raw-reference/010f09b60ae961d7d8c41e1eccb65cbf30fbc6d514a1e7fa3f08031f731c2f48.X3F",
        "S_RASTER_GOLD": repo_root / "lutools/tests/fixtures/golden-raster.png",
        "LUT_PROVIA": repo_root / "lutools/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube",
        "AI_MODEL_DUALDN": shared_cache / "ai-models/dualdn-v1-9bd36c18-640-release-20261026/complete",
    }
    for name, path in samples.items():
        if not path.exists():
            raise FileNotFoundError(f"Sample missing ({name}): {path}")

    n_cold = 2 if args.quick else 5
    n_hires = 2 if args.quick else 3
    n_drag = 10 if args.quick else 30
    n_batch = 1 if args.quick else 3
    n_disp = 10 if args.quick else 20

    git_sha = subprocess.check_output(["git", "-C", str(repo_root), "rev-parse", "HEAD"], text=True).strip()
    sysctl_brand = subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
    sysctl_mem_gb = int(subprocess.check_output(["sysctl", "-n", "hw.memsize"], text=True).strip()) / (1024.0 ** 3)
    os_ver = subprocess.check_output(["sw_vers", "-productVersion"], text=True).strip()

    report: dict = {
        "schema_version": 1,
        "git_sha": git_sha,
        "mode": args.mode,
        "host": {
            "platform": "macos_arm64",
            "cpu": sysctl_brand,
            "ram_gib": round(sysctl_mem_gb, 1),
            "macos_version": os_ver,
        },
        "benchmarks": {},
    }

    tmp_base = repo_root / ".cache/tmp/e2e_perf_run"
    tmp_base.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=str(tmp_base), prefix="mac_") as run_tmp_str:
        run_tmp = Path(run_tmp_str)

        # B1: Cold decode + develop
        print("[B1] Cold decode + develop...", flush=True)
        b1 = {}
        b1_matrix = [
            ("arw_33mp_preview2048", samples["S_ARW_STD"], "preview", "2048", n_cold, False),
            ("arw_33mp_final", samples["S_ARW_STD"], "final", "0", n_hires, False),
            ("arw_73mp_preview2048", samples["S_ARW_HIRES"], "preview", "2048", n_hires, False),
            ("raf_40mp_xtrans_preview2048", samples["S_RAF_XTRANS"], "preview", "2048", n_hires, False),
            ("dng_60mp_preview2048", samples["S_DNG_HIRES"], "preview", "2048", n_hires, False),
            ("x3f_5mp_preview2048", samples["S_X3F_1"], "preview", "2048", n_cold, False),
            ("raster_gold_preview", samples["S_RASTER_GOLD"], "final", "0", n_cold, True),
        ]
        for label, path, intent, le, rep, is_raster in b1_matrix:
            gpu_modes = ("off", "auto") if ("x3f" in label or "raster" in label) else ("off", "auto", "force")
            b1[label] = {}
            for g in gpu_modes:
                cli_args = [
                    "--scenario", "b1_cold", "--input", str(path),
                    "--gpu", g, "--intent", intent, "--long-edge", le,
                    "--lut", str(samples["LUT_PROVIA"]), "--repeats", str(rep), "--mode", args.mode,
                ]
                if is_raster:
                    cli_args.append("--raster")
                b1[label][g] = run_driver(driver_bin, repo_root, cli_args, run_tmp)
        report["benchmarks"]["B1_COLD_DECODE_DEV"] = b1

        # B2: Interactive slider drag 60-120 Hz
        print("[B2] Interactive slider drag loops...", flush=True)
        b2 = {}
        for scen in ("b2_drag_tone", "b2_drag_atmo", "b2_drag_curve", "b2_roi_pan"):
            b2[scen] = {}
            for g in ("off", "auto"):
                b2[scen][g] = run_driver(
                    driver_bin, repo_root,
                    [
                        "--scenario", scen, "--input", str(samples["S_ARW_STD"]),
                        "--gpu", g, "--long-edge", "2000", "--lut", str(samples["LUT_PROVIA"]),
                        "--repeats", str(n_drag), "--mode", args.mode,
                    ],
                    run_tmp,
                )
        report["benchmarks"]["B2_SLIDER_DRAG_60_120HZ"] = b2

        # B3: CLI E2E
        print("[B3] CLI E2E...", flush=True)
        report["benchmarks"]["B3_CLI_E2E"] = run_cli_e2e(cli_bin, repo_root, samples, run_tmp, repeats=n_hires)

        # B4: 5-photo heterogeneous batch export (C ABI)
        print("[B4] Batch export (C ABI)...", flush=True)
        batch_inputs = [
            samples["S_ARW_STD"], samples["S_NEF_HIRES"], samples["S_CR3_HIRES"],
            samples["S_RAF_XTRANS"], samples["S_X3F_1"],
        ]
        batch_args_inputs = []
        for p in batch_inputs:
            batch_args_inputs.extend(["--input", str(p)])
        b4 = {}
        for fmt, g in (("jpeg", "off"), ("jpeg", "auto"), ("png16", "auto")):
            b4[f"{fmt}_{g}"] = run_driver(
                driver_bin, repo_root,
                [
                    "--scenario", "b4_batch", *batch_args_inputs,
                    "--out-dir", str(run_tmp / f"b4_{fmt}_{g}"),
                    "--format", fmt, "--gpu", g, "--repeats", str(n_batch), "--mode", args.mode,
                ],
                run_tmp,
            )
        report["benchmarks"]["B4_BATCH_EXPORT"] = b4

        # B5: MCP stdio roundtrip
        print("[B5] MCP stdio roundtrip...", flush=True)
        mcp_out = run_tmp / "mcp_bench.json"
        _, _, mcp_wall, mcp_rss = run_with_time_l(
            [
                "uv", "run", "--project", str(repo_root / "tools/mcp"), "--offline", "--frozen",
                "python", str(repo_root / "tests/e2e_perf/bench/mcp_bench.py"),
                "--repo-root", str(repo_root), "--cli", str(cli_bin),
                "--mode", args.mode, "--json-out", str(mcp_out),
            ],
            cwd=repo_root,
        )
        mcp_data = json.loads(mcp_out.read_text(encoding="utf-8"))
        mcp_data["time_l_max_rss_mib"] = mcp_rss
        mcp_data["wall_ms"] = mcp_wall
        report["benchmarks"]["B5_MCP_ROUNDTRIP"] = mcp_data

        # B6: HDR pipeline
        print("[B6] HDR pipeline...", flush=True)
        b6 = {
            "proraw_final": run_driver(
                driver_bin, repo_root,
                ["--scenario", "b6_hdr_proraw", "--input", str(samples["S_PRORAW_HDR"]),
                 "--out-dir", str(run_tmp / "b6_proraw"), "--gpu", "auto", "--repeats", str(n_hires), "--mode", args.mode],
                run_tmp,
            ),
            "camraw_final": run_driver(
                driver_bin, repo_root,
                ["--scenario", "b6_hdr_camraw", "--input", str(samples["S_ARW_STD"]),
                 "--out-dir", str(run_tmp / "b6_camraw"), "--gpu", "auto", "--repeats", str(n_hires), "--mode", args.mode],
                run_tmp,
            ),
            "hdr_display_into": run_driver(
                driver_bin, repo_root,
                ["--scenario", "b6_hdr_display", "--input", str(samples["S_PRORAW_HDR"]),
                 "--out-dir", str(run_tmp / "b6_disp"), "--long-edge", "2048", "--repeats", str(n_disp), "--mode", args.mode],
                run_tmp,
            ),
            "proraw_drag": run_driver(
                driver_bin, repo_root,
                ["--scenario", "b6_hdr_proraw_drag", "--input", str(samples["S_PRORAW_HDR"]),
                 "--out-dir", str(run_tmp / "b6_drag"), "--gpu", "auto", "--long-edge", "2000", "--repeats", str(n_drag), "--mode", args.mode],
                run_tmp,
            ),
        }
        report["benchmarks"]["B6_HDR_PIPELINE"] = b6

        # B7: AI DualDn CoreML
        if not args.skip_ai:
            print("[B7] AI DualDn (CoreML)...", flush=True)
            b7 = {}
            for label, path in (("arw_33mp", samples["S_ARW_STD"]), ("nef_46mp", samples["S_NEF_HIRES"])):
                b7[label] = run_driver(
                    driver_bin, repo_root,
                    [
                        "--scenario", "b7_ai_dualdn", "--input", str(path),
                        "--model-dir", str(samples["AI_MODEL_DUALDN"]),
                        "--ai-cache-dir", str(run_tmp / f"b7_cache_{label}"),
                        "--gpu", "auto", "--repeats", str(n_hires), "--mode", args.mode,
                    ],
                    run_tmp,
                    timeout=1200,
                )
            report["benchmarks"]["B7_AI_DUALDN"] = b7

        # B8: Mac Swift RenderEngine + PreviewStatistics + BatchExportModel
        print("[B8] Mac Swift RenderEngine & BatchExportModel...", flush=True)
        b8 = {}
        stats_out = run_tmp / "b8_stats.json"
        _, _, _, stats_rss = run_with_time_l(
            [
                str(mac_bench_bin), "--scenario", "b8_render_stats",
                "--repo-root", str(repo_root),
                "--input", str(samples["S_ARW_STD"]),
                "--repeats", str(5 if args.quick else 10),
                "--json-out", str(stats_out),
            ],
            cwd=repo_root,
        )
        b8["render_stats"] = json.loads(stats_out.read_text(encoding="utf-8"))
        b8["render_stats"]["time_l_max_rss_mib"] = stats_rss

        batch_swift_out = run_tmp / "b8_batch.json"
        _, _, _, batch_rss = run_with_time_l(
            [
                str(mac_bench_bin), "--scenario", "b8_batch_export",
                "--repo-root", str(repo_root),
                *batch_args_inputs,
                "--out-dir", str(run_tmp / "b8_batch_dir"),
                "--format", "jpeg",
                "--repeats", str(n_batch),
                "--json-out", str(batch_swift_out),
            ],
            cwd=repo_root,
        )
        b8["batch_export_model_jpeg"] = json.loads(batch_swift_out.read_text(encoding="utf-8"))
        b8["batch_export_model_jpeg"]["time_l_max_rss_mib"] = batch_rss
        report["benchmarks"]["B8_MAC_SWIFT_ENGINE"] = b8

        # Micro-benchmarks
        print("[MICRO] Existing CMake micro-benchmarks...", flush=True)
        report["benchmarks"]["MICRO_BENCHMARKS"] = run_micro_benchmarks(repo_root, build_dir, bench_bin_dir, samples)

    if args.mode == "strict":
        # Enforce strict post-optimization expectations (M6 gate)
        caps = report["benchmarks"]["B3_CLI_E2E"]["capabilities"]
        if caps.get("hdr", {}).get("backend") == "cpu":
            raise AssertionError("STRICT FAILURE: CLI capabilities still reports hdr.backend == 'cpu'")
        if caps.get("atmosphere", {}).get("backend") == "cpu":
            raise AssertionError("STRICT FAILURE: CLI capabilities still reports atmosphere.backend == 'cpu'")
        if report["benchmarks"]["B8_MAC_SWIFT_ENGINE"]["render_stats"]["clipping_nil_count"] == 0:
            raise AssertionError("STRICT FAILURE: Mac RenderEngine still builds clipping mask unconditionally")

    out_path = Path(args.json_out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"[DONE] Saved Mac baseline report to {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
