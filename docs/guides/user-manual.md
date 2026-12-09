# RawLab User Manual (v0.16.0)

[English](user-manual.md) | [简体中文](user-manual.zh-CN.md)

> This manual covers **RawLab v0.16.0 (Build 30)** across macOS, Windows, iPhone / iPad, and Android — from installation and culling to non-destructive RAW/HDR development, color science, local masking, spot healing, film looks & custom LUT import, Sony wireless tethering, and batch export.

---

## Table of Contents

1. [Overview & Platform Capability Matrix](#1-overview--platform-capability-matrix)
2. [Installation, First Launch & Updates](#2-installation-first-launch--updates)
3. [Workspaces, Browsing & Viewport Controls](#3-workspaces-browsing--viewport-controls)
4. [Developing & Color Grading Workflow](#4-developing--color-grading-workflow)
5. [Local Masking (Mask Stack v1) & Spot Heal / Clone v1](#5-local-masking-mask-stack-v1--spot-heal--clone-v1)
6. [Geometry, Lens Correction & HDR Editing](#6-geometry-lens-correction--hdr-editing)
7. [Comparison, Quantitative Sampling & Inspection Overlays](#7-comparison-quantitative-sampling--inspection-overlays)
8. [Presets, Selective Copy/Paste & Batch Export](#8-presets-selective-copypaste--batch-export)
9. [Export Formats & Safe Atomic Output](#9-export-formats--safe-atomic-output)
10. [Sony Wireless Camera Import & Live Tethering](#10-sony-wireless-camera-import--live-tethering)
11. [Global Settings, Local Storage, Privacy & Troubleshooting](#11-global-settings-local-storage-privacy--troubleshooting)
12. [Desktop Keyboard Shortcuts](#12-desktop-keyboard-shortcuts)
13. [Advanced: CLI & MCP Automation](#13-advanced-cli--mcp-automation)

---

## 1. Overview & Platform Capability Matrix

RawLab runs one shared native engine across desktop and mobile. Every adjustment, render, and export runs **offline on your device** without ever modifying your original photo files.

### Supported Input Formats

- **Camera RAW**: Sony (including ARW6 / α7 V / α1 II), Fujifilm, Canon (including EOS R50 V / PowerShot V1 / R6 III), Nikon (including validated Nikon HE), Panasonic (including S5 II RW2), Pentax, Hasselblad, DJI DNG, Apple ProRAW, lossy JPEG DNG, and other cameras supported by LibRaw 0.22.2; see [RAW Format Support](../reference/raw-format-support.md).
- **Sigma Foveon X3F**: Normal development and embedded preview thumbnails for DP1 / DP1S / SD14 / SD15, Merrill, and Quattro families; see [X3F Rendering](../../lutools/docs/x3f-rendering.md).
- **Phone HDR & Standard Raster**: Phone gain-map HDR JPEG / HEIF as well as standard SDR JPEG, PNG, TIFF, and HEIF/HEIC images.

### Cross-Platform Capabilities

| Capability | macOS (Apple Silicon) | macOS (Intel) | Windows (x64) | Android | iPhone / iPad |
| --- | --- | --- | --- | --- | --- |
| Full RAW, color science, curves & film optics | Yes | Yes | Yes | Yes | Yes |
| Local `Mask Stack v1` & `Spot Heal v1` (SDR) | Yes (Metal) | Yes | Yes (D3D11) | Yes (GLES 3.1) | Yes (Metal) |
| Hardware GPU acceleration | Metal (CPU fallback) | Metal (CPU fallback) | Direct3D 11 (CPU fallback) | OpenGL ES 3.1 (CPU fallback) | Metal (CPU fallback) |
| Hardware GPU AI denoise (DualDn, on-demand) | Yes (Core ML, ~588 MB) | **Not included** | Yes (DirectML GPU, ~294 MB) | Not included | Not included |
| Custom `.cube` / `.rlook` look import | Yes | Yes | Yes | Yes | No file-picker import yet |
| HDR editing & export | macOS 15+ (HDR JPEG / HEIF) | macOS 15+ (HDR JPEG / HEIF) | Yes (HDR JPEG) | Yes (HDR JPEG) | iOS 18+ (HDR JPEG / HEIF) |
| Sony Wi-Fi camera import & tethering | Experimental CLI tool | Experimental CLI tool | Not included | **Supported** | **Preview** |
| In-app automatic updates | Sparkle (EdDSA signed) | Sparkle (EdDSA signed) | Velopack Setup (P-256 signed) | Manual APK install | Manual re-signed IPA |

---

## 2. Installation, First Launch & Updates

Official release packages, `SHA256SUMS.txt` checksums, and build provenance are published on [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest) and listed at `https://raw-lab.io/download/`. See [Installation Guide](installation.md) for detailed package verification notes.

- **macOS (14+, macOS 15+ for HDR editing)**: Download the `arm64` (Apple Silicon) or `x86_64` (Intel) ZIP and move `RawLab Mac.app` to a user-writable folder such as `/Applications`. Releases use a fixed self-signed certificate and are not Apple-notarized; on first launch, open **System Settings → Privacy & Security → Open Anyway**.
- **Windows (10/11 x64)**: Use `RawLab.Desktop-stable-Setup.exe` for P-256 signed automatic updates, or extract the portable manual ZIP (keep the full folder intact) and run `RawLab.exe`. If SmartScreen warns on first launch, select **More info → Run anyway**.
- **Android (8.0+, ARM64 / x86_64)**: Install the release-signed APK. Release builds use a different signing identity than local debug builds; export important work before uninstalling a debug build.
- **iPhone / iPad (iOS 18+)**: Download the unsigned IPA and install it with your own signing/provisioning workflow; see [iPhone Installation Guide](ios-installation.md).

---

## 3. Workspaces, Browsing & Viewport Controls

### Three Desktop Workspaces (macOS & Windows)

- **Selection Mode (`G`)**: Browse folder thumbnails in a grid. Edited photos display a **pencil badge** and render thumbnails reflecting your saved adjustments. On Windows, bounded LRU thumbnail caching and fast SMB prefetching keep large local and NAS directories responsive.
- **Editing Mode (`D`)**: File browser on the left, live photo canvas and histogram in the center, categorized adjustment inspector on the right.
  - Press `Tab` to toggle both sidebars at once (on macOS, `Cmd+Opt+L` and `Cmd+Opt+A` toggle the file tree and inspector individually).
  - Press `←` / `→` to step to the previous or next photo in the active folder.
  - Drag and drop files or open multiple photos via your OS **Open With** menu.
- **Preview Mode (`F`)**: Hides all chrome for distraction-free review; press `F` again to return to editing.

### Zooming, Panning & Inspector Expansion Modes

- **Flush `Fit ↔ 100%` Toggle**: Click once on the canvas or press `Z` to toggle between Fit and 100% actual pixels centered around your pointer, clamped flush to image edges with no blank margin dead zones.
- **Temporary Hand Pan**: Hold **`Space`** while zoomed in to drag across the frame. You can also use `Cmd/Ctrl+0` (Fit), `1` or `Cmd/Ctrl+1` (100%), and `+` / `-` to step magnification.
- **Three Inspector Expansion Modes**: Switch via the inspector header button or **Settings → General → Inspector Expansion Mode**:
  1. **Exclusive (Single Tool)**: Keeps one adjustment open at a time.
  2. **Category-Exclusive**: Keeps one major category active while allowing multiple sub-panels within it.
  3. **Parallel (Multi-Group)**: Expands multiple regular grading categories simultaneously (Geometry & Lens, Local Masks, Spot Heal, and Quick Presets remain canvas-exclusive to avoid tool conflicts).
- **Right-Click Context Menus**: Right-click the canvas, filmstrip, or selection grid for quick access to copy/paste adjustments, export, and file-system reveal actions.

### Mobile & Tablet Workspaces (iPhone / iPad / Android)

- **Phones**: Zoomable canvas at top with thumb-friendly category tabs and sliders below. Entering Geometry, Local Masks, or Spot Heal switches to a dedicated **Apply / Cancel** workspace with two-finger pinch/pan gesture arbitration to prevent accidental strokes.
- **iPad Landscape**: Displays a split-view layout pairing the full canvas with a side adjustment inspector.

---

## 4. Developing & Color Grading Workflow

All four platforms share the same logical category order: **Looks → Light → Color → Effects → Detail → Local → Geometry & Lens**.

### 4.1 Looks: Film Simulations, Master Recipes & Custom LUTs

- **Built-in Looks & Master Recipes**: Includes curated Fujifilm F-Log2 simulations, classic film stocks (Kodak Kodachrome, Portra, Ektar, Tri-X, T-MAX, Ricoh GR, Contax, and more), and **14 Master Recipes** with category filtering, search, and Recently Used history.
- **0–200% Strength Scaling**: Smoothly dial any look or master recipe down for subtlety or up to 200% for stronger character.
- **Custom `.cube` & `.rlook` Import** (macOS / Windows / Android):
  - Import compatible `.cube` or `.rlook` files via **File → Import Look…** or the Looks panel (DCP looks can be compiled to `.rlook` for direct native evaluation without 3D LUT baking error).
  - See [Universal LUT Contract](../reference/formats/universal-lut.md) and [Native DCP Look](../reference/formats/native-dcp-look.md) for format rules.
  - **Missing External Look Safeguard**: Opening a previously edited photo whose external `.cube` / `.rlook` file was moved enters a safe degraded viewing/editing mode and blocks ambiguous preset or transfer overwrites.

### 4.2 Light

- **Exposure (±5 EV) & Auto Exposure (`Cmd/Ctrl+U`)**: Linear-light exposure adjustment preserving RAW highlight headroom.
- **Highlights / Shadows**: Local-illumination adaptive tone recovery that restores bright skies and deep shadows without flat halos.
- **Whites / Blacks / Contrast**: Anchor both ends of the tonal range.
- **Tone Curve v2**:
  - Supports **Master RGB**, independent **R / G / B** channel curves, **Luminosity** curve (adjusts brightness without shifting hue/saturation), and a **4-band Parametric Curve** with adjustable split points;
  - Supports **free X/Y endpoint movement**, monotone PCHIP interpolation, and direct on-canvas drag targeting.

### 4.3 Color

- **White Balance & Eyedropper (`W`)**: Camera-space Temperature/Tint for RAW files and relative white balance for SDR rasters. Press `W` and click any neutral surface on the canvas to neutralize color casts.
- **Saturation & Vibrance**: Vibrance boosts muted tones while protecting skin tones from clipping.
- **HSL (8 Color Channels)**: Independent Hue, Saturation, and Luminance controls across Red, Orange, Yellow, Green, Aqua, Blue, Purple, and Magenta with direct canvas targeting.
- **Point Color (up to 8 Swatches)**: Sample any target hue on the canvas and shift its hue, saturation, and luminance inside a controlled 3D HSB tolerance volume.
- **Selective Color**: 9 color ranges with Relative / Absolute CMYK sliders for fine tonal sculpting.
- **Classic 8-Channel B&W Mixer**: Convert to monochrome with 8 color-filter weights for dramatic skies, clean skin tones, and architectural contrast.
- **Color Grading v2**: Shadows, Midtones, Highlights, and Global color wheels with per-zone luminance, Blending, and Balance controls.
- **Camera Calibration**: Adjust Shadow Tint and Red / Green / Blue primary hue and saturation at the foundation of the color pipeline.

### 4.4 Effects & Film Optics

- **Clarity / Dehaze / Texture**:
  - *Texture* accentuates medium-fine micro-detail without disturbing broad contrast;
  - *Clarity* shapes midtone local contrast; *Dehaze* cuts atmospheric veil.
- **Vignette**: Subtle optical falloff toward frame corners.
- **Film Optics Trio**:
  - **Halation**: Physically inspired red-orange emulsion scatter around intense light sources;
  - **Bloom**: Soft highlight glow around bright specular regions;
  - **Negative Asymmetric Grain**: Includes `135` and `120` format presets plus Amount, Size, and Roughness controls with realistic highlight/shadow grain response.

### 4.5 Detail: Denoise, Sharpening & Defringe

- **Linear-Light Wavelet Denoise**: Independent luminance, chrominance, and coarse-chroma blotch controls. Zoomed 1:1 ROI views share the global noise model so zoomed previews match full exports.
- **Hardware GPU AI Denoise (DualDn, Desktop On-Demand)**:
  - Available exclusively on **Apple Silicon macOS (Core ML)** and **Windows x64 with a DirectML/D3D12 hardware GPU**. Intel macOS and mobile builds omit AI denoising, and there is **no CPU neural fallback**.
  - Model weights are not bundled inside installers. On first use in the Detail panel or **Settings → Performance & AI**, trigger the one-time download (~588 MB on macOS, ~294 MB on Windows). Once installed, blend smoothly from **0–100%**.
  - AI denoise models (DualDn / Restormer) carry a separate **noncommercial use only** license; see [Licensing & Attribution](../reference/licensing.md).
- **Luminance Sharpening USM v2**: Luminance-only unsharp mask with Amount, Radius, Detail, and **Edge Masking** to sharpen edges while keeping skies and skin clean.
- **Defringe**: Removes purple and green chromatic fringing on both RAW and raster images.

---

## 5. Local Masking (Mask Stack v1) & Spot Heal / Clone v1

> **Scope note**: In `v0.16.0`, `Mask Stack v1` and `Spot Heal / Clone v1` apply to **SDR editing only** and are rejected on HDR targets.

### 5.1 Non-Destructive Local Masking (Mask Stack v1)

Open the **Local** category or use tool shortcuts to create local adjustment layers (up to **16 layers** × **16 sub-components** per photo):

1. **Six Mask Components**:
   - **Linear Gradient (`M`)**: Ideal for sky recovery or foreground balance, with drag handles for spread and angle.
   - **Radial Gradient (`Shift+M`)**: Elliptical spotlight or surround falloff with Midpoint and Feather control.
   - **Edge-Aware Brush (`K`)**: Supports `Auto Mask` edge hugging, Density, Flow, and Erase mode. Adjust brush radius with `[` / `]` and feather (±5%) with `Shift+[` / `Shift+]`.
   - **Luminance Range**: Restricts edits smoothly to selected brightness bands.
   - **Color Range**: Sample a target color on the canvas using 3D HSB tolerance.
   - **Low-Sat Protect**: Preserves neutral white clouds or grey stone when paired with color/luminance masks.
2. **Boolean Composition & Magenta Overlay**:
   - Combine components inside any layer using **`Add` / `Subtract` / `Intersect` / `Invert`**.
   - Press **`O`** to toggle the view-only **magenta mask overlay** (enabled by default while editing masks; never baked into exports).
3. **16 Per-Layer Local Operators**:
   - Exposure, Temperature, Tint, Dehaze, Highlights, Shadows, Whites, Blacks, Contrast, free-endpoint local Tone Curve, Hue Shift, Saturation, Local Denoise, Clarity, Texture, and Sharpening (including negative softening).
4. **Geometry-Locked Coordinates**: Masks are stored in uncropped normalized source space, staying aligned across subsequent crop, rotation, straighten, flip, and perspective edits.

### 5.2 Spot Heal & Clone (Spot Heal / Clone v1)

Press **`Q`** or open **Spot Heal** under the **Local** category (up to **128 sequential items** per photo):

- **Primitives**: Click to stamp a **Circle** (dust spots, stray lights) or drag to paint a **Stroke** capsule (power lines, cranes, edge distractions). Resize with `[` / `]` and adjust feather with `Shift+[` / `Shift+]`.
- **Modes**:
  - **Heal**: Blends source texture while matching the target's surrounding brightness and color gradient;
  - **Clone**: Copies pixels directly from the source anchor for crisp structural boundaries.
- **Auto & Manual Source Selection**:
  - **Auto** deterministically searches nearby textures off the UI thread;
  - Drag the connected source ring on the canvas at any time to switch that item to **Manual** placement.
- **Pipeline Placement**: Spot Heal executes right after basic exposure/WB and before looks, tone curves, and local masks, so healed pixels inherit your entire color grade seamlessly.

---

## 6. Geometry, Lens Correction & HDR Editing

### 6.1 Geometry & Lens Correction

Open **Geometry & Lens** (or press **`R`** for crop):

- **Crop, Rotate, Straighten, Flip & Perspective**: Lock standard aspect ratios or crop freely, level horizons, flip horizontally/vertically, and correct architectural keystone distortion.
- **Dedicated Draft Session**: Geometry edits stay in an exclusive draft until you click **Apply** (or discard cleanly with **Cancel**).
- **Lens Correction**: Powered by Lensfun profiles for distortion, chromatic aberration, and vignetting correction; see [Lens Correction Reference](../reference/platforms/lens-correction.md).

### 6.2 HDR Editing & Compatible Output

When editing phone gain-map HDR JPEG/HEIF, camera RAW, or Apple ProRAW (macOS 15+, iOS 18+, Android, Windows):

- **Independent HDR & SDR Edit Tracks**: Switching between HDR and SDR keeps separate adjustment histories without overwriting either track.
- **HDR Rendition & SDR Base Controls**: Fine-tune **HDR Peak Limit (EV)** alongside dedicated **SDR Base Exposure, Contrast, and Saturation** for consistent fallback on SDR displays.
- **Compatible Output**: Export standard gain-map **HDR JPEG**, **HDR HEIF** (on supported macOS/iOS versions), or explicit SDR deliverables.

---

## 7. Comparison, Quantitative Sampling & Inspection Overlays

All comparison and inspection tools are strictly **view-only** and never alter exported pixels:

| Tool | Desktop Shortcut / Trigger | Purpose |
| --- | --- | --- |
| Hold Before | Hold `\` | Briefly view the neutral/original frame; release to return |
| Side-by-Side Compare | `Y` (press again to close) | Compare original and edited frames side by side |
| Split-Wipe Compare | `Shift+Y` (press again to close) | Drag the vertical divider across the same frame |
| Clipping Warnings | `J` | Highlight clipped highlights and crushed shadows |
| 50% Neutral Gray Rest Layer | `Shift+G` | Reset visual color adaptation during long grading sessions |
| Photo Info Overlay | `I` | Cycle camera, lens, exposure, and resolution readouts |
| Histogram & RGB/HSB Sampling | View → Histogram / Canvas Probe | Inspect live local `RGB + HSB` values, histogram luma cursor, and up to **4 geometry-tracking anchor pins** |
| Five Visual Inspection Modes | Inspection Menu | Value Sketch, Warm/Cool B&W Contrast, Oversaturation Heatmap, Skin Hue Amplifier, and 50% Neutral Gray |

---

## 8. Presets, Selective Copy/Paste & Batch Export

- **Quick Presets**: Save your current development state as a reusable named preset.
- **Selective Copy & Paste Adjustments**:
  - Press `Cmd/Ctrl+Shift+C` to open **Copy Adjustments…**, select exact categories, and preview values before copying.
  - Press `Cmd/Ctrl+Shift+V` to paste selected categories onto another photo.
  - **Safe Default**: `local_masks` and `spot_heal` are **unchecked by default** across all transfer scopes so photo-specific strokes are not accidentally copied across a shoot; opt in manually when matching tripod frames.
- **JSON Transfer Import / Export**: Use **Edit → Import / Export Adjustment JSON…** to exchange recipes cleanly across devices, teammates, or CLI/MCP tools.
- **Session History & Reset**: Undo (`Cmd/Ctrl+Z`), Redo (`Cmd/Ctrl+Shift+Z`), inspect **Session History**, or reset all adjustments (`Cmd/Ctrl+Shift+R`, with confirmation).
- **Batch Editing & Resumable Batch Export**:
  - Select multiple photos in Selection mode or use **File → Batch Edit… / Batch Export with Current Adjustments…**.
  - Batch export freezes each photo's parameters and look snapshot at launch, processes concurrently in the background, and supports cancellation and per-item retry.

---

## 9. Export Formats & Safe Atomic Output

Use **File → Export…** or press **`Cmd/Ctrl+Shift+E`** (exports JPEG in SDR mode, or HDR JPEG in HDR mode):

| Format | Notes & Best Use |
| --- | --- |
| **JPEG (8-bit)** | Embeds `sRGB IEC61966-2.1` ICC profile and uses deterministic 8-bit dithering to prevent sky banding |
| **16-bit Integer RGB PNG** | Lossless 16-bit precision for print proofing, archival masters, or external finishing |
| **16-bit Rendered DNG** | Includes an embedded preview for downstream DAM interoperability; see [Color Contract](../../lutools/docs/color-contract.md#rendered-dng) |
| **HDR JPEG / HDR HEIF** | Preserves gain-map HDR headroom (HDR HEIF available on supported macOS/iOS systems) with clean SDR fallback |

- **Sizing & Output Sharpening**: Export at original dimensions or a target long edge with post-resize **Output Sharpening** (`Off` / `Low` / `Standard` / `High`).
- **EXIF Preservation & Atomic Writes**: Preserves readable EXIF metadata and orientation. Exports render to a temporary file first and atomically move into place only after completion, preventing corrupted partial files.

---

## 10. Sony Wireless Camera Import & Live Tethering

> **Platform status**: **Officially supported on Android**; **Preview on iOS** (see [v0.16.0 Release Notes](../releases/v0.16/v0.16.0.md) for current SSH parity notes). Protocol reference: [Sony Wi-Fi Design](../design/camera-transfer/sony-wifi-design.md).

### 10.1 Connecting to a Sony Camera

1. Enable smartphone transfer / Wi-Fi pairing on your Sony camera to display its QR code or SSID credentials.
2. Open **Camera Import / Tethering** in RawLab mobile and scan the **QR code** to join the camera hotspot. On cameras with SSH Access Authentication (such as α7C II / α7 V), enter the camera credentials once when prompted (Android enforces single-attempt protection to avoid camera lockout).
3. On WPA3-only Android camera APs, Android may prompt one extra system Wi-Fi confirmation dialog when the scan cache misses.

### 10.2 Importing & Live Tethering

- **Dual-Slot & Incremental Resume**: Switch between Slot 1 and Slot 2, browse RAW and JPEG thumbnails, resume interrupted transfers incrementally without duplicates, or choose resized JPEG transfer for fast turnaround.
- **Live-View Tethering**: Stream live view from the camera, **tap to focus**, switch focus area modes, fire the shutter remotely, and pull captured shots directly into the editor.

---

## 11. Global Settings, Local Storage, Privacy & Troubleshooting

Open **Settings** via `Cmd+,` (macOS), `Ctrl+,` (Windows), or the mobile settings button:

1. **General**:
   - **Language**: Follow system or pick from 6 built-in locales (Simplified Chinese, English, Japanese, German, Spanish, French).
   - **Inspector Expansion Mode** (desktop): Exclusive / Category-Exclusive / Parallel.
   - **Photo Margins** (desktop): Off by default (flush edge-to-edge canvas); toggle on if you prefer breathing room around the frame.
2. **Performance & AI**:
   - **Rendering Acceleration**: `GPU Auto` (default, falls back safely to CPU when needed), `Force GPU` (fails loudly for diagnostics rather than silently falling back), or `CPU Only`.
   - **AI Denoise Model Management** (Apple Silicon macOS / Windows x64): Download models on demand, view noncommercial model licenses, or click **Delete downloaded model** to reclaim ~294–588 MB of disk space.
3. **Storage & Cache**:
   - Inspect and clear edited thumbnail caches. **Clearing cache never deletes original photos, saved edits, presets, or imported looks.**
4. **Privacy & Updates**:
   - **Anonymous Usage Analytics (RUM)**: Toggle off at any time; events never include photo pixels, previews, filenames, paths, or EXIF ([RUM Contract](../reference/rum-analytics.md)).
   - **Diagnostic Logging**: **Off by default**; when manually enabled, records for a 30-minute lease while scrubbing local directory paths and filenames ([Diagnostic Logging Contract](../reference/diagnostic-logging.md)).
   - **Software Updates** (desktop): Automatic update checks enabled by default; check manually or opt in to install on quit.
5. **Smart Assistant**: Placeholder reserved for future versions; strictly offline by default and never uploads original photos.

### Local Edit Database & Schema Notes

- Starting in `v0.15.0`, edits and presets are stored locally in SQLite 3.54.1 WAL databases (`edits.db` / `presets.db`, stored under `~/Library/Application Support/RawLab/` on macOS and `%LOCALAPPDATA%\RawLab\` on Windows).
- SDR edit records advance to `schema_version = 22` only when `local_masks` or `spot_heal` is active; otherwise they emit the lowest compatible schema.

### Troubleshooting

| Issue | Resolution |
| --- | --- |
| macOS blocks first launch ("unidentified developer") | Open **System Settings → Privacy & Security** and click **Open Anyway**. |
| Windows SmartScreen warning | Click **More info → Run anyway**; subsequent in-app updates verify P-256 signatures automatically. |
| AI Denoise unavailable or grayed out | Verify you are on Apple Silicon macOS or Windows x64 with a DirectML/D3D12 hardware GPU, then download the model under **Settings → Performance & AI**. Intel Mac and mobile do not include AI denoise. |
| Force GPU fails on large files | Switch Rendering Acceleration back to **GPU Auto** to allow safe CPU fallback. |
| Missing external look warning | Restore or re-import the referenced `.cube` / `.rlook` file, or pick a built-in look to continue full editing. |
| Classic Sigma X3F clipped highlights | Update to `v0.16.0`, which neutralizes Classic TRUE (DP1/DP1S/SD14/SD15) highlight casts and adds an ISO 50 shoulder automatically. |

---

## 12. Desktop Keyboard Shortcuts

> Single-key canvas shortcuts automatically pause while typing inside text or numeric fields. Press `Esc` to dismiss active modals or cancel drafts.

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
| Hold to view Before (original) | Hold `\` | Hold `\` |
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
| Export primary format (JPEG / HDR JPEG) | `Cmd+Shift+E` | `Ctrl+Shift+E` |
| Auto Exposure | `Cmd+U` | `Ctrl+U` |
| Undo | `Cmd+Z` | `Ctrl+Z` |
| Redo | `Cmd+Shift+Z` (or `Cmd+Y`) | `Ctrl+Shift+Z` |
| Copy Adjustments… | `Cmd+Shift+C` | `Ctrl+Shift+C` |
| Paste Adjustments… | `Cmd+Shift+V` | `Ctrl+Shift+V` |
| Reset All Adjustments… | `Cmd+Shift+R` | `Ctrl+Shift+R` |
| Open Settings | `Cmd+,` | `Ctrl+,` |

---

## 13. Advanced: CLI & MCP Automation

Beyond the native GUI apps, RawLab exposes the same C++17 core for scriptable pipelines and AI-assisted grading:

- **`sony2fuji` CLI**: Develop single or shell-batched RAW files, render exact JSON recipes, run quantitative histogram/point sampling (`--analyze` / `--sample`), and validate `v22` recipes. See [Core & CLI Guide](../../lutools/README.md) and [Edit JSON & Agent Interface](../../lutools/docs/edit-json.md).
- **`rawlab_mcp` Local MCP Server**: Exposes read-only image diagnostics, look catalog queries, preview rendering, and safe export over local stdio (with opt-in `--enable-gui-sync` to write recipes back to the desktop store). See [RawLab MCP Documentation](../../tools/mcp/README.md).
