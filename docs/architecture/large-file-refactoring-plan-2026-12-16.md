# 大文件重构状态与 `R-ROT-1` 棘轮说明

> **当前状态**：`PR-6A` / `PR-6B` / `PR-6C` / `PR-7` 已完成首批高热点与超大单文件拆分，所有存量超标文件受 `R-ROT-1`（[test_source_size_ratchet.py](../../scripts/ci/test_source_size_ratchet.py) + [source-size-ratchet.json](../../scripts/ci/source-size-ratchet.json)）强制单调收敛：**新文件与未豁免文件不得超过 800 行（函数 <= 150 行），已豁免文件只减不增**。

## 1. 优先级划分与治理护栏

- **拆分布局原则**：沿用既有按职责拆分翻译单元或语言扩展（`partial class` / Swift `extension`）的策略，结合 `R-ROT-4`（[test_directory_topology.py](../../scripts/ci/test_directory_topology.py)，单目录 `<= 40` 文件）收敛目录粒度。
- **零行为变更底线**：拆分 PR 不夹带参数或算法微调，触及 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py) 受 `R-GOV-1` 约束（禁止放宽 `source-size-ratchet.json` 水位或跳过 CI 门禁）。

---

## 2. 已完成拆分（2026-12-16 规划落地情况）

| 优先级 | 原热点对象 | 拆分结果与当前主文件（`<= 800` 行，已撤出或显著降低水位） |
| --- | --- | --- |
| P0 | `lutools` Metal 后端 | [metal_photo.mm](../../lutools/src/backends/gpu/metal/metal_photo.mm)（547 行），拆出 `metal_photo_{context,dispatch,passes,resident,spatial,surface}.mm` 与 `metal_photo_internal.h` |
| P0 | `lutools` GLES 后端 | [gles_photo.cpp](../../lutools/src/backends/gpu/gles/gles_photo.cpp)（652 行），拆出 `gles_photo_{context,dispatch,passes,prelook,resident,spatial,surface}.cpp` 与 `gles_photo_internal.h` |
| P0 | `lutools` D3D11 后端 | [d3d11_photo.cpp](../../lutools/src/backends/gpu/d3d11/d3d11_photo.cpp)（650 行），拆出 `d3d11_photo_{banded,context,dispatch,passes,resident,spatial,surface}.cpp` 与 `d3d11_photo_internal.h` |
| P0 | RAW 解码与图像编码 | [raw_processor.cpp](../../lutools/src/codecs/raw/raw_processor.cpp)（690 行），拆出 `raw_processor_{decode,metadata,roi}.cpp`、`raw_processor_internal.h` 与 [image_encoder.cpp](../../lutools/src/codecs/raster/image_encoder.cpp) |
| P0 | 渲染阶段执行器 | [photo_pipeline_stages.cpp](../../lutools/src/pipeline/sdr/photo_pipeline_stages.cpp)（649 行），拆出 `photo_pipeline_{look,post_look}.cpp` 与 `photo_pipeline_stages_internal.h` |
| P0 | Mac 编辑器模型 / 引擎 | [EditorModel.swift](../../RawLabMac/Sources/Editor/Model/EditorModel.swift)（547 行）与 [Engine.swift](../../RawLabMac/Sources/Rendering/Engine.swift)（458 行）按 `EditorModel+*.swift` / `Engine+*.swift` 完成拆分 |
| P0 | iOS 原生桥接处理器 | [Sony2FujiProcessor.swift](../../RawLab/RawLab/Core/RawProcessing/Sony2FujiProcessor.swift)（377 行），按 `Sony2FujiProcessor+*.swift` 完成拆分 |
| P1 | SQLite 持久化总仓 | [edit_store_sqlite.cpp](../../lutools/src/domain/store/edit_store_sqlite.cpp)（724 行），按 `edit_store_{android_props,gui_bridge,legacy_canon,strict_json,sqlite_*}.cpp` 完成拆分 |
| P1 | 跨端 `edits.json` 编解码 | [gui_store.cpp](../../lutools/src/domain/store/gui_store.cpp)（319 行），拆出 `gui_store_{macos,windows,validation}.cpp` |
| P1 | 规范编辑配方核心 | 拆为 `edit_recipe_{json,params_convert,validate}.cpp` 与 `edit_recipe_internal.h` |
| P1 | C FFI 入口（SDR / HDR） | SDR 拆出 `session_registry.cpp` / `capabilities_ffi.cpp` / `session_render_ffi.cpp`；HDR [sony2fuji_hdr.cpp](../../lutools/src/ffi/sony2fuji_hdr.cpp)（753 行）拆出 `sony2fuji_hdr_{export,render}.cpp` |
| P2 | C++ / Swift 调色迁移 | [adjustment_transfer.cpp](../../lutools/src/domain/recipe/adjustment_transfer.cpp)（778 行）拆出 `adjustment_transfer_{apply,payload}.cpp`；Swift 拆出 `Shared/RawLabKit/Transfer/AdjustmentTransfer*.swift` |
| P2 | Windows 持久化层 | [EditPersistence.cs](../../RawLabWindows/Core/EditPersistence.cs)（780 行）拆出 `EditPersistence.NativeStore.cs` 与 `RawLabWindows/Core/Store/*` |
| P2 | iOS 缩放画布 & Android 联机 | [ZoomablePhoto.swift](../../RawLab/RawLab/UI/Preview/ZoomablePhoto.swift)（155 行）、[SonyCameraConnection.kt](../../RawLabAndroid/app/src/main/java/com/rawlab/android/camera/SonyCameraConnection.kt)（506 行）、[CameraImportViewModel.kt](../../RawLabAndroid/app/src/main/java/com/rawlab/android/camera/CameraImportViewModel.kt)（790 行） |

---

## 3. 仍受 `R-ROT-1` 棘轮跟踪的代表文件

以下早期清单热点仍有部分未降至 800 行以下（以及全部受管超标文件完整列表），统一由 [source-size-ratchet.json](../../scripts/ci/source-size-ratchet.json) 实时锁定：

- **Mac 主编辑器视图**：[EditorView.swift](../../RawLabMac/Sources/Editor/View/EditorView.swift)（870 行，建议继续拆出画布、快捷键与工具栏扩展）。
- **iOS 编辑器协调器**：[EditorCoordinator.swift](../../RawLab/RawLab/UI/EditorState/EditorCoordinator.swift)（1,080 行，建议继续拆出预览、预设/XMP 与草稿生命周期扩展）。
- **协议与资源映射表（暂缓拆分）**：
  - [sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h)（冻结 C ABI 总头文件，受 `R-GOV-1` 与 `test_abi_header_freeze.py` 保护）。
  - [photo_metal_shaders.h](../../lutools/src/backends/gpu/metal/photo_metal_shaders.h) / [gles_photo_shader.h](../../lutools/src/backends/gpu/gles/gles_photo_shader.h) / [d3d11_photo_shader.h](../../lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h)（受 `R-GOV-1` 保护的 GPU 着色器文件）。
  - [params_binary_tlv.cpp](../../lutools/src/domain/recipe/params_binary_tlv.cpp) / [ParamsBinaryTlv.cs](../../RawLabWindows/Core/ParamsBinaryTlv.cs) / [RFB1ParamEncoder.swift](../../Shared/RawLabNativeTypes/RFB1ParamEncoder.swift)（跨端 `RFB1` 二进制 TLV 协议表）。
  - [xmp_import.cpp](../../lutools/src/codecs/raster/xmp_import.cpp)、[AppIcons.kt](../../RawLabAndroid/app/src/main/java/com/rawlab/android/ui/AppIcons.kt) 与第三方 vendored crate [process.rs](../../lutools/x3f-bridge/vendor/x3f-sys/src/process.rs)（按 [RAWLAB.md](../../lutools/x3f-bridge/vendor/x3f-sys/RAWLAB.md) 保持上游补丁最小化）。

## 4. 验证入口

- 文件行数与函数行数棘轮：`python3 -m pytest scripts/ci/test_source_size_ratchet.py`
- 目录拓扑与单目录 `<= 40` 文件上限：`python3 -m pytest scripts/ci/test_directory_topology.py`
- 单调性与高风险路径门禁：`python3 -m pytest scripts/ci/test_contract_monotonicity.py`
