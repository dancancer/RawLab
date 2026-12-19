#!/usr/bin/env python3
"""Regression tests for incremental LibRaw patch-stamp invalidation in libraw.cmake."""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
LIBRAW_CMAKE = ROOT / "lutools/cmake/libraw/libraw.cmake"
CMAKE_BIN = "cmake"


def _make_archive(path: Path, top_dir: str, files: dict[str, str]) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    with tarfile.open(path, "w:gz") as tf:
        for rel, content in files.items():
            data = content.encode("utf-8")
            info = tarfile.TarInfo(name=f"{top_dir}/{rel}")
            info.size = len(data)
            info.mode = 0o644
            tf.addfile(info, io.BytesIO(data))
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _write_patch_driver(cmake_dir: Path, extra_include: str) -> None:
    (cmake_dir / "patch-libraw.cmake").write_text(
        'if(NOT DEFINED LIBRAW_SOURCE_DIR)\n'
        '    message(FATAL_ERROR "LIBRAW_SOURCE_DIR is required")\n'
        'endif()\n'
        'function(replace_libraw relative before after)\n'
        '    set(path "${LIBRAW_SOURCE_DIR}/${relative}")\n'
        '    file(READ "${path}" source)\n'
        '    string(REPLACE "\\r\\n" "\\n" source "${source}")\n'
        '    string(FIND "${source}" "${after}" patched)\n'
        '    if(NOT patched EQUAL -1)\n'
        '        return()\n'
        '    endif()\n'
        '    string(FIND "${source}" "${before}" original)\n'
        '    if(original EQUAL -1)\n'
        '        message(FATAL_ERROR "Unexpected LibRaw source: ${relative}")\n'
        '    endif()\n'
        '    string(REPLACE "${before}" "${after}" source "${source}")\n'
        '    file(WRITE "${path}" "${source}")\n'
        'endfunction()\n'
        f'include("${{CMAKE_CURRENT_LIST_DIR}}/{extra_include}")\n',
        encoding="utf-8",
    )


class LibRawPatchStampTests(unittest.TestCase):
    def _setup_workspace(
        self,
        root: Path,
        *,
        android_mode: bool = False,
        extra_cmake_prelude: str = "",
    ) -> tuple[Path, Path, Path, Path]:
        cmake_dir = root / "lutools/cmake"
        libraw_dir = cmake_dir / "libraw"
        libraw_dir.mkdir(parents=True)
        shutil.copy2(LIBRAW_CMAKE, libraw_dir / "libraw.cmake")

        archive = root / "dist/LibRaw-9.99.2.tar.gz"
        sha256 = _make_archive(
            archive,
            "LibRaw-9.99.2",
            {
                "src/decoders/sample.cpp": "int decode_sample() { return 0; }\n",
                "COPYRIGHT": "copyright\n",
            },
        )
        manifest = {
            "schema_version": 1,
            "libraw": {
                "version": "9.99.2",
                "tag": "9.99.2-Release",
                "archive": "LibRaw-9.99.2.tar.gz",
                "directory": "LibRaw-9.99.2",
                "url": (
                    "https://example.invalid/unreachable/LibRaw-9.99.2.tar.gz"
                    if android_mode
                    else archive.as_posix()
                ),
                "sha256": sha256,
                "license_files": ["COPYRIGHT"],
            },
            "libraw_cmake": {
                "revision": "b" * 40,
                "archive": "LibRaw-cmake-bbbbbbb.tar.gz",
                "directory": "LibRaw-cmake-" + ("b" * 40),
                "url": "https://example.invalid/LibRaw-cmake.tar.gz",
                "sha256": "c" * 64,
            },
        }
        (libraw_dir / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        (cmake_dir / "raw-jpeg.cmake").write_text("add_library(rawlab_jpeg INTERFACE)\n", encoding="utf-8")
        (cmake_dir / "dng-sdk.cmake").write_text("add_library(rawlab_dng_sdk INTERFACE)\n", encoding="utf-8")
        _write_patch_driver(cmake_dir, "libraw-sample.cmake")

        project_dir = root / "consumer"
        project_dir.mkdir()
        (project_dir / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.22)\n"
            "project(LibRawStampTest LANGUAGES CXX)\n"
            f"set(ANDROID {'TRUE' if android_mode else 'FALSE'})\n"
            f"{extra_cmake_prelude}"
            f'include("{libraw_dir.as_posix()}/libraw.cmake")\n'
            "rawlab_add_libraw_shared()\n",
            encoding="utf-8",
        )
        return cmake_dir, project_dir, root / "build", archive

    def _configure(
        self,
        project_dir: Path,
        build_dir: Path,
        *,
        extra_args: list[str] | None = None,
        env_extra: dict[str, str] | None = None,
    ) -> subprocess.CompletedProcess[str]:
        cmd = [CMAKE_BIN, "-S", str(project_dir), "-B", str(build_dir)]
        if extra_args:
            cmd.extend(extra_args)
        env = dict(os.environ)
        if env_extra:
            env.update(env_extra)
        return subprocess.run(
            cmd,
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )

    @staticmethod
    def _output(res: subprocess.CompletedProcess[str]) -> str:
        return (res.stdout or "") + (res.stderr or "")

    def test_reextracts_on_patch_change_and_keeps_offline_reconfigure_stable(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmake_dir, project_dir, build_dir, archive = self._setup_workspace(root)
            patch_file = cmake_dir / "libraw-sample.cmake"

            # Configure 1: apply v1 patch (replaces original anchor return 0 -> return 1).
            patch_file.write_text(
                'replace_libraw(src/decoders/sample.cpp\n'
                '    "int decode_sample() { return 0; }"\n'
                '    "int decode_sample() { return 1; }")\n',
                encoding="utf-8",
            )
            res1 = self._configure(project_dir, build_dir)
            self.assertEqual(res1.returncode, 0, self._output(res1))
            sample_cpp = build_dir / "_deps/libraw-src/src/decoders/sample.cpp"
            stamp_file = build_dir / "_deps/libraw-src/.rawlab-libraw-patch-stamp"
            self.assertIn("return 1;", sample_cpp.read_text(encoding="utf-8"))
            self.assertTrue(stamp_file.is_file())

            # Configure 2: unchanged patch must keep the existing extracted source tree intact.
            marker = build_dir / "_deps/libraw-src/.keep-incremental-marker"
            marker.write_text("keep\n", encoding="utf-8")
            res2 = self._configure(project_dir, build_dir)
            self.assertEqual(res2.returncode, 0, self._output(res2))
            self.assertTrue(marker.is_file(), "Unchanged configure should not wipe libraw-src")

            # Configure 3: update patch to v2 (matches only pristine `return 0;`, incompatible with v1).
            patch_file.write_text(
                'replace_libraw(src/decoders/sample.cpp\n'
                '    "int decode_sample() { return 0; }"\n'
                '    "int decode_sample() { return 2; }")\n',
                encoding="utf-8",
            )
            res3 = self._configure(project_dir, build_dir)
            self.assertEqual(res3.returncode, 0, self._output(res3))
            self.assertIn("return 2;", sample_cpp.read_text(encoding="utf-8"))
            self.assertFalse(marker.exists(), "Patch change should re-extract a clean source tree")

            # Configure 4: simulate legacy pre-stamp incremental directory (v1 patched, stamp absent)
            # with a previously downloaded remote archive in libraw-subbuild/libraw-populate-prefix/src/,
            # plus a corrupt pre-existing cached archive that must be replaced.
            manifest_path = cmake_dir / "libraw/manifest.json"
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["libraw"]["url"] = "https://example.invalid/unreachable/LibRaw-9.99.2.tar.gz"
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            subbuild_src = build_dir / "_deps/libraw-subbuild/libraw-populate-prefix/src"
            subbuild_src.mkdir(parents=True, exist_ok=True)
            shutil.copy2(archive, subbuild_src / "LibRaw-9.99.2.tar.gz")
            cached_dir = build_dir / "_deps/.rawlab-libraw-archive-cache"
            cached_dir.mkdir(parents=True, exist_ok=True)
            (cached_dir / "LibRaw-9.99.2.tar.gz").write_bytes(b"corrupt")
            archive.unlink()
            sample_cpp.write_text("int decode_sample() { return 1; }\n", encoding="utf-8")
            stamp_file.unlink()
            res4 = self._configure(project_dir, build_dir)
            self.assertEqual(res4.returncode, 0, self._output(res4))
            self.assertIn("return 2;", sample_cpp.read_text(encoding="utf-8"))
            self.assertTrue(stamp_file.is_file())

            # Configure 5: second consecutive offline patch edit (v2 -> v3) reuses cached archive.
            patch_file.write_text(
                'replace_libraw(src/decoders/sample.cpp\n'
                '    "int decode_sample() { return 0; }"\n'
                '    "int decode_sample() { return 3; }")\n',
                encoding="utf-8",
            )
            res5 = self._configure(project_dir, build_dir)
            self.assertEqual(res5.returncode, 0, self._output(res5))
            self.assertIn("return 3;", sample_cpp.read_text(encoding="utf-8"))

            # Configure 6: unchanged offline reconfigure after cached re-extraction must NOT revert
            # URL to the unreachable remote address or wipe libraw-src.
            marker.write_text("keep-offline\n", encoding="utf-8")
            res6 = self._configure(project_dir, build_dir)
            self.assertEqual(res6.returncode, 0, self._output(res6))
            self.assertTrue(marker.is_file(), "Unchanged offline reconfigure must preserve libraw-src")

    def test_respects_fully_disconnected_and_relative_fetchcontent_base_dir(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmake_dir, project_dir, build_dir, _ = self._setup_workspace(
                root, extra_cmake_prelude='set(FETCHCONTENT_BASE_DIR "rel_deps")\n'
            )
            patch_file = cmake_dir / "libraw-sample.cmake"
            patch_file.write_text(
                'replace_libraw(src/decoders/sample.cpp\n'
                '    "int decode_sample() { return 0; }"\n'
                '    "int decode_sample() { return 1; }")\n',
                encoding="utf-8",
            )
            res1 = self._configure(project_dir, build_dir)
            self.assertEqual(res1.returncode, 0, self._output(res1))
            sample_cpp = build_dir / "rel_deps/libraw-src/src/decoders/sample.cpp"
            stamp_file = build_dir / "rel_deps/libraw-src/.rawlab-libraw-patch-stamp"
            self.assertIn("return 1;", sample_cpp.read_text(encoding="utf-8"))

            # Relative FETCHCONTENT_BASE_DIR must still invalidate on v1 -> v2 patch edit.
            patch_file.write_text(
                'replace_libraw(src/decoders/sample.cpp\n'
                '    "int decode_sample() { return 0; }"\n'
                '    "int decode_sample() { return 2; }")\n',
                encoding="utf-8",
            )
            res2 = self._configure(project_dir, build_dir)
            self.assertEqual(res2.returncode, 0, self._output(res2))
            self.assertIn("return 2;", sample_cpp.read_text(encoding="utf-8"))

            # FETCHCONTENT_FULLY_DISCONNECTED=ON must not wipe pre-existing source dir or write stamp.
            stamp_file.unlink()
            res3 = self._configure(
                project_dir, build_dir, extra_args=["-DFETCHCONTENT_FULLY_DISCONNECTED=ON"]
            )
            self.assertEqual(res3.returncode, 0, self._output(res3))
            self.assertIn("return 2;", sample_cpp.read_text(encoding="utf-8"))
            self.assertFalse(stamp_file.exists())

    def test_android_mode_reextracts_from_android_source_cache(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmake_dir, project_dir, build_dir, archive = self._setup_workspace(
                root, android_mode=True
            )
            patch_file = cmake_dir / "libraw-sample.cmake"
            env = {"RAWLAB_ANDROID_SOURCE_CACHE": str(archive.parent)}

            patch_file.write_text(
                'replace_libraw(src/decoders/sample.cpp\n'
                '    "int decode_sample() { return 0; }"\n'
                '    "int decode_sample() { return 1; }")\n',
                encoding="utf-8",
            )
            res1 = self._configure(project_dir, build_dir, env_extra=env)
            self.assertEqual(res1.returncode, 0, self._output(res1))
            sample_cpp = build_dir / "_deps/libraw-9.99.2-src/src/decoders/sample.cpp"
            self.assertIn("return 1;", sample_cpp.read_text(encoding="utf-8"))

            patch_file.write_text(
                'replace_libraw(src/decoders/sample.cpp\n'
                '    "int decode_sample() { return 0; }"\n'
                '    "int decode_sample() { return 2; }")\n',
                encoding="utf-8",
            )
            res2 = self._configure(project_dir, build_dir, env_extra=env)
            self.assertEqual(res2.returncode, 0, self._output(res2))
            self.assertIn("return 2;", sample_cpp.read_text(encoding="utf-8"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--cmake", default="cmake")
    known, remaining = parser.parse_known_args()
    CMAKE_BIN = known.cmake
    sys.argv = [sys.argv[0], *remaining]
    unittest.main()
