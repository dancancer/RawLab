"""Tests for source_archive.py. Nothing uses the network; the archive tests run in a small repository of their own."""
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import source_archive  # noqa: E402


def tracked(*patterns):
    listed = subprocess.run(["git", "-C", str(source_archive.ROOT), "ls-files", *patterns], check=True, text=True,
                            stdout=subprocess.PIPE).stdout
    return [name for name in listed.splitlines() if "/tests/" not in name]


class PinTests(unittest.TestCase):
    def test_every_archive_that_a_build_script_compiles_is_listed(self):
        """CMake pins only sources; shell scripts fetch sources with a function called fetch, binaries in other ways."""
        used = {}
        for patterns, pin in ((("*.cmake", "*CMakeLists.txt"), r"(?i)(?<![0-9a-f])([0-9a-f]{64})(?![0-9a-f])"),
                              (("*.sh",), r"(?im)^\s*\w*fetch\w* \S+ [\"']?([0-9a-f]{64})\b")):
            for name in tracked(*patterns):
                text = (source_archive.ROOT / name).read_text(encoding="utf-8")
                self.assertNotRegex(text, r"\bGIT_REPOSITORY\b", f"{name}: this test finds only archives with a SHA-256")
                for sha256 in re.findall(pin, text):
                    used.setdefault(sha256.lower(), name)
        listed = {pin.sha256 for pin in [*source_archive.pins().values(), source_archive.DNG_SDK]}
        self.assertEqual({sha: name for sha, name in used.items() if sha not in listed}, {},
                         "add these archives to SCRIPT_PINS in scripts/release/source_archive.py")
        old = [name for name, pin in source_archive.SCRIPT_PINS.items() if pin.sha256 not in used]
        self.assertEqual(old, [], "no build script uses these any more")

    def test_manifests_are_read_with_the_names_that_the_builds_use(self):
        names = set(source_archive.pins())
        self.assertLessEqual({"LibRaw-0.22.2.tar.gz", "libultrahdr-v2.0.2.tar.gz", "libjpeg-turbo-3.1.3.tar.gz",
                              "libheif-1.23.7.tar.gz", "glib-2.84.4.tar.xz"}, names)
        self.assertFalse([name for name in names if name.endswith(".whl")])


    def test_sources_of_ready_made_programs_fit_the_versions_in_the_packages(self):
        groups = json.loads((source_archive.ROOT / "scripts/release/binary-sources.json").read_text())
        for folder, group in groups.items():
            for name, pin in group["pinned_in"].items():
                with self.subTest(folder, file=name):
                    self.assertIn(pin, (source_archive.ROOT / name).read_text(encoding="utf-8"),
                                  "this version changed; its sources must change with it")
        self.assertEqual(len(source_archive.binary_pins()), sum(len(group["sources"]) for group in groups.values()))


class ArchiveTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.tmp = Path(folder.name)
        self.repo = self.tmp / "repo"
        (self.repo / "Shared").mkdir(parents=True)
        (self.repo / "Shared/version.json").write_text(json.dumps({"version": "9.8.7"}))
        (self.repo / "scripts/release").mkdir(parents=True)
        (self.repo / "scripts/release/binary-sources.json").write_text("{}")
        self.git("init", "-q")
        self.git("add", ".")
        self.git("-c", "user.name=t", "-c", "user.email=t@example.invalid", "commit", "-q", "-m", "first")
        self.library = self.tmp / "lib-1.0.tar.gz"
        self.library.write_bytes(b"library source")
        pin = source_archive.Pin("https://example.invalid/lib-1.0.tar.gz", "0" * 64)
        for name, value in (("ROOT", self.repo), ("pins", lambda: {"lib-1.0.tar.gz": pin}), ("binary_pins", dict),
                            ("shared_cache", lambda: self.tmp / "cache"), ("fetch", lambda *_: self.library)):
            patch = mock.patch.object(source_archive, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def git(self, *args):
        return subprocess.run(["git", "-C", str(self.repo), *args], check=True, stdout=subprocess.PIPE).stdout

    def build(self, name):
        with mock.patch.object(sys, "argv", ["source_archive.py", str(self.tmp / name)]), mock.patch("builtins.print"):
            source_archive.main()
        self.assertEqual([path.name for path in (self.tmp / name).iterdir()], ["RawLab-9.8.7-source.tar.gz"])
        return self.tmp / name / "RawLab-9.8.7-source.tar.gz"

    def test_archive_holds_the_commit_and_the_dependency_sources(self):
        (self.repo / "untracked.txt").write_text("not part of the release")
        archive = self.build("out")
        with tarfile.open(archive) as tar:
            files = {entry.name: tar.extractfile(entry).read() for entry in tar if entry.isfile()}
            self.assertEqual(tar.pax_headers["comment"], self.git("rev-parse", "HEAD").decode().strip())
        self.assertEqual({name for name in files if "/dependency-sources/" in name},
                         {"RawLab-9.8.7/dependency-sources/README.md",
                          "RawLab-9.8.7/dependency-sources/lib-1.0.tar.gz"})
        self.assertIn("RawLab-9.8.7/Shared/version.json", files)
        self.assertNotIn("RawLab-9.8.7/untracked.txt", files)
        self.assertEqual(files["RawLab-9.8.7/dependency-sources/lib-1.0.tar.gz"], b"library source")
        self.assertIn(b"https://example.invalid/lib-1.0.tar.gz", files["RawLab-9.8.7/dependency-sources/README.md"])

    def test_same_commit_gives_the_same_archive(self):
        self.assertEqual(self.build("first").read_bytes(), self.build("second").read_bytes())

    def test_changed_checkout_is_refused(self):
        (self.repo / "Shared/version.json").write_text(json.dumps({"version": "9.9.9"}))
        with self.assertRaisesRegex(SystemExit, "changed files"):
            self.build("out")
        self.assertFalse((self.tmp / "out").exists())


if __name__ == "__main__":
    unittest.main()
