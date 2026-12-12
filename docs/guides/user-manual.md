# RawLab User Manual (v0.16.0)

[English](user-manual.md) | [简体中文](user-manual.zh-CN.md) | [Interactive Online Manual (GitHub Pages)](https://dancancer.github.io/RawLab/en/) | [Official Website](https://raw-lab.io)

> This guide is written for photographers and everyday creators using **RawLab v0.16.0 (Build 30)** on macOS, Windows, iPhone, iPad, and Android. It takes you from a 5-minute quick start through culling, RAW & HDR color grading, local masking, spot healing, real-world tiered editing workflows, Sony wireless tethering, troubleshooting, and keyboard shortcuts.

---

## Table of Contents

1. [Quick Start: Develop Your First RAW Photo in 5 Minutes](#1-quick-start-develop-your-first-raw-photo-in-5-minutes)
2. [Supported Formats & Platform Capabilities](#2-supported-formats--platform-capabilities)
3. [Download, Installation & First-Launch Approval](#3-download-installation--first-launch-approval)
4. [Workspaces, Fast Culling & Viewport Controls](#4-workspaces-fast-culling--viewport-controls)
5. [Film Looks, Master Recipes & Custom LUT Import](#5-film-looks-master-recipes--custom-lut-import)
6. [Light & Color: Exposure, Curves & Precision Grading](#6-light--color-exposure-curves--precision-grading)
7. [Film Optics, Spatial Detail & Hardware GPU AI Denoise](#7-film-optics-spatial-detail--hardware-gpu-ai-denoise)
8. [Local Masking & Spot Heal: Selective Finishing](#8-local-masking--spot-heal-selective-finishing)
9. [Crop, Geometry, Lens Correction & HDR Dual-Track Editing](#9-crop-geometry-lens-correction--hdr-dual-track-editing)
10. [Live Comparison, Quantitative Sampling & Inspection Overlays](#10-live-comparison-quantitative-sampling--inspection-overlays)
11. [Presets, Selective Sync & Safe Atomic Export](#11-presets-selective-sync--safe-atomic-export)
12. [Sony Wireless QR Import & Live-View Tethering](#12-sony-wireless-qr-import--live-view-tethering)
13. [Real-World Editing Workflows (Beginner · Intermediate · Advanced)](#13-real-world-editing-workflows-beginner--intermediate--advanced)
14. [Global Settings, Local Storage, Privacy & Troubleshooting](#14-global-settings-local-storage-privacy--troubleshooting)
15. [Desktop Keyboard Shortcuts](#15-desktop-keyboard-shortcuts)
16. [Advanced Reference: CLI & MCP Automation](#16-advanced-reference-cli--mcp-automation)

---

## 1. Quick Start: Develop Your First RAW Photo in 5 Minutes

<!-- manual-meta: id="quick-start" tag="Getting Started" difficulty="beginner" -->

**What is RawLab?** RawLab is a native cross-platform RAW and HDR photo editor that runs completely offline on your computer, phone, or tablet. It never alters your original camera files and never uploads your photos to the cloud.

### Five Steps to Your First Finished Export

1. **Open a photo or folder**: Launch RawLab and press `Cmd+O` (macOS) or `Ctrl+O` (Windows), or drag a folder straight into the window.
2. **Pick your starting look**: Open **Looks → Film** or **Master Recipes** in the right inspector, choose a look that fits your scene, and dial its **Strength (0–200%)**.
3. **Balance light and white balance**: Press `Cmd+U` (or `Ctrl+U`) for Auto Exposure, refine **Highlights** and **Shadows** under **Light**, and press `W` to click any neutral grey surface for instant white balance.
4. **Compare against the original**: Hold `\` to flash the unedited frame, or press `Shift+Y` to drag a live split wipe across the image.
5. **Export safely**: Press `Cmd+Shift+E` (or `Ctrl+Shift+E`) to export a color-managed sRGB JPEG (or HDR JPEG when editing in HDR mode).

![RawLab for Mac main editing workspace with file browser, canvas, histogram, and inspector](../images/readme/hero-mac-en.jpg)
*Figure 1-1: RawLab for Mac Editing workspace — folder browser on the left, live canvas and histogram in the center, categorized controls on the right.*

> **Tip**: Every slider change saves automatically to your local edit library. You can switch photos or quit RawLab anytime without losing work.

---

## 2. Supported Formats & Platform Capabilities

<!-- manual-meta: id="overview-capabilities" tag="Getting Started" difficulty="beginner" -->

### What Files Can You Open?

- **Camera RAW**: Sony (including ARW6 / α7 V / α1 II), Fujifilm, Canon (including EOS R50 V / PowerShot V1 / R6 III), Nikon (including validated Nikon HE), Panasonic (including S5 II RW2), Pentax, Hasselblad, DJI DNG, Apple ProRAW, lossy JPEG DNG, and other cameras supported by LibRaw 0.22.2. See [RAW Format Support](../reference/raw-format-support.md).
- **Sigma Foveon X3F**: Normal development and fast embedded thumbnail previews for DP1 / DP1S / SD14 / SD15, Merrill, and Quattro families. See [X3F Rendering](../../lutools/docs/x3f-rendering.md).
- **Phone HDR & Standard Photos**: Phone gain-map HDR JPEG / HEIF as well as everyday SDR JPEG, PNG, TIFF, and HEIF / HEIC files.

### Cross-Platform Capability Matrix

All four native apps share one core imaging engine so identical edits render identically across desktop and mobile. Platform-specific boundaries are listed below:

| Capability | macOS (Apple Silicon) | macOS (Intel) | Windows (x64) | Android | iPhone / iPad |
| --- | --- | --- | --- | --- | --- |
| Full RAW development, color science, curves & film optics | Yes | Yes | Yes | Yes | Yes |
| Local `Mask Stack v1` & `Spot Heal v1` (SDR) | Yes (Metal) | Yes | Yes (D3D11) | Yes (GLES 3.1) | Yes (Metal) |
| Hardware GPU acceleration (safe CPU fallback) | Metal | Metal | Direct3D 11 | OpenGL ES 3.1 | Metal |
| Hardware GPU AI denoise (DualDn, on-demand) | Yes (Core ML, ~588 MB) | **Not included** | Yes (DirectML GPU, ~294 MB) | Not included | Not included |
| Custom `.cube` / `.rlook` look import | Yes | Yes | Yes | Yes | No file picker yet |
| HDR editing & compatible export | macOS 15+ (HDR JPEG / HEIF) | macOS 15+ (HDR JPEG / HEIF) | Yes (HDR JPEG) | Yes (HDR JPEG) | iOS 18+ (HDR JPEG / HEIF) |
| Sony Wi-Fi camera import & live tethering | Experimental CLI | Experimental CLI | Not included | **Supported** | **Preview** |
| In-app automatic updates | Sparkle (EdDSA signed) | Sparkle (EdDSA signed) | Velopack Setup (P-256 signed) | Manual APK install | Manual re-signed IPA |

---

## 3. Download, Installation & First-Launch Approval

<!-- manual-meta: id="installation" tag="Getting Started" difficulty="beginner" -->

Download official packages and `SHA256SUMS.txt` verification files from the [Official Download Page](https://raw-lab.io/download/) or [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest). See [Installation Guide](installation.md) for checksum details.

### macOS (macOS 14+, macOS 15+ for HDR Editing)

1. Download `RawLab-Mac-0.16.0-arm64.zip` (Apple Silicon) or `RawLab-Mac-0.16.0-x86_64.zip` (Intel).
2. Unzip and drag `RawLab Mac.app` into a user-writable folder such as `/Applications`.
3. On first launch, if macOS blocks the app, open **System Settings → Privacy & Security**, scroll to the bottom, and click **Open Anyway**.

> **Note**: macOS builds use a fixed self-signed certificate with Sparkle EdDSA update verification and are not Apple-notarized, so one-time Gatekeeper approval is expected.

### Windows (Windows 10 / 11 x64)

1. **Recommended**: Run `RawLab.Desktop-stable-Setup.exe` for per-user installation with P-256 signed automatic updates.
2. **Portable ZIP**: Extract `RawLab-Windows-0.16.0-x64.zip`, keep the entire folder intact, and launch `RawLab.exe` (manual updates only).
3. If SmartScreen appears on first launch, click **More info → Run anyway**.

### Android (Android 8.0+, ARM64 / x86_64)

1. Download and install the release-signed `RawLab-Android-0.16.0.apk`.
2. Future release APKs keep the same signing key so you can upgrade in place.

> **Warning**: If you previously installed a locally compiled Debug APK, Android cannot overwrite it with the release APK. Export important edits first, uninstall the debug build, then install the release APK.

### iPhone / iPad (iOS 18+)

RawLab publishes an unsigned package (`RawLab-iOS-0.16.0-unsigned.ipa`) that requires your own signing and provisioning workflow. Follow the step-by-step [iPhone Installation Guide](ios-installation.md).

---

## 4. Workspaces, Fast Culling & Viewport Controls

<!-- manual-meta: id="workspaces-ui" tag="Interface" difficulty="beginner" -->

On desktop, RawLab separates your workflow into three focused workspaces — **Selection**, **Editing**, and **Preview** — each one keystroke away.

### Three Desktop Workspaces

1. **Selection Mode (`G`)**: Review a whole shoot as a thumbnail grid. Edited photos automatically show a **pencil badge** and display thumbnails reflecting your saved adjustments. On Windows, bounded LRU caching and fast SMB pre-reads keep large local and NAS folders smooth.
2. **Editing Mode (`D`)**: Browse files on the left, inspect your canvas in the center, and grade on the right. Step through photos with `←` / `→` and press `Tab` to toggle both sidebars simultaneously.
3. **Preview Mode (`F`)**: Hides all sidebars and toolbars for distraction-free inspection; press `F` again to return to editing.

![RawLab for Mac Selection workspace showing grid view and edited badges](../images/readme/mac-select-en.jpg)
*Figure 4-1: Selection workspace highlights edited frames with pencil markers and live effect thumbnails.*

![RawLab Windows native editing workspace with Master Recipes and live histogram](../images/readme/windows-editor-en.jpg)
*Figure 4-2: Native Windows workspace with Master Recipes, real-time histogram, and high-speed SMB thumbnail caching.*

### Viewport Zoom, Panning & Panel Behavior

- **Single-Click `Fit ↔ 100%` Toggle**: Click once anywhere on the canvas (or press `Z`) to jump between Fit and 100% actual pixels centered around your cursor, clamped flush against image edges with zero blank-margin dead zones.
- **Hand Pan**: Hold **`Space`** while zoomed in and drag across the image. Use `Cmd/Ctrl+0` for Fit, `1` for 100%, and `+` / `-` for stepped zoom.
- **Three Inspector Expansion Modes**: Click the mode icon in the inspector header or open **Settings → General → Inspector Expansion Mode**:
  - **Exclusive**: Keeps one tool expanded at a time for clutter-free laptop screens.
  - **Category-Exclusive**: Keeps one category active while allowing multiple sub-tools inside it.
  - **Parallel**: Expands multiple regular grading categories simultaneously on wide monitors.
- **Right-Click Context Menus**: Right-click the canvas, filmstrip, or grid to quickly copy/paste adjustments, export, or reveal the original file on disk.

> **Note**: **Geometry & Lens**, **Local Masks**, **Spot Heal**, and **Quick Presets** stay canvas-exclusive when active, and only one canvas eyedropper can run at a time to prevent conflicting gestures.

### Tablet & Phone Workspaces

- **iPad Landscape**: Automatically uses a split-view desktop-style layout pairing a large canvas with a side adjustment inspector.
- **iPhone & Android Phones**: Pairs a pinch-zoomable canvas with thumb-friendly bottom tabs and sliders. Entering Geometry, Local Masks, or Spot Heal opens a dedicated **Apply / Cancel** workspace with two-finger pinch/pan gesture protection.

![RawLab for iPad landscape split-view workspace](../images/readme/ipad-editor-en.jpg)
*Figure 4-3: iPad landscape workspace gives you full side-by-side grading ergonomics.*

![RawLab iPhone compact mobile editing interface](../images/readme/iphone-editor-en.jpg)
*Figure 4-4: Compact iPhone workspace keeps one-handed controls, live histogram, and instant compare within thumb reach.*

![RawLab Android native editing interface](../images/manual/android-editor-en.jpg)
*Figure 4-5: Native Android Jetpack Compose editor shares the exact same category structure and real-time color engine.*

---

## 5. Film Looks, Master Recipes & Custom LUT Import

<!-- manual-meta: id="looks-luts" tag="Color & Grading" difficulty="beginner" -->

**Why start with a look?** In RawLab, film looks and master recipes anchor the aesthetic character of the color pipeline. Picking your base look before fine-tuning exposure and local masks gives more cohesive results in fewer steps.

### Applying Built-In Looks & 14 Master Recipes

1. Open the **Looks** category and browse **Film** simulations (Fujifilm F-Log2, Kodak Kodachrome / Portra / Ektar / Tri-X / T-MAX, Ricoh GR, Contax, and more) or the **14 Master Recipes**.
2. Use category tabs, keyword search, or **Recently Used** to find favorites fast.
3. Adjust **Strength (0–200%)**: pull down to `40%–80%` for subtle natural restraint, or push past `100%` up to `200%` for bolder analog character.

![RawLab for Mac Looks panel with film simulations, search, strength slider, and custom LUT import](../images/manual/mac-look-en.jpg)
*Figure 5-1: Looks inspector combining built-in film simulations, category filtering, search, 0–200% strength scaling, and `+` custom `.cube` / `.rlook` import.*

### Importing Custom `.cube` & `.rlook` Files (macOS / Windows / Android)

1. Choose **File → Import Look…** on desktop (or tap Import in the mobile Looks sheet).
2. Select a compatible `.cube` LUT or a `.rlook` file compiled from a DCP camera profile (evaluated directly by the shared core without 3D LUT baking loss).
3. Your imported looks appear in your custom collection for immediate preview and export. Format specifications live in [Universal LUT Contract](../reference/formats/universal-lut.md) and [Native DCP Look](../reference/formats/native-dcp-look.md).

> **Tip (Missing External Look Safeguard)**: If you open a photo whose external `.cube` or `.rlook` file was moved or deleted, RawLab enters a safe degraded mode with a clear banner instead of wiping your adjustments, and blocks ambiguous preset saves or copy operations until you restore the file or select another look.

---

## 6. Light & Color: Exposure, Curves & Precision Grading

<!-- manual-meta: id="light-color" tag="Color & Grading" difficulty="intermediate" -->

The **Light** and **Color** categories perform key tonal adjustments in scene-referred linear light so highlight roll-off stays smooth even in high-contrast RAW scenes.

### Light Controls & Tone Curve v2

1. **Core Dynamic Range**:
   - **Exposure (±5 EV)**: Shifts overall brightness in linear light; press `Cmd/Ctrl+U` for Auto Exposure.
   - **Highlights / Shadows**: Local-illumination adaptive recovery pulls back blown clouds and deep architectural shadows without murky grey halos.
   - **Whites / Blacks / Contrast**: Anchor both ends of the histogram cleanly.
2. **Tone Curve v2**:
   - Switch between **Master RGB**, independent **R / G / B** channel curves, **Luminosity** curve (shapes contrast without shifting hue or saturation), and a **4-band Parametric Curve** with movable split points.
   - Drag black/white **endpoints freely along X and Y** for faded film blacks or soft highlight shoulders, or activate on-canvas targeting to drag tones straight on the photo.

![RawLab for Mac Light panel and Tone Curve v2 interactive graph](../images/manual/mac-light-curve-en.jpg)
*Figure 6-1: Desktop Light category and Tone Curve v2 with free endpoints, RGB/channel/Luminosity modes, 4-band parametric controls, and on-canvas targeting.*

![RawLab iPhone independent RGB channel tone curves](../images/readme/iphone-curve-en.jpg)
*Figure 6-2: Tone Curve v2 supports free endpoints and independent R/G/B channel sculpting on mobile as well.*

### Color Science Toolkit

- **White Balance & Eyedropper (`W`)**: Camera-space Temperature/Tint for RAW files and relative white balance for SDR rasters. Press `W` and click any neutral grey/white surface to neutralize color casts.
- **Vibrance & Saturation**: Favor **Vibrance** for portraits and landscapes — it lifts muted colors while protecting skin tones.
- **HSL (8 Color Channels)**: Independently adjust Hue, Saturation, and Luminance for Red, Orange, Yellow, Green, Aqua, Blue, Purple, and Magenta with direct on-canvas drag targeting.
- **Point Color (up to 8 Swatches)**: Sample any specific color on the canvas (such as cyan skies or warm terracotta tiles) and shift its hue, saturation, and luminance within a precise 3D HSB tolerance volume without affecting neighboring colors.
- **Selective Color**: 9 color ranges with Relative / Absolute CMYK controls for refined highlight warmth and neutral-tone cleanup.
- **Camera Calibration**: Shape Shadow Tint and Red / Green / Blue primary hue and saturation at the root of the color pipeline to unify color response across different cameras.
- **Color Grading v2**: Four independent color wheels (Shadows, Midtones, Highlights, Global) with per-zone luminance, **Blending**, and **Balance**.
- **Classic 8-Channel B&W Mixer**: Convert to monochrome and control tonal separation across 8 color filters — pull Blue/Aqua down to deepen skies and lift Orange/Red to brighten skin and warm stonework.

![RawLab for Mac Point Color 8 swatches, Camera Calibration, and Selective Color](../images/readme/mac-point-color-en.jpg)
*Figure 6-3: Point Color, Camera Calibration, and Selective Color isolate sky and mosaic accents while keeping stonework neutral.*

![RawLab for Mac Classic 8-channel B&W Mixer split comparison](../images/readme/mac-bw-mixer-en.jpg)
*Figure 6-4: Classic 8-Channel B&W Mixer with live split-wipe comparison.*

---

## 7. Film Optics, Spatial Detail & Hardware GPU AI Denoise

<!-- manual-meta: id="optics-detail-ai" tag="Color & Grading" difficulty="intermediate" -->

### Effects & the Film Optics Trio

1. **Micro-Contrast Shaping**:
   - **Texture**: Accentuates fine surface detail (brick, fabric, foliage) without disturbing broad light/dark balance.
   - **Clarity**: Enhances midtone local contrast.
   - **Dehaze**: Restores clarity through atmospheric mist and distant city haze.
2. **Halation & Bloom**:
   - **Halation** recreates warm red-orange emulsion scatter around bright lights, lanterns, and backlit glass.
   - **Bloom** adds a physical soft highlight glow that takes the harsh digital edge off point light sources.
3. **Negative Asymmetric Grain**:
   - Choose **`135`** or **`120`** format presets and refine Amount, Size, and Roughness for organic silver-halide grain concentrated naturally in midtones and shadows.

![RawLab for Mac Film Optics showing Halation, Bloom, and Negative Asymmetric Grain](../images/readme/mac-film-optics-en.jpg)
*Figure 7-1: Halation, Bloom, and Negative Asymmetric Grain impart authentic analog light behavior.*

### Detail: Sharpening, Defringe & Denoise

- **Luminance Sharpening USM v2**: Sharpens luminance only to avoid color-noise halos. Raise **Edge Masking** to restrict sharpening to crisp architectural edges while leaving skies and skin clean.
- **Defringe**: Eliminates purple and green chromatic aberration on backlit branches and high-contrast edges (works on both RAW and raster images).
- **Linear-Light Wavelet Denoise**: Separates luminance, chrominance, and coarse color-blotch suppression. Zoomed 1:1 ROI tiles reuse the global image noise model so zoomed views match full exports cleanly.

![RawLab for Mac Luminance Sharpening USM v2 and Edge Mask comparison](../images/readme/mac-spatial-detail-en.jpg)
*Figure 7-2: Luminance USM v2 with Edge Masking sharpens structural detail without amplifying sky noise.*

### Hardware GPU AI Denoise (DualDn, Desktop On-Demand)

For ISO 3200 / 6400+ night scenes, Apple Silicon Macs (Core ML) and Windows x64 PCs with a DirectML/D3D12 hardware GPU support native DualDn AI denoising:

1. Open **Detail → Denoise** (or **Settings → Performance & AI**).
2. Click **Download Model** on first use (~588 MB on macOS, ~294 MB on Windows) and wait for checksum verification.
3. Enable AI Denoise and blend from **0–100%** — values around `65%–85%` eliminate night-sky chroma noise while preserving natural micro-texture and sharp window lines.

![RawLab for Mac Detail Denoise panel with Hardware GPU AI Denoise and Linear-Light Wavelet controls](../images/manual/mac-denoise-en.jpg)
*Figure 7-3: Detail Denoise panel integrating on-demand hardware GPU AI Denoise (DualDn) alongside linear-light wavelet controls.*

> **Note**:
> - Installers do not bundle model weights to stay lightweight. You can remove the downloaded model anytime under **Settings → Performance & AI** to reclaim disk space.
> - AI denoising requires a supported hardware GPU and **never falls back to CPU neural inference**. Intel Mac and mobile builds omit AI denoising.
> - The DualDn / Restormer models carry a separate **noncommercial use only** license; see [Licensing & Attribution](../reference/licensing.md).

---

## 8. Local Masking & Spot Heal: Selective Finishing

<!-- manual-meta: id="local-edits" tag="Local Finishing" difficulty="intermediate" -->

> **Note**: In `v0.16.0`, **Local Masks (`Mask Stack v1`)** and **Spot Heal / Clone (`Spot Heal v1`)** are available for **SDR editing only** and are rejected on HDR targets.

### 8.1 Non-Destructive Local Masking (`Mask Stack v1`)

**When should you use local masks?** Whenever your overall exposure is right, but one region needs targeted treatment — darkening a bright sky, warming sunlit foliage, or cleaning shadows on a building facade without altering the rest of the frame.

#### Step-by-Step Local Mask Workflow

1. Open the **Local** category or trigger a mask directly with a shortcut (up to **16 layers** × **16 sub-components** per photo):
   - **`M`**: **Linear Gradient** for smooth sky/ground transitions.
   - **`Shift+M`**: **Radial Gradient** (with Midpoint and Feather) for subject spotlights.
   - **`K`**: **Edge-Aware Brush** with `Auto Mask` edge hugging, Density, Flow, and Erase mode.
   - Add **Luminance Range**, **Color Range** (3D HSB canvas eyedropper), or **Low-Sat Protect** (protects neutral white clouds and grey stone from accidental color casts) inside the layer stack.
2. **Refine with Boolean Composition**: Combine sub-components inside any layer using **Add / Subtract / Intersect / Invert** (for example, drag a Linear Gradient over the upper frame, then Subtract a spire with the Edge-Aware Brush).
3. **Check Coverage with Magenta Overlay**: Press **`O`** to toggle the view-only translucent **magenta overlay** (on by default while editing masks; never baked into exports).
4. **Resize Brush Quickly**: Press `[` / `]` to adjust brush radius and `Shift+[` / `Shift+]` to step feathering by ±5%.
5. **Apply 16 Independent Local Operators**: Tune Exposure, Temperature, Tint, Dehaze, Highlights, Shadows, Whites, Blacks, Contrast, free-endpoint local Tone Curve, Hue Shift, Saturation, Local Denoise, Clarity, Texture, and Sharpening (negative values soften gently).

![RawLab for Mac Local Masks Mask Stack v1 with linear gradient handle, real magenta overlay, and layer stack](../images/manual/mac-local-masks-en.jpg)
*Figure 8-1: Mask Stack v1 workspace showing live linear gradient handles, real translucent magenta mask overlay, boolean layer stack (up to 16×16), and 16 local operators.*

> **Tip**: Masks are stored in uncropped normalized source coordinates, so they stay locked onto the exact subject even if you rotate, straighten, correct perspective, or re-crop later.

### 8.2 Spot Heal & Clone (`Spot Heal / Clone v1`)

**When should you use Spot Heal?** Remove sensor dust spots, stray lamps, power lines, distant construction cranes, or distracting edge signs cleanly without leaving RawLab.

#### Step-by-Step Distraction Removal

1. Press **`Q`** or switch to **Spot Heal** under **Local** (up to **128 items** per photo).
2. Adjust radius with `[` / `]` and feather with `Shift+[` / `Shift+]` so the ring just clears the blemish.
3. **Stamp or Stroke**:
   - **Click** to place a **Circle** over dust spots or small lamps.
   - **Click and drag** to paint a **Stroke** capsule along wires, poles, or cranes.
4. **Choose Mode & Refine Source**:
   - **Heal** blends texture while matching the target's surrounding brightness and color gradient (ideal for skies, water, and smooth walls).
   - **Clone** copies exact texture pixels (ideal right beside crisp architectural edges).
   - **Auto** searches for the closest matching nearby texture off the UI thread; drag the connected source ring on the canvas anytime to switch that spot to **Manual** placement.

![RawLab for Mac Spot Heal and Clone v1 with capsule stroke, circle spot, and draggable source ring](../images/manual/mac-spot-heal-en.jpg)
*Figure 8-2: Spot Heal / Clone v1 workspace with stroke capsule, circle stamp, draggable manual source anchor, and Heal/Clone inspector controls.*

> **Tip**: Spot Heal executes right after basic exposure/WB and before looks, curves, and local masks, so healed areas automatically inherit your full color grade and film grain with no seams.

---

## 9. Crop, Geometry, Lens Correction & HDR Dual-Track Editing

<!-- manual-meta: id="geometry-hdr" tag="Local Finishing" difficulty="intermediate" -->

### 9.1 Crop, Straighten, Perspective & Lens Correction

1. Press **`R`** or open **Geometry & Lens** to enter the dedicated geometry draft mode.
2. Lock common aspect ratios (`3:2`, `4:3`, `16:9`, `1:1`) or crop freely, level tilted horizons, flip horizontally/vertically, and straighten converging architectural verticals with perspective controls.
3. Enable **Lens Correction** (powered by Lensfun profiles) to remove barrel/pincushion distortion, chromatic aberration, and lens vignetting; see [Lens Correction Reference](../reference/platforms/lens-correction.md).
4. Click **Apply** to commit, or **Cancel** (`Esc`) to discard the draft cleanly.

![RawLab for Mac Geometry and Lens exclusive draft workspace with rule-of-thirds crop grid and Apply/Cancel bar](../images/manual/mac-geometry-en.jpg)
*Figure 9-1: Press `R` to enter the exclusive Geometry & Lens draft showing rule-of-thirds crop grid, straighten slider, perspective/lens tabs, and explicit Cancel/Apply actions.*

### 9.2 HDR Dual-Track Editing & SDR Fallback

On supported systems (macOS 15+, iOS 18+, Windows, Android), phone gain-map HDR JPEG / HEIF, camera RAW, and Apple ProRAW files support dedicated HDR editing:

1. Switching to **HDR Mode** maintains **separate HDR and SDR edit tracks** for the same photo without overwriting each other.
2. The **HDR Rendition & SDR Base** panel unlocks:
   - **HDR Peak Limit (EV)**: Keeps bright specular highlights comfortable on HDR displays.
   - **SDR Base Exposure / Contrast / Saturation**: Controls how the photo renders when displayed on standard SDR monitors or social feeds.
3. Press `Cmd/Ctrl+Shift+E` to export standard gain-map **HDR JPEG**, choose **HDR HEIF** on supported macOS/iOS systems, or export an explicit SDR deliverable.

---

## 10. Live Comparison, Quantitative Sampling & Inspection Overlays

<!-- manual-meta: id="inspection-compare" tag="Interface" difficulty="intermediate" -->

Every comparison view and diagnostic overlay is strictly **view-only** and never affects exported pixels.

![RawLab for Mac Before/After split-wipe comparison](../images/readme/mac-compare-en.jpg)
*Figure 10-1: Press `Shift+Y` to drag a real-time split divider and verify color and detail changes in place.*

![RawLab for Mac Quantitative Sampling Monitor with pinned RGB/HSB anchors and histogram cursor](../images/manual/mac-inspect-en.jpg)
*Figure 10-2: Quantitative Sampling Monitor with pinned anchors #1 and #2 showing exact before/after RGB & HSB readouts synchronized with the histogram luma cursor.*

| Inspection Tool | Desktop Shortcut / Access | When to Use It |
| --- | --- | --- |
| **Hold Before** | Hold `\` | Briefly check the original image; release to return immediately |
| **Side-by-Side Compare** | `Y` (press again to close) | Evaluate broad tonal balance next to the neutral rendering |
| **Split-Wipe Compare** | `Shift+Y` (press again to close) | Inspect exact pixel alignment of denoise, sharpening, or color shifts |
| **Clipping Warnings** | `J` | Spot blown highlights and crushed blacks before export |
| **50% Neutral Gray Rest Layer** | `Shift+G` | Reset eye white-balance adaptation during long grading sessions |
| **Photo Info Overlay** | `I` | Cycle camera, lens, exposure metadata, and dimensions on screen |
| **Histogram & RGB/HSB Sampling** | View → Histogram / Canvas Probe | Read live local `RGB + HSB` values, histogram luma cursor, and pin up to **4 geometry-tracking anchor points** |
| **Five Visual Overlays** | Inspection Menu | Value Sketch, Warm/Cool B&W Contrast, Oversaturation Heatmap, Skin Hue Amplifier, and 50% Neutral Gray |

---

## 11. Presets, Selective Sync & Safe Atomic Export

<!-- manual-meta: id="presets-batch-export" tag="Tethering & Export" difficulty="beginner" -->

### Presets & Selective Copy/Paste

1. **Save Quick Presets**: Store your favorite grading combinations under **Quick Presets** for one-click reuse.
2. **Selective Copy & Paste**:
   - Press `Cmd/Ctrl+Shift+C` on a finished photo, pick exact categories to copy, and review the previewed parameter values.
   - Press `Cmd/Ctrl+Shift+V` on target photos to paste cleanly.
   - **Safe Default**: `local_masks` and `spot_heal` stay **unchecked by default** across all copy scopes so photo-specific strokes never spill accidentally across a sequence; opt in manually for tripod series.
3. **JSON Recipe Exchange**: Use **Edit → Export / Import Adjustment JSON…** to share exact recipes across devices, collaborators, or CLI/MCP pipelines.
4. **History & Safe Reset**: Undo (`Cmd/Ctrl+Z`), Redo (`Cmd/Ctrl+Shift+Z`), open **Session History**, or reset everything with confirmation (`Cmd/Ctrl+Shift+R`).

![RawLab for Mac Selective Copy Adjustments dialog with opt-in Local Masks and Spot Heal checkboxes](../images/manual/mac-copy-adjustments-en.jpg)
*Figure 11-1: Selective Copy Adjustments dialog (`Cmd/Ctrl+Shift+C`) previews exact field counts per category while keeping Local Masks and Spot Heal unchecked by default.*

### Resumable Batch Export & Output Formats

1. Multi-select photos in **Selection Mode (`G`)** or open **File → Batch Edit… / Batch Export with Current Adjustments…**.
2. RawLab **freezes each photo's parameters and look copy** when the batch starts, processes concurrently in the background, and lets you cancel or retry individual failed items cleanly.

| Format | Best For & Color Guarantees |
| --- | --- |
| **JPEG (8-bit)** | Embeds `sRGB IEC61966-2.1` ICC profile with deterministic 8-bit dithering to eliminate sky banding |
| **16-bit Integer RGB PNG** | Lossless 16-bit precision for print proofing, archival masters, or downstream retouching |
| **16-bit Rendered DNG** | Includes an embedded preview for DAM workflows; see [Color Contract](../../lutools/docs/color-contract.md#rendered-dng) |
| **HDR JPEG / HDR HEIF** | Preserves HDR gain maps (HDR HEIF on supported macOS/iOS) with clean SDR display fallback |

> **Tip**: Export at original size or specify a target long edge with post-resize **Output Sharpening** (`Off` / `Low` / `Standard` / `High`). Every export preserves EXIF metadata and writes atomically through a temporary file so interrupted exports never corrupt existing files.

---

## 12. Sony Wireless QR Import & Live-View Tethering

<!-- manual-meta: id="sony-wifi" tag="Tethering & Export" difficulty="intermediate" -->

Transfer RAW files straight from your Sony camera to your phone without a card reader, or tether live view on location.

> **Platform Status**: **Officially supported on Android**; **Preview on iOS** (see [v0.16.0 Release Notes](../releases/v0.16/v0.16.0.md) for current SSH parity notes).

### Step 1: Pair via QR Code

1. Open your Sony camera's smartphone transfer / Wi-Fi pairing menu to display its QR code.
2. Open **Camera Import / Tethering** in RawLab mobile and scan the QR code to join the camera hotspot automatically.
3. For newer bodies requiring **SSH Access Authentication** (such as α7C II / α7 V), enter the camera credentials once when prompted. Android enforces single-attempt protection to avoid camera lockout.

### Step 2: Dual-Slot & Incremental Import

1. Switch freely between **Slot 1** and **Slot 2** to browse RAW and JPEG thumbnails.
2. Previously imported files are tracked automatically — if the connection drops, reconnect and resume incrementally without duplicates, or enable resized JPEG transfer for rapid social sharing.

![Android Sony wireless camera import screen](../images/readme/android-camera-import-en.jpg)
*Figure 12-1: Browse dual camera slots and import RAW or resized JPEG files incrementally on Android.*

### Step 3: Live-View Wireless Tethering

1. Switch to **Live Tethering** to stream live view from your camera onto your phone.
2. **Tap anywhere on the preview to focus**, switch focus area modes, trigger the shutter remotely, and pull fresh shots straight into RawLab for instant review and grading.

![Android Sony live-view wireless tethering screen](../images/readme/android-tether-en.jpg)
*Figure 12-2: Live-view framing, touch autofocus, and remote shutter release over camera Wi-Fi.*

---

## 13. Real-World Editing Workflows (Beginner · Intermediate · Advanced)

<!-- manual-meta: id="workflows-examples" tag="Workflows" difficulty="intermediate" -->

Follow these 7 end-to-end recipes scaled from beginner quick wins to advanced multi-stage finishing.

### Workflow 1: 5-Minute Travel RAW to Film Look (Beginner)

**Goal**: Turn a flat overcast street RAW into a crisp, natural film-styled JPEG.

1. Press `D` to open the photo, pick `Classic Chrome` or `Kodachrome 64` under **Looks → Film**, and set **Strength** to `85%`.
2. Press `Cmd/Ctrl+U` for Auto Exposure, then pull **Highlights** to `-35` and lift **Shadows** to `+25`.
3. Under **Effects → Grain**, select the `135` preset at `18%` strength.
4. Hold `\` to verify the transformation stays natural, then press `Cmd/Ctrl+Shift+E` to export.

### Workflow 2: Sync a 20-Shot Sequence & Batch Export in 30 Seconds (Beginner)

**Goal**: Match color across 20 photos from one location without copying photo-specific crops or spots.

1. Finish photo #1, press `Cmd/Ctrl+Shift+C`, verify **Looks / Light / Color / Effects** are checked (keeping `local_masks` and `spot_heal` unchecked), and copy.
2. Press `G` for Selection Mode, select the other 19 photos, right-click, and choose **Paste Adjustments**.
3. Select all 20 frames, choose **File → Batch Export…**, set a `2560 px` long edge with **Standard** output sharpening, and run in the background.

### Workflow 3: Architectural Finishing with Local Masks + Spot Heal (Intermediate)

**Goal**: Remove a background crane, deepen a washed-out sky, and revive foreground foliage without tinting white clouds.

1. **Clean distractions first**: Press `Q` for **Spot Heal** (`Heal` mode), size the ring with `[` / `]`, and paint a capsule stroke across the crane. If the auto source ring lands on masonry, drag it onto clean sky.
2. **Shape the sky**: Press `M` and drag a **Linear Gradient** down from the top. Press `O` to verify the magenta overlay covers the sky; if a tower crosses the horizon, Subtract it with the `Auto Mask` brush (`K`), then apply `-0.6 EV` exposure and `+15` dehaze.
3. **Target foliage safely**: Add a new mask layer with **Color Range** sampled on the foreground greenery, enable **Low-Sat Protect** to keep clouds pure white, and fine-tune local hue and saturation.
4. Press `Shift+Y` to sweep the split divider across all edges before exporting.

![Mask Stack v1 before and after real photo comparison on Seville Cathedral](../images/manual/workflow-mask-en.jpg)
*Figure 13-1: Workflow 3 Mask Stack v1 proof — isolated local masking recovers sky depth and architectural contrast without global clipping.*

![Spot Heal v1 2.2x loupe before and after comparison removing background crane](../images/manual/workflow-heal-en.jpg)
*Figure 13-2: Workflow 3 Spot Heal 2.2× loupe proof — removes the distant bridge crane cleanly while keeping surrounding bridge stonework and sky intact.*

### Workflow 4: Night Atmosphere — Analog Halation or Classic B&W (Intermediate)

**Goal**: Replace harsh digital night contrast with organic cinema glow or dramatic monochrome.

- **Cinema Color Route**:
  1. Pick a rich negative look or master recipe and lower **Highlights** to `-45` to preserve lantern core detail.
  2. Under **Effects**, dial **Halation** (`40–65`), **Bloom** (`20–30`), and `135` Negative Asymmetric Grain.
  3. Open **Color Grading v2** to add cool cyan to Shadows and warm amber to Highlights.
- **Classic B&W Route**:
  1. Enable **Classic 8-Channel B&W Mixer** under **Color**.
  2. Pull **Blue / Aqua** down (`-40`) for dramatic skies and lift **Orange / Yellow** (`+30`) to make warm facades and lights pop.
  3. In **Light → Tone Curve v2**, nudge the left black endpoint slightly upward for soft silver-gelatin blacks and add a gentle S-curve.

### Workflow 5: On-Location Sony QR Import & Cafe Delivery on Android (Intermediate)

**Goal**: Deliver 3 graded photos straight from your Sony camera on the road with no laptop.

1. Display the Wi-Fi QR code on your Sony camera and scan it inside RawLab on Android.
2. Browse your RAW card slot and import your 3 favorite frames (reconnecting resumes incrementally if interrupted).
3. Apply your go-to master recipe, refine skin balance with the white balance eyedropper and touch Tone Curve, and export full-quality JPEGs straight to your gallery.

### Workflow 6: ISO 6400 Low-Light Rescue with AI Denoise & Point Color (Advanced)

**Goal**: Clean heavy night-sky chroma noise at ISO 6400 while preserving razor-sharp skyscraper windows and fixing mixed neon color casts.

1. **Hardware GPU AI Denoise**: On Apple Silicon Mac or Windows x64 with DirectML GPU, enable DualDn AI Denoise at `75%` blend. Press `1` for 100% zoom and hold `Space` to inspect both deep sky and fine window grids.
2. **Edge-Masked Sharpening**: Under **Detail → Sharpening (USM v2)**, add crispness while pushing **Edge Masking** to ~`70%` so sharpening targets edges and leaves the clean sky untouched.
3. **Neutralize Mixed Casts**: Open **Color → Point Color**, sample magenta/green sky or signage casts, and steer them into clean deep navy and warm gold. Press `Shift+G` for a 3-second 50% neutral gray reset, then re-verify white balance.
4. Export a **16-bit lossless PNG** master plus a `2560 px` sRGB JPEG for web publishing.

![ISO 6400 night skyline 2.2x loupe comparison before and after Core ML AI Denoise](../images/manual/workflow-denoise-en.jpg)
*Figure 13-3: Workflow 6 ISO 6400 2.2× loupe proof — hardware GPU AI denoise eliminates chroma noise while keeping high-rise window lines crisp.*

### Workflow 7: Dual-Track HDR Sunset & Scripted CLI Batching (Advanced)

**Goal**: Make a gain-map HDR sunset shine on HDR phones while staying balanced on SDR displays — or automate hundreds of studio RAWs via CLI.

- **Dual-Track HDR**:
  1. Open the gain-map photo in **HDR Mode** and finalize primary exposure, tone curve, and color grading.
  2. Open **HDR Rendition & SDR Base**, cap **HDR Peak Limit** so sunlit clouds stay detailed, then tune **SDR Base Exposure and Contrast** for clean non-HDR fallback.
  3. Export **HDR JPEG** (or **HDR HEIF** on macOS/iOS).
- **Scripted CLI Pipeline**: Export your Edit JSON recipe from desktop and run it headlessly with `sony2fuji` (see Section 16) for bit-consistent batch processing.

---

## 14. Global Settings, Local Storage, Privacy & Troubleshooting

<!-- manual-meta: id="settings-troubleshooting" tag="Settings & Help" difficulty="beginner" -->

### Five Unified Settings Categories (`Cmd+,` / `Ctrl+,`)

1. **General**: Choose from 6 UI languages (Simplified Chinese, English, Japanese, German, Spanish, French), pick desktop **Inspector Expansion Mode**, and toggle **Photo Margins** (off by default for edge-to-edge canvas).
2. **Performance & AI**:
   - **Rendering Acceleration**: **GPU Auto** (default, safe CPU fallback), **Force GPU** (strict diagnostics, fails cleanly rather than faking GPU success), or **CPU Only**.
   - **AI Denoise Model Management**: Check installation status, download on demand, view noncommercial licenses, or click **Delete downloaded model** to free ~294–588 MB.
3. **Storage & Cache**: Inspect and clear edited thumbnail caches. **Clearing cache never removes original photos, saved edits, presets, or imported looks.**
4. **Privacy & Updates**:
   - **Anonymous Usage Analytics (RUM)**: Toggle off anytime; events never include pixels, previews, filenames, paths, or EXIF ([RUM Contract](../reference/rum-analytics.md)).
   - **Diagnostic Logging**: **Off by default**; when turned on for troubleshooting, records a 30-minute lease with local paths and media filenames scrubbed ([Diagnostic Logging Contract](../reference/diagnostic-logging.md)).
   - **Software Updates (Desktop)**: Automatic update checks enabled by default; check manually or opt in to install on quit.
5. **Smart Assistant**: Reserved placeholder for future releases; strictly offline by default and never uploads original photos.

![RawLab for Mac unified 5-tab Global Settings window showing Performance and AI controls](../images/manual/mac-settings-en.jpg)
*Figure 14-1: Press `Cmd+,` (or `Ctrl+,` on Windows) to open unified Global Settings across General, Performance & AI, Storage & Cache, Privacy & Updates, and Smart Assistant.*

### Where Your Local Data Lives

Since `v0.15.0`, edits and presets are stored locally in SQLite 3.54.1 WAL databases (`edits.db` and `presets.db`):
- **macOS**: `~/Library/Application Support/RawLab/`
- **Windows**: `%LOCALAPPDATA%\RawLab\`
- **Android / iOS**: App private sandbox storage

> **Note**: SDR recipes upgrade to `schema_version = 22` only when `local_masks` or `spot_heal` is active (`v0.15.x` and earlier clients skip `v22` records); edits without local masks/spot heal remain backward-compatible.

### Troubleshooting Matrix

| Symptom | Likely Cause | Step-by-Step Fix |
| --- | --- | --- |
| macOS blocks first launch ("unidentified developer") | Fixed self-signed release build without Apple notarization | Open **System Settings → Privacy & Security**, scroll down, and click **Open Anyway** |
| Windows SmartScreen blue warning dialog | Release installer does not use commercial Authenticode | Click **More info → Run anyway**; future in-app updates verify P-256 signatures automatically |
| AI Denoise missing or disabled | Intel Mac, mobile device, missing model download, or non-DirectML GPU | Requires Apple Silicon Mac or Windows x64 with DirectML/D3D12 GPU; download the model in **Settings → Performance & AI** |
| Rendering error on large exports or masks | Rendering Acceleration manually set to **Force GPU** under low VRAM | Open **Settings → Performance & AI** and switch back to **GPU Auto** for safe CPU fallback |
| "Missing external look" warning on an older photo | Referenced `.cube` or `.rlook` file was moved or deleted | Restore the file, re-import via **File → Import Look…**, or select a built-in look |
| Cannot add Local Masks or Spot Heal in HDR mode | `Mask Stack v1` and `Spot Heal v1` are SDR-only in `v0.16.0` | Switch to the SDR edit track for local edits; HDR paste automatically skips incompatible local groups |
| Android refuses to install release APK over existing app | Previously installed app was a differently signed local Debug build | Export finished photos/recipes first, uninstall the debug build, then install the release APK |
| Android prompts an extra Wi-Fi dialog on Sony WPA3 hotspot | System security confirmation when scan cache misses | Tap **Connect / Allow** once to complete pairing |
| iOS SSH authentication fails on newer Sony cameras (e.g., α7 V) | iOS wireless tethering is currently in **Preview** while PAM parity matures | Use Android for full wireless workflow, or transfer via card reader to iOS Files/Photos |
| Pink clipped highlights on older Sigma DP1 / DP1S / SD14 X3F files | Prior versions did not neutralize Classic TRUE clipped sensor triples | Update to `v0.16.0`, which automatically neutralizes Classic X3F highlight casts and applies an ISO 50 shoulder |

---

## 15. Desktop Keyboard Shortcuts

<!-- manual-meta: id="shortcuts" tag="Shortcuts" difficulty="beginner" -->

> **Tip**: Single-key canvas shortcuts pause automatically while typing in text or numeric fields. Press `Esc` to close active modals or cancel drafts.

### Workspaces & Viewport

| Action | macOS | Windows |
| --- | --- | --- |
| Selection workspace | `G` | `G` |
| Editing workspace | `D` | `D` |
| Toggle Preview workspace | `F` | `F` |
| Toggle both sidebars | `Tab` | `Tab` |
| Toggle File Tree / Inspector | `Cmd+Opt+L` / `Cmd+Opt+A` | Toolbar toggle |
| Previous / Next photo | `←` / `→` | `←` / `→` |
| Toggle Fit ↔ 100% | Single click or `Z` | Single click or `Z` |
| Fit to window | `Cmd+0` | `Ctrl+0` |
| Actual pixels (100%) | `1` or `Cmd+1` | `1` or `Ctrl+1` |
| Zoom in / out | `+` / `-` or `Cmd` + `+` / `-` | `+` / `-` or `Ctrl` + `+` / `-` |
| Temporary Hand pan | Hold `Space` + drag | Hold `Space` + drag |

### Comparison, Inspection & Tools

| Action | macOS | Windows |
| --- | --- | --- |
| Hold to view original (Before) | Hold `\` | Hold `\` |
| Toggle Side-by-Side compare | `Y` | `Y` |
| Toggle Split-Wipe compare | `Shift+Y` | `Shift+Y` |
| Toggle highlight/shadow clipping | `J` | `J` |
| Toggle 50% Neutral Gray rest layer | `Shift+G` | `Shift+G` |
| Cycle photo info overlay | `I` | `I` |
| Crop & Geometry | `R` | `R` |
| White Balance eyedropper | `W` | `W` |
| Spot Heal / Clone | `Q` | `Q` |
| Local Mask Brush | `K` | `K` |
| Local Mask Linear Gradient | `M` | `M` |
| Local Mask Radial Gradient | `Shift+M` | `Shift+M` |
| Toggle magenta mask overlay | `O` | `O` |
| Decrease / Increase brush or spot radius | `[` / `]` | `[` / `]` |
| Decrease / Increase feather (±5%) | `Shift+[` / `Shift+]` | `Shift+[` / `Shift+]` |

### File, Edit & Preferences

| Action | macOS | Windows |
| --- | --- | --- |
| Open photo | `Cmd+O` | `Ctrl+O` |
| Quick export primary format (JPEG / HDR JPEG) | `Cmd+Shift+E` | `Ctrl+Shift+E` |
| Auto Exposure | `Cmd+U` | `Ctrl+U` |
| Undo | `Cmd+Z` | `Ctrl+Z` |
| Redo | `Cmd+Shift+Z` (or `Cmd+Y`) | `Ctrl+Shift+Z` |
| Copy Adjustments… | `Cmd+Shift+C` | `Ctrl+Shift+C` |
| Paste Adjustments… | `Cmd+Shift+V` | `Ctrl+Shift+V` |
| Reset All Adjustments… | `Cmd+Shift+R` | `Ctrl+Shift+R` |
| Open Global Settings | `Cmd+,` | `Ctrl+,` |

---

## 16. Advanced Reference: CLI & MCP Automation

<!-- manual-meta: id="cli-mcp-appendix" tag="Automation" difficulty="advanced" -->

Power users and scriptable pipelines can invoke the exact same C++17 engine via the `sony2fuji` CLI or the local `rawlab_mcp` stdio server for bit-consistent renders outside the GUI.

### Beginner Example: Single & Shell-Batch RAW Development

```bash
# 1. Render a neutral 16-bit PNG reference without a LUT
sony2fuji input.ARW --no-lut -o output/neutral.png

# 2. Batch-apply an ETERNA LUT across a folder of Sony RAW files
mkdir -p output
for raw in photos/*.ARW; do
  [ -f "$raw" ] || continue
  name="$(basename "$raw" .ARW)"
  sony2fuji "$raw" -l /path/to/FLog2_to_ETERNA_65grid_V.1.00.cube -o "output/$name.jpg"
done
```

### Intermediate Example: Edit JSON Validation & Quantitative Sampling

```bash
# Validate a v22 Edit JSON recipe (including local_masks and spot_heal)
sony2fuji --recipe recipe.json --print-recipe --json

# Run B->S->H histogram diagnostics and sample RGB/HSB at normalized coordinates
sony2fuji --recipe recipe.json --analyze --sample 0.50,0.22,sky --sample 0.45,0.68,subject --json
```

### Local MCP Server (`rawlab_mcp`)

`rawlab_mcp` runs locally over stdio with no open network ports. By default it exposes 7 read-only/sandboxed tools (`capabilities`, `validate_recipe`, `image_info`, `diagnose_image`, `list_catalog_looks`, `render_preview`, `export_photo`); explicit `--enable-gui-sync` opts in to syncing presets and edits with the desktop store.

- Core & CLI build/flags reference: [Core & CLI Guide](../../lutools/README.md)
- Edit JSON schema specification: [Edit JSON & Agent Interface](../../lutools/docs/edit-json.md)
- MCP installation & client setup: [RawLab MCP Documentation](../../tools/mcp/README.md)
