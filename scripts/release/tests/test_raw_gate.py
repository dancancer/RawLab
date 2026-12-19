"""Release RAW gate: the sample manifest, CTest registration and pass/fail reporting never hide a sample."""
import contextlib
import hashlib
import importlib.util
import inspect
import io
import json
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location("raw_gate", ROOT / "scripts/release/raw_gate.py")
gate = importlib.util.module_from_spec(SPEC); SPEC.loader.exec_module(gate)


class Manifest(unittest.TestCase):
    def test_samples_are_cc0_raw_pixls_entries_with_checksums(self):
        manifest = gate.load_manifest()
        self.assertEqual("CC0-1.0", manifest["license"])
        self.assertIn("getrepository.php", manifest["license_evidence"])
        ids = [s["id"] for s in manifest["samples"]]
        files = [s["file"] for s in manifest["samples"]]
        self.assertEqual(len(ids), len(set(ids)))
        self.assertEqual(len(files), len(set(files)))
        for sample in manifest["samples"]:
            self.assertRegex(sample["sha256"], r"^[0-9a-f]{64}$")
            # file 会原样进入设备端 shell（am instrument -e、rm -f），只允许不需要转义的字符。
            self.assertIsNotNone(re.fullmatch(r"[A-Za-z0-9._-]+", sample["file"]), sample["file"])
            self.assertTrue(sample["url"].startswith(f"https://raw.pixls.us/getfile.php/{sample['id']}/"), sample)
            self.assertGreater(sample["bytes"], 0)
            self.assertGreater(sample["megapixels"], 0)
            self.assertTrue(all(isinstance(n, int) for n in sample.get("known_issues", [])))
        for gap in manifest["not_covered"]:
            self.assertEqual({"camera", "reason"}, set(gap), "not_covered lists bodies without any public sample")

    def test_sample_files_are_never_committed(self):
        tracked = subprocess.check_output(["git", "ls-files"], cwd=ROOT, text=True).splitlines()
        names = {Path(line).name for line in tracked}
        for sample in gate.load_manifest()["samples"]:
            self.assertNotIn(sample["file"], names)

    def test_ctest_registers_one_external_raw_test_per_manifest_entry(self):
        cmake = "\n".join(
            p.read_text(encoding="utf-8")
            for p in [
                ROOT / "lutools/CMakeLists.txt",
                *sorted((ROOT / "lutools/tests").rglob("CMakeLists.txt")),
            ]
        )
        self.assertIn('"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/raw-gate-samples.json"', cmake)
        block = cmake[cmake.index("NAME raw_gate_${rawlab_raw_gate_id}"):]
        self.assertRegex(block[:400], r"LABELS raw external_raw raw_gate ci_macos_arm64 ci_macos_x86_64\n")
        self.assertNotIn("ci_windows", block[:400])


def write_manifest(directory: Path, payload: bytes) -> dict:
    return {"samples": [
        {"id": 1, "file": "good.raw", "bytes": len(payload), "sha256": hashlib.sha256(payload).hexdigest(),
         "camera": "Good", "megapixels": 1.0},
        {"id": 2, "file": "bad.raw", "bytes": len(payload), "sha256": "0" * 64, "camera": "Bad", "megapixels": 1.0},
        {"id": 3, "file": "absent.raw", "bytes": 1, "sha256": "0" * 64, "camera": "Absent", "megapixels": 1.0,
         "known_issues": [906]},
    ], "not_covered": [{"camera": "Leica M11", "reason": "not published"}]}


class Reporting(unittest.TestCase):
    def test_missing_or_mismatched_samples_resolve_to_reasons_not_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "good.raw").write_bytes(b"raw")
            (root / "bad.raw").write_bytes(b"raw")
            paths = gate.resolve_samples(write_manifest(root, b"raw"), [root])
        self.assertIsInstance(paths[1], Path)
        self.assertIn("SHA-256", paths[2])
        self.assertIn("missing", paths[3])

    def test_parse_fields_keeps_quoted_failure_reasons(self):
        fields = gate.parse_fields('id=7724 camera="Panasonic DC-S1RM2" result=FAIL stage=preview '
                                   'reason="status=3 (io error)"')
        self.assertEqual("Panasonic DC-S1RM2", fields["camera"])
        self.assertEqual("FAIL", fields["result"])
        self.assertEqual("status=3 (io error)", fields["reason"])

    def test_any_failed_missing_or_unrun_row_fails_the_gate(self):
        manifest = write_manifest(Path("."), b"raw")
        passed = {"result": "PASS", "export_backend": "metal", "preview_ms": "1", "export_ms": "2"}
        text, ok = gate.table(manifest, {1: passed, 2: {"result": "FAIL", "reason": "SHA-256"}}, None, ["auto"])
        self.assertFalse(ok)
        self.assertIn("| 3 | Absent | 1.0 | - | #906 |", text)
        self.assertIn("Leica M11 - not published", text)
        _, ok = gate.table({"samples": manifest["samples"][:1]}, {1: passed}, None, ["auto"])
        self.assertTrue(ok)
        _, ok = gate.table({"samples": manifest["samples"][:1]}, {1: passed}, {}, ["auto"])
        self.assertFalse(ok, "a sample the device never ran must fail")

    def test_known_issues_only_annotate_and_never_excuse_a_failure(self):
        sample = {**write_manifest(Path("."), b"raw")["samples"][0], "known_issues": [923]}
        failed = {"result": "FAIL", "stage": "export", "reason": "OutOfMemoryError"}
        for end, desktop, android in (("desktop", {1: failed}, None), ("android", None, {(1, "auto"): failed})):
            with self.subTest(end=end):
                text, ok = gate.table({"samples": [sample]}, desktop, android, ["auto"])
                self.assertFalse(ok)
                self.assertIn("| #923 |", text)

    def test_force_rows_must_report_gpu_execution(self):
        row = {"result": "PASS", "preview_backend": "gles", "export_backend": "cpu"}
        self.assertEqual("FAIL", gate.enforce_force_gpu(row, "force")["result"])
        self.assertEqual("PASS", gate.enforce_force_gpu(row, "auto")["result"])
        row["export_backend"] = "gles"
        self.assertEqual("PASS", gate.enforce_force_gpu(row, "force")["result"])

    def test_android_refuses_non_isolated_apks_before_touching_the_device(self):
        with tempfile.TemporaryDirectory() as directory:
            device = FakeDevice(fake_apkanalyzer(Path(directory), "echo com.rawlab.android"))
            with self.assertRaises(SystemExit) as refused:
                gate.run_android(device, Path("app.apk"), Path("test.apk"), [], {}, ["auto"], Path(directory))
        self.assertIn("raw-gate.gradle", str(refused.exception))
        self.assertEqual([], device.calls)

    def test_every_adb_call_names_the_device(self):
        device = gate.Device("SERIAL-PLACEHOLDER")
        self.assertEqual(["-s", "SERIAL-PLACEHOLDER"], device.adb[1:])
        source = (ROOT / "scripts/release/raw_gate.py").read_text(encoding="utf-8")
        # 覆盖 "pm clear"、'pm uninstall'、("pm", "clear")、cmd package uninstall 等写法。
        self.assertNotRegex(source, re.compile(r"\b(?:pm|package)\W{0,6}(?:clear|uninstall)\b"))
        literals = re.findall(r"""["']uninstall["']""", source)
        self.assertEqual(1, len(literals), "uninstall only through uninstall_isolated")
        self.assertRegex(inspect.getsource(gate.uninstall_isolated), r"""["']uninstall["']""")


def fake_apkanalyzer(directory: Path, body: str) -> Path:
    fake = directory / "apkanalyzer"
    fake.write_text(f"#!/bin/sh\n{body}\n")
    fake.chmod(0o755)
    return fake


def words(calls: list[tuple]) -> set[str]:
    """Every word sent to adb, shell command strings split; used to pick the call a FakeDevice failure applies to."""
    return {word.strip("'\"") for call in calls for word in " ".join(call).split()}


# 用户包名不论单独出现，还是嵌在组件名、路径里，或者后面紧跟标点，都算碰到；
# 隔离包 rawgate / rawgate.test、引擎测试类名和插桩入口都不算。
USER_PACKAGE = re.compile(r"(?<![\w.])com\.rawlab\.android(?:\.test)?(?![\w.])")


def touches_user_package(calls: list[tuple]) -> list[str]:
    return [" ".join(call) for call in calls if USER_PACKAGE.search(" ".join(call))]


class FakeDevice(gate.Device):
    """Records adb calls; `failures` maps a command word (install, push, force-stop, rm, instrument, uninstall) to the
    error raised by every call that contains that word."""

    uninstall_reply = "Success\n"

    def __init__(self, apkanalyzer: Path, failures: dict[str, BaseException] | None = None):
        super().__init__("SERIAL-PLACEHOLDER")
        self.apkanalyzer, self.failures, self.calls = apkanalyzer, failures or {}, []

    def run(self, *args: str, timeout: int = 600, check: bool = True) -> str:
        self.calls.append(args)
        for word, error in self.failures.items():
            if word in words([args]):
                raise error
        if "instrument" in args:
            return ("INSTRUMENTATION_STATUS: stream=RAW_GATE id=1 preview_backend=gles export_backend=gles "
                    "result=PASS\nOK (1 test)\n")
        return self.uninstall_reply if args[0] == "uninstall" else ""


class IsolatedPackages(unittest.TestCase):
    ISOLATED_IDS = ('case "$(basename "$3")" in *test*) echo com.rawlab.android.rawgate.test;; '
                    '*) echo com.rawlab.android.rawgate;; esac')
    UNINSTALLS = [("uninstall", "com.rawlab.android.rawgate.test"), ("uninstall", "com.rawlab.android.rawgate")]

    def test_uninstall_refuses_anything_but_the_isolated_packages(self):
        device = FakeDevice(Path("unused"))
        for package in ("com.rawlab.android", "com.rawlab.android.test", "com.other.rawgate",
                        "com.rawlab.android.rawgatex", "com.rawlab.android.rawgate.test.extra"):
            with self.subTest(package=package), self.assertRaises(SystemExit):
                gate.uninstall_isolated(device, package)
        self.assertEqual([], device.calls)
        for package in ("com.rawlab.android.rawgate", "com.rawlab.android.rawgate.test"):
            gate.uninstall_isolated(device, package)
        self.assertEqual(self.UNINSTALLS[::-1], device.calls)

    def run_android(self, failures: dict[str, BaseException] | None = None, sample_path: str | None = None) -> FakeDevice:
        """Run the Android gate on a fake device; returns it even when run_android raises."""
        sample = {"id": 1, "file": "good.raw", "bytes": 3, "sha256": "0" * 64, "megapixels": 1.0}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            device = FakeDevice(fake_apkanalyzer(root, self.ISOLATED_IDS), failures)
            device.escaped = None
            try:
                gate.run_android(device, root / "app.apk", root / "test.apk", [sample],
                                 {1: sample_path or root / "good.raw"}, ["auto", "force"], root)
            except BaseException as error:  # noqa: BLE001 - the caller asserts which error escaped
                device.escaped = error
        return device

    def assert_cleaned_up(self, device: FakeDevice, original: BaseException | None) -> None:
        self.assertIs(original, device.escaped, "the original error must not be masked by cleanup")
        self.assertEqual(self.UNINSTALLS, device.calls[-2:], "both isolated packages must be uninstalled")
        self.assertEqual([], touches_user_package(device.calls), "the user's RawLab must never be touched")

    def test_user_package_matcher_sees_embedded_names_and_ignores_the_isolated_ones(self):
        for command in ("uninstall com.rawlab.android", "shell pm path com.rawlab.android.test",
                        "shell am start -n com.rawlab.android/.MainActivity",
                        "shell rm -rf /data/data/com.rawlab.android/cache",
                        "shell am force-stop com.rawlab.android;true", "shell 'am force-stop com.rawlab.android.test'"):
            with self.subTest(command=command):
                self.assertEqual(1, len(touches_user_package([(command,)])))
        for command in ("uninstall com.rawlab.android.rawgate", "uninstall com.rawlab.android.rawgate.test",
                        "shell am instrument -w -r -e class com.rawlab.android.engine.RawGateInstrumentedTest "
                        "com.rawlab.android.rawgate.test/androidx.test.runner.AndroidJUnitRunner"):
            with self.subTest(command=command):
                self.assertEqual([], touches_user_package([(command,)]))

    def test_isolated_packages_are_removed_after_every_run(self):
        cases = ((None, None),
                 ("install", subprocess.CalledProcessError(1, "adb install")),
                 ("push", RuntimeError("push failed")),
                 ("instrument", subprocess.TimeoutExpired("adb shell am instrument", 3600)))
        for word, error in cases:
            with self.subTest(fail_on=word):
                self.assert_cleaned_up(self.run_android({word: error} if word else None), error)

    def test_failing_cleanup_steps_neither_mask_the_original_error_nor_skip_the_uninstalls(self):
        original = RuntimeError("push failed")
        for step in ("force-stop", "rm"):
            with self.subTest(step=step):
                timeout = subprocess.TimeoutExpired(f"adb shell {step}", 600)
                self.assert_cleaned_up(self.run_android({"push": original, step: timeout}), original)
        with self.subTest(step="force-stop after a run without errors"):
            # 样片缺失时不进循环，finally 的 force-stop 是第一次 force-stop：清理失败本身不应让运行抛错。
            device = self.run_android({"force-stop": subprocess.TimeoutExpired("adb", 600)}, "sample missing")
            self.assert_cleaned_up(device, None)

    def test_a_failed_uninstall_does_not_skip_the_next_one_or_mask_the_original_error(self):
        original = subprocess.TimeoutExpired("adb shell am instrument", 3600)
        device = self.run_android({"instrument": original, "uninstall": subprocess.TimeoutExpired("adb uninstall", 300)})
        self.assert_cleaned_up(device, original)

class CleanupHint(unittest.TestCase):
    """Cleanup problems are repeated after the verdict line, where the reader looks, and never change the verdict."""

    def run_main(self, failures: dict[str, BaseException] | None = None,
                 uninstall_reply: str = "Success\n") -> tuple[int, list[str]]:
        manifest = write_manifest(Path("."), b"raw")
        manifest["samples"] = manifest["samples"][:1]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "good.raw").write_bytes(b"raw")
            device = FakeDevice(fake_apkanalyzer(root, IsolatedPackages.ISOLATED_IDS), failures)
            device.uninstall_reply = uninstall_reply
            output = io.StringIO()
            with mock.patch.object(gate, "load_manifest", return_value=manifest), \
                    mock.patch.object(gate, "Device", lambda serial: device), \
                    contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()):
                code = gate.main(["--android", "SERIAL-PLACEHOLDER", "--app-apk", str(root / "app.apk"),
                                  "--test-apk", str(root / "test.apk"), "--samples", str(root), "--out", str(root / "out")])
        return code, output.getvalue().rstrip().splitlines()

    def test_clean_run_ends_with_the_verdict(self):
        code, lines = self.run_main()
        self.assertEqual((gate.EXIT_PARTIAL, "raw gate: PARTIAL (android only)"), (code, lines[-1]))

    def test_cleanup_failures_are_listed_after_the_verdict_without_changing_it(self):
        cases = {"uninstall timeout": ({"uninstall": subprocess.TimeoutExpired("adb uninstall", 300)}, "Success\n"),
                 "uninstall refused": (None, "Failure [DELETE_FAILED_INTERNAL_ERROR]\n")}
        for name, (failures, reply) in cases.items():
            with self.subTest(name):
                code, lines = self.run_main(failures, reply)
                self.assertEqual(gate.EXIT_PARTIAL, code, "cleanup problems must not change the exit code")
                self.assertEqual("raw gate: PARTIAL (android only)", lines[-2])
                hint = lines[-1]
                self.assertIn("raw gate cleanup incomplete", hint)
                for package in gate.ISOLATED_PACKAGES:
                    self.assertIn(f"uninstall {package}:", hint)
                    self.assertIn(f"adb -s SERIAL-PLACEHOLDER uninstall {package}", hint)
                self.assertIn(f"adb -s SERIAL-PLACEHOLDER shell rm -rf {gate.REMOTE_DIR}", hint)

class Verdict(unittest.TestCase):
    """main() end to end with cmake/ctest and the device faked, so only the script's own verdict is under test."""

    def run_gate(self, manifest: dict, present: dict[str, bytes], android_modes: str | None = None) -> tuple[int, str]:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            samples, build = root / "samples", root / "build"
            samples.mkdir()
            build.mkdir()
            for name, payload in present.items():
                (samples / name).write_bytes(payload)

            def fake_run(cmd, **kwargs):
                stdout = ""
                if cmd[0] == "ctest":
                    # ctest 一律报通过：缺样片或校验不符的失败只能来自脚本自己的核对。
                    stdout = "\n".join(
                        f"RAW_GATE id={s['id']} preview_backend=metal export_backend=metal preview_ms=1 export_ms=2 "
                        f"result=PASS\n{n}/9 Test #{n}: raw_gate_{s['id']} ......   Passed    0.10 sec"
                        for n, s in enumerate(manifest["samples"], 1))
                return subprocess.CompletedProcess(cmd, 0, stdout, "")

            def fake_android(device, app, test, samples_, paths, modes, out):
                row = {"result": "PASS", "preview_backend": "gles", "export_backend": "gles"}
                return {(s["id"], m): dict(row) for s in samples_ for m in modes}

            argv = ["--desktop-build", str(build), "--samples", str(samples), "--out", str(root / "out")]
            if android_modes is not None:
                argv += ["--android", "SERIAL-PLACEHOLDER", "--app-apk", "a.apk", "--test-apk", "t.apk",
                         "--modes", android_modes]
            output = io.StringIO()
            with mock.patch.object(gate, "load_manifest", return_value=manifest), \
                    mock.patch.object(gate.subprocess, "run", fake_run), \
                    mock.patch.object(gate, "Device", lambda serial: FakeDevice(Path("unused"))), \
                    mock.patch.object(gate, "run_android", fake_android), contextlib.redirect_stdout(output):
                code = gate.main(argv)
        return code, output.getvalue()

    def one_good_sample(self) -> dict:
        manifest = write_manifest(Path("."), b"raw")
        manifest["samples"] = manifest["samples"][:1]
        return manifest

    def test_not_covered_bodies_alone_do_not_fail_the_gate(self):
        code, text = self.run_gate(self.one_good_sample(), {"good.raw": b"raw"}, "auto,force")
        self.assertEqual(gate.EXIT_PASS, code, text)
        self.assertIn("Not covered (no public sample; not part of the verdict): Leica M11 - not published", text)
        self.assertTrue(text.rstrip().endswith("raw gate: PASS"), text)

    def test_partial_runs_never_report_pass(self):
        for modes, scope in ((None, "desktop only"), ("auto", "android modes: auto")):
            with self.subTest(modes=modes):
                code, text = self.run_gate(self.one_good_sample(), {"good.raw": b"raw"}, modes)
                self.assertEqual(gate.EXIT_PARTIAL, code, text)
                self.assertNotEqual(0, code)
                self.assertTrue(text.rstrip().endswith(f"raw gate: PARTIAL ({scope})"), text)
        self.assertEqual(("raw gate: PARTIAL (android only; android modes: auto,cpu)", gate.EXIT_PARTIAL),
                         gate.verdict(True, False, True, ["auto", "cpu"]))
        self.assertEqual(("raw gate: FAIL (desktop only)", gate.EXIT_FAIL), gate.verdict(False, True, False, []))

    def test_manifest_sample_missing_or_mismatched_locally_still_fails(self):
        for extra, files, reason in ((3, {}, "sample missing"), (2, {"bad.raw": b"raw"}, "SHA-256")):
            with self.subTest(sample=extra):
                manifest = write_manifest(Path("."), b"raw")
                manifest["samples"] = [s for s in manifest["samples"] if s["id"] in (1, extra)]
                code, text = self.run_gate(manifest, {"good.raw": b"raw", **files}, "auto,force")
                self.assertEqual(gate.EXIT_FAIL, code, text)
                self.assertIn(reason, text)
                self.assertTrue(text.rstrip().endswith("raw gate: FAIL"), text)

    def test_staging_links_are_removed_even_when_a_run_raises(self):
        with tempfile.TemporaryDirectory() as directory, \
                mock.patch.object(gate, "load_manifest", return_value=self.one_good_sample()), \
                mock.patch.object(gate, "run_desktop", side_effect=RuntimeError("ctest crashed")):
            root = Path(directory)
            (root / "good.raw").write_bytes(b"raw")
            with self.assertRaises(RuntimeError):
                gate.main(["--desktop-build", str(root), "--samples", str(root), "--out", str(root / "out")])
            self.assertTrue((root / "out").is_dir())
            self.assertFalse((root / "out/samples").exists(), "staging symlinks must not outlive a failed run")


if __name__ == "__main__":
    unittest.main()
