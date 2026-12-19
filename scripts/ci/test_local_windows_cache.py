"""Unit tests for scripts/ci/local_windows_cache.py."""
from __future__ import annotations

import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import local_windows_cache as cache


class LocalWindowsCacheTests(unittest.TestCase):
    def _run(self, argv: list[str], env: dict[str, str]) -> int:
        return cache.main(argv, env=env)

    def _read_outputs(self, output_file: Path) -> dict[str, str]:
        if not output_file.exists():
            return {}
        return dict(line.split("=", 1) for line in output_file.read_text(encoding="utf-8").splitlines() if "=" in line)

    def test_save_and_restore_preserves_files_dirs_timestamps_and_replaces_stale_dest(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ci_root.mkdir()
            ws1 = root / "ws1"
            ws2 = root / "ws2"
            (ws1 / "build/windows-native/_deps/lib").mkdir(parents=True)
            (ws1 / "build/windows-native/cvconfig.h").write_text("#define HAVE_CV 1\n", encoding="utf-8")
            obj = ws1 / "build/windows-native/_deps/lib/foo.lib"
            obj.write_bytes(b"binary-lib-data")
            pinned_mtime = 1700000123.0
            os.utime(obj, (pinned_mtime, pinned_mtime))
            os.utime(ws1 / "build/windows-native/cvconfig.h", (pinned_mtime, pinned_mtime))

            # Pre-populate ws2 with stale files and a read-only target to prove clean replacement.
            (ws2 / "build/windows-native/_deps").mkdir(parents=True)
            stale_file = ws2 / "build/windows-native/_deps/stale.obj"
            stale_file.write_bytes(b"stale")
            ro_header = ws2 / "build/windows-native/cvconfig.h"
            ro_header.write_text("#define OLD 1\n", encoding="utf-8")
            os.chmod(ro_header, stat.S_IREAD)

            gh_out = root / "github_output"
            env = {
                "RAWLAB_CI_ROOT": str(ci_root),
                "GITHUB_OUTPUT": str(gh_out),
                "CACHE_PATHS": "build/windows-native/_deps\nbuild/windows-native/cvconfig.h\nbuild/windows-native/missing.h\n",
            }
            key = "native-deps-v1-windows-x86_64-abcdef0123456789"

            # Miss before save.
            self.assertEqual(
                self._run(
                    ["restore", "--bucket", "native", "--key", key, "--paths-env", "CACHE_PATHS", "--workspace", str(ws2)],
                    env,
                ),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false"})

            # Save from ws1.
            self.assertEqual(
                self._run(
                    ["save", "--bucket", "native", "--key", key, "--paths-env", "CACHE_PATHS", "--workspace", str(ws1)],
                    env,
                ),
                0,
            )

            # Hit into ws2: stale file removed, read-only file replaced, mtimes preserved.
            gh_out.unlink()
            self.assertEqual(
                self._run(
                    ["restore", "--bucket", "native", "--key", key, "--paths-env", "CACHE_PATHS", "--workspace", str(ws2)],
                    env,
                ),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
            self.assertFalse(stale_file.exists())
            restored_obj = ws2 / "build/windows-native/_deps/lib/foo.lib"
            restored_hdr = ws2 / "build/windows-native/cvconfig.h"
            self.assertEqual(restored_obj.read_bytes(), b"binary-lib-data")
            self.assertEqual(restored_hdr.read_text(encoding="utf-8"), "#define HAVE_CV 1\n")
            self.assertAlmostEqual(restored_obj.stat().st_mtime, pinned_mtime, delta=2.0)
            self.assertAlmostEqual(restored_hdr.stat().st_mtime, pinned_mtime, delta=2.0)

    def test_cold_build_skips_restore_and_overwrites_saved_entry(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ci_root.mkdir()
            ws = root / "ws"
            (ws / "build/windows-native/core/x3f-rust").mkdir(parents=True)
            artifact = ws / "build/windows-native/core/x3f-rust/lib.a"
            artifact.write_bytes(b"v1")
            gh_out = root / "github_output"
            env = {"RAWLAB_CI_ROOT": str(ci_root), "GITHUB_OUTPUT": str(gh_out)}
            key = "rawlab-x3f-rust-v1-Windows-local-1.99.1-hash1"

            self.assertEqual(
                self._run(
                    ["save", "--bucket", "x3f-rust", "--key", key, "--path", "build/windows-native/core/x3f-rust", "--workspace", str(ws)],
                    env,
                ),
                0,
            )

            artifact.unlink()
            self.assertEqual(
                self._run(
                    [
                        "restore",
                        "--bucket",
                        "x3f-rust",
                        "--key",
                        key,
                        "--path",
                        "build/windows-native/core/x3f-rust",
                        "--cold",
                        "true",
                        "--workspace",
                        str(ws),
                    ],
                    env,
                ),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false"})
            self.assertFalse(artifact.exists())

            artifact.write_bytes(b"v2")
            self.assertEqual(
                self._run(
                    ["save", "--bucket", "x3f-rust", "--key", key, "--path", "build/windows-native/core/x3f-rust", "--workspace", str(ws)],
                    env,
                ),
                0,
            )
            artifact.unlink()
            gh_out.unlink()
            self.assertEqual(
                self._run(
                    ["restore", "--bucket", "x3f-rust", "--key", key, "--path", "build/windows-native/core/x3f-rust", "--workspace", str(ws)],
                    env,
                ),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
            self.assertEqual(artifact.read_bytes(), b"v2")

    def test_prunes_older_keys_using_real_restore_lru_touch_and_read_only_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ci_root.mkdir()
            ws = root / "ws"
            (ws / "out").mkdir(parents=True)
            payload_file = ws / "out/a.bin"
            payload_file.write_bytes(b"payload")
            env = {"RAWLAB_CI_ROOT": str(ci_root)}

            bucket_dir = ci_root / cache.STORE_SUBDIR / "native"
            bucket_dir.mkdir(parents=True)
            stale_staging = bucket_dir / ".s-99999"
            stale_staging.mkdir()
            ro_stale = stale_staging / "partial.pack"
            ro_stale.write_text("leftover", encoding="utf-8")
            os.chmod(ro_stale, stat.S_IREAD)

            # Save key-1, key-2, key-3 with explicit past timestamps so key-1 is pruned (keep=2).
            for idx, key in enumerate(("key-1", "key-2", "key-3")):
                self.assertEqual(
                    self._run(["save", "--bucket", "native", "--key", key, "--path", "out", "--workspace", str(ws)], env),
                    0,
                )
                entry_dir = bucket_dir / cache._entry_digest(key)
                marker = entry_dir / cache.COMPLETE_MARKER
                ts = 1700000000.0 + idx * 100
                os.utime(marker, (ts, ts))
                # Mark a cached file read-only so pruning exercises read-only removal.
                os.chmod(entry_dir / cache.PAYLOAD_DIR / "out/a.bin", stat.S_IREAD)

            self.assertFalse(stale_staging.exists())
            remaining = {child.name for child in bucket_dir.iterdir() if child.is_dir()}
            self.assertEqual(remaining, {cache._entry_digest("key-2"), cache._entry_digest("key-3")})

            # Call real `restore` on key-2 so restore's os.utime(marker, None) bumps key-2 above key-3.
            ws_restore = root / "ws_restore"
            ws_restore.mkdir()
            self.assertEqual(
                self._run(["restore", "--bucket", "native", "--key", "key-2", "--path", "out", "--workspace", str(ws_restore)], env),
                0,
            )
            # Now save key-4 -> key-3 must be pruned while key-2 (touched by restore) survives.
            self.assertEqual(
                self._run(["save", "--bucket", "native", "--key", "key-4", "--path", "out", "--workspace", str(ws)], env),
                0,
            )
            remaining = {child.name for child in bucket_dir.iterdir() if child.is_dir()}
            self.assertEqual(remaining, {cache._entry_digest("key-2"), cache._entry_digest("key-4")})

    def test_empty_paths_save_skips_complete_marker_and_incomplete_entry_is_miss(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ws = root / "ws"
            ci_root.mkdir()
            ws.mkdir()
            gh_out = root / "github_output"
            env = {"RAWLAB_CI_ROOT": str(ci_root), "GITHUB_OUTPUT": str(gh_out)}

            # Save when none of the requested paths exist must not create a complete entry.
            self.assertEqual(
                self._run(["save", "--bucket", "native", "--key", "empty-key", "--path", "does/not/exist", "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(
                self._run(["restore", "--bucket", "native", "--key", "empty-key", "--path", "does/not/exist", "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false"})

            # Incomplete entry (no .complete marker) is treated as miss.
            key = "key-partial"
            partial = ci_root / cache.STORE_SUBDIR / "native" / cache._entry_digest(key) / cache.PAYLOAD_DIR / "out"
            partial.mkdir(parents=True)
            (partial / "a.bin").write_bytes(b"half")
            gh_out.unlink()
            self.assertEqual(
                self._run(["restore", "--bucket", "native", "--key", key, "--path", "out", "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false"})
            self.assertFalse((ws / "out").exists())

    def test_save_rollback_and_retry_on_permission_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ws = root / "ws"
            ci_root.mkdir()
            (ws / "out").mkdir(parents=True)
            (ws / "out/data.bin").write_bytes(b"v1")
            env = {"RAWLAB_CI_ROOT": str(ci_root)}
            key = "rollback-key"

            # Seed v1 entry.
            self.assertEqual(
                self._run(["save", "--bucket", "native", "--key", key, "--path", "out", "--workspace", str(ws)], env),
                0,
            )

            # Transient PermissionError on first os.replace recovers via retry.
            (ws / "out/data.bin").write_bytes(b"v2")
            real_replace = os.replace
            calls = {"n": 0}

            def flaky_replace(src, dst):
                calls["n"] += 1
                if calls["n"] == 1:
                    raise PermissionError("transient Defender lock")
                return real_replace(src, dst)

            with mock.patch.object(cache, "REPLACE_RETRY_DELAYS", (0.0, 0.0)), mock.patch("os.replace", side_effect=flaky_replace):
                self.assertEqual(
                    self._run(["save", "--bucket", "native", "--key", key, "--path", "out", "--workspace", str(ws)], env),
                    0,
                )
            self.assertGreaterEqual(calls["n"], 3)

            # Permanent failure when moving staging -> entry rolls back old -> entry so v2 survives.
            (ws / "out/data.bin").write_bytes(b"v3")

            def fail_staging_promote(src, dst):
                if ".s-" in str(src):
                    raise OSError("disk error during promote")
                return real_replace(src, dst)

            with mock.patch("os.replace", side_effect=fail_staging_promote):
                self.assertNotEqual(
                    self._run(["save", "--bucket", "native", "--key", key, "--path", "out", "--workspace", str(ws)], env),
                    0,
                )

            ws_check = root / "ws_check"
            ws_check.mkdir()
            self.assertEqual(
                self._run(["restore", "--bucket", "native", "--key", key, "--path", "out", "--workspace", str(ws_check)], env),
                0,
            )
            self.assertEqual((ws_check / "out/data.bin").read_bytes(), b"v2")

    def test_windows_robocopy_and_long_path_helpers(self):
        self.assertEqual(cache._format_win_long_path(r"C:\RawLabCI\slot1\lc"), r"\\?\C:\RawLabCI\slot1\lc")
        self.assertEqual(cache._format_win_long_path(r"\\?\C:\already"), r"\\?\C:\already")
        self.assertEqual(cache._format_win_long_path(r"\\srv\share\dir"), r"\\?\UNC\srv\share\dir")

        # RAWLAB_CI_JOBS thread clamping and non-ASCII digit safety.
        self.assertEqual(cache._robocopy_threads({"RAWLAB_CI_JOBS": "12"}), 12)
        self.assertEqual(cache._robocopy_threads({"RAWLAB_CI_JOBS": "64"}), 16)
        self.assertEqual(cache._robocopy_threads({"RAWLAB_CI_JOBS": "0"}), 1)
        self.assertEqual(cache._robocopy_threads({"RAWLAB_CI_JOBS": "²"}), 8)
        self.assertEqual(cache._robocopy_threads({}), 8)

        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "src"
            dst = Path(tmp) / "dst"
            src.mkdir()
            seen_cmds: list[list[str]] = []

            def fake_run(cmd, **kwargs):
                seen_cmds.append(cmd)
                return subprocess.CompletedProcess(cmd, returncode=1, stdout="ok", stderr="")

            with mock.patch.object(os, "name", "nt"), mock.patch("subprocess.run", side_effect=fake_run):
                cache._copy_dir(src, dst, {"RAWLAB_CI_JOBS": "10"})

            self.assertEqual(len(seen_cmds), 1)
            cmd = seen_cmds[0]
            self.assertEqual(cmd[0], "robocopy")
            self.assertFalse(cmd[1].endswith("\\"))
            self.assertFalse(cmd[2].endswith("\\"))
            for flag in ("/E", "/COPY:DAT", "/DCOPY:T", "/XJ", "/MT:10"):
                self.assertIn(flag, cmd)

            # Exit codes >= 8 or < 0 raise RuntimeError; 0..7 succeed.
            for rc in (0, 1, 7):
                with mock.patch.object(os, "name", "nt"), mock.patch(
                    "subprocess.run", return_value=subprocess.CompletedProcess(["robocopy"], rc, "", "")
                ):
                    cache._copy_dir(src, dst, {})
            for rc in (-1, 8, 16):
                with self.subTest(rc=rc), mock.patch.object(os, "name", "nt"), mock.patch(
                    "subprocess.run", return_value=subprocess.CompletedProcess(["robocopy"], rc, "", "")
                ):
                    with self.assertRaises(RuntimeError):
                        cache._copy_dir(src, dst, {})

    def test_deep_path_over_260_chars_saves_restores_and_prunes_cleanly(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Pad ci_root so cached_deep deterministically exceeds 260 chars even with short TMPDIR=/tmp.
            ci_root = root / ("slot1_" + "x" * 40)
            ci_root.mkdir()
            ws = root / "ws"
            ws2 = root / "ws2"
            try:
                # Build a realistic FetchContent subbuild path so ci_root/lc/... exceeds Windows MAX_PATH (260).
                deep_rel = (
                    Path("build/windows-native/_deps")
                    / "rawlab_opencv_contrib-subbuild"
                    / "rawlab_opencv_contrib-populate-prefix"
                    / "src"
                    / "rawlab_opencv_contrib-populate-stamp"
                    / "Release"
                    / "rawlab_opencv_contrib-populate-configure.rule"
                )
                deep_file = ws / deep_rel
                deep_file.parent.mkdir(parents=True)
                deep_file.write_text("stamp", encoding="utf-8")
                env = {"RAWLAB_CI_ROOT": str(ci_root)}

                for key in ("deep-1", "deep-2", "deep-3"):
                    self.assertEqual(
                        self._run(["save", "--bucket", "native", "--key", key, "--path", "build/windows-native/_deps", "--workspace", str(ws)], env),
                        0,
                    )
                ws2.mkdir()
                self.assertEqual(
                    self._run(["restore", "--bucket", "native", "--key", "deep-3", "--path", "build/windows-native/_deps", "--workspace", str(ws2)], env),
                    0,
                )
                restored = cache._win_long_path(ws2 / deep_rel)
                with open(restored, encoding="utf-8") as handle:
                    self.assertEqual(handle.read(), "stamp")
                # Confirm the cached path genuinely exceeded 260 chars and deep-1 was pruned cleanly.
                bucket_dir = ci_root / cache.STORE_SUBDIR / "native"
                self.assertFalse((bucket_dir / cache._entry_digest("deep-1")).exists())
                cached_deep = bucket_dir / cache._entry_digest("deep-3") / cache.PAYLOAD_DIR / deep_rel
                self.assertGreater(len(str(cached_deep)), 260)
            finally:
                # Standard TemporaryDirectory cleanup lacks \\?\ support when LongPathsEnabled=0 on Windows.
                cache._rmtree_force(ci_root)
                cache._rmtree_force(ws)
                cache._rmtree_force(ws2)

    def test_rmtree_force_and_copy_entry_do_not_dereference_symlinks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            victim = root / "victim"
            victim.mkdir()
            keep = victim / "keep.txt"
            keep.write_text("important", encoding="utf-8")
            dir_link = root / "dir_link"
            try:
                os.symlink(victim, dir_link, target_is_directory=True)
            except OSError as exc:
                self.skipTest(f"symlink creation unavailable: {exc}")

            # Removing a symlink to a directory must unlink only the symlink, preserving victim/keep.txt.
            cache._rmtree_force(dir_link)
            self.assertFalse(dir_link.exists() or dir_link.is_symlink())
            self.assertTrue(keep.is_file())
            self.assertEqual(keep.read_text(encoding="utf-8"), "important")

            # Copying a symlink entry must preserve the symlink rather than dereferencing it.
            src_link = root / "src_link"
            dst_link = root / "dst_link"
            os.symlink(keep, src_link)
            self.assertTrue(cache._copy_entry(src_link, dst_link, {}))
            self.assertTrue(dst_link.is_symlink())
            self.assertEqual(os.readlink(dst_link).removeprefix("\\\\?\\"), str(keep))

    def test_rejects_missing_ci_root_and_path_traversal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ci_root.mkdir()
            ws = root / "ws"
            ws.mkdir()

            self.assertNotEqual(
                self._run(["restore", "--bucket", "native", "--key", "k", "--path", "out", "--workspace", str(ws)], {}),
                0,
            )
            for bad in ("../escape", "/abs/path", "C:\\abs\\path", "a/../b"):
                with self.subTest(bad=bad):
                    self.assertNotEqual(
                        self._run(
                            ["restore", "--bucket", "native", "--key", "k", "--path", bad, "--workspace", str(ws)],
                            {"RAWLAB_CI_ROOT": str(ci_root)},
                        ),
                        0,
                    )
            self.assertNotEqual(
                self._run(
                    ["restore", "--bucket", "../bad", "--key", "k", "--path", "out", "--workspace", str(ws)],
                    {"RAWLAB_CI_ROOT": str(ci_root)},
                ),
                0,
            )


if __name__ == "__main__":
    unittest.main()
