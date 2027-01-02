#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>

namespace sony2fuji {

inline constexpr uint32_t kToneCurveMaxPoints = 33u;
inline constexpr int kToneCurveLutSize = 4096;

enum class ToneCurveAlgorithm : uint32_t {
    PerChannel = 0,
    HuePreserving = 1
};

// 返回新建曲线应当使用的算法（唯一总开关，仅可通过编译参数或内部测试作用域覆盖，不读取环境变量）
ToneCurveAlgorithm defaultNewToneCurveAlgorithm() noexcept;

// 仅供内部单元测试在同一测试进程内覆盖总开关的两种状态
class ScopedNewToneCurveAlgorithmForTesting {
public:
    explicit ScopedNewToneCurveAlgorithmForTesting(ToneCurveAlgorithm algorithm) noexcept;
    ~ScopedNewToneCurveAlgorithmForTesting() noexcept;
    ScopedNewToneCurveAlgorithmForTesting(const ScopedNewToneCurveAlgorithmForTesting&) = delete;
    ScopedNewToneCurveAlgorithmForTesting& operator=(const ScopedNewToneCurveAlgorithmForTesting&) = delete;

private:
    int previous_ = -1;
};

enum class ToneCurveMode : uint32_t {
    Legacy = 0,
    Custom = 1
};

struct ToneCurvePoint {
    double x = 0.0;
    double y = 0.0;
};

struct ToneCurveConfig {
    ToneCurveMode mode = ToneCurveMode::Legacy;
    uint32_t count = 0;
    std::array<ToneCurvePoint, kToneCurveMaxPoints> points{};
};

struct ToneCurveParametricConfig {
    float highlights = 0.0f;
    float lights = 0.0f;
    float darks = 0.0f;
    float shadows = 0.0f;
    float splitShadow = 0.25f;
    float splitMidtone = 0.50f;
    float splitHighlight = 0.75f;

    bool valid() const noexcept;
    bool active() const noexcept;
};

// 按单档基准表与三点分式线性变换计算保色相参数曲线的单点精确映射（sRGB 0..1 -> sRGB 0..1）
double evaluateHuePreservingParametric(double x, const ToneCurveParametricConfig& config) noexcept;

enum class ToneCurveEndpoints : uint8_t {
    Pinned = 0,
    FreeY = 1,
    Free = 2
};

bool validToneCurve(
    const ToneCurveConfig& config,
    ToneCurveEndpoints endpoints = ToneCurveEndpoints::Pinned,
    ToneCurveAlgorithm algorithm = ToneCurveAlgorithm::PerChannel
);

struct ToneCurveSegment {
    double x0 = 0, x1 = 1, y0 = 0, y1 = 1, tangent0 = 1, tangent1 = 1;
};

class ToneCurve {
public:
    ToneCurve() = default;
    explicit ToneCurve(
        const ToneCurveConfig& config,
        ToneCurveEndpoints endpoints = ToneCurveEndpoints::Pinned,
        ToneCurveAlgorithm algorithm = ToneCurveAlgorithm::PerChannel
    );
    bool custom() const { return custom_; }
    bool active() const { return active_; }
    bool gpuSupported() const { return gpuSupported_; }
    ToneCurveAlgorithm algorithm() const noexcept { return algorithm_; }
    uint32_t count() const { return count_; }
    const ToneCurveSegment& segment(uint32_t index) const { return segments_[index]; }
    double evaluate(double value) const;

private:
    std::array<ToneCurveSegment, kToneCurveMaxPoints - 1> segments_{};
    uint32_t count_ = 0;
    ToneCurveAlgorithm algorithm_ = ToneCurveAlgorithm::PerChannel;
    bool custom_ = false, active_ = false, gpuSupported_ = true;
};

class ToneCurveParametric {
public:
    using Table = std::array<float, static_cast<size_t>(kToneCurveLutSize) + 1u>;

    ToneCurveParametric() = default;
    explicit ToneCurveParametric(
        const ToneCurveParametricConfig& config,
        ToneCurveAlgorithm algorithm = ToneCurveAlgorithm::PerChannel
    );
    bool active() const noexcept { return active_; }
    ToneCurveAlgorithm algorithm() const noexcept { return algorithm_; }
    const std::array<double, 4>& amplitudes() const noexcept { return amps_; }
    const std::array<double, 3>& splits() const noexcept { return splits_; }
    const Table* prebakedTable() const noexcept { return huePreservingTable_.get(); }
    double evaluate(double value) const noexcept;

private:
    std::array<double, 4> amps_{};
    std::array<double, 3> splits_{0.25, 0.50, 0.75};
    std::shared_ptr<const Table> huePreservingTable_;
    ToneCurveAlgorithm algorithm_ = ToneCurveAlgorithm::PerChannel;
    bool active_ = false;
};

struct ToneCurveLut {
    static constexpr int kTableSize = 4096;

    bool active = false;
    bool useLut = false;
    float x0 = 0.0f;
    float x1 = 1.0f;
    float y0 = 0.0f;
    float y1 = 1.0f;
    float scale = 0.0f;
    const ToneCurve* fallbackCurve = nullptr;
    std::array<float, kTableSize + 1> table{};

    ToneCurveLut() = default;
    explicit ToneCurveLut(const ToneCurve& curve);

    inline float apply(float v) const noexcept {
        if (!active) return v;
        if (!useLut) {
            return static_cast<float>(fallbackCurve->evaluate(static_cast<double>(v)));
        }
        if (v <= x0) return y0;
        if (v >= x1) return y1;
        if (!std::isfinite(v)) return v;
        const float scaled = (v - x0) * scale;
        const int idx = std::clamp(static_cast<int>(scaled), 0, kTableSize - 1);
        const float frac = scaled - static_cast<float>(idx);
        const float lo = table[static_cast<size_t>(idx)];
        const float hi = table[static_cast<size_t>(idx + 1)];
        return lo + (hi - lo) * frac;
    }
};

struct ToneCurveParametricLut {
    static constexpr int kTableSize = 4096;

    bool active = false;
    std::array<float, kTableSize + 1> table{};

    ToneCurveParametricLut() = default;
    explicit ToneCurveParametricLut(const ToneCurveParametric& parametric);

    inline float apply(float v) const noexcept {
        if (!active) return v;
        if (v <= 0.0f) return 0.0f;
        if (v >= 1.0f) return 1.0f;
        if (!std::isfinite(v)) return v;
        const float scaled = v * static_cast<float>(kTableSize);
        const int idx = std::clamp(static_cast<int>(scaled), 0, kTableSize - 1);
        const float frac = scaled - static_cast<float>(idx);
        const float lo = table[static_cast<size_t>(idx)];
        const float hi = table[static_cast<size_t>(idx + 1)];
        return lo + (hi - lo) * frac;
    }
};

}
