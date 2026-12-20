"""Full-range monotonicity, super-white neutrality, and chroma ramp regression tests for film_pack_v4.rfilm."""

from __future__ import annotations

from pathlib import Path
import unittest

import numpy as np

from film_data.pack_v4 import read_film_pack_v4


ROOT = Path(__file__).resolve().parents[3]
PACK_PATH = ROOT / "Shared" / "AnalogAssets" / "film_pack_v4.rfilm"

EXPECTED_PRINT_IDS = frozenset({
    "photocolor_std",
    "photocolor_ext",
    "vv83_v3_std",
    "vv83_v3_ext",
    "vv83_v3_neutral",
    "reversal_velvia50",
    "reversal_velvia100",
    "reversal_provia100f",
    "reversal_ektachrome",
    "photobw_std",
})

SCAN_PRESETS: tuple[dict, ...] = (
    {"id": "neutral_direct", "red_nm": 650.0, "green_nm": 545.0, "blue_nm": 450.0, "bandwidth_nm": 40.0, "auto_wb": "off", "exposure_ev": 0.0, "contrast": 1.0, "cyan": 0.0, "magenta": 0.0, "yellow": 0.0},
    {"id": "auto_wb_direct", "red_nm": 650.0, "green_nm": 545.0, "blue_nm": 450.0, "bandwidth_nm": 40.0, "auto_wb": "smaller_cast", "exposure_ev": 0.0, "contrast": 1.0, "cyan": 0.0, "magenta": 0.0, "yellow": 0.0},
    {"id": "exposure_plus_07", "red_nm": 650.0, "green_nm": 545.0, "blue_nm": 450.0, "bandwidth_nm": 40.0, "auto_wb": "off", "exposure_ev": 0.7, "contrast": 1.0, "cyan": 0.0, "magenta": 0.0, "yellow": 0.0},
    {"id": "contrast_125", "red_nm": 650.0, "green_nm": 545.0, "blue_nm": 450.0, "bandwidth_nm": 40.0, "auto_wb": "off", "exposure_ev": 0.0, "contrast": 1.25, "cyan": 0.0, "magenta": 0.0, "yellow": 0.0},
    {"id": "cyan_050_auto_wb_off", "red_nm": 650.0, "green_nm": 545.0, "blue_nm": 450.0, "bandwidth_nm": 40.0, "auto_wb": "off", "exposure_ev": 0.0, "contrast": 1.0, "cyan": 0.50, "magenta": 0.0, "yellow": 0.0},
    {"id": "cyan_050_auto_wb_on", "red_nm": 650.0, "green_nm": 545.0, "blue_nm": 450.0, "bandwidth_nm": 40.0, "auto_wb": "smaller_cast", "exposure_ev": 0.0, "contrast": 1.0, "cyan": 0.50, "magenta": 0.0, "yellow": 0.0},
    {"id": "red_670nm", "red_nm": 670.0, "green_nm": 545.0, "blue_nm": 450.0, "bandwidth_nm": 40.0, "auto_wb": "off", "exposure_ev": 0.0, "contrast": 1.0, "cyan": 0.0, "magenta": 0.0, "yellow": 0.0},
    {"id": "wideband_80nm", "red_nm": 650.0, "green_nm": 545.0, "blue_nm": 450.0, "bandwidth_nm": 80.0, "auto_wb": "off", "exposure_ev": 0.0, "contrast": 1.0, "cyan": 0.0, "magenta": 0.0, "yellow": 0.0},
)

SCAN_GRID_NM = np.arange(380.0, 780.1, 10.0, dtype=np.float64)


def _smoothstep01(e0: float, e1: float, x: np.ndarray | float) -> np.ndarray | float:
    t = np.clip((x - e0) / max(e1 - e0, 1e-6), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _srgb_encode(x: np.ndarray) -> np.ndarray:
    xc = np.clip(x, 0.0, 1.0)
    return np.where(xc <= 0.0031308, 12.92 * xc, 1.055 * np.power(np.maximum(xc, 1e-12), 1.0 / 2.4) - 0.055)


def _linear_to_acescct(x: np.ndarray) -> np.ndarray:
    xv = np.maximum(x, 0.0)
    return np.where(
        xv <= 0.0078125,
        10.5402377416545 * xv + 0.0729055341958355,
        np.clip((np.log2(np.maximum(xv, 1e-12)) + 9.72) / 17.52, 0.0, 1.0),
    )


def _sample_uv_exposure_table(uv_tbl: np.ndarray, rgb: np.ndarray) -> np.ndarray:
    xyz = rgb @ np.array(
        [
            [0.4124564, 0.3575761, 0.1804375],
            [0.2126729, 0.7151522, 0.0721750],
            [0.0193339, 0.1191920, 0.9503041],
        ],
        dtype=np.float64,
    ).T
    y = np.maximum(0.0, xyz[..., 1])
    denom = xyz[..., 0] + 15.0 * xyz[..., 1] + 3.0 * xyz[..., 2]
    u = np.where(denom > 1e-8, 4.0 * xyz[..., 0] / np.maximum(denom, 1e-12), 0.19783001)
    v = np.where(denom > 1e-8, 9.0 * xyz[..., 1] / np.maximum(denom, 1e-12), 0.46831999)
    n = uv_tbl.shape[0]
    scale = (n - 1) / 0.65
    fx = np.clip(u * scale, 0.0, n - 1.0)
    fy = np.clip(v * scale, 0.0, n - 1.0)
    x0 = np.minimum(fx.astype(np.int32), n - 1)
    y0 = np.minimum(fy.astype(np.int32), n - 1)
    x1 = np.minimum(x0 + 1, n - 1)
    y1 = np.minimum(y0 + 1, n - 1)
    tx = (fx - x0)[..., None]
    ty = (fy - y0)[..., None]
    tbl = uv_tbl.astype(np.float64)
    q0 = (1.0 - tx) * tbl[y0, x0] + tx * tbl[y0, x1]
    q1 = (1.0 - tx) * tbl[y1, x0] + tx * tbl[y1, x1]
    q = (1.0 - ty) * q0 + ty * q1
    du = u - 0.19783001
    dv = v - 0.46831999
    neutral_blend = np.exp(-(du * du + dv * dv) / (0.0025 * 0.0025))[..., None]
    return y[..., None] * (q + (1.0 - q) * neutral_blend)


def _sample_lut_tetrahedral(lut: np.ndarray, rgb: np.ndarray) -> np.ndarray:
    lut_f = lut.astype(np.float64)
    n = lut_f.shape[0]
    nm1 = float(n - 1)
    fr = np.clip(rgb[..., 0], 0.0, 1.0) * nm1
    fg = np.clip(rgb[..., 1], 0.0, 1.0) * nm1
    fb = np.clip(rgb[..., 2], 0.0, 1.0) * nm1
    r0 = np.minimum(fr.astype(np.int32), n - 1)
    g0 = np.minimum(fg.astype(np.int32), n - 1)
    b0 = np.minimum(fb.astype(np.int32), n - 1)
    r1 = np.minimum(r0 + 1, n - 1)
    g1 = np.minimum(g0 + 1, n - 1)
    b1 = np.minimum(b0 + 1, n - 1)
    dr, dg, db = fr - r0, fg - g0, fb - b0
    c000 = lut_f[b0, g0, r0]
    c111 = lut_f[b1, g1, r1]
    out = np.empty_like(c000)
    branches = (
        ((dr >= dg) & (dg >= db), (b0, g0, r1), (b0, g1, r1), 1.0 - dr, dr - dg, dg - db, db),
        ((dr >= dg) & (dg < db) & (dr >= db), (b0, g0, r1), (b1, g0, r1), 1.0 - dr, dr - db, db - dg, dg),
        ((dr >= dg) & (dr < db), (b1, g0, r0), (b1, g0, r1), 1.0 - db, db - dr, dr - dg, dg),
        ((dr < dg) & (db >= dg), (b1, g0, r0), (b1, g1, r0), 1.0 - db, db - dg, dg - dr, dr),
        ((dr < dg) & (db < dg) & (db >= dr), (b0, g1, r0), (b1, g1, r0), 1.0 - dg, dg - db, db - dr, dr),
        ((dr < dg) & (db < dr), (b0, g1, r0), (b0, g1, r1), 1.0 - dg, dg - dr, dr - db, db),
    )
    for mask, ia, ib, wa, wb, wc, wd in branches:
        if np.any(mask):
            out[mask] = (
                c000[mask] * wa[mask, None]
                + lut_f[ia[0][mask], ia[1][mask], ia[2][mask]] * wb[mask, None]
                + lut_f[ib[0][mask], ib[1][mask], ib[2][mask]] * wc[mask, None]
                + c111[mask] * wd[mask, None]
            )
    return out


def _row_normalize_or_identity(m: np.ndarray) -> np.ndarray:
    out = m.copy()
    for r in range(3):
        rs = float(np.sum(out[r]))
        if np.isfinite(rs) and rs > 1e-4:
            out[r] /= rs
        else:
            out[r] = 0.0
            out[r, r] = 1.0
    return out


def _build_scan_params(stock, ext: dict, preset: dict) -> dict:
    d_min = np.asarray(ext["d_min_41"], dtype=np.float64)
    dye_y = np.asarray(ext["dye_y_41"], dtype=np.float64)
    dye_m = np.asarray(ext["dye_m_41"], dtype=np.float64)
    dye_c = np.asarray(ext["dye_c_41"], dtype=np.float64)
    gray_dyes = np.asarray(ext["scan_gray_dyes_rgb"], dtype=np.float64)
    gamma_hi = np.asarray(ext["scan_gamma_rgb"], dtype=np.float64)
    gamma_sh = np.asarray(ext["scan_gamma_sh_rgb"], dtype=np.float64)
    gray_nd = np.asarray(ext["scan_gray_norm_d"], dtype=np.float64)
    blk_nd = np.asarray(ext["scan_black_norm_d"], dtype=np.float64)

    def make_w(center_nm: float, fwhm_nm: float) -> np.ndarray:
        sigma = max(fwhm_nm, 10.0) / 2.354820045
        w = np.exp(-0.5 * ((SCAN_GRID_NM - center_nm) / sigma) ** 2)
        return w / max(float(np.sum(w)), 1e-8)

    def eval_band(w: np.ndarray, a_c: float, a_m: float, a_y: float) -> float:
        d = np.clip(d_min + a_y * dye_y + a_m * dye_m + a_c * dye_c, 0.0, 10.0)
        return float(-np.log10(max(float(np.sum(w * np.power(10.0, -d))), 1e-10)))

    m = np.eye(3, dtype=np.float64)
    d_shift = np.zeros(3, dtype=np.float64)
    if not stock.is_bw:
        nom_w = (make_w(650.0, 40.0), make_w(545.0, 40.0), make_w(450.0, 40.0))
        bw = float(preset["bandwidth_nm"])
        cur_w = (make_w(float(preset["red_nm"]), bw), make_w(float(preset["green_nm"]), bw), make_w(float(preset["blue_nm"]), bw))
        gc, gm, gy = float(gray_dyes[0]), float(gray_dyes[1]), float(gray_dyes[2])
        eps = 0.04
        j_nom = np.zeros((3, 3), dtype=np.float64)
        j_cur = np.zeros((3, 3), dtype=np.float64)
        for k in range(3):
            d_shift[k] = (eval_band(cur_w[k], gc, gm, gy) - eval_band(nom_w[k], gc, gm, gy)) * (
                -0.12 if stock.is_reversal else 0.12
            )
            j_nom[k, 0] = (eval_band(nom_w[k], gc + eps, gm, gy) - eval_band(nom_w[k], gc - eps, gm, gy)) / (2.0 * eps)
            j_nom[k, 1] = (eval_band(nom_w[k], gc, gm + eps, gy) - eval_band(nom_w[k], gc, gm - eps, gy)) / (2.0 * eps)
            j_nom[k, 2] = (eval_band(nom_w[k], gc, gm, gy + eps) - eval_band(nom_w[k], gc, gm, gy - eps)) / (2.0 * eps)
            j_cur[k, 0] = (eval_band(cur_w[k], gc + eps, gm, gy) - eval_band(cur_w[k], gc - eps, gm, gy)) / (2.0 * eps)
            j_cur[k, 1] = (eval_band(cur_w[k], gc, gm + eps, gy) - eval_band(cur_w[k], gc, gm - eps, gy)) / (2.0 * eps)
            j_cur[k, 2] = (eval_band(cur_w[k], gc, gm, gy + eps) - eval_band(cur_w[k], gc, gm, gy - eps)) / (2.0 * eps)
        d_shift -= 0.2126 * d_shift[0] + 0.7152 * d_shift[1] + 0.0722 * d_shift[2]
        det = float(np.linalg.det(j_nom))
        if np.isfinite(det) and abs(det) > 1e-4:
            j_inv = np.linalg.inv(j_nom)
            t_mat = _row_normalize_or_identity(j_cur @ j_inv)
            if stock.is_reversal:
                m = t_mat
            else:
                inv_valid = all(
                    np.isfinite(j_inv[r, r]) and j_inv[r, r] > 0.0 and np.isfinite(np.sum(j_inv[r])) and np.sum(j_inv[r]) > 1e-4
                    for r in range(3)
                )
                if inv_valid:
                    u_mat = _row_normalize_or_identity(j_inv)
                    m_demix = 0.75 * np.eye(3) + 0.25 * u_mat
                    m = _row_normalize_or_identity(t_mat @ m_demix)
                else:
                    m = t_mat

    contrast = float(np.clip(preset["contrast"], 0.5, 2.0))
    inv_hi = contrast * (2.40 / np.maximum(0.08, gamma_hi))
    inv_sh = contrast * (2.40 / np.maximum(0.08, gamma_sh))
    dc_blk = blk_nd - gray_nd
    d_blk = m @ dc_blk
    w_blk = _smoothstep01(-0.06, 0.06, d_blk)
    g_blk = inv_sh + (inv_hi - inv_sh) * w_blk
    blk_floor = np.minimum(0.18 * np.power(10.0, np.clip(d_blk * g_blk, -4.0, -0.05)), 0.12)
    blk_gain = 0.18 / np.maximum(0.06, 0.18 - blk_floor)
    raw_cmy = np.array([-0.20 * preset["cyan"], -0.20 * preset["magenta"], -0.20 * preset["yellow"]], dtype=np.float64)
    cmy_luma = float(0.2126 * raw_cmy[0] + 0.7152 * raw_cmy[1] + 0.0722 * raw_cmy[2])
    exp_shift = float(preset["exposure_ev"]) * 0.30102999566
    g_mid = 0.5 * (inv_sh + inv_hi)
    auto_wb_scan_gain = blk_gain * np.power(10.0, np.clip(d_shift * g_mid, -4.0, 3.0))
    scan_gain = blk_gain * np.power(10.0, np.clip(exp_shift + (raw_cmy - cmy_luma) + d_shift * g_mid, -4.0, 3.0))
    return {
        "m": m,
        "gray_nd": gray_nd,
        "inv_hi": inv_hi,
        "inv_sh": inv_sh,
        "blk_floor": blk_floor,
        "auto_wb_scan_gain": auto_wb_scan_gain,
        "scan_gain": scan_gain,
        "auto_wb_smaller_cast": preset.get("auto_wb") == "smaller_cast",
        "is_bw": bool(stock.is_bw),
    }


def _eval_negative_scan(
    c_rgb: np.ndarray,
    sp: dict,
    auto_gain: np.ndarray | None = None,
    for_auto_wb: bool = False,
) -> np.ndarray:
    d = (c_rgb - sp["gray_nd"][None, :]) @ sp["m"].T
    w = _smoothstep01(-0.06, 0.06, d)
    g = sp["inv_sh"][None, :] + (sp["inv_hi"][None, :] - sp["inv_sh"][None, :]) * w
    r0 = 0.18 * np.power(10.0, np.clip(d * g, -4.0, 3.0))
    gain_vec = sp["auto_wb_scan_gain"] if for_auto_wb else sp["scan_gain"]
    ag = np.ones(3, dtype=np.float64) if auto_gain is None else auto_gain
    e = np.maximum(0.0, r0 - sp["blk_floor"][None, :]) * (gain_vec * ag)[None, :]
    ex = np.maximum(0.0, e - 0.55)
    t = np.where(e <= 0.55, np.maximum(0.0, e), np.minimum(1.0, 0.55 + ex / (1.0 + ex * 1.45)))
    if sp["is_bw"]:
        y = 0.2126 * t[:, 0] + 0.7152 * t[:, 1] + 0.0722 * t[:, 2]
        return np.repeat(y[:, None], 3, axis=1)
    return t


def _solve_smaller_cast_auto_wb(density_samples: np.ndarray, sp: dict) -> np.ndarray:
    """Port of solveSmallerCastAutoWbFromSamples from lutools/src/analog/analog_engine.h."""
    if not sp["auto_wb_smaller_cast"] or sp["is_bw"] or len(density_samples) == 0:
        return np.ones(3, dtype=np.float64)
    s = _eval_negative_scan(density_samples, sp, for_auto_wb=True)
    mn = np.min(s, axis=1)
    mx = np.max(s, axis=1)
    y = 0.2126 * s[:, 0] + 0.7152 * s[:, 1] + 0.0722 * s[:, 2]
    ratio = mx / np.maximum(mn, 1e-4)
    bright_frac = float(np.mean(y >= 0.08))
    if bright_frac < 0.15:
        return np.ones(3, dtype=np.float64)
    deep_g = (s[:, 1] > s[:, 0] * 1.14) & (s[:, 1] > s[:, 2] * 1.12) & (y >= 0.03)
    sunlit_grass = (s[:, 1] >= s[:, 0] * 0.95) & (s[:, 1] > s[:, 2] * 1.24) & (s[:, 0] > s[:, 2] * 1.14) & (y >= 0.04)
    veg = deep_g | sunlit_grass
    veg_frac = float(np.mean(veg))
    near_m = (~veg) & (y >= 0.08) & (y <= 0.85) & (ratio < 1.20)
    hi_m = (~veg) & (y >= 0.45) & (y <= 0.95) & (ratio < 1.22)
    min_samples = max(8, len(density_samples) // 24)

    def calc_gain(sub: np.ndarray) -> tuple[np.ndarray | None, float]:
        mr, mg, mb = [max(float(np.mean(sub[:, c])), 1e-4) for c in range(3)]
        if veg_frac > 0.10 and mg > min(mr, mb) * 1.03 and mg >= mr * 0.99:
            return None, 1e9
        yy = 0.2126 * mr + 0.7152 * mg + 0.0722 * mb
        g = np.clip(np.array([yy / mr, yy / mg, yy / mb]), 0.92, 1.09)
        if veg_frac > 0.10 and g[1] < max(g[0], g[2]) * 0.98:
            return None, 1e9
        cast = abs(float(np.log(max(g[0] / max(g[1], 1e-4), 1e-4)))) + abs(
            float(np.log(max(g[2] / max(g[1], 1e-4), 1e-4)))
        )
        return g, cast

    best = np.ones(3, dtype=np.float64)
    best_cast = 1e9
    if int(np.sum(near_m)) >= min_samples:
        g_n, c_n = calc_gain(s[near_m])
        if g_n is not None:
            best, best_cast = g_n, c_n
    if int(np.sum(hi_m)) >= min_samples:
        g_h, c_h = calc_gain(s[hi_m])
        if g_h is not None and c_h < best_cast:
            best = g_h
    if bright_frac < 0.30:
        w_l = (bright_frac - 0.15) / 0.15
        best = 1.0 + (best - 1.0) * w_l
    return best


class HighlightMonotonicityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.pack = read_film_pack_v4(PACK_PATH)

    def _stock_density(self, idx: int, rgb_lin: np.ndarray) -> np.ndarray:
        stock = self.pack["stocks"][idx]
        uv_tbl = self.pack["uv_tables"][self.pack["stock_exts"][idx]["uv_table_index"]]
        slut = self.pack["stock_luts"][stock.lut_index]
        h = _sample_uv_exposure_table(uv_tbl, rgb_lin)
        return _sample_lut_tetrahedral(slut, _linear_to_acescct(h))

    def test_all_10_print_luts_monotonicity_and_bw_achromaticity(self) -> None:
        prints = self.pack["prints"]
        self.assertEqual(set(prints.keys()), EXPECTED_PRINT_IDS)
        failures: list[str] = []
        for pid, plut in prints.items():
            p = plut.astype(np.float64)
            diag = np.array([p[k, k, k] for k in range(p.shape[0])], dtype=np.float64)
            min_diag = float(np.min(np.diff(diag, axis=0)))
            min_r = float(np.min(np.diff(p[..., 0], axis=2)))
            min_g = float(np.min(np.diff(p[..., 1], axis=1)))
            min_b = float(np.min(np.diff(p[..., 2], axis=0)))
            py = 0.2126 * p[..., 0] + 0.7152 * p[..., 1] + 0.0722 * p[..., 2]
            min_y = min(
                float(np.min(np.diff(py, axis=2))),
                float(np.min(np.diff(py, axis=1))),
                float(np.min(np.diff(py, axis=0))),
            )
            if min_diag < -1e-3 or min(min_r, min_g, min_b) < -0.01 or min_y < -0.006:
                failures.append(
                    f"print/{pid}: diag={min_diag:.5f} ax=({min_r:.5f},{min_g:.5f},{min_b:.5f}) min_y={min_y:.5f}"
                )
            if pid == "photobw_std":
                tint = float(np.max(np.max(p, axis=-1) - np.min(p, axis=-1)))
                if tint > 0.0:
                    failures.append(f"print/{pid}: non-achromatic tint {tint:.6f}")
        for s in self.pack["stocks"]:
            if s.is_bw:
                sl = self.pack["stock_luts"][s.lut_index].astype(np.float64)
                tint = float(np.max(np.max(sl, axis=-1) - np.min(sl, axis=-1)))
                if tint > 0.0:
                    failures.append(f"bw_stock/{s.stock_id}: non-achromatic tint {tint:.6f}")
        uv_tables = self.pack["uv_tables"]
        self.assertGreater(len(uv_tables), 0)
        uv_max_cap = float(self.pack["uv_scale_max"])
        uv_probes = np.array([[0.18, 0.18, 0.18], [0.50, 0.25, 0.16]], dtype=np.float64)
        for u_idx, uv_tbl in enumerate(uv_tables):
            uv_f = uv_tbl.astype(np.float64)
            if not bool(np.all(np.isfinite(uv_f))) or float(np.min(uv_f)) <= 0.0 or float(np.max(uv_f)) > uv_max_cap:
                failures.append(
                    f"uv_table/{u_idx}: invalid bounds min={float(np.min(uv_f)):.5f} max={float(np.max(uv_f)):.3f}"
                )
            sampled = _sample_uv_exposure_table(uv_tbl, uv_probes)
            if not bool(np.all(np.isfinite(sampled))) or float(np.min(sampled)) <= 0.0 or float(np.min(sampled[:, 1])) <= 0.05:
                failures.append(f"uv_table/{u_idx}: invalid D65/skin exposure probe {sampled.tolist()}")
        self.assertEqual(failures, [], "\n".join(failures))

    def test_all_20_stock_luts_axial_and_diagonal_monotonicity(self) -> None:
        stocks = self.pack["stocks"]
        self.assertEqual(len(stocks), 20)
        failures: list[str] = []
        for s in stocks:
            slut = self.pack["stock_luts"][s.lut_index].astype(np.float64)
            diag = np.array([slut[k, k, k] for k in range(slut.shape[0])], dtype=np.float64)
            min_diag = float(np.min(np.diff(diag, axis=0)))
            min_r = float(np.min(np.diff(slut[:, :, :, 0], axis=2)))
            min_g = float(np.min(np.diff(slut[:, :, :, 1], axis=1)))
            min_b = float(np.min(np.diff(slut[:, :, :, 2], axis=0)))
            if min_diag < -1e-4:
                failures.append(f"{s.stock_id}: main diagonal dip {min_diag:.5f}")
            if min(min_r, min_g, min_b) < -1e-3:
                failures.append(f"{s.stock_id}: axial dip R={min_r:.4f} G={min_g:.4f} B={min_b:.4f}")
        self.assertEqual(failures, [], "\n".join(failures))

    def test_all_20_stocks_neutral_full_range_print_monotonicity_and_superwhite_clean(self) -> None:
        evs = np.linspace(-6.0, 10.25, 326)
        neutral = np.repeat((0.18 * np.exp2(evs))[:, None], 3, axis=1)
        hi_mask = evs >= 4.0
        failures: list[str] = []
        for idx, s in enumerate(self.pack["stocks"]):
            d = self._stock_density(idx, neutral)
            min_dd = float(np.min(np.diff(d, axis=0)))
            if min_dd < -5e-4:
                failures.append(f"{s.stock_id}: neutral density dip {min_dd:.5f}")
            if s.is_bw:
                profiles = ["photobw_std"]
            elif s.is_reversal:
                profiles = [s.default_print]
            elif s.system == "PhotoColor":
                profiles = ["photocolor_std", "photocolor_ext"]
            else:
                profiles = ["vv83_v3_std", "vv83_v3_ext", "vv83_v3_neutral"]
            for pid in profiles:
                lin = _sample_lut_tetrahedral(self.pack["prints"][pid], d)
                y = 0.2126 * lin[:, 0] + 0.7152 * lin[:, 1] + 0.0722 * lin[:, 2]
                min_dy = float(np.min(np.diff(y)))
                u8 = np.clip(np.round(_srgb_encode(lin) * 255.0), 0.0, 255.0)
                spread = int(np.max(np.max(u8[hi_mask], axis=1) - np.min(u8[hi_mask], axis=1)))
                end_min = int(np.min(u8[-1]))
                if s.is_bw:
                    max_sp, min_end = 0, 245
                elif s.is_reversal:
                    max_sp, min_end = 12, 244
                elif s.system == "PhotoColor":
                    max_sp, min_end = (18 if pid == "photocolor_ext" else 14), 240
                else:
                    max_sp, min_end = 22, 240
                if min_dy < -8e-4 or spread > max_sp or end_min < min_end:
                    failures.append(
                        f"{s.stock_id}/{pid}: min_dy={min_dy:.5f} spread>4EV={spread}(<={max_sp}) end_min={end_min}(>={min_end})"
                    )
        self.assertEqual(failures, [], "\n".join(failures))

    def test_all_20_stocks_negative_scan_presets_monotonicity_and_superwhite(self) -> None:
        evs = np.linspace(-6.0, 10.0, 161)
        neutral = np.repeat((0.18 * np.exp2(evs))[:, None], 3, axis=1)
        hi_mask = evs >= 4.0
        mid_idx = int(np.argmin(np.abs(evs - 0.0)))
        sh_idx = int(np.argmin(np.abs(evs - (-2.0))))
        failures: list[str] = []
        awb_active: dict[str, bool] = {"auto_wb_direct": False, "cyan_050_auto_wb_on": False}
        for idx, s in enumerate(self.pack["stocks"]):
            d = self._stock_density(idx, neutral)
            ext = self.pack["stock_exts"][idx]
            blk_nd = ext["scan_black_norm_d"]
            gray_nd = ext["scan_gray_norm_d"]
            gam_sh = ext["scan_gamma_sh_rgb"]
            gam_hi = ext["scan_gamma_rgb"]
            for c in range(3):
                if not (0.0 <= float(blk_nd[c]) < float(gray_nd[c]) < 0.85):
                    failures.append(f"{s.stock_id}/scan_ext: bad blk/gray ch{c} ({blk_nd[c]}, {gray_nd[c]})")
                if not (0.20 <= float(gam_sh[c]) <= 2.25 and 0.20 <= float(gam_hi[c]) <= 2.25):
                    failures.append(f"{s.stock_id}/scan_ext: bad gamma ch{c} ({gam_sh[c]}, {gam_hi[c]})")
            for preset in SCAN_PRESETS:
                sp = _build_scan_params(s, ext, preset)
                ag = _solve_smaller_cast_auto_wb(d, sp)
                if preset["id"] in awb_active and not np.allclose(ag, 1.0, atol=1e-4):
                    awb_active[preset["id"]] = True
                lin = _eval_negative_scan(d, sp, auto_gain=ag)
                y = 0.2126 * lin[:, 0] + 0.7152 * lin[:, 1] + 0.0722 * lin[:, 2]
                min_dy = float(np.min(np.diff(y)))
                u8 = np.clip(np.round(_srgb_encode(lin) * 255.0), 0.0, 255.0)
                spread = int(np.max(np.max(u8[hi_mask], axis=1) - np.min(u8[hi_mask], axis=1)))
                max_sp = 0 if s.is_bw else (22 if preset["cyan"] > 0 else 12)
                if min_dy < -8e-4 or spread > max_sp:
                    failures.append(
                        f"{s.stock_id}/{preset['id']}: min_dy={min_dy:.5f} spread>4EV={spread}(<={max_sp})"
                    )
                if preset["id"] == "neutral_direct":
                    mid_lo, mid_hi = float(np.min(u8[mid_idx])), float(np.max(u8[mid_idx]))
                    sh_sp = int(np.max(u8[sh_idx]) - np.min(u8[sh_idx]))
                    max_sh_sp = 0 if s.is_bw else 22
                    if mid_lo < 95.0 or mid_hi > 145.0 or sh_sp > max_sh_sp:
                        failures.append(
                            f"{s.stock_id}/neutral_direct: mid={u8[mid_idx].astype(int).tolist()} -2EV_sp={sh_sp}"
                        )
        for pid, active in awb_active.items():
            self.assertTrue(active, f"auto_wb preset {pid} produced only identity gains")
        self.assertEqual(failures, [], "\n".join(failures))

    def test_color_stocks_primary_secondary_and_clipped_sensor_ramps(self) -> None:
        evs = np.linspace(-4.0, 9.0, 131)
        scales = (0.18 * np.exp2(evs))[:, None]
        hi6 = evs >= 6.0
        ramps = {
            "R": np.array([1.0, 0.03, 0.03]),
            "G": np.array([0.03, 1.0, 0.03]),
            "B": np.array([0.03, 0.03, 1.0]),
            "C": np.array([0.03, 1.0, 1.0]),
            "M": np.array([1.0, 0.03, 1.0]),
            "Y": np.array([1.0, 1.0, 0.03]),
            "Clip14": np.array([1.4, 1.0, 1.1]),
        }
        ks = np.concatenate([[0.0], np.exp2(np.linspace(-8.0, 10.0, 181))])
        single_clips = {
            "k_1_1": np.stack([ks, np.ones_like(ks), np.ones_like(ks)], axis=-1),
            "1_k_1": np.stack([np.ones_like(ks), ks, np.ones_like(ks)], axis=-1),
            "1_1_k": np.stack([np.ones_like(ks), np.ones_like(ks), ks], axis=-1),
        }
        clip_blue_05 = np.stack([np.full_like(ks, 0.5), np.full_like(ks, 0.5), ks], axis=-1)
        failures: list[str] = []
        for idx, s in enumerate(self.pack["stocks"]):
            if s.is_bw:
                continue
            plut = self.pack["prints"][s.default_print]
            ext = self.pack["stock_exts"][idx]
            sp_scan = _build_scan_params(s, ext, SCAN_PRESETS[0])
            sp_c125 = _build_scan_params(s, ext, SCAN_PRESETS[3])
            for rname, base_rgb in ramps.items():
                lin = _sample_lut_tetrahedral(plut, self._stock_density(idx, scales * base_rgb[None, :]))
                y = 0.2126 * lin[:, 0] + 0.7152 * lin[:, 1] + 0.0722 * lin[:, 2]
                cum_drop = float(np.min(y - np.maximum.accumulate(y)))
                if rname == "Clip14":
                    u8 = np.clip(np.round(_srgb_encode(lin) * 255.0), 0.0, 255.0)
                    spread6 = int(np.max(np.max(u8[hi6], axis=1) - np.min(u8[hi6], axis=1)))
                    if cum_drop < -0.015 or spread6 > 25:
                        failures.append(f"{s.stock_id}/{rname}: cum_drop={cum_drop:.4f} spread>=6EV={spread6}")
                elif cum_drop < -0.025:
                    failures.append(f"{s.stock_id}/{rname}: cum_drop={cum_drop:.4f}")
            print_limit = -0.055 if s.is_reversal else -0.025
            scan_limit = -0.105 if s.is_reversal else -0.030
            for cname, rgb_in in single_clips.items():
                d = self._stock_density(idx, rgb_in)
                yp = np.dot(_sample_lut_tetrahedral(plut, d), [0.2126, 0.7152, 0.0722])
                ys = np.dot(_eval_negative_scan(d, sp_scan), [0.2126, 0.7152, 0.0722])
                cp = float(np.min(yp - np.maximum.accumulate(yp)))
                cs = float(np.min(ys - np.maximum.accumulate(ys)))
                if cp < print_limit:
                    failures.append(f"{s.stock_id}/{cname}/print: cum_drop={cp:.4f}(>={print_limit})")
                if cs < scan_limit:
                    failures.append(f"{s.stock_id}/{cname}/scan: cum_drop={cs:.4f}(>={scan_limit})")
                if cname == "1_1_k":
                    yc = np.dot(_eval_negative_scan(d, sp_c125), [0.2126, 0.7152, 0.0722])
                    cc = float(np.min(yc - np.maximum.accumulate(yc)))
                    c125_limit = -0.060 if s.is_reversal else -0.045
                    if cc < c125_limit:
                        failures.append(f"{s.stock_id}/1_1_k/scan_c125: cum_drop={cc:.4f}(>={c125_limit})")
            d05 = self._stock_density(idx, clip_blue_05)
            y05 = np.dot(_eval_negative_scan(d05, sp_scan), [0.2126, 0.7152, 0.0722])
            c05 = float(np.min(y05 - np.maximum.accumulate(y05)))
            limit05 = -0.115 if s.stock_id == "Velvia 100" else (-0.235 if s.is_reversal else -0.045)
            if c05 < limit05:
                failures.append(f"{s.stock_id}/0.5_0.5_k/scan: cum_drop={c05:.4f}(>={limit05})")
        self.assertEqual(failures, [], "\n".join(failures))


if __name__ == "__main__":
    unittest.main()
