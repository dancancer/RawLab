import argparse
import copy
import json
import math
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


class AgentPreview(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="rawlab-preview-")
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name)
        self.recipe_dir = self.root / "recipes"
        self.cwd = self.root / "working"
        self.recipe_dir.mkdir()
        self.cwd.mkdir()
        self.recipe = self.recipe_dir / "edit.json"
        self.document = {
            "schema_version": 1,
            "input": {"path": "photo.dng"},
            "edits": {"exposure": {"mode": "scene", "ev": .25, "brightness": .9}},
            "output": {"path": "final.png", "format": "png", "size": {"mode": "native"}},
        }

    def write_recipe(self):
        self.recipe.write_text(json.dumps(self.document), encoding="utf-8")

    def prepare_synthetic(self):
        if FIXTURES is None or not (FIXTURES / "linear-uncompressed.dng").is_file():
            self.skipTest("synthetic RAW fixture not provided")
        source = self.recipe_dir / "photo.dng"
        source.write_bytes((FIXTURES / "linear-uncompressed.dng").read_bytes())
        source.chmod(0o444)
        self.addCleanup(source.chmod, 0o600)
        self.write_recipe()
        return source

    def run_cli(self, *arguments, cwd=None):
        return subprocess.run([str(CLI), *map(str, arguments)], cwd=cwd or self.cwd,
                              capture_output=True, text=True, encoding="utf-8", timeout=120)

    def envelope(self, process, error=None, command="preview", status=None):
        try:
            value = json.loads(process.stdout)
        except json.JSONDecodeError as failure:
            self.fail(f"stdout must be one JSON object: {process.stdout!r}; stderr={process.stderr!r}; {failure}")
        self.assertIsInstance(value, dict)
        self.assertEqual(set(value), {"protocol_version", "command", "ok", "result", "error"})
        self.assertEqual(type(value["protocol_version"]), int)
        self.assertEqual(value["protocol_version"], 1)
        self.assertEqual(type(value["ok"]), bool)
        if command is not None:
            self.assertEqual(value["command"], command)
        if error is None:
            self.assertEqual(process.returncode, 0, process.stderr)
            self.assertTrue(value["ok"])
            self.assertIsNone(value["error"])
            self.assertIsInstance(value["result"], dict)
        else:
            self.assertNotEqual(process.returncode, 0)
            self.assertFalse(value["ok"])
            self.assertIsNone(value["result"])
            self.assertEqual(set(value["error"]), {"code", "message", "status"})
            self.assertEqual(value["error"]["code"], error)
            self.assertIsInstance(value["error"]["message"], str)
            self.assertTrue(value["error"]["message"])
            if status is not None:
                self.assertEqual(type(value["error"]["status"]), int)
                self.assertEqual(value["error"]["status"], status)
        return value

    def png_size(self, path):
        data = path.read_bytes()
        self.assertGreaterEqual(len(data), 33)
        self.assertEqual(data[:8], b"\x89PNG\r\n\x1a\n")
        self.assertEqual(struct.unpack_from(">I", data, 8)[0], 13)
        self.assertEqual(data[12:16], b"IHDR")
        width, height, depth, color, compression, filtering, interlace = struct.unpack_from(">IIBBBBB", data, 16)
        self.assertEqual((depth, color, compression, filtering, interlace), (16, 2, 0, 0, 0))
        return width, height

    def assert_preview(self, process, target, edge):
        result = self.envelope(process)["result"]
        self.assertEqual(set(result), {"output_path", "format", "width", "height", "long_edge", "quality"})
        reported = pathlib.Path(result["output_path"])
        self.assertTrue(reported.is_absolute())
        self.assertEqual(reported.resolve(), target.resolve())
        self.assertEqual(result["format"], "png")
        self.assertEqual(result["quality"], "exact")
        for field in ("width", "height", "long_edge"):
            self.assertEqual(type(result[field]), int)
        self.assertEqual(result["long_edge"], edge)
        size = self.png_size(target)
        self.assertEqual((result["width"], result["height"]), size)
        self.assertLessEqual(max(size), edge)
        return size

    def test_capabilities_advertises_preview(self):
        result = self.envelope(self.run_cli("--capabilities", "--json"), command="capabilities")["result"]
        self.assertIn("preview", result["commands"])

    def test_default_edge_and_png_override_use_cwd(self):
        self.prepare_synthetic()
        self.document["output"]["path"] = "final.jpg"
        self.document["output"]["format"] = "jpeg"
        self.write_recipe()
        original = self.recipe.read_bytes()
        target = self.cwd / "预览-result.jpg"
        process = self.run_cli("--recipe", self.recipe, "--preview", target.name, "--json")
        self.assertEqual(self.assert_preview(process, target, 1280), (24, 32))
        self.assertFalse((self.recipe_dir / target.name).exists())
        self.assertFalse((self.recipe_dir / "final.jpg").exists())
        self.assertEqual(self.recipe.read_bytes(), original)

    def test_flag_order(self):
        self.prepare_synthetic()
        target = self.cwd / "preview.png"
        for arguments in (
            ("--json", "--preview", target, "--long-edge", "16", "--recipe", self.recipe),
            ("--long-edge", "16", "--recipe", self.recipe, "--json", "--preview", target),
            ("--preview", target, "--recipe", self.recipe, "--long-edge", "16", "--json"),
        ):
            with self.subTest(arguments=arguments):
                self.assertEqual(self.assert_preview(self.run_cli(*arguments), target, 16), (12, 16))

    def test_exact_preview_matches_final_and_preserves_original_recipe(self):
        source = self.prepare_synthetic()
        look = self.recipe_dir / "looks" / "swap.cube"
        look.parent.mkdir()
        table = ["#Gamma:sRGB to sRGB", "#Gamut:ITU-R BT.709 to ITU-R BT.709", "LUT_3D_SIZE 2"]
        table.extend(f"{blue} {green} {red}" for blue in range(2) for green in range(2) for red in range(2))
        look.write_text("\n".join(table) + "\n", encoding="utf-8")
        self.document["edits"]["look"] = {"path": "looks/swap.cube", "strength": .5}
        self.write_recipe()
        original_recipe = self.recipe.read_bytes()
        original_source = source.read_bytes()
        preview = self.cwd / "preview.png"
        self.assertEqual(self.assert_preview(self.run_cli("--recipe", self.recipe, "--preview", preview.name,
                         "--long-edge", "16", "--json"), preview, 16), (12, 16))
        matched_document = copy.deepcopy(self.document)
        matched_document["output"] = {
            "path": "matched-final.png", "format": "png",
            "size": {"mode": "limit_long_edge", "long_edge": 16},
        }
        matched_recipe = self.recipe_dir / "matched.json"
        matched_recipe.write_text(json.dumps(matched_document), encoding="utf-8")
        self.envelope(self.run_cli("--recipe", matched_recipe, "--json"), command="export")
        self.assertEqual(preview.read_bytes(), (self.recipe_dir / "matched-final.png").read_bytes())
        self.assertEqual(self.recipe.read_bytes(), original_recipe)
        final = self.envelope(self.run_cli("--recipe", self.recipe, "--json"), command="export")["result"]
        self.assertEqual(final["format"], "png")
        self.assertEqual(self.png_size(self.recipe_dir / "final.png"), (24, 32))
        self.assertEqual(self.recipe.read_bytes(), original_recipe)
        self.assertEqual(source.read_bytes(), original_source)

    def test_uint32_max_edge_never_upscales(self):
        self.prepare_synthetic()
        target = self.cwd / "large-edge.png"
        process = self.run_cli("--recipe", self.recipe, "--preview", target, "--long-edge", "4294967295", "--json")
        self.assertEqual(self.assert_preview(process, target, 4294967295), (24, 32))

    def test_one_pixel_edge(self):
        self.prepare_synthetic()
        target = self.cwd / "one-pixel.png"
        process = self.run_cli("--recipe", self.recipe, "--preview", target, "--long-edge", "1", "--json")
        self.assertEqual(self.assert_preview(process, target, 1), (1, 1))

    def test_preview_without_json(self):
        self.prepare_synthetic()
        target = self.cwd / "human-preview.png"
        process = self.run_cli("--recipe", self.recipe, "--preview", target, "--long-edge", "16")
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertIn("Saved:", process.stdout)
        self.assertEqual(self.png_size(target), (12, 16))

    def test_invalid_edge_values(self):
        self.write_recipe()
        for edge in ("0", "-1", "4294967296", "1.5", "16pixels", "", "NaN"):
            with self.subTest(edge=edge):
                self.envelope(self.run_cli("--recipe", self.recipe, "--preview", "preview.png",
                              "--long-edge", edge, "--json"), "invalid_argument")
        self.assertFalse((self.cwd / "preview.png").exists())

    def test_missing_duplicate_and_unknown_operands(self):
        self.write_recipe()
        base = ("--recipe", self.recipe)
        for arguments in (
            (*base, "--preview", "--json"), (*base, "--preview", "", "--json"),
            (*base, "--preview", "preview.png", "--long-edge", "--json"),
            (*base, "--preview", "preview.png", "--long-edge", "16", "--long-edge", "32", "--json"),
            (*base, "--preview", "preview.png", "--preview", "second.png", "--json"),
            (*base, "--preview", "preview.png", "--unknown", "--json"),
            (*base, "--preview", "preview.png", "--json", "--json"),
            ("--preview", "preview.png", "--json"),
        ):
            with self.subTest(arguments=arguments):
                self.envelope(self.run_cli(*arguments), "invalid_argument")

    def test_conflicting_commands_and_edge_without_preview(self):
        self.write_recipe()
        for arguments in (
            ("--recipe", self.recipe, "--preview", "preview.png", "--print-recipe", "--json"),
            ("--recipe", self.recipe, "--preview", "preview.png", "--info", "missing.dng", "--json"),
            ("--recipe", self.recipe, "--preview", "preview.png", "--capabilities", "--json"),
            ("--recipe", self.recipe, "--long-edge", "16", "--json"),
            ("--info", "missing.dng", "--long-edge", "16", "--json"),
        ):
            with self.subTest(arguments=arguments):
                self.envelope(self.run_cli(*arguments), "invalid_argument", command=None)

    def test_recipe_and_input_errors_preserve_existing_preview(self):
        target = self.cwd / "preview.png"
        target.write_bytes(b"keep existing preview")
        self.envelope(self.run_cli("--recipe", self.recipe, "--preview", target, "--json"), "io_error", status=3)
        self.recipe.write_text("{", encoding="utf-8")
        self.envelope(self.run_cli("--recipe", self.recipe, "--preview", target, "--json"), "invalid_recipe")
        self.write_recipe()
        self.envelope(self.run_cli("--recipe", self.recipe, "--preview", target, "--json"), "io_error", status=3)
        self.assertEqual(target.read_bytes(), b"keep existing preview")

    def test_original_raw_overwrite_is_rejected(self):
        source = self.prepare_synthetic()
        before = source.read_bytes()
        result = self.run_cli("--recipe", self.recipe, "--preview", source, "--json")
        self.envelope(result, "invalid_argument", status=1)
        self.assertEqual(source.read_bytes(), before)
        self.assertFalse((self.recipe_dir / "final.png").exists())

    def test_recipe_overwrite_and_hardlink_are_rejected(self):
        self.prepare_synthetic()
        original = self.recipe.read_bytes()
        hardlink = self.cwd / "recipe-hardlink.png"
        hardlink.hardlink_to(self.recipe)
        for target in (self.recipe, hardlink):
            with self.subTest(target=target):
                self.envelope(self.run_cli("--recipe", self.recipe, "--preview", target, "--json"),
                              "invalid_argument", status=1)
                self.assertEqual(self.recipe.read_bytes(), original)

    def test_recipe_symlink_overwrite_is_rejected(self):
        self.prepare_synthetic()
        original = self.recipe.read_bytes()
        symlink = self.cwd / "recipe-symlink.png"
        try:
            symlink.symlink_to(self.recipe)
        except NotImplementedError as failure:
            self.skipTest(f"symlink unsupported: {failure}")
        except OSError as failure:
            if getattr(failure, "winerror", None) == 1314:
                self.skipTest(f"symlink privilege unavailable: {failure}")
            raise
        self.envelope(self.run_cli("--recipe", self.recipe, "--preview", symlink, "--json"),
                      "invalid_argument", status=1)
        self.assertEqual(self.recipe.read_bytes(), original)

    def test_final_export_cannot_overwrite_recipe(self):
        self.prepare_synthetic()
        self.document["output"]["path"] = "edit.json"
        self.write_recipe()
        original = self.recipe.read_bytes()
        self.envelope(self.run_cli("--recipe", self.recipe, "--json"), "invalid_argument",
                      command="export", status=1)
        self.assertEqual(self.recipe.read_bytes(), original)

    def test_unwritable_preview_destination(self):
        self.prepare_synthetic()
        target = self.cwd / "directory.png"
        target.mkdir()
        self.envelope(self.run_cli("--recipe", self.recipe, "--preview", target, "--json"), "output_io_error", status=6)
        self.assertEqual(list(target.iterdir()), [])

    def test_preview_as_legacy_output_filename(self):
        for option in ("-o", "--output"):
            with self.subTest(option=option):
                result = self.run_cli(self.recipe_dir / "missing.ARW", "--no-lut", option, "--preview")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Processing failed", result.stderr)
                self.assertNotIn('"protocol_version"', result.stdout)

    def test_real_raw_preview(self):
        if RAW is None:
            self.skipTest("real RAW fixture not provided")
        shutil.copyfile(RAW, self.recipe_dir / "photo.dng")
        self.write_recipe()
        target = self.cwd / "real-preview.png"
        result = self.run_cli("--json", "--recipe", self.recipe, "--preview", target, "--long-edge", "64")
        self.assert_preview(result, target, 64)
        self.assertFalse((self.recipe_dir / "final.png").exists())


def write_png(path, width, height, pixel):
    rows = b"".join(
        b"\0" + b"".join(bytes(pixel((x + .5) / width, (y + .5) / height)) for x in range(width))
        for y in range(height)
    )

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def write_dng(path, as_shot, light=(.5, 1.0, .625), width=192, height=128, exposure=None):
    """灰阶画面的合成 RAW：light 是灰在传感器上的真实比例，as_shot 是相机记录的（可以故意记错）。
    exposure 是（感光度，快门秒数，光圈），写进 ExifIFD；不给就当相机没有记录。"""
    def sample(x, y):
        channel = (0, 1, 1, 2)[(y & 1) * 2 + (x & 1)]
        return int(64 + 16000 * light[channel] * 2 ** (-6 + 5.2 * x / width + .3 * math.sin(y / 5)))

    pixels = struct.pack(f"<{width * height}H", *(sample(x, y) for y in range(height) for x in range(width)))
    ratio = lambda values: [part for value in values for part in (round(value * 10000), 10000)]
    matrix = (3.2406, -1.5372, -.4986, -.9689, 1.8758, .0415, .0557, -.2040, 1.0570)
    tags = [
        (254, "I", [0]), (256, "I", [width]), (257, "I", [height]), (258, "H", [16]), (259, "H", [1]), (262, "H", [32803]),
        (271, "s", b"RawLab\0"), (272, "s", b"Auto adjust fixture\0"), (273, "I", None), (274, "H", [1]), (277, "H", [1]),
        (278, "I", [height]), (279, "I", [len(pixels)]), (284, "H", [1]), (33421, "H", [2, 2]), (33422, "B", [0, 1, 1, 2]),
        *([(34665, "I", None)] if exposure else []),
        (50706, "B", [1, 4, 0, 0]), (50707, "B", [1, 3, 0, 0]), (50708, "s", b"RawLab synthetic Bayer\0"), (50714, "I", [64]),
        (50717, "I", [16383]), (50721, "i/", ratio(matrix)), (50728, "I/", ratio(as_shot)), (50778, "H", [21]),
    ]
    kinds = {"B": 1, "s": 2, "H": 3, "I": 4, "I/": 5, "i/": 10}
    extra_at = 8 + 2 + 12 * len(tags) + 4
    entries, extra = b"", b""
    sizes = [len(v) if isinstance(v, bytes) else struct.calcsize(f"<{len(v)}{k[0]}") if v else 4 for _, k, v in tags]
    pixels_at = extra_at + sum(size + (size & 1) for size in sizes if size > 4)
    for (tag, kind, values), size in zip(tags, sizes):
        values = [pixels_at if tag == 273 else pixels_at + len(pixels)] if values is None else values
        data = values if isinstance(values, bytes) else struct.pack(f"<{len(values)}{kind[0]}", *values)
        count = len(values) // (2 if kind.endswith("/") else 1)
        if size > 4:
            value = struct.pack("<I", extra_at + len(extra))
            extra += data + b"\0" * (size & 1)
        else:
            value = data.ljust(4, b"\0")
        entries += struct.pack("<HHI", tag, kinds[kind], count) + value
    exif = b""
    if exposure:
        iso, seconds, aperture = exposure
        values_at = pixels_at + len(pixels) + 2 + 12 * 3 + 4
        exif = struct.pack("<HHHIIHHIIHHIHHI", 3, 33434, 5, 1, values_at, 33437, 5, 1, values_at + 8, 34855, 3, 1, iso, 0, 0)
        exif += struct.pack("<4I", round(seconds * 1000000), 1000000, round(aperture * 100), 100)
    path.write_bytes(b"II*\0" + struct.pack("<IH", 8, len(tags)) + entries + b"\0" * 4 + extra + pixels + exif)


def read_png_mean(path, channel=1):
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
        total += sum(row[channel * depth // 8::step])  # 所选通道的高位字节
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
        self.assertEqual(result["recipe"]["processing"]["version"], 5)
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

    def test_white_balance_correction_moves_grey_towards_neutral(self):
        # 灰阶画面分别带绿、带蓝；偏蓝的两例能发现红蓝写反。RAW 靠记错的拍摄白平衡造出偏色，栅格图直接带色。
        def green(means):
            return means[1] - (means[0] + means[2]) / 2

        def blue(means):
            return means[2] - means[0]

        cases = (("green.dng", (.54, 1.0, .675), "temperature", green), ("green.png", (.95, 1.0, .95), "relative", green),
                 ("blue.dng", (.70, 1.0, .52), "temperature", blue), ("blue.png", (.8, 1.0, 1.12), "relative", blue))
        for name, colour, mode, cast in cases:
            with self.subTest(name=name):
                photo = self.root / name
                if name.endswith(".dng"):
                    write_dng(photo, colour)
                else:
                    write_png(photo, 96, 64, lambda x, y: [int(v * (20 + 190 * x)) for v in colour])
                result = self.result(photo)
                # RAW 起点带编辑器给新照片的轻微彩色降噪，普通图没有。
                self.assertEqual(result["edits"].get("denoise"), self.new_raw_denoise() if name.endswith(".dng") else None)
                balance = result["edits"]["white_balance"]
                self.assertEqual(balance["mode"], mode)
                exposure = {"exposure": {"mode": result["edits"]["exposure"]["mode"]}}

                def measure(edits, title):
                    target = self.render(dict(result["recipe"], edits=edits), title)
                    return cast([read_png_mean(target, channel) for channel in range(3)])

                before, after = measure(exposure, "before"), measure({**exposure, "white_balance": balance}, "after")
                self.assertGreater(before, 1)
                self.assertLess(after, before * .8)
                self.assertGreater(after, -before * .2)

    def test_raw_white_balance_uses_the_scene_light(self):
        # 现场亮度来自拍摄参数。日光下相机记成偏绿的光，画面发洋红；室内的灯比相机记的更绿。
        daylight = (1.194, 1.0, .801)
        off = lambda colour, green: tuple(value if i == 1 else value / green for i, value in enumerate(colour))
        photo = self.root / "daylight.dng"
        write_dng(photo, off(daylight, 1.09), daylight, exposure=(100, 1 / 250, 8))
        day = self.result(photo)
        self.assertGreater(day["metering"]["scene_luminance_log2"], 7)
        self.assertTrue(day["metering"]["scene_luminance_exact"])
        self.assertGreater(day["as_shot_white_balance"]["tint"], 14)
        self.assertEqual(day["edits"]["white_balance"]["mode"], "temperature")
        self.assertLess(day["edits"]["white_balance"]["tint"], 6)
        self.assertIn("magenta_cast", {note["reason_code"] for note in day["notes"]})

        photo = self.root / "lamp.dng"
        write_dng(photo, off(daylight, 1.05), off(daylight, 1.2), exposure=(800, 1 / 60, 2.8))
        lamp = self.result(photo)
        self.assertLess(lamp["metering"]["scene_luminance_log2"], 5)
        self.assertGreater(lamp["edits"]["white_balance"]["tint"], lamp["as_shot_white_balance"]["tint"] + 10)
        self.assertIn("lamp_cast", {note["reason_code"] for note in lamp["notes"]})

    def test_daylight_raw_gets_contrast_in_recipe_units(self):
        photo = self.root / "contrast.dng"
        write_dng(photo, (.5, 1.0, .625), exposure=(100, 1 / 250, 8))
        result = self.result(photo)
        # 配方里 1 表示不变，自动结果只在白天略加。
        self.assertGreater(result["edits"]["tone"]["contrast"], 1)
        self.assertLessEqual(result["edits"]["tone"]["contrast"], 1.25)
        flat = json.loads(json.dumps(result["recipe"]))
        del flat["edits"]["tone"]["contrast"]
        self.assertNotEqual(self.render(result["recipe"], "contrast").read_bytes(), self.render(flat, "flat").read_bytes())

    def test_noisy_raw_gets_colour_denoise_only(self):
        features = json.loads(self.run_cli("--capabilities", "--json").stdout)["result"]["optional_features"]
        start = {"wavelet": {"enabled": True, "luma": 0, "chroma": 10, "coarse": 0}}
        strong = {"chroma_mode": 1, "wavelet": {"enabled": True, "luma": 0, "chroma": 30, "coarse": 50}}
        # 同样是 ISO 1600，提亮多的那张等效感光度过线；夜里不提亮，只看感光度本身。
        cases = (("clean", 1600, 1 / 60, 1.0, False), ("night", 3200, 1 / 60, 1.0, True), ("lifted", 1600, 1 / 8000, .2, True))
        for name, iso, seconds, level, noisy in cases:
            with self.subTest(name=name):
                photo, preview = self.root / f"{name}.dng", self.root / f"{name}.png"
                write_dng(photo, (.5, 1.0, .625), (.5 * level, level, .625 * level), exposure=(iso, seconds, 2.8))
                result = self.result(photo, "--preview", preview)
                noisy = noisy and features["chroma_denoise"]
                self.assertEqual(result["edits"]["denoise"], strong if noisy else start)
                self.assertEqual("high_iso" in {note["reason_code"] for note in result["notes"]}, noisy)
                self.assertEqual(self.render(result["recipe"], f"{name}-again").read_bytes(), preview.read_bytes())

    def test_unknown_scene_luminance_is_null(self):
        self.assertIsNone(self.result(self.dark)["metering"]["scene_luminance_log2"])

    def new_raw_denoise(self):
        # 没有编进小波降噪的程序，新照片起点里也没有这项。
        features = json.loads(self.run_cli("--capabilities", "--json").stdout)["result"]["optional_features"]
        return {"wavelet": {"enabled": True, "luma": 0, "chroma": 10, "coarse": 0}} if features["wavelet_denoise"] else None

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
        black = self.root / "black.png"
        write_png(black, 32, 32, lambda x, y: [0, 0, 0])
        cases = (
            (("--auto-adjust", self.dark, "--scene", "sepia"), "invalid_argument"),
            (("--auto-adjust", self.dark, "--long-edge", "64"), "invalid_argument"),
            (("--auto-adjust", self.dark, "--input", self.dark), "invalid_argument"),
            (("--input", self.dark, "--analyze", "--scene", "night"), "invalid_argument"),
            (("--auto-adjust", self.dark, "--agent-scopes"), "invalid_argument"),
            (("--auto-adjust", self.root / "missing.png"), "io_error"),
            (("--info", self.dark, "--auto-adjust", self.dark), "invalid_argument"),
            (("--capabilities", "--scene", "night"), "invalid_argument"),
            (("--auto-adjust", black), "unsupported"),
        )
        for arguments, code in cases:
            with self.subTest(arguments=arguments):
                process = self.run_cli(*arguments, "--json")
                self.assertNotEqual(process.returncode, 0)
                self.assertEqual(json.loads(process.stdout)["error"]["code"], code)

    def test_auto_adjust_and_analyze_report_specific_errors_without_full_path(self):
        # 1. 全黑图：明确报几乎全黑，不混入“格式不支持”。
        black = self.root / "black_only.png"
        write_png(black, 32, 32, lambda x, y: [0, 0, 0])
        black_err = json.loads(self.run_cli("--auto-adjust", black, "--json").stdout)["error"]
        self.assertEqual(black_err["code"], "unsupported")
        self.assertIn("almost entirely black", black_err["message"])
        self.assertNotIn("format is not supported", black_err["message"].lower())

        # 2. 不支持的栅格图（带透明通道的 RGBA PNG）：报栅格格式不支持，不误报“几乎全黑”。
        rgba = self.root / "alpha_rgba.png"
        def chunk(tag, data):
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
        raw_rgba = b"".join(b"\x00" + bytes([120, 120, 120, 128] * 8) for _ in range(8))
        rgba.write_bytes(
            b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 8, 8, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw_rgba))
            + chunk(b"IEND", b"")
        )
        rgba_err = json.loads(self.run_cli("--auto-adjust", rgba, "--json").stdout)["error"]
        self.assertEqual(rgba_err["code"], "unsupported")
        self.assertIn("Unsupported display image format", rgba_err["message"])
        self.assertNotIn("black", rgba_err["message"].lower())

        # 3. 不支持的 RAW（伪造文件头）：给出 LibRaw 原因、不误报“几乎全黑”、不泄露完整路径。
        fake_raw = self.root / "not_a_raw.dng"
        fake_raw.write_bytes(b"NOT_A_RAW_FILE_PAYLOAD" * 8)
        fake_err = json.loads(self.run_cli("--auto-adjust", fake_raw, "--json").stdout)["error"]
        self.assertEqual(fake_err["code"], "unsupported")
        self.assertIn("LibRaw open failed", fake_err["message"])
        self.assertNotIn("black", fake_err["message"].lower())
        self.assertNotIn(str(self.root), fake_err["message"])

        # 4. 截断的 RAW：--auto-adjust 与 --analyze 均带出底层解码失败原因，不泄露完整路径。
        if FIXTURES is not None and (FIXTURES / "bayer-demosaic.dng").is_file():
            raw_bytes = (FIXTURES / "bayer-demosaic.dng").read_bytes()
            trunc_raw = self.root / "truncated_cli.dng"
            trunc_raw.write_bytes(raw_bytes[: len(raw_bytes) // 2])
            for args in (("--auto-adjust", trunc_raw, "--json"), ("--input", trunc_raw, "--analyze", "--json")):
                with self.subTest(args=args):
                    proc = self.run_cli(*args)
                    self.assertNotEqual(proc.returncode, 0)
                    err = json.loads(proc.stdout)["error"]
                    self.assertIn(err["code"], ("processing_error", "io_error"))
                    self.assertIn("raw_", err["message"])
                    self.assertNotEqual(err["message"].lower(), "processing error")
                    self.assertNotIn(str(self.root), err["message"])

    def test_raw_analysis_without_a_recipe_uses_the_editor_defaults(self):
        if not RAW:
            self.skipTest("RAW fixture is not installed")
        denoise = self.new_raw_denoise()
        recipe = self.root / "default-exposure.json"
        recipe.write_text(json.dumps({
            "schema_version": 29, "processing": {"family": "rawlab", "version": 5, "quality": "standard"},
            "input": {"path": str(RAW), "type": "raw"}, "edits": {
                "exposure": {"mode": "preview_display"}, **({"denoise": denoise} if denoise else {})},
            "output": {"path": "unused.png", "format": "png"}}), encoding="utf-8")
        plain = json.loads(self.run_cli("--input", RAW, "--analyze", "--json").stdout)["result"]
        chosen = json.loads(self.run_cli("--recipe", recipe, "--analyze", "--json").stdout)["result"]
        self.assertEqual(plain["luma_zones"], chosen["luma_zones"])

    def test_raw_starts_from_the_editor_defaults(self):
        if not RAW:
            self.skipTest("RAW fixture is not installed")
        result = self.result(RAW)
        self.assertEqual(result["edits"]["exposure"]["mode"], "preview_display")
        self.assertEqual(result["recipe"]["input"]["type"], "raw")
        self.assertLessEqual(abs(result["edits"]["exposure"].get("ev", 0)), 2)
        self.render(result["recipe"], "raw")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=pathlib.Path, required=True)
    parser.add_argument("--raw", type=str)
    parser.add_argument("--default-raw", type=str)
    parser.add_argument("--fixtures", type=pathlib.Path)
    arguments, remaining = parser.parse_known_args()
    CLI = arguments.cli.resolve()
    if arguments.raw:
        if not pathlib.Path(arguments.raw).is_file():
            print(f"FAIL agent_preview: --raw does not exist: {arguments.raw}", file=sys.stderr)
            sys.exit(1)
        RAW = pathlib.Path(arguments.raw).resolve()
    else:
        env_raw = os.environ.get("RAWLAB_TEST_RAW", "")
        if env_raw and not pathlib.Path(env_raw).is_file():
            print(f"FAIL agent_preview: RAWLAB_TEST_RAW does not exist: {env_raw}", file=sys.stderr)
            sys.exit(1)
        if arguments.default_raw and pathlib.Path(arguments.default_raw).is_file():
            RAW = pathlib.Path(arguments.default_raw).resolve()
        elif env_raw:
            RAW = pathlib.Path(env_raw).resolve()
        else:
            RAW = None
    FIXTURES = arguments.fixtures.resolve() if arguments.fixtures else None
    program = unittest.main(argv=[__file__, *remaining], exit=False)
    if not program.result.wasSuccessful():
        sys.exit(1)
    if RAW is None:
        print("SKIP agent_preview: default RAW sample not present and RAWLAB_TEST_RAW not set")
        sys.exit(77)
