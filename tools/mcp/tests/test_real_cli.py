"""Opt-in MCP/CLI parity checks using an explicit trusted CLI build."""
import base64
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

from mcp import Client, StdioServerParameters


CLI = os.environ.get("RAWLAB_MCP_CLI")
ROOT = Path(__file__).resolve().parents[3]
_IS_DESKTOP_GUI_SYNC = sys.platform in ("darwin", "win32") or sys.platform.startswith("linux")
_IS_POSIX_GUI_SYNC = sys.platform == "darwin" or sys.platform.startswith("linux")


@unittest.skipUnless(CLI, "Set RAWLAB_MCP_CLI to run real CLI compatibility checks")
class RealCliTests(unittest.IsolatedAsyncioTestCase):
    async def test_v5_processing_versions_match_cli_pixels(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-v5-") as directory:
            root = Path(directory).resolve()
            source = root / "source.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            recipe = root / "recipe.json"
            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI, "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                for case, (version, extra) in enumerate(((1, {}), (2, {}), (2, {
                    "tone": {"black_point": .4, "white_point": -.3}, "color": {"vibrance": .6},
                }), (2, {
                    "color_grading": {"shadows": {"hue": 220, "saturation": 75},
                                      "midtones": {"hue": 110, "saturation": 0},
                                      "highlights": {"hue": 35.25, "saturation": 16.5}},
                    "tone": {"black_point": .25}, "color": {"vibrance": .5},
                }), (2, {
                    "tone": {"curve": {"mode": "custom", "points": [[0, 0], [.25, .12], [.75, .88], [1, 1]]},
                             "black_point": .25}, "color": {"vibrance": .5},
                }), (2, {
                    "effects": {"clarity": .65, "dehaze": -.4},
                    "tone": {"curve": {"mode": "custom", "points": [[0, 0], [.4, .3], [1, 1]]}},
                    "color_grading": {"shadows": {"hue": 220, "saturation": 20}},
                }))):
                    identity = {"family": "rawlab", "version": version, "quality": "standard"}
                    document = {
                        "schema_version": 5, "processing": identity, "input": {"path": source.name},
                        "edits": {"exposure": {"mode": "scene", "ev": 0.25}, **extra},
                        "output": {"path": f"mcp-{case}.png", "format": "png"},
                    }
                    recipe.write_text(json.dumps(document), encoding="utf-8")
                    validated = await client.call_tool("validate_recipe", {"recipe_path": str(recipe)})
                    self.assertFalse(validated.is_error)
                    self.assertEqual(validated.structured_content["result"]["processing"], identity)
                    for group, values in extra.items():
                        for field, value in values.items():
                            actual = validated.structured_content["result"]["edits"][group][field]
                            if isinstance(value, dict):
                                self.assertEqual(actual, value)
                            else:
                                self.assertAlmostEqual(actual, value, places=6)
                    preview = root / f"mcp-preview-{case}.png"
                    rendered = await client.call_tool("render_preview", {
                        "recipe_path": str(recipe), "output_path": str(preview), "long_edge": 1280,
                    })
                    self.assertFalse(rendered.is_error)
                    direct_preview = root / f"cli-preview-{case}.png"
                    direct = subprocess.run([CLI, "--recipe", str(recipe), "--preview", str(direct_preview),
                                             "--long-edge", "1280", "--json"], capture_output=True, timeout=120)
                    self.assertEqual(direct.returncode, 0, direct.stderr)
                    self.assertEqual(preview.read_bytes(), direct_preview.read_bytes())
                    exported = await client.call_tool("export_photo", {"recipe_path": str(recipe)})
                    self.assertFalse(exported.is_error)
                    document["output"]["path"] = f"cli-{case}.png"
                    recipe.write_text(json.dumps(document), encoding="utf-8")
                    direct = subprocess.run([CLI, "--recipe", str(recipe), "--json"], capture_output=True, timeout=120)
                    self.assertEqual(direct.returncode, 0, direct.stderr)
                    self.assertEqual((root / f"mcp-{case}.png").read_bytes(), (root / f"cli-{case}.png").read_bytes())

    async def test_five_tools_match_direct_cli_and_preserve_source(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-real-") as directory:
            root = Path(directory).resolve()
            source = root / "photo 空格.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            original = source.read_bytes()
            recipe = root / "recipe.json"
            document = {
                "schema_version": 4, "input": {"path": source.name},
                "edits": {"exposure": {"mode": "scene", "ev": 0.25}},
                "output": {"path": "mcp-export.png", "format": "png"},
            }
            recipe.write_text(json.dumps(document), encoding="utf-8")

            def direct(*arguments):
                process = subprocess.run([CLI, *map(str, arguments), "--json"],
                                         capture_output=True, encoding="utf-8", timeout=120)
                self.assertEqual(process.returncode, 0, process.stderr)
                value = json.loads(process.stdout)
                self.assertTrue(value["ok"])
                return value["result"]

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI, "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                async def call(name, **arguments):
                    value = await client.call_tool(name, arguments)
                    self.assertFalse(value.is_error, str(value))
                    return value.structured_content["result"]

                capabilities = direct("--capabilities")
                capabilities["recipe_versions"] = [
                    version for version in capabilities["recipe_versions"]
                    if version in range(1, 31)
                ]
                capabilities["commands"] = [
                    command for command in capabilities["commands"]
                    if command in (
                        "capabilities", "validate_recipe", "info", "preview", "export",
                        "analyze", "print_transfer", "import_xmp", "probe_input_profile", "list_dng_profiles",
                        "save_preset", "sync_photo_edit", "takeover",
                        "snapshots_list", "snapshots_create", "snapshots_get", "snapshots_rename", "snapshots_delete",
                    )
                ]
                self.assertEqual(await call("capabilities"), capabilities)
                raw_info = await call("image_info", image_path=str(source))
                self.assertEqual(raw_info, direct("--info", source))
                self.assertEqual(set(raw_info["focus_point"]), {
                    "available", "status", "source", "focus_mode",
                    "oriented_source_size", "point", "box",
                })
                self.assertFalse(raw_info["focus_point"]["available"])
                self.assertEqual(raw_info["focus_point"]["status"], "no_af_metadata")
                self.assertEqual(raw_info["focus_point"]["source"], "none")
                self.assertEqual(raw_info["focus_point"]["focus_mode"], "unknown")
                self.assertEqual(raw_info["focus_point"]["oriented_source_size"], {"width": 24, "height": 32})
                self.assertIsNone(raw_info["focus_point"]["point"])
                self.assertIsNone(raw_info["focus_point"]["box"])
                raster_png = root / "raster.png"
                ihdr = struct.pack(">IIBBBBB", 4, 3, 8, 2, 0, 0, 0)
                raw_rows = b"".join(b"\x00" + b"\x80\x80\x80" * 4 for _ in range(3))
                def png_chunk(kind: bytes, data: bytes) -> bytes:
                    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
                raster_png.write_bytes(
                    b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr) + png_chunk(b"IDAT", zlib.compress(raw_rows)) + png_chunk(b"IEND", b"")
                )
                raster_info = await call("image_info", image_path=str(raster_png))
                self.assertEqual(raster_info, direct("--info", raster_png))
                self.assertEqual(raster_info["focus_point"], {
                    "available": False,
                    "status": "not_raw",
                    "source": "none",
                    "focus_mode": "unknown",
                    "oriented_source_size": {"width": 4, "height": 3},
                    "point": None,
                    "box": None,
                })
                self.assertEqual(await call("validate_recipe", recipe_path=str(recipe)),
                                 direct("--recipe", recipe, "--print-recipe"))
                preview = root / "mcp-preview.png"
                mcp_result = await call("render_preview", recipe_path=str(recipe), output_path=str(preview), long_edge=1280)
                direct_result = direct("--recipe", recipe, "--preview", root / "cli-preview.png", "--long-edge", 1280)
                self.assertEqual({k: v for k, v in mcp_result.items() if k != "output_path"},
                                 {k: v for k, v in direct_result.items() if k != "output_path"})
                self.assertEqual(preview.read_bytes(), (root / "cli-preview.png").read_bytes())
                await call("export_photo", recipe_path=str(recipe))
                document["output"]["path"] = "cli-export.png"
                recipe.write_text(json.dumps(document), encoding="utf-8")
                direct("--recipe", recipe)
                self.assertEqual((root / "mcp-export.png").read_bytes(), (root / "cli-export.png").read_bytes())
                for hdr_version in (v for v in (14, 15) if v in capabilities["recipe_versions"]):
                    camera_source = root / "camera.dng"
                    shutil.copyfile(ROOT / "lutools/tests/fixtures/bayer-demosaic.dng", camera_source)
                    document = {
                        "schema_version": hdr_version,
                        "processing": {"family": "rawlab_hdr", "version": 7 if hdr_version == 14 else 8, "quality": "standard"},
                        "input": {"path": camera_source.name, "type": "raw", "camera_development": {
                            "white_balance_mode": "temperature", "temperature": 5300, "tint": 12}},
                        "edits": {"exposure": {"ev": .25}, "white_balance": {"mode": "relative"}},
                        "output": {"path": f"mcp-hdr-sdr-{hdr_version}.png", "format": "png"},
                    }
                    if hdr_version == 15:
                        document["edits"]["tone"] = {"curve": {"mode": "legacy", "points": [],
                            "channels": {"red": {"mode": "custom", "points": [[0, 0], [.5, .7], [1, 1]]}}}}
                    recipe.write_text(json.dumps(document), encoding="utf-8")
                    self.assertEqual(await call("validate_recipe", recipe_path=str(recipe)),
                                     direct("--recipe", recipe, "--print-recipe"))
                    await call("render_preview", recipe_path=str(recipe), output_path=str(root / f"mcp-hdr-preview-{hdr_version}.png"))
                    direct("--recipe", recipe, "--preview", root / f"cli-hdr-preview-{hdr_version}.png")
                    self.assertEqual((root / f"mcp-hdr-preview-{hdr_version}.png").read_bytes(), (root / f"cli-hdr-preview-{hdr_version}.png").read_bytes())
                    await call("export_photo", recipe_path=str(recipe))
                    document["output"]["path"] = f"cli-hdr-sdr-{hdr_version}.png"
                    recipe.write_text(json.dumps(document), encoding="utf-8")
                    direct("--recipe", recipe)
                    self.assertEqual((root / f"mcp-hdr-sdr-{hdr_version}.png").read_bytes(), (root / f"cli-hdr-sdr-{hdr_version}.png").read_bytes())

                document["edits"]["unknown_future_edit"] = 1
                document["output"]["path"] = "must-not-exist.png"
                recipe.write_text(json.dumps(document), encoding="utf-8")
                failure = await client.call_tool("export_photo", {"recipe_path": str(recipe)})
                self.assertTrue(failure.is_error)
                self.assertEqual(failure.structured_content["error"]["code"], "invalid_recipe")
                self.assertFalse((root / "must-not-exist.png").exists())
                recipe.write_text('{"schema_version": 4, "schema_version": 4}', encoding="utf-8")
                failure = await client.call_tool("export_photo", {"recipe_path": str(recipe)})
                self.assertTrue(failure.is_error)
                self.assertEqual(failure.structured_content["error"]["code"], "invalid_recipe")
            self.assertEqual(source.read_bytes(), original)
            self.assertEqual(list(root.glob(".rawlab-mcp-*")), [])

    async def test_symlink_input_and_output_parent_preserve_cli_fields_and_pixels(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-real-symlink-") as directory:
            root = Path(directory).resolve()
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            input_link = root / "photo-link.dng"
            input_link.symlink_to(source)
            physical = root / "physical"
            physical.mkdir()
            output_alias = root / "output-alias"
            output_alias.symlink_to(physical, target_is_directory=True)

            direct_info = subprocess.run(
                [CLI, "--info", str(input_link), "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertEqual(direct_info.returncode, 0, direct_info.stderr)
            direct_info_result = json.loads(direct_info.stdout)["result"]

            direct_recipe = root / "direct.json"
            direct_recipe.write_text(json.dumps({
                "schema_version": 4,
                "input": {"path": input_link.name},
                "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
                "output": {"path": str(output_alias / "direct.png"), "format": "png"},
            }), encoding="utf-8")
            direct_export = subprocess.run(
                [CLI, "--recipe", str(direct_recipe), "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertEqual(direct_export.returncode, 0, direct_export.stderr)
            direct_export_value = json.loads(direct_export.stdout)
            self.assertTrue(direct_export_value["ok"])

            mcp_recipe = root / "mcp.json"
            mcp_recipe.write_text(json.dumps({
                "schema_version": 4,
                "input": {"path": input_link.name},
                "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
                "output": {"path": str(output_alias / "mcp.png"), "format": "png"},
            }), encoding="utf-8")
            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                info = await client.call_tool("image_info", {"image_path": str(input_link)})
                self.assertFalse(info.is_error, str(info))
                self.assertEqual(info.structured_content["result"], direct_info_result)
                exported = await client.call_tool("export_photo", {"recipe_path": str(mcp_recipe)})
                self.assertFalse(exported.is_error, str(exported))
                self.assertEqual(
                    exported.structured_content["result"]["format"],
                    direct_export_value["result"]["format"],
                )
                self.assertEqual(
                    exported.structured_content["result"]["output_path"],
                    str(output_alias / "mcp.png"),
                )
            self.assertEqual((physical / "mcp.png").read_bytes(), (physical / "direct.png").read_bytes())
            self.assertEqual(list(root.glob(".rawlab-mcp-*")), [])

    async def test_recipe_source_keeps_raw_lexical_path_for_native_open(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-real-recipe-path-") as directory:
            root = Path(directory).resolve()
            allowed = root / "allowed"
            physical = allowed / "physical"
            nested = physical / "nested"
            allowed.mkdir()
            nested.mkdir(parents=True)
            alias = allowed / "alias"
            alias.symlink_to(nested, target_is_directory=True)
            source = allowed / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            document = {
                "schema_version": 4,
                "input": {"path": source.name},
                "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
                "output": {"path": "out.png", "format": "png"},
            }
            (physical / "edit.json").write_text(json.dumps(document), encoding="utf-8")
            # Win32 在打开文件前归一化 ..；POSIX 先跟随目录软链接。
            document["edits"]["exposure"]["ev"] = 0.5
            (allowed / "edit.json").write_text(json.dumps(document), encoding="utf-8")
            recipe = allowed / "alias" / ".." / "edit.json"

            direct = subprocess.run(
                [CLI, "--recipe", str(recipe), "--print-recipe", "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertEqual(direct.returncode, 0, direct.stderr)
            direct_result = json.loads(direct.stdout)["result"]
            self.assertEqual(direct_result["edits"]["exposure"]["ev"], 0.5 if os.name == "nt" else 0.0)

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(allowed), "--write-root", str(allowed),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                result = await client.call_tool("validate_recipe", {"recipe_path": str(recipe)})
                self.assertFalse(result.is_error, str(result))
                self.assertEqual(result.structured_content["result"], direct_result)

    async def test_missing_look_preserves_native_cli_error(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-real-missing-look-") as directory:
            root = Path(directory).resolve()
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            recipe = root / "recipe.json"
            recipe.write_text(json.dumps({
                "schema_version": 4,
                "input": {"path": source.name},
                "edits": {
                    "exposure": {"mode": "scene", "ev": 0.0},
                    "look": {"path": "missing.cube"},
                },
                "output": {"path": "mcp.png", "format": "png"},
            }), encoding="utf-8")

            direct = subprocess.run(
                [CLI, "--recipe", str(recipe), "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertNotEqual(direct.returncode, 0)
            direct_value = json.loads(direct.stdout)
            self.assertFalse(direct_value["ok"])
            self.assertEqual(
                (direct_value["error"]["code"], direct_value["error"]["status"]),
                ("unsupported", 2),
            )

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                result = await client.call_tool("export_photo", {"recipe_path": str(recipe)})
                self.assertTrue(result.is_error, str(result))
                self.assertEqual(
                    (result.structured_content["error"]["code"], result.structured_content["error"]["status"]),
                    ("unsupported", 2),
                )
            self.assertFalse((root / "mcp.png").exists())
            self.assertEqual(list(root.glob(".rawlab-mcp-*")), [])

    async def test_missing_output_parent_is_mcp_policy_not_native_parity(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-real-missing-parent-") as directory:
            root = Path(directory).resolve()
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            recipe = root / "recipe.json"
            recipe.write_text(json.dumps({
                "schema_version": 4,
                "input": {"path": source.name},
                "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
                "output": {"path": "missing/mcp.png", "format": "png"},
            }), encoding="utf-8")

            direct = subprocess.run(
                [CLI, "--recipe", str(recipe), "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertNotEqual(direct.returncode, 0)
            direct_value = json.loads(direct.stdout)
            self.assertFalse(direct_value["ok"])
            self.assertEqual(
                (direct_value["error"]["code"], direct_value["error"]["status"]),
                ("output_io_error", 6),
            )

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                result = await client.call_tool("export_photo", {"recipe_path": str(recipe)})
                self.assertTrue(result.is_error, str(result))
                self.assertEqual(
                    (result.structured_content["error"]["code"], result.structured_content["error"]["status"]),
                    ("invalid_argument", None),
                )
            self.assertFalse((root / "missing" / "mcp.png").exists())
            self.assertEqual(list(root.glob(".rawlab-mcp-*")), [])

    async def test_diagnose_image_matches_cli_and_schema(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-real-analyze-") as directory:
            root = Path(directory).resolve()
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            recipe = root / "recipe.json"
            recipe.write_text(json.dumps({
                "schema_version": 5,
                "processing": {"family": "rawlab", "version": 2, "quality": "standard"},
                "input": {"path": source.name},
                "edits": {
                    "exposure": {"mode": "scene", "ev": 0.35},
                    "tone": {"saturation": 1.15},
                    "color": {"vibrance": 0.25},
                },
                "output": {"path": "unused.png", "format": "png"},
            }), encoding="utf-8")

            direct_img = subprocess.run(
                [CLI, "--input", str(source), "--analyze", "--sample", "0.5,0.5,center", "--long-edge", "1024", "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertEqual(direct_img.returncode, 0, direct_img.stderr)
            direct_img_json = json.loads(direct_img.stdout)
            self.assertTrue(direct_img_json["ok"])
            self.assertNotIn("auto_diagnostics", direct_img_json["result"])
            self.assertNotIn("portrait_skin_check", direct_img_json["result"]["samples"][0])

            direct_recipe = subprocess.run(
                [CLI, "--recipe", str(recipe), "--analyze", "--sample", "0.5,0.5,skin", "--long-edge", "512", "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertEqual(direct_recipe.returncode, 0, direct_recipe.stderr)
            direct_recipe_json = json.loads(direct_recipe.stdout)
            self.assertTrue(direct_recipe_json["ok"])
            self.assertNotIn("auto_diagnostics", direct_recipe_json["result"])
            self.assertNotIn("portrait_skin_check", direct_recipe_json["result"]["samples"][0])

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                caps = await client.call_tool("capabilities")
                self.assertIn("analyze", caps.structured_content["result"]["commands"])
                self.assertIn(17, caps.structured_content["result"]["recipe_versions"])

                mcp_img = await client.call_tool("diagnose_image", {
                    "image_path": str(source),
                    "samples": ["0.5,0.5,center"],
                    "long_edge": 1024,
                })
                self.assertFalse(mcp_img.is_error, str(mcp_img))
                img_diag = mcp_img.structured_content["result"]
                self.assertIsInstance(img_diag.get("auto_diagnostics"), list)
                for key, val in direct_img_json["result"].items():
                    self.assertEqual(img_diag[key], val)

                mcp_recipe = await client.call_tool("diagnose_image", {
                    "recipe_path": str(recipe),
                    "samples": ["0.5,0.5,skin"],
                    "long_edge": 512,
                })
                self.assertFalse(mcp_recipe.is_error, str(mcp_recipe))
                diag = mcp_recipe.structured_content["result"]
                self.assertIsInstance(diag.get("auto_diagnostics"), list)
                for key, val in direct_recipe_json["result"].items():
                    if key != "samples":
                        self.assertEqual(diag[key], val)
                self.assertEqual(len(diag["samples"]), 1)
                for key, val in direct_recipe_json["result"]["samples"][0].items():
                    self.assertEqual(diag["samples"][0][key], val)
                self.assertIn("luma_zones", diag)
                self.assertIn("color_balance", diag)
                self.assertIn("saturation", diag)
                self.assertIn("hsl_channels", diag)
                self.assertIn("portrait_skin_check", diag["samples"][0])

    async def test_print_transfer_roundtrips_into_save_preset(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-print-transfer-") as directory:
            root = Path(directory).resolve()
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            recipe = root / "recipe_v17.json"
            recipe.write_text(json.dumps({
                "schema_version": 17,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "input": {"path": source.name, "type": "raw"},
                "edits": {
                    "exposure": {"mode": "preview", "ev": 0.45, "brightness": 1.0},
                    "white_balance": {"mode": "camera"},
                    "look": {"path": None, "strength": 1.0},
                    "tone": {
                        "contrast": 1.15,
                        "saturation": 1.1,
                        "highlights": 0.0,
                        "shadows": 0.1,
                        "s_curve": 0.0,
                        "black_point": -0.05,
                        "white_point": 0.05,
                        "curve": {
                            "mode": "custom",
                            "points": [[0.0, 0.0], [0.5, 0.56], [1.0, 1.0]],
                            "channels": {"red": {"mode": "custom", "points": [[0.0, 0.0], [1.0, 1.0]]}},
                            "apply_to_luminosity": True,
                            "parametric": {
                                "highlights": -10, "lights": 6, "darks": -4, "shadows": 12,
                                "split_shadow": 0.25, "split_midtone": 0.5, "split_highlight": 0.75,
                            },
                        },
                    },
                    "color": {"vibrance": 0.12},
                    "color_grading": {
                        "shadows": {"hue": 220, "saturation": 25, "luminance": -6},
                        "midtones": {"hue": 0, "saturation": 0, "luminance": 0},
                        "highlights": {"hue": 0, "saturation": 0, "luminance": 0},
                        "global": {"hue": 180, "saturation": 10, "luminance": 2},
                        "blending": 62,
                        "balance": -8,
                    },
                },
                "output": {"path": "unused.png", "format": "png"},
            }), encoding="utf-8")

            transfer = subprocess.run(
                [CLI, "--recipe", str(recipe), "--print-transfer", "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertEqual(transfer.returncode, 0, f"stdout={transfer.stdout} stderr={transfer.stderr}")
            transfer_doc = json.loads(transfer.stdout)
            self.assertTrue(transfer_doc["ok"])
            payload = transfer_doc["result"]

            data_dir = root / "appdata"
            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
                "--enable-gui-sync", "--data-dir", str(data_dir),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                saved = await client.call_tool("save_preset", {
                    "name": "CLI Transfer V17",
                    "values": payload["values"],
                    "is_raw": payload["source"]["is_raw"],
                    "processing_version": payload["source"]["processing_version"],
                })
                self.assertFalse(saved.is_error, str(saved))
                self.assertTrue((data_dir / "Presets" / "presets.json").is_file())

    async def test_gui_sync_end_to_end_presets_and_photo_edits(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-gui-e2e-") as directory:
            root = Path(directory).resolve()
            data_dir = root / "appdata"
            raw_photo = root / "photo.dng"
            sibling_photo = root / "sibling.jpg"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", raw_photo)
            sibling_photo.write_bytes(b"sibling-jpg")

            presets_dir = data_dir / "Presets"
            presets_dir.mkdir(parents=True)
            raw_unreadable = (
                '{  "name" : "Future V99",  "id": "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee", '
                '"created_at": 1, "updated_at": 1, '
                '"payload": { "payload_version": 99, "ratio": 1.000, "extra": [ 1, 2 ] }  }'
            )
            (presets_dir / "presets.json").write_text(
                '{"registry_version":1,"presets":[' + raw_unreadable + '],"retired_ids":["11111111-2222-4333-8444-555555555555"]}',
                encoding="utf-8",
            )

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
                "--enable-gui-sync", "--data-dir", str(data_dir),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            async with Client(params) as client:
                created = await client.call_tool("save_preset", {
                    "name": "  Real  Look\u00a0",
                    "values": {"light.exposure": 0.4, "light.curve.apply_to_luminosity": True},
                })
                self.assertFalse(created.is_error, str(created))
                self.assertEqual(created.structured_content["result"]["action"], "created")
                self.assertEqual(created.structured_content["result"]["name"], "Real  Look")

                dup = await client.call_tool("save_preset", {
                    "name": "Real  Look",
                    "values": {"light.exposure": 0.8},
                })
                self.assertTrue(dup.is_error)
                self.assertEqual(dup.structured_content["error"]["code"], "invalid_argument")

                updated = await client.call_tool("save_preset", {
                    "name": "Real  Look",
                    "values": {"light.exposure": 0.8},
                    "overwrite": True,
                })
                self.assertFalse(updated.is_error, str(updated))
                self.assertEqual(updated.structured_content["result"]["action"], "updated")

                raw_presets_text = (presets_dir / "presets.json").read_text(encoding="utf-8")
                self.assertIn(raw_unreadable, raw_presets_text)
                presets_doc = json.loads(raw_presets_text)
                self.assertEqual(presets_doc["retired_ids"], ["11111111-2222-4333-8444-555555555555"])
                self.assertTrue((presets_dir / "presets.db").is_file())
                self.assertTrue((presets_dir / ".presets.notify").is_file())

                bad_hdr = await client.call_tool("save_preset", {
                    "name": "Bad HDR v1",
                    "hdr_processing_version": 1,
                    "is_raw": False,
                    "values": {"light.curve": {"mode": "legacy", "points": []}},
                })
                self.assertTrue(bad_hdr.is_error)

                ok_hdr9 = await client.call_tool("save_preset", {
                    "name": "Good HDR v9",
                    "hdr_processing_version": 9,
                    "is_raw": False,
                    "values": {
                        "light.exposure": 0.3,
                        "light.curve.apply_to_luminosity": True,
                        "color.grading.global": {"hue": 40, "saturation": 20, "luminance": -5},
                    },
                })
                self.assertFalse(ok_hdr9.is_error, str(ok_hdr9))

                sync_first = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(raw_photo),
                    "adjustments": {"exposure": 0.65, "processing_version": 2},
                    "film_id": "builtin:classic_chrome",
                })
                if not _IS_DESKTOP_GUI_SYNC:
                    self.assertTrue(sync_first.is_error)
                    self.assertEqual(sync_first.structured_content["error"]["code"], "unsupported")
                    self.assertEqual(sync_first.structured_content["error"]["status"], 4)
                    return

                self.assertFalse(sync_first.is_error, str(sync_first))
                photo_key = sync_first.structured_content["result"]["photo_path"]
                edits_path = data_dir / "Edits" / "edits.json"
                self.assertTrue((data_dir / "Edits" / "edits.db").is_file())
                self.assertTrue((data_dir / "Edits" / ".edits.notify").is_file())
                edits_doc = json.loads(edits_path.read_text(encoding="utf-8"))

                sibling_slice = '{"customSibling":123.000,"identity":{"size":11}}'
                if _IS_POSIX_GUI_SYNC:
                    edits_doc["records"][photo_key]["state"]["settings"]["customUntouched"] = "keep-me"
                    edits_doc["processingMigrations"] = {
                        photo_key: {"status": "kept"},
                        str(sibling_photo): {"status": "keep-sibling"},
                    }
                    edits_text = (
                        '{"records":{'
                        + json.dumps(photo_key) + ':' + json.dumps(edits_doc["records"][photo_key])
                        + ',' + json.dumps(str(sibling_photo)) + ':' + sibling_slice
                        + '},"processingMigrations":' + json.dumps(edits_doc["processingMigrations"])
                        + ',"version":1}'
                    )
                else:
                    edits_doc["Records"][photo_key]["Settings"]["CustomUntouched"] = "keep-me"
                    edits_doc["MigrationReceipts"] = {
                        photo_key: {"Status": "kept"},
                        str(sibling_photo): {"Status": "keep-sibling"},
                    }
                    edits_text = (
                        '{"Records":{'
                        + json.dumps(photo_key) + ':' + json.dumps(edits_doc["Records"][photo_key])
                        + ',' + json.dumps(str(sibling_photo)) + ':' + sibling_slice
                        + '},"MigrationReceipts":' + json.dumps(edits_doc["MigrationReceipts"])
                        + ',"Version":1}'
                    )
                edits_path.write_text(edits_text, encoding="utf-8")

                sync_second = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(raw_photo),
                    "adjustments": {"exposure": 1.1, "processing_version": 3},
                })
                self.assertFalse(sync_second.is_error, str(sync_second))
                self.assertEqual(sync_second.structured_content["result"]["action"], "updated")

                final_edits_raw = edits_path.read_text(encoding="utf-8")
                self.assertIn(sibling_slice, final_edits_raw)
                final_edits = json.loads(final_edits_raw)
                if _IS_POSIX_GUI_SYNC:
                    self.assertEqual(final_edits["records"][photo_key]["state"]["settings"]["customUntouched"], "keep-me")
                    self.assertEqual(final_edits["records"][photo_key]["state"]["settings"]["exposure"], 1.1)
                    self.assertNotIn(photo_key, final_edits.get("processingMigrations", {}))
                    self.assertIn(str(sibling_photo), final_edits["processingMigrations"])
                else:
                    self.assertEqual(final_edits["Records"][photo_key]["Settings"]["CustomUntouched"], "keep-me")
                    self.assertEqual(final_edits["Records"][photo_key]["Settings"]["Values"][1], 1.1)
                    self.assertNotIn(photo_key, final_edits.get("MigrationReceipts", {}))
                    self.assertIn(str(sibling_photo), final_edits["MigrationReceipts"])

                # R5 MCP 四种旧 S 曲线组合（在开关关或开两套 CLI 下均成立）
                r5_p1 = root / "r5_only_s.ARW"
                r5_p2 = root / "r5_s_and_param.ARW"
                r5_p3 = root / "r5_explicit_hp.ARW"
                r5_p4 = root / "r5_existing_hp.ARW"
                for p in (r5_p1, r5_p2, r5_p3, r5_p4):
                    p.write_bytes(b"FAKE_RAW_R5")
                r5_param = {
                    "highlights": -25, "lights": 0, "darks": 0, "shadows": 0,
                    "split_shadow": 0.25, "split_midtone": 0.5, "split_highlight": 0.75,
                }
                c1_res = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(r5_p1),
                    "adjustments": {"s_curve": 20},
                })
                self.assertFalse(c1_res.is_error, str(c1_res))

                c2_res = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(r5_p2),
                    "adjustments": {"s_curve": 20, "tone_curve": {"parametric": r5_param}},
                })
                self.assertFalse(c2_res.is_error, str(c2_res))
                c2_key = c2_res.structured_content["result"]["photo_path"]
                c2_doc = json.loads(edits_path.read_text(encoding="utf-8"))
                if _IS_POSIX_GUI_SYNC:
                    self.assertNotIn("algorithm", c2_doc["records"][c2_key]["state"]["settings"]["toneCurveConfig"])
                else:
                    self.assertNotIn("algorithm", c2_doc["Records"][c2_key]["Settings"]["Curve"])

                c3_res = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(r5_p3),
                    "adjustments": {"s_curve": 20, "tone_curve": {"algorithm": "hue_preserving", "parametric": r5_param}},
                })
                self.assertTrue(c3_res.is_error)
                self.assertEqual(c3_res.structured_content["error"]["code"], "invalid_argument")

                seed_hp = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(r5_p4),
                    "adjustments": {"tone_curve": {
                        "mode": "custom",
                        "algorithm": "hue_preserving",
                        "points": [[0.0, 0.0], [0.35, 0.75], [0.65, 0.28], [1.0, 1.0]],
                    }},
                })
                self.assertFalse(seed_hp.is_error, str(seed_hp))
                c4_res = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(r5_p4),
                    "adjustments": {"s_curve": 20, "tone_curve": {"parametric": r5_param}},
                })
                self.assertTrue(c4_res.is_error)
                self.assertEqual(c4_res.structured_content["error"]["code"], "invalid_argument")

    def test_gui_sync_synchronous_default_cli_runner(self):
        from unittest.mock import patch
        from rawlab_mcp import gui_sync
        from rawlab_mcp.errors import AdapterError

        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-gui-sync-default-") as directory:
            root = Path(directory).resolve()
            data_dir = root / "appdata"
            photo = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", photo)

            with patch.dict(os.environ, {"RAWLAB_MCP_CLI": str(Path(CLI).resolve())}):
                preset_res = gui_sync.save_preset(
                    data_dir=data_dir,
                    name="SyncDefaultRunner",
                    values={"light.exposure": 0.35},
                )
                self.assertEqual(preset_res["action"], "created")
                self.assertTrue((data_dir / "Presets" / "presets.json").is_file())

                if _IS_DESKTOP_GUI_SYNC:
                    edit_res = gui_sync.sync_photo_edit(
                        data_dir=data_dir,
                        photo_canonical=photo,
                        adjustments={"exposure": 0.55},
                        is_raster=False,
                        film_id="builtin:classic_chrome",
                    )
                    self.assertEqual(edit_res["action"], "created")
                    self.assertEqual(edit_res["filmID"], "builtin:classic_chrome")
                    self.assertTrue((data_dir / "Edits" / "edits.json").is_file())
                else:
                    with self.assertRaises(AdapterError) as ctx:
                        gui_sync.sync_photo_edit(
                            data_dir=data_dir,
                            photo_canonical=photo,
                            adjustments={"exposure": 0.55},
                            is_raster=False,
                        )
                    self.assertEqual(ctx.exception.code, "unsupported")
                    self.assertEqual(ctx.exception.status, 4)

    async def test_v014_diagnose_print_transfer_save_preset_and_sync_photo_edit(self):
        def write_png_rgb8(path: Path, width: int, height: int, rows: list[bytes]):
            def chunk(kind: bytes, data: bytes) -> bytes:
                crc = zlib.crc32(kind + data) & 0xFFFFFFFF
                return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", crc)

            ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
            raw = b"".join(b"\x00" + row for row in rows)
            path.write_bytes(
                b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", ihdr)
                + chunk(b"IDAT", zlib.compress(raw))
                + chunk(b"IEND", b"")
            )

        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-v014-e2e-") as directory:
            root = Path(directory).resolve()
            data_dir = root / "appdata"
            source = root / "photo.dng"
            sibling_photo = root / "sibling.jpg"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            sibling_photo.write_bytes(b"sibling")

            portrait_png = root / "portrait_skin_variance.png"
            rows = []
            for y in range(24):
                row = bytearray()
                for x in range(24):
                    if x < 12:
                        row.extend((224, 156, 152))
                    else:
                        row.extend((214, 184, 136))
                rows.append(bytes(row))
            write_png_rgb8(portrait_png, 24, 24, rows)

            mono_png = root / "mono_scene.png"
            mono_rows = [bytes([128, 128, 128] * 16) for _ in range(16)]
            write_png_rgb8(mono_png, 16, 16, mono_rows)

            sel_bands = {
                b: {"cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0}
                for b in ("reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks")
            }
            sel_bands["reds"] = {"cyan": -15.0, "magenta": 8.0, "yellow": 6.0, "black": -2.0}
            sel_bands["cyans"] = {"cyan": 12.0, "magenta": -4.0, "yellow": -10.0, "black": 3.0}
            bw_mixer = {"red": 25.5, "orange": 18.25, "yellow": 12.0, "green": -15.5, "aqua": -28.0, "blue": -35.25, "purple": 10.5, "magenta": 6.25}
            swatches = [{
                "src_hue": 19.5, "src_saturation": 0.28, "src_luminance": 0.72,
                "hue_shift": 3.5, "saturation_shift": -8.0, "luminance_shift": 2.5,
                "variance": -32.0, "range": 55.0, "hue_range": 48.0,
                "sat_range": 50.0, "lum_range": 52.0, "enabled": True,
            }]
            recipe = root / "recipe_v20.json"
            recipe.write_text(json.dumps({
                "schema_version": 20,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "input": {"path": source.name, "type": "raw"},
                "edits": {
                    "exposure": {"mode": "preview", "ev": 0.2, "brightness": 1.0},
                    "white_balance": {"mode": "camera"},
                    "look": {"path": None, "strength": 1.0},
                    "tone": {"contrast": 1.08, "saturation": 1.04, "highlights": -0.1, "shadows": 0.15, "s_curve": 0.0},
                    "color": {
                        "vibrance": 0.06,
                        "calibration": {
                            "shadow_tint": -12.0, "red_hue": 8.5, "red_saturation": 14.0,
                            "green_hue": -6.0, "green_saturation": 5.5, "blue_hue": -10.5, "blue_saturation": 18.0,
                        },
                        "point_color": {"swatches": swatches},
                        "selective_color": {"method": "absolute", "bands": sel_bands},
                        "bw": {"enabled": True, "mixer": bw_mixer},
                    },
                    "detail": {"sharpening": 0.25, "luminance_v2": True, "sharpening_radius": 1.4, "sharpening_detail": 42.5, "sharpening_masking": 62.0},
                    "effects": {
                        "texture": 0.325,
                        "grain_tone_curve": "negative_asymmetric",
                        "grain_format_preset": "135",
                        "halation": {"amount": 28.5, "threshold": 82.0, "radius": 45.5, "hue": -14.0},
                        "bloom": {"amount": 22.25, "threshold": 68.0, "radius": 52.5},
                    },
                    "lens_correction": {
                        "distortion": False, "tca": False, "vignetting": False, "auto_crop": True, "profile_id": None,
                        "defringe_purple_amount": 6.5, "defringe_purple_hue": 35.0,
                        "defringe_green_amount": 4.25, "defringe_green_hue": 65.0,
                    },
                },
                "output": {"path": "unused.png", "format": "png"},
            }), encoding="utf-8")

            transfer = subprocess.run(
                [CLI, "--recipe", str(recipe), "--print-transfer", "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertEqual(transfer.returncode, 0, f"stdout={transfer.stdout} stderr={transfer.stderr}")
            transfer_payload = json.loads(transfer.stdout)["result"]
            transfer_values = transfer_payload["values"]

            expected_v014_keys = {
                "color.calibration.shadow_tint", "color.calibration.red_hue", "color.calibration.red_saturation",
                "color.calibration.green_hue", "color.calibration.green_saturation", "color.calibration.blue_hue", "color.calibration.blue_saturation",
                "color.point_color", "color.selective_color", "color.bw.enabled", "color.bw.mixer",
                "effects.texture", "effects.grain.tone_curve", "effects.grain.format_preset",
                "effects.halation.amount", "effects.halation.threshold", "effects.halation.radius", "effects.halation.hue",
                "effects.bloom.amount", "effects.bloom.threshold", "effects.bloom.radius",
                "detail.sharpening.luminance_v2", "detail.sharpening.radius", "detail.sharpening.detail", "detail.sharpening.masking",
                "geometry.lens.defringe_purple_amount", "geometry.lens.defringe_purple_hue",
                "geometry.lens.defringe_green_amount", "geometry.lens.defringe_green_hue",
            }
            self.assertTrue(expected_v014_keys.issubset(transfer_values.keys()))
            self.assertAlmostEqual(transfer_values["effects.texture"], 32.5, places=3)
            self.assertEqual(transfer_values["effects.grain.tone_curve"], "negative_asymmetric")
            self.assertEqual(transfer_values["effects.grain.format_preset"], "135")
            self.assertTrue(transfer_values["detail.sharpening.luminance_v2"])
            self.assertAlmostEqual(transfer_values["detail.sharpening.masking"], 62.0, places=3)

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
                "--enable-gui-sync", "--data-dir", str(data_dir),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})

            async with Client(params) as client:
                diag_portrait = await client.call_tool("diagnose_image", {
                    "image_path": str(portrait_png),
                    "samples": ["0.25,0.5,face_cheek", "0.75,0.5,face_forehead"],
                })
                self.assertFalse(diag_portrait.is_error, str(diag_portrait))
                p_res = diag_portrait.structured_content["result"]
                self.assertTrue(p_res["portrait_diagnostics"]["blotchy_variance_detected"])
                self.assertIn("color.point_color", " ".join(p_res["portrait_diagnostics"]["recommendations"]))
                self.assertIn("color.point_color", " ".join(p_res["auto_diagnostics"]))
                self.assertEqual(p_res["v014_guidance"]["detail_and_texture"]["recommended_masking_min"], 50.0)

                diag_mono = await client.call_tool("diagnose_image", {
                    "image_path": str(mono_png),
                })
                self.assertFalse(diag_mono.is_error, str(diag_mono))
                m_res = diag_mono.structured_content["result"]
                self.assertTrue(m_res["v014_guidance"]["film_and_color"]["monochrome_candidate"])
                self.assertIn("color.bw.enabled=true", " ".join(m_res["auto_diagnostics"]))

                saved = await client.call_tool("save_preset", {
                    "name": "All 29 V20 Fields",
                    "values": transfer_values,
                    "is_raw": transfer_payload["source"]["is_raw"],
                    "processing_version": transfer_payload["source"]["processing_version"],
                })
                self.assertFalse(saved.is_error, str(saved))
                presets_doc = json.loads((data_dir / "Presets" / "presets.json").read_text(encoding="utf-8"))
                saved_vals = presets_doc["presets"][0]["payload"]["values"]
                for k in expected_v014_keys:
                    self.assertIn(k, saved_vals, f"Preset dropped {k}")

                all_29_adjustments = {
                    "processing_version": 3,
                    "texture": 32.5,
                    "calibration": {
                        "shadow_tint": -12.0, "red_hue": 8.5, "red_saturation": 14.0,
                        "green_hue": -6.0, "green_saturation": 5.5, "blue_hue": -10.5, "blue_saturation": 18.0,
                    },
                    "point_color": {"swatches": swatches},
                    "selective_color": {"method": "absolute", "bands": sel_bands},
                    "bw": {"enabled": True, "mixer": bw_mixer},
                    "sharpen_v2": {"luminance_v2": True, "radius": 1.4, "detail": 42.5, "masking": 62.0},
                    "film_optics": {
                        "halation_amount": 28.5, "halation_threshold": 82.0, "halation_radius": 45.5, "halation_hue": -14.0,
                        "bloom_amount": 22.25, "bloom_threshold": 68.0, "bloom_radius": 52.5,
                    },
                    "photo_effects": {"grain_tone_curve": "negative_asymmetric", "grain_format_preset": "135"},
                    "lens_correction": {
                        "defringe_purple_amount": 6.5, "defringe_purple_hue": 35.0,
                        "defringe_green_amount": 4.25, "defringe_green_hue": 65.0,
                    },
                }
                synced = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(source),
                    "adjustments": all_29_adjustments,
                    "film_id": "builtin:classic_chrome",
                })
                if not _IS_DESKTOP_GUI_SYNC:
                    self.assertTrue(synced.is_error)
                    self.assertEqual(synced.structured_content["error"]["status"], 4)
                    return

                self.assertFalse(synced.is_error, str(synced))
                photo_key = synced.structured_content["result"]["photo_path"]
                edits_path = data_dir / "Edits" / "edits.json"
                edits_doc = json.loads(edits_path.read_text(encoding="utf-8"))
                sibling_slice = '{"customSibling":42,"identity":{"size":7}}'
                if _IS_POSIX_GUI_SYNC:
                    st = edits_doc["records"][photo_key]["state"]["settings"]
                    self.assertEqual(st["atmosphere"]["texture"], 32.5)
                    self.assertEqual(st["cameraCalibration"]["shadowTint"], -12.0)
                    self.assertEqual(len(st["pointColor"]["swatches"]), 1)
                    self.assertEqual(st["selectiveColor"]["method"], "absolute")
                    self.assertTrue(st["bwMixer"]["enabled"])
                    self.assertEqual(st["sharpenV2"]["masking"], 62.0)
                    self.assertEqual(st["filmOptics"]["halationAmount"], 28.5)
                    self.assertEqual(st["photoEffects"]["grainToneCurve"], "negative_asymmetric")
                    self.assertEqual(st["photoEffects"]["grainFormatPreset"], "135")
                    self.assertEqual(st["lensCorrection"]["defringePurpleAmount"], 6.5)

                    st["hdr"] = {"mode": "hdr", "peakLimit": 2.5}
                    st["aiDenoiseEnabled"] = True
                    st["aiDenoiseStrength"] = 72.0
                    st["aiDenoiseBlend"] = 68.0
                    st["lutID"] = "builtin:classic_chrome"
                    st["futureV15Field"] = {"nested": [1, 2, 3]}
                    edits_raw = (
                        '{"records":{'
                        + json.dumps(photo_key) + ':' + json.dumps(edits_doc["records"][photo_key])
                        + ',' + json.dumps(str(sibling_photo)) + ':' + sibling_slice
                        + '},"version":1}'
                    )
                else:
                    st = edits_doc["Records"][photo_key]["Settings"]
                    self.assertEqual(st["Atmosphere"]["Texture"], 32.5)
                    self.assertEqual(st["Effects"]["GrainToneCurve"], "negative_asymmetric")
                    self.assertEqual(st["Effects"]["GrainFormatPreset"], "135")
                    self.assertEqual(st["Lens"]["DefringePurpleAmount"], 6.5)
                    st["HDR"] = {"Mode": "hdr", "PeakLimit": 2.5}
                    st["AIDenoiseEnabled"] = True
                    st["aiDenoiseStrength"] = 72.0
                    st["AIDenoiseBlend"] = 68.0
                    st["lutID"] = "builtin:classic_chrome"
                    st["FutureV15Field"] = {"nested": [1, 2, 3]}
                    edits_raw = (
                        '{"Records":{'
                        + json.dumps(photo_key) + ':' + json.dumps(edits_doc["Records"][photo_key])
                        + ',' + json.dumps(str(sibling_photo)) + ':' + sibling_slice
                        + '},"Version":1}'
                    )
                edits_path.write_text(edits_raw, encoding="utf-8")

                reset_sync = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(source),
                    "adjustments": {
                        "texture": None,
                        "calibration": None,
                        "point_color": {"swatches": []},
                        "selective_color": None,
                        "bw": {"enabled": False},
                        "sharpen_v2": None,
                        "film_optics": None,
                    },
                })
                self.assertFalse(reset_sync.is_error, str(reset_sync))
                after_raw = edits_path.read_text(encoding="utf-8")
                self.assertIn(sibling_slice, after_raw)
                after_doc = json.loads(after_raw)
                if _IS_POSIX_GUI_SYNC:
                    st2 = after_doc["records"][photo_key]["state"]["settings"]
                    for erased in ("atmosphere", "cameraCalibration", "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics"):
                        self.assertNotIn(erased, st2, f"Expected {erased} erased after reset")
                    self.assertEqual(st2["hdr"], {"mode": "hdr", "peakLimit": 2.5})
                    self.assertTrue(st2["aiDenoiseEnabled"])
                    self.assertEqual(st2["aiDenoiseStrength"], 72.0)
                    self.assertEqual(st2["aiDenoiseBlend"], 68.0)
                    self.assertEqual(st2["lutID"], "builtin:classic_chrome")
                    self.assertEqual(st2["futureV15Field"], {"nested": [1, 2, 3]})
                else:
                    st2 = after_doc["Records"][photo_key]["Settings"]
                    for erased in ("Atmosphere", "CameraCalibration", "PointColor", "SelectiveColor", "BwMixer", "SharpenV2", "FilmOptics"):
                        self.assertNotIn(erased, st2, f"Expected {erased} erased after reset")
                    self.assertEqual(st2["HDR"], {"Mode": "hdr", "PeakLimit": 2.5})
                    self.assertTrue(st2["AIDenoiseEnabled"])
                    self.assertEqual(st2["aiDenoiseStrength"], 72.0)
                    self.assertEqual(st2["AIDenoiseBlend"], 68.0)
                    self.assertEqual(st2["lutID"], "builtin:classic_chrome")
                    self.assertEqual(st2["FutureV15Field"], {"nested": [1, 2, 3]})

    async def test_v21_analog_mcp_validate_transfer_and_save_preset(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-v21-") as directory:
            root = Path(directory).resolve()
            data_dir = root / "app-data"
            source = root / "sample.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)

            diff_obj = {"enabled": True, "family": "Black Pro-Mist", "preset": "Quarter", "intensity": 1.1}
            film_obj = {
                "enabled": True,
                "stock": "Portra 400",
                "format": "35mm",
                "strength": 0.85,
                "grain": {"enabled": False, "amount": 1.0, "exposure_coupling": 1.0},
            }
            recipe = root / "recipe_v21.json"
            recipe.write_text(json.dumps({
                "schema_version": 21,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "input": {"path": source.name, "type": "raw"},
                "edits": {
                    "exposure": {"mode": "preview", "ev": 0.0, "brightness": 1.0},
                    "white_balance": {"mode": "camera"},
                    "optical_diffusion": diff_obj,
                    "film_emulsion": film_obj,
                },
                "output": {"path": "unused.png", "format": "png"},
            }), encoding="utf-8")

            transfer = subprocess.run(
                [CLI, "--recipe", str(recipe), "--print-transfer", "--json"],
                capture_output=True, encoding="utf-8", check=False, timeout=120,
            )
            self.assertEqual(transfer.returncode, 0, f"stdout={transfer.stdout} stderr={transfer.stderr}")
            transfer_payload = json.loads(transfer.stdout)["result"]
            transfer_values = transfer_payload["values"]
            self.assertEqual(transfer_values["looks.optical_diffusion"], diff_obj)
            self.assertEqual(transfer_values["looks.film_emulsion"], film_obj)

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
                "--enable-gui-sync", "--data-dir", str(data_dir),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})

            async with Client(params) as client:
                caps = await client.call_tool("capabilities", {})
                self.assertFalse(caps.is_error, str(caps))
                self.assertIn(21, caps.structured_content["result"]["recipe_versions"])

                validated = await client.call_tool("validate_recipe", {"recipe_path": str(recipe)})
                self.assertFalse(validated.is_error, str(validated))
                self.assertEqual(validated.structured_content["result"]["schema_version"], 21)

                saved = await client.call_tool("save_preset", {
                    "name": "V21 Analog RoundTrip",
                    "values": transfer_values,
                    "is_raw": transfer_payload["source"]["is_raw"],
                    "processing_version": transfer_payload["source"]["processing_version"],
                })
                self.assertFalse(saved.is_error, str(saved))
                presets_doc = json.loads((data_dir / "Presets" / "presets.json").read_text(encoding="utf-8"))
                saved_vals = presets_doc["presets"][0]["payload"]["values"]
                self.assertEqual(saved_vals["looks.optical_diffusion"], diff_obj)
                self.assertEqual(saved_vals["looks.film_emulsion"], film_obj)

    async def test_v22_local_masks_and_spot_heal_parity_and_sync(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-v22-") as directory:
            root = Path(directory).resolve()
            data_dir = root / "appdata"
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)

            local_masks = {
                "layers": [{
                    "id": "v22-layer",
                    "name": "Mask Stack",
                    "enabled": True,
                    "inverted": False,
                    "amount": 90.0,
                    "components": [
                        {"id": "lin", "kind": "linear_gradient", "op": "add", "enabled": True, "inverted": False, "opacity": 100.0,
                         "linear": {"start": {"x": 0.5, "y": 0.0}, "end": {"x": 0.5, "y": 0.8}, "feather": 80.0}},
                        {"id": "rad", "kind": "radial_gradient", "op": "add", "enabled": True, "inverted": False, "opacity": 80.0,
                         "radial": {"center": {"x": 0.5, "y": 0.5}, "radius_x": 0.3, "radius_y": 0.3, "rotation_deg": 10.0, "feather": 50.0, "midpoint": 50.0}},
                        {"id": "br", "kind": "brush", "op": "add", "enabled": True, "inverted": False, "opacity": 100.0,
                         "brush": {"strokes": [{"radius": 0.06, "feather": 40.0, "flow": 100.0, "density": 100.0, "auto_mask": True, "erase": False,
                                                "points": [{"x": 0.3, "y": 0.5}, {"x": 0.4, "y": 0.5}]}]}},
                        {"id": "lum", "kind": "luminance_range", "op": "intersect", "enabled": True, "inverted": False, "opacity": 100.0,
                         "luminance_range": {"low": 0.1, "high": 0.9, "low_feather": 0.05, "high_feather": 0.05}},
                        {"id": "col", "kind": "color_range", "op": "add", "enabled": True, "inverted": False, "opacity": 60.0,
                         "color_range": {"src_hue": 25.0, "src_saturation": 0.5, "src_luminance": 0.5, "range": 50.0, "hue_range": 45.0, "sat_range": 50.0, "lum_range": 50.0}},
                        {"id": "lsp", "kind": "low_sat_protect", "op": "subtract", "enabled": True, "inverted": False, "opacity": 100.0,
                         "low_sat_protect": {"threshold": 0.25, "feather": 0.2, "strength": 75.0}},
                    ],
                    "adjustments": {
                        "exposure_ev": 0.3,
                        "tone_curve": {"mode": "custom", "points": [[0.0, 0.0], [0.5, 0.58], [1.0, 1.0]]},
                        "clarity": 0.2,
                    },
                }]
            }
            spot_heal = {
                "items": [
                    {"id": "auto-c", "mode": "heal", "shape": "circle", "source_mode": "auto", "enabled": True, "radius": 0.03, "feather": 50.0, "opacity": 100.0, "target": {"x": 0.7, "y": 0.5}},
                    {"id": "man-s", "mode": "clone", "shape": "stroke", "source_mode": "manual", "enabled": True, "radius": 0.02, "feather": 30.0, "opacity": 100.0,
                     "target": {"x": 0.25, "y": 0.25}, "source": {"x": 0.75, "y": 0.75}, "points": [{"x": 0.25, "y": 0.25}, {"x": 0.35, "y": 0.28}]},
                ]
            }

            recipe = root / "v22.json"
            doc = {
                "schema_version": 22,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "input": {"path": source.name, "type": "raw"},
                "edits": {
                    "exposure": {"mode": "preview", "ev": 0.15, "brightness": 1.0},
                    "white_balance": {"mode": "camera"},
                    "local_masks": local_masks,
                    "spot_heal": spot_heal,
                },
                "output": {"path": "mcp-v22.png", "format": "png"},
            }
            recipe.write_text(json.dumps(doc), encoding="utf-8")

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
                "--enable-gui-sync", "--data-dir", str(data_dir),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})

            async with Client(params) as client:
                validated = await client.call_tool("validate_recipe", {"recipe_path": str(recipe)})
                self.assertFalse(validated.is_error, str(validated))
                direct_val = subprocess.run([CLI, "--recipe", str(recipe), "--print-recipe", "--json"],
                                            capture_output=True, encoding="utf-8", check=True, timeout=120)
                self.assertEqual(validated.structured_content["result"], json.loads(direct_val.stdout)["result"])

                mcp_prev = root / "mcp-v22-prev.png"
                cli_prev = root / "cli-v22-prev.png"
                prev_res = await client.call_tool("render_preview", {
                    "recipe_path": str(recipe), "output_path": str(mcp_prev), "long_edge": 128,
                })
                self.assertFalse(prev_res.is_error, str(prev_res))
                subprocess.run([CLI, "--recipe", str(recipe), "--preview", str(cli_prev), "--long-edge", "128", "--json"],
                               capture_output=True, check=True, timeout=120)
                self.assertEqual(mcp_prev.read_bytes(), cli_prev.read_bytes())

                exp_res = await client.call_tool("export_photo", {"recipe_path": str(recipe)})
                self.assertFalse(exp_res.is_error, str(exp_res))
                doc["output"]["path"] = "cli-v22.png"
                recipe.write_text(json.dumps(doc), encoding="utf-8")
                subprocess.run([CLI, "--recipe", str(recipe), "--json"], capture_output=True, check=True, timeout=120)
                self.assertEqual((root / "mcp-v22.png").read_bytes(), (root / "cli-v22.png").read_bytes())

                bad_doc = json.loads(json.dumps(doc))
                bad_doc["edits"]["spot_heal"]["items"][0]["radius"] = 0.0001
                bad_doc["output"]["path"] = "bad-v22.png"
                bad_recipe = root / "bad-v22.json"
                bad_recipe.write_text(json.dumps(bad_doc), encoding="utf-8")
                bad_res = await client.call_tool("validate_recipe", {"recipe_path": str(bad_recipe)})
                self.assertTrue(bad_res.is_error)
                self.assertEqual(bad_res.structured_content["error"]["code"], "invalid_recipe")
                self.assertFalse((root / "bad-v22.png").exists())

                sync_res = await client.call_tool("sync_photo_edit", {
                    "photo_path": str(source),
                    "adjustments": {"local_masks": local_masks, "spot_heal": spot_heal},
                })
                if _IS_DESKTOP_GUI_SYNC:
                    self.assertFalse(sync_res.is_error, str(sync_res))
                    photo_key = sync_res.structured_content["result"]["photo_path"]
                    edits_path = data_dir / "Edits" / "edits.json"
                    edits_doc = json.loads(edits_path.read_text(encoding="utf-8"))
                    if _IS_POSIX_GUI_SYNC:
                        st = edits_doc["records"][photo_key]["state"]["settings"]
                        self.assertEqual(st["schemaVersion"], 22)
                        self.assertEqual(len(st["localMasks"]["layers"]), 1)
                        self.assertEqual(len(st["spotHeal"]["items"]), 2)
                    else:
                        st = edits_doc["Records"][photo_key]["Settings"]
                        self.assertEqual(st["SchemaVersion"], 22)
                        self.assertEqual(len(st["LocalMasks"]["layers"]), 1)
                        self.assertEqual(len(st["SpotHeal"]["items"]), 2)

                    reset_res = await client.call_tool("sync_photo_edit", {
                        "photo_path": str(source),
                        "adjustments": {"local_masks": None, "spot_heal": None},
                    })
                    self.assertFalse(reset_res.is_error, str(reset_res))
                    after_doc = json.loads(edits_path.read_text(encoding="utf-8"))
                    if _IS_POSIX_GUI_SYNC:
                        st2 = after_doc["records"][photo_key]["state"]["settings"]
                        self.assertNotIn("localMasks", st2)
                        self.assertNotIn("spotHeal", st2)
                        self.assertNotIn("schemaVersion", st2)
                    else:
                        st2 = after_doc["Records"][photo_key]["Settings"]
                        self.assertNotIn("LocalMasks", st2)
                        self.assertNotIn("SpotHeal", st2)
                        self.assertNotIn("SchemaVersion", st2)

    async def test_gui_sync_end_to_end_snapshots_roundtrip_and_isolation(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-snapshots-e2e-") as directory:
            root = Path(directory).resolve()
            data_dir = root / "appdata"
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
                "--enable-gui-sync", "--data-dir", str(data_dir),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})

            async with Client(params) as client:
                caps = await client.call_tool("capabilities", {})
                self.assertFalse(caps.is_error, str(caps))
                for cmd in ("snapshots_list", "snapshots_create", "snapshots_get", "snapshots_rename", "snapshots_delete"):
                    self.assertIn(cmd, caps.structured_content["result"]["commands"])

                sdr_res = await client.call_tool("create_edit_snapshot", {
                    "photo_key": str(source),
                    "rendition": "sdr",
                    "name": "  Golden  Hour\u00a0",
                    "schema_version": 23,
                    "payload": {
                        "filmID": "builtin:classic_chrome",
                        "masterRecipeID": None,
                        "settings": {
                            "settingsVersion": 2,
                            "processing": {"family": "rawlab", "quality": "standard", "version": 4},
                            "rawDetail": False,
                            "exposure": 0.4,
                            "hdr": {"mode": "sdr", "exposure_ev": -0.25},
                        },
                    },
                })
                self.assertFalse(sdr_res.is_error, str(sdr_res))
                sdr_snap = sdr_res.structured_content["result"]
                sdr_id = sdr_snap["snapshot_id"]
                self.assertEqual(sdr_snap["name"], "Golden  Hour")
                self.assertEqual(sdr_snap["payload"]["settings"]["processing"]["version"], 4)
                self.assertFalse(sdr_snap["payload"]["settings"]["rawDetail"])
                self.assertNotIn("hdr", sdr_snap["payload"]["settings"])
                self.assertTrue((data_dir / "Edits" / "edits.db").is_file())
                self.assertTrue((data_dir / "Edits" / ".edits.notify").is_file())

                hdr_res = await client.call_tool("create_edit_snapshot", {
                    "photo_key": str(source),
                    "rendition": "hdr",
                    "name": "Golden  Hour",
                    "schema_version": 23,
                    "payload": {
                        "filmID": "builtin:velvia",
                        "masterRecipeID": None,
                        "settings": {
                            "settingsVersion": 2,
                            "processing": {"family": "rawlab", "quality": "standard", "version": 4},
                            "hdr": {"mode": "hdr", "hdr_processing_version": 10, "exposure_ev": 0.8},
                        },
                    },
                })
                self.assertFalse(hdr_res.is_error, str(hdr_res))
                hdr_id = hdr_res.structured_content["result"]["snapshot_id"]
                self.assertNotEqual(hdr_id, sdr_id)

                dup_res = await client.call_tool("create_edit_snapshot", {
                    "photo_key": str(source),
                    "rendition": "sdr",
                    "name": "Golden  Hour",
                    "payload": {"settings": {"settingsVersion": 2, "exposure": 0.1}},
                })
                self.assertTrue(dup_res.is_error)
                self.assertEqual(dup_res.structured_content["error"]["code"], "invalid_argument")

                list_all = await client.call_tool("list_edit_snapshots", {
                    "photo_key": str(source),
                    "rendition": "",
                })
                self.assertFalse(list_all.is_error, str(list_all))
                direct_req = root / "direct_list.json"
                direct_req.write_text(json.dumps({
                    "data_dir": str(data_dir),
                    "photo_key": str(source),
                    "rendition": "",
                }), encoding="utf-8")
                direct_proc = subprocess.run(
                    [CLI, "--snapshots-list", "--request", str(direct_req), "--json"],
                    capture_output=True, encoding="utf-8", check=True, timeout=120,
                )
                self.assertEqual(list_all.structured_content["result"], json.loads(direct_proc.stdout)["result"])

                got = await client.call_tool("get_edit_snapshot", {"snapshot_id": sdr_id})
                self.assertFalse(got.is_error, str(got))
                self.assertTrue(got.structured_content["result"]["found"])
                self.assertEqual(got.structured_content["result"]["snapshot"]["snapshot_id"], sdr_id)

                renamed = await client.call_tool("rename_edit_snapshot", {
                    "snapshot_id": sdr_id,
                    "name": "Silver Hour",
                })
                self.assertFalse(renamed.is_error, str(renamed))
                self.assertEqual(renamed.structured_content["result"]["name"], "Silver Hour")

                deleted = await client.call_tool("delete_edit_snapshot", {"snapshot_id": sdr_id})
                self.assertFalse(deleted.is_error, str(deleted))
                self.assertTrue(deleted.structured_content["result"]["deleted"])

                hdr_after = await client.call_tool("list_edit_snapshots", {
                    "photo_key": str(source),
                    "rendition": "hdr",
                })
                self.assertFalse(hdr_after.is_error, str(hdr_after))
                self.assertEqual([s["snapshot_id"] for s in hdr_after.structured_content["result"]["snapshots"]], [hdr_id])

    @unittest.skipUnless(_IS_DESKTOP_GUI_SYNC, "desktop edit store")
    async def test_snapshots_of_a_photo_with_an_image_mask_stay_listable(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-masks-") as directory:
            root = Path(directory).resolve()
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI, "--read-root", str(root), "--write-root", str(root),
                "--enable-gui-sync", "--data-dir", str(root / "appdata"),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})
            side = 300
            pixels = b"".join(hashlib.sha256(str(i).encode()).digest() for i in range(side * side // 32 + 1))[:side * side]
            data = base64.b64encode(zlib.compress(pixels, 1)).decode("ascii")
            masks = {"layers": [{"id": "subject", "components": [{"id": "person", "kind": "raster", "op": "add", "raster": {
                "width": side, "height": side, "encoding": "zlib-r8", "data": data}}], "adjustments": {"exposure_ev": 0.5}}]}

            async with Client(params) as client:
                async def call(tool, **arguments):
                    reply = await client.call_tool(tool, arguments)
                    self.assertFalse(reply.is_error, str(reply)[:2000])
                    return reply.structured_content["result"]

                await call("sync_photo_edit", photo_path=str(source), adjustments={"local_masks": masks}, auto_snapshot=False)
                # Created and listed by the same path: sync keys photos under /private/var as /var, which list does not.
                for session in range(45):
                    await call("create_edit_snapshot", photo_key=str(source), rendition="sdr", name=f"Session {session}",
                               payload={"settings": {"exposure": session / 100, "localMasks": masks}})
                listing = await call("list_edit_snapshots", photo_key=str(source))
                self.assertEqual(len(listing["snapshots"]), 45)
                self.assertLess(len(json.dumps(listing)), len(data) * 2)

                snapshot = listing["snapshots"][0]
                listed = snapshot["payload"]["settings"]["localMasks"]
                self.assertEqual(listed["layers"][0]["components"][0]["raster"], {"width": side, "height": side, "encoding": "zlib-r8"})
                await call("sync_photo_edit", photo_path=str(source), adjustments={"local_masks": listed}, auto_snapshot=False)
                full = await call("get_edit_snapshot", snapshot_id=snapshot["snapshot_id"])
                self.assertEqual(full["snapshot"]["payload"]["settings"]["localMasks"]["layers"][0]["components"][0]["raster"]["data"], data)

    async def test_v24_tiff_validate_and_export(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-v24-") as directory:
            root = Path(directory).resolve()
            source = root / "sample.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)
            output_tif = root / "export_lzw.tif"
            recipe = root / "recipe_v24.json"
            recipe.write_text(json.dumps({
                "schema_version": 24,
                "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
                "input": {"path": str(source), "type": "raw"},
                "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
                "output": {
                    "path": str(output_tif),
                    "format": "tiff",
                    "tiff_compression": "lzw",
                    "color_space": "srgb",
                    "size": {"mode": "limit_long_edge", "long_edge": 16},
                },
            }), encoding="utf-8")

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})

            async with Client(params) as client:
                caps = await client.call_tool("capabilities", {})
                self.assertFalse(caps.is_error, str(caps))
                self.assertIn(24, caps.structured_content["result"]["recipe_versions"])
                self.assertIn("tiff", caps.structured_content["result"]["output_formats"])

                val = await client.call_tool("validate_recipe", {"recipe_path": str(recipe)})
                self.assertFalse(val.is_error, str(val))
                self.assertEqual(val.structured_content["result"]["schema_version"], 24)
                self.assertEqual(val.structured_content["result"]["output"]["format"], "tiff")

                exp = await client.call_tool("export_photo", {"recipe_path": str(recipe)})
                self.assertFalse(exp.is_error, str(exp))
                self.assertEqual(exp.structured_content["result"]["format"], "tiff")
                self.assertTrue(output_tif.is_file())
                data = output_tif.read_bytes()
                endian = "<" if data[:4] == b"II*\x00" else ">"
                self.assertIn(data[:4], (b"II*\x00", b"MM\x00*"))
                (ifd_off,) = struct.unpack(endian + "I", data[4:8])
                (n_ent,) = struct.unpack(endian + "H", data[ifd_off:ifd_off + 2])
                comp = None
                for i in range(n_ent):
                    off = ifd_off + 2 + i * 12
                    tag, _, _, vraw = struct.unpack(endian + "HHI4s", data[off:off + 12])
                    if tag == 259:
                        comp = struct.unpack(endian + "H", vraw[:2])[0]
                        break
                self.assertEqual(comp, 5, "export_photo LZW TIFF must have TIFFTAG_COMPRESSION=5")

    async def test_v24_wide_gamut_validate_and_export(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-v24-gamut-") as directory:
            root = Path(directory).resolve()
            source = root / "photo.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/linear-uncompressed.dng", source)

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})

            async with Client(params) as client:
                caps = (await client.call_tool("capabilities", {})).structured_content["result"]
                self.assertEqual(caps.get("export_color_spaces"), ["srgb", "display_p3", "adobe_rgb", "prophoto_rgb"])
                self.assertEqual(caps.get("tiff_export", {}).get("color_spaces"), ["srgb", "display_p3", "adobe_rgb", "prophoto_rgb"])

                for cs in ("display_p3", "adobe_rgb", "prophoto_rgb"):
                    for fmt, ext in (("tiff", ".tif"), ("png", ".png"), ("jpeg", ".jpg")):
                        mcp_out = root / f"mcp_{cs}{ext}"
                        cli_out = root / f"cli_{cs}{ext}"
                        recipe = root / f"recipe_{cs}_{fmt}.json"
                        doc = {
                            "schema_version": 24,
                            "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
                            "input": {"path": source.name, "type": "raw"},
                            "edits": {
                                "exposure": {"mode": "scene", "ev": 0.1, "brightness": 1.0},
                                "white_balance": {"mode": "camera"},
                            },
                            "output": {
                                "path": mcp_out.name,
                                "format": fmt,
                                "color_space": cs,
                                **({"tiff_compression": "lzw"} if fmt == "tiff" else {}),
                            },
                        }
                        recipe.write_text(json.dumps(doc), encoding="utf-8")
                        val = await client.call_tool("validate_recipe", {"recipe_path": str(recipe)})
                        self.assertFalse(val.is_error, str(val))
                        exp = await client.call_tool("export_photo", {"recipe_path": str(recipe)})
                        self.assertFalse(exp.is_error, str(exp))

                        doc["output"]["path"] = cli_out.name
                        recipe.write_text(json.dumps(doc), encoding="utf-8")
                        subprocess.run([CLI, "--recipe", str(recipe), "--json"], capture_output=True, check=True, timeout=120)
                        self.assertEqual(mcp_out.read_bytes(), cli_out.read_bytes())

                        if fmt == "png":
                            raw = mcp_out.read_bytes()
                            self.assertIn(b"iCCP", raw)
                            self.assertNotIn(b"sRGB", raw)
                        elif fmt == "tiff":
                            data = mcp_out.read_bytes()
                            endian = "<" if data[:2] == b"II" else ">"
                            (ifd_off,) = struct.unpack(endian + "I", data[4:8])
                            (n_ent,) = struct.unpack(endian + "H", data[ifd_off:ifd_off + 2])
                            tags = {}
                            for i in range(n_ent):
                                off = ifd_off + 2 + i * 12
                                tag, ttype, count, vraw = struct.unpack(endian + "HHI4s", data[off:off + 12])
                                tags[tag] = (ttype, count, vraw)
                            self.assertIn(0x8773, tags, f"TIFF must embed Tag 34675 ICC for {cs}")
                            if 0x8769 in tags:
                                (exif_off,) = struct.unpack(endian + "I", tags[0x8769][2])
                                (en_cnt,) = struct.unpack(endian + "H", data[exif_off:exif_off + 2])
                                exif_cs = None
                                for i in range(en_cnt):
                                    off = exif_off + 2 + i * 12
                                    tag, _, _, vraw = struct.unpack(endian + "HHI4s", data[off:off + 12])
                                    if tag == 0xA001:
                                        exif_cs = struct.unpack(endian + "H", vraw[:2])[0]
                                self.assertEqual(exif_cs, 65535, f"TIFF ExifIFD:ColorSpace must be 65535 for {cs}")

                bad_recipe = root / "bad_dng_p3.json"
                bad_recipe.write_text(json.dumps({
                    "schema_version": 24,
                    "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
                    "input": {"path": source.name, "type": "raw"},
                    "edits": {"exposure": {"mode": "scene", "ev": 0.0, "brightness": 1.0}, "white_balance": {"mode": "camera"}},
                    "output": {"path": "bad.dng", "format": "dng", "color_space": "display_p3"},
                }), encoding="utf-8")
                bad_val = await client.call_tool("validate_recipe", {"recipe_path": str(bad_recipe)})
                self.assertTrue(bad_val.is_error)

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

    async def test_v25_camera_input_profile_tools_and_read_root(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-v25-") as directory, \
             tempfile.TemporaryDirectory(prefix="rawlab-mcp-outside-") as outside_dir:
            root = Path(directory).resolve()
            outside = Path(outside_dir).resolve()
            source = root / "bayer.dng"
            shutil.copyfile(ROOT / "lutools/tests/fixtures/bayer-demosaic.dng", source)

            dcp_bytes = self._build_synthetic_dcp("RawLab synthetic Bayer", "MCP Test Profile")
            dcp_sha = hashlib.sha256(dcp_bytes).hexdigest()
            dcp_inside = root / "profiles" / "camera.dcp"
            dcp_inside.parent.mkdir(parents=True, exist_ok=True)
            dcp_inside.write_bytes(dcp_bytes)

            dcp_outside = outside / "outside.dcp"
            dcp_outside.write_bytes(dcp_bytes)

            params = StdioServerParameters(command=sys.executable, args=[
                "-m", "rawlab_mcp", "--cli", CLI,
                "--read-root", str(root), "--write-root", str(root),
            ], env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")})

            async with Client(params) as client:
                caps = await client.call_tool("capabilities", {})
                self.assertFalse(caps.is_error, str(caps))
                self.assertIn(25, caps.structured_content["result"]["recipe_versions"])
                self.assertEqual(caps.structured_content["result"]["camera_input_profile"]["recipe_min_version"], 25)

                listed = await client.call_tool("list_dng_embedded_profiles", {"dng_path": str(source)})
                self.assertFalse(listed.is_error, str(listed))
                self.assertGreaterEqual(len(listed.structured_content["result"]["profiles"]), 1)

                probed = await client.call_tool("probe_camera_input_profile", {"dcp_path": str(dcp_inside)})
                self.assertFalse(probed.is_error, str(probed))
                self.assertEqual(probed.structured_content["result"]["sha256"], dcp_sha)
                self.assertEqual(probed.structured_content["result"]["profile_name"], "MCP Test Profile")

                probed_match = await client.call_tool("probe_camera_input_profile", {
                    "dcp_path": str(dcp_inside),
                    "raw_path": str(source),
                })
                self.assertFalse(probed_match.is_error, str(probed_match))
                self.assertTrue(probed_match.structured_content["result"]["matches_raw"])

                probed_outside = await client.call_tool("probe_camera_input_profile", {"dcp_path": str(dcp_outside)})
                self.assertTrue(probed_outside.is_error, "probe outside read_roots must fail")

                recipe = root / "recipe_v25.json"
                preview_png = root / "preview_v25.png"
                doc = {
                    "schema_version": 25,
                    "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
                    "input": {"path": source.name, "type": "raw"},
                    "edits": {
                        "exposure": {"mode": "scene", "ev": 0.0},
                        "input_profile": {
                            "source": "dcp_file",
                            "path": "profiles/camera.dcp",
                            "sha256": dcp_sha,
                            "hue_sat_map": True,
                            "look_table": True,
                            "tone_curve": False,
                        },
                    },
                    "output": {"path": "export_v25.png", "format": "png"},
                }
                recipe.write_text(json.dumps(doc), encoding="utf-8")

                val = await client.call_tool("validate_recipe", {"recipe_path": str(recipe)})
                self.assertFalse(val.is_error, str(val))
                self.assertEqual(val.structured_content["result"]["schema_version"], 25)
                self.assertEqual(val.structured_content["result"]["edits"]["input_profile"]["sha256"], dcp_sha)

                ren = await client.call_tool("render_preview", {
                    "recipe_path": str(recipe),
                    "output_path": str(preview_png),
                    "long_edge": 64,
                })
                self.assertFalse(ren.is_error, str(ren))
                self.assertTrue(preview_png.is_file())

                doc_outside = json.loads(json.dumps(doc))
                doc_outside["edits"]["input_profile"]["path"] = str(dcp_outside)
                recipe_outside = root / "recipe_v25_outside.json"
                recipe_outside.write_text(json.dumps(doc_outside), encoding="utf-8")
                val_out = await client.call_tool("validate_recipe", {"recipe_path": str(recipe_outside)})
                self.assertTrue(val_out.is_error, "v25 recipe with input_profile.path outside read_roots must fail")

                doc_overwrite = json.loads(json.dumps(doc))
                doc_overwrite["output"]["path"] = "profiles/camera.dcp"
                recipe_overwrite = root / "recipe_v25_overwrite.json"
                recipe_overwrite.write_text(json.dumps(doc_overwrite), encoding="utf-8")
                exp_ow = await client.call_tool("export_photo", {"recipe_path": str(recipe_overwrite)})
                self.assertTrue(exp_ow.is_error, "export_photo overwriting input_profile.path must fail")
