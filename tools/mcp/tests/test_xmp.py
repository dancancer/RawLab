import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

from mcp import Client, StdioServerParameters

import test_adapter


CLI = os.environ.get("RAWLAB_MCP_CLI")
ROOT = Path(__file__).resolve().parents[3]
SERVER_MODULE = "mcp_test_server_runner" if os.name == "nt" else "rawlab_mcp"
TEST_PYTHONPATH = os.pathsep.join((str(test_adapter.SRC), str(Path(__file__).parent)))

_Z85_ALPHABET = (
    "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
    ".-:+=^!/*?`'|()[]{}@%$#"
)


def _encode_adobe_z85(data: bytes) -> str:
    out = []
    i = 0
    while i + 4 <= len(data):
        v = int.from_bytes(data[i:i + 4], "little")
        for _ in range(5):
            out.append(_Z85_ALPHABET[v % 85])
            v //= 85
        i += 4
    rem = len(data) - i
    if rem:
        v = int.from_bytes(data[i:], "little")
        for _ in range(rem + 1):
            out.append(_Z85_ALPHABET[v % 85])
            v //= 85
    return "".join(out)


def _build_enhanced_profile_xmp(name: str = "MCP Enhanced Look") -> str:
    fp = "0123456789ABCDEF0123456789ABCDEF"
    divisions = 4
    nop = [(i * 0xFFFF + (divisions >> 1)) // (divisions - 1) for i in range(divisions)]
    parts = [struct.pack("<IIII", 1, 1, 1, divisions)]
    for i in range(divisions):
        x = i / (divisions - 1)
        tr = max(0, min(65535, round(min(1.0, x + 0.04) * 65535)))
        tg = max(0, min(65535, round(x * 65535)))
        tb = max(0, min(65535, round(max(0.0, x - 0.02) * 65535)))
        parts.append(struct.pack("<HHH", (tr - nop[i]) & 0xFFFF, (tg - nop[i]) & 0xFFFF, (tb - nop[i]) & 0xFFFF))
    parts.append(struct.pack("<IIIddI", 0, 1, 0, 0.0, 2.0, 0))
    raw = b"".join(parts)
    payload = struct.pack("<I", len(raw)) + zlib.compress(raw, level=6)
    z85 = _encode_adobe_z85(payload)
    return (
        '<x:xmpmeta xmlns:x="adobe:ns:meta/">\n'
        ' <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">\n'
        '  <rdf:Description rdf:about="" xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/" crs:PresetType="Look">\n'
        '   <crs:Look>\n'
        f'    <rdf:Description crs:Name="{name}" crs:SupportsAmount="True" crs:Amount="1.0" crs:RGBTable="{fp}" crs:Table_{fp}="{z85}"/>\n'
        '   </crs:Look>\n'
        '  </rdf:Description>\n'
        ' </rdf:RDF>\n'
        '</x:xmpmeta>\n'
    )


def _parametric_xmp(name: str = "MCP Warm Preset") -> str:
    return (
        '<x:xmpmeta xmlns:x="adobe:ns:meta/">\n'
        ' <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">\n'
        '  <rdf:Description rdf:about="" xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"\n'
        f'    crs:PresetType="Normal" crs:ProcessVersion="15.4" crs:Name="{name}"\n'
        '    crs:Exposure2012="+0.5" crs:Highlights2012="-40" crs:Shadows2012="25"\n'
        '    crs:Vibrance="12" crs:UnknownTag="1"/>\n'
        ' </rdf:RDF>\n'
        '</x:xmpmeta>\n'
    )


class XmpToolUnitTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.fixture = test_adapter.AdapterTests()
        self.fixture.setUp()
        self.addCleanup(self.fixture.temporary.cleanup)

    async def test_inspect_xmp_enforces_read_root_and_import_xmp_preset_requires_gui_sync(self):
        f = self.fixture
        outside_xmp = f.root / "outside.xmp"
        outside_xmp.write_text(_parametric_xmp("Outside"), encoding="utf-8")
        escaped_link = f.read_root / "escape.xmp"
        escaped_link.symlink_to(outside_xmp)
        valid_xmp = f.read_root / "valid.xmp"
        valid_xmp.write_text(_parametric_xmp("Inside"), encoding="utf-8")

        params = StdioServerParameters(
            command=sys.executable,
            args=["-m", SERVER_MODULE, "--cli", str(f.cli),
                  "--read-root", str(f.read_root), "--write-root", str(f.write_root)],
            env={**os.environ, "PYTHONPATH": TEST_PYTHONPATH,
                 "RAWLAB_MCP_TEST_CLI_SCRIPT": str(f.cli),
                 "FAKE_ARGV_LOG": str(f.argv_log), "FAKE_RECIPE_LOG": str(f.recipe_log)},
        )
        async with Client(params) as client:
            tools = {t.name for t in (await client.list_tools()).tools}
            self.assertIn("inspect_xmp", tools)
            self.assertNotIn("import_xmp_preset", tools)

            for bad_path in (outside_xmp, escaped_link):
                res = await client.call_tool("inspect_xmp", {"xmp_path": str(bad_path)})
                self.assertTrue(res.is_error, f"Expected read-root rejection for {bad_path}")
                self.assertEqual(res.structured_content["error"]["code"], "invalid_argument")

            denied = await client.call_tool("import_xmp_preset", {"xmp_path": str(valid_xmp)})
            self.assertTrue(denied.is_error)


@unittest.skipUnless(CLI, "Set RAWLAB_MCP_CLI to run real CLI XMP MCP checks")
class XmpRealCliTests(unittest.IsolatedAsyncioTestCase):
    async def test_inspect_xmp_and_import_xmp_preset_end_to_end(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-mcp-xmp-") as directory:
            root = Path(directory).resolve()
            read_dir = root / "read"
            write_dir = root / "write"
            data_dir = root / "appdata"
            read_dir.mkdir()
            write_dir.mkdir()

            param_xmp = read_dir / "warm.xmp"
            param_xmp.write_text(_parametric_xmp("MCP Warm Preset"), encoding="utf-8")
            param_sha = hashlib.sha256(param_xmp.read_bytes()).hexdigest()

            enhanced_xmp = read_dir / "look.xmp"
            enhanced_xmp.write_text(_build_enhanced_profile_xmp("MCP Enhanced Look"), encoding="utf-8")
            enhanced_sha = hashlib.sha256(enhanced_xmp.read_bytes()).hexdigest()

            outside_xmp = root / "outside.xmp"
            outside_xmp.write_text(_parametric_xmp("Outside"), encoding="utf-8")

            intra_symlink_xmp = read_dir / "intra_link.xmp"
            intra_symlink_xmp.symlink_to(param_xmp)

            asshot_xmp = read_dir / "asshot.xmp"
            asshot_xmp.write_text(
                '<x:xmpmeta xmlns:x="adobe:ns:meta/">\n'
                ' <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">\n'
                '  <rdf:Description rdf:about="" xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"\n'
                '    crs:PresetType="Normal" crs:ProcessVersion="15.4" crs:Name="MCP AsShot"\n'
                '    crs:Exposure2012="+0.5" crs:WhiteBalance="As Shot"/>\n'
                ' </rdf:RDF>\n'
                '</x:xmpmeta>\n',
                encoding="utf-8",
            )
            asshot_sha = hashlib.sha256(asshot_xmp.read_bytes()).hexdigest()

            malformed_xmp = read_dir / "malformed.xmp"
            malformed_xmp.write_text("<x:xmpmeta><broken", encoding="utf-8")
            malformed_sha = hashlib.sha256(malformed_xmp.read_bytes()).hexdigest()

            os.chmod(read_dir, 0o555)
            try:
                # Read-only server: inspect_xmp works for parametric & enhanced profiles; import_xmp_preset is gated.
                ro_params = StdioServerParameters(
                    command=sys.executable,
                    args=["-m", "rawlab_mcp", "--cli", CLI,
                          "--read-root", str(read_dir), "--write-root", str(write_dir)],
                    env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")},
                )
                async with Client(ro_params) as client:
                    caps = await client.call_tool("capabilities")
                    self.assertFalse(caps.is_error, str(caps))
                    self.assertIn("import_xmp", caps.structured_content["result"]["commands"])

                    denied = await client.call_tool("import_xmp_preset", {"xmp_path": str(param_xmp)})
                    self.assertTrue(denied.is_error)

                    outside_res = await client.call_tool("inspect_xmp", {"xmp_path": str(outside_xmp)})
                    self.assertTrue(outside_res.is_error)
                    self.assertEqual(outside_res.structured_content["error"]["code"], "invalid_argument")

                    intra_sym_res = await client.call_tool("inspect_xmp", {"xmp_path": str(intra_symlink_xmp)})
                    self.assertTrue(intra_sym_res.is_error, "inspect_xmp must reject symlinks even inside read_roots")

                    ins_param = await client.call_tool("inspect_xmp", {"xmp_path": str(param_xmp)})
                    self.assertFalse(ins_param.is_error, str(ins_param))
                    p_res = ins_param.structured_content["result"]
                    self.assertEqual(p_res["kind"], "parametric_preset")
                    self.assertEqual(p_res["profile_name"], "MCP Warm Preset")
                    self.assertFalse(p_res["sidecar_written"])
                    self.assertAlmostEqual(p_res["preset_payload"]["values"]["light.highlights"], 0.4, places=6)
                    self.assertTrue(any(item["key"] == "crs:UnknownTag" for item in p_res["skipped_items"]))

                    out_cube = write_dir / "converted.cube"
                    ins_enh = await client.call_tool("inspect_xmp", {
                        "xmp_path": str(enhanced_xmp),
                        "output_look_path": str(out_cube),
                    })
                    self.assertFalse(ins_enh.is_error, str(ins_enh))
                    e_res = ins_enh.structured_content["result"]
                    self.assertEqual(e_res["kind"], "enhanced_profile")
                    self.assertTrue(e_res["has_rgb_table"])
                    self.assertEqual(e_res["cube_contract_state"], 8)
                    self.assertTrue(out_cube.is_file())
                    self.assertIn("#RawLabCompatibility:", out_cube.read_text(encoding="utf-8"))

                    # Canonical CLI error envelope propagation through MCP adapter
                    bad_look = await client.call_tool("inspect_xmp", {
                        "xmp_path": str(param_xmp),
                        "output_look_path": str(write_dir / "bad.cube"),
                    })
                    self.assertTrue(bad_look.is_error)
                    self.assertEqual(bad_look.structured_content["error"]["code"], "unsupported")
                    self.assertFalse((write_dir / "bad.cube").exists())

                    bad_xml = await client.call_tool("inspect_xmp", {"xmp_path": str(malformed_xmp)})
                    self.assertTrue(bad_xml.is_error)
                    self.assertEqual(bad_xml.structured_content["error"]["code"], "invalid_argument")
                    self.assertIn("[unterminated_tag]", bad_xml.structured_content["error"]["message"])

                # GUI-sync enabled server: import_xmp_preset persists via gui_sync.save_preset_async
                rw_params = StdioServerParameters(
                    command=sys.executable,
                    args=["-m", "rawlab_mcp", "--cli", CLI,
                          "--read-root", str(read_dir), "--write-root", str(write_dir),
                          "--enable-gui-sync", "--data-dir", str(data_dir)],
                    env={**os.environ, "PYTHONPATH": str(ROOT / "tools/mcp/src")},
                )
                async with Client(rw_params) as client:
                    tools = {t.name for t in (await client.list_tools()).tools}
                    self.assertIn("import_xmp_preset", tools)

                    intra_sym_imp = await client.call_tool("import_xmp_preset", {"xmp_path": str(intra_symlink_xmp)})
                    self.assertTrue(intra_sym_imp.is_error, "import_xmp_preset must reject symlinks even inside read_roots")

                    imported = await client.call_tool("import_xmp_preset", {"xmp_path": str(param_xmp)})
                    self.assertFalse(imported.is_error, str(imported))
                    imp_res = imported.structured_content["result"]
                    self.assertEqual(imp_res["preset"]["action"], "created")
                    self.assertEqual(imp_res["preset"]["name"], "MCP Warm Preset")
                    presets_json = data_dir / "Presets" / "presets.json"
                    self.assertTrue(presets_json.is_file())
                    presets_doc = json.loads(presets_json.read_text(encoding="utf-8"))
                    self.assertEqual(len(presets_doc["presets"]), 1)
                    self.assertAlmostEqual(presets_doc["presets"][0]["payload"]["values"]["light.highlights"], 0.4, places=6)

                    # Duplicate without overwrite fails; overwrite=True updates
                    dup = await client.call_tool("import_xmp_preset", {"xmp_path": str(param_xmp)})
                    self.assertTrue(dup.is_error)
                    self.assertEqual(dup.structured_content["error"]["code"], "invalid_argument")

                    upd = await client.call_tool("import_xmp_preset", {
                        "xmp_path": str(param_xmp),
                        "overwrite": True,
                    })
                    self.assertFalse(upd.is_error, str(upd))
                    self.assertEqual(upd.structured_content["result"]["preset"]["action"], "updated")

                    # Enhanced-profile-only XMP with no parametric sliders cannot be imported as a preset
                    bad_imp = await client.call_tool("import_xmp_preset", {"xmp_path": str(enhanced_xmp)})
                    self.assertTrue(bad_imp.is_error)
                    self.assertEqual(bad_imp.structured_content["error"]["code"], "invalid_argument")

                    # WhiteBalance="As Shot" XMP preset must import cleanly for raster targets (is_raw=False)
                    asshot_imp = await client.call_tool("import_xmp_preset", {
                        "xmp_path": str(asshot_xmp),
                        "is_raw": False,
                    })
                    self.assertFalse(asshot_imp.is_error, f"As Shot preset failed raster import: {asshot_imp}")

                # Zero-sidecar verification in read_dir (chmod 0555)
                self.assertEqual(hashlib.sha256(param_xmp.read_bytes()).hexdigest(), param_sha)
                self.assertEqual(hashlib.sha256(enhanced_xmp.read_bytes()).hexdigest(), enhanced_sha)
                self.assertEqual(hashlib.sha256(asshot_xmp.read_bytes()).hexdigest(), asshot_sha)
                self.assertEqual(hashlib.sha256(malformed_xmp.read_bytes()).hexdigest(), malformed_sha)
                self.assertEqual(sorted(p.name for p in read_dir.iterdir()), ["asshot.xmp", "intra_link.xmp", "look.xmp", "malformed.xmp", "warm.xmp"])
            finally:
                os.chmod(read_dir, 0o755)


if __name__ == "__main__":
    unittest.main()
