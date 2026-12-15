#!/usr/bin/env python3
"""Compile embedded `.metallib` binaries when `xcrun -sdk <sdk> metal` is available,
or emit a clean fallback stub (`embeddedMetalLibraryData` -> nullptr) when absent."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path


LIBRARY_NAMES = [
    "photo_core",
    "photo_spatial",
    "photo_effects",
    "photo_dcp",
    "photo_film_optics",
    "denoise",
    "eaw_denoise",
    "sharpen",
    "lut",
    "stats",
    "hdr_pipeline",
]


def probe_metal_toolchain(sdk: str, deployment_target: str | None) -> bool:
    try:
        with tempfile.TemporaryDirectory() as tmp:
            probe_metal = Path(tmp) / "probe.metal"
            probe_air = Path(tmp) / "probe.air"
            probe_lib = Path(tmp) / "probe.metallib"
            probe_metal.write_text("#include <metal_stdlib>\nkernel void probe_noop() {}\n")
            cmd_metal = ["xcrun", "--sdk", sdk, "metal", "-c", str(probe_metal), "-o", str(probe_air)]
            if deployment_target:
                flag = "-mmacosx-version-min=" if sdk == "macosx" else "-mios-version-min="
                if "simulator" in sdk:
                    flag = "-mios-simulator-version-min="
                cmd_metal.append(flag + deployment_target)
            res = subprocess.run(cmd_metal, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            if res.returncode != 0:
                return False
            res2 = subprocess.run(
                ["xcrun", "--sdk", sdk, "metallib", str(probe_air), "-o", str(probe_lib)],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            return res2.returncode == 0 and probe_lib.is_file() and probe_lib.stat().st_size > 0
    except OSError:
        return False


def write_stub_cpp(output_cpp: Path, reason: str) -> None:
    output_cpp.parent.mkdir(parents=True, exist_ok=True)
    output_cpp.write_text(
        f"// Auto-generated Metal embedded library stub ({reason})\n"
        '#include "gpu/metal_embedded_libraries.h"\n\n'
        "namespace sony2fuji {\n"
        "const uint8_t* embeddedMetalLibraryData(const char*, size_t& outSize) noexcept {\n"
        "    outSize = 0;\n"
        "    return nullptr;\n"
        "}\n"
        "bool hasEmbeddedMetalLibraries() noexcept { return false; }\n"
        "} // namespace sony2fuji\n"
    )


def build_embedded_cpp(
    source_dir: Path,
    output_cpp: Path,
    sdk: str,
    deployment_target: str | None,
) -> int:
    if not probe_metal_toolchain(sdk, deployment_target):
        write_stub_cpp(output_cpp, f"MetalToolchain unavailable for sdk={sdk}")
        return 0

    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        dumper_bin = tmp_path / "dump_metal_shaders"
        dumper_src = source_dir / "tools" / "dump_metal_shaders.cpp"
        cxx_cmd = [
            "xcrun",
            "--sdk",
            "macosx",
            "clang++",
            "-std=c++17",
            "-O2",
            f"-I{source_dir / 'src'}",
            f"-I{source_dir / 'include'}",
            str(dumper_src),
            "-o",
            str(dumper_bin),
        ]
        res = subprocess.run(cxx_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if res.returncode != 0:
            sys.stderr.write(f"warning: failed to build shader dumper, falling back to runtime source compile:\n{res.stderr}\n")
            write_stub_cpp(output_cpp, "dump_metal_shaders compile failed")
            return 0

        shader_dir = tmp_path / "shaders"
        res = subprocess.run([str(dumper_bin), str(shader_dir)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if res.returncode != 0:
            sys.stderr.write(f"warning: shader dumper failed:\n{res.stderr}\n")
            write_stub_cpp(output_cpp, "dump_metal_shaders exec failed")
            return 0

        compiled_blobs: dict[str, bytes] = {}
        for name in LIBRARY_NAMES:
            metal_file = shader_dir / f"{name}.metal"
            air_file = tmp_path / f"{name}.air"
            lib_file = tmp_path / f"{name}.metallib"
            cmd_metal = ["xcrun", "--sdk", sdk, "metal", "-c", str(metal_file), "-o", str(air_file)]
            if name in ("photo_core", "photo_spatial", "photo_effects", "photo_dcp", "photo_film_optics", "denoise", "eaw_denoise", "sharpen", "lut", "hdr_pipeline"):
                cmd_metal.append("-fno-fast-math")
            if deployment_target:
                flag = "-mmacosx-version-min=" if sdk == "macosx" else "-mios-version-min="
                if "simulator" in sdk:
                    flag = "-mios-simulator-version-min="
                cmd_metal.append(flag + deployment_target)
            c1 = subprocess.run(cmd_metal, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            if c1.returncode != 0:
                sys.stderr.write(f"warning: xcrun metal failed for {name}: {c1.stderr}\n")
                continue
            c2 = subprocess.run(
                ["xcrun", "--sdk", sdk, "metallib", str(air_file), "-o", str(lib_file)],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            if c2.returncode == 0 and lib_file.is_file():
                compiled_blobs[name] = lib_file.read_bytes()
            else:
                sys.stderr.write(f"warning: xcrun metallib failed for {name}: {c2.stderr}\n")

        if not compiled_blobs:
            write_stub_cpp(output_cpp, "no metallib compiled")
            return 0

        lines = [
            f"// Auto-generated precompiled Metal libraries for sdk={sdk}",
            '#include "gpu/metal_embedded_libraries.h"',
            "#include <cstring>",
            "",
            "namespace {",
        ]
        for name, data in compiled_blobs.items():
            lines.append(f"const uint8_t kLib_{name}[{len(data)}] = {{")
            for off in range(0, len(data), 16):
                chunk = ", ".join(f"0x{b:02x}" for b in data[off : off + 16])
                lines.append(f"    {chunk},")
            lines.append("};")
        lines.extend([
            "} // namespace",
            "",
            "namespace sony2fuji {",
            "const uint8_t* embeddedMetalLibraryData(const char* name, size_t& outSize) noexcept {",
            "    outSize = 0;",
            "    if (!name) return nullptr;",
        ])
        for name, data in compiled_blobs.items():
            lines.append(f'    if (std::strcmp(name, "{name}") == 0) {{ outSize = {len(data)}; return kLib_{name}; }}')
        lines.extend([
            "    return nullptr;",
            "}",
            "bool hasEmbeddedMetalLibraries() noexcept { return true; }",
            "} // namespace sony2fuji",
            "",
        ])
        output_cpp.parent.mkdir(parents=True, exist_ok=True)
        output_cpp.write_text("\n".join(lines))
        return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source-dir", required=True)
    parser.add_argument("--output-cpp", required=True)
    parser.add_argument("--sdk", default="macosx")
    parser.add_argument("--deployment-target", default="")
    args = parser.parse_args()
    return build_embedded_cpp(
        Path(args.source_dir),
        Path(args.output_cpp),
        args.sdk,
        args.deployment_target or None,
    )


if __name__ == "__main__":
    raise SystemExit(main())
