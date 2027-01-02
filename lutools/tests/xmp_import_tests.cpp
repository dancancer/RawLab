#include "test_harness.h"

#include "base/sha256.h"
#include "base/tone_curve_switch.h"
#include "codecs/raster/xmp_import.h"
#include "domain/recipe/edit_recipe_params.h"
#include "pipeline/sdr/pipeline.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/gui_store.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/processing_version.h"
#include "../third_party/nlohmann/json.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using Json = nlohmann::json;
using namespace sony2fuji;
using namespace sony2fuji::xmp;
using namespace sony2fuji::gui_store;
using rawlab::test::check;
using rawlab::test::require;

namespace {

struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(const std::string& prefix) {
        const auto base = std::filesystem::temp_directory_path();
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = base / (prefix + "-" + std::to_string(now));
        std::filesystem::create_directories(dir);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void writeFileBytes(const std::filesystem::path& path, const std::string& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    require(out.good(), "failed opening test file for write: " + path.u8string());
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    require(out.good(), "failed writing test file: " + path.u8string());
}

bool isNear(double a, double b, double eps = 1e-4) {
    return std::abs(a - b) <= eps;
}

std::string encodeAdobeZ85(const std::vector<uint8_t>& bytes) {
    static constexpr char kAlphabet[] =
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
        ".-:+=^!/*?`'|()[]{}@%$#";
    std::string out;
    out.reserve(((bytes.size() + 3u) / 4u) * 5u);
    size_t i = 0;
    while (i + 4u <= bytes.size()) {
        uint32_t v =
            static_cast<uint32_t>(bytes[i]) |
            (static_cast<uint32_t>(bytes[i + 1u]) << 8u) |
            (static_cast<uint32_t>(bytes[i + 2u]) << 16u) |
            (static_cast<uint32_t>(bytes[i + 3u]) << 24u);
        for (int k = 0; k < 5; ++k) {
            out.push_back(kAlphabet[v % 85u]);
            v /= 85u;
        }
        i += 4u;
    }
    const size_t rem = bytes.size() - i;
    if (rem > 0u) {
        uint32_t v = 0;
        for (size_t k = 0; k < rem; ++k) {
            v |= (static_cast<uint32_t>(bytes[i + k]) << (k * 8u));
        }
        for (size_t k = 0; k < rem + 1u; ++k) {
            out.push_back(kAlphabet[v % 85u]);
            v /= 85u;
        }
    }
    return out;
}

void pushU16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

void pushU32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

void pushF32(std::vector<uint8_t>& buf, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(float));
    pushU32(buf, bits);
}

void pushF64(std::vector<uint8_t>& buf, double v) {
    uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(double));
    for (int i = 0; i < 8; ++i) {
        buf.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xFFu));
    }
}

std::string encodeCompressedBigTable(const std::vector<uint8_t>& raw) {
    uLongf compBound = ::compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> compressed(4u + compBound);
    const uint32_t rawLen = static_cast<uint32_t>(raw.size());
    compressed[0] = static_cast<uint8_t>(rawLen & 0xFFu);
    compressed[1] = static_cast<uint8_t>((rawLen >> 8u) & 0xFFu);
    compressed[2] = static_cast<uint8_t>((rawLen >> 16u) & 0xFFu);
    compressed[3] = static_cast<uint8_t>((rawLen >> 24u) & 0xFFu);

    uLongf compLen = compBound;
    const int rc = ::compress2(
        compressed.data() + 4,
        &compLen,
        raw.data(),
        static_cast<uLong>(raw.size()),
        Z_BEST_SPEED);
    require(rc == Z_OK, "zlib compress2 failed in test fixture builder");
    compressed.resize(4u + static_cast<size_t>(compLen));
    return encodeAdobeZ85(compressed);
}

std::vector<uint8_t> buildRgbTableBytes(
    uint32_t dimensions,
    uint32_t divisions,
    uint32_t primaries,
    uint32_t gamma,
    uint32_t gamut,
    float rBias = 0.0f,
    float gBias = 0.0f,
    float bBias = 0.0f) {
    std::vector<uint8_t> raw;
    pushU32(raw, 1u);
    pushU32(raw, 1u);
    pushU32(raw, dimensions);
    pushU32(raw, divisions);

    std::vector<uint16_t> nop(divisions);
    for (uint32_t i = 0; i < divisions; ++i) {
        nop[i] = static_cast<uint16_t>((static_cast<uint64_t>(i) * 0xFFFFu + (divisions >> 1u)) / (divisions - 1u));
    }
    auto quantize = [](float v) -> uint16_t {
        const float clamped = std::clamp(v, 0.0f, 1.0f);
        return static_cast<uint16_t>(std::lround(clamped * 65535.0f));
    };

    if (dimensions == 1u) {
        for (uint32_t i = 0; i < divisions; ++i) {
            const float x = static_cast<float>(i) / static_cast<float>(divisions - 1u);
            const uint16_t tr = quantize(x + rBias);
            const uint16_t tg = quantize(x + gBias);
            const uint16_t tb = quantize(x + bBias);
            pushU16(raw, static_cast<uint16_t>(tr - nop[i]));
            pushU16(raw, static_cast<uint16_t>(tg - nop[i]));
            pushU16(raw, static_cast<uint16_t>(tb - nop[i]));
        }
    } else {
        for (uint32_t ri = 0; ri < divisions; ++ri) {
            const float rIn = static_cast<float>(ri) / static_cast<float>(divisions - 1u);
            for (uint32_t gi = 0; gi < divisions; ++gi) {
                const float gIn = static_cast<float>(gi) / static_cast<float>(divisions - 1u);
                for (uint32_t bi = 0; bi < divisions; ++bi) {
                    const float bIn = static_cast<float>(bi) / static_cast<float>(divisions - 1u);
                    const uint16_t tr = quantize(rIn + rBias);
                    const uint16_t tg = quantize(gIn + gBias);
                    const uint16_t tb = quantize(bIn + bBias);
                    pushU16(raw, static_cast<uint16_t>(tr - nop[ri]));
                    pushU16(raw, static_cast<uint16_t>(tg - nop[gi]));
                    pushU16(raw, static_cast<uint16_t>(tb - nop[bi]));
                }
            }
        }
    }

    pushU32(raw, primaries);
    pushU32(raw, gamma);
    pushU32(raw, gamut);
    pushF64(raw, 0.0);
    pushF64(raw, 2.0);
    pushU32(raw, 0u);
    return raw;
}

std::vector<uint8_t> buildLookTableBytes(
    uint32_t version,
    uint32_t hueDivs,
    uint32_t satDivs,
    uint32_t valDivs,
    uint32_t encoding,
    float hueShift,
    float satScale,
    float valScale) {
    std::vector<uint8_t> raw;
    pushU32(raw, 0u);
    pushU32(raw, version);
    pushU32(raw, hueDivs);
    pushU32(raw, satDivs);
    pushU32(raw, valDivs);
    const uint64_t total = static_cast<uint64_t>(hueDivs) * satDivs * valDivs;
    for (uint64_t i = 0; i < total; ++i) {
        pushF32(raw, hueShift);
        pushF32(raw, satScale);
        pushF32(raw, valScale);
    }
    pushU32(raw, encoding);
    if (version >= 2u) {
        pushF64(raw, 0.0);
        pushF64(raw, 2.0);
    }
    pushU32(raw, 0u);
    return raw;
}

std::string wrapXmp(const std::string& innerDescriptionAttrsAndChildren) {
    return
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
        " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "  <rdf:Description rdf:about=\"\" xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\"\n"
        + innerDescriptionAttrsAndChildren +
        "  </rdf:Description>\n"
        " </rdf:RDF>\n"
        "</x:xmpmeta>\n";
}

bool hasSkippedKeyWithReason(const Json& report, const std::string& key, const std::string& reason) {
    if (!report.contains("skipped_items") || !report.at("skipped_items").is_array()) return false;
    for (const auto& item : report.at("skipped_items")) {
        if (item.value("key", "") == key && item.value("reason", "") == reason) return true;
    }
    return false;
}

bool hasSkippedKey(const Json& report, const std::string& key) {
    if (!report.contains("skipped_items") || !report.at("skipped_items").is_array()) return false;
    for (const auto& item : report.at("skipped_items")) {
        if (item.value("key", "") == key) return true;
    }
    return false;
}

void testParametricPresetAndSqliteBridge() {
    TempDirGuard guard("rawlab-xmp-parametric");

    const std::string fullPresetXml = wrapXmp(
        "    crs:PresetType=\"Normal\"\n"
        "    crs:ProcessVersion=\"15.4\"\n"
        "    crs:Name=\"Warm Editorial\"\n"
        "    crs:Group=\"Editorial\"\n"
        "    crs:UUID=\"12345678-1234-4123-8123-1234567890AB\"\n"
        "    crs:Exposure2012=\"+0.85\"\n"
        "    crs:Contrast2012=\"25\"\n"
        "    crs:Highlights2012=\"-80\"\n"
        "    crs:Shadows2012=\"35\"\n"
        "    crs:Whites2012=\"-20\"\n"
        "    crs:Blacks2012=\"12\"\n"
        "    crs:Clarity2012=\"18\"\n"
        "    crs:Dehaze=\"-10\"\n"
        "    crs:Texture=\"24\"\n"
        "    crs:Vibrance=\"15\"\n"
        "    crs:Saturation=\"-20\"\n"
        "    crs:WhiteBalance=\"Custom\"\n"
        "    crs:Temperature=\"5600\"\n"
        "    crs:Tint=\"-14\"\n"
        "    crs:HueAdjustmentRed=\"-5\" crs:HueAdjustmentOrange=\"4\" crs:HueAdjustmentYellow=\"8\"\n"
        "    crs:HueAdjustmentGreen=\"-10\" crs:HueAdjustmentAqua=\"6\" crs:HueAdjustmentBlue=\"-12\"\n"
        "    crs:HueAdjustmentPurple=\"3\" crs:HueAdjustmentMagenta=\"-7\"\n"
        "    crs:SaturationAdjustmentRed=\"12\" crs:SaturationAdjustmentOrange=\"-8\" crs:SaturationAdjustmentYellow=\"14\"\n"
        "    crs:SaturationAdjustmentGreen=\"-22\" crs:SaturationAdjustmentAqua=\"10\" crs:SaturationAdjustmentBlue=\"-18\"\n"
        "    crs:SaturationAdjustmentPurple=\"5\" crs:SaturationAdjustmentMagenta=\"-9\"\n"
        "    crs:LuminanceAdjustmentRed=\"6\" crs:LuminanceAdjustmentOrange=\"11\" crs:LuminanceAdjustmentYellow=\"-4\"\n"
        "    crs:LuminanceAdjustmentGreen=\"-15\" crs:LuminanceAdjustmentAqua=\"9\" crs:LuminanceAdjustmentBlue=\"-20\"\n"
        "    crs:LuminanceAdjustmentPurple=\"2\" crs:LuminanceAdjustmentMagenta=\"7\"\n"
        "    crs:ColorGradeShadowHue=\"220\" crs:ColorGradeShadowSat=\"30\" crs:ColorGradeShadowLum=\"-8\"\n"
        "    crs:ColorGradeMidtoneHue=\"45\" crs:ColorGradeMidtoneSat=\"15\" crs:ColorGradeMidtoneLum=\"3\"\n"
        "    crs:ColorGradeHighlightHue=\"360\" crs:ColorGradeHighlightSat=\"25\" crs:ColorGradeHighlightLum=\"6\"\n"
        "    crs:ColorGradeGlobalHue=\"180\" crs:ColorGradeGlobalSat=\"10\" crs:ColorGradeGlobalLum=\"-2\"\n"
        "    crs:ColorGradeBlending=\"65\" crs:ColorGradeBalance=\"-15\"\n"
        "    crs:ShadowTint=\"-6\" crs:RedHue=\"12\" crs:RedSaturation=\"18\"\n"
        "    crs:GreenHue=\"-8\" crs:GreenSaturation=\"9\" crs:BlueHue=\"-14\" crs:BlueSaturation=\"22\"\n"
        "    crs:ParametricShadows=\"16\" crs:ParametricLights=\"-8\"\n"
        "    crs:PostCropVignetteAmount=\"-35\" crs:PostCropVignetteMidpoint=\"40\"\n"
        "    crs:PostCropVignetteRoundness=\"10\" crs:PostCropVignetteFeather=\"60\"\n"
        "    crs:PostCropVignetteHighlightContrast=\"20\" crs:PostCropVignetteStyle=\"2\"\n"
        "    crs:GrainAmount=\"28\" crs:GrainSize=\"35\" crs:GrainFrequency=\"55\"\n"
        "    crs:Sharpness=\"45\" crs:SharpenRadius=\"1.2\" crs:SharpenDetail=\"30\" crs:SharpenEdgeMasking=\"40\"\n"
        "    crs:DefringePurpleAmount=\"6\" crs:DefringePurpleHueLo=\"20\"\n"
        "    crs:DefringeGreenAmount=\"4\" crs:DefringeGreenHueHi=\"80\"\n"
        "    crs:CameraProfile=\"Adobe Standard\"\n"
        "    crs:UnknownFutureTag=\"42\">\n"
        "   <crs:ToneCurvePV2012><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>64, 52</rdf:li><rdf:li>192, 210</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012>\n"
        "   <crs:MaskGroupBasedCorrections><rdf:Seq><rdf:li>mask</rdf:li></rdf:Seq></crs:MaskGroupBasedCorrections>\n"
        "   <crs:PointColors><rdf:Seq><rdf:li>0.1,0.2</rdf:li></rdf:Seq></crs:PointColors>\n"
    );

    const XmpOutcome out = inspectXmpBytes(fullPresetXml.data(), fullPresetXml.size(), "warm.xmp");
    require(out.ok, "full parametric XMP inspect failed: " + out.errorMessage);
    check(out.value.kind == XmpKind::ParametricPreset, "kind must be ParametricPreset");

    const Json report = Json::parse(out.value.reportJson);
    check(report.at("kind") == "parametric_preset", "report kind string");
    check(report.at("profile_name") == "Warm Editorial", "profile_name");
    check(report.at("sidecar_written") == false, "sidecar_written false");

    const Json& payload = report.at("preset_payload");
    const Json& vals = payload.at("values");
    check(isNear(vals.at("light.exposure").get<double>(), 0.85), "Exposure2012");
    check(isNear(vals.at("light.contrast").get<double>(), 1.25), "Contrast2012");
    check(isNear(vals.at("light.highlights").get<double>(), 0.8), "Highlights2012 -80 -> +0.8 sign inversion");
    check(isNear(vals.at("light.shadows").get<double>(), 0.35), "Shadows2012");
    check(isNear(vals.at("tone.white_point").get<double>(), -20.0), "Whites2012");
    check(isNear(vals.at("tone.black_point").get<double>(), 12.0), "Blacks2012");
    check(isNear(vals.at("effects.clarity").get<double>(), 18.0), "Clarity2012");
    check(isNear(vals.at("effects.dehaze").get<double>(), -10.0), "Dehaze");
    check(isNear(vals.at("effects.texture").get<double>(), 24.0), "Texture");
    check(isNear(vals.at("color.vibrance").get<double>(), 15.0), "Vibrance");
    check(isNear(vals.at("color.saturation").get<double>(), 0.8), "Saturation");
    check(vals.at("color.white_balance.mode") == "temperature", "WB mode temperature");
    check(isNear(vals.at("color.white_balance.temperature_kelvin").get<double>(), 5600.0), "WB kelvin");
    check(isNear(vals.at("color.white_balance.tint").get<double>(), -14.0), "WB tint");

    for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
        check(vals.contains(std::string("color.hsl.hue.") + ch), std::string("HSL hue ") + ch);
        check(vals.contains(std::string("color.hsl.saturation.") + ch), std::string("HSL sat ") + ch);
        check(vals.contains(std::string("color.hsl.lightness.") + ch), std::string("HSL lum ") + ch);
    }

    check(isNear(vals.at("color.grading.shadows").at("hue").get<double>(), 220.0), "grading shadow hue");
    check(isNear(vals.at("color.grading.highlights").at("hue").get<double>(), 0.0), "grading 360 wraps to 0");
    check(isNear(vals.at("color.grading.global").at("saturation").get<double>(), 10.0), "grading global sat");
    check(isNear(vals.at("color.grading.blending").get<double>(), 65.0), "grading blending");
    check(isNear(vals.at("color.grading.balance").get<double>(), -15.0), "grading balance");

    check(isNear(vals.at("color.calibration.shadow_tint").get<double>(), -6.0), "ShadowTint");
    check(isNear(vals.at("color.calibration.blue_saturation").get<double>(), 22.0), "BlueSaturation");
    check(isNear(vals.at("effects.vignette.amount").get<double>(), -35.0), "Vignette amount");
    check(isNear(vals.at("effects.grain.roughness").get<double>(), 55.0), "GrainFrequency -> roughness");
    check(isNear(vals.at("detail.sharpening").get<double>(), 0.45), "Sharpness");
    check(vals.at("detail.sharpening.luminance_v2") == true, "Sharpness sets luminance_v2=true");
    check(isNear(vals.at("detail.sharpening.radius").get<double>(), 1.2), "SharpenRadius");
    check(isNear(vals.at("geometry.lens.defringe_purple_amount").get<double>(), 6.0), "DefringePurpleAmount");
    check(isNear(vals.at("geometry.lens.defringe_purple_hue").get<double>(), 45.0), "partial DefringePurpleHueLo defaults Hi=70 -> 45");
    check(isNear(vals.at("geometry.lens.defringe_green_hue").get<double>(), 55.0), "partial DefringeGreenHueHi defaults Lo=30 -> 55");

    const Json& param = vals.at("light.curve.parametric");
    check(isNear(param.at("shadows").get<double>(), 16.0), "parametric shadows");
    check(isNear(param.at("darks").get<double>(), 0.0), "parametric darks defaulted 0");
    check(isNear(param.at("split_shadow").get<double>(), 0.25), "parametric split_shadow default 0.25");
    check(isNear(param.at("split_midtone").get<double>(), 0.50), "parametric split_midtone default 0.50");
    check(isNear(param.at("split_highlight").get<double>(), 0.75), "parametric split_highlight default 0.75");

    check(hasSkippedKeyWithReason(report, "crs:CameraProfile", "unsupported_adobe_camera_profile"), "CameraProfile skipped with stable reason");
    check(hasSkippedKeyWithReason(report, "crs:PostCropVignetteStyle", "unsupported_vignette_style"), "PostCropVignetteStyle skipped");
    check(hasSkippedKeyWithReason(report, "crs:MaskGroupBasedCorrections", "unsupported_local_or_ai_mask"), "MaskGroupBasedCorrections skipped");
    check(hasSkippedKeyWithReason(report, "crs:PointColors", "unsupported_point_color_encoding"), "PointColors skipped");
    check(hasSkippedKeyWithReason(report, "crs:UnknownFutureTag", "unsupported_xmp_tag"), "UnknownFutureTag skipped");
    check(payload.at("source").at("is_raw") == true, "temperature WB marks source.is_raw=true");
    check(payload.at("source").at("processing_version") == 5, "source.processing_version == 5");
    check(report.contains("warnings") && report.at("warnings").is_array() && !report.at("warnings").empty(),
          "temperature WB records warning");

    const std::string dataDir = (guard.dir / "appdata").u8string();
    const Json saveReq = {
        {"data_dir", dataDir},
        {"name", "Warm Editorial"},
        {"values", vals},
        {"is_raw", true},
        {"processing_version", 4},
        {"overwrite", false},
    };
    const GuiStoreResult saved = savePresetFromRequestJson(saveReq.dump());
    require(saved.ok, "SQLite savePresetFromRequestJson created: " + saved.message);
    const std::string savedId = Json::parse(saved.resultJson).at("id").get<std::string>();
    sony2fuji_store* store = nullptr;
    require(sony2fuji_store_open(dataDir.c_str(), SONY2FUJI_STORE_PLATFORM_CANONICAL, &store) == SONY2FUJI_STATUS_OK && store,
            "sony2fuji_store_open");
    int32_t foundPreset = 0;
    sony2fuji_blob fetchedBlob{};
    check(sony2fuji_presets_get(store, savedId.c_str(), 0, &foundPreset, &fetchedBlob) == SONY2FUJI_STATUS_OK && foundPreset == 1,
          "sony2fuji_presets_get round-trip");
    const Json fetched = Json::parse(std::string(static_cast<const char*>(fetchedBlob.data), fetchedBlob.size_bytes));
    sony2fuji_release_blob(&fetchedBlob);
    check(isNear(fetched.at("payload").at("values").at("light.highlights").get<double>(), 0.8), "SQLite stored inverted highlights");

    const std::string secondaryXml = wrapXmp(
        "    crs:Highlights2012=\"+60\"\n"
        "    crs:WhiteBalance=\"As Shot\"\n"
        "    crs:PostCropVignetteStyle=\"1\"\n"
        "    crs:SplitToningShadowHue=\"210\"\n"
        "    crs:SplitToningShadowSaturation=\"40\"\n"
        "    crs:SplitToningHighlightHue=\"45\"\n"
        "    crs:SplitToningHighlightSaturation=\"20\"\n"
        "    crs:SplitToningBalance=\"-25\">\n"
        "   <crs:ToneCurvePV2012Red><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>128, 160</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012Red>\n"
    );
    const XmpOutcome secOut = inspectXmpBytes(secondaryXml.data(), secondaryXml.size(), "sec.xmp");
    require(secOut.ok, "secondary parametric XMP failed: " + secOut.errorMessage);
    const Json secReport = Json::parse(secOut.value.reportJson);
    const Json secPayload = secReport.at("preset_payload");
    const Json secVals = secPayload.at("values");
    check(secPayload.at("source").at("is_raw") == false, "As Shot sets source.is_raw=false");
    check(secPayload.at("source").at("processing_version") == 5, "As Shot sets source.processing_version=5");
    check(!secVals.contains("color.white_balance.mode"), "As Shot omits color.white_balance.mode");
    check(!hasSkippedKey(secReport, "crs:PostCropVignetteStyle"), "PostCropVignetteStyle=1 not skipped");
    check(isNear(secVals.at("light.highlights").get<double>(), -0.6), "Highlights2012 +60 -> -0.6");
    check(isNear(secVals.at("color.grading.shadows").at("hue").get<double>(), 210.0), "SplitToningShadow fallback");
    check(isNear(secVals.at("color.grading.highlights").at("saturation").get<double>(), 20.0), "SplitToningHighlight fallback");
    check(isNear(secVals.at("color.grading.balance").get<double>(), -25.0), "SplitToningBalance fallback");
    check(secVals.at("light.curve").at("mode") == "legacy", "channel-only curve emits top-level legacy");
    check(secVals.at("light.curve").at("points").empty(), "channel-only curve emits empty top-level points");
    check(secVals.at("light.curve").at("channels").at("red").at("mode") == "custom", "red channel custom");
    check(secVals.at("light.curve").at("channels").at("green").at("mode") == "legacy", "green channel legacy");
    const Json secReq = {
        {"data_dir", dataDir},
        {"name", "Secondary Raster Preset"},
        {"values", secVals},
        {"is_raw", false},
        {"processing_version", 3},
        {"overwrite", false},
    };
    const GuiStoreResult savedSec = savePresetFromRequestJson(secReq.dump());
    check(savedSec.ok, "secondary raster preset saved in SQLite: " + savedSec.message);

    const std::string wbEdgeXml = wrapXmp(
        "    crs:Exposure2012=\"8.0\" crs:Sharpness=\"180\" crs:WhiteBalance=\"Daylight\" crs:Temperature=\"5500\"\n"
        "    crs:IncrementalTemperature=\"12\" crs:LuminanceSmoothing=\"25\" crs:LensProfileEnable=\"1\">\n");
    const XmpOutcome wbEdgeOut = inspectXmpBytes(wbEdgeXml.data(), wbEdgeXml.size(), "wb.xmp");
    require(wbEdgeOut.ok, "WB edge XMP inspect failed");
    const Json wbEdgeReport = Json::parse(wbEdgeOut.value.reportJson);
    const Json wbEdgeVals = wbEdgeReport.at("preset_payload").at("values");
    check(isNear(wbEdgeVals.at("light.exposure").get<double>(), 5.0), "Exposure2012 clamped to [-5, 5]");
    check(isNear(wbEdgeVals.at("detail.sharpening").get<double>(), 1.5), "Sharpness clamped to [0, 1.5]");
    check(wbEdgeVals.at("detail.sharpening.luminance_v2") == true, "Sharpness luminance_v2=true");
    check(!wbEdgeVals.contains("color.white_balance.mode"), "named WB with Temperature does not emit WB");
    check(hasSkippedKeyWithReason(wbEdgeReport, "crs:WhiteBalance", "unsupported_named_white_balance"),
          "named WhiteBalance=Daylight skipped with unsupported_named_white_balance");
    check(hasSkippedKeyWithReason(wbEdgeReport, "crs:IncrementalTemperature", "conflicting_relative_wb"),
          "IncrementalTemperature skipped with conflicting_relative_wb when Temperature also present");
    check(hasSkippedKeyWithReason(wbEdgeReport, "crs:LuminanceSmoothing", "unsupported_geometry_or_denoise"),
          "LuminanceSmoothing skipped with unsupported_geometry_or_denoise");
    check(hasSkippedKeyWithReason(wbEdgeReport, "crs:LensProfileEnable", "unsupported_geometry_or_denoise"),
          "LensProfileEnable skipped with unsupported_geometry_or_denoise");

    const std::string customNoTempXml = wrapXmp(
        "    crs:ProcessVersion=\"5.0\" crs:WhiteBalance=\"Custom\" crs:Exposure2012=\"-9.0\">\n");
    const XmpOutcome customNoTempOut = inspectXmpBytes(customNoTempXml.data(), customNoTempXml.size(), "wb_incomplete.xmp");
    require(customNoTempOut.ok, "incomplete Custom WB XMP inspect failed");
    const Json customNoTempReport = Json::parse(customNoTempOut.value.reportJson);
    check(isNear(customNoTempReport.at("preset_payload").at("values").at("light.exposure").get<double>(), -5.0),
          "Exposure2012 negative clamped to -5.0");
    check(hasSkippedKeyWithReason(customNoTempReport, "crs:WhiteBalance", "incomplete_xmp_white_balance"),
          "Custom without Temperature skipped with incomplete_xmp_white_balance");
    check(hasSkippedKeyWithReason(customNoTempReport, "crs:ProcessVersion", "unsupported_legacy_process_version"),
          "ProcessVersion < 6.7 skipped with unsupported_legacy_process_version");

    const std::string noopXml = wrapXmp("    crs:Version=\"15.0\" crs:HasSettings=\"False\">\n");
    const XmpOutcome noopOut = inspectXmpBytes(noopXml.data(), noopXml.size(), "noop.xmp");
    require(noopOut.ok, "noop XMP inspect failed");
    const Json noopReport = Json::parse(noopOut.value.reportJson);
    check(noopReport.at("preset_payload").is_null(), "empty/no-op preset yields preset_payload == null");

    const std::string repairXml = wrapXmp(
        "    crs:ParametricShadows=\"10\"\n"
        "    crs:ParametricShadowSplit=\"80\"\n"
        "    crs:ParametricMidtoneSplit=\"85\"\n"
        "    crs:ParametricHighlightSplit=\"90\">\n"
    );
    const XmpOutcome repairOut = inspectXmpBytes(repairXml.data(), repairXml.size(), "repair.xmp");
    require(repairOut.ok, "parametric split repair XMP inspect failed");
    const Json repairVals = Json::parse(repairOut.value.reportJson).at("preset_payload").at("values");
    const Json repairReq = {
        {"data_dir", dataDir},
        {"name", "Parametric Split Repair"},
        {"values", repairVals},
        {"is_raw", true},
        {"processing_version", 4},
        {"overwrite", false},
    };
    const GuiStoreResult savedRepair = savePresetFromRequestJson(repairReq.dump());
    check(savedRepair.ok, "Parametric* split repair must satisfy EditStoreSqlite split bounds [0.05..0.45]/[0.25..0.75]/[0.55..0.95] & >=0.02 gap: " + savedRepair.message);
    sony2fuji_store_close(store);
}

void testSpecSkippedAndCurveEdgeCases() {
    const std::string idCurveXml = wrapXmp(
        "    crs:PresetType=\"Normal\">\n"
        "   <crs:ToneCurvePV2012><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012>\n");
    const XmpOutcome idCurveOut = inspectXmpBytes(idCurveXml.data(), idCurveXml.size(), "idcurve.xmp");
    require(idCurveOut.ok, "identity curve XMP inspect failed");
    check(Json::parse(idCurveOut.value.reportJson).at("preset_payload").is_null(),
          "identity ToneCurvePV2012 omitted -> preset_payload == null");

    std::ostringstream oss;
    oss << "    crs:Exposure2012=\"0.1\">\n   <crs:ToneCurvePV2012><rdf:Seq>";
    for (int i = 0; i <= 36; ++i) {
        const int x = (i * 255) / 36;
        int y = x;
        if (i == 18) y = 220;
        if (i == 19) y = 180;
        oss << "<rdf:li>" << x << ", " << y << "</rdf:li>";
    }
    oss << "</rdf:Seq></crs:ToneCurvePV2012>\n";
    const std::string curveXml = wrapXmp(oss.str());
    const XmpOutcome curveOut = inspectXmpBytes(curveXml.data(), curveXml.size(), "curve37.xmp");
    require(curveOut.ok, "37-pt curve XMP inspect failed");
    const Json curveReport = Json::parse(curveOut.value.reportJson);
    const Json curveVals = curveReport.at("preset_payload").at("values");
    check(curveVals.contains("light.curve"), ">33pt ToneCurvePV2012 decimated into light.curve");
    check(curveVals.at("light.curve").at("points").size() <= 33u, "decimated curve <= 33 points");
    check(!curveReport.at("warnings").empty(), "decimated/clamped curve records warning");

    const std::string bareDesc = "<rdf:Description xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\" "
                                 "xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\" crs:Exposure2012=\"0.5\"/>";
    const XmpOutcome bareOut = inspectXmpBytes(bareDesc.data(), bareDesc.size(), "bare.xmp");
    check(!bareOut.ok && bareOut.errorCode == "invalid_xmp_root", "bare <rdf:Description> rejected");
}

void testEnhancedProfileRgbAndLookTables() {
    const std::string fp1d = "0123456789ABCDEF0123456789ABCDEF";
    const std::string z85_1d = encodeCompressedBigTable(buildRgbTableBytes(1u, 16u, 0u, 1u, 0u, 0.05f, -0.02f, 0.01f));
    const std::string xmp1d = wrapXmp(
        "    crs:PresetType=\"Look\" crs:Copyright=\"Copyright RawLab Test\">\n"
        "   <crs:Look>\n"
        "    <rdf:Description crs:Name=\"Synthetic 1D RGB\" crs:SupportsAmount=\"True\" crs:Amount=\"0.75\" crs:RGBTable=\"" + fp1d + "\">\n"
        "     <crs:Table_" + fp1d + ">" + z85_1d + "</crs:Table_" + fp1d + ">\n"
        "     <crs:Parameters><rdf:Description crs:Exposure2012=\"0.2\"/></crs:Parameters>\n"
        "    </rdf:Description>\n"
        "   </crs:Look>\n");
    const XmpOutcome res1d = convertEnhancedProfileBytes(xmp1d.data(), xmp1d.size(), "rgb1d.xmp");
    require(res1d.ok, "1D RGBTable conversion failed: " + res1d.errorMessage);
    check(res1d.value.kind == XmpKind::EnhancedProfile, "1D RGBTable kind");
    check(res1d.value.profileName == "Synthetic 1D RGB", "1D profileName");
    const Json rep1d = Json::parse(res1d.value.reportJson);
    check(rep1d.at("copyright") == "Copyright RawLab Test", "report copyright field");
    check(isNear(rep1d.at("default_amount").get<double>(), 0.75), "report default_amount field");
    check(rep1d.contains("warnings") && !rep1d.at("warnings").empty(), "companion crs:Parameters records warning");

    const size_t compatPos = res1d.value.cubeBytes.find("\n#RawLabCompatibility:");
    require(compatPos != std::string::npos, "missing #RawLabCompatibility marker");
    check(res1d.value.sourceBytes == compatPos, "sourceBytes matches raw cube prefix before #RawLabCompatibility");
    check(res1d.value.sourceSha256 == hash::sha256Bytes(res1d.value.cubeBytes.data(), compatPos),
          "sourceSha256 matches raw cube prefix");

    LUT3D lut1d;
    check(lut1d.loadFromData(res1d.value.cubeBytes, false) == ErrorCode::Success, "1D .cube loads via LUT3D::loadFromData");
    check(lut1d.isPhotoLUT(), "1D .cube isPhotoLUT");
    check(static_cast<int>(lut1d.contractState()) == 8, "1D .cube has SONY2FUJI_LUT_APPROXIMATE_BASE (8)");
    check(lut1d.getSize() == 33, "1D .cube resampled to 33");

    for (uint32_t prim = 0; prim < 5u; ++prim) {
        const uint32_t gamma = prim;
        const std::string fp3d = "FEDCBA9876543210FEDCBA987654321" + std::to_string(prim);
        const std::string z85_3d = encodeCompressedBigTable(
            buildRgbTableBytes(3u, 4u, prim, gamma, 1u, 0.15f, -0.15f, 0.05f));
        const std::string xmp3d = wrapXmp(
            "    crs:PresetType=\"Look\">\n"
            "   <crs:Look>\n"
            "    <rdf:Description crs:Name=\"RGB3D_" + std::to_string(prim) + "\" crs:RGBTable=\"" + fp3d + "\""
            " crs:Table_" + fp3d + "=\"" + z85_3d + "\"/>\n"
            "   </crs:Look>\n");
        const XmpOutcome res3d = convertEnhancedProfileBytes(xmp3d.data(), xmp3d.size(), "rgb3d.xmp");
        require(res3d.ok, "3D RGBTable conversion failed for primaries=" + std::to_string(prim));
        LUT3D lut3d;
        check(lut3d.loadFromData(res3d.value.cubeBytes, false) == ErrorCode::Success, "3D .cube loads");
        check(static_cast<int>(lut3d.contractState()) == 8, "3D .cube contractState == 8");
        for (int b = 0; b < lut3d.getSize(); ++b) {
            for (int g = 0; g < lut3d.getSize(); ++g) {
                for (int r = 0; r < lut3d.getSize(); ++r) {
                    const RGB v = lut3d.getValue(r, g, b);
                    if (v.r < 0.0f || v.r > 1.0f || v.g < 0.0f || v.g > 1.0f || v.b < 0.0f || v.b > 1.0f) {
                        check(false, "3D RGBTable .cube sample escaped [0,1] clamp");
                        goto done_clamp_check;
                    }
                }
            }
        }
    done_clamp_check:;
    }

    {
        const std::string fpRomm = "0123456789ABCDEF0123456789ABCDE2";
        const std::string z85Romm = encodeCompressedBigTable(buildRgbTableBytes(1u, 1024u, 2u, 2u, 0u, 0.0f, 0.0f, 0.0f));
        const std::string xmpRomm = wrapXmp(
            "    crs:PresetType=\"Look\">\n"
            "   <crs:Look><rdf:Description crs:Name=\"ROMM Toe\" crs:RGBTable=\"" + fpRomm + "\" crs:Table_" + fpRomm + "=\"" + z85Romm + "\"/></crs:Look>\n");
        const XmpOutcome resRomm = convertEnhancedProfileBytes(xmpRomm.data(), xmpRomm.size(), "romm.xmp");
        require(resRomm.ok, "ROMM 1.8 RGBTable conversion failed");
        LUT3D lutRomm;
        require(lutRomm.loadFromData(resRomm.value.cubeBytes, false) == ErrorCode::Success, "ROMM .cube loads");
        const RGB dark = lutRomm.getValue(1, 1, 1);
        check(isNear(dark.r, 1.0f / 32.0f, 2e-3) && isNear(dark.g, 1.0f / 32.0f, 2e-3) && isNear(dark.b, 1.0f / 32.0f, 2e-3),
              "ROMM Gamma 1.8 linear toe (< 1/512) preserves dark identity");
    }

    for (uint32_t enc = 0; enc < 2u; ++enc) {
        const uint32_t ver = enc + 1u;
        const std::string fpLook = "AABBCCDDEEFF0011223344556677889" + std::to_string(enc);
        const std::string z85Look = encodeCompressedBigTable(
            buildLookTableBytes(ver, 6u, 4u, 3u, enc, 15.0f, 1.15f, 0.95f));
        const std::string xmpLook = wrapXmp(
            "    crs:PresetType=\"Look\">\n"
            "   <crs:Look>\n"
            "    <rdf:Description crs:Name=\"ProPhoto Look " + std::to_string(enc) + "\" crs:LookTable=\"" + fpLook + "\""
            " crs:Table_" + fpLook + "=\"" + z85Look + "\"/>\n"
            "   </crs:Look>\n");
        const XmpOutcome resLook = convertEnhancedProfileBytes(xmpLook.data(), xmpLook.size(), "look.xmp");
        require(resLook.ok, "LookTable conversion failed: " + resLook.errorMessage);
        LUT3D lutLook;
        check(lutLook.loadFromData(resLook.value.cubeBytes, false) == ErrorCode::Success, "LookTable .cube loads");
        check(static_cast<int>(lutLook.contractState()) == 8, "LookTable .cube contractState == 8");
        const RGB mid = lutLook.getValue(24, 12, 8);
        const RGB identity = {24.0f / 32.0f, 12.0f / 32.0f, 8.0f / 32.0f};
        check(!isNear(mid.r, identity.r, 1e-3) || !isNear(mid.g, identity.g, 1e-3) || !isNear(mid.b, identity.b, 1e-3),
              "LookTable modified ProPhoto HSV sample");
    }
}

void testBlackAndWhitePreset() {
    TempDirGuard guard("rawlab-xmp-bw");
    const std::string bwXml = wrapXmp(
        "    crs:Name=\"Silver Mono\"\n"
        "    crs:ConvertToGrayscale=\"True\"\n"
        "    crs:GrayMixerRed=\"28\"\n"
        "    crs:GrayMixerBlue=\"-35\">\n");
    const XmpOutcome out = inspectXmpBytes(bwXml.data(), bwXml.size(), "bw.xmp");
    require(out.ok, "B&W XMP inspect failed: " + out.errorMessage);
    const Json vals = Json::parse(out.value.reportJson).at("preset_payload").at("values");
    check(vals.at("color.bw.enabled") == true, "ConvertToGrayscale -> color.bw.enabled=true");
    const Json& mixer = vals.at("color.bw.mixer");
    check(isNear(mixer.at("red").get<double>(), 28.0), "GrayMixerRed");
    check(isNear(mixer.at("blue").get<double>(), -35.0), "GrayMixerBlue");
    for (const char* omitted : {"orange", "yellow", "green", "aqua", "purple", "magenta"}) {
        check(isNear(mixer.at(omitted).get<double>(), 0.0), std::string("omitted GrayMixer defaults to 0: ") + omitted);
    }

    const std::string dataDir = (guard.dir / "appdata").u8string();
    const Json bwReq = {
        {"data_dir", dataDir},
        {"name", "Silver Mono"},
        {"values", vals},
        {"is_raw", false},
        {"processing_version", 4},
        {"overwrite", false},
    };
    const GuiStoreResult saved = savePresetFromRequestJson(bwReq.dump());
    check(saved.ok, "B&W preset persisted cleanly via SQLite bridge: " + saved.message);
}

void testMaliciousAndMalformedSecurityInputs() {
    const std::string xxe =
        "<?xml version=\"1.0\"?>\n"
        "<!DOCTYPE foo [<!ENTITY xxe SYSTEM \"file:///etc/passwd\">]>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\" crs:Name=\"&xxe;\"/></rdf:RDF></x:xmpmeta>";
    check(!inspectXmpBytes(xxe.data(), xxe.size()).ok, "XXE DOCTYPE/ENTITY rejected");

    const std::string billionLaughs =
        "<!DOCTYPE lolz [<!ENTITY lol \"lol\"><!ENTITY lol2 \"&lol;&lol;\">]>"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description/></rdf:RDF></x:xmpmeta>";
    check(!inspectXmpBytes(billionLaughs.data(), billionLaughs.size()).ok, "Billion Laughs rejected");

    std::string hugeBuf(16u * 1024u * 1024u + 1u, ' ');
    check(!inspectXmpBytes(hugeBuf.data(), hugeBuf.size()).ok, ">16 MiB buffer rejected");

    {
        std::string deep;
        deep.reserve(6000u * 7u + 256u);
        for (int i = 0; i < 6000; ++i) deep += "<a>";
        for (int i = 0; i < 6000; ++i) deep += "</a>";
        const XmpOutcome deepOut = inspectXmpBytes(deep.data(), deep.size());
        check(!deepOut.ok && deepOut.errorKind == XmpErrorKind::SecurityLimit,
              "6,000-deep nesting rejected by pre-parse depth guard without stack overflow");
    }

    {
        std::ostringstream oss;
        oss << "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
               "<rdf:Description xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\"";
        for (int i = 0; i < 4100; ++i) oss << " crs:K" << i << "=\"1\"";
        oss << "/></rdf:RDF></x:xmpmeta>";
        const std::string manyAttrs = oss.str();
        const XmpOutcome attrOut = inspectXmpBytes(manyAttrs.data(), manyAttrs.size());
        check(!attrOut.ok && attrOut.errorKind == XmpErrorKind::SecurityLimit, ">4096 attributes rejected");
    }

    {
        const std::string fp = "00001111222233334444555566667777";
        auto makeTableXmp = [&](const std::string& payload) {
            return wrapXmp(
                "    crs:PresetType=\"Look\">\n"
                "   <crs:Look><rdf:Description crs:Name=\"Bad\" crs:RGBTable=\"" + fp + "\""
                " crs:Table_" + fp + "=\"" + payload + "\"/></crs:Look>\n");
        };
        const std::string badChar = makeTableXmp("0000<bad");
        check(!inspectXmpBytes(badChar.data(), badChar.size()).ok, "invalid Z85 character rejected");

        const std::string mod5eq1 = makeTableXmp("012345");
        check(!inspectXmpBytes(mod5eq1.data(), mod5eq1.size()).ok, "Z85 len % 5 == 1 rejected");

        const std::string truncated = makeTableXmp(encodeAdobeZ85({1, 2, 3}));
        check(!inspectXmpBytes(truncated.data(), truncated.size()).ok, "truncated Table_<md5> rejected");
    }

    {
        const std::string fp = "11112222333344445555666677778888";
        auto makeTableXmp = [&](const std::vector<uint8_t>& compressedWithHdr) {
            return wrapXmp(
                "    crs:PresetType=\"Look\">\n"
                "   <crs:Look><rdf:Description crs:Name=\"Bomb\" crs:RGBTable=\"" + fp + "\""
                " crs:Table_" + fp + "=\"" + encodeAdobeZ85(compressedWithHdr) + "\"/></crs:Look>\n");
        };

        std::vector<uint8_t> bomb = {0x00, 0x00, 0x10, 0x02, 0x78, 0x9C, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
        const std::string bombXml = makeTableXmp(bomb);
        check(!inspectXmpBytes(bombXml.data(), bombXml.size()).ok, "zlib bomb uncompressedSize > 32 MiB rejected");

        std::vector<uint8_t> corrupt = {0x10, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
        const std::string corruptXml = makeTableXmp(corrupt);
        check(!inspectXmpBytes(corruptXml.data(), corruptXml.size()).ok, "corrupt deflate stream rejected");

        std::vector<uint8_t> mismatchRaw;
        pushU32(mismatchRaw, 1u);
        pushU32(mismatchRaw, 1u);
        pushU32(mismatchRaw, 3u);
        pushU32(mismatchRaw, 64u);
        for (int i = 0; i < 32; ++i) mismatchRaw.push_back(0u);
        const std::string mismatchXml = wrapXmp(
            "    crs:PresetType=\"Look\">\n"
            "   <crs:Look><rdf:Description crs:Name=\"Mismatch\" crs:RGBTable=\"" + fp + "\""
            " crs:Table_" + fp + "=\"" + encodeCompressedBigTable(mismatchRaw) + "\"/></crs:Look>\n");
        check(!inspectXmpBytes(mismatchXml.data(), mismatchXml.size()).ok, "table byte-size mismatch rejected");
    }

    {
        const std::string badUtf8 = "\xFF\xFE<x:xmpmeta/>";
        check(!inspectXmpBytes(badUtf8.data(), badUtf8.size()).ok, "invalid UTF-8 / UTF-16 BOM rejected");

        const std::string truncatedUtf8 = "<x:xmpmeta>\xC3</x:xmpmeta>";
        check(!inspectXmpBytes(truncatedUtf8.data(), truncatedUtf8.size()).ok, "truncated UTF-8 rejected");

        std::string embeddedNul = wrapXmp("    crs:Exposure2012=\"0.5\">\n");
        embeddedNul.insert(10, 1, '\0');
        check(!inspectXmpBytes(embeddedNul.data(), embeddedNul.size()).ok, "embedded NUL rejected");
    }
}

void testZeroSidecarInvariant() {
    TempDirGuard guard("rawlab-xmp-zero-sidecar");
    const auto xmpPath = guard.dir / "source.xmp";
    const auto rawPath = guard.dir / "photo.dng";
    const std::string fp = "ABCDEF0123456789ABCDEF0123456789";
    const std::string xmpBytes = wrapXmp(
        "    crs:PresetType=\"Look\" crs:Exposure2012=\"0.4\">\n"
        "   <crs:Look><rdf:Description crs:Name=\"ZeroSidecar\" crs:RGBTable=\"" + fp + "\""
        " crs:Table_" + fp + "=\"" + encodeCompressedBigTable(buildRgbTableBytes(1u, 8u, 0u, 1u, 0u)) + "\"/></crs:Look>\n");
    writeFileBytes(xmpPath, xmpBytes);
    writeFileBytes(rawPath, "dummy-raw-content");

    const std::string shaBefore = hash::sha256File(xmpPath.u8string());
    const auto mtimeBefore = std::filesystem::last_write_time(xmpPath);

    require(inspectXmpFile(xmpPath.u8string()).ok, "inspectXmpFile succeeded");
    require(convertEnhancedProfileFile(xmpPath.u8string()).ok, "convertEnhancedProfileFile succeeded");

    sony2fuji_xmp_kind kind = SONY2FUJI_XMP_KIND_UNKNOWN;
    sony2fuji_blob jsonBlob{};
    sony2fuji_blob cubeBlob{};
    sony2fuji_blob errBlob{};
    require(sony2fuji_xmp_inspect_file(xmpPath.u8string().c_str(), &kind, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_OK,
            "C ABI inspect_file succeeded");
    sony2fuji_release_blob(&jsonBlob);
    sony2fuji_release_blob(&errBlob);
    require(sony2fuji_xmp_convert_enhanced_profile_file(xmpPath.u8string().c_str(), &cubeBlob, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_OK,
            "C ABI convert_file succeeded");
    sony2fuji_release_blob(&cubeBlob);
    sony2fuji_release_blob(&jsonBlob);
    sony2fuji_release_blob(&errBlob);

    check(hash::sha256File(xmpPath.u8string()) == shaBefore, "source.xmp SHA-256 unchanged");
    check(std::filesystem::last_write_time(xmpPath) == mtimeBefore, "source.xmp mtime unchanged");

    std::set<std::string> entries;
    for (const auto& e : std::filesystem::directory_iterator(guard.dir)) {
        entries.insert(e.path().filename().u8string());
    }
    check(entries == std::set<std::string>{"photo.dng", "source.xmp"}, "zero sidecar files created in source directory");
}

void testCAbiErrorAndMemoryGuards() {
    TempDirGuard guard("rawlab-xmp-cabi");
    sony2fuji_xmp_kind kind = SONY2FUJI_XMP_KIND_ENHANCED_PROFILE;
    sony2fuji_blob jsonBlob{};
    sony2fuji_blob cubeBlob{};
    sony2fuji_blob errBlob{};

    check(sony2fuji_xmp_inspect_file(nullptr, &kind, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
          "null path rejected");
    check(kind == SONY2FUJI_XMP_KIND_UNKNOWN, "kind reset to UNKNOWN on error");
    check(errBlob.data != nullptr && errBlob.size_bytes > 0, "error blob populated on null path");
    const Json errJson = Json::parse(std::string(static_cast<const char*>(errBlob.data), errBlob.size_bytes));
    check(errJson.contains("code") && errJson.contains("message"), "error blob is JSON {code, message}");
    sony2fuji_release_blob(&errBlob);
    sony2fuji_release_blob(&jsonBlob);

    check(sony2fuji_xmp_inspect_bytes(nullptr, 10, "a.xmp", &kind, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
          "null data with non-zero size rejected");
    sony2fuji_release_blob(&errBlob);

    check(sony2fuji_xmp_convert_enhanced_profile_bytes("x", 1, "a.xmp", nullptr, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
          "null out_cube_blob rejected");
    sony2fuji_release_blob(&errBlob);

    const auto missingPath = guard.dir / "does-not-exist.xmp";
    check(sony2fuji_xmp_inspect_file(missingPath.u8string().c_str(), &kind, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_IO_ERROR,
          "missing file returns IO_ERROR");
    sony2fuji_release_blob(&errBlob);

    const auto targetXmp = guard.dir / "real.xmp";
    const auto linkXmp = guard.dir / "link.xmp";
    const std::string paramXml = wrapXmp("    crs:Exposure2012=\"0.5\">\n");
    writeFileBytes(targetXmp, paramXml);
    std::error_code symEc;
    std::filesystem::create_symlink(targetXmp, linkXmp, symEc);
    if (!symEc) {
        check(sony2fuji_xmp_inspect_file(linkXmp.u8string().c_str(), &kind, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "symlink XMP path rejected");
        sony2fuji_release_blob(&errBlob);
    }

    check(sony2fuji_xmp_convert_enhanced_profile_bytes(
              paramXml.data(), paramXml.size(), "param.xmp", &cubeBlob, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_UNSUPPORTED,
          "parametric XMP rejected by convert_enhanced_profile_bytes");
    check(cubeBlob.data == nullptr && cubeBlob.size_bytes == 0, "cubeBlob cleared on failure");
    sony2fuji_release_blob(&errBlob);
    sony2fuji_release_blob(&jsonBlob);

    check(sony2fuji_xmp_inspect_bytes(paramXml.data(), paramXml.size(), "param.xmp", &kind, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_OK,
          "inspect_bytes ok");
    check(kind == SONY2FUJI_XMP_KIND_PARAMETRIC_PRESET, "inspect_bytes kind");
    check(sony2fuji_xmp_inspect_bytes(paramXml.data(), paramXml.size(), "param.xmp", &kind, &jsonBlob, &errBlob) == SONY2FUJI_STATUS_OK,
          "reusing populated blob succeeds cleanly");
    sony2fuji_release_blob(&jsonBlob);
    sony2fuji_release_blob(&errBlob);
}

void testAdversarialSecurityAndBoundaryProbes() {
    {
        std::string deep50k;
        deep50k.reserve(50000u * 7u);
        for (int i = 0; i < 50000; ++i) deep50k += "<x>";
        for (int i = 0; i < 50000; ++i) deep50k += "</x>";
        const XmpOutcome out50k = inspectXmpBytes(deep50k.data(), deep50k.size(), "deep50k.xmp");
        check(!out50k.ok && out50k.errorCode == "xml_depth_exceeded",
              "50,000-deep <x> nesting rejected in pre-parse scan without stack overflow");

        std::string commentDecoy;
        for (int i = 0; i < 200; ++i) commentDecoy += "<x><!-- </x> -->";
        for (int i = 0; i < 200; ++i) commentDecoy += "</x>";
        check(inspectXmpBytes(commentDecoy.data(), commentDecoy.size()).errorCode == "xml_depth_exceeded",
              "comment </x> decoy does not bypass pre-parse depth scan");

        std::string cdataDecoy;
        for (int i = 0; i < 200; ++i) cdataDecoy += "<x><![CDATA[</x>]]>";
        for (int i = 0; i < 200; ++i) cdataDecoy += "</x>";
        check(inspectXmpBytes(cdataDecoy.data(), cdataDecoy.size()).errorCode == "xml_depth_exceeded",
              "CDATA </x> decoy does not bypass pre-parse depth scan");

        std::string quoteDecoy;
        for (int i = 0; i < 200; ++i) quoteDecoy += "<x a=\"/>\" b=\"</x>\">";
        for (int i = 0; i < 200; ++i) quoteDecoy += "</x>";
        check(inspectXmpBytes(quoteDecoy.data(), quoteDecoy.size()).errorCode == "xml_depth_exceeded",
              "quoted attribute /> and </x> decoy does not bypass pre-parse depth scan");

        std::string mismatch50k;
        mismatch50k.reserve(50000u * 7u);
        for (int i = 0; i < 50000; ++i) mismatch50k += "<a></b>";
        check(!inspectXmpBytes(mismatch50k.data(), mismatch50k.size()).ok,
              "50,000 mismatched <a></b> rejected without crash or stack overflow");
    }

    {
        const std::string mixedDoctype =
            "<!dOcTyPe foo><x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
            "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description/></rdf:RDF></x:xmpmeta>";
        check(inspectXmpBytes(mixedDoctype.data(), mixedDoctype.size()).errorCode == "xml_doctype_rejected",
              "mixed-case <!dOcTyPe rejected");

        const std::string paramEntity =
            "<!DOCTYPE x [ <!eNtItY % foo SYSTEM \"http://127.0.0.1/\"> %foo; ]><x:xmpmeta/>";
        check(inspectXmpBytes(paramEntity.data(), paramEntity.size()).errorCode == "xml_doctype_rejected",
              "parameter entity %foo; in DTD rejected");
    }

    {
        const std::string fp = "0123456789ABCDEF0123456789ABCDEF";
        auto makeXmp = [&](const std::string& kindAttr, const std::string& z85) {
            return wrapXmp(
                "    crs:PresetType=\"Look\">\n"
                "   <crs:Look><rdf:Description crs:Name=\"Adversarial\" crs:" + kindAttr + "=\"" + fp + "\""
                " crs:Table_" + fp + "=\"" + z85 + "\"/></crs:Look>\n");
        };

        const std::string z85Overflow = makeXmp("RGBTable", "#####");
        check(!inspectXmpBytes(z85Overflow.data(), z85Overflow.size()).ok, "Z85 32-bit group overflow rejected");

        const std::vector<uint8_t> maxU32Bomb = {0xFF, 0xFF, 0xFF, 0xFF, 0x78, 0x9C, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
        const std::string maxU32Xml = makeXmp("RGBTable", encodeAdobeZ85(maxU32Bomb));
        check(!inspectXmpBytes(maxU32Xml.data(), maxU32Xml.size()).ok, "uncompressedSize=0xFFFFFFFF rejected");

        for (uint32_t badDiv : {1000u, 0xFFFFFFFFu}) {
            std::vector<uint8_t> raw;
            pushU32(raw, 1u); pushU32(raw, 1u); pushU32(raw, 3u); pushU32(raw, badDiv);
            for (int i = 0; i < 40; ++i) raw.push_back(0u);
            const std::string xml = makeXmp("RGBTable", encodeCompressedBigTable(raw));
            check(!inspectXmpBytes(xml.data(), xml.size()).ok, "RGBTable bad divisions rejected");
        }

        {
            std::vector<uint8_t> raw;
            pushU32(raw, 0u); pushU32(raw, 2u);
            pushU32(raw, 0x10000u); pushU32(raw, 0x10000u); pushU32(raw, 0x10000u);
            for (int i = 0; i < 32; ++i) raw.push_back(0u);
            const std::string xml = makeXmp("LookTable", encodeCompressedBigTable(raw));
            check(!inspectXmpBytes(xml.data(), xml.size()).ok, "LookTable hue*sat*val overflow rejected");
        }

        {
            std::vector<uint8_t> raw;
            pushU32(raw, 0u); pushU32(raw, 2u); pushU32(raw, 1u); pushU32(raw, 2u); pushU32(raw, 1u);
            for (int i = 0; i < 2; ++i) {
                pushF32(raw, std::numeric_limits<float>::quiet_NaN());
                pushF32(raw, 1.0f);
                pushF32(raw, 1.0f);
            }
            pushU32(raw, 1u); pushF64(raw, 0.0); pushF64(raw, 1.0);
            const std::string xml = makeXmp("LookTable", encodeCompressedBigTable(raw));
            check(!inspectXmpBytes(xml.data(), xml.size()).ok, "NaN hueShift in LookTable rejected");
        }

        {
            std::vector<uint8_t> raw;
            pushU32(raw, 0u); pushU32(raw, 2u); pushU32(raw, 1u); pushU32(raw, 2u); pushU32(raw, 1u);
            for (int i = 0; i < 2; ++i) {
                pushF32(raw, 3.4e38f);
                pushF32(raw, 3.4e38f);
                pushF32(raw, 3.4e38f);
            }
            pushU32(raw, 1u); pushF64(raw, 0.0); pushF64(raw, 1e300);
            const std::string xml = makeXmp("LookTable", encodeCompressedBigTable(raw));
            const XmpOutcome extremeOut = convertEnhancedProfileBytes(xml.data(), xml.size(), "extreme.xmp");
            check(extremeOut.ok, "extreme finite LookTable floats convert without UB");
            if (extremeOut.ok) {
                check(extremeOut.value.cubeBytes.find("nan") == std::string::npos &&
                      extremeOut.value.cubeBytes.find("NaN") == std::string::npos &&
                      extremeOut.value.cubeBytes.find("inf") == std::string::npos &&
                      extremeOut.value.cubeBytes.find("Inf") == std::string::npos,
                      "extreme finite LookTable .cube contains no NaN/Inf");
            }
        }
    }
}

void testDcTitleAndStructuredWarnings() {
    {
        const std::string xml = wrapXmp(
            "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    crs:Exposure2012=\"0.25\">\n"
            "   <dc:title>  Direct &amp; Clean  </dc:title>\n");
        const XmpOutcome out = inspectXmpBytes(xml.data(), xml.size(), "direct.xmp");
        require(out.ok, "direct dc:title inspect failed: " + out.errorMessage);
        const Json report = Json::parse(out.value.reportJson);
        check(out.value.dcTitle == "Direct & Clean", "XmpImportResult.dcTitle plain unescaped");
        check(report.at("dc_title") == "Direct & Clean", "report dc_title plain unescaped");
    }

    {
        const std::string xml = wrapXmp(
            "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    crs:Name=\"CRS Name Wins\"\n"
            "    crs:Exposure2012=\"0.10\">\n"
            "   <dc:title><rdf:Alt>\n"
            "    <rdf:li xml:lang=\"fr\">   </rdf:li>\n"
            "    <rdf:li xml:lang=\"en-US\">English Fallback</rdf:li>\n"
            "    <rdf:li xml:lang=\"x-default\">A &amp; B &lt;Film&gt; &quot;1&quot; &apos;x&apos;</rdf:li>\n"
            "   </rdf:Alt></dc:title>\n");
        const XmpOutcome out = inspectXmpBytes(xml.data(), xml.size(), "alt.xmp");
        require(out.ok, "rdf:Alt dc:title inspect failed: " + out.errorMessage);
        const Json report = Json::parse(out.value.reportJson);
        check(report.at("profile_name") == "CRS Name Wins", "profile_name preserved alongside dc_title");
        check(report.at("dc_title") == "A & B <Film> \"1\" 'x'", "rdf:Alt prefers x-default and unescapes XML entities");
        check(out.value.dcTitle == "A & B <Film> \"1\" 'x'", "XmpImportResult.dcTitle matches JSON dc_title");
    }

    {
        const std::string xmlCase = wrapXmp(
            "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    crs:Exposure2012=\"0.10\">\n"
            "   <dc:title><rdf:Alt>\n"
            "    <rdf:li xml:lang=\"ja-JP\">富士フィルム</rdf:li>\n"
            "    <rdf:li xml:lang=\"X-DEFAULT\">Case Default Title</rdf:li>\n"
            "   </rdf:Alt></dc:title>\n");
        const XmpOutcome outCase = inspectXmpBytes(xmlCase.data(), xmlCase.size(), "case.xmp");
        require(outCase.ok, "case-insensitive X-DEFAULT inspect failed");
        check(Json::parse(outCase.value.reportJson).at("dc_title") == "Case Default Title",
              "rdf:Alt matches X-DEFAULT case-insensitively");

        const std::string xmlNoDefault = wrapXmp(
            "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    crs:Exposure2012=\"0.10\">\n"
            "   <dc:title><rdf:Alt>\n"
            "    <rdf:li xml:lang=\"en-US\">   </rdf:li>\n"
            "    <rdf:li xml:lang=\"ja-JP\">富士フィルム</rdf:li>\n"
            "   </rdf:Alt></dc:title>\n");
        const XmpOutcome outNoDefault = inspectXmpBytes(xmlNoDefault.data(), xmlNoDefault.size(), "nodef.xmp");
        require(outNoDefault.ok, "no-default rdf:Alt inspect failed");
        check(Json::parse(outNoDefault.value.reportJson).at("dc_title") == "富士フィルム",
              "rdf:Alt without x-default skips whitespace-only li and picks first non-empty");
    }

    {
        const std::string xml = wrapXmp("    crs:Exposure2012=\"0.25\">\n");
        const XmpOutcome out = inspectXmpBytes(xml.data(), xml.size(), "missing.xmp");
        require(out.ok, "missing dc:title inspect failed");
        const Json report = Json::parse(out.value.reportJson);
        check(out.value.dcTitle.empty(), "missing dc:title yields empty XmpImportResult.dcTitle");
        check(report.contains("dc_title") && report.at("dc_title").is_null(), "missing dc:title yields JSON null");
    }

    {
        auto hasWarningCode = [](const Json& report, const std::string& code) -> bool {
            if (!report.contains("warning_items") || !report.at("warning_items").is_array()) return false;
            const auto& items = report.at("warning_items");
            const auto& legacy = report.at("warnings");
            if (items.size() != legacy.size()) return false;
            for (size_t i = 0; i < items.size(); ++i) {
                if (items[i].value("code", "") == code &&
                    !items[i].value("detail", "").empty() &&
                    items[i].at("detail") == legacy[i]) {
                    return true;
                }
            }
            return false;
        };

        std::ostringstream oss;
        oss << "    crs:WhiteBalance=\"Custom\" crs:Temperature=\"5600\" crs:Tint=\"-5\">\n"
               "   <crs:ToneCurvePV2012><rdf:Seq>";
        for (int i = 0; i <= 36; ++i) {
            const int x = (i * 255) / 36;
            int y = x;
            if (i == 18) y = 220;
            if (i == 19) y = 180;
            oss << "<rdf:li>" << x << ", " << y << "</rdf:li>";
        }
        oss << "</rdf:Seq></crs:ToneCurvePV2012>\n";
        const std::string paramWarnXml = wrapXmp(oss.str());
        const XmpOutcome paramOut = inspectXmpBytes(paramWarnXml.data(), paramWarnXml.size(), "warns.xmp");
        require(paramOut.ok, "parametric warnings inspect failed");
        const Json paramReport = Json::parse(paramOut.value.reportJson);
        check(hasWarningCode(paramReport, "tone_curve_adjusted_approximate"),
              "emits structured tone_curve_adjusted_approximate warning");
        check(hasWarningCode(paramReport, "raw_only_white_balance"),
              "emits structured raw_only_white_balance warning");
        check(paramReport.at("warning_items").size() == 2u,
              "emits exactly 2 warning_items for tone curve + raw WB");

        const std::string fp = "0123456789ABCDEF0123456789ABCDEF";
        const std::string z85 = encodeCompressedBigTable(buildRgbTableBytes(1u, 8u, 0u, 1u, 0u));
        const std::string enhancedWarnXml = wrapXmp(
            "    crs:PresetType=\"Look\">\n"
            "   <crs:Look>\n"
            "    <rdf:Description crs:Name=\"Companion\" crs:RGBTable=\"" + fp + "\">\n"
            "     <crs:Table_" + fp + ">" + z85 + "</crs:Table_" + fp + ">\n"
            "     <crs:Parameters><rdf:Description crs:Exposure2012=\"0.2\"/></crs:Parameters>\n"
            "    </rdf:Description>\n"
            "   </crs:Look>\n");
        const XmpOutcome enhOut = convertEnhancedProfileBytes(enhancedWarnXml.data(), enhancedWarnXml.size(), "enh.xmp");
        require(enhOut.ok, "enhanced profile companion warning convert failed");
        const Json enhReport = Json::parse(enhOut.value.reportJson);
        check(hasWarningCode(enhReport, "enhanced_profile_companion_parameters"),
              "emits structured enhanced_profile_companion_parameters warning");
    }
}

void testNonWbAndAsShotRasterCompatibility() {
    TempDirGuard guard("rawlab-xmp-raster-wb");
    const std::string dataDir = (guard.dir / "appdata").u8string();

    const std::string nonWbXml = wrapXmp("    crs:Name=\"NonWB\" crs:Exposure2012=\"0.5\">\n");
    const XmpOutcome nonWbOut = inspectXmpBytes(nonWbXml.data(), nonWbXml.size(), "nonwb.xmp");
    require(nonWbOut.ok, "non-WB XMP inspect ok");
    const Json nonWbPayload = Json::parse(nonWbOut.value.reportJson).at("preset_payload");
    check(nonWbPayload.at("source").at("is_raw") == false,
          "SPEC_845 §5.2: non-WB preset must emit source.is_raw == false");

    const std::string asShotXml = wrapXmp("    crs:Name=\"AsShotPreset\" crs:Exposure2012=\"0.5\" crs:WhiteBalance=\"As Shot\">\n");
    const XmpOutcome asShotOut = inspectXmpBytes(asShotXml.data(), asShotXml.size(), "asshot.xmp");
    require(asShotOut.ok, "As Shot XMP inspect ok");
    const Json asShotPayload = Json::parse(asShotOut.value.reportJson).at("preset_payload");
    check(asShotPayload.at("source").at("is_raw") == false,
          "SPEC_845 §5.2: As Shot preset must emit source.is_raw == false");
    const Json& asShotVals = asShotPayload.at("values");
    check(!asShotVals.contains("color.white_balance.mode"),
          "SPEC_845 §5.2: As Shot preset must omit color.white_balance.*");
    const Json saveRasterReq = {
        {"data_dir", dataDir},
        {"name", "AsShot Raster"},
        {"values", asShotVals},
        {"is_raw", false},
        {"processing_version", 4},
        {"overwrite", false},
    };
    const GuiStoreResult savedRaster = savePresetFromRequestJson(saveRasterReq.dump());
    check(savedRaster.ok, "As Shot preset must save cleanly for raster targets (is_raw=false): " + savedRaster.message);
}

void testV5IncrementalWbConflictAndEndToEndRender() {
    TempDirGuard guard("rawlab-xmp-v5-e2e");
    const std::string dataDir = (guard.dir / "appdata").u8string();

    // 1. Both zero or missing Incremental* omits WB fields.
    {
        const std::string zeroXml = wrapXmp(
            "    crs:Name=\"ZeroInc\" crs:Exposure2012=\"0.2\" crs:IncrementalTemperature=\"0\" crs:IncrementalTint=\"0\">\n");
        const XmpOutcome out = inspectXmpBytes(zeroXml.data(), zeroXml.size(), "zero.xmp");
        require(out.ok, "zero Incremental* inspect failed");
        const Json payload = Json::parse(out.value.reportJson).at("preset_payload");
        check(payload.at("source").at("processing_version") == 5, "zero inc source.processing_version == 5");
        check(payload.at("source").at("is_raw") == false, "zero inc source.is_raw == false");
        check(!payload.at("values").contains("color.white_balance.mode"), "both-zero Incremental* omits WB mode");
    }

    // 2. IncrementalTemperature / IncrementalTint mapping at +-100, +-50, 0 and clamping.
    for (double u : {-100.0, -50.0, 50.0, 100.0}) {
        const std::string xml = wrapXmp(
            "    crs:Name=\"IncScale\" crs:WhiteBalance=\"Custom\" crs:IncrementalTemperature=\"" +
            std::to_string(u) + "\" crs:IncrementalTint=\"" + std::to_string(-u) + "\">\n");
        const XmpOutcome out = inspectXmpBytes(xml.data(), xml.size(), "inc.xmp");
        require(out.ok, "Incremental* scale inspect failed");
        const Json report = Json::parse(out.value.reportJson);
        const Json payload = report.at("preset_payload");
        const Json vals = payload.at("values");
        check(payload.at("source").at("is_raw") == false, "Incremental* sets is_raw=false");
        check(payload.at("source").at("processing_version") == 5, "Incremental* sets processing_version=5");
        check(vals.at("color.white_balance.mode") == "relative", "Incremental* sets mode=relative");
        check(isNear(vals.at("color.white_balance.temperature_kelvin").get<double>(),
                     static_cast<double>(displayV5RelativeWbKelvinFromSlider(u)), 1e-2),
              "IncrementalTemperature kelvin uses displayV5RelativeWbKelvinFromSlider");
        check(isNear(vals.at("color.white_balance.tint").get<double>(), -u, 1e-4), "IncrementalTint value");
        check(!hasSkippedKey(report, "crs:WhiteBalance"), "Custom WB with Incremental* not skipped");
    }
    {
        const std::string clampXml = wrapXmp(
            "    crs:Name=\"ClampInc\" crs:IncrementalTemperature=\"150\" crs:IncrementalTint=\"-140\">\n");
        const XmpOutcome out = inspectXmpBytes(clampXml.data(), clampXml.size(), "clamp.xmp");
        require(out.ok, "clamped Incremental* inspect failed");
        const Json vals = Json::parse(out.value.reportJson).at("preset_payload").at("values");
        check(isNear(vals.at("color.white_balance.temperature_kelvin").get<double>(),
                     static_cast<double>(displayV5RelativeWbKelvinFromSlider(100.0)), 1e-2),
              "IncrementalTemperature clamped to +100");
        check(isNear(vals.at("color.white_balance.tint").get<double>(), -100.0, 1e-4),
              "IncrementalTint clamped to -100");
    }

    // 3. Conflict: both RAW Temperature and Incremental* -> keep Temperature, skip Incremental* with reason.
    {
        const std::string conflictXml = wrapXmp(
            "    crs:Name=\"ConflictWB\" crs:WhiteBalance=\"Custom\" crs:Temperature=\"5600\" crs:Tint=\"-10\"\n"
            "    crs:IncrementalTemperature=\"25\" crs:IncrementalTint=\"15\">\n");
        const XmpOutcome out = inspectXmpBytes(conflictXml.data(), conflictXml.size(), "conflict.xmp");
        require(out.ok, "conflict WB inspect failed");
        const Json report = Json::parse(out.value.reportJson);
        const Json payload = report.at("preset_payload");
        const Json vals = payload.at("values");
        check(payload.at("source").at("is_raw") == true, "conflict keeps RAW is_raw=true");
        check(vals.at("color.white_balance.mode") == "temperature", "conflict keeps mode=temperature");
        check(isNear(vals.at("color.white_balance.temperature_kelvin").get<double>(), 5600.0), "conflict keeps Temperature");
        check(isNear(vals.at("color.white_balance.tint").get<double>(), -10.0), "conflict keeps Tint");
        check(hasSkippedKeyWithReason(report, "crs:IncrementalTemperature", "conflicting_relative_wb"),
              "conflict skips IncrementalTemperature");
        check(hasSkippedKeyWithReason(report, "crs:IncrementalTint", "conflicting_relative_wb"),
              "conflict skips IncrementalTint");
    }

    // 4. End-to-end synthetic XMP with all 11 basic sliders + IncrementalTemperature/IncrementalTint.
    const std::string fullV5Xml = wrapXmp(
        "    crs:PresetType=\"Normal\" crs:ProcessVersion=\"15.4\" crs:Name=\"Synthetic V5 Basic\"\n"
        "    crs:Exposure2012=\"+0.5\" crs:Contrast2012=\"20\" crs:Highlights2012=\"-40\" crs:Shadows2012=\"30\"\n"
        "    crs:Whites2012=\"15\" crs:Blacks2012=\"-10\" crs:Clarity2012=\"25\" crs:Dehaze=\"12\" crs:Texture=\"18\"\n"
        "    crs:Vibrance=\"22\" crs:Saturation=\"-15\"\n"
        "    crs:IncrementalTemperature=\"25\" crs:IncrementalTint=\"-12\">\n");
    const XmpOutcome fullOut = inspectXmpBytes(fullV5Xml.data(), fullV5Xml.size(), "synthetic_v5.xmp");
    require(fullOut.ok, "full synthetic v5 XMP inspect failed: " + fullOut.errorMessage);
    const Json fullReport = Json::parse(fullOut.value.reportJson);
    const Json importedPayload = fullReport.at("preset_payload");
    check(importedPayload.at("source").at("processing_version") == 5, "full v5 XMP processing_version == 5");
    check(importedPayload.at("source").at("is_raw") == false, "full v5 XMP is_raw == false");

    // Save to SQLite preset store and read back.
    const Json saveReq = {
        {"data_dir", dataDir},
        {"name", "Synthetic V5 Basic"},
        {"values", importedPayload.at("values")},
        {"is_raw", importedPayload.at("source").at("is_raw")},
        {"processing_version", importedPayload.at("source").at("processing_version")},
        {"overwrite", false},
    };
    const GuiStoreResult saved = savePresetFromRequestJson(saveReq.dump());
    require(saved.ok, "savePresetFromRequestJson v5 failed: " + saved.message);
    const std::string savedId = Json::parse(saved.resultJson).at("id").get<std::string>();

    sony2fuji_store* store = nullptr;
    require(sony2fuji_store_open(dataDir.c_str(), SONY2FUJI_STORE_PLATFORM_CANONICAL, &store) == SONY2FUJI_STATUS_OK && store,
            "sony2fuji_store_open for v5 e2e");
    int32_t foundPreset = 0;
    sony2fuji_blob blob{};
    require(sony2fuji_presets_get(store, savedId.c_str(), 0, &foundPreset, &blob) == SONY2FUJI_STATUS_OK && foundPreset == 1,
            "sony2fuji_presets_get v5 e2e");
    const Json savedPreset = Json::parse(std::string(static_cast<const char*>(blob.data), blob.size_bytes));
    sony2fuji_release_blob(&blob);
    sony2fuji_store_close(store);
    const Json presetPayload = savedPreset.at("payload");
    check(presetPayload.at("source").at("processing_version") == 5, "stored preset keeps processing_version == 5");

    auto prepareViaCAbi = [](const Json& payloadDoc, const Json& targetDoc) -> Json {
        const std::string pStr = payloadDoc.dump();
        const std::string tStr = targetDoc.dump();
        sony2fuji_blob outBlob{};
        sony2fuji_blob errBlob{};
        const sony2fuji_status st = sony2fuji_transfer_prepare_json(pStr.c_str(), tStr.c_str(), &outBlob, &errBlob);
        std::string errMsg;
        if (errBlob.data && errBlob.size_bytes > 0) {
            errMsg.assign(static_cast<const char*>(errBlob.data), errBlob.size_bytes);
        }
        sony2fuji_release_blob(&errBlob);
        require(st == SONY2FUJI_STATUS_OK, "sony2fuji_transfer_prepare_json failed: " + errMsg);
        const std::string outStr(static_cast<const char*>(outBlob.data), outBlob.size_bytes);
        sony2fuji_release_blob(&outBlob);
        return Json::parse(outStr);
    };

    // Apply preset to v5 raster target -> no version notice, and bit-identical render to direct recipe.
    const Json rasterTargetV5 = {
        {"kind", "sdr_raster"},
        {"platform", "macos"},
        {"processing_version", 5},
        {"lens_valid", false},
        {"supports_raw_denoise", false},
        {"available_looks", Json::array()},
        {"seed_payload", nullptr},
    };
    const Json rasterRes = prepareViaCAbi(presetPayload, rasterTargetV5);
    check(rasterRes.at("status") == "applied", "v5 raster transfer status applied");
    check(rasterRes.at("notices").empty(), "v5 preset on v5 raster emits no notices");
    const Json& st = rasterRes.at("state");

    auto buildEditFromState = [](const Json& s) {
        CanonicalEditState e{};
        e.processingVersion = ProcessingVersion::BasicV5;
        e.rasterInput = true;
        e.exposureEv = static_cast<float>(s.at("light.exposure").get<double>());
        e.contrast = static_cast<float>(s.at("light.contrast").get<double>());
        e.highlights = static_cast<float>(s.at("light.highlights").get<double>());
        e.shadows = static_cast<float>(s.at("light.shadows").get<double>());
        e.toneControls.whitePoint = static_cast<float>(s.at("tone.white_point").get<double>() / 100.0);
        e.toneControls.blackPoint = static_cast<float>(s.at("tone.black_point").get<double>() / 100.0);
        e.atmosphere.clarity = static_cast<float>(s.at("effects.clarity").get<double>() / 100.0);
        e.atmosphere.dehaze = static_cast<float>(s.at("effects.dehaze").get<double>() / 100.0);
        e.atmosphere.texture = static_cast<float>(s.at("effects.texture").get<double>() / 100.0);
        e.toneControls.vibrance = static_cast<float>(s.at("color.vibrance").get<double>() / 100.0);
        e.saturation = static_cast<float>(s.at("color.saturation").get<double>());
        if (s.at("color.white_balance.mode") == "relative") {
            e.whiteBalanceMode = RenderWhiteBalanceMode::Relative;
            e.temperatureKelvin = static_cast<float>(s.at("color.white_balance.temperature_kelvin").get<double>());
            e.tint = static_cast<float>(s.at("color.white_balance.tint").get<double>());
        }
        return e;
    };

    CanonicalEditState directEdit{};
    directEdit.processingVersion = ProcessingVersion::BasicV5;
    directEdit.rasterInput = true;
    directEdit.exposureEv = 0.5f;
    directEdit.contrast = 1.2f;
    directEdit.highlights = 0.4f;
    directEdit.shadows = 0.3f;
    directEdit.toneControls.whitePoint = 0.15f;
    directEdit.toneControls.blackPoint = -0.10f;
    directEdit.atmosphere.clarity = 0.25f;
    directEdit.atmosphere.dehaze = 0.12f;
    directEdit.atmosphere.texture = 0.18f;
    directEdit.toneControls.vibrance = 0.22f;
    directEdit.saturation = 0.85f;
    directEdit.whiteBalanceMode = RenderWhiteBalanceMode::Relative;
    directEdit.temperatureKelvin = displayV5RelativeWbKelvinFromSlider(25.0);
    directEdit.tint = -12.0f;

    const int w = 64, h = 48;
    std::vector<uint8_t> img(static_cast<size_t>(w) * h * 3u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
            img[idx + 0] = static_cast<uint8_t>(30 + (x * 190) / (w - 1));
            img[idx + 1] = static_cast<uint8_t>(40 + (y * 170) / (h - 1));
            img[idx + 2] = static_cast<uint8_t>(60 + ((x + y) * 140) / (w + h - 2));
        }
    }
    Pipeline::RenderExecutionOptions opt{};
    opt.inputType = RenderInputType::DisplayBuffer;
    opt.inputPixelFormat = PixelBufferFormat::RGB8;
    opt.inputPixels = img.data();
    opt.inputWidth = static_cast<uint32_t>(w);
    opt.inputHeight = static_cast<uint32_t>(h);
    opt.inputColorSpace = ColorSpace::sRGB;
    opt.inputIsLinear = false;
    opt.intent = RenderIntent::Final;
    opt.sizeMode = RenderSizeMode::Native;
    opt.outputTarget = RenderOutputTarget::Buffer;
    opt.outputFormat = RenderOutputFormat::RGB8;

    Pipeline pipe;
    OwnedPixelBuffer outFromXmp{};
    OwnedPixelBuffer outDirect{};
    require(pipe.applyEditState(buildEditFromState(st)) == RenderStatus::Ok &&
            pipe.renderWithOptions(opt, nullptr, &outFromXmp) == RenderStatus::Ok,
            "render from imported XMP preset failed");
    require(pipe.applyEditState(directEdit) == RenderStatus::Ok &&
            pipe.renderWithOptions(opt, nullptr, &outDirect) == RenderStatus::Ok,
            "render from direct recipe failed");
    require(outFromXmp.data && outDirect.data &&
            outFromXmp.width == outDirect.width && outFromXmp.height == outDirect.height &&
            outFromXmp.strideBytes == outDirect.strideBytes,
            "rendered buffer dimensions must match");
    const size_t nBytes = static_cast<size_t>(outFromXmp.height) * static_cast<size_t>(outFromXmp.strideBytes);
    check(std::memcmp(outFromXmp.data, outDirect.data, nBytes) == 0,
          "E2E XMP->preset->v5 raster render must be bit-identical to direct same-value recipe");

    // Apply exact same preset to v5 RAW target -> WB skipped with notice, all 11 basic sliders applied, no version notice.
    const Json rawTargetV5 = {
        {"kind", "sdr_raw"},
        {"platform", "macos"},
        {"processing_version", 5},
        {"as_shot_wb", Json::array({5200.0, 8.0})},
        {"lens_valid", true},
        {"supports_raw_denoise", true},
        {"available_looks", Json::array()},
        {"seed_payload", nullptr},
    };
    const Json rawRes = prepareViaCAbi(presetPayload, rawTargetV5);
    check(rawRes.at("status") == "applied", "v5 preset on v5 RAW applied");
    check(rawRes.at("notices") == Json::array({"ignored_relative_white_balance"}),
          "v5 preset on v5 RAW emits only ignored_relative_white_balance notice");
    const Json& rawSt = rawRes.at("state");
    check(rawSt.at("color.white_balance.mode") == "camera", "RAW target WB mode untouched");
    check(rawSt.at("color.white_balance.temperature_kelvin").is_null(), "RAW target WB kelvin untouched");
    check(rawSt.at("color.white_balance.tint").is_null(), "RAW target WB tint untouched");
    check(isNear(rawSt.at("light.exposure").get<double>(), 0.5), "RAW target got exposure");
    check(isNear(rawSt.at("light.contrast").get<double>(), 1.2), "RAW target got contrast");
    check(isNear(rawSt.at("light.highlights").get<double>(), 0.4), "RAW target got highlights");
    check(isNear(rawSt.at("light.shadows").get<double>(), 0.3), "RAW target got shadows");
    check(isNear(rawSt.at("tone.white_point").get<double>(), 15.0), "RAW target got white_point");
    check(isNear(rawSt.at("tone.black_point").get<double>(), -10.0), "RAW target got black_point");
    check(isNear(rawSt.at("effects.clarity").get<double>(), 25.0), "RAW target got clarity");
    check(isNear(rawSt.at("effects.dehaze").get<double>(), 12.0), "RAW target got dehaze");
    check(isNear(rawSt.at("effects.texture").get<double>(), 18.0), "RAW target got texture");
    check(isNear(rawSt.at("color.vibrance").get<double>(), 22.0), "RAW target got vibrance");
    check(isNear(rawSt.at("color.saturation").get<double>(), 0.85), "RAW target got saturation");

    // Apply same preset to v4 raster target -> retains target version and emits retained_target_processing_version.
    Json rasterTargetV4 = rasterTargetV5;
    rasterTargetV4["processing_version"] = 4;
    const Json v4Res = prepareViaCAbi(presetPayload, rasterTargetV4);
    check(v4Res.at("status") == "applied", "v5 preset on v4 raster applied");
    check(v4Res.at("notices") == Json::array({"retained_target_processing_version"}),
          "v5 preset on v4 target emits retained_target_processing_version notice");
}

void testHuePreservingCurveSwitchAndRefineSaturation() {
    TempDirGuard guard("rawlab-xmp-hue-preserving");
    const std::string dataDir = (guard.dir / "appdata").u8string();
    auto prepareViaCAbi = [](const Json& payloadDoc, const Json& targetDoc) -> Json {
        const std::string pStr = payloadDoc.dump();
        const std::string tStr = targetDoc.dump();
        sony2fuji_blob outBlob{};
        sony2fuji_blob errBlob{};
        const sony2fuji_status st = sony2fuji_transfer_prepare_json(pStr.c_str(), tStr.c_str(), &outBlob, &errBlob);
        std::string errMsg;
        if (errBlob.data && errBlob.size_bytes > 0) {
            errMsg.assign(static_cast<const char*>(errBlob.data), errBlob.size_bytes);
        }
        sony2fuji_release_blob(&errBlob);
        require(st == SONY2FUJI_STATUS_OK, "sony2fuji_transfer_prepare_json failed: " + errMsg);
        const std::string outStr(static_cast<const char*>(outBlob.data), outBlob.size_bytes);
        sony2fuji_release_blob(&outBlob);
        return Json::parse(outStr);
    };

    const std::string dipXmp = wrapXmp(
        "    crs:Name=\"DipCurve\" crs:CurveRefineSaturation=\"45\"\n"
        "    crs:ParametricShadows=\"+20\">\n"
        "   <crs:ToneCurvePV2012><rdf:Seq>"
        "<rdf:li>0, 0</rdf:li>"
        "<rdf:li>88, 188</rdf:li>"
        "<rdf:li>168, 76</rdf:li>"
        "<rdf:li>255, 255</rdf:li>"
        "</rdf:Seq></crs:ToneCurvePV2012>\n");

    // 1. 默认开关（per_channel）：下降点被抬平并报近似警告，CurveRefineSaturation 记入 skipped_items，不写新字段
    {
        const XmpOutcome pcOut = inspectXmpBytes(dipXmp.data(), dipXmp.size(), "dip-pc.xmp");
        require(pcOut.ok, "per_channel XMP inspect ok");
        const Json pcReport = Json::parse(pcOut.value.reportJson);
        const Json& pcVals = pcReport.at("preset_payload").at("values");
        check(!pcVals.at("light.curve").contains("algorithm"), "per_channel XMP omits light.curve.algorithm");
        check(!pcVals.at("light.curve").contains("refine_saturation"), "per_channel XMP omits refine_saturation");
        check(!pcVals.at("light.curve.parametric").contains("algorithm"), "per_channel XMP omits parametric.algorithm");
        const auto& pts = pcVals.at("light.curve").at("points");
        check(isNear(pts[2][1].get<double>(), 188.0 / 255.0), "per_channel XMP clamps decreasing y to previous y");
        bool sawApprox = false;
        for (const auto& w : pcReport.at("warning_items")) {
            if (w.value("code", "") == "tone_curve_adjusted_approximate") sawApprox = true;
        }
        check(sawApprox, "per_channel XMP emits tone_curve_adjusted_approximate on decreasing y");
    }

    // 2. 切到 hue_preserving：保留下降点且无近似警告，读取 CurveRefineSaturation=45，并可存入预设库
    {
        ScopedNewToneCurveAlgorithmForTesting hpScope(ToneCurveAlgorithm::HuePreserving);
        const XmpOutcome hpOut = inspectXmpBytes(dipXmp.data(), dipXmp.size(), "dip-hp.xmp");
        require(hpOut.ok, "hue_preserving XMP inspect ok");
        const Json hpReport = Json::parse(hpOut.value.reportJson);
        const Json& hpVals = hpReport.at("preset_payload").at("values");
        check(hpVals.at("light.curve").at("algorithm") == "hue_preserving",
              "hue_preserving XMP stamps light.curve.algorithm");
        check(isNear(hpVals.at("light.curve").at("refine_saturation").get<double>(), 45.0),
              "hue_preserving XMP maps CurveRefineSaturation=45");
        check(hpVals.at("light.curve.parametric").at("algorithm") == "hue_preserving",
              "hue_preserving XMP stamps light.curve.parametric.algorithm");
        const auto& pts = hpVals.at("light.curve").at("points");
        check(isNear(pts[2][1].get<double>(), 76.0 / 255.0),
              "hue_preserving XMP preserves decreasing y point (168, 76)");
        for (const auto& w : hpReport.at("warning_items")) {
            check(w.value("code", "") != "tone_curve_adjusted_approximate",
                  "hue_preserving XMP does not warn on decreasing y");
        }
        for (const auto& sk : hpReport.at("skipped_items")) {
            check(sk.value("key", "") != "crs:CurveRefineSaturation",
                  "hue_preserving XMP does not skip crs:CurveRefineSaturation");
        }

        const Json saveReq = {
            {"data_dir", dataDir},
            {"name", "Dip Hue Preserving"},
            {"values", hpVals},
            {"is_raw", false},
            {"processing_version", 5},
            {"overwrite", true},
        };
        const GuiStoreResult savedRes = savePresetFromRequestJson(saveReq.dump());
        check(savedRes.ok, "hue_preserving XMP values save cleanly into presets store: " + savedRes.message);

        // CurveRefineSaturation="0" 必须写出 0，而 "100" 必须省略
        const std::string zeroRefineXmp = wrapXmp(
            "    crs:Name=\"ZeroRefine\" crs:CurveRefineSaturation=\"0\">\n"
            "   <crs:ToneCurvePV2012><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>128, 160</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012>\n");
        const XmpOutcome zOut = inspectXmpBytes(zeroRefineXmp.data(), zeroRefineXmp.size(), "zero.xmp");
        require(zOut.ok, "CurveRefineSaturation=0 XMP inspect ok");
        const Json zCurve = Json::parse(zOut.value.reportJson).at("preset_payload").at("values").at("light.curve");
        check(zCurve.contains("refine_saturation") && isNear(zCurve.at("refine_saturation").get<double>(), 0.0),
              "CurveRefineSaturation=0 maps to explicit refine_saturation=0.0");

        const std::string defRefineXmp = wrapXmp(
            "    crs:Name=\"DefRefine\" crs:CurveRefineSaturation=\"100\">\n"
            "   <crs:ToneCurvePV2012><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>128, 160</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012>\n");
        const XmpOutcome dOut = inspectXmpBytes(defRefineXmp.data(), defRefineXmp.size(), "def100.xmp");
        require(dOut.ok, "CurveRefineSaturation=100 XMP inspect ok");
        const Json dCurve = Json::parse(dOut.value.reportJson).at("preset_payload").at("values").at("light.curve");
        check(!dCurve.contains("refine_saturation"),
              "CurveRefineSaturation=100 omits refine_saturation");

        // 点曲线有改动、同时显式带全零参数曲线时，两处都打上 hue_preserving 且可保存预设
        const std::string curvePlusZeroParamXmp = wrapXmp(
            "    crs:Name=\"PointPlusZeroParam\" crs:CurveRefineSaturation=\"60\"\n"
            "    crs:ParametricShadows=\"0\" crs:ParametricDarks=\"0\"\n"
            "    crs:ParametricLights=\"0\" crs:ParametricHighlights=\"0\"\n"
            "    crs:ParametricShadowSplit=\"25\" crs:ParametricMidtoneSplit=\"50\" crs:ParametricHighlightSplit=\"75\">\n"
            "   <crs:ToneCurvePV2012><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>128, 165</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012>\n");
        const XmpOutcome czOut = inspectXmpBytes(curvePlusZeroParamXmp.data(), curvePlusZeroParamXmp.size(), "cz.xmp");
        require(czOut.ok, "point curve + zero parametric XMP inspect ok");
        const Json czVals = Json::parse(czOut.value.reportJson).at("preset_payload").at("values");
        check(czVals.at("light.curve").at("algorithm") == "hue_preserving" &&
              czVals.at("light.curve.parametric").at("algorithm") == "hue_preserving",
              "active point curve + explicit zero parametric stamps hue_preserving on both");
        const GuiStoreResult czSaved = savePresetFromRequestJson(Json{
            {"data_dir", dataDir},
            {"name", "Point Plus Zero Param"},
            {"values", czVals},
            {"is_raw", true},
            {"processing_version", 5},
            {"overwrite", true},
        }.dump());
        check(czSaved.ok, "active point curve + explicit zero parametric saves cleanly: " + czSaved.message);
    }

    // 3. R1：只调了曝光（曲线全是默认值：参数全 0、分割点 25/50/75、两点直线，含残留 CurveRefineSaturation）时，
    // 开关打开与关闭输出必须逐字节相同；贴到老曲线或新曲线照片上都不改变目标照片的曲线算法
    for (const char* refineAttr : {"100", "50"}) {
        const std::string expOnlyXmp = wrapXmp(
            std::string("    crs:Name=\"ExposureOnly\" crs:Exposure2012=\"+0.65\" crs:CurveRefineSaturation=\"") + refineAttr + "\"\n"
            "    crs:ParametricShadows=\"0\" crs:ParametricDarks=\"0\"\n"
            "    crs:ParametricLights=\"0\" crs:ParametricHighlights=\"0\"\n"
            "    crs:ParametricShadowSplit=\"25\" crs:ParametricMidtoneSplit=\"50\" crs:ParametricHighlightSplit=\"75\">\n"
            "   <crs:ToneCurvePV2012><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012>\n"
            "   <crs:ToneCurvePV2012Red><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012Red>\n"
            "   <crs:ToneCurvePV2012Green><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012Green>\n"
            "   <crs:ToneCurvePV2012Blue><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012Blue>\n");

        const XmpOutcome offOut = inspectXmpBytes(expOnlyXmp.data(), expOnlyXmp.size(), "exponly.xmp");
        require(offOut.ok, "switch-off exposure-only XMP inspect ok");

        XmpOutcome onOut;
        {
            ScopedNewToneCurveAlgorithmForTesting hpScope(ToneCurveAlgorithm::HuePreserving);
            onOut = inspectXmpBytes(expOnlyXmp.data(), expOnlyXmp.size(), "exponly.xmp");
        }
        require(onOut.ok, "switch-on exposure-only XMP inspect ok");
        check(onOut.value.reportJson == offOut.value.reportJson,
              std::string("exposure-only XMP reportJson must be byte-identical to switch-off (CurveRefineSaturation=") + refineAttr + ")");

        const Json onReport = Json::parse(onOut.value.reportJson);
        const Json& onPayload = onReport.at("preset_payload");
        const Json& onVals = onPayload.at("values");
        check(!onVals.contains("light.curve"), "default-curve XMP must not synthesize light.curve");
        check(onVals.contains("light.curve.parametric"), "default-curve XMP retains explicit zero parametric reset");
        check(!onVals.at("light.curve.parametric").contains("algorithm"),
              "default-curve XMP parametric reset omits algorithm");

        // 贴到有老曲线的照片：保留老曲线和 per_channel 算法，仅把参数曲线归零并应用曝光
        const Json pcTarget = {
            {"kind", "sdr_raw"},
            {"platform", "macos"},
            {"processing_version", 5},
            {"values", {
                {"light.curve", {{"mode", "custom"}, {"points", {{0.0, 0.0}, {0.5, 0.64}, {1.0, 1.0}}}}},
                {"light.curve.apply_to_luminosity", true},
                {"light.curve.parametric", {
                    {"highlights", -25.0}, {"lights", 10.0}, {"darks", 0.0}, {"shadows", 0.0},
                    {"split_shadow", 0.25}, {"split_midtone", 0.50}, {"split_highlight", 0.75},
                }},
            }},
        };
        const Json pcApplied = prepareViaCAbi(onPayload, pcTarget);
        check(pcApplied.at("status") == "applied", "exposure-only XMP applies to per_channel photo");
        check(pcApplied.at("notices").empty(), "exposure-only XMP on per_channel photo emits no curve replacement notice");
        check(isNear(pcApplied.at("state").at("light.exposure").get<double>(), 0.65), "per_channel photo gets exposure");
        check(pcApplied.at("state").at("light.curve").at("mode") == "custom" &&
              !pcApplied.at("state").at("light.curve").contains("algorithm"),
              "per_channel photo keeps old point curve and algorithm");
        check(pcApplied.at("state").at("light.curve.apply_to_luminosity") == true,
              "per_channel photo keeps apply_to_luminosity=true");
        check(isNear(pcApplied.at("state").at("light.curve.parametric").at("highlights").get<double>(), 0.0) &&
              !pcApplied.at("state").at("light.curve.parametric").contains("algorithm"),
              "per_channel photo parametric reset stays per_channel");

        // 贴到有新曲线的照片：保留新曲线、优化饱和度和 hue_preserving 算法，仅把参数曲线归零并应用曝光
        const Json hpTarget = {
            {"kind", "sdr_raw"},
            {"platform", "macos"},
            {"processing_version", 5},
            {"values", {
                {"light.curve", {
                    {"mode", "custom"},
                    {"points", {{0.0, 0.0}, {0.35, 0.78}, {0.65, 0.24}, {1.0, 1.0}}},
                    {"algorithm", "hue_preserving"},
                    {"refine_saturation", 45.0},
                }},
                {"light.curve.parametric", {
                    {"highlights", 30.0}, {"lights", 0.0}, {"darks", -15.0}, {"shadows", 0.0},
                    {"split_shadow", 0.25}, {"split_midtone", 0.50}, {"split_highlight", 0.75},
                    {"algorithm", "hue_preserving"},
                }},
            }},
        };
        const Json hpApplied = prepareViaCAbi(onPayload, hpTarget);
        check(hpApplied.at("status") == "applied", "exposure-only XMP applies to hue_preserving photo");
        check(hpApplied.at("notices").empty(), "exposure-only XMP on hue_preserving photo emits no curve replacement notice");
        check(isNear(hpApplied.at("state").at("light.exposure").get<double>(), 0.65), "hue_preserving photo gets exposure");
        check(hpApplied.at("state").at("light.curve").at("algorithm") == "hue_preserving" &&
              isNear(hpApplied.at("state").at("light.curve").at("refine_saturation").get<double>(), 45.0),
              "hue_preserving photo keeps hue_preserving point curve and refine_saturation");
        check(isNear(hpApplied.at("state").at("light.curve.parametric").at("highlights").get<double>(), 0.0) &&
              hpApplied.at("state").at("light.curve.parametric").at("algorithm") == "hue_preserving",
              "hue_preserving photo parametric reset keeps hue_preserving algorithm");
    }
}

}

TEST_MAIN(
    testParametricPresetAndSqliteBridge();
    testSpecSkippedAndCurveEdgeCases();
    testEnhancedProfileRgbAndLookTables();
    testBlackAndWhitePreset();
    testMaliciousAndMalformedSecurityInputs();
    testZeroSidecarInvariant();
    testCAbiErrorAndMemoryGuards();
    testAdversarialSecurityAndBoundaryProbes();
    testDcTitleAndStructuredWarnings();
    testNonWbAndAsShotRasterCompatibility();
    testV5IncrementalWbConflictAndEndToEndRender();
    testHuePreservingCurveSwitchAndRefineSaturation();
)
