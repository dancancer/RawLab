# Documentation

[English](README.md) | [简体中文](README.zh-CN.md)

Current release: [v0.20.0, build 44](releases/v0.20/v0.20.0.md); on Windows [v0.20.1, build 45](releases/v0.20/v0.20.1.md). Published packages, checksums, and provenance live on [GitHub Releases](https://github.com/dancancer/RawLab/releases).

## Guides

- [User manual (v0.20.0)](guides/user-manual.md) · [简体中文用户操作手册](guides/user-manual.zh-CN.md) · [0.18 Technical Deep Dive](https://raw-lab.io/blog/rawlab-0-18/) ([简体中文](https://raw-lab.io/zh/blog/rawlab-0-18/))
- [Installation and published packages](guides/installation.md)
- [AI denoise model manual & mirror installation](guides/ai-model-installation.md) · [AI 模型手动下载与国内镜像一键安装指南](guides/ai-model-installation.zh-CN.md)
- [iPhone installation](guides/ios-installation.md) · [简体中文安装指南](guides/ios-installation.zh-CN.md)
- Clients: [macOS](../RawLabMac/README.md) · [Windows](../RawLabWindows/README.md) · [Android](../RawLabAndroid/README.md) · [iOS build](../lutools/platform/ios/README.md) · [Linux](../RawLabLinux/README.md) (beta, first published with 0.19.0)
- Core & tools: [Core and CLI](../lutools/README.md) · [`rawlab_mcp` MCP server](../tools/mcp/README.md) · [Film data CLI](../tools/film-data/README.md) · [E2E & perf test infra](../tests/e2e_perf/TEST_INFRA.md)

## Process

- [Repository instructions](../AGENTS.md)
- [CI & verification guide](process/ci.md): local CI gate runs, `ci.yml` selection/reuse, and JIT local runner pools (Apple shell registry: `scripts/ci/apple-shell-manifest.json`; historical policy in git history `079a60a7b`)
- [Release packaging guide](process/release-packaging-guide.md) · [Desktop release packaging](process/desktop-release.md) · [Website maintenance & deployment](process/website-release-guide.md)
- [Multi-PR integration workflow](process/integration-workflow.md)

## Reference

- Contracts: [Color and rendering contract](../lutools/docs/color-contract.md) · [DCP camera input profile](../lutools/docs/camera-input-profile.md) · [Edit JSON & Agent interface](../lutools/docs/edit-json.md) · [Normal X3F rendering](../lutools/docs/x3f-rendering.md)
- Formats: [RAW format support](reference/raw-format-support.md) · [SPP X3F decoding pipeline](reference/formats/spp-x3f-decoding-pipeline.md) · [LUT color contract v1](reference/formats/lut-color-contract-v1.md) · [Universal LUT contract](reference/formats/universal-lut.md) · [Fujifilm LUT compatibility](reference/formats/fuji-lut-compatibility.md) · [Native DCP look](reference/formats/native-dcp-look.md) · [DCP HueSatMap/Metal](reference/formats/dcp-hsm-metal.md)
- Platform, privacy & legal: [Lens correction](reference/platforms/lens-correction.md) · [RUM privacy & events](reference/rum-analytics.md) · [Diagnostic logging](reference/diagnostic-logging.md) · [Bundled looks & source audit](luts/README.md) · [Licensing & attribution](reference/licensing.md)

## Architecture & Design

- [Architecture baseline (synced to `3904b70bd` / 0.18.0)](architecture/baseline.md): layered topology, frozen C ABI (`RFB1` TLV / store / GPU surface), SQLite WAL persistence, MCP protocol, and CI contracts
- Core architecture: [8-layer DAG (`lutools`)](architecture/lutools-8layer-dag.md) · [DualDn inline denoise](architecture/dualdn-inline-denoise.md) · [RAW / AI format routing](architecture/raw-ai-format-routing.md) · [Master recipes](architecture/master-recipes.md) · [Large-file refactoring plan (2026-12-16)](architecture/large-file-refactoring-plan-2026-12-16.md)
- Decisions & roadmap: [Owner transformation ADR (2026-11-19)](architecture/adr-2026-11-19-owner-transformation.md) · [Working color space ADR (2026-12-11)](architecture/adr-2026-12-11-working-color-space.md) · [Product roadmap](architecture/roadmap.md) · [Film simulation data survey (2026-12-16)](architecture/film-simulation-data-survey-2026-12-16.md)
- Design & IPC: [Agent IPC v1](design/agent-ipc-v1.md) · [Sony Wi-Fi photo transfer](design/camera-transfer/sony-wifi-design.md) · [Wireless tethering](design/camera-transfer/wireless-tethering.md) · [Experimental desktop transfer tool](../tools/camera-transfer/README.md)
- Film data digitization & merge: [A0 source registry & digitization](design/film-data/2026-12-16-a0-source-registry-and-digitization.md) · [A0C bitmap plan](design/film-data/2026-12-16-a0c-bitmap-plan.md) · [O1 engine merge](design/film-data/2026-12-16-o1-engine-merge.md)
- Product & design system: [Product scope](../PRODUCT.md) · [Design system](../DESIGN.md)
- Historical specs in git history `079a60a7b`: `docs/design/README.md`, `docs/design/editor-workspace/`, `docs/design/editing-iteration/`, `docs/design/hdr-photos/`, `docs/design/camera-transfer/android-camera-ui.md`, `docs/design/2026-10-09-edit-memory-batch-export/`

## Releases

| Line | Release Notes |
| --- | --- |
| 0.20 | [0.20.1](releases/v0.20/v0.20.1.md) (Windows only) · [0.20.0](releases/v0.20/v0.20.0.md) |
| 0.19 | [0.19.2](releases/v0.19/v0.19.2.md) · [0.19.1](releases/v0.19/v0.19.1.md) · [0.19.0](releases/v0.19/v0.19.0.md) |
| 0.18 | [0.18.5](releases/v0.18/v0.18.5.md) · [0.18.4](releases/v0.18/v0.18.4.md) · [0.18.3](releases/v0.18/v0.18.3.md) · [0.18.2](releases/v0.18/v0.18.2.md) · [0.18.1](releases/v0.18/v0.18.1.md) · [0.18.0](releases/v0.18/v0.18.0.md) |
| 0.17 | [0.17.2](releases/v0.17/v0.17.2.md) · [0.17.1](releases/v0.17/v0.17.1.md) · [0.17.0](releases/v0.17/v0.17.0.md) |
| 0.16 | [0.16.1](releases/v0.16/v0.16.1.md) · [0.16.0](releases/v0.16/v0.16.0.md) |
| 0.15 | [0.15.1](releases/v0.15/v0.15.1.md) · [0.15.0](releases/v0.15/v0.15.0.md) |
| 0.14 | [0.14.1](releases/v0.14/v0.14.1.md) · [0.14.0](releases/v0.14/v0.14.0.md) |
| 0.13 | [0.13.0](releases/v0.13/v0.13.0.md) |
| 0.12 | [0.12.1](releases/v0.12/v0.12.1.md) · [0.12.0](releases/v0.12/v0.12.0.md) |
| 0.11 | [0.11.0](releases/v0.11/v0.11.0.md) |
| 0.10 | [0.10.0](releases/v0.10/v0.10.0.md) |
| 0.9 | [0.9.3](releases/v0.9/v0.9.3.md) · [0.9.2](releases/v0.9/v0.9.2.md) · [0.9.1](releases/v0.9/v0.9.1.md) · [0.9.0](releases/v0.9/v0.9.0.md) |
| 0.8 | [0.8.2](releases/v0.8/v0.8.2.md) ([source](releases/v0.8/v0.8.2-source.md), [zh](releases/v0.8/v0.8.2-xiaohongshu.md)) · [0.8.1](releases/v0.8/v0.8.1.md) ([source](releases/v0.8/v0.8.1-source.md)) · [0.8.0](releases/v0.8/v0.8.0.md) ([source](releases/v0.8/v0.8.0-source.md)) |
| 0.7 | [0.7.0](releases/v0.7/v0.7.0.md) ([source](releases/v0.7/v0.7.0-source.md)) |
| 0.6 | [0.6.0](releases/v0.6/v0.6.0.md) ([source](releases/v0.6/v0.6.0-source.md), [master recipes](releases/v0.6/master-recipes-update.md)) |
| 0.5 | [0.5.1](releases/v0.5/v0.5.1.md) ([source](releases/v0.5/v0.5.1-source.md)) · [0.5.0](releases/v0.5/v0.5.0.md) ([source](releases/v0.5/v0.5.0-source.md)) |
| 0.4 | [0.4.1](releases/v0.4/v0.4.1.md) ([LibRaw build](releases/v0.4/libraw-0.22.2-build.md)) · [0.4.0](releases/v0.4/v0.4.0.md) |
| 0.3 | [0.3.0](releases/v0.3/v0.3.0.md) |
| 0.2 | [0.2.1](releases/v0.2/v0.2.1.md) · [0.2](releases/v0.2/v0.2.md) |
| 0.1 | [Mac 0.1](releases/v0.1/v0.1.md) · [Android 0.1.0](releases/v0.1/android-v0.1.0.md) |

## History

- [Changelog](../CHANGELOG.md)
- Pre-0.15 acceptance and review records remain in git history (`docs/archive/README.md` at `079a60a7b`); single-PR verification belongs in PR descriptions.
