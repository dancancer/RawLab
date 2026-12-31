#pragma once

#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/params_binary_tlv.h"
#include "nlohmann/json.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace sony2fuji {

struct RecipeOverlayValues {
    std::string id;
    double exposure = 0.0;
    double highlights = 0.0;
    double shadows = 0.0;
    double tint = 0.0;

    bool operator==(const RecipeOverlayValues& o) const noexcept {
        return id == o.id && exposure == o.exposure &&
               highlights == o.highlights && shadows == o.shadows && tint == o.tint;
    }
    bool operator!=(const RecipeOverlayValues& o) const noexcept { return !(*this == o); }
};

inline bool isMasterRecipeOverlayActive(const MasterRecipeWbConfig& cfg) noexcept {
    return cfg.active && cfg.stacksBase;
}

bool isValidMasterRecipeOverlay(const MasterRecipeWbConfig& cfg) noexcept;

void resolveMasterRecipeRasterWb(
    bool rasterInput,
    RenderWhiteBalanceMode baseMode,
    float baseTemp,
    float baseTint,
    const MasterRecipeWbConfig& recipe,
    bool& outActive,
    float& outTemp,
    float& outTint
) noexcept;

void applyMasterRecipeOverlayToRenderParams(
    const MasterRecipeWbConfig& recipe,
    bool rasterInput,
    RenderParams& params
) noexcept;

void applyMasterRecipeToneOverlay(
    const MasterRecipeWbConfig& recipe,
    float& highlights,
    float& shadows
) noexcept;

void parseMasterRecipeJson(
    const nlohmann::json& master,
    const std::string& path,
    MasterRecipeWbConfig& out
);

inline void appendMasterRecipeTlv(
    tlv::FrameBuilder& fb,
    const MasterRecipeWbConfig& cfg
) {
    const auto nz = [](float v) noexcept { return v == 0.0f ? 0.0f : v; };
    fb.addBool(tlv::Tag::MasterRecipeActive, cfg.active);
    fb.addF32(tlv::Tag::MasterRecipeStrength, cfg.strength);
    fb.addBool(tlv::Tag::MasterRecipeCustomWb, cfg.customWb);
    fb.addF32(tlv::Tag::MasterRecipeTempKelvin, cfg.temperatureKelvin);
    fb.addF32(tlv::Tag::MasterRecipeTint, cfg.tint);
    fb.addU32(tlv::Tag::MasterRecipeWbPolicy, static_cast<uint32_t>(cfg.uncalibratedFallback));
    if (cfg.stacksBase || cfg.exposureDeltaEv != 0.0f || cfg.highlightsDelta != 0.0f ||
        cfg.shadowsDelta != 0.0f || cfg.tintDelta != 0.0f) {
        fb.addBool(tlv::Tag::MasterRecipeStacksBase, cfg.stacksBase);
        fb.addF32(tlv::Tag::MasterRecipeExposureDeltaEv, nz(cfg.exposureDeltaEv));
        fb.addF32(tlv::Tag::MasterRecipeHighlightsDelta, nz(cfg.highlightsDelta));
        fb.addF32(tlv::Tag::MasterRecipeShadowsDelta, nz(cfg.shadowsDelta));
        fb.addF32(tlv::Tag::MasterRecipeTintDelta, nz(cfg.tintDelta));
    }
}

bool decodeMasterRecipeTlvTag(
    uint16_t tag,
    uint8_t valueType,
    bool isNull,
    const uint8_t* payload,
    uint32_t valueLen,
    MasterRecipeWbConfig& dst,
    const char*& outError
) noexcept;

RecipeOverlayValues parseRecipeOverlayStoreJson(
    const nlohmann::json& obj,
    const std::string& path,
    bool windowsPascalCase = false
);

nlohmann::json recipeOverlayToCanonicalJson(const RecipeOverlayValues& ov);
nlohmann::json recipeOverlayToWindowsJson(const RecipeOverlayValues& ov);

std::optional<nlohmann::json> canonicalizeWindowsRecipeOverlay(const nlohmann::json& winObj);
std::optional<nlohmann::json> buildWindowsRecipeOverlayFromCanonical(const nlohmann::json& canonObj);
void copyWindowsFallbackScalarsAndOverlay(const nlohmann::json& inSettings, nlohmann::json& winSettings);

void validateRecipeContextV6(const nlohmann::json& rc);
void enforceFinalStoreRecipeOverlay(
    nlohmann::json& finalSettings,
    const std::optional<std::string>& finalRecipeId,
    bool touchedRecipeOrOverlay,
    bool windowsPascalCase
);

}
