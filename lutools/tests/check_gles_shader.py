#!/usr/bin/env python3
"""Compile the actual assembled GLES photo shader without a GPU or Android runtime."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

def strip_glsl_comments(source: str) -> str:
    source = re.sub(r'/\*.*?\*/', '', source, flags=re.DOTALL)
    return re.sub(r'//.*', '', source)

def extract_function_body(source: str, signature_prefix: str) -> str:
    idx = source.find(signature_prefix)
    if idx < 0:
        raise AssertionError(f'Missing function signature {signature_prefix!r} in photo.comp')
    brace = source.find('{', idx)
    if brace < 0:
        raise AssertionError(f'Missing opening brace for {signature_prefix!r} in photo.comp')
    depth = 0
    for pos in range(brace, len(source)):
        ch = source[pos]
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                return strip_glsl_comments(source[brace + 1:pos])
    raise AssertionError(f'Unbalanced braces for {signature_prefix!r} in photo.comp')

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--validator', default=shutil.which('glslangValidator') or shutil.which('glslang'))
parser.add_argument('--spirv-opt', default=shutil.which('spirv-opt'))
args = parser.parse_args()
if not args.validator:
    parser.error('glslangValidator is required for offline GLES validation')
root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix='rawlab-gles-shader-') as directory:
    output = Path(directory)
    exporter = output / ('shader-source.exe' if os.name == 'nt' else 'shader-source')
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-I', str(root/'src'), '-I', str(root/'include'),
                    str(root/'tests/gles_shader_source.cpp'), '-o', str(exporter)], check=True)
    for flag, name in (
        ([], 'photo.comp'),
        (['--spatial'], 'spatial.comp'),
        (['--spot-heal'], 'spot_heal.comp'),
        (['--local-masks'], 'local_masks.comp'),
        (['--local-blur'], 'local_blur.comp'),
    ):
        shader = output / name
        with shader.open('wb') as stream:
            subprocess.run([str(exporter), *flag], stdout=stream, check=True)
        subprocess.run([args.validator, '-S', 'comp', str(shader)], check=True)
        if name == 'photo.comp':
            source_text = shader.read_text(encoding='utf-8')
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
            if args.spirv_opt:
                raw_spv = output / 'photo.spv'
                opt_spv = output / 'photo_opt.spv'
                subprocess.run(
                    [args.validator, '-G', '--auto-map-locations', '-S', 'comp', '-o', str(raw_spv), str(shader)],
                    check=True,
                )
                subprocess.run([args.spirv_opt, '-O', str(raw_spv), '-o', str(opt_spv)], check=True)
                raw_bytes = raw_spv.stat().st_size
                opt_bytes = opt_spv.stat().st_size
                max_opt_bytes = 256 * 1024
                print(f'kPhotoComputeShader SPIR-V raw={raw_bytes} B, opt(-O)={opt_bytes} B (ceiling={max_opt_bytes} B)')
                if opt_bytes > max_opt_bytes:
                    raise AssertionError(
                        f'kPhotoComputeShader spirv-opt -O size {opt_bytes} B exceeds {max_opt_bytes} B ceiling'
                    )
print('PASS GLES photo, DCP, spatial, spot-heal, tone, grading and curve shaders compile')
