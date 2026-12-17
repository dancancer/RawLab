"""The d3d11_shader ceiling table must list exactly the D3D11 entry points lutools compiles at runtime (#900).

lutools/tests/d3d11_shader_tests.cpp bounds the cold FXC compile time and DXBC size of every entry in its
table. An entry point added to production code but not to the table would compile unbounded, which is how
0.17.0's 1339 s photo shader compile went unnoticed, so this contract compares the two sets of
(source name, entry point) pairs.

The production side is read from the source text, not from line numbers: every call of a compile sink
(compileD3D11Shader, D3DCompile) is resolved to string literals, following arguments that a wrapper
function or lambda forwards from its callers and entry names that come from a string array. A call this
reader cannot resolve fails the contract instead of being skipped, so a new call form has to be taught here.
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
    "lutools/src/gpu/d3d11_photo.cpp",
    "lutools/src/gpu/d3d11_denoise.cpp",
    "lutools/src/gpu/d3d11_hdr.cpp",
    "lutools/src/analog/gpu/d3d11_analog.cpp",
)
# Implements compileD3D11Shader on top of D3DCompile; its parameters are resolved at the callers above.
COMPILER_SOURCES = ("lutools/src/gpu/d3d11_shader_cache.h",)
# Compile sinks and the argument positions of their source name and entry point.
SINKS = {"compileD3D11Shader": (0, 2), "D3DCompile": (2, 5)}
SCANNED_TREES = ("lutools/src", "lutools/include")
SCANNED_SUFFIXES = {".c", ".cc", ".cpp", ".h", ".hpp", ".mm"}
MAX_FORWARDING_DEPTH = 4
_LOOKBACK = 400

_STRING = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
_NOT_FUNCTIONS = {"if", "for", "while", "switch", "catch", "sizeof", "decltype", "alignof", "static_assert"}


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

    def calls(self, name: str) -> list[tuple[int, list[str]]]:
        """Calls of `name`, skipping its declarations and definitions (`Type name(`)."""
        found = []
        for match in re.finditer(rf"\b{re.escape(name)}\s*\(", self.masked):
            before = re.search(r"([\w>*&]+)\s*$", self.tail(match.start()))
            if before and before.group(1) != "return":
                continue
            found.append((match.start(), self.split_args(match.end() - 1)))
        return found

    def enclosing_function(self, position: int) -> tuple[str, list[str]] | None:
        """Name and parameter names of the innermost function or named lambda around `position`."""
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
            if before.endswith("]"):
                lambda_open = self.closers.get(max(0, open_paren - _LOOKBACK) + len(before) - 1)
                named = re.search(r"\b(\w+)\s*=\s*$", self.tail(lambda_open)) if lambda_open is not None else None
                if not named:
                    raise UnresolvedCall(f"{self.path}: compile call inside an unnamed lambda")
                name = named.group(1)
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
            return name, params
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
        wrapper, params = function
        for values, expr in ((names, name_expr), (entries, entry_expr)):
            if values is None and expr not in params:
                raise UnresolvedCall(
                    f"{where}: {expr!r} is neither a string literal, a string array element nor a parameter "
                    f"of {wrapper}; teach {Path(__file__).name} this call form")
        callers = self.calls(wrapper)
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
        for sink, (name_index, entry_index) in SINKS.items():
            for position, args in self.calls(sink):
                if len(args) <= max(name_index, entry_index):
                    raise UnresolvedCall(f"{self.path} offset {position}: {sink} call has {len(args)} arguments")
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
        compile_call = re.compile(r"\b(D3DCompile|D3DCompile2|D3DCompileFromFile|compileD3D11Shader)\s*\(")
        callers = set()
        for tree in SCANNED_TREES:
            for path in sorted((ROOT / tree).rglob("*")):
                if path.suffix in SCANNED_SUFFIXES and path.is_file():
                    text = path.read_text(encoding="utf-8", errors="replace")
                    # 先粗筛再去注释：逐字符去注释很慢，只在可能命中的文件上做。
                    if compile_call.search(text) and compile_call.search(strip_comments(text)):
                        callers.add(path.relative_to(ROOT).as_posix())
        self.assertEqual(sorted(callers - set(COMPILER_SOURCES)), sorted(PRODUCTION_SOURCES))

    def test_contract_turns_red_on_a_new_call_site_or_a_dropped_row(self) -> None:
        texts = {path: read(path) for path in PRODUCTION_SOURCES}
        table_text = read(TEST_SOURCE)
        table = ceiling_table_entries(table_text)
        self.assertEqual(self.table_mismatch(production_entries(texts), table), [])

        photo = "lutools/src/gpu/d3d11_photo.cpp"
        for call, entry in (
            ('compileShaderEntry(newShader, "RawLab atmo shader", kD3DAtmoShader, "atmoNew");',
             ("RawLab atmo shader", "atmoNew")),
            ('const auto extra = compileD3D11Shader("RawLab new shader", source, "main", "cs_5_0", 0, checked);',
             ("RawLab new shader", "main")),
        ):
            with self.subTest(call=call):
                grown = dict(texts, **{photo: texts[photo] + "\n" + call + "\n"})
                self.assertEqual(self.table_mismatch(production_entries(grown), table),
                                 [f"compiled at runtime but missing from the ceiling table: {entry}"])

        row = re.search(r'\n *\{"KERNEL_FILM_FINISH",[^\n]*\n', table_text)
        self.assertIsNotNone(row)
        dropped = table_text[:row.start()] + "\n" + table_text[row.end():]
        self.assertEqual(self.table_mismatch(production_entries(texts), ceiling_table_entries(dropped)),
                         ["compiled at runtime but missing from the ceiling table: "
                          "('KERNEL_FILM_FINISH', 'main')"])

        # A call form the reader does not know fails the contract instead of being skipped.
        unknown = dict(texts, **{photo: texts[photo] + '\nconst auto x = compileD3D11Shader(nameFor(kind), s, "main", "cs_5_0", 0, checked);\n'})
        with self.assertRaisesRegex(UnresolvedCall, "teach|cannot resolve"):
            production_entries(unknown)


if __name__ == "__main__":
    unittest.main()
