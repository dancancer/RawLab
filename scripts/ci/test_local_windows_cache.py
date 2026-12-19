"""Unit tests for scripts/ci/local_windows_cache.py."""
from __future__ import annotations

import os
from pathlib import Path
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import local_windows_cache as cache


class LocalWindowsCacheTests(unittest.TestCase):
    def _run(self, argv: list[str], env: dict[str, str]) -> int:
        return cache.main(argv, env=env)

    def _read_outputs(self, output_file: Path) -> dict[str, str]:
        if not output_file.exists():
            return {}
        return dict(line.split("=", 1) for line in output_file.read_text(encoding="utf-8").splitlines() if "=" in line)

    def test_save_and_restore_preserves_files_dirs_and_timestamps(self):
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
            # Pin an explicit timestamp to verify mtime preservation.
            pinned_mtime = 1700000123.0
            os.utime(obj, (pinned_mtime, pinned_mtime))
            os.utime(ws1 / "build/windows-native/cvconfig.h", (pinned_mtime, pinned_mtime))

            ws2.mkdir()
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

            # Hit into clean ws2.
            gh_out.unlink()
            self.assertEqual(
                self._run(
                    ["restore", "--bucket", "native", "--key", key, "--paths-env", "CACHE_PATHS", "--workspace", str(ws2)],
                    env,
                ),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "true"})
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

            # Wipe workspace and request a cold restore: must report cache-hit=false and not copy v1 back.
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

            # Rebuild v2 and overwrite existing entry for the same key.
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

    def test_prunes_older_keys_keeping_two_most_recently_used_and_cleans_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ci_root.mkdir()
            ws = root / "ws"
            (ws / "out").mkdir(parents=True)
            (ws / "out/a.bin").write_bytes(b"payload")
            env = {"RAWLAB_CI_ROOT": str(ci_root)}

            bucket_dir = ci_root / "local-cache/native"
            bucket_dir.mkdir(parents=True)
            stale_staging = bucket_dir / ".staging-dead-99999"
            stale_staging.mkdir()
            (stale_staging / "partial").write_text("leftover", encoding="utf-8")

            keys = ["key-1", "key-2", "key-3"]
            for idx, key in enumerate(keys):
                self.assertEqual(
                    self._run(["save", "--bucket", "native", "--key", key, "--path", "out", "--workspace", str(ws)], env),
                    0,
                )
                marker = bucket_dir / cache._entry_digest(key) / cache.COMPLETE_MARKER
                ts = 1700000000.0 + idx * 100
                os.utime(marker, (ts, ts))

            # Touch key-1 via restore? Too late, key-1 was already pruned when key-3 saved (keep=2).
            self.assertFalse(stale_staging.exists())
            remaining = {child.name for child in bucket_dir.iterdir() if child.is_dir()}
            self.assertEqual(remaining, {cache._entry_digest("key-2"), cache._entry_digest("key-3")})

            # Touch key-2 via restore so key-2 becomes newer than key-3, then save key-4 -> key-3 pruned!
            os.utime(bucket_dir / cache._entry_digest("key-2") / cache.COMPLETE_MARKER, (time.time() + 60, time.time() + 60))
            self.assertEqual(
                self._run(["save", "--bucket", "native", "--key", "key-4", "--path", "out", "--workspace", str(ws)], env),
                0,
            )
            remaining = {child.name for child in bucket_dir.iterdir() if child.is_dir()}
            self.assertEqual(remaining, {cache._entry_digest("key-2"), cache._entry_digest("key-4")})

    def test_incomplete_entry_without_complete_marker_is_a_miss(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ws = root / "ws"
            ci_root.mkdir()
            ws.mkdir()
            key = "key-partial"
            partial = ci_root / "local-cache/native" / cache._entry_digest(key) / cache.PAYLOAD_DIR / "out"
            partial.mkdir(parents=True)
            (partial / "a.bin").write_bytes(b"half")
            gh_out = root / "github_output"
            env = {"RAWLAB_CI_ROOT": str(ci_root), "GITHUB_OUTPUT": str(gh_out)}

            self.assertEqual(
                self._run(["restore", "--bucket", "native", "--key", key, "--path", "out", "--workspace", str(ws)], env),
                0,
            )
            self.assertEqual(self._read_outputs(gh_out), {"cache-hit": "false"})
            self.assertFalse((ws / "out").exists())

    def test_rejects_missing_ci_root_and_path_traversal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ci_root = root / "slot1"
            ci_root.mkdir()
            ws = root / "ws"
            ws.mkdir()

            # Missing RAWLAB_CI_ROOT fails loudly (never falls back to workspace).
            self.assertNotEqual(
                self._run(["restore", "--bucket", "native", "--key", "k", "--path", "out", "--workspace", str(ws)], {}),
                0,
            )
            # Traversal and absolute paths rejected.
            for bad in ("../escape", "/abs/path", "C:\\abs\\path", "a/../b"):
                with self.subTest(bad=bad):
                    self.assertNotEqual(
                        self._run(
                            ["restore", "--bucket", "native", "--key", "k", "--path", bad, "--workspace", str(ws)],
                            {"RAWLAB_CI_ROOT": str(ci_root)},
                        ),
                        0,
                    )
            # Bad bucket name rejected.
            self.assertNotEqual(
                self._run(
                    ["restore", "--bucket", "../bad", "--key", "k", "--path", "out", "--workspace", str(ws)],
                    {"RAWLAB_CI_ROOT": str(ci_root)},
                ),
                0,
            )


if __name__ == "__main__":
    unittest.main()
