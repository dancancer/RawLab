"""Open-license reflectance spectral prior (Rec.2020 / CIE u'v' -> smooth positive spectrum)."""

from __future__ import annotations

import numpy as np

from .standards import StandardTables

# Exact ITU-R BT.2020 (D65) -> CIE 1931 XYZ (Y_white = 1.0)
M_REC2020_TO_XYZ = np.array(
    [
        [0.6369580483012914, 0.14461690358620832, 0.1688809751641721],
        [0.2627002120112671, 0.6779980715188708, 0.05930171646986196],
        [0.0000000000000000, 0.028072693049087428, 1.060985057710791],
    ],
    dtype=np.float64,
)

# CIE 1976 UCS (u', v') table bounds covering the entire spectral locus
UV_MIN = 0.0
UV_MAX = 0.65
UV_GRID_N = 192


def xyz_to_uv(xyz: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    denom = xyz[..., 0] + 15.0 * xyz[..., 1] + 3.0 * xyz[..., 2]
    safe = np.where(denom > 1e-12, denom, 1.0)
    u = np.where(denom > 1e-12, 4.0 * xyz[..., 0] / safe, 0.19783001)
    v = np.where(denom > 1e-12, 9.0 * xyz[..., 1] / safe, 0.46831999)
    return u, v


def uv_to_xyz(u: np.ndarray, v: np.ndarray, y_val: float = 0.5) -> np.ndarray:
    safe_v = np.where(v > 1e-8, v, 1e-8)
    x = y_val * (9.0 * u) / (4.0 * safe_v)
    y = np.full_like(u, y_val, dtype=np.float64)
    z = y_val * (12.0 - 3.0 * u - 20.0 * v) / (4.0 * safe_v)
    return np.stack([x, y, z], axis=-1)


class ReflectancePriorTable:
    """192x192 CIE (u', v') -> normalized 81-band reflectance prior (Y_D65 = 1)."""

    def __init__(self, tables: StandardTables, grid_n: int = UV_GRID_N):
        self.tables = tables
        self.grid_n = grid_n
        # Sensor matrix A: (3, 81) such that A @ r = XYZ under D65 (Y_white = 1.0)
        self.A = (tables.cmf_xyz * tables.illum_d65[:, None]).T / 100.0  # (3, 81)
        self.d65_xyz = self.A @ np.ones(len(tables.wl), dtype=np.float64)
        self.d65_u, self.d65_v = xyz_to_uv(self.d65_xyz)
        self.table = self._build_table()

    def _build_table(self) -> np.ndarray:
        n = self.grid_n
        k = len(self.tables.wl)  # 81

        # Prior statistics from rawtoaces-training-spectra-2017 (Apache-2.0)
        specs = self.tables.training_spectra  # (190, 81)
        mu = np.mean(specs, axis=0)
        centered = specs - mu[None, :]
        cov = (centered.T @ centered) / max(len(specs) - 1, 1)
        cov_reg = cov + 0.015 * np.eye(k)
        cov_inv = np.linalg.inv(cov_reg)

        # Second-difference smoothness operator D2^T D2
        d2 = np.zeros((k - 2, k), dtype=np.float64)
        for i in range(k - 2):
            d2[i, i] = 1.0
            d2[i, i + 1] = -2.0
            d2[i, i + 2] = 1.0
        smooth_q = d2.T @ d2

        # Quadratic objective: 0.5 * r^T H r - b^T r + 0.5 * sum(alpha_n * (r * w_tail)^2)
        # Weight rawtoaces-training-spectra covariance strongly so natural pigments follow measured
        # curves, while suppressing unphysical blind-spot excesses in near-UV (380-440nm) and far-red (640-780nm).
        mu_norm = mu * (0.12 / max(float(self.A[1] @ mu), 1e-6))
        prior_q = 0.02 * cov_inv + 0.15 * smooth_q + 0.002 * np.eye(k)
        prior_target = (0.02 * cov_inv + 0.002 * np.eye(k)) @ mu_norm

        wl = self.tables.wl
        red_mask = np.clip((wl - 640.0) / 35.0, 0.0, 1.0) ** 1.5
        violet_mask = np.clip((440.0 - wl) / 35.0, 0.0, 1.0) ** 1.5

        w_xyz = 80000.0
        H = w_xyz * (self.A.T @ self.A) + prior_q
        max_tail_pen = 12.0
        L_lip = float(np.linalg.eigvalsh(H)[-1]) + max_tail_pen
        inv_L = 1.0 / L_lip

        # Build target XYZ for every (u', v') node; lower y_val for deep blue/violet (v' < 0.36)
        # so Z <= 1.0 stays physically realizable inside [0, 1] reflectance without clipping into false far-red peaks.
        coords = np.linspace(UV_MIN, UV_MAX, n, dtype=np.float64)
        uu, vv = np.meshgrid(coords, coords, indexing="xy")  # (n, n): axis 0 is v, axis 1 is u
        u_flat = uu.ravel()
        v_flat = vv.ravel()
        y_adapt = np.where(
            v_flat < 0.36,
            0.035 + (0.12 - 0.035) * np.clip((v_flat - 0.15) / 0.21, 0.0, 1.0),
            0.12,
        )
        targets = uv_to_xyz(u_flat, v_flat, y_val=1.0) * y_adapt[:, None]  # (n*n, 3)
        prior_rhs = (prior_target[None, :] / 0.12) * y_adapt[:, None]

        cool = np.clip((self.d65_u - u_flat) / 0.075, 0.0, 1.0)
        is_g = np.clip((v_flat - 0.46) / 0.055, 0.0, 1.0)
        is_b = np.clip((0.27 - v_flat) / 0.07, 0.0, 1.0)
        red_pen = (cool * (0.4 * is_g + 4.0 * is_b))[:, None] * red_mask[None, :]

        # Restrict violet tail suppression strictly to warm yellow/red hues (u' >= d65_u - 0.01)
        # so green foliage (u' < d65_u, v' = 0.50..0.57) keeps natural blue-violet balance.
        is_warm_u = np.clip((u_flat - (self.d65_u - 0.01)) / 0.05, 0.0, 1.0)
        warm_uv = np.clip((v_flat - (self.d65_v + 0.018)) / 0.06, 0.0, 1.0) * is_warm_u
        violet_pen = (4.0 * warm_uv)[:, None] * violet_mask[None, :]
        tail_pen = red_pen + violet_pen

        # Vectorized FISTA on all n*n nodes simultaneously
        B_rhs = w_xyz * (targets @ self.A) + prior_rhs  # (N, 81)
        r = np.full((n * n, k), 0.08, dtype=np.float64)
        z = r.copy()
        t_fista = 1.0
        for _ in range(550):
            grad = z @ H - B_rhs + tail_pen * z
            r_next = np.clip(z - inv_L * grad, 0.0, 1.0)
            t_next = 0.5 * (1.0 + np.sqrt(1.0 + 4.0 * t_fista * t_fista))
            z = r_next + ((t_fista - 1.0) / t_next) * (r_next - r)
            r = r_next
            t_fista = t_next

        # Normalize every spectrum so Y_D65 == 1.0 (handles arbitrary luminance scaling)
        y_vals = r @ self.A[1, :]
        safe_y = np.maximum(y_vals, 1e-6)[:, None]
        r_norm = r / safe_y
        return r_norm.reshape(n, n, k)

    def blended_uv_table(self) -> np.ndarray:
        """Return (grid_n, grid_n, 81) normalized reflectance table anchored smoothly to flat 1.0 at D65 white."""
        n = self.grid_n
        coords = np.linspace(UV_MIN, UV_MAX, n, dtype=np.float64)
        uu, vv = np.meshgrid(coords, coords, indexing="xy")
        du = uu - self.d65_u
        dv = vv - self.d65_v
        dist2 = du * du + dv * dv
        neutral_blend = np.exp(-dist2 / (0.0025**2))[..., None]
        return (1.0 - neutral_blend) * self.table + neutral_blend * 1.0

    def reconstruct_rec2020(self, rgb_rec2020: np.ndarray) -> np.ndarray:
        """Reconstruct 81-band radiance-scaled reflectance for an array (..., 3) of linear Rec.2020 RGB."""
        rgb = np.maximum(np.asarray(rgb_rec2020, dtype=np.float64), 0.0)
        flat = rgb.reshape(-1, 3)
        xyz = flat @ M_REC2020_TO_XYZ.T
        y = np.maximum(xyz[:, 1], 0.0)
        u, v = xyz_to_uv(xyz)

        # Anchor near-neutral pixels smoothly to exact flat white so gray ramp has zero residual tint
        du = u - self.d65_u
        dv = v - self.d65_v
        dist2 = du * du + dv * dv
        neutral_blend = np.exp(-dist2 / (0.0025**2))[:, None]

        # Bilinear lookup in (n, n, 81) table
        n = self.grid_n
        scale = (n - 1) / (UV_MAX - UV_MIN)
        fx = np.clip((u - UV_MIN) * scale, 0.0, n - 1.000001)
        fy = np.clip((v - UV_MIN) * scale, 0.0, n - 1.000001)
        x0 = fx.astype(np.int32)
        y0 = fy.astype(np.int32)
        x1 = np.minimum(x0 + 1, n - 1)
        y1 = np.minimum(y0 + 1, n - 1)
        tx = (fx - x0)[:, None]
        ty = (fy - y0)[:, None]

        s00 = self.table[y0, x0]
        s10 = self.table[y0, x1]
        s01 = self.table[y1, x0]
        s11 = self.table[y1, x1]
        s_uv = (1.0 - tx) * (1.0 - ty) * s00 + tx * (1.0 - ty) * s10 + (1.0 - tx) * ty * s01 + tx * ty * s11

        # Blend near D65 white toward flat unit reflectance (Y_D65 = 1.0)
        s_rel = (1.0 - neutral_blend) * s_uv + neutral_blend * 1.0
        spectra = y[:, None] * s_rel
        return spectra.reshape(*rgb.shape[:-1], len(self.tables.wl))
