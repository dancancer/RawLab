#include "test_harness.h"

#include "codecs/raster/icc_profiles.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/common.h"
#include "sony2fuji/raw_processor.h"

#include <spng.h>
#include <tiffio.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using rawlab::test::require;
using namespace sony2fuji;

uint32_t readBE32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

uint16_t readBE16(const uint8_t* p) {
    return static_cast<uint16_t>((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}

struct TempDir {
    fs::path path;
    TempDir() {
        const fs::path base = fs::temp_directory_path();
        for (int i = 0; i < 64; ++i) {
            const fs::path cand = base / ("rawlab_icc_profiles_test_" + std::to_string(i));
            std::error_code ec;
            if (fs::create_directory(cand, ec)) {
                path = cand;
                return;
            }
        }
        require(false, "failed to create temp dir", __FILE__, __LINE__);
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

std::vector<uint8_t> readAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    require(in.good(), "failed to read file", __FILE__, __LINE__);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
}

void verifyValidRgbIccProfile(const std::vector<uint8_t>& icc, const char* label) {
    require(icc.size() >= 132, std::string(label) + ": ICC too small", __FILE__, __LINE__);
    require(readBE32(icc.data()) == icc.size(), std::string(label) + ": ICC header length mismatch", __FILE__, __LINE__);
    require(std::memcmp(icc.data() + 12, "mntr", 4) == 0, std::string(label) + ": expected mntr class", __FILE__, __LINE__);
    require(std::memcmp(icc.data() + 16, "RGB ", 4) == 0, std::string(label) + ": expected RGB data space", __FILE__, __LINE__);
    require(std::memcmp(icc.data() + 20, "XYZ ", 4) == 0, std::string(label) + ": expected XYZ PCS", __FILE__, __LINE__);
    require(std::memcmp(icc.data() + 36, "acsp", 4) == 0, std::string(label) + ": expected acsp signature", __FILE__, __LINE__);
    const uint32_t tagCount = readBE32(icc.data() + 128);
    require(tagCount >= 6 && 132 + size_t(tagCount) * 12 <= icc.size(),
            std::string(label) + ": invalid ICC tag table", __FILE__, __LINE__);
    bool hasR = false, hasG = false, hasB = false, hasRTrc = false, hasGTrc = false, hasBTrc = false;
    for (uint32_t i = 0; i < tagCount; ++i) {
        const uint8_t* entry = icc.data() + 132 + size_t(i) * 12;
        if (std::memcmp(entry, "rXYZ", 4) == 0) hasR = true;
        if (std::memcmp(entry, "gXYZ", 4) == 0) hasG = true;
        if (std::memcmp(entry, "bXYZ", 4) == 0) hasB = true;
        if (std::memcmp(entry, "rTRC", 4) == 0) hasRTrc = true;
        if (std::memcmp(entry, "gTRC", 4) == 0) hasGTrc = true;
        if (std::memcmp(entry, "bTRC", 4) == 0) hasBTrc = true;
    }
    require(hasR && hasG && hasB && hasRTrc && hasGTrc && hasBTrc,
            std::string(label) + ": missing required RGB matrix/TRC tags", __FILE__, __LINE__);
}

void testAllFourGamutsValidAndDeterministic() {
    const std::array<ExportColorSpace, 4> spaces = {
        ExportColorSpace::sRGB,
        ExportColorSpace::DisplayP3,
        ExportColorSpace::AdobeRGB,
        ExportColorSpace::ProPhotoRGB
    };

    std::vector<std::vector<uint8_t>> profiles;
    for (ExportColorSpace cs : spaces) {
        const std::vector<uint8_t> first = iccProfileBytes(cs);
        const std::vector<uint8_t> second = iccProfileBytes(cs);
        verifyValidRgbIccProfile(first, exportColorSpaceName(cs));
        require(first == second,
                std::string("ICC profile must be deterministic for ") + exportColorSpaceName(cs),
                __FILE__, __LINE__);
#if !defined(__APPLE__)
        static constexpr uint8_t kExpectedUtc2026[12] = {
            0x07, 0xEA, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
        require(std::memcmp(first.data() + 24, kExpectedUtc2026, sizeof(kExpectedUtc2026)) == 0,
                "Non-Apple ICC must stamp fixed 2026-01-01 UTC creation date", __FILE__, __LINE__);
#endif
        profiles.push_back(first);
    }

    for (size_t i = 0; i < profiles.size(); ++i) {
        for (size_t j = i + 1; j < profiles.size(); ++j) {
            require(profiles[i] != profiles[j],
                    "Distinct ExportColorSpace values must produce distinct ICC profiles",
                    __FILE__, __LINE__);
        }
    }
}

void testColorConverterDisplayP3() {
    const auto srgbToP3 = ColorConverter::getConversionMatrix(ColorSpace::sRGB, ColorSpace::DisplayP3);
    const auto p3ToSrgb = ColorConverter::getConversionMatrix(ColorSpace::DisplayP3, ColorSpace::sRGB);
    auto mul3x3 = [](const ColorConverter::Matrix3x3& m, const std::array<float, 3>& v) {
        return std::array<float, 3>{
            m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2],
            m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
            m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2]
        };
    };

    // Neutral white must remain neutral (1,1,1) -> (1,1,1).
    const auto whiteP3 = mul3x3(srgbToP3, {1.0f, 1.0f, 1.0f});
    require(std::abs(whiteP3[0] - 1.0f) < 1e-4f &&
            std::abs(whiteP3[1] - 1.0f) < 1e-4f &&
            std::abs(whiteP3[2] - 1.0f) < 1e-4f,
            "sRGB -> DisplayP3 must preserve D65 white", __FILE__, __LINE__);

    // Pure sRGB red must become less saturated in wider Display P3 (r < 1, g > 0).
    const auto redP3 = mul3x3(srgbToP3, {1.0f, 0.0f, 0.0f});
    require(redP3[0] > 0.75f && redP3[0] < 0.90f && redP3[1] > 0.01f && redP3[1] < 0.10f,
            "sRGB red inside Display P3 should map inside P3 gamut", __FILE__, __LINE__);

    // Roundtrip sRGB -> DisplayP3 -> sRGB must recover input within float precision.
    const auto roundtrip = mul3x3(p3ToSrgb, redP3);
    require(std::abs(roundtrip[0] - 1.0f) < 1e-4f &&
            std::abs(roundtrip[1]) < 1e-4f &&
            std::abs(roundtrip[2]) < 1e-4f,
            "sRGB <-> DisplayP3 matrix roundtrip failed", __FILE__, __LINE__);
}

std::array<double, 3> readIccXyzTag(const std::vector<uint8_t>& icc, const char sig[4]) {
    const uint32_t tagCount = readBE32(icc.data() + 128);
    for (uint32_t i = 0; i < tagCount; ++i) {
        const uint8_t* entry = icc.data() + 132 + size_t(i) * 12;
        if (std::memcmp(entry, sig, 4) == 0) {
            const uint32_t off = readBE32(entry + 4);
            const uint32_t sz = readBE32(entry + 8);
            require(off + sz <= icc.size() && sz >= 20, "invalid XYZ tag bounds", __FILE__, __LINE__);
            require(std::memcmp(icc.data() + off, "XYZ ", 4) == 0, "expected XYZ type", __FILE__, __LINE__);
            auto readS15F16 = [&](size_t p) {
                const uint32_t raw = readBE32(icc.data() + p);
                return double(static_cast<int32_t>(raw)) / 65536.0;
            };
            return {readS15F16(off + 8), readS15F16(off + 12), readS15F16(off + 16)};
        }
    }
    require(false, std::string("missing ICC tag ") + sig, __FILE__, __LINE__);
    return {};
}

double evalIccTrc(const std::vector<uint8_t>& icc, const char sig[4], double x) {
    const uint32_t tagCount = readBE32(icc.data() + 128);
    for (uint32_t i = 0; i < tagCount; ++i) {
        const uint8_t* entry = icc.data() + 132 + size_t(i) * 12;
        if (std::memcmp(entry, sig, 4) == 0) {
            const uint32_t off = readBE32(entry + 4);
            const uint32_t sz = readBE32(entry + 8);
            require(off + sz <= icc.size() && sz >= 12, "invalid TRC tag bounds", __FILE__, __LINE__);
            if (std::memcmp(icc.data() + off, "curv", 4) == 0) {
                const uint32_t count = readBE32(icc.data() + off + 8);
                if (count == 0) return x;
                if (count == 1) {
                    const double gamma = double(readBE16(icc.data() + off + 12)) / 256.0;
                    return std::pow(x, gamma);
                }
                const double pos = x * double(count - 1);
                const uint32_t idx = std::min(static_cast<uint32_t>(pos), count - 2);
                const double frac = pos - double(idx);
                const double y0 = double(readBE16(icc.data() + off + 12 + size_t(idx) * 2)) / 65535.0;
                const double y1 = double(readBE16(icc.data() + off + 12 + size_t(idx + 1) * 2)) / 65535.0;
                return y0 + (y1 - y0) * frac;
            }
            if (std::memcmp(icc.data() + off, "para", 4) == 0) {
                const uint16_t funcType = readBE16(icc.data() + off + 8);
                auto param = [&](size_t idx) {
                    const uint32_t raw = readBE32(icc.data() + off + 12 + idx * 4);
                    return double(static_cast<int32_t>(raw)) / 65536.0;
                };
                if (funcType == 0) {
                    return std::pow(x, param(0));
                }
                if (funcType == 3) {
                    const double g = param(0), a = param(1), b = param(2), c = param(3), d = param(4);
                    return x >= d ? std::pow(a * x + b, g) : c * x;
                }
            }
            require(false, "unsupported TRC tag type", __FILE__, __LINE__);
        }
    }
    require(false, std::string("missing ICC TRC tag ") + sig, __FILE__, __LINE__);
    return 0.0;
}

void testIccMatrixAndTrcParityWithColorConverter() {
    auto readMatrixD50 = [&](ExportColorSpace ecs) {
        const auto icc = iccProfileBytes(ecs);
        const auto r = readIccXyzTag(icc, "rXYZ");
        const auto g = readIccXyzTag(icc, "gXYZ");
        const auto b = readIccXyzTag(icc, "bXYZ");
        // Verify ICC primaries in D50 PCS sum to ICC D50 PCS white point (0.9642, 1.0000, 0.8249)
        // (note: Apple v2 system profiles store media D65 in wtpt rather than D50 PCS).
        constexpr double kIccD50[3] = {0.9642, 1.0000, 0.8249};
        for (int row = 0; row < 3; ++row) {
            const double sum = r[row] + g[row] + b[row];
            require(std::abs(sum - kIccD50[row]) < 5e-4,
                    std::string("ICC D50 sum mismatch for ") + exportColorSpaceName(ecs) +
                        " sum=" + std::to_string(sum),
                    __FILE__, __LINE__);
        }
        ColorConverter::Matrix3x3 m{};
        for (int row = 0; row < 3; ++row) {
            m[row][0] = static_cast<float>(r[row]);
            m[row][1] = static_cast<float>(g[row]);
            m[row][2] = static_cast<float>(b[row]);
        }
        return m;
    };

    const auto invSrgbD50 = ColorConverter::invertMatrix(readMatrixD50(ExportColorSpace::sRGB));
    auto checkGamutMatrix = [&](ExportColorSpace ecs, ColorSpace cs) {
        const auto iccCsToSrgb = ColorConverter::multiplyMatrices(invSrgbD50, readMatrixD50(ecs));
        const auto expectedCsToSrgb = ColorConverter::getConversionMatrix(cs, ColorSpace::sRGB);
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                const double diff = std::abs(double(iccCsToSrgb[row][col]) - double(expectedCsToSrgb[row][col]));
                require(diff < 5e-4,
                        std::string("ICC matrix parity failed for ") + exportColorSpaceName(ecs) +
                            " diff=" + std::to_string(diff),
                        __FILE__, __LINE__);
            }
        }
    };

    checkGamutMatrix(ExportColorSpace::sRGB, ColorSpace::sRGB);
    checkGamutMatrix(ExportColorSpace::DisplayP3, ColorSpace::DisplayP3);
    checkGamutMatrix(ExportColorSpace::AdobeRGB, ColorSpace::AdobeRGB);
    checkGamutMatrix(ExportColorSpace::ProPhotoRGB, ColorSpace::ProPhotoRGB);

    // TRC parity checks across all 4 gamuts.
    const auto srgbIcc = iccProfileBytes(ExportColorSpace::sRGB);
    const auto p3Icc = iccProfileBytes(ExportColorSpace::DisplayP3);
    const auto adobeIcc = iccProfileBytes(ExportColorSpace::AdobeRGB);
    const auto proPhotoIcc = iccProfileBytes(ExportColorSpace::ProPhotoRGB);

    for (double x : {0.0, 0.01, 0.02, 0.25, 0.5, 0.75, 1.0}) {
        const double expectedSrgb = x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        require(std::abs(evalIccTrc(srgbIcc, "rTRC", x) - expectedSrgb) < 5e-4,
                "sRGB TRC mismatch", __FILE__, __LINE__);
        require(std::abs(evalIccTrc(p3Icc, "rTRC", x) - expectedSrgb) < 5e-4,
                "DisplayP3 TRC mismatch", __FILE__, __LINE__);
        const double expectedAdobe = std::pow(x, 563.0 / 256.0);
        require(std::abs(evalIccTrc(adobeIcc, "rTRC", x) - expectedAdobe) < 5e-4,
                "AdobeRGB TRC mismatch", __FILE__, __LINE__);
        const double expectedRomm = x < (1.0 / 32.0) ? x / 16.0 : std::pow(x, 1.8);
        require(std::abs(evalIccTrc(proPhotoIcc, "rTRC", x) - expectedRomm) < 5e-4,
                "ProPhotoRGB ROMM TRC mismatch", __FILE__, __LINE__);
    }
}

void testPngIccpAndSrgbMutualExclusion(const TempDir& dir) {
    // 1. ImageEncoder::savePNG with default sRGB -> MUST emit sRGB chunk only (NO iCCP).
    ImageData img;
    img.width = 4;
    img.height = 4;
    img.pixels.assign(16, RGB{0.5f, 0.25f, 0.75f});

    const fs::path defaultPng = dir.path / "default.png";
    require(ImageEncoder::savePNG(img, defaultPng.u8string(), nullptr) == ErrorCode::Success,
            "savePNG default failed", __FILE__, __LINE__);

    const auto readChunks = [&](const uint8_t* bytes, size_t size) {
        require(size > 8, "PNG too small", __FILE__, __LINE__);
        std::set<std::string> seen;
        size_t pos = 8;
        while (pos + 12 <= size) {
            const uint32_t len = readBE32(&bytes[pos]);
            seen.emplace(reinterpret_cast<const char*>(&bytes[pos + 4]), 4);
            pos += 12u + size_t(len);
        }
        return seen;
    };

    const auto defBytes = readAll(defaultPng);
    const auto defChunks = readChunks(defBytes.data(), defBytes.size());
    require(defChunks.count("sRGB") == 1 && defChunks.count("iCCP") == 0,
            "Default sRGB PNG must emit sRGB chunk only and omit iCCP", __FILE__, __LINE__);

    // 2. ImageEncoder::savePNG with custom ICC profile -> MUST emit iCCP only (NO sRGB).
    ImageEncoder::PngMetadata meta;
    meta.iccProfileName = "Display P3";
    meta.iccProfile = iccProfileBytes(ExportColorSpace::DisplayP3);
    const fs::path customPng = dir.path / "custom_p3.png";
    require(ImageEncoder::savePNG(img, customPng.u8string(), &meta) == ErrorCode::Success,
            "savePNG custom ICC failed", __FILE__, __LINE__);
    const auto customBytes = readAll(customPng);
    const auto customChunks = readChunks(customBytes.data(), customBytes.size());
    require(customChunks.count("iCCP") == 1 && customChunks.count("sRGB") == 0,
            "Custom ICC PNG must emit iCCP only and omit sRGB", __FILE__, __LINE__);

    // 3. Direct applyPngColorProfile across all 4 gamuts with caller-owned storage spanning spng_encode_image.
    for (ExportColorSpace cs : {ExportColorSpace::sRGB, ExportColorSpace::DisplayP3,
                                ExportColorSpace::AdobeRGB, ExportColorSpace::ProPhotoRGB}) {
        spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
        require(ctx != nullptr, "spng_ctx_new failed", __FILE__, __LINE__);
        require(spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1) == 0, "SPNG_ENCODE_TO_BUFFER failed", __FILE__, __LINE__);

        struct spng_ihdr ihdr{};
        ihdr.width = 2;
        ihdr.height = 2;
        ihdr.bit_depth = 16;
        ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR;
        require(spng_set_ihdr(ctx, &ihdr) == 0, "spng_set_ihdr failed", __FILE__, __LINE__);

        std::vector<uint8_t> iccStorage;
        std::string err;
        require(applyPngColorProfile(ctx, cs, iccStorage, nullptr, nullptr, &err), err, __FILE__, __LINE__);

        uint16_t raw[2 * 2 * 3]{1000, 2000, 3000, 4000, 5000, 6000};
        require(spng_encode_image(ctx, raw, sizeof(raw), SPNG_FMT_RAW, SPNG_ENCODE_FINALIZE) == 0,
                "spng_encode_image failed", __FILE__, __LINE__);
        size_t pngLen = 0;
        int bufErr = 0;
        void* pngPtr = spng_get_png_buffer(ctx, &pngLen, &bufErr);
        require(pngPtr != nullptr && bufErr == 0 && pngLen > 8, "spng_get_png_buffer failed", __FILE__, __LINE__);
        const auto seen = readChunks(static_cast<const uint8_t*>(pngPtr), pngLen);
        if (cs == ExportColorSpace::sRGB) {
            require(seen.count("sRGB") == 1 && seen.count("iCCP") == 0,
                    "applyPngColorProfile(sRGB) must emit sRGB only", __FILE__, __LINE__);
        } else {
            require(seen.count("iCCP") == 1 && seen.count("sRGB") == 0,
                    "applyPngColorProfile(wide) must emit iCCP only", __FILE__, __LINE__);
        }
        std::free(pngPtr);
        spng_ctx_free(ctx);
    }
}

void testJpegAndTiffIccEmbedding(const TempDir& dir) {
    ImageData img;
    img.width = 4;
    img.height = 4;
    img.pixels.assign(16, RGB{0.4f, 0.5f, 0.6f});

    const fs::path jpegPath = dir.path / "srgb.jpg";
    require(ImageEncoder::saveJPEG(img, jpegPath.u8string(), 92) == ErrorCode::Success,
            "saveJPEG failed", __FILE__, __LINE__);
    const auto jpg = readAll(jpegPath);
    require(jpg.size() > 4 && jpg[0] == 0xFF && jpg[1] == 0xD8, "invalid JPEG", __FILE__, __LINE__);
    std::vector<uint8_t> extracted;
    size_t pos = 2;
    while (pos + 4 < jpg.size()) {
        if (jpg[pos] != 0xFF) { ++pos; continue; }
        while (pos < jpg.size() && jpg[pos] == 0xFF) ++pos;
        if (pos >= jpg.size()) break;
        const uint8_t marker = jpg[pos++];
        if (marker == 0xD9 || marker == 0xDA) break;
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) continue;
        const uint16_t len = readBE16(&jpg[pos]);
        if (marker == 0xE2 && len >= 16 && std::memcmp(&jpg[pos + 2], "ICC_PROFILE\0", 12) == 0) {
            extracted.insert(extracted.end(), jpg.begin() + pos + 16, jpg.begin() + pos + len);
        }
        pos += len;
    }
    require(extracted == iccProfileBytes(ExportColorSpace::sRGB),
            "JPEG APP2 ICC profile must match iccProfileBytes(sRGB)", __FILE__, __LINE__);

    // TIFF tag 34675 helper check via libtiff
    const fs::path tifPath = dir.path / "tag34675.tif";
    TIFF* tif = TIFFOpen(tifPath.u8string().c_str(), "w");
    require(tif != nullptr, "TIFFOpen failed", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 2u) == 1, "width", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2u) == 1, "height", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{16}) == 1, "bps", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{3}) == 1, "spp", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t{PHOTOMETRIC_RGB}) == 1, "photo", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG}) == 1, "planar", __FILE__, __LINE__);
    require(appendTiffIccProfile(tif, ExportColorSpace::DisplayP3), "appendTiffIccProfile failed", __FILE__, __LINE__);
    uint16_t px[12]{};
    require(TIFFWriteEncodedStrip(tif, 0, px, sizeof(px)) == sizeof(px), "write strip", __FILE__, __LINE__);
    require(TIFFWriteDirectory(tif) == 1, "write dir", __FILE__, __LINE__);
    TIFFClose(tif);

    TIFF* readBack = TIFFOpen(tifPath.u8string().c_str(), "r");
    require(readBack != nullptr, "TIFFOpen read failed", __FILE__, __LINE__);
    uint32_t iccLen = 0;
    void* iccPtr = nullptr;
    require(TIFFGetField(readBack, TIFFTAG_ICCPROFILE, &iccLen, &iccPtr) == 1,
            "missing TIFFTAG_ICCPROFILE", __FILE__, __LINE__);
    const auto expectedP3 = iccProfileBytes(ExportColorSpace::DisplayP3);
    require(iccLen == expectedP3.size() && std::memcmp(iccPtr, expectedP3.data(), iccLen) == 0,
            "TIFF ICC tag 34675 mismatch", __FILE__, __LINE__);
    TIFFClose(readBack);
}

void testColorSpaceNameAndNativeRoundtrip() {
    for (ExportColorSpace cs : {ExportColorSpace::sRGB, ExportColorSpace::DisplayP3,
                                ExportColorSpace::AdobeRGB, ExportColorSpace::ProPhotoRGB}) {
        ExportColorSpace parsed = ExportColorSpace::sRGB;
        require(parseExportColorSpace(exportColorSpaceName(cs), parsed) && parsed == cs,
                "exportColorSpaceName/parseExportColorSpace roundtrip failed", __FILE__, __LINE__);
        ExportColorSpace fromNat = ExportColorSpace::sRGB;
        require(exportColorSpaceFromNative(exportColorSpaceToNative(cs), fromNat) && fromNat == cs,
                "exportColorSpace native roundtrip failed", __FILE__, __LINE__);
    }
    ExportColorSpace dummy = ExportColorSpace::sRGB;
    require(!parseExportColorSpace("rec2020", dummy), "unexpected unknown color space accepted", __FILE__, __LINE__);
    require(!exportColorSpaceFromNative(SONY2FUJI_COLOR_ACESCG, dummy),
            "non-export color space should be rejected", __FILE__, __LINE__);
}

} // namespace

int main() {
    TempDir dir;
    testAllFourGamutsValidAndDeterministic();
    testColorConverterDisplayP3();
    testIccMatrixAndTrcParityWithColorConverter();
    testPngIccpAndSrgbMutualExclusion(dir);
    testJpegAndTiffIccEmbedding(dir);
    testColorSpaceNameAndNativeRoundtrip();
    return 0;
}
