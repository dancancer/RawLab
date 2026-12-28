#pragma once

#include "sony2fuji_c.h"

#include <QJsonObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rawlab {

enum class CropAspectPreset : int {
    Free = 0,
    Original = 1,
    Square = 2,
    ThreeTwo = 3,
    FourThree = 4,
    SixteenNine = 5
};

enum class CropGridMode : int {
    Off = 0,
    Thirds = 1,
    Golden = 2
};

enum class CropHandle : int {
    None = 0,
    TopLeft = 1,
    Top = 2,
    TopRight = 3,
    Right = 4,
    BottomRight = 5,
    Bottom = 6,
    BottomLeft = 7,
    Left = 8,
    Move = 9
};

struct GeometryState {
    static constexpr double kMinCropSpan = 0.001;
    static constexpr double kMinStraightenDeg = -45.0;
    static constexpr double kMaxStraightenDeg = 45.0;
    static constexpr double kMinPerspective = -1.0;
    static constexpr double kMaxPerspective = 1.0;

    double cropX = 0.0;
    double cropY = 0.0;
    double cropWidth = 1.0;
    double cropHeight = 1.0;
    int32_t quarterTurns = 0;
    bool flipHorizontal = false;
    bool flipVertical = false;
    double straightenDegrees = 0.0;
    double perspectiveHorizontal = 0.0;
    double perspectiveVertical = 0.0;

    GeometryState normalized() const noexcept;
    GeometryState uncroppedForFraming() const noexcept;
    GeometryState rotatedByQuarterTurns(int deltaTurns) const noexcept;
    GeometryState toggledFlipHorizontal() const noexcept;
    GeometryState toggledFlipVertical() const noexcept;

    bool isCropDefault() const noexcept;
    bool isPerspectiveDefault() const noexcept;
    bool isDefault() const noexcept;

    sony2fuji_geometry_config toFfiGeometryConfig() const noexcept;
    sony2fuji_perspective_config toFfiPerspectiveConfig() const noexcept;

    bool computeOutputSize(uint32_t sourceWidth, uint32_t sourceHeight, uint32_t& outWidth, uint32_t& outHeight) const noexcept;
    bool computeUncroppedCanvasSize(uint32_t sourceWidth, uint32_t sourceHeight, uint32_t& outWidth, uint32_t& outHeight) const noexcept;

    QJsonObject toStoreJson() const;
    static GeometryState fromStoreJson(const QJsonObject& obj);
    QJsonObject toCanonicalRecipeJson() const;
    QVariantMap toVariantMap() const;

    bool operator==(const GeometryState& other) const noexcept;
    bool operator!=(const GeometryState& other) const noexcept { return !(*this == other); }
};

std::optional<double> resolveCropAspectRatio(
    CropAspectPreset preset,
    double canvasWidth,
    double canvasHeight,
    std::optional<double> lockedRatio,
    bool swapped
) noexcept;

GeometryState fitCropRectToAspect(
    const GeometryState& base,
    std::optional<double> aspectRatio,
    double canvasWidth,
    double canvasHeight,
    bool preserveArea = false
) noexcept;

GeometryState dragCropRect(
    const GeometryState& baseline,
    CropHandle handle,
    double normDx,
    double normDy,
    double canvasWidth,
    double canvasHeight,
    std::optional<double> aspectRatio
) noexcept;

GeometryState setCropComponentPercent(
    const GeometryState& baseline,
    int component,
    double percent,
    double canvasWidth,
    double canvasHeight,
    std::optional<double> aspectRatio
) noexcept;

struct LensCorrectionState {
    static constexpr float kMinDefringeAmount = 0.0f;
    static constexpr float kMaxDefringeAmount = 20.0f;
    static constexpr float kDefaultDefringeAmount = 0.0f;
    static constexpr float kMinDefringeHue = 0.0f;
    static constexpr float kMaxDefringeHue = 100.0f;
    static constexpr float kDefaultDefringeHue = 50.0f;
    static constexpr const char* kManualRequiredSentinel = "__rawlab_manual_selection_required__";

    bool distortion = false;
    bool tca = false;
    bool vignetting = false;
    bool autoCrop = true;
    bool manual = false;
    std::string profileId;
    float defringePurpleAmount = kDefaultDefringeAmount;
    float defringePurpleHue = kDefaultDefringeHue;
    float defringeGreenAmount = kDefaultDefringeAmount;
    float defringeGreenHue = kDefaultDefringeHue;

    LensCorrectionState normalized(bool rasterInput = false) const;
    std::string coreProfileId(bool rasterInput = false) const;
    bool hasProfileSettings() const noexcept;
    bool hasDefringeSettings() const noexcept;
    bool isDefault() const noexcept;

    QJsonObject toStoreJson(bool isRaster = false) const;
    static LensCorrectionState fromStoreJson(const QJsonObject& obj);
    QJsonObject toCanonicalRecipeJson(bool isRaster = false) const;
    QVariantMap toVariantMap() const;

    bool operator==(const LensCorrectionState& other) const noexcept;
    bool operator!=(const LensCorrectionState& other) const noexcept { return !(*this == other); }
};

struct LensCandidateInfo {
    QString id;
    QString maker;
    QString model;
    QString title;
    bool hasDistortion = false;
    bool hasTca = false;
    bool hasVignetting = false;
    bool isMatch = false;

    static LensCandidateInfo fromNative(const sony2fuji_lens_profile_v2& native);
    QVariantMap toVariantMap() const;
    bool operator==(const LensCandidateInfo& other) const noexcept;
};

struct LensReportInfo {
    bool valid = false;
    sony2fuji_lens_state state = SONY2FUJI_LENS_OFF;
    QString cameraMake;
    QString cameraModel;
    QString lensModel;
    float focalLength = 0.0f;
    LensCandidateInfo activeProfile{};
    bool hasVignetting = false;
    bool appliedDistortion = false;
    bool appliedTca = false;
    bool appliedVignetting = false;
    float cropScale = 1.0f;
    std::vector<LensCandidateInfo> candidates;

    static LensReportInfo fromNative(
        const sony2fuji_lens_report_v2& native,
        std::vector<LensCandidateInfo> candidates = {}
    );
    const LensCandidateInfo* findCandidate(const QString& id) const;
    const LensCandidateInfo* uniqueMatchCandidate() const;
    QVariantList candidatesToVariantList(const QString& query) const;
};

}  // namespace rawlab
