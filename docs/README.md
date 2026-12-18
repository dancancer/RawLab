# Documentation

[English](README.md) | [简体中文](README.zh-CN.md)

The current release is [v0.17.2, build 34](releases/v0.17/v0.17.2.md).
The [GitHub release record](https://github.com/dancancer/RawLab/releases) owns
published packages, checksums and package provenance.

## Guides

- [User manual (v0.16.0)](guides/user-manual.md) and [简体中文用户操作手册](guides/user-manual.zh-CN.md)
- [Installation and published packages](guides/installation.md)
- [iPhone installation](guides/ios-installation.md) and [Simplified Chinese guide](guides/ios-installation.zh-CN.md)
- [macOS](../RawLabMac/README.md), [Windows](../RawLabWindows/README.md), [Android](../RawLabAndroid/README.md) and [iOS builds](../lutools/platform/ios/README.md)
- [Core and CLI](../lutools/README.md), usage (`lutools/docs/usage-guide.md` in git history `079a60a7b`) and look reference (`lutools/docs/look-reference.md` in git history `079a60a7b`)

## Process

- [Repository instructions: Gitflow, release authority and documentation policy](../AGENTS.md)
- [Unified release packaging guide](process/release-packaging-guide.md), [desktop release packaging](process/desktop-release.md) and [website maintenance & deployment guide](process/website-release-guide.md)
- [Multi-PR integration workflow](process/integration-workflow.md)
- [CI local runner pools](process/ci.md): routing, trust model, switching on and off; the earlier hosted CI policy and coverage boundaries are in git history (`docs/process/ci.md` at `079a60a7b`; Apple shell registry in `scripts/ci/apple-shell-manifest.json`)
- Localization (`docs/process/localization.md` in git history `079a60a7b`)

## Reference

- [Color and rendering contract](../lutools/docs/color-contract.md), platform integration (`lutools/docs/platform-integration.md` in git history `079a60a7b`) and iOS API (`lutools/docs/ios-api.md` in git history `079a60a7b`)
- [Edit JSON and Agent interface](../lutools/docs/edit-json.md)
- [Native DCP look](reference/formats/native-dcp-look.md) and [DCP HueSatMap/Metal](reference/formats/dcp-hsm-metal.md)
- [Universal LUT contract](reference/formats/universal-lut.md), LUT preparation (`lutools/docs/lut-preparation.md` in git history `079a60a7b`) and [Fujifilm LUT compatibility](reference/formats/fuji-lut-compatibility.md)
- [Native-client lens correction](reference/platforms/lens-correction.md)
- [RUM privacy, events and packaging contract](reference/rum-analytics.md)
- [Bundled looks and source audit](luts/README.md), [licensing and attribution](reference/licensing.md)

## Architecture And Design

- [Architecture baseline (synced to `079a60a7b` / 0.15 cut point)](architecture/baseline.md): layered topology, frozen C ABI (`RFB1` TLV / store / GPU surface), SQLite WAL persistence, MCP worker protocol, CI contracts and index of retained authoritative docs
- [Sony Wi-Fi photo transfer design](design/camera-transfer/sony-wifi-design.md), [experimental desktop tool](../tools/camera-transfer/README.md) and camera vendor SDK survey (`docs/design/camera-transfer/vendor-sdk-survey.md` in git history `079a60a7b`): Sony α7C II protocol and macOS import experiment; other platforms and brands remain outside the implementation
- UI/UX interaction contract (`docs/design/editor-workspace/ui-ux-interaction-contract.md` in git history `079a60a7b`): scope summaries, quick presets, one-action export, adaptive workspace and look browsing; iteration record (`docs/archive/integration/ui-ux-optimization-20261030.md` in git history `079a60a7b`)
- Edited-photo markers and previews (`docs/design/editor-workspace/edited-photo-previews.md` in git history `079a60a7b`): four-platform pencil markers, saved-effect thumbnails, mobile filters and iOS Recently Opened
- [Product scope](../PRODUCT.md), [desktop design](../DESIGN.md) and [product roadmap](architecture/roadmap.md) (historical pre-0.15 roadmap in git history `079a60a7b`)
- Maintained design assets (`docs/design/README.md` in git history `079a60a7b`), including the four-platform app prototype and coverage (`docs/design/editor-workspace/README.md` in git history `079a60a7b`)
- Iteration requirements (`docs/design/editing-iteration/requirements.md` in git history `079a60a7b`) and technical design (`docs/design/editing-iteration/technical-design.md` in git history `079a60a7b`): phase-one remaining work, all of phase two and desktop updates
- Workspace sub-requirements (`docs/design/editor-workspace/requirements.md` in git history `079a60a7b`) and native sub-design (`docs/design/editor-workspace/technical-design.md` in git history `079a60a7b`), ITER-02 based on the r4 four-platform prototype
- Active architecture and performance review, 2026-10-18 (`docs/architecture/architecture-and-performance-review-2026-10-18.md` in git history `079a60a7b`), with separate historical measurements and current-code static recheck
- Active cross-camera preset roadmap (`docs/architecture/cross-camera-presets-roadmap.md` in git history `079a60a7b`), including outstanding quality gates
- [Owner transformation ADR, 2026-11-19](architecture/adr-2026-11-19-owner-transformation.md): root causes, overturned decisions, four-wave roadmap exit criteria and settled D1-D7 rulings
- [Working color space ADR, 2026-12-11](architecture/adr-2026-12-11-working-color-space.md): keep unbounded linear BT.709; for processing version 4 sRGB output, hue-preserving compression inside the neutral display transform and one shared out-of-range step before encoding (formulas chosen by prototype); wide-gamut export left to #782
- Edit memory and batch export design (`docs/design/2026-10-09-edit-memory-batch-export/README.md` in git history `079a60a7b`)
- Phone HDR photo design (`docs/design/hdr-photos/technical-design.md` in git history `079a60a7b`) and Android/Windows scope (`docs/design/hdr-photos/android-windows.md` in git history `079a60a7b`): four-client gain-map import, basic editing, HDR/SDR previews and compatible JPEG output; supported systems and remaining device coverage are listed in the [0.11.0 release notes](releases/v0.11/v0.11.0.md)
- [Normal X3F rendering](../lutools/docs/x3f-rendering.md): supported Sigma camera families, rendering modes, CPU execution and compatibility limits

## Releases

User-facing notes and corresponding-source instructions are grouped by release
line. Historical acceptance and integration records are separate from these
deliverables.

| Release line | Notes and source instructions |
| --- | --- |
| 0.17 | [0.17.2](releases/v0.17/v0.17.2.md); [0.17.1](releases/v0.17/v0.17.1.md); [0.17.0](releases/v0.17/v0.17.0.md) |
| 0.16 | [0.16.1](releases/v0.16/v0.16.1.md); [0.16.0](releases/v0.16/v0.16.0.md) |
| 0.15 | [0.15.1](releases/v0.15/v0.15.1.md); [0.15.0](releases/v0.15/v0.15.0.md) |
| 0.14 | [0.14.1](releases/v0.14/v0.14.1.md); [0.14.0](releases/v0.14/v0.14.0.md) |
| 0.13 | [0.13.0](releases/v0.13/v0.13.0.md) |
| 0.12 | [0.12.1](releases/v0.12/v0.12.1.md); [0.12.0](releases/v0.12/v0.12.0.md) |
| 0.11 | [0.11.0](releases/v0.11/v0.11.0.md) |
| 0.10 | [0.10.0](releases/v0.10/v0.10.0.md) |
| 0.9 | [0.9.3](releases/v0.9/v0.9.3.md); [0.9.2](releases/v0.9/v0.9.2.md); [0.9.1](releases/v0.9/v0.9.1.md); [0.9.0](releases/v0.9/v0.9.0.md) |
| 0.8 | [0.8.2](releases/v0.8/v0.8.2.md), [source](releases/v0.8/v0.8.2-source.md), [Chinese announcement](releases/v0.8/v0.8.2-xiaohongshu.md); [0.8.1](releases/v0.8/v0.8.1.md), [source](releases/v0.8/v0.8.1-source.md); [0.8.0](releases/v0.8/v0.8.0.md), [source](releases/v0.8/v0.8.0-source.md) |
| 0.7 | [0.7.0](releases/v0.7/v0.7.0.md), [source](releases/v0.7/v0.7.0-source.md) |
| 0.6 | [0.6.0](releases/v0.6/v0.6.0.md), [source](releases/v0.6/v0.6.0-source.md), [Chinese update notes](releases/v0.6/master-recipes-update.md) |
| 0.5 | [0.5.1](releases/v0.5/v0.5.1.md), [source](releases/v0.5/v0.5.1-source.md); [0.5.0](releases/v0.5/v0.5.0.md), [source](releases/v0.5/v0.5.0-source.md) |
| 0.4 | [0.4.1](releases/v0.4/v0.4.1.md), [LibRaw source build](releases/v0.4/libraw-0.22.2-build.md), [0.4.0](releases/v0.4/v0.4.0.md) |
| 0.3 | [0.3.0](releases/v0.3/v0.3.0.md) |
| 0.2 | [0.2.1](releases/v0.2/v0.2.1.md), [0.2](releases/v0.2/v0.2.md) |
| 0.1 | [Mac 0.1](releases/v0.1/v0.1.md), [Android 0.1.0](releases/v0.1/android-v0.1.0.md) |

## History

- [Changelog](../CHANGELOG.md)
- Cross-PR release acceptance, integration and review archive (`docs/archive/README.md` in git history `079a60a7b`)

Single-PR verification, measurements, reproduction notes and readiness lists
belong in PR descriptions, not new repository documents. Removed historical
records remain available through immutable Git links where existing references
still need their original evidence.
