import json
import tempfile
import unittest
from pathlib import Path

from film_data import PROJECT_DIR
from film_data.provenance import check_engine_constants, check_project


class EngineConstantsTests(unittest.TestCase):
    def test_committed_engine_constants_present_and_valid(self):
        path = PROJECT_DIR / "engine_constants.json"
        self.assertTrue(path.is_file(), f"Missing {path}")
        self.assertEqual(check_engine_constants(path), [])
        self.assertEqual(check_project(PROJECT_DIR), [])

    def test_placeholder_requires_todo_tag_and_forbids_banned_sources(self):
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "engine_constants.json"
            bad.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "constants": [
                            {
                                "id": "test_const",
                                "location": "lutools/src/analog/analog_engine.h",
                                "classification": "placeholder",
                                "provenance": "copied from fispec calibration",
                                "value": 1.0,
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )
            errors = check_engine_constants(bad)
            self.assertTrue(any("forbidden source" in e for e in errors), errors)
            self.assertTrue(any("TODO(A" in e for e in errors), errors)

    def test_committed_constants_sync_with_analog_header(self):
        repo_root = PROJECT_DIR.parents[1]
        analog_h = (repo_root / "lutools/src/analog/analog_engine.h").read_text(encoding="utf-8")
        data = json.loads((PROJECT_DIR / "engine_constants.json").read_text(encoding="utf-8"))
        by_id = {c["id"]: c for c in data["constants"]}
        self.assertIn("luma_weights_rec709", by_id)
        self.assertIn("halation_psf_neutral_placeholders", by_id)
        self.assertIn("kHalationRedSigmas", analog_h)
        self.assertIn("diffusionSigmaFactor", analog_h)
        for cid in (
            "diffusion_clip_start",
            "diffusion_sigma_factor",
            "diffusion_scatter_knees",
            "grain_neutral_iso_ref",
            "a3_negative_scan_spectral_cineon",
            "a2_emulsion_halation_mm",
            "a2_mtf_and_dir_spatial",
            "a2_raw_shooting_wb_metamerism",
            "a2_uv_chromaticity_and_print_lut",
        ):
            self.assertEqual(by_id[cid]["classification"], "calibrated")
        self.assertEqual(by_id["a3_negative_scan_spectral_cineon"]["value"]["nominal_rgb_nm"], [650.0, 545.0, 450.0])
        self.assertEqual(by_id["a3_negative_scan_spectral_cineon"]["value"]["d_print_span"], 2.40)
        self.assertEqual(by_id["a2_emulsion_halation_mm"]["value"]["unified_spatial_canvas_px"], 2048)
        self.assertEqual(by_id["a2_emulsion_halation_mm"]["value"]["sigma_mm_35mm"], [0.053333, 0.151111, 0.388889])
        self.assertEqual(by_id["a2_raw_shooting_wb_metamerism"]["value"]["default_scene_illuminant"], "white_balanced")
        self.assertNotIn("tint_coupling_rgb", by_id["a2_raw_shooting_wb_metamerism"]["value"])
        self.assertAlmostEqual(by_id["a2_uv_chromaticity_and_print_lut"]["value"]["external_uv_dark_toe_rel_floor"], 0.0015, places=6)
        self.assertIn("kUnifiedSpatialCanvasPx = 2048", analog_h)
        self.assertIn("kFilmPackFlagPrintLut65", analog_h)
        self.assertIn("0.94f", analog_h)
        self.assertIn("0.36f", analog_h)
        self.assertEqual(by_id["diffusion_clip_start"]["value"], 0.94)
        self.assertEqual(by_id["diffusion_scatter_knees"]["value"]["luma_gain"], 0.84)
        self.assertEqual(by_id["grain_neutral_iso_ref"]["value"]["grains_per_35mm_short"], 1380.0)


if __name__ == "__main__":
    unittest.main()
