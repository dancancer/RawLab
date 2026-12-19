"""Unit and contract tests for scripts/ci/ai-inputs.py and CI replay tensor archive."""
from __future__ import annotations

import contextlib
import copy
import functools
import gzip
import hashlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import importlib.util
import io
import json
import os
from pathlib import Path
import stat
import tarfile
import tempfile
import threading
import time
import unittest
from unittest import mock
import zipfile


ROOT = Path(__file__).resolve().parents[2]
AI_INPUTS_PATH = ROOT / "scripts/ci/ai-inputs.py"
PACKAGE_PATH = ROOT / "scripts/assets/package_ai_models.py"


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


AI_INPUTS = _load("test_target_ai_inputs", AI_INPUTS_PATH)
PACKAGE = _load("test_target_package_ai_models", PACKAGE_PATH)


def _record(data: bytes) -> dict:
    return {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def _add_file(root: Path, relative: str, data: bytes) -> dict:
    path = root / relative
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return _record(data)


def _make_complete_synthetic_tree(root: Path) -> tuple[dict, str]:
    root.mkdir(parents=True, exist_ok=True)
    graphs = {}
    for name in ("raw", "isp", "rgb"):
        graphs[name] = {"file": f"{name}.onnx", **_add_file(root, f"{name}.onnx", f"synthetic {name}\n".encode())}
    blind_rgb_record = {"file": "blind_rgb.onnx", **_add_file(root, "blind_rgb.onnx", b"synthetic blind_rgb\n")}
    (root / "DualDn-LICENSE.txt").write_text("DualDn licence fixture\n", encoding="utf-8")
    (root / "Restormer-LICENSE.txt").write_text("Restormer licence fixture\n", encoding="utf-8")

    def coreml_record(directory: str) -> dict:
        entries = []
        for relative, data in (
            ("model.mil", f"{directory} model".encode()),
            ("weights/weight.bin", f"{directory} weights".encode()),
        ):
            entries.append({"path": relative, **_add_file(root, f"{directory}/{relative}", data)})
        return {"directory": directory, "files": entries}

    manifest = {
        "format_version": 1,
        "graphs": graphs,
        "coreml": {"raw": coreml_record("raw.mlmodelc"), "rgb": coreml_record("rgb.mlmodelc")},
        "blind_rgb": {**blind_rgb_record, "coreml": coreml_record("blind_rgb.mlmodelc")},
    }
    manifest_bytes = (json.dumps(manifest, separators=(",", ":")) + "\n").encode("utf-8")
    (root / "manifest.json").write_bytes(manifest_bytes)
    for index, tensor in enumerate(sorted(PACKAGE.SOURCE_ONLY_TEST_TENSORS)):
        (root / tensor).write_bytes(f"t{index:02d}!".encode("ascii"))
    return manifest, hashlib.sha256(manifest_bytes).hexdigest()


def _make_complete_synthetic_v2_tree(root: Path) -> tuple[dict, str]:
    root.mkdir(parents=True, exist_ok=True)
    for lic in PACKAGE.V2_LICENSE_FILES:
        (root / lic).write_text(f"{lic} fixture\n", encoding="utf-8")

    def coreml_record(directory: str) -> dict:
        entries = []
        for relative, data in (
            ("model.mil", f"{directory} model".encode()),
            ("weights/weight.bin", f"{directory} weights".encode()),
        ):
            entries.append({"path": relative, **_add_file(root, f"{directory}/{relative}", data)})
        return {"directory": directory, "files": entries}

    def onnx_record(filename: str) -> dict:
        return {"file": filename, **_add_file(root, filename, f"synthetic {filename}\n".encode())}

    manifest = {
        "format_version": 2,
        "protocol": "rawlab-ai-denoise-v2",
        "model_id": "synthetic-scheme1-v2",
        "ansel": {
            "license_file": "Ansel-LICENSE.txt",
            "license_sha256": hashlib.sha256((root / "Ansel-LICENSE.txt").read_bytes()).hexdigest(),
            "coreml": {
                "coarse_bayer": coreml_record("ansel_coarse_bayer.mlmodelc"),
                "coarse_xtrans": coreml_record("ansel_coarse_xtrans.mlmodelc"),
                "fine": coreml_record("ansel_fine.mlmodelc"),
            },
            "onnx": {
                "coarse_bayer": onnx_record("ansel_coarse_bayer.onnx"),
                "coarse_xtrans": onnx_record("ansel_coarse_xtrans.onnx"),
                "fine": onnx_record("ansel_fine.onnx"),
            },
        },
        "dualdn_raw": {
            "license_file": "DualDn-LICENSE.txt",
            "license_sha256": hashlib.sha256((root / "DualDn-LICENSE.txt").read_bytes()).hexdigest(),
            "coreml": coreml_record("raw.mlmodelc"),
            "onnx": onnx_record("raw.onnx"),
        },
        "blind_rgb": {
            "license_file": "NAFNet-LICENSE.txt",
            "license_sha256": hashlib.sha256((root / "NAFNet-LICENSE.txt").read_bytes()).hexdigest(),
            "coreml": coreml_record("blind_rgb.mlmodelc"),
            "onnx": onnx_record("blind_rgb.onnx"),
        },
    }
    manifest_bytes = (json.dumps(manifest, separators=(",", ":")) + "\n").encode("utf-8")
    (root / "manifest.json").write_bytes(manifest_bytes)
    return manifest, hashlib.sha256(manifest_bytes).hexdigest()


class _QuietHandler(SimpleHTTPRequestHandler):
    def log_message(self, format: str, *args) -> None:  # noqa: A002
        return


def _start_http_server(directory: Path) -> tuple[ThreadingHTTPServer, str, list[str]]:
    requests_log: list[str] = []

    class TrackingHandler(_QuietHandler):
        def do_GET(self) -> None:
            requests_log.append(self.path)
            super().do_GET()

    handler = functools.partial(TrackingHandler, directory=str(directory))
    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host, port = server.server_address
    return server, f"http://{host}:{port}", requests_log


def _write_crafted_tar_gz(specs: list[dict]) -> bytes:
    output = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=output, compresslevel=9, mtime=0) as compressed:
        with tarfile.open(fileobj=compressed, mode="w", format=tarfile.USTAR_FORMAT) as tar:
            for spec in specs:
                info = tarfile.TarInfo(spec["name"])
                info.mtime = info.uid = info.gid = 0
                info.uname = info.gname = ""
                info.mode = 0o755 if spec["kind"] == "directory" else 0o644
                kind = spec["kind"]
                if kind == "directory":
                    info.type = tarfile.DIRTYPE
                    info.size = 0
                    tar.addfile(info)
                elif kind in ("symlink", "hardlink"):
                    info.type = tarfile.SYMTYPE if kind == "symlink" else tarfile.LNKTYPE
                    info.linkname = spec["linkname"]
                    tar.addfile(info)
                else:
                    data = spec["data"]
                    info.type = tarfile.REGTYPE
                    info.size = len(data)
                    tar.addfile(info, io.BytesIO(data))
    return output.getvalue()


def _write_synthetic_ort_nupkg(
    entries: dict[str, bytes],
    *,
    symlinks: dict[str, str] | None = None,
) -> bytes:
    output = io.BytesIO()
    with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, data in entries.items():
            zf.writestr(name, data)
        for name, target in (symlinks or {}).items():
            info = zipfile.ZipInfo(name)
            info.external_attr = (stat.S_IFLNK | 0o777) << 16
            zf.writestr(info, target.encode("utf-8"))
    return output.getvalue()


class CheckedInReplayContractTests(unittest.TestCase):
    def test_checked_in_descriptions_match_manifest_and_are_disjoint(self) -> None:
        catalog = json.loads((ROOT / "Shared/ai-models/catalog.json").read_text(encoding="utf-8"))
        replay = json.loads((ROOT / "scripts/ci/ai-replay-tensors.json").read_text(encoding="utf-8"))
        mac_desc = catalog["platforms"]["macos-arm64"]
        win_desc = catalog["platforms"]["windows-x64"]

        self.assertEqual(mac_desc["manifestSha256"], AI_INPUTS.MANIFEST)
        self.assertEqual(win_desc["manifestSha256"], AI_INPUTS.MANIFEST_WINDOWS)
        self.assertEqual(
            mac_desc["url"],
            f"https://github.com/dancancer/RawLab/releases/download/assets-v1/{mac_desc['archiveName']}",
        )
        self.assertEqual(
            win_desc["url"],
            f"https://github.com/dancancer/RawLab/releases/download/assets-v1/{win_desc['archiveName']}",
        )
        mac_paths = {e["path"] for e in mac_desc["entries"]}
        win_paths = {e["path"] for e in win_desc["entries"]}
        for lic in PACKAGE.V2_LICENSE_FILES:
            self.assertIn(lic, mac_paths)
            self.assertIn(lic, win_paths)
        for bundle in PACKAGE.V2_COREML_BUNDLES:
            self.assertIn(bundle, mac_paths)
            self.assertNotIn(bundle, win_paths)
        for onnx in PACKAGE.V2_ONNX_FILES:
            self.assertNotIn(onnx, mac_paths)
            self.assertIn(onnx, win_paths)

        self.assertEqual(replay["schemaVersion"], 1)
        self.assertEqual(replay["kind"], PACKAGE.REPLAY_KIND)
        self.assertRegex(replay["manifestSha256"], r"^[0-9a-f]{64}$")
        self.assertRegex(replay["archiveSha256"], r"^[0-9a-f]{64}$")
        self.assertGreater(replay["archiveBytes"], 0)
        self.assertEqual(
            replay["archiveName"],
            f"rawlab-ai-replay-tensors-{replay['archiveSha256'][:12]}.tar.gz",
        )
        self.assertEqual(
            replay["url"],
            f"https://github.com/dancancer/RawLab/releases/download/assets-v1/{replay['archiveName']}",
        )

        entries = replay["entries"]
        self.assertEqual({e["path"] for e in entries}, PACKAGE.SOURCE_ONLY_TEST_TENSORS)
        self.assertEqual(replay["unpackedBytes"], sum(e["bytes"] for e in entries))
        for entry in entries:
            self.assertEqual(entry["kind"], "file")
            self.assertGreater(entry["bytes"], 0)
            self.assertRegex(entry["sha256"], r"^[0-9a-f]{64}$")

        replay_paths = {e["path"] for e in entries}
        self.assertEqual(mac_paths & replay_paths, set())
        self.assertEqual(win_paths & replay_paths, set())

        # Replay tensors must not enter Shared/assets-manifest.json or Shared/ai-models/catalog.json.
        assets_manifest = json.loads((ROOT / "Shared/assets-manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(set(assets_manifest["groups"]), {"luts", "raw"})
        self.assertNotIn("replay-tensors", catalog.get("platforms", {}))

    def test_build_replay_is_deterministic_and_verifies(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            _, manifest_sha = _make_complete_synthetic_tree(source)
            out1, out2 = root / "out1", root / "out2"
            buf1, buf2 = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(buf1):
                self.assertEqual(
                    PACKAGE.main(["build-replay", "--source", str(source), "--output-dir", str(out1)]),
                    0,
                )
            with contextlib.redirect_stdout(buf2):
                self.assertEqual(
                    PACKAGE.main(["build-replay", "--source", str(source), "--output-dir", str(out2)]),
                    0,
                )
            desc1 = json.loads(buf1.getvalue())
            desc2 = json.loads(buf2.getvalue())
            self.assertEqual(desc1, desc2)
            self.assertEqual(desc1["manifestSha256"], manifest_sha)
            arch1 = out1 / desc1["archiveName"]
            arch2 = out2 / desc2["archiveName"]
            self.assertEqual(arch1.read_bytes(), arch2.read_bytes())
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(
                    PACKAGE.main(["verify", "--archive", str(arch1), "--description", str(out1 / f"{arch1.name}.json")]),
                    0,
                )

            # Removing one replay tensor must fail build-replay.
            (source / "raw-b.f32").unlink()
            stderr = io.StringIO()
            with contextlib.redirect_stderr(stderr):
                self.assertEqual(
                    PACKAGE.main(["build-replay", "--source", str(source), "--output-dir", str(root / "out3")]),
                    2,
                )
            self.assertIn("Missing required replay tensor: raw-b.f32", stderr.getvalue())


class AIInputsRestoreTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.source = self.root / "source"
        _, self.manifest_sha = _make_complete_synthetic_tree(self.source)

        self.serve_dir = self.root / "serve"
        self.serve_dir.mkdir()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(
                PACKAGE.main([
                    "build", "--source", str(self.source),
                    "--output-dir", str(self.serve_dir), "--platform", "macos-arm64",
                ]),
                0,
            )
            replay_out = io.StringIO()
            with contextlib.redirect_stdout(replay_out):
                self.assertEqual(
                    PACKAGE.main(["build-replay", "--source", str(self.source), "--output-dir", str(self.serve_dir)]),
                    0,
                )
        model_archive = next(self.serve_dir.glob("rawlab-ai-macos-arm64-*.tar.gz"))
        self.model_archive = model_archive
        self.model_desc = json.loads((self.serve_dir / f"{model_archive.name}.json").read_text(encoding="utf-8"))
        self.replay_desc = json.loads(replay_out.getvalue())
        self.replay_archive = self.serve_dir / self.replay_desc["archiveName"]

        self.server, self.base_url, self.requests = _start_http_server(self.serve_dir)
        self.addCleanup(self._stop_server)

        self.model_desc["url"] = f"{self.base_url}/{self.model_desc['archiveName']}"
        self.replay_desc["url"] = f"{self.base_url}/{self.replay_desc['archiveName']}"

        self.catalog_path = self.root / "catalog.json"
        self.replay_path = self.root / "ai-replay-tensors.json"
        self._write_descriptions(self.model_desc, self.replay_desc)

    def _stop_server(self) -> None:
        self.server.shutdown()
        self.server.server_close()

    def _write_descriptions(self, model_desc: dict, replay_desc: dict) -> None:
        catalog = {"schemaVersion": 1, "platforms": {"macos-arm64": model_desc}}
        self.catalog_path.write_text(json.dumps(catalog, indent=2) + "\n", encoding="utf-8")
        self.replay_path.write_text(json.dumps(replay_desc, indent=2) + "\n", encoding="utf-8")

    def _run_ai_inputs(
        self,
        argv: list[str],
        *,
        env: dict[str, str],
        extra_patches: tuple = (),
    ) -> str:
        stdout = io.StringIO()
        clean_env = {
            k: v for k, v in os.environ.items()
            if k not in ("RAWLAB_AI_SHARED_CACHE", "RAWLAB_DUALDN_MODEL_DIR", "RAWLAB_LOCAL_CACHE", "GITHUB_ENV")
        }
        clean_env.update(env)
        with contextlib.ExitStack() as stack:
            stack.enter_context(mock.patch.dict(os.environ, clean_env, clear=True))
            stack.enter_context(mock.patch.object(AI_INPUTS, "MANIFEST", self.manifest_sha))
            stack.enter_context(mock.patch.object(AI_INPUTS, "CATALOG_PATH", self.catalog_path))
            stack.enter_context(mock.patch.object(AI_INPUTS, "REPLAY_DESCRIPTION_PATH", self.replay_path))
            stack.enter_context(mock.patch.object(AI_INPUTS._PREPARE.time, "sleep", lambda _s: None))
            for cm in extra_patches:
                stack.enter_context(cm)
            stack.enter_context(contextlib.redirect_stdout(stdout))
            AI_INPUTS.main(argv)
        return stdout.getvalue()

    def _complete_dir(self, cache: Path) -> Path:
        return cache / "ai-models" / self.manifest_sha / "complete"

    def _assert_no_complete_or_stage(self, cache: Path) -> None:
        manifest_dir = cache / "ai-models" / self.manifest_sha
        self.assertFalse((manifest_dir / "complete").exists())
        if manifest_dir.exists():
            self.assertEqual(list(manifest_dir.glob(".stage-*")), [])

    def test_fresh_cache_assembles_from_local_http_for_windows_and_macos(self) -> None:
        win_cache = self.root / "cache-win"
        out = self._run_ai_inputs(["--platform", "windows", "--arch", "x86_64"], env={"RAWLAB_AI_SHARED_CACHE": str(win_cache)})
        values = json.loads(out)
        complete = self._complete_dir(win_cache)
        self.assertTrue(complete.is_dir())
        self.assertEqual(values["RAWLAB_DUALDN"], "1")
        self.assertEqual(values["RAWLAB_DUALDN_MODEL_DIR"], str(complete.resolve()))
        self.assertEqual(values["RAWLAB_DUALDN_MANIFEST_SHA256"], self.manifest_sha)
        self.assertEqual(list(complete.parent.glob(".stage-*")), [])

        # Every file in the assembled tree matches the source complete tree.
        expected_files, _ = PACKAGE._walk_model_tree(self.source)
        actual_files, _ = PACKAGE._walk_model_tree(complete)
        self.assertEqual(set(actual_files), set(expected_files))
        for rel in expected_files:
            self.assertEqual((complete / rel).read_bytes(), (self.source / rel).read_bytes(), rel)

        # macOS arm64 assembles the same single-manifest complete directory (with pre-cached synthetic ORT).
        mac_cache = self.root / "cache-mac"
        ort_root = mac_cache / "onnxruntime/1.23.2"
        ort_name = "onnxruntime-osx-arm64-1.23.2"
        ort_lib = ort_root / ort_name / "lib/libonnxruntime.1.23.2.dylib"
        ort_lib.parent.mkdir(parents=True)
        ort_lib.write_bytes(b"synthetic-ort-dylib")
        lib_sha = hashlib.sha256(b"synthetic-ort-dylib").hexdigest()
        mac_out = self._run_ai_inputs(
            ["--platform", "macos", "--arch", "arm64"],
            env={"RAWLAB_AI_SHARED_CACHE": str(mac_cache)},
            extra_patches=(
                mock.patch.dict(AI_INPUTS.ORT_LIBRARY, {"arm64": lib_sha}),
            ),
        )
        mac_values = json.loads(mac_out)
        mac_complete = self._complete_dir(mac_cache)
        self.assertTrue(mac_complete.is_dir())
        self.assertEqual(mac_values["RAWLAB_DUALDN_MODEL_DIR"], str(mac_complete.resolve()))
        self.assertEqual(mac_values["RAWLAB_ONNXRUNTIME_ROOT"], str((ort_root / ort_name).resolve()))

    def test_wrong_archive_size_fails_before_decompression_and_leaves_no_complete(self) -> None:
        for which in ("model", "replay"):
            with self.subTest(archive=which):
                cache = self.root / f"cache-bad-size-{which}"
                model_desc = copy.deepcopy(self.model_desc)
                replay_desc = copy.deepcopy(self.replay_desc)
                target = model_desc if which == "model" else replay_desc
                target["archiveBytes"] += 1
                self._write_descriptions(model_desc, replay_desc)
                with self.assertRaisesRegex(RuntimeError, "Size mismatch"):
                    self._run_ai_inputs(
                        ["--platform", "windows", "--arch", "x86_64"],
                        env={"RAWLAB_AI_SHARED_CACHE": str(cache)},
                        extra_patches=(
                            mock.patch.object(
                                AI_INPUTS._PREPARE,
                                "_safe_extract_tar_gz",
                                side_effect=AssertionError("must not extract bad-size archive"),
                            ) if which == "model" else contextlib.nullcontext(),
                            mock.patch.object(
                                AI_INPUTS._PACKAGE,
                                "_archive_inventory",
                                side_effect=AssertionError("must not parse bad-size archive"),
                            ) if which == "model" else contextlib.nullcontext(),
                        ),
                    )
                self._assert_no_complete_or_stage(cache)

    def test_wrong_archive_sha256_fails_before_decompression_and_leaves_no_complete(self) -> None:
        cache = self.root / "cache-bad-sha"
        model_desc = copy.deepcopy(self.model_desc)
        model_desc["archiveSha256"] = ("0" if model_desc["archiveSha256"][0] != "0" else "1") + model_desc["archiveSha256"][1:]
        self._write_descriptions(model_desc, self.replay_desc)
        with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch"):
            self._run_ai_inputs(
                ["--platform", "windows", "--arch", "x86_64"],
                env={"RAWLAB_AI_SHARED_CACHE": str(cache)},
                extra_patches=(
                    mock.patch.object(
                        AI_INPUTS._PREPARE,
                        "_safe_extract_tar_gz",
                        side_effect=AssertionError("must not extract bad-sha archive"),
                    ),
                    mock.patch.object(
                        AI_INPUTS._PACKAGE,
                        "_archive_inventory",
                        side_effect=AssertionError("must not parse bad-sha archive"),
                    ),
                ),
            )
        self._assert_no_complete_or_stage(cache)

    def test_archive_member_not_in_description_fails_with_no_complete(self) -> None:
        cache = self.root / "cache-extra-member"
        specs = [
            {"name": name, "kind": "file", "data": (self.source / name).read_bytes()}
            for name in sorted(PACKAGE.SOURCE_ONLY_TEST_TENSORS)
        ]
        specs.append({"name": "zzz-unexpected.f32", "kind": "file", "data": b"evil"})
        crafted_bytes = _write_crafted_tar_gz(specs)
        crafted_sha = hashlib.sha256(crafted_bytes).hexdigest()
        crafted_name = f"rawlab-ai-replay-tensors-{crafted_sha[:12]}.tar.gz"
        (self.serve_dir / crafted_name).write_bytes(crafted_bytes)

        replay_desc = copy.deepcopy(self.replay_desc)
        replay_desc["archiveName"] = crafted_name
        replay_desc["archiveSha256"] = crafted_sha
        replay_desc["archiveBytes"] = len(crafted_bytes)
        replay_desc["url"] = f"{self.base_url}/{crafted_name}"
        self._write_descriptions(self.model_desc, replay_desc)

        with self.assertRaisesRegex(ValueError, "more members than the description"):
            self._run_ai_inputs(["--platform", "windows", "--arch", "x86_64"], env={"RAWLAB_AI_SHARED_CACHE": str(cache)})
        self._assert_no_complete_or_stage(cache)

    def test_link_member_fails_with_no_complete(self) -> None:
        for link_kind in ("symlink", "hardlink"):
            with self.subTest(link_kind=link_kind):
                cache = self.root / f"cache-{link_kind}"
                tensors = sorted(PACKAGE.SOURCE_ONLY_TEST_TENSORS)
                specs = [
                    {"name": name, "kind": "file", "data": (self.source / name).read_bytes()}
                    for name in tensors[:-1]
                ]
                specs.append({"name": tensors[-1], "kind": link_kind, "linkname": tensors[0]})
                crafted_bytes = _write_crafted_tar_gz(specs)
                crafted_sha = hashlib.sha256(crafted_bytes).hexdigest()
                crafted_name = f"rawlab-ai-replay-tensors-{crafted_sha[:12]}.tar.gz"
                (self.serve_dir / crafted_name).write_bytes(crafted_bytes)

                replay_desc = copy.deepcopy(self.replay_desc)
                replay_desc["archiveName"] = crafted_name
                replay_desc["archiveSha256"] = crafted_sha
                replay_desc["archiveBytes"] = len(crafted_bytes)
                replay_desc["url"] = f"{self.base_url}/{crafted_name}"
                self._write_descriptions(self.model_desc, replay_desc)

                with self.assertRaisesRegex(ValueError, "Refusing link member"):
                    self._run_ai_inputs(
                        ["--platform", "windows", "--arch", "x86_64"],
                        env={"RAWLAB_AI_SHARED_CACHE": str(cache)},
                    )
                self._assert_no_complete_or_stage(cache)

    def test_tampered_tensor_content_fails_with_no_complete(self) -> None:
        cache = self.root / "cache-tampered-tensor"
        specs = []
        for name in sorted(PACKAGE.SOURCE_ONLY_TEST_TENSORS):
            data = (self.source / name).read_bytes()
            if name == "raw-b.f32":
                data = b"XXXX"  # same 4-byte size, different content
            specs.append({"name": name, "kind": "file", "data": data})
        crafted_bytes = _write_crafted_tar_gz(specs)
        crafted_sha = hashlib.sha256(crafted_bytes).hexdigest()
        crafted_name = f"rawlab-ai-replay-tensors-{crafted_sha[:12]}.tar.gz"
        (self.serve_dir / crafted_name).write_bytes(crafted_bytes)

        replay_desc = copy.deepcopy(self.replay_desc)
        replay_desc["archiveName"] = crafted_name
        replay_desc["archiveSha256"] = crafted_sha
        replay_desc["archiveBytes"] = len(crafted_bytes)
        replay_desc["url"] = f"{self.base_url}/{crafted_name}"
        self._write_descriptions(self.model_desc, replay_desc)

        with self.assertRaisesRegex(ValueError, "Archive members do not match the description"):
            self._run_ai_inputs(["--platform", "windows", "--arch", "x86_64"], env={"RAWLAB_AI_SHARED_CACHE": str(cache)})
        self._assert_no_complete_or_stage(cache)

    def test_existing_valid_directory_triggers_no_download(self) -> None:
        cache = self.root / "cache-existing-valid"
        complete = self._complete_dir(cache)
        _make_complete_synthetic_tree(complete)
        self.requests.clear()
        out = self._run_ai_inputs(
            ["--platform", "windows", "--arch", "x86_64"],
            env={"RAWLAB_AI_SHARED_CACHE": str(cache)},
            extra_patches=(
                mock.patch.object(
                    AI_INPUTS._PREPARE,
                    "download_with_retry",
                    side_effect=AssertionError("must not download when complete exists"),
                ),
            ),
        )
        values = json.loads(out)
        self.assertEqual(values["RAWLAB_DUALDN_MODEL_DIR"], str(complete.resolve()))
        self.assertEqual(self.requests, [])

    def test_existing_invalid_default_directory_fails_without_overwriting(self) -> None:
        cache = self.root / "cache-existing-invalid"
        complete = self._complete_dir(cache)
        complete.mkdir(parents=True)
        sentinel = complete / "admin-placed.txt"
        sentinel.write_text("do not delete\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Provision the licensed DualDn/Restormer package"):
            self._run_ai_inputs(
                ["--platform", "windows", "--arch", "x86_64"],
                env={"RAWLAB_AI_SHARED_CACHE": str(cache)},
                extra_patches=(
                    mock.patch.object(
                        AI_INPUTS._PREPARE,
                        "download_with_retry",
                        side_effect=AssertionError("must not download over existing directory"),
                    ),
                ),
            )
        self.assertEqual(sentinel.read_text(encoding="utf-8"), "do not delete\n")

    def test_explicit_rawlab_dualdn_model_dir_missing_keeps_error_without_download(self) -> None:
        missing = self.root / "explicit-missing"
        with self.assertRaisesRegex(ValueError, "Provision the licensed DualDn/Restormer package"):
            self._run_ai_inputs(
                ["--platform", "windows", "--arch", "x86_64"],
                env={
                    "RAWLAB_AI_SHARED_CACHE": str(self.root / "unused-cache"),
                    "RAWLAB_DUALDN_MODEL_DIR": str(missing),
                },
                extra_patches=(
                    mock.patch.object(
                        AI_INPUTS._PREPARE,
                        "download_with_retry",
                        side_effect=AssertionError("must not download when RAWLAB_DUALDN_MODEL_DIR is set"),
                    ),
                ),
            )
        self.assertFalse(missing.exists())

    def _serve_synthetic_ort_nupkg(
        self,
        filename: str,
        *,
        arm64_dylib: bytes = b"synthetic-arm64-dylib",
        x64_dylib: bytes = b"synthetic-x64-dylib",
        extra_entries: dict[str, bytes] | None = None,
        symlinks: dict[str, str] | None = None,
    ) -> tuple[dict, dict[str, str]]:
        entries = {
            "runtimes/osx-arm64/native/libonnxruntime.dylib": arm64_dylib,
            "runtimes/osx-x64/native/libonnxruntime.dylib": x64_dylib,
            "runtimes/win-x64/native/onnxruntime.dll": b"unused-windows-dll",
            "build/native/include/onnxruntime_cxx_api.h": b"// cxx api\n",
            "build/native/include/onnxruntime_c_api.h": b"// c api\n",
            "LICENSE": b"MIT license fixture\n",
            "ThirdPartyNotices.txt": b"Third-party notices fixture\n",
        }
        if extra_entries:
            entries.update(extra_entries)
        package_bytes = _write_synthetic_ort_nupkg(entries, symlinks=symlinks)
        (self.serve_dir / filename).write_bytes(package_bytes)
        package_spec = {
            "url": f"{self.base_url}/{filename}",
            "archiveName": filename,
            "archiveSha256": hashlib.sha256(package_bytes).hexdigest(),
            "archiveBytes": len(package_bytes),
        }
        lib_pins = {
            "arm64": hashlib.sha256(arm64_dylib).hexdigest(),
            "x86_64": hashlib.sha256(x64_dylib).hexdigest(),
        }
        return package_spec, lib_pins

    def _assert_no_ort_runtime_or_stage(self, cache: Path, arch: str) -> None:
        ort_root = cache / "onnxruntime" / AI_INPUTS.ORT_VERSION
        self.assertFalse((ort_root / f"onnxruntime-osx-{arch}-{AI_INPUTS.ORT_VERSION}").exists())
        if ort_root.exists():
            self.assertEqual(list(ort_root.glob(".stage-*")), [])

    def test_macos_ort_fresh_assembly_from_nuget_for_both_architectures(self) -> None:
        package_spec, lib_pins = self._serve_synthetic_ort_nupkg("ort-valid.nupkg")
        expected_dylibs = {"arm64": b"synthetic-arm64-dylib", "x86_64": b"synthetic-x64-dylib"}
        for arch in ("arm64", "x86_64"):
            with self.subTest(arch=arch):
                cache = self.root / f"cache-ort-fresh-{arch}"
                out = self._run_ai_inputs(
                    ["--platform", "macos", "--arch", arch],
                    env={
                        "RAWLAB_AI_SHARED_CACHE": str(cache),
                        "RAWLAB_DUALDN_MODEL_DIR": str(self.source),
                    },
                    extra_patches=(
                        mock.patch.dict(AI_INPUTS.ORT_PACKAGE, package_spec),
                        mock.patch.dict(AI_INPUTS.ORT_LIBRARY, lib_pins),
                    ),
                )
                values = json.loads(out)
                runtime = cache / "onnxruntime" / AI_INPUTS.ORT_VERSION / f"onnxruntime-osx-{arch}-{AI_INPUTS.ORT_VERSION}"
                self.assertEqual(values["RAWLAB_ONNXRUNTIME_ROOT"], str(runtime.resolve()))
                self.assertEqual(list(runtime.parent.glob(".stage-*")), [])
                self.assertEqual((runtime / "VERSION_NUMBER").read_text(encoding="utf-8"), f"{AI_INPUTS.ORT_VERSION}\n")
                self.assertEqual((runtime / "LICENSE").read_bytes(), b"MIT license fixture\n")
                self.assertEqual((runtime / "ThirdPartyNotices.txt").read_bytes(), b"Third-party notices fixture\n")
                self.assertEqual((runtime / "include/onnxruntime_cxx_api.h").read_bytes(), b"// cxx api\n")
                self.assertEqual((runtime / "include/onnxruntime_c_api.h").read_bytes(), b"// c api\n")
                dylib = runtime / f"lib/libonnxruntime.{AI_INPUTS.ORT_VERSION}.dylib"
                self.assertEqual(dylib.read_bytes(), expected_dylibs[arch])
                self.assertTrue(dylib.stat().st_mode & 0o111)
                symlink = runtime / "lib/libonnxruntime.dylib"
                self.assertTrue(symlink.is_symlink())
                self.assertEqual(os.readlink(symlink), dylib.name)
                self.assertFalse((runtime / "runtimes").exists())
                self.assertFalse((runtime / "build").exists())

    def test_macos_ort_wrong_package_checksum_rejected_before_unpacking(self) -> None:
        package_spec, lib_pins = self._serve_synthetic_ort_nupkg("ort-bad-check.nupkg")
        for field, expected_error in (("archiveSha256", "SHA-256 mismatch"), ("archiveBytes", "Size mismatch")):
            with self.subTest(field=field):
                cache = self.root / f"cache-ort-bad-{field}"
                bad_spec = dict(package_spec)
                if field == "archiveSha256":
                    bad_spec[field] = ("0" if bad_spec[field][0] != "0" else "1") + bad_spec[field][1:]
                else:
                    bad_spec[field] += 1
                with self.assertRaisesRegex(RuntimeError, expected_error):
                    self._run_ai_inputs(
                        ["--platform", "macos", "--arch", "arm64"],
                        env={
                            "RAWLAB_AI_SHARED_CACHE": str(cache),
                            "RAWLAB_DUALDN_MODEL_DIR": str(self.source),
                        },
                        extra_patches=(
                            mock.patch.dict(AI_INPUTS.ORT_PACKAGE, bad_spec),
                            mock.patch.dict(AI_INPUTS.ORT_LIBRARY, lib_pins),
                            mock.patch.object(
                                AI_INPUTS,
                                "_extract_ort_nuget_package",
                                side_effect=AssertionError("must not unpack unverified NuGet package"),
                            ),
                        ),
                    )
                self._assert_no_ort_runtime_or_stage(cache, "arm64")

    def test_macos_ort_library_pin_mismatch_leaves_no_runtime_directory(self) -> None:
        package_spec, lib_pins = self._serve_synthetic_ort_nupkg("ort-bad-lib.nupkg")
        wrong_lib_sha = ("0" if lib_pins["arm64"][0] != "0" else "1") + lib_pins["arm64"][1:]
        cache = self.root / "cache-ort-bad-lib"
        with self.assertRaisesRegex(ValueError, "ONNX Runtime library SHA-256 mismatch"):
            self._run_ai_inputs(
                ["--platform", "macos", "--arch", "arm64"],
                env={
                    "RAWLAB_AI_SHARED_CACHE": str(cache),
                    "RAWLAB_DUALDN_MODEL_DIR": str(self.source),
                },
                extra_patches=(
                    mock.patch.dict(AI_INPUTS.ORT_PACKAGE, package_spec),
                    mock.patch.dict(AI_INPUTS.ORT_LIBRARY, {"arm64": wrong_lib_sha}),
                ),
            )
        self._assert_no_ort_runtime_or_stage(cache, "arm64")

    def test_macos_ort_existing_runtime_directory_used_offline(self) -> None:
        for with_old_tgz in (False, True):
            with self.subTest(with_old_tgz=with_old_tgz):
                cache = self.root / f"cache-ort-existing-{with_old_tgz}"
                ort_root = cache / "onnxruntime" / AI_INPUTS.ORT_VERSION
                runtime = ort_root / f"onnxruntime-osx-arm64-{AI_INPUTS.ORT_VERSION}"
                dylib = runtime / f"lib/libonnxruntime.{AI_INPUTS.ORT_VERSION}.dylib"
                dylib.parent.mkdir(parents=True)
                dylib.write_bytes(b"existing-old-archive-dylib")
                if with_old_tgz:
                    (ort_root / f"{runtime.name}.tgz").write_bytes(b"stale-or-present-tgz")
                lib_sha = hashlib.sha256(b"existing-old-archive-dylib").hexdigest()
                self.requests.clear()
                out = self._run_ai_inputs(
                    ["--platform", "macos", "--arch", "arm64"],
                    env={
                        "RAWLAB_AI_SHARED_CACHE": str(cache),
                        "RAWLAB_DUALDN_MODEL_DIR": str(self.source),
                    },
                    extra_patches=(
                        mock.patch.dict(AI_INPUTS.ORT_LIBRARY, {"arm64": lib_sha}),
                        mock.patch.object(
                            AI_INPUTS._PREPARE,
                            "download_with_retry",
                            side_effect=AssertionError("must not download when runtime directory exists"),
                        ),
                    ),
                )
                values = json.loads(out)
                self.assertEqual(values["RAWLAB_ONNXRUNTIME_ROOT"], str(runtime.resolve()))
                self.assertEqual(self.requests, [])

    def test_macos_ort_existing_runtime_with_wrong_library_fails_without_download(self) -> None:
        cache = self.root / "cache-ort-existing-bad"
        runtime = cache / "onnxruntime" / AI_INPUTS.ORT_VERSION / f"onnxruntime-osx-arm64-{AI_INPUTS.ORT_VERSION}"
        dylib = runtime / f"lib/libonnxruntime.{AI_INPUTS.ORT_VERSION}.dylib"
        dylib.parent.mkdir(parents=True)
        dylib.write_bytes(b"not-the-pinned-library")
        self.requests.clear()
        with self.assertRaisesRegex(ValueError, "Cached ONNX Runtime library SHA-256 mismatch"):
            self._run_ai_inputs(
                ["--platform", "macos", "--arch", "arm64"],
                env={
                    "RAWLAB_AI_SHARED_CACHE": str(cache),
                    "RAWLAB_DUALDN_MODEL_DIR": str(self.source),
                },
                extra_patches=(
                    mock.patch.object(
                        AI_INPUTS._PREPARE,
                        "download_with_retry",
                        side_effect=AssertionError("must not download over an existing runtime directory"),
                    ),
                ),
            )
        self.assertEqual(dylib.read_bytes(), b"not-the-pinned-library")
        self.assertEqual(self.requests, [])

    def test_macos_ort_refuses_path_traversal_and_symlink_in_nuget(self) -> None:
        cases = (
            (
                "traversal",
                {"build/native/include/../../escape.h": b"evil"},
                None,
                "Refusing unsafe path",
            ),
            (
                "symlink",
                None,
                {"build/native/include/link.h": "/etc/passwd"},
                "Refusing symlink member",
            ),
        )
        for label, extra_entries, symlinks, expected_error in cases:
            with self.subTest(case=label):
                package_spec, lib_pins = self._serve_synthetic_ort_nupkg(
                    f"ort-{label}.nupkg",
                    extra_entries=extra_entries,
                    symlinks=symlinks,
                )
                cache = self.root / f"cache-ort-{label}"
                with self.assertRaisesRegex(ValueError, expected_error):
                    self._run_ai_inputs(
                        ["--platform", "macos", "--arch", "arm64"],
                        env={
                            "RAWLAB_AI_SHARED_CACHE": str(cache),
                            "RAWLAB_DUALDN_MODEL_DIR": str(self.source),
                        },
                        extra_patches=(
                            mock.patch.dict(AI_INPUTS.ORT_PACKAGE, package_spec),
                            mock.patch.dict(AI_INPUTS.ORT_LIBRARY, lib_pins),
                        ),
                    )
                self._assert_no_ort_runtime_or_stage(cache, "arm64")
                self.assertFalse((cache / "onnxruntime" / AI_INPUTS.ORT_VERSION / "escape.h").exists())

    def test_mid_restore_failure_leaves_no_complete_or_staging_dir(self) -> None:
        cache = self.root / "cache-interrupted"
        replay_desc = copy.deepcopy(self.replay_desc)
        replay_desc["url"] = f"{self.base_url}/does-not-exist.tar.gz"
        self._write_descriptions(self.model_desc, replay_desc)
        with self.assertRaisesRegex(RuntimeError, "Failed to download"):
            self._run_ai_inputs(
                ["--platform", "windows", "--arch", "x86_64"],
                env={"RAWLAB_AI_SHARED_CACHE": str(cache)},
            )
        self._assert_no_complete_or_stage(cache)

    def test_v2_restore_and_tamper_rejection_both_platforms(self) -> None:
        v2_source = self.root / "v2-source"
        _make_complete_synthetic_v2_tree(v2_source)
        v2_serve = self.root / "v2-serve"
        v2_serve.mkdir()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(
                PACKAGE.main(["build", "--source", str(v2_source), "--output-dir", str(v2_serve), "--platform", "macos-arm64"]),
                0,
            )
            self.assertEqual(
                PACKAGE.main(["build", "--source", str(v2_source), "--output-dir", str(v2_serve), "--platform", "windows-x64"]),
                0,
            )
        mac_archive = next(v2_serve.glob("rawlab-ai-macos-arm64-*.tar.gz"))
        win_archive = next(v2_serve.glob("rawlab-ai-windows-x64-*.tar.gz"))
        mac_desc = json.loads((v2_serve / f"{mac_archive.name}.json").read_text(encoding="utf-8"))
        win_desc = json.loads((v2_serve / f"{win_archive.name}.json").read_text(encoding="utf-8"))

        server, base_url, v2_requests = _start_http_server(v2_serve)
        self.addCleanup(lambda: (server.shutdown(), server.server_close()))
        mac_desc["url"] = f"{base_url}/{mac_desc['archiveName']}"
        win_desc["url"] = f"{base_url}/{win_desc['archiveName']}"
        v2_catalog_path = self.root / "v2-catalog.json"
        v2_catalog_path.write_text(
            json.dumps({"schemaVersion": 1, "platforms": {"macos-arm64": mac_desc, "windows-x64": win_desc}}, indent=2) + "\n",
            encoding="utf-8",
        )

        # Windows v2 restore: ONNX files + 3 licenses, no CoreML bundles.
        win_cache = self.root / "v2-cache-win"
        win_out = self._run_ai_inputs(
            ["--platform", "windows", "--arch", "x86_64"],
            env={"RAWLAB_AI_SHARED_CACHE": str(win_cache)},
            extra_patches=(
                mock.patch.object(AI_INPUTS, "CATALOG_PATH", v2_catalog_path),
                mock.patch.object(AI_INPUTS, "V2_MACOS_MANIFEST", mac_desc["manifestSha256"]),
                mock.patch.object(AI_INPUTS, "MANIFEST", mac_desc["manifestSha256"]),
                mock.patch.object(AI_INPUTS, "MANIFEST_WINDOWS", win_desc["manifestSha256"]),
            ),
        )
        win_vals = json.loads(win_out)
        win_complete = Path(win_vals["RAWLAB_DUALDN_MODEL_DIR"])
        self.assertEqual(win_vals["RAWLAB_DUALDN_MANIFEST_SHA256"], win_desc["manifestSha256"])
        for name in (*PACKAGE.V2_ONNX_FILES, *PACKAGE.V2_LICENSE_FILES, "manifest.json"):
            self.assertTrue((win_complete / name).is_file(), f"missing {name} in windows v2 restore")
        for bundle in PACKAGE.V2_COREML_BUNDLES:
            self.assertFalse((win_complete / bundle).exists(), f"unexpected {bundle} in windows v2 restore")

        # macOS v2 restore: CoreML bundles + 3 licenses, no ONNX files.
        mac_cache = self.root / "v2-cache-mac"
        ort_lib = mac_cache / "onnxruntime" / AI_INPUTS.ORT_VERSION / f"onnxruntime-osx-arm64-{AI_INPUTS.ORT_VERSION}" / f"lib/libonnxruntime.{AI_INPUTS.ORT_VERSION}.dylib"
        ort_lib.parent.mkdir(parents=True)
        ort_lib.write_bytes(b"synthetic-v2-ort")
        ort_sha = hashlib.sha256(b"synthetic-v2-ort").hexdigest()
        mac_out = self._run_ai_inputs(
            ["--platform", "macos", "--arch", "arm64"],
            env={"RAWLAB_AI_SHARED_CACHE": str(mac_cache)},
            extra_patches=(
                mock.patch.object(AI_INPUTS, "CATALOG_PATH", v2_catalog_path),
                mock.patch.object(AI_INPUTS, "V2_MACOS_MANIFEST", mac_desc["manifestSha256"]),
                mock.patch.object(AI_INPUTS, "MANIFEST", mac_desc["manifestSha256"]),
                mock.patch.object(AI_INPUTS, "MANIFEST_WINDOWS", win_desc["manifestSha256"]),
                mock.patch.dict(AI_INPUTS.ORT_LIBRARY, {"arm64": ort_sha}),
            ),
        )
        mac_vals = json.loads(mac_out)
        mac_complete = Path(mac_vals["RAWLAB_DUALDN_MODEL_DIR"])
        self.assertEqual(mac_vals["RAWLAB_DUALDN_MANIFEST_SHA256"], mac_desc["manifestSha256"])
        for bundle in PACKAGE.V2_COREML_BUNDLES:
            self.assertTrue((mac_complete / bundle / "model.mil").is_file(), f"missing {bundle} in macos v2 restore")
        for lic in (*PACKAGE.V2_LICENSE_FILES, "manifest.json"):
            self.assertTrue((mac_complete / lic).is_file(), f"missing {lic} in macos v2 restore")
        for onnx in PACKAGE.V2_ONNX_FILES:
            self.assertFalse((mac_complete / onnx).exists(), f"unexpected {onnx} in macos v2 restore")

        # Tamper rejection: corrupt Windows archive bytes and verify restore fails cleanly.
        tampered_cache = self.root / "v2-cache-tampered"
        orig_bytes = win_archive.read_bytes()
        win_archive.write_bytes(orig_bytes[:-1] + bytes([orig_bytes[-1] ^ 0xFF]))
        v2_requests.clear()
        with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch"):
            self._run_ai_inputs(
                ["--platform", "windows", "--arch", "x86_64"],
                env={"RAWLAB_AI_SHARED_CACHE": str(tampered_cache)},
                extra_patches=(
                    mock.patch.object(AI_INPUTS, "CATALOG_PATH", v2_catalog_path),
                    mock.patch.object(AI_INPUTS, "V2_MACOS_MANIFEST", mac_desc["manifestSha256"]),
                    mock.patch.object(AI_INPUTS, "MANIFEST", mac_desc["manifestSha256"]),
                    mock.patch.object(AI_INPUTS, "MANIFEST_WINDOWS", win_desc["manifestSha256"]),
                ),
            )
        self.assertIn(f"/{win_desc['archiveName']}", v2_requests)
        self.assertFalse((tampered_cache / "ai-models" / win_desc["manifestSha256"] / "complete").exists())

    @staticmethod
    def _set_tree_mtime(path: Path, mtime: float) -> None:
        if path.is_dir() and not path.is_symlink():
            for root, dirs, files in os.walk(path, topdown=False, followlinks=False):
                root_path = Path(root)
                for name in (*files, *dirs):
                    target = root_path / name
                    if not target.is_symlink():
                        os.utime(target, (mtime, mtime))
        os.utime(path, (mtime, mtime))

    def test_prune_ai_cache_removes_stale_stages_and_old_versions_safely(self) -> None:
        now = 1_800_000_000.0
        stale_stage_time = now - AI_INPUTS.STALE_STAGE_SECONDS - 60
        recent_stage_time = now - 60
        old_ver_time = now - AI_INPUTS.UNUSED_CACHE_SECONDS - 60
        recent_ver_time = now - 60
        active_manifest = "a" * 64
        old_manifest = "b" * 64
        recent_old_manifest = "c" * 64
        locked_old_manifest = "d" * 64
        live_stage_old_manifest = "e" * 64

        cache = self.root / "prune-cache"
        models = cache / "ai-models"
        active_dir = models / active_manifest
        (active_dir / "complete").mkdir(parents=True)
        stale_active_stage = active_dir / ".stage-stale"
        (stale_active_stage / "nested").mkdir(parents=True)
        (stale_active_stage / "nested" / "part.bin").write_bytes(b"old")
        recent_active_stage = active_dir / ".stage-recent"
        (recent_active_stage / "nested").mkdir(parents=True)
        (recent_active_stage / "nested" / "part.bin").write_bytes(b"new")
        marker_locked_stage = active_dir / ".stage-marker-lock"
        marker_locked_stage.mkdir()
        (active_dir / ".stage-marker-lock.lock").mkdir()
        inner_locked_stage = active_dir / ".stage-inner-lock"
        inner_locked_stage.mkdir()
        (inner_locked_stage / ".lock").write_bytes(b"")
        symlink_target = self.root / "outside-stage-target"
        symlink_target.mkdir()
        (symlink_target / "keep.txt").write_text("safe", encoding="utf-8")
        symlink_stage = active_dir / ".stage-symlink"
        symlink_stage.symlink_to(symlink_target)
        unrelated_dir = models / "not-a-manifest-sha"
        unrelated_dir.mkdir()
        root_stale_stage = models / ".stage-root-stale"
        root_stale_stage.mkdir()

        old_dir = models / old_manifest
        (old_dir / "complete").mkdir(parents=True)
        (old_dir / ".lock").write_bytes(b"")  # unlocked leftover lock file must not block pruning
        recent_old_dir = models / recent_old_manifest
        (recent_old_dir / "complete").mkdir(parents=True)
        recent_old_stale_stage = recent_old_dir / ".stage-stale"
        recent_old_stale_stage.mkdir()
        locked_old_dir = models / locked_old_manifest
        (locked_old_dir / "complete").mkdir(parents=True)
        (models / f"{locked_old_manifest}.lock").mkdir()
        live_stage_old_dir = models / live_stage_old_manifest
        (live_stage_old_dir / "complete").mkdir(parents=True)
        live_stage_in_old = live_stage_old_dir / ".stage-live"
        live_stage_in_old.mkdir()

        # ORT versions and runtimes.
        ort_active = cache / "onnxruntime" / AI_INPUTS.ORT_VERSION
        keep_rt = ort_active / f"onnxruntime-osx-arm64-{AI_INPUTS.ORT_VERSION}"
        old_arch_rt = ort_active / f"onnxruntime-osx-x86_64-{AI_INPUTS.ORT_VERSION}"
        ort_stale_stage = ort_active / ".stage-ort-stale"
        ort_old_ver = cache / "onnxruntime" / "1.20.0"
        for path in (keep_rt, old_arch_rt, ort_stale_stage, ort_old_ver):
            path.mkdir(parents=True)

        # Backdate directories so only explicit recency protections keep recent ones.
        for path in (
            active_dir,
            stale_active_stage,
            marker_locked_stage,
            inner_locked_stage,
            unrelated_dir,
            root_stale_stage,
            old_dir,
            recent_old_stale_stage,
            locked_old_dir,
            live_stage_old_dir,
            ort_active,
            keep_rt,
            old_arch_rt,
            ort_stale_stage,
            ort_old_ver,
        ):
            self._set_tree_mtime(path, old_ver_time if path in (old_dir, locked_old_dir, live_stage_old_dir, old_arch_rt, ort_old_ver, active_dir, keep_rt, ort_active) else stale_stage_time)
        # Keep the directory timestamp old while its nested file is fresh.
        self._set_tree_mtime(recent_active_stage, stale_stage_time)
        os.utime(recent_active_stage / "nested" / "part.bin", (recent_stage_time, recent_stage_time))
        self._set_tree_mtime(recent_old_dir, recent_ver_time)
        self._set_tree_mtime(recent_old_stale_stage, stale_stage_time)
        self._set_tree_mtime(live_stage_in_old, recent_stage_time)

        removed = AI_INPUTS.prune_ai_cache(
            cache,
            keep_manifest=active_manifest,
            keep_ort_version=AI_INPUTS.ORT_VERSION,
            keep_ort_runtime=keep_rt.name,
            now=now,
        )
        self.assertIn(stale_active_stage, removed)
        self.assertIn(root_stale_stage, removed)
        self.assertIn(old_dir, removed)
        self.assertIn(recent_old_stale_stage, removed)
        self.assertIn(ort_stale_stage, removed)
        self.assertIn(old_arch_rt, removed)
        self.assertIn(ort_old_ver, removed)

        self.assertTrue((active_dir / "complete").is_dir())
        self.assertFalse(stale_active_stage.exists())
        self.assertTrue(recent_active_stage.is_dir())
        self.assertTrue(marker_locked_stage.is_dir())
        self.assertTrue(inner_locked_stage.is_dir())
        self.assertTrue(symlink_stage.is_symlink())
        self.assertTrue((symlink_target / "keep.txt").is_file())
        self.assertTrue(unrelated_dir.is_dir())
        self.assertFalse(root_stale_stage.exists())
        self.assertFalse(old_dir.exists())
        self.assertTrue((recent_old_dir / "complete").is_dir())
        self.assertFalse(recent_old_stale_stage.exists())
        self.assertTrue((locked_old_dir / "complete").is_dir())
        self.assertTrue((live_stage_old_dir / "complete").is_dir())
        self.assertTrue(live_stage_in_old.is_dir())
        self.assertTrue(keep_rt.is_dir())
        self.assertFalse(old_arch_rt.exists())
        self.assertFalse(ort_stale_stage.exists())
        self.assertFalse(ort_old_ver.exists())

    def test_prune_ai_cache_respects_active_flock_and_windows_keeps_ort(self) -> None:
        if AI_INPUTS.fcntl is None:
            self.skipTest("flock not available on Windows")
        now = 1_800_000_000.0
        old_time = now - AI_INPUTS.UNUSED_CACHE_SECONDS - 60
        active_manifest = "a" * 64
        locked_manifest = "f" * 64
        cache = self.root / "prune-flock-cache"
        models_root = cache / "ai-models"
        locked_dir = models_root / locked_manifest
        locked_stage = locked_dir / ".stage-held"
        ort_root = cache / "onnxruntime"
        ort_old = ort_root / "1.20.0"
        for path in (locked_dir / "complete", locked_stage, ort_old):
            path.mkdir(parents=True)
        models_lock = models_root / ".lock"
        models_lock.write_bytes(b"")
        ort_lock = ort_root / ".lock"
        ort_lock.write_bytes(b"")
        self._set_tree_mtime(locked_dir, old_time)
        self._set_tree_mtime(ort_old, old_time)

        # Windows (keep_ort_version=None) skips ORT even without ort_lock held.
        m_fd = os.open(models_lock, os.O_RDWR)
        try:
            AI_INPUTS.fcntl.flock(m_fd, AI_INPUTS.fcntl.LOCK_SH)
            removed = AI_INPUTS.prune_ai_cache(
                cache,
                keep_manifest=active_manifest,
                keep_ort_version=None,
                now=now,
            )
        finally:
            AI_INPUTS.fcntl.flock(m_fd, AI_INPUTS.fcntl.LOCK_UN)
            os.close(m_fd)
        self.assertEqual(removed, [])
        self.assertTrue(locked_stage.is_dir())
        self.assertTrue((locked_dir / "complete").is_dir())
        self.assertTrue(ort_old.is_dir())

        # Held ort_root/.lock blocks ORT pruning on macOS.
        o_fd = os.open(ort_lock, os.O_RDWR)
        try:
            AI_INPUTS.fcntl.flock(o_fd, AI_INPUTS.fcntl.LOCK_SH)
            removed = AI_INPUTS.prune_ai_cache(
                cache,
                keep_manifest=active_manifest,
                keep_ort_version=AI_INPUTS.ORT_VERSION,
                now=now,
            )
        finally:
            AI_INPUTS.fcntl.flock(o_fd, AI_INPUTS.fcntl.LOCK_UN)
            os.close(o_fd)
        self.assertIn(locked_dir, removed)
        self.assertNotIn(ort_old, removed)
        self.assertTrue(ort_old.is_dir())

    def test_restore_and_prune_serialize_without_unlinking_lock(self) -> None:
        if AI_INPUTS.fcntl is None:
            self.skipTest("flock not available on Windows")
        other_manifest = "0" * 64

        # Race 1: no pre-existing .lock; restore holds LOCK_SH on models_root/.lock while staging,
        # so prune with max_age=0 cannot delete model_dir.parent or its active .stage-* directory.
        cache1 = self.root / "race-absent-lock"
        model_dir1 = cache1 / "ai-models" / self.manifest_sha / "complete"
        entered = threading.Event()
        release = threading.Event()
        orig_download = AI_INPUTS._PREPARE.download_with_retry
        errors: list[BaseException] = []

        def paused_download(*args, **kwargs):
            if not entered.is_set():
                entered.set()
                release.wait(timeout=5)
            return orig_download(*args, **kwargs)

        def run_restore():
            try:
                with mock.patch.object(AI_INPUTS, "MANIFEST", self.manifest_sha), \
                     mock.patch.object(AI_INPUTS, "CATALOG_PATH", self.catalog_path), \
                     mock.patch.object(AI_INPUTS, "REPLAY_DESCRIPTION_PATH", self.replay_path), \
                     mock.patch.object(AI_INPUTS._PREPARE.time, "sleep", lambda _s: None), \
                     mock.patch.object(AI_INPUTS._PREPARE, "download_with_retry", paused_download):
                    AI_INPUTS.restore_model_package(model_dir1, platform="windows")
            except BaseException as exc:  # pragma: no cover - surfaced by assertion below
                errors.append(exc)

        thread = threading.Thread(target=run_restore)
        thread.start()
        self.assertTrue(entered.wait(timeout=5), "restore did not reach download_with_retry")
        try:
            removed = AI_INPUTS.prune_ai_cache(
                cache1,
                keep_manifest=other_manifest,
                max_stage_age_seconds=0,
                max_unused_age_seconds=0,
                now=time.time() + 3600,
            )
            self.assertEqual(removed, [])
            self.assertTrue(model_dir1.parent.is_dir())
            self.assertEqual(len(list(model_dir1.parent.glob(".stage-*"))), 1)
        finally:
            release.set()
            thread.join(timeout=10)
        self.assertEqual(errors, [])
        self.assertTrue((model_dir1 / "manifest.json").is_file())

        # Race 2: prune holds LOCK_EX on models_root/.lock and removes old entry while restore waits;
        # lock inode stays intact and restore recreates model_dir.parent after waking.
        cache2 = self.root / "race-unlinked-lock"
        models_root2 = cache2 / "ai-models"
        model_dir2 = models_root2 / self.manifest_sha / "complete"
        stale_dir2 = model_dir2.parent
        stale_dir2.mkdir(parents=True)
        models_lock2 = models_root2 / ".lock"
        models_lock2.write_bytes(b"")
        old_time = time.time() - AI_INPUTS.UNUSED_CACHE_SECONDS - 60
        self._set_tree_mtime(stale_dir2, old_time)
        lock_ino_before = os.stat(models_lock2).st_ino
        orig_flock = AI_INPUTS.fcntl.flock
        waiting = threading.Event()
        errors2: list[BaseException] = []

        def tracked_flock(fd, op):
            if op == AI_INPUTS.fcntl.LOCK_SH:
                waiting.set()
            return orig_flock(fd, op)

        def run_blocked_restore():
            try:
                with mock.patch.object(AI_INPUTS, "MANIFEST", self.manifest_sha), \
                     mock.patch.object(AI_INPUTS, "CATALOG_PATH", self.catalog_path), \
                     mock.patch.object(AI_INPUTS, "REPLAY_DESCRIPTION_PATH", self.replay_path), \
                     mock.patch.object(AI_INPUTS._PREPARE.time, "sleep", lambda _s: None), \
                     mock.patch.object(AI_INPUTS.fcntl, "flock", tracked_flock):
                    AI_INPUTS.restore_model_package(model_dir2, platform="windows")
            except BaseException as exc:  # pragma: no cover - surfaced by assertion below
                errors2.append(exc)

        fd = os.open(models_lock2, os.O_RDWR)
        try:
            orig_flock(fd, AI_INPUTS.fcntl.LOCK_EX)
            waiter = threading.Thread(target=run_blocked_restore)
            waiter.start()
            self.assertTrue(waiting.wait(timeout=5), "restore did not attempt LOCK_SH")
            time.sleep(0.05)
            self.assertTrue(waiter.is_alive(), "restore bypassed active LOCK_EX")
            import shutil as _shutil
            _shutil.rmtree(stale_dir2)
            self.assertEqual(os.stat(models_lock2).st_ino, lock_ino_before)
        finally:
            orig_flock(fd, AI_INPUTS.fcntl.LOCK_UN)
            os.close(fd)
        waiter.join(timeout=10)
        self.assertEqual(errors2, [])
        self.assertTrue((model_dir2 / "manifest.json").is_file())

        # Race 3: same absent-lock protection for restore_ort_runtime vs prune_ai_cache.
        package_spec, lib_pins = self._serve_synthetic_ort_nupkg("ort-race.nupkg")
        cache3 = self.root / "race-ort-absent-lock"
        runtime3 = cache3 / "onnxruntime" / AI_INPUTS.ORT_VERSION / f"onnxruntime-osx-arm64-{AI_INPUTS.ORT_VERSION}"
        ort_entered = threading.Event()
        ort_release = threading.Event()
        ort_errors: list[BaseException] = []

        def paused_ort_download(*args, **kwargs):
            if not ort_entered.is_set():
                ort_entered.set()
                ort_release.wait(timeout=5)
            return orig_download(*args, **kwargs)

        def run_ort_restore():
            try:
                with mock.patch.dict(AI_INPUTS.ORT_PACKAGE, package_spec), \
                     mock.patch.dict(AI_INPUTS.ORT_LIBRARY, lib_pins), \
                     mock.patch.object(AI_INPUTS._PREPARE.time, "sleep", lambda _s: None), \
                     mock.patch.object(AI_INPUTS._PREPARE, "download_with_retry", paused_ort_download):
                    AI_INPUTS.restore_ort_runtime(runtime3, "arm64")
            except BaseException as exc:  # pragma: no cover - surfaced by assertion below
                ort_errors.append(exc)

        ort_thread = threading.Thread(target=run_ort_restore)
        ort_thread.start()
        self.assertTrue(ort_entered.wait(timeout=5), "ORT restore did not reach download_with_retry")
        try:
            removed = AI_INPUTS.prune_ai_cache(
                cache3,
                keep_manifest=other_manifest,
                keep_ort_version="9.9.9",
                max_stage_age_seconds=0,
                max_unused_age_seconds=0,
                now=time.time() + 3600,
            )
            self.assertEqual(removed, [])
            self.assertTrue(runtime3.parent.is_dir())
            self.assertEqual(len(list(runtime3.parent.glob(".stage-*"))), 1)
        finally:
            ort_release.set()
            ort_thread.join(timeout=10)
        self.assertEqual(ort_errors, [])
        self.assertTrue((runtime3 / f"lib/libonnxruntime.{AI_INPUTS.ORT_VERSION}.dylib").is_file())

    def test_is_local_slot_cache_rejects_filesystem_root(self) -> None:
        root_anchor = Path(os.path.abspath(os.sep))
        with mock.patch.dict(os.environ, {"RAWLAB_LOCAL_CACHE": str(root_anchor)}, clear=False):
            self.assertFalse(AI_INPUTS._is_local_slot_cache(root_anchor / "ai"))

    def test_main_prunes_only_for_local_slot_cache(self) -> None:
        local_slot = self.root / "local-slot"
        cache = local_slot / "ai"
        old_manifest = "9" * 64
        old_dir = cache / "ai-models" / old_manifest
        (old_dir / "complete").mkdir(parents=True)
        stale_time = time.time() - AI_INPUTS.UNUSED_CACHE_SECONDS - 120
        self._set_tree_mtime(old_dir, stale_time)

        ort_root = cache / "onnxruntime" / AI_INPUTS.ORT_VERSION
        ort_rt = ort_root / f"onnxruntime-osx-arm64-{AI_INPUTS.ORT_VERSION}"
        ort_lib = ort_rt / f"lib/libonnxruntime.{AI_INPUTS.ORT_VERSION}.dylib"
        ort_lib.parent.mkdir(parents=True)
        ort_lib.write_bytes(b"synthetic-ort-dylib")
        lib_sha = hashlib.sha256(b"synthetic-ort-dylib").hexdigest()
        ort_stale_stage = ort_root / ".stage-old"
        ort_stale_stage.mkdir()
        self._set_tree_mtime(ort_stale_stage, stale_time)

        # Without RAWLAB_LOCAL_CACHE, nothing is pruned.
        self._run_ai_inputs(
            ["--platform", "macos", "--arch", "arm64"],
            env={"RAWLAB_AI_SHARED_CACHE": str(cache)},
            extra_patches=(mock.patch.dict(AI_INPUTS.ORT_LIBRARY, {"arm64": lib_sha}),),
        )
        self.assertTrue(old_dir.is_dir())
        self.assertTrue(ort_stale_stage.is_dir())

        # With RAWLAB_LOCAL_CACHE matching cache == $RAWLAB_LOCAL_CACHE/ai, old version and stale stage are pruned.
        self._run_ai_inputs(
            ["--platform", "macos", "--arch", "arm64"],
            env={
                "RAWLAB_LOCAL_CACHE": str(local_slot),
                "RAWLAB_AI_SHARED_CACHE": str(cache),
            },
            extra_patches=(mock.patch.dict(AI_INPUTS.ORT_LIBRARY, {"arm64": lib_sha}),),
        )
        self.assertFalse(old_dir.exists())
        self.assertFalse(ort_stale_stage.exists())
        self.assertTrue(self._complete_dir(cache).is_dir())
        self.assertTrue(ort_rt.is_dir())


if __name__ == "__main__":
    unittest.main()
