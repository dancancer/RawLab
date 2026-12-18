"""#903: release builds must embed precompiled Metal libraries; dev builds fall back to a stub with a warning.

The generator runs against a fake `xcrun` on PATH, so these checks also run on the Linux contracts job.
"""
import importlib.util
import json
import os
from pathlib import Path
import shutil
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


if __name__ == "__main__":
    unittest.main()
