"""Tests for RawLabLinux/Packaging/collect_sources.py. Launchpad is a local folder here; nothing uses the network."""

from __future__ import annotations

import contextlib
import hashlib
import http.server
import io
from pathlib import Path
import sys
import tarfile
import tempfile
import threading
import unittest
from unittest import mock


sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "Packaging"))
import collect_sources  # noqa: E402


# As make_appdir.py writes it, with an epoch, "~", "+" and one source package behind two libraries.
SOURCES = """Files from Ubuntu packages, and where their source code is. Packaging changes only the library search
path (RUNPATH) of these files. ThirdPartyNotices.md lists the sources of everything else.

libcom-err2 1.47.0-2.4~exp1ubuntu4.1
  https://launchpad.net/ubuntu/+source/e2fsprogs/1.47.0-2.4~exp1ubuntu4.1
  lib/libcom_err.so.2
libgphoto2-6t64 2.5.31-2.1ubuntu1.3
  https://launchpad.net/ubuntu/+source/libgphoto2/2.5.31-2.1ubuntu1.3
  lib/libgphoto2/canon.so
  lib/libgphoto2.so.6
libgphoto2-port12t64 2.5.31-2.1ubuntu1.3
  https://launchpad.net/ubuntu/+source/libgphoto2/2.5.31-2.1ubuntu1.3
  lib/libgphoto2_port.so.12
libusb-1.0-0 2:1.0.27-1
  https://launchpad.net/ubuntu/+source/libusb-1.0/2:1.0.27-1
  lib/libusb-1.0.so.0
libxml2 2.9.14+dfsg-1.3ubuntu3.10
  https://launchpad.net/ubuntu/+source/libxml2/2.9.14+dfsg-1.3ubuntu3.10
  lib/libxml2.so.2
"""
LIBUSB = """Files from Ubuntu packages.

libusb-1.0-0 2:1.0.27-1
  https://launchpad.net/ubuntu/+source/libusb-1.0/2:1.0.27-1
  lib/libusb-1.0.so.0
"""


class CollectSourcesTests(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.tmp = Path(folder.name)
        self.caches = [self.tmp / "cache", self.tmp / "core-cache"]
        self.doc = self.tmp / "doc"
        core = self.doc / "licenses/core"
        core.mkdir(parents=True)
        for name in ("LICENSE", "ThirdPartyNotices.md", "licenses/SOURCES.txt", "licenses/core/OpenCV-LICENSE"):
            (self.doc / name).touch()
        (core / "X3F-Dependencies.txt").write_text("adler2 2.0.1 (0BSD OR MIT OR Apache-2.0)\n\ntext\n")
        (self.doc / "licenses/SOURCES.txt").write_text(SOURCES)

    def stops_with(self, *words: str):
        return self.assertRaisesRegex(SystemExit, "(?s)" + ".*".join(words))

    def publish_libusb(self, content: bytes = b"source", version: str = "2:1.0.27-1") -> None:
        """A Launchpad folder with one source package; its .dsc promises the checksum of b"source"."""
        folder = self.tmp / "launchpad/libusb-1.0/2:1.0.27-1"
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "libusb-1.0_1.0.27.orig.tar.bz2").write_bytes(content)
        (folder / "libusb-1.0_1.0.27-1.dsc").write_text(
            "-----BEGIN PGP SIGNED MESSAGE-----\nHash: SHA512\n\nFormat: 3.0 (quilt)\nSource: libusb-1.0\n"
            f"Version: {version}\nChecksums-Sha1:\n {'0' * 40} 6 libusb-1.0_1.0.27.orig.tar.bz2\nChecksums-Sha256:\n"
            f" {hashlib.sha256(b'source').hexdigest()} 6 libusb-1.0_1.0.27.orig.tar.bz2\nFiles:\n"
            f" {'0' * 32} 6 libusb-1.0_1.0.27.orig.tar.bz2\n\n-----BEGIN PGP SIGNATURE-----\n")
        patch = mock.patch.object(collect_sources, "LAUNCHPAD", (self.tmp / "launchpad").as_uri())
        patch.start()
        self.addCleanup(patch.stop)
        (self.doc / "licenses/SOURCES.txt").write_text(LIBUSB)

    def test_sources_list_is_grouped_by_source_package_and_exact_version(self) -> None:
        self.assertEqual(collect_sources.parse_sources(SOURCES), {
            ("e2fsprogs", "1.47.0-2.4~exp1ubuntu4.1"): ["lib/libcom_err.so.2"],
            ("libgphoto2", "2.5.31-2.1ubuntu1.3"):
                ["lib/libgphoto2/canon.so", "lib/libgphoto2.so.6", "lib/libgphoto2_port.so.12"],
            ("libusb-1.0", "2:1.0.27-1"): ["lib/libusb-1.0.so.0"],
            ("libxml2", "2.9.14+dfsg-1.3ubuntu3.10"): ["lib/libxml2.so.2"],
        })

    def test_sources_list_in_another_form_stops(self) -> None:
        for text in (SOURCES.replace("https://launchpad.net/ubuntu/+source/libxml2", "https://example.org/libxml2"),
                     SOURCES + "libfoo\n", "header\n\n"):
            with self.subTest(text=text[-40:]), self.stops_with("SOURCES.txt"):
                collect_sources.parse_sources(text)

    def test_known_parts_pass(self) -> None:
        collect_sources.check_known(self.doc)

    def test_each_kind_of_unknown_part_stops_with_its_name(self) -> None:
        crates = self.doc / "licenses/core/X3F-Dependencies.txt"
        (self.doc / "NewRuntime-LICENSE").touch()
        (self.doc / "licenses/snap").mkdir()
        (self.doc / "licenses/core/libnew").mkdir()
        (self.doc / "licenses/SOURCES.txt").write_text(SOURCES.replace("/+source/libxml2/", "/+source/libfoo/"))
        crates.write_text(crates.read_text() + "newcrate 1.2.3 (MPL-2.0)\n")
        with self.stops_with("NewRuntime-LICENSE", "Rust crate newcrate 1.2.3", "Ubuntu source package libfoo",
                             "licenses/core/libnew", "licenses/snap"):
            collect_sources.check_known(self.doc)

    def test_rust_crate_without_a_declared_licence_stops(self) -> None:
        crates = self.doc / "licenses/core/X3F-Dependencies.txt"
        crates.write_text(crates.read_text() + "fileonly 1.2.3 (None)\nblank 2.0.0 ()\n")
        with self.stops_with("Rust crate blank 2.0.0", "Rust crate fileonly 1.2.3"):
            collect_sources.check_known(self.doc)

    def test_other_library_from_a_partly_permissive_package_stops(self) -> None:
        (self.doc / "licenses/SOURCES.txt").write_text(
            SOURCES.replace("  lib/libcom_err.so.2\n", "  lib/libcom_err.so.2\n  lib/libext2fs.so.2\n"))
        with self.stops_with("lib/libext2fs.so.2 from the Ubuntu source package e2fsprogs"):
            collect_sources.check_known(self.doc)

    def test_download_that_ends_early_is_tried_again(self) -> None:
        """Once with a length that is not reached, once in chunks without the last one, then complete."""
        answers = [b"Content-Length: 6\r\n\r\nsou", b"Transfer-Encoding: chunked\r\n\r\n3\r\nsou\r\n",
                   b"Content-Length: 6\r\n\r\nsource"]

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self) -> None:
                self.wfile.write(b"HTTP/1.1 200 OK\r\nConnection: close\r\n" + answers.pop(0))

            def log_message(self, *args) -> None:
                pass

        server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        with mock.patch.object(collect_sources.time, "sleep"):
            collect_sources.download(f"http://127.0.0.1:{server.server_port}/a.tar", self.tmp / "a.tar")
        self.assertEqual((self.tmp / "a.tar").read_bytes(), b"source")
        self.assertEqual(answers, [])

    def test_ubuntu_source_comes_with_its_dsc_and_only_when_required(self) -> None:
        self.publish_libusb()
        permissive = "\n".join(SOURCES.splitlines()[-3:]) + "\n"  # libxml2 is not on this Launchpad.
        (self.doc / "licenses/SOURCES.txt").write_text(LIBUSB + permissive)
        [part] = collect_sources.add_ubuntu(self.doc, self.caches)
        self.assertEqual((part.folder, part.used), ("ubuntu/libusb-1.0", ["lib/libusb-1.0.so.0"]))
        self.assertEqual([path.name for path in part.files],
                         ["libusb-1.0_1.0.27-1.dsc", "libusb-1.0_1.0.27.orig.tar.bz2"])

    def test_archive_that_differs_from_the_dsc_stops(self) -> None:
        self.publish_libusb(content=b"tampered")
        with self.stops_with("checksum mismatch", "libusb-1.0_1.0.27.orig.tar.bz2"):
            collect_sources.add_ubuntu(self.doc, self.caches)
        self.assertFalse((self.caches[0] / "libusb-1.0_1.0.27.orig.tar.bz2").exists())

    def test_dsc_of_another_version_stops(self) -> None:
        self.publish_libusb(version="2:1.0.26-1")
        with self.stops_with("is not the source of libusb-1.0 2:1.0.27-1"):
            collect_sources.add_ubuntu(self.doc, self.caches)

    def test_dsc_that_ends_inside_its_list_stops(self) -> None:
        self.publish_libusb()
        dsc = self.tmp / "launchpad/libusb-1.0/2:1.0.27-1/libusb-1.0_1.0.27-1.dsc"
        listed = dsc.read_text().split("Files:")[0]
        for text in (listed, listed + f" {'0' * 64} 6 libusb-1.0_1.0.27-1.deb"):
            dsc.write_text(text)
            with self.subTest(text=text[-30:]), self.stops_with("has no complete SHA-256 list"):
                collect_sources.add_ubuntu(self.doc, self.caches)

    def test_cached_file_is_used_only_with_the_right_checksum(self) -> None:
        remote = self.tmp / "a.tar"
        remote.write_bytes(b"good")
        good = hashlib.sha256(b"good").hexdigest()
        for folder in self.caches:
            folder.mkdir()
        (self.caches[1] / "a.tar").write_bytes(b"good")
        self.assertEqual(collect_sources.fetch("file:///missing/a.tar", good, self.caches), self.caches[1] / "a.tar")
        (self.caches[1] / "a.tar").write_bytes(b"old")
        self.assertEqual(collect_sources.fetch(remote.as_uri(), good, self.caches), self.caches[0] / "a.tar")

    def test_package_from_another_checkout_stops(self) -> None:
        (self.doc / "licenses/core/libheif").mkdir()
        (self.doc / "ThirdPartyNotices.md").write_text("| libheif 1.0.0 | LGPL-3.0-or-later |\n")
        with self.stops_with("this checkout builds libheif"):
            collect_sources.add_core(self.doc, self.caches)

    def test_copyleft_core_library_without_a_pin_stops(self) -> None:
        (self.doc / "licenses/core/libnew").mkdir()
        with mock.patch.dict(collect_sources.CORE, libnew="LGPL-3.0-or-later"), self.stops_with("libnew"):
            collect_sources.add_core(self.doc, self.caches)

    def test_pins_in_this_checkout_match_the_tables(self) -> None:
        """An update of ONNX Runtime, the launcher or Qt must fail here, not on release day."""
        packaging = collect_sources.ROOT / "RawLabLinux/Packaging"
        for text in (packaging / "licenses").glob("*"):
            (self.doc / "licenses" / text.name).symlink_to(text)
        (self.doc / "ONNX-Runtime-LICENSE").touch()
        for name in ("LibRaw-LICENSE.LGPL", "libheif", "libde265"):
            (self.doc / "licenses/core" / name).touch()
        notices = (collect_sources.ROOT / "RawLabLinux/ThirdPartyNotices.md").read_text(encoding="utf-8")
        (self.doc / "ThirdPartyNotices.md").write_text(notices, encoding="utf-8")

        launcher = self.tmp / "type2-runtime.tar.gz"
        script = "".join(f'wget {url}\necho "{"0" * 64}  file" | sha256sum -c -\n' for url in (
            "https://github.com/libfuse/libfuse/releases/download/fuse-3.15.0/fuse-3.15.0.tar.xz",
            '"https://github.com/vasi/squashfuse/archive/0.5.2.tar.gz"')).encode()
        [tag] = collect_sources.LAUNCHER_SHA256
        with tarfile.open(launcher, "w:gz") as tar:
            entry = tarfile.TarInfo(f"type2-runtime-{tag}/scripts/common/install-dependencies.sh")
            entry.size = len(script)
            tar.addfile(entry, io.BytesIO(script))

        def fetch(url: str, sha256: str, caches: list[Path], name: str = "") -> Path:
            self.assertRegex(sha256, "^[0-9a-f]{64}$")
            return launcher if name.startswith("type2-runtime") else Path(name or url.rsplit("/", 1)[1])

        with mock.patch.object(collect_sources, "fetch", fetch):
            files = {part.folder: [path.name for path in part.files]
                     for add in (collect_sources.add_qt, collect_sources.add_core, collect_sources.add_ai_runtime,
                                 collect_sources.add_launcher)
                     for part in add(self.doc, self.caches)}
        self.assertEqual(set(files), {"qt", "core/LibRaw", "core/libheif", "core/libde265", "onnxruntime",
                                      "appimage-launcher"})
        self.assertEqual(files["appimage-launcher"][1:], ["fuse-3.15.0.tar.xz", "squashfuse-0.5.2.tar.gz"])

    def test_same_files_give_the_same_archive(self) -> None:
        first, second = self.tmp / "1/a.tar", self.tmp / "2/a.tar"
        contents = {"ubuntu/b.tar": b"b", "README.md": b"text", "qt/a.tar": b"a"}
        for archive, names in ((first, list(contents)), (second, list(reversed(contents)))):
            archive.parent.mkdir()
            files = {}
            for name in names:
                source = archive.parent / name.replace("/", "-")
                source.write_bytes(contents[name])
                source.chmod(0o600 if archive == first else 0o755)
                files[name] = source
            files["README.md"] = contents["README.md"]
            collect_sources.write_archive(archive, "top", files)
        self.assertEqual(first.read_bytes(), second.read_bytes())
        with tarfile.open(first) as tar:
            self.assertEqual(tar.getnames(), ["top/README.md", "top/qt/a.tar", "top/ubuntu/b.tar"])
            self.assertEqual({(entry.uid, entry.uname, entry.mode, entry.mtime) for entry in tar},
                             {(0, "", 0o644, 315532800)})

    def test_other_file_name_stops_before_anything_runs(self) -> None:
        with mock.patch.object(sys, "argv", ["collect_sources.py", "RawLab.AppImage", str(self.tmp)]), \
                contextlib.redirect_stdout(io.StringIO()), self.stops_with("RawLab.AppImage is not named"):
            collect_sources.main()

    def test_ubuntu_2204_packages_and_pinned_built_sources_pass(self) -> None:
        # 验证 Ubuntu 22.04 软件包名（如 gcc-12、pcre3）以及自编上游库 BUILT-SOURCES.txt 的识别与源码归档收集。
        jammy_sources = """Files from Ubuntu packages.

libgomp1 12.3.0-1ubuntu1~22.04
  https://launchpad.net/ubuntu/+source/gcc-12/12.3.0-1ubuntu1~22.04
  lib/libgomp.so.1
libpcre3 2:8.39-13ubuntu0.22.04.1
  https://launchpad.net/ubuntu/+source/pcre3/2:8.39-13ubuntu0.22.04.1
  lib/libpcre.so.3
"""
        lens_pin = collect_sources.BUILT_DEPS["lensfun"]
        gp_pin = collect_sources.BUILT_DEPS["libgphoto2"]
        built_manifest = f"""Libraries built from pinned upstream source archives.

lensfun {lens_pin["version"]}
  {lens_pin["url"]}
  SHA-256 {lens_pin["sha256"]}
  lib/liblensfun.so.1
libgphoto2 {gp_pin["version"]}
  {gp_pin["url"]}
  SHA-256 {gp_pin["sha256"]}
  lib/libgphoto2.so.6
  lib/libgphoto2/ptp2.so
"""
        (self.doc / "licenses/SOURCES.txt").write_text(jammy_sources, encoding="utf-8")
        (self.doc / "licenses/BUILT-SOURCES.txt").write_text(built_manifest, encoding="utf-8")
        for comp in ("lensfun", "libgphoto2"):
            d = self.doc / "licenses/built" / comp
            d.mkdir(parents=True)
            (d / "README.md").write_text("lic", encoding="utf-8")
        collect_sources.check_known(self.doc)

        with mock.patch.object(collect_sources, "fetch",
                               side_effect=lambda url, sha, caches, name="": Path(name or url.rsplit("/", 1)[1])):
            parts = collect_sources.add_built(self.doc, self.caches)
        self.assertEqual([(p.folder, p.title, [f.name for f in p.files]) for p in parts], [
            ("built/lensfun", "lensfun 0.3.4", ["lensfun-0.3.4.tar.gz"]),
            ("built/libgphoto2", "libgphoto2 2.5.31", ["libgphoto2-2.5.31.tar.xz"]),
        ])

    def test_unpinned_or_incomplete_built_sources_stop(self) -> None:
        # BUILT-SOURCES.txt 与 licenses/built 目录不成对、版本篡改或出现未知自编库时必须报错停下。
        (self.doc / "licenses/BUILT-SOURCES.txt").write_text("header\n\n", encoding="utf-8")
        with self.stops_with("BUILT-SOURCES.txt and licenses/built must appear together"):
            collect_sources.check_known(self.doc)

        (self.doc / "licenses/built/libgphoto2").mkdir(parents=True)
        gp_pin = collect_sources.BUILT_DEPS["libgphoto2"]
        tampered = f"""Libraries built from pinned upstream source archives.

libgphoto2 2.5.27
  {gp_pin["url"]}
  SHA-256 {gp_pin["sha256"]}
  lib/libgphoto2.so.6
"""
        (self.doc / "licenses/BUILT-SOURCES.txt").write_text(tampered, encoding="utf-8")
        with self.stops_with("built library libgphoto2 2.5.27 does not match pinned 2.5.31"):
            collect_sources.check_known(self.doc)


if __name__ == "__main__":
    unittest.main()
