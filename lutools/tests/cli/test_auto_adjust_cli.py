import argparse
import json
import math
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


def write_png(path, width, height, pixel):
    rows = b"".join(
        b"\0" + b"".join(bytes(pixel((x + .5) / width, (y + .5) / height)) for x in range(width))
        for y in range(height)
    )

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def read_png_mean(path):
    data = path.read_bytes()
    position, packed = 8, b""
    while position < len(data):
        size, kind = struct.unpack(">I4s", data[position:position + 8])
        body = data[position + 8:position + 8 + size]
        if kind == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
        elif kind == b"IDAT":
            packed += body
        position += size + 12
    channels = {2: 3, 6: 4}[colour]
    step = channels * depth // 8
    raw, stride, previous, total = zlib.decompress(packed), width * step, bytearray(width * step), 0
    for y in range(height):
        start = y * (stride + 1)
        method, row = raw[start], bytearray(raw[start + 1:start + 1 + stride])
        for i in range(stride):
            left = row[i - step] if i >= step else 0
            up = previous[i]
            corner = previous[i - step] if i >= step else 0
            if method == 1:
                row[i] = (row[i] + left) & 255
            elif method == 2:
                row[i] = (row[i] + up) & 255
            elif method == 3:
                row[i] = (row[i] + (left + up) // 2) & 255
            elif method == 4:
                guess = left + up - corner
                a, b, c = abs(guess - left), abs(guess - up), abs(guess - corner)
                row[i] = (row[i] + (left if a <= b and a <= c else up if b <= c else corner)) & 255
        total += sum(row[depth // 8::step])  # 绿色通道的高位字节
        previous = row
    return total / (width * height)


class AutoAdjust(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="rawlab-auto-")
        self.addCleanup(directory.cleanup)
        self.root = pathlib.Path(directory.name)
        self.dark = self.root / "偏暗 photo.png"
        write_png(self.dark, 96, 64, lambda x, y: [int(12 + 66 * x + 8 * math.sin(30 * y))] * 3)

    def run_cli(self, *arguments, stdin=None):
        return subprocess.run([str(CLI), *map(str, arguments)], input=stdin, capture_output=True,
                              text=True, encoding="utf-8", timeout=120)

    def result(self, *arguments):
        process = self.run_cli("--auto-adjust", *arguments, "--json")
        self.assertEqual(process.returncode, 0, process.stdout + process.stderr)
        document = json.loads(process.stdout)
        self.assertEqual((document["command"], document["ok"]), ("auto_adjust", True))
        return document["result"]

    def render(self, recipe, name):
        recipe = json.loads(json.dumps(recipe))
        recipe["output"] = {"path": str(self.root / "unused.jpg"), "format": "jpeg"}
        path, target = self.root / f"{name}.json", self.root / f"{name}.png"
        path.write_text(json.dumps(recipe), encoding="utf-8")
        process = self.run_cli("--recipe", path, "--preview", target, "--json")
        self.assertEqual(process.returncode, 0, process.stdout + process.stderr)
        return target

    def test_returned_recipe_reproduces_the_preview_and_brightens(self):
        preview = self.root / "预览.png"
        original = self.dark.read_bytes()
        result = self.result(self.dark, "--preview", preview)
        self.assertGreater(result["edits"]["exposure"]["ev"], 0)
        self.assertTrue(result["changed"])
        self.assertEqual(result["preview"]["output_path"], str(preview))
        self.assertEqual(result["recipe"]["edits"], result["edits"])
        self.assertEqual(self.render(result["recipe"], "same").read_bytes(), preview.read_bytes())
        untouched = dict(result["recipe"], edits={"exposure": {"mode": result["edits"]["exposure"]["mode"]}})
        self.assertGreater(read_png_mean(preview), read_png_mean(self.render(untouched, "before")))
        self.assertEqual(self.dark.read_bytes(), original)

    def test_highlight_pull_darkens_bright_areas_in_recipe_units(self):
        bright = self.root / "bright.png"
        write_png(bright, 96, 64, lambda x, y: [249 if y < .4 else int(30 + 120 * x)] * 3)
        result = self.result(bright)
        self.assertGreater(result["edits"]["tone"]["highlights"], 0)
        only = dict(result["recipe"], edits={"exposure": {"mode": "sensor"},
                                             "tone": {"highlights": result["edits"]["tone"]["highlights"]}})
        plain = dict(result["recipe"], edits={"exposure": {"mode": "sensor"}})
        self.assertLess(read_png_mean(self.render(only, "pulled")), read_png_mean(self.render(plain, "plain")))

    def test_repeats_exactly_and_explains_every_item(self):
        first, second = self.result(self.dark), self.result(self.dark)
        for item in (first, second):
            item.pop("elapsed_ms")
        self.assertEqual(first, second)
        fields = {note["field"] for note in first["notes"]}
        self.assertIn("exposure", fields)
        self.assertTrue(set(first["edits"].get("tone", {})) <= fields)
        for note in first["notes"]:
            self.assertTrue(note["reason_code"] and note["reason"])
            self.assertTrue(0 <= note["confidence"] <= 1)

    def test_scene_hint_limits_the_lift(self):
        free, high_key = self.result(self.dark), self.result(self.dark, "--scene", "high_key")
        self.assertEqual(high_key["scene_hint"], "high_key")
        self.assertLess(high_key["edits"]["exposure"].get("ev", 0), free["edits"]["exposure"]["ev"])

    def test_worker_matches_the_one_shot_command(self):
        request = json.dumps({"protocol_version": 1, "args": ["--auto-adjust", str(self.dark), "--json"]}, ensure_ascii=False)
        process = self.run_cli("--worker", stdin=request + "\n")
        self.assertEqual(process.returncode, 0, process.stderr)
        worker = json.loads(process.stdout.splitlines()[0])
        self.assertTrue(worker["ok"], worker)
        self.assertEqual(worker["result"]["edits"], self.result(self.dark)["edits"])

    def test_agent_scopes_are_optional_and_complete(self):
        plain = json.loads(self.run_cli("--input", self.dark, "--analyze", "--json").stdout)["result"]
        self.assertNotIn("agent_scopes", plain)
        process = self.run_cli("--input", self.dark, "--analyze", "--agent-scopes", "--sample", "0.5,0.5,skin", "--json")
        self.assertEqual(process.returncode, 0, process.stdout + process.stderr)
        result = json.loads(process.stdout)["result"]
        scopes = result.pop("agent_scopes")
        self.assertEqual(scopes["skin_anchor"]["source"], "explicit_anchor")
        self.assertEqual(scopes["luma_mean"], result["luma_zones"]["mean_luma_0_1"])
        self.assertEqual(len(scopes["histogram"]), 256)
        # 按亮度系数合成后逐格取整，总数与像素数只差取整误差。
        self.assertAlmostEqual(sum(scopes["histogram"]), 96 * 64, delta=128)

    def test_invalid_requests_fail_cleanly(self):
        cases = (
            (("--auto-adjust", self.dark, "--scene", "sepia"), "invalid_argument"),
            (("--auto-adjust", self.dark, "--long-edge", "64"), "invalid_argument"),
            (("--auto-adjust", self.dark, "--input", self.dark), "invalid_argument"),
            (("--input", self.dark, "--analyze", "--scene", "night"), "invalid_argument"),
            (("--auto-adjust", self.dark, "--agent-scopes"), "invalid_argument"),
            (("--auto-adjust", self.root / "missing.png"), "io_error"),
        )
        for arguments, code in cases:
            with self.subTest(arguments=arguments):
                process = self.run_cli(*arguments, "--json")
                self.assertNotEqual(process.returncode, 0)
                self.assertEqual(json.loads(process.stdout)["error"]["code"], code)

    def test_raw_starts_from_the_editor_defaults(self):
        if not RAW:
            self.skipTest("RAW fixture is not installed")
        result = self.result(RAW)
        self.assertEqual(result["edits"]["exposure"]["mode"], "preview")
        self.assertEqual(result["recipe"]["input"]["type"], "raw")
        self.assertLessEqual(abs(result["edits"]["exposure"].get("ev", 0)), 2)
        self.render(result["recipe"], "raw")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", required=True, type=pathlib.Path)
    parser.add_argument("--default-raw", type=pathlib.Path)
    parser.add_argument("--raw", type=pathlib.Path)
    options, remaining = parser.parse_known_args()
    CLI = options.cli.resolve()
    RAW = next((p for p in (options.raw, options.default_raw) if p and p.is_file()), None)
    unittest.main(argv=[sys.argv[0], *remaining])
