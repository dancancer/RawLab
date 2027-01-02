# Processing Version Compatibility Reference

定义 `lutools` SDR 与 RAW 前端中 [`ProcessingVersion`](../include/sony2fuji/processing_version.h) (`v1`–`v5`) 的行为差异、准入条件与跨版本迁移规则。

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
| `5` | `ProcessingVersion::BasicV5` | `rawlab/5/standard` | [`DualAAHDVNG`](color-contract.md#dual-demosaic-processing-version-4)（沿用 v4 双去马赛克） | 标准边框裁切 | 是 | `BasicV5`（沿用 v3 控件集与氛围映射；新基础滑杆由 `usesBasicV5Controls` 分流） | [`usesCaptureSharpening`](color-contract.md#capture-sharpening-processing-version-4)（RAW 默认开；非 RAW 禁止） | `usesSceneGamutCompression`（中性显示变换前） | 允许（需 `raw` 非 `normal-v1` X3F） |

版本 5 与版本 4 有三处不同：新基础滑杆、应用 DNG 文件自带的亮度校正（`GainMap`，见 [`color-contract.md`](color-contract.md#dng-brightness-correction-processing-version-5)），以及富士 `6×6` X-Trans 传感器的盲估五阶径向色差预对齐 + `FD-LSLC` 去马赛克（`xTransDemosaicFor`，见 [`color-contract.md`](color-contract.md#fuji-x-trans-ca-aligned-demosaic-processing-version-5)）。版本 1–4 不读取 DNG 亮度校正且富士 X-Trans 保持原版三遍 Markesteijn，已编辑的照片逐像素不变；不含 `GainMap` 的非 X-Trans 文件在版本 5 下的 RAW 解码结果与版本 4 相同。

> 注：非三色 Bayer 传感器不经过 `bayerDemosaicFor()` 分支——三色 `6×6` 富士 X-Trans 由 `xTransDemosaicFor()` 分流（`v1`–`v4` 走 LibRaw 三遍 Markesteijn，`v5` 走 `AlignedFreqLslc`），Foveon X3F、四色滤镜及线性 DNG/raster 由各自原生解码器处理。

## 2. 派生谓词契约（`processing_version.h`）

| 内联函数 | 返回 `true` 的版本 | 契约说明 |
| :--- | :--- | :--- |
| `validProcessingVersion(v)` | `1, 2, 3, 4, 5` | 超出 `[1, 5]` 在参数校验与配方解析阶段直接报错 |
| `usesC5Denoise(v)` | `2, 3, 4, 5` | 启用 C5 EAW 小波降噪路径 |
| `usesLegacySonyCrop(v)` | `1, 2` | 保留历史 Sony active-area 裁切行为 |
| `usesBasicV3Controls(v)` | `3, 4, 5` | 启用 v3 基础控件集合与氛围参数映射 |
| `usesBasicV5Controls(v)` | `5` | 启用 v5 新基础滑杆算法（对比度等） |
| `usesDngGainMap(v)` | `5` | 应用 DNG 文件自带的亮度校正，SDR、相机 HDR、预览与导出一致 |
| `usesFrontEndV4(v)` | `4, 5` | 启用 v4 RAW 前端（双去马赛克、捕获锐化、场景色域压缩、相机配置文件） |
| `usesCaptureSharpening(v)` | `4, 5` | RAW 输入默认启用两阶段高光/边缘抑制捕获锐化；可通过 `raw_detail: "off"` 关闭 |
| `usesSceneGamutCompression(v)` | `4, 5` | 在中性显示变换内启用 OkLCh LMSReg 场景端软色域压缩 |
| `bayerDemosaicFor(v)` | `1`→`Legacy`, `2..3`→`VNG`, `4..5`→`DualAAHDVNG` | 仅作用于普通三色 Bayer 传感器的去马赛克选择 |
| `xTransDemosaicFor(v)` | `1..4`→`Markesteijn`, `5`→`AlignedFreqLslc` | 仅作用于三色 `6×6` 富士 X-Trans：版本 1–4 保持三遍 Markesteijn，版本 5 启用盲估色差预对齐 + `FD-LSLC` |

## 3. 版本不可变性与跨版本迁移

新照片默认值：各客户端对没有编辑记录的照片使用版本 5；`--auto-adjust`、不带配方的 `--analyze`、没有写明版本的 `--sync-photo-edit`（含编辑前的自动快照）和 `--save-preset` 起点与之相同（普通 RAW 带默认彩色降噪，JPG/TIFF 和 X3F 不带）。已有记录按记录里的版本，没写版本号的旧记录不使用这个默认值。

1. **历史照片保真**：已保存编辑状态携带的 `processing_version`（`1`/`2`/`3`/`4`/`5`）与配方中的 `processing.version` 不可自动静默升级，以保持既有像素回归可重现。
2. **迁移规则**：跨照片粘贴调节与预设应用若源与目标 `processing_version` 不同，由上层协调器按当前目标照片版本或显式用户切换处理（详见 [`Shared/RawLabKit/Transfer/AdjustmentTransfer.swift`](../../Shared/RawLabKit/Transfer/AdjustmentTransfer.swift) 中的 `retainedTargetProcessingVersion`）。
3. **跨输入约束**：
   - `raster` 输入不允许设置 `raw_detail` 或 `edits.input_profile`；`schema_version >= 5` 配方解析时强制校验 `processing.family == "rawlab"` 与 `processing.quality == "standard"`。
   - 详见 [`lutools/docs/hdr-color-contract.md`](hdr-color-contract.md) 中的 `rawlab_hdr` 版本（`1..10`），HDR 版本号与 SDR `ProcessingVersion`（`1..5`）彼此正交。
