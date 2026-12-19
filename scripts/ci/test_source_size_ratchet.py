"""R-ROT-1 contract tests enforcing <=800-line files and <=150-line functions."""

from __future__ import annotations

import ast
from collections import Counter
import json
import multiprocessing as mp
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
RATCHET_PATH = Path(__file__).resolve().with_name("source-size-ratchet.json")

MAX_FILE_LINES = 800
MAX_FUNCTION_LINES = 150
SHRINK_STEP_FILE_LINES = 100
SHRINK_STEP_FUNCTION_LINES = 50

PRODUCTION_EXTS = {
    ".c",
    ".cc",
    ".cpp",
    ".cxx",
    ".h",
    ".hpp",
    ".mm",
    ".m",
    ".swift",
    ".kt",
    ".java",
    ".cs",
    ".py",
}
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

# Linear-time, non-MULTILINE scanner regexes (buffer prefixed with "\n" when '#' branches are present).
_C_PLAIN_TOK_RE = re.compile(
    r"//[^\n]*(?:\\\r?\n[^\n]*)*"
    r"|/\*[\s\S]*?\*/"
    r"|\"[^\"\\]*(?:\\.[^\"\\]*)*\""
    r"|(?<![0-9A-Za-z_])'(?:\\[^\n]|[^'\\\n]){1,12}'"
    r"|(?P<tok>[{}]|\n[ \t]*#[^\n]*(?:\\\r?\n[^\n]*)*)"
)
_C_RAW_TOK_RE = re.compile(
    r"//[^\n]*(?:\\\r?\n[^\n]*)*"
    r"|/\*[\s\S]*?\*/"
    r"|R\"([^\s()\\]{0,16})\([\s\S]*?\)\1\""
    r"|\"[^\"\\]*(?:\\.[^\"\\]*)*\""
    r"|(?<![0-9A-Za-z_])'(?:\\[^\n]|[^'\\\n]){1,12}'"
    r"|(?P<tok>[{}]|\n[ \t]*#[^\n]*(?:\\\r?\n[^\n]*)*)"
)
_SIMPLE_TOK_RE = re.compile(
    r"//[^\n]*"
    r"|/\*[\s\S]*?\*/"
    r"|\"[^\"\\\n]*(?:\\.[^\"\\\n]*)*\""
    r"|(?P<tok>[{}])"
)
_CS_FULL_TOK_RE = re.compile(
    r"//[^\n]*"
    r"|/\*[\s\S]*?\*/"
    r"|(?:\$@|@\$|@)\"[^\"]*(?:\"\"[^\"]*)*\""
    r"|\"\"\"[\s\S]*?\"\"\""
    r"|\"[^\"\\]*(?:\\.[^\"\\]*)*\""
    r"|(?<![0-9A-Za-z_])'(?:\\[^\n]|[^'\\\n]){1,12}'"
    r"|(?P<tok>[{}]|\n[ \t]*#[^\n]*)"
)
_SWIFT_FULL_TOK_RE = re.compile(
    r"//[^\n]*"
    r"|/\*[\s\S]*?\*/"
    r"|#+\"\"\"[\s\S]*?\"\"\"#+"
    r"|#+\"[^\n]*?\"#+"
    r"|\"\"\"[\s\S]*?\"\"\""
    r"|\"[^\"\\\n]*(?:\\.[^\"\\\n]*)*\""
    r"|(?P<tok>[{}]|\n[ \t]*#(?:if|elseif|else|endif)\b[^\n]*)"
)
_KJ_FULL_TOK_RE = re.compile(
    r"//[^\n]*"
    r"|/\*[\s\S]*?\*/"
    r"|\"\"\"[\s\S]*?\"\"\""
    r"|\"[^\"\\\n]*(?:\\.[^\"\\\n]*)*\""
    r"|(?<![0-9A-Za-z_])'(?:\\[^\n]|[^'\\\n]){1,12}'"
    r"|(?P<tok>[{}])"
)

_CONTAINER_RE = re.compile(
    r"\b(?:namespace|class|struct|interface|record|extension|enum|protocol|actor|union|object)\b"
    r"|@(?:interface|implementation|protocol)\b"
    r"|\bextern\s*\"?\s*\"?\s*$"
)
_CONTROL_KEYWORDS = {
    "if",
    "else",
    "for",
    "while",
    "switch",
    "catch",
    "try",
    "do",
    "when",
    "synchronized",
    "using",
    "lock",
    "checked",
    "unchecked",
    "fixed",
    "unsafe",
    "return",
    "sizeof",
    "alignof",
    "typeof",
    "decltype",
    "static_assert",
    "get",
    "set",
    "didSet",
    "willSet",
}
_SWIFT_DECL_RE = re.compile(
    r"(?:^|[;\s])(?:(?:public|private|fileprivate|internal|open|static|class|override|mutating|nonmutating|final|nonisolated|convenience|required|dynamic|prefix|postfix|infix|async|throws|rethrows|distributed)\s+|@[A-Za-z_][A-Za-z0-9_]*(?:\([^()]*\))?\s+)*"
    r"(?:(func)\s+([A-Za-z_`][A-Za-z0-9_`]*)|(init|deinit|subscript)\b|(struct|class|enum|protocol|extension|actor)\b)"
)
_KT_DECL_RE = re.compile(
    r"(?:^|[;\s])(?:(?:public|private|protected|internal|override|suspend|inline|noinline|crossinline|operator|infix|tailrec|external|actual|expect|open|final|abstract|sealed|data|inner|enum|annotation|value)\s+|@[A-Za-z_][A-Za-z0-9_]*(?:\([^()]*\))?\s+)*"
    r"(?:(fun)\s+(?:<[^>]+>\s*)?(?:[A-Za-z_][A-Za-z0-9_.]*\.)?([A-Za-z_`][A-Za-z0-9_`]*)|(class|interface|object)\b)"
)
_OBJC_METHOD_RE = re.compile(r"^[ \t]*([-+])\s*\([^)]+\)\s*([A-Za-z_][A-Za-z0-9_]*)", re.MULTILINE)
_CPP_OP_RE = re.compile(
    r"\b(operator\s*(?:\(\)|\[\]|<<=?|>>=?|->\*?|<=|>=|==|!=|\+\+|--|&&|\|\||[+\-*/%^&|~!=<>,]))\s*\("
)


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


def _blank_header(raw: str, pat: re.Pattern[str]) -> str:
    if not raw:
        return ""
    if '"' not in raw and "'" not in raw and "//" not in raw and "/*" not in raw and "#" not in raw:
        return raw
    out: list[str] = []
    last = 0
    for m in pat.finditer("\n" + raw):
        if m.lastgroup and m.group(0) in ("{", "}"):
            continue
        s, e = m.start() - 1, m.end() - 1
        if s < 0:
            s = 0
        out.append(raw[last:s])
        seg = raw[s:e]
        n = seg.count("\n")
        out.append((" " + "\n" * n) if n else " ")
        last = e
    out.append(raw[last:])
    return "".join(out)


def _mask_top_level_parens(text: str) -> str:
    if "(" not in text:
        return text
    out = list(text)
    depth = 0
    for i, ch in enumerate(out):
        if ch == "(":
            if depth > 0:
                out[i] = " "
            depth += 1
        elif ch == ")":
            if depth > 0:
                depth -= 1
                if depth > 0:
                    out[i] = " "
        elif depth > 0 and ch != "\n":
            out[i] = " "
    return "".join(out)


def _find_matching_paren_backward(text: str, close_idx: int) -> int:
    depth = 0
    for i in range(close_idx, -1, -1):
        ch = text[i]
        if ch == ")":
            depth += 1
        elif ch == "(":
            depth -= 1
            if depth == 0:
                return i
    return -1


def _classify_header(header: str, ext: str) -> tuple[str, str | None, int]:
    stripped = header.strip()
    if not stripped:
        return ("other", None, 0)

    if ext == ".swift":
        has_fn_kw = ("func" in header or "init" in header or "subscript" in header)
        has_cont_kw = (
            "class" in header
            or "struct" in header
            or "enum" in header
            or "protocol" in header
            or "extension" in header
            or "actor" in header
        )
        if not has_fn_kw and not has_cont_kw:
            return ("other", None, 0)
        masked = _mask_top_level_parens(header)
        matches = list(_SWIFT_DECL_RE.finditer(masked))
        if matches:
            m = matches[-1]
            if m.group(4):
                return ("container", None, 0)
            tail = masked[m.end():]
            if re.search(r"\b(?:var|let)\b", tail):
                return ("other", None, 0)
            name = m.group(2) if m.group(1) else m.group(3)
            return ("fn", name.strip("`"), m.start())
        if has_cont_kw and re.search(r"\b(?:class|struct|enum|protocol|extension|actor)\b", stripped):
            return ("container", None, 0)
        return ("other", None, 0)

    if ext == ".kt":
        has_fn_kw = "fun" in header
        has_cont_kw = "class" in header or "interface" in header or "object" in header
        if not has_fn_kw and not has_cont_kw:
            return ("other", None, 0)
        masked = _mask_top_level_parens(header)
        matches = list(_KT_DECL_RE.finditer(masked))
        if matches:
            m = matches[-1]
            if m.group(3):
                return ("container", None, 0)
            tail = masked[m.end():]
            if "(" in tail and "=" not in tail.split("(", 1)[0]:
                return ("fn", m.group(2).strip("`"), m.start())
        if has_cont_kw and re.search(r"\b(?:class|interface|object|enum)\b", masked):
            return ("container", None, 0)
        return ("other", None, 0)

    if ext in {".m", ".mm"}:
        objc_matches = list(_OBJC_METHOD_RE.finditer(header))
        if objc_matches:
            m_objc = objc_matches[-1]
            if ";" not in header[m_objc.end():] and "@end" not in header[m_objc.end():]:
                return ("fn", m_objc.group(2), m_objc.start())

    if ")" not in header:
        if _CONTAINER_RE.search(stripped):
            return ("container", None, 0)
        return ("other", None, 0)

    idx = len(header)
    if ext == ".cs":
        m_where = re.search(r"\)\s+where\s+[A-Za-z_]", header)
        if m_where:
            idx = m_where.start() + 1
    while True:
        last_rparen = header.rfind(")", 0, idx)
        if last_rparen == -1:
            break
        after_paren = header[last_rparen + 1:].strip()
        lparen = _find_matching_paren_backward(header, last_rparen)
        if lparen == -1:
            break
        before_paren = header[:lparen].rstrip()
        m_qual = re.search(
            r"\b(noexcept|throw|requires|__attribute__|__declspec|decltype|alignas)\s*$",
            before_paren,
        )
        if m_qual:
            idx = m_qual.start()
            continue
        if after_paren.startswith("]"):
            idx = lparen
            continue

        m_op = _CPP_OP_RE.search(header[:lparen + 1])
        if m_op and m_op.end() == lparen + 1:
            return ("fn", re.sub(r"\s+", "", m_op.group(1)), 0)

        bp = before_paren
        if bp.endswith(">"):
            tdepth = 0
            for k in range(len(bp) - 1, -1, -1):
                if bp[k] == ">":
                    tdepth += 1
                elif bp[k] == "<":
                    tdepth -= 1
                    if tdepth == 0:
                        bp = bp[:k].rstrip()
                        break

        m_id = re.search(r"([~A-Za-z_][A-Za-z0-9_]*)\s*$", bp)
        if m_id:
            ident = m_id.group(1)
            if ident in _CONTROL_KEYWORDS:
                return ("other", None, 0)
            if after_paren.startswith(":"):
                tail_words = re.findall(r"[A-Za-z_][A-Za-z0-9_]*", after_paren)
                if after_paren and after_paren[-1] not in ")}" and (
                    not tail_words or tail_words[-1] not in {"const", "override", "final", "noexcept"}
                ):
                    return ("init_brace", None, 0)
            pre_id = bp[:m_id.start()]
            if re.search(r"\b(?:class|struct|interface|record)\s+$", pre_id):
                return ("container", None, 0)
            if "=" in pre_id and "operator" not in pre_id:
                return ("other", None, 0)
            if re.search(r"\bnew\s+(?:[A-Za-z_][A-Za-z0-9_.<>,\s]*\s+)?$", pre_id):
                return ("other", None, 0)
            return ("fn", ident, 0)
        break

    if _CONTAINER_RE.search(stripped):
        return ("container", None, 0)
    return ("other", None, 0)


def _select_tok_pattern(ext: str, text: str) -> tuple[re.Pattern[str], bool]:
    if ext == ".cs":
        if '@"' in text or '"""' in text or "#" in text or "'" in text:
            return _CS_FULL_TOK_RE, True
        return _SIMPLE_TOK_RE, False
    if ext == ".swift":
        if '"""' in text or '#"' in text or "#if" in text:
            return _SWIFT_FULL_TOK_RE, True
        return _SIMPLE_TOK_RE, False
    if ext in {".kt", ".java"}:
        if '"""' in text or "'" in text:
            return _KJ_FULL_TOK_RE, False
        return _SIMPLE_TOK_RE, False
    if 'R"' in text:
        return _C_RAW_TOK_RE, True
    return _C_PLAIN_TOK_RE, True


def scan_oversized_functions_in_text(rel_path: str, text: str, max_lines: int = MAX_FUNCTION_LINES) -> list[tuple[str, int]]:
    if text.count("\n") < max_lines:
        return []
    ext = PurePosixPath(rel_path).suffix.lower()
    raw_hits: list[tuple[str, int, int]] = []  # (name, lineno_sort_key, length)

    if ext == ".py":
        tree = ast.parse(text, filename=rel_path)
        stack: list[ast.AST] = list(tree.body)
        while stack:
            node = stack.pop()
            if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and node.end_lineno is not None:
                length = node.end_lineno - node.lineno + 1
                if length > max_lines:
                    raw_hits.append((node.name, node.lineno, length))
            for attr in ("body", "orelse", "finalbody", "handlers", "cases"):
                sub = getattr(node, attr, None)
                if sub:
                    stack.extend(sub)
    else:
        pat, needs_nl = _select_tok_pattern(ext, text)
        buf = "\n" + text if needs_nl else text
        depth = 0
        pp_stack: list[tuple[int, list[int], tuple[str, int, int] | None, list[int]]] = []
        container_depths: list[int] = []
        init_brace_depths: list[int] = []
        current_fn: tuple[str, int, int] | None = None
        stmt_start = 0
        last_nl_pos = 0
        last_nl_count = 0

        def line_idx_at(target_pos: int) -> int:
            nonlocal last_nl_pos, last_nl_count
            if target_pos > last_nl_pos:
                last_nl_count += buf.count("\n", last_nl_pos, target_pos)
                last_nl_pos = target_pos
            return last_nl_count

        for m in pat.finditer(buf):
            if not m.lastgroup:
                continue
            tok = m.group(0)
            pos = m.start()
            if tok == "{":
                if current_fn is not None or init_brace_depths:
                    depth += 1
                    continue
                clean_hdr = _blank_header(buf[stmt_start:pos], pat)
                if ";" in clean_hdr:
                    # Trim to after the last top-level ';' (outside parens)
                    pdepth = 0
                    last_semi = -1
                    for idx_c, ch in enumerate(clean_hdr):
                        if ch == "(":
                            pdepth += 1
                        elif ch == ")" and pdepth > 0:
                            pdepth -= 1
                        elif ch == ";" and pdepth == 0:
                            last_semi = idx_c
                    if last_semi != -1:
                        semi_nl = clean_hdr[:last_semi + 1].count("\n")
                        clean_hdr = clean_hdr[last_semi + 1:]
                    else:
                        semi_nl = 0
                else:
                    semi_nl = 0
                if "(" in clean_hdr and clean_hdr.count("(") > clean_hdr.count(")"):
                    depth += 1
                    init_brace_depths.append(depth)
                    continue
                kind, fn_name, hdr_off = _classify_header(clean_hdr, ext)
                depth += 1
                if kind == "fn" and fn_name is not None:
                    hdr_slice = clean_hdr[hdr_off:]
                    non_ws = len(hdr_slice) - len(hdr_slice.lstrip())
                    nl_before = semi_nl + clean_hdr[:hdr_off + non_ws].count("\n")
                    start_line_offset = line_idx_at(stmt_start) + nl_before
                    current_fn = (fn_name, start_line_offset, depth)
                elif kind == "container":
                    container_depths.append(depth)
                    stmt_start = pos + 1
                elif kind == "init_brace":
                    init_brace_depths.append(depth)
                else:
                    stmt_start = pos + 1
            elif tok == "}":
                if current_fn is not None and depth == current_fn[2]:
                    end_line_offset = line_idx_at(pos)
                    length = end_line_offset - current_fn[1] + 1
                    if length > max_lines:
                        raw_hits.append((current_fn[0], current_fn[1], length))
                    current_fn = None
                    stmt_start = pos + 1
                elif init_brace_depths and depth == init_brace_depths[-1]:
                    init_brace_depths.pop()
                elif container_depths and depth == container_depths[-1]:
                    container_depths.pop()
                    stmt_start = pos + 1
                else:
                    stmt_start = pos + 1
                depth -= 1
            else:
                stripped_pp = tok.lstrip()[1:].lstrip()
                if stripped_pp:
                    kw = stripped_pp.split(None, 1)[0]
                    if kw in {"if", "ifdef", "ifndef"}:
                        pp_stack.append((depth, list(container_depths), current_fn, list(init_brace_depths)))
                    elif kw in {"elif", "elseif", "else"}:
                        if pp_stack:
                            depth, cd, current_fn, ibd = pp_stack[-1]
                            container_depths = list(cd)
                            init_brace_depths = list(ibd)
                    elif kw == "endif":
                        if pp_stack:
                            pp_stack.pop()

    raw_hits.sort(key=lambda item: item[1])
    counts = Counter(name for name, _, _ in raw_hits)
    seen: Counter[str] = Counter()
    keyed: list[tuple[str, int]] = []
    for name, _, length in raw_hits:
        if counts[name] > 1:
            seen[name] += 1
            keyed.append((f"{name}#{seen[name]}", length))
        else:
            keyed.append((name, length))
    return keyed


def _scan_worker(args: tuple[Path, int, list[str]]) -> list[tuple[str, int, list[tuple[str, int]]]]:
    root, max_function_lines, rel_paths = args
    out: list[tuple[str, int, list[tuple[str, int]]]] = []
    for rel_path in rel_paths:
        text = (root / rel_path).read_text(encoding="utf-8", errors="replace")
        lines = len(text.splitlines())
        fns = scan_oversized_functions_in_text(rel_path, text, max_lines=max_function_lines)
        out.append((rel_path, lines, fns))
    return out


def scan_repository(
    root: Path = ROOT,
    max_file_lines: int = MAX_FILE_LINES,
    max_function_lines: int = MAX_FUNCTION_LINES,
) -> tuple[dict[str, int], dict[str, dict[str, int]]]:
    del max_file_lines
    prod_files = [rel for rel in iter_repo_files(root) if is_first_party_production_source(rel)]
    file_lines: dict[str, int] = {}
    oversized_functions: dict[str, dict[str, int]] = {}

    workers = min(4, os.cpu_count() or 1)
    rows: list[tuple[str, int, list[tuple[str, int]]]] = []
    used_pool = False
    if sys.platform != "win32" and len(prod_files) >= 128 and workers >= 2:
        try:
            chunks = [prod_files[i::workers] for i in range(workers)]
            ctx = mp.get_context("fork")
            with ctx.Pool(workers) as pool:
                for part in pool.map(_scan_worker, [(root, max_function_lines, chunk) for chunk in chunks]):
                    rows.extend(part)
            used_pool = True
        except (OSError, PermissionError, RuntimeError):
            rows.clear()
            used_pool = False

    if not used_pool:
        rows = _scan_worker((root, max_function_lines, prod_files))

    for rel_path, lines, fns in rows:
        file_lines[rel_path] = lines
        if fns:
            oversized_functions[rel_path] = {name: length for name, length in fns}
    return file_lines, oversized_functions


def build_ratchet_data(root: Path = ROOT) -> dict:
    file_lines, oversized_functions = scan_repository(root)
    oversized_files = {
        path: lines
        for path, lines in sorted(file_lines.items())
        if lines > MAX_FILE_LINES
    }
    return {
        "schema_version": 1,
        "max_file_lines": MAX_FILE_LINES,
        "max_function_lines": MAX_FUNCTION_LINES,
        "shrink_step_file_lines": SHRINK_STEP_FILE_LINES,
        "shrink_step_function_lines": SHRINK_STEP_FUNCTION_LINES,
        "oversized_files": oversized_files,
        "oversized_functions": dict(sorted(oversized_functions.items())),
    }


def validate_source_size_ratchet(root: Path = ROOT, ratchet_path: Path = RATCHET_PATH) -> list[str]:
    ratchet = json.loads(ratchet_path.read_text(encoding="utf-8"))
    max_file = int(ratchet.get("max_file_lines", MAX_FILE_LINES))
    max_fn = int(ratchet.get("max_function_lines", MAX_FUNCTION_LINES))
    shrink_file = int(ratchet.get("shrink_step_file_lines", SHRINK_STEP_FILE_LINES))
    shrink_fn = int(ratchet.get("shrink_step_function_lines", SHRINK_STEP_FUNCTION_LINES))

    oversized_files_cap: dict[str, int] = ratchet.get("oversized_files", {})
    oversized_fns_cap: dict[str, dict[str, int]] = ratchet.get("oversized_functions", {})

    file_lines, current_oversized_fns = scan_repository(
        root,
        max_file_lines=max_file,
        max_function_lines=max_fn,
    )
    errors: list[str] = []

    for rel_path, lines in sorted(file_lines.items()):
        if rel_path in oversized_files_cap:
            watermark = int(oversized_files_cap[rel_path])
            if lines <= max_file:
                errors.append(
                    f"stale oversized_files entry: remove {rel_path} now <= {max_file} lines ({lines})"
                )
            elif lines > watermark:
                errors.append(
                    f"{rel_path}: {lines} lines exceeds oversized_files watermark {watermark}"
                )
            elif watermark - lines >= shrink_file:
                errors.append(
                    f"{rel_path}: file shrunk by >= {shrink_file} lines ({watermark} -> {lines}); "
                    f"lower watermark in source-size-ratchet.json"
                )
        elif lines > max_file:
            errors.append(
                f"{rel_path}: {lines} lines exceeds {max_file}-line limit and is not baselined in source-size-ratchet.json"
            )

    for rel_path in sorted(oversized_files_cap):
        if rel_path not in file_lines:
            errors.append(f"stale oversized_files entry: {rel_path} no longer exists as production source")

    for rel_path, fn_map in sorted(current_oversized_fns.items()):
        cap_map = oversized_fns_cap.get(rel_path)
        if cap_map is None:
            for fn_name, length in fn_map.items():
                errors.append(
                    f"{rel_path}::{fn_name}: {length} lines exceeds {max_fn}-line limit and is not baselined"
                )
            continue
        for fn_name, length in fn_map.items():
            if fn_name not in cap_map:
                errors.append(
                    f"{rel_path}::{fn_name}: {length} lines exceeds {max_fn}-line limit and is not baselined"
                )
            else:
                watermark = int(cap_map[fn_name])
                if length > watermark:
                    errors.append(
                        f"{rel_path}::{fn_name}: {length} lines exceeds watermark {watermark}"
                    )
                elif watermark - length >= shrink_fn:
                    errors.append(
                        f"{rel_path}::{fn_name}: shrunk by >= {shrink_fn} lines ({watermark} -> {length}); "
                        f"lower watermark in source-size-ratchet.json"
                    )

    for rel_path, cap_map in sorted(oversized_fns_cap.items()):
        if not cap_map:
            errors.append(f"stale oversized_functions entry: remove empty map for {rel_path}")
            continue
        cur_map = current_oversized_fns.get(rel_path, {})
        for fn_name in sorted(cap_map):
            if fn_name not in cur_map:
                errors.append(
                    f"stale oversized_functions entry: remove {rel_path}::{fn_name} now <= {max_fn} lines or removed"
                )

    return errors


class SourceSizeRatchetTests(unittest.TestCase):
    def test_production_source_file_and_function_size_ratchet(self) -> None:
        errors = validate_source_size_ratchet(ROOT, RATCHET_PATH)
        self.assertEqual(
            errors,
            [],
            "R-ROT-1 source size ratchet violations:\n" + "\n".join(errors),
        )

    def test_scanner_handles_language_edge_cases_and_monotonic_shrinking(self) -> None:
        cpp_sample = (
            "class Foo {\n"
            "public:\n"
            "    Foo(int a) : m_a{a}, m_b{0} {\n"
            + "        int x = 0;\n" * 155
            + "    }\n"
            "    Foo& operator=(const Foo& rhs) {\n"
            + "        return *this;\n" * 155
            + "    }\n"
            "};\n"
        )
        cpp_hits = scan_oversized_functions_in_text("lutools/src/core/foo.cpp", cpp_sample)
        self.assertEqual([name for name, _ in cpp_hits], ["Foo", "operator="])

        swift_sample = (
            "struct Panel: View {\n"
            "    var body: some View {\n"
            + "        Text(\"hi\")\n" * 165
            + "    }\n"
            "    @MainActor func render(cb: () -> Void = { }) {\n"
            + "        let y = 1\n" * 155
            + "    }\n"
            "}\n"
        )
        swift_hits = scan_oversized_functions_in_text("Shared/Panel.swift", swift_sample)
        self.assertEqual([name for name, _ in swift_hits], ["render"])

        kt_sample = (
            "@Composable\n"
            "fun Screen(onTap: () -> Unit = {}) {\n"
            + "    val x = 1\n" * 155
            + "}\n"
        )
        kt_hits = scan_oversized_functions_in_text("RawLabAndroid/app/src/main/java/Screen.kt", kt_sample)
        self.assertEqual([name for name, _ in kt_hits], ["Screen"])

        cs_where_sample = (
            "public sealed class Repo {\n"
            "    public static T Build<T>(T input) where T : class, new() {\n"
            + "        var x = input;\n" * 155
            + "        return x;\n"
            "    }\n"
            "}\n"
        )
        cs_hits = scan_oversized_functions_in_text("RawLabWindows/Core/Repo.cs", cs_where_sample)
        self.assertEqual([name for name, _ in cs_hits], ["Build"])

        cpp_trailing_struct_sample = (
            "struct Bar { int v; };\n"
            "auto makeBar(int a) -> struct Bar {\n"
            + "    int x = a;\n" * 155
            + "    return Bar{x};\n"
            "}\n"
        )
        cpp_trailing_hits = scan_oversized_functions_in_text("lutools/src/core/bar.cpp", cpp_trailing_struct_sample)
        self.assertEqual([name for name, _ in cpp_trailing_hits], ["makeBar"])

        with tempfile.TemporaryDirectory(prefix="rawlab-rrot1-") as tmp:
            root = Path(tmp)
            (root / "Shared").mkdir()
            (root / "Shared/Big.swift").write_text("func f() {\n" + "let a = 1\n" * 805 + "}\n", encoding="utf-8")
            ratchet = root / "source-size-ratchet.json"
            ratchet.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "max_file_lines": 800,
                        "max_function_lines": 150,
                        "shrink_step_file_lines": 100,
                        "shrink_step_function_lines": 50,
                        "oversized_files": {"Shared/Big.swift": 950},
                        "oversized_functions": {"Shared/Big.swift": {"f": 870}},
                    }
                ),
                encoding="utf-8",
            )
            errs = validate_source_size_ratchet(root, ratchet)
            self.assertTrue(any("lower watermark" in e for e in errs), errs)


if __name__ == "__main__":
    unittest.main()
