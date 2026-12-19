"""Unit tests for scripts/ci/local_apple_cache.py."""
from __future__ import annotations

import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import local_apple_cache as cache


class LocalAppleCacheTests(unittest.TestCase):
    def _run(self, argv: list[str], env: dict[str, str]) -> int:
        return cache.main(argv, env=env)

    def _read_outputs(self, output_file: Path) -> dict[str, str]:
        if not output_file.exists():
            return {}
        return dict(line.split("=", 1) for line in output_file.read_text(encoding="utf-8").splitlines() if "=" in line)

    def test_glob_save_and_restore_supports_ios_wildcard_build_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache_root = root / "slot1"
            cache_root.mkdir()
            ws1 = root / "ws1"
            ws2 = root / "ws2"
            ws2.mkdir()
            base = ws1 / "lutools/build-ios-libraw/0.22/core-iphoneos-arm64"
            for rel in (
                "build/jxl_dec.build/obj.o",
                "build/jxl_enc.build/obj.o",
                "build/opencv_core.build/obj.o",
                "build/first_party.build/skip.o",
                "_deps/dng.a",
            ):
                p = base / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(rel.encode("utf-8"))

            # Preserve .dylib symlinks verbatim across save/restore (critical for macOS install prefixes).
            real_dylib = base / "_deps/libraw_r.23.0.0.dylib"
            link_dylib = base / "_deps/libraw_r.dylib"
            real_dylib.write_bytes(b"dylib")
            os.symlink("libraw_r.23.0.0.dylib", link_dylib)

            gh_out = root / "gh_out"
            env = {
                "RAWLAB_LOCAL_CACHE": str(cache_root),
                "GITHUB_OUTPUT": str(gh_out),
                "CACHE_PATHS": (
                    "lutools/build-ios-libraw/0.22/core-iphoneos-arm64/_deps\n"
                    "lutools/build-ios-libraw/0.22/core-iphoneos-arm64/build/jxl*.build\n"
                    "lutools/build-ios-libraw/0.22/core-iphoneos-arm64/build/opencv_*.build\n"
                ),
            }
            key = "native-deps-v1-ios-arm64-x86_64-aaaa"
            self.assertEqual(
                self._run(["save", "--bucket", "native", "--key", key, "--paths-env", "CACHE_PATHS", "--workspace", str(ws1)], env),
                0,
            )
            self.assertEqual(
                self._run(["restore", "--bucket", "native", "--key", key, "--paths-env", "CACHE_PATHS", "--workspace", str(ws2)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
            restored_base = ws2 / "lutools/build-ios-libraw/0.22/core-iphoneos-arm64"
            self.assertTrue((restored_base / "build/jxl_dec.build/obj.o").is_file())
            self.assertTrue((restored_base / "build/jxl_enc.build/obj.o").is_file())
            self.assertTrue((restored_base / "build/opencv_core.build/obj.o").is_file())
            self.assertTrue((restored_base / "_deps/dng.a").is_file())
            self.assertTrue((restored_base / "_deps/libraw_r.dylib").is_symlink())
            self.assertEqual(os.readlink(restored_base / "_deps/libraw_r.dylib"), "libraw_r.23.0.0.dylib")
            self.assertFalse((restored_base / "build/first_party.build").exists())

            # Glob sentinel and glob sub-clear work on versioned iOS build-ios-libraw trees.
            (restored_base / "CMakeCache.txt").write_text("ok\n", encoding="utf-8")
            (restored_base / "x3f-rust").mkdir(parents=True)
            (restored_base / "x3f-rust/lib.a").write_bytes(b"old-ios-rust")
            ios_warm = [
                "--warm-dir", "lutools/build-ios-libraw",
                "--warm-scope", "ios",
                "--warm-sentinel", "lutools/build-ios-libraw/*/core-iphoneos-arm64/CMakeCache.txt",
            ]
            self.assertEqual(
                self._run(["stamp", "--bucket", "native", "--key", key, "--paths-env", "CACHE_PATHS",
                           "--sub-key", "ios-x3f-1", *ios_warm, "--workspace", str(ws2)], env),
                0,
            )
            gh_out.unlink(missing_ok=True)
            with mock.patch.object(cache._base, "_copy_entry", side_effect=AssertionError("ios warm hit must not copy")):
                self.assertEqual(
                    self._run(["restore", "--bucket", "native", "--key", key, "--paths-env", "CACHE_PATHS",
                               "--sub-key", "ios-x3f-2", *ios_warm,
                               "--sub-clear", "lutools/build-ios-libraw/*/core-*/x3f-rust",
                               "--workspace", str(ws2)], env),
                    0,
                )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true", "warm-hit": "true"})
            self.assertTrue((restored_base / "CMakeCache.txt").is_file())
            self.assertFalse((restored_base / "x3f-rust").exists())

    def test_macos_warm_tree_hit_subkey_invalidation_backfill_and_cancel_recovery(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache_root = root / "slot1"
            cache_root.mkdir()
            ws = root / "ws"
            deps = ws / "build/macos-deps/14.0/arm64/install"
            lens = ws / "build/lensfun/14.0/arm64/install"
            build = ws / "lutools/build-macos"
            gh_out = root / "gh_out"
            env = {
                "RAWLAB_LOCAL_CACHE": str(cache_root),
                "GITHUB_OUTPUT": str(gh_out),
                "CACHE_PATHS": (
                    "build/macos-deps/14.0/arm64/install\n"
                    "build/lensfun/14.0/arm64/install\n"
                ),
            }

            def populate():
                for d in (ws / "build/macos-deps", ws / "build/lensfun", build):
                    cache._base._rmtree_force(d)
                (deps / "lib").mkdir(parents=True)
                (lens / "lib").mkdir(parents=True)
                (build / "x3f-rust/aarch64-apple-darwin/release").mkdir(parents=True)
                (build / "x3f-rust-licenses").mkdir(parents=True)
                (deps / "lib/libraw_r.dylib").write_bytes(b"libraw")
                (lens / "lib/liblensfun.a").write_bytes(b"lensfun")
                (build / "CMakeCache.txt").write_text("CMAKE_BUILD_TYPE:STRING=Release\n", encoding="utf-8")
                (build / "libsony2fuji_core.a").write_bytes(b"core-v1")
                (build / "x3f-rust/aarch64-apple-darwin/release/librawlab_x3f.a").write_bytes(b"x3f-v1")
                (build / "x3f-licenses.txt").write_text("lic", encoding="utf-8")
                (build / "x3f-rust-licenses/a.txt").write_text("a", encoding="utf-8")

            warm_args = [
                "--warm-dir", "lutools/build-macos",
                "--warm-dir", "build/macos-deps",
                "--warm-dir", "build/lensfun",
                "--warm-scope", "macos-arm64-default-ctest",
                "--warm-sentinel", "lutools/build-macos/CMakeCache.txt",
            ]
            sub_clear_args = [
                "--sub-clear", "lutools/build-macos/x3f-rust",
                "--sub-clear", "lutools/build-macos/x3f-licenses.txt",
                "--sub-clear", "lutools/build-macos/x3f-rust-licenses",
            ]

            # 1. Warm hit WITHOUT lc/ backup keeps warm tree (zero copy) but emits cache-hit=false for backfill.
            populate()
            self.assertEqual(
                self._run(["stamp", "--bucket", "native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            gh_out.unlink(missing_ok=True)
            with mock.patch.object(cache._base, "_copy_entry", side_effect=AssertionError("warm hit must not copy")):
                self.assertEqual(
                    self._run(["restore", "--bucket", "native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                               "--sub-key", "x3f-a", *warm_args, *sub_clear_args, "--workspace", str(ws)], env),
                    0,
                )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false", "warm-hit": "true"})
            self.assertTrue((build / "libsony2fuji_core.a").is_file())
            self.assertFalse((build / ".rawlab-warm-tree-native.json").exists())

            # 2. Save to lc/macos-native and re-stamp -> warm hit emits cache-hit=true, warm-hit=true,
            #    touches .complete for LRU, and changing sub-key (x3f-b or empty) clears x3f-rust/licenses.
            self.assertEqual(
                self._run(["save", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS", "--workspace", str(ws)], env),
                0,
            )
            marker_path = cache_root / cache.STORE_SUBDIR / "macos-native" / cache._base._entry_digest("mk1") / cache.COMPLETE_MARKER
            old_mtime = marker_path.stat().st_mtime - 600.0
            os.utime(marker_path, (old_mtime, old_mtime))
            self.assertEqual(
                self._run(["stamp", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            gh_out.unlink(missing_ok=True)
            with mock.patch.object(cache._base, "_copy_entry", side_effect=AssertionError("warm hit must not copy")):
                self.assertEqual(
                    self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                               "--sub-key", "x3f-b", *warm_args, *sub_clear_args, "--workspace", str(ws)], env),
                    0,
                )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true", "warm-hit": "true"})
            self.assertGreater(marker_path.stat().st_mtime, old_mtime)
            self.assertTrue((build / "libsony2fuji_core.a").is_file())
            self.assertTrue((deps / "lib/libraw_r.dylib").is_file())
            self.assertFalse((build / "x3f-rust").exists())
            self.assertFalse((build / "x3f-licenses.txt").exists())
            self.assertFalse((build / "x3f-rust-licenses").exists())

            # Empty sub-key on restore when prior stamp had non-empty sub-key must also clear sub-paths.
            populate()
            self.assertEqual(
                self._run(["stamp", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "", *warm_args, *sub_clear_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true", "warm-hit": "true"})
            self.assertFalse((build / "x3f-rust").exists())

            # 2b. Key mismatch under same scope wipes warm dirs cleanly and reports cache-hit=false for unbacked key.
            populate()
            self.assertEqual(
                self._run(["stamp", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk2", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, *sub_clear_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false"})
            self.assertFalse(build.exists())
            self.assertFalse((ws / "build/macos-deps").exists())

            # 3. Cancelled/failed run (stamp already consumed, partial file left): next run clears all warm dirs
            #    and falls back to lc/macos-native restoring install trees cleanly.
            populate()
            (build / "partial.o").write_bytes(b"corrupt")
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-b", *warm_args, *sub_clear_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
            self.assertFalse(build.exists())
            self.assertEqual((deps / "lib/libraw_r.dylib").read_bytes(), b"libraw")
            self.assertEqual((lens / "lib/liblensfun.a").read_bytes(), b"lensfun")

            # 4. Scope mismatch (ctest -> app) wipes warm dirs and falls back to lc/macos-native.
            populate()
            self.assertEqual(
                self._run(["stamp", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            app_warm_args = [a.replace("ctest", "app") for a in warm_args]
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *app_warm_args, *sub_clear_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
            self.assertFalse(build.exists())
            self.assertTrue((deps / "lib/libraw_r.dylib").is_file())

            # 5. Cold build wipes warm dirs and reports cache-hit=false.
            populate()
            self.assertEqual(
                self._run(["stamp", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--cold", "true", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false"})
            self.assertFalse(build.exists())
            self.assertFalse((ws / "build/macos-deps").exists())
            self.assertFalse((ws / "build/lensfun").exists())

            # 6. Corrupted stamp JSON, symlinked stamp/sentinel/warm_dir (in-workspace & escaping), and corrupt .complete.
            populate()
            (build / ".rawlab-warm-tree-macos-native.json").write_text("{corrupt", encoding="utf-8")
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
            self.assertFalse(build.exists())

            # Symlinked stamp file and symlinked sentinel file must both be treated as warm miss.
            outside = root / "outside_safe"
            outside.mkdir()
            outside_keep = outside / "keep.txt"
            outside_keep.write_text("do-not-touch", encoding="utf-8")
            populate()
            self.assertEqual(
                self._run(["stamp", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            stamp_file = build / ".rawlab-warm-tree-macos-native.json"
            outside_stamp = outside / "stamp.json"
            outside_stamp.write_text(stamp_file.read_text(encoding="utf-8"), encoding="utf-8")
            stamp_file.unlink()
            os.symlink(outside_stamp, stamp_file)
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
            self.assertFalse(build.exists())
            self.assertTrue(outside_stamp.is_file())

            populate()
            self.assertEqual(
                self._run(["stamp", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            cmake_cache = build / "CMakeCache.txt"
            outside_cmake = outside / "CMakeCache.txt"
            outside_cmake.write_text("ok\n", encoding="utf-8")
            cmake_cache.unlink()
            os.symlink(outside_cmake, cmake_cache)
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--sub-key", "x3f-a", *warm_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
            self.assertFalse(build.exists())
            self.assertTrue(outside_cmake.is_file())

            # Escaping symlink warm_dir (outside workspace) fails closed without touching outside target.
            build.parent.mkdir(parents=True, exist_ok=True)
            os.symlink(outside, build)
            self.assertNotEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           *warm_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertTrue(outside_keep.is_file())
            cache._base._rmtree_force(build)

            # In-workspace symlink warm_dir rejected by stamp and unlinked cleanly by restore.
            sibling = ws / "sibling_keep"
            sibling.mkdir(parents=True, exist_ok=True)
            keep_file = sibling / "keep.txt"
            keep_file.write_text("safe", encoding="utf-8")
            build.parent.mkdir(parents=True, exist_ok=True)
            os.symlink(sibling, build)
            self.assertNotEqual(
                self._run(["stamp", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           *warm_args, "--workspace", str(ws)], env),
                0,
            )
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           *warm_args, "--workspace", str(ws)], env),
                0,
            )
            self.assertTrue(keep_file.is_file())
            self.assertEqual(keep_file.read_text(encoding="utf-8"), "safe")

            # Corrupt (non-UTF-8) .complete marker is treated cleanly as a miss instead of crashing.
            marker_path.write_bytes(b"\xff\xfe\x00invalid")
            gh_out.unlink(missing_ok=True)
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "mk1", "--paths-env", "CACHE_PATHS",
                           "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false"})

    def test_rejects_bad_root_symlink_root_and_traversal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            real_cache = root / "real_cache"
            real_cache.mkdir()
            link_cache = root / "link_cache"
            os.symlink(real_cache, link_cache)
            ws = root / "ws"
            ws.mkdir()

            for bad_env in (
                {},
                {"RAWLAB_LOCAL_CACHE": "/"},
                {"RAWLAB_LOCAL_CACHE": "relative/path"},
                {"RAWLAB_LOCAL_CACHE": str(root / "missing")},
                {"RAWLAB_LOCAL_CACHE": str(link_cache)},
                {"RAWLAB_LOCAL_CACHE": str(link_cache) + "/"},
            ):
                with self.subTest(env=bad_env):
                    self.assertNotEqual(
                        self._run(["restore", "--bucket", "macos-native", "--key", "k", "--path", "out", "--workspace", str(ws)], bad_env),
                        0,
                    )
            # Trailing slash on a valid non-symlink directory is accepted cleanly.
            self.assertEqual(
                self._run(["restore", "--bucket", "macos-native", "--key", "k", "--path", "out", "--workspace", str(ws)],
                          {"RAWLAB_LOCAL_CACHE": str(real_cache) + "/"}),
                0,
            )
            for bad_path in ("../escape", "/abs/path", "a/**/b", "a/../b"):
                with self.subTest(bad_path=bad_path):
                    self.assertNotEqual(
                        self._run(["restore", "--bucket", "native", "--key", "k", "--path", bad_path, "--workspace", str(ws)],
                                  {"RAWLAB_LOCAL_CACHE": str(real_cache)}),
                        0,
                    )


if __name__ == "__main__":
    unittest.main()
