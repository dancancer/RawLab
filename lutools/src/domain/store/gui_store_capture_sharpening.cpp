#include "domain/store/gui_store_capture_sharpening.h"

#include "domain/recipe/capture_sharpening_recipe.h"
#include "domain/store/edit_store_internal.h"
#include "sony2fuji/processing_version.h"

#include <cmath>
#include <stdexcept>
#include <string>
#include <unordered_set>

namespace sony2fuji {
namespace store {
namespace {

using platform::StoreError;

const Json* findField(
    const Json& node,
    const char* camel,
    const char* pascal,
    const char* snake,
    bool allowPascal) {
    const bool hasCamel = node.contains(camel);
    const bool hasPascal = allowPascal && node.contains(pascal);
    const bool hasSnake = allowPascal && snake != nullptr && std::string(snake) != camel && node.contains(snake);
    const int count = (hasCamel ? 1 : 0) + (hasPascal ? 1 : 0) + (hasSnake ? 1 : 0);
    if (count > 1) return nullptr;
    if (hasCamel) return &node.at(camel);
    if (hasPascal) return &node.at(pascal);
    if (hasSnake) return &node.at(snake);
    return nullptr;
}

bool isAllowedStoreKey(const std::string& key, bool allowPascal) {
    static const std::unordered_set<std::string> kCamel = {
        "enabled", "radiusMode", "radius", "thresholdMode",
        "threshold", "iterations", "antiRinging", "cornerBoost",
    };
    static const std::unordered_set<std::string> kPascal = {
        "Enabled", "RadiusMode", "Radius", "ThresholdMode",
        "Threshold", "Iterations", "AntiRinging", "CornerBoost",
        "radius_mode", "threshold_mode", "anti_ringing", "corner_boost",
    };
    return kCamel.count(key) > 0 || (allowPascal && kPascal.count(key) > 0);
}

bool hasDuplicateCasePair(const Json& node, bool allowPascal) {
    if (!allowPascal) return false;
    static constexpr const char* kTriples[8][3] = {
        {"enabled", "Enabled", nullptr},
        {"radiusMode", "RadiusMode", "radius_mode"},
        {"radius", "Radius", nullptr},
        {"thresholdMode", "ThresholdMode", "threshold_mode"},
        {"threshold", "Threshold", nullptr},
        {"iterations", "Iterations", nullptr},
        {"antiRinging", "AntiRinging", "anti_ringing"},
        {"cornerBoost", "CornerBoost", "corner_boost"},
    };
    for (const auto& t : kTriples) {
        int hits = (node.contains(t[0]) ? 1 : 0) + (node.contains(t[1]) ? 1 : 0) +
                   (t[2] && node.contains(t[2]) ? 1 : 0);
        if (hits > 1) return true;
    }
    return false;
}

bool isV4Processing(const Json& settings, const char* procKey) {
    if (!settings.contains(procKey) || !settings.at(procKey).is_object()) return false;
    const Json& proc = settings.at(procKey);
    int64_t pv = 0;
    return proc.contains("version") && isStrictIntJson(proc.at("version"), pv) &&
        usesFrontEndV4(static_cast<ProcessingVersion>(pv));
}

} // namespace

bool parseStoreCaptureSharpening(
    const Json& node,
    bool allowPascal,
    CaptureSharpeningConfig& out) noexcept {
    if (!node.is_object() || hasDuplicateCasePair(node, allowPascal)) return false;
    for (const auto& kv : node.items()) {
        if (!isAllowedStoreKey(kv.key(), allowPascal)) return false;
    }
    CaptureSharpeningConfig cfg{};
    if (const Json* v = findField(node, "enabled", "Enabled", nullptr, allowPascal)) {
        if (!v->is_boolean()) return false;
        cfg.enabled = v->get<bool>();
    }
    if (const Json* v = findField(node, "radiusMode", "RadiusMode", "radius_mode", allowPascal)) {
        if (!v->is_string()) return false;
        const std::string mode = v->get<std::string>();
        if (mode == "v4_legacy") cfg.radiusMode = CaptureSharpeningRadiusMode::V4Legacy;
        else if (mode == "auto") cfg.radiusMode = CaptureSharpeningRadiusMode::Auto;
        else if (mode == "manual") cfg.radiusMode = CaptureSharpeningRadiusMode::Manual;
        else return false;
    }
    if (const Json* v = findField(node, "radius", "Radius", nullptr, allowPascal)) {
        if (!isFiniteNumberJson(*v)) return false;
        const double d = v->get<double>();
        if (d < 0.40 || d > 1.50) return false;
        cfg.radius = static_cast<float>(d);
    }
    if (const Json* v = findField(node, "thresholdMode", "ThresholdMode", "threshold_mode", allowPascal)) {
        if (!v->is_string()) return false;
        const std::string mode = v->get<std::string>();
        if (mode == "auto") cfg.thresholdMode = CaptureSharpeningThresholdMode::Auto;
        else if (mode == "manual") cfg.thresholdMode = CaptureSharpeningThresholdMode::Manual;
        else return false;
    }
    if (const Json* v = findField(node, "threshold", "Threshold", nullptr, allowPascal)) {
        if (!isFiniteNumberJson(*v)) return false;
        const double d = v->get<double>();
        if (d < 0.0 || d > 100.0) return false;
        cfg.threshold = static_cast<float>(d);
    }
    if (const Json* v = findField(node, "iterations", "Iterations", nullptr, allowPascal)) {
        int64_t iv = 0;
        if (!isStrictIntJson(*v, iv) || iv < 1 || iv > 10) return false;
        cfg.iterations = static_cast<int>(iv);
    }
    if (const Json* v = findField(node, "antiRinging", "AntiRinging", "anti_ringing", allowPascal)) {
        if (!v->is_boolean()) return false;
        cfg.antiRinging = v->get<bool>();
    }
    if (const Json* v = findField(node, "cornerBoost", "CornerBoost", "corner_boost", allowPascal)) {
        if (!isFiniteNumberJson(*v)) return false;
        const double d = v->get<double>();
        if (d < 0.0 || d > 0.50) return false;
        cfg.cornerBoost = static_cast<float>(d);
    }
    if (!cfg.isValid()) return false;
    out = cfg;
    return true;
}

bool isValidStoreCaptureSharpening(const Json& node, bool allowPascal) noexcept {
    if (node.is_null()) return true;
    CaptureSharpeningConfig parsed{};
    return parseStoreCaptureSharpening(node, allowPascal, parsed);
}

Json serializeStoreCaptureSharpening(const CaptureSharpeningConfig& cfg, bool pascalCase) {
    const char* radiusMode =
        cfg.radiusMode == CaptureSharpeningRadiusMode::Auto ? "auto" :
        (cfg.radiusMode == CaptureSharpeningRadiusMode::Manual ? "manual" : "v4_legacy");
    const char* thresholdMode =
        cfg.thresholdMode == CaptureSharpeningThresholdMode::Manual ? "manual" : "auto";
    const double radius = roundDigits(static_cast<double>(cfg.radius), 4);
    const double threshold = roundDigits(static_cast<double>(cfg.threshold), 4);
    const double cornerBoost = roundDigits(static_cast<double>(cfg.cornerBoost), 4);
    if (pascalCase) {
        return {
            {"Enabled", cfg.enabled},
            {"RadiusMode", radiusMode},
            {"Radius", radius},
            {"ThresholdMode", thresholdMode},
            {"Threshold", threshold},
            {"Iterations", cfg.iterations},
            {"AntiRinging", cfg.antiRinging},
            {"CornerBoost", cornerBoost},
        };
    }
    return {
        {"enabled", cfg.enabled},
        {"radiusMode", radiusMode},
        {"radius", radius},
        {"thresholdMode", thresholdMode},
        {"threshold", threshold},
        {"iterations", cfg.iterations},
        {"antiRinging", cfg.antiRinging},
        {"cornerBoost", cornerBoost},
    };
}

void canonicalizeAppleCaptureSharpening(Json& s) {
    const bool v4 = isV4Processing(s, "processing");
    if (!v4) {
        s.erase("rawDetail");
        s.erase("captureSharpening");
        return;
    }
    if (s.contains("captureSharpening")) {
        CaptureSharpeningConfig cfg{};
        if (s.at("captureSharpening").is_null() || !parseStoreCaptureSharpening(s.at("captureSharpening"), false, cfg)) {
            s.erase("captureSharpening");
        } else if (cfg.isLegacyV4Default()) {
            s.erase("captureSharpening");
            s.erase("rawDetail");
            return;
        } else if (cfg.isLegacyV4SimpleOff()) {
            s.erase("captureSharpening");
            s["rawDetail"] = false;
            return;
        } else {
            s["captureSharpening"] = serializeStoreCaptureSharpening(cfg, false);
            s.erase("rawDetail");
            return;
        }
    }
    if (s.contains("rawDetail") && s.at("rawDetail").is_boolean()) {
        if (s.at("rawDetail").get<bool>()) s.erase("rawDetail");
    }
}

void canonicalizeWindowsCaptureSharpening(const Json& inSettings, Json& s) {
    const bool isV4 = isV4Processing(inSettings, "Processing");
    if (!isV4) return;
    if (inSettings.contains("CaptureSharpening") && inSettings.at("CaptureSharpening").is_object()) {
        CaptureSharpeningConfig cfg{};
        if (parseStoreCaptureSharpening(inSettings.at("CaptureSharpening"), true, cfg)) {
            if (cfg.isLegacyV4SimpleOff()) {
                s["rawDetail"] = false;
            } else if (!cfg.isLegacyV4Default()) {
                s["captureSharpening"] = serializeStoreCaptureSharpening(cfg, false);
            }
            return;
        }
    }
    if (inSettings.contains("RawDetail") && inSettings.at("RawDetail").is_boolean() &&
        !inSettings.at("RawDetail").get<bool>()) {
        s["rawDetail"] = false;
    }
}

void canonicalizeAndroidCaptureSharpening(const Json& sIn, int64_t procVer, Json& s) {
    bool hasRawDetail = false;
    bool rawDetailVal = true;
    if (sIn.contains("rawDetail")) {
        if (!sIn.at("rawDetail").is_boolean()) {
            throw StoreError(6, "output_io_error", "Invalid rawDetail in Android structured settings");
        }
        hasRawDetail = true;
        rawDetailVal = sIn.at("rawDetail").get<bool>();
    }
    if (sIn.contains("captureSharpening") && !sIn.at("captureSharpening").is_null()) {
        CaptureSharpeningConfig cfg{};
        if (!parseStoreCaptureSharpening(sIn.at("captureSharpening"), false, cfg)) {
            throw StoreError(6, "output_io_error", "Invalid captureSharpening in Android structured settings");
        }
        if (hasRawDetail && rawDetailVal != cfg.enabled) {
            throw StoreError(6, "output_io_error", "Conflicting rawDetail and captureSharpening in Android structured settings");
        }
        if (usesFrontEndV4(static_cast<ProcessingVersion>(procVer))) {
            if (cfg.isLegacyV4SimpleOff()) s["rawDetail"] = false;
            else if (!cfg.isLegacyV4Default()) s["captureSharpening"] = serializeStoreCaptureSharpening(cfg, false);
        }
        return;
    }
    if (hasRawDetail && usesFrontEndV4(static_cast<ProcessingVersion>(procVer)) && !rawDetailVal) {
        s["rawDetail"] = false;
    }
}

void writeWindowsFallbackCaptureSharpening(const Json& inSettings, Json& winSettings) {
    if (inSettings.contains("captureSharpening") && inSettings.at("captureSharpening").is_object()) {
        CaptureSharpeningConfig cfg{};
        if (parseStoreCaptureSharpening(inSettings.at("captureSharpening"), false, cfg)) {
            if (cfg.isLegacyV4SimpleOff()) winSettings["RawDetail"] = false;
            else if (!cfg.isLegacyV4Default()) winSettings["CaptureSharpening"] = serializeStoreCaptureSharpening(cfg, true);
            return;
        }
    }
    if (inSettings.contains("rawDetail")) winSettings["RawDetail"] = inSettings.at("rawDetail");
}

} // namespace store

namespace gui_store {
namespace {

using platform::StoreError;

void writeStoreCaptureSharpeningFields(
    const CaptureSharpeningConfig& cfg,
    Json& settings,
    bool pascalCase) {
    const char* rawKey = pascalCase ? "RawDetail" : "rawDetail";
    const char* csKey = pascalCase ? "CaptureSharpening" : "captureSharpening";
    if (cfg.isLegacyV4Default()) {
        settings.erase(rawKey);
        settings.erase(csKey);
    } else if (cfg.isLegacyV4SimpleOff()) {
        settings.erase(csKey);
        settings[rawKey] = false;
    } else {
        settings.erase(rawKey);
        settings[csKey] = store::serializeStoreCaptureSharpening(cfg, pascalCase);
    }
}

} // namespace

void parseAdjustmentsCaptureSharpening(
    const Json& adjustments,
    bool isRaster,
    ParsedAdjustments& out) {
    const bool hasRawDetail = adjustments.contains("raw_detail");
    if (hasRawDetail) {
        const Json& detail = adjustments.at("raw_detail");
        if (detail.is_null()) {
            out.rawDetail = true;
        } else {
            if (!detail.is_string() || (detail.get<std::string>() != "on" && detail.get<std::string>() != "off")) {
                throw StoreError(2, "invalid_argument", "raw_detail must be on or off");
            }
            out.rawDetail = detail.get<std::string>() == "on";
        }
        if (!*out.rawDetail && (isRaster || (adjustments.contains("processing_version") &&
                !usesFrontEndV4(static_cast<ProcessingVersion>(out.procVer))))) {
            throw StoreError(2, "invalid_argument", "raw_detail off requires a RAW photo at processing_version >= 4");
        }
    }
    if (adjustments.contains("capture_sharpening")) {
        const Json& csNode = adjustments.at("capture_sharpening");
        if (csNode.is_null()) {
            if (hasRawDetail && !*out.rawDetail) {
                throw StoreError(2, "invalid_argument", "capture_sharpening null reset conflicts with raw_detail off");
            }
            out.captureSharpening = CaptureSharpeningConfig{};
            out.rawDetail = true;
            return;
        }
        CaptureSharpeningConfig cfg{};
        try {
            cfg = parseCaptureSharpeningJson(csNode, "adjustments.capture_sharpening");
        } catch (const std::invalid_argument& e) {
            throw StoreError(2, "invalid_argument", e.what());
        }
        if (hasRawDetail && *out.rawDetail != cfg.enabled) {
            throw StoreError(2, "invalid_argument", "capture_sharpening.enabled conflicts with raw_detail");
        }
        if (!cfg.isLegacyV4Default() && (isRaster || (adjustments.contains("processing_version") &&
                !usesFrontEndV4(static_cast<ProcessingVersion>(out.procVer))))) {
            throw StoreError(2, "invalid_argument", "capture_sharpening requires a RAW photo at processing_version >= 4");
        }
        out.captureSharpening = cfg;
        out.rawDetail = cfg.enabled;
    }
}

void applyNewStoreCaptureSharpening(
    const ParsedAdjustments& adj,
    Json& settings,
    bool pascalCase) {
    if (adj.captureSharpening.has_value()) {
        writeStoreCaptureSharpeningFields(*adj.captureSharpening, settings, pascalCase);
    } else if (adj.rawDetail.has_value() && !*adj.rawDetail) {
        settings[pascalCase ? "RawDetail" : "rawDetail"] = false;
    }
}

void validateNewStoreCaptureSharpening(const ParsedAdjustments& adj) {
    if (adj.captureSharpening.has_value() && !adj.captureSharpening->isLegacyV4Default() &&
        !usesFrontEndV4(static_cast<ProcessingVersion>(adj.procVer))) {
        throw StoreError(2, "invalid_argument", "capture_sharpening requires a RAW photo at processing_version >= 4");
    }
    if (adj.rawDetail.has_value() && !*adj.rawDetail &&
        !usesFrontEndV4(static_cast<ProcessingVersion>(adj.procVer))) {
        throw StoreError(2, "invalid_argument", "raw_detail off requires a RAW photo at processing_version >= 4");
    }
}

void mergeStoreCaptureSharpening(
    const ParsedAdjustments& adj,
    std::optional<int> oldProcVer,
    std::optional<int> newProcVer,
    Json& mergedSettings,
    bool pascalCase) {
    const char* rawKey = pascalCase ? "RawDetail" : "rawDetail";
    const char* csKey = pascalCase ? "CaptureSharpening" : "captureSharpening";
    const bool newIsV4 = newProcVer.has_value() && usesFrontEndV4(static_cast<ProcessingVersion>(*newProcVer));
    const bool oldIsV4 = oldProcVer.has_value() && usesFrontEndV4(static_cast<ProcessingVersion>(*oldProcVer));

    if (!oldIsV4 && !adj.rawDetail.has_value() && !adj.captureSharpening.has_value()) {
        mergedSettings.erase(rawKey);
        mergedSettings.erase(csKey);
    }
    if (adj.captureSharpening.has_value()) {
        if (!adj.captureSharpening->isLegacyV4Default() && !newIsV4) {
            throw StoreError(2, "invalid_argument", "capture_sharpening requires a RAW photo at processing_version >= 4");
        }
        writeStoreCaptureSharpeningFields(*adj.captureSharpening, mergedSettings, pascalCase);
        return;
    }
    if (adj.rawDetail.has_value()) {
        if (!*adj.rawDetail && !newIsV4) {
            throw StoreError(2, "invalid_argument", "raw_detail off requires a RAW photo at processing_version >= 4");
        }
        if (mergedSettings.contains(csKey) && mergedSettings.at(csKey).is_object()) {
            CaptureSharpeningConfig existing{};
            if (store::parseStoreCaptureSharpening(mergedSettings.at(csKey), pascalCase, existing)) {
                existing.enabled = *adj.rawDetail;
                if (newIsV4) {
                    writeStoreCaptureSharpeningFields(existing, mergedSettings, pascalCase);
                } else {
                    mergedSettings.erase(rawKey);
                    mergedSettings.erase(csKey);
                }
                return;
            }
        }
        if (*adj.rawDetail) mergedSettings.erase(rawKey);
        else mergedSettings[rawKey] = false;
        return;
    }
    if (!newIsV4) {
        mergedSettings.erase(rawKey);
        mergedSettings.erase(csKey);
    }
}

} // namespace gui_store
} // namespace sony2fuji
