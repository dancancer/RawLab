# RawLab User Manual (v0.19.0)

[English](user-manual.md) | [简体中文](user-manual.zh-CN.md) | [Interactive Online Manual (GitHub Pages)](https://dancancer.github.io/RawLab/en/) | [Official Website](https://raw-lab.io)

> Guide for **RawLab v0.19.0 (Build 41)** on macOS, Windows, iPhone, iPad, and Android, and for the Linux beta: quick start, supported formats, Processing v5, film looks, RawLab Analog darkroom & negative scan, color grading, Pro Scopes, AI denoise v2, local masks, snapshots, export privacy, wide-gamut export, Sony Wi-Fi tethering, workflows, settings, shortcuts, and CLI/MCP automation.

---

## Table of Contents

1. [Quick Start: Develop Your First RAW Photo in 5 Minutes](#1-quick-start-develop-your-first-raw-photo-in-5-minutes)
2. [Supported Formats & Platform Capabilities](#2-supported-formats--platform-capabilities)
3. [Download, Installation & First-Launch Approval](#3-download-installation--first-launch-approval)
4. [Workspaces, Fast Culling & Viewport Controls](#4-workspaces-fast-culling--viewport-controls)
5. [Film Looks, Master Recipes & Custom LUT/Profile Import](#5-film-looks-master-recipes--custom-lutprofile-import)
6. [Light & Color: Exposure, Curves & Precision Grading](#6-light--color-exposure-curves--precision-grading)
7. [Film Optics, Spatial Detail & Hardware GPU AI Denoise v2](#7-film-optics-spatial-detail--hardware-gpu-ai-denoise-v2)
8. [Local Masking & Spot Heal: Selective Finishing](#8-local-masking--spot-heal-selective-finishing)
9. [Crop, Geometry, Lens Correction & HDR Dual-Track Editing](#9-crop-geometry-lens-correction--hdr-dual-track-editing)
10. [Snapshots, Reference Split, Sampling & Inspection Overlays](#10-snapshots-reference-split-sampling--inspection-overlays)
11. [Presets, Selective Sync & Wide-Gamut Atomic Export](#11-presets-selective-sync--wide-gamut-atomic-export)
12. [Sony Wireless QR Import & Live-View Tethering](#12-sony-wireless-qr-import--live-view-tethering)
13. [Real-World Editing Workflows (Beginner · Intermediate · Advanced)](#13-real-world-editing-workflows-beginner--intermediate--advanced)
14. [Global Settings, Local Storage, Privacy & Troubleshooting](#14-global-settings-local-storage-privacy--troubleshooting)
15. [Desktop Keyboard Shortcuts](#15-desktop-keyboard-shortcuts)
16. [Advanced Reference: CLI & MCP Automation](#16-advanced-reference-cli--mcp-automation)

---

## 1. Quick Start: Develop Your First RAW Photo in 5 Minutes

<!-- manual-meta: id="quick-start" tag="Getting Started" difficulty="beginner" -->

RawLab is an offline, native RAW and HDR photo editor. Originals stay untouched on disk and nothing is uploaded.

### Five Steps to Your First Export

1. **Open a photo or folder**: Press `Cmd+O` (macOS) / `Ctrl+O` (Windows) or drop a folder into the window. Photos without saved edits start on **Processing v5 (`rawlab/5/standard`)**, whose basic sliders follow Lightroom at the same number; photos you already edited keep their version and look.
2. **Pick a starting look**: Open **Looks → Film** or **Master Recipes**, select a look, and tune **Strength (0–200%)**.
3. **Balance light and white balance**: Press `Cmd/Ctrl+U` for Auto Exposure, refine **Highlights** and **Shadows** under **Light**, and press `W` to sample neutral grey for White Balance.
4. **Compare against the original**: Hold `\` to flash Before, or press `Shift+Y` for a live split wipe.
5. **Export safely**: Press `Cmd/Ctrl+Shift+E` to export a color-managed JPEG (or HDR JPEG in HDR mode).

![RawLab for Mac main editing workspace with file browser, canvas, histogram, and inspector](../images/readme/hero-mac-en.jpg)
*Figure 1-1: RawLab for Mac Editing workspace — folder browser on the left, live canvas and histogram in the center, categorized inspector on the right.*

> **Tip**: Every adjustment auto-saves to your local SQLite edit library (`edits.db`). You can switch photos or quit anytime without losing progress.

---

## 2. Supported Formats & Platform Capabilities

<!-- manual-meta: id="overview-capabilities" tag="Getting Started" difficulty="beginner" -->

### Supported Inputs

- **Camera RAW**: Sony (including ARW6 / α7 V / α1 II), Fujifilm, Canon (including EOS R50 V / PowerShot V1 / R6 III), Nikon (including Nikon HE), Panasonic, Pentax, Hasselblad, DJI DNG, Apple ProRAW, lossy/JXL DNG, and cameras supported by LibRaw 0.22.2 ([RAW Format Support](../reference/raw-format-support.md)).
- **Sigma Foveon X3F**: Normal development with extended-linear highlight headroom and macOS one-click legacy retry across Sigma Classic (`DP1`/`DP1S`/`DP1X`/`DP2`/`DP2S`/`DP2X`/`SD9`/`SD10`/`SD14`/`SD15`), Merrill (including original `SD1`), and Quattro (`Polaroid x530` stays in Legacy mode), plus fast embedded previews ([X3F Rendering](../../lutools/docs/x3f-rendering.md)).
- **Phone HDR & Standard Photos**: Gain-map HDR JPEG/HEIF, plus SDR JPEG, 16-bit PNG, TIFF, and HEIF/HEIC.

### Cross-Platform Capability Matrix

| Capability | macOS (Apple Silicon) | macOS (Intel) | Windows (x64) | Android | iPhone / iPad |
| --- | --- | --- | --- | --- | --- |
| Processing v5 (`rawlab/5/standard`), DCP profiles, color science & curves | Yes | Yes | Yes | Yes | Yes |
| **RawLab Analog** physical darkroom (20 stocks, 22 diffusion presets, Negative Scan w/ 8 presets) | Yes (Metal) | Yes | Yes (D3D11) | Yes (GLES 3.1) | Yes (Metal) |
| Local `Mask Stack v1` & `Spot Heal v1` (SDR) | Yes (Metal) | Yes | Yes (D3D11) | Yes (GLES 3.1) | Yes (Metal) |
| **Select Subject** (makes an image mask, needs hardware acceleration) | Yes | Not tested | Yes (~82 MB model) | Yes (ARM64 only, ~82 MB model) | Yes |
| **Select Object** (box or clicks, makes an image mask, needs hardware acceleration) | macOS 14.4+ (~85 MB model) | **Not included** | Yes (~73 MB model) | Yes (ARM64 only, ~73 MB model) | Yes (~85 MB model) |
| Desktop Pro Scopes (Waveform / RGB Parade / Vectorscope + 4 curve probes) | Yes | Yes | Yes | Not included | Not included |
| Darkroom Assistant (local VLM / opt-in BYOK) & Local IPC Takeover | Yes (`0600` UDS) | Yes (`0600` UDS) | Yes (Named Pipe) | Reserved | Reserved |
| Hardware GPU acceleration (tiered VRAM planner & CPU fallback; up to 200 MP, 128 MP Android bitmap) | Metal | Metal | Direct3D 11 | OpenGL ES 3.1 | Metal |
| Hardware GPU AI Denoise v2 (on-demand) | Yes (Core ML, ~124 MB) | **Not included** | Yes (DirectML, ~249 MB) | Not included | Not included |
| Custom `.cube` / `.rlook` / `.dcp` / `.xmp` import | Yes | Yes | Yes | Yes | No file picker yet |
| Wide-gamut ICC export (`sRGB`/`P3`/`Adobe RGB`/`ProPhoto`), 16-bit TIFF, privacy toggles & JPEG size estimate | Yes | Yes | Yes | Yes | Yes |
| HDR editing & compatible export | macOS 15+ (HDR JPEG / HEIF) | macOS 15+ (HDR JPEG / HEIF) | Yes (HDR JPEG) | Yes (HDR JPEG) | iOS 18+ (HDR JPEG / HEIF) |
| Sony Wi-Fi import & live tethering | Experimental CLI | Experimental CLI | Not included | **Supported** | **Preview** |
| In-app automatic updates | Sparkle (EdDSA) | Sparkle (EdDSA) | Velopack Setup (P-256) | Manual APK | Manual re-signed IPA |

### Linux Beta Differences

The Linux beta is first published with 0.19.0. The tables in this manual do not cover it. To install it and see what is untested, go to [Section 3](#3-download-installation--first-launch-approval).

- **Phone HDR photos**: Photos with a gain map open, edit, and export as ordinary SDR photos, and the status bar shows `HDR → SDR`. PQ and HLG HEIF files do not open yet.
- **Not available yet**: HDR editing and HDR export; White Balance eyedropper, Auto Exposure, Camera Calibration, Point Color, Selective Color, and B&W Mixer; dragging on the photo to adjust HSL or the tone curve; DCP camera profiles; Pro Scopes, color sampling, Side-by-Side, Reference Split View, and the five visual overlays; named snapshots and Session History; Darkroom Assistant; importing `.cube` / `.rlook` / `.dcp` / `.xmp` files; importing or exporting adjustment JSON; PNG and DNG export; resuming a batch export or retrying single photos; diagnostic logging; and the Settings window. The Linux client collects no usage statistics.
- **Select Subject and Select Object**: Included; see [Section 8](#82-select-subject--select-object-automatic-masks). They need a graphics card with a Vulkan driver.
- **Star ratings**: Press `Alt+0` to `Alt+5`. `1` zooms to 100%, as on macOS and Windows. Press `?` to see all shortcuts.
- **Where your data is**: Edits, presets, and marks (stars, pick/reject flags, and color labels) are in `~/.local/share/RawLab/`, or in `$XDG_DATA_HOME/RawLab/` if `XDG_DATA_HOME` is set. Marks are in its `Marks` folder.
- **`.xmp` files**: Marks are not written next to your photos by default, but marks in existing `.xmp` files are read. To write new marks to `.xmp` files too, turn on **File → Also Save New Ratings and Labels to .xmp**.

---

## 3. Download, Installation & First-Launch Approval

<!-- manual-meta: id="installation" tag="Getting Started" difficulty="beginner" -->

Download official `0.19.0` packages and `SHA256SUMS.txt` from the [Official Download Page](https://raw-lab.io/download/) or [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest). See [Installation Guide](installation.md) for checksums and licenses.

### macOS (macOS 14+, macOS 15+ for HDR)

1. Download `RawLab-Mac-0.19.0-arm64.zip` (Apple Silicon) or `RawLab-Mac-0.19.0-x86_64.zip` (Intel).
2. Unzip and move `RawLab Mac.app` to a user-writable folder such as `/Applications`.
3. If blocked on first launch, open **System Settings → Privacy & Security** and click **Open Anyway**.

> **Note**: macOS builds use a fixed self-signed certificate with Sparkle EdDSA update signatures (not Apple-notarized), so one-time Gatekeeper approval is expected.

### Windows (Windows 10 / 11 x64)

1. **Recommended**: Run `RawLab.Desktop-stable-Setup.exe` for per-user install with P-256 signed auto-updates.
2. **Portable ZIP**: Extract `RawLab-Windows-0.19.0-x64.zip`, keep the entire folder intact, and launch `RawLab.exe` (manual updates).
3. If SmartScreen appears, click **More info → Run anyway**.

### Android (Android 8.0+, ARM64 / x86_64)

1. Download and install the release-signed `RawLab-Android-0.19.0.apk`.
2. Future release APKs share the same signing key for in-place upgrades.

> **Warning**: Release APKs cannot overwrite a locally compiled Debug APK. Export important edits first, uninstall the debug build, then install the release APK.

### iPhone / iPad (iOS 18+)

RawLab publishes an unsigned IPA (`RawLab-iOS-0.19.0-unsigned.ipa`). Follow the [iPhone Installation Guide](ios-installation.md) to sign and install it with your own Apple Account.

### Linux Beta (x86_64)

The Linux beta is first published with 0.19.0. Earlier releases have no Linux download.

**Systems**: a computer with a 64-bit Intel or AMD processor (x86_64) and glibc 2.39 or newer. It has been started on Ubuntu 24.04 and 26.04, Debian 13, and Fedora 43. Run `ldd --version` to see your glibc version.

**Not tested yet**:

- The app window has been tried only with software rendering, not yet on a real graphics card. AI denoise, Select Subject, and Select Object have been tested only on one NVIDIA card (Tesla T10). AMD graphics, Intel graphics, and computers with two graphics cards have not been tested.
- Select Object has not been tried on a Wayland desktop.
- AI denoise, Select Subject, and Select Object do not work when the computer has two graphics cards, unless you choose one. See the [AI Model Installation Guide](ai-model-installation.md#5-linux-beta).
- Camera import and tethering, over USB or Sony Wi-Fi, have not been tried with a real camera.

**Download and check**: get `RawLab-Linux-<version>-x86_64.AppImage` and `SHA256SUMS.txt` from the [latest release](https://github.com/dancancer/RawLab/releases/latest) and put them in the same folder. Open a terminal in that folder and run the command below. The AppImage line must end in `OK`.

```bash
sha256sum --check --ignore-missing SHA256SUMS.txt
```

**Start**: the first command allows the file to run and is needed only once.

```bash
chmod +x RawLab-Linux-*-x86_64.AppImage
./RawLab-Linux-*-x86_64.AppImage
```

If a message mentions FUSE, install the `fuse3` package. You can also add `--appimage-extract-and-run` to the start command; this leaves about 450 MB of unpacked files in `/tmp`.

**Add it to the application menu** (optional): run these commands in the download folder. They move RawLab to the `Applications` folder in your home folder and add a menu entry with an icon. If the entry does not appear after a few seconds, log out and in again.

```bash
mkdir -p ~/Applications ~/.local/share/applications ~/.local/share/icons/hicolor/256x256/apps
mv RawLab-Linux-*-x86_64.AppImage ~/Applications/RawLab.AppImage
~/Applications/RawLab.AppImage --appimage-extract 'io.raw_lab.RawLab.*'
sed "s|^Exec=rawlab|Exec=\"$HOME/Applications/RawLab.AppImage\"|" squashfs-root/io.raw_lab.RawLab.desktop > ~/.local/share/applications/io.raw_lab.RawLab.desktop
cp squashfs-root/io.raw_lab.RawLab.png ~/.local/share/icons/hicolor/256x256/apps/
rm -r squashfs-root
```

If you start RawLab with `--appimage-extract-and-run`, also add it to the `Exec=` line in `~/.local/share/applications/io.raw_lab.RawLab.desktop`, right after the closing quotation mark of the path.

**Updates**: RawLab automatically asks GitHub for a newer version, at most once in 24 hours. GitHub sees your IP address; no photos, edits, or file names are sent. When there is a new version, a notice appears at the right end of the menu bar, and clicking it opens the download page. RawLab never downloads or replaces itself: delete the old `SHA256SUMS.txt`, download the new AppImage and the new `SHA256SUMS.txt`, and check them as above; the line that ends in `OK` must name the new version. Then run the `chmod` command above and replace the old file with the new one. If RawLab is in the application menu, keep the name `RawLab.AppImage` so that the entry still works. If it is not, delete the old AppImage first; with both versions in one folder, the start command above opens the old one. To turn the check off, open **Help → About RawLab** and switch off **Automatically check for updates**.

**Your data**: edits, presets, marks, and downloaded AI models are in `~/.local/share/RawLab/`. Caches are in `~/.cache/RawLab/` and `~/.cache/rawlab/`. If you set `XDG_DATA_HOME` or `XDG_CACHE_HOME`, these folders are there instead. Photos imported from a camera go to `RawLab Imports` in your pictures folder unless you choose another folder.

**Remove it**: quit RawLab, then delete the program, its menu entry, and the caches. If you did not add it to the menu, delete the AppImage where you put it. If you ever started it with `--appimage-extract-and-run`, also delete the `appimage_extracted_*` folders in `/tmp`; other AppImages use the same names, so quit those first.

```bash
rm ~/Applications/RawLab.AppImage
rm ~/.local/share/applications/io.raw_lab.RawLab.desktop
rm ~/.local/share/icons/hicolor/256x256/apps/io.raw_lab.RawLab.png
rm -rf ~/.cache/RawLab ~/.cache/rawlab
```

> **Warning**: `~/.local/share/RawLab/` is not removed by these commands because it holds all your edits and presets. Delete it only if you no longer need them. Your photos are not in this folder.

---

## 4. Workspaces, Fast Culling & Viewport Controls

<!-- manual-meta: id="workspaces-ui" tag="Interface" difficulty="beginner" -->

Desktop RawLab separates **Selection**, **Editing**, and **Preview** modes by single-key shortcuts.

### Three Desktop Workspaces

1. **Selection Mode (`G`)**: Browse shoots in a thumbnail grid with **edited pencil badges** and rendered thumbnails (Windows adds bounded LRU caching and fast SMB pre-reads).
2. **Editing Mode (`D`)**: Folder browser on the left, canvas in the center, inspector on the right. Step photos with `←` / `→` and press `Tab` to toggle both sidebars.
3. **Preview Mode (`F`)**: Hides sidebars and toolbars for distraction-free review; press `F` or `Esc` to return.

![RawLab for Mac Selection workspace showing grid view and edited badges](../images/readme/mac-select-en.jpg)
*Figure 4-1: Selection workspace highlights edited frames with pencil markers and live effect thumbnails.*

![RawLab Windows native editing workspace with Master Recipes and live histogram](../images/readme/windows-editor-en.jpg)
*Figure 4-2: Native Windows workspace with Master Recipes, real-time histogram, and SMB thumbnail caching.*

### Viewport Zoom, Panning & Inspector Modes

- **Single-Click `Fit ↔ 100%`**: Click the canvas (or press `Z`) to zoom at your cursor clamped flush to image edges.
- **Hand Pan & Steps**: Hold **`Space`** or the middle mouse button and drag to pan; `Cmd/Ctrl+0` fits, `1` jumps to 100%, `+` / `-` steps zoom.
- **Three Inspector Expansion Modes** (**Settings → General → Inspector Expansion Mode**): **Exclusive** (one tool), **Category-Exclusive** (one category), or **Parallel** (multiple categories).
- **Context Menus**: Right-click canvas, filmstrip, or grid to copy/paste adjustments, apply current settings, export, or reveal on disk.

> **Note**: **Geometry & Lens**, **Local Masks**, **Spot Heal**, and **Quick Presets** stay canvas-exclusive when active, and only one canvas eyedropper runs at a time.

### Tablet & Phone Workspaces

- **iPad Landscape**: Automatic side-by-side layout pairing the canvas with a side inspector.
- **iPhone & Android**: Pinch-zoomable canvas with a two-level tool dock. Active tools open a dedicated **Apply / Cancel** workspace with dirty-exit protection.

![RawLab for iPad landscape split-view workspace](../images/readme/ipad-editor-en.jpg)
*Figure 4-3: iPad landscape workspace pairs a full canvas with side adjustment controls.*

![RawLab iPhone compact mobile editing interface](../images/readme/iphone-editor-en.jpg)
*Figure 4-4: Compact iPhone workspace keeps one-handed controls, live histogram, and instant compare within reach.*

![RawLab Android native editing interface](../images/manual/android-editor-en.jpg)
*Figure 4-5: Native Android Jetpack Compose editor shares the same tool categories and real-time color engine.*

---

## 5. Film Looks, Master Recipes & Custom LUT/Profile Import

<!-- manual-meta: id="looks-luts" tag="Color & Grading" difficulty="beginner" -->

Choosing a look or master recipe early anchors the color pipeline before fine-tuning exposure or masks.

### Applying 24 Bundled Looks & 13 Master Recipes

1. Open **Looks** and browse the **24 clean-room bundled looks** (`EKTAR 100 RawLab edition` plus 23 clean-room Kodak film looks such as Kodachrome, Portra, Ektar, Ektachrome, TRI-X, and T-MAX) or the **13 selectable parametric Master Recipes** (retuned for Processing v5; **CineStill 800T** is retired from the recipe list, while photos that already use it keep their exact look, and the `800T` stock in Film Simulation is unaffected).
2. Filter by category, keyword search, or **Recently Used**.
3. **Master recipes keep your base adjustments**: Applying or switching a master recipe keeps your **Exposure**, **Temperature**, **Tint**, **Highlights**, and **Shadows** sliders intact and layers the recipe on top while replacing style settings (curves, HSL, color grading, diffusion, or film simulation). Switching recipes does not accumulate changes; at `0%` strength the image equals your base adjustments alone, and removing a recipe leaves those five sliders untouched.
4. **Apply from Original**: The **Apply from Original** button at the top of the Master Recipes section resets those five base sliders to the original photo and applies the current recipe in one undo step. It is disabled when no recipe is active or all five sliders are already at their original values.
5. Adjust **Strength (0–200%)**: dial down (`40%–80%`) for subtle restraint or push past `100%` for stronger style contrast; any optical diffusion or film simulation included in a recipe scales with strength too.

> **Ordinary photos (JPEG / TIFF)**: You can adjust **Temperature** and **Tint** even while a master recipe is active.

![RawLab for Mac Looks panel with film simulations, search, strength slider, and custom LUT import](../images/manual/mac-look-en.jpg)
*Figure 5-1: Looks inspector combining bundled film looks, category filtering, search, 0–200% strength scaling, and `+` custom import.*

### RawLab Analog Physical Film Darkroom & Negative Scan

Since `0.18.0`, RawLab compiles the open-source (`GPL-3.0-only`) **RawLab Analog** spectral film darkroom directly into all four native clients, `sony2fuji` CLI, and `rawlab_mcp`, using offline spectral tables digitized from **23 manufacturer datasheets**:

1. **20 Spectral Emulsions & 10 Print/Viewing Profiles**:
   - **Color Negative (8)**: `Portra 160`, `Portra 400`, `Portra 800`, `Gold 200`, `Ektar 100`, `ColorPlus 200`, `800T Unbacked`, and `400D Unbacked`.
   - **Cinema Negative (4)**: `50D`, `200T`, `250D`, and `500T`.
   - **Reversal Slide (4)**: `Velvia 50`, `Velvia 100`, `Provia 100F`, and `Ektachrome 100` calibrated for D50 lightbox viewing.
   - **Silver-Gelatin B&W (4)**: `Tri-X 400`, `HP5 400`, `Delta 400`, and `Acros 100II` paired with Ilford Multigrade FB Classic paper.
   - Monotonic dye-density highlight roll-off holds across the full exposure range so direct sun discs and specular water reflections compress smoothly without magenta or pink inversion.
2. **Switch Output Mode: Optical Paper Print vs. Narrowband Negative Scan**:
   - **Paper Print** develops color and cinema negatives through optical print paper profiles (such as Kodak Endura Premier, Fujifilm Crystal Archive, Vision 2383, and Premier 2393) with characteristic S-curves and deep paper toes.
   - **Negative Scan** reads the same negative under narrowband `650 nm` (red), `545 nm` (green), and `450 nm` (blue) scanner light with adjustable bandwidth, **Auto Cast Balance** (orange mask removal), **Scan Exposure**, **Scan Contrast**, and **Cyan / Magenta / Yellow** filtration sliders.
   - Pick from **8 starting Negative Scan presets** for fast lab-scan baselines; nudging any slider automatically switches the preset state to **Custom** without losing your edits.

### Importing `.cube`, `.rlook`, `.dcp` & Read-Only `.xmp`

1. Choose **File → Import Look…** (or tap Import on mobile) to load `.cube` LUTs, `.rlook` compiled profiles ([Universal LUT Contract](../reference/formats/universal-lut.md), [Native DCP Look](../reference/formats/native-dcp-look.md)), or scene-linear **`.dcp` Camera Input Profiles** ([DCP Contract](../../lutools/docs/camera-input-profile.md)) for RAW Processing v4+.
2. Import **Adobe `.xmp` presets or Enhanced Profiles** one-way (read-only into `presets.db` / Look Library): RawLab imports parametric presets with `processing_version = 5`, maps basic sliders (Exposure, Contrast, Highlights, Shadows, Whites, Blacks, Clarity, Dehaze, Texture, Vibrance, Saturation), RAW Temperature/Tint, raster relative `IncrementalTemperature`/`IncrementalTint` (skipped with a notice when applied to RAW while keeping other fields; when both `Temperature` and `Incremental*` appear, `Temperature` is kept), HSL, Tone Curves, Color Grading, Calibration, Vignette, Grain, Sharpening, and Defringe, while skipping Adobe Camera Profiles, Adobe denoise (`LuminanceSmoothing`/`ColorNoiseReduction`), lens profiles/geometry/crop, masks, and Point Color—displaying an honest summary of mapped, approximate, and skipped fields with zero sidecar writeback.

> **Tip (Missing External Look Safeguard)**: If an external `.cube`, `.rlook`, or `.dcp` file is moved or deleted, RawLab opens the photo in a safe degraded mode with a banner rather than wiping edits, gating ambiguous preset/copy writes until restored.

---

## 6. Light & Color: Exposure, Curves & Precision Grading

<!-- manual-meta: id="light-color" tag="Color & Grading" difficulty="intermediate" -->

**Processing v5 (`rawlab/5/standard`)** is the default for new photos (RAW, JPEG, TIFF) without saved edits. It keeps the v4 RAW front end (noise-adaptive dual AAHD+VNG demosaic, optional front-end `raw_detail` capture sharpening, and scene-side `OkLCh_LMSReg` hue-preserving gamut compression) and updates the basic sliders:

- **Closer to Lightroom at the same numbers**: **Contrast**, **Highlights**, **Shadows**, **Dehaze**, **Vibrance**, **Texture**, and **Clarity** produce a look much closer to Lightroom at the same values (**Whites** and **Blacks** stay unchanged). Local masks use the same updated algorithms.
- **Ordinary photos (JPEG / TIFF)**: **Exposure**, **Temperature**, and **Tint** are updated too, with Temperature shown on a **`-100` to `100`** scale, and white balance remains adjustable while a master recipe is active.
- **Built-in DNG brightness correction and new-RAW defaults**: Processing v5 reads lens brightness corrections (`GainMap`) embedded in many drone, phone, and compact-camera DNGs for brighter, neutral corners (some drone DNGs open noticeably brighter). New RAWs (except Sigma X3F) start with mild color noise reduction (also available as the **Light** preset), and downscaled exports use area averaging for less grain. Photos you already edited stay on their saved version (`v1`–`v4`) and look unchanged.

### Light Controls & Tone Curve v2

1. **Core Dynamic Range**: **Exposure (±5 EV SDR / ±4 EV HDR)** (`Cmd/Ctrl+U` Auto), adaptive **Highlights / Shadows**, **Whites / Blacks / Contrast**, and **Capture Sharpening (`raw_detail`)** for supported Bayer/X-Trans RAWs.
2. **Tone Curve v2**: Switch between **Master RGB**, independent **R / G / B** channels, **Luminosity** curve, and **4-band Parametric Curves** with adjustable split points. Drag black/white **endpoints freely along X and Y**, or drag tones directly on the canvas.

![RawLab for Mac Light panel and Tone Curve v2 interactive graph](../images/manual/mac-light-curve-en.jpg)
*Figure 6-1: Desktop Light category and Tone Curve v2 with free endpoints, RGB/channel/Luminosity modes, 4-band parametric controls, and canvas targeting.*

![RawLab iPhone independent RGB channel tone curves](../images/readme/iphone-curve-en.jpg)
*Figure 6-2: Tone Curve v2 supports free endpoints and independent R/G/B channel curves on mobile.*

### Color Science Toolkit

- **White Balance & Eyedropper (`W`)**: Camera-space Temp/Tint for RAW; relative WB for SDR rasters. Press `W` and click a neutral surface.
- **Vibrance & Saturation**: Vibrance boosts muted tones while protecting skin.
- **HSL (8 Channels)**: Hue, Saturation, Luminance across 8 ranges with canvas drag targeting.
- **Point Color (up to 8 Swatches)**: Isolate specific canvas hues in a 3D HSB tolerance volume without shifting neighbors.
- **Selective Color**: 9 CMYK bands (Relative/Absolute).
- **Camera Calibration**: Root-pipeline Shadow Tint and R/G/B primary hue/saturation.
- **Color Grading v2**: Shadows, Midtones, Highlights, and Global wheels with luminance, **Blending**, and **Balance**.
- **Classic 8-Channel B&W Mixer**: Monochrome filter separation across 8 color channels.

![RawLab for Mac Point Color 8 swatches, Camera Calibration, and Selective Color](../images/readme/mac-point-color-en.jpg)
*Figure 6-3: Point Color, Camera Calibration, and Selective Color isolate accents while keeping stonework neutral.*

![RawLab for Mac Classic 8-channel B&W Mixer split comparison](../images/readme/mac-bw-mixer-en.jpg)
*Figure 6-4: Classic 8-Channel B&W Mixer with live split-wipe comparison.*

---

## 7. Film Optics, Spatial Detail & Hardware GPU AI Denoise v2

<!-- manual-meta: id="optics-detail-ai" tag="Color & Grading" difficulty="intermediate" -->

### Effects & Film Optics

1. **Micro-Contrast**: **Texture** (fine surface detail), **Clarity** (midtone contrast), **Dehaze** (atmospheric haze).
2. **Frame-Proportional Film-Base Red Halation**: Models red light passing through unbacked tungsten cinema emulsions and reflecting off the film base back into the red-sensitive layer. The spatial diffusion pyramid normalizes radius relative to the full frame so live previews and 24–60 MP exports match in halo scale across Metal, Direct3D 11, OpenGL ES 3.1, and CPU.
3. **Five Parametric Optical Diffusion Families (22 Presets)**: Trademark-free optical scatter filters covering **Shadow-Retaining Mist** (softens point highlights while preserving deep blacks), **Pure Veil Mist** (restrained atmospheric scatter), **Sparkle Highlight Veil** (tight flare around bright specular points), **Classic Soft Focus** (subtle spherical-aberration softness), and **Warm Edge Soft** (subtle amber edge glow), alongside classic **Bloom**.
4. **Datasheet-Anchored Silver Grain (8 Film Formats)**: Anchored to `48 μm` aperture datasheet granularity measurements with luminance, chroma, and density coupling across **`8mm`**, **`16mm`**, **`35mm`**, **`120`**, **`645`**, **`65mm`**, **`6×7`**, and **`4×5`** formats, plus classic `135`/`120` asymmetric grain controls.

![RawLab for Mac Film Optics showing Halation, Bloom, and Negative Asymmetric Grain](../images/readme/mac-film-optics-en.jpg)
*Figure 7-1: Halation, Bloom, and Negative Asymmetric Grain add analog light behavior.*

### Detail: Sharpening, Defringe & Denoise

- **Luminance Sharpening USM v2**: Sharpens luminance only; raise **Edge Masking** to protect skies and skin.
- **Defringe**: Removes purple/green chromatic aberration on RAW and raster photos.
- **Linear-Light Wavelet Denoise**: Luma, chroma, and coarse-blotch NR across all platforms; 1:1 ROI tiles reuse the global noise model.

![RawLab for Mac Luminance Sharpening USM v2 and Edge Mask comparison](../images/readme/mac-spatial-detail-en.jpg)
*Figure 7-2: Luminance USM v2 with Edge Masking sharpens edges without amplifying sky noise.*

### Hardware GPU AI Denoise v2 (`Fast` Ansel + `Quality` DualDn RAW + NAFNet)

For high-ISO scenes, Apple Silicon Macs (Core ML) and Windows x64 PCs (DirectML/D3D12) support dual-mode **AI Denoise v2**:

1. Open **Detail → Denoise** (or **Settings → Performance & AI**).
2. Click **Download Model** on first use (**~124 MB** on macOS, **~249 MB** on Windows) and wait for SHA-256 verification. For slow/offline networks or mirror installation, see the [AI Model Installation Guide](ai-model-installation.md).
3. Pick **`Fast`** (Ansel) for speed/lower VRAM or **`Quality`** (DualDn RAW + NAFNet) for maximum detail recovery, and blend from **0–100%**. Photos with very little noise (roughly below ISO 1400 on a full-frame camera) use the `Fast` model in both modes, because the `Quality` model discolours smooth areas such as sky when there is almost no noise.

![RawLab for Mac Detail Denoise panel with Hardware GPU AI Denoise and Linear-Light Wavelet controls](../images/manual/mac-denoise-en.jpg)
*Figure 7-3: Detail Denoise panel integrating on-demand hardware GPU AI Denoise v2 alongside linear-light wavelet controls.*

> **Note**:
> - Weights are downloaded on demand and can be deleted anytime under **Settings → Performance & AI**.
> - AI Denoise v2 runs **strictly on hardware GPUs** with no CPU neural fallback (excluded on Intel Macs and mobile).
> - The **Linux beta** uses the Windows model package. Open **View → AI Denoise Model Package…** to download or delete it; for its limits, see the [AI Model Installation Guide](ai-model-installation.md#5-linux-beta).
> - The **Ansel / DualDn / NAFNet** models carry separate **noncommercial use only** licenses; see [Licensing & Attribution](../reference/licensing.md).

---

## 8. Local Masking & Spot Heal: Selective Finishing

<!-- manual-meta: id="local-edits" tag="Local Finishing" difficulty="intermediate" -->

> **Note**: **Local Masks (`Mask Stack v1`)** and **Spot Heal / Clone (`Spot Heal v1`)** apply to **SDR editing only** and are rejected on HDR targets.

### 8.1 Non-Destructive Local Masking (`Mask Stack v1`)

1. Press **`M`** (**Linear Gradient**), **`Shift+M`** (**Radial Gradient**), or **`K`** (**Edge-Aware Brush** with `Auto Mask`, Density, Flow, Erase), or add **Luminance Range**, **Color Range**, and **Low-Sat Protect** inside **Local** (up to **16 layers × 16 sub-components**).
2. Combine sub-components with **Add / Subtract / Intersect / Invert**.
3. Press **`O`** to toggle the view-only **magenta mask overlay** (never exported).
4. Press `[` / `]` for brush size and `Shift+[` / `Shift+]` for ±5% feather.
5. Tune **16 local operators** (Exposure, Temp, Tint, Dehaze, Highlights, Shadows, Whites, Blacks, Contrast, free-endpoint Tone Curve, Hue Shift, Saturation, Local Denoise, Clarity, Texture, Sharpening).

![RawLab for Mac Local Masks Mask Stack v1 with linear gradient handle, real magenta overlay, and layer stack](../images/manual/mac-local-masks-en.jpg)
*Figure 8-1: Mask Stack v1 workspace showing linear gradient handles, magenta mask overlay, boolean stack (up to 16×16), and 16 local operators.*

> **Tip**: Masks live in uncropped normalized source coordinates, so they stay aligned if you rotate, straighten, correct perspective, or re-crop later.

### 8.2 Select Subject & Select Object: Automatic Masks

Both buttons are at the top of the **Local Masks** panel (**Masks** on Android). Detection runs on your device and never uploads the photo. The result is an ordinary mask layer that one Undo removes.

**Select Subject**: one click selects the most obvious subject of the photo.

1. Click **Select Subject**. On Windows, the Linux beta, and Android, the first use asks you to download a model (~82 MB); click **Download and Select**. Mac, iPhone, and iPad use the detection built into the system and need no download.
2. A layer named “Subject” appears, and the magenta area shows what is selected. Change it with the local adjustment sliders.
3. On Android you can choose the detail level beside the button: **Fast**, **Balanced** (default), or **Detailed**. More detail gives better edges but is slower and uses more memory; each level is a separate download. Windows and Linux start with the finest level and step down when graphics memory is short, which may need another model download.

**Select Object**: you decide what to select.

1. Click **Select Object**. On first use, click **Download Models** (~85 MB on Mac, iPhone, and iPad; ~73 MB on Windows, the Linux beta, and Android).
2. Drag a box closely around the whole object, or click the object.
3. Keep clicking to correct it: click a missed area to add it, or an extra area to remove it. Clicking an existing marker deletes it; drawing a new box starts over.
4. To take back a step, click **Step Back**, or press `Cmd/Ctrl+Z` on the desktop.
5. When you pause, RawLab refines the edges by itself. **Done** (or Return/Enter on the desktop) creates a layer named “Object”; **Cancel** (`Esc` on the desktop) drops the selection. On Android, refining the edges can take more than ten seconds.

> **Moving the photo while zoomed in**: In Select Object, one finger or the left button draws and clicks. On the desktop, hold the space bar or the middle mouse button and drag, or slide two fingers on a Mac trackpad; on phones and tablets, drag with two fingers. A tip above the photo says so when the tool opens; **Don’t Show Again** turns it off for good.

**Correct the selection with the brush**

1. Select the **Image Mask** component of the layer and paint on the photo: **Paint** adds to the selection, **Erase** removes from it. Windows has only an **Erase** checkbox; leave it off to paint.
2. Soften the edge with **Edge Feather** (0–100%).
3. Strokes are kept in separate brush components, so the detected selection itself stays unchanged. With a brush component selected, erasing only affects what that brush painted.

> **Note**:
> - Detection uses hardware acceleration only and never falls back to the processor. Select Object needs an Apple Silicon Mac with macOS 14.4 or newer; Windows needs a hardware graphics card with Direct3D 12; Linux needs a Vulkan driver; Android needs an ARM64 device with a supported graphics chip. On unsupported devices Android hides the buttons, and the other platforms say that the feature is not supported.
> - If you change lens correction after making a mask, the mask may no longer fit. When you see “The photo settings changed”, select again.
> - Version 0.18.5 and earlier cannot read edits that contain an image mask.
> - For the size and removal of the models, see [section 6 of the AI Model Installation Guide](ai-model-installation.md#6-models-for-select-subject--select-object).

### 8.3 Spot Heal & Clone (`Spot Heal / Clone v1`)

1. Press **`Q`** or open **Local → Spot Heal** (up to **128 items** per photo).
2. Size with `[` / `]` and feather with `Shift+[` / `Shift+]`.
3. **Click** for a **Circle** spot or **click-and-drag** for a **Stroke** capsule.
4. Choose **Heal** (gradient-matched texture blend) or **Clone** (direct pixel copy). **Auto** finds nearby matching texture off the UI thread; drag the source ring anytime to switch to **Manual**.

![RawLab for Mac Spot Heal and Clone v1 with capsule stroke, circle spot, and draggable source ring](../images/manual/mac-spot-heal-en.jpg)
*Figure 8-2: Spot Heal / Clone v1 workspace with stroke capsule, circle stamp, draggable manual source anchor, and Heal/Clone controls.*

> **Tip**: Spot Heal executes before looks, curves, and local masks, so healed areas inherit your full grade seamlessly.

---

## 9. Crop, Geometry, Lens Correction & HDR Dual-Track Editing

<!-- manual-meta: id="geometry-hdr" tag="Local Finishing" difficulty="intermediate" -->

### 9.1 Crop, Straighten, Perspective & Lens Correction

1. Press **`R`** or open **Geometry & Lens** to enter the geometry draft mode.
2. Crop freely or lock aspect ratios (`3:2`, `4:3`, `16:9`, `1:1`), straighten horizons (`±45°`), flip H/V, and correct H/V perspective.
3. Enable **Lens Correction** (Lensfun profiles for Distortion, TCA, Vignetting, Auto-Crop; RAW-only for SDR desktop, RAW + raster on mobile; see [Lens Correction Reference](../reference/platforms/lens-correction.md)).
4. Click **Apply** or **Cancel** (`Esc`).

![RawLab for Mac Geometry and Lens exclusive draft workspace with rule-of-thirds crop grid and Apply/Cancel bar](../images/manual/mac-geometry-en.jpg)
*Figure 9-1: Press `R` to enter Geometry & Lens draft mode with rule-of-thirds crop grid, straighten slider, lens tabs, and Cancel/Apply bar.*

### 9.2 HDR Dual-Track Editing & SDR Fallback

On supported systems (macOS 15+, iOS 18+, Windows FP16, Android API 34+), gain-map HDR JPEG/HEIF, Camera RAW HDR v4, and Apple ProRAW support HDR editing:

1. Switching to **HDR Mode** keeps **separate HDR and SDR edit tracks** per photo.
2. **HDR Rendition** unlocks **HDR Peak Limit (0–6 EV)** and **SDR Base Exposure / Contrast / Saturation** for SDR fallback displays.
3. Press `Cmd/Ctrl+Shift+E` to export gain-map **HDR JPEG**, **HDR HEIF** (supported macOS/iOS), or an explicit SDR deliverable.

---

## 10. Snapshots, Reference Split, Sampling & Inspection Overlays

<!-- manual-meta: id="inspection-compare" tag="Interface" difficulty="intermediate" -->

All comparison modes, snapshots, focus overlays, and visual analyzers are strictly **non-destructive** and never alter exported pixels.

![RawLab for Mac Before/After split-wipe comparison](../images/readme/mac-compare-en.jpg)
*Figure 10-1: Press `Shift+Y` to drag a live split divider and compare edits in place.*

![RawLab for Mac Quantitative Sampling Monitor with pinned RGB/HSB anchors and histogram cursor](../images/manual/mac-inspect-en.jpg)
*Figure 10-2: Quantitative Sampling Monitor with pinned anchors #1 and #2 showing exact before/after RGB & HSB readouts synchronized with the histogram luma cursor.*

### Comparison, Snapshots & Focus Inspection

| Inspection Tool | Desktop Shortcut / Access | When to Use It |
| --- | --- | --- |
| **Hold Before** | Hold `\` | Briefly flash the neutral unedited image |
| **Side-by-Side / Split-Wipe** | `Y` / `Shift+Y` | Evaluate broad balance or pixel-level detail alignment |
| **Named Edit Snapshots** | Snapshots panel (`edits.db` v2) | Save unlimited SDR/HDR checkpoints with single-step Undo restore |
| **Reference Split View** | Compare → Reference | Compare Side-by-Side or Wipe against a snapshot, folder photo, or external reference with dual histograms and `RGB + HSB` vector crosshairs |
| **RAW Focus Point Overlay** | View / Toolbar Focus toggle | View-only LibRaw `0.22.2` AF point / `AFInfo` / `SubjectArea` box aligned through geometry (honest notice on manual focus) |
| **Clipping Warnings** | `J` | Highlight blown whites and crushed blacks |
| **50% Neutral Gray Rest Layer** | `Shift+G` | Reset eye white-balance adaptation during long grading sessions |
| **Photo Info Overlay** | `I` | Cycle camera, lens, exposure metadata, and dimensions |
| **Histogram & RGB/HSB Sampling** | View → Histogram / Canvas Probe | Read live `RGB + HSB`, histogram luma cursor, and pin up to **4 geometry-tracking anchors** |
| **Desktop Pro Scopes (macOS & Windows)** | Pro Scopes panel | Live **Waveform**, **RGB Parade**, and **Vectorscope** synced with up to **4 pinned Tone Curve probes** to inspect channel separation, highlight roll-off, and skin/chroma vectors |
| **Five Visual Overlays** | Inspection Menu | Value Sketch, Warm/Cool B&W Contrast, Oversaturation Heatmap, Skin Hue Amplifier, and 50% Neutral Gray |

### Desktop Pro Scopes & 4-Anchor Tone Curve Probes

On **macOS** and **Windows**, open the **Pro Scopes** panel to monitor **Waveform** (horizontal luminance distribution), **RGB Parade** (side-by-side red, green, and blue channel balance), and **Vectorscope** (hue angle and chroma saturation). Pin up to **4 sample anchors** directly on the canvas; as you shape **Tone Curve v2**, all four probes track luminance and RGB separation live so highlight roll-off and neutral stonework stay quantitatively verified.

---

## 11. Presets, Selective Sync & Wide-Gamut Atomic Export

<!-- manual-meta: id="presets-batch-export" tag="Tethering & Export" difficulty="beginner" -->

### Presets & Selective Copy/Paste

1. **Quick & My Presets**: Save favorite grades (or imported `.xmp` presets) for one-click reuse.
2. **Selective Copy & Paste**: Press `Cmd/Ctrl+Shift+C`, review per-category parameter counts, and press `Cmd/Ctrl+Shift+V` on target photos. `local_masks` and `spot_heal` stay **unchecked by default** so local strokes never spill accidentally.
3. **JSON & History**: Use **Edit → Export / Import Adjustment JSON…**, Undo (`Cmd/Ctrl+Z`), Redo (`Cmd/Ctrl+Shift+Z`), **Session History**, or Reset (`Cmd/Ctrl+Shift+R`).

![RawLab for Mac Selective Copy Adjustments dialog with opt-in Local Masks and Spot Heal checkboxes](../images/manual/mac-copy-adjustments-en.jpg)
*Figure 11-1: Selective Copy Adjustments (`Cmd/Ctrl+Shift+C`) previews per-category field counts while keeping Local Masks and Spot Heal unchecked by default.*

### Resumable Batch Export & Wide-Gamut Output Formats

1. Multi-select in **Selection Mode (`G`)** or open **File → Batch Edit… / Batch Export…**.
2. RawLab **freezes each photo's parameters and look copy** at launch, runs concurrently in the background, and supports cancellation or per-item retry.

| Format | Best For & Color Guarantees |
| --- | --- |
| **JPEG (8-bit)** | Deterministic 8-bit dithering with embedded ICC (`sRGB`, `Display P3`, `Adobe RGB (1998)`, or `ProPhoto RGB`) |
| **16-bit Integer RGB PNG** | Lossless 16-bit precision with real ICC embedding (`iCCP`) |
| **16-bit Lossless TIFF** | Uncompressed-quality 16-bit archival TIFF with **`Deflate` (ZIP)** or **`Legacy` LZW** compression (`< 4 GiB` Classic TIFF guard) and ICC embedding |
| **16-bit Rendered DNG** | Linear rendered DNG with embedded preview ([Color Contract](../../lutools/docs/color-contract.md#rendered-dng)) |
| **HDR JPEG / HDR HEIF** | Preserves HDR gain maps (HDR HEIF on supported macOS/iOS) with SDR fallback |

> **Tip**: Export at original resolution or a target long edge with post-resize **Output Sharpening** (`Off` / `Low` / `Standard` / `High`). Every export preserves EXIF/XMP metadata and stages through a temporary file for atomic replacement.

### Export Privacy Controls & Live JPEG Size Estimation

All four native clients ship privacy-by-default export controls and live file-size sizing:

1. **Strip GPS & Serial Numbers by Default**: Exported JPEG, PNG, and TIFF files strip GPS coordinates and camera/lens serial/owner tags by default. Enable **Include Location** or **Include Serial Numbers** explicitly per export when needed (Android also preserves EXIF `0xA435` `LensSerialNumber` when enabled).
2. **JPEG Quality (`1–100`) & Live Size Estimate**: Drag the JPEG quality slider from `1` to `100` to see an asynchronous native estimate of the final encoded file size before writing to disk. Android also uses a compact unified export format selector.

---

## 12. Sony Wireless QR Import & Live-View Tethering

<!-- manual-meta: id="sony-wifi" tag="Tethering & Export" difficulty="intermediate" -->

Transfer RAWs straight from a Sony camera to your phone without a card reader, or tether live view on location.

> **Platform Status**: **Officially supported on Android** (verified on α7C II fw 2.00 and ZV-E10); **Preview on iOS** (untested on physical camera hardware; see [0.18.0 Release Notes](../releases/v0.18/v0.18.0.md) and [0.17.0 Release Notes](../releases/v0.17/v0.17.0.md)).

### Step 1: Pair via QR Code

1. Open the Sony camera's smartphone transfer / Wi-Fi pairing QR screen.
2. Open **Camera Import / Tethering** in RawLab mobile and scan the QR code to join the hotspot.
3. For cameras requiring **SSH Access Authentication** (e.g. α7C II / α7 V), enter credentials once when prompted (Android enforces single-attempt lockout protection).

### Step 2: Dual-Slot & Incremental Import

1. Switch between **Slot 1** and **Slot 2** to browse RAW and JPEG thumbnails.
2. Previously imported files are tracked automatically so reconnecting resumes incrementally without duplicates; optional JPEG resize speeds up social previews.

![Android Sony wireless camera import screen](../images/readme/android-camera-import-en.jpg)
*Figure 12-1: Browse dual camera slots and import RAW or resized JPEG files incrementally on Android.*

### Step 3: Live-View Wireless Tethering

1. Switch to **Live Tethering** to stream live view onto your phone.
2. **Tap anywhere on the preview to focus**, adjust focus area and shooting parameters, fire the shutter remotely, and pull shots straight into RawLab.

![Android Sony live-view wireless tethering screen](../images/readme/android-tether-en.jpg)
*Figure 12-2: Live-view framing, touch autofocus, and remote shutter release over camera Wi-Fi.*

---

## 13. Real-World Editing Workflows (Beginner · Intermediate · Advanced)

<!-- manual-meta: id="workflows-examples" tag="Workflows" difficulty="intermediate" -->

Eight end-to-end recipes scaled from quick edits to multi-stage finishing.

### Workflow 1: 5-Minute Travel RAW to Film Look (Beginner)

**Goal**: Turn a flat street RAW into a crisp film-styled JPEG.

1. Press `D` to open the photo, pick `Kodak Ektar 100` or `Kodak Kodachrome 64` under **Looks → Film**, and set **Strength** to `85%`.
2. Press `Cmd/Ctrl+U` for Auto Exposure, pull **Highlights** to `-35`, and lift **Shadows** to `+25`.
3. Under **Effects → Grain**, pick `135` at `18%`.
4. Hold `\` to verify, then press `Cmd/Ctrl+Shift+E` to export.

### Workflow 2: Sync a 20-Shot Sequence & Batch Export (Beginner)

**Goal**: Unify 20 frames from one location without copying photo-specific local edits.

1. Finish photo #1, press `Cmd/Ctrl+Shift+C`, verify **Looks / Light / Color / Effects** are checked (`local_masks` and `spot_heal` stay unchecked), and copy.
2. Press `G` for Selection Mode, select the other 19 frames, right-click, and **Paste Adjustments**.
3. Select all 20 frames, open **File → Batch Export…**, set `2560 px` long edge + **Standard** output sharpening, and export in the background.

### Workflow 3: Architectural Finishing with Local Masks + Spot Heal (Intermediate)

**Goal**: Remove a distant crane, darken a bright sky, and revive foreground foliage without tinting white clouds.

1. **Remove distractions**: Press `Q` (**Spot Heal**, `Heal` mode), size with `[` / `]`, and paint a capsule stroke over the crane (drag the source ring to clean sky if needed).
2. **Shape the sky**: Press `M` for a **Linear Gradient**, verify with `O` magenta overlay, Subtract any spire using the `Auto Mask` brush (`K`), and set `-0.6 EV` + `+15` dehaze.
3. **Target foliage**: Add a **Color Range** mask on foreground greenery, enable **Low-Sat Protect** to keep clouds neutral, and tune local hue/saturation.
4. Press `Shift+Y` to sweep the split divider before exporting.

![Mask Stack v1 before and after real photo comparison on Seville Cathedral](../images/manual/workflow-mask-en.jpg)
*Figure 13-1: Workflow 3 Mask Stack v1 proof — local masking recovers sky depth and stone contrast without global clipping.*

![Spot Heal v1 2.2x loupe before and after comparison removing background crane](../images/manual/workflow-heal-en.jpg)
*Figure 13-2: Workflow 3 Spot Heal 2.2× loupe proof — removes the distant bridge crane cleanly while preserving masonry and sky.*

### Workflow 4: Night Atmosphere — Halation or Classic B&W (Intermediate)

**Goal**: Trade harsh digital contrast for cinema halation or silver-gelatin monochrome.

- **Cinema Color**:
  1. Pick a rich negative look or master recipe and drop **Highlights** to `-45`.
  2. Set **Halation** (`40–65`), **Bloom** (`20–30`), and `135` Grain.
  3. Add cool cyan Shadows and warm amber Highlights in **Color Grading v2**.
- **Classic B&W**:
  1. Enable **Classic 8-Channel B&W Mixer**.
  2. Drop **Blue / Aqua** (`-40`) for dark skies and lift **Orange / Yellow** (`+30`) for warm facades.
  3. Nudge the left black endpoint upward in **Tone Curve v2** for soft blacks.

### Workflow 5: On-Location Sony QR Import on Android (Intermediate)

**Goal**: Deliver 3 graded photos straight from camera on location.

1. Scan your Sony camera's Wi-Fi QR code inside RawLab on Android.
2. Browse the RAW slot and import your 3 picks (incremental resume handles drops).
3. Apply a master recipe, refine WB and Tone Curve, and export full-quality JPEGs.

### Workflow 6: ISO 6400 Low-Light Rescue with AI Denoise v2 & Point Color (Advanced)

**Goal**: Clear heavy ISO 6400 chroma noise while keeping sharp windows and neutralizing mixed neon casts.

1. **AI Denoise v2**: On Apple Silicon Mac or Windows DirectML, run `Quality` (DualDn RAW + NAFNet) or `Fast` (Ansel) at `75%` blend; press `1` and pan with `Space` to verify sky and window grids.
2. **Edge-Masked Sharpening**: Raise **USM v2** with **Edge Masking** at ~`70%` so sharpening skips clean sky.
3. **Neutralize Casts**: Use **Point Color** swatches to clean magenta/green casts; press `Shift+G` for a 3-second 50% neutral gray eye reset.
4. Export a **16-bit lossless TIFF** (Deflate) or **Display P3 / sRGB** deliverable.

![ISO 6400 night skyline 2.2x loupe comparison before and after Core ML AI Denoise](../images/manual/workflow-denoise-en.jpg)
*Figure 13-3: Workflow 6 ISO 6400 2.2× loupe proof — hardware GPU AI denoise removes chroma noise while keeping window lines crisp.*

### Workflow 7: Dual-Track HDR Sunset & CLI Batching (Advanced)

**Goal**: Balance HDR highlights and SDR fallback, or batch hundreds of RAWs via CLI.

- **Dual-Track HDR**:
  1. Grade the photo in **HDR Mode**.
  2. Tune **HDR Peak Limit** and **SDR Base Exposure / Contrast** under **HDR Rendition**.
  3. Export **HDR JPEG** (or **HDR HEIF** on macOS/iOS).
- **Scripted CLI**: Export Edit JSON from desktop and render headlessly with `sony2fuji` (Section 16).

### Workflow 8: Physical Film Darkroom, Negative Scan & Darkroom Assistant (Intermediate)

**Goal**: Compare Optical Paper Print vs. Narrowband Negative Scan on a calibrated RAW, or run the desktop Darkroom Assistant safely from an unedited `0 EV` RAW.

- **Physical Film Darkroom & Negative Scan**:
  1. Calibrate baseline exposure, white balance, and horizon first so analog density responds predictably.
  2. Enable **RawLab Analog**, select `Portra 400` or `800T Unbacked`, and choose your film format (`35mm`, `120`, etc.).
  3. Toggle **Output Mode** between **Paper Print** (e.g. `Endura Premier`) and **Negative Scan**, try one of the **8 starting presets**, then nudge **Scan Exposure**, **Contrast**, or **CMY filtration** (the preset switches to **Custom** automatically).
  4. For night scenes, add **Film-Base Halation** or a **Shadow-Retaining Mist / Sparkle Highlight Veil** diffusion preset and check **Pro Scopes** on desktop.
- **Desktop Darkroom Assistant (macOS & Windows)**:
  1. Start from an unedited `0 EV` RAW and pin up to 3–4 canvas anchors on key highlight, subject, and shadow regions.
  2. Open **Darkroom Assistant**, enter your grading goal, and click **Generate Plan**. RawLab automatically saves a **0 EV baseline undo snapshot** before touching any slider.
  3. Watch the live step-by-step reasoning trace (tone → color → film texture) in zero-write preview; large exposure or shadow jumps prompt for confirmation, conflicting sliders lock safely, and **Stop** returns immediate control at any moment.
  4. Review with the `50/50` split compare, then **Apply** (retaining one-click Undo back to `0 EV`).

---

## 14. Global Settings, Local Storage, Privacy & Troubleshooting

<!-- manual-meta: id="settings-troubleshooting" tag="Settings & Help" difficulty="beginner" -->

### Five Unified Settings Categories (`Cmd+,` / `Ctrl+,`)

1. **General**: 6 UI languages (`zh-Hans`, `en`, `ja`, `de`, `es`, `fr`), desktop **Inspector Expansion Mode**, and **Photo Margins** (off by default).
2. **Performance & AI**:
   - **Rendering Acceleration**: **GPU Auto** (default, safe CPU fallback), **Force GPU** (strict diagnostics), or **CPU Only**.
   - **AI Denoise Model Management**: Download `rawlab-ai-denoise-v2` on demand, inspect noncommercial licenses, or click **Delete downloaded model** to reclaim ~124 MB (macOS) / ~249 MB (Windows).
   - **Select Subject Models** / **Select Object Model**: See the space they use, or click **Remove Downloaded Models**. The Mac has only the Select Object model. On iPhone and iPad this is directly in **Settings**, on Android as one entry for both in **Settings → Storage & Cache**, and in the Linux beta in **View → AI Denoise Model Package…**.
3. **Storage & Cache**: Clear edited thumbnail caches without touching originals, edits, presets, or imported looks.
4. **Privacy & Updates**:
   - **Anonymous Usage Analytics (RUM)**: Opt-out anytime; never collects pixels, previews, filenames, paths, or EXIF ([RUM Contract](../reference/rum-analytics.md)).
   - **Diagnostic Logging**: **Off by default**; 30-minute lease redacting local paths and media filenames ([Diagnostic Logging Contract](../reference/diagnostic-logging.md)).
   - **Software Updates (Desktop)**: Auto-checks on by default; optional install on quit.
5. **Smart Assistant (Desktop; reserved on mobile)**:
   - **Darkroom Assistant**: Connects to local offline VLM servers (**Ollama** or **LM Studio**) by default so RAW photos and previews never leave your machine. Optional BYOK cloud providers require explicit upload confirmation and store API keys in the OS keychain.
   - **External Agent Takeover (`agent-ipc-v1`)**: Runs strictly over local `0600`-permission Unix domain sockets (macOS) or current-user Named Pipes (Windows) with zero TCP ports, first-session consent prompt, zero-write preview proposals, and instant Stop/Undo (`user_revoked`).

![RawLab for Mac unified 5-tab Global Settings window showing Performance and AI controls](../images/manual/mac-settings-en.jpg)
*Figure 14-1: Press `Cmd+,` (or `Ctrl+,` on Windows) to open unified Global Settings across General, Performance & AI, Storage & Cache, Privacy & Updates, and Smart Assistant.*

### Local Data Storage

Edits, named snapshots, and presets are stored locally in SQLite 3.54.1 WAL databases (`edits.db` `schema_version = 2` and `presets.db`):
- **macOS**: `~/Library/Application Support/RawLab/`
- **Windows**: `%LOCALAPPDATA%\RawLab\`
- **Android / iOS**: App private sandbox storage

**Daily Automatic Backups & Corruption Recovery**: RawLab creates up to one background daily backup of your edit and preset libraries inside each store's `Backups/` folder (`Edits/Backups/edits-YYYY-MM-DD.db` and `Presets/Backups/presets-YYYY-MM-DD.db`). Empty libraries and libraries unchanged since the previous backup are skipped, and the 10 most recent distinct backups are kept per library (older ones are pruned automatically). If `edits.db` is damaged when opened, RawLab preserves the damaged file as `edits.db.corrupt-*` in the same folder, restores from the newest verified backup without modifying the original backup file, and shows a notice; if no usable backup is found, it creates a fresh empty library and notifies you.

> **Note**: Edit JSON recipes always emit the lowest compatible `schema_version` needed for active features (`raw_detail` v23, wide-gamut/TIFF export v24, DCP `input_profile` v25, Analog negative scan v26, Capture Sharpening v2 v27, image masks v28, and preview-matched exposure baseline v29). RawLab `0.19.2` and older cannot read Processing `v5` edits or presets or format `6` master recipes; Linux `0.19.0`–`0.19.2` clamps Processing `v5` back to `4` on save, so upgrade shared devices together.

### Troubleshooting Matrix

| Symptom | Likely Cause | Fix |
| --- | --- | --- |
| macOS blocks first launch ("unidentified developer") | Self-signed release build without Apple notarization | **System Settings → Privacy & Security → Open Anyway** |
| Windows SmartScreen warning | Release installer lacks commercial Authenticode | **More info → Run anyway** (auto-updates verify P-256 signatures) |
| AI Denoise missing or disabled | Intel Mac, mobile, missing model download, or non-DirectML GPU | Requires Apple Silicon Mac or Windows x64 DirectML GPU; download weights in **Settings → Performance & AI** or follow the [AI Model Installation Guide](ai-model-installation.md). On Linux, see [its section 5](ai-model-installation.md#5-linux-beta) |
| "Select Subject is not supported on this device" (on a Mac "… on this Mac") or "Select Object is not supported on this device", or the buttons are missing on Android | No usable hardware graphics, or the system is too old; Intel Macs do not include Select Object | Check the requirements in [8.2](#82-select-subject--select-object-automatic-masks) and update the graphics driver, or use the brush, gradients, or range masks. On a Linux computer with two graphics cards, choose one as described in [section 5 of the AI Model Installation Guide](ai-model-installation.md#5-linux-beta) |
| The model download for Select Subject or Select Object does not finish | Connection lost, GitHub not reachable, or not enough storage | Check the connection and free space, then click download again; it continues where it stopped. If the model isn’t available right now, try later or update RawLab |
| "There isn’t enough free memory" in Select Subject or Select Object | Other apps use the memory or graphics memory | Close some apps and try again; on Android, set Select Subject to **Balanced** or **Fast** |
| "The photo settings changed. Select the subject again." or "… Select the object again." | Lens correction was changed after the mask was made | Select again, or set lens correction back |
| "The edges weren’t refined this time" | Refining failed, so the coarser selection was kept | Select the **Image Mask** component and touch it up with the brush or **Edge Feather** |
| "The selected AI GPU is unavailable" | The graphics card chosen in the settings was removed or turned off | On Windows, choose **AI denoise GPU** again in **Settings → Performance & AI**; on Linux, click **AI denoise GPU…** beside the message |
| Rendering error on large exports or masks | Acceleration set to **Force GPU** under low VRAM | Switch back to **GPU Auto** in **Settings → Performance & AI** (or use `Fast` AI denoise mode) |
| "Missing external look" warning | Referenced `.cube` / `.rlook` / `.dcp` moved or deleted | Restore file, re-import, or pick another look |
| Cannot add Local Masks or Spot Heal in HDR mode | `Mask Stack v1` and `Spot Heal v1` are SDR-only | Switch to the SDR edit track for local retouching |
| Android refuses release APK over existing app | Existing app is a differently signed Debug build | Export finished work, uninstall debug build, then install release APK |
| Android extra Wi-Fi dialog on Sony WPA3 hotspot | System confirmation on scan cache miss | Tap **Connect / Allow** once |
| iOS SSH auth fails on newer Sony bodies (e.g. α7 V) | iOS wireless tethering is in **Preview** | Use Android for full wireless workflow or transfer via card reader |
| Classic DP1 / DP1S X3F clipped highlights or strict rejection | Legacy X3F highlight range differences | Update to `v0.18.0` (full `[-2.0, +2.0]` DP1S range + one-click macOS **Use Legacy Develop & Retry**) |
| Sigma X3F at `-2 EV` looks brighter and softer-contrast than SPP at `-2 EV` | SPP scales exposure before its steep contrast S-curve (`~-2.6` to `-2.9 EV` in shadows/midtones); RawLab caches the `EV 0` extended-linear output and applies exact `2^ev` scaling (`0.25x` at `-2 EV`) afterward for zero-redecode editing | Expected behavior; highlight detail above white is preserved via extended-linear headroom. Pair negative Exposure with slight Contrast (or pull Exposure `~0.5–0.8 EV` further with Highlights/Shadows) to match SPP |
| Negative Scan preset label changes to **Custom** | Any manual change to scan exposure, contrast, auto cast balance, or CMY filtration detaches from the named preset | Expected behavior; re-select any of the 8 starting presets anytime to reset scanner defaults |
| Very large photo (`100–200 MP`) renders in bands or steps down GPU tier | Shared GPU memory budget planner switched to `T1`/`T2` banded mode or stepped down to prevent VRAM exhaustion | Expected under **GPU Auto**; keep **GPU Auto** enabled (switching to **Force GPU** will reject jobs exceeding VRAM) |

---

## 15. Desktop Keyboard Shortcuts

<!-- manual-meta: id="shortcuts" tag="Shortcuts" difficulty="beginner" -->

> **Tip**: Single-key shortcuts pause automatically inside text/numeric fields. Press `Esc` to close modals or cancel active drafts.

### Workspaces & Viewport

| Action | macOS | Windows |
| --- | --- | --- |
| Selection / Editing / Preview mode | `G` / `D` / `F` | `G` / `D` / `F` |
| Toggle both sidebars | `Tab` | `Tab` |
| Toggle File Tree / Inspector | `Cmd+Opt+L` / `Cmd+Opt+A` | Toolbar toggle |
| Previous / Next photo | `←` / `→` | `←` / `→` |
| Toggle Fit ↔ 100% | Single click or `Z` | Single click or `Z` |
| Fit / 100% / Step zoom | `Cmd+0` / `1` (`Cmd+1`) / `+` `-` | `Ctrl+0` / `1` (`Ctrl+1`) / `+` `-` |
| Temporary Hand pan | Hold `Space` or the middle mouse button + drag | Hold `Space` or the middle mouse button + drag |

### Comparison, Inspection & Tools

| Action | macOS | Windows |
| --- | --- | --- |
| Hold Before | Hold `\` | Hold `\` |
| Side-by-Side / Split-Wipe compare | `Y` / `Shift+Y` | `Y` / `Shift+Y` |
| Clipping warnings / 50% Gray rest layer | `J` / `Shift+G` | `J` / `Shift+G` |
| Cycle photo info overlay | `I` | `I` |
| Crop & Geometry / WB eyedropper / Spot Heal | `R` / `W` / `Q` | `R` / `W` / `Q` |
| Local Brush / Linear / Radial Gradient | `K` / `M` / `Shift+M` | `K` / `M` / `Shift+M` |
| Select Object: Done / Cancel / Step Back | `Return` / `Esc` / `Cmd+Z` | `Enter` / `Esc` / `Ctrl+Z` |
| Magenta mask overlay | `O` | `O` |
| Brush/spot radius & feather (±5%) | `[` `]` / `Shift+[` `Shift+]` | `[` `]` / `Shift+[` `Shift+]` |

### File, Edit & Preferences

| Action | macOS | Windows |
| --- | --- | --- |
| Open photo / Quick export | `Cmd+O` / `Cmd+Shift+E` | `Ctrl+O` / `Ctrl+Shift+E` |
| Auto Exposure | `Cmd+U` | `Ctrl+U` |
| Undo / Redo | `Cmd+Z` / `Cmd+Shift+Z` (`Cmd+Y`) | `Ctrl+Z` / `Ctrl+Shift+Z` |
| Copy / Paste / Reset Adjustments | `Cmd+Shift+C` / `V` / `R` | `Ctrl+Shift+C` / `V` / `R` |
| Open Global Settings | `Cmd+,` | `Ctrl+,` |

---

## 16. Advanced Reference: CLI & MCP Automation

<!-- manual-meta: id="cli-mcp-appendix" tag="Automation" difficulty="advanced" -->

Scriptable pipelines and AI agents invoke the exact same C++17 core through `sony2fuji` and `rawlab_mcp`.

### Single & Batch RAW Development

```bash
# 1. Neutral 16-bit PNG reference without a LUT
sony2fuji input.ARW --no-lut -o output/neutral.png

# 2. Batch-apply a LUT across Sony RAWs
mkdir -p output
for raw in photos/*.ARW; do
  [ -f "$raw" ] || continue
  name="$(basename "$raw" .ARW)"
  sony2fuji "$raw" -l /path/to/FLog2_to_ETERNA_65grid_V.1.00.cube -o "output/$name.jpg"
done
```

### Auto Adjust (`--auto-adjust`), CLI AI Denoise & Quantitative Sampling

```bash
# Generate scene-aware Processing v5 starting suggestions (does not modify photos or edits)
sony2fuji --auto-adjust photo.ARW --json
sony2fuji --auto-adjust photo.ARW --scene night --preview auto.png --long-edge 1600 --json

# Validate an Edit JSON recipe (up to schema v29) and optionally run hardware GPU AI denoise
sony2fuji --recipe recipe.json --print-recipe --json
sony2fuji --recipe recipe.json --ai-denoise quality --ai-strength 0.75 --json

# Run B->S->H histogram diagnostics and sample normalized RGB/HSB coordinates (uses new-photo v5 state when no recipe is given)
sony2fuji --recipe recipe.json --analyze --sample 0.50,0.22,sky --sample 0.45,0.68,subject --json
```

- **Auto Adjust (Processing v5 RAW)**: Uses scene rules (daylight, flat haze, shade, bright skies, night, lamps, snow, high key, silhouette, sunset) to suggest exposure, white balance, highlights, and mild contrast, and raises color noise reduction at high ISO (`>= 2500`). Pass `--scene` to supply a scene hint; Processing `v1`–`v4` and ordinary photos keep their existing results.
- **New-photo defaults**: `--analyze` without a recipe, MCP `sync_photo_edit`, and `save_preset` start new photos on Processing `v5`, and turning off capture sharpening (`raw_detail: "off"`) works on new RAW photos at Processing `v5`.

### Local MCP Server (`rawlab_mcp`)

`rawlab_mcp` runs locally over stdio with no open network ports:
- **10 default read & sandboxed render tools**: `capabilities`, `validate_recipe`, `image_info`, `render_preview`, `export_photo`, `diagnose_image`, `list_catalog_looks`, `inspect_xmp`, `probe_camera_input_profile`, `list_dng_embedded_profiles`.
- **8 GUI sync tools (`--enable-gui-sync`)**: `save_preset`, `sync_photo_edit`, 5 named snapshot tools, and `import_xmp_preset`.
- **8 desktop takeover tools (`--enable-takeover`)**: `takeover_*` IPC session controls plus `darkroom_assist`.

- Core & CLI reference: [Core & CLI Guide](../../lutools/README.md)
- Edit JSON schema specification (`v1`–`v29`): [Edit JSON & Agent Interface](../../lutools/docs/edit-json.md)
- MCP installation & client setup: [RawLab MCP Documentation](../../tools/mcp/README.md)
