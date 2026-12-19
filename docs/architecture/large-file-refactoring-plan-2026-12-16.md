# 大文件重构跟踪清单（2026-12-16）

> **统计基线**：2026-12-16 `HEAD`，仅统计第一方源码（排除 `third_party/`、`vendor/`、测试目录与生成文件）。
> **排序依据**：`行数 × 近 30 天变更频次（热点） × 编译/协作收益`。

## 优先级划分原则

- **P0（高频热点大文件，收益最高）**：近 30 天改动 30+ 次且体量庞大，拆分后对 C++ 增量编译、防多人/多 Agent 合并冲突与阅读上下文降噪收益最显著。
- **P1（超大体量、内部边界现成）**：单文件 2,100~6,300 行，文件内部已有清晰分区注释，可低风险平切。
- **P2（中频次 / 跨端文件，随迭代顺手拆）**：体量 1,800~2,800 行，建议在下次功能迭代触及该文件时顺手拆分，不单开纯搬家大 PR。
- **暂缓 / 不建议拆**：第三方 vendored 依赖、冻结 C ABI 头文件、受保护 GPU shader 头文件、纯数据声明表或极低变更频次的稳定代码。

---

## P0：高频热点大文件

### 1. GPU 后端宿主代码（三端对称，30 天合计 132 次提交）

> 注意：拆分宿主 `.mm` / `.cpp` 时**不要改动受 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py) 保护的 `*shader*.h`**，避免触发额外 shader 审查与跨端着色器回归范围。

- [ ] **`lutools` Metal 后端** — [metal_photo.mm](../../lutools/src/backends/gpu/metal/metal_photo.mm)（4,764 行｜30d: 54 次｜6m: 69 次）
  - **建议拆分**：
    - `metal_photo_params.h`：GPU Uniform/参数结构体与常量（`PhotoParams`、`BasicFieldGenGpuParams`、`OutputPostGpuParams`、`ChromaGpuParams` 等）
    - `metal_photo_cache.mm`：LUT / DCP / 源纹理与工作区缓存（`CachedLUT`、`DcpCacheState`）
    - `metal_photo_passes.mm`：几何画布 `MetalGeomCanvas` 与各阶段 Pass 调度
    - `metal_photo.mm`：`MetalPhotoRenderer` 公开外观（`renderWithOutcome` / `renderToSurface` / 生命周期与诊断）
  - **最小验证**：`ctest --test-dir lutools/build-macos --output-on-failure -R "metal|gpu|photo"` + `bash RawLabMac/build.sh`
- [ ] **`lutools` GLES 后端** — [gles_photo.cpp](../../lutools/src/backends/gpu/gles/gles_photo.cpp)（4,194 行｜30d: 37 次｜6m: 54 次）
  - **建议拆分**：与 Metal 保持对称结构（UBO / `ScopedGlTexture` RAII、`GlesGeomCanvas` 与 Pass 调度、program binary 缓存与 `GlesPhotoRenderer` 公开外观）。
  - **最小验证**：`ctest --test-dir lutools/build-macos --output-on-failure -R "gles|gpu"` + `RawLabAndroid/` Gradle 编译
- [ ] **`lutools` D3D11 后端** — [d3d11_photo.cpp](../../lutools/src/backends/gpu/d3d11/d3d11_photo.cpp)（3,679 行｜30d: 41 次｜6m: 61 次）
  - **建议拆分**：与 Metal/GLES 对称拆为常量缓冲/资源池、`D3DGeomCanvas` 与 Pass 调度、`D3D11PhotoRenderer` 公开入口。
  - **最小验证**：`RawLabWindows/` 构建与 GPU 回归测试

### 2. `lutools` 核心解包与渲染管线

- [ ] **RAW 解码与图像编码** — [raw_processor.cpp](../../lutools/src/codecs/raw/raw_processor.cpp)（2,996 行｜30d: 34 次｜6m: 80 次）
  - **建议拆分**：
    - 优先将末尾完全独立的 `ImageEncoder`（`L2585-L2996`）拆为 `image_encoder.cpp`；
    - 再将 `RAWProcessor::Impl`（`L500-L2275`）按 WB/EXIF/头尺寸探测、预览曝光估算、LibRaw 解包与锐化/去马赛克拆为子翻译单元。
  - **最小验证**：`ctest --test-dir lutools/build-macos --output-on-failure -R "raw|x3f|demosaic"`
- [x] **渲染阶段执行器** — [photo_pipeline_stages.cpp](../../lutools/src/pipeline/sdr/photo_pipeline_stages.cpp) / [photo_pipeline_look.cpp](../../lutools/src/pipeline/sdr/photo_pipeline_look.cpp) / [photo_pipeline_post_look.cpp](../../lutools/src/pipeline/sdr/photo_pipeline_post_look.cpp)（原 `photo_pipeline_stages.cpp` 2,134 行｜30d: 30 次｜6m: 30 次）
  - **建议拆分**：拆出 `PreparedPhotoLook`（LUT/DCP/色域与显示编码）、`PreparedPostLook`（后处理/胶片光学/颗粒）与主分块执行调度。
  - **最小验证**：`ctest --test-dir lutools/build-macos --output-on-failure -R "photo|color|pipeline"`

### 3. Mac / iOS 高频核心状态与桥接层

> 注意：新增 Swift 源文件时需同步检查 [test_mac_native_sources.py](../../scripts/ci/test_mac_native_sources.py)、`RawLab/RawLab.xcodeproj` 文件引用与 [apple-shell-manifest.json](../../scripts/ci/apple-shell-manifest.json)。

- [ ] **Mac 编辑器状态模型** — [EditorModel.swift](../../RawLabMac/Sources/Editor/Model/EditorModel.swift)（1,997 行｜30d: **64 次**｜6m: 111 次）
  - **建议拆分**：沿用目录内已有的 `EditorModel+*.swift` 扩展风格，拆出 `ExportState.swift`、`EditorModel+InputProfile.swift`、`EditorModel+AIDenoise.swift`、`EditorModel+CacheAndGPU.swift`。
  - **最小验证**：`bash RawLabMac/build.sh` + 受影响的 `RawLabMac/tests/*.sh`
- [ ] **Mac 渲染引擎桥接** — [Engine.swift](../../RawLabMac/Sources/Rendering/Engine.swift)（2,094 行｜30d: 49 次｜6m: 89 次）
  - **建议拆分**：拆出 `Engine+Session.swift`（会话生命周期与处理配置）、`Engine+RenderPlan.swift`（渲染计划与预览统计）、`Engine+Probes.swift`（自动曝光/Stage4/头尺寸探测/X3F/HDR 判定）、`AIPreparation.swift`。
  - **最小验证**：`bash RawLabMac/build.sh` + `RawLabMac/tests/x3f-workflow.sh` / `RawLabMac/tests/batch-export.sh`
- [ ] **Mac 主编辑器视图** — [EditorView.swift](../../RawLabMac/Sources/Editor/View/EditorView.swift)（2,212 行｜30d: 46 次｜6m: 81 次）
  - **建议拆分**：拆出 `EditorView+Canvas.swift`（图像面板/对照视图/局部蒙版叠加）、`EditorView+Shortcuts.swift`（键盘快捷键与裁剪/蒙版切换）、`EditorView+Toolbar.swift`（重置/文件打开与面板触发）。
  - **最小验证**：`bash RawLabMac/build.sh`
- [ ] **iOS 编辑器协调器** — [EditorCoordinator.swift](../../RawLab/RawLab/UI/EditorState/EditorCoordinator.swift)（2,527 行｜30d: 35 次｜6m: 35 次）
  - **建议拆分**：拆出 `EditorCoordinator+Preview.swift`、`EditorCoordinator+PresetsAndXMP.swift`、`EditorCoordinator+DraftLifecycle.swift`、`EditorCoordinator+LookLibrary.swift`。
  - **最小验证**：`RawLab/RawLab.xcodeproj` 构建 + 相关 `RawLab/tests/*.sh`
- [ ] **iOS 原生桥接处理器** — [Sony2FujiProcessor.swift](../../RawLab/RawLab/Core/RawProcessing/Sony2FujiProcessor.swift)（2,022 行｜30d: 31 次｜6m: 74 次）
  - **建议拆分**：拆出会话池管理（`withRawSession`）、HDR/DNG 导出、ROI/Surface 预览输出、WB/版本迁移与直方图统计。
  - **最小验证**：`RawLab/RawLab.xcodeproj` 构建 + 相关 `RawLab/tests/*.sh`

---

## P1：超大体量、内部边界现成

- [x] **SQLite 持久化总仓（全库自有最大单文件）** — [edit_store_sqlite.cpp](../../lutools/src/domain/store/edit_store_sqlite.cpp)（**6,290 行**｜30d: 16 次｜6m: 16 次）
  - **建议拆分**：文件内已有 6 个清晰段落注释，可直接平切为独立编译单元：
    1. `edit_store_android_props.cpp`（`L34-L424`，Base64URL & ISO-8859-1 Java `.properties`）
    2. `edit_store_sqlite_raii.h/.cpp`（`L425-L657`，`SqliteStmt` 与 SQLite 辅助）
    3. `edit_store_legacy_canon.cpp`（`L658-L2144`，4 种旧编辑格式规范化）
    4. `edit_store_strict_json.cpp`（`L2145-L3528`，Strict JSON 扫描与校验）
    5. `edit_store_sqlite.cpp`（`L3529-L5809`，`EditStoreSqlite` 核心打开/损坏恢复/CRUD/快照）
    6. `edit_store_gui_bridge.cpp`（`L5810-L6290`，`gui_store` 桥接辅助）
  - **最小验证**：`ctest --test-dir lutools/build-macos --output-on-failure -R "edit_store|gui_store|canonical"`
- [x] **跨端 `edits.json` 编解码** — [gui_store.cpp](../../lutools/src/domain/store/gui_store.cpp)（2,336 行｜30d: 23 次｜6m: 23 次）
  - **建议拆分**：按已有三段注释拆分为共享输入校验（`L53-L1178`）、macOS Codec（`L1179-L1638`）、Windows Codec（`L1639-L2336`）。
  - **最小验证**：`ctest --test-dir lutools/build-macos --output-on-failure -R "gui_store|edit_store"` + `python3 -m pytest scripts/ci/test_edit_records.py`
- [x] **规范编辑配方与校验核心** — [edit_recipe_json.cpp](../../lutools/src/domain/recipe/edit_recipe_json.cpp) / [edit_recipe_params_convert.cpp](../../lutools/src/domain/recipe/edit_recipe_params_convert.cpp) / [edit_recipe_validate.cpp](../../lutools/src/domain/recipe/edit_recipe_validate.cpp)（原 `edit_recipe_core.cpp` 2,330 行｜30d: 25 次｜6m: 25 次）
  - **建议拆分**：拆出 JSON 解析/序列化、SDR/HDR `RenderParams` 转换、`validateSdr` / `validateHdr` 校验逻辑。
  - **最小验证**：`ctest --test-dir lutools/build-macos --output-on-failure -R "edit_recipe|canonical"` + `python3 -m pytest scripts/ci/test_adjustment_fields_spec.py`
- [ ] **C FFI 入口（SDR & HDR）** — [session_registry.cpp](../../lutools/src/ffi/session_registry.cpp) / [capabilities_ffi.cpp](../../lutools/src/ffi/capabilities_ffi.cpp) / [session_render_ffi.cpp](../../lutools/src/ffi/session_render_ffi.cpp)（已拆，原 `sony2fuji_c.cpp` 2,119 行｜30d: 28 次｜6m: 123 次）与 [sony2fuji_hdr.cpp](../../lutools/src/ffi/sony2fuji_hdr.cpp)（2,195 行｜30d: 19 次｜6m: 36 次）
  - **建议拆分**：`sony2fuji_c.cpp` 拆出 `SessionRegistry`/租约锁、能力探测与元数据 FFI、会话渲染/参数 FFI；`sony2fuji_hdr.cpp` 拆出流式取消/解码与导出 FFI。**保持公开头文件 [sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h) 导出签名与 ABI 不变**。
  - **最小验证**：`python3 -m pytest scripts/ci/test_abi_header_freeze.py scripts/ci/test_abi_layout.py` + `ctest --test-dir lutools/build-macos --output-on-failure`

---

## P2：中频次 / 跨端文件（随迭代顺手拆）

- [ ] **C++ 调色参数迁移引擎** — [adjustment_transfer.cpp](../../lutools/src/domain/recipe/adjustment_transfer.cpp)（2,866 行｜30d: 13 次）
  - **建议拆分**：按已有段落拆为 SDR 解析、Refinement（`L1470`）、HDR Transfer（`L1755`）、Prepare & Capture（`L1970`）与 Summary（`L2650`）。
- [x] **Shared Swift 调色迁移** — [AdjustmentTransferModels.swift](../../Shared/RawLabKit/Transfer/AdjustmentTransferModels.swift) / [AdjustmentTransferValue.swift](../../Shared/RawLabKit/Transfer/AdjustmentTransferValue.swift) / [AdjustmentTransferPayload.swift](../../Shared/RawLabKit/Transfer/AdjustmentTransferPayload.swift) / [AdjustmentTransfer.swift](../../Shared/RawLabKit/Transfer/AdjustmentTransfer.swift) / [AdjustmentTransferPlatform.swift](../../Shared/RawLabKit/Transfer/AdjustmentTransferPlatform.swift)（原 `AdjustmentTransfer.swift` 1,840 行｜30d: 30 次）
  - **建议拆分**：按错误与字段模型、JSON 编解码、平台能力适配、`IOSAdjustmentTransfer` 入口拆分。
  - **最小验证**：`swift test --filter AdjustmentTransfer`
- [ ] **Windows 持久化层** — [EditPersistence.cs](../../RawLabWindows/Core/EditPersistence.cs)（2,057 行｜30d: 26 次）
  - **建议拆分**：使用 C# `partial class` 按模型、命名快照与原生 Store 封装拆分。
- [ ] **iOS 缩放画布** — [ZoomablePhoto.swift](../../RawLab/RawLab/UI/Preview/ZoomablePhoto.swift)（2,202 行｜30d: 14 次）
  - **建议拆分**：拆出手势坐标变换、局部蒙版绘制与预览宿主视图。
- [ ] **Android 联机导入** — [SonyCameraConnection.kt](../../RawLabAndroid/app/src/main/java/com/rawlab/android/camera/SonyCameraConnection.kt)（1,995 行｜30d: 10 次）与 [CameraImportViewModel.kt](../../RawLabAndroid/app/src/main/java/com/rawlab/android/camera/CameraImportViewModel.kt)（1,808 行｜30d: 13 次）
  - **建议拆分**：拆出连接状态机、协议收发与传输任务调度。

---

## 明确暂缓 / 不建议拆的大文件

| 文件 | 行数 | 30d 提交 | 暂缓原因 |
| --- | ---: | ---: | --- |
| [process.rs](../../lutools/x3f-bridge/vendor/x3f-sys/src/process.rs) 及 `vendor/x3f-sys/` 下其余文件 | 8,730 | — | 第三方 vendored crate，对比上游 `x3fuse-core@00f9ef2` 本地仅 `+73 / -25` 行补丁；拆分会破坏上游升级且无编译/运行期收益。新增逻辑应继续按 [RAWLAB.md](../../lutools/x3f-bridge/vendor/x3f-sys/RAWLAB.md) 独立建新文件。 |
| [sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h) | 3,077 | — | 冻结 C ABI 总头文件，受 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py)（`R-GOV-1`）与 `test_abi_header_freeze.py` 强约束，拆分收益低、风险高。 |
| [gles_photo_shader.h](../../lutools/src/backends/gpu/gles/gles_photo_shader.h) / [photo_metal_shaders.h](../../lutools/src/backends/gpu/metal/photo_metal_shaders.h) / [d3d11_photo_shader.h](../../lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h) | 2,425~2,794 | 13~24 | 属于 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py)（`R-GOV-1`）保护的 GPU shader 路径，仅在确需跨后端共享 shader 片段时单独规划。 |
| [AppIcons.kt](../../RawLabAndroid/app/src/main/java/com/rawlab/android/ui/AppIcons.kt) | 2,602 | 5 | 纯矢量图标数据声明表，无业务逻辑耦合。 |
| [xmp_import.cpp](../../lutools/src/codecs/raster/xmp_import.cpp) | 2,466 | 2 | 几乎不变动的解析映射代码，ROI 极低。 |
| [params_binary_tlv.cpp](../../lutools/src/domain/recipe/params_binary_tlv.cpp) / [ParamsBinaryTlv.cs](../../RawLabWindows/Core/ParamsBinaryTlv.cs) / [RFB1ParamEncoder.swift](../../Shared/RawLabNativeTypes/RFB1ParamEncoder.swift) | 1,770~2,185 | 9~12 | 跨端二进制 TLV 协议映射表，变更低频且需严格同步三端契约。 |

---

## 推荐执行节奏与 PR 纪律

1. **第一批试水（低风险、边界现成）**：先拆 [edit_store_sqlite.cpp](../../lutools/src/domain/store/edit_store_sqlite.cpp) 与 [raw_processor.cpp](../../lutools/src/codecs/raw/raw_processor.cpp) 中的 `ImageEncoder`，验证 `CMakeLists.txt` 及各端工程同步无摩擦。
2. **第二批高热点（客户端 Swift）**：按平台并行拆 `EditorModel.swift` / `Engine.swift` / `EditorView.swift`（Mac）与 `EditorCoordinator.swift` / `Sony2FujiProcessor.swift`（iOS），同模块内拆 extension 零 ABI 风险且立竿见影降冲突。
3. **第三批 GPU 宿主**：按统一结构模板依次拆 `metal_photo.mm` → `gles_photo.cpp` → `d3d11_photo.cpp`，每端独立 PR 验收，保持三端命名和职责一一对应。

### PR 纪律与验收底线

- **纯搬移、零行为变更**：拆分 PR 不夹带功能改动或参数微调，便于 diff 审查与问题定位。
- **不放宽治理门禁**：不修改 `scripts/ci/` 断言，新增源文件后跑齐受影响的平台清单与 CI 契约测试（`python3 -m pytest scripts/ci/test_doc_links.py scripts/ci/test_repo_paths.py scripts/ci/test_repo_governance_hygiene.py` 等）。
- **实时进度归口**：具体任务认领、PR 链接与验收证据按 [AGENTS.md](../../AGENTS.md) 约定在 GitHub Issues / Projects 中跟踪，本文档仅维护重构范围、边界与基线。
