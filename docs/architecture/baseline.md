# RawLab 架构基线（Architecture Baseline）

> **同步基线**：`origin/development` @ `0b9b0559c`（`v0.15.0` / build `28` 已回合至 `development`，见 [Shared/version.json](../../Shared/version.json)；目录文件数、测试套件数与清单条目数沿用 `079a60a7b` 切出快照）。  
> **维护原则**：本文档只记录无法从单一文件直观看到的跨模块结构、协议边界与权威真源入口；文中出现的目录文件数、测试套件数与清单条目数均为 `079a60a7b` 基线快照。具体字段枚举、资源数量、版本号与脚本清单直接以仓库内机器可读规格和 `scripts/ci/` 契约测试为准，避免正文与代码漂移。

## 1. 总体分层与仓库拓扑

RawLab 是全离线跨平台 RAW / 照片显影编辑器（`GPL-3.0-only` + 阿里云 RUM 链接例外），所有色彩、几何、显影与持久化核心逻辑收敛在共享 C++17 核心 `lutools` 中，由四端原生客户端与 CLI / MCP 薄壳复用：

```text
┌───────────────────────────────────────────────────────────────────────────┐
│  Native Clients & Automation Shells                                       │
│  iOS (RawLab) · macOS (RawLabMac) · Android (RawLabAndroid) ·             │
│  Windows WPF (RawLabWindows) · CLI (sony2fuji) · MCP (tools/mcp)          │
├──────────────────────────────────┬────────────────────────────────────────┤
│  Apple Shared SwiftPM            │  Single-Source Specs & Generators      │
│  Shared/RawLabKit (58 files)     │  Shared/specs/ · Shared/fixtures/      │
│  RawLabNative / NativeTypes /    │  Shared/strings/ · master-recipes.json │
│  InspectionNative (Package.swift)│  assets-manifest.json · BundledLooks/  │
├──────────────────────────────────┴────────────────────────────────────────┤
│  Frozen C ABI Boundary (lutools/include/sony2fuji/ffi/)                   │
│  sony2fuji_c.h · sony2fuji_hdr.h (RFB1 TLV / Store / Domain / Surface)    │
├───────────────────────────────────────────────────────────────────────────┤
│  Shared C++17 Core (lutools/)                                             │
│  core/ (176) · gpu/ (65) · ai/ (33) · ffi/ (15) · platform/ (15) · cli/   │
│  + Rust staticlib x3f-bridge/ (rawlab-x3f, Rust MSRV 1.88 / edition 2021) │
│  + Vendored/pinned deps: LibRaw, Adobe DNG SDK, Lensfun, SQLite 3.54.1,   │
│    Highway SIMD, libspng, libultrahdr, nlohmann/json                      │
└───────────────────────────────────────────────────────────────────────────┘
```

| 层级 | 目录 / 入口 | 职责与技术栈 |
| --- | --- | --- |
| 共享核心 | [lutools/CMakeLists.txt](../../lutools/CMakeLists.txt) | C++17 显影管线、SDR/HDR 解码与渲染、GPU 后端、DualDn AI 降噪、SQLite WAL 存储、Sony PTP/IP 会话驱动与 `sony2fuji` CLI |
| X3F 桥接 | [lutools/x3f-bridge/Cargo.toml](../../lutools/x3f-bridge/Cargo.toml) | Rust `staticlib`（`rawlab-x3f`，MSRV `1.88`，CI 固定工具链 `1.99.1` 见 [prepare-rust.sh](../../scripts/ci/prepare-rust.sh)），封装 `x3fuse-core` 提供 Sigma X3F 普通模式解码（纯 CPU 路径） |
| 规格与资源 | [Shared/specs/adjustment-fields-v1.json](../../Shared/specs/adjustment-fields-v1.json)、[Shared/assets-manifest.json](../../Shared/assets-manifest.json) | 调整字段契约（`079a60a7b` 快照：`total_fields: 118` / `transfer_fields: 115` / `divergent_fields: 60`）、外置 LUT（59 个 `.cube`）与测试 RAW 校验清单、[大师配方](../../Shared/master-recipes.json)（14 款）、[内置外观目录](../../Shared/BundledLooks/catalog.json)（29 款）与 6 语种文案（[Shared/strings/README.md](../../Shared/strings/README.md)） |
| Apple 共享层 | [Package.swift](../../Package.swift) | Swift 6.0 静态库（`macOS 14+` / `iOS 18+`）：`RawLabKit`、`RawLabNativeTypes`、`RawLabInspectionNative`、`RawLabNative` |
| 四端原生壳 | [macOS](../../RawLabMac/README.md)、[iOS](../../lutools/platform/ios/README.md)、[Android](../../RawLabAndroid/README.md)、[Windows](../../RawLabWindows/README.md) | macOS（SwiftUI/AppKit）、iOS/iPadOS（SwiftUI/UIKit）、Android（Kotlin + Jetpack Compose，[build.gradle.kts](../../RawLabAndroid/app/build.gradle.kts)）、Windows x64（`.NET 8` + WPF + Velopack，[RawLabWindows.csproj](../../RawLabWindows/RawLabWindows.csproj)） |
| MCP 服务 | [tools/mcp/README.md](../../tools/mcp/README.md) | Python 薄适配器（`rawlab_mcp`），调用 `sony2fuji` CLI / `--worker` 会话提供只读诊断与可选 `--enable-gui-sync` 桌面同步 |
| 无线传图实验工具 | [tools/camera-transfer/README.md](../../tools/camera-transfer/README.md) | Go 桌面实验工具（原 `android-connect` 实验包已退休并入 `RawLabAndroid`） |
| 端到端与性能套件 | [tests/e2e_perf/TEST_INFRA.md](../../tests/e2e_perf/TEST_INFRA.md) | 黑盒 E2E 与四端/CLI/MCP 基准回归套件（M6 并入 `development`） |

## 2. 公共接口与单参数通道（Single Parameter Channel）

所有跨语言调用统一经过 [sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h) 与 [sony2fuji_hdr.h](../../lutools/include/sony2fuji/ffi/sony2fuji_hdr.h)，并受 `scripts/ci/` 静态守卫约束：

- **冻结的旧 setter**：30 个历史 `sony2fuji_session_set_*` setter 已冻结（由 `scripts/ci/test_abi_header_freeze.py` 锁定），禁止新增逐字段 C ABI setter。
- **JSON 参数通道**：`sony2fuji_apply_params` 接受符合 `lutools/docs/edit-json-v1..v20.schema.json`（当前最高 `v20`）的规范 `EditRecipe` / `edit_state_json`。
- **统一二进制 TLV 通道（`RFB1`）**：[params_binary_tlv.h](../../lutools/src/domain/recipe/params_binary_tlv.h) 与 `sony2fuji_apply_params_binary`（`079a60a7b` / PR `#772`）提供 SDR/HDR 统一的事务性二进制参数提交（支持 `FullSnapshot` 与 `IncrementalPatch`；头/tag/范围非法时原子回滚）。
- **模块化 FFI 域入口**（`lutools/src/ffi/`）：
  - [domain_c.cpp](../../lutools/src/ffi/domain_c.cpp)：参数传输校验/捕获/预览摘要（`sony2fuji_transfer_*`）、EditRecipe 规范化、批处理日志（`sony2fuji_batch_journal_*`）与脱敏诊断日志（`sony2fuji_diag_*`）。
  - [store_c.cpp](../../lutools/src/ffi/store_c.cpp)：统一 SQLite 存储 C ABI（`sony2fuji_store_*` / `sony2fuji_edits_*` / `sony2fuji_presets_*`）。
  - [sony2fuji_buffer_c.cpp](../../lutools/src/ffi/sony2fuji_buffer_c.cpp) / [inspection_c.cpp](../../lutools/src/ffi/inspection_c.cpp)：图像加载、直方图、B→S→H 量化分析与非破坏视觉检视层。
  - [sony_ptpip_c.cpp](../../lutools/src/ffi/sony_ptpip_c.cpp) / [sony_ptpip_session_c.cpp](../../lutools/src/ffi/sony_ptpip_session_c.cpp)：Sony Wi-Fi PTP/IP 联机与会话状态机。
- **CLI 安全公共头**：[processing_version.h](../../lutools/include/sony2fuji/processing_version.h)（`Legacy = 1`、`C5V2 = 2`、`BasicV3 = 3`、未发布的 `FrontEndV4 = 4`）、[edit_recipe_transfer.h](../../lutools/include/sony2fuji/edit_recipe_transfer.h)（`recipeToTransferPayload`）、[worker_session.h](../../lutools/include/sony2fuji/worker_session.h)（长生命周期 worker 跨精确渲染缓存保留）。

## 3. 渲染、色彩、GPU 与 AI 管线

- **模块化管线**：`Pipeline` 内部已拆分为 `pipeline_{raw,x3f,ai,lens,geometry,gpu_dispatch,render,roi,io,probes,query,state,helpers}.cpp` 及视口/字段/RAW 缓存头，配合 `photo_pipeline_stages.cpp` 与 `hdr_pipeline.cpp` 执行显影。
- **色彩与 HDR 契约**：
  - 线性 RAW → 相机空间白平衡 → 显影与调色 → `F-Gamut` / `F-Log2` → 3D LUT / `.rlook` DCP 外观；细节见 [color-contract.md](../../lutools/docs/color-contract.md)。
  - 手机增益图 HDR JPEG/HEIF、相机 RAW 与 Apple ProRAW 采用独立 HDR / SDR 编辑态；含孤立 `hdrgm:` / `GContainer` / `HDRGainMap` / ISO 21496-1 元数据但缺少副流的完整单流 JPEG 按普通 SDR 解码（PR `#771`）；详见 [hdr-color-contract.md](../../lutools/docs/hdr-color-contract.md)。
- **GPU 全驻留与零拷贝显示（[lut_gpu.h](../../lutools/include/sony2fuji/gpu/lut_gpu.h)）**：
  - 支持 **Metal**（含嵌入式预编译 `.metallib` 及模拟器/老设备回退）、**Direct3D 11** 与 **OpenGL ES 3.1**，覆盖 SDR 全驻留、普通光栅图（`DisplayBuffer`）、1:1 `ViewportROI` 与 HDR GPU 加速。
  - 零拷贝 GPU 显示表面通过 `sony2fuji_gpu_query_surface_caps` / `sony2fuji_session_render_surface*` / `sony2fuji_hdr_display_surface` 对接三种原生句柄：`METAL_IOSURFACE`、`D3D11_SHARED_HANDLE` 与 `ANDROID_HARDWARE_BUFFER`。
  - **不变量**：GPU `Auto` 保留 CPU 回退，`Force` 失败即报错不伪装成功；Sigma X3F 普通模式严格走 CPU 路径。
- **CPU SIMD 与并行执行**：
  - 使用 **Google Highway**（`rawlab_hwy`，`{lut,photo_color,eaw,hdr,simd}_hwy.cpp`）提供运行时动态派发 SIMD 核，空间滤波采用 64 行滚动环形缓冲分条（strip-mining）以控制峰值内存。
  - [cpu_executor.h](../../lutools/src/base/cpu_executor.h) 提供统一线程池（`DECODE` / `DEVELOP` 等阶段），配合 `libspng`（`rawlab_spng`）加速 16 位无损 PNG 导出。
  - macOS 与 Windows 桌面端采用 3 阶段并发批量导出管线（`BatchExport` + `BatchJournal` 可恢复日志）。
- **AI 降噪（硬件 GPU 专用例外）**：
  - DualDn（0–100% 连续混合，支持批处理推理）**仅在硬件 GPU 后端运行**（Apple Silicon macOS Core ML、Windows x64 DirectML），不可用时显式报错，**绝不回退到 CPU 神经网络推理**；模型按需下载且保留独立非商用许可。

## 4. 持久化、并发与 MCP 协议

- **统一 SQLite WAL 存储（[edit_store_sqlite.h](../../lutools/src/domain/store/edit_store_sqlite.h)）**：
  - 内置 `SQLite 3.54.1`（`lutools/third_party/sqlite3`），统一管理 `Edits/edits.db` 与 `Presets/presets.db`（WAL 模式），通过 `sony2fuji_store_migrate_legacy` 支持从旧版 5 种 JSON 布局自动一次性无损迁移（四端原生壳含 Android 均已切至原生 store C ABI，见 [CoreEditStoreBackend.swift](../../Shared/RawLabNative/CoreEditStoreBackend.swift)）。
  - 兼容桥接（`savePresetWithJsonBridge` 等）在单次 `ScopedFileLock`（`.lock`）内校验外部 `edits.json` / `presets.json` SHA-256 变更、更新 SQLite WAL + `notify_seq` + `.notify` 标记，并回投兼容 JSON 快照，严格执行「读取-增量合并-保留未知与正交字段」契约。
- **桌面热重载**：Apple 侧由 [ExternalStoreFileWatcher.swift](../../Shared/RawLabKit/Store/ExternalStoreFileWatcher.swift)、Windows 侧由 [ExternalStoreWatcher.cs](../../RawLabWindows/Core/Store/ExternalStoreWatcher.cs) 监听外部变更，与本地异步写盘串行排空或通过递增纪元作废在途旧写盘。
- **MCP 协议与常驻 Worker（[adapter.py](../../tools/mcp/src/rawlab_mcp/adapter.py) / [server.py](../../tools/mcp/src/rawlab_mcp/server.py)）**：
  - 统一 `protocol_version: 1` envelope（`{protocol_version, command, ok, result, error}`），状态码与错误码集合由 `scripts/ci/test_mcp_protocol_contract.py` 对齐 `sony2fuji_c.h` 与 CLI；请求与响应 `json.dumps` 均强制 `allow_nan=False`。
  - 默认暴露 7 个只读工具（`capabilities`、`validate_recipe`、`image_info`、`render_preview`、`export_photo`、`diagnose_image`、`list_catalog_looks`）；仅在显式开启 `--enable-gui-sync` 时注册 `save_preset` 与 `sync_photo_edit`。
  - 当 CLI 能力协商返回 `worker_protocol == 1` 时，自动拉起 `sony2fuji --worker` 常驻进程复用解码与 GPU 缓存。

## 5. CI 契约门禁与单一真源生成器

- **4 个 `--check` 生成器**（生成物禁止手工维护）：
  - [scripts/catalog/generate.py](../../scripts/catalog/generate.py)
  - [scripts/localization/generate.py](../../scripts/localization/generate.py)
  - [scripts/specs/generate.py](../../scripts/specs/generate.py)
  - [scripts/version/generate.py](../../scripts/version/generate.py)
- **CI 静态契约测试**：`scripts/ci/test_*.py`（`079a60a7b` 快照共 42 套；工作流定义见 [.github/workflows/ci.yml](../../.github/workflows/ci.yml)），覆盖 ABI 冻结、单参数通道、字段规格棘轮（`divergence_policy`）、MCP 协议与跨端锁一致性、相对链接完整性（`test_doc_links.py`）、iOS InfoPlist 本地化、仓库卫生与 Apple shell 脚本归属清单（[apple-shell-manifest.json](../../scripts/ci/apple-shell-manifest.json)，76 条目）。
- **高风险路径审批**：触及 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py) 所列路径的 PR 受 `R-GOV-1`（`test_contract_monotonicity.py`）约束，并强制要求绑定当前 head/base SHA 的 `/interrogate` 独立 / carbon 复核。

## 6. 权威文档索引

所有活跃相对链接均受 `scripts/ci/test_doc_links.py` 保护；已裁撤的历史文档可通过 `git show 079a60a7b:<path>` 查阅。

- **治理与流程**：[AGENTS.md](../../AGENTS.md) · [多 PR 集成协作规范](../process/integration-workflow.md) · [统一发版打包指南](../process/release-packaging-guide.md) · [桌面发版补充](../process/desktop-release.md)
- **产品与设计**：[PRODUCT.md](../../PRODUCT.md) · [DESIGN.md](../../DESIGN.md) · [产品路线图](roadmap.md) · [design.json](../../.impeccable/design.json)
- **核心架构与 ADR**：[Owner 架构改造 ADR (2026-11-19)](adr-2026-11-19-owner-transformation.md) · [工作色彩空间 ADR (2026-12-11)](adr-2026-12-11-working-color-space.md) · [DualDn 降噪接入](dualdn-inline-denoise.md) · [RAW AI 降噪路径路由](raw-ai-format-routing.md) · [大师配方规格](master-recipes.md)
- **核心契约（`lutools/docs/`）**：[色彩与渲染契约](../../lutools/docs/color-contract.md) · [HDR 色彩契约](../../lutools/docs/hdr-color-contract.md) · [Edit JSON 与 Agent 接口](../../lutools/docs/edit-json.md) · [图像处理版本兼容](../../lutools/docs/processing-version.md) · [处理并发与取消契约](../../lutools/docs/processing-concurrency.md) · [X3F 显影契约](../../lutools/docs/x3f-rendering.md)
- **格式与平台参考**：[RAW 格式支持清单](../reference/raw-format-support.md) · [Native DCP Look](../reference/formats/native-dcp-look.md) · [DCP HueSatMap / Metal](../reference/formats/dcp-hsm-metal.md) · [Universal LUT](../reference/formats/universal-lut.md) · [Fujifilm LUT 兼容](../reference/formats/fuji-lut-compatibility.md) · [LUT 色彩契约 v1](../reference/formats/lut-color-contract-v1.md) · [SPP X3F 解码管线](../reference/formats/spp-x3f-decoding-pipeline.md) · [原生镜头校正](../reference/platforms/lens-correction.md) · [RUM 使用统计契约](../reference/rum-analytics.md) · [故障诊断日志契约](../reference/diagnostic-logging.md) · [许可与归属](../reference/licensing.md)
- **无线传图与联机**：[Sony Wi-Fi 传图设计](../design/camera-transfer/sony-wifi-design.md) · [无线联机实拍设计](../design/camera-transfer/wireless-tethering.md)
