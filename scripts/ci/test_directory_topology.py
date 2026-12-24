"""R-ROT-4 contract tests enforcing frozen root allowlists and <=40 direct files per directory."""

from __future__ import annotations

from collections import Counter
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
RATCHET_PATH = Path(__file__).resolve().with_name("directory-topology-ratchet.json")

MAX_DIRECT_FILES_PER_DIR = 40
SHRINK_STEP_DIR_FILES = 10

EXCLUDED_DIR_SEGMENTS = {
    "third_party",
    "vendor",
    "custom_deps",
    "Pods",
    ".build",
    ".git",
    ".cache",
    "node_modules",
    "__pycache__",
}
IGNORED_FILENAMES = {".DS_Store", "Thumbs.db"}

ALLOWED_TOP_DIRS = frozenset({
    ".agents",
    ".github",
    ".impeccable",
    "RawLab",
    "RawLabAndroid",
    "RawLabLinux",
    "RawLabMac",
    "RawLabWindows",
    "Shared",
    "docs",
    "experiments",
    "lutools",
    "scripts",
    "tests",
    "tools",
})
ALLOWED_TOP_FILES = frozenset({
    ".gitattributes",
    ".gitignore",
    "AGENTS.md",
    "CHANGELOG.md",
    "DESIGN.md",
    "LICENSE",
    "LICENSE-ALIYUN-RUM-EXCEPTION",
    "LICENSE-RAWLAB-ANALOG-EXCEPTION",
    "PRODUCT.md",
    "Package.swift",
    "README.md",
    "global.json",
    "pyproject.toml",
})

SUBSYSTEM_ALLOWLISTS: dict[str, tuple[frozenset[str], frozenset[str], bool]] = {
    "lutools": (
        frozenset({
            "F-Log2",
            "cmake",
            "docs",
            "examples",
            "flog-2-new",
            "include",
            "lutprep",
            "platform",
            "src",
            "test-assets",
            "tests",
            "third_party",
            "tools",
            "x3f-bridge",
        }),
        frozenset({
            ".gitignore",
            "CMakeLists.txt",
            "README.md",
            "build.sh",
            "requirements-lutprep.txt",
            "test.sh",
        }),
        False,
    ),
    "Shared": (
        frozenset({
            "AnalogAssets",
            "BundledLooks",
            "RawLabAppleUI",
            "RawLabInspectionNative",
            "RawLabKit",
            "RawLabNative",
            "RawLabNativeTypes",
            "ai-models",
            "fixtures",
            "specs",
            "strings",
            "tests",
        }),
        frozenset({
            "assets-manifest.json",
            "master-recipes.json",
            "version.json",
        }),
        True,
    ),
    "RawLabMac": (
        frozenset({"Resources", "Sources", "scripts", "tests"}),
        frozenset({"Info.plist", "README.md", "build.sh"}),
        True,
    ),
    # 只登记已用到的子目录，其余按 docs/design/linux-desktop-plan.md 随后续 PR 逐个登记。
    "RawLabLinux": (
        frozenset({"Agent", "App", "Bridge", "Generated", "Packaging", "Qml", "Tether", "Viewport", "Workspace", "scripts", "tests"}),
        frozenset({"CMakeLists.txt", "README.md", "ThirdPartyNotices.md", "build.sh"}),
        False,
    ),
    "RawLabWindows": (
        frozenset({
            "Agent",
            "App",
            "Controls",
            "Core",
            "Features",
            "Licenses",
            "MainWindow",
            "Rendering",
            "Resources",
            "Updates",
            "native",
            "scripts",
            "tests",
        }),
        frozenset({
            ".editorconfig",
            "Directory.Build.props",
            "README.md",
            "RawLabWindows.csproj",
            "RawLabWindows.sln",
            "RumSdk.targets",
            "ThirdPartyNotices.md",
            "app.manifest",
            "build-remote.py",
            "build.ps1",
        }),
        True,
    ),
}


def iter_repo_files(root: Path = ROOT) -> list[str]:
    if (root / ".git").exists():
        try:
            tracked = subprocess.check_output(["git", "ls-files", "-z"], cwd=root).split(b"\0")
            untracked = subprocess.check_output(
                ["git", "ls-files", "-z", "--others", "--exclude-standard"],
                cwd=root,
            ).split(b"\0")
            files = {
                entry.decode("utf-8", errors="surrogateescape")
                for entry in tracked + untracked
                if entry
            }
            out = []
            for f in sorted(files):
                name = f.rsplit("/", 1)[-1]
                if name in IGNORED_FILENAMES:
                    continue
                if (root / f).is_file():
                    out.append(f)
            return out
        except (OSError, subprocess.CalledProcessError):
            pass

    results: list[str] = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(
            d for d in dirnames
            if d not in {".git", ".build", ".cache", "__pycache__", "node_modules", "Pods", ".pytest_cache"}
            and not d.startswith("build")
        )
        for fname in sorted(filenames):
            if fname in IGNORED_FILENAMES:
                continue
            fpath = Path(dirpath) / fname
            if fpath.is_file():
                results.append(fpath.relative_to(root).as_posix())
    return sorted(results)


def validate_directory_topology(root: Path = ROOT, ratchet_path: Path = RATCHET_PATH) -> list[str]:
    ratchet = json.loads(ratchet_path.read_text(encoding="utf-8"))
    max_dir_files = int(ratchet.get("max_direct_files_per_dir", MAX_DIRECT_FILES_PER_DIR))
    shrink_step = int(ratchet.get("shrink_step_dir_files", SHRINK_STEP_DIR_FILES))
    oversized_dirs_cap: dict[str, int] = ratchet.get("oversized_directories", {})
    shrinking_roots: dict[str, list[str]] = ratchet.get("shrinking_root_files", {})

    files = iter_repo_files(root)
    errors: list[str] = []

    top_dirs: set[str] = set()
    top_files: set[str] = set()
    sub_dirs: dict[str, set[str]] = {k: set() for k in SUBSYSTEM_ALLOWLISTS}
    sub_files: dict[str, set[str]] = {k: set() for k in SUBSYSTEM_ALLOWLISTS}
    dir_file_counts: Counter[str] = Counter()

    for rel in files:
        parts = rel.split("/")
        if len(parts) == 1:
            top_files.add(parts[0])
            continue

        top_dirs.add(parts[0])
        if parts[0] in SUBSYSTEM_ALLOWLISTS:
            if len(parts) == 2:
                sub_files[parts[0]].add(parts[1])
            else:
                sub_dirs[parts[0]].add(parts[1])

        parent_parts = parts[:-1]
        if any(seg in EXCLUDED_DIR_SEGMENTS or seg.startswith("build") for seg in parent_parts):
            continue
        dir_file_counts["/".join(parent_parts)] += 1

    if not (root / ".git").exists():
        for entry in root.iterdir():
            if entry.is_dir() and entry.name not in {".git", ".build", ".cache", "__pycache__", "node_modules", "Pods", ".pytest_cache"} and not entry.name.startswith("build"):
                top_dirs.add(entry.name)
        for sub_name in SUBSYSTEM_ALLOWLISTS:
            sub_path = root / sub_name
            if sub_path.is_dir():
                for entry in sub_path.iterdir():
                    if entry.is_dir() and entry.name not in {".git", ".build", ".cache", "__pycache__", "node_modules", "Pods", ".pytest_cache"} and not entry.name.startswith("build"):
                        sub_dirs[sub_name].add(entry.name)

    for d in sorted(top_dirs - ALLOWED_TOP_DIRS):
        errors.append(f"unapproved top-level directory: {d}/")
    for f in sorted(top_files - ALLOWED_TOP_FILES):
        errors.append(f"unapproved top-level root file: {f}")

    for sub_name, (allowed_dirs, perm_files, has_shrinking) in SUBSYSTEM_ALLOWLISTS.items():
        for d in sorted(sub_dirs[sub_name] - allowed_dirs):
            errors.append(f"unapproved directory in {sub_name}/: {sub_name}/{d}/")

        shrinking_list = shrinking_roots.get(sub_name, []) if has_shrinking else []
        shrinking_set = set(shrinking_list)
        allowed_files = perm_files | shrinking_set

        for f in sorted(sub_files[sub_name] - allowed_files):
            errors.append(f"unapproved stray root file in {sub_name}/: {sub_name}/{f}")

        if has_shrinking:
            for f in sorted(shrinking_set):
                if f not in sub_files[sub_name]:
                    errors.append(
                        f"stale shrinking_root_files[{sub_name}] entry: remove {sub_name}/{f} from directory-topology-ratchet.json"
                    )

    for dir_path, count in sorted(dir_file_counts.items()):
        if dir_path in oversized_dirs_cap:
            watermark = int(oversized_dirs_cap[dir_path])
            if count <= max_dir_files:
                errors.append(
                    f"stale oversized_directories entry: remove {dir_path} now <= {max_dir_files} files ({count})"
                )
            elif count > watermark:
                errors.append(
                    f"{dir_path}: {count} direct files exceeds oversized_directories watermark {watermark}"
                )
            elif watermark - count >= shrink_step:
                errors.append(
                    f"{dir_path}: shrunk by >= {shrink_step} direct files ({watermark} -> {count}); "
                    f"lower watermark in directory-topology-ratchet.json"
                )
        elif count > max_dir_files:
            errors.append(
                f"{dir_path}: {count} direct files exceeds {max_dir_files}-file cap and is not baselined"
            )

    for dir_path in sorted(oversized_dirs_cap):
        if dir_path not in dir_file_counts:
            errors.append(
                f"stale oversized_directories entry: {dir_path} no longer exists"
            )

    return errors


class DirectoryTopologyTests(unittest.TestCase):
    def test_root_allowlists_and_directory_file_cap_ratchet(self) -> None:
        errors = validate_directory_topology(ROOT, RATCHET_PATH)
        self.assertEqual(
            errors,
            [],
            "R-ROT-4 directory topology violations:\n" + "\n".join(errors),
        )

    def test_shrinking_ledger_requires_stale_cleanup_and_watermark_lowering(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-rrot4-") as tmp:
            root = Path(tmp)
            (root / "Shared/RawLabKit").mkdir(parents=True)
            (root / "Shared/assets-manifest.json").write_text("{}\n", encoding="utf-8")
            for idx in range(42):
                (root / f"Shared/RawLabKit/F{idx}.swift").write_text("// ok\n", encoding="utf-8")
            ratchet = root / "directory-topology-ratchet.json"
            ratchet.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "max_direct_files_per_dir": 40,
                        "shrink_step_dir_files": 10,
                        "shrinking_root_files": {
                            "Shared": ["Gone.swift"],
                            "RawLabMac": [],
                            "RawLabWindows": [],
                        },
                        "oversized_directories": {
                            "Shared/RawLabKit": 55,
                        },
                    }
                ),
                encoding="utf-8",
            )
            errs = validate_directory_topology(root, ratchet)
            self.assertTrue(any("Gone.swift" in e for e in errs), errs)
            self.assertTrue(any("lower watermark" in e for e in errs), errs)


if __name__ == "__main__":
    unittest.main()
