# RawLab Opaque-Box E2E & Benchmark Suite (`TEST_READY.md`)

**Branch / Baseline**: `feature/e2e-perf-suite` (branched from `origin/development @ 1b2a7ca0c555f549b7626749c33886335948b074`)  
**Scope**: Complete opaque-box E2E verification (`236` cases across Tiers 1–4, Features `F01`–`F20`) and reproducible before/after performance benchmarking for Tier 0 / Tier 1 / Tier 2 / Architectural Refactoring (`M1`–`M6`).  
**Infrastructure Reference**: [tests/e2e_perf/TEST_INFRA.md](tests/e2e_perf/TEST_INFRA.md) · [tests/e2e_perf/catalog.py](tests/e2e_perf/catalog.py) · [tests/e2e_perf/phase.py](tests/e2e_perf/phase.py)

---

## 1. Test Runner & Benchmark Commands

### E2E Baseline Verification (`1b2a7ca0c` / Pre-Optimization)
Executes all `236` real opaque-box probes across Tiers 1–4. `PARITY_ALWAYS` cases must `PASS`; `POST_OPT_STRICT` cases run their real probes, record telemetry, and fail as strict `XFAIL` (`0 FAIL`, `0 XPASS`, `0 ERROR`):

```bash
python3 -m tests.e2e_perf --phase baseline --build-dir lutools/build-macos --tiers 1,2,3,4
```

### E2E Post-Optimization Acceptance (`M6` Gate)
Disables `xfail` completely and requires every `PARITY_ALWAYS` and `POST_OPT_STRICT` case to `PASS` across local macOS, remote Windows (`--win-profiles 207,125`), and reachable mobile targets:

```bash
python3 -m tests.e2e_perf --phase post_opt --build-dir lutools/build-macos --tiers 1,2,3,4 --win-profiles 207,125
```

Add `--require-all-hw` when physical Android and iOS devices are attached to enforce zero `PENDING_HW` gates.

### Filtering & Listing
```bash
python3 -m tests.e2e_perf --list-cases --tiers all
python3 -m tests.e2e_perf --phase baseline --build-dir lutools/build-macos --tiers 3,4
python3 -m tests.e2e_perf --phase baseline --build-dir lutools/build-macos --tiers 1,2 --feature F01,F15
```

### CI Contracts & Spec Gates (Ubuntu `contracts` Safe, Zero Native Binaries)
```bash
python3 -m pytest -v -W error tests/e2e_perf/test_e2e_contracts.py
python3 scripts/specs/generate.py --check
python3 scripts/ci/check_ctest_inventory.py --build-dir lutools/build-macos --platform macos
python3 -m pytest -v scripts/ci/test_python_discovery.py scripts/ci/test_repo_paths.py scripts/ci/test_doc_links.py scripts/ci/test_mac_shell_hygiene.py scripts/ci/test_apple_shell_ownership.py scripts/ci/test_single_param_channel.py scripts/ci/test_adjustment_fields_spec.py scripts/ci/test_edit_records.py
```

### Reproducible Before/After Benchmarks (`bench/`)
```bash
bash tests/e2e_perf/bench/build_bench.sh
python3 -m tests.e2e_perf bench --target mac --mode baseline --json-out .cache/tmp/e2e_perf/mac_bench.json
python3 -m tests.e2e_perf bench --target win --profile 207 --mode baseline
python3 -m tests.e2e_perf bench --target win --profile 125 --mode baseline
bash tests/e2e_perf/bench/run_mobile_baseline.sh
```

Captured `1b2a7ca0c` BEFORE baseline artifacts: [before_baseline_1b2a7ca0c.md](tests/e2e_perf/bench/before_baseline_1b2a7ca0c.md) and [before_baseline_1b2a7ca0c.json](tests/e2e_perf/bench/before_baseline_1b2a7ca0c.json).

---

## 2. Coverage Summary

| Tier / Category | Cases | Suite Modules | Baseline Verification (`1b2a7ca0c`, Mac local) |
|---|---:|---|---|
| 1. Feature Coverage | 100 | [T0/M1](tests/e2e_perf/suites/suite_tier1_t0_m1.py) · [CPU/M2](tests/e2e_perf/suites/suite_tier1_cpu_m2.py) · [GPU/M3](tests/e2e_perf/suites/suite_tier1_gpu_m3.py) · [Arch/M4](tests/e2e_perf/suites/suite_tier1_arch_m4.py) · [CLI/M5](tests/e2e_perf/suites/suite_tier1_cli_m5.py) | `51 PASS`, `42 XFAIL`, `2 PENDING_HW`, `5 PENDING_ENV`, `0 FAIL`, `0 XPASS` |
| 2. Boundary & Corner | 100 | [T0/M1](tests/e2e_perf/suites/suite_tier2_t0_m1.py) · [CPU/M2](tests/e2e_perf/suites/suite_tier2_cpu_m2.py) · [GPU/M3](tests/e2e_perf/suites/suite_tier2_gpu_m3.py) · [Arch/M4](tests/e2e_perf/suites/suite_tier2_arch_m4.py) · [CLI/M5](tests/e2e_perf/suites/suite_tier2_cli_m5.py) | `79 PASS`, `18 XFAIL`, `1 PENDING_HW`, `2 PENDING_ENV`, `0 FAIL`, `0 XPASS` |
| 3. Cross-Feature | 24 | [Pairwise Suite](tests/e2e_perf/suites/suite_tier3_pairwise.py) | `1 PASS`, `22 XFAIL`, `1 PENDING_ENV`, `0 FAIL`, `0 XPASS` |
| 4. Real-World Application | 12 | [Workloads Suite](tests/e2e_perf/suites/suite_tier4_workloads.py) | `2 PASS`, `9 XFAIL`, `1 PENDING_ENV`, `0 FAIL`, `0 XPASS` |
| **Total** | **236** | All suites registered in [pytest_e2e.ini](tests/e2e_perf/pytest_e2e.ini) & [catalog.py](tests/e2e_perf/catalog.py) | **`133 PASS`, `91 XFAIL`, `3 PENDING_HW`, `9 PENDING_ENV`, `0 FAIL`, `0 XPASS`** |

---

## 3. Feature Checklist (`F01`–`F20` across Tiers 1–4)

| Feature | Milestone | Description | Tier 1 | Tier 2 | Tier 3 (Pairwise) | Tier 4 (Workloads) |
|---|---|---|---|---|---|---|
| `F01` | M1 | `basicToneFieldCache_` EV/WB decoupling & parity | `T1-F01-01..05` | `T2-F01-01..05` | `T3-01`, `T3-02`, `T3-03` | `T4-01` |
| `F02` | M1 | Android HDR direct native Bitmap / `AHardwareBuffer` output | `T1-F02-01..05` | `T2-F02-01..05` | `T3-04` | `T4-09` |
| `F03` | M1 | Mac conditional clipping mask (`PreviewStatistics.analyze`) | `T1-F03-01..05` | `T2-F03-01..05` | `T3-03` | `T4-07` |
| `F04` | M1 | Desktop/CLI `GpuMode::Auto` & MCP persistent worker reuse | `T1-F04-01..05` | `T2-F04-01..05` | `T3-05`, `T3-06` | `T4-01`, `T4-02`, `T4-05` |
| `F05` | M2 | C5 wavelet parallel tiles & ARM64 Legacy `filterWorking` | `T1-F05-01..05` | `T2-F05-01..05` | `T3-07`, `T3-08` | `T4-02` |
| `F06` | M2 | Cross-stage CPU strip-mining, `applyPhotoLook`, `ToneCurve` 1D LUT | `T1-F06-01..05` | `T2-F06-01..05` | `T3-09`, `T3-10` | `T4-02`, `T4-05` |
| `F07` | M2 | Google Highway SIMD & 3rd-party SIMD (`libultrahdr`/`lcms2`/`lensfun`) | `T1-F07-01..05` | `T2-F07-01..05` | `T3-09`, `T3-11` | `T4-02`, `T4-03` |
| `F08` | M2 | Remaining CPU ST loops, HDR copies/locks & mobile LibRaw | `T1-F08-01..05` | `T2-F08-01..05` | `T3-12`, `T3-13` | `T4-02`, `T4-03` |
| `F09` | M2 | Global thread-pool unification & bounded concurrency | `T1-F09-01..05` | `T2-F09-01..05` | `T3-07`, `T3-12` | `T4-03`, `T4-11` |
| `F10` | M3 | GPU guidance fields, `chromaDenoise` & unified `ComputeContext` | `T1-F10-01..05` | `T2-F10-01..05` | `T3-01`, `T3-05`, `T3-14` | `T4-01`, `T4-02`, `T4-08` |
| `F11` | M3 | Metal zero-copy `rawCache_` & precompiled shader caches | `T1-F11-01..05` | `T2-F11-01..05` | `T3-14`, `T3-15`, `T3-16` | `T4-01`, `T4-07` |
| `F12` | M3 | End-of-pipeline GPU geometry, crop, sharpening & RGBA8 dither | `T1-F12-01..05` | `T2-F12-01..05` | `T3-10`, `T3-15`, `T3-17` | `T4-01`, `T4-02` |
| `F13` | M3 | Full HDR GPU pipeline & C5 6-level compute shaders | `T1-F13-01..05` | `T2-F13-01..05` | `T3-04`, `T3-08`, `T3-11`, `T3-18` | `T4-03` |
| `F14` | M3 | AI DualDn GPU `isp.onnx` double-buffered pipeline & single demosaic | `T1-F14-01..05` | `T2-F14-01..05` | `T3-13`, `T3-18`, `T3-19` | `T4-03` |
| `F15` | M4 | Unified persistence (`gui_store` + 3-format migration + OS locks) | `T1-F15-01..05` | `T2-F15-01..05` | `T3-06`, `T3-20`, `T3-21` | `T4-05`, `T4-06` |
| `F16` | M4 | `RawLabKit` & camera stack consolidation + spec reconciliation | `T1-F16-01..05` | `T2-F16-01..05` | `T3-20`, `T3-22` | `T4-05`, `T4-06`, `T4-07`, `T4-12` |
| `F17` | M4 | `pipeline.cpp` decomposition, unified SDR/HDR C ABI & binary params | `T1-F17-01..05` | `T2-F17-01..05` | `T3-02`, `T3-22` | `T4-01`, `T4-03`, `T4-05` |
| `F18` | M5 | Zero-copy display (`IOSurface`/DXGI/`HardwareBuffer`) & 1:1 viewport tiling | `T1-F18-01..05` | `T2-F18-01..05` | `T3-16`, `T3-17`, `T3-23` | `T4-01`, `T4-07` |
| `F19` | M5 | 4-platform 3-stage batch export pipeline (`decode \|\| gpu \|\| encode`) | `T1-F19-01..05` | `T2-F19-01..05` | `T3-19`, `T3-21`, `T3-24` | `T4-04` |
| `F20` | M5 | Client UI state decomposition (WPF `MainWindow` & Apple `@Observable`) | `T1-F20-01..05` | `T2-F20-01..05` | `T3-23`, `T3-24` | `T4-01`, `T4-07`, `T4-10` |

---

## 4. Environment & Hardware Reachability Notes (`PENDING_HW` / `PENDING_ENV`)

- **Local macOS Host (Apple Silicon Metal + CoreML + CLI + MCP + Mac/iOS Sim + Android Host Gradle/NDK)**: Executed genuinely end-to-end across all reachable paths (`224` local cases executed: `133 PASS`, `91 XFAIL`). User data under `$HOME/Library/Application Support/RawLab` remains completely untouched via `RAWLAB_APPDATA_ROOT` / `CFFIXED_USER_HOME` / isolated `--data-dir` directories.
- **Physical Android & iOS Hardware (`PENDING_HW`)**:
  - `T1-F02-05`, `T1-F11-04`, and `T2-F02-05` probe `adb` on ports `5039` / `5037`; when no physical Android device is attached, they emit `PENDING_HW` cleanly rather than fabricating a pass (while `T4-09` runs host Gradle unit tests, `jni-session-lock.sh`, `ndk-compile.sh`, and `hdr-display` before gating on physical device hardware).
  - `T4-10` runs all 7 core iOS scripts, `swift test` (`RawLabKitTests`), and `xcodebuild -sdk iphonesimulator build-for-testing`, and records `xcrun devicectl list devices` status for physical iPhone reachability.
- **Remote Windows Profiles (`PENDING_ENV` when `--win-profiles` is omitted)**:
  - `T1-F10-05`, `T1-F11-05`, `T1-F19-04`, `T1-F20-02`, `T1-F20-05`, `T2-F10-04`, `T2-F20-03`, `T3-24`, and `T4-08` emit explicit `PENDING_ENV` when `--win-profiles` is not specified, while host C ABI and `d3d11_shader_cache` CTest checks still run locally where applicable.
  - Passing `--win-profiles 207,125` in M6 dispatches remote WARP (`207`) and hardware D3D11 + DirectML RTX 4090 D (`125`) verification via `RawLabWindows/build-remote.py` in isolated `C:/RawLabBuild/...` workspaces.

---

## 5. CI Contract Compliance

- Only [tests/e2e_perf/test_e2e_contracts.py](tests/e2e_perf/test_e2e_contracts.py) matches `test_*.py`, keeping root `python -m pytest -v` on Ubuntu `contracts` CI green with zero native binaries (`scripts/ci/test_python_discovery.py`).
- All E2E suite modules follow `suites/suite_*.py` collected strictly via [tests/e2e_perf/pytest_e2e.ini](tests/e2e_perf/pytest_e2e.ini).
- `test_all_tiers_catalog_suite_bijection` enforces 1:1 AST bijection, `suite_file` placement, `@pytest.mark` tier/feature/policy/hardware tags, and `strict_gate` / `require_hw` pairing across all `236` cases under `-W error`.
- Zero workstation home paths exist in tracked files (`scripts/ci/test_repo_paths.py`), all relative Markdown links resolve inside the repo (`scripts/ci/test_doc_links.py`), and [AGENTS.md](AGENTS.md), [pyproject.toml](pyproject.toml), [ci.yml](.github/workflows/ci.yml), and [adjustment-fields-v1.json](Shared/specs/adjustment-fields-v1.json) `divergence_policy` remain untouched.
