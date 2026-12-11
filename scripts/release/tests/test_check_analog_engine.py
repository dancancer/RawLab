"""check_analog_engine.py: 引擎产物里的构建标记必须是官方构建且根公钥一致。"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[3]
SCRIPT = ROOT / "scripts/release/check_analog_engine.py"
HEADER = ROOT / "lutools/include/sony2fuji/ffi/analog_extension.h"
sys.path.insert(0, str(ROOT / "scripts/release"))
import check_analog_engine  # noqa: E402

ROOTS = "root-a:" + "a" * 64 + ",root-b:" + "b" * 64
PREFIX = b"RAWLAB-ANALOG-BUILD-V1|"


def marker(official="1", roots=ROOTS):
    return PREFIX + f"official={official}|roots={roots}|".encode() + b"\0"


class CheckAnalogEngineTests(unittest.TestCase):
    def setUp(self):
        self._dir = tempfile.TemporaryDirectory(prefix="analog engine ")
        self.addCleanup(self._dir.cleanup)
        self.dir = Path(self._dir.name)

    def write(self, data, name="librawlab_analog.bin"):
        path = self.dir / name
        path.write_bytes(data)
        return path

    def run_script(self, *args):
        result = subprocess.run([sys.executable, str(SCRIPT), *map(str, args)], capture_output=True, text=True)
        return result.returncode, result.stdout + result.stderr

    def test_official_marker_passes(self):
        path = self.write(b"xx" + marker() + b"yy")
        code, out = self.run_script("--expect", "official", "--roots", ROOTS, path)
        self.assertEqual(code, 0, out)
        self.assertIn(f"PASS {path}: official=1 roots={ROOTS}", out)

    def test_dev_marker_rejected_for_official(self):
        path = self.write(marker(official="0"))
        code, out = self.run_script("--expect", "official", "--roots", ROOTS, path)
        self.assertEqual(code, 1)
        self.assertIn("expected an official build, found official=0", out)

    def test_roots_mismatch_rejected(self):
        path = self.write(marker(roots="root-a:" + "c" * 64))
        code, out = self.run_script("--expect", "official", "--roots", ROOTS, path)
        self.assertEqual(code, 1)
        self.assertIn("root keys differ from RAWLAB_ANALOG_ROOT_PUBKEYS", out)

    def test_official_requires_roots_argument(self):
        path = self.write(marker())
        code, _ = self.run_script("--expect", "official", path)
        self.assertNotEqual(code, 0)

    def test_missing_marker_rejected(self):
        path = self.write(b"nothing here")
        code, out = self.run_script("--expect", "dev", path)
        self.assertEqual(code, 1)
        self.assertIn("no Analog build marker", out)

    def test_duplicate_marker_rejected(self):
        path = self.write(marker() + b"zz" + marker())
        code, out = self.run_script("--expect", "official", "--roots", ROOTS, path)
        self.assertEqual(code, 1)
        self.assertIn("multiple Analog build markers", out)

    def test_malformed_marker_rejected(self):
        path = self.write(PREFIX + b"official=1|\0")
        code, out = self.run_script("--expect", "dev", path)
        self.assertEqual(code, 1)
        self.assertIn("malformed Analog build marker", out)

    def test_dev_expectation_passes_dev_marker(self):
        path = self.write(marker(official="0", roots=""))
        code, out = self.run_script("--expect", "dev", path)
        self.assertEqual(code, 0, out)
        self.assertIn("official=0", out)

    def test_dev_expectation_rejects_official_marker(self):
        path = self.write(marker())
        code, _ = self.run_script("--expect", "dev", path)
        self.assertEqual(code, 1)

    def test_apk_member_target(self):
        apk = self.dir / "app.apk"
        with zipfile.ZipFile(apk, "w") as archive:
            archive.writestr("lib/arm64-v8a/librawlab_analog.so", b"xx" + marker() + b"yy")
        member = "lib/arm64-v8a/librawlab_analog.so"
        code, out = self.run_script("--expect", "official", "--roots", ROOTS, f"{apk}!{member}")
        self.assertEqual(code, 0, out)
        code, out = self.run_script("--expect", "official", "--roots", ROOTS, f"{apk}!lib/x86_64/librawlab_analog.so")
        self.assertEqual(code, 1)
        self.assertIn(f"missing lib/x86_64/librawlab_analog.so in {apk}", out)

    def test_prefix_matches_header(self):
        match = re.search(r'#define\s+RAWLAB_ANALOG_BUILD_MARKER_PREFIX\s+"([^"]*)"', HEADER.read_text())
        self.assertIsNotNone(match)
        self.assertEqual(match.group(1).encode(), check_analog_engine.MARKER_PREFIX)


if __name__ == "__main__":
    unittest.main()
