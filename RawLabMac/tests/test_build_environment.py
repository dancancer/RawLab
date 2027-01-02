import base64
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]

FAKE_METAL_XCRUN = r'''
import os, sys
from pathlib import Path
args = sys.argv[1:]
missing = os.environ.get("FAKE_METAL_MISSING") == "1"
if args[:2] == ["-f", "metal"]:
    sys.exit(72 if missing else 0)
if args and args[0] == "--sdk":
    args = args[2:]
if not args or args[0] not in ("metal", "metallib"):
    sys.stderr.write("unexpected fake xcrun call: %s\n" % sys.argv[1:])
    sys.exit(99)
if missing:
    sys.stderr.write('xcrun: error: unable to find utility "%s", not a developer tool or in PATH\n' % args[0])
    sys.exit(72)
out = Path(args[args.index("-o") + 1])
if args[0] == "metal":
    out.write_bytes(b"AIR:" + Path(args[args.index("-c") + 1]).read_bytes())
else:
    out.write_bytes(b"MTLB" + Path(args[1]).read_bytes())
'''
HDR_CANVAS_FIXTURE = (
    "final class HDRCanvasRenderer {\n"
    '    private static let metalSource = """\n'
    "    kernel void hdr_tonemap() {}\n"
    '    """\n'
    "}\n"
)


def install_fake_metal_toolchain(root: Path, tools: Path) -> None:
    (root / "lutools/cmake").mkdir(parents=True, exist_ok=True)
    shutil.copy2(ROOT / "lutools/cmake/generate_metal_libraries.py", root / "lutools/cmake/generate_metal_libraries.py")
    swift = root / "Shared/RawLabAppleUI/HDRCanvas.swift"
    swift.parent.mkdir(parents=True, exist_ok=True)
    swift.write_text(HDR_CANVAS_FIXTURE)
    xcrun = tools / "xcrun"
    xcrun.write_text(f"#!{sys.executable}\n{FAKE_METAL_XCRUN}")
    xcrun.chmod(0o755)


class BuildEnvironmentTests(unittest.TestCase):
    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_sparkle_link_check_consumes_large_tool_output(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            app = root / "RawLab.app"
            framework = app / "Contents/Frameworks/Sparkle.framework"
            (framework / "Versions/B").mkdir(parents=True)
            (framework / "Versions/Current").symlink_to("B")
            for name in ("Sparkle", "Autoupdate", "Updater.app/Contents/MacOS/Updater",
                         "XPCServices/Downloader.xpc/Contents/MacOS/Downloader",
                         "XPCServices/Installer.xpc/Contents/MacOS/Installer"):
                binary = framework / name
                binary.parent.mkdir(parents=True, exist_ok=True)
                binary.touch()
                binary.chmod(0o755)
            notices = app / "Contents/Resources/Licenses"
            notices.mkdir(parents=True)
            (notices / "Sparkle-LICENSE.txt").touch()
            (app / "Contents/Info.plist").write_bytes(plistlib.dumps(
                {"SUEnableAutomaticChecks": False, "SUAutomaticallyUpdate": False}))
            tools = root / "tools"
            tools.mkdir()
            (tools / "codesign").write_text("#!/bin/sh\nexit 0\n")
            (tools / "otool").write_text(
                f"#!{sys.executable}\nimport os, sys\n"
                "print(os.environ['TEST_LINKED_FRAMEWORK'], flush=True)\n"
                "for _ in range(256):\n"
                "    sys.stdout.write('/System/Library/Frameworks/Other.framework/Other\\n' * 256)\n"
                "    sys.stdout.flush()\n")
            for tool in tools.iterdir():
                tool.chmod(0o755)
            for linked, expected in (("@rpath/Sparkle.framework/Versions/B/Sparkle", 0),
                                     ("/System/Library/Frameworks/Foundation.framework/Foundation", 1)):
                with self.subTest(linked=linked):
                    result = subprocess.run(["bash", str(ROOT / "RawLabMac/tests/updates/sparkle-bundle.sh"), str(app)],
                        env={**os.environ, "PATH": f"{tools}:{os.environ['PATH']}", "RAWLAB_ARCH": "",
                             "TEST_LINKED_FRAMEWORK": linked}, capture_output=True, text=True)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    self.assertNotIn("BrokenPipeError", result.stdout + result.stderr)

    def test_core_only_build_refuses_release_before_any_work(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            tools, calls = root / "tools", root / "calls"
            tools.mkdir()
            for name in ("cmake", "curl", "python3", "pkg-config", "swift", "swiftc", "xcrun", "git"):
                (tools / name).write_text(f'#!/bin/sh\necho {name} >> "{calls}"\n')
                (tools / name).chmod(0o755)
            env = {**os.environ, "PATH": f"{tools}:{os.environ['PATH']}", "RAWLAB_CORE_ONLY": "1",
                   "RAWLAB_RELEASE": "1", "RAWLAB_ARCH": "arm64"}
            result = subprocess.run(["bash", str(ROOT / "RawLabMac/build.sh")], env=env,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
            self.assertIn("RAWLAB_CORE_ONLY=1 builds no app and cannot be combined with RAWLAB_RELEASE=1",
                          result.stderr)
            self.assertFalse(calls.exists(), "nothing may be prepared or built before the refusal")

    def test_lens_minimum_os_check_consumes_large_tool_output(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            scripts = root / "RawLabMac/scripts"
            tools = root / "tools"
            scripts.mkdir(parents=True)
            tools.mkdir()
            (root / "scripts/ci").mkdir(parents=True)
            shutil.copyfile(ROOT / "scripts/ci/apple-sdk-env.sh", root / "scripts/ci/apple-sdk-env.sh")
            for name in ("build-env.sh", "build-lens-dependency.sh"):
                shutil.copyfile(ROOT / "RawLabMac/scripts" / name, scripts / name)
            prefix, lens = root / "dependencies", root / "lens"
            for path in (prefix, lens):
                (path / "lib").mkdir(parents=True)
            (lens / "lib/liblensfun.dylib").touch()
            (lens / "libraries.json").write_text("{}")
            programs = {
                "pkg-config": '#!/bin/bash\nif [[ "$1" == --variable=prefix ]]; then\n'
                              '  if [[ "$2" == glib-2.0 ]]; then echo "$RAWLAB_DEPENDENCY_PREFIX"; '
                              'else echo "$RAWLAB_LENS_PREFIX"; fi\nfi\n',
                "lipo": "#!/bin/sh\nexit 0\n",
                "otool": f"#!{sys.executable}\nimport os, sys\n"
                         "if sys.argv[1] == '-l':\n"
                         "    legacy = os.environ['TEST_LOAD_COMMAND'] == 'legacy'\n"
                         "    print('cmd LC_VERSION_MIN_MACOSX' if legacy else 'cmd LC_BUILD_VERSION')\n"
                         "    print(('version ' if legacy else 'minos ') + os.environ['TEST_BINARY_MINIMUM'], flush=True)\n"
                         "    for _ in range(256):\n"
                         "        sys.stdout.write('other load command data ' * 512 + '\\n')\n"
                         "        sys.stdout.flush()\n",
            }
            for name, source in programs.items():
                path = tools / name
                path.write_text(source)
                path.chmod(0o755)
            env = {**os.environ, "PATH": f"{tools}:{os.environ['PATH']}",
                   "RAWLAB_ARCH": "arm64", "MACOSX_DEPLOYMENT_TARGET": "14.0",
                   "RAWLAB_DEPENDENCY_PREFIX": str(prefix), "RAWLAB_LENS_PREFIX": str(lens),
                   "RAWLAB_CI_CACHE_HIT": "true", "RAWLAB_LENS_LOG": str(root / "lens.log"),
                   "SDKROOT": "/unused/sdk", "CC": "cc", "CXX": "c++", "AR": "ar",
                   "CMAKE": "cmake", "JOBS": "1"}
            for command, minimum, expected in (("modern", "14.0", 0), ("modern", "15.0", 1),
                                                ("legacy", "14.0", 0), ("legacy", "15.0", 1)):
                with self.subTest(command=command, minimum=minimum):
                    result = subprocess.run(["bash", str(scripts / "build-lens-dependency.sh")],
                                            env={**env, "TEST_BINARY_MINIMUM": minimum,
                                                 "TEST_LOAD_COMMAND": command},
                                            capture_output=True, text=True)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    self.assertNotIn("BrokenPipeError", result.stdout + result.stderr)
                    if minimum == "15.0":
                        self.assertIn("Deployment target check failed", result.stdout)

    def test_libraw_stamp_tracks_patch_contents_not_timestamps(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in ("RawLabMac/scripts/build-env.sh", "RawLabMac/scripts/build-dependencies.sh",
                         "lutools/cmake/libraw/CMakeLists.txt", "lutools/cmake/libraw/libraw.cmake",
                         "lutools/cmake/libraw/manifest.json", "lutools/cmake/libraw/manifest.py",
                         "lutools/cmake/patch-libraw.cmake",
                         "lutools/cmake/libraw-cameras.cmake", "lutools/cmake/libraw-sony-arw6.cmake",
                         "lutools/cmake/libraw-pana8.cmake",
                         "lutools/cmake/libraw-vng.cmake", "lutools/third_party/libraw/vng_parallel.inc",
                         "lutools/cmake/libraw-aahd.cmake", "lutools/third_party/libraw/aahd_parallel.inc",
                         "lutools/third_party/rawspeed-camera-calibration.inc",
                         "lutools/third_party/nikon_he/entropy.cpp",
                         "lutools/third_party/libraw/sony_arw6.cpp"):
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("original")
            prefix = root / "prefix"
            stamp = prefix / "share/rawlab/libraw-patch.sha256"

            def invoke(function):
                return subprocess.run(
                    ["/bin/bash", "-euc", 'ROOT="$1"; source "$2"; ' + function,
                     "test", str(root), str(ROOT / "RawLabMac/scripts/build-env.sh")],
                    env={**os.environ, "RAWLAB_ARCH": "arm64", "RAWLAB_DEPENDENCY_PREFIX": str(prefix)},
                    capture_output=True, text=True)

            self.assertNotEqual(invoke("rawlab_libraw_patch_current").returncode, 0)
            fingerprint = invoke("rawlab_libraw_patch_fingerprint")
            self.assertEqual(fingerprint.returncode, 0, fingerprint.stderr)
            stamp.parent.mkdir(parents=True)
            stamp.write_text(fingerprint.stdout)
            self.assertEqual(invoke("rawlab_libraw_patch_current").returncode, 0)
            for name in ("lutools/third_party/nikon_he/entropy.cpp",
                         "lutools/third_party/libraw/sony_arw6.cpp", "lutools/cmake/libraw-cameras.cmake",
                         "lutools/cmake/libraw-pana8.cmake",
                         "lutools/cmake/libraw/manifest.json",
                         "lutools/cmake/libraw-vng.cmake", "lutools/third_party/libraw/vng_parallel.inc",
                         "lutools/cmake/libraw-aahd.cmake", "lutools/third_party/libraw/aahd_parallel.inc"):
                with self.subTest(source=name):
                    source = root / name
                    source.touch()
                    self.assertEqual(invoke("rawlab_libraw_patch_current").returncode, 0)
                    source.write_text("changed")
                    self.assertNotEqual(invoke("rawlab_libraw_patch_current").returncode, 0)
                    stamp.write_text(invoke("rawlab_libraw_patch_fingerprint").stdout)

    def environment(self, **overrides):
        env = {key: value for key, value in os.environ.items()
               if not key.startswith("RAWLAB_") and key != "MACOSX_DEPLOYMENT_TARGET"}
        env.update(overrides)
        command = ('ROOT="$1"; source "$ROOT/RawLabMac/scripts/build-env.sh"; '
                   'printf "%s\\0" "$MACOSX_DEPLOYMENT_TARGET" "$ARCH" '
                   '"$RAWLAB_DEPENDENCY_PREFIX" "$RAWLAB_LENS_PREFIX" "$RAWLAB_SOURCE_CACHE" '
                   '"${PKG_CONFIG_PATH:-}" "${PKG_CONFIG_LIBDIR:-}"')
        result = subprocess.run(["/bin/bash", "-euc", command, "test", str(ROOT)],
                                env=env, capture_output=True, text=True)
        return result

    def test_default_target_and_output_paths(self):
        result = self.environment(RAWLAB_ARCH="arm64")
        self.assertEqual(result.returncode, 0, result.stderr)
        values = result.stdout.split("\0")
        self.assertEqual(values[:4], ["14.0", "arm64",
                         str(ROOT / "build/macos-deps/14.0/arm64/install"),
                         str(ROOT / "build/lensfun/14.0/arm64/install")])
        common = subprocess.check_output(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
                                         cwd=ROOT, text=True).strip()
        self.assertEqual(Path(values[4]).resolve(),
                         (Path(common).parent / ".cache/shared/macos-sources").resolve())

    def test_architecture_and_target_outputs_are_distinct(self):
        results = [self.environment(RAWLAB_ARCH=arch, MACOSX_DEPLOYMENT_TARGET=target)
                   for arch, target in [("arm64", "14.0"), ("x86_64", "14.0"), ("arm64", "15.0")]]
        for result in results:
            self.assertEqual(result.returncode, 0, result.stderr)
        paths = [result.stdout.split("\0")[2:4] for result in results]
        self.assertEqual(len({tuple(path) for path in paths}), 3)
        self.assertEqual(len({result.stdout.split("\0")[4] for result in results}), 1)

    def test_invalid_architecture_or_target_is_rejected(self):
        for overrides in ({"RAWLAB_ARCH": "unknown"}, {"MACOSX_DEPLOYMENT_TARGET": "../26.0"}):
            with self.subTest(overrides=overrides):
                self.assertNotEqual(self.environment(**overrides).returncode, 0)

    def test_pkg_config_cannot_fall_back_to_another_build(self):
        result = self.environment(RAWLAB_ARCH="arm64", PKG_CONFIG_PATH="/foreign/build/lib/pkgconfig")
        self.assertEqual(result.returncode, 0, result.stderr)
        values = result.stdout.split("\0")
        expected = f"{values[3]}/lib/pkgconfig:{values[2]}/lib/pkgconfig"
        self.assertEqual(values[5], expected)
        self.assertEqual(values[6], expected)

    def test_acceptance_scripts_link_the_requested_build_not_a_stale_default(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            binaries = root / "bin"
            binaries.mkdir()
            compiler = binaries / "swiftc"
            compiler.write_text('#!/bin/bash\nprintf "%s\\n" "$@"\nexit 73\n')
            package_config = binaries / "pkg-config"
            package_config.write_text("#!/bin/bash\nexit 0\n")
            xcrun_cli = binaries / "xcrun"
            xcrun_cli.write_text('#!/bin/bash\nif [[ "$*" == *"--show-sdk-path"* ]]; then\n  printf "/unused/sdk\\n"\nfi\n')
            xcode_select_cli = binaries / "xcode-select"
            xcode_select_cli.write_text('#!/bin/bash\nprintf "/unused/Developer\\n"\n')
            swift_cli = binaries / "swift"
            swift_cli.write_text(
                '#!/bin/bash\n'
                'set -euo pipefail\n'
                'scratch=""\n'
                'show_bin=0\n'
                'while [ "$#" -gt 0 ]; do\n'
                '  case "$1" in\n'
                '    --scratch-path) scratch="$2"; shift 2 ;;\n'
                '    --show-bin-path) show_bin=1; shift ;;\n'
                '    *) shift ;;\n'
                '  esac\n'
                'done\n'
                'test -n "$scratch"\n'
                'bin="$scratch/fake-bin"\n'
                'if [ "$show_bin" = 1 ]; then printf "%s\\n" "$bin"; exit 0; fi\n'
                'mkdir -p "$bin/Modules"\n'
                'touch "$bin/Modules/RawLabKit.swiftmodule" "$bin/libRawLabKit.a" '
                '"$bin/Modules/RawLabNativeTypes.swiftmodule" "$bin/libRawLabNativeTypes.a" '
                '"$bin/Modules/RawLabNative.swiftmodule" "$bin/libRawLabNative.a"\n'
            )
            for tool in (compiler, package_config, xcrun_cli, xcode_select_cli, swift_cli):
                tool.chmod(0o755)
            build = root / "release candidate"
            env = {key: value for key, value in os.environ.items()
                   if key not in ("RAWLAB_SWIFTPM_CACHE", "SDKROOT", "MACOSX_DEPLOYMENT_TARGET")}
            env.update({"PATH": f"{binaries}:{os.environ['PATH']}",
                        "RAWLAB_ARCH": "arm64", "RAWLAB_BUILD_DIR": str(build)})
            for script in ("rendering/wavelet-render.sh", "agent/agent-recipe-render.sh", "editing/edit-model.sh"):
                with self.subTest(script=script):
                    result = subprocess.run(["bash", str(ROOT / "RawLabMac/tests" / script),
                                             "/unused/raw", "/unused/cli"], env=env,
                                            capture_output=True, text=True)
                    self.assertEqual(result.returncode, 73, result.stderr)
                    args = result.stdout.splitlines()
                    self.assertIn(str(build / "libsony2fuji_core.a"), args)
                    self.assertNotIn(str(ROOT / "lutools/build-macos/libsony2fuji_core.a"), args)
                    self.assertTrue(any(arg.endswith("/fake-bin/libRawLabKit.a") for arg in args), args)
                    self.assertIn("arm64-apple-macosx14.0", args)

    def test_swiftpm_helper_supports_native_modules_and_rejects_noop_builds(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            binaries = root / "bin"
            binaries.mkdir()
            swift_cli = binaries / "swift"
            swift_cli.write_text(
                '#!/bin/bash\n'
                'set -euo pipefail\n'
                'scratch=""\n'
                'show_bin=0\n'
                'while [ "$#" -gt 0 ]; do\n'
                '  case "$1" in\n'
                '    --scratch-path) scratch="$2"; shift 2 ;;\n'
                '    --show-bin-path) show_bin=1; shift ;;\n'
                '    *) shift ;;\n'
                '  esac\n'
                'done\n'
                'bin="$scratch/fake-bin"\n'
                'if [ "$show_bin" = 1 ]; then printf "%s\\n" "$bin"; exit 0; fi\n'
                'case "$TEST_LAYOUT" in\n'
                '  swiftbuild)\n'
                '    mkdir -p "$bin/RawLabKit.swiftmodule"\n'
                '    touch "$bin/libRawLabKit.a"\n'
                '    ;;\n'
                '  native)\n'
                '    mkdir -p "$bin/Modules"\n'
                '    touch "$bin/Modules/RawLabKit.swiftmodule" "$bin/libRawLabKit.a"\n'
                '    ;;\n'
                '  noop)\n'
                '    mkdir -p "$bin"\n'
                '    ;;\n'
                'esac\n'
            )
            swift_cli.chmod(0o755)
            helper = ROOT / "scripts/ci/swiftpm-rawlabkit.sh"
            for layout, mode, expected_code in (
                ("swiftbuild", "typecheck", 0),
                ("native", "typecheck", 0),
                ("native", "link", 0),
                ("noop", "typecheck", 1),
                ("noop", "link", 1),
            ):
                with self.subTest(layout=layout, mode=mode):
                    scratch = root / f"scratch-{layout}-{mode}"
                    cmd = (
                        f'ROOT="{ROOT}"; SDKROOT=/unused/sdk; '
                        f'source "{helper}"; '
                        f'rawlabkit_flags "{mode}" "{scratch}" macos 0; '
                        f'printf "%s\\n" "${{RAWLABKIT_SWIFTC_FLAGS[@]}}"'
                    )
                    test_env = {key: value for key, value in os.environ.items() if key != "RAWLAB_SWIFTPM_CACHE"}
                    test_env.update({"PATH": f"{binaries}:{os.environ['PATH']}",
                                     "TEST_LAYOUT": layout, "RAWLAB_ARCH": "arm64"})
                    result = subprocess.run(
                        ["bash", "-ec", cmd],
                        env=test_env,
                        capture_output=True, text=True,
                    )
                    self.assertEqual(result.returncode, expected_code, result.stderr)
                    if expected_code == 0:
                        lines = result.stdout.splitlines()
                        if layout == "native":
                            self.assertTrue(any(line.endswith("/fake-bin/Modules") for line in lines), lines)
                        if mode == "link":
                            self.assertTrue(any(line.endswith("/fake-bin/libRawLabKit.a") for line in lines), lines)

    def _make_sparkle_tools(self, tools_dir: Path, expected_sha: str) -> None:
        tools_dir.mkdir(parents=True, exist_ok=True)
        shasum_tool = tools_dir / "shasum"
        shasum_tool.write_text(
            f"#!/bin/bash\nprintf '%s  %s\\n' '{expected_sha}' \"${{@: -1}}\"\n"
        )
        ditto_tool = tools_dir / "ditto"
        ditto_tool.write_text(
            "#!/bin/bash\n"
            "dest=\"$4\"\n"
            "fw=\"$dest/Sparkle.xcframework/macos-arm64_x86_64/Sparkle.framework\"\n"
            "mkdir -p \"$fw/Updater.app/Contents/MacOS\"\n"
            "touch \"$fw/Sparkle\" \"$fw/Autoupdate\" \"$fw/Updater.app/Contents/MacOS/Updater\"\n"
        )
        for tool in (shasum_tool, ditto_tool):
            tool.chmod(0o755)

    def test_prepare_sparkle_resolves_cache_without_git(self):
        expected_sha = "17e28312b8e18ab7cdbbe09a6fb28cc55a5479ec6c371dbc07cdecd2a14fd959"
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            tools = base / "tools"
            self._make_sparkle_tools(tools, expected_sha)

            root = base / "tarball-checkout"
            (root / "RawLabMac/scripts").mkdir(parents=True)
            shutil.copy2(ROOT / "RawLabMac/scripts/prepare-sparkle.sh", root / "RawLabMac/scripts/prepare-sparkle.sh")
            default_archive = root / ".cache/shared/sparkle/2.10.0/Sparkle-for-Swift-Package-Manager.zip"
            default_archive.parent.mkdir(parents=True)
            default_archive.write_text("fake-zip")

            env = {key: value for key, value in os.environ.items() if key != "RAWLAB_SPARKLE_CACHE"}
            env["PATH"] = f"{tools}:{env['PATH']}"
            res = subprocess.run(
                ["bash", str(root / "RawLabMac/scripts/prepare-sparkle.sh")],
                cwd=root, env=env, capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                Path(res.stdout.strip()).resolve(),
                (root / ".cache/shared/sparkle/2.10.0/unpacked/Sparkle.xcframework/macos-arm64_x86_64/Sparkle.framework").resolve(),
            )

            custom_cache = base / "custom-sparkle"
            custom_cache.mkdir()
            (custom_cache / "Sparkle-for-Swift-Package-Manager.zip").write_text("fake-zip")
            res_custom = subprocess.run(
                ["bash", str(root / "RawLabMac/scripts/prepare-sparkle.sh")],
                cwd=root, env={**env, "RAWLAB_SPARKLE_CACHE": str(custom_cache)},
                capture_output=True, text=True,
            )
            self.assertEqual(res_custom.returncode, 0, res_custom.stderr)
            self.assertEqual(
                Path(res_custom.stdout.strip()).resolve(),
                (custom_cache / "unpacked/Sparkle.xcframework/macos-arm64_x86_64/Sparkle.framework").resolve(),
            )

            if shutil.which("git"):
                outer = base / "outer-repo"
                outer.mkdir()
                subprocess.run(["git", "init", "-q"], cwd=outer, check=True)
                nested = outer / "unpacked-tarball"
                (nested / "RawLabMac/scripts").mkdir(parents=True)
                shutil.copy2(ROOT / "RawLabMac/scripts/prepare-sparkle.sh", nested / "RawLabMac/scripts/prepare-sparkle.sh")
                nested_archive = nested / ".cache/shared/sparkle/2.10.0/Sparkle-for-Swift-Package-Manager.zip"
                nested_archive.parent.mkdir(parents=True)
                nested_archive.write_text("fake-zip")
                res_nested = subprocess.run(
                    ["bash", str(nested / "RawLabMac/scripts/prepare-sparkle.sh")],
                    cwd=nested, env=env, capture_output=True, text=True,
                )
                self.assertEqual(res_nested.returncode, 0, res_nested.stderr)
                self.assertEqual(
                    Path(res_nested.stdout.strip()).resolve(),
                    (nested / ".cache/shared/sparkle/2.10.0/unpacked/Sparkle.xcframework/macos-arm64_x86_64/Sparkle.framework").resolve(),
                )
                self.assertFalse((outer / ".cache").exists())

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_prepare_sparkle_shares_cache_across_git_worktree(self):
        expected_sha = "17e28312b8e18ab7cdbbe09a6fb28cc55a5479ec6c371dbc07cdecd2a14fd959"
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            tools = base / "tools"
            self._make_sparkle_tools(tools, expected_sha)

            main_repo = base / "main-repo"
            (main_repo / "RawLabMac/scripts").mkdir(parents=True)
            shutil.copy2(ROOT / "RawLabMac/scripts/prepare-sparkle.sh", main_repo / "RawLabMac/scripts/prepare-sparkle.sh")
            subprocess.run(["git", "init", "-q"], cwd=main_repo, check=True)
            subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=main_repo, check=True)
            subprocess.run(["git", "config", "user.name", "Test"], cwd=main_repo, check=True)
            subprocess.run(["git", "add", "RawLabMac/scripts/prepare-sparkle.sh"], cwd=main_repo, check=True)
            subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=main_repo, check=True)

            wt = base / "worktree"
            subprocess.run(["git", "worktree", "add", "-q", "-b", "wt-branch", str(wt)], cwd=main_repo, check=True)

            shared_archive = main_repo / ".cache/shared/sparkle/2.10.0/Sparkle-for-Swift-Package-Manager.zip"
            shared_archive.parent.mkdir(parents=True)
            shared_archive.write_text("fake-zip")

            env = {key: value for key, value in os.environ.items() if key != "RAWLAB_SPARKLE_CACHE"}
            env["PATH"] = f"{tools}:{env['PATH']}"
            res = subprocess.run(
                ["bash", str(wt / "RawLabMac/scripts/prepare-sparkle.sh")],
                cwd=wt, env=env, capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                Path(res.stdout.strip()).resolve(),
                (main_repo / ".cache/shared/sparkle/2.10.0/unpacked/Sparkle.xcframework/macos-arm64_x86_64/Sparkle.framework").resolve(),
            )

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_non_release_build_cleans_stale_bundle_resources(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            scripts = root / "RawLabMac"
            scripts.mkdir(parents=True)
            (root / "scripts/ci").mkdir(parents=True)
            shutil.copy2(ROOT / "scripts/ci/apple-sdk-env.sh", root / "scripts/ci/apple-sdk-env.sh")
            for name in ("build.sh", "Info.plist"):
                shutil.copy2(ROOT / "RawLabMac" / name, scripts / name)
            (scripts / "scripts").mkdir()
            for name in ("build-env.sh", "release-config.sh"):
                shutil.copy2(ROOT / "RawLabMac/scripts" / name, scripts / "scripts" / name)
            (scripts / "Sources").mkdir()
            (scripts / "Sources/Main.swift").write_text("print(\"ok\")\n")
            (scripts / "Resources/Licenses").mkdir(parents=True)
            (scripts / "Resources/Licenses/local.txt").write_text("ok\n")
            (scripts / "Resources/ThirdPartyNotices.md").write_text("notices\n")
            (scripts / "Resources/en.lproj").mkdir(parents=True)
            (scripts / "Resources/en.lproj/Localizable.strings").write_text('"ok" = "ok";\n')
            (scripts / "Resources/MasterRecipeIcons").mkdir(parents=True)
            (scripts / "Resources/MasterRecipeIcons/icon.png").write_text("png")
            (scripts / "Resources/FilmIcons").mkdir(parents=True)
            (scripts / "Resources/FilmIcons/ektar.png").write_text("png")
            (scripts / "tests/updates").mkdir(parents=True)
            (scripts / "tests/updates/bundle.sh").write_text("#!/bin/bash\nexit 0\n")

            sparkle_root = root / "sparkle-cache/unpacked/Sparkle.xcframework/macos-arm64_x86_64/Sparkle.framework"
            (sparkle_root / "Versions/B").mkdir(parents=True)
            (sparkle_root.parent.parent.parent / "LICENSE").write_text("MIT\n")
            (scripts / "scripts/prepare-sparkle.sh").write_text(f"#!/bin/bash\nprintf '%s\\n' '{sparkle_root}'\n")
            (scripts / "scripts/build-lens-dependency.sh").write_text("#!/bin/bash\nexit 0\n")
            (scripts / "scripts/build-icon.sh").write_text('#!/bin/bash\ntouch "$1"\n')
            (scripts / "scripts/sign-bundle.sh").write_text("#!/bin/bash\nexit 0\n")

            libraw_dir = root / "lutools/cmake/libraw"
            libraw_dir.mkdir(parents=True)
            for name in ("manifest.json", "manifest.py"):
                shutil.copy2(ROOT / "lutools/cmake/libraw" / name, libraw_dir / name)
            for p in (
                "LICENSE",
                "LICENSE-ALIYUN-RUM-EXCEPTION",
                "LICENSE-RAWLAB-ANALOG-EXCEPTION",
                "docs/reference/licensing.md",
                "lutools/third_party/Adobe-DNG-SDK-LICENSE.txt",
                "lutools/third_party/nlohmann/LICENSE.MIT",
                "lutools/third_party/nikon_he/README.md",
                "lutools/third_party/nikon_he/LICENSE.LGPL-2.1",
                "lutools/third_party/pugixml/LICENSE.md",
                "lutools/third_party/lensfun/version_1/slr.xml",
                "lutools/third_party/lensfun/license.txt",
                "lutools/third_party/lensfun/license.md",
                "lutools/flog-2-new/test.cube",
                "Shared/master-recipes.json",
                "Shared/ai-models/catalog.json",
                "Shared/BundledLooks/catalog.json",
                "Shared/BundledLooks/NOTICE.md",
                "Shared/BundledLooks/look.cube",
                "Shared/BundledLooks/HDR/hdr.cube",
                "Shared/BundledLooks/Artwork/art.png",
                "Shared/AnalogAssets/film_pack_v4.rfilm",
                "Shared/AnalogAssets/diffusion_catalog.roptics",
            ):
                target = root / p
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text("fixture\n")
            (root / "scripts/assets").mkdir(parents=True)
            (root / "scripts/assets/prepare.py").write_text("import sys\n")

            build_dir = root / "lutools/build-macos"
            (build_dir / "licenses/libultrahdr").mkdir(parents=True)
            (build_dir / "licenses/libjpeg-turbo").mkdir(parents=True)
            (build_dir / "licenses/libspng").mkdir(parents=True)
            (build_dir / "CMakeCache.txt").write_text("SONY2FUJI_ENABLE_X3F:BOOL=OFF\n")
            (build_dir / "dng_jxl_tests").write_text("#!/bin/sh\nexit 0\n")
            (build_dir / "dng_jxl_tests").chmod(0o755)
            (build_dir / "sony2fuji").write_text("#!/bin/sh\necho 'RawLab 0.20.0 (build 44)'\n")
            (build_dir / "sony2fuji").chmod(0o755)
            (build_dir / "hdr-codec/lib").mkdir(parents=True)
            (build_dir / "raw-jpeg/install/lib").mkdir(parents=True)

            opencv_prefix = root / "deps/opencv"
            (opencv_prefix / "share/licenses/opencv4").mkdir(parents=True)
            (opencv_prefix / "share/licenses/opencv4/LICENSE").write_text("ok")
            chroma_prefix = root / "build/macos-deps/14.0/arm64/install"
            (chroma_prefix / "share/licenses/wavelib").mkdir(parents=True)
            (chroma_prefix / "share/licenses/wavelib/COPYRIGHT").write_text("ok")
            (chroma_prefix / "share/licenses/libtiff").mkdir(parents=True)
            (chroma_prefix / "share/licenses/libtiff/LICENSE.md").write_text("ok")
            (chroma_prefix / "share/licenses/rawlab-dng-sdk").mkdir(parents=True)
            (chroma_prefix / "share/licenses/rawlab-dng-sdk/LICENSE.txt").write_text("ok")
            lens_prefix = root / "build/lensfun/14.0/arm64/install"
            (lens_prefix / "licenses/lensfun").mkdir(parents=True)
            (lens_prefix / "licenses/lensfun/COPYING").write_text("ok")

            tools = root / "tools"
            tools.mkdir()
            tool_scripts = {
                "pkg-config": f"#!/bin/bash\nif [[ \"${{1:-}}\" == --variable=prefix ]]; then echo '{opencv_prefix}'; fi\nexit 0\n",
                "cmake": "#!/bin/sh\nexit 0\n",
                "swift": (
                    "#!/bin/bash\n"
                    "scratch=''\nshow_bin=0\n"
                    "while [ $# -gt 0 ]; do\n"
                    "  case \"$1\" in --scratch-path) scratch=\"$2\"; shift 2 ;; --show-bin-path) show_bin=1; shift ;; *) shift ;; esac\n"
                    "done\n"
                    "bin=\"$scratch/bin\"\n"
                    "if [ \"$show_bin\" = 1 ]; then echo \"$bin\"; exit 0; fi\n"
                    "mkdir -p \"$bin/Modules\"\n"
                    "touch \"$bin/Modules/RawLabKit.swiftmodule\" \"$bin/libRawLabKit.a\" "
                    "\"$bin/Modules/RawLabNativeTypes.swiftmodule\" \"$bin/libRawLabNativeTypes.a\" "
                    "\"$bin/Modules/RawLabInspectionNative.swiftmodule\" \"$bin/libRawLabInspectionNative.a\" "
                    "\"$bin/Modules/RawLabNative.swiftmodule\" \"$bin/libRawLabNative.a\"\n"
                ),
                "swiftc": "#!/bin/bash\nout=''\nwhile [ $# -gt 0 ]; do case \"$1\" in -o) out=\"$2\"; shift 2 ;; *) shift ;; esac; done\nmkdir -p \"$(dirname \"$out\")\"\ntouch \"$out\"\nchmod +x \"$out\"\n",
                "sips": "#!/bin/bash\nout=''\nwhile [ $# -gt 0 ]; do case \"$1\" in --out) out=\"$2\"; shift 2 ;; *) shift ;; esac; done\ntouch \"$out\"\n",
                "otool": "#!/bin/sh\nexit 0\n",
                "install_name_tool": "#!/bin/sh\nexit 0\n",
                "strip": "#!/bin/sh\nexit 0\n",
                "codesign": "#!/bin/sh\nexit 0\n",
            }
            for name, content in tool_scripts.items():
                p = tools / name
                p.write_text(content)
                p.chmod(0o755)
            install_fake_metal_toolchain(root, tools)

            app = root / "build/RawLab Mac.app"
            stale_paths = [
                app / "Contents/Resources/LUTs/stale.cube",
                app / "Contents/Resources/FilmIcons/stale.png",
                app / "Contents/Resources/FilmIcons/Thumbnails/stale@2x.png",
                app / "Contents/Resources/MasterRecipes/stale.cube",
                app / "Contents/Resources/AnalogAssets/film_pack_v3.rfilm",
                app / "Contents/Resources/Licenses/stale.txt",
                app / "Contents/Frameworks/Stale.framework/Stale",
            ]
            for sp in stale_paths:
                sp.parent.mkdir(parents=True, exist_ok=True)
                sp.write_text("stale")

            env = {key: value for key, value in os.environ.items()
                   if not key.startswith("RAWLAB_") and key != "MACOSX_DEPLOYMENT_TARGET"}
            env.update({
                "PATH": f"{tools}:{os.environ['PATH']}",
                "RAWLAB_ARCH": "arm64",
                "RAWLAB_CI_CACHE_HIT": "true",
                "RAWLAB_RUM": "0",
                "RAWLAB_RUM_LOCAL": "0",
                "SDKROOT": "/unused/sdk",
            })
            res = subprocess.run(["bash", str(scripts / "build.sh")], cwd=root, env=env, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            for sp in stale_paths:
                self.assertFalse(sp.exists(), f"Stale artifact survived non-release build: {sp}")
            self.assertTrue((app / "Contents/MacOS/RawLabMac").is_file())
            self.assertTrue((app / "Contents/MacOS/sony2fuji").is_file())
            self.assertTrue((app / "Contents/Resources/bundled-looks.json").is_file())
            self.assertTrue((app / "Contents/Resources/ai-model-catalog.json").is_file())
            self.assertTrue((app / "Contents/Frameworks/Sparkle.framework").is_dir())

            release_app = root / "release-existing.app"
            release_app.mkdir(parents=True)
            res_rel = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**env, "RAWLAB_RELEASE": "1", "RAWLAB_APP_PATH": str(release_app)},
                capture_output=True, text=True,
            )
            self.assertEqual(res_rel.returncode, 2, res_rel.stdout + res_rel.stderr)

    def _prepare_fake_mac_build_workspace(self, root: Path):
        scripts = root / "RawLabMac"
        scripts.mkdir(parents=True)
        (root / "scripts/ci").mkdir(parents=True)
        shutil.copy2(ROOT / "scripts/ci/apple-sdk-env.sh", root / "scripts/ci/apple-sdk-env.sh")
        (root / "scripts/version").mkdir(parents=True)
        shutil.copy2(ROOT / "scripts/version/generate.py", root / "scripts/version/generate.py")
        (root / "scripts/release").mkdir(parents=True)
        shutil.copy2(ROOT / "scripts/release/macos_config.py", root / "scripts/release/macos_config.py")
        for name in ("build.sh", "Info.plist"):
            shutil.copy2(ROOT / "RawLabMac" / name, scripts / name)
        (scripts / "scripts").mkdir()
        for name in ("build-env.sh", "release-config.sh"):
            shutil.copy2(ROOT / "RawLabMac/scripts" / name, scripts / "scripts" / name)
        (scripts / "Sources").mkdir()
        (scripts / "Sources/Main.swift").write_text('print("ok")\n')
        (scripts / "Resources/Licenses").mkdir(parents=True)
        (scripts / "Resources/Licenses/local.txt").write_text("ok\n")
        (scripts / "Resources/ThirdPartyNotices.md").write_text("notices\n")
        (scripts / "Resources/en.lproj").mkdir(parents=True)
        (scripts / "Resources/en.lproj/Localizable.strings").write_text('"ok" = "ok";\n')
        (scripts / "Resources/MasterRecipeIcons").mkdir(parents=True)
        (scripts / "Resources/MasterRecipeIcons/icon.png").write_text("png")
        (scripts / "Resources/FilmIcons").mkdir(parents=True)
        (scripts / "Resources/FilmIcons/ektar.png").write_text("png")
        (scripts / "tests/updates").mkdir(parents=True)
        (scripts / "tests/updates/bundle.sh").write_text("#!/bin/bash\nexit 0\n")

        sparkle_root = root / "sparkle-cache/unpacked/Sparkle.xcframework/macos-arm64_x86_64/Sparkle.framework"
        (sparkle_root / "Versions/B").mkdir(parents=True)
        (sparkle_root.parent.parent.parent / "LICENSE").write_text("MIT\n")
        (scripts / "scripts/prepare-sparkle.sh").write_text(f"#!/bin/bash\nprintf '%s\\n' '{sparkle_root}'\n")
        (scripts / "scripts/build-lens-dependency.sh").write_text("#!/bin/bash\nexit 0\n")
        (scripts / "scripts/build-icon.sh").write_text('#!/bin/bash\ntouch "$1"\n')
        (scripts / "scripts/sign-bundle.sh").write_text("#!/bin/bash\nexit 0\n")

        libraw_dir = root / "lutools/cmake/libraw"
        libraw_dir.mkdir(parents=True)
        for name in ("manifest.json", "manifest.py"):
            shutil.copy2(ROOT / "lutools/cmake/libraw" / name, libraw_dir / name)
        (root / "Shared").mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / "Shared/version.json", root / "Shared/version.json")
        for p in (
            "LICENSE",
            "LICENSE-ALIYUN-RUM-EXCEPTION",
            "LICENSE-RAWLAB-ANALOG-EXCEPTION",
            "docs/reference/licensing.md",
            "lutools/third_party/Adobe-DNG-SDK-LICENSE.txt",
            "lutools/third_party/nlohmann/LICENSE.MIT",
            "lutools/third_party/nikon_he/README.md",
            "lutools/third_party/nikon_he/LICENSE.LGPL-2.1",
            "lutools/third_party/pugixml/LICENSE.md",
            "lutools/third_party/lensfun/version_1/slr.xml",
            "lutools/third_party/lensfun/license.txt",
            "lutools/third_party/lensfun/license.md",
            "lutools/flog-2-new/test.cube",
            "Shared/master-recipes.json",
            "Shared/ai-models/catalog.json",
            "Shared/BundledLooks/catalog.json",
            "Shared/BundledLooks/NOTICE.md",
            "Shared/BundledLooks/look.cube",
            "Shared/BundledLooks/HDR/hdr.cube",
            "Shared/BundledLooks/Artwork/art.png",
            "Shared/AnalogAssets/film_pack_v4.rfilm",
            "Shared/AnalogAssets/diffusion_catalog.roptics",
        ):
            target = root / p
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text("fixture\n")
        (root / "scripts/assets").mkdir(parents=True)
        (root / "scripts/assets/prepare.py").write_text("import sys\n")

        build_dir = root / "lutools/build-macos"
        (build_dir / "licenses/libultrahdr").mkdir(parents=True)
        (build_dir / "licenses/libjpeg-turbo").mkdir(parents=True)
        (build_dir / "licenses/libspng").mkdir(parents=True)
        (build_dir / "CMakeCache.txt").write_text("SONY2FUJI_ENABLE_X3F:BOOL=OFF\n")
        (build_dir / "dng_jxl_tests").write_text("#!/bin/sh\nexit 0\n")
        (build_dir / "dng_jxl_tests").chmod(0o755)
        (build_dir / "sony2fuji").write_text("#!/bin/sh\necho 'RawLab 0.20.0 (build 44)'\n")
        (build_dir / "sony2fuji").chmod(0o755)
        probe_log = root / "dualdn-probe.log"
        (build_dir / "dualdn_probe").write_text(f'#!/bin/bash\nprintf "%s\\n" "$*" >> "{probe_log}"\n')
        (build_dir / "dualdn_probe").chmod(0o755)
        (build_dir / "hdr-codec/lib").mkdir(parents=True)
        (build_dir / "raw-jpeg/install/lib").mkdir(parents=True)

        ort_root = root / "ort-1.23.2"
        (ort_root / "lib").mkdir(parents=True)
        (ort_root / "VERSION_NUMBER").write_text("1.23.2\n")
        (ort_root / "LICENSE").write_text("MIT ORT\n")
        (ort_root / "ThirdPartyNotices.txt").write_text("ORT notices\n")
        (ort_root / "lib/libonnxruntime.1.23.2.dylib").write_text("fake-ort-dylib\n")

        model_dir = root / "model-package"
        model_dir.mkdir(parents=True)
        for fname in ("manifest.json", "raw.onnx", "isp.onnx", "rgb.onnx", "blind_rgb.onnx",
                      "DualDn-LICENSE.txt", "Restormer-LICENSE.txt"):
            (model_dir / fname).write_text(f"{fname}\n")
        for dname in ("raw.mlmodelc", "rgb.mlmodelc", "blind_rgb.mlmodelc"):
            (model_dir / dname).mkdir()
            (model_dir / dname / "model.mil").write_text("mlmodel\n")

        opencv_prefix = root / "deps/opencv"
        (opencv_prefix / "share/licenses/opencv4").mkdir(parents=True)
        (opencv_prefix / "share/licenses/opencv4/LICENSE").write_text("ok")
        chroma_prefix = root / "build/macos-deps/14.0/arm64/install"
        (chroma_prefix / "share/licenses/wavelib").mkdir(parents=True)
        (chroma_prefix / "share/licenses/wavelib/COPYRIGHT").write_text("ok")
        (chroma_prefix / "share/licenses/libtiff").mkdir(parents=True)
        (chroma_prefix / "share/licenses/libtiff/LICENSE.md").write_text("ok")
        (chroma_prefix / "share/licenses/rawlab-dng-sdk").mkdir(parents=True)
        (chroma_prefix / "share/licenses/rawlab-dng-sdk/LICENSE.txt").write_text("ok")
        lens_prefix = root / "build/lensfun/14.0/arm64/install"
        (lens_prefix / "licenses/lensfun").mkdir(parents=True)
        (lens_prefix / "licenses/lensfun/COPYING").write_text("ok")

        cmake_log = root / "cmake.log"
        tools = root / "tools"
        tools.mkdir()
        tool_scripts = {
            "pkg-config": f"#!/bin/bash\nif [[ \"${{1:-}}\" == --variable=prefix ]]; then echo '{opencv_prefix}'; fi\nexit 0\n",
            "cmake": f'#!/bin/bash\nprintf "%s\\n" "$*" >> "{cmake_log}"\nexit 0\n',
            "shasum": (
                "#!/bin/bash\n"
                "if [[ \"${!#}\" == - ]]; then cat >/dev/null; exit 0; fi\n"
                "echo '0000000000000000000000000000000000000000000000000000000000000000  archive'\n"
            ),
            "ditto": (
                "#!/bin/bash\n"
                "if [[ \"${1:-}\" == -c ]]; then touch \"$5\"; exit 0; fi\n"
                "mkdir -p \"$2\" && cp -R \"$1/.\" \"$2/\"\n"
            ),
            "swift": (
                "#!/bin/bash\n"
                "scratch=''\nshow_bin=0\n"
                "while [ $# -gt 0 ]; do\n"
                "  case \"$1\" in --scratch-path) scratch=\"$2\"; shift 2 ;; --show-bin-path) show_bin=1; shift ;; *) shift ;; esac\n"
                "done\n"
                "bin=\"$scratch/bin\"\n"
                "if [ \"$show_bin\" = 1 ]; then echo \"$bin\"; exit 0; fi\n"
                "mkdir -p \"$bin/Modules\"\n"
                "touch \"$bin/Modules/RawLabKit.swiftmodule\" \"$bin/libRawLabKit.a\" "
                "\"$bin/Modules/RawLabNativeTypes.swiftmodule\" \"$bin/libRawLabNativeTypes.a\" "
                "\"$bin/Modules/RawLabInspectionNative.swiftmodule\" \"$bin/libRawLabInspectionNative.a\" "
                "\"$bin/Modules/RawLabNative.swiftmodule\" \"$bin/libRawLabNative.a\"\n"
            ),
            "swiftc": "#!/bin/bash\nout=''\nwhile [ $# -gt 0 ]; do case \"$1\" in -o) out=\"$2\"; shift 2 ;; *) shift ;; esac; done\nmkdir -p \"$(dirname \"$out\")\"\ntouch \"$out\"\nchmod +x \"$out\"\n",
            "sips": "#!/bin/bash\nout=''\nwhile [ $# -gt 0 ]; do case \"$1\" in --out) out=\"$2\"; shift 2 ;; *) shift ;; esac; done\ntouch \"$out\"\n",
            "otool": "#!/bin/sh\nexit 0\n",
            "install_name_tool": "#!/bin/sh\nexit 0\n",
            "strip": "#!/bin/sh\nexit 0\n",
            "codesign": "#!/bin/sh\nexit 0\n",
        }
        for name, content in tool_scripts.items():
            p = tools / name
            p.write_text(content)
            p.chmod(0o755)
        install_fake_metal_toolchain(root, tools)

        env = {key: value for key, value in os.environ.items()
               if not key.startswith("RAWLAB_") and key != "MACOSX_DEPLOYMENT_TARGET"}
        env.update({
            "PATH": f"{tools}:{os.environ['PATH']}",
            "RAWLAB_ARCH": "arm64",
            "RAWLAB_CI_CACHE_HIT": "true",
            "RAWLAB_RUM": "0",
            "RAWLAB_RUM_LOCAL": "0",
            "SDKROOT": "/unused/sdk",
        })
        return scripts, ort_root, model_dir, cmake_log, probe_log, env

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_private_analog_environment_never_reaches_cmake_or_the_bundle(self):
        for release in (False, True):
            with self.subTest(release=release), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                scripts, ort_root, _model, cmake_log, _probe, env = self._prepare_fake_mac_build_workspace(root)
                (root / "tools/swiftc").write_text(
                    "#!/bin/bash\nout=''\nwhile [ $# -gt 0 ]; do case \"$1\" in -o) out=\"$2\"; shift 2 ;; *) shift ;; esac; done\n"
                    'mkdir -p "$(dirname "$out")"\ntouch "$out"\nchmod +x "$out"\n')
                (root / "tools/install_name_tool").write_text("#!/bin/sh\nexit 0\n")
                (root / "tools/install_name_tool").chmod(0o755)
                stale_engine = root / "lutools/build-macos/rawlab_analog/librawlab_analog.dylib"
                stale_engine.parent.mkdir(parents=True)
                stale_engine.write_text("stale-engine\n")
                analog_dir = root / "analog-private"
                (analog_dir / "assets").mkdir(parents=True)
                for name in ("diffusion_catalog.roptics", "film_pack_v3.rfilm"):
                    (analog_dir / "assets" / name).write_text("asset\n")
                app = root / "out/RawLab Mac.app"
                env = {**env, "RAWLAB_APP_PATH": str(app), "RAWLAB_ANALOG_DIR": str(analog_dir),
                       "RAWLAB_ANALOG_ROOT_PUBKEYS": "root-a:" + "a" * 64 + ",root-b:" + "b" * 64}
                if release:
                    env.update({"RAWLAB_RELEASE": "1", "RAWLAB_CODESIGN_IDENTITY": "fake-release-cert",
                                "RAWLAB_SPARKLE_PUBLIC_KEY": base64.b64encode(bytes(32)).decode(),
                                "RAWLAB_UPDATE_CERTIFICATE_SHA256": "a" * 64,
                                "RAWLAB_ONNXRUNTIME_ROOT": str(ort_root),
                                "RAWLAB_RELEASE_ZIP": str(root / "out/release.zip")})
                result = subprocess.run(["bash", str(scripts / "build.sh")], cwd=root, env=env,
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                cmake_calls = cmake_log.read_text().splitlines()
                self.assertTrue(cmake_calls)
                self.assertEqual([call for call in cmake_calls if "RAWLAB_ANALOG" in call], [])
                self.assertTrue((app / "Contents/Resources/AnalogAssets/film_pack_v4.rfilm").is_file())
                self.assertTrue((app / "Contents/Resources/AnalogAssets/diffusion_catalog.roptics").is_file())
                self.assertFalse((app / "Contents/Resources/AnalogAssets/film_pack_v3.rfilm").exists())
                self.assertEqual(
                    (app / "Contents/Resources/AnalogAssets/diffusion_catalog.roptics").read_text(),
                    "fixture\n",
                )
                self.assertFalse((app / "Contents/Frameworks/librawlab_analog.dylib").exists())

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_ai_runtime_build_without_model_and_non_release_opt_in_bundling(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            scripts, ort_root, model_dir, cmake_log, probe_log, base_env = self._prepare_fake_mac_build_workspace(root)

            app_no_model = root / "out/no-model.app"
            res = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**base_env, "RAWLAB_DUALDN": "1", "RAWLAB_ONNXRUNTIME_ROOT": str(ort_root),
                     "RAWLAB_APP_PATH": str(app_no_model)},
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            cmake_configure_args = cmake_log.read_text().splitlines()[0].split()
            self.assertIn("-DSONY2FUJI_ENABLE_AI_DENOISE=ON", cmake_configure_args)
            self.assertIn("-DRAWLAB_DUALDN_TEST_PACKAGE=", cmake_configure_args)
            self.assertFalse(probe_log.exists(), "dualdn_probe should not run without a model dir")
            self.assertFalse((app_no_model / "Contents/Resources/AI/DualDn").exists())
            self.assertTrue((app_no_model / "Contents/Resources/ai-model-catalog.json").is_file())
            self.assertTrue((app_no_model / "Contents/Resources/Licenses/DualDn/ONNX-Runtime-LICENSE").is_file())
            self.assertTrue((app_no_model / "Contents/Resources/Licenses/DualDn/ONNX-Runtime-ThirdPartyNotices.txt").is_file())
            self.assertFalse((app_no_model / "Contents/Resources/Licenses/DualDn/LICENSE").exists())
            self.assertFalse((app_no_model / "Contents/Resources/Licenses/DualDn/Restormer-LICENSE.txt").exists())

            app_bundled = root / "out/bundled.app"
            res_bundled = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**base_env, "RAWLAB_DUALDN": "1", "RAWLAB_ONNXRUNTIME_ROOT": str(ort_root),
                     "RAWLAB_DUALDN_MODEL_DIR": str(model_dir), "RAWLAB_APP_PATH": str(app_bundled)},
                capture_output=True, text=True,
            )
            self.assertEqual(res_bundled.returncode, 0, res_bundled.stdout + res_bundled.stderr)
            self.assertTrue((app_bundled / "Contents/Resources/AI/DualDn/manifest.json").is_file())
            self.assertTrue((app_bundled / "Contents/Resources/AI/DualDn/raw.mlmodelc").is_dir())
            self.assertTrue((app_bundled / "Contents/Resources/Licenses/DualDn/LICENSE").is_file())
            self.assertTrue((app_bundled / "Contents/Resources/Licenses/DualDn/Restormer-LICENSE.txt").is_file())
            self.assertTrue((app_bundled / "Contents/Resources/Licenses/DualDn/ONNX-Runtime-LICENSE").is_file())
            probe_calls = probe_log.read_text().splitlines()
            self.assertIn(f"--validate {model_dir}", probe_calls)
            self.assertIn(f"--validate {app_bundled / 'Contents/Resources/AI/DualDn'}", probe_calls)

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_only_release_builds_require_embedded_metal_libraries(self):
        for release, expected in ((False, "OFF"), (True, "ON")):
            with self.subTest(release=release), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                scripts, ort_root, _model, cmake_log, _probe, env = self._prepare_fake_mac_build_workspace(root)
                (root / "tools/cmake").write_text(
                    f'#!/bin/bash\nprintf "%s\\n" "$*" >> "{cmake_log}"\n[ "$1" != --build ] || exit 42\n')
                env = {**env, "RAWLAB_APP_PATH": str(root / "out/RawLab Mac.app")}
                if release:
                    env.update({
                        "RAWLAB_RELEASE": "1",
                        "RAWLAB_CODESIGN_IDENTITY": "fake-release-cert",
                        "RAWLAB_SPARKLE_PUBLIC_KEY": base64.b64encode(bytes(32)).decode(),
                        "RAWLAB_UPDATE_CERTIFICATE_SHA256": "a" * 64,
                        "RAWLAB_ONNXRUNTIME_ROOT": str(ort_root),
                    })
                res = subprocess.run(["bash", str(scripts / "build.sh")], cwd=root, env=env,
                                     capture_output=True, text=True)
                self.assertEqual(res.returncode, 42, res.stdout + res.stderr)
                configure = cmake_log.read_text().splitlines()[0].split()
                self.assertIn(f"-DSONY2FUJI_REQUIRE_EMBEDDED_METAL={expected}", configure)

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_hdr_canvas_metallib_is_required_for_release_and_warned_for_dev(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            scripts, ort_root, _model, _cmake_log, _probe, base_env = self._prepare_fake_mac_build_workspace(root)
            rel_env = {
                **base_env,
                "RAWLAB_RELEASE": "1",
                "RAWLAB_CODESIGN_IDENTITY": "fake-release-cert",
                "RAWLAB_SPARKLE_PUBLIC_KEY": base64.b64encode(bytes(32)).decode(),
                "RAWLAB_UPDATE_CERTIFICATE_SHA256": "a" * 64,
                "RAWLAB_ONNXRUNTIME_ROOT": str(ort_root),
            }

            def build(name, env, missing):
                app = root / name / "RawLab Mac.app"
                archive = root / name / "out.zip"
                res = subprocess.run(
                    ["bash", str(scripts / "build.sh")], cwd=root,
                    env={**env, "RAWLAB_APP_PATH": str(app), "RAWLAB_RELEASE_ZIP": str(archive),
                         "FAKE_METAL_MISSING": "1" if missing else "0"},
                    capture_output=True, text=True,
                )
                return res, app / "Contents/Resources/HDRCanvas.metallib", archive

            res, metallib, archive = build("release-missing", rel_env, missing=True)
            self.assertNotEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("error: release builds require HDRCanvas.metallib (RAWLAB_RELEASE=1)", res.stderr)
            self.assertIn("xcodebuild -downloadComponent MetalToolchain", res.stderr)
            self.assertFalse(metallib.exists())
            self.assertFalse(archive.exists(), "refused release build must not produce a zip")

            res, metallib, _archive = build("dev-missing", base_env, missing=True)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("warning: HDRCanvas.metallib was NOT generated", res.stderr)
            self.assertIn("xcodebuild -downloadComponent MetalToolchain", res.stderr)
            self.assertFalse(metallib.exists())

            res, metallib, archive = build("release-ok", rel_env, missing=False)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("Compiled HDRCanvas.metallib", res.stdout)
            self.assertTrue(archive.is_file())
            self.assertIn(b"kernel void hdr_tonemap() {}", metallib.read_bytes())

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_release_arm64_omits_models_and_rejects_bundled_model_artifact(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            scripts, ort_root, model_dir, cmake_log, probe_log, base_env = self._prepare_fake_mac_build_workspace(root)
            rel_env = {
                **base_env,
                "RAWLAB_RELEASE": "1",
                "RAWLAB_CODESIGN_IDENTITY": "fake-release-cert",
                "RAWLAB_SPARKLE_PUBLIC_KEY": base64.b64encode(bytes(32)).decode(),
                "RAWLAB_UPDATE_CERTIFICATE_SHA256": "a" * 64,
                "RAWLAB_ONNXRUNTIME_ROOT": str(ort_root),
            }

            app_no_model = root / "release-no-model/RawLab Mac.app"
            zip_no_model = root / "release-no-model/out.zip"
            res = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**rel_env, "RAWLAB_APP_PATH": str(app_no_model), "RAWLAB_RELEASE_ZIP": str(zip_no_model)},
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertTrue(zip_no_model.is_file())
            self.assertTrue((app_no_model / "Contents/Resources/HDRCanvas.metallib").is_file())
            self.assertFalse((app_no_model / "Contents/Resources/AI/DualDn").exists())
            self.assertTrue((app_no_model / "Contents/Resources/ai-model-catalog.json").is_file())
            self.assertTrue((app_no_model / "Contents/Resources/Licenses/DualDn/ONNX-Runtime-LICENSE").is_file())
            self.assertFalse((app_no_model / "Contents/Resources/Licenses/DualDn/LICENSE").exists())

            app_with_input = root / "release-with-model-env/RawLab Mac.app"
            zip_with_input = root / "release-with-model-env/out.zip"
            res_with_input = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**rel_env, "RAWLAB_DUALDN_MODEL_DIR": str(model_dir),
                     "RAWLAB_APP_PATH": str(app_with_input), "RAWLAB_RELEASE_ZIP": str(zip_with_input)},
                capture_output=True, text=True,
            )
            self.assertEqual(res_with_input.returncode, 0, res_with_input.stdout + res_with_input.stderr)
            self.assertTrue(zip_with_input.is_file())
            self.assertEqual(probe_log.read_text().splitlines(), [f"--validate {model_dir}"])
            self.assertFalse((app_with_input / "Contents/Resources/AI/DualDn").exists())
            self.assertFalse((app_with_input / "Contents/Resources/Licenses/DualDn/LICENSE").exists())
            self.assertFalse((app_with_input / "Contents/Resources/Licenses/DualDn/Restormer-LICENSE.txt").exists())
            self.assertTrue((app_with_input / "Contents/Resources/Licenses/DualDn/ONNX-Runtime-LICENSE").is_file())

            (scripts / "scripts/sign-bundle.sh").write_text(
                '#!/bin/bash\nmkdir -p "$1/Contents/Resources/AI/DualDn"\ntouch "$1/Contents/Resources/AI/DualDn/manifest.json"\n'
            )
            app_poisoned = root / "release-poisoned/RawLab Mac.app"
            zip_poisoned = root / "release-poisoned/out.zip"
            res_poisoned = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**rel_env, "RAWLAB_APP_PATH": str(app_poisoned), "RAWLAB_RELEASE_ZIP": str(zip_poisoned)},
                capture_output=True, text=True,
            )
            self.assertEqual(res_poisoned.returncode, 2, res_poisoned.stdout + res_poisoned.stderr)
            self.assertIn("must not contain bundled AI models", res_poisoned.stderr)
            self.assertFalse(zip_poisoned.exists(), "refused release build must not produce a zip")

            (scripts / "scripts/sign-bundle.sh").write_text(
                '#!/bin/bash\nrm -f "$1/Contents/Resources/ai-model-catalog.json"\n'
            )
            app_no_catalog = root / "release-no-catalog/RawLab Mac.app"
            zip_no_catalog = root / "release-no-catalog/out.zip"
            res_no_catalog = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**rel_env, "RAWLAB_APP_PATH": str(app_no_catalog), "RAWLAB_RELEASE_ZIP": str(zip_no_catalog)},
                capture_output=True, text=True,
            )
            self.assertEqual(res_no_catalog.returncode, 2, res_no_catalog.stdout + res_no_catalog.stderr)
            self.assertIn("ai-model-catalog.json", res_no_catalog.stderr)
            self.assertFalse(zip_no_catalog.exists())

            shutil.copy2(ROOT / "RawLabMac/tests/updates/bundle.sh", scripts / "tests/updates/bundle.sh")
            (app_no_model / "Contents/Resources/AI/DualDn").mkdir(parents=True)
            res_bundle = subprocess.run(
                ["bash", str(scripts / "tests/updates/bundle.sh"), str(app_no_model)],
                cwd=root,
                env={**base_env, "RAWLAB_RELEASE": "1"},
                capture_output=True, text=True,
            )
            self.assertNotEqual(res_bundle.returncode, 0, res_bundle.stdout + res_bundle.stderr)
            self.assertIn("must not bundle AI models", res_bundle.stderr)

    def test_macos_build_script_shares_swiftpm_cache_and_reuses_prebuilt_modules(self):
        build_text = (ROOT / "RawLabMac/build.sh").read_text(encoding="utf-8")
        start = build_text.index('_HAS_SWIFTPM_HELPER=0')
        end = build_text.index('SWIFTPM_INCLUDE_FLAGS=(-I "$SWIFTPM_BIN")')
        snippet = build_text[start:end]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            tools = root / "bin"
            tools.mkdir()
            calls = root / "swift.log"
            (tools / "swift").write_text(
                '#!/bin/bash\nset -euo pipefail\n'
                'printf "%s\\n" "$*" >> "$SWIFT_LOG"\n'
                'scratch="" show_bin=0\n'
                'while [ "$#" -gt 0 ]; do case "$1" in --scratch-path) scratch="$2"; shift 2 ;; --show-bin-path) show_bin=1; shift ;; *) shift ;; esac; done\n'
                'bin="$scratch/release-bin"\n'
                'if [ "$show_bin" = 1 ]; then printf "%s\\n" "$bin"; exit 0; fi\n'
                'mkdir -p "$bin/Modules"\n'
                'for t in RawLabKit RawLabNativeTypes RawLabInspectionNative RawLabNative; do\n'
                '  touch "$bin/Modules/$t.swiftmodule" "$bin/lib$t.a"\n'
                'done\n'
            )
            (tools / "swift").chmod(0o755)
            cache_root = root / "shared-swiftpm"
            header = (
                f'ROOT="{ROOT}" BUILD="{root / "build"}" ARCH=arm64 DEPLOYMENT_TARGET=14.0 '
                f'SDK=/fake/MacOSX27.0.sdk\n'
            )
            env = {
                "PATH": f"{tools}:/usr/bin:/bin",
                "SWIFT_LOG": str(calls),
                "RAWLAB_SWIFTPM_CACHE": str(cache_root),
            }
            res1 = subprocess.run(
                ["/bin/bash", "-euo", "pipefail", "-c", header + snippet + '\nprintf "%s" "$SWIFTPM_BIN"'],
                env=env, capture_output=True, text=True, check=True,
            )
            expected_scratch = cache_root / "macos-arm64-MacOSX27.0"
            expected_bin = expected_scratch / "release-bin"
            self.assertEqual(res1.stdout, str(expected_bin))
            self.assertEqual((expected_scratch / ".rawlab-bin-path").read_text().strip(), str(expected_bin))
            self.assertEqual(len(calls.read_text().splitlines()), 2)

            calls.write_text("")
            res2 = subprocess.run(
                ["/bin/bash", "-euo", "pipefail", "-c", header + snippet + '\nprintf "%s" "$SWIFTPM_BIN"'],
                env={**env, "RAWLAB_SWIFTPM_PREBUILT_MACOS": "1"},
                capture_output=True, text=True, check=True,
            )
            self.assertEqual(res2.stdout, str(expected_bin))
            self.assertEqual(calls.read_text(), "", "prebuilt cache must skip swift build entirely")

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_build_strips_relinks_and_signs_bundled_cli_before_app(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            scripts, _ort_root, _model, _cmake_log, _probe, base_env = self._prepare_fake_mac_build_workspace(root)
            shutil.copy2(ROOT / "RawLabMac/scripts/sign-bundle.sh", scripts / "scripts/sign-bundle.sh")
            order_log = root / "order.log"
            rpath_log = root / "rpath.log"
            tools = root / "tools"
            (tools / "strip").write_text(f'#!/bin/bash\nprintf "strip %s\\n" "$*" >> "{order_log}"\n')
            (tools / "install_name_tool").write_text(
                f'#!/bin/bash\nprintf "install_name_tool %s\\n" "$*" >> "{rpath_log}"\n'
            )
            (tools / "file").write_text('#!/bin/bash\necho "Mach-O 64-bit executable arm64"\n')
            (tools / "codesign").write_text(
                f'#!/bin/bash\n'
                f'if [[ "$1" == "--verify" ]]; then exit 0; fi\n'
                f'printf "codesign %s\\n" "${{@: -1}}" >> "{order_log}"\n'
            )
            for name in ("strip", "install_name_tool", "file", "codesign"):
                (tools / name).chmod(0o755)
            app = root / "out/RawLab Mac.app"
            res = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**base_env, "RAWLAB_APP_PATH": str(app)},
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            cli = app / "Contents/MacOS/sony2fuji"
            self.assertTrue(cli.is_file())
            self.assertIn(f"install_name_tool -add_rpath @executable_path/../Frameworks {cli}",
                          rpath_log.read_text().splitlines())
            events = order_log.read_text().splitlines()
            strip_idx = events.index(f"strip {cli}")
            sign_cli_idx = events.index(f"codesign {cli}")
            sign_app_idx = events.index(f"codesign {app}")
            self.assertLess(strip_idx, sign_cli_idx)
            self.assertLess(sign_cli_idx, sign_app_idx)
            self.assertNotIn(f"codesign {app / 'Contents/MacOS/RawLabMac'}", events)

    @unittest.skipUnless(Path("/usr/libexec/PlistBuddy").exists(), "macOS plist tooling is required")
    def test_build_prunes_sparkle_headers_and_strips_app_debug_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            scripts, _ort_root, _model, _cmake_log, _probe, base_env = self._prepare_fake_mac_build_workspace(root)
            sparkle_root = root / "sparkle-cache/unpacked/Sparkle.xcframework/macos-arm64_x86_64/Sparkle.framework"
            for rel in ("Versions/B/Headers/Sparkle.h", "Versions/B/PrivateHeaders/Priv.h",
                        "Versions/B/Modules/module.modulemap"):
                p = sparkle_root / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text("// dev\n")
            (sparkle_root / "Headers").symlink_to("Versions/Current/Headers")
            (sparkle_root / "Modules").symlink_to("Versions/Current/Modules")
            strip_log = root / "strip.log"
            swiftc_log = root / "swiftc.log"
            tools = root / "tools"
            (tools / "strip").write_text(f'#!/bin/bash\nprintf "%s\\n" "$*" >> "{strip_log}"\n')
            (tools / "strip").chmod(0o755)
            orig_swiftc = (tools / "swiftc").read_text()
            (tools / "swiftc").write_text(
                orig_swiftc.replace("#!/bin/bash\n", f'#!/bin/bash\nprintf "%s\\n" "$*" >> "{swiftc_log}"\n', 1)
            )
            app = root / "out/RawLab Mac.app"
            res = subprocess.run(
                ["bash", str(scripts / "build.sh")], cwd=root,
                env={**base_env, "RAWLAB_APP_PATH": str(app)},
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            fw = app / "Contents/Frameworks/Sparkle.framework"
            for removed in ("Headers", "Modules", "Versions/B/Headers", "Versions/B/PrivateHeaders", "Versions/B/Modules"):
                self.assertFalse((fw / removed).exists() or (fw / removed).is_symlink(), f"{removed} should be pruned")
            self.assertIn(f"-S {app / 'Contents/MacOS/RawLabMac'}", strip_log.read_text().splitlines())
            swiftc_args = swiftc_log.read_text()
            self.assertIn("-file-prefix-map", swiftc_args)
            self.assertIn("-debug-prefix-map", swiftc_args)

    def test_bundle_hygiene_snippet_rejects_headers_and_build_paths(self):
        bundle_text = (ROOT / "RawLabMac/tests/updates/bundle.sh").read_text(encoding="utf-8")
        marker = 'python3 - "$APP" "$ROOT" "${RAWLAB_CI_CACHE_HIT:-}" <<\'PY\'\n'
        start = bundle_text.index(marker) + len(marker)
        end = bundle_text.index("\nPY\n", start)
        snippet = bundle_text[start:end]
        with tempfile.TemporaryDirectory() as directory:
            app = Path(directory) / "RawLab Mac.app"
            (app / "Contents/MacOS").mkdir(parents=True)
            (app / "Contents/MacOS/RawLabMac").write_bytes(b"clean /rawlab/Shared/RawLabKit/A.swift")
            (app / "Contents/MacOS/sony2fuji").write_bytes(b"clean /rawlab/lutools/src/cli/main.cpp")
            ok = subprocess.run([sys.executable, "-c", snippet, str(app), str(ROOT), ""], capture_output=True, text=True)
            self.assertEqual(ok.returncode, 0, ok.stderr)

            hdr = app / "Contents/Frameworks/Sparkle.framework/Versions/B/Headers/Sparkle.h"
            hdr.parent.mkdir(parents=True)
            hdr.write_text("// h")
            bad_hdr = subprocess.run([sys.executable, "-c", snippet, str(app), str(ROOT), ""], capture_output=True, text=True)
            self.assertNotEqual(bad_hdr.returncode, 0)
            self.assertIn("non-runtime development files", bad_hdr.stderr)
            shutil.rmtree(app / "Contents/Frameworks")

            (app / "Contents/MacOS/RawLabMac").write_bytes(b"/Users/xupeng/mycode/rawtools/Shared/A.swift")
            bad_path = subprocess.run([sys.executable, "-c", snippet, str(app), str(ROOT), ""], capture_output=True, text=True)
            self.assertNotEqual(bad_path.returncode, 0)
            self.assertIn("embeds build-machine paths", bad_path.stderr)


if __name__ == "__main__":
    unittest.main()
