# `lutools` 8-Layer Unidirectional Architecture & Decoupling Spec

> **Baseline**: `origin/development` @ `d3d64356f` (PR #1002)
> **Scope**: `lutools/src/` (426 files = 425 C/C++/ObjC++ source & header files + `analog/CMakeLists.txt`)
> **Verification script**: `python3 lutools/tools/verify_arch_dag_map.py`

This document defines the target 8-layer unidirectional `#include` DAG for `lutools/src/`, the independent `analog/` plugin boundary, the four decoupling sinks (`Sink 1..4`) plus intra-`core/` splits required to reach zero cycles, the complete 426-file `git mv` mapping table, and the repo-wide path-sync inventory for `PR-6A` and `PR-7`.

---

## 1. Verified Current `#include` Baseline (`d3d64356f`)

Current `lutools/src/` layout holds 426 files across 7 flat directories: `core/` (243), `gpu/` (81), `ai/` (37), `ffi/` (25), `analog/` (17: 16 code + 1 `CMakeLists.txt`), `platform/` (15), `cli/` (8).

Automated static scanning (`lutools/tools/verify_arch_dag_map.py`) confirms 5 cross-directory cycle / layer-skip clusters on `d3d64356f`:

| Violation Cluster | Observed Edges | Root Cause |
| --- | --- | --- |
| `core <-> gpu` | `33` vs `87` | `core` includes pure planning/budget headers (`gpu_memory_budget.h`, `stage_footprint.h`, `chroma_guided_strips.h`), dual-target shader math headers (`photo_log_shader.h`, `photo_tone_curve_shader.h`, `photo_tone_shader.h`), and backend dispatch headers (`denoise.h`, `hdr_gpu.h`, `photo_gpu.h`, `compute_denoise.h`, `metal_sharpen.h`, `filter_render_scope.h`, `gles_photo.h`, `d3d11_photo.h`, `eaw_gpu.h`); `gpu/metal_photo.mm:28` also carries a dead `#include "core/pipeline_runtime.h"`. |
| `platform <-> core` & `platform -> gpu` | `35` vs `16`, plus `2` | `platform/` holds both OS primitives (`file_lock`, `utf8_nfc`, `hdr_heif`) and codec-coupled image decoders (`display_image*`, `hdr_image*`, `hdr_metadata*`) that pull in `core/` codecs and `gpu/gpu_memory_budget.h`. |
| `core <-> ai` & `ai -> gpu` | `6` vs `12`, plus `3` | `core/pipeline_*` dispatches to `ai/ai_session.h` and `ai/directml_device.h`; `ai/` pulls base primitives (`parallel_pixels.h`, `sha256.h`, `cpu_executor.h`, `processing_cancellation.h`, `atomic_output_transaction.h`), `photo_rendering.h`, `gpu/simulated_vram.h` (2x), and `gpu/dxgi_adapter_policy.h` (1x). |
| `ffi -> gpu` | `6` | `ffi/session_render_ffi.cpp` & `ffi/sony2fuji_buffer_c.cpp` include `gpu/image_stats.h`; `ffi/capabilities_ffi.cpp` directly includes `gpu/{photo_gpu,gles_photo,d3d11_photo}.h`; `ffi/sony2fuji_hdr.cpp` directly includes `gpu/hdr_gpu.h`. |
| `analog -> gpu` + CMake reach-around | `2` + `WIN32` sources | `analog/gpu/d3d11_analog.cpp` includes `gpu/d3d11_allocator.h`, `analog/gpu/metal_analog.mm` includes `../../gpu/metal_texture_limits.h`, and `analog/CMakeLists.txt` compiles `../gpu/d3d11_allocator.cpp` & `../gpu/gpu_memory_budget.cpp` directly on `WIN32`. |

Additionally, projecting the target 8-layer split onto `core/` surfaces 36 total transitional `#include` edges on `d3d64356f` (detailed in Section 3.5), every one of which maps cleanly to `Sink 1..4` or the `PR-6A`/`PR-7` header splits.

---

## 2. Target 8-Layer Unidirectional DAG & `analog/` Plugin Contract

Every `#include` under `lutools/src/` MUST point strictly downward (same-layer or lower-ranked layer) or to frozen public headers under `lutools/include/`.

```mermaid
flowchart TD
    L8["Layer 8: cli/ (8 files)"] --> INC["include/sony2fuji/ (Public C ABI & CLI Headers)"]
    L7["Layer 7: ffi/ (25 files)"] --> L6["Layer 6: pipeline/ (46 files)"]
    L6 --> L5["Layer 5: backends/ (122 files: cpu_hwy, gpu, ai)"]
    L6 --> AN["Plugin: analog/ (17 files, entry header only)"]
    L6 --> L4["Layer 4: domain/ (129 files)"]
    L6 --> L3["Layer 3: codecs/ (47 files)"]
    L5 --> L4
    L5 --> L2["Layer 2: platform/ (8 files)"]
    L5 --> L1["Layer 1: base/ (24 files)"]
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

| Layer / Module | Target Files | Allowed `#include` Targets | Explicitly Forbidden |
| --- | --- | --- | --- |
| **Layer 1: `base/`** | 24 | `include/`, `base/`, C++17 STL / OS threads | `platform/`, `codecs/`, `domain/`, `backends/`, `analog/`, `pipeline/`, `ffi/`, `cli/`, GPU/codec SDKs |
| **Layer 2: `platform/`** | 8 | `include/`, `base/`, `platform/` | `codecs/`, `domain/`, `backends/`, `analog/`, `pipeline/`, `ffi/`, `cli/` |
| **Layer 3: `codecs/`** | 47 | `include/`, `base/`, `platform/`, `codecs/` | `domain/`, `backends/`, `analog/`, `pipeline/`, `ffi/`, `cli/` |
| **Layer 4: `domain/`** | 129 | `include/`, `base/`, `platform/`, `codecs/` (metadata/format types only), `domain/` | `backends/`, `analog/`, `pipeline/`, `ffi/`, `cli/` |
| **Layer 5: `backends/`** | 122 | `include/`, `base/`, `platform/`, `domain/`, `backends/` | `codecs/`, `analog/`, `pipeline/`, `ffi/`, `cli/` |
| **Plugin: `analog/`** | 17 | `include/`, `base/`, `backends/gpu/common/`, `analog/` | `platform/`, `codecs/`, `domain/`, `backends/cpu_hwy/`, `backends/ai/`, `backends/gpu/{metal,gles,d3d11}/`, `pipeline/`, `ffi/`, `cli/` |
| **Layer 6: `pipeline/`** | 46 | `include/`, `base/`, `platform/`, `codecs/`, `domain/`, `backends/`, `analog/analog_engine_entry.h`, `pipeline/` | `analog/` internal headers, `ffi/`, `cli/` |
| **Layer 7: `ffi/`** | 25 | `include/`, `base/`, `platform/`, `codecs/`, `domain/`, `pipeline/`, `ffi/` | `backends/`, `analog/`, `cli/` |
| **Layer 8: `cli/`** | 8 | `include/sony2fuji/`, `cli/` local headers, `nlohmann/` | All private `lutools/src/{base,platform,codecs,domain,backends,analog,pipeline,ffi}/` |

### 2.2 Subdirectory Topology (`domain/` and `backends/`)

- `domain/` (129 files across 8 cohesive domains, each well below the 40-file directory cap):
  - `domain/gpu_plan/` (7): `gpu_admission` stays in `pipeline/`, while `gpu_execution_plan.*`, `gpu_execution_report.h`, `photo_gpu_stages.*`, `stage_footprint.h`, `chroma_guided_strips.h` form the GPU VRAM planning model.
  - `domain/recipe/` (20): `edit_recipe_*`, `render_params.*`, `params_binary_tlv.*`, `adjustment_*`, `agent_*`, `bsh_diagnostics.*`, `processing_migration.*`, `analog_internal.h`.
  - `domain/store/` (20): `edit_store_*`, `gui_store_*`, `batch_journal.*`, `diagnostics.*`, `ai_model_package.*`.
  - `domain/color/` (34): `color_converter`, `dcp_*`, `camera_input_profile`, `lut_*`, `photo_{color,calibration,bw_mixer,point_color,selective_color,color_grading,gamut,lut,lut_contract,rendering}`, `white_balance.*`, `hsl_probe.*`, `scopes.*`.
  - `domain/tone/` (6): `photo_basic_controls_v3.*`, `photo_tone_controls.*`, `photo_tone_curve.*` (+ `photo_tone_math.h`, `photo_tone_curve_math.h` in `PR-6A`).
  - `domain/geometry/` (11): `photo_geometry.*`, `inspection_overlay.*`, `display_lens_correction.*`, `lens_correction.cpp`, `raw_focus_point.*`, `viewport_pyramid.*`.
  - `domain/effects/` (26): `photo_{atmosphere,defringe,effects,film_optics,local_masks,sharpen_v2,spot_heal}.*`, `capture_sharpening.*`, `dual_demosaic_weight.*`, `noise_model.*`, `{chroma_denoise,wavelet_denoise,wavelet_cache,wavelet_tile,denoise_tiling,eaw_denoise_impl}.h`.
  - `domain/hdr/` (5): `hdr_detail.h`, `hdr_display.h`, `hdr_look.*`, `hdr_resample.h` (+ `hdr_rendering_types.h` / `hdr_pipeline_types.h` split in `PR-6A`).
- `backends/` (122 files):
  - `backends/cpu_hwy/` (11): `simd_hwy.*`, `simd_float.h`, `lut_hwy.*`, `photo_color_hwy.*`, `eaw_hwy.*`, `hdr_hwy.*`.
  - `backends/gpu/common/` (35): `photo_gpu.h`, `hdr_gpu.*`, `denoise.*`, `compute_denoise.*`, `eaw_gpu.*`, `lut_gpu*`, `filter_{buffer_pool,render_scope}.h`, `device_retry.h`, `d3d11_allocator.*`, `dxgi_adapter_policy.h`, `metal_texture_limits.h`, `metal_library_loader.h`, `photo_bands.h`, `prelook_bands.h`, `hdr_gpu_bands.h`, and shared `*shader*.h`.
  - `backends/gpu/metal/` (18): `metal_*` + `photo_metal_shaders.h` (+ `metal_stats.h` extracted from `image_stats.h` in `PR-6A`/`PR-7`).
  - `backends/gpu/gles/` (11): `gles_*`.
  - `backends/gpu/d3d11/` (10): `d3d11_*` (excluding `d3d11_allocator.*` which sits in `backends/gpu/common/`).
  - `backends/ai/` (37): `ai_*`, `dualdn_*`, `ansel_*`, `onnx_graph.*`, `coreml_graph*`, `directml_device*`, `model_*`, `noise_profile.*`, `raw_noise_estimate.cpp`, `scene_rgb_adapter.*`, `cache_reader.h`, `windows_file_changes.h`.

### 2.3 `analog/` Independent Plugin Contract

`lutools/src/analog/` (17 files) remains an independent static `OBJECT`/`STATIC` library built via `lutools/src/analog/CMakeLists.txt` (`RAWLAB_ANALOG_LINKED=1` in `sony2fuji_core_objects`).
- Allowed headers: `lutools/include/sony2fuji/**`, `lutools/src/base/**`, `lutools/src/backends/gpu/common/**`, and `lutools/src/analog/**`.
- Exposed entry to `pipeline/`: `analog/analog_engine_entry.h` only (loaded by `pipeline/analog_loader.*` and `pipeline/analog_registry.cpp`).
- Forbidden: reaching into `platform/`, `codecs/`, `domain/`, `backends/gpu/{metal,gles,d3d11}/`, `backends/ai/`, `backends/cpu_hwy/`, `pipeline/`, `ffi/`, or `cli/`.

---

## 3. Decoupling Design (`Sink 1..4` & `PR-6A`/`PR-7` Splits)

### 3.1 Sink 1 — GPU Planning & Stats Contracts (`gpu/` -> `base/` & `domain/gpu_plan/`)

1. **`gpu_memory_budget.{h,cpp}` + `simulated_vram.h` -> `base/`**:
   - `base/gpu_memory_budget.h` keeps `struct IDXGIAdapter;` forward declaration under `#if defined(_WIN32)` with zero `<dxgi1_4.h>` or `<wrl/client.h>` includes.
   - `queryD3D11AdapterMemory(IDXGIAdapter*)` (currently lines 19-22 & DXGI query implementation in `gpu/gpu_memory_budget.cpp`) moves into `backends/gpu/common/dxgi_adapter_policy.cpp` (or `backends/gpu/d3d11/d3d11_adapter_query.cpp`), leaving `base/gpu_memory_budget.cpp` 100% free of GPU SDK headers.
   - `platform/`, `codecs/`, `domain/`, `backends/`, and `analog/` all include `base/gpu_memory_budget.h` directly.
2. **`stage_footprint.h` + `chroma_guided_strips.h` -> `domain/gpu_plan/`**:
   - Pure constexpr tables with zero GPU API dependencies; eliminates `core/gpu_execution_plan.*` and `core/photo_gpu_stages.h` upward edges into `gpu/`.
3. **`image_stats.{h,cpp}` Split (`base/` vs `backends/gpu/metal/`)**:
   - `ImageStats` POD struct + `computeImageStatsCPU(...)` move to `base/image_stats.{h,cpp}` (depends solely on `base/pixel_buffer.h` + `base/parallel_pixels.h`).
   - `MetalImageStatsJob`, `computeImageStatsMetal*`, `encodeImageStatsMetalTexture`, `readImageStatsMetalJob` move to `backends/gpu/metal/metal_stats.h` (implemented in `backends/gpu/metal/metal_stats.mm`).
   - `ffi/session_render_ffi.cpp` only consumes `ImageStats` POD via `base/image_stats.h`; `ffi/sony2fuji_buffer_c.cpp` calls `base/image_stats.h` for CPU analysis and routes its `computeImageStatsMetal(...)` call through a thin `pipeline/` dispatch helper, removing all `ffi -> gpu` edges.

### 3.2 Sink 2 — `platform/` vs `codecs/` Clean Split

1. **Pure OS & Host Memory Admission stay in `platform/`**:
   - `file_lock.{h,cpp}`, `utf8_nfc.h`, `hdr_heif.{h,cpp}`, `hdr_heif_color.{h,cpp}` remain in `platform/`.
   - Extract `formatMemoryUnit`, `formatMemoryPair`, `hdr::Error`, `throwOutOfMemory`, `admitMemory`, `admitStreamingMemory`, and `availableMemoryTestOverride` from `platform/hdr_image*` into `platform/host_memory_budget.{h,cpp}`; `platform/sdr_memory_admission.h` then includes `platform/host_memory_budget.h` instead of `codecs/hdr_image.h`.
2. **Image/Container Codecs relocate to `codecs/`**:
   - `display_image.h`, `display_image.cpp`, `display_image_windows.cpp`, `hdr_image.h`, `hdr_image_apple.mm`, `hdr_image_portable.cpp`, `hdr_metadata.{h,cpp}` move into `codecs/`.
   - Move `HDRQuality` and `HDRImagePair` into `base/hdr_types.h`, and move `HDRRowSource` + `openJPEGRows` out of `hdr_stream.h` into `codecs/hdr_jpeg.h` (or `codecs/hdr_row_source.h`). Then `codecs/hdr_image.h`, `codecs/hdr_jpeg.h`, and `codecs/proraw_source.h` depend solely on `base/` and `platform/`, never `domain/` or `pipeline/`.
   - Decouple `platform/hdr_heif.cpp` from `codecs/hdr_metadata.h` by passing an extracted `base/` EXIF/ICC/XMP metadata POD struct (or relocating `hdr_heif*` to `codecs/` if HEIF codec parsing expands).

### 3.3 Sink 3 — `analog/` Decoupling from `gpu/` Internals

1. Relocate `gpu/d3d11_allocator.{h,cpp}` and `gpu/metal_texture_limits.h` into `backends/gpu/common/`.
2. Update `analog/gpu/d3d11_analog.cpp` to include `"backends/gpu/common/d3d11_allocator.h"` (retaining `d3d11CreateBuffer`, `d3d11CreateTexture2D`, `d3d11CreateTexture3D` calls required by `scripts/ci/test_d3d11_vram_allocator.py`) and `analog/gpu/metal_analog.mm` to include `"backends/gpu/common/metal_texture_limits.h"`.
3. In `lutools/src/analog/CMakeLists.txt` (`PR-6A`/`PR-7`), remove the `../gpu/d3d11_allocator.cpp` & `../gpu/gpu_memory_budget.cpp` reach-around `target_sources` and `target_include_directories(... "..")`. Instead, link/consume a small `rawlab_gpu_common` `OBJECT`/`STATIC` library providing `base/gpu_memory_budget.cpp` + `backends/gpu/common/d3d11_allocator.cpp`, and expose include paths strictly to `lutools/include/`, `lutools/src/base/`, and `lutools/src/backends/gpu/common/`.

### 3.4 Sink 4 — Dual-Target Math Split, Dead Include Removal & `pipeline/` Facades

1. **Dead Include Removal (`PR-6A`/`PR-7` ONLY — untouched in `PR-0`)**:
   - Remove unused `#include "core/pipeline_runtime.h"` in `gpu/metal_photo.mm:28` (and unused `#include "core/photo_pipeline_stages.h"` in `gpu/gles_photo.cpp:13`).
2. **Dual-Target CPU+Shader Math Split**:
   - Extract pure inline C++/Metal/HLSL/GLSL math bodies from `gpu/photo_log_shader.h` -> `domain/color/photo_log_math.h`, `gpu/photo_tone_curve_shader.h` -> `domain/tone/photo_tone_curve_math.h`, and `gpu/photo_tone_shader.h` -> `domain/tone/photo_tone_math.h`.
   - `domain/color/color_converter.cpp`, `domain/color/photo_lut.h`, `domain/effects/photo_local_masks.cpp`, and `pipeline/photo_pipeline_post_look.cpp` include the `domain/` math headers; `backends/gpu/common/*_shader.h` `#include` those same `domain/` math headers so single-source math is preserved.
3. **`pipeline/` Dispatch & `ffi/` Facades**:
   - Move `pipeline_*.cpp`, `pipeline_runtime.h`, `pipeline_*_cache.h`, `photo_pipeline_*`, `hdr_pipeline.*`, `hdr_stream.*`, `gpu_admission.*`, and GPU-dispatching implementations (`chroma_denoise.cpp`, `noise_aware_sharpen.cpp`, `wavelet_denoise.cpp`, `hdr_detail.cpp`, `hdr_display.cpp`, `hdr_rendering.cpp`) into `pipeline/`.
   - Extract pure HDR recipe/ROI parameter structs (`HDRToneOptions`, `HDRColorOptions`, `HDRRenditionOptions`, `HDRRenderOptions`, `HDRRoiSpec`) out of `hdr_rendering.h` / `hdr_pipeline.h` into `domain/hdr/hdr_rendering_types.h` (and `hdr_gpu.h` uses `domain/hdr/hdr_rendering_types.h`), resolving `backends/gpu/common/hdr_gpu.h`, `domain/recipe/edit_recipe_params.h`, and `domain/color/hsl_probe.cpp`.
   - Add `pipeline/gpu_capabilities.{h,cpp}` and `pipeline/hdr_gpu_facade.{h,cpp}` so `ffi/capabilities_ffi.cpp` and `ffi/sony2fuji_hdr.cpp` never include `backends/gpu/*`.
4. **`PR-6A` `raw_processor.cpp` & `cpu_hwy` Boundary Cleanups**:
   - Split post-demosaic DSP calls (`capture_sharpening`, `dual_demosaic_weight`, `white_balance`, `photo_rendering::sceneExposureEV`) out of `codecs/raw_processor.cpp` into `pipeline/pipeline_raw.cpp` (or sink pure gain math to `base/`), eliminating `codecs -> domain`.
   - Sink stateless SIMD strip/row-convolution primitives (`simd_float.h`, `simd_hwy.{h,cpp}`, `hdr_hwy.{h,cpp}` or a `base/simd_ops.h` abstraction) to `base/` (or dispatch via `pipeline/`) so `codecs/` (`rendered_dng.cpp`, `hdr_jpeg.cpp`) and `domain/` (`photo_atmosphere.cpp`, `photo_defringe.cpp`, `photo_sharpen_v2.cpp`, `bsh_diagnostics.cpp`, `hdr_resample.h`) carry zero `-> backends/cpu_hwy/` edges.

### 3.5 Complete Transitional Baseline Exceptions (36 Edges on `d3d64356f`)

`lutools/tools/verify_arch_dag_map.py` accounts for exactly these 36 baseline `#include` edges (and fails non-zero on any other upward/forbidden edge):
- **Sink 2 (`platform -> codecs`, 4)**: `platform/hdr_heif.h -> hdr_image.h`, `platform/hdr_heif_color.cpp -> hdr_image.h`, `platform/hdr_heif.cpp -> hdr_metadata.h`, `platform/sdr_memory_admission.h -> hdr_image.h`.
- **Sink 4 dead includes (`gpu -> pipeline`, 2)**: `gpu/metal_photo.mm:28 -> pipeline_runtime.h`, `gpu/gles_photo.cpp:13 -> photo_pipeline_stages.h`.
- **Sink 4 dual-target math (`domain -> gpu`, 4)**: `color_converter.cpp -> photo_log_shader.h`, `photo_lut.h -> photo_log_shader.h`, `photo_local_masks.cpp -> photo_tone_curve_shader.h` & `photo_tone_shader.h`.
- **Sink 4 `ffi -> gpu` (4)**: `capabilities_ffi.cpp -> photo_gpu.h`, `gles_photo.h`, `d3d11_photo.h`; `sony2fuji_hdr.cpp -> hdr_gpu.h`.
- **HDR types/stream split (`gpu/domain/codecs -> pipeline`, 9)**: `hdr_gpu.h -> hdr_rendering.h`, `hdr_image.h -> hdr_rendering.h` & `hdr_stream.h`, `hdr_jpeg.h -> hdr_rendering.h`, `hdr_jpeg.cpp -> hdr_stream.h`, `proraw_source.h -> hdr_stream.h`, `hsl_probe.cpp -> hdr_rendering.h`, `edit_recipe_params.h -> hdr_pipeline.h` & `hdr_rendering.h`.
- **RAW/Codec -> Domain split (`codecs -> domain`, 6)**: `raw_processor.cpp -> {photo_rendering.h, white_balance.h, capture_sharpening.h, dual_demosaic_weight.h}`, `raw_processor_dual.h -> dual_demosaic_weight.h`, `hdr_jpeg.cpp -> hdr_resample.h`.
- **Stateless SIMD / CPU-Hwy split (`codecs/domain -> backends/cpu_hwy`, 7)**: `rendered_dng.cpp -> simd_float.h`, `photo_atmosphere.cpp -> simd_float.h`, `photo_defringe.cpp -> simd_float.h`, `photo_sharpen_v2.cpp -> simd_float.h`, `bsh_diagnostics.cpp -> simd_float.h`, `hdr_jpeg.cpp -> hdr_hwy.h`, `hdr_resample.h -> hdr_hwy.h`.

---

## 4. Complete File-by-File `git mv` Mapping Table (426 Files)

Every file currently under `lutools/src/` (425 code files + `analog/CMakeLists.txt` = 426 files) is mapped below 1-to-1.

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
| `lutools/src/backends/ai/onnx_graph.cpp` | `lutools/src/backends/ai/onnx_graph.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/onnx_graph.h` | `lutools/src/backends/ai/onnx_graph.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/raw_noise_estimate.cpp` | `lutools/src/backends/ai/raw_noise_estimate.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/scene_rgb_adapter.cpp` | `lutools/src/backends/ai/scene_rgb_adapter.cpp` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
| `lutools/src/backends/ai/scene_rgb_adapter.h` | `lutools/src/backends/ai/scene_rgb_adapter.h` | Layer 5 (`backends`) | DualDn/Ansel AI GPU inference backend (Core ML / DirectML / ONNX) |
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
| `lutools/src/backends/gpu/common/photo_log_shader.h` | `lutools/src/backends/gpu/common/photo_log_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
| `lutools/src/backends/gpu/common/photo_spatial_shader.h` | `lutools/src/backends/gpu/common/photo_spatial_shader.h` | Layer 5 (`backends`) | Shared cross-backend GPU interface, planner, allocator, or shader |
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
| `lutools/src/base/atomic_output_transaction.cpp` | `lutools/src/base/atomic_output_transaction.cpp` | Layer 1 (`base`) | Sink from core/: atomic file commit primitive |
| `lutools/src/base/atomic_output_transaction.h` | `lutools/src/base/atomic_output_transaction.h` | Layer 1 (`base`) | Sink from core/: atomic file commit primitive |
| `lutools/src/base/cpu_executor.cpp` | `lutools/src/base/cpu_executor.cpp` | Layer 1 (`base`) | Sink from core/: bounded thread-pool executor |
| `lutools/src/base/cpu_executor.h` | `lutools/src/base/cpu_executor.h` | Layer 1 (`base`) | Sink from core/: bounded thread-pool executor |
| `lutools/src/base/demosaic_counter.h` | `lutools/src/base/demosaic_counter.h` | Layer 1 (`base`) | Thread-local demosaic counter scope (shared by codecs & pipeline) |
| `lutools/src/base/geometry_types.h` | `lutools/src/base/geometry_types.h` | Layer 1 (`base`) | Sink 2: RoiSubRect POD & EXIF 8-orientation buffer helper (shared by codecs & domain/geometry) |
| `lutools/src/base/gpu_memory_budget.cpp` | `lutools/src/base/gpu_memory_budget.cpp` | Layer 1 (`base`) | Sink 1: pure budget math (DXGI query split to backends/gpu/common/dxgi_adapter_policy.cpp) |
| `lutools/src/base/gpu_memory_budget.h` | `lutools/src/base/gpu_memory_budget.h` | Layer 1 (`base`) | Sink 1: GPU memory budget POD & formulas (forward IDXGIAdapter only) |
| `lutools/src/base/hdr_half.h` | `lutools/src/base/hdr_half.h` | Layer 1 (`base`) | Sink from core/: IEEE binary16 POD helpers |
| `lutools/src/base/hdr_progress.h` | `lutools/src/base/hdr_progress.h` | Layer 1 (`base`) | Sink from core/: progress callback primitive |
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
| `lutools/src/cli/agent_commands.cpp` | `lutools/src/cli/agent_commands.cpp` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
| `lutools/src/cli/agent_commands.h` | `lutools/src/cli/agent_commands.h` | Layer 8 (`cli`) | CLI shell (include/sony2fuji/ public headers only) |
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
| `lutools/src/codecs/hdr/hdr_heif.cpp` | `lutools/src/codecs/hdr/hdr_heif.cpp` | Layer 3 (`codecs`) | Retained in platform/: OS/libheif codec adapter (Sink 2 decouples metadata) |
| `lutools/src/codecs/hdr/hdr_heif.h` | `lutools/src/codecs/hdr/hdr_heif.h` | Layer 3 (`codecs`) | Retained in platform/: HEIF adapter header (Sink 2 replaces hdr_image.h) |
| `lutools/src/codecs/hdr/hdr_heif_color.cpp` | `lutools/src/codecs/hdr/hdr_heif_color.cpp` | Layer 3 (`codecs`) | Retained in platform/: HEIF color conversion (Sink 2 replaces hdr_image.h) |
| `lutools/src/codecs/hdr/hdr_heif_color.h` | `lutools/src/codecs/hdr/hdr_heif_color.h` | Layer 3 (`codecs`) | Retained in platform/: HEIF color contract |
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
| `lutools/src/codecs/raster/display_image.cpp` | `lutools/src/codecs/raster/display_image.cpp` | Layer 3 (`codecs`) | Sink 2: raster display image decoder (POSIX/Apple) |
| `lutools/src/codecs/raster/display_image.h` | `lutools/src/codecs/raster/display_image.h` | Layer 3 (`codecs`) | Sink 2: raster display image decoder API |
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
| `lutools/src/codecs/raster/xmp_import.h` | `lutools/src/codecs/raster/xmp_import.h` | Layer 3 (`codecs`) | XMP sidecar parser |
| `lutools/src/codecs/raw/capture_sharpening.cpp` | `lutools/src/codecs/raw/capture_sharpening.cpp` | Layer 3 (`codecs`) | v4 capture sharpening DSP operator |
| `lutools/src/codecs/raw/capture_sharpening.h` | `lutools/src/codecs/raw/capture_sharpening.h` | Layer 3 (`codecs`) | v4 capture sharpening DSP operator |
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
| `lutools/src/domain/effects/chroma_denoise.h` | `lutools/src/domain/effects/chroma_denoise.h` | Layer 4 (`domain`) | Chroma denoise options & diagnostics contract |
| `lutools/src/domain/effects/denoise_tiling.h` | `lutools/src/domain/effects/denoise_tiling.h` | Layer 4 (`domain`) | Denoise tile geometry helper |
| `lutools/src/domain/effects/eaw_denoise_impl.h` | `lutools/src/domain/effects/eaw_denoise_impl.h` | Layer 4 (`domain`) | Edge-avoiding wavelet CPU implementation |
| `lutools/src/domain/effects/noise_model.cpp` | `lutools/src/domain/effects/noise_model.cpp` | Layer 4 (`domain`) | Sparse flat-tile noise estimation model |
| `lutools/src/domain/effects/noise_model.h` | `lutools/src/domain/effects/noise_model.h` | Layer 4 (`domain`) | Sparse flat-tile noise estimation model |
| `lutools/src/domain/effects/photo_atmosphere.cpp` | `lutools/src/domain/effects/photo_atmosphere.cpp` | Layer 4 (`domain`) | Dehaze & clarity atmospheric spatial operators |
| `lutools/src/domain/effects/photo_atmosphere.h` | `lutools/src/domain/effects/photo_atmosphere.h` | Layer 4 (`domain`) | Dehaze & clarity atmospheric spatial operators |
| `lutools/src/domain/effects/photo_defringe.cpp` | `lutools/src/domain/effects/photo_defringe.cpp` | Layer 4 (`domain`) | Chromatic aberration defringe operator |
| `lutools/src/domain/effects/photo_defringe.h` | `lutools/src/domain/effects/photo_defringe.h` | Layer 4 (`domain`) | Chromatic aberration defringe operator |
| `lutools/src/domain/effects/photo_effects.cpp` | `lutools/src/domain/effects/photo_effects.cpp` | Layer 4 (`domain`) | Vignette / grain / glow domain effects |
| `lutools/src/domain/effects/photo_effects.h` | `lutools/src/domain/effects/photo_effects.h` | Layer 4 (`domain`) | Vignette / grain / glow domain effects |
| `lutools/src/domain/effects/photo_film_optics.cpp` | `lutools/src/domain/effects/photo_film_optics.cpp` | Layer 4 (`domain`) | Orton / film optics spatial bloom operator |
| `lutools/src/domain/effects/photo_film_optics.h` | `lutools/src/domain/effects/photo_film_optics.h` | Layer 4 (`domain`) | Orton / film optics spatial bloom operator |
| `lutools/src/domain/effects/photo_local_masks.cpp` | `lutools/src/domain/effects/photo_local_masks.cpp` | Layer 4 (`domain`) | Local brush/gradient mask operator (Sink 4 uses domain/tone math) |
| `lutools/src/domain/effects/photo_local_masks.h` | `lutools/src/domain/effects/photo_local_masks.h` | Layer 4 (`domain`) | Local brush/gradient mask operator |
| `lutools/src/domain/effects/photo_sharpen_v2.cpp` | `lutools/src/domain/effects/photo_sharpen_v2.cpp` | Layer 4 (`domain`) | Output & detail sharpening v2 operator |
| `lutools/src/domain/effects/photo_sharpen_v2.h` | `lutools/src/domain/effects/photo_sharpen_v2.h` | Layer 4 (`domain`) | Output & detail sharpening v2 operator |
| `lutools/src/domain/effects/photo_spot_heal.cpp` | `lutools/src/domain/effects/photo_spot_heal.cpp` | Layer 4 (`domain`) | Spot healing & clone patch solver |
| `lutools/src/domain/effects/photo_spot_heal.h` | `lutools/src/domain/effects/photo_spot_heal.h` | Layer 4 (`domain`) | Spot healing & clone patch solver |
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
| `lutools/src/domain/recipe/adjustment_transfer_internal.h` | `lutools/src/domain/recipe/adjustment_transfer_internal.h` | Layer 4 (`domain`) | M2b split: adjustment transfer internal helpers |
| `lutools/src/domain/recipe/adjustment_transfer_payload.cpp` | `lutools/src/domain/recipe/adjustment_transfer_payload.cpp` | Layer 4 (`domain`) | M2b split: recipeToTransferPayload serialization |
| `lutools/src/domain/recipe/agent_policy.generated.h` | `lutools/src/domain/recipe/agent_policy.generated.h` | Layer 4 (`domain`) | Generated agent policy constraints (scripts/specs/generate_agent_policy.py) |
| `lutools/src/domain/recipe/agent_scopes.cpp` | `lutools/src/domain/recipe/agent_scopes.cpp` | Layer 4 (`domain`) | B->S->H agent scope summaries |
| `lutools/src/domain/recipe/agent_scopes.h` | `lutools/src/domain/recipe/agent_scopes.h` | Layer 4 (`domain`) | B->S->H agent scope summaries |
| `lutools/src/domain/recipe/analog_internal.h` | `lutools/src/domain/recipe/analog_internal.h` | Layer 4 (`domain`) | Analog film & optics domain recipe parameters |
| `lutools/src/domain/recipe/bsh_diagnostics.cpp` | `lutools/src/domain/recipe/bsh_diagnostics.cpp` | Layer 4 (`domain`) | B->S->H quantitative image diagnostics |
| `lutools/src/domain/recipe/bsh_diagnostics.h` | `lutools/src/domain/recipe/bsh_diagnostics.h` | Layer 4 (`domain`) | B->S->H quantitative image diagnostics |
| `lutools/src/domain/recipe/edit_recipe_internal.h` | `lutools/src/domain/recipe/edit_recipe_internal.h` | Layer 4 (`domain`) | EditRecipe internal JSON helpers |
| `lutools/src/domain/recipe/edit_recipe_json.cpp` | `lutools/src/domain/recipe/edit_recipe_json.cpp` | Layer 4 (`domain`) | EditRecipe JSON parser/serializer |
| `lutools/src/domain/recipe/edit_recipe_params.h` | `lutools/src/domain/recipe/edit_recipe_params.h` | Layer 4 (`domain`) | EditRecipe <-> RenderParams domain types |
| `lutools/src/domain/recipe/edit_recipe_params_convert.cpp` | `lutools/src/domain/recipe/edit_recipe_params_convert.cpp` | Layer 4 (`domain`) | EditRecipe <-> RenderParams conversion |
| `lutools/src/domain/recipe/edit_recipe_validate.cpp` | `lutools/src/domain/recipe/edit_recipe_validate.cpp` | Layer 4 (`domain`) | EditRecipe schema & range validator |
| `lutools/src/domain/recipe/params_binary_tlv.cpp` | `lutools/src/domain/recipe/params_binary_tlv.cpp` | Layer 4 (`domain`) | RFB1 unified binary TLV encoder/decoder |
| `lutools/src/domain/recipe/params_binary_tlv.h` | `lutools/src/domain/recipe/params_binary_tlv.h` | Layer 4 (`domain`) | RFB1 unified binary TLV tag table (single source of truth) |
| `lutools/src/domain/recipe/processing_migration.cpp` | `lutools/src/domain/recipe/processing_migration.cpp` | Layer 4 (`domain`) | Processing version migration rules |
| `lutools/src/domain/recipe/processing_migration.h` | `lutools/src/domain/recipe/processing_migration.h` | Layer 4 (`domain`) | Processing version migration rules |
| `lutools/src/domain/recipe/render_params.cpp` | `lutools/src/domain/recipe/render_params.cpp` | Layer 4 (`domain`) | RenderParams domain defaults & helpers |
| `lutools/src/domain/recipe/render_params.h` | `lutools/src/domain/recipe/render_params.h` | Layer 4 (`domain`) | RenderParams domain struct |
| `lutools/src/domain/store/ai_model_package.cpp` | `lutools/src/domain/store/ai_model_package.cpp` | Layer 4 (`domain`) | DualDn model package metadata store |
| `lutools/src/domain/store/ai_model_package.h` | `lutools/src/domain/store/ai_model_package.h` | Layer 4 (`domain`) | DualDn model package metadata store |
| `lutools/src/domain/store/batch_journal.cpp` | `lutools/src/domain/store/batch_journal.cpp` | Layer 4 (`domain`) | Resumable batch export journal |
| `lutools/src/domain/store/batch_journal.h` | `lutools/src/domain/store/batch_journal.h` | Layer 4 (`domain`) | Resumable batch export journal |
| `lutools/src/domain/store/diagnostics.cpp` | `lutools/src/domain/store/diagnostics.cpp` | Layer 4 (`domain`) | Sanitized diagnostic bundle writer |
| `lutools/src/domain/store/diagnostics.h` | `lutools/src/domain/store/diagnostics.h` | Layer 4 (`domain`) | Sanitized diagnostic bundle writer |
| `lutools/src/domain/store/edit_store_android_props.cpp` | `lutools/src/domain/store/edit_store_android_props.cpp` | Layer 4 (`domain`) | SQLite edit store Android property adapter |
| `lutools/src/domain/store/edit_store_gui_bridge.cpp` | `lutools/src/domain/store/edit_store_gui_bridge.cpp` | Layer 4 (`domain`) | SQLite WAL <-> JSON compatibility bridge |
| `lutools/src/domain/store/edit_store_internal.h` | `lutools/src/domain/store/edit_store_internal.h` | Layer 4 (`domain`) | SQLite edit store internal helpers |
| `lutools/src/domain/store/edit_store_legacy_canon.cpp` | `lutools/src/domain/store/edit_store_legacy_canon.cpp` | Layer 4 (`domain`) | Legacy JSON edit migration canonicalizer |
| `lutools/src/domain/store/edit_store_sqlite.cpp` | `lutools/src/domain/store/edit_store_sqlite.cpp` | Layer 4 (`domain`) | Unified SQLite WAL edit/preset store |
| `lutools/src/domain/store/edit_store_sqlite.h` | `lutools/src/domain/store/edit_store_sqlite.h` | Layer 4 (`domain`) | Unified SQLite WAL edit/preset store |
| `lutools/src/domain/store/edit_store_sqlite_edits.cpp` | `lutools/src/domain/store/edit_store_sqlite_edits.cpp` | Layer 4 (`domain`) | M2c split: per-photo edit CRUD & sidecar queries |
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
| `lutools/src/domain/store/gui_store_validation.cpp` | `lutools/src/domain/store/gui_store_validation.cpp` | Layer 4 (`domain`) | GUI store schema validation |
| `lutools/src/domain/store/gui_store_windows.cpp` | `lutools/src/domain/store/gui_store_windows.cpp` | Layer 4 (`domain`) | GUI store Windows path integration |
| `lutools/src/domain/tone/photo_basic_controls_v3.cpp` | `lutools/src/domain/tone/photo_basic_controls_v3.cpp` | Layer 4 (`domain`) | Basic v3 local-contrast tone field operator |
| `lutools/src/domain/tone/photo_basic_controls_v3.h` | `lutools/src/domain/tone/photo_basic_controls_v3.h` | Layer 4 (`domain`) | Basic v3 local-contrast tone field operator |
| `lutools/src/domain/tone/photo_tone_controls.cpp` | `lutools/src/domain/tone/photo_tone_controls.cpp` | Layer 4 (`domain`) | Exposure/contrast/highlights/shadows/whites/blacks |
| `lutools/src/domain/tone/photo_tone_controls.h` | `lutools/src/domain/tone/photo_tone_controls.h` | Layer 4 (`domain`) | Exposure/contrast/highlights/shadows/whites/blacks |
| `lutools/src/domain/tone/photo_tone_curve.cpp` | `lutools/src/domain/tone/photo_tone_curve.cpp` | Layer 4 (`domain`) | Parametric & spline tone curve evaluator |
| `lutools/src/domain/tone/photo_tone_curve.h` | `lutools/src/domain/tone/photo_tone_curve.h` | Layer 4 (`domain`) | Parametric & spline tone curve evaluator |
| `lutools/src/domain/tone/photo_tone_curve_math.h` | `lutools/src/domain/tone/photo_tone_curve_math.h` | Layer 4 (`domain`) | Sink 4: dual-target tone curve math (shared with photo_tone_curve_shader.h) |
| `lutools/src/domain/tone/photo_tone_math.h` | `lutools/src/domain/tone/photo_tone_math.h` | Layer 4 (`domain`) | Sink 4: dual-target tone curve math (shared with photo_tone_shader.h) |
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
| `lutools/src/ffi/raw_focus_point_c.cpp` | `lutools/src/ffi/raw_focus_point_c.cpp` | Layer 7 (`ffi`) | C ABI FFI layer (GPU includes replaced by pipeline/ facades in PR-6A) |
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
| `lutools/src/pipeline/sdr/noise_aware_sharpen.cpp` | `lutools/src/pipeline/sdr/noise_aware_sharpen.cpp` | Layer 6 (`pipeline`) | Noise-aware sharpen CPU/GPU dispatcher |
| `lutools/src/pipeline/sdr/noise_aware_sharpen.h` | `lutools/src/pipeline/sdr/noise_aware_sharpen.h` | Layer 6 (`pipeline`) | Noise-aware sharpen CPU/GPU dispatcher |
| `lutools/src/pipeline/sdr/photo_pipeline_look.cpp` | `lutools/src/pipeline/sdr/photo_pipeline_look.cpp` | Layer 6 (`pipeline`) | SDR pipeline look/LUT stage executor |
| `lutools/src/pipeline/sdr/photo_pipeline_post_look.cpp` | `lutools/src/pipeline/sdr/photo_pipeline_post_look.cpp` | Layer 6 (`pipeline`) | SDR pipeline post-look stage executor |
| `lutools/src/pipeline/sdr/photo_pipeline_stages.cpp` | `lutools/src/pipeline/sdr/photo_pipeline_stages.cpp` | Layer 6 (`pipeline`) | SDR pipeline unified CPU stage chain |
| `lutools/src/pipeline/sdr/photo_pipeline_stages.h` | `lutools/src/pipeline/sdr/photo_pipeline_stages.h` | Layer 6 (`pipeline`) | SDR pipeline unified CPU stage chain |
| `lutools/src/pipeline/sdr/photo_pipeline_stages_internal.h` | `lutools/src/pipeline/sdr/photo_pipeline_stages_internal.h` | Layer 6 (`pipeline`) | SDR pipeline internal stage helpers |
| `lutools/src/pipeline/sdr/pipeline.cpp` | `lutools/src/pipeline/sdr/pipeline.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline.h` | `lutools/src/pipeline/sdr/pipeline.h` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_ai.cpp` | `lutools/src/pipeline/sdr/pipeline_ai.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_field_caches.h` | `lutools/src/pipeline/sdr/pipeline_field_caches.h` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_geometry.cpp` | `lutools/src/pipeline/sdr/pipeline_geometry.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_gpu_dispatch.cpp` | `lutools/src/pipeline/sdr/pipeline_gpu_dispatch.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_helpers.cpp` | `lutools/src/pipeline/sdr/pipeline_helpers.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_io.cpp` | `lutools/src/pipeline/sdr/pipeline_io.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_lens.cpp` | `lutools/src/pipeline/sdr/pipeline_lens.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_probes.cpp` | `lutools/src/pipeline/sdr/pipeline_probes.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
| `lutools/src/pipeline/sdr/pipeline_query.cpp` | `lutools/src/pipeline/sdr/pipeline_query.cpp` | Layer 6 (`pipeline`) | SDR rendering pipeline orchestration & stage caches |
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
| `lutools/src/platform/host_memory_budget.cpp` | `lutools/src/platform/host_memory_budget.cpp` | Layer 2 (`platform`) | Sink 2: host memory admission & OOM budget implementation |
| `lutools/src/platform/host_memory_budget.h` | `lutools/src/platform/host_memory_budget.h` | Layer 2 (`platform`) | Sink 2: host memory admission & OOM budget API |
| `lutools/src/platform/sdr_memory_admission.h` | `lutools/src/platform/sdr_memory_admission.h` | Layer 2 (`platform`) | Sink 2: host memory admission hook (switches to platform/host_memory_budget.h in PR-6A) |
| `lutools/src/platform/utf8_nfc.h` | `lutools/src/platform/utf8_nfc.h` | Layer 2 (`platform`) | Retained in platform/: UTF-8 NFC normalization |

---

## 5. Complete Path-Sync Inventory (`PR-6A` & `PR-7` Lockstep Updates)

When `PR-6A` and `PR-7` execute the physical `git mv` of `lutools/src/`, every consumer below MUST be updated in the same PR so CI contracts, generators, native builds, and cross-platform tests remain green.

### 5.1 `scripts/ci/` Contract & Governance Scripts (18+ Files)

| Script | Coupled Symbols / Hardcoded Paths | Required Sync Action (`PR-6A` / `PR-7`) |
| --- | --- | --- |
| `scripts/ci/test_d3d11_shader_ceilings.py` | `PRODUCTION_SOURCES` (`d3d11_{photo,denoise,hdr}.cpp`, `analog/gpu/d3d11_analog.cpp`), `COMPILER_SOURCES` (`d3d11_shader_cache.h`), `D3D11_PHOTO_SHADER`, `HDR_COMMON_SHADER`, `HDR_DIALECT_SHADERS`, `SCANNED_TREES` | Update `lutools/src/gpu/*` -> `lutools/src/backends/gpu/{common,d3d11,metal,gles}/*` (keep `analog/gpu/` unchanged). |
| `scripts/ci/test_d3d11_vram_allocator.py` | `ALLOCATOR` (`lutools/src/gpu/d3d11_allocator.cpp`), `ROUTED_BACKENDS` (`d3d11_{photo,hdr,denoise}.cpp`, `analog/gpu/d3d11_analog.cpp`), `test_texture3d_wrapper_is_used` | Update `ALLOCATOR` -> `backends/gpu/common/d3d11_allocator.cpp` and `ROUTED_BACKENDS` -> `backends/gpu/d3d11/*`. |
| `scripts/ci/test_metal_precompile.py` | Invokes `lutools/cmake/generate_metal_libraries.py` and checks `lutools/CMakeLists.txt` Metal `DEPENDS` block | Keep Metal `DEPENDS` paths in `lutools/CMakeLists.txt` synced to `src/backends/gpu/{common,metal}/*shader*.h`. |
| `scripts/ci/test_input_format_parity.py` | `read_repo_text("lutools/src/core/diagnostics.cpp")`, `"lutools/src/core/raw_focus_point.cpp"`, `"lutools/src/platform/display_image_windows.cpp"`, `"lutools/src/cli/agent_commands.cpp"` | Update to `domain/store/diagnostics.cpp`, `domain/geometry/raw_focus_point.cpp`, `codecs/display_image_windows.cpp` (`cli/agent_commands.cpp` unchanged). |
| `scripts/ci/test_tlv_tag_tables.py` | `CPP_HEADER = ROOT / "lutools/src/core/params_binary_tlv.h"` | Update to `lutools/src/domain/recipe/params_binary_tlv.h`. |
| `scripts/ci/test_abi_header_freeze.py` | `PIPELINE_AI_CPP = ROOT / "lutools/src/core/pipeline_ai.cpp"` | Update to `lutools/src/pipeline/pipeline_ai.cpp`. |
| `scripts/ci/test_mcp_protocol_contract.py` | `"lutools/src/core/edit_store_sqlite.cpp"` (locking audit), `CLI_AGENT_CPP` (`lutools/src/cli/agent_commands.cpp`) | Update `edit_store_sqlite.cpp` -> `lutools/src/domain/store/edit_store_sqlite.cpp`. |
| `scripts/ci/test_cli_layering.py` | `FORBIDDEN_PRIVATE_PREFIXES = ("core/", "platform/", "gpu/", "ffi/")` | Expand to `("base/", "platform/", "codecs/", "domain/", "backends/", "analog/", "pipeline/", "ffi/", "core/", "gpu/", "ai/")`. |
| `scripts/ci/test_single_param_channel.py` | `"lutools/src/cli"` allow-list & mutation test path (`agent_commands.cpp`) | Keep `lutools/src/cli` unchanged; verify after any `agent_commands` split. |
| `scripts/ci/test_a6_license_audit.py` | Audits `Shared/AnalogAssets`, `tools/film-data/`, `Shared/strings/` | No `lutools/src/` path coupling; verify clean pass alongside `test_analog_open_source.py`. |
| `scripts/ci/test_analog_open_source.py` | Scans `lutools/src/` text files and checks `add_subdirectory(src/analog)` + `RAWLAB_ANALOG_LINKED=1` in `lutools/CMakeLists.txt` | Keep `src/analog` static wiring intact in `lutools/CMakeLists.txt` and `analog/CMakeLists.txt`. |
| `scripts/ci/affected_platforms.py` | `D3D11_BUILD_INPUT_PREFIXES` (`lutools/src/core/`, `lutools/src/gpu/`, `lutools/src/analog/gpu/`), `D3D11_SHADER_DIRECTORIES` (`lutools/src/gpu`, `lutools/src/analog/gpu`) | Update to `lutools/src/{base,platform,codecs,domain,backends,pipeline,ffi}/`, `lutools/src/backends/gpu/{common,d3d11}`, and `lutools/src/analog/gpu`. |
| `scripts/ci/test_affected_platforms.py` | Hardcoded fixture paths `lutools/src/core/*`, `lutools/src/gpu/*`, `lutools/src/ai/*`, `lutools/src/analog/gpu/*` | Sync test fixture paths to new 8-layer paths (`pipeline/pipeline.cpp`, `backends/gpu/d3d11/d3d11_photo.cpp`, `backends/ai/directml_device.cpp`, etc.). |
| `scripts/ci/test_mutation_anchors.py` | Copies `lutools/src/cli/` for CLI mutation tests; guards `scripts/ci/` contract tests | Update only if `cli/` helper filenames change; add `test_architecture_boundaries.py` anchor in `PR-2`/`PR-6A`. |
| `scripts/ci/test_native_cache.py` | `self.assertNotIn("lutools/src/core/raw_processor.cpp", inputs)` | Update assertion to `"lutools/src/codecs/raw_processor.cpp"`. |
| `scripts/ci/check_ctest_inventory.py` | Scans `lutools/tests/*.cpp` (no `lutools/src/` hardcoded path, enforces CTest registration) | Keep `lutools/tests/` `.cpp`/`.mm` inventory synced if any GPU/core test files are added/split. |
| `scripts/ci/test_cpp_portability_guards.py` | Scans `lutools/tests/` `#ifdef SONY2FUJI_ENABLE_METAL` guards | No `lutools/src/` path coupling; ensure test `#include` updates preserve portability guards. |
| `scripts/ci/test_repo_governance_hygiene.py` | Syncs `.github/CODEOWNERS` & `.github/PULL_REQUEST_TEMPLATE.md` (`CODEOWNERS` retired in `PR-2`) | Update `CODEOWNERS` `/lutools/src/gpu/*shader*` if not yet retired, or retired via `PR-2` before `PR-6A`. |

### 5.2 `lutools/` Build, CMake, Shaders & Tests

| File / Area | Coupled Paths / Symbols | Required Sync Action (`PR-6A` / `PR-7`) |
| --- | --- | --- |
| `lutools/CMakeLists.txt` | `rawlab_cpu_executor` (`src/core/cpu_executor.cpp`), `CORE_SOURCES` (`src/core/*`, `src/platform/*`, `src/gpu/*`, `src/ffi/*`), `RAWLAB_ARG_SOURCES MATCHES` regex (`L63`), Metal `DEPENDS` (`src/gpu/*shader*.h`, `L288-304`), `metal_*.mm` `COMPILE_FLAGS`, `d3d11_*.cpp`, `gles_*.cpp`, `noise_aware_sharpen.cpp` & `hdr_display.cpp` `-ffp-contract=off` | Update all source/header paths to `{base,platform,codecs,domain/*,backends/{cpu_hwy,gpu/*},pipeline,ffi}/...`; update `L63` regex to `src/(base|platform|codecs|domain|backends|pipeline)/`. |
| `lutools/cmake/ai-denoise.cmake` | `src/ai/*.cpp` and `src/ai/coreml_graph.mm` (`rawlab_dualdn_core`, `rawlab_dualdn_runtime`) | Update `src/ai/...` -> `src/backends/ai/...`. |
| `lutools/cmake/generate_metal_libraries.py` | `write_stub_cpp` & `write_library_cpp` emit `#include "gpu/metal_embedded_libraries.h"`; invokes `tools/dump_metal_shaders.cpp` | Update `#include` to `"backends/gpu/metal/metal_embedded_libraries.h"`. |
| `lutools/tools/dump_metal_shaders.cpp` | `#include "gpu/*shader*.h"` (10 headers) | Update to `"backends/gpu/metal/*"` and `"backends/gpu/common/photo_film_optics_shader.h"`. |
| `lutools/tools/lut_contract_probe.cpp` | `#include "core/photo_lut_contract.h"` (`L2`) | Update to `"domain/color/photo_lut_contract.h"`. |
| `lutools/src/analog/CMakeLists.txt` | `WIN32` reach-around `../gpu/d3d11_allocator.cpp`, `../gpu/gpu_memory_budget.cpp`, `target_include_directories(..)` | Consume `rawlab_gpu_common` (`base/gpu_memory_budget.cpp` + `backends/gpu/common/d3d11_allocator.cpp`) with include dirs restricted to `include/`, `base/`, `backends/gpu/common/`. |
| `lutools/tests/check_gles_shader.py` & `test_check_gles_shader.py` & `gles_shader_source.cpp` | `CPP_LITERAL_PROGRAMS`, `FILTER_PROGRAMS`, `SHADER_SOURCE_HELPERS`, `VARIABLE_CALLS`, `SHARED_PREAMBLES` (`src/gpu/gles_*.cpp`, `src/gpu/gles_*_shader.h`, `src/gpu/gles_program_cache.h`) | Update `src/gpu/...` -> `src/backends/gpu/gles/...` and `src/backends/gpu/common/gles_...` (exact path per `gles_photo_shader.h` in `gles/`). |
| `lutools/tests/analog_engine_validate_shaders.py` | Validates `lutools/src/analog/gpu/*` and `lutools/src/gpu/*` shader headers | Update `src/gpu/` references -> `src/backends/gpu/`. |
| `lutools/tests/hdr_codec/CMakeLists.txt` & `lutools/tests/hdr_codec/run.py` | `../../src/core/{hdr_*,jpeg_mpf,proraw_source,tiff_ifd,...}` and `../../src/platform/{hdr_*,file_lock}` | Update paths to `../../src/{base,platform,codecs,domain/hdr,pipeline}/...`. |
| `lutools/tests/*.{cpp,mm,h}` | Direct `#include "core/..."`, `"gpu/..."`, `"platform/..."`, `"ai/..."` across ~130 test files | Update `#include` paths (or provide transitional forwarding/rewrites in `PR-6A`/`PR-7`). |

### 5.3 Spec Generators, Release Gates, Native Shells & E2E Perf

| Consumer | Coupled Paths / Symbols | Required Sync Action (`PR-6A` / `PR-7`) |
| --- | --- | --- |
| `scripts/specs/generate.py` | `CPP_CORE_REL = "lutools/src/core/adjustment_field_spec.generated.h"` + `(root / "lutools/src/core").is_dir()` (`L21, L1499`) | Update to `"lutools/src/domain/recipe/adjustment_field_spec.generated.h"` and check `lutools/src/domain/recipe`. |
| `scripts/specs/generate_agent_policy.py` | `CPP_REL = "lutools/src/core/agent_policy.generated.h"` (`L16`) | Update to `"lutools/src/domain/recipe/agent_policy.generated.h"`. |
| `scripts/release/tests/test_gate_windows_vram.py` | `SIMULATED_VRAM_H = ROOT / "lutools/src/gpu/simulated_vram.h"` (`L16`) | Update to `ROOT / "lutools/src/base/simulated_vram.h"`. |
| `RawLabWindows/native/CMakeLists.txt` | `set_property(SOURCE "${REPO}/lutools/src/core/raw_processor.cpp" ...)` (`L42`) | Update to `"${REPO}/lutools/src/codecs/raw_processor.cpp"`. |
| `RawLabWindows/Rendering/HDR/CMakeLists.txt` | `lutools/src/gpu/d3d11_allocator.cpp`, `lutools/src/gpu/gpu_memory_budget.cpp` (`L2-3`) | Update to `backends/gpu/common/d3d11_allocator.cpp` & `base/gpu_memory_budget.cpp`. |
| `RawLabWindows/tests/native/d3d11/CMakeLists.txt` | 20+ explicit `lutools/src/{core,gpu}/...` source paths + `target_include_directories` | Update all source entries to `{base,domain/*,backends/gpu/{common,d3d11},pipeline}/...`. |
| `RawLabWindows/tests/native/denoise_probe.cpp` | Legacy relative include `../../../lutools/src/ffi/sony2fuji_c.cpp` | Verify/sync if probe still compiled on Windows. |
| `RawLabAndroid/app/build.gradle.kts` | 50+ `File(repoRoot, "lutools/src/{core,platform,gpu}/...")` entries | Update all entries to `{base,platform,codecs,domain/*,backends/gpu/{common,gles},pipeline}/...`. |
| `RawLabAndroid/app/src/main/cpp/{CMakeLists.txt,jni_sdr.cpp,png16_color.h}` | `#include "../../../../../lutools/src/core/{file_path.h,raster_icc_color.h}"` | Update to `codecs/file_path.h` & `codecs/raster_icc_color.h`. |
| `RawLabAndroid/tests/{check-cpu-build.py,test_check_cpu_build.py,gles-lut.sh,jni-session-lock.sh,ndk-targets/CMakeLists.txt,host_jni/libraw/libraw_types.h}` | Explicit `lutools/src/{core,gpu}/...` compile paths (`wavelet_denoise.cpp`, `gles_lut.cpp`, `gles_photo.cpp`, `cpu_executor.cpp`, `gpu_memory_budget.cpp`, `file_detect.cpp`, etc.) | Update every path to `{base,codecs,domain/*,backends/gpu/{common,gles},pipeline}/...`. |
| `RawLabAndroid/app/src/main/java/com/rawlab/android/engine/NativeMemoryHintBridge.kt` & `AdjustmentPresetStoreTest.kt` | Comments referencing `lutools/src/gpu/gpu_memory_budget.cpp` & `lutools/src/platform/file_lock.cpp` | Refresh doc comment in `NativeMemoryHintBridge.kt` (`base/gpu_memory_budget.cpp`). |
| `RawLabMac/tests/{dcp-compiler,folder-drop,mac-inspection-suite}.sh` | Direct clang++ compiles of `lutools/src/core/file_detect.cpp` and `$ROOT/lutools/src/$source.cpp` | Update `core/file_detect.cpp` -> `codecs/file_detect.cpp` and `$source` list to new subdirs. |
| `RawLab/tests/{edit-memory,ios-inspection-suite,snapshot-reference,system-open,viewing-canvas,xmp-import,lib/ios-harness}.sh` | Direct clang++ compiles of `lutools/src/core/file_detect.cpp` and `$ROOT/lutools/src/$source.cpp` | Update `core/file_detect.cpp` -> `codecs/file_detect.cpp` and `$source` list to new subdirs. |
| `Shared/RawLabKit/MetalTextureLimits.swift` | Doc comment (`L9`) referencing `lutools/src/gpu/metal_texture_limits.h` | Refresh doc comment to `lutools/src/backends/gpu/common/metal_texture_limits.h`. |
| `tests/e2e_perf/{bench/build_bench.sh,catalog.py,config.py,suites/suite_tier*.py}` | Reads/checks `lutools/src/core`, `lutools/src/gpu/{metal_photo.mm,metal_stats.mm}`, `lutools/src/ai/*`, `cpu_executor.h`, `simd_hwy.cpp`, `hdr_rendering.cpp`, `bsh_diagnostics.cpp` | Update all paths to `{base,domain/*,backends/{cpu_hwy,gpu/*,ai},pipeline}/...`. |
| `.github/CODEOWNERS` | Protects `/lutools/src/gpu/*shader*` | Retired in `PR-2` (replaced by `R-GOV-1`); if still active before `PR-6A`, keep glob aligned. |
