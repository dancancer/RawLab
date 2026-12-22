#include "domain/recipe/capture_sharpening_recipe.h"

#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/params_binary_tlv.h"
#include "sony2fuji/edit_recipe.h"

#include <cmath>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace sony2fuji {
namespace {

using Json = nlohmann::json;

inline float normalizeZero(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

inline uint32_t readU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline float readF32LE(const uint8_t* p) noexcept {
    const uint32_t raw = readU32LE(p);
    float out = 0.0f;
    std::memcpy(&out, &raw, sizeof(out));
    return out;
}

float readBoundedFloat(
    const Json& object,
    const char* key,
    float fallback,
    double minVal,
    double maxVal,
    const std::string& path
) {
    if (!object.contains(key)) return fallback;
    const auto& value = object.at(key);
    if (!value.is_number() || value.is_boolean()) {
        throw std::invalid_argument(path + "." + key + " must be a number");
    }
    const double number = value.get<double>();
    if (!std::isfinite(number) || number < minVal || number > maxVal) {
        throw std::invalid_argument(path + "." + key + " is out of range");
    }
    return normalizeZero(static_cast<float>(number));
}

bool readStrictBool(
    const Json& object,
    const char* key,
    bool fallback,
    const std::string& path
) {
    if (!object.contains(key)) return fallback;
    const auto& value = object.at(key);
    if (!value.is_boolean()) {
        throw std::invalid_argument(path + "." + key + " must be a boolean");
    }
    return value.get<bool>();
}

int readStrictInt(
    const Json& object,
    const char* key,
    int fallback,
    int minVal,
    int maxVal,
    const std::string& path
) {
    if (!object.contains(key)) return fallback;
    const auto& value = object.at(key);
    if (!value.is_number_integer() || value.is_boolean()) {
        throw std::invalid_argument(path + "." + key + " must be an integer");
    }
    const int64_t raw = value.is_number_unsigned()
        ? static_cast<int64_t>(value.get<uint64_t>())
        : value.get<int64_t>();
    if ((value.is_number_unsigned() && value.get<uint64_t>() > static_cast<uint64_t>(maxVal)) ||
        raw < minVal || raw > maxVal) {
        throw std::invalid_argument(path + "." + key + " is out of range");
    }
    return static_cast<int>(raw);
}

const char* radiusModeName(CaptureSharpeningRadiusMode mode) noexcept {
    switch (mode) {
        case CaptureSharpeningRadiusMode::Auto: return "auto";
        case CaptureSharpeningRadiusMode::Manual: return "manual";
        case CaptureSharpeningRadiusMode::V4Legacy:
        default: return "v4_legacy";
    }
}

const char* thresholdModeName(CaptureSharpeningThresholdMode mode) noexcept {
    return mode == CaptureSharpeningThresholdMode::Manual ? "manual" : "auto";
}

uint32_t floatBits(float v) noexcept {
    const float norm = normalizeZero(v);
    uint32_t bits = 0;
    std::memcpy(&bits, &norm, sizeof(bits));
    return bits;
}

} // namespace

CaptureSharpeningConfig parseCaptureSharpeningJson(
    const Json& node,
    const std::string& path
) {
    if (!node.is_object()) {
        throw std::invalid_argument(path + " must be an object");
    }
    static const std::unordered_set<std::string> kAllowed = {
        "enabled", "radius_mode", "radius", "threshold_mode",
        "threshold", "iterations", "anti_ringing", "corner_boost"
    };
    for (const auto& [key, _] : node.items()) {
        if (kAllowed.find(key) == kAllowed.end()) {
            throw std::invalid_argument("Unknown field " + path + "." + key);
        }
    }

    CaptureSharpeningConfig cfg{};
    cfg.enabled = readStrictBool(node, "enabled", true, path);
    if (node.contains("radius_mode")) {
        const auto& rm = node.at("radius_mode");
        if (!rm.is_string()) {
            throw std::invalid_argument(path + ".radius_mode must be a string");
        }
        const auto s = rm.get<std::string>();
        if (s == "v4_legacy") cfg.radiusMode = CaptureSharpeningRadiusMode::V4Legacy;
        else if (s == "auto") cfg.radiusMode = CaptureSharpeningRadiusMode::Auto;
        else if (s == "manual") cfg.radiusMode = CaptureSharpeningRadiusMode::Manual;
        else throw std::invalid_argument(path + ".radius_mode must be v4_legacy, auto or manual");
    }
    cfg.radius = readBoundedFloat(node, "radius", 0.80f, 0.40, 1.50, path);
    if (node.contains("threshold_mode")) {
        const auto& tm = node.at("threshold_mode");
        if (!tm.is_string()) {
            throw std::invalid_argument(path + ".threshold_mode must be a string");
        }
        const auto s = tm.get<std::string>();
        if (s == "auto") cfg.thresholdMode = CaptureSharpeningThresholdMode::Auto;
        else if (s == "manual") cfg.thresholdMode = CaptureSharpeningThresholdMode::Manual;
        else throw std::invalid_argument(path + ".threshold_mode must be auto or manual");
    }
    cfg.threshold = readBoundedFloat(node, "threshold", 50.0f, 0.0, 100.0, path);
    cfg.iterations = readStrictInt(node, "iterations", 3, 1, 10, path);
    cfg.antiRinging = readStrictBool(node, "anti_ringing", true, path);
    cfg.cornerBoost = readBoundedFloat(node, "corner_boost", 0.0f, 0.0, 0.50, path);
    if (!cfg.isValid()) {
        throw std::invalid_argument(path + " is invalid");
    }
    return cfg;
}

Json serializeCaptureSharpeningJson(const CaptureSharpeningConfig& cfg) {
    return Json{
        {"enabled", cfg.enabled},
        {"radius_mode", radiusModeName(cfg.radiusMode)},
        {"radius", normalizeZero(cfg.radius)},
        {"threshold_mode", thresholdModeName(cfg.thresholdMode)},
        {"threshold", normalizeZero(cfg.threshold)},
        {"iterations", cfg.iterations},
        {"anti_ringing", cfg.antiRinging},
        {"corner_boost", normalizeZero(cfg.cornerBoost)}
    };
}

void parseSdrCaptureSharpeningJson(
    const Json& root,
    const Json* edits,
    bool allowCaptureSharpening,
    CanonicalEditState& parsed
) {
    const bool hasRawDetail = root.contains("raw_detail");
    if (hasRawDetail) {
        const auto& v = root.at("raw_detail");
        if (!v.is_string() || v.get<std::string>().empty()) {
            throw std::invalid_argument("raw_detail must be on or off");
        }
        const auto detail = v.get<std::string>();
        if (detail != "on" && detail != "off") {
            throw std::invalid_argument("raw_detail must be on or off");
        }
        if (!usesCaptureSharpening(parsed.processingVersion)) {
            throw std::invalid_argument("raw_detail requires processing version 4");
        }
        if (parsed.rasterInput) {
            throw std::invalid_argument("raw_detail requires a raw input");
        }
        parsed.rawDetail = (detail == "on");
    }
    parsed.captureSharpening = CaptureSharpeningConfig{};
    parsed.captureSharpening.enabled = parsed.rawDetail;

    if (allowCaptureSharpening && edits && edits->contains("capture_sharpening")) {
        if (!usesCaptureSharpening(parsed.processingVersion)) {
            throw std::invalid_argument("edits.capture_sharpening requires processing version 4");
        }
        if (parsed.rasterInput) {
            throw std::invalid_argument("edits.capture_sharpening requires a raw input");
        }
        const auto cs = parseCaptureSharpeningJson(
            edits->at("capture_sharpening"), "edits.capture_sharpening");
        if (hasRawDetail && parsed.rawDetail != cs.enabled) {
            throw std::invalid_argument("raw_detail conflicts with edits.capture_sharpening.enabled");
        }
        parsed.captureSharpening = cs;
        parsed.rawDetail = cs.enabled;
    }
}

void parseHdrCamDevCaptureSharpeningJson(
    const Json& camera,
    const std::string& path,
    CanonicalCameraDevelopment& config
) {
    const bool hasRawDetail = camera.contains("raw_detail");
    if (hasRawDetail) {
        const auto& v = camera.at("raw_detail");
        if (!v.is_string() || v.get<std::string>().empty()) {
            throw std::invalid_argument(path + ".raw_detail must be on or off");
        }
        const auto detail = v.get<std::string>();
        if (detail != "on" && detail != "off") {
            throw std::invalid_argument(path + ".raw_detail must be on or off");
        }
        if (!config.hasProcessingVersion || !usesCaptureSharpening(config.processingVersion)) {
            throw std::invalid_argument(path + ".raw_detail requires processing_version 4");
        }
        config.rawDetail = (detail == "on");
    }
    config.captureSharpening = CaptureSharpeningConfig{};
    config.captureSharpening.enabled = config.rawDetail;

    if (camera.contains("capture_sharpening")) {
        if (!config.hasProcessingVersion || !usesCaptureSharpening(config.processingVersion)) {
            throw std::invalid_argument(path + ".capture_sharpening requires processing_version 4");
        }
        const auto cs = parseCaptureSharpeningJson(
            camera.at("capture_sharpening"), path + ".capture_sharpening");
        if (hasRawDetail && config.rawDetail != cs.enabled) {
            throw std::invalid_argument(path + ".raw_detail conflicts with capture_sharpening.enabled");
        }
        config.captureSharpening = cs;
        config.rawDetail = cs.enabled;
    }
}

SerializedCaptureSharpeningDecision validateCaptureSharpeningForSerialization(
    const EditRecipe& recipe
) {
    if (hasCaptureSharpeningConflict(recipe.rawDetail, recipe.captureSharpening)) {
        throw std::invalid_argument("raw_detail conflicts with edits.capture_sharpening.enabled");
    }
    const CaptureSharpeningConfig cs =
        resolveEffectiveCaptureSharpening(recipe.rawDetail, recipe.captureSharpening);
    if (!cs.isValid()) {
        throw std::invalid_argument("Invalid edits.capture_sharpening configuration");
    }
    const bool simpleOff = cs.isLegacyV4SimpleOff();
    const bool requiresV27 = !cs.isLegacyV4Default() && !simpleOff;
    if (simpleOff) {
        if (recipe.processingVersion != SONY2FUJI_PROCESSING_FRONTEND_V4) {
            throw std::invalid_argument("raw_detail requires processing version 4");
        }
        if (recipe.rasterInput) {
            throw std::invalid_argument("raw_detail requires a raw input");
        }
        if (recipe.schemaVersion < 23) {
            throw std::invalid_argument("raw_detail requires schema_version 23");
        }
    } else if (requiresV27) {
        if (recipe.processingVersion != SONY2FUJI_PROCESSING_FRONTEND_V4) {
            throw std::invalid_argument("edits.capture_sharpening requires processing version 4");
        }
        if (recipe.rasterInput) {
            throw std::invalid_argument("edits.capture_sharpening requires a raw input");
        }
        if (recipe.schemaVersion < 27) {
            throw std::invalid_argument("edits.capture_sharpening requires schema_version 27");
        }
    }
    return {cs, requiresV27, simpleOff};
}

uint32_t encodeCaptureSharpeningFlags(const CaptureSharpeningConfig& cfg) noexcept {
    uint32_t flags = kCaptureSharpeningFlagPresent;
    if (cfg.enabled) flags |= kCaptureSharpeningFlagEnabled;
    if (cfg.radiusMode == CaptureSharpeningRadiusMode::Auto) {
        flags |= kCaptureSharpeningFlagRadiusAuto;
    } else if (cfg.radiusMode == CaptureSharpeningRadiusMode::Manual) {
        flags |= kCaptureSharpeningFlagRadiusManual;
    }
    if (cfg.thresholdMode == CaptureSharpeningThresholdMode::Manual) {
        flags |= kCaptureSharpeningFlagThresholdManual;
    }
    if (cfg.antiRinging) flags |= kCaptureSharpeningFlagAntiRinging;
    return flags;
}

bool applyCaptureSharpeningFlags(uint32_t flags, CaptureSharpeningConfig& cfg) noexcept {
    if ((flags & ~kCaptureSharpeningFlagAllowedMask) != 0u) return false;
    if ((flags & kCaptureSharpeningFlagPresent) == 0u) return false;
    const bool rAuto = (flags & kCaptureSharpeningFlagRadiusAuto) != 0u;
    const bool rManual = (flags & kCaptureSharpeningFlagRadiusManual) != 0u;
    if (rAuto && rManual) return false;
    cfg.enabled = (flags & kCaptureSharpeningFlagEnabled) != 0u;
    cfg.radiusMode = rAuto ? CaptureSharpeningRadiusMode::Auto
        : (rManual ? CaptureSharpeningRadiusMode::Manual : CaptureSharpeningRadiusMode::V4Legacy);
    cfg.thresholdMode = (flags & kCaptureSharpeningFlagThresholdManual) != 0u
        ? CaptureSharpeningThresholdMode::Manual
        : CaptureSharpeningThresholdMode::Auto;
    cfg.antiRinging = (flags & kCaptureSharpeningFlagAntiRinging) != 0u;
    return true;
}

void appendCaptureSharpeningTlv(
    tlv::FrameBuilder& fb,
    bool rawDetail,
    const CaptureSharpeningConfig& cfg,
    bool hdrCamDev
) {
    const CaptureSharpeningConfig effective = resolveEffectiveCaptureSharpening(rawDetail, cfg);
    if (effective.isLegacyV4Default()) return;
    if (effective.isLegacyV4SimpleOff()) {
        fb.addU32(hdrCamDev ? tlv::Tag::HdrCamDevRawDetail : tlv::Tag::RawDetail, 0u);
        return;
    }
    if (hdrCamDev) {
        fb.addU32(tlv::Tag::HdrCamDevCaptureSharpeningFlags, encodeCaptureSharpeningFlags(effective));
        fb.addF32(tlv::Tag::HdrCamDevCaptureSharpeningRadius, normalizeZero(effective.radius));
        fb.addF32(tlv::Tag::HdrCamDevCaptureSharpeningThreshold, normalizeZero(effective.threshold));
        fb.addU32(tlv::Tag::HdrCamDevCaptureSharpeningIterations, static_cast<uint32_t>(effective.iterations));
        fb.addF32(tlv::Tag::HdrCamDevCaptureSharpeningCornerBoost, normalizeZero(effective.cornerBoost));
    } else {
        fb.addU32(tlv::Tag::CaptureSharpeningFlags, encodeCaptureSharpeningFlags(effective));
        fb.addF32(tlv::Tag::CaptureSharpeningRadius, normalizeZero(effective.radius));
        fb.addF32(tlv::Tag::CaptureSharpeningThreshold, normalizeZero(effective.threshold));
        fb.addU32(tlv::Tag::CaptureSharpeningIterations, static_cast<uint32_t>(effective.iterations));
        fb.addF32(tlv::Tag::CaptureSharpeningCornerBoost, normalizeZero(effective.cornerBoost));
    }
}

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
) noexcept {
    const uint16_t base = hdrCamDev ? 0x0810u : 0x0015u;
    const uint16_t offset = static_cast<uint16_t>(tag - base);
    if (isNull || valueLen != 4u) {
        outError = "Invalid capture_sharpening TLV record";
        return false;
    }
    switch (offset) {
        case 0u: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::U32)) {
                outError = "Invalid capture_sharpening flags type";
                return false;
            }
            const uint32_t flags = readU32LE(payload);
            CaptureSharpeningConfig next = cfg;
            if (!applyCaptureSharpeningFlags(flags, next)) {
                outError = "Invalid capture_sharpening flags bitmask";
                return false;
            }
            if (sawRawDetail && rawDetail != next.enabled) {
                outError = "raw_detail conflicts with capture_sharpening flags";
                return false;
            }
            cfg = next;
            rawDetail = next.enabled;
            sawCsFlags = true;
            return true;
        }
        case 1u: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::F32)) {
                outError = "Invalid capture_sharpening radius type";
                return false;
            }
            const float v = readF32LE(payload);
            if (!std::isfinite(v) || v < 0.40f || v > 1.50f) {
                outError = "Out-of-range capture_sharpening radius";
                return false;
            }
            cfg.radius = normalizeZero(v);
            return true;
        }
        case 2u: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::F32)) {
                outError = "Invalid capture_sharpening threshold type";
                return false;
            }
            const float v = readF32LE(payload);
            if (!std::isfinite(v) || v < 0.0f || v > 100.0f) {
                outError = "Out-of-range capture_sharpening threshold";
                return false;
            }
            cfg.threshold = normalizeZero(v);
            return true;
        }
        case 3u: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::U32)) {
                outError = "Invalid capture_sharpening iterations type";
                return false;
            }
            const uint32_t v = readU32LE(payload);
            if (v < 1u || v > 10u) {
                outError = "Out-of-range capture_sharpening iterations";
                return false;
            }
            cfg.iterations = static_cast<int>(v);
            return true;
        }
        case 4u: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::F32)) {
                outError = "Invalid capture_sharpening corner_boost type";
                return false;
            }
            const float v = readF32LE(payload);
            if (!std::isfinite(v) || v < 0.0f || v > 0.50f) {
                outError = "Out-of-range capture_sharpening corner_boost";
                return false;
            }
            cfg.cornerBoost = normalizeZero(v);
            return true;
        }
        default:
            outError = "Unknown capture_sharpening TLV tag";
            return false;
    }
}

std::string captureSharpeningCacheSuffix(
    bool active,
    const CaptureSharpeningConfig& cfg
) {
    if (!active || !cfg.enabled) return {};
    if (cfg.isLegacyV4Default()) return ":detail-v1";
    std::ostringstream oss;
    oss << ":detail-v2:" << static_cast<int>(cfg.radiusMode)
        << ':' << floatBits(cfg.radius)
        << ':' << static_cast<int>(cfg.thresholdMode)
        << ':' << floatBits(cfg.threshold)
        << ':' << cfg.iterations
        << ':' << (cfg.antiRinging ? 1 : 0)
        << ':' << floatBits(cfg.cornerBoost);
    return oss.str();
}

}
