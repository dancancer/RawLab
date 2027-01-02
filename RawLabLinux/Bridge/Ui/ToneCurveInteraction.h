#pragma once

#include "../CurveColorTypes.h"

#include <QString>

#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace rawlab {

// 顶部五个曲线切页图标（0 参数曲线，1 白色点曲线，2 红，3 绿，4 蓝）。
enum class ToneCurveTab : int {
    Parametric = 0,
    PointRgb = 1,
    Red = 2,
    Green = 3,
    Blue = 4
};

// 白色点曲线预设（对齐 Lightroom 的线性 / 中对比度 / 强对比度 / 自定义）。
enum class ToneCurvePointPreset : int {
    Linear = 0,
    MediumContrast = 1,
    StrongContrast = 2,
    Custom = 3
};

// 参数曲线四段与三个底边分割三角。
enum class ToneCurveParametricBand : int {
    Shadows = 0,
    Darks = 1,
    Lights = 2,
    Highlights = 3
};

enum class ToneCurveParametricSplit : int {
    Shadow = 0,
    Midtone = 1,
    Highlight = 2
};

ToneCurveChannel tabToChannel(ToneCurveTab tab) noexcept;
bool isParametricTab(ToneCurveTab tab) noexcept;
ToneCurveTab preferredInitialToneCurveTab(const ToneCurveState& curve, double legacyPercent) noexcept;

ToneCurveShape toneCurvePresetShape(ToneCurvePointPreset preset);
ToneCurvePointPreset detectToneCurvePointPreset(const ToneCurveShape& shape, double legacyPercent = 0.0) noexcept;

// 旧 S 曲线（百分比 -100..+100）的 5 点换算与 SDR 四段折线求值。
ToneCurveShape toneCurveFromLegacySCurve(double percent, bool isHdr = false);
double evaluateSdrLegacySCurve(double x, double percent) noexcept;

// 统一走 sony2fuji_sample_tone_curve_v2 采样显示折线与单条点曲线纵坐标。
std::vector<ToneCurvePoint> sampleDisplayToneCurve(
    const ToneCurveState& state,
    ToneCurveChannel channel,
    bool includeParametric,
    double legacyPercent = 0.0,
    bool isHdr = false,
    int sampleCount = 257
);
double evaluateSinglePointCurveY(
    const ToneCurveShape& shape,
    double x,
    double legacyPercent = 0.0,
    bool isHdr = false
) noexcept;
double interpolateSampledCurveY(const std::vector<ToneCurvePoint>& samples, double x) noexcept;

// 2 点 (0,0)-(1,1) 且无旧 S 曲线时收回默认 legacy 状态。
ToneCurveShape collapseIdentityTwoPointShape(const ToneCurveShape& shape, bool hasActiveLegacy = false);

// 坐标换算与格式化（SDR 0..255 四舍五入 half-away-from-zero；HDR -8.00..+8.00 EV）。
int normToSdrByte(double norm) noexcept;
double sdrByteToNorm(int byteVal) noexcept;
double normToHdrEv(double norm) noexcept;
double hdrEvToNorm(double ev) noexcept;
QString formatToneCurveCoordinate(double norm, bool isHdr = false, bool signedPositive = false);

// 参数曲线辅助计算。
double parametricNominalAmplitude(ToneCurveParametricBand band) noexcept;
ToneCurveParametricBand parametricBandAt(const ToneCurveParametricState& param, double x) noexcept;
std::pair<double, double> parametricBandInterval(const ToneCurveParametricState& param, ToneCurveParametricBand band) noexcept;
double parametricBandValue(const ToneCurveParametricState& param, ToneCurveParametricBand band) noexcept;
ToneCurveParametricState settingParametricBand(
    const ToneCurveParametricState& param,
    ToneCurveParametricBand band,
    double value
) noexcept;
bool areParametricSplitsDefault(const ToneCurveParametricState& param) noexcept;
double parametricSplitDefault(ToneCurveParametricSplit split) noexcept;
double parametricSplitValue(const ToneCurveParametricState& param, ToneCurveParametricSplit split) noexcept;
std::pair<double, double> parametricAllowedSplitRange(
    const ToneCurveParametricState& param,
    ToneCurveParametricSplit split
) noexcept;
ToneCurveParametricState settingParametricSplit(
    const ToneCurveParametricState& param,
    ToneCurveParametricSplit split,
    double value
) noexcept;
ToneCurveParametricState resettingParametricSplit(
    const ToneCurveParametricState& param,
    ToneCurveParametricSplit split
) noexcept;
ToneCurveParametricState resettingParametricBands(const ToneCurveParametricState& param) noexcept;
ToneCurveParametricState resettingParametricSplits(const ToneCurveParametricState& param) noexcept;

// 点曲线画布交互状态机（对齐 Shared/RawLabKit/ToneCurveInteraction.swift）。
struct ToneCurvePointCallbacks {
    std::function<ToneCurveShape()> readShape;
    std::function<int()> readSelected;
    std::function<double()> readLegacyPercent;
    std::function<bool()> isEnabled;
    std::function<bool()> prepare;
    std::function<bool()> beginTransaction;
    std::function<void()> clearLegacy;
    std::function<void(int)> selectPoint;
    std::function<void(const ToneCurveShape&, bool interactive)> changeShape;
    std::function<void()> endTransaction;
    std::function<void()> cancelTransaction;
    QString scope;
    bool isHdr = false;
    bool allowLegacyConversion = false;
};

class ToneCurvePointSession {
public:
    static constexpr double kDragOutDeleteMargin = 0.12;
    static constexpr double kDoubleTapDeleteInterval = 0.35;
    static constexpr double kSignificantMoveThreshold = 0.02;
    static constexpr double kNormalKeyStep = 1.0 / 255.0;
    static constexpr double kCoarseKeyStep = 10.0 / 255.0;

    explicit ToneCurvePointSession(std::function<double()> clock = {});

    void configure(ToneCurvePointCallbacks callbacks);
    bool isActive() const noexcept { return active_.has_value(); }
    bool didJustDeleteOnBegin() const noexcept { return justDeletedOnBegin_; }
    void clearJustDeletedFlag() noexcept { justDeletedOnBegin_ = false; }

    void setFine(bool fine) noexcept;
    int hitPointIndex(double x, double y, double toleranceX, double toleranceY) const noexcept;
    int hitInteriorPointIndex(double x, double y, double toleranceX, double toleranceY) const noexcept;

    bool begin(double x, double y, double toleranceX, double toleranceY, bool fine = false);
    void move(double x, double y, std::optional<bool> fine = std::nullopt);
    void end();
    void cancel();
    void abortWithoutRollback() noexcept;

    bool removePoint(int index);
    bool key(double horizontal, double vertical, bool coarse, bool remove = false);

    static bool isOutsideDeleteBounds(double x, double y) noexcept;
    static int selectionAfterRemoving(int index, const ToneCurveShape& nextShape) noexcept;

private:
    struct Drag {
        ToneCurveShape rawOriginal{};
        ToneCurveShape initial{};
        int index = -1;
        double startX = 0.0;
        double startY = 0.0;
        ToneCurvePoint anchorPoint{};
        double anchorPointerX = 0.0;
        double anchorPointerY = 0.0;
        double lastPointerX = 0.0;
        double lastPointerY = 0.0;
        ToneCurvePoint latestPoint{};
        double startTime = 0.0;
        bool isFine = false;
        bool hitExistingInterior = false;
        bool movedSignificantly = false;
        bool removedByDragOut = false;
        bool pendingLegacyMaterialization = false;
        bool transactionBegun = false;

        double scale() const noexcept { return isFine ? 0.25 : 1.0; }
    };

    struct ArmedDelete {
        QString scope;
        int index = -1;
        ToneCurvePoint point{};
        double time = 0.0;
    };

    double nowSeconds() const noexcept;

    ToneCurvePointCallbacks cb_{};
    std::function<double()> clock_;
    std::optional<Drag> active_;
    std::optional<ArmedDelete> armedDelete_;
    bool justDeletedOnBegin_ = false;
};

// 参数曲线画布交互状态机（对齐 Shared/RawLabKit/ToneCurveParametricInteraction.swift）。
struct ToneCurveParametricCallbacks {
    std::function<ToneCurveParametricState()> readParametric;
    std::function<int()> readSelectedSplit;
    std::function<bool()> isEnabled;
    std::function<bool()> prepare;
    std::function<bool()> beginTransaction;
    std::function<void(int)> selectSplit;
    std::function<void(int)> activeBandChanged;
    std::function<void(const ToneCurveParametricState&, bool interactive)> changeParametric;
    std::function<void()> endTransaction;
    std::function<void()> cancelTransaction;
    QString scope;
};

class ToneCurveParametricSession {
public:
    static constexpr double kDoubleTapResetInterval = 0.35;
    static constexpr double kSignificantMoveThreshold = 0.015;
    static constexpr double kNormalSplitKeyStep = 0.01;
    static constexpr double kCoarseSplitKeyStep = 0.05;

    explicit ToneCurveParametricSession(std::function<double()> clock = {});

    void configure(ToneCurveParametricCallbacks callbacks);
    bool isActive() const noexcept { return active_.has_value(); }
    bool didJustResetOnBegin() const noexcept { return justResetOnBegin_; }
    void clearJustResetFlag() noexcept { justResetOnBegin_ = false; }

    void setFine(bool fine) noexcept;
    std::optional<ToneCurveParametricSplit> hitSplit(
        double x,
        double y,
        double toleranceX,
        double splitHitMaxY
    ) const noexcept;

    bool begin(double x, double y, double toleranceX, double splitHitMaxY, bool fine = false);
    void move(double x, double y, std::optional<bool> fine = std::nullopt);
    void end();
    void cancel();
    void abortWithoutRollback() noexcept;

    bool key(double horizontal, bool coarse);

private:
    struct Drag {
        ToneCurveParametricState initial{};
        bool isSplit = false;
        ToneCurveParametricBand band = ToneCurveParametricBand::Shadows;
        ToneCurveParametricSplit split = ToneCurveParametricSplit::Shadow;
        // 内部用双精度存初值与锚点，避免 float 往返导致中途切慢速累积舍入误差。
        double initialExactValue = 0.0;
        double startX = 0.0;
        double startY = 0.0;
        double anchorValue = 0.0;
        double anchorPointer = 0.0;
        double lastPointerX = 0.0;
        double lastPointerY = 0.0;
        double latestValue = 0.0;
        double startTime = 0.0;
        bool isFine = false;
        bool movedSignificantly = false;
        bool transactionBegun = false;

        double scale() const noexcept { return isFine ? 0.25 : 1.0; }
    };

    struct ArmedSplitReset {
        QString scope;
        ToneCurveParametricSplit split = ToneCurveParametricSplit::Shadow;
        double time = 0.0;
    };

    double nowSeconds() const noexcept;

    ToneCurveParametricCallbacks cb_{};
    std::function<double()> clock_;
    std::optional<Drag> active_;
    std::optional<ArmedSplitReset> armedReset_;
    bool justResetOnBegin_ = false;
};

}  // namespace rawlab
