"""#903: release builds must embed precompiled Metal libraries; dev builds fall back to a stub with a warning.

The generator runs against a fake `xcrun` on PATH, so these checks also run on the Linux contracts job.
"""
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
GENERATOR = ROOT / "lutools/cmake/generate_metal_libraries.py"
INSTALL_COMMAND = "xcodebuild -downloadComponent MetalToolchain"

_spec = importlib.util.spec_from_file_location("generate_metal_libraries", GENERATOR)
generator = importlib.util.module_from_spec(_spec)
assert _spec.loader is not None
_spec.loader.exec_module(generator)

# Stand-in for xcrun. FAKE_METAL_MISSING or DEVELOPER_DIR == FAKE_CLT_DIR behaves like a host without
# the Metal Toolchain; FAKE_METAL_FAIL_LIB makes one shader fail to compile. Like clang, the fake
# host compiler targets iOS when IPHONEOS_DEPLOYMENT_TARGET is set, and that program cannot run here.
FAKE_XCRUN = r'''
import os, sys
from pathlib import Path
args = sys.argv[1:]
missing = os.environ.get("FAKE_METAL_MISSING") == "1" or (
    "FAKE_CLT_DIR" in os.environ and os.environ.get("DEVELOPER_DIR") == os.environ["FAKE_CLT_DIR"])
def out_path():
    return Path(args[args.index("-o") + 1])
if args[:2] == ["-f", "metal"]:
    if missing:
        sys.exit(72)
    print("/fake/Metal.xctoolchain/usr/bin/metal")
    sys.exit(0)
if args[0] == "--sdk":
    args = args[2:]
tool = args[0]
if tool in ("metal", "metallib") and missing:
    sys.stderr.write('xcrun: error: unable to find utility "%s", not a developer tool or in PATH\n' % tool)
    sys.exit(72)
if tool == "metal":
    source = Path(args[args.index("-c") + 1])
    if source.stem == os.environ.get("FAKE_METAL_FAIL_LIB"):
        sys.stderr.write("%s: error: simulated shader compile error\n" % source.name)
        sys.exit(1)
    out_path().write_bytes(b"AIR:" + source.stem.encode())
elif tool == "metallib":
    out_path().write_bytes(b"MTLB" + Path(args[1]).read_bytes())
elif tool == "clang++":
    names = " ".join(n + ".metal" for n in os.environ["FAKE_LIBRARY_NAMES"].split(","))
    if os.environ.get("IPHONEOS_DEPLOYMENT_TARGET"):
        body = "#!/bin/sh\nkill -9 $$\n"
    else:
        body = '#!/bin/sh\nmkdir -p "$1" && cd "$1" && touch %s\n' % names
    out_path().write_text(body)
    out_path().chmod(0o755)
else:
    sys.stderr.write("unexpected fake xcrun call: %s\n" % sys.argv[1:])
    sys.exit(99)
'''


class MetalGeneratorTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(prefix="rawlab-metal-903-")
        self.root = Path(self._tmp.name)
        tools = self.root / "bin"
        tools.mkdir()
        xcrun = tools / "xcrun"
        xcrun.write_text(f"#!{sys.executable}\n{FAKE_XCRUN}")
        xcrun.chmod(0o755)
        # xcode-select -p 的替身：默认选中完整 Xcode，FAKE_XCODE_SELECT 可改成 CommandLineTools。
        xcode_select = tools / "xcode-select"
        xcode_select.write_text('#!/bin/sh\necho "${FAKE_XCODE_SELECT:-/fake/Xcode.app/Contents/Developer}"\n')
        xcode_select.chmod(0o755)
        self.output = self.root / "generated/metal_embedded_libraries.cpp"
        self.env = {key: value for key, value in os.environ.items()
                    if not key.endswith("_DEPLOYMENT_TARGET") and key not in ("DEVELOPER_DIR", "SDKROOT")}
        self.env.update({"PATH": f"{tools}:{os.environ['PATH']}",
                         "FAKE_LIBRARY_NAMES": ",".join(generator.LIBRARY_NAMES)})

    def tearDown(self):
        self._tmp.cleanup()

    def generate(self, *extra, sdk="macosx", **env):
        return subprocess.run(
            [sys.executable, str(GENERATOR), "--source-dir", str(ROOT / "lutools"),
             "--output-cpp", str(self.output), "--sdk", sdk, "--deployment-target", "14.0", *extra],
            env={**self.env, **env}, capture_output=True, text=True)

    def assert_embeds(self, names):
        text = self.output.read_text()
        self.assertIn("bool hasEmbeddedMetalLibraries() noexcept { return true; }", text)
        for name in generator.LIBRARY_NAMES:
            (self.assertIn if name in names else self.assertNotIn)(f'"{name}"', text)

    def test_release_build_fails_and_drops_stale_stub_without_toolchain(self):
        # 先前开发构建留下的桩不能在发布构建失败后被增量构建当作最新产物链接进包。
        self.assertEqual(self.generate(FAKE_METAL_MISSING="1").returncode, 0)
        self.assertTrue(self.output.is_file())
        result = self.generate("--require", FAKE_METAL_MISSING="1")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("error: release builds require embedded Metal libraries", result.stderr)
        self.assertIn(INSTALL_COMMAND, result.stderr)
        self.assertFalse(self.output.exists())

    def test_dev_build_writes_stub_and_warns_without_toolchain(self):
        result = self.generate(FAKE_METAL_MISSING="1")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("bool hasEmbeddedMetalLibraries() noexcept { return false; }", self.output.read_text())
        self.assertIn("warning: embedded Metal libraries were NOT generated", result.stderr)
        self.assertIn(INSTALL_COMMAND, result.stderr)

    def test_release_build_embeds_every_library(self):
        result = self.generate("--require")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_embeds(generator.LIBRARY_NAMES)
        self.assertIn(f"Embedded {len(generator.LIBRARY_NAMES)}/{len(generator.LIBRARY_NAMES)}", result.stdout)

    def test_ios_script_phase_environment_does_not_break_the_host_shader_dumper(self):
        # Xcode 脚本阶段导出 IPHONEOS_DEPLOYMENT_TARGET 与 iOS SDKROOT；主机工具必须仍按 macOS 编译运行。
        result = self.generate("--require", sdk="iphoneos",
                               IPHONEOS_DEPLOYMENT_TARGET="18.0", SDKROOT="/fake/iPhoneOS27.1.sdk")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_embeds(generator.LIBRARY_NAMES)

    def test_release_build_rejects_a_partial_library_set(self):
        result = self.generate("--require", FAKE_METAL_FAIL_LIB="stats")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("stats", result.stderr)
        self.assertFalse(self.output.exists())
        dev = self.generate(FAKE_METAL_FAIL_LIB="stats")
        self.assertEqual(dev.returncode, 0, dev.stdout + dev.stderr)
        self.assert_embeds([name for name in generator.LIBRARY_NAMES if name != "stats"])
        self.assertIn("warning: xcrun metal failed for stats", dev.stderr)

    def test_commandlinetools_developer_dir_falls_back_to_selected_xcode(self):
        # RawLabMac/build.sh 默认 DEVELOPER_DIR=CommandLineTools，那里没有 metal。
        clt = "/fake/CommandLineTools"
        result = self.generate("--require", DEVELOPER_DIR=clt, FAKE_CLT_DIR=clt)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assert_embeds(generator.LIBRARY_NAMES)

    def test_fallback_logs_the_developer_dir_it_uses(self):
        # 正式构建日志里要能查到 Metal 实际用的是哪个 Xcode；不回退时不打印。
        clt = "/fake/CommandLineTools"
        fallback = self.generate("--require", DEVELOPER_DIR=clt, FAKE_CLT_DIR=clt)
        self.assertIn(f"note: DEVELOPER_DIR={clt} has no metal compiler; compiling Metal with the "
                      "xcode-select developer dir /fake/Xcode.app/Contents/Developer", fallback.stderr)
        direct = self.generate("--require")
        self.assertEqual(direct.returncode, 0, direct.stdout + direct.stderr)
        self.assertNotIn("has no metal compiler", direct.stderr)

    def test_commandlinetools_selection_adds_the_xcode_select_hint(self):
        clt = "/Library/Developer/CommandLineTools"
        stuck = self.generate("--require", DEVELOPER_DIR=clt, FAKE_METAL_MISSING="1", FAKE_XCODE_SELECT=clt)
        self.assertNotEqual(stuck.returncode, 0, stuck.stdout + stuck.stderr)
        self.assertIn("sudo xcode-select -s /Applications/Xcode.app", stuck.stderr)
        self.assertIn(INSTALL_COMMAND, stuck.stderr)
        # 选中的是完整 Xcode 时只缺工具链组件，不提 xcode-select。
        missing = self.generate("--require", FAKE_METAL_MISSING="1")
        self.assertNotIn("sudo xcode-select", missing.stderr)

    def test_probe_reports_install_command(self):
        probe = [sys.executable, str(GENERATOR), "--probe", "--sdk", "iphoneos"]
        missing = subprocess.run(probe, env={**self.env, "FAKE_METAL_MISSING": "1"}, capture_output=True, text=True)
        self.assertEqual(missing.returncode, 1, missing.stdout + missing.stderr)
        self.assertIn("MetalToolchain unavailable for sdk=iphoneos", missing.stderr)
        self.assertIn(INSTALL_COMMAND, missing.stderr)
        present = subprocess.run(probe, env=self.env, capture_output=True, text=True)
        self.assertEqual(present.returncode, 0, present.stdout + present.stderr)

    def compile_swift(self, swift_text, *extra, **env):
        swift = self.root / "HDRCanvas.swift"
        swift.write_text(swift_text)
        metallib = self.root / "app/Resources/HDRCanvas.metallib"
        result = subprocess.run(
            [sys.executable, str(GENERATOR), "--swift-metal-source", str(swift), "--output-metallib", str(metallib),
             "--sdk", "macosx", "--deployment-target", "14.0", *extra],
            env={**self.env, **env}, capture_output=True, text=True)
        return result, metallib

    def test_swift_metal_source_uses_the_same_toolchain_resolution(self):
        # HDRCanvas.metallib（RawLabMac/build.sh）与核心库共用 CLT -> xcode-select 的回退，且只取 metalSource 字面量。
        clt = "/fake/CommandLineTools"
        swift = ('final class HDRCanvasRenderer {\n    private static let metalSource = """\n'
                 '    kernel void hdr_tonemap() {}\n    """\n}\n')
        result, metallib = self.compile_swift(swift, "--require", DEVELOPER_DIR=clt, FAKE_CLT_DIR=clt)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Compiled HDRCanvas.metallib", result.stdout)
        self.assertTrue(metallib.read_bytes().startswith(b"MTLB"))

    def test_swift_metal_source_failures_follow_the_release_switch(self):
        swift = 'final class HDRCanvasRenderer {\n    private static let metalSource = """\n    x\n    """\n}\n'
        metallib = self.root / "app/Resources/HDRCanvas.metallib"
        metallib.parent.mkdir(parents=True)
        metallib.write_bytes(b"stale")
        result, _ = self.compile_swift(swift, "--require", FAKE_METAL_MISSING="1")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("error: release builds require HDRCanvas.metallib (RAWLAB_RELEASE=1)", result.stderr)
        self.assertIn(INSTALL_COMMAND, result.stderr)
        self.assertFalse(metallib.exists(), "a stale metallib must not survive a failed release build")
        dev, _ = self.compile_swift(swift, FAKE_METAL_MISSING="1")
        self.assertEqual(dev.returncode, 0, dev.stdout + dev.stderr)
        self.assertIn("warning: HDRCanvas.metallib was NOT generated", dev.stderr)
        self.assertFalse(metallib.exists())
        # 着色器字面量改名或格式变化时不能静默产出空包。
        broken, _ = self.compile_swift("final class HDRCanvasRenderer {}\n", "--require")
        self.assertNotEqual(broken.returncode, 0, broken.stdout + broken.stderr)
        self.assertIn("no `private static let metalSource` literal", broken.stderr)


class IosFrameworkReleaseSwitchTests(unittest.TestCase):
    """lutools/platform/ios/build-framework.sh turns the CMake requirement on only for RAWLAB_RELEASE=1."""

    def configure_args(self, release):
        manifest = json.loads((ROOT / "lutools/cmake/libraw/manifest.json").read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory(prefix="rawlab-metal-903-ios-") as tmp:
            root = Path(tmp)
            for rel in ("lutools/platform/ios/build-framework.sh", "lutools/cmake/libraw/manifest.py",
                        "lutools/cmake/libraw/manifest.json"):
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / rel, root / rel)
            sources = root / "sources"
            for archive, directory in (
                (manifest["libraw"]["archive"], manifest["libraw"]["directory"]),
                (manifest["libraw_cmake"]["archive"], manifest["libraw_cmake"]["directory"]),
                ("opencv-4.12.0.tar.gz", "opencv-4.12.0"),
                ("opencv_contrib-4.12.0.tar.gz", "opencv_contrib-4.12.0"),
                ("wavelib-7f61bf5.tar.gz", "wavelib-7f61bf592f3c470b2a7d8199431fde821d7253ac"),
            ):
                (sources / directory).mkdir(parents=True)
                (sources / archive).write_text("stub")
            tools = root / "bin"
            tools.mkdir()
            log = root / "cmake.log"
            for name, body in (
                ("cmake", f'#!/bin/sh\necho "$*" >> "{log}"\ncase "$*" in *"-S "*) exit 42 ;; esac\n'),
                ("shasum", "#!/bin/sh\ncat >/dev/null\nexit 0\n"),
                ("curl", "#!/bin/sh\nexit 99\n"),
                ("xcrun", "#!/bin/sh\necho /unused/sdk\n"),
            ):
                (tools / name).write_text(body)
                (tools / name).chmod(0o755)
            env = {key: value for key, value in os.environ.items() if not key.startswith("RAWLAB_")}
            env.update({"PATH": f"{tools}:{os.environ['PATH']}", "DEVELOPER_DIR": "/unused/dev",
                        "RAWLAB_IOS_SOURCE_CACHE": str(sources)})
            if release:
                env["RAWLAB_RELEASE"] = "1"
            result = subprocess.run(["bash", str(root / "lutools/platform/ios/build-framework.sh")],
                                    env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 42, result.stdout + result.stderr)
            return [line for line in log.read_text().splitlines() if " -S " in f" {line}"][0].split()

    def test_release_switch(self):
        self.assertIn("-DSONY2FUJI_REQUIRE_EMBEDDED_METAL=ON", self.configure_args(release=True))
        self.assertIn("-DSONY2FUJI_REQUIRE_EMBEDDED_METAL=OFF", self.configure_args(release=False))


class MetalCmakeSysrootSelectionTests(unittest.TestCase):
    """#963: lutools/CMakeLists.txt selects iphonesimulator case-insensitively for mixed-case SDK paths."""

    @staticmethod
    def _extract_metal_sdk_block() -> str:
        cmake_text = (ROOT / "lutools/CMakeLists.txt").read_text(encoding="utf-8")
        match = re.search(
            r'(set\(SONY2FUJI_METAL_SDK\s+"macosx"\).*?)set\(SONY2FUJI_METAL_EMBEDDED_CPP\b',
            cmake_text,
            re.DOTALL,
        )
        assert match is not None, "Could not locate SONY2FUJI_METAL_SDK selection block in lutools/CMakeLists.txt"
        return match.group(1)

    def _eval_metal_sdk(self, *, ios: bool, sysroot: str, apple: bool = True) -> str:
        cmake_bin = shutil.which("cmake")
        self.assertIsNotNone(cmake_bin, "cmake is required to verify SONY2FUJI_METAL_SDK selection")
        block = self._extract_metal_sdk_block()
        with tempfile.TemporaryDirectory(prefix="rawlab-metal-963-cmake-") as tmp:
            script = Path(tmp) / "select_metal_sdk.cmake"
            script.write_text(
                "if(APPLE)\n"
                f"{block}\n"
                "endif()\n"
                'message(STATUS "SONY2FUJI_METAL_SDK=${SONY2FUJI_METAL_SDK}")\n',
                encoding="utf-8",
            )
            result = subprocess.run(
                [
                    cmake_bin,
                    f"-DAPPLE={'ON' if apple else 'OFF'}",
                    f"-DIOS={'ON' if ios else 'OFF'}",
                    f"-DCMAKE_OSX_SYSROOT={sysroot}",
                    "-P",
                    str(script),
                ],
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            match = re.search(r"SONY2FUJI_METAL_SDK=([^\r\n]+)", result.stdout)
            self.assertIsNotNone(match, result.stdout + result.stderr)
            return match.group(1)

    def test_mixed_case_simulator_sysroot_selects_iphonesimulator(self):
        cmake_text = (ROOT / "lutools/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('--sdk "${SONY2FUJI_METAL_SDK}"', cmake_text)
        cases = (
            (
                True,
                "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator18.2.sdk",
                "iphonesimulator",
            ),
            (
                True,
                "/Applications/Xcode 16.2.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator27.1.sdk",
                "iphonesimulator",
            ),
            (True, "iPhoneSimulator", "iphonesimulator"),
            (True, "IPHONESIMULATOR", "iphonesimulator"),
            (True, "iphonesimulator", "iphonesimulator"),
            (
                True,
                "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS18.2.sdk",
                "iphoneos",
            ),
            (True, "iphoneos", "iphoneos"),
            (True, "", "iphoneos"),
            (
                False,
                "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX15.0.sdk",
                "macosx",
            ),
            (
                False,
                "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator18.2.sdk",
                "macosx",
            ),
        )
        for ios, sysroot, expected in cases:
            with self.subTest(ios=ios, sysroot=sysroot):
                self.assertEqual(self._eval_metal_sdk(ios=ios, sysroot=sysroot), expected)


class IosReleaseMtlbVerificationTests(unittest.TestCase):
    """#963: RAWLAB_RELEASE=1 asserts embedded iOS MTLB blobs in the ios-arm64 device slice."""

    VERIFY_SYMBOLS = (
        "session_set_lens_correction",
        "session_set_hdr_progress_callback",
        "session_set_x3f_mode",
        "session_x3f_error",
        "x3f_available",
        "analog_available",
        "compile_dcp",
        "compile_hdr_camera_dcp",
        "release_blob",
        "hdr_probe",
        "hdr_decode",
        "hdr_decode_with_session",
        "hdr_probe_camera_raw",
        "hdr_probe_camera_profile",
        "hdr_decode_camera_raw",
        "hdr_camera_ai_key",
        "hdr_decode_camera_raw_with_ai",
        "hdr_probe_proraw",
        "hdr_decode_proraw",
        "hdr_export_proraw",
        "hdr_render",
        "hdr_export_jpeg",
        "hdr_export_jpeg_with_session",
        "hdr_export_heif_with_session",
        "hdr_export_sdr",
        "hdr_export_sdr_with_session",
        "hdr_export_stream",
        "hdr_export_tiled",
        "hdr_release_pair",
        "xmp_inspect_file",
        "xmp_inspect_bytes",
        "xmp_convert_enhanced_profile_file",
        "xmp_convert_enhanced_profile_bytes",
    )

    @staticmethod
    def _make_mtlb_blob(size: int = 128, version_flags: int = 0x0001, platform_byte: int = 0x82) -> bytes:
        assert size >= 88
        header = struct.pack(
            "<4sHHHBBIQ",
            b"MTLB",
            version_flags,
            2,
            8,
            0,
            platform_byte,
            18,
            size,
        )
        return header + b"\x00" * (size - len(header))

    @classmethod
    def _write_fake_verify_tools(cls, tools: Path) -> None:
        tools.mkdir(parents=True, exist_ok=True)
        nm_lines = "\n".join(f"0000000000000000 T _sony2fuji_{sym}" for sym in cls.VERIFY_SYMBOLS)
        (tools / "nm").write_text(f"#!/bin/sh\ncat <<'EOF'\n{nm_lines}\nEOF\n", encoding="utf-8")
        (tools / "otool").write_text(
            "#!/bin/sh\n"
            "printf '%s:\\n' \"$2\"\n"
            "printf '\\t@rpath/sony2fuji.framework/sony2fuji (compatibility version 1.0.0)\\n'\n"
            "printf '\\t/usr/lib/libc++.1.dylib (compatibility version 1.0.0)\\n'\n"
            "printf '\\t/System/Library/Frameworks/Metal.framework/Metal (compatibility version 1.0.0)\\n'\n",
            encoding="utf-8",
        )
        (tools / "lipo").write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        for tool in ("nm", "otool", "lipo"):
            (tools / tool).chmod(0o755)

    @staticmethod
    def _libraw_tag() -> str:
        manifest = json.loads((ROOT / "lutools/cmake/libraw/manifest.json").read_text(encoding="utf-8"))
        return manifest["libraw"]["tag"]

    @classmethod
    def _create_xcframework(cls, root: Path, device_payload: bytes, sim_payload: bytes = b"") -> Path:
        xcframework = root / "sony2fuji.xcframework"
        markers = f"\0{cls._libraw_tag()}\0GFX100RF\0EOS R6 Mark III\0".encode("utf-8")
        copied_files = (
            ("Shared/AnalogAssets/film_pack_v4.rfilm", "AnalogAssets/film_pack_v4.rfilm"),
            ("Shared/AnalogAssets/diffusion_catalog.roptics", "AnalogAssets/diffusion_catalog.roptics"),
            ("LICENSE-ALIYUN-RUM-EXCEPTION", "Licenses/RawLab-Aliyun-RUM-Exception.txt"),
            ("lutools/platform/ios/ThirdPartyNotices.md", "Licenses/ThirdPartyNotices.md"),
            ("lutools/third_party/nlohmann/LICENSE.MIT", "Licenses/nlohmann-JSON-MIT.txt"),
            ("lutools/third_party/pugixml/LICENSE.md", "Licenses/pugixml/LICENSE.md"),
            ("lutools/third_party/nikon_he/README.md", "Licenses/nikon-he/README.md"),
            ("lutools/third_party/nikon_he/LICENSE.LGPL-2.1", "Licenses/nikon-he/LICENSE.LGPL-2.1"),
            ("lutools/include/sony2fuji/ffi/sony2fuji_c.h", "Headers/sony2fuji_c.h"),
            ("lutools/include/sony2fuji/ffi/sony2fuji_hdr.h", "Headers/sony2fuji_hdr.h"),
        )
        touched_notices = (
            "Lensfun/mil-sony.xml",
            "Licenses/lensfun/lgpl-3.0.txt",
            "Licenses/lensfun/database-CC-BY-SA-3.0.txt",
            "Licenses/lensfun/GLib-COPYING",
            "Licenses/lensfun/PCRE2-LICENCE",
            "Licenses/lensfun/proxy-libintl-COPYING",
            "Licenses/LibRaw-COPYRIGHT",
            "Licenses/LibRaw-LICENSE.CDDL",
            "Licenses/LibRaw-LICENSE.LGPL",
            "Licenses/rawspeed-camera-calibration.inc",
            "Licenses/Adobe-DNG-SDK-LICENSE.txt",
            "Licenses/libtiff-LICENSE.md",
            "Licenses/RawLab-GPL-3.0.txt",
            "Licenses/RawLab-Licensing.md",
            "Licenses/LibRaw-X3F-BSD.txt",
            "Licenses/X3F-Dependencies.txt",
            "Licenses/x3f-rust/COPYRIGHT-library.html",
            "Licenses/libjpeg-turbo/LICENSE.md",
            "Licenses/libjpeg-turbo/README.ijg",
            "Licenses/libultrahdr/image_io-LICENSE",
            "Licenses/libultrahdr/modp_b64-LICENSE",
            "Licenses/libultrahdr/adobe-hdr-gain-map-NOTICE",
            "Licenses/libultrahdr/LICENSE",
            "Licenses/libultrahdr/LICENSE-APACHE",
            "Licenses/libultrahdr/LICENSE-MIT",
            "Licenses/libspng-LICENSE.txt",
            "Licenses/OpenCV/SoftFloat-COPYING.txt",
            "Licenses/OpenCV/mscr-chi_table_LICENSE.txt",
            "Licenses/OpenCV/contrib-LICENSE",
            "Licenses/OpenCV/guided-filter-LICENSE",
            "Licenses/dng-sdk/Adobe-DNG-SDK-LICENSE.txt",
            "Licenses/dng-sdk/JPEG-XL-LICENSE.txt",
            "Licenses/dng-sdk/Brotli-LICENSE.txt",
            "Licenses/dng-sdk/Highway-LICENSE.txt",
            "Licenses/dng-sdk/Highway-LICENSE-BSD3.txt",
            "Licenses/dng-sdk/skcms-LICENSE.txt",
        )
        for slice_name, payload in (
            ("ios-arm64", device_payload),
            ("ios-arm64_x86_64-simulator", sim_payload),
        ):
            fw = xcframework / slice_name / "sony2fuji.framework"
            fw.mkdir(parents=True)
            (fw / "sony2fuji").write_bytes(markers + payload)
            for src_rel, dst_rel in copied_files:
                dst = fw / dst_rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / src_rel, dst)
            for rel in touched_notices:
                dst = fw / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_text("ok\n", encoding="utf-8")
        return xcframework

    def _run_verify(self, xcframework: Path, tools: Path, release: str | None) -> subprocess.CompletedProcess[str]:
        env = {key: value for key, value in os.environ.items() if not key.startswith("RAWLAB_")}
        env["PATH"] = f"{tools}:{os.environ['PATH']}"
        if release is not None:
            env["RAWLAB_RELEASE"] = release
        return subprocess.run(
            ["bash", str(ROOT / "lutools/platform/ios/verify-framework.sh"), str(xcframework)],
            env=env,
            capture_output=True,
            text=True,
        )

    def test_release_verify_passes_with_embedded_ios_mtlb_blobs(self):
        expected = len(generator.LIBRARY_NAMES)
        device_blobs = b"".join(self._make_mtlb_blob(128 + i * 16) for i in range(expected))
        with tempfile.TemporaryDirectory(prefix="rawlab-metal-963-verify-") as tmp:
            root = Path(tmp)
            tools = root / "bin"
            self._write_fake_verify_tools(tools)
            xcframework = self._create_xcframework(root, device_payload=device_blobs, sim_payload=b"")
            res = self._run_verify(xcframework, tools, release="1")
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn(f"PASS: ios-arm64 release binary embeds {expected}/{expected} iOS MTLB blobs", res.stdout)

    def test_release_verify_rejects_missing_decoy_partial_or_wrong_platform_mtlb(self):
        expected = len(generator.LIBRARY_NAMES)
        valid_set = b"".join(self._make_mtlb_blob() for _ in range(expected))
        cases = (
            ("missing", b"", b"", f"0/{expected}"),
            (
                "symbol-decoys-only",
                b"\x00MTLBuffer\x00MTLBinaryArchive\x00MTLBinaryArchiveDescriptor\x00" * (expected + 2),
                b"",
                f"0/{expected}",
            ),
            ("simulator-slice-only", b"", valid_set, f"0/{expected}"),
            ("partial-set", b"".join(self._make_mtlb_blob() for _ in range(expected - 1)), b"", f"{expected - 1}/{expected}"),
            (
                "macos-mtlb-wrong-platform",
                b"".join(self._make_mtlb_blob(version_flags=0x8001, platform_byte=0x81) for _ in range(expected)),
                b"",
                f"0/{expected}",
            ),
            (
                "simulator-mtlb-wrong-platform",
                b"".join(self._make_mtlb_blob(version_flags=0x0001, platform_byte=0x87) for _ in range(expected)),
                b"",
                f"0/{expected}",
            ),
        )
        for label, device_payload, sim_payload, expected_ratio in cases:
            with self.subTest(case=label), tempfile.TemporaryDirectory(prefix="rawlab-metal-963-fail-") as tmp:
                root = Path(tmp)
                tools = root / "bin"
                self._write_fake_verify_tools(tools)
                xcframework = self._create_xcframework(root, device_payload=device_payload, sim_payload=sim_payload)
                res = self._run_verify(xcframework, tools, release="1")
                self.assertNotEqual(res.returncode, 0, f"{label} unexpectedly passed:\n{res.stdout}\n{res.stderr}")
                self.assertIn(f"ios-arm64 release binary has {expected_ratio} embedded iOS MTLB blobs", res.stderr)

    def test_dev_verify_allows_stub_without_mtlb_blobs(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-metal-963-dev-") as tmp:
            root = Path(tmp)
            tools = root / "bin"
            self._write_fake_verify_tools(tools)
            xcframework = self._create_xcframework(root, device_payload=b"", sim_payload=b"")
            for release in (None, "0"):
                with self.subTest(RAWLAB_RELEASE=release):
                    res = self._run_verify(xcframework, tools, release=release)
                    self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_build_framework_enforces_release_mtlb_before_installing_xcframework(self):
        manifest = json.loads((ROOT / "lutools/cmake/libraw/manifest.json").read_text(encoding="utf-8"))
        expected = len(generator.LIBRARY_NAMES)
        markers = f"\0{manifest['libraw']['tag']}\0GFX100RF\0EOS R6 Mark III\0".encode("utf-8")
        valid_blobs = b"".join(self._make_mtlb_blob() for _ in range(expected))

        for embed_mtlb in (False, True):
            with self.subTest(embed_mtlb=embed_mtlb), tempfile.TemporaryDirectory(prefix="rawlab-metal-963-build-") as tmp:
                root = Path(tmp)
                for rel in (
                    "LICENSE",
                    "LICENSE-ALIYUN-RUM-EXCEPTION",
                    "docs",
                    "RawLabMac",
                    "Shared",
                ):
                    (root / rel).symlink_to(ROOT / rel)
                for rel in (
                    "lutools/third_party",
                    "lutools/include",
                    "lutools/cmake",
                    "lutools/platform/ios/ThirdPartyNotices.md",
                ):
                    dst = root / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    dst.symlink_to(ROOT / rel)
                for rel in (
                    "lutools/platform/ios/build-framework.sh",
                    "lutools/platform/ios/verify-framework.sh",
                ):
                    dst = root / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(ROOT / rel, dst)

                sources = root / "sources"
                libraw_dir = sources / manifest["libraw"]["directory"]
                for archive, directory in (
                    (manifest["libraw"]["archive"], manifest["libraw"]["directory"]),
                    (manifest["libraw_cmake"]["archive"], manifest["libraw_cmake"]["directory"]),
                    ("opencv-4.12.0.tar.gz", "opencv-4.12.0"),
                    ("opencv_contrib-4.12.0.tar.gz", "opencv_contrib-4.12.0"),
                    ("wavelib-7f61bf5.tar.gz", "wavelib-7f61bf592f3c470b2a7d8199431fde821d7253ac"),
                ):
                    (sources / directory).mkdir(parents=True, exist_ok=True)
                    (sources / archive).write_text("stub", encoding="utf-8")
                for name in manifest["libraw"]["license_files"]:
                    (libraw_dir / name).write_text("license\n", encoding="utf-8")

                payload_file = root / "device-payload.bin"
                payload_file.write_bytes(markers + (valid_blobs if embed_mtlb else b""))
                sim_payload_file = root / "sim-payload.bin"
                sim_payload_file.write_bytes(markers)

                tools = root / "bin"
                self._write_fake_verify_tools(tools)
                (tools / "shasum").write_text("#!/bin/sh\ncat >/dev/null\nexit 0\n", encoding="utf-8")
                (tools / "curl").write_text("#!/bin/sh\nexit 99\n", encoding="utf-8")
                (tools / "xcrun").write_text(
                    "#!/bin/sh\n"
                    'if [ "$2" = "iphonesimulator" ]; then\n'
                    "  echo /fake/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator18.2.sdk\n"
                    "else\n"
                    "  echo /fake/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS18.2.sdk\n"
                    "fi\n",
                    encoding="utf-8",
                )
                (tools / "lipo").write_text(
                    f"#!{sys.executable}\n"
                    "import shutil, sys\n"
                    "args = sys.argv[1:]\n"
                    "if '-create' in args:\n"
                    "    out = args[args.index('-output') + 1]\n"
                    "    shutil.copy2(args[args.index('-create') + 1], out)\n"
                    "sys.exit(0)\n",
                    encoding="utf-8",
                )
                (tools / "xcodebuild").write_text(
                    f"#!{sys.executable}\n"
                    "import shutil, sys\n"
                    "from pathlib import Path\n"
                    "args = sys.argv[1:]\n"
                    "fws = [args[i + 1] for i, a in enumerate(args) if a == '-framework']\n"
                    "out = Path(args[args.index('-output') + 1])\n"
                    "shutil.copytree(fws[0], out / 'ios-arm64' / 'sony2fuji.framework')\n"
                    "shutil.copytree(fws[1], out / 'ios-arm64_x86_64-simulator' / 'sony2fuji.framework')\n",
                    encoding="utf-8",
                )
                (tools / "cmake").write_text(
                    f"#!{sys.executable}\n"
                    "import os, shutil, sys\n"
                    "from pathlib import Path\n"
                    "args = sys.argv[1:]\n"
                    "if '--build' not in args:\n"
                    "    sys.exit(0)\n"
                    "core = Path(args[args.index('--build') + 1])\n"
                    "fw = core / 'output' / 'sony2fuji.framework'\n"
                    "fw.mkdir(parents=True, exist_ok=True)\n"
                    "src = os.environ['FAKE_DEVICE_BIN'] if 'core-iphoneos-' in core.name else os.environ['FAKE_SIM_BIN']\n"
                    "shutil.copy2(src, fw / 'sony2fuji')\n"
                    "for rel in (\n"
                    "    'x3f-licenses.txt',\n"
                    "    'x3f-rust-licenses/COPYRIGHT-library.html',\n"
                    "    'licenses/libjpeg-turbo/LICENSE.md',\n"
                    "    'licenses/libjpeg-turbo/README.ijg',\n"
                    "    'licenses/libultrahdr/image_io-LICENSE',\n"
                    "    'licenses/libultrahdr/modp_b64-LICENSE',\n"
                    "    'licenses/libultrahdr/adobe-hdr-gain-map-NOTICE',\n"
                    "    'licenses/libultrahdr/LICENSE',\n"
                    "    'licenses/libultrahdr/LICENSE-APACHE',\n"
                    "    'licenses/libultrahdr/LICENSE-MIT',\n"
                    "    'licenses/OpenCV-LICENSE',\n"
                    "    'licenses/wavelib-COPYRIGHT',\n"
                    "    'licenses/OpenCV/SoftFloat-COPYING.txt',\n"
                    "    'licenses/OpenCV/mscr-chi_table_LICENSE.txt',\n"
                    "    'licenses/OpenCV/contrib-LICENSE',\n"
                    "    'licenses/OpenCV/guided-filter-LICENSE',\n"
                    "    'licenses/lensfun/lgpl-3.0.txt',\n"
                    "    'licenses/lensfun/database-CC-BY-SA-3.0.txt',\n"
                    "    'licenses/lensfun/GLib-COPYING',\n"
                    "    'licenses/lensfun/PCRE2-LICENCE',\n"
                    "    'licenses/lensfun/proxy-libintl-COPYING',\n"
                    "    'licenses/libtiff/LICENSE.md',\n"
                    "    'licenses/dng-sdk/Adobe-DNG-SDK-LICENSE.txt',\n"
                    "    'licenses/dng-sdk/JPEG-XL-LICENSE.txt',\n"
                    "    'licenses/dng-sdk/Brotli-LICENSE.txt',\n"
                    "    'licenses/dng-sdk/Highway-LICENSE.txt',\n"
                    "    'licenses/dng-sdk/Highway-LICENSE-BSD3.txt',\n"
                    "    'licenses/dng-sdk/skcms-LICENSE.txt',\n"
                    "):\n"
                    "    p = core / rel\n"
                    "    p.parent.mkdir(parents=True, exist_ok=True)\n"
                    "    p.write_text('ok\\n', encoding='utf-8')\n",
                    encoding="utf-8",
                )
                for tool in ("shasum", "curl", "xcrun", "lipo", "xcodebuild", "cmake"):
                    (tools / tool).chmod(0o755)

                env = {key: value for key, value in os.environ.items() if not key.startswith("RAWLAB_")}
                if shutil.which("xcode-select") is None:
                    (tools / "xcode-select").write_text("#!/bin/sh\necho /unused/dev\n", encoding="utf-8")
                    (tools / "xcode-select").chmod(0o755)
                env.update(
                    {
                        "PATH": f"{tools}:{os.environ['PATH']}",
                        "RAWLAB_IOS_SOURCE_CACHE": str(sources),
                        "RAWLAB_RELEASE": "1",
                        "FAKE_DEVICE_BIN": str(payload_file),
                        "FAKE_SIM_BIN": str(sim_payload_file),
                    }
                )
                res = subprocess.run(
                    ["bash", str(root / "lutools/platform/ios/build-framework.sh")],
                    env=env,
                    capture_output=True,
                    text=True,
                )
                installed = root / "lutools/build-ios/sony2fuji.xcframework"
                if embed_mtlb:
                    self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
                    self.assertTrue(installed.is_dir())
                    self.assertIn(f"PASS: ios-arm64 release binary embeds {expected}/{expected} iOS MTLB blobs", res.stdout)
                else:
                    self.assertNotEqual(res.returncode, 0, res.stdout + res.stderr)
                    self.assertFalse(installed.exists(), "Failed release MTLB check must not install xcframework")
                    self.assertIn(f"ios-arm64 release binary has 0/{expected} embedded iOS MTLB blobs", res.stderr)


if __name__ == "__main__":
    unittest.main()
