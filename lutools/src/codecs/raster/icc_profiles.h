#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct tiff;
typedef struct tiff TIFF;
struct jpeg_compress_struct;
struct spng_ctx;

namespace sony2fuji {

enum class ExportColorSpace : uint32_t {
    sRGB = 0,
    DisplayP3 = 1,
    AdobeRGB = 2,
    ProPhotoRGB = 3
};

inline constexpr bool validExportColorSpace(ExportColorSpace cs) noexcept {
    return cs == ExportColorSpace::sRGB || cs == ExportColorSpace::DisplayP3 ||
           cs == ExportColorSpace::AdobeRGB || cs == ExportColorSpace::ProPhotoRGB;
}

inline const char* exportColorSpaceName(ExportColorSpace cs) noexcept {
    switch (cs) {
        case ExportColorSpace::sRGB: return "srgb";
        case ExportColorSpace::DisplayP3: return "display_p3";
        case ExportColorSpace::AdobeRGB: return "adobe_rgb";
        case ExportColorSpace::ProPhotoRGB: return "prophoto_rgb";
    }
    return "srgb";
}

inline bool parseExportColorSpace(std::string_view name, ExportColorSpace& out) noexcept {
    if (name == "srgb") {
        out = ExportColorSpace::sRGB;
        return true;
    }
    if (name == "display_p3") {
        out = ExportColorSpace::DisplayP3;
        return true;
    }
    if (name == "adobe_rgb") {
        out = ExportColorSpace::AdobeRGB;
        return true;
    }
    if (name == "prophoto_rgb") {
        out = ExportColorSpace::ProPhotoRGB;
        return true;
    }
    return false;
}

inline ColorSpace toColorSpace(ExportColorSpace cs) noexcept {
    switch (cs) {
        case ExportColorSpace::sRGB: return ColorSpace::sRGB;
        case ExportColorSpace::DisplayP3: return ColorSpace::DisplayP3;
        case ExportColorSpace::AdobeRGB: return ColorSpace::AdobeRGB;
        case ExportColorSpace::ProPhotoRGB: return ColorSpace::ProPhotoRGB;
    }
    return ColorSpace::sRGB;
}

inline bool exportColorSpaceFromNative(sony2fuji_color_space native, ExportColorSpace& out) noexcept {
    switch (native) {
        case SONY2FUJI_COLOR_SRGB:
            out = ExportColorSpace::sRGB;
            return true;
        case SONY2FUJI_COLOR_DISPLAY_P3:
            out = ExportColorSpace::DisplayP3;
            return true;
        case SONY2FUJI_COLOR_ADOBE_RGB:
            out = ExportColorSpace::AdobeRGB;
            return true;
        case SONY2FUJI_COLOR_PROPHOTO_RGB:
            out = ExportColorSpace::ProPhotoRGB;
            return true;
        default:
            return false;
    }
}

inline sony2fuji_color_space exportColorSpaceToNative(ExportColorSpace cs) noexcept {
    switch (cs) {
        case ExportColorSpace::sRGB: return SONY2FUJI_COLOR_SRGB;
        case ExportColorSpace::DisplayP3: return SONY2FUJI_COLOR_DISPLAY_P3;
        case ExportColorSpace::AdobeRGB: return SONY2FUJI_COLOR_ADOBE_RGB;
        case ExportColorSpace::ProPhotoRGB: return SONY2FUJI_COLOR_PROPHOTO_RGB;
    }
    return SONY2FUJI_COLOR_SRGB;
}

// Returns encoded ICC profile bytes for the requested export gamut.
// On Apple targets uses CoreGraphics system profiles; on non-Apple targets uses
// LittleCMS with a fixed UTC creation timestamp so output bytes are deterministic.
std::vector<uint8_t> iccProfileBytes(ExportColorSpace cs);

// Container embedding helpers (JPEG APP2, PNG iCCP/sRGB mutual exclusion, TIFF tag 34675).
// Note: libspng retains `iccp.profile` until `spng_encode_image` finishes, so `iccStorage`
// must remain alive in the caller through image encoding.
bool writeJpegIccProfile(jpeg_compress_struct* cinfo, ExportColorSpace cs, std::string* error = nullptr);
bool applyPngColorProfile(
    spng_ctx* ctx,
    ExportColorSpace cs,
    std::vector<uint8_t>& iccStorage,
    const std::vector<uint8_t>* customIcc = nullptr,
    const char* customProfileName = nullptr,
    std::string* error = nullptr);
bool appendTiffIccProfile(TIFF* tif, ExportColorSpace cs, std::string* error = nullptr);

} // namespace sony2fuji
