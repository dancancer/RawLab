import argparse
import base64
import errno
import hashlib
import itertools
import json
import math
import os
import pathlib
import platform
import random
import sqlite3
import struct
import subprocess
import tempfile
import unittest
import sys
import zlib

_IS_DESKTOP_GUI_SYNC = sys.platform in ("darwin", "win32") or sys.platform.startswith("linux")
_IS_POSIX_GUI_SYNC = sys.platform == "darwin" or sys.platform.startswith("linux")


ERROR_CODES = {
    "invalid_argument", "invalid_recipe", "io_error", "processing_error",
    "unsupported", "out_of_memory", "output_io_error",
    "cancelled", "ai_not_ready", "license_required",
    "ai_unavailable", "ai_failed",
    "user_revoked", "permission_denied", "window_not_found", "ambiguous_window",
    "jump_confirmation_required", "user_declined_jump", "busy",
    "invalid_params", "method_not_found",
}
COMMANDS = {
    "capabilities", "validate_recipe", "info", "preview", "export",
    "analyze", "auto_adjust", "print_transfer", "import_xmp", "probe_input_profile", "list_dng_profiles",
    "save_preset", "sync_photo_edit", "takeover",
    "snapshots_list", "snapshots_create", "snapshots_get", "snapshots_rename", "snapshots_delete",
}


class AgentCommands(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="rawlab-agent-")
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name)
        self.recipe = self.root / "edit.json"
        self.document = {
            "schema_version": 1,
            "input": {"path": "missing.ARW"},
            "edits": {"exposure": {"mode": "scene"}},
            "output": {"path": "edited.jpg", "format": "jpeg"},
        }

    def write_recipe(self):
        self.recipe.write_text(json.dumps(self.document), encoding="utf-8")

    def test_legacy_option_values_do_not_select_agent_mode(self):
        for option in ("-o", "--output"):
            for filename in ("--json", "--capabilities"):
                with self.subTest(option=option, filename=filename):
                    process = self.run_cli(self.root / "missing.ARW", "--no-lut", option, filename, cwd=self.root)
                    self.assertNotEqual(process.returncode, 0)
                    self.assertIn("Processing failed", process.stderr)
                    self.assertNotIn('"protocol_version"', process.stdout)
        for option in ("-l", "--lut"):
            process = self.run_cli(self.root / "missing.ARW", option, "--capabilities", "-o", self.root / "out.jpg")
            self.assertNotEqual(process.returncode, 0)
            self.assertIn("Processing failed", process.stderr)
            self.assertNotIn('"protocol_version"', process.stdout)

    def run_cli(self, *arguments, cwd=None, env=None):
        return subprocess.run([str(CLI), *map(str, arguments)], cwd=cwd, env=env,
                              capture_output=True, text=True, encoding="utf-8", timeout=120)

    def test_raw_failure_without_lut_does_not_blame_the_look(self):
        broken = self.root / "broken.NEF"
        broken.write_bytes(b"not a raw file")
        process = self.run_cli(broken, "--no-lut", "-o", self.root / "out.jpg")
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("Processing failed", process.stderr)
        self.assertNotIn("Use a declared Fuji", process.stderr)
        self.assertFalse((self.root / "out.jpg").exists())

    def envelope(self, process, command=None, error=None):
        try:
            value = json.loads(process.stdout)
        except json.JSONDecodeError as failure:
            self.fail(f"stdout must be one JSON object: {process.stdout!r}; stderr={process.stderr!r}; {failure}")
        self.assertIsInstance(value, dict)
        self.assertEqual(set(value), {"protocol_version", "command", "ok", "result", "error"})
        self.assertEqual(type(value["protocol_version"]), int)
        self.assertEqual(value["protocol_version"], 1)
        self.assertIn(value["command"], COMMANDS)
        if command is not None:
            self.assertEqual(value["command"], command)
        self.assertEqual(type(value["ok"]), bool)
        if error is None:
            self.assertEqual(process.returncode, 0, process.stderr)
            self.assertTrue(value["ok"])
            self.assertIsNone(value["error"])
            self.assertIsInstance(value["result"], dict)
        else:
            self.assertNotEqual(process.returncode, 0)
            self.assertFalse(value["ok"])
            self.assertIsNone(value["result"])
            self.assertIsInstance(value["error"], dict)
            self.assertEqual(set(value["error"]), {"code", "message", "status"})
            self.assertIn(value["error"]["code"], ERROR_CODES)
            self.assertIn(value["error"]["code"], {error} if isinstance(error, str) else error)
            self.assertIsInstance(value["error"]["message"], str)
            self.assertTrue(value["error"]["message"])
            if value["error"]["status"] is not None:
                self.assertEqual(type(value["error"]["status"]), int)
                self.assertIn(value["error"]["status"], range(1, 10))
        return value

    def test_capabilities_and_flag_order(self):
        hdr=sys.platform!="darwin" or tuple(map(int,platform.mac_ver()[0].split(".")[:2]))>=(15,0)
        declared = self.envelope(self.run_cli("--capabilities", "--json"), "capabilities")["result"]
        proraw = "proraw" in declared["input_types"]
        gpu_disabled = False
        gles_enabled = False
        for cmake_cache in (CLI.parent / "CMakeCache.txt", CLI.parent.parent / "CMakeCache.txt"):
            if cmake_cache.is_file():
                cache_text = cmake_cache.read_text(encoding="utf-8", errors="replace")
                if "SONY2FUJI_ENABLE_GPU:BOOL=OFF" in cache_text:
                    gpu_disabled = True
                def _cache_has_found(var_prefix: str) -> bool:
                    for line in cache_text.splitlines():
                        if line.startswith(var_prefix):
                            val = line.split("=", 1)[1].strip()
                            return bool(val) and not val.endswith("-NOTFOUND")
                    return False

                if "SONY2FUJI_ENABLE_GLES:BOOL=ON" in cache_text or all(
                    _cache_has_found(prefix)
                    for prefix in (
                        "RAWLAB_EGL_INCLUDE_DIR:PATH=",
                        "RAWLAB_GLES31_INCLUDE_DIR:PATH=",
                        "RAWLAB_EGL_LIBRARY:FILEPATH=",
                        "RAWLAB_GLES_LIBRARY:FILEPATH=",
                    )
                ):
                    gles_enabled = True
                break
        if not gpu_disabled and sys.platform == "darwin":
            expected_gpu_backend, expected_gpu_force = "metal", "supported"
        elif not gpu_disabled and sys.platform == "win32":
            expected_gpu_backend, expected_gpu_force = "d3d11", "supported"
        elif not gpu_disabled and gles_enabled and sys.platform.startswith("linux"):
            expected_gpu_backend, expected_gpu_force = "gles", "supported"
        else:
            expected_gpu_backend, expected_gpu_force = "cpu", "unsupported"
        expected = {
            "recipe_versions": [1, 2, 3, 4, 5] + ([6] if hdr else []) + [7] + ([8, 9, 10, 11, 12, 13, 14, 15, 16] if hdr else []) + [17, 18] + ([19] if hdr else []) + [20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30],
            "commands": [
                "capabilities", "validate_recipe", "info", "preview", "export",
                "analyze", "auto_adjust", "print_transfer", "import_xmp", "probe_input_profile", "list_dng_profiles",
                "save_preset", "sync_photo_edit", "takeover",
                "snapshots_list", "snapshots_create", "snapshots_get", "snapshots_rename", "snapshots_delete",
            ],
            "input_types": (["raw", "raster"] if sys.platform in ("darwin", "win32") else ["raw"])+(["hdr_raster"] if hdr else [])+(["proraw"] if proraw else []),
            "output_formats": ["jpeg", "png", "dng", "tiff"]+(["hdr_jpeg"] if hdr else []),
            "exposure_modes": ["scene", "preview", "sensor", "preview_display"],
            "geometry_operations": ["crop", "quarter_turns", "flip_horizontal", "flip_vertical", "straighten", "perspective"],
        }
        for arguments in (("--capabilities", "--json"), ("--json", "--capabilities")):
            with self.subTest(arguments=arguments):
                result = self.envelope(self.run_cli(*arguments), "capabilities")
                for key, value in expected.items():
                    self.assertEqual(result["result"][key], value)
                if hdr:
                    capabilities = result["result"]["hdr"]
                    self.assertEqual(capabilities["source_recipe_version"], 14)
                    self.assertEqual(capabilities["channel_curve_recipe_version"], 15)
                    self.assertEqual(capabilities["input_types"], ["hdr_raster", "raw"]+(["proraw"] if proraw else []))
                    self.assertEqual(capabilities["output_formats"], ["hdr_jpeg", "jpeg", "png", "dng"])
                    self.assertEqual(capabilities["processing_version"], 1)
                    self.assertEqual(capabilities["processing_versions"], [1, 2, 3, 4, 5, 6, 7, 8, 9, 10])
                    self.assertEqual(capabilities["tone_recipe_version"], 8)
                    self.assertEqual(capabilities["tone_adjustments"], ["black_point", "white_point", "s_curve", "curve"])
                    self.assertEqual(capabilities["color_recipe_version"], 9)
                    self.assertEqual(capabilities["color_adjustments"], ["vibrance", "hsl", "color_grading"])
                    self.assertEqual(capabilities["rendition_recipe_version"], 10)
                    self.assertEqual(capabilities["effects_recipe_version"], 11)
                    self.assertEqual(capabilities["effects_adjustments"], ["vignette", "grain"])
                    self.assertEqual(capabilities["detail_recipe_version"], 12)
                    self.assertEqual(capabilities["detail_adjustments"], ["sharpening", "clarity", "dehaze", "denoise"])
                    self.assertEqual(capabilities["look_recipe_version"], 13)
                    self.assertEqual(capabilities["look_profile"], "display-linear-srgb-v1")
                    self.assertEqual(capabilities["backend"], expected_gpu_backend)
                    self.assertEqual(capabilities["gpu_force"], expected_gpu_force)
                x3f = result["result"]["x3f"]
                self.assertIs(type(x3f["normal_available"]), bool)
                self.assertEqual(x3f["recipe_min_version"], 7)
                self.assertEqual(x3f["modes"], ["legacy", "normal-v1"])
                ai_caps = result["result"]["ai_denoise"]
                self.assertEqual(set(ai_caps), {"available", "hardware_available", "modes", "strength_range"})
                self.assertIs(type(ai_caps["available"]), bool)
                self.assertIs(type(ai_caps["hardware_available"]), bool)
                if not ai_caps["available"]:
                    self.assertFalse(ai_caps["hardware_available"])
                self.assertEqual(ai_caps["modes"], ["fast", "quality"])
                self.assertEqual(ai_caps["strength_range"], [0.0, 1.0])
                self.assertEqual(result["result"]["raw_detail"], {
                    "recipe_min_version": 23, "processing_version": 4, "modes": ["on", "off"], "default": "on"})
                self.assertEqual(result["result"]["capture_sharpening"], {
                    "recipe_min_version": 27, "processing_version": 4,
                    "radius_modes": ["v4_legacy", "auto", "manual"], "radius_range": [0.4, 1.5],
                    "threshold_modes": ["auto", "manual"], "threshold_range": [0.0, 100.0],
                    "iterations_range": [1, 10], "anti_ringing_default": True,
                    "corner_boost_range": [0.0, 0.5], "mask_preview": True, "report": True})
                self.assertEqual(result["result"]["tiff_export"], {
                    "recipe_min_version": 24, "bits_per_component": 16,
                    "compressions": ["deflate", "lzw"],
                    "color_spaces": ["srgb", "display_p3", "adobe_rgb", "prophoto_rgb"]})
                self.assertEqual(result["result"]["export_color_spaces"],
                                 ["srgb", "display_p3", "adobe_rgb", "prophoto_rgb"])
                self.assertEqual(result["result"]["camera_input_profile"], {
                    "recipe_min_version": 25, "processing_version": 4,
                    "sources": ["dcp_file", "dng_embedded"],
                    "options": ["hue_sat_map", "look_table", "tone_curve"]})
                v25_caps = result["result"]["v25_capabilities"]
                self.assertEqual(v25_caps["recipe_schema_version"], 25)
                self.assertEqual(v25_caps["ipc_protocol_version"], 1)
                self.assertEqual(v25_caps["total_parameters"], 120)
                self.assertEqual(v25_caps["transferable_parameters"], 117)
                self.assertEqual(v25_caps["local_only_parameters"], 3)
                self.assertTrue(v25_caps["takeover"]["supported"])
                features = result["result"]["optional_features"]
                self.assertEqual(result["result"]["tone_controls"], {
                    "version": 1, "recipe_min_version": 5, "range": [-1, 1],
                    "fields": ["tone.black_point", "tone.white_point", "color.vibrance"],
                })
                self.assertEqual(result["result"]["color_grading"], {
                    "version": 2, "recipe_min_version": 5, "v2_recipe_min_version": 17,
                    "zones": ["shadows", "midtones", "highlights", "global"],
                    "hue_degrees": {"minimum": 0, "exclusive_maximum": 360}, "saturation_range": [0, 100],
                    "luminance_range": [-100, 100], "blending_range": [0, 100], "balance_range": [-100, 100],
                })
                self.assertEqual(result["result"]["tone_curve"], {
                    "version": 2, "recipe_min_version": 5, "v2_recipe_min_version": 17,
                    "v30_recipe_min_version": 30,
                    "modes": ["legacy", "custom"],
                    "channels": ["red", "green", "blue"], "max_points": 33, "interpolation": "pchip",
                    "fixed_endpoints": False, "monotone": True, "apply_to_luminosity": True,
                    "fields": ["algorithm", "refine_saturation"],
                    "algorithms": ["per_channel", "hue_preserving"],
                    "default_new_algorithm": "per_channel",
                    "refine_saturation_range": [0, 100],
                    "parametric": ["highlights", "lights", "darks", "shadows", "split_shadow", "split_midtone", "split_highlight"],
                    "by_algorithm": {
                        "per_channel": {
                            "recipe_min_version": 5,
                            "interpolation": "pchip",
                            "monotone": True,
                            "allows_decreasing": False,
                            "apply_to_luminosity": True,
                            "refine_saturation": False,
                        },
                        "hue_preserving": {
                            "recipe_min_version": 30,
                            "interpolation": "natural_cubic_spline",
                            "monotone": False,
                            "allows_decreasing": True,
                            "apply_to_luminosity": False,
                            "refine_saturation": True,
                            "refine_saturation_range": [0, 100],
                        },
                    },
                })
                self.assertEqual(result["result"]["output_sharpening"], ["off", "low", "standard", "high"])
                self.assertEqual(result["result"]["atmosphere"], {
                    "version": 1, "recipe_min_version": 5, "range": [-1, 1],
                    "fields": ["effects.clarity", "effects.dehaze"], "backend": expected_gpu_backend,
                    "gpu_force": expected_gpu_force, "preview": "complete_source",
                })
                if sys.platform in ("darwin", "win32"):
                    self.assertEqual(result["result"]["raster_input"]["max_pixels"], 200_000_000)
                    self.assertEqual(result["result"]["raster_input"]["bits_per_component"], [8, 16])
                    self.assertEqual(result["result"]["raster_input"]["tiff_bits_per_component"], [8, 16])
                    self.assertEqual(result["result"]["raster_input"]["white_balance_modes"], ["none", "relative"])
                if sys.platform == "win32":
                    self.assertEqual(result["result"]["raster_input"]["formats"], ["jpeg", "png", "tiff", "heif"])
                self.assertEqual(set(features), {"wavelet_denoise", "chroma_denoise", "lens_correction"})
                self.assertTrue(all(isinstance(value, bool) for value in features.values()))
        self.assertFalse((self.root / "edited.jpg").exists())

    def test_validate_recipe_and_flag_order(self):
        self.write_recipe()
        for groups in itertools.permutations((("--recipe", self.recipe), ("--json",), ("--print-recipe",))):
            arguments = [item for group in groups for item in group]
            with self.subTest(arguments=arguments):
                result = self.envelope(self.run_cli(*arguments), "validate_recipe")["result"]
                self.assertEqual(result["schema_version"], 1)
                self.assertEqual(result["input"], {"path": "missing.ARW"})
                self.assertEqual(result["edits"]["exposure"], {"mode": "scene", "ev": 0, "brightness": 1})
                self.assertEqual(result["edits"]["white_balance"], {"mode": "camera"})
                self.assertEqual(result["edits"]["look"], {"path": None, "strength": 1})
                self.assertEqual(result["output"]["jpeg_quality"], 95)
                self.assertEqual(result["output"]["size"], {"mode": "native"})
        self.assertFalse((self.root / "edited.jpg").exists())

    def test_info_known_raw_extensions_ignore_rgb_thumbnail(self):
        source = pathlib.Path(__file__).parent / "fixtures/linear-uncompressed.dng"
        payload = bytearray(source.read_bytes())
        raw_ifd = struct.unpack_from("<I", payload, 4)[0]
        pixels = len(payload)
        payload.extend(b"\x80" * (4 * 3 * 3))
        bits = len(payload)
        payload.extend(struct.pack("<3H", 8, 8, 8))
        thumbnail_ifd = len(payload)
        tags = {
            256: (4, 1, 4), 257: (4, 1, 3), 258: (3, 3, bits),
            259: (3, 1, 1), 262: (3, 1, 2), 273: (4, 1, pixels),
            277: (3, 1, 3), 278: (4, 1, 3), 279: (4, 1, 36),
            284: (3, 1, 1), 330: (4, 1, raw_ifd),
        }
        payload.extend(struct.pack("<H", len(tags)))
        for tag, (kind, count, value) in sorted(tags.items()):
            payload.extend(struct.pack("<HHII", tag, kind, count, value))
        payload.extend(b"\0" * 4)
        struct.pack_into("<I", payload, 4, thumbnail_ifd)
        alias = self.root / "thumbnail.unknown"
        alias.write_bytes(payload)
        result = self.envelope(self.run_cli("--info", alias, "--json"), "info")["result"]
        self.assertEqual(result["input_type"], "raster")
        self.assertEqual(result["identified_size"], {"width": 4, "height": 3, "orientation": 1})
        for extension in ("arw", "arq", "dng", "nef", "nrw", "cr2", "cr3", "crw", "raf",
                          "rw2", "rwl", "orf", "pef", "srw", "raw", "3fr", "fff", "iiq", "mos",
                          "srf", "sr2", "mrw", "kdc", "dcr", "erf", "x3f", "NeF"):
            with self.subTest(extension=extension):
                alias = self.root / f"thumbnail.{extension}"
                alias.write_bytes(payload)
                result = self.envelope(self.run_cli("--info", alias, "--json"), "info")["result"]
                self.assertEqual(result["camera"], {"make": "RawLab", "model": "Synthetic"})
                self.assertEqual(result["identified_size"], {"width": 32, "height": 24, "orientation": 6})

    def test_info_known_raw_extension_does_not_probe_hdr(self):
        alias = self.root / "broken.NEF"
        alias.write_bytes(b"\xff\xd8http://ns.adobe.com/hdr-gain-map/1.0/\0invalid" + b"\0" * 4096)
        result = self.envelope(self.run_cli("--info", alias, "--json"), "info", "unsupported")
        self.assertNotIn("HDR", result["error"]["message"])

    def test_info_unknown_extension_rejects_damaged_hdr(self):
        alias = self.root / "broken.jpe"
        alias.write_bytes(b"\xff\xd8http://ns.adobe.com/hdr-gain-map/1.0/\0invalid" + b"\0" * 4096)
        result = self.envelope(self.run_cli("--info", alias, "--json"), "info", {"unsupported", "processing_error"})
        self.assertIn("HDR", result["error"]["message"])

    def test_info_recognizes_png_content_without_known_extension(self):
        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

        alias = self.root / "source.unknown"
        alias.write_bytes(b"\x89PNG\r\n\x1a\n" +
                          chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 3, 8, 2, 0, 0, 0)) +
                          chunk(b"IDAT", zlib.compress((b"\0" + b"\x80" * 12) * 3)) + chunk(b"IEND", b""))
        result = self.envelope(self.run_cli("--info", alias, "--json"), "info")["result"]
        self.assertEqual(result["input_type"], "raster")
        self.assertEqual(result["identified_size"], {"width": 4, "height": 3, "orientation": 1})

    def test_info_recognizes_jpeg_content_without_known_extension(self):
        self.document["input"]["path"] = str(pathlib.Path(__file__).parent / "fixtures/linear-uncompressed.dng")
        self.document["output"]["path"] = str(self.root / "source.jpg")
        self.write_recipe()
        self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export")
        data = (self.root / "source.jpg").read_bytes()
        for name in ("source.jfif", "source.jpe", "source", "transcoded.DNG"):
            with self.subTest(name=name):
                alias = self.root / name
                alias.write_bytes(data)
                result = self.envelope(self.run_cli("--info", alias, "--json"), "info")["result"]
                self.assertEqual(result["input_type"], "raster")
                self.assertGreater(result["identified_size"]["width"], 0)
                if name == "transcoded.DNG":
                    analyzed = self.envelope(self.run_cli("--input", alias, "--analyze", "--json"), "analyze")["result"]
                    self.assertGreater(analyzed["dimensions"]["width"], 0)

    def test_info_and_analyze_recognize_extensionless_dng_as_raw(self):
        source = pathlib.Path(__file__).parent / "fixtures/linear-uncompressed.dng"
        alias = self.root / "10009876"
        alias.write_bytes(source.read_bytes())
        result = self.envelope(self.run_cli("--info", alias, "--json"), "info")["result"]
        self.assertNotEqual(result.get("input_type"), "raster")
        self.assertEqual(result["camera"], {"make": "RawLab", "model": "Synthetic"})
        self.assertEqual(result["identified_size"], {"width": 32, "height": 24, "orientation": 6})
        analyzed = self.envelope(self.run_cli("--input", alias, "--analyze", "--json"), "analyze")["result"]
        self.assertEqual(analyzed["dimensions"]["width"], 24)
        self.assertEqual(analyzed["dimensions"]["height"], 32)

    def test_info_recognizes_gain_map_content_without_known_extension(self):
        capabilities = self.envelope(self.run_cli("--capabilities", "--json"), "capabilities")["result"]
        if 14 not in capabilities["recipe_versions"]:
            self.skipTest("CLI runtime has no HDR v14 capability")
        self.document = {
            "schema_version": 14,
            "processing": {"family": "rawlab_hdr", "version": 7, "quality": "standard"},
            "input": {"path": str(pathlib.Path(__file__).parent / "fixtures/bayer-demosaic.dng"), "type": "raw"},
            "edits": {"exposure": {"ev": .5}, "white_balance": {"mode": "relative"}},
            "output": {"path": "hdr.jpg", "format": "hdr_jpeg", "base_color": "srgb"},
        }
        self.write_recipe()
        self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export")
        data = (self.root / "hdr.jpg").read_bytes()
        for name in ("hdr.jfif", "hdr.jpe", "hdr"):
            with self.subTest(name=name):
                alias = self.root / name
                alias.write_bytes(data)
                result = self.envelope(self.run_cli("--info", alias, "--json"), "info")["result"]
                self.assertEqual(result["input_type"], "hdr_raster")

    def test_hdr_print_transfer_is_accepted_by_save_preset_for_every_processing_version(self):
        capabilities = self.envelope(self.run_cli("--capabilities", "--json"), "capabilities")["result"]
        if 19 not in capabilities["recipe_versions"]:
            self.skipTest("CLI runtime has no HDR v19 capability")
        schemas = {1: 6, 2: 8, 3: 9, 4: 10, 5: 11, 6: 12, 7: 14, 8: 15, 9: 16, 10: 19}
        introduced = {
            1: {"light.exposure", "hdr.relative_tint", "geometry.quarter_turns"},
            2: {"tone.black_point", "light.curve"},
            3: {"color.vibrance", "color.grading.shadows", "color.hsl.hue.red"},
            4: {"hdr.peak_limit_ev", "hdr.sdr_contrast"},
            5: {"effects.vignette.amount", "effects.grain.amount"},
            6: {"detail.sharpening", "effects.clarity"},
            7: {"hdr.look"},
            9: {"color.grading.global", "light.curve.parametric", "light.curve.apply_to_luminosity"},
        }
        for hdr_version, schema in schemas.items():
            edits = {
                "exposure": {"ev": 0.5}, "white_balance": {"mode": "relative", "relative_tint": 6},
                "tone": {"contrast": 0.3, "saturation": 0.2, "highlights": -0.2, "shadows": 0.2},
                "geometry": {"quarter_turns": 1, "straighten_degrees": 2.0},
            }
            if schema >= 8:
                edits["tone"].update({"black_point": -0.2, "white_point": 0.4,
                                      "curve": {"mode": "custom", "points": [[0, 0], [0.5, 0.6], [1, 1]]}})
            if schema >= 9:
                edits["color"] = {"vibrance": 0.3}
                edits["color_grading"] = {"shadows": {"hue": 210, "saturation": 12}}
            if schema >= 10:
                edits["rendition"] = {"peak_limit_ev": 2, "sdr_contrast": 0.2}
            if schema >= 11:
                edits["effects"] = {"vignette_amount": -40, "grain_amount": 30}
            if schema >= 12:
                edits["detail"] = {"sharpening": 1.0, "clarity": 0.4}
            if schema >= 14:
                edits["look"] = {"path": "look.cube", "sha256": "ab" * 32, "strength": 0.8}
            if schema >= 16:
                edits["color_grading"]["shadows"]["luminance"] = -10
                edits["color_grading"]["global"] = {"hue": 300, "saturation": 9, "luminance": -4}
            for input_type in (("hdr_raster", "raw") if schema >= 14 else ("hdr_raster",)):
                with self.subTest(hdr_processing_version=hdr_version, input_type=input_type):
                    self.document = {
                        "schema_version": schema,
                        "processing": {"family": "rawlab_hdr", "version": hdr_version, "quality": "standard"},
                        "input": {"path": "source", "type": input_type},
                        "edits": edits,
                        "output": {"path": "hdr.jpg", "format": "hdr_jpeg", "base_color": "srgb"},
                    }
                    self.write_recipe()
                    transfer = self.envelope(self.run_cli("--recipe", self.recipe, "--print-transfer", "--json"),
                                             "print_transfer")["result"]
                    self.assertEqual(transfer["source"]["hdr_processing_version"], hdr_version)
                    keys = set(transfer["values"])
                    for version, fields in introduced.items():
                        if version <= hdr_version:
                            self.assertLessEqual(fields, keys, f"v{version} fields missing at v{hdr_version}")
                        else:
                            self.assertFalse(fields & keys, f"v{version} fields present at v{hdr_version}")
                    self.assertEqual("hdr.camera_development" in transfer["values"], input_type == "raw")
                    request = self.root / f"preset-{hdr_version}-{input_type}.json"
                    request.write_text(json.dumps({
                        "data_dir": str(self.root / f"store-{hdr_version}-{input_type}"),
                        "name": f"HDR v{hdr_version} {input_type}",
                        "is_raw": transfer["source"]["is_raw"],
                        "processing_version": transfer["source"]["processing_version"],
                        "hdr_processing_version": hdr_version,
                        "values": transfer["values"],
                    }), encoding="utf-8")
                    saved = self.envelope(self.run_cli("--save-preset", "--request", request, "--json"), "save_preset")
                    self.assertEqual(saved["result"]["action"], "created")

    def test_print_transfer_carries_processing_version_4_and_5_and_refuses_6(self):
        self.document = {
            "schema_version": 23,
            "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
            "input": {"path": "missing.ARW"},
            "edits": {"exposure": {"mode": "scene"}},
            "raw_detail": "off",
            "output": {"path": "edited.jpg", "format": "jpeg"},
        }
        self.write_recipe()
        transfer = self.envelope(self.run_cli("--recipe", self.recipe, "--print-transfer", "--json"),
                                 "print_transfer")["result"]
        self.assertEqual(transfer["source"]["processing_version"], 4)
        self.assertNotIn("raw_detail", json.dumps(transfer))
        self.document["processing"]["version"] = 5
        self.write_recipe()
        transfer_v5 = self.envelope(self.run_cli("--recipe", self.recipe, "--print-transfer", "--json"),
                                    "print_transfer")["result"]
        self.assertEqual(transfer_v5["source"]["processing_version"], 5)
        self.assertNotIn("raw_detail", json.dumps(transfer_v5))
        del self.document["raw_detail"]
        self.document["schema_version"] = 5
        self.document["processing"]["version"] = 6
        self.write_recipe()
        refused_v6 = self.envelope(self.run_cli("--recipe", self.recipe, "--print-transfer", "--json"),
                                   "print_transfer", "invalid_recipe")
        self.assertIn("processing", refused_v6["error"]["message"])

    def test_print_transfer_strips_local_path_to_filename_only(self):
        cases = [
            ("/Volumes/alice_cli_secret/Photos/摄影样片_🌅.ARW", "摄影样片_🌅.ARW", ("alice_cli_secret", "Photos", "/", "\\")),
            (r"C:\bob_cli_secret\照片\日落🌅.DNG", "日落🌅.DNG", ("bob_cli_secret", "C:", "照片", "/", "\\")),
        ]
        for raw_path, expected_name, forbidden in cases:
            with self.subTest(raw_path=raw_path):
                self.document = {
                    "schema_version": 23,
                    "processing": {"family": "rawlab", "version": 5, "quality": "standard"},
                    "input": {"path": raw_path},
                    "edits": {"exposure": {"ev": 0.75, "mode": "scene"}},
                    "output": {"path": "edited.jpg", "format": "jpeg"},
                }
                self.write_recipe()
                transfer = self.envelope(
                    self.run_cli("--recipe", self.recipe, "--print-transfer", "--json"),
                    "print_transfer",
                )["result"]
                self.assertEqual(transfer["source"]["identifier"], expected_name)
                serialized = json.dumps(transfer, ensure_ascii=False)
                for token in forbidden:
                    self.assertNotIn(token, serialized)
                self.assertAlmostEqual(transfer["values"]["light.exposure"], 0.75, places=6)

    def test_hdr_oversized_long_edge_is_an_argument_error(self):
        capabilities = self.envelope(self.run_cli("--capabilities", "--json"), "capabilities")["result"]
        if 14 not in capabilities["recipe_versions"]:
            self.skipTest("CLI runtime has no HDR v14 capability")
        self.document = {
            "schema_version": 14,
            "processing": {"family": "rawlab_hdr", "version": 7, "quality": "standard"},
            "input": {"path": str(pathlib.Path(__file__).parent / "fixtures/bayer-demosaic.dng"), "type": "raw"},
            "edits": {"exposure": {"ev": 0}, "white_balance": {"mode": "relative"}},
            "output": {"path": "hdr.jpg", "format": "hdr_jpeg", "base_color": "srgb"},
        }
        self.write_recipe()
        for mode in (("--preview", self.root / "preview.png"), ("--analyze",)):
            with self.subTest(mode=mode[0]):
                error = self.envelope(self.run_cli("--recipe", self.recipe, *mode, "--long-edge", "70000", "--json"),
                                      error="invalid_argument")["error"]
                self.assertEqual(error["status"], 1)
                self.assertFalse((self.root / "preview.png").exists())

    def test_lens_database_validation_flag_order(self):
        self.write_recipe()
        for groups in itertools.permutations((("--recipe", self.recipe), ("--lens-database", self.root / "lenses.xml"), ("--print-recipe",))):
            arguments = [item for group in groups for item in group]
            with self.subTest(arguments=arguments):
                process = self.run_cli(*arguments)
                self.assertEqual(process.returncode, 0, process.stderr)
                self.assertEqual(json.loads(process.stdout)["schema_version"], 1)

    def test_validation_retains_unicode_relative_paths(self):
        self.document["input"]["path"] = "样片/日落 🌅.ARW"
        self.document["output"]["path"] = "导出/调色 📷.png"
        self.document["output"]["format"] = "png"
        self.write_recipe()
        result = self.envelope(self.run_cli("--recipe", self.recipe, "--print-recipe", "--json", cwd=self.root.parent), "validate_recipe")["result"]
        self.assertEqual(result["input"], self.document["input"])
        self.assertEqual(result["output"]["path"], self.document["output"]["path"])

    def test_legacy_normalization_remains_bare_recipe(self):
        self.write_recipe()
        process = self.run_cli("--recipe", self.recipe, "--print-recipe")
        self.assertEqual(process.returncode, 0, process.stderr)
        result = json.loads(process.stdout)
        self.assertEqual(result["schema_version"], 1)
        self.assertNotIn("protocol_version", result)

    def test_unknown_arguments_are_json_errors(self):
        self.write_recipe()
        for arguments in (
            ("--json", "--unknown"),
            ("--unknown", "--json"),
            ("--capabilities", "--unknown", "--json"),
            ("--recipe", self.recipe, "--unknown", "--json"),
            ("--recipe", self.recipe, "--print-recipe", "--json", "--exposure", "1"),
        ):
            with self.subTest(arguments=arguments):
                self.envelope(self.run_cli(*arguments), error="invalid_argument")

    def test_missing_and_incompatible_arguments(self):
        self.write_recipe()
        for arguments in (
            ("--json",),
            ("--recipe", "--json"),
            ("--json", "--recipe"),
            ("--print-recipe", "--json"),
            ("--capabilities", "unexpected.ARW", "--json"),
            ("--capabilities", "--recipe", self.recipe, "--json"),
            ("--capabilities", "--print-recipe", "--json"),
            ("--recipe", self.recipe, "--no-lut", "--json"),
        ):
            with self.subTest(arguments=arguments):
                self.envelope(self.run_cli(*arguments), error="invalid_argument")
        self.assertFalse((self.root / "edited.jpg").exists())

    def test_missing_recipe_file(self):
        for print_recipe in (False, True):
            arguments = ["--recipe", self.recipe, "--json"]
            if print_recipe:
                arguments.append("--print-recipe")
            with self.subTest(print_recipe=print_recipe):
                self.envelope(self.run_cli(*arguments), "validate_recipe" if print_recipe else "export", "io_error")

    def test_malformed_recipe_is_rejected_before_processing(self):
        target = self.root / "edited.jpg"
        target.write_bytes(b"keep existing output")
        for contents in (b"{", b"[]", json.dumps(self.document).encode() + b"\0junk"):
            self.recipe.write_bytes(contents)
            with self.subTest(contents=contents):
                self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export", "invalid_recipe")
                self.assertEqual(target.read_bytes(), b"keep existing output")
        self.document["edits"]["exposure"].pop("mode")
        self.write_recipe()
        result = self.envelope(self.run_cli("--recipe", self.recipe, "--print-recipe", "--json"), "validate_recipe", "invalid_recipe")
        self.assertIn("edits.exposure.mode", result["error"]["message"])

    def test_missing_input_and_export_flag_order(self):
        self.write_recipe()
        for arguments in (("--recipe", self.recipe, "--json"), ("--json", "--recipe", self.recipe)):
            with self.subTest(arguments=arguments):
                self.envelope(self.run_cli(*arguments, cwd=self.root.parent), "export", "io_error")
                self.assertFalse((self.root / "edited.jpg").exists())

    def create_link(self, alias, source, kind):
        try:
            if kind == "symlink": alias.symlink_to(source)
            else: alias.hardlink_to(source)
        except NotImplementedError as failure:
            self.skipTest(f"{kind} unsupported: {failure}")
        except OSError as failure:
            unavailable = {errno.EACCES, errno.EPERM, errno.ENOSYS,
                           getattr(errno, "ENOTSUP", -1), getattr(errno, "EOPNOTSUPP", -1)}
            if failure.errno in unavailable or getattr(failure, "winerror", None) in {1, 5, 50, 1314}:
                self.skipTest(f"{kind} unavailable: {failure}")
            raise

    def use_raw_fixture(self):
        if RAW is None:
            self.skipTest("real RAW fixture not provided")
        self.create_link(self.root / "photo.DNG", RAW, "symlink")
        self.document["input"]["path"] = "photo.DNG"
        self.document["output"]["size"] = {"mode": "limit_long_edge", "long_edge": 64}

    def test_real_raw_export_resolves_recipe_relative_output(self):
        self.use_raw_fixture()
        self.document["output"] = {
            "path": "调色-result.png", "format": "png",
            "size": {"mode": "limit_long_edge", "long_edge": 64},
        }
        self.write_recipe()
        process = self.run_cli("--json", "--recipe", self.recipe, cwd=self.root.parent)
        result = self.envelope(process, "export")["result"]
        target = self.root / self.document["output"]["path"]
        self.assertTrue(pathlib.Path(result["output_path"]).is_absolute())
        self.assertEqual(pathlib.Path(result["output_path"]).resolve(), target.resolve())
        self.assertEqual(result["format"], "png")
        self.assertTrue(target.is_file())
        self.assertTrue(target.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"))

    def test_real_raw_png_unwritable_destination(self):
        self.use_raw_fixture()
        target = self.root / "output-is-directory.png"
        target.mkdir()
        self.document["output"]["path"] = target.name
        self.document["output"]["format"] = "png"
        self.write_recipe()
        result = self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export", "output_io_error")
        self.assertEqual(result["error"]["status"], 6)
        self.assertTrue(target.is_dir())
        self.assertEqual(list(target.iterdir()), [])

    def test_sources_are_protected_through_output_aliases(self):
        sources = {"recipe": self.recipe, "input": self.root / "source.DNG", "look": self.root / "look.cube"}
        sources["input"].write_bytes(b"read only input")
        sources["look"].write_bytes(b"read only look")
        self.document["input"]["path"] = str(sources["input"])
        self.document["edits"]["look"] = {"path": str(sources["look"])}
        for name, source in sources.items():
            for kind in ("direct", "normalized", "symlink", "hardlink"):
                for preview in (False, True):
                    with self.subTest(source=name, alias=kind, preview=preview):
                        alias = self.root / f"{name}-{kind}-{preview}.png"
                        if kind == "direct": alias = source
                        elif kind == "normalized": alias = source.parent / "unused" / ".." / source.name
                        else: self.create_link(alias, source, kind)
                        self.document["output"]["path"] = str(alias)
                        self.write_recipe()
                        original = {key: value.read_bytes() for key, value in sources.items()}
                        arguments = ["--recipe", self.recipe, "--json"]
                        if preview: arguments += ["--preview", alias]
                        self.envelope(self.run_cli(*arguments), "preview" if preview else "export", "invalid_argument")
                        self.assertEqual(original, {key: value.read_bytes() for key, value in sources.items()})

    def test_real_raw_dng_unwritable_destination(self):
        self.use_raw_fixture()
        target = self.root / "output-is-directory.dng"
        target.mkdir()
        self.document["output"]["path"] = target.name
        self.document["output"]["format"] = "dng"
        self.write_recipe()
        result = self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export", "output_io_error")
        self.assertEqual(result["error"]["status"], 6)
        self.assertTrue(target.is_dir())
        self.assertEqual(list(target.iterdir()), [])

    def test_save_preset_and_sync_photo_edit_cli_subcommands(self):
        data_dir = self.root / "gui-data"
        preset_req = self.root / "preset_req.json"
        preset_req.write_text(
            json.dumps({
                "data_dir": str(data_dir),
                "name": "CLI Look",
                "is_raw": True,
                "processing_version": 3,
                "values": {"light.exposure": 0.5, "looks.reference": {"kind": "builtin", "id": "classic_chrome"}},
            }),
            encoding="utf-8",
        )
        saved_env = self.envelope(self.run_cli("--save-preset", "--request", preset_req, "--json"), "save_preset")
        self.assertEqual(saved_env["result"]["action"], "created")
        self.assertEqual(saved_env["result"]["name"], "CLI Look")
        self.assertTrue((data_dir / "Presets" / "presets.json").is_file())

        preset_req2 = self.root / "preset_req2.json"
        preset_req2.write_text(
            json.dumps({
                "data_dir": str(data_dir),
                "name": "CLI Look Direct",
                "values": {"light.exposure": 0.25},
            }),
            encoding="utf-8",
        )
        direct_proc = self.run_cli("--save-preset", "--request", preset_req2)
        self.assertEqual(direct_proc.returncode, 0, direct_proc.stderr)
        direct_json = json.loads(direct_proc.stdout)
        self.assertEqual(direct_json["protocol_version"], 1)
        self.assertEqual(direct_json["action"], "created")

        bad_arg = self.run_cli("--save-preset", "--json")
        self.assertEqual(bad_arg.returncode, 2)
        self.envelope(bad_arg, "save_preset", "invalid_argument")

        missing_req = self.run_cli("--save-preset", "--request", self.root / "missing.json", "--json")
        self.assertEqual(missing_req.returncode, 3)
        self.envelope(missing_req, "save_preset", "io_error")

        photo = self.root / "sample.jpg"
        photo.write_bytes(b"fake-jpg")
        sync_req = self.root / "sync_req.json"
        sync_req.write_text(
            json.dumps({
                "data_dir": str(data_dir),
                "photo_path": str(photo),
                "is_raster": True,
                "adjustments": {"exposure": 0.75, "white_balance_mode": "relative", "temperature": 6200, "tint": 5},
                "film_id": "builtin:classic_chrome",
            }),
            encoding="utf-8",
        )
        sync_proc = self.run_cli("--sync-photo-edit", "--request", sync_req, "--json")
        if _IS_DESKTOP_GUI_SYNC:
            sync_env = self.envelope(sync_proc, "sync_photo_edit")
            self.assertEqual(sync_env["result"]["action"], "created")
            self.assertEqual(sync_env["result"]["filmID"], "builtin:classic_chrome")
            self.assertTrue((data_dir / "Edits" / "edits.json").is_file())
        else:
            self.assertEqual(sync_proc.returncode, 4)
            self.envelope(sync_proc, "sync_photo_edit", "unsupported")

    def test_v20_print_transfer_save_preset_and_sync_photo_edit(self):
        dng_src = pathlib.Path(__file__).parent / "fixtures" / "linear-uncompressed.dng"
        sel_bands = {
            b: {"cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0}
            for b in ("reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks")
        }
        sel_bands["reds"] = {"cyan": -12.0, "magenta": 6.5, "yellow": 4.0, "black": 0.0}
        bw_mixer = {"red": 20.0, "orange": 15.0, "yellow": 8.0, "green": -10.0, "aqua": -22.0, "blue": -30.0, "purple": 5.0, "magenta": 4.0}
        swatches = [{
            "src_hue": 21.0, "src_saturation": 0.30, "src_luminance": 0.70,
            "hue_shift": -2.5, "saturation_shift": -6.0, "luminance_shift": 1.5,
            "variance": -28.0, "range": 50.0, "hue_range": 45.0, "sat_range": 50.0, "lum_range": 50.0, "enabled": True,
        }]

        photo_link = self.root / "input.dng"
        photo_link.write_bytes(dng_src.read_bytes())
        v20_recipe = self.root / "recipe_v20.json"
        v20_recipe.write_text(json.dumps({
            "schema_version": 20,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": photo_link.name, "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.25, "brightness": 1.0},
                "white_balance": {"mode": "camera"},
                "color": {
                    "calibration": {
                        "shadow_tint": -9.0, "red_hue": 6.0, "red_saturation": 11.0,
                        "green_hue": -4.0, "green_saturation": 3.5, "blue_hue": -8.0, "blue_saturation": 12.0,
                    },
                    "point_color": {"swatches": swatches},
                    "selective_color": {"method": "absolute", "bands": sel_bands},
                    "bw": {"enabled": True, "mixer": bw_mixer},
                },
                "detail": {"sharpening": 0.3, "luminance_v2": True, "sharpening_radius": 1.35, "sharpening_detail": 38.0, "sharpening_masking": 58.0},
                "effects": {
                    "texture": -0.18,
                    "grain_tone_curve": "negative_asymmetric",
                    "grain_format_preset": "120",
                    "halation": {"amount": 22.0, "threshold": 80.0, "radius": 42.0, "hue": -8.0},
                    "bloom": {"amount": 16.0, "threshold": 72.0, "radius": 48.0},
                },
                "lens_correction": {
                    "distortion": False, "tca": False, "vignetting": False, "auto_crop": True, "profile_id": None,
                    "defringe_purple_amount": 5.5, "defringe_purple_hue": 40.0,
                    "defringe_green_amount": 3.0, "defringe_green_hue": 60.0,
                },
            },
            "output": {"path": "unused.png", "format": "png"},
        }), encoding="utf-8")

        pt = self.envelope(self.run_cli("--recipe", v20_recipe, "--print-transfer", "--json"), "print_transfer")["result"]
        vals = pt["values"]
        self.assertAlmostEqual(vals["effects.texture"], -18.0, places=3)
        self.assertEqual(vals["effects.grain.tone_curve"], "negative_asymmetric")
        self.assertEqual(vals["effects.grain.format_preset"], "120")
        self.assertEqual(vals["detail.sharpening.luminance_v2"], True)
        self.assertAlmostEqual(vals["detail.sharpening.masking"], 58.0, places=3)
        self.assertAlmostEqual(vals["geometry.lens.defringe_purple_amount"], 5.5, places=3)

        data_dir = self.root / "gui-v20"
        preset_req = self.root / "v20_preset_req.json"
        preset_req.write_text(json.dumps({
            "data_dir": str(data_dir),
            "name": "CLI V20 Master",
            "is_raw": pt["source"]["is_raw"],
            "processing_version": pt["source"]["processing_version"],
            "values": vals,
        }), encoding="utf-8")
        preset_env = self.envelope(self.run_cli("--save-preset", "--request", preset_req, "--json"), "save_preset")
        self.assertEqual(preset_env["result"]["action"], "created")
        saved_vals = json.loads((data_dir / "Presets" / "presets.json").read_text(encoding="utf-8"))["presets"][0]["payload"]["values"]
        self.assertEqual(saved_vals["color.point_color"]["swatches"][0]["variance"], vals["color.point_color"]["swatches"][0]["variance"])

        photo = self.root / "sample_v20.dng"
        photo.write_bytes(dng_src.read_bytes())
        sync_req = self.root / "v20_sync.json"
        sync_req.write_text(json.dumps({
            "data_dir": str(data_dir),
            "photo_path": str(photo),
            "is_raster": True,
            "film_id": "builtin:astia",
            "adjustments": {
                "texture": 25.0,
                "calibration": {"shadow_tint": -10.0},
                "point_color": {"swatches": swatches},
                "selective_color": {"method": "absolute", "bands": sel_bands},
                "bw": {"enabled": True, "mixer": bw_mixer},
                "sharpen_v2": {"luminance_v2": True, "masking": 60.0},
                "film_optics": {"halation_amount": 20.0},
                "photo_effects": {"grain_tone_curve": "negative_asymmetric", "grain_format_preset": "135"},
                "lens_correction": {"defringe_purple_amount": 4.5, "defringe_purple_hue": 42.0},
            },
        }), encoding="utf-8")
        sync_proc = self.run_cli("--sync-photo-edit", "--request", sync_req, "--json")
        if not _IS_DESKTOP_GUI_SYNC:
            self.assertEqual(sync_proc.returncode, 4)
            return
        sync_env = self.envelope(sync_proc, "sync_photo_edit")
        photo_key = sync_env["result"]["photo_path"]
        edits_file = data_dir / "Edits" / "edits.json"
        doc = json.loads(edits_file.read_text(encoding="utf-8"))

        if _IS_POSIX_GUI_SYNC:
            st = doc["records"][photo_key]["state"]["settings"]
            st["hdr"] = {"mode": "hdr"}
            st["aiDenoiseEnabled"] = True
            st["aiDenoiseStrength"] = 80.0
            st["lutID"] = "builtin:astia"
            st["futureUnknown"] = {"v": 15}
        else:
            st = doc["Records"][photo_key]["Settings"]
            st["HDR"] = {"Mode": "hdr"}
            st["AIDenoiseEnabled"] = True
            st["aiDenoiseStrength"] = 80.0
            st["lutID"] = "builtin:astia"
            st["FutureUnknown"] = {"v": 15}
        edits_file.write_text(json.dumps(doc), encoding="utf-8")

        reset_req = self.root / "v20_reset.json"
        reset_req.write_text(json.dumps({
            "data_dir": str(data_dir),
            "photo_path": str(photo),
            "is_raster": True,
            "adjustments": {
                "texture": 0.0,
                "calibration": None,
                "point_color": None,
                "selective_color": None,
                "bw": None,
                "sharpen_v2": {"luminance_v2": False, "radius": 1.0, "detail": 25.0, "masking": 0.0},
                "film_optics": None,
            },
        }), encoding="utf-8")
        self.envelope(self.run_cli("--sync-photo-edit", "--request", reset_req, "--json"), "sync_photo_edit")
        after = json.loads(edits_file.read_text(encoding="utf-8"))
        if _IS_POSIX_GUI_SYNC:
            st2 = after["records"][photo_key]["state"]["settings"]
            for k in ("atmosphere", "cameraCalibration", "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics"):
                self.assertNotIn(k, st2)
            self.assertEqual(st2["hdr"], {"mode": "hdr"})
            self.assertTrue(st2["aiDenoiseEnabled"])
            self.assertEqual(st2["aiDenoiseStrength"], 80.0)
            self.assertEqual(st2["lutID"], "builtin:astia")
            self.assertEqual(st2["futureUnknown"], {"v": 15})
        else:
            st2 = after["Records"][photo_key]["Settings"]
            for k in ("Atmosphere", "CameraCalibration", "PointColor", "SelectiveColor", "BwMixer", "SharpenV2", "FilmOptics"):
                self.assertNotIn(k, st2)
            self.assertEqual(st2["HDR"], {"Mode": "hdr"})
            self.assertTrue(st2["AIDenoiseEnabled"])
            self.assertEqual(st2["aiDenoiseStrength"], 80.0)
            self.assertEqual(st2["lutID"], "builtin:astia")
            self.assertEqual(st2["FutureUnknown"], {"v": 15})

    def test_v21_analog_print_transfer_and_save_preset_round_trip(self):
        dng_src = pathlib.Path(__file__).parent / "fixtures" / "linear-uncompressed.dng"
        diff_obj = {
            "enabled": True,
            "family": "Black Pro-Mist",
            "preset": "Quarter",
            "intensity": 1.25,
            "focal_mm": 50.0,
            "edge_mode": "repeated",
            "edge_gain": 1.15,
            "highlight_boost_ev": 0.5,
            "highlight_recovery": {"enabled": True, "radius": 10.0, "saturation": 1.75, "clip_start": 1.0},
        }
        film_obj = {
            "enabled": True,
            "stock": "Portra 400",
            "print_profile": "Kodak 2383",
            "format": "35mm",
            "strength": 0.85,
            "exposure_ev": 0.25,
            "halation": {"enabled": True, "amount": 0.75, "threshold_ev": 1.4, "radius_scale": 1.2, "amber_ratio": 0.3},
            "grain": {"enabled": False, "amount": 0.8, "iso": 400.0, "chroma_coupling": 0.5, "exposure_coupling": 1.1, "seed": 42},
            "lab": {"vibrance": 0.15, "density": -0.1, "separation": 0.2},
            "acutance": {"enabled": True, "amount": 0.25, "radius": 1.5, "ringing": 0.25},
        }
        v21_recipe = self.root / "v21_analog.json"
        v21_recipe.write_text(json.dumps({
            "schema_version": 21,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng_src), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0, "brightness": 1.0},
                "white_balance": {"mode": "camera"},
                "optical_diffusion": diff_obj,
                "film_emulsion": film_obj,
            },
            "output": {"path": "unused.png", "format": "png"},
        }), encoding="utf-8")

        pt = self.envelope(self.run_cli("--recipe", v21_recipe, "--print-transfer", "--json"), "print_transfer")["result"]
        vals = pt["values"]
        self.assertEqual(vals["looks.optical_diffusion"], diff_obj)
        self.assertEqual(vals["looks.film_emulsion"], film_obj)

        data_dir = self.root / "gui-v21"
        preset_req = self.root / "v21_preset_req.json"
        preset_req.write_text(json.dumps({
            "data_dir": str(data_dir),
            "name": "CLI V21 Analog",
            "is_raw": pt["source"]["is_raw"],
            "processing_version": pt["source"]["processing_version"],
            "values": vals,
        }), encoding="utf-8")
        preset_env = self.envelope(self.run_cli("--save-preset", "--request", preset_req, "--json"), "save_preset")
        self.assertEqual(preset_env["result"]["action"], "created")
        saved_vals = json.loads((data_dir / "Presets" / "presets.json").read_text(encoding="utf-8"))["presets"][0]["payload"]["values"]
        self.assertEqual(saved_vals["looks.optical_diffusion"], diff_obj)
        self.assertEqual(saved_vals["looks.film_emulsion"], film_obj)

        v21_empty = self.root / "v21_empty.json"
        v21_empty.write_text(json.dumps({
            "schema_version": 21,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng_src), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0, "brightness": 1.0},
                "white_balance": {"mode": "camera"},
            },
            "output": {"path": "unused.png", "format": "png"},
        }), encoding="utf-8")
        pt_empty = self.envelope(self.run_cli("--recipe", v21_empty, "--print-transfer", "--json"), "print_transfer")["result"]
        self.assertIsNone(pt_empty["values"]["looks.optical_diffusion"])
        self.assertIsNone(pt_empty["values"]["looks.film_emulsion"])

    def test_v22_masks_spot_heal_validation_transfer_sync_and_render(self):
        dng_src = pathlib.Path(__file__).parent / "fixtures" / "linear-uncompressed.dng"
        photo = self.root / "v22_input.dng"
        photo.write_bytes(dng_src.read_bytes())

        local_masks = {
            "layers": [{
                "id": "layer-all-6",
                "name": "All 6 Components",
                "enabled": True,
                "inverted": False,
                "amount": 90.0,
                "components": [
                    {
                        "id": "lin",
                        "kind": "linear_gradient",
                        "op": "add",
                        "enabled": True,
                        "inverted": False,
                        "opacity": 100.0,
                        "linear": {"start": {"x": 0.5, "y": 0.0}, "end": {"x": 0.5, "y": 0.8}, "feather": 85.0},
                    },
                    {
                        "id": "rad",
                        "kind": "radial_gradient",
                        "op": "add",
                        "enabled": True,
                        "inverted": False,
                        "opacity": 75.0,
                        "radial": {"center": {"x": 0.5, "y": 0.5}, "radius_x": 0.35, "radius_y": 0.25, "rotation_deg": 15.0, "feather": 50.0, "midpoint": 55.0},
                    },
                    {
                        "id": "br",
                        "kind": "brush",
                        "op": "add",
                        "enabled": True,
                        "inverted": False,
                        "opacity": 100.0,
                        "brush": {
                            "strokes": [
                                {"radius": 0.08, "feather": 40.0, "flow": 90.0, "density": 100.0, "auto_mask": True, "erase": False, "points": [{"x": 0.25, "y": 0.5}, {"x": 0.35, "y": 0.5}]},
                                {"radius": 0.04, "feather": 20.0, "flow": 100.0, "density": 100.0, "auto_mask": False, "erase": True, "points": [{"x": 0.3, "y": 0.5}]},
                            ]
                        },
                    },
                    {
                        "id": "lum",
                        "kind": "luminance_range",
                        "op": "intersect",
                        "enabled": True,
                        "inverted": False,
                        "opacity": 100.0,
                        "luminance_range": {"low": 0.1, "high": 0.9, "low_feather": 0.05, "high_feather": 0.05},
                    },
                    {
                        "id": "col",
                        "kind": "color_range",
                        "op": "add",
                        "enabled": True,
                        "inverted": False,
                        "opacity": 60.0,
                        "color_range": {"src_hue": 30.0, "src_saturation": 0.4, "src_luminance": 0.6, "range": 50.0, "hue_range": 45.0, "sat_range": 50.0, "lum_range": 60.0},
                    },
                    {
                        "id": "lsp",
                        "kind": "low_sat_protect",
                        "op": "subtract",
                        "enabled": True,
                        "inverted": False,
                        "opacity": 100.0,
                        "low_sat_protect": {"threshold": 0.3, "feather": 0.2, "strength": 70.0},
                    },
                ],
                "adjustments": {
                    "exposure_ev": 0.35,
                    "contrast": 0.15,
                    "highlights": -0.1,
                    "shadows": 0.2,
                    "black_point": -0.05,
                    "white_point": 0.05,
                    "temperature": 12.0,
                    "tint": -4.0,
                    "tone_curve": {"mode": "custom", "points": [[0.0, 0.02], [0.5, 0.55], [1.0, 0.98]]},
                    "saturation": 0.1,
                    "hue_shift": 5.0,
                    "texture": 0.2,
                    "clarity": 0.15,
                    "dehaze": 0.1,
                    "sharpening": 0.25,
                    "denoise": 0.15,
                },
            }]
        }
        spot_heal = {
            "items": [
                {
                    "id": "sh-auto-circle",
                    "mode": "heal",
                    "shape": "circle",
                    "source_mode": "auto",
                    "enabled": True,
                    "radius": 0.03,
                    "feather": 50.0,
                    "opacity": 100.0,
                    "target": {"x": 0.7, "y": 0.5},
                },
                {
                    "id": "sh-manual-stroke",
                    "mode": "clone",
                    "shape": "stroke",
                    "source_mode": "manual",
                    "enabled": True,
                    "radius": 0.02,
                    "feather": 35.0,
                    "opacity": 95.0,
                    "target": {"x": 0.25, "y": 0.25},
                    "source": {"x": 0.75, "y": 0.75},
                    "points": [{"x": 0.25, "y": 0.25}, {"x": 0.35, "y": 0.28}],
                },
            ]
        }

        v22_recipe = self.root / "recipe_v22.json"
        v22_doc = {
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": photo.name, "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.1, "brightness": 1.0},
                "white_balance": {"mode": "camera"},
                "local_masks": local_masks,
                "spot_heal": spot_heal,
            },
            "output": {"path": str(self.root / "v22_export_1.png"), "format": "png"},
        }
        v22_recipe.write_text(json.dumps(v22_doc), encoding="utf-8")

        validated = self.envelope(self.run_cli("--recipe", v22_recipe, "--print-recipe", "--json"), "validate_recipe")["result"]
        self.assertEqual(validated["schema_version"], 22)
        self.assertEqual(len(validated["edits"]["local_masks"]["layers"][0]["components"]), 6)
        self.assertEqual(len(validated["edits"]["spot_heal"]["items"]), 2)

        prev_1 = self.root / "v22_prev_1.png"
        prev_2 = self.root / "v22_prev_2.png"
        self.envelope(self.run_cli("--recipe", v22_recipe, "--preview", prev_1, "--long-edge", "128", "--json"), "preview")
        self.envelope(self.run_cli("--recipe", v22_recipe, "--preview", prev_2, "--long-edge", "128", "--json"), "preview")
        self.assertEqual(prev_1.read_bytes(), prev_2.read_bytes())

        self.envelope(self.run_cli("--recipe", v22_recipe, "--json"), "export")
        v22_doc["output"]["path"] = str(self.root / "v22_export_2.png")
        v22_recipe.write_text(json.dumps(v22_doc), encoding="utf-8")
        self.envelope(self.run_cli("--recipe", v22_recipe, "--json"), "export")
        self.assertEqual((self.root / "v22_export_1.png").read_bytes(), (self.root / "v22_export_2.png").read_bytes())

        pt = self.envelope(self.run_cli("--recipe", v22_recipe, "--print-transfer", "--json"), "print_transfer")["result"]
        self.assertIn("local_masks", pt)
        self.assertIn("spot_heal", pt)
        self.assertEqual(len(pt["local_masks"]["layers"][0]["components"]), 6)
        self.assertEqual(len(pt["spot_heal"]["items"]), 2)

        over_layers = json.loads(json.dumps(v22_doc))
        over_layers["edits"]["local_masks"]["layers"] = [
            {"id": f"l{i}", "enabled": True, "components": [], "adjustments": {"exposure_ev": 0.1}}
            for i in range(17)
        ]
        bad_layers_path = self.root / "v22_17layers.json"
        bad_layers_path.write_text(json.dumps(over_layers), encoding="utf-8")
        self.envelope(self.run_cli("--recipe", bad_layers_path, "--print-recipe", "--json"), "validate_recipe", "invalid_recipe")

        bad_radius = json.loads(json.dumps(v22_doc))
        bad_radius["edits"]["spot_heal"]["items"][0]["radius"] = 0.0001
        bad_radius_path = self.root / "v22_badradius.json"
        bad_radius_path.write_text(json.dumps(bad_radius), encoding="utf-8")
        self.envelope(self.run_cli("--recipe", bad_radius_path, "--print-recipe", "--json"), "validate_recipe", "invalid_recipe")

        capabilities = self.envelope(self.run_cli("--capabilities", "--json"), "capabilities")["result"]
        if 19 in capabilities["recipe_versions"]:
            hdr_bad = {
                "schema_version": 19,
                "processing": {"family": "rawlab_hdr", "version": 10, "quality": "standard"},
                "input": {"path": photo.name, "type": "raw"},
                "edits": {
                    "exposure": {"ev": 0.0},
                    "white_balance": {"mode": "relative"},
                    "local_masks": local_masks,
                },
                "output": {"path": str(self.root / "hdr_bad.jpg"), "format": "hdr_jpeg", "base_color": "srgb"},
            }
            hdr_bad_path = self.root / "hdr_v22_bad.json"
            hdr_bad_path.write_text(json.dumps(hdr_bad), encoding="utf-8")
            self.envelope(self.run_cli("--recipe", hdr_bad_path, "--print-recipe", "--json"), "validate_recipe", "invalid_recipe")

        if _IS_DESKTOP_GUI_SYNC:
            data_dir = self.root / "gui-v22"
            sync_req = self.root / "v22_sync.json"
            sync_req.write_text(json.dumps({
                "data_dir": str(data_dir),
                "photo_path": str(photo),
                "is_raster": False,
                "adjustments": {"local_masks": local_masks, "spot_heal": spot_heal},
            }), encoding="utf-8")
            sync_env = self.envelope(self.run_cli("--sync-photo-edit", "--request", sync_req, "--json"), "sync_photo_edit")
            photo_key = sync_env["result"]["photo_path"]
            edits_file = data_dir / "Edits" / "edits.json"
            doc = json.loads(edits_file.read_text(encoding="utf-8"))
            if _IS_POSIX_GUI_SYNC:
                st = doc["records"][photo_key]["state"]["settings"]
                self.assertEqual(st["schemaVersion"], 22)
                self.assertEqual(len(st["localMasks"]["layers"]), 1)
                self.assertEqual(len(st["spotHeal"]["items"]), 2)
            else:
                st = doc["Records"][photo_key]["Settings"]
                self.assertEqual(st["SchemaVersion"], 22)
                self.assertEqual(len(st["LocalMasks"]["layers"]), 1)
                self.assertEqual(len(st["SpotHeal"]["items"]), 2)

            reset_req = self.root / "v22_reset.json"
            reset_req.write_text(json.dumps({
                "data_dir": str(data_dir),
                "photo_path": str(photo),
                "is_raster": False,
                "adjustments": {"local_masks": None, "spot_heal": None},
            }), encoding="utf-8")
            self.envelope(self.run_cli("--sync-photo-edit", "--request", reset_req, "--json"), "sync_photo_edit")
            after = json.loads(edits_file.read_text(encoding="utf-8"))
            if _IS_POSIX_GUI_SYNC:
                st2 = after["records"][photo_key]["state"]["settings"]
                self.assertNotIn("localMasks", st2)
                self.assertNotIn("spotHeal", st2)
                self.assertNotIn("schemaVersion", st2)
            else:
                st2 = after["Records"][photo_key]["Settings"]
                self.assertNotIn("LocalMasks", st2)
                self.assertNotIn("SpotHeal", st2)
                self.assertNotIn("SchemaVersion", st2)

    def test_v28_raster_mask_transfer_sync_and_render(self):
        photo = self.root / "v28_input.dng"
        photo.write_bytes((pathlib.Path(__file__).parent / "fixtures" / "linear-uncompressed.dng").read_bytes())
        width, height = 64, 48
        mask = bytes(255 if x >= width // 2 else 0 for _ in range(height) for x in range(width))
        raster = {
            "width": width, "height": height, "encoding": "zlib-r8",
            "data": base64.b64encode(zlib.compress(mask, 9)).decode("ascii"),
            "source": "apple-vision/subject/1",
        }
        local_masks = {"layers": [{
            "id": "subject",
            "components": [{"kind": "raster", "op": "add", "raster": raster}],
            "adjustments": {"exposure_ev": -2.0},
        }]}
        doc = {
            "schema_version": 28,
            "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
            "input": {"path": photo.name, "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0, "brightness": 1.0},
                "white_balance": {"mode": "camera"},
            },
            "output": {"path": str(self.root / "v28_export.png"), "format": "png"},
        }
        recipe = self.root / "recipe_v28.json"

        def preview(name, masks):
            doc["edits"].pop("local_masks", None)
            if masks is not None:
                doc["edits"]["local_masks"] = masks
            recipe.write_text(json.dumps(doc), encoding="utf-8")
            out = self.root / name
            self.envelope(self.run_cli("--recipe", recipe, "--preview", out, "--long-edge", "128", "--json"), "preview")
            return out.read_bytes()

        plain = preview("v28_plain.png", None)
        masked = preview("v28_masked.png", local_masks)
        self.assertTrue(plain != masked, "the raster mask must change the preview")
        self.assertTrue(masked == preview("v28_masked_again.png", local_masks), "rendering must be repeatable")

        # 只存右边一块，和存整张画出来相同，裁切和旋转后也一样。
        part = json.loads(json.dumps(local_masks))
        left = width // 2 - 2
        part_raster = part["layers"][0]["components"][0]["raster"]
        part_raster.update(width=width - left, rect=[left / width, 0, 1, 1], data=base64.b64encode(zlib.compress(
            b"".join(mask[y * width + left:(y + 1) * width] for y in range(height)), 9)).decode("ascii"))
        turned = {"crop": {"x": 0.1, "y": 0.2, "width": 0.7, "height": 0.6}, "quarter_turns": 1, "flip_horizontal": True, "straighten_degrees": 7.5}
        for geometry, gray in (({}, plain), (turned, None)):
            doc["edits"]["geometry"] = geometry
            for feather in (0, 30):
                for masks in (local_masks, part):
                    masks["layers"][0]["components"][0]["raster"]["feather"] = feather
                self.assertTrue(preview("v28_rect.png", part) == preview("v28_whole.png", local_masks), f"{geometry} {feather}")
                self.assertTrue(preview("v28_rect.png", part) != (gray or preview("v28_gray.png", None)), "the mask is visible")
        del doc["edits"]["geometry"], raster["feather"], part_raster["feather"]
        preview("v28_rect.png", part)
        transfer = self.envelope(self.run_cli("--recipe", recipe, "--print-transfer", "--json"), "print_transfer")["result"]
        self.assertEqual(transfer["local_masks"]["layers"][0]["components"][0]["raster"], part_raster)
        preview("v28_masked_again.png", local_masks)

        transfer = self.envelope(self.run_cli("--recipe", recipe, "--print-transfer", "--json"), "print_transfer")["result"]
        self.assertEqual(transfer["local_masks"]["layers"][0]["components"][0]["raster"], raster)

        if not _IS_DESKTOP_GUI_SYNC:
            return
        data_dir = self.root / "gui-v28"

        def sync(adjustments, error=None):
            request = self.root / "v28_sync.json"
            request.write_text(json.dumps({
                "data_dir": str(data_dir), "photo_path": str(photo), "is_raster": False, "adjustments": adjustments,
            }), encoding="utf-8")
            result = self.run_cli("--sync-photo-edit", "--request", request, "--json")
            if error is not None:
                self.envelope(result, "sync_photo_edit", error)
                return None
            photo_key = self.envelope(result, "sync_photo_edit")["result"]["photo_path"]
            saved = json.loads((data_dir / "Edits" / "edits.json").read_text(encoding="utf-8"))
            if _IS_POSIX_GUI_SYNC:
                settings = saved["records"][photo_key]["state"]["settings"]
                return settings.get("schemaVersion"), settings.get("localMasks")
            settings = saved["Records"][photo_key]["Settings"]
            return settings.get("SchemaVersion"), settings.get("LocalMasks")

        spot_heal = {"items": [{
            "id": "s1", "mode": "heal", "shape": "circle", "source_mode": "auto", "radius": 0.03, "target": {"x": 0.7, "y": 0.5},
        }]}
        brush_free = {"layers": [{
            "id": "lum",
            "components": [{"kind": "luminance_range", "op": "add",
                            "luminance_range": {"low": 0.2, "high": 0.8, "low_feather": 0.1, "high_feather": 0.1}}],
            "adjustments": {"exposure_ev": 0.5},
        }]}
        version, saved_masks = sync({"local_masks": local_masks})
        self.assertEqual(version, 28)
        self.assertEqual(saved_masks["layers"][0]["components"][0]["raster"], raster)
        version, saved_masks = sync({"spot_heal": spot_heal})
        self.assertEqual(version, 28)
        self.assertEqual(saved_masks["layers"][0]["components"][0]["raster"], raster)
        self.assertLess(sync({"local_masks": brush_free})[0], 28)
        self.assertEqual(sync({"local_masks": local_masks})[0], 28)

        broken = json.loads(json.dumps(local_masks))
        broken["layers"][0]["components"][0]["raster"]["width"] = width - 1
        sync({"local_masks": broken}, "invalid_argument")

    @unittest.skipUnless(_IS_DESKTOP_GUI_SYNC, "desktop edit store")
    def test_agents_edit_image_masks_without_carrying_their_data(self):
        photo = self.root / "masked.dng"
        photo.write_bytes((pathlib.Path(__file__).parent / "fixtures" / "linear-uncompressed.dng").read_bytes())
        data_dir = self.root / "gui-masked"
        edits_file = data_dir / "Edits" / "edits.json"
        posix = _IS_POSIX_GUI_SYNC

        def raster(seed):
            side = 300
            pixels = b"".join(hashlib.sha256(f"{seed}-{i}".encode()).digest() for i in range(side * side // 32 + 1))
            node = {
                "width": side, "height": side, "encoding": "zlib-r8", "source": f"apple-vision/subject/{seed}",
                "data": base64.b64encode(zlib.compress(pixels[:side * side], 1)).decode("ascii"),
            }
            return {**node, "rect": [0.125, 0.25, 0.75, 1.0]} if seed == 2 else node

        def component(component_id, seed):
            return {"id": component_id, "kind": "raster", "op": "add", "enabled": True, "inverted": False,
                    "opacity": 100.0, "raster": raster(seed)}

        full = {"layers": [
            {"id": "subject", "components": [component("person", 1), component("dog", 2)], "adjustments": {"exposure_ev": 0.5}},
            {"id": "sky", "components": [component("person", 3)], "adjustments": {"exposure_ev": -0.5}},
        ]}

        def request(flag, payload, error=None):
            path = self.root / "masked_request.json"
            path.write_text(json.dumps({"data_dir": str(data_dir), **payload}), encoding="utf-8")
            result = self.run_cli(flag, "--request", path, "--json")
            command = flag.lstrip("-").replace("-", "_")
            if error is None:
                return self.envelope(result, command)["result"], result.stdout
            message = self.envelope(result, command, "invalid_argument")["error"]["message"]
            self.assertIn(error, message)
            return None, message

        def sync(masks, error=None):
            before = edits_file.read_bytes() if edits_file.exists() else None
            result, _ = request("--sync-photo-edit", {
                "photo_path": str(photo), "is_raster": False, "auto_snapshot": False, "adjustments": {"local_masks": masks},
            }, error)
            if error is not None:
                self.assertEqual(edits_file.read_bytes(), before, "a refused edit must change nothing")
                return None
            saved = json.loads(edits_file.read_text(encoding="utf-8"))["records" if posix else "Records"][result["photo_path"]]
            return saved["state"]["settings"]["localMasks"] if posix else saved["Settings"]["LocalMasks"]

        def rasters(masks):
            return {(layer["id"], item["id"]): item["raster"]
                    for layer in masks["layers"] for item in layer["components"] if item["kind"] == "raster"}

        def edited(change):
            masks = json.loads(json.dumps(listed))
            change(masks["layers"])
            return masks

        stored = sync(full)
        expected = rasters(full)
        self.assertEqual(rasters(stored), expected)
        photo_key = next(iter(json.loads(edits_file.read_text(encoding="utf-8"))["records" if posix else "Records"]))

        snapshot = {"photo_key": photo_key, "rendition": "sdr"}
        created, reply = request("--snapshots-create", {
            **snapshot, "name": "Base", "payload": {"settings": {"settingsVersion": 2, "localMasks": stored}}})
        self.assertLess(len(reply), len(expected["sky", "person"]["data"]), "the create reply must not carry a mask")
        listed = created["payload"]["settings"]["localMasks"]
        for raster_node in rasters(listed).values():
            self.assertEqual(set(raster_node) - {"rect"}, {"width", "height", "encoding", "source"})
        got, _ = request("--snapshots-get", {"snapshot_id": created["snapshot_id"]})
        self.assertEqual(rasters(got["snapshot"]["payload"]["settings"]["localMasks"]), expected)

        for index in range(44):
            spelling = {0: "LocalMasks", 1: "local_masks", 2: "local_masks"}.get(index, "localMasks")
            payload = {"settings": {"settingsVersion": 2, spelling: listed}}
            body = {"payload": payload} if index % 2 else {"payload_json": json.dumps(payload)}
            made, _ = request("--snapshots-create", {**snapshot, "name": f"Copy {index}", **body})
            if index in (0, 1, 2, 43):
                got, _ = request("--snapshots-get", {"snapshot_id": made["snapshot_id"]})
                settings = got["snapshot"]["payload"]["settings"]
                self.assertEqual([key for key in settings if "asks" in key], ["localMasks"], "restoring reads only this key")
                self.assertEqual(rasters(settings["localMasks"]), expected)
        renamed, _ = request("--snapshots-rename", {"snapshot_id": made["snapshot_id"], "name": "Renamed"})
        self.assertNotIn("data", rasters(renamed["payload"]["settings"]["localMasks"])["sky", "person"])
        listing, reply = request("--snapshots-list", {"photo_key": photo_key, "rendition": ""})
        self.assertEqual(len(listing["snapshots"]), 45)
        self.assertLess(len(reply), len(expected["sky", "person"]["data"]) * 2, "45 snapshots must not carry their masks")
        foreign = json.loads(json.dumps(listed))
        foreign["layers"][0]["id"] = "other"
        for spelling in ("localMasks", "LocalMasks", "local_masks"):
            request("--snapshots-create", {**snapshot, "name": "Foreign",
                                           "payload": {"settings": {"settingsVersion": 2, spelling: foreign}}}, "Image mask not found")
        base = {"settingsVersion": 2}
        for payload in (
            {"settings": {**base, "localMasks": listed, "local_masks": listed}},
            {"settings": {**base, "local.masks": listed}},
            {"settings": base, "local_masks": listed},
            {"state": {"settings": base}, "settings": {**base, "localMasks": listed}},
            {"State": {"settings": {**base, "localMasks": listed}}, "settings": base},
        ):
            request("--snapshots-create", {**snapshot, "name": "Misplaced", "payload": payload}, "settings.localMasks")

        self.assertEqual(sync(listed), stored, "the state sent back unchanged keeps every mask")

        def add_layer(layers):
            layers.append({"id": "haze", "components": [{"kind": "luminance_range", "op": "add", "luminance_range": {
                "low": 0.2, "high": 0.8, "low_feather": 0.1, "high_feather": 0.1}}], "adjustments": {"exposure_ev": 0.25}})

        saved = sync(edited(add_layer))
        self.assertEqual(rasters(saved), expected)
        self.assertEqual([layer["id"] for layer in saved["layers"]], ["subject", "sky", "haze"])

        def adjust(layers):
            layers[0]["components"][0]["opacity"] = 40.0
            layers[0]["adjustments"]["exposure_ev"] = 1.25

        saved = sync(edited(adjust))
        self.assertEqual(rasters(saved), expected)
        self.assertEqual(saved["layers"][0]["components"][0]["opacity"], 40.0)
        self.assertEqual(saved["layers"][0]["adjustments"]["exposure_ev"], 1.25)

        saved = sync(edited(lambda layers: layers[0]["components"][0]["raster"].update(feather=20)))
        self.assertEqual(rasters(saved)[("subject", "person")], {**expected[("subject", "person")], "feather": 20.0})
        saved = sync(edited(lambda layers: layers[0]["components"][0].pop("raster")))
        self.assertEqual(rasters(saved)[("subject", "person")]["feather"], 20.0)
        saved = sync(edited(lambda layers: layers[0]["components"][0]["raster"].update(feather=0)))
        self.assertEqual(rasters(saved), expected)
        sync(edited(lambda layers: layers[0]["components"][0]["raster"].update(feather=101)), "feather")

        def reorder(layers):
            layers.reverse()
            layers[1]["components"].reverse()

        saved = sync(edited(reorder))
        self.assertEqual(rasters(saved), expected)
        self.assertEqual([item["id"] for item in saved["layers"][1]["components"]], ["dog", "person"])

        for change in (
            lambda layers: layers[0].update(id="other"),
            lambda layers: layers[0].pop("id"),
            lambda layers: layers[1]["components"][0].update(id="dog"),
            lambda layers: layers[0]["components"][0]["raster"].update(width=299),
            lambda layers: layers[0]["components"][0]["raster"].update(source="apple-vision/subject/2"),
            lambda layers: layers[0]["components"][1]["raster"].update(rect=[0.125, 0.25, 0.75, 0.875]),
            lambda layers: layers[0]["components"][0]["raster"].update(rect=[0, 0, 1, 1]),
            lambda layers: layers[0]["components"][0]["raster"].update(rect=[0.125, 0.25, 0.75, 1.0]),
            lambda layers: layers[0].pop("components"),
        ):
            sync(edited(change), "Image mask not found")
        # 全图范围 [0,0,1,1] 连同 data 一起写入时按核心规范省略 rect；无 data 匹配时与上文一致拒绝 [0,0,1,1]。
        with_whole_rect = json.loads(json.dumps(full))
        with_whole_rect["layers"][0]["components"][0]["raster"]["rect"] = [0, 0, 1, 1]
        saved_whole = sync(with_whole_rect)
        self.assertNotIn("rect", rasters(saved_whole)[("subject", "person")])
        self.assertEqual(rasters(saved_whole), expected)
        sync(edited(lambda layers: layers[0]["components"][0]["raster"].update(data="")), "raster")

        saved = sync(edited(lambda layers: layers[1].update(components=[])))
        self.assertEqual(rasters(saved), {key: value for key, value in expected.items() if key[0] != "sky"})
        self.assertEqual(saved["layers"][1]["components"], [])
        saved = sync(edited(lambda layers: layers[0]["components"].pop(0)), "Image mask not found")
        self.assertEqual(rasters(sync(full)), expected)
        saved = sync(edited(lambda layers: layers[0]["components"].pop(0)))
        self.assertEqual(rasters(saved), {key: value for key, value in expected.items() if key != ("subject", "person")})
        sync(listed, "Image mask not found")

    @unittest.skipUnless(_IS_DESKTOP_GUI_SYNC, "desktop edit store")
    def test_new_layers_next_to_an_image_mask_get_free_ids(self):
        photo = self.root / "ids.dng"
        photo.write_bytes((pathlib.Path(__file__).parent / "fixtures" / "linear-uncompressed.dng").read_bytes())
        data_dir = self.root / "gui-ids"
        data = base64.b64encode(zlib.compress(bytes(range(256)) * 16, 1)).decode("ascii")

        def image(component_id):
            return {"id": component_id, "kind": "raster", "op": "add", "raster": {
                "width": 64, "height": 64, "encoding": "zlib-r8", "data": data}}

        def shape(**fields):
            return {"kind": "radial_gradient", "op": "add",
                    "radial": {"center": {"x": 0.5, "y": 0.5}, "radius_x": 0.2, "radius_y": 0.2}, **fields}

        def saved_ids(layers, error=None):
            path = self.root / "ids_request.json"
            path.write_text(json.dumps({"data_dir": str(data_dir), "photo_path": str(photo), "is_raster": False, "auto_snapshot": False,
                                        "adjustments": {"local_masks": {"layers": layers}}}), encoding="utf-8")
            reply = self.envelope(self.run_cli("--sync-photo-edit", "--request", path, "--json"), "sync_photo_edit",
                                  "invalid_argument" if error else None)
            if error:
                self.assertIn(error, reply["error"]["message"])
            saved = json.loads((data_dir / "Edits" / "edits.json").read_text(encoding="utf-8"))
            record = next(iter(saved["records" if _IS_POSIX_GUI_SYNC else "Records"].values()))
            settings = record["state"]["settings"]["localMasks"] if _IS_POSIX_GUI_SYNC else record["Settings"]["LocalMasks"]
            return [(layer.get("id"), [item.get("id") for item in layer["components"]]) for layer in settings["layers"]]

        free = [{"id": "subject", "components": [image("person")]}, {"components": [shape(), shape(id=None)]}]
        self.assertEqual(saved_ids(free), [("subject", ["person"]), ("mask-2", ["mask-2-c1", "mask-2-c2"])])
        # 位置号已被占用，包括排在后面的图层和组件；没被占用的位置号照旧。
        self.assertEqual(saved_ids([{"id": "mask-2", "components": [image("person")]}, {"components": [shape()]}, {"id": "", "components": []},
                                    {"id": "mask-5", "components": [shape(), shape(id="mask-5-c1"), shape(id="mask-5-c4"), shape()]}]),
                         [("mask-2", ["person"]), ("mask-6", ["mask-6-c1"]), ("mask-3", []),
                          ("mask-5", ["mask-5-c5", "mask-5-c1", "mask-5-c4", "mask-5-c6"])])
        for length in range(60, 65):
            layer_id = "x" * length
            self.assertEqual(saved_ids([{"id": layer_id, "components": [image("person"), shape(), shape()]}]),
                             [(layer_id, ["person", layer_id[:61] + "-c2", layer_id[:61] + "-c3"])])
        layer_id = "\u8499" * 21
        self.assertEqual(saved_ids([{"id": layer_id, "components": [shape(), image("person")]}]), [(layer_id, [layer_id[:20] + "-c1", "person"])])

        stored = saved_ids(free)
        twice = 'have the id "subject"'
        self.assertEqual(saved_ids([*free, {"id": "subject", "components": [shape()]}], twice), stored)
        self.assertEqual(saved_ids([{"id": "a", "components": [image("subject"), shape(id="subject")]}], twice), stored)
        self.assertEqual(saved_ids([{"id": "subject", "components": []}, {"id": "subject", "components": []}], twice), stored)

    @unittest.skipUnless(_IS_DESKTOP_GUI_SYNC, "desktop edit store")
    def test_requests_that_would_lose_an_image_mask_are_refused_without_a_trace(self):
        photo = self.root / "kept.dng"
        photo.write_bytes((pathlib.Path(__file__).parent / "fixtures" / "linear-uncompressed.dng").read_bytes())
        data_dir = self.root / "gui-kept"
        mask_data = base64.b64encode(zlib.compress(b"".join(hashlib.sha256(bytes([i])).digest() for i in range(128)), 1)).decode("ascii")
        raster = {"width": 64, "height": 64, "encoding": "zlib-r8", "data": mask_data}
        full = {"layers": [{"id": "subject", "components": [{"id": "person", "kind": "raster", "op": "add", "raster": raster}],
                            "adjustments": {"exposure_ev": 0.5}}]}

        def request(flag, payload, error=None):
            path = self.root / "kept_request.json"
            path.write_text(json.dumps({"data_dir": str(data_dir), **payload}), encoding="utf-8")
            result = self.run_cli(flag, "--request", path, "--json")
            reply = self.envelope(result, flag.lstrip("-").replace("-", "_"), "invalid_argument" if error else None)
            if error:
                self.assertIn(error, reply["error"]["message"])
            return reply["result"], result.stdout

        def sync(adjustments, error=None):
            return request("--sync-photo-edit", {"photo_path": str(photo), "is_raster": False, "auto_snapshot": False, "adjustments": adjustments}, error)

        def stored_layers():
            saved = json.loads((data_dir / "Edits" / "edits.json").read_text(encoding="utf-8"))
            record = next(iter(saved["records" if _IS_POSIX_GUI_SYNC else "Records"].values()))
            return record["state"]["settings"]["localMasks"]["layers"] if _IS_POSIX_GUI_SYNC else record["Settings"]["LocalMasks"]["layers"]

        def without_data(**component):
            masks = json.loads(json.dumps(full))
            item = masks["layers"][0]["components"][0]
            del item["raster"]["data"]
            item.update(component)
            masks["layers"][0]["components"][0] = {key: value for key, value in item.items() if value != "missing"}
            return masks

        # 没有图像蒙版的请求和以前一样：先校验全部字段，拒绝时不建编辑库；缺 components 或 id 的图层照样保存。
        no_components = {"layers": [{"id": "a"}]}
        sync({"local_masks": no_components, "exposure": "x"}, "Adjustment 'exposure' must be a finite number")
        sync({"local_masks": {"layers": [{"id": "a"}] * 17}}, "exceeds maximum layer count")
        sync({"local_masks": without_data()}, "Image mask not found")
        self.assertFalse(data_dir.exists(), "a refused first edit must not create an edit store")
        radial = {"kind": "radial_gradient", "op": "add", "radial": {"center": {"x": 0.5, "y": 0.5}, "radius_x": 0.2, "radius_y": 0.2}}
        sync({"local_masks": {"layers": [{"id": "a"}, {"components": [radial]}]}})
        self.assertEqual([(layer.get("id"), [item.get("id") for item in layer.get("components", [])]) for layer in stored_layers()],
                         [("a", []), (None, [None])])

        sync({"local_masks": full})
        saved = json.loads((data_dir / "Edits" / "edits.json").read_text(encoding="utf-8"))
        photo_key = next(iter(saved["records" if _IS_POSIX_GUI_SYNC else "Records"]))

        def snapshot(name, masks, error=None):
            created, _ = request("--snapshots-create", {
                "photo_key": photo_key, "rendition": "sdr", "name": name, "payload": {"settings": {"settingsVersion": 2, "localMasks": masks}}}, error)
            if error is None:
                got, _ = request("--snapshots-get", {"snapshot_id": created["snapshot_id"]})
                return got["snapshot"]["payload"]["settings"]["localMasks"]["layers"][0]["components"][0]

        for index, kind in enumerate(("missing", None)):
            item = snapshot(f"Filled {index}", without_data(kind=kind))
            self.assertEqual((item["kind"], item["raster"]), ("raster", raster), "a snapshot must hold the whole mask")
        for component in ({"kind": "rastr"}, {"raster": None}, {"raster": {**raster, "data": None}}, {"raster": {**raster, "data": ""}},
                          {"kind": "missing", "raster": "missing"}):
            snapshot("Refused", without_data(**component), "edits.local_masks.layers[0].components[0]")
        listing, _ = request("--snapshots-list", {"photo_key": photo_key})
        self.assertEqual(sorted(item["name"] for item in listing["snapshots"]), ["Filled 0", "Filled 1"])

        # 损坏的快照行只能给出原文：带图像蒙版的不放进回复，其他的照旧，数据库里都不动。
        request("--snapshots-create", {"photo_key": photo_key, "rendition": "sdr", "name": "Plain", "payload": {"settings": {"exposure": 0.25}}})
        database = sqlite3.connect(data_dir / "Edits" / "edits.db")
        try:
            database.execute("UPDATE edit_snapshots SET payload_json = substr(payload_json, 1, length(payload_json) - 1) WHERE name IN ('Filled 0', 'Plain')")
            database.commit()
            before = database.execute("SELECT name, payload_json FROM edit_snapshots ORDER BY name").fetchall()
            for _ in range(2):
                listing, reply = request("--snapshots-list", {"photo_key": photo_key})
                blobs = sorted(row["raw_unusable_blob"] for row in listing["quarantined"])
                self.assertEqual(len(blobs), 2)
                self.assertNotIn(mask_data[:40], reply)
                self.assertIn("omitted: this damaged row contains an image mask", blobs)
                self.assertTrue(any('0.25' in blob for blob in blobs), blobs)
            self.assertEqual(database.execute("SELECT name, payload_json FROM edit_snapshots ORDER BY name").fetchall(), before)
        finally:
            database.close()

    def test_gpu_flag_and_worker_session_reuse(self):
        caps = self.envelope(self.run_cli("--capabilities", "--json"), "capabilities")["result"]
        self.assertEqual(caps.get("worker_protocol"), 1)

        source = pathlib.Path(__file__).parent / "fixtures/linear-uncompressed.dng"
        recipe = self.root / "worker-recipe.json"
        recipe.write_text(json.dumps({
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 2, "quality": "standard"},
            "input": {"path": str(source)},
            "edits": {"exposure": {"mode": "scene", "ev": 0.25}},
            "output": {"path": str(self.root / "worker-export.png"), "format": "png"},
        }), encoding="utf-8")

        bad_gpu = self.run_cli("--recipe", recipe, "--preview", self.root / "bad.png", "--gpu", "bogus", "--json")
        self.envelope(bad_gpu, "preview", error="invalid_argument")

        proc = subprocess.Popen(
            [str(CLI), "--worker"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
        )
        try:
            def send(payload):
                line_in = payload if isinstance(payload, str) else json.dumps(payload)
                proc.stdin.write(line_in + "\n")
                proc.stdin.flush()
                line_out = proc.stdout.readline()
                self.assertTrue(line_out, "worker exited unexpectedly")
                return json.loads(line_out)

            cap_env = send({"protocol_version": 1, "args": ["--capabilities", "--json"]})
            self.assertTrue(cap_env["ok"])
            self.assertEqual(cap_env["command"], "capabilities")
            self.assertEqual(cap_env["result"].get("worker_protocol"), 1)

            preview_off = self.root / "worker-off.png"
            env_off = send({"protocol_version": 1, "args": [
                "--recipe", str(recipe), "--preview", str(preview_off), "--long-edge", "128", "--gpu", "off", "--json",
            ]})
            self.assertTrue(env_off["ok"], env_off)
            self.assertEqual(env_off["command"], "preview")
            self.assertTrue(preview_off.is_file())

            preview_auto = self.root / "worker-auto.png"
            env_auto = send({"protocol_version": 1, "args": [
                "--recipe", str(recipe), "--preview", str(preview_auto), "--long-edge", "128", "--json",
            ]})
            self.assertTrue(env_auto["ok"], env_auto)
            self.assertTrue(preview_auto.is_file())

            bad_req = send("{malformed")
            self.assertFalse(bad_req["ok"])
            self.assertEqual(bad_req["error"]["code"], "invalid_argument")

            info_env = send({"protocol_version": 1, "args": ["--info", str(source), "--json"]})
            self.assertTrue(info_env["ok"], info_env)
            self.assertEqual(info_env["command"], "info")

            proc.stdin.close()
            self.assertEqual(proc.wait(timeout=10), 0)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()

    def test_snapshots_cli_roundtrip_and_error_mapping(self):
        data_dir = self.root / "snapshots-data"
        photo_key = str((self.root / "sample.ARW").resolve())

        def run_snap(flag, payload, *, use_json=True, expect_error=None):
            req_path = self.root / f"snap_{flag.lstrip('-')}_{id(payload)}.json"
            req_path.write_text(json.dumps(payload), encoding="utf-8")
            args = [flag, "--request", req_path]
            if use_json:
                args.append("--json")
            proc = self.run_cli(*args)
            if use_json:
                cmd = flag.lstrip("-").replace("-", "_")
                return self.envelope(proc, cmd, error=expect_error)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            return json.loads(proc.stdout)

        sdr_created = run_snap("--snapshots-create", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "photo_key": photo_key,
            "rendition": "sdr",
            "name": "  Warm Film\u00a0",
            "schema_version": 23,
            "payload": {
                "filmID": "builtin:classic_chrome",
                "masterRecipeID": None,
                "settings": {
                    "settingsVersion": 2,
                    "processing": {"family": "rawlab", "quality": "standard", "version": 4},
                    "rawDetail": False,
                    "exposure": 0.45,
                    "hdr": {"mode": "sdr", "exposure_ev": -0.5},
                },
            },
        })["result"]
        sdr_id = sdr_created["snapshot_id"]
        self.assertEqual(sdr_created["name"], "Warm Film")
        self.assertEqual(sdr_created["rendition"], "sdr")
        self.assertEqual(sdr_created["payload"]["settings"]["processing"]["version"], 4)
        self.assertFalse(sdr_created["payload"]["settings"]["rawDetail"])
        self.assertNotIn("hdr", sdr_created["payload"]["settings"])
        self.assertTrue((data_dir / "Edits" / "edits.db").is_file())
        self.assertTrue((data_dir / "Edits" / ".edits.notify").is_file())

        hdr_created = run_snap("--snapshots-create", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "photo_key": photo_key,
            "rendition": "hdr",
            "name": "Warm Film",
            "schema_version": 23,
            "payload": {
                "filmID": "builtin:velvia",
                "masterRecipeID": None,
                "settings": {
                    "settingsVersion": 2,
                    "processing": {"family": "rawlab", "quality": "standard", "version": 4},
                    "hdr": {"mode": "hdr", "hdr_processing_version": 10, "exposure_ev": 0.75},
                },
            },
        })["result"]
        hdr_id = hdr_created["snapshot_id"]
        self.assertNotEqual(hdr_id, sdr_id)
        self.assertEqual(hdr_created["rendition"], "hdr")

        dup_err = run_snap("--snapshots-create", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "photo_key": photo_key,
            "rendition": "sdr",
            "name": "Warm Film",
            "payload": {"settings": {"settingsVersion": 2, "exposure": 0.1}},
        }, expect_error="invalid_argument")
        self.assertEqual(dup_err["error"]["status"], 1)

        listed_sdr = run_snap("--snapshots-list", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "photo_key": photo_key,
            "rendition": "sdr",
        })["result"]
        self.assertEqual(listed_sdr["rendition"], "sdr")
        self.assertEqual([s["snapshot_id"] for s in listed_sdr["snapshots"]], [sdr_id])
        self.assertEqual(listed_sdr["quarantined"], [])

        listed_all = run_snap("--snapshots-list", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "photo_key": photo_key,
            "rendition": "",
        })["result"]
        self.assertIsNone(listed_all["rendition"])
        self.assertEqual({s["snapshot_id"] for s in listed_all["snapshots"]}, {sdr_id, hdr_id})

        got = run_snap("--snapshots-get", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "snapshot_id": sdr_id,
        })["result"]
        self.assertTrue(got["found"])
        self.assertEqual(got["snapshot"]["snapshot_id"], sdr_id)

        not_found = run_snap("--snapshots-get", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "snapshot_id": "00000000-0000-4000-8000-000000000099",
        })["result"]
        self.assertFalse(not_found["found"])
        self.assertIsNone(not_found["snapshot"])

        renamed = run_snap("--snapshots-rename", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "snapshot_id": sdr_id,
            "name": "Cool  Film",
        }, use_json=False)
        self.assertEqual(renamed["protocol_version"], 1)
        self.assertEqual(renamed["name"], "Cool  Film")

        deleted = run_snap("--snapshots-delete", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "snapshot_id": sdr_id,
        })["result"]
        self.assertTrue(deleted["deleted"])
        self.assertEqual(deleted["snapshot_id"], sdr_id)

        listed_hdr_after = run_snap("--snapshots-list", {
            "data_dir": str(data_dir),
            "platform": "macos",
            "photo_key": photo_key,
            "rendition": "hdr",
        })["result"]
        self.assertEqual([s["snapshot_id"] for s in listed_hdr_after["snapshots"]], [hdr_id])

        bad_arg = self.run_cli("--snapshots-list", "--json")
        self.assertEqual(bad_arg.returncode, 1)
        self.envelope(bad_arg, "snapshots_list", "invalid_argument")

        missing_req = self.run_cli("--snapshots-get", "--request", self.root / "missing-snap.json", "--json")
        self.assertEqual(missing_req.returncode, 3)
        self.envelope(missing_req, "snapshots_get", "io_error")

        combo = self.run_cli("--snapshots-list", "--snapshots-get", "--json")
        self.assertEqual(combo.returncode, 1)
        self.envelope(combo, error="invalid_argument")

        for raw_bad in (
            '{"data_dir":' + json.dumps(str(data_dir))
            + ',"photo_key":' + json.dumps(photo_key)
            + ',"rendition":"sdr","name":"DupKey","payload":{"settings":{"settingsVersion":2,"exposure":0.1,"exposure":0.2}}}',
            '{"data_dir":' + json.dumps(str(data_dir))
            + ',"photo_key":' + json.dumps(photo_key)
            + ',"rendition":"sdr","name":"NanKey","payload":{"settings":{"settingsVersion":2,"exposure":NaN}}}',
            '{"data_dir":' + json.dumps(str(data_dir))
            + ',"photo_key":' + json.dumps(photo_key)
            + ',"rendition":"sdr","name":"NulKey","payload":{"settings":{"settingsVersion":2}}}\x00',
        ):
            bad_req = self.root / f"bad_strict_{abs(hash(raw_bad))}.json"
            bad_req.write_bytes(raw_bad.encode("utf-8"))
            bad_proc = self.run_cli("--snapshots-create", "--request", bad_req, "--json")
            self.assertEqual(bad_proc.returncode, 1)
            bad_env = self.envelope(bad_proc, "snapshots_create", "invalid_argument")
            self.assertEqual(bad_env["error"]["status"], 1)

    def test_import_xmp_cli_inspect_save_preset_and_look_export(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-cli-xmp-") as tmpdir:
            root = pathlib.Path(tmpdir).resolve()
            xmp = root / "warm.xmp"
            xmp.write_text(
                '<x:xmpmeta xmlns:x="adobe:ns:meta/">\n'
                ' <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">\n'
                '  <rdf:Description rdf:about="" xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"\n'
                '    crs:PresetType="Normal" crs:ProcessVersion="15.4" crs:Name="CLI Warm"\n'
                '    crs:Exposure2012="+0.5" crs:Highlights2012="-40" crs:WhiteBalance="As Shot"/>\n'
                ' </rdf:RDF>\n'
                '</x:xmpmeta>\n',
                encoding="utf-8",
            )
            insp = self.envelope(self.run_cli("--import-xmp", xmp, "--json"), "import_xmp")["result"]
            self.assertEqual(insp["kind"], "parametric_preset")
            self.assertFalse(insp["sidecar_written"])
            self.assertFalse(insp["preset_payload"]["source"]["is_raw"])
            self.assertEqual(insp["preset_payload"]["source"]["processing_version"], 5)
            self.assertAlmostEqual(insp["preset_payload"]["values"]["light.highlights"], 0.4, places=6)

            data_dir = root / "appdata"
            saved = self.envelope(
                self.run_cli("--import-xmp", xmp, "--save-preset", "--data-dir", data_dir, "--name", "CLI Saved", "--json"),
                "import_xmp",
            )["result"]
            self.assertEqual(saved["saved_preset"]["action"], "created")
            self.assertEqual(saved["saved_preset"]["name"], "CLI Saved")
            self.assertTrue((data_dir / "Presets" / "presets.json").is_file())

            bad_look = self.run_cli("--import-xmp", xmp, "--output-look", root / "out.cube", "--json")
            self.assertNotEqual(bad_look.returncode, 0)
            bad_look_env = self.envelope(bad_look, "import_xmp", "unsupported")
            self.assertIn("[not_enhanced_profile]", bad_look_env["error"]["message"])
            self.assertFalse((root / "out.cube").exists())

            malformed = root / "malformed.xmp"
            malformed.write_text("<x:xmpmeta><broken", encoding="utf-8")
            bad_xml = self.run_cli("--import-xmp", malformed, "--json")
            self.assertNotEqual(bad_xml.returncode, 0)
            bad_xml_env = self.envelope(bad_xml, "import_xmp", "invalid_argument")
            self.assertIn("[unterminated_tag]", bad_xml_env["error"]["message"])

    @staticmethod
    def _read_tiff_compression(path):
        data = path.read_bytes()
        magic = data[:4]
        endian = "<" if magic == b"II*\x00" else ">"
        if magic not in (b"II*\x00", b"MM\x00*"):
            raise AssertionError(f"Invalid TIFF header: {magic!r}")
        (ifd_offset,) = struct.unpack(endian + "I", data[4:8])
        (entry_count,) = struct.unpack(endian + "H", data[ifd_offset:ifd_offset + 2])
        for idx in range(entry_count):
            off = ifd_offset + 2 + idx * 12
            tag, typ, count, val_raw = struct.unpack(endian + "HHI4s", data[off:off + 12])
            if tag == 259:
                return struct.unpack(endian + "H", val_raw[:2])[0]
        raise AssertionError("TIFF Compression tag (259) missing from IFD0")

    def test_v24_tiff_export_and_4a_admission(self):
        fixture = pathlib.Path(__file__).parent / "fixtures/bayer-demosaic.dng"
        with tempfile.TemporaryDirectory(prefix="rawlab-cli-tiff-") as tmp:
            root = pathlib.Path(tmp)
            for compression, alias, expected_tag in (("deflate", "tiff", 8), ("lzw", "tif", 5)):
                out_path = root / f"out_{compression}.tif"
                self.document = {
                    "schema_version": 24,
                    "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
                    "input": {"path": str(fixture), "type": "raw"},
                    "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
                    "output": {
                        "path": str(out_path),
                        "format": alias,
                        "tiff_compression": compression,
                        "color_space": "srgb",
                        "size": {"mode": "limit_long_edge", "long_edge": 16},
                    },
                }
                self.write_recipe()
                exported = self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export")["result"]
                self.assertEqual(exported["format"], "tiff")
                self.assertTrue(out_path.is_file())
                self.assertEqual(self._read_tiff_compression(out_path), expected_tag)

            help_res = self.run_cli("--help")
            self.assertIn(help_res.returncode, (0, 1))
            self.assertIn("--format", help_res.stdout)
            self.assertIn("--tiff-compression", help_res.stdout)

            cli_lzw = root / "cli_lzw.tif"
            cli_res = self.run_cli(
                fixture, "-o", cli_lzw, "--no-lut",
                "--format", "tiff", "--tiff-compression", "lzw",
            )
            self.assertEqual(cli_res.returncode, 0, cli_res.stderr)
            self.assertEqual(self._read_tiff_compression(cli_lzw), 5)

            cli_def = root / "cli_deflate.tif"
            cli_def_res = self.run_cli(
                fixture, "-o", cli_def, "--no-lut",
                "--format", "tif", "--tiff-compression", "deflate",
            )
            self.assertEqual(cli_def_res.returncode, 0, cli_def_res.stderr)
            self.assertEqual(self._read_tiff_compression(cli_def), 8)

            for wide_cs in ("display_p3", "adobe_rgb", "prophoto_rgb"):
                self.document["output"]["format"] = "tiff"
                self.document["output"]["color_space"] = wide_cs
                wide_out = root / f"wide_{wide_cs}.tif"
                self.document["output"]["path"] = str(wide_out)
                self.write_recipe()
                val = self.envelope(self.run_cli("--recipe", self.recipe, "--print-recipe", "--json"),
                                    "validate_recipe")["result"]
                self.assertEqual(val["output"]["color_space"], wide_cs)
                exp = self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export")["result"]
                self.assertEqual(exp["format"], "tiff")
                self.assertTrue(wide_out.is_file())

                cli_wide = root / f"cli_{wide_cs}.png"
                cli_wres = self.run_cli(
                    fixture, "-o", cli_wide, "--no-lut", "--color-space", wide_cs,
                )
                self.assertEqual(cli_wres.returncode, 0, cli_wres.stderr)
                self.assertTrue(cli_wide.is_file())

            self.document["output"]["format"] = "dng"
            self.document["output"]["color_space"] = "display_p3"
            self.document["output"]["path"] = str(root / "bad.dng")
            self.write_recipe()
            self.envelope(self.run_cli("--recipe", self.recipe, "--print-recipe", "--json"),
                          "validate_recipe", "invalid_recipe")

    @staticmethod
    def _build_synthetic_dcp(camera_model: str, profile_name: str) -> bytes:
        cm1 = [1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0]
        cm1_bytes = b"".join(struct.pack("<ii", int(round(v * 10000)), 10000) for v in cm1)
        cam_bytes = camera_model.encode("utf-8") + b"\x00"
        name_bytes = profile_name.encode("utf-8") + b"\x00"
        entries = [
            (50708, 2, len(cam_bytes), cam_bytes),
            (50721, 10, 9, cm1_bytes),
            (50778, 3, 1, struct.pack("<H", 21)),
            (50936, 2, len(name_bytes), name_bytes),
        ]
        entries.sort(key=lambda item: item[0])
        header_size = 8
        ifd_size = 2 + len(entries) * 12 + 4
        data_offset = header_size + ifd_size
        ifd = bytearray(struct.pack("<H", len(entries)))
        extra = bytearray()
        for tag, typ, count, raw in entries:
            if len(raw) <= 4:
                val = raw + b"\x00" * (4 - len(raw))
                ifd.extend(struct.pack("<HHI", tag, typ, count) + val)
            else:
                ifd.extend(struct.pack("<HHII", tag, typ, count, data_offset + len(extra)))
                extra.extend(raw)
                if len(extra) % 2:
                    extra.append(0)
        ifd.extend(struct.pack("<I", 0))
        return b"II" + struct.pack("<HI", 0x4352, header_size) + bytes(ifd) + bytes(extra)

    def test_v25_camera_input_profile_commands_and_recipe(self):
        fixture = pathlib.Path(__file__).resolve().parent / "fixtures" / "bayer-demosaic.dng"
        self.assertTrue(fixture.is_file(), f"Missing Bayer DNG fixture: {fixture}")

        listed = self.envelope(self.run_cli("--list-dng-profiles", fixture, "--json"), "list_dng_profiles")["result"]
        self.assertIsInstance(listed["profiles"], list)
        self.assertGreaterEqual(len(listed["profiles"]), 1)
        unique_model = listed["profiles"][0]["unique_camera_model"] or "RawLab synthetic Bayer"

        dcp_dir = self.root / "profiles"
        dcp_dir.mkdir(parents=True, exist_ok=True)
        dcp_good = dcp_dir / "good.dcp"
        dcp_good_bytes = self._build_synthetic_dcp(unique_model, "CLI Test Profile")
        dcp_good.write_bytes(dcp_good_bytes)
        dcp_good_sha = hashlib.sha256(dcp_good_bytes).hexdigest()

        dcp_other = dcp_dir / "other.dcp"
        dcp_other.write_bytes(self._build_synthetic_dcp("Other Camera X", "Other Profile"))

        dcp_bad = dcp_dir / "broken.dcp"
        dcp_bad.write_bytes(b"not a valid dcp")

        probed = self.envelope(self.run_cli("--probe-input-profile", dcp_good, "--json"), "probe_input_profile")["result"]
        self.assertEqual(probed["error_code"], 0)
        self.assertEqual(probed["sha256"], dcp_good_sha)
        self.assertEqual(probed["profile_name"], "CLI Test Profile")
        self.assertEqual(probed["calibration_count"], 1)
        self.assertEqual(probed["illuminant_1"], 21)

        probed_match = self.envelope(
            self.run_cli("--probe-input-profile", dcp_good, "--input", fixture, "--json"),
            "probe_input_profile",
        )["result"]
        self.assertTrue(probed_match["matches_raw"])
        self.assertEqual(probed_match["raw_error_code"], 0)

        probed_mismatch = self.envelope(
            self.run_cli("--probe-input-profile", dcp_other, "--input", fixture, "--json"),
            "probe_input_profile",
        )["result"]
        self.assertFalse(probed_mismatch["matches_raw"])
        self.assertNotEqual(probed_mismatch["raw_error_code"], 0)

        self.envelope(self.run_cli("--probe-input-profile", dcp_bad, "--json"),
                      "probe_input_profile", "unsupported")

        listed = self.envelope(self.run_cli("--list-dng-profiles", fixture, "--json"), "list_dng_profiles")["result"]
        self.assertIsInstance(listed["profiles"], list)
        self.assertGreaterEqual(len(listed["profiles"]), 1)

        non_dng = self.root / "not_a_dng.bin"
        non_dng.write_bytes(b"plain bytes")
        listed_non_dng = self.envelope(
            self.run_cli("--list-dng-profiles", non_dng, "--json"), "list_dng_profiles"
        )["result"]
        self.assertEqual(listed_non_dng["profiles"], [])

        out_png = self.root / "v25_out.png"
        self.document = {
            "schema_version": 25,
            "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
            "input": {"path": str(fixture), "type": "raw"},
            "edits": {
                "exposure": {"mode": "scene", "ev": 0.0},
                "input_profile": {
                    "source": "dcp_file",
                    "path": "profiles/good.dcp",
                    "sha256": dcp_good_sha,
                    "profile_name": "CLI Test Profile",
                    "hue_sat_map": True,
                    "look_table": True,
                    "tone_curve": False,
                },
            },
            "output": {"path": str(out_png), "format": "png"},
        }
        self.write_recipe()
        validated = self.envelope(
            self.run_cli("--recipe", self.recipe, "--print-recipe", "--json"), "validate_recipe"
        )["result"]
        self.assertEqual(validated["schema_version"], 25)
        self.assertEqual(validated["edits"]["input_profile"]["source"], "dcp_file")
        self.assertEqual(validated["edits"]["input_profile"]["sha256"], dcp_good_sha)

        exported = self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export")["result"]
        self.assertEqual(exported["format"], "png")
        self.assertTrue(out_png.is_file())

        self.document["output"]["path"] = "profiles/good.dcp"
        self.write_recipe()
        self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "export", "invalid_argument")

    def test_sync_photo_edit_provenance_and_auto_snapshot_flags(self):
        if not _IS_DESKTOP_GUI_SYNC:
            return
        data_dir = self.root / "prov-data"
        photo = self.root / "prov.dng"
        photo.write_bytes(pathlib.Path(__file__).parent.joinpath("fixtures/linear-uncompressed.dng").read_bytes())

        req = self.root / "prov_req.json"
        req.write_text(json.dumps({
            "data_dir": str(data_dir),
            "photo_path": str(photo),
            "is_raster": False,
            "adjustments": {"exposure": 0.45},
        }), encoding="utf-8")

        res = self.envelope(
            self.run_cli(
                "--sync-photo-edit", "--request", req,
                "--source-note", "CLI contrast lift",
                "--source-timestamp-ms", "1765800001000",
                "--snapshot-session-id", "cli-sess-1",
                "--json",
            ),
            "sync_photo_edit",
        )["result"]
        self.assertEqual(res["source_kind"], "agent_cli")
        self.assertEqual(res["source_note"], "CLI contrast lift")
        self.assertEqual(res["source_timestamp_ms"], 1765800001000)
        self.assertTrue(res["auto_snapshot_id"])

        snaps = self.envelope(
            self.run_cli(
                "--snapshots-list", "--request",
                self._write_temp_json("snap_list_prov.json", {
                    "data_dir": str(data_dir),
                    "photo_key": res["photo_path"],
                }),
                "--json",
            ),
            "snapshots_list",
        )["result"]["snapshots"]
        self.assertEqual(len(snaps), 1)
        self.assertEqual(snaps[0]["snapshot_id"], res["auto_snapshot_id"])
        # 没有记录的照片：写下的编辑和编辑前的快照都从新照片的版本开始。
        self.assertEqual(snaps[0]["payload"]["settings"]["processing"]["version"], 5)
        saved = json.loads((data_dir / "Edits" / "edits.json").read_text(encoding="utf-8"))
        record = next(iter(saved["records" if _IS_POSIX_GUI_SYNC else "Records"].values()))
        processing = record["state"]["settings"]["processing"] if _IS_POSIX_GUI_SYNC else record["Settings"]["Processing"]
        self.assertEqual(processing["version"], 5)

        req_conflict = self.root / "prov_conflict.json"
        req_conflict.write_text(json.dumps({
            "data_dir": str(data_dir),
            "photo_path": str(photo),
            "is_raster": False,
            "source_kind": "agent_mcp",
            "adjustments": {"exposure": 0.6},
        }), encoding="utf-8")
        self.envelope(
            self.run_cli("--sync-photo-edit", "--request", req_conflict, "--source-kind", "agent_cli", "--json"),
            "sync_photo_edit",
            "invalid_argument",
        )

    def _write_temp_json(self, filename, obj):
        p = self.root / filename
        p.write_text(json.dumps(obj), encoding="utf-8")
        return p

    @unittest.skipUnless(os.name == "posix", "UDS takeover test runs on POSIX")
    def test_takeover_uds_ipc_roundtrip_and_errors(self):
        import socket
        import threading

        short_tmp = tempfile.TemporaryDirectory(prefix="rl-cli-", dir="/tmp")
        self.addCleanup(short_tmp.cleanup)
        ipc_dir = pathlib.Path(short_tmp.name) / "ipc"
        ipc_dir.mkdir(mode=0o700)
        os.chmod(ipc_dir, 0o700)

        sock_path = ipc_dir / f"rawlab-agent-v1-{os.getpid()}-win-1.sock"
        token = "a" * 40
        received = []
        mode = {"behavior": "ok"}

        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(str(sock_path))
        os.chmod(sock_path, 0o600)
        srv.listen(8)
        stop_evt = threading.Event()

        def serve():
            srv.settimeout(0.05)
            while not stop_evt.is_set():
                try:
                    conn, _ = srv.accept()
                except TimeoutError:
                    continue
                except OSError:
                    break
                with conn:
                    raw = b""
                    while not raw.endswith(b"\n"):
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        raw += chunk
                    if not raw:
                        continue
                    req = json.loads(raw.decode("utf-8"))
                    received.append(req)
                    auth = (req.get("params") or {}).get("_auth", {}).get("token")
                    if auth != token:
                        resp = {"jsonrpc": "2.0", "id": req["id"], "error": {"code": -32011, "message": "Bad token", "data": {"reason": "permission_denied"}}}
                    elif mode["behavior"] == "user_revoked":
                        resp = {"jsonrpc": "2.0", "id": req["id"], "error": {"code": -32010, "message": "User clicked Stop", "data": {"reason": "user_revoked"}}}
                    elif mode["behavior"] == "unsupported":
                        resp = {"jsonrpc": "2.0", "id": req["id"], "error": {"code": -32012, "message": "HDR unsupported", "data": {"reason": "unsupported"}}}
                    else:
                        resp = {"jsonrpc": "2.0", "id": req["id"], "result": {"echo_method": req["method"], "window_id": "win-1", "applied": True}}
                    conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))

        th = threading.Thread(target=serve, daemon=True)
        th.start()
        try:
            disc_path = ipc_dir / "window-win-1.json"
            disc_path.write_text(json.dumps({
                "version": 1,
                "pid": os.getpid(),
                "endpoint": str(sock_path),
                "token": token,
                "window_id": "win-1",
                "active_photo_path": "/tmp/a.ARW",
                "started_at_ms": 1765800000000,
            }), encoding="utf-8")
            os.chmod(disc_path, 0o600)

            stale_path = ipc_dir / "window-stale.json"
            stale_path.write_text(json.dumps({
                "version": 1,
                "pid": 99999999,
                "endpoint": str(ipc_dir / "rawlab-agent-v1-99999999-stale.sock"),
                "token": token,
                "window_id": "stale",
                "active_photo_path": None,
                "started_at_ms": 1765800000000,
            }), encoding="utf-8")
            os.chmod(stale_path, 0o600)

            apply_req = self._write_temp_json("takeover_apply.json", {
                "mode": "diff",
                "units": "ui",
                "changes": {"light.exposure": 0.5},
            })
            ok_env = self.envelope(
                self.run_cli(
                    "--takeover", "--method", "apply_edits",
                    "--ipc-dir", str(ipc_dir),
                    "--request", str(apply_req),
                    "--source-note", "CLI takeover test",
                    "--json",
                ),
                "takeover",
            )
            self.assertEqual(ok_env["result"]["echo_method"], "apply_edits")
            self.assertFalse(stale_path.exists(), "Stale discovery file must be unlinked")
            self.assertEqual(received[-1]["params"]["provenance"]["source_kind"], "agent_cli")
            self.assertEqual(received[-1]["params"]["provenance"]["source_note"], "CLI takeover test")

            mode["behavior"] = "user_revoked"
            rev_env = self.envelope(
                self.run_cli("--takeover", "--method", "get_state", "--window-id", "win-1", "--ipc-dir", str(ipc_dir), "--json"),
                "takeover",
                "user_revoked",
            )
            self.assertIsNone(rev_env["error"]["status"])

            mode["behavior"] = "unsupported"
            self.envelope(
                self.run_cli("--takeover", "--method", "get_state", "--window-id", "win-1", "--ipc-dir", str(ipc_dir), "--json"),
                "takeover",
                "unsupported",
            )
        finally:
            stop_evt.set()
            th.join(timeout=2)
            srv.close()

    def _clean_ai_env(self, model_dir=None):
        env = dict(os.environ)
        env.pop("RAWLAB_AI_MODEL_DIR", None)
        if model_dir is not None:
            env["RAWLAB_AI_MODEL_DIR"] = str(model_dir)
        return env

    def _write_v4_bayer_recipe(self, name, output_path, *, raw_detail="on", exposure_ev=0.0, source_path=None):
        bayer = source_path if source_path is not None else (pathlib.Path(__file__).parent / "fixtures/bayer-demosaic.dng")
        recipe_path = self.root / name
        doc = {
            "schema_version": 27,
            "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
            "raw_detail": raw_detail,
            "input": {"path": str(bayer), "type": "raw"},
            "edits": {"exposure": {"mode": "scene", "ev": exposure_ev}},
            "output": {"path": str(output_path), "format": "png"},
        }
        recipe_path.write_text(json.dumps(doc), encoding="utf-8")
        return recipe_path

    def _write_noisy_bayer_dng(self, path, width=256, height=256):
        """Generate a deterministic 256x256 noisy 16-bit RGGB Bayer DNG that enters the real CFA AI path."""
        rng = random.Random(20261228)
        light = (0.5, 1.0, 0.625)
        as_shot = (0.5, 1.0, 0.625)
        values = []
        for y in range(height):
            row_wave = 0.25 * math.sin(y / 11.0)
            y_parity = (y & 1) * 2
            for x in range(width):
                ch = (0, 1, 1, 2)[y_parity + (x & 1)]
                base = 64.0 + 9500.0 * light[ch] * (0.25 + 0.65 * (x / width) + 0.10 * math.cos((x + y) / 17.0) + row_wave * 0.15)
                noisy = base + rng.gauss(0.0, 220.0 + math.sqrt(max(base - 64.0, 1.0)) * 3.5)
                values.append(max(64, min(16383, int(round(noisy)))))
        pixels = struct.pack(f"<{width * height}H", *values)
        ratio = lambda seq: [part for val in seq for part in (round(val * 10000), 10000)]
        matrix = (3.2406, -1.5372, -0.4986, -0.9689, 1.8758, 0.0415, 0.0557, -0.2040, 1.0570)
        tags = [
            (254, "I", [0]), (256, "I", [width]), (257, "I", [height]), (258, "H", [16]), (259, "H", [1]),
            (262, "H", [32803]), (271, "s", b"RawLab\0"), (272, "s", b"AI denoise fixture\0"), (273, "I", None),
            (274, "H", [1]), (277, "H", [1]), (278, "I", [height]), (279, "I", [len(pixels)]), (284, "H", [1]),
            (33421, "H", [2, 2]), (33422, "B", [0, 1, 1, 2]), (50706, "B", [1, 4, 0, 0]),
            (50707, "B", [1, 3, 0, 0]), (50708, "s", b"RawLab synthetic noisy Bayer\0"), (50714, "I", [64]),
            (50717, "I", [16383]), (50721, "i/", ratio(matrix)), (50728, "I/", ratio(as_shot)), (50778, "H", [21]),
        ]
        kinds = {"B": 1, "s": 2, "H": 3, "I": 4, "I/": 5, "i/": 10}
        extra_at = 8 + 2 + 12 * len(tags) + 4
        entries, extra = b"", b""
        sizes = [len(v) if isinstance(v, bytes) else struct.calcsize(f"<{len(v)}{k[0]}") if v else 4 for _, k, v in tags]
        pixels_at = extra_at + sum(size + (size & 1) for size in sizes if size > 4)
        for (tag, kind, tag_values), size in zip(tags, sizes):
            tag_values = [pixels_at] if tag_values is None else tag_values
            data = tag_values if isinstance(tag_values, bytes) else struct.pack(f"<{len(tag_values)}{kind[0]}", *tag_values)
            count = len(tag_values) // (2 if kind.endswith("/") else 1)
            if size > 4:
                value = struct.pack("<I", extra_at + len(extra))
                extra += data + b"\0" * (size & 1)
            else:
                value = data.ljust(4, b"\0")
            entries += struct.pack("<HHI", tag, kinds[kind], count) + value
        path.write_bytes(b"II*\0" + struct.pack("<IH", 8, len(tags)) + entries + b"\0" * 4 + extra + pixels)
        return path

    def test_ai_denoise_argument_validation_and_standalone_flags(self):
        out_png = self.root / "ai-val-out.png"
        recipe = self._write_v4_bayer_recipe("ai-val.json", out_png)
        dummy_dir = self.root / "dummy-dir"
        dummy_dir.mkdir()
        env = self._clean_ai_env()
        env_with_model = self._clean_ai_env(dummy_dir)

        for extra in (
            ("--ai-denoise", "bogus"),
            ("--ai-denoise", "FAST"),
            ("--ai-denoise", "fast", "--ai-strength", "-0.1"),
            ("--ai-denoise", "fast", "--ai-strength", "1.1"),
            ("--ai-denoise", "fast", "--ai-strength", "nan"),
            ("--ai-denoise", "fast", "--ai-strength", "inf"),
            ("--ai-denoise", "fast", "--ai-strength", "abc"),
            ("--ai-denoise", "fast", "--ai-denoise", "quality"),
            ("--ai-denoise", "fast", "--ai-strength", "0.5", "--ai-strength", "0.6"),
            ("--ai-denoise", "fast", "--ai-model-dir", ""),
            ("--ai-denoise", "fast", "--ai-cache-dir", ""),
            ("--ai-denoise", "fast", "--ai-model-dir", "", "--ai-model-dir", str(dummy_dir)),
            ("--ai-denoise", "fast", "--ai-model-dir", str(dummy_dir), "--ai-model-dir", str(dummy_dir)),
            ("--ai-denoise", "fast", "--ai-cache-dir", str(dummy_dir), "--ai-cache-dir", str(dummy_dir)),
            ("--ai-strength", "0.5"),
            ("--ai-model-dir", str(dummy_dir)),
            ("--ai-cache-dir", str(dummy_dir)),
            ("--ai-model-dir", ""),
            ("--ai-cache-dir", ""),
            ("--ai-strength", "1.0", "--ai-model-dir", str(dummy_dir)),
        ):
            with self.subTest(extra=extra):
                proc = self.run_cli("--recipe", recipe, *extra, "--json", env=env_with_model)
                self.envelope(proc, "export", error="invalid_argument")
                self.assertFalse(out_png.exists())

        for bad_cmd in (
            ("--capabilities", "--ai-denoise", "fast", "--json"),
            ("--capabilities", "--ai-model-dir", "", "--json"),
            ("--capabilities", "--ai-cache-dir", "", "--json"),
            ("--recipe", recipe, "--print-recipe", "--ai-denoise", "fast", "--json"),
            ("--recipe", recipe, "--print-transfer", "--ai-denoise", "fast", "--json"),
            ("--info", pathlib.Path(__file__).parent / "fixtures/bayer-demosaic.dng", "--ai-denoise", "fast", "--json"),
        ):
            with self.subTest(bad_cmd=bad_cmd):
                proc = self.run_cli(*bad_cmd, env=env)
                self.envelope(proc, error="invalid_argument")

    def test_ai_denoise_hdr_raster_missing_and_empty_model_dir(self):
        env = self._clean_ai_env()
        caps = self.envelope(self.run_cli("--capabilities", "--json", env=env), "capabilities")["result"]
        ai_ready = caps["ai_denoise"]["available"] and caps["ai_denoise"]["hardware_available"]

        bayer = pathlib.Path(__file__).parent / "fixtures/bayer-demosaic.dng"
        empty_model = self.root / "empty-model-dir"
        empty_model.mkdir()
        cache_dir = self.root / "ai-cache"

        # Missing model dir (flag omitted and RAWLAB_AI_MODEL_DIR unset) -> ai_unavailable on all builds.
        out_missing = self.root / "missing-model.png"
        raw_recipe = self._write_v4_bayer_recipe("ai-missing.json", out_missing)
        env_missing = self.envelope(
            self.run_cli("--recipe", raw_recipe, "--ai-denoise", "fast", "--json", env=env),
            "export",
            error="ai_unavailable",
        )
        self.assertFalse(out_missing.exists())
        self.assertTrue(env_missing["error"]["message"])

        # Empty model dir -> ai_failed when AI+hardware available, ai_unavailable otherwise.
        expected_empty_code = "ai_failed" if ai_ready else "ai_unavailable"
        for label, extra_args, run_env in (
            ("flag", ("--ai-model-dir", str(empty_model)), env),
            ("env", (), self._clean_ai_env(empty_model)),
        ):
            with self.subTest(empty_model_via=label):
                out_empty = self.root / f"empty-model-{label}.png"
                r = self._write_v4_bayer_recipe(f"ai-empty-{label}.json", out_empty)
                err_env = self.envelope(
                    self.run_cli(
                        "--recipe", r, "--ai-denoise", "fast",
                        "--ai-cache-dir", str(cache_dir), *extra_args, "--json",
                        env=run_env,
                    ),
                    "export",
                    error=expected_empty_code,
                )
                self.assertFalse(out_empty.exists())
                self.assertTrue(err_env["error"]["message"])

        # HDR recipe -> invalid_argument.
        if caps.get("hdr") is not None:
            hdr_out = self.root / "hdr-ai.jpg"
            hdr_recipe = self.root / "hdr-ai.json"
            hdr_recipe.write_text(json.dumps({
                "schema_version": 14,
                "processing": {"family": "rawlab_hdr", "version": 7, "quality": "standard"},
                "input": {"path": str(bayer), "type": "raw"},
                "edits": {"exposure": {"ev": 0.0}, "white_balance": {"mode": "relative"}},
                "output": {"path": str(hdr_out), "format": "jpeg", "base_color": "srgb"},
            }), encoding="utf-8")
            self.envelope(
                self.run_cli("--recipe", hdr_recipe, "--ai-denoise", "fast", "--json", env=env),
                "export",
                error="invalid_argument",
            )
            self.assertFalse(hdr_out.exists())

        # Raster input -> invalid_argument (no fallback).
        if "raster" in caps["input_types"]:
            raster_src = pathlib.Path(__file__).parent / "fixtures/golden-raster.png"
            raster_out = self.root / "raster-ai.png"
            raster_recipe = self.root / "raster-ai.json"
            raster_recipe.write_text(json.dumps({
                "schema_version": 4,
                "input": {"path": str(raster_src), "type": "raster"},
                "edits": {"exposure": {"mode": "sensor"}, "white_balance": {"mode": "none"}},
                "output": {"path": str(raster_out), "format": "png"},
            }), encoding="utf-8")
            self.envelope(
                self.run_cli(
                    "--recipe", raster_recipe, "--ai-denoise", "fast",
                    "--ai-model-dir", str(empty_model), "--json",
                    env=env,
                ),
                "export",
                error="invalid_argument",
            )
            self.assertFalse(raster_out.exists())

    def test_ai_denoise_omitted_byte_identical_and_capture_sharpening(self):
        env = self._clean_ai_env()
        caps = self.envelope(self.run_cli("--capabilities", "--json", env=env), "capabilities")["result"]
        out_a = self.root / "baseline-a.png"
        out_b = self.root / "baseline-b.png"
        out_off = self.root / "cs-off.png"
        recipe_a = self._write_v4_bayer_recipe("base-a.json", out_a, raw_detail="on")
        recipe_b = self._write_v4_bayer_recipe("base-b.json", out_b, raw_detail="on")
        recipe_off = self._write_v4_bayer_recipe("base-off.json", out_off, raw_detail="off")

        res_a = self.envelope(self.run_cli("--recipe", recipe_a, "--json", env=env), "export")["result"]
        res_b = self.envelope(self.run_cli("--recipe", recipe_b, "--json", env=env), "export")["result"]
        self.assertEqual(out_a.read_bytes(), out_b.read_bytes())
        self.assertNotIn("ai_denoise", res_a)
        self.assertEqual(res_a["capture_sharpening"], {"active": True})

        res_off = self.envelope(self.run_cli("--recipe", recipe_off, "--json", env=env), "export")["result"]
        self.assertNotIn("ai_denoise", res_off)
        self.assertEqual(res_off["capture_sharpening"], {"active": False})

        v5_out = self.root / "baseline-v5.png"
        v5_doc = json.loads(recipe_a.read_text(encoding="utf-8"))
        v5_doc["processing"]["version"] = 5
        v5_doc["output"]["path"] = str(v5_out)
        recipe_v5 = self.root / "baseline-v5.json"
        recipe_v5.write_text(json.dumps(v5_doc), encoding="utf-8")
        res_v5 = self.envelope(self.run_cli("--recipe", recipe_v5, "--json", env=env), "export")["result"]
        self.assertNotIn("ai_denoise", res_v5)
        self.assertEqual(res_v5["capture_sharpening"], {"active": True})

        res_analyze = self.envelope(
            self.run_cli("--recipe", recipe_a, "--analyze", "--json", env=env), "analyze"
        )["result"]
        self.assertNotIn("ai_denoise", res_analyze)
        self.assertEqual(res_analyze["capture_sharpening"], {"active": True})

        if "raster" in caps["input_types"]:
            raster_src = pathlib.Path(__file__).parent / "fixtures/golden-raster.png"
            raster_out = self.root / "raster-plain.png"
            raster_recipe = self.root / "raster-plain.json"
            raster_recipe.write_text(json.dumps({
                "schema_version": 4,
                "input": {"path": str(raster_src), "type": "raster"},
                "edits": {"exposure": {"mode": "sensor"}, "white_balance": {"mode": "none"}},
                "output": {"path": str(raster_out), "format": "png"},
            }), encoding="utf-8")
            res_raster = self.envelope(
                self.run_cli("--recipe", raster_recipe, "--json", env=env), "export"
            )["result"]
            self.assertNotIn("ai_denoise", res_raster)
            self.assertNotIn("capture_sharpening", res_raster)

    def test_ai_denoise_worker_isolation_without_model(self):
        env = self._clean_ai_env()
        caps = self.envelope(self.run_cli("--capabilities", "--json", env=env), "capabilities")["result"]
        ai_ready = caps["ai_denoise"]["available"] and caps["ai_denoise"]["hardware_available"]

        out_standalone = self.root / "worker-standalone-plain.png"
        out_plain_1 = self.root / "worker-plain-1.png"
        out_plain_2 = self.root / "worker-plain-2.png"
        recipe_standalone = self._write_v4_bayer_recipe("ws.json", out_standalone)
        recipe_plain_1 = self._write_v4_bayer_recipe("wp1.json", out_plain_1)
        recipe_plain_2 = self._write_v4_bayer_recipe("wp2.json", out_plain_2)
        empty_model = self.root / "worker-empty-model"
        empty_model.mkdir()
        cache_dir = self.root / "worker-empty-cache"

        standalone_res = self.envelope(
            self.run_cli("--recipe", recipe_standalone, "--json", env=env), "export"
        )["result"]
        self.assertEqual(standalone_res["capture_sharpening"], {"active": True})
        standalone_bytes = out_standalone.read_bytes()

        proc = subprocess.Popen(
            [str(CLI), "--worker"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            env=env,
        )
        try:
            def send(args):
                proc.stdin.write(json.dumps({"protocol_version": 1, "args": [str(a) for a in args]}) + "\n")
                proc.stdin.flush()
                line_out = proc.stdout.readline()
                self.assertTrue(line_out, "worker exited unexpectedly")
                return json.loads(line_out)

            r1 = send(["--recipe", recipe_plain_1, "--json"])
            self.assertTrue(r1["ok"], r1)
            self.assertNotIn("ai_denoise", r1["result"])
            self.assertEqual(r1["result"]["capture_sharpening"], {"active": True})
            self.assertEqual(out_plain_1.read_bytes(), standalone_bytes)

            # Pass an empty model directory so AI-ready builds truly enable AI on the worker session
            # (sony2fuji_session_set_ai_denoise(enabled=1)) before failing in prepare_ai_json.
            rfail = send([
                "--recipe", recipe_plain_2, "--ai-denoise", "fast",
                "--ai-model-dir", empty_model, "--ai-cache-dir", cache_dir, "--json",
            ])
            self.assertFalse(rfail["ok"])
            self.assertEqual(rfail["error"]["code"], "ai_failed" if ai_ready else "ai_unavailable")
            self.assertFalse(out_plain_2.exists())

            # Immediately following plain render must disable AI on the worker session and match standalone output.
            r2 = send(["--recipe", recipe_plain_2, "--json"])
            self.assertTrue(r2["ok"], r2)
            self.assertNotIn("ai_denoise", r2["result"])
            self.assertEqual(r2["result"]["capture_sharpening"], {"active": True})
            self.assertEqual(out_plain_2.read_bytes(), standalone_bytes)

            proc.stdin.close()
            self.assertEqual(proc.wait(timeout=15), 0)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            for stream in (proc.stdin, proc.stdout, proc.stderr):
                if stream is not None and not stream.closed:
                    stream.close()

    def test_ai_denoise_real_inference_modes_cache_and_worker(self):
        env = self._clean_ai_env()
        caps = self.envelope(self.run_cli("--capabilities", "--json", env=env), "capabilities")["result"]
        if not (caps["ai_denoise"]["available"] and caps["ai_denoise"]["hardware_available"]):
            self.skipTest("AI denoise build or hardware GPU is unavailable")
        if AI_MODEL_DIR is None:
            self.skipTest("RAWLAB_TEST_AI_MODEL_DIR / --ai-model-dir not set")

        noisy_dng = self._write_noisy_bayer_dng(self.root / "noisy-256.dng")
        cache_dir = self.root / "real-ai-cache"
        out_plain = self.root / "real-plain.png"
        out_fast = self.root / "real-fast.png"
        out_quality = self.root / "real-quality.png"
        out_quality_ev = self.root / "real-quality-ev.png"
        out_prev = self.root / "real-quality-prev.png"

        r_plain = self._write_v4_bayer_recipe("rp.json", out_plain, source_path=noisy_dng)
        r_fast = self._write_v4_bayer_recipe("rf.json", out_fast, source_path=noisy_dng)
        r_quality = self._write_v4_bayer_recipe("rq.json", out_quality, source_path=noisy_dng)
        r_quality_ev = self._write_v4_bayer_recipe("rqev.json", out_quality_ev, exposure_ev=0.5, source_path=noisy_dng)

        res_plain = self.envelope(self.run_cli("--recipe", r_plain, "--json", env=env), "export")["result"]
        self.assertEqual(res_plain["capture_sharpening"], {"active": True})
        plain_bytes = out_plain.read_bytes()

        p_fast = self.run_cli(
            "--recipe", r_fast, "--ai-denoise", "fast", "--ai-strength", "0.75",
            "--ai-model-dir", AI_MODEL_DIR, "--ai-cache-dir", cache_dir, "--json",
            env=env,
        )
        res_fast = self.envelope(p_fast, "export")["result"]
        self.assertEqual(res_fast["ai_denoise"]["mode"], "fast")
        self.assertEqual(res_fast["ai_denoise"]["strength"], 0.75)
        self.assertTrue(res_fast["ai_denoise"]["backend"])
        self.assertEqual(res_fast["capture_sharpening"], {"active": False})
        self.assertIn("[ai-denoise]", p_fast.stderr)
        fast_bytes = out_fast.read_bytes()
        self.assertNotEqual(fast_bytes, plain_bytes)

        p_quality = self.run_cli(
            "--recipe", r_quality, "--ai-denoise", "quality", "--ai-strength", "0.75",
            "--ai-model-dir", AI_MODEL_DIR, "--ai-cache-dir", cache_dir, "--json",
            env=env,
        )
        res_quality = self.envelope(p_quality, "export")["result"]
        self.assertEqual(res_quality["ai_denoise"]["mode"], "quality")
        self.assertEqual(res_quality["ai_denoise"]["strength"], 0.75)
        self.assertTrue(res_quality["ai_denoise"]["backend"])
        self.assertEqual(res_quality["capture_sharpening"], {"active": False})
        quality_bytes = out_quality.read_bytes()
        self.assertNotEqual(quality_bytes, plain_bytes)

        # Real 256x256 noisy Bayer DNG must distinguish fast vs quality in both backend and output pixels.
        self.assertNotEqual(res_fast["ai_denoise"]["backend"], res_quality["ai_denoise"]["backend"])
        self.assertNotEqual(fast_bytes, quality_bytes)

        cache_before = {
            p.name: (p.stat().st_ino, p.stat().st_size)
            for p in cache_dir.iterdir() if p.is_file()
        }
        self.assertTrue(cache_before, "AI cache directory should contain cached files")

        # Re-render same photo with different exposure -> must hit disk cache (no re-inference or cache rewrite).
        p_hit = self.run_cli(
            "--recipe", r_quality_ev, "--ai-denoise", "quality", "--ai-strength", "0.75",
            "--ai-model-dir", AI_MODEL_DIR, "--ai-cache-dir", cache_dir, "--json",
            env=env,
        )
        res_hit = self.envelope(p_hit, "export")["result"]
        self.assertEqual(res_hit["ai_denoise"]["mode"], "quality")
        self.assertEqual(res_hit["ai_denoise"]["backend"], res_quality["ai_denoise"]["backend"])
        self.assertEqual(res_hit["capture_sharpening"], {"active": False})
        self.assertIn("[ai-denoise] loading", p_hit.stderr)
        self.assertNotIn("raw_denoise 0/", p_hit.stderr)
        self.assertNotIn("rgb_denoise 0/", p_hit.stderr)
        self.assertNotIn("saving 0/", p_hit.stderr)
        cache_after = {
            p.name: (p.stat().st_ino, p.stat().st_size)
            for p in cache_dir.iterdir() if p.is_file()
        }
        self.assertEqual(cache_after, cache_before)

        # --preview and --analyze with --ai-denoise quality (cache hits).
        p_prev = self.run_cli(
            "--recipe", r_quality, "--preview", out_prev, "--long-edge", "64",
            "--ai-denoise", "quality", "--ai-model-dir", AI_MODEL_DIR,
            "--ai-cache-dir", cache_dir, "--json",
            env=env,
        )
        res_prev = self.envelope(p_prev, "preview")["result"]
        self.assertEqual(res_prev["ai_denoise"]["mode"], "quality")
        self.assertEqual(res_prev["ai_denoise"]["strength"], 1.0)
        self.assertEqual(res_prev["ai_denoise"]["backend"], res_quality["ai_denoise"]["backend"])
        self.assertEqual(res_prev["capture_sharpening"], {"active": False})
        self.assertTrue(out_prev.is_file())

        p_an = self.run_cli(
            "--recipe", r_quality, "--analyze", "--ai-denoise", "quality",
            "--ai-model-dir", AI_MODEL_DIR, "--ai-cache-dir", cache_dir, "--json",
            env=env,
        )
        res_an = self.envelope(p_an, "analyze")["result"]
        self.assertEqual(res_an["ai_denoise"]["mode"], "quality")
        self.assertEqual(res_an["ai_denoise"]["backend"], res_quality["ai_denoise"]["backend"])
        self.assertEqual(res_an["capture_sharpening"], {"active": False})

        # Persistent worker switching: plain -> fast -> quality -> fast -> plain -> quality.
        w_out_p1 = self.root / "w-plain-1.png"
        w_out_f1 = self.root / "w-fast-1.png"
        w_out_q1 = self.root / "w-quality-1.png"
        w_out_f2 = self.root / "w-fast-2.png"
        w_out_p2 = self.root / "w-plain-2.png"
        w_out_q2 = self.root / "w-quality-2.png"
        wr_p1 = self._write_v4_bayer_recipe("wr-p1.json", w_out_p1, source_path=noisy_dng)
        wr_f1 = self._write_v4_bayer_recipe("wr-f1.json", w_out_f1, source_path=noisy_dng)
        wr_q1 = self._write_v4_bayer_recipe("wr-q1.json", w_out_q1, source_path=noisy_dng)
        wr_f2 = self._write_v4_bayer_recipe("wr-f2.json", w_out_f2, source_path=noisy_dng)
        wr_p2 = self._write_v4_bayer_recipe("wr-p2.json", w_out_p2, source_path=noisy_dng)
        wr_q2 = self._write_v4_bayer_recipe("wr-q2.json", w_out_q2, source_path=noisy_dng)

        proc = subprocess.Popen(
            [str(CLI), "--worker"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            env=env,
        )
        try:
            def send(args):
                proc.stdin.write(json.dumps({"protocol_version": 1, "args": [str(a) for a in args]}) + "\n")
                proc.stdin.flush()
                line_out = proc.stdout.readline()
                self.assertTrue(line_out, "worker exited unexpectedly")
                return json.loads(line_out)

            wp1 = send(["--recipe", wr_p1, "--json"])
            self.assertTrue(wp1["ok"], wp1)
            self.assertNotIn("ai_denoise", wp1["result"])
            self.assertEqual(wp1["result"]["capture_sharpening"], {"active": True})
            self.assertEqual(w_out_p1.read_bytes(), plain_bytes)

            wf1 = send([
                "--recipe", wr_f1, "--ai-denoise", "fast", "--ai-strength", "0.75",
                "--ai-model-dir", AI_MODEL_DIR, "--ai-cache-dir", cache_dir, "--json",
            ])
            self.assertTrue(wf1["ok"], wf1)
            self.assertEqual(wf1["result"]["ai_denoise"]["mode"], "fast")
            self.assertEqual(wf1["result"]["ai_denoise"]["backend"], res_fast["ai_denoise"]["backend"])
            self.assertEqual(wf1["result"]["capture_sharpening"], {"active": False})
            self.assertEqual(w_out_f1.read_bytes(), fast_bytes)

            wq1 = send([
                "--recipe", wr_q1, "--ai-denoise", "quality", "--ai-strength", "0.75",
                "--ai-model-dir", AI_MODEL_DIR, "--ai-cache-dir", cache_dir, "--json",
            ])
            self.assertTrue(wq1["ok"], wq1)
            self.assertEqual(wq1["result"]["ai_denoise"]["mode"], "quality")
            self.assertEqual(wq1["result"]["ai_denoise"]["backend"], res_quality["ai_denoise"]["backend"])
            self.assertEqual(wq1["result"]["capture_sharpening"], {"active": False})
            self.assertEqual(w_out_q1.read_bytes(), quality_bytes)

            wf2 = send([
                "--recipe", wr_f2, "--ai-denoise", "fast", "--ai-strength", "0.75",
                "--ai-model-dir", AI_MODEL_DIR, "--ai-cache-dir", cache_dir, "--json",
            ])
            self.assertTrue(wf2["ok"], wf2)
            self.assertEqual(wf2["result"]["ai_denoise"]["backend"], res_fast["ai_denoise"]["backend"])
            self.assertEqual(w_out_f2.read_bytes(), fast_bytes)

            wp2 = send(["--recipe", wr_p2, "--json"])
            self.assertTrue(wp2["ok"], wp2)
            self.assertNotIn("ai_denoise", wp2["result"])
            self.assertEqual(wp2["result"]["capture_sharpening"], {"active": True})
            self.assertEqual(w_out_p2.read_bytes(), plain_bytes)

            wq2 = send([
                "--recipe", wr_q2, "--ai-denoise", "quality", "--ai-strength", "0.75",
                "--ai-model-dir", AI_MODEL_DIR, "--ai-cache-dir", cache_dir, "--json",
            ])
            self.assertTrue(wq2["ok"], wq2)
            self.assertEqual(wq2["result"]["ai_denoise"]["backend"], res_quality["ai_denoise"]["backend"])
            self.assertEqual(w_out_q2.read_bytes(), quality_bytes)

            proc.stdin.close()
            self.assertEqual(proc.wait(timeout=15), 0)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            for stream in (proc.stdin, proc.stdout, proc.stderr):
                if stream is not None and not stream.closed:
                    stream.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=pathlib.Path, required=True)
    parser.add_argument("--raw", type=str)
    parser.add_argument("--default-raw", type=str)
    parser.add_argument("--ai-model-dir", type=str)
    arguments, remaining = parser.parse_known_args()
    CLI = arguments.cli.resolve()
    if arguments.raw:
        if not pathlib.Path(arguments.raw).is_file():
            print(f"FAIL agent_commands: --raw does not exist: {arguments.raw}", file=sys.stderr)
            sys.exit(1)
        RAW = pathlib.Path(arguments.raw).resolve()
    else:
        env_raw = os.environ.get("RAWLAB_TEST_RAW", "")
        if env_raw and not pathlib.Path(env_raw).is_file():
            print(f"FAIL agent_commands: RAWLAB_TEST_RAW does not exist: {env_raw}", file=sys.stderr)
            sys.exit(1)
        if arguments.default_raw and pathlib.Path(arguments.default_raw).is_file():
            RAW = pathlib.Path(arguments.default_raw).resolve()
        elif env_raw:
            RAW = pathlib.Path(env_raw).resolve()
        else:
            RAW = None
    if arguments.ai_model_dir:
        if not pathlib.Path(arguments.ai_model_dir).is_dir():
            print(f"FAIL agent_commands: --ai-model-dir does not exist: {arguments.ai_model_dir}", file=sys.stderr)
            sys.exit(1)
        AI_MODEL_DIR = pathlib.Path(arguments.ai_model_dir).resolve()
    else:
        env_ai_model_dir = os.environ.get("RAWLAB_TEST_AI_MODEL_DIR", "")
        if env_ai_model_dir:
            if not pathlib.Path(env_ai_model_dir).is_dir():
                print(
                    f"FAIL agent_commands: RAWLAB_TEST_AI_MODEL_DIR does not exist: {env_ai_model_dir}",
                    file=sys.stderr,
                )
                sys.exit(1)
            AI_MODEL_DIR = pathlib.Path(env_ai_model_dir).resolve()
        else:
            AI_MODEL_DIR = None
    program = unittest.main(argv=[__file__, *remaining], exit=False)
    if not program.result.wasSuccessful():
        sys.exit(1)
    if RAW is None:
        print("SKIP agent_commands: default RAW sample not present and RAWLAB_TEST_RAW not set")
        sys.exit(77)
