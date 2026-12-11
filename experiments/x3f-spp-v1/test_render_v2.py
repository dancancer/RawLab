import importlib
import unittest
import numpy as np
from saved_settings import SavedSettings


class RenderV2Tests(unittest.TestCase):
    def renderer(self):
        try:
            return importlib.import_module("render_v2").render_scene
        except ImportError:
            self.fail("Version two rendering is not implemented")

    def models(self):
        axis = [0., 1.]
        nodes = np.stack(np.meshgrid(axis, axis, axis, indexing="ij"), -1).reshape(-1, 3)
        return ({"axis": axis, "nodes": nodes.tolist()},
                {"color_log_gain_matrix": np.eye(3).tolist(), "tone_curves": {}, "tone_order": []},
                {"weights": np.zeros((20, 3)).tolist(), "scale": .03})

    def test_exposure_uses_unclipped_scene_values_before_display_response(self):
        base, controls, fill = self.models()
        scene = np.ones((1, 1, 3))
        result = self.renderer()(scene, SavedSettings(1, 1, 0, "Sunlight", exposure=1), base, controls, fill)
        np.testing.assert_allclose(result, .83600697, atol=1e-7)

    def test_color_log_gain_mapping_is_applied_without_using_a_reference_image(self):
        base, controls, fill = self.models()
        settings = SavedSettings(1, 1, 0, "Sunlight", color_adjustment=(.5, 1, 1))
        result = self.renderer()(np.ones((1, 1, 3)), settings, base, controls, fill)
        np.testing.assert_allclose(result, [[[.61250102, .73535698, .73535698]]], atol=1e-7)

    def test_unimplemented_settings_fail_before_any_pixel_render(self):
        base, controls, fill = self.models()
        for settings in [SavedSettings(1, 1, 0, "Monochrome"),
                         SavedSettings(1, 1, 0, "Sunlight", sharpness=.5),
                         SavedSettings(1, 1, 0, "Sunlight", highlight=-2.1),
                         SavedSettings(1, 1, 0, "Sunlight", highlight=2.1),
                         SavedSettings(1, 1, 0, "Sunlight", unknown_adjustments=((13, .5),))]:
            with self.subTest(settings=settings), self.assertRaises(ValueError):
                self.renderer()(np.ones((1, 1, 3)), settings, base, controls, fill)

    def test_saved_highlight_full_spp_range_renders_for_iso200_and_iso50(self):
        shoulder = {
            "iso50_offset": 0.8,
            "base": 1.07,
            "slope": 1.5,
            "gain_base": 0.66,
            "gain_scale": 0.44,
            "floor": 0.01,
            "gamma": 0.22,
        }
        base, controls, fill = self.models()
        controls = {**controls, "tone_order": ["highlight"], "highlight_shoulder": shoulder}
        scene = np.full((2, 2, 3), 2.5, dtype=np.float32)
        neutral = self.renderer()(scene, SavedSettings(2, 2, 0, "Sunlight"), base, controls, fill, capture_iso=200.0)
        for highlight, iso in [(-2.0, 200.0), (-2.0, 50.0), (2.0, 200.0), (2.0, 50.0)]:
            out = self.renderer()(
                scene, SavedSettings(2, 2, 0, "Sunlight", highlight=highlight), base, controls, fill, capture_iso=iso
            )
            self.assertTrue(np.all(np.isfinite(out)))
            if iso == 200.0 and highlight < 0:
                self.assertTrue(np.all(out < neutral))
            elif iso == 200.0 and highlight > 0:
                self.assertTrue(np.all(out >= neutral))

    def test_cli_main_propagates_capture_iso_to_iso50_highlight_shoulder(self):
        import json
        from pathlib import Path
        import struct
        import sys
        import tempfile
        from unittest import mock
        import tifffile
        from test_saved_settings import x3f_with_props

        shoulder = {
            "iso50_offset": 0.8,
            "base": 1.07,
            "slope": 1.5,
            "gain_base": 0.66,
            "gain_scale": 0.44,
            "floor": 0.01,
            "gamma": 0.22,
        }
        base, controls, fill = self.models()
        controls = {**controls, "tone_order": ["highlight"], "highlight_shoulder": shoulder}
        model = {"base": base, "controls": controls, "fill": fill}
        render_mod = importlib.import_module("render_v2")

        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            model_path = root_path / "model.json"
            model_path.write_text(json.dumps(model))
            decoder_path = root_path / "stub_decoder.py"
            decoder_path.write_text(
                "#!/usr/bin/env python3\n"
                "import json, pathlib, sys\n"
                "import numpy as np\n"
                "block, denoise, recovery, out_dir, raw_in = sys.argv[1:6]\n"
                "raw_p = pathlib.Path(raw_in).resolve()\n"
                "out_p = pathlib.Path(out_dir); out_p.mkdir(parents=True, exist_ok=True)\n"
                "arr = np.full((2, 2, 3), 2.5, dtype='<f4')\n"
                "(out_p / f'{raw_p.stem}.f32').write_bytes(arr.tobytes())\n"
                "meta = {\n"
                "    'source_path': str(raw_p),\n"
                "    'decoder_revision': '00f9ef206a2d629bca35ceead4b3951833b85d3d',\n"
                "    'denoise_intensity': int(denoise),\n"
                "    'denoise_backend': 'cpu',\n"
                "    'highlight_recovery': False,\n"
                "    'saved_header_white_balance': 'Sunlight',\n"
                "    'source_width': 2, 'source_height': 2,\n"
                "    'width': 2, 'height': 2, 'block': int(block),\n"
                "}\n"
                "if 'emit50' in raw_p.stem:\n"
                "    meta['capture_iso'] = 50.0\n"
                "(out_p / f'{raw_p.stem}.json').write_text(json.dumps(meta))\n"
            )
            decoder_path.chmod(0o755)

            outputs = {}
            for name, iso_str in [("prop50", "50"), ("emit50", "100"), ("prop100", "100")]:
                raw_bytes = bytearray(x3f_with_props([("ISO", iso_str)], wb="Sunlight", rotation=0))
                struct.pack_into("<III", raw_bytes, 28, 2, 2, 0)
                raw_path = root_path / f"{name}.X3F"
                raw_path.write_bytes(bytes(raw_bytes))
                out_tif = root_path / f"{name}.tif"
                argv = ["render_v2.py", "--decoder", str(decoder_path), "--model", str(model_path),
                        str(raw_path), str(out_tif)]
                with mock.patch.object(sys, "argv", argv):
                    render_mod.main()
                outputs[name] = tifffile.imread(out_tif).astype(np.float64) / 65535.0

            np.testing.assert_allclose(outputs["prop50"], outputs["emit50"], atol=1e-6)
            self.assertGreater(float(np.mean(outputs["prop50"] - outputs["prop100"])), 0.04)


if __name__ == "__main__":
    unittest.main()
