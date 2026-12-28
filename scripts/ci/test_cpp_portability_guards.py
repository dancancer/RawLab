from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCANNED = (ROOT / "lutools/tests",)
LUTOOLS_SRC = ROOT / "lutools/src"
SUFFIXES = {".c", ".cc", ".cpp", ".h", ".hpp"}
DIRECTIVE = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)$")
ANNOTATION = re.compile(r"gpu-portability:\s*metal-only\s+\S")
NEGATED_METAL = re.compile(r"!\s*defined\s*\(?\s*SONY2FUJI_ENABLE_METAL\b")

NON_WINDOWS_SRC_DIRS = (
    "lutools/src/backends/gpu/gles/",
    "lutools/src/backends/gpu/metal/",
)
NON_WINDOWS_SRC_FILES = frozenset({
    "lutools/src/codecs/raster/display_image.cpp",
    "lutools/src/codecs/raster/display_image_portable.cpp",
    "lutools/src/codecs/raster/display_image_portable_codecs.cpp",
    "lutools/src/codecs/raster/display_image_portable_internal.h",
    "lutools/src/codecs/raster/tiff_raster_decoder.h",
})

WIN_PATH_ALLOW = re.compile(r"win-utf8-path:\s*allow\s+\S")
PURE_WIN32_RE = re.compile(r"^\s*defined\s*(?:\(\s*_WIN32\s*\)|_WIN32)\s*$")
NOT_WIN32_RE = re.compile(r"!\s*defined\s*(?:\(\s*_WIN32\s*\)|_WIN32\b)")
NON_WIN_OS = r"(?:__APPLE__|__linux__|__ANDROID__|__unix__|TARGET_OS_IPHONE)"
POS_NON_WIN_OS_RE = re.compile(rf"(?<!!)\bdefined\s*(?:\(\s*{NON_WIN_OS}\s*\)|{NON_WIN_OS}\b)")
NEG_NON_WIN_OS_RE = re.compile(rf"!\s*defined\s*(?:\(\s*{NON_WIN_OS}\s*\)|{NON_WIN_OS}\b)")
LINUX_DESKTOP_RE = re.compile(r"\(?\s*defined\s*\(?\s*__linux__\s*\)?\s*&&\s*!\s*defined\s*\(?\s*__ANDROID__\s*\)?\s*\)?")

CPP_TOKEN_RE = re.compile(
    r'R"([A-Za-z0-9_]{0,16})\(.*?\)\1"'
    r'|/\*.*?\*/'
    r'|//[^\n]*'
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'",
    re.S,
)
PATH_NARROW_STRING_RE = re.compile(r"\.(?:generic_)?string\s*\(\s*\)")
NARROW_FOPEN_RE = re.compile(r"(?<![.\w])(?:std::)?fopen\s*\(")
FS_CALL_HEAD_RE = re.compile(
    r"\b(?:std::filesystem|fs)::(?:"
    r"file_size|last_write_time|exists|is_regular_file|is_directory|is_symlink|"
    r"status|symlink_status|canonical|weakly_canonical|equivalent|absolute|space|"
    r"remove|remove_all|rename|copy|copy_file|create_directory|create_directories|"
    r"directory_iterator|recursive_directory_iterator"
    r")\s*\("
)
FS_PATH_HEAD_RE = re.compile(r"\b(?:std::filesystem|fs)::path(?:\s+[A-Za-z_]\w*)?\s*\(")
FSTREAM_HEAD_RE = re.compile(r"\bstd::(?:i|o)?fstream(?:\s+[A-Za-z_]\w*)?\s*\(")
SAFE_PATH_WRAPPER_RE = re.compile(
    r"\b(?:u8path|pathFromUtf8|utf8ToWide)\s*\(|\bstd::move\s*\(\s*u8\b|(?<![.\w])std::u8string\b"
)
NARROW_PATH_ARG_RE = re.compile(
    r"(?:\.c_str\s*\(\s*\)|\.u8string\s*\(\s*\)|\.generic_u8string\s*\(\s*\))"
    r"|\b(?:params|local|local_|opts|recipe|config|spec)\."
    r"(?:inputPath|outputPath|lutPath|profilePath|metadataSourcePath|path|"
    r"recipeFile|requestFile|infoFile|previewFile)\b"
    r"|\b(?:filepath_|modelDirectory_|inputPathStr)\b"
)
# A bare name (or name.c_str()) as the first argument of a filesystem call, path or stream.
BARE_NAME_ARG_RE = re.compile(
    rf"(?:{FS_CALL_HEAD_RE.pattern}|\b(?:std::filesystem|fs)::path(?:\s+\w+)?\s*[({{]"
    r"|\bstd::(?:i|o)?fstream(?:\s+\w+)?\s*[({]|\b(?:std::filesystem|fs)::path\s+\w+\s*=)"
    r"\s*([A-Za-z_]\w*)\s*[,;)}+]"
)
NOT_A_TYPE = frozenset({"return", "throw", "new", "delete", "else", "case", "co_return", "co_yield"})
NARROW_TYPES = frozenset({"char", "std::string", "std::string_view"})


def _narrow_name_lines(code: str) -> set[int]:
    """Lines that hand a name to the filesystem whose nearest declaration above, in the same function, is narrow."""
    lines = set()
    for call in BARE_NAME_ARG_RE.finditer(code):
        name = call.group(1)
        above = code[code.rfind("\n}", 0, call.start()) + 1:call.start()]
        declared = re.compile(
            rf"\bauto\b[\s&]*\[[^\]]*\b{name}\b|([\w:]+)\s*>*(?:\s+const)?(?:\s*[*&]+\s*(?:const\s+)?|\s+){name}\b(?!\s*\()"
        )
        types = [m.group(1) for m in declared.finditer(above) if m.group(1) not in NOT_A_TYPE]
        if types and types[-1] in NARROW_TYPES:
            lines.add(code.count("\n", 0, call.start()))
    return lines


def _without_block_comments(text):
    return re.sub(r"/\*.*?\*/", lambda match: "\n" * match.group(0).count("\n"), text, flags=re.S)


def _condition(lines, index):
    text = lines[index]
    while text.endswith("\\") and index + 1 < len(lines):
        index += 1
        text = text[:-1] + " " + lines[index]
    return text.split("//", 1)[0]


def metal_only_branches(text):
    lines = text.splitlines()
    code = _without_block_comments(text).splitlines()
    stack, findings = [], []
    for index, line in enumerate(code):
        number = index + 1
        match = DIRECTIVE.match(line)
        if not match:
            continue
        kind = match.group(1)
        rest = _condition(code, index)[match.start(2):] if kind in ("if", "ifdef", "ifndef", "elif") else ""
        if kind in ("if", "ifdef", "ifndef"):
            annotated = bool(ANNOTATION.search(lines[index]) or (index > 0 and ANNOTATION.search(lines[index - 1])))
            negated = kind == "ifndef" or bool(NEGATED_METAL.search(rest))
            stack.append({"line": number, "text": lines[index].strip(), "conditions": [rest], "branches": 1,
                          "annotated": annotated, "negated": negated})
        elif kind in ("elif", "else") and stack:
            stack[-1]["branches"] += 1
            if kind == "elif":
                stack[-1]["conditions"].append(rest)
        elif kind == "endif" and stack:
            block = stack.pop()
            conditions = " ".join(block["conditions"])
            if block["negated"]:
                covers_other_gpus = all(re.search(rf"!\s*defined\s*\(?\s*SONY2FUJI_ENABLE_{name}\b", conditions)
                                        for name in ("D3D11", "GLES"))
            else:
                covers_other_gpus = all(re.search(rf"(?<!!)\bdefined\s*\(?\s*SONY2FUJI_ENABLE_{name}\b", conditions)
                                        for name in ("D3D11", "GLES"))
            has_non_metal_path = block["branches"] > 1 or block["negated"]
            if ("SONY2FUJI_ENABLE_METAL" in conditions and has_non_metal_path
                    and not covers_other_gpus and not block["annotated"]):
                findings.append((block["line"], block["text"]))
    return findings


class CppPortabilityGuardTests(unittest.TestCase):
    def test_metal_only_alternatives_in_tests_are_covered_or_justified(self):
        findings = []
        for directory in SCANNED:
            for path in sorted(directory.rglob("*")):
                if path.suffix in SUFFIXES and path.is_file():
                    for line, text in metal_only_branches(path.read_text(encoding="utf-8", errors="replace")):
                        findings.append(f"{path.relative_to(ROOT)}:{line}: {text}")
        self.assertEqual(findings, [], "cover D3D11/GLES or annotate `// gpu-portability: metal-only <reason>`:\n"
                         + "\n".join(findings))

    def test_historic_viewport_pyramid_trap_is_flagged(self):
        before = (
            "#ifdef SONY2FUJI_ENABLE_METAL\n"
            '    checkPass(supported == 1, "baseline SDR RAW supports fast full-res Metal GPU");\n'
            "#else\n"
            '    checkPass(supported == 0, "baseline returns 0 without GPU backend");\n'
            "#endif\n")
        self.assertEqual(metal_only_branches(before), [(1, "#ifdef SONY2FUJI_ENABLE_METAL")])
        after = (
            "#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)\n"
            "    expectGpu();\n#else\n    expectCpu();\n#endif\n")
        self.assertEqual(metal_only_branches(after), [])

    def test_alternatives_and_annotations(self):
        cases = {
            "#ifndef SONY2FUJI_ENABLE_METAL\nfail();\n#else\nrun();\n#endif\n": 1,
            "#if defined(SONY2FUJI_ENABLE_METAL)\na();\n#elif defined(SONY2FUJI_ENABLE_D3D11)\nb();\n#else\nc();\n#endif\n": 1,
            "#if defined(SONY2FUJI_ENABLE_METAL)\na();\n#elif defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)\nb();\n#else\nc();\n#endif\n": 0,
            "#ifdef SONY2FUJI_ENABLE_METAL\n#include <x>\n#endif\n": 0,
            "#ifdef SONY2FUJI_ENABLE_METAL  // gpu-portability: metal-only DCP looks have no D3D11/GLES path\na();\n#else\nb();\n#endif\n": 0,
            "// gpu-portability: metal-only the stats kernel is Metal-only\n#ifdef SONY2FUJI_ENABLE_METAL\na();\n#else\nb();\n#endif\n": 0,
            "#ifdef SONY2FUJI_ENABLE_METAL  // gpu-portability: metal-only\na();\n#else\nb();\n#endif\n": 1,
            "#ifdef SONY2FUJI_ENABLE_METAL\n#ifdef OTHER\nx();\n#else\ny();\n#endif\n#endif\n": 0,
            "#ifdef OTHER\n#ifdef SONY2FUJI_ENABLE_METAL\nx();\n#else\ny();\n#endif\n#endif\n": 1,
            "#ifndef SONY2FUJI_ENABLE_METAL\nexpectUnsupported();\n#endif\n": 1,
            "#if !defined(SONY2FUJI_ENABLE_METAL)\nexpectUnsupported();\n#endif\n": 1,
            "#if !defined(SONY2FUJI_ENABLE_METAL) && !defined(SONY2FUJI_ENABLE_GLES) && !defined(SONY2FUJI_ENABLE_D3D11)\ncpuOnly();\n#endif\n": 0,
            "#ifdef SONY2FUJI_ENABLE_METAL // SONY2FUJI_ENABLE_D3D11 SONY2FUJI_ENABLE_GLES\na();\n#else\nb();\n#endif\n": 1,
            "#if defined(SONY2FUJI_ENABLE_METAL) && !defined(SONY2FUJI_ENABLE_D3D11) && !defined(SONY2FUJI_ENABLE_GLES)\na();\n#else\nb();\n#endif\n": 1,
            "#if defined(FOO) || \\\n    defined(SONY2FUJI_ENABLE_METAL)\na();\n#else\nb();\n#endif\n": 1,
            "/*\n#ifdef SONY2FUJI_ENABLE_METAL\n#else\n#endif\n*/\nint x;\n": 0,
        }
        for text, expected in cases.items():
            with self.subTest(text=text):
                self.assertEqual(len(metal_only_branches(text)), expected)


def _strip_cpp_comments_and_literals(text: str) -> str:
    def replace(match: re.Match[str]) -> str:
        token = match.group(0)
        newlines = "\n" * token.count("\n")
        if token.startswith(('"', "R\"")):
            return '""' + newlines
        if token.startswith("'"):
            return "''"
        return newlines

    return CPP_TOKEN_RE.sub(replace, text)


def _is_pure_win32_cond(kind: str, rest: str) -> bool:
    if kind == "ifdef":
        return rest.strip() == "_WIN32"
    if kind in ("if", "elif"):
        return bool(PURE_WIN32_RE.match(rest))
    return False


def _is_non_windows_cond(kind: str, rest: str) -> bool:
    stripped = rest.strip()
    if kind == "ifndef":
        return stripped == "_WIN32"
    if kind == "ifdef":
        return stripped in {"__APPLE__", "__linux__", "__ANDROID__", "__unix__", "TARGET_OS_IPHONE"}
    if kind in ("if", "elif"):
        if stripped == "0" or LINUX_DESKTOP_RE.fullmatch(stripped):
            return True
        clauses = stripped.split("||")
        if "_WIN32" in stripped:
            return all(NOT_WIN32_RE.search(clause) for clause in clauses)
        return all(
            POS_NON_WIN_OS_RE.search(clause) and not NEG_NON_WIN_OS_RE.search(clause)
            for clause in clauses
        )
    return False


def _first_call_arg(line: str, open_paren_end: int) -> str:
    depth = 0
    for idx in range(open_paren_end, len(line)):
        ch = line[idx]
        if ch == "(":
            depth += 1
        elif ch == ")":
            if depth == 0:
                return line[open_paren_end:idx].strip()
            depth -= 1
        elif ch in (",", ";") and depth == 0:
            return line[open_paren_end:idx].strip()
    return line[open_paren_end:].strip()


def _is_windows_compiled_source(path: Path) -> bool:
    if path.suffix not in SUFFIXES or not path.is_file():
        return False
    rel = path.relative_to(ROOT).as_posix()
    if rel in NON_WINDOWS_SRC_FILES:
        return False
    return not any(rel.startswith(prefix) for prefix in NON_WINDOWS_SRC_DIRS)


def windows_utf8_path_violations(text: str) -> list[tuple[int, str, str]]:
    raw_lines = text.splitlines()
    code_text = _strip_cpp_comments_and_literals(text)
    code_lines = code_text.splitlines()
    narrow_name_lines = _narrow_name_lines(code_text)
    stack: list[dict[str, bool]] = []
    findings: list[tuple[int, str, str]] = []

    for index, code in enumerate(code_lines):
        number = index + 1
        match = DIRECTIVE.match(code)
        if match:
            kind = match.group(1)
            rest = _condition(code_lines, index)[match.start(2):] if kind in ("if", "ifdef", "ifndef", "elif") else ""
            if kind in ("if", "ifdef", "ifndef"):
                pure_win = _is_pure_win32_cond(kind, rest)
                active_win = not _is_non_windows_cond(kind, rest)
                stack.append({"active_win": active_win, "saw_pure_win32": pure_win})
            elif kind == "elif" and stack:
                pure_win = _is_pure_win32_cond(kind, rest)
                stack[-1]["active_win"] = (not stack[-1]["saw_pure_win32"]) and (not _is_non_windows_cond(kind, rest))
                stack[-1]["saw_pure_win32"] = stack[-1]["saw_pure_win32"] or pure_win
            elif kind == "else" and stack:
                stack[-1]["active_win"] = not stack[-1]["saw_pure_win32"]
            elif kind == "endif" and stack:
                stack.pop()
            continue

        if not all(frame["active_win"] for frame in stack):
            continue
        if WIN_PATH_ALLOW.search(raw_lines[index]) or (index > 0 and WIN_PATH_ALLOW.search(raw_lines[index - 1])):
            continue

        snippet = raw_lines[index].strip()
        if PATH_NARROW_STRING_RE.search(code):
            findings.append((number, "path-narrow-string", snippet))
            continue
        if NARROW_FOPEN_RE.search(code):
            findings.append((number, "narrow-fopen", snippet))
            continue
        if index in narrow_name_lines:
            findings.append((number, "narrow-fs-arg", snippet))
            continue
        for head_re in (FS_CALL_HEAD_RE, FS_PATH_HEAD_RE, FSTREAM_HEAD_RE):
            flagged = False
            for call_match in head_re.finditer(code):
                arg = _first_call_arg(code, call_match.end())
                if arg and not SAFE_PATH_WRAPPER_RE.search(arg) and NARROW_PATH_ARG_RE.search(arg):
                    findings.append((number, "narrow-fs-arg", snippet))
                    flagged = True
                    break
            if flagged:
                break

    return findings


class WindowsUtf8PathGuardTests(unittest.TestCase):
    def test_windows_compiled_lutools_sources_avoid_acp_path_traps(self) -> None:
        findings = []
        for path in sorted(LUTOOLS_SRC.rglob("*")):
            if not _is_windows_compiled_source(path):
                continue
            rel = path.relative_to(ROOT).as_posix()
            for line, kind, snippet in windows_utf8_path_violations(
                path.read_text(encoding="utf-8", errors="replace")
            ):
                findings.append(f"{rel}:{line} [{kind}]: {snippet}")
        self.assertEqual(
            findings,
            [],
            "Convert UTF-8 paths via std::filesystem::u8path / pathFromUtf8 and .u8string() "
            "(or annotate `// win-utf8-path: allow <reason>`):\n" + "\n".join(findings),
        )

    def test_historic_windows_acp_path_traps_are_flagged(self) -> None:
        bad_cases = {
            "auto sz = std::filesystem::file_size(params.inputPath, ec);\n": "narrow-fs-arg",
            "auto mt = std::filesystem::last_write_time(params.inputPath, ec);\n": "narrow-fs-arg",
            "const std::string name = entry.path().filename().string();\n": "path-narrow-string",
            "const std::string s = p.generic_string();\n": "path-narrow-string",
            'FILE* f = std::fopen(path, "rb");\n': "narrow-fopen",
            "std::filesystem::path out(params.outputPath);\n": "narrow-fs-arg",
            "std::ifstream in(filepath_, std::ios::binary);\n": "narrow-fs-arg",
            "bool ok = std::filesystem::exists(p.u8string(), ec);\n": "narrow-fs-arg",
            "// win-utf8-path: allow\nconst auto s = p.string();\n": "path-narrow-string",
            "void f(const char* path) {\n    std::ifstream input(path);\n}\n": "narrow-fs-arg",
            "void f(const std::string& u8) {\n    file_size(u8);\n    std::filesystem::path p(\n        u8);\n}\n": "narrow-fs-arg",
            "void f(std::string_view name) {\n    std::filesystem::path p = name;\n}\n": "narrow-fs-arg",
        }
        for snippet, expected_kind in bad_cases.items():
            with self.subTest(snippet=snippet):
                found = windows_utf8_path_violations(snippet)
                self.assertEqual(len(found), 1, found)
                self.assertEqual(found[0][1], expected_kind)

        good_cases = (
            "auto sz = std::filesystem::file_size(std::filesystem::u8path(params.inputPath), ec);\n",
            "auto u8 = entry.path().filename().u8string();\n",
            "std::ifstream in(std::filesystem::u8path(filepath_), std::ios::binary);\n",
            "#ifdef _WIN32\n_wfopen(wpath, L\"rb\");\n#else\nstd::fopen(path, \"rb\");\n#endif\n",
            "#ifndef _WIN32\nconst auto s = p.string();\n#endif\n",
            "#if defined(__APPLE__) || defined(__linux__)\nstd::fopen(path, \"rb\");\n#endif\n",
            "// win-utf8-path: allow ASCII-only temp stem\nconst auto s = p.string();\n",
            "const auto s = p.string(); // win-utf8-path: allow ASCII-only enum key\n",
            'const char* doc = "entry.path().string() std::fopen(x)";\n',
            "void f(const std::filesystem::path& path) {\n    std::ifstream in(path);\n}\n",
            "void f(const std::string& path) {\n    use(path);\n}\nvoid g() {\n    std::ifstream in(path);\n}\n",
            "void log(const std::string& path);\nvoid f() {\n    for (const auto& path : all()) std::filesystem::remove(path);\n}\n",
            "std::filesystem::path cacheDir(const std::string& root);\n",
            "#if defined(__linux__) && !defined(__ANDROID__)\nconst auto s = p.string();\n#endif\n",
        )
        for snippet in good_cases:
            with self.subTest(snippet=snippet):
                self.assertEqual(windows_utf8_path_violations(snippet), [])

    def test_repaired_calls_are_flagged_when_put_back(self) -> None:
        self.assertTrue(_is_windows_compiled_source(LUTOOLS_SRC / "backends/ai/linux/linux_ai_device_policy.cpp"))
        for file, fixed, broken in (
            ("base/gpu_memory_budget.cpp", "input(std::filesystem::u8path(path))", "input(path)"),
            ("pipeline/sdr/pipeline_helpers.cpp", "file_size(fsPath, ec)", "file_size(utf8Path, ec)"),
        ):
            with self.subTest(file=file):
                text = (LUTOOLS_SRC / file).read_text(encoding="utf-8")
                self.assertIn(fixed, text)
                self.assertEqual(len(windows_utf8_path_violations(text.replace(fixed, broken))), 1)


if __name__ == "__main__":
    unittest.main()
