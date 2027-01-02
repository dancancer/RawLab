import argparse
import base64
import copy
import json
import pathlib
import struct
import subprocess
import tempfile
import unittest
import zlib


ROOT = pathlib.Path(__file__).resolve().parents[1]
SCHEMA_PATH = ROOT / "docs" / "edit-json-v4.schema.json"
EXAMPLE_PATH = ROOT / "examples" / "edit-recipes" / "complete-v4.json"
try:
    import jsonschema
except ImportError:  # pragma: no cover - exercised by environments without the optional module
    jsonschema = None


class EditRecipeSchema(unittest.TestCase):
    def test_channel_curves_and_vignetting_schema_round_trip(self):
        channel = {"mode": "custom", "points": [[0, 0], [.5, .65], [1, 1]]}
        for version in (5, 7, 15):
            with self.subTest(version=version):
                document = self.hdr_v14() if version == 15 else self.base()
                document["schema_version"] = version
                document["processing"] = {"family": "rawlab_hdr" if version == 15 else "rawlab",
                                          "version": 8 if version == 15 else 1, "quality": "standard"}
                if version == 7:
                    document["x3f_mode"] = "normal-v1"
                curve = {"mode": "legacy", "points": [], "channels": {"red": channel}}
                document["edits"]["tone"] = {"curve": curve}
                if version == 15:
                    document["input"]["camera_development"] = {"lens_vignetting": True, "lens_profile": "camera/lens"}
                else:
                    document["edits"]["lens_correction"] = {"vignetting": True}
                normalized = self.normalize(document)
                self.assertEqual(normalized["edits"]["tone"]["curve"]["channels"]["red"], channel)
                self.assertEqual(normalized["edits"]["tone"]["curve"]["channels"]["green"], {"mode": "legacy", "points": []})
                self.assertEqual(self.normalize(normalized), normalized)
                schema = json.loads((ROOT / f"docs/edit-json-v{version}.schema.json").read_text())
                if jsonschema:
                    jsonschema.Draft202012Validator.check_schema(schema)
                    validator = jsonschema.Draft202012Validator(schema)
                    validator.validate(document)
                    validator.validate(normalized)
                for channels in (None, {"yellow": channel}, {"red": None}, {"red": {**channel, "channels": {}}}):
                    invalid = copy.deepcopy(document)
                    invalid["edits"]["tone"]["curve"]["channels"] = channels
                    self.reject(invalid, "curve")
                    if jsonschema:
                        self.assertFalse(validator.is_valid(invalid))
                if version == 15:
                    document["schema_version"] = 14
                    document["processing"]["version"] = 7
                    self.reject(document, "schema_version 15")

    def test_vignetting_preserves_legacy_shapes_and_raster_rejection(self):
        for version in (4, 5):
            document = self.base()
            document["schema_version"] = version
            if version == 5:
                document["processing"] = {"family": "rawlab", "version": 1, "quality": "standard"}
            self.assertNotIn("vignetting", self.normalize(document)["edits"]["lens_correction"])
            document["edits"]["lens_correction"] = {"vignetting": True}
            if jsonschema:
                schema = json.loads((ROOT / f"docs/edit-json-v{version}.schema.json").read_text())
                jsonschema.Draft202012Validator(schema).validate(self.normalize(document))
            document["input"]["type"] = "raster"
            document["edits"]["exposure"]["mode"] = "sensor"
            self.reject(document, "lens correction")
            if jsonschema:
                schema = json.loads((ROOT / f"docs/edit-json-v{version}.schema.json").read_text())
                self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(document))
        document = self.hdr_v14()
        document["input"]["camera_development"] = {"lens_vignetting": True, "lens_profile": "camera/lens"}
        normalized = self.normalize(document)
        self.assertTrue(normalized["input"]["camera_development"]["lens_vignetting"])
        if jsonschema:
            schema = json.loads((ROOT / "docs/edit-json-v14.schema.json").read_text())
            jsonschema.Draft202012Validator(schema).validate(normalized)

    def hdr_v14(self):
        return {
            "schema_version": 14,
            "processing": {"family": "rawlab_hdr", "version": 7, "quality": "standard"},
            "input": {"path": "photo.ARW", "type": "raw"},
            "edits": {"exposure": {"ev": .5}, "white_balance": {"mode": "relative"}},
            "output": {"path": "out.jpg", "format": "hdr_jpeg", "base_color": "srgb"},
        }

    def test_v14_hdr_inputs_outputs_and_round_trip(self):
        for source in ("raw", "proraw", "hdr_raster"):
            for output in ("hdr_jpeg", "jpeg", "png", "dng"):
                with self.subTest(source=source, output=output):
                    document = self.hdr_v14()
                    document["input"]["type"] = source
                    document["output"]["format"] = output
                    if output != "hdr_jpeg":
                        del document["output"]["base_color"]
                    normalized = self.normalize(document)
                    self.assertEqual(normalized["input"]["type"], source)
                    self.assertEqual(normalized["output"]["format"], output)
                    self.assertEqual(self.normalize(normalized), normalized)
                    if jsonschema:
                        schema = json.loads((ROOT / "docs/edit-json-v14.schema.json").read_text())
                        jsonschema.Draft202012Validator.check_schema(schema)
                        validator = jsonschema.Draft202012Validator(schema)
                        validator.validate(document)
                        validator.validate(normalized)

    def test_v14_camera_development_retains_mac_semantics(self):
        document = self.hdr_v14()
        camera = {
            "version": 1, "white_balance_mode": "temperature", "temperature": 5300, "tint": 12,
            "exposure_reference": "sensor", "fbdd_level": 2, "lens_distortion": True,
            "lens_tca": True, "lens_auto_crop": False, "lens_profile": "camera/lens",
            "camera_profile": {"path": "profiles/camera.dcp", "sha256": "a" * 64},
        }
        document["input"]["camera_development"] = camera
        normalized = self.normalize(document)
        self.assertEqual(normalized["input"]["camera_development"], camera)
        self.assertEqual(self.normalize(normalized), normalized)
        if jsonschema:
            validator = jsonschema.Draft202012Validator(json.loads((ROOT / "docs/edit-json-v14.schema.json").read_text()))
            validator.validate(normalized)
        invalid_fields = (("white_balance_mode", "camera"), ("temperature", 1999), ("tint", 151),
                          ("fbdd_level", 3), ("exposure_reference", "preview"), ("future", 1),
                          ("camera_profile", {"path": "camera.dcp", "sha256": "A" * 64}))
        for field, value in invalid_fields:
            invalid = copy.deepcopy(document)
            invalid["input"]["camera_development"][field] = value
            self.reject(invalid, field)
            if jsonschema:
                self.assertFalse(validator.is_valid(invalid))
        document["input"]["camera_development"] = {"white_balance_mode": "as_shot", "temperature": 5300}
        self.reject(document, "temperature")
        document["input"]["camera_development"] = {"lens_profile": "camera/lens"}
        self.reject(document, "lens_profile")
        for source in ("proraw", "hdr_raster"):
            document["input"]["type"] = source
            document["input"]["camera_development"] = {}
            self.reject(document, "camera_development")

    def test_v14_v15_lens_profile_multiline_catalog_id(self):
        catalog = "RawLab\nTest 24mm f/2.8\nRawLab Test\n1.000000"
        for version, processing in ((14, 7), (15, 8)):
            with self.subTest(version=version):
                document = self.hdr_v14()
                document["schema_version"] = version
                document["processing"]["version"] = processing
                document["input"]["camera_development"] = {"lens_distortion": True, "lens_profile": catalog}
                normalized = self.normalize(document)
                self.assertEqual(normalized["input"]["camera_development"]["lens_profile"], catalog)
                if jsonschema:
                    validator = jsonschema.Draft202012Validator(
                        json.loads((ROOT / f"docs/edit-json-v{version}.schema.json").read_text()))
                    validator.validate(document)
                    validator.validate(normalized)
                for broken in ("a\rb", "a\u0001b"):
                    invalid = copy.deepcopy(document)
                    invalid["input"]["camera_development"]["lens_profile"] = broken
                    self.reject(invalid, "lens_profile")
                    if jsonschema:
                        self.assertFalse(validator.is_valid(invalid))

    def test_old_hdr_schemas_reject_v14_extensions(self):
        for version, processing in ((6, 1), (8, 2), (9, 3), (10, 4), (11, 5), (12, 6), (13, 7)):
            for source in ("raw", "proraw"):
                document = self.hdr_v14()
                document.update(schema_version=version)
                document["processing"]["version"] = processing
                document["input"]["type"] = source
                self.reject(document, "input.type")
            for output in ("jpeg", "png", "dng"):
                document["input"]["type"] = "hdr_raster"
                document["output"]["format"] = output
                self.reject(document, "output.format")

    def test_v7_x3f_identity(self):
        schema = json.loads((ROOT / "docs/edit-json-v7.schema.json").read_text())
        document = json.loads((ROOT / "examples/edit-recipes/x3f-v7.json").read_text())
        for mode in ("normal-v1", "legacy"):
            document["x3f_mode"] = mode
            normalized = self.normalize(document)
            self.assertEqual(normalized["x3f_mode"], mode)
            if jsonschema:
                jsonschema.Draft202012Validator.check_schema(schema)
                jsonschema.Draft202012Validator(schema).validate(normalized)
        for mode in (None, 1, "future"):
            invalid = copy.deepcopy(document)
            invalid["x3f_mode"] = mode
            self.reject(invalid, "x3f_mode")
        del document["x3f_mode"]
        self.reject(document, "x3f_mode")
        document["x3f_mode"] = "normal-v1"
        document["input"]["type"] = "raster"
        self.reject(document, "X3F raw input")
        document["input"]["type"] = "raw"
        document["schema_version"] = 5
        self.reject(document, "x3f_mode")

    def test_v6_hdr_schema_and_strict_groups(self):
        schema=json.loads((ROOT / "docs/edit-json-v6.schema.json").read_text())
        document=json.loads((ROOT / "examples/edit-recipes/hdr-v6.json").read_text())
        capabilities=subprocess.run([str(CLI),"--capabilities","--json"],capture_output=True,text=True,encoding="utf-8",errors="replace",check=True)
        if 6 not in json.loads(capabilities.stdout)["result"]["recipe_versions"]:
            self.skipTest("CLI runtime has no HDR v6 capability")
        normalized=self.normalize(document)
        if jsonschema:
            jsonschema.Draft202012Validator.check_schema(schema)
            jsonschema.Draft202012Validator(schema).validate(document)
            jsonschema.Draft202012Validator(schema).validate(normalized)
        for group in ("look","hsl","detail","effects","denoise","lens_correction","color_grading"):
            invalid=copy.deepcopy(document)
            invalid["edits"][group]={}
            self.reject(invalid,"edits."+group)
            if jsonschema:
                self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(invalid))
        for field,value in (("relative_temperature",1999),("relative_tint",151),("temperature_kelvin",6500)):
            invalid=copy.deepcopy(document)
            invalid["edits"]["white_balance"][field]=value
            self.reject(invalid,field)
            if jsonschema:
                self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(invalid))

    def test_v8_hdr_tone_schema(self):
        schema = json.loads((ROOT / "docs/edit-json-v8.schema.json").read_text())
        document = json.loads((ROOT / "examples/edit-recipes/hdr-v8.json").read_text())
        normalized = self.normalize(document)
        self.assertEqual(normalized["processing"]["version"], 2)
        self.assertEqual(normalized["edits"]["tone"]["curve"], document["edits"]["tone"]["curve"])
        self.assertEqual(self.normalize(normalized), normalized)
        if jsonschema:
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(document)
            validator.validate(normalized)
        for field, value in (("black_point", -1.01), ("s_curve", 0.25), ("curve", {"mode": "legacy", "points": [[0, 0]]})):
            invalid = copy.deepcopy(document)
            invalid["edits"]["tone"][field] = value
            self.reject(invalid, field)
            if jsonschema:
                self.assertFalse(validator.is_valid(invalid))
        document["processing"]["version"] = 1
        self.reject(document, "processing.version")
        if jsonschema:
            self.assertFalse(validator.is_valid(document))

    def test_v9_hdr_color_schema(self):
        schema = json.loads((ROOT / "docs/edit-json-v9.schema.json").read_text())
        document = json.loads((ROOT / "examples/edit-recipes/hdr-v9.json").read_text())
        normalized = self.normalize(document)
        self.assertEqual(normalized["processing"]["version"], 3)
        self.assertAlmostEqual(normalized["edits"]["color"]["vibrance"], 0.35)
        self.assertEqual(normalized["edits"]["hsl"], document["edits"]["hsl"])
        self.assertEqual(normalized["edits"]["color_grading"]["shadows"], {"hue": 210, "saturation": 12})
        self.assertEqual(self.normalize(normalized), normalized)
        if jsonschema:
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(document)
            validator.validate(normalized)
        for group, field, value in (("color", "vibrance", 1.1), ("hsl", "hue", [0]),
                                    ("color_grading", "shadows", {"hue": 360, "saturation": 0})):
            invalid = copy.deepcopy(document)
            invalid["edits"][group][field] = value
            self.reject(invalid, f"edits.{group}.{field}")
            if jsonschema:
                self.assertFalse(validator.is_valid(invalid))

    def test_v10_hdr_rendition_schema(self):
        schema = json.loads((ROOT / "docs/edit-json-v10.schema.json").read_text())
        document = json.loads((ROOT / "examples/edit-recipes/hdr-v10.json").read_text())
        normalized = self.normalize(document)
        self.assertEqual(normalized["processing"]["version"], 4)
        for field, value in document["edits"]["rendition"].items():
            self.assertAlmostEqual(normalized["edits"]["rendition"][field], value)
        self.assertEqual(self.normalize(normalized), normalized)
        if jsonschema:
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(document)
            validator.validate(normalized)
        for field, value in (("peak_limit_ev", -0.1), ("sdr_exposure_ev", 4.1),
                             ("sdr_contrast", 1.1), ("sdr_saturation", "0"), ("screen_headroom", 4)):
            invalid = copy.deepcopy(document)
            invalid["edits"]["rendition"][field] = value
            self.reject(invalid, f"edits.rendition.{field}")
            if jsonschema:
                self.assertFalse(validator.is_valid(invalid))
        del document["edits"]["rendition"]
        self.assertTrue(all(value == 0 for value in self.normalize(document)["edits"]["rendition"].values()))

    def test_v11_hdr_effects_schema(self):
        schema = json.loads((ROOT / "docs/edit-json-v11.schema.json").read_text())
        document = json.loads((ROOT / "examples/edit-recipes/hdr-v11.json").read_text())
        normalized = self.normalize(document)
        self.assertEqual(normalized["processing"]["version"], 5)
        self.assertEqual(normalized["edits"]["effects"]["vignette_amount"], -60)
        self.assertEqual(normalized["edits"]["effects"]["grain_amount"], 55)
        self.assertEqual(self.normalize(normalized), normalized)
        if jsonschema:
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(document)
            validator.validate(normalized)
        for field, value in (("vignette_amount", -101), ("grain_amount", -1), ("dehaze", .1)):
            invalid = copy.deepcopy(document)
            invalid["edits"]["effects"][field] = value
            self.reject(invalid, f"edits.effects.{field}")
            if jsonschema:
                self.assertFalse(validator.is_valid(invalid))

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="rawlab-edit-v4-schema-")
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name)
        self.recipe = self.root / "edit.json"

    def run_cli(self, document):
        self.recipe.write_text(json.dumps(document, ensure_ascii=False), encoding="utf-8")
        return subprocess.run(
            [str(CLI), "--recipe", str(self.recipe), "--print-recipe", "--json"],
            cwd=self.root,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=120,
        )

    def normalize(self, document):
        process = self.run_cli(document)
        try:
            envelope = json.loads(process.stdout)
        except json.JSONDecodeError as failure:
            self.fail(f"stdout must be one JSON object: {process.stdout!r}; stderr={process.stderr!r}; {failure}")
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(set(envelope), {"protocol_version", "command", "ok", "result", "error"})
        self.assertEqual(envelope["protocol_version"], 1)
        self.assertEqual(envelope["command"], "validate_recipe")
        self.assertTrue(envelope["ok"], envelope)
        self.assertIsNone(envelope["error"])
        return envelope["result"]

    def reject(self, document, field):
        process = self.run_cli(document)
        self.assertNotEqual(process.returncode, 0, process.stderr)
        envelope = json.loads(process.stdout)
        self.assertFalse(envelope["ok"])
        self.assertEqual(envelope["error"]["code"], "invalid_recipe")
        self.assertIsNone(envelope["error"]["status"])
        self.assertIn(field, envelope["error"]["message"])

    def test_v5_tone_controls(self):
        schema = json.loads((ROOT / "docs" / "edit-json-v5.schema.json").read_text())
        document = self.full()
        document["schema_version"] = 5
        document["processing"] = {"family": "rawlab", "version": 2, "quality": "standard"}
        document["edits"]["tone"].update(black_point=.25, white_point=-.5)
        document["edits"]["color"] = {"vibrance": .75}
        normalized = self.normalize(document)
        for group, field, expected in (("tone", "black_point", .25), ("tone", "white_point", -.5), ("color", "vibrance", .75)):
            self.assertEqual(normalized["edits"][group][field], expected)
            for value in (-1.01, 1.01, True, "0", None):
                invalid = copy.deepcopy(document)
                invalid["edits"][group][field] = value
                self.reject(invalid, f"edits.{group}.{field}")
                if jsonschema:
                    self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(invalid))
        if jsonschema:
            jsonschema.Draft202012Validator(schema).validate(document)
            jsonschema.Draft202012Validator(schema).validate(normalized)
        invalid = copy.deepcopy(document)
        invalid["edits"]["color"]["unknown"] = 0
        self.reject(invalid, "edits.color.unknown")
        document["schema_version"] = 4
        del document["processing"]
        self.reject(document, "edits.color")
        del document["edits"]["color"]
        self.reject(document, "edits.tone.black_point")

    def test_v5_atmosphere(self):
        schema = json.loads((ROOT / "docs" / "edit-json-v5.schema.json").read_text())
        document = self.full()
        document["schema_version"] = 5
        document["processing"] = {"family": "rawlab", "version": 2, "quality": "standard"}
        document["edits"]["effects"].update(clarity=.625, dehaze=-.375)
        normalized = self.normalize(document)
        for field, expected in (("clarity", .625), ("dehaze", -.375)):
            self.assertEqual(normalized["edits"]["effects"][field], expected)
            for value in (-1.01, 1.01, True, "0", None):
                invalid = copy.deepcopy(document)
                invalid["edits"]["effects"][field] = value
                self.reject(invalid, f"edits.effects.{field}")
                if jsonschema:
                    self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(invalid))
        if jsonschema:
            jsonschema.Draft202012Validator(schema).validate(document)
            jsonschema.Draft202012Validator(schema).validate(normalized)
        document["edits"]["effects"].update(clarity=0, dehaze=0)
        normalized = self.normalize(document)
        self.assertNotIn("clarity", normalized["edits"]["effects"])
        self.assertNotIn("dehaze", normalized["edits"]["effects"])
        document["schema_version"] = 4
        del document["processing"]
        self.reject(document, "edits.effects.clarity")

    def test_v5_color_grading(self):
        schema = json.loads((ROOT / "docs" / "edit-json-v5.schema.json").read_text())
        document = self.full()
        document.update(schema_version=5, processing={"family": "rawlab", "version": 2, "quality": "standard"})
        document["edits"]["color_grading"] = {
            "shadows": {"hue": 220, "saturation": 75},
            "midtones": {"hue": 110, "saturation": 0},
            "highlights": {"hue": 35.25, "saturation": 16.5},
        }
        normalized = self.normalize(document)
        self.assertEqual(normalized["edits"]["color_grading"], document["edits"]["color_grading"])
        if jsonschema:
            jsonschema.Draft202012Validator(schema).validate(document)
            jsonschema.Draft202012Validator(schema).validate(normalized)
        for zone in ("shadows", "midtones", "highlights"):
            for field, bad_values in (("hue", (-.000001, 360, True, "0", None)),
                                      ("saturation", (-.000001, 100.000001, True, "0", None))):
                for value in bad_values:
                    invalid = copy.deepcopy(document)
                    invalid["edits"]["color_grading"][zone][field] = value
                    self.reject(invalid, f"edits.color_grading.{zone}.{field}")
                    if jsonschema:
                        self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(invalid))
                missing = copy.deepcopy(document)
                del missing["edits"]["color_grading"][zone][field]
                self.reject(missing, f"edits.color_grading.{zone}.{field}")
                if jsonschema:
                    self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(missing))
        document["schema_version"] = 4
        del document["processing"]
        self.reject(document, "edits.color_grading")

    def test_v5_tone_curve(self):
        schema = json.loads((ROOT / "docs" / "edit-json-v5.schema.json").read_text())
        document = self.full()
        document.update(schema_version=5, processing={"family": "rawlab", "version": 2, "quality": "standard"})
        document["edits"]["tone"].update(s_curve=0, curve={"mode": "custom", "points": [[0, 0], [.25, .12], [.75, .88], [1, 1]]})
        normalized = self.normalize(document)
        self.assertEqual(normalized["edits"]["tone"]["curve"], document["edits"]["tone"]["curve"])
        if jsonschema:
            jsonschema.Draft202012Validator(schema).validate(normalized)
        for curve in (
            {"mode": "future", "points": []}, {"mode": "custom", "points": [[0, 0]]},
            {"mode": "custom", "points": [[0, 0], [True, 1]]},
            {"mode": "custom", "points": [[0, 0], [1, 1, 1]]},
            {"mode": "custom", "points": [[0, 0], [1.000001, 1]]},
            {"mode": "legacy", "points": [[0, 0], [1, 1]]},
            {"mode": "custom", "points": [[0, 0], [1, 1]], "channel": "red"},
        ):
            invalid = copy.deepcopy(document)
            invalid["edits"]["tone"]["curve"] = curve
            self.reject(invalid, "edits.tone.curve")
            if jsonschema:
                self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(invalid))
        for points in ([[0, .1], [1, 1]], [[0, 0], [.5, .7], [.5, .9], [1, 1]],
                       [[0, 0], [.5, .7], [.7, .5], [1, 1]]):
            invalid = copy.deepcopy(document)
            invalid["edits"]["tone"]["curve"]["points"] = points
            self.reject(invalid, "edits.tone.curve")
        invalid = copy.deepcopy(document)
        invalid["edits"]["tone"]["s_curve"] = .1
        self.reject(invalid, "s_curve")
        if jsonschema:
            self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(invalid))
        document["schema_version"] = 4
        del document["processing"]
        self.reject(document, "edits.tone.curve")

    def test_processing_identity(self):
        schema = json.loads((ROOT / "docs" / "edit-json-v5.schema.json").read_text())
        document = self.full()
        document["schema_version"] = 5
        for version in (1, 2, 3, 4, 5):
            document["processing"] = {"family": "rawlab", "version": version, "quality": "standard"}
            normalized = self.normalize(document)
            self.assertEqual(normalized["processing"], document["processing"])
            self.assertEqual(normalized["schema_version"], 5)
            if jsonschema:
                jsonschema.Draft202012Validator(schema).validate(normalized)
        output = self.root / "protected.png"
        output.write_bytes(b"existing output")
        document["output"]["path"] = str(output)
        for identity in (
            None, {}, {"family": "other", "version": 1, "quality": "standard"},
            {"family": "rawlab", "version": 0, "quality": "standard"},
            {"family": "rawlab", "version": 6, "quality": "standard"},
            {"family": "rawlab", "version": 99, "quality": "standard"},
            {"family": "rawlab", "version": True, "quality": "standard"},
            {"family": "rawlab", "version": 1, "quality": "fast"},
            {"family": "rawlab", "version": 1},
            {"family": "rawlab", "version": 1, "quality": "standard", "extra": 0},
        ):
            document["processing"] = identity
            self.reject(document, "processing")
            if jsonschema:
                self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(document))
            process = subprocess.run([str(CLI), "--recipe", str(self.recipe), "--json"],
                                     capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
            self.assertNotEqual(process.returncode, 0)
            self.assertEqual(json.loads(process.stdout)["error"]["code"], "invalid_recipe")
            self.assertEqual(output.read_bytes(), b"existing output")
        del document["processing"]
        self.reject(document, "processing")
        for version in range(1, 5):
            old = self.base()
            old["schema_version"] = version
            self.assertNotIn("processing", self.normalize(old))
            old["processing"] = {"family": "rawlab", "version": 1, "quality": "standard"}
            self.reject(old, "processing")

    @staticmethod
    def base():
        return {
            "schema_version": 4,
            "input": {"path": "photo.DNG"},
            "edits": {"exposure": {"mode": "scene"}},
            "output": {"path": "edited.png", "format": "png"},
        }

    @staticmethod
    def full():
        document = EditRecipeSchema.base()
        document["edits"]["exposure"] = {"mode": "scene", "ev": -2.5, "brightness": 1.25}
        document["edits"].update({
            "white_balance": {"mode": "temperature", "temperature_kelvin": 4200.5, "tint": -18.5},
            "look": {"path": "looks/test.cube", "strength": 1.25},
            "geometry": {
                "crop": {"x": 0.125, "y": 0.0625, "width": 0.75, "height": 0.875},
                "quarter_turns": 3, "flip_horizontal": True, "flip_vertical": True,
                "straighten_degrees": -12.5,
                "perspective": {"horizontal": -0.625, "vertical": 0.75},
            },
            "tone": {"contrast": 1.25, "saturation": 0.75, "highlights": -0.25, "shadows": 0.625, "s_curve": -0.5},
            "detail": {"sharpening": 1.25},
            "hsl": {
                "hue": [-100, 42.5, 0, 0, 0, 0, 0, 0],
                "saturation": [55.5, -100, 0, 0, 0, 0, 0, 0],
                "lightness": [-42.5, 100, 0, 0, 0, 0, 0, 0],
            },
            "effects": {
                "vignette_amount": -75.5, "vignette_midpoint": 12.5,
                "vignette_roundness": 66.5, "vignette_feather": 87.5,
                "vignette_highlights": 92.5, "grain_amount": 77.5,
                "grain_size": 12.5, "grain_roughness": 87.5,
            },
            "denoise": {
                "raw_level": 2, "chroma_mode": 2,
                "wavelet": {"enabled": True, "luma": 87.5, "chroma": 12.5, "coarse": 62.5},
            },
            "lens_correction": {
                "distortion": True, "tca": True, "auto_crop": False, "profile_id": "catalog-id",
            },
        })
        document["output"]["jpeg_quality"] = 1
        document["output"]["size"] = {"mode": "limit_long_edge", "long_edge": 4294967295}
        return document

    @staticmethod
    def raster():
        document = copy.deepcopy(EditRecipeSchema.full())
        document["input"] = {"path": "photo.png", "type": "raster"}
        document["edits"]["exposure"]["mode"] = "sensor"
        document["edits"]["white_balance"] = {"mode": "none"}
        document["edits"]["denoise"]["raw_level"] = 0
        document["edits"]["lens_correction"] = {
            "distortion": False, "tca": False, "auto_crop": False, "profile_id": None,
        }
        return document

    @staticmethod
    def float32_document(value):
        if isinstance(value, float):
            return struct.unpack("!f", struct.pack("!f", value))[0]
        if isinstance(value, dict):
            return {key: EditRecipeSchema.float32_document(item) for key, item in value.items()}
        if isinstance(value, list):
            return [EditRecipeSchema.float32_document(item) for item in value]
        return value

    def assert_float32_normalized(self, normalized, document):
        expected = copy.deepcopy(document)
        expected["input"].setdefault("type", "raw")
        self.assertEqual(self.float32_document(normalized), self.float32_document(expected))

    @unittest.skipUnless(jsonschema is not None, "jsonschema module unavailable; schema validation skipped")
    def test_schema_and_example_are_valid(self):
        schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
        jsonschema.Draft202012Validator.check_schema(schema)
        validator = jsonschema.Draft202012Validator(schema)
        validator.validate(json.loads(EXAMPLE_PATH.read_text(encoding="utf-8")))
        validator.validate(self.base())
        validator.validate(self.full())
        validator.validate(self.raster())

    def test_defaults_are_normalized_and_schema_compatible(self):
        normalized = self.normalize(self.base())
        self.assertEqual(normalized["schema_version"], 4)
        self.assertEqual(normalized["input"], {"path": "photo.DNG", "type": "raw"})
        self.assertEqual(normalized["edits"]["look"], {"path": None, "strength": 1})
        self.assertEqual(normalized["edits"]["tone"], {
            "contrast": 1, "saturation": 1, "highlights": 0, "shadows": 0, "s_curve": 0,
        })
        self.assertEqual(normalized["edits"]["detail"], {"sharpening": 0})
        self.assertEqual(normalized["edits"]["hsl"], {
            "hue": [0] * 8, "saturation": [0] * 8, "lightness": [0] * 8,
        })
        self.assertEqual(normalized["edits"]["effects"], {
            "vignette_amount": 0, "vignette_midpoint": 50, "vignette_roundness": 0,
            "vignette_feather": 50, "vignette_highlights": 0, "grain_amount": 0,
            "grain_size": 25, "grain_roughness": 50,
        })
        self.assertEqual(normalized["edits"]["denoise"], {
            "raw_level": 0, "chroma_mode": 0,
            "wavelet": {"enabled": False, "luma": 0, "chroma": 46, "coarse": 50},
        })
        self.assertEqual(normalized["edits"]["lens_correction"], {
            "distortion": False, "tca": False, "auto_crop": True, "profile_id": None,
        })
        if jsonschema is not None:
            jsonschema.Draft202012Validator(json.loads(SCHEMA_PATH.read_text())).validate(normalized)

    def test_complete_recipe_round_trips_all_effective_values(self):
        document = self.full()
        normalized = self.normalize(document)
        self.assert_float32_normalized(normalized, document)
        self.assertEqual(self.normalize(normalized), normalized)

    def test_raster_defaults_and_complete_recipe_round_trip(self):
        minimal = {
            "schema_version": 4,
            "input": {"path": "photo.png", "type": "raster"},
            "edits": {"exposure": {"mode": "sensor"}},
            "output": {"path": "edited.png", "format": "png"},
        }
        normalized = self.normalize(minimal)
        self.assertEqual(normalized["input"], {"path": "photo.png", "type": "raster"})
        self.assertEqual(normalized["edits"]["exposure"]["mode"], "sensor")
        self.assertEqual(normalized["edits"]["white_balance"], {"mode": "none"})
        self.assertEqual(normalized["edits"]["denoise"]["raw_level"], 0)
        self.assertEqual(normalized["edits"]["lens_correction"], {
            "distortion": False, "tca": False, "auto_crop": True, "profile_id": None,
        })
        if jsonschema is not None:
            jsonschema.Draft202012Validator(json.loads(SCHEMA_PATH.read_text())).validate(normalized)

        # 普通照片配方省略 edits.exposure 或仅省略 mode 时，校验与归一化结果与显式 sensor/0 EV 一致。
        for ver in (4, 5, 17, 24, 29, 30):
            with self.subTest(raster_omitted_exposure_version=ver):
                omitted = {
                    "schema_version": ver,
                    "input": {"path": "photo.png", "type": "raster"},
                    "edits": {},
                    "output": {"path": "edited.png", "format": "png"},
                }
                explicit = copy.deepcopy(omitted)
                explicit["edits"]["exposure"] = {"mode": "sensor", "ev": 0}
                ev_only = copy.deepcopy(omitted)
                ev_only["edits"]["exposure"] = {"ev": 0.25}
                if ver >= 5:
                    proc = {"family": "rawlab", "version": 4 if ver >= 24 else 3 if ver >= 17 else 1, "quality": "standard"}
                    omitted["processing"] = copy.deepcopy(proc)
                    explicit["processing"] = copy.deepcopy(proc)
                    ev_only["processing"] = copy.deepcopy(proc)
                self.assertEqual(self.normalize(omitted), self.normalize(explicit))
                self.assertEqual(self.normalize(ev_only)["edits"]["exposure"], {"mode": "sensor", "ev": 0.25, "brightness": 1})
                if jsonschema is not None:
                    vschema = json.loads((ROOT / f"docs/edit-json-v{ver}.schema.json").read_text(encoding="utf-8"))
                    jsonschema.Draft202012Validator.check_schema(vschema)
                    validator = jsonschema.Draft202012Validator(vschema)
                    validator.validate(omitted)
                    validator.validate(ev_only)
                    raw_missing = copy.deepcopy(omitted)
                    raw_missing["input"]["type"] = "raw"
                    self.assertFalse(validator.is_valid(raw_missing))
                    raw_missing_mode = copy.deepcopy(ev_only)
                    raw_missing_mode["input"]["type"] = "raw"
                    self.assertFalse(validator.is_valid(raw_missing_mode))
                raw_missing = copy.deepcopy(omitted)
                raw_missing["input"]["type"] = "raw"
                self.reject(raw_missing, "edits.exposure")
                raw_missing_mode = copy.deepcopy(ev_only)
                raw_missing_mode["input"]["type"] = "raw"
                self.reject(raw_missing_mode, "edits.exposure.mode")

        document = self.raster()
        normalized = self.normalize(document)
        self.assert_float32_normalized(normalized, document)
        self.assertEqual(self.normalize(normalized), normalized)

    def test_raster_constraints_and_legacy_input_type_rejection(self):
        def assert_invalid(document, field):
            if jsonschema is not None:
                schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
                self.assertFalse(jsonschema.Draft202012Validator(schema).is_valid(document))
            self.reject(document, field)

        for name, path, value, field in (
            ("exposure", ("edits", "exposure", "mode"), "scene", "Raster inputs"),
            ("white balance", ("edits", "white_balance", "mode"), "camera", "Raster edits.white_balance.mode"),
            ("raw FBDD", ("edits", "denoise", "raw_level"), 1, "Raster inputs"),
            ("lens distortion", ("edits", "lens_correction", "distortion"), True, "Raster inputs"),
            ("lens TCA", ("edits", "lens_correction", "tca"), True, "Raster inputs"),
            ("lens profile", ("edits", "lens_correction", "profile_id"), "catalog-id", "Raster inputs"),
        ):
            with self.subTest(name=name):
                candidate = self.raster()
                target = candidate
                for key in path[:-1]:
                    target = target[key]
                target[path[-1]] = value
                assert_invalid(candidate, field)

        raw_wb_none = self.base()
        raw_wb_none["input"]["type"] = "raw"
        raw_wb_none["edits"]["white_balance"] = {"mode": "none"}
        assert_invalid(raw_wb_none, "edits.white_balance.mode")

        for version in (1, 2, 3):
            with self.subTest(version=version):
                candidate = self.base()
                candidate["schema_version"] = version
                candidate["input"]["type"] = "raw"
                candidate["edits"] = {"exposure": {"mode": "scene"}}
                if jsonschema is not None:
                    legacy = json.loads((ROOT / "docs" / f"edit-json-v{version}.schema.json").read_text(encoding="utf-8"))
                    self.assertFalse(jsonschema.Draft202012Validator(legacy).is_valid(candidate))
                self.reject(candidate, "input.type")

    def test_all_new_boundaries_are_accepted(self):
        document = self.full()
        controls = [
            ("look.strength", ("edits", "look", "strength"), (0, 2)),
            ("tone.contrast", ("edits", "tone", "contrast"), (0, 2)),
            ("tone.saturation", ("edits", "tone", "saturation"), (0, 2)),
            ("tone.highlights", ("edits", "tone", "highlights"), (-1, 1)),
            ("tone.shadows", ("edits", "tone", "shadows"), (-1, 1)),
            ("tone.s_curve", ("edits", "tone", "s_curve"), (-1, 1)),
            ("detail.sharpening", ("edits", "detail", "sharpening"), (0, 2)),
            ("effects.vignette_amount", ("edits", "effects", "vignette_amount"), (-100, 100)),
            ("effects.vignette_midpoint", ("edits", "effects", "vignette_midpoint"), (0, 100)),
            ("effects.vignette_roundness", ("edits", "effects", "vignette_roundness"), (-100, 100)),
            ("effects.vignette_feather", ("edits", "effects", "vignette_feather"), (0, 100)),
            ("effects.vignette_highlights", ("edits", "effects", "vignette_highlights"), (0, 100)),
            ("effects.grain_amount", ("edits", "effects", "grain_amount"), (0, 100)),
            ("effects.grain_size", ("edits", "effects", "grain_size"), (0, 100)),
            ("effects.grain_roughness", ("edits", "effects", "grain_roughness"), (0, 100)),
            ("denoise.raw_level", ("edits", "denoise", "raw_level"), (0, 2)),
            ("denoise.chroma_mode", ("edits", "denoise", "chroma_mode"), (0, 2)),
            ("wavelet.luma", ("edits", "denoise", "wavelet", "luma"), (0, 100)),
            ("wavelet.chroma", ("edits", "denoise", "wavelet", "chroma"), (0, 100)),
            ("wavelet.coarse", ("edits", "denoise", "wavelet", "coarse"), (0, 100)),
        ]
        for name, path, values in controls:
            for value in values:
                with self.subTest(name=name, value=value):
                    candidate = copy.deepcopy(document)
                    target = candidate
                    for key in path[:-1]:
                        target = target[key]
                    target[path[-1]] = value
                    normalized = self.normalize(candidate)
                    target = normalized
                    for key in path:
                        target = target[key]
                    self.assertEqual(target, value)
        for axis in ("hue", "saturation", "lightness"):
            for value in (-100, 100):
                candidate = copy.deepcopy(document)
                candidate["edits"]["hsl"][axis] = [value] * 8
                self.assertEqual(self.normalize(candidate)["edits"]["hsl"][axis], [value] * 8)

    def test_profile_id_null_and_unknown_fields(self):
        candidate = copy.deepcopy(self.base())
        candidate["edits"] = {"exposure": {"mode": "scene"}, "lens_correction": {"profile_id": None}}
        self.assertIsNone(self.normalize(candidate)["edits"]["lens_correction"]["profile_id"])
        for candidate, field in (
            ({**self.base(), "future": True}, "recipe.future"),
            ({**self.base(), "edits": {"exposure": {"mode": "scene"}, "tone": {"future": 0}}}, "edits.tone.future"),
            ({**self.base(), "edits": {"exposure": {"mode": "scene"}, "hsl": {"hue": [0]}}}, "edits.hsl.hue"),
        ):
            with self.subTest(field=field):
                self.reject(candidate, field)

    def test_v3_rejects_v4_fields(self):
        candidate = self.base()
        candidate["schema_version"] = 3
        candidate["edits"]["tone"] = {"contrast": 1}
        self.reject(candidate, "edits.tone")

    def test_v16_v17_extensions_and_legacy_rejection(self):
        hdr16 = self.hdr_v14()
        hdr16["schema_version"] = 16
        hdr16["processing"]["version"] = 9
        hdr16["edits"]["tone"] = {
            "curve": {
                "mode": "custom",
                "points": [[0.0, 0.05], [1.0, 0.95]],
                "apply_to_luminosity": True,
                "parametric": {
                    "highlights": -10,
                    "lights": 5,
                    "darks": -5,
                    "shadows": 15,
                    "split_shadow": 0.2,
                    "split_midtone": 0.5,
                    "split_highlight": 0.8,
                },
            }
        }
        hdr16["edits"]["color_grading"] = {
            "shadows": {"hue": 200, "saturation": 25, "luminance": -10},
            "global": {"hue": 30, "saturation": 10, "luminance": 5},
            "blending": 65,
            "balance": -15,
        }
        hdr16["output"]["output_sharpening"] = "standard"
        normalized16 = self.normalize(hdr16)
        self.assertEqual(self.normalize(normalized16), normalized16)

        sdr17 = copy.deepcopy(self.base())
        sdr17["schema_version"] = 17
        sdr17["processing"] = {"family": "rawlab", "version": 3, "quality": "standard"}
        sdr17["input"] = {"path": "photo.png", "type": "raster"}
        sdr17["edits"]["exposure"] = {"mode": "sensor"}
        sdr17["edits"]["white_balance"] = {"mode": "relative", "relative_temperature": 5400, "relative_tint": 8}
        sdr17["edits"]["tone"] = copy.deepcopy(hdr16["edits"]["tone"])
        sdr17["edits"]["color_grading"] = copy.deepcopy(hdr16["edits"]["color_grading"])
        sdr17["output"]["output_sharpening"] = "high"
        normalized17 = self.normalize(sdr17)
        self.assertEqual(self.normalize(normalized17), normalized17)

        if jsonschema is not None:
            for ver, doc, norm in ((16, hdr16, normalized16), (17, sdr17, normalized17)):
                schema = json.loads((ROOT / "docs" / f"edit-json-v{ver}.schema.json").read_text(encoding="utf-8"))
                jsonschema.Draft202012Validator.check_schema(schema)
                validator = jsonschema.Draft202012Validator(schema)
                validator.validate(doc)
                validator.validate(norm)

        bad15 = copy.deepcopy(hdr16)
        bad15["schema_version"] = 15
        bad15["processing"]["version"] = 8
        self.reject(bad15, "edits.color_grading.balance")

        bad15_curve = copy.deepcopy(hdr16)
        bad15_curve["schema_version"] = 15
        bad15_curve["processing"]["version"] = 8
        bad15_curve["edits"].pop("color_grading", None)
        self.reject(bad15_curve, "edits.tone.curve")

        bad5 = copy.deepcopy(sdr17)
        bad5["schema_version"] = 5
        bad5["edits"].pop("color_grading", None)
        bad5["edits"].pop("tone", None)
        self.reject(bad5, "white_balance")

    def test_v20_sdr_schema_and_raster_defringe(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 20
        doc["processing"] = {"family": "rawlab", "version": 3, "quality": "standard"}
        doc["input"] = {"path": "photo.png", "type": "raster"}
        doc["edits"]["exposure"] = {"mode": "sensor"}
        doc["edits"]["white_balance"] = {"mode": "none"}
        doc["edits"]["color"] = {
            "vibrance": 0.2,
            "calibration": {"shadow_tint": -10, "red_hue": 12, "blue_saturation": -8},
            "point_color": {"swatches": [{"src_hue": 45, "src_saturation": 0.5, "src_luminance": 0.6, "hue_shift": 15, "variance": 10}]},
            "selective_color": {"method": "relative", "bands": {"neutrals": {"cyan": 5, "black": -4}}},
            "bw": {"enabled": True, "mixer": {"red": 30, "blue": -20}},
        }
        doc["edits"]["detail"] = {
            "sharpening": 0.4,
            "luminance_v2": True,
            "sharpening_radius": 1.2,
            "sharpening_detail": 35,
            "sharpening_masking": 25,
        }
        doc["edits"]["effects"] = {
            "texture": 0.25,
            "grain_amount": 15,
            "grain_tone_curve": "negative_asymmetric",
            "grain_format_preset": "120",
            "halation": {"amount": 20, "threshold": 75, "radius": 35, "hue": 5},
            "bloom": {"amount": 12, "threshold": 70, "radius": 40},
        }
        doc["edits"]["lens_correction"] = {
            "distortion": False,
            "tca": False,
            "vignetting": False,
            "auto_crop": True,
            "profile_id": None,
            "defringe_purple_amount": 5,
            "defringe_purple_hue": 40,
            "defringe_green_amount": 3,
            "defringe_green_hue": 60,
        }
        normalized = self.normalize(doc)
        self.assertEqual(normalized["schema_version"], 20)
        self.assertEqual(self.normalize(normalized), normalized)
        if jsonschema is not None:
            schema = json.loads((ROOT / "docs/edit-json-v20.schema.json").read_text(encoding="utf-8"))
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(doc)
            validator.validate(normalized)
        bad18 = copy.deepcopy(doc)
        bad18["schema_version"] = 18
        self.reject(bad18, "edits.color.bw")

        bad18_cal = copy.deepcopy(self.base())
        bad18_cal["schema_version"] = 18
        bad18_cal["processing"] = {"family": "rawlab", "version": 3, "quality": "standard"}
        bad18_cal["edits"]["color"] = {"vibrance": 0, "calibration": {"shadow_tint": 5}}
        self.reject(bad18_cal, "edits.color.calibration")

        default20 = copy.deepcopy(self.base())
        default20["schema_version"] = 20
        default20["processing"] = {"family": "rawlab", "version": 3, "quality": "standard"}
        norm_default = self.normalize(default20)
        self.assertLessEqual(norm_default["schema_version"], 18)

    def test_v21_analog_schema_and_round_trip(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 21
        doc["processing"] = {"family": "rawlab", "version": 3, "quality": "standard"}
        doc["edits"]["optical_diffusion"] = {
            "enabled": True,
            "family": "Black Pro-Mist",
            "preset": "Quarter",
            "intensity": 1.25,
            "focal_mm": None,
            "edge_mode": "mirrored",
            "edge_gain": 1.0,
            "highlight_boost_ev": 0.5,
            "highlight_recovery": {"enabled": True, "radius": 8.0, "saturation": 1.8, "clip_start": 0.95},
        }
        doc["edits"]["film_emulsion"] = {
            "enabled": True,
            "stock": "Portra 160",
            "print_profile": "auto",
            "format": "6x7",
            "strength": 0.9,
            "exposure_ev": -0.25,
            "halation": {"enabled": True, "amount": 0.65, "threshold_ev": 1.6, "radius_scale": 1.0, "amber_ratio": 0.26},
            "grain": {"enabled": True, "amount": 1.0, "iso": 0.0, "chroma_coupling": None, "exposure_coupling": 1.0, "seed": None},
            "lab": {"vibrance": 0.1, "density": 0.0, "separation": -0.1},
            "acutance": {"enabled": True, "amount": 0.3, "radius": 1.2, "ringing": 0.2},
        }
        normalized = self.normalize(doc)
        self.assertEqual(normalized["schema_version"], 21)
        self.assertEqual(normalized["edits"]["optical_diffusion"]["family"], "Black Pro-Mist")
        self.assertEqual(normalized["edits"]["film_emulsion"]["format"], "6x7")
        self.assertEqual(self.normalize(normalized), normalized)

        validator = None
        if jsonschema is not None:
            schema = json.loads((ROOT / "docs/edit-json-v21.schema.json").read_text(encoding="utf-8"))
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(doc)
            validator.validate(normalized)

        v4 = copy.deepcopy(doc)
        v4["processing"]["version"] = 4
        normalized_v4 = self.normalize(v4)
        self.assertEqual(normalized_v4["schema_version"], 21)
        self.assertEqual(normalized_v4["processing"], v4["processing"])
        if validator is not None:
            validator.validate(v4)
            validator.validate(normalized_v4)
        v5 = copy.deepcopy(v4)
        v5["processing"]["version"] = 5
        normalized_v5 = self.normalize(v5)
        self.assertEqual(normalized_v5["schema_version"], 21)
        self.assertEqual(normalized_v5["processing"], v5["processing"])
        if validator is not None:
            validator.validate(v5)
            validator.validate(normalized_v5)
        v6 = copy.deepcopy(v4)
        v6["processing"]["version"] = 6
        self.reject(v6, "processing")
        if validator is not None:
            self.assertFalse(validator.is_valid(v6))

        missing_enabled = copy.deepcopy(doc)
        del missing_enabled["edits"]["optical_diffusion"]["enabled"]
        self.reject(missing_enabled, "enabled")
        if validator is not None:
            self.assertFalse(validator.is_valid(missing_enabled))

        unknown_key = copy.deepcopy(doc)
        unknown_key["edits"]["film_emulsion"]["grain"]["unexpected"] = 1
        self.reject(unknown_key, "unexpected")
        if validator is not None:
            self.assertFalse(validator.is_valid(unknown_key))

        bad_format = copy.deepcopy(doc)
        bad_format["edits"]["film_emulsion"]["format"] = "imax"
        self.reject(bad_format, "format")
        if validator is not None:
            self.assertFalse(validator.is_valid(bad_format))

        bad20_film = copy.deepcopy(doc)
        bad20_film["schema_version"] = 20
        self.reject(bad20_film, "film_emulsion")

        bad20_diff = copy.deepcopy(doc)
        bad20_diff["schema_version"] = 20
        del bad20_diff["edits"]["film_emulsion"]
        self.reject(bad20_diff, "optical_diffusion")

    def test_v22_accepts_processing_version_4(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 22
        doc["processing"] = {"family": "rawlab", "version": 4, "quality": "standard"}
        doc["edits"]["local_masks"] = {"layers": [{
            "id": "layer-sky", "name": "Sky", "enabled": True, "amount": 80,
            "components": [{"kind": "linear_gradient",
                            "linear": {"start": {"x": 0.5, "y": -0.1}, "end": {"x": 0.5, "y": 0.6}, "feather": 90}}],
        }]}
        normalized = self.normalize(doc)
        self.assertEqual(normalized["schema_version"], 22)
        self.assertEqual(normalized["processing"], doc["processing"])
        v5 = copy.deepcopy(doc)
        v5["processing"]["version"] = 5
        normalized_v5 = self.normalize(v5)
        self.assertEqual(normalized_v5["schema_version"], 22)
        self.assertEqual(normalized_v5["processing"], v5["processing"])
        if jsonschema is not None:
            validator = jsonschema.Draft202012Validator(
                json.loads((ROOT / "docs/edit-json-v22.schema.json").read_text(encoding="utf-8")))
            validator.validate(doc)
            validator.validate(normalized)
            validator.validate(v5)
            validator.validate(normalized_v5)
            bad = copy.deepcopy(doc)
            bad["processing"]["version"] = 6
            self.assertFalse(validator.is_valid(bad))
        bad = copy.deepcopy(doc)
        bad["processing"]["version"] = 6
        self.reject(bad, "processing")

    def test_v23_raw_detail_toggle(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 23
        doc["processing"] = {"family": "rawlab", "version": 4, "quality": "standard"}
        doc["raw_detail"] = "off"
        normalized = self.normalize(doc)
        self.assertEqual(normalized["schema_version"], 23)
        self.assertEqual(normalized["raw_detail"], "off")
        self.assertEqual(self.normalize(normalized), normalized)
        on = copy.deepcopy(doc)
        on["raw_detail"] = "on"
        normalized_on = self.normalize(on)
        self.assertNotIn("raw_detail", normalized_on)
        self.assertLessEqual(normalized_on["schema_version"], 18)
        validator = None
        if jsonschema is not None:
            validator = jsonschema.Draft202012Validator(
                json.loads((ROOT / "docs/edit-json-v23.schema.json").read_text(encoding="utf-8")))
            validator.validate(doc)
            validator.validate(normalized)
            validator.validate(on)
        for version in (1, 2, 3):
            bad = copy.deepcopy(doc)
            bad["processing"]["version"] = version
            self.reject(bad, "raw_detail")
            if validator is not None:
                self.assertFalse(validator.is_valid(bad))
        for value in ("auto", True, None, 0):
            bad = copy.deepcopy(doc)
            bad["raw_detail"] = value
            self.reject(bad, "raw_detail")
            if validator is not None:
                self.assertFalse(validator.is_valid(bad))
        raster = copy.deepcopy(doc)
        raster["input"]["type"] = "raster"
        raster["edits"]["exposure"]["mode"] = "sensor"
        self.reject(raster, "raw_detail")
        if validator is not None:
            self.assertFalse(validator.is_valid(raster))
        older = copy.deepcopy(doc)
        older["schema_version"] = 22
        self.reject(older, "raw_detail")
        if jsonschema is not None:
            v22 = jsonschema.Draft202012Validator(
                json.loads((ROOT / "docs/edit-json-v22.schema.json").read_text(encoding="utf-8")))
            self.assertFalse(v22.is_valid(older))

    def test_v22_local_masks_and_spot_heal_schema_and_downgrade(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 22
        doc["processing"] = {"family": "rawlab", "version": 3, "quality": "standard"}
        doc["edits"]["local_masks"] = {
            "layers": [
                {
                    "id": "layer-sky",
                    "name": "Sky",
                    "enabled": True,
                    "amount": 80,
                    "components": [
                        {
                            "kind": "linear_gradient",
                            "linear": {"start": {"x": 0.5, "y": -0.1}, "end": {"x": 0.5, "y": 0.6}, "feather": 90},
                        },
                        {
                            "kind": "luminance_range",
                            "op": "intersect",
                            "luminance_range": {"low": 0.5, "high": 1.0, "low_feather": 0.15, "high_feather": 0.0},
                        },
                        {
                            "kind": "brush",
                            "op": "subtract",
                            "brush": {
                                "strokes": [
                                    {"radius": 0.03, "auto_mask": True, "points": [{"x": 0.2, "y": 0.3}, {"x": 0.4, "y": 0.35}]}
                                ]
                            },
                        },
                        {
                            "kind": "radial_gradient",
                            "op": "add",
                            "radial": {"center": {"x": 0.5, "y": 0.5}, "radius_x": 0.3, "radius_y": 0.2, "rotation_deg": 10},
                        },
                        {
                            "kind": "color_range",
                            "op": "intersect",
                            "color_range": {"src_hue": 200, "src_saturation": 0.6, "src_luminance": 0.7},
                        },
                        {
                            "kind": "low_sat_protect",
                            "op": "intersect",
                            "low_sat_protect": {"threshold": 0.35, "feather": 0.2, "strength": 100},
                        },
                    ],
                    "adjustments": {
                        "exposure_ev": -0.6,
                        "highlights": -0.3,
                        "tone_curve": {"mode": "custom", "points": [[0.0, 0.0], [0.5, 0.45], [1.0, 1.0]]},
                        "dehaze": 0.2,
                    },
                }
            ]
        }
        doc["edits"]["spot_heal"] = {
            "items": [
                {
                    "id": "dust-1",
                    "mode": "heal",
                    "shape": "circle",
                    "source_mode": "auto",
                    "radius": 0.01,
                    "target": {"x": 0.2, "y": 0.25},
                },
                {
                    "id": "wire-1",
                    "mode": "clone",
                    "shape": "stroke",
                    "source_mode": "manual",
                    "radius": 0.015,
                    "target": {"x": 0.6, "y": 0.4},
                    "source": {"x": 0.62, "y": 0.45},
                    "points": [{"x": 0.58, "y": 0.38}, {"x": 0.63, "y": 0.42}],
                },
            ]
        }
        normalized = self.normalize(doc)
        self.assertEqual(normalized["schema_version"], 22)
        self.assertEqual(self.normalize(normalized), normalized)
        validator = None
        if jsonschema is not None:
            schema = json.loads((ROOT / "docs/edit-json-v22.schema.json").read_text(encoding="utf-8"))
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(doc)
            validator.validate(normalized)
            bad_auto_src = copy.deepcopy(doc)
            bad_auto_src["edits"]["spot_heal"]["items"][0]["source"] = {"x": 0.3, "y": 0.3}
            with self.assertRaises(jsonschema.ValidationError):
                validator.validate(bad_auto_src)
            bad_circle_pts = copy.deepcopy(doc)
            bad_circle_pts["edits"]["spot_heal"]["items"][0]["points"] = [{"x": 0.1, "y": 0.1}, {"x": 0.2, "y": 0.2}]
            with self.assertRaises(jsonschema.ValidationError):
                validator.validate(bad_circle_pts)

        exact_min = copy.deepcopy(doc)
        exact_min["edits"]["local_masks"]["layers"][0]["components"][2]["brush"]["strokes"][0]["radius"] = 0.0005
        exact_min["edits"]["local_masks"]["layers"][0]["components"][3]["radial"]["radius_x"] = 0.0001
        exact_min["edits"]["local_masks"]["layers"][0]["components"][3]["radial"]["radius_y"] = 0.0001
        exact_min["edits"]["spot_heal"]["items"][0]["radius"] = 0.0005
        norm_min = self.normalize(exact_min)
        self.assertEqual(self.normalize(norm_min), norm_min)
        self.assertAlmostEqual(
            norm_min["edits"]["local_masks"]["layers"][0]["components"][2]["brush"]["strokes"][0]["radius"],
            0.0005,
            places=6,
        )
        self.assertAlmostEqual(
            norm_min["edits"]["local_masks"]["layers"][0]["components"][3]["radial"]["radius_x"],
            0.0001,
            places=6,
        )
        self.assertAlmostEqual(
            norm_min["edits"]["local_masks"]["layers"][0]["components"][3]["radial"]["radius_y"],
            0.0001,
            places=6,
        )
        self.assertAlmostEqual(norm_min["edits"]["spot_heal"]["items"][0]["radius"], 0.0005, places=6)
        if validator is not None:
            validator.validate(exact_min)
            validator.validate(norm_min)

        for field_desc, mutator, expected_path in (
            (
                "radial radius_x below 0.0001",
                lambda d: d["edits"]["local_masks"]["layers"][0]["components"][3]["radial"].__setitem__("radius_x", 0.000099999998),
                "radius_x",
            ),
            (
                "radial radius_y below 0.0001",
                lambda d: d["edits"]["local_masks"]["layers"][0]["components"][3]["radial"].__setitem__("radius_y", 0.000099999998),
                "radius_y",
            ),
            (
                "brush radius below 0.0005",
                lambda d: d["edits"]["local_masks"]["layers"][0]["components"][2]["brush"]["strokes"][0].__setitem__("radius", 0.000499999),
                "radius",
            ),
            (
                "spot_heal radius below 0.0005",
                lambda d: d["edits"]["spot_heal"]["items"][0].__setitem__("radius", 0.000499999),
                "radius",
            ),
        ):
            with self.subTest(field_desc=field_desc):
                bad_min = copy.deepcopy(doc)
                mutator(bad_min)
                self.reject(bad_min, expected_path)
                if validator is not None:
                    self.assertFalse(validator.is_valid(bad_min))

        for bad_curve in (
            {"mode": "legacy", "points": [[0, 0], [1, 1]]},
            {"mode": "custom", "points": [[0, 0]]},
        ):
            with self.subTest(bad_curve=bad_curve):
                bad_tc = copy.deepcopy(doc)
                bad_tc["edits"]["local_masks"]["layers"][0]["adjustments"]["tone_curve"] = bad_curve
                self.reject(bad_tc, "edits.local_masks.layers[0].adjustments.tone_curve")
                if validator is not None:
                    self.assertFalse(validator.is_valid(bad_tc))

        bad21 = copy.deepcopy(doc)
        bad21["schema_version"] = 21
        self.reject(bad21, "local_masks")

        bad20 = copy.deepcopy(doc)
        bad20["schema_version"] = 20
        self.reject(bad20, "local_masks")

        combined22 = copy.deepcopy(doc)
        combined22["edits"]["optical_diffusion"] = {"enabled": True, "family": "Black Pro-Mist", "preset": "Quarter", "intensity": 1.0}
        norm_combined = self.normalize(combined22)
        self.assertEqual(norm_combined["schema_version"], 22)
        self.assertEqual(norm_combined["edits"]["optical_diffusion"]["family"], "Black Pro-Mist")
        if validator is not None:
            validator.validate(combined22)
            validator.validate(norm_combined)

        default22 = copy.deepcopy(self.base())
        default22["schema_version"] = 22
        default22["processing"] = {"family": "rawlab", "version": 3, "quality": "standard"}
        self.assertLessEqual(self.normalize(default22)["schema_version"], 18)

        v14_in_22 = copy.deepcopy(default22)
        v14_in_22["edits"]["effects"] = {"texture": 0.2}
        self.assertEqual(self.normalize(v14_in_22)["schema_version"], 20)

        analog_in_22 = copy.deepcopy(default22)
        analog_in_22["edits"]["optical_diffusion"] = {"enabled": True, "family": "Black Pro-Mist", "preset": "Quarter", "intensity": 1.0}
        self.assertEqual(self.normalize(analog_in_22)["schema_version"], 21)

    def test_v28_raster_mask_schema_and_round_trip(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 28
        doc["processing"] = {"family": "rawlab", "version": 4, "quality": "standard"}
        data = base64.b64encode(zlib.compress(bytes([0, 255, 128, 64, 32, 16]), 9)).decode("ascii")
        raster = {"width": 3, "height": 2, "encoding": "zlib-r8", "data": data, "source": "apple-vision/subject/1"}
        doc["edits"]["local_masks"] = {"layers": [{
            "id": "subject",
            "components": [{"kind": "raster", "op": "add", "raster": raster}],
            "adjustments": {"exposure_ev": 0.5},
        }]}
        normalized = self.normalize(doc)
        self.assertEqual(normalized["schema_version"], 28)
        self.assertEqual(normalized["edits"]["local_masks"]["layers"][0]["components"][0]["raster"], raster)
        self.assertEqual(self.normalize(normalized), normalized)

        validator = None
        if jsonschema is not None:
            schema = json.loads((ROOT / "docs/edit-json-v28.schema.json").read_text(encoding="utf-8"))
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(doc)
            validator.validate(normalized)

        unlabelled = copy.deepcopy(doc)
        unlabelled["edits"]["local_masks"]["layers"][0]["components"][0]["raster"]["source"] = ""
        if validator is not None:
            validator.validate(unlabelled)
        self.assertNotIn(
            "source", self.normalize(unlabelled)["edits"]["local_masks"]["layers"][0]["components"][0]["raster"])

        def rejected(change, error):
            bad = copy.deepcopy(doc)
            change(bad["edits"]["local_masks"]["layers"][0]["components"][0])
            self.reject(bad, error)
            if validator is not None:
                self.assertFalse(validator.is_valid(bad), error)

        rejected(lambda c: c["raster"].pop("encoding"), "encoding is required")
        rejected(lambda c: c["raster"].__setitem__("encoding", "png"), "encoding must be zlib-r8")
        rejected(lambda c: c["raster"].__setitem__("width", 2049), "width is out of range")
        rejected(lambda c: c["raster"].__setitem__("data", data[:-4] + "    "), "canonical base64")
        rejected(lambda c: c["raster"].__setitem__("source", "a" * 65), "source must be at most 64")
        rejected(lambda c: c["raster"].__setitem__("mime", "x"), "mime is unsupported")
        for rect in (None, 1, [], [0, 0, 1], [0, 0, 1, 1, 1], ["0", 0, 1, 1], [-0.1, 0, 1, 1], [0, 0, 1, 1.5]):
            rejected(lambda c: c["raster"].__setitem__("rect", rect), "rect must be")

        def with_rect(rect):
            changed = copy.deepcopy(doc)
            changed["edits"]["local_masks"]["layers"][0]["components"][0]["raster"]["rect"] = rect
            if validator is not None:
                validator.validate(changed)
            return changed

        part = with_rect([0.25, 0.5, 0.75, 1])
        self.assertEqual(self.normalize(part)["edits"]["local_masks"]["layers"][0]["components"][0]["raster"],
                         {**raster, "rect": [0.25, 0.5, 0.75, 1.0]})
        self.assertEqual(self.normalize(with_rect([0, 0, 1, 1])), normalized)
        # 左右颠倒和空的范围 schema 表达不了，由引擎拒绝。
        for rect in ([0.75, 0, 0.25, 1], [0, 0.5, 1, 0.5]):
            self.reject(with_rect(rect), "rect must be")
        rejected(lambda c: c.__setitem__("brush", {"strokes": []}), "brush is unsupported")

        old = copy.deepcopy(doc)
        old["schema_version"] = 27
        self.reject(old, "raster requires schema_version 28")

        plain = copy.deepcopy(doc)
        plain["edits"]["local_masks"]["layers"][0]["components"] = [
            {"kind": "luminance_range", "op": "add", "luminance_range": {"low": 0.2, "high": 0.8, "low_feather": 0.1, "high_feather": 0.1}}
        ]
        self.assertLess(self.normalize(plain)["schema_version"], 28)

    def test_v29_preview_display_exposure_schema_and_round_trip(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 29
        doc["processing"] = {"family": "rawlab", "version": 4, "quality": "standard"}
        doc["edits"]["exposure"] = {"mode": "preview_display", "ev": 0.5}
        normalized = self.normalize(doc)
        self.assertEqual((normalized["schema_version"], normalized["edits"]["exposure"]["mode"]), (29, "preview_display"))
        self.assertEqual(self.normalize(normalized), normalized)
        if jsonschema is not None:
            schema = json.loads((ROOT / "docs/edit-json-v29.schema.json").read_text(encoding="utf-8"))
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(doc)
            validator.validate(normalized)

        older = copy.deepcopy(doc)
        older["schema_version"] = 28
        self.reject(older, "preview_display requires schema_version 29")
        saved = copy.deepcopy(doc)
        saved["edits"]["exposure"]["mode"] = "preview"
        kept = self.normalize(saved)
        self.assertEqual(kept["edits"]["exposure"]["mode"], "preview")
        self.assertLess(kept["schema_version"], 29)

    def test_v30_hue_preserving_tone_curve_schema_and_round_trip(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 30
        doc["processing"] = {"family": "rawlab", "version": 5, "quality": "standard"}
        doc["edits"]["exposure"] = {"mode": "preview_display", "ev": 0.0}
        doc["edits"]["tone"] = {
            "s_curve": 0,
            "curve": {
                "mode": "custom",
                "algorithm": "hue_preserving",
                "refine_saturation": 40,
                "points": [[0.0, 0.0], [0.35, 0.74], [0.65, 0.28], [1.0, 1.0]],
                "channels": {
                    "red": {"mode": "custom", "points": [[0.0, 0.0], [0.4, 0.7], [0.75, 0.3], [1.0, 1.0]]},
                },
                "parametric": {
                    "highlights": -20, "lights": 25, "darks": -15, "shadows": 10,
                    "split_shadow": 0.25, "split_midtone": 0.5, "split_highlight": 0.75,
                },
            },
        }
        normalized = self.normalize(doc)
        self.assertEqual(normalized["schema_version"], 30)
        self.assertEqual(normalized["edits"]["tone"]["curve"]["algorithm"], "hue_preserving")
        self.assertEqual(normalized["edits"]["tone"]["curve"]["refine_saturation"], 40)
        self.assertEqual(self.normalize(normalized), normalized)

        validator = None
        if jsonschema is not None:
            schema = json.loads((ROOT / "docs/edit-json-v30.schema.json").read_text(encoding="utf-8"))
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(doc)
            validator.validate(normalized)

        # refine_saturation == 100 省略写出；整块回到默认或 per_channel 时不升到 30 且不写出两个新字段
        default_rs = copy.deepcopy(doc)
        default_rs["edits"]["tone"]["curve"]["refine_saturation"] = 100
        norm_rs100 = self.normalize(default_rs)
        self.assertEqual(norm_rs100["schema_version"], 30)
        self.assertNotIn("refine_saturation", norm_rs100["edits"]["tone"]["curve"])
        if validator is not None:
            validator.validate(norm_rs100)

        reset_curve = copy.deepcopy(doc)
        reset_curve["edits"]["tone"]["curve"] = {
            "mode": "legacy",
            "points": [],
            "algorithm": "hue_preserving",
            "refine_saturation": 100,
        }
        norm_reset = self.normalize(reset_curve)
        self.assertLess(norm_reset["schema_version"], 30)
        self.assertEqual(norm_reset["edits"]["tone"]["curve"], {"mode": "legacy", "points": []})

        older = copy.deepcopy(doc)
        older["schema_version"] = 29
        self.reject(older, "schema_version 30")

        bad_pc_rs = copy.deepcopy(doc)
        bad_pc_rs["edits"]["tone"]["curve"]["algorithm"] = "per_channel"
        bad_pc_rs["edits"]["tone"]["curve"]["points"] = [[0.0, 0.0], [0.5, 0.6], [1.0, 1.0]]
        bad_pc_rs["edits"]["tone"]["curve"]["channels"]["red"]["points"] = [[0.0, 0.0], [0.5, 0.6], [1.0, 1.0]]
        self.reject(bad_pc_rs, "refine_saturation")
        if validator is not None:
            self.assertFalse(validator.is_valid(bad_pc_rs))

        bad_lum = copy.deepcopy(doc)
        bad_lum["edits"]["tone"]["curve"]["apply_to_luminosity"] = True
        self.reject(bad_lum, "apply_to_luminosity")
        if validator is not None:
            self.assertFalse(validator.is_valid(bad_lum))

        bad_scurve = copy.deepcopy(doc)
        bad_scurve["edits"]["tone"]["curve"] = {
            "mode": "legacy",
            "points": [],
            "algorithm": "hue_preserving",
            "parametric": {"highlights": 0, "lights": 25, "darks": 0, "shadows": 0,
                           "split_shadow": 0.25, "split_midtone": 0.5, "split_highlight": 0.75},
        }
        bad_scurve["edits"]["tone"]["s_curve"] = 0.25
        self.reject(bad_scurve, "s_curve")
        if validator is not None:
            self.assertFalse(validator.is_valid(bad_scurve))

    def test_v27_capture_sharpening_schema_and_round_trip(self):
        doc = copy.deepcopy(self.base())
        doc["schema_version"] = 27
        doc["processing"] = {"family": "rawlab", "version": 4, "quality": "standard"}
        doc["edits"]["capture_sharpening"] = {
            "enabled": True,
            "radius_mode": "manual",
            "radius": 1.1,
            "threshold_mode": "manual",
            "threshold": 35.0,
            "iterations": 5,
            "anti_ringing": False,
            "corner_boost": 0.25,
        }
        normalized = self.normalize(doc)
        self.assertEqual(normalized["schema_version"], 27)
        self.assertNotIn("raw_detail", normalized)
        self.assertEqual(normalized["edits"]["capture_sharpening"]["radius_mode"], "manual")
        self.assertEqual(normalized["edits"]["capture_sharpening"]["iterations"], 5)
        self.assertEqual(self.normalize(normalized), normalized)

        validator = None
        if jsonschema is not None:
            schema = json.loads((ROOT / "docs/edit-json-v27.schema.json").read_text(encoding="utf-8"))
            jsonschema.Draft202012Validator.check_schema(schema)
            validator = jsonschema.Draft202012Validator(schema)
            validator.validate(doc)
            validator.validate(normalized)

        simple_off = copy.deepcopy(doc)
        simple_off["edits"]["capture_sharpening"] = {"enabled": False}
        norm_off = self.normalize(simple_off)
        self.assertEqual(norm_off["schema_version"], 23)
        self.assertEqual(norm_off["raw_detail"], "off")
        self.assertNotIn("capture_sharpening", norm_off["edits"])

        conflict = copy.deepcopy(doc)
        conflict["raw_detail"] = "off"
        self.reject(conflict, "capture_sharpening")
        if validator is not None:
            self.assertFalse(validator.is_valid(conflict))

        v3_bad = copy.deepcopy(doc)
        v3_bad["processing"]["version"] = 3
        self.reject(v3_bad, "capture_sharpening")
        if validator is not None:
            self.assertFalse(validator.is_valid(v3_bad))

        raster_bad = copy.deepcopy(doc)
        raster_bad["input"]["type"] = "raster"
        raster_bad["edits"]["exposure"]["mode"] = "sensor"
        self.reject(raster_bad, "capture_sharpening")
        if validator is not None:
            self.assertFalse(validator.is_valid(raster_bad))

        old_schema = copy.deepcopy(doc)
        old_schema["schema_version"] = 26
        self.reject(old_schema, "capture_sharpening")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=pathlib.Path, required=True)
    arguments, remaining = parser.parse_known_args()
    CLI = arguments.cli.resolve()
    result = unittest.main(argv=[__file__, *remaining], exit=False).result
    if not result.wasSuccessful():
        raise SystemExit(1)
    if jsonschema is None:
        print("SKIP: python jsonschema is not installed; the schema contract branches did not run")
        raise SystemExit(77)
