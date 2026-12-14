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

const char* exportColorSpaceName(ExportColorSpace cs) noexcept;
bool parseExportColorSpace(std::string_view name, ExportColorSpace& out) noexcept;
ColorSpace toColorSpace(ExportColorSpace cs) noexcept;
bool exportColorSpaceFromNative(sony2fuji_color_space native, ExportColorSpace& out) noexcept;
sony2fuji_color_space exportColorSpaceToNative(ExportColorSpace cs) noexcept;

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
