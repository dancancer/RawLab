"""Metadata-only RAW info regressions using read-only fixtures and temporary files."""
import argparse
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


FOCUS_POINT_STATUSES = {
    "available", "manual_focus", "no_af_metadata", "unsupported_format",
    "outside_crop", "not_raw", "unavailable",
}
FOCUS_POINT_SOURCES = {
    "none", "sony_focus_location", "sony_flexible_spot", "canon_af_info",
    "nikon_af_info", "fuji_focus_pixel", "olympus_af", "pentax_ricoh_af",
    "panasonic_af", "exif_subject_area",
}
FOCUS_MODE_KINDS = {"unknown", "auto", "manual"}


class RawInfoCLI(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="rawlab-info-")
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name)

    def run_cli(self, *arguments, cwd=None):
        return subprocess.run([str(CLI), *map(str, arguments)], cwd=cwd,
                              capture_output=True, text=True, encoding="utf-8", timeout=60)

    def envelope(self, process, error=None, command="info", status=None):
        try:
            value = json.loads(process.stdout)
        except json.JSONDecodeError as failure:
            self.fail(f"stdout must be one JSON object: {process.stdout!r}; stderr={process.stderr!r}; {failure}")
        self.assertIsInstance(value, dict)
        self.assertEqual(set(value), {"protocol_version", "command", "ok", "result", "error"})
        self.assertEqual(type(value["protocol_version"]), int)
        self.assertEqual(value["protocol_version"], 1)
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
            allowed = {error} if isinstance(error, str) else set(error)
            self.assertIn(value["error"]["code"], allowed)
            self.assertIsInstance(value["error"]["message"], str)
            self.assertTrue(value["error"]["message"])
            if status is not None:
                self.assertEqual(type(value["error"]["status"]), int)
                self.assertEqual(value["error"]["status"], status)
        return value

    def fixture(self, name):
        if FIXTURES is None or not (FIXTURES / name).is_file():
            self.skipTest(f"synthetic fixture {name} not provided")
        return FIXTURES / name

    def assert_focus_point(self, focus_point):
        self.assertIsInstance(focus_point, dict)
        self.assertEqual(set(focus_point), {
            "available", "status", "source", "focus_mode",
            "oriented_source_size", "point", "box",
        })
        self.assertIs(type(focus_point["available"]), bool)
        self.assertIn(focus_point["status"], FOCUS_POINT_STATUSES)
        self.assertIn(focus_point["source"], FOCUS_POINT_SOURCES)
        self.assertIn(focus_point["focus_mode"], FOCUS_MODE_KINDS)
        oriented = focus_point["oriented_source_size"]
        if oriented is not None:
            self.assertEqual(set(oriented), {"width", "height"})
            self.assertIs(type(oriented["width"]), int)
            self.assertIs(type(oriented["height"]), int)
            self.assertGreater(oriented["width"], 0)
            self.assertGreater(oriented["height"], 0)
        if focus_point["available"]:
            self.assertEqual(focus_point["status"], "available")
            self.assertNotEqual(focus_point["source"], "none")
            point = focus_point["point"]
            self.assertIsInstance(point, dict)
            self.assertEqual(set(point), {"x", "y"})
            for coord in (point["x"], point["y"]):
                self.assertIn(type(coord), (int, float))
                self.assertTrue(math.isfinite(coord))
                self.assertGreaterEqual(coord, 0.0)
                self.assertLessEqual(coord, 1.0)
            box = focus_point["box"]
            if box is not None:
                self.assertEqual(set(box), {"width", "height"})
                for dim in (box["width"], box["height"]):
                    self.assertIn(type(dim), (int, float))
                    self.assertTrue(math.isfinite(dim))
                    self.assertGreater(dim, 0.0)
        else:
            self.assertNotEqual(focus_point["status"], "available")
            self.assertEqual(focus_point["source"], "none")
            self.assertIsNone(focus_point["point"])
            self.assertIsNone(focus_point["box"])

    def assert_metadata(self, result, path):
        self.assertEqual(set(result), {
            "input_path", "camera", "lens", "identified_size", "rendered_size",
            "capture", "as_shot_white_balance", "focus_point",
        })
        self.assert_focus_point(result["focus_point"])
        reported_path = pathlib.Path(result["input_path"])
        self.assertTrue(reported_path.is_absolute())
        self.assertEqual(reported_path.resolve(), path.resolve())
        self.assertEqual(set(result["camera"]), {"make", "model"})
        self.assertEqual(set(result["lens"]), {"model", "focal_length_mm"})
        for text in (result["camera"]["make"], result["camera"]["model"], result["lens"]["model"]):
            if text is not None:
                self.assertIsInstance(text, str)
                self.assertTrue(text)
        self.assertEqual(set(result["identified_size"]), {"width", "height", "orientation"})
        for dimension in ("width", "height"):
            self.assertEqual(type(result["identified_size"][dimension]), int)
            self.assertGreater(result["identified_size"][dimension], 0)
        orientation = result["identified_size"]["orientation"]
        if orientation is not None:
            self.assertEqual(type(orientation), int)
            self.assertIn(orientation, range(8))
        self.assertIsNone(result["rendered_size"])
        self.assertEqual(result["as_shot_white_balance"], {"temperature_kelvin": None, "tint": None})
        self.assertEqual(set(result["capture"]), {
            "iso", "aperture", "shutter_seconds", "exposure_bias_ev", "baseline_exposure_ev",
        })
        self.assertIsNone(result["capture"]["exposure_bias_ev"])
        for number in (result["lens"]["focal_length_mm"], result["capture"]["iso"],
                       result["capture"]["aperture"], result["capture"]["shutter_seconds"]):
            if number is not None:
                self.assertIn(type(number), (int, float))
                self.assertTrue(math.isfinite(number))
                self.assertGreater(number, 0)
        baseline = result["capture"]["baseline_exposure_ev"]
        if baseline is not None:
            self.assertIn(type(baseline), (int, float))
            self.assertTrue(math.isfinite(baseline))

    def test_capabilities_advertises_info(self):
        result = self.envelope(self.run_cli("--capabilities", "--json"), command="capabilities")["result"]
        self.assertIn("info", result["commands"])

    def test_missing_file_has_io_status(self):
        missing = self.root / "missing.DNG"
        for arguments in (("--info", missing, "--json"), ("--json", "--info", missing), ("--info", missing)):
            with self.subTest(arguments=arguments):
                self.envelope(self.run_cli(*arguments), "io_error", status=3)

    def test_random_invalid_input_has_structured_error(self):
        invalid = self.root / "invalid.DNG"
        invalid.write_bytes(b"This is not a RAW image.\n" * 4096)
        self.envelope(self.run_cli("--info", invalid, "--json"), {"unsupported", "processing_error"})

    def test_missing_duplicate_and_unknown_arguments(self):
        missing = self.root / "missing.DNG"
        for arguments in (
            ("--info",), ("--info", "--json"), ("--json", "--info"),
            ("--info", "", "--json"),
            ("--info", missing, "--info", missing, "--json"),
            ("--info", missing, "--json", "--json"),
            ("--info", missing, "--unknown", "--json"),
            ("--info", missing, "unexpected.DNG", "--json"),
        ):
            with self.subTest(arguments=arguments):
                self.envelope(self.run_cli(*arguments), "invalid_argument")

    def test_conflicting_commands(self):
        missing = self.root / "missing.DNG"
        for arguments in (
            ("--info", missing, "--recipe", "missing.json", "--json"),
            ("--recipe", "missing.json", "--info", missing, "--json"),
            ("--info", missing, "--print-recipe", "--json"),
            ("--capabilities", "--info", missing, "--json"),
        ):
            with self.subTest(arguments=arguments):
                self.envelope(self.run_cli(*arguments), "invalid_argument", command=None)

    def test_info_option_as_legacy_output_operand(self):
        for option in ("-o", "--output"):
            with self.subTest(option=option):
                process = self.run_cli(self.root / "missing.ARW", "--no-lut", option, "--info", cwd=self.root)
                self.assertNotEqual(process.returncode, 0)
                self.assertIn("Processing failed", process.stderr)
                self.assertNotIn('"protocol_version"', process.stdout)

    def test_synthetic_rotated_uncompressed_and_jxl_sizes(self):
        for name in ("linear-uncompressed.dng", "linear-jxl.dng"):
            path = self.fixture(name)
            with self.subTest(name=name):
                result = self.envelope(self.run_cli("--info", path, "--json"))["result"]
                self.assert_metadata(result, path)
                # Fixture storage is 32x24 with orientation 6; rendered 24x32 is not predicted.
                self.assertEqual(result["identified_size"], {"width": 32, "height": 24, "orientation": 6})
                self.assertEqual(result["camera"]["make"], "RawLab")
                self.assertIsNone(result["capture"]["baseline_exposure_ev"])

    def test_required_unsupported_opcode_does_not_require_unpack(self):
        path = self.fixture("linear-jxl-required-unknown.dng")
        result = self.envelope(self.run_cli("--json", "--info", path))["result"]
        self.assert_metadata(result, path)
        self.assertEqual(result["identified_size"], {"width": 32, "height": 24, "orientation": 6})

    def test_synthetic_lens_metadata(self):
        path = self.fixture("linear-lens.dng")
        result = self.envelope(self.run_cli("--info", path))["result"]
        self.assert_metadata(result, path)
        self.assertEqual(result["camera"], {"make": "RawLab", "model": "Test Camera"})
        self.assertEqual(result["lens"]["model"], "Test 24mm f/2.8")
        self.assertEqual(result["lens"]["focal_length_mm"], 24)
        self.assertAlmostEqual(result["capture"]["aperture"], 2.8, places=5)
        self.assertIsNone(result["capture"]["iso"])
        self.assertIsNone(result["capture"]["shutter_seconds"])

    def test_explicit_zero_baseline_is_not_missing(self):
        # Append a replacement IFD plus a BaselineExposure SRATIONAL 0/1 to a
        # temporary synthetic copy; existing offsets and source pixels stay intact.
        original = self.fixture("linear-uncompressed.dng").read_bytes()
        self.assertEqual(original[:4], b"II\x2a\0")
        offset = struct.unpack_from("<I", original, 4)[0]
        count = struct.unpack_from("<H", original, offset)[0]
        entries = [original[offset + 2 + index * 12:offset + 14 + index * 12] for index in range(count)]
        self.assertNotIn(50730, [struct.unpack_from("<H", entry)[0] for entry in entries])
        entries.append(struct.pack("<HHII", 50730, 10, 1, len(original)))
        entries.sort(key=lambda entry: struct.unpack_from("<H", entry)[0])
        payload = bytearray(original + struct.pack("<ii", 0, 1))
        struct.pack_into("<I", payload, 4, len(payload))
        payload.extend(struct.pack("<H", len(entries)) + b"".join(entries) + b"\0" * 4)
        path = self.root / "zero-baseline.dng"
        path.write_bytes(payload)
        result = self.envelope(self.run_cli("--info", path, "--json"))["result"]
        self.assert_metadata(result, path)
        self.assertEqual(result["capture"]["baseline_exposure_ev"], 0)

    def test_real_raw_metadata_and_flag_order(self):
        if not RAW_SAMPLES:
            self.skipTest("real RAW fixture not provided")
        for raw_path in RAW_SAMPLES:
            baseline = None
            for arguments in (("--info", raw_path, "--json"), ("--json", "--info", raw_path), ("--info", raw_path)):
                with self.subTest(raw=raw_path.name, arguments=arguments):
                    result = self.envelope(self.run_cli(*arguments))["result"]
                    self.assert_metadata(result, raw_path)
                    self.assertTrue(result["camera"]["make"])
                    self.assertTrue(result["camera"]["model"])
                    if baseline is None:
                        baseline = result
                    self.assertEqual(result, baseline)
            if raw_path.name == "DJI_20250602164503_0444_D.DNG":
                self.assertIsNotNone(baseline["capture"]["baseline_exposure_ev"], "known DJI BaselineExposure tag must be reported")
                self.assertAlmostEqual(baseline["capture"]["baseline_exposure_ev"], .35, places=5)
                print(
                    f"Verified DJI BaselineExposure: {raw_path.name} baseline_exposure_ev={baseline['capture']['baseline_exposure_ev']}",
                    flush=True,
                )

    def test_relative_unicode_input_path(self):
        source = self.fixture("linear-uncompressed.dng")
        path = self.root / "样片 🌅.dng"
        shutil.copyfile(source, path)
        result = self.envelope(self.run_cli("--info", path.name, "--json", cwd=self.root))["result"]
        self.assert_metadata(result, path)
        self.assertIn(path.name, result["input_path"])

    def test_raster_png_and_tiff_emit_not_raw_focus_point(self):
        if sys.platform not in ("darwin", "win32"):
            self.skipTest("raster --info requires Mac or Windows display image loader")

        def write_png(path, width, height):
            def chunk(kind, data):
                return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)
            raw_rows = b"".join(b"\x00" + b"\x80\x80\x80" * width for _ in range(height))
            path.write_bytes(
                b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw_rows))
                + chunk(b"IEND", b"")
            )

        def write_tiff(path, width, height):
            pixels = b"\x80\x80\x80" * (width * height)
            payload = bytearray(b"II\x2a\x00\x00\x00\x00\x00")
            px_off = len(payload)
            payload.extend(pixels)
            bps_off = len(payload)
            payload.extend(struct.pack("<3H", 8, 8, 8))
            ifd_off = len(payload)
            entries = [
                (256, 4, 1, width), (257, 4, 1, height), (258, 3, 3, bps_off),
                (259, 3, 1, 1), (262, 3, 1, 2), (273, 4, 1, px_off),
                (277, 3, 1, 3), (278, 4, 1, height), (279, 4, 1, len(pixels)),
                (284, 3, 1, 1),
            ]
            struct.pack_into("<I", payload, 4, ifd_off)
            payload.extend(struct.pack("<H", len(entries)))
            for tag, kind, count, val in entries:
                payload.extend(struct.pack("<HHII", tag, kind, count, val))
            payload.extend(b"\x00" * 4)
            path.write_bytes(payload)

        png_path = self.root / "sample.png"
        tiff_path = self.root / "sample.tif"
        write_png(png_path, 8, 6)
        write_tiff(tiff_path, 8, 6)
        for path in (png_path, tiff_path):
            with self.subTest(path=path.name):
                result = self.envelope(self.run_cli("--info", path, "--json"))["result"]
                self.assertEqual(result["input_type"], "raster")
                fp = result["focus_point"]
                self.assert_focus_point(fp)
                self.assertFalse(fp["available"])
                self.assertEqual(fp["status"], "not_raw")
                self.assertEqual(fp["source"], "none")
                self.assertEqual(fp["focus_mode"], "unknown")
                self.assertEqual(fp["oriented_source_size"], {"width": 8, "height": 6})
                self.assertIsNone(fp["point"])
                self.assertIsNone(fp["box"])

    def test_dng_with_exif_subject_area_focus_point(self):
        original = self.fixture("linear-uncompressed.dng").read_bytes()
        offset = struct.unpack_from("<I", original, 4)[0]
        count = struct.unpack_from("<H", original, offset)[0]
        entries = [original[offset + 2 + index * 12:offset + 14 + index * 12] for index in range(count)]
        payload = bytearray(original)
        subj_off = len(payload)
        payload.extend(struct.pack("<4H", 16, 12, 8, 6))
        exif_ifd_off = len(payload)
        payload.extend(struct.pack("<H", 1))
        payload.extend(struct.pack("<HHII", 0x9214, 3, 4, subj_off))
        payload.extend(b"\x00" * 4)
        entries.append(struct.pack("<HHII", 0x8769, 4, 1, exif_ifd_off))
        entries.sort(key=lambda entry: struct.unpack_from("<H", entry)[0])
        new_ifd0_off = len(payload)
        struct.pack_into("<I", payload, 4, new_ifd0_off)
        payload.extend(struct.pack("<H", len(entries)) + b"".join(entries) + b"\x00" * 4)
        path = self.root / "subject-area.dng"
        path.write_bytes(payload)
        result = self.envelope(self.run_cli("--info", path, "--json"))["result"]
        self.assert_metadata(result, path)
        fp = result["focus_point"]
        self.assertTrue(fp["available"])
        self.assertEqual(fp["status"], "available")
        self.assertEqual(fp["source"], "exif_subject_area")
        self.assertEqual(fp["oriented_source_size"], {"width": 24, "height": 32})
        # Storage is 32x24 with orientation 6 (flip=6: sv=1-v, swap(su,sv))
        self.assertAlmostEqual(fp["point"]["x"], 1.0 - 12.5 / 24.0, places=6)
        self.assertAlmostEqual(fp["point"]["y"], 16.5 / 32.0, places=6)
        self.assertAlmostEqual(fp["box"]["width"], 6.0 / 24.0, places=6)
        self.assertAlmostEqual(fp["box"]["height"], 8.0 / 32.0, places=6)

    def test_deflate_bayer_dng_info_and_focus_point(self):
        # Deflate-compressed (Compression=8) 16-bit Bayer DNG requires Adobe DNG SDK to unpack;
        # CLI --info and focus-point inspection must succeed through the unified RAW open path.
        w, h = 64, 48
        raw = b"".join(struct.pack("<H", 1024 + ((x * 7 + y * 11) % 2048)) for y in range(h) for x in range(w))
        payload = zlib.compress(raw)

        def u16(*vals):
            return b"".join(struct.pack("<H", v) for v in vals)

        def u32(*vals):
            return b"".join(struct.pack("<I", v) for v in vals)

        def rat(pairs, signed=False):
            fmt = "<ii" if signed else "<II"
            return b"".join(struct.pack(fmt, a, b) for a, b in pairs)

        exif_entries = sorted([
            (0x829A, 5, 1, rat([(1, 200)])),
            (0x829D, 5, 1, rat([(28, 10)])),
            (0x8827, 3, 1, u16(400)),
            (0x920A, 5, 1, rat([(35, 1)])),
            (0x9214, 3, 4, u16(32, 24, 8, 6)),
            (0xA434, 2, 18, b"RawLab 35mm f/2.8\x00"),
        ], key=lambda item: item[0])

        ifd0_entries = sorted([
            (254, 4, 1, u32(0)), (256, 4, 1, u32(w)), (257, 4, 1, u32(h)),
            (258, 3, 1, u16(16)), (259, 3, 1, u16(8)), (262, 3, 1, u16(32803)),
            (271, 2, 7, b"RawLab\x00"), (272, 2, 13, b"DeflateBayer\x00"),
            (273, 4, 1, u32(0)), (274, 3, 1, u16(1)), (277, 3, 1, u16(1)),
            (278, 4, 1, u32(h)), (279, 4, 1, u32(len(payload))), (284, 3, 1, u16(1)),
            (33421, 3, 2, u16(2, 2)), (33422, 1, 4, bytes([0, 1, 1, 2])),
            (0x8769, 4, 1, u32(0)),
            (50706, 1, 4, bytes([1, 4, 0, 0])), (50707, 1, 4, bytes([1, 4, 0, 0])),
            (50708, 2, 20, b"RawLab DeflateBayer\x00"),
            (50714, 5, 1, rat([(512, 1)])), (50717, 4, 1, u32(16383)),
            (50721, 10, 9, rat([(10000, 10000), (0, 10000), (0, 10000),
                                (0, 10000), (10000, 10000), (0, 10000),
                                (0, 10000), (0, 10000), (10000, 10000)], signed=True)),
            (50728, 5, 3, rat([(950, 1000), (1000, 1000), (1089, 1000)])),
            (50730, 10, 1, rat([(1, 4)], signed=True)),
            (50778, 3, 1, u16(21)), (50829, 4, 4, u32(0, 0, h, w)),
        ], key=lambda item: item[0])

        def measure(entries):
            return 2 + len(entries) * 12 + 4 + sum((len(b) + 1) & ~1 for _, _, _, b in entries if len(b) > 4)

        exif_off = (8 + measure(ifd0_entries) + 3) & ~3
        raw_off = (exif_off + measure(exif_entries) + 3) & ~3
        ifd0_entries = [
            (t, ty, c, u32(raw_off) if t == 273 else (u32(exif_off) if t == 0x8769 else b))
            for t, ty, c, b in ifd0_entries
        ]
        buf = bytearray(raw_off + len(payload))
        buf[0:8] = b"II\x2a\x00" + struct.pack("<I", 8)

        def serialize(entries, base):
            struct.pack_into("<H", buf, base, len(entries))
            eo = base + 2
            do = eo + len(entries) * 12 + 4
            for t, ty, c, b in entries:
                struct.pack_into("<HHI", buf, eo, t, ty, c)
                if len(b) <= 4:
                    buf[eo + 8:eo + 8 + len(b)] = b
                else:
                    struct.pack_into("<I", buf, eo + 8, do)
                    buf[do:do + len(b)] = b
                    do += (len(b) + 1) & ~1
                eo += 12

        serialize(ifd0_entries, 8)
        serialize(exif_entries, exif_off)
        buf[raw_off:] = payload
        path = self.root / "deflate-bayer.dng"
        path.write_bytes(buf)

        result = self.envelope(self.run_cli("--info", path, "--json"))["result"]
        self.assert_metadata(result, path)
        self.assertEqual(result["camera"], {"make": "RawLab", "model": "DeflateBayer"})
        self.assertEqual(result["lens"]["model"], "RawLab 35mm f/2.8")
        self.assertAlmostEqual(result["lens"]["focal_length_mm"], 35.0, places=5)
        self.assertEqual(result["identified_size"], {"width": w, "height": h, "orientation": 0})
        self.assertAlmostEqual(result["capture"]["baseline_exposure_ev"], 0.25, places=5)
        fp = result["focus_point"]
        self.assertTrue(fp["available"])
        self.assertEqual(fp["source"], "exif_subject_area")
        self.assertEqual(fp["oriented_source_size"], {"width": w, "height": h})


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=pathlib.Path, required=True)
    parser.add_argument("--raw", type=str)
    parser.add_argument("--default-raw", type=str)
    parser.add_argument("--fixtures", type=pathlib.Path)
    arguments, remaining = parser.parse_known_args()
    CLI = arguments.cli.resolve()
    RAW_SAMPLES = []
    if arguments.raw:
        explicit_raw = pathlib.Path(arguments.raw)
        if not explicit_raw.is_file():
            print(f"FAIL raw_info_cli: --raw does not exist: {arguments.raw}", file=sys.stderr)
            sys.exit(1)
        RAW_SAMPLES.append(explicit_raw.resolve())
        if arguments.default_raw:
            default_raw = pathlib.Path(arguments.default_raw)
            if default_raw.is_file() and default_raw.resolve() not in RAW_SAMPLES:
                RAW_SAMPLES.append(default_raw.resolve())
    else:
        env_raw = os.environ.get("RAWLAB_TEST_RAW", "")
        if env_raw and not pathlib.Path(env_raw).is_file():
            print(f"FAIL raw_info_cli: RAWLAB_TEST_RAW does not exist: {env_raw}", file=sys.stderr)
            sys.exit(1)
        if arguments.default_raw and pathlib.Path(arguments.default_raw).is_file():
            RAW_SAMPLES.append(pathlib.Path(arguments.default_raw).resolve())
        if env_raw:
            env_path = pathlib.Path(env_raw).resolve()
            if env_path not in RAW_SAMPLES:
                RAW_SAMPLES.append(env_path)
    FIXTURES = arguments.fixtures.resolve() if arguments.fixtures else None
    program = unittest.main(argv=[__file__, *remaining], exit=False)
    if not program.result.wasSuccessful():
        sys.exit(1)
    if not RAW_SAMPLES:
        print("SKIP raw_info_cli: default RAW sample not present and RAWLAB_TEST_RAW not set")
        sys.exit(77)
