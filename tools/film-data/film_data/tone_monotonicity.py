"""Monotonic tone, log-exposure matrix, and interlayer chroma shaping for film LUT baking."""

from __future__ import annotations

from typing import Any

import numpy as np
from scipy.interpolate import CubicHermiteSpline, PchipInterpolator


def smoothstep(e0: float, e1: float, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - e0) / np.maximum(e1 - e0, 1e-9), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def soft_bound(
    x: np.ndarray,
    lo: float,
    hi: float,
    span_lo: float = 0.25,
    span_hi: float = 0.24,
) -> np.ndarray:
    """Smoothly saturate x outside [lo, hi] while keeping identity inside [lo, hi]."""
    y = np.where(x > hi, hi + span_hi * np.tanh((x - hi) / span_hi), x)
    return np.where(y < lo, lo - span_lo * np.tanh((lo - y) / span_lo), y)


def hue_preserving_box_bound(
    u: np.ndarray,
    lo: float = -2.05,
    hi: float = 0.96,
    span_lo: float = 0.25,
    span_hi: float = 0.20,
) -> np.ndarray:
    """Bound u inside [lo - span_lo, hi + span_hi]^3 while preserving exact channel-difference ratios."""
    u_min = np.min(u, axis=-1, keepdims=True)
    u_max = np.max(u, axis=-1, keepdims=True)
    u_min_hi = np.where(u_min > hi, hi + span_hi * np.tanh((u_min - hi) / span_hi), u_min)
    u_max_hi = np.where(u_max > hi, hi + span_hi * np.tanh((u_max - hi) / span_hi), u_max)
    span_in = u_max - u_min
    lam_hi = np.where(span_in > 1e-9, np.maximum(0.0, u_max_hi - u_min_hi) / np.maximum(span_in, 1e-9), 1.0)
    u1 = u_min_hi + lam_hi * (u - u_min)

    u1_min = np.min(u1, axis=-1, keepdims=True)
    u1_max = np.max(u1, axis=-1, keepdims=True)
    u1_max_lo = np.where(u1_max < lo, lo - span_lo * np.tanh((lo - u1_max) / span_lo), u1_max)
    u1_min_lo = np.where(u1_min < lo, lo - span_lo * np.tanh((lo - u1_min) / span_lo), u1_min)
    span1 = u1_max - u1_min
    lam_lo = np.where(span1 > 1e-9, np.maximum(0.0, u1_max_lo - u1_min_lo) / np.maximum(span1, 1e-9), 1.0)
    return u1_max_lo - lam_lo * (u1_max - u1)


def eval_monotonic_tone_curve(
    dx_1d: np.ndarray,
    knot_x: np.ndarray,
    knot_shift: np.ndarray,
    row_sum: float = 1.0,
    ch_offset: float = 0.0,
) -> np.ndarray:
    """Evaluate C1 1D log-H tone shaping with strictly positive derivative and matched tails."""
    y = knot_x + knot_shift
    y_reg = y.copy()
    mid_idx = int(np.argmin(np.abs(knot_x)))
    r_eff = max(float(row_sum), 0.35)
    core_max_s = max(2.85, min(3.85, 1.60 / r_eff))
    lo_tail_max_s = max(2.85, min(3.60, 1.50 / r_eff))
    hi_core_x = min(1.15, max(0.55, 1.15 * r_eff + ch_offset))
    lo_core_x = max(-1.15, min(-0.55, -1.15 * r_eff + ch_offset))

    for k in range(mid_idx + 1, len(knot_x)):
        h = float(knot_x[k] - knot_x[k - 1])
        raw_s = float(y[k] - y_reg[k - 1]) / h
        s = (
            float(np.clip(raw_s, 0.08, core_max_s))
            if knot_x[k] <= hi_core_x + 1e-6
            else float(np.clip(raw_s, 0.35, 2.45))
        )
        y_reg[k] = y_reg[k - 1] + s * h

    for k in range(mid_idx - 1, -1, -1):
        h = float(knot_x[k + 1] - knot_x[k])
        raw_s = float(y_reg[k + 1] - y[k]) / h
        s = (
            float(np.clip(raw_s, 0.05, core_max_s))
            if knot_x[k] >= lo_core_x - 1e-6
            else float(np.clip(raw_s, 0.05, lo_tail_max_s))
        )
        y_reg[k] = y_reg[k + 1] - s * h

    shift_reg = y_reg - knot_x
    pc_res = PchipInterpolator(knot_x, shift_reg, extrapolate=False)
    d = np.asarray(1.0 + pc_res.derivative()(knot_x), dtype=np.float64)
    sec = np.diff(y_reg) / np.diff(knot_x)
    d[0] = float(np.clip(d[0], 0.05, max(2.85, lo_tail_max_s)))
    d[-1] = float(np.clip(d[-1], 0.25, 2.60))
    for k in range(1, len(knot_x) - 1):
        d[k] = float(np.clip(d[k], 0.05, max(3.0, core_max_s)))
    tau_fc = 2.75
    for k in range(len(sec)):
        sk = float(sec[k])
        hypot = float(np.hypot(d[k] / sk, d[k + 1] / sk))
        if hypot > tau_fc:
            scale = tau_fc / hypot
            d[k] *= scale
            d[k + 1] *= scale

    spline = CubicHermiteSpline(knot_x, y_reg, d, extrapolate=False)
    x_clamped = np.clip(dx_1d, knot_x[0], knot_x[-1])
    out = spline(x_clamped)

    s_hi_0 = float(d[-1])
    s_lo_0 = float(d[0])
    target_hi_slope = max(0.65, min(1.35, 1.0 / r_eff))
    target_lo_slope = float(np.clip(s_lo_0, 0.08, 1.60))
    tau = 0.45

    hi_m = dx_1d > knot_x[-1]
    if np.any(hi_m):
        ex = dx_1d[hi_m] - knot_x[-1]
        out[hi_m] = y_reg[-1] + target_hi_slope * ex + (s_hi_0 - target_hi_slope) * tau * (1.0 - np.exp(-ex / tau))
    lo_m = dx_1d < knot_x[0]
    if np.any(lo_m):
        ex = knot_x[0] - dx_1d[lo_m]
        out[lo_m] = y_reg[0] - (target_lo_slope * ex + (s_lo_0 - target_lo_slope) * tau * (1.0 - np.exp(-ex / tau)))
    return out


def apply_tone_and_chroma_with_context(
    out: np.ndarray,
    mid_log_h: np.ndarray,
    cfg: Any,
    knot_x_9: np.ndarray,
    knot_x_13: np.ndarray,
    row_sums: np.ndarray,
    ch_off: np.ndarray,
) -> np.ndarray:
    """Apply C1 monotonic tone knots followed by intact interlayer chroma polynomial."""
    if cfg.tone_knots_lh is not None:
        knots = np.asarray(cfg.tone_knots_lh, dtype=np.float64)
        knot_x = knot_x_13 if knots.shape[-1] == len(knot_x_13) else knot_x_9
        dx = out - mid_log_h[None, :]
        if knots.ndim == 2 and knots.shape[0] == 3:
            shifted = np.empty_like(out)
            for ch in range(3):
                shifted[:, ch] = mid_log_h[ch] + eval_monotonic_tone_curve(
                    dx[:, ch], knot_x, knots[ch], row_sum=float(row_sums[ch]), ch_offset=float(ch_off[ch])
                )
            out = shifted
        else:
            m_lum = np.mean(dx, axis=-1)
            y_m = eval_monotonic_tone_curve(m_lum, knot_x, knots, row_sum=1.0, ch_offset=0.0)
            out = out + (y_m - m_lum)[:, None]

    if cfg.chroma_interlayer is not None:
        w = np.asarray(cfg.chroma_interlayer, dtype=np.float64)
        dx = out - mid_log_h[None, :]
        m_lum = np.clip(np.mean(dx, axis=-1, keepdims=True), -1.5, 1.5)
        c = np.clip(dx - m_lum, -2.0, 2.0)
        cols = [
            c[:, 0], c[:, 1], c[:, 2],
            m_lum[:, 0] * c[:, 0], m_lum[:, 0] * c[:, 1], m_lum[:, 0] * c[:, 2],
            c[:, 0] ** 2, c[:, 1] ** 2, c[:, 2] ** 2,
            c[:, 0] * c[:, 1], c[:, 1] * c[:, 2], c[:, 2] * c[:, 0],
        ]
        if w.shape[1] >= 25:
            cols.extend([
                c[:, 0] ** 3, c[:, 1] ** 3, c[:, 2] ** 3,
                c[:, 0] * c[:, 1] * c[:, 2],
                m_lum[:, 0] * (c[:, 0] ** 2),
                m_lum[:, 0] * (c[:, 1] ** 2),
                m_lum[:, 0] * (c[:, 2] ** 2),
                m_lum[:, 0] * c[:, 0] * c[:, 1],
                m_lum[:, 0] * c[:, 1] * c[:, 2],
                m_lum[:, 0] * c[:, 2] * c[:, 0],
                (m_lum[:, 0] ** 2) * c[:, 0],
                (m_lum[:, 0] ** 2) * c[:, 1],
                (m_lum[:, 0] ** 2) * c[:, 2],
            ])
        feats = np.column_stack(cols)
        delta = feats @ w.T
        scale = 0.95 if w.shape[1] >= 25 else 0.90
        out = out + scale * np.tanh(delta / scale)
    return out


def apply_full_log_h_shaping(
    log_h_raw: np.ndarray,
    mid_log_h: np.ndarray,
    cfg: Any,
    knot_x_9: np.ndarray,
    knot_x_13: np.ndarray,
) -> np.ndarray:
    """Evaluate coupled shaping on a smoothly bounded domain and add back monotone residual excess."""
    u_raw = log_h_raw - mid_log_h[None, :]
    cg = np.asarray(cfg.channel_gamma, dtype=np.float64)[None, :]
    u_scaled = u_raw * (cfg.gamma_scale * cg)

    u_tilde = hue_preserving_box_bound(u_scaled, lo=-2.05, hi=0.96, span_lo=0.25, span_hi=0.20)
    u_excess = u_scaled - u_tilde

    row_sums = np.ones(3, dtype=np.float64)
    u_work = u_tilde
    if cfg.log_h_matrix is not None:
        m_lh = np.asarray(cfg.log_h_matrix, dtype=np.float64)
        row_sums = np.sum(m_lh, axis=1)
        u_work = u_work @ m_lh.T

    ch_off = np.asarray(cfg.channel_offset, dtype=np.float64)
    if np.any(np.abs(ch_off) > 1e-5):
        u_work = u_work + ch_off[None, :]

    shaped_tilde = apply_tone_and_chroma_with_context(
        mid_log_h[None, :] + u_work, mid_log_h, cfg, knot_x_9, knot_x_13, row_sums, ch_off
    )
    dx_combined = (shaped_tilde - mid_log_h[None, :]) + u_excess

    k_sm = 6.0
    clipped = np.clip(dx_combined, -6.0, 8.0)
    soft_min = -np.log(np.mean(np.exp(-k_sm * clipped), axis=-1, keepdims=True)) / k_sm
    soft_max = np.log(np.mean(np.exp(k_sm * clipped), axis=-1, keepdims=True)) / k_sm
    w_sh = smoothstep(1.34, 2.36, soft_min) * 0.88
    return mid_log_h[None, :] + dx_combined + w_sh * np.maximum(0.0, soft_max - dx_combined)


def _project_monotonic_1d_axis(arr: np.ndarray, axis: int, anchor: int) -> np.ndarray:
    """Project non-decreasing monotonicity outward from the midgray anchor along one axis."""
    out = arr.copy()
    n = out.shape[axis]
    for i in range(anchor - 1, -1, -1):
        sl_cur: list[Any] = [slice(None)] * out.ndim
        sl_nxt: list[Any] = [slice(None)] * out.ndim
        sl_cur[axis] = i
        sl_nxt[axis] = i + 1
        out[tuple(sl_cur)] = np.minimum(out[tuple(sl_cur)], out[tuple(sl_nxt)])
    for i in range(anchor + 1, n):
        sl_cur = [slice(None)] * out.ndim
        sl_prv: list[Any] = [slice(None)] * out.ndim
        sl_cur[axis] = i
        sl_prv[axis] = i - 1
        out[tuple(sl_cur)] = np.maximum(out[tuple(sl_cur)], out[tuple(sl_prv)])
    return out


def enforce_monotonic_lut3d(lut: np.ndarray, achromatic: bool = False) -> np.ndarray:
    """Enforce diagonal and axial monotonicity anchored at midgray ACEScct (0.4135)."""
    n = lut.shape[0]
    anchor = int(round(0.4135 * (n - 1)))
    if achromatic:
        mono = lut[..., 0].copy()
        for axis in (0, 1, 2):
            mono = _project_monotonic_1d_axis(mono, axis, anchor)
        return np.repeat(mono[..., None], 3, axis=-1)
    out = lut.copy()
    for k in range(anchor - 1, -1, -1):
        out[k, k, k] = np.minimum(out[k, k, k], out[k + 1, k + 1, k + 1])
    for k in range(anchor + 1, n):
        out[k, k, k] = np.maximum(out[k, k, k], out[k - 1, k - 1, k - 1])
    ch0, ch1, ch2 = out[:, :, :, 0], out[:, :, :, 1], out[:, :, :, 2]
    for u in range(n):
        for v in range(n):
            a = (u + v) // 2
            r0, r1, r2 = ch0[u, v], ch1[u, :, v], ch2[:, u, v]
            for i in range(a - 1, -1, -1):
                if r0[i] > r0[i + 1]:
                    r0[i] = r0[i + 1]
                if r1[i] > r1[i + 1]:
                    r1[i] = r1[i + 1]
                if r2[i] > r2[i + 1]:
                    r2[i] = r2[i + 1]
            for i in range(a + 1, n):
                if r0[i] < r0[i - 1]:
                    r0[i] = r0[i - 1]
                if r1[i] < r1[i - 1]:
                    r1[i] = r1[i - 1]
                if r2[i] < r2[i - 1]:
                    r2[i] = r2[i - 1]
    return out
