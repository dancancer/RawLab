# `lutools` Test Fixtures Reference

Catalog of committed, self-contained synthetic fixtures and externalized/local fixture manifests under `lutools/tests/fixtures/`.

- Fixture preparation & integrity verification: [`scripts/assets/prepare.py`](../../../scripts/assets/prepare.py), [`Shared/assets-manifest.json`](../../../Shared/assets-manifest.json)
- HDR fixture notes: [`lutools/tests/fixtures/hdr/README.md`](hdr/README.md)

---

## 1. Synthetic DNG & RAW Front-End Fixtures

| File Pattern / Fixture | Purpose & Coverage |
| :--- | :--- |
| `bayer-demosaic.dng` | Bayer demosaic, `DualAAHDVNG`, `CaptureSharpening`, and AI bridge smoke tests |
| `jpeg-lossy.dng` | Lossy JPEG-compressed DNG decoding contract |
| `linear-uncompressed.dng`, `linear-normalized.dng`, `linear-doubled.dng`, `linear-halved.dng`, `linear-channel-levels.dng` | Uncompressed Linear DNG white/black-level scaling & channel level invariance |
| `linear-crop-doubled.dng`, `linear-default-crop-doubled.dng`, `linear-lens.dng` | Active-area / `DefaultCrop` geometry and embedded OpcodeList / lens DNG tags |
| `linear-jxl*.dng` (`linear-jxl.dng`, `_gain`, `_crop-gain`, `_default-crop-gain`, `_channel-levels`, `_lens`, `_stage1`, `_stage3-lens`, `_required-unknown`) | DNG 1.7+ JPEG XL (`JXL`) tiled compression, GainMap, OpcodeList stage invariants, and required unknown tag rejection |
| `synthetic-merrill.x3f` | 64x48 Sigma Merrill photo with five white balance presets, written by `merrill_photo()` in [`wb_tests.rs`](../../x3f-bridge/src/native/wb_tests.rs); `x3f_render` changes its header to compare spellings and check the replacement note |
| `raw-references.json`, `raw-gate-samples.json`, `raw-frontend-quality-v1.json` | Procedural scene reference metrics and RAW front-end regression bounds (`raw_frontend_quality` / `color` CTest suites) |

---

## 2. Color, Tone, Look & Edit-Pixel Goldens

| File | Coverage |
| :--- | :--- |
| [`golden-flog2-look.cube`](golden-flog2-look.cube), [`golden-srgb-look.cube`](golden-srgb-look.cube), [`hdr-look-linear.cube`](hdr-look-linear.cube), [`golden-dcp-look.rlook`](golden-dcp-look.rlook) | `.cube` / `.rlook` parser, cache, and CPU/GPU parity tests |
| [`golden-raster.png`](golden-raster.png) | Display-referred raster (`input.type == "raster"`) reference image |
| [`lenses.xml`](lenses.xml) | Lensfun minimal offline profile fixture (`Sony` / test lenses) |
| [`edit-pixel-goldens-v1.json`](edit-pixel-goldens-v1.json) | Bit/tolerance-pinned pixel goldens across `edit-json` stages |
| [`atmosphere-v1-*.json`](atmosphere-v1-reference.json), [`color-grading-v1-*.json`](color-grading-v1-reference.json), [`tone-controls-v1-*.json`](tone-controls-v1-reference.json), [`tone-curve-v1-reference.json`](tone-curve-v1-reference.json) | Reference and quality tolerances for atmosphere, Color Grading, Tone Controls, and Tone Curve math |

---

## 3. Denoise, HDR & License Fixtures

| File | Coverage |
| :--- | :--- |
| [`denoise-synthetic.json`](denoise-synthetic.json), [`denoise-raw-local.json`](denoise-raw-local.json), [`denoise-dark-local.json`](denoise-dark-local.json), [`denoise-holdout-local.json`](denoise-holdout-local.json) | Wavelet / C5 EAW & synthetic noise estimation regression fixtures |
| [`processing-wavelet-reference.json`](processing-wavelet-reference.json) | Processing-version-pinned wavelet denoise numeric references |
| [`hdr/apple-legacy-macos26.jpg`](hdr/apple-legacy-macos26.jpg) | Apple legacy HDR JPEG gain-map fixture (see [`hdr/README.md`](hdr/README.md)) |
| [`restormer-v1-LICENSE.txt`](restormer-v1-LICENSE.txt) | Bundled Restormer test license verified by `dualdn_package` / `ai_session_memory` tests |

---

## 4. Asset Preparation

Externalized large test assets defined in [`Shared/assets-manifest.json`](../../../Shared/assets-manifest.json) are checked automatically when `BUILD_TESTING=ON` in [`lutools/tests/CMakeLists.txt`](../CMakeLists.txt) or via:

```bash
python3 scripts/assets/prepare.py --group all --check
```
