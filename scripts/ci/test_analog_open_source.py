#!/usr/bin/env python3
"""Open-source compliance & clean-engine guards for RawLab Analog."""

from __future__ import annotations

import hashlib
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_a6_license_audit import (  # noqa: E402
    ALLOWED_ANALOG_ASSET_FILES,
    BANNED_ASSET_SHA256S,
    audit_a6_assets,
)

BANNED_BINARY_EXTENSIONS = {".rfilm", ".roptics"}

FORBIDDEN_TEXT_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("RAWLAB_ANALOG_DIR", re.compile(r"\bRAWLAB_ANALOG_DIR\b")),
    ("RAWLAB_ANALOG_ROOT_PUBKEYS", re.compile(r"\bRAWLAB_ANALOG_ROOT_PUBKEYS\b")),
    ("RAWLAB_ANALOG_ALLOW_CUSTOM_KEYS", re.compile(r"\bRAWLAB_ANALOG_ALLOW_CUSTOM_KEYS\b")),
    ("sony2fuji_analog_clear_license", re.compile(r"\bsony2fuji_analog_clear_license\b")),
    ("sony2fuji_analog_load_license", re.compile(r"\bsony2fuji_analog_load_license\b")),
    ("sony2fuji_analog_query_license", re.compile(r"\bsony2fuji_analog_query_license\b")),
    ("RAWLAB_ANALOG_CAP_PRO", re.compile(r"\bRAWLAB_ANALOG_CAP_PRO\b")),
    ("monocypher", re.compile(r"\bmonocypher\b", re.IGNORECASE)),
    ("crypto_ed25519", re.compile(r"\bcrypto_ed25519\b")),
    ("rawlab-analog-private", re.compile(r"rawlab-analog-private", re.IGNORECASE)),
    ("fispec", re.compile(r"\bfispec\b", re.IGNORECASE)),
)

# Files/prefixes intentionally excluded from text token scanning:
# - Historical design records under docs/design/
# - The open-source guard tests themselves and film-data provenance deny-list
# - RawLabMac's regression test that feeds fake legacy env vars to confirm build.sh ignores them
SKIP_DIR_PARTS = {
    ".git",
    ".cache",
    ".venv",
    ".gradle",
    "build",
    "build-macos",
    "build-ios",
    "build-windows",
    "build-android",
    "__pycache__",
    ".cxx",
    ".pytest_cache",
}

TEXT_EXTENSIONS = {
    ".c",
    ".cc",
    ".cpp",
    ".cxx",
    ".h",
    ".hh",
    ".hpp",
    ".mm",
    ".m",
    ".swift",
    ".kt",
    ".kts",
    ".cs",
    ".py",
    ".sh",
    ".ps1",
    ".cmake",
    ".txt",
    ".md",
    ".json",
    ".yml",
    ".yaml",
    ".xml",
    ".plist",
    ".entitlements",
    ".pro",
}

PACKAGING_FILES = (
    "RawLabMac/build.sh",
    "RawLabMac/build-release.sh",
    "RawLabWindows/build.ps1",
    "lutools/platform/ios/build-framework.sh",
    "RawLabAndroid/app/build.gradle.kts",
)

# Tokens explicitly permitted as negative-assertion constants/checks inside specific CI files
EXEMPT_TEXT_PATHS = {
    "scripts/ci/test_analog_open_source.py",
    "scripts/ci/test_a6_license_audit.py",
    "tools/film-data/film_data/provenance.py",
    "tools/film-data/tests/test_provenance.py",
    "tools/film-data/tests/test_engine_constants.py",
}

# Files that document the clean-room exclusion list or verify old env vars are ignored
EXEMPT_LEGACY_ENV_PATHS = {
    "RawLabMac/tests/test_build_environment.py": {
        "RAWLAB_ANALOG_DIR",
        "RAWLAB_ANALOG_ROOT_PUBKEYS",
        "RAWLAB_ANALOG_ALLOW_CUSTOM_KEYS",
    },
    "tools/film-data/EXCLUDED.md": {"fispec"},
    "tools/film-data/README.md": {"fispec"},
}

ALLOWED_SHARED_ANALOG_PACK_REL = {
    f"Shared/AnalogAssets/{name}" for name in ALLOWED_ANALOG_ASSET_FILES
}


def _should_skip_dir_name(name: str) -> bool:
    return (
        name in SKIP_DIR_PARTS
        or name.startswith("build-")
        or name.startswith("cmake-build")
        or name == ".build"
    )


def scan_analog_open_source(repo_root: Path, *, require_a6_audit: bool = True) -> list[str]:
    repo_root = Path(repo_root).resolve()
    errors: list[str] = []

    has_shared_analog_assets = (repo_root / "Shared/AnalogAssets").is_dir()
    if has_shared_analog_assets and require_a6_audit:
        errors.extend(f"A6 audit failed: {err}" for err in audit_a6_assets(repo_root))

    for dirpath, dirnames, filenames in os.walk(repo_root):
        dir_rel = Path(dirpath).relative_to(repo_root)
        # Check AnalogAssets before pruning; only Shared/AnalogAssets is permitted (subject to A6 audit).
        for d in dirnames:
            if d == "AnalogAssets":
                rel_d = (dir_rel / d).as_posix() if dir_rel != Path(".") else d
                if rel_d != "Shared/AnalogAssets":
                    errors.append(f"Forbidden AnalogAssets directory present: {rel_d}")
        dirnames[:] = sorted(
            d for d in dirnames
            if not _should_skip_dir_name(d)
        )
        # Skip historical docs/design/
        if dir_rel == Path("docs"):
            dirnames[:] = [d for d in dirnames if d != "design"]

        for fname in sorted(filenames):
            path = Path(dirpath) / fname
            rel = path.relative_to(repo_root)
            rel_posix = rel.as_posix()
            if "AnalogAssets" in rel.parts and rel_posix not in ALLOWED_SHARED_ANALOG_PACK_REL:
                errors.append(f"Forbidden file inside AnalogAssets/: {rel_posix}")
            if path.suffix.lower() in BANNED_BINARY_EXTENSIONS and rel_posix not in {
                "Shared/AnalogAssets/film_pack_v4.rfilm",
                "Shared/AnalogAssets/diffusion_catalog.roptics",
            }:
                errors.append(f"Forbidden binary asset file committed: {rel_posix}")

            if fname.startswith("librawlab_analog.") or fname == "rawlab_analog.dll":
                errors.append(f"Forbidden standalone analog engine library committed: {rel_posix}")

            if path.stat().st_size <= 32 * 1024 * 1024:
                digest = hashlib.sha256(path.read_bytes()).hexdigest()
                if digest in BANNED_ASSET_SHA256S:
                    errors.append(
                        f"File matches forbidden legacy asset SHA-256 ({BANNED_ASSET_SHA256S[digest]}): {rel_posix}"
                    )

            if rel_posix in EXEMPT_TEXT_PATHS:
                continue
            if path.suffix.lower() not in TEXT_EXTENSIONS and path.name not in {"CMakeLists.txt", "CODEOWNERS"}:
                continue

            try:
                text = path.read_text(encoding="utf-8")
            except UnicodeDecodeError:
                continue

            exempt_tokens = EXEMPT_LEGACY_ENV_PATHS.get(rel_posix, set())
            for label, pattern in FORBIDDEN_TEXT_PATTERNS:
                if label in exempt_tokens:
                    continue
                if pattern.search(text):
                    errors.append(f"Forbidden symbol/reference '{label}' found in {rel_posix}")

    for pkg_rel in PACKAGING_FILES:
        pkg_path = repo_root / pkg_rel
        if pkg_path.is_file():
            pkg_text = pkg_path.read_text(encoding="utf-8")
            if "RAWLAB_ANALOG_ASSETS_DIR" in pkg_text:
                errors.append(f"Packaging script references RAWLAB_ANALOG_ASSETS_DIR: {pkg_rel}")

    cmake_path = repo_root / "lutools/CMakeLists.txt"
    if cmake_path.is_file():
        cmake_text = cmake_path.read_text(encoding="utf-8")
        if "add_subdirectory(src/analog)" not in cmake_text or "RAWLAB_ANALOG_LINKED=1" not in cmake_text:
            errors.append("lutools/CMakeLists.txt must statically wire src/analog and RAWLAB_ANALOG_LINKED=1")

    return errors


def test_repo_complies_with_analog_open_source_rules() -> None:
    errors = scan_analog_open_source(ROOT)
    assert not errors, "Open-source analog compliance failures:\n  - " + "\n  - ".join(errors)


def test_scanner_catches_binary_assets_hashes_and_forbidden_symbols() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "lutools").mkdir()
        (root / "lutools/CMakeLists.txt").write_text(
            "add_subdirectory(src/analog)\nRAWLAB_ANALOG_LINKED=1\n", encoding="utf-8"
        )
        assert scan_analog_open_source(root, require_a6_audit=False) == []

        (root / "bad.rfilm").write_bytes(b"RFLM")
        (root / "lutools/bad.cpp").write_text("int x = RAWLAB_ANALOG_CAP_PRO;\n", encoding="utf-8")
        (root / "RawLabMac").mkdir()
        (root / "RawLabMac/build.sh").write_text("echo $RAWLAB_ANALOG_ASSETS_DIR\n", encoding="utf-8")
        (root / "Shared/AnalogAssets").mkdir(parents=True)
        (root / "Shared/AnalogAssets/film_pack_v3.rfilm").write_bytes(b"RFLM")
        (root / "librawlab_analog.dylib").write_bytes(b"macho")

        errs = scan_analog_open_source(root, require_a6_audit=False)
        assert any("bad.rfilm" in e for e in errs), errs
        assert any("film_pack_v3.rfilm" in e for e in errs), errs
        assert any("librawlab_analog.dylib" in e for e in errs), errs
        assert any("RAWLAB_ANALOG_CAP_PRO" in e for e in errs), errs
        assert any("RAWLAB_ANALOG_ASSETS_DIR" in e for e in errs), errs

    # Verify gated A6 provenance check rejects unverified Shared/AnalogAssets while accepting clean A6 tree
    with tempfile.TemporaryDirectory() as tmp2:
        root2 = Path(tmp2)
        (root2 / "lutools").mkdir()
        (root2 / "lutools/CMakeLists.txt").write_text(
            "add_subdirectory(src/analog)\nRAWLAB_ANALOG_LINKED=1\n", encoding="utf-8"
        )
        shutil.copytree(ROOT / "Shared/AnalogAssets", root2 / "Shared/AnalogAssets")
        errs_missing_prov = scan_analog_open_source(root2, require_a6_audit=True)
        assert any("A6 audit failed" in e for e in errs_missing_prov), errs_missing_prov


if __name__ == "__main__":
    failures = scan_analog_open_source(ROOT)
    if failures:
        for item in failures:
            print(f"[FAIL] {item}")
        raise SystemExit(1)
    print("test_analog_open_source: ALL PASSED")
