# RawLab User Manual (v0.20.0)

[English](user-manual.md) | [简体中文](user-manual.zh-CN.md) | [Interactive Online Manual (GitHub Pages)](https://dancancer.github.io/RawLab/en/) | [Official Website](https://raw-lab.io)

> Guide for **RawLab 0.20.0** on Mac, Windows, iPhone, iPad, Android, and the Linux beta — from opening your first RAW photo to film looks, master recipes, local masks, HDR, scopes, batch export, wireless Sony tethering, and command-line automation.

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

RawLab edits your photos completely offline and never touches the original files on disk. New RAW photos open close to the brightness you saw on your camera screen, supported drone and phone DNGs correct dark corners automatically, and new RAWs (except Sigma X3F) start with mild color noise reduction so high-ISO chroma speckles stay out of the way.

### Five Steps to Your First Export

1. **Open a photo or folder**: Press `Cmd+O` on Mac (`Ctrl+O` on Windows) or drag a folder straight into the window. Previously edited photos keep their saved look unchanged.
2. **Balance light and white balance**: Expand **Light** on the right. If the frame is too dark or bright, click the magic wand for **Auto Adjust**: on Mac, Windows, and Linux it is at the top of the inspector (`Cmd+U` / `Ctrl+U`), on iPhone, iPad, and Android it is next to Reset. Then pull **Highlights** down or lift **Shadows** up — slider values you are used to in Lightroom give a close result here. Press `W` and click a neutral gray area if the color feels too warm or cool.
3. **Choose a look or master recipe**: Open **Looks** and try one of the 24 film looks or 13 master recipes. Master recipes keep your own Exposure, Temperature, Tint, Highlights, and Shadows intact while layering their color style on top. Drag **Strength (0–200%)** to dial the look in.
4. **Compare against the original**: Hold `\` at any time to see the unedited photo, or press `Shift+Y` to drag a before/after split line across the canvas.
5. **Export your finished photo**: Press `Cmd/Ctrl+Shift+E`, choose JPEG, PNG, TIFF, or rendered DNG, and save. Press `Cmd/Ctrl+Z` anytime to undo a step, or `Cmd/Ctrl+Shift+R` to reset the photo.

![RawLab 0.20 main workspace on macOS with a landscape RAW open and the Light sliders adjusted](../images/readme/mac-hero-020-en.jpg)
*Figure 1-1: RawLab 0.20 on macOS — your folder browser sits on the left, the live photo and histogram in the center, and the Light sliders open on the right.*

> **Tip**: Every slider move saves automatically to your local library. You can move to the next photo or quit RawLab at any moment without losing work.

---

## 2. Supported Formats & Platform Capabilities

<!-- manual-meta: id="overview-capabilities" tag="Getting Started" difficulty="beginner" -->

### Supported Inputs

- **Camera RAW**: Sony (including α7 V and α1 II), Fujifilm, Canon (including EOS R50 V, PowerShot V1, and R6 III), Nikon (including Nikon HE), Panasonic, Pentax, Hasselblad, DJI DNG, Apple ProRAW, and hundreds of cameras listed in [RAW Format Support](../reference/raw-format-support.md).
- **Sigma Foveon X3F**: Classic (`DP1`/`DP1S`/`DP1X`/`DP2`/`DP2S`/`DP2X`/`SD9`/`SD10`/`SD14`/`SD15`), Merrill (including original `SD1`), and Quattro cameras develop with highlight recovery headroom and fast embedded previews ([details](../../lutools/docs/x3f-rendering.md)). On Mac, a one-click legacy retry is available for tricky files.
- **Phone HDR & Standard Photos**: Gain-map HDR JPEG and HEIF from modern phones, plus ordinary JPEG, 16-bit PNG, TIFF, and HEIF/HEIC.

### Cross-Platform Capability Matrix

| Capability | Mac (Apple Silicon) | Mac (Intel) | Windows (x64) | Android | iPhone / iPad |
| --- | --- | --- | --- | --- | --- |
| Rebuilt basic sliders, curves, color tools & DCP camera profiles | Yes | Yes | Yes | Yes | Yes |
| **Magic wand Auto Adjust** (SDR, Processing v3+) | Yes | Yes | Yes | Yes | Yes |
| **Live photo previews for film looks & master recipes** (toggleable) | Yes | Yes | Yes | Yes | Yes |
| Analog Darkroom (20 film stocks, 22 diffusion filters, Negative Scan) | Yes | Yes | Yes | Yes | Yes |
| Local masks & Spot Heal / Clone (SDR) | Yes | Yes | Yes | Yes | Yes |
| **Select Subject / Select Background** (creates an editable mask, hardware graphics required) | Yes | Not tested | Yes (~82 MB model) | Yes (ARM64 only, ~82 MB model) | Yes |
| **Select Object** (box or clicks, hardware graphics required) | macOS 14.4+ (~85 MB model) | Not included | Yes (~73 MB model) | Yes (ARM64 only, ~73 MB model) | Yes (~85 MB model) |
| Desktop scopes (Waveform / RGB Parade / Vectorscope + 4 curve probes) | Yes | Yes | Yes | Not included | Not included |
| Built-in Darkroom Assistant | Yes | Yes | Yes | Not included | Not included |
| Hardware GPU acceleration (with automatic CPU fallback; up to 200 MP, 128 MP Android bitmap) | Yes | Yes | Yes | Yes | Yes |
| Hardware GPU AI Denoise (on-demand download) | Yes (~124 MB) | Not included | Yes (~249 MB) | Not included | Not included |
| Custom `.cube` / `.rlook` / `.dcp` / `.xmp` import | Yes | Yes | Yes | Yes | Yes |
| Wide-gamut export (`sRGB`/`P3`/`Adobe RGB`/`ProPhoto`), 16-bit TIFF, privacy toggles & JPEG size estimate | Yes | Yes | Yes | Yes | Yes |
| HDR editing & compatible export | macOS 15+ (HDR JPEG / HEIF) | macOS 15+ (HDR JPEG / HEIF) | Yes (HDR JPEG) | Yes (HDR JPEG) | iOS 18+ (HDR JPEG / HEIF) |
| Sony Wi-Fi import & live tethering | Command line (experimental) | Command line (experimental) | Not included | **Supported** | **Preview** |
| **Edits follow photos & daily edit library backups** | Yes | Yes | Yes | Not included | Not included |
| In-app automatic updates | Automatic | Automatic | Installer auto-update | Manual APK | Manual re-signed IPA |

### Linux Beta Differences

The Linux beta was introduced in 0.19.0 and is not included in the table above. Its layout closely matches Mac and Windows, and it also has the Auto Adjust magic wand, live previews for looks and master recipes, edits that follow your photos, and daily edit library backups. For installation steps and untested hardware, see [Section 3](#3-download-installation--first-launch-approval).

- **Phone HDR photos**: Photos with a gain map open, edit, and export as ordinary SDR photos, and the status bar shows `HDR → SDR`. PQ and HLG HEIF files do not open yet.
- **Not available yet**: HDR editing and HDR export; White Balance eyedropper, Camera Calibration, Point Color, Selective Color, and B&W Mixer; dragging directly on the photo to adjust HSL or the tone curve; DCP camera profiles; a separate film format picker in Analog Darkroom; desktop scopes, color sampling, Side-by-Side, Reference Split View, and visual overlays; named snapshots and Session History; the built-in Darkroom Assistant (external window takeover is supported via **View → Agent Window Takeover…**); importing `.cube` / `.rlook` / `.dcp` / `.xmp` files; PNG and DNG export; Batch Edit, resuming a batch export, or retrying single photos; Sony wireless live-view tethering (USB and Sony Wi-Fi import only); diagnostic logging; and a Settings window (language follows your system and rendering mode switches from the status bar). The Linux client collects no usage statistics.
- **Select Subject, Select Background, and Select Object**: Included (see [Section 8.2](#82-select-subject--select-object-automatic-masks)); requires a graphics card with a Vulkan driver.
- **Star ratings**: Press `Alt+0` to `Alt+5`. `1` zooms to 100%, just like Mac and Windows. Press `?` anytime to view all shortcuts.
- **Where your data lives**: Edits, presets, and marks (stars, pick/reject flags, color labels) are stored in `~/.local/share/RawLab/` (or `$XDG_DATA_HOME/RawLab/`). Marks are kept in its `Marks` folder.
- **`.xmp` sidecars**: Existing `.xmp` marks are read automatically, while new marks stay inside RawLab by default. Turn on **File → Also Save New Ratings and Labels to .xmp** if you want RawLab to write marks back to `.xmp` files too.

---

## 3. Download, Installation & First-Launch Approval

<!-- manual-meta: id="installation" tag="Getting Started" difficulty="beginner" -->

Download official `0.20.0` packages and `SHA256SUMS.txt` from the [Download Page](https://raw-lab.io/download/) or [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest). See [Installation Guide](installation.md) for checksums and licenses.

### macOS (macOS 14+, macOS 15+ for HDR)

1. Download `RawLab-Mac-0.20.0-arm64.zip` (Apple Silicon) or `RawLab-Mac-0.20.0-x86_64.zip` (Intel).
2. Unzip and move `RawLab Mac.app` to a writable folder such as `/Applications`.
3. If macOS blocks the first launch, open **System Settings → Privacy & Security** and click **Open Anyway**.

> **Note**: Mac builds use a self-signed certificate and are not Apple-notarized, so one-time Gatekeeper approval is expected. Updates are signed and verified automatically.

### Windows (Windows 10 / 11 x64)

1. **Recommended**: Run `RawLab.Desktop-stable-Setup.exe` for per-user installation with verified automatic updates.
2. **Portable ZIP**: Extract `RawLab-Windows-0.20.0-x64.zip`, keep the folder intact, and launch `RawLab.exe` (manual updates).
3. If Windows SmartScreen appears, click **More info → Run anyway**.

### Android (Android 8.0+, ARM64 / x86_64)

1. Download and install the signed `RawLab-Android-0.20.0.apk`.
2. Future releases upgrade in place without losing your library.

> **Warning**: Release APKs cannot overwrite a locally compiled debug build. Export finished work first, uninstall the debug app, then install the release APK.

### iPhone / iPad (iOS 18+)

RawLab publishes an unsigned IPA (`RawLab-iOS-0.20.0-unsigned.ipa`). Follow the [iPhone Installation Guide](ios-installation.md) to sign and install it with your own Apple Account.

### Linux Beta (x86_64)

The Linux beta starts with 0.19.0; earlier releases have no Linux package.

**Systems**: 64-bit Intel or AMD PC (`x86_64`) with glibc 2.39 or newer (tested on Ubuntu 24.04 and 26.04, Debian 13, and Fedora 43). Run `ldd --version` to check yours.

**Not tested yet**:

- The editor window has only been verified with software rendering, not on a real graphics card. AI denoise, Select Subject, and Select Object have only been tested on one NVIDIA card (Tesla T10). AMD graphics, Intel graphics, and dual-GPU PCs have not been tested.
- Select Object has not been tried on a Wayland desktop.
- On a computer with two graphics cards, AI denoise, Select Subject, and Select Object stay off until you pick one card (see the [AI Model Installation Guide](ai-model-installation.md#5-linux-beta)).
- USB and Sony Wi-Fi camera import and tethering have not been tested with a physical camera on Linux.

**Download and verify**: Put `RawLab-Linux-<version>-x86_64.AppImage` and `SHA256SUMS.txt` in the same folder and run:

```bash
sha256sum --check --ignore-missing SHA256SUMS.txt
```

The AppImage line must end in `OK`.

**Start**: Run once to allow execution, then launch:

```bash
chmod +x RawLab-Linux-*-x86_64.AppImage
./RawLab-Linux-*-x86_64.AppImage
```

If a message mentions FUSE, install the `fuse3` package, or add `--appimage-extract-and-run` (this leaves about 450 MB of unpacked files in `/tmp`).

**Add to your application menu** (optional): Run from the download folder to move RawLab to `~/Applications` and register a menu entry. Log out and back in if it does not show up after a few seconds.

```bash
mkdir -p ~/Applications ~/.local/share/applications ~/.local/share/icons/hicolor/256x256/apps
mv RawLab-Linux-*-x86_64.AppImage ~/Applications/RawLab.AppImage
~/Applications/RawLab.AppImage --appimage-extract 'io.raw_lab.RawLab.*'
sed "s|^Exec=rawlab|Exec=\"$HOME/Applications/RawLab.AppImage\"|" squashfs-root/io.raw_lab.RawLab.desktop > ~/.local/share/applications/io.raw_lab.RawLab.desktop
cp squashfs-root/io.raw_lab.RawLab.png ~/.local/share/icons/hicolor/256x256/apps/
rm -r squashfs-root
```

If you need `--appimage-extract-and-run`, add it right after the closing quotation mark on the `Exec=` line of `~/.local/share/applications/io.raw_lab.RawLab.desktop`.

**Updates**: RawLab checks GitHub at most once every 24 hours (GitHub sees your IP address; no photos, edits, or file names are sent). When an update is ready, a notice appears at the right end of the menu bar; click it to open the download page. RawLab never downloads or replaces itself — delete the old `SHA256SUMS.txt`, download and verify the new AppImage, and replace the old file (keep the name `RawLab.AppImage` if you added it to the menu). Turn off automatic checks in **Help → About RawLab**.

**Your data**: Edits, presets, marks, and AI models live in `~/.local/share/RawLab/`. Caches live in `~/.cache/RawLab/` and `~/.cache/rawlab/`. Camera imports go to `RawLab Imports` inside your pictures folder unless you pick another location.

**Remove it**: Quit RawLab, then delete the app, menu entry, and caches (also delete `/tmp/appimage_extracted_*` if you used `--appimage-extract-and-run`, after quitting any other AppImages):

```bash
rm ~/Applications/RawLab.AppImage
rm ~/.local/share/applications/io.raw_lab.RawLab.desktop
rm ~/.local/share/icons/hicolor/256x256/apps/io.raw_lab.RawLab.png
rm -rf ~/.cache/RawLab ~/.cache/rawlab
```

> **Warning**: `~/.local/share/RawLab/` is kept because it holds all your edits and presets. Delete it only if you no longer want them; your original photos are not inside it.

---

## 4. Workspaces, Fast Culling & Viewport Controls

<!-- manual-meta: id="workspaces-ui" tag="Interface" difficulty="beginner" -->

Switch between culling, editing, and full-screen review with single-key shortcuts.

### Three Desktop Workspaces

1. **Selection Mode (`G`)**: Browse a shoot in a thumbnail grid. Edited frames display a pencil badge and reflect your current adjustments.
2. **Editing Mode (`D`)**: Folder browser on the left, canvas in the center, adjustments on the right. Move between photos with `←` / `→`, and press `Tab` to hide or show both sidebars.
3. **Preview Mode (`F`)**: Hides every panel and toolbar so you can judge the image cleanly. Press `F` or `Esc` to return.

![RawLab for Mac Selection workspace showing grid view and edited badges](../images/readme/mac-select-en.jpg)
*Figure 4-1: Selection mode shows edited frames with pencil badges and rendered thumbnails.*

![RawLab Windows native editing workspace with Master Recipes and live histogram](../images/readme/windows-editor-en.jpg)
*Figure 4-2: Windows editing workspace with Master Recipes and a live histogram.*

![RawLab 0.20 Linux beta main editing workspace](../images/readme/linux-editor-en.jpg)
*Figure 4-3: Linux beta 0.20 brings the same folder browser, live canvas, and adjustment inspector to x86_64 Linux desktops.*

### Viewport Zoom, Panning & Inspector Modes

- **One-click zoom**: Click the canvas (or press `Z`) to toggle between Fit and 100%, centered on your cursor without wasting space past the frame edge.
- **Pan and step zoom**: Hold `Space` or the middle mouse button and drag to pan. Press `Cmd/Ctrl+0` to fit, `1` for 100%, or `+` / `-` to step zoom.
- **Panel behavior**: Under **Settings → General → Inspector Expansion Mode**, choose **Exclusive** (one panel open at a time), **Category-Exclusive** (one category open), or **Parallel** (keep multiple panels open).
- **Right-click menus**: Right-click the canvas, filmstrip, or grid to copy or paste adjustments, export, or reveal the original file on disk.

> **Note**: **Geometry & Lens**, **Local Masks**, **Spot Heal**, and **Quick Presets** take exclusive focus on the canvas while open, and only one canvas eyedropper runs at a time.

### Tablet & Phone Workspaces

- **iPad Landscape**: Pairs the full canvas with a side adjustment panel.
- **iPhone & Android**: Pinch to zoom and browse tools in a compact two-level dock. Dedicated tools show **Cancel / Apply** buttons so accidental back-swipes do not drop your work.

![RawLab for iPad landscape split-view workspace](../images/readme/ipad-editor-en.jpg)
*Figure 4-4: iPad landscape pairs the photo canvas with a side inspector.*

![RawLab iPhone compact mobile editing interface](../images/readme/iphone-editor-en.jpg)
*Figure 4-5: iPhone layout keeps sliders, histogram, and instant before/after within thumb reach.*

![RawLab Android editing interface](../images/manual/android-editor-en.jpg)
*Figure 4-6: Android shares the same tool structure and real-time color rendering.*

---

## 5. Film Looks, Master Recipes & Custom LUT/Profile Import

<!-- manual-meta: id="looks-luts" tag="Color & Grading" difficulty="beginner" -->

Pick a film look, a master recipe, or a physical film stock early in your edit to set the mood of the image, then refine light and local detail on top.

### Applying 24 Bundled Looks & 13 Master Recipes

Master recipes now preserve your own basic adjustments, so you can fix exposure and white balance first — or tweak them afterward — and try different recipes freely without wiping out your work.

1. Open **Looks** in the right inspector (or the **Looks** tab on mobile).
2. Browse the **24 bundled film looks** or the **13 selectable Master Recipes**, or narrow the list by category, search, or **Recently Used**. Every card shows your current photo with that look already applied, so you can judge it before clicking. If an older device feels slow, or you prefer the plain icons, turn off **Live Preview** (the photo icon at the top of the list). It switches both lists together, and RawLab remembers your choice.
3. Click a **Master Recipe** to apply it. Your **Exposure**, **Temperature**, **Tint**, **Highlights**, and **Shadows** sliders stay exactly where you put them, while the recipe layers its own tonal lift and replaces style settings (such as curves, HSL, color grading, grain, or optical diffusion).
4. **Switch recipes or dial back strength**: Click another recipe to compare — changes never pile up across switches. Drag **Strength** down to `0%` and the picture matches your base adjustments alone; push above `100%` (up to `200%`) for stronger character. Any Optical Diffusion or Film Emulsion included in a recipe scales smoothly with strength too.
5. **Start fresh with Apply from Original**: Want to see a recipe directly on the untouched photo? Click **Apply from Original** at the top of the Master Recipes section. It resets your five base sliders (Exposure, Temperature, Tint, Highlights, Shadows) and applies the current recipe in a single undo step — press `Cmd/Ctrl+Z` to go right back. The button stays disabled when no recipe is active, when a retired recipe is active, or when those five sliders are already at original values.
6. **Remove a recipe**: Choose **Neutral** (or clear the look). Style settings reset, while your five base sliders remain intact.

> **Note**:
> - On JPEG, TIFF, and other ordinary photos, **Temperature** and **Tint** remain adjustable even while a master recipe is active.
> - **CineStill 800T** is no longer offered as a selectable master recipe. Photos you previously edited with it keep their exact look and can still be opened, copied, reset, or exported. The **800T Halation-Free** film stock in **Analog Darkroom → Film Emulsion** is a separate feature and is unchanged.

![Master Recipes panel showing an active recipe, strength slider, and Apply from Original button](../images/readme/mac-recipe-keep-base-en.jpg)
*Figure 5-1: Master Recipes keep your five base sliders intact — notice the active recipe, its Strength slider, and the Apply from Original button at the top.*

![RawLab for Mac Looks panel with film looks, search, strength slider, and custom LUT import](../images/manual/mac-look-en.jpg)
*Figure 5-2: The Looks panel gathers built-in film looks, search, category filters, 0–200% Strength, and `+` custom import in one place.*

### Analog Darkroom: Film Emulsion & Negative Scan

When you want film behavior modeled from real film emulsions and print papers rather than a fixed LUT, open **Analog Darkroom** in the **Looks** panel and turn on **Film Emulsion** and **Optical Diffusion**.

1. **Choose a film stock** (20 stocks across four families):
   - **Color Negative (8)**: `Portra 160`, `Portra 400`, `Portra 800`, `Gold 200`, `Ektar 100`, `ColorPlus 200`, `800T Halation-Free`, and `400D Halation-Free`.
   - **Cinema Negative (4)**: `50D`, `200T`, `250D`, and `500T`.
   - **Slide Film (4)**: `Velvia 50`, `Velvia 100`, `Provia 100F`, and `Ektachrome 100`.
   - **Black & White (4)**: `Tri-X 400`, `HP5 400`, `Delta 400`, and `Acros 100II`.
   - Bright sun discs and specular highlights roll off smoothly instead of clipping into pink or magenta edges.
2. **Choose Darkroom Print or Negative Scan** (for color and cinema negative stocks):
   - **Darkroom Print** prints the negative onto optical paper profiles (such as Endura Premier, Crystal Archive, Vision 2383, or Premier 2393) for rich contrast and deep shadows.
   - **Negative Scan** scans the negative through red, green, and blue scanner light with **Auto Cast Balance** (removes the orange film base), **Scan Exposure**, **Scan Contrast**, and **Cyan / Magenta / Yellow** color filtration. Pick one of the **8 Negative Scan presets** for a quick lab-scan look; nudging any slider switches the preset label to **Custom** without losing your edits.
3. **Add optical diffusion and film grain**: Pick from 22 Optical Diffusion presets across five filter styles (**Shadow-Retaining Mist**, **Pure Veil Mist**, **Sparkle Highlight Veil**, **Classic Soft Focus**, and **Warm Edge Soft**) and match film grain scale to `8mm`, `16mm`, `35mm`, `120`, or `65mm` on Mac, iPhone, and iPad (Windows and Android also list `4×5`; the Linux beta does not show a separate format picker). Turn off the toggle or press `Cmd/Ctrl+Z` to undo.

![Analog Darkroom panel on macOS showing Optical Diffusion, Film Emulsion (Portra 400, 35mm), and grain on Seville Cathedral](../images/readme/mac-film-darkroom-en.jpg)
*Figure 5-3: Analog Darkroom on Seville Cathedral — Optical Diffusion (Shadow-Retaining Mist) and Film Emulsion (Portra 400, 35mm, Darkroom Print) with format-scaled grain in one panel.*

![Comparison of Darkroom Print and Negative Scan output on the same photo](../images/manual/mac-negative-scan-en.jpg)
*Figure 5-4: Switching the same Portra 400 negative from Darkroom Print (left) to Negative Scan (right) opens up softer lab-scan shadows with Auto WB and direct CMY color filtration.*

### Importing `.cube`, `.rlook`, `.dcp` & Read-Only `.xmp`

1. Choose **File → Import Look…** on desktop, tap **Import** on Android, or tap **+** in the looks panel on iPhone and iPad (also **… → Import Look**) to load `.cube` LUTs, `.rlook` looks, or `.dcp` camera profiles for RAW photos.
2. You can also import **Lightroom `.xmp` presets** and Enhanced Profiles read-only — RawLab copies supported sliders into your preset library and never writes back to your original `.xmp` files. Basic sliders (including relative Temperature and Tint on ordinary photos), HSL, curves, color grading, calibration, vignette, grain, sharpening, and defringe import cleanly; unsupported items like Adobe masks, Point Color, Adobe denoise, and lens profiles are clearly listed as skipped in the import summary.

> **Tip**: If you move or delete an imported `.cube`, `.rlook`, or `.dcp` file on disk, RawLab shows a missing-look banner instead of erasing your photo's adjustments. Restore the file or choose another look to continue normally.

---

## 6. Light & Color: Exposure, Curves & Precision Grading

<!-- manual-meta: id="light-color" tag="Color & Grading" difficulty="intermediate" -->

In RawLab 0.20, the basic sliders have been rebuilt so your muscle memory from Lightroom carries over cleanly.

- **Familiar numbers, closer results**: **Contrast**, **Highlights**, **Shadows**, **Dehaze**, **Vibrance**, **Texture**, and **Clarity** respond much closer to Lightroom at the same numbers, both globally and inside local masks. **Whites** and **Blacks** stay unchanged because they were already close. (Strong **Highlights** pulls on some bright skies or sunsets, and **Clarity** on certain scenes, can still differ slightly.)
- **Camera-matched opening brightness**: New RAW photos match the brightness of your camera's embedded preview after the tone curve, so dark and night photos no longer open dimmer than expected. Previously edited RAWs keep their original baseline — visible in the exposure baseline menu as **Match embedded preview (legacy)** — and never shift unexpectedly.
- **Built-in DNG corner correction & mild default color denoise**: Supported drone, phone, and compact-camera DNGs open with brighter, cleaner corners automatically. New RAW photos (except Sigma X3F) start with mild color noise reduction (matching the **Light** preset under **Detail → Denoise**), and downscaled exports look cleaner with less grain.
- **Ordinary photos (JPEG / TIFF)**: **Exposure**, **Tint**, and **Temperature** (now on a `-100` to `100` scale) are updated as well. Previously edited photos keep their saved processing version so their look never shifts unexpectedly, and you can now switch **Processing Version** manually on any platform — Mac, Windows, Linux beta, iPhone, iPad, and Android — whenever you want to upgrade an older JPEG or TIFF.

![Before and after on the same RAW photo using the rebuilt 0.20 basic sliders](../images/readme/slider-before-after-en.jpg)
*Figure 6-1: Same RAW photo before (left, untouched) and after (right: Exposure +0.65 EV, Contrast +16, Highlights -35, Shadows +60, Whites +24, Blacks -4, Vibrance +18, Clarity +14, Dehaze +8, Texture +10).*

### Light Controls & Tone Curve

1. **Exposure & tone**: Drag **Exposure** (`±5 EV` in SDR, `±4 EV` in HDR). For a quick starting point, click the magic wand for **Auto Adjust** (at the top of the inspector on Mac, Windows, and Linux, `Cmd+U` / `Ctrl+U`; next to Reset on iPhone, iPad, and Android). It sets exposure, white balance, contrast, highlights, shadows, whites, blacks, and vibrance together and is not yet available in HDR mode. Pull **Highlights** down to hold sky and cloud detail, lift **Shadows** to open dark foregrounds, and set **Whites**, **Blacks**, and **Contrast**. Keep an eye on the histogram as you go: a color piled up against the left or right edge has lost detail there.
2. **Tone Curve**: On the **Mac**, the row of icons at the top of the curve panel switches between **Targeted adjustment**, the **Parametric Curve**, the **Point Curve** and the separate **Red / Green / Blue** curves; the last icon resets the curve (right-click it to reset all curves at once). Click the curve to add a point and drag it to change the tones. Hold `Option` to move more slowly, use the arrow keys for small steps, or type **Input / Output** values from 0 to 255 below the graph. Double-click a point, drag it out of the graph or press `Delete` to remove it. The point curve also has the presets **Linear**, **Medium Contrast** and **Strong Contrast**, and **Luminosity Only** changes brightness without changing how strong the colors are. In the **Parametric Curve**, drag up or down in the part of the graph you want to change; the three small triangles at the bottom set where the parts meet, and a double-click puts them back. With targeted adjustment on, you can drag up and down directly on the photo. The black and white end points can be moved as well: lifting the black point gives soft, faded shadows. iPhone, iPad, Windows, Linux and Android keep their previous panel for now. One drag is one step for `Cmd/Ctrl+Z`.

![RawLab for Mac Light panel and Tone Curve interactive graph](../images/manual/mac-light-curve-en.jpg)
*Figure 6-2: The Light panel pairs Exposure, Highlights, Shadows, and Contrast with RGB, channel, Luminosity, and parametric Tone Curves.*

![RawLab iPhone independent RGB channel tone curves](../images/readme/iphone-curve-en.jpg)
*Figure 6-3: Independent Red, Green, and Blue curves work the same way on iPhone and iPad.*

### Color Science Toolkit

- **White Balance (`W`)**: On RAW photos, adjust Temperature in Kelvin and Tint, or press `W` and click a gray wall, road, or shirt to neutralize casts. On JPEG and TIFF photos, adjust relative Temperature (`-100` to `100`) and Tint — even while a master recipe is active.
- **Vibrance & Saturation**: Use **Vibrance** to lift muted colors while keeping skin tones natural, or **Saturation** to boost every color evenly.
- **HSL (8 Colors)**: Shift Hue, Saturation, and Luminance across eight color bands, or drag directly on a color in the photo.
- **Point Color (up to 8 Swatches)**: Click a specific shade on the canvas to adjust only that exact color without spilling into nearby tones.
- **Selective Color**: Fine-tune cyan, magenta, yellow, and black balance across nine color ranges.
- **Camera Calibration**: Adjust shadow tint and primary red, green, and blue color balance at the start of the color pipeline.
- **Color Grading**: Tint **Shadows**, **Midtones**, **Highlights**, and **Global** wheels independently, then dial **Blending** and **Balance**.
- **Classic 8-Channel B&W Mixer**: Convert to monochrome and brighten or darken each of the eight color channels like colored lens filters.

![RawLab for Mac Point Color, Camera Calibration, and Selective Color](../images/readme/mac-point-color-en.jpg)
*Figure 6-4: Point Color, Camera Calibration, and Selective Color tighten accent hues while leaving neutral stone untouched.*

![RawLab for Mac Classic 8-channel B&W Mixer split comparison](../images/readme/mac-bw-mixer-en.jpg)
*Figure 6-5: The 8-channel B&W Mixer lets you darken blue skies and brighten warm stone while comparing live against color.*

---

## 7. Film Optics, Spatial Detail & Hardware GPU AI Denoise v2

<!-- manual-meta: id="optics-detail-ai" tag="Color & Grading" difficulty="intermediate" -->

### Effects & Film Optics

1. **Micro-contrast**: Use **Texture** for crisp fine surfaces (bark, fabric, brick), **Clarity** for midtone punch, and **Dehaze** to cut through atmospheric haze.
2. **Halation & Bloom**: Add warm red **Halation** around bright light sources (scaled consistently between live preview and full-size exports) and soft **Bloom** around highlights.
3. **Optical Diffusion & Film Grain**: Pair subtle diffusion filters with format-scaled grain (`8mm` through `4×5`, or classic `135`/`120` grain) for an organic analog finish.

![RawLab for Mac Film Optics showing Halation, Bloom, and film grain](../images/readme/mac-film-optics-en.jpg)
*Figure 7-1: Halation, Bloom, and film grain soften harsh digital highlights around night lights.*

### Detail: Sharpening, Defringe & Denoise

- **Sharpening**: Sharpens detail without adding color noise. Raise **Edge Masking** so flat skies and skin stay smooth while edges stay crisp.
- **Defringe**: Removes purple and green color fringes along high-contrast edges on both RAW and JPEG/TIFF photos.
- **Wavelet Denoise**: Works on every platform to smooth luminance noise, chroma speckles, and coarse color blotches. New RAW photos (except Sigma X3F) start with mild color noise reduction — the same values as the **Light** preset — and you can turn it off or raise it anytime.

![RawLab for Mac Sharpening and Edge Mask comparison](../images/readme/mac-spatial-detail-en.jpg)
*Figure 7-2: Raising Edge Masking sharpens building textures without bringing back noise in clean skies.*

### Hardware GPU AI Denoise

For high-ISO night and low-light RAWs, Apple Silicon Macs, Windows x64 PCs with Direct3D 12 graphics, and the Linux beta (with a Vulkan driver) offer optional on-device **AI Denoise**:

1. Open **Detail → Denoise** (or **Settings → Performance & AI**).
2. On first use, click **Download Model** (~124 MB on Mac, ~249 MB on Windows and Linux) and wait for verification to finish. If GitHub is slow or you need offline installation, see the [AI Model Installation Guide](ai-model-installation.md).
3. Choose **Fast** for quicker renders and lower memory use, or **Quality** for maximum fine-detail preservation, then blend from **0–100%**. On clean, low-noise photos (roughly below ISO 1400 on full-frame cameras), RawLab automatically uses the **Fast** model in both modes so smooth skies do not develop color patches.

![RawLab for Mac Detail Denoise panel with AI Denoise and Wavelet controls](../images/manual/mac-denoise-en.jpg)
*Figure 7-3: The Denoise panel puts on-demand AI Denoise and cross-platform Wavelet noise reduction side by side.*

> **Note**:
> - Models download only when you ask for them and can be removed anytime under **Settings → Performance & AI** (or **View → AI Denoise Model Package…** on Linux).
> - AI Denoise runs **only on supported hardware graphics** and never falls back to the processor. Intel Macs, iPhone, iPad, and Android do not include AI Denoise.
> - The AI denoise models carry separate **noncommercial use only** licenses; see [Licensing & Attribution](../reference/licensing.md).

---

## 8. Local Masking & Spot Heal: Selective Finishing

<!-- manual-meta: id="local-edits" tag="Local Finishing" difficulty="intermediate" -->

Adjust only the sky, the subject, or a single distracting object without touching the rest of the frame — and clean up dust or clutter right inside RawLab.

> **Note**: Local Masks and Spot Heal work in **SDR editing only** and are not available on HDR edit tracks.

### 8.1 Non-Destructive Local Masking

1. Open **Local → Local Masks**, or jump straight in with **`M`** (Linear Gradient), **`Shift+M`** (Radial Gradient), or **`K`** (Brush, with **Auto Mask** to hug edges automatically). You can also add **Luminance Range** or **Color Range** masks with **Low-Sat Protect** so neutral clouds stay clean.
2. Combine tools inside a layer using **Add**, **Subtract**, **Intersect**, or **Invert** (up to 16 layers per photo). Click the **⋯** button of a layer to **Duplicate Layer**, **Duplicate and Invert** (inverts the mask and resets local adjustments to 100% amount so you can grade the background separately), or **Show Only This Layer** to temporarily solo its effect on the canvas without affecting exports or saved edits. On a computer you can also right-click the layer row; on a phone or tablet, touch and hold the layer.
3. Press **`O`** to show or hide the temporary magenta mask overlay (it never appears in exports).
4. Press `[` / `]` to resize the brush and `Shift+[` / `Shift+]` to adjust feather in 5% steps.
5. Tune local **Exposure**, **Temperature**, **Tint**, **Contrast**, **Highlights**, **Shadows**, **Whites**, **Blacks**, **Tone Curve**, **Dehaze**, **Clarity**, **Texture**, **Saturation**, **Hue**, **Denoise**, or **Sharpening** — all using the rebuilt 0.20 slider response. Press `Cmd/Ctrl+Z` to undo any stroke or slider change, or uncheck a layer's checkmark to hide it.

![RawLab for Mac Local Masks showing a linear gradient handle, magenta overlay, and layer stack](../images/manual/mac-local-masks-en.jpg)
*Figure 8-1: Local Masks combine gradients, brushes, and range masks in one stack, with an optional magenta overlay so you can see exactly where edits land.*

> **Tip**: Masks stay locked to the original image geometry, so cropping, straightening, or rotating later keeps every mask aligned.

### 8.2 Select Subject & Select Object: Automatic Masks

These buttons sit at the top of the **Local Masks** panel (**Masks** on Android). Everything runs locally on your device and never uploads your photos. Each selection creates a normal mask layer that one Undo (`Cmd/Ctrl+Z`) removes.

**Select Subject / Select Background**: Pick the main subject in one click, or click **Select Background** to mask everything outside the subject.

1. Click **Select Subject** (or **Select Background**). On Windows, the Linux beta, and Android, the first run prompts to download a ~82 MB model — click **Download and Select**. Mac, iPhone, and iPad use Apple's built-in detection and need no download.
2. A layer named **Subject** appears (or an inverted **Background** layer when using **Select Background**) with a magenta overlay over the detected area. Move the local sliders to brighten, warm, or sharpen just that region.
3. On Android, pick a detail level beside the button: **Fast**, **Balanced** (default), or **Detailed** (finer edges use more time and memory, and each level downloads separately). Windows and Linux start with the finest level and step down if graphics memory runs low.

![Select Subject result on macOS showing the magenta subject overlay and Subject layer](../images/readme/mac-select-subject-en.jpg)
*Figure 8-2: Clicking Select Subject creates a Subject layer and highlights the detected person or object in magenta, ready for local adjustments.*

**Select Object**: Choose any object yourself.

1. Click **Select Object**. On first use, click **Download Models** (~85 MB on Mac, iPhone, and iPad; ~73 MB on Windows, Linux beta, and Android).
2. Drag a box tightly around the object, or simply click it.
3. Refine with extra clicks: click a missed area to add it, or an unwanted area to exclude it. Click an existing marker to delete it, or draw a new box to start over.
4. Click **Step Back** (or press `Cmd/Ctrl+Z` on desktop) to undo the last click.
5. Pause briefly and RawLab refines the edges automatically. Click **Done** (or press `Return`/`Enter`) to create an **Object** layer, or **Cancel** (`Esc`) to discard it. On Android, edge refinement can take more than ten seconds.

![Select Object in progress on macOS drawing a box and click markers around a kayak](../images/manual/mac-select-object-en.jpg)
*Figure 8-3: In Select Object, drag a box around the kayak and add positive or negative clicks to tighten the mask before clicking Done.*

![Before and after local mask adjustment on the same photo with the mask overlay hidden](../images/manual/mac-mask-result-en.jpg)
*Figure 8-4: With the magenta overlay turned off (`O`), you can judge the finished selective edit cleanly against the original frame.*

> **Panning while zoomed in**: Inside Select Object, left-click or one finger draws and clicks. On desktop, hold `Space` or the middle mouse button and drag (or use two fingers on a Mac trackpad); on phones and tablets, drag with two fingers. Click **Don’t Show Again** on the banner once you know the gesture.

**Touch up the mask with a brush**

1. Click the **Image Mask** component inside the layer and paint directly on the photo: **Paint** adds to the mask, **Erase** removes from it (on Windows, check **Erase** to erase and leave it unchecked to paint).
2. Drag **Edge Feather** (`0–100%`) to soften the boundary.
3. Brush strokes stay in separate components so the original detected mask is never destroyed.

> **Note**:
> - Automatic selection runs on hardware acceleration only and never falls back to the processor. **Select Object** requires an Apple Silicon Mac with macOS 14.4+ (not included on Intel Macs), Windows with Direct3D 12 graphics, Linux with a Vulkan driver, or an ARM64 Android device with supported graphics.
> - Changing lens correction after creating an image mask can shift alignment; if you see “The photo settings changed”, run the selection again.
> - RawLab 0.18.5 and earlier cannot open edits containing an image mask.
> - For model sizes and deletion steps, see [Section 6 of the AI Model Installation Guide](ai-model-installation.md#6-models-for-select-subject--select-object).

### 8.3 Spot Heal & Clone

Remove sensor dust, power lines, or distant clutter without leaving RawLab.

1. Press **`Q`** or open **Local → Spot Heal** (up to 128 spots or strokes per photo).
2. Resize with `[` / `]` and adjust feather with `Shift+[` / `Shift+]`.
3. **Click** to place a circular spot, or **click and drag** along a line or object.
4. Pick **Heal** to blend texture smoothly into surrounding lighting, or **Clone** for a direct copy. RawLab finds a clean nearby source automatically, and you can drag the dashed source ring anywhere to pick your own sample area. Press `Cmd/Ctrl+Z` to undo, or select a spot and press `Delete` to remove it.

![RawLab for Mac Spot Heal and Clone showing a stroke, circle spot, and movable source ring](../images/manual/mac-spot-heal-en.jpg)
*Figure 8-5: Spot Heal & Clone blends away distractions using an automatic source area that you can drag manually whenever you need a cleaner match.*

> **Tip**: Spot Heal runs before looks, curves, and masks, so healed areas match your color grading and film grain naturally.

---

## 9. Crop, Geometry, Lens Correction & HDR Dual-Track Editing

<!-- manual-meta: id="geometry-hdr" tag="Local Finishing" difficulty="intermediate" -->

### 9.1 Crop, Straighten, Perspective & Lens Correction

1. Press **`R`** or open **Geometry & Lens** to enter the focused geometry view.
2. Drag the crop handles freely or lock an aspect ratio (`3:2`, `4:3`, `16:9`, `1:1`). Straighten tilted horizons (`±45°`), flip horizontally or vertically, and fix converging lines with horizontal and vertical perspective sliders.
3. Turn on **Lens Correction** to correct distortion, color fringing, and lens vignetting automatically, with optional auto-crop (available for RAW on desktop, and RAW plus standard photos on mobile; see [Lens Correction Reference](../reference/platforms/lens-correction.md)).
4. Click **Apply** to commit, or **Cancel** (`Esc`) to exit without changing the frame. Press `Cmd/Ctrl+Z` afterward to undo an applied crop.

![RawLab for Mac Geometry and Lens workspace with crop grid and Apply/Cancel bar](../images/manual/mac-geometry-en.jpg)
*Figure 9-1: Press `R` to crop, straighten, fix perspective, and apply lens corrections before committing with Apply or backing out with Cancel.*

### 9.2 HDR Dual-Track Editing & SDR Fallback

Edit HDR photos from modern phones, Apple ProRAW, or camera RAW files while controlling exactly how they look on both HDR and regular screens (requires macOS 15+, iOS 18+, Windows with HDR display support, or Android 14+).

1. Open an HDR photo or switch an eligible RAW to **HDR Mode**. RawLab keeps your **HDR** and **SDR** edits on separate tracks, so tweaking HDR never disturbs your SDR grade.
2. Adjust exposure, highlights, shadows, color, and HDR looks while viewing bright highlights above SDR white.
3. Open **HDR Rendition** to cap **HDR Peak Limit (0–6 EV)** and fine-tune **SDR Base Exposure**, **Contrast**, and **Saturation** so the photo still looks balanced on non-HDR screens.
4. Press `Cmd/Ctrl+Shift+E` to export a gain-map **HDR JPEG**, **HDR HEIF** (on supported Mac and iOS devices), or a standard SDR file.

![RawLab HDR editing on Seville Cathedral showing the HDR luminance histogram, Peak Limit, and SDR Base sliders](../images/manual/mac-hdr-en.jpg)
*Figure 9-2: HDR mode on Seville Cathedral — grade extended highlights alongside the HDR luminance histogram while keeping separate Peak Limit and SDR Base sliders for standard screens.*

---

## 10. Snapshots, Reference Split, Sampling & Inspection Overlays

<!-- manual-meta: id="inspection-compare" tag="Interface" difficulty="intermediate" -->

Judge exposure, color balance, and alternative looks accurately without touching your exported pixels — every comparison mode, scope, and overlay is view-only.

![RawLab for Mac Before/After split-wipe comparison](../images/readme/mac-compare-en.jpg)
*Figure 10-1: Press `Shift+Y` to sweep a live split line across the canvas and check edits directly against the original.*

![RawLab for Mac Sampling Monitor with pinned RGB/HSB anchors and histogram cursor](../images/manual/mac-inspect-en.jpg)
*Figure 10-2: Pinned sample points show exact before-and-after RGB and HSB values alongside the live histogram cursor.*

### Comparison, Snapshots & Focus Inspection

- **Save and compare versions with Named Snapshots**: Open the **Snapshots** panel, click **New Snapshot**, and name your checkpoint (for example, *Warm Daylight* or *High Contrast B&W*). Click any snapshot later to restore it in one undo step — press `Cmd/Ctrl+Z` if you change your mind. SDR and HDR snapshots stay separate.
- **Compare against another photo with Reference Split View**: Open **Compare → Reference** and pick a saved snapshot, another photo in your folder, or an external reference image. View them side by side or with a wipe divider to match skin tones and brightness across a set.

| Inspection Tool | Desktop Shortcut / Access | When to Use It |
| --- | --- | --- |
| **Hold Before** | Hold `\` | Quickly flash the untouched photo, then release to return |
| **Side-by-Side / Split-Wipe** | `Y` / `Shift+Y` | Check overall balance side by side or align fine detail across a split line |
| **Named Snapshots** | Snapshots panel | Save unlimited edit checkpoints and restore any of them in one undo step |
| **Reference Split View** | Compare → Reference | Match color and exposure against a snapshot, folder photo, or external reference |
| **RAW Focus Point** | View / Toolbar Focus toggle | See where the camera focused on supported RAWs (aligned after crop/rotate; manual focus shows an honest notice) |
| **Clipping Warnings** | `J` | Highlight pure clipped whites and crushed blacks |
| **50% Neutral Gray Rest** | `Shift+G` | Rest your eyes on neutral gray for a few seconds during long color sessions |
| **Photo Info Overlay** | `I` | Cycle camera, lens, exposure settings, and image size |
| **Histogram & Color Sampling** | View → Histogram / Canvas Probe | See how tones and the three color channels are spread, check live RGB/HSB numbers, and pin up to 4 anchors that follow crops |
| **Desktop Scopes (Mac & Windows)** | Pro Scopes panel | View live Waveform, RGB Parade, and Vectorscope synced with up to 4 curve probes |
| **Visual Overlays** | Inspection Menu | Value Sketch, Warm/Cool B&W Contrast, Oversaturation Heatmap, Skin Hue Amplifier, and 50% Neutral Gray |

### Desktop Scopes & Tone Curve Probes

On **Mac** and **Windows**, open the **Pro Scopes** panel to check your edit objectively: **Waveform** maps brightness from left to right across the frame, **RGB Parade** reveals color casts in shadows or highlights at a glance, and **Vectorscope** shows hue direction and saturation spread (including skin-tone alignment). Pin up to **4 sample anchors** on the canvas and watch them track live as you shape your **Tone Curve**.

![Desktop Pro Scopes panel open alongside Tone Curve controls on macOS](../images/manual/mac-scopes-en.jpg)
*Figure 10-3: Waveform, RGB Parade, and Vectorscope update live alongside Tone Curve edits so you can spot color casts and highlight roll-off immediately.*

---

## 11. Presets, Selective Sync & Wide-Gamut Atomic Export

<!-- manual-meta: id="presets-batch-export" tag="Tethering & Export" difficulty="beginner" -->

### Presets & Selective Copy/Paste

1. **Save and reuse presets**: When you finish a look you want to reuse, save it under **My Presets** (or import Lightroom `.xmp` presets). Click any preset to apply it; press `Cmd/Ctrl+Z` to undo.
2. **Copy and paste only what you want**: Press `Cmd/Ctrl+Shift+C` on a finished photo to open **Copy Adjustments**. Review the checked categories — **Local Masks** and **Spot Heal** stay unchecked by default so photo-specific strokes never spill onto other shots — then select one or more photos and press `Cmd/Ctrl+Shift+V`.
3. **Copying across older and newer RAWs**: Copying adjustments or applying a preset from an older pre-0.20 RAW edit keeps each newer photo's own camera-matched brightness baseline instead of pulling the legacy baseline over.
4. **History & Reset**: Undo (`Cmd/Ctrl+Z`), Redo (`Cmd/Ctrl+Shift+Z`), jump back in **Session History**, or reset everything with `Cmd/Ctrl+Shift+R`.

![RawLab for Mac Selective Copy Adjustments dialog with Local Masks and Spot Heal unchecked by default](../images/manual/mac-copy-adjustments-en.jpg)
*Figure 11-1: Selective Copy Adjustments shows how many fields belong to each category and leaves Local Masks and Spot Heal unchecked by default.*

### Batch Export & Wide-Gamut Output Formats

1. Select multiple photos in **Selection Mode (`G`)** and open **File → Batch Export…** (or **Batch Edit…** to sync adjustments first).
2. Choose destination folder, naming, format, color space, resolution limit, and output sharpening, then start the export.
3. RawLab locks in a snapshot of each photo's settings when the batch starts, exports in the background while you keep working, and lets you cancel or retry individual failed photos without redoing finished ones.

![RawLab batch export dialog on macOS showing format, color space, and privacy options](../images/manual/mac-batch-export-en.jpg)
*Figure 11-2: Batch Export lets you set format, color space, resizing, sharpening, and privacy toggles once for an entire shoot.*

| Format | Best For |
| --- | --- |
| **JPEG (8-bit)** | Everyday delivery and web sharing, with smooth dithering and embedded `sRGB`, `Display P3`, `Adobe RGB (1998)`, or `ProPhoto RGB` color profiles |
| **16-bit PNG** | Lossless 16-bit delivery with embedded color profile |
| **16-bit Lossless TIFF** | Archival 16-bit masters with **Deflate (ZIP)** or **Legacy LZW** compression and embedded color profile |
| **16-bit Rendered DNG** | High-bit-depth linear DNG with an embedded preview for downstream apps |
| **HDR JPEG / HDR HEIF** | Preserves HDR brightness on HDR displays (HDR HEIF on supported Mac/iOS) while falling back cleanly to SDR on standard screens |

> **Tip**: Resize by long edge and add **Output Sharpening** (`Off`, `Low`, `Standard`, or `High`) right after resizing. Every export preserves camera EXIF/XMP metadata and writes safely so half-finished files never overwrite an existing export.

### Export Privacy Controls & Live JPEG Size Preview

1. **Location and serial numbers stripped by default**: Exported JPEG, PNG, and TIFF files remove GPS coordinates and camera/lens serial and owner tags automatically. Check **Include Location** or **Include Serial Numbers** in the export panel whenever you want to keep them.
2. **JPEG Quality (`1–100`) & size preview**: Drag the JPEG quality slider and watch the estimated file size update live before you export.

---

## 12. Sony Wireless QR Import & Live-View Tethering

<!-- manual-meta: id="sony-wifi" tag="Tethering & Export" difficulty="intermediate" -->

Pull RAW photos straight from a Sony camera to your phone without a card reader, or frame and trigger shots wirelessly on location.

> **Platform Status**: **Supported on Android** (tested on α7C II firmware 2.00 and ZV-E10); **Preview on iOS** (not yet verified on a physical camera).

### Step 1: Pair via QR Code

1. Open the smartphone transfer / Wi-Fi QR code screen on your Sony camera.
2. Open **Camera Import / Tethering** in RawLab on your phone and scan the QR code to join the camera's Wi-Fi.
3. On newer Sony cameras that require access authentication (such as α7C II or α7 V), enter your camera credentials once when prompted.

### Step 2: Dual-Slot & Incremental Import

1. Switch between **Slot 1** and **Slot 2** to browse RAW and JPEG thumbnails.
2. RawLab remembers what you already imported, so reconnecting picks up where you left off without duplicates. Turn on optional JPEG resizing when you want quick sharing previews.

![Android Sony wireless camera import screen](../images/readme/android-camera-import-en.jpg)
*Figure 12-1: Browse both memory card slots and import RAW or resized JPEG files incrementally on Android.*

### Step 3: Live-View Wireless Tethering

1. Switch to **Live Tethering** to view the live camera feed on your phone.
2. **Tap anywhere on the preview to focus**, change focus area or exposure settings, trigger the shutter remotely, and open captured shots straight in RawLab.

![Android Sony live-view wireless tethering screen](../images/readme/android-tether-en.jpg)
*Figure 12-2: Frame remotely, tap to focus, and fire the shutter over camera Wi-Fi.*

---

## 13. Real-World Editing Workflows (Beginner · Intermediate · Advanced)

<!-- manual-meta: id="workflows-examples" tag="Workflows" difficulty="intermediate" -->

Eight practical walkthroughs showing how RawLab's tools fit together from quick travel edits to local retouching, analog printing, and guided grading.

### Workflow 1: Fast Travel RAW With 0.20 Sliders & Master Recipes (Beginner)

**Goal**: Balance a high-contrast travel RAW first, then try master recipes without losing your base light and color.

1. Press `D` to open the photo. Notice that new RAWs open close to your camera preview brightness with mild color noise reduction already active.
2. Click the magic wand at the top of the inspector for **Auto Adjust** (`Cmd/Ctrl+U`; next to Reset on mobile) for a balanced starting point, then expand **Light** to fine-tune **Exposure**, pull **Highlights** to `-35`, and lift **Shadows** to `+25`. Press `W` and click neutral pavement if a color cast remains.
3. Open **Looks → Master Recipes** and click through a few recipes (for example, *Hideaki Hamada* or *Takashi Yasui*). Your five base sliders stay untouched while each recipe layers its style on top. Dial **Strength** to `75%` if you want a lighter touch.
4. Hold `\` to compare against the original, then press `Cmd/Ctrl+Shift+E` to export.

### Workflow 2: Sync a 20-Shot Sequence & Batch Export (Beginner)

**Goal**: Give 20 photos from one location a consistent look without copying photo-specific masks or spot heals.

1. Finish photo #1, press `Cmd/Ctrl+Shift+C`, check **Looks**, **Light**, **Color**, and **Effects** (leave **Local Masks** and **Spot Heal** unchecked), and click **Copy**.
2. Press `G` to switch to Selection mode, select the other 19 frames, right-click, and choose **Paste Adjustments**.
3. Select all 20 frames, open **File → Batch Export…**, set a `2560 px` long edge with **Standard** output sharpening, confirm your privacy toggles, and start the export.

### Workflow 3: Select Subject, Sky Gradient & Spot Heal (Intermediate)

**Goal**: Remove a distant crane, darken a bright sky, and lift the main subject without affecting the background.

1. **Remove distractions**: Press `Q` (**Spot Heal**, **Heal** mode), resize with `[` / `]`, and drag a stroke over the crane. Drag the dashed source ring to clean sky if needed.
2. **Isolate the subject**: Open **Local Masks** and click **Select Subject**. Once the **Subject** layer appears, lift local **Exposure** by `+0.3 EV` and add `+10` **Texture**.
3. **Subdue the background**: To make the subject stand out more, click **⋯** on the **Subject** layer and choose **Duplicate and Invert** (which inverts the mask and zeroes the local sliders) — or click **Select Background** at the top of the panel to create a **Background** layer — then lower local **Exposure** by `-0.3 EV`.
4. **Shape the sky**: Press `M` to add a **Linear Gradient** down from the top, press `O` to verify the magenta mask, subtract any tall spire with the **Auto Mask** brush (`K`), and set `-0.6 EV` and `+15` **Dehaze**.
5. Press `Shift+Y` to sweep the split line across the frame before exporting.

![Local Masks before and after real photo comparison](../images/manual/workflow-mask-en.jpg)
*Figure 13-1: Local masking separates subject brightness and contrast cleanly from the background without global clipping.*

![Spot Heal 2.2x loupe before and after comparison removing a background crane](../images/manual/workflow-heal-en.jpg)
*Figure 13-2: At 2.2× zoom, Spot Heal removes the distant crane cleanly while keeping clouds and masonry natural.*

### Workflow 4: Night Atmosphere — Halation or Classic B&W (Intermediate)

**Goal**: Replace harsh digital night contrast with warm cinema halation or silver-gelatin monochrome.

- **Cinema Night**:
  1. Choose a negative look or master recipe and pull **Highlights** to `-45`.
  2. Add **Halation** (`40–65`), subtle **Bloom** (`20–30`), or a **Shadow-Retaining Mist** filter, plus `35mm` or `135` film grain.
  3. Cool the **Shadows** slightly toward cyan and warm the **Highlights** in **Color Grading**.
- **Classic B&W**:
  1. Turn on **Classic 8-Channel B&W Mixer**.
  2. Pull **Blue** and **Aqua** down (`-40`) for deep skies and lift **Orange** and **Yellow** (`+30`) for glowing streetlamps and warm facades.
  3. Lift the left black endpoint slightly in **Tone Curve** for gentle matte shadows.

### Workflow 5: On-Location Sony QR Import on Android (Intermediate)

**Goal**: Deliver 3 edited photos straight from your Sony camera without a laptop.

1. Open RawLab on Android and scan your Sony camera's Wi-Fi QR code.
2. Browse the RAW card slot and import your 3 picks (if Wi-Fi drops, reconnecting resumes without duplicates).
3. Apply a master recipe, refine white balance and tone curve, and export full-quality JPEGs.

### Workflow 6: ISO 6400 Low-Light Rescue With AI Denoise & Point Color (Advanced)

**Goal**: Clean heavy ISO 6400 noise while keeping crisp window edges and fixing mixed streetlamp color casts.

1. **AI Denoise**: On an Apple Silicon Mac, supported Windows PC, or Linux beta, enable **Quality** (or **Fast**) AI Denoise at `75%` blend. Press `1` and pan with `Space` to inspect both clean sky and fine building edges.
2. **Edge-masked sharpening**: Raise **Sharpening** with **Edge Masking** around `70%` so sharpening targets edges and leaves smooth sky untouched.
3. **Clean mixed casts**: Use **Point Color** to pull greenish or magenta streetlights back toward neutral, and press `Shift+G` for a brief 50% gray eye reset.
4. Export a **16-bit lossless TIFF** (Deflate) or a **Display P3 / sRGB** JPEG.

![Low-light night scene 100% crop comparison before and after noise reduction](../images/manual/workflow-denoise-en.jpg)
*Figure 13-3: Before-and-after crop showing chroma and luma noise cleaned up while preserving architectural edge detail.*

### Workflow 7: Dual-Track HDR Sunset (Advanced)

**Goal**: Keep glowing sunset highlights on HDR screens while making sure the SDR fallback looks balanced everywhere else.

1. Open the HDR photo (or switch an eligible RAW to **HDR Mode**) and complete your main color grade.
2. Open **HDR Rendition** and set **HDR Peak Limit** so the brightest clouds retain texture without glaring.
3. Tune **SDR Base Exposure**, **Contrast**, and **Saturation** so standard screens see a natural, rich sunset too.
4. Press `Cmd/Ctrl+Shift+E` to export **HDR JPEG** (or **HDR HEIF** on supported Mac/iOS). For scripted batch rendering from the command line, see [Section 16](#16-advanced-reference-cli--mcp-automation).

### Workflow 8: Analog Darkroom, Negative Scan & Darkroom Assistant (Intermediate)

**Goal**: Compare Darkroom Print vs. Negative Scan on one RAW, or collaborate with the optional local Darkroom Assistant on Mac and Windows.

- **Darkroom Print vs. Negative Scan**:
  1. Balance base exposure, white balance, and horizon first so film density behaves predictably.
  2. In **Looks → Analog Darkroom → Film Emulsion**, pick `Portra 400` or `800T Halation-Free` and set your film format (`35mm`, `120`, etc.).
  3. Switch between **Darkroom Print** (for deeper contrast) and **Negative Scan** (try one of the 8 starting presets, then nudge **Scan Exposure**, **Contrast**, or **CMY** filtration). Check **Pro Scopes** on desktop to verify highlight roll-off.
- **Desktop Darkroom Assistant (Mac & Windows)**:
  1. Open a photo, pin 2–4 canvas sample points on key areas (sky, subject, shadows) if helpful, and open **Darkroom Assistant** (configured under **Settings → Smart Assistant** using a local Ollama/LM Studio server by default).
  2. Describe the look you want (for example, recovering highlights, keeping skin tones natural, or turning on and dialing Wavelet Denoise for a high-ISO shot) and click **Suggest Edits** (**Run Assistant** on Windows). RawLab automatically saves a baseline snapshot before touching any slider.
  3. Watch each suggested light, color, and Wavelet Denoise (luminance, chroma, and coarse noise) step in live preview — large exposure or shadow jumps ask for your confirmation, and clicking **Stop** returns immediate control at any moment.
  4. Compare with the split view, then click **Apply** (**Apply Proposal** on Windows); one `Cmd/Ctrl+Z` still takes you all the way back to the baseline.

---

## 14. Global Settings, Local Storage, Privacy & Troubleshooting

<!-- manual-meta: id="settings-troubleshooting" tag="Settings & Help" difficulty="beginner" -->

### Five Unified Settings Categories (`Cmd+,` / `Ctrl+,`)

1. **General**: Six interface languages (`简体中文`, `English`, `日本語`, `Deutsch`, `Español`, `Français`), desktop **Inspector Expansion Mode**, and **Photo Margins** (off by default).
2. **Performance & AI**:
   - **Rendering Acceleration**: **GPU Auto** (default, falls back safely to CPU if needed), **Force GPU** (reports errors instead of falling back), or **CPU Only**.
   - **AI Denoise Model Management**: Download the AI denoise model on demand, view its noncommercial license, or click **Delete downloaded model** to free ~124 MB (Mac) or ~249 MB (Windows).
   - **Select Subject / Select Object Models**: Check storage usage or click **Remove Downloaded Models**. Mac stores only the Select Object model. On iPhone and iPad these controls sit directly in **Settings**; on Android they appear together in **Settings → Storage & Cache**; on Linux beta they live in **View → AI Denoise Model Package…**.
3. **Storage & Cache**: Clear thumbnail caches without touching your original photos, saved edits, presets, or imported looks.
4. **Privacy & Updates**:
   - **Anonymous Usage Statistics**: Opt out anytime; never collects photos, previews, file names, paths, or camera EXIF ([details](../reference/rum-analytics.md)).
   - **Diagnostic Logging**: Off by default; runs for 30 minutes, strips personal paths and file names, and stays offline unless you choose to export it ([details](../reference/diagnostic-logging.md)).
   - **Software Updates (Desktop)**: Checks automatically by default; optional install on quit.
5. **Smart Assistant (Mac & Windows)**:
   - **Darkroom Assistant**: Connects to a local **Ollama** or **LM Studio** server by default so photos never leave your computer. Optional cloud providers require explicit confirmation before uploading a preview and store your key in the system keychain.
   - **External Agent Takeover**: Strictly local to your account (no open network ports), prompts for consent before connecting, previews without saving until approved, and can be stopped or undone instantly.

![RawLab for Mac unified 5-tab Global Settings window showing Performance and AI controls](../images/manual/mac-settings-en.jpg)
*Figure 14-1: Press `Cmd+,` on Mac (or `Ctrl+,` on Windows) to manage General, Performance & AI, Storage & Cache, Privacy & Updates, and Smart Assistant.*

### Local Data Storage & Version Compatibility

Your edits, named snapshots, and presets are saved locally on your device:

- **macOS**: `~/Library/Application Support/RawLab/`
- **Windows**: `%LOCALAPPDATA%\RawLab\`
- **Linux beta**: `~/.local/share/RawLab/`
- **iPhone / iPad / Android**: Private app storage

**Daily Automatic Backups & Corruption Recovery**: On desktop (Mac, Windows, and the Linux beta), RawLab creates up to one background daily backup of your edit and preset libraries inside each store's `Backups/` folder (`Edits/Backups/edits-YYYY-MM-DD.db` and `Presets/Backups/presets-YYYY-MM-DD.db`). Empty libraries and libraries unchanged since the previous backup are skipped, and the 10 most recent distinct backups are kept per library (older ones are pruned automatically). If `edits.db` is damaged or missing when opened, RawLab preserves the damaged file, if there is one, as `edits.db.corrupt-*` in the same folder, restores from the newest verified backup without modifying the original backup file, and shows a notice; if no usable backup is found, it creates a fresh empty library and notifies you. (Not included on iPhone, iPad, or Android.)

**Edits Follow Your Photos**: On desktop, your saved adjustments and named snapshots stay with the photo even if you rename it, move it to another folder, copy it, move it to a different drive, or restore it from a backup. A copied photo starts with the same adjustments, and edits made afterward remain independent for each copy. On Linux, star ratings, pick/reject flags, and color labels follow along as well. If the file contents at an existing path change (for example, after another app rewrites the file or you replace it with a different photo), RawLab asks once before opening, batch exporting, or batch synchronizing whether to keep the previous adjustments.

> **Compatibility with RawLab 0.19.2 and earlier**: Upgrade all devices that share an edit or preset library together, and avoid opening 0.20 libraries in 0.19.x apps. Back up your library folder first if you may roll back. Listing `0.20` snapshots in `0.19.2` shows them as unusable in `0.19.2`, though they recover automatically back in `0.20` (unless a conflicting snapshot with the same name was created meanwhile). On Mac, iPhone, iPad, Android, and Windows, 0.19.2 rejects 0.20 edits and format 6 master recipes (on Windows 0.19.2, older-version edits switched to the new preview brightness baseline can still downgrade to scene brightness, and Android 0.19.2 cannot list presets if a 0.20 preset is present). On Linux `0.19.0`–`0.19.2`, opening 0.20 edits does not warn — it clamps the processing version to `4`, reverts preview brightness to legacy on save, and ignores format 6 recipe overlays. See the [0.20.0 Release Notes](../releases/v0.20/v0.20.0.md#compatibility-and-upgrading) for full details.

### Troubleshooting Matrix

| Symptom | Likely Cause | Fix |
| --- | --- | --- |
| macOS blocks first launch (“unidentified developer”) | Self-signed release build without Apple notarization | **System Settings → Privacy & Security → Open Anyway** |
| Windows SmartScreen warning | Installer is not commercially Authenticode-signed | **More info → Run anyway** (auto-updates still verify signatures) |
| AI Denoise missing or disabled | Intel Mac, mobile, model not downloaded, or unsupported graphics card | Requires Apple Silicon Mac, Windows x64 Direct3D 12 GPU, or Linux with Vulkan; download in **Settings → Performance & AI** or see the [AI Model Installation Guide](ai-model-installation.md) |
| “Select Subject / Select Object is not supported” or buttons missing on Android | Unsupported graphics hardware or older OS; Intel Macs do not include Select Object | Check hardware requirements in [Section 8.2](#82-select-subject--select-object-automatic-masks) and update graphics drivers, or use brush/gradient/range masks. On dual-GPU Linux PCs, pick one GPU per [Section 5 of the AI guide](ai-model-installation.md#5-linux-beta) |
| Selection model download stops partway | Network drop, GitHub unreachable, or low storage | Check network and free space, then click download again — it resumes where it left off |
| “There isn’t enough free memory” during automatic selection | Other apps are using memory or graphics memory | Close other apps and try again; on Android, switch Select Subject to **Balanced** or **Fast** |
| “The photo settings changed. Select again.” | Lens correction changed after the mask was created | Run Select Subject / Select Object again, or revert lens correction |
| “The edges weren’t refined this time” | Edge refinement failed, so the coarser mask was kept | Select the **Image Mask** component and refine with the brush or **Edge Feather** |
| “The selected AI GPU is unavailable” | Chosen graphics card was removed or disabled | Re-select **AI denoise GPU** in Windows **Settings → Performance & AI** or click **AI denoise GPU…** on Linux |
| Error on large exports or masks | Acceleration set to **Force GPU** under tight graphics memory | Switch back to **GPU Auto** in **Settings → Performance & AI** (or use **Fast** AI denoise) |
| “Missing external look” banner | Imported `.cube`, `.rlook`, or `.dcp` file moved or deleted | Restore the file, re-import it, or pick another look |
| Cannot add Local Masks or Spot Heal in HDR mode | Local Masks and Spot Heal apply to SDR edits only | Switch to the SDR track for local retouching |
| Android refuses to install release APK over existing app | Installed app is a differently signed debug build | Export finished photos, uninstall the debug app, then install the release APK |
| Android shows an extra Wi-Fi prompt for Sony camera | System WPA3 hotspot confirmation | Tap **Connect / Allow** once |
| iOS Sony camera connection fails on newer bodies (e.g. α7 V) | iOS wireless tethering is still in **Preview** | Use Android for wireless tethering or transfer via card reader |
| Sigma X3F at `-2 EV` looks brighter and softer than Sigma Photo Pro | RawLab applies exact linear exposure scaling after caching the base decode, keeping extra highlight headroom | Expected behavior; add slight Contrast or pull Exposure a little further with Highlights/Shadows to match SPP contrast |
| Negative Scan preset label changes to **Custom** | A scan slider was nudged manually | Expected behavior; pick any of the 8 presets again to return to its defaults |
| Very large photo (`100–200 MP`) renders in strips or switches down | Automatic graphics-memory protection prevented out-of-memory failure | Expected under **GPU Auto**; leave **GPU Auto** enabled |
| “Adjustments Not Saved” appears when closing or switching photos (“The photo may have been moved or deleted, or the drive may have been disconnected.”) | On Mac or Windows, the original photo was moved or deleted, or its external drive disconnected, before pending edits could be saved | Reconnect the drive or put the file back and try again; to discard those unsaved changes and leave cleanly, click **Close Without Saving** (or **Continue Without Saving**) — previously saved library records stay intact |
| A RAW file will not open and RawLab reports “Processing failed” | The file was damaged while it was copied or stored. Very light damage (up to 64 spots) still opens; anything worse is refused so you never get a garbled picture | Copy the file again from your card or a backup. For a Sigma X3F on Mac, you can also try the legacy rendering option |
| A Sigma X3F opens with colors that differ from the camera screen | The file has no calibration for the white balance you chose in camera, so RawLab used Auto or Daylight instead | Adjust **Temperature** and **Tint** as usual |
| A desktop app starts with “The edit library was damaged and restored from the … backup” or “The edit library was missing and restored from the … backup” | A power loss, an accidental deletion, or something similar damaged or removed the edit library, and RawLab restored the newest intact daily backup | Click **Close** and carry on. Edits made after the backup date may need to be redone; a damaged file is not deleted but kept in the same folder as `edits.db.corrupt-*` |

---

## 15. Desktop Keyboard Shortcuts

<!-- manual-meta: id="shortcuts" tag="Shortcuts" difficulty="beginner" -->

> **Tip**: Single-key shortcuts pause automatically while typing in a text or number field. Press `Esc` to close dialogs or cancel active drafts. On the Linux beta, press `?` anytime to view the full shortcut sheet.

### Workspaces & Viewport

| Action | macOS | Windows |
| --- | --- | --- |
| Selection / Editing / Preview mode | `G` / `D` / `F` | `G` / `D` / `F` |
| Toggle both sidebars | `Tab` | `Tab` |
| Toggle File Tree / Inspector | `Cmd+Opt+L` / `Cmd+Opt+A` | Toolbar toggle |
| Previous / Next photo | `←` / `→` | `←` / `→` |
| Toggle Fit ↔ 100% | Single click or `Z` | Single click or `Z` |
| Fit / 100% / Step zoom | `Cmd+0` / `1` (`Cmd+1`) / `+` `-` | `Ctrl+0` / `1` (`Ctrl+1`) / `+` `-` |
| Temporary Hand pan | Hold `Space` or middle mouse button + drag | Hold `Space` or middle mouse button + drag |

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
| Auto Adjust | `Cmd+U` | `Ctrl+U` |
| Undo / Redo | `Cmd+Z` / `Cmd+Shift+Z` (`Cmd+Y`) | `Ctrl+Z` / `Ctrl+Shift+Z` |
| Copy / Paste / Reset Adjustments | `Cmd+Shift+C` / `V` / `R` | `Ctrl+Shift+C` / `V` / `R` |
| Open Global Settings | `Cmd+,` | `Ctrl+,` |

---

## 16. Advanced Reference: CLI & MCP Automation

<!-- manual-meta: id="cli-mcp-appendix" tag="Automation" difficulty="advanced" -->

Scriptable pipelines and AI agents invoke the exact same C++17 core through `sony2fuji` and `rawlab_mcp`.

### Bundled CLI Path & Optional Shortcut

Desktop packages bundle `sony2fuji` ready to run (no separate build required):

- **macOS**: `"/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji"` (keep quotes around the path because of the space). Open RawLab once and allow it (see [Section 3](#3-download-installation--first-launch-approval)) before the first use, otherwise macOS blocks it. Bundled film emulsion assets load automatically from the app bundle; bundled LUTs live in `"/Applications/RawLab Mac.app/Contents/Resources/LUTs"` and the Lensfun database in `"/Applications/RawLab Mac.app/Contents/Resources/Lensfun"`.
- **Windows**: `sony2fuji.exe` inside the installation or portable folder.
- **Linux beta**: `./RawLab-Linux-<version>-x86_64.AppImage --cli ...`.

Copy-paste example on Mac:

```bash
"/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji" --version
"/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji" input.ARW --no-lut -o output/neutral.png
```

- `sony2fuji --version` prints the matching RawLab app version and build number.
- Direct `<input> -o <output>` mode is for RAW development only; passing a JPEG, PNG, HEIF, or `.tif` / `.tiff` file directly triggers early guidance to use `--recipe recipe.json` with a minimal example. For ordinary raster SDR recipes (`input.type == "raster"`), `edits.exposure` can be omitted and defaults to neutral exposure.

To type `sony2fuji` directly without administrator privileges, symlink it into your own `~/.local/bin` directory (make sure `~/.local/bin` is in your `PATH`):

```bash
mkdir -p ~/.local/bin
ln -sf "/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji" ~/.local/bin/sony2fuji
```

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

- **Auto Adjust (`--auto-adjust`)**: Uses scene-aware rules (daylight, flat haze, shade, bright skies, night, lamps, snow, high key, silhouette, sunset) for Processing `v5` RAW photos and raises color noise reduction at high effective ISO (`>= 2500`). Pass `--scene` to supply a scene hint. Ordinary photos also start on Processing `v5` in `--auto-adjust` (using v5 display tone, relative white balance, and vibrance scaling), while `v1`–`v4` recipes keep their existing results.
- **New-photo defaults**: `--analyze` without a recipe, MCP `sync_photo_edit`, and `save_preset` start new photos on Processing `v5`, and turning off capture sharpening (`raw_detail: "off"`) works on new RAW photos at Processing `v5`.
- **Edit JSON & SQLite storage**: Edit JSON emits the lowest compatible `schema_version` required by active features (up to `v29` for `preview_display`). Desktop libraries use SQLite WAL (`edits.db` / `presets.db`).

### Local MCP Server (`rawlab_mcp`)

`rawlab_mcp` runs locally over stdio with no open network ports:

- **10 default read & sandboxed render tools**: `capabilities`, `validate_recipe`, `image_info`, `render_preview`, `export_photo`, `diagnose_image`, `list_catalog_looks`, `inspect_xmp`, `probe_camera_input_profile`, `list_dng_embedded_profiles`.
- **8 GUI sync tools (`--enable-gui-sync`)**: `save_preset`, `sync_photo_edit`, 5 named snapshot tools, and `import_xmp_preset`.
- **8 desktop takeover tools (`--enable-takeover`)**: `takeover_*` IPC session controls plus `darkroom_assist`, supporting **macOS** (local UDS), **Windows** (Named Pipe), and the **Linux beta** (local UDS, enabled via **View → Agent Window Takeover…**). Both desktop takeover and the built-in Darkroom Assistant read and write the four wavelet denoise parameters (`detail.denoise.enabled`, `luma`, `chroma`, `coarse`; SDR only).

- Core & CLI reference: [Core & CLI Guide](../../lutools/README.md)
- Edit JSON schema specification (`v1`–`v29`): [Edit JSON & Agent Interface](../../lutools/docs/edit-json.md)
- MCP installation & client setup: [RawLab MCP Documentation](../../tools/mcp/README.md)
