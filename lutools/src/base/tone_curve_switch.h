#pragma once

#include <atomic>
#include <cstdint>

#ifndef SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING
#define SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING 0
#endif

namespace sony2fuji {

enum class ToneCurveAlgorithm : uint32_t {
    PerChannel = 0,
    HuePreserving = 1
};

namespace tone_curve_switch_detail {

inline std::atomic<int>& newToneCurveAlgorithmOverrideSlot() noexcept {
    static std::atomic<int> slot{-1};
    return slot;
}

constexpr ToneCurveAlgorithm compiledDefaultNewToneCurveAlgorithm() noexcept {
#if SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING
    return ToneCurveAlgorithm::HuePreserving;
#else
    return ToneCurveAlgorithm::PerChannel;
#endif
}

} // namespace tone_curve_switch_detail

// 返回新建曲线应当使用的算法（唯一总开关，仅可通过编译参数或内部测试作用域覆盖，不读取环境变量）
inline ToneCurveAlgorithm defaultNewToneCurveAlgorithm() noexcept {
    const int ov = tone_curve_switch_detail::newToneCurveAlgorithmOverrideSlot().load(std::memory_order_relaxed);
    if (ov == static_cast<int>(ToneCurveAlgorithm::PerChannel)) {
        return ToneCurveAlgorithm::PerChannel;
    }
    if (ov == static_cast<int>(ToneCurveAlgorithm::HuePreserving)) {
        return ToneCurveAlgorithm::HuePreserving;
    }
    return tone_curve_switch_detail::compiledDefaultNewToneCurveAlgorithm();
}

// 仅供内部单元测试在同一测试进程内覆盖总开关的两种状态
class ScopedNewToneCurveAlgorithmForTesting {
public:
    explicit ScopedNewToneCurveAlgorithmForTesting(ToneCurveAlgorithm algorithm) noexcept
        : previous_(tone_curve_switch_detail::newToneCurveAlgorithmOverrideSlot().exchange(
              static_cast<int>(algorithm),
              std::memory_order_relaxed)) {}

    ~ScopedNewToneCurveAlgorithmForTesting() noexcept {
        tone_curve_switch_detail::newToneCurveAlgorithmOverrideSlot().store(
            previous_,
            std::memory_order_relaxed);
    }

    ScopedNewToneCurveAlgorithmForTesting(const ScopedNewToneCurveAlgorithmForTesting&) = delete;
    ScopedNewToneCurveAlgorithmForTesting& operator=(const ScopedNewToneCurveAlgorithmForTesting&) = delete;

private:
    int previous_ = -1;
};

} // namespace sony2fuji
