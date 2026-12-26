from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCANNED = (ROOT / "lutools/tests",)
LUTOOLS_SRC = ROOT / "lutools/src"
LUTOOLS_INCLUDE = ROOT / "lutools/include"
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
NOT_WIN32_TERM_RE = re.compile(r"^\s*!\s*defined\s*(?:\(\s*_WIN32\s*\)|_WIN32\b)\s*$")
NON_WIN_OS = r"(?:__APPLE__|__linux__|__ANDROID__|__unix__|TARGET_OS_IPHONE)"
POS_NON_WIN_OS_TERM_RE = re.compile(rf"^\s*defined\s*(?:\(\s*{NON_WIN_OS}\s*\)|{NON_WIN_OS}\b)\s*$")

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
FS_ONE_PATH_FUNCS = (
    "file_size|last_write_time|exists|is_regular_file|is_directory|is_symlink|"
    "status|symlink_status|canonical|weakly_canonical|absolute|space|"
    "remove|remove_all|create_directory|create_directories|"
    "directory_iterator|recursive_directory_iterator|read_symlink|"
    "current_path|hard_link_count|permissions|resize_file"
)
FS_TWO_PATH_FUNCS = (
    "equivalent|rename|copy|copy_file|relative|proximate|"
    "create_symlink|create_directory_symlink|create_hard_link"
)
FS_TWO_PATH_SET = frozenset(FS_TWO_PATH_FUNCS.split("|"))
FS_CALL_HEAD_RE = re.compile(
    rf"\b(?:std::filesystem|fs)::({FS_ONE_PATH_FUNCS}|{FS_TWO_PATH_FUNCS})\s*\("
)
FS_PATH_HEAD_RE = re.compile(r"\b(?:std::filesystem|fs)::path(?:\s+[A-Za-z_]\w*)?\s*([({])")
FS_PATH_ASSIGN_RE = re.compile(r"\b(?:std::filesystem|fs)::path\s+[A-Za-z_]\w*\s*=\s*([^;]+)")
FSTREAM_HEAD_RE = re.compile(r"\bstd::(?:i|o)?fstream(?:\s+[A-Za-z_]\w*)?\s*([({])")
FSTREAM_OPEN_RE = re.compile(r"\b([A-Za-z_]\w*)\s*(?:\.|->)\s*open\s*\(")
SAFE_PATH_WRAPPER_RE = re.compile(
    r"\b(?:u8path|pathFromUtf8|utf8ToWide)\s*\(|\bstd::move\s*\(\s*u8\b|(?<![.\w])std::u8string\b"
)
NARROW_PATH_ARG_RE = re.compile(
    r"(?:\.c_str\s*\(\s*\)|\.u8string\s*\(\s*\)|\.generic_u8string\s*\(\s*\))"
    r"|\bstd::string(?:_view)?\s*[({]"
    r"|\b(?:params|local|local_|opts|recipe|config|spec)\."
    r"(?:inputPath|outputPath|lutPath|profilePath|metadataSourcePath|path|"
    r"recipeFile|requestFile|infoFile|previewFile)\b"
    r"|\b(?:filepath_|modelDirectory_|inputPathStr)\b"
)
NARROW_TYPE_DECL_RE = re.compile(
    r"(?<![.\w:])(?<!\bunsigned\s)(?<!\bsigned\s)(?:const\s+)?(?:"
    r"char\s*(?:(?:const\s+)?\*+\s*(?:const\s+)?|(?:const\s+)?(?=[A-Za-z_]\w*\s*\[))"
    r"|std::string(?:_view)?\s*(?:const\s*)?(?:[*&]{1,2}\s*)?"
    r")([A-Za-z_]\w*)\b"
)
SAFE_TYPE_DECL_RE = re.compile(
    r"(?<![.\w:])(?:const\s+)?(?:"
    r"(?:std::filesystem|fs)::(?:path|file_status)"
    r"|std::wstring(?:_view)?"
    r"|wchar_t\s*(?:(?:const\s+)?\*+\s*(?:const\s+)?|(?:const\s+)?(?=[A-Za-z_]\w*\s*\[))"
    r")\s*(?:const\s*)?(?:[*&]{1,2}\s*)?([A-Za-z_]\w*)\b"
)
FSTREAM_VAR_DECL_RE = re.compile(r"\bstd::(?:i|o)?fstream\s+([A-Za-z_]\w*)\b")
AUTO_DECL_RE = re.compile(r"\b(?:const\s+)?auto\s*(?:[*&]{1,2}\s*)?([A-Za-z_]\w*)\s*=\s*([^;]+)")
NARROW_RHS_TAIL_RE = re.compile(r"(?:\.(?:generic_)?(?:u8)?string|\.(?:c_str|data))\s*\(\s*\)\s*$")
NARROW_RHS_RE = re.compile(
    r"\.(?:generic_)?(?:u8)?string\s*\(\s*\)"
    r"|\.c_str\s*\(\s*\)"
    r"|\bstd::string(?:_view)?\s*[({]"
    r"|\b(?:std::)?getenv\s*\("
    r"|\breadEnvUtf8\s*\("
)
SAFE_RHS_RE = re.compile(
    r"\b(?:u8path|pathFromUtf8|utf8ToWide)\s*\("
    r"|\b(?:std::filesystem|fs)::(?:path|temp_directory_path|current_path|absolute|"
    r"canonical|weakly_canonical|status|symlink_status|read_symlink)\b"
    r"|\.(?:parent_path|filename|stem|extension|lexically_normal)\s*\(\s*\)"
)
STRUCT_HEADER_RE = re.compile(r"\b(?:struct|class)\s+(?:final\s+)?([A-Za-z_]\w*)\b[^;{]*\{")
VAR_OF_TYPE_RE = re.compile(
    r"(?<![.\w:])(?:const\s+)?(?:[A-Za-z_]\w*::)*([A-Za-z_]\w+)\s*(?:const\s*)?(?:[*&]{1,2}\s*)?([A-Za-z_]\w*)\b"
)
PARAM_DECL_RE = re.compile(
    r"^(?:const\s+)?(?:[A-Za-z_]\w*::)*[A-Za-z_]\w+\s*(?:const\s*)?(?:[*&]{1,2}\s*)?[A-Za-z_]\w*(?:\s*=.*)?$"
)
MEMBER_ACCESS_RE = re.compile(
    r"^([A-Za-z_]\w*)\s*(?:\.|->)\s*([A-Za-z_]\w*)(?:\s*\.\s*(?:c_str|data)\s*\(\s*\))?$"
)
SIMPLE_IDENT_RE = re.compile(
    r"^(?:std::move\s*\(\s*)?([A-Za-z_]\w*)(?:\s*\.\s*(?:c_str|data)\s*\(\s*\))?(?:\s*\))?$"
)
METHOD_DEF_CLASS_RE = re.compile(r"\b([A-Za-z_]\w*)::[A-Za-z_~]\w*\s*\(")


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


def _strip_outer_parens(expr: str) -> str:
    s = expr.strip()
    while s.startswith("(") and s.endswith(")"):
        depth = 0
        balanced = True
        for i, ch in enumerate(s):
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0 and i < len(s) - 1:
                    balanced = False
                    break
        if not balanced or depth != 0:
            break
        s = s[1:-1].strip()
    return s


def _is_non_windows_cond(kind: str, rest: str) -> bool:
    stripped = rest.strip()
    if kind == "ifndef":
        return stripped == "_WIN32"
    if kind == "ifdef":
        return stripped in {"__APPLE__", "__linux__", "__ANDROID__", "__unix__", "TARGET_OS_IPHONE"}
    if kind in ("if", "elif"):
        if stripped == "0":
            return True
        for clause in stripped.split("||"):
            terms = clause.split("&&")
            if not any(
                (t := _strip_outer_parens(term)) == "0"
                or bool(NOT_WIN32_TERM_RE.match(t))
                or bool(POS_NON_WIN_OS_TERM_RE.match(t))
                for term in terms
            ):
                return False
        return True
    return False


def _call_args(line: str, open_end: int, open_char: str = "(") -> list[str]:
    args: list[str] = []
    start = open_end
    depth_paren = 0
    depth_brace = 0
    for idx in range(open_end, len(line)):
        ch = line[idx]
        if ch == "(":
            depth_paren += 1
        elif ch == ")":
            if open_char == "(" and depth_paren == 0 and depth_brace == 0:
                args.append(line[start:idx].strip())
                return args
            depth_paren = max(0, depth_paren - 1)
        elif ch == "{":
            depth_brace += 1
        elif ch == "}":
            if open_char == "{" and depth_paren == 0 and depth_brace == 0:
                args.append(line[start:idx].strip())
                return args
            depth_brace = max(0, depth_brace - 1)
        elif ch == "," and depth_paren == 0 and depth_brace == 0:
            args.append(line[start:idx].strip())
            start = idx + 1
        elif ch == ";" and depth_paren == 0 and depth_brace == 0:
            args.append(line[start:idx].strip())
            return args
    tail = line[start:].strip()
    if tail:
        args.append(tail)
    return args


def _collect_struct_narrow_fields(texts: list[str]) -> dict[str, set[str]]:
    fields: dict[str, set[str]] = {}
    for text in texts:
        code = _strip_cpp_comments_and_literals(text)
        for match in STRUCT_HEADER_RE.finditer(code):
            type_name = match.group(1)
            depth = 1
            pos = match.end()
            while pos < len(code) and depth > 0:
                if code[pos] == "{":
                    depth += 1
                elif code[pos] == "}":
                    depth -= 1
                pos += 1
            body = code[match.end():pos - 1]
            brace_depth = 0
            direct_chars: list[str] = []
            for ch in body:
                if ch == "{":
                    brace_depth += 1
                elif ch == "}":
                    brace_depth = max(0, brace_depth - 1)
                elif brace_depth == 0:
                    direct_chars.append(ch)
            for stmt in "".join(direct_chars).split(";"):
                if "(" in stmt:
                    continue
                for decl in NARROW_TYPE_DECL_RE.finditer(stmt):
                    fields.setdefault(type_name, set()).add(decl.group(1))
    return fields


def _repo_struct_narrow_fields() -> dict[str, set[str]]:
    texts: list[str] = []
    for base in (LUTOOLS_SRC, LUTOOLS_INCLUDE):
        for path in sorted(base.rglob("*")):
            if path.suffix in {".h", ".hpp"} and path.is_file():
                texts.append(path.read_text(encoding="utf-8", errors="replace"))
    return _collect_struct_narrow_fields(texts)


def _lookup_scope(scopes: list[dict[str, str]], name: str) -> str | None:
    for scope in reversed(scopes):
        if name in scope:
            return scope[name]
    return None


def _record_decls(
    text: str,
    target_kind: dict[str, str],
    target_type: dict[str, str],
    struct_fields: dict[str, set[str]],
    visible_kinds: list[dict[str, str]] | None = None,
) -> None:
    for match in SAFE_TYPE_DECL_RE.finditer(text):
        target_kind[match.group(1)] = "safe"
    for match in NARROW_TYPE_DECL_RE.finditer(text):
        name = match.group(1)
        if target_kind.get(name) != "safe":
            target_kind[name] = "narrow"
    for match in FSTREAM_VAR_DECL_RE.finditer(text):
        target_kind[match.group(1)] = "fstream"
    for match in AUTO_DECL_RE.finditer(text):
        name, rhs = match.group(1), match.group(2).strip()
        if NARROW_RHS_TAIL_RE.search(rhs):
            target_kind[name] = "narrow"
        elif SAFE_RHS_RE.search(rhs):
            target_kind[name] = "safe"
        elif NARROW_RHS_RE.search(rhs):
            target_kind[name] = "narrow"
        elif visible_kinds is not None:
            ident_match = SIMPLE_IDENT_RE.match(rhs)
            if ident_match:
                inherited = _lookup_scope(visible_kinds, ident_match.group(1))
                if inherited in ("narrow", "safe"):
                    target_kind[name] = inherited
    if struct_fields:
        for match in VAR_OF_TYPE_RE.finditer(text):
            type_name, var_name = match.group(1), match.group(2)
            if type_name in struct_fields:
                target_type[var_name] = type_name


def _split_top_level(expr: str, sep: str) -> list[str]:
    parts: list[str] = []
    depth = 0
    start = 0
    for idx, ch in enumerate(expr):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth = max(0, depth - 1)
        elif ch == sep and depth == 0:
            parts.append(expr[start:idx].strip())
            start = idx + 1
    parts.append(expr[start:].strip())
    return parts


def _is_narrow_arg(
    arg: str,
    kind_scopes: list[dict[str, str]],
    type_scopes: list[dict[str, str]],
    struct_fields: dict[str, set[str]],
    current_class: str | None,
) -> bool:
    expr = _strip_outer_parens(arg)
    if not expr or SAFE_PATH_WRAPPER_RE.search(expr):
        return False
    if NARROW_PATH_ARG_RE.search(expr):
        return True
    q_parts = _split_top_level(expr, "?")
    if len(q_parts) == 2:
        branch_parts = _split_top_level(q_parts[1], ":")
        if len(branch_parts) == 2:
            return any(
                _is_narrow_arg(branch, kind_scopes, type_scopes, struct_fields, current_class)
                for branch in branch_parts
            )
    plus_parts = _split_top_level(expr, "+")
    if len(plus_parts) > 1:
        return any(
            _is_narrow_arg(part, kind_scopes, type_scopes, struct_fields, current_class)
            for part in plus_parts
        )
    ident_match = SIMPLE_IDENT_RE.match(expr)
    if ident_match:
        name = ident_match.group(1)
        kind = _lookup_scope(kind_scopes, name)
        if kind == "narrow":
            return True
        if kind == "safe":
            return False
        if current_class and name in struct_fields.get(current_class, ()):
            return True
    mem_match = MEMBER_ACCESS_RE.match(expr)
    if mem_match:
        obj, field = mem_match.group(1), mem_match.group(2)
        obj_type = _lookup_scope(type_scopes, obj)
        if obj_type and field in struct_fields.get(obj_type, ()):
            return True
    return False


def _line_narrow_fs_violation(
    code: str,
    kind_scopes: list[dict[str, str]],
    type_scopes: list[dict[str, str]],
    struct_fields: dict[str, set[str]],
    current_class: str | None,
) -> bool:
    for call_match in FS_CALL_HEAD_RE.finditer(code):
        check_count = 2 if call_match.group(1) in FS_TWO_PATH_SET else 1
        args = _call_args(code, call_match.end(), "(")
        if any(
            _is_narrow_arg(arg, kind_scopes, type_scopes, struct_fields, current_class)
            for arg in args[:check_count]
        ):
            return True
    for head_re in (FS_PATH_HEAD_RE, FSTREAM_HEAD_RE):
        for call_match in head_re.finditer(code):
            args = _call_args(code, call_match.end(), call_match.group(1))
            arg = args[0] if args else ""
            if head_re is FS_PATH_HEAD_RE and PARAM_DECL_RE.match(arg):
                continue
            if _is_narrow_arg(arg, kind_scopes, type_scopes, struct_fields, current_class):
                return True
    for assign_match in FS_PATH_ASSIGN_RE.finditer(code):
        if _is_narrow_arg(assign_match.group(1), kind_scopes, type_scopes, struct_fields, current_class):
            return True
    for open_match in FSTREAM_OPEN_RE.finditer(code):
        if _lookup_scope(kind_scopes, open_match.group(1)) == "fstream":
            args = _call_args(code, open_match.end(), "(")
            if args and _is_narrow_arg(args[0], kind_scopes, type_scopes, struct_fields, current_class):
                return True
    return False


def _is_windows_compiled_source(path: Path) -> bool:
    if path.suffix not in SUFFIXES or not path.is_file():
        return False
    rel = path.relative_to(ROOT).as_posix()
    if rel in NON_WINDOWS_SRC_FILES:
        return False
    return not any(rel.startswith(prefix) for prefix in NON_WINDOWS_SRC_DIRS)


def windows_utf8_path_violations(
    text: str,
    struct_fields: dict[str, set[str]] | None = None,
) -> list[tuple[int, str, str]]:
    raw_lines = text.splitlines()
    code_lines = _strip_cpp_comments_and_literals(text).splitlines()
    merged_fields: dict[str, set[str]] = {k: set(v) for k, v in (struct_fields or {}).items()}
    for k, v in _collect_struct_narrow_fields([text]).items():
        merged_fields.setdefault(k, set()).update(v)

    stack: list[dict[str, bool]] = []
    kind_scopes: list[dict[str, str]] = [{}]
    type_scopes: list[dict[str, str]] = [{}]
    class_stack: list[str | None] = [None]
    pending_kind: dict[str, str] = {}
    pending_type: dict[str, str] = {}
    pending_class: str | None = None
    sig_buffer = ""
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

        stripped = code.strip()
        opens = code.count("{")
        closes = code.count("}")
        is_brace_init_stmt = opens > 0 and opens == closes and stripped.endswith(";")
        opens_block = opens > 0 and not is_brace_init_stmt
        if opens_block:
            before_brace, after_brace = code.split("{", 1)
            sig_text = (sig_buffer + " " + before_brace).strip()
            sig_buffer = ""
            pending_kind, pending_type, pending_class = {}, {}, None
            class_match = METHOD_DEF_CLASS_RE.search(sig_text)
            if class_match and class_match.group(1) in merged_fields:
                pending_class = class_match.group(1)
            if "(" in sig_text:
                _record_decls(sig_text, pending_kind, pending_type, merged_fields, kind_scopes)
            if after_brace.strip():
                _record_decls(after_brace, pending_kind, pending_type, merged_fields, kind_scopes + [pending_kind])
        else:
            if stripped.endswith(";") or closes > 0:
                sig_buffer = ""
                _record_decls(code, kind_scopes[-1], type_scopes[-1], merged_fields, kind_scopes)
            elif "(" in code or sig_buffer:
                sig_buffer = (sig_buffer + " " + code)[-600:]
                if "=" in code or re.match(r"^(?:for|if|while)\s*\(", stripped):
                    _record_decls(code, kind_scopes[-1], type_scopes[-1], merged_fields, kind_scopes)
            else:
                _record_decls(code, kind_scopes[-1], type_scopes[-1], merged_fields, kind_scopes)

        if all(frame["active_win"] for frame in stack) and not (
            WIN_PATH_ALLOW.search(raw_lines[index])
            or (index > 0 and WIN_PATH_ALLOW.search(raw_lines[index - 1]))
        ):
            check_kinds = kind_scopes + ([pending_kind] if opens_block and pending_kind else [])
            check_types = type_scopes + ([pending_type] if opens_block and pending_type else [])
            current_class = (
                pending_class
                if opens_block and pending_class
                else next((cls for cls in reversed(class_stack) if cls), None)
            )
            snippet = raw_lines[index].strip()
            if PATH_NARROW_STRING_RE.search(code):
                findings.append((number, "path-narrow-string", snippet))
            elif NARROW_FOPEN_RE.search(code):
                findings.append((number, "narrow-fopen", snippet))
            elif _line_narrow_fs_violation(code, check_kinds, check_types, merged_fields, current_class):
                findings.append((number, "narrow-fs-arg", snippet))

        if not is_brace_init_stmt:
            for _ in range(opens):
                kind_scopes.append(pending_kind if pending_kind else {})
                type_scopes.append(pending_type if pending_type else {})
                class_stack.append(pending_class)
                pending_kind, pending_type, pending_class = {}, {}, None
            for _ in range(closes):
                if len(kind_scopes) > 1:
                    kind_scopes.pop()
                    type_scopes.pop()
                    class_stack.pop()

    return findings


class WindowsUtf8PathGuardTests(unittest.TestCase):
    def test_windows_compiled_lutools_sources_avoid_acp_path_traps(self) -> None:
        struct_fields = _repo_struct_narrow_fields()
        findings = []
        for path in sorted(LUTOOLS_SRC.rglob("*")):
            if not _is_windows_compiled_source(path):
                continue
            rel = path.relative_to(ROOT).as_posix()
            for line, kind, snippet in windows_utf8_path_violations(
                path.read_text(encoding="utf-8", errors="replace"),
                struct_fields=struct_fields,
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
            "void mix(const std::string& utf8Path) {\n    auto sz = std::filesystem::file_size(utf8Path, ec);\n}\n": "narrow-fs-arg",
            "void f(std::string_view sv) {\n    std::filesystem::path p{sv};\n}\n": "narrow-fs-arg",
            "void f(const std::string& dst, const std::filesystem::path& src) {\n    std::filesystem::rename(src, dst, ec);\n}\n": "narrow-fs-arg",
            "void f(const std::string& p) {\n    std::filesystem::path out = p;\n}\n": "narrow-fs-arg",
            "void f(const std::string& p) {\n    std::ofstream out;\n    out.open(p, std::ios::binary);\n}\n": "narrow-fs-arg",
            "void f(const std::filesystem::path& p) {\n    const auto s = p.u8string();\n    std::filesystem::exists(s, ec);\n}\n": "narrow-fs-arg",
            "struct Info { std::string libraryPath; };\nvoid f(const Info& ep) {\n    auto p = std::filesystem::path(ep.libraryPath);\n}\n": "narrow-fs-arg",
            "void f(const std::string& a) {\n    if (ok) { std::string b = a; std::ifstream in(b); }\n}\n": "narrow-fs-arg",
            "void f(const std::string& dir) {\n    std::ifstream in(dir + \"/file\");\n}\n": "narrow-fs-arg",
            "void f(char const* raw) {\n    std::string p{raw};\n    std::ifstream in(p);\n}\n": "narrow-fs-arg",
            "void f(const std::string& raw) {\n    const auto alias = raw;\n    std::filesystem::exists(alias, ec);\n}\n": "narrow-fs-arg",
            "#if !(defined(__linux__) && !defined(__ANDROID__))\nconst auto s = p.string();\n#endif\n": "path-narrow-string",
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
            "void f(const std::filesystem::path& path) {\n    std::ifstream in(path);\n}\n",
            "void f(const std::wstring& path) {\n    std::ifstream in(path);\n}\n",
            "void f() {\n    wchar_t buf[260];\n    auto p = std::filesystem::path(buf);\n}\n",
            "void f(const std::string& path) {\n    const auto fsPath = std::filesystem::u8path(path.c_str());\n    std::ifstream in(fsPath);\n}\n",
            "void f(const std::string& p)\n{\n    (void)p;\n}\nvoid g(const std::filesystem::path& p)\n{\n    std::ifstream in(p);\n}\n",
            "void f(const std::string& path) {\n    { const auto path = std::filesystem::u8path(raw); std::ifstream in(path); }\n}\n",
            "std::filesystem::path pathFromUtf8(const std::string& utf8) {\n    return std::filesystem::u8path(utf8);\n}\n",
            "#ifdef _WIN32\n_wfopen(wpath, L\"rb\");\n#else\nstd::fopen(path, \"rb\");\n#endif\n",
            "#ifndef _WIN32\nconst auto s = p.string();\n#endif\n",
            "#if defined(__APPLE__) || defined(__linux__)\nstd::fopen(path, \"rb\");\n#endif\n",
            "#if defined(__linux__) && !defined(__ANDROID__)\nconst auto s = p.string();\n#endif\n",
            "// win-utf8-path: allow ASCII-only temp stem\nconst auto s = p.string();\n",
            "const auto s = p.string(); // win-utf8-path: allow ASCII-only enum key\n",
            'const char* doc = "entry.path().string() std::fopen(x)";\n',
        )
        for snippet in good_cases:
            with self.subTest(snippet=snippet):
                self.assertEqual(windows_utf8_path_violations(snippet), [])

    def test_regressions_in_real_files_and_linux_policy_coverage(self) -> None:
        struct_fields = _repo_struct_narrow_fields()

        budget_path = ROOT / "lutools/src/base/gpu_memory_budget.cpp"
        budget_text = budget_path.read_text(encoding="utf-8")
        reverted_budget = budget_text.replace(
            "std::ifstream input(std::filesystem::u8path(path));",
            "std::ifstream input(path);",
        )
        self.assertNotEqual(reverted_budget, budget_text)
        budget_hits = windows_utf8_path_violations(reverted_budget, struct_fields=struct_fields)
        self.assertEqual(len(budget_hits), 1, budget_hits)
        self.assertEqual(budget_hits[0][1], "narrow-fs-arg")

        helpers_path = ROOT / "lutools/src/pipeline/sdr/pipeline_helpers.cpp"
        helpers_text = helpers_path.read_text(encoding="utf-8")
        reverted_helpers = helpers_text.replace(
            "std::filesystem::file_size(fsPath, ec)",
            "std::filesystem::file_size(utf8Path, ec)",
        )
        self.assertNotEqual(reverted_helpers, helpers_text)
        helpers_hits = windows_utf8_path_violations(reverted_helpers, struct_fields=struct_fields)
        self.assertEqual(len(helpers_hits), 1, helpers_hits)
        self.assertEqual(helpers_hits[0][1], "narrow-fs-arg")

        linux_policy_path = ROOT / "lutools/src/backends/ai/linux/linux_ai_device_policy.cpp"
        self.assertTrue(_is_windows_compiled_source(linux_policy_path))
        policy_text = linux_policy_path.read_text(encoding="utf-8")
        reverted_policy = policy_text.replace(
            "std::filesystem::u8path(ep.libraryPath).filename().u8string()",
            "std::filesystem::path(ep.libraryPath).filename().u8string()",
        )
        self.assertNotEqual(reverted_policy, policy_text)
        policy_hits = windows_utf8_path_violations(reverted_policy, struct_fields=struct_fields)
        self.assertEqual(len(policy_hits), 1, policy_hits)
        self.assertEqual(policy_hits[0][1], "narrow-fs-arg")


if __name__ == "__main__":
    unittest.main()
