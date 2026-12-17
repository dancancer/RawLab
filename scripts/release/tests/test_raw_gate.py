"""Release RAW gate: the sample manifest, CTest registration and pass/fail reporting never hide a sample."""
import contextlib
import hashlib
import importlib.util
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
        cmake = (ROOT / "lutools/CMakeLists.txt").read_text(encoding="utf-8")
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

    def test_force_rows_must_report_gpu_execution(self):
        row = {"result": "PASS", "preview_backend": "gles", "export_backend": "cpu"}
        self.assertEqual("FAIL", gate.enforce_force_gpu(row, "force")["result"])
        self.assertEqual("PASS", gate.enforce_force_gpu(row, "auto")["result"])
        row["export_backend"] = "gles"
        self.assertEqual("PASS", gate.enforce_force_gpu(row, "force")["result"])

    def test_android_refuses_non_isolated_apks_before_touching_the_device(self):
        class FakeDevice:
            calls = []
            def run(self, *args, **kwargs): self.calls.append(args); return ""
            def shell(self, *args, **kwargs): self.calls.append(args); return ""
        with tempfile.TemporaryDirectory() as directory:
            fake = Path(directory) / "apkanalyzer"
            fake.write_text("#!/bin/sh\necho com.rawlab.android\n")
            fake.chmod(0o755)
            device = FakeDevice()
            device.apkanalyzer = fake
            with self.assertRaises(SystemExit) as refused:
                gate.run_android(device, Path("app.apk"), Path("test.apk"), [], {}, ["auto"], Path(directory))
        self.assertIn("raw-gate.gradle", str(refused.exception))
        self.assertEqual([], device.calls)

    def test_every_adb_call_names_the_device(self):
        device = gate.Device("HA1ZKK0Q")
        self.assertEqual(["-s", "HA1ZKK0Q"], device.adb[1:])
        source = (ROOT / "scripts/release/raw_gate.py").read_text(encoding="utf-8")
        self.assertNotRegex(source, re.compile(r"\buninstall\b|pm clear"))


class Verdict(unittest.TestCase):
    """main() end to end with cmake/ctest faked, so only the script's own verdict is under test."""

    def run_gate(self, manifest: dict, present: dict[str, bytes]) -> tuple[int, str]:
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

            output = io.StringIO()
            with mock.patch.object(gate, "load_manifest", return_value=manifest), \
                    mock.patch.object(gate.subprocess, "run", fake_run), contextlib.redirect_stdout(output):
                code = gate.main(["--desktop-build", str(build), "--samples", str(samples),
                                  "--out", str(root / "out")])
        return code, output.getvalue()

    def test_not_covered_bodies_alone_do_not_fail_the_gate(self):
        manifest = write_manifest(Path("."), b"raw")
        manifest["samples"] = manifest["samples"][:1]
        code, text = self.run_gate(manifest, {"good.raw": b"raw"})
        self.assertEqual(0, code, text)
        self.assertIn("Not covered (no public sample; not part of the verdict): Leica M11 - not published", text)
        self.assertIn("raw gate: PASS", text)

    def test_manifest_sample_missing_or_mismatched_locally_still_fails(self):
        for extra, files, reason in ((3, {}, "sample missing"), (2, {"bad.raw": b"raw"}, "SHA-256")):
            with self.subTest(sample=extra):
                manifest = write_manifest(Path("."), b"raw")
                manifest["samples"] = [s for s in manifest["samples"] if s["id"] in (1, extra)]
                code, text = self.run_gate(manifest, {"good.raw": b"raw", **files})
                self.assertEqual(1, code, text)
                self.assertIn(reason, text)
                self.assertIn("raw gate: FAIL", text)


if __name__ == "__main__":
    unittest.main()
