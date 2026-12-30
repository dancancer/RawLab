"""Contract and end-to-end tests for AI model guides and installer scripts."""

from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unicodedata
import unittest


ROOT = Path(__file__).resolve().parents[1]
CATALOG_PATH = ROOT / "Shared" / "ai-models" / "catalog.json"
ZH_DOC = ROOT / "docs" / "guides" / "ai-model-installation.zh-CN.md"
EN_DOC = ROOT / "docs" / "guides" / "ai-model-installation.md"
SH_SCRIPT = ROOT / "scripts" / "assets" / "install-ai-models.sh"
PS_SCRIPT = ROOT / "scripts" / "assets" / "install-ai-models.ps1"

SH_KEYS = (
    "macos-arm64",
    "windows-x64",
    "object-mask-coreml",
    "object-mask-onnx-mixed",
    "subject-mask-webgpu-1024",
    "subject-mask-webgpu-768",
    "subject-mask-webgpu-512",
)
PS_KEYS = (
    "windows-x64",
    "object-mask-onnx-mixed",
    "subject-mask-directml-1024",
    "subject-mask-directml-768",
    "subject-mask-directml-512",
)


def gfm_slug(heading: str) -> str:
    text = heading.strip().lower()
    out: list[str] = []
    for ch in text:
        if ch == " ":
            out.append("-")
        elif ch in ("-", "_") or unicodedata.category(ch)[0] in ("L", "N"):
            out.append(ch)
    return "".join(out)


def extract_headings_and_internal_anchors(md_text: str) -> tuple[set[str], list[str]]:
    slugs: set[str] = set()
    anchors: list[str] = []
    in_fence = False
    for line in md_text.splitlines():
        if line.lstrip().startswith("```"):
            in_fence = not in_fence
            continue
        if in_fence:
            continue
        m = re.match(r"^#{1,6}\s+(.+)$", line)
        if m:
            slugs.add(gfm_slug(m.group(1)))
        for link in re.finditer(r"\[[^\]]+\]\((#[^)\s]+)\)", line):
            anchors.append(link.group(1)[1:])
    return slugs, anchors


def build_synthetic_package(out_archive: Path, key: str, files: dict[str, bytes]) -> dict:
    manifest_bytes = json.dumps({"protocol": "test", "key": key}, sort_keys=True).encode("utf-8")
    all_files = {"manifest.json": manifest_bytes, **files}
    entries = []
    unpacked_bytes = 0

    with tarfile.open(out_archive, "w:gz") as tf:
        for rel in sorted(all_files):
            payload = all_files[rel]
            info = tarfile.TarInfo(name=rel)
            info.size = len(payload)
            info.mode = 0o644
            info.mtime = 0
            tf.addfile(info, io.BytesIO(payload))
            entries.append({
                "path": rel,
                "kind": "file",
                "bytes": len(payload),
                "sha256": hashlib.sha256(payload).hexdigest(),
            })
            unpacked_bytes += len(payload)

    archive_bytes = out_archive.read_bytes()
    return {
        "schemaVersion": 1,
        "platform": key,
        "url": f"https://example.invalid/assets-v1/{out_archive.name}",
        "archiveName": out_archive.name,
        "archiveSha256": hashlib.sha256(archive_bytes).hexdigest(),
        "archiveBytes": len(archive_bytes),
        "manifestSha256": hashlib.sha256(manifest_bytes).hexdigest(),
        "unpackedBytes": unpacked_bytes,
        "entries": entries,
    }


def strip_ps_comments_and_strings(text: str) -> str:
    no_block = re.sub(r"<#[\s\S]*?#>", "", text)
    no_double = re.sub(r'"(?:`.|[^"\\`]|\\)*?"', '""', no_block)
    no_single = re.sub(r"'(?:''|[^'])*?'", "''", no_double)
    return "\n".join(re.sub(r"#.*$", "", line) for line in no_single.splitlines())


def posix_bash() -> str | None:
    if sys.platform == "win32":
        return None
    if Path("/bin/bash").is_file():
        return "/bin/bash"
    return shutil.which("bash")


class AiModelInstallationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.catalog = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))["platforms"]
        cls.zh_text = ZH_DOC.read_text(encoding="utf-8")
        cls.en_text = EN_DOC.read_text(encoding="utf-8")
        cls.sh_text = SH_SCRIPT.read_text(encoding="utf-8")
        cls.ps_text = PS_SCRIPT.read_text(encoding="utf-8")

    def test_docs_match_all_catalog_entries_and_anchors(self) -> None:
        for doc_path, text, required_slugs in (
            (ZH_DOC, self.zh_text, {"五linux-测试版", "六选择主体与选择物体的模型"}),
            (EN_DOC, self.en_text, {"5-linux-beta", "6-models-for-select-subject--select-object"}),
        ):
            for key, desc in self.catalog.items():
                for field in ("url", "archiveName", "archiveSha256", "manifestSha256"):
                    self.assertIn(str(desc[field]), text, f"{doc_path.name} missing {key}.{field}")
                self.assertIn(str(desc["archiveBytes"]), text, f"{doc_path.name} missing {key}.archiveBytes")

            slugs, anchors = extract_headings_and_internal_anchors(text)
            for req in required_slugs:
                self.assertIn(req, slugs, f"{doc_path.name} lost incoming heading anchor #{req}")
            for anchor in anchors:
                self.assertIn(anchor, slugs, f"{doc_path.name} has broken internal anchor #{anchor}")

    def test_scripts_match_catalog_defaults_and_ps51_hygiene(self) -> None:
        for script_path, text, keys in (
            (SH_SCRIPT, self.sh_text, SH_KEYS),
            (PS_SCRIPT, self.ps_text, PS_KEYS),
        ):
            for key in keys:
                desc = self.catalog[key]
                for field in ("url", "archiveName", "archiveSha256", "manifestSha256", "archiveBytes", "unpackedBytes"):
                    self.assertIn(str(desc[field]), text, f"{script_path.name} missing {key}.{field}")

        code_only = strip_ps_comments_and_strings(self.ps_text)
        self.assertEqual(code_only.count("{"), code_only.count("}"), "Unbalanced braces in install-ai-models.ps1")
        self.assertEqual(code_only.count("("), code_only.count(")"), "Unbalanced parens in install-ai-models.ps1")
        self.assertNotIn("??", code_only, "PowerShell 7-only '??' operator found in install-ai-models.ps1")
        self.assertNotIn("?.", code_only, "PowerShell 7-only '?.' operator found in install-ai-models.ps1")

        pwsh = shutil.which("pwsh")
        if pwsh:
            ps_path = str(PS_SCRIPT).replace("'", "''")
            ast_cmd = (
                "$t=$null; $e=$null; "
                f"[void][System.Management.Automation.Language.Parser]::ParseFile('{ps_path}', [ref]$t, [ref]$e); "
                "if ($e.Count -gt 0) { $e | Out-String | Write-Error; exit 1 }"
            )
            res = subprocess.run([pwsh, "-NoLogo", "-NoProfile", "-Command", ast_cmd], capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_bash_script_syntax_and_dry_run_paths(self) -> None:
        self.assertEqual(
            re.findall(r"\$[A-Za-z_][A-Za-z0-9_]*[^\x00-\x7f]", self.sh_text),
            [],
            "Unbraced $var immediately followed by non-ASCII chars fails on macOS Bash 3.2",
        )
        bash = posix_bash()
        if not bash:
            self.skipTest("POSIX bash not available on native Windows")

        syntax = subprocess.run([bash, "-n", str(SH_SCRIPT)], capture_output=True, text=True)
        self.assertEqual(syntax.returncode, 0, syntax.stderr)

        with tempfile.TemporaryDirectory(prefix="rawlab-dryrun-") as tmp:
            mac_all = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "macos-arm64", "--ai-root", tmp, "--dry-run"],
                capture_output=True, text=True, check=True,
            )
            self.assertIn(f"{tmp}/DualDn/{self.catalog['macos-arm64']['manifestSha256']}", mac_all.stdout)
            self.assertIn(f"{tmp}/ObjectMask/{self.catalog['object-mask-coreml']['manifestSha256']}", mac_all.stdout)

            mac_subj = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "macos-arm64", "--model", "subject", "--dry-run"],
                capture_output=True, text=True, check=True,
            )
            self.assertIn("Vision", mac_subj.stdout)

            linux_all = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "linux-x64", "--ai-root", tmp, "--model", "all-tiers", "--dry-run"],
                capture_output=True, text=True, check=True,
            )
            self.assertIn(f"{tmp}/DualDn/{self.catalog['windows-x64']['manifestSha256']}", linux_all.stdout)
            self.assertIn(f"{tmp}/ObjectMask/{self.catalog['object-mask-onnx-mixed']['manifestSha256']}", linux_all.stdout)
            for tier in ("1024", "768", "512"):
                key = f"subject-mask-webgpu-{tier}"
                self.assertIn(f"{tmp}/SubjectMask/{key}/{self.catalog[key]['manifestSha256']}", linux_all.stdout)

    def test_bash_offline_single_archive_and_directory_install(self) -> None:
        bash = posix_bash()
        if not bash:
            self.skipTest("POSIX bash not available on native Windows")

        with tempfile.TemporaryDirectory(prefix="rawlab-offline-") as tmp:
            root = Path(tmp)
            archives = root / "archives"
            archives.mkdir()
            catalog_file = root / "catalog.json"

            mac_denoise = build_synthetic_package(archives / "rawlab-ai-macos-arm64-test.tar.gz", "macos-arm64", {"raw.bin": b"denoise"})
            mac_obj = build_synthetic_package(archives / "rawlab-ai-object-mask-coreml-test.tar.gz", "object-mask-coreml", {"encoder.bin": b"obj"})
            lin_denoise = build_synthetic_package(archives / "rawlab-ai-windows-x64-test.tar.gz", "windows-x64", {"raw.onnx": b"lin-denoise"})
            lin_obj = build_synthetic_package(archives / "rawlab-ai-object-mask-onnx-mixed-test.tar.gz", "object-mask-onnx-mixed", {"encoder.onnx": b"lin-obj"})
            lin_sub = build_synthetic_package(archives / "rawlab-ai-subject-mask-webgpu-1024-test.tar.gz", "subject-mask-webgpu-1024", {"model.onnx": b"lin-sub"})

            catalog_file.write_text(json.dumps({"schemaVersion": 1, "platforms": {
                "macos-arm64": mac_denoise,
                "object-mask-coreml": mac_obj,
                "windows-x64": lin_denoise,
                "object-mask-onnx-mixed": lin_obj,
                "subject-mask-webgpu-1024": lin_sub,
            }}), encoding="utf-8")

            mac_ai = root / "mac-ai"
            pre_check = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "macos-arm64", "--catalog", str(catalog_file),
                 "--ai-root", str(mac_ai), "--model", "object", "--check"],
                capture_output=True, text=True,
            )
            self.assertEqual(pre_check.returncode, 1)

            install_obj = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "macos-arm64", "--catalog", str(catalog_file),
                 "--ai-root", str(mac_ai), "--archive", str(archives / "rawlab-ai-object-mask-coreml-test.tar.gz")],
                capture_output=True, text=True,
            )
            self.assertEqual(install_obj.returncode, 0, install_obj.stdout + install_obj.stderr)
            self.assertTrue((mac_ai / "ObjectMask" / mac_obj["manifestSha256"] / "manifest.json").is_file())

            post_check = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "macos-arm64", "--catalog", str(catalog_file),
                 "--ai-root", str(mac_ai), "--model", "object", "--check"],
                capture_output=True, text=True,
            )
            self.assertEqual(post_check.returncode, 0, post_check.stdout + post_check.stderr)

            install_dir = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "macos-arm64", "--catalog", str(catalog_file),
                 "--ai-root", str(mac_ai), "--archive", str(archives)],
                capture_output=True, text=True,
            )
            self.assertEqual(install_dir.returncode, 0, install_dir.stdout + install_dir.stderr)
            self.assertTrue((mac_ai / "DualDn" / mac_denoise["manifestSha256"] / "manifest.json").is_file())

            lin_ai = root / "lin-ai"
            install_lin_sub = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "linux-x64", "--catalog", str(catalog_file),
                 "--ai-root", str(lin_ai), "--archive", str(archives / "rawlab-ai-subject-mask-webgpu-1024-test.tar.gz")],
                capture_output=True, text=True,
            )
            self.assertEqual(install_lin_sub.returncode, 0, install_lin_sub.stdout + install_lin_sub.stderr)
            self.assertTrue(
                (lin_ai / "SubjectMask" / "subject-mask-webgpu-1024" / lin_sub["manifestSha256"] / "manifest.json").is_file()
            )

            install_lin_dir = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "linux-x64", "--catalog", str(catalog_file),
                 "--ai-root", str(lin_ai), "--archive", str(archives)],
                capture_output=True, text=True,
            )
            self.assertEqual(install_lin_dir.returncode, 0, install_lin_dir.stdout + install_lin_dir.stderr)
            self.assertTrue((lin_ai / "DualDn" / lin_denoise["manifestSha256"] / "manifest.json").is_file())
            self.assertTrue((lin_ai / "ObjectMask" / lin_obj["manifestSha256"] / "manifest.json").is_file())

            lin_check = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "linux-x64", "--catalog", str(catalog_file),
                 "--ai-root", str(lin_ai), "--model", "all", "--check"],
                capture_output=True, text=True,
            )
            self.assertEqual(lin_check.returncode, 0, lin_check.stdout + lin_check.stderr)

            tampered = archives / "tampered.tar.gz"
            tampered.write_bytes(b"corrupted" + (archives / "rawlab-ai-object-mask-coreml-test.tar.gz").read_bytes()[9:])
            bad_archive = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "macos-arm64", "--catalog", str(catalog_file),
                 "--ai-root", str(root / "bad-ai"), "--model", "object", "--archive", str(tampered)],
                capture_output=True, text=True,
            )
            self.assertNotEqual(bad_archive.returncode, 0)

            bad_dest = subprocess.run(
                [bash, str(SH_SCRIPT), "--target-os", "macos-arm64", "--catalog", str(catalog_file),
                 "--model", "object", "--dest", str(root / "custom-dest"), "--dry-run"],
                capture_output=True, text=True,
            )
            self.assertNotEqual(bad_dest.returncode, 0)


if __name__ == "__main__":
    unittest.main()
