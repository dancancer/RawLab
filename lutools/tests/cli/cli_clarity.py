import argparse
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


def _write_png(path: pathlib.Path, width: int = 12, height: int = 8) -> None:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return (
            struct.pack(">I", len(data))
            + kind
            + data
            + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
        )

    rows = []
    for y in range(height):
        row = bytearray([0])
        for x in range(width):
            r = int(round(32 + (190 * x) / max(1, width - 1)))
            g = int(round(40 + (170 * (x + y)) / max(1, width + height - 2)))
            b = int(round(48 + (160 * y) / max(1, height - 1)))
            row.extend((r, g, b, 255))
        rows.append(bytes(row))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(b"".join(rows)))
        + chunk(b"IEND", b"")
    )


def _write_corrupt_dng(path: pathlib.Path) -> None:
    # 含 DNGVersion (50706) 标签但无有效图像数据的损坏 DNG，用于验证不误判为普通 TIFF。
    header = b"II" + struct.pack("<HI", 42, 8)
    entry_count = struct.pack("<H", 3)
    e_width = struct.pack("<HHII", 256, 4, 1, 16)
    e_height = struct.pack("<HHII", 257, 4, 1, 16)
    e_dng = struct.pack("<HHI4B", 50706, 1, 4, 1, 4, 0, 0)
    next_ifd = struct.pack("<I", 0)
    path.write_bytes(header + entry_count + e_width + e_height + e_dng + next_ifd + b"\x00" * 32)


def _write_heic_fixture(src_png: pathlib.Path, path: pathlib.Path) -> None:
    # macOS 优先用系统 sips 生成真实 HEIC；其他平台退回最小 ISOBMFF ftyp/heic 头。
    if sys.platform == "darwin" and shutil.which("sips"):
        res = subprocess.run(
            ["sips", "-s", "format", "heic", str(src_png), "--out", str(path)],
            capture_output=True,
            text=True,
            timeout=30,
        )
        if res.returncode == 0 and path.is_file() and path.stat().st_size > 16:
            return
    payload = b"ftypheic\x00\x00\x00\x00mif1heic"
    path.write_bytes(struct.pack(">I", len(payload) + 4) + payload)


class CliClarityTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory(prefix="rawlab-cli-clarity-")
        self.addCleanup(self.directory.cleanup)
        self.root = pathlib.Path(self.directory.name)

    def run_cli(self, *arguments, cwd=None) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(CLI), *map(str, arguments)],
            cwd=cwd,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=120,
        )

    def _expected_version_line(self) -> tuple[str, int, str]:
        data = json.loads((REPO_ROOT / "Shared/version.json").read_text(encoding="utf-8"))
        version = data["version"]
        build = data["build"]
        return version, build, f"RawLab {version} (build {build})"

    def test_version_and_help_show_rawlab_version(self) -> None:
        _, _, expected_line = self._expected_version_line()
        for flag in ("--version", "-v"):
            with self.subTest(flag=flag):
                res = self.run_cli(flag)
                self.assertEqual(res.returncode, 0, res.stderr)
                lines = res.stdout.splitlines()
                self.assertGreaterEqual(len(lines), 2, res.stdout)
                self.assertEqual(lines[0], expected_line)
                self.assertIn("Copyright", lines[1])
                self.assertNotIn("Sony to Fuji LUT Tool", res.stdout)
                self.assertNotIn("v1.0.0", res.stdout)

        for flag in ("--help", "-h"):
            with self.subTest(flag=flag):
                res = self.run_cli(flag)
                lines = res.stdout.splitlines()
                self.assertGreaterEqual(len(lines), 1, res.stdout)
                self.assertEqual(lines[0], expected_line)
                self.assertNotIn("Sony to Fuji LUT Tool", res.stdout)

    def test_version_generator_syncs_cli_header_and_supports_calver(self) -> None:
        generator = REPO_ROOT / "scripts/version/generate.py"
        files = (
            "Shared/version.json",
            "RawLab/RawLab/Resources/Info.plist",
            "RawLabMac/Info.plist",
            "RawLabAndroid/app/build.gradle.kts",
            "RawLabWindows/RawLabWindows.csproj",
            "lutools/src/cli/version.generated.h",
        )
        with tempfile.TemporaryDirectory(prefix="rawlab-cli-ver-gen-") as tmp:
            root = pathlib.Path(tmp)
            for rel in files:
                dst = root / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(REPO_ROOT / rel, dst)

            ok = subprocess.run(
                [sys.executable, str(generator), "--check", "--root", str(root)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)

            cli_header = root / "lutools/src/cli/version.generated.h"
            cli_header.write_text(cli_header.read_text(encoding="utf-8") + "// drift\n", encoding="utf-8")
            drifted = subprocess.run(
                [sys.executable, str(generator), "--check", "--root", str(root)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(drifted.returncode, 0)
            self.assertIn("lutools/src/cli/version.generated.h", drifted.stderr)

            (root / "Shared/version.json").write_text(
                json.dumps({"version": "2027.115.1030", "build": 4567}, indent=2) + "\n",
                encoding="utf-8",
            )
            synced = subprocess.run(
                [sys.executable, str(generator), "--root", str(root)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(synced.returncode, 0, synced.stdout + synced.stderr)
            checked = subprocess.run(
                [sys.executable, str(generator), "--check", "--root", str(root)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(checked.returncode, 0, checked.stdout + checked.stderr)
            header_text = cli_header.read_text(encoding="utf-8")
            self.assertIn('RawLab 2027.115.1030 (build 4567)', header_text)

    def _export_raster_fixture(self, src_png: pathlib.Path, out_path: pathlib.Path, fmt: str) -> None:
        recipe_path = self.root / f"make_{fmt}.json"
        doc = {
            "schema_version": 24,
            "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
            "input": {"path": str(src_png), "type": "raster"},
            "edits": {},
            "output": {"path": str(out_path), "format": fmt},
        }
        recipe_path.write_text(json.dumps(doc), encoding="utf-8")
        res = self.run_cli("--recipe", recipe_path)
        self.assertEqual(res.returncode, 0, f"failed to generate {fmt} fixture: {res.stderr}")
        self.assertTrue(out_path.is_file())

    def test_direct_mode_guides_raster_photos_by_content_not_extension(self) -> None:
        png_path = self.root / "sample.png"
        _write_png(png_path)
        jpg_path = self.root / "sample.jpg"
        tif_path = self.root / "sample.tif"
        heic_path = self.root / "sample.heic"
        self._export_raster_fixture(png_path, jpg_path, "jpeg")
        self._export_raster_fixture(png_path, tif_path, "tiff")
        _write_heic_fixture(png_path, heic_path)

        # JPEG/PNG 即使扩展名写错成 .arw，仍按内容识别并提示 --recipe。
        jpg_as_arw = self.root / "disguised_jpg.arw"
        png_as_arw = self.root / "disguised_png.arw"
        shutil.copyfile(jpg_path, jpg_as_arw)
        shutil.copyfile(png_path, png_as_arw)

        extracted_example = None
        for label, path in (
            ("jpeg", jpg_path),
            ("png", png_path),
            ("tiff", tif_path),
            ("heic", heic_path),
            ("jpeg-as-arw", jpg_as_arw),
            ("png-as-arw", png_as_arw),
        ):
            for mode_name, extra_args in (("no-lut", ("--no-lut",)), ("plain", ())):
                with self.subTest(kind=label, mode=mode_name):
                    out_file = self.root / f"out_{label}_{mode_name}.jpg"
                    res = self.run_cli(path, "-o", out_file, *extra_args)
                    self.assertEqual(res.returncode, 1, res.stderr)
                    self.assertFalse(out_file.exists())
                    self.assertIn("RAW", res.stderr)
                    self.assertIn("--recipe", res.stderr)
                    self.assertNotIn("请提供 LUT 文件", res.stderr)
                    for fmt_name in ("JPEG", "PNG", "TIFF", "HEIC"):
                        self.assertIn(fmt_name, res.stderr)
                    match = re.search(r"(\{[^\n]+\})", res.stderr)
                    self.assertIsNotNone(match, f"Expected copyable JSON example in stderr: {res.stderr!r}")
                    extracted_example = json.loads(match.group(1))

        # 验证提示里给出的示例配方确实能直接照抄并跑通。
        self.assertIsNotNone(extracted_example)
        extracted_example["input"]["path"] = str(jpg_path)
        example_out = self.root / "from_example.jpg"
        extracted_example["output"]["path"] = str(example_out)
        example_recipe = self.root / "example_recipe.json"
        example_recipe.write_text(json.dumps(extracted_example), encoding="utf-8")
        run_example = self.run_cli("--recipe", example_recipe)
        self.assertEqual(run_example.returncode, 0, run_example.stderr)
        self.assertTrue(example_out.is_file() and example_out.stat().st_size > 0)

    def test_corrupted_raw_still_reports_original_error(self) -> None:
        broken_text = self.root / "broken.ARW"
        broken_text.write_bytes(b"not a raw file")
        broken_tiff_arw = self.root / "broken_tiff.ARW"
        broken_tiff_arw.write_bytes(b"II*\x00\x08\x00\x00\x00\xff\xff\xff\xffcorrupt")
        broken_tiff_nef = self.root / "broken_tiff.NEF"
        broken_tiff_nef.write_bytes(b"MM\x00*\x00\x00\x00\x08\xff\xff\xff\xffcorrupt")
        broken_dng = self.root / "broken.DNG"
        _write_corrupt_dng(broken_dng)

        for label, path in (
            ("text", broken_text),
            ("corrupt-tiff-arw", broken_tiff_arw),
            ("corrupt-tiff-nef", broken_tiff_nef),
            ("corrupt-dng", broken_dng),
        ):
            with self.subTest(kind=label):
                out_file = self.root / f"corrupt_{label}.jpg"
                res = self.run_cli(path, "-o", out_file, "--no-lut")
                self.assertEqual(res.returncode, 1)
                self.assertFalse(out_file.exists())
                self.assertIn("Processing failed", res.stderr)
                self.assertNotIn("--recipe", res.stderr)

    def test_wrong_extension_raw_still_processes_normally(self) -> None:
        raw_fixture = FIXTURES / "bayer-demosaic.dng"
        self.assertTrue(raw_fixture.is_file(), f"missing bundled RAW fixture: {raw_fixture}")
        for ext in (".jpg", ".tif"):
            with self.subTest(ext=ext):
                misnamed_raw = self.root / f"actually_raw{ext}"
                shutil.copyfile(raw_fixture, misnamed_raw)
                out_file = self.root / f"misnamed_raw_{ext.lstrip('.')}_out.jpg"
                res = self.run_cli(misnamed_raw, "-o", out_file, "--no-lut")
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertTrue(out_file.is_file() and out_file.stat().st_size > 0)
                self.assertNotIn("--recipe", res.stderr)

                # 未带 -l/--no-lut 时，错扩展名真 RAW 仍应报缺 LUT，不应误判为普通照片。
                no_lut_res = self.run_cli(misnamed_raw, "-o", self.root / f"no_lut_{ext.lstrip('.')}.jpg")
                self.assertEqual(no_lut_res.returncode, 1)
                self.assertIn("LUT", no_lut_res.stderr)
                self.assertNotIn("--recipe", no_lut_res.stderr)

    def test_unicode_odd_cjk_emoji_tiff_direct_and_omitted_exposure(self) -> None:
        src_png = self.root / "base.png"
        _write_png(src_png, width=16, height=12)
        unicode_tif = self.root / "奇数中文名😀.tif"
        self._export_raster_fixture(src_png, unicode_tif, "tiff")

        # 直接传入（带或不带 --no-lut）均按普通照片给出 --recipe 提示。
        for mode_name, extra_args in (("plain", ()), ("no-lut", ("--no-lut",))):
            with self.subTest(direct_mode=mode_name):
                out_direct = self.root / f"直传输出😀_{mode_name}.jpg"
                res = self.run_cli(unicode_tif, "-o", out_direct, *extra_args)
                self.assertEqual(res.returncode, 1)
                self.assertFalse(out_direct.exists())
                self.assertIn("--recipe", res.stderr)

        # 配方省略 edits.exposure 与显式 sensor/0 EV 在奇数汉字+表情路径上逐像素一致。
        omitted_out = self.root / "奇数输出省略😀.png"
        explicit_out = self.root / "奇数输出显式😀.png"
        omitted_recipe = self.root / "奇数配方省略😀.json"
        explicit_recipe = self.root / "奇数配方显式😀.json"
        omitted_recipe.write_text(
            json.dumps(
                {
                    "schema_version": 4,
                    "input": {"path": str(unicode_tif), "type": "raster"},
                    "edits": {},
                    "output": {"path": str(omitted_out), "format": "png"},
                },
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )
        explicit_recipe.write_text(
            json.dumps(
                {
                    "schema_version": 4,
                    "input": {"path": str(unicode_tif), "type": "raster"},
                    "edits": {"exposure": {"mode": "sensor", "ev": 0}},
                    "output": {"path": str(explicit_out), "format": "png"},
                },
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )
        r1 = self.run_cli("--recipe", omitted_recipe)
        r2 = self.run_cli("--recipe", explicit_recipe)
        self.assertEqual(r1.returncode, 0, r1.stderr)
        self.assertEqual(r2.returncode, 0, r2.stderr)
        self.assertEqual(omitted_out.read_bytes(), explicit_out.read_bytes())

    def test_raster_recipe_omitted_exposure_matches_explicit_sensor_zero_pixel_for_pixel(self) -> None:
        src_png = self.root / "grad.png"
        _write_png(src_png, width=24, height=16)

        omitted_out = self.root / "omitted.png"
        explicit_out = self.root / "explicit.png"
        omitted_recipe = self.root / "omitted.json"
        explicit_recipe = self.root / "explicit.json"

        omitted_doc = {
            "schema_version": 4,
            "input": {"path": str(src_png), "type": "raster"},
            "edits": {},
            "output": {"path": str(omitted_out), "format": "png"},
        }
        explicit_doc = {
            "schema_version": 4,
            "input": {"path": str(src_png), "type": "raster"},
            "edits": {"exposure": {"mode": "sensor", "ev": 0}},
            "output": {"path": str(explicit_out), "format": "png"},
        }
        omitted_recipe.write_text(json.dumps(omitted_doc), encoding="utf-8")
        explicit_recipe.write_text(json.dumps(explicit_doc), encoding="utf-8")

        p1 = self.run_cli("--recipe", omitted_recipe, "--print-recipe")
        p2 = self.run_cli("--recipe", explicit_recipe, "--print-recipe")
        self.assertEqual(p1.returncode, 0, p1.stderr)
        self.assertEqual(p2.returncode, 0, p2.stderr)
        d1 = json.loads(p1.stdout)
        d2 = json.loads(p2.stdout)
        d1["output"]["path"] = d2["output"]["path"]
        self.assertEqual(d1, d2)

        r1 = self.run_cli("--recipe", omitted_recipe)
        r2 = self.run_cli("--recipe", explicit_recipe)
        self.assertEqual(r1.returncode, 0, r1.stderr)
        self.assertEqual(r2.returncode, 0, r2.stderr)
        self.assertEqual(omitted_out.read_bytes(), explicit_out.read_bytes())

        # RAW 配方（含省略 input.type 的情况）仍必须写 edits.exposure，且报错说清楚写法。
        for label, input_obj in (
            ("explicit-raw", {"path": "photo.ARW", "type": "raw"}),
            ("omitted-type", {"path": str(src_png)}),
        ):
            with self.subTest(case=label):
                raw_doc = {
                    "schema_version": 4,
                    "input": input_obj,
                    "edits": {},
                    "output": {"path": str(self.root / "never.jpg"), "format": "jpeg"},
                }
                raw_recipe = self.root / f"{label}.json"
                raw_recipe.write_text(json.dumps(raw_doc), encoding="utf-8")
                res = self.run_cli("--recipe", raw_recipe, "--print-recipe")
                self.assertNotEqual(res.returncode, 0)
                self.assertIn("edits.exposure", res.stderr)
                self.assertIn("scene", res.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=pathlib.Path, required=True)
    parser.add_argument("--repo-root", type=pathlib.Path, required=True)
    parser.add_argument("--fixtures", type=pathlib.Path, required=True)
    arguments, remaining = parser.parse_known_args()
    CLI = arguments.cli.resolve()
    REPO_ROOT = arguments.repo_root.resolve()
    FIXTURES = arguments.fixtures.resolve()
    result = unittest.main(argv=[__file__, *remaining], exit=False).result
    if not result.wasSuccessful():
        sys.exit(1)
