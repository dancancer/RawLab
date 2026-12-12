#pragma once

#include "sony2fuji/raw_processor.h"

namespace sony2fuji::detail {

// 普通三色 Bayer 的 LibRaw user_qual；-1 交回 LibRaw 自选，
// X-Trans、四色、LinearRaw 和 Foveon 只走这条路径。
// Fuji SuperCCD（fuji_width）的传感器斜 45° 排列，LibRaw 自己的默认刻意避开 AHD 一族；
// 我们没有 SuperCCD 样张验证 AAHD，所以 v4 在这类传感器上仍用 VNG，与 v3 相同。
inline int libRawBayerQuality(bool bayerSource, bool fujiSuperCcd, BayerDemosaicMethod method) {
    if (!bayerSource) return -1;
    switch (method) {
        case BayerDemosaicMethod::VNG: return 1;
        case BayerDemosaicMethod::DHT: return 11;
        // 双去马赛克在 LibRaw 的 Bayer 插值回调里跑 VNG 与 AAHD，对 LibRaw 仍是 user_qual 12。
        case BayerDemosaicMethod::AAHD:
        case BayerDemosaicMethod::DualAAHDVNG: return fujiSuperCcd ? 1 : 12;
        case BayerDemosaicMethod::Legacy: break;
    }
    return -1;
}

// v4 捕获锐化的适用传感器（D-W2-5）：普通三色 Bayer 与 X-Trans。SuperCCD 的斜 45° 排列、四色 CFA、
// LinearRaw、Foveon/X3F 都不在范围内（bayerSource 已排除四色与 Foveon，xTrans 只认三色 filters == 9）。
inline bool captureSharpeningSource(bool bayerSource, bool xTrans, bool fujiSuperCcd) {
    return (bayerSource || xTrans) && !fujiSuperCcd;
}

} // namespace sony2fuji::detail
