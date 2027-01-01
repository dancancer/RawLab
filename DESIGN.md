---
name: "RawLab"
description: "Photo-first dark native RAW editor design system across macOS, Windows, iOS / iPadOS, and Android."
colors:
  canvas-dark: "#1c1c1e"
  surface-low: "#212124"
  surface-base: "#272729"
  surface-high: "#303033"
  win-window-surface: "#181a1e"
  win-tree-surface: "#232326"
  win-selected-surface: "#34332d"
  accent-yellow: "#f2ce48"
  accent-ink: "#252110"
  accent-cyan: "#63cdd6"
  outline-subtle: "#444449"
  text-primary: "#eeeef2"
  text-secondary: "#b9b9c3"
  error-soft: "#ffb09b"
rounded:
  mac-thumbnail: "3pt"
  mac-control: "4pt"
  mac-film-selection: "6pt"
  mac-overlay: "8pt"
  win-tile: "3px"
  win-control: "5px"
  win-popup: "6px"
  win-banner: "8px"
  ios-film-artwork: "4pt"
  ios-film-selection: "6pt"
  ios-number-tile: "6pt"
  ios-overlay: "8pt"
  android-tile: "4dp"
  android-control: "6dp"
  android-overlay: "10dp"
spacing:
  ios-gap-compact: "4pt"
  ios-gap-standard: "8pt"
  ios-gap-controls: "12pt"
  ios-inset-controls: "16pt"
  mac-canvas-margin: "12pt"
  win-canvas-margin: "16px"
  android-grid-gap: "8dp"
components:
  mac-slider-thumb:
    size: "14pt"
  mac-hsl-swatch:
    size: "18pt"
  mac-histogram-plot:
    height: "68pt"
  win-slider-thumb:
    size: "14px"
  win-hsl-swatch:
    size: "20px"
  win-histogram-plot:
    height: "68px"
  ios-tool-grid-row:
    height: "52pt"
  ios-group-bar:
    height: "48pt"
  ios-draft-bar:
    height: "48pt"
  ios-hsl-swatch:
    size: "19pt"
  ios-histogram-header:
    height: "44pt"
  ios-film-artwork:
    rounded: "{rounded.ios-film-artwork}"
  ios-film-selection:
    rounded: "{rounded.ios-film-selection}"
  ios-status-container:
    rounded: "{rounded.ios-overlay}"
  android-touch-target:
    size: "48dp"
  android-hsl-swatch:
    size: "19dp"
  android-shutter-button:
    size: "68dp"
---

# Design System: RawLab

## Overview

**Creative North Star: "RawLab photo-first editor"**

RawLab is a native RAW and photo editor across **macOS** (SwiftUI/AppKit), **Windows** (WPF), **iOS / iPadOS** (SwiftUI/UIKit), and **Android** (Jetpack Compose / Material 3). Dark neutral surfaces prevent viewing glare, functional yellow marks active controls and edited values, and native ergonomics shape each client while preserving shared color and parameter semantics.

Targets **sighted photographers at standard OS text sizes**; low-vision large-text reflow and screen-reader-first (VoiceOver/TalkBack/UIA) flows are out of active scope. Supports `zh-Hans`, `en`, `de`, `fr`, `ja`, and `es` while keeping film simulation names intact.

Historical interaction prototypes (`docs/design/editor-workspace/`, `docs/design/camera-transfer/android-camera-ui.md`, `docs/design/README.md` at `079a60a7b`) are reference artifacts, not proof of device acceptance.

**Key Characteristics:**
- Dark neutral photo canvas with functional yellow for active selection, modified values, and fills.
- Desktop 3-column Edit / Select / Preview workspaces (`macOS`, `Windows`) paired with mobile two-level dedicated tool workspaces (`iOS`, `Android`).
- Native controls, monospaced/tabular numeric readouts, and explicit draft transactions without card stacks.
- Cross-client HDR editing/monitoring, luminance histograms, and mobile Sony wireless import/tethering.

## Colors

Achromatic dark surfaces keep chroma judgment uncontested; functional yellow signals selection, edits, and progress.

### Primary
- **Functional Yellow** (`#F2CE48` Windows/Android; `.yellow` / `NSColor.systemYellow` / `UIColor.systemYellow` Apple): Active tabs, selected tool outlines, modified dots/values, ruler needles, slider fills, crop handles, and primary confirmations (`#252110` ink on solid fills in Windows/Android).

### Secondary
- **Brand Cyan** (`#63CDD6`): Dual-frame RawLab icon accent and Android secondary token; never competing editor chrome.

### Neutral
- **Canvas Dark** (`#1C1C1E` Windows/Android; `NSColor/Color(white: 0.12)` Apple): Editing and contact-sheet backdrop.
- **Layered Control Surfaces** (`#212124` inputs/tiles, `#272729` inspector/dock, `#303033` raised bars on Windows/Android; native semantic backgrounds on Apple): Separated by quiet tonal steps and `1 px`/`1 pt` borders (`#444449` / `.separatorColor`).
- **Text & Error** (`#EEEEF2` primary, `#B9B9C3`/`#B1B1BC` secondary, `#FFB09B`/`#FFAB92` soft error on mobile/Windows; `.primary`/`.secondary`/`.systemRed` on Apple).

### Shared Visualization & Artwork Semantics
- **Film Icons**: Flat square front-label artwork inspired by documented Fujifilm packaging; no perspective boxes or generic green-washing. Concepts without packaging carry concept labels.
- **RGB Histogram**: 256 bins/channel, shared linear peak scaling, RGB/CMY/neutral overlaps for current output.
- **HDR Luminance Histogram**: 256 `log1p` bins (`-8…+8 EV`), solid white `0 EV` marker (`0.5`), dashed yellow headroom marker, both black-stroked.
- **Clipping & HDR False Color**: Highlight `RGBA(255, 0, 0, 160)`, shadow `RGBA(0, 130, 255, 160)`. HDR False Color maps luminance `y` to magenta-red `(1.0, 0.0, 0.35)` (`y > headroom`), amber `(1.0, 0.6, 0.0)` (`1.0 < y <= headroom`), deep blue `(0.02, 0.15, 0.7)` (`y <= 0.01`), and gray `(0.35, 0.35, 0.35)` for SDR midtones.
- **HSL Swatches**: 8 unified channels (`#E65C5A`, `#E8A04F`, `#DFCE51`, `#7BBA64`, `#68C8C7`, `#5C89DF`, `#A075D2`, `#CB6EAF`) across mobile, Windows (`HslPanel.ChannelColors`), and macOS.
- **Inspection Suite**: Collapsible Sampling Monitor (`RGB + HSB` cursor + pinned anchors) and 5 canvas overlays (`Sketch Luminance`, `Warm-Cool BW`, `Oversaturation Heatmap`, `Skin Hue Amplification`, `G` `50% Neutral Gray`).

### macOS
- Editor, About, Software Update, Batch Selection/Export, and sheets enforce `.preferredColorScheme(.dark)`.
- Numeric fields: `NSColor(calibratedWhite: 0.13, alpha: 1)` fill with `.systemYellow` active/stepping border and `.systemRed` invalid border. Active toolbar pills use `Color.primary.opacity(0.14)`; subtle yellow washes (`0.08–0.18`) mark selected items/zones/points; drop targets use `Color.accentColor`.
- Canvas badges, wipe handles, and `updates.lock` modal cards use `.black.opacity(0.65–0.72)` or `.regularMaterial`.

### Windows
- Dynamic 33-brush dark palette (`WindowSurface #181A1E`, `CanvasSurface #1C1C1E`, `InputSurface #212124`, `TreeSurface #232326`, `OverlayPaper #24272D`, `Surface #272729`, `PopupSurface #292C32`, `RaisedSurface #303033`, `HoverSurface #41454D`, `PressedSurface #515662`, `SelectedSurface #34332D`, `Outline #444449`, `Foreground #EEEEF2`, `Muted #B1B1BC`, `Accent/Indicator #F2CE48`, `AccentText #252110`, `OverlayAccent #F2D259`, `ErrorForeground #FFAB92`, `OverlaySurface #D923252A`; disabled `0.4` opacity; `TestWindowState` validates shell surface invariants).

### iOS / iPadOS
- Enforces `.preferredColorScheme(.dark)` on editor and camera workspaces.
- Canvas `Color(white: 0.12)`; semantic `systemBackground` / `secondarySystemBackground` / `tertiarySystemBackground` for docks/controls/tiles; `tertiarySystemFill` for Recent slots.
- Camera surfaces `Color(white: 0.10–0.17)`; focus frame `#34D759` (`rgb(0.20, 0.84, 0.35)`) locked vs. `.white.opacity(0.92)` searching, backed by `.black.opacity(0.45)`.

### Android
- Static dark-only Material 3 `darkColorScheme` (`background #1C1C1E`, `surfaceContainerLow #212124`, `surface #272729`, `surfaceContainerHigh #303033`, `primary #F2CE48`, `onPrimary #252110`, `primaryContainer/secondaryContainer #3D351C`, `secondary #63CDD6`, `onSurface #EEEEF2`, `onSurfaceVariant #B9B9C3`, `outline #85858E`, `outlineVariant #444449`, `error #FFB09B`; no dynamic color).
- `#000000` backs viewfinder, tether review, HSL 3× loupe, and histograms; `#34D759` marks locked focus. `NumericControl` modified readouts, ruler needles, and active bars use `colorScheme.primary`.

**The Functional Yellow Rule.** Yellow signals active selection, modified state, and adjustment progress—never decorative chrome; always pair tint with a dot, outline, or label.

## Typography

Use each OS's native font stack with monospaced or tabular numerals at standard text sizes. Never add decorative display fonts or shrink labels to fit containers.

### macOS
- System `SF Pro`: `13 pt` semibold section headers/labels + right-aligned `NSFont.monospacedDigitSystemFont` numeric fields; `12 pt` workspace/tree/group/accordion headers; `11 pt` film names (`29 pt` 2-line slot, `10 pt` with compatibility notice), recipe titles, status bar; `10 pt` tile filenames/subtitles; `14 pt`/`12 pt` info overlay; `.caption2.monospacedDigit()` histogram stats.

### Windows
- `Segoe UI, Microsoft YaHei UI` (`Display` formatting, `UseLayoutRounding="True"`): `13 px` body/overlay; `11 px` captions/tool labels/stats; `24 px` welcome heading; `22 px`/`16 px` batch/picker headings. `ParameterNumberBox` uses `FontNumeralAlignment.Tabular` (`<= 2` decimals).

### iOS / iPadOS
- `SF Pro` dynamic styles: `.subheadline` labels, semibold `.body.monospacedDigit()` tappable values, `.caption` grid/film captions, `.headline` wheel title, `.body.monospacedDigit()` wheel/picker rows, `16 pt` monospaced tether bar.

### Android
- Material 3 `sans` scale; `16 sp` tether strip (`Shutter / Aperture / ISO / EV`); `NumericControl` uses `FontFamily.Monospace` in fixed-width boxes (`104 dp` standard, `56`/`68 dp` inline) via `formatAdjustmentReadout`.

**The Stable Readout Rule.** Reserve fixed numeric width with monospaced/tabular digits so sign and decimal changes never shift adjacent controls.

## Layout

### macOS
- Min `950×620 pt` (default `1320×850 pt`), centered `Edit / Select / Preview` toolbar (`Escape` exits Preview), split Compare menu, `ellipsis.circle` More menu, native `ViewCommands` (`⌘⌥L`, `⌘⌥A`, `⌘0`, `⌘1`, `⌘+`/`⌘-`, `⌘⇧E`).
- `Edit` defaults: `232 pt` (`200–288 pt`) browser, `304 pt` (`280–360 pt`) inspector. Below `1180 pt`, browser becomes a `264 pt` overlay drawer and inspector locks to `280 pt`.
- Browser splits folders (`min(height × 0.34, 220 pt)` in Edit, full in Select) and thumbnails (2-col sidebar / adaptive `132–208 pt` grid + batch bar, scroll memory, breadcrumbs, Up).
- Canvas spans toolbar to `30 pt` status bar: cursor-anchored zoom (`Fit` ↔ `1:1` in `64 px` steps, `12 pt` toggleable margin), `30×30 pt` wipe handle, `360 pt` max-width info overlay, `updates.lock` modal overlay.
- Inspector hosts collapsible `68 pt` histogram (`286 pt` toolbar popover when hidden) and Sampling Monitor, **6 SDR / 7 HDR groups** (plus `Local` tools), Look Strength (`HDRLookControls` + `QuickPresetView` in HDR), scrolling accordions, Geometry/Lens Cancel/Apply footer, and `320 pt` Processing Settings popover.

### Windows
- Min `1000×680 px` (default `1440×920 px`): Menu (`28 px`), centered Toolbar (`48 px`, `36×36 px` buttons, `24 px` compare chevron, `ToolbarOverflowButton` `< 1180 px`), WorkspaceBody (`*`), Status Bar (`40 px`).
- Same `Editing / Selection / Preview` modes and `1180 px` compact threshold (`264 px` `LibraryOverlay`, `280 px` locked inspector); persistent `200–288 px` / `280–360 px` widths via `5 px` `GridSplitter`.
- Virtualized folder `TreeView` (`min(220, height × 0.34)`) + thumbnail gallery (2-col `108 px` / adaptive `144 px`, `Gallery.Anchors` memory, debounced watch).
- Canvas hosts cursor-anchored zoom, `CanvasEmptyStatus`, and `CanvasErrorBanner`. Inspector hosts `68 px` histogram (`280 px` `HistogramPopup` when hidden or body `< 640 px`), Sampling Monitor, 6 SDR / 7 HDR groups, inline `ToolBody`, Geometry/Lens `DraftActions` (`AccentButton`), and `330 px` `ProcessingPopup`.

### iOS / iPadOS
- `NavigationStack` with **0 pt default photo margin** (`16 pt` toggle).
- **Overview**: canvas with floating `workspaceActions` capsules (`.black.opacity(0.62)` + `1 pt` `.white.opacity(0.14)`), 4-col `LazyVGrid` (`52 pt` min height, `4 pt` gap, `60`/`116 pt`), `48 pt` group bar (6 SDR / 7 HDR), top Back/Import, Camera, Export, More.
- **Active Tool Workspace**: hides top bar; scrolls parameters above `48×48 pt` `Cancel / Title / Apply` footer; `editor.tool.more` menu + `editor.fine.badge` yellow pill; left-edge pan dirty-draft guard.
- Side panel at `availableWidth >= 600 pt && width > height` (`min(336 pt, width × 0.48)`); vertical stack caps parameters at `52%` (`140 pt` photo reservation). `NativeValueWheel` uses sheet on iPhone, popover on iPad (`280–480 pt`). Camera views cap at `680 pt` (`3 / 4 / 5`-col grid; `108 pt` bottom / `96 pt` side tether bar).

### Android
- Edge-to-edge dark `Scaffold` (`statusBars`/`navigationBars`/`imePadding`); state router (`Camera / BatchExport / BatchSelection / Album / Editor`).
- Same two-level tool workspaces and **0 dp default margin** (`8 dp` toggle): `48 dp` top bar, `108`/`164 dp` overview dock (`EditorGroupStrip` + 4-col `EditorTool` grid), floating `workspaceActions`, scrollable body (`min(332 dp, availableHeight - 96 dp)`), `48 dp` `Close / Title / Check` footer (`#F2CE48` when dirty).
- Side dock at `maxWidth >= 600 dp && maxWidth > maxHeight` (`336 dp`). Album: `1–6` cols (default `3`), Square/Staggered. Camera: `<= 680 dp` (`3 / 4 / 5`-col grid; `108 dp` bottom / `96 dp` side tether bar).

**The Photo Budget Rule.** Keep the photo central and unobstructed; scroll dense controls inside bounded panels or drawers.

## Elevation & Depth

Separate regions via tonal steps and `1 pt`/`1 px` dividers—reserve shadows and translucency for transient overlays, drawers, and popups.

- **macOS**: `1 pt` `.separatorColor` (`6 pt` split drag target); `.black.opacity(0.35), radius: 12` only on compact browser drawer; `.black.opacity(0.65–0.72)` / `.regularMaterial` on transient overlays.
- **Windows**: Pure tonal steps (`#181A1E` → `#232326` → `#272729` → `#292C32` → `#303033`), `1 px` `Outline`, **zero `DropShadowEffect`**, `OverlaySurface` (`#D923252A`).
- **iOS / iPadOS**: Semantic surfaces/dividers, system sheets/popovers, `.regularMaterial` edge capsules, `.black.opacity(0.65)` floating histogram with `1 pt` `.white.opacity(0.12)` border.
- **Android**: Material 3 tonal steps + `HorizontalDivider`/`VerticalDivider`, dark scrims (`.56–.80`), `6 dp` `shadowElevation` only on `RgbHistogramOverlay` popup.

**The Flat-By-Default Rule.** Use tonal layering and hairlines first; keep structural elevation strictly for overlays and popups.

## Shapes

- **App Icon**: Flat dual offset yellow + cyan frames on charcoal tile (rounded-square desktop; full-bleed opaque iOS; `#242426` adaptive Android). No aperture blades, perforations, text, or 3D cameras.
- **macOS**: **No circular tool buttons or progress rings.** `4 pt` pills with `3×3`/`4×4 pt` yellow dots; `WorkspacePhotoTile` & `46×46 pt` artwork `3 pt`; film cards `6 pt` + `1 pt` yellow stroke; `RoundParameterSlider` `14×14 pt` thumb / `3 pt` track; `18×18 pt` HSL swatches; `3 pt` histogram; `40×40 pt` crop targets (`18 pt` L-corners).
- **Windows**: `3 px` tiles/badges/menus/scroll thumbs, `4 px` combos, `5 px` buttons/popups/info, `6 px` histogram/processing popups, `8 px` HSL banner/update lock; `14×14 px` slider thumb; `20×20 px` HSL swatches; `18×18 px` `AdjustmentRing` + `4 px` yellow dot beside `16×16 px` `EditorIcon` (`Gray50`, `More`); `AccentButton` (`#F2CE48` / `#252110`) with Cancel-left / Confirm-right.
- **iOS / iPadOS**: **No 48 pt tool circles, 270° arcs, or circular scalar badges.** `21 pt` SF Symbols + `3×3 pt` yellow dot; `>= 44×44 pt` buttons (`48×48 pt` Apply/Cancel); `19 pt` HSL swatches; `4 pt` film/camera tiles; `6 pt` selection/number tiles; `8 pt` overlays; `10 pt` camera cards; `22 pt` camera selection circles; `14×14 pt` slider thumbs; `88×88 pt` `3×` HSL loupe; `68×68 pt` shutter; `12×12 pt` crop marks in `44×44 pt` targets.
- **Android**: Material 3 (`4/8/12/16 dp`) + `3 dp` notices, `4 dp` pencil/camera tiles, `6 dp` camera controls/export rows, `10 dp` camera cards/pills, `24 dp` cancel-focus pill; `CircleShape` for `3 dp` dots, `22 dp` camera selection, `19 dp` HSL swatches, `32 dp` wipe handle, `48 dp` canvas buttons, `68 dp` shutter, `88 dp` loupe; `>= 48×48 dp` touch targets (`HslControls` `48 dp` tall, `>= 44 dp` wide); 64-icon `AppIcons`.

## Components

### Shared Cross-Platform Semantics
- **Edited-Photo Markers & Thumbnails**: Viewport-on-demand edited thumbnails with lower-right translucent pencil badge (`4 pt`/`3 px`/`4 dp`).
- **Transfer, Presets, Snapshots & History**: Copy/Paste/Sync (diff preview, `local_masks`/`spot_heal` unchecked by default), Quick/My Presets, Named Edit Snapshots (`edits.db` v2), Undo/Redo, and per-item quarantine of corrupt records.
- **Processing Migration & X3F**: New edits (RAW, JPEG, TIFF) default to Processing v5 (`rawlab/5/standard`); photos with saved edits keep their recorded version; pre-v3 SDR auto-migration targets v3 with confirmed rollback (`回到迁移前`); Normal vs. Legacy X3F switcher.
- **Single & Batch Export**: Native resolution or long-edge presets (`2048`/`3000`/`4096`/custom), wide-gamut ICC (`sRGB`/`Display P3`/`Adobe RGB`/`ProPhoto RGB`), 16-bit TIFF/PNG/rendered DNG, atomic staging, frozen uniform or collection batch tasks.

### Desktop (`macOS` & `Windows`)
- **Shell & Browser**: `Edit / Select / Preview`, Compare (`Side-by-Side`, `Wipe`, hold-Before `\`, Reference Split View), `I` info, Clipping, 5 Inspection overlays + `G` `50% Neutral Gray`, cursor-anchored Zoom, browser Collapse All / breadcrumbs / Up / scroll memory / `"应用当前设置"`, `MacBatchSettingsSummaryView`.
- **Sliders & Numbers**: `RoundParameterSlider` (`macOS`), `ParameterSlider` + `ParameterRow` (`Windows`) with `3 pt/px` tracks, `14 pt/px` thumbs, baseline ticks, yellow fill, double-click reset, arrow/`Shift`-fine/wheel stepping.
- **Modules**: Looks (`0–200%`, 24 bundled + 13 selectable master + `.cube`/`.rlook`/`.dcp`/`.xmp` import with `LUTCompatibilityDialog` & `DCPImportOptionsDialog`, `HDRLookControls`/`HdrLookPanel`), Light (`±5`/`±4 EV`, Tone Curve v2), Color (WB, HSL + Target, Color Grading v2, Point/Selective Color, Calibration, B&W), Effects/Detail (Clarity, Dehaze, Halation, Bloom, Grain, USM v2, Wavelet + GPU AI Denoise v2), Geometry & Lens (draft footer, RAW-only SDR Lens + Bayer HDR RAW Camera Dev), HDR (`HDRRenditionMenu`, Metal EDR / D3D11 scRGB), Sparkle/Velopack updates.

### Mobile (`iOS / iPadOS` & `Android`)
- **Dedicated Workspaces & Drafts**: Scoped local draft (`<= 100` undo/redo), floating `workspaceActions`, fixed `48 pt/dp` `Cancel / Title / Apply`, 3-way dirty-exit confirmation (`Apply / Discard / Continue`) including swipe/predictive Back.
- **Dual-Mode Controls**: Full-width scalar ruler (`AdjustmentRulerView` `13/22 → 28 pt` on iOS, `48 dp` `21`-tick `AdjustmentRuler` on Android, `125 ms` haptics) for single params; compact inline rows for multi-param tools; `Fine` (`0.25×`) in More menu + canvas pill; `NativeValueWheel` (`SizingPickerView` / `PickerContainerView`) on iOS and numeric `AlertDialog` on Android.
- **Rich Tools & Zoom**: 4-channel Tone Curve v2, HSL + `88 pt/dp` `3×` loupe, 3-zone Color Grading wheel, RAW + JPEG Lens Correction, HDR workspace + cancellable HDR export, `1024 px` ROI tile pyramid (`1.05×` / `0.85×` hysteresis), `All/Edited/Unedited` filters (`RecentPhotosView` / `AlbumScreen`), and Sony wireless QR import + live tether (Android verified α7C II fw 2.00; iOS unverified preview).

## Do's and Don'ts

### Do:
- **Do** keep the photo central and unobstructed (0 mobile default margin; full-height desktop canvas).
- **Do** use dark neutral surfaces, functional yellow for active/modified state, native controls, and monospaced/tabular readouts.
- **Do** enforce explicit draft Apply/Cancel and export/import guards without exporting active drafts.
- **Do** keep shared color, HDR, v4/v3 migration, and RAW/raster parity honest across clients.
- **Do** design for sighted photographers at standard OS text sizes across all 6 localized languages.

### Don't:
- **Don't** add decorative shadows, nested cards, custom display fonts, or non-functional color washes.
- **Don't** add aggregate tool badges, retired circular progress rings, or center-blocking spinners.
- **Don't** optimize layouts or file review blockers around Accessibility Dynamic Type / screen-reader-first flows.
- **Don't** claim simulator/emulator screenshots prove haptics, HDR peak brightness, iOS camera compatibility, or RAW export math.
