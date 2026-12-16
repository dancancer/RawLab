#!/usr/bin/env python3
"""Open-source compliance & clean-engine guards for RawLab Analog."""

from __future__ import annotations

import hashlib
import os
from pathlib import Path
import re
import tempfile


ROOT = Path(__file__).resolve().parents[2]

BANNED_ASSET_SHA256S: dict[str, str] = {
    "df105f0033e2e98c4200430f3dbe6b751e8dafefb3858514bdf32f33e4c09e63": "legacy diffusion_catalog.roptics",
    "7e7f4279d1494d73960916e4c50cae182aa8da0e4e1a44a9221d4319afdb0f2c": "legacy film_pack_v3.rfilm",
    "65f8f54b17abdfdf46ec0d1b6bbb682a3a734ddc7a11678ba7cb4906ba311cf1": "legacy analog manifest.json",
}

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
# - The open-source guard test itself and film-data provenance deny-list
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


def _should_skip_dir_name(name: str) -> bool:
    return (
        name in SKIP_DIR_PARTS
        or name.startswith("build-")
        or name.startswith("cmake-build")
        or name == ".build"
    )


def scan_analog_open_source(repo_root: Path) -> list[str]:
    repo_root = Path(repo_root).resolve()
    errors: list[str] = []

    for dirpath, dirnames, filenames in os.walk(repo_root):
        dir_rel = Path(dirpath).relative_to(repo_root)
        # Check AnalogAssets before pruning
        for d in dirnames:
            if d == "AnalogAssets":
                rel_d = (dir_rel / d).as_posix() if dir_rel != Path(".") else d
                errors.append(f"Forbidden AnalogAssets directory present: {rel_d}")
        dirnames[:] = sorted(
            d for d in dirnames
            if not _should_skip_dir_name(d)
            and not (dir_rel == Path(".") and d == "docs" and False)
        )
        # Skip historical docs/design/
        if dir_rel == Path("docs"):
            dirnames[:] = [d for d in dirnames if d != "design"]

        for fname in sorted(filenames):
            path = Path(dirpath) / fname
            rel = path.relative_to(repo_root)
            rel_posix = rel.as_posix()
            if "AnalogAssets" in rel.parts:
                errors.append(f"Forbidden file inside AnalogAssets/: {rel_posix}")
            if path.suffix.lower() in BANNED_BINARY_EXTENSIONS:
                errors.append(f"Forbidden binary asset file committed: {rel_posix}")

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
        assert scan_analog_open_source(root) == []

        (root / "bad.rfilm").write_bytes(b"RFLM")
        (root / "lutools/bad.cpp").write_text("int x = RAWLAB_ANALOG_CAP_PRO;\n", encoding="utf-8")
        (root / "RawLabMac").mkdir()
        (root / "RawLabMac/build.sh").write_text("echo $RAWLAB_ANALOG_ASSETS_DIR\n", encoding="utf-8")

        errs = scan_analog_open_source(root)
        assert any("bad.rfilm" in e for e in errs), errs
        assert any("RAWLAB_ANALOG_CAP_PRO" in e for e in errs), errs
        assert any("RAWLAB_ANALOG_ASSETS_DIR" in e for e in errs), errs


if __name__ == "__main__":
    failures = scan_analog_open_source(ROOT)
    if failures:
        for item in failures:
            print(f"[FAIL] {item}")
        raise SystemExit(1)
    print("test_analog_open_source: ALL PASSED")
