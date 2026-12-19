#!/usr/bin/env python3
"""Compile embedded `.metallib` binaries when `xcrun -sdk <sdk> metal` is available,
or emit a clean fallback stub (`embeddedMetalLibraryData` -> nullptr) when absent.

`--require` (release builds) turns every fallback into a build failure; `--probe` only checks
that the Metal Toolchain can compile for the SDK (used by scripts/release/preflight.sh).
`--swift-metal-source` precompiles the `metalSource` literal of a Swift file (HDRCanvas) into a
standalone `.metallib` for the app bundle, with the same toolchain resolution and `--require` rules."""

from __future__ import annotations

import argparse
import os
import re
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

CORE_REQUIRE_SWITCH = "SONY2FUJI_REQUIRE_EMBEDDED_METAL=ON"
SWIFT_REQUIRE_SWITCH = "RAWLAB_RELEASE=1"
# 与 Shared/RawLabAppleUI/HDRCanvas.swift 的写法对应：运行时 makeLibrary(source:) 编译的就是这段字面量。
SWIFT_METAL_LITERAL = re.compile(r'private static let metalSource = """\n(.*?)\n\s*"""', re.S)

INSTALL_HINT = (
    "install the Metal Toolchain with `xcodebuild -downloadComponent MetalToolchain` "
    "(it needs a full Xcode; CommandLineTools has no metal compiler)"
)
SELECT_XCODE_HINT = (
    "xcode-select points at CommandLineTools; select a full Xcode with "
    "`sudo xcode-select -s /Applications/Xcode.app` or set DEVELOPER_DIR to its Contents/Developer"
)


class MetalUnavailable(Exception):
    """Precompiled libraries cannot be produced; `reason` is recorded in the stub header."""

    def __init__(self, reason: str, detail: str = "") -> None:
        super().__init__(reason)
        self.reason = reason
        self.detail = detail.strip()


def xcrun_finds_metal(env: dict[str, str]) -> bool:
    try:
        return subprocess.run(
            ["xcrun", "-f", "metal"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
        ).returncode == 0
    except OSError:
        return False


def metal_environment() -> dict[str, str]:
    """Environment for `xcrun metal` / `xcrun metallib`.

    RawLabMac/build.sh points DEVELOPER_DIR at CommandLineTools for the C++/Swift build, but
    CommandLineTools ships no metal compiler; the Metal step then uses the Xcode selected by
    xcode-select, which is where the Metal Toolchain component is installed.
    """
    env = dict(os.environ)
    if "DEVELOPER_DIR" in env and not xcrun_finds_metal(env):
        selected = {key: value for key, value in env.items() if key != "DEVELOPER_DIR"}
        if xcrun_finds_metal(selected):
            # 只在回退时打印一行，正式构建日志里能查到 Metal 实际用的是哪个 Xcode。
            sys.stderr.write(
                f"note: DEVELOPER_DIR={env['DEVELOPER_DIR']} has no metal compiler; compiling Metal with the "
                f"xcode-select developer dir {selected_developer_dir() or '(xcode-select default)'}\n"
            )
            return selected
    return env


def selected_developer_dir() -> str | None:
    """`xcode-select -p` ignoring DEVELOPER_DIR, or None when it cannot be queried."""
    env = {key: value for key, value in os.environ.items() if key != "DEVELOPER_DIR"}
    try:
        res = subprocess.run(["xcode-select", "-p"], env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.DEVNULL, text=True)
    except OSError:
        return None
    path = res.stdout.strip()
    return path if res.returncode == 0 and path else None


def install_hint() -> str:
    # xcode-select 也指向 CommandLineTools 时，回退也找不到 metal；光装工具链不够，还得选中完整 Xcode。
    selected = selected_developer_dir()
    if selected and "CommandLineTools" in selected and not xcrun_finds_metal(dict(os.environ)):
        return f"{INSTALL_HINT}; {SELECT_XCODE_HINT}"
    return INSTALL_HINT


def host_tool_environment() -> dict[str, str]:
    # Xcode 生成器的脚本阶段导出 IPHONEOS_DEPLOYMENT_TARGET 和 iOS 的 SDKROOT，clang 会据此把
    # 要在本机运行的 dump_metal_shaders 编成 iOS 程序，执行即失败；iOS 框架因此一直只能写桩。
    return {
        key: value
        for key, value in os.environ.items()
        if not key.endswith("_DEPLOYMENT_TARGET") and key != "SDKROOT"
    }


def metal_compile_command(
    sdk: str, deployment_target: str | None, source: Path, output: Path, strict_math: bool = False
) -> list[str]:
    cmd = ["xcrun", "--sdk", sdk, "metal", "-c", str(source), "-o", str(output)]
    if strict_math:
        cmd.append("-fno-fast-math")
    if deployment_target:
        flag = "-mmacosx-version-min=" if sdk == "macosx" else "-mios-version-min="
        if "simulator" in sdk:
            flag = "-mios-simulator-version-min="
        cmd.append(flag + deployment_target)
    return cmd


def last_line(text: str) -> str:
    lines = [line for line in text.strip().splitlines() if line.strip()]
    return lines[-1] if lines else "no diagnostic output"


def probe_metal_toolchain(sdk: str, deployment_target: str | None, env: dict[str, str]) -> None:
    """Raise MetalUnavailable unless a minimal kernel compiles and links for `sdk`."""
    reason = f"MetalToolchain unavailable for sdk={sdk}"
    try:
        with tempfile.TemporaryDirectory() as tmp:
            probe_metal = Path(tmp) / "probe.metal"
            probe_air = Path(tmp) / "probe.air"
            probe_lib = Path(tmp) / "probe.metallib"
            probe_metal.write_text("#include <metal_stdlib>\nkernel void probe_noop() {}\n")
            for cmd in (
                metal_compile_command(sdk, deployment_target, probe_metal, probe_air),
                ["xcrun", "--sdk", sdk, "metallib", str(probe_air), "-o", str(probe_lib)],
            ):
                res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                if res.returncode != 0:
                    raise MetalUnavailable(reason, f"`{' '.join(cmd[:4])}` failed: {last_line(res.stderr)}")
            if not probe_lib.is_file() or probe_lib.stat().st_size == 0:
                raise MetalUnavailable(reason, "xcrun metallib produced no library")
    except OSError as error:
        raise MetalUnavailable(reason, f"xcrun could not run: {error}") from error


def compile_libraries(
    source_dir: Path, sdk: str, deployment_target: str | None, tmp_path: Path
) -> tuple[dict[str, bytes], list[str]]:
    """Return the compiled metallib blobs and the reasons any library was left out."""
    env = metal_environment()
    probe_metal_toolchain(sdk, deployment_target, env)
    host_env = host_tool_environment()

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
    res = subprocess.run(cxx_cmd, env=host_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if res.returncode != 0:
        raise MetalUnavailable("dump_metal_shaders compile failed", res.stderr)

    shader_dir = tmp_path / "shaders"
    res = subprocess.run(
        [str(dumper_bin), str(shader_dir)], env=host_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    if res.returncode != 0:
        raise MetalUnavailable("dump_metal_shaders exec failed", f"exit {res.returncode}: {res.stderr}")

    compiled_blobs: dict[str, bytes] = {}
    problems: list[str] = []
    for name in LIBRARY_NAMES:
        metal_file = shader_dir / f"{name}.metal"
        air_file = tmp_path / f"{name}.air"
        lib_file = tmp_path / f"{name}.metallib"
        strict_math = name in ("photo_core", "photo_spatial", "photo_effects", "photo_dcp", "photo_film_optics", "denoise", "eaw_denoise", "sharpen", "lut", "hdr_pipeline")
        cmd_metal = metal_compile_command(sdk, deployment_target, metal_file, air_file, strict_math)
        c1 = subprocess.run(cmd_metal, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if c1.returncode != 0:
            problems.append(f"xcrun metal failed for {name}: {c1.stderr}")
            continue
        c2 = subprocess.run(
            ["xcrun", "--sdk", sdk, "metallib", str(air_file), "-o", str(lib_file)],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        if c2.returncode == 0 and lib_file.is_file():
            compiled_blobs[name] = lib_file.read_bytes()
        else:
            problems.append(f"xcrun metallib failed for {name}: {c2.stderr}")
    return compiled_blobs, problems


def write_generated(output_cpp: Path, text: str) -> None:
    # 核心对象库和几个 Metal 测试目标都把这份文件列为源文件，Makefile 下会并发生成；
    # 先写临时文件再原子替换，其他目标不会读到写了一半的源文件。
    output_cpp.parent.mkdir(parents=True, exist_ok=True)
    temporary = output_cpp.with_name(f"{output_cpp.name}.{os.getpid()}.tmp")
    temporary.write_text(text)
    os.replace(temporary, output_cpp)


def write_stub_cpp(output_cpp: Path, reason: str) -> None:
    write_generated(
        output_cpp,
        f"// Auto-generated Metal embedded library stub ({reason})\n"
        '#include "backends/gpu/metal/metal_embedded_libraries.h"\n\n'
        "namespace sony2fuji {\n"
        "const uint8_t* embeddedMetalLibraryData(const char*, size_t& outSize) noexcept {\n"
        "    outSize = 0;\n"
        "    return nullptr;\n"
        "}\n"
        "bool hasEmbeddedMetalLibraries() noexcept { return false; }\n"
        "} // namespace sony2fuji\n"
    )


def write_library_cpp(output_cpp: Path, sdk: str, compiled_blobs: dict[str, bytes]) -> None:
    lines = [
        f"// Auto-generated precompiled Metal libraries for sdk={sdk}",
        '#include "backends/gpu/metal/metal_embedded_libraries.h"',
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
    write_generated(output_cpp, "\n".join(lines))


def report_required_failure(
    output: Path | None,
    reason: str,
    details: list[str],
    subject: str = "embedded Metal libraries",
    switch: str = CORE_REQUIRE_SWITCH,
) -> int:
    # 删除旧的生成结果：否则下一次增量构建会把之前开发构建留下的桩当成最新产物直接链接进发布包。
    if output is not None:
        output.unlink(missing_ok=True)
    sys.stderr.write(f"error: release builds require {subject} ({switch}), but {reason}.\n")
    for detail in details:
        if detail.strip():
            sys.stderr.write(f"error: {detail.strip()}\n")
    sys.stderr.write(f"error: {install_hint()}, then rebuild.\n")
    return 1


def warn_fallback(
    reason: str,
    details: list[str],
    subject: str = "embedded Metal libraries were",
    runtime: str = "every Metal library",
    switch: str = CORE_REQUIRE_SWITCH,
) -> None:
    sys.stderr.write(
        f"warning: {subject} NOT generated ({reason}); RawLab will compile {runtime} "
        "from source at first launch and after each OS update.\n"
    )
    for detail in details:
        if detail.strip():
            sys.stderr.write(f"warning: {detail.strip()}\n")
    sys.stderr.write(
        f"warning: {install_hint()}; release builds ({switch}) fail here instead.\n"
    )
    if os.environ.get("GITHUB_ACTIONS") == "true":
        sys.stderr.write(f"::warning title=Precompiled Metal library missing::{subject} NOT generated ({reason})\n")


def build_embedded_cpp(
    source_dir: Path,
    output_cpp: Path,
    sdk: str,
    deployment_target: str | None,
    require: bool = False,
) -> int:
    try:
        with tempfile.TemporaryDirectory() as tmp:
            compiled_blobs, problems = compile_libraries(source_dir, sdk, deployment_target, Path(tmp))
    except MetalUnavailable as unavailable:
        if require:
            return report_required_failure(output_cpp, unavailable.reason, [unavailable.detail])
        warn_fallback(unavailable.reason, [unavailable.detail])
        write_stub_cpp(output_cpp, unavailable.reason)
        return 0

    if require and problems:
        missing = [name for name in LIBRARY_NAMES if name not in compiled_blobs]
        return report_required_failure(output_cpp, f"{len(missing)} Metal libraries failed to compile ({', '.join(missing)})", problems)
    if not compiled_blobs:
        warn_fallback("no metallib compiled", problems)
        write_stub_cpp(output_cpp, "no metallib compiled")
        return 0
    for problem in problems:
        sys.stderr.write(f"warning: {problem.strip()}\n")
    write_library_cpp(output_cpp, sdk, compiled_blobs)
    print(f"Embedded {len(compiled_blobs)}/{len(LIBRARY_NAMES)} precompiled Metal libraries for sdk={sdk}")
    return 0


def compile_swift_metallib(
    swift_source: Path,
    output: Path,
    sdk: str,
    deployment_target: str | None,
    require: bool = False,
) -> int:
    """Precompile the `metalSource` literal of `swift_source` into the standalone library `output`."""
    try:
        try:
            match = SWIFT_METAL_LITERAL.search(swift_source.read_text(encoding="utf-8"))
            if not match:
                raise MetalUnavailable(f"no `private static let metalSource` literal in {swift_source.name}")
            env = metal_environment()
            probe_metal_toolchain(sdk, deployment_target, env)
            with tempfile.TemporaryDirectory() as tmp:
                source = Path(tmp) / f"{output.stem}.metal"
                air = Path(tmp) / f"{output.stem}.air"
                library = Path(tmp) / output.name
                source.write_text(match.group(1) + "\n", encoding="utf-8")
                for cmd in (
                    metal_compile_command(sdk, deployment_target, source, air),
                    ["xcrun", "--sdk", sdk, "metallib", str(air), "-o", str(library)],
                ):
                    res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                    if res.returncode != 0:
                        raise MetalUnavailable(f"{source.name} failed to compile", f"`{' '.join(cmd[:4])}` failed: {res.stderr}")
                if not library.is_file() or library.stat().st_size == 0:
                    raise MetalUnavailable(f"xcrun metallib produced no {output.name}")
                output.parent.mkdir(parents=True, exist_ok=True)
                temporary = output.with_name(f"{output.name}.{os.getpid()}.tmp")
                temporary.write_bytes(library.read_bytes())
                os.replace(temporary, output)
        except OSError as error:
            raise MetalUnavailable(f"could not build {output.name}", str(error)) from error
    except MetalUnavailable as unavailable:
        # 旧产物对应的是旧的着色器源码，不能留在包里冒充新的。
        output.unlink(missing_ok=True)
        if require:
            return report_required_failure(None, unavailable.reason, [unavailable.detail],
                                           subject=output.name, switch=SWIFT_REQUIRE_SWITCH)
        warn_fallback(unavailable.reason, [unavailable.detail], subject=f"{output.name} was",
                      runtime=f"the {output.stem} shaders", switch=SWIFT_REQUIRE_SWITCH)
        return 0
    print(f"Compiled {output.name}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source-dir")
    parser.add_argument("--output-cpp")
    parser.add_argument("--sdk", default="macosx")
    parser.add_argument("--deployment-target", default="")
    parser.add_argument("--require", action="store_true",
                        help="fail instead of writing the runtime-compile stub (release builds)")
    parser.add_argument("--probe", action="store_true",
                        help="only check that the Metal Toolchain compiles for --sdk")
    parser.add_argument("--swift-metal-source",
                        help="Swift file whose `metalSource` literal is compiled into --output-metallib")
    parser.add_argument("--output-metallib")
    args = parser.parse_args()
    deployment_target = args.deployment_target or None
    if args.probe:
        try:
            probe_metal_toolchain(args.sdk, deployment_target, metal_environment())
        except MetalUnavailable as unavailable:
            sys.stderr.write(f"error: {unavailable.reason}: {unavailable.detail}\nerror: {install_hint()}.\n")
            return 1
        print(f"PASS: Metal Toolchain compiles and links a kernel for sdk={args.sdk}")
        return 0
    if args.swift_metal_source or args.output_metallib:
        if not args.swift_metal_source or not args.output_metallib:
            parser.error("--swift-metal-source and --output-metallib must be given together")
        return compile_swift_metallib(
            Path(args.swift_metal_source), Path(args.output_metallib), args.sdk, deployment_target, args.require
        )
    if not args.source_dir or not args.output_cpp:
        parser.error("--source-dir and --output-cpp are required unless --probe is given")
    return build_embedded_cpp(
        Path(args.source_dir),
        Path(args.output_cpp),
        args.sdk,
        deployment_target,
        args.require,
    )


if __name__ == "__main__":
    raise SystemExit(main())
