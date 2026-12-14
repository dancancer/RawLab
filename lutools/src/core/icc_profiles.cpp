#include "core/icc_profiles.h"

#include <jpeglib.h>
#include <spng.h>
#include <tiffio.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#else
#include <lcms2.h>
#endif

namespace sony2fuji {

const char* exportColorSpaceName(ExportColorSpace cs) noexcept {
    switch (cs) {
        case ExportColorSpace::sRGB: return "srgb";
        case ExportColorSpace::DisplayP3: return "display_p3";
        case ExportColorSpace::AdobeRGB: return "adobe_rgb";
        case ExportColorSpace::ProPhotoRGB: return "prophoto_rgb";
    }
    return "srgb";
}

bool parseExportColorSpace(std::string_view name, ExportColorSpace& out) noexcept {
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

ColorSpace toColorSpace(ExportColorSpace cs) noexcept {
    switch (cs) {
        case ExportColorSpace::sRGB: return ColorSpace::sRGB;
        case ExportColorSpace::DisplayP3: return ColorSpace::DisplayP3;
        case ExportColorSpace::AdobeRGB: return ColorSpace::AdobeRGB;
        case ExportColorSpace::ProPhotoRGB: return ColorSpace::ProPhotoRGB;
    }
    return ColorSpace::sRGB;
}

bool exportColorSpaceFromNative(sony2fuji_color_space native, ExportColorSpace& out) noexcept {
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

sony2fuji_color_space exportColorSpaceToNative(ExportColorSpace cs) noexcept {
    switch (cs) {
        case ExportColorSpace::sRGB: return SONY2FUJI_COLOR_SRGB;
        case ExportColorSpace::DisplayP3: return SONY2FUJI_COLOR_DISPLAY_P3;
        case ExportColorSpace::AdobeRGB: return SONY2FUJI_COLOR_ADOBE_RGB;
        case ExportColorSpace::ProPhotoRGB: return SONY2FUJI_COLOR_PROPHOTO_RGB;
    }
    return SONY2FUJI_COLOR_SRGB;
}

namespace {

#if !defined(__APPLE__)
void setAsciiMlucTag(cmsHPROFILE profile, cmsTagSignature sig, const char* text) {
    cmsMLU* mlu = cmsMLUalloc(nullptr, 1);
    if (!mlu) return;
    if (cmsMLUsetASCII(mlu, "en", "US", text)) {
        cmsWriteTag(profile, sig, mlu);
    }
    cmsMLUfree(mlu);
}

std::vector<uint8_t> serializeLcmsProfile(cmsHPROFILE profile, const char* description) {
    if (!profile) return {};
    cmsSetHeaderRenderingIntent(profile, INTENT_PERCEPTUAL);
    if (description) {
        setAsciiMlucTag(profile, cmsSigProfileDescriptionTag, description);
    }
    cmsUInt32Number size = 0;
    if (!cmsSaveProfileToMem(profile, nullptr, &size) || size == 0) {
        cmsCloseProfile(profile);
        return {};
    }
    std::vector<uint8_t> bytes(size);
    if (!cmsSaveProfileToMem(profile, bytes.data(), &size)) {
        cmsCloseProfile(profile);
        return {};
    }
    bytes.resize(size);
    cmsCloseProfile(profile);
    // Stamp deterministic UTC 2026-01-01 00:00:00 creation timestamp in ICC header bytes 24..35
    // (cmsSetHeaderCreationDateTime is unavailable in some LittleCMS builds / Windows SDKs).
    if (bytes.size() >= 128 && std::memcmp(bytes.data() + 36, "acsp", 4) == 0) {
        static constexpr uint8_t kFixedUtcDate[12] = {
            0x07, 0xEA, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
        std::memcpy(bytes.data() + 24, kFixedUtcDate, sizeof(kFixedUtcDate));
    }
    return bytes;
}

std::vector<uint8_t> buildNonAppleIccProfile(ExportColorSpace cs) {
    static constexpr cmsCIExyY kD65{0.3127, 0.3290, 1.0};
    static constexpr cmsCIExyY kD50{0.34567, 0.35850, 1.0};

    if (cs == ExportColorSpace::sRGB) {
        cmsHPROFILE profile = cmsCreate_sRGBProfile();
        return serializeLcmsProfile(profile, nullptr);
    }

    cmsHPROFILE profile = nullptr;
    const char* description = nullptr;
    if (cs == ExportColorSpace::DisplayP3) {
        static constexpr cmsCIExyYTRIPLE kDisplayP3Primaries{
            {0.680, 0.320, 1.0},
            {0.265, 0.690, 1.0},
            {0.150, 0.060, 1.0}
        };
        static constexpr cmsFloat64Number kSrgbParams[5] = {
            2.4,
            1.0 / 1.055,
            0.055 / 1.055,
            1.0 / 12.92,
            0.04045
        };
        cmsToneCurve* trc = cmsBuildParametricToneCurve(nullptr, 4, kSrgbParams);
        if (trc) {
            cmsToneCurve* curves[3] = {trc, trc, trc};
            profile = cmsCreateRGBProfile(&kD65, &kDisplayP3Primaries, curves);
            cmsFreeToneCurve(trc);
        }
        description = "Display P3";
    } else if (cs == ExportColorSpace::AdobeRGB) {
        static constexpr cmsCIExyYTRIPLE kAdobeRgbPrimaries{
            {0.6400, 0.3300, 1.0},
            {0.2100, 0.7100, 1.0},
            {0.1500, 0.0600, 1.0}
        };
        cmsToneCurve* trc = cmsBuildGamma(nullptr, 563.0 / 256.0);
        if (trc) {
            cmsToneCurve* curves[3] = {trc, trc, trc};
            profile = cmsCreateRGBProfile(&kD65, &kAdobeRgbPrimaries, curves);
            cmsFreeToneCurve(trc);
        }
        description = "Adobe RGB (1998)";
    } else if (cs == ExportColorSpace::ProPhotoRGB) {
        static constexpr cmsCIExyYTRIPLE kProPhotoPrimaries{
            {0.7347, 0.2653, 1.0},
            {0.1596, 0.8404, 1.0},
            {0.0366, 0.0001, 1.0}
        };
        static constexpr cmsFloat64Number kRommParams[5] = {
            1.8,
            1.0,
            0.0,
            1.0 / 16.0,
            1.0 / 32.0
        };
        cmsToneCurve* trc = cmsBuildParametricToneCurve(nullptr, 4, kRommParams);
        if (trc) {
            cmsToneCurve* curves[3] = {trc, trc, trc};
            profile = cmsCreateRGBProfile(&kD50, &kProPhotoPrimaries, curves);
            cmsFreeToneCurve(trc);
        }
        description = "ProPhoto RGB";
    }

    return serializeLcmsProfile(profile, description);
}
#endif

} // namespace

std::vector<uint8_t> iccProfileBytes(ExportColorSpace cs) {
#if defined(__APPLE__)
    CFStringRef name = nullptr;
    switch (cs) {
        case ExportColorSpace::sRGB: name = kCGColorSpaceSRGB; break;
        case ExportColorSpace::DisplayP3: name = kCGColorSpaceDisplayP3; break;
        case ExportColorSpace::AdobeRGB: name = kCGColorSpaceAdobeRGB1998; break;
        case ExportColorSpace::ProPhotoRGB: name = kCGColorSpaceROMMRGB; break;
    }
    if (!name) return {};
    CGColorSpaceRef space = CGColorSpaceCreateWithName(name);
    if (!space) return {};
    CFDataRef data = CGColorSpaceCopyICCData(space);
    CGColorSpaceRelease(space);
    if (!data) return {};
    const CFIndex length = CFDataGetLength(data);
    std::vector<uint8_t> bytes;
    if (length > 0) {
        const UInt8* ptr = CFDataGetBytePtr(data);
        bytes.assign(ptr, ptr + length);
    }
    CFRelease(data);
    return bytes;
#else
    return buildNonAppleIccProfile(cs);
#endif
}

bool writeJpegIccProfile(jpeg_compress_struct* cinfo, ExportColorSpace cs, std::string* error) {
    if (!cinfo) {
        if (error) *error = "Null JPEG compression state";
        return false;
    }
    const auto icc = iccProfileBytes(cs);
    if (icc.empty()) {
        if (error) *error = std::string("Failed to build ICC profile for ") + exportColorSpaceName(cs);
        return false;
    }
    jpeg_write_icc_profile(cinfo, icc.data(), static_cast<unsigned int>(icc.size()));
    return true;
}

bool applyPngColorProfile(
    spng_ctx* ctx,
    ExportColorSpace cs,
    std::vector<uint8_t>& iccStorage,
    const std::vector<uint8_t>* customIcc,
    const char* customProfileName,
    std::string* error
) {
    if (!ctx) {
        if (error) *error = "Null PNG encoder context";
        return false;
    }

    const bool hasCustomIcc = (customIcc != nullptr && !customIcc->empty());
    if (hasCustomIcc || cs != ExportColorSpace::sRGB) {
        if (hasCustomIcc) {
            iccStorage = *customIcc;
        } else {
            iccStorage = iccProfileBytes(cs);
            if (iccStorage.empty()) {
                if (error) *error = std::string("Failed to build ICC profile for ") + exportColorSpaceName(cs);
                return false;
            }
        }
        struct spng_iccp iccp{};
        const char* name = (hasCustomIcc && customProfileName && *customProfileName)
            ? customProfileName
            : (hasCustomIcc ? "ICC Profile" : exportColorSpaceName(cs));
        const size_t nameLen = std::min<size_t>(std::strlen(name), sizeof(iccp.profile_name) - 1u);
        std::memcpy(iccp.profile_name, name, nameLen);
        iccp.profile_name[nameLen] = '\0';
        iccp.profile_len = iccStorage.size();
        iccp.profile = reinterpret_cast<char*>(iccStorage.data());
        if (int err = spng_set_iccp(ctx, &iccp); err != 0) {
            if (error) *error = std::string("Failed to set PNG ICC profile: ") + spng_strerror(err);
            return false;
        }
        return true;
    }

    iccStorage.clear();
    if (int err = spng_set_srgb(ctx, 0); err != 0) {
        if (error) *error = std::string("Failed to set PNG sRGB chunk: ") + spng_strerror(err);
        return false;
    }
    return true;
}

bool appendTiffIccProfile(TIFF* tif, ExportColorSpace cs, std::string* error) {
    if (!tif) {
        if (error) *error = "Null TIFF handle";
        return false;
    }
    const auto icc = iccProfileBytes(cs);
    if (icc.empty()) {
        if (error) *error = std::string("Failed to build ICC profile for ") + exportColorSpaceName(cs);
        return false;
    }
    if (TIFFSetField(tif, TIFFTAG_ICCPROFILE, static_cast<uint32_t>(icc.size()), icc.data()) != 1) {
        if (error) *error = "Failed to set TIFF ICC profile tag (34675)";
        return false;
    }
    return true;
}

} // namespace sony2fuji
