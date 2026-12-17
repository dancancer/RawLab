"""Bitmap chart calibration and curve extraction for manufacturer PDFs without vector curves."""

from __future__ import annotations

import base64
import io
import math
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import maximum_filter1d, median_filter, minimum_filter1d

from .bitmap_extract import ExtractedImage, extract_page_images
from .calibrate import (
    DEFAULT_TOLERANCE,
    WAVELENGTH_TOLERANCE,
    AxisMap,
    AxisSpec,
    Calibration,
    CalibrationError,
    Frame,
    axis_tolerance,
)
from .pdfvec import DigitizeError

# 物理分辨率推导容差的硬上限：避免低 DPI 图像无限放宽容差掩盖标定错误
BITMAP_MAX_TOL = {
    "wavelength": 2.5,
    "log_sensitivity": 0.04,
    "log_exposure": 0.04,
    "density": 0.04,
    "spectral_density": 0.04,
    "spatial_frequency": 2.5,
    "response": 2.5,
    "rms_granularity": 0.02,
}
BITMAP_MONOTONIC_CAP = 0.035
BITMAP_KEYS = {
    "image",
    "layers",
    "approx_frame_px",
    "grid_mode",
    "grid_max_sat",
    "mask_boxes",
    "ignore_boxes",
    "curve_mode",
    "trace_mode",
    "seed_col",
    "cluster_thresh",
    "max_gap_px",
    "min_cluster_width",
    "min_cluster_mass",
    "strip_solid_seed",
    "strip_solid_max_y",
    "strip_solid_min_slope",
}
BITMAP_MATCH_KEYS = {"rgb", "color_tol", "style", "x_range", "y_range", "layer"}


@dataclass
class BitmapCurveResult:
    label: str
    raw_px: np.ndarray  # (N, 2) image pixels (x_col, y_row)
    x_start: float
    x_step: float
    values: np.ndarray
    check: dict


@dataclass
class BitmapChartResult:
    chart: dict
    doc_id: str
    calibration: Calibration
    source_image: ExtractedImage
    curves: list[BitmapCurveResult] = field(default_factory=list)
    mask_boxes: list[list[float]] = field(default_factory=list)
    ignore_boxes: list[list[float]] = field(default_factory=list)


def validate_bitmap_spec(chart: dict) -> list[str]:
    cid = chart.get("chart_id", "<unknown>")
    bm = chart.get("bitmap")
    if not isinstance(bm, dict):
        return [f"{cid}: bitmap must be an object"]
    errors = []
    unknown = set(bm) - BITMAP_KEYS
    if unknown:
        errors.append(f"{cid}: bitmap: unknown keys {sorted(unknown)}; allowed: {sorted(BITMAP_KEYS)}")
    has_img = isinstance(bm.get("image"), str) and bool(bm["image"])
    has_layers = isinstance(bm.get("layers"), dict)
    if has_img == has_layers:
        errors.append(f"{cid}: bitmap needs exactly one of 'image' or 'layers'")
    if has_layers:
        layers = bm["layers"]
        if not isinstance(layers.get("frame"), str) or not isinstance(layers.get("curves"), dict) or not layers["curves"]:
            errors.append(f"{cid}: bitmap.layers needs 'frame' image name and non-empty 'curves' map")
    frame = bm.get("approx_frame_px")
    if not (isinstance(frame, list) and len(frame) == 4 and all(isinstance(v, (int, float)) for v in frame) and frame[0] < frame[2] and frame[1] < frame[3]):
        errors.append(f"{cid}: bitmap.approx_frame_px must be [x0, y0, x1, y1] with x0 < x1 and y0 < y1")
    for bkey in ("mask_boxes", "ignore_boxes"):
        if bkey in bm:
            boxes = bm[bkey]
            if not isinstance(boxes, list):
                errors.append(f"{cid}: bitmap.{bkey} must be a list")
                continue
            for idx, item in enumerate(boxes):
                ok = (
                    isinstance(item, dict)
                    and set(item) == {"box", "reason"}
                    and isinstance(item["box"], list)
                    and len(item["box"]) == 4
                    and all(isinstance(v, (int, float)) for v in item["box"])
                    and item["box"][0] < item["box"][2]
                    and item["box"][1] < item["box"][3]
                    and isinstance(item["reason"], str)
                    and bool(item["reason"].strip())
                )
                if not ok:
                    errors.append(f"{cid}: bitmap.{bkey}[{idx}] needs {{'box': [x0, y0, x1, y1], 'reason': '...'}}")
    return errors


def _neutral_darkness(rgb: np.ndarray, mask: np.ndarray | None, grid_max_sat: float) -> np.ndarray:
    if mask is not None:
        return mask.astype(np.float64)
    arr = rgb.astype(np.float64)
    gray_dark = 1.0 - arr.mean(axis=-1) / 255.0
    sat = (arr.max(axis=-1) - arr.min(axis=-1)) / 255.0
    return gray_dark * (sat <= grid_max_sat)


def _subpixel_peak(profile: np.ndarray, idx: int, radius: int = 2) -> float:
    lo = max(0, idx - radius)
    hi = min(len(profile), idx + radius + 1)
    weights = np.maximum(profile[lo:hi], 0.0)
    total = float(weights.sum())
    if total <= 1e-9:
        return float(idx)
    coords = np.arange(lo, hi, dtype=float)
    return float((coords * weights).sum() / total)


def find_bitmap_frame(neutral_dark: np.ndarray, approx_frame_px: list[float], snap: int = 8) -> Frame:
    h, w = neutral_dark.shape
    ax0, ay0, ax1, ay1 = [float(v) for v in approx_frame_px]
    ix0, iy0, ix1, iy1 = max(0, int(round(ax0))), max(0, int(round(ay0))), min(w - 1, int(round(ax1))), min(h - 1, int(round(ay1)))
    row_lo, row_hi = min(h, iy0 + 3), max(iy0 + 4, iy1 - 2)
    col_lo, col_hi = min(w, ix0 + 3), max(ix0 + 4, ix1 - 2)

    col_proj = neutral_dark[row_lo:row_hi, :].mean(axis=0)
    row_proj = neutral_dark[:, col_lo:col_hi].mean(axis=1)
    col_cov = (neutral_dark[row_lo:row_hi, :] > 0.15).mean(axis=0)
    row_cov = (neutral_dark[:, col_lo:col_hi] > 0.15).mean(axis=1)

    def snap_1d(proj: np.ndarray, cov: np.ndarray, target: float, name: str) -> float:
        lo = max(0, int(round(target)) - snap)
        hi = min(len(proj), int(round(target)) + snap + 1)
        if hi <= lo:
            raise CalibrationError(f"no bitmap frame edge '{name}' around {target}")
        window = proj[lo:hi]
        cov_win = cov[lo:hi]
        # 优先取覆盖跨度 > 65% 的真正边框线（避开贴边平直曲线趾部对框边的干扰）
        full_span = np.where(cov_win >= 0.65)[0]
        if len(full_span):
            # 取其中离目标最近且强度够的边框峰
            best_rel = int(min(full_span, key=lambda idx: abs((lo + idx) - target) - 2.0 * window[idx]))
        else:
            best_rel = int(np.argmax(window))
        if window[best_rel] < 0.12:
            raise CalibrationError(f"weak bitmap frame edge '{name}' near {target} (peak {window[best_rel]:.3f})")
        return _subpixel_peak(proj, lo + best_rel, radius=2)

    return Frame(
        x0=snap_1d(col_proj, col_cov, ax0, "left"),
        y0=snap_1d(row_proj, row_cov, ay0, "top"),
        x1=snap_1d(col_proj, col_cov, ax1, "right"),
        y1=snap_1d(row_proj, row_cov, ay1, "bottom"),
    )


def _grid_profile(
    neutral_dark: np.ndarray, frame: Frame, axis_name: str, mode: str, side: str
) -> np.ndarray:
    fx0, fy0, fx1, fy1 = int(round(frame.x0)), int(round(frame.y0)), int(round(frame.x1)), int(round(frame.y1))
    h, w = neutral_dark.shape
    if axis_name == "x":
        band = neutral_dark[fy0 + 2 : fy1 - 1, :]
        if mode in ("ticks", "ticks_out", "ticks_out_short"):
            strips = []
            if mode in ("ticks_out", "ticks_out_short"):
                reach = 6 if mode == "ticks_out_short" else 10
                if side in ("both", "lo") and fy1 + 2 < h:
                    strips.append(neutral_dark[fy1 + 2 : min(h, fy1 + reach), :])
                if side in ("both", "hi") and fy0 - 2 > 0:
                    strips.append(neutral_dark[max(0, fy0 - reach) : fy0 - 1, :])
            else:
                if side in ("both", "lo"):
                    strips.append(neutral_dark[max(0, fy1 - 14) : max(1, fy1 - 2), :])
                if side in ("both", "hi"):
                    strips.append(neutral_dark[fy0 + 2 : min(h, fy0 + 14), :])
            raw = np.maximum.reduce([s.mean(axis=0) for s in strips]) if strips else band.mean(axis=0)
        else:
            raw = band.mean(axis=0)
    else:
        band = neutral_dark[:, fx0 + 2 : fx1 - 1]
        if mode in ("ticks", "ticks_out", "ticks_out_short"):
            strips = []
            if mode in ("ticks_out", "ticks_out_short"):
                reach = 6 if mode == "ticks_out_short" else 10
                if side in ("both", "lo") and fx0 - 2 > 0:
                    strips.append(neutral_dark[:, max(0, fx0 - reach) : fx0 - 1])
                if side in ("both", "hi") and fx1 + 2 < w:
                    strips.append(neutral_dark[:, fx1 + 2 : min(w, fx1 + reach)])
            else:
                if side in ("both", "lo"):
                    strips.append(neutral_dark[:, fx0 + 2 : min(w, fx0 + 14)])
                if side in ("both", "hi"):
                    strips.append(neutral_dark[:, max(0, fx1 - 14) : max(1, fx1 - 2)])
            raw = np.maximum.reduce([s.mean(axis=1) for s in strips]) if strips else band.mean(axis=1)
        else:
            raw = band.mean(axis=1)
    # 减去平滑基线（抑制曲线本身或轻微底色），凸显窄网格/刻度尖峰
    baseline = minimum_filter1d(raw, size=11, mode="nearest")
    return np.maximum(raw - baseline, 0.0)


def bitmap_tolerance(axis_name: str, quantity: str, slope: float, dpi: tuple[float, float], width_px: int) -> float:
    base = axis_tolerance(axis_name, quantity)
    px_budget = 1.6 if (min(dpi) < 170 or width_px < 600) else (0.95 if width_px >= 900 else 1.15)
    tol = max(base, px_budget * abs(slope))
    cap = BITMAP_MAX_TOL.get(quantity, max(WAVELENGTH_TOLERANCE, DEFAULT_TOLERANCE))
    return float(min(cap, tol))


def fit_bitmap_axis(
    neutral_dark: np.ndarray,
    frame: Frame,
    axis: AxisSpec,
    axis_name: str,
    mode: str,
    dpi: tuple[float, float],
    width_px: int,
) -> AxisMap:
    prof = _grid_profile(neutral_dark, frame, axis_name, mode, axis.tick_side)
    # 注意图像行号向下增加，所以 y 轴 lo_val (最小值) 对应 frame.y1，hi_val (最大值) 对应 frame.y0
    edge_lo, edge_hi = (frame.x0, frame.x1) if axis_name == "x" else (frame.y1, frame.y0)
    lo_val, hi_val = axis.to_fit_space(axis.range[0]), axis.to_fit_space(axis.range[1])
    labels_available = axis.label_values()
    rough_slope = (hi_val - lo_val) / (edge_hi - edge_lo)

    lo_px, hi_px = sorted((edge_lo, edge_hi))
    positions: list[float] = []
    labels: list[float] = []

    if mode == "edges":
        positions = [edge_lo, edge_hi]
        labels = [float(lo_val), float(hi_val)]
    elif axis.edge_ticks == (False, False):
        if axis.ticks is None:
            raise CalibrationError(f"{axis_name} axis: edge_ticks=[false, false] requires explicit 'ticks'")
        interior = prof.copy()
        interior[: int(round(lo_px)) + 5] = 0.0
        interior[int(round(hi_px)) - 4 :] = 0.0
        # 局部极大值筛选，间距至少 8 px
        is_peak = (interior == maximum_filter1d(interior, size=9, mode="nearest")) & (interior > 0.03)
        cand_idx = sorted(np.where(is_peak)[0], key=lambda i: float(interior[i]), reverse=True)
        chosen: list[int] = []
        for idx in cand_idx:
            if all(abs(idx - c) >= 8 for c in chosen):
                chosen.append(int(idx))
                if len(chosen) == len(labels_available):
                    break
        if len(chosen) != len(labels_available):
            raise CalibrationError(
                f"{axis_name} axis: found {len(chosen)} interior bitmap ticks, expected {len(labels_available)}"
            )
        chosen.sort(reverse=(axis_name == "y"))
        for idx, val in zip(chosen, labels_available):
            positions.append(_subpixel_peak(prof, idx, radius=2))
            labels.append(float(val))
    else:
        if axis.edge_ticks[0]:
            positions.append(edge_lo)
            labels.append(float(lo_val))
        if axis.edge_ticks[1]:
            positions.append(edge_hi)
            labels.append(float(hi_val))
        # 搜索所有内部标注值对应的局部刻度峰
        snap_base = max(6, int(round((hi_px - lo_px) / 140.0))) if mode == "full" else 7
        seen_idx: list[int] = []
        for val in labels_available:
            est = edge_lo + (float(val) - lo_val) / rough_slope
            if abs(est - edge_lo) < 5.0 or abs(est - edge_hi) < 5.0:
                continue
            s_lo = max(int(round(lo_px)) + 3, int(round(est)) - snap_base)
            s_hi = min(int(round(hi_px)) - 2, int(round(est)) + snap_base + 1)
            if s_hi <= s_lo:
                continue
            best_rel = int(np.argmax(prof[s_lo:s_hi]))
            peak_val = float(prof[s_lo + best_rel])
            min_peak = 0.03 if mode in ("ticks", "ticks_out", "ticks_out_short") else 0.05
            if peak_val >= min_peak:
                idx = s_lo + best_rel
                if all(abs(idx - prev) >= 3 for prev in seen_idx):
                    seen_idx.append(idx)
                    positions.append(_subpixel_peak(prof, idx, radius=2))
                    labels.append(float(val))

    if len(positions) < 2:
        raise CalibrationError(f"{axis_name} axis: fewer than 2 bitmap tick observations ({len(positions)})")

    pos_arr = np.array(positions, dtype=float)
    lab_arr = np.array(labels, dtype=float)
    slope, intercept = np.polyfit(pos_arr, lab_arr, 1)
    tol = bitmap_tolerance(axis_name, axis.quantity, float(slope), dpi, width_px)
    residuals = np.abs(slope * pos_arr + intercept - lab_arr)
    max_affine = float(residuals.max())

    if axis.piecewise:
        cap = 3.0 * tol
        if max_affine > cap:
            worst = int(np.argmax(residuals))
            raise CalibrationError(
                f"{axis_name} axis: piecewise grid deviates by {max_affine:.4f} at {positions[worst]:.2f} px (cap {cap:.4f})"
            )
        order = np.argsort(pos_arr)
        k_pos = pos_arr[order]
        k_val = lab_arr[order]
        return AxisMap(
            slope=float(slope),
            intercept=float(intercept),
            positions=[float(p) for p in positions],
            labels=[float(v) for v in labels],
            residuals=[0.0 for _ in positions],
            tolerance=tol,
            scale=axis.scale,
            label_check={"skipped": axis.label_check_off_reason or "bitmap chart axis labels rasterized inside image"},
            knots_pos=[float(p) for p in k_pos],
            knots_val=[float(v) for v in k_val],
            affine_max_residual=max_affine,
        )

    worst = int(np.argmax(residuals))
    if residuals[worst] > tol:
        raise CalibrationError(
            f"{axis_name} axis: bitmap tick at {positions[worst]:.2f} px maps {residuals[worst]:.4f} from {labels[worst]:g} "
            f"(tolerance {tol:.4f})"
        )
    return AxisMap(
        slope=float(slope),
        intercept=float(intercept),
        positions=[float(p) for p in positions],
        labels=[float(v) for v in labels],
        residuals=[float(r) for r in residuals],
        tolerance=tol,
        scale=axis.scale,
        label_check={"skipped": axis.label_check_off_reason or "bitmap chart axis labels rasterized inside image"},
    )


def _apply_boxes(mask: np.ndarray, boxes: list[dict], frame: Frame) -> None:
    h, w = mask.shape
    for item in boxes:
        x0, y0, x1, y1 = item["box"]
        ix0, iy0 = max(0, int(math.floor(x0))), max(0, int(math.floor(y0)))
        ix1, iy1 = min(w, int(math.ceil(x1))), min(h, int(math.ceil(y1)))
        mask[iy0:iy1, ix0:ix1] = 0.0


def _suppress_grid_ink(
    ink: np.ndarray,
    rgb: np.ndarray | None,
    frame: Frame,
    x_ticks_px: list[float],
    y_ticks_px: list[float],
    is_1bit: bool,
    gx_mode: str = "full",
    gy_mode: str = "full",
) -> np.ndarray:
    """Suppress interior grid lines while keeping curve pixels that cross or run near them."""
    out = ink.copy()
    h, w = out.shape
    fx0, fy0, fx1, fy1 = int(round(frame.x0)), int(round(frame.y0)), int(round(frame.x1)), int(round(frame.y1))

    # 预先标记所有网格线邻带，检测曲线邻接时必须避开正交网格线（防止网格交叉十字误判为曲线）
    grid_pad = max(2, int(round(max(w, h) / 450)))
    all_y_grid = list(y_ticks_px)
    all_x_grid = list(x_ticks_px)
    if gy_mode == "full" and fx1 - fx0 > 20:
        row_cov = (ink[:, fx0 + 4 : fx1 - 3] > 0.35).mean(axis=1)
        for r in range(fy0 + 4, fy1 - 3):
            if row_cov[r] >= 0.78 and all(abs(r - ry) > grid_pad + 1 for ry in all_y_grid):
                all_y_grid.append(float(r))
    if gx_mode == "full" and fy1 - fy0 > 20:
        col_cov = (ink[fy0 + 4 : fy1 - 3, :] > 0.35).mean(axis=0)
        for c in range(fx0 + 4, fx1 - 3):
            if col_cov[c] >= 0.78 and all(abs(c - cx) > grid_pad + 1 for cx in all_x_grid):
                all_x_grid.append(float(c))

    on_x_grid = np.zeros(w, dtype=bool)
    on_y_grid = np.zeros(h, dtype=bool)
    for cx in all_x_grid:
        c0 = max(fx0 + 1, int(round(cx)) - grid_pad)
        c1 = min(fx1, int(round(cx)) + grid_pad + 1)
        on_x_grid[c0:c1] = True
    for ry in all_y_grid:
        r0 = max(fy0 + 1, int(round(ry)) - grid_pad)
        r1 = min(fy1, int(round(ry)) + grid_pad + 1)
        on_y_grid[r0:r1] = True
    non_grid_ink = ink.copy()
    non_grid_ink[on_y_grid, :] = 0.0
    non_grid_ink[:, on_x_grid] = 0.0
    non_grid_ink[:, : min(w, fx0 + 3)] = 0.0
    non_grid_ink[:, max(0, fx1 - 2) :] = 0.0
    non_grid_ink[: min(h, fy0 + 3), :] = 0.0
    non_grid_ink[max(0, fy1 - 2) :, :] = 0.0

    # 剥离外框线自身墨水厚度（粗框或轻微倾斜的高分扫描框可达 6-9 px），逐列沿连通框边墨迹剥离，避免误采为平顶/平底曲线
    border_lim = max(6, int(round(max(w, h) / 200)))
    for b_col in range(fx0 + 1, min(fx1, fx0 + border_lim)):
        cov = (out[fy0 + 2 : fy1 - 1, b_col] > 0.12).mean() if fy1 - fy0 > 4 else 0.0
        if cov > 0.25 and (b_col <= fx0 + 2 or (out[:, b_col - 1] == 0.0).mean() > 0.90):
            # 仅清除与左框边连通的垂直墨段
            strip = (out[:, b_col - 1] < 0.05) if b_col > fx0 + 2 else np.ones(h, dtype=bool)
            out[strip, b_col] = np.where(out[strip, b_col] > 0.12, 0.0, out[strip, b_col])
    b_x0 = fx0 + 1
    while b_x0 < min(fx1, fx0 + border_lim) and (out[fy0 + 2 : fy1 - 1, b_x0] > 0.12).mean() > 0.22:
        out[:, b_x0] = 0.0
        b_x0 += 1
    b_x1 = fx1 - 1
    while b_x1 > max(fx0, fx1 - border_lim) and (out[fy0 + 2 : fy1 - 1, b_x1] > 0.12).mean() > 0.22:
        out[:, b_x1] = 0.0
        b_x1 -= 1
    b_y0 = fy0 + 1
    while b_y0 < min(fy1, fy0 + border_lim) and (out[b_y0, fx0 + 2 : fx1 - 1] > 0.12).mean() > 0.22:
        out[b_y0, :] = 0.0
        b_y0 += 1
    b_y1 = fy1 - 1
    while b_y1 > max(fy0, fy1 - border_lim) and (out[b_y1, fx0 + 2 : fx1 - 1] > 0.12).mean() > 0.22:
        out[b_y1, :] = 0.0
        b_y1 -= 1
    out[:, : min(w, fx0 + 2)] = 0.0
    out[:, max(0, fx1 - 1) :] = 0.0
    out[: min(h, fy0 + 2), :] = 0.0
    out[max(0, fy1 - 1) :, :] = 0.0
    # 清除框四角 4x4 交汇模糊残留
    out[fy0 : min(h, fy0 + 4), fx0 : min(w, fx0 + 4)] = 0.0
    out[fy0 : min(h, fy0 + 4), max(0, fx1 - 3) : fx1 + 1] = 0.0
    out[max(0, fy1 - 3) : fy1 + 1, fx0 : min(w, fx0 + 4)] = 0.0
    out[max(0, fy1 - 3) : fy1 + 1, max(0, fx1 - 3) : fx1 + 1] = 0.0

    gray = None if (rgb is None or is_1bit) else rgb.astype(np.float64).mean(axis=-1)
    dark_ref = 30.0
    if gray is not None:
        curve_samples = gray[non_grid_ink > 0.35]
        if len(curve_samples) > 20:
            dark_ref = float(np.percentile(curve_samples, 5))

    row_cov_ink = (ink[:, fx0 + 4 : fx1 - 3] > 0.25).mean(axis=1) if fx1 - fx0 > 8 else np.zeros(h)
    col_cov_ink = (ink[fy0 + 4 : fy1 - 3, :] > 0.25).mean(axis=0) if fy1 - fy0 > 8 else np.zeros(w)

    for ry in all_y_grid:
        if abs(ry - frame.y0) < 3.0 or abs(ry - frame.y1) < 3.0:
            continue
        r0 = max(fy0 + 2, int(round(ry)) - grid_pad)
        r1 = min(fy1 - 1, int(round(ry)) + grid_pad + 1)
        if r1 <= r0:
            continue
        if gy_mode == "ticks":
            # 内伸刻度短线仅占框内左右各 15px 边缘带；仅清除边缘刻度条本身，避免干扰内部曲线
            tick_span = min(15, max(4, (fx1 - fx0) // 10))
            out[r0:r1, fx0 + 1 : min(fx1, fx0 + tick_span)] = 0.0
            out[r0:r1, max(fx0, fx1 - tick_span) : fx1] = 0.0
            continue
        if gray is not None:
            row_med = float(np.median(gray[r0:r1, fx0 + 4 : fx1 - 3], axis=1).min()) if fx1 - fx0 > 8 else 200.0
            if row_med - dark_ref > 45.0:
                thresh = 0.55 * row_med + 0.45 * dark_ref
                weak = gray[r0:r1, :] > thresh
                out[r0:r1, :][weak] = 0.0
                continue
        g0, g1 = r0, r1
        for col in range(fx0 + 2, fx1 - 1):
            # 仅保留与网格带上下外缘连续接触的曲线像素段，避免平行接近的曲线保活独立水平网格桩
            top_touch = g0 > 0 and non_grid_ink[g0 - 1, col] >= 0.25
            bot_touch = g1 < h and non_grid_ink[g1, col] >= 0.25
            if not top_touch and not bot_touch:
                out[g0:g1, col] = 0.0
            elif top_touch and not bot_touch:
                r_idx = g0
                while r_idx < g1 and out[r_idx, col] >= 0.25:
                    r_idx += 1
                out[r_idx:g1, col] = 0.0
            elif bot_touch and not top_touch:
                r_idx = g1 - 1
                while r_idx >= g0 and out[r_idx, col] >= 0.25:
                    r_idx -= 1
                out[g0 : r_idx + 1, col] = 0.0

    for cx in all_x_grid:
        if abs(cx - frame.x0) < 3.0 or abs(cx - frame.x1) < 3.0:
            continue
        c0 = max(fx0 + 2, int(round(cx)) - grid_pad)
        c1 = min(fx1 - 1, int(round(cx)) + grid_pad + 1)
        if c1 <= c0:
            continue
        if gx_mode == "ticks":
            tick_span = min(15, max(4, (fy1 - fy0) // 10))
            out[fy0 + 1 : min(fy1, fy0 + tick_span), c0:c1] = 0.0
            out[max(fy0, fy1 - tick_span) : fy1, c0:c1] = 0.0
            continue
        if gray is not None:
            col_med = float(np.median(gray[fy0 + 4 : fy1 - 3, c0:c1], axis=0).min()) if fy1 - fy0 > 8 else 200.0
            if col_med - dark_ref > 45.0:
                thresh = 0.55 * col_med + 0.45 * dark_ref
                weak = gray[:, c0:c1] > thresh
                out[:, c0:c1][weak] = 0.0
                continue
        # 仅对黑色实线网格（col_med 与曲线同暗，无法靠灰度阈值分离）直接剔除窄竖线，避免十字竖须毛刺
        if gray is None or (col_med - dark_ref <= 45.0):
            tight_pad = max(1, grid_pad - 1)
            c0_tight = max(fx0 + 2, int(round(cx)) - tight_pad)
            c1_tight = min(fx1 - 1, int(round(cx)) + tight_pad + 1)
            if c1_tight > c0_tight:
                out[:, c0_tight:c1_tight] = 0.0
        for row in range(fy0 + 2, fy1 - 1):
            patch = non_grid_ink[max(0, row - 2) : min(h, row + 3), max(0, c0 - 2) : min(w, c1 + 2)]
            if patch.size == 0 or patch.max() < 0.25:
                out[row, c0:c1] = 0.0
    return out


def _col_clusters(weights: np.ndarray, thresh: float = 0.22) -> list[tuple[float, float, int, int]]:
    """Return [(y_centroid, mass, r_min, r_max)] for vertical foreground runs in one column."""
    active = np.where(weights >= thresh)[0]
    if len(active) == 0:
        return []
    clusters = []
    start = active[0]
    prev = active[0]
    for r in active[1:]:
        if r <= prev + 2:
            prev = r
        else:
            w = weights[start : prev + 1]
            rows = np.arange(start, prev + 1, dtype=float)
            mass = float(w.sum())
            clusters.append((float((rows * w).sum() / mass), mass, int(start), int(prev)))
            start = r
            prev = r
    w = weights[start : prev + 1]
    rows = np.arange(start, prev + 1, dtype=float)
    mass = float(w.sum())
    clusters.append((float((rows * w).sum() / mass), mass, int(start), int(prev)))
    return clusters


def _extract_single_curve(weights: np.ndarray, frame: Frame, thresh: float = 0.22) -> np.ndarray:
    x0 = int(math.ceil(frame.x0 + 1.5))
    x1 = int(math.floor(frame.x1 - 1.5))
    y_lo = int(math.ceil(frame.y0 + 1.5))
    y_hi = int(math.floor(frame.y1 - 1.5))
    jump_cap = max(28.0, (frame.y1 - frame.y0) * 0.08)
    # 优先寻找连续强响应主峰列起追（避开框角残点），分别向左右追踪并合并
    cols_c = {
        col: _col_clusters(weights[y_lo : y_hi + 1, col], thresh=thresh)
        for col in range(x0, x1 + 1)
    }
    margin = max(6, int(round((y_hi - y_lo) * 0.02)))
    seed_col = None
    best_mass = 0.0
    for col in range(x0, min(x1 + 1, x0 + max(30, (x1 - x0) // 6))):
        for c in cols_c[col]:
            if 0.4 <= c[1] <= 14.0 and c[1] > best_mass and (y_lo + margin) <= (c[0] + y_lo) <= (y_hi - margin):
                best_mass = c[1]
                seed_col = col
    if seed_col is None:
        raw_pts: list[tuple[float, float, float]] = []
        for col in range(x0, x1 + 1):
            clusters = cols_c[col]
            if not clusters:
                continue
            if not raw_pts:
                best = max(clusters, key=lambda c: c[1])
            else:
                prev_y = raw_pts[-1][1]
                dx = max(1.0, float(col) - raw_pts[-1][0])
                near = [c for c in clusters if abs((c[0] + y_lo) - prev_y) <= jump_cap + 2.5 * dx]
                if not near:
                    continue
                best = min(near, key=lambda c: abs((c[0] + y_lo) - prev_y) - 1.5 * min(c[1], 4.0))
            raw_pts.append((float(col), float(best[0] + y_lo), float(best[1])))
    else:
        seed_c = max(
            [c for c in cols_c[seed_col] if (y_lo + margin) <= (c[0] + y_lo) <= (y_hi - margin)],
            key=lambda c: c[1],
        )
        seed_pt = (float(seed_col), float(seed_c[0] + y_lo), float(seed_c[1]))
        fwd = [seed_pt]
        for col in range(seed_col + 1, x1 + 1):
            clusters = cols_c[col]
            if not clusters:
                continue
            prev_y = fwd[-1][1]
            dx = min(20.0, max(1.0, float(col) - fwd[-1][0]))
            near = [c for c in clusters if abs((c[0] + y_lo) - prev_y) <= jump_cap + 2.5 * dx]
            if near:
                best = min(near, key=lambda c: abs((c[0] + y_lo) - prev_y) - 1.5 * min(c[1], 4.0))
                fwd.append((float(col), float(best[0] + y_lo), float(best[1])))
        bwd = [seed_pt]
        for col in range(seed_col - 1, x0 - 1, -1):
            clusters = cols_c[col]
            if not clusters:
                continue
            prev_y = bwd[-1][1]
            dx = min(20.0, max(1.0, bwd[-1][0] - float(col)))
            near = [c for c in clusters if abs((c[0] + y_lo) - prev_y) <= jump_cap + 2.5 * dx]
            if near:
                best = min(near, key=lambda c: abs((c[0] + y_lo) - prev_y) - 1.5 * min(c[1], 4.0))
                bwd.append((float(col), float(best[0] + y_lo), float(best[1])))
        raw_pts = list(reversed(bwd[1:])) + fwd
    if len(raw_pts) < 5:
        raise DigitizeError("bitmap single curve extracted fewer than 5 points")
    arr = np.array([(x, y) for x, y, _ in raw_pts], dtype=float)
    # 若存在孤立离群尖峰（残余文字笔画），用滑动中值过滤显著偏离 >15px 的孤立列
    if len(arr) >= 15:
        med = median_filter(arr[:, 1], size=9, mode="nearest")
        keep = np.abs(arr[:, 1] - med) <= 15.0
        if keep.sum() >= 5:
            arr = arr[keep]
    return arr


@dataclass
class _Track:
    points: list[tuple[float, float]]
    widths: list[int]
    last_col: int
    last_y: float
    slope: float = 0.0
    active: bool = True

    def update_slope(self) -> None:
        tail = self.points[-min(6, len(self.points)) :]
        if len(tail) >= 3:
            xs = np.array([p[0] for p in tail])
            ys = np.array([p[1] for p in tail])
            if abs(xs[-1] - xs[0]) >= 2.0:
                self.slope = float(np.polyfit(xs, ys, 1)[0])

    def predict(self, col: int) -> float:
        return self.last_y + self.slope * (col - self.last_col)

    def duty_cycle(self) -> float:
        if len(self.points) < 2:
            return 1.0
        span = self.points[-1][0] - self.points[0][0] + 1.0
        return float(len(self.points) / max(span, 1.0))


def _step_track_col(
    active_tracks: list[_Track],
    clusters: list[tuple[float, float, int, int, int]],
    col: int,
    direction: int,
    y_lo: int,
    y_hi: int,
    allow_new: bool,
    all_tracks: list[_Track],
    allow_bundle_slots: bool = False,
) -> None:
    """Advance active tracks by one column (direction=+1 or -1), preserving shared bundles & crossings."""
    used_clusters = set()
    assigned_tracks = set()

    def _predict_dir(tr: _Track) -> float:
        return tr.last_y + tr.slope * (col - tr.last_col)

    # 先为每条活跃轨迹找距离预测点最近的唯一候选簇，避免上方簇按列表顺序抢走更近下方簇的轨迹
    best_for_track: dict[int, tuple[float, int]] = {}
    for ti, tr in enumerate(active_tracks):
        pred = _predict_dir(tr)
        gap = max(0, abs(col - tr.last_col) - 1)
        tol_y = max(8.0, 2.5 * abs(tr.slope) + 6.0 + 1.5 * gap)
        flat_cap = len(tr.points) >= 5 and abs(tr.slope) < 0.25
        flat_limit = 3.6 + (1.2 * gap if gap >= 2 else 0.0)
        best: tuple[float, int] | None = None
        for ci, (yc, mass, width, r_min, r_max) in enumerate(clusters):
            err = abs(yc - pred)
            in_bundle = allow_bundle_slots and (r_min - 1.0) <= pred <= (r_max + 1.0)
            limit = max(flat_limit, width * 0.65 + 2.5 if in_bundle else flat_limit) if flat_cap else max(tol_y, width * 0.65 + 2.5)
            if err <= limit:
                if best is None or err < best[0]:
                    best = (err, ci)
        if best is not None:
            best_for_track[ti] = best

    contenders: dict[int, list[tuple[float, int]]] = {}
    for ti, (err, ci) in best_for_track.items():
        contenders.setdefault(ci, []).append((err, ti))

    # 高分多曲线 bundle 重新分叉时，将最外侧轨迹分流到紧邻未认领新分支，避免全员黏在同一束上
    if allow_bundle_slots and (y_hi - y_lo) >= 900:
        unclaimed = [ci for ci in range(len(clusters)) if ci not in contenders]
        for ci_u in unclaimed:
            uyc, umass, uw, ur0, ur1 = clusters[ci_u]
            if uw < 4 or umass < 1.5:
                continue
            for ci_s, entries_s in list(contenders.items()):
                if len(entries_s) < 2:
                    continue
                syc, smass, sw, sr0, sr1 = clusters[ci_s]
                edge_gap = min(abs(ur0 - sr1), abs(sr0 - ur1))
                if edge_gap > max(20.0, 1.2 * max(sw, uw)):
                    continue
                ordered_s = sorted((ti for _, ti in entries_s), key=lambda idx: active_tracks[idx].last_y)
                cand_ti = ordered_s[0] if uyc < syc else ordered_s[-1]
                tr = active_tracks[cand_ti]
                pred = _predict_dir(tr)
                if abs(uyc - pred) <= max(28.0, 3.0 * abs(tr.slope) + 14.0):
                    contenders[ci_s] = [(e, t) for e, t in entries_s if t != cand_ti]
                    contenders.setdefault(ci_u, []).append((abs(uyc - pred), cand_ti))
                    break

    for ci, entries in contenders.items():
        yc, mass, width, r_min, r_max = clusters[ci]
        entries.sort(key=lambda x: x[0])
        if width <= 5 and entries[0][0] <= 2.0:
            best_gap = max(0, abs(col - active_tracks[entries[0][1]].last_col) - 1)
            max_join_err = 2.8 if width < 5 else 7.0
            tis = [
                ti
                for err, ti in entries
                if err <= max_join_err and (best_gap > 0 or max(0, abs(col - active_tracks[ti].last_col) - 1) <= 2)
            ]
        else:
            tis = [ti for _, ti in entries]
        if len(tis) >= 2:
            # 交叉区按各自切线夹逼；若为 bundle 汇聚束或平缓平行曲线汇入共享带，按垂直次序分布于包络带内，消除偏置回跳与提前断线
            slopes = [active_tracks[ti].slope for ti in tis]
            slope_span = max(slopes) - min(slopes)
            use_slots = width >= 7 and (
                (allow_bundle_slots and ((slope_span < 0.30 and max(abs(s) for s in slopes) < 1.75 and width <= 14) or (min(abs(s) for s in slopes) < 0.40 and max(abs(s) for s in slopes) < 0.85)) and all(len(active_tracks[ti].points) >= 5 for ti in tis))
                or (max(abs(s) for s in slopes) < 0.25 and slope_span < 0.25 and all(len(active_tracks[ti].points) >= 5 for ti in tis))
            )
            if use_slots:
                ordered = sorted(tis, key=lambda idx: active_tracks[idx].last_y)
                k_n = len(ordered)
                pad = 0.0 if width <= 3 else (0.8 if width < 7 else 1.5)
                span_lo = float(r_min) + pad
                span_hi = max(span_lo, float(r_max) - pad)
                for rank, ti in enumerate(ordered):
                    tr = active_tracks[ti]
                    y_slot = span_lo + (span_hi - span_lo) * (rank + 0.5) / k_n
                    anchor = tr.last_y if min(abs(s) for s in slopes) < 0.45 else _predict_dir(tr)
                    ny = min(float(r_max), max(float(r_min), 0.7 * anchor + 0.3 * y_slot))
                    if y_lo <= ny <= y_hi:
                        tr.points.append((float(col), ny))
                        tr.widths.append(width)
                        tr.last_y = ny
                        tr.last_col = col
                        tr.update_slope()
                        assigned_tracks.add(id(tr))
                used_clusters.add(ci)
            else:
                # 仅在跨曲线交叉时过滤预测落在簇带外侧的虚线邻轨；bundle 汇聚合并允许同向轨进入共享簇
                if allow_bundle_slots and slope_span < 0.45:
                    crossing = list(tis)
                else:
                    crossing = [ti for ti in tis if (r_min - 2.5) <= _predict_dir(active_tracks[ti]) <= (r_max + 2.5)]
                if len(crossing) >= 2:
                    c_slopes = [active_tracks[ti].slope for ti in crossing]
                    c_span = max(c_slopes) - min(c_slopes)
                    steep_cross = (not allow_bundle_slots) and c_span >= 0.95
                    for ti in crossing:
                        tr = active_tracks[ti]
                        pred = _predict_dir(tr)
                        if steep_cross:
                            target_y = pred
                        elif allow_bundle_slots and abs(tr.slope) < 0.15 and width >= 12 and (r_min <= pred <= r_max):
                            target_y = 0.90 * tr.last_y + 0.10 * yc
                        elif allow_bundle_slots and width >= 24 and (y_hi - y_lo) >= 900:
                            ordered_c = sorted(crossing, key=lambda idx: active_tracks[idx].last_y)
                            rank_c = ordered_c.index(ti)
                            k_c = len(ordered_c)
                            slot_off = (rank_c - 0.5 * (k_c - 1)) * min(12.0, width / max(k_c, 2))
                            target_y = 0.55 * tr.last_y + 0.45 * (yc + slot_off)
                        else:
                            base_y = tr.last_y if allow_bundle_slots else pred
                            target_y = 0.55 * base_y + 0.45 * yc
                        ny = min(float(r_max), max(float(r_min), target_y))
                        if y_lo <= ny <= y_hi:
                            tr.points.append((float(col), ny))
                            tr.widths.append(width)
                            tr.last_y = ny
                            tr.last_col = col
                            if not steep_cross:
                                tr.update_slope()
                            assigned_tracks.add(id(tr))
                    used_clusters.add(ci)

    # 其余未交叉轨迹按最近切线预测贪心匹配
    pairs = []
    for ti, tr in enumerate(active_tracks):
        if id(tr) in assigned_tracks:
            continue
        pred = _predict_dir(tr)
        gap = max(0, abs(col - tr.last_col) - 1)
        tol_y = max(8.0, 2.5 * abs(tr.slope) + 6.0 + 1.5 * gap)
        for ci, (yc, mass, width, r_min, r_max) in enumerate(clusters):
            if ci in used_clusters:
                continue
            in_bundle = allow_bundle_slots and (r_min - 1.0) <= pred <= (r_max + 1.0)
            # 陡峭下行轨迹到达 V 形谷底时拒绝反向跃迁到上行曲线（不影响波峰顶部自然转折或 bundle 汇合）
            if not in_bundle and len(tr.points) >= 6 and tr.slope >= 1.1 and (yc - tr.last_y) < -2.5:
                continue
            err = abs(yc - pred)
            # 已充分拟合且平缓的曲线不向 3.6 px 以外的邻轨跳跃（仅跨 >= 2 px 网格/虚线间隙按 gap 放宽）
            flat_limit = 3.6 + (1.2 * gap if gap >= 2 else 0.0)
            max_err = (max(flat_limit, width * 0.65 + 2.5) if in_bundle else flat_limit) if (len(tr.points) >= 5 and abs(tr.slope) < 0.25) else max(tol_y, width * 0.65 + 2.5)
            if err <= max_err:
                pairs.append((err, ti, ci))
    pairs.sort(key=lambda item: item[0])
    matched_t = set()
    for err, ti, ci in pairs:
        if ti in matched_t:
            continue
        tr = active_tracks[ti]
        yc, mass, width, r_min, r_max = clusters[ci]
        if ci in used_clusters:
            # bundle 模式下仅允许真正落入同一共享带（<= 1.0 px）的轨迹共用簇，避免跨越空白区吸到邻轨
            if not (allow_bundle_slots and (r_min - 1.0) <= tr.last_y <= (r_max + 1.0)):
                continue
            ny = min(float(r_max), max(float(r_min), tr.last_y))
            tr.points.append((float(col), ny))
            tr.widths.append(width)
            tr.last_col = col
            tr.last_y = ny
            tr.update_slope()
            matched_t.add(ti)
            continue
        tr.points.append((float(col), float(yc)))
        tr.widths.append(width)
        tr.last_col = col
        tr.last_y = float(yc)
        tr.update_slope()
        matched_t.add(ti)
        used_clusters.add(ci)

    if allow_new:
        for ci, (yc, mass, width, r_min, r_max) in enumerate(clusters):
            if ci in used_clusters:
                continue
            if width <= 32:
                all_tracks.append(_Track(points=[(float(col), float(yc))], widths=[width], last_col=col, last_y=float(yc)))


def _extract_bundled_monochrome(
    weights: np.ndarray, frame: Frame, expected_n: int, seed_col: int | None = None, thresh: float = 0.22, max_gap_px: int | None = None
) -> list[tuple[np.ndarray, float]]:
    """Trace curves that merge into a shared toe/shoulder by seeding where all N curves are separated."""
    x0 = int(math.ceil(frame.x0 + 1.5))
    x1 = int(math.floor(frame.x1 - 1.5))
    y_lo = int(math.ceil(frame.y0 + 0.8))
    y_hi = int(math.floor(frame.y1 - 0.8))
    if max_gap_px is None:
        max_gap_px = max(10, int(round((x1 - x0) / 55)))

    col_clusters: dict[int, list[tuple[float, float, int, int, int]]] = {}
    best_run: list[int] = []
    cur_run: list[int] = []
    max_run_h = max(36, int(round((y_hi - y_lo) * 0.06)))
    max_seed_h = max(16, int(round((y_hi - y_lo) * 0.025)))
    for col in range(x0, x1 + 1):
        sub = weights[y_lo : y_hi + 1, col]
        raw_c = _col_clusters(sub, thresh=thresh)
        cls = [(c[0] + y_lo, c[1], c[3] - c[2] + 1, c[2] + y_lo, c[3] + y_lo) for c in raw_c if c[1] >= 0.45 and (c[3] - c[2] + 1) <= max_run_h]
        col_clusters[col] = cls
        if len(cls) == expected_n and all(c[2] <= max_seed_h for c in cls):
            cur_run.append(col)
            if len(cur_run) > len(best_run):
                best_run = cur_run
        else:
            cur_run = []

    if seed_col is None:
        if not best_run:
            raise DigitizeError(f"bitmap bundle-curve could not find any column with {expected_n} separated clusters")
        seed_col = best_run[len(best_run) // 2]
    seed_cls = col_clusters.get(seed_col, [])
    if len(seed_cls) != expected_n:
        raise DigitizeError(f"bitmap bundle-curve seed_col={seed_col} has {len(seed_cls)} clusters, expected {expected_n}")

    # Seed N tracks at seed_col and trace both rightward and leftward independently
    fwd_tracks = [_Track(points=[(float(seed_col), float(c[0]))], widths=[c[2]], last_col=seed_col, last_y=float(c[0])) for c in seed_cls]
    bwd_tracks = [_Track(points=[(float(seed_col), float(c[0]))], widths=[c[2]], last_col=seed_col, last_y=float(c[0])) for c in seed_cls]
    for k in range(1, 5):
        if seed_col + k <= x1:
            _step_track_col(fwd_tracks, col_clusters[seed_col + k], seed_col + k, +1, y_lo, y_hi, False, fwd_tracks, allow_bundle_slots=True)
        if seed_col - k >= x0:
            _step_track_col(bwd_tracks, col_clusters[seed_col - k], seed_col - k, -1, y_lo, y_hi, False, bwd_tracks, allow_bundle_slots=True)
    for col in range(seed_col + 5, x1 + 1):
        active = [t for t in fwd_tracks if abs(col - t.last_col) <= max_gap_px]
        if not active:
            break
        _step_track_col(active, col_clusters[col], col, +1, y_lo, y_hi, False, fwd_tracks, allow_bundle_slots=True)
    for col in range(seed_col - 5, x0 - 1, -1):
        active = [t for t in bwd_tracks if abs(col - t.last_col) <= max_gap_px]
        if not active:
            break
        _step_track_col(active, col_clusters[col], col, -1, y_lo, y_hi, False, bwd_tracks, allow_bundle_slots=True)

    out = []
    for ft, bt in zip(fwd_tracks, bwd_tracks):
        pts = list(reversed(bt.points[1:])) + ft.points
        arr = np.array(pts, dtype=float)
        span = arr[-1, 0] - arr[0, 0] + 1.0
        duty = float(len(arr) / max(span, 1.0))
        out.append((arr, duty))
    return out


def _extract_multi_monochrome(
    weights: np.ndarray, frame: Frame, expected_n: int, max_gap_px: int = 20, thresh: float = 0.22
) -> list[tuple[np.ndarray, float]]:
    """Trace multiple crossing / dashed monochrome curves cleanly via tangent-aware tracking."""
    x0 = int(math.ceil(frame.x0 + 1.5))
    x1 = int(math.floor(frame.x1 - 1.5))
    y_lo = int(math.ceil(frame.y0 + 0.8))
    y_hi = int(math.floor(frame.y1 - 0.8))

    tracks: list[_Track] = []
    for col in range(x0, x1 + 1):
        sub = weights[y_lo : y_hi + 1, col]
        raw_c = _col_clusters(sub, thresh=thresh)
        clusters = [(c[0] + y_lo, c[1], c[3] - c[2] + 1, c[2] + y_lo, c[3] + y_lo) for c in raw_c if c[1] >= 0.45]

        # 过期未匹配的轨迹停止追踪
        for tr in tracks:
            if tr.active and col - tr.last_col > max_gap_px:
                tr.active = False

        active_tracks = [tr for tr in tracks if tr.active]
        _step_track_col(active_tracks, clusters, col, +1, y_lo, y_hi, True, tracks)

    # 清理过短碎段，保留最有代表性的候选轨迹（允许较短下游片段先参与同向桥接再做 min_pts 过滤）
    min_pts = max(8, int(0.05 * (x1 - x0)))
    min_frag = max(5, int(0.025 * (x1 - x0)))
    kept = [tr for tr in tracks if len(tr.points) >= min_frag]
    kept.sort(key=lambda t: t.points[0][0])

    # 桥接同向碎片（例如被图例文字或竖网格打断）
    merged: list[_Track] = []
    used = [False] * len(kept)
    for i in range(len(kept)):
        if used[i]:
            continue
        cur = kept[i]
        used[i] = True
        changed = True
        while changed:
            changed = False
            for j in range(len(kept)):
                if used[j]:
                    continue
                nxt = kept[j]
                dx = nxt.points[0][0] - cur.points[-1][0]
                if -2 <= dx <= max(max_gap_px, 28) and nxt.points[-1][0] > cur.points[-1][0]:
                    y_pred = cur.last_y + cur.slope * max(0.0, dx)
                    # 只有 cur 尾端与 nxt 首端斜率同向/近似（非 V 形折返两翼）才桥接断点
                    head = nxt.points[: min(6, len(nxt.points))]
                    nxt_head_slope = (
                        float(np.polyfit([p[0] for p in head], [p[1] for p in head], 1)[0])
                        if len(head) >= 3 and abs(head[-1][0] - head[0][0]) >= 2.0
                        else 0.0
                    )
                    slope_ok = not (cur.slope > 0.3 and nxt_head_slope < -0.3)
                    mid_err = abs((cur.last_y + 0.5 * cur.slope * max(0.0, dx)) - (nxt.points[0][1] - 0.5 * nxt_head_slope * max(0.0, dx)))
                    tol_bridge = 8.0 if dx <= 0 else (12.0 + 0.4 * dx)
                    if slope_ok and min(abs(y_pred - nxt.points[0][1]), mid_err) <= tol_bridge:
                        add = [(p, w) for p, w in zip(nxt.points, nxt.widths) if p[0] > cur.points[-1][0]]
                        if add:
                            cur.points.extend(p for p, _ in add)
                            cur.widths.extend(w for _, w in add)
                            cur.last_col = nxt.last_col
                            cur.last_y = nxt.last_y
                            cur.update_slope()
                            used[j] = True
                            changed = True
                            break
        if len(cur.points) >= min_pts:
            merged.append(cur)

    # 对在重叠列上几乎完全重合（< 2 px）的克隆轨迹去重，保留更长轨迹，避免交叉克隆挤掉虚线短轨迹
    merged.sort(key=lambda t: len(t.points), reverse=True)
    unique_tracks: list[_Track] = []
    for cand in merged:
        c_map = {int(round(px)): py for px, py in cand.points}
        is_dup = False
        for kept_tr in unique_tracks:
            k_map = {int(round(px)): py for px, py in kept_tr.points}
            common = set(c_map) & set(k_map)
            if len(common) >= 0.70 * min(len(c_map), len(k_map)) and common:
                close = sum(1 for c in common if abs(c_map[c] - k_map[c]) <= 4.0)
                if close >= 0.68 * len(common):
                    is_dup = True
                    break
        if not is_dup:
            unique_tracks.append(cand)
    if len(unique_tracks) < expected_n:
        raise DigitizeError(f"bitmap multi-curve found {len(unique_tracks)} tracks, expected {expected_n}")
    top = unique_tracks[:expected_n]
    return [(np.array(t.points, dtype=float), t.duty_cycle()) for t in top]


def _extract_color_curve(rgb: np.ndarray, frame: Frame, target_rgb: list[float], color_tol: float, other_rgbs: list[list[float]], boxes_mask: np.ndarray) -> np.ndarray:
    arr = rgb.astype(np.float64)
    tgt = np.array(target_rgb, dtype=np.float64)
    dist = np.linalg.norm(arr - tgt, axis=-1)
    sat = (arr.max(axis=-1) - arr.min(axis=-1)) / 255.0
    is_neutral = (tgt.max() - tgt.min()) < 30.0
    if is_neutral:
        # 黑色/中性曲线：排斥饱和彩色曲线与浅灰背景/网格
        other_min = np.full(dist.shape, 999.0)
        for orgb in other_rgbs:
            o = np.array(orgb, dtype=np.float64)
            if o.max() - o.min() >= 30.0:
                other_min = np.minimum(other_min, np.linalg.norm(arr - o, axis=-1))
        w = np.exp(-((dist / max(color_tol, 35.0)) ** 2)) * (sat <= 0.16) * (arr.mean(axis=-1) < 150.0) * (dist < other_min)
    else:
        other_min = np.full(dist.shape, 999.0)
        for orgb in other_rgbs:
            o = np.array(orgb, dtype=np.float64)
            if o.max() - o.min() >= 30.0:
                other_min = np.minimum(other_min, np.linalg.norm(arr - o, axis=-1))
        w = np.exp(-((dist / max(color_tol, 45.0)) ** 2)) * (sat >= 0.10) * (dist <= other_min + 12.0) * (dist <= color_tol * 1.6)
    w = w * boxes_mask
    return _extract_single_curve(w, frame)


def digitize_bitmap_chart(chart: dict, pdf_path: Path, doc_id: str, material_type: str = "") -> BitmapChartResult:
    from .digitize import AXIS_QUANTITIES, GRID_STEP, axis_quantity_errors, check_monotonic, resample

    cid = chart["chart_id"]
    qty_err = axis_quantity_errors(chart["kind"], chart["x"], chart["y"])
    if qty_err:
        raise DigitizeError(f"{cid}: " + "; ".join(qty_err))
    bm = chart["bitmap"]
    page_images = {im.name: im for im in extract_page_images(pdf_path, chart["page"])}
    is_layers = "layers" in bm
    if is_layers:
        frame_name = bm["layers"]["frame"]
        if frame_name not in page_images:
            raise DigitizeError(f"{cid}: frame image {frame_name!r} not found on page {chart['page']}")
        src_img = page_images[frame_name]
    else:
        img_name = bm["image"]
        if img_name not in page_images:
            raise DigitizeError(f"{cid}: image {img_name!r} not found on page {chart['page']}")
        src_img = page_images[img_name]

    x_axis = AxisSpec.from_json(chart["x"])
    y_axis = AxisSpec.from_json(chart["y"])
    grid_max_sat = float(bm.get("grid_max_sat", 0.15))
    nd = _neutral_darkness(src_img.rgb, src_img.mask, grid_max_sat)
    try:
        frame = find_bitmap_frame(nd, bm["approx_frame_px"])
        gm = bm.get("grid_mode", "full")
        gx_mode = gm.get("x", "full") if isinstance(gm, dict) else gm
        gy_mode = gm.get("y", "full") if isinstance(gm, dict) else gm
        x_map = fit_bitmap_axis(nd, frame, x_axis, "x", gx_mode, src_img.dpi, src_img.width)
        y_map = fit_bitmap_axis(nd, frame, y_axis, "y", gy_mode, src_img.dpi, src_img.height)
    except CalibrationError as exc:
        raise DigitizeError(f"{cid}: {exc}") from exc

    calib = Calibration(frame=frame, x=x_map, y=y_map)
    h, w = src_img.height, src_img.width
    boxes_mask = np.ones((h, w), dtype=float)
    mask_boxes = bm.get("mask_boxes", [])
    ignore_boxes = bm.get("ignore_boxes", [])
    _apply_boxes(boxes_mask, mask_boxes, frame)
    if "strip_solid_seed" not in bm:
        _apply_boxes(boxes_mask, ignore_boxes, frame)

    # 提取曲线原始像素点
    curve_specs = chart["curves"]
    raw_by_label: dict[str, np.ndarray] = {}
    if is_layers:
        layer_map = bm["layers"]["curves"]
        # 先提取独立主曲线，便于处理汇合并线（coalesce_onto）
        for cs in curve_specs:
            lbl = cs["label"]
            lname = layer_map.get(lbl) or (cs.get("match") or {}).get("layer")
            if lname not in page_images:
                raise DigitizeError(f"{cid}/{lbl}: layer image {lname!r} not found")
            lim = page_images[lname]
            weights = (lim.mask.astype(float) if lim.mask is not None else _neutral_darkness(lim.rgb, None, 1.0)) * boxes_mask
            raw_by_label[lbl] = _extract_single_curve(weights, frame)
        for cs in curve_specs:
            if "coalesce_onto" in cs:
                lbl = cs["label"]
                target_lbl = cs["coalesce_onto"]["target"]
                base_pts = raw_by_label[lbl]
                tgt_pts = raw_by_label[target_lbl]
                tail = tgt_pts[tgt_pts[:, 0] > base_pts[-1, 0]]
                if len(tail):
                    raw_by_label[lbl] = np.vstack([base_pts, tail])
    elif bm.get("curve_mode") == "color" or any("rgb" in (c.get("match") or {}) for c in curve_specs):
        all_rgbs = [c["match"]["rgb"] for c in curve_specs if "match" in c and "rgb" in c["match"]]
        # 中性曲线需要去除网格干扰
        for cs in curve_specs:
            lbl = cs["label"]
            m = cs.get("match") or {}
            if "rgb" not in m:
                raise DigitizeError(f"{cid}/{lbl}: color curve_mode requires match.rgb")
            other = [r for r in all_rgbs if r != m["rgb"]]
            col_tol = float(m.get("color_tol", 65.0))
            pts = _extract_color_curve(src_img.rgb, frame, m["rgb"], col_tol, other, boxes_mask)
            raw_by_label[lbl] = pts
    else:
        ink = (src_img.mask.astype(float) if src_img.mask is not None else np.clip(1.0 - src_img.rgb.astype(float).mean(axis=-1) / 255.0, 0.0, 1.0))
        ink = _suppress_grid_ink(
            ink * boxes_mask,
            None if src_img.mask is not None else src_img.rgb,
            frame,
            x_map.positions,
            y_map.positions,
            src_img.mask is not None,
            gx_mode=gx_mode,
            gy_mode=gy_mode,
        )
        thresh = float(bm.get("cluster_thresh", 0.22))
        if "strip_solid_seed" in bm:
            seed_hd = int(bm["strip_solid_seed"])
            max_hd_y = float(bm.get("strip_solid_max_y", frame.y0 + (frame.y1 - frame.y0) * 0.55))
            min_hd_slp = float(bm.get("strip_solid_min_slope", 0.22))
            fx0_i = int(math.ceil(frame.x0 + 1.5))
            fx1_i = int(math.floor(frame.x1 - 1.5))
            fy0_i = int(math.ceil(frame.y0 + 3.0))
            fy1_i = int(math.floor(frame.y1 - 1.5))
            hd_seeds = [
                c for c in _col_clusters(ink[fy0_i : fy1_i + 1, seed_hd], thresh=thresh)
                if (c[0] + fy0_i) < max_hd_y and c[1] >= 1.5
            ]
            stripped = ink.copy()
            for cy0, _m0, _r0, _r1 in hd_seeds:
                for step_dir in (-1, 1):
                    cur_y = cy0 + fy0_i
                    slope = 0.0
                    pts = [(seed_hd, cur_y, slope)]
                    col_rng = range(seed_hd - 1, fx0_i - 1, -1) if step_dir < 0 else range(seed_hd + 1, fx1_i + 1)
                    for cc in col_rng:
                        pred = cur_y + step_dir * slope
                        cands = _col_clusters(ink[fy0_i : fy1_i + 1, cc], thresh=thresh)
                        near = [cl for cl in cands if abs((cl[0] + fy0_i) - pred) <= 4.5]
                        if near:
                            best = min(near, key=lambda cl: abs((cl[0] + fy0_i) - pred))
                            cur_y = best[0] + fy0_i
                        else:
                            cur_y = pred
                        if len(pts) >= 3:
                            tail = pts[-min(8, len(pts)) :]
                            xs_w = np.array([p[0] for p in tail])
                            ys_w = np.array([p[1] for p in tail])
                            if abs(xs_w[-1] - xs_w[0]) >= 2.0:
                                slope = float(np.polyfit(xs_w, ys_w, 1)[0])
                        pts.append((cc, cur_y, slope))
                    for cc, yy, slp in pts:
                        if abs(slp) >= min_hd_slp:
                            rr = int(round(yy))
                            stripped[max(0, rr - 2) : rr + 3, cc] = 0.0
            ignore_mask = np.ones((h, w), dtype=float)
            _apply_boxes(ignore_mask, ignore_boxes, frame)
            ink = stripped * ignore_mask
        min_cw = int(bm.get("min_cluster_width", 0))
        min_cm = float(bm.get("min_cluster_mass", 0.0))
        if min_cw > 1 or min_cm > 0.0:
            filtered = np.zeros_like(ink)
            fx0_i = int(math.ceil(frame.x0 + 1.5))
            fx1_i = int(math.floor(frame.x1 - 1.5))
            fy0_i = int(math.ceil(frame.y0 + 0.8))
            fy1_i = int(math.floor(frame.y1 - 0.8))
            for col in range(fx0_i, fx1_i + 1):
                for _yc, mass, rmin, rmax in _col_clusters(ink[fy0_i : fy1_i + 1, col], thresh=thresh):
                    if (rmax - rmin + 1) >= min_cw and mass >= min_cm:
                        filtered[fy0_i + rmin : fy0_i + rmax + 1, col] = ink[fy0_i + rmin : fy0_i + rmax + 1, col]
            ink = filtered
        if len(curve_specs) == 1:
            raw_by_label[curve_specs[0]["label"]] = _extract_single_curve(ink, frame, thresh=thresh)
        else:
            if bm.get("trace_mode") == "bundle":
                tracks = _extract_bundled_monochrome(
                    ink, frame, len(curve_specs), bm.get("seed_col"), thresh=thresh, max_gap_px=bm.get("max_gap_px")
                )
            else:
                tracks = _extract_multi_monochrome(ink, frame, len(curve_specs), max_gap_px=int(bm.get("max_gap_px", 20)), thresh=thresh)
            # 先按 style / x_range match，再用 order_by 排序其余
            free = list(tracks)
            chart_pts_map = {
                id(t[0]): np.stack([x_map.to_value(t[0][:, 0]), y_map.to_value(t[0][:, 1])], axis=1) for t in tracks
            }
            for cs in curve_specs:
                m = cs.get("match") or {}
                if not m:
                    continue
                hits = []
                for tr in free:
                    duty = tr[1]
                    if m.get("style") == "solid" and duty < 0.86:
                        continue
                    if m.get("style") == "dashed" and duty >= 0.86:
                        continue
                    if "x_range" in m:
                        cp = chart_pts_map[id(tr[0])]
                        lo, hi = m["x_range"]
                        if cp[:, 0].min() < lo or cp[:, 0].max() > hi:
                            continue
                    if "y_range" in m:
                        cp = chart_pts_map[id(tr[0])]
                        lo, hi = m["y_range"]
                        if cp[:, 1].min() < lo or cp[:, 1].max() > hi:
                            continue
                    hits.append(tr)
                if len(hits) != 1:
                    raise DigitizeError(f"{cid}/{cs['label']}: bitmap match found {len(hits)} tracks, expected 1")
                raw_by_label[cs["label"]] = hits[0][0]
                free = [tr for tr in free if tr is not hits[0]]
            rest = [cs for cs in curve_specs if not (cs.get("match") or {})]
            if rest:
                order = chart["order_by"]
                key = order["key"]

                def score(tr):
                    cp = chart_pts_map[id(tr[0])]
                    cx, cy = cp[:, 0], cp[:, 1]
                    return {
                        "mean_y": float(cy.mean()),
                        "max_y": float(cy.max()),
                        "min_y": float(cy.min()),
                        "x_at_max_y": float(cx[np.argmax(cy)]),
                        "y_at_min_x": float(cy[np.argmin(cx)]),
                        "min_x": float(cx.min()),
                        "max_x": float(cx.max()),
                    }[key]

                free.sort(key=score, reverse=bool(order.get("descending")))
                for cs, tr in zip(rest, free):
                    raw_by_label[cs["label"]] = tr[0]

    step = GRID_STEP[x_axis.quantity]
    result = BitmapChartResult(
        chart=chart,
        doc_id=doc_id,
        calibration=calib,
        source_image=src_img,
        mask_boxes=[b["box"] for b in mask_boxes],
        ignore_boxes=[b["box"] for b in ignore_boxes],
    )
    for cs in curve_specs:
        lbl = cs["label"]
        pts = raw_by_label[lbl]
        cx = x_map.to_value(pts[:, 0])
        cy = y_map.to_value(pts[:, 1])
        if x_axis.scale == "log":
            cx = 10.0**cx
        if y_axis.scale == "log":
            cy = 10.0**cy
        x_start, values, check = resample(cx, cy, step)
        if chart["kind"] == "characteristic_curve":
            # 位图像素量化与陡峭曲线线宽噪声预算严格限制在 BITMAP_MONOTONIC_CAP (0.035) 以内
            p90_dy = float(np.percentile(np.abs(np.diff(pts[:, 1])), 90)) if len(pts) >= 2 else 0.0
            px_noise = min(BITMAP_MONOTONIC_CAP, max(0.020, max(2.0, 6.0 * p90_dy) * abs(y_map.slope)))
            check.update(
                check_monotonic(
                    values,
                    x_start,
                    step,
                    cs.get("monotonic_exception"),
                    f"{cid}/{lbl}",
                    decreasing=(material_type == "color_reversal"),
                    noise_floor=px_noise,
                )
            )
        result.curves.append(BitmapCurveResult(lbl, pts, x_start, step, values, check))
    return result


def render_bitmap_svg(result: BitmapChartResult) -> str:
    from .overlay import curve_color, label_summary

    calib = result.calibration
    frame = calib.frame
    img = result.source_image
    buf = io.BytesIO()
    Image.fromarray(img.rgb).save(buf, format="PNG")
    b64 = base64.b64encode(buf.getvalue()).decode("ascii")

    top_pad = 58
    scale = 2 if img.width < 900 else 1
    w, h = img.width * scale, img.height * scale + top_pad
    chart = result.chart
    parts = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}" font-family="Helvetica, Arial, sans-serif">',
        '<rect width="100%" height="100%" fill="white"/>',
        f'<text x="8" y="16" font-size="13">{result.doc_id} p{chart["page"]} {img.name} ({img.width}x{img.height} {img.pdf_filter}): bitmap overlay</text>',
        f'<text x="8" y="33" font-size="11">max tick residual x {calib.x.max_residual:.4g} (tol {calib.x.tolerance:.3g}), y {calib.y.max_residual:.4g} (tol {calib.y.tolerance:.3g})</text>',
        f'<text x="8" y="49" font-size="11">tick labels: x {label_summary(calib.x.label_check)}, y {label_summary(calib.y.label_check)}</text>',
        f'<image x="0" y="{top_pad}" width="{img.width * scale}" height="{img.height * scale}" href="data:image/png;base64,{b64}"/>',
        f'<rect x="{frame.x0 * scale:.2f}" y="{frame.y0 * scale + top_pad:.2f}" width="{(frame.x1 - frame.x0) * scale:.2f}" height="{(frame.y1 - frame.y0) * scale:.2f}" fill="none" stroke="#00bcd4" stroke-width="1.5"/>',
    ]
    for bx in result.mask_boxes + result.ignore_boxes:
        x0, y0, x1, y1 = bx
        parts.append(
            f'<rect x="{x0 * scale:.1f}" y="{y0 * scale + top_pad:.1f}" width="{(x1 - x0) * scale:.1f}" height="{(y1 - y0) * scale:.1f}" fill="#9c27b0" fill-opacity="0.16" stroke="#9c27b0" stroke-width="1"/>'
        )
    for pos, lab, res in zip(calib.x.positions, calib.x.labels, calib.x.residuals):
        val = 10.0**lab if calib.x.scale == "log" else lab
        parts.append(f'<line x1="{pos * scale:.2f}" y1="{frame.y1 * scale + top_pad - 6:.2f}" x2="{pos * scale:.2f}" y2="{frame.y1 * scale + top_pad + 10:.2f}" stroke="#d0021b" stroke-width="1.5"/>')
        parts.append(f'<text x="{pos * scale + 2:.1f}" y="{frame.y1 * scale + top_pad + 20:.1f}" font-size="10" fill="#d0021b">{val:g}</text>')
    for pos, lab, res in zip(calib.y.positions, calib.y.labels, calib.y.residuals):
        val = 10.0**lab if calib.y.scale == "log" else lab
        parts.append(f'<line x1="{frame.x0 * scale - 10:.2f}" y1="{pos * scale + top_pad:.2f}" x2="{frame.x0 * scale + 6:.2f}" y2="{pos * scale + top_pad:.2f}" stroke="#d0021b" stroke-width="1.5"/>')
        parts.append(f'<text x="{max(4.0, frame.x0 * scale - 46):.1f}" y="{pos * scale + top_pad - 2:.1f}" font-size="10" fill="#d0021b">{val:g}</text>')
    for idx, curve in enumerate(result.curves):
        color = curve_color(curve.label, idx)
        poly = " ".join(f"{px * scale:.1f},{py * scale + top_pad:.1f}" for px, py in curve.raw_px[::2])
        parts.append(f'<polyline points="{poly}" fill="none" stroke="{color}" stroke-width="2" stroke-opacity="0.75"/>')
        xs = curve.x_start + curve.x_step * np.arange(len(curve.values))
        if calib.x.scale == "log":
            xs = np.log10(xs)
        vals = np.asarray(curve.values, dtype=float)
        if calib.y.scale == "log":
            vals = np.log10(vals)
        pxs = calib.x.to_position(xs)
        pys = calib.y.to_position(vals)
        dots = "".join(f'<circle cx="{a * scale:.1f}" cy="{b * scale + top_pad:.1f}" r="2.0"/>' for a, b in zip(pxs[::4], pys[::4]))
        parts.append(f'<g fill="#ff8c00">{dots}</g>')
        parts.append(f'<text x="{pxs[-1] * scale + 4:.1f}" y="{pys[-1] * scale + top_pad:.1f}" font-size="11" fill="{color}">{curve.label}</text>')
    parts.append("</svg>\n")
    return "\n".join(parts)
