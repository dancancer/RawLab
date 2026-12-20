# iOS App Icon

Adapted on 2026-09-30 from the yellow/cyan dual-frame mark in `RawLabMac/Resources/AppIcon.png`: extends the charcoal background to square edges (removing the macOS transparent margin and rounded tile boundary) while preserving the frame mark. iOS applies the corner mask; no branding or text was added.

- **Master**: `Assets.xcassets/AppIcon.appiconset/AppIcon-1024x1024@1x.png` (opaque 1024px; other catalog sizes resized with `sips`).
- **Validate** (from repository root):

```sh
swift RawLab/tests/ui/AppIconTests.swift RawLab/RawLab/Resources/Assets.xcassets/AppIcon.appiconset
```
