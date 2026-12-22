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
inline thread_local bool gViewportFastDemosaicApplied = false;
inline thread_local bool gRawProcessDcrawInterrupted = false;

class ViewportFastDemosaicScope {
    bool prevEnabled_;
    bool prevApplied_;
    bool prevInterrupted_;
public:
    explicit ViewportFastDemosaicScope(bool enabled) noexcept
        : prevEnabled_(gViewportFastDemosaic),
          prevApplied_(gViewportFastDemosaicApplied),
          prevInterrupted_(gRawProcessDcrawInterrupted) {
        gViewportFastDemosaic = enabled;
        gViewportFastDemosaicApplied = false;
        gRawProcessDcrawInterrupted = false;
    }
    ~ViewportFastDemosaicScope() noexcept {
        gViewportFastDemosaic = prevEnabled_;
        gViewportFastDemosaicApplied = prevApplied_;
        gRawProcessDcrawInterrupted = prevInterrupted_;
    }
    bool appliedFastAhd() const noexcept { return gViewportFastDemosaicApplied; }
    bool dcrawWasInterrupted() const noexcept { return gRawProcessDcrawInterrupted; }
    ViewportFastDemosaicScope(const ViewportFastDemosaicScope&) = delete;
    ViewportFastDemosaicScope& operator=(const ViewportFastDemosaicScope&) = delete;
};

inline bool viewportFastDemosaicEnabled() noexcept {
    return gViewportFastDemosaic;
}

inline void markViewportFastDemosaicApplied(bool applied) noexcept {
    gViewportFastDemosaicApplied = applied;
}

class DcrawInterruptionGuard {
    bool completed_ = false;
public:
    DcrawInterruptionGuard() noexcept { gRawProcessDcrawInterrupted = true; }
    void markCompleted() noexcept {
        completed_ = true;
        gRawProcessDcrawInterrupted = false;
    }
    ~DcrawInterruptionGuard() noexcept {
        if (!completed_) gRawProcessDcrawInterrupted = true;
    }
    DcrawInterruptionGuard(const DcrawInterruptionGuard&) = delete;
    DcrawInterruptionGuard& operator=(const DcrawInterruptionGuard&) = delete;
};

}
