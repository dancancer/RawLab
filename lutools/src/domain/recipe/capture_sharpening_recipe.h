#pragma once

#include "sony2fuji/raw_processor.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

namespace sony2fuji {

struct CanonicalCameraDevelopment;
struct CanonicalEditState;
struct EditRecipe;

namespace tlv {
class FrameBuilder;
}

inline constexpr uint32_t kCaptureSharpeningFlagPresent = 1u << 0;
inline constexpr uint32_t kCaptureSharpeningFlagEnabled = 1u << 1;
inline constexpr uint32_t kCaptureSharpeningFlagRadiusAuto = 1u << 2;
inline constexpr uint32_t kCaptureSharpeningFlagRadiusManual = 1u << 3;
inline constexpr uint32_t kCaptureSharpeningFlagThresholdManual = 1u << 4;
inline constexpr uint32_t kCaptureSharpeningFlagAntiRinging = 1u << 5;
inline constexpr uint32_t kCaptureSharpeningFlagAllowedMask = 0x3Fu;

inline bool hasCaptureSharpeningConflict(
    bool rawDetail,
    const CaptureSharpeningConfig& cfg
) noexcept {
    return !rawDetail && !cfg.isLegacyV4Default() && cfg.enabled;
}

inline CaptureSharpeningConfig resolveEffectiveCaptureSharpening(
    bool rawDetail,
    const CaptureSharpeningConfig& cfg
) noexcept {
    CaptureSharpeningConfig out = cfg;
    if (!rawDetail && out.isLegacyV4Default()) {
        out.enabled = false;
    }
    return out;
}

CaptureSharpeningConfig parseCaptureSharpeningJson(
    const nlohmann::json& node,
    const std::string& path
);

nlohmann::json serializeCaptureSharpeningJson(const CaptureSharpeningConfig& cfg);

void parseSdrCaptureSharpeningJson(
    const nlohmann::json& root,
    const nlohmann::json* edits,
    bool allowCaptureSharpening,
    CanonicalEditState& parsed
);

void parseHdrCamDevCaptureSharpeningJson(
    const nlohmann::json& camera,
    const std::string& path,
    CanonicalCameraDevelopment& config
);

struct SerializedCaptureSharpeningDecision {
    CaptureSharpeningConfig effective{};
    bool requiresV27 = false;
    bool emitSimpleRawDetailOff = false;
};

SerializedCaptureSharpeningDecision validateCaptureSharpeningForSerialization(
    const EditRecipe& recipe
);

uint32_t encodeCaptureSharpeningFlags(const CaptureSharpeningConfig& cfg) noexcept;

bool applyCaptureSharpeningFlags(uint32_t flags, CaptureSharpeningConfig& cfg) noexcept;

void appendCaptureSharpeningTlv(
    tlv::FrameBuilder& fb,
    bool rawDetail,
    const CaptureSharpeningConfig& cfg,
    bool hdrCamDev
);

bool decodeCaptureSharpeningTlvTag(
    uint16_t tag,
    uint8_t valueType,
    bool isNull,
    const uint8_t* payload,
    uint32_t valueLen,
    bool hdrCamDev,
    bool sawRawDetail,
    bool& sawCsFlags,
    bool& rawDetail,
    CaptureSharpeningConfig& cfg,
    const char*& outError
) noexcept;

std::string captureSharpeningCacheSuffix(
    bool active,
    const CaptureSharpeningConfig& cfg
);

}
