#!/usr/bin/env python3
"""
Static syntax & portability regression test for RawLab Analog GPU compute shaders:
  1. Validates every GLSL ES 3.10 compute kernel in src/analog/gpu/gles_analog_shaders.h
     via glslangValidator.
  2. Enforces MSVC's 16,380-byte single string literal limit (C2026) on every raw
     HLSL chunk in src/analog/gpu/d3d11_analog_shaders.h and validates every cs_5_0
     compute kernel via glslangValidator -D (HLSL frontend).
"""
from __future__ import annotations

import argparse
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

HLSL_KERNELS = [
    "KERNEL_SCATTER",
    "KERNEL_DOWNSAMPLE_H",
    "KERNEL_DOWNSAMPLE_V",
    "KERNEL_BLUR_H",
    "KERNEL_BLUR_V",
    "KERNEL_DIFF_COMPOSITE",
    "KERNEL_FILM_PREP",
    "KERNEL_MTF_BLUR_H",
    "KERNEL_MTF_BLUR_V",
    "KERNEL_FILM_PIERCE_CANVAS",
    "KERNEL_HALATION_COMP",
    "KERNEL_STOCK_GRAIN",
    "KERNEL_DIR_STEP",
    "KERNEL_ACUTANCE_SUB",
    "KERNEL_ACUTANCE_APPLY",
    "KERNEL_SCAN_AUTOWB",
    "KERNEL_FILM_FINISH",
]


def run_glslang(validator: str, args: list[str], source: str, suffix: str, label: str, emit_spv: bool = False) -> None:
    with tempfile.NamedTemporaryFile("w", suffix=suffix, encoding="utf-8", delete=False) as tf:
        tf.write(source)
        path = pathlib.Path(tf.name)
    spv_path = path.with_suffix(".spv") if emit_spv else None
    try:
        cmd = [validator, *args]
        if spv_path is not None:
            cmd.extend(["-V", "-o", str(spv_path)])
        cmd.append(str(path))
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            sys.stderr.write(f"[FAIL] {label} failed glslangValidator:\n{proc.stdout}\n{proc.stderr}\n")
            raise RuntimeError(f"Shader validation failed for {label}")
    finally:
        path.unlink(missing_ok=True)
        if spv_path is not None:
            spv_path.unlink(missing_ok=True)


def validate_gles(lutools_root: pathlib.Path, validator: str) -> int:
    header = (lutools_root / "src/analog/gpu/gles_analog_shaders.h").read_text(encoding="utf-8")
    parts = re.findall(r'inline constexpr const char\* (\w+)\s*=\s*R"GLSL\((.*?)\)GLSL";', header, re.S)
    by_name = dict(parts)
    if "kGlesAnalogCommonPrefix" not in by_name:
        raise RuntimeError("Missing kGlesAnalogCommonPrefix in gles_analog_shaders.h")
    prefix = by_name["kGlesAnalogCommonPrefix"]
    kernels = [(name, body) for name, body in parts if name != "kGlesAnalogCommonPrefix"]
    if len(kernels) < 20:
        raise RuntimeError(f"Expected >= 20 GLES kernels, found {len(kernels)}")
    for name, body in kernels:
        run_glslang(validator, ["-S", "comp"], prefix + body, ".comp", f"GLES:{name}")
    print(f"[PASS] Validated {len(kernels)} GLSL ES 3.10 compute shaders via {validator}")
    return len(kernels)


def validate_hlsl(lutools_root: pathlib.Path, validator: str) -> int:
    header = (lutools_root / "src/analog/gpu/d3d11_analog_shaders.h").read_text(encoding="utf-8")
    chunks = re.findall(r'inline constexpr const char\* (\w+)\s*=\s*R"HLSL\((.*?)\)HLSL";', header, re.S)
    if not chunks:
        raise RuntimeError("No HLSL chunks found in d3d11_analog_shaders.h")
    for name, body in chunks:
        byte_len = len(body.encode("utf-8"))
        if byte_len >= 16000:
            raise RuntimeError(
                f"HLSL literal {name} is {byte_len} bytes (>= 16000); risks MSVC C2026 string literal overflow"
            )
    full_hlsl = "\n".join(body for _, body in chunks)
    for macro in HLSL_KERNELS:
        run_glslang(
            validator,
            ["-D", "-S", "comp", "-e", "main", f"-D{macro}=1"],
            full_hlsl,
            ".hlsl",
            f"HLSL:{macro}",
            emit_spv=True,
        )
    print(f"[PASS] Validated {len(HLSL_KERNELS)} HLSL cs_5_0 compute shaders ({len(chunks)} chunks < 16000B) via {validator}")
    return len(HLSL_KERNELS)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--lutools-root", default=str(pathlib.Path(__file__).resolve().parent.parent))
    parser.add_argument("--glslang", default="")
    args = parser.parse_args()

    validator = args.glslang or shutil.which("glslangValidator") or shutil.which("glslang")
    if not validator:
        sys.stderr.write("glslangValidator not found on PATH\n")
        return 77

    lutools_root = pathlib.Path(args.lutools_root).resolve()
    validate_gles(lutools_root, validator)
    validate_hlsl(lutools_root, validator)
    print("analog_engine_shader_syntax: ALL PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
