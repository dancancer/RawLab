"""Pure-Python unit, boundary, PNG-oracle, and CLI tests for R-PERF-2 A/B comparator."""

from __future__ import annotations

import builtins
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zlib

from scripts.perf import compare_bench as cb

REPO_ROOT = Path(__file__).resolve().parents[2]
COMPARE_SCRIPT = REPO_ROOT / "scripts/perf/compare_bench.py"


def _write_custom_png(
    path: Path,
    width: int,
    height: int,
    bit_depth: int,
    color_type: int,
    rows: list[tuple[int, bytes]],
) -> None:
    def _chunk(ctype: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)

    raw = bytearray()
    for ftype, row_bytes in rows:
        raw.append(ftype)
        raw.extend(row_bytes)
    ihdr = struct.pack(">IIBBBBB", width, height, bit_depth, color_type, 0, 0, 0)
    sig = b"\x89PNG\r\n\x1a\n"
    path.write_bytes(sig + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + _chunk(b"IEND", b""))


def _make_synthetic_report(tmp_dir: Path, name: str, png_bytes: bytes) -> dict:
    png_path = tmp_dir / f"{name}.png"
    cb.encode_png_rgb8_stdlib(png_path, 4, 4, png_bytes)
    return {
        "rounds": 5,
        "schedule": [["A", "B"], ["B", "A"], ["A", "B"], ["B", "A"], ["A", "B"]],
        "latency": {
            "b1_cold_bayer_dng": [100.0, 101.0, 100.5, 99.5, 100.0],
            "cli_recipe_dng": [45.0, 44.5, 45.2, 44.8, 45.1],
        },
        "rss": {
            "b1_cold_bayer_dng": [200.0, 201.0, 200.5, 199.5, 200.0],
        },
        "micro_benchmarks": {
            "render_benchmark_sdr_us": [12.0, 12.1, 11.9, 12.0, 12.0],
        },
        "pixel_outputs": {
            "cli_recipe_dng": str(png_path),
        },
    }


class CompareBenchTests(unittest.TestCase):
    def test_rounds_below_five_rejected_exit_2(self) -> None:
        with self.assertRaises(cb.BenchCliError):
            cb.build_ab_schedule(4)
        with self.assertRaises(cb.BenchCliError):
            cb.compare_ab_reports({"rounds": 5}, {"rounds": 5}, rounds=4)
        with self.assertRaises(cb.BenchCliError):
            cb.compare_ab_reports({"rounds": 4}, {"rounds": 4})

        for cmd in (
            [sys.executable, str(COMPARE_SCRIPT), "--rounds", "4"],
            [sys.executable, "-m", "tests.e2e_perf", "bench", "--compare", "--rounds", "4"],
            [sys.executable, "-m", "tests.e2e_perf", "bench", "--target", "compare", "--rounds", "3"],
        ):
            proc = subprocess.run(cmd, cwd=str(REPO_ROOT), capture_output=True, text=True, check=False)
            self.assertEqual(proc.returncode, 2, f"Expected exit 2 for {cmd}: stderr={proc.stderr}")

    def test_ab_alternating_schedule(self) -> None:
        self.assertEqual(
            cb.build_ab_schedule(5),
            [("A", "B"), ("B", "A"), ("A", "B"), ("B", "A"), ("A", "B")],
        )
        self.assertEqual(
            cb.build_ab_schedule(6),
            [("A", "B"), ("B", "A"), ("A", "B"), ("B", "A"), ("A", "B"), ("B", "A")],
        )

    def test_latency_exact_threshold_boundaries(self) -> None:
        # +4.9% / +10 ms -> PASS (base=204.0816, delta=10.0 => +4.9%)
        base_1 = [204.0816] * 5
        head_1 = [214.0816] * 5
        res_1 = cb.evaluate_latency_metric("lat_4_9pct_10ms", base_1, head_1)
        self.assertTrue(res_1["passed"], res_1)

        # +6.0% / +1.9 ms -> PASS (base=31.6667, delta=1.9 => +6.0%)
        base_2 = [31.6667] * 5
        head_2 = [33.5667] * 5
        res_2 = cb.evaluate_latency_metric("lat_6pct_1_9ms", base_2, head_2)
        self.assertTrue(res_2["passed"], res_2)

        # +5.1% / +2.1 ms -> FAIL (base=41.1765, delta=2.1 => +5.1%)
        base_3 = [41.1765] * 5
        head_3 = [43.2765] * 5
        res_3 = cb.evaluate_latency_metric("lat_5_1pct_2_1ms", base_3, head_3)
        self.assertFalse(res_3["passed"], res_3)

        # Exact boundary +5.0% / +10 ms -> PASS (strict >)
        self.assertTrue(cb.evaluate_latency_metric("lat_exact_5pct", [200.0] * 5, [210.0] * 5)["passed"])
        # Exact boundary +10% / +2.0 ms -> PASS (strict >)
        self.assertTrue(cb.evaluate_latency_metric("lat_exact_2ms", [20.0] * 5, [22.0] * 5)["passed"])

    def test_rss_exact_threshold_boundaries(self) -> None:
        # +4.9% / +50 MiB -> PASS (base=1020.4082, delta=50.0 => +4.9%)
        res_1 = cb.evaluate_rss_metric("rss_4_9pct_50mib", [1020.4082] * 5, [1070.4082] * 5)
        self.assertTrue(res_1["passed"], res_1)

        # +6.0% / +31.9 MiB -> PASS (base=531.6667, delta=31.9 => +6.0%)
        res_2 = cb.evaluate_rss_metric("rss_6pct_31_9mib", [531.6667] * 5, [563.5667] * 5)
        self.assertTrue(res_2["passed"], res_2)

        # +5.1% / +32.1 MiB -> FAIL (base=629.4118, delta=32.1 => +5.1%)
        res_3 = cb.evaluate_rss_metric("rss_5_1pct_32_1mib", [629.4118] * 5, [661.5118] * 5)
        self.assertFalse(res_3["passed"], res_3)

        # Exact boundary checks (strict >)
        self.assertTrue(cb.evaluate_rss_metric("rss_exact_5pct", [1000.0] * 5, [1050.0] * 5)["passed"])
        self.assertTrue(cb.evaluate_rss_metric("rss_exact_32mib", [200.0] * 5, [232.0] * 5)["passed"])

    def test_microbenchmark_exact_threshold_boundaries(self) -> None:
        self.assertTrue(cb.evaluate_micro_metric("m_7_9", [100.0] * 5, [107.9] * 5)["passed"])
        self.assertTrue(cb.evaluate_micro_metric("m_8_0", [100.0] * 5, [108.0] * 5)["passed"])
        self.assertFalse(cb.evaluate_micro_metric("m_8_1", [100.0] * 5, [108.1] * 5)["passed"])
        # Sub-millisecond clock-jitter floor (min_delta_ms = 0.5)
        self.assertTrue(cb.evaluate_micro_metric("m_subms_load", [0.10] * 5, [0.12] * 5)["passed"])
        self.assertTrue(cb.evaluate_micro_metric("m_subms_crop", [0.25] * 5, [0.29] * 5)["passed"])
        self.assertTrue(cb.evaluate_micro_metric("m_subms_edge", [1.00] * 5, [1.50] * 5)["passed"])
        self.assertFalse(cb.evaluate_micro_metric("m_subms_real_fail", [1.00] * 5, [1.51] * 5)["passed"])

    def test_pixel_png_oracle_and_stdlib_fallback_without_pil(self) -> None:
        orig_import = builtins.__import__

        def _no_pil_import(name, globals=None, locals=None, fromlist=(), level=0):
            if name == "PIL" or name.startswith("PIL."):
                raise ImportError("PIL masked for pure-Python CI contract test")
            return orig_import(name, globals, locals, fromlist, level)

        with tempfile.TemporaryDirectory(prefix="rawlab_png_test_") as td:
            td_path = Path(td)
            rgb_a = bytes((i * 7) & 0xFF for i in range(4 * 4 * 3))
            rgb_b_diff = bytearray(rgb_a)
            rgb_b_diff[5] ^= 0x01  # 1-channel, 1-pixel diff

            p_a = td_path / "a.png"
            p_b_same = td_path / "b_same.png"
            p_b_diff = td_path / "b_diff.png"
            p_b_dim = td_path / "b_dim.png"
            cb.encode_png_rgb8_stdlib(p_a, 4, 4, rgb_a)
            cb.encode_png_rgb8_stdlib(p_b_same, 4, 4, rgb_a)
            cb.encode_png_rgb8_stdlib(p_b_diff, 4, 4, bytes(rgb_b_diff))
            cb.encode_png_rgb8_stdlib(p_b_dim, 2, 8, rgb_a)

            # 8-bit RGBA & 16-bit RGB PNGs + scanline filters 1..4
            p_rgba8 = td_path / "rgba8_paeth.png"
            rgba_row0 = bytes([10, 20, 30, 255, 40, 50, 60, 128])
            rgba_row1 = bytes([70, 80, 90, 255, 100, 110, 120, 64])
            # Filter 0 on row0, Filter 2 (Up) on row1: raw = (row1 - row0) & 0xFF
            up_row1 = bytes((b - a) & 0xFF for a, b in zip(rgba_row0, rgba_row1))
            _write_custom_png(p_rgba8, 2, 2, 8, 6, [(0, rgba_row0), (2, up_row1)])

            p_rgb16 = td_path / "rgb16.png"
            row16 = struct.pack(">HHHHHH", 10 << 8, 20 << 8, 30 << 8, 40 << 8, 50 << 8, 60 << 8)
            _write_custom_png(p_rgb16, 2, 1, 16, 2, [(0, row16)])

            with mock.patch.object(builtins, "__import__", side_effect=_no_pil_import):
                r_same = cb.evaluate_pixel_check("same", p_a, p_b_same)
                self.assertTrue(r_same["passed"], r_same)
                self.assertEqual(r_same["max_diff"], 0)
                self.assertEqual(r_same["rmse_u8"], 0.0)

                r_diff = cb.evaluate_pixel_check("diff", p_a, p_b_diff)
                self.assertFalse(r_diff["passed"], r_diff)
                self.assertEqual(r_diff["max_diff"], 1)
                self.assertGreater(r_diff["rmse_u8"], 0.0)

                r_dim = cb.evaluate_pixel_check("dim", p_a, p_b_dim)
                self.assertFalse(r_dim["passed"], r_dim)
                self.assertIn("Dimension mismatch", r_dim["reason"])

                r_miss = cb.evaluate_pixel_check("miss", p_a, td_path / "missing.png")
                self.assertFalse(r_miss["passed"], r_miss)
                self.assertEqual(r_miss["reason"], "missing_output")

                w4, h4, d_rgba = cb.decode_png_rgb8_stdlib(p_rgba8)
                self.assertEqual((w4, h4), (2, 2))
                self.assertEqual(d_rgba, bytes([10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120]))

                w16, h16, d_rgb16 = cb.decode_png_rgb8_stdlib(p_rgb16)
                self.assertEqual((w16, h16), (2, 1))
                self.assertEqual(d_rgb16, bytes([10, 20, 30, 40, 50, 60]))

    def test_release_build_dir_fail_closed(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab_cmake_chk_") as td:
            td_path = Path(td)
            empty_dir = td_path / "missing"
            empty_dir.mkdir()
            with self.assertRaises(cb.BenchCliError):
                cb.verify_release_build_dir(empty_dir)

            dbg_dir = td_path / "debug"
            dbg_dir.mkdir()
            (dbg_dir / "CMakeCache.txt").write_text("CMAKE_BUILD_TYPE:STRING=Debug\n", encoding="utf-8")
            with self.assertRaises(cb.BenchCliError):
                cb.verify_release_build_dir(dbg_dir)

            rel_dir = td_path / "release"
            rel_dir.mkdir()
            (rel_dir / "CMakeCache.txt").write_text("CMAKE_BUILD_TYPE:STRING=Release\n", encoding="utf-8")
            self.assertEqual(cb.verify_release_build_dir(rel_dir), rel_dir)

            proc = subprocess.run(
                [sys.executable, str(COMPARE_SCRIPT), "--base-build-dir", str(dbg_dir), "--head-build-dir", str(rel_dir), "--rounds", "5"],
                cwd=str(REPO_ROOT), capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 2, proc.stderr)

    def test_cli_json_pass_and_injected_regressions_exit_1(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab_cli_ab_") as td:
            td_path = Path(td)
            rgb = bytes((i * 11) & 0xFF for i in range(4 * 4 * 3))
            base_rep = _make_synthetic_report(td_path, "base", rgb)
            head_rep = _make_synthetic_report(td_path, "head", rgb)
            base_json = td_path / "base.json"
            head_json = td_path / "head.json"
            base_json.write_text(json.dumps(base_rep), encoding="utf-8")
            head_json.write_text(json.dumps(head_rep), encoding="utf-8")

            # Passing comparison via `python3 -m tests.e2e_perf bench --compare`
            out_json = td_path / "out_pass.json"
            proc_ok = subprocess.run(
                [
                    sys.executable, "-m", "tests.e2e_perf", "bench", "--compare",
                    "--base-json", str(base_json), "--head-json", str(head_json),
                    "--rounds", "5", "--json-out", str(out_json),
                ],
                cwd=str(REPO_ROOT), capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc_ok.returncode, 0, proc_ok.stderr)
            payload_ok = json.loads(out_json.read_text(encoding="utf-8"))
            self.assertTrue(payload_ok["ok"])
            self.assertEqual(payload_ok["failures"], [])
            self.assertEqual(len(payload_ok["schedule"]), 5)

            # Injected regression for all 4 categories -> exit 1 with exact failure listed
            expected_metric = {
                "latency": "b1_cold_bayer_dng",
                "rss": "b1_cold_bayer_dng",
                "micro": "render_benchmark_sdr_us",
                "pixel": "cli_recipe_dng",
            }
            for kind, metric_name in expected_metric.items():
                proc_fail = subprocess.run(
                    [
                        sys.executable, str(COMPARE_SCRIPT),
                        "--base-json", str(base_json), "--head-json", str(head_json),
                        "--rounds", "5", "--inject-regression", kind,
                    ],
                    cwd=str(REPO_ROOT), capture_output=True, text=True, check=False,
                )
                self.assertEqual(proc_fail.returncode, 1, f"Expected exit 1 for {kind}: {proc_fail.stderr}")
                payload_fail = json.loads(proc_fail.stdout)
                self.assertFalse(payload_fail["ok"])
                self.assertTrue(
                    any(f["category"] == kind and f["metric"] == metric_name for f in payload_fail["failures"]),
                    f"Missing expected failure ({kind}, {metric_name}) in {payload_fail['failures']}",
                )

    def test_full_suite_isolates_build_and_bench_bin_env(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab_full_env_") as td:
            td_path = Path(td)
            bdir_a = td_path / "build_a"
            bdir_b = td_path / "build_b"
            bin_a = td_path / "bin_a"
            bin_b = td_path / "bin_b"
            for d in (bdir_a, bdir_b, bin_a, bin_b):
                d.mkdir(parents=True)
            for bdir in (bdir_a, bdir_b):
                (bdir / "CMakeCache.txt").write_text("CMAKE_BUILD_TYPE:STRING=Release\n", encoding="utf-8")
            for bbin in (bin_a, bin_b):
                (bbin / "rawlab_perf_driver").write_text("#!/bin/sh\n", encoding="utf-8")
                (bbin / "mac_perf_bench").write_text("#!/bin/sh\n", encoding="utf-8")

            seen_envs: list[tuple[str, str]] = []

            def _fake_subprocess_run(cmd, cwd=None, env=None, **kwargs):
                cmd_str = " ".join(str(x) for x in cmd)
                if "run_mac_baseline.py" in cmd_str:
                    out_idx = cmd.index("--json-out") + 1
                    Path(cmd[out_idx]).write_text(json.dumps({"benchmarks": {"B1_COLD_DECODE_DEV": {"x": {"stats": {"samples_ms": [10.0]}, "max_rss_mib": 20.0}}}}), encoding="utf-8")
                    seen_envs.append((env["RAWLAB_BUILD_DIR"], env["RAWLAB_E2E_BENCH_BIN_DIR"]))
                return mock.MagicMock(returncode=0, stdout="", stderr="")

            args = cb._build_arg_parser().parse_args([
                "--base-build-dir", str(bdir_a), "--head-build-dir", str(bdir_b),
                "--base-bench-bin-dir", str(bin_a), "--head-bench-bin-dir", str(bin_b),
                "--rounds", "5", "--suite", "full",
            ])
            with (
                mock.patch.object(cb.subprocess, "run", side_effect=_fake_subprocess_run),
                mock.patch.object(cb, "_run_quick_round_for_side"),
            ):
                res, _ = cb.run_live_ab(args, REPO_ROOT)

            self.assertTrue(res["ok"], res)
            self.assertEqual(len(seen_envs), 10)
            self.assertEqual(seen_envs[0], (str(bdir_a.resolve()), str(bin_a.resolve())))
            self.assertEqual(seen_envs[1], (str(bdir_b.resolve()), str(bin_b.resolve())))
            self.assertEqual(seen_envs[2], (str(bdir_b.resolve()), str(bin_b.resolve())))
            self.assertEqual(seen_envs[3], (str(bdir_a.resolve()), str(bin_a.resolve())))


if __name__ == "__main__":
    unittest.main()
