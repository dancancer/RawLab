from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
RATCHET_PATH = Path(__file__).resolve().with_name("architecture-boundaries-ratchet.json")

PRODUCTION_EXTS = {
    ".c",
    ".cc",
    ".cpp",
    ".cxx",
    ".h",
    ".hh",
    ".hpp",
    ".hxx",
    ".mm",
    ".m",
    ".swift",
    ".kt",
    ".java",
    ".cs",
    ".py",
    ".qml",
    ".js",
    ".mjs",
}
BUILD_EXTS = {".cmake", ".csproj", ".pbxproj"}
EXCLUDED_SEGMENTS = {
    "third_party",
    "vendor",
    "custom_deps",
    "experiments",
    "docs",
    "tests",
    "Tests",
    "RawLabUITests",
    "fixtures",
    "Pods",
    ".build",
    ".cache",
    ".git",
    "__pycache__",
    "node_modules",
}
SEAM_FILENAMES = {
    "EditorTestHooks.swift",
    "MainWindow.TestSeams.cs",
    "NativeTests.cpp",
}
TEST_SUFFIXES = (
    "_test.py",
    "_tests.cpp",
    "_benchmark.cpp",
    "Tests.swift",
    "Test.kt",
    "Checks.cs",
    "Tests.cs",
)
IGNORED_WALK_DIRS = {
    ".git",
    ".build",
    ".cache",
    "__pycache__",
    "node_modules",
    "Pods",
}
IGNORED_FILENAMES = {".DS_Store", "Thumbs.db"}

MATH_ROOTS = (
    "Shared/",
    "RawLabMac/",
    "RawLab/",
    "RawLabAndroid/",
    "RawLabWindows/",
    "RawLabLinux/",
    "tools/",
)
MATH_EXTS = {".swift", ".kt", ".java", ".cs", ".py"}
# Linux 壳的界面层就是 C++ 与 QML/JS，所以对它额外扫描这些后缀；其他客户端的原生 C++ 桥不在此列。
MATH_EXTS_BY_ROOT = {
    "RawLabLinux/": {
        ".c",
        ".cc",
        ".cpp",
        ".cxx",
        ".h",
        ".hh",
        ".hpp",
        ".hxx",
        ".qml",
        ".js",
        ".mjs",
    }
}

_C_COMMENTS_RE = re.compile(r"//[^\n]*|/\*[\s\S]*?\*/")
_PY_COMMENTS_RE = re.compile(r"#[^\n]*")
_XML_COMMENTS_RE = re.compile(r"<!--[\s\S]*?-->")

_C_COMMENTS_STRINGS_RE = re.compile(
    r"//[^\n]*"
    r"|/\*[\s\S]*?\*/"
    r"|\"\"\"[\s\S]*?\"\"\""
    r"|\"[^\"\\\n]*(?:\\.[^\"\\\n]*)*\""
    r"|'(?:\\[^\n]|[^'\\\n]){1,12}'"
)
_PY_COMMENTS_STRINGS_RE = re.compile(
    r"#[^\n]*"
    r"|\"\"\"[\s\S]*?\"\"\""
    r"|'''[\s\S]*?'''"
    r"|\"[^\"\\\n]*(?:\\.[^\"\\\n]*)*\""
    r"|'[^'\\\n]*(?:\\.[^'\\\n]*)*'"
)

_OUTER_Y_PRECHECK_RE = re.compile(
    r"\bfor\b[^\n]*\b(?:y|row|py|iy)\b[^\n]*\b(?:height|rows|h|pixelHeight|size\.height)\b",
    re.IGNORECASE,
)
_OUTER_Y_LOOP_RE = re.compile(
    r"^\s*for\b.*\b(?:y|row|py|iy)\b.*\b(?:height|rows|h|pixelHeight|size\.height)\b",
    re.IGNORECASE,
)
_INNER_X_LOOP_RE = re.compile(
    r"^\s*for\b.*\b(?:x|col|px|ix)\b.*\b(?:width|cols|w|pixelWidth|size\.width)\b",
    re.IGNORECASE,
)

_MATRIX_CONST_RE = re.compile(
    r"(?<![0-9.])(?:0\.4124|0\.3575|0\.1804|3\.2404|0\.4899|0\.82246|0\.03319)"
)
_LUMA_A_RE = re.compile(r"(?<![0-9.])(?:0\.2126|0\.299)")
_LUMA_B_RE = re.compile(r"(?<![0-9.])(?:0\.7152|0\.587)")
_MATH_FAST_RE = re.compile(r"0\.(?:4124|3575|1804|2126|299|4899|82246|03319)|3\.2404")


def is_first_party_production_source(rel_path: str) -> bool:
    norm = rel_path.replace("\\", "/")
    p = PurePosixPath(norm)
    if p.suffix.lower() not in PRODUCTION_EXTS:
        return False
    dir_parts = p.parts[:-1]
    if any(seg in EXCLUDED_SEGMENTS or seg.startswith("build") for seg in dir_parts):
        return False
    if "src/test/" in norm or "src/androidTest/" in norm or "src/localAndroidTest/" in norm:
        return False
    if norm.startswith("scripts/ci/"):
        return False
    name = p.name
    if ".generated." in name or ".pb." in name or name.endswith(".g.cs"):
        return False
    if name.startswith("test_") or name.endswith(TEST_SUFFIXES) or name in SEAM_FILENAMES:
        return False
    return True


def is_production_build_file(rel_path: str) -> bool:
    norm = rel_path.replace("\\", "/")
    p = PurePosixPath(norm)
    dir_parts = p.parts[:-1]
    if any(seg in EXCLUDED_SEGMENTS or seg.startswith("build") for seg in dir_parts):
        return False
    if norm.startswith("scripts/ci/"):
        return False
    return p.suffix.lower() in BUILD_EXTS or p.name == "CMakeLists.txt" or norm.endswith(".gradle.kts")


def is_math_source(rel_path: str) -> bool:
    ext = PurePosixPath(rel_path).suffix.lower()
    if ext in MATH_EXTS:
        return rel_path.startswith(MATH_ROOTS)
    return any(rel_path.startswith(root) and ext in exts for root, exts in MATH_EXTS_BY_ROOT.items())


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
            return sorted(f for f in files if (root / f).is_file())
        except (OSError, subprocess.CalledProcessError):
            pass

    results: list[str] = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(
            d for d in dirnames
            if d not in IGNORED_WALK_DIRS and not d.startswith("build")
        )
        for fname in sorted(filenames):
            if fname in IGNORED_FILENAMES:
                continue
            fpath = Path(dirpath) / fname
            if fpath.is_file():
                results.append(fpath.relative_to(root).as_posix())
    return sorted(results)


def _strip_comments_only(rel_path: str, text: str) -> str:
    ext = PurePosixPath(rel_path).suffix.lower()
    name = PurePosixPath(rel_path).name
    if ext in {".py", ".cmake"} or name == "CMakeLists.txt":
        return _PY_COMMENTS_RE.sub("", text)
    if ext == ".csproj":
        return _XML_COMMENTS_RE.sub(lambda m: "\n" * m.group(0).count("\n"), text)
    return _C_COMMENTS_RE.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def _strip_comments_and_strings(rel_path: str, text: str) -> str:
    ext = PurePosixPath(rel_path).suffix.lower()
    pat = _PY_COMMENTS_STRINGS_RE if ext == ".py" else _C_COMMENTS_STRINGS_RE
    return pat.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def count_pixel_double_loops_in_text(rel_path: str, text: str) -> int:
    cleaned = _strip_comments_and_strings(rel_path, text)
    lines = cleaned.splitlines()
    count = 0
    i = 0
    n = len(lines)
    while i < n:
        line = lines[i]
        if _OUTER_Y_LOOP_RE.search(line):
            outer_indent = len(line) - len(line.lstrip())
            matched_at = None
            for j in range(i + 1, min(n, i + 11)):
                inner = lines[j]
                stripped = inner.strip()
                if not stripped:
                    continue
                inner_indent = len(inner) - len(inner.lstrip())
                if stripped != "{" and inner_indent <= outer_indent:
                    break
                if inner_indent > outer_indent and _INNER_X_LOOP_RE.search(inner):
                    matched_at = j
                    break
            if matched_at is not None:
                count += 1
                i = matched_at + 1
                continue
        i += 1
    return count


def count_color_matrix_lines_in_text(rel_path: str, text: str) -> int:
    cleaned = _strip_comments_only(rel_path, text)
    lines = cleaned.splitlines()
    hits = 0
    n = len(lines)
    for idx, line in enumerate(lines):
        if _MATRIX_CONST_RE.search(line):
            hits += 1
            continue
        if _LUMA_A_RE.search(line):
            win = "\n".join(lines[max(0, idx - 4):min(n, idx + 5)])
            if _LUMA_B_RE.search(win):
                hits += 1
    return hits


def run_dag_verification(root: Path = ROOT) -> dict:
    verifier_path = root / "lutools/tools/verify_arch_dag_map.py"
    spec = importlib.util.spec_from_file_location("verify_arch_dag_map", verifier_path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load DAG verifier from {verifier_path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.run_verification(strict=False)


def _check_ratchet_counts(
    label: str,
    observed: dict[str, int],
    baseline: dict[str, int],
) -> list[str]:
    errors: list[str] = []
    for rel_path, count in sorted(observed.items()):
        cap = baseline.get(rel_path)
        if cap is None:
            errors.append(f"{label}: new unbaselined occurrence in {rel_path} ({count})")
        elif count > cap:
            errors.append(f"{label}: {rel_path} grew from baseline {cap} to {count}")
    for rel_path in sorted(baseline):
        if rel_path not in observed:
            errors.append(
                f"stale {label} entry: remove {rel_path} from architecture-boundaries-ratchet.json (now 0)"
            )
    return errors


def scan_boundaries(root: Path = ROOT, ratchet_path: Path = RATCHET_PATH) -> list[str]:
    ratchet = json.loads(ratchet_path.read_text(encoding="utf-8"))
    exp_cap: dict[str, int] = ratchet.get("legacy_experiments_refs", {})
    loop_cap: dict[str, int] = ratchet.get("legacy_pixel_loops", {})
    matrix_cap: dict[str, int] = ratchet.get("legacy_color_matrices", {})

    exp_observed: dict[str, int] = {}
    loop_observed: dict[str, int] = {}
    matrix_observed: dict[str, int] = {}

    for rel_path in iter_repo_files(root):
        is_prod = is_first_party_production_source(rel_path)
        is_build = is_production_build_file(rel_path)
        if not is_prod and not is_build:
            continue

        is_math = is_prod and is_math_source(rel_path)
        raw_bytes = (root / rel_path).read_bytes()
        has_exp = b"experiments/" in raw_bytes
        if not has_exp and not is_math:
            continue

        text = raw_bytes.decode("utf-8", errors="replace")

        if has_exp:
            cleaned = _strip_comments_only(rel_path, text)
            cnt = cleaned.count("experiments/")
            if cnt > 0:
                exp_observed[rel_path] = cnt

        if is_math:
            if ("for " in text or "for(" in text) and _OUTER_Y_PRECHECK_RE.search(text):
                loops = count_pixel_double_loops_in_text(rel_path, text)
                if loops > 0:
                    loop_observed[rel_path] = loops
            if _MATH_FAST_RE.search(text):
                matrices = count_color_matrix_lines_in_text(rel_path, text)
                if matrices > 0:
                    matrix_observed[rel_path] = matrices

    errors: list[str] = []
    errors.extend(_check_ratchet_counts("legacy_experiments_refs", exp_observed, exp_cap))
    errors.extend(_check_ratchet_counts("legacy_pixel_loops", loop_observed, loop_cap))
    errors.extend(_check_ratchet_counts("legacy_color_matrices", matrix_observed, matrix_cap))
    return errors


class ArchitectureBoundariesTests(unittest.TestCase):
    def test_lutools_8layer_dag_bijection_and_edges(self) -> None:
        report = run_dag_verification(ROOT)
        self.assertEqual(report["bijection_errors"], [], f"DAG bijection errors: {report['bijection_errors']}")
        self.assertEqual(
            report["unexpected_violations"],
            [],
            f"Unauthorized lutools/src/ #include edges: {report['unexpected_violations']}",
        )
        self.assertTrue(report["passed"], f"verify_arch_dag_map failed: {report}")

    def test_experiments_isolation_and_single_source_of_math_ratchet(self) -> None:
        errors = scan_boundaries(ROOT, RATCHET_PATH)
        self.assertEqual(
            errors,
            [],
            "R-ROT-2 boundary violations:\n" + "\n".join(errors),
        )

    def test_math_pattern_detectors_catch_multiline_and_embedded_shaders(self) -> None:
        shader_swift = 'let msl = """\nfloat y = 0.2126f * c.r +\n0.7152f * c.g + 0.0722f * c.b;\n"""\n'
        self.assertEqual(count_color_matrix_lines_in_text("Shared/Test.swift", shader_swift), 1)

        loop_swift = (
            "for y in 0..<height {\n"
            "    for x in 0..<width {\n"
            "        out[y * width + x] = 0\n"
            "    }\n"
            "}\n"
        )
        self.assertEqual(count_pixel_double_loops_in_text("Shared/Test.swift", loop_swift), 1)

        sibling_swift = (
            "if a {\n"
            "    for row in 0..<height {\n"
            "        memcpy(dst, src, n)\n"
            "    }\n"
            "} else {\n"
            "    for x in 0..<width {\n"
            "        dst[x] = 0\n"
            "    }\n"
            "}\n"
        )
        self.assertEqual(count_pixel_double_loops_in_text("Shared/Test.swift", sibling_swift), 0)

    def test_linux_shell_cpp_and_qml_are_scanned_for_math(self) -> None:
        loop_cpp = (
            "void fill(float* out, int width, int height) {\n"
            "    for (int y = 0; y < height; ++y) {\n"
            "        for (int x = 0; x < width; ++x) {\n"
            "            out[y * width + x] = 0.0f;\n"
            "        }\n"
            "    }\n"
            "}\n"
        )
        files = {
            "RawLabLinux/Bridge/Fill.cpp": loop_cpp,
            "RawLabLinux/Bridge/Matrix.h": "constexpr float kXyz[] = {0.4124f, 0.3576f, 0.1805f};\n",
            "RawLabLinux/Bridge/Extra.hpp": "constexpr float kXyz[] = {0.4124f, 0.3576f, 0.1805f};\n",
            "RawLabLinux/Bridge/Extra.hh": "constexpr float kXyz[] = {0.4124f, 0.3576f, 0.1805f};\n",
            "RawLabLinux/Bridge/Extra.cc": loop_cpp,
            "RawLabLinux/Qml/Luma.qml": "property real luma: 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b\n",
            "RawLabLinux/Qml/Helper.js": "function luma(c) { return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b; }\n",
            "RawLabLinux/tests/FillTests.cpp": loop_cpp,
            "RawLabWindows/native/Fill.cpp": loop_cpp,
        }
        with tempfile.TemporaryDirectory(prefix="rawlab-rrot2-") as tmp:
            root = Path(tmp)
            for rel_path, text in files.items():
                (root / rel_path).parent.mkdir(parents=True, exist_ok=True)
                (root / rel_path).write_text(text, encoding="utf-8")
            ratchet = root / "ratchet.json"
            ratchet.write_text("{}\n", encoding="utf-8")
            self.assertEqual(
                scan_boundaries(root, ratchet),
                [
                    "legacy_pixel_loops: new unbaselined occurrence in RawLabLinux/Bridge/Extra.cc (1)",
                    "legacy_pixel_loops: new unbaselined occurrence in RawLabLinux/Bridge/Fill.cpp (1)",
                    "legacy_color_matrices: new unbaselined occurrence in RawLabLinux/Bridge/Extra.hh (1)",
                    "legacy_color_matrices: new unbaselined occurrence in RawLabLinux/Bridge/Extra.hpp (1)",
                    "legacy_color_matrices: new unbaselined occurrence in RawLabLinux/Bridge/Matrix.h (1)",
                    "legacy_color_matrices: new unbaselined occurrence in RawLabLinux/Qml/Helper.js (1)",
                    "legacy_color_matrices: new unbaselined occurrence in RawLabLinux/Qml/Luma.qml (1)",
                ],
            )


def check_x3f_and_diagnostic_guards(root: Path = ROOT, *, require_all: bool = False) -> list[str]:
    errors: list[str] = []

    def _read_required(subsystem: str, rel_path: str) -> str | None:
        if not require_all and not (root / subsystem).is_dir():
            return None
        full = root / rel_path
        if not full.is_file():
            errors.append(f"{rel_path}: required guarded file is missing")
            return None
        return _strip_comments_only(rel_path, full.read_text(encoding="utf-8"))

    ns_text = _read_required("lutools/x3f-bridge", "lutools/x3f-bridge/src/native_settings.rs")
    if ns_text is not None and not re.search(r"\bpub\s+fn\s+merrill\s*\(\s*\w+\s*:\s*&MerrillSavedSettings\b", ns_text):
        errors.append(
            "lutools/x3f-bridge/src/native_settings.rs: merrill() must take &MerrillSavedSettings "
            "(from settings::parse_merrill), not Classic SavedSettings"
        )

    ncs_text = _read_required("RawLabWindows", "RawLabWindows/Core/Native.cs")
    if ncs_text is not None and re.search(r"\bthrow\s+new\s+InvalidOperationException\s*\(\s*FormatErrorMessage\s*\(", ncs_text):
        errors.append(
            "RawLabWindows/Core/Native.cs: use Native.CreateNativeException(...) instead of bare "
            "InvalidOperationException(FormatErrorMessage(...)) so status/fallback diagnostics reach errors.json"
        )

    diag_text = _read_required("RawLabWindows", "RawLabWindows/Core/DiagnosticSessionStore.cs")
    if diag_text is not None:
        m = re.search(r"\bvoid\s+RecordError\s*\([^)]*\)\s*\{([\s\S]*?)\bEnqueueBackground\b", diag_text)
        if not m or "Native.WithErrorContext(" not in m.group(1):
            errors.append(
                "RawLabWindows/Core/DiagnosticSessionStore.cs: RecordError must merge Native.WithErrorContext(error, context) "
                "so every caller preserves nativeStatus and fallback diagnostics in errors.json"
            )

    meta_text = _read_required("lutools/src", "lutools/src/codecs/raw/raw_processor_metadata.cpp")
    if meta_text is not None:
        m = re.search(r"inspectCameraHDR\s*\([^)]*\)\s*\{([\s\S]*?)\n\}", meta_text)
        body = m.group(1) if m else ""
        sig_pos = body.find("hasX3fSignature")
        load_pos = body.find("loadFile(")
        if sig_pos == -1 or (load_pos != -1 and sig_pos > load_pos):
            errors.append(
                "lutools/src/codecs/raw/raw_processor_metadata.cpp: inspectCameraHDR must short-circuit "
                "hasX3fSignature(...) before loadFile(...) so X3F files never fail as HDR errors"
            )

    wp_text = _read_required("RawLabWindows", "RawLabWindows/MainWindow/Controllers/PreviewRenderCoordinator.SessionPrefetch.cs")
    if wp_text is not None:
        has_def = re.search(r"\bbool\s+ShouldSkipAdjacentPrefetch\s*\([^)]*\)\s*=>[\s\S]*?PhotoInput\.IsNormalX3f\(", wp_text)
        has_call = re.search(r"\bif\s*\(\s*ShouldSkipAdjacentPrefetch\(", wp_text)
        if not has_def or not has_call:
            errors.append(
                "RawLabWindows/MainWindow/Controllers/PreviewRenderCoordinator.SessionPrefetch.cs: "
                "define and call ShouldSkipAdjacentPrefetch using PhotoInput.IsNormalX3f on the prefetch path"
            )

    win_render_text = _read_required("RawLabWindows", "RawLabWindows/MainWindow/Rendering.cs")
    if win_render_text is not None and "PreviewRenderCoordinator.ShouldSkipAdjacentPrefetch(" not in win_render_text:
        errors.append(
            "RawLabWindows/MainWindow/Rendering.cs: route prefetch state resolution through "
            "PreviewRenderCoordinator.ShouldSkipAdjacentPrefetch"
        )

    mp_text = _read_required("RawLabMac", "RawLabMac/Sources/Editor/Model/EditorModel+SessionPrefetch.swift")
    if mp_text is not None:
        has_def = re.search(r"\bfunc\s+shouldSkipAdjacentPrefetch\s*\([^)]*\)\s*->\s*Bool\s*\{[\s\S]*?\.normal", mp_text)
        has_call = "!Self.shouldSkipAdjacentPrefetch(" in mp_text
        if not has_def or not has_call:
            errors.append(
                "RawLabMac/Sources/Editor/Model/EditorModel+SessionPrefetch.swift: "
                "define and call Self.shouldSkipAdjacentPrefetch(isX3f:settings:) on the prefetch path"
            )

    return errors


class X3fAndDiagnosticBoundaryTests(unittest.TestCase):
    def test_x3f_and_diagnostic_guards_hold_on_repo(self) -> None:
        errors = check_x3f_and_diagnostic_guards(ROOT, require_all=(ROOT / ".git").exists())
        self.assertEqual(errors, [], "X3F/diagnostic boundary violations:\n" + "\n".join(errors))

    def test_x3f_and_diagnostic_guards_reject_past_mistakes(self) -> None:
        past_mistakes = {
            "lutools/x3f-bridge/src/native_settings.rs": "pub fn merrill(s: &SavedSettings) -> Result<(), String> { Ok(()) }\n",
            "RawLabWindows/Core/Native.cs": "void Check() { throw new InvalidOperationException(FormatErrorMessage(4, null)); }\n",
            "RawLabWindows/Core/DiagnosticSessionStore.cs": (
                "public void RecordError(string op, string st, Exception error, Dictionary<string, string>? context = null) {\n"
                "    var safeCtx = CleanContext(context);\n"
                "    EnqueueBackground(() => {});\n"
                "}\n"
            ),
            "lutools/src/codecs/raw/raw_processor_metadata.cpp": (
                "ErrorCode RAWProcessor::Impl::inspectCameraHDR(const std::string& p, int& w, int& h, uint64_t& px) {\n"
                "    const auto s = loadFile(p, X3fMode::Legacy, true);\n"
                "    return s;\n"
                "}\n"
            ),
            "RawLabWindows/MainWindow/Controllers/PreviewRenderCoordinator.SessionPrefetch.cs": (
                "void Run() { if (candidateSettings.IsHDREditing) return; }\n"
            ),
            "RawLabWindows/MainWindow/Rendering.cs": (
                "void Resolve() { if (PhotoInput.IsX3f(path)) return; }\n"
            ),
            "RawLabMac/Sources/Editor/Model/EditorModel+SessionPrefetch.swift": (
                "func run() { guard !candidateSettings.isHDREditing else { return } }\n"
            ),
        }
        with tempfile.TemporaryDirectory(prefix="rawlab-x3f-guards-") as tmp:
            root = Path(tmp)
            self.assertEqual(len(check_x3f_and_diagnostic_guards(root, require_all=True)), 7, "missing guarded files must fail")
            for rel_path, text in past_mistakes.items():
                (root / rel_path).parent.mkdir(parents=True, exist_ok=True)
                (root / rel_path).write_text(text, encoding="utf-8")
            errors = check_x3f_and_diagnostic_guards(root, require_all=True)
            self.assertEqual(len(errors), 7, f"Expected 7 guard failures, got: {errors}")


if __name__ == "__main__":
    unittest.main()
