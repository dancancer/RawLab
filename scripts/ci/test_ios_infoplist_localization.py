"""Verify iOS Info.plist *UsageDescription keys stay aligned across all localized InfoPlist.strings.

Note: `plutil -lint` executes when available (macOS); Linux Hosted CI relies on the pure-Python
string-literal-aware parser and key-parity checks below.
"""

from __future__ import annotations

from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[2]
IOS_RESOURCES = ROOT / "RawLab/RawLab/Resources"
IOS_INFO_PLIST = IOS_RESOURCES / "Info.plist"
IOS_PBXPROJ = ROOT / "RawLab/RawLab.xcodeproj/project.pbxproj"
SUPPORTED_LOCALES = ("de", "en", "es", "fr", "ja", "zh-Hans")

STRING_ENTRY_RE = re.compile(r'^\s*"((?:\\.|[^"\\])*)"\s*=\s*"((?:\\.|[^"\\])*)"\s*;\s*$')


def strip_strings_comments(text: str) -> str:
    """Strip `/* ... */` and `// ...` comments only outside double-quoted string literals."""
    out: list[str] = []
    i = 0
    n = len(text)
    in_string = False
    while i < n:
        ch = text[i]
        if in_string:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if ch == '"':
                in_string = False
            i += 1
            continue
        if ch == '"':
            in_string = True
            out.append(ch)
            i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "*":
            start_line = text.count("\n", 0, i) + 1
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            if i + 1 >= n:
                raise ValueError(f"line {start_line}: unterminated /* comment")
            i += 2
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def parse_infoplist_strings(text: str) -> tuple[dict[str, str], list[str]]:
    """Parse `.strings` lines into `(entries, errors)` detecting duplicates and syntax errors."""
    entries: dict[str, str] = {}
    errors: list[str] = []
    try:
        stripped = strip_strings_comments(text)
    except ValueError as exc:
        return entries, [str(exc)]
    for lineno, raw_line in enumerate(stripped.splitlines(), start=1):
        line = raw_line.strip()
        if not line:
            continue
        match = STRING_ENTRY_RE.match(line)
        if not match:
            errors.append(f"line {lineno}: invalid .strings entry: {line!r}")
            continue
        key, value = match.group(1), match.group(2)
        if key in entries:
            errors.append(f"line {lineno}: duplicate key {key!r}")
        entries[key] = value
    return entries, errors


def check_locale_parity(expected_keys: set[str], locale: str, strings_text: str) -> list[str]:
    entries, errors = parse_infoplist_strings(strings_text)
    violations = [f"{locale}.lproj/InfoPlist.strings: {err}" for err in errors]
    for key in sorted(expected_keys):
        if key not in entries:
            violations.append(f"{locale}.lproj/InfoPlist.strings: missing key {key!r}")
        elif not entries[key].strip():
            violations.append(f"{locale}.lproj/InfoPlist.strings: empty translation for {key!r}")
    for key in sorted(entries):
        if key.endswith("UsageDescription") and key not in expected_keys:
            violations.append(f"{locale}.lproj/InfoPlist.strings: orphan key {key!r} absent from Info.plist")
    return violations


class IosInfoPlistLocalizationTests(unittest.TestCase):
    def test_all_locales_match_info_plist_usage_descriptions(self) -> None:
        plist = plistlib.loads(IOS_INFO_PLIST.read_bytes())
        expected_keys = {k for k in plist if k.endswith("UsageDescription")}
        self.assertGreaterEqual(len(expected_keys), 2, "Expected photo usage description keys in Info.plist")
        for key in sorted(expected_keys):
            self.assertIsInstance(plist[key], str)
            self.assertTrue(plist[key].strip(), f"Info.plist key {key!r} must be non-empty")

        actual_lprojs = sorted(p.name[:-len(".lproj")] for p in IOS_RESOURCES.glob("*.lproj") if p.is_dir())
        self.assertEqual(actual_lprojs, sorted(SUPPORTED_LOCALES))

        pbxproj = IOS_PBXPROJ.read_text(encoding="utf-8")
        plutil = shutil.which("plutil")
        violations: list[str] = []
        for locale in SUPPORTED_LOCALES:
            rel_strings = f"{locale}.lproj/InfoPlist.strings"
            strings_path = IOS_RESOURCES / rel_strings
            if not strings_path.is_file():
                violations.append(f"Missing {strings_path.relative_to(ROOT)}")
                continue
            if rel_strings not in pbxproj:
                violations.append(f"{rel_strings} is not registered in RawLab.xcodeproj/project.pbxproj")
            violations.extend(check_locale_parity(expected_keys, locale, strings_path.read_text(encoding="utf-8")))
            if plutil:
                lint = subprocess.run([plutil, "-lint", str(strings_path)], capture_output=True, text=True)
                if lint.returncode != 0:
                    violations.append(f"plutil -lint failed for {rel_strings}: {lint.stdout}{lint.stderr}")
        self.assertEqual(violations, [], "\n".join(violations))

    def test_comment_stripper_preserves_urls_and_comment_tokens_inside_quotes(self) -> None:
        expected = {"NSCameraUsageDescription", "NSPhotoLibraryUsageDescription"}
        sample = (
            "/* Header comment */\n"
            '"NSCameraUsageDescription" = "Learn more at https://example.com/privacy"; // trailing\n'
            '"NSPhotoLibraryUsageDescription" = "Supports /* raw */ & \\"quoted\\" text";\n'
        )
        self.assertEqual(check_locale_parity(expected, "en", sample), [])

    def test_negative_parity_catches_missing_empty_duplicate_and_orphan_keys(self) -> None:
        expected = {"NSCameraUsageDescription", "NSPhotoLibraryUsageDescription"}
        self.assertEqual(
            check_locale_parity(
                expected,
                "en",
                '"NSCameraUsageDescription" = "Camera";\n"NSPhotoLibraryUsageDescription" = "Photos";\n',
            ),
            [],
        )
        missing = check_locale_parity(expected, "en", '"NSCameraUsageDescription" = "Camera";\n')
        self.assertTrue(any("missing key" in v for v in missing))

        empty = check_locale_parity(
            expected,
            "en",
            '"NSCameraUsageDescription" = " ";\n"NSPhotoLibraryUsageDescription" = "Photos";\n',
        )
        self.assertTrue(any("empty translation" in v for v in empty))

        dup = check_locale_parity(
            expected,
            "en",
            '"NSCameraUsageDescription" = "A";\n"NSCameraUsageDescription" = "B";\n"NSPhotoLibraryUsageDescription" = "C";\n',
        )
        self.assertTrue(any("duplicate key" in v for v in dup))

        orphan = check_locale_parity(
            expected,
            "en",
            '"NSCameraUsageDescription" = "A";\n"NSPhotoLibraryUsageDescription" = "B";\n"NSLocationUsageDescription" = "C";\n',
        )
        self.assertTrue(any("orphan key" in v for v in orphan))

        unclosed = check_locale_parity(
            expected,
            "en",
            '"NSCameraUsageDescription" = "A";\n"NSPhotoLibraryUsageDescription" = "B";\n/* dangling comment\n',
        )
        self.assertTrue(any("unterminated /* comment" in v for v in unclosed))


if __name__ == "__main__":
    unittest.main()
