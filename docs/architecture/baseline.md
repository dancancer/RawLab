# RawLab 架构基线（Architecture Baseline）

> **对齐基线**：`origin/development` @ `3904b70bd`（`v0.18.0` / build `35`，见 [Shared/version.json](../../Shared/version.json)）。
>
> **维护原则**：本文档仅阐述跨模块架构边界、运行时数据流与权威契约入口；枚举字段、版本号与测试清单以仓内机器可读规格及 `scripts/ci/` 契约测试为唯一真源。

## 1. 总体分层与仓库拓扑

RawLab 是全离线跨平台 RAW / 照片显影编辑器（`GPL-3.0-only` + `LICENSE-ALIYUN-RUM-EXCEPTION` / `LICENSE-RAWLAB-ANALOG-EXCEPTION`）。所有色彩科学、几何坐标映射、显影算子与持久化存储收敛在共享 C++17 核心 `lutools` 中，由四端原生客户端、Linux 桌面客户端（测试版）与 CLI / MCP 薄壳复用：

```text
┌────────────────────────────────────────────────────────────────────────────┐
│  Native Clients & Automation Shells                                        │
│  iOS (RawLab) · macOS (RawLabMac) · Android (RawLabAndroid) ·              │
│  Windows WPF (RawLabWindows) · Linux Qt (RawLabLinux, beta) ·              │
│  CLI (sony2fuji) · MCP (tools/mcp)                                         │
├───────────────────────────────────┬────────────────────────────────────────┤
│  Apple Shared SwiftPM             │  Single-Source Specs & Generators      │
│  Shared/RawLabKit (80) ·          │  Shared/specs/ · Shared/fixtures/      │
│  RawLabAppleUI (22) ·             │  Shared/strings/ · master-recipes.json │
│  RawLabNative (14) ·              │  assets-manifest.json · BundledLooks/  │
│  RawLabNativeTypes (10) ·         │  AnalogAssets/ · ai-models/            │
│  RawLabInspectionNative (1)       │                                        │
├───────────────────────────────────┴────────────────────────────────────────┤
│  Frozen C ABI Boundary (lutools/include/sony2fuji/ffi/)                    │
│  sony2fuji_c.h · sony2fuji_hdr.h · analog_extension.h (RFB1 TLV / Store)   │
├────────────────────────────────────────────────────────────────────────────┤
│  Shared C++17 Core — 8-Layer Unidirectional DAG (lutools/src/, 508 files)  │
│  L8 cli/ (12) ─▶ include/ ─▶ L7 ffi/ (28) ─▶ L6 pipeline/ (50)             │
│  L6 ─▶ L5 backends/ (163: cpu_hwy, gpu/{common,metal,gles,d3d11}, ai)      │
│  L6 ─▶ Plugin analog/ (17, analog_engine_entry.h)                          │
│  L6/L5 ─▶ L4 domain/ (135) ─▶ L3 codecs/ (62) ─▶ L2 platform/ (7) ─▶ L1 base/ (34) │
│  + Rust staticlib x3f-bridge/ (rawlab-x3f, MSRV 1.88 / edition 2021)       │
│  + Vendored/pinned deps: LibRaw 0.22.2, Adobe DNG SDK 1.7.1, Lensfun 0.3.4,│
│    SQLite 3.54.1, Highway SIMD, libspng, libultrahdr, pugixml 1.15, json   │
└────────────────────────────────────────────────────────────────────────────┘
```

| 层级 | 目录 / 入口 | 职责与技术栈 |
| --- | --- | --- |
| 共享核心与 8 层 DAG | [lutools/CMakeLists.txt](../../lutools/CMakeLists.txt)、[lutools-8layer-dag.md](lutools-8layer-dag.md) | C++17 显影管线（SDR/HDR）、`base/platform/codecs/domain/backends/pipeline/ffi/cli` 8 层单向依赖 + 静态内建 `analog/` 胶片光学引擎、SQLite WAL 存储与 `sony2fuji` CLI |
| X3F 桥接 | [lutools/x3f-bridge/Cargo.toml](../../lutools/x3f-bridge/Cargo.toml) | Rust `staticlib`（`rawlab-x3f`，MSRV `1.88`，CI 固定工具链见 [prepare-rust.sh](../../scripts/ci/prepare-rust.sh)），封装 `x3fuse-core` 提供 Sigma X3F 普通模式纯 CPU 解码 |
| 规格、外观与洁净胶片数据 | [Shared/specs/adjustment-fields-v1.json](../../Shared/specs/adjustment-fields-v1.json)、[Shared/assets-manifest.json](../../Shared/assets-manifest.json)、[Shared/AnalogAssets](../../Shared/AnalogAssets/) | 调整字段契约（`total_fields: 120` / `transfer_fields: 117` / `local_only_fields: 3` / `divergent_fields: 60`）、大师配方（[Shared/master-recipes.json](../../Shared/master-recipes.json)，13 款可选 v6 白盒 + 1 款已停用旧配方）、内置外观（[Shared/BundledLooks/catalog.json](../../Shared/BundledLooks/catalog.json)，24 款 SDR + HDR Silver）、洁净室 Analog 资产（`film_pack_v4.rfilm` / `diffusion_catalog.roptics`，由 [tools/film-data/README.md](../../tools/film-data/README.md) 生成）与 6 语种文案（[Shared/strings/README.md](../../Shared/strings/README.md)） |
| Apple 共享层 | [Package.swift](../../Package.swift)、`Shared/RawLabAppleUI/` | Swift 6.0 静态库（`macOS 14+` / `iOS 18+`）：`RawLabKit`、`RawLabNativeTypes`、`RawLabInspectionNative`、`RawLabNative`，以及独立的跨端 Apple 视图层 `Shared/RawLabAppleUI` |
| 四端原生壳 | [macOS](../../RawLabMac/README.md)、[iOS](../../lutools/platform/ios/README.md)、[Android](../../RawLabAndroid/README.md)、[Windows](../../RawLabWindows/README.md) | macOS（`RawLabMac/{Sources,Resources,scripts,tests}`）、iOS/iPadOS（`RawLab/`）、Android（Kotlin + Compose，[build.gradle.kts](../../RawLabAndroid/app/build.gradle.kts)）、Windows x64（`.NET 8` + WPF + Velopack，`RawLabWindows/{App,Features,MainWindow,Rendering,Core/*}`，[RawLabWindows.csproj](../../RawLabWindows/RawLabWindows.csproj)） |
| Linux 桌面壳（测试版，0.19.0 起公开发布） | [RawLabLinux](../../RawLabLinux/README.md) | Qt 6.11 Quick + C++17，只经冻结 C ABI 调用核心；用 OpenGL ES 3.1 显影，画面经 DMA-BUF 零拷贝上屏，不可用时改走内存拷贝 |
| MCP 与无线传图工具 | [tools/mcp/README.md](../../tools/mcp/README.md)、[tools/camera-transfer/README.md](../../tools/camera-transfer/README.md) | Python stdio MCP 适配器（`rawlab_mcp`，支持只读诊断、`--enable-gui-sync` 持久化与 `--enable-takeover` 桌面接管）；Go 实验性 Sony Wi-Fi 传图验证工具 |
| E2E 与性能基准 | [tests/e2e_perf/TEST_INFRA.md](../../tests/e2e_perf/TEST_INFRA.md) | 236 个黑盒 E2E 用例（Tier 1–4）与四端/CLI/MCP 基准回归套件（含 `R-PERF-1` / `R-PERF-2`） |

## 2. 公共接口与单参数通道（Single Parameter Channel）

跨语言调用统一经由 [sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h) 与 [sony2fuji_hdr.h](../../lutools/include/sony2fuji/ffi/sony2fuji_hdr.h) 穿越 FFI 边界，并受 `scripts/ci/` 静态守卫约束：

- **冻结的旧 setter**：30 个历史 `sony2fuji_session_set_*` setter 已冻结（`scripts/ci/test_abi_header_freeze.py`），禁止新增逐字段 C ABI setter。
- **JSON 参数通道**：`sony2fuji_apply_params` 消费符合 `lutools/docs/edit-json-v1..v29.schema.json` 的规范 `EditRecipe` / `edit_state_json`。
- **统一二进制 TLV 通道（`RFB1`）**：[params_binary_tlv.h](../../lutools/src/domain/recipe/params_binary_tlv.h) 与 `sony2fuji_apply_params_binary` 提供 SDR/HDR 事务性二进制提交（`FullSnapshot` 与 `IncrementalPatch`；头/tag/范围非法时原子回滚）。
- **模块化 FFI 域入口**（`lutools/src/ffi/`）：
  - [domain_c.cpp](../../lutools/src/ffi/domain_c.cpp)：参数传输校验/捕获/预览摘要（`sony2fuji_transfer_*`）、EditRecipe 规范化、批处理日志（`sony2fuji_batch_journal_*`）与脱敏诊断（`sony2fuji_diag_*`）。
  - [store_c.cpp](../../lutools/src/ffi/store_c.cpp)：统一 SQLite 存储 C ABI（`sony2fuji_store_*` / `sony2fuji_edits_*` / `sony2fuji_presets_*` / 快照 CRUD）。
  - [sony2fuji_buffer_c.cpp](../../lutools/src/ffi/sony2fuji_buffer_c.cpp) / [inspection_c.cpp](../../lutools/src/ffi/inspection_c.cpp)：图像加载、直方图、`B→S→H` 量化分析、视口金字塔与非破坏检视层。
  - [sony_ptpip_c.cpp](../../lutools/src/ffi/sony_ptpip_c.cpp) / [sony_ptpip_session_c.cpp](../../lutools/src/ffi/sony_ptpip_session_c.cpp)：Sony Wi-Fi PTP/IP 联机与会话状态机。
- **CLI 安全公共头**：[processing_version.h](../../lutools/include/sony2fuji/processing_version.h)（`Legacy = 1`、`C5V2 = 2`、`BasicV3 = 3`、`FrontEndV4 = 4`、`BasicV5 = 5`）、[edit_recipe_transfer.h](../../lutools/include/sony2fuji/edit_recipe_transfer.h) 与 [worker_session.h](../../lutools/include/sony2fuji/worker_session.h)。

## 3. 渲染、色彩、GPU 与 AI 管线

- **模块化管线（`lutools/src/pipeline/`）**：`pipeline/sdr/`（`pipeline_{raw,x3f,ai,lens,geometry,gpu_dispatch,render,roi,io,probes,query,state,helpers}.cpp` 及 `photo_pipeline_{look,post_look,stages}.cpp`）与 `pipeline/hdr/`（`hdr_{pipeline,rendering,stream,detail,display,gpu_facade}.cpp`）编排显影阶段。
- **色彩与 HDR 契约**：
  - 无界线性 BT.709 工作空间 → 相机白平衡 → `FrontEndV4` 捕获锐化与场景端 `OkLCh_LMSReg` 保色相色域压缩 → 显影与调色 → `F-Gamut` / `F-Log2` → 3D LUT / `.rlook` DCP 外观 → 广色域/sRGB 编码；详见 [color-contract.md](../../lutools/docs/color-contract.md) 与 [工作色彩空间 ADR](adr-2026-12-11-working-color-space.md)。
  - 手机增益图 HDR JPEG/HEIF、相机 RAW 与 Apple ProRAW 采用独立 HDR/SDR 编辑态；单流伪增益图 JPEG 按普通 SDR 解码；详见 [hdr-color-contract.md](../../lutools/docs/hdr-color-contract.md)。
- **GPU 全驻留与零拷贝显示（[lut_gpu.h](../../lutools/include/sony2fuji/gpu/lut_gpu.h)）**：
  - 后端实现按驱动拆分在 `lutools/src/backends/gpu/{common,metal,gles,d3d11}/`，覆盖 Metal（嵌入式 `.metallib`）、Direct3D 11 与 OpenGL ES 3.1，支持 SDR 全驻留、`DisplayBuffer`、1:1 `ViewportROI`、局部蒙版/修瑕多 Pass 与 HDR GPU 加速。
  - 零拷贝显示表面经 `sony2fuji_gpu_query_surface_caps` / `sony2fuji_session_render_surface*` / `sony2fuji_hdr_display_surface` 对接 `METAL_IOSURFACE`、`D3D11_SHARED_HANDLE`、`ANDROID_HARDWARE_BUFFER` 与 `LINUX_DMABUF`。
  - **不变量**：GPU `Auto` 保留 CPU 回退，`Force` 失败即报错不伪装成功；Sigma X3F 普通模式严格走 CPU 路径。
- **CPU SIMD 与并行执行**：
  - `lutools/src/backends/cpu_hwy/` 基于 **Google Highway** 提供动态派发 SIMD 核（经 `lutools/src/base/{simd_ops,hdr_simd_ops}.h` 解耦），空间滤波采用 64 行滚动环形缓冲分条控制峰值内存。
  - [cpu_executor.h](../../lutools/src/base/cpu_executor.h) 提供统一线程池，配合 `libspng` 与 `libtiff` 执行并发批导与 `16-bit` 无损导出。
- **AI 降噪（硬件 GPU 专用例外）**：
  - `rawlab-ai-denoise-v2`（Fast Ansel / Quality DualDn + Restormer RGB，实现于 `lutools/src/backends/ai/`）**仅在硬件 GPU 后端运行**（Apple Silicon macOS Core ML、Windows x64 DirectML；Linux 可选构建，经 ONNX Runtime WebGPU 插件使用 Vulkan），不可用时显式报错，**绝不回退到 CPU 神经网络推理**；模型按需下载并保留独立非商用许可。

## 4. 持久化、热重载与 MCP / Agent IPC 协议

- **统一 SQLite WAL 存储（[edit_store_sqlite.h](../../lutools/src/domain/store/edit_store_sqlite.h)）**：
  - 内置 `SQLite 3.54.1`，统一管理 `Edits/edits.db`（`schema_version = 2`，含 `edit_records` 与 `edit_snapshots`）与 `Presets/presets.db`（WAL 模式），通过 `sony2fuji_store_migrate_legacy` 支持从旧版 JSON 无损迁移（四端原生壳已全部接入原生 store C ABI，见 [CoreEditStoreBackend.swift](../../Shared/RawLabNative/CoreEditStoreBackend.swift)）。
  - 兼容桥接在单次 `ScopedFileLock`（`.lock`）内校验外部 JSON SHA-256 变更、更新 SQLite WAL + `notify_seq` + `.notify` 标记，并回投兼容 JSON 快照，严格执行「读取-增量合并-保留未知与正交字段」契约。
- **桌面热重载**：Apple 由 [ExternalStoreFileWatcher.swift](../../Shared/RawLabKit/Store/ExternalStoreFileWatcher.swift)、Windows 由 [ExternalStoreWatcher.cs](../../RawLabWindows/Core/Store/ExternalStoreWatcher.cs)、Linux 由 [ExternalStoreWatcher.cpp](../../RawLabLinux/Workspace/ExternalStoreWatcher.cpp) 监听外部变更，与本地异步写盘串行排空或通过递增纪元作废在途旧写盘。
- **MCP 协议与窗口接管（[adapter.py](../../tools/mcp/src/rawlab_mcp/adapter.py) / [server.py](../../tools/mcp/src/rawlab_mcp/server.py)）**：
  - 统一 `protocol_version: 1` envelope（`{protocol_version, command, ok, result, error}`），支持 `sony2fuji --worker` 常驻进程复用解码与 GPU 缓存；默认提供 10 个只读工具，按 `--enable-gui-sync`（+8 工具）和 `--enable-takeover`（+8 工具，经 UDS/Named Pipe JSON-RPC 2.0 `agent-ipc-v1` 接管桌面窗口）按需激活。

## 5. 工程护栏与单一真源生成器

- **6 个 `--check` 生成器**（生成产物禁止手工编辑）：
  - [scripts/catalog/generate.py](../../scripts/catalog/generate.py)
  - [scripts/localization/generate.py](../../scripts/localization/generate.py)
  - [scripts/specs/generate.py](../../scripts/specs/generate.py) 与 [scripts/specs/generate_agent_policy.py](../../scripts/specs/generate_agent_policy.py)
  - [scripts/version/generate.py](../../scripts/version/generate.py)
  - [scripts/luts/generate-cleanroom-kodak-luts.py](../../scripts/luts/generate-cleanroom-kodak-luts.py)
- **结构与治理护栏（`scripts/ci/test_*.py`，共 59 套）**：
  - **`R-ROT-1`**（`test_source_size_ratchet.py`）：单文件 `<= 800` 行、单函数 `<= 150` 行，存量豁免经 `source-size-ratchet.json` 单调收紧。
  - **`R-ROT-2`**（`test_architecture_boundaries.py` + `verify_arch_dag_map.py --strict`）：强制 `lutools/src/` 8 层单向 DAG、`experiments/` 隔离与核心单一数学真源。
  - **`R-ROT-4`**（`test_directory_topology.py`）：冻结顶层/子系统根目录白名单，单目录直属文件上限 `40` 个。
  - **`R-GOV-1`**（`test_contract_monotonicity.py` + [high_risk_paths.py](../../scripts/ci/high_risk_paths.py)）：取代原 `.github/CODEOWNERS`，阻止放宽棘轮水位与契约豁免，触及高风险路径强制独立 / carbon 复核。
  - **`R-PERF-1` / `R-PERF-2`**（`lutools/tests/perf_invariants_tests.cpp`、`scripts/perf/compare_bench.py`）：守卫热路径分配/锁不变量与 A/B 基准回归门禁。
  - **其余核心门禁**：ABI 冻结、单参数通道、`RFB1` TLV 对账、MCP 协议与跨端锁一致性、`test_a6_license_audit.py`、`test_doc_links.py` 与 [apple-shell-manifest.json](../../scripts/ci/apple-shell-manifest.json)（82 条目）。

## 6. 权威文档索引

所有活跃相对链接均受 `scripts/ci/test_doc_links.py` 守卫：

- **治理与流程**：[AGENTS.md](../../AGENTS.md) · [多 PR 集成协作规范](../process/integration-workflow.md) · [统一发版打包指南](../process/release-packaging-guide.md) · [桌面发版补充](../process/desktop-release.md)
- **产品与设计**：[PRODUCT.md](../../PRODUCT.md) · [DESIGN.md](../../DESIGN.md) · [产品路线图](roadmap.md) · [design.json](../../.impeccable/design.json)
- **核心架构与 ADR**：[lutools 8 层 DAG 规格](lutools-8layer-dag.md) · [Owner 架构改造 ADR (2026-11-19)](adr-2026-11-19-owner-transformation.md) · [工作色彩空间 ADR (2026-12-11)](adr-2026-12-11-working-color-space.md) · [DualDn 降噪接入](dualdn-inline-denoise.md) · [RAW AI 降噪路径路由](raw-ai-format-routing.md) · [大师配方规格](master-recipes.md)
- **核心契约（`lutools/docs/`）**：[色彩与渲染契约](../../lutools/docs/color-contract.md) · [HDR 色彩契约](../../lutools/docs/hdr-color-contract.md) · [Edit JSON 与 Agent 接口](../../lutools/docs/edit-json.md) · [相机输入配置](../../lutools/docs/camera-input-profile.md) · [图像处理版本兼容](../../lutools/docs/processing-version.md) · [处理并发与取消契约](../../lutools/docs/processing-concurrency.md) · [X3F 显影契约](../../lutools/docs/x3f-rendering.md)
- **格式与平台参考**：[RAW 格式支持清单](../reference/raw-format-support.md) · [Native DCP Look](../reference/formats/native-dcp-look.md) · [DCP HueSatMap / Metal](../reference/formats/dcp-hsm-metal.md) · [Universal LUT](../reference/formats/universal-lut.md) · [Fujifilm LUT 兼容](../reference/formats/fuji-lut-compatibility.md) · [LUT 色彩契约 v1](../reference/formats/lut-color-contract-v1.md) · [SPP X3F 解码管线](../reference/formats/spp-x3f-decoding-pipeline.md) · [原生镜头校正](../reference/platforms/lens-correction.md) · [RUM 使用统计契约](../reference/rum-analytics.md) · [故障诊断日志契约](../reference/diagnostic-logging.md) · [许可与归属](../reference/licensing.md)
- **无线传图与联机**：[Sony Wi-Fi 传图设计](../design/camera-transfer/sony-wifi-design.md) · [无线联机实拍设计](../design/camera-transfer/wireless-tethering.md) · [Agent IPC v1 契约](../design/agent-ipc-v1.md)
