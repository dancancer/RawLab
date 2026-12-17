#!/usr/bin/env python3
"""Verify CTest inventory, LABELS coverage, and test-source registration via `ctest --show-only=json-v1`."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
LUTOOLS_TESTS_DIR = ROOT / "lutools" / "tests"

REQUIRED_UNLESS_EXCLUDED: dict[str, set[str]] = {
    "ci_macos_arm64": {"hw_gpu", "ai_model", "directml"},
    "ci_macos_x86_64": {"hw_gpu", "ai_model", "directml", "metal_arm64", "arm64_only"},
    "ci_windows": {"hw_gpu", "external_raw", "gles_shader", "ai_model"},
}

FORBIDDEN_ON_CI: dict[str, set[str]] = {
    "ci_macos_arm64": {"directml"},
    "ci_macos_x86_64": {"directml", "metal_arm64", "arm64_only"},
    "ci_windows": {"hw_gpu", "external_raw", "gles_shader", "ai_model"},
}

# Shader-compile CTests must carry a TIMEOUT no longer than this (seconds). Under ctest's 1500 s
# default, 0.17.0's photo shader passed d3d11_shader after a 1339 s cold FXC compile on hosted
# windows-2022 (#900). The glslang checks get lutools' RAWLAB_SHADER_COMPILE_TEST_TIMEOUT default;
# their skip placeholders (see is_skip_placeholder) compile nothing and are exempt.
TIMEOUT_CEILINGS: dict[str, float] = {
    "d3d11_shader": 120.0,
    "gles_shader": 300.0,
    "analog_engine_shader_syntax": 300.0,
}

MACOS_COREML_HW_AI_TESTS: tuple[str, ...] = (
    "ai_session_memory",
)
MACOS_COREML_HW_PACKAGE_TESTS: tuple[str, ...] = (
    "dualdn_native",
    "dualdn_api",
)
MACOS_COREML_HW_TESTS: tuple[str, ...] = MACOS_COREML_HW_AI_TESTS + MACOS_COREML_HW_PACKAGE_TESTS
MACOS_COREML_HW_GATE_CMD = "bash RawLabMac/tests/dualdn-api-package.sh"

# Test source filenames in lutools/tests/ mapped to target executable stem when they differ,
# or documented as non-CTest probes/benchmarks/helpers/platform-specific targets.
NON_CTEST_OR_HELPER_SOURCES: dict[str, str] = {
    "denoise_cache_benchmark.cpp": "manual_benchmark_exclude_from_all",
    "denoise_display_probe.cpp": "manual_probe_executable",
    "denoise_quality_probe.cpp": "invoked_by_denoise_quality_runner",
    "denoise_sharpen_probe.cpp": "manual_probe_executable",
    "atmosphere_quality_probe.cpp": "manual_probe_executable",
    "dualdn_probe.cpp": "manual_ai_package_probe",
    "geometry_benchmark.cpp": "manual_benchmark_exclude_from_all",
    "geometry_viewport_probe.cpp": "manual_probe_exclude_from_all",
    "gles_shader_source.cpp": "compiled_directly_by_check_gles_shader_py",
    "hdr_heif_fixture.mm": "apple_helper_for_hdr_portable_tests",
    "look_gamma_oracle.cpp": "helper_linked_into_look_exactness_tests",
    "look_lut_oracle.cpp": "helper_linked_into_look_exactness_tests",
    "nikon_he_reference_tests.cpp": "manual_external_nef_pgm_reference_probe",
    "photo_geometry_oracle.cpp": "helper_linked_into_photo_geometry_exactness_tests",
    "processing_export_probe.cpp": "manual_probe_exclude_from_all",
    "raw_decode_benchmark.cpp": "manual_benchmark_exclude_from_all",
    "render_benchmark.cpp": "manual_benchmark_exclude_from_all",
    "wavelet_legacy_memory_tests.cpp": "manual_62_9mp_memory_probe_exclude_from_all",
}

SOURCE_TO_EXECUTABLE_STEM: dict[str, str] = {
    "nikon_he_tests.cpp": "nikon_he_codec_tests",
    "raw_smoke.cpp": "raw_smoke",
    "highlight_regression.cpp": "highlight_regression",
}

APPLE_ONLY_TEST_SOURCES = {
    "analog_engine_metal_parity_tests.mm",
    "analog_engine_metal_roi_parity_tests.mm",
    "coreml_gpu_placement_tests.cpp",
    "display_image_decode_count_tests.cpp",
    "display_image_tests.cpp",
    "hdr_image_tests.mm",
    "metal_lut_bounds_tests.mm",
    "metal_lut_init_retry_tests.mm",
    "metal_wave3a_gpu_tests.mm",
    "metal_workspace_tests.mm",
    "noise_aware_sharpen_metal_failure_tests.mm",
    "rendered_dng_imageio_tests.mm",
}
WINDOWS_ONLY_TEST_SOURCES = {
    "analog_engine_d3d11_parity_tests.cpp",
    "d3d11_shader_tests.cpp",
}
ANDROID_DEVICE_ONLY_TEST_SOURCES = {
    "analog_engine_gles_parity_tests.cpp",
}
PORTABLE_HDR_ONLY_TEST_SOURCES = {
    "hdr_portable_tests.cpp",
}
LIBRAW_SOURCE_ONLY_TEST_SOURCES = {
    "sony_arw6_bounds_tests.cpp",
}
AI_DENOISE_ONLY_TEST_SOURCES = {
    "ai_session_memory_tests.cpp",
    "coreml_gpu_placement_tests.cpp",
}
AI_PACKAGE_ONLY_TEST_SOURCES = {
    "dualdn_directml_tests.cpp",
    "dualdn_native_tests.cpp",
    "dualdn_session_tests.cpp",
}
AI_MODEL_ONLY_TEST_SOURCES = {
    "dualdn_onnx_tests.cpp",
}
GLSLANG_ONLY_TEST_SOURCES = {
    "gles_hdr_gpu_tests.cpp",
    "gles_photo_pixel_tests.cpp",
    "gles_renderer_retry_tests.cpp",
    "gles_wave3c_gpu_tests.cpp",
}


def parse_cmake_cache(build_dir: Path) -> dict[str, str]:
    cache_path = build_dir / "CMakeCache.txt"
    if not cache_path.is_file():
        return {}
    values: dict[str, str] = {}
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")):
            continue
        if "=" not in line:
            continue
        key_type, val = line.split("=", 1)
        key = key_type.split(":", 1)[0]
        values[key] = val
    return values


def _cache_truthy(cache: dict[str, str], key: str) -> bool:
    return cache.get(key, "").upper() in {"ON", "TRUE", "1", "YES"}


def resolve_ctest_config(cache: dict[str, str], explicit_config: str | None = None) -> str | None:
    if explicit_config:
        return explicit_config
    config_types = cache.get("CMAKE_CONFIGURATION_TYPES", "").strip()
    generator = cache.get("CMAKE_GENERATOR", "").strip()
    is_multi_config = (
        bool(config_types)
        or generator.startswith("Visual Studio")
        or generator in {"Xcode", "Ninja Multi-Config"}
    )
    if not is_multi_config:
        return None
    configs = [item.strip() for item in config_types.split(";") if item.strip()]
    if "Release" in configs or not configs:
        return "Release"
    return configs[0]


def load_ctest_json(build_dir: Path, ctest_bin: str = "ctest", config: str | None = None) -> dict:
    if config is None:
        config = resolve_ctest_config(parse_cmake_cache(build_dir))
    cmd = [ctest_bin, "--test-dir", str(build_dir)]
    if config:
        cmd.extend(["-C", config])
    cmd.append("--show-only=json-v1")
    output = subprocess.check_output(
        cmd,
        text=True,
        encoding="utf-8",
    )
    return json.loads(output)


_PACKED_ENV_RE = re.compile(r";[A-Za-z_][A-Za-z0-9_]*=")


def test_labels(entry: dict) -> set[str]:
    for prop in entry.get("properties", []):
        if prop.get("name") == "LABELS":
            return set(prop.get("value") or [])
    return set()


def test_environment(entry: dict) -> list[str]:
    for prop in entry.get("properties", []):
        if prop.get("name") == "ENVIRONMENT":
            return list(prop.get("value") or [])
    return []


def test_timeout(entry: dict) -> float | None:
    for prop in entry.get("properties", []):
        if prop.get("name") == "TIMEOUT":
            return float(prop.get("value"))
    return None


def is_skip_placeholder(entry: dict) -> bool:
    """Whether a CTest is lutools' inline placeholder for a check whose tool is missing.

    When glslangValidator is missing, lutools/CMakeLists.txt registers under the real test's name exactly
    `<python> -c "import sys; print('SKIP <name>: <reason>'); sys.exit(<code>)"` with SKIP_RETURN_CODE
    <code>. It prints one line and exits. Anything else, such as running a script through runpy or exiting
    with another code, is not a placeholder and needs a TIMEOUT.
    """
    command = entry.get("command") or []
    skip_code = next(
        (prop.get("value") for prop in entry.get("properties", []) if prop.get("name") == "SKIP_RETURN_CODE"),
        None,
    )
    if skip_code is None or len(command) != 3 or command[1] != "-c":
        return False
    name = re.escape(entry.get("name", ""))
    code = re.fullmatch(rf"import sys; print\('SKIP {name}: [^'\\\n]*'\); sys\.exit\((\d+)\)", command[2])
    return bool(code) and int(code.group(1)) == int(skip_code)


def test_executable_stem(entry: dict) -> str | None:
    cmd = entry.get("command") or []
    if not cmd:
        return None
    return Path(cmd[0]).stem


def validate_ctest_inventory(
    data: dict,
    ci_label: str | None = None,
    platform: str | None = None,
    tests_dir: Path | None = None,
    ai_enabled: bool = False,
    ai_package_present: bool | None = None,
    ai_model_present: bool | None = None,
    portable_hdr_enabled: bool | None = None,
    libraw_source_present: bool | None = None,
    glslang_available: bool | None = None,
) -> list[str]:
    errors: list[str] = []
    tests = data.get("tests")
    if not isinstance(tests, list) or not tests:
        return ["ctest --show-only=json-v1 returned no tests"]

    if ci_label is not None and ci_label not in REQUIRED_UNLESS_EXCLUDED:
        return [f"Unknown CI label: {ci_label}"]

    ci_count = 0
    observed_names: set[str] = set()
    observed_stems: set[str] = set()
    for entry in tests:
        name = entry.get("name", "<unnamed>")
        observed_names.add(name)
        labels = test_labels(entry)
        if not labels:
            errors.append(f"Unlabeled CTest: {name}")
            continue
        for env_entry in test_environment(entry):
            if _PACKED_ENV_RE.search(env_entry):
                errors.append(
                    f"CTest {name} has semicolon-packed ENVIRONMENT entry {env_entry!r}; "
                    "pass each KEY=VALUE as a separate argument"
                )
        timeout_ceiling = TIMEOUT_CEILINGS.get(name)
        if timeout_ceiling is not None and not is_skip_placeholder(entry):
            timeout = test_timeout(entry)
            if timeout is None or not 0 < timeout <= timeout_ceiling:
                errors.append(
                    f"CTest {name} must set TIMEOUT to at most {timeout_ceiling:g} s (got {timeout}); "
                    "ctest's 1500 s default let a 1339 s shader compile pass"
                )
        stem = test_executable_stem(entry)
        if stem:
            observed_stems.add(stem)
        if ci_label is not None:
            has_ci = ci_label in labels
            if has_ci:
                ci_count += 1
            if not has_ci and not (labels & REQUIRED_UNLESS_EXCLUDED[ci_label]):
                errors.append(
                    f"CTest {name} is missing {ci_label} and has no exclusion label "
                    f"(labels={sorted(labels)})"
                )
            forbidden = labels & FORBIDDEN_ON_CI[ci_label]
            if has_ci and forbidden:
                errors.append(
                    f"CTest {name} carries forbidden label(s) {sorted(forbidden)} "
                    f"alongside {ci_label}"
                )
            if ci_label in {"ci_macos_arm64", "ci_macos_x86_64"} and name in MACOS_COREML_HW_TESTS:
                if has_ci:
                    errors.append(
                        f"CTest {name} requires a physical Apple Silicon GPU (Core ML) and "
                        f"must not carry {ci_label}; run via {MACOS_COREML_HW_GATE_CMD}"
                    )
                if "hw_gpu" not in labels:
                    errors.append(
                        f"CTest {name} must carry hw_gpu on macOS so hosted CI excludes it explicitly"
                    )

    if ci_label is not None and ci_count == 0:
        errors.append(f"Zero CTests carry CI label {ci_label}")

    if ci_label in {"ci_macos_arm64", "ci_macos_x86_64"}:
        expected_hw_ai: list[str] = []
        if ai_enabled:
            expected_hw_ai.extend(MACOS_COREML_HW_AI_TESTS)
        if ai_enabled and ai_package_present:
            expected_hw_ai.extend(MACOS_COREML_HW_PACKAGE_TESTS)
        for req_name in expected_hw_ai:
            if req_name not in observed_names:
                errors.append(
                    f"Expected Core ML hardware CTest {req_name} is missing from "
                    "ctest --show-only=json-v1 (must be registered with hw_gpu, not absent)"
                )

    if tests_dir is not None and observed_stems:
        if portable_hdr_enabled is None:
            portable_hdr_enabled = platform != "macos"
        if libraw_source_present is None:
            libraw_source_present = platform == "windows"
        if glslang_available is None:
            glslang_available = platform != "windows"
        on_disk = sorted(
            p.name
            for suffix in (".cpp", ".mm")
            for p in tests_dir.glob(f"*{suffix}")
        )
        for fname in on_disk:
            if fname in NON_CTEST_OR_HELPER_SOURCES:
                continue
            if platform == "macos" and fname in WINDOWS_ONLY_TEST_SOURCES:
                continue
            if platform == "windows" and fname in APPLE_ONLY_TEST_SOURCES:
                continue
            if fname in ANDROID_DEVICE_ONLY_TEST_SOURCES:
                continue
            if not portable_hdr_enabled and fname in PORTABLE_HDR_ONLY_TEST_SOURCES:
                continue
            if not libraw_source_present and fname in LIBRAW_SOURCE_ONLY_TEST_SOURCES:
                continue
            if not ai_enabled and fname in AI_DENOISE_ONLY_TEST_SOURCES:
                continue
            if not (ai_enabled and (ai_package_present if ai_package_present is not None else True)) and fname in AI_PACKAGE_ONLY_TEST_SOURCES:
                continue
            if not (ai_enabled and (ai_model_present if ai_model_present is not None else True)) and fname in AI_MODEL_ONLY_TEST_SOURCES:
                continue
            if not glslang_available and fname in GLSLANG_ONLY_TEST_SOURCES:
                continue
            expected_stem = SOURCE_TO_EXECUTABLE_STEM.get(fname, Path(fname).stem)
            if expected_stem not in observed_stems:
                errors.append(
                    f"Test source lutools/tests/{fname} (expected target {expected_stem}) "
                    f"has no active CTest command in ctest --show-only=json-v1"
                )

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, help="Configured CMake build directory")
    parser.add_argument("--json", type=Path, help="Pre-captured ctest --show-only=json-v1 JSON file")
    parser.add_argument("--ci-label", choices=sorted(REQUIRED_UNLESS_EXCLUDED), help="CI label to verify")
    parser.add_argument("--platform", choices=("macos", "windows", "linux"), help="Host platform for source check")
    parser.add_argument("--ai-enabled", action="store_true", help="Expect SONY2FUJI_ENABLE_AI_DENOISE=ON test targets")
    parser.add_argument(
        "--ai-package-enabled",
        action="store_true",
        help="Expect RAWLAB_DUALDN_TEST_PACKAGE-gated CTests to be registered",
    )
    parser.add_argument(
        "--notice-log",
        type=Path,
        help="Write the observed macOS Core ML hardware-exclusion notice to this file",
    )
    parser.add_argument(
        "--write-step-summary",
        action="store_true",
        help="Append the observed macOS Core ML hardware-exclusion notice to GITHUB_STEP_SUMMARY",
    )
    parser.add_argument("--skip-orphan-check", action="store_true", help="Skip lutools/tests/*.{cpp,mm} source check")
    parser.add_argument("--ctest-bin", default="ctest", help="Path to ctest executable")
    parser.add_argument("--config", help="CMake configuration for multi-config generators (auto-detected if omitted)")
    args = parser.parse_args(argv)

    if bool(args.build_dir) == bool(args.json):
        parser.error("Specify exactly one of --build-dir or --json")

    cache: dict[str, str] = {}
    if args.json:
        data = json.loads(args.json.read_text(encoding="utf-8"))
    else:
        cache = parse_cmake_cache(args.build_dir)
        config = resolve_ctest_config(cache, args.config)
        data = load_ctest_json(args.build_dir, args.ctest_bin, config=config)

    cache_ai_enabled = _cache_truthy(cache, "SONY2FUJI_ENABLE_AI_DENOISE")
    cache_ai_package_present = bool(cache.get("RAWLAB_DUALDN_TEST_PACKAGE", "").strip())
    ai_enabled = args.ai_enabled or cache_ai_enabled
    ai_package_present = (
        True
        if args.ai_package_enabled
        else (cache_ai_package_present if cache else None)
    )
    ai_model_present = bool(cache.get("RAWLAB_DUALDN_TEST_MODEL", "").strip()) if cache else None
    portable_hdr = _cache_truthy(cache, "SONY2FUJI_TEST_PORTABLE_HDR") if "SONY2FUJI_TEST_PORTABLE_HDR" in cache else None
    libraw_src = cache.get("SONY2FUJI_TEST_LIBRAW_SOURCE", "")
    libraw_source_present = (Path(libraw_src) / "src/decoders/sony_arw6.cpp").is_file() if libraw_src else (False if cache else None)
    raw_glslang = cache.get("RAWLAB_GLSLANG", "").strip()
    glslang_available = (
        bool(raw_glslang and not raw_glslang.endswith("-NOTFOUND"))
        if "RAWLAB_GLSLANG" in cache
        else None
    )

    tests_dir = None if args.skip_orphan_check else LUTOOLS_TESTS_DIR
    errors: list[str] = []
    if cache:
        if args.ai_enabled and not cache_ai_enabled:
            errors.append(
                "--ai-enabled was required, but CMakeCache.txt has SONY2FUJI_ENABLE_AI_DENOISE != ON"
            )
        if args.ai_package_enabled and not cache_ai_package_present:
            errors.append(
                "--ai-package-enabled was required, but CMakeCache.txt has empty RAWLAB_DUALDN_TEST_PACKAGE"
            )
    errors.extend(
        validate_ctest_inventory(
            data,
            ci_label=args.ci_label,
            platform=args.platform,
            tests_dir=tests_dir,
            ai_enabled=ai_enabled,
            ai_package_present=ai_package_present,
            ai_model_present=ai_model_present,
            portable_hdr_enabled=portable_hdr,
            libraw_source_present=libraw_source_present,
            glslang_available=glslang_available,
        )
    )
    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1

    tests = data["tests"]
    if args.ci_label:
        selected = sum(1 for t in tests if args.ci_label in test_labels(t))
        print(f"PASS: {len(tests)} CTest(s) verified ({selected} selected by -L ^{args.ci_label}$)")
        observed_hw_ai: list[str] = []
        if args.ci_label in {"ci_macos_arm64", "ci_macos_x86_64"}:
            observed_hw_ai = [
                name for name in MACOS_COREML_HW_TESTS
                if any(
                    t.get("name") == name
                    and "hw_gpu" in test_labels(t)
                    and args.ci_label not in test_labels(t)
                    for t in tests
                )
            ]
        if (args.notice_log or args.write_step_summary) and not observed_hw_ai:
            print(
                "FAIL: --notice-log/--write-step-summary requested, but no registered and "
                f"hw_gpu-excluded Core ML hardware CTests were observed for {args.ci_label}",
                file=sys.stderr,
            )
            return 1
        if observed_hw_ai:
            joined = ", ".join(observed_hw_ai)
            notice = (
                "NOT APPLICABLE ON HOSTED MACOS (no physical Apple Silicon GPU): "
                f"observed registered and excluded from {args.ci_label} via hw_gpu: {joined} — "
                f"run on a real Apple Silicon Mac via `{MACOS_COREML_HW_GATE_CMD}` "
                "(mandatory pre-release gate)."
            )
            print(notice)
            if args.notice_log:
                args.notice_log.parent.mkdir(parents=True, exist_ok=True)
                args.notice_log.write_text(notice + "\n", encoding="utf-8")
            if args.write_step_summary and os.environ.get("GITHUB_STEP_SUMMARY"):
                bullet_lines = "\n".join(f"- `{name}`" for name in observed_hw_ai)
                summary_block = (
                    "### Core ML AI Hardware Gate (Not Applicable on Hosted macOS)\n\n"
                    f"Verified registered in CTest with `hw_gpu` and excluded from `{args.ci_label}` "
                    "because hosted macOS arm64 VMs have no physical GPU "
                    "(**not applicable on hosted machines** / 托管机器上不适用):\n\n"
                    f"{bullet_lines}\n\n"
                    "Run them on a real Apple Silicon Mac before release:\n\n"
                    "```bash\n"
                    f"{MACOS_COREML_HW_GATE_CMD}\n"
                    "```\n"
                )
                with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as stream:
                    stream.write(summary_block)
    else:
        print(f"PASS: {len(tests)} CTest(s) verified with valid LABELS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
