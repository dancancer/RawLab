#pragma once

#include "sony2fuji/raw_processor.h"

namespace sony2fuji::detail {

inline int libRawBayerQuality(bool bayerSource, bool fujiSuperCcd, BayerDemosaicMethod method) {
    if (!bayerSource) return -1;
    switch (method) {
        case BayerDemosaicMethod::VNG: return 1;
        case BayerDemosaicMethod::DHT: return 11;
        case BayerDemosaicMethod::AAHD:
        case BayerDemosaicMethod::DualAAHDVNG: return fujiSuperCcd ? 1 : 12;
        case BayerDemosaicMethod::Legacy: break;
    }
    return -1;
}

inline bool captureSharpeningSource(bool bayerSource, bool xTrans, bool fujiSuperCcd) {
    return (bayerSource || xTrans) && !fujiSuperCcd;
}

inline thread_local bool gViewportFastDemosaic = false;

class ViewportFastDemosaicScope {
    bool previous_;
public:
    explicit ViewportFastDemosaicScope(bool enabled) noexcept
        : previous_(gViewportFastDemosaic) {
        gViewportFastDemosaic = enabled;
    }
    ~ViewportFastDemosaicScope() noexcept {
        gViewportFastDemosaic = previous_;
    }
    ViewportFastDemosaicScope(const ViewportFastDemosaicScope&) = delete;
    ViewportFastDemosaicScope& operator=(const ViewportFastDemosaicScope&) = delete;
};

inline bool viewportFastDemosaicEnabled() noexcept {
    return gViewportFastDemosaic;
}

}
