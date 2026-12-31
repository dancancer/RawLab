<p align="center">
  <img src="RawLabMac/Resources/AppIcon.png" width="128" height="128" alt="RawLab app icon">
</p>

<h1 align="center">RawLab</h1>

<p align="center">
  <strong>Any camera. Any look. Anywhere.</strong><br>
  Open-source native darkroom for camera RAW, Sigma X3F &amp; HDR photos — film simulation, optics, DCP profiles, local masks, Spot Heal, wide-gamut 16-bit export, GPU AI denoise, Sony Wi-Fi tethering &amp; MCP.<br>
  One shared C++17 GPU engine (Metal · Direct3D 11 · OpenGL ES 3.1) across macOS, Windows, iPhone, iPad &amp; Android.
</p>

<p align="center">
  <a href="https://github.com/dancancer/RawLab/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/dancancer/RawLab?label=release&color=f5c518"></a>
  <a href="LICENSE"><img alt="License: GPL-3.0-only" src="https://img.shields.io/badge/license-GPL--3.0--only-00b8d4"></a>
  <img alt="Platforms" src="https://img.shields.io/badge/platforms-macOS%20%7C%20Windows%20%7C%20iOS%20%7C%20Android-555">
  <a href="https://github.com/dancancer/RawLab/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/dancancer/RawLab/actions/workflows/ci.yml/badge.svg?branch=development"></a>
  <a href="https://github.com/dancancer/RawLab/stargazers"><img alt="GitHub stars" src="https://img.shields.io/github/stars/dancancer/RawLab?style=flat"></a>
</p>

<p align="center">
  <a href="https://raw-lab.io"><b>Website</b></a> ·
  <a href="https://raw-lab.io/blog/rawlab-0-18/"><b>0.18 Deep Dive</b></a> ·
  <a href="https://github.com/dancancer/RawLab/releases/latest"><b>Download</b></a> ·
  <a href="docs/guides/user-manual.md">User Manual</a> ·
  <a href="docs/releases/v0.20/v0.20.0.md">What's new in 0.20.0</a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="docs/README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <img src="docs/images/readme/hero-mac-en.jpg" width="900" alt="RawLab for Mac: Edit workspace with file browser, photo canvas and adjustment inspector">
</p>

## Why RawLab

- **Four native clients, one bit-consistent C++17 core.** SwiftUI/AppKit (macOS), WPF (Windows), SwiftUI (iOS/iPadOS), and Jetpack Compose (Android) share Metal, Direct3D 11, and OpenGL ES 3.1 compute backends with automatic CPU fallback.
- **RAW Processing v5, HDR & wide-gamut color science.** Develops Bayer/X-Trans RAW, Sigma Foveon X3F, Apple ProRAW, gain-map HDR, and 16-bit PNG/TIFF with Processing v5 (`rawlab/5/standard`, basic sliders that follow Lightroom at the same number), scene-linear DCP input profiles, Tone Curve v2, Color Grading v2, and ICC-embedded `sRGB` / `Display P3` / `Adobe RGB (1998)` / `ProPhoto RGB` export.
- **Transparent film aesthetics + RawLab Analog.** Ships **24 clean-room bundled looks** (`GPL-3.0-only`), **13 selectable v6 white-box master recipes** (`0–200%` strength, keeping your exposure, white balance, highlights, and shadows while retired CineStill 800T edits stay unchanged), **RawLab Analog** (`lutools/src/analog/`, `20` stocks, `10` print papers, `22` optical diffusion presets, and `8` Negative Scan quick presets), Halation, Bloom, Negative Asymmetric Grain (`135`/`120`), and `.cube`/`.rlook`/`.dcp`/`.xmp` import ([roadmap](docs/architecture/roadmap.md) · [data survey](docs/architecture/film-simulation-data-survey-2026-12-16.md)).
- **Local retouching, scopes, Darkroom Assistant & AI denoise.** SDR **Mask Stack v1** (up to `16 × 16` layers/components, 120 fps brush, 16 local operators) with **Select Subject** and **Select Object**, **Spot Heal / Clone v1** (`128` items), Waveform/Parade/Vectorscope Pro Scopes (macOS/Windows), desktop VLM Darkroom Assistant & local IPC takeover, linear-light wavelet NR, and desktop **AI Denoise v2** (`Fast` Ansel + `Quality` DualDn RAW + NAFNet on Apple Silicon Core ML / Windows DirectML).
- **Offline, private & automation-ready.** `GPL-3.0-only` with zero accounts or cloud uploads, read-only originals, default-stripped GPS/serial export privacy toggles, SQLite 3.54.1 WAL storage (`edits.db` v2 / `presets.db`), `sony2fuji` CLI, Edit JSON up to schema `v29`, and `rawlab_mcp` (`10` default + `8` gui-sync + `8` takeover tools).

## What's new in 0.20, 0.19 and 0.18

| Area | Highlights |
| --- | --- |
| **Processing v5, Master Recipes v6 & CLI AI Denoise** | Processing `v5` sliders closer to Lightroom, built-in DNG `GainMap` correction, display-curve preview-matched RAW brightness (`edit-json-v29`), default mild RAW chroma denoise (`Light` preset), format `6` master recipes that keep your five base sliders (plus **Apply from Original** and `13` retuned recipes), scene-aware `--auto-adjust`, and hardware GPU `--ai-denoise` in `sony2fuji`. |
| **Select Subject, Select Object & Linux beta** | On-device selection on macOS, Windows, iOS/iPadOS, Android, and Linux; image masks that can be painted, erased, and feathered (`edit-json-v28`); and the first public Linux AppImage (beta). |
| **RawLab Analog & Negative Scan** | Static `GPL-3.0-only` spectral film & optical diffusion engine on Metal/D3D11/GLES 3.1/CPU (`<= 2048 px` spatial canvas, `20` datasheet-anchored stocks with full-range monotonic highlight roll-off, `10` print profiles, `22` diffusion presets across `5` families, `8` film format grain scales), physical **Negative Scan** (`edit-json-v26`), and `8` quick presets across all four clients. |
| **Darkroom Assistant & IPC Takeover** | Built-in VLM Darkroom Assistant (local Ollama/LM Studio default + opt-in BYOK cloud), `agent-ipc-v1` JSON-RPC 2.0 desktop takeover (UDS / Named Pipe), consent modal, zero-write previews, and Stop/Undo (`user_revoked`). |
| **Pro Scopes & Export Privacy** | Single-source `lutools` Waveform, RGB Parade & Vectorscope with 4-anchor Tone Curve sync (macOS/Windows); default-stripped GPS/serial export toggles (incl. Android `0xA435`), compact Android format picker, JPEG quality (`1–100`) & size estimation. |
| **200 MP, VRAM Planner & Formats** | `200 MP` source cap, tiered GPU memory planner (`T1`/`T2` banded masks & heal, runtime OOM step-down), content-based file detection, Android 8/16-bit raster TIFF, Panasonic `DC-S1RM2` (`177 MP`) Format-8 decoding, full Sigma Classic/Merrill/Quattro X3F `normal-v1` extended-linear highlight headroom, and bounded native large-RAW metadata. |
| **Core DAG & Governance** | 8-layer unidirectional `lutools` DAG, symmetric GPU backend splits, `R-GOV-1` / `R-ROT-1/2/4` ratchets, `R-PERF-1/2` gates, and Windows `8 GB` VRAM / Android GPU release gates. |

Official `0.20.0` packages are open-source (OSS) builds bundling clean-room `Shared/AnalogAssets/`. See [0.20.0](docs/releases/v0.20/v0.20.0.md), [0.19.2](docs/releases/v0.19/v0.19.2.md), [0.19.1](docs/releases/v0.19/v0.19.1.md), [0.19.0](docs/releases/v0.19/v0.19.0.md), [0.18.5](docs/releases/v0.18/v0.18.5.md), [0.18.4](docs/releases/v0.18/v0.18.4.md), [0.18.3](docs/releases/v0.18/v0.18.3.md), [0.18.1](docs/releases/v0.18/v0.18.1.md), and [0.18.0](docs/releases/v0.18/v0.18.0.md) release notes for compatibility boundaries and validation limits.

## Screenshots

### Local Retouching, Color Science & Film Optics

<table>
  <tr>
    <td width="50%"><img src="docs/images/manual/mac-local-masks-en.jpg" alt="RawLab for Mac Local Masks: gradients, edge-aware brush and 16 local operators"></td>
    <td width="50%"><img src="docs/images/manual/mac-spot-heal-en.jpg" alt="RawLab for Mac Spot Heal and Clone with Auto texture search"></td>
  </tr>
  <tr>
    <td align="center">Local Masks: gradients, edge-aware brush &amp; 16 local operators</td>
    <td align="center">Spot Heal &amp; Clone with Auto texture search</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/readme/mac-point-color-en.jpg" alt="RawLab for Mac Point Color (3/8 swatches), Camera Calibration and Selective Color"></td>
    <td width="50%"><img src="docs/images/readme/mac-bw-mixer-en.jpg" alt="RawLab for Mac Classic B&W 8-Channel Mixer"></td>
  </tr>
  <tr>
    <td align="center">Point Color (up to 8 swatches), Camera Calibration &amp; Selective Color</td>
    <td align="center">Classic B&amp;W 8-Channel Mixer</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/readme/mac-film-optics-en.jpg" alt="RawLab for Mac Film Optics: Halation, Bloom and Negative Asymmetric Grain"></td>
    <td width="50%"><img src="docs/images/readme/mac-spatial-detail-en.jpg" alt="RawLab for Mac GPU Spatial Detail: Luminance USM v2 and Edge Masking"></td>
  </tr>
  <tr>
    <td align="center">Film Optics: Halation, Bloom &amp; Negative Asymmetric Grain</td>
    <td align="center">GPU Spatial Detail: Luminance USM v2 &amp; Edge Masking</td>
  </tr>
</table>

### Mobile & Wireless Camera Workflow

<table>
  <tr>
    <td width="25%"><img src="docs/images/readme/iphone-editor-en.jpg" alt="iPhone compact editor"></td>
    <td width="25%"><img src="docs/images/readme/iphone-curve-en.jpg" alt="iPhone RGB channel curves"></td>
    <td width="25%"><img src="docs/images/readme/android-camera-import-en.jpg" alt="Android Sony camera import"></td>
    <td width="25%"><img src="docs/images/readme/android-tether-en.jpg" alt="Android wireless tethering"></td>
  </tr>
  <tr>
    <td align="center">Compact mobile editor (iPhone)</td>
    <td align="center">RGB channel curves (iPhone)</td>
    <td align="center">Sony Wi-Fi camera import (Android)</td>
    <td align="center">Wireless tethering (Android)</td>
  </tr>
</table>

### Cross-Platform Workspaces

<table>
  <tr>
    <td width="50%"><img src="docs/images/readme/mac-compare-en.jpg" alt="RawLab for Mac before/after split comparison"></td>
    <td width="50%"><img src="docs/images/readme/windows-editor-en.jpg" alt="RawLab on Windows with master recipes"></td>
  </tr>
  <tr>
    <td align="center">Before/after split on macOS</td>
    <td align="center">Master recipes on Windows</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/readme/mac-select-en.jpg" alt="RawLab for Mac Select workspace with edited-photo markers"></td>
    <td width="50%"><img src="docs/images/readme/ipad-editor-en.jpg" alt="RawLab on iPad"></td>
  </tr>
  <tr>
    <td align="center">Select workspace &amp; edited markers on macOS</td>
    <td align="center">Tablet workspace on iPad</td>
  </tr>
</table>

## Features

<details open>
<summary><b>Develop</b></summary>

- **RAW v5 & DCP Calibration**: Default `rawlab/5/standard` (v4 RAW front end: AAHD+VNG demosaic, `raw_detail` sharpening, `OkLCh_LMSReg` gamut compression) and scene-linear [DCP Camera Input Profiles](lutools/docs/camera-input-profile.md) (dual-illuminant interpolation, DNG embedded profiles).
- **Tone & Color**: Exposure (±5 EV SDR), WB Eyedropper & SDR relative WB, highlights/shadows, contrast, black/white points, vibrance, clarity, dehaze; **Tone Curve v2** (RGB/channel, PCHIP, Luminosity, 4-band parametric, free endpoints, canvas drag); **Camera Calibration**, **Point Color** (8 swatches), **Selective Color** (9 CMYK bands), **Classic 8-Channel B&W Mixer**, HSL + photo sampling, and **Color Grading v2**.
- **Detail & Film Optics**: Texture, Luminance USM v2 (edge masking), purple/green Defringe, vignette, Halation, Bloom, and Negative Asymmetric Grain (`135`/`120`).
- **Local Retouching (SDR)**: **Mask Stack v1** (`16 × 16` layers/components, gradients, 120 fps edge-aware brush, luma/color range, low-sat protect, boolean ops, 16 operators), **Select Subject** and **Select Object** (box or clicks; on-device and hardware-accelerated, brush-editable image masks), and **Spot Heal / Clone v1** (`128` items, Auto texture search, manual anchor).
- **Noise Reduction**: Linear-light wavelet NR (all clients) plus on-demand **AI Denoise v2** (`Fast` Ansel + `Quality` DualDn RAW + NAFNet, `~124 MB` Apple Silicon Core ML / `~249 MB` Windows DirectML, no CPU neural fallback, excluded on Intel macOS; [noncommercial model licenses](docs/reference/licensing.md)).
- **Geometry, Lens & X3F**: Distortion/TCA/vignetting lens correction, crop/rotate/straighten/flip/perspective, and normal Sigma X3F development with extended-linear highlight headroom across Classic (`DP1`/`DP1S`/`DP1X`/`DP2`/`DP2S`/`DP2X`/`SD9`/`SD10`/`SD14`/`SD15`), Merrill (including `SD1`), and Quattro ([scope](lutools/docs/x3f-rendering.md)).

</details>

<details>
<summary><b>Looks and recipes</b></summary>

- **24 clean-room bundled looks** (`GPL-3.0-only`) and **13 selectable v6 white-box master recipes** (`0–200%` strength, keeping your base exposure, white balance, highlights, and shadows, with **Apply from Original**; photos already using CineStill 800T keep their look).
- Custom `.cube`/`.rlook`/`.dcp` import, one-way read-only **Adobe `.xmp` preset & Enhanced Profile** import (zero sidecar writeback), search, categories, Recent list, and cross-client selective sync with diff previews.
- **RawLab Analog Darkroom**: Open `GPL-3.0-only` physical film & optical diffusion engine statically linked into `lutools` (`20` stocks, `10` print papers, `22` diffusion presets, Print and physical Negative Scan with `8` quick presets; [roadmap](docs/architecture/roadmap.md)).

</details>

<details>
<summary><b>HDR</b></summary>

- Edit gain-map HDR JPEG/HEIF, **Camera RAW HDR v4**, and Apple ProRAW across all four clients with independent SDR and HDR edit tracks.
- HDR looks (`HDR Silver` / `HDR Silver Master`, `.cube`), HDR peak limit, and separate SDR base controls; export gain-map HDR JPEG, SDR, or HDR HEIF (supported macOS/iOS). Historical scope: `docs/design/hdr-photos/camera-raw.md` in git history `079a60a7b`.

</details>

<details>
<summary><b>Workflow & Inspection</b></summary>

- **Sony Wi-Fi Import & Tethering**: QR Wi-Fi pairing, SSH Access Auth, dual-slot resumable import, JPEG resize, and live-view tap-to-focus tethering (Android supported; iOS preview).
- **Snapshots & Inspection**: Unlimited Named Edit Snapshots (`edits.db` v2), Side-by-Side / Wipe Reference Split View, dual histograms, `RGB + HSB` probes (4 pinned anchors), 5 inspection overlays, and view-only RAW Focus Point overlay.
- **Desktop & Mobile UX**: Edit / Select / Preview workspaces, `Fit ↔ 100%` click zoom, `Space` pan, SQLite WAL edit memory, resumable frozen batch export, edited pencil markers, 6 UI languages, and opt-in redacted diagnostic logs ([contract](docs/reference/diagnostic-logging.md)).

</details>

<details>
<summary><b>Export</b></summary>

- Wide-gamut SDR export (`sRGB`, `Display P3`, `Adobe RGB (1998)`, `ProPhoto RGB`) with ICC embedding across 8-bit dithered JPEG, lossless **16-bit PNG**, and **16-bit lossless compressed TIFF** (`Deflate`/`LZW`), plus **16-bit rendered DNG** ([contract](lutools/docs/color-contract.md#rendered-dng)).
- Original or long-edge resize, post-resize Output Sharpening, EXIF/XMP preservation, and atomic temp-file replacement.

</details>

<details>
<summary><b>For developers</b></summary>

- Shared C++17 core (Metal, D3D11, GLES 3.1, CPU fallback), frozen C ABI (`RFB1` TLV), and SQLite 3.54.1 WAL (`edits.db` / `presets.db`).
- `sony2fuji` CLI (`--analyze`, `--sample`, `--print-transfer`, `gui_store`), Edit JSON up to **schema `v29`** ([edit-json.md](lutools/docs/edit-json.md)), desktop hot-reload (`rawlab-transfer-v1.json`), and [`rawlab_mcp`](tools/mcp/README.md) (`10` default read/render tools, `8` `--enable-gui-sync` tools, `8` `--enable-takeover` tools).
- Contracts: [color contract](lutools/docs/color-contract.md) and [DCP input calibration](lutools/docs/camera-input-profile.md).

</details>

## Download

| Platform | Requirements | Get it |
| --- | --- | --- |
| macOS | macOS 14+ (HDR needs macOS 15+), Apple Silicon or Intel | [Releases](https://github.com/dancancer/RawLab/releases/latest) · Sparkle auto-update |
| Windows | Windows 10/11, x64 | [Releases](https://github.com/dancancer/RawLab/releases/latest) · Setup auto-update |
| Android | Android 8.0+, ARM64 or x86_64 | [Releases](https://github.com/dancancer/RawLab/releases/latest) (APK) |
| iPhone / iPad | iOS 18+ | [Releases](https://github.com/dancancer/RawLab/releases/latest) (unsigned IPA, [sign it yourself](docs/guides/ios-installation.md)) |
| Linux beta | x86_64, glibc 2.39+ (Ubuntu 24.04, Debian 13, Fedora 43 or later) | [Releases](https://github.com/dancancer/RawLab/releases/latest) (AppImage) · [what is untested](docs/guides/installation.md#linux-beta) |

Mac builds use a self-signed certificate without notarization; first launch may require **System Settings → Privacy & Security → Open Anyway**. See [installation guide](docs/guides/installation.md) and [AI denoise model manual & mirror installation](docs/guides/ai-model-installation.md) ([简体中文](docs/guides/ai-model-installation.zh-CN.md)).

## Build from source

```bash
git clone https://github.com/dancancer/RawLab.git && cd RawLab
bash RawLabMac/build.sh                    # macOS
(cd RawLabAndroid && ./gradlew :app:assembleDebug)  # Android
bash lutools/build.sh ios                  # iOS core framework, then open RawLab/RawLab.xcodeproj
./RawLabWindows/build.ps1 -Test            # Windows (PowerShell)
bash lutools/platform/linux/verify-headless.sh && bash RawLabLinux/build.sh  # Linux (beta)
```

Platform guides: [macOS](RawLabMac/README.md) · [Windows](RawLabWindows/README.md) · [Android](RawLabAndroid/README.md) · [iOS](lutools/platform/ios/README.md) · [Linux](RawLabLinux/README.md) (in Chinese) · [core & CLI](lutools/README.md). The Linux beta is first published with 0.19.0; earlier releases have no Linux download.

## Documentation

- [User manual (v0.20.0)](docs/guides/user-manual.md) ([简体中文](docs/guides/user-manual.zh-CN.md)) · [RawLab 0.18 Technical Deep Dive](https://raw-lab.io/blog/rawlab-0-18/) ([简体中文](https://raw-lab.io/zh/blog/rawlab-0-18/))
- [Documentation index](docs/README.md) · [Website maintenance guide](docs/process/website-release-guide.md)
- [Release notes (v0.20.0)](docs/releases/v0.20/v0.20.0.md) · [Changelog](CHANGELOG.md) · [RAW format support](docs/reference/raw-format-support.md)
- [Product roadmap (Chinese)](docs/architecture/roadmap.md) · [Film simulation data survey](docs/architecture/film-simulation-data-survey-2026-12-16.md)

## Contributing

Branch from `development` and open PRs against `development` (Gitflow). Read [repository guidelines](AGENTS.md), [CI and verification guide](docs/process/ci.md) (Apple shell registry: `scripts/ci/apple-shell-manifest.json`), and `docs/process/localization.md` in git history `079a60a7b`.

## Privacy

All editing runs locally on-device. Anonymous usage statistics are opt-out and exclude photos, previews, filenames, paths, and EXIF ([RUM contract](docs/reference/rum-analytics.md)). Optional diagnostic logging is off by default, bounded to 30 minutes, redacts local paths and media filenames, and stays offline unless exported ([diagnostic logging contract](docs/reference/diagnostic-logging.md)). Clients with automatic update checks ask GitHub for the latest release about once a day; this is on by default and can be turned off. GitHub sees your IP address, but no photos, edits, filenames, or paths are sent.

## License

Copyright (c) 2026 RawLab contributors. Original code is [GPL-3.0-only](LICENSE), with narrow GPLv3 section 7 exceptions ([Alibaba Cloud RUM SDK](LICENSE-ALIYUN-RUM-EXCEPTION) and [RawLab Official Modules](LICENSE-RAWLAB-ANALOG-EXCEPTION) covering RawLab's original code only). **RawLab Analog** lives in `lutools` as `GPL-3.0-only` source statically linked into the core, built entirely from open-source components. Third-party libraries, LUTs, AI models, and bundled assets retain their own licenses ([licensing and attribution](docs/reference/licensing.md)).

RawLab is independent and unaffiliated with Fujifilm, Sony, or other camera makers; film looks do not guarantee an exact match with in-camera JPEGs.
