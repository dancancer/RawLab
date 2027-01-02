#pragma once

#include "domain/recipe/master_recipe_overlay.h"
#include "nlohmann/json.hpp"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/edit_recipe_transfer.h"

#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji::transfer {

using Json = nlohmann::json;

enum class TransferErrorReason {
    InvalidPayload,
    UnsupportedVersion,
    EmptyScope,
    DraftRequiresPreflight,
    Incompatible,
    MissingLook,
    Unrepresentable,
};

struct TransferError : public std::runtime_error {
    TransferErrorReason reason;
    TransferError(TransferErrorReason r, const std::string& message)
        : std::runtime_error(message), reason(r) {}

    std::string reasonId() const;
};

enum class TransferNotice {
    IgnoredRawDenoise,
    IgnoredPostRgbDenoise,
    IgnoredTargetDenoise,
    IgnoredRelativeWhiteBalance,
    RetainedTargetProcessingVersion,
    ReplacedTargetCurveAlgorithm,
};

std::string noticeFixtureId(TransferNotice notice);
std::string noticePromptKey(TransferNotice notice);

enum class TargetPlatform {
    Canonical = 0,
    MacOS = 1,
    IOS = 2,
    Windows = 3,
    Android = 4,
};

enum class TargetKind {
    SdrRaw = 0,
    SdrRaster = 1,
    Hdr = 2,
};

struct RecipeContext {
    std::string id;
    double strength = 1.0;
    int settingsVersion = 4;
    std::optional<RecipeOverlayValues> overlay;

    bool stacksBase() const noexcept {
        return settingsVersion >= 6 && overlay.has_value() && overlay->id == id;
    }
    double refinementScale() const noexcept {
        return settingsVersion >= 4 ? strength : 1.0;
    }
    double v5RefinementScale() const noexcept {
        return settingsVersion >= 5 ? strength : 1.0;
    }
    bool operator==(const RecipeContext& o) const noexcept {
        return id == o.id && strength == o.strength &&
               settingsVersion == o.settingsVersion && overlay == o.overlay;
    }
};

struct TransferSource {
    std::string identifier;
    bool isRaw = false;
    int processingVersion = 3;
    std::optional<RecipeContext> recipe;
    std::optional<int> hdrProcessingVersion;

    bool isHdr() const noexcept { return hdrProcessingVersion.has_value(); }
};

struct TransferPayload {
    int payloadVersion = 1;
    int scopeVersion = 1;
    TransferSource source;
    Json values = Json::object();
    std::optional<Json> localMasks;
    std::optional<Json> spotHeal;

    static TransferPayload parseAndValidate(const Json& doc);
    static TransferPayload parseAndValidateJson(const std::string& jsonText);
    void validate() const;
    Json toJson() const;
};

struct ResolvedWhiteBalance {
    bool camera = true;
    double temperature = 6500.0;
    double tint = 0.0;

    bool operator==(const ResolvedWhiteBalance& o) const noexcept {
        return camera == o.camera &&
               static_cast<float>(temperature) == static_cast<float>(o.temperature) &&
               static_cast<float>(tint) == static_cast<float>(o.tint);
    }
    bool operator!=(const ResolvedWhiteBalance& o) const noexcept { return !(*this == o); }
};

struct TargetCapabilities {
    TargetPlatform platform = TargetPlatform::Canonical;
    bool storesLookOnSettings = false;
    bool supportsAiDenoise = true;
    bool supportsRawDenoise = true;
    bool rejectsNonNeutralLensOnRaster = true;
    bool usesAsShotWhiteBalanceFromSettings = true;

    static TargetCapabilities forPlatform(TargetPlatform platform);
};

struct Refinement {
    static Json scaleCurve(const Json& curveObj, double strength);
    static Json scaleParametric(const Json& paramObj, double strength);
    static Json scaleGradingWheel(const Json& wheelObj, double strength);
    static Json scaleSelectiveColor(const Json& selectiveObj, double strength);
    static Json scaleValue(const std::string& fieldId, const Json& value, double strength);

    static Json invertCurve(const Json& effectiveCurveObj, double strength, const Json& preserving);
    static Json invertParametric(const Json& effectiveParamObj, double strength, const Json& preserving);
    static Json invertGradingWheel(const Json& effectiveWheelObj, double strength, const Json& preserving);
    static Json invertSelectiveColor(const Json& effectiveSelectiveObj, double strength, const Json& preserving);

    static bool equivalent(const std::string& fieldId, const Json& a, const Json& b);
};

Json prepareTransferJson(const Json& payloadDoc, const Json& targetDoc);

Json captureTransferJson(const Json& requestDoc);

Json prepareHdrTransferJson(const Json& payloadDoc, const Json& targetDoc, bool cameraRaw);
Json legacyPayloadFromHdr(const TransferPayload& payload);
Json captureHdrBatchPayloadJson(const Json& requestDoc);

std::string formatHalfUp(double value, int minimumFractionDigits = 0, int maximumFractionDigits = 2, bool signedOutput = false);
Json summarizeTransferPayload(const TransferPayload& payload);

const std::vector<std::string>& allTransferFieldIds();
bool isHdrOnlyField(const std::string& fieldId);
bool isHdrRelativeField(const std::string& fieldId);
std::string fieldGroup(const std::string& fieldId);

}
