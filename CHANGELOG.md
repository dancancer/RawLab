# Changelog

Release history is kept here rather than in the project READMEs. Detailed
release notes include assets, installation requirements and validation limits.

## [Unreleased]

## [0.20.0]

### Added

- **Basic Sliders Closer to Lightroom — Processing Version 5 (`#1175`)**: New RAW, JPEG, and TIFF photos without saved edits default to Processing `v5`, so Contrast, Highlights, Shadows, Dehaze, Vibrance, Texture, and Clarity produce a closer look at the same slider numbers (Whites and Blacks stay unchanged), and local masks use the same algorithms. On JPEG and TIFF photos, Exposure, Temperature (`-100` to `100` slider), and Tint are rebuilt too. Photos with saved edits keep their recorded version and render as before. Do not open a `0.20.0` edit or preset library with `0.19.x` apps (back up before rolling back): `0.19.2` rejects `v5` edits/presets on Apple, fails the whole preset list on Android `0.19.2` if any `0.20.0` preset is present, silently falls back `v1`–`v4` `preview_display` to `Scene` on Windows `0.19.2`, clamps `v5` to `4` and downgrades `preview_display` on Linux `0.19.0`–`0.19.2`, and shows `0.20.0` snapshots as unusable in `0.19.2` (they recover automatically back in `0.20.0`).
- **Built-In DNG Brightness Correction (`#1175`)**: In Processing `v5`, DNG files that carry a built-in lens brightness correction (`GainMap`), such as many drone and phone DNGs, open with brighter, neutral corners across previews, exports, and camera HDR. Versions `v1`–`v4` are unchanged.
- **Master Recipes Keep Your Base Adjustments (`#1177`)**: Master recipes (format `6`) keep your Exposure, Temperature, Tint, Highlights, and Shadows and layer the recipe's own look on top while replacing style settings. At `0%` strength the picture matches your base adjustments alone. A new **Apply from Original** button resets those five sliders and applies the current recipe in one undo step. RawLab `0.19.2` and older reject format `6` recipe records (except Linux `0.19.0`–`0.19.2`, which ignores `recipeOverlay` and can leave stale overlay data behind on save).
- **AI Denoise on the Command Line (`#1163`)**: `sony2fuji` adds `--ai-denoise <quality|fast>`, `--ai-strength`, `--ai-model-dir`, and `--ai-cache-dir` for RAW recipes on hardware GPUs, with no silent CPU fallback.

### Changed

- **New RAW Brightness Matches the Camera Preview (`#1154`)**: New RAW photos match the camera's embedded preview after the display curve instead of before it (`edit-json-v29`), so dark and night photos no longer open darker than the camera preview. Existing edits keep their saved baseline (**Match embedded preview (legacy)**).
- **Default Mild Color Noise Reduction & Downscaled Exports (`#1175`)**: New RAW photos (except Sigma X3F) start with mild color noise reduction (available as the **Light** preset), and downscaled exports in Processing `v5` use area averaging for less grain.
- **13 Retuned Master Recipes & Removal of CineStill 800T (`#1177`)**: The `13` selectable master recipes are retuned for Processing `v5` (two now include optical diffusion or film simulation). **CineStill 800T** is removed from the selectable recipe list; photos that already use it keep their exact look, and the `800T` film stock in Film Simulation is unaffected.
- **White Balance on Ordinary Photos With Master Recipes (`#1177`)**: JPEG, TIFF, and other ordinary photos can adjust Temperature and Tint while a master recipe is active. Relative white balance is saved the same way on every platform, and JPEG records previously saved by Linux `0.19.2` are read cleanly and unified on save.
- **Scene-Aware Auto Adjust & CLI/MCP Defaults (`#1175`, `#1176`)**: Auto adjust (`sony2fuji --auto-adjust` and its callers) starts at Processing `v5`: RAW photos use scene-aware rules and raise color noise reduction at high ISO (`>= 2500`), and ordinary photos (JPEG/TIFF) also use Processing `v5` tone evaluation, relative white balance, and vibrance scaling; only Processing `v1`–`v4` keeps its earlier results. `--analyze` without a recipe reflects the new-photo `v5` state, `sync_photo_edit` and `save_preset` default to Processing `v5`, `raw_detail` `"off"` works on new RAW photos at `v5`, and Adobe `.xmp` presets import as Processing `v5` (including relative white balance, skipped with a notice on RAW).

### Fixed

- **Before Picture on Older RAW Edits (`#1161`)**: Viewing the Before picture on a RAW edit saved with the legacy embedded-preview brightness baseline now uses the same baseline instead of showing a brightness jump or decoding the RAW a second time.
- **Copy Adjustments and Presets Across Brightness Baselines (`#1161`)**: Copying adjustments or applying a preset from an older RAW edit no longer pulls the legacy brightness baseline onto newer photos, keeping each preview-matched photo's own baseline while copying exposure, white balance, and other edits as usual.
- **Wrong Picture After Cancelling a Preview (`#1175`)**: On Windows, Android, and Linux, cancelling a preview mid-render could leave stale dehaze, clarity, or texture data on the GPU, causing wrong results when returning to those settings or exporting a single photo from the same session.
- **Consistent Wavelet Denoise on Linux NVIDIA GPUs (`#1175`)**: Fixed GPU buffer overwrites on NVIDIA OpenGL ES drivers so tiled wavelet denoise produces the same result every time instead of varying between runs.
- **Dehaze Turning Flat Light-Gray Areas White (`#1175`)**: Fixed threshold rounding in Processing `v5` dehaze across Metal, Direct3D 11, and OpenGL ES so flat bright-gray areas no longer turn white.

## [0.19.2]

### Fixed

- **Fujifilm Simulations and Other F-Log Looks on Android**: On devices with an affected Qualcomm Adreno graphics driver, photos with a Fujifilm simulation, EKTAR 100 Phuket or an imported F-Log LUT were far too saturated and contrasty, in the preview and in exports. The same driver fault changed the colors of the other LUT looks in wide gamut exports. RawLab now avoids it.
- **Master Recipe Text on Linux (`#1172`)**: Master Recipe names, subtitles, tooltips and the look name in the footer now appear in the language of the app. They were shown in Chinese, or as empty boxes on systems without Chinese fonts.
- **Crash When Turning On the GPU With the Nouveau Driver on Linux (`#1172`)**: RawLab now recognizes the Mesa `nouveau` driver before it starts GPU work and uses the CPU in **GPU Auto** mode instead of crashing. NVK through Zink, Intel, AMD and the NVIDIA driver keep using the GPU.
- **Saved Edits Changed by the Photo Agent Skill**: Only for people who use the `rawlab-photo-agent` skill: its `sync-edit` command now keeps the processing version of a photo that already has edits, and its exposure baseline unless the spec names one. Before, it always moved the photo to processing `v3` and the embedded-preview brightness. Sliders the spec leaves out still go back to their defaults, as before.

## [0.19.1]

### Fixed

- **White Balance on Ordinary Photos (`#1164`)**: On Mac, white balance on JPEG, PNG, TIFF and HEIF photos now stays after rendering instead of going back to 6500 K. On iPhone, Before and After differ when only white balance changed. On Android, thumbnails follow the new white balance.
- **Assistant White Balance on Ordinary Photos (`#1164`)**: On Mac and Windows, white balance changes made by the Darkroom Assistant now show and stay on ordinary photos, and Windows no longer ignores the white balance mode and exposure mode sent by a connected agent. On Linux, when an assistant connected through MCP resets white balance, ordinary photos return to neutral, and an exact Kelvin value sets that temperature instead of being added to the current one. On Mac and Windows, asking for a much warmer picture through the MCP `darkroom_assist` tool no longer turns the photo cooler; update the MCP server together with the app. White balance that a master recipe locks on an ordinary photo is reported as not applied.
- **Batch Export White Balance From RAW to Ordinary Photos (`#1164`)**: On iPhone and Android, applying the edits of a RAW photo to ordinary photos no longer carries over the white balance numbers of the RAW photo's camera.
- **Exporting Large RAW Photos on iPhone (`#1164`)**: Single and batch exports of RAW photos as JPEG, TIFF, PNG or rendered DNG wait once, up to `15 s`, for free memory instead of failing right away with "out of memory". Every export can be cancelled and leaves no half-written file; RAW exports stop at once, an ordinary photo is finished first and then discarded. When memory stays too low, the message is in the user's language. HDR export does not wait yet.
- **Edits From Other Programs on Linux (`#1164`)**: Changes to settings that the Linux app does not show, such as HDR settings, are kept by the next save, also when you switch photos or export without answering the question about the outside change. **Load External Edit** after an export or reset now also writes that edit to disk.
- **Export Windows on Linux (`#1164`)**: Labels, the "Limit long edge" number and long file names fit in the single and batch export windows in all six languages.

## [0.19.0]

### Added

- **Select Subject (`#1083`, `#1094`, `#1097`, `#1106`, `#1114`, `#1122`, `#1148`)**: One click in the **Local Masks** panel puts a mask on the main subject, on Mac, iPhone, iPad, Windows, Android and the Linux beta. Apple devices use Apple Vision without a download. The other platforms download a model of about `82 MB` on first use. It runs on hardware only, never on the CPU.
- **Select Object (`#1110`, `#1119`, `#1123`, `#1125`, `#1127`–`#1129`, `#1138`, `#1141`, `#1142`, `#1149`)**: Draw a box around any object or click it, correct the selection with more clicks, and get a mask layer in one undo step. It is on the same platforms, downloads a model of `73`–`85 MB` on first use, and needs Apple Silicon and macOS 14.4 or newer on a Mac.
- **Image Masks With Painting and Feather (`#1083`, `#1088`, `#1094`, `#1100`, `#1110`, `#1114`, `#1122`)**: Selections are stored in the edit as compressed 8-bit masks (`edit-json-v28`), can be painted, erased and feathered, and look the same on devices without AI. RawLab `0.18.5` and older refuse edits that contain one.
- **Linux Beta (`#1037`, `#1050`, `#1051`, `#1053`–`#1055`, `#1059`, `#1060`, `#1064`, `#1065`, `#1067`–`#1070`, `#1073`–`#1076`, `#1079`, `#1091`–`#1093`, `#1095`, `#1096`, `#1098`, `#1099`, `#1101`–`#1103`, `#1111`, `#1112`, `#1114`, `#1128`, `#1132`, `#1145`)**: First public Linux build, an AppImage for x86_64 with glibc `2.39` or newer, with local masks, film simulation, batch export, AI denoise and camera import. Some functions of the other desktop apps are missing.
- **Automatic Starting Point on the Command Line (`#1080`)**: `sony2fuji --auto-adjust` suggests exposure, white balance and tone for a photo with a reason for each value, without changing the photo or its edits. Python scripts can call `run_headless_darkroom` in `rawlab_mcp` to run the Darkroom Assistant on one photo without a window; masks, curves, color grading, geometry and HDR are left out.

### Changed

- **Painting Masks With Many Strokes (`#1130`)**: Finished strokes are kept on the CPU, Metal, D3D11 and GLES instead of being calculated again. With `480` strokes on a `33 MP` RAW, the next picture takes `4.4 ms` instead of `23 ms` on a Mac and `45 ms` instead of `230 ms` on an Android tablet.
- **Mask Controls and Canvas (`#1088`, `#1094`, `#1100`, `#1104`, `#1138`)**: On Mac, iPhone, iPad and Android, the eye only shows or hides the mask area and layers have a check mark. Mask edits that cannot change the photo no longer develop it again. On Mac, Windows and Linux, the middle mouse button moves a zoomed photo.
- **Agent and Assistant Edits (`#1126`, `#1131`, `#1136`)**: A mask edit is a list of changes, so what it does not name stays, and deleting must be said. `replace` keeps masks, spot healing, geometry, lens correction, AI denoise and output settings. Edits go only to the photo they were made for and never overwrite masks that the user changed in the meantime.
- **Licence Texts and Sources (`#1096`, `#1111`, `#1116`, `#1117`)**: The source archive again contains the pinned dependency sources, except the Adobe DNG SDK, for which it gives the address. The Windows and iOS packages contain licence texts that were missing.

### Fixed

- **Sony HEIF Photos on Android (`#1121`)**: 10-bit, 4:2:2 and other SDR HEIF photos that Android cannot decode now open.
- **Windows File and Folder Names (`#1133`, `#1139`)**: Photos whose path held characters outside the system code page failed to develop. Opening, photo information, JPEG and PNG export and `--takeover` now work with such names.
- **Darkroom Assistant and Agents (`#1144`, `#1150`, `#1151`, `#1152`)**: On Windows, fixed a cross-thread error when the assistant opens or closes, recipes that were applied twice, very long requests that failed instead of being applied, and wrong messages after a restore or a stop. On Windows and Mac, looks are found by their catalogue name and unknown looks are no longer reported as applied.
- **Large RAW Photos on iPhone (`#1155`)**: A `33` or `45 MP` RAW opened right after another large one could stay at "Preview not updated", and a cropped one did not open. Now the app waits until the memory is free, up to `15 s` or `30 s` for a cropped photo, and shows the photo by itself.
- **Saved Edits on Linux (`#1152`)**: When a photo is missing while it is opened and comes back later, its saved edits are no longer replaced. A failed save is also shown during an export.
- **Private Paths in Error Reports (`#1152`)**: Folder names with spaces and network shares are removed from error reports as a whole.
- **Preview Messages and Retry (`#1135`, `#1146`)**: "Preview not updated" appears only when the picture failed, and its retry button also restarts a failed AI denoise on Mac and Windows. A Windows photo no longer stays at "Developing…" when AI preparation fails.
- **Touches and Drags (`#1123`, `#1143`)**: On Android, a stroke cancelled by the system leaves nothing behind and two drags are two undo steps. On Mac, `Esc` cancels a gradient or spot heal drag.
- **Large Mask Paintings (`#1094`, `#1100`, `#1130`)**: Photos with all `32,768` brush points can be saved, exported and opened again (settings limit `8 MiB` instead of `1 MiB`), and long strokes no longer crash the graphics driver of an Android tablet.

## [0.18.5]

### Fixed

- **Film Look Preview Failure on Large RAWs in GPU Auto Mode (`lutools`, Android)**: When multi-band GPU capture sharpening failed mid-band after writing initial bands in-place in `Auto` mode, RawLab aborted rendering with `"Preview not updated · Image processing failed"` instead of falling back to CPU. Capture sharpening now restores clean post-demosaic RGB16 pixels and falls back losslessly to CPU `Stage` in `Auto` mode (while keeping `Force` mode failing cleanly), and Android surfaces native `UNSUPPORTED` messages directly instead of wrapping them in a generic processing error.
- **Windows & Android Mask, Spot Heal, and Gradient Interaction Fixes (`#1104`, `#1105`, `#1107`)**: Fixed Windows mouse release dropping mask strokes, heal spots, and gradient drags, canceling canvas drags cleanly on cancel/tool-switch, and moving healed strokes together with their handle; fixed Android zoomed-in mask/spot coordinate alignment, high-zoom small stroke/gradient retention, and exact minimum gradient radius clamping.
- **macOS Mask Area Overlay After Switching Photos (`#1090`)**: Re-enables mask area display when switching to another photo and draws the mask overlay when opening a photo with a ready SDR result.
- **Exported SDR TIFFs From Phone HDR Photos Failing to Reopen (`#1102`)**: Strips HDR gain-map XMP declarations from exported SDR TIFFs while preserving other XMP/EXIF metadata so RawLab can reopen its own exports.
- **Sigma X3F Merrill Opening, CAMF White Balance Fallback & Error Diagnostics (`#1108`)**: Isolates Merrill vs Classic X3F saved settings, resolves and validates camera white balance names once across every pipeline step with deterministic fallback, and records native preview/load error context in desktop diagnostics.

## [0.18.4]

### Fixed

- **Broken AI Denoise Results on Windows (`#1082`)**: AI denoise on Windows could return a grid pattern or an almost black photo, because the GPU received empty image data. Results already saved in the cache are discarded and processed again.
- **Coloured Squares in Quality Mode (`#1085`)**: AI denoise in `Quality` mode could discolour square areas of low ISO photos on macOS and Windows. Photos with less noise than the quality model was trained on now use the `Fast` model.
- **Crash When Switching Photos During RAW Decoding (`#1077`)**: Cancelling a RAW decode, for example by opening the next photo while the previous one was still loading, could terminate the app on every platform. The shared CPU executor now keeps the cancellation inside until every worker has stopped, then hands it to the caller.

## [0.18.3]

### Fixed

- **Large-Frame GPU Capture Sharpening OOM Across All Four Platforms (`lutools`)**: Replaced hard failure on multi-band full-frame staging caps (`256 MiB` desktop / `64 MiB` mobile) with constant-memory in-place band streaming (`savedLuma` overlap, `<= 128 MiB` desktop / `<= 96 MiB` mobile VRAM band budget, `partialMutation` CPU double-sharpen guard, and `SONY2FUJI_SIMULATED_VRAM_BYTES` band-budget enforcement) across Direct3D 11, OpenGL ES 3.1, and Metal, fixing `OutOfMemory` on large RAWs (`> 67 MP` Windows, `> 33.5 MP` macOS, `> 16.7 MP` Android, `> 8.3 MP` iOS). Updated `RawLabMac/tests/dualdn-api-package.sh` to match v2 Core ML `dualdn_native` hardware verification output. (Supersedes unpublished tag `v0.18.2`.)

## [0.18.2]

### Added

- **Capture Sharpening v2 (`#1056`)**: Replaced legacy fixed Bayer `raw_detail` deconvolution with configurable **Capture Sharpening v2** (`mode`, `radius`, `iterations`, `contrast_threshold`, `corner_boost`, `auto_corner_boost`, `mask_preview`) across `lutools` (Highway SIMD + Metal/D3D11/GLES 3.1 compute), `edit-json-v27`, `RFB1` TLV, C ABI, `sony2fuji` CLI, `rawlab_mcp`, and all four clients with per-device Settings defaults, 6-language localization, sensor clip-mask protection, and post-demosaic cache decoupling (`PostDemosaicCaptureCache`).
- **10-Bit SDR HIF/HEIF Decoding (`#1057`)**: Added native 10-bit SDR HIF/HEIF decoding with explicit rejection of HDR PQ/HLG `nclx` and ICC `cicp` profiles on the SDR path.

### Changed

- **Parameter Responsiveness, Faster RAW Open & Warm Adjacent Prefetch (`#1057`)**: Added two-stage progressive cold RAW open with neutral-reference deduplication, cooperative cancellation preserving warm `rawProcessor` / post-demosaic caches, Bayer fast-AHD viewport drag acceleration isolated from exact/final caches, and warm adjacent-photo standby LRU session prefetching on macOS and Windows with thread-safe DXGI surface pooling/readback leases and memory-pressure reclamation.

## [0.18.1]

### Fixed

- **macOS Zoomed Detail-Tile Misalignment After Agent Edits & Zero-Write Previews (`RawLabMac`)**:
  - Fixed zoomed 1:1 detail-tile seams and geometry misalignment after external Agent (`apply_edits`) or Darkroom Assistant edits (especially crop/geometry changes) by advancing `editRevision` in `applyAgentMutation` and `cancelAdjustmentInteraction`, immediately clearing and evicting `ViewportTileCache` on `editRevision` and preview-override transitions, and updating `scheduleDetailTilesIfNeeded` to use `geometryPreviewSettings`, `activeAgentPreviewFilmID`, and a `publishedResultTileRenderID`-gated `detailTileRenderID`.
  - Fixed `RenderEngine.renderViewportTile` passing `preview_long_edge = 1024` into raster `withInput`, which previously downsampled high-resolution JPEG/PNG/TIFF/HEIC inputs before ROI tiling (`options.preview_long_edge = 0`).
  - Added a defensive `PhotoCanvas.detailTileMatchesFrame` native-dimension guard and restricted `EditorView` detail-tile overlays/requests to the active result pane so after-edit detail tiles never bleed onto side-by-side "Before" or hold-`\` views. Anchored with revert-to-red multi-tile regression tests in `RawLabMac/tests/agent/MacAgentTests.swift`.

## [0.18.0]

### Added

- **RawLab Analog Open-Source Engine, Clean-Room Assets & Physical Negative Scan (`#872`–`#885`, `#896`, `#918`, `#919`, `#927`, `#942`–`#944`, `#1029`)**: Statically merged `lutools/src/analog/` as `GPL-3.0-only` source without legacy licensing or dynamic libraries; added `tools/film-data/` (`23` manufacturer datasheet definitions and digitized datasets); bundled clean-room `Shared/AnalogAssets/` (`film_pack_v4.rfilm`: `20` stocks with full-range monotonic highlight roll-off + `10` print papers; `diffusion_catalog.roptics` v3: `22` optical diffusion presets) with trademark-free display names and `test_a6_license_audit.py`; added layer-by-layer spatial GPU/CPU optical effects (`<= 2048 px` unified canvas, datasheet grain anchors); added physical **Negative Scan** (`output_mode`, `auto_wb`, narrowband RGB spectra, CMY filters, `edit-json-v26`) and `8` built-in Negative Scan quick presets across all four platforms.
- **Agent Provenance, Desktop Local IPC Takeover & VLM Darkroom Assistant (`#784`, `#884`, `#887`, `#893`, `#895`, `#902`, `#922`, `#984`, `#1031`)**: Added `edit_provenance`, `v25`/`v26` self-describing CLI/MCP specs, single-source `lutools` darkroom scopes/probe thresholds, `agent-ipc-v1` JSON-RPC 2.0 takeover over `0600` UDS (macOS) and Named Pipe (Windows) with consent confirmation, zero-write previews, Stop/Undo (`user_revoked`), and the built-in VLM Darkroom Assistant (local Ollama/LM Studio default + opt-in BYOK cloud, `B->S->H` skill profiles, custom `.md` skills, full `v25` adjustment/geometry/crop parity, and OpenAI-compatible `<think>` stripping / DeepSeek fallback).
- **Professional Scopes & 4-Anchor Tone Curve Sync (`#889`, `#891`, `#894`, `#912`, `#981`)**: Added single-source `lutools` Waveform, RGB Parade, and Vectorscope computation and trace coloring with macOS and Windows Pro Scopes panels and up to `4` synchronized Tone Curve probe anchors.
- **Export Privacy, Compact Android Format Selector & JPEG Quality / Size Estimation (`#886`, `#892`, `#926`, `#964`)**: Default-stripped GPS and camera/lens serial/owner tags with opt-in toggles across four platforms (including Android `0xA435` `LensSerialNumber` preservation), compact Android format picker, cross-platform JPEG quality (`1–100`), and asynchronous native size estimation.
- **200 MP Source Cap, GPU Memory Budget Planner & Tiered Banding (`#907`, `#908`, `#928`, `#933`, `#954`, `#956`, `#960`, `#970`, `#971`, `#986`, `#987`, `#989`–`#992`, `#996`–`#999`, `#1002`)**: Raised source cap to `200 MP`; added shared GPU memory budget planner and D3D11 allocation ledger; `T1` partial residency and `T2` banded local masks/spot heal across Metal, D3D11, and GLES 3.1; runtime device-OOM step-down/retry (fallback reason `15`); `32 MiB` Metal SDR band cap and RAM-aware Mac batch pool; on-demand SDR plane and streaming Ultra HDR JPEG fallback; iOS `os_proc_available_memory` and Android memory hints; needed-vs-available OOM diagnostics across macOS, Windows, and Android.
- **Content-Based File Detection, Raster TIFF & Release Gates (`#909`, `#910`, `#938`, `#950`, `#959`, `#1000`)**: Wired `lutools` content-based file-type detection across all four clients; added Android 8/16-bit raster TIFF decoding and bounded tiled-TIFF geometry with cross-platform format parity checks; added Windows `8 GB` simulated VRAM gate (`gate-windows-vram.ps1`) and rare-format RAW + Android GPU release gate (`raw_gate.py`).

### Changed

- **8-Layer `lutools` DAG, Client Reorganizations & Governance Ratchets (`#879`, `#888`, `#898`, `#943`, `#1004`–`#1027`)**: Migrated `lutools/src/` to an 8-layer unidirectional DAG and symmetrically split GPU/Analog backends; introduced `Shared/RawLabAppleUI`, reorganized `RawLabWindows`, and split large client files; retired `.github/CODEOWNERS` in favor of `R-GOV-1` (`test_contract_monotonicity.py` + `high_risk_paths.py`) and enforced `R-ROT-1/2/4`, `R-PERF-1` (`perf_invariants`), and `R-PERF-2` (`compare_bench.py`); completed Diátaxis doc rewrites and comment cleanup.
- **Core Helper Unifications & CI Runner Speedups (`#913`, `#915`, `#916`, `#948`, `#951`–`#953`, `#955`, `#966`, `#973`, `#977`, `#978`, `#982`, `#983`, `#993`–`#995`, `#1001`, `#1003`)**: Unified HDR band planners, D3D11 shader call sites, `kMaxJpegSide`, XMP extraction, and RFB1 TLV table parity; added local JIT runner pools, warm native caches, D3D11 shader compile ceilings, and `development` tested-tree reuse.

### Fixed

- **Camera RAW, Large-RAW Metadata & X3F/DNG Compatibility (`#906`, `#911`, `#917`, `#923`–`#925`, `#930`, `#931`, `#969`, `#972`, `#974`, `#980`, `#985`, `#988`, `#1030`, `#1032`)**: Backported Panasonic Format-8 multi-row tile decoder (`DC-S1RM2` `177 MP`); added bounded seekable native capture metadata reader and cancellable `16 MiB` `SourceExif` queue on Android; unified LibRaw -> Adobe DNG SDK open fallback, monochrome RAW master-recipe WB, 4-color CMYG temperature-WB fallback, full Sigma Classic/Merrill/Quattro X3F `normal-v1` extended-linear highlight headroom (`#1030`), and low-Kelvin single-matrix WB isotherm/response bounds (`#1032`).
- **GPU Shaders, Concurrency Races & Stability (`#900`, `#903`, `#904`, `#914`, `#920`, `#929`, `#932`, `#934`, `#935`, `#939`, `#940`, `#949`, `#957`, `#963`, `#965`, `#967`, `#968`, `#975`, `#976`, `#1008`)**: Split Android GLES chroma denoise into per-stage programs (`<= 256 KiB` SPIR-V ceiling) and hardened shader inventory allowlists; retained tiled-filter working sets in `FilterBufferPool` and synchronized Metal sharpen lease release; required precompiled Metal libraries in release builds, hardened iOS simulator sysroot matching, and pruned stale `HDRCanvas` archives; rescheduled Android detail tiles post-commit, fixed `INV-5` edit-commit race, propagated D3D11 HDR cancellation, and reset HDR state in `EditorWorkflowSmokeTests.swift`.

## [0.17.2]

### Fixed

- **GPU Chroma Noise Reduction Artifacts on High-ISO Photos (`#936`)**: GPU
  chroma noise reduction could produce coloured blocks, streaks and white
  rectangles in exports and previews of high-ISO photos; on macOS the same
  edit could also render differently from run to run. Affected
  `0.15.0`–`0.17.1` on macOS and Windows for photos at least `7,477 px` wide
  when chroma noise is detected and the image is processed on the GPU in one
  piece, and on Android chroma noise reduction mode `2` previews larger than
  about `830×830` and exports up to about `5.6 MP`. The
  Metal and D3D11 guided-filter strip plan read and wrote past its scratch
  buffer; Metal and D3D11 now share one strip planner
  (`lutools/src/gpu/chroma_guided_strips.h`) that sizes the scratch for at
  least one strip plus its halo and refuses instead of overrunning (GPU
  `Auto` falls back to CPU, `Force` reports an error). On Android the GLES
  coarse-grid coefficients overflowed a band buffer, which is now sized for
  the coarse grids. On macOS and Windows, photos narrower than `7,477 px`
  render exactly as before.

## [0.17.1]

### Fixed

- **Windows D3D11 Photo Shader Cold-Compile Freeze**: Eliminated exponential
  FXC (`D3DCompile`) inlining in `kD3DPhotoShader` (`photo_gamut_shader.h` and
  `d3d11_photo_shader.h`) by consolidating `evaluate()` to a single `[loop]`
  call site and guarding `gmCompressSceneForGamut()` / `gmOkSMax()` /
  `gmCubicChannelRoot()` with HLSL `[loop]` while keeping Metal, GLES 3.1, and
  CPU math bit-exact. Cuts cold `cs_5_0` `O3` compile time from `>600 s`
  timeout to `<10 s` (`~140 KiB` DXBC) and adds DXBC-size (`<= 256 KiB`) and
  compile-duration guards in `d3d11_shader_tests` plus `--gpu force` in
  `scripts/release/smoke-windows-gpu.ps1`.
- **Windows D3D11 HDR VRAM Spikes on High-Megapixel RAWs (100MP+)**: Added
  VRAM-budgeted (`clamp(vram/16, 16 MiB, 1 GiB)`) `16 MiB` banded streaming
  across all D3D11 HDR stages (`hdr_edit`, `hdr_geometry`, `hdr_resample_h/v`,
  `hdr_detail`, `hdr_effects`, `hdr_output_sharpen`, `hdr_analyze_luminance`,
  `hdr_map_display`), tightened resident buffer lifetimes, and added
  inter-plane `Flush()` calls, cutting 102MP GFX100S HDR VRAM usage from
  `4.6–7.0 GB` to `<250 MB` with full CPU parity verified by forced-banding
  tests in `hdr_gpu_tests`.
- **Windows DirectML AI Denoise 100MP VRAM Coordination**: Added D3D11 photo
  and HDR GPU cache release plus `IDXGIDevice3::Trim()` prior to DirectML AI
  denoise preparation, shared ref-counted D3D12/DirectML device and command
  queue (`SessionOptionsAppendExecutionProvider_DML1`) across concurrent
  sessions, persistent per-slot `Ort::IoBinding`, earlier packed-RAW host
  buffer release, and live DXGI VRAM telemetry with actionable low-VRAM
  diagnostics (advising `Fast` mode when `Quality` hits GPU memory limits).
- **Cross-Platform Metal & GLES HDR Banded Streaming & AI GPU Cache Release**:
  Extracted shared HDR band geometry helpers (`hdr_gpu_bands.h`), extended
  `16 MiB` banded streaming to Metal (`metal_hdr.mm`) and OpenGL ES 3.1
  (`gles_hdr.cpp`) across all HDR compute stages, and enabled pre-AI GPU
  source/workspace cache release across all platforms (`pipeline_ai.cpp`).
- **Core RAW/DNG Compatibility (Non-JXL Adobe DNG SDK Fallback & Monochrome RAW)**:
  Added automatic Adobe DNG SDK (`LIBRAW_DNG_ALL`) fallback in
  `raw_processor.cpp` when LibRaw's native DNG unpacker fails on non-JXL DNG
  variants, and opened monochrome RAW (`channels == 1`) support across
  `raw_processor.cpp` and `lens_correction.cpp`.
- **Android GLES Photo Shader Inlining Reduction**: Consolidated
  `kPhotoComputeShader` (`gles_photo_shader.h` and `dcp_look_shader.h`) from 6
  to 1 static `evaluate()` call site in `main()`, unified `evaluate()`'s 4
  `gmCompressSceneForGamut`/`gmCompressSceneSrgb` paths (and shared DCP
  `baseDisplay`) down to a single static `neutral3Gamut()` and `lookup()` call
  site, reducing `spirv-opt -O` shader size by ~7.0× (`1,087,916 B` →
  `154,732 B`, `~151 KiB`) so mobile ARM Mali/Immortalis and Qualcomm Adreno GLES drivers
  do not hit shader-compiler OOM, hangs, or crashes when opening RAWs with GPU
  acceleration enabled. Added static call-site and SPIR-V size (`<= 256 KiB`)
  regression guards in `check_gles_shader.py` and resized wide-gamut LUT/DCP
  parity tests in `gles_photo_pixel_tests.cpp`.
- **Android RAW Import, OEM MIME & Header-Sniffing Compatibility**:
  Expanded `RawFiles.mimes` with Android/OEM RAW MIME types (`image/dng`,
  `image/x-panasonic-raw`, `image/x-pentax-raw`, `image/x-dcraw`, etc.), kept
  OEM-mislabeled RAW rows (e.g. `.DNG`/`.PEF`/`.RW2` stamped `image/jpeg`)
  visible in `PhotoStorage.album()`, added content-aware header sniffing
  (including bounded TIFF IFD0 `DNGVersion` `0xC612` inspection and transcoded
  JPEG preview fallback) in `PhotoStorage.import()`, `SystemPhotoStore`,
  `BatchExportModel`, and `LUTCompatibilityPreview`, and attached non-PII
  diagnostic context (`gpuMode`, `hdrEnabled`, `inputKind`, `extension`,
  `nativeStatus`, `unsupportedReason`) to Android `renderOrExportFailure` logs.

## [0.17.0]

### Added

- **RAW Front-End Processing v4, Working Color Space & DCP Camera Input Profiles (`#815`, `#822`, `#824`, `#831`, `#832`, `#834`–`#842`, `#846`, `#848`, `#856`, `#859`, `#860`, `#863`, `#865`, `#867`, `#868`)**:
  Added Processing Version 4 (`rawlab/4/standard`, default for new RAW edits) with
  parallel striped AAHD + VNG noise-adaptive dual Bayer demosaic, front-end
  capture sharpening (`raw_detail`, schema `v23`), CFA source capability gating,
  Camera RAW HDR v4 parity across all four platforms, scene-side `OkLCh_LMSReg`
  hue-preserving gamut compression with 9-stage intermediate clamp remediation
  across CPU/SIMD/Metal/D3D11/GLES 3.1, and scene-linear DCP Camera Input
  Profiles (dual-illuminant mired interpolation, DNG embedded profiles, SHA-256
  profile library, schema `v25`) across macOS, iOS, Android, Windows, CLI, and
  `rawlab_mcp`.
- **Wide-Gamut Export & 16-bit Lossless Compressed TIFF (`#782`, `#852`, `#857`, `#864`, `#866`)**:
  Added SDR wide-gamut export (`sRGB`, `Display P3`, `Adobe RGB (1998)`,
  `ProPhoto RGB`) with real ICC embedding and `16-bit` lossless compressed TIFF
  export (`Default` Deflate/ZIP predictor 2 & `Legacy` LZW, `< 4 GiB` Classic
  TIFF guard, Android strip/streaming write & memory preflight, schema `v24`)
  across all four platforms, `BatchJournal`, CLI, and `rawlab_mcp`.
- **Named Edit Snapshots & Reference Photo Split View (`#783`, `#847`, `#850`, `#855`)**:
  Added SDR/HDR-independent named snapshots in SQLite WAL `edits.db`
  (`schema_version = 2` idempotent upgrade, corrupt-row quarantine, single-step
  Undo restore) and Side-by-Side / Wipe Reference View (saved snapshot, folder
  photo, or read-only external image) with dual histograms and cross-image
  `RGB + HSB` vector crosshair probes across all four platforms.
- **Read-Only RAW Focus Point Display — Phase 1 (`#844`, `#849`, `#854`, `#861`)**:
  Added LibRaw `0.22.2` single-point / `AFInfo` / EXIF `SubjectArea` extraction,
  `lutools` geometry projection, honest unavailable badges, and view-only
  four-platform canvas overlays plus CLI/`rawlab_mcp` metadata output.
- **Read-Only Adobe XMP Import — Phase 1 (`#845`, `#851`, `#858`, `#862`)**:
  Vendored `pugixml` v1.15 (`MIT`) for one-way `.xmp` preset import into
  `presets.db` (approximate-mapped vs skipped summary) and Enhanced Profile LUT
  import with `Approximate base · Unverified` badges and zero sidecar writeback.
- **AI Denoise v2 Dual-Mode Hardware GPU (`#833`)**:
  Upgraded desktop hardware-GPU AI denoising to dual-mode `Fast` (Ansel) +
  `Quality` (DualDn RAW + NAFNet) with smaller on-demand downloads (`~124 MB`
  Apple Silicon macOS, `~249 MB` Windows x64).

### Fixed

- **Half-Size X-Trans Concurrency Determinism (`#853`)**: Eliminated LibRaw
  `copy_bayer()` / `copy_fuji_uncropped()` OpenMP race conditions on half-size
  X-Trans decodes.
- **Sigma DP1S X3F Full Highlight Range & Mac Legacy Retry (`#827`)**: Widened
  DP1S saved `highlight` admission to full SPP `[-2.0, +2.0]` (ISO 50
  `[-2.0, +2.8]`), added offending-field rejection diagnostics, and added a
  one-click macOS legacy-develop retry button.

Version `0.17.0`, build `32`. See the
[release notes](docs/releases/v0.17/v0.17.0.md) for compatibility, known
issues, and coverage.

## [0.16.1]

### Added

- **v5 White-Box Parametric Master Recipes (`#814`)**: Upgraded all 14 built-in
  master recipes to parametric `v5` definitions (`CameraCalibration`,
  `SelectiveColor`, `FilmOptics`, and `Grain` alongside `ToneCurve`,
  `ColorGrading`, `HSL`, `ToneControls`, and `Atmosphere`) with `0–200%`
  strength scaling, lossless detachment and copy/paste transfer across all four
  clients, CLI, and `rawlab_mcp`, while preserving legacy `v4` compatibility.
- **Minimalist Master Recipe Icons & 192px Live Photo Previews (`#817`)**:
  Redesigned static master recipe icons and added debounced `192px` live photo
  previews across macOS, iOS, Android, and Windows with RAW cache reuse and
  memory-pressure / photo-switch invalidation.
- **Clean-Room Kodak Film LUTs (`#813`)**: Clean-room rewrote all 23 Kodak film
  LUTs (`Shared/generate-cleanroom-kodak-luts.py`), removed 5 unconfirmed
  camera LUTs (updating bundled SDR looks to 24), and updated LUT source docs.
- **macOS & Core RAW Open Latency Improvements (`#825`)**: Published the edited
  preview ahead of the neutral reference frame, retained RAW/GPU caches on
  neutral reference renders (`SONY2FUJI_INTENT_PREVIEW`), deferred Lensfun DB
  loading until lens correction is enabled, enabled lazy Metal shader
  compilation, and added early `GpuSurface` size-mismatch bailout.
- **Documentation & Quality Gates (`#811`, `#818`, `#820`)**: Added bilingual
  `v0.16.0` user manuals and website deployment guide, RAW front-end quality
  gate (`WP0`), and working color space ADR (`WP3`).

### Fixed

- **HSL Lightness Chroma Rolloff & Slider Visuals (`#812`)**: Smoothed HSL
  lightness chroma rolloff across CPU/Metal/D3D11/GLES and removed yellow
  slider track fill.
- **Preview Exposure Anchor & Display-Scale WB Probe (`#816`, `#823`, `#819`)**:
  Anchored preview exposure at the active FBDD level, scaled half-size RAW WB
  probes against native dimensions, ordered 1px probe bounds, and sized client
  WB probes from the displayed photo edge across all four platforms.

Version `0.16.1`, build `31`. See the
[release notes](docs/releases/v0.16/v0.16.1.md) for compatibility, known
issues, and coverage.

## [0.16.0]

### Added

- **Non-Destructive `Mask Stack v1` & `Spot Heal / Clone v1` (`#799`, `#800`, `#801`, `#802`, Epic `#781`)**:
  - Added SDR Edit JSON **schema `v22`** (`lutools/docs/edit-json-v22.schema.json`,
    reserving `v21` and `RFB1` tags `0x0900–0x091F` for open PR `#767`, emitting
    lowest-compatible schema `<= 20` when masks/heal are empty) and nullable
    `RFB1` TLV tags `0x0A00` (`LocalMasks`) / `0x0A01` (`SpotHeal`) with atomic
    rollback and zero new frozen `sony2fuji_session_set_*` setters.
  - Implemented `Mask Stack v1` at Stage `[5]` (up to `16` layers × `16`
    sub-components: `linear_gradient`, `radial_gradient`, edge-aware `brush`,
    `luminance_range`, `color_range`, `low_sat_protect`; Porter-Duff
    `add`/`subtract`/`intersect` + `invert`; 16 local adjustments including
    free-endpoint `toneCurve`; `sony2fuji_session_render_mask_overlay` magenta
    preview C ABI) and `Spot Heal / Clone v1` at Stage `[3]` (up to `128`
    `Circle`/`Stroke` items, `Heal`/`Clone`, deterministic `Auto` 3-ring ×
    16-angle search & `Manual` anchor, distant `ViewportROI` source patches),
    both in normalized uncropped `[0, 1]²` source coordinates across CPU, Metal,
    D3D11, and GLES 3.1 (`<= 2` RGB8 DN parity; `0` extra GPU passes when
    inactive).
  - Delivered four-platform native canvas UX (layer stacks, on-canvas handles,
    range eyedroppers, magenta overlay default ON, desktop shortcuts, mobile
    `Apply`/`Cancel` workspaces with pinch/pan arbitration, Android draft
    survival), opt-in copy/paste transfer groups (`local_masks` / `spot_heal`,
    unchecked by default, HDR rejected), 6-locale localization across 30
    catalogs, SQLite/`gui_store` persistence, and CLI/`rawlab_mcp` `v22` support.
- **Multi-Wave UX Consolidation, Global Settings & Lightroom Desktop Workflow (`#805`, `#806`)**:
  Consolidated four-platform global Settings and slimmed About views (moving
  AI model deletion and default-off photo margins into Settings), unified the
  `Local` category, promoted Halation/Bloom under Effects, added collapsed
  summaries, inline single-parameter controls, graceful degraded-look editing
  for missing external `.cube`/`.rlook` files, 3 configurable desktop inspector
  expansion modes (`exclusive`, `category-exclusive`, `parallel`), embedded
  `.x3f` preview thumbnail extraction, 120 fps decoupled GPU `Canvas` mask
  brush previews, and Lightroom-aligned macOS/Windows single-click `Fit ↔ 100%`
  zoom, edge-clamped pan, `Spacebar` Hand tool, single-key shortcuts, and
  right-click context menus.
- **Roadmap Update (`#804`)**: Added phased read-only RAW focus point display
  (via pinned LibRaw `0.22.2`) to the `v0.17.0` milestone in
  `docs/architecture/roadmap.md`.

### Fixed

- **Windows Sidebar Thumbnail Cache, Prefetch & Fast SMB Reads (`#808`)**:
  Added bounded LRU `PhotoThumbnailCache` (`512` entries / `64 MiB`, active
  pinning, `DeactivateThumbnail()` vs `ReleaseThumbnail()`, `editStateEpoch` /
  `adjustedUpgradePending`) and priority `ThumbnailWorkQueue`, throttled +
  trailing refresh with overscan prefetch, stamp-validated `CachedNativeIndex`
  eliminating per-thumbnail SQLite re-opens/lock polling, buffered `64 KiB` MPF
  scanning (`jpeg_mpf.cpp`), single-pass `1 MiB` sequential preload, and
  pre-rotation `IWICBitmapScaler` for `>= 512px` opaque 8-bit JPEGs.
- **Classic Sigma X3F Clipped Highlights & ISO 50 Shoulder (`#807`)**:
  Neutralized neon-pink clipped highlights on Classic TRUE (pre-Merrill) Foveon
  X3F `scene-linear` decodes via 14-bit intermediate headroom, net full-well
  rescaling (`RawSaturationLevel - DarkLevel`), pre-matrix neutralization along
  `n = M⁻¹[1, 1, 1]` with neighbor chroma damping, closed-form monotone
  highlight shoulder LUT (`+0.80` offset for `CaptureISO <= 50` with PROP `ISO`
  fallback), re-fit `dp1s-v1.json`, RAW cache key bump (`:x3f-v2:`), and
  symmetric `Pipeline::x3fError` clearing on C ABI `SessionLease` acquisition.
- **Viewport ROI Wavelet Denoise Parity (`#806`)**: Cached global sparse-patch
  and stratified-energy wavelet noise/EAW models (`prepareWaveletRoiAnalysis` /
  `applyWaveletDenoiseRoi`) with full spatial support halo across
  `Pipeline::processPreviewRoi`, eliminating per-tile full-RAW copies and
  blotchy artifacts on texture-only zoomed ROI tiles.
- **Desktop Undo/Focus & Mobile Cache Safety (`#806`)**: Fixed macOS `Cmd+Z` /
  `Cmd+Shift+Z` `@Observable` reactivity, atomic auto-layer mask brush Undo /
  `Esc` rollback, `keyWindow === editorWindow` scoping, Windows WCAG 2.1.2
  `Shift+Tab` canvas focus escape, uncommitted numeric draft preservation on
  `OpenSettings()`, four-platform P0 layout/dirty-dot defects, and Android
  `SettingsCacheCleaner` TOCTOU via `WorkingCopy` leases.

Version `0.16.0`, build `30`. See the
[release notes](docs/releases/v0.16/v0.16.0.md) for compatibility, known
issues, and coverage.

## [0.15.1]

### Changed

- **Sony Mobile Camera Thumbnails, 16 MiB Streaming Transfer & BLE Wake (Android & iOS, `#787`)**:
  Shared mobile RAW+JPEG pair thumbnails (`0x923e` halved), added Android 48 MiB
  bounded LRU disk cache and priority/LIFO scheduler, switched iOS thumbnail
  queue to large-priority + LIFO (`64 → 192` cache) with off-`@MainActor`
  decode, upgraded `0x923d` streaming transfers to `16 MiB` (with automatic
  `4 MiB` fallback, Android `WifiLock` and dual-slot async MediaStore publish,
  and iOS `bufferedOffset` cursor), and replaced fixed `3s × 8` BLE `cc06`
  polling with progressive backoff (`[0.5, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0 × 6]s`).
- **Documentation, Roadmap & Governance Lints (`#774`, `#788`)**: Replaced
  enforceable agent prose with executable `scripts/ci/` lints and JSON Apple
  shell manifest, synced `PRODUCT.md` and `docs/architecture/baseline.md`, and
  added the `v0.15.1–v1.0.0` roadmap (`docs/architecture/roadmap.md`).

### Fixed

- **GPU Adapter Hardening, Metal Architecture Guard & Smoke Isolation (`#789`, `#776`)**:
  Unified DXGI WARP software-adapter filtering (`dxgi_adapter_policy.h`) across
  D3D11 and DirectML so virtualized `Microsoft Basic Render Driver` (`flags = 0`)
  never reports as hardware GPU, guarded `HDRCanvas.swift` Metal library/archive
  creation against `nil`/empty/`"Unknown"` device architecture names, and
  isolated `RAWLAB_APPDATA_ROOT` by default in `smoke-windows-gpu.ps1`.
- **Carried-Over `v0.14.0` Known Issues (`#796`, `#776`)**:
  - Fixed rare zero-tolerance adjustment-paste rejections of Android `Float32`
    slider-endpoint strengths across Swift (`RawLabKit`), Windows C#, C++
    (`lutools`, aligning `scalarBounds("light.exposure")` to `[-5.0, 5.0]`), and
    Android cross-recipe `seedStrength` handling; added 4 shared quantization
    boundary scenarios (`84 → 88`).
  - Fixed iOS QR scanner preview orientation on landscape / iPad via
    `AVCaptureDevice.RotationCoordinator` KVO and `effectiveGeometry` fallback
    (`videoRotationAngle`), resumed cleanly after cancelled pull-down dismissal,
    and removed `[weak self]` capture from `deinit`.
  - Degraded gracefully on Windows when writing back an auto-repaired legacy
    normal-mode X3F edit record fails on open (keeping repaired in-memory
    settings, recording `editPersistence` / `repairLegacyNormalX3fOnOpen`
    diagnostics, and normalizing `diskRecord` in `EvaluateExternalEditsRecord`
    to prevent external hot-reload flag resurrection).
- **Runtime, Native Transfer, Link & Batch Stability (`#787`, `#790`, `#795`)**:
  Eliminated intermittent macOS shutdown `SIGSEGV` (`#793`) by converting
  process-lifetime Metal singletons/caches to immortal heap allocations and
  confining `MacViewportTileEngine` to its serial queue; removed `#[no_mangle]`
  from Rust-internal `x3f-sys` `legacy_offset` globals to fix iOS static-link
  collisions (`#792`); resolved Windows `EditWorkflowTests` native transfer and
  batch journal bugs (`#791`), `BatchPipelineEnginePool.drain` semaphore leak,
  Android batch import progress jump-backs, and 26 stale Tier B tests across
  four platforms.

Version `0.15.1`, build `29`. See the
[release notes](docs/releases/v0.15/v0.15.1.md) for compatibility, known
issues, and coverage.

## [0.15.0]

### Added

- **Full-Residency GPU Pipelines, Display/ROI Admission & Precompiled Metal (`#762`, `#763`, `#766`, `#772`)**:
  Implemented session-owned full-residency SDR GPU rendering across Metal,
  D3D11, and GLES 3.1 (merged command encoders, inline uniforms, cached
  viewport RAW buffers and dehaze analysis, macOS 14 safe-math shader
  fallbacks), admitted raster `DisplayBuffer` inputs (keeping normal X3F
  CPU-only) and 1:1 `ViewportROI` zoomed tiles onto all three GPU backends,
  and added embedded precompiled `.metallib` blobs, zero-copy physical-device
  Metal uploads, GPU geometry/perspective/atmosphere shaders, Metal/D3D11/GLES 3.1
  HDR GPU acceleration, direct Android HDR `RGBA16F` output, conditional macOS
  highlight clipping masks, and batched Core ML / DirectML DualDn inference.
- **Unified SQLite 3.54.1 WAL Persistence, `RFB1` Binary TLV ABI & Persistent CLI/MCP Worker (`#772`)**:
  Vendored SQLite 3.54.1 (Public Domain) for incremental edit and preset
  storage (`edits.db` / `presets.db`) with automatic one-time lossless
  migration from legacy JSON stores across all four clients and CLI/MCP;
  introduced `RFB1` binary TLV parameters, unified SDR/HDR session C ABI, and
  persistent CLI/MCP worker sessions retaining caches across exact renders
  (`worker_session.h`).
- **GPU Display Surfaces & 3-Stage Desktop Batch Export (`#772`)**:
  Added native GPU surface display paths (`IOSurface` / DXGI /
  `AHardwareBuffer`, with lazy cached `UIImage` identity reuse on iOS) and a
  3-stage concurrent batch export pipeline on macOS and Windows.
- **Cross-Platform Opaque-Box E2E & Benchmark Suite (`#772`)**:
  Added reproducible multi-platform verification and Before/After performance
  harnesses under `tests/e2e_perf/`.

### Changed

- **CPU SIMD Vectorization, Strip-Mining & Multi-Core Decode (`#765`, `#772`)**:
  Replaced full-frame float temporaries in SDR CPU spatial filters with 64-row
  rolling ring buffers and portable NEON/SSE2 micro-kernels (`simd_float.h`),
  added runtime dynamic-dispatch Google Highway SIMD (reusing the already-pinned
  Adobe DNG SDK archive), unified `CpuExecutor` threading, parallelized LibRaw
  decode and VNG demosaic, and accelerated 16-bit lossless PNG export
  (`libspng` SUB filter + compression level 1).
- **Core, Client & Process Modularization (`#770`, `#772`)**:
  Decomposed `Pipeline`, Windows `MainWindow`, and Apple view-models; updated
  third-party notices for vendored SQLite 3.54.1 and shared core Highway SIMD
  reuse; added long-task / multi-stage execution efficiency guidance to
  `AGENTS.md`.
- **Persistence Downgrade Note**: SDR edit JSON schema stays at `20` (same as
  `0.14.x`), while edits written after upgrading live in SQLite WAL stores
  (`edits.db` / `presets.db`) and are not read back by `0.14.x` or earlier.

### Fixed

- **Phone Gain-Map HDR EXIF, Dual-Metadata XMP & Orphan Gain-Map JPEGs (`#771`)**:
  Relaxed portable HDR EXIF/TIFF and JPEG marker gatekeeping for Xiaomi 15
  Ultra, WeChat LivePhoto, and metadata-scrubbed phone HDR JPEGs, added
  `<rdf:Seq><rdf:li>` 3-channel XMP support for dual-metadata GainMap JPEGs
  (e.g., iOS 18/26), and imported complete single-stream JPEGs with orphan
  GainMap tags as ordinary SDR while still rejecting multi-stream GainMap
  JPEGs on SDR paths and flagging truncated secondary streams as
  `MALFORMED_AUX`.
- **EXIF-Scrubbed SDR MPF JPEGs (`#760`)**:
  Anchored SDR MPF primary bounds to the actual JPEG EOI so Sony MPF JPEGs
  with modified `APP1` sizes (e.g., WeChat `mmexport*.jpg`) avoid false
  auxiliary-overlap errors or premature truncation.
- **Android Sony SSH Single-Attempt Auth (`#769`)**:
  Capped Android `SonySshTunnel` authentication to one credential attempt per
  connection to prevent immediate `pam_tally2` lockout on cameras such as Sony
  α7 V (`ILCE-7M5`).
- **GPU Color Parity & Shader Synchronization (`#772`)**:
  Fixed iOS banded Metal `BasicToneV3` field-height truncation (`9 DN → 1 DN`),
  cross-dialect `applyHsl` float32 cancellation across CPU/Metal/D3D11/GLES,
  Metal `tgQuantile` missing `threadgroup_barrier` synchronization, Metal HDR
  non-power-of-2 threadgroup clamping, and GLES `ChromaBuf2` `coherent` /
  `memoryBarrierBuffer()` ordering.

Version `0.15.0`, build `28`. See the
[release notes](docs/releases/v0.15/v0.15.0.md) for compatibility, known
issues, and coverage.

## [0.14.1]

### Fixed

- **Sony Legacy Camera Card Listing & Tether Baseline (Android & iOS)**:
  Streamed legacy `0x9212` Sony camera card listing newest-first in 25-handle
  batches with determinate `X / N` progress so large SD cards no longer stall
  connection admission, preserved legacy incremental import resume safety,
  bounded fresh tether baseline inspection to the newest 8 handles with
  deferred handle commit for burst drain safety, and skipped Android SSH
  port-22 probing when the user cancels a connection (`#757`).
- **Windows Stability, Geometry Tab & Desktop Zoom-Out Centering**: Fixed
  intermittent Windows preview and `.cube`/`.vlt` LUT cache file-sharing
  failures, stale probe races, D3D11 DCP cache reset after neutral switches,
  Windows Geometry & Lens tab opening and error reporting, and smooth viewport
  re-centering on zoom-out on Windows and macOS (`#756`).
- **Cross-Client Raster & MPF Validation**: Relaxed SDR MPF, PNG metadata,
  EXIF, and ICC validation across `lutools`, Windows, Apple, and Android to
  accept valid OEM SDR auxiliaries and DMA padding while strictly rejecting
  primary and auxiliary HDR gain maps (MPF `0x050000`, Apple legacy / UltraHDR
  v1 headers, and `GContainer` `GainMap` XMP; `#756`).

Version `0.14.1`, build `27`. See the
[release notes](docs/releases/v0.14/v0.14.1.md) for compatibility, known
issues, and coverage.

## [0.14.0]

### Added

- **On-Demand AI Denoise Model Download (macOS Apple Silicon & Windows)**:
  Desktop release packages no longer bundle DualDn / Restormer weights; they
  ship the GPU inference runtime and pinned `ai-model-catalog.json` for
  user-initiated in-app download (~588 MB on Apple Silicon macOS, ~294 MB on
  Windows x64; noncommercial licenses preserved, hardware GPU only, no CPU
  neural-inference fallback; `#728`, `#731`, `#735`, `#736`).
- **v0.14 Color Science, Spatial Detail & Film Optics (SDR schema `20`)**:
  Added Camera Calibration, Point Color (up to 8 swatches), Selective Color
  (9 CMYK bands), Classic B&W 8-channel Mixer, Spatial GPU detail migration,
  Texture, Luminance USM v2, Defringe (purple/green), Halation, Bloom, Negative
  Asymmetric Grain with 135/120 format presets, and updated `rawlab_mcp` / CLI
  sync (`#681`–`#684`, `#687`).
- **Sony Camera QR Wi-Fi Connect & ZV-E10 Tethering**: Added QR-code Wi-Fi
  connection on Android and iOS and streamlined ZV-E10 tethering (`#749`).

### Changed

- **Core Pipeline & Spec Consolidation**: Unified GPU admission (`#689`),
  single CPU stage ordering across full/ROI renders (`#696`), core HDR display
  statistics/mapping loops (`#694`), spec-generated field tables and MCP
  catalog snapshots (`#692`), and Apple SwiftPM model test consolidation
  (`#726`, `#729`, `#730`).
- **Release & CI Infrastructure**: Restored AI models and replay tensors in CI
  (`#737`), switched macOS ONNX Runtime download to NuGet 1.23.2 (`#742`),
  added ExifTool download fallback (`#741`), moved the three real-model Core ML
  tests to a mandatory Apple Silicon hardware release gate (`#747`), and updated
  the packaged ONNX Runtime third-party notice URL to NuGet.
- Downgrading to `0.13.x` or earlier is not supported for edits saved with SDR
  schema `20` (writers continue emitting `<= 18` when all `0.14.0` fields are
  at default).

### Fixed

- **Cross-Client Adjustment Paste Parity**: Aligned global grading wheel
  strength conversion, as-shot white balance preservation, Android
  nearest-representable rounding, and range-limit edge cases across all four
  clients (`#733`, `#734`, `#739`, `#740`, `#744`, `#745`, `#748`).
- **X3F Load Auto-Repair & iOS WB Picker**: Auto-repaired legacy normal-mode
  X3F lens and AI-denoise flags on load on macOS, iOS, and Android (`#746`) and
  disabled the white-balance picker on normal-mode X3F on iOS (`#727`).
- **Rendering, Persistence & UI Polish**: Fixed 1:1 ROI preview-to-export
  parity (`#699`), Basic v3 tone field ordering before calibration (`#703`),
  Android HDR display SDR lockout and drag flicker (`#680`), Android comparison
  mode button and label overlap (`#750`, `#751`), Android saveable dialog state
  (`#690`), Windows canonical preview cache key (`#688`), macOS memory-pressure
  preview cache reclamation (`#724`), and mobile camera keep-alive/JPEG resize
  memory handling (`#670`, `#671`).

Version `0.14.0`, build `26`. See the
[release notes](docs/releases/v0.14/v0.14.0.md) for compatibility, known
issues, and coverage.

## [0.13.0]

### Added

- **Tone Curve Free Endpoint X**: Endpoints can move horizontally inward along `X`
  across the master curve and `R/G/B` channel curves (gated by SDR edit JSON
  schema `18` and HDR schema `19` / `rawlab_hdr` processing version `10`, with
  writers selecting the lowest required version).
- **Mobile Sony SSH Access Auth & Dual-Slot Import**: Sony SSH Access Auth tunnel,
  UI, and α7M5 dual-slot import across iOS and Android (`#651`, `#658`).
- **Opt-In Diagnostic Logging & Cloud Upload**: Local diagnostic recording with
  redacted prefix paths, ZIP export, and Aliyun SLS cloud upload (`#652`).
- **Public RGBA16 Diagnostic C APIs & Windows Hot-Reload**: Public C RGBA16
  diagnostic entries, unified `gui_store` sync/lock in `sony2fuji` CLI, and
  Windows `sync_photo_edit` hot-reload support (`#642`, `#644`).

### Changed

- **v0.13 Architecture Deepening (W-A ~ W-F)**: Consolidated `RawLabKit`, aligned
  24 spec fields across all four clients, unified core `CanonicalEditState` and
  core HDR→SDR `RGBA8`/`BGRA8` encoding, split Android JNI 3-way, sunk
  `InspectionSuite` geometry/overlays and Sony PTP/IP + focus state machine into
  `lutools`, extracted `ViewportRenderEngine`, unified Android/Windows document
  and persistence coordinators, and consolidated Apple ProRAW/display preview ABI
  plus `PinnedSourceFile` / `AtomicOutputTransaction` (`#636`, `#638`, `#641`,
  `#649`, `#650`, `#653`–`#657`, `#659`).
- **Hosted CI Acceleration**: Improved Hosted CI throughput via dependency caches,
  parallel Apple models, and CMake third-party decoupling (`#646`).
- Downgrading to `0.12.x` or earlier is not supported for edits saved with SDR
  schema `18` / HDR schema `19` (`rawlab_hdr` processing version `10`).

### Fixed

- **Curve Canvas Isolation & Deletion**: Isolated point and parametric curve
  canvases and preserved Windows double-click curve point deletion across
  `ReleaseMouseCapture` (`#660`).
- **Desktop UI & HDR Polish**: Resolved macOS and Windows layout, HDR airspace,
  HUD, and v2 panel issues, and aligned Windows HDR inline display and float
  rounding (`#645`, `#648`).
- **Android Inspection Overlay**: Kept the inspection HUD unfaded during drags,
  measured stack height accurately, fixed overlay overlap and cache loops, and
  polished pill UX (`#661`).

Version `0.13.0`, build `25`. See the
[release notes](docs/releases/v0.13/v0.13.0.md) for compatibility and coverage.

## [0.12.1]

Mobile-only release for Android and iOS (macOS and Windows desktop packages
remain at `0.12.0`, build `23`).

### Changed

- **iOS & Android Editor**: Polished mobile editor workspace hierarchy with
  shared bottom tool rail, tonal surface cards, collapsible adjustment
  controls, and cleaner Apply/Cancel tool flow.
- **iOS & Android Camera & Tethering**: Refined Sony camera import and
  wireless tethering UI with simplified manual JPEG size options, adaptive
  3/4/5-column photo grids, bottom-sheet tethering parameter pickers, and clear
  manual Wi-Fi back-navigation copy.

### Fixed

- **iOS & Android**: Prevented distracting RAW loading banners while actively
  dragging adjustment sliders (`isAdjustingSlider` / editor interaction
  tracking).
- **iOS**: Deleting an imported look now removes only the look library entry
  without mutating photo settings outside an active tool draft, matching macOS
  and blocking deletion while a tool panel is open.
- **Android**: Used index-based keys in tether parameter option lists to avoid
  duplicate-value crashes and restored accessibility status semantics on the
  tether busy progress bar.

Version `0.12.1`, build `24`. See the
[release notes](docs/releases/v0.12/v0.12.1.md) for compatibility and coverage.

## [0.12.0]

### Added

- Tone Curve v2 across CPU, Metal, GLES, and D3D11 backends and all four clients:
  unrestricted endpoint Y coordinates (`y0` matte fade / `y1` highlight compression),
  Luminosity curve mode, 4-band Parametric Curves with 3 adjustable split points,
  `R/G/B` channel tabs on macOS/Windows, and on-canvas targeted curve dragging.
- Color Grading v2: independent zone Luminance sliders (Shadows, Midtones, Highlights),
  Global color wheel, Blending, and Balance controls across core, 3 GPU backends, and
  all four clients.
- On-canvas White Balance Eyedropper (`sony2fuji_session_sample_wb_probe` with
  blown-channel protection) and SDR raster relative White Balance across all four
  clients.
- Continuous desktop DualDn AI denoise blend (`0–100%`) reusing cached linear
  residuals with zero neural re-inference cost.
- Quantitative Sampling & Non-Destructive Inspection Suite on all four clients:
  live `RGB + HSB` probe, histogram luminance cursor, up to 4 geometry-tracked
  pinned anchors (Neutral vs Current), and 5 pure-view non-destructive inspection
  layers.
- Real `sRGB IEC61966-2.1` `APP2 ICC_PROFILE` JPEG embedding, deterministic
  coordinate-hashed 8-bit dithering, post-resize Output Sharpening
  (`Off / Low / Standard / High`), and lossless 16-bit PNG export on iOS (single
  and batch).
- Native memory-buffer B→S→H diagnostics (`sony2fuji_diagnose_image`,
  `sony2fuji_sample_region_bsh`), CLI `--analyze` / `--sample` / `--print-transfer`,
  desktop `rawlab-transfer-v1.json` import/export and draft-safe hot-reload banner
  with single-step Undo, plus expanded `rawlab_mcp` read-only and gated GUI-sync
  tools (`--enable-gui-sync`).
- Unified release packaging guide (`docs/process/release-packaging-guide.md`) and
  monotonic release-branch ancestry/build gates.

### Changed

- Master Recipe rendering performance optimization across RAW decode/unpack reuse,
  full BasicV3 GPU parity, half-size interactive proxies, fast LUTs, and parallel
  VNG fallback; Android Sony Wi-Fi access authentication, dual-slot import, and
  MagicOS 9 compatibility.
- Downgrading to `0.11.x` or earlier is not supported for edits saved with `0.12.0`.

Version `0.12.0`, build `23`. See the
[release notes](docs/releases/v0.12/v0.12.0.md) for compatibility and coverage.

## [0.11.2]

### Fixed

- **Android**: Pinch-to-zoom ROI tiles no longer stretch or flicker when zooming
  or panning past viewport bounds (`photoFullImageRect` / `detailTileDstRect`),
  visible tiles are retained ahead of overscan within the updated tile cache
  budget (`64 MiB` / `24` tiles), stale tile callbacks are ignored, and JNI
  `ViewportRoiScope` explicitly disables the session ROI on exit so full-preview
  renders stay uncropped.
- **macOS**: Left-sidebar photo tree thumbnails no longer self-invalidate into
  a livelock on `atime` (`NOTE_ATTRIB`) updates during decoding, unrelated
  sibling writes or slow edited renders no longer stall unedited thumbnails, and
  cancelled tile tasks cancel queued decode operations when no waiters remain.

This is an Android and macOS hotfix; Windows and iOS packages are not
republished. Version `0.11.2`, build `22`. See the
[release notes](docs/releases/v0.11/v0.11.2.md).

## [0.11.1]

### Fixed

- Android no longer aborts during cold start when R8 removes Aliyun RUM
  producer classes resolved by native JNI. The release APK retains those
  classes and checks their presence before signing.

This is an Android hotfix; macOS, Windows and iOS packages are not republished.
Version `0.11.1`, build `21`. See the
[release notes](docs/releases/v0.11/v0.11.1.md).

## [0.11.0]

### Added

- Sony Wi-Fi camera import on Android with media-library storage, one-tap
  incremental import, resumable transfers, duplicate-download skipping, and
  JPEG resize in both manual and incremental import. Camera import on iOS is a
  preview with newest-first sorting and optional Photos auto-save.
- Sony wireless tethering with live view, phone shutter, tap-to-focus, live-view
  focus frames, focus area controls, and automatic transfer of new photos; iOS
  tethering is a preview.
- Mobile 1:1 native viewport ROI tiling and progressive zoom on iOS and
  Android, plus cancellable progress UI for mobile HDR export.
- Edited-photo markers and rendered thumbnails on all four clients, Edited and
  Unedited filters on iOS and Android, and Recently Opened on iOS.
- Separate red, green and blue tone-curve channels and a vignetting-correction
  switch in the mobile editor.
- Automatic cleanup of old batch exports and tethering records, plus manual
  cleanup of camera originals and Android copies of photos opened from other
  apps.

### Changed

- Processing version 3 retunes highlights, shadows, contrast, black and white
  points, vibrance, clarity and dehaze, and widens SDR exposure to ±5 EV.
  Existing edits are upgraded only after validation and can be rolled back.
- The mobile editor uses compact tool workspaces with Apply and Cancel for each
  tool.
- Rendered DNG uses 16-bit integer data with embedded previews.
- Pasting skips noise-reduction settings the target can't use and keeps the
  target's processing version, with a notice in each case.
- PNG exports stage their output before replacing an existing file.
  Native-size processing is no longer stopped at 128 MP.
- Downgrading to 0.10.x or earlier is not supported.

### Fixed

- Full-frame development of Sony RAW shot in 4:3, 16:9 or 1:1.
- One unreadable edit record, batch journal, preset or look making the whole
  library unusable, plus quarantine for corrupt root edit stores and cleanup
  of temporary atomic-write files on iOS.
- Resetting SDR or HDR adjustments affecting the other rendition; HDR rendition
  controls gain group and per-slider resets on all clients.
- Pasting into RAW photos with ordinary-image placeholders, and recipes pasted
  onto HDR photos.
- Choice of X3F batch mode, lens-correction reset in X3F Normal mode, and
  older Windows X3F records.
- Windows and macOS update failures locking the editor, Windows manual installs
  not detecting updates, and Windows HDR display, cache lock, preview
  cancellation, UI save blocking, Reset All and frozen collection export
  commit/rollback.
- Aligned Force GPU unsupported diagnostics and D3D11 bounds, clean AI
  initialization failure rollback, hardened X3F panic/buffer bounds, and
  reliability/R8/export fixes across Android, iOS and macOS.
- Camera import recovery after disconnects, BLE/Wi-Fi connection fallbacks, and
  per-photo import failures stopping the whole batch.

Version `0.11.0`, build `20`. See the
[release notes](docs/releases/v0.11/v0.11.0.md) for compatibility and coverage.

## [0.10.0]

### Added

- Full HDR tone, color, detail and effects controls, HDR CUBE looks, HDR Silver,
  camera RAW development controls and supported desktop Bayer GPU AI denoising.
- Runtime-gated HDR HEIF export on macOS/iOS and broader iOS ProRAW JPEG export.
- System photo opening on all four clients, including Android photo shares and
  forwarding Windows file opens to the running app.
- 16-bit integer RGB PNG input on all four clients, 16-bit TIFF on
  macOS/iOS/Windows, Windows SDR HEIF and Android SDR HEIF on Android 9+.
- Expanded HDR Agent/MCP recipes, camera RAW/ProRAW sources, SDR exports,
  X3F rendering-mode preservation and MCP export to filesystems without hard links.
- Exportable local iOS error reports.

### Changed

- macOS and Windows Edit, Select and Preview workspaces with a larger canvas,
  separate folder/thumbnail navigation and reusable completed previews.
- Session-based editing without disk-revision reload locks; failed saves retain
  adjustments for retry, with older edit records still readable.

### Fixed

- iPad JPEG zoom clarity, iOS format detection and consistent photo-library
  originals/edit recovery across import entry points.
- macOS 14 SDR opening of supported ISO/Adobe gain-map photos and mixed
  HDR/SDR collection export; macOS/Windows raster batches with source AI enabled.
- Saved Merrill color modes and tone settings, X3F decoder selection and
  DCP import when an embedded tone curve is missing.
- Neutral RAW camera fields blocking adjustment transfer to ordinary images.
- Android JPEG video trailers/C2PA metadata.
- Windows blank canvas before the first preview, the lens entry for ordinary
  images, batch cancellation dropping the photo in progress, Reset All
  reopening a stale geometry/lens draft and Windows saves failing while edit
  records were being read.
- Opening photos with missing HDR looks or camera profiles.

Version `0.10.0`, build `19`. See the
[release notes](docs/releases/v0.10/v0.10.0.md) for compatibility and coverage.

## [0.9.3]

### Added

- HDR editing and gain-map or SDR JPEG export for supported camera RAW and
  Apple ProRAW on macOS, iOS, Android and Windows.
- iPhone Duo layout support with the iOS 27.1 SDK.

### Fixed

- iPad document picker presentation for photo and LUT import.
- Android master recipe rendering when calibrated as-shot white balance is unavailable.
- Windows ProRAW batch recovery when a target original is missing and stale
  format errors after switching to SDR JPEG.
- SDR JPEG cancellation during encoding and ProRAW decoder version validation
  on macOS and iOS.

Version `0.9.3`, build `18`. See the
[release notes](docs/releases/v0.9/v0.9.3.md) for compatibility and coverage.

## [0.9.2] - 2026-10-31

### Added

- Android and Windows phone gain-map HDR photo import, independent HDR/SDR edits,
  basic adjustments, monitoring, presets, synchronization and HDR JPEG export.
- Normal X3F rendering for supported Sigma DP1S, Merrill and Quattro files on
  all four clients, with legacy rendering retained for existing edits.
- Windows AI GPU selection and local diagnostic export.

### Changed

- Apply presets directly to the current photo; inspect the actual fields and
  values affected by adjustment transfers.
- Automatic target checks and per-photo frozen settings simplify collection
  export to one final start action after output selection.
- More space for photos and tools, plus look categories, name search, Recent
  and a separate import action across clients.
- Windows display-sRGB CUBE looks can use Direct3D 11; Merrill rendering
  parallelizes expensive processing stages.

### Fixed

- Windows display-sRGB CUBE CPU fallback/Force rejection and automatic AI adapter
  selection; reused AI sessions retain runtime identity in diagnostics.
- Android HDR batch cancellation, interrupted-draft recovery, mixed target
  modes and large intermediate-array memory use during HDR export.
- Stale preset success status after undo and outdated batch/import results.
- Mac delayed look imports applying to another photo and stale Recent entries.
- Incompatible lens correction when Mac/iOS X3F edits switch to normal mode.

Version `0.9.2`, build `17`. See the
[release notes](docs/releases/v0.9/v0.9.2.md) for scope and compatibility limits.

## [0.9.1] - 2026-10-29

### Added

- Phone HDR gain-map photo import, basic editing, HDR/SDR preview, histogram,
  false color and gain-map JPEG export on macOS 15+ and iOS/iPadOS 18+.
- Explicit CUBE/VLT color contracts and a user-confirmed compatibility setup
  with preview for supported LUTs missing color information or source evidence.

### Changed

- Master recipe version 4 incorporates tone endpoints, vibrance, curves and
  color grading, with consistent strength, transfer, preset and export behavior.
  Existing edits retain their saved recipe behavior until deliberately reapplied.
- Compact editor navigation, adaptive mobile panels, stable slider/ruler sizing
  and precise crop position/size controls with aspect-ratio locking.

### Fixed

- Windows AI model loading from Unicode paths.
- Obsolete Android previews, literal percentage formatting, LUT percentage
  lookup and Apple localization coverage.
- HDR source previews in LUT compatibility setup and iOS status dismissal.

Version `0.9.1`, build `16`. See the
[release notes](docs/releases/v0.9/v0.9.1.md) for scope and compatibility limits.

## [0.9.0] - 2026-10-28

### Added

- A reorganized editor on macOS, iOS, Android and Windows: six adjustment
  groups with change markers and per-group reset, single-line numeric inputs,
  side-by-side and split comparison, and press-and-hold to view the photo
  before adjustments. iOS and Android add a tap for a clean photo preview;
  Android adds and iOS upgrades to a 256-bin RGB histogram.
- Copy adjustments and paste selected items to other photos, with session
  undo and redo.
- Named user presets, separate from built-in looks and imported LUT/DCP
  profiles.
- Black point, white point and vibrance; shadow/midtone/highlight color
  grading; a multi-point tone curve that keeps the previous S-curve control;
  clarity and dehaze in both directions. Agent recipes and exports support the
  new adjustments. Clarity and dehaze previews refresh immediately; the
  fit-to-window view approximates them at screen size, while 100% view and
  export use the full image.
- Pick a color on the photo to adjust the matching HSL range directly.
- Photo collections: sync adjustments across photos, fine-tune one photo, and
  export each photo with its own frozen settings after confirmation.
- A local MCP server in `tools/mcp` exposing five tools over the existing Agent
  CLI on macOS and Windows.
- Desktop AI denoising and automatic updates, described below.

### Changed

- New edits use processing version 2: VNG demosaic for ordinary Bayer RAW
  files and an updated denoiser. Existing edits keep processing version 1 and
  their 0.8.2 rendering apart from the HSL change below; ordinary edits and
  resets do not upgrade them. macOS and Windows offer a processing-version
  choice.
- Active HSL adjustments preserve out-of-range color detail after contrast and
  saturation instead of clamping it away. Existing edits can render visibly
  differently; there is no switch to restore the old HSL behavior.
- HSL target adjustment stays active when the adjustment panel is collapsed.
  The canvas shows the selected axis and an exit control.
- This release does not support downgrading. Android 0.8.2 cannot read the new
  edit library. Saving photos after reverting macOS, iOS or Windows discards
  the newly added adjustment fields and processing-version markers.
- Windows allows one running RawLab instance. Opening another file through
  Open With or launching another instance asks the user to quit other RawLab
  instances, then exits the new process.

### Desktop AI denoising and updates

- Apple Silicon macOS and Windows release packages include DualDn models and
  their inference runtimes. AI denoising requires a full-resolution first calculation; cached
  results are reused for subsequent exposure and look changes. The model and
  runtime files increase download size. Per-architecture package sizes and
  measured first-run time and memory requirements belong to the final release
  acceptance record.
- AI denoising requires a GPU backend: native Core ML on Apple Silicon with
  macOS 14 or later, or hardware DirectML/D3D12 on Windows x64. AI CPU mode is
  unsupported and Auto does not retry neural inference on CPU. Ordinary photo
  processing and the deterministic ISP may still use CPU. iOS and Android do
  not include AI denoising in this release. Intel Mac packages do not include AI
  denoising, its models or its runtime.
- DualDn weights and converted models remain under CC BY-NC 4.0, and the
  Restormer generic RGB model keeps its upstream Academic Public License. Both
  are limited to noncommercial use, ship with upstream attribution and
  conversion notices, and are not relicensed under RawLab's GPL.
- This is the first release intended to include automatic desktop updates.
  Upgrading from 0.8.2 requires one manual installation. Windows automatic
  updates require the current-user Setup installation; ZIP packages use manual
  downloads. The Mac app must be in a location writable by the current user.
  Update packages are downloaded from GitHub Releases.
- The default distribution uses a fixed self-signed Mac code-signing
  certificate plus Sparkle EdDSA signatures, and a signed Windows release
  manifest binding the package size and SHA-256. It does not use Apple
  notarization or Windows Authenticode. First installation may require
  **System Settings → Privacy & Security → Open Anyway** on macOS, or
  **More info → Run anyway** in Windows SmartScreen.
- The move from 0.8.2 changes the Mac signing identity and may require granting
  folder access again. Permission retention across subsequent updates,
  Gatekeeper/App Management prompts and signed seed-to-update installation
  still require release acceptance with the actual signing identities.

### Fixed

- Large-image processing and export on Android and iOS. JPEG/PNG input accepts
  up to 128 million pixels, and iOS no longer runs out of memory on the tested
  61 MP and 100 MP RAW files. Output keeps full resolution while temporary
  processing memory stays bounded.

Version `0.9.0`, build `15`. See the
[release notes](docs/releases/v0.9/v0.9.0.md) and
[Chinese update announcement](docs/releases/v0.9/v0.9.0-xiaohongshu.md).

## [0.8.2] - 2026-10-20

### Added

- Direct import of supported DCP color profiles on macOS, iOS, Android and
  Windows, without a separate conversion tool.
- Nikon HE/HE* NEF decoding, Sony ARW6 / Compressed RAW 2 decoding, Sigma X3F
  input and JPEG-compressed DNG decoding. Camera recognition also includes
  Sony A7 V/A1 II, Canon R50 V and PowerShot V1.

### Changed

- Faster CPU look processing and geometry rendering, with viewport-sized
  interactive geometry previews and full-resolution final exports.
- Speed up iOS ordinary-image preview initialization and reuse decoded pixels
  for single-image JPEG/DNG exports, reducing repeated decoding and peak memory.

### Fixed

- Windows accepts valid JPEGs carrying both ICC and EXIF color metadata and
  displays correct colors in scaled first previews. White-balance rounding
  now matches the other clients.
- iOS imported-file lifetime across asynchronous import, editing, cancellation
  and frozen batch exports.
- Correct the embedded iOS statistics framework's minimum-system metadata
  during packaging, without modifying the vendor binary or shared SDK cache.
- Android batch progress, restart recovery and checkpoint-failure handling,
  with incremental journal updates for larger jobs.
- Remaining interface wording, translations, error messages and accessibility
  labels.

Version `0.8.2`, build `14`. See the
[release notes](docs/releases/v0.8/v0.8.2.md) and
[Chinese update announcement](docs/releases/v0.8/v0.8.2-xiaohongshu.md).

## [0.8.1] - 2026-10-18

### Changed

- Usage statistics are on by default on all four clients. Release builds
  include the Alibaba Cloud RUM SDK and report feature-use counts to the
  production environment, stored in mainland China. A random installation ID
  counts active devices and is deleted when statistics are turned off. No
  photos, previews, file names, paths, EXIF or AI content are recorded; the
  vendor SDK may collect device, system, network/IP, region and session data.
- Android no longer requests phone-state, network-state or installed-app
  visibility permissions.
- Every client's catalogs are generated from one shared copy source with
  macOS as the reference; iOS, Windows and Android follow Mac's wording.

### Fixed

- Statistics and privacy text is translated into all six interface languages.
- Master recipe names written in Chinese characters follow the interface
  language on every client.
- iOS recipe tiles show the artwork without a second icon, the recipe panel no
  longer repeats the recipe name, and the settings menu has a VoiceOver name.
- Android shows recipe artwork and no longer falls back to Chinese text when a
  screen is created before the app finishes starting.
- Windows photo-effect controls use complete translation entries.
- Counts no longer read as plural for a single photo; batch summaries use the
  editor's setting names and show disabled switches as Off.
- Interface details on macOS, iOS and Windows: toggle states, truncated or
  mid-word-broken labels, duplicated values and reset buttons, menu placement,
  distinct icons, and system menus in the chosen language.
- Translation fixes in German, French, Spanish and Japanese, and one name
  ("Look") for imported looks.
- Android interface details: changed-value marker position, menu alignment,
  distinct icons and reset buttons.

Version `0.8.1`, build `13`. See [release notes](docs/releases/v0.8/v0.8.1.md) and
[source rebuild instructions](docs/releases/v0.8/v0.8.1-source.md). The shared
processing core is unchanged from 0.8.0.

## [0.8.0] - 2026-10-17

### Added

- Complete desktop Agent/CLI JSON editing, capability and image information,
  preview and FINAL export through the existing processing core.
- Crop, rotate, straighten, flip and perspective correction with shared
  preview/export geometry, committed drafts and frozen batch settings.
- Ordinary JPEG/PNG input on all clients, TIFF on Apple/Windows and HEIF on
  Apple, including native-size exports and mixed RAW/image batches.
- Twenty-nine additional creative looks and consistent artwork, including the
  independently authored Ektar look. Third-party attribution and UNCONFIRMED
  redistribution records remain intact under the owner's release decision.
- A six-check hosted CI workflow, including native macOS arm64 and Intel
  app/parity builds. Exact candidate run results are recorded separately.

### Changed

- Open photos with a single preview; before/after comparison is explicitly enabled.
- Combine temperature/tint under White Balance and simplify collapsed vignette controls.
- Target macOS 14 on both Apple Silicon and Intel, with architecture/minimum-OS
  isolated dependency builds and runtime-available ImageIO checks.
- Keep optional usage statistics SDK-free in default distribution builds.

### Fixed

- Preserve master-recipe tint while clearing dormant camera-only settings in
  raster-source to RAW-target batches on every client.
- Reject profiled non-RGB Apple images and malformed Android PNG color/end
  metadata while accepting legal SDR cICP and structured RGB ICC profiles.
- Complete native iPhone/iPad Files import/cancellation/busy/draft regression
  coverage and restore renderer-independent Windows batch-model compilation.

Version `0.8.0`, build `12`. See [release notes](docs/releases/v0.8/v0.8.0.md),
[source rebuild instructions](docs/releases/v0.8/v0.8.0-source.md) and
release acceptance (`docs/archive/releases/v0.8/preparation.md` in git history `079a60a7b`). AI denoise/upscaling,
HDR export, video generation and mobile Agent/MCP are not part of this release.

## [0.7.0] - 2026-10-14

### Added

- JPEG XL-compressed DNG decoding through the pinned Adobe DNG SDK.
- Rendered float32 DNG export alongside JPEG and 16-bit PNG, retaining
  independent FINAL rendering and frozen batch settings.
- English, Simplified Chinese, German, French, Japanese and Spanish on all
  four clients, including Lens and DNG controls and dynamic states.
- Lensfun profile-based lens correction, manual profile selection and
  auto-crop with persistent per-photo and batch settings.

### Changed

- Use viewport-sized previews and reusable denoise analysis while keeping
  Lens/profile/crop/database and exposure-baseline cache identities isolated.
- Reduce the measured Android denoise memory working set without changing
  the controlled experiment's 1,800,000,000-byte budget or export assertions.
- Integrate shared SDK/JXL, TIFF and Lensfun dependencies and their notices,
  and document one-owner shared-file and validation-resource coordination.

### Fixed

- Avoid overlapping full-resolution Sony CPU buffers during denoise, preserving
  byte-identical JPEG/PNG/DNG exports and existing memory/quality thresholds.
- Replay pending iOS viewport/settings changes after rendered-DNG export
  success and failure, using a reproduced RED/GREEN regression.
- Remove non-system absolute runtime search paths from Mac package copies,
  ensuring actual processing dependencies load from the signed bundle.

Version `0.7.0`, build `11`. Available release packages include signed Android,
ad-hoc signed macOS15 arm64 and Windows x64; iOS distribution signing is absent.
See [release notes](docs/releases/v0.7/v0.7.0.md),
release verification (`docs/archive/releases/v0.7/0.7.0-release.md` in git history `079a60a7b`) and
[corresponding-source instructions](docs/releases/v0.7/v0.7.0-source.md).

## [0.6.0] - 2026-10-12

### Added

- Fourteen master recipes on macOS, iOS, Android and Windows, with shared
  calibrated parameters, style artwork and editable HSL presets.
- An eight-channel HSL mixer, one-shot automatic exposure and selectable RAW
  exposure baselines on all four clients. New RAW edits default to matching the
  embedded camera preview; saved exposure modes remain unchanged.
- iPad support with window-size-driven portrait and landscape editor layouts.

### Changed

- Applying a recipe replaces exposure, shadows, highlights, contrast,
  saturation, tint and all 24 HSL values. Strength scales the current values
  and LUT together from 0 to 200%; other adjustments remain independent.
- Refine all fourteen creative LUTs using reference-assisted, style-preserving
  calibration, with additional constrained HSL refinements where accepted.
- Present recipe artwork above its name and secondary description, without an
  outer frame. Mobile film/recipe lists use direct dragging; desktop overflow
  lists provide left/right buttons that disappear when all items fit.
- Preserve recipe identity, manual edits and strength in edit memory and frozen
  batch jobs; resolve camera-relative recipe tint separately for each target RAW.

### Fixed

- Fade hue-dependent HSL lightness offsets near gray consistently on CPU,
  Metal, GLES and D3D11, preventing tiny color differences from becoming
  brightness speckles under strong HSL settings.

- Align iOS highlight direction, percentage ranges, sharpening maximum and
  slider steps with macOS while retaining old native stored values.
- Keep existing macOS recipe records and frozen jobs compatible with their
  independently saved HSL until a recipe is explicitly reapplied.
- Invalidate macOS RAW/WB caches when a file is replaced at the same path with
  unchanged size and modification time.

Version `0.6.0`, build `10`, with all clients rebuilt from the release source.

See the [v0.6.0 release notes](docs/releases/v0.6/v0.6.0.md),
[source rebuild instructions](docs/releases/v0.6/v0.6.0-source.md),
release verification (`docs/archive/releases/v0.6/0.6.0.md` in git history `079a60a7b`),
[Chinese update notes](docs/releases/v0.6/master-recipes-update.md),
cross-platform verification (`docs/archive/recipes/cross-platform-master-recipes-20261011.md` in git history `079a60a7b`)
and recipe HSL calibration (`docs/archive/recipes/master-recipes-hsl-20261011.md` in git history `079a60a7b`).

## [0.5.1] - 2026-10-10

### Added

- Matching vignette and deterministic grain controls on iOS, Android and Windows,
  using the same eight parameters, defaults and render order as macOS.
- GLES 3.1 and D3D11 compute kernels for wavelet and display-chroma filtering,
  alongside the existing Metal implementation. Auto retains CPU fallback;
  Force requires actual native-backend execution and reports failures.
- Full effects state in edit memory, batch snapshots, preview invalidation,
  reset and final export. Older saved records default to effects off.
- Repository Gitflow guidance: feature PRs target `development`; versioned
  release branches merge to `main` and back to `development`.

### Fixed

- Reflow Windows effects controls at narrow editor widths so all vignette labels
  fit, with scrolling for the remaining adjustment rows.
- Preserve the previous EGL context and correctly order GLES filter teardown.

See [v0.5.1 release notes](docs/releases/v0.5/v0.5.1.md),
release verification (`docs/archive/releases/v0.5/0.5.1.md` in git history `079a60a7b`) and
[the cross-platform implementation evidence](https://github.com/dancancer/RawLab/blob/a38ac6065f747cc43ddbee1c8df232c049b288d2/docs/archive/verification/verification-cross-platform-effects-gpu-denoise-2026-10-10.md).

## [0.5.0] - 2026-10-10

### Added

- Linear-light wavelet denoising on all four clients, with luma, chroma and
  coarse-chroma controls and Detail/Clean presets.
- Per-photo local edit memory and resumable batch RAW export. Jobs freeze
  settings and looks, preserve originals, and support cancellation and retries.
- Photo information overlays and original-size or custom long-edge export
  controls on all four clients.
- Desktop file-tree actions to reveal files or apply current settings to
  confirmed photos or a folder's immediate RAW children.
- macOS vignette and grain controls, plus Metal acceleration for photo effects,
  wavelet filtering and display-chroma guided filtering.

### Changed

- Publish the current `development` feature set with version `0.5.0`, build `8`.
- Separate the introductory English README from its linked Chinese translation
  in `docs/README.zh-CN.md`; move installation notes and release history out.
- Distribute original project code under `GPL-3.0-only`, retain third-party and
  historical copyright notices, and include the license with client packages.
- Rebuild Windows, both macOS architectures, Android and iOS from the release
  source rather than reuse previous installers or native libraries.

See [v0.5.0 release notes](docs/releases/v0.5/v0.5.0.md) and
release verification (`docs/archive/releases/v0.5/0.5.0.md` in git history `079a60a7b`).

## v0.4.1 更新 / What's New

- 修复 Panasonic S5 II 等 encoding 8 RW2 解码、Canon R6 III 偏色、Sony a7R VI 超大内嵌预览、OM-1 白平衡切换、X-Trans 并行显影不一致和 Hasselblad X2D II 裁切，并补充精确机型色彩矩阵。
  Fixes encoding 8 RW2 decoding, R6 III metadata/color, oversized a7R VI previews, OM-1 white-balance matrix switching, X-Trans parallel demosaic consistency and X2D II active crop, with additional exact-model matrices.
- Mac 的 26 款公开样片中 24 款通过修复后验证；Nikon Z6III / Z50II 的 HE* 样片仍不支持，现明确拒绝而不输出坏图。样片结果不代表所有拍摄模式均已验证。
  Of 26 public camera samples tested on Mac, 24 pass. Nikon Z6III/Z50II HE* samples remain unsupported and are explicitly rejected. These results do not certify every shooting mode.
- Windows 新增 Mac 发起的远程编译入口；iOS 新增可复现的三架构 XCFramework 构建。移动设备峰值内存及 Windows 真显卡验证的边界见发布说明。
  Adds remote Windows builds from Mac and reproducible three-architecture iOS frameworks. See release notes for mobile memory and Windows hardware-GPU validation limits.

详见 [v0.4.1 发布说明](docs/releases/v0.4/v0.4.1.md)和逐机型兼容性记录 (`docs/archive/compatibility/raw-2026-10-09.md` in git history `079a60a7b`)。

See the [v0.4.1 release notes](docs/releases/v0.4/v0.4.1.md) and camera compatibility report (`docs/archive/compatibility/raw-2026-10-09.md` in git history `079a60a7b`).

## v0.4.0 更新 / Previous Features

- 构建 6 增加三端“关于”、作者主页和自动/手动更新检测，并沿用原下载链接覆盖安装包。
  Build 6 adds About, author links and automatic/manual update checks on Mac, Windows and Android, replacing installers at the existing download URLs.
- Windows 加快选片首帧、重复原尺寸缩放和平移绘制，保留精确显影后才能导出的约束。
  Windows speeds up first previews, repeated full-resolution zoom and panning while requiring exact rendering before export.
- Mac 和 Android 增加持久化自定义外观库，支持批量导入 CUBE/RLOOK、重命名和删除；失败逐文件汇总，成功项保留。Windows 支持多选导入，仍使用本次会话的外部文件引用。
  Mac and Android add persistent custom-look libraries with batch CUBE/RLOOK import, rename/delete and per-file failure reports. Windows supports multiple selection while retaining session-only external file references.
- 支持声明正确色彩约定的 Fuji F-Log/F-Log2/F-Log2C CUBE，包括技术 Log 输出；共享核心为 Metal、GLES 和 Direct3D 11 提供对应 GPU 路径，Auto 在后端失败时回退 CPU。
  Fuji F-Log/F-Log2/F-Log2C CUBEs with valid color contracts, including technical Log outputs, have shared-core GPU paths for Metal, GLES and Direct3D 11, with Auto fallback on backend failure.

详见 [v0.4.0 发布说明](docs/releases/v0.4/v0.4.0.md)。可导入外观不等于完整复刻原厂或 Adobe 显影。

See the [v0.4.0 release notes](docs/releases/v0.4/v0.4.0.md). Import support does not certify identical manufacturer or Adobe rendering.

## v0.3.0 更新 / Previous Features

- Android 相册可切换方形缩略图和原始比例，支持每行 1-6 张，保留视图选择和浏览位置。
  Android albums offer square/original-ratio thumbnails, 1-6 columns, and retained view choices and browsing position.
- 新增桌面 LUT 准备工具，要求显式声明色彩约定；DCP 可编译为 `.rlook`，由共享核心直接计算矩阵、HSV 表和曲线，Mac 支持原生 Metal 加速。
  The desktop LUT preparer uses explicit color contracts. Supported DCPs compile to `.rlook` for direct matrix/HSV/tone evaluation, with native Metal acceleration on Mac.
- v0.3.0 的 Mac 自定义外观导入支持 `.cube` 和 `.rlook`；该版本不包含移动端自定义外观导入、完整 Lightroom 渲染或全部 DCP 阶段。
  In v0.3.0, Mac imports `.cube` and `.rlook`; that release does not include mobile custom-look import, full Lightroom rendering or complete DCP-stage coverage.

详见 [v0.3.0 发布说明](docs/releases/v0.3/v0.3.0.md)和 LUT 准备工具文档 (`lutools/docs/lut-preparation.md` in git history `079a60a7b`)。

## [0.2.1]

- Fix macOS file-browser scroll jumps in large folders.
- Restore Android album filters and scroll positions after editing, refresh,
  backgrounding and Activity recreation.
- Rebuild macOS and Android as `0.2.1` / build `3`; Windows and iOS remain on v0.2.

See [v0.2.1 release notes](docs/releases/v0.2/v0.2.1.md).

## v0.2 更新 / Previous Features

- 四个平台的胶片强度范围统一为 **0–200%**，默认及重置仍为 **100%**。
  All four editors support **0–200%** film strength, with **100%** as the default and reset value.
- 应用导出保留可读取的相机、镜头、拍摄时间、快门、光圈、ISO 和 GPS 等 EXIF，更新成片方向和尺寸，不改写原始照片。Mac / Windows / Android 支持 JPEG 和 16-bit PNG；iOS 导出 JPEG。
  App exports retain readable capture EXIF, including camera, lens, date, exposure, ISO and GPS, while updating output orientation and dimensions without modifying originals. Mac / Windows / Android support JPEG and 16-bit PNG; iOS exports JPEG.
- Mac 增加 macOS 15 的 arm64 / x86_64 包；iOS 更新编辑界面和内置 LUT；共享 LUT 校验允许自定义效果名称，仍要求兼容的输入和输出声明。
  Adds macOS 15 arm64 / x86_64 packages, an updated iOS editor and LUT set, and custom display-look names in shared LUT validation while retaining compatible input/output requirements.

Windows 默认使用 Direct3D 11，Mac 使用 Metal，Android 使用 GLES；支持自动回退 CPU。RAW 解码与文件编码仍在 CPU，不代表全流程 GPU 显影。

Windows uses Direct3D 11, Mac uses Metal, and Android uses GLES, with automatic CPU fallback. RAW decoding and file encoding remain on the CPU; this is not an all-GPU pipeline.

## [0.1]

- Initial macOS editor with RAW development, built-in film LUTs, neutral/film
  comparison, Metal processing and full-resolution JPEG/16-bit PNG export.
- Initial [Android release](docs/releases/v0.1/android-v0.1.0.md) and
  [Windows release](https://github.com/dancancer/RawLab/releases/tag/windows-v0.1.0).

See [macOS v0.1 release notes](docs/releases/v0.1/v0.1.md).

[0.6.0]: https://github.com/dancancer/RawLab/releases/tag/v0.6.0
[0.5.0]: https://github.com/dancancer/RawLab/releases/tag/v0.5.0
[0.2.1]: https://github.com/dancancer/RawLab/releases/tag/v0.2.1
[0.1]: https://github.com/dancancer/RawLab/releases/tag/v0.1
