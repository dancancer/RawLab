"""Direct unit tests for C1 monotonic tone curves and midgray-anchored LUT projection."""

from __future__ import annotations

import unittest

import numpy as np

from film_data.calibration_tables import BW_CALIBRATION, CNEG_CALIBRATION, REVERSAL_CALIBRATION
from film_data.spectral_model import TONE_LOG_H_KNOTS, TONE_LOG_H_KNOTS_13
from film_data.tone_monotonicity import enforce_monotonic_lut3d, eval_monotonic_tone_curve


class ToneMonotonicityTests(unittest.TestCase):
    def test_all_calibrated_tone_curves_are_strictly_increasing_and_c1(self) -> None:
        xs = np.linspace(-4.5, 4.5, 90001)
        dx = float(xs[1] - xs[0])
        failures: list[str] = []
        groups = (
            (CNEG_CALIBRATION, False),
            (REVERSAL_CALIBRATION, False),
            (BW_CALIBRATION, True),
        )
        for group, is_bw in groups:
            for sid, cal in group.items():
                knots_raw = cal.get("tone_knots_lh")
                if knots_raw is None:
                    continue
                knots = np.asarray(knots_raw, dtype=np.float64)
                knot_x = TONE_LOG_H_KNOTS_13 if knots.shape[-1] == len(TONE_LOG_H_KNOTS_13) else TONE_LOG_H_KNOTS
                m_lh = cal.get("log_h_matrix")
                row_sums = np.sum(np.asarray(m_lh, dtype=np.float64), axis=1) if m_lh is not None else np.ones(3)
                ch_off = np.asarray(cal.get("channel_offset") or (0.0, 0.0, 0.0), dtype=np.float64)
                channels = (
                    [(0, knots, 1.0, 0.0)]
                    if (is_bw or knots.ndim == 1)
                    else [(ch, knots[ch], float(row_sums[ch]), float(ch_off[ch])) for ch in range(3)]
                )
                for ch, kn, rs, co in channels:
                    ys = eval_monotonic_tone_curve(xs, knot_x, kn, row_sum=rs, ch_offset=co)
                    d1 = np.diff(ys) / dx
                    min_d1 = float(np.min(d1))
                    max_jump = float(np.max(np.abs(np.diff(d1))))
                    if min_d1 <= 0.0005 or max_jump >= 0.0065:
                        failures.append(f"{sid}/ch{ch}: min_d1={min_d1:.6f} max_jump={max_jump:.6f}")
        self.assertEqual(failures, [], "\n".join(failures))

    def test_enforce_monotonic_lut3d_anchors_midgray_without_toe_smear(self) -> None:
        n = 33
        grid = np.linspace(0.0, 1.0, n, dtype=np.float64)
        bb, gg, rr = np.meshgrid(grid, grid, grid, indexing="ij")
        lut = np.stack([rr, gg, bb], axis=-1)
        # Inject deep-toe off-diagonal boundary spike at idx=0..2 (must not smear past idx=2).
        lut[6, :3, 6, 1] = 0.29
        fixed = enforce_monotonic_lut3d(lut)
        # Midgray-anchored normal voxels remain exact.
        self.assertAlmostEqual(float(fixed[6, 6, 6, 1]), float(lut[6, 6, 6, 1]), places=12)
        self.assertAlmostEqual(float(fixed[6, 3, 6, 1]), float(lut[6, 3, 6, 1]), places=12)
        # Spike is clamped downward to stay <= idx=3 instead of smearing upward into idx=6.
        self.assertLessEqual(float(fixed[6, 0, 6, 1]), float(fixed[6, 3, 6, 1]))
        # Full axial and main-diagonal monotonicity hold.
        diag = np.array([fixed[k, k, k] for k in range(n)])
        self.assertGreaterEqual(float(np.min(np.diff(diag, axis=0))), 0.0)
        self.assertGreaterEqual(float(np.min(np.diff(fixed[..., 0], axis=2))), 0.0)
        self.assertGreaterEqual(float(np.min(np.diff(fixed[..., 1], axis=1))), 0.0)
        self.assertGreaterEqual(float(np.min(np.diff(fixed[..., 2], axis=0))), 0.0)

        # High-side dip at idx=30..32 does not smear downward into idx=20..29.
        lut_hi = lut.copy()
        lut_hi[20, 30:, 20, 1] = 0.40
        fixed_hi = enforce_monotonic_lut3d(lut_hi)
        self.assertAlmostEqual(float(fixed_hi[20, 20, 20, 1]), float(lut_hi[20, 20, 20, 1]), places=12)
        self.assertAlmostEqual(float(fixed_hi[20, 29, 20, 1]), float(lut_hi[20, 29, 20, 1]), places=12)
        self.assertGreaterEqual(float(fixed_hi[20, 30, 20, 1]), float(fixed_hi[20, 29, 20, 1]))

        # Off-diagonal perturbations on the anchor=13 plane never overwrite main diagonal.
        for pos, val in (((11, 11, 13, 0), 0.05), ((15, 15, 13, 0), 0.95)):
            lut_ap = lut.copy()
            lut_ap[pos] = val
            fixed_ap = enforce_monotonic_lut3d(lut_ap)
            diag_ap = np.array([fixed_ap[k, k, k] for k in range(n)])
            self.assertGreaterEqual(float(np.min(np.diff(diag_ap, axis=0))), 0.0)
            self.assertGreaterEqual(float(np.min(np.diff(fixed_ap[..., 0], axis=2))), 0.0)
            self.assertGreaterEqual(float(np.min(np.diff(fixed_ap[..., 1], axis=1))), 0.0)
            self.assertGreaterEqual(float(np.min(np.diff(fixed_ap[..., 2], axis=0))), 0.0)

        # Achromatic B&W projection preserves exact RGB equality and monotonicity on all axes.
        bw_in = np.repeat((0.5 * rr + 0.3 * gg + 0.2 * bb)[..., None], 3, axis=-1)
        bw_in[0, :3, 0, :] = 0.45
        bw_out = enforce_monotonic_lut3d(bw_in, achromatic=True)
        self.assertEqual(float(np.max(np.max(bw_out, axis=-1) - np.min(bw_out, axis=-1))), 0.0)
        self.assertAlmostEqual(float(bw_out[13, 13, 13, 0]), float(bw_in[13, 13, 13, 0]), places=12)
        for axis in (0, 1, 2):
            self.assertGreaterEqual(float(np.min(np.diff(bw_out[..., 0], axis=axis))), 0.0)


if __name__ == "__main__":
    unittest.main()
