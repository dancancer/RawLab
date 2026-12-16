<p align="center">
  <img src="RawLabMac/Resources/AppIcon.png" width="128" height="128" alt="RawLab app icon">
</p>

<h1 align="center">RawLab</h1>

<p align="center">
  <strong>RAW development, color science, film optics, and wireless camera workflow — native on every screen.</strong><br>
  Point Color, Camera Calibration, Selective Color, 8-channel B&amp;W, Halation &amp; Bloom, GPU spatial detail,<br>
  tone curves, master recipes, and Sony Wi-Fi camera transfer — powered by one C++17 core across macOS, Windows, iPhone, iPad and Android.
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
  <a href="https://github.com/dancancer/RawLab/releases/latest"><b>Download</b></a> ·
  <a href="docs/guides/user-manual.md">User Manual</a> ·
  <a href="docs/releases/v0.17/v0.17.1.md">What's new in 0.17</a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="docs/README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <img src="docs/images/readme/hero-mac-en.jpg" width="900" alt="RawLab for Mac: Edit workspace with file browser, photo canvas and adjustment inspector">
</p>

## Why RawLab

- **Highlight-safe RAW & HDR development with full color science.** Develops RAW
  files from Sony, Fujifilm, Canon, Nikon, Panasonic, Pentax, Sigma X3F and
  other cameras supported by LibRaw, alongside phone gain-map HDR, Apple ProRAW
  and ordinary JPEG, PNG, TIFF and HEIF images — non-destructively, with
  local-illumination highlights/shadows, Tone Curve v2 (free endpoint X/Y,
  Luminosity and 4-band parametric curves), Camera Calibration, Point Color,
  Selective Color, Classic 8-channel B&W and GPU spatial detail.
- **Film color & optical character without brand lock-in.** Built-in film looks
  and 14 master recipes scale smoothly from 0–200% strength, paired with
  Halation, Bloom and Negative Asymmetric Grain (`135` / `120` format presets).
  Import your own CUBE or RLOOK LUTs and split-compare against the neutral
  rendering at any time.
- **Camera-to-editor workflow, one engine everywhere.** Connect wirelessly to
  Sony cameras via QR-code Wi-Fi, SSH Access Auth, dual-slot or incremental
  import and live-view tethering on Android (**preview** on iOS), inspect edits
  with quantitative RGB/HSB sampling and non-destructive overlays, and render
  identically across native SwiftUI/AppKit, Compose, WPF, CLI and MCP through
  one shared C++17 core.
- **Local, private and open source.** Licensed under `GPL-3.0-only` with no
  account, no cloud upload and no subscription — every edit runs on your device,
  with optional on-demand hardware-GPU AI denoise models on desktop.

## What's new in 0.17

| | |
| --- | --- |
| 🔬 **RAW Processing v4, Working Gamut & DCP Input** | Noise-adaptive dual Bayer demosaic (parallel AAHD + VNG), front-end capture sharpening (`raw_detail`), Camera RAW HDR v4, scene-side `OkLCh_LMSReg` hue-preserving gamut compression with 9-stage clamp remediation, and scene-linear **DCP Camera Input Profiles** (dual-illuminant interpolation & DNG embedded profiles) across all four clients. |
| 🌈 **Wide-Gamut Export & 16-bit Lossless TIFF** | Export SDR photos in **`sRGB`**, **`Display P3`**, **`Adobe RGB (1998)`**, or **`ProPhoto RGB`** with real ICC embedding, plus **`16-bit` lossless compressed TIFF** (`Default` Deflate/ZIP & `Legacy` LZW, `< 4 GiB` guard, Android streaming write & memory preflight) across macOS, iOS, Android, Windows, CLI, and MCP. |
| 📌 **Named Edit Snapshots & Reference Split View** | Save unlimited SDR/HDR-independent named snapshots in SQLite WAL `edits.db` (`schema_version = 2`, single-step Undo restore) and compare side-by-side or wipe against a snapshot, folder photo, or read-only external reference with dual histograms and cross-image `RGB + HSB` vector crosshair probes. |
| 🎯 **RAW Focus Point Overlay & Adobe XMP Import** | View-only LibRaw `0.22.2` AF point / `AFInfo` / `SubjectArea` overlay aligned through `lutools` geometry transforms; one-way read-only `.xmp` preset & Enhanced Profile LUT import (via MIT `pugixml` v1.15) into `presets.db` / Look Library with honest approximate/skipped summaries and zero sidecar writeback. |
| ⚡ **AI Denoise v2 & Classic DP1S X3F Parity** | Dual-mode hardware-GPU AI denoise (`Fast` Ansel + `Quality` DualDn RAW + NAFNet) with smaller on-demand downloads (`~124 MB` Mac / `~249 MB` Windows), deterministic half-size X-Trans decoding, and full SPP `[-2.0, +2.0]` DP1S X3F highlight range with macOS one-click legacy retry. |

SDR edit JSON schema advances to `25` (`v23` `raw_detail`, `v24` wide-gamut &
TIFF export, `v25` DCP `input_profile`; default recipes continue emitting the
lowest compatible schema), persisted in SQLite 3.54.1 WAL databases (`edits.db`
schema `v2` / `presets.db`). Official `0.17.1` packages are open-source (OSS)
builds. See the
[0.17.1 release notes](docs/releases/v0.17/v0.17.1.md) (and [0.17.0](docs/releases/v0.17/v0.17.0.md) / [0.16.1](docs/releases/v0.16/v0.16.1.md)) for full details,
compatibility boundaries and known limits.

## Screenshots

### 0.14 Color Science, Film Optics & Spatial Detail

<table>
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

- Exposure (±5 EV SDR), camera-space white balance, on-canvas **WB Eyedropper**,
  **SDR raster relative WB**, local-illumination highlights/shadows, contrast,
  black/white points, vibrance, clarity and dehaze.
- **Tone Curve v2**: master and R/G/B channel curves with unrestricted endpoint
  X/Y coordinates, monotonic PCHIP interpolation, **Luminosity** curve mode,
  4-band **Parametric Curves** with adjustable split points, and on-canvas
  targeted curve dragging.
- **Color Science**: **Camera Calibration** (shadow tint & RGB primary hue/sat),
  **Point Color** (up to 8 swatches), **Selective Color** (9 CMYK bands,
  relative/absolute), **Classic B&W 8-Channel Mixer**, HSL with on-photo
  sampling, and **Color Grading v2** (per-zone luminance, Global wheel, Blending
  and Balance).
- **Spatial Detail & Film Optics**: GPU-accelerated **Texture**, **Luminance
  USM v2** (radius, detail and edge masking), purple/green **Defringe** (RAW &
  raster), vignette, **Halation**, **Bloom**, and **Negative Asymmetric Grain**
  (`135` / `120` format presets + custom controls).
- Linear-light wavelet noise reduction (luma, chroma, coarse-chroma) and
  on-demand hardware-GPU **AI denoising** on Apple Silicon macOS (Core ML) and
  Windows x64 (DirectML) with continuous 0–100% DualDn strength blending.
  Models download explicitly in-app on first use, require a hardware GPU with
  no CPU neural fallback (excluded on Intel macOS), and keep
  [separate noncommercial licenses](docs/reference/licensing.md).
- Lens correction (distortion, TCA, vignetting), crop, rotate, straighten, flip
  and perspective correction, plus normal X3F rendering for supported Sigma
  DP1S, Merrill and Quattro files ([scope and limits](lutools/docs/x3f-rendering.md)).

</details>

<details>
<summary><b>Looks and recipes</b></summary>

- Built-in film looks and 14 master recipes with 0–200% strength.
- CUBE/RLOOK import, look categories, search and a Recent list.
- Presets, cross-client selective copy/paste and synchronization that show
  which fields will change before they are applied.

</details>

<details>
<summary><b>HDR</b></summary>

- Edit gain-map HDR JPEG/HEIF, camera RAW and Apple ProRAW in HDR on all four
  clients, keeping separate HDR and SDR edits.
- HDR looks, HDR peak limit and separate controls for the SDR base image.
- Export gain-map HDR JPEG, explicit SDR results, or HDR HEIF on macOS/iOS when
  the system supports it. See the HDR scope (`docs/design/hdr-photos/camera-raw.md` in git history `079a60a7b`).

</details>

<details>
<summary><b>Workflow</b></summary>

- Sony Wi-Fi camera import (QR-code Wi-Fi connect, SSH Access Auth, dual-slot
  import, incremental resume and JPEG resize) and live-view wireless tethering
  (tap-to-focus, focus area controls, α7C II & streamlined ZV-E10 workflow) on
  Android, with iOS in preview.
- **Quantitative sampling & inspection suite**: live `RGB + HSB` probe,
  histogram luminance cursor, up to 4 geometry-tracking pinned anchors, and 5
  non-destructive viewport overlays (Sketch Luminance, Warm/Cool B&W Contrast,
  Oversaturation Thermal Map, Skin-Hue Zoom, and 50% Neutral Gray Rest Overlay).
- Per-photo edit memory, collections, and resumable batch export with frozen
  settings, cancellation and retry.
- Pencil markers and thumbnails showing your adjustments, 1:1 viewport ROI
  zoom, desktop Edit / Select / Preview workspaces, and opt-in redacted
  diagnostic logging ([contract](docs/reference/diagnostic-logging.md)).
- System Open With, file drop and photo sharing; multiple photos open as a
  collection.
- Six interface languages: English, 简体中文, 日本語, Deutsch, Español and
  Français.

</details>

<details>
<summary><b>Export</b></summary>

- JPEG (with embedded `sRGB IEC61966-2.1` ICC profile and deterministic 8-bit
  dithering), lossless **16-bit PNG**, and 16-bit rendered DNG with embedded
  previews on all four clients.
- Original size or long-edge sizing with post-resize **Output Sharpening**
  (`Off / Low / Standard / High`) and preserved capture metadata.
- Exports write to a temporary file and replace the target only when complete,
  so a cancelled or failed export never damages an existing file.

</details>

<details>
<summary><b>For developers</b></summary>

- A shared C++17 core with Metal, Direct3D 11 and OpenGL ES acceleration and
  automatic CPU fallback.
- A command-line tool (`sony2fuji` with `--analyze`, `--sample`,
  `--print-transfer` and unified `gui_store` sync), schema `20` Edit JSON,
  desktop hot-reload transfer (`rawlab-transfer-v1.json`) and the
  [`rawlab_mcp`](tools/mcp/README.md) MCP server (read-only B→S→H diagnostics,
  catalog look lookup and gated `--enable-gui-sync`). See
  [Edit JSON and Agent interface](lutools/docs/edit-json.md).
- A [color and rendering contract](lutools/docs/color-contract.md) shared by
  every client.

</details>

## Download

| Platform | Requirements | Get it |
| --- | --- | --- |
| macOS | macOS 14+ (HDR editing needs macOS 15+), Apple Silicon or Intel | [Releases](https://github.com/dancancer/RawLab/releases/latest) · auto-updates via Sparkle |
| Windows | Windows 10/11, x64 | [Releases](https://github.com/dancancer/RawLab/releases/latest) · auto-updates with the Setup installer |
| Android | Android 8.0+, ARM64 or x86_64 | [Releases](https://github.com/dancancer/RawLab/releases/latest) (APK) |
| iPhone / iPad | iOS 18+ | [Releases](https://github.com/dancancer/RawLab/releases/latest) (unsigned IPA, [sign it yourself](docs/guides/ios-installation.md)) |

The Mac packages use a self-signed certificate and are not notarized, so you
may need to allow the app in System Settings the first time you open it. See
the [installation guide](docs/guides/installation.md).

## Build from source

```bash
git clone https://github.com/dancancer/RawLab.git && cd RawLab

# macOS app
bash RawLabMac/build.sh

# Android (from RawLabAndroid/)
./gradlew :app:assembleDebug

# iOS core framework, then open RawLab/RawLab.xcodeproj in Xcode
bash lutools/build.sh ios

# Windows (PowerShell)
./RawLabWindows/build.ps1 -Test
```

Each client has its own prerequisites and options: [macOS](RawLabMac/README.md),
[Windows](RawLabWindows/README.md), [Android](RawLabAndroid/README.md),
[iOS](lutools/platform/ios/README.md) and the [core and CLI](lutools/README.md).

## Documentation

- [User manual (v0.16.0)](docs/guides/user-manual.md) ([简体中文](docs/guides/user-manual.zh-CN.md))
- [Documentation index](docs/README.md): guides, references and design documents
- [Website maintenance & deployment guide](docs/process/website-release-guide.md)
- [Release notes (v0.17.1)](docs/releases/v0.17/v0.17.1.md) and [changelog](CHANGELOG.md)
- [RAW format support](docs/reference/raw-format-support.md)
- [Product roadmap (Chinese)](docs/architecture/roadmap.md) (historical pre-0.15 roadmap in git history `079a60a7b`)

## Contributing

Issues and pull requests are welcome. The project uses Gitflow: branch from
`development` and open your PR against `development`. Before you start, read
the [repository guidelines](AGENTS.md), the CI and verification SOP (`docs/process/ci.md` in git history `079a60a7b`; Apple shell registry in `scripts/ci/apple-shell-manifest.json`)
and the localization guide (`docs/process/localization.md` in git history `079a60a7b`). Pull requests from
forks run on hosted CI.

## Privacy

Editing happens entirely on your device. Anonymous usage statistics are
on by default and can be turned off in the app. They never include photos,
previews, file names, paths or EXIF data. See the
[usage statistics contract](docs/reference/rum-analytics.md). Optional
diagnostic session recording is off by default, bounded to a 30-minute lease,
redacts local paths and media file names, and stays offline unless you
explicitly export or upload a bundle; see the
[diagnostic logging contract](docs/reference/diagnostic-logging.md).

## License

Copyright (c) 2026 RawLab contributors. The project's original code is licensed
under the [GNU General Public License v3.0 only](LICENSE) (`GPL-3.0-only`), with
a narrow [Alibaba Cloud RUM SDK linking exception](LICENSE-ALIYUN-RUM-EXCEPTION)
and the [RawLab Official Modules Linking Exception](LICENSE-RAWLAB-ANALOG-EXCEPTION),
both under GPLv3 section 7. The second one covers official closed-source RawLab
modules (currently the RawLab Analog engine) and the Google Play Billing
Library; it covers only RawLab's original code, not third-party code. The engine
is a separate dynamic library loaded at runtime; the core and its LGPL libraries
are built entirely from open source, so users can replace an LGPL library and
rebuild. Open-source builds contain no closed-source module. Third-party libraries, LUTs, AI models and other bundled
assets keep their own licenses; see [licensing and attribution](docs/reference/licensing.md).

RawLab is an independent project. It is not affiliated with or endorsed by
Fujifilm, Sony or any other camera maker, and its film looks do not promise an
exact match with in-camera JPEGs.
