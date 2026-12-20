# RawLab Opaque-Box E2E & Benchmark Test Infrastructure (`TEST_INFRA.md`)

**Scope**: Opaque-box end-to-end verification and reproducible before/after performance benchmarking for RawLab Tier 0 / Tier 1 / Tier 2 / Architectural Refactoring (`F01`–`F20`), compliant with [AGENTS.md](../../AGENTS.md), [pyproject.toml](../../pyproject.toml), and [ci.yml](../../.github/workflows/ci.yml).

---

## 1. Directory Layout (`tests/e2e_perf/`)

```text
tests/e2e_perf/
├── __init__.py
├── __main__.py                 # `python3 -m tests.e2e_perf` unified CLI & `bench` dispatcher
├── pytest_e2e.ini              # python_files = suite_*.py, python_classes = Test*, markers
├── TEST_INFRA.md               # This document
├── test_e2e_contracts.py       # Pure-Python CI contract gate (`python3 -m pytest -v` safe)
├── catalog.py                  # Declarative registry of 236 opaque-box cases (100 T1 + 100 T2 + 24 T3 + 12 T4)
├── config.py                   # Resolves repo_root, common_root, build_dir, `.cache/shared/`, fixtures, `.cache/tmp/e2e_perf/`
├── phase.py                    # Two-phase policy engine (`PARITY_ALWAYS` vs `POST_OPT_STRICT`) & `PENDING_HW`/`PENDING_ENV`
├── reporters.py                # Emits `e2e_report.json`, `e2e_report.md`, and `junit.xml` in `.cache/tmp/e2e_perf/reports/`
├── drivers/
│   ├── __init__.py
│   ├── cli_driver.py           # Subprocess wrapper for `sony2fuji` CLI (`--json` envelope + `/usr/bin/time -l` RSS)
│   ├── mcp_driver.py           # Persistent stdio JSON-RPC `rawlab_mcp` client + executable `--cli` spy spawn counter
│   ├── cabi_probe.cpp          # Opaque-box C++17 probe compiled on demand into `.cache/tmp/e2e_perf/bin/cabi_probe`
│   ├── cabi_driver.py          # On-demand builder & JSON runner for `cabi_probe`
│   ├── mac_probe.swift         # Swift/AppKit/Observation probe compiled on demand via `RawLabMac/tests/lib/compile.sh`
│   ├── client_runners.py       # Isolated wrappers for Mac, iOS, Android, Windows remote, and spec checks
│   └── image_oracle.py         # Pixel decoding, RMSE/PSNR/max_diff, FNV-1a-64, SHA-256, GainMap/XMP/EXIF inspection
├── bench/
│   ├── build_bench.sh          # Builds `rawlab_perf_driver`, `denoise_cache_benchmark`, `mac_perf_bench`
│   ├── rawlab_perf_driver.cpp  # C ABI latency/RSS benchmark driver (`per_photo_backends` in `b4_batch`)
│   ├── MacPerfBench.swift      # Swift `RenderEngine`/`PreviewStatistics`/`BatchExportModel` benchmark (`RAWLAB_HAS_CLIPPING_FLAG`)
│   ├── mcp_bench.py            # Isolated MCP stdio benchmark (`render_preview` warm-reuse check in `--mode strict`)
│   ├── run_mac_baseline.py     # macOS B1-B8 + micro-benchmarks runner
│   ├── run_windows_baseline.py # Remote Windows (`--profile 207|125`) benchmark runner
│   ├── run_mobile_baseline.sh  # Android Gradle/JNI/NDK/AVD + iOS Simulator runner
│   ├── generate_baseline_report.py
│   ├── before_baseline_1b2a7ca0c.json
│   └── before_baseline_1b2a7ca0c.md
└── suites/
    ├── __init__.py
    ├── conftest.py             # Pytest CLI options, session/function fixtures, telemetry & report hooks
    └── suite_*.py              # Tier 1-4 opaque-box E2E test modules (collected only via `pytest_e2e.ini`)
```

---

## 2. Two-Phase Execution Policy (`--phase baseline|post_opt`)

Every case in [catalog.py](catalog.py) declares an explicit `phase_policy`:

1. **`PARITY_ALWAYS`**: Correctness, pixel/color parity, CLI/MCP protocol schemas, error/boundary rejection, file locking, legacy schema compatibility, and CI contracts. **Must `PASS` in both `--phase baseline` and `--phase post_opt`.**
2. **`POST_OPT_STRICT`**: Strict R1–R3 post-optimization requirements (e.g., `basicToneFieldCache_` EV/WB drag speedup, Android direct native HDR output, Mac `includeClipping: false` skipping mask allocation, desktop `GpuMode::Auto` default + MCP persistent worker reuse, GPU `Force` guidance/geometry/dither/C5/HDR support, GPU `isp.onnx` + single demosaic, unified persistence migration & O(1) commit latency, binary param channel, `@Observable` selective invalidation).

Runtime behavior in [phase.py](phase.py):
- **`--phase baseline`** (unless `--fail-on-strict` is passed):
  - `PARITY_ALWAYS` cases run normally and must `PASS`.
  - `POST_OPT_STRICT` cases **execute their real opaque-box probe** and record real telemetry (`elapsed_ms`, `spawn_count`, `rss_mib`, `backend`, etc.). Failure on baseline produces `XFAIL` (honestly recorded pre-optimization gap, never a fake `PASS` or silent skip). Unexpected pass produces `XPASS` and fails hard (`XPASS(strict=True)`).
- **`--phase post_opt`** (or `--fail-on-strict`):
  - `xfail` is completely disabled; every `PARITY_ALWAYS` and `POST_OPT_STRICT` test must `PASS`.

---

## 3. Hardware & Environment Reachability Honesty (`PENDING_HW` / `PENDING_ENV`)

- Unattached physical mobile hardware (`adb` physical Android device or physical iOS device via `xcrun devicectl`) emits an explicit `PENDING_HW` telemetry entry (including device-probe stdout) instead of a fake `PASS` or silent skip. Passing `--require-all-hw` turns any `PENDING_HW` gate into a hard `FAIL`.
- Unrequested remote Windows execution (`--win-profiles` omitted) emits `PENDING_ENV` for Windows-only tests. Passing `--win-profiles 207,125` executes remote WARP (`207`) and RTX 4090 D (`125`) gates via isolated `C:/RawLabBuild/...` workspaces.

---

## 4. Opaque-Box Drivers & Verified Surface Corrections

All drivers operate exclusively through user-facing CLI, MCP stdio JSON-RPC, public C ABI headers ([sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h), [sony2fuji_hdr.h](../../lutools/include/sony2fuji/ffi/sony2fuji_hdr.h), [gui_store.h](../../lutools/include/sony2fuji/gui_store.h)), or native client build/test runners:

- **`CabiDriver` (`drivers/cabi_probe.cpp` + `drivers/cabi_driver.py`)**:
  - Compiled on demand into `.cache/tmp/e2e_perf/bin/cabi_probe` using [RawLabMac/tests/lib/compile.sh](../../RawLabMac/tests/lib/compile.sh).
  - Uses `sony2fuji_buffer` (`sony2fuji_c.h`), includes PTP/IP declarations from `sony2fuji_c.h`, and uses `sony2fuji_hdr_export_jpeg_with_session` / `sony2fuji_hdr_export_proraw_json` (`sony2fuji_hdr.h`).
  - Future M4/M5 binary-parameter and unified-session probes are `#ifdef`-guarded in `cabi_probe.cpp`, returning `{"supported": false, "status": 2, "reason": "symbol_absent_in_header"}` cleanly before M4/M5 lands.
- **`CliDriver` (`drivers/cli_driver.py`)**:
  - Wraps `sony2fuji` legacy and `--json` envelope commands, measuring wall time and per-process peak RSS (`/usr/bin/time -l` on macOS).
  - Note: `sony2fuji` CLI has no `--gpu` flag; CPU (`Off`) vs `Auto`/`Force` comparisons run via `cabi_probe` (`T1-F04-02`), while CLI tests validate default `Auto` execution.
- **`McpDriverFactory` (`drivers/mcp_driver.py`)**:
  - Launches `python3 -m rawlab_mcp` over stdio JSON-RPC using an executable `--cli` spy wrapper in `.cache/tmp/e2e_perf/work/` that logs every `sony2fuji` spawn to `RAWLAB_E2E_SPAWN_LOG` with zero edits to `tools/mcp/src/`.
- **`MacProbeDriver` (`drivers/mac_probe.swift` + `drivers/client_runners.py`)**:
  - Compiled on demand via `rawlab_mac_compile_native editor-model` into `.cache/tmp/e2e_perf/bin/mac_probe`.
  - Auto-detects `-DRAWLAB_HAS_CLIPPING_FLAG` from `RawLabMac/Sources/Rendering/Engine.swift` so both `1b2a7ca0c` (1-arg `PreviewStatistics.analyze`) and post-M5 (`includeClipping: false|true`) compile cleanly.
  - Uses isolated temp directories (`--work-dir`, `RAWLAB_APPDATA_ROOT`, `CFFIXED_USER_HOME`) so `$HOME/Library/Application Support/RawLab` is never modified.
- **Asset & Fixture Resolution ([config.py](config.py))**:
  - Shared external media (`DSC06251.ARW`, 73MP ARW, 46MP NEF, CR3, X-Trans RAF, 60MP DNG, `.X3F` under `raw-reference/`, `iphone12pro-12.dng` under `proraw-hdr/`, DualDn models under `ai-models/`) resolve through `git rev-parse --path-format=absolute --git-common-dir` -> `<common_root>/.cache/shared/`.
  - `T1-F05-03` Legacy wavelet parity validates against [processing-wavelet-reference.json](../../lutools/tests/fixtures/processing-wavelet-reference.json) (`version: 1` golden pixels), and `T1-F19-01` invokes [RawLabMac/tests/export/batch-export.sh](../../RawLabMac/tests/export/batch-export.sh).

---

## 5. Canonical Commands

- **CI Contracts (Ubuntu `contracts` safe, zero native binaries)**:
  ```bash
  python3 -m pytest -v tests/e2e_perf/test_e2e_contracts.py
  python3 scripts/specs/generate.py --check
  ```
- **List Catalog Cases**:
  ```bash
  python3 -m tests.e2e_perf --list-cases --tiers 1,2
  ```
- **Run E2E Baseline (`1b2a7ca0c`)**:
  ```bash
  python3 -m tests.e2e_perf --phase baseline --build-dir lutools/build-macos --tiers 1,2,3,4
  ```
- **Run E2E Post-Opt (M6 Acceptance)**:
  ```bash
  python3 -m tests.e2e_perf --phase post_opt --build-dir lutools/build-macos --tiers 1,2,3,4 --win-profiles 207,125
  ```
- **Build & Run Reproducible Benchmarks (`bench/`, `R-PERF-2`)**:
  ```bash
  bash tests/e2e_perf/bench/build_bench.sh
  python3 -m tests.e2e_perf bench --target mac --mode baseline --json-out .cache/tmp/e2e_perf/mac_bench.json
  python3 -m tests.e2e_perf bench --target compare --help
  ```
  See [before_baseline_1b2a7ca0c.md](bench/before_baseline_1b2a7ca0c.md) for the captured `1b2a7ca0c` baseline and [scripts/perf/compare_bench.py](../../scripts/perf/compare_bench.py) for `R-PERF-2` A/B regression comparison.

---

## 6. CI Contract Guardrails

1. Only [test_e2e_contracts.py](test_e2e_contracts.py) and [test_compare_bench.py](test_compare_bench.py) use the `test_*.py` naming pattern so `python3 -m pytest -v` passes on Linux `contracts` CI without native binaries (`scripts/ci/test_python_discovery.py`). E2E suites use `suites/suite_*.py` via [pytest_e2e.ini](pytest_e2e.ini).
2. Zero workstation home paths (`/Users/<name>`, `/home/<name>`, `C:\Users\<name>`) anywhere under `tests/e2e_perf/` (`scripts/ci/test_repo_paths.py`).
3. Zero E2E files added to `lutools/tests/`, `RawLabMac/tests/`, `RawLab/tests/`, `Shared/tests/`, or `RawLabWindows/tests/` (`R-ROT-4` `test_directory_topology.py`).
4. Zero `Shared/RawLabKit/*.swift` references in any `.sh` script (`scripts/ci/test_apple_shell_ownership.py`).
5. Zero edits to [pyproject.toml](../../pyproject.toml), [ci.yml](../../.github/workflows/ci.yml), [adjustment-fields-v1.json](../../Shared/specs/adjustment-fields-v1.json) `divergence_policy`, or `scripts/ci/` contract assertions (`R-GOV-1` `test_contract_monotonicity.py`).
