# `lutools` 8-Layer Unidirectional Architecture & Decoupling Spec

> **Status**: Implemented and enforced at `origin/development` (`edd9823ce`, `PR-6A` / `PR-7`).
> **Scope**: `lutools/src/` (568 files across 8 unidirectional layers + independent `analog/` plugin).
> **Verification**: `python3 lutools/tools/verify_arch_dag_map.py --strict` (`569/569` bijection, `1485/1485` DAG-clean `#include` edges, `0` transitional exceptions) and `R-ROT-2` (`scripts/ci/test_architecture_boundaries.py`).

This document specifies the 8-layer unidirectional `#include` DAG for `lutools/src/`, the isolated `analog/` plugin boundary, the four decoupling sinks (`Sink 1..4`) that eliminated cross-directory cycles, and the complete 569-file bijection table enforced by `verify_arch_dag_map.py --strict`.

---

## 1. Architecture Overview & Layer Counts

`lutools/src/` previously held 7 flat directories with 5 cross-directory cycle clusters (`core <-> gpu`, `platform <-> core/gpu`, `core <-> ai -> gpu`, `ffi -> gpu`, and `analog -> gpu`). `PR-6A` and `PR-7` reorganized the codebase into 8 strict downward layers plus the static `analog/` plugin (`508` files total, `0` transitional exceptions):

| Layer / Module | Directory | File Count | Primary Responsibility |
| --- | --- | ---: | --- |
| **Layer 1** | `lutools/src/base/` | 35 | Allocators, thread-pool executor, cancellation, pixel buffers, SHA-256, GPU VRAM budget POD, CPU `ImageStats` |
| **Layer 2** | `lutools/src/platform/` | 7 | OS file locks, host page size, host memory admission, UTF-8 NFC normalization |
| **Layer 3** | `lutools/src/codecs/` | 69 | RAW (`LibRaw` / DNG SDK / `X3F`), raster (`display_image*`, TIFF/JPEG/PNG/XMP), and HDR/GainMap/MPF/HEIF codecs |
| **Layer 4** | `lutools/src/domain/` | 154 | Cohesive domain logic (`color`, `tone`, `geometry`, `effects`, `hdr`, `gpu_plan`, `recipe`, `store`) |
| **Layer 5** | `lutools/src/backends/` | 180 | Execution backends: `cpu_hwy` (10), `gpu/common` (40), `gpu/metal` (33), `gpu/gles` (23), `gpu/d3d11` (22), `ai` (52) |
| **Plugin** | `lutools/src/analog/` | 17 | Independent `GPL-3.0-only` static analog film & optics engine (`rawlab_analog`) |
| **Layer 6** | `lutools/src/pipeline/` | 60 | SDR (`pipeline/sdr/`, 46), HDR (`pipeline/hdr/`, 10), and Sony Wi-Fi PTP/IP tether (`pipeline/tether/`, 4) orchestration |
| **Layer 7** | `lutools/src/ffi/` | 33 | Frozen C ABI entrypoints (`sony2fuji_c.h`, `sony2fuji_hdr.h`) and exception boundaries |
| **Layer 8** | `lutools/src/cli/` | 13 | `sony2fuji` CLI & `--worker` shell consuming `lutools/include/sony2fuji/` public headers only |

---

## 2. 8-Layer Unidirectional DAG & `analog/` Plugin Contract

Every `#include` under `lutools/src/` MUST point strictly downward (same-layer or lower-ranked layer) or to public headers under `lutools/include/`. Enforced mechanically by `lutools/tools/verify_arch_dag_map.py --strict` (`TRANSITIONAL_BASELINE_EXCEPTIONS` is empty).

```mermaid
flowchart TD
    L8["Layer 8: cli/ (13)"] --> INC["include/sony2fuji/ (Public C ABI & CLI Headers)"]
    L7["Layer 7: ffi/ (33)"] --> L6["Layer 6: pipeline/ (60)"]
    L6 --> L5["Layer 5: backends/ (180: cpu_hwy, gpu, ai)"]
    L6 --> AN["Plugin: analog/ (17, analog_engine_entry.h only)"]
    L6 --> L4["Layer 4: domain/ (154)"]
    L6 --> L3["Layer 3: codecs/ (69)"]
    L5 --> L4
    L5 --> L2["Layer 2: platform/ (7)"]
    L5 --> L1["Layer 1: base/ (35)"]
    AN --> GPUC["backends/gpu/common/"]
    AN --> L1
    AN --> INC
    L4 --> L3
    L4 --> L2
    L4 --> L1
    L3 --> L2
    L3 --> L1
    L2 --> L1
    L1 --> INC
```

### 2.1 Strict Layer Dependency Matrix

| Layer / Module | Files | Allowed `#include` Targets | Explicitly Forbidden |
| --- | ---: | --- | --- |
| **Layer 1: `base/`** | 35 | `include/`, `base/`, C++17 STL / OS threads | `platform/`, `codecs/`, `domain/`, `backends/`, `analog/`, `pipeline/`, `ffi/`, `cli/`, GPU/codec SDKs |
| **Layer 2: `platform/`** | 7 | `include/`, `base/`, `platform/` | `codecs/`, `domain/`, `backends/`, `analog/`, `pipeline/`, `ffi/`, `cli/` |
| **Layer 3: `codecs/`** | 69 | `include/`, `base/`, `platform/`, `codecs/` | `domain/`, `backends/`, `analog/`, `pipeline/`, `ffi/`, `cli/` |
| **Layer 4: `domain/`** | 154 | `include/`, `base/`, `platform/`, `codecs/`, `domain/` | `backends/`, `analog/`, `pipeline/`, `ffi/`, `cli/` |
| **Layer 5: `backends/`** | 180 | `include/`, `base/`, `platform/`, `domain/`, `backends/` | `codecs/`, `analog/`, `pipeline/`, `ffi/`, `cli/` |
| **Plugin: `analog/`** | 17 | `include/`, `base/`, `backends/gpu/common/`, `analog/` | `platform/`, `codecs/`, `domain/`, `backends/{cpu_hwy,ai,gpu/{metal,gles,d3d11}}/`, `pipeline/`, `ffi/`, `cli/` |
| **Layer 6: `pipeline/`** | 60 | `include/`, `base/`, `platform/`, `codecs/`, `domain/`, `backends/`, `analog/analog_engine_entry.h`, `pipeline/` | `analog/` internal headers, `ffi/`, `cli/` |
| **Layer 7: `ffi/`** | 33 | `include/`, `base/`, `platform/`, `codecs/`, `domain/`, `pipeline/`, `ffi/` | `backends/`, `analog/`, `cli/` |
| **Layer 8: `cli/`** | 13 | `include/sony2fuji/`, `cli/` local headers, `nlohmann/` | All private `lutools/src/{base,platform,codecs,domain,backends,analog,pipeline,ffi}/` |

### 2.2 Subdirectory Topology (`codecs/`, `domain/`, `backends/`, `pipeline/`)

Every directory stays within the `R-ROT-4` 40-file cap (`scripts/ci/test_directory_topology.py`):

- `codecs/` (69): `codecs/hdr/` (16), `codecs/raster/` (24), `codecs/raw/` (29).
- `domain/` (154):
  - `domain/gpu_plan/` (7): VRAM tier planner (`gpu_execution_plan.*`, `photo_gpu_stages.*`, `stage_footprint.h`, `chroma_guided_strips.h`).
  - `domain/recipe/` (27): `edit_recipe_*`, `render_params.*`, `params_binary_tlv.*`, `adjustment_*`, `agent_*`, `bsh_diagnostics.*`, `processing_migration.*`, `analog_internal.h`.
  - `domain/store/` (27): `edit_store_*`, `gui_store_*`, `batch_journal.*`, `diagnostics.*`, `ai_model_package.*`.
  - `domain/color/` (33): `color_converter`, `dcp_*`, `camera_input_profile`, `lut_*`, `photo_{color,calibration,bw_mixer,point_color,selective_color,color_grading,gamut,log_math,lut,lut_contract,rendering}`, `white_balance.*`, `hsl_probe.*`, `scopes.*`.
  - `domain/tone/` (10): `photo_auto_adjust.*`, `photo_basic_controls_v3.*`, `photo_tone_controls.*`, `photo_tone_curve.*`, `photo_tone_math.h`, `photo_tone_curve_math.h`.
  - `domain/geometry/` (11): `photo_geometry.*`, `inspection_overlay.*`, `display_lens_correction.*`, `lens_correction.cpp`, `raw_focus_point.*`, `viewport_pyramid.*`.
  - `domain/effects/` (33): `raster_mask*`, `subject_mask_plan.*`, `object/` (4), `photo_{atmosphere,defringe,effects,film_optics,local_masks,sharpen_v2,spot_heal}.*`, `noise_model.*`, `{chroma_denoise,wavelet_denoise,wavelet_cache,wavelet_tile,denoise_tiling,eaw_denoise_impl}.h`.
  - `domain/hdr/` (6): `hdr_detail.h`, `hdr_display.h`, `hdr_look.*`, `hdr_rendering_types.h`, `hdr_pipeline_types.h`.
- `backends/` (180):
  - `backends/cpu_hwy/` (10): `simd_hwy.*`, `lut_hwy.*`, `photo_color_hwy.*`, `eaw_hwy.*`, `hdr_hwy.*`.
  - `backends/gpu/common/` (40): shared GPU interfaces (`photo_gpu.h`, `hdr_gpu.*`, `denoise.*`, `compute_denoise.*`, `eaw_gpu.*`, `lut_gpu*`), allocators/policies (`d3d11_allocator.*`, `dxgi_adapter_policy.*`, `metal_texture_limits.h`, `metal_library_loader.h`), band planners, and shared `*shader*.h`.
  - `backends/gpu/metal/` (33): `metal_*`, `photo_metal_shaders.h`, `metal_stats.*`.
  - `backends/gpu/gles/` (23): `gles_*`.
  - `backends/gpu/d3d11/` (22): `d3d11_*` (excluding `d3d11_allocator.*` in `backends/gpu/common/`).
  - `backends/ai/` (52): `subject/`, `object/` (4), `linux/`, `stop_watch.h`, `android_ort_loader.cpp`, `ai_*`, `dualdn_*`, `ansel_*`, `onnx_graph.*`, `coreml_graph*`, `directml_device*`, `model_*`, `noise_profile.*`, `raw_noise_estimate.cpp`, `scene_rgb_adapter.*`.
- `pipeline/` (60): `pipeline/sdr/` (46), `pipeline/hdr/` (10), `pipeline/tether/` (4).

### 2.3 `analog/` Independent Plugin Contract

`lutools/src/analog/` (17 files) compiles as an independent static library (`rawlab_analog`) via `lutools/src/analog/CMakeLists.txt` (`RAWLAB_ANALOG_LINKED=1` in `sony2fuji_core_objects`).
- Allowed headers: `lutools/include/sony2fuji/**`, `lutools/src/base/**`, `lutools/src/backends/gpu/common/**`, and `lutools/src/analog/**`.
- Sole entry exposed to `pipeline/`: `analog/analog_engine_entry.h` (consumed by `pipeline/sdr/analog_loader.*` and `pipeline/sdr/analog_registry.cpp`).
- Forbidden: `platform/`, `codecs/`, `domain/`, `backends/{cpu_hwy,ai,gpu/{metal,gles,d3d11}}/`, `pipeline/`, `ffi/`, or `cli/`.

---

## 3. Decoupling Rationale (`Sink 1..4`)

To eliminate all cycles without runtime overhead or duplicate math, four structural sinks were applied:

1. **Sink 1 — GPU Planning & Stats (`gpu/` -> `base/` & `domain/gpu_plan/`)**:
   - `gpu_memory_budget.{h,cpp}` and `simulated_vram.h` moved to `base/` with `struct IDXGIAdapter;` forward-declared only; DXGI adapter querying lives in `backends/gpu/common/dxgi_adapter_policy.cpp`.
   - Pure constexpr footprint tables (`stage_footprint.h`, `chroma_guided_strips.h`) moved to `domain/gpu_plan/`.
   - `ImageStats` POD and `computeImageStatsCPU` moved to `base/image_stats.{h,cpp}`; Metal stats kernels split to `backends/gpu/metal/metal_stats.{h,mm}`.
2. **Sink 2 — `platform/` vs `codecs/` Separation**:
   - Pure OS/host admission (`file_lock.*`, `utf8_nfc.h`, `host_page_size.h`, `host_memory_budget.*`, `sdr_memory_admission.h`) stays in `platform/`.
   - Container codecs (`display_image*`, `hdr_image*`, `hdr_heif*`, `hdr_metadata.*`, `hdr_jpeg.*`, `hdr_row_source.h`) live in `codecs/`; shared PODs (`hdr_types.h`, `geometry_types.h`, `hdr_sdr_bridge.*`) sank to `base/`.
3. **Sink 3 — `analog/` Isolation**:
   - `d3d11_allocator.{h,cpp}` and `metal_texture_limits.h` live in `backends/gpu/common/`; `lutools/src/analog/CMakeLists.txt` consumes `rawlab_gpu_common` (`base/gpu_memory_budget.cpp` + `backends/gpu/common/d3d11_allocator.cpp`) with include roots restricted to `include/`, `base/`, and `backends/gpu/common/`.
4. **Sink 4 — Dual-Target Math, Dispatch Facades & SIMD Abstraction**:
   - Shared CPU/GPU inline math lives once in `domain/color/photo_log_math.h`, `domain/tone/photo_tone_curve_math.h`, and `domain/tone/photo_tone_math.h`, included by both `domain/` and `backends/gpu/common/*_shader.h`.
   - Pure SIMD dispatch headers (`simd_ops.h`, `simd_float.h`, `hdr_simd_ops.h`) live in `base/` and are implemented by `backends/cpu_hwy/`, eliminating `codecs/domain -> backends/` edges.
   - `pipeline/sdr/gpu_capabilities.{h,cpp}` and `pipeline/hdr/hdr_gpu_facade.{h,cpp}` wrap GPU queries for `ffi/` so `ffi/` never includes `backends/gpu/`.

---

## 4. Complete File-by-File Bijection Table (569 Files)

Every file under `lutools/src/` (568 C/C++/ObjC++ files + `analog/CMakeLists.txt` = 569 files) is mapped below 1-to-1 and checked by `python3 lutools/tools/verify_arch_dag_map.py --strict`.

| Current Path | Target Path | Layer | Notes |
| --- | --- | --- | --- |
| `lutools/src/analog/CMakeLists.txt` | `lutools/src/analog/CMakeLists.txt` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/analog_engine.h` | `lutools/src/analog/analog_engine.h` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/analog_engine_entry.h` | `lutools/src/analog/analog_engine_entry.h` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/analog_provider.cpp` | `lutools/src/analog/analog_provider.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/cpu/diffusion_cpu.cpp` | `lutools/src/analog/cpu/diffusion_cpu.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/cpu/film_cpu.cpp` | `lutools/src/analog/cpu/film_cpu.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/export_gate.cpp` | `lutools/src/analog/export_gate.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/export_gate.h` | `lutools/src/analog/export_gate.h` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/gpu/d3d11_analog.cpp` | `lutools/src/analog/gpu/d3d11_analog.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/gpu/d3d11_analog_shaders.h` | `lutools/src/analog/gpu/d3d11_analog_shaders.h` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/gpu/gles_analog.cpp` | `lutools/src/analog/gpu/gles_analog.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/gpu/gles_analog_shaders.h` | `lutools/src/analog/gpu/gles_analog_shaders.h` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/gpu/metal_analog.mm` | `lutools/src/analog/gpu/metal_analog.mm` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/gpu/metal_analog_shaders.h` | `lutools/src/analog/gpu/metal_analog_shaders.h` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/platform/apple_bundle_assets.mm` | `lutools/src/analog/platform/apple_bundle_assets.mm` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/platform/linux_assets.cpp` | `lutools/src/analog/platform/linux_assets.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/platform/windows_assets.cpp` | `lutools/src/analog/platform/windows_assets.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/analog/roi_halo.cpp` | `lutools/src/analog/roi_halo.cpp` | Plugin (`analog`) | Independent analog film plugin (retains static OBJECT/STATIC boundary) |
| `lutools/src/backends/ai/ai_diagnostics.cpp` | `lutools/src/backends/ai/ai_diagnostics.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/ai_diagnostics.h` | `lutools/src/backends/ai/ai_diagnostics.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/ai_errors.h` | `lutools/src/backends/ai/ai_errors.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/ai_session.cpp` | `lutools/src/backends/ai/ai_session.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/ai_session.h` | `lutools/src/backends/ai/ai_session.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/ansel_math.cpp` | `lutools/src/backends/ai/ansel_math.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/ansel_math.h` | `lutools/src/backends/ai/ansel_math.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/ansel_runtime.cpp` | `lutools/src/backends/ai/ansel_runtime.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/ansel_runtime.h` | `lutools/src/backends/ai/ansel_runtime.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/cache_reader.h` | `lutools/src/backends/ai/cache_reader.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/coreml_graph.h` | `lutools/src/backends/ai/coreml_graph.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/coreml_graph.mm` | `lutools/src/backends/ai/coreml_graph.mm` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/coreml_graph_stub.cpp` | `lutools/src/backends/ai/coreml_graph_stub.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/directml_device.cpp` | `lutools/src/backends/ai/directml_device.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/directml_device.h` | `lutools/src/backends/ai/directml_device.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/directml_device_policy.cpp` | `lutools/src/backends/ai/directml_device_policy.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/dualdn_bridge.cpp` | `lutools/src/backends/ai/dualdn_bridge.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/dualdn_bridge.h` | `lutools/src/backends/ai/dualdn_bridge.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/dualdn_cache.cpp` | `lutools/src/backends/ai/dualdn_cache.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/dualdn_cache.h` | `lutools/src/backends/ai/dualdn_cache.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/dualdn_geometry.cpp` | `lutools/src/backends/ai/dualdn_geometry.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/dualdn_geometry.h` | `lutools/src/backends/ai/dualdn_geometry.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/dualdn_runtime.cpp` | `lutools/src/backends/ai/dualdn_runtime.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/dualdn_runtime.h` | `lutools/src/backends/ai/dualdn_runtime.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/model_package.cpp` | `lutools/src/backends/ai/model_package.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/model_package.h` | `lutools/src/backends/ai/model_package.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/model_sha256.cpp` | `lutools/src/backends/ai/model_sha256.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/network_graph.cpp` | `lutools/src/backends/ai/network_graph.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/network_graph.h` | `lutools/src/backends/ai/network_graph.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/noise_profile.cpp` | `lutools/src/backends/ai/noise_profile.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/noise_profile.h` | `lutools/src/backends/ai/noise_profile.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/object/object_model.cpp` | `lutools/src/backends/ai/object/object_model.cpp` | Layer 5 (`backends`) | Finds the object selection model in its download folder |
| `lutools/src/backends/ai/object/object_networks.h` | `lutools/src/backends/ai/object/object_networks.h` | Layer 5 (`backends`) | Table of the networks behind object selection |
| `lutools/src/backends/ai/object/object_networks_apple.mm` | `lutools/src/backends/ai/object/object_networks_apple.mm` | Layer 5 (`backends`) | SAM 2.1 on Core ML and the Vision foreground masks for macOS and iOS |
| `lutools/src/backends/ai/object/object_networks_onnx.cpp` | `lutools/src/backends/ai/object/object_networks_onnx.cpp` | Layer 5 (`backends`) | SAM 2.1 on ONNX Runtime for Android, Windows and Linux |
| `lutools/src/backends/ai/onnx_graph.cpp` | `lutools/src/backends/ai/onnx_graph.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/onnx_graph.h` | `lutools/src/backends/ai/onnx_graph.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/raw_noise_estimate.cpp` | `lutools/src/backends/ai/raw_noise_estimate.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/scene_rgb_adapter.cpp` | `lutools/src/backends/ai/scene_rgb_adapter.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/scene_rgb_adapter.h` | `lutools/src/backends/ai/scene_rgb_adapter.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/linux/linux_ai_device.cpp` | `lutools/src/backends/ai/linux/linux_ai_device.cpp` | Layer 5 (`backends`) | Linux hardware GPU AI device enumeration & ONNX Runtime GPU EP binding |
| `lutools/src/backends/ai/linux/linux_ai_device.h` | `lutools/src/backends/ai/linux/linux_ai_device.h` | Layer 5 (`backends`) | Linux hardware GPU AI device enumeration & policy contract |
| `lutools/src/backends/ai/linux/linux_ai_device_policy.cpp` | `lutools/src/backends/ai/linux/linux_ai_device_policy.cpp` | Layer 5 (`backends`) | Pure cross-platform Linux GPU AI hardware filter, selection & OOM policy |
| `lutools/src/backends/ai/linux/linux_ai_probe.cpp` | `lutools/src/backends/ai/linux/linux_ai_probe.cpp` | Layer 5 (`backends`) | Convolution self-test that proves a GPU execution provider runs and computes correctly |
| `lutools/src/backends/ai/linux/linux_ai_probe.h` | `lutools/src/backends/ai/linux/linux_ai_probe.h` | Layer 5 (`backends`) | Convolution self-test that proves a GPU execution provider runs and computes correctly |
| `lutools/src/backends/ai/linux/vulkan_probe.cpp` | `lutools/src/backends/ai/linux/vulkan_probe.cpp` | Layer 5 (`backends`) | Vulkan device list used to reject software GPUs (Linux and Android) |
| `lutools/src/backends/ai/android_ort_loader.cpp` | `lutools/src/backends/ai/android_ort_loader.cpp` | Layer 5 (`backends`) | Loads the packaged ONNX Runtime on first use (Android) |
| `lutools/src/backends/ai/stop_watch.h` | `lutools/src/backends/ai/stop_watch.h` | Layer 5 (`backends`) | Polls a cancel callback while a network runs |
| `lutools/src/backends/ai/subject/subject_mask_errors.cpp` | `lutools/src/backends/ai/subject/subject_mask_errors.cpp` | Layer 5 (`backends`) | Sorts ONNX Runtime errors into subject selection results |
| `lutools/src/backends/ai/subject/subject_mask_network.cpp` | `lutools/src/backends/ai/subject/subject_mask_network.cpp` | Layer 5 (`backends`) | Runs the subject selection network on a hardware GPU |
| `lutools/src/backends/ai/subject/subject_mask_network.h` | `lutools/src/backends/ai/subject/subject_mask_network.h` | Layer 5 (`backends`) | Runs the subject selection network on a hardware GPU |
| `lutools/src/backends/ai/windows_file_changes.h` | `lutools/src/backends/ai/windows_file_changes.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/cpu_hwy/eaw_hwy.cpp` | `lutools/src/backends/cpu_hwy/eaw_hwy.cpp` | Layer 5 (`backends`) | Highway SIMD edge-avoiding wavelet kernels |
| `lutools/src/backends/cpu_hwy/eaw_hwy.h` | `lutools/src/backends/cpu_hwy/eaw_hwy.h` | Layer 5 (`backends`) | Highway SIMD edge-avoiding wavelet kernels |
| `lutools/src/backends/cpu_hwy/hdr_hwy.cpp` | `lutools/src/backends/cpu_hwy/hdr_hwy.cpp` | Layer 5 (`backends`) | Highway SIMD HDR tone/grade/half-pack kernels |
| `lutools/src/backends/cpu_hwy/hdr_hwy.h` | `lutools/src/backends/cpu_hwy/hdr_hwy.h` | Layer 5 (`backends`) | Highway SIMD HDR tone/grade/half-pack kernels |
| `lutools/src/backends/cpu_hwy/lut_hwy.cpp` | `lutools/src/backends/cpu_hwy/lut_hwy.cpp` | Layer 5 (`backends`) | Highway SIMD 3D LUT tetrahedral kernels |
| `lutools/src/backends/cpu_hwy/lut_hwy.h` | `lutools/src/backends/cpu_hwy/lut_hwy.h` | Layer 5 (`backends`) | Highway SIMD 3D LUT tetrahedral kernels |
| `lutools/src/backends/cpu_hwy/photo_color_hwy.cpp` | `lutools/src/backends/cpu_hwy/photo_color_hwy.cpp` | Layer 5 (`backends`) | Highway SIMD photo color/matrix kernels |
| `lutools/src/backends/cpu_hwy/photo_color_hwy.h` | `lutools/src/backends/cpu_hwy/photo_color_hwy.h` | Layer 5 (`backends`) | Highway SIMD photo color/matrix kernels |
| `lutools/src/backends/cpu_hwy/simd_hwy.cpp` | `lutools/src/backends/cpu_hwy/simd_hwy.cpp` | Layer 5 (`backends`) | Highway SIMD row-convolution kernels |
| `lutools/src/backends/cpu_hwy/simd_hwy.h` | `lutools/src/backends/cpu_hwy/simd_hwy.h` | Layer 5 (`backends`) | Highway SIMD row-convolution kernels |
| `lutools/src/backends/gpu/common/capture_sharpening_gpu.cpp` | `lutools/src/backends/gpu/common/capture_sharpening_gpu.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/compute_denoise.cpp` | `lutools/src/backends/gpu/common/compute_denoise.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/compute_denoise.h` | `lutools/src/backends/gpu/common/compute_denoise.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/compute_denoise_shader.h` | `lutools/src/backends/gpu/common/compute_denoise_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/d3d11_allocator.cpp` | `lutools/src/backends/gpu/common/d3d11_allocator.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/d3d11_allocator.h` | `lutools/src/backends/gpu/common/d3d11_allocator.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/dcp_look_shader.h` | `lutools/src/backends/gpu/common/dcp_look_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/denoise.cpp` | `lutools/src/backends/gpu/common/denoise.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/denoise.h` | `lutools/src/backends/gpu/common/denoise.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/device_retry.h` | `lutools/src/backends/gpu/common/device_retry.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/dxgi_adapter_policy.cpp` | `lutools/src/backends/gpu/common/dxgi_adapter_policy.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/dxgi_adapter_policy.h` | `lutools/src/backends/gpu/common/dxgi_adapter_policy.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/eaw_gpu.cpp` | `lutools/src/backends/gpu/common/eaw_gpu.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/eaw_gpu.h` | `lutools/src/backends/gpu/common/eaw_gpu.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/eaw_gpu_dispatch.cpp` | `lutools/src/backends/gpu/common/eaw_gpu_dispatch.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/filter_buffer_pool.h` | `lutools/src/backends/gpu/common/filter_buffer_pool.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/filter_render_scope.h` | `lutools/src/backends/gpu/common/filter_render_scope.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/hdr_gpu.cpp` | `lutools/src/backends/gpu/common/hdr_gpu.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/hdr_gpu.h` | `lutools/src/backends/gpu/common/hdr_gpu.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/hdr_gpu_band_runners.h` | `lutools/src/backends/gpu/common/hdr_gpu_band_runners.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/hdr_gpu_bands.h` | `lutools/src/backends/gpu/common/hdr_gpu_bands.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/hdr_gpu_plan.cpp` | `lutools/src/backends/gpu/common/hdr_gpu_plan.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/hdr_gpu_shader_common.h` | `lutools/src/backends/gpu/common/hdr_gpu_shader_common.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/lut_gpu.cpp` | `lutools/src/backends/gpu/common/lut_gpu.cpp` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/lut_gpu_internal.h` | `lutools/src/backends/gpu/common/lut_gpu_internal.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/metal_library_loader.h` | `lutools/src/backends/gpu/common/metal_library_loader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/metal_texture_limits.h` | `lutools/src/backends/gpu/common/metal_texture_limits.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_bands.h` | `lutools/src/backends/gpu/common/photo_bands.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_color_grading_shader.h` | `lutools/src/backends/gpu/common/photo_color_grading_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_color_science_shader.h` | `lutools/src/backends/gpu/common/photo_color_science_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_film_optics_shader.h` | `lutools/src/backends/gpu/common/photo_film_optics_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_gamut_shader.h` | `lutools/src/backends/gpu/common/photo_gamut_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_gpu.h` | `lutools/src/backends/gpu/common/photo_gpu.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_local_masks_shader.h` | `lutools/src/backends/gpu/common/photo_local_masks_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/local_masks/gpu_brush_prefix_pool.h` | `lutools/src/backends/gpu/common/local_masks/gpu_brush_prefix_pool.h` | Layer 5 (`backends`) | Shared GPU brush prefix arena allocator and bounded dispatch planner |
| `lutools/src/backends/gpu/common/local_masks/gpu_brush_prefix_pool.cpp` | `lutools/src/backends/gpu/common/local_masks/gpu_brush_prefix_pool.cpp` | Layer 5 (`backends`) | Shared GPU brush prefix arena allocator and bounded dispatch planner |
| `lutools/src/backends/gpu/common/local_masks/gpu_brush_prefix_shader.h` | `lutools/src/backends/gpu/common/local_masks/gpu_brush_prefix_shader.h` | Layer 5 (`backends`) | Shared GPU brush prefix builder shader source for Metal, GLES, and D3D11 |
| `lutools/src/backends/gpu/common/photo_log_shader.h` | `lutools/src/backends/gpu/common/photo_log_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_spatial_shader.h` | `lutools/src/backends/gpu/common/photo_spatial_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/local_masks/photo_dehaze_v5_shader.h` | `lutools/src/backends/gpu/common/local_masks/photo_dehaze_v5_shader.h` | Layer 5 (`backends`) | Shared cross-backend BasicV5 dehaze & local-mask dehaze GPU shader helpers |
| `lutools/src/backends/gpu/common/local_masks/photo_display_v5_shader.h` | `lutools/src/backends/gpu/common/local_masks/photo_display_v5_shader.h` | Layer 5 (`backends`) | Shared cross-backend BasicV5 display-input exposure & WB GPU shader generator |
| `lutools/src/backends/gpu/common/local_masks/photo_local_masks_pack.h` | `lutools/src/backends/gpu/common/local_masks/photo_local_masks_pack.h` | Layer 5 (`backends`) | Shared cross-backend local mask GPU layer adjustment packing helper |
| `lutools/src/backends/gpu/common/local_masks/photo_clarity_v5_shader.h` | `lutools/src/backends/gpu/common/local_masks/photo_clarity_v5_shader.h` | Layer 5 (`backends`) | Shared cross-backend BasicV5 clarity & local-mask clarity GPU shader helpers |
| `lutools/src/backends/gpu/common/local_masks/photo_texture_v5_shader.h` | `lutools/src/backends/gpu/common/local_masks/photo_texture_v5_shader.h` | Layer 5 (`backends`) | Shared cross-backend BasicV5 texture & local-mask texture GPU shader helpers |
| `lutools/src/backends/gpu/common/local_masks/photo_resize_v5_shader.h` | `lutools/src/backends/gpu/common/local_masks/photo_resize_v5_shader.h` | Layer 5 (`backends`) | Shared cross-backend BasicV5 continuous area-average downscale GPU shader helper |
| `lutools/src/backends/gpu/common/photo_spot_heal_shader.h` | `lutools/src/backends/gpu/common/photo_spot_heal_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_tone_curve_shader.h` | `lutools/src/backends/gpu/common/photo_tone_curve_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_tone_shader.h` | `lutools/src/backends/gpu/common/photo_tone_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/prelook_bands.h` | `lutools/src/backends/gpu/common/prelook_bands.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/d3d11/d3d11_denoise.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_denoise.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_eaw_shader.h` | `lutools/src/backends/gpu/d3d11/d3d11_eaw_shader.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_filter_shader.h` | `lutools/src/backends/gpu/d3d11/d3d11_filter_shader.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_hdr.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_hdr.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_hdr_context.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_hdr_context.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_hdr_internal.h` | `lutools/src/backends/gpu/d3d11/d3d11_hdr_internal.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_hdr_passes.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_hdr_passes.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_hdr_shader.h` | `lutools/src/backends/gpu/d3d11/d3d11_hdr_shader.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_hdr_surface.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_hdr_surface.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_photo.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo.h` | `lutools/src/backends/gpu/d3d11/d3d11_photo.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_banded.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_photo_banded.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_context.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_photo_context.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_dispatch.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_photo_dispatch.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_internal.h` | `lutools/src/backends/gpu/d3d11/d3d11_photo_internal.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_passes.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_photo_passes.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_resident.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_photo_resident.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h` | `lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_surface_shader.h` | `lutools/src/backends/gpu/d3d11/d3d11_surface_shader.h` | Layer 5 (`backends`) | Direct3D 11 shared presentation surface & stats HLSL shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_spatial.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_photo_spatial.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_photo_surface.cpp` | `lutools/src/backends/gpu/d3d11/d3d11_photo_surface.cpp` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_recovery.h` | `lutools/src/backends/gpu/d3d11/d3d11_recovery.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/d3d11/d3d11_shader_cache.h` | `lutools/src/backends/gpu/d3d11/d3d11_shader_cache.h` | Layer 5 (`backends`) | Direct3D 11 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_denoise.cpp` | `lutools/src/backends/gpu/gles/gles_denoise.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_eaw_shader.h` | `lutools/src/backends/gpu/gles/gles_eaw_shader.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_hdr.cpp` | `lutools/src/backends/gpu/gles/gles_hdr.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_hdr_context.cpp` | `lutools/src/backends/gpu/gles/gles_hdr_context.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_hdr_internal.h` | `lutools/src/backends/gpu/gles/gles_hdr_internal.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_hdr_passes.cpp` | `lutools/src/backends/gpu/gles/gles_hdr_passes.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_hdr_shader.h` | `lutools/src/backends/gpu/gles/gles_hdr_shader.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_hdr_surface.cpp` | `lutools/src/backends/gpu/gles/gles_hdr_surface.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_lut.cpp` | `lutools/src/backends/gpu/gles/gles_lut.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo.cpp` | `lutools/src/backends/gpu/gles/gles_photo.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo.h` | `lutools/src/backends/gpu/gles/gles_photo.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_context.cpp` | `lutools/src/backends/gpu/gles/gles_photo_context.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_dispatch.cpp` | `lutools/src/backends/gpu/gles/gles_photo_dispatch.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_internal.h` | `lutools/src/backends/gpu/gles/gles_photo_internal.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_passes.cpp` | `lutools/src/backends/gpu/gles/gles_photo_passes.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_prelook.cpp` | `lutools/src/backends/gpu/gles/gles_photo_prelook.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_resident.cpp` | `lutools/src/backends/gpu/gles/gles_photo_resident.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_shader.h` | `lutools/src/backends/gpu/gles/gles_photo_shader.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_spatial.cpp` | `lutools/src/backends/gpu/gles/gles_photo_spatial.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_photo_surface.cpp` | `lutools/src/backends/gpu/gles/gles_photo_surface.cpp` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_pixel_contract.h` | `lutools/src/backends/gpu/gles/gles_pixel_contract.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_program_cache.h` | `lutools/src/backends/gpu/gles/gles_program_cache.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/gles/gles_recovery.h` | `lutools/src/backends/gpu/gles/gles_recovery.h` | Layer 5 (`backends`) | OpenGL ES 3.1 GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_capture_sharpening.mm` | `lutools/src/backends/gpu/metal/metal_capture_sharpening.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_dcp_shader.h` | `lutools/src/backends/gpu/metal/metal_dcp_shader.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_denoise.h` | `lutools/src/backends/gpu/metal/metal_denoise.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_denoise.mm` | `lutools/src/backends/gpu/metal/metal_denoise.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_denoise_shader.h` | `lutools/src/backends/gpu/metal/metal_denoise_shader.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_eaw.mm` | `lutools/src/backends/gpu/metal/metal_eaw.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_eaw_shader.h` | `lutools/src/backends/gpu/metal/metal_eaw_shader.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_effects_shader.h` | `lutools/src/backends/gpu/metal/metal_effects_shader.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_embedded_libraries.h` | `lutools/src/backends/gpu/metal/metal_embedded_libraries.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_hdr.mm` | `lutools/src/backends/gpu/metal/metal_hdr.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_hdr_context.mm` | `lutools/src/backends/gpu/metal/metal_hdr_context.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_hdr_internal.h` | `lutools/src/backends/gpu/metal/metal_hdr_internal.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_hdr_passes.mm` | `lutools/src/backends/gpu/metal/metal_hdr_passes.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_hdr_shader.h` | `lutools/src/backends/gpu/metal/metal_hdr_shader.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_hdr_surface.mm` | `lutools/src/backends/gpu/metal/metal_hdr_surface.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_lut.mm` | `lutools/src/backends/gpu/metal/metal_lut.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_lut_shader.h` | `lutools/src/backends/gpu/metal/metal_lut_shader.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo.mm` | `lutools/src/backends/gpu/metal/metal_photo.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo_context.mm` | `lutools/src/backends/gpu/metal/metal_photo_context.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo_dispatch.mm` | `lutools/src/backends/gpu/metal/metal_photo_dispatch.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo_internal.h` | `lutools/src/backends/gpu/metal/metal_photo_internal.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo_masks.mm` | `lutools/src/backends/gpu/metal/metal_photo_masks.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo_passes.mm` | `lutools/src/backends/gpu/metal/metal_photo_passes.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo_resident.mm` | `lutools/src/backends/gpu/metal/metal_photo_resident.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo_spatial.mm` | `lutools/src/backends/gpu/metal/metal_photo_spatial.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_photo_surface.mm` | `lutools/src/backends/gpu/metal/metal_photo_surface.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_sharpen.h` | `lutools/src/backends/gpu/metal/metal_sharpen.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_sharpen.mm` | `lutools/src/backends/gpu/metal/metal_sharpen.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_sharpen_shader.h` | `lutools/src/backends/gpu/metal/metal_sharpen_shader.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_stats.h` | `lutools/src/backends/gpu/metal/metal_stats.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_stats.mm` | `lutools/src/backends/gpu/metal/metal_stats.mm` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_stats_shader.h` | `lutools/src/backends/gpu/metal/metal_stats_shader.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/photo_metal_shaders.h` | `lutools/src/backends/gpu/metal/photo_metal_shaders.h` | Layer 5 (`backends`) | Metal GPU backend implementation/shader |
| `lutools/src/backends/gpu/metal/metal_local_masks_shader.h` | `lutools/src/backends/gpu/metal/metal_local_masks_shader.h` | Layer 5 (`backends`) | Metal local masks entry kernels |
| `lutools/src/base/atomic_output_transaction.cpp` | `lutools/src/base/atomic_output_transaction.cpp` | Layer 1 (`base`) | Sink from core/: atomic file commit primitive |
| `lutools/src/base/atomic_output_transaction.h` | `lutools/src/base/atomic_output_transaction.h` | Layer 1 (`base`) | Sink from core/: atomic file commit primitive |
| `lutools/src/base/blake2b.h` | `lutools/src/base/blake2b.h` | Layer 1 (`base`) | RFC 7693 unkeyed BLAKE2b digest primitive for photo content fingerprints |
| `lutools/src/base/cpu_executor.cpp` | `lutools/src/base/cpu_executor.cpp` | Layer 1 (`base`) | Sink from core/: bounded thread-pool executor |
| `lutools/src/base/cpu_executor.h` | `lutools/src/base/cpu_executor.h` | Layer 1 (`base`) | Sink from core/: bounded thread-pool executor |
| `lutools/src/base/demosaic_counter.h` | `lutools/src/base/demosaic_counter.h` | Layer 1 (`base`) | Thread-local demosaic counter scope (shared by codecs & pipeline) |
| `lutools/src/base/geometry_types.h` | `lutools/src/base/geometry_types.h` | Layer 1 (`base`) | Sink 2: RoiSubRect POD & EXIF 8-orientation buffer helper (shared by codecs & domain/geometry) |
| `lutools/src/base/gpu_memory_budget.cpp` | `lutools/src/base/gpu_memory_budget.cpp` | Layer 1 (`base`) | Sink 1: pure budget math (DXGI query split to backends/gpu/common/dxgi_adapter_policy.cpp) |
| `lutools/src/base/gpu_memory_budget.h` | `lutools/src/base/gpu_memory_budget.h` | Layer 1 (`base`) | Sink 1: GPU memory budget POD & formulas (forward IDXGIAdapter only) |
| `lutools/src/base/gpu_software_filter.h` | `lutools/src/base/gpu_software_filter.h` | Layer 1 (`base`) | Shared software/virtual GPU renderer & Linux PCI/DRM filter |
| `lutools/src/base/hdr_half.h` | `lutools/src/base/hdr_half.h` | Layer 1 (`base`) | Sink from core/: IEEE binary16 POD helpers |
| `lutools/src/base/hdr_progress.h` | `lutools/src/base/hdr_progress.h` | Layer 1 (`base`) | Sink from core/: progress callback primitive |
| `lutools/src/base/area_resample.h` | `lutools/src/base/area_resample.h` | Layer 1 (`base`) | Single-source continuous pixel-edge-aligned area-average resampling math & band row range |
| `lutools/src/base/hdr_resample.h` | `lutools/src/base/hdr_resample.h` | Layer 1 (`base`) | HDR box-filter resampling math |
| `lutools/src/base/hdr_sdr_bridge.cpp` | `lutools/src/base/hdr_sdr_bridge.cpp` | Layer 1 (`base`) | Sink 2: pure camera-SDR mapping, relative WB, and HDR resize dimensions (shared by codecs/gpu/pipeline) |
| `lutools/src/base/hdr_sdr_bridge.h` | `lutools/src/base/hdr_sdr_bridge.h` | Layer 1 (`base`) | Sink 2: pure camera-SDR mapping, relative WB, and HDR resize dimensions interface |
| `lutools/src/base/hdr_simd_ops.h` | `lutools/src/base/hdr_simd_ops.h` | Layer 1 (`base`) | Sink 4: Highway HDR SIMD primitive interface (implemented by backends/cpu_hwy/hdr_hwy.cpp) |
| `lutools/src/base/hdr_srgb_lut.h` | `lutools/src/base/hdr_srgb_lut.h` | Layer 1 (`base`) | Sink from core/: constexpr sRGB LUT table |
| `lutools/src/base/hdr_types.h` | `lutools/src/base/hdr_types.h` | Layer 1 (`base`) | Sink from core/: shared HDR POD types (receives HDRImagePair in PR-6A) |
| `lutools/src/base/image_stats.cpp` | `lutools/src/base/image_stats.cpp` | Layer 1 (`base`) | Sink 1: CPU image stats (computeImageStatsCPU) |
| `lutools/src/base/image_stats.h` | `lutools/src/base/image_stats.h` | Layer 1 (`base`) | Sink 1: ImageStats POD + CPU API (Metal stats split to backends/gpu/metal/metal_stats.h) |
| `lutools/src/base/luma_noise_model.cpp` | `lutools/src/base/luma_noise_model.cpp` | Layer 1 (`base`) | Sink 4: OpenCV-free luma noise model estimation |
| `lutools/src/base/luma_noise_model.h` | `lutools/src/base/luma_noise_model.h` | Layer 1 (`base`) | Sink 4: OpenCV-free luma noise model interface |
| `lutools/src/base/output_file_mode.h` | `lutools/src/base/output_file_mode.h` | Layer 1 (`base`) | Sink from core/: output file mode flags |
| `lutools/src/base/parallel_pixels.h` | `lutools/src/base/parallel_pixels.h` | Layer 1 (`base`) | Sink from core/: parallel row/range helper |
| `lutools/src/base/parsed_resource_cache.h` | `lutools/src/base/parsed_resource_cache.h` | Layer 1 (`base`) | Sink from core/: LRU resource stamp cache |
| `lutools/src/base/pinned_source_file.cpp` | `lutools/src/base/pinned_source_file.cpp` | Layer 1 (`base`) | Sink from core/: pinned source file guard |
| `lutools/src/base/pinned_source_file.h` | `lutools/src/base/pinned_source_file.h` | Layer 1 (`base`) | Sink from core/: pinned source file guard |
| `lutools/src/base/pixel_buffer.h` | `lutools/src/base/pixel_buffer.h` | Layer 1 (`base`) | Sink from core/: RGB/ImageData pixel buffer view |
| `lutools/src/base/processing_cancellation.h` | `lutools/src/base/processing_cancellation.h` | Layer 1 (`base`) | Sink from core/: cancellation token primitive |
| `lutools/src/base/quantize_dither.h` | `lutools/src/base/quantize_dither.h` | Layer 1 (`base`) | Sink from core/: 8/16-bit quantization + dithering POD math |
| `lutools/src/base/resource_file_stamp.h` | `lutools/src/base/resource_file_stamp.h` | Layer 1 (`base`) | Sink from core/: mtime/size/hash file stamp |
| `lutools/src/base/scene_exposure.h` | `lutools/src/base/scene_exposure.h` | Layer 1 (`base`) | Sink 4: sceneExposureEV & neutralDisplay/neutralDisplayLinear math |
| `lutools/src/base/sha256.h` | `lutools/src/base/sha256.h` | Layer 1 (`base`) | Sink from core/: header-only SHA-256 |
| `lutools/src/base/simd_float.h` | `lutools/src/base/simd_float.h` | Layer 1 (`base`) | SIMD strip partition & row-convolution facade |
| `lutools/src/base/simd_ops.h` | `lutools/src/base/simd_ops.h` | Layer 1 (`base`) | Sink 4: Highway SDR SIMD primitive interface (implemented by backends/cpu_hwy/simd_hwy.cpp) |
| `lutools/src/base/simulated_vram.h` | `lutools/src/base/simulated_vram.h` | Layer 1 (`base`) | Sink 1: SONY2FUJI_SIMULATED_VRAM_BYTES env/test override |
| `lutools/src/base/tone_curve_switch.h` | `lutools/src/base/tone_curve_switch.h` | Layer 1 (`base`) | Single-source default new tone curve algorithm switch & test scope |
| `lutools/src/cli/agent_commands.cpp` | `lutools/src/cli/agent_commands.cpp` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/agent_commands.h` | `lutools/src/cli/agent_commands.h` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/agent_commands_ai.cpp` | `lutools/src/cli/agent_commands_ai.cpp` | Layer 8 (`cli`) | `--ai-denoise` preparation, progress, error mapping, and capture sharpening report helpers |
| `lutools/src/cli/agent_commands_auto.cpp` | `lutools/src/cli/agent_commands_auto.cpp` | Layer 8 (`cli`) | `--auto-adjust` command: starting recipe, suggested edits, optional preview |
| `lutools/src/cli/agent_commands_hdr.cpp` | `lutools/src/cli/agent_commands_hdr.cpp` | Layer 8 (`cli`) | M2e split: agent HDR command dispatch |
| `lutools/src/cli/agent_commands_inspect.cpp` | `lutools/src/cli/agent_commands_inspect.cpp` | Layer 8 (`cli`) | M2e split: agent inspect/diagnose command dispatch |
| `lutools/src/cli/agent_commands_internal.h` | `lutools/src/cli/agent_commands_internal.h` | Layer 8 (`cli`) | M2e split: agent CLI internal dispatch helpers |
| `lutools/src/cli/agent_commands_ops.cpp` | `lutools/src/cli/agent_commands_ops.cpp` | Layer 8 (`cli`) | M2e split: agent edit/apply/preset command dispatch |
| `lutools/src/cli/bsh_cli_report.cpp` | `lutools/src/cli/bsh_cli_report.cpp` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/bsh_cli_report.h` | `lutools/src/cli/bsh_cli_report.h` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/ipc_takeover_client.h` | `lutools/src/cli/ipc_takeover_client.h` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/main.cpp` | `lutools/src/cli/main.cpp` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/raw_info.cpp` | `lutools/src/cli/raw_info.cpp` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/raw_info.h` | `lutools/src/cli/raw_info.h` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/version.generated.h` | `lutools/src/cli/version.generated.h` | Layer 8 (`cli`) | Generated RawLab app version header from Shared/version.json |
| `lutools/src/codecs/hdr/hdr_heif.cpp` | `lutools/src/codecs/hdr/hdr_heif.cpp` | Layer 3 (`codecs`) | Retained in platform/: OS/libheif codec adapter (Sink 2 decouples metadata) |
| `lutools/src/codecs/hdr/hdr_heif.h` | `lutools/src/codecs/hdr/hdr_heif.h` | Layer 3 (`codecs`) | Retained in platform/: HEIF adapter header (Sink 2 replaces hdr_image.h) |
| `lutools/src/codecs/hdr/hdr_heif_color.cpp` | `lutools/src/codecs/hdr/hdr_heif_color.cpp` | Layer 3 (`codecs`) | Retained in platform/: HEIF color conversion (Sink 2 replaces hdr_image.h) |
| `lutools/src/codecs/hdr/hdr_heif_color.h` | `lutools/src/codecs/hdr/hdr_heif_color.h` | Layer 3 (`codecs`) | Retained in platform/: HEIF color contract |
| `lutools/src/codecs/hdr/hdr_heif_internal.h` | `lutools/src/codecs/hdr/hdr_heif_internal.h` | Layer 3 (`codecs`) | libheif wrappers shared by the HDR and SDR HEIF decoders |
| `lutools/src/codecs/hdr/hdr_heif_sdr.cpp` | `lutools/src/codecs/hdr/hdr_heif_sdr.cpp` | Layer 3 (`codecs`) | SDR HEIF decoding, size inspection and thumbnails |
| `lutools/src/codecs/hdr/hdr_image.h` | `lutools/src/codecs/hdr/hdr_image.h` | Layer 3 (`codecs`) | Sink 2: HDR container decode API (host admitMemory split to platform/host_memory_budget.h) |
| `lutools/src/codecs/hdr/hdr_image_apple.mm` | `lutools/src/codecs/hdr/hdr_image_apple.mm` | Layer 3 (`codecs`) | Sink 2: Apple ImageIO HDR decoder |
| `lutools/src/codecs/hdr/hdr_image_portable.cpp` | `lutools/src/codecs/hdr/hdr_image_portable.cpp` | Layer 3 (`codecs`) | Sink 2: portable HDR JPEG/HEIF/ProRAW decoder |
| `lutools/src/codecs/hdr/hdr_jpeg.cpp` | `lutools/src/codecs/hdr/hdr_jpeg.cpp` | Layer 3 (`codecs`) | UltraHDR / Apple gain-map JPEG codec |
| `lutools/src/codecs/hdr/hdr_jpeg.h` | `lutools/src/codecs/hdr/hdr_jpeg.h` | Layer 3 (`codecs`) | UltraHDR / Apple gain-map JPEG codec (receives HDRRowSource in PR-6A) |
| `lutools/src/codecs/hdr/hdr_metadata.cpp` | `lutools/src/codecs/hdr/hdr_metadata.cpp` | Layer 3 (`codecs`) | Sink 2: HDR EXIF/XMP/ICC metadata serializer |
| `lutools/src/codecs/hdr/hdr_metadata.h` | `lutools/src/codecs/hdr/hdr_metadata.h` | Layer 3 (`codecs`) | Sink 2: HDR EXIF/XMP/ICC metadata serializer |
| `lutools/src/codecs/hdr/hdr_row_source.h` | `lutools/src/codecs/hdr/hdr_row_source.h` | Layer 3 (`codecs`) | HDR split: HDRRowSource / HDRStreamResult / HDRStreamFiles contract |
| `lutools/src/codecs/hdr/hdr_storage.cpp` | `lutools/src/codecs/hdr/hdr_storage.cpp` | Layer 3 (`codecs`) | Temporary tiled HDR spill storage |
| `lutools/src/codecs/hdr/hdr_storage.h` | `lutools/src/codecs/hdr/hdr_storage.h` | Layer 3 (`codecs`) | Temporary tiled HDR spill storage |
| `lutools/src/codecs/hdr/jpeg_mpf.cpp` | `lutools/src/codecs/hdr/jpeg_mpf.cpp` | Layer 3 (`codecs`) | JPEG Multi-Picture Format parser |
| `lutools/src/codecs/hdr/jpeg_mpf.h` | `lutools/src/codecs/hdr/jpeg_mpf.h` | Layer 3 (`codecs`) | JPEG Multi-Picture Format parser |
| `lutools/src/codecs/raster/display_image.cpp` | `lutools/src/codecs/raster/display_image.cpp` | Layer 3 (`codecs`) | Sink 2: raster display image decoder (Apple) |
| `lutools/src/codecs/raster/display_image.h` | `lutools/src/codecs/raster/display_image.h` | Layer 3 (`codecs`) | Sink 2: raster display image decoder API |
| `lutools/src/codecs/raster/display_image_portable.cpp` | `lutools/src/codecs/raster/display_image_portable.cpp` | Layer 3 (`codecs`) | Sink 2: portable SDR raster display image decoder dispatcher, TIFF/HEIF & pixel helpers (Linux/POSIX) |
| `lutools/src/codecs/raster/display_image_portable_codecs.cpp` | `lutools/src/codecs/raster/display_image_portable_codecs.cpp` | Layer 3 (`codecs`) | Sink 2: portable SDR JPEG/PNG raster display image decoders (Linux/POSIX) |
| `lutools/src/codecs/raster/display_image_portable_internal.h` | `lutools/src/codecs/raster/display_image_portable_internal.h` | Layer 3 (`codecs`) | Sink 2: portable SDR raster decoder internal contracts |
| `lutools/src/codecs/raster/display_image_windows.cpp` | `lutools/src/codecs/raster/display_image_windows.cpp` | Layer 3 (`codecs`) | Sink 2: WIC raster display image decoder (Windows) |
| `lutools/src/codecs/raster/file_detect.cpp` | `lutools/src/codecs/raster/file_detect.cpp` | Layer 3 (`codecs`) | Codec magic-byte & container detector |
| `lutools/src/codecs/raster/file_detect.h` | `lutools/src/codecs/raster/file_detect.h` | Layer 3 (`codecs`) | Codec magic-byte & container detector |
| `lutools/src/codecs/raster/icc_profiles.cpp` | `lutools/src/codecs/raster/icc_profiles.cpp` | Layer 3 (`codecs`) | Codec ICC embedding/extraction (`libjpeg`, `libspng`, `libtiff`, `lcms2`, `CoreGraphics`) |
| `lutools/src/codecs/raster/icc_profiles.h` | `lutools/src/codecs/raster/icc_profiles.h` | Layer 3 (`codecs`) | Codec ICC & `ExportColorSpace` interface |
| `lutools/src/codecs/raster/image_encoder.cpp` | `lutools/src/codecs/raster/image_encoder.cpp` | Layer 3 (`codecs`) | SDR JPEG/PNG/TIFF/DNG encoder |
| `lutools/src/codecs/raster/image_header_probe.cpp` | `lutools/src/codecs/raster/image_header_probe.cpp` | Layer 3 (`codecs`) | Fast image dimension/orientation header probe |
| `lutools/src/codecs/raster/image_header_probe.h` | `lutools/src/codecs/raster/image_header_probe.h` | Layer 3 (`codecs`) | Fast image dimension/orientation header probe |
| `lutools/src/codecs/raster/jpeg_size_estimate.cpp` | `lutools/src/codecs/raster/jpeg_size_estimate.cpp` | Layer 3 (`codecs`) | JPEG encoded byte-size estimator |
| `lutools/src/codecs/raster/jpeg_size_estimate.h` | `lutools/src/codecs/raster/jpeg_size_estimate.h` | Layer 3 (`codecs`) | JPEG encoded byte-size estimator |
| `lutools/src/codecs/raster/raster_icc_color.h` | `lutools/src/codecs/raster/raster_icc_color.h` | Layer 3 (`codecs`) | Raster ICC color transform (`lcms2`) |
| `lutools/src/codecs/raster/tiff_encoder.cpp` | `lutools/src/codecs/raster/tiff_encoder.cpp` | Layer 3 (`codecs`) | Streaming/tiled TIFF encoder |
| `lutools/src/codecs/raster/tiff_encoder.h` | `lutools/src/codecs/raster/tiff_encoder.h` | Layer 3 (`codecs`) | Streaming/tiled TIFF encoder |
| `lutools/src/codecs/raster/tiff_ifd.h` | `lutools/src/codecs/raster/tiff_ifd.h` | Layer 3 (`codecs`) | TIFF IFD binary parser |
| `lutools/src/codecs/raster/tiff_metadata.cpp` | `lutools/src/codecs/raster/tiff_metadata.cpp` | Layer 3 (`codecs`) | TIFF/EXIF metadata parser |
| `lutools/src/codecs/raster/tiff_metadata.h` | `lutools/src/codecs/raster/tiff_metadata.h` | Layer 3 (`codecs`) | TIFF/EXIF metadata parser |
| `lutools/src/codecs/raster/tiff_raster_decoder.h` | `lutools/src/codecs/raster/tiff_raster_decoder.h` | Layer 3 (`codecs`) | TIFF raster decoder helper |
| `lutools/src/codecs/raster/xmp_import.cpp` | `lutools/src/codecs/raster/xmp_import.cpp` | Layer 3 (`codecs`) | XMP sidecar parser |
| `lutools/src/codecs/raster/xmp_import_curve.h` | `lutools/src/codecs/raster/xmp_import_curve.h` | Layer 3 (`codecs`) | XMP tone curve & CurveRefineSaturation parser helpers |
| `lutools/src/codecs/raster/xmp_import.h` | `lutools/src/codecs/raster/xmp_import.h` | Layer 3 (`codecs`) | XMP sidecar parser |
| `lutools/src/codecs/raw/capture_sharpening.cpp` | `lutools/src/codecs/raw/capture_sharpening.cpp` | Layer 3 (`codecs`) | v4 capture sharpening DSP operator |
| `lutools/src/codecs/raw/capture_sharpening.h` | `lutools/src/codecs/raw/capture_sharpening.h` | Layer 3 (`codecs`) | v4 capture sharpening DSP operator |
| `lutools/src/codecs/raw/capture_sharpening_psf.cpp` | `lutools/src/codecs/raw/capture_sharpening_psf.cpp` | Layer 3 (`codecs`) | Capture sharpening v2 PSF auto-radius & threshold mapper |
| `lutools/src/codecs/raw/capture_sharpening_psf.h` | `lutools/src/codecs/raw/capture_sharpening_psf.h` | Layer 3 (`codecs`) | Capture sharpening v2 PSF auto-radius & threshold mapper |
| `lutools/src/codecs/raw/dng_gain_map.cpp` | `lutools/src/codecs/raw/dng_gain_map.cpp` | Layer 3 (`codecs`) | DNG GainMap opcode parser & per-channel camera gain |
| `lutools/src/codecs/raw/dng_gain_map.h` | `lutools/src/codecs/raw/dng_gain_map.h` | Layer 3 (`codecs`) | DNG GainMap opcode parser & per-channel camera gain |
| `lutools/src/codecs/raw/dual_demosaic_weight.cpp` | `lutools/src/codecs/raw/dual_demosaic_weight.cpp` | Layer 3 (`codecs`) | Dual-demosaic SNR blending weight estimator |
| `lutools/src/codecs/raw/dual_demosaic_weight.h` | `lutools/src/codecs/raw/dual_demosaic_weight.h` | Layer 3 (`codecs`) | Dual-demosaic SNR blending weight estimator |
| `lutools/src/codecs/raw/file_path.cpp` | `lutools/src/codecs/raw/file_path.cpp` | Layer 3 (`codecs`) | LibRaw/DNG-SDK file open & memo cache |
| `lutools/src/codecs/raw/file_path.h` | `lutools/src/codecs/raw/file_path.h` | Layer 3 (`codecs`) | LibRaw/DNG-SDK file open & memo cache |
| `lutools/src/codecs/raw/preview_exposure.cpp` | `lutools/src/codecs/raw/preview_exposure.cpp` | Layer 3 (`codecs`) | Embedded RAW JPEG thumbnail luminance & EV estimator |
| `lutools/src/codecs/raw/preview_exposure.h` | `lutools/src/codecs/raw/preview_exposure.h` | Layer 3 (`codecs`) | Embedded RAW JPEG thumbnail luminance & EV estimator |
| `lutools/src/codecs/raw/proraw_source.cpp` | `lutools/src/codecs/raw/proraw_source.cpp` | Layer 3 (`codecs`) | Apple ProRAW DNG source reader |
| `lutools/src/codecs/raw/proraw_source.h` | `lutools/src/codecs/raw/proraw_source.h` | Layer 3 (`codecs`) | Apple ProRAW DNG source reader |
| `lutools/src/codecs/raw/raw_demosaic_quality.h` | `lutools/src/codecs/raw/raw_demosaic_quality.h` | Layer 3 (`codecs`) | RAW demosaic quality enum |
| `lutools/src/codecs/raw/raw_focal_length.h` | `lutools/src/codecs/raw/raw_focal_length.h` | Layer 3 (`codecs`) | RAW focal length metadata extractor |
| `lutools/src/codecs/raw/raw_processor.cpp` | `lutools/src/codecs/raw/raw_processor.cpp` | Layer 3 (`codecs`) | LibRaw/DNG-SDK RAW decoder (post-demosaic hooks split in PR-6A) |
| `lutools/src/codecs/raw/raw_processor_capture_cache.cpp` | `lutools/src/codecs/raw/raw_processor_capture_cache.cpp` | Layer 3 (`codecs`) | Post-demosaic pre-sharpen capture cache & replay |
| `lutools/src/codecs/raw/raw_processor_capture_mask.cpp` | `lutools/src/codecs/raw/raw_processor_capture_mask.cpp` | Layer 3 (`codecs`) | Capture sharpening mask preview helper |
| `lutools/src/codecs/raw/raw_processor_decode.cpp` | `lutools/src/codecs/raw/raw_processor_decode.cpp` | Layer 3 (`codecs`) | M2a split: LibRaw/DNG decode & pixel conversion |
| `lutools/src/codecs/raw/raw_processor_dual.h` | `lutools/src/codecs/raw/raw_processor_dual.h` | Layer 3 (`codecs`) | Dual-demosaic helper header |
| `lutools/src/codecs/raw/raw_processor_internal.h` | `lutools/src/codecs/raw/raw_processor_internal.h` | Layer 3 (`codecs`) | M2a split: RAWProcessor::Impl internal declarations |
| `lutools/src/codecs/raw/raw_processor_metadata.cpp` | `lutools/src/codecs/raw/raw_processor_metadata.cpp` | Layer 3 (`codecs`) | M2a split: EXIF/sensor/lens/WB metadata extraction |
| `lutools/src/codecs/raw/raw_processor_roi.cpp` | `lutools/src/codecs/raw/raw_processor_roi.cpp` | Layer 3 (`codecs`) | M2a split: camera AI highlight protection ROI apply |
| `lutools/src/codecs/raw/raw_processor_roi.h` | `lutools/src/codecs/raw/raw_processor_roi.h` | Layer 3 (`codecs`) | RAW ROI decode bounds |
| `lutools/src/codecs/raw/rendered_dng.cpp` | `lutools/src/codecs/raw/rendered_dng.cpp` | Layer 3 (`codecs`) | Linear rendered DNG writer |
| `lutools/src/codecs/raw/rendered_dng.h` | `lutools/src/codecs/raw/rendered_dng.h` | Layer 3 (`codecs`) | Linear rendered DNG writer |
| `lutools/src/codecs/raw/white_balance.cpp` | `lutools/src/codecs/raw/white_balance.cpp` | Layer 3 (`codecs`) | Kelvin/tint <-> RGB gain math |
| `lutools/src/codecs/raw/white_balance.h` | `lutools/src/codecs/raw/white_balance.h` | Layer 3 (`codecs`) | Kelvin/tint <-> RGB gain math |
| `lutools/src/codecs/raw/x3f_processor.cpp` | `lutools/src/codecs/raw/x3f_processor.cpp` | Layer 3 (`codecs`) | Sigma X3F decoder bridge (CPU-only) |
| `lutools/src/codecs/raw/x3f_processor.h` | `lutools/src/codecs/raw/x3f_processor.h` | Layer 3 (`codecs`) | Sigma X3F decoder bridge (CPU-only) |
| `lutools/src/codecs/raw/xtrans/raw_processor_xtrans.cpp` | `lutools/src/codecs/raw/xtrans/raw_processor_xtrans.cpp` | Layer 3 (`codecs`) | RAWProcessor::Impl & LibRaw callback integration for v5 X-Trans demosaic |
| `lutools/src/codecs/raw/xtrans/xtrans_ca_estimate.cpp` | `lutools/src/codecs/raw/xtrans/xtrans_ca_estimate.cpp` | Layer 3 (`codecs`) | Blind radial CA patch scanner & subpixel shift estimator on raw X-Trans mosaic |
| `lutools/src/codecs/raw/xtrans/xtrans_ca_fit.cpp` | `lutools/src/codecs/raw/xtrans/xtrans_ca_fit.cpp` | Layer 3 (`codecs`) | Quintic radial CA robust curve fitter & 5-guard radial/azimuth/weight validation |
| `lutools/src/codecs/raw/xtrans/xtrans_ca_fit.h` | `lutools/src/codecs/raw/xtrans/xtrans_ca_fit.h` | Layer 3 (`codecs`) | Internal quintic radial CA fitting & validation contract |
| `lutools/src/codecs/raw/xtrans/xtrans_demosaic.h` | `lutools/src/codecs/raw/xtrans/xtrans_demosaic.h` | Layer 3 (`codecs`) | Internal v5 X-Trans CA-aligned demosaic contract |
| `lutools/src/codecs/raw/xtrans/xtrans_demosaic_strip.cpp` | `lutools/src/codecs/raw/xtrans/xtrans_demosaic_strip.cpp` | Layer 3 (`codecs`) | 128-row banded low-memory X-Trans CA alignment & guided residual demosaic |
| `lutools/src/codecs/raw/xtrans/xtrans_green_only.cpp` | `lutools/src/codecs/raw/xtrans/xtrans_green_only.cpp` | Layer 3 (`codecs`) | 6x6 X-Trans pattern recognizer & pure-Green directional WLS tables |
| `lutools/src/codecs/raw/xtrans/xtrans_green_only.h` | `lutools/src/codecs/raw/xtrans/xtrans_green_only.h` | Layer 3 (`codecs`) | Pure-Green directional WLS kernel tables |
| `lutools/src/codecs/raw/xtrans/xtrans_lslc_hwy.cpp` | `lutools/src/codecs/raw/xtrans/xtrans_lslc_hwy.cpp` | Layer 3 (`codecs`) | Highway SIMD row kernels for X-Trans pure-Green & Stage-1 LSLC demodulation |
| `lutools/src/codecs/raw/xtrans/xtrans_lslc_hwy.h` | `lutools/src/codecs/raw/xtrans/xtrans_lslc_hwy.h` | Layer 3 (`codecs`) | Precomputed 8-direction + isotropic LSLC demodulation tables & SIMD entry points |
| `lutools/src/domain/color/camera_input_profile.cpp` | `lutools/src/domain/color/camera_input_profile.cpp` | Layer 4 (`domain`) | Camera input color profile loader |
| `lutools/src/domain/color/color_converter.cpp` | `lutools/src/domain/color/color_converter.cpp` | Layer 4 (`domain`) | Color space matrix & TRC converter (Sink 4 uses domain/color/photo_log_math.h) |
| `lutools/src/domain/color/dcp_compiler.cpp` | `lutools/src/domain/color/dcp_compiler.cpp` | Layer 4 (`domain`) | Native .rlook DCP compiler |
| `lutools/src/domain/color/dcp_look.cpp` | `lutools/src/domain/color/dcp_look.cpp` | Layer 4 (`domain`) | Native DCP look evaluator |
| `lutools/src/domain/color/hsl_probe.cpp` | `lutools/src/domain/color/hsl_probe.cpp` | Layer 4 (`domain`) | HSL color probe evaluator |
| `lutools/src/domain/color/hsl_probe.h` | `lutools/src/domain/color/hsl_probe.h` | Layer 4 (`domain`) | HSL color probe evaluator |
| `lutools/src/domain/color/lut_applicator.cpp` | `lutools/src/domain/color/lut_applicator.cpp` | Layer 4 (`domain`) | 3D LUT tetrahedral CPU applicator |
| `lutools/src/domain/color/lut_compatibility.cpp` | `lutools/src/domain/color/lut_compatibility.cpp` | Layer 4 (`domain`) | 3D LUT contract compatibility checker |
| `lutools/src/domain/color/lut_compatibility.h` | `lutools/src/domain/color/lut_compatibility.h` | Layer 4 (`domain`) | 3D LUT contract compatibility checker |
| `lutools/src/domain/color/lut_contract_json.h` | `lutools/src/domain/color/lut_contract_json.h` | Layer 4 (`domain`) | LUT contract JSON parser |
| `lutools/src/domain/color/lut_interpolation.h` | `lutools/src/domain/color/lut_interpolation.h` | Layer 4 (`domain`) | Tetrahedral/trilinear LUT interpolation math |
| `lutools/src/domain/color/lut_parser.cpp` | `lutools/src/domain/color/lut_parser.cpp` | Layer 4 (`domain`) | .cube 3D LUT parser |
| `lutools/src/domain/color/lut_preview_comparison.cpp` | `lutools/src/domain/color/lut_preview_comparison.cpp` | Layer 4 (`domain`) | LUT preview comparison metrics |
| `lutools/src/domain/color/lut_preview_comparison.h` | `lutools/src/domain/color/lut_preview_comparison.h` | Layer 4 (`domain`) | LUT preview comparison metrics |
| `lutools/src/domain/color/photo_bw_mixer.cpp` | `lutools/src/domain/color/photo_bw_mixer.cpp` | Layer 4 (`domain`) | B&W channel mixer domain operator |
| `lutools/src/domain/color/photo_bw_mixer.h` | `lutools/src/domain/color/photo_bw_mixer.h` | Layer 4 (`domain`) | B&W channel mixer domain operator |
| `lutools/src/domain/color/photo_calibration.cpp` | `lutools/src/domain/color/photo_calibration.cpp` | Layer 4 (`domain`) | Camera calibration primary shift operator |
| `lutools/src/domain/color/photo_calibration.h` | `lutools/src/domain/color/photo_calibration.h` | Layer 4 (`domain`) | Camera calibration primary shift operator |
| `lutools/src/domain/color/photo_color.cpp` | `lutools/src/domain/color/photo_color.cpp` | Layer 4 (`domain`) | Vibrance / saturation / HSL domain operator |
| `lutools/src/domain/color/photo_color.h` | `lutools/src/domain/color/photo_color.h` | Layer 4 (`domain`) | Vibrance / saturation / HSL domain operator |
| `lutools/src/domain/color/photo_color_grading.cpp` | `lutools/src/domain/color/photo_color_grading.cpp` | Layer 4 (`domain`) | 3-way + global color grading operator |
| `lutools/src/domain/color/photo_color_grading.h` | `lutools/src/domain/color/photo_color_grading.h` | Layer 4 (`domain`) | 3-way + global color grading operator |
| `lutools/src/domain/color/photo_gamut.h` | `lutools/src/domain/color/photo_gamut.h` | Layer 4 (`domain`) | Scene gamut compression & F-Gamut matrices |
| `lutools/src/domain/color/photo_log_math.h` | `lutools/src/domain/color/photo_log_math.h` | Layer 4 (`domain`) | Sink 4: dual-target F-Log/F-Log2 pure math (shared with photo_log_shader.h) |
| `lutools/src/domain/color/photo_lut.h` | `lutools/src/domain/color/photo_lut.h` | Layer 4 (`domain`) | Log encoding/decoding LUT wrapper (Sink 4 uses domain/color/photo_log_math.h) |
| `lutools/src/domain/color/photo_lut_contract.h` | `lutools/src/domain/color/photo_lut_contract.h` | Layer 4 (`domain`) | Photo LUT color contract helpers |
| `lutools/src/domain/color/photo_point_color.cpp` | `lutools/src/domain/color/photo_point_color.cpp` | Layer 4 (`domain`) | Point color selective shift operator |
| `lutools/src/domain/color/photo_point_color.h` | `lutools/src/domain/color/photo_point_color.h` | Layer 4 (`domain`) | Point color selective shift operator |
| `lutools/src/domain/color/photo_rendering.h` | `lutools/src/domain/color/photo_rendering.h` | Layer 4 (`domain`) | Log-logistic neutral display & scene exposure math |
| `lutools/src/domain/color/photo_selective_color.cpp` | `lutools/src/domain/color/photo_selective_color.cpp` | Layer 4 (`domain`) | Selective color domain operator |
| `lutools/src/domain/color/photo_selective_color.h` | `lutools/src/domain/color/photo_selective_color.h` | Layer 4 (`domain`) | Selective color domain operator |
| `lutools/src/domain/color/scopes.cpp` | `lutools/src/domain/color/scopes.cpp` | Layer 4 (`domain`) | RGB/Luma waveform & vectorscope computation |
| `lutools/src/domain/color/scopes.h` | `lutools/src/domain/color/scopes.h` | Layer 4 (`domain`) | RGB/Luma waveform & vectorscope computation |
| `lutools/src/domain/color/scopes_tone_curve.h` | `lutools/src/domain/color/scopes_tone_curve.h` | Layer 4 (`domain`) | Scope tone curve evaluation & non-monotone inversion helpers |
| `lutools/src/domain/effects/chroma_denoise.h` | `lutools/src/domain/effects/chroma_denoise.h` | Layer 4 (`domain`) | Chroma denoise options & diagnostics contract |
| `lutools/src/domain/effects/denoise_tiling.h` | `lutools/src/domain/effects/denoise_tiling.h` | Layer 4 (`domain`) | Denoise tile geometry helper |
| `lutools/src/domain/effects/eaw_denoise_impl.h` | `lutools/src/domain/effects/eaw_denoise_impl.h` | Layer 4 (`domain`) | Edge-avoiding wavelet CPU implementation |
| `lutools/src/domain/effects/noise_model.cpp` | `lutools/src/domain/effects/noise_model.cpp` | Layer 4 (`domain`) | Sparse flat-tile noise estimation model |
| `lutools/src/domain/effects/noise_model.h` | `lutools/src/domain/effects/noise_model.h` | Layer 4 (`domain`) | Sparse flat-tile noise estimation model |
| `lutools/src/domain/effects/object/object_edges.cpp` | `lutools/src/domain/effects/object/object_edges.cpp` | Layer 4 (`domain`) | Object selection: tidies the coarse selection, refines its edges and picks the stored size |
| `lutools/src/domain/effects/object/object_edges.h` | `lutools/src/domain/effects/object/object_edges.h` | Layer 4 (`domain`) | Object selection: tidies the coarse selection, refines its edges and picks the stored size |
| `lutools/src/domain/effects/object/object_prompt.cpp` | `lutools/src/domain/effects/object/object_prompt.cpp` | Layer 4 (`domain`) | Object selection: turns the box and points into model input and picks the candidate |
| `lutools/src/domain/effects/object/object_prompt.h` | `lutools/src/domain/effects/object/object_prompt.h` | Layer 4 (`domain`) | Object selection: turns the box and points into model input and picks the candidate |
| `lutools/src/domain/effects/photo_atmosphere.cpp` | `lutools/src/domain/effects/photo_atmosphere.cpp` | Layer 4 (`domain`) | Dehaze & clarity atmospheric spatial operators |
| `lutools/src/domain/effects/photo_atmosphere.h` | `lutools/src/domain/effects/photo_atmosphere.h` | Layer 4 (`domain`) | Dehaze & clarity atmospheric spatial operators |
| `lutools/src/domain/effects/photo_dehaze_v5.cpp` | `lutools/src/domain/effects/photo_dehaze_v5.cpp` | Layer 4 (`domain`) | BasicV5 ProPhoto dark-channel + guided-filter dehaze operator |
| `lutools/src/domain/effects/photo_dehaze_v5.h` | `lutools/src/domain/effects/photo_dehaze_v5.h` | Layer 4 (`domain`) | BasicV5 ProPhoto dark-channel + guided-filter dehaze operator |
| `lutools/src/domain/effects/photo_clarity_v5.cpp` | `lutools/src/domain/effects/photo_clarity_v5.cpp` | Layer 4 (`domain`) | BasicV5 ProPhoto small-grid local Laplacian + negative blur clarity operator |
| `lutools/src/domain/effects/photo_clarity_v5.h` | `lutools/src/domain/effects/photo_clarity_v5.h` | Layer 4 (`domain`) | BasicV5 ProPhoto small-grid local Laplacian + negative blur clarity operator |
| `lutools/src/domain/effects/photo_texture_v5.cpp` | `lutools/src/domain/effects/photo_texture_v5.cpp` | Layer 4 (`domain`) | BasicV5 ProPhoto shoulder-unrolled guided detail texture operator |
| `lutools/src/domain/effects/photo_texture_v5.h` | `lutools/src/domain/effects/photo_texture_v5.h` | Layer 4 (`domain`) | BasicV5 ProPhoto shoulder-unrolled guided detail texture operator |
| `lutools/src/domain/effects/photo_defringe.cpp` | `lutools/src/domain/effects/photo_defringe.cpp` | Layer 4 (`domain`) | Chromatic aberration defringe operator |
| `lutools/src/domain/effects/photo_defringe.h` | `lutools/src/domain/effects/photo_defringe.h` | Layer 4 (`domain`) | Chromatic aberration defringe operator |
| `lutools/src/domain/effects/photo_effects.cpp` | `lutools/src/domain/effects/photo_effects.cpp` | Layer 4 (`domain`) | Vignette / grain / glow domain effects |
| `lutools/src/domain/effects/photo_effects.h` | `lutools/src/domain/effects/photo_effects.h` | Layer 4 (`domain`) | Vignette / grain / glow domain effects |
| `lutools/src/domain/effects/photo_film_optics.cpp` | `lutools/src/domain/effects/photo_film_optics.cpp` | Layer 4 (`domain`) | Orton / film optics spatial bloom operator |
| `lutools/src/domain/effects/photo_film_optics.h` | `lutools/src/domain/effects/photo_film_optics.h` | Layer 4 (`domain`) | Orton / film optics spatial bloom operator |
| `lutools/src/domain/effects/photo_local_masks.cpp` | `lutools/src/domain/effects/photo_local_masks.cpp` | Layer 4 (`domain`) | Local brush/gradient mask operator (Sink 4 uses domain/tone math) |
| `lutools/src/domain/effects/photo_local_masks_models.cpp` | `lutools/src/domain/effects/photo_local_masks_models.cpp` | Layer 4 (`domain`) | Local mask component validation and equality helpers |
| `lutools/src/domain/effects/photo_local_masks_brush_cache.h` | `lutools/src/domain/effects/photo_local_masks_brush_cache.h` | Layer 4 (`domain`) | Local mask CPU brush prefix LRU cache and stroke geometry precomputation |
| `lutools/src/domain/effects/photo_local_masks_brush_cache.cpp` | `lutools/src/domain/effects/photo_local_masks_brush_cache.cpp` | Layer 4 (`domain`) | Local mask CPU brush prefix LRU cache and stroke geometry precomputation |
| `lutools/src/domain/effects/photo_local_masks.h` | `lutools/src/domain/effects/photo_local_masks.h` | Layer 4 (`domain`) | Local brush/gradient mask operator |
| `lutools/src/domain/effects/photo_sharpen_v2.cpp` | `lutools/src/domain/effects/photo_sharpen_v2.cpp` | Layer 4 (`domain`) | Output & detail sharpening v2 operator |
| `lutools/src/domain/effects/photo_sharpen_v2.h` | `lutools/src/domain/effects/photo_sharpen_v2.h` | Layer 4 (`domain`) | Output & detail sharpening v2 operator |
| `lutools/src/domain/effects/photo_spot_heal.cpp` | `lutools/src/domain/effects/photo_spot_heal.cpp` | Layer 4 (`domain`) | Spot healing & clone patch solver |
| `lutools/src/domain/effects/photo_spot_heal.h` | `lutools/src/domain/effects/photo_spot_heal.h` | Layer 4 (`domain`) | Spot healing & clone patch solver |
| `lutools/src/domain/effects/raster_mask.h` | `lutools/src/domain/effects/raster_mask.h` | Layer 4 (`domain`) | Immutable raster mask pixels, sampling and stack budget |
| `lutools/src/domain/effects/raster_mask_codec.cpp` | `lutools/src/domain/effects/raster_mask_codec.cpp` | Layer 4 (`domain`) | zlib-r8 base64 raster mask encoder & bounded decoder |
| `lutools/src/domain/effects/raster_mask_codec.h` | `lutools/src/domain/effects/raster_mask_codec.h` | Layer 4 (`domain`) | zlib-r8 base64 raster mask encoder & bounded decoder |
| `lutools/src/domain/effects/raster_mask_feather.cpp` | `lutools/src/domain/effects/raster_mask_feather.cpp` | Layer 4 (`domain`) | Soft edges for raster masks |
| `lutools/src/domain/effects/raster_mask_feather.h` | `lutools/src/domain/effects/raster_mask_feather.h` | Layer 4 (`domain`) | Soft edges for raster masks |
| `lutools/src/domain/effects/subject_mask_plan.cpp` | `lutools/src/domain/effects/subject_mask_plan.cpp` | Layer 4 (`domain`) | Subject selection levels, memory policy, box crop, scaling and lens record |
| `lutools/src/domain/effects/subject_mask_plan.h` | `lutools/src/domain/effects/subject_mask_plan.h` | Layer 4 (`domain`) | Subject selection levels, memory policy, box crop, scaling and lens record |
| `lutools/src/domain/effects/wavelet_cache.h` | `lutools/src/domain/effects/wavelet_cache.h` | Layer 4 (`domain`) | Wavelet decomposition cache entry POD |
| `lutools/src/domain/effects/wavelet_denoise.h` | `lutools/src/domain/effects/wavelet_denoise.h` | Layer 4 (`domain`) | Wavelet denoise parameters & diagnostics contract |
| `lutools/src/domain/effects/wavelet_tile.h` | `lutools/src/domain/effects/wavelet_tile.h` | Layer 4 (`domain`) | Wavelet tile strip layout helper |
| `lutools/src/domain/geometry/display_lens_correction.cpp` | `lutools/src/domain/geometry/display_lens_correction.cpp` | Layer 4 (`domain`) | Display-space lens distortion/vignette/CA correction |
| `lutools/src/domain/geometry/display_lens_correction.h` | `lutools/src/domain/geometry/display_lens_correction.h` | Layer 4 (`domain`) | Display-space lens distortion/vignette/CA correction |
| `lutools/src/domain/geometry/inspection_overlay.cpp` | `lutools/src/domain/geometry/inspection_overlay.cpp` | Layer 4 (`domain`) | Non-destructive focus/clipping/grid overlay generator |
| `lutools/src/domain/geometry/inspection_overlay.h` | `lutools/src/domain/geometry/inspection_overlay.h` | Layer 4 (`domain`) | Non-destructive focus/clipping/grid overlay generator |
| `lutools/src/domain/geometry/lens_correction.cpp` | `lutools/src/domain/geometry/lens_correction.cpp` | Layer 4 (`domain`) | Lensfun database & profile correction |
| `lutools/src/domain/geometry/photo_geometry.cpp` | `lutools/src/domain/geometry/photo_geometry.cpp` | Layer 4 (`domain`) | Single-source geometry transform & ROI coordinate math |
| `lutools/src/domain/geometry/photo_geometry.h` | `lutools/src/domain/geometry/photo_geometry.h` | Layer 4 (`domain`) | Single-source geometry transform & ROI coordinate math |
| `lutools/src/domain/geometry/raw_focus_point.cpp` | `lutools/src/domain/geometry/raw_focus_point.cpp` | Layer 4 (`domain`) | RAW AF point metadata & geometry projection |
| `lutools/src/domain/geometry/raw_focus_point.h` | `lutools/src/domain/geometry/raw_focus_point.h` | Layer 4 (`domain`) | RAW AF point metadata & geometry projection |
| `lutools/src/domain/geometry/viewport_pyramid.cpp` | `lutools/src/domain/geometry/viewport_pyramid.cpp` | Layer 4 (`domain`) | Zoomable viewport tile pyramid planner |
| `lutools/src/domain/geometry/viewport_pyramid.h` | `lutools/src/domain/geometry/viewport_pyramid.h` | Layer 4 (`domain`) | Zoomable viewport tile pyramid planner |
| `lutools/src/domain/gpu_plan/chroma_guided_strips.h` | `lutools/src/domain/gpu_plan/chroma_guided_strips.h` | Layer 4 (`domain`) | Sink 1: constexpr chroma guided strip table |
| `lutools/src/domain/gpu_plan/gpu_execution_plan.cpp` | `lutools/src/domain/gpu_plan/gpu_execution_plan.cpp` | Layer 4 (`domain`) | VRAM tier planner (T0/T1/T2/T3) |
| `lutools/src/domain/gpu_plan/gpu_execution_plan.h` | `lutools/src/domain/gpu_plan/gpu_execution_plan.h` | Layer 4 (`domain`) | VRAM tier planner header |
| `lutools/src/domain/gpu_plan/gpu_execution_report.h` | `lutools/src/domain/gpu_plan/gpu_execution_report.h` | Layer 4 (`domain`) | GPU execution report POD |
| `lutools/src/domain/gpu_plan/photo_gpu_stages.cpp` | `lutools/src/domain/gpu_plan/photo_gpu_stages.cpp` | Layer 4 (`domain`) | Per-stage VRAM footprint descriptors |
| `lutools/src/domain/gpu_plan/photo_gpu_stages.h` | `lutools/src/domain/gpu_plan/photo_gpu_stages.h` | Layer 4 (`domain`) | Per-stage VRAM footprint descriptors |
| `lutools/src/domain/gpu_plan/stage_footprint.h` | `lutools/src/domain/gpu_plan/stage_footprint.h` | Layer 4 (`domain`) | Sink 1: constexpr GPU stage footprint table |
| `lutools/src/domain/hdr/hdr_detail.h` | `lutools/src/domain/hdr/hdr_detail.h` | Layer 4 (`domain`) | HDR detail plan & halo contract |
| `lutools/src/domain/hdr/hdr_display.h` | `lutools/src/domain/hdr/hdr_display.h` | Layer 4 (`domain`) | HDR luminance histogram & display mapping contract |
| `lutools/src/domain/hdr/hdr_look.cpp` | `lutools/src/domain/hdr/hdr_look.cpp` | Layer 4 (`domain`) | HDR .cube/.rlook loader & evaluator |
| `lutools/src/domain/hdr/hdr_look.h` | `lutools/src/domain/hdr/hdr_look.h` | Layer 4 (`domain`) | HDR .cube/.rlook loader & evaluator |
| `lutools/src/domain/hdr/hdr_pipeline_types.h` | `lutools/src/domain/hdr/hdr_pipeline_types.h` | Layer 4 (`domain`) | HDR split: camera RAW development & export/stream metadata types |
| `lutools/src/domain/hdr/hdr_rendering_types.h` | `lutools/src/domain/hdr/hdr_rendering_types.h` | Layer 4 (`domain`) | HDR split: HDRToneOptions/HDRColorOptions/HDRRenditionOptions/HDRRoiSpec |
| `lutools/src/domain/recipe/adjustment_field_spec.generated.h` | `lutools/src/domain/recipe/adjustment_field_spec.generated.h` | Layer 4 (`domain`) | Generated adjustment field metadata (scripts/specs/generate.py) |
| `lutools/src/domain/recipe/adjustment_transfer.cpp` | `lutools/src/domain/recipe/adjustment_transfer.cpp` | Layer 4 (`domain`) | Canonical edit transfer & snapshot diff |
| `lutools/src/domain/recipe/adjustment_transfer.h` | `lutools/src/domain/recipe/adjustment_transfer.h` | Layer 4 (`domain`) | Canonical edit transfer & snapshot diff |
| `lutools/src/domain/recipe/adjustment_transfer_apply.cpp` | `lutools/src/domain/recipe/adjustment_transfer_apply.cpp` | Layer 4 (`domain`) | M2b split: prepareTransferJson & recipe application |
| `lutools/src/domain/recipe/adjustment_transfer_curve.h` | `lutools/src/domain/recipe/adjustment_transfer_curve.h` | Layer 4 (`domain`) | Tone curve algorithm matching, normalization & whole-block replacement helpers for transfer |
| `lutools/src/domain/recipe/adjustment_transfer_internal.h` | `lutools/src/domain/recipe/adjustment_transfer_internal.h` | Layer 4 (`domain`) | M2b split: adjustment transfer internal helpers |
| `lutools/src/domain/recipe/adjustment_transfer_payload.cpp` | `lutools/src/domain/recipe/adjustment_transfer_payload.cpp` | Layer 4 (`domain`) | M2b split: recipeToTransferPayload serialization |
| `lutools/src/domain/recipe/agent_policy.generated.h` | `lutools/src/domain/recipe/agent_policy.generated.h` | Layer 4 (`domain`) | Generated agent policy constraints (scripts/specs/generate_agent_policy.py) |
| `lutools/src/domain/recipe/agent_scopes.cpp` | `lutools/src/domain/recipe/agent_scopes.cpp` | Layer 4 (`domain`) | B->S->H agent scope summaries |
| `lutools/src/domain/recipe/agent_scopes.h` | `lutools/src/domain/recipe/agent_scopes.h` | Layer 4 (`domain`) | B->S->H agent scope summaries |
| `lutools/src/domain/recipe/analog_internal.h` | `lutools/src/domain/recipe/analog_internal.h` | Layer 4 (`domain`) | Analog film & optics domain recipe parameters |
| `lutools/src/domain/recipe/bsh_diagnostics.cpp` | `lutools/src/domain/recipe/bsh_diagnostics.cpp` | Layer 4 (`domain`) | B->S->H quantitative image diagnostics |
| `lutools/src/domain/recipe/bsh_diagnostics.h` | `lutools/src/domain/recipe/bsh_diagnostics.h` | Layer 4 (`domain`) | B->S->H quantitative image diagnostics |
| `lutools/src/domain/recipe/capture_sharpening_recipe.cpp` | `lutools/src/domain/recipe/capture_sharpening_recipe.cpp` | Layer 4 (`domain`) | Capture Sharpening v2 recipe JSON, TLV, and cache key helpers |
| `lutools/src/domain/recipe/capture_sharpening_recipe.h` | `lutools/src/domain/recipe/capture_sharpening_recipe.h` | Layer 4 (`domain`) | Capture Sharpening v2 recipe JSON, TLV, and cache key helpers |
| `lutools/src/domain/recipe/edit_recipe_internal.h` | `lutools/src/domain/recipe/edit_recipe_internal.h` | Layer 4 (`domain`) | EditRecipe internal JSON helpers |
| `lutools/src/domain/recipe/edit_recipe_json.cpp` | `lutools/src/domain/recipe/edit_recipe_json.cpp` | Layer 4 (`domain`) | EditRecipe JSON parser/serializer |
| `lutools/src/domain/recipe/edit_recipe_params.h` | `lutools/src/domain/recipe/edit_recipe_params.h` | Layer 4 (`domain`) | EditRecipe <-> RenderParams domain types |
| `lutools/src/domain/recipe/edit_recipe_params_convert.cpp` | `lutools/src/domain/recipe/edit_recipe_params_convert.cpp` | Layer 4 (`domain`) | EditRecipe <-> RenderParams conversion |
| `lutools/src/domain/recipe/edit_recipe_validate.cpp` | `lutools/src/domain/recipe/edit_recipe_validate.cpp` | Layer 4 (`domain`) | EditRecipe schema & range validator |
| `lutools/src/domain/recipe/agent_mask_edit.cpp` | `lutools/src/domain/recipe/agent_mask_edit.cpp` | Layer 4 (`domain`) | Single-source JSON diff-merge engine for agent local mask edits |
| `lutools/src/domain/recipe/agent_mask_edit.h` | `lutools/src/domain/recipe/agent_mask_edit.h` | Layer 4 (`domain`) | Single-source JSON diff-merge engine for agent local mask edits |
| `lutools/src/domain/recipe/agent_mask_edit_components.cpp` | `lutools/src/domain/recipe/agent_mask_edit_components.cpp` | Layer 4 (`domain`) | Component-level diff-merge and final stack validation for agent mask edits |
| `lutools/src/domain/recipe/agent_mask_edit_internal.h` | `lutools/src/domain/recipe/agent_mask_edit_internal.h` | Layer 4 (`domain`) | Internal helpers shared by agent mask edit modules |
| `lutools/src/domain/recipe/agent_mask_edit_shapes.cpp` | `lutools/src/domain/recipe/agent_mask_edit_shapes.cpp` | Layer 4 (`domain`) | Shape payload merge and raster mask matching for agent mask edits |
| `lutools/src/domain/recipe/local_masks_recipe.cpp` | `lutools/src/domain/recipe/local_masks_recipe.cpp` | Layer 4 (`domain`) | Local mask kind table and raster component JSON/RFB1 helpers |
| `lutools/src/domain/recipe/local_masks_recipe.h` | `lutools/src/domain/recipe/local_masks_recipe.h` | Layer 4 (`domain`) | Local mask kind table and raster component JSON/RFB1 helpers |
| `lutools/src/domain/recipe/master_recipe_overlay.cpp` | `lutools/src/domain/recipe/master_recipe_overlay.cpp` | Layer 4 (`domain`) | Single-source v6 master recipe base-preserving overlay math, JSON/TLV, and store validation |
| `lutools/src/domain/recipe/master_recipe_overlay.h` | `lutools/src/domain/recipe/master_recipe_overlay.h` | Layer 4 (`domain`) | Single-source v6 master recipe base-preserving overlay math, JSON/TLV, and store validation |
| `lutools/src/domain/recipe/params_binary_tlv.cpp` | `lutools/src/domain/recipe/params_binary_tlv.cpp` | Layer 4 (`domain`) | RFB1 unified binary TLV encoder/decoder |
| `lutools/src/domain/recipe/params_binary_tlv.h` | `lutools/src/domain/recipe/params_binary_tlv.h` | Layer 4 (`domain`) | RFB1 unified binary TLV tag table (single source of truth) |
| `lutools/src/domain/recipe/processing_migration.cpp` | `lutools/src/domain/recipe/processing_migration.cpp` | Layer 4 (`domain`) | Processing version migration rules |
| `lutools/src/domain/recipe/processing_migration.h` | `lutools/src/domain/recipe/processing_migration.h` | Layer 4 (`domain`) | Processing version migration rules |
| `lutools/src/domain/recipe/render_params.cpp` | `lutools/src/domain/recipe/render_params.cpp` | Layer 4 (`domain`) | RenderParams domain defaults & helpers |
| `lutools/src/domain/recipe/render_params.h` | `lutools/src/domain/recipe/render_params.h` | Layer 4 (`domain`) | RenderParams domain struct |
| `lutools/src/domain/recipe/tone_curve_recipe.h` | `lutools/src/domain/recipe/tone_curve_recipe.h` | Layer 4 (`domain`) | Tone curve algorithm/saturation recipe JSON, validation, and RFB1 TLV helpers |
| `lutools/src/domain/store/ai_model_package.cpp` | `lutools/src/domain/store/ai_model_package.cpp` | Layer 4 (`domain`) | DualDn model package metadata store |
| `lutools/src/domain/store/ai_model_package.h` | `lutools/src/domain/store/ai_model_package.h` | Layer 4 (`domain`) | DualDn model package metadata store |
| `lutools/src/domain/store/batch_journal.cpp` | `lutools/src/domain/store/batch_journal.cpp` | Layer 4 (`domain`) | Resumable batch export journal |
| `lutools/src/domain/store/batch_journal.h` | `lutools/src/domain/store/batch_journal.h` | Layer 4 (`domain`) | Resumable batch export journal |
| `lutools/src/domain/store/diagnostics.cpp` | `lutools/src/domain/store/diagnostics.cpp` | Layer 4 (`domain`) | Sanitized diagnostic bundle writer |
| `lutools/src/domain/store/diagnostics.h` | `lutools/src/domain/store/diagnostics.h` | Layer 4 (`domain`) | Sanitized diagnostic bundle writer |
| `lutools/src/domain/store/edit_store_android_props.cpp` | `lutools/src/domain/store/edit_store_android_props.cpp` | Layer 4 (`domain`) | SQLite edit store Android property adapter |
| `lutools/src/domain/store/edit_store_backup.cpp` | `lutools/src/domain/store/edit_store_backup.cpp` | Layer 4 (`domain`) | Daily online SQLite store backup & corrupt recovery |
| `lutools/src/domain/store/edit_store_backup.h` | `lutools/src/domain/store/edit_store_backup.h` | Layer 4 (`domain`) | Daily online SQLite store backup & corrupt recovery |
| `lutools/src/domain/store/edit_store_gui_bridge.cpp` | `lutools/src/domain/store/edit_store_gui_bridge.cpp` | Layer 4 (`domain`) | SQLite WAL <-> JSON compatibility bridge |
| `lutools/src/domain/store/edit_store_internal.h` | `lutools/src/domain/store/edit_store_internal.h` | Layer 4 (`domain`) | SQLite edit store internal helpers |
| `lutools/src/domain/store/edit_store_legacy_canon.cpp` | `lutools/src/domain/store/edit_store_legacy_canon.cpp` | Layer 4 (`domain`) | Legacy JSON edit migration canonicalizer |
| `lutools/src/domain/store/edit_store_sqlite.cpp` | `lutools/src/domain/store/edit_store_sqlite.cpp` | Layer 4 (`domain`) | Unified SQLite WAL edit/preset store |
| `lutools/src/domain/store/edit_store_identity_resolve.h` | `lutools/src/domain/store/edit_store_identity_resolve.h` | Layer 4 (`domain`) | Content-identity edit resolution and same-location relink transaction helpers |
| `lutools/src/domain/store/edit_store_identity_sql.h` | `lutools/src/domain/store/edit_store_identity_sql.h` | Layer 4 (`domain`) | Content-fingerprint SQLite index, displacement archive, and snapshot relinking helpers |
| `lutools/src/domain/store/edit_store_identity_types.h` | `lutools/src/domain/store/edit_store_identity_types.h` | Layer 4 (`domain`) | Cross-platform file identity JSON parsing, clue comparison, and slice rewriting |
| `lutools/src/domain/store/edit_store_sqlite.h` | `lutools/src/domain/store/edit_store_sqlite.h` | Layer 4 (`domain`) | Unified SQLite WAL edit/preset store |
| `lutools/src/domain/store/edit_store_sqlite_edits.cpp` | `lutools/src/domain/store/edit_store_sqlite_edits.cpp` | Layer 4 (`domain`) | M2c split: per-photo edit CRUD & sidecar queries |
| `lutools/src/domain/store/edit_store_sqlite_identity.cpp` | `lutools/src/domain/store/edit_store_sqlite_identity.cpp` | Layer 4 (`domain`) | Content-identity edit resolve phases and needs-decision handling |
| `lutools/src/domain/store/edit_store_sqlite_identity_index.cpp` | `lutools/src/domain/store/edit_store_sqlite_identity_index.cpp` | Layer 4 (`domain`) | Content-fingerprint index sync, zero-read save fingerprints, list index and backfill |
| `lutools/src/domain/store/edit_store_sqlite_internal.h` | `lutools/src/domain/store/edit_store_sqlite_internal.h` | Layer 4 (`domain`) | M2c split: SQLite WAL store internal helpers |
| `lutools/src/domain/store/edit_store_sqlite_migrate.cpp` | `lutools/src/domain/store/edit_store_sqlite_migrate.cpp` | Layer 4 (`domain`) | M2c split: legacy JSON edit/preset transaction migration |
| `lutools/src/domain/store/edit_store_sqlite_presets.cpp` | `lutools/src/domain/store/edit_store_sqlite_presets.cpp` | Layer 4 (`domain`) | M2c split: preset CRUD & ordering |
| `lutools/src/domain/store/edit_store_sqlite_raii.cpp` | `lutools/src/domain/store/edit_store_sqlite_raii.cpp` | Layer 4 (`domain`) | SQLite handle & transaction RAII |
| `lutools/src/domain/store/edit_store_sqlite_raii.h` | `lutools/src/domain/store/edit_store_sqlite_raii.h` | Layer 4 (`domain`) | SQLite handle & transaction RAII |
| `lutools/src/domain/store/edit_store_sqlite_snapshots.cpp` | `lutools/src/domain/store/edit_store_sqlite_snapshots.cpp` | Layer 4 (`domain`) | M2c split: named snapshot CRUD |
| `lutools/src/domain/store/edit_store_strict_json.cpp` | `lutools/src/domain/store/edit_store_strict_json.cpp` | Layer 4 (`domain`) | Strict JSON field validation for store |
| `lutools/src/domain/store/gui_store.cpp` | `lutools/src/domain/store/gui_store.cpp` | Layer 4 (`domain`) | GUI edits/presets store core |
| `lutools/src/domain/store/gui_store_internal.h` | `lutools/src/domain/store/gui_store_internal.h` | Layer 4 (`domain`) | GUI edits/presets store internal header |
| `lutools/src/domain/store/gui_store_macos.cpp` | `lutools/src/domain/store/gui_store_macos.cpp` | Layer 4 (`domain`) | GUI store macOS path/identity integration |
| `lutools/src/domain/store/gui_store_capture_sharpening.cpp` | `lutools/src/domain/store/gui_store_capture_sharpening.cpp` | Layer 4 (`domain`) | GUI store capture sharpening validation & canonicalization |
| `lutools/src/domain/store/gui_store_capture_sharpening.h` | `lutools/src/domain/store/gui_store_capture_sharpening.h` | Layer 4 (`domain`) | GUI store capture sharpening validation & canonicalization |
| `lutools/src/domain/store/gui_store_tone_curve.h` | `lutools/src/domain/store/gui_store_tone_curve.h` | Layer 4 (`domain`) | GUI store & transfer tone curve algorithm validation and new-curve resolution |
| `lutools/src/domain/store/gui_store_validation.cpp` | `lutools/src/domain/store/gui_store_validation.cpp` | Layer 4 (`domain`) | GUI store schema validation |
| `lutools/src/domain/store/gui_store_windows.cpp` | `lutools/src/domain/store/gui_store_windows.cpp` | Layer 4 (`domain`) | GUI store Windows path integration |
| `lutools/src/domain/tone/parametric_tables.h` | `lutools/src/domain/tone/parametric_tables.h` | Layer 4 (`domain`) | 16 smoothed 65-point single-band reference tables for hue-preserving parametric tone curves |
| `lutools/src/domain/tone/photo_auto_adjust.cpp` | `lutools/src/domain/tone/photo_auto_adjust.cpp` | Layer 4 (`domain`) | Conservative auto-adjust estimator (exposure, WB, contrast, tone endpoints, vibrance) |
| `lutools/src/domain/tone/photo_auto_adjust.h` | `lutools/src/domain/tone/photo_auto_adjust.h` | Layer 4 (`domain`) | Conservative auto-adjust estimator (exposure, WB, contrast, tone endpoints, vibrance) |
| `lutools/src/domain/tone/photo_basic_controls_v3.cpp` | `lutools/src/domain/tone/photo_basic_controls_v3.cpp` | Layer 4 (`domain`) | Basic v3 local-contrast tone field operator |
| `lutools/src/domain/tone/photo_basic_controls_v3.h` | `lutools/src/domain/tone/photo_basic_controls_v3.h` | Layer 4 (`domain`) | Basic v3 local-contrast tone field operator |
| `lutools/src/domain/tone/photo_display_v5_exposure.cpp` | `lutools/src/domain/tone/photo_display_v5_exposure.cpp` | Layer 4 (`domain`) | Basic v5 display-input relative white balance eyedropper solver |
| `lutools/src/domain/tone/photo_display_v5_exposure.h` | `lutools/src/domain/tone/photo_display_v5_exposure.h` | Layer 4 (`domain`) | Basic v5 display-input exposure, Bradford WB, and local-mask math |
| `lutools/src/domain/tone/photo_tone_controls.cpp` | `lutools/src/domain/tone/photo_tone_controls.cpp` | Layer 4 (`domain`) | Exposure/contrast/highlights/shadows/whites/blacks |
| `lutools/src/domain/tone/photo_tone_controls.h` | `lutools/src/domain/tone/photo_tone_controls.h` | Layer 4 (`domain`) | Exposure/contrast/highlights/shadows/whites/blacks |
| `lutools/src/domain/tone/photo_tone_curve.cpp` | `lutools/src/domain/tone/photo_tone_curve.cpp` | Layer 4 (`domain`) | Parametric & spline tone curve evaluator |
| `lutools/src/domain/tone/photo_tone_curve.h` | `lutools/src/domain/tone/photo_tone_curve.h` | Layer 4 (`domain`) | Parametric & spline tone curve evaluator |
| `lutools/src/domain/tone/photo_tone_curve_hue_preserving.h` | `lutools/src/domain/tone/photo_tone_curve_hue_preserving.h` | Layer 4 (`domain`) | ProPhoto working-space hue-preserving & saturation-refined tone curve operator |
| `lutools/src/domain/tone/photo_tone_curve_math.h` | `lutools/src/domain/tone/photo_tone_curve_math.h` | Layer 4 (`domain`) | Sink 4: dual-target tone curve math (shared with photo_tone_curve_shader.h) |
| `lutools/src/domain/tone/photo_tone_math.h` | `lutools/src/domain/tone/photo_tone_math.h` | Layer 4 (`domain`) | Sink 4: dual-target tone curve math (shared with photo_tone_shader.h) |
| `lutools/src/ffi/auto_adjust_session.cpp` | `lutools/src/ffi/auto_adjust_session.cpp` | Layer 7 (`ffi`) | Session entry for `sony2fuji/auto_adjust.h` (C++ only, no C ABI symbol) |
| `lutools/src/ffi/camera_input_profile_c.cpp` | `lutools/src/ffi/camera_input_profile_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/capabilities_ffi.cpp` | `lutools/src/ffi/capabilities_ffi.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/capture_metadata_c.cpp` | `lutools/src/ffi/capture_metadata_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/dcp_compiler_c.cpp` | `lutools/src/ffi/dcp_compiler_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/domain_c.cpp` | `lutools/src/ffi/domain_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/edit_recipe.cpp` | `lutools/src/ffi/edit_recipe.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/export_estimate_ffi.cpp` | `lutools/src/ffi/export_estimate_ffi.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/file_detect_c.cpp` | `lutools/src/ffi/file_detect_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/hdr_session.h` | `lutools/src/ffi/hdr_session.h` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/inspection_c.cpp` | `lutools/src/ffi/inspection_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/lut_compatibility_c.cpp` | `lutools/src/ffi/lut_compatibility_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/object_mask_ffi.cpp` | `lutools/src/ffi/object_mask_ffi.cpp` | Layer 7 (`ffi`) | sony2fuji_object_* C ABI entrypoints |
| `lutools/src/ffi/object_mask_handle.h` | `lutools/src/ffi/object_mask_handle.h` | Layer 7 (`ffi`) | Private layout of the opaque sony2fuji_object_session |
| `lutools/src/ffi/raw_focus_point_c.cpp` | `lutools/src/ffi/raw_focus_point_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/agent_mask_edit_ffi.cpp` | `lutools/src/ffi/agent_mask_edit_ffi.cpp` | Layer 7 (`ffi`) | sony2fuji_apply_agent_mask_edit C ABI entrypoint |
| `lutools/src/ffi/raster_mask_ffi.cpp` | `lutools/src/ffi/raster_mask_ffi.cpp` | Layer 7 (`ffi`) | sony2fuji_raster_mask_* C ABI entrypoints |
| `lutools/src/ffi/subject_mask_ffi.cpp` | `lutools/src/ffi/subject_mask_ffi.cpp` | Layer 7 (`ffi`) | sony2fuji_subject_mask_* C ABI entrypoints |
| `lutools/src/ffi/scopes_ffi.cpp` | `lutools/src/ffi/scopes_ffi.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/session_internal.h` | `lutools/src/ffi/session_internal.h` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/session_registry.cpp` | `lutools/src/ffi/session_registry.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/session_render_ffi.cpp` | `lutools/src/ffi/session_render_ffi.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/sony2fuji_buffer_c.cpp` | `lutools/src/ffi/sony2fuji_buffer_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/sony2fuji_c_internal.h` | `lutools/src/ffi/sony2fuji_c_internal.h` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/sony2fuji_hdr.cpp` | `lutools/src/ffi/sony2fuji_hdr.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/sony2fuji_hdr_export.cpp` | `lutools/src/ffi/sony2fuji_hdr_export.cpp` | Layer 7 (`ffi`) | M2d split: sony2fuji_hdr_export_* C ABI entrypoints |
| `lutools/src/ffi/sony2fuji_hdr_internal.h` | `lutools/src/ffi/sony2fuji_hdr_internal.h` | Layer 7 (`ffi`) | M2d split: HDR FFI session internal helpers |
| `lutools/src/ffi/sony2fuji_hdr_render.cpp` | `lutools/src/ffi/sony2fuji_hdr_render.cpp` | Layer 7 (`ffi`) | M2d split: sony2fuji_hdr_render* & probe/geometry helpers |
| `lutools/src/ffi/sony2fuji_lens_c.cpp` | `lutools/src/ffi/sony2fuji_lens_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/sony_ptpip_c.cpp` | `lutools/src/ffi/sony_ptpip_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/sony_ptpip_session_c.cpp` | `lutools/src/ffi/sony_ptpip_session_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/store_c.cpp` | `lutools/src/ffi/store_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/viewport_pyramid_c.cpp` | `lutools/src/ffi/viewport_pyramid_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/ffi/xmp_c.cpp` | `lutools/src/ffi/xmp_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
| `lutools/src/pipeline/hdr/hdr_detail.cpp` | `lutools/src/pipeline/hdr/hdr_detail.cpp` | Layer 6 (`pipeline`) | HDR detail CPU/GPU dispatcher |
| `lutools/src/pipeline/hdr/hdr_display.cpp` | `lutools/src/pipeline/hdr/hdr_display.cpp` | Layer 6 (`pipeline`) | HDR display mapping CPU/GPU dispatcher |
| `lutools/src/pipeline/hdr/hdr_gpu_facade.cpp` | `lutools/src/pipeline/hdr/hdr_gpu_facade.cpp` | Layer 6 (`pipeline`) | Sink 4: pipeline facade wrapping gpu/hdr_gpu.h for FFI |
| `lutools/src/pipeline/hdr/hdr_gpu_facade.h` | `lutools/src/pipeline/hdr/hdr_gpu_facade.h` | Layer 6 (`pipeline`) | Sink 4: pipeline facade header for FFI HDR GPU access |
| `lutools/src/pipeline/hdr/hdr_pipeline.cpp` | `lutools/src/pipeline/hdr/hdr_pipeline.cpp` | Layer 6 (`pipeline`) | HDR pipeline orchestration & cache |
| `lutools/src/pipeline/hdr/hdr_pipeline.h` | `lutools/src/pipeline/hdr/hdr_pipeline.h` | Layer 6 (`pipeline`) | HDR pipeline orchestration & cache |
| `lutools/src/pipeline/hdr/hdr_rendering.cpp` | `lutools/src/pipeline/hdr/hdr_rendering.cpp` | Layer 6 (`pipeline`) | HDR rendering CPU/GPU orchestrator |
| `lutools/src/pipeline/hdr/hdr_rendering.h` | `lutools/src/pipeline/hdr/hdr_rendering.h` | Layer 6 (`pipeline`) | HDR rendering orchestrator (domain types split to domain/hdr/ in PR-6A) |
| `lutools/src/pipeline/hdr/hdr_stream.cpp` | `lutools/src/pipeline/hdr/hdr_stream.cpp` | Layer 6 (`pipeline`) | Streaming HDR render/encode orchestrator (HDRRowSource split to codecs/ in PR-6A) |
| `lutools/src/pipeline/hdr/hdr_stream.h` | `lutools/src/pipeline/hdr/hdr_stream.h` | Layer 6 (`pipeline`) | Streaming HDR render/encode orchestrator |
| `lutools/src/pipeline/sdr/analog_loader.cpp` | `lutools/src/pipeline/sdr/analog_loader.cpp` | Layer 6 (`pipeline`) | Analog engine dynamic/static registry loader |
| `lutools/src/pipeline/sdr/analog_loader.h` | `lutools/src/pipeline/sdr/analog_loader.h` | Layer 6 (`pipeline`) | Analog engine dynamic/static registry loader |
| `lutools/src/pipeline/sdr/analog_registry.cpp` | `lutools/src/pipeline/sdr/analog_registry.cpp` | Layer 6 (`pipeline`) | Analog engine provider registration |
| `lutools/src/pipeline/sdr/chroma_denoise.cpp` | `lutools/src/pipeline/sdr/chroma_denoise.cpp` | Layer 6 (`pipeline`) | Chroma denoise CPU/GPU pipeline dispatcher |
| `lutools/src/pipeline/sdr/gpu_admission.cpp` | `lutools/src/pipeline/sdr/gpu_admission.cpp` | Layer 6 (`pipeline`) | GPU admission policy evaluator |
| `lutools/src/pipeline/sdr/gpu_admission.h` | `lutools/src/pipeline/sdr/gpu_admission.h` | Layer 6 (`pipeline`) | GPU admission policy evaluator |
| `lutools/src/pipeline/sdr/gpu_capabilities.cpp` | `lutools/src/pipeline/sdr/gpu_capabilities.cpp` | Layer 6 (`pipeline`) | Sink 4: pipeline facade wrapping SDR GPU capability/stats backends for FFI |
| `lutools/src/pipeline/sdr/gpu_capabilities.h` | `lutools/src/pipeline/sdr/gpu_capabilities.h` | Layer 6 (`pipeline`) | Sink 4: pipeline facade header for FFI SDR GPU capabilities & stats |
| `lutools/src/pipeline/sdr/masks/mask_gpu_queue.cpp` | `lutools/src/pipeline/sdr/masks/mask_gpu_queue.cpp` | Layer 6 (`pipeline`) | One turn at a time on the GPU for subject and object selection |
| `lutools/src/pipeline/sdr/masks/mask_gpu_queue.h` | `lutools/src/pipeline/sdr/masks/mask_gpu_queue.h` | Layer 6 (`pipeline`) | One turn at a time on the GPU for subject and object selection |
| `lutools/src/pipeline/sdr/masks/object_mask_session.cpp` | `lutools/src/pipeline/sdr/masks/object_mask_session.cpp` | Layer 6 (`pipeline`) | Object selection session: photo features, answered prompts, edge refinement and fallbacks |
| `lutools/src/pipeline/sdr/masks/object_mask_session.h` | `lutools/src/pipeline/sdr/masks/object_mask_session.h` | Layer 6 (`pipeline`) | Object selection session: photo features, answered prompts, edge refinement and fallbacks |
| `lutools/src/pipeline/sdr/noise_aware_sharpen.cpp` | `lutools/src/pipeline/sdr/noise_aware_sharpen.cpp` | Layer 6 (`pipeline`) | Noise-aware sharpen CPU/GPU dispatcher |
| `lutools/src/pipeline/sdr/noise_aware_sharpen.h` | `lutools/src/pipeline/sdr/noise_aware_sharpen.h` | Layer 6 (`pipeline`) | Noise-aware sharpen CPU/GPU dispatcher |
| `lutools/src/pipeline/sdr/photo_pipeline_look.cpp` | `lutools/src/pipeline/sdr/photo_pipeline_look.cpp` | Layer 6 (`pipeline`) | SDR pipeline look/LUT stage executor |
| `lutools/src/pipeline/sdr/photo_pipeline_post_look.cpp` | `lutools/src/pipeline/sdr/photo_pipeline_post_look.cpp` | Layer 6 (`pipeline`) | SDR pipeline post-look stage executor |
| `lutools/src/pipeline/sdr/photo_pipeline_stages.cpp` | `lutools/src/pipeline/sdr/photo_pipeline_stages.cpp` | Layer 6 (`pipeline`) | SDR pipeline unified CPU stage chain |
| `lutools/src/pipeline/sdr/recipe/pipeline_recipe_wb.cpp` | `lutools/src/pipeline/sdr/recipe/pipeline_recipe_wb.cpp` | Layer 6 (`pipeline`) | Master recipe v6 overlay RAW Auto/Camera/Custom WB resolution |
| `lutools/src/pipeline/sdr/recipe/pipeline_recipe_wb.h` | `lutools/src/pipeline/sdr/recipe/pipeline_recipe_wb.h` | Layer 6 (`pipeline`) | Master recipe v6 overlay RAW Auto/Camera/Custom WB resolution |
| `lutools/src/pipeline/sdr/photo_pipeline_stages.h` | `lutools/src/pipeline/sdr/photo_pipeline_stages.h` | Layer 6 (`pipeline`) | SDR pipeline unified CPU stage chain |
| `lutools/src/pipeline/sdr/photo_pipeline_stages_internal.h` | `lutools/src/pipeline/sdr/photo_pipeline_stages_internal.h` | Layer 6 (`pipeline`) | SDR pipeline internal stage helpers |
| `lutools/src/pipeline/sdr/pipeline.cpp` | `lutools/src/pipeline/sdr/pipeline.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline.h` | `lutools/src/pipeline/sdr/pipeline.h` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_ai.cpp` | `lutools/src/pipeline/sdr/pipeline_ai.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_field_caches.h` | `lutools/src/pipeline/sdr/pipeline_field_caches.h` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_auto_adjust.cpp` | `lutools/src/pipeline/sdr/pipeline_auto_adjust.cpp` | Layer 6 (`pipeline`) | Auto-adjust source decoding, capture luminance and shared WB probe conversion |
| `lutools/src/pipeline/sdr/pipeline_geometry.cpp` | `lutools/src/pipeline/sdr/pipeline_geometry.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_gpu_dispatch.cpp` | `lutools/src/pipeline/sdr/pipeline_gpu_dispatch.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_helpers.cpp` | `lutools/src/pipeline/sdr/pipeline_helpers.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_io.cpp` | `lutools/src/pipeline/sdr/pipeline_io.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/subject_mask_detector.cpp` | `lutools/src/pipeline/sdr/subject_mask_detector.cpp` | Layer 6 (`pipeline`) | Subject selection flow: level step-down, cancellation and mask encoding |
| `lutools/src/pipeline/sdr/subject_mask_detector.h` | `lutools/src/pipeline/sdr/subject_mask_detector.h` | Layer 6 (`pipeline`) | Subject selection flow: level step-down, cancellation and mask encoding |
| `lutools/src/pipeline/sdr/pipeline_lens.cpp` | `lutools/src/pipeline/sdr/pipeline_lens.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_probes.cpp` | `lutools/src/pipeline/sdr/pipeline_probes.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/masks/pipeline_mask_overlay.cpp` | `lutools/src/pipeline/sdr/masks/pipeline_mask_overlay.cpp` | Layer 6 (`pipeline`) | Photo source for mask area previews |
| `lutools/src/pipeline/sdr/masks/pipeline_mask_overlay.h` | `lutools/src/pipeline/sdr/masks/pipeline_mask_overlay.h` | Layer 6 (`pipeline`) | Photo source for mask area previews |
| `lutools/src/pipeline/sdr/pipeline_query.cpp` | `lutools/src/pipeline/sdr/pipeline_query.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_capture_sharpening_mask.cpp` | `lutools/src/pipeline/sdr/pipeline_capture_sharpening_mask.cpp` | Layer 6 (`pipeline`) | Capture sharpening mask preview orchestration |
| `lutools/src/pipeline/sdr/pipeline_raw.cpp` | `lutools/src/pipeline/sdr/pipeline_raw.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_raw_cache.h` | `lutools/src/pipeline/sdr/pipeline_raw_cache.h` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_render.cpp` | `lutools/src/pipeline/sdr/pipeline_render.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_roi.cpp` | `lutools/src/pipeline/sdr/pipeline_roi.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_runtime.h` | `lutools/src/pipeline/sdr/pipeline_runtime.h` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_state.cpp` | `lutools/src/pipeline/sdr/pipeline_state.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_state.h` | `lutools/src/pipeline/sdr/pipeline_state.h` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_viewport_cache.h` | `lutools/src/pipeline/sdr/pipeline_viewport_cache.h` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_x3f.cpp` | `lutools/src/pipeline/sdr/pipeline_x3f.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/wavelet_denoise.cpp` | `lutools/src/pipeline/sdr/wavelet_denoise.cpp` | Layer 6 (`pipeline`) | Wavelet denoise CPU/GPU dispatcher |
| `lutools/src/pipeline/tether/sony_ptpip.cpp` | `lutools/src/pipeline/tether/sony_ptpip.cpp` | Layer 6 (`pipeline`) | Sony PTP/IP camera transport state machine |
| `lutools/src/pipeline/tether/sony_ptpip.h` | `lutools/src/pipeline/tether/sony_ptpip.h` | Layer 6 (`pipeline`) | Sony PTP/IP camera transport state machine |
| `lutools/src/pipeline/tether/sony_ptpip_session.cpp` | `lutools/src/pipeline/tether/sony_ptpip_session.cpp` | Layer 6 (`pipeline`) | Sony PTP/IP tethered session controller |
| `lutools/src/pipeline/tether/sony_ptpip_session.h` | `lutools/src/pipeline/tether/sony_ptpip_session.h` | Layer 6 (`pipeline`) | Sony PTP/IP tethered session controller |
| `lutools/src/platform/file_lock.cpp` | `lutools/src/platform/file_lock.cpp` | Layer 2 (`platform`) | Retained in platform/: OS file lock + NFC path normalization |
| `lutools/src/platform/file_lock.h` | `lutools/src/platform/file_lock.h` | Layer 2 (`platform`) | Retained in platform/: OS file lock API |
| `lutools/src/platform/host_page_size.h` | `lutools/src/platform/host_page_size.h` | Layer 2 (`platform`) | Sink 1: OS host page size query (shared by GPU & pipeline) |
| `lutools/src/platform/photo_fingerprint.h` | `lutools/src/platform/photo_fingerprint.h` | Layer 2 (`platform`) | Single-handle photo content fingerprint sampler, cloud-only guard, and bounded LRU cache |
| `lutools/src/platform/host_memory_budget.cpp` | `lutools/src/platform/host_memory_budget.cpp` | Layer 2 (`platform`) | Sink 2: host memory admission & OOM budget implementation |
| `lutools/src/platform/host_memory_budget.h` | `lutools/src/platform/host_memory_budget.h` | Layer 2 (`platform`) | Sink 2: host memory admission & OOM budget API |
| `lutools/src/platform/sdr_memory_admission.h` | `lutools/src/platform/sdr_memory_admission.h` | Layer 2 (`platform`) | Sink 2: host memory admission hook (switches to platform/host_memory_budget.h in PR-6A) |
| `lutools/src/platform/utf8_nfc.h` | `lutools/src/platform/utf8_nfc.h` | Layer 2 (`platform`) | Retained in platform/: UTF-8 NFC normalization |

---

## 5. Synchronized Consumers & CI Enforcement

All build systems, generators, and contract suites are aligned to the 8-layer `lutools/src/` layout and guarded in CI:

- **DAG & Boundary Gates (`R-ROT-2`)**: `lutools/tools/verify_arch_dag_map.py --strict` and `scripts/ci/test_architecture_boundaries.py` enforce 100% file bijection and zero upward/cyclic `#include` edges, plus `experiments/` isolation and single-source math.
- **Directory & File-Size Gates (`R-ROT-4` / `R-ROT-1`)**: `scripts/ci/test_directory_topology.py` caps directories at 40 direct files, and `scripts/ci/test_source_size_ratchet.py` caps source files at 800 lines and functions at 150 lines.
- **Layering & Shader Guards**: `scripts/ci/test_cli_layering.py` prevents `lutools/src/cli/` from including private `lutools/src/{base,platform,codecs,domain,backends,analog,pipeline,ffi}/` headers; `scripts/ci/test_d3d11_shader_ceilings.py`, `scripts/ci/test_d3d11_vram_allocator.py`, `scripts/ci/test_metal_precompile.py`, `lutools/tests/check_gles_shader.py`, and `lutools/tests/analog_engine_validate_shaders.py` enforce backend shader contracts under `lutools/src/backends/gpu/{common,metal,gles,d3d11}/` and `lutools/src/analog/gpu/`.
- **High-Risk Governance (`R-GOV-1`)**: Changes to shader headers, public C ABI headers, and CI contract ratchets are protected by `scripts/ci/high_risk_paths.py` and `scripts/ci/test_contract_monotonicity.py`.
- **Cross-Platform Builds**: `lutools/CMakeLists.txt`, `lutools/cmake/ai-denoise.cmake`, `lutools/src/analog/CMakeLists.txt`, `RawLabWindows/native/CMakeLists.txt`, `RawLabWindows/Rendering/HDR/CMakeLists.txt`, `RawLabAndroid/app/build.gradle.kts`, and `scripts/specs/generate*.py` consume the 8-layer paths directly.
