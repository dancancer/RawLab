"""Tests for single-source versioning (Shared/version.json and scripts/version/generate.py)."""

from __future__ import annotations

import base64
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[2]
GENERATOR = ROOT / "scripts/version/generate.py"
VERSIONED_FILES = (
    "Shared/version.json",
    "RawLab/RawLab/Resources/Info.plist",
    "RawLabMac/Info.plist",
    "RawLabAndroid/app/build.gradle.kts",
    "RawLabWindows/RawLabWindows.csproj",
)

MACOS_CONFIG_SPEC = importlib.util.spec_from_file_location(
    "macos_config", ROOT / "scripts/release/macos_config.py"
)
macos_config = importlib.util.module_from_spec(MACOS_CONFIG_SPEC)
MACOS_CONFIG_SPEC.loader.exec_module(macos_config)


def _copy_versioned_tree(dst: Path) -> None:
    for rel in VERSIONED_FILES:
        target = dst / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / rel, target)


def _run_generator(root: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(GENERATOR), "--root", str(root), *args],
        capture_output=True,
        text=True,
        cwd=ROOT,
    )


def _parse_semver(version: str) -> tuple[int, ...]:
    return tuple(int(part) for part in version.split("."))


def _current_branch(repo_root: Path) -> str:
    for env_key in ("GITHUB_HEAD_REF", "GITHUB_REF_NAME"):
        val = os.environ.get(env_key, "").strip()
        if val:
            return val
    res = subprocess.run(
        ["git", "rev-parse", "--abbrev-ref", "HEAD"],
        cwd=repo_root,
        capture_output=True,
        text=True,
    )
    return res.stdout.strip() if res.returncode == 0 else ""


def _read_version_at_ref(repo_root: Path, ref: str) -> tuple[str, int] | None:
    res = subprocess.run(
        ["git", "show", f"{ref}:Shared/version.json"],
        cwd=repo_root,
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        return None
    data = json.loads(res.stdout)
    return str(data["version"]), int(data["build"])


def verify_release_version_and_ancestry(repo_root: Path, branch_override: str | None = None) -> None:
    source = json.loads((repo_root / "Shared/version.json").read_text(encoding="utf-8"))
    current_version = str(source["version"])
    current_build = int(source["build"])
    branch = branch_override if branch_override is not None else _current_branch(repo_root)

    tags_res = subprocess.run(
        ["git", "tag", "--list", "v*"],
        cwd=repo_root,
        capture_output=True,
        text=True,
    )
    tags = [line.strip() for line in tags_res.stdout.splitlines() if line.strip()] if tags_res.returncode == 0 else []

    released_builds: list[int] = []
    tag_versions: list[tuple[int, ...]] = []
    for tag in tags:
        parsed = _read_version_at_ref(repo_root, tag)
        if parsed is not None:
            ver, bld = parsed
            tag_versions.append(_parse_semver(ver))
            released_builds.append(bld)

    origin_main_exists = (
        subprocess.run(
            ["git", "rev-parse", "--verify", "--quiet", "origin/main"],
            cwd=repo_root,
            capture_output=True,
            text=True,
        ).returncode
        == 0
    )
    if origin_main_exists:
        parsed_main = _read_version_at_ref(repo_root, "origin/main")
        if parsed_main is not None:
            released_builds.append(parsed_main[1])

    if not released_builds and not origin_main_exists:
        return

    on_release_or_hotfix = branch.startswith("release/") or branch.startswith("hotfix/")
    version_exceeds_tag = bool(tag_versions) and _parse_semver(current_version) > max(tag_versions)
    if (on_release_or_hotfix or version_exceeds_tag) and released_builds:
        max_released_build = max(released_builds)
        if current_build <= max_released_build:
            raise AssertionError(
                f"Monotonic build gate failed on branch '{branch}' (version {current_version}): "
                f"build={current_build} must be strictly greater than max released build={max_released_build}"
            )

    if branch.startswith("release/") and origin_main_exists:
        ancestry = subprocess.run(
            ["git", "merge-base", "--is-ancestor", "origin/main", "HEAD"],
            cwd=repo_root,
            capture_output=True,
            text=True,
        )
        if ancestry.returncode != 0:
            raise AssertionError(
                f"Release branch '{branch}' must include origin/main as an ancestor (git merge-base --is-ancestor origin/main HEAD failed)"
            )


class SingleSourceVersioningTests(unittest.TestCase):
    def test_committed_manifests_match_single_version_source(self) -> None:
        result = subprocess.run(
            [sys.executable, str(GENERATOR), "--check"],
            capture_output=True,
            text=True,
            cwd=ROOT,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_bump_syncs_all_four_platforms_and_passes_check(self) -> None:
        source = json.loads((ROOT / "Shared/version.json").read_text(encoding="utf-8"))
        current_version = source["version"]
        current_build = source["build"]
        next_version = "99.1.2" if current_version != "99.1.2" else "99.1.3"
        next_build = current_build + 7 if current_build + 7 <= 65535 else current_build - 1
        with tempfile.TemporaryDirectory(prefix="rawlab-version-sync-") as tmp:
            root = Path(tmp)
            _copy_versioned_tree(root)
            (root / "Shared/version.json").write_text(
                json.dumps({"version": next_version, "build": next_build}, indent=2) + "\n",
                encoding="utf-8",
            )
            pre_check = _run_generator(root, "--check")
            self.assertNotEqual(pre_check.returncode, 0)
            self.assertEqual(
                plistlib.loads((root / "RawLabMac/Info.plist").read_bytes())["CFBundleShortVersionString"],
                current_version,
            )

            sync = _run_generator(root)
            self.assertEqual(sync.returncode, 0, sync.stdout + sync.stderr)
            post_check = _run_generator(root, "--check")
            self.assertEqual(post_check.returncode, 0, post_check.stdout + post_check.stderr)

            for rel in ("RawLab/RawLab/Resources/Info.plist", "RawLabMac/Info.plist"):
                info = plistlib.loads((root / rel).read_bytes())
                self.assertEqual(info["CFBundleShortVersionString"], next_version)
                self.assertEqual(info["CFBundleVersion"], str(next_build))

            gradle_text = (root / "RawLabAndroid/app/build.gradle.kts").read_text(encoding="utf-8")
            self.assertIn(f"versionCode = {next_build}", gradle_text)
            self.assertIn(f'versionName = "{next_version}"', gradle_text)

            csproj_root = ET.fromstring((root / "RawLabWindows/RawLabWindows.csproj").read_text(encoding="utf-8"))
            self.assertEqual(csproj_root.findtext("./PropertyGroup/Version"), next_version)
            self.assertEqual(csproj_root.findtext("./PropertyGroup/FileVersion"), f"{next_version}.{next_build}")
            self.assertEqual(
                csproj_root.findtext("./PropertyGroup/InformationalVersion"),
                f"{next_version}+build.{next_build}",
            )

    def test_mutations_in_each_platform_file_fail_check_without_writing(self) -> None:
        source = json.loads((ROOT / "Shared/version.json").read_text(encoding="utf-8"))
        ver = source["version"]
        build = source["build"]
        alt_ver = "0.9.9" if ver != "0.9.9" else "0.9.8"
        alt_build_down = build - 1 if build > 1 else build + 1
        alt_build_up = build + 1 if build < 65535 else build - 1
        mutations = (
            ("RawLab/RawLab/Resources/Info.plist", f"<string>{ver}</string>", f"<string>{alt_ver}</string>"),
            ("RawLab/RawLab/Resources/Info.plist", f"<string>{build}</string>", f"<string>{alt_build_down}</string>"),
            ("RawLabMac/Info.plist", f"<string>{ver}</string>", f"<string>{alt_ver}</string>"),
            ("RawLabMac/Info.plist", f"<string>{build}</string>", f"<string>{alt_build_up}</string>"),
            ("RawLabAndroid/app/build.gradle.kts", f"versionCode = {build}", f"versionCode = {alt_build_down}"),
            ("RawLabAndroid/app/build.gradle.kts", f'versionName = "{ver}"', f'versionName = "{alt_ver}"'),
            ("RawLabWindows/RawLabWindows.csproj", f"<Version>{ver}</Version>", f"<Version>{alt_ver}</Version>"),
            (
                "RawLabWindows/RawLabWindows.csproj",
                f"<FileVersion>{ver}.{build}</FileVersion>",
                f"<FileVersion>{ver}.{alt_build_down}</FileVersion>",
            ),
            (
                "RawLabWindows/RawLabWindows.csproj",
                f"<InformationalVersion>{ver}+build.{build}</InformationalVersion>",
                f"<InformationalVersion>{ver}+build.{alt_build_down}</InformationalVersion>",
            ),
        )
        for rel, old, new in mutations:
            with self.subTest(file=rel, new=new), tempfile.TemporaryDirectory(prefix="rawlab-version-drift-") as tmp:
                root = Path(tmp)
                _copy_versioned_tree(root)
                target = root / rel
                original = target.read_text(encoding="utf-8")
                self.assertIn(old, original)
                mutated = original.replace(old, new, 1)
                target.write_text(mutated, encoding="utf-8")
                result = _run_generator(root, "--check")
                self.assertNotEqual(result.returncode, 0, f"Drift in {rel} ({new}) was not rejected")
                self.assertEqual(target.read_text(encoding="utf-8"), mutated)

    def test_invalid_version_source_fails_closed(self) -> None:
        bad_payloads = (
            "{not-json",
            json.dumps({"version": "0.10.0"}),
            json.dumps({"version": "0.10", "build": 19}),
            json.dumps({"version": "0.10.0", "build": "19"}),
            json.dumps({"version": "0.10.0", "build": 0}),
            json.dumps({"version": "0.10.0", "build": True}),
            json.dumps({"version": "0.10.0", "build": 70000}),
            json.dumps({"version": "0.10.0", "build": 19, "extra": 1}),
        )
        for payload in bad_payloads:
            with self.subTest(payload=payload), tempfile.TemporaryDirectory(prefix="rawlab-version-bad-") as tmp:
                root = Path(tmp)
                _copy_versioned_tree(root)
                (root / "Shared/version.json").write_text(payload, encoding="utf-8")
                self.assertNotEqual(_run_generator(root, "--check").returncode, 0)
                self.assertNotEqual(_run_generator(root).returncode, 0)

    def test_print_mode_emits_version_and_build(self) -> None:
        source = json.loads((ROOT / "Shared/version.json").read_text(encoding="utf-8"))
        version_out = subprocess.check_output(
            [sys.executable, str(GENERATOR), "--print", "version"], text=True, cwd=ROOT
        ).strip()
        build_out = subprocess.check_output(
            [sys.executable, str(GENERATOR), "--print", "build"], text=True, cwd=ROOT
        ).strip()
        self.assertEqual(version_out, source["version"])
        self.assertEqual(build_out, str(source["build"]))

    def test_release_scripts_default_from_and_enforce_single_version_source(self) -> None:
        source = json.loads((ROOT / "Shared/version.json").read_text(encoding="utf-8"))
        expected_version = source["version"]
        expected_build = str(source["build"])

        base_env = {
            "RAWLAB_SPARKLE_PUBLIC_KEY": base64.b64encode(bytes(32)).decode(),
            "RAWLAB_UPDATE_CERTIFICATE_SHA256": "a" * 64,
        }
        resolved = macos_config.resolve_release_env(base_env, root=ROOT)
        cfg = macos_config.configuration(resolved, arch="x86_64")
        self.assertEqual(cfg["CFBundleShortVersionString"], expected_version)
        self.assertEqual(cfg["CFBundleVersion"], expected_build)

        with self.assertRaises(ValueError):
            macos_config.resolve_release_env(
                base_env | {"RAWLAB_RELEASE_VERSION": "9.9.9"}, root=ROOT
            )
        with self.assertRaises(ValueError):
            macos_config.resolve_release_env(
                base_env | {"RAWLAB_RELEASE_BUILD": "999"}, root=ROOT
            )

        ok = subprocess.run(
            [sys.executable, str(ROOT / "scripts/release/macos_config.py"), "validate", "x86_64"],
            env={
                "PATH": "",
                "RAWLAB_SPARKLE_PUBLIC_KEY": base_env["RAWLAB_SPARKLE_PUBLIC_KEY"],
                "RAWLAB_UPDATE_CERTIFICATE_SHA256": base_env["RAWLAB_UPDATE_CERTIFICATE_SHA256"],
            },
            capture_output=True,
            text=True,
            cwd=ROOT,
        )
        self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)

        mismatch = subprocess.run(
            [sys.executable, str(ROOT / "scripts/release/macos_config.py"), "validate", "x86_64"],
            env={
                "PATH": "",
                "RAWLAB_RELEASE_VERSION": "0.0.1",
                "RAWLAB_SPARKLE_PUBLIC_KEY": base_env["RAWLAB_SPARKLE_PUBLIC_KEY"],
                "RAWLAB_UPDATE_CERTIFICATE_SHA256": base_env["RAWLAB_UPDATE_CERTIFICATE_SHA256"],
            },
            capture_output=True,
            text=True,
            cwd=ROOT,
        )
        self.assertNotEqual(mismatch.returncode, 0)
        self.assertIn("Shared/version.json", mismatch.stderr)

        build_ps1_bytes = (ROOT / "RawLabWindows/build.ps1").read_bytes()
        self.assertTrue(all(b <= 127 for b in build_ps1_bytes), "RawLabWindows/build.ps1 must stay ASCII-only")
        self.assertIn(b"Shared/version.json", build_ps1_bytes)

    def test_release_config_sh_defaults_from_shared_version_json(self) -> None:
        source = json.loads((ROOT / "Shared/version.json").read_text(encoding="utf-8"))
        env = {
            "PATH": "/usr/bin:/bin",
            "ROOT": str(ROOT),
            "ARCH": "x86_64",
            "PYTHON_EXECUTABLE": sys.executable,
            "RAWLAB_RELEASE": "1",
            "RAWLAB_CODESIGN_IDENTITY": "dummy-cert",
            "RAWLAB_SPARKLE_PUBLIC_KEY": base64.b64encode(bytes(32)).decode(),
            "RAWLAB_UPDATE_CERTIFICATE_SHA256": "a" * 64,
        }
        result = subprocess.run(
            [
                "bash",
                "-c",
                'set -euo pipefail; source "$ROOT/RawLabMac/scripts/release-config.sh"; printf "%s\\n%s\\n" "$RAWLAB_RELEASE_VERSION" "$RAWLAB_RELEASE_BUILD"',
            ],
            env=env,
            capture_output=True,
            text=True,
            cwd=ROOT,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.splitlines(), [source["version"], str(source["build"])])

    def test_committed_release_build_monotonic_and_main_ancestry(self) -> None:
        verify_release_version_and_ancestry(ROOT)

    def test_release_gate_rejects_build_regression_and_missing_main_ancestry(self) -> None:
        def git(cwd: Path, *args: str) -> str:
            res = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True)
            if res.returncode != 0:
                raise RuntimeError(f"git {' '.join(args)} failed: {res.stderr}")
            return res.stdout.strip()

        def write_ver(repo: Path, version: str, build: int) -> None:
            (repo / "Shared").mkdir(parents=True, exist_ok=True)
            (repo / "Shared/version.json").write_text(
                json.dumps({"version": version, "build": build}, indent=2) + "\n",
                encoding="utf-8",
            )

        with tempfile.TemporaryDirectory(prefix="rawlab-ver-gate-") as tmp:
            tmp_path = Path(tmp)
            shallow = tmp_path / "shallow"
            shallow.mkdir()
            git(shallow, "init")
            git(shallow, "config", "user.email", "test@example.com")
            git(shallow, "config", "user.name", "Tester")
            write_ver(shallow, "0.12.0", 21)
            git(shallow, "add", "Shared/version.json")
            git(shallow, "commit", "-m", "init")
            verify_release_version_and_ancestry(shallow, branch_override="release/0.12.0")

            remote = tmp_path / "remote.git"
            remote.mkdir()
            git(remote, "init", "--bare")

            work = tmp_path / "work"
            work.mkdir()
            git(work, "init")
            git(work, "config", "user.email", "test@example.com")
            git(work, "config", "user.name", "Tester")
            write_ver(work, "0.11.0", 20)
            git(work, "add", "Shared/version.json")
            git(work, "commit", "-m", "v0.11.0")
            git(work, "branch", "-M", "main")
            git(work, "checkout", "-b", "development")

            git(work, "checkout", "main")
            write_ver(work, "0.11.2", 22)
            git(work, "commit", "-am", "v0.11.2")
            git(work, "tag", "v0.11.2")
            git(work, "remote", "add", "origin", str(remote))
            git(work, "push", "origin", "main", "development", "--tags")
            git(work, "fetch", "origin", "--tags")

            git(work, "checkout", "development")
            git(work, "checkout", "-b", "feature/bump")
            write_ver(work, "0.12.0", 21)
            git(work, "commit", "-am", "bump 0.12.0 build 21")
            with self.assertRaisesRegex(AssertionError, r"Monotonic build gate failed"):
                verify_release_version_and_ancestry(work, branch_override="feature/bump")

            git(work, "checkout", "-b", "release/0.12.0")
            write_ver(work, "0.12.0", 23)
            git(work, "commit", "-am", "release build 23 without main")
            with self.assertRaisesRegex(AssertionError, r"must include origin/main as an ancestor"):
                verify_release_version_and_ancestry(work, branch_override="release/0.12.0")

            with self.assertRaisesRegex(AssertionError, r"Monotonic build gate failed"):
                write_ver(work, "0.11.3", 22)
                verify_release_version_and_ancestry(work, branch_override="hotfix/0.11.3")

            write_ver(work, "0.12.0", 23)
            git(work, "merge", "-X", "ours", "--no-ff", "origin/main", "-m", "merge main")
            write_ver(work, "0.12.0", 23)
            git(work, "commit", "--allow-empty", "-am", "set release 0.12.0 build 23")
            verify_release_version_and_ancestry(work, branch_override="release/0.12.0")


if __name__ == "__main__":
    unittest.main()


import re as _re

_CLIENT_SOURCE_DIRS: tuple[str, ...] = (
    "Shared/RawLabKit",
    "Shared/RawLabNativeTypes",
    "Shared/RawLabAppleUI",
    "RawLabMac",
    "RawLab",
    "RawLabAndroid/app/src/main",
    "RawLabWindows",
    "RawLabLinux",
    "tools/mcp/src",
)
_CLIENT_SOURCE_EXTS: frozenset[str] = frozenset({
    ".swift", ".kt", ".kts", ".cs", ".cpp", ".cc", ".cxx", ".h", ".hpp", ".mm", ".m", ".qml", ".py",
})
_CLIENT_SKIP_PARTS: frozenset[str] = frozenset({
    "tests", "test", ".build", "build", "obj", "bin", ".gradle", "__pycache__", "node_modules",
})

_VER_EXPR_RE = (
    r"(?:\b(?:[A-Za-z_]*[Pp]rocessing[A-Za-z_]*|[A-Za-z_]*[Vv]ersion[A-Za-z_]*|pv)\b"
    r"(?:\s*\.\s*(?:version|Version|rawValue))?)"
)
_LITERAL_FOUR_VERSION_RE = _re.compile(
    rf"(?:"
    rf"{_VER_EXPR_RE}\s*(?:===|!==|==|!=|<=|>=|<|>|\bin\b|\bis\b)\s*(?:>=\s*|1\s*\.\.\.?\s*)?4\b"
    rf"|"
    rf"\b4\b\s*(?:===|!==|==|!=|<=|>=|<|>)\s*{_VER_EXPR_RE}"
    rf"|"
    rf"{_VER_EXPR_RE}[^\n;]{{0,60}}(?:\bcoerceIn\s*\(\s*1\s*,\s*4\b|\b(?:std::)?[Cc]lamp\s*\([^;\n]*,\s*1\s*,\s*4\b|\b1\s*\.\.\.?\s*4\b)"
    rf"|"
    rf"\b(?:std::)?[Cc]lamp\s*\([^;\n]*{_VER_EXPR_RE}[^;\n]*,\s*1\s*,\s*4\b"
    rf"|"
    rf"\bmin\s*\([^;\n]*{_VER_EXPR_RE}[^;\n]*,\s*4\b"
    rf"|"
    rf"\b(?:1\s*\.\.\.?\s*4)\b[^\n;]{{0,40}}\.contains\s*\(\s*{_VER_EXPR_RE}"
    rf")"
)

# Intentional comparisons against literal 4 across client codebases.
# Each entry is (repo-relative path, exact code substring): reason.
_PROCESSING_VERSION_4_ALLOWLIST: dict[tuple[str, str], str] = {
    # Single-source RAW front-end v4+ helpers (Swift uses 4...maxSupportedVersion, Linux uses SONY2FUJI_PROCESSING_FRONTEND_V4).
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/settings/EditSettings.kt",
        "fun supportsRawFrontEndV4(version: Int): Boolean = version in 4..MAX_SUPPORTED_VERSION",
    ): "Single-source Android RAW front-end v4+ capability helper.",
    (
        "RawLabWindows/Core/Store/EditPersistence.Models.cs",
        "public static bool HasRawFrontEndV4(int version) => version is >= 4 and <= MaxSupportedVersion;",
    ): "Single-source Windows RAW front-end v4+ capability helper.",
    # Upgrade-to-v4 card visibility for legacy v1..v3 RAWs.
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/editor/EditorAdjustmentRules.kt",
        "(edits.processing.version < 4 || sourceSupportsRawDetail)",
    ): "v1..v3 always show the switch-to-v4 capture sharpening card; v4+ require sourceSupportsRawDetail.",
    # HDR schema / rendition version (>= 4 in hdr_processing_version 1..10, NOT SDR processing version).
    (
        "Shared/RawLabKit/CanonicalEditRecipe.swift",
        "if version >= 4 {",
    ): "HDR canonical recipe rendition block (hdr_processing_version >= 4, unrelated to SDR processing version).",
    (
        "Shared/RawLabKit/Models/HDRRecipe.swift",
        "if version >= 4 {",
    ): "HDR recipe rendition fields (hdr_processing_version >= 4, unrelated to SDR processing version).",
    (
        "Shared/RawLabKit/Models/HDRSettings.swift",
        "if version >= 4 { rendition = HDRRenditionSettings() }",
    ): "HDR settings migration adding rendition at hdr_processing_version >= 4.",
    (
        "Shared/RawLabKit/Models/HDRSettings.swift",
        "values.contains(.rendition) == (processing >= 4)",
    ): "HDR decoder schema validation for hdr_processing_version >= 4.",
    (
        "Shared/RawLabKit/Models/HDRSettings.swift",
        "if processing >= 4 { rendition = try values.decode(",
    ): "HDR decoder rendition block for hdr_processing_version >= 4.",
    (
        "Shared/RawLabKit/Transfer/AdjustmentTransferModels.swift",
        "if version == 4 { return hdrV4Supported }",
    ): "HDR transfer capability table for hdr_processing_version == 4.",
    (
        "Shared/RawLabNativeTypes/RFB1ParamEncoder.swift",
        "version >= 4 ? normalize0(Float(settings.renditionSettings.",
    ): "RFB1 HDR rendition field encoding for hdr_processing_version >= 4.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/engine/CanonicalEditRecipe.kt",
        "if (effectiveVersion >= 4) {",
    ): "HDR canonical recipe rendition block for hdr_processing_version >= 4.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/engine/ParamsBinaryTlv.kt",
        "if (effectiveVersion >= 4) {",
    ): "RFB1 HDR rendition TLV block for hdr_processing_version >= 4.",
    (
        "RawLabWindows/Core/HDRSettings.cs",
        "if (effectiveVersion >= 4)",
    ): "HDR canonical JSON rendition block for hdr_processing_version >= 4.",
    (
        "RawLabWindows/Core/ParamsBinaryTlv.cs",
        "effectiveVersion >= 4 ? (float)",
    ): "RFB1 HDR rendition TLV fields for hdr_processing_version >= 4.",
    # Master recipe settingsVersion (2..5, NOT SDR processing version).
    (
        "Shared/RawLabKit/Adjustments.swift",
        "recipeSettingsVersion >= 4",
    ): "Master recipe settingsVersion >= 4 refinement scaling/fields.",
    (
        "Shared/RawLabKit/Adjustments.swift",
        "if recipe.version >= 4 {",
    ): "Master recipe settingsVersion >= 4 refinement fields.",
    (
        "Shared/RawLabKit/MasterRecipe.swift",
        "if version == 4 {",
    ): "Master recipe schema version 4 validation (unrelated to SDR processing version).",
    (
        "Shared/RawLabKit/Transfer/AdjustmentTransfer.swift",
        "(version >= 4 && Field.refinementScalars.contains(field))",
    ): "Master recipe settingsVersion >= 4 refinement dependency.",
    (
        "Shared/RawLabKit/Transfer/AdjustmentTransferModels.swift",
        "if version >= 4 { deps.formUnion(refinementScalars)",
    ): "Master recipe settingsVersion >= 4 refinement dependency.",
    (
        "Shared/RawLabKit/Transfer/AdjustmentTransferPayload.swift",
        "settingsVersion >= 4 ? strength : 1",
    ): "Master recipe settingsVersion >= 4 refinement scale.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/adjustments/AdjustmentField.kt",
        "if (version >= 4) {",
    ): "Master recipe settingsVersion >= 4 refinement dependency.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/adjustments/AdjustmentPayload.kt",
        "if (settingsVersion >= 4) strength else 1.0",
    ): "Master recipe settingsVersion >= 4 refinement scale.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/adjustments/AdjustmentTransfer.kt",
        "settings.masterRecipeSettingsVersion >= 4",
    ): "Master recipe settingsVersion >= 4 refinement check.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/looks/MasterRecipe.kt",
        "if (version == 4) require(v5Keys.none",
    ): "Master recipe schema version 4 validation.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/looks/MasterRecipe.kt",
        "if (version >= 4)",
    ): "Master recipe schema version >= 4 tone/atmosphere/grading/curve decoding.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/looks/MasterRecipe.kt",
        "if (recipe.settingsVersion < 4) return applied",
    ): "Master recipe settingsVersion < 4 early return.",
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/settings/EditSettings.kt",
        "if (masterRecipeSettingsVersion >= 4) recipeScale else 1f",
    ): "Master recipe settingsVersion >= 4 refinement scale.",
    (
        "RawLabWindows/Core/AdjustmentPayload.cs",
        "if (version >= 4) { deps.UnionWith(RefinementScalars)",
    ): "Master recipe settingsVersion >= 4 refinement dependency.",
    (
        "RawLabWindows/Core/Adjustments.cs",
        "MasterRecipeSettingsVersion >= 4 ? this[Parameter.Strength] : 1;",
    ): "Master recipe settingsVersion >= 4 refinement scale.",
    (
        "RawLabWindows/Core/Adjustments.cs",
        "if (recipe.SettingsVersion >= 4)",
    ): "Master recipe settingsVersion >= 4 refinement fields.",
    (
        "RawLabWindows/Core/Specs/MasterRecipe.cs",
        "if (SettingsVersion == 4)",
    ): "Master recipe schema version 4 validation.",
    (
        "RawLabWindows/Core/Transfer/AdjustmentTransfer.cs",
        "SettingsVersion>=4 && AdjustmentFields.RefinementScalars.Contains(field)",
    ): "Master recipe settingsVersion >= 4 refinement dependency.",
    (
        "RawLabWindows/Core/Transfer/AdjustmentTransferRefinement.cs",
        "SettingsVersion >= 4 ? payload.Source.Recipe.Strength : 1;",
    ): "Master recipe settingsVersion >= 4 refinement scale.",
    (
        "RawLabLinux/Bridge/DevelopController+History.cpp",
        "if (recipe->settingsVersion >= 4 &&",
    ): "Master recipe settingsVersion >= 4 grading/curve fields.",
    # Batch journal format version (NOT SDR processing version).
    (
        "RawLabAndroid/app/src/main/java/com/rawlab/android/batch/journal/JournalCodec.kt",
        "if (mode == BatchSettingsMode.PER_TARGET_FROZEN && version < 4)",
    ): "Batch journal format version < 4 validation (unrelated to SDR processing version).",
}


def _strip_comments_and_strings(source: str, is_python: bool) -> str:
    out: list[str] = []
    i, n = 0, len(source)
    while i < n:
        ch = source[i]
        if is_python:
            if ch == "#":
                while i < n and source[i] != "\n":
                    i += 1
                continue
            if source.startswith(('"""', "'''"), i):
                q = source[i : i + 3]
                i += 3
                while i < n and not source.startswith(q, i):
                    if source[i] == "\\" and i + 1 < n:
                        i += 2
                    else:
                        if source[i] == "\n":
                            out.append("\n")
                        i += 1
                i += 3
                out.append('""')
                continue
            if ch in ('"', "'"):
                q = ch
                i += 1
                while i < n and source[i] != q:
                    if source[i] == "\\" and i + 1 < n:
                        i += 2
                    elif source[i] == "\n":
                        out.append("\n")
                        i += 1
                    else:
                        i += 1
                i += 1
                out.append('""')
                continue
        else:
            if source.startswith("//", i):
                while i < n and source[i] != "\n":
                    i += 1
                continue
            if source.startswith("/*", i):
                i += 2
                while i < n and not source.startswith("*/", i):
                    if source[i] == "\n":
                        out.append("\n")
                    i += 1
                i += 2
                continue
            if ch == '"':
                i += 1
                while i < n and source[i] != '"':
                    if source[i] == "\\" and i + 1 < n:
                        i += 2
                    elif source[i] == "\n":
                        out.append("\n")
                        i += 1
                    else:
                        i += 1
                i += 1
                out.append('""')
                continue
        out.append(ch)
        i += 1
    return "".join(out)


def _scan_source_for_literal_four_version_checks(
    rel: str,
    raw_text: str,
    allowlist: dict[tuple[str, str], str],
    matched_allowlist: set[tuple[str, str]],
) -> list[str]:
    stripped = _strip_comments_and_strings(raw_text, is_python=rel.endswith(".py"))
    raw_lines = raw_text.splitlines()
    violations: list[str] = []
    for lineno, line in enumerate(stripped.splitlines(), 1):
        if not _LITERAL_FOUR_VERSION_RE.search(line):
            continue
        raw_line = raw_lines[lineno - 1].strip()
        allowed = False
        for (al_path, al_sub), reason in allowlist.items():
            if al_path == rel and al_sub in raw_line:
                assert reason.strip(), f"Blank allowlist reason for {al_path}"
                matched_allowlist.add((al_path, al_sub))
                allowed = True
                break
        if not allowed:
            violations.append(f"{rel}:{lineno}: {raw_line}")
    return violations


class ProcessingVersionLiteralFourGuardTests(unittest.TestCase):
    def test_clients_do_not_hardcode_processing_version_four(self) -> None:
        violations: list[str] = []
        matched_allowlist: set[tuple[str, str]] = set()
        for base in _CLIENT_SOURCE_DIRS:
            root = ROOT / base
            if not root.exists():
                continue
            for path in sorted(root.rglob("*")):
                if not path.is_file() or path.suffix not in _CLIENT_SOURCE_EXTS:
                    continue
                rel = path.relative_to(ROOT).as_posix()
                if any(part.lower() in _CLIENT_SKIP_PARTS for part in Path(rel).parts):
                    continue
                if rel.endswith(("Tests.swift", "Test.kt", "Tests.cs", "Checks.cs")):
                    continue
                violations.extend(
                    _scan_source_for_literal_four_version_checks(
                        rel,
                        path.read_text(encoding="utf-8", errors="ignore"),
                        _PROCESSING_VERSION_4_ALLOWLIST,
                        matched_allowlist,
                    )
                )
        self.assertEqual(
            violations,
            [],
            "Found client code comparing or clamping processing version against literal 4 "
            "(use supportsRawFrontEndV4 / HasRawFrontEndV4 / MAX_SUPPORTED_VERSION instead):\n"
            + "\n".join(violations),
        )
        stale = sorted(set(_PROCESSING_VERSION_4_ALLOWLIST) - matched_allowlist)
        self.assertEqual(stale, [], f"Stale allowlist entries no longer match: {stale}")

    def test_scanner_catches_literal_four_regressions(self) -> None:
        samples = (
            ("NativeProcessor.kt", "if (isRaster || settings.processing.version != 4) return null to false"),
            ("HDRNative.kt", "val effectiveVersion = processingVersion.coerceIn(1, 4)"),
            ("HDRSettings.cs", "raw_detail = clampedVersion == 4 && effectiveCs.IsLegacyV4SimpleOff ? \"off\" : null,"),
            ("EditStoreBridge.cpp", "const int v = std::clamp(pv, 1, 4);"),
            ("AdjustmentModels.swift", "guard (1...4).contains(processingVersion) else { return }"),
        )
        for rel, snippet in samples:
            with self.subTest(rel=rel):
                hits = _scan_source_for_literal_four_version_checks(rel, snippet, {}, set())
                self.assertEqual(len(hits), 1, f"Expected scanner to flag: {snippet}")
