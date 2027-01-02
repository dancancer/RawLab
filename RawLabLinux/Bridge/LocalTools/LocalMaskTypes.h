#pragma once

#include "../CurveColorTypes.h"
#include "../GeometryOpticsTypes.h"

#include <QJsonObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rawlab {

inline constexpr size_t kLocalMaskMaxLayers = 16u;
inline constexpr size_t kLocalMaskMaxComponentsPerLayer = 16u;
inline constexpr size_t kLocalMaskMaxStrokesPerBrush = 128u;
inline constexpr size_t kLocalMaskMaxPointsPerStroke = 512u;
inline constexpr size_t kLocalMaskMaxTotalBrushPoints = 32768u;
inline constexpr size_t kLocalMaskMaxIdBytes = 64u;
inline constexpr size_t kLocalMaskMaxNameBytes = 128u;
inline constexpr uint32_t kLocalMaskMaxRasterSide = 2048u;
inline constexpr size_t kLocalMaskMaxRasterDataChars = 262144u;
inline constexpr size_t kLocalMaskMaxRasterSourceBytes = 64u;
inline constexpr float kLocalMaskMinRasterRectSide = 1.0f / 65536.0f;
inline constexpr size_t kLocalMaskMaxStackRasterDataChars = 655360u;
inline constexpr size_t kLocalMaskMaxStackRasterPixels = 8388608u;

inline constexpr float kLocalMaskMinCoord = -2.0f;
inline constexpr float kLocalMaskMaxCoord = 3.0f;
inline constexpr float kLocalMaskBrushMinCoord = -1.0f;
inline constexpr float kLocalMaskBrushMaxCoord = 2.0f;
inline constexpr float kLocalMaskMinRadialRadius = 1.0e-4f;
inline constexpr float kLocalMaskMaxRadialRadius = 4.0f;
inline constexpr float kLocalMaskMinBrushRadius = 0.0005f;
inline constexpr float kLocalMaskMaxBrushRadius = 0.5f;

enum class MaskBooleanOp : uint32_t {
    Add = 0u,
    Subtract = 1u,
    Intersect = 2u
};

enum class MaskComponentKind : uint32_t {
    LinearGradient = 0u,
    RadialGradient = 1u,
    Brush = 2u,
    LuminanceRange = 3u,
    ColorRange = 4u,
    LowSatProtect = 5u,
    Raster = 6u
};

struct MaskPoint {
    float x = 0.0f;
    float y = 0.0f;

    bool operator==(const MaskPoint& other) const noexcept;
    bool operator!=(const MaskPoint& other) const noexcept { return !(*this == other); }
};

struct LinearGradientMaskParams {
    MaskPoint start{0.5f, 0.2f};
    MaskPoint end{0.5f, 0.8f};
    float feather = 100.0f;

    LinearGradientMaskParams normalized() const noexcept;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static LinearGradientMaskParams fromJson(const QJsonObject& obj);

    bool operator==(const LinearGradientMaskParams& other) const noexcept;
    bool operator!=(const LinearGradientMaskParams& other) const noexcept { return !(*this == other); }
};

struct RadialGradientMaskParams {
    MaskPoint center{0.5f, 0.5f};
    float radiusX = 0.25f;
    float radiusY = 0.25f;
    float rotationDeg = 0.0f;
    float feather = 50.0f;
    float midpoint = 50.0f;

    RadialGradientMaskParams normalized() const noexcept;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static RadialGradientMaskParams fromJson(const QJsonObject& obj);

    bool operator==(const RadialGradientMaskParams& other) const noexcept;
    bool operator!=(const RadialGradientMaskParams& other) const noexcept { return !(*this == other); }
};

struct BrushStrokeParams {
    float radius = 0.03f;
    float feather = 50.0f;
    float flow = 100.0f;
    float density = 100.0f;
    bool autoMask = false;
    bool erase = false;
    std::vector<MaskPoint> points;

    BrushStrokeParams normalized(size_t maxPoints = kLocalMaskMaxPointsPerStroke) const;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static BrushStrokeParams fromJson(const QJsonObject& obj);

    bool operator==(const BrushStrokeParams& other) const noexcept;
    bool operator!=(const BrushStrokeParams& other) const noexcept { return !(*this == other); }
};

struct BrushMaskParams {
    std::vector<BrushStrokeParams> strokes;

    size_t pointCount() const noexcept;
    BrushMaskParams normalized(size_t remainingPointBudget = kLocalMaskMaxTotalBrushPoints) const;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static BrushMaskParams fromJson(const QJsonObject& obj);

    bool operator==(const BrushMaskParams& other) const noexcept;
    bool operator!=(const BrushMaskParams& other) const noexcept { return !(*this == other); }
};

struct LuminanceRangeMaskParams {
    float low = 0.25f;
    float high = 0.75f;
    float lowFeather = 0.1f;
    float highFeather = 0.1f;

    LuminanceRangeMaskParams normalized() const noexcept;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static LuminanceRangeMaskParams fromJson(const QJsonObject& obj);

    bool operator==(const LuminanceRangeMaskParams& other) const noexcept;
    bool operator!=(const LuminanceRangeMaskParams& other) const noexcept { return !(*this == other); }
};

struct ColorRangeMaskParams {
    float srcHue = 0.0f;          // [0, 360)
    float srcSaturation = 0.5f;   // [0, 1]
    float srcLuminance = 0.5f;    // [0, 1]
    float range = 50.0f;          // [0, 100]
    float hueRange = 50.0f;       // [0, 100]
    float satRange = 50.0f;       // [0, 100]
    float lumRange = 50.0f;       // [0, 100]

    ColorRangeMaskParams normalized() const noexcept;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static ColorRangeMaskParams fromJson(const QJsonObject& obj);

    bool operator==(const ColorRangeMaskParams& other) const noexcept;
    bool operator!=(const ColorRangeMaskParams& other) const noexcept { return !(*this == other); }
};

struct LowSatProtectMaskParams {
    float threshold = 0.35f;  // [0, 1]
    float feather = 0.25f;    // [0, 1]
    float strength = 100.0f;  // [0, 100]

    LowSatProtectMaskParams normalized() const noexcept;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static LowSatProtectMaskParams fromJson(const QJsonObject& obj);

    bool operator==(const LowSatProtectMaskParams& other) const noexcept;
    bool operator!=(const LowSatProtectMaskParams& other) const noexcept { return !(*this == other); }
};

// 冻结的图像蒙版（Edit JSON v28）。读入后不再改动，要改就换一份；撤销副本、渲染任务和相等比较共用同一份。
// 这里只核对字段、上限和 base64 字符集；能否解码由 lutools 判断。
struct RasterMaskParams {
    QJsonObject json;       // raster 对象原样保留，字段不合规也不丢，保存时写回
    uint32_t width = 0u;    // 字段不合规时宽高为 0，lutools 会因此拒绝渲染
    uint32_t height = 0u;
    size_t dataChars = 0u;
    std::array<float, 4> rect{0.0f, 0.0f, 1.0f, 1.0f};  // data 盖住照片的哪一块：左、上、右、下

    bool isValid() const noexcept { return width != 0u; }
    double feather() const { return json.value(QStringLiteral("feather")).toDouble(); }
    // 只换边缘羽化，蒙版数据不变。
    std::shared_ptr<const RasterMaskParams> feathered(double value) const;
    static std::shared_ptr<const RasterMaskParams> fromJson(const QJsonObject& obj);
};

struct MaskComponentState {
    std::string id;
    MaskComponentKind kind = MaskComponentKind::RadialGradient;
    MaskBooleanOp op = MaskBooleanOp::Add;
    bool enabled = true;
    bool inverted = false;
    float opacity = 100.0f;

    LinearGradientMaskParams linear{};
    RadialGradientMaskParams radial{};
    BrushMaskParams brush{};
    LuminanceRangeMaskParams luminanceRange{};
    ColorRangeMaskParams colorRange{};
    LowSatProtectMaskParams lowSatProtect{};
    std::shared_ptr<const RasterMaskParams> raster;

    size_t brushPointCount() const noexcept;
    MaskComponentState normalized(size_t remainingPointBudget = kLocalMaskMaxTotalBrushPoints) const;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static MaskComponentState fromJson(const QJsonObject& obj, bool* ok = nullptr);

    bool operator==(const MaskComponentState& other) const noexcept;
    bool operator!=(const MaskComponentState& other) const noexcept { return !(*this == other); }
};

struct LocalAdjustmentsState {
    float exposureEv = 0.0f;    // [-4, 4]
    float contrast = 0.0f;      // [-1, 1]
    float highlights = 0.0f;    // [-1, 1]
    float shadows = 0.0f;       // [-1, 1]
    float blackPoint = 0.0f;    // [-1, 1]
    float whitePoint = 0.0f;    // [-1, 1]
    float temperature = 0.0f;   // [-100, 100]
    float tint = 0.0f;          // [-100, 100]
    float saturation = 0.0f;    // [-1, 1]
    float hueShift = 0.0f;      // [-180, 180]
    float texture = 0.0f;       // [-1, 1]
    float clarity = 0.0f;       // [-1, 1]
    float dehaze = 0.0f;        // [-1, 1]
    float sharpening = 0.0f;    // [-1, 1]
    float denoise = 0.0f;       // [0, 1]
    ToneCurveShape toneCurve{};

    bool isDefault() const noexcept;
    bool active() const noexcept;
    LocalAdjustmentsState normalized() const;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static LocalAdjustmentsState fromJson(const QJsonObject& obj);

    bool operator==(const LocalAdjustmentsState& other) const noexcept;
    bool operator!=(const LocalAdjustmentsState& other) const noexcept { return !(*this == other); }
};

struct LocalMaskLayerState {
    std::string id;
    std::string name;
    bool enabled = true;
    bool inverted = false;
    float amount = 100.0f;
    std::vector<MaskComponentState> components;
    LocalAdjustmentsState adjustments{};

    // 与核心 LocalMaskLayer::active() 一致，不活动的图层在渲染时整层跳过。
    bool active() const noexcept;
    size_t brushPointCount() const noexcept;
    LocalMaskLayerState normalized(size_t remainingPointBudget = kLocalMaskMaxTotalBrushPoints) const;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static LocalMaskLayerState fromJson(const QJsonObject& obj, bool* ok = nullptr);

    bool operator==(const LocalMaskLayerState& other) const noexcept;
    bool operator!=(const LocalMaskLayerState& other) const noexcept { return !(*this == other); }
};

enum class MaskDuplicateFailure {
    None = 0,
    LayerNotFound,
    LayerLimitReached,
    StackBudgetExceeded
};

struct LocalMaskStackState {
    std::vector<LocalMaskLayerState> layers;

    bool isDefault() const noexcept { return layers.empty(); }
    size_t totalBrushPoints() const noexcept;
    bool brushPointsFitBudget() const noexcept { return totalBrushPoints() <= kLocalMaskMaxTotalBrushPoints; }
    bool hasRaster() const noexcept;
    bool rastersFitBudget() const noexcept;
    bool rastersValid() const noexcept;
    bool fitsBudget() const noexcept {
        return layers.size() <= kLocalMaskMaxLayers && rastersFitBudget() && brushPointsFitBudget();
    }
    // 生成“只看这一层”的临时蒙版栈（强制启用该层）；找不到时返回空。
    std::optional<LocalMaskStackState> isolatingLayer(std::string_view layerId) const;
    // 复制指定图层并紧跟原图层插入；invert 为真时反转取反、局部调整清零、数量重置为 100%。
    MaskDuplicateFailure duplicateLayer(
        size_t index,
        bool invert,
        std::string_view copySuffix,
        std::string_view fallbackName,
        LocalMaskStackState& outStack,
        size_t& outInsertedIndex
    ) const;
    // 两叠蒙版渲染出的照片是否必然相同。
    bool rendersSamePixels(const LocalMaskStackState& other) const;
    LocalMaskStackState normalized() const;
    QJsonObject toJson() const;
    QVariantList toVariantList() const;
    static LocalMaskStackState fromJson(const QJsonObject& obj);

    bool operator==(const LocalMaskStackState& other) const noexcept;
    bool operator!=(const LocalMaskStackState& other) const noexcept { return !(*this == other); }
};

struct ProjectedPoint {
    double x = 0.0;
    double y = 0.0;
};

std::string sanitizeLocalEditUtf8(std::string_view raw, size_t maxBytes);
std::string duplicatedMaskLayerName(std::string_view baseName, std::string_view suffix, size_t maxBytes = kLocalMaskMaxNameBytes);
std::string generateLocalEditId(std::string_view prefix);

std::pair<uint32_t, uint32_t> inferSourceSizeForGeometry(
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry
) noexcept;

ProjectedPoint projectSourceNormToOutputNorm(
    double srcX,
    double srcY,
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry
) noexcept;

ProjectedPoint projectOutputNormToSourceNorm(
    double outX,
    double outY,
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry
) noexcept;

double projectSourceNormRadiusToCanvas(
    double srcX,
    double srcY,
    double srcRadiusNorm,
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry,
    double canvasWidth,
    double canvasHeight
) noexcept;

std::vector<ProjectedPoint> projectRadialEllipsePoints(
    const RadialGradientMaskParams& radial,
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry,
    int segments = 48
);

std::vector<MaskPoint> decimateMaskStrokePoints(
    const std::vector<MaskPoint>& points,
    size_t maxPoints = kLocalMaskMaxPointsPerStroke
);

double stepLocalToolRadius(double current, bool increase, double minVal, double maxVal) noexcept;
double stepLocalToolFeather(double current, bool increase) noexcept;

}  // namespace rawlab
