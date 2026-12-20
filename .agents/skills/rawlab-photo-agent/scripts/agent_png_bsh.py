"""Pure-stdlib 8/16-bit PNG decoder and B->S->H quantitative diagnostics."""

from __future__ import annotations

import colorsys
import math
import struct
import zlib
from pathlib import Path
from typing import Any

from agent_discovery import HSL_CHANNELS, AgentError


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def _unfilter_row(ftype: int, src: memoryview, prev: bytearray, row_bytes: int, bpp: int, path: str | Path) -> bytearray:
    cur = bytearray(src)
    if ftype == 0:
        return cur
    if ftype == 1:
        for i in range(bpp, row_bytes):
            cur[i] = (cur[i] + cur[i - bpp]) & 0xFF
        return cur
    if ftype == 2:
        for i in range(row_bytes):
            cur[i] = (cur[i] + prev[i]) & 0xFF
        return cur
    if ftype == 3:
        for i in range(row_bytes):
            left = cur[i - bpp] if i >= bpp else 0
            cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
        return cur
    if ftype == 4:
        for i in range(row_bytes):
            left = cur[i - bpp] if i >= bpp else 0
            up_left = prev[i - bpp] if i >= bpp else 0
            cur[i] = (cur[i] + _paeth(left, prev[i], up_left)) & 0xFF
        return cur
    raise AgentError("invalid_png", f"Unknown PNG filter type {ftype} in {path}")


def decode_png(path: str | Path) -> tuple[int, int, int, int, list[bytearray]]:
    with open(path, "rb") as fh:
        data = fh.read()
    if len(data) < 8 or data[:8] != b"\x89PNG\r\n\x1a\n":
        raise AgentError("invalid_png", f"File is not a PNG: {path}")

    pos = 8
    width = height = bit_depth = color_type = compression = filt_method = interlace = 0
    saw_ihdr = False
    idat_parts: list[bytes] = []
    while pos + 8 <= len(data):
        length = struct.unpack_from(">I", data, pos)[0]
        ctype = data[pos + 4 : pos + 8]
        p_start = pos + 8
        p_end = p_start + length
        if p_end + 4 > len(data):
            raise AgentError("invalid_png", f"Truncated PNG chunk in {path}")
        payload = data[p_start:p_end]
        pos = p_end + 4
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, compression, filt_method, interlace = struct.unpack(">IIBBBBB", payload)
            saw_ihdr = True
        elif ctype == b"IDAT":
            idat_parts.append(payload)
        elif ctype == b"IEND":
            break

    if not saw_ihdr or width <= 0 or height <= 0:
        raise AgentError("invalid_png", f"Missing or invalid IHDR in {path}")
    if compression != 0 or filt_method != 0 or interlace != 0:
        raise AgentError("unsupported_png", f"Unsupported PNG flags (interlace={interlace}) in {path}")
    if bit_depth not in (8, 16) or color_type not in (0, 2, 6):
        raise AgentError("unsupported_png", f"Unsupported PNG bit_depth={bit_depth} color_type={color_type}")

    channels = {0: 1, 2: 3, 6: 4}[color_type]
    bpp = channels * (bit_depth // 8)
    row_bytes = width * bpp
    raw = zlib.decompress(b"".join(idat_parts))
    if len(raw) < height * (1 + row_bytes):
        raise AgentError("invalid_png", f"Decompressed IDAT shorter than expected in {path}")

    rows: list[bytearray] = []
    prev = bytearray(row_bytes)
    mv = memoryview(raw)
    offset = 0
    for _ in range(height):
        ftype = mv[offset]
        src = mv[offset + 1 : offset + 1 + row_bytes]
        offset += 1 + row_bytes
        cur = _unfilter_row(ftype, src, prev, row_bytes, bpp, path)
        rows.append(cur)
        prev = cur
    return width, height, bit_depth, channels, rows


def _pixel_rgb(row: bytearray, x: int, bit_depth: int, channels: int, bpp: int) -> tuple[float, float, float]:
    off = x * bpp
    if bit_depth == 16:
        if channels == 1:
            g = ((row[off] << 8) | row[off + 1]) / 65535.0
            return (g, g, g)
        r = ((row[off] << 8) | row[off + 1]) / 65535.0
        g = ((row[off + 2] << 8) | row[off + 3]) / 65535.0
        b = ((row[off + 4] << 8) | row[off + 5]) / 65535.0
        return (r, g, b)
    if channels == 1:
        g = row[off] / 255.0
        return (g, g, g)
    return (row[off] / 255.0, row[off + 1] / 255.0, row[off + 2] / 255.0)


def _nearest_hsl_channel(hue_deg: float) -> str:
    best_name = "red"
    best_dist = 999.0
    for name, center in HSL_CHANNELS:
        d = abs(hue_deg - center)
        if d > 180.0:
            d = 360.0 - d
        if d < best_dist:
            best_dist = d
            best_name = name
    return best_name


def parse_sample_arg(raw_arg: str) -> tuple[float, float, str]:
    parts = [p.strip() for p in raw_arg.split(",")]
    if len(parts) not in (2, 3):
        raise AgentError("invalid_argument", f"Invalid --sample '{raw_arg}'. Expected 'x,y' or 'x,y,label' in [0,1].")
    try:
        x = float(parts[0])
        y = float(parts[1])
    except ValueError as exc:
        raise AgentError("invalid_argument", f"Invalid coordinates in --sample '{raw_arg}'.") from exc
    if not (0.0 <= x <= 1.0 and 0.0 <= y <= 1.0):
        raise AgentError("invalid_argument", f"Sample coordinates out of [0,1] in '{raw_arg}'.")
    label = parts[2] if len(parts) == 3 and parts[2] else f"point_{x:.2f}_{y:.2f}"
    return (x, y, label)


def _pct_at(arr: list[float], q: float) -> float:
    if not arr:
        return 0.0
    idx = min(len(arr) - 1, max(0, int(round(q * (len(arr) - 1)))))
    return round(arr[idx], 4)


def _accumulate_bsh_stats(
    width: int,
    height: int,
    bit_depth: int,
    channels: int,
    rows: list[bytearray],
) -> dict[str, Any]:
    bpp = channels * (bit_depth // 8)
    stride = max(1, max(width, height) // 360)
    lumas: list[float] = []
    sats: list[float] = []
    counts = {
        "blacks": 0, "shadows": 0, "midtones": 0, "lights": 0, "highlights": 0,
        "shadow_crush": 0, "white_blowout": 0, "clip_r": 0, "clip_g": 0, "clip_b": 0,
        "clip_any": 0, "melting_sat": 0, "low_sat": 0, "neutral": 0, "total": 0,
    }
    sums = {"luma": 0.0, "sat": 0.0, "nr": 0.0, "ng": 0.0, "nb": 0.0}
    ch_stats: dict[str, dict[str, float]] = {
        name: {"count": 0.0, "sin_sum": 0.0, "cos_sum": 0.0, "s_sum": 0.0, "v_sum": 0.0}
        for name, _ in HSL_CHANNELS
    }
    for y_px in range(0, height, stride):
        row = rows[y_px]
        for x_px in range(0, width, stride):
            r, g, b = _pixel_rgb(row, x_px, bit_depth, channels, bpp)
            counts["total"] += 1
            lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
            sums["luma"] += lum
            lumas.append(lum)
            zone = "blacks" if lum < 0.10 else "shadows" if lum < 0.35 else "midtones" if lum < 0.65 else "lights" if lum < 0.90 else "highlights"
            counts[zone] += 1
            if max(r, g, b) <= (1.0 / 255.0):
                counts["shadow_crush"] += 1
            if min(r, g, b) >= (254.0 / 255.0):
                counts["white_blowout"] += 1
            hr, hg, hb = r >= 0.996, g >= 0.996, b >= 0.996
            counts["clip_r"] += int(hr)
            counts["clip_g"] += int(hg)
            counts["clip_b"] += int(hb)
            counts["clip_any"] += int(hr or hg or hb)
            h_norm, s_val, v_val = colorsys.rgb_to_hsv(r, g, b)
            sums["sat"] += s_val
            sats.append(s_val)
            counts["low_sat"] += int(s_val < 0.15)
            counts["melting_sat"] += int(s_val > 0.85 and v_val > 0.35)
            if 0.18 <= lum <= 0.82 and s_val <= 0.35:
                counts["neutral"] += 1
                sums["nr"] += r
                sums["ng"] += g
                sums["nb"] += b
            if s_val >= 0.08:
                h_deg = (h_norm * 360.0) % 360.0
                entry = ch_stats[_nearest_hsl_channel(h_deg)]
                rad = math.radians(h_deg)
                entry["count"] += 1.0
                entry["sin_sum"] += math.sin(rad)
                entry["cos_sum"] += math.cos(rad)
                entry["s_sum"] += s_val
                entry["v_sum"] += v_val
    lumas.sort()
    sats.sort()
    return {"lumas": lumas, "sats": sats, "counts": counts, "sums": sums, "ch_stats": ch_stats}


def _sample_points_report(
    width: int,
    height: int,
    bit_depth: int,
    channels: int,
    rows: list[bytearray],
    sample_points: list[tuple[float, float, str]],
) -> list[dict[str, Any]]:
    bpp = channels * (bit_depth // 8)
    samples_out: list[dict[str, Any]] = []
    for sx, sy, label in sample_points:
        cx = min(width - 1, max(0, int(round(sx * (width - 1)))))
        cy = min(height - 1, max(0, int(round(sy * (height - 1)))))
        sr = sg = sb = 0.0
        scnt = 0
        for yy in range(max(0, cy - 4), min(height, cy + 5)):
            row = rows[yy]
            for xx in range(max(0, cx - 4), min(width, cx + 5)):
                pr, pg, pb = _pixel_rgb(row, xx, bit_depth, channels, bpp)
                sr += pr
                sg += pg
                sb += pb
                scnt += 1
        mr, mg, mb = sr / scnt, sg / scnt, sb / scnt
        mh, ms, mv_val = colorsys.rgb_to_hsv(mr, mg, mb)
        h_deg = round((mh * 360.0) % 360.0, 1)
        s_pct = round(ms * 100.0, 1)
        b_pct = round(mv_val * 100.0, 1)
        item: dict[str, Any] = {
            "label": label,
            "norm_coord": [round(sx, 4), round(sy, 4)],
            "pixel_coord": [cx, cy],
            "rgb_8bit": [int(round(mr * 255)), int(round(mg * 255)), int(round(mb * 255))],
            "hsb": {"h_deg": h_deg, "s_pct": s_pct, "b_pct": b_pct},
            "hsl_channel": _nearest_hsl_channel(h_deg),
        }
        if any(tok in label.lower() for tok in ("skin", "face", "cheek", "portrait", "肤", "脸")):
            hints: list[str] = []
            if b_pct < 70.0:
                hints.append(f"B={b_pct}% < 70%: consider lifting exposure or hsl.orange.l/red.l")
            elif b_pct > 85.0:
                hints.append(f"B={b_pct}% > 85%: consider recovering highlights or pulling orange.l slightly down")
            if s_pct > 35.0:
                hints.append(f"S={s_pct}% > 35%: skin over-saturated/muddy; pull hsl.orange.s/red.s negative")
            elif s_pct < 15.0:
                hints.append(f"S={s_pct}% < 15%: skin pale; check vibrance or warm skin slightly")
            if h_deg < 15.0:
                hints.append(f"H={h_deg}deg < 15deg: skin too red/magenta; shift hsl.red.h positive or warm tint toward yellow")
            elif h_deg > 26.0:
                hints.append(f"H={h_deg}deg > 26deg: skin too yellow/greenish; shift hsl.orange.h negative toward peach")
            item["portrait_skin_check"] = {
                "target_east_asian_hsb": {"h_deg": "15..26", "s_pct": "15..35", "b_pct": "70..85"},
                "in_window": not hints,
                "hints": hints,
            }
        samples_out.append(item)
    return samples_out


def _build_bsh_report(
    width: int,
    height: int,
    bit_depth: int,
    channels: int,
    stats: dict[str, Any],
    samples_out: list[dict[str, Any]],
) -> dict[str, Any]:
    lumas, sats, counts, sums, ch_stats = stats["lumas"], stats["sats"], stats["counts"], stats["sums"], stats["ch_stats"]
    total = counts["total"]
    share = lambda c: round((c * 100.0) / total, 2) if total > 0 else 0.0
    r_over_g = round(sums["nr"] / sums["ng"], 4) if sums["ng"] > 1e-6 else 1.0
    b_over_g = round(sums["nb"] / sums["ng"], 4) if sums["ng"] > 1e-6 else 1.0
    if counts["neutral"] < max(20, total * 0.01):
        cast_hint = "insufficient_neutrals"
    elif r_over_g > 1.07 and b_over_g < 0.94:
        cast_hint = "warm_yellow_amber"
    elif b_over_g > 1.07 and r_over_g < 0.95:
        cast_hint = "cool_blue"
    elif r_over_g < 0.94 and b_over_g < 0.94:
        cast_hint = "green_cast"
    elif r_over_g > 1.05 and b_over_g > 1.05:
        cast_hint = "magenta_cast"
    else:
        cast_hint = "balanced"

    hsl_summary: dict[str, Any] = {}
    for name, _ in HSL_CHANNELS:
        st = ch_stats[name]
        cov = share(st["count"])
        if cov >= 0.2:
            mean_h = math.degrees(math.atan2(st["sin_sum"], st["cos_sum"])) % 360.0
            hsl_summary[name] = {
                "coverage_pct": cov,
                "mean_hue_deg": round(mean_h, 1),
                "mean_sat_pct": round((st["s_sum"] / st["count"]) * 100.0, 1),
                "mean_brightness_pct": round((st["v_sum"] / st["count"]) * 100.0, 1),
            }

    p01, p05, p50, p95, p99 = (_pct_at(lumas, q) for q in (0.01, 0.05, 0.50, 0.95, 0.99))
    melt_pct, wb_pct, sc_pct = share(counts["melting_sat"]), share(counts["white_blowout"]), share(counts["shadow_crush"])
    alerts: list[str] = []
    if wb_pct > 1.5 or share(counts["clip_any"]) > 3.0:
        alerts.append(f"Highlight clipping ({wb_pct}% white blowout, {share(counts['clip_any'])}% single-channel clip): reduce UI highlights (negative) or exposure_ev.")
    if sc_pct > 3.0:
        alerts.append(f"Shadow crush ({sc_pct}% pure black): lift shadows (+), black_point (+), or soften blacks toe.")
    elif p05 > 0.14 and share(counts["blacks"]) < 1.0:
        alerts.append(f"Weak dark anchor (p05={p05:.3f}, blacks={share(counts['blacks'])}%): image may look hazy/unanchored; lower black_point or anchor dark toe unless flat look is intended.")
    if melt_pct > 2.0:
        alerts.append(f"Melting saturation risk ({melt_pct}% pixels S>85% & V>35%): reduce global saturation/look strength or pull offending HSL channel saturation.")
    if cast_hint in ("green_cast", "magenta_cast"):
        alerts.append(f"Midtone neutral cast detected ({cast_hint}: R/G={r_over_g}, B/G={b_over_g}): check white_balance tint or color grading.")

    return {
        "dimensions": {"width": width, "height": height, "bit_depth": bit_depth, "channels": channels, "sampled_pixels": total},
        "luma_zones": {
            "blacks_0_10_pct": share(counts["blacks"]),
            "shadows_10_35_pct": share(counts["shadows"]),
            "midtones_35_65_pct": share(counts["midtones"]),
            "lights_65_90_pct": share(counts["lights"]),
            "highlights_90_100_pct": share(counts["highlights"]),
            "mean_luma_0_1": round(sums["luma"] / total, 4) if total > 0 else 0.0,
            "percentiles_0_1": {"p01": p01, "p05": p05, "p25": _pct_at(lumas, 0.25), "p50": p50, "p75": _pct_at(lumas, 0.75), "p95": p95, "p99": p99},
            "percentiles_0_255": {"p01": int(round(p01 * 255)), "p05": int(round(p05 * 255)), "p50": int(round(p50 * 255)), "p95": int(round(p95 * 255)), "p99": int(round(p99 * 255))},
            "dynamic_spread_p95_minus_p05": round(p95 - p05, 4),
        },
        "clipping": {
            "shadow_crush_pct": sc_pct,
            "white_blowout_pct": wb_pct,
            "channel_clip_high_pct": {"any": share(counts["clip_any"]), "r": share(counts["clip_r"]), "g": share(counts["clip_g"]), "b": share(counts["clip_b"])},
        },
        "color_balance": {"neutral_midtone_coverage_pct": share(counts["neutral"]), "r_over_g": r_over_g, "b_over_g": b_over_g, "cast_hint": cast_hint},
        "saturation": {
            "mean_s_pct": round((sums["sat"] / total) * 100.0, 2) if total > 0 else 0.0,
            "p95_s_pct": round(_pct_at(sats, 0.95) * 100.0, 2),
            "low_sat_pct": share(counts["low_sat"]),
            "melting_saturation_pct": melt_pct,
            "melting_warning": melt_pct > 2.0,
        },
        "hsl_channels": hsl_summary,
        "samples": samples_out,
        "auto_diagnostics": alerts,
    }


def analyze_png(path: str | Path, sample_points: list[tuple[float, float, str]] | None = None) -> dict[str, Any]:
    width, height, bit_depth, channels, rows = decode_png(path)
    stats = _accumulate_bsh_stats(width, height, bit_depth, channels, rows)
    samples_out = _sample_points_report(width, height, bit_depth, channels, rows, sample_points or [])
    return _build_bsh_report(width, height, bit_depth, channels, stats, samples_out)
