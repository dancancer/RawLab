#pragma once

#include "sony2fuji/gui_store.h"

#include "domain/store/edit_store_sqlite.h"
#include "nlohmann/json.hpp"
#include "platform/file_lock.h"

#include <optional>
#include <string>
#include <unordered_set>

namespace sony2fuji {
namespace gui_store {

using Json = nlohmann::json;

struct ParsedAdjustments {
    int procVer = 3;
    std::string x3fMode = "normal-v1";
    // raw_detail：未给出时为空；null 与 "on" 都表示恢复默认开启。
    std::optional<bool> rawDetail;
    std::string expModeCanonical = "preview";
    std::string wbModeInput = "camera";
    double effectiveTemp = 6500.0;
    double effectiveTint = 0.0;
    double exposure = 0.0;
    double strength = 1.0;
    double contrastPct = 0.0;
    double highlightsPct = 0.0;
    double shadowsPct = 0.0;
    double sCurvePct = 0.0;
    double saturationPct = 0.0;
    double sharpeningPct = 0.0;
    int rawDenoise = 0;
    bool aiDenoiseEnabled = false;
    std::optional<double> aiDenoiseBlend;
    std::optional<int> chromaNoiseReduction;
    struct Wavelet {
        bool enabled = false;
        double luma = 0.0;
        double chroma = 46.0;
        double coarse = 50.0;
        std::string preset = "detail";
    };
    std::optional<Wavelet> wavelet;
    double blackPoint = 0.0;
    double whitePoint = 0.0;
    double vibrance = 0.0;
    bool hasToneControls = false;
    double clarity = 0.0;
    double dehaze = 0.0;
    double texture = 0.0;
    bool hasAtmosphere = false;
    std::optional<Json> calibration;
    std::optional<Json> pointColor;
    std::optional<Json> selectiveColor;
    std::optional<Json> bwMixer;
    std::optional<Json> sharpenV2;
    std::optional<Json> filmOptics;
    std::optional<Json> opticalDiffusion;
    std::optional<Json> filmEmulsion;
    std::optional<Json> toneCurveConfig;
    std::optional<Json> colorGradingCanonical; // lowercase keys
    std::optional<Json> hsl;                   // {hue:[8], saturation:[8], lightness:[8]}
    struct Effects {
        double vignetteAmount = 0.0;
        double vignetteMidpoint = 50.0;
        double vignetteRoundness = 0.0;
        double vignetteFeather = 50.0;
        double vignetteHighlights = 0.0;
        double grainAmount = 0.0;
        double grainSize = 25.0;
        double grainRoughness = 50.0;
        std::string grainToneCurve = "legacy";
        std::string grainFormatPreset = "custom";
    };
    std::optional<Effects> effects;
    struct Lens {
        bool distortion = false;
        bool tca = false;
        bool vignetting = false;
        bool autoCrop = true;
        std::optional<std::string> profileId;
        double defringePurpleAmount = 0.0;
        double defringePurpleHue = 50.0;
        double defringeGreenAmount = 0.0;
        double defringeGreenHue = 50.0;
    };
    std::optional<Lens> lens;
    struct Geometry {
        double cropX = 0.0;
        double cropY = 0.0;
        double cropWidth = 1.0;
        double cropHeight = 1.0;
        int quarterTurns = 0;
        bool flipHorizontal = false;
        bool flipVertical = false;
        double straightenDegrees = 0.0;
        double perspectiveHorizontal = 0.0;
        double perspectiveVertical = 0.0;
    };
    std::optional<Geometry> geometry;
    std::optional<Json> localMasks;
    std::optional<Json> spotHeal;
    int masterRecipeSettingsVersion = 3;
    std::optional<std::string> masterRecipeId;
    std::string filmId;

    // Track which canonical adjustment inputs were explicitly passed (non-null or explicit null reset)
    std::unordered_set<std::string> explicitInputs;
    std::unordered_set<std::string> explicitNulls;
    bool hasWhiteBalanceMode = false;
    bool hasTemp = false;
    bool hasTint = false;
};

ParsedAdjustments parseAndValidateAdjustments(
    const Json& adjustments,
    bool isRaster,
    const std::string& filmId,
    const std::optional<std::string>& masterRecipeId);

store::EditStoreSqlite::EditSyncBridgeUpdate buildMacBridgeUpdate(
    const store::EditStoreSqlite::EditSyncBridgeContext& ctx,
    const GuiStoreFileIdentity& identity,
    const ParsedAdjustments& adj,
    bool isRaster,
    bool& outHadExisting,
    Json& outFinalState);

store::EditStoreSqlite::EditSyncBridgeUpdate buildWindowsBridgeUpdate(
    const store::EditStoreSqlite::EditSyncBridgeContext& ctx,
    const GuiStoreFileIdentity& identity,
    const ParsedAdjustments& adj,
    bool isRaster,
    bool& outHadExisting,
    Json& outFinalResultInfo);

} // namespace gui_store
} // namespace sony2fuji
