# Product

<!-- impeccable:product-schema 1 -->

## Platform

adaptive

## Stack

Shared C++17/LibRaw processing core (`lutools`) with native SwiftUI/AppKit macOS, SwiftUI iOS, Kotlin/Compose Android, and C#/WPF Windows clients.

## Users

Sighted photography enthusiasts editing their own camera RAW and supported raster/HDR photos on macOS, Windows, iPhone/iPad, and Android—developing photos, tuning film looks, reusing adjustments, and exporting finished deliverables while preserving originals.

Developers and automation users also invoke the shared core CLI (`sony2fuji`) and MCP/IPC interfaces (`rawlab_mcp`, `agent-ipc-v1`) to reproduce edits and inspect renders. Technical LUT inspection is a supporting workflow, not the primary product purpose.

## Product Purpose

RawLab is a local, offline RAW and photo editor across four native clients, delivering cross-camera film looks, reproducible non-destructive edits, and consistent export semantics.

Success means reaching an intended edit, comparing against neutral rendering, resuming saved work, reusing selected adjustments, and exporting bit-consistent results—while originals stay untouched and unsupported or failed operations report clearly.

## Positioning

Film looks provide camera-agnostic starting points. Built-in looks (24 clean-room), master recipes (13 selectable parametric; retired legacy recipes remain readable on existing edits), imported LUTs/profiles, and user presets serve distinct roles and keep separate identities.

Native interfaces adapt to each OS while sharing parameter meaning and rendering semantics across GUI, CLI, MCP, and batch export—without forcing identical layouts or assuming every device supports every hardware feature.

## Operating Context

1. Open local photos via platform pickers, Open With / Share / drag-and-drop, or wireless Sony camera import and tethered shooting (Android supported, iOS preview). New photos start neutral; reopened photos restore saved state.
2. Inspect at Fit, desktop 1:1 actual pixels, or mobile 1:1 viewport ROI tiling; choose a look or recipe; adjust tone, color, detail, optics, local masks/spot heal, and geometry; compare before/after or pinned references.
3. Reuse adjustments via selective copy/paste, Quick/My Presets, or batch sync, keeping per-photo edit memory distinct from reusable presets and imported looks.
4. Export single photos or frozen batch jobs (uniform or per-target) with recovery and per-item failure reporting; ongoing edits never mutate already-started batch tasks.

Desktop clients separate Edit, Select, and Preview modes; mobile clients use dedicated per-tool workspaces with local drafts. RawLab is a local editor, not a general cloud library or DAM catalog.

## Capabilities and Constraints

- **Shared SDR RAW & Photo Development**: New edits default to **processing version 5** (`rawlab/5/standard`, `ProcessingVersion::BasicV5`: basic sliders that follow Lightroom at the same number, on top of the v4 RAW front end with striped dual AAHD+VNG Bayer demosaic, `raw_detail` front-end sharpening, `OkLCh_LMSReg` hue-preserving gamut compression, and scene-linear [DCP Camera Input Profiles](lutools/docs/camera-input-profile.md)); v1–v4 stay bit-exact (`edits.db` `schema_version = 2` with Named Edit Snapshots; SDR edit JSON reaches schema `29`, covering `v25` DCP `input_profile`, `v26` Analog negative scan, `v27` Capture Sharpening v2, `v28` image masks, and `v29` `preview_display` exposure baseline). Controls span exposure (±5 EV SDR / ±4 EV HDR), Tone Curve v2 (RGB/channel/Luminosity/4-band parametric with free `X/Y` endpoints and canvas targeting), 8-range HSL with photo sampling, Color Grading v2, Camera Calibration, Point Color (up to 8 swatches), Selective Color (9 CMYK bands), Classic 8-channel B&W mixer, WB eyedropper & SDR raster relative WB, `RGB + HSB` sampling (4 geometry-tracked anchors, 5 inspection overlays), view-only RAW Focus Point overlay, one-way read-only `.xmp` preset & Enhanced Profile import, Reference Split View (snapshot/folder/external reference with dual histograms), Mask Stack v1 (16 layers × 16 sub-components, SDR-only), Spot Heal / Clone v1 (128 items, SDR-only), Texture, Clarity, Dehaze, Luminance USM v2, Defringe, Halation, Bloom, Negative Asymmetric Grain (`135`/`120`), Geometry, Lens Correction (all clients for RAW; iOS/Android also support raster), 24 bundled looks, and 13 selectable master recipes (format `6` keeps the user's five base sliders and offers **Apply from Original**; retired CineStill 800T remains readable on existing edits). Boundaries: [color contract](lutools/docs/color-contract.md) and [documentation index](docs/README.md).
- **HDR Editing & Export**: Available across macOS 15+, iOS 18+, Android API 34+ (with SDR fallback), and Windows FP16 scRGB (with SDR fallback) for gain-map HDR JPEG/HEIF, Camera RAW HDR v4, and Apple ProRAW (Core Image on Apple; Adobe DNG SDK on Android/Windows). Includes ±4 EV exposure, luminance/RGB curves (−8…+8 EV), relative WB, HSL, 3-zone grading, clarity/dehaze/vignette/grain/sharpening, image-level HDR denoise, geometry, HDR peak limit (`0…6 EV`), SDR base controls, HDR CUBE LUTs / HDR Silver / HDR Silver Master, and GPU AI denoise for compatible Bayer RAW HDR on Apple Silicon macOS and Windows. Exports gain-map HDR JPEG (all clients), HDR HEIF (supported macOS/iOS), and SDR outputs. Historical HDR scope specs live in `docs/design/hdr-photos/` (`079a60a7b`).
- **Format & Export Ceilings**: Wide-gamut SDR export (`sRGB`, `Display P3`, `Adobe RGB (1998)`, `ProPhoto RGB`) with ICC embedding across JPEG (8-bit dithered), 16-bit lossless PNG, and 16-bit lossless compressed TIFF (`Deflate`/`LZW`, `< 4 GiB` guard), plus 16-bit linear rendered DNG with embedded sRGB preview, post-resize Output Sharpening, SDR HEIF (Windows / Android 9+), Normal vs. Legacy X3F ([X3F scope](lutools/docs/x3f-rendering.md), including DP1S full SPP highlight range), full-sensor Sony cropped-aspect RAW, and overflow-checked processing up to ~2.1 GP (memory permitting).
- **Sony Wireless Camera Import & Tethering**: Officially supported on Android (verified on Sony α7C II fw 2.00 and ZV-E10 profile, model-agnostic capability probing); preview on iOS (untested on camera hardware); omitted on desktop GUIs. Read-only access with manual selection, resumable/deduplicated dual-slot import (RAW/JPEG/resize), and foreground live-view tethering (shutter, parameters, tap-to-focus, focus area, lock frames).
- **Read-Only Originals, Migration & Quarantine**: Source photos are never modified. Eligible pre-v3 SDR non-recipe edits auto-migrate to v3 via full-source render validation with atomic preservation and persistent rollback (`lutools/docs/processing-migration.md` in `079a60a7b`). Corrupt edits, presets, looks, or batch journals are quarantined individually. Batch records retain up to 30 days / 100 jobs; tether records 90 days; camera originals and Android private copies require manual cleanup in Settings.
- **Browsers, Previews & Fallback Semantics**: Browsers render saved edits into thumbnails with a pencil badge; iOS/Android add `All / Edited / Unedited` filters (iOS Recently Opened keeps up to 100 photos / ~2 GiB). Preview and export share processing semantics, though reduced previews do not prove full-resolution quality. GPU `Auto` keeps CPU fallback; `Force` fails cleanly. Desktop AI Denoise v2 (`Fast` Ansel + `Quality` DualDn RAW + NAFNet, on-demand `~124 MB` Mac / `~249 MB` Windows) runs strictly on hardware GPU (Core ML / DirectML) with no CPU neural fallback.
- **Contracts & Telemetry**: Declared LUT assumptions follow [LUT color contract](docs/reference/formats/lut-color-contract-v1.md). Local processing is separate from opt-out [RUM usage statistics](docs/reference/rum-analytics.md) and opt-in redacted diagnostic logs, which exclude photo content, previews, paths, and EXIF. Export strips GPS and camera/lens serial/owner tags by default with opt-in toggles across all four clients. Refer to [0.20.0 release notes](docs/releases/v0.20/v0.20.0.md) and, on Windows, [0.20.1 release notes](docs/releases/v0.20/v0.20.1.md) before claiming platform/device acceptance.

## Brand Commitments

**RawLab** is an independent project, not an official Fujifilm product. Film looks do not guarantee equality with Fujifilm in-camera JPEGs or cross-camera calibration. Bundled looks, artwork, AI models, and third-party components retain their attribution and license limits in [licensing](docs/reference/licensing.md).

## Evidence on Hand

- [Product overview](README.md), [release records](docs/releases/), and [documentation index](docs/README.md).
- Externalized asset packs ([`Shared/assets-manifest.json`](Shared/assets-manifest.json), materialized to `.cache/shared/assets/` via `python3 scripts/assets/prepare.py --group all`) and [synthetic regression fixtures](lutools/tests/fixtures/), including JXL DNGs (fixtures do not imply camera-wide calibration).
- [Bundled looks](Shared/BundledLooks/), [master recipes](Shared/master-recipes.json), and [LUT source audit](docs/luts/README.md). Historical design prototypes (`docs/design/README.md` at `079a60a7b`) remain distinct from verified implementation.

## Product Principles

- Keep the photograph central; controls serve image inspection and adjustment.
- Share processing and parameter meaning across clients while honoring native ergonomics.
- Never alter originals; report saved, pending, failed, and unsupported states honestly.
- Ensure reproducible edits across save, reuse, and export with explicit compatibility boundaries.
- Separate numerical parity, hardware verification, and subjective aesthetic preference.

## Accessibility & Inclusion

RawLab targets **sighted photographers** at standard OS text sizes. Low-vision / screen-reader-first flows (extreme Dynamic Type reflow, VoiceOver/TalkBack/UIA-first layouts, high-contrast layout overrides) are out of active design and review scope, even where legacy hooks exist in code.

Within this scope, UIs maintain legible standard typography with monospaced/tabular numerals, non-color indicators alongside tint, comfortable touch/pointer targets, direct numeric entry, desktop shortcuts, and reduced-motion restraint where practical. UI text is localized across six languages (`zh-Hans`, `en`, `de`, `fr`, `ja`, `es`) via [shared localization sources](Shared/strings/README.md).
