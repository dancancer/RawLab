#pragma once

#include "Rfb1Encoder.h"
#include "sony2fuji_c.h"

#include <QJsonObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rawlab {

struct BundledLookInfo {
    QString id;
    QString name;
    QString fileName;
    QString artworkName;
    QString lutPath;
    QUrl artworkUrl;
    bool available = false;
};

struct MasterRecipeInfo {
    QString id;
    QString name;
    QString subtitle;
    QString summary;
    QString lutFileName;
    QString legacyLutFileName;
    int settingsVersion = 5;
    bool retired = false;
    QUrl artworkUrl;
    double exposureDelta = 0.0;
    double shadowsDelta = 0.0;
    double highlightsDelta = 0.0;
    double contrastDelta = 0.0;
    double saturationDelta = 0.0;
    double tintDelta = 0.0;
    QJsonObject rawRecipe;
};

struct RecipeOverlayState {
    QString id;
    double exposure = 0.0;    // [-5, 5] EV
    double highlights = 0.0;  // [-1, 1] wire sign (+ darkens highlights = -highlightsDelta / 100.0)
    double shadows = 0.0;     // [-1, 1] (= shadowsDelta / 100.0)
    double tint = 0.0;        // [-150, 150] (= tintDelta)

    bool validFor(const QString& recipeId) const noexcept {
        return !id.isEmpty() && id == recipeId;
    }
    bool operator==(const RecipeOverlayState& other) const noexcept;
    bool operator!=(const RecipeOverlayState& other) const noexcept { return !(*this == other); }
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static std::optional<RecipeOverlayState> fromJson(const QJsonObject& obj);
    static RecipeOverlayState fromMasterRecipe(const MasterRecipeInfo& recipe);
};

struct AnalogDiffusionState {
    bool enabled = false;
    QString family = QStringLiteral("Shadow-Retaining Mist");
    QString preset = QStringLiteral("Light 1/4");
    double intensity = 1.0;
    std::optional<double> focalMm;
    QString edgeMode = QStringLiteral("mirrored");
    double edgeGain = 1.0;
    double highlightBoostEv = 0.0;
    bool highlightRecoveryEnabled = false;
    double highlightRecoveryRadius = 8.0;
    double highlightRecoverySaturation = 2.0;
    double highlightRecoveryClipStart = 0.95;
    QJsonObject unknownRoot;
    QJsonObject unknownRecovery;

    bool isDefault() const;
    QJsonObject toJson(bool includeUnknown = true) const;
    QVariantMap toVariantMap() const;
    static AnalogDiffusionState fromJson(const QJsonObject& obj);
    static AnalogDiffusionState fromVariantMap(const QVariantMap& map, const AnalogDiffusionState& fallback);
};

struct AnalogFilmState {
    bool enabled = false;
    QString stock = QStringLiteral("Portra 160");
    QString printProfile = QStringLiteral("auto");
    QString format = QStringLiteral("35mm");
    double strength = 1.0;
    double exposureEv = 0.0;
    bool halationEnabled = false;
    double halationAmount = 0.65;
    double halationThresholdEv = 1.6;
    double halationRadiusScale = 1.0;
    double halationAmberRatio = 0.26;
    bool grainEnabled = false;
    double grainAmount = 1.0;
    double grainIso = 0.0;
    std::optional<double> grainChromaCoupling;
    double grainExposureCoupling = 1.0;
    std::optional<uint32_t> grainSeed;
    double labVibrance = 0.0;
    double labDensity = 0.0;
    double labSeparation = 0.0;
    bool acutanceEnabled = false;
    double acutanceAmount = 0.25;
    double acutanceRadius = 1.5;
    double acutanceRinging = 0.25;
    QString outputMode = QStringLiteral("print");  // "print" | "negative_scan"
    double scanRedNm = 650.0;
    double scanGreenNm = 545.0;
    double scanBlueNm = 450.0;
    double scanBandwidthNm = 40.0;
    QString scanAutoWb = QStringLiteral("off");
    double scanExposureEv = 0.0;
    double scanContrast = 1.0;
    double scanCyan = 0.0;
    double scanMagenta = 0.0;
    double scanYellow = 0.0;
    QJsonObject unknownRoot;
    QJsonObject unknownHalation;
    QJsonObject unknownGrain;
    QJsonObject unknownLab;
    QJsonObject unknownAcutance;
    QJsonObject unknownNegativeScan;

    bool isDefault() const;
    bool usesNegativeScan() const { return outputMode == QStringLiteral("negative_scan"); }
    QJsonObject toJson(bool includeUnknown = true) const;
    QVariantMap toVariantMap() const;
    static AnalogFilmState fromJson(const QJsonObject& obj);
    static AnalogFilmState fromVariantMap(const QVariantMap& map, const AnalogFilmState& fallback);
};

struct DarkroomState {
    SdrDevelopParams params{};
    QString lookKind = QStringLiteral("neutral");  // "neutral" | "builtin" | "recipe"
    QString lookId;
    int masterRecipeSettingsVersion = 5;
    std::optional<RecipeOverlayState> recipeOverlay;
    AnalogDiffusionState opticalDiffusion{};
    AnalogFilmState filmEmulsion{};
    // Preserved untouched wrapper / state / settings fields loaded from edits.db or edits.json.
    QJsonObject preservedWrapper;
    QJsonObject preservedState;
    QJsonObject preservedSettings;
    QJsonObject preservedUnknownSlices;

    bool hasActiveRecipeOverlay() const noexcept {
        return lookKind == QStringLiteral("recipe") &&
               !lookId.isEmpty() &&
               recipeOverlay.has_value() &&
               recipeOverlay->validFor(lookId);
    }
    bool hasLookOrAnalog() const;
    bool requiresJsonCommit() const;
    bool isNeutral(const CaptureSharpeningSettings& baselineCs = CaptureSharpeningSettings::v4LegacyDefault()) const;
};

struct ExportOptions {
    enum class Format : int {
        Jpeg = 0,
        Tiff16 = 1
    };

    Format format = Format::Jpeg;
    uint32_t colorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_SRGB);
    uint32_t jpegQuality = 92u;
    uint32_t tiffCompression = static_cast<uint32_t>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE);
    uint32_t longEdge = 0u;  // 0 = native size
    uint32_t outputSharpening = static_cast<uint32_t>(SONY2FUJI_OUTPUT_SHARPENING_OFF);
    uint32_t metadataPrivacyFlags = SONY2FUJI_METADATA_PRIVACY_NONE;
    QString outputPath;
};

class CatalogRepository {
public:
    CatalogRepository();

    void reload();
    void refreshAnalog();

    QString assetsRoot() const { return assetsRoot_; }
    bool lutAssetsAvailable() const noexcept { return lutAssetsAvailable_; }

    const std::vector<BundledLookInfo>& bundledLooks() const noexcept { return bundledLooks_; }
    const std::vector<MasterRecipeInfo>& masterRecipes() const noexcept { return masterRecipes_; }
    const BundledLookInfo* findBundledLook(const QString& idOrFileName) const;
    const MasterRecipeInfo* findMasterRecipe(const QString& id) const;

    QVariantList bundledLooksVariant() const;
    QVariantList masterRecipesVariant() const;

    bool analogAvailable() const noexcept { return analogAvailable_; }
    uint32_t analogCapabilities() const noexcept { return analogCaps_; }
    QVariantMap analogCatalogVariant() const { return analogCatalog_; }

private:
    static QString discoverAssetsRoot();
    void loadBundledLooks();
    void loadMasterRecipes();

    QString assetsRoot_;
    bool lutAssetsAvailable_ = false;
    std::vector<BundledLookInfo> bundledLooks_;
    std::vector<MasterRecipeInfo> masterRecipes_;
    bool analogAvailable_ = false;
    uint32_t analogCaps_ = 0u;
    QVariantMap analogCatalog_;
};

std::string buildCanonicalEditStateJson(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& inputPath,
    const ExportOptions* exportOpts = nullptr
);

// 渲染会话专用：在配方之外带上 AI 强度和模式。核心只在会话里接受这两个字段，
// 复制、预设和命令行使用的配方里出现它们会被整份拒绝。
std::string buildSessionEditStateJson(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& inputPath,
    const ExportOptions* exportOpts = nullptr
);

}  // namespace rawlab
