# Processing Version Compatibility Reference

定义 `lutools` SDR 与 RAW 前端中 [`ProcessingVersion`](../include/sony2fuji/processing_version.h) (`v1`–`v4`) 的行为差异、准入条件与跨版本迁移规则。

- 枚举与判定辅助函数：[`lutools/include/sony2fuji/processing_version.h`](../include/sony2fuji/processing_version.h)
- C ABI 与配方映射：[`lutools/include/sony2fuji/ffi/sony2fuji_c.h`](../include/sony2fuji/ffi/sony2fuji_c.h)、[`lutools/docs/edit-json.md`](edit-json.md)
- 色彩与去马赛克契约：[`lutools/docs/color-contract.md`](color-contract.md)

## 1. 版本矩阵

| 版本值 | C++ 枚举 | `processing.family/version/quality` | 去马赛克（三色 Bayer） | 相机传感器裁切 | C5 降噪 | 基础调节语义 | RAW 捕获锐化 (`raw_detail`) | 场景保色相色域软压缩 | 场景线性 DCP (`input_profile`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `1` | `ProcessingVersion::Legacy` | `rawlab/1/standard` | `Legacy` | 沿用历史 Sony 裁切 | 否（VNG 路径仅在 `>= 2` 启用） | Legacy | 否 | 否 | 否 |
| `2` | `ProcessingVersion::C5V2` | `rawlab/2/standard` | `VNG` | 沿用历史 Sony 裁切 | 是 | Legacy | 否 | 否 | 否 |
| `3` | `ProcessingVersion::BasicV3` | `rawlab/3/standard` | `VNG` | 标准边框裁切 | 是 | `BasicV3`（独立线性/场景基础调节、氛围控制） | 否 | 否 | 否 |
| `4` | `ProcessingVersion::FrontEndV4` | `rawlab/4/standard` | [`DualAAHDVNG`](color-contract.md#dual-demosaic-processing-version-4)（AAHD 与 VNG 按噪声逐像素混合） | 标准边框裁切 | 是 | 沿用 `BasicV3` | [`usesCaptureSharpening`](color-contract.md#capture-sharpening-processing-version-4)（RAW 默认开；非 RAW 禁止） | `usesSceneGamutCompression`（中性显示变换前） | 允许（需 `raw` 非 `normal-v1` X3F） |

> 注：非 Bayer 传感器（如 X-Trans、Foveon X3F、四色滤镜或线性 DNG/raster）不经过 Bayer `bayerDemosaicFor()` 分支，由各自原生解码器处理。

## 2. 派生谓词契约（`processing_version.h`）

| 内联函数 | 返回 `true` 的版本 | 契约说明 |
| :--- | :--- | :--- |
| `validProcessingVersion(v)` | `1, 2, 3, 4` | 超出 `[1, 4]` 在参数校验与配方解析阶段直接报错 |
| `usesC5Denoise(v)` | `2, 3, 4` | 启用 C5 EAW 小波降噪路径 |
| `usesLegacySonyCrop(v)` | `1, 2` | 保留历史 Sony active-area 裁切行为 |
| `usesBasicV3Controls(v)` | `3, 4` | 启用 v3 基础滑杆与氛围参数映射 |
| `usesCaptureSharpening(v)` | `4` | RAW 输入默认启用两阶段高光/边缘抑制捕获锐化；可通过 `raw_detail: "off"` 关闭 |
| `usesSceneGamutCompression(v)` | `4` | 在中性显示变换内启用 OkLCh LMSReg 场景端软色域压缩 |

## 3. 版本不可变性与跨版本迁移

1. **历史照片保真**：已保存编辑状态携带的 `processing_version`（`1`/`2`/`3`/`4`）与配方中的 `processing.version` 不可自动静默升级，以保持既有像素回归可重现。
2. **迁移规则**：跨照片粘贴调节与预设应用若源与目标 `processing_version` 不同，由上层协调器按当前目标照片版本或显式用户切换处理（详见 [`Shared/RawLabKit/Transfer/AdjustmentTransfer.swift`](../../Shared/RawLabKit/Transfer/AdjustmentTransfer.swift) 中的 `retainedTargetProcessingVersion`）。
3. **跨输入约束**：
   - `raster` 输入不允许设置 `raw_detail` 或 `edits.input_profile`；`schema_version >= 5` 配方解析时强制校验 `processing.family == "rawlab"` 与 `processing.quality == "standard"`。
   - 详见 [`lutools/docs/hdr-color-contract.md`](hdr-color-contract.md) 中的 `rawlab_hdr` 版本（`1..10`），HDR 版本号与 SDR `ProcessingVersion`（`1..4`）彼此正交。
