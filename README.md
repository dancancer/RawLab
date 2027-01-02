<p align="center">
  <img src="RawLabMac/Resources/AppIcon.png" width="128" height="128" alt="RawLab app icon">
</p>

<h1 align="center">RawLab</h1>

<p align="center">
  <strong>Any camera. Any look. Anywhere.</strong><br>
  RawLab is an offline photo darkroom for photographers shooting camera RAW, Sigma X3F, HDR, and everyday JPEGs across Mac, Windows, iPhone, iPad, Android, and Linux (beta).<br>
  Your originals stay untouched on your own drives, and every device develops the same photo with the same colors.<br>
  No accounts, no cloud uploads — just open a folder and start editing.
</p>

<p align="center">
  <a href="https://github.com/dancancer/RawLab/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/dancancer/RawLab?label=release&color=f5c518"></a>
  <a href="LICENSE"><img alt="License: GPL-3.0-only" src="https://img.shields.io/badge/license-GPL--3.0--only-00b8d4"></a>
  <img alt="Platforms" src="https://img.shields.io/badge/platforms-macOS%20%7C%20Windows%20%7C%20iOS%20%7C%20Android%20%7C%20Linux%20beta-555">
  <a href="https://github.com/dancancer/RawLab/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/dancancer/RawLab/ci.yml?branch=development&label=CI"></a>
  <a href="https://github.com/dancancer/RawLab/stargazers"><img alt="GitHub stars" src="https://img.shields.io/github/stars/dancancer/RawLab?style=flat"></a>
</p>

<p align="center">
  <a href="https://raw-lab.io"><b>Website</b></a> ·
  <a href="https://github.com/dancancer/RawLab/releases/latest"><b>Download</b></a> ·
  <a href="docs/guides/user-manual.md">User Manual</a> ·
  <a href="docs/releases/v0.20/v0.20.0.md">0.20.0 Release Notes</a> ·
  <a href="docs/releases/v0.20/v0.20.1.md">0.20.1 for Windows</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="docs/README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <img src="docs/images/readme/mac-hero-020-en.jpg" width="900" alt="RawLab 0.20 on macOS showing a landscape RAW photo with the Light panel open and adjusted sliders">
</p>

## What RawLab Does

1. **Open shoots directly from your folders — or wirelessly from a Sony camera.** Browse RAWs from Sony, Fujifilm, Canon, Nikon, Panasonic, Sigma X3F, DJI DNG, Apple ProRAW, and phone HDR photos without building a catalog first. On Android (and in preview on iOS), scan a Sony camera's QR code to pull files over Wi-Fi or shoot tethered with tap-to-focus.
2. **Start from film looks, master recipes, or the Analog Darkroom.** Choose from 24 film looks, 13 adjustable master recipes, or the built-in Analog Darkroom with 20 film stocks, 10 print papers, Optical Diffusion filters, and Negative Scan. You can also import your own `.cube` LUTs, `.dcp` camera profiles, and Lightroom `.xmp` presets.
3. **Shape light and color with familiar controls.** Fine-tune exposure, white balance, highlights, shadows, curves, HSL, Point Color, Selective Color, Color Grading wheels, and an 8-channel B&W mixer. On Mac and Windows, open Waveform, RGB Parade, and Vectorscope scopes alongside pinned canvas probes, or ask the optional local Darkroom Assistant for step-by-step suggestions.
4. **Edit specific parts of the frame and remove distractions.** Click once to select the main subject, draw a box around any object, or combine gradients, range masks, and an edge-aware brush — then adjust exposure, color, or detail only inside that mask. Clean up sensor dust or background clutter with Heal and Clone strokes.
5. **Clean up high-ISO files, straighten geometry, and edit HDR.** Reduce noise with built-in wavelet controls on every platform, or download optional on-device AI denoise on supported Mac, Windows, and Linux hardware. Crop, straighten, correct perspective and lens distortion, and edit HDR photos with separate SDR fallback controls.
6. **Sync edits across shots and export with your privacy intact.** Save named snapshots and presets, selectively copy and paste adjustments across a sequence, and batch-export JPEG, 16-bit PNG, 16-bit lossless TIFF, rendered DNG, or HDR JPEG/HEIF in sRGB, Display P3, Adobe RGB, or ProPhoto RGB. GPS coordinates and camera serial numbers are stripped on export by default unless you choose to include them.

## What's New in 0.20

- **Rebuilt basic sliders that match familiar numbers.** Contrast, Highlights, Shadows, Dehaze, Vibrance, Texture, and Clarity have been retuned so values you are used to in Lightroom give a much closer look, including inside local masks; on JPEG and TIFF photos, Exposure, Tint, and a `-100` to `100` Temperature slider are updated too. Photos you already edited keep their saved look unchanged.
- **Master recipes keep your own base edits.** Applying or switching a master recipe now preserves your Exposure, Temperature, Tint, Highlights, and Shadows instead of overwriting them, and a new **Apply from Original** button lets you start fresh in one undo step. All 13 selectable recipes have been retuned for 0.20 (CineStill 800T has been retired from the picker while existing photos using it stay unchanged).
- **Better starting point for new RAW photos.** New RAW files now open closer to the brightness of your camera's preview so dark and night shots no longer look dim out of the gate. Supported drone, phone, and compact-camera DNGs apply their built-in corner brightness correction automatically, and new RAWs (except Sigma X3F) start with mild color noise reduction.
- **Before upgrading shared libraries.** Upgrade every device that shares an edit or preset library together, and avoid opening 0.20 edit libraries in 0.19.x apps. Back up your library first if you might roll back — see the [0.20.0 release notes](docs/releases/v0.20/v0.20.0.md#compatibility-and-upgrading) for exact platform details.

Earlier releases added **Select Subject**, **Select Object**, and the **Linux beta** (0.19), plus the **Analog Darkroom & Negative Scan**, **Darkroom Assistant**, **desktop scopes**, and **export privacy toggles** (0.18). See the [Changelog](CHANGELOG.md) for the full release history.

## Screenshots

<table>
  <tr>
    <td width="50%"><img src="docs/images/readme/mac-recipe-keep-base-en.jpg" alt="Master Recipes panel showing an active recipe, strength slider, and Apply from Original button"></td>
    <td width="50%"><img src="docs/images/readme/mac-select-subject-en.jpg" alt="Select Subject result showing the magenta subject mask overlay and Subject layer"></td>
  </tr>
  <tr>
    <td align="center">Master recipes keep your base adjustments, with Apply from Original</td>
    <td align="center">Select Subject creates an editable mask layer in one click</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/readme/mac-film-darkroom-en.jpg" alt="Analog Darkroom panel on macOS showing Optical Diffusion, Film Emulsion, and grain on Seville Cathedral"></td>
    <td width="50%"><img src="docs/images/manual/mac-spot-heal-en.jpg" alt="Spot Heal and Clone removing a background distraction with a source ring"></td>
  </tr>
  <tr>
    <td align="center">Analog Darkroom: Film Emulsion, Optical Diffusion &amp; grain</td>
    <td align="center">Heal &amp; Clone with automatic or manual texture sampling</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/readme/windows-editor-en.jpg" alt="RawLab on Windows showing master recipes and live histogram"></td>
    <td width="50%"><img src="docs/images/readme/linux-editor-en.jpg" alt="RawLab 0.20 Linux beta main editor window"></td>
  </tr>
  <tr>
    <td align="center">Windows desktop workspace</td>
    <td align="center">Linux beta workspace</td>
  </tr>
</table>

<table>
  <tr>
    <td width="25%"><img src="docs/images/readme/iphone-editor-en.jpg" alt="RawLab on iPhone"></td>
    <td width="25%"><img src="docs/images/readme/ipad-editor-en.jpg" alt="RawLab on iPad"></td>
    <td width="25%"><img src="docs/images/readme/android-camera-import-en.jpg" alt="Wireless Sony camera import on Android"></td>
    <td width="25%"><img src="docs/images/readme/android-tether-en.jpg" alt="Wireless live-view tethering on Android"></td>
  </tr>
  <tr>
    <td align="center">iPhone editor</td>
    <td align="center">iPad split workspace</td>
    <td align="center">Sony Wi-Fi import (Android)</td>
    <td align="center">Wireless tethering (Android)</td>
  </tr>
</table>

## Download

| Platform | Requirements | Download |
| --- | --- | --- |
| macOS | macOS 14+ (HDR needs macOS 15+), Apple Silicon or Intel | [0.20.0](https://github.com/dancancer/RawLab/releases/tag/v0.20.0) · auto-updates |
| Windows | Windows 10 / 11, x64 | [0.20.1](https://github.com/dancancer/RawLab/releases/latest) · installer auto-updates |
| Android | Android 8.0+, ARM64 or x86_64 | [0.20.0](https://github.com/dancancer/RawLab/releases/tag/v0.20.0) (APK) |
| iPhone / iPad | iOS 18+ | [0.20.0](https://github.com/dancancer/RawLab/releases/tag/v0.20.0) (unsigned IPA, [sign it yourself](docs/guides/ios-installation.md)) |
| Linux beta | x86_64, glibc 2.39+ (Ubuntu 24.04, Debian 13, Fedora 43 or later) | [0.20.0](https://github.com/dancancer/RawLab/releases/tag/v0.20.0) (AppImage) · [known limits](docs/guides/installation.md#linux-beta) |

Mac builds use a self-signed certificate without Apple notarization, so macOS may ask you to allow the app once in **System Settings → Privacy & Security → Open Anyway**. AI Denoise, Select Subject (on Windows/Linux/Android), and Select Object download models on demand and require supported hardware graphics — see the [installation guide](docs/guides/installation.md) and [AI model installation guide](docs/guides/ai-model-installation.md) ([简体中文](docs/guides/ai-model-installation.zh-CN.md)).

## Privacy

All photo editing runs locally on your device. Anonymous usage statistics are opt-out and never collect photos, previews, filenames, paths, or EXIF ([details](docs/reference/rum-analytics.md)). Optional diagnostic logs are off by default, expire after 30 minutes, scrub local paths and filenames, and stay on your machine unless you export them ([details](docs/reference/diagnostic-logging.md)). Clients with automatic update checks query GitHub for new releases about once a day (this can be turned off); GitHub sees your IP address, and no photos, edits, or filenames are sent.

## For Developers

All five clients (SwiftUI/AppKit on macOS, SwiftUI on iOS/iPadOS, WPF on Windows, Jetpack Compose on Android, and Qt/QML on Linux) share one C++17 engine (`lutools`) with Metal, Direct3D 11, OpenGL ES 3.1, and CPU fallback backends, a versioned C ABI (`RFB1` TLV), and local SQLite WAL storage (`edits.db` / `presets.db`).

- **CLI & MCP**: `sony2fuji` CLI is bundled in the Mac (`"/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji"`), Windows (`sony2fuji.exe`), and Linux (`AppImage --cli`) desktop packages and supports `--recipe`, `--preview`, `--analyze`, `--auto-adjust`, and `--ai-denoise` with Edit JSON up to schema `v29` ([edit-json.md](lutools/docs/edit-json.md)); [`rawlab_mcp`](tools/mcp/README.md) exposes local read/render, GUI sync, and desktop takeover tools over stdio.
- **Specs & Docs**: [Documentation index](docs/README.md) · [User manual](docs/guides/user-manual.md) · [Color contract](lutools/docs/color-contract.md) · [RAW format support](docs/reference/raw-format-support.md) · [Roadmap (ZH)](docs/architecture/roadmap.md)

```bash
git clone https://github.com/dancancer/RawLab.git && cd RawLab
bash RawLabMac/build.sh                                                    # macOS
(cd RawLabAndroid && ./gradlew :app:assembleDebug)                         # Android
bash lutools/build.sh ios                                                  # iOS core, then open RawLab/RawLab.xcodeproj
./RawLabWindows/build.ps1 -Test                                            # Windows (PowerShell)
bash lutools/platform/linux/verify-headless.sh && bash RawLabLinux/build.sh  # Linux (beta)
```

Platform build guides: [macOS](RawLabMac/README.md) · [Windows](RawLabWindows/README.md) · [Android](RawLabAndroid/README.md) · [iOS](lutools/platform/ios/README.md) · [Linux (ZH)](RawLabLinux/README.md) · [Core & CLI](lutools/README.md).

**Contributing**: Branch from `development` and open PRs against `development` (Gitflow). See [AGENTS.md](AGENTS.md) and the [CI guide](docs/process/ci.md).

## License

Copyright (c) 2026 RawLab contributors. Original code is [GPL-3.0-only](LICENSE), with narrow GPLv3 section 7 exceptions ([Alibaba Cloud RUM SDK](LICENSE-ALIYUN-RUM-EXCEPTION) and [RawLab Official Modules](LICENSE-RAWLAB-ANALOG-EXCEPTION) covering RawLab's original code only). Third-party libraries, LUTs, AI models, and bundled assets keep their own licenses ([licensing and attribution](docs/reference/licensing.md)).

RawLab is independent and unaffiliated with Fujifilm, Sony, or other camera makers; film looks do not guarantee an exact match with in-camera JPEGs.
