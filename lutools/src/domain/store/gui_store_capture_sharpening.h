#pragma once

#include "domain/store/gui_store_internal.h"
#include "sony2fuji/raw_processor.h"

#include <cstdint>
#include <optional>

namespace sony2fuji {
namespace store {

bool isValidStoreCaptureSharpening(const Json& node, bool allowPascal) noexcept;

bool parseStoreCaptureSharpening(
    const Json& node,
    bool allowPascal,
    CaptureSharpeningConfig& out) noexcept;

Json serializeStoreCaptureSharpening(const CaptureSharpeningConfig& cfg, bool pascalCase);

void canonicalizeAppleCaptureSharpening(Json& s);

void canonicalizeWindowsCaptureSharpening(const Json& inSettings, Json& s);

void canonicalizeAndroidCaptureSharpening(const Json& sIn, int64_t procVer, Json& s);

void writeWindowsFallbackCaptureSharpening(const Json& inSettings, Json& winSettings);

} // namespace store

namespace gui_store {

void parseAdjustmentsCaptureSharpening(
    const Json& adjustments,
    bool isRaster,
    ParsedAdjustments& out);

void applyNewStoreCaptureSharpening(
    const ParsedAdjustments& adj,
    Json& settings,
    bool pascalCase);

void validateNewStoreCaptureSharpening(const ParsedAdjustments& adj);

void mergeStoreCaptureSharpening(
    const ParsedAdjustments& adj,
    std::optional<int64_t> oldProcVer,
    std::optional<int64_t> newProcVer,
    Json& mergedSettings,
    bool pascalCase);

} // namespace gui_store
} // namespace sony2fuji
