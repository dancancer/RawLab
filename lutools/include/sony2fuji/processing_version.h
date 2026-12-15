#pragma once

#include "sony2fuji/raw_processor.h"

namespace sony2fuji {

enum class ProcessingVersion {
    Legacy = 1,
    C5V2 = 2,
    BasicV3 = 3,
    // 未发布：客户端切换前高光处理还会改变，像素不是兼容基准。
    FrontEndV4 = 4
};

inline bool validProcessingVersion(ProcessingVersion version) {
    return version == ProcessingVersion::Legacy || version == ProcessingVersion::C5V2 ||
        version == ProcessingVersion::BasicV3 || version == ProcessingVersion::FrontEndV4;
}

inline bool usesC5Denoise(ProcessingVersion version) {
    return version == ProcessingVersion::C5V2 || version == ProcessingVersion::BasicV3 ||
        version == ProcessingVersion::FrontEndV4;
}

inline bool usesLegacySonyCrop(ProcessingVersion version) {
    return version == ProcessingVersion::Legacy || version == ProcessingVersion::C5V2;
}

// v4 只换 RAW 前端，基础调节、氛围和迁移语义沿用 v3。
inline bool usesBasicV3Controls(ProcessingVersion version) {
    return version == ProcessingVersion::BasicV3 || version == ProcessingVersion::FrontEndV4;
}

// v4 的“RAW 细节优化”（捕获锐化）：配方根字段 raw_detail，缺省为开，只对 v4 有意义。
inline bool usesCaptureSharpening(ProcessingVersion version) {
    return version == ProcessingVersion::FrontEndV4;
}

// ADR-2026-12-11 D-2/D-5：v4 在中性显示变换内部启用场景端保色相软压缩。
inline bool usesSceneGamutCompression(ProcessingVersion version) {
    return version == ProcessingVersion::FrontEndV4;
}

// 只作用于普通三色 Bayer；非 Bayer 输入由 RAWProcessor 固定走 LibRaw 原路径。
// v4 是 AAHD 与 VNG 按噪声逐像素混合（双去马赛克），不是单独的 AAHD。
inline BayerDemosaicMethod bayerDemosaicFor(ProcessingVersion version) {
    if (version == ProcessingVersion::Legacy) return BayerDemosaicMethod::Legacy;
    if (version == ProcessingVersion::FrontEndV4) return BayerDemosaicMethod::DualAAHDVNG;
    return BayerDemosaicMethod::VNG;
}

} // namespace sony2fuji
