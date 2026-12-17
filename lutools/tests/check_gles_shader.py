#!/usr/bin/env python3
"""Compile every GLES program offline (no GPU or Android runtime) and cap its optimised SPIR-V size.

Header-assembled programs come from gles_shader_source.cpp; programs kept as string literals in the
GLES .cpp files are read from those files. Each program must stay under its ceiling after
`spirv-opt -O`, which catches one-main-for-many-stages inlining blow-ups such as the 0.17.0 D3D11
photo shader (#900) and the pre-#904 single-main GLES chroma program (197,104 B).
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
    'analog_upload': ('src/gpu/gles_photo.cpp', 'kAnalogUploadShader', 'comp'),
    'analog_readback': ('src/gpu/gles_photo.cpp', 'kAnalogReadbackShader', 'comp'),
    'photo_surface_store': ('src/gpu/gles_photo.cpp', 'kSdrSurfaceStoreShader', 'comp'),
    'photo_surface_stats': ('src/gpu/gles_photo.cpp', 'kSdrSurfaceStatsShader', 'comp'),
    'photo_surface_blit_vert': ('src/gpu/gles_photo.cpp', 'kSdrBlitVertShader', 'vert'),
    'photo_surface_blit_frag': ('src/gpu/gles_photo.cpp', 'kSdrBlitFragShader', 'frag'),
    'hdr_surface_store8': ('src/gpu/gles_hdr.cpp', 'kHdrSurfaceStore8Shader', 'comp'),
    'hdr_surface_store16f': ('src/gpu/gles_hdr.cpp', 'kHdrSurfaceStore16fShader', 'comp'),
    'hdr_surface_blit_vert': ('src/gpu/gles_hdr.cpp', 'kHdrBlitVertShader', 'vert'),
    'hdr_surface_blit_frag': ('src/gpu/gles_hdr.cpp', 'kHdrBlitFragShader', 'frag'),
    'lut3d': ('src/gpu/gles_lut.cpp', 'kComputeShaderSource', 'comp'),
}

# Filter programs: <prefix constant in the .cpp> + exported filter body + main() literal in the .cpp.
FILTER_PROGRAMS = {
    'photo_filter': ('src/gpu/gles_photo.cpp', 'kGlesFilterPrefix'),
    'denoise': ('src/gpu/gles_denoise.cpp', 'prefix'),
}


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
            match = re.compile(r'"((?:[^"\\\n]|\\.)*)"').match(text, pos)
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


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--validator', default=shutil.which('glslangValidator') or shutil.which('glslang'))
parser.add_argument('--spirv-opt', default=shutil.which('spirv-opt'))
args = parser.parse_args()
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
    programs = {path.stem: (path.read_text(encoding='utf-8'), 'comp') for path in sorted(exported.glob('*.comp'))}
    filter_body = (exported / 'filter_body.glsl').read_text(encoding='utf-8')
    for name, (relative, prefix_constant) in FILTER_PROGRAMS.items():
        programs[name] = (filter_program(root, relative, prefix_constant, filter_body), 'comp')
    for name, (relative, constant, stage) in CPP_LITERAL_PROGRAMS.items():
        programs[name] = (cpp_string_constant(root, relative, constant), stage)
    for name in MAX_OPT_BYTES:
        if name not in programs:
            raise AssertionError(f'Ceiling table names unknown GLES program {name!r}')

    failures = []
    for name, (source_text, stage) in sorted(programs.items()):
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
