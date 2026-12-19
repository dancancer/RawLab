"""Sensitometric math model and stock evaluator for clean-room Kodak 3D LUTs."""

from dataclasses import dataclass, field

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
    s_contrast: float = 0.0
    s_pivot: float = 0.47
    mid_power: float = 1.00
    dmax_floor: float = 0.0
    dmin_ceil: float = 1.0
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


def _apply_tone_curve(
    spec: KodakStockSpec,
    u_srgb: np.ndarray,
    *,
    gamma_mul: float = 1.0,
    dmax_floor: float | None = None,
    dmin_ceil: float | None = None,
) -> np.ndarray:
    floor = spec.dmax_floor if dmax_floor is None else dmax_floor
    ceil = spec.dmin_ceil if dmin_ceil is None else dmin_ceil
    if spec.hd_gamma > 0.0:
        return richards_log_hd_scurve(
            u_srgb,
            hd_gamma=spec.hd_gamma * gamma_mul,
            hd_ev0=spec.hd_ev0,
            hd_nu=spec.hd_nu,
            hd_toe=spec.hd_toe,
            dmax_floor=floor,
            dmin_ceil=ceil,
        )
    return logistic_hd_scurve(
        u_srgb,
        s_contrast=spec.s_contrast * gamma_mul,
        s_pivot=spec.s_pivot,
        mid_power=spec.mid_power,
        dmax_floor=floor,
        dmin_ceil=ceil,
    )


def _evaluate_monochrome_stock(spec: KodakStockSpec, scene: np.ndarray) -> np.ndarray:
    weights = np.asarray(spec.spectral_weights, dtype=np.float64)
    weights = weights / np.sum(weights)
    luma_scene = scene @ weights
    if spec.ir_wood_gain > 0.0:
        ir_excess = 0.45 * scene[..., 0] + 0.75 * scene[..., 1] - 1.20 * scene[..., 2]
        soft_excess = 0.5 * (ir_excess + np.sqrt(ir_excess * ir_excess + 0.045 * 0.045) - 0.045)
        luma_scene = np.maximum(luma_scene + spec.ir_wood_gain * soft_excess, 0.0)

    u_mono = srgb_encode(scene_exposure_to_display_linear(luma_scene))
    u_toned = _apply_tone_curve(spec, u_mono)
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


def _evaluate_color_tonal_stage(spec: KodakStockSpec, scene: np.ndarray) -> np.ndarray:
    if spec.log_logistic_contrast > 0.0:
        scene_ek = scene
        if spec.scene_soft_radius > 0.0:
            r_s = spec.scene_soft_radius
            luma_s = np.maximum(scene_ek @ REC709_LUMA, 0.0)[..., None]
            scene_ek = (scene_ek + np.sqrt(scene_ek * scene_ek + (r_s * luma_s) ** 2)) / (1.0 + np.sqrt(1.0 + r_s * r_s))
        delta = HIGHLIGHT_HEADROOM_DELTA
        r_g = MIDDLE_GRAY / (1.0 - (1.0 - delta) * MIDDLE_GRAY)
        r_y = r_g * (np.maximum(scene_ek, 0.0) / MIDDLE_GRAY) ** spec.log_logistic_contrast
        return np.clip(r_y / (1.0 + (1.0 - delta) * r_y), 0.0, 1.0)

    mat = coupler_matrix(spec.coupler_offdiag)
    coupled_scene = np.maximum(scene @ mat.T, 0.0)
    coupled_disp = scene_exposure_to_display_linear(coupled_scene)
    u_rgb = srgb_encode(coupled_disp)

    layer_channels = []
    for ch in range(3):
        ch_floor = float(np.clip(spec.dmax_floor + spec.channel_floor_add[ch], 0.0, 0.5))
        ch_ceil = float(np.clip(spec.dmin_ceil * spec.channel_ceil_mul[ch], 0.5, 1.0))
        u_ch = _apply_tone_curve(
            spec,
            u_rgb[..., ch],
            gamma_mul=spec.channel_s_mul[ch],
            dmax_floor=ch_floor,
            dmin_ceil=ch_ceil,
        )
        layer_channels.append(srgb_decode(u_ch))
    rgb_layer = np.stack(layer_channels, axis=-1)

    luma_disp = np.maximum(coupled_disp @ REC709_LUMA, 0.0)
    u_luma_toned = _apply_tone_curve(spec, srgb_encode(luma_disp))
    luma_toned_lin = srgb_decode(u_luma_toned)
    floor_lin = float(srgb_decode(spec.dmax_floor))
    net_toned = np.maximum(luma_toned_lin - floor_lin, 0.0)
    ratio = np.where(luma_disp > 1e-10, net_toned / np.maximum(luma_disp, 1e-10), 0.0)
    rgb_luma = floor_lin + coupled_disp * ratio[..., None]
    return np.maximum(spec.layer_mix * rgb_layer + (1.0 - spec.layer_mix) * rgb_luma, 0.0)


def _apply_oklab_dye_shaping(spec: KodakStockSpec, rgb_toned: np.ndarray) -> np.ndarray:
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


def evaluate_stock(spec: KodakStockSpec, display_srgb: np.ndarray) -> np.ndarray:
    """Evaluate a clean-room Kodak stock transform on display-sRGB inputs in [0, 1]."""
    rgb_in = np.clip(np.asarray(display_srgb, dtype=np.float64), 0.0, 1.0)
    disp_lin = srgb_decode(rgb_in)
    scene = display_linear_to_scene_exposure(disp_lin)
    if spec.is_monochrome:
        return _evaluate_monochrome_stock(spec, scene)
    rgb_toned = _evaluate_color_tonal_stage(spec, scene)
    return _apply_oklab_dye_shaping(spec, rgb_toned)
