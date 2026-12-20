import tempfile
import unittest
from pathlib import Path

import numpy as np

from film_data.diffusion_bake import DiffusionPresetSpec, read_roptics, write_roptics_v3
from film_data.digitize import _stitch_fragments
from film_data.pdfvec import Segment, VectorPath
from film_data.spectral_model import (
    FilmMaterialData,
    StockBakeConfig,
    _clamp_emulsion_exposure_floor,
    compute_grain_ext_from_material,
)


def _line_path(pts: list[tuple[float, float]], order: int = 0) -> VectorPath:
    arr = np.asarray(pts, dtype=np.float64)
    return VectorPath(
        stroke=True,
        fill=False,
        stroke_color=(0.0, 0.0, 0.0),
        fill_color=None,
        line_width=1.0,
        dash=(),
        subpaths=[[Segment("L", arr)]],
        order=order,
    )


class PrFnc2FixRegressionTests(unittest.TestCase):
    def test_clamp_emulsion_exposure_floor_applies_floor_and_relative_ratio(self) -> None:
        h_raw = np.array([[0.0, 0.5, 1.0], [0.0, 0.0, 0.0]], dtype=np.float64)
        clamped = _clamp_emulsion_exposure_floor(h_raw)
        self.assertAlmostEqual(float(clamped[0, 0]), 0.0015, places=9)
        self.assertAlmostEqual(float(clamped[0, 1]), 0.5, places=9)
        self.assertAlmostEqual(float(clamped[0, 2]), 1.0, places=9)
        self.assertTrue(np.allclose(clamped[1], 1.0e-4))

    def test_stitch_fragments_keeps_attachable_short_paths_non_seedable(self) -> None:
        seed = _line_path([(0.0, 0.0), (10.0, 0.0)], order=1)
        attach = _line_path([(10.0, 0.0), (12.0, 0.0)], order=2)
        orphan_attach = _line_path([(50.0, 50.0), (52.0, 50.0)], order=3)

        stitched = _stitch_fragments(
            seed_paths=[seed],
            start_order=10,
            attachable_short_paths=[attach, orphan_attach],
        )
        self.assertEqual(len(stitched), 1)
        self.assertEqual(len(stitched[0].subpaths[0]), 2)
        self.assertEqual(stitched[0].order, 10)

    def test_read_roptics_returns_typed_float_tuples(self) -> None:
        spec = DiffusionPresetSpec(
            family="BlackMist",
            preset="1/4",
            sigmas=(1.5, 4.0, 12.0, 32.0),
            weights=((0.1, 0.2, 0.3), (0.4, 0.5, 0.6), (0.7, 0.8, 0.9), (0.2, 0.3, 0.4)),
            is_free=True,
            since_major=4,
            flags=3,
        )
        with tempfile.TemporaryDirectory() as tmp:
            ropt_path = Path(tmp) / "test.roptics"
            write_roptics_v3(ropt_path, [spec])
            ver, loaded = read_roptics(ropt_path)
            self.assertEqual(ver, 3)
            self.assertEqual(len(loaded), 1)
            self.assertIsInstance(loaded[0].sigmas, tuple)
            self.assertEqual(len(loaded[0].sigmas), 4)
            self.assertTrue(all(type(v) is float for v in loaded[0].sigmas))
            self.assertTrue(all(type(v) is float for row in loaded[0].weights for v in row))

    def test_compute_grain_ext_uses_configured_blue_fallback_ratio(self) -> None:
        wl = np.linspace(380.0, 730.0, 36, dtype=np.float64)
        char_x = np.linspace(-2.0, 1.0, 11, dtype=np.float64)
        char_y = np.tile(np.linspace(0.1, 2.2, 11, dtype=np.float64)[:, None], (1, 3))
        gx = np.linspace(0.0, 3.0, 5, dtype=np.float64)
        gy = np.full(5, 0.010, dtype=np.float64)
        mat = FilmMaterialData(
            material_id="test-stock",
            product="Test",
            material_type="color_negative",
            wl=wl,
            sens=np.ones((len(wl), 3), dtype=np.float64),
            dyes=np.ones((len(wl), 3), dtype=np.float64),
            d_min=np.zeros(len(wl), dtype=np.float64),
            char_x=char_x,
            char_y=char_y,
            granularity_curves={"red": (gx, gy), "green": (gx, gy)},
        )
        cfg = StockBakeConfig(
            stock_id="TestStock",
            display_name="TestStock",
            system="C41",
            default_print="photocolor_std",
            material_id="test-stock",
            native_iso=400.0,
            grain_factor=1.0,
            blue_grain_fallback_ratio=1.5,
        )
        grain = compute_grain_ext_from_material(cfg, mat)
        ch_mul = grain["grain_ch_mul"]
        self.assertGreater(ch_mul[2], ch_mul[1])
        self.assertAlmostEqual(ch_mul[2] / ch_mul[1], 1.5, places=4)


if __name__ == "__main__":
    unittest.main()
