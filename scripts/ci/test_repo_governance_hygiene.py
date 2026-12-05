"""Enforce repository hygiene, single-source generator CI gates, and CODEOWNERS sync."""

from __future__ import annotations

from pathlib import Path, PurePosixPath
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
CI_WORKFLOW = ROOT / ".github/workflows/ci.yml"
CODEOWNERS = ROOT / ".github/CODEOWNERS"
PR_TEMPLATE = ROOT / ".github/PULL_REQUEST_TEMPLATE.md"

FORBIDDEN_RAW_SUFFIXES = frozenset({
    ".3fr", ".arw", ".cr2", ".cr3", ".dcr", ".erf", ".iiq", ".kdc",
    ".mrw", ".nef", ".nrw", ".orf", ".pef", ".raf", ".rw2", ".srw", ".x3f",
})
FORBIDDEN_SECRET_SUFFIXES = frozenset({".jks", ".key", ".keystore", ".p12", ".pem", ".pfx"})
FORBIDDEN_OS_JUNK_NAMES = frozenset({".DS_Store", "Thumbs.db"})
FORBIDDEN_DIR_SEGMENTS = frozenset({".agy-staff", ".superpowers", ".venv"})
FORBIDDEN_LEDGER_NAMES = frozenset({".dsh-kanban.json", "PROJECT_SUMMARY.md"})
FORBIDDEN_PREFIXES = ("build/", "docs/superpowers/", "docs/integration/", ".impeccable/review/")
FORBIDDEN_LEDGER_MD_RE = re.compile(r"(?:^|/)(?:.*task-table.*|pr\d+-alignment.*)\.md$", re.I)
BUILD_SUBDIR_RE = re.compile(r"^lutools/build-[^/]+/")

# Explicit non-secret version pin files using `.env` suffix.
ALLOWED_ENV_FILES = frozenset({"RawLabAndroid/scripts/rum-sdk.env"})
SECRET_KEY_RE = re.compile(r"(?i)(secret|token|password|api[_-]?key|private[_-]?key|credential)\s*=")
CODEOWNERS_LINK_RE = re.compile(r"\[[^\]]*CODEOWNERS[^\]]*\]\((?:\.github/)?CODEOWNERS(?:#[^)]*)?\)")


def list_tracked_paths(root: Path = ROOT) -> list[str]:
    """List tracked paths with `-z` so non-ASCII filenames are never octal-quoted by core.quotepath."""
    raw = subprocess.check_output(["git", "ls-files", "-z"], cwd=root)
    return [
        entry.decode("utf-8", errors="surrogateescape")
        for entry in raw.split(b"\0")
        if entry
    ]


def check_tracked_paths(paths: list[str]) -> list[str]:
    violations: list[str] = []
    for rel in paths:
        posix = PurePosixPath(rel)
        name = posix.name
        lower_suffix = posix.suffix.lower()
        parts = set(posix.parts[:-1])

        if name in FORBIDDEN_OS_JUNK_NAMES:
            violations.append(f"{rel}: OS metadata file must not be tracked")
        if (
            name in FORBIDDEN_LEDGER_NAMES
            or (name.lower().endswith(".json") and "kanban" in name.lower())
            or FORBIDDEN_LEDGER_MD_RE.search(rel)
        ):
            violations.append(f"{rel}: live kanban/ledger/obsolete summary file must not be tracked (use GitHub Issues/Projects)")
        if parts & FORBIDDEN_DIR_SEGMENTS:
            violations.append(f"{rel}: local tool/virtualenv directory must not be tracked")
        if rel.startswith(FORBIDDEN_PREFIXES) or BUILD_SUBDIR_RE.match(rel):
            violations.append(f"{rel}: forbidden build or ephemeral plan directory")
        if lower_suffix in FORBIDDEN_RAW_SUFFIXES:
            violations.append(f"{rel}: real camera RAW file must not be tracked")
        if lower_suffix in FORBIDDEN_SECRET_SUFFIXES:
            violations.append(f"{rel}: credential/key file must not be tracked")
        if (name == ".env" or name.startswith(".env.") or lower_suffix == ".env") and rel not in ALLOWED_ENV_FILES:
            violations.append(f"{rel}: .env file must not be tracked (secrets belong outside repo)")
    return violations


def parse_codeowners_paths(text: str) -> list[str]:
    paths: list[str] = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        paths.append(line.split()[0])
    return paths


def extract_pr_template_codeowners_paths(template_text: str) -> list[str]:
    """Collect inline backticked `/...` paths across the full CODEOWNERS checklist item (multi-line safe)."""
    lines = template_text.splitlines()
    collected: list[str] = []
    in_block = False
    base_indent = 0
    for line in lines:
        stripped = line.lstrip()
        indent = len(line) - len(stripped)
        if "CODEOWNERS" in line:
            in_block = True
            base_indent = indent
            collected.extend(re.findall(r"`(/[^`]+)`", line))
            continue
        if in_block:
            if not stripped or stripped.startswith("#"):
                in_block = False
                continue
            if indent <= base_indent and re.match(r"^(?:[-*+]\s|\d+\.\s)", stripped):
                in_block = False
                continue
            collected.extend(re.findall(r"`(/[^`]+)`", line))
    return collected


def validate_pr_template_codeowners(template_text: str, owner_paths: list[str]) -> list[str]:
    """Require an explicit CODEOWNERS link in the PR template and ensure any inline path list matches."""
    errors: list[str] = []
    if not CODEOWNERS_LINK_RE.search(template_text):
        errors.append("PR template must include a Markdown link to CODEOWNERS (e.g. [CODEOWNERS](CODEOWNERS))")
    cited = extract_pr_template_codeowners_paths(template_text)
    if cited and cited != owner_paths:
        errors.append(f"PR template inline CODEOWNERS paths drifted: {cited} != {owner_paths}")
    return errors


class RepoGovernanceHygieneTests(unittest.TestCase):
    def test_no_forbidden_raw_secret_build_or_kanban_files_tracked(self) -> None:
        tracked = list_tracked_paths(ROOT)
        self.assertGreater(len(tracked), 100)
        violations = check_tracked_paths(tracked)
        self.assertEqual(violations, [], "\n".join(violations))

    def test_non_ascii_raw_filename_is_not_bypassed_by_core_quotepath(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-hygiene-utf8-") as tmp:
            repo = Path(tmp)
            subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
            subprocess.run(["git", "config", "core.quotepath", "true"], cwd=repo, check=True)
            sample = repo / "样片.ARW"
            sample.write_bytes(b"RAW")
            subprocess.run(["git", "add", "样片.ARW"], cwd=repo, check=True)
            listed = list_tracked_paths(repo)
            self.assertIn("样片.ARW", listed)
            violations = check_tracked_paths(listed)
            self.assertEqual(len(violations), 1, violations)
            self.assertIn("样片.ARW", violations[0])

    def test_allowed_env_files_contain_no_secrets(self) -> None:
        for rel in sorted(ALLOWED_ENV_FILES):
            path = ROOT / rel
            self.assertTrue(path.is_file(), f"Remove stale ALLOWED_ENV_FILES entry: {rel}")
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(SECRET_KEY_RE.search(text), f"{rel} appears to contain a secret assignment")

    def test_every_generator_supports_check_and_is_wired_in_ci(self) -> None:
        generators = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "scripts").glob("*/generate.py"))
        self.assertGreaterEqual(len(generators), 4)
        ci_text = CI_WORKFLOW.read_text(encoding="utf-8")
        missing: list[str] = []
        for rel in generators:
            src = (ROOT / rel).read_text(encoding="utf-8")
            if "--check" not in src:
                missing.append(f"{rel}: missing --check mode")
            pattern = re.compile(rf"python3?\s+{re.escape(rel)}\s+[^\n]*--check\b")
            if not pattern.search(ci_text):
                missing.append(f"{rel}: not invoked with --check in .github/workflows/ci.yml")
        self.assertEqual(missing, [], "\n".join(missing))

    def test_pr_template_codeowners_paths_never_drift(self) -> None:
        owner_paths = parse_codeowners_paths(CODEOWNERS.read_text(encoding="utf-8"))
        self.assertGreater(len(owner_paths), 0)
        errors = validate_pr_template_codeowners(PR_TEMPLATE.read_text(encoding="utf-8"), owner_paths)
        self.assertEqual(errors, [], "\n".join(errors))

    def test_negative_pr_template_validator_catches_missing_link_and_multiline_drift(self) -> None:
        owners = ["/lutools/include/", "/scripts/ci/"]
        self.assertEqual(validate_pr_template_codeowners("- [ ] Check [CODEOWNERS](CODEOWNERS).\n", owners), [])
        self.assertEqual(
            validate_pr_template_codeowners(
                "- [ ] Check [CODEOWNERS](CODEOWNERS):\n  - `/lutools/include/`\n  - `/scripts/ci/`\n",
                owners,
            ),
            [],
        )
        self.assertTrue(validate_pr_template_codeowners("", owners))
        self.assertTrue(validate_pr_template_codeowners("- [ ] Check CODEOWNERS without link\n", owners))
        self.assertTrue(
            validate_pr_template_codeowners(
                "- [ ] Check [CODEOWNERS](CODEOWNERS) (`/lutools/include/`)\n",
                owners,
            )
        )
        self.assertTrue(
            validate_pr_template_codeowners(
                "- [ ] Check [CODEOWNERS](CODEOWNERS):\n  - `/lutools/include/`\n  - `/stale/path/`\n",
                owners,
            )
        )

    def test_negative_hygiene_detector_rejects_forbidden_artifacts(self) -> None:
        bad_samples = (
            ".dsh-kanban.json",
            "docs/kanban-board.json",
            ".DS_Store",
            "RawLab/.DS_Store",
            ".env",
            "secrets/signing.p12",
            "certs/release.pem",
            "samples/DSC00001.ARW",
            "samples/中文样片.x3f",
            "lutools/build-macos/sony2fuji",
            "build/output.app",
            "docs/superpowers/plan.md",
            "docs/integration/editing-iteration/README.md",
            "Shared/strings/pr74-alignment.md",
            "docs/b-task-table.md",
            "lutools/PROJECT_SUMMARY.md",
            ".impeccable/review/ios-editor-v4/README.md",
            ".agy-staff/state.json",
            "tools/mcp/.venv/bin/python",
        )
        for sample in bad_samples:
            with self.subTest(sample=sample):
                self.assertNotEqual(check_tracked_paths([sample]), [], f"Expected rejection for {sample}")
        self.assertEqual(
            check_tracked_paths([
                "RawLabAndroid/scripts/rum-sdk.env",
                "lutools/tests/fixtures/synthetic.dng",
                "docs/archive/snapshot.md",
                "README.md",
            ]),
            [],
        )


if __name__ == "__main__":
    unittest.main()
