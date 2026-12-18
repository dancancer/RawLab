"""Spectral film & print physics model using self-digitized A0 data and open standards."""

from __future__ import annotations

import json
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Sequence

import numpy as np
from scipy.interpolate import PchipInterpolator
from scipy.optimize import nnls

from . import DATA_DIR
from .spectral_prior import M_REC2020_TO_XYZ, UV_MAX, UV_MIN, ReflectancePriorTable
from .standards import StandardTables, daylight_illuminant, planckian_illuminant


def acescct_to_linear(c: np.ndarray) -> np.ndarray:
    c = np.asarray(c, dtype=np.float64)
    break_c = 10.5402377416545 * 0.0078125 + 0.0729055341958355
    return np.where(
        c <= break_c,
        np.maximum(0.0, (c - 0.0729055341958355) / 10.5402377416545),
        np.exp2(c * 17.52 - 9.72),
    )


def linear_srgb_to_rec2020(rgb: np.ndarray) -> np.ndarray:
    m = np.array(
        [
            [0.6274039, 0.3292830, 0.0433131],
            [0.0690973, 0.9195404, 0.0113623],
            [0.0163914, 0.0880133, 0.8955953],
        ],
        dtype=np.float64,
    )
    return np.maximum(0.0, rgb @ m.T)


def xyz_to_linear_srgb(xyz: np.ndarray) -> np.ndarray:
    # Exact inverse of IEC 61966-2-1 sRGB D65 -> XYZ
    m = np.array(
        [
            [3.2404542, -1.5371385, -0.4985314],
            [-0.9692660, 1.8760108, 0.0415560],
            [0.0556434, -0.2040259, 1.0572252],
        ],
        dtype=np.float64,
    )
    return xyz @ m.T


def soft_gamut_compress_srgb(rgb: np.ndarray) -> np.ndarray:
    """Smoothly roll negative out-of-gamut excursions toward luma while preserving in-gamut color."""
    lum = 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]
    lum = np.maximum(lum, 0.0)
    min_c = np.minimum(np.minimum(rgb[..., 0], rgb[..., 1]), rgb[..., 2])
    need = (min_c < 0.0) & (lum > 1e-7)
    scale = np.ones_like(lum)
    scale[need] = lum[need] / np.maximum(lum[need] - min_c[need], 1e-7)
    out = lum[..., None] + (rgb - lum[..., None]) * scale[..., None]
    # Gentle highlight shoulder compression above 0.90 toward 1.0 to avoid hard channel clipping
    hi = out > 0.90
    if np.any(hi):
        excess = np.maximum(out - 0.90, 0.0)
        out = np.where(hi, 0.90 + 0.10 * np.tanh(excess / 0.22), out)
    return np.clip(out, 0.0, 1.0)


def _curve_xy(curve: dict) -> tuple[np.ndarray, np.ndarray]:
    vals = np.asarray(curve["values"], dtype=np.float64)
    x = curve["x_start"] + curve["x_step"] * np.arange(len(vals), dtype=np.float64)
    return x, vals


def _extrapolate_log_sensitivity(curve: dict, wl_grid: np.ndarray, slope_uv: float = 0.055, slope_ir: float = 0.065) -> np.ndarray:
    x, y = _curve_xy(curve)
    # Estimate boundary decay slopes if reasonable, else clamp to physical decay
    s_lo = float((y[min(5, len(y) - 1)] - y[0]) / max(x[min(5, len(y) - 1)] - x[0], 1.0))
    s_lo = float(np.clip(s_lo, 0.02, 0.09)) if s_lo > 0.0 else slope_uv
    s_hi = float((y[-1] - y[-1 - min(5, len(y) - 1)]) / max(x[-1] - x[-1 - min(5, len(y) - 1)], 1.0))
    s_hi = float(np.clip(-s_hi, 0.025, 0.10)) if s_hi < 0.0 else slope_ir

    log_s = np.empty(len(wl_grid), dtype=np.float64)
    for i, w in enumerate(wl_grid):
        if w < x[0]:
            log_s[i] = y[0] - s_lo * (x[0] - w)
        elif w > x[-1]:
            log_s[i] = y[-1] - s_hi * (w - x[-1])
        else:
            log_s[i] = float(np.interp(w, x, y))
    return np.power(10.0, np.clip(log_s, -12.0, 10.0))


def _extrapolate_dye_density(curve: dict, wl_grid: np.ndarray, decay_rate: float = 0.035) -> np.ndarray:
    x, y = _curve_xy(curve)
    y = np.maximum(y, 0.0)
    out = np.empty(len(wl_grid), dtype=np.float64)
    for i, w in enumerate(wl_grid):
        if w < x[0]:
            out[i] = y[0] * np.exp(-decay_rate * (x[0] - w))
        elif w > x[-1]:
            out[i] = y[-1] * np.exp(-decay_rate * (w - x[-1]))
        else:
            out[i] = float(np.interp(w, x, y))
    return np.maximum(out, 0.0)


def _extrapolate_base_density(curve: dict, wl_grid: np.ndarray) -> np.ndarray:
    x, y = _curve_xy(curve)
    y = np.maximum(y, 0.0)
    out = np.empty(len(wl_grid), dtype=np.float64)
    for i, w in enumerate(wl_grid):
        if w < x[0]:
            out[i] = y[0]
        elif w > x[-1]:
            # Base / orange-mask cyan tail decays smoothly past 700 nm
            out[i] = y[-1] * np.exp(-0.015 * (w - x[-1]))
        else:
            out[i] = float(np.interp(w, x, y))
    return np.maximum(out, 0.0)


@dataclass
class FilmMaterialData:
    material_id: str
    product: str
    material_type: str
    wl: np.ndarray
    sens: np.ndarray            # (81, 3) [B/Y, G/M, R/C] or (81, 1) for B&W
    dyes: np.ndarray            # (81, 3) [Y, M, C] normalized peak 1.0, or (81, 1) flat for B&W
    d_min: np.ndarray           # (81,) base + minimum density spectrum
    char_x: np.ndarray          # (M,) common logH grid
    char_y: np.ndarray          # (M, 3) or (M, 1) characteristic density [B/Y, G/M, R/C]
    is_reversal: bool = False
    is_bw: bool = False
    inferred_rules: list[str] = field(default_factory=list)
    mtf_curves: dict[str, tuple[np.ndarray, np.ndarray]] = field(default_factory=dict)
    granularity_curves: dict[str, tuple[np.ndarray, np.ndarray]] = field(default_factory=dict)


def _load_optional_chart_curves(doc: dict, kind: str) -> dict[str, tuple[np.ndarray, np.ndarray]]:
    for c in doc.get("charts", []):
        if c.get("kind") == kind:
            out: dict[str, tuple[np.ndarray, np.ndarray]] = {}
            for cv in c.get("curves", []):
                x, y = _curve_xy(cv)
                out[cv["label"]] = (x, y)
            return out
    return {}


def _find_chart(doc: dict, kind: str, chart_id_substr: str | None = None) -> dict:
    for c in doc["charts"]:
        if c["kind"] == kind:
            if chart_id_substr is None or chart_id_substr in c["chart_id"]:
                return c
    raise KeyError(f"{doc['material_id']}: chart kind={kind} substr={chart_id_substr} not found")


def _find_curve(chart: dict, label_options: Sequence[str]) -> dict:
    by_label = {cv["label"]: cv for cv in chart["curves"]}
    for opt in label_options:
        if opt in by_label:
            return by_label[opt]
    raise KeyError(f"{chart['chart_id']}: none of {label_options} in {list(by_label)}")


def _resample_char_curves(curves: Sequence[dict], decreasing: bool = False) -> tuple[np.ndarray, np.ndarray]:
    xs_list = []
    ys_list = []
    for cv in curves:
        x, y = _curve_xy(cv)
        xs_list.append(x)
        ys_list.append(y)
    lo = min(x[0] for x in xs_list)
    hi = max(x[-1] for x in xs_list)
    grid = np.arange(lo, hi + 1e-6, 0.01, dtype=np.float64)
    cols = []
    for x, y in zip(xs_list, ys_list):
        yi = np.interp(grid, x, y, left=y[0], right=y[-1])
        yi = np.minimum.accumulate(yi) if decreasing else np.maximum.accumulate(yi)
        cols.append(yi)
    return grid, np.stack(cols, axis=1)


def _decompose_neutral_to_ymc(
    d_net_neutral: np.ndarray,
    template_dyes: np.ndarray,
    wl: np.ndarray,
) -> np.ndarray:
    """Decompose a single midscale-neutral net spectrum into 3 normalized Y/M/C dye curves."""
    weights, _ = nnls(template_dyes, np.maximum(d_net_neutral, 0.0))
    weights = np.maximum(weights, 1e-4)
    recon = template_dyes @ weights
    dyes = np.empty_like(template_dyes)
    for j in range(3):
        contrib = template_dyes[:, j] * weights[j]
        # Attribute residual proportionally so weighted sum matches digitized midscale_neutral
        frac = np.where(recon > 1e-5, contrib / np.maximum(recon, 1e-5), 0.0)
        adjusted = np.maximum(frac * d_net_neutral, 0.0)
        peak = float(np.max(adjusted))
        dyes[:, j] = adjusted / peak if peak > 1e-6 else template_dyes[:, j]
    return dyes


def load_color_material(
    material_id: str,
    tables: StandardTables,
    data_dir: Path = DATA_DIR,
    char_chart_substr: str | None = None,
    template_dyes: np.ndarray | None = None,
    char_override_from: str | None = None,
    extra_rules: Sequence[str] = (),
) -> FilmMaterialData:
    doc = json.loads((data_dir / f"{material_id}.json").read_text(encoding="utf-8"))
    wl = tables.wl
    mtype = doc["type"]
    is_rev = (mtype == "color_reversal")
    rules = list(extra_rules) + ["gaussian_tail_extrapolation"]

    sens_chart = _find_chart(doc, "spectral_sensitivity")
    sens = np.stack(
        [
            _extrapolate_log_sensitivity(_find_curve(sens_chart, ("yellow_forming_layer",)), wl),
            _extrapolate_log_sensitivity(_find_curve(sens_chart, ("magenta_forming_layer",)), wl),
            _extrapolate_log_sensitivity(_find_curve(sens_chart, ("cyan_forming_layer",)), wl),
        ],
        axis=1,
    )

    if char_override_from is not None:
        char_doc = json.loads((data_dir / f"{char_override_from}.json").read_text(encoding="utf-8"))
        char_chart = _find_chart(char_doc, "characteristic_curve")
        rules.append(f"characteristic_curve_inferred_from:{char_override_from}")
    else:
        char_chart = _find_chart(doc, "characteristic_curve", char_chart_substr)

    char_x, char_y = _resample_char_curves(
        [
            _find_curve(char_chart, ("blue",)),
            _find_curve(char_chart, ("green",)),
            _find_curve(char_chart, ("red",)),
        ],
        decreasing=is_rev,
    )

    dye_chart = _find_chart(doc, "spectral_dye_density")
    by_label = {cv["label"]: cv for cv in dye_chart["curves"]}
    if "minimum_density" in by_label:
        d_min = _extrapolate_base_density(by_label["minimum_density"], wl)
    else:
        # Paper / reversal clear base fallback
        d_min = np.full(len(wl), 0.08 if mtype == "paper" else 0.12, dtype=np.float64)
        rules.append("flat_dmin_base_density")

    if all(k in by_label for k in ("yellow_dye", "magenta_dye", "cyan_dye")):
        dyes = np.stack(
            [
                _extrapolate_dye_density(by_label["yellow_dye"], wl, 0.032),
                _extrapolate_dye_density(by_label["magenta_dye"], wl, 0.032),
                _extrapolate_dye_density(by_label["cyan_dye"], wl, 0.025),
            ],
            axis=1,
        )
        for j in range(3):
            pk = float(np.max(dyes[:, j]))
            if pk > 1e-6:
                dyes[:, j] /= pk
    elif "midscale_neutral" in by_label and template_dyes is not None:
        d_mid = _extrapolate_base_density(by_label["midscale_neutral"], wl)
        d_net = np.maximum(d_mid - d_min, 0.0)
        dyes = _decompose_neutral_to_ymc(d_net, template_dyes, wl)
        rules.append("decompose_midscale_neutral_to_ymc_dyes")
    else:
        raise ValueError(f"{material_id}: missing isolated dye curves and no template provided")

    return FilmMaterialData(
        material_id=material_id,
        product=doc["product"],
        material_type=mtype,
        wl=wl,
        sens=sens,
        dyes=dyes,
        d_min=d_min,
        char_x=char_x,
        char_y=char_y,
        is_reversal=is_rev,
        is_bw=False,
        inferred_rules=rules,
        mtf_curves=_load_optional_chart_curves(doc, "mtf"),
        granularity_curves=_load_optional_chart_curves(doc, "granularity"),
    )


def load_bw_material(
    material_id: str,
    tables: StandardTables,
    data_dir: Path = DATA_DIR,
    char_chart_substr: str | None = None,
    char_curve_label: str | None = None,
    sens_curve_label: str = "emulsion",
    extra_rules: Sequence[str] = (),
) -> FilmMaterialData:
    doc = json.loads((data_dir / f"{material_id}.json").read_text(encoding="utf-8"))
    wl = tables.wl
    sens_chart = _find_chart(doc, "spectral_sensitivity")
    sens_cv = _find_curve(sens_chart, (sens_curve_label,))
    sens = _extrapolate_log_sensitivity(sens_cv, wl)[:, None]

    char_chart = _find_chart(doc, "characteristic_curve", char_chart_substr)
    cv = char_chart["curves"][0] if char_curve_label is None else _find_curve(char_chart, (char_curve_label,))
    cx, cy = _curve_xy(cv)
    cy = np.maximum.accumulate(cy)
    dyes = np.ones((len(wl), 1), dtype=np.float64)
    d_min = np.full(len(wl), float(cy[0]), dtype=np.float64)
    return FilmMaterialData(
        material_id=material_id,
        product=doc["product"],
        material_type=doc["type"],
        wl=wl,
        sens=sens,
        dyes=dyes,
        d_min=d_min,
        char_x=cx,
        char_y=cy[:, None],
        is_reversal=False,
        is_bw=True,
        inferred_rules=list(extra_rules) + ["gaussian_tail_extrapolation", "bw_achromatic_silver_density"],
        mtf_curves=_load_optional_chart_curves(doc, "mtf"),
        granularity_curves=_load_optional_chart_curves(doc, "granularity"),
    )


def eval_characteristic(mat: FilmMaterialData, log_h: np.ndarray) -> np.ndarray:
    """Evaluate H&D characteristic curve with smooth shoulder compression beyond published log_h."""
    n_ch = mat.char_y.shape[1]
    out = np.empty((*log_h.shape[:-1], n_ch), dtype=np.float64)
    x0, x1 = float(mat.char_x[0]), float(mat.char_x[-1])
    for ch in range(n_ch):
        y = mat.char_y[:, ch]
        lh = log_h[..., ch]
        val = np.interp(lh, mat.char_x, y, left=y[0], right=y[-1])
        # Gentle shoulder extension past x1 (for negatives/papers) or toe extension below x0 (for reversals)
        if not mat.is_reversal:
            slope = max(0.0, float((y[-1] - y[-min(15, len(y))]) / max(mat.char_x[-1] - mat.char_x[-min(15, len(y))], 0.05)))
            hi = lh > x1
            if np.any(hi) and slope > 1e-4:
                val = np.where(hi, y[-1] + 0.12 * np.tanh((lh - x1) * slope / 0.12), val)
        else:
            slope = max(0.0, float((y[0] - y[min(15, len(y) - 1)]) / max(mat.char_x[min(15, len(y) - 1)] - mat.char_x[0], 0.05)))
            lo = lh < x0
            if np.any(lo) and slope > 1e-4:
                val = np.where(lo, y[0] + 0.12 * np.tanh((x0 - lh) * slope / 0.12), val)
        out[..., ch] = val
    return out


def solve_dye_amounts_vectorized(
    target_status_d: np.ndarray,  # (N, 3) [B/Y, G/M, R/C]
    d_min: np.ndarray,            # (81,)
    dyes: np.ndarray,             # (81, 3) [Y, M, C]
    status_pi: np.ndarray,        # (81, 3) [R, G, B]
    iters: int = 8,
) -> np.ndarray:
    """Solve non-negative dye amounts (N, 3) [Y, M, C] matching Status M/A density."""
    # Reorder status_pi from [R, G, B] -> [B, G, R] to match [Y, M, C]
    pi_bgr = status_pi[:, [2, 1, 0]]  # (81, 3)
    t_min = np.power(10.0, -d_min)
    d_min_status = -np.log10(np.maximum(t_min @ pi_bgr, 1e-12))  # (3,)

    # Initial guess from diagonal dye absorption
    net_d = np.maximum(target_status_d - d_min_status[None, :], 0.0)
    diag = np.maximum(np.sum(dyes * pi_bgr, axis=0), 0.1)
    a = net_d / diag[None, :]
    ln10 = np.log(10.0)

    for _ in range(iters):
        d_tot = d_min[None, :] + a @ dyes.T  # (N, 81)
        trans = np.power(10.0, -np.clip(d_tot, 0.0, 12.0))
        s = np.maximum(trans @ pi_bgr, 1e-12)  # (N, 3)
        d_cur = -np.log10(s)
        res = d_cur - target_status_d  # (N, 3)
        # J[n, k, j] = (sum_w trans[n, w] * dyes[w, j] * pi_bgr[w, k]) / s[n, k]
        # Compute (N, 3_k, 3_j)
        num = np.einsum("nw,wj,wk->nkj", trans, dyes, pi_bgr)
        jac = num / s[:, :, None]
        # Regularize slightly for high-density stability
        jac += 1e-4 * np.eye(3)[None, :, :]
        step = np.linalg.solve(jac, res[..., None])[..., 0]
        a = np.clip(a - 0.85 * step, 0.0, 8.0)

    return a


def speed_point_log_h(mat: FilmMaterialData, above_dmin: float = 0.20) -> np.ndarray:
    n_ch = mat.char_y.shape[1]
    pts = np.empty(n_ch, dtype=np.float64)
    for ch in range(n_ch):
        y = mat.char_y[:, ch]
        if not mat.is_reversal:
            target = float(np.min(y)) + above_dmin
            idx = int(np.searchsorted(y, target))
        else:
            target = float(np.max(y)) - above_dmin
            idx = int(np.searchsorted(-y, -target))
        pts[ch] = float(mat.char_x[min(idx, len(mat.char_x) - 1)])
    return pts


def _apply_point_inhibition(
    log_h_raw: np.ndarray,
    mat: FilmMaterialData,
    log_h_neutral_curve: np.ndarray,
    dir_matrix: np.ndarray,
    steps: int = 12,
) -> np.ndarray:
    """Point-wise DIR coupler development inhibition keeping neutral ramp on datasheet H&D curve."""
    if np.allclose(dir_matrix, 0.0):
        return log_h_raw
    lh = log_h_raw.copy()
    for _ in range(steps):
        d_cur = eval_characteristic(mat, lh)
        d_min_ch = np.min(mat.char_y, axis=0)
        net_cur = np.maximum(d_cur - d_min_ch[None, :], 0.0)
        # Neutral reference dye load at the average effective log exposure of the pixel
        lh_avg = np.mean(lh, axis=-1, keepdims=True)
        d_neu = eval_characteristic(mat, np.repeat(lh_avg, 3, axis=-1))
        net_neu = np.maximum(d_neu - d_min_ch[None, :], 0.0)
        # Differential inhibition accentuates color separation relative to neutral gray
        delta = net_cur - net_neu
        inhibit = delta @ dir_matrix.T
        lh = 0.5 * lh + 0.5 * (log_h_raw - inhibit)
    return lh


@dataclass
class StockBakeConfig:
    stock_id: str                 # v21 Edit JSON ID (e.g. "Portra 400", "CineStill 800T")
    display_name: str             # non-trademark descriptive name
    system: str                   # PhotoColor | Vision3 | PhotoReversal | PhotoBW
    default_print: str
    material_id: str
    native_iso: float
    grain_factor: float
    is_free: bool = False
    since_major: int = 1
    illuminant_cct: float = 5500.0
    exposure_offset_ev: float = 0.0
    midgray_above_speed: float = 0.90
    dir_strength: float = 0.14
    gamma_scale: float = 1.0
    toe_lift: float = 0.0
    warm_highlight_bias: tuple[float, float, float] = (0.0, 0.0, 0.0)
    unbacked_halation: bool = False
    hal_default_amount: float = 0.65
    hal_default_amber: float = 0.26
    char_chart_substr: str | None = None
    char_curve_label: str | None = None
    log_h_matrix: tuple[tuple[float, float, float], tuple[float, float, float], tuple[float, float, float]] | None = None
    exposure_matrix: tuple[tuple[float, float, float], tuple[float, float, float], tuple[float, float, float]] | None = None
    channel_gamma: tuple[float, float, float] = (1.0, 1.0, 1.0)
    channel_offset: tuple[float, float, float] = (0.0, 0.0, 0.0)
    print_balance_rgb: tuple[float, float, float] = (0.0, 0.0, 0.0)
    target_gray_y: float = 0.155
    tone_knots_lh: tuple[float, ...] | tuple[tuple[float, ...], ...] | None = None
    chroma_interlayer: tuple[tuple[float, ...], ...] | None = None
    bw_rgb_mix: tuple[float, tuple[float, float, float]] | None = None
    extra_rules: tuple[str, ...] = ()


TONE_LOG_H_KNOTS = np.array([-1.5, -1.0, -0.5, -0.25, 0.0, 0.25, 0.5, 1.0, 1.5], dtype=np.float64)
TONE_LOG_H_KNOTS_13 = np.array(
    [-1.5, -1.2, -0.9, -0.6, -0.4, -0.2, 0.0, 0.2, 0.4, 0.6, 0.9, 1.2, 1.5],
    dtype=np.float64,
)


def _apply_tone_and_chroma_shaping(
    log_h_raw: np.ndarray,
    mid_log_h: np.ndarray,
    cfg: StockBakeConfig,
) -> np.ndarray:
    """Apply smooth neutral tone-spline shaping and neutral-invariant chromatic interlayer correction."""
    out = log_h_raw
    if cfg.tone_knots_lh is not None:
        knots = np.asarray(cfg.tone_knots_lh, dtype=np.float64)
        knot_x = TONE_LOG_H_KNOTS_13 if knots.shape[-1] == len(TONE_LOG_H_KNOTS_13) else TONE_LOG_H_KNOTS
        dx = out - mid_log_h[None, :]
        if knots.ndim == 2 and knots.shape[0] == 3:
            shifted = np.empty_like(out)
            for ch in range(3):
                pchip = PchipInterpolator(knot_x, knots[ch], extrapolate=True)
                shifted[:, ch] = out[:, ch] + pchip(np.clip(dx[:, ch], -2.2, 2.2))
            out = shifted
        else:
            pchip = PchipInterpolator(knot_x, knots, extrapolate=True)
            m_lum = np.clip(np.mean(dx, axis=-1, keepdims=True), -2.2, 2.2)
            out = out + pchip(m_lum)
    if cfg.chroma_interlayer is not None:
        w = np.asarray(cfg.chroma_interlayer, dtype=np.float64)  # (3, 12) or (3, 25)
        dx = out - mid_log_h[None, :]
        m_lum = np.clip(np.mean(dx, axis=-1, keepdims=True), -1.5, 1.5)
        c = np.clip(dx - m_lum, -2.0, 2.0)  # strictly 0 on all neutral grays
        cols = [
            c[:, 0], c[:, 1], c[:, 2],
            m_lum[:, 0] * c[:, 0], m_lum[:, 0] * c[:, 1], m_lum[:, 0] * c[:, 2],
            c[:, 0] ** 2, c[:, 1] ** 2, c[:, 2] ** 2,
            c[:, 0] * c[:, 1], c[:, 1] * c[:, 2], c[:, 2] * c[:, 0],
        ]
        if w.shape[1] >= 25:
            cols.extend([
                c[:, 0] ** 3, c[:, 1] ** 3, c[:, 2] ** 3, c[:, 0] * c[:, 1] * c[:, 2],
                m_lum[:, 0] * (c[:, 0] ** 2), m_lum[:, 0] * (c[:, 1] ** 2), m_lum[:, 0] * (c[:, 2] ** 2),
                m_lum[:, 0] * c[:, 0] * c[:, 1], m_lum[:, 0] * c[:, 1] * c[:, 2], m_lum[:, 0] * c[:, 2] * c[:, 0],
                (m_lum[:, 0] ** 2) * c[:, 0], (m_lum[:, 0] ** 2) * c[:, 1], (m_lum[:, 0] ** 2) * c[:, 2],
            ])
        feats = np.column_stack(cols)
        delta = feats @ w.T
        scale = 0.95 if w.shape[1] >= 25 else 0.90
        out = out + scale * np.tanh(delta / scale)
    return out


# Canonical negative dye/print bridge scale (net printing density range [0, D_PRINT_SPAN])
D_PRINT_MID = 1.15
D_PRINT_SPAN = 2.40


def _compute_canonical_printer_sens(tables: StandardTables, endura: FilmMaterialData) -> np.ndarray:
    """Endura Premier paper spectral sensitivities (B, G, R) used as canonical printer channel reader."""
    return endura.sens  # (81, 3) [B/Y, G/M, R/C]


def bake_color_negative_stock_lut(
    cfg: StockBakeConfig,
    mat: FilmMaterialData,
    tables: StandardTables,
    prior: ReflectancePriorTable,
    canonical_paper: FilmMaterialData,
    lut_size: int = 33,
    use_external_uv_exposure: bool = False,
) -> tuple[np.ndarray, dict]:
    """Bake 33^3 ACEScct(Rec.2020 or layer H) -> normalized net printing density [0, 1]^3."""
    grid_1d = np.linspace(0.0, 1.0, lut_size, dtype=np.float64)
    bb, gg, rr = np.meshgrid(grid_1d, grid_1d, grid_1d, indexing="ij")
    cct = np.stack([rr.ravel(), gg.ravel(), bb.ravel()], axis=-1)  # (N, 3)
    rgb2020 = acescct_to_linear(cct)

    # Scene illuminant
    illum = (
        planckian_illuminant(tables, cfg.illuminant_cct)
        if cfg.illuminant_cct < 4200.0
        else daylight_illuminant(tables, cfg.illuminant_cct)
    )

    # Calibrate per-layer camera exposure gain on 18% flat neutral gray under illuminant
    sens_eff = mat.sens
    if cfg.exposure_matrix is not None:
        m_exp = np.asarray(cfg.exposure_matrix, dtype=np.float64)
        m_exp = m_exp / np.maximum(np.sum(m_exp, axis=1, keepdims=True), 1e-9)
        sens_eff = mat.sens @ m_exp.T
    gray_spec = 0.18 * illum
    q_gray = gray_spec @ sens_eff  # (3,) [B, G, R]
    sp = speed_point_log_h(mat, above_dmin=0.20)
    target_mid_log_h = sp + cfg.midgray_above_speed + cfg.exposure_offset_ev * np.log10(2.0)
    layer_gain = np.power(10.0, target_mid_log_h) / np.maximum(q_gray, 1e-12)

    # Evaluate scene spectra -> layer exposures (or consume pre-computed 192x192 u'v' layer H)
    if use_external_uv_exposure:
        # Enforce physical dark-toe & broadband emulsion layer overlap floor (>=1e-4, >=0.15% of peak)
        # so ACEScct zero-nodes (idx 0..2) never produce -12 logH spreads into log_h_matrix without lifting warm colors.
        h_raw = np.maximum(rgb2020[:, [2, 1, 0]], 0.0)
        h_max = np.max(h_raw, axis=1, keepdims=True)
        h_bgr = np.maximum(h_raw, np.maximum(1.0e-4, 0.0015 * h_max))
        q_raw = h_bgr * (np.power(10.0, target_mid_log_h) / 0.18)[None, :]
    else:
        refl = prior.reconstruct_rec2020(rgb2020)  # (N, 81)
        radiance = refl * illum[None, :]
        q_raw = np.maximum(radiance @ sens_eff, 1e-12) * layer_gain[None, :]
    log_h_raw = np.log10(q_raw)

    # Calibrated spectral interlayer / dye-crosstalk matrix around 18% neutral gray
    # plus per-channel exposure/gamma shaping in [B, G, R] film-layer coordinates.
    if abs(cfg.gamma_scale - 1.0) > 1e-4 or any(abs(g - 1.0) > 1e-4 for g in cfg.channel_gamma):
        cg = np.asarray(cfg.channel_gamma, dtype=np.float64)[None, :]
        log_h_raw = target_mid_log_h[None, :] + (log_h_raw - target_mid_log_h[None, :]) * (cfg.gamma_scale * cg)
    if cfg.log_h_matrix is not None:
        m_lh = np.asarray(cfg.log_h_matrix, dtype=np.float64)
        log_h_raw = target_mid_log_h[None, :] + ((log_h_raw - target_mid_log_h[None, :]) @ m_lh.T)
    if any(abs(o) > 1e-5 for o in cfg.channel_offset):
        log_h_raw = log_h_raw + np.asarray(cfg.channel_offset, dtype=np.float64)[None, :]
    log_h_raw = _apply_tone_and_chroma_shaping(log_h_raw, target_mid_log_h, cfg)

    # Point-wise DIR coupler inhibition
    s = cfg.dir_strength
    dir_mat = np.array(
        [
            [0.0, -0.5 * s, -0.25 * s],
            [-0.45 * s, 0.0, -0.45 * s],
            [-0.25 * s, -0.5 * s, 0.0],
        ],
        dtype=np.float64,
    )
    log_h = _apply_point_inhibition(log_h_raw, mat, target_mid_log_h, dir_mat)

    # Characteristic curve -> Status M density -> solve film dye amounts (Y, M, C)
    target_d = eval_characteristic(mat, log_h)  # (N, 3) [B, G, R]
    if cfg.toe_lift > 0.0:
        d_min_ch = np.min(mat.char_y, axis=0)
        toe_w = np.exp(-np.maximum(target_d - d_min_ch[None, :], 0.0) / 0.35)
        target_d = target_d + cfg.toe_lift * toe_w * np.array([0.08, 0.03, 0.0])[None, :]
    if any(abs(b) > 1e-5 for b in cfg.warm_highlight_bias):
        # Optional subtle shadow-to-highlight tint signature on camera-WB negative
        d_min_ch = np.min(mat.char_y, axis=0)
        mid_d_ref = float(np.mean(eval_characteristic(mat, target_mid_log_h[None, :])))
        rel_luma = np.clip((np.mean(target_d, axis=-1, keepdims=True) - d_min_ch.mean()) / max(mid_d_ref - d_min_ch.mean(), 0.2) * 0.5, 0.0, 1.0)
        # Add warm_highlight_bias in [B, G, R] negative dye density so positive R produces warmer print highlights
        bias_bgr = np.asarray([cfg.warm_highlight_bias[2], cfg.warm_highlight_bias[1], cfg.warm_highlight_bias[0]], dtype=np.float64)[None, :]
        target_d = target_d + rel_luma * bias_bgr * 0.45

    dye_amounts = solve_dye_amounts_vectorized(target_d, mat.d_min, mat.dyes, tables.status_m)
    d_film = mat.d_min[None, :] + dye_amounts @ mat.dyes.T  # (N, 81)

    # Measure film transmittance through canonical printer lamp + paper sensitivities
    lamp = planckian_illuminant(tables, 3200.0)
    paper_w = lamp[:, None] * canonical_paper.sens  # (81, 3) [B, G, R]
    paper_w /= np.sum(paper_w, axis=0, keepdims=True)
    trans_film = np.power(10.0, -np.clip(d_film, 0.0, 10.0))
    print_d = -np.log10(np.maximum(trans_film @ paper_w, 1e-12))  # (N, 3) [B, G, R]

    # Evaluate exact 18% mid-gray point on this stock for optical printer balance
    gray_lh = target_mid_log_h[None, :]
    gray_d = eval_characteristic(mat, gray_lh)
    gray_dyes = solve_dye_amounts_vectorized(gray_d, mat.d_min, mat.dyes, tables.status_m)
    gray_spec_d = mat.d_min[None, :] + gray_dyes @ mat.dyes.T
    gray_print_d = -np.log10(np.maximum(np.power(10.0, -gray_spec_d) @ paper_w, 1e-12))[0]

    # Map printer-balanced net printing density into [0, 1] ordered [R=cyan, G=magenta, B=yellow]
    # Note: print_d is [B, G, R], so reverse to [R, G, B]
    net_pd_rgb = (print_d[:, [2, 1, 0]] - gray_print_d[[2, 1, 0]][None, :]) + D_PRINT_MID
    if any(abs(b) > 1e-5 for b in cfg.print_balance_rgb):
        net_pd_rgb = net_pd_rgb + np.asarray(cfg.print_balance_rgb, dtype=np.float64)[None, :]
    if any(abs(b) > 1e-5 for b in cfg.warm_highlight_bias):
        # Subtle highlight warmth/coolness balance bias (e.g. D2 ColorPlus warm highlights)
        hi_t = np.clip((net_pd_rgb - D_PRINT_MID) / 1.0, 0.0, 1.0)
        bias = np.asarray(cfg.warm_highlight_bias, dtype=np.float64)[None, :]
        net_pd_rgb = net_pd_rgb + hi_t * bias

    norm_density = np.clip(net_pd_rgb / D_PRINT_SPAN, 0.0, 1.0)
    lut = norm_density.reshape(lut_size, lut_size, lut_size, 3)
    meta = {
        "stock": cfg.stock_id,
        "display_name": cfg.display_name,
        "source_material": cfg.material_id,
        "inferred_rules": list(mat.inferred_rules) + list(cfg.extra_rules),
        "scan_gray_dyes_rgb": [float(x) for x in gray_dyes[0, [2, 1, 0]]],
    }
    return lut, meta


def bake_reversal_stock_lut(
    cfg: StockBakeConfig,
    mat: FilmMaterialData,
    tables: StandardTables,
    prior: ReflectancePriorTable,
    lut_size: int = 33,
    use_external_uv_exposure: bool = False,
) -> tuple[np.ndarray, dict]:
    """Bake 33^3 ACEScct(Rec.2020 or layer H) -> normalized removed-dye/transmittance record [0, 1]^3."""
    grid_1d = np.linspace(0.0, 1.0, lut_size, dtype=np.float64)
    bb, gg, rr = np.meshgrid(grid_1d, grid_1d, grid_1d, indexing="ij")
    cct = np.stack([rr.ravel(), gg.ravel(), bb.ravel()], axis=-1)
    rgb2020 = acescct_to_linear(cct)

    illum = daylight_illuminant(tables, cfg.illuminant_cct)
    view_illum = daylight_illuminant(tables, 5000.0)
    view_mat = (tables.cmf_xyz * view_illum[:, None]).T / 100.0
    d65_xyz = np.array([0.95045593, 1.00000000, 1.08905775], dtype=np.float64)
    xyz_clear = view_mat @ np.power(10.0, -mat.d_min)
    white_adapt = d65_xyz / np.maximum(xyz_clear, 1e-6)

    # Solve dye amounts producing true D65-neutral 18% gray under D50 lightbox viewing.
    a_mid = np.array([0.75, 0.75, 0.75], dtype=np.float64)
    target_gray_xyz = cfg.target_gray_y * d65_xyz
    for _ in range(16):
        spec_d = mat.d_min + a_mid @ mat.dyes.T
        trans = np.power(10.0, -spec_d)
        xyz_cur = (view_mat @ trans) * white_adapt
        res_xyz = xyz_cur - target_gray_xyz
        # J_xyz[k, j] = -ln(10) * white_adapt[k] * sum_w view_mat[k, w] * trans[w] * dyes[w, j]
        jac = -np.log(10.0) * white_adapt[:, None] * ((view_mat * trans[None, :]) @ mat.dyes)
        step = np.linalg.lstsq(jac, res_xyz, rcond=None)[0]
        a_mid = np.clip(a_mid - 0.7 * step, 0.05, 4.0)

    mid_spec_d = mat.d_min + a_mid @ mat.dyes.T
    target_mid_d = -np.log10(np.maximum(np.power(10.0, -mid_spec_d) @ tables.status_a[:, [2, 1, 0]], 1e-12))
    mid_log_h = np.empty(3, dtype=np.float64)
    for ch in range(3):
        # char_y is decreasing with char_x
        y_desc = mat.char_y[:, ch]
        mid_log_h[ch] = float(np.interp(target_mid_d[ch], y_desc[::-1], mat.char_x[::-1]))
    mid_log_h += cfg.exposure_offset_ev * np.log10(2.0)

    sens_eff = mat.sens
    if cfg.exposure_matrix is not None:
        m_exp = np.asarray(cfg.exposure_matrix, dtype=np.float64)
        m_exp = m_exp / np.maximum(np.sum(m_exp, axis=1, keepdims=True), 1e-9)
        sens_eff = mat.sens @ m_exp.T

    q_gray = (0.18 * illum) @ sens_eff
    layer_gain = np.power(10.0, mid_log_h) / np.maximum(q_gray, 1e-12)

    if use_external_uv_exposure:
        h_raw = np.maximum(rgb2020[:, [2, 1, 0]], 0.0)
        h_max = np.max(h_raw, axis=1, keepdims=True)
        h_bgr = np.maximum(h_raw, np.maximum(1.0e-4, 0.0015 * h_max))
        q_raw = h_bgr * (np.power(10.0, mid_log_h) / 0.18)[None, :]
    else:
        refl = prior.reconstruct_rec2020(rgb2020)
        q_raw = np.maximum((refl * illum[None, :]) @ sens_eff, 1e-12) * layer_gain[None, :]
    log_h_raw = np.log10(q_raw)
    if abs(cfg.gamma_scale - 1.0) > 1e-4 or any(abs(g - 1.0) > 1e-4 for g in cfg.channel_gamma):
        cg = np.asarray(cfg.channel_gamma, dtype=np.float64)[None, :]
        log_h_raw = mid_log_h[None, :] + (log_h_raw - mid_log_h[None, :]) * (cfg.gamma_scale * cg)
    if cfg.log_h_matrix is not None:
        m_lh = np.asarray(cfg.log_h_matrix, dtype=np.float64)
        log_h_raw = mid_log_h[None, :] + ((log_h_raw - mid_log_h[None, :]) @ m_lh.T)
    if any(abs(o) > 1e-5 for o in cfg.channel_offset):
        log_h_raw = log_h_raw + np.asarray(cfg.channel_offset, dtype=np.float64)[None, :]
    log_h_raw = _apply_tone_and_chroma_shaping(log_h_raw, mid_log_h, cfg)
    if cfg.stock_id == "Velvia 100" and cfg.log_h_matrix is None:
        # Temper Velvia 100's steeper blue-layer slope (-2.32 vs -2.05 R) and nudge green-channel density balance
        # to eliminate the olive-yellow skin cast while preserving jewel-like Velvia landscape saturation.
        log_h_raw[:, 0] = mid_log_h[0] + (log_h_raw[:, 0] - mid_log_h[0]) * 0.88
        log_h_raw[:, 1] = log_h_raw[:, 1] + 0.018

    s = cfg.dir_strength
    dir_mat = np.array(
        [
            [0.0, -0.4 * s, -0.2 * s],
            [-0.4 * s, 0.0, -0.4 * s],
            [-0.2 * s, -0.4 * s, 0.0],
        ],
        dtype=np.float64,
    )
    log_h = _apply_point_inhibition(log_h_raw, mat, mid_log_h, dir_mat, steps=8)

    target_d = eval_characteristic(mat, log_h)  # (N, 3) [B, G, R] Status A density
    dye_amounts = solve_dye_amounts_vectorized(target_d, mat.d_min, mat.dyes, tables.status_a)

    # Encode dye amounts normalized to [0, 1] (0 = D_min bright white, 1 = D_max deep black)
    max_dyes = np.maximum(
        solve_dye_amounts_vectorized(np.max(mat.char_y, axis=0)[None, :], mat.d_min, mat.dyes, tables.status_a)[0],
        1.5,
    )
    # Invert so c=1 is bright highlight (minimum dye) and c=0 is deep shadow (maximum dye)
    # making print_profile="none" directly viewable and monotonic with exposure!
    norm_trans_rgb = np.clip(1.0 - dye_amounts[:, [2, 1, 0]] / max_dyes[[2, 1, 0]][None, :], 0.0, 1.0)
    lut = norm_trans_rgb.reshape(lut_size, lut_size, lut_size, 3)
    meta = {
        "stock": cfg.stock_id,
        "display_name": cfg.display_name,
        "source_material": cfg.material_id,
        "max_dyes_rgb": [float(x) for x in max_dyes[[2, 1, 0]]],
        "scan_gray_dyes_rgb": [float(x) for x in a_mid[[2, 1, 0]]],
        "inferred_rules": list(mat.inferred_rules) + list(cfg.extra_rules),
    }
    return lut, meta


def bake_bw_stock_lut(
    cfg: StockBakeConfig,
    mat: FilmMaterialData,
    tables: StandardTables,
    prior: ReflectancePriorTable,
    lut_size: int = 33,
    use_external_uv_exposure: bool = False,
) -> tuple[np.ndarray, dict]:
    """Bake strictly achromatic 33^3 ACEScct(Rec.2020 or layer H) -> normalized silver density [0, 1]^3."""
    grid_1d = np.linspace(0.0, 1.0, lut_size, dtype=np.float64)
    bb, gg, rr = np.meshgrid(grid_1d, grid_1d, grid_1d, indexing="ij")
    cct = np.stack([rr.ravel(), gg.ravel(), bb.ravel()], axis=-1)
    rgb2020 = acescct_to_linear(cct)

    illum = daylight_illuminant(tables, cfg.illuminant_cct)
    sp = float(speed_point_log_h(mat, above_dmin=0.20)[0])
    target_mid_log_h = sp + cfg.midgray_above_speed + cfg.exposure_offset_ev * np.log10(2.0)

    q_gray = float((0.18 * illum) @ mat.sens[:, 0])
    gain = (10.0**target_mid_log_h) / max(q_gray, 1e-12)

    if use_external_uv_exposure:
        h_bw = np.maximum(np.mean(rgb2020, axis=-1, keepdims=True), 1e-12)
        q_raw = h_bw * ((10.0**target_mid_log_h) / 0.18)
    else:
        refl = prior.reconstruct_rec2020(rgb2020)
        q_raw = np.maximum((refl * illum[None, :]) @ mat.sens, 1e-12) * gain  # (N, 1)
        if cfg.bw_rgb_mix is not None:
            alpha, wrgb = cfg.bw_rgb_mix
            w_arr = np.asarray(wrgb, dtype=np.float64)
            w_arr = w_arr / max(float(np.sum(w_arr)), 1e-9)
            gray_scale = (10.0**target_mid_log_h) / 0.18
            q_panchrom = np.maximum(rgb2020 @ w_arr[:, None], 1e-12) * gray_scale
            q_raw = (1.0 - float(alpha)) * q_raw + float(alpha) * q_panchrom
    log_h = np.log10(q_raw)
    if cfg.tone_knots_lh is not None:
        pchip = PchipInterpolator(TONE_LOG_H_KNOTS, np.asarray(cfg.tone_knots_lh, dtype=np.float64), extrapolate=True)
        m_lum = np.clip(log_h - target_mid_log_h, -2.2, 2.2)
        log_h = log_h + pchip(m_lum)
    d_silver = eval_characteristic(mat, log_h)[:, 0]  # (N,)

    # Evaluate relative to mid-gray log exposure preserving authentic film gamma & latitude
    d_gray = float(eval_characteristic(mat, np.array([[target_mid_log_h]]))[0, 0])
    d_min_s = float(np.min(mat.char_y))
    d_span = max(float(np.max(mat.char_y)) - d_min_s, 1.0)
    # Scale around mid-gray with cfg.gamma_scale and optional open-shadow toe lift (e.g. HP5 400)
    rel = (d_silver - d_gray) / d_span * (1.10 * cfg.gamma_scale)
    if cfg.toe_lift > 0.0:
        toe_w = np.exp(-np.maximum(d_silver - d_min_s, 0.0) / 0.35)
        rel = rel + cfg.toe_lift * toe_w * 0.55
    # Soften extreme highlight slope above shoulder knee so high-output stocks like Acros 100 II
    # retain smooth highlight graduation while preserving authentic density rise.
    if cfg.gamma_scale <= 1.25:
        rel = np.where(rel > 0.36, 0.36 + 0.24 * np.tanh((rel - 0.36) / 0.28), rel)
    else:
        rel = np.where(rel > 0.50, 0.50 + 0.28 * np.tanh((rel - 0.50) / 0.28), rel)
    norm_d = np.clip(rel + (D_PRINT_MID / D_PRINT_SPAN), 0.0, 1.0)
    rgb_achrom = np.repeat(norm_d[:, None], 3, axis=1)
    lut = rgb_achrom.reshape(lut_size, lut_size, lut_size, 3)
    meta = {
        "stock": cfg.stock_id,
        "display_name": cfg.display_name,
        "source_material": cfg.material_id,
        "inferred_rules": list(mat.inferred_rules) + list(cfg.extra_rules),
    }
    return lut, meta


def bake_color_print_lut(
    print_id: str,
    paper: FilmMaterialData,
    tables: StandardTables,
    canon_neg: FilmMaterialData,
    view_cct: float = 5000.0,
    neutral_balance: bool = False,
    contrast_scale: float = 1.0,
    flare: float = 0.006,
    target_gray_status_a: float = 0.80,
    crosstalk_blend: float = 0.0,
    highlight_shoulder: float = 0.0,
    gray_balance_log_h: tuple[float, float, float] = (0.0, 0.0, 0.0),
    shadow_knee: float = 0.0,
    shadow_span: float = 0.0,
    lut_size: int = 33,
) -> tuple[np.ndarray, dict]:
    """Bake 33^3 normalized negative printing density -> linear Rec.709/sRGB [0, 1]^3."""
    grid_1d = np.linspace(0.0, 1.0, lut_size, dtype=np.float64)
    bb, gg, rr = np.meshgrid(grid_1d, grid_1d, grid_1d, indexing="ij")
    c_rgb = np.stack([rr.ravel(), gg.ravel(), bb.ravel()], axis=-1)  # (N, 3) [R, G, B]

    # Map normalized c_rgb -> net density [B, G, R] relative to D_PRINT_MID
    net_bgr = (c_rgb[:, [2, 1, 0]] - (D_PRINT_MID / D_PRINT_SPAN)) * D_PRINT_SPAN * contrast_scale
    if shadow_span > 1e-4:
        lo = net_bgr < -shadow_knee
        if np.any(lo):
            net_bgr = np.where(
                lo,
                -shadow_knee - shadow_span * np.tanh((-net_bgr - shadow_knee) / shadow_span),
                net_bgr,
            )
    if highlight_shoulder > 1e-4:
        # Smoothly compress upper negative density above +0.20 so +2..+6 EV retains continuous headroom
        # instead of slamming into paper D_min plateau at c=0.70.
        hi_knee = 0.16
        hi = net_bgr > hi_knee
        if np.any(hi):
            span = max(0.35 / max(highlight_shoulder, 0.05), 0.35)
            net_bgr = np.where(hi, hi_knee + span * np.tanh((net_bgr - hi_knee) / span), net_bgr)
    # Transmittance modulation through canonical negative dyes around mid-gray
    lamp = planckian_illuminant(tables, 3200.0)
    trans_eff = np.power(10.0, -np.clip(net_bgr, -1.6, 1.8))
    # Gentle physical enlarger flare preventing crushed digital shadow blacks
    trans_eff = (1.0 - flare) * trans_eff + flare * 1.0

    # Anchor neutral c = D_PRINT_MID / D_PRINT_SPAN to target_gray_status_a on paper
    # Note: paper characteristic curves are [B, G, R]
    mid_log_h = np.empty(3, dtype=np.float64)
    for ch in range(3):
        mid_log_h[ch] = float(np.interp(target_gray_status_a, paper.char_y[:, ch], paper.char_x))

    if crosstalk_blend > 1e-5:
        canon_w = lamp[:, None] * paper.sens
        canon_w /= np.sum(canon_w, axis=0, keepdims=True)
        dye_bgr = canon_neg.dyes
        m_cross = np.zeros((3, 3), dtype=np.float64)
        for j in range(3):
            t_j = np.power(10.0, -dye_bgr[:, j])
            m_cross[:, j] = -np.log10(np.maximum(t_j @ canon_w, 1e-12))
        for j in range(3):
            if m_cross[j, j] > 1e-6:
                m_cross[:, j] /= m_cross[j, j]
        m_blend = (1.0 - crosstalk_blend) * np.eye(3) + crosstalk_blend * m_cross
        m_blend /= np.maximum(np.sum(m_blend, axis=1, keepdims=True), 1e-6)
    else:
        # Negative stock bake already integrated film transmittance against paper spectral sensitivities;
        # avoid double-applying film-to-paper crosstalk here.
        m_blend = np.eye(3, dtype=np.float64)

    # Effective log exposure on paper layers [B, G, R] (including optional printer filter pack trim)
    log_trans = np.log10(np.maximum(trans_eff, 1e-6))
    log_h_paper = mid_log_h[None, :] + np.asarray(gray_balance_log_h, dtype=np.float64)[None, :] + (log_trans @ m_blend.T)

    target_status_a = eval_characteristic(paper, log_h_paper)
    paper_dyes = solve_dye_amounts_vectorized(target_status_a, paper.d_min, paper.dyes, tables.status_a)
    d_print = paper.d_min[None, :] + paper_dyes @ paper.dyes.T  # (N, 81)

    refl_print = np.power(10.0, -np.clip(d_print, 0.0, 10.0))
    view_illum = daylight_illuminant(tables, view_cct)
    view_mat = (tables.cmf_xyz * view_illum[:, None]).T / 100.0  # (3, 81)
    xyz = refl_print @ view_mat.T

    # Paper / projection white point calibration:
    refl_white = np.power(10.0, -paper.d_min)
    xyz_white = view_mat @ refl_white
    d65_xyz = np.array([0.95045593, 1.00000000, 1.08905775], dtype=np.float64)
    adapt = d65_xyz / np.maximum(xyz_white, 1e-6)
    mid_idx = (lut_size // 2) * lut_size * lut_size + (lut_size // 2) * lut_size + (lut_size // 2)
    if neutral_balance:
        xyz = xyz * adapt[None, :]
        xyz_mid_adapted = xyz[mid_idx]
        mid_fix = (xyz_mid_adapted[1] * d65_xyz) / np.maximum(xyz_mid_adapted, 1e-6)
        xyz = xyz * mid_fix[None, :]
    else:
        adapt_blended = 0.90 * adapt + 0.10 * (d65_xyz / np.maximum(np.mean(xyz_white), 1e-6))
        xyz = xyz * adapt_blended[None, :]

    lin_srgb = soft_gamut_compress_srgb(xyz_to_linear_srgb(xyz))
    return lin_srgb.reshape(lut_size, lut_size, lut_size, 3), {
        "print_id": print_id,
        "source_material": paper.material_id,
        "inferred_rules": list(paper.inferred_rules),
    }


def bake_reversal_lightbox_lut(
    print_id: str,
    mat: FilmMaterialData,
    max_dyes_rgb: Sequence[float],
    tables: StandardTables,
    black_floor_flare: float = 0.0005,
    surround_power: float = (0.525 / 0.59) - 1.0,
    lut_size: int = 33,
) -> tuple[np.ndarray, dict]:
    """Bake 33^3 reversal film dye record -> linear Rec.709/sRGB lightbox view."""
    grid_1d = np.linspace(0.0, 1.0, lut_size, dtype=np.float64)
    bb, gg, rr = np.meshgrid(grid_1d, grid_1d, grid_1d, indexing="ij")
    c_rgb = np.stack([rr.ravel(), gg.ravel(), bb.ravel()], axis=-1)

    max_dyes_ymc = np.asarray([max_dyes_rgb[2], max_dyes_rgb[1], max_dyes_rgb[0]], dtype=np.float64)
    dye_amounts = (1.0 - c_rgb[:, [2, 1, 0]]) * max_dyes_ymc[None, :]
    d_slide = mat.d_min[None, :] + dye_amounts @ mat.dyes.T
    trans_slide = np.power(10.0, -np.clip(d_slide, 0.0, 10.0))

    view_illum = daylight_illuminant(tables, 5000.0)
    view_mat = (tables.cmf_xyz * view_illum[:, None]).T / 100.0
    xyz = trans_slide @ view_mat.T

    # Clear-film white normalization (D_min transparency -> D65 display white)
    trans_clear = np.power(10.0, -mat.d_min)
    xyz_clear = view_mat @ trans_clear
    d65_xyz = np.array([0.95045593, 1.00000000, 1.08905775], dtype=np.float64)
    xyz = xyz * (d65_xyz / np.maximum(xyz_clear, 1e-6))[None, :]

    # Dark-surround lightbox viewing adaptation with low optical flare (~0.05% linear)
    # keeping slide blacks crisp (~0.015 sRGB) without crushing dark reds.
    y_lum = np.maximum(xyz[:, 1], 1e-7)
    surround_gain = np.power(y_lum, surround_power)
    xyz = xyz * np.clip(surround_gain, 0.45, 1.55)[:, None]
    xyz = (1.0 - black_floor_flare) * xyz + black_floor_flare * d65_xyz[None, :]

    lin_srgb = soft_gamut_compress_srgb(xyz_to_linear_srgb(xyz))
    return lin_srgb.reshape(lut_size, lut_size, lut_size, 3), {
        "print_id": print_id,
        "source_material": mat.material_id,
        "inferred_rules": ["reversal_d50_lightbox_view", "clear_film_white_adaptation"],
    }


def bake_bw_print_lut(
    print_id: str,
    paper: FilmMaterialData,
    lut_size: int = 33,
) -> tuple[np.ndarray, dict]:
    """Bake strictly achromatic 33^3 silver negative density -> Ilford Multigrade FB Classic paper linear sRGB."""
    grid_1d = np.linspace(0.0, 1.0, lut_size, dtype=np.float64)
    bb, gg, rr = np.meshgrid(grid_1d, grid_1d, grid_1d, indexing="ij")
    c_rgb = np.stack([rr.ravel(), gg.ravel(), bb.ravel()], axis=-1)
    # Use neutral luminance of density (already achromatic for B&W stocks, and converts color negs cleanly to B&W print!)
    c_gray = 0.2126 * c_rgb[:, 0] + 0.7152 * c_rgb[:, 1] + 0.0722 * c_rgb[:, 2]

    d_paper_min = float(np.min(paper.char_y))
    d_paper_max = float(np.max(paper.char_y))
    # Anchor c_gray = D_PRINT_MID / D_PRINT_SPAN (~0.479) to reflected mid-gray D ~ 0.68 with
    # Grade 2.2 enlarger contrast span (~2.15 logH) balancing shadow, midtone, and highlight grain response.
    mid_d_paper = min(0.68, 0.5 * (d_paper_min + d_paper_max))
    mid_log_h = float(np.interp(mid_d_paper, paper.char_y[:, 0], paper.char_x))

    log_h_paper = mid_log_h - (c_gray - (D_PRINT_MID / D_PRINT_SPAN)) * 2.15
    d_out = eval_characteristic(paper, log_h_paper[:, None])[:, 0]

    r_raw = np.power(10.0, -d_out)
    r_white = 10.0 ** (-d_paper_min)
    r_black = 10.0 ** (-d_paper_max)
    r_norm = np.clip((r_raw - r_black) / max(r_white - r_black, 1e-6), 0.0, 1.0)
    r_norm = np.power(np.maximum(r_norm, 1e-6), 0.86)
    # Optical enlarger black-floor flare (~0.45% linear) + smooth highlight shoulder
    r_norm = 0.994 * r_norm + 0.0045
    hi = r_norm > 0.82
    if np.any(hi):
        r_norm = np.where(hi, 0.82 + 0.18 * np.tanh((r_norm - 0.82) / 0.20), r_norm)
    lin_achrom = np.repeat(r_norm[:, None], 3, axis=1)
    return lin_achrom.reshape(lut_size, lut_size, lut_size, 3), {
        "print_id": print_id,
        "source_material": paper.material_id,
        "inferred_rules": list(paper.inferred_rules) + ["bw_grade2_achromatic_print"],
    }


GRAIN_PHYSICAL_ANCHOR_48UM = 0.00705
UV_TABLE_SCALE_MAX = 32.0

DATASHEET_SCALAR_RMS_48UM: dict[str, float] = {
    "Portra 160": 7.2,
    "Portra 400": 9.6,
    "Portra 800": 13.5,
    "Gold 200": 11.0,
    "Ektar 100": 5.2,
    "ColorPlus 200": 11.6,
    "CineStill 800T": 11.5,
    "CineStill 400D": 8.8,
    "50D": 4.9,
    "200T": 7.0,
    "250D": 6.8,
    "500T": 9.2,
    "Velvia 50": 9.0,
    "Velvia 100": 8.0,
    "Provia 100F": 8.0,
    "Ektachrome 100": 8.0,
    "Delta 400": 10.8,
    "Tri-X 400": 17.0,
    "HP5 400": 15.5,
    "Acros 100II": 7.0,
}


def bake_uv_exposure_table(
    cfg: StockBakeConfig,
    mat: FilmMaterialData,
    tables: StandardTables,
    prior: ReflectancePriorTable,
) -> tuple[np.ndarray, np.ndarray]:
    """Bake (grid_n, grid_n, 3) CIE (u', v') -> per-unit-Y layer exposure [H_R, H_G, H_B] + CCT mired slope."""
    # Start from smooth unblended FISTA prior (Y_D65 = 1) and apply smooth multiplicative local D65
    # white-point calibration (sigma = 0.025, matching the 33^3 neutral tetrahedral lattice neighborhood)
    # so neutral grays map to exact [1, 1, 1] with zero sub-Nyquist cliff while preserving 100% of
    # near-neutral chromatic slope and saturated gamut spectra.
    s_raw = prior.table  # (n, n, 81)
    n = s_raw.shape[0]
    flat_s = s_raw.reshape(-1, len(tables.wl))

    illum = (
        planckian_illuminant(tables, cfg.illuminant_cct)
        if cfg.illuminant_cct < 4200.0
        else daylight_illuminant(tables, cfg.illuminant_cct)
    )
    illum_cool = daylight_illuminant(tables, 6500.0)
    illum_warm = planckian_illuminant(tables, 3200.0)

    if mat.is_bw:
        q_raw = np.maximum((flat_s * illum[None, :]) @ mat.sens[:, 0], 1e-12)
        q_white = max(float(illum @ mat.sens[:, 0]), 1e-12)
        q_rel = q_raw / q_white
        if cfg.bw_rgb_mix is not None:
            alpha, wrgb = cfg.bw_rgb_mix
            w_arr = np.asarray(wrgb, dtype=np.float64)
            w_arr = w_arr / max(float(np.sum(w_arr)), 1e-9)
            a_d65 = (tables.cmf_xyz * tables.illum_d65[:, None]).T / 100.0
            xyz_s = flat_s @ a_d65.T
            m_xyz_to_2020 = np.linalg.inv(M_REC2020_TO_XYZ)
            rgb2020 = np.maximum(xyz_s @ m_xyz_to_2020.T, 0.0)
            q_pan = np.maximum(rgb2020 @ w_arr, 1e-12)
            q_rel = (1.0 - float(alpha)) * q_rel + float(alpha) * q_pan
        out = np.repeat(q_rel[:, None], 3, axis=1)
        mired_slope = np.zeros(3, dtype=np.float32)
    else:
        sens_eff = mat.sens
        if cfg.exposure_matrix is not None:
            m_exp = np.asarray(cfg.exposure_matrix, dtype=np.float64)
            m_exp = m_exp / np.maximum(np.sum(m_exp, axis=1, keepdims=True), 1e-9)
            sens_eff = mat.sens @ m_exp.T
        q_raw = np.maximum((flat_s * illum[None, :]) @ sens_eff, 1e-12)  # [B, G, R]
        q_white = np.maximum(illum @ sens_eff, 1e-12)
        q_rel = q_raw / q_white[None, :]
        out = q_rel[:, [2, 1, 0]]  # [R, G, B]

        # Physical emulsion-vs-Rec.2020-camera illuminant metamerism slope (EV per 100 mired, anchored at G=0).
        # Uses unmixed physical emulsion spectral sensitivity mat.sens so D65 hue-calibration exposure_matrix
        # does not distort tungsten/daylight illuminant response.
        f_w = np.maximum((illum_warm @ mat.sens)[[2, 1, 0]], 1e-12)
        f_c = np.maximum((illum_cool @ mat.sens)[[2, 1, 0]], 1e-12)
        m_xyz_to_2020 = np.linalg.inv(M_REC2020_TO_XYZ)
        xyz_w = np.sum(tables.cmf_xyz * illum_warm[:, None], axis=0) / 100.0
        xyz_c = np.sum(tables.cmf_xyz * illum_cool[:, None], axis=0) / 100.0
        c_w = np.maximum(xyz_w @ m_xyz_to_2020.T, 1e-12)
        c_c = np.maximum(xyz_c @ m_xyz_to_2020.T, 1e-12)
        diff_ev = np.log2((f_w / f_c) / (c_w / c_c))
        diff_ev = diff_ev - diff_ev[1]
        dmired_100 = (1.0e6 / 3200.0 - 1.0e6 / 6500.0) / 100.0
        mired_slope = np.clip(diff_ev / dmired_100, -0.5, 0.5).astype(np.float32)

    grid_rgb = out.reshape(n, n, 3)
    scale_uv = (n - 1) / (UV_MAX - UV_MIN)
    fx_d = float(np.clip((prior.d65_u - UV_MIN) * scale_uv, 0.0, n - 1.000001))
    fy_d = float(np.clip((prior.d65_v - UV_MIN) * scale_uv, 0.0, n - 1.000001))
    x0_d, y0_d = int(fx_d), int(fy_d)
    x1_d, y1_d = min(x0_d + 1, n - 1), min(y0_d + 1, n - 1)
    tx_d, ty_d = fx_d - x0_d, fy_d - y0_d
    q_d65 = (
        (1.0 - tx_d) * (1.0 - ty_d) * grid_rgb[y0_d, x0_d]
        + tx_d * (1.0 - ty_d) * grid_rgb[y0_d, x1_d]
        + (1.0 - tx_d) * ty_d * grid_rgb[y1_d, x0_d]
        + tx_d * ty_d * grid_rgb[y1_d, x1_d]
    )
    coords = np.linspace(UV_MIN, UV_MAX, n, dtype=np.float64)
    uu, vv = np.meshgrid(coords, coords, indexing="xy")
    dist2 = (uu - prior.d65_u) ** 2 + (vv - prior.d65_v) ** 2
    w_cal = np.exp(-dist2 / (0.025**2))[..., None]
    cal_rgb = grid_rgb * np.power(np.maximum(q_d65, 1e-4)[None, None, :], -w_cal)

    out_f16 = np.clip(cal_rgb, 0.0, UV_TABLE_SCALE_MAX).astype(np.float16)
    return out_f16, mired_slope


def compute_mtf_and_dir_from_material(cfg: StockBakeConfig, mat: FilmMaterialData) -> dict[str, Any]:
    """Derive per-layer exponential PSF sigma_mm (1 / (2*pi*f50)) and spatial DIR inhibition from digitized MTF."""
    def _f50_and_peak(x: np.ndarray, y: np.ndarray) -> tuple[float, float]:
        pk = float(np.max(y))
        scale = 100.0 if pk > 2.0 else 1.0
        yn = y / scale
        idx = np.where(yn <= 0.50)[0]
        f50 = float(x[idx[0]]) if len(idx) else float(x[-1])
        return max(f50, 18.0), float(np.clip(pk / scale, 0.95, 1.35))

    if mat.mtf_curves:
        if "red" in mat.mtf_curves and "green" in mat.mtf_curves and "blue" in mat.mtf_curves:
            f_r, p_r = _f50_and_peak(*mat.mtf_curves["red"])
            f_g, p_g = _f50_and_peak(*mat.mtf_curves["green"])
            f_b, p_b = _f50_and_peak(*mat.mtf_curves["blue"])
            # Enforce physical multi-layer optical ordering (top blue <= green <= bottom red scatter)
            f_sorted = sorted([f_r, f_g, f_b])
            f50_rgb = (f_sorted[0], f_sorted[1], f_sorted[2])
            peak_adj = max(p_r, p_g, p_b)
        else:
            cv0 = next(iter(mat.mtf_curves.values()))
            f_v, peak_adj = _f50_and_peak(*cv0)
            f50_rgb = (f_v * 0.85, f_v, f_v * 1.15) if not mat.is_bw else (f_v, f_v, f_v)
    else:
        base_f = 42.0 if cfg.native_iso >= 400.0 else 50.0
        f50_rgb = (base_f * 0.82, base_f, base_f * 1.15) if not mat.is_bw else (base_f, base_f, base_f)
        peak_adj = 1.10 if not (mat.is_reversal or mat.is_bw) else 1.05

    if mat.is_bw:
        s_bw = float(np.clip(1.0 / (2.0 * np.pi * f50_rgb[1]), 0.0018, 0.0065))
        sigma_mm = [s_bw, s_bw, s_bw]
    else:
        sigma_mm = [
            float(np.clip(1.0 / (2.0 * np.pi * f50_rgb[0]), 0.0020, 0.0065)),
            float(np.clip(1.0 / (2.0 * np.pi * f50_rgb[1]), 0.0018, 0.0052)),
            float(np.clip(1.0 / (2.0 * np.pi * f50_rgb[2]), 0.0016, 0.0045)),
        ]

    # Spatial DIR adjacency inhibition strength from MTF low-freq overshoot + stock dir_strength
    adj_boost = max(0.0, peak_adj - 1.0)
    if mat.is_bw:
        dir_str = float(np.clip(0.05 + 0.35 * adj_boost, 0.04, 0.14))
        dir_inter = [1.0, 0.0, 0.0]
    elif mat.is_reversal:
        dir_str = float(np.clip(0.04 + 0.30 * cfg.dir_strength + 0.25 * adj_boost, 0.03, 0.12))
        dir_inter = [0.80, 0.14, 0.06]
    else:
        dir_str = float(np.clip(0.07 + 0.45 * cfg.dir_strength + 0.35 * adj_boost, 0.06, 0.20))
        dir_inter = [0.76, 0.16, 0.08]

    return {
        "mtf_sigma_mm": sigma_mm,
        "mtf_strength": 0.32,
        "dir_strength": dir_str,
        "dir_radius_mm": 0.032,
        "dir_interlayer": dir_inter,
    }


def compute_grain_ext_from_material(cfg: StockBakeConfig, mat: FilmMaterialData) -> dict[str, Any]:
    """Compute digitized 16-knot RGB RMS density curves & independent 48um scale anchor."""
    knots = np.linspace(0.0, 1.0, 16, dtype=np.float64)
    rms_scalar = float(DATASHEET_SCALAR_RMS_48UM.get(cfg.stock_id, 9.0))

    if mat.granularity_curves:
        sp = float(np.mean(speed_point_log_h(mat, above_dmin=0.20)))
        curve_mat = np.empty((3, 16), dtype=np.float64)
        ch_names = ("red", "green", "blue")
        # Map normalized density d in [0, 1] -> logH via char_y -> Im0 log relative exposure
        for ci, cname in enumerate(ch_names):
            cy_col = mat.char_y[:, 2 - ci]  # mat.char_y is [B, G, R]
            d_lo, d_hi = float(cy_col[0]), float(cy_col[-1])
            d_targets = d_lo + knots * max(d_hi - d_lo, 0.5)
            lh_targets = np.interp(d_targets, cy_col, mat.char_x)
            # Align Im1 speed_point to Im0 log_rel_H ~ 1.15
            log_rel = (lh_targets - sp) + 1.15
            if cname in mat.granularity_curves:
                gx, gy = mat.granularity_curves[cname]
            elif "green" in mat.granularity_curves:
                gx, gy = mat.granularity_curves["green"]
                if cname == "blue":
                    gy = gy * 1.38  # Vision3 blue layer factor when blue omitted from 2026 plot
            else:
                gx = np.array([0.0, 5.0])
                gy = np.array([rms_scalar * 0.001, rms_scalar * 0.001])
            vals = np.interp(log_rel, gx, gy, left=gy[0], right=gy[-1]) * 1000.0
            curve_mat[ci] = vals

        # Mid-density green/luma RMS sets the overall stock RMS if not overridden (e.g. CineStill push)
        mid_g = float(np.mean(curve_mat[1, 4:10]))
        if cfg.stock_id in ("50D", "200T", "250D", "500T"):
            rms_scalar = mid_g
        mean_r = float(np.mean(curve_mat[0, 4:10]))
        mean_g = float(np.mean(curve_mat[1, 4:10]))
        mean_b = float(np.mean(curve_mat[2, 4:10]))
        ref_mid = max(0.299 * mean_r + 0.587 * mean_g + 0.114 * mean_b, 1e-4)
        ch_mul = [
            float(np.clip(mean_r / ref_mid, 0.65, 1.55)),
            float(np.clip(mean_g / ref_mid, 0.65, 1.55)),
            float(np.clip(mean_b / ref_mid, 0.65, 1.85)),
        ]
        curves_norm = [
            np.clip(curve_mat[0] / max(mean_r, 1e-4), 0.35, 1.85).astype(np.float32).tolist(),
            np.clip(curve_mat[1] / max(mean_g, 1e-4), 0.35, 1.85).astype(np.float32).tolist(),
            np.clip(curve_mat[2] / max(mean_b, 1e-4), 0.35, 1.85).astype(np.float32).tolist(),
        ]
    elif mat.is_reversal:
        # E-6 reversal: grain peaks at mid-dark silver/dye density (d ~ 0.30..0.55) and drops sharply in clear highlights (d -> 1.0)
        env = 0.75 + 0.45 * np.exp(-((knots - 0.38) / 0.28) ** 2) - 0.62 * np.clip((knots - 0.58) / 0.42, 0.0, 1.0) ** 1.3
        env = np.clip(env, 0.08, 1.45)
        env /= max(float(np.mean(env[4:10])), 1e-4)
        ch_mul = [0.95, 0.90, 1.25]
        curves_norm = [env.astype(np.float32).tolist()] * 3
    elif mat.is_bw:
        # B&W silver negative: finer in shadows below fog, peaking around Zone III..VI (d ~ 0.30..0.60), gentle shoulder roll-off
        env = 0.78 + 0.38 * np.exp(-((knots - 0.42) / 0.32) ** 2) - 0.24 * np.clip((knots - 0.65) / 0.35, 0.0, 1.0)
        env = np.clip(env, 0.50, 1.35)
        env /= max(float(np.mean(env[4:10])), 1e-4)
        ch_mul = [1.0, 1.0, 1.0]
        curves_norm = [env.astype(np.float32).tolist()] * 3
    else:
        # Color negative (Portra / Ektar / Gold / ColorPlus): shadow/toe peak -> midtone plateau -> dense highlight decay
        env = 0.92 + 0.36 * np.exp(-((knots - 0.28) / 0.24) ** 2) - 0.34 * np.clip((knots - 0.52) / 0.48, 0.0, 1.0) ** 1.15
        env = np.clip(env, 0.45, 1.50)
        env /= max(float(np.mean(env[4:10])), 1e-4)
        ch_mul = [0.92, 0.94, 1.28]
        curves_norm = [env.astype(np.float32).tolist()] * 3

    return {
        "grain_rms_48um": float(rms_scalar),
        "grain_ch_mul": ch_mul,
        "grain_clump": 0.24 if not mat.is_bw else 0.28,
        "grain_chroma": 0.0 if mat.is_bw else (0.34 if mat.is_reversal else 0.38),
        "grain_curves_rgb": curves_norm,
    }


def _sample_lut_tetrahedral_neutral(lut: np.ndarray, linear_val: float) -> np.ndarray:
    """Evaluate a 33^3 (B, G, R, 3) ACEScct stock LUT at neutral gray linear_val via tetrahedral interpolation."""
    x = max(float(linear_val), 0.0)
    cut = 0.0078125
    if x <= cut:
        cct = 10.5402377416545 * x + 0.0729055341958355
    else:
        cct = (float(np.log2(x)) + 9.72) / 17.52
    cct = float(np.clip(cct, 0.0, 1.0))
    n = lut.shape[0]
    p = cct * (n - 1)
    i0 = min(max(int(np.floor(p)), 0), n - 2)
    f = p - i0
    c000 = lut[i0, i0, i0].astype(np.float64)
    c111 = lut[i0 + 1, i0 + 1, i0 + 1].astype(np.float64)
    return c000 + f * (c111 - c000)


def compute_scan_ext_from_material(
    mat: FilmMaterialData,
    stock_meta: dict[str, Any],
    baked_lut: np.ndarray | None = None,
    base_ev: float = 0.0,
) -> dict[str, Any]:
    """Sample 41-band (380..780nm @ 10nm) dye spectra + Smooth Dual-Slope Cineon scan anchors for A3."""
    d_min_41 = mat.d_min[::2].astype(np.float32)  # (41,)
    if mat.is_bw:
        dye_y_41 = np.ones(41, dtype=np.float32)
        dye_m_41 = np.ones(41, dtype=np.float32)
        dye_c_41 = np.ones(41, dtype=np.float32)
        gray_dyes = [0.55, 0.55, 0.55]
        gamma_sh = [0.85, 0.85, 0.85]
        gamma_hi = [0.85, 0.85, 0.85]
        gray_norm_d = [0.43, 0.43, 0.43]
        black_norm_d = [0.08, 0.08, 0.08]
    else:
        dye_y_41 = mat.dyes[::2, 0].astype(np.float32)
        dye_m_41 = mat.dyes[::2, 1].astype(np.float32)
        dye_c_41 = mat.dyes[::2, 2].astype(np.float32)
        gray_dyes = list(stock_meta.get("scan_gray_dyes_rgb", [0.85, 0.85, 0.85]))
        gamma_sh = [0.65, 0.65, 0.65]
        gamma_hi = [0.65, 0.65, 0.65]
        gray_norm_d = [D_PRINT_MID / D_PRINT_SPAN] * 3
        black_norm_d = [0.18, 0.12, 0.16]

    if baked_lut is not None:
        exp_s = float(2.0 ** base_ev)

        def at_x(x: float) -> np.ndarray:
            return _sample_lut_tetrahedral_neutral(baked_lut, x * exp_s)

        c_mid = at_x(0.18)
        c_000 = at_x(0.0)
        c_raw_blk = np.max(np.stack([c_000, at_x(0.001), at_x(0.002), at_x(0.005)], axis=0), axis=0)
        if not mat.is_bw:
            c_020 = at_x(0.020)
            c_blk = np.minimum(c_raw_blk, np.maximum(c_000, c_020 - 0.025))
        else:
            c_blk = c_raw_blk

        xs_sh = np.array([0.04, 0.09], dtype=np.float64)
        w_sh = np.array([1.0, 1.4], dtype=np.float64)
        u_sh = np.log10(xs_sh / 0.18)
        dc_sh = np.stack([at_x(float(x)) for x in xs_sh], axis=0) - c_mid[None, :]
        slope_sh = np.sum((w_sh * u_sh)[:, None] * dc_sh, axis=0) / np.sum(w_sh * (u_sh ** 2))
        gamma_sh = [float(v) for v in np.clip(slope_sh * D_PRINT_SPAN, 0.25, 2.20)]

        xs_hi = np.array([0.36, 0.59, 0.90], dtype=np.float64)
        w_hi = np.array([1.2, 1.3, 1.0], dtype=np.float64)
        u_hi = np.log10(xs_hi / 0.18)
        dc_hi = np.stack([at_x(float(x)) for x in xs_hi], axis=0) - c_mid[None, :]
        slope_hi = np.sum((w_hi * u_hi)[:, None] * dc_hi, axis=0) / np.sum(w_hi * (u_hi ** 2))
        gamma_hi = [float(v) for v in np.clip(slope_hi * D_PRINT_SPAN, 0.25, 2.20)]

        gray_norm_d = [float(v) for v in c_mid]
        black_norm_d = [float(v) for v in c_blk]

    return {
        "d_min_41": d_min_41.tolist(),
        "dye_y_41": dye_y_41.tolist(),
        "dye_m_41": dye_m_41.tolist(),
        "dye_c_41": dye_c_41.tolist(),
        "scan_gray_dyes_rgb": [float(x) for x in gray_dyes],
        "scan_gamma_sh_rgb": [float(x) for x in gamma_sh],
        "scan_gamma_rgb": [float(x) for x in gamma_hi],
        "scan_gray_norm_d": [float(x) for x in gray_norm_d],
        "scan_black_norm_d": [float(x) for x in black_norm_d],
    }
