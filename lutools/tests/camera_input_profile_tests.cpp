#include "test_harness.h"

#include "sony2fuji/camera_input_profile.h"
#include "sony2fuji/dcp_look.h"
#include "sony2fuji/raw_processor.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "backends/gpu/common/photo_gpu.h"
#ifdef SONY2FUJI_ENABLE_D3D11
#include "backends/gpu/d3d11/d3d11_photo.h"
#endif
#ifdef SONY2FUJI_ENABLE_GLES
#include "backends/gpu/gles/gles_photo.h"
#endif

#ifdef SONY2FUJI_ENABLE_DNGSDK
#include "dng_camera_profile.h"
#include "dng_color_spec.h"
#include "dng_host.h"
#include "dng_matrix.h"
#include "dng_negative.h"
#include "dng_xy_coord.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace sony2fuji;
using rawlab::test::checkPass;

namespace {

// Minimal synthetic TIFF/DCP binary builder for deterministic in-memory test cases.
struct TiffEntrySpec {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> data;
};

void appendU16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xffu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
}

void appendU32(std::vector<uint8_t>& buf, uint32_t v) {
    for (int i = 0; i < 4; ++i) buf.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xffu));
}

void appendI32(std::vector<uint8_t>& buf, int32_t v) {
    appendU32(buf, static_cast<uint32_t>(v));
}

void appendF32(std::vector<uint8_t>& buf, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    appendU32(buf, bits);
}

TiffEntrySpec makeShort(uint16_t tag, uint16_t v) {
    TiffEntrySpec e{tag, 3, 1, {}};
    appendU16(e.data, v);
    return e;
}

TiffEntrySpec makeLongs(uint16_t tag, const std::vector<uint32_t>& vals) {
    TiffEntrySpec e{tag, 4, static_cast<uint32_t>(vals.size()), {}};
    for (uint32_t v : vals) appendU32(e.data, v);
    return e;
}

TiffEntrySpec makeBytes(uint16_t tag, const std::vector<uint8_t>& vals) {
    return TiffEntrySpec{tag, 1, static_cast<uint32_t>(vals.size()), vals};
}

TiffEntrySpec makeAscii(uint16_t tag, const std::string& text) {
    std::vector<uint8_t> bytes(text.begin(), text.end());
    bytes.push_back(0);
    return TiffEntrySpec{tag, 2, static_cast<uint32_t>(bytes.size()), std::move(bytes)};
}

TiffEntrySpec makeSRationals(uint16_t tag, const std::vector<double>& vals, int32_t scale = 10000) {
    TiffEntrySpec e{tag, 10, static_cast<uint32_t>(vals.size()), {}};
    for (double v : vals) {
        appendI32(e.data, static_cast<int32_t>(std::llround(v * scale)));
        appendI32(e.data, scale);
    }
    return e;
}

TiffEntrySpec makeFloats(uint16_t tag, const std::vector<float>& vals) {
    TiffEntrySpec e{tag, 11, static_cast<uint32_t>(vals.size()), {}};
    for (float v : vals) appendF32(e.data, v);
    return e;
}

std::vector<uint8_t> buildSingleIfdContainer(uint16_t magic, std::vector<TiffEntrySpec> entries, uint32_t nextIfd = 0) {
    std::sort(entries.begin(), entries.end(), [](const TiffEntrySpec& a, const TiffEntrySpec& b) {
        return a.tag < b.tag;
    });
    std::vector<uint8_t> out;
    out.push_back('I');
    out.push_back('I');
    appendU16(out, magic);
    appendU32(out, 8u); // first IFD at offset 8
    appendU16(out, static_cast<uint16_t>(entries.size()));
    const size_t dataStart = 8 + 2 + entries.size() * 12 + 4;
    std::vector<uint8_t> payload;
    for (const auto& e : entries) {
        appendU16(out, e.tag);
        appendU16(out, e.type);
        appendU32(out, e.count);
        if (e.data.size() <= 4) {
            for (size_t i = 0; i < 4; ++i) {
                out.push_back(i < e.data.size() ? e.data[i] : 0);
            }
        } else {
            appendU32(out, static_cast<uint32_t>(dataStart + payload.size()));
            payload.insert(payload.end(), e.data.begin(), e.data.end());
            while (payload.size() & 3u) payload.push_back(0);
        }
    }
    appendU32(out, nextIfd);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// Well-conditioned realistic dual-illuminant matrices (StdA 2856K & D65 6504K).
const std::vector<double> kCmStdA = {
    0.9200, -0.2500, -0.0600,
    -0.4100, 1.2400, 0.2100,
    -0.0600, 0.1400, 0.7800};
const std::vector<double> kCmD65 = {
    0.7800, -0.2100, -0.0500,
    -0.4600, 1.2600, 0.2300,
    -0.0800, 0.1900, 0.6900};

// Row sums match DNG D50 XYZ (0.964295676, 1.0, 0.825104603).
const std::vector<double> kFmStdA = {
    0.6643, 0.2100, 0.0900,
    0.2700, 0.6800, 0.0500,
    0.0300, 0.0651, 0.7300};
const std::vector<double> kFmD65 = {
    0.6343, 0.2300, 0.1000,
    0.2500, 0.7000, 0.0500,
    0.0200, 0.0751, 0.7300};

std::vector<float> makeHueSatData(uint32_t hues, uint32_t sats, uint32_t vals,
                                  float dHue, float dSat, float dVal, bool omitSat0 = false) {
    const uint32_t srcSats = omitSat0 ? (sats - 1) : sats;
    std::vector<float> data;
    data.reserve(size_t(vals) * hues * srcSats * 3);
    for (uint32_t v = 0; v < vals; ++v) {
        for (uint32_t h = 0; h < hues; ++h) {
            for (uint32_t s = 0; s < srcSats; ++s) {
                const uint32_t realS = omitSat0 ? (s + 1) : s;
                const float fracS = static_cast<float>(realS) / static_cast<float>(sats - 1);
                data.push_back(dHue * fracS);
                data.push_back(1.0f + (dSat - 1.0f) * fracS);
                data.push_back(realS == 0 ? 1.0f : (1.0f + (dVal - 1.0f) * fracS));
            }
        }
    }
    return data;
}

std::vector<uint8_t> buildTestDualDcp(const std::string& model,
                                      bool withForwardMatrix = true,
                                      bool withHsm = true,
                                      bool withLook = true,
                                      bool withTone = true,
                                      bool omitSat0 = false,
                                      uint32_t lookEncoding = 1) {
    std::vector<TiffEntrySpec> e;
    e.push_back(makeAscii(50708, model));
    e.push_back(makeAscii(50936, "Synthetic Dual Standard"));
    e.push_back(makeShort(50778, 17)); // StdA
    e.push_back(makeShort(50779, 21)); // D65
    e.push_back(makeSRationals(50721, kCmStdA));
    e.push_back(makeSRationals(50722, kCmD65));
    if (withForwardMatrix) {
        e.push_back(makeSRationals(50964, kFmStdA));
        e.push_back(makeSRationals(50965, kFmD65));
    }
    if (withHsm) {
        e.push_back(makeLongs(50937, {6, 4, 1}));
        e.push_back(makeFloats(50938, makeHueSatData(6, 4, 1, 6.0f, 1.15f, 1.05f, omitSat0)));
        e.push_back(makeFloats(50939, makeHueSatData(6, 4, 1, -4.0f, 1.08f, 0.96f, omitSat0)));
        e.push_back(makeLongs(51107, {0}));
    }
    if (withLook) {
        e.push_back(makeLongs(50981, {6, 4, 3}));
        e.push_back(makeFloats(50982, makeHueSatData(6, 4, 3, 2.0f, 1.05f, 1.04f, false)));
        e.push_back(makeLongs(51108, {lookEncoding}));
    }
    if (withTone) {
        e.push_back(makeFloats(50940, {0.0f, 0.0f, 0.25f, 0.20f, 0.50f, 0.52f, 0.75f, 0.82f, 1.0f, 1.0f}));
    }
    e.push_back(makeSRationals(51109, {0.45})); // BaselineExposureOffset (recorded only, D6)
    e.push_back(makeLongs(51110, {1}));         // DefaultBlackRender
    return buildSingleIfdContainer(0x4352, std::move(e));
}

// Builds a synthetic DNG with IFD0 profile + 1 ExtraCameraProfiles IFD (tag 50933).
std::vector<uint8_t> buildSyntheticDngWithExtraProfiles() {
    std::vector<TiffEntrySpec> extraEntries;
    extraEntries.push_back(makeAscii(50936, "Extra Vivid Profile"));
    extraEntries.push_back(makeShort(50778, 21));
    extraEntries.push_back(makeSRationals(50721, kCmD65));
    extraEntries.push_back(makeSRationals(50964, kFmD65));
    std::sort(extraEntries.begin(), extraEntries.end(), [](const TiffEntrySpec& a, const TiffEntrySpec& b) {
        return a.tag < b.tag;
    });

    std::vector<TiffEntrySpec> ifd0Entries;
    ifd0Entries.push_back(makeBytes(50706, {1, 4, 0, 0})); // DNGVersion 1.4.0.0
    ifd0Entries.push_back(makeAscii(50708, "RawLab Test Camera"));
    ifd0Entries.push_back(makeAscii(50936, "Embedded Primary"));
    ifd0Entries.push_back(makeShort(50778, 17));
    ifd0Entries.push_back(makeShort(50779, 21));
    ifd0Entries.push_back(makeSRationals(50721, kCmStdA));
    ifd0Entries.push_back(makeSRationals(50722, kCmD65));
    ifd0Entries.push_back(makeSRationals(50964, kFmStdA));
    ifd0Entries.push_back(makeSRationals(50965, kFmD65));
    // Placeholder offset for ExtraCameraProfiles (patched below).
    ifd0Entries.push_back(makeLongs(50933, {0u}));
    std::sort(ifd0Entries.begin(), ifd0Entries.end(), [](const TiffEntrySpec& a, const TiffEntrySpec& b) {
        return a.tag < b.tag;
    });

    std::vector<uint8_t> out;
    out.push_back('I');
    out.push_back('I');
    appendU16(out, 42);
    appendU32(out, 8u);
    appendU16(out, static_cast<uint16_t>(ifd0Entries.size()));
    const size_t ifd0DataStart = 8 + 2 + ifd0Entries.size() * 12 + 4;
    size_t extraOffsetFieldPos = 0;
    std::vector<uint8_t> ifd0Payload;
    for (const auto& e : ifd0Entries) {
        appendU16(out, e.tag);
        appendU16(out, e.type);
        appendU32(out, e.count);
        if (e.tag == 50933) {
            extraOffsetFieldPos = out.size();
        }
        if (e.data.size() <= 4) {
            for (size_t i = 0; i < 4; ++i) out.push_back(i < e.data.size() ? e.data[i] : 0);
        } else {
            appendU32(out, static_cast<uint32_t>(ifd0DataStart + ifd0Payload.size()));
            ifd0Payload.insert(ifd0Payload.end(), e.data.begin(), e.data.end());
            while (ifd0Payload.size() & 3u) ifd0Payload.push_back(0);
        }
    }
    appendU32(out, 0u);
    out.insert(out.end(), ifd0Payload.begin(), ifd0Payload.end());
    while (out.size() & 3u) out.push_back(0);

    const uint32_t extraIfdOffset = static_cast<uint32_t>(out.size());
    // Patch tag 50933 inline value (count=1 LONG fits in 4 bytes).
    for (int i = 0; i < 4; ++i) {
        out[extraOffsetFieldPos + i] = static_cast<uint8_t>((extraIfdOffset >> (8 * i)) & 0xffu);
    }

    appendU16(out, static_cast<uint16_t>(extraEntries.size()));
    const size_t extraDataStart = out.size() + extraEntries.size() * 12 + 4;
    std::vector<uint8_t> extraPayload;
    for (const auto& e : extraEntries) {
        appendU16(out, e.tag);
        appendU16(out, e.type);
        appendU32(out, e.count);
        if (e.data.size() <= 4) {
            for (size_t i = 0; i < 4; ++i) out.push_back(i < e.data.size() ? e.data[i] : 0);
        } else {
            appendU32(out, static_cast<uint32_t>(extraDataStart + extraPayload.size()));
            extraPayload.insert(extraPayload.end(), e.data.begin(), e.data.end());
            while (extraPayload.size() & 3u) extraPayload.push_back(0);
        }
    }
    appendU32(out, 0u);
    out.insert(out.end(), extraPayload.begin(), extraPayload.end());
    return out;
}

// CIE Lab D65 + CIEDE2000 for half-size vs full-size flat patch verification.
std::array<double, 3> linearSrgbToLabD65(const RGB& rgb) {
    const double x = (0.4124564 * rgb.r + 0.3575761 * rgb.g + 0.1804375 * rgb.b) / 0.95047;
    const double y = (0.2126729 * rgb.r + 0.7151522 * rgb.g + 0.0721750 * rgb.b) / 1.00000;
    const double z = (0.0193339 * rgb.r + 0.1191920 * rgb.g + 0.9503041 * rgb.b) / 1.08883;
    auto f = [](double t) {
        return t > 0.008856 ? std::cbrt(t) : (7.787 * t + 16.0 / 116.0);
    };
    const double fx = f(std::max(0.0, x)), fy = f(std::max(0.0, y)), fz = f(std::max(0.0, z));
    return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

double deltaE2000(const std::array<double, 3>& lab1, const std::array<double, 3>& lab2) {
    constexpr double kPi = 3.14159265358979323846;
    auto deg2rad = [&](double d) { return d * kPi / 180.0; };
    auto rad2deg = [&](double r) { return r * 180.0 / kPi; };
    const double L1 = lab1[0], a1 = lab1[1], b1 = lab1[2];
    const double L2 = lab2[0], a2 = lab2[1], b2 = lab2[2];
    const double C1 = std::hypot(a1, b1), C2 = std::hypot(a2, b2);
    const double Cbar = 0.5 * (C1 + C2);
    const double Cbar7 = std::pow(Cbar, 7.0);
    const double G = 0.5 * (1.0 - std::sqrt(Cbar7 / (Cbar7 + std::pow(25.0, 7.0))));
    const double a1p = (1.0 + G) * a1, a2p = (1.0 + G) * a2;
    const double C1p = std::hypot(a1p, b1), C2p = std::hypot(a2p, b2);
    auto hp = [&](double ap, double b) {
        if (ap == 0.0 && b == 0.0) return 0.0;
        double h = rad2deg(std::atan2(b, ap));
        return h < 0.0 ? h + 360.0 : h;
    };
    const double h1p = hp(a1p, b1), h2p = hp(a2p, b2);
    const double dLp = L2 - L1;
    const double dCp = C2p - C1p;
    double dhp = 0.0;
    if (C1p * C2p != 0.0) {
        double diff = h2p - h1p;
        if (diff > 180.0) diff -= 360.0;
        else if (diff < -180.0) diff += 360.0;
        dhp = diff;
    }
    const double dHp = 2.0 * std::sqrt(C1p * C2p) * std::sin(deg2rad(0.5 * dhp));
    const double Lbarp = 0.5 * (L1 + L2);
    const double Cbarp = 0.5 * (C1p + C2p);
    double hbarp = h1p + h2p;
    if (C1p * C2p != 0.0) {
        if (std::abs(h1p - h2p) > 180.0) hbarp = (hbarp < 360.0 ? hbarp + 360.0 : hbarp - 360.0) * 0.5;
        else hbarp *= 0.5;
    }
    const double T = 1.0 - 0.17 * std::cos(deg2rad(hbarp - 30.0)) +
                     0.24 * std::cos(deg2rad(2.0 * hbarp)) +
                     0.32 * std::cos(deg2rad(3.0 * hbarp + 6.0)) -
                     0.20 * std::cos(deg2rad(4.0 * hbarp - 63.0));
    const double dTheta = 30.0 * std::exp(-std::pow((hbarp - 275.0) / 25.0, 2.0));
    const double Cbarp7 = std::pow(Cbarp, 7.0);
    const double RC = 2.0 * std::sqrt(Cbarp7 / (Cbarp7 + std::pow(25.0, 7.0)));
    const double Lm50 = Lbarp - 50.0;
    const double SL = 1.0 + (0.015 * Lm50 * Lm50) / std::sqrt(20.0 + Lm50 * Lm50);
    const double SC = 1.0 + 0.045 * Cbarp;
    const double SH = 1.0 + 0.015 * Cbarp * T;
    const double RT = -std::sin(deg2rad(2.0 * dTheta)) * RC;
    return std::sqrt(
        std::pow(dLp / SL, 2.0) +
        std::pow(dCp / SC, 2.0) +
        std::pow(dHp / SH, 2.0) +
        RT * (dCp / SC) * (dHp / SH));
}

void testParsingAndRejections() {
    CameraInputProfileError err = CameraInputProfileError::None;
    const auto dcpBytes = buildTestDualDcp("RawLab Test Camera", true, true, true, true, true, 1);
    const auto parsed = parseCameraInputProfile(dcpBytes.data(), dcpBytes.size(), err);
    checkPass(parsed.has_value() && err == CameraInputProfileError::None,
              "parseCameraInputProfile accepts valid dual-illuminant DCP with omitted sat=0 column");
    if (parsed) {
        checkPass(parsed->uniqueCameraModel == "RawLab Test Camera", "parses UniqueCameraModel");
        checkPass(parsed->profileName == "Synthetic Dual Standard", "parses ProfileName");
        checkPass(parsed->calibrations.size() == 2 &&
                      parsed->calibrations[0].temperatureK < parsed->calibrations[1].temperatureK,
                  "sorts dual calibrations ascending by temperatureK");
        checkPass(parsed->calibrations[0].hueSatMap.entries.size() == 24 &&
                      parsed->calibrations[1].hueSatMap.entries.size() == 24,
                  "expands omitted sat=0 HueSatMap column cleanly");
        checkPass(parsed->lookTable.entries.size() == 72 && parsed->lookTable.encoding == 1,
                  "parses LookTable with sRGB encoding");
        checkPass(parsed->tone.has_value(), "parses and resamples Adobe tone curve");
        checkPass(std::abs(parsed->baselineExposureOffset - 0.45) < 1e-4,
                  "records BaselineExposureOffset without applying");
        bool nonZeroSha = std::any_of(parsed->sha256.begin(), parsed->sha256.end(), [](uint8_t b) { return b != 0; });
        checkPass(nonZeroSha, "computes non-zero SHA-256 over DCP bytes");
    }

    // DNG embedded IFD0 + ExtraCameraProfiles (tag 50933).
    const auto dngBytes = buildSyntheticDngWithExtraProfiles();
    const auto embedded = readDngEmbeddedProfiles(dngBytes.data(), dngBytes.size());
    checkPass(embedded.size() == 2, "readDngEmbeddedProfiles reads IFD0 + ExtraCameraProfiles");
    if (embedded.size() == 2) {
        checkPass(embedded[0].profileName == "Embedded Primary" && embedded[0].calibrations.size() == 2,
                  "reads IFD0 dual-illuminant embedded profile");
        checkPass(embedded[1].profileName == "Extra Vivid Profile" &&
                      embedded[1].uniqueCameraModel == "RawLab Test Camera",
                  "ExtraCameraProfiles inherits IFD0 UniqueCameraModel");
        checkPass(embedded[0].sha256 != embedded[1].sha256,
                  "embedded profiles receive distinct deterministic SHA-256 digests");
    }

    // Typed rejections.
    {
        const auto badMagic = buildSingleIfdContainer(42, {makeAscii(50708, "X")});
        checkPass(!parseCameraInputProfile(badMagic.data(), badMagic.size(), err).has_value() &&
                      err == CameraInputProfileError::Malformed,
                  "rejects non-0x4352 magic as Malformed");
    }
    {
        const auto nonZeroNext = buildSingleIfdContainer(0x4352, {makeAscii(50708, "X")}, 128u);
        checkPass(!parseCameraInputProfile(nonZeroNext.data(), nonZeroNext.size(), err).has_value() &&
                      err == CameraInputProfileError::Malformed,
                  "rejects non-zero next IFD as Malformed");
    }
    {
        const uint8_t dummy[16]{};
        checkPass(!parseCameraInputProfile(dummy, maxDcpSourceBytes + 1, err).has_value() &&
                      err == CameraInputProfileError::TooLarge,
                  "rejects oversized buffer as TooLarge");
    }
    {
        const auto triple = buildSingleIfdContainer(0x4352, {
            makeAscii(50708, "Cam"),
            makeShort(50778, 17),
            makeSRationals(50721, kCmStdA),
            makeShort(52529, 21), // CalibrationIlluminant3
        });
        checkPass(!parseCameraInputProfile(triple.data(), triple.size(), err).has_value() &&
                      err == CameraInputProfileError::TripleIlluminant,
                  "rejects DNG 1.6 triple illuminant as TripleIlluminant");
    }
    {
        const auto customIllum = buildSingleIfdContainer(0x4352, {
            makeAscii(50708, "Cam"),
            makeShort(50778, 255), // custom
            makeSRationals(50721, kCmStdA),
        });
        checkPass(!parseCameraInputProfile(customIllum.data(), customIllum.size(), err).has_value() &&
                      err == CameraInputProfileError::UnsupportedIlluminant,
                  "rejects custom illuminant 255 as UnsupportedIlluminant");
    }
    {
        const auto pgtm = buildSingleIfdContainer(0x4352, {
            makeAscii(50708, "Cam"),
            makeShort(50778, 21),
            makeSRationals(50721, kCmD65),
            makeBytes(52525, {1, 2, 3, 4}), // ProfileGainTableMap
        });
        checkPass(!parseCameraInputProfile(pgtm.data(), pgtm.size(), err).has_value() &&
                      err == CameraInputProfileError::UnsupportedStages,
                  "rejects ProfileGainTableMap as UnsupportedStages");
    }
    {
        const std::vector<double> singular = {1, 0, 0, 1, 0, 0, 0, 0, 1};
        const auto badMat = buildSingleIfdContainer(0x4352, {
            makeAscii(50708, "Cam"),
            makeShort(50778, 21),
            makeSRationals(50721, singular),
        });
        checkPass(!parseCameraInputProfile(badMat.data(), badMat.size(), err).has_value() &&
                      err == CameraInputProfileError::InvalidCalibration,
                  "rejects singular ColorMatrix as InvalidCalibration");
    }
    {
        const auto badTable = buildSingleIfdContainer(0x4352, {
            makeAscii(50708, "Cam"),
            makeShort(50778, 21),
            makeSRationals(50721, kCmD65),
            makeLongs(50937, {4, 3, 1}),
            makeLongs(51107, {1}), // encoding=1 forbidden when values==1
            makeFloats(50938, makeHueSatData(4, 3, 1, 0.0f, 1.0f, 1.0f)),
        });
        checkPass(!parseCameraInputProfile(badTable.data(), badTable.size(), err).has_value() &&
                      err == CameraInputProfileError::InvalidTable,
                  "rejects encoding=1 on 2.5D HueSatMap as InvalidTable");
    }
    {
        const auto badTone = buildSingleIfdContainer(0x4352, {
            makeAscii(50708, "Cam"),
            makeShort(50778, 21),
            makeSRationals(50721, kCmD65),
            makeFloats(50940, {0.0f, 0.0f, 0.6f, 0.5f, 0.4f, 0.8f, 1.0f, 1.0f}),
        });
        checkPass(!parseCameraInputProfile(badTone.data(), badTone.size(), err).has_value() &&
                      err == CameraInputProfileError::InvalidToneCurve,
                  "rejects non-monotonic tone curve as InvalidToneCurve");
    }
}

void testUnboundedHsvAndOverrangeTone() {
    CameraInputProfileError err = CameraInputProfileError::None;
    const auto dcpBytes = buildTestDualDcp("Cam", true, true, true, true, false, 1);
    const auto profile = parseCameraInputProfile(dcpBytes.data(), dcpBytes.size(), err);
    checkPass(profile.has_value(), "builds test profile for unbounded HSV checks");
    if (!profile) return;

    // 1. Overrange V > 1.0 preserved without clipping under both linear HSM and sRGB LookTable.
    {
        CameraInputProfile identity = *profile;
        // Set all table entries to identity (dH=0, dS=1, dV=1).
        for (auto& cal : identity.calibrations) {
            for (auto& e : cal.hueSatMap.entries) e = RGB(0.0f, 1.0f, 1.0f);
        }
        for (auto& e : identity.lookTable.entries) e = RGB(0.0f, 1.0f, 1.0f);
        InputProfileOptions opts{true, true, false};
        const auto resolved = resolveInputTransform(identity, {0.5, 1.0, 0.6}, opts);
        checkPass(resolved.has_value(), "resolves identity table transform");
        if (resolved) {
            uint64_t outOfPp = 0;
            const RGB hdrNeutral = resolved->applyPixel(RGB(4.5f, 4.5f, 4.5f), &outOfPp);
            const float errNeutral = std::max({std::abs(hdrNeutral.r - 4.5f),
                                               std::abs(hdrNeutral.g - 4.5f),
                                               std::abs(hdrNeutral.b - 4.5f)});
            checkPass(errNeutral < 1e-4f && outOfPp == 0,
                      "unbounded linear HSM + sRGB LookTable preserves V=4.5 neutral exactly (err=" +
                          std::to_string(errNeutral) + ")");

            // Wide-gamut boost pushing S > 1.0 yields negative opponent channel (not clamped to [0,1]).
            CameraInputProfile satBoost = identity;
            for (auto& cal : satBoost.calibrations) {
                for (auto& e : cal.hueSatMap.entries) e = RGB(0.0f, 1.35f, 1.0f);
            }
            const auto resolvedBoost = resolveInputTransform(satBoost, {0.5, 1.0, 0.6}, InputProfileOptions{true, false, false});
            const RGB boosted = resolvedBoost->applyPixel(RGB(2.5f, 0.1f, 0.05f), &outOfPp);
            checkPass(boosted.r > 2.0f && (boosted.g < 0.0f || boosted.b < 0.0f),
                      "unbounded HueSatMap preserves V>1 and negative wide-gamut channels");

            // Pre-existing out-of-ProPhoto negative pixel passes through and increments counter.
            uint64_t negCount = 0;
            const RGB negOut = resolved->applyPixel(RGB(-0.5f, 0.2f, 0.2f), &negCount);
            checkPass(negCount >= 1 && std::isfinite(negOut.r) && negOut.r < 0.0f,
                      "out-of-ProPhoto negative pixel passes through HSV tables and is counted");
        }
    }

    // 2. Overrange ToneCurve extends smoothly above 1.0 (not clamped to 1.0).
    {
        const auto resolvedTone = resolveInputTransform(*profile, {0.5, 1.0, 0.6}, InputProfileOptions{false, false, true});
        checkPass(resolvedTone.has_value() && resolvedTone->applyToneCurve, "resolves optional ToneCurve");
        if (resolvedTone) {
            const RGB at1 = resolvedTone->applyPixel(RGB(1.0f, 1.0f, 1.0f));
            const RGB at2 = resolvedTone->applyPixel(RGB(2.0f, 2.0f, 2.0f));
            checkPass(std::abs(at1.g - 1.0f) < 1e-4f && at2.g > 1.3f,
                      "overrange ToneCurve preserves >1 headroom monotonically (at2=" + std::to_string(at2.g) + ")");
        }
    }

    // 3. Dual-illuminant endpoints match single-illuminant profiles and transition monotonically.
    {
        const auto resolvedA = resolveInputTransform(*profile, {0.82, 1.0, 0.34}, InputProfileOptions{true, false, false});
        const auto resolvedMid = resolveInputTransform(*profile, {0.60, 1.0, 0.55}, InputProfileOptions{true, false, false});
        const auto resolvedD = resolveInputTransform(*profile, {0.42, 1.0, 0.78}, InputProfileOptions{true, false, false});
        checkPass(resolvedA && resolvedMid && resolvedD, "resolves StdA, mid, and D65 neutrals");
        if (resolvedA && resolvedMid && resolvedD) {
            checkPass(resolvedA->weight1 > resolvedMid->weight1 && resolvedMid->weight1 > resolvedD->weight1,
                      "mired weight decreases monotonically from warm to cool");
        }
    }
}

#ifdef SONY2FUJI_ENABLE_DNGSDK
void testDngSdkColorSpecCrossCheck() {
    auto toDngMatrix = [](const std::vector<double>& v) {
        return dng_matrix_3by3(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]);
    };
    auto fromDngMatrix = [](const dng_matrix& m) {
        std::vector<double> out(9);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) out[r * 3 + c] = m[r][c];
        }
        return out;
    };

    for (bool useForward : {true, false}) {
        dng_host host;
        AutoPtr<dng_negative> negative(host.Make_dng_negative());
        negative->SetColorChannels(3);

        dng_camera_profile sdkProfile;
        sdkProfile.SetName("DNGSDK CrossCheck");
        sdkProfile.SetCalibrationIlluminant1(lsStandardLightA);
        sdkProfile.SetCalibrationIlluminant2(lsD65);
        sdkProfile.SetColorMatrix1(toDngMatrix(kCmStdA));
        sdkProfile.SetColorMatrix2(toDngMatrix(kCmD65));
        if (useForward) {
            sdkProfile.SetForwardMatrix1(toDngMatrix(kFmStdA));
            sdkProfile.SetForwardMatrix2(toDngMatrix(kFmD65));
        }
        dng_color_spec spec(*negative, &sdkProfile);

        // Feed the exact normalized matrices held by sdkProfile into the DCP buffer.
        std::vector<TiffEntrySpec> entries;
        entries.push_back(makeAscii(50708, "DNGSDK CrossCheck Cam"));
        entries.push_back(makeShort(50778, 17));
        entries.push_back(makeShort(50779, 21));
        entries.push_back(makeSRationals(50721, fromDngMatrix(sdkProfile.ColorMatrix1())));
        entries.push_back(makeSRationals(50722, fromDngMatrix(sdkProfile.ColorMatrix2())));
        if (useForward) {
            entries.push_back(makeSRationals(50964, fromDngMatrix(sdkProfile.ForwardMatrix1())));
            entries.push_back(makeSRationals(50965, fromDngMatrix(sdkProfile.ForwardMatrix2())));
        }
        CameraInputProfileError err = CameraInputProfileError::None;
        const auto dcpBytes = buildSingleIfdContainer(0x4352, std::move(entries));
        const auto profile = parseCameraInputProfile(dcpBytes.data(), dcpBytes.size(), err);
        checkPass(profile.has_value(), useForward ? "parses FM dual DCP for DNG SDK cross-check"
                                                  : "parses CM-only dual DCP for DNG SDK cross-check");
        if (!profile) continue;

        double maxXyErr = 0.0;
        double maxMatErr = 0.0;
        const std::array<double, 7> temps = {2500.0, 2856.0, 3500.0, 4500.0, 5500.0, 6504.0, 8000.0};
        const std::array<double, 3> tints = {-20.0, 0.0, 20.0};
        for (double T : temps) {
            for (double tint : tints) {
                float mul[4]{};
                if (!computeInputProfileWhiteBalance(*profile, T, tint, mul)) continue;
                const std::array<double, 3> neutral{1.0 / mul[0], 1.0 / mul[1], 1.0 / mul[2]};

                dng_vector sdkNeutral(3);
                sdkNeutral[0] = neutral[0];
                sdkNeutral[1] = neutral[1];
                sdkNeutral[2] = neutral[2];
                const dng_xy_coord sdkXY = spec.NeutralToXY(sdkNeutral);
                spec.SetWhiteXY(sdkXY);

                // SDK maps raw camera -> PCS; for white-balanced camera (cam_raw = diag(camWhite) * cam_bal):
                const dng_vector sdkCamWhite = spec.CameraWhite();
                dng_matrix_3by3 diagWhite(sdkCamWhite[0], 0, 0, 0, sdkCamWhite[1], 0, 0, 0, sdkCamWhite[2]);
                dng_matrix_3by3 sdkCamBalToPcs = spec.CameraToPCS() * diagWhite;
                // Normalize SDK matrix rows to exact PCStoXYZ (matches ForwardMatrix row normalization).
                const dng_vector_3 sdkW = sdkCamBalToPcs * dng_vector_3(1.0, 1.0, 1.0);
                const dng_vector_3 d50 = PCStoXYZ();
                dng_matrix_3by3 sdkNorm(d50[0] / sdkW[0], 0, 0, 0, d50[1] / sdkW[1], 0, 0, 0, d50[2] / sdkW[2]);
                sdkCamBalToPcs = sdkNorm * sdkCamBalToPcs;

                const auto resolved = resolveInputTransform(*profile, neutral, InputProfileOptions{false, false, false});
                if (!resolved) {
                    checkPass(false, "resolveInputTransform failed during DNG SDK sweep");
                    return;
                }
                maxXyErr = std::max(maxXyErr, std::abs(resolved->whiteX - sdkXY.x));
                maxXyErr = std::max(maxXyErr, std::abs(resolved->whiteY - sdkXY.y));
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) {
                        maxMatErr = std::max(maxMatErr,
                            std::abs(resolved->cameraBalancedToXyzD50[r * 3 + c] - sdkCamBalToPcs[r][c]));
                    }
                }
            }
        }
        checkPass(maxXyErr <= 1e-6 && maxMatErr <= 1e-6,
                  std::string(useForward ? "DNG SDK dng_color_spec FM cross-check <= 1e-6"
                                         : "DNG SDK dng_color_spec CM-only cross-check <= 1e-6") +
                      " (maxXyErr=" + std::to_string(maxXyErr) + ", maxMatErr=" + std::to_string(maxMatErr) + ")");
    }
}
#endif

void testRawProcessorEndToEndAndStacking() {
    const std::string bayerPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
    const std::string linearPath = std::string(TEST_FIXTURE_DIR) + "/linear-uncompressed.dng";
    const std::string rlookPath = std::string(TEST_FIXTURE_DIR) + "/golden-dcp-look.rlook";

    RAWProcessor processor;
    checkPass(processor.loadFile(bayerPath) == ErrorCode::Success, "loads synthetic Bayer DNG fixture");
    // bayer-demosaic.dng declares UniqueCameraModel (tag 50708) = "RawLab synthetic Bayer".
    const std::string fixtureModel = "RawLab synthetic Bayer";
    // Build a synthetic dual-illuminant DCP matching the fixture's UniqueCameraModel.
    CameraInputProfileError parseErr = CameraInputProfileError::None;
    const auto dcpBytes = buildTestDualDcp(fixtureModel, true, true, true, true, false, 1);
    const auto profile = parseCameraInputProfile(dcpBytes.data(), dcpBytes.size(), parseErr);
    checkPass(profile.has_value() && parseErr == CameraInputProfileError::None,
              "parses synthetic DCP matching Bayer fixture (" + fixtureModel + ")");
    if (!profile) return;

    CameraInputProfileError compatErr = CameraInputProfileError::None;
    checkPass(processor.supportsCameraInputProfile(*profile, &compatErr) &&
                  compatErr == CameraInputProfileError::None,
              "RAWProcessor::supportsCameraInputProfile accepts matching Bayer DNG");

    // Wrong model rejected.
    CameraInputProfile wrongModel = *profile;
    wrongModel.uniqueCameraModel = "Other Camera 9000";
    checkPass(!processor.supportsCameraInputProfile(wrongModel, &compatErr) &&
                  compatErr == CameraInputProfileError::CameraModelMismatch,
              "rejects mismatched camera model with CameraModelMismatch");

    // v1-v3 rejected, v4 accepted.
    RAWProcessOptions opts;
    opts.applyBaselineExposure = false;
    opts.bayerDemosaic = BayerDemosaicMethod::DualAAHDVNG;
    opts.inputProfile = &*profile;
    opts.processingVersion = 3;
    ImageData rejectedImg;
    checkPass(processor.process(opts, rejectedImg) == ErrorCode::InvalidFormat,
              "rejects inputProfile when processingVersion < 4 (D4)");

    opts.processingVersion = 4;
    opts.inputProfileOptions = InputProfileOptions{true, true, false};
    ImageData fullImg;
    checkPass(processor.process(opts, fullImg) == ErrorCode::Success,
              "v4 RAWProcessor::process succeeds with dual-illuminant DCP + HSM + LookTable");
    const auto report = processor.getInputProfileReport();
    checkPass(report.applied && report.usedForwardMatrix && report.appliedHueSatMap &&
                  report.appliedLookTable && !report.appliedToneCurve,
              "RAWInputProfileReport records exact active stages");

    // Baseline (inputProfile == nullptr) differs from DCP input.
    RAWProcessOptions baseOpts = opts;
    baseOpts.inputProfile = nullptr;
    ImageData baseImg;
    checkPass(processor.process(baseOpts, baseImg) == ErrorCode::Success,
              "v4 baseline decode without inputProfile succeeds");
    float maxDiffBase = 0.0f;
    for (size_t i = 0; i < std::min(baseImg.pixels.size(), fullImg.pixels.size()); ++i) {
        maxDiffBase = std::max(maxDiffBase, std::abs(baseImg.pixels[i].r - fullImg.pixels[i].r));
        maxDiffBase = std::max(maxDiffBase, std::abs(baseImg.pixels[i].g - fullImg.pixels[i].g));
        maxDiffBase = std::max(maxDiffBase, std::abs(baseImg.pixels[i].b - fullImg.pixels[i].b));
    }
    checkPass(maxDiffBase > 0.01f, "DCP input meaningfully alters pixels vs embedded matrix (diff=" +
                                       std::to_string(maxDiffBase) + ")");

    // Half-size interactive preview vs full-size flat interior patch ΔE2000 <= 0.5.
    // Also verify estimatePreviewExposure -> half-size -> full-size reuse on the SAME RAWProcessor
    // (LibRaw dcraw_process with half_size mutates idata.filters to 0; compatibility must stay valid).
    float estEV = 0.0f;
    RAWProcessOptions halfOpts = opts;
    halfOpts.halfSize = true;
    checkPass(processor.estimatePreviewExposure(halfOpts, estEV) == ErrorCode::Success,
              "estimatePreviewExposure succeeds with DCP input before process");
    ImageData halfImg;
    checkPass(processor.process(halfOpts, halfImg) == ErrorCode::Success &&
                  processor.getInputProfileReport().applied,
              "half-size interactive preview succeeds with DCP input after estimatePreviewExposure");
    ImageData fullAfterHalfImg;
    checkPass(processor.process(opts, fullAfterHalfImg) == ErrorCode::Success &&
                  processor.getInputProfileReport().applied,
              "full-size render succeeds with DCP input after half-size preview on same RAWProcessor");
    auto meanBox = [](const ImageData& img, int x0, int y0, int w, int h) {
        double r = 0, g = 0, b = 0;
        int n = 0;
        for (int y = y0; y < std::min(img.height, y0 + h); ++y) {
            for (int x = x0; x < std::min(img.width, x0 + w); ++x) {
                const auto& p = img.at(x, y);
                r += p.r; g += p.g; b += p.b; ++n;
            }
        }
        return n > 0 ? RGB(float(r / n), float(g / n), float(b / n)) : RGB{};
    };
    const RGB fullMean = meanBox(fullImg, fullImg.width / 4, fullImg.height / 4, fullImg.width / 2, fullImg.height / 2);
    const RGB halfMean = meanBox(halfImg, halfImg.width / 4, halfImg.height / 4, halfImg.width / 2, halfImg.height / 2);
    const double halfFullDe = deltaE2000(linearSrgbToLabD65(fullMean), linearSrgbToLabD65(halfMean));
    checkPass(halfFullDe <= 0.5,
              "half-size preview vs full-size render matches within dE2000 <= 0.5 (dE=" +
                  std::to_string(halfFullDe) + ")");

    // Stacking existing .rlook on top of DCP input (strength 0 == DCP-input-only; strength 1 renders cleanly).
    const auto dcpLook = DcpLook::loadCached(rlookPath);
    checkPass(dcpLook != nullptr, "loads golden-dcp-look.rlook for stacking test");
    if (dcpLook) {
        RenderParams rp;
        rp.inputType = RenderInputType::Raw;
        rp.processingVersion = ProcessingVersion::FrontEndV4;
        rp.basicV3 = true;
        rp.dcp = dcpLook;
        rp.lutStrength = 0.0f;

        CpuStagePass pass{};
        pass.basicV3 = true;
        pass.analysisWidth = fullImg.width;
        pass.analysisHeight = fullImg.height;

        ImageData noLook = fullImg;
        RenderParams rpNone = rp;
        rpNone.dcp.reset();
        checkPass(runCpuStageChain(noLook, rpNone, pass) == RenderStatus::Ok,
                  "CPU downstream pipeline succeeds on DCP-input image");

        ImageData zeroLook = fullImg;
        checkPass(runCpuStageChain(zeroLook, rp, pass) == RenderStatus::Ok,
                  "CPU downstream pipeline succeeds with .rlook strength=0 on DCP-input");
        float zeroDiff = 0.0f;
        for (size_t i = 0; i < noLook.pixels.size(); ++i) {
            zeroDiff = std::max(zeroDiff, std::abs(noLook.pixels[i].r - zeroLook.pixels[i].r));
            zeroDiff = std::max(zeroDiff, std::abs(noLook.pixels[i].g - zeroLook.pixels[i].g));
            zeroDiff = std::max(zeroDiff, std::abs(noLook.pixels[i].b - zeroLook.pixels[i].b));
        }
        checkPass(zeroDiff == 0.0f, ".rlook stacked at strength=0 is bit-identical to DCP-input-only");

        ImageData stackedCpu = fullImg;
        rp.lutStrength = 1.0f;
        rp.exposureEV = 0.25f;
        rp.contrast = 1.15f;
        rp.saturation = 1.10f;
        const float expGain = std::exp2(rp.exposureEV);
        pass.exposureWB = RGB(expGain, expGain, expGain);
        checkPass(runCpuStageChain(stackedCpu, rp, pass) == RenderStatus::Ok,
                  "CPU downstream pipeline succeeds with .rlook strength=1 + adjustments on DCP-input");

        auto verifyGpuParity = [&](const char* backendName, const ImageData& stackedGpu) {
            float maxGpuDiff = 0.0f;
            for (size_t i = 0; i < stackedCpu.pixels.size(); ++i) {
                maxGpuDiff = std::max(maxGpuDiff, std::abs(stackedCpu.pixels[i].r - stackedGpu.pixels[i].r));
                maxGpuDiff = std::max(maxGpuDiff, std::abs(stackedCpu.pixels[i].g - stackedGpu.pixels[i].g));
                maxGpuDiff = std::max(maxGpuDiff, std::abs(stackedCpu.pixels[i].b - stackedGpu.pixels[i].b));
            }
            checkPass(maxGpuDiff <= 1e-4f,
                      std::string(backendName) + " vs CPU parity on DCP-input + adjustments + stacked .rlook <= 1e-4 (maxDiff=" +
                          std::to_string(maxGpuDiff) + ")");
        };

#ifdef SONY2FUJI_ENABLE_METAL
        {
            ImageData stackedGpu;
            const auto out = renderPhotoMetalWithOutcome(fullImg, ColorSpace::sRGB, rp, fullImg.width, fullImg.height, stackedGpu);
            if (out.succeeded()) {
                verifyGpuParity("Metal", stackedGpu);
            }
        }
#elif defined(SONY2FUJI_ENABLE_D3D11)
        {
            D3D11PhotoRenderer renderer;
            ImageData stackedGpu;
            if (renderer.render(fullImg, ColorSpace::sRGB, rp, fullImg.width, fullImg.height, 1, stackedGpu)) {
                verifyGpuParity("D3D11", stackedGpu);
            }
        }
#elif defined(SONY2FUJI_ENABLE_GLES)
        {
            GlesPhotoRenderer renderer;
            ImageData stackedGpu;
            if (renderer.render(fullImg, ColorSpace::sRGB, rp, fullImg.width, fullImg.height, 1, stackedGpu)) {
                verifyGpuParity("GLES", stackedGpu);
            }
        }
#endif
    }

    // LinearRaw DNG rejected cleanly.
    RAWProcessor linearProc;
    checkPass(linearProc.loadFile(linearPath) == ErrorCode::Success, "loads LinearRaw DNG fixture");
    CameraInputProfile linearProfile = *profile;
    linearProfile.uniqueCameraModel = linearProc.getCameraModel();
    checkPass(!linearProc.supportsCameraInputProfile(linearProfile, &compatErr) &&
                  compatErr == CameraInputProfileError::UnsupportedSource,
              "LinearRaw DNG rejected with UnsupportedSource");
}

} // namespace

int main() {
    rawlab::test::resetFailures();
    try {
        testParsingAndRejections();
        testUnboundedHsvAndOverrangeTone();
#ifdef SONY2FUJI_ENABLE_DNGSDK
        testDngSdkColorSpecCrossCheck();
#endif
        testRawProcessorEndToEndAndStacking();
    } catch (const std::exception& e) {
        std::cerr << "FAIL camera_input_profile: " << e.what() << '\n';
        return 1;
    }
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
