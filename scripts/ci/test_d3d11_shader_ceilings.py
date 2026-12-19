"""The d3d11_shader ceiling table must list exactly the D3D11 entry points lutools compiles at runtime (#900).

lutools/tests/d3d11_shader_tests.cpp bounds the cold FXC compile time and DXBC size of every entry in its
table. An entry point added to production code but not to the table would compile unbounded, which is how
0.17.0's 1339 s photo shader compile went unnoticed, so this contract compares the two sets of
(source name, entry point) pairs.

The production side is read from the source text (comments removed), not from line numbers:

- Every occurrence of a D3D compiler name (any `D3DCompile*` token or `compileD3D11Shader`) in the four
  production files, string literals included, must be a direct call of a sink this reader knows
  (compileD3D11Shader, D3DCompile, D3DCompile2), explicit template arguments allowed. Anything else fails:
  a function pointer, GetProcAddress(lib, "D3DCompile"), D3DCompileFromFile or another D3DCompile* API.
- Each sink call is resolved to (source name, entry point) string literals. An argument may be a string
  literal, an element of a string array, or a parameter of the enclosing function or named lambda; then
  every call of that wrapper in the same file is resolved the same way. A wrapper name counts as defined only
  where its parameter list is followed by its body; every other occurrence is a call (member calls through
  `.` or `->`, calls after `&&` or `else` included) and must resolve, or the contract fails.
- Limits: wrappers are followed only inside the file that defines them, and only (source name, entry point)
  is compared, not the target profile, the compile flags or the Analog kernel macro.
"""

from __future__ import annotations

from collections import Counter
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
TEST_SOURCE = "lutools/tests/d3d11_shader_tests.cpp"
# lutools files that compile D3D11 shaders at runtime. RawLabWindows/Rendering/HDR/Native.cpp also compiles
# two small vs/ps entries; they stay out of the lutools test (it must not depend on RawLabWindows sources)
# and are covered by the hdr_display_shader_warp CTest.
PRODUCTION_SOURCES = (
    "lutools/src/backends/gpu/d3d11/d3d11_photo_context.cpp",
    "lutools/src/backends/gpu/d3d11/d3d11_denoise.cpp",
    "lutools/src/backends/gpu/d3d11/d3d11_hdr_context.cpp",
    "lutools/src/analog/gpu/d3d11_analog.cpp",
)
# Implements compileD3D11Shader on top of D3DCompile; its parameters are resolved at the callers above.
COMPILER_SOURCES = ("lutools/src/backends/gpu/d3d11/d3d11_shader_cache.h",)
# Compile sinks and the argument positions of their source name and entry point; D3DCompile2 takes the
# same leading arguments as D3DCompile.
SINKS = {"compileD3D11Shader": (0, 2), "D3DCompile": (2, 5), "D3DCompile2": (2, 5)}
# Any token naming a D3D compiler entry point, also inside a string such as GetProcAddress(lib, "D3DCompile").
SINK_TOKEN = re.compile(r"\b(?:D3DCompile\w*|compileD3D11Shader)\b")
SCANNED_TREES = ("lutools/src", "lutools/include")
SCANNED_SUFFIXES = {".c", ".cc", ".cpp", ".h", ".hpp", ".inl", ".mm"}
MAX_FORWARDING_DEPTH = 4
_LOOKBACK = 400

_STRING = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
_NOT_FUNCTIONS = {"if", "for", "while", "switch", "catch", "sizeof", "decltype", "alignof", "static_assert"}
# Optional explicit template arguments, then the opening parenthesis of a call or definition.
_CALL_OPEN = re.compile(r"(?:\s*<(?:[^<>;{}()]|<[^<>;{}()]*>)*>)?\s*\(")
# What may stand between a definition's parameter list and its body.
_QUALIFIER = re.compile(r"\s*(?:const\b|volatile\b|noexcept\b(?:\s*\([^()]*\))?|override\b|final\b|mutable\b|&&?"
                        r"|->\s*[\w:]+(?:\s*<[^{};]*?>)?[\s*&]*)")
_BODY = re.compile(r"\s*\{")
_LAMBDA_DEFINITION = re.compile(r"\s*=\s*\[")


class UnresolvedCall(Exception):
    pass


def strip_comments(text: str) -> str:
    """Blank out // and /* */ comments, keeping string and character literals and every offset."""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        raw = re.match(r'R"([^(\s]{0,16})\(', text[i:i + 20]) if c == "R" and (i == 0 or not text[i - 1].isalnum()) else None
        if raw:
            end = text.find(")" + raw.group(1) + '"', i)
            i = n if end < 0 else end + len(raw.group(1)) + 2
        elif c in "\"'":
            i += 1
            while i < n and text[i] != c:
                i += 2 if text[i] == "\\" else 1
            i += 1
        elif text.startswith("//", i):
            while i < n and text[i] != "\n":
                out[i] = " "
                i += 1
        elif text.startswith("/*", i):
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            for j in range(i, end):
                if out[j] != "\n":
                    out[j] = " "
            i = end
        else:
            i += 1
    return "".join(out)


def mask_strings(text: str) -> str:
    """Replace the inside of string and character literals with spaces so brackets in them do not count."""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        raw = re.match(r'R"([^(\s]{0,16})\(', text[i:i + 20]) if c == "R" and (i == 0 or not text[i - 1].isalnum()) else None
        if raw:
            start = i + len(raw.group(0))
            end = text.find(")" + raw.group(1) + '"', start)
            end = n if end < 0 else end
            for j in range(start, end):
                if out[j] != "\n":
                    out[j] = " "
            i = end + len(raw.group(1)) + 2
        elif c in "\"'":
            i += 1
            while i < n and text[i] != c:
                step = 2 if text[i] == "\\" else 1
                for j in range(i, min(i + step, n)):
                    out[j] = " "
                i += step
            i += 1
        else:
            i += 1
    return "".join(out)


class Source:
    def __init__(self, path: str, text: str) -> None:
        self.path = path
        self.text = strip_comments(text)
        self.masked = mask_strings(self.text)
        self.pairs: dict[int, int] = {}
        stack: list[int] = []
        for index, char in enumerate(self.masked):
            if char in "([{":
                stack.append(index)
            elif char in ")]}" and stack:
                self.pairs[stack.pop()] = index
        self.closers = {close: open_ for open_, close in self.pairs.items()}

    def tail(self, end: int) -> str:
        """The masked text just before `end`; end-anchored searches over the whole prefix are slow."""
        return self.masked[max(0, end - _LOOKBACK):end]

    def split_args(self, open_paren: int, angle_brackets: bool = False) -> list[str]:
        """Top-level comma-separated arguments of the bracket group opening at open_paren."""
        close = self.pairs.get(open_paren)
        if close is None:
            raise UnresolvedCall(f"{self.path}: unbalanced bracket at offset {open_paren}")
        args, start, depth, angle = [], open_paren + 1, 0, 0
        for index in range(open_paren + 1, close):
            char = self.masked[index]
            if char in "([{":
                depth += 1
            elif char in ")]}":
                depth -= 1
            elif angle_brackets and char == "<":
                angle += 1
            elif angle_brackets and char == ">" and angle:
                angle -= 1
            elif char == "," and depth == 0 and angle == 0:
                args.append(self.text[start:index].strip())
                start = index + 1
        tail = self.text[start:close].strip()
        if tail or args:
            args.append(tail)
        return args

    def is_definition(self, close_paren: int) -> bool:
        """Whether the parameter list closing at `close_paren` is followed, after qualifiers, by a body."""
        index = close_paren + 1
        while (qualifier := _QUALIFIER.match(self.masked, index)) and qualifier.end() > index:
            index = qualifier.end()
        return bool(_BODY.match(self.masked, index))

    def call_at(self, position: int, name: str) -> tuple[str, int] | None:
        """("definition" | "call", open paren) for the occurrence of `name` at `position`, None if not a call."""
        opening = _CALL_OPEN.match(self.masked, position + len(name))
        if not opening:
            return None
        open_paren = opening.end() - 1
        if open_paren not in self.pairs:
            raise UnresolvedCall(f"{self.path} offset {position}: unbalanced parenthesis after {name}")
        return ("definition" if self.is_definition(self.pairs[open_paren]) else "call"), open_paren

    def calls(self, name: str, scope: tuple[int, int] | None = None) -> list[tuple[int, list[str]]]:
        """Calls of the wrapper `name`. Every occurrence is classified; one that is neither its definition,
        its lambda definition nor a call (a function pointer, say) fails."""
        found = []
        for match in re.finditer(rf"\b{re.escape(name)}\b", self.masked):
            position = match.start()
            if scope and not scope[0] < position < scope[1]:
                continue
            use = self.call_at(position, name)
            if use is None:
                if _LAMBDA_DEFINITION.match(self.masked, match.end()):
                    continue
                raise UnresolvedCall(f"{self.path} offset {position}: {name} forwards a shader name or entry "
                                     "and is used without being called (function pointer?)")
            if use[0] == "call":
                found.append((position, self.split_args(use[1])))
        return found

    def enclosing_function(self, position: int) -> tuple[str, list[str], tuple[int, int] | None] | None:
        """Name, parameter names and call scope (None: the whole file) of the innermost function or named
        lambda around `position`. A lambda can only be called inside the block that defines it."""
        braces = sorted((open_ for open_, close in self.pairs.items()
                         if self.masked[open_] == "{" and open_ < position < close), reverse=True)
        for brace in braces:
            head = self.tail(brace).rstrip()
            while True:
                trimmed = re.sub(r"(\b(const|noexcept|override|final|mutable)|->\s*[\w:<>,\s*&]+?)\s*$", "", head).rstrip()
                if trimmed == head:
                    break
                head = trimmed
            if not head.endswith(")"):
                continue
            open_paren = self.closers.get(max(0, brace - _LOOKBACK) + len(head) - 1)
            if open_paren is None:
                continue
            before = self.tail(open_paren).rstrip()
            scope = None
            if before.endswith("]"):
                lambda_open = self.closers.get(max(0, open_paren - _LOOKBACK) + len(before) - 1)
                named = re.search(r"\b(\w+)\s*=\s*$", self.tail(lambda_open)) if lambda_open is not None else None
                if not named:
                    raise UnresolvedCall(f"{self.path}: compile call inside an unnamed lambda")
                name = named.group(1)
                outer = max((open_ for open_, close in self.pairs.items()
                             if self.masked[open_] == "{" and open_ < lambda_open < close), default=None)
                scope = (outer, self.pairs[outer]) if outer is not None else None
            else:
                word = re.search(r"(\w+)$", before)
                if not word or word.group(1) in _NOT_FUNCTIONS:
                    continue
                name = word.group(1)
            params = []
            for param in self.split_args(open_paren, angle_brackets=True):
                param = param.split("=", 1)[0].strip()
                ident = re.search(r"(\w+)\s*(\[[^\]]*\])?$", param)
                params.append(ident.group(1) if ident else "")
            return name, params, scope
        return None

    def literal_values(self, expr: str) -> list[str] | None:
        """String values of a literal, or of every element of a string array indexed by `expr`."""
        literal = _STRING.fullmatch(expr)
        if literal:
            return [literal.group(1)]
        indexed = re.fullmatch(r"(\w+)\s*\[[^\]]*\]", expr)
        if indexed:
            array = re.search(rf"\b{indexed.group(1)}\s*\[[^\]]*\]\s*=\s*\{{", self.masked)
            if array:
                close = self.pairs[array.end() - 1]
                values = [item.group(1) for item in _STRING.finditer(self.text[array.end():close])]
                if values:
                    return values
        return None

    def resolve(self, position: int, name_expr: str, entry_expr: str, depth: int = 0) -> list[tuple[str, str]]:
        names, entries = self.literal_values(name_expr), self.literal_values(entry_expr)
        if names is not None and entries is not None:
            return [(name, entry) for name in names for entry in entries]
        where = f"{self.path} offset {position}"
        if depth >= MAX_FORWARDING_DEPTH:
            raise UnresolvedCall(f"{where}: forwarding deeper than {MAX_FORWARDING_DEPTH} levels")
        function = self.enclosing_function(position)
        if function is None:
            raise UnresolvedCall(f"{where}: cannot resolve ({name_expr}, {entry_expr}) to string literals")
        wrapper, params, scope = function
        for values, expr in ((names, name_expr), (entries, entry_expr)):
            if values is None and expr not in params:
                raise UnresolvedCall(
                    f"{where}: {expr!r} is neither a string literal, a string array element nor a parameter "
                    f"of {wrapper}; teach {Path(__file__).name} this call form")
        callers = self.calls(wrapper, scope)
        if not callers:
            raise UnresolvedCall(f"{where}: {wrapper} forwards a shader name or entry but is never called")
        resolved = []
        for caller, args in callers:
            def argument(expr: str, values: list[str] | None) -> str:
                if values is not None:
                    return expr
                index = params.index(expr)
                if index >= len(args):
                    raise UnresolvedCall(f"{self.path} offset {caller}: {wrapper} call lacks argument {expr}")
                return args[index]
            resolved += self.resolve(caller, argument(name_expr, names), argument(entry_expr, entries), depth + 1)
        return resolved

    def compiled_entries(self) -> list[tuple[str, str]]:
        entries = []
        # self.text keeps string literals, so "D3DCompile" handed to GetProcAddress is found too.
        for token in SINK_TOKEN.finditer(self.text):
            sink, position = token.group(0), token.start()
            where = f"{self.path} offset {position}"
            if self.masked[position:token.end()] != sink:
                raise UnresolvedCall(f"{where}: {sink!r} inside a string literal; a compiler reached through "
                                     "GetProcAddress or a function pointer bypasses this contract")
            if sink not in SINKS:
                raise UnresolvedCall(f"{where}: {sink} is not a compile call this contract reads; "
                                     f"teach {Path(__file__).name} its source-name and entry arguments")
            use = self.call_at(position, sink)
            if use is None:
                raise UnresolvedCall(f"{where}: {sink} is used without being called (function pointer?)")
            if use[0] == "definition":
                raise UnresolvedCall(f"{where}: defines {sink}; only {', '.join(COMPILER_SOURCES)} may")
            args = self.split_args(use[1])
            name_index, entry_index = SINKS[sink]
            if len(args) <= max(name_index, entry_index):
                raise UnresolvedCall(f"{where}: {sink} call has {len(args)} arguments")
            entries += self.resolve(position, args[name_index], args[entry_index])
        return entries


def production_entries(texts: dict[str, str]) -> dict[str, list[tuple[str, str]]]:
    return {path: Source(path, text).compiled_entries() for path, text in texts.items()}


def ceiling_table_entries(text: str) -> list[tuple[str, str]]:
    source = Source(TEST_SOURCE, text)
    table = re.search(r"std::vector<ShaderCeiling>\s+\w+\s*=\s*\{", source.masked)
    if not table:
        raise UnresolvedCall(f"{TEST_SOURCE}: no std::vector<ShaderCeiling> table")
    rows, close = [], source.pairs[table.end() - 1]
    index = table.end()
    while index < close:
        if source.masked[index] == "{":
            args = source.split_args(index)
            name, entry = source.literal_values(args[0]), source.literal_values(args[2]) if len(args) > 2 else None
            if not name or not entry:
                raise UnresolvedCall(f"{TEST_SOURCE}: ceiling row {args[:3]} has no literal name and entry")
            rows.append((name[0], entry[0]))
            index = source.pairs[index]
        index += 1
    return rows


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


class D3D11ShaderCeilingTableTests(unittest.TestCase):
    def table_mismatch(self, production: dict[str, list[tuple[str, str]]], table: list[tuple[str, str]]) -> list[str]:
        errors = []
        for path, entries in production.items():
            if not entries:
                errors.append(f"{path} compiles no D3D11 entry point this contract can see")
        for label, counts in (("production", Counter(e for entries in production.values() for e in entries)),
                              ("ceiling table", Counter(table))):
            errors += [f"{label} lists {entry} {count} times" for entry, count in counts.items() if count > 1]
        compiled = {entry for entries in production.values() for entry in entries}
        errors += [f"compiled at runtime but missing from the ceiling table: {entry}"
                   for entry in sorted(compiled - set(table))]
        errors += [f"in the ceiling table but compiled nowhere in lutools: {entry}"
                   for entry in sorted(set(table) - compiled)]
        return errors

    def test_ceiling_table_lists_exactly_the_runtime_entry_points(self) -> None:
        production = production_entries({path: read(path) for path in PRODUCTION_SOURCES})
        table = ceiling_table_entries(read(TEST_SOURCE))
        self.assertEqual(self.table_mismatch(production, table), [])
        self.assertGreater(len(table), 0)

    def test_every_lutools_d3d11_compile_caller_is_compared(self) -> None:
        callers = set()
        for tree in SCANNED_TREES:
            for path in sorted((ROOT / tree).rglob("*")):
                if path.suffix in SCANNED_SUFFIXES and path.is_file():
                    text = path.read_text(encoding="utf-8", errors="replace")
                    # 任何位置的 D3DCompile* 记号都算（字符串里的也算，如 GetProcAddress 的参数），只有注释里的不算。
                    # 先粗筛再去注释：逐字符去注释很慢，只在可能命中的文件上做。
                    if SINK_TOKEN.search(text) and SINK_TOKEN.search(strip_comments(text)):
                        callers.add(path.relative_to(ROOT).as_posix())
        self.assertEqual(sorted(callers - set(COMPILER_SOURCES)), sorted(PRODUCTION_SOURCES))

    def test_contract_turns_red_on_a_new_call_site_or_a_dropped_row(self) -> None:
        texts = {path: read(path) for path in PRODUCTION_SOURCES}
        table_text = read(TEST_SOURCE)
        table = ceiling_table_entries(table_text)
        self.assertEqual(self.table_mismatch(production_entries(texts), table), [])

        photo, analog = "lutools/src/backends/gpu/d3d11/d3d11_photo_context.cpp", "lutools/src/analog/gpu/d3d11_analog.cpp"
        atmo = '"RawLab atmo shader", kD3DAtmoShader'
        for path, call, entries in (
            (photo, f'compileShaderEntry(device.Get(), newShader, {atmo}, "atmoNew");', [("RawLab atmo shader", "atmoNew")]),
            (photo, 'const auto extra = compileD3D11Shader("RawLab new shader", source, "main", "cs_5_0", 0, checked);',
             [("RawLab new shader", "main")]),
            # 以下写法曾被误当成「类型名 + 函数声明」或因模板参数漏掉。
            (photo, f'impl_->compileShaderEntry(device.Get(), newShader, {atmo}, "atmoArrow");', [("RawLab atmo shader", "atmoArrow")]),
            (photo, f'this->compileShaderEntry(device.Get(), newShader, {atmo}, "atmoThis");', [("RawLab atmo shader", "atmoThis")]),
            (photo, f'if (ready) {{}} else compileShaderEntry(device.Get(), newShader, {atmo}, "atmoElse");',
             [("RawLab atmo shader", "atmoElse")]),
            (analog, 'ok = ok && compileCS(dev, hlsl, "KERNEL_AND", andCs);', [("KERNEL_AND", "main")]),
            (analog, 'if (compileCS(dev, hlsl, "KERNEL_IF_A", aCs) && compileCS(dev, hlsl, "KERNEL_IF_B", bCs)) {}',
             [("KERNEL_IF_A", "main"), ("KERNEL_IF_B", "main")]),
            (photo, 'const auto typed = compileD3D11Shader<std::vector<uint8_t>>("RawLab template shader", source, '
                    '"main", "cs_5_0", 0, checked);', [("RawLab template shader", "main")]),
            (analog, 'D3DCompile2(src.data(), src.size(), "RawLab compile2", nullptr, nullptr, "main", "cs_5_0", '
                     '0, 0, 0, nullptr, 0, &code, &errors);', [("RawLab compile2", "main")]),
        ):
            with self.subTest(call=call):
                grown = dict(texts, **{path: texts[path] + "\n" + call + "\n"})
                self.assertEqual(self.table_mismatch(production_entries(grown), table),
                                 [f"compiled at runtime but missing from the ceiling table: {entry}" for entry in entries])

        row = re.search(r'\n *\{"KERNEL_FILM_FINISH",[^\n]*\n', table_text)
        self.assertIsNotNone(row)
        dropped = table_text[:row.start()] + "\n" + table_text[row.end():]
        self.assertEqual(self.table_mismatch(production_entries(texts), ceiling_table_entries(dropped)),
                         ["compiled at runtime but missing from the ceiling table: "
                          "('KERNEL_FILM_FINISH', 'main')"])

        # A call form the reader does not know fails the contract instead of being skipped.
        for path, code, reason in (
            (photo, 'const auto x = compileD3D11Shader(nameFor(kind), s, "main", "cs_5_0", 0, checked);',
             "teach|cannot resolve"),
            (analog, 'auto compile = reinterpret_cast<pD3DCompile>(GetProcAddress(lib, "D3DCompile"));',
             "inside a string literal"),
            (analog, 'D3DCompileFromFile(L"film.hlsl", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors);',
             "not a compile call this contract reads"),
            (photo, "auto compiler = &compileD3D11Shader;", "without being called"),
            (analog, "auto wrapper = &compileCS;", "without being called"),
        ):
            with self.subTest(code=code):
                with self.assertRaisesRegex(UnresolvedCall, reason):
                    production_entries(dict(texts, **{path: texts[path] + "\n" + code + "\n"}))


D3D11_PHOTO_SHADER = "lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h"
HDR_COMMON_SHADER = "lutools/src/backends/gpu/common/hdr_gpu_shader_common.h"
HDR_DIALECT_SHADERS = (
    "lutools/src/backends/gpu/d3d11/d3d11_hdr_shader.h",
    "lutools/src/backends/gpu/metal/metal_hdr_shader.h",
    "lutools/src/backends/gpu/gles/gles_hdr_shader.h",
)
_RAW_STRING_OPEN = re.compile(r'(?<![A-Za-z0-9_])R"([^()\\\s]{0,16})\(')


def _strip_shader_comments(shader_text: str) -> str:
    no_block = re.sub(r"/\*.*?\*/", "", shader_text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", "", no_block)


def _collect_raw_string_bodies(cpp_slice: str) -> str:
    pieces: list[str] = []
    pos = 0
    while True:
        match = _RAW_STRING_OPEN.search(cpp_slice, pos)
        if not match:
            break
        delim = match.group(1)
        body_start = match.end()
        end = cpp_slice.find(")" + delim + '"', body_start)
        if end < 0:
            raise AssertionError(f"Unterminated raw string literal with delimiter {delim!r}")
        pieces.append(cpp_slice[body_start:end])
        pos = end + len(delim) + 2
    return "\n".join(pieces)


def _extract_cpp_const_shader(cpp_text: str, const_name: str) -> str:
    source = Source(const_name, cpp_text)
    decl = re.search(rf"\b{re.escape(const_name)}\s*=", source.masked)
    if not decl:
        raise AssertionError(f"Missing shader constant {const_name!r}")
    depth = 0
    semi = -1
    for idx in range(decl.end(), len(source.masked)):
        ch = source.masked[idx]
        if ch in "([{":
            depth += 1
        elif ch in ")]}" and depth:
            depth -= 1
        elif ch == ";" and depth == 0:
            semi = idx
            break
    if semi < 0:
        raise AssertionError(f"Unterminated declaration for {const_name!r}")
    return _collect_raw_string_bodies(source.text[decl.end():semi])


def _extract_cpp_function_shader(cpp_text: str, func_name: str) -> str:
    source = Source(func_name, cpp_text)
    match = re.search(rf"\b{re.escape(func_name)}\s*\(\s*\)\s*\{{", source.masked)
    if not match:
        raise AssertionError(f"Missing shader function {func_name!r}")
    open_brace = match.end() - 1
    close_brace = source.pairs.get(open_brace)
    if close_brace is None:
        raise AssertionError(f"Unbalanced braces for {func_name!r}")
    return _collect_raw_string_bodies(source.text[open_brace + 1:close_brace])


def _extract_shader_function_body(shader_text: str, signature_pattern: str, label: str) -> str:
    clean = _strip_shader_comments(shader_text)
    matches = list(re.finditer(signature_pattern, clean))
    if len(matches) != 1:
        raise AssertionError(f"Expected 1 match for {label} ({signature_pattern}), got {len(matches)}")
    brace = clean.find("{", matches[0].end())
    if brace < 0:
        raise AssertionError(f"Missing opening brace for {label}")
    depth = 0
    for pos in range(brace, len(clean)):
        ch = clean[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return clean[brace + 1:pos]
    raise AssertionError(f"Unbalanced braces for {label}")


def check_d3d11_photo_shader_inlining(header_text: str) -> list[str]:
    """Verify kD3DPhotoShader keeps 1 evaluate(), 1 neutral3Gamut(), 1 lookup(), and 0 duplicate gamut sites."""
    errors: list[str] = []
    shader = _extract_cpp_const_shader(header_text, "kD3DPhotoShader")
    main_body = _extract_shader_function_body(shader, r"\bvoid\s+main\s*\(", "kD3DPhotoShader::main")
    eval_body = _extract_shader_function_body(shader, r"\bfloat3\s+evaluate\s*\(", "kD3DPhotoShader::evaluate")
    neutral3_body = _extract_shader_function_body(shader, r"\bfloat3\s+neutral3\s*\(", "kD3DPhotoShader::neutral3")
    neutral3_gamut_body = _extract_shader_function_body(
        shader, r"\bfloat3\s+neutral3Gamut\s*\(", "kD3DPhotoShader::neutral3Gamut"
    )

    eval_calls = len(re.findall(r"\bevaluate\s*\(", main_body))
    if eval_calls != 1:
        errors.append(f"kD3DPhotoShader main() must have 1 static evaluate() call site, got {eval_calls}")
    if not re.search(r"\[loop\]\s*for\s*\(", main_body):
        errors.append("kD3DPhotoShader main() must annotate its evaluate() tap loop with [loop]")

    eval_counts = {
        "neutral3Gamut": (len(re.findall(r"\bneutral3Gamut\s*\(", eval_body)), 1),
        "neutral3": (len(re.findall(r"\bneutral3\s*\(", eval_body)), 0),
        "gmCompressSceneForGamut": (len(re.findall(r"\bgmCompressSceneForGamut\s*\(", eval_body)), 0),
        "gmCompressSceneSrgb": (len(re.findall(r"\bgmCompressSceneSrgb\s*\(", eval_body)), 0),
        "lookup": (len(re.findall(r"\blookup\s*\(", eval_body)), 1),
        "dcpApplyLookPixelWithBaseForGamut": (
            len(re.findall(r"\bdcpApplyLookPixelWithBaseForGamut\s*\(", eval_body)),
            1,
        ),
        "dcpApplyLookPixelForGamut": (len(re.findall(r"\bdcpApplyLookPixelForGamut\s*\(", eval_body)), 0),
        "dcpApplyLookPixel": (len(re.findall(r"\bdcpApplyLookPixel\s*\(", eval_body)), 0),
    }
    for name, (actual, expected) in eval_counts.items():
        if actual != expected:
            errors.append(f"kD3DPhotoShader evaluate() {name}() call count={actual}, expected {expected}")

    eval_fors = len(re.findall(r"\bfor\s*\(", eval_body))
    eval_loop_fors = len(re.findall(r"\[loop\]\s*for\s*\(", eval_body))
    if eval_fors < 1 or eval_loop_fors != eval_fors:
        errors.append(
            f"kD3DPhotoShader evaluate() must annotate its unified step loop with [loop] "
            f"(for={eval_fors}, [loop] for={eval_loop_fors})"
        )

    if len(re.findall(r"\bneutral3Gamut\s*\(", neutral3_body)) != 1 or "gmCompressSceneSrgb(" in neutral3_body:
        errors.append(
            "kD3DPhotoShader neutral3() must delegate to neutral3Gamut(..., 0u) rather than gmCompressSceneSrgb()"
        )
    if (
        len(re.findall(r"\bgmCompressSceneForGamut\s*\(", neutral3_gamut_body)) != 1
        or "gmCompressSceneSrgb(" in neutral3_gamut_body
    ):
        errors.append("kD3DPhotoShader neutral3Gamut() must call gmCompressSceneForGamut() exactly once")

    return errors


def check_hdr_pchip_inlining(common_header_text: str, dialect_headers: dict[str, str]) -> list[str]:
    """Verify HDR PCHIP loops carry HDR_LOOP ([loop] in HLSL) and hdrEvaluatePchipExact has 1 call site."""
    errors: list[str] = []
    common_shader = _extract_cpp_function_shader(common_header_text, "hdrCommonMathShaderBody")
    clean_common = _strip_shader_comments(common_shader)

    exact_body = _extract_shader_function_body(
        common_shader, r"\bfloat\s+hdrEvaluatePchipExact\s*\(", "hdrEvaluatePchipExact"
    )
    pchip_body = _extract_shader_function_body(
        common_shader, r"\bfloat\s+hdrEvaluatePchip\s*\(", "hdrEvaluatePchip"
    )

    exact_fors = len(re.findall(r"\bfor\s*\(", exact_body))
    exact_loop_fors = len(re.findall(r"\bHDR_LOOP\s+for\s*\(", exact_body))
    if exact_fors < 1 or exact_loop_fors != exact_fors:
        errors.append(
            f"hdrEvaluatePchipExact() loops must all be annotated with HDR_LOOP "
            f"(for={exact_fors}, HDR_LOOP for={exact_loop_fors})"
        )

    pchip_calls = len(re.findall(r"\bhdrEvaluatePchipExact\s*\(", pchip_body))
    if pchip_calls != 1:
        errors.append(f"hdrEvaluatePchip() must have 1 static hdrEvaluatePchipExact() call site, got {pchip_calls}")

    pchip_fors = len(re.findall(r"\bfor\s*\(", pchip_body))
    pchip_loop_fors = len(re.findall(r"\bHDR_LOOP\s+for\s*\(", pchip_body))
    if pchip_fors < 1 or pchip_loop_fors != pchip_fors:
        errors.append(
            f"hdrEvaluatePchip() loops must all be annotated with HDR_LOOP "
            f"(for={pchip_fors}, HDR_LOOP for={pchip_loop_fors})"
        )

    total_exact_mentions = len(re.findall(r"\bhdrEvaluatePchipExact\s*\(", clean_common))
    if total_exact_mentions != 2:
        errors.append(
            f"hdrCommonMathShaderBody() must have 1 definition + 1 call site of hdrEvaluatePchipExact(), "
            f"got {total_exact_mentions} total occurrences"
        )

    d3d11_text = dialect_headers["lutools/src/backends/gpu/d3d11/d3d11_hdr_shader.h"]
    for fn_name in ("d3d11HdrShaderSource", "d3d11HdrDisplaySurfaceShaderSource"):
        hlsl = _extract_cpp_function_shader(d3d11_text, fn_name)
        if not re.search(r"^\s*#define\s+HDR_LOOP\s+\[loop\]\s*$", hlsl, re.MULTILINE):
            errors.append(f"d3d11_hdr_shader.h {fn_name}() must define `#define HDR_LOOP [loop]`")

    for path, fn_name in (
        ("lutools/src/backends/gpu/metal/metal_hdr_shader.h", "metalHdrShaderSource"),
        ("lutools/src/backends/gpu/gles/gles_hdr_shader.h", "glesHdrPreamble"),
    ):
        shader = _extract_cpp_function_shader(dialect_headers[path], fn_name)
        if not re.search(r"^\s*#define\s+HDR_LOOP\s*$", shader, re.MULTILINE):
            errors.append(f"{path} {fn_name}() must define empty `#define HDR_LOOP` for non-HLSL compilation")

    return errors


class D3D11ShaderInliningCallSiteTests(unittest.TestCase):
    """Static call-site and [loop] regression guards for #915 (D3D11 photo shader + shared HDR PCHIP)."""

    def test_d3d11_photo_shader_has_single_evaluate_and_gamut_call_sites(self) -> None:
        self.assertEqual(check_d3d11_photo_shader_inlining(read(D3D11_PHOTO_SHADER)), [])

    def test_hdr_pchip_uses_hdr_loop_and_single_exact_call_site(self) -> None:
        dialects = {path: read(path) for path in HDR_DIALECT_SHADERS}
        self.assertEqual(check_hdr_pchip_inlining(read(HDR_COMMON_SHADER), dialects), [])

    def test_inlining_guards_turn_red_on_regressions(self) -> None:
        photo = read(D3D11_PHOTO_SHADER)
        self.assertEqual(check_d3d11_photo_shader_inlining(photo), [])

        for label, mutated, fragment in (
            (
                "duplicate neutral3Gamut in evaluate",
                photo.replace(
                    "else look = nOut;",
                    "else look = neutral3Gamut(nIn, sceneCompress, nGamut);",
                    1,
                ),
                "neutral3Gamut() call count=2",
            ),
            (
                "dcpApplyLookPixelForGamut regression",
                photo.replace("dcpApplyLookPixelWithBaseForGamut(", "dcpApplyLookPixelForGamut(", 1),
                "dcpApplyLookPixelForGamut() call count=1",
            ),
            (
                "missing [loop] in evaluate",
                photo.replace("[loop] for (uint step = 0u;", "for (uint step = 0u;", 1),
                "annotate its unified step loop with [loop]",
            ),
            (
                "neutral3 bypassing neutral3Gamut",
                photo.replace(
                    "return neutral3Gamut(v, comp, 0u);",
                    "float3 c = comp ? gmCompressSceneSrgb(v) : v; return float3(neutral(c.r), neutral(c.g), neutral(c.b));",
                    1,
                ),
                "neutral3() must delegate",
            ),
            (
                "duplicate evaluate in main",
                photo.replace(
                    "pixel=evalFour ? lerp(lerp(c0,c1,t.x),lerp(c2,c3,t.x),t.y) : c0;",
                    "pixel=evalFour ? lerp(lerp(c0,c1,t.x),lerp(c2,c3,t.x),t.y) : evaluate(0, xy, dimensions.xy);",
                    1,
                ),
                "1 static evaluate() call site, got 2",
            ),
        ):
            with self.subTest(case=label):
                errs = check_d3d11_photo_shader_inlining(mutated)
                self.assertTrue(any(fragment in e for e in errs), f"Expected {fragment!r} in {errs}")

        common = read(HDR_COMMON_SHADER)
        dialects = {path: read(path) for path in HDR_DIALECT_SHADERS}
        self.assertEqual(check_hdr_pchip_inlining(common, dialects), [])

        for label, mutated_common, mutated_dialects, fragment in (
            (
                "missing HDR_LOOP in hdrEvaluatePchipExact",
                common.replace("HDR_LOOP\n    for (uint i = 0u; i < 32u; ++i)", "for (uint i = 0u; i < 32u; ++i)", 1),
                dialects,
                "hdrEvaluatePchipExact() loops must all be annotated with HDR_LOOP",
            ),
            (
                "duplicate hdrEvaluatePchipExact in hdrEvaluatePchip",
                common.replace(
                    "else hi = sv;",
                    "else hi = hdrEvaluatePchipExact(baseOffset, segCount, xHi HDR_CURVE_CTX_ARG);",
                    1,
                ),
                dialects,
                "1 static hdrEvaluatePchipExact() call site, got 2",
            ),
            (
                "missing HDR_LOOP in hdrEvaluatePchip",
                common.replace("HDR_LOOP\n    for (uint s = 0u; s < evalCount; ++s)", "for (uint s = 0u; s < evalCount; ++s)", 1),
                dialects,
                "hdrEvaluatePchip() loops must all be annotated with HDR_LOOP",
            ),
            (
                "missing D3D11 HDR_LOOP macro",
                common,
                dict(
                    dialects,
                    **{
                        "lutools/src/backends/gpu/d3d11/d3d11_hdr_shader.h": dialects["lutools/src/backends/gpu/d3d11/d3d11_hdr_shader.h"].replace(
                            "#define HDR_LOOP [loop]", "", 1
                        )
                    },
                ),
                "d3d11HdrShaderSource() must define `#define HDR_LOOP [loop]`",
            ),
        ):
            with self.subTest(case=label):
                errs = check_hdr_pchip_inlining(mutated_common, mutated_dialects)
                self.assertTrue(any(fragment in e for e in errs), f"Expected {fragment!r} in {errs}")


if __name__ == "__main__":
    unittest.main()
