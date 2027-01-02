#pragma once

#include <cstdint>

#include "sony2fuji/raw_processor.h"

namespace sony2fuji {

enum class ProcessingVersion {
    Legacy = 1,
    C5V2 = 2,
    BasicV3 = 3,
    // v0.17.0 起发布：v3 基础控件 + 双去马赛克、捕获锐化、场景色域压缩、相机配置文件。
    FrontEndV4 = 4,
    // v4 RAW 前端 + 新基础滑杆（对比度等）。
    BasicV5 = 5
};

inline constexpr int kMaxProcessingVersion = static_cast<int>(ProcessingVersion::BasicV5);

inline bool validProcessingVersion(ProcessingVersion version) {
    return version == ProcessingVersion::Legacy || version == ProcessingVersion::C5V2 ||
        version == ProcessingVersion::BasicV3 || version == ProcessingVersion::FrontEndV4 ||
        version == ProcessingVersion::BasicV5;
}

inline bool validProcessingVersion(int64_t version) {
    return version >= static_cast<int64_t>(ProcessingVersion::Legacy) &&
        version <= static_cast<int64_t>(kMaxProcessingVersion);
}

inline bool usesC5Denoise(ProcessingVersion version) {
    return version == ProcessingVersion::C5V2 || version == ProcessingVersion::BasicV3 ||
        version == ProcessingVersion::FrontEndV4 || version == ProcessingVersion::BasicV5;
}

inline bool usesLegacySonyCrop(ProcessingVersion version) {
    return version == ProcessingVersion::Legacy || version == ProcessingVersion::C5V2;
}

// v4/v5 沿用 v3 的基础控件集合与氛围映射；v5 在具体滑杆数学上另有 usesBasicV5Controls 分流。
inline bool usesBasicV3Controls(ProcessingVersion version) {
    return version == ProcessingVersion::BasicV3 || version == ProcessingVersion::FrontEndV4 ||
        version == ProcessingVersion::BasicV5;
}

// 只有 v5 启用新基础滑杆算法（对比度等）。
inline bool usesBasicV5Controls(ProcessingVersion version) {
    return version == ProcessingVersion::BasicV5;
}

// v4 及以上版本共用 v4 RAW 前端（双去马赛克、捕获锐化、场景色域压缩、相机配置文件）。
inline bool usesFrontEndV4(ProcessingVersion version) {
    return version == ProcessingVersion::FrontEndV4 || version == ProcessingVersion::BasicV5;
}

inline bool usesFrontEndV4(int64_t version) {
    return validProcessingVersion(version) && usesFrontEndV4(static_cast<ProcessingVersion>(version));
}

// v5 应用 DNG 文件自带的亮度校正（GainMap）；v1–v4 保持原样，已编辑的照片不变。
inline bool usesDngGainMap(int64_t version) {
    return version == static_cast<int64_t>(ProcessingVersion::BasicV5);
}

inline bool usesDngGainMap(ProcessingVersion version) {
    return usesDngGainMap(static_cast<int64_t>(version));
}

// v4+ 的“RAW 细节优化”（捕获锐化）：配方根字段 raw_detail，缺省为开，只对 v4/v5 有意义。
inline bool usesCaptureSharpening(ProcessingVersion version) {
    return usesFrontEndV4(version);
}

// ADR-2026-12-11 D-2/D-5：v4+ 在中性显示变换内部启用场景端保色相软压缩。
inline bool usesSceneGamutCompression(ProcessingVersion version) {
    return usesFrontEndV4(version);
}

// 只作用于普通三色 Bayer；非 Bayer 输入由 RAWProcessor 走各传感器路径。
// v4+ 是 AAHD 与 VNG 按噪声逐像素混合（双去马赛克），不是单独的 AAHD。
inline BayerDemosaicMethod bayerDemosaicFor(ProcessingVersion version) {
    if (version == ProcessingVersion::Legacy) return BayerDemosaicMethod::Legacy;
    if (usesFrontEndV4(version)) return BayerDemosaicMethod::DualAAHDVNG;
    return BayerDemosaicMethod::VNG;
}

// 只作用于三色 6x6 X-Trans；v1–v4 保持 LibRaw 原版 Markesteijn 三遍，v5 启用盲估色差预对齐 + FD-LSLC。
inline XTransDemosaicMethod xTransDemosaicFor(int64_t version) {
    return version == static_cast<int64_t>(ProcessingVersion::BasicV5)
        ? XTransDemosaicMethod::AlignedFreqLslc
        : XTransDemosaicMethod::Markesteijn;
}

inline XTransDemosaicMethod xTransDemosaicFor(ProcessingVersion version) {
    return xTransDemosaicFor(static_cast<int64_t>(version));
}

float displayV5RelativeWbKelvinFromSlider(double sliderU) noexcept;
float displayV5RelativeWbTintFromSlider(double tint) noexcept;

} // namespace sony2fuji
