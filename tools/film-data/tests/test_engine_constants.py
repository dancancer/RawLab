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
        for cid in ("diffusion_clip_start", "diffusion_sigma_factor", "diffusion_scatter_knees"):
            self.assertEqual(by_id[cid]["classification"], "calibrated")


if __name__ == "__main__":
    unittest.main()
