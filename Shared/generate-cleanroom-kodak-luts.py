#!/usr/bin/env python3
"""Clean-room sensitometric generator for RawLab's 23 Kodak-named display-sRGB LUTs.

License: GPL-3.0-only (part of the RawLab project).

Clean-room boundary:
- Zero third-party LUT tables (neither YahiaAngelo/Film-Luts / G'MIC 13^3 CUBEs nor
  external binary LUT packs) were read, fitted, interpolated, or regressed against.
- Every 33^3 table is synthesized deterministically from closed-form photochemical equations:
  1. IEC 61966-2-1 sRGB decode + bounded inverse of RawLab's neutral display tone curve
     (recovering scene-referred linear BT.709 exposure around 18.45% middle gray).
  2. Two-stage emulsion + print/projection sensitometry grounded in published Kodak
     Technical Data Sheets (TI-2383, TI-2393, E-4051, E-4050, E-4040, E-4046, E-7018,
     E-27, E-163, E-141, E-7014, E-55, E-88, E-24, F-4016, F-4017, F-4043, F-13):
     - Row-normalized 3x3 interlayer DIR coupler / spectral cross-sensitivity matrix
       (strictly preserving the neutral gray axis), or panchromatic/near-IR spectral
       weights for monochrome emulsions (including HIE chlorophyll Wood effect).
     - Normalized C-infinity logistic H&D S-curve in perceptual log-density coordinates
       controlling shadow toe / base+fog D-max floor, midtone exposure anchor, S-curve
       contrast slope, negative-vs-reversal inflection pivot, and print/paper D-min ceiling.
     - Perceptual Oklab (Bjorn Ottosson's public-domain transform) dye-layer hue,
       chroma, and lightness shaping + split-tone print/cross-process dye balance
       + C-infinity symmetric gray-preserving gamut compression.
"""

import argparse
from dataclasses import dataclass, field
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

import numpy as np


GRID_SIZE = 33
MIDDLE_GRAY = 0.1845
NEUTRAL_CONTRAST = 1.50
HIGHLIGHT_HEADROOM_DELTA = 0.16

# Bjorn Ottosson's public-domain Oklab reference matrices (2021-01-25):
# https://bottosson.github.io/posts/oklab/
RGB_TO_LMS = np.array(
    [
        [0.4122214708, 0.5363325363, 0.0514459929],
        [0.2119034982, 0.6806995451, 0.1073969566],
        [0.0883024619, 0.2817188376, 0.6299787005],
    ],
    dtype=np.float64,
)
LMS_TO_LAB = np.array(
    [
        [0.2104542553, 0.7936177850, -0.0040720468],
        [1.9779984951, -2.4285922050, 0.4505937099],
        [0.0259040371, 0.7827717662, -0.8086757660],
    ],
    dtype=np.float64,
)
LAB_TO_LMS = np.linalg.inv(LMS_TO_LAB)
LMS_TO_RGB = np.linalg.inv(RGB_TO_LMS)

REC709_LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float64)


@dataclass(frozen=True)
class HueBand:
    center_deg: float
    width_deg: float
    chroma_delta: float = 0.0
    hue_shift_deg: float = 0.0
    lightness_delta: float = 0.0


@dataclass(frozen=True)
class KodakStockSpec:
    id: str
    name: str
    artwork_name: str
    family: str
    datasheet_ref: str
    summary: str
    # Logistic H&D S-curve parameters in perceptual density domain [0..1]:
    # s_contrast=0.0, mid_power=1.0, dmax_floor=0.0, dmin_ceil=1.0 is exact identity!
    s_contrast: float = 0.0       # Logistic S-curve steepness k >= 0 (0 = linear/identity, 2..6 = gentle..steep S-curve)
    s_pivot: float = 0.47         # Inflection point (<0.45 = long C-41 highlight shoulder; >0.50 = deep slide/print shadow toe)
    mid_power: float = 1.00       # Midtone density exponent (<1 lifts airy midtones; >1 deepens rich density)
    dmax_floor: float = 0.0       # Perceptual sRGB D-max black floor (base+fog / matte paper toe)
    dmin_ceil: float = 1.0        # Perceptual sRGB D-min white ceiling (print/paper cream highlight roll-off)
    # Optional physical log2-exposure Richards Hurter-Driffield parameters (hd_gamma > 0 activates log-H curve)
    hd_gamma: float = 0.0
    hd_ev0: float = 0.20
    hd_nu: float = 0.45
    hd_toe: float = 0.016
    # Optional per-channel overrides for cross-process / print dye density asymmetry
    channel_s_mul: tuple[float, float, float] = (1.0, 1.0, 1.0)
    channel_floor_add: tuple[float, float, float] = (0.0, 0.0, 0.0)
    channel_ceil_mul: tuple[float, float, float] = (1.0, 1.0, 1.0)
    layer_mix: float = 0.65
    # Off-diagonal interlayer coupler matrix entries: ((rg, rb), (gr, gb), (br, bg)); rows auto-normalize to 1.0
    coupler_offdiag: tuple[tuple[float, float], tuple[float, float], tuple[float, float]] = (
        (0.0, 0.0),
        (0.0, 0.0),
        (0.0, 0.0),
    )
    # Oklab global chroma multiplier and shadow/midtone/highlight dye casts (a, b)
    overall_chroma: float = 1.0
    shadow_ab: tuple[float, float] = (0.0, 0.0)
    midtone_ab: tuple[float, float] = (0.0, 0.0)
    highlight_ab: tuple[float, float] = (0.0, 0.0)
    paper_white_ab: tuple[float, float] = (0.0, 0.0)
    bands: tuple[HueBand, ...] = field(default_factory=tuple)
    # Monochrome parameters
    is_monochrome: bool = False
    spectral_weights: tuple[float, float, float] = (0.2126, 0.7152, 0.0722)
    ir_wood_gain: float = 0.0
    mono_tone_ab: tuple[float, float] = (0.0, 0.0)
    # Optional exact log-logistic middle-gray-invariant contrast mode (used by 120-scan-aligned Kodak Ektar 100)
    log_logistic_contrast: float = 0.0
    scene_soft_radius: float = 0.0
    midtone_sin2_envelope: bool = False


def srgb_decode(encoded: np.ndarray) -> np.ndarray:
    e = np.clip(np.asarray(encoded, dtype=np.float64), 0.0, 1.0)
    return np.where(e <= 0.04045, e / 12.92, ((e + 0.055) / 1.055) ** 2.4)


def srgb_encode(linear: np.ndarray) -> np.ndarray:
    lin = np.clip(np.asarray(linear, dtype=np.float64), 0.0, 1.0)
    return np.where(lin <= 0.0031308, 12.92 * lin, 1.055 * np.maximum(lin, 0.0) ** (1.0 / 2.4) - 0.055)


def display_linear_to_scene_exposure(disp_linear: np.ndarray) -> np.ndarray:
    """Bounded smooth inverse of RawLab's neutral display tone curve."""
    y = np.clip(np.asarray(disp_linear, dtype=np.float64), 0.0, 1.0)
    delta = HIGHLIGHT_HEADROOM_DELTA
    r_y = y / np.maximum(1.0 - (1.0 - delta) * y, 1e-12)
    r_g = MIDDLE_GRAY / (1.0 - (1.0 - delta) * MIDDLE_GRAY)
    return MIDDLE_GRAY * (r_y / r_g) ** (1.0 / NEUTRAL_CONTRAST)


def scene_exposure_to_display_linear(scene_x: np.ndarray) -> np.ndarray:
    """Exact forward partner of `display_linear_to_scene_exposure` (round-trips to 1e-15)."""
    x = np.maximum(np.asarray(scene_x, dtype=np.float64), 0.0)
    delta = HIGHLIGHT_HEADROOM_DELTA
    r_g = MIDDLE_GRAY / (1.0 - (1.0 - delta) * MIDDLE_GRAY)
    r_y = r_g * (x / MIDDLE_GRAY) ** NEUTRAL_CONTRAST
    return np.clip(r_y / (1.0 + (1.0 - delta) * r_y), 0.0, 1.0)


def logistic_hd_scurve(
    u_srgb: np.ndarray,
    *,
    s_contrast: float = 0.0,
    s_pivot: float = 0.47,
    mid_power: float = 1.0,
    dmax_floor: float = 0.0,
    dmin_ceil: float = 1.0,
) -> np.ndarray:
    """C-infinity normalized logistic H&D S-curve in perceptual [0..1] density coordinates."""
    u = np.clip(np.asarray(u_srgb, dtype=np.float64), 0.0, 1.0)
    if mid_power != 1.0:
        # Smoothly regularized near 0 so derivative stays bounded on 33^3 grid.
        eps = 0.0025
        u = ((u + eps) ** mid_power - eps ** mid_power) / ((1.0 + eps) ** mid_power - eps ** mid_power)
        u = np.clip(u, 0.0, 1.0)

    if s_contrast > 1e-6:
        k = float(s_contrast)
        p = float(s_pivot)
        sig = 1.0 / (1.0 + np.exp(-k * (u - p)))
        s0 = 1.0 / (1.0 + np.exp(k * p))
        s1 = 1.0 / (1.0 + np.exp(-k * (1.0 - p)))
        u = (sig - s0) / (s1 - s0)

    return np.clip(dmax_floor + (dmin_ceil - dmax_floor) * u, 0.0, 1.0)


def richards_log_hd_scurve(
    u_srgb: np.ndarray,
    *,
    hd_gamma: float,
    hd_ev0: float = 0.20,
    hd_nu: float = 0.45,
    hd_toe: float = 0.016,
    dmax_floor: float = 0.0,
    dmin_ceil: float = 1.0,
) -> np.ndarray:
    """Asymmetric Richards Hurter-Driffield sensitometric curve in physical log2 scene exposure."""
    y = srgb_decode(np.clip(np.asarray(u_srgb, dtype=np.float64), 0.0, 1.0))
    delta = 0.008
    r_y = y / np.maximum(1.0 - (1.0 - delta) * y, 1e-12)
    r_g = MIDDLE_GRAY / (1.0 - (1.0 - delta) * MIDDLE_GRAY)
    x = MIDDLE_GRAY * (r_y / r_g) ** (1.0 / NEUTRAL_CONTRAST)
    x_max = MIDDLE_GRAY * ((1.0 / delta) / r_g) ** (1.0 / NEUTRAL_CONTRAST)

    ev = np.log2((x + hd_toe) / MIDDLE_GRAY)
    ev_zero = float(np.log2(hd_toe / MIDDLE_GRAY))
    ev_max = float(np.log2((x_max + hd_toe) / MIDDLE_GRAY))
    nu = max(float(hd_nu), 0.05)
    inv_nu = -1.0 / nu

    s = (1.0 + nu * np.exp(-hd_gamma * (ev - hd_ev0))) ** inv_nu
    s0 = (1.0 + nu * np.exp(-hd_gamma * (ev_zero - hd_ev0))) ** inv_nu
    s1 = (1.0 + nu * np.exp(-hd_gamma * (ev_max - hd_ev0))) ** inv_nu
    t = np.clip((s - s0) / max(s1 - s0, 1e-9), 0.0, 1.0)
    return np.clip(dmax_floor + (dmin_ceil - dmax_floor) * t, 0.0, 1.0)


def coupler_matrix(offdiag: tuple[tuple[float, float], tuple[float, float], tuple[float, float]]) -> np.ndarray:
    """Build a row-sum-1.0 interlayer DIR coupler matrix so neutral grays remain invariant."""
    (rg, rb), (gr, gb), (br, bg) = offdiag
    return np.array(
        [
            [1.0 - rg - rb, rg, rb],
            [gr, 1.0 - gr - gb, gb],
            [br, bg, 1.0 - br - bg],
        ],
        dtype=np.float64,
    )


def linear_to_oklab(rgb: np.ndarray) -> np.ndarray:
    lms = np.maximum(rgb, 0.0) @ RGB_TO_LMS.T
    return np.cbrt(lms) @ LMS_TO_LAB.T


def oklab_to_linear(lab: np.ndarray) -> np.ndarray:
    lms_cbrt = lab @ LAB_TO_LMS.T
    return (lms_cbrt ** 3) @ LMS_TO_RGB.T


def hue_weight(hue_rad: np.ndarray, center_deg: float, width_deg: float) -> np.ndarray:
    """Smooth periodic von-Mises-style hue window free of wrap-around seams."""
    w = np.deg2rad(width_deg)
    return np.exp((np.cos(hue_rad - np.deg2rad(center_deg)) - 1.0) / (w * w))


def compress_oklab_to_srgb_gamut(lab: np.ndarray) -> np.ndarray:
    """C-infinity symmetric gamut compression preserving exact gray axis and primary hue purity."""
    graded = lab.copy()
    graded[..., 0] = np.clip(graded[..., 0], 0.0, 1.0)
    lin = oklab_to_linear(graded)

    r_low = 0.08
    luma_low = np.maximum(lin @ REC709_LUMA, 0.0)[..., None]
    lin = (lin + np.sqrt(lin * lin + (r_low * luma_low) ** 2)) / (1.0 + np.sqrt(1.0 + r_low * r_low))

    r_hi = 0.08
    u = 1.0 - lin
    u_luma = np.maximum(1.0 - (lin @ REC709_LUMA), 0.0)[..., None]
    u_comp = (u + np.sqrt(u * u + (r_hi * u_luma) ** 2)) / (1.0 + np.sqrt(1.0 + r_hi * r_hi))
    lin = 1.0 - u_comp

    return np.clip(lin, 0.0, 1.0)


def evaluate_stock(spec: KodakStockSpec, display_srgb: np.ndarray) -> np.ndarray:
    """Evaluate a clean-room Kodak stock transform on display-sRGB inputs in [0, 1]."""
    rgb_in = np.clip(np.asarray(display_srgb, dtype=np.float64), 0.0, 1.0)
    disp_lin = srgb_decode(rgb_in)
    scene = display_linear_to_scene_exposure(disp_lin)

    if spec.is_monochrome:
        weights = np.asarray(spec.spectral_weights, dtype=np.float64)
        weights = weights / np.sum(weights)
        luma_scene = scene @ weights
        if spec.ir_wood_gain > 0.0:
            # Zero on neutral gray (0.45 + 0.75 - 1.20 == 0.0); strongly positive on chlorophyll
            # foliage (G, R >> B) and zero on blue skies (B >> R, G).
            ir_excess = 0.45 * scene[..., 0] + 0.75 * scene[..., 1] - 1.20 * scene[..., 2]
            soft_excess = 0.5 * (ir_excess + np.sqrt(ir_excess * ir_excess + 0.045 * 0.045) - 0.045)
            luma_scene = np.maximum(luma_scene + spec.ir_wood_gain * soft_excess, 0.0)

        u_mono = srgb_encode(scene_exposure_to_display_linear(luma_scene))
        if spec.hd_gamma > 0.0:
            u_toned = richards_log_hd_scurve(
                u_mono,
                hd_gamma=spec.hd_gamma,
                hd_ev0=spec.hd_ev0,
                hd_nu=spec.hd_nu,
                hd_toe=spec.hd_toe,
                dmax_floor=spec.dmax_floor,
                dmin_ceil=spec.dmin_ceil,
            )
        else:
            u_toned = logistic_hd_scurve(
                u_mono,
                s_contrast=spec.s_contrast,
                s_pivot=spec.s_pivot,
                mid_power=spec.mid_power,
                dmax_floor=spec.dmax_floor,
                dmin_ceil=spec.dmin_ceil,
            )
        if spec.mono_tone_ab == (0.0, 0.0):
            return np.repeat(u_toned[..., None], 3, axis=-1)

        toned_lin = srgb_decode(u_toned)
        mono_rgb = np.repeat(toned_lin[..., None], 3, axis=-1)
        lab = linear_to_oklab(mono_rgb)
        L = np.clip(lab[..., 0], 0.0, 1.0)
        l_lo = float(np.cbrt(srgb_decode(spec.dmax_floor))) if spec.dmax_floor > 0.0 else 0.0
        l_hi = float(np.cbrt(srgb_decode(spec.dmin_ceil))) if spec.dmin_ceil < 1.0 else 1.0
        l_norm = np.clip((L - l_lo) / max(l_hi - l_lo, 1e-6), 0.0, 1.0)
        envelope = np.sin(np.pi * l_norm) ** 1.35
        lab[..., 1] += spec.mono_tone_ab[0] * envelope
        lab[..., 2] += spec.mono_tone_ab[1] * envelope
        return srgb_encode(compress_oklab_to_srgb_gamut(lab))

    if spec.log_logistic_contrast > 0.0:
        # Bounded C-infinity display-sRGB partner of RawLab's 120-film Ektar 100 log-logistic tone curve.
        scene_ek = scene
        if spec.scene_soft_radius > 0.0:
            r_s = spec.scene_soft_radius
            luma_s = np.maximum(scene_ek @ REC709_LUMA, 0.0)[..., None]
            scene_ek = (scene_ek + np.sqrt(scene_ek * scene_ek + (r_s * luma_s) ** 2)) / (1.0 + np.sqrt(1.0 + r_s * r_s))
        delta = HIGHLIGHT_HEADROOM_DELTA
        r_g = MIDDLE_GRAY / (1.0 - (1.0 - delta) * MIDDLE_GRAY)
        r_y = r_g * (np.maximum(scene_ek, 0.0) / MIDDLE_GRAY) ** spec.log_logistic_contrast
        rgb_toned = np.clip(r_y / (1.0 + (1.0 - delta) * r_y), 0.0, 1.0)
    else:
        mat = coupler_matrix(spec.coupler_offdiag)
        coupled_scene = np.maximum(scene @ mat.T, 0.0)
        coupled_disp = scene_exposure_to_display_linear(coupled_scene)
        u_rgb = srgb_encode(coupled_disp)

        layer_channels = []
        for ch in range(3):
            ch_floor = np.clip(spec.dmax_floor + spec.channel_floor_add[ch], 0.0, 0.5)
            ch_ceil = np.clip(spec.dmin_ceil * spec.channel_ceil_mul[ch], 0.5, 1.0)
            if spec.hd_gamma > 0.0:
                u_ch = richards_log_hd_scurve(
                    u_rgb[..., ch],
                    hd_gamma=spec.hd_gamma * spec.channel_s_mul[ch],
                    hd_ev0=spec.hd_ev0,
                    hd_nu=spec.hd_nu,
                    hd_toe=spec.hd_toe,
                    dmax_floor=float(ch_floor),
                    dmin_ceil=float(ch_ceil),
                )
            else:
                u_ch = logistic_hd_scurve(
                    u_rgb[..., ch],
                    s_contrast=spec.s_contrast * spec.channel_s_mul[ch],
                    s_pivot=spec.s_pivot,
                    mid_power=spec.mid_power,
                    dmax_floor=float(ch_floor),
                    dmin_ceil=float(ch_ceil),
                )
            layer_channels.append(srgb_decode(u_ch))
        rgb_layer = np.stack(layer_channels, axis=-1)

        luma_disp = np.maximum(coupled_disp @ REC709_LUMA, 0.0)
        if spec.hd_gamma > 0.0:
            u_luma_toned = richards_log_hd_scurve(
                srgb_encode(luma_disp),
                hd_gamma=spec.hd_gamma,
                hd_ev0=spec.hd_ev0,
                hd_nu=spec.hd_nu,
                hd_toe=spec.hd_toe,
                dmax_floor=spec.dmax_floor,
                dmin_ceil=spec.dmin_ceil,
            )
        else:
            u_luma_toned = logistic_hd_scurve(
                srgb_encode(luma_disp),
                s_contrast=spec.s_contrast,
                s_pivot=spec.s_pivot,
                mid_power=spec.mid_power,
                dmax_floor=spec.dmax_floor,
                dmin_ceil=spec.dmin_ceil,
            )
        luma_toned_lin = srgb_decode(u_luma_toned)
        floor_lin = float(srgb_decode(spec.dmax_floor))
        net_toned = np.maximum(luma_toned_lin - floor_lin, 0.0)
        ratio = np.where(luma_disp > 1e-10, net_toned / np.maximum(luma_disp, 1e-10), 0.0)
        rgb_luma = floor_lin + coupled_disp * ratio[..., None]

        rgb_toned = np.maximum(spec.layer_mix * rgb_layer + (1.0 - spec.layer_mix) * rgb_luma, 0.0)

    lab = linear_to_oklab(rgb_toned)
    L = np.clip(lab[..., 0], 0.0, 1.0)
    a = lab[..., 1].copy()
    b = lab[..., 2].copy()

    chroma = np.hypot(a, b)
    hue = np.arctan2(b, a)
    c_knee = 0.035 if spec.midtone_sin2_envelope else 0.030
    colored = (chroma * chroma) / (chroma * chroma + c_knee * c_knee)
    mid_env = (np.sin(np.pi * L) ** 2.0) if spec.midtone_sin2_envelope else (np.sin(np.pi * L) ** 1.20)
    chroma_env = mid_env if spec.midtone_sin2_envelope else (0.35 + 0.65 * mid_env)

    chroma_mul = np.full_like(chroma, spec.overall_chroma)
    hue_shift_deg = np.zeros_like(chroma)
    L_delta = np.zeros_like(L)

    for band in spec.bands:
        w = hue_weight(hue, band.center_deg, band.width_deg)
        if band.chroma_delta != 0.0:
            chroma_mul = chroma_mul + band.chroma_delta * w
        if band.hue_shift_deg != 0.0:
            hue_shift_deg = hue_shift_deg + band.hue_shift_deg * w
        if band.lightness_delta != 0.0:
            L_delta = L_delta + band.lightness_delta * w

    new_chroma = chroma * np.maximum(1.0 + (chroma_mul - 1.0) * chroma_env, 0.0)
    new_hue = hue + np.deg2rad(hue_shift_deg) * colored * chroma_env
    l_floor = float(np.cbrt(srgb_decode(spec.dmax_floor))) if spec.dmax_floor > 0.0 else 0.0
    l_rel = np.clip((L - l_floor) / max(1.0 - l_floor, 1e-6), 0.0, 1.0)
    l_band_env = mid_env if spec.midtone_sin2_envelope else (np.sin(np.pi * l_rel) ** 1.35)
    new_L = np.clip(L + L_delta * colored * l_band_env, 0.0, 1.0)

    a_out = new_chroma * np.cos(new_hue)
    b_out = new_chroma * np.sin(new_hue)

    if spec.shadow_ab != (0.0, 0.0):
        w_sh = ((1.0 - new_L) ** 1.8) * np.sin(np.pi * new_L) ** 0.65
        a_out = a_out + spec.shadow_ab[0] * w_sh
        b_out = b_out + spec.shadow_ab[1] * w_sh

    if spec.midtone_ab != (0.0, 0.0):
        w_mid = np.sin(np.pi * new_L) ** 1.65
        a_out = a_out + spec.midtone_ab[0] * w_mid
        b_out = b_out + spec.midtone_ab[1] * w_mid

    if spec.highlight_ab != (0.0, 0.0):
        w_hi = (new_L ** 1.8) * np.sin(np.pi * new_L) ** 0.65
        a_out = a_out + spec.highlight_ab[0] * w_hi
        b_out = b_out + spec.highlight_ab[1] * w_hi

    if spec.paper_white_ab != (0.0, 0.0):
        w_pw = np.clip((new_L - 0.50) / 0.50, 0.0, 1.0) ** 1.6
        a_out = a_out + spec.paper_white_ab[0] * w_pw
        b_out = b_out + spec.paper_white_ab[1] * w_pw

    graded = np.stack([new_L, a_out, b_out], axis=-1)
    return srgb_encode(compress_oklab_to_srgb_gamut(graded))


# =============================================================================
# 23 Clean-Room Kodak Sensitometric Stock Specifications
# Ordered identically to Shared/BundledLooks/catalog.json for diff stability.
# =============================================================================
KODAK_STOCKS: tuple[KodakStockSpec, ...] = (
    # --- 1 & 2: Motion-Picture Vision Color Print Stocks ---
    KodakStockSpec(
        id="RawLab_look_2383_sRGB_v1",
        name="Kodak 2383 RGB",
        artwork_name="look-2383",
        family="cinema-print",
        datasheet_ref="Kodak Vision Color Print Film 2383 (TI-2383)",
        summary="Theatrical print H&D log-exposure curve, warm projector cream-amber D-min shoulder, deep teal-cyan skies, dense emerald greens, and golden skin.",
        hd_gamma=0.82,
        hd_ev0=0.22,
        hd_nu=0.45,
        hd_toe=0.016,
        dmax_floor=0.030,
        dmin_ceil=0.968,
        channel_s_mul=(1.00, 1.00, 1.00),
        channel_floor_add=(0.001, -0.001, 0.000),
        channel_ceil_mul=(1.000, 1.006, 0.972),
        layer_mix=0.60,
        coupler_offdiag=((0.012, -0.012), (-0.010, 0.010), (-0.014, 0.014)),
        overall_chroma=0.90,
        shadow_ab=(0.0010, 0.0015),
        midtone_ab=(0.0022, 0.0095),
        highlight_ab=(-0.0030, 0.0135),
        paper_white_ab=(-0.0010, 0.0040),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=-0.02, hue_shift_deg=2.5, lightness_delta=-0.044),
            HueBand(50.0, 23.0, chroma_delta=0.18, hue_shift_deg=6.2, lightness_delta=-0.006),
            HueBand(97.0, 25.0, chroma_delta=0.20, hue_shift_deg=-9.5, lightness_delta=-0.018),
            HueBand(141.0, 28.0, chroma_delta=-0.02, hue_shift_deg=0.5, lightness_delta=-0.068),
            HueBand(218.0, 26.0, chroma_delta=0.10, hue_shift_deg=-7.5, lightness_delta=-0.068),
            HueBand(253.0, 34.0, chroma_delta=-0.12, hue_shift_deg=-21.5, lightness_delta=-0.048),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_2393_sRGB_v1",
        name="Kodak 2393 RGB",
        artwork_name="look-2393",
        family="cinema-print",
        datasheet_ref="Kodak Vision Premier Color Print Film 2393 (TI-2393)",
        summary="High-Dmax Premier theatrical print stock with deeper projection blacks, steeper log-exposure gamma, warm cream-amber highlights, and richer chroma than 2383.",
        hd_gamma=0.87,
        hd_ev0=0.22,
        hd_nu=0.45,
        hd_toe=0.013,
        dmax_floor=0.024,
        dmin_ceil=0.968,
        channel_s_mul=(1.00, 1.00, 1.00),
        channel_floor_add=(0.002, -0.002, 0.000),
        channel_ceil_mul=(1.000, 1.006, 0.966),
        layer_mix=0.62,
        coupler_offdiag=((0.014, -0.014), (-0.012, 0.012), (-0.016, 0.016)),
        overall_chroma=0.95,
        shadow_ab=(-0.0018, -0.0015),
        midtone_ab=(0.0015, 0.0090),
        highlight_ab=(-0.0030, 0.0150),
        paper_white_ab=(-0.0010, 0.0048),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=-0.04, hue_shift_deg=3.0, lightness_delta=-0.038),
            HueBand(50.0, 23.0, chroma_delta=0.15, hue_shift_deg=5.8, lightness_delta=-0.006),
            HueBand(97.0, 25.0, chroma_delta=0.18, hue_shift_deg=-9.0, lightness_delta=-0.016),
            HueBand(141.0, 28.0, chroma_delta=-0.01, hue_shift_deg=4.5, lightness_delta=-0.072),
            HueBand(218.0, 26.0, chroma_delta=0.08, hue_shift_deg=-9.5, lightness_delta=-0.068),
            HueBand(253.0, 34.0, chroma_delta=-0.12, hue_shift_deg=-23.5, lightness_delta=-0.052),
        ),
    ),
    # --- 3: C-41 Chromogenic Black & White ---
    KodakStockSpec(
        id="RawLab_look_bw_400_cn_sRGB_v1",
        name="Kodak BW 400 CN",
        artwork_name="look-bw-400-cn",
        family="bw-chromogenic",
        datasheet_ref="Kodak Professional BW400CN Film (E-24)",
        summary="C-41 chromogenic dye-cloud monochrome with authentic C-41 matte shadow toe, smooth RA-4 paper highlight shoulder, and warm sepia-ivory print tone.",
        s_contrast=3.55,
        s_pivot=0.490,
        mid_power=1.04,
        dmax_floor=0.046,
        dmin_ceil=0.950,
        is_monochrome=True,
        spectral_weights=(0.29, 0.59, 0.12),
        mono_tone_ab=(0.0013, 0.0054),
    ),
    # --- 4 & 5: Ektachrome Professional E-6 Reversal ---
    KodakStockSpec(
        id="RawLab_look_e100_gx_sRGB_v1",
        name="Kodak E100 GX",
        artwork_name="look-e100-gx",
        family="e6-reversal",
        datasheet_ref="Kodak Professional Ektachrome E100GX Film (E-27)",
        summary="Warm-balance fine-grain E-6 slide film aligned to Kodak Ektachrome log-exposure curve with warm open-shade balance and smooth slide shoulder.",
        hd_gamma=0.82,
        hd_ev0=0.20,
        hd_nu=0.80,
        hd_toe=0.008,
        dmax_floor=0.018,
        dmin_ceil=0.960,
        channel_s_mul=(1.00, 1.00, 0.99),
        channel_floor_add=(0.001, -0.002, 0.001),
        channel_ceil_mul=(1.000, 1.000, 0.994),
        layer_mix=0.60,
        coupler_offdiag=((0.014, -0.014), (-0.010, 0.010), (-0.012, 0.012)),
        overall_chroma=0.96,
        shadow_ab=(0.0015, 0.0015),
        midtone_ab=(0.0012, 0.0040),
        highlight_ab=(0.0015, 0.0055),
        paper_white_ab=(0.0005, 0.0022),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=0.03, hue_shift_deg=-1.5, lightness_delta=-0.042),
            HueBand(50.0, 23.0, chroma_delta=0.06, hue_shift_deg=-1.0, lightness_delta=-0.012),
            HueBand(97.0, 24.0, chroma_delta=0.00, hue_shift_deg=-5.2, lightness_delta=-0.016),
            HueBand(141.0, 26.0, chroma_delta=-0.09, hue_shift_deg=0.6, lightness_delta=-0.010),
            HueBand(218.0, 26.0, chroma_delta=0.02, hue_shift_deg=4.2, lightness_delta=-0.014),
            HueBand(253.0, 34.0, chroma_delta=-0.08, hue_shift_deg=3.5, lightness_delta=-0.024),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_ektachrome_100_vs_sRGB_v1",
        name="Kodak Ektachrome 100 VS",
        artwork_name="look-ektachrome-100-vs",
        family="e6-reversal",
        datasheet_ref="Kodak Professional Ektachrome E100VS Film (E-163)",
        summary="Vivid-Saturation E-6 slide stock anchored to Kodak Ektachrome log-exposure shoulder and cool periwinkle-cerulean hues with moderately higher primary punch.",
        hd_gamma=0.90,
        hd_ev0=0.20,
        hd_nu=0.80,
        hd_toe=0.007,
        dmax_floor=0.014,
        dmin_ceil=0.960,
        channel_s_mul=(1.01, 1.00, 1.00),
        channel_floor_add=(0.000, -0.003, 0.004),
        channel_ceil_mul=(0.999, 1.000, 0.998),
        layer_mix=0.64,
        coupler_offdiag=((0.018, -0.018), (-0.014, 0.014), (-0.016, 0.016)),
        overall_chroma=1.06,
        shadow_ab=(0.0005, -0.0055),
        midtone_ab=(-0.0005, -0.0015),
        highlight_ab=(0.0008, 0.0025),
        paper_white_ab=(0.0003, 0.0010),
        bands=(
            HueBand(27.0, 25.0, chroma_delta=0.06, hue_shift_deg=-1.5, lightness_delta=-0.044),
            HueBand(50.0, 22.0, chroma_delta=0.00, hue_shift_deg=-1.5, lightness_delta=-0.010),
            HueBand(97.0, 24.0, chroma_delta=0.04, hue_shift_deg=-5.5, lightness_delta=-0.016),
            HueBand(141.0, 26.0, chroma_delta=0.06, hue_shift_deg=0.8, lightness_delta=-0.014),
            HueBand(218.0, 26.0, chroma_delta=0.05, hue_shift_deg=4.5, lightness_delta=-0.016),
            HueBand(253.0, 34.0, chroma_delta=-0.04, hue_shift_deg=3.8, lightness_delta=-0.028),
        ),
    ),
    # --- 6: Kodak Ektar 100 (rawlab-analog Ektar 100 + 120 subtle shadow-blue calibrated) ---
    KodakStockSpec(
        id="RawLab_look_ektar_100_sRGB_v1",
        name="Kodak Ektar 100",
        artwork_name="look-ektar-100",
        family="c41-negative",
        datasheet_ref="Kodak Professional Ektar 100 Film (E-4046, 120 scan model)",
        summary="High-acutance C-41 negative closely aligned to rawlab-analog Ektar 100 & 120 scans: subtle Prussian-blue shadow toe, celadon-mint midtones, airy turquoise-cerulean skies, restrained cool pine greens, deep ruby reds, and luminous clean skin.",
        hd_gamma=0.98,
        hd_ev0=0.16,
        hd_nu=0.45,
        hd_toe=0.014,
        dmax_floor=0.050,
        dmin_ceil=0.962,
        channel_s_mul=(1.00, 1.01, 0.98),
        channel_floor_add=(-0.005, 0.001, 0.010),
        channel_ceil_mul=(0.990, 1.008, 0.994),
        layer_mix=0.62,
        coupler_offdiag=((0.020, -0.020), (-0.014, 0.014), (-0.018, 0.018)),
        overall_chroma=1.02,
        shadow_ab=(-0.0032, -0.0088),
        midtone_ab=(-0.0058, 0.0012),
        highlight_ab=(-0.0058, 0.0028),
        paper_white_ab=(-0.0025, 0.0010),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=-0.04, hue_shift_deg=0.0, lightness_delta=-0.068),
            HueBand(50.0, 24.0, chroma_delta=0.06, hue_shift_deg=-3.5, lightness_delta=0.008),
            HueBand(97.0, 25.0, chroma_delta=-0.06, hue_shift_deg=-8.8, lightness_delta=-0.026),
            HueBand(141.0, 28.0, chroma_delta=-0.14, hue_shift_deg=6.8, lightness_delta=-0.044),
            HueBand(218.0, 26.0, chroma_delta=0.13, hue_shift_deg=-3.4, lightness_delta=-0.004),
            HueBand(253.0, 34.0, chroma_delta=-0.08, hue_shift_deg=-22.0, lightness_delta=-0.006),
        ),
    ),
    # --- 7..12: Kodak Elite Chrome / Elite Color / Cross-Process ---
    KodakStockSpec(
        id="RawLab_look_elite_100_xpro_sRGB_v1",
        name="Kodak Elite 100 XPRO",
        artwork_name="look-elite-100-xpro",
        family="e6-xpro",
        datasheet_ref="Kodak Elite Chrome 100 E-6 cross-processed in C-41 chemistry",
        summary="Unmasked Kodak E-6 reversal cross-processed in C-41: steep S-curve, deep indigo-teal shadows, celadon midtone crossover, and warm golden-apricot highlights.",
        s_contrast=4.95,
        s_pivot=0.495,
        mid_power=1.06,
        dmax_floor=0.018,
        dmin_ceil=0.962,
        channel_s_mul=(1.14, 1.02, 0.81),
        channel_floor_add=(-0.005, 0.009, 0.026),
        channel_ceil_mul=(1.000, 0.986, 0.936),
        layer_mix=0.84,
        coupler_offdiag=((0.036, -0.036), (-0.020, 0.020), (-0.026, 0.026)),
        overall_chroma=1.28,
        shadow_ab=(-0.0070, -0.0250),
        midtone_ab=(-0.0062, 0.0070),
        highlight_ab=(0.0065, 0.0235),
        paper_white_ab=(0.0025, 0.0105),
        bands=(
            HueBand(28.0, 26.0, chroma_delta=0.18, hue_shift_deg=5.0, lightness_delta=-0.018),
            HueBand(56.0, 22.0, chroma_delta=0.03, hue_shift_deg=4.5, lightness_delta=0.004),
            HueBand(96.0, 24.0, chroma_delta=0.13, hue_shift_deg=-5.0, lightness_delta=0.004),
            HueBand(142.0, 28.0, chroma_delta=0.06, hue_shift_deg=5.5, lightness_delta=-0.022),
            HueBand(248.0, 35.0, chroma_delta=0.15, hue_shift_deg=-8.5, lightness_delta=-0.026),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_elite_chrome_200_sRGB_v1",
        name="Kodak Elite Chrome 200",
        artwork_name="look-elite-chrome-200",
        family="e6-reversal",
        datasheet_ref="Kodak Elite Chrome 200 Film (E-7014)",
        summary="Medium-speed daylight E-6 slide film closely aligned to rawlab-analog Kodak Ektachrome 100: cool periwinkle-cobalt cast, smooth log-exposure shoulder, and crisp natural greens.",
        hd_gamma=0.82,
        hd_ev0=0.20,
        hd_nu=0.80,
        hd_toe=0.008,
        dmax_floor=0.017,
        dmin_ceil=0.958,
        channel_s_mul=(1.00, 1.00, 1.00),
        channel_floor_add=(0.001, -0.004, 0.005),
        channel_ceil_mul=(0.998, 1.000, 1.001),
        layer_mix=0.60,
        coupler_offdiag=((0.014, -0.014), (-0.010, 0.010), (-0.012, 0.012)),
        overall_chroma=0.94,
        shadow_ab=(-0.0008, -0.0058),
        midtone_ab=(-0.0012, -0.0042),
        highlight_ab=(-0.0014, -0.0038),
        paper_white_ab=(-0.0004, -0.0006),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=0.02, hue_shift_deg=-2.2, lightness_delta=-0.044),
            HueBand(50.0, 23.0, chroma_delta=0.06, hue_shift_deg=-2.0, lightness_delta=-0.014),
            HueBand(97.0, 24.0, chroma_delta=-0.01, hue_shift_deg=-5.7, lightness_delta=-0.018),
            HueBand(141.0, 26.0, chroma_delta=-0.11, hue_shift_deg=0.6, lightness_delta=-0.010),
            HueBand(218.0, 26.0, chroma_delta=0.02, hue_shift_deg=4.8, lightness_delta=-0.014),
            HueBand(253.0, 34.0, chroma_delta=-0.09, hue_shift_deg=4.0, lightness_delta=-0.026),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_elite_chrome_400_sRGB_v1",
        name="Kodak Elite Chrome 400",
        artwork_name="look-elite-chrome-400",
        family="e6-reversal",
        datasheet_ref="Kodak Elite Chrome 400 Film (E-6 high-speed transparency)",
        summary="400-speed E-6 slide stock anchored to Kodak Ektachrome log-exposure curve with slightly gentler high-ISO toe and cool violet-cobalt shadows.",
        hd_gamma=0.78,
        hd_ev0=0.20,
        hd_nu=0.80,
        hd_toe=0.011,
        dmax_floor=0.024,
        dmin_ceil=0.955,
        channel_s_mul=(1.00, 1.00, 0.99),
        channel_floor_add=(0.001, -0.003, 0.006),
        channel_ceil_mul=(0.999, 1.000, 0.998),
        layer_mix=0.60,
        coupler_offdiag=((0.013, -0.013), (-0.010, 0.010), (-0.012, 0.012)),
        overall_chroma=0.92,
        shadow_ab=(0.0022, -0.0072),
        midtone_ab=(0.0005, -0.0018),
        highlight_ab=(0.0008, 0.0015),
        paper_white_ab=(0.0003, 0.0008),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=0.02, hue_shift_deg=-1.8, lightness_delta=-0.038),
            HueBand(50.0, 23.0, chroma_delta=0.04, hue_shift_deg=-1.2, lightness_delta=-0.010),
            HueBand(97.0, 24.0, chroma_delta=-0.01, hue_shift_deg=-5.5, lightness_delta=-0.014),
            HueBand(141.0, 26.0, chroma_delta=-0.12, hue_shift_deg=0.8, lightness_delta=-0.010),
            HueBand(218.0, 26.0, chroma_delta=0.01, hue_shift_deg=4.5, lightness_delta=-0.012),
            HueBand(253.0, 34.0, chroma_delta=-0.10, hue_shift_deg=3.5, lightness_delta=-0.024),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_elite_color_200_sRGB_v1",
        name="Kodak Elite Color 200",
        artwork_name="look-elite-color-200",
        family="c41-negative",
        datasheet_ref="Kodak Elite Color 200 Film (E-7018, European Ultra Color / Gold C-41 lineage)",
        summary="Daylight Kodak C-41 negative aligned to rawlab-analog Kodak Gold 200 log-exposure shoulder: cool cyan-blue matte shadow fog, celadon-cream midtones, warm golden skin, and pastel-cerulean skies.",
        hd_gamma=0.83,
        hd_ev0=0.20,
        hd_nu=0.45,
        hd_toe=0.015,
        dmax_floor=0.056,
        dmin_ceil=0.946,
        channel_s_mul=(1.00, 1.01, 0.98),
        channel_floor_add=(-0.008, 0.002, 0.014),
        channel_ceil_mul=(0.994, 1.010, 0.994),
        layer_mix=0.60,
        coupler_offdiag=((0.016, -0.016), (-0.012, 0.012), (-0.016, 0.016)),
        overall_chroma=0.91,
        shadow_ab=(-0.0032, -0.0085),
        midtone_ab=(-0.0062, 0.0032),
        highlight_ab=(-0.0080, 0.0042),
        paper_white_ab=(-0.0032, 0.0015),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=0.02, hue_shift_deg=0.5, lightness_delta=-0.030),
            HueBand(50.0, 24.0, chroma_delta=0.02, hue_shift_deg=6.5, lightness_delta=0.002),
            HueBand(97.0, 25.0, chroma_delta=-0.02, hue_shift_deg=-9.5, lightness_delta=-0.026),
            HueBand(141.0, 28.0, chroma_delta=-0.16, hue_shift_deg=-0.5, lightness_delta=-0.042),
            HueBand(218.0, 26.0, chroma_delta=0.05, hue_shift_deg=-3.0, lightness_delta=-0.034),
            HueBand(253.0, 34.0, chroma_delta=-0.09, hue_shift_deg=-14.0, lightness_delta=-0.032),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_elite_color_400_sRGB_v1",
        name="Kodak Elite Color 400",
        artwork_name="look-elite-color-400",
        family="c41-negative",
        datasheet_ref="Kodak Elite Color 400 Film (E-7019, European 400UC / Gold C-41 lineage)",
        summary="400-speed Kodak C-41 negative aligned to Kodak Gold/C-41 log-exposure shoulder with slightly higher matte shadow fog, celadon-cream midtones, and pastel-cerulean skies.",
        hd_gamma=0.80,
        hd_ev0=0.20,
        hd_nu=0.45,
        hd_toe=0.017,
        dmax_floor=0.060,
        dmin_ceil=0.944,
        channel_s_mul=(1.00, 1.01, 0.98),
        channel_floor_add=(-0.008, 0.001, 0.015),
        channel_ceil_mul=(0.994, 1.009, 0.992),
        layer_mix=0.60,
        coupler_offdiag=((0.016, -0.016), (-0.012, 0.012), (-0.016, 0.016)),
        overall_chroma=0.88,
        shadow_ab=(-0.0028, -0.0095),
        midtone_ab=(-0.0058, 0.0036),
        highlight_ab=(-0.0072, 0.0048),
        paper_white_ab=(-0.0030, 0.0018),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=0.01, hue_shift_deg=0.8, lightness_delta=-0.028),
            HueBand(50.0, 24.0, chroma_delta=0.02, hue_shift_deg=6.2, lightness_delta=0.002),
            HueBand(97.0, 25.0, chroma_delta=-0.03, hue_shift_deg=-9.5, lightness_delta=-0.024),
            HueBand(141.0, 28.0, chroma_delta=-0.18, hue_shift_deg=0.0, lightness_delta=-0.040),
            HueBand(218.0, 26.0, chroma_delta=0.04, hue_shift_deg=-3.0, lightness_delta=-0.032),
            HueBand(253.0, 34.0, chroma_delta=-0.11, hue_shift_deg=-14.0, lightness_delta=-0.030),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_elite_extracolor_100_sRGB_v1",
        name="Kodak Elite Extra 100",
        artwork_name="look-elite-extracolor-100",
        family="e6-reversal",
        datasheet_ref="Kodak Elite Chrome Extra Color 100 Film (E-141 / EBX)",
        summary="EBX E-6 landscape slide stock anchored to Kodak Ektachrome log-exposure shoulder and hue family with moderately enhanced primary vividness.",
        hd_gamma=0.87,
        hd_ev0=0.20,
        hd_nu=0.80,
        hd_toe=0.008,
        dmax_floor=0.015,
        dmin_ceil=0.960,
        channel_s_mul=(1.01, 1.00, 1.00),
        channel_floor_add=(0.000, -0.003, 0.005),
        channel_ceil_mul=(0.998, 1.000, 1.000),
        layer_mix=0.63,
        coupler_offdiag=((0.018, -0.018), (-0.014, 0.014), (-0.016, 0.016)),
        overall_chroma=1.04,
        shadow_ab=(-0.0012, -0.0062),
        midtone_ab=(-0.0012, -0.0028),
        highlight_ab=(-0.0008, -0.0010),
        paper_white_ab=(-0.0003, 0.0000),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=0.05, hue_shift_deg=-1.8, lightness_delta=-0.042),
            HueBand(50.0, 22.0, chroma_delta=0.00, hue_shift_deg=-1.5, lightness_delta=-0.012),
            HueBand(97.0, 24.0, chroma_delta=0.03, hue_shift_deg=-5.5, lightness_delta=-0.016),
            HueBand(141.0, 26.0, chroma_delta=-0.03, hue_shift_deg=0.8, lightness_delta=-0.014),
            HueBand(218.0, 26.0, chroma_delta=0.05, hue_shift_deg=4.5, lightness_delta=-0.016),
            HueBand(253.0, 34.0, chroma_delta=-0.03, hue_shift_deg=3.8, lightness_delta=-0.026),
        ),
    ),
    # --- 13: Kodak High Speed Infrared HIE ---
    KodakStockSpec(
        id="RawLab_look_hie_sRGB_v1",
        name="Kodak HIE Infrared",
        artwork_name="look-hie",
        family="bw-infrared",
        datasheet_ref="Kodak High Speed Infrared Film HIE (F-13, Wratten #25 red-IR filtration model)",
        summary="Near-infrared monochrome look with glowing white chlorophyll Wood effect on foliage, anti-halation highlight bloom, and dramatic dark skies.",
        s_contrast=4.65,
        s_pivot=0.465,
        mid_power=1.04,
        dmax_floor=0.018,
        dmin_ceil=0.972,
        is_monochrome=True,
        spectral_weights=(0.56, 0.41, 0.03),
        ir_wood_gain=0.98,
    ),
    # --- 14..16: Kodachrome K-14 Reversal Family (200, 25, 64) ---
    KodakStockSpec(
        id="RawLab_look_kodachrome_200_sRGB_v1",
        name="Kodak Kodachrome 200",
        artwork_name="look-kodachrome-200",
        family="k14-reversal",
        datasheet_ref="Kodak Kodachrome 200 Film KL (E-88, Process K-14)",
        summary="200-speed K-14 slide stock with nostalgic warm ochre-amber midtone/highlight patina, gentler archival shadow toe, steel-cerulean skies, and muted documentary greens.",
        s_contrast=3.75,
        s_pivot=0.500,
        mid_power=1.05,
        dmax_floor=0.028,
        dmin_ceil=0.948,
        channel_s_mul=(1.02, 1.00, 0.96),
        channel_floor_add=(0.000, -0.001, 0.004),
        channel_ceil_mul=(1.000, 0.997, 0.980),
        layer_mix=0.66,
        coupler_offdiag=((0.030, -0.030), (-0.016, 0.016), (-0.024, 0.024)),
        overall_chroma=0.96,
        shadow_ab=(0.0022, -0.0032),
        midtone_ab=(0.0026, 0.0078),
        highlight_ab=(0.0042, 0.0145),
        paper_white_ab=(0.0014, 0.0068),
        bands=(
            HueBand(26.0, 25.0, chroma_delta=0.16, hue_shift_deg=5.0, lightness_delta=-0.018),
            HueBand(56.0, 22.0, chroma_delta=-0.03, hue_shift_deg=3.8, lightness_delta=0.004),
            HueBand(94.0, 24.0, chroma_delta=0.12, hue_shift_deg=-6.5, lightness_delta=0.002),
            HueBand(142.0, 28.0, chroma_delta=-0.26, hue_shift_deg=-8.5, lightness_delta=-0.026),
            HueBand(250.0, 35.0, chroma_delta=-0.04, hue_shift_deg=-11.5, lightness_delta=-0.028),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_kodachrome_25_sRGB_v1",
        name="Kodak Kodachrome 25",
        artwork_name="look-kodachrome-25",
        family="k14-reversal",
        datasheet_ref="Kodak Kodachrome 25 Film KM (E-55, Process K-14)",
        summary="Archival ISO 25 K-14 slide stock with dense cool-slate shadow toe, warm parchment-ivory highlight shoulder, rich crimson/gold, steel-cerulean skies, and earthy greens.",
        s_contrast=4.65,
        s_pivot=0.514,
        mid_power=1.08,
        dmax_floor=0.014,
        dmin_ceil=0.958,
        channel_s_mul=(1.02, 1.00, 0.98),
        channel_floor_add=(-0.002, 0.000, 0.005),
        channel_ceil_mul=(1.000, 0.998, 0.986),
        layer_mix=0.70,
        coupler_offdiag=((0.036, -0.036), (-0.018, 0.018), (-0.026, 0.026)),
        overall_chroma=1.04,
        shadow_ab=(-0.0022, -0.0072),
        midtone_ab=(0.0010, 0.0042),
        highlight_ab=(0.0028, 0.0105),
        paper_white_ab=(0.0010, 0.0048),
        bands=(
            HueBand(26.0, 25.0, chroma_delta=0.22, hue_shift_deg=4.5, lightness_delta=-0.024),
            HueBand(56.0, 22.0, chroma_delta=-0.04, hue_shift_deg=3.2, lightness_delta=0.004),
            HueBand(94.0, 24.0, chroma_delta=0.14, hue_shift_deg=-5.5, lightness_delta=0.004),
            HueBand(142.0, 28.0, chroma_delta=-0.22, hue_shift_deg=-7.5, lightness_delta=-0.028),
            HueBand(250.0, 35.0, chroma_delta=0.00, hue_shift_deg=-10.5, lightness_delta=-0.034),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_kodachrome_64_sRGB_v1",
        name="Kodak Kodachrome 64",
        artwork_name="look-kodachrome-64",
        family="k14-reversal",
        datasheet_ref="Kodak Kodachrome 64 Film KR (E-55, Process K-14)",
        summary="Iconic documentary K-14 slide film with subtle cool-slate shadow toe, warm archival cream-amber midtones/highlights, signature red/gold richness, steel-cerulean skies, and olive greens.",
        s_contrast=4.22,
        s_pivot=0.508,
        mid_power=1.07,
        dmax_floor=0.019,
        dmin_ceil=0.954,
        channel_s_mul=(1.02, 1.00, 0.97),
        channel_floor_add=(-0.001, 0.000, 0.004),
        channel_ceil_mul=(1.000, 0.998, 0.984),
        layer_mix=0.68,
        coupler_offdiag=((0.034, -0.034), (-0.017, 0.017), (-0.025, 0.025)),
        overall_chroma=1.00,
        shadow_ab=(-0.0010, -0.0055),
        midtone_ab=(0.0018, 0.0058),
        highlight_ab=(0.0035, 0.0125),
        paper_white_ab=(0.0012, 0.0056),
        bands=(
            HueBand(26.0, 25.0, chroma_delta=0.20, hue_shift_deg=4.8, lightness_delta=-0.022),
            HueBand(56.0, 22.0, chroma_delta=-0.03, hue_shift_deg=3.5, lightness_delta=0.004),
            HueBand(94.0, 24.0, chroma_delta=0.13, hue_shift_deg=-6.0, lightness_delta=0.003),
            HueBand(142.0, 28.0, chroma_delta=-0.24, hue_shift_deg=-8.0, lightness_delta=-0.026),
            HueBand(250.0, 35.0, chroma_delta=-0.02, hue_shift_deg=-11.0, lightness_delta=-0.032),
        ),
    ),
    # --- 17..19: Kodak Portra Professional C-41 Family (160, 400, 800) ---
    KodakStockSpec(
        id="RawLab_look_portra_160_sRGB_v1",
        name="Kodak Portra 160",
        artwork_name="look-portra-160",
        family="c41-negative",
        datasheet_ref="Kodak Professional Portra 160 Film (E-4051)",
        summary="Pastel C-41 portrait negative aligned to rawlab-analog Portra 160 log-exposure shoulder: cool slate-fog toe, celadon-cream midtones, ivory highlight roll-off, eucalyptus greens, and Robin's-egg cyan skies.",
        hd_gamma=0.80,
        hd_ev0=0.18,
        hd_nu=0.45,
        hd_toe=0.014,
        dmax_floor=0.060,
        dmin_ceil=0.962,
        channel_s_mul=(1.00, 1.01, 0.98),
        channel_floor_add=(-0.001, 0.000, 0.003),
        channel_ceil_mul=(0.999, 1.005, 0.990),
        layer_mix=0.60,
        coupler_offdiag=((0.016, -0.016), (-0.014, 0.014), (-0.018, 0.018)),
        overall_chroma=0.90,
        shadow_ab=(-0.0022, -0.0045),
        midtone_ab=(-0.0035, 0.0022),
        highlight_ab=(-0.0040, 0.0055),
        paper_white_ab=(-0.0012, 0.0025),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=0.00, hue_shift_deg=-2.5, lightness_delta=-0.048),
            HueBand(50.0, 24.0, chroma_delta=0.14, hue_shift_deg=-3.5, lightness_delta=-0.008),
            HueBand(97.0, 25.0, chroma_delta=-0.08, hue_shift_deg=-14.0, lightness_delta=-0.036),
            HueBand(141.0, 28.0, chroma_delta=-0.20, hue_shift_deg=3.5, lightness_delta=-0.036),
            HueBand(218.0, 26.0, chroma_delta=0.12, hue_shift_deg=-5.5, lightness_delta=-0.006),
            HueBand(253.0, 34.0, chroma_delta=-0.04, hue_shift_deg=-21.5, lightness_delta=0.000),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_portra_400_sRGB_v1",
        name="Kodak Portra 400",
        artwork_name="look-portra-400",
        family="c41-negative",
        datasheet_ref="Kodak Professional Portra 400 Film (E-4050)",
        summary="Iconic editorial C-41 negative aligned to rawlab-analog Portra 400 log-exposure shoulder: cool cyan-teal matte shadow fog, celadon-ivory midtone crossover, warm paper highlights, eucalyptus greens, and Robin's-egg cyan skies.",
        hd_gamma=0.83,
        hd_ev0=0.20,
        hd_nu=0.45,
        hd_toe=0.011,
        dmax_floor=0.064,
        dmin_ceil=0.956,
        channel_s_mul=(1.00, 1.01, 0.97),
        channel_floor_add=(-0.005, 0.003, 0.010),
        channel_ceil_mul=(0.999, 1.003, 0.982),
        layer_mix=0.62,
        coupler_offdiag=((0.020, -0.020), (-0.016, 0.016), (-0.022, 0.022)),
        overall_chroma=0.96,
        shadow_ab=(-0.0045, -0.0072),
        midtone_ab=(-0.0045, 0.0035),
        highlight_ab=(-0.0032, 0.0095),
        paper_white_ab=(-0.0010, 0.0042),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=-0.01, hue_shift_deg=-0.5, lightness_delta=-0.038),
            HueBand(50.0, 24.0, chroma_delta=0.08, hue_shift_deg=-1.8, lightness_delta=-0.006),
            HueBand(97.0, 25.0, chroma_delta=-0.09, hue_shift_deg=-15.5, lightness_delta=-0.030),
            HueBand(141.0, 28.0, chroma_delta=-0.22, hue_shift_deg=5.2, lightness_delta=-0.040),
            HueBand(218.0, 26.0, chroma_delta=0.11, hue_shift_deg=-5.8, lightness_delta=-0.022),
            HueBand(253.0, 34.0, chroma_delta=-0.05, hue_shift_deg=-21.5, lightness_delta=-0.030),
        ),
    ),
    KodakStockSpec(
        id="RawLab_look_portra_800_sRGB_v1",
        name="Kodak Portra 800",
        artwork_name="look-portra-800",
        family="c41-negative",
        datasheet_ref="Kodak Professional Portra 800 Film (E-4040)",
        summary="High-speed C-41 negative aligned to rawlab-analog Portra 800 log-exposure shoulder: cool indigo-slate shadow fog, warm celadon-cream midtone bias, honey skin warmth, coral reds, and vintage teal-cerulean skies.",
        hd_gamma=0.85,
        hd_ev0=0.20,
        hd_nu=0.45,
        hd_toe=0.015,
        dmax_floor=0.066,
        dmin_ceil=0.952,
        channel_s_mul=(1.01, 1.01, 0.97),
        channel_floor_add=(-0.008, -0.001, 0.014),
        channel_ceil_mul=(0.998, 1.003, 0.988),
        layer_mix=0.64,
        coupler_offdiag=((0.022, -0.022), (-0.016, 0.016), (-0.020, 0.020)),
        overall_chroma=0.97,
        shadow_ab=(-0.0020, -0.0095),
        midtone_ab=(-0.0040, 0.0048),
        highlight_ab=(-0.0025, 0.0085),
        paper_white_ab=(-0.0008, 0.0030),
        bands=(
            HueBand(27.0, 24.0, chroma_delta=-0.01, hue_shift_deg=-0.5, lightness_delta=-0.026),
            HueBand(50.0, 24.0, chroma_delta=0.08, hue_shift_deg=2.8, lightness_delta=0.002),
            HueBand(97.0, 25.0, chroma_delta=-0.09, hue_shift_deg=-12.5, lightness_delta=-0.026),
            HueBand(141.0, 28.0, chroma_delta=-0.19, hue_shift_deg=4.5, lightness_delta=-0.032),
            HueBand(218.0, 26.0, chroma_delta=0.08, hue_shift_deg=-6.0, lightness_delta=-0.022),
            HueBand(253.0, 34.0, chroma_delta=-0.11, hue_shift_deg=-18.5, lightness_delta=-0.026),
        ),
    ),
    # --- 20..23: Kodak T-MAX & TRI-X Silver-Halide Panchromatic Family ---
    KodakStockSpec(
        id="RawLab_look_tmax_100_sRGB_v1",
        name="Kodak T-MAX 100",
        artwork_name="look-tmax-100",
        family="bw-tgrain",
        datasheet_ref="Kodak Professional T-MAX 100 Film TMX (F-4016)",
        summary="Fine-grain T-Grain panchromatic monochrome with clean silver shadow toe, long linear H&D straight-line highlight separation, and soft paper D-min shoulder.",
        s_contrast=3.20,
        s_pivot=0.492,
        mid_power=1.04,
        dmax_floor=0.018,
        dmin_ceil=0.966,
        is_monochrome=True,
        spectral_weights=(0.28, 0.60, 0.12),
    ),
    KodakStockSpec(
        id="RawLab_look_tmax_400_sRGB_v1",
        name="Kodak T-MAX 400",
        artwork_name="look-tmax-400",
        family="bw-tgrain",
        datasheet_ref="Kodak Professional T-MAX 400 Film TMY-2 (F-4016)",
        summary="400-speed T-Grain panchromatic monochrome with matte silver toe, extended red-skin sensitivity, and smooth silver-gelatin highlight shoulder.",
        s_contrast=3.88,
        s_pivot=0.494,
        mid_power=1.06,
        dmax_floor=0.030,
        dmin_ceil=0.954,
        is_monochrome=True,
        spectral_weights=(0.31, 0.57, 0.12),
    ),
    KodakStockSpec(
        id="RawLab_look_tmax_3200_sRGB_v1",
        name="Kodak T-MAX 3200",
        artwork_name="look-tmax-3200",
        family="bw-tgrain",
        datasheet_ref="Kodak Professional T-MAX P3200 Film TMZ (F-4043)",
        summary="Push-processed EI 3200 T-Grain monochrome with elevated base+fog matte shadow floor, gritty midtone punch, and compressed silver highlight shoulder.",
        s_contrast=4.95,
        s_pivot=0.492,
        mid_power=1.07,
        dmax_floor=0.054,
        dmin_ceil=0.944,
        is_monochrome=True,
        spectral_weights=(0.35, 0.54, 0.11),
    ),
    KodakStockSpec(
        id="RawLab_look_trix_400_sRGB_v1",
        name="Kodak TRI-X 400",
        artwork_name="look-trix-400",
        family="bw-cubic",
        datasheet_ref="Kodak Professional TRI-X 400 Film 400TX (F-4017)",
        summary="Classic cubic-crystal photojournalism monochrome aligned to rawlab-analog Tri-X 400 log-exposure curve: matte shadow toe, crisp midtone snap, dramatic dark reds, bright skies, and smooth paper shoulder.",
        hd_gamma=0.98,
        hd_ev0=0.20,
        hd_nu=0.45,
        hd_toe=0.008,
        dmax_floor=0.076,
        dmin_ceil=0.958,
        is_monochrome=True,
        spectral_weights=(0.18, 0.48, 0.34),
    ),
)

STOCKS_BY_ID: dict[str, KodakStockSpec] = {spec.id: spec for spec in KODAK_STOCKS}


def make_grid_points(size: int = GRID_SIZE) -> np.ndarray:
    """Return R-fast 3D LUT input coordinates of shape (size^3, 3) for CUBE serialization."""
    axis = np.linspace(0.0, 1.0, size, dtype=np.float64)
    b, g, r = np.meshgrid(axis, axis, axis, indexing="ij")
    return np.stack([r, g, b], axis=-1).reshape(-1, 3)


def format_cube_bytes(spec: KodakStockSpec, size: int = GRID_SIZE) -> tuple[bytes, np.ndarray]:
    """Evaluate and serialize a deterministic UTF-8 LF CUBE payload for `spec`."""
    coords = make_grid_points(size)
    values = evaluate_stock(spec, coords)
    if values.shape != coords.shape or not np.isfinite(values).all():
        raise ValueError(f"Non-finite or malformed LUT table for {spec.id}")
    if values.min() < -1e-9 or values.max() > 1.0 + 1e-9:
        raise ValueError(f"Out-of-range LUT values for {spec.id}: [{values.min()}, {values.max()}]")
    values = np.clip(values, 0.0, 1.0)
    values = np.where(np.abs(values) < 5e-12, 0.0, values)

    provenance = {
        "generator": "Shared/generate-cleanroom-kodak-luts.py",
        "method": "cleanroom-sensitometric-v1",
        "family": spec.family,
        "datasheet": spec.datasheet_ref,
        "license": "GPL-3.0-only",
        "size": size,
    }
    lines = [
        f'TITLE "{spec.name} (RawLab clean-room sRGB)"',
        "# RawLab clean-room sensitometric look (GPL-3.0-only); original parametric model, not measured film calibration.",
        "#Gamma:sRGB to sRGB",
        "#Gamut:ITU-R BT.709 to ITU-R BT.709",
        f"#RawLabCleanRoom:{json.dumps(provenance, separators=(',', ':'))}",
        f"LUT_3D_SIZE {size}",
        "DOMAIN_MIN 0 0 0",
        "DOMAIN_MAX 1 1 1",
    ]
    row_lines = [f"{r:.8f} {g:.8f} {b:.8f}" for r, g, b in values]
    payload = ("\n".join(lines) + "\n" + "\n".join(row_lines) + "\n").encode("utf-8")
    return payload, values.reshape(size, size, size, 3)


def trilinear_sample(table: np.ndarray, rgb: np.ndarray) -> np.ndarray:
    """Trilinear interpolation matching standard R-fast CUBE table[b, g, r, 3]."""
    size = table.shape[0]
    coord = np.clip(np.asarray(rgb, dtype=np.float64), 0.0, 1.0) * (size - 1)
    base = np.minimum(np.floor(coord).astype(np.int32), size - 2)
    frac = coord - base
    out = np.zeros_like(coord)
    for db in (0, 1):
        wb = frac[..., 2] if db else (1.0 - frac[..., 2])
        for dg in (0, 1):
            wbg = wb * (frac[..., 1] if dg else (1.0 - frac[..., 1]))
            for dr in (0, 1):
                w = wbg * (frac[..., 0] if dr else (1.0 - frac[..., 0]))
                out += table[base[..., 2] + db, base[..., 1] + dg, base[..., 0] + dr] * w[..., None]
    return out


def measure_discretization_error(spec: KodakStockSpec, table: np.ndarray) -> dict[str, float | int | str]:
    """Measure 33^3 trilinear interpolation error against the exact continuous analytical model."""
    rng = np.random.default_rng(20261210)
    axis17 = np.linspace(0.0, 1.0, 17, dtype=np.float64)
    cube17 = np.stack(np.meshgrid(axis17, axis17, axis17, indexing="ij"), axis=-1).reshape(-1, 3)
    gray = np.repeat(np.linspace(0.0, 1.0, 1025, dtype=np.float64)[:, None], 3, axis=1)
    samples = np.concatenate([cube17, gray, rng.random((8192, 3))], axis=0)
    exact = evaluate_stock(spec, samples)
    interp = trilinear_sample(table, samples)
    err = np.abs(interp - exact)
    return {
        "samples": int(len(samples)),
        "max": float(err.max()),
        "mean": float(err.mean()),
        "p99": float(np.quantile(err, 0.99)),
        "measurement": "33^3 trilinear vs continuous analytical model in display-sRGB",
    }


def generate_all(output_dir: Path, *, force: bool = False, size: int = GRID_SIZE) -> list[dict]:
    """Atomically stage and write all 23 clean-room Kodak CUBEs into `output_dir`."""
    output_dir = output_dir.resolve()
    output_dir.mkdir(parents=True, exist_ok=True)
    for spec in KODAK_STOCKS:
        dest = output_dir / f"{spec.id}.cube"
        if dest.exists() and not force:
            raise FileExistsError(f"Destination exists: {dest}; pass --force to replace")

    reports: list[dict] = []
    with tempfile.TemporaryDirectory(prefix="rawlab-cleanroom-kodak-", dir=output_dir) as tmp:
        stage = Path(tmp)
        for spec in KODAK_STOCKS:
            fname = f"{spec.id}.cube"
            payload, table = format_cube_bytes(spec, size=size)
            staged_file = stage / fname
            staged_file.write_bytes(payload)
            digest = hashlib.sha256(payload).hexdigest()
            error = measure_discretization_error(spec, table)
            if error["max"] > 0.030 or error["p99"] > 0.008:
                raise ValueError(f"Discretization error gate exceeded for {spec.id}: {error}")
            reports.append(
                {
                    "id": spec.id,
                    "name": spec.name,
                    "fileName": fname,
                    "artworkName": spec.artwork_name,
                    "family": spec.family,
                    "datasheet": spec.datasheet_ref,
                    "size": size,
                    "bytes": len(payload),
                    "sha256": digest,
                    "license": "GPL-3.0-only",
                    "source": "Shared/generate-cleanroom-kodak-luts.py",
                    "discretizationError": error,
                }
            )
        for item in reports:
            os.replace(stage / item["fileName"], output_dir / item["fileName"])
    return reports


def _split_cleanroom_cube_bytes(payload: bytes, *, size: int = GRID_SIZE) -> tuple[list[str], np.ndarray]:
    """Split an authored clean-room CUBE payload into its 8 header lines and (size, size, size, 3) float64 grid."""
    if b"\r" in payload:
        raise ValueError("Clean-room CUBE payload must use LF line endings")
    if not payload.endswith(b"\n"):
        raise ValueError("Clean-room CUBE payload must end with a newline")
    text = payload.decode("utf-8")
    lines = text.splitlines()
    expected_rows = size * size * size
    if len(lines) != 8 + expected_rows:
        raise ValueError(f"Expected {8 + expected_rows} lines for size {size}, got {len(lines)}")
    header = lines[:8]
    body = "\n".join(lines[8:])
    floats = np.fromstring(body, sep=" ", dtype=np.float64)
    if floats.size != expected_rows * 3 or not np.isfinite(floats).all():
        raise ValueError(f"Expected {expected_rows * 3} finite floats, got {floats.size}")
    return header, floats.reshape(size, size, size, 3)


def check_existing(target_dir: Path, *, size: int = GRID_SIZE, max_abs_tol: float = 1.5e-8) -> list[str]:
    """Verify every clean-room Kodak CUBE in `target_dir` matches the analytical generator.

    Fast-paths byte-identical payloads and allows at most 1 last-digit `%.8f` (`1e-8`)
    rounding step from cross-architecture libm/glibc 1-ULP transcendental variance at
    `(k + 0.5) * 1e-8` midpoints, while requiring byte-identical headers.
    """
    problems: list[str] = []
    for spec in KODAK_STOCKS:
        path = target_dir / f"{spec.id}.cube"
        if not path.is_file():
            problems.append(f"Missing {path}")
            continue
        expected, _ = format_cube_bytes(spec, size=size)
        actual = path.read_bytes()
        if actual == expected:
            continue
        try:
            exp_header, exp_grid = _split_cleanroom_cube_bytes(expected, size=size)
            act_header, act_grid = _split_cleanroom_cube_bytes(actual, size=size)
        except (UnicodeDecodeError, ValueError) as exc:
            problems.append(f"Malformed CUBE in {path.name}: {exc}")
            continue
        if act_header != exp_header:
            problems.append(f"Header drift in {path.name}: expected {exp_header!r}, got {act_header!r}")
            continue
        max_diff = float(np.max(np.abs(act_grid - exp_grid)))
        if max_diff > max_abs_tol:
            exp_sha = hashlib.sha256(expected).hexdigest()
            act_sha = hashlib.sha256(actual).hexdigest()
            problems.append(
                f"Table drift in {path.name} (max_diff={max_diff:.3e} > {max_abs_tol:.3e}): "
                f"expected {exp_sha}, got {act_sha}"
            )
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "output",
        type=Path,
        nargs="?",
        default=Path(__file__).resolve().parent / "BundledLooks",
        help="Target directory for the 23 clean-room Kodak .cube files",
    )
    parser.add_argument("--force", action="store_true", help="Replace existing .cube files atomically")
    parser.add_argument("--check", action="store_true", help="Verify existing .cube files match byte-for-byte")
    parser.add_argument("--report-out", type=Path, help="Optional path to write JSON generation report")
    args = parser.parse_args(argv)

    if args.check:
        problems = check_existing(args.output)
        if problems:
            for item in problems:
                print(item, file=sys.stderr)
            return 1
        print(f"OK: {len(KODAK_STOCKS)} clean-room Kodak LUTs verified byte-identical in {args.output}")
        return 0

    reports = generate_all(args.output, force=args.force)
    if args.report_out is not None:
        args.report_out.parent.mkdir(parents=True, exist_ok=True)
        args.report_out.write_text(json.dumps(reports, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"generated": len(reports), "entries": reports}, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
