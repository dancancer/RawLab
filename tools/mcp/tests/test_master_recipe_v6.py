from __future__ import annotations

import copy
import json
from pathlib import Path
import tempfile
import unittest

from rawlab_mcp import catalog, gui_sync, server
from rawlab_mcp.errors import AdapterError


ROOT = Path(__file__).resolve().parents[3]


class MasterRecipeV6McpTests(unittest.TestCase):
    def test_catalog_validates_13_active_v6_and_1_retired_cinestill_and_rejects_bad_analog(self) -> None:
        shared = ROOT / "Shared"
        recipes = json.loads((shared / "master-recipes.json").read_text(encoding="utf-8"))
        self.assertEqual(len(recipes), 14)
        active = [r for r in recipes if not r.get("retired")]
        retired = [r for r in recipes if r.get("retired")]
        self.assertEqual(len(active), 13)
        self.assertEqual([r["id"] for r in retired], ["cinestill_800t"])
        self.assertTrue(all(r["settingsVersion"] == 6 for r in active))
        self.assertEqual(retired[0]["settingsVersion"], 5)
        catalog.validate_master_recipes(recipes, shared=shared)

        listed = catalog.list_looks(category="master_recipe")
        self.assertEqual(listed["total_count"], 13)
        self.assertNotIn("cinestill_800t", [item["id"] for item in listed["looks"]])
        by_id = {r["id"]: r for r in active}
        for item in listed["looks"]:
            self.assertIn("recipe_overlay", item)
            expected_ov = catalog.master_recipe_overlay(by_id[item["id"]])
            self.assertEqual(item["recipe_overlay"], expected_ov)
            self.assertEqual(item["recipe_overlay"]["id"], item["id"])
            self.assertAlmostEqual(
                item["recipe_overlay"]["highlights"],
                -float(by_id[item["id"]].get("highlightsDelta", 0.0)) / 100.0,
                places=6,
            )
        found_retired = catalog.find_master_recipe("cinestill_800t")
        self.assertIsNotNone(found_retired)
        self.assertTrue(found_retired["retired"])
        self.assertTrue(catalog.is_retired_master_recipe("cinestill_800t"))
        self.assertFalse(catalog.is_retired_master_recipe("hamada_daylight_v2"))

        bad_diff = copy.deepcopy(recipes)
        bad_diff[0]["opticalDiffusion"] = {"enabled": True, "family": "black_mist", "preset": "nonexistent_preset"}
        with self.assertRaises(ValueError):
            catalog.validate_master_recipes(bad_diff, shared=shared)

        bad_diff_range = copy.deepcopy(recipes)
        bad_diff_range[0]["opticalDiffusion"] = {"enabled": True, "intensity": 9.0}
        with self.assertRaises(ValueError):
            catalog.validate_master_recipes(bad_diff_range, shared=shared)

        bad_film_stock = copy.deepcopy(recipes)
        bad_film_stock[0]["filmEmulsion"] = {"enabled": True, "stock": "unknown_film_999", "strength": 0.5}
        with self.assertRaises(ValueError):
            catalog.validate_master_recipes(bad_film_stock, shared=shared)

        bad_film_strength = copy.deepcopy(recipes)
        bad_film_strength[0]["filmEmulsion"] = {"enabled": True, "stock": "Portra 400", "strength": 1.5}
        with self.assertRaises(ValueError):
            catalog.validate_master_recipes(bad_film_strength, shared=shared)

    def test_sync_photo_edit_and_save_preset_v6_models(self) -> None:
        ov = {"id": "hamada_daylight_v2", "exposure": 0.16, "highlights": 0.42, "shadows": 0.20, "tint": 3.0}
        args = server.SyncPhotoEditArguments.model_validate({
            "photo_path": "/tmp/a.arw",
            "adjustments": {"recipe_overlay": ov, "master_recipe_settings_version": 6},
            "master_recipe_id": "hamada_daylight_v2",
            "from_original": True,
        })
        self.assertTrue(args.from_original)
        self.assertEqual(args.adjustments["recipe_overlay"], ov)

        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-v6-") as td:
            req = gui_sync._build_sync_photo_edit_request(
                data_dir=Path(td),
                photo_canonical=Path(td) / "a.arw",
                adjustments={"recipe_overlay": ov},
                is_raster=False,
                master_recipe_id="hamada_daylight_v2",
                from_original=True,
            )
            self.assertIs(req["from_original"], True)
            req_default = gui_sync._build_sync_photo_edit_request(
                data_dir=Path(td),
                photo_canonical=Path(td) / "a.arw",
                adjustments={},
                is_raster=False,
            )
            self.assertNotIn("from_original", req_default)

            # Auto-fills recipe_overlay from catalog when v6 master_recipe_id is specified without overlay
            caller_adj: dict[str, object] = {"contrast": -6.0}
            req_autofill = gui_sync._build_sync_photo_edit_request(
                data_dir=Path(td),
                photo_canonical=Path(td) / "a.arw",
                adjustments=caller_adj,
                is_raster=False,
                master_recipe_id="hamada_daylight_v2",
            )
            hamada = catalog.find_master_recipe("hamada_daylight_v2")
            assert hamada is not None
            self.assertEqual(req_autofill["adjustments"]["recipe_overlay"], catalog.master_recipe_overlay(hamada))
            self.assertNotIn("recipe_overlay", caller_adj)

            # Explicit legacy version (<6) does NOT auto-fill recipe_overlay
            req_legacy = gui_sync._build_sync_photo_edit_request(
                data_dir=Path(td),
                photo_canonical=Path(td) / "a.arw",
                adjustments={"master_recipe_settings_version": 4, "exposure": 0.1},
                is_raster=False,
                master_recipe_id="hamada_daylight_v2",
            )
            self.assertNotIn("recipe_overlay", req_legacy["adjustments"])

            # Explicit recipe_overlay=None is preserved so gui_store rejects it cleanly
            req_null_ov = gui_sync._build_sync_photo_edit_request(
                data_dir=Path(td),
                photo_canonical=Path(td) / "a.arw",
                adjustments={"recipe_overlay": None},
                is_raster=False,
                master_recipe_id="hamada_daylight_v2",
            )
            self.assertIn("recipe_overlay", req_null_ov["adjustments"])
            self.assertIsNone(req_null_ov["adjustments"]["recipe_overlay"])
            with self.assertRaises(AdapterError):
                gui_sync._build_sync_photo_edit_request(
                    data_dir=Path(td),
                    photo_canonical=Path(td) / "a.arw",
                    adjustments={},
                    is_raster=False,
                    from_original="yes",  # type: ignore[arg-type]
                )
            with self.assertRaises(AdapterError) as retired_ctx:
                gui_sync._build_sync_photo_edit_request(
                    data_dir=Path(td),
                    photo_canonical=Path(td) / "a.arw",
                    adjustments={},
                    is_raster=False,
                    master_recipe_id="cinestill_800t",
                )
            self.assertEqual(retired_ctx.exception.code, "invalid_argument")
            self.assertIn("retired", str(retired_ctx.exception).lower())

        preset_args = server.SavePresetArguments.model_validate({
            "name": "Hamada V6",
            "values": {"looks.reference": {"kind": "recipe", "id": "hamada_daylight_v2"}, "looks.strength": 1.0},
            "recipe_context": {"id": "hamada_daylight_v2", "strength": 1.0, "settings_version": 6, "recipe_overlay": ov},
        })
        self.assertEqual(preset_args.recipe_context["settings_version"], 6)

    def test_raster_relative_wb_interop_fixture_and_sync_request(self) -> None:
        fixture = json.loads(
            (ROOT / "lutools" / "tests" / "store" / "raster-relative-wb-v6-interop.json").read_text(encoding="utf-8")
        )
        expected = fixture["expected"]
        self.assertEqual(fixture["mac_mcp_and_linux_record"]["state"]["settings"]["whiteBalanceMode"], "拍摄时设置")
        self.assertEqual(fixture["canonical_record"]["settings"]["whiteBalanceMode"], "camera")
        self.assertIs(fixture["windows_record"]["Settings"]["CameraWhiteBalance"], True)

        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-raster-wb-") as td:
            req = gui_sync._build_sync_photo_edit_request(
                data_dir=Path(td),
                photo_canonical=Path(td) / "sample.jpg",
                adjustments={
                    "exposure": expected["exposure"],
                    "white_balance_mode": "relative",
                    "temperature": expected["temperature"],
                    "tint": expected["tint"],
                },
                is_raster=True,
                master_recipe_id=expected["masterRecipeID"],
            )
            self.assertTrue(req["is_raster"])
            self.assertEqual(req["adjustments"]["white_balance_mode"], "relative")
            self.assertEqual(req["adjustments"]["temperature"], expected["temperature"])
            self.assertEqual(req["adjustments"]["tint"], expected["tint"])
            self.assertEqual(req["adjustments"]["recipe_overlay"], expected["recipeOverlay"])


if __name__ == "__main__":
    unittest.main()
