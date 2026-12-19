#!/usr/bin/env python3
"""R-PERF-2 A/B performance, RSS, microbenchmark, and pixel-equivalence comparator."""

from __future__ import annotations

import argparse
from contextlib import ExitStack
import copy
import json
import os
from pathlib import Path
import platform
import re
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
import time
from typing import Any
import zlib

_REPO_ROOT = Path(__file__).resolve().parents[2]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tests.e2e_perf.config import resolve_build_repo_root, resolve_common_root  # noqa: E402
from tests.e2e_perf.drivers import image_oracle  # noqa: E402

SCHEMA_VERSION = 1
MIN_ROUNDS = 5
LATENCY_MAX_DELTA_PCT = 5.0
LATENCY_MIN_DELTA_MS = 2.0
RSS_MAX_DELTA_PCT = 5.0
RSS_MIN_DELTA_MIB = 32.0
MICRO_MAX_DELTA_PCT = 8.0
MICRO_MIN_DELTA_MS = 0.5
DEFAULT_MAX_PIXEL_DIFF = 0
DEFAULT_MAX_PIXEL_RMSE = 0.0
_PNG_SIG = b"\x89PNG\r\n\x1a\n"


class BenchCliError(Exception):
    """Invalid CLI arguments, missing/non-Release build, or runtime failure (exit 2)."""


def build_ab_schedule(rounds: int) -> list[tuple[str, str]]:
    if rounds < MIN_ROUNDS:
        raise BenchCliError(f"--rounds must be >= {MIN_ROUNDS}, got {rounds}")
    return [("A", "B") if (r % 2 == 0) else ("B", "A") for r in range(rounds)]


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def _unfilter_scanline(ftype: int, raw: bytes, prev: bytes, bpp: int) -> bytes:
    if ftype == 0:
        return raw
    out = bytearray(len(raw))
    for i, val in enumerate(raw):
        left = out[i - bpp] if i >= bpp else 0
        if ftype == 1:
            out[i] = (val + left) & 0xFF
        elif ftype == 2:
            out[i] = (val + prev[i]) & 0xFF
        elif ftype == 3:
            out[i] = (val + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            up_left = prev[i - bpp] if i >= bpp else 0
            out[i] = (val + _paeth(left, prev[i], up_left)) & 0xFF
        else:
            raise ValueError(f"Unsupported PNG scanline filter type: {ftype}")
    return bytes(out)


def _row_to_rgb8(row: bytes, width: int, bit_depth: int, color_type: int) -> bytes:
    step = 1 if bit_depth == 8 else 2
    if bit_depth == 8 and color_type == 2:
        return row
    out = bytearray(width * 3)
    if color_type == 2:
        for x in range(width):
            out[x * 3 : x * 3 + 3] = (row[x * 6], row[x * 6 + 2], row[x * 6 + 4])
    elif color_type == 6:
        px = 4 * step
        for x in range(width):
            si = x * px
            out[x * 3 : x * 3 + 3] = (row[si], row[si + step], row[si + 2 * step])
    elif color_type in (0, 4):
        px = step if color_type == 0 else 2 * step
        for x in range(width):
            v = row[x * px]
            out[x * 3 : x * 3 + 3] = (v, v, v)
    else:
        raise ValueError(f"Unsupported PNG color_type={color_type}")
    return bytes(out)


def decode_png_rgb8_stdlib(path: Path) -> tuple[int, int, bytes]:
    """Pure-Python stdlib PNG decoder supporting 8/16-bit RGB/RGBA/Gray PNGs."""
    data = path.read_bytes()
    if len(data) < 8 or data[:8] != _PNG_SIG:
        raise ValueError(f"Invalid PNG signature: {path}")
    pos, ihdr, idat_parts = 8, None, []
    while pos + 12 <= len(data):
        length = struct.unpack(">I", data[pos : pos + 4])[0]
        ctype = data[pos + 4 : pos + 8]
        cend = pos + 8 + length
        if cend + 4 > len(data):
            raise ValueError(f"Truncated PNG chunk in {path}")
        cdata = data[pos + 8 : cend]
        pos = cend + 4
        if ctype == b"IHDR":
            ihdr = struct.unpack(">IIBBBBB", cdata)
        elif ctype == b"IDAT":
            idat_parts.append(cdata)
        elif ctype == b"IEND":
            break
    if ihdr is None or not idat_parts:
        raise ValueError(f"Missing IHDR/IDAT in PNG: {path}")
    width, height, bit_depth, color_type, comp, flt, interlace = ihdr
    if width <= 0 or height <= 0 or comp != 0 or flt != 0 or interlace != 0:
        raise ValueError(f"Unsupported PNG header in {path}: {ihdr}")
    if bit_depth not in (8, 16) or color_type not in (0, 2, 4, 6):
        raise ValueError(f"Unsupported PNG bit_depth={bit_depth}, color_type={color_type}")
    bpp = {0: 1, 2: 3, 4: 2, 6: 4}[color_type] * (bit_depth // 8)
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    if len(raw) != height * (1 + stride):
        raise ValueError(f"PNG payload size mismatch in {path}: {len(raw)} != {height * (1 + stride)}")
    rgb_rows, prev = bytearray(), bytes(stride)
    for y in range(height):
        off = y * (1 + stride)
        cur = _unfilter_scanline(raw[off], raw[off + 1 : off + 1 + stride], prev, bpp)
        rgb_rows.extend(_row_to_rgb8(cur, width, bit_depth, color_type))
        prev = cur
    return width, height, bytes(rgb_rows)


def encode_png_rgb8_stdlib(path: Path, width: int, height: int, rgb_bytes: bytes) -> None:
    """Minimal pure-Python RGB8 PNG writer."""
    if len(rgb_bytes) != width * height * 3:
        raise ValueError("RGB8 buffer size mismatch")

    def _chunk(ctype: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)

    stride = width * 3
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw.extend(rgb_bytes[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(_PNG_SIG + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + _chunk(b"IEND", b""))


def decode_image_rgb8_with_fallback(path: Path) -> tuple[int, int, bytes]:
    try:
        return image_oracle.decode_image_rgb8(path)
    except ImportError:
        if path.suffix.lower() == ".png":
            return decode_png_rgb8_stdlib(path)
        raise


def compare_pixel_files(path_a: Path, path_b: Path) -> image_oracle.PixelCompareResult:
    try:
        return image_oracle.compare_image_files(path_a, path_b)
    except ImportError:
        wa, ha, ba = decode_image_rgb8_with_fallback(path_a)
        wb, hb, bb = decode_image_rgb8_with_fallback(path_b)
        if (wa, ha) != (wb, hb):
            raise ValueError(f"Dimension mismatch: {path_a} ({wa}x{ha}) vs {path_b} ({wb}x{hb})")
        return image_oracle.compare_rgb8(ba, bb, wa, ha, channels=3)


def _safe_delta_pct(base_val: float, delta_val: float) -> float:
    if base_val > 0.0:
        return (delta_val / base_val) * 100.0
    return float("inf") if delta_val > 0.0 else (float("-inf") if delta_val < 0.0 else 0.0)


def _round_pct(val: float) -> float:
    return val if abs(val) == float("inf") else round(val, 4)


def evaluate_latency_metric(
    name: str,
    base_samples: list[float],
    head_samples: list[float],
    max_delta_pct: float = LATENCY_MAX_DELTA_PCT,
    min_delta_ms: float = LATENCY_MIN_DELTA_MS,
) -> dict[str, Any]:
    if not base_samples or not head_samples:
        raise BenchCliError(f"Empty latency samples for metric {name!r}")
    base_p50 = float(statistics.median(base_samples))
    head_p50 = float(statistics.median(head_samples))
    delta_ms = head_p50 - base_p50
    delta_pct = _safe_delta_pct(base_p50, delta_ms)
    passed = not (delta_pct > max_delta_pct and delta_ms > min_delta_ms)
    return {
        "metric": name, "base_p50_ms": round(base_p50, 4), "head_p50_ms": round(head_p50, 4),
        "delta_ms": round(delta_ms, 4), "delta_pct": _round_pct(delta_pct),
        "n_base": len(base_samples), "n_head": len(head_samples), "passed": passed,
    }


def evaluate_rss_metric(
    name: str,
    base_samples: list[float],
    head_samples: list[float],
    max_delta_pct: float = RSS_MAX_DELTA_PCT,
    min_delta_mib: float = RSS_MIN_DELTA_MIB,
) -> dict[str, Any]:
    if not base_samples or not head_samples:
        raise BenchCliError(f"Empty RSS samples for metric {name!r}")
    base_p50 = float(statistics.median(base_samples))
    head_p50 = float(statistics.median(head_samples))
    delta_mib = head_p50 - base_p50
    delta_pct = _safe_delta_pct(base_p50, delta_mib)
    passed = not (delta_pct > max_delta_pct and delta_mib > min_delta_mib)
    return {
        "metric": name, "base_p50_mib": round(base_p50, 4), "head_p50_mib": round(head_p50, 4),
        "delta_mib": round(delta_mib, 4), "delta_pct": _round_pct(delta_pct),
        "n_base": len(base_samples), "n_head": len(head_samples), "passed": passed,
    }


def evaluate_micro_metric(
    name: str,
    base_samples: list[float],
    head_samples: list[float],
    max_delta_pct: float = MICRO_MAX_DELTA_PCT,
    min_delta_ms: float = MICRO_MIN_DELTA_MS,
) -> dict[str, Any]:
    if not base_samples or not head_samples:
        raise BenchCliError(f"Empty microbenchmark samples for metric {name!r}")
    base_p50 = float(statistics.median(base_samples))
    head_p50 = float(statistics.median(head_samples))
    delta_val = head_p50 - base_p50
    delta_pct = _safe_delta_pct(base_p50, delta_val)
    passed = not (delta_pct > max_delta_pct and delta_val > min_delta_ms)
    return {
        "metric": name, "base_p50": round(base_p50, 6), "head_p50": round(head_p50, 6),
        "delta_ms": round(delta_val, 6), "delta_pct": _round_pct(delta_pct),
        "n_base": len(base_samples), "n_head": len(head_samples), "passed": passed,
    }


def evaluate_pixel_check(
    name: str,
    base_path: Path | None,
    head_path: Path | None,
    max_diff: int = DEFAULT_MAX_PIXEL_DIFF,
    max_rmse: float = DEFAULT_MAX_PIXEL_RMSE,
) -> dict[str, Any]:
    if base_path is None or head_path is None or not base_path.is_file() or not head_path.is_file():
        return {
            "metric": name, "base_path": str(base_path) if base_path else None,
            "head_path": str(head_path) if head_path else None, "passed": False, "reason": "missing_output",
        }
    try:
        res = compare_pixel_files(base_path, head_path)
    except Exception as exc:
        return {"metric": name, "base_path": str(base_path), "head_path": str(head_path), "passed": False, "reason": str(exc)}
    passed = res.max_diff <= max_diff and res.rmse_u8 <= max_rmse
    return {
        "metric": name, "width": res.width, "height": res.height,
        "max_diff": res.max_diff, "rmse_u8": round(res.rmse_u8, 6),
        "passed": passed, "reason": None if passed else f"max_diff={res.max_diff}, rmse_u8={res.rmse_u8:.6f}",
    }


def _coerce_sample_list(val: Any) -> list[float]:
    if isinstance(val, list):
        return [float(x) for x in val]
    if isinstance(val, (int, float)):
        return [float(val)]
    if isinstance(val, dict):
        if isinstance(val.get("samples_ms"), list):
            return [float(x) for x in val["samples_ms"]]
        if isinstance(val.get("stats"), dict) and isinstance(val["stats"].get("samples_ms"), list):
            return [float(x) for x in val["stats"]["samples_ms"]]
        if "median_ms" in val:
            return [float(val["median_ms"])]
    return []


def _flatten_mac_baseline(
    node: dict[str, Any],
    latency: dict[str, list[float]],
    rss: dict[str, list[float]],
    micro: dict[str, list[float]],
    prefix: str = "",
) -> None:
    for k, v in node.items():
        if not isinstance(v, dict):
            continue
        full = f"{prefix}.{k}" if prefix else k
        if prefix.startswith("MICRO_BENCHMARKS") or k == "MICRO_BENCHMARKS":
            if isinstance(v.get("cases"), list):
                for row in v["cases"]:
                    if isinstance(row, dict) and "median_ms" in row:
                        micro[f"{full}.{row.get('size')}_{row.get('case')}"] = [float(row["median_ms"])]
            elif "stats" in v or "samples_ms" in v:
                s = _coerce_sample_list(v)
                if s:
                    micro[full] = s
            else:
                _flatten_mac_baseline(v, latency, rss, micro, full)
            continue
        s = _coerce_sample_list(v)
        if s:
            latency[full] = s
            r = _coerce_sample_list(v.get("time_l_max_rss_mib") or v.get("max_rss_mib"))
            if r:
                rss[full] = r
        else:
            _flatten_mac_baseline(v, latency, rss, micro, full)


def _extract_report_sections(
    report: dict[str, Any],
) -> tuple[dict[str, list[float]], dict[str, list[float]], dict[str, list[float]], dict[str, Path]]:
    latency, rss, micro, pixels = {}, {}, {}, {}
    for k, v in (report.get("latency") or {}).items():
        s = _coerce_sample_list(v)
        if s:
            latency[k] = s
        if isinstance(v, dict):
            r = _coerce_sample_list(v.get("max_rss_mib") or v.get("time_l_max_rss_mib"))
            if r:
                rss[k] = r
    for k, v in (report.get("rss") or report.get("max_rss_mib") or {}).items():
        s = _coerce_sample_list(v)
        if s:
            rss[k] = s
    for k, v in (report.get("micro_benchmarks") or {}).items():
        s = _coerce_sample_list(v)
        if s:
            micro[k] = s
    for k, v in (report.get("pixel_outputs") or {}).items():
        if v is not None:
            pixels[k] = Path(str(v))
    if isinstance(report.get("benchmarks"), dict):
        _flatten_mac_baseline(report["benchmarks"], latency, rss, micro)
    return latency, rss, micro, pixels


def compare_ab_reports(
    base_report: dict[str, Any],
    head_report: dict[str, Any],
    *,
    rounds: int | None = None,
    max_pixel_diff: int = DEFAULT_MAX_PIXEL_DIFF,
    max_pixel_rmse: float = DEFAULT_MAX_PIXEL_RMSE,
) -> dict[str, Any]:
    eff_rounds = rounds if rounds is not None else int(base_report.get("rounds") or head_report.get("rounds") or MIN_ROUNDS)
    if eff_rounds < MIN_ROUNDS:
        raise BenchCliError(f"rounds must be >= {MIN_ROUNDS}, got {eff_rounds}")
    for side_name, rep in (("base", base_report), ("head", head_report)):
        if "rounds" in rep and int(rep["rounds"]) < MIN_ROUNDS:
            raise BenchCliError(f"{side_name} report has rounds={rep['rounds']} < {MIN_ROUNDS}")

    b_lat, b_rss, b_micro, b_pix = _extract_report_sections(base_report)
    h_lat, h_rss, h_micro, h_pix = _extract_report_sections(head_report)

    latency_results = [evaluate_latency_metric(k, b_lat[k], h_lat[k]) for k in sorted(set(b_lat) & set(h_lat))]
    rss_results = [evaluate_rss_metric(k, b_rss[k], h_rss[k]) for k in sorted(set(b_rss) & set(h_rss))]
    micro_results = [evaluate_micro_metric(k, b_micro[k], h_micro[k]) for k in sorted(set(b_micro) & set(h_micro))]
    pixel_results = [
        evaluate_pixel_check(k, b_pix.get(k), h_pix.get(k), max_diff=max_pixel_diff, max_rmse=max_pixel_rmse)
        for k in sorted(set(b_pix) | set(h_pix))
    ]

    failures = [
        {"category": cat, **item}
        for cat, items in (("latency", latency_results), ("rss", rss_results), ("micro", micro_results), ("pixel", pixel_results))
        for item in items if not item["passed"]
    ]
    schedule = head_report.get("schedule") or base_report.get("schedule") or [list(p) for p in build_ab_schedule(eff_rounds)]
    return {
        "schema_version": SCHEMA_VERSION,
        "ok": len(failures) == 0,
        "rounds": eff_rounds,
        "schedule": schedule,
        "thresholds": {
            "latency": {"max_delta_pct": LATENCY_MAX_DELTA_PCT, "min_delta_ms": LATENCY_MIN_DELTA_MS},
            "rss": {"max_delta_pct": RSS_MAX_DELTA_PCT, "min_delta_mib": RSS_MIN_DELTA_MIB},
            "micro": {"max_delta_pct": MICRO_MAX_DELTA_PCT, "min_delta_ms": MICRO_MIN_DELTA_MS},
            "pixel": {"max_diff": max_pixel_diff, "max_rmse_u8": max_pixel_rmse},
        },
        "latency_results": latency_results,
        "rss_results": rss_results,
        "micro_results": micro_results,
        "pixel_results": pixel_results,
        "failures": failures,
    }


def apply_injected_regression(head_report: dict[str, Any], kind: str, tmp_dir: Path) -> dict[str, Any]:
    mutated = copy.deepcopy(head_report)
    if kind == "latency":
        lat = mutated.setdefault("latency", {})
        if not lat:
            raise BenchCliError("Cannot inject latency regression: no latency metrics in head report")
        k = sorted(lat)[0]
        if isinstance(lat[k], dict) and "samples_ms" in lat[k]:
            lat[k]["samples_ms"] = [float(x) * 1.25 + 10.0 for x in lat[k]["samples_ms"]]
        else:
            lat[k] = [float(x) * 1.25 + 10.0 for x in _coerce_sample_list(lat[k])]
    elif kind == "rss":
        rss = mutated.get("rss") or {}
        if rss:
            k = sorted(rss)[0]
            rss[k] = [float(x) * 1.25 + 48.0 for x in _coerce_sample_list(rss[k])]
            mutated["rss"] = rss
        else:
            lat = mutated.get("latency") or {}
            k = next((n for n in sorted(lat) if isinstance(lat[n], dict) and "max_rss_mib" in lat[n]), None)
            if k is None:
                raise BenchCliError("Cannot inject rss regression: no RSS metrics in head report")
            lat[k]["max_rss_mib"] = [float(x) * 1.25 + 48.0 for x in _coerce_sample_list(lat[k]["max_rss_mib"])]
    elif kind == "micro":
        micro = mutated.get("micro_benchmarks") or {}
        if not micro:
            raise BenchCliError("Cannot inject micro regression: no micro_benchmarks in head report")
        k = sorted(micro)[0]
        micro[k] = [float(x) * 1.25 + 1.0 for x in _coerce_sample_list(micro[k])]
    elif kind == "pixel":
        pix = mutated.get("pixel_outputs") or {}
        if not pix:
            raise BenchCliError("Cannot inject pixel regression: no pixel_outputs in head report")
        k = sorted(pix)[0]
        src = Path(str(pix[k]))
        if not src.is_file():
            raise BenchCliError(f"Cannot inject pixel regression: missing {src}")
        w, h, rgb = decode_image_rgb8_with_fallback(src)
        buf = bytearray(rgb)
        if buf:
            buf[0] ^= 0x05
        dst = tmp_dir / f"injected_{k}.png"
        encode_png_rgb8_stdlib(dst, w, h, bytes(buf))
        pix[k] = str(dst)
    else:
        raise BenchCliError(f"Unknown --inject-regression mode: {kind}")
    return mutated


def verify_release_build_dir(build_dir: Path) -> Path:
    cache_path = build_dir / "CMakeCache.txt"
    if not cache_path.is_file():
        raise BenchCliError(f"Missing CMakeCache.txt in build dir: {build_dir}")
    build_type = None
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("CMAKE_BUILD_TYPE:STRING="):
            build_type = line.split("=", 1)[1].strip()
            break
    if build_type != "Release":
        raise BenchCliError(f"Build dir {build_dir} must be Release (CMAKE_BUILD_TYPE:STRING=Release), found {build_type!r}")
    return build_dir


def _extract_dep_env_from_cache(build_dir: Path) -> dict[str, str]:
    cache_path = build_dir / "CMakeCache.txt"
    if not cache_path.is_file():
        return {}
    text = cache_path.read_text(encoding="utf-8", errors="replace")
    env: dict[str, str] = {}
    for var, pat in (("RAWLAB_DEPENDENCY_PREFIX", r"^LIBRAW_LIBRARY_DIRS:INTERNAL=(.+)$"), ("RAWLAB_LENS_PREFIX", r"^LENSFUN_LIBDIR:INTERNAL=(.+)$")):
        m = re.search(pat, text, re.MULTILINE)
        if m and not os.environ.get(var):
            cand = Path(m.group(1).strip().split(";")[0]).parent
            if cand.is_dir():
                env[var] = str(cand)
    return env


def _ensure_bench_binaries(repo_root: Path, build_dir: Path, bench_bin_dir: Path, suite: str) -> None:
    need_drv = not ((bench_bin_dir / "rawlab_perf_driver").is_file() or (build_dir / "rawlab_perf_driver").is_file())
    need_mac = suite == "full" and sys.platform == "darwin" and not (bench_bin_dir / "mac_perf_bench").is_file()
    if not need_drv and not need_mac:
        return
    if sys.platform != "darwin":
        raise BenchCliError(f"Missing rawlab_perf_driver in {bench_bin_dir} / {build_dir}")
    env = {**os.environ, **_extract_dep_env_from_cache(build_dir), "RAWLAB_BUILD_DIR": str(build_dir), "RAWLAB_E2E_BENCH_BIN_DIR": str(bench_bin_dir)}
    if suite == "quick" and not need_mac:
        script = (
            f'set -euo pipefail; ROOT="{repo_root}"; OUT_DIR="{bench_bin_dir}"; mkdir -p "$OUT_DIR"; '
            'source "$ROOT/RawLabMac/tests/lib/compile.sh"; rawlab_mac_native_env; '
            'PKG_LIBS=($(pkg-config --libs libraw_r rawlab-dng-sdk opencv4 wavelib lensfun libtiff-4)); '
            'FW="-framework AppKit -framework ImageIO -framework IOSurface -framework Metal -framework MetalKit -framework Foundation"; '
            'rawlab_mac_clangxx -std=c++17 -O2 -I"$ROOT/lutools/include" -I"$ROOT/lutools/third_party" '
            '"$ROOT/tests/e2e_perf/bench/rawlab_perf_driver.cpp" "${CORE_LINK[@]}" "${PKG_LIBS[@]}" -lc++ -lz $FW -o "$OUT_DIR/rawlab_perf_driver"; '
            'rawlab_mac_clangxx -std=c++17 -O2 -include "$ROOT/lutools/include/sony2fuji/ffi/sony2fuji_c.h" '
            '-I"$ROOT/lutools/include" -I"$ROOT/lutools/src" -I"$ROOT/lutools/third_party" '
            '"$ROOT/lutools/tests/denoise_cache_benchmark.cpp" "${CORE_LINK[@]}" "${PKG_LIBS[@]}" -lc++ -lz $FW -o "$OUT_DIR/denoise_cache_benchmark"'
        )
        res = subprocess.run(["bash", "-c", script], cwd=str(repo_root), env=env, capture_output=True, text=True, check=False)
    else:
        res = subprocess.run(["bash", str(repo_root / "tests/e2e_perf/bench/build_bench.sh")], cwd=str(repo_root), env=env, capture_output=True, text=True, check=False)
    if res.returncode != 0:
        raise BenchCliError(f"Failed building benchmark binaries:\n{res.stderr}")


def _build_git_ref_side(repo_root: Path, ref: str, side_dir: Path, suite: str, stack: ExitStack) -> dict[str, Path]:
    chk = subprocess.run(["git", "-C", str(repo_root), "rev-parse", "--verify", f"{ref}^{{commit}}"], capture_output=True, text=True, check=False)
    if chk.returncode != 0:
        raise BenchCliError(f"Invalid git ref or directory: {ref!r}")
    wt_dir, build_dir, bench_bin_dir = side_dir / "worktree", side_dir / "build", side_dir / "bin"
    side_dir.mkdir(parents=True, exist_ok=True)
    res = subprocess.run(["git", "-C", str(repo_root), "worktree", "add", "--detach", str(wt_dir), ref], capture_output=True, text=True, check=False)
    if res.returncode != 0:
        raise BenchCliError(f"git worktree add failed for {ref}: {res.stderr.strip()}")
    stack.callback(lambda: subprocess.run(["git", "-C", str(repo_root), "worktree", "remove", "--force", str(wt_dir)], capture_output=True, check=False))

    common_root = resolve_common_root(repo_root)
    env = {**os.environ, "RAWLAB_CORE_ONLY": "1", "RAWLAB_BUILD_DIR": str(build_dir), "RAWLAB_E2E_BENCH_BIN_DIR": str(bench_bin_dir)}
    arch = platform.machine()
    c_dep, c_lens = common_root / "build/macos-deps/14.0" / arch / "install", common_root / "build/lensfun/14.0" / arch / "install"
    if "RAWLAB_DEPENDENCY_PREFIX" not in env and (c_dep / "lib/pkgconfig/opencv4.pc").is_file():
        env["RAWLAB_DEPENDENCY_PREFIX"] = str(c_dep)
    if "RAWLAB_LENS_PREFIX" not in env and (c_lens / "lib/pkgconfig/lensfun.pc").is_file():
        env["RAWLAB_LENS_PREFIX"] = str(c_lens)

    if sys.platform == "darwin":
        bld = subprocess.run(["bash", str(wt_dir / "RawLabMac/build.sh")], cwd=str(wt_dir), env=env, check=False)
    else:
        bld = subprocess.run(["cmake", "-S", str(wt_dir / "lutools"), "-B", str(build_dir), "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=ON"], cwd=str(wt_dir), env=env, check=False)
        if bld.returncode == 0:
            bld = subprocess.run(["cmake", "--build", str(build_dir), "-j", str(os.cpu_count() or 4)], cwd=str(wt_dir), env=env, check=False)
    if bld.returncode != 0:
        raise BenchCliError(f"Release build failed for {ref} in {build_dir}")
    verify_release_build_dir(build_dir)
    _ensure_bench_binaries(wt_dir, build_dir, bench_bin_dir, suite)
    return {"repo_root": wt_dir, "build_dir": build_dir, "bench_bin_dir": bench_bin_dir}


def _resolve_side_env(
    repo_root: Path, ref_or_dir: str | None, explicit_build: str | None, explicit_bin: str | None, side_dir: Path, suite: str, stack: ExitStack,
) -> dict[str, Path]:
    bdir: Path | None = None
    if explicit_build:
        bdir = Path(explicit_build).expanduser().resolve()
    elif ref_or_dir and Path(ref_or_dir).expanduser().is_dir() and (Path(ref_or_dir).expanduser() / "CMakeCache.txt").is_file():
        bdir = Path(ref_or_dir).expanduser().resolve()
    if bdir is not None:
        verify_release_build_dir(bdir)
        sroot = resolve_build_repo_root(bdir, repo_root)
        bbin = Path(explicit_bin).expanduser().resolve() if explicit_bin else Path(os.environ.get("RAWLAB_E2E_BENCH_BIN_DIR", str(side_dir / "bin"))).resolve()
        _ensure_bench_binaries(sroot, bdir, bbin, suite)
        return {"repo_root": sroot, "build_dir": bdir, "bench_bin_dir": bbin}
    if not ref_or_dir:
        raise BenchCliError("Live mode requires --base/--head or --base-build-dir/--head-build-dir")
    return _build_git_ref_side(repo_root, ref_or_dir, side_dir, suite, stack)


def _run_subprocess_measured(cmd: list[str], cwd: Path, timeout: int = 300) -> tuple[str, str, float, float]:
    use_mac_time = sys.platform == "darwin" and Path("/usr/bin/time").is_file()
    run_cmd = ["/usr/bin/time", "-l", *cmd] if use_mac_time else cmd
    t0 = time.perf_counter()
    proc = subprocess.run(run_cmd, cwd=str(cwd), capture_output=True, text=True, timeout=timeout, check=False)
    wall_ms = (time.perf_counter() - t0) * 1000.0
    if proc.returncode != 0:
        raise BenchCliError(f"Subprocess failed ({proc.returncode}): {' '.join(cmd)}\n{proc.stderr}")
    rss_mib = 0.0
    if use_mac_time:
        m = re.search(r"^\s*(\d+)\s+maximum resident set size", proc.stderr, re.MULTILINE)
        if m:
            rss_mib = int(m.group(1)) / (1024.0 * 1024.0)
    return proc.stdout, proc.stderr, wall_ms, rss_mib


def _resolve_bin(build_dir: Path, bench_bin_dir: Path, name: str) -> Path | None:
    for cand in (build_dir / name, bench_bin_dir / name):
        if cand.is_file():
            return cand
    return None


def _run_micro_round(sroot: Path, bdir: Path, bbin: Path, dng_path: Path, lut_path: Path, micro: dict[str, list[float]]) -> None:
    arw_example = sroot / "lutools/examples/DSC06251.ARW"
    raw_sample = arw_example if arw_example.is_file() else dng_path
    if rb := _resolve_bin(bdir, bbin, "render_benchmark"):
        out, _, _, _ = _run_subprocess_measured([str(rb), "--json-overhead"], cwd=sroot)
        if m := re.search(r"SDR parse\+apply:\s*([0-9.]+)\s*us/call", out):
            micro.setdefault("render_benchmark_sdr_us", []).append(float(m.group(1)))
        if m := re.search(r"HDR parse\+opts:\s*([0-9.]+)\s*us/call", out):
            micro.setdefault("render_benchmark_hdr_us", []).append(float(m.group(1)))
    if rdb := _resolve_bin(bdir, bbin, "raw_decode_benchmark"):
        out, _, _, _ = _run_subprocess_measured([str(rdb), str(raw_sample), "1", "5"], cwd=sroot)
        rows = [json.loads(line) for line in out.splitlines() if line.strip().startswith("{")]
        tail = rows[1:] if len(rows) > 1 else rows
        if tail:
            micro.setdefault("raw_decode_core_load_ms", []).append(float(statistics.median(float(r["core_load_ms"]) for r in tail)))
            micro.setdefault("raw_decode_core_process_ms", []).append(float(statistics.median(float(r["core_process_without_preview_ms"]) for r in tail)))
    if gb := _resolve_bin(bdir, bbin, "geometry_benchmark"):
        geo_round: dict[str, list[float]] = {}
        for _ in range(3):
            out, _, _, _ = _run_subprocess_measured([str(gb)], cwd=sroot)
            for line in out.splitlines():
                if "," in line and not line.startswith("size,") and len(parts := line.split(",")) >= 5:
                    geo_round.setdefault(f"geometry_{parts[0]}_{parts[1]}_ms", []).append(float(parts[2]))
        for k, vals in geo_round.items():
            micro.setdefault(k, []).append(float(statistics.median(vals)))
    if dcb := _resolve_bin(bdir, bbin, "denoise_cache_benchmark"):
        dc_samples: list[float] = []
        for _ in range(3):
            out, _, wall_ms, _ = _run_subprocess_measured([str(dcb), str(raw_sample), str(lut_path)], cwd=sroot)
            m_cold = re.search(r"denoise-1600-cold\s+([0-9.]+)\s+ms", out)
            dc_samples.append(float(m_cold.group(1)) if m_cold else wall_ms)
        micro.setdefault("denoise_cache_cold_ms", []).append(float(statistics.median(dc_samples)))


def _run_quick_round_for_side(side: str, round_idx: int, env_paths: dict[str, Path], work_dir: Path, report: dict[str, Any]) -> None:
    sroot, bdir, bbin = env_paths["repo_root"], env_paths["build_dir"], env_paths["bench_bin_dir"]
    fixtures = sroot / "lutools/tests/fixtures"
    dng_path, png_path, lut_path = fixtures / "bayer-demosaic.dng", fixtures / "golden-raster.png", fixtures / "golden-flog2-look.cube"
    cli_bin, drv_bin = _resolve_bin(bdir, bbin, "sony2fuji"), _resolve_bin(bdir, bbin, "rawlab_perf_driver")
    if not cli_bin or not drv_bin:
        raise BenchCliError(f"Missing sony2fuji or rawlab_perf_driver for side {side} in {bdir} / {bbin}")
    round_dir = work_dir / f"r{round_idx}_{side}"
    round_dir.mkdir(parents=True, exist_ok=True)
    lat, rss = report["latency"], report["rss"]

    driver_cases: list[tuple[str, list[str]]] = [
        ("b1_cold_bayer_dng", ["--scenario", "b1_cold", "--input", str(dng_path), "--gpu", "off", "--intent", "preview", "--long-edge", "1024", "--repeats", "3"]),
        ("b1_cold_raster", ["--scenario", "b1_cold", "--input", str(png_path), "--raster", "--gpu", "off", "--intent", "final", "--long-edge", "0", "--repeats", "3"]),
        ("b2_drag_tone_dng", ["--scenario", "b2_drag_tone", "--input", str(dng_path), "--gpu", "off", "--long-edge", "1024", "--lut", str(lut_path), "--repeats", "5"]),
    ]
    if (arw := sroot / "lutools/examples/DSC06251.ARW").is_file():
        driver_cases.append(("b1_cold_arw_example", ["--scenario", "b1_cold", "--input", str(arw), "--gpu", "auto", "--intent", "preview", "--long-edge", "1280", "--repeats", "3"]))
    for label, extra in driver_cases:
        jout = round_dir / f"{label}.json"
        _, _, wall_ms, tl_rss = _run_subprocess_measured([str(drv_bin), "--repo-root", str(sroot), "--json-out", str(jout), *extra], cwd=sroot)
        data = json.loads(jout.read_text(encoding="utf-8"))
        lat.setdefault(label, []).append(float(data.get("stats", {}).get("median_ms", wall_ms)))
        rss.setdefault(label, []).append(max(tl_rss, float(data.get("max_rss_mib", 0.0))))

    cli_cases = (
        ("cli_recipe_dng", dng_path, "raw", {"exposure": {"mode": "preview", "ev": 0.2}, "white_balance": {"mode": "temperature", "temperature_kelvin": 6200, "tint": 0}, "look": {"path": str(lut_path), "strength": 1.0}, "tone": {"contrast": 1.08, "saturation": 1.05, "highlights": -0.2, "shadows": 0.25}}),
        ("cli_recipe_raster", png_path, "raster", {"exposure": {"mode": "sensor", "ev": 0.0}, "white_balance": {"mode": "none"}, "look": {"path": str(lut_path), "strength": 1.0}}),
    )
    for label, inp, inp_type, edits in cli_cases:
        out_png, rec_path = round_dir / f"{label}.png", round_dir / f"{label}_recipe.json"
        rec_path.write_text(json.dumps({"schema_version": 5, "processing": {"family": "rawlab", "version": 3, "quality": "standard"}, "input": {"path": str(inp), "type": inp_type}, "edits": edits, "output": {"path": str(out_png), "format": "png"}}), encoding="utf-8")
        cli_walls, cli_rss = [], []
        for _ in range(3):
            _, _, wall_ms, tl_rss = _run_subprocess_measured([str(cli_bin), "--recipe", str(rec_path), "--json"], cwd=sroot)
            cli_walls.append(wall_ms)
            cli_rss.append(tl_rss)
        lat.setdefault(label, []).append(float(statistics.median(cli_walls)))
        rss.setdefault(label, []).append(float(statistics.median(cli_rss)))
        if round_idx == 0:
            report["pixel_outputs"][label] = str(out_png)
    _run_micro_round(sroot, bdir, bbin, dng_path, lut_path, report["micro_benchmarks"])


def run_live_ab(args: argparse.Namespace, repo_root: Path) -> tuple[dict[str, Any], dict[str, Any]]:
    schedule = build_ab_schedule(args.rounds)
    run_dir = repo_root / ".cache/tmp/e2e_perf/compare" / f"{time.strftime('%Y%m%d_%H%M%S')}_{os.getpid()}"
    run_dir.mkdir(parents=True, exist_ok=True)
    with ExitStack() as stack:
        stack.callback(lambda: shutil.rmtree(run_dir, ignore_errors=True))
        envs = {
            "A": _resolve_side_env(repo_root, args.base, args.base_build_dir, args.base_bench_bin_dir, run_dir / "a", args.suite, stack),
            "B": _resolve_side_env(repo_root, args.head, args.head_build_dir, args.head_bench_bin_dir, run_dir / "b", args.suite, stack),
        }
        reports = {
            s: {"rounds": args.rounds, "schedule": [list(p) for p in schedule], "latency": {}, "rss": {}, "micro_benchmarks": {}, "pixel_outputs": {}}
            for s in ("A", "B")
        }
        for side in ("A", "B"):
            warmup_rep: dict[str, Any] = {"latency": {}, "rss": {}, "micro_benchmarks": {}, "pixel_outputs": {}}
            _run_quick_round_for_side(side, -1, envs[side], run_dir / "warmup", warmup_rep)
        for round_idx, pair in enumerate(schedule):
            for side in pair:
                if args.suite == "full":
                    bjson = run_dir / f"full_r{round_idx}_{side}.json"
                    cmd = [sys.executable, str(envs[side]["repo_root"] / "tests/e2e_perf/bench/run_mac_baseline.py"), "--json-out", str(bjson)]
                    if args.skip_ai:
                        cmd.append("--skip-ai")
                    full_env = {
                        **os.environ,
                        **_extract_dep_env_from_cache(envs[side]["build_dir"]),
                        "RAWLAB_BUILD_DIR": str(envs[side]["build_dir"]),
                        "RAWLAB_E2E_BENCH_BIN_DIR": str(envs[side]["bench_bin_dir"]),
                    }
                    if subprocess.run(cmd, cwd=str(envs[side]["repo_root"]), env=full_env, check=False).returncode != 0 or not bjson.is_file():
                        raise BenchCliError(f"Full baseline failed on round {round_idx} side {side}")
                    f_lat, f_rss, f_micro, _ = _extract_report_sections(json.loads(bjson.read_text(encoding="utf-8")))
                    for dst, src in ((reports[side]["latency"], f_lat), (reports[side]["rss"], f_rss), (reports[side]["micro_benchmarks"], f_micro)):
                        for k, vals in src.items():
                            dst.setdefault(k, []).extend(vals)
                _run_quick_round_for_side(side, round_idx, envs[side], run_dir / "work", reports[side])
        if args.inject_regression:
            reports["B"] = apply_injected_regression(reports["B"], args.inject_regression, run_dir / "inject")
        result = compare_ab_reports(reports["A"], reports["B"], rounds=args.rounds, max_pixel_diff=args.max_pixel_diff, max_pixel_rmse=args.max_pixel_rmse)
        return result, reports


def _build_arg_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="R-PERF-2 A/B performance, RSS, microbenchmark, and pixel comparator.")
    p.add_argument("--base", default=None, help="Base git ref or build directory (side A)")
    p.add_argument("--head", default=None, help="Head git ref or build directory (side B)")
    p.add_argument("--base-build-dir", default=None, help="Explicit Release CMake build directory for side A")
    p.add_argument("--head-build-dir", default=None, help="Explicit Release CMake build directory for side B")
    p.add_argument("--base-bench-bin-dir", default=None, help="Benchmark bin directory for side A")
    p.add_argument("--head-bench-bin-dir", default=None, help="Benchmark bin directory for side B")
    p.add_argument("--base-json", default=None, help="Pre-captured/synthetic JSON report for side A")
    p.add_argument("--head-json", default=None, help="Pre-captured/synthetic JSON report for side B")
    p.add_argument("--rounds", type=int, default=MIN_ROUNDS, help="Alternating A/B rounds (must be >= 5)")
    p.add_argument("--suite", choices=("quick", "full"), default="quick", help="Benchmark suite (default: quick)")
    p.add_argument("--json-out", default=None, help="Write comparison JSON report to path")
    p.add_argument("--inject-regression", choices=("latency", "rss", "micro", "pixel"), default=None)
    p.add_argument("--max-pixel-diff", type=int, default=DEFAULT_MAX_PIXEL_DIFF)
    p.add_argument("--max-pixel-rmse", type=float, default=DEFAULT_MAX_PIXEL_RMSE)
    p.add_argument("--skip-ai", action="store_true", help="Skip AI DualDn in --suite full")
    return p


def main(argv: list[str] | None = None) -> int:
    args = _build_arg_parser().parse_args(argv)
    try:
        build_ab_schedule(args.rounds)
        if args.base_json or args.head_json:
            if not (args.base_json and args.head_json):
                raise BenchCliError("Both --base-json and --head-json are required in JSON comparison mode")
            base_path, head_path = Path(args.base_json), Path(args.head_json)
            if not base_path.is_file() or not head_path.is_file():
                raise BenchCliError(f"Missing JSON input: base={base_path}, head={head_path}")
            base_rep = json.loads(base_path.read_text(encoding="utf-8"))
            head_rep = json.loads(head_path.read_text(encoding="utf-8"))
            with tempfile.TemporaryDirectory(prefix="rawlab_cmp_json_") as td:
                if args.inject_regression:
                    head_rep = apply_injected_regression(head_rep, args.inject_regression, Path(td))
                result = compare_ab_reports(base_rep, head_rep, rounds=args.rounds, max_pixel_diff=args.max_pixel_diff, max_pixel_rmse=args.max_pixel_rmse)
        else:
            result, _ = run_live_ab(args, _REPO_ROOT)

        payload_text = json.dumps(result, indent=2) + "\n"
        if args.json_out:
            out_path = Path(args.json_out)
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_text(payload_text, encoding="utf-8")
        print(payload_text, end="")
        return 0 if result["ok"] else 1
    except BenchCliError as exc:
        print(f"compare_bench error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
