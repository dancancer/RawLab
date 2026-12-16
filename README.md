<p align="center">
  <img src="RawLabMac/Resources/AppIcon.png" width="128" height="128" alt="RawLab app icon">
</p>

<h1 align="center">RawLab</h1>

<p align="center">
  <strong>Any camera. Any look. Anywhere.</strong><br>
  An open-source, native darkroom for camera RAW, Sigma X3F &amp; HDR photos — with open-source film simulation &amp; optics, DCP profiles, local masks, Spot Heal, wide-gamut 16-bit export, AI denoise, Sony Wi-Fi tethering &amp; MCP.<br>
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
  <a href="https://github.com/dancancer/RawLab/releases/latest"><b>Download</b></a> ·
  <a href="docs/guides/user-manual.md">User Manual</a> ·
  <a href="docs/releases/v0.17/v0.17.0.md">What's new in 0.17</a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="docs/README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <img src="docs/images/readme/hero-mac-en.jpg" width="900" alt="RawLab for Mac: Edit workspace with file browser, photo canvas and adjustment inspector">
</p>

## Why RawLab

- **True native apps, one bit-consistent engine.** No Electron or web wrappers —
  native SwiftUI/AppKit (macOS), WPF (Windows), SwiftUI (iPhone & iPad), and
  Jetpack Compose (Android) clients all run one shared C++17 core with
  **Metal**, **Direct3D 11**, and **OpenGL ES 3.1** acceleration plus automatic
  CPU fallback, so every slider, curve, and recipe renders identically on every
  screen.
- **Darkroom-grade RAW v4, HDR & wide-gamut color science.** Develops RAW files
  from Sony, Fujifilm, Canon, Nikon, Panasonic, Pentax, **Sigma Foveon X3F**,
  Apple ProRAW, phone gain-map HDR, and 16-bit PNG/TIFF — powered by Processing
  v4 (noise-adaptive dual AAHD + VNG Bayer demosaic, front-end capture
  sharpening, `OkLCh_LMSReg` hue-preserving gamut compression), scene-linear
  **DCP Camera Input Profiles**, full color tools (Tone Curve v2, Camera
  Calibration, Point Color, Selective Color, Classic 8-channel B&W, Color
  Grading v2), and real-ICC **`sRGB` / `Display P3` / `Adobe RGB (1998)` /
  `ProPhoto RGB`** + **16-bit lossless TIFF/PNG/rendered DNG** export.
- **Open-source film aesthetics — transparent today, spectral tomorrow.**
  Ships today with **24 clean-room bundled film looks**, **14 v5 white-box
  parametric master recipes** (fully editable sliders with smooth `0–200%`
  strength scaling and zero black-box lock-in), and physical **Halation**,
  **Bloom**, and **Negative Asymmetric Grain** (`135` / `120` presets), plus
  custom `.cube` / `.rlook` LUT, `.dcp` profile, and read-only Adobe `.xmp`
  preset/profile import. On top of that, **RawLab Analog** — our
  GPU-accelerated physical film & optics engine — is actively merging into
  `lutools` under `GPL-3.0-only`, backed by primary-source film & paper curves
  digitized directly from manufacturer technical datasheets and evolving
  toward a layer-by-layer spectral darkroom engine
  ([roadmap](docs/architecture/roadmap.md) ·
  [data survey](docs/architecture/film-simulation-data-survey-2026-12-16.md)).
- **Non-destructive local retouching & hardware-GPU AI denoise.** Sculpt light
  selectively with **Mask Stack v1** (up to `16` layers × `16` sub-components:
  gradients, 120 fps edge-aware brush, luminance/color range, boolean ops, and
  16 local operators) and remove blemishes with **Spot Heal / Clone v1** (up to
  `128` items). Desktop adds dual-mode **AI Denoise v2** (`Fast` Ansel +
  `Quality` DualDn RAW + NAFNet) running exclusively on Apple Silicon Core ML /
  Windows DirectML, alongside linear-light wavelet NR across all platforms.
- **Shoot-to-grade workflow & quantitative inspection.** Connect wirelessly to
  Sony cameras via QR-code Wi-Fi, SSH Access Auth, dual-slot/resumable
  incremental import, and live-view tap-to-focus tethering on Android
  (**preview** on iOS). Compare confidently with **Named Edit Snapshots**,
  Side-by-Side / Wipe **Reference Split View**, dual histograms, cross-image
  `RGB + HSB` vector crosshair probes, 5 non-destructive inspection overlays, and
  a view-only **RAW Focus Point** overlay.
- **100% local, private, open source & automation-ready.** Licensed under
  `GPL-3.0-only` with no account, no cloud upload, and no subscription — originals
  stay untouched and edits live in local SQLite WAL databases. Power users and
  AI agents get the `sony2fuji` CLI, versioned Edit JSON (up to schema `25`),
  desktop hot-reload transfer, and the built-in `rawlab_mcp` MCP server.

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
schema `v2` / `presets.db`). Official `0.17.0` packages are open-source (OSS)
builds. See the
[0.17.0 release notes](docs/releases/v0.17/v0.17.0.md) (and [0.16.1](docs/releases/v0.16/v0.16.1.md) / [0.16.0](docs/releases/v0.16/v0.16.0.md)) for full details,
compatibility boundaries and known limits.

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

- **RAW Processing v4 & DCP Input Calibration**: Processing v4
  (`rawlab/4/standard`, default for new RAW edits) with striped parallel
  AAHD + VNG noise-adaptive dual Bayer demosaic, front-end Richardson–Lucy
  capture sharpening (`raw_detail`), scene-side `OkLCh_LMSReg` hue-preserving
  gamut compression, and scene-linear
  [DCP Camera Input Profiles](lutools/docs/camera-input-profile.md)
  (dual-illuminant interpolation, DNG embedded profiles and SHA-256 profile
  library).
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
- **Local Retouching (SDR)**: **Mask Stack v1** (up to `16` layers × `16`
  sub-components: linear/radial gradients, edge-aware brush with 120 fps GPU
  previews, luminance/color range, low-saturation protect, boolean
  `add`/`subtract`/`intersect`/`invert`, 16 local operators including
  free-endpoint tone curve, and Metal / D3D11 / GLES 3.1 parity) and
  **Spot Heal / Clone v1** (up to `128` circle/stroke items with Heal background
  color transfer, Clone, deterministic Auto texture search, and manual anchor
  dragging).
- **Noise Reduction & AI Denoise v2**: Linear-light wavelet noise reduction
  (luma, chroma, coarse-chroma) on all platforms, plus dual-mode hardware-GPU
  **AI Denoise v2** (`Fast` Ansel + `Quality` DualDn RAW + NAFNet) on Apple
  Silicon macOS (Core ML, `~124 MB` on-demand download) and Windows x64
  (DirectML, `~249 MB` on-demand download). Models download explicitly in-app on
  first use, require a hardware GPU with no CPU neural fallback (excluded on
  Intel macOS), and keep
  [separate noncommercial licenses](docs/reference/licensing.md).
- Lens correction (distortion, TCA, vignetting), crop, rotate, straighten, flip
  and perspective correction, plus normal X3F rendering for supported Sigma
  DP1S (full SPP highlight range), Merrill and Quattro files
  ([scope and limits](lutools/docs/x3f-rendering.md)).

</details>

<details>
<summary><b>Looks and recipes</b></summary>

- **24 clean-room bundled film looks** (`GPL-3.0-only`) and **14 v5 white-box
  parametric master recipes** with transparent sliders, smooth `0–200%` strength
  scaling, lossless detachment, and `192px` live photo previews.
- Custom `.cube` / `.rlook` LUT import, `.dcp` camera input profiles, one-way
  read-only **Adobe `.xmp` preset & Enhanced Profile** import (transparent
  approximate/skipped field summary, zero sidecar writeback), look categories,
  search, and a Recent list.
- Custom presets, cross-client selective copy/paste and synchronization with
  field-level diff previews before changes are applied.
- **Open-source RawLab Analog spectral track *(in progress)***: merging the
  physical film & optics engine directly into `lutools` under `GPL-3.0-only`
  with open, reproducible manufacturer-datasheet digitization for film &
  photographic paper curves, evolving toward layer-by-layer spectral exposure,
  light diffusion/halation, paper printing & ideal scanner output across CPU,
  Metal, Direct3D 11 and OpenGL ES 3.1
  ([roadmap](docs/architecture/roadmap.md)).

</details>

<details>
<summary><b>HDR</b></summary>

- Edit gain-map HDR JPEG/HEIF, **Camera RAW HDR v4**, and Apple ProRAW in HDR on
  all four clients, keeping separate HDR and SDR edits.
- HDR looks (`HDR Silver` / `HDR Silver Master`, HDR CUBE LUTs), HDR peak limit
  and separate controls for the SDR base image.
- Export gain-map HDR JPEG, explicit SDR results, or HDR HEIF on macOS/iOS when
  the system supports it. See the HDR scope (`docs/design/hdr-photos/camera-raw.md` in git history `079a60a7b`).

</details>

<details>
<summary><b>Workflow</b></summary>

- Sony Wi-Fi camera import (QR-code Wi-Fi connect, SSH Access Auth, dual-slot
  import, incremental resume and JPEG resize) and live-view wireless tethering
  (tap-to-focus, focus area controls, α7C II & streamlined ZV-E10 workflow) on
  Android, with iOS in preview.
- **Named Edit Snapshots & Reference Split View**: unlimited per-photo
  SDR/HDR-independent named snapshots in SQLite WAL `edits.db` with single-step
  Undo restore; Side-by-Side or Wipe comparison against a snapshot, folder
  photo, or read-only external reference with dual histograms and cross-image
  `RGB + HSB` vector crosshair probes.
- **Quantitative inspection & RAW Focus Point overlay**: live `RGB + HSB` probe,
  histogram luminance cursor, up to 4 geometry-tracking pinned anchors, 5
  non-destructive viewport overlays (Sketch Luminance, Warm/Cool B&W Contrast,
  Oversaturation Thermal Map, Skin-Hue Zoom, and 50% Neutral Gray Rest Overlay),
  and view-only LibRaw `0.22.2` AF point / `AFInfo` / `SubjectArea` overlay
  aligned through geometry transforms.
- Desktop Lightroom-style flow (single-click `Fit ↔ 100%` edge-clamped zoom,
  `Spacebar` Hand pan, single-key shortcuts, 3 inspector expansion modes,
  right-click menus, Windows bounded LRU thumbnail cache & fast SMB reads),
  SQLite WAL per-photo edit memory, collections, resumable batch export with
  frozen settings, edited pencil markers & thumbnails, 1:1 viewport ROI zoom,
  Edit / Select / Preview workspaces, and opt-in redacted diagnostic logging
  ([contract](docs/reference/diagnostic-logging.md)).
- System Open With, file drop and photo sharing; multiple photos open as a
  collection.
- Six interface languages: English, 简体中文, 日本語, Deutsch, Español and
  Français.

</details>

<details>
<summary><b>Export</b></summary>

- **Wide-gamut SDR export** in **`sRGB`**, **`Display P3`**,
  **`Adobe RGB (1998)`**, or **`ProPhoto RGB`** with real ICC profile embedding
  across JPEG (with deterministic 8-bit dithering), lossless **16-bit PNG**, and
  **16-bit lossless compressed TIFF** (`Default` Deflate/ZIP & `Legacy` LZW),
  plus **16-bit rendered DNG** with embedded previews on all four clients.
- Original size or long-edge sizing with post-resize **Output Sharpening**
  (`Off / Low / Standard / High`) and preserved capture metadata (EXIF/XMP).
- Exports write to a temporary file and replace the target only when complete,
  so a cancelled or failed export never damages an existing file.

</details>

<details>
<summary><b>For developers</b></summary>

- A shared C++17 core with Metal, Direct3D 11 and OpenGL ES 3.1 acceleration,
  automatic CPU fallback, frozen C ABI (`RFB1` TLV), and SQLite 3.54.1 WAL
  storage (`edits.db` / `presets.db`).
- A command-line tool (`sony2fuji` with `--analyze`, `--sample`,
  `--print-transfer` and unified `gui_store` sync), versioned Edit JSON up to
  **schema `25`**, desktop hot-reload transfer (`rawlab-transfer-v1.json`) and
  the [`rawlab_mcp`](tools/mcp/README.md) MCP server (read-only B→S→H
  diagnostics, catalog look lookup and gated `--enable-gui-sync`). See
  [Edit JSON and Agent interface](lutools/docs/edit-json.md).
- Shared [color and rendering contract](lutools/docs/color-contract.md) and
  [DCP camera input calibration contract](lutools/docs/camera-input-profile.md).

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
- [Release notes (v0.17.0)](docs/releases/v0.17/v0.17.0.md) and [changelog](CHANGELOG.md)
- [RAW format support](docs/reference/raw-format-support.md)
- [Product roadmap (Chinese)](docs/architecture/roadmap.md) (historical pre-0.15 roadmap in git history `079a60a7b`) and [film simulation data survey](docs/architecture/film-simulation-data-survey-2026-12-16.md)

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
both under GPLv3 section 7 (covering only RawLab's original code, not
third-party code; the second exception continues to cover the Google Play
Billing Library). The **RawLab Analog** film & optics engine is transitioning
directly into `lutools` as `GPL-3.0-only` open-source code rather than shipping
as a closed-source dynamic library; the core and its LGPL libraries are built
entirely from open source, so users can replace an LGPL library and rebuild,
and official `0.17.0` packages contain no closed-source module. Third-party
libraries, LUTs, AI models and other bundled assets keep their own licenses;
see [licensing and attribution](docs/reference/licensing.md).

RawLab is an independent project. It is not affiliated with or endorsed by
Fujifilm, Sony or any other camera maker, and its film looks do not promise an
exact match with in-camera JPEGs.
