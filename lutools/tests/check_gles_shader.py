#!/usr/bin/env python3
"""Compile every GLES program offline (no GPU or Android runtime) and cap its optimised SPIR-V size.

Header-assembled programs come from gles_shader_source.cpp; programs kept as string literals in the
GLES .cpp files are read from those files. Each program must stay under its ceiling after
`spirv-opt -O`, which catches one-main-for-many-stages inlining blow-ups such as the 0.17.0 D3D11
photo shader (#900) and the pre-#904 single-main GLES chroma program (197,104 B).

An inventory of lutools/src (every program-compiling call site, every glShaderSource helper and every
`#version ... es` source) must map one-to-one onto the checked programs, so a new GLES program cannot
skip the compile check or the ceiling while this test stays green.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

# One ceiling table, in bytes of `spirv-opt -O` output. The default applies to every program not
# listed; it sits above the largest current program other than photo_compute (photo_local_masks,
# ~82.5 KB) and well below the pre-#904 chroma program. photo_compute keeps the ceiling it got in
# 0.17.1. Raise an entry only together with a cold-compile check on an Adreno/Mali device.
DEFAULT_MAX_OPT_BYTES = 96 * 1024
MAX_OPT_BYTES = {
    'photo_compute': 256 * 1024,
}

# Programs whose whole source is a string-literal constant in a GLES .cpp file: name -> (file, constant, stage).
CPP_LITERAL_PROGRAMS = {
    'analog_upload': ('src/backends/gpu/gles/gles_photo_context.cpp', 'kAnalogUploadShader', 'comp'),
    'analog_readback': ('src/backends/gpu/gles/gles_photo_context.cpp', 'kAnalogReadbackShader', 'comp'),
    'photo_surface_store': ('src/backends/gpu/gles/gles_photo_surface.cpp', 'kSdrSurfaceStoreShader', 'comp'),
    'photo_surface_stats': ('src/backends/gpu/gles/gles_photo_surface.cpp', 'kSdrSurfaceStatsShader', 'comp'),
    'photo_surface_blit_vert': ('src/backends/gpu/gles/gles_photo_surface.cpp', 'kSdrBlitVertShader', 'vert'),
    'photo_surface_blit_frag': ('src/backends/gpu/gles/gles_photo_surface.cpp', 'kSdrBlitFragShader', 'frag'),
    'hdr_surface_store8': ('src/backends/gpu/gles/gles_hdr_surface.cpp', 'kHdrSurfaceStore8Shader', 'comp'),
    'hdr_surface_store16f': ('src/backends/gpu/gles/gles_hdr_surface.cpp', 'kHdrSurfaceStore16fShader', 'comp'),
    'hdr_surface_blit_vert': ('src/backends/gpu/gles/gles_hdr_surface.cpp', 'kHdrBlitVertShader', 'vert'),
    'hdr_surface_blit_frag': ('src/backends/gpu/gles/gles_hdr_surface.cpp', 'kHdrBlitFragShader', 'frag'),
    'lut3d': ('src/backends/gpu/gles/gles_lut.cpp', 'kComputeShaderSource', 'comp'),
}

# Filter programs: <prefix constant in the .cpp> + exported filter body + main() literal in the .cpp.
FILTER_PROGRAMS = {
    'photo_filter': ('src/backends/gpu/gles/gles_photo_context.cpp', 'kGlesFilterPrefix'),
    'denoise': ('src/backends/gpu/gles/gles_denoise.cpp', 'prefix'),
}

# Every function in lutools/src that turns GLSL into a GL program: name -> (label argument index or None,
# source argument indices). A call's label (string literal, or an indexed array of string literals) or,
# without a label, its source constants must name checked programs, and its source argument must be the
# expression the checked program was built from.
COMPILE_FUNCTIONS = {
    'makeProgram': (0, (1,)),
    'compileProgram': (0, (1,)),
    'compileAndLinkComputeProgramCached': (0, (1,)),
    'compileComputeProgram': (None, (0,)),
    'makeGraphicsProgram': (None, (0, 1)),
    'compileHdrGraphicsProgram': (None, (0, 1)),
}
# The only functions allowed to hand GLSL text to the driver (glShaderSource / glCreateShaderProgramv); any
# other such call is a compile path this script would miss.
SHADER_SOURCE_HELPERS = {
    'src/analog/gpu/gles_analog.cpp': 'compileComputeProgram',
    'src/backends/gpu/gles/gles_hdr_surface.cpp': 'compileHdrGraphicsProgram',
    'src/backends/gpu/gles/gles_photo_surface.cpp': 'makeGraphicsProgram',
    'src/backends/gpu/gles/gles_program_cache.h': 'compileAndLinkComputeProgramCached',
}
# Reviewed call sites whose label or source is a variable; each must match exactly once,
# keyed `file: function(label, source)`.
VARIABLE_CALLS = {
    'src/backends/gpu/gles/gles_photo_context.cpp: compileAndLinkComputeProgramCached(label, sourceText.c_str())':
        'body of makeProgram(), whose call sites are inventoried',
    'src/backends/gpu/gles/gles_hdr_context.cpp: compileAndLinkComputeProgramCached(label, src.c_str())':
        'body of compileProgram(), whose call sites are inventoried',
    'src/backends/gpu/gles/gles_photo_context.cpp: makeProgram("photo_filter", source)':
        'source is the kGlesFilterPrefix assembly that FILTER_PROGRAMS checks',
    'src/backends/gpu/gles/gles_denoise.cpp: compileAndLinkComputeProgramCached("denoise", source.c_str())':
        'source is the prefix assembly that FILTER_PROGRAMS checks',
    'src/backends/gpu/gles/gles_denoise.cpp: compileAndLinkComputeProgramCached(kProgramNames[k], src.c_str())':
        'src is glesEawShaderSource(kernel k); the exporter writes every GlesEawKernel',
}
# `#version ... es` preambles that several programs share instead of being one program's source;
# each must match exactly once.
SHARED_PREAMBLES = {
    'src/analog/gpu/gles_analog_shaders.h: kGlesAnalogCommonPrefix': 'every analog_* kernel',
    'src/backends/gpu/gles/gles_eaw_shader.h: kCommon': 'every eaw_* kernel (glesEawShaderSource)',
    'src/backends/gpu/gles/gles_hdr_shader.h: glesHdrPreamble()': 'every hdr_* compute program',
    'src/backends/gpu/gles/gles_photo_shader.h: kChromaPrelude': 'every photo_chroma_* stage (photoChromaStageShader)',
}
SOURCE_SUFFIXES = {'.c', '.cc', '.cpp', '.h', '.hpp', '.inl', '.m', '.mm'}
STRING_LITERAL = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
_NON_FUNCTION_KEYWORDS = frozenset({'if', 'for', 'while', 'switch', 'catch'})
# Owner patterns anchored right before the `#version` string literal (after stripping C/C++ comments):
# constants/variables yield `name`, functions yield `name()` to match `expression_key()`.
VERSION_OWNERS = (
    (re.compile(r'\b(\w+)\s*(?:\[[^\]]*\])?\s*=\s*(?:std::string(?:_view)?\s*\(\s*)?\Z'), ''),
    (re.compile(r'\b(\w+)\s*\([^()]*\)\s*(?:(?:const|noexcept)\s*)*\{\s*return\s+(?:std::string(?:_view)?\s*\(\s*)?\Z'),
     '()'),
)
_CPP_TOKEN = re.compile(
    r'(?P<line_comment>//(?:\\(?:\r?\n)|[^\n])*)'
    r'|(?P<block_comment>/\*[\s\S]*?(?:\*/|\Z))'
    r'|(?P<raw_string>(?<![A-Za-z0-9_])(?:u8|u|U|L)?R"(?P<delim>[^()\\\s]{0,16})\((?P<raw_body>[\s\S]*?)(?:\)(?P=delim)"|\Z))'
    r'|(?P<string>(?:(?<![A-Za-z0-9_])(?:u8|u|U|L))?"(?P<str_body>(?:[^"\\\n]|\\(?:\r\n|[\s\S]))*)(?:"|(?=\n)|\Z))'
    r'|(?P<char>(?<![A-Za-z0-9_])(?:u8|u|U|L)?\'(?:[^\'\\\n]|\\(?:\r\n|[\s\S]))*(?:\'|(?=\n)|\Z))',
)
_CPP_ESCAPES = {'n': '\n', 'r': '\r', 't': '\t', '\\': '\\', '"': '"', "'": "'"}
_VERSION_DIRECTIVE_START = re.compile(
    r'[ \t\r\n]*#version[ \t]+\d+[ \t]+es[ \t]*(?:/\*.*?\*/[ \t]*)*(?://[^\n]*)?\r?\n'
)
_VERSION_DIRECTIVE_INLINE = re.compile(r'#version\s+\d+\s+es\b')
_INVENTORY_HINT = re.compile(
    r'\b(?:' + '|'.join(COMPILE_FUNCTIONS) + r'|glShaderSource|glCreateShaderProgramv)\b|#version'
)


def strip_glsl_comments(source: str) -> str:
    source = re.sub(r'/\*.*?\*/', '', source, flags=re.DOTALL)
    return re.sub(r'//.*', '', source)


def extract_function_body(source: str, signature_prefix: str) -> str:
    idx = source.find(signature_prefix)
    if idx < 0:
        raise AssertionError(f'Missing function signature {signature_prefix!r} in photo_compute')
    brace = source.find('{', idx)
    if brace < 0:
        raise AssertionError(f'Missing opening brace for {signature_prefix!r} in photo_compute')
    depth = 0
    for pos in range(brace, len(source)):
        ch = source[pos]
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                return strip_glsl_comments(source[brace + 1:pos])
    raise AssertionError(f'Unbalanced braces for {signature_prefix!r} in photo_compute')


def parse_cpp_string(text: str, pos: int, label: str) -> str:
    """Concatenate the adjacent C++ string literals (raw or escaped) that start at text[pos]."""
    pieces = []
    while True:
        while pos < len(text) and text[pos].isspace():
            pos += 1
        if text.startswith('R"', pos):
            open_paren = text.index('(', pos)
            delimiter = text[pos + 2:open_paren]
            close = text.index(')' + delimiter + '"', open_paren)
            pieces.append(text[open_paren + 1:close])
            pos = close + len(delimiter) + 2
        elif text.startswith('"', pos):
            match = STRING_LITERAL.match(text, pos)
            if not match:
                raise AssertionError(f'Unterminated string literal for {label}')
            pieces.append(re.sub(r'\\(.)', lambda m: {'n': '\n', 't': '\t'}.get(m.group(1), m.group(1)),
                                 match.group(1)))
            pos = match.end()
        elif pieces:
            return ''.join(pieces)
        else:
            raise AssertionError(f'Expected a string literal for {label}')


def cpp_string_constant(root: Path, relative: str, constant: str) -> str:
    text = (root / relative).read_text(encoding='utf-8')
    match = re.search(r'\bconst char\*\s+' + re.escape(constant) + r'\s*=', text)
    if not match:
        raise AssertionError(f'Missing `const char* {constant} =` in {relative}')
    source = parse_cpp_string(text, match.end(), f'{relative}:{constant}')
    if not source.startswith('#version 310 es'):
        raise AssertionError(f'{relative}:{constant} does not start with #version 310 es')
    return source


def filter_program(root: Path, relative: str, prefix_constant: str, body: str) -> str:
    text = (root / relative).read_text(encoding='utf-8')
    pattern = (r'std::string\(' + re.escape(prefix_constant) +
               r'\)\s*\+\s*kFilmOpticsSharedShaderBody\s*\+\s*filterShaderBody\(\)\s*\+')
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise AssertionError(f'Expected one filter program assembly from {prefix_constant} in {relative}, '
                             f'found {len(matches)}')
    main = parse_cpp_string(text, matches[0].end(), f'{relative}:filter main()')
    return cpp_string_constant(root, relative, prefix_constant) + body + main


def check_photo_compute_inlining(source_text: str) -> None:
    main_body = extract_function_body(source_text, 'void main()')
    eval_body = extract_function_body(source_text, 'vec3 evaluate(')
    neutral3_body = extract_function_body(source_text, 'vec3 neutral3(')
    eval_calls = len(re.findall(r'\bevaluate\s*\(', main_body))
    if eval_calls != 1:
        raise AssertionError(
            f'kPhotoComputeShader main() must have 1 static evaluate() call site, got {eval_calls}'
        )
    neutral_gamut_calls = len(re.findall(r'\bneutral3Gamut\s*\(', eval_body))
    neutral_srgb_calls = len(re.findall(r'\bneutral3\s*\(', eval_body))
    lookup_calls = len(re.findall(r'\blookup\s*\(', eval_body))
    if neutral_gamut_calls != 1 or neutral_srgb_calls != 0 or lookup_calls != 1:
        raise AssertionError(
            'kPhotoComputeShader evaluate() inlining regression: '
            f'neutral3Gamut={neutral_gamut_calls}, neutral3={neutral_srgb_calls}, lookup={lookup_calls}'
        )
    if 'gmCompressSceneSrgb(' in neutral3_body or 'neutral3Gamut(' not in neutral3_body:
        raise AssertionError(
            'kPhotoComputeShader neutral3() must delegate to neutral3Gamut(..., 0u) rather than gmCompressSceneSrgb()'
        )


def add_program(programs: dict, name: str, source: str, stage: str, origin) -> None:
    if name in programs:
        raise AssertionError(f'Duplicate GLES program name {name!r}')
    programs[name] = (source, stage, origin)


def expression_key(expression: str) -> str:
    """Whitespace-free source expression without `.c_str()` and call arguments: `f(stage)` -> `f()`."""
    key = re.sub(r'\.c_str\(\)$', '', re.sub(r'\s+', '', expression))
    return re.sub(r'\(.*\)$', '()', key)


def _blank_preserving_newlines(segment: str) -> str:
    return '\n'.join(' ' * len(line) for line in segment.split('\n'))


def _decode_cpp_escaped(body: str) -> str:
    if '\\' not in body:
        return body
    return re.sub(
        r'\\(\r?\n|.)',
        lambda m: '' if m.group(1).endswith('\n') else _CPP_ESCAPES.get(m.group(1), m.group(1)),
        body,
    )


def scan_cpp(text: str) -> tuple:
    """Return `(no_comments, masked, string_literals)` with identical offsets and line numbers.

    - `no_comments`: C/C++ `//` and `/* ... */` comments replaced with spaces (preserving newlines).
    - `masked`: comments, string literals (ordinary and raw), and char literals replaced with spaces
      (preserving newlines).
    - `string_literals`: `(start, end, decoded_text)` for each adjacent-concatenated C++ string literal.
    """
    no_comments_parts = []
    masked_parts = []
    string_literals = []
    cursor = 0
    between_strings_blank = False
    for match in _CPP_TOKEN.finditer(text):
        start, end = match.span()
        gap = text[cursor:start]
        if gap:
            no_comments_parts.append(gap)
            masked_parts.append(gap)
            if gap.strip():
                between_strings_blank = False
        token = match.group(0)
        kind = match.lastgroup
        if kind in ('line_comment', 'block_comment'):
            blank = _blank_preserving_newlines(token)
            no_comments_parts.append(blank)
            masked_parts.append(blank)
        elif kind in ('raw_string', 'string'):
            no_comments_parts.append(token)
            masked_parts.append(_blank_preserving_newlines(token))
            decoded = (match.group('raw_body') if kind == 'raw_string'
                       else _decode_cpp_escaped(match.group('str_body')))
            if string_literals and between_strings_blank:
                string_literals[-1][1] = end
                string_literals[-1][2].append(decoded)
            else:
                string_literals.append([start, end, [decoded]])
            between_strings_blank = True
        else:  # char literal
            no_comments_parts.append(token)
            masked_parts.append(_blank_preserving_newlines(token))
            between_strings_blank = False
        cursor = end
    tail = text[cursor:]
    if tail:
        no_comments_parts.append(tail)
        masked_parts.append(tail)
    merged_literals = [(start, end, ''.join(pieces)) for start, end, pieces in string_literals]
    return ''.join(no_comments_parts), ''.join(masked_parts), merged_literals


def version_owner(before: str):
    """Name of the constant (`kFoo`) or function (`foo()`) that owns the `#version` literal after `before`."""
    for pattern, suffix in VERSION_OWNERS:
        found = pattern.search(before)
        if found:
            name = found.group(1)
            if suffix and name in _NON_FUNCTION_KEYWORDS:
                continue
            return name + suffix
    return None


def call_arguments(no_comments: str, masked: str, pos: int, where: str) -> list:
    """Top-level arguments, whitespace-collapsed, of the call whose '(' ends just before pos."""
    arguments, depth, start = [], 0, pos
    while pos < len(masked):
        ch = masked[pos]
        if ch in '([{':
            depth += 1
        elif ch in ')]}' and depth:
            depth -= 1
        elif ch == ')' or (ch == ',' and depth == 0):
            arg = ' '.join(no_comments[start:pos].split())
            if ch == ')':
                if arg or arguments:
                    arguments.append(arg)
                return arguments
            arguments.append(arg)
            start = pos + 1
        pos += 1
    raise AssertionError(f'{where}: unterminated call')


def string_array(sources: dict, scanned: dict, relative: str, name: str):
    """Names in `name[...] = {"a", "b"}` (calling file first); None unless every element is a string literal."""
    pattern = re.compile(r'\b' + re.escape(name) + r'\s*\[[^\]]*\]\s*=\s*\{')
    candidates = [relative] + [c for c in sorted(sources) if c != relative]
    for candidate in candidates:
        if name not in sources[candidate]:
            continue
        if candidate not in scanned:
            scanned[candidate] = scan_cpp(sources[candidate])
        no_comments, masked, _ = scanned[candidate]
        match = pattern.search(masked)
        if not match:
            continue
        close = masked.find('}', match.end())
        if close < 0:
            return None
        body = no_comments[match.end():close]
        rest = STRING_LITERAL.sub('', body)
        return None if rest.replace(',', '').strip() else STRING_LITERAL.findall(body)
    return None


def enclosing_function(masked: str, pos: int) -> str:
    definitions = re.findall(r'^[ \t]*(?:(?:inline|static)[ \t]+)*GLuint[ \t]+(\w+)[ \t]*\(', masked[:pos],
                             re.MULTILINE)
    return definitions[-1] if definitions else '<file scope>'


def check_inventory(root: Path, programs: dict) -> tuple:
    """Map every GLES compile path and `#version ... es` source in lutools/src onto `programs`.

    Returns (errors, compile call sites, #version sources).
    """
    sources = {path.relative_to(root).as_posix(): path.read_text(encoding='utf-8', errors='replace')
               for path in sorted((root / 'src').rglob('*')) if path.suffix in SOURCE_SUFFIXES and path.is_file()}
    scanned = {relative: scan_cpp(text) for relative, text in sources.items() if _INVENTORY_HINT.search(text)}
    hinted = sorted(scanned)
    origins = {}
    for name, (_, _, origin) in programs.items():
        origins.setdefault(origin, []).append(name)
    errors, produced = [], set()
    variable_hits, preamble_hits = {}, {}
    shader_source_calls, call_sites, version_sources = {}, 0, 0
    call_pattern = re.compile(r'\b(' + '|'.join(COMPILE_FUNCTIONS) +
                              r'|glShaderSource|glCreateShaderProgramv)\s*\(')
    for relative in hinted:
        no_comments, masked, _ = scanned[relative]
        for match in call_pattern.finditer(masked):
            function = match.group(1)
            where = f'{relative}:{masked.count(chr(10), 0, match.start()) + 1}'
            if function.startswith('gl'):
                shader_source_calls.setdefault(relative, []).append(enclosing_function(masked, match.start()))
                continue
            if re.search(r'\bGLuint\s+\Z', masked[max(0, match.start() - 400):match.start()]):
                continue  # the helper's own definition
            arguments = call_arguments(no_comments, masked, match.end(), where)
            call_sites += 1
            label_index, source_indices = COMPILE_FUNCTIONS[function]
            indices = ([] if label_index is None else [label_index]) + list(source_indices)
            if max(indices) >= len(arguments):
                errors.append(f'{where}: {function}() call has {len(arguments)} arguments')
                continue
            key = f'{relative}: {function}({", ".join(arguments[i] for i in indices)})'
            variable = key in VARIABLE_CALLS
            if variable:
                variable_hits.setdefault(key, []).append(where)
            if label_index is None:
                for index in source_indices:
                    names = origins.get(expression_key(arguments[index]))
                    if names:
                        produced.update(names)
                    elif not variable:
                        errors.append(f'{where}: {function}() source `{arguments[index]}` is not a checked program')
                continue
            label, source = arguments[label_index], arguments[source_indices[0]]
            literal = STRING_LITERAL.fullmatch(label)
            array = re.fullmatch(r'(\w+)\s*\[[^\]]*\]', label)
            names = ([literal.group(1)] if literal else
                     string_array(sources, scanned, relative, array.group(1)) if array else None)
            if names is None:
                if not variable:
                    errors.append(f'{where}: {function}() label `{label}` is not a string literal or an array of them')
                continue
            for name in names:
                if name not in programs:
                    errors.append(f'{where}: {function}() compiles GLES program {name!r}, which this check skips')
                    continue
                produced.add(name)
                if not variable and programs[name][2] != expression_key(source):
                    errors.append(f'{where}: {function}("{name}") source `{source}` is not the checked source '
                                  f'`{programs[name][2]}`')
    for relative in sorted(set(shader_source_calls) | set(SHADER_SOURCE_HELPERS)):
        expected = [SHADER_SOURCE_HELPERS[relative]] if relative in SHADER_SOURCE_HELPERS else []
        if shader_source_calls.get(relative, []) != expected:
            errors.append(f'{relative}: GLSL handed to the driver from {shader_source_calls.get(relative, [])}, '
                          f'expected {expected}; route new compile paths through an inventoried helper')
    covered = {f'{relative}: {constant}' for relative, constant, *_ in
               list(CPP_LITERAL_PROGRAMS.values()) + list(FILTER_PROGRAMS.values())}
    for relative in hinted:
        no_comments, _, string_literals = scanned[relative]
        text = sources[relative]
        for lit_start, lit_end, decoded in string_literals:
            if not _VERSION_DIRECTIVE_START.match(decoded):
                continue
            inline = _VERSION_DIRECTIVE_INLINE.search(text, lit_start, lit_end)
            version_pos = inline.start() if inline else lit_start
            where = f'{relative}:{text.count(chr(10), 0, version_pos) + 1}'
            version_sources += 1
            before = no_comments[max(0, lit_start - 1000):lit_start]
            owner = version_owner(before)
            if owner is None:
                errors.append(f'{where}: cannot tell which constant or function owns this #version source')
                continue
            key = f'{relative}: {owner}'
            if key in SHARED_PREAMBLES:
                preamble_hits.setdefault(key, []).append(where)
            if key not in covered and key not in SHARED_PREAMBLES and owner not in origins:
                errors.append(f'{where}: GLES source {owner} is not compiled by this check')
    for table_name, table, hits in (
        ('VARIABLE_CALLS', VARIABLE_CALLS, variable_hits),
        ('SHARED_PREAMBLES', SHARED_PREAMBLES, preamble_hits),
    ):
        for key in sorted(table):
            sites = hits.get(key, [])
            if not sites:
                errors.append(f'stale {table_name} entry: {key}')
            elif len(sites) != 1:
                errors.append(f'{table_name} entry matched {len(sites)} times (expected 1): '
                              f'{key} ({", ".join(sites)})')
    errors += [f'checked program {name!r} has no compile call site in lutools/src'
               for name in sorted(set(programs) - produced)]
    return errors, call_sites, version_sources


def main(argv=None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--validator', default=shutil.which('glslangValidator') or shutil.which('glslang'))
    parser.add_argument('--spirv-opt', default=shutil.which('spirv-opt'))
    args = parser.parse_args(argv)
    if not args.validator:
        parser.error('glslangValidator is required for offline GLES validation')
    if not args.spirv_opt:
        # Homebrew and Vulkan SDK installs put spirv-opt next to glslangValidator.
        sibling = Path(args.validator).with_name('spirv-opt' + ('.exe' if os.name == 'nt' else ''))
        args.spirv_opt = str(sibling) if sibling.is_file() else None
    if not args.spirv_opt:
        parser.error('spirv-opt (SPIRV-Tools) is required for the GLES program size ceiling')
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory(prefix='rawlab-gles-shader-') as directory:
        output = Path(directory)
        exporter = output / ('shader-source.exe' if os.name == 'nt' else 'shader-source')
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-I', str(root/'src'), '-I', str(root/'include'),
                        str(root/'tests/gles_shader_source.cpp'), '-o', str(exporter)], check=True)
        exported = output / 'exported'
        exported.mkdir()
        subprocess.run([str(exporter), str(exported)], check=True)
        # name -> (source, shader stage, expression the product passes as its source, or None for filters)
        programs = {}
        for line in (exported / 'programs.tsv').read_text(encoding='utf-8').splitlines():
            name, expression = line.split('\t')
            add_program(programs, name, (exported / f'{name}.comp').read_text(encoding='utf-8'), 'comp',
                        expression_key(expression))
        filter_body = (exported / 'filter_body.glsl').read_text(encoding='utf-8')
        for name, (relative, prefix_constant) in FILTER_PROGRAMS.items():
            add_program(programs, name, filter_program(root, relative, prefix_constant, filter_body), 'comp', None)
        for name, (relative, constant, stage) in CPP_LITERAL_PROGRAMS.items():
            add_program(programs, name, cpp_string_constant(root, relative, constant), stage, constant)
        for name in MAX_OPT_BYTES:
            if name not in programs:
                raise AssertionError(f'Ceiling table names unknown GLES program {name!r}')
        inventory_errors, call_sites, version_sources = check_inventory(root, programs)
        if inventory_errors:
            raise AssertionError('GLES program inventory does not match the checked programs:\n  ' +
                                 '\n  '.join(inventory_errors))
        print(f'inventory: {call_sites} compile call sites and {version_sources} #version sources in lutools/src '
              f'map onto the {len(programs)} checked programs')

        failures = []
        for name, (source_text, stage, _) in sorted(programs.items()):
            shader = output / f'{name}.{stage}'
            shader.write_text(source_text, encoding='utf-8')
            raw_spv = output / f'{name}.spv'
            opt_spv = output / f'{name}.opt.spv'
            # Plain ESSL validation first (what the driver front end sees), then the SPIR-V used for sizing.
            for command in ([args.validator, '-S', stage, str(shader)],
                            [args.validator, '-G', '--auto-map-locations', '-S', stage, '-o', str(raw_spv), str(shader)],
                            [args.spirv_opt, '-O', str(raw_spv), '-o', str(opt_spv)]):
                result = subprocess.run(command, capture_output=True, text=True)
                if result.returncode != 0:
                    raise AssertionError(f'{name}: {Path(command[0]).name} failed\n{result.stdout}{result.stderr}')
            if name == 'photo_compute':
                check_photo_compute_inlining(source_text)
            raw_bytes = raw_spv.stat().st_size
            opt_bytes = opt_spv.stat().st_size
            ceiling = MAX_OPT_BYTES.get(name, DEFAULT_MAX_OPT_BYTES)
            print(f'{name}: SPIR-V raw={raw_bytes} B, opt(-O)={opt_bytes} B, ceiling={ceiling} B'
                  f'{"" if opt_bytes <= ceiling else "  OVER"}')
            if opt_bytes > ceiling:
                failures.append(f'{name} spirv-opt -O size {opt_bytes} B exceeds {ceiling} B ceiling')
        if failures:
            raise AssertionError('GLES program size ceiling exceeded:\n  ' + '\n  '.join(failures))
    print(f'PASS {len(programs)} GLES programs compile and stay under their spirv-opt -O size ceilings')


if __name__ == '__main__':
    main()
