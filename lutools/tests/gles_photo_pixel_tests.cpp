#define SONY2FUJI_GLES_VM_IMPLEMENT
#include "base/area_resample.h"
#include "test_harness.h"
#include "gles_spirv_vm.h"

#include "domain/effects/chroma_denoise.h"
#include "domain/color/lut_interpolation.h"
#include "domain/color/photo_color.h"
#include "domain/color/photo_color_grading.h"
#include "domain/effects/photo_effects.h"
#include "domain/effects/photo_film_optics.h"
#include "domain/color/photo_gamut.h"
#include "domain/color/photo_lut.h"
#include "domain/color/photo_rendering.h"
#include "base/quantize_dither.h"
#include "domain/tone/photo_tone_controls.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/color/photo_bw_mixer.h"
#include "domain/color/photo_calibration.h"
#include "domain/color/photo_point_color.h"
#include "domain/color/photo_selective_color.h"
#include "domain/tone/photo_tone_curve.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_texture_v5.h"
#include "domain/effects/photo_defringe.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/photo_spot_heal.h"
#include "sony2fuji/dcp_look.h"
#include "backends/gpu/gles/gles_photo.h"
#include "backends/gpu/d3d11/d3d11_photo_shader.h"
#include "backends/gpu/common/photo_tone_curve_shader.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/lut_parser.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using rawlab::test::checkPass;
sony2fuji_request makeBaseRequest(int width, int height) {
    sony2fuji_request r{};
    r.version = SONY2FUJI_REQUEST_VERSION;
    r.struct_size = sizeof(r);
    r.input_type = SONY2FUJI_INPUT_BUFFER;
    r.input_width = static_cast<uint32_t>(width);
    r.input_height = static_cast<uint32_t>(height);
    r.brightness = 1.f;
    r.contrast = 1.f;
    r.saturation = 1.f;
    r.lut_strength = 1.f;
    r.intent = SONY2FUJI_INTENT_FINAL;
    return r;
}

std::shared_ptr<sony2fuji::LUT3D> buildSyntheticLut(
    const std::string& gamma, const std::string& gamut, int size, bool swapChannels, bool limitedDomain) {
    std::ostringstream ss;
    ss << "#Gamma:" << gamma << "\n#Gamut:" << gamut << "\nLUT_3D_SIZE " << size << '\n';
    if (limitedDomain) {
        ss << "DOMAIN_MIN 0.10 0.15 0.05\nDOMAIN_MAX 0.90 0.85 0.95\n";
    }
    const float denom = static_cast<float>(size - 1);
    for (int b = 0; b < size; ++b) {
        for (int g = 0; g < size; ++g) {
            for (int r = 0; r < size; ++r) {
                const float nr = static_cast<float>(r) / denom;
                const float ng = static_cast<float>(g) / denom;
                const float nb = static_cast<float>(b) / denom;
                const float outR = swapChannels ? (0.08f + 0.82f * nb) : (0.05f + 0.85f * std::pow(nr, 0.9f));
                const float outG = 0.04f + 0.86f * (swapChannels ? (nr * 0.15f + ng * 0.85f) : ng);
                const float outB = swapChannels ? (0.06f + 0.80f * nr) : (0.07f + 0.82f * std::pow(nb, 1.1f));
                ss << outR << ' ' << outG << ' ' << outB << '\n';
            }
        }
    }
    auto lut = std::make_shared<sony2fuji::LUT3D>();
    if (lut->loadFromData(ss.str()) != sony2fuji::ErrorCode::Success) return nullptr;
    return lut;
}

sony2fuji::ImageData makeColorfulTestImage(int width, int height) {
    sony2fuji::ImageData img(width, height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t idx = size_t(y) * width + x;
            const float fx = static_cast<float>(x) / std::max(1, width - 1);
            const float fy = static_cast<float>(y) / std::max(1, height - 1);
            const int sector = (y * width + x) % 6;
            sony2fuji::RGB p;
            if (sector == 0) p = {0.04f + 0.50f * fx, 0.02f + 0.06f * fy, 0.01f + 0.04f * fy};
            else if (sector == 1) p = {0.03f + 0.05f * fx, 0.05f + 0.55f * fy, 0.02f + 0.08f * fx};
            else if (sector == 2) p = {0.02f + 0.07f * fy, 0.04f + 0.08f * fx, 0.06f + 0.60f * fx};
            else if (sector == 3) p = {0.45f * fx + 0.10f, 0.42f * fx + 0.08f, 0.05f * fy};
            else if (sector == 4) p = {0.35f * fy + 0.08f, 0.06f * fx, 0.48f * fx + 0.12f};
            else p = {0.06f + 0.85f * fx, 0.06f + 0.85f * fy, 0.06f + 0.85f * (1.f - fx)};
            img.pixels[idx] = p;
        }
    }
    return img;
}

float builtinToneCurve(float x, float amount) {
    const float s = (amount > 0.f ? 1.f : (amount < 0.f ? -1.f : 0.f)) * std::pow(std::abs(amount), 1.2f);
    const float p0 = std::clamp(0.25f - s * 0.2f, 0.f, 1.f);
    const float p1 = std::clamp(0.5f + s * 0.05f, 0.f, 1.f);
    const float p2 = std::clamp(0.75f + s * 0.2f, 0.f, 1.f);
    x = std::clamp(x, 0.f, 1.f);
    if (x <= 0.25f) return x * 4.f * p0;
    if (x <= 0.5f) return p0 + (p1 - p0) * ((x - 0.25f) * 4.f);
    if (x <= 0.75f) return p1 + (p2 - p1) * ((x - 0.5f) * 4.f);
    return p2 + (1.f - p2) * ((x - 0.75f) * 4.f);
}

sony2fuji::RGB cpuEvaluatePixel(
    const sony2fuji::RGB& inputColor,
    const sony2fuji::ColorConverter::Matrix3x3& toSrgb,
    const sony2fuji::ColorConverter::Matrix3x3& toFGamut,
    const sony2fuji_request& request,
    const std::shared_ptr<sony2fuji::LUT3D>& lut,
    const sony2fuji::RGB& relativeWB,
    const sony2fuji::ToneControlsOptions& toneControls,
    const sony2fuji::HslOptions& hsl,
    const sony2fuji::ColorGradingOptions& colorGrading,
    const sony2fuji::ToneCurve& customCurve,
    const std::array<sony2fuji::ToneCurve, 3>& channelCurves = {},
    bool curveApplyToLuminosity = false,
    const sony2fuji::ToneCurveParametricConfig& parametricCfg = {}) {
    auto matMul = [](const sony2fuji::ColorConverter::Matrix3x3& m, const sony2fuji::RGB& v) {
        return sony2fuji::RGB(
            m[0][0] * v.r + m[0][1] * v.g + m[0][2] * v.b,
            m[1][0] * v.r + m[1][1] * v.g + m[1][2] * v.b,
            m[2][0] * v.r + m[2][1] * v.g + m[2][2] * v.b);
    };
    const float exposure = std::exp2(request.exposure_ev) * request.brightness;
    const sony2fuji::RGB conv = matMul(toSrgb, inputColor);
    const sony2fuji::RGB linear(
        conv.r * exposure * relativeWB.r,
        conv.g * exposure * relativeWB.g,
        conv.b * exposure * relativeWB.b);
    sony2fuji::RGB pixel(
        sony2fuji::neutralDisplay(linear.r),
        sony2fuji::neutralDisplay(linear.g),
        sony2fuji::neutralDisplay(linear.b));

    if (lut && request.lut_strength > 0.f) {
        const auto dMin = lut->domainMin();
        const auto dMax = lut->domainMax();
        sony2fuji::RGB lutInput = pixel;
        if (lut->inputTransfer() != sony2fuji::LUTTransfer::SRGB) {
            const auto fgamut = matMul(toFGamut, linear);
            lutInput = {
                std::clamp(sony2fuji::encodePhotoLog(fgamut.r, lut->inputTransfer()), 0.f, 1.f),
                std::clamp(sony2fuji::encodePhotoLog(fgamut.g, lut->inputTransfer()), 0.f, 1.f),
                std::clamp(sony2fuji::encodePhotoLog(fgamut.b, lut->inputTransfer()), 0.f, 1.f)};
        }
        const float nr = std::clamp((lutInput.r - dMin.r) / (dMax.r - dMin.r), 0.f, 1.f);
        const float ng = std::clamp((lutInput.g - dMin.g) / (dMax.g - dMin.g), 0.f, 1.f);
        const float nb = std::clamp((lutInput.b - dMin.b) / (dMax.b - dMin.b), 0.f, 1.f);
        std::vector<sony2fuji::RGB> table;
        const int sz = lut->getSize();
        table.reserve(size_t(sz) * sz * sz);
        for (int b = 0; b < sz; ++b) {
            for (int g = 0; g < sz; ++g) {
                for (int r = 0; r < sz; ++r) {
                    table.push_back(lut->getValue(r, g, b));
                }
            }
        }
        sony2fuji::RGB look = sony2fuji::detail::interpolateLUT(table.data(), sz, nr, ng, nb);
        if (lut->outputTransfer() != sony2fuji::LUTTransfer::Display) {
            look = {
                sony2fuji::neutralDisplay(sony2fuji::decodePhotoLog(look.r, lut->outputTransfer())),
                sony2fuji::neutralDisplay(sony2fuji::decodePhotoLog(look.g, lut->outputTransfer())),
                sony2fuji::neutralDisplay(sony2fuji::decodePhotoLog(look.b, lut->outputTransfer()))};
        }
        const float s = request.lut_strength;
        pixel = {
            pixel.r + (look.r - pixel.r) * s,
            pixel.g + (look.g - pixel.g) * s,
            pixel.b + (look.b - pixel.b) * s};
    }

    pixel = sony2fuji::applyBlackWhite(pixel, toneControls);
    const float hi = std::clamp(request.highlights, -1.f, 1.f);
    const float sh = std::clamp(request.shadows, -1.f, 1.f);
    if (hi != 0.f || sh != 0.f) {
        const float lum = pixel.r * 0.2126f + pixel.g * 0.7152f + pixel.b * 0.0722f;
        float adj = lum;
        if (sh != 0.f) adj = std::pow(std::clamp(adj, 0.f, 1.f), 1.f - sh * 0.5f);
        if (hi != 0.f) adj = 1.f - std::pow(1.f - std::clamp(adj, 0.f, 1.f), 1.f - hi * 0.5f);
        if (lum > 0.f) pixel = {pixel.r * (adj / lum), pixel.g * (adj / lum), pixel.b * (adj / lum)};
        else pixel = {adj, adj, adj};
    }
    const sony2fuji::ToneCurveParametric parametric(parametricCfg);
    const bool masterActive = parametric.active() || customCurve.active() || request.tone_curve != 0.f;
    auto evalMaster = [&](float v) -> float {
        if (parametric.active()) v = static_cast<float>(parametric.evaluate(v));
        if (customCurve.active()) return static_cast<float>(customCurve.evaluate(v));
        if (request.tone_curve != 0.f) return builtinToneCurve(v, request.tone_curve);
        return v;
    };
    if (masterActive) {
        if (curveApplyToLuminosity) {
            const sony2fuji::RGB pL(
                sony2fuji::GammaConverter::removeSRGBGamma(pixel.r),
                sony2fuji::GammaConverter::removeSRGBGamma(pixel.g),
                sony2fuji::GammaConverter::removeSRGBGamma(pixel.b));
            const float Y = pL.g + 0.2126f * (pL.r - pL.g) + 0.0722f * (pL.b - pL.g);
            const float u = sony2fuji::GammaConverter::applySRGBGamma(std::max(0.f, Y));
            const float uPrime = evalMaster(u);
            const float Yp = sony2fuji::GammaConverter::removeSRGBGamma(uPrime);
            const float Y0 = sony2fuji::GammaConverter::removeSRGBGamma(evalMaster(0.f));
            if (Yp <= 0.f) {
                pixel = {0.f, 0.f, 0.f};
            } else if (Yp >= 1.f) {
                pixel = {1.f, 1.f, 1.f};
            } else if (Y <= 1e-7f) {
                pixel = {uPrime, uPrime, uPrime};
            } else {
                const float s = std::max(0.f, Yp - Y0) / Y;
                const sony2fuji::RGB delta((pL.r - Y) * s, (pL.g - Y) * s, (pL.b - Y) * s);
                float t = 1.f;
                for (float d : {delta.r, delta.g, delta.b}) {
                    if (d > 0.f) t = std::min(t, (1.f - Yp) / d);
                    else if (d < 0.f) t = std::min(t, -Yp / d);
                }
                const sony2fuji::RGB outL(
                    std::clamp(Yp + delta.r * t, 0.f, 1.f),
                    std::clamp(Yp + delta.g * t, 0.f, 1.f),
                    std::clamp(Yp + delta.b * t, 0.f, 1.f));
                pixel = {
                    sony2fuji::GammaConverter::applySRGBGamma(outL.r),
                    sony2fuji::GammaConverter::applySRGBGamma(outL.g),
                    sony2fuji::GammaConverter::applySRGBGamma(outL.b)};
            }
        } else {
            pixel = {evalMaster(pixel.r), evalMaster(pixel.g), evalMaster(pixel.b)};
        }
    }
    if (channelCurves[0].active()) pixel.r = static_cast<float>(channelCurves[0].evaluate(pixel.r));
    if (channelCurves[1].active()) pixel.g = static_cast<float>(channelCurves[1].evaluate(pixel.g));
    if (channelCurves[2].active()) pixel.b = static_cast<float>(channelCurves[2].evaluate(pixel.b));
    const float contrast = std::clamp(request.contrast, 0.f, 2.f);
    const float saturation = std::clamp(request.saturation, 0.f, 2.f);
    if (contrast != 1.f || saturation != 1.f) {
        pixel = {(pixel.r - 0.5f) * contrast + 0.5f, (pixel.g - 0.5f) * contrast + 0.5f,
                 (pixel.b - 0.5f) * contrast + 0.5f};
        const float lum = pixel.r * 0.2126f + pixel.g * 0.7152f + pixel.b * 0.0722f;
        pixel = {lum + (pixel.r - lum) * saturation, lum + (pixel.g - lum) * saturation,
                 lum + (pixel.b - lum) * saturation};
    }
    pixel = sony2fuji::applyVibrance(pixel, toneControls);
    pixel = sony2fuji::applyHsl(pixel, hsl);
    pixel = sony2fuji::applyColorGrading(pixel, colorGrading);
    return pixel;
}

sony2fuji::ImageData bilinearResize(const sony2fuji::ImageData& src, uint32_t outW, uint32_t outH) {
    sony2fuji::ImageData dst(static_cast<int>(outW), static_cast<int>(outH));
    const float sx = outW == 1 ? 0.f : float(src.width - 1) / float(outW - 1);
    const float sy = outH == 1 ? 0.f : float(src.height - 1) / float(outH - 1);
    for (uint32_t y = 0; y < outH; ++y) {
        for (uint32_t x = 0; x < outW; ++x) {
            const float px = std::min(float(x) * sx, float(src.width - 1));
            const float py = std::min(float(y) * sy, float(src.height - 1));
            const uint32_t x0 = static_cast<uint32_t>(std::floor(px));
            const uint32_t y0 = static_cast<uint32_t>(std::floor(py));
            const uint32_t x1 = std::min<uint32_t>(x0 + 1, static_cast<uint32_t>(src.width - 1));
            const uint32_t y1 = std::min<uint32_t>(y0 + 1, static_cast<uint32_t>(src.height - 1));
            const float tx = px - float(x0);
            const float ty = py - float(y0);
            auto mixRgb = [](const sony2fuji::RGB& a, const sony2fuji::RGB& b, float t) {
                return sony2fuji::RGB(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t);
            };
            const auto top = mixRgb(src.pixels[size_t(y0) * src.width + x0], src.pixels[size_t(y0) * src.width + x1], tx);
            const auto bot = mixRgb(src.pixels[size_t(y1) * src.width + x0], src.pixels[size_t(y1) * src.width + x1], tx);
            dst.pixels[size_t(y) * outW + x] = mixRgb(top, bot, ty);
        }
    }
    return dst;
}

sony2fuji::ImageData cpuRenderPhoto(
    const sony2fuji::ImageData& input,
    sony2fuji::ColorSpace inputSpace,
    const sony2fuji_request& request,
    const std::shared_ptr<sony2fuji::LUT3D>& lut,
    const sony2fuji::RGB& relativeWB,
    uint32_t outW, uint32_t outH,
    const sony2fuji::PhotoEffectsOptions& effects,
    const sony2fuji::HslOptions& hsl,
    const sony2fuji::ToneControlsOptions& toneControls,
    const sony2fuji::ColorGradingOptions& colorGrading,
    const sony2fuji::ToneCurve& customCurve,
    const std::array<sony2fuji::ToneCurve, 3>& channelCurves = {},
    bool curveApplyToLuminosity = false,
    const sony2fuji::ToneCurveParametricConfig& parametricCfg = {}) {
    const auto toSrgb = sony2fuji::ColorConverter::getConversionMatrix(inputSpace, sony2fuji::ColorSpace::sRGB);
    const auto toFGamut = sony2fuji::photoLUTInputMatrix(lut ? lut->inputTransfer() : sony2fuji::LUTTransfer::FLog2);
    const bool previewResizeFirst = request.intent == SONY2FUJI_INTENT_PREVIEW && !effects.active();

    sony2fuji::ImageData src = previewResizeFirst ? bilinearResize(input, outW, outH) : input;
    sony2fuji::ImageData evaluated(src.width, src.height);
    for (size_t i = 0; i < src.pixels.size(); ++i) {
        evaluated.pixels[i] = cpuEvaluatePixel(
            src.pixels[i], toSrgb, toFGamut, request, lut, relativeWB, toneControls, hsl, colorGrading,
            customCurve, channelCurves, curveApplyToLuminosity, parametricCfg);
    }
    if (effects.active()) {
        sony2fuji::applyPhotoEffects(evaluated, effects);
    }
    if (!previewResizeFirst && (static_cast<uint32_t>(evaluated.width) != outW || static_cast<uint32_t>(evaluated.height) != outH)) {
        return bilinearResize(evaluated, outW, outH);
    }
    return evaluated;
}

float maxPixelDiff(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    if (a.width != b.width || a.height != b.height || a.pixels.size() != b.pixels.size()) {
        return std::numeric_limits<float>::infinity();
    }
    float maxDiff = 0.f;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        const auto& pa = a.pixels[i];
        const auto& pb = b.pixels[i];
        if (!std::isfinite(pa.r) || !std::isfinite(pa.g) || !std::isfinite(pa.b)) {
            return std::numeric_limits<float>::infinity();
        }
        maxDiff = std::max(maxDiff, std::abs(pa.r - pb.r));
        maxDiff = std::max(maxDiff, std::abs(pa.g - pb.g));
        maxDiff = std::max(maxDiff, std::abs(pa.b - pb.b));
    }
    return maxDiff;
}

sony2fuji::RenderParams toParams(
    const sony2fuji_request& req,
    const std::shared_ptr<sony2fuji::LUT3D>& lut = {},
    const sony2fuji::RGB& relativeWB = {1.f, 1.f, 1.f},
    const sony2fuji::PhotoEffectsOptions& effects = {},
    int chromaDenoise = 0,
    bool preserveSourceResolution = false,
    const sony2fuji::HslOptions& hsl = {},
    const sony2fuji::ToneControlsOptions& toneControls = {},
    const sony2fuji::ColorGradingOptions& colorGrading = {},
    const sony2fuji::ToneCurve& customCurve = {},
    const std::array<sony2fuji::ToneCurve, 3>& channelCurves = {},
    bool curveApplyToLuminosity = false,
    const sony2fuji::ToneCurveParametricConfig& parametric = {}) {
    sony2fuji::RenderParams params;
    params.exposureEV = req.exposure_ev;
    params.brightness = req.brightness;
    params.contrast = req.contrast;
    params.saturation = req.saturation;
    params.highlights = req.highlights;
    params.shadows = req.shadows;
    params.toneCurve = req.tone_curve;
    params.lutStrength = req.lut_strength;
    params.lut = lut;
    params.relativeWB = relativeWB;
    params.effects = effects;
    params.chromaDenoise = chromaDenoise;
    params.preserveSourceResolution = preserveSourceResolution;
    params.hsl = hsl;
    params.toneControls = toneControls;
    params.colorGrading = colorGrading;
    params.customCurve = customCurve;
    params.channelCurves = channelCurves;
    params.curveApplyToLuminosity = curveApplyToLuminosity;
    params.parametricCurve = parametric;
    params.intent = req.intent == SONY2FUJI_INTENT_PREVIEW
        ? sony2fuji::RenderIntent::Preview
        : sony2fuji::RenderIntent::Final;
    return params;
}

void testPixelAndTextureContract() {
    rawlabtest::resetGlesVmState();
    sony2fuji::GlesPhotoRenderer renderer;
    const auto flogLut = buildSyntheticLut("F-Log to ITU-R BT.709", "F-Gamut to ITU-R BT.709", 5, false, true);
    const auto srgbLut = buildSyntheticLut("sRGB to sRGB", "ITU-R BT.709 to ITU-R BT.709", 5, true, true);
    checkPass(srgbLut != nullptr && srgbLut->inputTransfer() == sony2fuji::LUTTransfer::SRGB,
          "Synthetic sRGB input LUT loads cleanly");

    const auto input = makeColorfulTestImage(6, 4);
    auto req = makeBaseRequest(6, 4);
    sony2fuji::ImageData output;

    glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
    const bool flogOk = renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req, flogLut), 6, 4, 1, output);
    const auto& stats = rawlabtest::glesVmStats();
    checkPass(flogOk && stats.texImage3DCalls == 1, "glTexImage3D uploads 3D LUT texture once");
    checkPass(stats.lastTexUnpackAlignment == 1,
          "GLES photo sets GL_UNPACK_ALIGNMENT = 1 before glTexImage3D (got " +
          std::to_string(stats.lastTexUnpackAlignment) + ")");
    checkPass(stats.lastTexInternalFormat == GL_RGBA32F &&
          stats.lastTexFormat == GL_RGBA &&
          stats.lastTexType == GL_FLOAT &&
          stats.lastTexMinFilter == GL_NEAREST &&
          stats.lastTexMagFilter == GL_NEAREST &&
          stats.lastTexWrapS == GL_CLAMP_TO_EDGE &&
          stats.lastTexWrapT == GL_CLAMP_TO_EDGE &&
          stats.lastTexWrapR == GL_CLAMP_TO_EDGE,
          "GLES 3D LUT texture uses RGBA32F/RGBA/FLOAT NEAREST CLAMP_TO_EDGE pixel contract");

    glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
    const bool srgbOk = renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req, srgbLut), 6, 4, 2, output);
    checkPass(srgbOk, "GLES photo renderer accepts LUTTransfer::SRGB (P2-10 / C29)");
    checkPass(stats.lastTexUnpackAlignment == 1,
          "GLES sRGB LUT upload preserves GL_UNPACK_ALIGNMENT = 1 (got " +
          std::to_string(stats.lastTexUnpackAlignment) + ")");

    sony2fuji::ImageData badInput = input;
    badInput.pixels.pop_back();
    checkPass(!renderer.render(badInput, sony2fuji::ColorSpace::sRGB, toParams(req), 6, 4, 0, output),
          "Rejects mismatched pixel buffer length");
    checkPass(!renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req), 0, 4, 0, output),
          "Rejects zero output width");
    checkPass(!renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req, nullptr, {1.f, 1.f, 1.f}, {}, 3), 6, 4, 0, output),
          "Rejects out-of-range chromaDenoise mode");

    const auto contractCpuLut = buildSyntheticLut("F-Log to ITU-R BT.709", "F-Gamut to ITU-R BT.709", 3, false, false);
    if (contractCpuLut) {
        const auto vltText = std::string("#Gamma:F-Log to Display\n#Gamut:F-Gamut to ITU-R BT.709\nLUT_3D_SIZE 2\n") +
                             "0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
        auto vlt = std::make_shared<sony2fuji::LUT3D>();
        if (vlt->loadFromData(vltText, true) == sony2fuji::ErrorCode::Success) {
            checkPass(!renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req, vlt), 6, 4, 0, output),
                  "Rejects requiresCPU() VLT LUT");
        }
    }
}

void testShaderBranchesPixelParity() {
    rawlabtest::glesVmStats().resetCounters();
    sony2fuji::GlesPhotoRenderer renderer;
    const auto input = makeColorfulTestImage(8, 6);
    const sony2fuji::RGB wb{1.15f, 1.0f, 0.88f};

    const auto flogLut = buildSyntheticLut("F-Log to ITU-R BT.709", "F-Gamut to ITU-R BT.709", 5, true, true);
    const auto flog2ToFlogLut = buildSyntheticLut("F-Log2 to F-Log", "F-Gamut to ITU-R BT.709", 5, false, false);
    const auto flog2ToFlog2Lut = buildSyntheticLut("F-Log2 to F-Log2", "F-Gamut to ITU-R BT.709", 5, true, false);
    const auto srgbLut = buildSyntheticLut("sRGB to sRGB", "ITU-R BT.709 to ITU-R BT.709", 5, true, true);
    checkPass(flogLut && flog2ToFlogLut && flog2ToFlog2Lut && srgbLut, "All parity LUTs load");

    sony2fuji::ToneControlsOptions tc;
    tc.blackPoint = 0.10f;
    tc.whitePoint = -0.12f;
    tc.vibrance = 0.45f;

    sony2fuji::HslOptions hsl;
    hsl.hue = {8.f, -10.f, 12.f, -8.f, 6.f, -14.f, 10.f, -6.f};
    hsl.saturation = {15.f, -12.f, 20.f, 10.f, -15.f, 18.f, -10.f, 14.f};
    hsl.lightness = {5.f, -8.f, 10.f, -5.f, 8.f, -6.f, 4.f, -9.f};

    sony2fuji::ColorGradingOptions cg;
    cg.wheels[0] = {25.f, 30.f};
    cg.wheels[1] = {140.f, 22.f};
    cg.wheels[2] = {260.f, 28.f};

    sony2fuji::ColorGradingOptions cgV2;
    cgV2.wheels[0] = {25.f, 30.f, -35.f};
    cgV2.wheels[1] = {140.f, 22.f, 20.f};
    cgV2.wheels[2] = {260.f, 28.f, 45.f};
    cgV2.global = {310.f, 30.f, -15.f};
    cgV2.blending = 75.f;
    cgV2.balance = -30.f;

    sony2fuji::ToneCurveConfig curveCfg{};
    curveCfg.mode = sony2fuji::ToneCurveMode::Custom;
    curveCfg.count = 4;
    curveCfg.points[0] = {0.0, 0.0};
    curveCfg.points[1] = {0.25, 0.20};
    curveCfg.points[2] = {0.72, 0.80};
    curveCfg.points[3] = {1.0, 1.0};
    const sony2fuji::ToneCurve customCurve(curveCfg);

    struct CaseSpec {
        std::string name;
        sony2fuji::ColorSpace space;
        std::shared_ptr<sony2fuji::LUT3D> lut;
        float exposureEv;
        float brightness;
        float lutStrength;
        float highlights;
        float shadows;
        float contrast;
        float saturation;
        float toneCurve;
        bool useCustomCurve;
        bool useToneControls;
        bool useHsl;
        int colorGradingMode;
    };

    const std::vector<CaseSpec> cases = {
        {"neutral + AdobeRGB gamut + exposure", sony2fuji::ColorSpace::AdobeRGB, nullptr, -0.35f, 1.1f, 0.f, 0.f, 0.f, 1.f, 1.f, 0.f, false, false, false, 0},
        {"FLog->Display LUT + limited domain + partial strength", sony2fuji::ColorSpace::sRGB, flogLut, 0.25f, 1.0f, 0.72f, 0.f, 0.f, 1.f, 1.f, 0.f, false, false, false, 0},
        {"FLog2->FLog log-output decode", sony2fuji::ColorSpace::sRGB, flog2ToFlogLut, 0.f, 1.0f, 1.0f, 0.f, 0.f, 1.f, 1.f, 0.f, false, false, false, 0},
        {"FLog2->FLog2 log-output decode", sony2fuji::ColorSpace::sRGB, flog2ToFlog2Lut, 0.1f, 0.95f, 0.85f, 0.f, 0.f, 1.f, 1.f, 0.f, false, false, false, 0},
        {"SRGB->Display LUT branch (P2-10 / C29)", sony2fuji::ColorSpace::AdobeRGB, srgbLut, 0.15f, 1.05f, 0.80f, 0.f, 0.f, 1.f, 1.f, 0.f, false, false, false, 0},
        {"Highlights/Shadows + Contrast/Saturation + Builtin Curve + Black/White/Vibrance + HSL + ColorGrading",
         sony2fuji::ColorSpace::sRGB, flogLut, 0.0f, 1.0f, 0.65f, -0.45f, 0.55f, 1.22f, 1.28f, 0.45f, false, true, true, 1},
        {"ColorGrading v2 (luminance + global + blending + balance)",
         sony2fuji::ColorSpace::sRGB, flogLut, 0.0f, 1.0f, 0.65f, -0.45f, 0.55f, 1.22f, 1.28f, 0.45f, false, true, true, 2},
        {"Custom PCHIP ToneCurve + FLog2 LUT", sony2fuji::ColorSpace::sRGB, flog2ToFlogLut, 0.f, 1.f, 0.9f, 0.2f, -0.2f, 1.f, 1.f, 0.f, true, true, false, 1},
    };

    sony2fuji::ImageData gradingV1Out, gradingV2Out;
    for (const auto& c : cases) {
        auto req = makeBaseRequest(8, 6);
        req.exposure_ev = c.exposureEv;
        req.brightness = c.brightness;
        req.lut_strength = c.lutStrength;
        req.highlights = c.highlights;
        req.shadows = c.shadows;
        req.contrast = c.contrast;
        req.saturation = c.saturation;
        req.tone_curve = c.toneCurve;

        const auto tcUse = c.useToneControls ? tc : sony2fuji::ToneControlsOptions{};
        const auto hslUse = c.useHsl ? hsl : sony2fuji::HslOptions{};
        const auto cgUse = c.colorGradingMode == 2
            ? cgV2
            : (c.colorGradingMode == 1 ? cg : sony2fuji::ColorGradingOptions{});
        const auto curveUse = c.useCustomCurve ? customCurve : sony2fuji::ToneCurve{};

        sony2fuji::ImageData gpuOut;
        const bool ok = renderer.render(
            input, c.space, toParams(req, c.lut, wb, {}, 0, false, hslUse, tcUse, cgUse, curveUse), 8, 6, 0, gpuOut);
        const auto cpuOut = cpuRenderPhoto(
            input, c.space, req, c.lut, wb, 8, 6, {}, hslUse, tcUse, cgUse, curveUse);
        const float diff = ok ? maxPixelDiff(gpuOut, cpuOut) : std::numeric_limits<float>::infinity();
        checkPass(ok && diff <= 2e-4f,
              "Pixel parity [" + c.name + "] maxDiff=" + std::to_string(diff));
        if (c.name == "Highlights/Shadows + Contrast/Saturation + Builtin Curve + Black/White/Vibrance + HSL + ColorGrading") {
            gradingV1Out = std::move(gpuOut);
        } else if (c.colorGradingMode == 2) {
            gradingV2Out = std::move(gpuOut);
        }
    }
    checkPass(maxPixelDiff(gradingV2Out, gradingV1Out) > 0.05f,
              "ColorGrading v2 uniforms produce distinct GLES output vs v1");

    {
        auto reqLut = makeBaseRequest(8, 6);
        reqLut.lut_strength = 1.f;
        auto reqNone = reqLut;
        reqNone.lut_strength = 0.f;
        sony2fuji::ImageData withSrgb, withoutLut;
        const bool ok1 = renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(reqLut, srgbLut, wb), 8, 6, 0, withSrgb);
        const bool ok2 = renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(reqNone, nullptr, wb), 8, 6, 0, withoutLut);
        const float branchDelta = (ok1 && ok2) ? maxPixelDiff(withSrgb, withoutLut) : 0.f;
        checkPass(ok1 && ok2 && branchDelta > 0.1f,
              "sRGB LUT produces distinct look vs neutral (delta=" + std::to_string(branchDelta) + ")");
    }

    {
        auto reqV2 = makeBaseRequest(8, 6);
        const sony2fuji::ToneCurve freeMaster(
            {sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.12}, {0.45, 0.72}, {1.0, 0.88}}}}, sony2fuji::ToneCurveEndpoints::Free);
        const std::array<sony2fuji::ToneCurve, 3> channels = {
            sony2fuji::ToneCurve({sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.05}, {0.5, 0.62}, {1.0, 0.95}}}}, sony2fuji::ToneCurveEndpoints::Free),
            sony2fuji::ToneCurve({sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.0}, {0.4, 0.36}, {1.0, 1.0}}}}, sony2fuji::ToneCurveEndpoints::Free),
            sony2fuji::ToneCurve({sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.02}, {0.6, 0.55}, {1.0, 0.92}}}}, sony2fuji::ToneCurveEndpoints::Free)
        };
        const sony2fuji::ToneCurveParametricConfig paramCfg{ -30.f, 40.f, -25.f, 50.f, 0.22f, 0.48f, 0.78f };

        for (bool lum : {false, true}) {
            sony2fuji::ImageData gpuV2;
            const bool ok = renderer.render(
                input, sony2fuji::ColorSpace::sRGB,
                toParams(reqV2, nullptr, {1.f, 1.f, 1.f}, {}, 0, false, {}, {}, {}, freeMaster, channels, lum, paramCfg),
                8, 6, 0, gpuV2);
            const auto cpuV2 = cpuRenderPhoto(
                input, sony2fuji::ColorSpace::sRGB, reqV2, nullptr, {1.f, 1.f, 1.f},
                8, 6, {}, {}, {}, {}, freeMaster, channels, lum, paramCfg);
            const float diff = ok ? maxPixelDiff(gpuV2, cpuV2) : std::numeric_limits<float>::infinity();
            checkPass(ok && diff <= 2e-4f,
                std::string("Tone Curve v2 GLES parity (lum=") + (lum ? "true" : "false") +
                ") maxDiff=" + std::to_string(diff));
        }

        sony2fuji::ImageData endpointInput(2, 1);
        endpointInput.pixels = {{0.f, 0.f, 0.f}, {1e8f, 1e8f, 1e8f}};
        auto epReq = makeBaseRequest(2, 1);
        sony2fuji::ImageData epOut;
        const bool epOk = renderer.render(
            endpointInput, sony2fuji::ColorSpace::sRGB,
            toParams(epReq, nullptr, {1.f, 1.f, 1.f}, {}, 0, false, {}, {}, {}, freeMaster, {}, false, {}),
            2, 1, 0, epOut);
        checkPass(epOk &&
            std::abs(epOut.pixels[0].r - 0.12f) <= 1e-5f &&
            std::abs(epOut.pixels[1].r - 0.88f) <= 1e-5f,
            "GLES unpinned endpoints evaluate exactly to y0=0.12 and y1=0.88");

        const auto combinedDiff = [&]() {
            sony2fuji::ImageData gpuCombined;
            const bool ok = renderer.render(
                input, sony2fuji::ColorSpace::sRGB,
                toParams(reqV2, flogLut, wb, {}, 0, false, hsl, tc, cgV2, freeMaster, channels, true, paramCfg),
                8, 6, 0, gpuCombined);
            const auto cpuCombined = cpuRenderPhoto(
                input, sony2fuji::ColorSpace::sRGB, reqV2, flogLut, wb,
                8, 6, {}, hsl, tc, cgV2, freeMaster, channels, true, paramCfg);
            return ok ? maxPixelDiff(gpuCombined, cpuCombined) : std::numeric_limits<float>::infinity();
        }();
        checkPass(combinedDiff <= 2e-4f,
            "Combined Tone Curve v2 + Color Grading v2 GLES parity maxDiff=" + std::to_string(combinedDiff));
    }
}

void testResizeStagesEffectsAndMultiBand() {
    rawlabtest::glesVmStats().resetCounters();
    sony2fuji::GlesPhotoRenderer renderer;
    const auto flogLut = buildSyntheticLut("F-Log to ITU-R BT.709", "F-Gamut to ITU-R BT.709", 4, true, false);
    const auto input = makeColorfulTestImage(8, 6);
    const sony2fuji::RGB wb{1.0f, 1.0f, 1.0f};

    auto req = makeBaseRequest(8, 6);
    req.intent = SONY2FUJI_INTENT_PREVIEW;
    req.contrast = 1.3f;
    sony2fuji::ImageData prev1, prev2, finalOut;

    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req, flogLut, wb), 4, 3, 77, prev1),
          "PREVIEW resized render rev=77 succeeds");
    const size_t dispatchesFirst = rawlabtest::glesVmStats().dispatchCalls;
    checkPass(dispatchesFirst == 2,
          "PREVIEW uncached rev=77 runs stage 0 resize + stage 1 evaluate (dispatches=" +
          std::to_string(dispatchesFirst) + ")");
    const auto cpuPrev1 = cpuRenderPhoto(input, sony2fuji::ColorSpace::sRGB, req, flogLut, wb, 4, 3, {}, {}, {}, {}, {});
    checkPass(maxPixelDiff(prev1, cpuPrev1) <= 2e-4f, "PREVIEW rev=77 matches CPU resize-then-evaluate");

    rawlabtest::glesVmStats().resetCounters();
    req.exposure_ev = 0.5f;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req, flogLut, wb), 4, 3, 77, prev2),
          "PREVIEW cached render rev=77 succeeds");
    checkPass(rawlabtest::glesVmStats().dispatchCalls == 1,
          "PREVIEW cached rev=77 skips stage 0 resize and runs stage 1 only (dispatches=" +
          std::to_string(rawlabtest::glesVmStats().dispatchCalls) + ")");
    const auto cpuPrev2 = cpuRenderPhoto(input, sony2fuji::ColorSpace::sRGB, req, flogLut, wb, 4, 3, {}, {}, {}, {}, {});
    checkPass(maxPixelDiff(prev2, cpuPrev2) <= 2e-4f, "PREVIEW cached rev=77 reflects updated exposure");

    req.intent = SONY2FUJI_INTENT_FINAL;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req, flogLut, wb), 4, 3, 77, finalOut),
          "FINAL resized render succeeds");
    const auto cpuFinal = cpuRenderPhoto(input, sony2fuji::ColorSpace::sRGB, req, flogLut, wb, 4, 3, {}, {}, {}, {}, {});
    checkPass(maxPixelDiff(finalOut, cpuFinal) <= 2e-4f, "FINAL resized matches CPU evaluate-then-resize");
    checkPass(maxPixelDiff(finalOut, prev2) > 1e-3f, "FINAL and PREVIEW resize ordering produce measurably different pixels");

    sony2fuji::PhotoEffectsOptions fx;
    fx.vignetteAmount = -35.f;
    fx.grainAmount = 30.f;
    sony2fuji::ImageData fxOut;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, toParams(req, flogLut, wb, fx, 0, true), 4, 3, 79, fxOut),
          "GLES gpuPhotoEffects + stage 4 resize succeeds");
    const auto cpuFx = cpuRenderPhoto(input, sony2fuji::ColorSpace::sRGB, req, flogLut, wb, 4, 3, fx, {}, {}, {}, {});
    const float fxDiff = maxPixelDiff(fxOut, cpuFx);
    checkPass(fxDiff <= 3e-4f, "GLES gpuPhotoEffects + resize parity maxDiff=" + std::to_string(fxDiff));

    {
        const auto savedCfg = rawlabtest::glesVmConfig();
        rawlabtest::glesVmConfig().maxSsboBytes = 4096;
        rawlabtest::glesVmStats().resetCounters();
        sony2fuji::GlesPhotoRenderer bandRenderer;
        const auto bigInput = makeColorfulTestImage(32, 24);
        auto bigReq = makeBaseRequest(32, 24);
        bigReq.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji::ImageData bandOut;
        const bool bandOk = bandRenderer.render(
            bigInput, sony2fuji::ColorSpace::AdobeRGB, toParams(bigReq, flogLut, wb), 24, 18, 0, bandOut);
        const size_t bandDispatches = rawlabtest::glesVmStats().dispatchCalls;
        rawlabtest::glesVmConfig() = savedCfg;
        const auto cpuBand = cpuRenderPhoto(
            bigInput, sony2fuji::ColorSpace::AdobeRGB, bigReq, flogLut, wb, 24, 18, {}, {}, {}, {}, {});
        checkPass(bandOk && bandDispatches >= 3,
              "Small SSBO limit triggers multi-band tiling (dispatches=" + std::to_string(bandDispatches) + ")");
        checkPass(maxPixelDiff(bandOut, cpuBand) <= 2e-4f,
              "Multi-band GLES FINAL resize matches CPU output pixel-for-pixel");
    }
}

void testChromaDenoiseUsesWorkingBands() {
    rawlabtest::glesVmStats().resetCounters();
    sony2fuji::GlesPhotoRenderer renderer;

    constexpr int W = 128, H = 384;
    sony2fuji::ImageData noisy(W, H);
    std::mt19937 rng(8421);
    std::normal_distribution<float> dist(0.f, 0.025f);
    for (auto& p : noisy.pixels) {
        p = {0.1845f + dist(rng), 0.1845f + dist(rng), 0.1845f + dist(rng)};
    }

    auto req = makeBaseRequest(W, H);
    sony2fuji::ImageData gpuOut;
    rawlabtest::glesVmStats().resetCounters();
    const bool ok = renderer.render(noisy, sony2fuji::ColorSpace::sRGB, toParams(req, nullptr, {1.f, 1.f, 1.f}, {}, 1), W, H, 0, gpuOut);
    const size_t maxSsbo = rawlabtest::glesVmStats().maxBufferDataBytes;

    checkPass(ok, "GLES photo with chromaDenoise=1 succeeds");
    checkPass(maxSsbo > 0 && maxSsbo <= 2300000,
          "GLES chroma denoise runs bounded working bands instead of full frame (maxSsboBytes=" +
          std::to_string(maxSsbo) + ")");

    sony2fuji::ImageData cpuRef = cpuRenderPhoto(noisy, sony2fuji::ColorSpace::sRGB, req, nullptr, {1.f, 1.f, 1.f}, W, H, {}, {}, {}, {}, {});
    const auto err = sony2fuji::applyChromaDenoiseWorking(cpuRef, 1, nullptr, sony2fuji::GpuMode::Off);
    checkPass(err == sony2fuji::ErrorCode::Success, "CPU applyChromaDenoiseWorking reference succeeds");
    const float diff = maxPixelDiff(gpuOut, cpuRef);
    checkPass(diff <= 5e-3f, "GLES chroma denoise pixel parity with CPU working-band reference (maxDiff=" +
          std::to_string(diff) + ")");
}

void testBasicV3AndToneFieldParity() {
    rawlabtest::resetGlesVmState();
    sony2fuji::GlesPhotoRenderer renderer;
    const auto srgbLut = buildSyntheticLut("sRGB to sRGB", "ITU-R BT.709 to ITU-R BT.709", 5, false, true);
    checkPass(srgbLut != nullptr, "Synthetic sRGB LUT created for BasicV3 parity test");

    auto cpuRenderBasicV3 = [&](
        const sony2fuji::ImageData& input,
        sony2fuji::ColorSpace inputSpace,
        const sony2fuji::RenderParams& params,
        uint32_t outW, uint32_t outH,
        int sourceW, int sourceH
    ) {
        const auto toSrgb = params.hasCustomToSrgb
            ? params.customToSrgb
            : sony2fuji::ColorConverter::getConversionMatrix(inputSpace, sony2fuji::ColorSpace::sRGB);
        const bool previewEarlyResize = params.intent == sony2fuji::RenderIntent::Preview &&
            !params.preserveSourceResolution &&
            (outW != static_cast<uint32_t>(input.width) || outH != static_cast<uint32_t>(input.height));
        sony2fuji::ImageData img = previewEarlyResize ? bilinearResize(input, outW, outH) : input;
        const float expScale = std::exp2(params.exposureEV) * params.brightness;
        for (auto& px : img.pixels) {
            const float r = toSrgb[0][0] * px.r + toSrgb[0][1] * px.g + toSrgb[0][2] * px.b;
            const float g = toSrgb[1][0] * px.r + toSrgb[1][1] * px.g + toSrgb[1][2] * px.b;
            const float b = toSrgb[2][0] * px.r + toSrgb[2][1] * px.g + toSrgb[2][2] * px.b;
            px = {r * expScale * params.relativeWB.r, g * expScale * params.relativeWB.g, b * expScale * params.relativeWB.b};
        }
        if (params.basicTone.active() && params.basicToneField) {
            sony2fuji::applyBasicToneV3WithField(img, params.basicTone, *params.basicToneField, {});
        }
        for (auto& px : img.pixels) {
            px = {sony2fuji::neutralDisplay(px.r), sony2fuji::neutralDisplay(px.g), sony2fuji::neutralDisplay(px.b)};
        }
        if (params.lut && params.lutStrength > 0.f) {
            const auto dMin = params.lut->domainMin();
            const auto dMax = params.lut->domainMax();
            const int sz = params.lut->getSize();
            std::vector<sony2fuji::RGB> table;
            table.reserve(size_t(sz) * sz * sz);
            for (int b = 0; b < sz; ++b)
                for (int g = 0; g < sz; ++g)
                    for (int r = 0; r < sz; ++r)
                        table.push_back(params.lut->getValue(r, g, b));
            for (auto& px : img.pixels) {
                const float nr = std::clamp((px.r - dMin.r) / (dMax.r - dMin.r), 0.f, 1.f);
                const float ng = std::clamp((px.g - dMin.g) / (dMax.g - dMin.g), 0.f, 1.f);
                const float nb = std::clamp((px.b - dMin.b) / (dMax.b - dMin.b), 0.f, 1.f);
                const auto look = sony2fuji::detail::interpolateLUT(table.data(), sz, nr, ng, nb);
                const float s = params.lutStrength;
                px = {px.r + (look.r - px.r) * s, px.g + (look.g - px.g) * s, px.b + (look.b - px.b) * s};
            }
        }
        sony2fuji::applyBasicBlackWhiteV3(img, params.toneControls);
        const float contrast = std::clamp(params.contrast, 0.f, 2.f);
        const float sat = std::clamp(params.saturation, 0.f, 2.f);
        for (auto& px : img.pixels) {
            if (contrast != 1.f) {
                px.r = sony2fuji::basicContrastV3(px.r, contrast - 1.f);
                px.g = sony2fuji::basicContrastV3(px.g, contrast - 1.f);
                px.b = sony2fuji::basicContrastV3(px.b, contrast - 1.f);
            }
            if (sat != 1.f) {
                const float lum = 0.2126f * px.r + 0.7152f * px.g + 0.0722f * px.b;
                px = {lum + (px.r - lum) * sat, lum + (px.g - lum) * sat, lum + (px.b - lum) * sat};
            }
        }
        sony2fuji::applyBasicVibranceV3(img, params.toneControls.vibrance);
        if (static_cast<uint32_t>(img.width) != outW || static_cast<uint32_t>(img.height) != outH) {
            img = bilinearResize(img, outW, outH);
        }
        (void)sourceW; (void)sourceH;
        return img;
    };

    const auto input = makeColorfulTestImage(24, 16);
    sony2fuji::RenderParams params;
    params.lut = srgbLut;
    params.lutStrength = 0.85f;
    params.exposureEV = 0.35f;
    params.contrast = 1.35f;
    params.saturation = 1.12f;
    params.basicV3 = true;
    params.toneControls.blackPoint = 0.3f;
    params.toneControls.whitePoint = -0.25f;
    params.toneControls.vibrance = 0.45f;
    params.basicTone = {-0.6f, 0.7f};

    const auto baseSrgb = sony2fuji::ColorConverter::getConversionMatrix(
        sony2fuji::ColorSpace::AdobeRGB, sony2fuji::ColorSpace::sRGB);
    params.hasCustomToSrgb = true;
    params.customToSrgb = {{
        {baseSrgb[0][0] * 1.12f, baseSrgb[0][1] * 0.96f, baseSrgb[0][2]},
        {baseSrgb[1][0], baseSrgb[1][1] * 1.02f, baseSrgb[1][2]},
        {baseSrgb[2][0], baseSrgb[2][1], baseSrgb[2][2] * 0.90f}
    }};

    {
        params.intent = sony2fuji::RenderIntent::Preview;
        auto previewInput = bilinearResize(input, 16, 12);
        const auto field = std::make_shared<sony2fuji::BasicToneV3Field>(
            sony2fuji::buildBasicToneV3Field(previewInput, params.customToSrgb, {std::exp2(params.exposureEV), std::exp2(params.exposureEV), std::exp2(params.exposureEV)}, 24, 16));
        params.basicToneField = field;
        sony2fuji::ImageData gpuOut;
        const bool ok = renderer.render(input, sony2fuji::ColorSpace::AdobeRGB, params, 16, 12, 11, gpuOut);
        const auto cpuRef = cpuRenderBasicV3(input, sony2fuji::ColorSpace::AdobeRGB, params, 16, 12, 24, 16);
        const float diff = maxPixelDiff(gpuOut, cpuRef);
        checkPass(ok && diff <= 3e-4f, "GLES BasicV3 PREVIEW parity maxDiff=" + std::to_string(diff));
    }

    {
        params.toneControls.blackPoint = -0.4f;
        params.toneControls.whitePoint = 0.5f;
        params.toneControls.vibrance = -0.35f;
        params.contrast = 0.7f;
        params.basicTone = {0.4f, -0.5f};
        const auto field = std::make_shared<sony2fuji::BasicToneV3Field>(
            sony2fuji::buildBasicToneV3Field(input, params.customToSrgb, {std::exp2(params.exposureEV), std::exp2(params.exposureEV), std::exp2(params.exposureEV)}, 24, 16));
        params.basicToneField = field;
        params.intent = sony2fuji::RenderIntent::Final;
        sony2fuji::ImageData gpuOut;
        const bool ok = renderer.render(input, sony2fuji::ColorSpace::AdobeRGB, params, 18, 12, 0, gpuOut);
        const auto cpuRef = cpuRenderBasicV3(input, sony2fuji::ColorSpace::AdobeRGB, params, 18, 12, 24, 16);
        const float diff = maxPixelDiff(gpuOut, cpuRef);
        checkPass(ok && diff <= 3e-4f, "GLES BasicV3 FINAL parity maxDiff=" + std::to_string(diff));
    }

    {
        const auto savedCfg = rawlabtest::glesVmConfig();
        rawlabtest::glesVmConfig().maxSsboBytes = 4096;
        rawlabtest::glesVmStats().resetCounters();
        sony2fuji::GlesPhotoRenderer bandRenderer;
        sony2fuji::ImageData bandOut;
        const bool bandOk = bandRenderer.render(input, sony2fuji::ColorSpace::AdobeRGB, params, 18, 12, 0, bandOut);
        const size_t bandDispatches = rawlabtest::glesVmStats().dispatchCalls;
        rawlabtest::glesVmConfig() = savedCfg;
        const auto cpuRef = cpuRenderBasicV3(input, sony2fuji::ColorSpace::AdobeRGB, params, 18, 12, 24, 16);
        const float diff = maxPixelDiff(bandOut, cpuRef);
        checkPass(bandOk && bandDispatches >= 2,
            "GLES BasicV3 multi-band tiling executes multiple bands (dispatches=" + std::to_string(bandDispatches) + ")");
        checkPass(diff <= 3e-4f, "GLES BasicV3 multi-band FINAL parity maxDiff=" + std::to_string(diff));
    }

    {
        auto combo = params;
        combo.customCurve = sony2fuji::ToneCurve(
            {sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.08}, {0.5, 0.64}, {1.0, 0.92}}}}, sony2fuji::ToneCurveEndpoints::Free);
        combo.channelCurves[0] = sony2fuji::ToneCurve(
            {sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.02}, {0.5, 0.56}, {1.0, 0.96}}}}, sony2fuji::ToneCurveEndpoints::Free);
        combo.channelCurves[2] = sony2fuji::ToneCurve(
            {sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.0}, {0.5, 0.44}, {1.0, 1.0}}}}, sony2fuji::ToneCurveEndpoints::Free);
        combo.parametricCurve = {30.0f, -20.0f, 25.0f, -15.0f, 0.25f, 0.50f, 0.75f};
        combo.curveApplyToLuminosity = true;
        combo.colorGrading.wheels[0] = {215.0f, 28.0f, -15.0f};
        combo.colorGrading.wheels[1] = {45.0f, 20.0f, 6.0f};
        combo.colorGrading.wheels[2] = {320.0f, 24.0f, -10.0f};
        combo.colorGrading.global = {160.0f, 15.0f, 8.0f};
        combo.colorGrading.blending = 72.0f;
        combo.colorGrading.balance = -24.0f;

        auto cpuCombo = [&](bool lumMode) {
            auto c = combo;
            c.curveApplyToLuminosity = lumMode;
            sony2fuji::ImageData img = cpuRenderBasicV3(input, sony2fuji::ColorSpace::AdobeRGB, c, 24, 16, 24, 16);
            const auto toSrgb = c.hasCustomToSrgb ? c.customToSrgb :
                sony2fuji::ColorConverter::getConversionMatrix(sony2fuji::ColorSpace::AdobeRGB, sony2fuji::ColorSpace::sRGB);
            const float expScale = std::exp2(c.exposureEV);
            img = input;
            for (int y = 0; y < img.height; ++y) {
                for (int x = 0; x < img.width; ++x) {
                    auto& px = img.at(x, y);
                    px = sony2fuji::ColorConverter::applyMatrix(px, toSrgb);
                    px = {px.r * expScale, px.g * expScale, px.b * expScale};
                }
            }
            sony2fuji::applyBasicToneV3WithField(img, c.basicTone, *c.basicToneField, {});
            for (auto& px : img.pixels) {
                px = {sony2fuji::neutralDisplay(px.r), sony2fuji::neutralDisplay(px.g), sony2fuji::neutralDisplay(px.b)};
                const auto dMin = c.lut->domainMin();
                const auto dMax = c.lut->domainMax();
                const float nr = std::clamp((px.r - dMin.r) / (dMax.r - dMin.r), 0.f, 1.f);
                const float ng = std::clamp((px.g - dMin.g) / (dMax.g - dMin.g), 0.f, 1.f);
                const float nb = std::clamp((px.b - dMin.b) / (dMax.b - dMin.b), 0.f, 1.f);
                const auto look = sony2fuji::detail::interpolateLUT(
                    [&]() {
                        std::vector<sony2fuji::RGB> t;
                        const int sz = c.lut->getSize();
                        t.reserve(size_t(sz) * sz * sz);
                        for (int b = 0; b < sz; ++b) for (int g = 0; g < sz; ++g) for (int r = 0; r < sz; ++r)
                            t.push_back(c.lut->getValue(r, g, b));
                        return t;
                    }().data(), c.lut->getSize(), nr, ng, nb);
                const float s = c.lutStrength;
                px = {px.r + (look.r - px.r) * s, px.g + (look.g - px.g) * s, px.b + (look.b - px.b) * s};
            }
            sony2fuji::applyBasicBlackWhiteV3(img, c.toneControls);
            const sony2fuji::ToneCurveParametric parametric(c.parametricCurve);
            auto evalMaster = [&](float v) -> float {
                if (parametric.active()) v = static_cast<float>(parametric.evaluate(v));
                if (c.customCurve.active()) return static_cast<float>(c.customCurve.evaluate(v));
                return v;
            };
            const float y0Lin = c.curveApplyToLuminosity ? sony2fuji::GammaConverter::removeSRGBGamma(evalMaster(0.0f)) : 0.0f;
            const float contrast = std::clamp(c.contrast, 0.f, 2.f);
            const float sat = std::clamp(c.saturation, 0.f, 2.f);
            for (auto& px : img.pixels) {
                if (c.curveApplyToLuminosity) {
                    const sony2fuji::RGB pL(
                        sony2fuji::GammaConverter::removeSRGBGamma(px.r),
                        sony2fuji::GammaConverter::removeSRGBGamma(px.g),
                        sony2fuji::GammaConverter::removeSRGBGamma(px.b));
                    const float Y = 0.2126f * pL.r + 0.7152f * pL.g + 0.0722f * pL.b;
                    const float u = sony2fuji::GammaConverter::applySRGBGamma(std::max(0.0f, Y));
                    const float uPrime = evalMaster(u);
                    const float Yp = sony2fuji::GammaConverter::removeSRGBGamma(uPrime);
                    if (Yp <= 0.0f) {
                        px = {0.f, 0.f, 0.f};
                    } else if (Yp >= 1.0f) {
                        px = {1.f, 1.f, 1.f};
                    } else if (Y <= 1e-7f) {
                        px = {uPrime, uPrime, uPrime};
                    } else {
                        const float s = std::max(0.0f, Yp - y0Lin) / Y;
                        sony2fuji::RGB delta((pL.r - Y) * s, (pL.g - Y) * s, (pL.b - Y) * s);
                        float t = 1.0f;
                        if (delta.r > 0.0f) t = std::min(t, (1.0f - Yp) / delta.r);
                        else if (delta.r < 0.0f) t = std::min(t, -Yp / delta.r);
                        if (delta.g > 0.0f) t = std::min(t, (1.0f - Yp) / delta.g);
                        else if (delta.g < 0.0f) t = std::min(t, -Yp / delta.g);
                        if (delta.b > 0.0f) t = std::min(t, (1.0f - Yp) / delta.b);
                        else if (delta.b < 0.0f) t = std::min(t, -Yp / delta.b);
                        px = {sony2fuji::GammaConverter::applySRGBGamma(std::clamp(Yp + delta.r * t, 0.f, 1.f)),
                              sony2fuji::GammaConverter::applySRGBGamma(std::clamp(Yp + delta.g * t, 0.f, 1.f)),
                              sony2fuji::GammaConverter::applySRGBGamma(std::clamp(Yp + delta.b * t, 0.f, 1.f))};
                    }
                } else {
                    px = {evalMaster(px.r), evalMaster(px.g), evalMaster(px.b)};
                }
                px.r = static_cast<float>(c.channelCurves[0].evaluate(px.r));
                px.b = static_cast<float>(c.channelCurves[2].evaluate(px.b));
                if (contrast != 1.f) {
                    px.r = sony2fuji::basicContrastV3(px.r, contrast - 1.f);
                    px.g = sony2fuji::basicContrastV3(px.g, contrast - 1.f);
                    px.b = sony2fuji::basicContrastV3(px.b, contrast - 1.f);
                }
                if (sat != 1.f) {
                    const float lum = 0.2126f * px.r + 0.7152f * px.g + 0.0722f * px.b;
                    px = {lum + (px.r - lum) * sat, lum + (px.g - lum) * sat, lum + (px.b - lum) * sat};
                }
            }
            sony2fuji::applyBasicVibranceV3(img, c.toneControls.vibrance);
            sony2fuji::applyColorGrading(img, c.colorGrading);
            return bilinearResize(img, 18, 12);
        };

        for (bool lumMode : {true, false}) {
            combo.curveApplyToLuminosity = lumMode;
            sony2fuji::ImageData gpuOut;
            const bool ok = renderer.render(input, sony2fuji::ColorSpace::AdobeRGB, combo, 18, 12, 0, gpuOut);
            const auto cpuRef = cpuCombo(lumMode);
            const float diff = maxPixelDiff(gpuOut, cpuRef);
            checkPass(ok && diff <= 3e-4f,
                std::string("GLES BasicV3 + Tone Curve v2 (lum=") + (lumMode ? "true" : "false") +
                ") + Color Grading v2 parity maxDiff=" + std::to_string(diff));
        }
    }
}

void testFilmOpticsAndNegativeGrainParity() {
    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::ImageData input(48, 36);
    for (int y = 0; y < 36; ++y) {
        for (int x = 0; x < 48; ++x) {
            const bool center = (x >= 18 && x < 30 && y >= 12 && y < 24);
            input.at(x, y) = center ? sony2fuji::RGB{0.96f, 0.96f, 0.96f} : sony2fuji::RGB{0.08f, 0.08f, 0.08f};
        }
    }
    sony2fuji::RenderParams params{};
    params.intent = sony2fuji::RenderIntent::Final;
    params.inputType = sony2fuji::RenderInputType::Buffer;
    params.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    params.brightness = 1.0f;
    params.contrast = 1.0f;
    params.saturation = 1.0f;
    params.temperature = 6500.0f;
    params.filmOptics.halationAmount = 70.0f;
    params.filmOptics.halationThreshold = 60.0f;
    params.filmOptics.halationRadius = 35.0f;
    params.filmOptics.halationHue = -25.0f;
    params.filmOptics.bloomAmount = 45.0f;
    params.filmOptics.bloomThreshold = 60.0f;
    params.filmOptics.bloomRadius = 40.0f;
    params.effects.grainAmount = 45.0f;
    params.effects.grainToneCurve = sony2fuji::GrainToneCurve::NegativeAsymmetric;
    params.effects.grainFormatPreset = sony2fuji::GrainFormatPreset::Film135;

    sony2fuji::ImageData gpuOut;
    const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, params, 48, 36, 0, gpuOut);

    sony2fuji::ImageData cpuRef = input;
    for (auto& px : cpuRef.pixels) {
        px = {sony2fuji::neutralDisplay(px.r), sony2fuji::neutralDisplay(px.g), sony2fuji::neutralDisplay(px.b)};
    }
    sony2fuji::applyFilmOptics(cpuRef, params.filmOptics);
    sony2fuji::applyPhotoEffects(cpuRef, params.effects);

    const float diff = maxPixelDiff(gpuOut, cpuRef);
    checkPass(ok && diff <= 5e-4f, "GLES FilmOptics + NegativeAsymmetric + 135 grain parity maxDiff=" + std::to_string(diff));
}

void testColorScienceGlesParity() {
    rawlabtest::resetGlesVmState();
    sony2fuji::GlesPhotoRenderer renderer;
    const auto input = makeColorfulTestImage(8, 6);
    const auto toSrgb = sony2fuji::ColorConverter::getConversionMatrix(
        sony2fuji::ColorSpace::sRGB, sony2fuji::ColorSpace::sRGB);
    const auto req = makeBaseRequest(8, 6);

    auto runCase = [&](const std::string& label, const sony2fuji::RenderParams& params) {
        sony2fuji::ImageData gpuOut;
        const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, params, 8, 6, 0, gpuOut);

        sony2fuji::ImageData cpuRef = input;
        const auto prepCal = sony2fuji::prepareCameraCalibration(params.calibration);
        for (auto& px : cpuRef.pixels) {
            px = sony2fuji::ColorConverter::applyMatrix(px, toSrgb);
            px = sony2fuji::applyCameraCalibrationPixel(px, prepCal);
            px = {sony2fuji::neutralDisplay(px.r), sony2fuji::neutralDisplay(px.g), sony2fuji::neutralDisplay(px.b)};
            px = sony2fuji::applyBwMixerPixel(px, params.bw);
            px = sony2fuji::applyHsl(px, params.hsl);
            px = sony2fuji::applyPointColorPixel(px, params.pointColor);
            px = sony2fuji::applySelectiveColorPixel(px, params.selectiveColor);
            px = sony2fuji::applyColorGrading(px, params.colorGrading);
        }
        const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
        checkPass(ok && diff <= 2e-4f,
            "GLES Track A parity [" + label + "] maxDiff=" + std::to_string(diff));
    };

    sony2fuji::RenderParams p1 = toParams(req);
    p1.calibration = {-30.f, 40.f, 25.f, -25.f, 15.f, 35.f, -20.f};
    p1.pointColor.swatchCount = 1;
    p1.pointColor.swatches[0] = {20.f, 0.55f, 0.55f, 18.f, -22.f, 12.f, -45.f, 65.f, 55.f, 50.f, 50.f, true};
    p1.selectiveColor.method = sony2fuji::SelectiveColorMethod::Relative;
    p1.selectiveColor.bands[0] = {-20.f, 15.f, 10.f, -10.f};
    p1.selectiveColor.bands[4] = {25.f, -15.f, -10.f, 15.f};
    p1.colorGrading.wheels[0] = {220.f, 30.f, -10.f};
    p1.colorGrading.wheels[2] = {42.f, 25.f, 10.f};
    runCase("Calibration+PointColor+SelectiveColor+Grading", p1);

    sony2fuji::RenderParams p2 = toParams(req);
    p2.calibration = {25.f, -30.f, 0.f, 0.f, 0.f, 0.f, 40.f};
    p2.bw.enabled = true;
    p2.bw.weights = {45.f, 15.f, 20.f, 0.f, -10.f, -55.f, -20.f, 10.f};
    p2.selectiveColor.method = sony2fuji::SelectiveColorMethod::Absolute;
    p2.selectiveColor.bands[7] = {10.f, 0.f, -5.f, 8.f};
    p2.colorGrading.wheels[2] = {38.f, 35.f, 5.f};
    runCase("BwMixer+SelectiveColorAbs+SplitTone", p2);
}

std::shared_ptr<const sony2fuji::DcpLook> buildSyntheticDcpLook() {
    std::vector<uint8_t> bytes{'R', 'L', 'O', 'O', 'K', 'D', 'C', 'P'};
    auto addU32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xffu));
    };
    auto addF32 = [&](float v) {
        uint32_t bits = 0; std::memcpy(&bits, &v, 4); addU32(bits);
    };
    auto addF64 = [&](double v) {
        uint64_t bits = 0; std::memcpy(&bits, &v, 8);
        for (int i = 0; i < 8; ++i) bytes.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xffu));
    };
    for (uint32_t v : {2u, 0u, 0u, 2u, 2u, 2u, 4097u, 2u}) addU32(v);
    for (uint32_t v : {1u, 2u, 2u, 2u}) addU32(v);
    for (int m = 0; m < 2; ++m) for (int i = 0; i < 9; ++i) addF64(i % 4 == 0 ? 1.0 : 0.0);
    addF64(1.0);
    for (int v = 0; v < 2; ++v) for (int h = 0; h < 2; ++h) for (int s = 0; s < 2; ++s) {
        addF32(h ? 6.0f : 0.0f); addF32(s ? 1.04f : 1.0f); addF32((s && v) ? 0.98f : 1.0f);
    }
    for (int v = 0; v < 2; ++v) for (int h = 0; h < 2; ++h) for (int s = 0; s < 2; ++s) {
        addF32(0.0f); addF32(1.0f); addF32(1.0f);
    }
    for (int i = 0; i <= 4096; ++i) {
        const double x = i / 4096.0;
        addF64(0.9 * x + 0.1 * (x * x * (3.0 - 2.0 * x)));
    }
    bytes.push_back('{'); bytes.push_back('}');
    const auto path = std::filesystem::temp_directory_path() /
        ("rawlab-gles-dcp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".rlook");
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto dcp = sony2fuji::DcpLook::loadCached(path.u8string());
    std::error_code ec;
    std::filesystem::remove(path, ec);
    checkPass(dcp != nullptr, "Synthetic v2 DCP loads for GLES test");
    return dcp;
}

void testSpatialAndDcpLookParity() {
    rawlabtest::resetGlesVmState();
    sony2fuji::GlesPhotoRenderer renderer;
    const int w = 32, h = 24;
    sony2fuji::ImageData input(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float r = 0.25f + 0.4f * float(x) / (w - 1);
            float g = 0.22f + 0.3f * float(y) / (h - 1);
            float b = 0.30f + 0.2f * std::sin(x * 0.7f);
            if (x == 15) { r = 0.85f; g = 0.12f; b = 0.88f; }
            if (x == 16) { r = 0.12f; g = 0.85f; b = 0.14f; }
            input.at(x, y) = sony2fuji::RGB(r, g, b);
        }
    }

    const auto dcp = buildSyntheticDcpLook();
    sony2fuji::RenderParams params;
    params.dcp = dcp;
    params.lutStrength = 0.85f;
    params.atmosphere.clarity = 0.40f;
    params.atmosphere.dehaze = 0.30f;
    params.atmosphere.texture = 0.45f;
    params.defringe.purpleAmount = 10.0f;
    params.defringe.greenAmount = 8.0f;
    params.sharpening = 0.60f;
    params.sharpenV2.luminanceV2 = true;
    params.sharpenV2.radius = 1.1f;
    params.sharpenV2.detail = 25.0f;
    params.sharpenV2.masking = 45.0f;

    auto encodeNeutral = [](sony2fuji::ImageData& img) {
        for (auto& px : img.pixels) {
            px = sony2fuji::RGB(
                sony2fuji::neutralDisplay(px.r),
                sony2fuji::neutralDisplay(px.g),
                sony2fuji::neutralDisplay(px.b));
        }
    };
    auto checkStage = [&](const char* label, const sony2fuji::RenderParams& p, auto cpuFn) {
        sony2fuji::ImageData out;
        const bool stageOk = renderer.render(input, sony2fuji::ColorSpace::sRGB, p, w, h, 0, out);
        sony2fuji::ImageData ref = input;
        cpuFn(ref);
        const float d = maxPixelDiff(out, ref);
        checkPass(stageOk && d <= 2.5e-3f, std::string("GLES stage [") + label + "] parity maxDiff=" + std::to_string(d));
    };

    {
        sony2fuji::RenderParams p; p.defringe = params.defringe;
        checkStage("Defringe", p, [&](sony2fuji::ImageData& img) { sony2fuji::applyDefringe(img, p.defringe); encodeNeutral(img); });
    }
    {
        sony2fuji::RenderParams p; p.dcp = dcp; p.lutStrength = 0.85f;
        checkStage("DcpLook", p, [&](sony2fuji::ImageData& img) {
            for (auto& px : img.pixels) {
                const auto looked = dcp->apply(px);
                const sony2fuji::RGB baseDisplay(
                    sony2fuji::neutralDisplay(px.r),
                    sony2fuji::neutralDisplay(px.g),
                    sony2fuji::neutralDisplay(px.b));
                px = sony2fuji::RGB(baseDisplay.r + 0.85f * (looked.r - baseDisplay.r),
                                    baseDisplay.g + 0.85f * (looked.g - baseDisplay.g),
                                    baseDisplay.b + 0.85f * (looked.b - baseDisplay.b));
            }
        });
    }
    {
        sony2fuji::RenderParams p; p.atmosphere.dehaze = 0.30f;
        checkStage("Dehaze", p, [&](sony2fuji::ImageData& img) { encodeNeutral(img); sony2fuji::applyDehaze(img, p.atmosphere.dehaze); });
    }
    {
        sony2fuji::RenderParams p; p.atmosphere.clarity = 0.40f;
        checkStage("Clarity", p, [&](sony2fuji::ImageData& img) { encodeNeutral(img); sony2fuji::applyClarity(img, p.atmosphere.clarity); });
    }
    {
        sony2fuji::RenderParams p; p.atmosphere.texture = 0.45f;
        checkStage("Texture", p, [&](sony2fuji::ImageData& img) { encodeNeutral(img); sony2fuji::applyTexture(img, p.atmosphere.texture); });
    }
    {
        sony2fuji::RenderParams p; p.sharpening = 0.60f; p.sharpenV2 = params.sharpenV2;
        checkStage("SharpenV2", p, [&](sony2fuji::ImageData& img) { encodeNeutral(img); sony2fuji::applySharpenV2(img, p.sharpening, p.sharpenV2); });
    }

    sony2fuji::ImageData gpuOut;
    const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 0, gpuOut);
    sony2fuji::ImageData cpuRef = input;
    sony2fuji::applyDefringe(cpuRef, params.defringe);
    for (auto& px : cpuRef.pixels) {
        const auto looked = dcp->apply(px);
        const sony2fuji::RGB baseDisplay(
            sony2fuji::neutralDisplay(px.r),
            sony2fuji::neutralDisplay(px.g),
            sony2fuji::neutralDisplay(px.b));
        px = sony2fuji::RGB(
            baseDisplay.r + params.lutStrength * (looked.r - baseDisplay.r),
            baseDisplay.g + params.lutStrength * (looked.g - baseDisplay.g),
            baseDisplay.b + params.lutStrength * (looked.b - baseDisplay.b));
    }
    sony2fuji::applyDehaze(cpuRef, params.atmosphere.dehaze);
    sony2fuji::applyClarity(cpuRef, params.atmosphere.clarity);
    sony2fuji::applyTexture(cpuRef, params.atmosphere.texture);
    sony2fuji::applySharpenV2(cpuRef, params.sharpening, params.sharpenV2);

    const float diff = maxPixelDiff(gpuOut, cpuRef);
    checkPass(ok && diff <= 2.5e-3f,
              "GLES SPIR-V VM full spatial (defringe+dehaze+clarity+texture+sharpenV2) + DCP parity maxDiff=" +
              std::to_string(diff));
}

void testCombinedV014AllFeaturesGlesParity() {
    rawlabtest::glesVmStats().resetCounters();
    sony2fuji::GlesPhotoRenderer renderer;
    const int w = 48, h = 36;
    sony2fuji::ImageData input(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float r = 0.14f + 0.35f * float(x) / (w - 1);
            float g = 0.12f + 0.30f * float(y) / (h - 1);
            float b = 0.18f + 0.20f * std::sin(x * 0.5f + y * 0.3f);
            if (x >= 18 && x < 28 && y >= 12 && y < 22) {
                r = 0.96f; g = 0.94f; b = 0.92f;
            } else if (x == 17) {
                r = 0.85f; g = 0.14f; b = 0.88f;
            } else if (x == 28) {
                r = 0.14f; g = 0.84f; b = 0.16f;
            }
            input.at(x, y) = sony2fuji::RGB(r, g, b);
        }
    }

    const auto dcp = buildSyntheticDcpLook();
    sony2fuji::RenderParams params{};
    params.intent = sony2fuji::RenderIntent::Final;
    params.inputType = sony2fuji::RenderInputType::Buffer;
    params.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    params.brightness = 1.0f;
    params.contrast = 1.0f;
    params.saturation = 1.0f;
    params.temperature = 6500.0f;
    params.dcp = dcp;
    params.lutStrength = 0.85f;
    params.calibration = {-25.f, 35.f, 20.f, -20.f, 12.f, 30.f, -15.f};
    params.pointColor.swatchCount = 1;
    params.pointColor.swatches[0] = {20.f, 0.55f, 0.55f, 18.f, -22.f, 12.f, -45.f, 65.f, 55.f, 50.f, 50.f, true};
    params.selectiveColor.method = sony2fuji::SelectiveColorMethod::Relative;
    params.selectiveColor.bands[0] = {-20.f, 15.f, 10.f, -10.f};
    params.selectiveColor.bands[4] = {25.f, -15.f, -10.f, 15.f};
    params.colorGrading.wheels[0] = {220.f, 30.f, -10.f};
    params.colorGrading.wheels[2] = {42.f, 25.f, 10.f};
    params.atmosphere.dehaze = 0.25f;
    params.atmosphere.clarity = 0.35f;
    params.atmosphere.texture = 0.40f;
    params.defringe.purpleAmount = 10.0f;
    params.defringe.greenAmount = 8.0f;
    params.filmOptics.halationAmount = 55.0f;
    params.filmOptics.halationThreshold = 60.0f;
    params.filmOptics.halationRadius = 35.0f;
    params.filmOptics.halationHue = -25.0f;
    params.filmOptics.bloomAmount = 40.0f;
    params.filmOptics.bloomThreshold = 60.0f;
    params.filmOptics.bloomRadius = 40.0f;
    params.sharpening = 0.55f;
    params.sharpenV2.luminanceV2 = true;
    params.sharpenV2.radius = 1.1f;
    params.sharpenV2.detail = 25.0f;
    params.sharpenV2.masking = 45.0f;
    params.effects.grainAmount = 35.0f;
    params.effects.grainToneCurve = sony2fuji::GrainToneCurve::NegativeAsymmetric;
    params.effects.grainFormatPreset = sony2fuji::GrainFormatPreset::Film135;

    sony2fuji::ImageData gpuOut;
    const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 0, gpuOut);

    sony2fuji::ImageData cpuRef = input;
    const auto prepCal = sony2fuji::prepareCameraCalibration(params.calibration);
    for (auto& px : cpuRef.pixels) {
        px = sony2fuji::applyCameraCalibrationPixel(px, prepCal);
    }
    sony2fuji::applyDefringe(cpuRef, params.defringe);
    for (auto& px : cpuRef.pixels) {
        const auto looked = dcp->apply(px);
        const sony2fuji::RGB baseDisplay(
            sony2fuji::neutralDisplay(px.r),
            sony2fuji::neutralDisplay(px.g),
            sony2fuji::neutralDisplay(px.b));
        px = sony2fuji::RGB(
            baseDisplay.r + params.lutStrength * (looked.r - baseDisplay.r),
            baseDisplay.g + params.lutStrength * (looked.g - baseDisplay.g),
            baseDisplay.b + params.lutStrength * (looked.b - baseDisplay.b));
    }
    sony2fuji::applyDehaze(cpuRef, params.atmosphere.dehaze);
    for (auto& px : cpuRef.pixels) {
        px = sony2fuji::applyPointColorPixel(px, params.pointColor);
        px = sony2fuji::applySelectiveColorPixel(px, params.selectiveColor);
        px = sony2fuji::applyColorGrading(px, params.colorGrading);
    }
    sony2fuji::applyClarity(cpuRef, params.atmosphere.clarity);
    sony2fuji::applyTexture(cpuRef, params.atmosphere.texture);
    sony2fuji::applyFilmOptics(cpuRef, params.filmOptics);
    sony2fuji::applySharpenV2(cpuRef, params.sharpening, params.sharpenV2);
    sony2fuji::applyPhotoEffects(cpuRef, params.effects);

    const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
    checkPass(ok && diff <= (2.0f / 255.0f),
              "GLES SPIR-V VM combined all-v0.14.0 features parity maxDiff=" + std::to_string(diff));
}

void testDisplayInputAndViewportRoiGlesParity() {
    rawlabtest::glesVmStats().resetCounters();
    sony2fuji::GlesPhotoRenderer renderer;

    {
        const int w = 24, h = 16;
        const auto input = makeColorfulTestImage(w, h);
        const auto srgbLut = buildSyntheticLut("sRGB to sRGB", "ITU-R BT.709 to ITU-R BT.709", 5, false, false);
        const auto flog2Lut = buildSyntheticLut("F-Log2 to ITU-R BT.709", "F-Gamut to ITU-R BT.709", 5, true, false);
        const auto dcp = buildSyntheticDcpLook();
        checkPass(srgbLut != nullptr && flog2Lut != nullptr && dcp != nullptr,
                  "GLES DisplayInput parity looks load");

        auto checkDisplayLook = [&](const std::string& label,
                                    const std::shared_ptr<sony2fuji::LUT3D>& lut,
                                    const std::shared_ptr<const sony2fuji::DcpLook>& dcpLook,
                                    float strength) {
            sony2fuji::RenderParams params{};
            params.intent = sony2fuji::RenderIntent::Final;
            params.inputType = sony2fuji::RenderInputType::DisplayBuffer;
            params.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            params.displayInput = true;
            params.brightness = 1.0f;
            params.contrast = 1.0f;
            params.saturation = 1.0f;
            params.temperature = 6500.0f;
            params.lut = lut;
            params.dcp = dcpLook;
            params.lutStrength = strength;

            sony2fuji::ImageData gpuDisplay;
            const bool okDisplay = renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 0, gpuDisplay);

            params.displayInput = false;
            sony2fuji::ImageData gpuScene;
            const bool okScene = renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 0, gpuScene);

            sony2fuji::ImageData cpuRef(w, h);
            std::vector<sony2fuji::RGB> table;
            int sz = 0;
            if (lut) {
                sz = lut->getSize();
                table.reserve(size_t(sz) * sz * sz);
                for (int b = 0; b < sz; ++b)
                    for (int g = 0; g < sz; ++g)
                        for (int r = 0; r < sz; ++r)
                            table.push_back(lut->getValue(r, g, b));
            }
            const auto toFGamut = sony2fuji::photoLUTInputMatrix(lut ? lut->inputTransfer() : sony2fuji::LUTTransfer::FLog2);
            for (size_t i = 0; i < input.pixels.size(); ++i) {
                const auto& lin = input.pixels[i];
                const sony2fuji::RGB base(
                    sony2fuji::GammaConverter::applySRGBGamma(lin.r),
                    sony2fuji::GammaConverter::applySRGBGamma(lin.g),
                    sony2fuji::GammaConverter::applySRGBGamma(lin.b));
                sony2fuji::RGB out = base;
                if (dcpLook && strength > 0.0f) {
                    const auto looked = dcpLook->apply(lin);
                    out = {
                        base.r + (looked.r - base.r) * strength,
                        base.g + (looked.g - base.g) * strength,
                        base.b + (looked.b - base.b) * strength
                    };
                } else if (lut && strength > 0.0f) {
                    sony2fuji::RGB lutIn = base;
                    if (lut->inputTransfer() != sony2fuji::LUTTransfer::SRGB) {
                        const sony2fuji::RGB fg(
                            toFGamut[0][0] * lin.r + toFGamut[0][1] * lin.g + toFGamut[0][2] * lin.b,
                            toFGamut[1][0] * lin.r + toFGamut[1][1] * lin.g + toFGamut[1][2] * lin.b,
                            toFGamut[2][0] * lin.r + toFGamut[2][1] * lin.g + toFGamut[2][2] * lin.b);
                        lutIn = {
                            sony2fuji::encodePhotoLog(fg.r, lut->inputTransfer()),
                            sony2fuji::encodePhotoLog(fg.g, lut->inputTransfer()),
                            sony2fuji::encodePhotoLog(fg.b, lut->inputTransfer())
                        };
                    }
                    const auto dMin = lut->domainMin(), dMax = lut->domainMax();
                    const float nr = std::clamp((lutIn.r - dMin.r) / (dMax.r - dMin.r), 0.f, 1.f);
                    const float ng = std::clamp((lutIn.g - dMin.g) / (dMax.g - dMin.g), 0.f, 1.f);
                    const float nb = std::clamp((lutIn.b - dMin.b) / (dMax.b - dMin.b), 0.f, 1.f);
                    const auto looked = sony2fuji::detail::interpolateLUT(table.data(), sz, nr, ng, nb);
                    out = {
                        base.r + (looked.r - base.r) * strength,
                        base.g + (looked.g - base.g) * strength,
                        base.b + (looked.b - base.b) * strength
                    };
                }
                cpuRef.pixels[i] = out;
            }
            const float diff = okDisplay ? maxPixelDiff(gpuDisplay, cpuRef) : std::numeric_limits<float>::infinity();
            const float deltaVsScene = (okDisplay && okScene) ? maxPixelDiff(gpuDisplay, gpuScene) : 0.0f;
            checkPass(okDisplay && diff <= (2.0f / 255.0f),
                      "GLES DisplayInput [" + label + "] parity maxDiff=" + std::to_string(diff));
            checkPass(deltaVsScene > 0.02f,
                      "GLES DisplayInput [" + label + "] differs from scene neutral (delta=" +
                      std::to_string(deltaVsScene) + ")");
        };

        checkDisplayLook("no LUT", nullptr, nullptr, 0.0f);
        checkDisplayLook("sRGB LUT @ 0.70", srgbLut, nullptr, 0.70f);
        checkDisplayLook("FLog2 LUT @ 0.65", flog2Lut, nullptr, 0.65f);
        checkDisplayLook("DCP .rlook @ 0.60", nullptr, dcp, 0.60f);
    }

    {
        const int fullW = 96, fullH = 64;
        sony2fuji::ImageData full(fullW, fullH);
        for (int y = 0; y < fullH; ++y) {
            for (int x = 0; x < fullW; ++x) {
                float r = 0.08f + 0.75f * float(x) / (fullW - 1);
                float g = 0.06f + 0.65f * float(y) / (fullH - 1);
                float b = 0.12f + 0.40f * std::sin(float(x) * 0.25f) * std::cos(float(y) * 0.21f);
                if (x < 16 && y < 14) {
                    r = 1.6f; g = 1.4f; b = 1.2f;
                }
                full.at(x, y) = sony2fuji::RGB(std::max(0.01f, r), std::max(0.01f, g), std::max(0.01f, b));
            }
        }
        const int x0 = 28, y0 = 18, tileW = 40, tileH = 30;
        sony2fuji::ImageData tile(tileW, tileH);
        for (int y = 0; y < tileH; ++y)
            for (int x = 0; x < tileW; ++x)
                tile.at(x, y) = full.at(x0 + x, y0 + y);

        const sony2fuji::SubRectMap roiMap{fullW, fullH, double(x0), double(y0), double(tileW), double(tileH)};

        sony2fuji::ImageData guide = full;
        const sony2fuji::BasicToneV3 basicTone{0.55f, 0.50f};
        auto basicField = std::make_shared<sony2fuji::BasicToneV3Field>(
            sony2fuji::buildBasicToneV3Field(guide, fullW, fullH));
        sony2fuji::applyBasicToneV3WithField(guide, basicTone, *basicField);
        for (auto& p : guide.pixels) {
            p = {
                sony2fuji::GammaConverter::applySRGBGamma(p.r),
                sony2fuji::GammaConverter::applySRGBGamma(p.g),
                sony2fuji::GammaConverter::applySRGBGamma(p.b)
            };
        }
        auto dehazeField = std::make_shared<sony2fuji::DehazeAnalysis>(
            sony2fuji::buildDehazeAnalysis(guide, fullW, fullH, sony2fuji::ProcessingVersion::BasicV3));
        sony2fuji::applyDehazeWithAnalysis(guide, 0.35f, *dehazeField);
        auto clarityField = std::make_shared<sony2fuji::ClarityField>(
            sony2fuji::buildClarityField(guide, fullW, fullH, sony2fuji::ProcessingVersion::BasicV3));
        sony2fuji::applyClarityWithField(guide, 0.40f, *clarityField);
        sony2fuji::FilmOpticsOptions optics{};
        optics.halationAmount = 55.0f; optics.halationThreshold = 60.0f; optics.halationRadius = 40.0f; optics.halationHue = -20.0f;
        optics.bloomAmount = 45.0f; optics.bloomThreshold = 58.0f; optics.bloomRadius = 45.0f;
        auto opticsField = std::make_shared<sony2fuji::FilmOpticsField>(
            sony2fuji::buildFilmOpticsField(guide, fullW, fullH, optics));

        sony2fuji::RenderParams params{};
        params.intent = sony2fuji::RenderIntent::Final;
        params.inputType = sony2fuji::RenderInputType::DisplayBuffer;
        params.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        params.displayInput = true;
        params.preserveSourceResolution = true;
        params.brightness = 1.0f;
        params.contrast = 1.0f;
        params.saturation = 1.0f;
        params.temperature = 6500.0f;
        params.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
        params.basicV3 = true;
        params.basicTone = basicTone;
        params.basicToneField = basicField;
        params.atmosphere.dehaze = 0.35f;
        params.atmosphere.clarity = 0.40f;
        params.atmosphere.texture = 0.35f;
        params.filmOptics = optics;
        params.effects.vignetteAmount = -50.0f;
        params.effects.vignetteMidpoint = 40.0f;
        params.effects.vignetteFeather = 50.0f;
        params.effects.grainAmount = 35.0f;
        params.effects.grainSize = 25.0f;
        params.effects.grainRoughness = 50.0f;
        params.roiMap = roiMap;
        params.precomputedDehaze = dehazeField;
        params.precomputedClarity = clarityField;
        params.precomputedFilmOptics = opticsField;

        sony2fuji::ImageData gpuRoi;
        const bool okRoi = renderer.render(tile, sony2fuji::ColorSpace::sRGB, params, tileW, tileH, 0, gpuRoi);

        sony2fuji::ImageData cpuRef = tile;
        sony2fuji::applyBasicToneV3WithField(cpuRef, basicTone, *basicField, roiMap);
        for (auto& p : cpuRef.pixels) {
            p = {
                sony2fuji::GammaConverter::applySRGBGamma(p.r),
                sony2fuji::GammaConverter::applySRGBGamma(p.g),
                sony2fuji::GammaConverter::applySRGBGamma(p.b)
            };
        }
        sony2fuji::applyDehazeWithAnalysis(cpuRef, 0.35f, *dehazeField, roiMap);
        sony2fuji::applyClarityWithField(cpuRef, 0.40f, *clarityField, roiMap);
        const auto [texW, texH] = sony2fuji::resolveTextureSourceSize(tileW, tileH, roiMap);
        sony2fuji::applyTexture(cpuRef, 0.35f, texW, texH);
        sony2fuji::applyFilmOpticsWithField(cpuRef, *opticsField, optics, roiMap);
        sony2fuji::applyPhotoEffectsROI(cpuRef, params.effects, roiMap);

        params.roiMap = {};
        sony2fuji::ImageData gpuNoRoi;
        const bool okNoRoi = renderer.render(tile, sony2fuji::ColorSpace::sRGB, params, tileW, tileH, 0, gpuNoRoi);

        const float diff = okRoi ? maxPixelDiff(gpuRoi, cpuRef) : std::numeric_limits<float>::infinity();
        const float roiDelta = (okRoi && okNoRoi) ? maxPixelDiff(gpuRoi, gpuNoRoi) : 0.0f;
        checkPass(okRoi && renderer.lastRenderResident(),
                  "GLES SPIR-V VM ViewportROI runs on unified GPU-resident path");
        checkPass(rawlabtest::glesVmStats().createContextCalls == 1,
                  "GLES SPIR-V VM ViewportROI stays in single EGLContext (contexts=" +
                  std::to_string(rawlabtest::glesVmStats().createContextCalls) + ")");
        checkPass(okRoi && diff <= (2.0f / 255.0f),
                  "GLES SPIR-V VM ViewportROI full-stack parity maxDiff=" + std::to_string(diff));
        checkPass(roiDelta > 0.05f,
                  "GLES SPIR-V VM ViewportROI differs from local non-ROI coordinates (delta=" +
                  std::to_string(roiDelta) + ")");
    }
}

void testT1bGlesUnifiedContextAndResidency() {
    rawlabtest::glesVmStats().resetCounters();
    rawlabtest::glesVmConfig() = {};
    sony2fuji::GlesPhotoRenderer renderer;
    const int w = 24, h = 18;
    const auto input = makeColorfulTestImage(w, h);

    sony2fuji::RenderParams params{};
    params.intent = sony2fuji::RenderIntent::Preview;
    params.inputType = sony2fuji::RenderInputType::Buffer;
    params.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    params.brightness = 1.0f;
    params.contrast = 1.1f;
    params.saturation = 1.08f;
    params.exposureEV = 0.25f;
    params.atmosphere.texture = 0.30f;
    params.filmOptics.halationAmount = 40.0f;
    params.filmOptics.halationThreshold = 60.0f;
    params.filmOptics.halationRadius = 35.0f;
    params.filmOptics.bloomAmount = 30.0f;
    params.filmOptics.bloomThreshold = 60.0f;
    params.filmOptics.bloomRadius = 35.0f;
    params.sharpening = 0.50f;
    params.sharpenV2.luminanceV2 = true;
    params.sharpenV2.radius = 1.1f;
    params.sharpenV2.masking = 35.0f;
    params.effects.vignetteAmount = -25.0f;
    params.effects.grainAmount = 20.0f;

    auto cpuReference = [&](const sony2fuji::RenderParams& p) {
        sony2fuji::ImageData ref = input;
        const float expScale = std::exp2(p.exposureEV) * p.brightness;
        for (auto& px : ref.pixels) {
            px = {
                sony2fuji::neutralDisplay(px.r * expScale),
                sony2fuji::neutralDisplay(px.g * expScale),
                sony2fuji::neutralDisplay(px.b * expScale)};
        }
        if (p.atmosphere.dehaze != 0.0f) sony2fuji::applyDehaze(ref, p.atmosphere.dehaze);
        for (auto& px : ref.pixels) {
            px = {(px.r - 0.5f) * p.contrast + 0.5f, (px.g - 0.5f) * p.contrast + 0.5f, (px.b - 0.5f) * p.contrast + 0.5f};
            const float lum = px.r * 0.2126f + px.g * 0.7152f + px.b * 0.0722f;
            px = {lum + (px.r - lum) * p.saturation, lum + (px.g - lum) * p.saturation, lum + (px.b - lum) * p.saturation};
        }
        if (p.atmosphere.clarity != 0.0f) sony2fuji::applyClarity(ref, p.atmosphere.clarity);
        if (p.atmosphere.texture != 0.0f) sony2fuji::applyTexture(ref, p.atmosphere.texture);
        if (p.filmOptics.active()) sony2fuji::applyFilmOptics(ref, p.filmOptics);
        if (p.sharpening > 0.0f && p.sharpenV2.luminanceV2) sony2fuji::applySharpenV2(ref, p.sharpening, p.sharpenV2);
        if (p.effects.active()) sony2fuji::applyPhotoEffects(ref, p.effects);
        return ref;
    };

    sony2fuji::ImageData out1;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 101, out1),
              "T1-B GLES resident full-stack first render succeeds");
    checkPass(renderer.lastRenderResident(),
              "T1-B GLES full-stack executes on GPU-resident path");
    checkPass(rawlabtest::glesVmStats().createContextCalls == 1,
              "T1-B GLES full-stack uses single unified EGLContext without secondary FilterDevice (contexts=" +
              std::to_string(rawlabtest::glesVmStats().createContextCalls) + ")");
    checkPass(renderer.sourceUploadCount() == 1 && renderer.readbackCount() == 1,
              "T1-B GLES first full-stack render does 1 source upload and 1 final readback (uploads=" +
              std::to_string(renderer.sourceUploadCount()) + ", readbacks=" +
              std::to_string(renderer.readbackCount()) + ")");
    const float diff1 = maxPixelDiff(out1, cpuReference(params));
    checkPass(diff1 <= (2.0f / 255.0f),
              "T1-B GLES resident full-stack first render matches CPU reference (maxDiff=" + std::to_string(diff1) + ")");

    params.exposureEV = 0.65f;
    params.filmOptics.halationAmount = 60.0f;
    params.effects.vignetteAmount = -40.0f;
    sony2fuji::ImageData out2;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 101, out2),
              "T1-B GLES resident slider drag succeeds");
    checkPass(renderer.sourceUploadCount() == 1 && renderer.readbackCount() == 2 &&
              rawlabtest::glesVmStats().createContextCalls == 1,
              "T1-B GLES slider drag reuses cached source with 0 extra uploads, +1 readback, 1 EGLContext");
    const float diff2 = maxPixelDiff(out2, cpuReference(params));
    checkPass(diff2 <= (2.0f / 255.0f),
              "T1-B GLES resident slider drag matches CPU reference (maxDiff=" + std::to_string(diff2) + ")");

    sony2fuji::DehazeAnalysis dehazeCache{};
    params.dehazeCache = &dehazeCache;
    params.atmosphere.dehaze = 0.35f;
    params.atmosphere.clarity = 0.30f;
    sony2fuji::ImageData out3;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 101, out3),
              "T1-B GLES resident Dehaze+Clarity succeeds");
    checkPass(dehazeCache.builds == 1 && renderer.sourceUploadCount() == 1,
              "T1-B GLES Dehaze builds 1 cached analysis and keeps 0 extra source uploads");
    const float diff3 = maxPixelDiff(out3, cpuReference(params));
    checkPass(diff3 <= (2.0f / 255.0f),
              "T1-B GLES resident Dehaze+Clarity matches CPU reference (maxDiff=" + std::to_string(diff3) + ")");

    params.atmosphere.dehaze = 0.65f;
    sony2fuji::ImageData out4;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 101, out4),
              "T1-B GLES Dehaze slider tweak succeeds");
    checkPass(dehazeCache.builds == 1 && renderer.sourceUploadCount() == 1,
              "T1-B GLES Dehaze slider tweak reuses DehazeAnalysis cache");

    renderer.releaseSourceCache();
    sony2fuji::ImageData out5;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 101, out5),
              "T1-B GLES render after releaseSourceCache succeeds");
    checkPass(renderer.sourceUploadCount() == 2 && maxPixelDiff(out5, out4) <= 1e-5f,
              "T1-B GLES releaseSourceCache forces clean re-upload with identical pixels");
}

void testSpotHealGlesParity() {
    rawlabtest::resetGlesVmState();
    sony2fuji::GlesPhotoRenderer renderer;
    const uint32_t w = 64u, h = 48u;
    auto input = makeColorfulTestImage(static_cast<int>(w), static_cast<int>(h));
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / w;
            const float v = (y + 0.5f) / h;
            if (u < 0.25f && v < 0.25f) {
                input.at(static_cast<int>(x), static_cast<int>(y)) = sony2fuji::RGB(0.15f, 0.72f, 0.20f);
            }
            const float dx = u - 0.5f, dy = v - 0.5f;
            if (dx * dx + dy * dy < 0.004f) {
                input.at(static_cast<int>(x), static_cast<int>(y)) = sony2fuji::RGB(0.95f, 0.12f, 0.12f);
            }
        }
    }

    sony2fuji::SpotHealOptions sh;
    sony2fuji::SpotHealItem i0;
    i0.id = "gles-heal";
    i0.mode = sony2fuji::SpotHealMode::Heal;
    i0.shape = sony2fuji::SpotHealShape::Circle;
    i0.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    i0.radius = 0.08f;
    i0.feather = 40.0f;
    i0.opacity = 100.0f;
    i0.target = {0.5f, 0.5f};
    i0.source = {0.15f, 0.15f};
    sh.items.push_back(i0);

    sony2fuji::SpotHealItem i1;
    i1.id = "gles-stroke";
    i1.mode = sony2fuji::SpotHealMode::Clone;
    i1.shape = sony2fuji::SpotHealShape::Stroke;
    i1.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
    i1.radius = 0.05f;
    i1.feather = 25.0f;
    i1.opacity = 90.0f;
    i1.target = {0.75f, 0.75f};
    i1.points = {{0.70f, 0.75f}, {0.75f, 0.75f}, {0.80f, 0.78f}};
    sh.items.push_back(i1);

    sony2fuji::RenderParams params;
    params.inputType = sony2fuji::RenderInputType::Buffer;
    params.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    params.inputIsLinear = true;
    params.displayInput = true;
    params.exposureEV = 0.25f;
    params.basicV3 = true;
    params.basicTone = {-0.25f, 0.35f};
    params.computeBasicToneFieldOnGpu = true;
    params.spotHeal = sh;
    params.calibration.redHue = 10.0f;

    sony2fuji::ImageData glesOut;
    const auto glesRes = renderer.renderWithOutcome(input, sony2fuji::ColorSpace::sRGB, params, w, h, 77u, glesOut);
    checkPass(glesRes.succeeded(), "GLES SpotHeal SPIR-V VM render succeeded");

    sony2fuji::ImageData cpuRef = input;
    const float expScale = std::exp2(params.exposureEV);
    for (auto& px : cpuRef.pixels) {
        px.r *= expScale; px.g *= expScale; px.b *= expScale;
    }
    sony2fuji::applySpotHeal(cpuRef, sh);
    auto btField = sony2fuji::buildBasicToneV3Field(cpuRef, static_cast<int>(w), static_cast<int>(h));
    const auto prepCal = sony2fuji::prepareCameraCalibration(params.calibration);
    for (auto& px : cpuRef.pixels) {
        px = sony2fuji::applyCameraCalibrationPixel(px, prepCal);
    }
    sony2fuji::applyBasicToneV3WithField(cpuRef, params.basicTone, btField, {});
    for (auto& px : cpuRef.pixels) {
        auto enc = [](float c) {
            c = std::clamp(c, 0.0f, 1.0f);
            return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
        };
        px = sony2fuji::RGB(enc(px.r), enc(px.g), enc(px.b));
    }

    int maxDnDiff = 0;
    auto qDn = [](float v) -> int {
        return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
    };
    for (size_t i = 0; i < cpuRef.pixels.size(); ++i) {
        maxDnDiff = std::max(maxDnDiff, std::abs(qDn(cpuRef.pixels[i].r) - qDn(glesOut.pixels[i].r)));
        maxDnDiff = std::max(maxDnDiff, std::abs(qDn(cpuRef.pixels[i].g) - qDn(glesOut.pixels[i].g)));
        maxDnDiff = std::max(maxDnDiff, std::abs(qDn(cpuRef.pixels[i].b) - qDn(glesOut.pixels[i].b)));
    }
    checkPass(maxDnDiff <= 2,
              "GLES SpotHeal+BasicToneV3+Calibration matches CPU within <= 2 DN (maxDnDiff=" + std::to_string(maxDnDiff) + ")");

    renderer.releaseWorkspace();
    sony2fuji::ImageData glesOut2;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 77u, glesOut2),
              "GLES SpotHeal re-render after releaseWorkspace succeeds");

    {
        sony2fuji::SpotHealOptions chainSh;
        sony2fuji::SpotHealItem c0;
        c0.id = "gles-chain-0";
        c0.mode = sony2fuji::SpotHealMode::Clone;
        c0.shape = sony2fuji::SpotHealShape::Circle;
        c0.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        c0.radius = 0.08f;
        c0.feather = 0.0f;
        c0.opacity = 100.0f;
        c0.target = {0.75f, 0.75f};
        c0.source = {0.15f, 0.15f};
        chainSh.items.push_back(c0);

        sony2fuji::SpotHealItem c1;
        c1.id = "gles-chain-1";
        c1.mode = sony2fuji::SpotHealMode::Heal;
        c1.shape = sony2fuji::SpotHealShape::Circle;
        c1.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        c1.radius = 0.06f;
        c1.feather = 30.0f;
        c1.opacity = 100.0f;
        c1.target = {0.82f, 0.78f};
        c1.source = {0.75f, 0.75f};
        chainSh.items.push_back(c1);

        const sony2fuji::SubRectMap roiMap{static_cast<int>(w), static_cast<int>(h), 32.0, 24.0, 32.0, 24.0};
        sony2fuji::ImageData tile(32, 24);
        for (int y = 0; y < 24; ++y) {
            for (int x = 0; x < 32; ++x) {
                tile.at(x, y) = input.at(32 + x, 24 + y);
            }
        }
        auto auxSet = std::make_shared<sony2fuji::SpotHealAuxPatchSet>();
        sony2fuji::SpotHealAuxPatch aux;
        aux.normX0 = 0.0f;
        aux.normY0 = 0.0f;
        aux.normX1 = 0.4f;
        aux.normY1 = 0.4f;
        aux.width = static_cast<int>(std::lround(0.4f * w));
        aux.height = static_cast<int>(std::lround(0.4f * h));
        aux.pixels.resize(static_cast<size_t>(aux.width) * static_cast<size_t>(aux.height));
        for (int y = 0; y < aux.height; ++y) {
            for (int x = 0; x < aux.width; ++x) {
                aux.pixels[static_cast<size_t>(y) * aux.width + x] = input.at(x, y);
            }
        }
        auxSet->patches.push_back(std::move(aux));

        std::vector<sony2fuji::ResolvedSpotHealItem> chainRes;
        sony2fuji::resolveSpotHealSources(input, chainSh, sony2fuji::SubRectMap{}, chainRes);

        sony2fuji::RenderParams roiParams;
        roiParams.inputType = sony2fuji::RenderInputType::Buffer;
        roiParams.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        roiParams.inputIsLinear = true;
        roiParams.displayInput = true;
        roiParams.preserveSourceResolution = true;
        roiParams.roiMap = roiMap;
        roiParams.spotHeal = chainSh;
        roiParams.resolvedSpotHeal = std::make_shared<std::vector<sony2fuji::ResolvedSpotHealItem>>(chainRes);
        roiParams.spotHealAuxPatches = auxSet;

        sony2fuji::ImageData glesRoiOut;
        const auto roiRes = renderer.renderWithOutcome(tile, sony2fuji::ColorSpace::sRGB, roiParams, 32u, 24u, 78u, glesRoiOut);
        checkPass(roiRes.succeeded(), "GLES SpotHeal multi-item + distant auxPatches ROI render succeeded");

        sony2fuji::ImageData cpuRoiRef = tile;
        sony2fuji::applySpotHeal(cpuRoiRef, chainSh, roiMap, &chainRes, auxSet.get());
        for (auto& px : cpuRoiRef.pixels) {
            auto enc = [](float c) {
                c = std::clamp(c, 0.0f, 1.0f);
                return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
            };
            px = sony2fuji::RGB(enc(px.r), enc(px.g), enc(px.b));
        }
        int roiMaxDn = 0;
        for (size_t i = 0; i < cpuRoiRef.pixels.size(); ++i) {
            roiMaxDn = std::max(roiMaxDn, std::abs(qDn(cpuRoiRef.pixels[i].r) - qDn(glesRoiOut.pixels[i].r)));
            roiMaxDn = std::max(roiMaxDn, std::abs(qDn(cpuRoiRef.pixels[i].g) - qDn(glesRoiOut.pixels[i].g)));
            roiMaxDn = std::max(roiMaxDn, std::abs(qDn(cpuRoiRef.pixels[i].b) - qDn(glesRoiOut.pixels[i].b)));
        }
        checkPass(roiMaxDn <= 2,
                  "GLES SpotHeal multi-item ping-pong + distant auxPatches ROI matches CPU within <= 2 DN (maxDnDiff=" +
                  std::to_string(roiMaxDn) + ")");
    }

    rawlabtest::glesVmConfig().maxSsboBytes = 4096;
    sony2fuji::GlesPhotoRenderer ovRenderer;
    sony2fuji::ImageData ovOut;
    uint64_t bfCounter = 0;
    params.basicToneFieldBuildCounter = &bfCounter;
    const auto ovRes = ovRenderer.renderWithOutcome(input, sony2fuji::ColorSpace::sRGB, params, w, h, 78u, ovOut);
    rawlabtest::glesVmConfig().maxSsboBytes = 64 * 1024 * 1024;
    checkPass(!ovRes.succeeded() && ovRes.failure == sony2fuji::GpuFailureKind::Unsupported &&
              ovRes.fault == sony2fuji::GpuBackendFault::UnsupportedCapability && bfCounter == 0u,
              "GLES !fullResident with SpotHeal returns UnsupportedCapability before cpuFallbackBasicField");
}

void testLocalMasksGlesParity() {
    rawlabtest::resetGlesVmState();
    sony2fuji::GlesPhotoRenderer renderer;
    const int w = 48, h = 36;
    sony2fuji::ImageData input(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / float(w);
            const float v = (y + 0.5f) / float(h);
            const float chk = (((x / 3) + (y / 3)) & 1) ? 0.06f : -0.05f;
            float r = std::clamp(0.10f + 0.55f * u + chk, 0.01f, 1.4f);
            float g = std::clamp(0.12f + 0.45f * v - chk, 0.01f, 1.3f);
            float b = std::clamp(0.08f + 0.48f * (1.0f - u), 0.01f, 1.2f);
            if (x > w * 3 / 4 && y < h / 4) {
                r = 2.4f; g = 1.9f; b = 1.6f;
            }
            input.at(x, y) = sony2fuji::RGB(r, g, b);
        }
    }

    sony2fuji::LocalMaskStackOptions stack;
    {
        sony2fuji::LocalMaskLayer l0;
        l0.id = "gles_pt";
        sony2fuji::MaskComponent cLin;
        cLin.id = "lin";
        cLin.kind = sony2fuji::MaskComponentKind::LinearGradient;
        cLin.linear = {{0.1f, 0.1f}, {0.9f, 0.9f}, 80.0f};
        sony2fuji::MaskComponent cRad;
        cRad.id = "rad";
        cRad.op = sony2fuji::MaskBooleanOp::Subtract;
        cRad.kind = sony2fuji::MaskComponentKind::RadialGradient;
        cRad.radial = {{0.25f, 0.25f}, 0.20f, 0.15f, 20.0f, 60.0f, 35.0f};
        sony2fuji::MaskComponent cLsp;
        cLsp.id = "lsp";
        cLsp.op = sony2fuji::MaskBooleanOp::Subtract;
        cLsp.kind = sony2fuji::MaskComponentKind::LowSatProtect;
        cLsp.lowSatProtect = {0.25f, 0.2f, 50.0f};
        l0.components = {cLin, cRad, cLsp};
        l0.adjustments.exposureEv = 0.45f;
        l0.adjustments.temperature = 30.0f;
        l0.adjustments.tint = -20.0f;
        l0.adjustments.highlights = -0.45f;
        l0.adjustments.shadows = 0.35f;
        l0.adjustments.whitePoint = 0.25f;
        l0.adjustments.blackPoint = -0.15f;
        l0.adjustments.contrast = 0.30f;
        l0.adjustments.hueShift = 24.0f;
        l0.adjustments.saturation = 0.25f;
        l0.adjustments.toneCurve.mode = sony2fuji::ToneCurveMode::Custom;
        l0.adjustments.toneCurve.count = 3;
        l0.adjustments.toneCurve.points[0] = {0.0, 0.02};
        l0.adjustments.toneCurve.points[1] = {0.5, 0.60};
        l0.adjustments.toneCurve.points[2] = {1.0, 0.98};
        stack.layers.push_back(l0);
    }
    {
        sony2fuji::LocalMaskLayer l1;
        l1.id = "gles_sp";
        sony2fuji::MaskComponent cBr;
        cBr.id = "br";
        cBr.kind = sony2fuji::MaskComponentKind::Brush;
        sony2fuji::BrushStroke st;
        st.radius = 0.30f; st.feather = 35.0f; st.flow = 85.0f; st.density = 90.0f; st.autoMask = true;
        st.points = {{0.45f, 0.45f}, {0.65f, 0.55f}};
        sony2fuji::BrushStroke er;
        er.radius = 0.08f; er.feather = 0.0f; er.erase = true;
        er.points = {{0.50f, 0.50f}};
        cBr.brush.strokes = {st, er};
        sony2fuji::MaskComponent cLum;
        cLum.id = "lum";
        cLum.op = sony2fuji::MaskBooleanOp::Intersect;
        cLum.kind = sony2fuji::MaskComponentKind::LuminanceRange;
        cLum.luminanceRange = {0.10f, 0.95f, 0.08f, 0.05f};
        sony2fuji::MaskComponent cCol;
        cCol.id = "col";
        cCol.op = sony2fuji::MaskBooleanOp::Add;
        cCol.kind = sony2fuji::MaskComponentKind::ColorRange;
        cCol.colorRange = {20.0f, 0.7f, 0.6f, 60.0f, 60.0f, 60.0f, 60.0f};
        l1.components = {cBr, cLum, cCol};
        l1.adjustments.dehaze = 0.35f;
        l1.adjustments.denoise = 0.40f;
        l1.adjustments.clarity = 0.45f;
        l1.adjustments.texture = 0.35f;
        l1.adjustments.sharpening = 0.50f;
        stack.layers.push_back(l1);
    }
    {
        sony2fuji::LocalMaskLayer l2;
        l2.id = "gles_inv_empty";
        l2.inverted = true;
        l2.amount = 35.0f;
        l2.adjustments.exposureEv = -0.35f;
        l2.adjustments.sharpening = -0.30f;
        stack.layers.push_back(l2);
    }

    sony2fuji::RenderParams params{};
    params.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    params.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    params.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
    params.sizeMode = sony2fuji::RenderSizeMode::Native;
    params.intent = sony2fuji::RenderIntent::Preview;
    params.displayInput = true;
    params.processingVersion = sony2fuji::ProcessingVersion::C5V2;
    params.localMasks = stack;

    auto applyDisplayTransfer = [](sony2fuji::ImageData& img) {
        for (auto& px : img.pixels) {
            px = {
                sony2fuji::GammaConverter::applySRGBGamma(px.r),
                sony2fuji::GammaConverter::applySRGBGamma(px.g),
                sony2fuji::GammaConverter::applySRGBGamma(px.b)
            };
        }
    };

    sony2fuji::ImageData gpuOut;
    const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, params, w, h, 1u, gpuOut);
    sony2fuji::ImageData cpuRef = input;
    sony2fuji::applyLocalMasks(cpuRef, stack);
    applyDisplayTransfer(cpuRef);
    const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
    checkPass(ok && renderer.lastRenderResident(),
              "GLES SPIR-V VM local masks full stack executes on resident path");
    checkPass(diff <= (2.0f / 255.0f),
              "GLES SPIR-V VM local masks 6-comp/16-op parity maxDiff=" + std::to_string(diff));

    const int x0 = 14, y0 = 10, tw = 24, th = 18;
    sony2fuji::ImageData roiTile(tw, th);
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x)
            roiTile.at(x, y) = input.at(x0 + x, y0 + y);
    const sony2fuji::SubRectMap roiMap{w, h, double(x0), double(y0), double(tw), double(th)};
    auto anchors = std::make_shared<sony2fuji::LocalMaskPreparedAnchors>(
        sony2fuji::prepareLocalMaskAnchors(input, stack));
    sony2fuji::RenderParams roiParams = params;
    roiParams.roiMap = roiMap;
    roiParams.precomputedLocalMaskAnchors = anchors.get();

    sony2fuji::ImageData gpuRoi;
    const bool okRoi = renderer.render(roiTile, sony2fuji::ColorSpace::sRGB, roiParams, tw, th, 0u, gpuRoi);
    sony2fuji::ImageData cpuRoi = roiTile;
    sony2fuji::applyLocalMasks(cpuRoi, stack, roiMap, anchors.get());
    applyDisplayTransfer(cpuRoi);
    const float roiDiff = okRoi ? maxPixelDiff(gpuRoi, cpuRoi) : std::numeric_limits<float>::infinity();
    checkPass(okRoi && roiDiff <= (2.0f / 255.0f),
              "GLES SPIR-V VM local masks ViewportROI parity maxDiff=" + std::to_string(roiDiff));

    sony2fuji::RenderParams emptyParams = params;
    emptyParams.localMasks.layers.clear();
    sony2fuji::ImageData gpuEmpty;
    const bool okEmpty = renderer.render(input, sony2fuji::ColorSpace::sRGB, emptyParams, w, h, 0u, gpuEmpty);
    sony2fuji::RenderParams offParams = params;
    for (auto& ly : offParams.localMasks.layers) ly.enabled = false;
    sony2fuji::ImageData gpuOff;
    const bool okOff = renderer.render(input, sony2fuji::ColorSpace::sRGB, offParams, w, h, 0u, gpuOff);
    const float offDiff = (okEmpty && okOff) ? maxPixelDiff(gpuOff, gpuEmpty) : std::numeric_limits<float>::infinity();
    checkPass(okEmpty && okOff && offDiff <= 1e-6f,
              "GLES SPIR-V VM disabled local masks exact zero-overhead bypass (diff=" + std::to_string(offDiff) + ")");
}

void testCombinedSpotHealAndLocalMasksGlesParity() {
    rawlabtest::resetGlesVmState();
    sony2fuji::GlesPhotoRenderer renderer;
    const uint32_t w = 48u, h = 36u;
    auto input = makeColorfulTestImage(static_cast<int>(w), static_cast<int>(h));
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / float(w);
            const float v = (y + 0.5f) / float(h);
            if (u < 0.28f && v < 0.28f) {
                input.at(static_cast<int>(x), static_cast<int>(y)) = sony2fuji::RGB(0.10f, 0.42f, 0.14f);
            }
            const float dx = u - 0.55f, dy = v - 0.55f;
            if (dx * dx + dy * dy < 0.008f) {
                input.at(static_cast<int>(x), static_cast<int>(y)) = sony2fuji::RGB(0.95f, 0.92f, 0.88f);
            }
        }
    }

    sony2fuji::SpotHealOptions sh;
    sony2fuji::SpotHealItem item;
    item.id = "comb-sh";
    item.mode = sony2fuji::SpotHealMode::Clone;
    item.shape = sony2fuji::SpotHealShape::Circle;
    item.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    item.radius = 0.10f;
    item.feather = 20.0f;
    item.opacity = 100.0f;
    item.target = {0.55f, 0.55f};
    item.source = {0.14f, 0.14f};
    sh.items.push_back(item);

    sony2fuji::LocalMaskStackOptions lm;
    sony2fuji::LocalMaskLayer layer;
    layer.id = "comb-lm";
    sony2fuji::MaskComponent cLum;
    cLum.id = "lum";
    cLum.kind = sony2fuji::MaskComponentKind::LuminanceRange;
    cLum.luminanceRange = {0.02f, 0.55f, 0.05f, 0.05f};
    sony2fuji::MaskComponent cBr;
    cBr.id = "br";
    cBr.op = sony2fuji::MaskBooleanOp::Intersect;
    cBr.kind = sony2fuji::MaskComponentKind::Brush;
    sony2fuji::BrushStroke st;
    st.radius = 0.35f; st.feather = 25.0f; st.flow = 100.0f; st.density = 100.0f; st.autoMask = true;
    st.points = {{0.55f, 0.55f}};
    cBr.brush.strokes = {st};
    layer.components = {cLum, cBr};
    layer.adjustments.exposureEv = -0.65f;
    layer.adjustments.saturation = 0.35f;
    layer.adjustments.clarity = 0.30f;
    lm.layers.push_back(layer);

    sony2fuji::RenderParams params{};
    params.inputType = sony2fuji::RenderInputType::Buffer;
    params.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    params.inputIsLinear = true;
    params.displayInput = true;
    params.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    params.exposureEV = 0.15f;
    params.basicV3 = true;
    params.basicTone = {-0.20f, 0.25f};
    params.computeBasicToneFieldOnGpu = true;
    params.calibration.redHue = 8.0f;
    params.defringe.purpleAmount = 0.35f;
    params.spotHeal = sh;
    params.localMasks = lm;

    sony2fuji::ImageData glesOut;
    const auto glesRes = renderer.renderWithOutcome(input, sony2fuji::ColorSpace::sRGB, params, w, h, 91u, glesOut);
    checkPass(glesRes.succeeded() && renderer.lastRenderResident(),
              "GLES combined SpotHeal+LocalMasks+BasicToneV3+Calibration+Defringe render succeeded");

    sony2fuji::ImageData cpuRef = input;
    const float expScale = std::exp2(params.exposureEV);
    for (auto& px : cpuRef.pixels) {
        px.r *= expScale; px.g *= expScale; px.b *= expScale;
    }
    sony2fuji::applySpotHeal(cpuRef, sh);
    auto btField = sony2fuji::buildBasicToneV3Field(cpuRef, static_cast<int>(w), static_cast<int>(h));
    const auto prepCal = sony2fuji::prepareCameraCalibration(params.calibration);
    for (auto& px : cpuRef.pixels) {
        px = sony2fuji::applyCameraCalibrationPixel(px, prepCal);
    }
    sony2fuji::applyBasicToneV3WithField(cpuRef, params.basicTone, btField, {});
    sony2fuji::applyDefringe(cpuRef, params.defringe);
    sony2fuji::applyLocalMasks(cpuRef, lm);
    for (auto& px : cpuRef.pixels) {
        px = {
            sony2fuji::GammaConverter::applySRGBGamma(px.r),
            sony2fuji::GammaConverter::applySRGBGamma(px.g),
            sony2fuji::GammaConverter::applySRGBGamma(px.b)
        };
    }

    auto qDn = [](float v) -> int {
        return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
    };
    int maxDnDiff = 0;
    for (size_t i = 0; i < cpuRef.pixels.size(); ++i) {
        maxDnDiff = std::max(maxDnDiff, std::abs(qDn(cpuRef.pixels[i].r) - qDn(glesOut.pixels[i].r)));
        maxDnDiff = std::max(maxDnDiff, std::abs(qDn(cpuRef.pixels[i].g) - qDn(glesOut.pixels[i].g)));
        maxDnDiff = std::max(maxDnDiff, std::abs(qDn(cpuRef.pixels[i].b) - qDn(glesOut.pixels[i].b)));
    }
    checkPass(maxDnDiff <= 2,
              "GLES combined SpotHeal[3]+LocalMasks[6] matches CPU within <= 2 DN (maxDnDiff=" + std::to_string(maxDnDiff) + ")");

    sony2fuji::RenderParams shOnly = params;
    shOnly.localMasks.layers.clear();
    sony2fuji::ImageData glesShOnly;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, shOnly, w, h, 91u, glesShOnly),
              "GLES SpotHeal-only reference render succeeded");
    int lmDelta = 0;
    for (size_t i = 0; i < glesOut.pixels.size(); ++i) {
        lmDelta = std::max(lmDelta, std::abs(qDn(glesOut.pixels[i].g) - qDn(glesShOnly.pixels[i].g)));
    }
    checkPass(lmDelta >= 15,
              "GLES combined render applies LocalMasks on post-SpotHeal pixels (delta=" + std::to_string(lmDelta) + " DN)");
}

void testFrontEndV4SceneGamutCompression() {
    constexpr int W = 16, H = 16;
    sony2fuji::ImageData input;
    input.width = W;
    input.height = H;
    input.pixels.resize(static_cast<size_t>(W) * H);
    uint32_t rng = 0x51A7BEEFu;
    auto nextF = [&]() {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<float>((rng >> 8) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    };
    for (int i = 0; i < W * H; ++i) {
        if (i < 64) {
            input.pixels[i] = sony2fuji::RGB(0.15f + 1.0f * nextF(), 0.15f + 1.0f * nextF(), 0.15f + 1.0f * nextF());
        } else if (i < 192) {
            input.pixels[i] = sony2fuji::RGB(-0.55f + 2.2f * nextF(), -0.55f + 2.2f * nextF(), -0.55f + 2.2f * nextF());
        } else {
            input.pixels[i] = sony2fuji::RGB(-0.04f + 0.08f * nextF(), -0.04f + 0.08f * nextF(), -0.04f + 0.08f * nextF());
        }
    }

    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::RenderParams paramsV4;
    paramsV4.inputType = sony2fuji::RenderInputType::Raw;
    paramsV4.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
    paramsV4.basicV3 = true;

    sony2fuji::ImageData gpuV4;
    const bool okV4 = renderer.render(input, sony2fuji::ColorSpace::sRGB, paramsV4, W, H, 101, gpuV4);
    sony2fuji::ImageData cpuV4 = input;
    for (size_t i = 0; i < input.pixels.size(); ++i) {
        cpuV4.pixels[i] = sony2fuji::neutralDisplayRgb(input.pixels[i], true);
    }
    const float diffSingle = maxPixelDiff(gpuV4, cpuV4);
    checkPass(okV4 && diffSingle <= 5e-5f,
              "GLES FrontEndV4 single-stage scene gamut compression parity <= 5e-5 maxDiff=" + std::to_string(diffSingle));

    sony2fuji::RenderParams paramsV3 = paramsV4;
    paramsV3.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    sony2fuji::ImageData gpuV3;
    const bool okV3 = renderer.render(input, sony2fuji::ColorSpace::sRGB, paramsV3, W, H, 102, gpuV3);
    sony2fuji::ImageData cpuV3 = input;
    for (size_t i = 0; i < input.pixels.size(); ++i) {
        cpuV3.pixels[i] = sony2fuji::neutralDisplayRgb(input.pixels[i], false);
    }
    const float diffV3 = maxPixelDiff(gpuV3, cpuV3);
    const float v3VsV4 = maxPixelDiff(gpuV3, gpuV4);
    checkPass(okV3 && diffV3 <= 5e-5f,
              "GLES BasicV3 neutral display unchanged parity <= 5e-5 maxDiff=" + std::to_string(diffV3));
    checkPass(v3VsV4 > 0.02f,
              "GLES FrontEndV4 differs from BasicV3 on out-of-gamut pixels diff=" + std::to_string(v3VsV4));
}

void testFrontEndV4AppendixUnboundedClamps() {
    constexpr uint32_t W = 24, H = 24;
    sony2fuji::ImageData base(static_cast<int>(W), static_cast<int>(H));
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            const bool hi = ((x + y) & 1u) == 0u;
            if (x < W / 2) {
                base.pixels[static_cast<size_t>(y) * W + x] = hi
                    ? sony2fuji::RGB(0.95f, 0.02f, 0.08f)
                    : sony2fuji::RGB(0.40f, 0.01f, 0.05f);
            } else {
                base.pixels[static_cast<size_t>(y) * W + x] = hi
                    ? sony2fuji::RGB(0.92f, 0.88f, 0.01f)
                    : sony2fuji::RGB(0.10f, 0.70f, 0.04f);
            }
        }
    }

    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::RenderParams pV4;
    pV4.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    pV4.displayInput = true;
    pV4.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
    pV4.basicV3 = true;
    pV4.saturation = 1.85f;
    pV4.pointColor.swatchCount = 1;
    pV4.pointColor.swatches[0].enabled = true;
    pV4.pointColor.swatches[0].srcHue = 0.0f;
    pV4.pointColor.swatches[0].srcSaturation = 1.0f;
    pV4.pointColor.swatches[0].srcLuminance = 1.0f;
    pV4.pointColor.swatches[0].hueShift = 10.0f;
    pV4.pointColor.swatches[0].range = 80.0f;
    pV4.selectiveColor.method = sony2fuji::SelectiveColorMethod::Absolute;
    pV4.selectiveColor.bands[0].cyan = -15.0f;
    pV4.filmOptics.halationAmount = 35.0f;
    pV4.filmOptics.halationThreshold = 55.0f;
    pV4.filmOptics.halationRadius = 25.0f;
    pV4.sharpening = 0.5f;
    pV4.sharpenV2.luminanceV2 = true;
    pV4.sharpenV2.radius = 1.0f;
    pV4.effects.grainAmount = 30.0f;
    pV4.effects.grainSize = 25.0f;
    pV4.effects.grainRoughness = 50.0f;

    sony2fuji::RenderParams pV3 = pV4;
    pV3.processingVersion = sony2fuji::ProcessingVersion::BasicV3;

    sony2fuji::ImageData gpuV4, gpuV3;
    const bool ok4 = renderer.render(base, sony2fuji::ColorSpace::sRGB, pV4, W, H, 201, gpuV4);
    const bool ok3 = renderer.render(base, sony2fuji::ColorSpace::sRGB, pV3, W, H, 202, gpuV3);

    auto runCpu = [&](bool unbounded) {
        sony2fuji::ImageData img = base;
        for (auto& px : img.pixels) {
            px = sony2fuji::RGB(
                sony2fuji::GammaConverter::applySRGBGamma(px.r),
                sony2fuji::GammaConverter::applySRGBGamma(px.g),
                sony2fuji::GammaConverter::applySRGBGamma(px.b));
            const float luma = 0.2126f * px.r + 0.7152f * px.g + 0.0722f * px.b;
            px = sony2fuji::RGB(
                luma + (px.r - luma) * pV4.saturation,
                luma + (px.g - luma) * pV4.saturation,
                luma + (px.b - luma) * pV4.saturation);
        }
        sony2fuji::applyPointColor(img, pV4.pointColor, unbounded);
        sony2fuji::applySelectiveColor(img, pV4.selectiveColor, unbounded);
        sony2fuji::applyFilmOptics(img, pV4.filmOptics, unbounded);
        sony2fuji::applySharpenV2(img, pV4.sharpening, pV4.sharpenV2, unbounded);
        sony2fuji::applyPhotoEffects(img, pV4.effects, unbounded);
        return img;
    };
    const sony2fuji::ImageData cpuV4 = runCpu(true);
    const sony2fuji::ImageData cpuV3 = runCpu(false);

    float minV4 = 1e9f, maxV4 = -1e9f, minV3 = 1e9f, maxV3 = -1e9f;
    for (const auto& px : gpuV4.pixels) {
        minV4 = std::min({minV4, px.r, px.g, px.b});
        maxV4 = std::max({maxV4, px.r, px.g, px.b});
    }
    for (const auto& px : gpuV3.pixels) {
        minV3 = std::min({minV3, px.r, px.g, px.b});
        maxV3 = std::max({maxV3, px.r, px.g, px.b});
    }
    const float diffV4 = maxPixelDiff(gpuV4, cpuV4);
    const float diffV3 = maxPixelDiff(gpuV3, cpuV3);
    checkPass(ok4 && minV4 < -0.05f && maxV4 > 1.05f && diffV4 <= 5e-4f,
              "GLES FrontEndV4 preserves unbounded display intermediates (min=" + std::to_string(minV4) +
              ", max=" + std::to_string(maxV4) + ", maxDiff=" + std::to_string(diffV4) + ")");
    checkPass(ok3 && minV3 >= -1e-6f && maxV3 <= 1.0f + 1e-6f && diffV3 <= 5e-4f,
              "GLES BasicV3 clamps display intermediates to [0, 1] (maxDiff=" + std::to_string(diffV3) + ")");
}

void testWideGamutExportGlesParity() {
    constexpr uint32_t W = 16, H = 16;
    sony2fuji::ImageData input(static_cast<int>(W), static_cast<int>(H));
    const std::array<sony2fuji::RGB, 6> samples = {{
        {0.95f, -0.04f, -0.02f},
        {-0.06f, 0.85f, 0.12f},
        {-0.05f, 0.45f, 0.92f},
        {0.85f, -0.03f, 0.72f},
        {0.35f, 0.20f, 0.14f},
        {0.25f, 0.25f, 0.25f}
    }};
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            input.pixels[size_t(y) * W + x] = samples[(y / 2 + x / 2) % samples.size()];
        }
    }

    sony2fuji::GlesPhotoRenderer renderer;
    const sony2fuji::ToneCurve lumCurve(
        {sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.0}, {0.5, 0.62}, {1.0, 1.0}}}},
        sony2fuji::ToneCurveEndpoints::Free);

    for (sony2fuji::ExportColorSpace cs : {
             sony2fuji::ExportColorSpace::sRGB,
             sony2fuji::ExportColorSpace::DisplayP3,
             sony2fuji::ExportColorSpace::AdobeRGB,
             sony2fuji::ExportColorSpace::ProPhotoRGB}) {
        const char* csName =
            cs == sony2fuji::ExportColorSpace::DisplayP3 ? "display_p3" :
            cs == sony2fuji::ExportColorSpace::AdobeRGB ? "adobe_rgb" :
            cs == sony2fuji::ExportColorSpace::ProPhotoRGB ? "prophoto_rgb" : "srgb";

        sony2fuji::RenderParams rp;
        rp.inputType = sony2fuji::RenderInputType::Raw;
        rp.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
        rp.basicV3 = true;
        rp.contrast = 1.12f;
        rp.saturation = 1.15f;
        rp.customCurve = lumCurve;
        rp.curveApplyToLuminosity = true;
        rp.exportColorSpace = cs;
        rp.outputSharpening = sony2fuji::OutputSharpening::Standard;
        rp.applyOutputSharpeningOnGpu = true;
        rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;

        const sony2fuji::TargetGamut tg = sony2fuji::targetGamutFromExportColorSpace(cs);
        const auto lumaC = sony2fuji::targetGamutLumaCoeffs(tg);
        sony2fuji::ImageData cpuWorking = input;
        for (sony2fuji::RGB& pixel : cpuWorking.pixels) {
            pixel = sony2fuji::neutralDisplayFromLinearSrgb(pixel, true, tg);
            const float pr = sony2fuji::decodeSrgbWorkingTrc(pixel.r);
            const float pg = sony2fuji::decodeSrgbWorkingTrc(pixel.g);
            const float pb = sony2fuji::decodeSrgbWorkingTrc(pixel.b);
            const float Y = pg + lumaC[0] * (pr - pg) + lumaC[2] * (pb - pg);
            const float u = sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, Y));
            const float uPrime = static_cast<float>(lumCurve.evaluate(u));
            const float Yp = sony2fuji::decodeSrgbWorkingTrc(uPrime);
            const float Y0 = sony2fuji::decodeSrgbWorkingTrc(static_cast<float>(lumCurve.evaluate(0.0)));
            if (Yp <= 0.0f) {
                pixel = {0.0f, 0.0f, 0.0f};
            } else if (Yp >= 1.0f) {
                pixel = {1.0f, 1.0f, 1.0f};
            } else if (Y <= 1e-7f) {
                pixel = {uPrime, uPrime, uPrime};
            } else {
                const float s = std::max(0.0f, Yp - Y0) / Y;
                const float dr = (pr - Y) * s, dg = (pg - Y) * s, db = (pb - Y) * s;
                float t = 1.0f;
                for (float d : {dr, dg, db}) {
                    if (d > 0.0f) t = std::min(t, (1.0f - Yp) / d);
                    else if (d < 0.0f) t = std::min(t, -Yp / d);
                }
                pixel = {
                    sony2fuji::encodeSrgbWorkingTrc(std::clamp(Yp + dr * t, 0.0f, 1.0f)),
                    sony2fuji::encodeSrgbWorkingTrc(std::clamp(Yp + dg * t, 0.0f, 1.0f)),
                    sony2fuji::encodeSrgbWorkingTrc(std::clamp(Yp + db * t, 0.0f, 1.0f))};
            }
            pixel = {sony2fuji::basicContrastV3(pixel.r, rp.contrast - 1.0f),
                     sony2fuji::basicContrastV3(pixel.g, rp.contrast - 1.0f),
                     sony2fuji::basicContrastV3(pixel.b, rp.contrast - 1.0f)};
            const float lum = pixel.r * lumaC[0] + pixel.g * lumaC[1] + pixel.b * lumaC[2];
            pixel = {lum + (pixel.r - lum) * rp.saturation,
                     lum + (pixel.g - lum) * rp.saturation,
                     lum + (pixel.b - lum) * rp.saturation};
        }
        {
            std::vector<float> yBuf(size_t(W) * H);
            for (size_t i = 0; i < cpuWorking.pixels.size(); ++i) {
                const auto& p = cpuWorking.pixels[i];
                yBuf[i] = lumaC[0] * p.r + lumaC[1] * p.g + lumaC[2] * p.b;
            }
            auto sampleY = [&](int x, int y) {
                const int cx = std::clamp(x, 0, int(W) - 1);
                const int cy = std::clamp(y, 0, int(H) - 1);
                return yBuf[size_t(cy) * W + size_t(cx)];
            };
            std::vector<float> blurH(size_t(W) * H);
            for (int y = 0; y < int(H); ++y) {
                for (int x = 0; x < int(W); ++x) {
                    blurH[size_t(y) * W + size_t(x)] =
                        (sampleY(x - 1, y) + 2.0f * sampleY(x, y) + sampleY(x + 1, y)) * 0.25f;
                }
            }
            for (int y = 0; y < int(H); ++y) {
                for (int x = 0; x < int(W); ++x) {
                    const size_t idx = size_t(y) * W + size_t(x);
                    const float b = (blurH[size_t(std::max(0, y - 1)) * W + size_t(x)] +
                                     2.0f * blurH[idx] +
                                     blurH[size_t(std::min(int(H) - 1, y + 1)) * W + size_t(x)]) * 0.25f;
                    const float detail = yBuf[idx] - b;
                    const float weight = std::clamp((std::abs(detail) - 0.008f) / 0.032f, 0.0f, 1.0f);
                    const float delta = std::clamp(detail * weight * 0.40f, -0.15f, 0.15f);
                    cpuWorking.pixels[idx].r += delta;
                    cpuWorking.pixels[idx].g += delta;
                    cpuWorking.pixels[idx].b += delta;
                }
            }
        }

        sony2fuji::ImageData gpuWorking;
        const uint64_t revBase = 400u + static_cast<uint64_t>(cs) * 2u;
        const bool okWork = renderer.render(input, sony2fuji::ColorSpace::sRGB, rp, W, H, revBase, gpuWorking);
        const float workDiff = okWork ? maxPixelDiff(gpuWorking, cpuWorking) : std::numeric_limits<float>::infinity();
        checkPass(okWork && workDiff <= 5e-4f,
                  std::string("GLES wide-gamut working parity [") + csName +
                  "] maxDiff=" + std::to_string(workDiff));

        sony2fuji::OwnedPixelBuffer gpuDirect{};
        sony2fuji::RenderParams rpDirect = rp;
        rpDirect.directOutBuffer = &gpuDirect;
        sony2fuji::ImageData unusedOut;
        const bool okDirect = renderer.render(input, sony2fuji::ColorSpace::sRGB, rpDirect, W, H, revBase + 1u, unusedOut);
        sony2fuji::ImageData cpuEncoded = cpuWorking;
        sony2fuji::applyTargetEncodeFromWorkingSrgb(cpuEncoded, cs);
        int maxDn = 0;
        if (okDirect && gpuDirect.data && gpuDirect.sizeBytes == size_t(W) * H * 3u) {
            const auto* gpuBytes = static_cast<const uint8_t*>(gpuDirect.data);
            for (uint32_t y = 0; y < H; ++y) {
                for (uint32_t x = 0; x < W; ++x) {
                    const size_t i = size_t(y) * W + x;
                    const sony2fuji::RGB& px = cpuEncoded.pixels[i];
                    const uint8_t cr = sony2fuji::quantizeFloatToUint8Dithered(px.r, x, y);
                    const uint8_t cg = sony2fuji::quantizeFloatToUint8Dithered(px.g, x, y);
                    const uint8_t cb = sony2fuji::quantizeFloatToUint8Dithered(px.b, x, y);
                    maxDn = std::max({maxDn,
                        std::abs(int(gpuBytes[i * 3 + 0]) - int(cr)),
                        std::abs(int(gpuBytes[i * 3 + 1]) - int(cg)),
                        std::abs(int(gpuBytes[i * 3 + 2]) - int(cb))});
                }
            }
        } else {
            maxDn = 255;
        }
        gpuDirect.reset();
        checkPass(okDirect && maxDn <= 2,
                  std::string("GLES wide-gamut direct TPDF parity [") + csName +
                  "] maxDn=" + std::to_string(maxDn));
    }

    {
        constexpr uint32_t CW = 256, CH = 128;
        sony2fuji::ImageData noisyWg(static_cast<int>(CW), static_cast<int>(CH));
        std::mt19937 rng(7319);
        std::normal_distribution<float> dist(0.f, 0.025f);
        for (uint32_t y = 0; y < CH; ++y) {
            for (uint32_t x = 0; x < CW; ++x) {
                const bool left = (x < CW / 2u);
                const sony2fuji::RGB base = left
                    ? sony2fuji::RGB(0.88f, -0.05f, -0.02f)
                    : sony2fuji::RGB(-0.05f, 0.80f, 0.14f);
                noisyWg.pixels[size_t(y) * CW + x] = {
                    base.r + dist(rng), base.g + dist(rng), base.b + dist(rng)};
            }
        }

        for (sony2fuji::ExportColorSpace cs : {
                 sony2fuji::ExportColorSpace::sRGB,
                 sony2fuji::ExportColorSpace::DisplayP3,
                 sony2fuji::ExportColorSpace::AdobeRGB,
                 sony2fuji::ExportColorSpace::ProPhotoRGB}) {
            const char* csName =
                cs == sony2fuji::ExportColorSpace::DisplayP3 ? "display_p3" :
                cs == sony2fuji::ExportColorSpace::AdobeRGB ? "adobe_rgb" :
                cs == sony2fuji::ExportColorSpace::ProPhotoRGB ? "prophoto_rgb" : "srgb";
            sony2fuji::RenderParams rp;
            rp.inputType = sony2fuji::RenderInputType::Raw;
            rp.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
            rp.chromaDenoise = 1;
            rp.exportColorSpace = cs;

            const sony2fuji::TargetGamut tg = sony2fuji::targetGamutFromExportColorSpace(cs);
            sony2fuji::ImageData cpuRef = noisyWg;
            for (sony2fuji::RGB& px : cpuRef.pixels) {
                px = sony2fuji::neutralDisplayFromLinearSrgb(px, true, tg);
            }
            sony2fuji::ChromaDenoiseDiagnostics diag{};
            const auto err = sony2fuji::applyChromaDenoiseWorking(
                cpuRef, 1, &diag, sony2fuji::GpuMode::Off, cs, true);
            checkPass(err == sony2fuji::ErrorCode::Success && diag.confidence > 0.f && diag.flatTiles >= 8 && diag.applied,
                      std::string("CPU chroma denoise wide-gamut applied [") + csName + "]");

            sony2fuji::ImageData gpuOut;
            const uint64_t rev = 600u + static_cast<uint64_t>(cs);
            const bool ok = renderer.render(noisyWg, sony2fuji::ColorSpace::sRGB, rp, CW, CH, rev, gpuOut);
            const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
            if (!ok || diff > 6e-3f) {
                int bx = -1, by = -1;
                float best = -1.f;
                for (uint32_t yy = 0; ok && yy < CH; ++yy) {
                    for (uint32_t xx = 0; xx < CW; ++xx) {
                        const auto& gp = gpuOut.pixels[size_t(yy) * CW + xx];
                        const auto& cp = cpuRef.pixels[size_t(yy) * CW + xx];
                        const float d = std::max({std::abs(gp.r - cp.r), std::abs(gp.g - cp.g), std::abs(gp.b - cp.b)});
                        if (d > best) { best = d; bx = int(xx); by = int(yy); }
                    }
                }
                if (bx >= 0) {
                    const auto& gp = gpuOut.pixels[size_t(by) * CW + size_t(bx)];
                    const auto& cp = cpuRef.pixels[size_t(by) * CW + size_t(bx)];
                    std::cout << "  diag[" << csName << "] at (" << bx << "," << by << ") gpu=("
                              << gp.r << "," << gp.g << "," << gp.b << ") cpu=("
                              << cp.r << "," << cp.g << "," << cp.b << ") flatTiles="
                              << diag.flatTiles << " conf=" << diag.confidence << "\n";
                }
            }
            checkPass(ok && diff <= 6e-3f,
                      std::string("GLES wide-gamut chromaDenoise=1 parity [") + csName +
                      "] maxDiff=" + std::to_string(diff));
        }

        {
            sony2fuji::RenderParams rp;
            rp.inputType = sony2fuji::RenderInputType::Raw;
            rp.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
            rp.basicV3 = true;
            rp.saturation = 1.75f;
            rp.chromaDenoise = 1;
            rp.exportColorSpace = sony2fuji::ExportColorSpace::sRGB;

            sony2fuji::ImageData cpuRef = noisyWg;
            for (sony2fuji::RGB& px : cpuRef.pixels) {
                px = {
                    std::clamp(sony2fuji::neutralDisplay(px.r), 0.f, 1.f),
                    std::clamp(sony2fuji::neutralDisplay(px.g), 0.f, 1.f),
                    std::clamp(sony2fuji::neutralDisplay(px.b), 0.f, 1.f)};
                const float lum = 0.2126f * px.r + 0.7152f * px.g + 0.0722f * px.b;
                px = {
                    lum + (px.r - lum) * rp.saturation,
                    lum + (px.g - lum) * rp.saturation,
                    lum + (px.b - lum) * rp.saturation};
            }
            const auto err = sony2fuji::applyChromaDenoiseWorking(
                cpuRef, 1, nullptr, sony2fuji::GpuMode::Off, sony2fuji::ExportColorSpace::sRGB, false);
            checkPass(err == sony2fuji::ErrorCode::Success, "CPU BasicV3 sRGB chroma denoise reference succeeds");

            sony2fuji::ImageData gpuOut;
            const bool ok = renderer.render(noisyWg, sony2fuji::ColorSpace::sRGB, rp, CW, CH, 650u, gpuOut);
            float minCh = 1e9f, maxCh = -1e9f;
            for (const sony2fuji::RGB& px : gpuOut.pixels) {
                minCh = std::min({minCh, px.r, px.g, px.b});
                maxCh = std::max({maxCh, px.r, px.g, px.b});
            }
            const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
            checkPass(ok && minCh >= -1e-6f && maxCh <= 1.f + 1e-6f && diff <= 1e-2f,
                      "GLES BasicV3 sRGB sat=1.75 chromaDenoise=1 [0,1]-clamp parity min=" +
                      std::to_string(minCh) + " max=" + std::to_string(maxCh) +
                      " maxDiff=" + std::to_string(diff));
        }
    }

    for (sony2fuji::ExportColorSpace cs : {
             sony2fuji::ExportColorSpace::DisplayP3,
             sony2fuji::ExportColorSpace::ProPhotoRGB}) {
        const char* csName = cs == sony2fuji::ExportColorSpace::DisplayP3 ? "display_p3" : "prophoto_rgb";
        sony2fuji::RenderParams rp;
        rp.inputType = sony2fuji::RenderInputType::Raw;
        rp.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
        rp.basicV3 = true;
        rp.atmosphere.dehaze = 0.65f;
        rp.contrast = 1.08f;
        rp.saturation = 1.15f;
        rp.exportColorSpace = cs;

        const sony2fuji::TargetGamut tg = sony2fuji::targetGamutFromExportColorSpace(cs);
        const auto lumaC = sony2fuji::targetGamutLumaCoeffs(tg);
        sony2fuji::ImageData cpuRef = input;
        for (sony2fuji::RGB& px : cpuRef.pixels) {
            px = sony2fuji::neutralDisplayFromLinearSrgb(px, true, tg);
        }
        sony2fuji::applyDehaze(cpuRef, rp.atmosphere.dehaze, nullptr, int(W), int(H), rp.processingVersion);
        for (sony2fuji::RGB& px : cpuRef.pixels) {
            px = {
                sony2fuji::basicContrastV3(px.r, rp.contrast - 1.f),
                sony2fuji::basicContrastV3(px.g, rp.contrast - 1.f),
                sony2fuji::basicContrastV3(px.b, rp.contrast - 1.f)};
            const float lum = px.r * lumaC[0] + px.g * lumaC[1] + px.b * lumaC[2];
            px = {
                lum + (px.r - lum) * rp.saturation,
                lum + (px.g - lum) * rp.saturation,
                lum + (px.b - lum) * rp.saturation};
        }

        sony2fuji::ImageData gpuOut;
        const uint64_t rev = 700u + static_cast<uint64_t>(cs);
        const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, rp, W, H, rev, gpuOut);
        const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
        checkPass(ok && diff <= 1e-3f,
                  std::string("GLES wide-gamut Dehaze parity [") + csName +
                  "] maxDiff=" + std::to_string(diff));
    }

    {
        struct AnalogCleanup {
            ~AnalogCleanup() { sony2fuji_unregister_analog_extension(); }
        } cleanup;
        auto diffCpu = [](void*, const rawlab_analog_linear_view_v1*, const rawlab_analog_diffusion_exec_v1*) -> int32_t {
            return RAWLAB_ANALOG_OK;
        };
        auto filmCpu = [](void*, const rawlab_analog_linear_view_v1* inView,
                          const rawlab_analog_linear_view_v1* outView,
                          const rawlab_analog_film_exec_v1*) -> int32_t {
            const size_t n = static_cast<size_t>(inView->width) * static_cast<size_t>(inView->height);
            for (size_t i = 0; i < n; ++i) {
                outView->rgb[i * 3 + 0] = std::clamp(inView->rgb[i * 3 + 0] * 1.12f, 0.f, 1.f);
                outView->rgb[i * 3 + 1] = std::clamp(inView->rgb[i * 3 + 1] * 0.92f + 0.04f, 0.f, 1.f);
                outView->rgb[i * 3 + 2] = std::clamp(inView->rgb[i * 3 + 2] * 0.85f, 0.f, 1.f);
            }
            return RAWLAB_ANALOG_OK;
        };
        auto diffGles = [](void*, const rawlab_analog_gles_view_v1*, const rawlab_analog_diffusion_exec_v1*) -> int32_t {
            return RAWLAB_ANALOG_OK;
        };
        auto filmGles = [](void*, const rawlab_analog_gles_view_v1* view,
                           const rawlab_analog_film_exec_v1*) -> int32_t {
            auto& textures = rawlabtest::detail::state().textures;
            auto itIn = textures.find(view->linear_in_tex);
            auto itOut = textures.find(view->output_tex);
            if (itIn == textures.end() || itOut == textures.end()) return RAWLAB_ANALOG_PROCESSING_ERROR;
            const size_t n = static_cast<size_t>(view->width) * static_cast<size_t>(view->height);
            if (itIn->second.data.size() < n * 4u || itOut->second.data.size() < n * 4u) return RAWLAB_ANALOG_PROCESSING_ERROR;
            for (size_t i = 0; i < n; ++i) {
                itOut->second.data[i * 4 + 0] = std::clamp(itIn->second.data[i * 4 + 0] * 1.12f, 0.f, 1.f);
                itOut->second.data[i * 4 + 1] = std::clamp(itIn->second.data[i * 4 + 1] * 0.92f + 0.04f, 0.f, 1.f);
                itOut->second.data[i * 4 + 2] = std::clamp(itIn->second.data[i * 4 + 2] * 0.85f, 0.f, 1.f);
                itOut->second.data[i * 4 + 3] = 1.f;
            }
            return RAWLAB_ANALOG_OK;
        };
        auto zeroHalo = [](void*, const rawlab_analog_halo_query_v1*, int32_t* outHalo) -> int32_t {
            *outHalo = 0;
            return RAWLAB_ANALOG_OK;
        };
        auto noopRelease = [](void*, uint32_t, void*) {};

        rawlab_analog_v1 provider{};
        provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        provider.struct_size = sizeof(provider);
        provider.capabilities = RAWLAB_ANALOG_CAP_CPU | RAWLAB_ANALOG_CAP_GLES;
        provider.run_diffusion_cpu = +diffCpu;
        provider.run_film_cpu = +filmCpu;
        provider.run_diffusion_gles = +diffGles;
        provider.run_film_gles = +filmGles;
        provider.query_roi_halo_px = +zeroHalo;
        provider.release_gpu_device = +noopRelease;
        checkPass(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK,
                  "Register GLES analog test provider for evalPhase == 6 test");

        for (sony2fuji::ExportColorSpace cs : {
                 sony2fuji::ExportColorSpace::DisplayP3,
                 sony2fuji::ExportColorSpace::ProPhotoRGB}) {
            const char* csName = cs == sony2fuji::ExportColorSpace::DisplayP3 ? "display_p3" : "prophoto_rgb";
            sony2fuji::RenderParams rp;
            rp.inputType = sony2fuji::RenderInputType::Raw;
            rp.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
            rp.basicV3 = true;
            rp.exposureEV = 0.6f;
            rp.calibration = {-25.f, 15.f, 0.f, 0.f, 0.f, 0.f, 20.f};
            rp.analog.filmPresent = true;
            rp.analog.filmEnabled = true;
            rp.analog.filmJson = R"({"enabled":true,"stock":"TestGlesEvalPhase6"})";
            rp.atmosphere.dehaze = 0.65f;
            rp.contrast = 1.08f;
            rp.saturation = 1.15f;
            rp.exportColorSpace = cs;

            const sony2fuji::TargetGamut tg = sony2fuji::targetGamutFromExportColorSpace(cs);
            const auto lumaC = sony2fuji::targetGamutLumaCoeffs(tg);
            const auto prepCal = sony2fuji::prepareCameraCalibration(rp.calibration);
            const float expScale = std::exp2(rp.exposureEV);
            const auto& toTgt = sony2fuji::srgbToTargetMatrix(tg);

            sony2fuji::ImageData cpuRef = input;
            for (sony2fuji::RGB& px : cpuRef.pixels) {
                px = sony2fuji::applyCameraCalibrationPixel(
                    {px.r * expScale, px.g * expScale, px.b * expScale}, prepCal);
                px = {
                    std::clamp(px.r * 1.12f, 0.f, 1.f),
                    std::clamp(px.g * 0.92f + 0.04f, 0.f, 1.f),
                    std::clamp(px.b * 0.85f, 0.f, 1.f)};
                const sony2fuji::RGB lin(
                    sony2fuji::decodeSrgbWorkingTrc(px.r),
                    sony2fuji::decodeSrgbWorkingTrc(px.g),
                    sony2fuji::decodeSrgbWorkingTrc(px.b));
                const sony2fuji::RGB mapped = sony2fuji::preEncodeGamutMap(
                    sony2fuji::applyGamutMat3(lin, toTgt), tg);
                px = {
                    sony2fuji::encodeSrgbWorkingTrc(mapped.r),
                    sony2fuji::encodeSrgbWorkingTrc(mapped.g),
                    sony2fuji::encodeSrgbWorkingTrc(mapped.b)};
            }
            sony2fuji::applyDehaze(cpuRef, rp.atmosphere.dehaze, nullptr, int(W), int(H), rp.processingVersion);
            for (sony2fuji::RGB& px : cpuRef.pixels) {
                px = {
                    sony2fuji::basicContrastV3(px.r, rp.contrast - 1.f),
                    sony2fuji::basicContrastV3(px.g, rp.contrast - 1.f),
                    sony2fuji::basicContrastV3(px.b, rp.contrast - 1.f)};
                const float lum = px.r * lumaC[0] + px.g * lumaC[1] + px.b * lumaC[2];
                px = {
                    lum + (px.r - lum) * rp.saturation,
                    lum + (px.g - lum) * rp.saturation,
                    lum + (px.b - lum) * rp.saturation};
            }

            sony2fuji::ImageData gpuOut;
            const uint64_t rev = 800u + static_cast<uint64_t>(cs);
            const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, rp, W, H, rev, gpuOut);
            const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
            checkPass(ok && diff <= 1e-4f,
                      std::string("GLES Analog Film + Exposure + Calibration + Dehaze evalPhase=6 parity [") +
                      csName + "] maxDiff=" + std::to_string(diff));
        }
    }
}

void testConsolidatedEvaluateAndWideGamutLutResizeParity() {
    constexpr uint32_t srcW = 24, srcH = 16;
    constexpr uint32_t dstW = 13, dstH = 9;
    sony2fuji::ImageData input(static_cast<int>(srcW), static_cast<int>(srcH));
    const std::array<sony2fuji::RGB, 6> samples = {{
        {0.95f, -0.04f, -0.02f},
        {-0.06f, 0.85f, 0.12f},
        {-0.05f, 0.45f, 0.92f},
        {0.85f, -0.03f, 0.72f},
        {0.35f, 0.20f, 0.14f},
        {0.25f, 0.25f, 0.25f},
    }};
    for (uint32_t y = 0; y < srcH; ++y) {
        for (uint32_t x = 0; x < srcW; ++x) {
            const float grad = 0.75f + 0.50f * (static_cast<float>(x) / static_cast<float>(srcW - 1u));
            const auto& base = samples[(y * 3u + x) % samples.size()];
            input.pixels[size_t(y) * srcW + x] = {base.r * grad, base.g * grad, base.b * grad};
        }
    }

    const auto srgbToSrgbLut = buildSyntheticLut("sRGB to sRGB", "ITU-R BT.709 to ITU-R BT.709", 5, true, false);
    const auto flog2ToFlog2Lut = buildSyntheticLut("F-Log2 to F-Log2", "F-Gamut to ITU-R BT.709", 5, true, false);
    const auto dcp = buildSyntheticDcpLook();
    checkPass(srgbToSrgbLut != nullptr && srgbToSrgbLut->inputTransfer() == sony2fuji::LUTTransfer::SRGB &&
              srgbToSrgbLut->outputTransfer() == sony2fuji::LUTTransfer::Display &&
              flog2ToFlog2Lut != nullptr && flog2ToFlog2Lut->inputTransfer() == sony2fuji::LUTTransfer::FLog2 &&
              flog2ToFlog2Lut->outputTransfer() == sony2fuji::LUTTransfer::FLog2 && dcp != nullptr,
              "Consolidated GLES parity test LUT & DCP fixtures built");
    if (!srgbToSrgbLut || !flog2ToFlog2Lut || !dcp) return;

    sony2fuji::GlesPhotoRenderer renderer;
    const auto bilinearResizeCpu = [](const sony2fuji::ImageData& src, uint32_t outW, uint32_t outH) {
        sony2fuji::ImageData dst(static_cast<int>(outW), static_cast<int>(outH));
        const float sx = outW == 1u ? 0.0f : static_cast<float>(src.width - 1) / static_cast<float>(outW - 1u);
        const float sy = outH == 1u ? 0.0f : static_cast<float>(src.height - 1) / static_cast<float>(outH - 1u);
        for (uint32_t y = 0; y < outH; ++y) {
            const float py = std::min(static_cast<float>(y) * sy, static_cast<float>(src.height - 1));
            const uint32_t y0 = static_cast<uint32_t>(std::floor(py));
            const uint32_t y1 = std::min(y0 + 1u, static_cast<uint32_t>(src.height - 1));
            const float ty = py - static_cast<float>(y0);
            for (uint32_t x = 0; x < outW; ++x) {
                const float px = std::min(static_cast<float>(x) * sx, static_cast<float>(src.width - 1));
                const uint32_t x0 = static_cast<uint32_t>(std::floor(px));
                const uint32_t x1 = std::min(x0 + 1u, static_cast<uint32_t>(src.width - 1));
                const float tx = px - static_cast<float>(x0);
                const auto& a = src.pixels[size_t(y0) * src.width + x0];
                const auto& b = src.pixels[size_t(y0) * src.width + x1];
                const auto& c = src.pixels[size_t(y1) * src.width + x0];
                const auto& d = src.pixels[size_t(y1) * src.width + x1];
                auto mixRgb = [](const sony2fuji::RGB& u, const sony2fuji::RGB& v, float t) {
                    return sony2fuji::RGB(u.r + (v.r - u.r) * t, u.g + (v.g - u.g) * t, u.b + (v.b - u.b) * t);
                };
                dst.pixels[size_t(y) * outW + x] = mixRgb(mixRgb(a, b, tx), mixRgb(c, d, tx), ty);
            }
        }
        return dst;
    };
    const auto buildLutTable = [](const sony2fuji::LUT3D& lut) {
        const int sz = lut.getSize();
        std::vector<sony2fuji::RGB> table;
        table.reserve(size_t(sz) * sz * sz);
        for (int b = 0; b < sz; ++b) {
            for (int g = 0; g < sz; ++g) {
                for (int r = 0; r < sz; ++r) {
                    table.push_back(lut.getValue(r, g, b));
                }
            }
        }
        return table;
    };
    const auto srgbLutTable = buildLutTable(*srgbToSrgbLut);
    const auto flog2LutTable = buildLutTable(*flog2ToFlog2Lut);
    const auto evalPixelCpu = [&](const sony2fuji::RGB& linear, const sony2fuji::RenderParams& rp,
                                  const std::vector<sony2fuji::RGB>* lutTable) -> sony2fuji::RGB {
        const sony2fuji::TargetGamut tg = sony2fuji::targetGamutFromExportColorSpace(rp.exportColorSpace);
        const bool compress = sony2fuji::usesSceneGamutCompression(rp.processingVersion);
        const sony2fuji::RGB base = sony2fuji::neutralDisplayFromLinearSrgb(linear, compress, tg);
        if (rp.dcp) {
            const sony2fuji::RGB film = rp.dcp->apply(linear, tg);
            return {
                base.r + (film.r - base.r) * rp.lutStrength,
                base.g + (film.g - base.g) * rp.lutStrength,
                base.b + (film.b - base.b) * rp.lutStrength,
            };
        }
        if (!rp.lut || !lutTable || rp.lutStrength <= 0.0f) return base;
        sony2fuji::RGB lutInput = base;
        if (rp.lut->inputTransfer() == sony2fuji::LUTTransfer::SRGB) {
            if (tg != sony2fuji::TargetGamut::sRGB) {
                lutInput = sony2fuji::neutralDisplayFromLinearSrgb(linear, compress, sony2fuji::TargetGamut::sRGB);
            }
        } else {
            const auto toFG = sony2fuji::photoLUTInputMatrix(rp.lut->inputTransfer());
            const sony2fuji::RGB fg(
                toFG[0][0] * linear.r + toFG[0][1] * linear.g + toFG[0][2] * linear.b,
                toFG[1][0] * linear.r + toFG[1][1] * linear.g + toFG[1][2] * linear.b,
                toFG[2][0] * linear.r + toFG[2][1] * linear.g + toFG[2][2] * linear.b);
            lutInput = {
                sony2fuji::encodePhotoLog(fg.r, rp.lut->inputTransfer()),
                sony2fuji::encodePhotoLog(fg.g, rp.lut->inputTransfer()),
                sony2fuji::encodePhotoLog(fg.b, rp.lut->inputTransfer()),
            };
        }
        const auto dMin = rp.lut->domainMin();
        const auto dMax = rp.lut->domainMax();
        const float nr = std::clamp((lutInput.r - dMin.r) / (dMax.r - dMin.r), 0.0f, 1.0f);
        const float ng = std::clamp((lutInput.g - dMin.g) / (dMax.g - dMin.g), 0.0f, 1.0f);
        const float nb = std::clamp((lutInput.b - dMin.b) / (dMax.b - dMin.b), 0.0f, 1.0f);
        sony2fuji::RGB look = sony2fuji::detail::interpolateLUT(lutTable->data(), rp.lut->getSize(), nr, ng, nb);
        if (rp.lut->outputTransfer() != sony2fuji::LUTTransfer::Display) {
            const sony2fuji::RGB decoded(
                sony2fuji::decodePhotoLog(look.r, rp.lut->outputTransfer()),
                sony2fuji::decodePhotoLog(look.g, rp.lut->outputTransfer()),
                sony2fuji::decodePhotoLog(look.b, rp.lut->outputTransfer()));
            look = sony2fuji::neutralDisplayFromLinearSrgb(decoded, compress, tg);
        } else if (tg != sony2fuji::TargetGamut::sRGB) {
            const sony2fuji::RGB lin(
                sony2fuji::decodeSrgbWorkingTrc(look.r),
                sony2fuji::decodeSrgbWorkingTrc(look.g),
                sony2fuji::decodeSrgbWorkingTrc(look.b));
            const sony2fuji::RGB mapped = sony2fuji::preEncodeGamutMap(
                sony2fuji::applyGamutMat3(lin, sony2fuji::srgbToTargetMatrix(tg)), tg);
            look = {
                sony2fuji::encodeSrgbWorkingTrc(mapped.r),
                sony2fuji::encodeSrgbWorkingTrc(mapped.g),
                sony2fuji::encodeSrgbWorkingTrc(mapped.b),
            };
        }
        return {
            base.r + (look.r - base.r) * rp.lutStrength,
            base.g + (look.g - base.g) * rp.lutStrength,
            base.b + (look.b - base.b) * rp.lutStrength,
        };
    };

    uint64_t rev = 900u;
    struct LutCase {
        const char* label;
        std::shared_ptr<sony2fuji::LUT3D> lut;
        const std::vector<sony2fuji::RGB>* table;
    };
    const std::array<LutCase, 2> lutCases = {{
        {"sRGB->sRGB", srgbToSrgbLut, &srgbLutTable},
        {"FLog2->FLog2", flog2ToFlog2Lut, &flog2LutTable},
    }};
    for (const auto& lc : lutCases) {
        for (sony2fuji::ExportColorSpace cs : {
                 sony2fuji::ExportColorSpace::DisplayP3,
                 sony2fuji::ExportColorSpace::ProPhotoRGB}) {
            const char* csName = cs == sony2fuji::ExportColorSpace::DisplayP3 ? "display_p3" : "prophoto_rgb";
            for (bool isPreview : {false, true}) {
                sony2fuji::RenderParams rp;
                rp.inputType = sony2fuji::RenderInputType::Raw;
                rp.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
                rp.exportColorSpace = cs;
                rp.lut = lc.lut;
                rp.lutStrength = 0.72f;
                rp.intent = isPreview ? sony2fuji::RenderIntent::Preview : sony2fuji::RenderIntent::Final;

                sony2fuji::ImageData cpuRef(static_cast<int>(dstW), static_cast<int>(dstH));
                if (isPreview) {
                    const sony2fuji::ImageData resized = bilinearResizeCpu(input, dstW, dstH);
                    for (size_t i = 0; i < resized.pixels.size(); ++i) {
                        cpuRef.pixels[i] = evalPixelCpu(resized.pixels[i], rp, lc.table);
                    }
                } else {
                    sony2fuji::ImageData evaluated(static_cast<int>(srcW), static_cast<int>(srcH));
                    for (size_t i = 0; i < input.pixels.size(); ++i) {
                        evaluated.pixels[i] = evalPixelCpu(input.pixels[i], rp, lc.table);
                    }
                    cpuRef = bilinearResizeCpu(evaluated, dstW, dstH);
                }

                sony2fuji::ImageData gpuOut;
                const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, rp, dstW, dstH, ++rev, gpuOut);
                const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
                checkPass(ok && diff <= 5e-4f,
                          std::string("GLES consolidated ") + lc.label + " LUT " + (isPreview ? "PREVIEW" : "FINAL") +
                          " resized parity [" + csName + "] maxDiff=" + std::to_string(diff));
            }
        }
    }

    for (bool isPreview : {false, true}) {
        sony2fuji::RenderParams rp;
        rp.inputType = sony2fuji::RenderInputType::Raw;
        rp.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
        rp.exportColorSpace = sony2fuji::ExportColorSpace::DisplayP3;
        rp.dcp = dcp;
        rp.lutStrength = 0.85f;
        rp.intent = isPreview ? sony2fuji::RenderIntent::Preview : sony2fuji::RenderIntent::Final;

        sony2fuji::ImageData cpuRef(static_cast<int>(dstW), static_cast<int>(dstH));
        if (isPreview) {
            const sony2fuji::ImageData resized = bilinearResizeCpu(input, dstW, dstH);
            for (size_t i = 0; i < resized.pixels.size(); ++i) {
                cpuRef.pixels[i] = evalPixelCpu(resized.pixels[i], rp, nullptr);
            }
        } else {
            sony2fuji::ImageData evaluated(static_cast<int>(srcW), static_cast<int>(srcH));
            for (size_t i = 0; i < input.pixels.size(); ++i) {
                evaluated.pixels[i] = evalPixelCpu(input.pixels[i], rp, nullptr);
            }
            cpuRef = bilinearResizeCpu(evaluated, dstW, dstH);
        }

        sony2fuji::ImageData gpuOut;
        const bool ok = renderer.render(input, sony2fuji::ColorSpace::sRGB, rp, dstW, dstH, ++rev, gpuOut);
        const float diff = ok ? maxPixelDiff(gpuOut, cpuRef) : std::numeric_limits<float>::infinity();
        checkPass(ok && diff <= 5e-4f,
                  std::string("GLES consolidated DCP ") + (isPreview ? "PREVIEW" : "FINAL") +
                  " resized parity [display_p3] maxDiff=" + std::to_string(diff));
    }
}

void testPreLookBandedT2GlesParity() {
    constexpr int W = 64;
    constexpr int H = 128;
    constexpr size_t kTightBlock = 64u * 1024u;
    sony2fuji::ImageData input(W, H);
    for (int y = 0; y < H; ++y) {
        const float v = (y + 0.5f) / float(H);
        for (int x = 0; x < W; ++x) {
            const float u = (x + 0.5f) / float(W);
            const float checker = (((x / 4) + (y / 4)) & 1) ? 0.05f : -0.05f;
            float r = std::clamp(0.14f + 0.45f * u + checker, 0.02f, 0.88f);
            float g = std::clamp(0.16f + 0.35f * v - checker, 0.02f, 0.88f);
            float b = std::clamp(0.12f + 0.40f * (1.0f - u), 0.02f, 0.88f);
            if (u > 0.40f && u < 0.60f && v > 0.78f && v < 0.90f) { r = 0.90f; g = 0.08f; b = 0.08f; }
            if (u > 0.38f && u < 0.62f && v > 0.05f && v < 0.18f) { r = 0.10f; g = 0.72f; b = 0.25f; }
            input.at(x, y) = {r, g, b};
        }
    }

    sony2fuji::LocalMaskStackOptions masks;
    {
        sony2fuji::LocalMaskLayer l0;
        l0.id = "nonspatial";
        sony2fuji::MaskComponent lin;
        lin.id = "lin";
        lin.kind = sony2fuji::MaskComponentKind::LinearGradient;
        lin.linear = {{0.1f, 0.0f}, {0.9f, 1.0f}, 80.0f};
        l0.components = {lin};
        l0.adjustments.exposureEv = 0.35f;
        l0.adjustments.contrast = 0.2f;
        l0.adjustments.saturation = 0.15f;
        masks.layers.push_back(l0);

        sony2fuji::LocalMaskLayer l1;
        l1.id = "spatial";
        sony2fuji::MaskComponent br;
        br.id = "br";
        br.kind = sony2fuji::MaskComponentKind::Brush;
        sony2fuji::BrushStroke st;
        st.radius = 0.25f;
        st.feather = 45.0f;
        st.autoMask = true;
        st.points = {{0.5f, 0.40f}, {0.55f, 0.60f}};
        br.brush.strokes.push_back(st);
        l1.components = {br};
        l1.adjustments.dehaze = 0.25f;
        l1.adjustments.denoise = 0.3f;
        l1.adjustments.clarity = 0.35f;
        l1.adjustments.texture = 0.3f;
        l1.adjustments.sharpening = 0.35f;
        masks.layers.push_back(l1);
    }

    sony2fuji::SpotHealOptions sh;
    {
        sony2fuji::SpotHealItem i0;
        i0.id = "far-heal";
        i0.mode = sony2fuji::SpotHealMode::Heal;
        i0.shape = sony2fuji::SpotHealShape::Circle;
        i0.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        i0.radius = 0.05f;
        i0.feather = 45.0f;
        i0.opacity = 100.0f;
        i0.target = {0.50f, 0.85f};
        i0.source = {0.50f, 0.10f};
        sh.items.push_back(i0);

        sony2fuji::SpotHealItem i1;
        i1.id = "overlap-clone";
        i1.mode = sony2fuji::SpotHealMode::Clone;
        i1.shape = sony2fuji::SpotHealShape::Stroke;
        i1.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        i1.radius = 0.04f;
        i1.feather = 35.0f;
        i1.opacity = 90.0f;
        i1.target = {0.53f, 0.84f};
        i1.source = {0.50f, 0.10f};
        i1.points = {{0.49f, 0.84f}, {0.55f, 0.86f}};
        sh.items.push_back(i1);
    }

    sony2fuji::RenderParams base{};
    base.intent = sony2fuji::RenderIntent::Final;
    base.displayInput = true;
    base.processingVersion = sony2fuji::ProcessingVersion::C5V2;

    sony2fuji::RenderParams maskParams = base;
    maskParams.localMasks = masks;

    sony2fuji::RenderParams healParams = base;
    healParams.spotHeal = sh;

    sony2fuji::RenderParams bothParams = base;
    bothParams.localMasks = masks;
    bothParams.spotHeal = sh;
    bothParams.basicV3 = true;
    bothParams.basicTone = {-0.30f, 0.35f};
    bothParams.computeBasicToneFieldOnGpu = true;
    bothParams.basicToneGpuAfterCalibration = true;
    bothParams.calibration.redHue = 10.0f;
    bothParams.calibration.blueSaturation = 15.0f;

    sony2fuji::RenderParams roiParams = maskParams;
    roiParams.roiMap = sony2fuji::SubRectMap{128, 256, 32.0, 64.0, double(W), double(H)};
    const sony2fuji::LocalMaskPreparedAnchors roiAnchors =
        sony2fuji::prepareLocalMaskAnchors(input, roiParams.localMasks, &roiParams.roiMap);
    roiParams.precomputedLocalMaskAnchors = &roiAnchors;

    struct Case { const char* name; const sony2fuji::RenderParams* params; };
    const Case cases[] = {
        {"local masks", &maskParams},
        {"spot heal", &healParams},
        {"spot+masks+calib+btV3", &bothParams},
        {"ROI local masks", &roiParams},
    };
    auto compareDn = [](const sony2fuji::ImageData& a, const sony2fuji::ImageData& b, int& maxDn, double& meanDn) {
        auto toU8 = [](float v) -> int {
            return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
        };
        maxDn = 0;
        uint64_t sum = 0;
        for (size_t i = 0; i < a.pixels.size(); ++i) {
            const int dr = std::abs(toU8(a.pixels[i].r) - toU8(b.pixels[i].r));
            const int dg = std::abs(toU8(a.pixels[i].g) - toU8(b.pixels[i].g));
            const int db = std::abs(toU8(a.pixels[i].b) - toU8(b.pixels[i].b));
            maxDn = std::max({maxDn, dr, dg, db});
            sum += static_cast<uint64_t>(dr + dg + db);
        }
        meanDn = a.pixels.empty() ? 0.0 : double(sum) / double(a.pixels.size() * 3u);
    };

    std::vector<sony2fuji::ImageData> t0(std::size(cases));
    rawlabtest::resetGlesVmState();
    {
        sony2fuji::GlesPhotoRenderer rT0;
        for (size_t i = 0; i < std::size(cases); ++i) {
            const auto out = rT0.renderWithOutcome(input, sony2fuji::ColorSpace::sRGB, *cases[i].params, W, H, 0, t0[i]);
            checkPass(out.succeeded() && rT0.lastRenderResident(),
                      std::string("G4 GLES T0 ") + cases[i].name + " resident reference");
        }
    }

    const auto savedCfg = rawlabtest::glesVmConfig();
    rawlabtest::glesVmConfig().maxSsboBytes = kTightBlock;
    {
        sony2fuji::GlesPhotoRenderer rT2;
        for (size_t i = 0; i < std::size(cases); ++i) {
            rawlabtest::glesVmStats().resetCounters();
            sony2fuji::ImageData t2;
            const auto out = rT2.renderWithOutcome(input, sony2fuji::ColorSpace::sRGB, *cases[i].params, W, H, 0, t2);
            const size_t maxBuf = rawlabtest::glesVmStats().maxBufferDataBytes;
            int maxDn = 999;
            double meanDn = 999.0;
            if (out.succeeded() && t2.pixels.size() == t0[i].pixels.size()) {
                compareDn(t2, t0[i], maxDn, meanDn);
            }
            checkPass(out.succeeded() && !rT2.lastRenderResident() && maxBuf > 0u && maxBuf <= kTightBlock &&
                      maxDn <= 2 && meanDn <= 0.35,
                      std::string("G4 GLES T2 ") + cases[i].name +
                      " maxDn=" + std::to_string(maxDn) + " meanDn=" + std::to_string(meanDn) +
                      " maxBuf=" + std::to_string(maxBuf));
        }

        sony2fuji::ImageData smallIn = makeColorfulTestImage(24, 24);
        sony2fuji::ImageData smallOut;
        const auto t0Reuse = rT2.renderWithOutcome(smallIn, sony2fuji::ColorSpace::sRGB, maskParams, 24, 24, 0, smallOut);
        checkPass(t0Reuse.succeeded() && rT2.lastRenderResident(), "G4 GLES T2->T0 reuse");

        int polls = 0;
        sony2fuji::ImageData cancelled;
        bool caught = false;
        try {
            sony2fuji::ProcessingCancellationScope scope({
                [](void* ctx) -> int32_t { return (++(*static_cast<int*>(ctx)) >= 6) ? 1 : 0; },
                &polls
            });
            (void)rT2.renderWithOutcome(input, sony2fuji::ColorSpace::sRGB, maskParams, W, H, 0, cancelled);
        } catch (const sony2fuji::ProcessingCancelled&) {
            caught = true;
        }
        checkPass(caught && cancelled.pixels.empty(), "G4 GLES T2 mid-band cancel throws without output");
        sony2fuji::ImageData recovered;
        const auto recOut = rT2.renderWithOutcome(input, sony2fuji::ColorSpace::sRGB, healParams, W, H, 0, recovered);
        int recMaxDn = 999;
        double recMeanDn = 999.0;
        if (recOut.succeeded() && recovered.pixels.size() == t0[1].pixels.size()) {
            compareDn(recovered, t0[1], recMaxDn, recMeanDn);
        }
        checkPass(recOut.succeeded() && !rT2.lastRenderResident() && recMaxDn <= 2 && recMeanDn <= 0.35,
                  "G4 GLES T2 post-cancel recovery maxDn=" + std::to_string(recMaxDn));
    }
    rawlabtest::glesVmConfig() = savedCfg;
}

// 整幅纯色：亮的颜色曾落在直方图分格边上，近黑时大量像素取值相同，两种情况都容易找错空气光。
void testBasicV5FlatDehazeGlesParity() {
    constexpr int W = 32, H = 24;
    constexpr float kAmount = 0.8f;
    struct Case { const char* name; sony2fuji::RGB color; bool stars; };
    const Case cases[] = {
        {"light blue 143/183/201", {143.0f / 255.0f, 183.0f / 255.0f, 201.0f / 255.0f}, false},
        {"gray 42276", {42276.0f / 65535.0f, 42276.0f / 65535.0f, 42276.0f / 65535.0f}, false},
        {"gray 44389", {44389.0f / 65535.0f, 44389.0f / 65535.0f, 44389.0f / 65535.0f}, false},
        {"near black 1 with stars", {1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f}, true},
        {"near black 2 with stars", {2.0f / 255.0f, 2.0f / 255.0f, 2.0f / 255.0f}, true},
        {"near black 3 with stars", {3.0f / 255.0f, 3.0f / 255.0f, 3.0f / 255.0f}, true},
    };
    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::RenderParams params{};
    params.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
    params.basicV3 = true;
    params.displayInput = true;
    params.atmosphere.dehaze = kAmount;
    params.intent = sony2fuji::RenderIntent::Preview;
    for (const auto& item : cases) {
        sony2fuji::ImageData encoded(W, H), linear(W, H);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const bool star = item.stars && x % 11 == 5 && y % 9 == 4;
                const auto c = star ? sony2fuji::RGB(0.6f, 0.6f, 0.6f) : item.color;
                linear.at(x, y) = {sony2fuji::GammaConverter::removeSRGBGamma(c.r),
                                   sony2fuji::GammaConverter::removeSRGBGamma(c.g),
                                   sony2fuji::GammaConverter::removeSRGBGamma(c.b)};
                const auto& l = linear.at(x, y);
                encoded.at(x, y) = {sony2fuji::GammaConverter::applySRGBGamma(l.r),
                                    sony2fuji::GammaConverter::applySRGBGamma(l.g),
                                    sony2fuji::GammaConverter::applySRGBGamma(l.b)};
            }
        }
        sony2fuji::applyDehaze(encoded, kAmount, nullptr, 0, 0, sony2fuji::ProcessingVersion::BasicV5,
                               sony2fuji::TargetGamut::sRGB);
        sony2fuji::ImageData out;
        const bool ok = renderer.render(linear, sony2fuji::ColorSpace::sRGB, params, W, H, 0u, out);
        const double diff = ok ? maxPixelDiff(out, encoded) * 255.0 : 999.0;
        checkPass(ok && diff <= 1.0, std::string("GLES BasicV5 flat dehaze ") + item.name +
                  " diffDN=" + std::to_string(diff));
    }
}

void testBasicV5ContrastGlesParity() {
    const auto input = makeColorfulTestImage(24, 16);
    sony2fuji::GlesPhotoRenderer renderer;

    auto makeParams = [](sony2fuji::ProcessingVersion pv, float contrast) {
        sony2fuji::RenderParams rp;
        rp.processingVersion = pv;
        rp.basicV3 = sony2fuji::usesBasicV3Controls(pv);
        rp.displayInput = true;
        rp.contrast = contrast;
        return rp;
    };

    sony2fuji::ImageData outV4Zero, outV5Zero;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB,
                  makeParams(sony2fuji::ProcessingVersion::FrontEndV4, 1.0f), 24, 16, 1, outV4Zero) &&
              renderer.render(input, sony2fuji::ColorSpace::sRGB,
                  makeParams(sony2fuji::ProcessingVersion::BasicV5, 1.0f), 24, 16, 1, outV5Zero) &&
              maxPixelDiff(outV4Zero, outV5Zero) == 0.0,
              "GLES v4 and v5 are identical when contrast == 0 (1.0)");

    for (float contrast : {1.5f, 0.5f}) {
        sony2fuji::ImageData outV4, outV5;
        checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB,
                      makeParams(sony2fuji::ProcessingVersion::FrontEndV4, contrast), 24, 16, 1, outV4) &&
                  renderer.render(input, sony2fuji::ColorSpace::sRGB,
                      makeParams(sony2fuji::ProcessingVersion::BasicV5, contrast), 24, 16, 1, outV5),
                  "GLES v4/v5 contrast render succeeds");
        sony2fuji::ImageData cpuV5 = input;
        for (auto& px : cpuV5.pixels) {
            px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                  sony2fuji::GammaConverter::applySRGBGamma(px.g),
                  sony2fuji::GammaConverter::applySRGBGamma(px.b)};
            px = sony2fuji::basicContrastV5Color(px, contrast - 1.0f);
        }
        const double diffV5 = maxPixelDiff(outV5, cpuV5);
        const double diffV4V5 = maxPixelDiff(outV4, outV5);
        checkPass(diffV5 <= 1e-4, "GLES BasicV5 contrast matches CPU <= 1e-4 maxDiff=" + std::to_string(diffV5));
        checkPass(diffV4V5 > 1e-3, "GLES BasicV5 contrast differs from FrontEndV4 diff=" + std::to_string(diffV4V5));
    }

    // 4-gamut export parity on GLES: DisplayP3 / AdobeRGB / ProPhotoRGB must match sRGB within 1e-3 on in-gamut patches.
    {
        static constexpr float kPatches[16][3] = {
            {0.70f, 0.56f, 0.56f}, {0.70f, 0.64f, 0.56f}, {0.70f, 0.70f, 0.56f}, {0.56f, 0.70f, 0.56f},
            {0.56f, 0.70f, 0.70f}, {0.56f, 0.61f, 0.70f}, {0.56f, 0.56f, 0.70f}, {0.70f, 0.56f, 0.70f},
            {0.70f, 0.35f, 0.35f}, {0.70f, 0.55f, 0.35f}, {0.35f, 0.70f, 0.35f}, {0.35f, 0.47f, 0.70f},
            {0.30f, 0.18f, 0.14f}, {0.18f, 0.30f, 0.28f}, {0.82f, 0.58f, 0.48f}, {0.54f, 0.54f, 0.54f},
        };
        sony2fuji::ImageData patchImg(16, 1);
        for (int i = 0; i < 16; ++i) {
            patchImg.pixels[i] = sony2fuji::RGB(
                sony2fuji::decodeSrgbWorkingTrc(kPatches[i][0]),
                sony2fuji::decodeSrgbWorkingTrc(kPatches[i][1]),
                sony2fuji::decodeSrgbWorkingTrc(kPatches[i][2]));
        }
        for (float contrast : {0.0f, 0.5f, 1.5f, 2.0f}) {
            auto rpSrgb = makeParams(sony2fuji::ProcessingVersion::BasicV5, contrast);
            rpSrgb.exportColorSpace = sony2fuji::ExportColorSpace::sRGB;
            sony2fuji::ImageData outSrgb;
            checkPass(renderer.render(patchImg, sony2fuji::ColorSpace::sRGB, rpSrgb, 16, 1, 1, outSrgb),
                "GLES BasicV5 export sRGB renders");
            for (auto cs : {sony2fuji::ExportColorSpace::DisplayP3,
                            sony2fuji::ExportColorSpace::AdobeRGB,
                            sony2fuji::ExportColorSpace::ProPhotoRGB}) {
                auto rpTgt = rpSrgb;
                rpTgt.exportColorSpace = cs;
                sony2fuji::ImageData outTgt;
                checkPass(renderer.render(patchImg, sony2fuji::ColorSpace::sRGB, rpTgt, 16, 1, 1, outTgt),
                    "GLES BasicV5 export target gamut renders");
                const auto tg = sony2fuji::targetGamutFromExportColorSpace(cs);
                double maxDiff = 0.0;
                int checked = 0;
                for (size_t i = 0; i < outSrgb.pixels.size(); ++i) {
                    const auto& s = outSrgb.pixels[i];
                    if (s.r <= 0.002f || s.r >= 0.998f || s.g <= 0.002f || s.g >= 0.998f ||
                        s.b <= 0.002f || s.b >= 0.998f) continue;
                    const auto& p = outTgt.pixels[i];
                    const sony2fuji::RGB linTgt(
                        sony2fuji::decodeSrgbWorkingTrc(p.r),
                        sony2fuji::decodeSrgbWorkingTrc(p.g),
                        sony2fuji::decodeSrgbWorkingTrc(p.b));
                    const sony2fuji::RGB linS = sony2fuji::applyGamutMat3(linTgt, sony2fuji::targetToSrgbMatrix(tg));
                    const sony2fuji::RGB back(
                        sony2fuji::encodeSrgbWorkingTrc(linS.r),
                        sony2fuji::encodeSrgbWorkingTrc(linS.g),
                        sony2fuji::encodeSrgbWorkingTrc(linS.b));
                    maxDiff = std::max(maxDiff, double(std::abs(back.r - s.r)));
                    maxDiff = std::max(maxDiff, double(std::abs(back.g - s.g)));
                    maxDiff = std::max(maxDiff, double(std::abs(back.b - s.b)));
                    ++checked;
                }
                const char* csName = cs == sony2fuji::ExportColorSpace::DisplayP3 ? "display_p3"
                    : (cs == sony2fuji::ExportColorSpace::AdobeRGB ? "adobe_rgb" : "prophoto_rgb");
                checkPass(checked >= 10 && maxDiff <= 1e-3,
                    std::string("GLES BasicV5 export gamut parity ") + csName +
                    " contrast=" + std::to_string(contrast) + " checked=" + std::to_string(checked) +
                    " maxDiff=" + std::to_string(maxDiff));
            }
        }
    }

    // Local masks v5 contrast parity on GLES vs CPU.
    sony2fuji::LocalMaskStackOptions masks;
    sony2fuji::LocalMaskLayer layer;
    layer.id = "v5_contrast_mask";
    layer.enabled = true;
    layer.amount = 100.0f;
    sony2fuji::MaskComponent comp;
    comp.id = "g";
    comp.kind = sony2fuji::MaskComponentKind::LinearGradient;
    comp.linear = {{0.0f, 0.0f}, {1.0f, 1.0f}, 80.0f};
    layer.components = {comp};
    layer.adjustments.contrast = 0.6f;
    masks.layers = {layer};

    auto lmParamsV4 = makeParams(sony2fuji::ProcessingVersion::FrontEndV4, 1.0f);
    lmParamsV4.displayInput = false;
    lmParamsV4.localMasks = masks;
    auto lmParamsV5 = makeParams(sony2fuji::ProcessingVersion::BasicV5, 1.0f);
    lmParamsV5.displayInput = false;
    lmParamsV5.localMasks = masks;

    sony2fuji::ImageData lmGlesV4, lmGlesV5;
    checkPass(renderer.render(input, sony2fuji::ColorSpace::sRGB, lmParamsV4, 24, 16, 2, lmGlesV4) &&
              renderer.render(input, sony2fuji::ColorSpace::sRGB, lmParamsV5, 24, 16, 2, lmGlesV5),
              "GLES v4/v5 local masks contrast render succeeds");
    sony2fuji::ImageData lmCpuV5 = input;
    for (auto& px : lmCpuV5.pixels) {
        const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
        px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
    }
    sony2fuji::applyLocalMasksPostLookContrastV5(lmCpuV5, masks, sony2fuji::TargetGamut::sRGB);
    const double lmDiff = maxPixelDiff(lmGlesV5, lmCpuV5);
    const double lmV4V5Diff = maxPixelDiff(lmGlesV4, lmGlesV5);
    checkPass(lmDiff <= 2e-4, "GLES BasicV5 local masks contrast matches CPU <= 2e-4 maxDiff=" + std::to_string(lmDiff));
    checkPass(lmV4V5Diff > 1e-3, "GLES BasicV5 local masks contrast differs from FrontEndV4 diff=" + std::to_string(lmV4V5Diff));

    // BasicV5 shadows & highlights on GLES vs CPU: both raster (displayInput=true) and RAW
    // (displayInput=false), GPU-built field + CPU-uploaded field + banded, plus v4 <-> v5 switch.
    sony2fuji::ImageData shImg(32, 24);
    for (int y = 0; y < 24; ++y) {
        for (int x = 0; x < 32; ++x) {
            const float v = (x < 16) ? (0.02f + 0.12f * float(x) / 15.0f)
                                     : (0.45f + 0.50f * float(y) / 23.0f);
            shImg.at(x, y) = {v, v * 0.92f, v * 0.84f};
        }
    }
    auto makeShParams = [&](sony2fuji::ProcessingVersion pv, bool displayIn, bool gpuField) {
        sony2fuji::RenderParams p;
        p.processingVersion = pv;
        p.basicV3 = true;
        p.basicTone = {-0.75f, 0.80f};
        p.displayInput = displayIn;
        p.computeBasicToneFieldOnGpu = gpuField;
        p.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
        p.basicToneGpuScalarExposure = 1.0f;
        p.intent = sony2fuji::RenderIntent::Final;
        if (!gpuField) {
            p.basicToneField = std::make_shared<sony2fuji::BasicToneV3Field>(
                sony2fuji::buildBasicToneV3Field(shImg, 0, 0, sony2fuji::basicToneFieldVarianceEps(pv),
                    sony2fuji::basicToneV5UnrollsDisplayShoulder(pv, !displayIn)));
        }
        return p;
    };
    auto cpuShRef = [&](sony2fuji::ProcessingVersion pv, bool displayIn) {
        sony2fuji::ImageData out = shImg;
        sony2fuji::applyBasicToneV3(out, {-0.75f, 0.80f}, 0, 0, pv, !displayIn);
        for (auto& px : out.pixels) {
            if (displayIn) {
                px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                      sony2fuji::GammaConverter::applySRGBGamma(px.g),
                      sony2fuji::GammaConverter::applySRGBGamma(px.b)};
            } else {
                const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
                px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
            }
        }
        return out;
    };
    for (bool displayIn : {true, false}) {
        const auto cpuV4 = cpuShRef(sony2fuji::ProcessingVersion::FrontEndV4, displayIn);
        const auto cpuV5 = cpuShRef(sony2fuji::ProcessingVersion::BasicV5, displayIn);
        const uint64_t rev = displayIn ? 101u : 102u;
        // Repeated v4 <-> v5 switching on the same renderer with GPU-built field cache.
        for (int step = 0; step < 4; ++step) {
            const auto pv = (step % 2 == 0) ? sony2fuji::ProcessingVersion::FrontEndV4 : sony2fuji::ProcessingVersion::BasicV5;
            sony2fuji::ImageData glesOut;
            const auto p = makeShParams(pv, displayIn, true);
            const bool ok = renderer.render(shImg, sony2fuji::ColorSpace::sRGB, p, 32, 24, rev, glesOut);
            const double diff = maxPixelDiff(glesOut, pv == sony2fuji::ProcessingVersion::BasicV5 ? cpuV5 : cpuV4);
            checkPass(ok && diff <= 2e-3,
                std::string("GLES BasicV5 shadows/highlights GPU-field ") + (displayIn ? "raster" : "raw") +
                " step=" + std::to_string(step) + " maxDiff=" + std::to_string(diff));
        }
        // CPU-uploaded field + banded path (via small band override via spotHeal/non-resident fallback).
        {
            sony2fuji::ImageData glesOut;
            auto p = makeShParams(sony2fuji::ProcessingVersion::BasicV5, displayIn, false);
            const bool ok = renderer.render(shImg, sony2fuji::ColorSpace::sRGB, p, 32, 24, 0u, glesOut);
            const double diff = maxPixelDiff(glesOut, cpuV5);
            checkPass(ok && diff <= 2e-4,
                std::string("GLES BasicV5 shadows/highlights CPU-field ") + (displayIn ? "raster" : "raw") +
                " maxDiff=" + std::to_string(diff));
        }
        const double v4v5Diff = maxPixelDiff(cpuV4, cpuV5);
        checkPass(v4v5Diff > 1e-2,
            std::string("GLES BasicV5 shadows/highlights differs from FrontEndV4 ") +
            (displayIn ? "raster" : "raw") + " diff=" + std::to_string(v4v5Diff));
    }

    // GLES adaptive dark-vs-bright parity with CPU (verifies GPU-built field uses adaptive mS/mH).
    auto makeSplitPatch = [](float bgVal, float patchVal) {
        sony2fuji::ImageData img(32, 32);
        std::fill(img.pixels.begin(), img.pixels.end(), sony2fuji::RGB{bgVal, bgVal, bgVal});
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                img.at(x, y) = {patchVal, patchVal, patchVal};
        return img;
    };
    const auto glesDark = makeSplitPatch(0.015f, 0.045f);
    const auto glesBright = makeSplitPatch(0.45f, 0.045f);
    for (bool displayIn : {true, false}) {
        sony2fuji::RenderParams p;
        p.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        p.basicV3 = true;
        p.basicTone = {0.0f, 0.5f};
        p.displayInput = displayIn;
        p.computeBasicToneFieldOnGpu = true;
        p.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
        p.basicToneGpuScalarExposure = 1.0f;
        p.intent = sony2fuji::RenderIntent::Final;
        sony2fuji::ImageData outDark, outBright;
        const bool okD = renderer.render(glesDark, sony2fuji::ColorSpace::sRGB, p, 32, 32, displayIn ? 201u : 203u, outDark);
        const bool okB = renderer.render(glesBright, sony2fuji::ColorSpace::sRGB, p, 32, 32, displayIn ? 202u : 204u, outBright);
        auto runCpuOne = [&](sony2fuji::ImageData img) {
            sony2fuji::applyBasicToneV3(img, {0.0f, 0.5f}, 0, 0, sony2fuji::ProcessingVersion::BasicV5, !displayIn);
            for (auto& px : img.pixels) {
                if (displayIn) {
                    px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                          sony2fuji::GammaConverter::applySRGBGamma(px.g),
                          sony2fuji::GammaConverter::applySRGBGamma(px.b)};
                } else {
                    const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
                    px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
                }
            }
            return img;
        };
        const auto cpuD = runCpuOne(glesDark), cpuB = runCpuOne(glesBright);
        const double diffD = maxPixelDiff(outDark, cpuD), diffB = maxPixelDiff(outBright, cpuB);
        const double patchDelta = std::abs(outDark.at(4, 4).r - outBright.at(4, 4).r);
        checkPass(okD && okB && diffD <= 1e-3 && diffB <= 1e-3 && patchDelta > 0.01,
            std::string("GLES BasicV5 adaptive dark-vs-bright ") + (displayIn ? "raster" : "raw") +
            " diffD=" + std::to_string(diffD) + " diffB=" + std::to_string(diffB) +
            " patchDelta=" + std::to_string(patchDelta));
    }

    // GLES ordinary image colored sky-blue + >1 recovery after +1 EV (and exposure-change cache rebuild).
    {
        sony2fuji::ImageData skyImg(32, 32);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x)
                skyImg.at(x, y) = (x < 16) ? sony2fuji::RGB{0.0781874f, 0.2122308f, 0.5209956f}
                                           : sony2fuji::RGB{0.85f, 0.78f, 0.70f};
        sony2fuji::RenderParams p{};
        p.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        p.basicV3 = true;
        p.basicTone = {-1.0f, 0.0f};
        p.displayInput = true;
        p.computeBasicToneFieldOnGpu = true;
        p.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
        p.basicToneGpuScalarExposure = 1.0f;
        p.exposureEV = 0.0f;
        p.intent = sony2fuji::RenderIntent::Final;
        sony2fuji::ImageData warm, ev1Cached, ev1Fresh;
        const bool okW = renderer.render(skyImg, sony2fuji::ColorSpace::sRGB, p, 32, 32, 301u, warm);
        p.exposureEV = 1.0f;
        p.basicToneGpuScalarExposure = 2.0f;
        const bool okC = renderer.render(skyImg, sony2fuji::ColorSpace::sRGB, p, 32, 32, 301u, ev1Cached);
        const bool okF = renderer.render(skyImg, sony2fuji::ColorSpace::sRGB, p, 32, 32, 302u, ev1Fresh);
        sony2fuji::ImageData cpuRef = skyImg;
        for (auto& px : cpuRef.pixels) px = {px.r * 2.0f, px.g * 2.0f, px.b * 2.0f};
        sony2fuji::applyBasicToneV3(cpuRef, {-1.0f, 0.0f}, 0, 0, sony2fuji::ProcessingVersion::BasicV5, false);
        for (auto& px : cpuRef.pixels) {
            px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                  sony2fuji::GammaConverter::applySRGBGamma(px.g),
                  sony2fuji::GammaConverter::applySRGBGamma(px.b)};
        }
        const double dCache = maxPixelDiff(ev1Cached, ev1Fresh);
        const double dCpu = maxPixelDiff(ev1Cached, cpuRef);
        checkPass(okW && okC && okF && dCache <= 1e-4 && dCpu <= 1e-3,
            "GLES BasicV5 ordinary sky/+1EV highlights=-100 parity & cache rebuild cacheDiff=" +
            std::to_string(dCache) + " cpuDiff=" + std::to_string(dCpu));
    }

    // GLES 02e highlight hue correction parity vs CPU across bright saturated colors (RAW + Ordinary).
    {
        static const sony2fuji::RGB kPatches[8] = {
            {0.16f, 0.52f, 1.40f}, {2.80f, 0.90f, 0.12f}, {1.40f, 0.22f, 0.12f}, {0.25f, 2.40f, 0.40f},
            {0.15f, 1.80f, 2.50f}, {5.50f, 1.80f, 0.35f}, {1.20f, 0.72f, 0.48f}, {1.50f, 1.50f, 1.50f},
        };
        sony2fuji::ImageData rawChart(32, 16), dispChart(32, 16);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 32; ++x) {
                const auto& c = kPatches[x / 4];
                rawChart.at(x, y) = c;
                dispChart.at(x, y) = {std::min(c.r * 0.35f, 0.96f), std::min(c.g * 0.35f, 0.96f), std::min(c.b * 0.35f, 0.96f)};
            }
        }
        for (bool displayIn : {false, true}) {
            const auto& src = displayIn ? dispChart : rawChart;
            for (const auto hs : {std::pair<float, float>{-1.0f, 0.5f}, std::pair<float, float>{-0.5f, -0.5f}}) {
                sony2fuji::RenderParams p{};
                p.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                p.basicV3 = true;
                p.basicTone = {hs.first, hs.second};
                p.displayInput = displayIn;
                p.computeBasicToneFieldOnGpu = true;
                p.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
                p.basicToneGpuScalarExposure = 1.0f;
                p.intent = sony2fuji::RenderIntent::Final;
                sony2fuji::ImageData glesOut;
                const bool okG = renderer.render(src, sony2fuji::ColorSpace::sRGB, p, 32, 16, displayIn ? 401u : 402u, glesOut);
                sony2fuji::ImageData cpuRef = src;
                sony2fuji::applyBasicToneV3(cpuRef, {hs.first, hs.second}, 0, 0, sony2fuji::ProcessingVersion::BasicV5, !displayIn);
                for (auto& px : cpuRef.pixels) {
                    if (displayIn) {
                        px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                              sony2fuji::GammaConverter::applySRGBGamma(px.g),
                              sony2fuji::GammaConverter::applySRGBGamma(px.b)};
                    } else {
                        const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
                        px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
                    }
                }
                const double diff = maxPixelDiff(glesOut, cpuRef);
                checkPass(okG && diff <= 1e-3,
                    std::string("GLES BasicV5 02e highlight hue ") + (displayIn ? "Ordinary" : "RAW") +
                    " h=" + std::to_string(hs.first) + " maxDiff=" + std::to_string(diff));
            }
        }
    }

    // 02f: GLES BasicV5 local mask highlights & shadows parity (Ordinary & RAW, GPU-field, CPU-field, spatial)
    // plus D3D11 local mask shader & descriptor layout checks.
    {
        static_assert(sizeof(sony2fuji::LocalMaskGpuLayer) == 1200, "LocalMaskGpuLayer 300-word layout");
        checkPass(sony2fuji::kD3DLocalMaskShader.find("StructuredBuffer<float2> lmBasicField : register(t4)") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("lmApplyLayerBasicToneV5") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("lmApplyBasicToneV5") != std::string::npos,
            "D3D11 local masks shader contains lmBasicField t4 and shared BasicV5 functions");

        sony2fuji::ImageData lmSrc(32, 24);
        for (int y = 0; y < 24; ++y) {
            for (int x = 0; x < 32; ++x) {
                const float fx = float(x) / 31.0f, fy = float(y) / 23.0f;
                const float base = 0.03f + 0.90f * (0.6f * fx + 0.4f * fy);
                lmSrc.at(x, y) = {base * 1.08f, base, base * 0.85f};
            }
        }
        auto makeFullLm = [](float hl, float sh, float clarity = 0.0f) {
            sony2fuji::LocalMaskStackOptions opts;
            sony2fuji::LocalMaskLayer l;
            l.id = "full"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
            l.adjustments.highlights = hl; l.adjustments.shadows = sh; l.adjustments.clarity = clarity;
            opts.layers.push_back(l);
            return opts;
        };
        auto finishDisplay = [](sony2fuji::ImageData& img, bool displayIn) {
            for (auto& px : img.pixels) {
                if (displayIn) {
                    px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                          sony2fuji::GammaConverter::applySRGBGamma(px.g),
                          sony2fuji::GammaConverter::applySRGBGamma(px.b)};
                } else {
                    const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
                    px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
                }
            }
        };
        for (bool displayIn : {true, false}) {
            const auto cpuField = std::make_shared<sony2fuji::BasicToneV3Field>(
                sony2fuji::buildBasicToneV3Field(lmSrc, 0, 0,
                    sony2fuji::basicToneFieldVarianceEps(sony2fuji::ProcessingVersion::BasicV5),
                    sony2fuji::basicToneV5UnrollsDisplayShoulder(sony2fuji::ProcessingVersion::BasicV5, !displayIn)));
            for (const std::pair<float, float>& hs : std::vector<std::pair<float, float>>{{0.6f, 0.0f}, {-0.6f, 0.0f}, {0.0f, 0.7f}, {0.0f, -0.7f}}) {
                sony2fuji::RenderParams pw{};
                pw.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                pw.basicV3 = true;
                pw.basicTone = {-hs.first, hs.second};
                pw.displayInput = displayIn;
                pw.basicToneField = cpuField;
                pw.intent = sony2fuji::RenderIntent::Final;
                sony2fuji::ImageData glesWhole;
                checkPass(renderer.render(lmSrc, sony2fuji::ColorSpace::sRGB, pw, 32, 24, 0u, glesWhole), "GLES whole basicV5");

                for (bool gpuField : {false, true}) {
                    sony2fuji::RenderParams pm{};
                    pm.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    pm.basicV3 = true;
                    pm.displayInput = displayIn;
                    pm.localMasks = makeFullLm(hs.first, hs.second);
                    pm.computeBasicToneFieldOnGpu = gpuField;
                    pm.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
                    pm.basicToneGpuScalarExposure = 1.0f;
                    if (!gpuField) pm.basicToneField = cpuField;
                    pm.intent = sony2fuji::RenderIntent::Final;
                    sony2fuji::ImageData glesMask;
                    const bool okM = renderer.render(lmSrc, sony2fuji::ColorSpace::sRGB, pm, 32, 24, gpuField ? 401u : 0u, glesMask);
                    const double diffWhole = maxPixelDiff(glesMask, glesWhole) * 255.0;
                    sony2fuji::ImageData cpuMask = lmSrc;
                    sony2fuji::applyLocalMasks(cpuMask, pm.localMasks, true, true, cpuField.get(), displayIn);
                    finishDisplay(cpuMask, displayIn);
                    const double diffCpu = maxPixelDiff(glesMask, cpuMask) * 255.0;
                    checkPass(okM && diffWhole <= 1.0 && diffCpu <= 1.0,
                        std::string("GLES 02f local mask ") + (displayIn ? "Ordinary" : "RAW") +
                        (gpuField ? " gpuField" : " cpuField") + " diffWholeDN=" + std::to_string(diffWhole) +
                        " diffCpuDN=" + std::to_string(diffCpu));
                }
            }
            {
                sony2fuji::RenderParams ps{};
                ps.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                ps.basicV3 = true;
                ps.displayInput = displayIn;
                ps.localMasks = makeFullLm(0.65f, 0.35f, 0.30f);
                ps.basicToneField = cpuField;
                ps.intent = sony2fuji::RenderIntent::Final;
                sony2fuji::ImageData glesSp;
                const bool okSp = renderer.render(lmSrc, sony2fuji::ColorSpace::sRGB, ps, 32, 24, 0u, glesSp);
                sony2fuji::ImageData cpuSp = lmSrc;
                sony2fuji::LocalMaskSavedWeights savedW;
                sony2fuji::applyLocalMasks(cpuSp, ps.localMasks, sony2fuji::SubRectMap{}, nullptr,
                    true, true, cpuField.get(), displayIn, &savedW);
                finishDisplay(cpuSp, displayIn);
                const auto clField = sony2fuji::buildClarityField(cpuSp, 32, 24,
                    sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB);
                sony2fuji::applyLocalMasksPostLookClarityV5(cpuSp, ps.localMasks, clField,
                    sony2fuji::SubRectMap{}, nullptr, &savedW);
                const double diffSp = maxPixelDiff(glesSp, cpuSp) * 255.0;
                checkPass(okSp && diffSp <= 1.0,
                    std::string("GLES 02f spatial local mask ") + (displayIn ? "Ordinary" : "RAW") +
                    " diffCpuDN=" + std::to_string(diffSp));
            }
            {
                sony2fuji::RenderParams pv4{};
                pv4.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
                pv4.basicV3 = true;
                pv4.displayInput = displayIn;
                pv4.localMasks = makeFullLm(0.75f, 0.0f);
                pv4.intent = sony2fuji::RenderIntent::Final;
                sony2fuji::ImageData glesV4;
                const bool okV4 = renderer.render(lmSrc, sony2fuji::ColorSpace::sRGB, pv4, 32, 24, 0u, glesV4);
                sony2fuji::ImageData cpuV4 = lmSrc;
                sony2fuji::applyLocalMasks(cpuV4, pv4.localMasks, true, false);
                finishDisplay(cpuV4, displayIn);
                const double diffV4 = maxPixelDiff(glesV4, cpuV4) * 255.0;
                checkPass(okV4 && diffV4 <= 0.5,
                    std::string("GLES 02f FrontEndV4 local mask unchanged ") + (displayIn ? "Ordinary" : "RAW") +
                    " diffCpuDN=" + std::to_string(diffV4));
            }
        }
        // Banded GLES BasicV5 local mask parity (Ordinary & RAW)
        {
            sony2fuji::ImageData bandImg(64, 64);
            for (int y = 0; y < 64; ++y) {
                for (int x = 0; x < 64; ++x) {
                    const float base = 0.03f + 0.90f * (0.55f * float(x) / 63.0f + 0.45f * float(y) / 63.0f);
                    bandImg.at(x, y) = {base * 1.06f, base, base * 0.88f};
                }
            }
            sony2fuji::GlesPhotoRenderer bandRenderer;
            const size_t savedMaxSsbo = rawlabtest::glesVmConfig().maxSsboBytes;
            rawlabtest::glesVmConfig().maxSsboBytes = 40 * 1024u; // 64*64*12 = 49152 > 40KB forces banded
            for (bool displayIn : {true, false}) {
                sony2fuji::RenderParams pb{};
                pb.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                pb.basicV3 = true;
                pb.displayInput = displayIn;
                pb.localMasks = makeFullLm(0.70f, 0.40f);
                pb.computeBasicToneFieldOnGpu = true;
                pb.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
                pb.basicToneGpuScalarExposure = 1.0f;
                pb.intent = sony2fuji::RenderIntent::Final;
                sony2fuji::ImageData glesBand;
                const bool okB = bandRenderer.render(bandImg, sony2fuji::ColorSpace::sRGB, pb, 64, 64, 0u, glesBand);
                const auto bf = sony2fuji::buildBasicToneV3Field(bandImg, 0, 0,
                    sony2fuji::basicToneFieldVarianceEps(sony2fuji::ProcessingVersion::BasicV5),
                    sony2fuji::basicToneV5UnrollsDisplayShoulder(sony2fuji::ProcessingVersion::BasicV5, !displayIn));
                sony2fuji::ImageData cpuBand = bandImg;
                sony2fuji::applyLocalMasks(cpuBand, pb.localMasks, true, true, &bf, displayIn);
                finishDisplay(cpuBand, displayIn);
                const double diffB = maxPixelDiff(glesBand, cpuBand) * 255.0;
                checkPass(okB && diffB <= 1.0,
                    std::string("GLES 02f banded local mask ") + (displayIn ? "Ordinary" : "RAW") +
                    " diffCpuDN=" + std::to_string(diffB));
            }
            rawlabtest::glesVmConfig().maxSsboBytes = savedMaxSsbo;
        }
    }

    // 03: BasicV5 Dehaze — D3D11 struct/shader checks + GLES whole/mask/banded parity (Ordinary & RAW).
    {
        static_assert(sizeof(sony2fuji::D3DAtmoFieldGpuParams) == 48, "D3DAtmoFieldGpuParams size");
        static_assert(sizeof(sony2fuji::SpatialGpuParams) == 240, "SpatialGpuParams size");
        static_assert(offsetof(sony2fuji::SpatialGpuParams, airlight) == 64, "SpatialGpuParams airlight offset");
        static_assert(offsetof(sony2fuji::SpatialGpuParams, flags) == 80, "SpatialGpuParams flags offset");
        checkPass(sony2fuji::kD3DAtmoShader.find("atmoToEncodedProPhoto") != std::string::npos &&
                  sony2fuji::kD3DAtmoShader.find("bool isMax = (atBasicV3 & 4u) != 0u;") != std::string::npos &&
                  sony2fuji::kD3DSpatialShader.find("spDehazeV5Eval") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("StructuredBuffer<float> lmDehazeField : register(t5)") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("lmApplyLayerDehazeV5") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("lmDehazeV5Eval") != std::string::npos,
            "D3D11 BasicV5 dehaze shaders contain ProPhoto analysis, max-filter, spatial eval, and t5 mask dehaze");

        sony2fuji::ImageData dzSrc(32, 24);
        for (int y = 0; y < 24; ++y) {
            for (int x = 0; x < 32; ++x) {
                const float fx = float(x) / 31.0f, fy = float(y) / 23.0f;
                float r = 0.08f + 0.70f * fx, g = 0.14f + 0.62f * fy, b = 0.55f - 0.25f * fx * fy;
                if (y == 11) { r = g = b = 0.0f; }
                dzSrc.at(x, y) = {r, g, b};
            }
        }
        auto makeFullDzMask = [](float s) {
            sony2fuji::LocalMaskStackOptions opts;
            sony2fuji::LocalMaskLayer l;
            l.id = "full_dz"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
            l.adjustments.dehaze = s;
            opts.layers.push_back(l);
            return opts;
        };
        auto toPostLook = [](const sony2fuji::ImageData& src, bool displayIn) {
            sony2fuji::ImageData out = src;
            for (auto& px : out.pixels) {
                if (displayIn) {
                    px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                          sony2fuji::GammaConverter::applySRGBGamma(px.g),
                          sony2fuji::GammaConverter::applySRGBGamma(px.b)};
                } else {
                    const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
                    px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
                }
            }
            return out;
        };
        for (bool displayIn : {true, false}) {
            const auto postLook = toPostLook(dzSrc, displayIn);
            for (float s : {-0.5f, 0.5f, 1.0f}) {
                sony2fuji::ImageData cpuRef = postLook;
                sony2fuji::applyDehaze(cpuRef, s, nullptr, 0, 0, sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB);
                sony2fuji::RenderParams pw{};
                pw.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                pw.basicV3 = true; pw.displayInput = displayIn;
                pw.atmosphere.dehaze = s; pw.intent = sony2fuji::RenderIntent::Final;
                sony2fuji::ImageData glesWhole, glesMask;
                const bool okW = renderer.render(dzSrc, sony2fuji::ColorSpace::sRGB, pw, 32, 24, displayIn ? 501u : 502u, glesWhole);
                sony2fuji::RenderParams pm{};
                pm.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                pm.basicV3 = true; pm.displayInput = displayIn;
                pm.localMasks = makeFullDzMask(s); pm.intent = sony2fuji::RenderIntent::Final;
                const bool okM = renderer.render(dzSrc, sony2fuji::ColorSpace::sRGB, pm, 32, 24, displayIn ? 501u : 502u, glesMask);
                const double diffCpu = maxPixelDiff(glesWhole, cpuRef) * 255.0;
                const double diffMask = maxPixelDiff(glesMask, glesWhole) * 255.0;
                checkPass(okW && okM && diffCpu <= 1.0 && diffMask <= 1.0,
                    std::string("GLES 03 BasicV5 dehaze ") + (displayIn ? "Ordinary" : "RAW") +
                    " s=" + std::to_string(s) + " diffCpuDN=" + std::to_string(diffCpu) +
                    " diffMaskDN=" + std::to_string(diffMask));
            }
        }
        // Banded GLES BasicV5 whole + 100% mask dehaze parity
        {
            sony2fuji::ImageData bandImg(64, 64);
            for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x) {
                const float fx = float(x) / 63.0f, fy = float(y) / 63.0f;
                bandImg.at(x, y) = {0.06f + 0.72f * fx, 0.12f + 0.65f * fy, 0.60f - 0.30f * fx};
            }
            sony2fuji::GlesPhotoRenderer bandRenderer;
            const size_t savedMaxSsbo = rawlabtest::glesVmConfig().maxSsboBytes;
            rawlabtest::glesVmConfig().maxSsboBytes = 40 * 1024u;
            for (bool isMask : {false, true}) {
                sony2fuji::RenderParams pb{};
                pb.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                pb.basicV3 = true; pb.displayInput = true; pb.intent = sony2fuji::RenderIntent::Final;
                pb.atmosphereSourceWidth = 32; pb.atmosphereSourceHeight = 32;
                if (isMask) pb.localMasks = makeFullDzMask(0.6f);
                else pb.atmosphere.dehaze = 0.6f;
                sony2fuji::ImageData glesB;
                const bool okB = bandRenderer.render(bandImg, sony2fuji::ColorSpace::sRGB, pb, 64, 64, 0u, glesB);
                sony2fuji::ImageData cpuB = toPostLook(bandImg, true);
                sony2fuji::applyDehaze(cpuB, 0.6f, nullptr, 32, 32, sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB);
                const double diffB = maxPixelDiff(glesB, cpuB) * 255.0;
                checkPass(okB && diffB <= 1.0,
                    std::string("GLES 03 banded BasicV5 dehaze ") + (isMask ? "mask" : "whole") +
                    " diffCpuDN=" + std::to_string(diffB));
            }
            rawlabtest::glesVmConfig().maxSsboBytes = savedMaxSsbo;
        }
    }

    // 02i: BasicV5 Stage 8 local-mask contrast & Stage 6 weight preservation (GLES resident + banded + D3D11 static).
    {
        checkPass(sony2fuji::kD3DLocalMaskShader.find("passMode == 8u") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("lmPassMode == 9u") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("passMode == 9u") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("lmBasicContrastV5Color") != std::string::npos &&
                  sony2fuji::kD3DLocalMaskShader.find("lmPrefix[(idx)]") != std::string::npos,
            "D3D11 local masks shader contains Stage 8 PostLookContrast, Stage 6 SaveWeight, and saved weight load");

        sony2fuji::ImageData cSrc(32, 24);
        for (int y = 0; y < 24; ++y) {
            for (int x = 0; x < 32; ++x) {
                const float fx = float(x) / 31.0f, fy = float(y) / 23.0f;
                cSrc.at(x, y) = {0.04f + 1.35f * fx, 0.05f + 0.95f * fy, 0.03f + 0.85f * (1.0f - fx * fy)};
            }
        }
        auto makeFullCMask = [](float c, float dz = 0.0f, float hl = 0.0f) {
            sony2fuji::LocalMaskStackOptions opts;
            sony2fuji::LocalMaskLayer l;
            l.id = "full_c"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
            l.adjustments.contrast = c; l.adjustments.dehaze = dz; l.adjustments.highlights = hl;
            opts.layers.push_back(l);
            return opts;
        };
        for (bool displayIn : {true, false}) {
            for (sony2fuji::ExportColorSpace ecs : {sony2fuji::ExportColorSpace::sRGB, sony2fuji::ExportColorSpace::DisplayP3}) {
                if (!displayIn && ecs == sony2fuji::ExportColorSpace::DisplayP3) {} // test both
                for (float c : {-1.0f, -0.5f, 0.5f, 1.0f}) {
                    sony2fuji::RenderParams pw{};
                    pw.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    pw.basicV3 = true; pw.displayInput = displayIn; pw.exportColorSpace = ecs;
                    pw.contrast = 1.0f + c; pw.saturation = 1.15f; pw.intent = sony2fuji::RenderIntent::Final;
                    sony2fuji::RenderParams pm = pw;
                    pm.contrast = 1.0f; pm.localMasks = makeFullCMask(c);
                    sony2fuji::ImageData gW, gM;
                    const bool okW = renderer.render(cSrc, sony2fuji::ColorSpace::sRGB, pw, 32, 24, 0u, gW);
                    const bool okM = renderer.render(cSrc, sony2fuji::ColorSpace::sRGB, pm, 32, 24, 0u, gM);
                    const double diffDN = maxPixelDiff(gM, gW) * 255.0;
                    checkPass(okW && okM && diffDN <= 1.0,
                        std::string("GLES 02i mask==whole contrast ") + (displayIn ? "Ord" : "RAW") +
                        " gamut=" + std::to_string(int(ecs)) + " c=" + std::to_string(c) +
                        " diffDN=" + std::to_string(diffDN));
                }
            }
        }
        // Combined highlights + dehaze + contrast 100% mask == whole 3-slider parity on RAW
        {
            sony2fuji::RenderParams pw{};
            pw.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
            pw.basicV3 = true; pw.displayInput = false; pw.intent = sony2fuji::RenderIntent::Final;
            pw.basicTone = {-0.5f, 0.0f}; pw.atmosphere.dehaze = 0.45f; pw.contrast = 1.6f;
            pw.computeBasicToneFieldOnGpu = true;
            pw.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f}; pw.basicToneGpuScalarExposure = 1.0f;
            sony2fuji::RenderParams pm = pw;
            pm.basicTone = {0.0f, 0.0f}; pm.atmosphere.dehaze = 0.0f; pm.contrast = 1.0f;
            pm.localMasks = makeFullCMask(0.6f, 0.45f, 0.5f);
            sony2fuji::ImageData gW, gM;
            const bool okW = renderer.render(cSrc, sony2fuji::ColorSpace::sRGB, pw, 32, 24, 601u, gW);
            const bool okM = renderer.render(cSrc, sony2fuji::ColorSpace::sRGB, pm, 32, 24, 601u, gM);
            const double diffDN = maxPixelDiff(gM, gW) * 255.0;
            checkPass(okW && okM && diffDN <= 1.0,
                "GLES 02i combined hl+dehaze+contrast 100% mask == whole RAW diffDN=" + std::to_string(diffDN));
        }
        // ColorRange + LuminanceRange Stage 6 weight preservation on RAW + whole contrast (resident & banded)
        {
            sony2fuji::LocalMaskStackOptions crOpts;
            sony2fuji::LocalMaskLayer l1;
            l1.id = "cr"; l1.enabled = true; l1.amount = 100.0f;
            sony2fuji::MaskComponent c1;
            c1.id = "c1"; c1.kind = sony2fuji::MaskComponentKind::ColorRange;
            c1.colorRange = {20.0f, 0.55f, 0.45f, 45.0f, 35.0f, 40.0f, 40.0f};
            l1.components = {c1};
            l1.adjustments.contrast = 0.8f; l1.adjustments.dehaze = 0.5f;
            crOpts.layers.push_back(l1);

            sony2fuji::RenderParams pr{};
            pr.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
            pr.basicV3 = true; pr.displayInput = false; pr.intent = sony2fuji::RenderIntent::Final;
            pr.contrast = 1.5f; pr.localMasks = crOpts;

            sony2fuji::ImageData cpuRef = cSrc;
            sony2fuji::LocalMaskSavedWeights savedW;
            sony2fuji::applyLocalMasks(cpuRef, crOpts, {}, nullptr, true, true, nullptr, false, &savedW);
            for (auto& px : cpuRef.pixels) {
                const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
                px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
            }
            sony2fuji::DehazeAnalysis da;
            const auto& activeDa = sony2fuji::resolveDehazeAnalysis(cpuRef, nullptr, 32, 24, sony2fuji::ProcessingVersion::BasicV5, da, sony2fuji::TargetGamut::sRGB);
            sony2fuji::applyLocalMasksPostLookDehazeV5(cpuRef, crOpts, activeDa, {}, nullptr, &savedW);
            const sony2fuji::BasicContrastV5Lut wholeLut(0.5f);
            const auto& srgbLut = sony2fuji::simd::SrgbTransferLut::instance();
            for (auto& px : cpuRef.pixels) px = wholeLut.applyColor(px, srgbLut, sony2fuji::TargetGamut::sRGB);
            sony2fuji::applyLocalMasksPostLookContrastV5(cpuRef, crOpts, sony2fuji::TargetGamut::sRGB, {}, nullptr, &savedW);

            sony2fuji::ImageData gRes;
            const bool okRes = renderer.render(cSrc, sony2fuji::ColorSpace::sRGB, pr, 32, 24, 0u, gRes);
            const double diffRes = maxPixelDiff(gRes, cpuRef) * 255.0;
            checkPass(okRes && diffRes <= 1.0,
                "GLES 02i ColorRange Stage6 weight preservation (resident) diffCpuDN=" + std::to_string(diffRes));

            sony2fuji::ImageData bandSrc(64, 64);
            for (int y = 0; y < 64; ++y)
                for (int x = 0; x < 64; ++x) {
                    const float fx = float(x) / 63.0f, fy = float(y) / 63.0f;
                    bandSrc.at(x, y) = {0.04f + 1.35f * fx, 0.05f + 0.95f * fy, 0.03f + 0.85f * (1.0f - fx * fy)};
                }
            auto prBand = pr;
            prBand.atmosphereSourceWidth = 32; prBand.atmosphereSourceHeight = 32;
            sony2fuji::ImageData cpuBandRef = bandSrc;
            sony2fuji::LocalMaskSavedWeights savedWB;
            sony2fuji::applyLocalMasks(cpuBandRef, crOpts, {}, nullptr, true, true, nullptr, false, &savedWB);
            for (auto& px : cpuBandRef.pixels) {
                const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
                px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
            }
            sony2fuji::DehazeAnalysis daB;
            const auto& activeDaB = sony2fuji::resolveDehazeAnalysis(cpuBandRef, nullptr, 32, 32, sony2fuji::ProcessingVersion::BasicV5, daB, sony2fuji::TargetGamut::sRGB);
            sony2fuji::applyLocalMasksPostLookDehazeV5(cpuBandRef, crOpts, activeDaB, {}, nullptr, &savedWB);
            for (auto& px : cpuBandRef.pixels) px = wholeLut.applyColor(px, srgbLut, sony2fuji::TargetGamut::sRGB);
            sony2fuji::applyLocalMasksPostLookContrastV5(cpuBandRef, crOpts, sony2fuji::TargetGamut::sRGB, {}, nullptr, &savedWB);

            sony2fuji::GlesPhotoRenderer bandRenderer;
            const size_t savedMaxSsbo = rawlabtest::glesVmConfig().maxSsboBytes;
            rawlabtest::glesVmConfig().maxSsboBytes = 40 * 1024u;
            sony2fuji::ImageData gBand;
            const bool okBand = bandRenderer.render(bandSrc, sony2fuji::ColorSpace::sRGB, prBand, 64, 64, 0u, gBand);
            rawlabtest::glesVmConfig().maxSsboBytes = savedMaxSsbo;
            const double diffBand = maxPixelDiff(gBand, cpuBandRef) * 255.0;
            checkPass(okBand && diffBand <= 1.0,
                "GLES 02i ColorRange Stage6 weight preservation (banded) diffCpuDN=" + std::to_string(diffBand));
        }

        // 03b GLES Tests: (1/2) autoMask Brush + dehaze/contrast (resident & banded, Ord & RAW);
        // (3) same-layer ColorRange sat=-1 + dehaze=+0.6; (6) 2-layer pixel-dependent ordering.
        {
            auto makeBrushMask = [](bool autoM, float dz, float ct) {
                sony2fuji::LocalMaskStackOptions opts;
                sony2fuji::LocalMaskLayer l;
                l.id = "b"; l.enabled = true; l.amount = 100.0f;
                sony2fuji::MaskComponent c;
                c.id = "bc"; c.kind = sony2fuji::MaskComponentKind::Brush;
                sony2fuji::BrushStroke st;
                st.radius = 0.25f; st.feather = 0.0f; st.flow = 100.0f; st.density = 100.0f; st.autoMask = autoM;
                st.points = {{0.5f, 0.5f}};
                c.brush.strokes = {st};
                l.components = {c};
                l.adjustments.dehaze = dz; l.adjustments.contrast = ct;
                opts.layers = {l};
                return opts;
            };
            for (bool displayIn : {true, false}) {
                sony2fuji::ImageData patch(64, 64);
                const float lv = displayIn ? 0.25f : 0.30f;
                std::fill(patch.pixels.begin(), patch.pixels.end(), sony2fuji::RGB{lv, lv, lv});
                sony2fuji::RenderParams pa{}, pp{};
                pa.processingVersion = pp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                pa.basicV3 = pp.basicV3 = true; pa.displayInput = pp.displayInput = displayIn;
                pa.intent = pp.intent = sony2fuji::RenderIntent::Final;
                pa.atmosphereSourceWidth = pp.atmosphereSourceWidth = 32;
                pa.atmosphereSourceHeight = pp.atmosphereSourceHeight = 32;
                pa.localMasks = makeBrushMask(true, 0.8f, 0.5f);
                pp.localMasks = makeBrushMask(false, 0.8f, 0.5f);
                sony2fuji::ImageData gResA, gResP, gBandA;
                const bool okRA = renderer.render(patch, sony2fuji::ColorSpace::sRGB, pa, 64, 64, 0u, gResA);
                const bool okRP = renderer.render(patch, sony2fuji::ColorSpace::sRGB, pp, 64, 64, 0u, gResP);
                sony2fuji::GlesPhotoRenderer bandR;
                const size_t savedCap = rawlabtest::glesVmConfig().maxSsboBytes;
                rawlabtest::glesVmConfig().maxSsboBytes = 40 * 1024u;
                const bool okBA = bandR.render(patch, sony2fuji::ColorSpace::sRGB, pa, 64, 64, 0u, gBandA);
                rawlabtest::glesVmConfig().maxSsboBytes = savedCap;
                const double dAuto = maxPixelDiff(gResA, gResP) * 255.0;
                const double dBand = maxPixelDiff(gBandA, gResA) * 255.0;
                checkPass(okRA && okRP && okBA && dAuto <= 1.0 && dBand <= 1.0,
                    std::string("GLES 03b autoMask brush ") + (displayIn ? "Ord" : "RAW") +
                    " autoVsPlainDN=" + std::to_string(dAuto) + " bandVsResDN=" + std::to_string(dBand));
            }
            // Same-layer blue sky ColorRange: sat=-1 + dehaze=+0.6
            {
                sony2fuji::ImageData sky(64, 64);
                for (int y = 0; y < 64; ++y)
                    for (int x = 0; x < 64; ++x)
                        sky.at(x, y) = (y < 4) ? sony2fuji::RGB{0.96f, 0.96f, 0.96f}
                            : ((y < 32) ? sony2fuji::RGB{0.10f, 0.30f, 0.78f} : sony2fuji::RGB{0.40f, 0.32f, 0.14f});
                sony2fuji::LocalMaskStackOptions lmBoth, lmSatOnly;
                sony2fuji::LocalMaskLayer l;
                l.id = "sky"; l.enabled = true; l.amount = 100.0f;
                sony2fuji::MaskComponent cr;
                cr.id = "c"; cr.kind = sony2fuji::MaskComponentKind::ColorRange;
                cr.colorRange = {215.0f, 0.61f, 0.89f, 60.0f, 50.0f, 60.0f, 60.0f};
                l.components = {cr};
                l.adjustments.saturation = -1.0f;
                lmSatOnly.layers = {l};
                l.adjustments.dehaze = 0.6f;
                lmBoth.layers = {l};
                sony2fuji::RenderParams pB{}, pS{};
                pB.processingVersion = pS.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                pB.basicV3 = pS.basicV3 = true; pB.displayInput = pS.displayInput = true;
                pB.intent = pS.intent = sony2fuji::RenderIntent::Final;
                pB.localMasks = lmBoth; pS.localMasks = lmSatOnly;
                sony2fuji::ImageData gB, gS;
                const bool okB = renderer.render(sky, sony2fuji::ColorSpace::sRGB, pB, 64, 64, 0u, gB);
                const bool okS = renderer.render(sky, sony2fuji::ColorSpace::sRGB, pS, 64, 64, 0u, gS);
                const double skyDelta = std::abs(gB.at(32, 8).b - gS.at(32, 8).b) * 255.0;
                const double gndDelta = std::abs(gB.at(32, 56).r - gS.at(32, 56).r) * 255.0;
                checkPass(okB && okS && skyDelta > 5.0 && gndDelta <= 0.1,
                    "GLES 03b same-layer ColorRange sat=-1 + dehaze=+0.6 skyDeltaDN=" +
                    std::to_string(skyDelta) + " gndDeltaDN=" + std::to_string(gndDelta));
            }
            // 2-layer pixel-dependent ordering (resident & banded): Layer 0 +2EV -> Layer 1 LuminanceRange [0.50, 1.0] + dehaze/contrast
            {
                sony2fuji::ImageData dark(64, 64);
                std::fill(dark.pixels.begin(), dark.pixels.end(), sony2fuji::RGB{0.073f, 0.073f, 0.073f});
                sony2fuji::LocalMaskStackOptions twoL, oneL;
                sony2fuji::LocalMaskLayer l0, l1;
                l0.id = "l0"; l0.enabled = true; l0.inverted = true; l0.amount = 100.0f;
                // Stage 6 non-exposure lift (since BasicV5 displayInput exposureEv runs in pre-Stage-6 DisplayV5ExpWb per 10b).
                l0.adjustments.toneCurve.mode = sony2fuji::ToneCurveMode::Custom;
                l0.adjustments.toneCurve.count = 3;
                l0.adjustments.toneCurve.points[0] = {0.0, 0.0};
                l0.adjustments.toneCurve.points[1] = {0.3, 0.75};
                l0.adjustments.toneCurve.points[2] = {1.0, 1.0};
                l0.adjustments.dehaze = 0.2f;
                l1.id = "l1"; l1.enabled = true; l1.amount = 100.0f;
                sony2fuji::MaskComponent lr;
                lr.id = "lr"; lr.kind = sony2fuji::MaskComponentKind::LuminanceRange;
                lr.luminanceRange = {0.50f, 1.0f, 0.02f, 0.0f};
                l1.components = {lr}; l1.adjustments.dehaze = 0.8f; l1.adjustments.contrast = 0.8f;
                oneL.layers = {l0}; twoL.layers = {l0, l1};
                sony2fuji::RenderParams p1{}, p2{};
                p1.processingVersion = p2.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                p1.basicV3 = p2.basicV3 = true; p1.displayInput = p2.displayInput = true;
                p1.intent = p2.intent = sony2fuji::RenderIntent::Final;
                p1.atmosphereSourceWidth = p2.atmosphereSourceWidth = 32;
                p1.atmosphereSourceHeight = p2.atmosphereSourceHeight = 32;
                p1.localMasks = oneL; p2.localMasks = twoL;
                sony2fuji::ImageData g1, g2, g2Band;
                const bool ok1 = renderer.render(dark, sony2fuji::ColorSpace::sRGB, p1, 64, 64, 0u, g1);
                const bool ok2 = renderer.render(dark, sony2fuji::ColorSpace::sRGB, p2, 64, 64, 0u, g2);
                sony2fuji::GlesPhotoRenderer bandR;
                const size_t savedCap = rawlabtest::glesVmConfig().maxSsboBytes;
                rawlabtest::glesVmConfig().maxSsboBytes = 40 * 1024u;
                const bool ok2B = bandR.render(dark, sony2fuji::ColorSpace::sRGB, p2, 64, 64, 0u, g2Band);
                rawlabtest::glesVmConfig().maxSsboBytes = savedCap;
                const double l1Effect = maxPixelDiff(g1, g2) * 255.0;
                const double bandDiff = maxPixelDiff(g2, g2Band) * 255.0;
                checkPass(ok1 && ok2 && ok2B && l1Effect > 5.0 && bandDiff <= 1.0,
                    "GLES 03b 2-layer pixel-dependent ordering l1EffectDN=" + std::to_string(l1Effect) +
                    " bandVsResDN=" + std::to_string(bandDiff));
            }
            // 04-1: BasicV5 vibrance GLES (resident + banded, sRGB + DisplayP3, Ord + RAW, + mask contrast split) & D3D11 static check.
            {
                sony2fuji::ImageData vImg(64, 48);
                for (int y = 0; y < 48; ++y)
                    for (int x = 0; x < 64; ++x)
                        vImg.at(x, y) = sony2fuji::RGB{
                            0.05f + 0.90f * (float(x) / 63.0f),
                            0.05f + 0.85f * (float(y) / 47.0f),
                            0.05f + 0.85f * (1.0f - 0.5f * (float(x) / 63.0f + float(y) / 47.0f))};
                for (bool displayIn : {true, false}) {
                    for (sony2fuji::ExportColorSpace ecs : {sony2fuji::ExportColorSpace::sRGB, sony2fuji::ExportColorSpace::DisplayP3}) {
                        for (float vib : {-1.0f, -0.5f, 0.5f, 1.0f}) {
                            sony2fuji::RenderParams rp{};
                            rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                            rp.basicV3 = true; rp.displayInput = displayIn; rp.exportColorSpace = ecs;
                            rp.toneControls.vibrance = vib; rp.intent = sony2fuji::RenderIntent::Final;
                            const bool withMaskC = (displayIn && ecs == sony2fuji::ExportColorSpace::sRGB && vib == 0.5f);
                            if (withMaskC) {
                                sony2fuji::LocalMaskLayer l; l.id = "mc"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
                                l.adjustments.contrast = 0.4f;
                                rp.localMasks.layers = {l};
                            }
                            sony2fuji::ImageData gRes;
                            const bool okR = renderer.render(vImg, sony2fuji::ColorSpace::sRGB, rp, 64, 48, 0u, gRes);
                            const auto tg = sony2fuji::targetGamutFromExportColorSpace(ecs);
                            sony2fuji::ImageData cpuOut = vImg;
                            for (auto& px : cpuOut.pixels) {
                                const auto linTgt = (tg == sony2fuji::TargetGamut::sRGB) ? px
                                    : sony2fuji::applyGamutMat3(px, sony2fuji::srgbToTargetMatrix(tg));
                                if (displayIn) {
                                    px = {sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, linTgt.r)),
                                          sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, linTgt.g)),
                                          sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, linTgt.b))};
                                } else {
                                    const auto c = sony2fuji::compressSceneGamut(linTgt, tg);
                                    px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
                                }
                                if (withMaskC) px = sony2fuji::basicContrastV5Color(px, 0.4f, tg);
                                px = sony2fuji::basicVibranceV5(px, vib, tg);
                            }
                            const bool okC = true;
                            const double diffDn = maxPixelDiff(gRes, cpuOut) * 255.0;
                            checkPass(okR && okC && diffDn <= 1.0,
                                std::string("GLES 04-1 BasicV5 vibrance ") + (displayIn ? "Ord" : "RAW") +
                                " ecs=" + std::to_string(int(ecs)) + " vib=" + std::to_string(vib) +
                                " maskC=" + std::to_string(int(withMaskC)) + " diffDN=" + std::to_string(diffDn));
                            if (withMaskC) {
                                sony2fuji::GlesPhotoRenderer bandR;
                                const size_t savedCap = rawlabtest::glesVmConfig().maxSsboBytes;
                                rawlabtest::glesVmConfig().maxSsboBytes = 40 * 1024u;
                                sony2fuji::ImageData gBand;
                                const bool okB = bandR.render(vImg, sony2fuji::ColorSpace::sRGB, rp, 64, 48, 0u, gBand);
                                rawlabtest::glesVmConfig().maxSsboBytes = savedCap;
                                const double bDiff = maxPixelDiff(gBand, cpuOut) * 255.0;
                                checkPass(okB && bDiff <= 1.0,
                                    "GLES 04-1 BasicV5 vibrance+maskContrast banded diffDN=" + std::to_string(bDiff));
                            }
                        }
                    }
                }
                const bool d3dVibOk =
                    sony2fuji::kD3DPhotoShader.find("tcBasicVibranceV5(pixel,toneControls.z,vibranceV5A,vibranceV5B,targetGamut)") != std::string::npos &&
                    sony2fuji::kD3DPhotoShader.find("float4 vibranceV5A;") != std::string::npos &&
                    sony2fuji::kD3DPhotoShader.find("float4 vibranceV5B;") != std::string::npos;
                checkPass(d3dVibOk, "D3D11 shader contains BasicV5 vibrance cbuffer and call site");
            }
            // 04a: GLES Preview downscale with ONLY BasicV5 mask contrast must NOT earlyResize and must match CPU <= 1 DN.
            {
                const int sw = 64, sh = 48, dw = 32, dh = 24;
                sony2fuji::ImageData stripe(sw, sh);
                for (int y = 0; y < sh; ++y)
                    for (int x = 0; x < sw; ++x) {
                        const float v = ((x + y) & 1) ? 0.85f : 0.02f;
                        stripe.at(x, y) = {v, v, v};
                    }
                sony2fuji::RenderParams rp{};
                rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                rp.basicV3 = true; rp.displayInput = true;
                rp.intent = sony2fuji::RenderIntent::Preview;
                sony2fuji::LocalMaskLayer l; l.id = "mc"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
                l.adjustments.contrast = 1.0f;
                rp.localMasks.layers = {l};
                sony2fuji::ImageData gOut;
                const bool okG = renderer.render(stripe, sony2fuji::ColorSpace::sRGB, rp, dw, dh, 0u, gOut);
                const auto rep = renderer.lastExecutionReport();
                // CPU reference: full-res sRGB encode + BasicContrastV5, then bilinear resize to dw x dh.
                sony2fuji::ImageData fullCpu = stripe;
                for (auto& px : fullCpu.pixels) {
                    px = {sony2fuji::encodeSrgbWorkingTrc(px.r), sony2fuji::encodeSrgbWorkingTrc(px.g), sony2fuji::encodeSrgbWorkingTrc(px.b)};
                    px = sony2fuji::basicContrastV5Color(px, 1.0f, sony2fuji::TargetGamut::sRGB);
                }
                const auto cpuOut = sony2fuji::resizeAreaOrBilinearCpu(fullCpu.pixels.data(), sw, sh, uint32_t(dw), uint32_t(dh));
                const double diffDn = maxPixelDiff(gOut, cpuOut) * 255.0;
                checkPass(okG && diffDn <= 1.0 && rep.workWidth == uint32_t(sw) && rep.workHeight == uint32_t(sh),
                    "GLES 04a Preview downscale mask-contrast-only disables earlyResize work=" +
                    std::to_string(rep.workWidth) + "x" + std::to_string(rep.workHeight) +
                    " diffCpuDN=" + std::to_string(diffDn));
            }
        }

        // 04-2: BasicV5 texture CPU vs GLES (resident + banded, sRGB + DisplayP3, Ord + RAW,
        // whole + 100% mask + ColorRange Stage 6 saved weights) + D3D11 static check.
        {
            const uint32_t tw = 96, th = 64;
            sony2fuji::ImageData tImg(static_cast<int>(tw), static_cast<int>(th));
            for (uint32_t y = 0; y < th; ++y) {
                for (uint32_t x = 0; x < tw; ++x) {
                    const float stripe = ((x % 6u) < 3u) ? 0.14f : -0.14f;
                    const float base = (y < th / 2u) ? 0.35f : 0.25f;
                    const float r = std::clamp((y < th / 2u ? 0.22f : 0.65f) + stripe, 0.02f, 0.95f);
                    const float g = std::clamp(base + 0.8f * stripe, 0.02f, 0.95f);
                    const float b = std::clamp((y < th / 2u ? 0.72f : 0.18f) + 0.5f * stripe, 0.02f, 0.95f);
                    tImg.at(static_cast<int>(x), static_cast<int>(y)) = {r, g, b};
                }
            }
            auto makeFullTexMask = [](float tv) {
                sony2fuji::LocalMaskStackOptions ms;
                sony2fuji::LocalMaskLayer l; l.id = "t"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
                l.adjustments.texture = tv;
                ms.layers = {l};
                return ms;
            };
            auto runCpuTex = [&](const sony2fuji::ImageData& src, bool rawInput, sony2fuji::ExportColorSpace ecs,
                                 float wholeTex, const sony2fuji::LocalMaskStackOptions& masks) {
                const auto tg = sony2fuji::targetGamutFromExportColorSpace(ecs);
                sony2fuji::ImageData img = src;
                sony2fuji::LocalMaskSavedWeights sw;
                if (masks.active()) {
                    sony2fuji::applyLocalMasks(img, masks, {}, nullptr, true, true, nullptr, !rawInput,
                        sony2fuji::localMasksPostLookV5ReadsColor(sony2fuji::ProcessingVersion::BasicV5, masks) ? &sw : nullptr);
                }
                for (auto& px : img.pixels) {
                    if (rawInput) {
                        px = sony2fuji::neutralDisplayFromLinearSrgb(px, true, tg);
                    } else {
                        const auto lt = (tg == sony2fuji::TargetGamut::sRGB) ? px
                            : sony2fuji::applyGamutMat3(px, sony2fuji::srgbToTargetMatrix(tg));
                        px = {sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.r)),
                              sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.g)),
                              sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.b))};
                    }
                }
                if (wholeTex != 0.0f) sony2fuji::applyTextureV5(img, wholeTex, src.width, src.height, {}, tg, nullptr);
                if (sony2fuji::localMasksNeedBasicV5Texture(sony2fuji::ProcessingVersion::BasicV5, masks)) {
                    sony2fuji::applyLocalMasksPostLookTextureV5(img, masks, src.width, src.height, tg, {}, nullptr,
                        sw.empty() ? nullptr : &sw, nullptr);
                }
                return img;
            };
            for (bool rawInput : {false, true}) {
                for (sony2fuji::ExportColorSpace ecs : {sony2fuji::ExportColorSpace::sRGB, sony2fuji::ExportColorSpace::DisplayP3}) {
                    for (float tv : {-0.5f, 0.5f, 1.0f}) {
                        sony2fuji::GlesPhotoRenderer gr;
                        sony2fuji::RenderParams rpW{};
                        rpW.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        rpW.basicV3 = true; rpW.displayInput = !rawInput;
                        rpW.inputType = rawInput ? sony2fuji::RenderInputType::Raw : sony2fuji::RenderInputType::DisplayBuffer;
                        rpW.exportColorSpace = ecs; rpW.atmosphere.texture = tv;
                        sony2fuji::ImageData gW, gM;
                        const bool okW = gr.render(tImg, sony2fuji::ColorSpace::sRGB, rpW, tw, th, 0u, gW);
                        const auto cW = runCpuTex(tImg, rawInput, ecs, tv, {});
                        sony2fuji::RenderParams rpM = rpW;
                        rpM.atmosphere.texture = 0.0f; rpM.localMasks = makeFullTexMask(tv);
                        const bool okM = gr.render(tImg, sony2fuji::ColorSpace::sRGB, rpM, tw, th, 0u, gM);
                        const auto cM = runCpuTex(tImg, rawInput, ecs, 0.0f, rpM.localMasks);
                        const double dW = maxPixelDiff(gW, cW) * 255.0;
                        const double dM = maxPixelDiff(gM, cM) * 255.0;
                        const double dMW = maxPixelDiff(gM, gW) * 255.0;
                        checkPass(okW && okM && dW <= 1.0 && dM <= 1.0 && dMW <= 2.0,
                            std::string("GLES 04-2 BasicV5 texture ") + (rawInput ? "RAW" : "Ord") +
                            " ecs=" + std::to_string(int(ecs)) + " t=" + std::to_string(tv) +
                            " dWholeDN=" + std::to_string(dW) + " dMaskDN=" + std::to_string(dM) +
                            " dMaskVsWholeDN=" + std::to_string(dMW));
                    }
                }
            }
            // ColorRange + Stage 6 sat=-1 + Stage 8 texture (03b saved weight preservation) in Resident & Banded.
            {
                sony2fuji::LocalMaskStackOptions crMasks;
                sony2fuji::LocalMaskLayer l; l.id = "cr"; l.enabled = true; l.amount = 100.0f;
                sony2fuji::MaskComponent c; c.id = "c"; c.kind = sony2fuji::MaskComponentKind::ColorRange;
                c.colorRange = {215.0f, 0.61f, 0.89f, 60.0f, 50.0f, 60.0f, 60.0f};
                l.components = {c};
                l.adjustments.saturation = -1.0f; l.adjustments.texture = 0.9f;
                crMasks.layers = {l};
                sony2fuji::RenderParams rp{};
                rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                rp.basicV3 = true; rp.displayInput = true;
                rp.localMasks = crMasks;
                const auto cRef = runCpuTex(tImg, false, sony2fuji::ExportColorSpace::sRGB, 0.0f, crMasks);
                sony2fuji::GlesPhotoRenderer gRes;
                sony2fuji::ImageData oRes;
                const bool okRes = gRes.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 0u, oRes);
                const double dRes = maxPixelDiff(oRes, cRef) * 255.0;
                // Multi-band test (64x160 = 122.9 KB > 100 KB SSBO cap, halo=44 -> forces genuine multi-band split).
                const uint32_t bw = 64, bh = 160;
                sony2fuji::ImageData bImg(static_cast<int>(bw), static_cast<int>(bh));
                for (uint32_t y = 0; y < bh; ++y)
                    for (uint32_t x = 0; x < bw; ++x)
                        bImg.at(static_cast<int>(x), static_cast<int>(y)) = tImg.at(static_cast<int>(x % tw), static_cast<int>(y % th));
                const auto cRefBand = runCpuTex(bImg, false, sony2fuji::ExportColorSpace::sRGB, 0.0f, crMasks);
                const auto cRefBandW = runCpuTex(bImg, false, sony2fuji::ExportColorSpace::sRGB, 0.9f, {});
                sony2fuji::GlesPhotoRenderer gBand;
                const size_t savedCap = rawlabtest::glesVmConfig().maxSsboBytes;
                rawlabtest::glesVmConfig().maxSsboBytes = 100u * 1024u;
                sony2fuji::ImageData oBand, oBandW;
                const bool okBand = gBand.render(bImg, sony2fuji::ColorSpace::sRGB, rp, bw, bh, 0u, oBand);
                const auto repBandM = gBand.lastExecutionReport();
                sony2fuji::RenderParams rpW = rp; rpW.localMasks = {}; rpW.atmosphere.texture = 0.9f;
                const bool okBandW = gBand.render(bImg, sony2fuji::ColorSpace::sRGB, rpW, bw, bh, 0u, oBandW);
                const auto repBandW = gBand.lastExecutionReport();
                rawlabtest::glesVmConfig().maxSsboBytes = savedCap;
                const double dBand = maxPixelDiff(oBand, cRefBand) * 255.0;
                const double dBandW = maxPixelDiff(oBandW, cRefBandW) * 255.0;
                checkPass(okRes && okBand && okBandW &&
                          repBandM.tier == sony2fuji::GpuExecutionTier::Banded &&
                          repBandW.tier == sony2fuji::GpuExecutionTier::Banded &&
                          dRes <= 1.0 && dBand <= 1.0 && dBandW <= 1.0,
                    "GLES 04-2 BasicV5 texture ColorRange+Banded dResDN=" + std::to_string(dRes) +
                    " dBandMaskDN=" + std::to_string(dBand) + " dBandWholeDN=" + std::to_string(dBandW));
                // 两层都带预存权重时，同一段里连续写同一个权重缓冲，中间没有读回：不能覆盖显卡可能还在读的数据。
                auto warm = l;
                warm.id = "warm"; warm.components[0].colorRange.srcHue = 20.0f; warm.adjustments.texture = -0.6f;
                rp.localMasks.layers.push_back(warm);
                const auto cRefTwo = runCpuTex(bImg, false, sony2fuji::ExportColorSpace::sRGB, 0.0f, rp.localMasks);
                sony2fuji::ImageData oTwo;
                rawlabtest::glesVmConfig().maxSsboBytes = 100u * 1024u;
                rawlabtest::glesVmStats().resetCounters();
                const bool okTwo = gBand.render(bImg, sony2fuji::ColorSpace::sRGB, rp, bw, bh, 0u, oTwo);
                const size_t overwrites = rawlabtest::glesVmStats().ssboInFlightOverwrites;
                rawlabtest::glesVmConfig().maxSsboBytes = savedCap;
                const double dTwo = maxPixelDiff(oTwo, cRefTwo) * 255.0;
                checkPass(okTwo && gBand.lastExecutionReport().tier == sony2fuji::GpuExecutionTier::Banded &&
                          overwrites == 0 && dTwo <= 1.0,
                    "GLES banded texture with two saved-weight masks dDN=" + std::to_string(dTwo) +
                    " in-flight overwrites=" + std::to_string(overwrites));
            }
            // D3D11 static HLSL & struct layout verification for BasicV5 texture.
            {
                const bool hasSpatial = sony2fuji::kD3DSpatialShader.find("spTextureV5ApplyPixel") != std::string::npos &&
                                        sony2fuji::kD3DSpatialShader.find("st == 9u") != std::string::npos;
                const bool hasAtmo = sony2fuji::kD3DAtmoShader.find("atmoTexV5Downsample") != std::string::npos &&
                                     sony2fuji::kD3DAtmoShader.find("atmoTexV5BoxH") != std::string::npos &&
                                     sony2fuji::kD3DAtmoShader.find("atmoTexV5VarPrepV") != std::string::npos &&
                                     sony2fuji::kD3DAtmoShader.find("atmoTexV5FinalH") != std::string::npos &&
                                     sony2fuji::kD3DAtmoShader.find("atmoTexV5FinalV") != std::string::npos;
                const bool hasMask = sony2fuji::kD3DLocalMaskShader.find("lmApplyLayerTextureV5") != std::string::npos &&
                                     sony2fuji::kD3DLocalMaskShader.find("passMode == 10u") != std::string::npos;
                checkPass(hasSpatial && hasAtmo && hasMask,
                    "D3D11 shaders contain BasicV5 texture spatial/atmo/local-mask kernels and passMode 10u");
            }
            // 04b F1 GPU (GLES): sequentially vary exposure, contrast, saturation, clarity, dehaze,
            // mask exposure, mask selection, crop (roiMap + geometry), and exportColorSpace -> each matches fresh <= 1 DN.
            {
                sony2fuji::GlesPhotoRenderer persistent;
                sony2fuji::RenderParams rp{};
                rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                rp.basicV3 = true; rp.displayInput = true;
                rp.intent = sony2fuji::RenderIntent::Preview;
                rp.atmosphere.texture = 0.8f;

                auto verifyGlesStep = [&](const char* label, uint32_t outW, uint32_t outH) {
                    sony2fuji::GlesPhotoRenderer fresh;
                    sony2fuji::ImageData oPers, oFresh;
                    const bool ok = persistent.render(tImg, sony2fuji::ColorSpace::sRGB, rp, outW, outH, 0u, oPers) &&
                                    fresh.render(tImg, sony2fuji::ColorSpace::sRGB, rp, outW, outH, 0u, oFresh);
                    const double dn = ok ? (maxPixelDiff(oPers, oFresh) * 255.0) : 999.0;
                    checkPass(ok && dn <= 1.0, std::string("04b F1 GLES ") + label + " maxDn=" + std::to_string(dn));
                };

                verifyGlesStep("base", tw, th);
                rp.exposureEV = 0.7f; verifyGlesStep("exposure", tw, th);
                rp.contrast = 1.35f; verifyGlesStep("contrast", tw, th);
                rp.saturation = 1.35f; verifyGlesStep("saturation", tw, th);
                rp.atmosphere.clarity = 0.6f; verifyGlesStep("clarity", tw, th);
                rp.atmosphere.dehaze = 0.5f; verifyGlesStep("dehaze", tw, th);
                sony2fuji::LocalMaskLayer ml; ml.id = "m1"; ml.enabled = true; ml.amount = 100.0f;
                sony2fuji::MaskComponent mc; mc.id = "c1"; mc.kind = sony2fuji::MaskComponentKind::RadialGradient;
                mc.radial = {{0.30f, 0.40f}, 0.25f, 0.25f, 0.0f, 20.0f, 50.0f};
                ml.components = {mc}; ml.adjustments.exposureEv = 0.8f;
                rp.localMasks.layers = {ml}; verifyGlesStep("mask_exposure", tw, th);
                rp.localMasks.layers[0].components[0].radial.center = {0.70f, 0.60f}; verifyGlesStep("mask_selection", tw, th);
                rp.roiMap = {96, 72, 12.0, 9.0, 64.0, 48.0}; verifyGlesStep("crop_roi", tw, th);
                rp.roiMap = {};
                rp.applyGeometryOnGpu = true;
                rp.geometry.crop_x = 0.1f; rp.geometry.crop_y = 0.1f; rp.geometry.crop_width = 0.75f; rp.geometry.crop_height = 0.75f;
                verifyGlesStep("crop_geometry", 48, 36);
                rp.applyGeometryOnGpu = false; rp.geometry = {};
                rp.exportColorSpace = sony2fuji::ExportColorSpace::DisplayP3; verifyGlesStep("export_p3", tw, th);
                rp.exportColorSpace = sony2fuji::ExportColorSpace::AdobeRGB; verifyGlesStep("export_adobergb", tw, th);
            }
            // 04b F2 GPU (GLES): whole-texture drag alone, mask-texture drag alone, and mask-texture drag with clarity != 0
            // build texV5Field exactly ONCE across two consecutive Preview frames (Ordinary rev=0 and RAW rev=901).
            {
                for (bool rawInput : {false, true}) {
                    const uint64_t rev = rawInput ? 901u : 0u;
                    const char* kind = rawInput ? "RAW" : "Ordinary";
                    auto makeBase = [&]() {
                        sony2fuji::RenderParams rp{};
                        rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        rp.basicV3 = true; rp.displayInput = !rawInput;
                        rp.intent = sony2fuji::RenderIntent::Preview;
                        return rp;
                    };
                    // 1) Whole texture drag alone
                    {
                        sony2fuji::GlesPhotoRenderer g;
                        sony2fuji::ImageData o1, o2;
                        auto rp1 = makeBase(); rp1.atmosphere.texture = 0.4f;
                        auto rp2 = makeBase(); rp2.atmosphere.texture = 0.8f;
                        checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp1, tw, th, rev, o1) &&
                                  g.render(tImg, sony2fuji::ColorSpace::sRGB, rp2, tw, th, rev, o2) &&
                                  g.textureV5FieldBuilds() == 1 && maxPixelDiff(o1, o2) > 1e-3,
                            std::string("04b F2 GLES ") + kind + " whole-texture drag builds=" + std::to_string(g.textureV5FieldBuilds()));
                    }
                    // 2) Mask texture drag alone
                    {
                        sony2fuji::GlesPhotoRenderer g;
                        sony2fuji::ImageData o1, o2;
                        auto rp1 = makeBase(); rp1.localMasks = makeFullTexMask(0.4f);
                        auto rp2 = makeBase(); rp2.localMasks = makeFullTexMask(0.8f);
                        checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp1, tw, th, rev, o1) &&
                                  g.render(tImg, sony2fuji::ColorSpace::sRGB, rp2, tw, th, rev, o2) &&
                                  g.textureV5FieldBuilds() == 1 && maxPixelDiff(o1, o2) > 1e-3,
                            std::string("04b F2 GLES ") + kind + " mask-texture drag builds=" + std::to_string(g.textureV5FieldBuilds()));
                    }
                    // 3) Mask texture drag with clarity != 0
                    {
                        sony2fuji::GlesPhotoRenderer g;
                        sony2fuji::ClarityField clCache{};
                        sony2fuji::ImageData o1, o2;
                        auto rp1 = makeBase(); rp1.atmosphere.clarity = 0.5f; rp1.localMasks = makeFullTexMask(0.4f); rp1.clarityCache = &clCache;
                        auto rp2 = makeBase(); rp2.atmosphere.clarity = 0.5f; rp2.localMasks = makeFullTexMask(0.8f); rp2.clarityCache = &clCache;
                        checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp1, tw, th, rev, o1) &&
                                  g.render(tImg, sony2fuji::ColorSpace::sRGB, rp2, tw, th, rev, o2) &&
                                  g.textureV5FieldBuilds() == 1 && clCache.builds == 1 && maxPixelDiff(o1, o2) > 1e-3,
                            std::string("04b F2 GLES ") + kind + " clarity+mask-texture drag texBuilds=" +
                            std::to_string(g.textureV5FieldBuilds()) + " clarityBuilds=" + std::to_string(clCache.builds));
                    }
                }
            }
            // 05/0.5 GLES: same heap address with modified precomputedDehaze/precomputedClarity content must invalidate
            // clarityKey / texKey; zero fingerprint must disable caching for that frame.
            {
                sony2fuji::ImageData altImg(static_cast<int>(tw), static_cast<int>(th));
                for (uint32_t y = 0; y < th; ++y) {
                    for (uint32_t x = 0; x < tw; ++x) {
                        const float u = static_cast<float>(x) / static_cast<float>(tw - 1);
                        const float v = static_cast<float>(y) / static_cast<float>(th - 1);
                        altImg.pixels[size_t(y) * tw + x] = sony2fuji::RGB(0.8f - 0.5f * u, 0.7f - 0.4f * v, 0.15f + 0.6f * v);
                    }
                }
                sony2fuji::GlesPhotoRenderer g;
                auto preDehaze = std::make_shared<sony2fuji::DehazeAnalysis>(
                    sony2fuji::buildDehazeAnalysis(tImg, static_cast<int>(tw), static_cast<int>(th), sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB));
                auto preClarity = std::make_shared<sony2fuji::ClarityField>(
                    sony2fuji::buildClarityField(tImg, static_cast<int>(tw), static_cast<int>(th), sony2fuji::ProcessingVersion::BasicV5));
                sony2fuji::RenderParams rp{};
                rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                rp.basicV3 = true; rp.displayInput = true;
                rp.intent = sony2fuji::RenderIntent::Preview;
                rp.atmosphere.dehaze = 0.6f; rp.atmosphere.clarity = 0.5f; rp.atmosphere.texture = 0.6f;
                rp.precomputedDehaze = preDehaze; rp.precomputedClarity = preClarity;
                sony2fuji::ImageData o1, o2, oRef;
                const void* const dAddr = preDehaze.get();
                const void* const cAddr = preClarity.get();
                checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 888u, o1) && g.textureV5FieldBuilds() == 1,
                    "05/0.5 GLES precomputed initial build");
                *preDehaze = sony2fuji::buildDehazeAnalysis(altImg, static_cast<int>(tw), static_cast<int>(th), sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB);
                preDehaze->builds = 2;
                *preClarity = sony2fuji::buildClarityField(altImg, static_cast<int>(tw), static_cast<int>(th), sony2fuji::ProcessingVersion::BasicV5);
                preClarity->builds = 2;
                checkPass(preDehaze.get() == dAddr && preClarity.get() == cAddr, "05/0.5 GLES same heap address");
                checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 888u, o2) && g.textureV5FieldBuilds() == 2,
                    "05/0.5 GLES same-address content change must rebuild texV5Field");
                sony2fuji::GlesPhotoRenderer fresh;
                checkPass(fresh.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 888u, oRef) && maxPixelDiff(o2, oRef) < 1e-4,
                    "05/0.5 GLES same-address rebuild matches fresh renderer");
                preClarity->fingerprint = 0;
                sony2fuji::ImageData o3, o4;
                checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 888u, o3) &&
                          g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 888u, o4) &&
                          g.textureV5FieldBuilds() == 4,
                    "05/0.5 GLES zero precomputedClarity fingerprint disables cache");
            }
            // 07 BasicV5 clarity: Ordinary & RAW × sRGB & DisplayP3 × ±0.5/±1.0,
            // whole/100% mask/whole+mask/2-layer mask (Resident & Banded), cache hit/invalidation, D3D11 static check.
            {
                auto runCpuClarity = [&](const sony2fuji::ImageData& in, bool isRaw, sony2fuji::ExportColorSpace ecs,
                                         float wholeCl, const sony2fuji::LocalMaskStackOptions& lm) {
                    const sony2fuji::TargetGamut tg = sony2fuji::targetGamutFromExportColorSpace(ecs);
                    sony2fuji::ImageData cur = in;
                    sony2fuji::LocalMaskSavedWeights savedW;
                    if (!lm.layers.empty()) {
                        sony2fuji::applyLocalMasks(cur, lm, sony2fuji::SubRectMap{}, nullptr, true, true, nullptr, !isRaw, &savedW);
                    }
                    for (auto& px : cur.pixels) {
                        if (isRaw) {
                            px = sony2fuji::neutralDisplayFromLinearSrgb(px, true, tg);
                        } else {
                            const auto lt = (tg == sony2fuji::TargetGamut::sRGB) ? px
                                : sony2fuji::applyGamutMat3(px, sony2fuji::srgbToTargetMatrix(tg));
                            px = {sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.r)),
                                  sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.g)),
                                  sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.b))};
                        }
                    }
                    if (wholeCl != 0.0f) {
                        sony2fuji::applyClarity(cur, wholeCl, cur.width, cur.height, sony2fuji::ProcessingVersion::BasicV5, tg);
                    }
                    if (sony2fuji::localMasksNeedBasicV5Clarity(sony2fuji::ProcessingVersion::BasicV5, lm)) {
                        const auto f = sony2fuji::buildClarityField(cur, cur.width, cur.height, sony2fuji::ProcessingVersion::BasicV5, tg);
                        sony2fuji::applyLocalMasksPostLookClarityV5(cur, lm, f, {}, nullptr, &savedW);
                    }
                    return cur;
                };
                auto makeClMask = [](float cl) {
                    sony2fuji::LocalMaskStackOptions lm;
                    sony2fuji::LocalMaskLayer l; l.id = "mCl"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
                    l.adjustments.clarity = cl; lm.layers.push_back(l);
                    return lm;
                };
                for (bool isRaw : {false, true}) {
                    for (auto ecs : {sony2fuji::ExportColorSpace::sRGB, sony2fuji::ExportColorSpace::DisplayP3}) {
                        for (float amt : {-1.0f, -0.5f, 0.5f, 1.0f}) {
                            sony2fuji::RenderParams rw{}, rm{};
                            rw.processingVersion = rm.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                            rw.basicV3 = rm.basicV3 = true;
                            rw.displayInput = rm.displayInput = !isRaw;
                            rw.exportColorSpace = rm.exportColorSpace = ecs;
                            rw.atmosphere.clarity = amt;
                            rm.localMasks = makeClMask(amt);
                            sony2fuji::GlesPhotoRenderer g;
                            sony2fuji::ImageData ow, om;
                            const bool okW = g.render(tImg, sony2fuji::ColorSpace::sRGB, rw, tw, th, 0u, ow);
                            const bool okM = g.render(tImg, sony2fuji::ColorSpace::sRGB, rm, tw, th, 0u, om);
                            const auto cw = runCpuClarity(tImg, isRaw, ecs, amt, {});
                            const auto cm = runCpuClarity(tImg, isRaw, ecs, 0.0f, rm.localMasks);
                            const double dW = maxPixelDiff(ow, cw) * 255.0;
                            const double dM = maxPixelDiff(om, cm) * 255.0;
                            const double dMW = maxPixelDiff(om, ow) * 255.0;
                            checkPass(okW && okM && dW <= 1.0 && dM <= 1.0 && dMW <= 1.0,
                                std::string("GLES 07 BasicV5 clarity ") + (isRaw ? "RAW" : "Ord") +
                                " ecs=" + std::to_string(int(ecs)) + " cl=" + std::to_string(amt) +
                                " dW=" + std::to_string(dW) + " dM=" + std::to_string(dM) + " dMW=" + std::to_string(dMW));
                        }
                    }
                }
                // Whole + 2-layer masks (ColorRange Stage 6 sat=-1 + Stage 8 clarity=+0.8 + Radial clarity=-0.5), Resident & Banded.
                {
                    sony2fuji::LocalMaskStackOptions lm;
                    sony2fuji::LocalMaskLayer l1; l1.id = "cr"; l1.enabled = true; l1.amount = 100.0f;
                    sony2fuji::MaskComponent c1; c1.id = "c1"; c1.kind = sony2fuji::MaskComponentKind::ColorRange;
                    c1.colorRange = {205.0f, 0.55f, 0.50f, 65.0f, 50.0f, 50.0f, 50.0f};
                    l1.components = {c1}; l1.adjustments.saturation = -1.0f; l1.adjustments.clarity = 0.8f;
                    sony2fuji::LocalMaskLayer l2; l2.id = "rad"; l2.enabled = true; l2.amount = 100.0f;
                    sony2fuji::MaskComponent c2; c2.id = "c2"; c2.kind = sony2fuji::MaskComponentKind::RadialGradient;
                    c2.radial = {{0.5f, 0.5f}, 0.35f, 0.35f, 0.0f, 30.0f, 50.0f};
                    l2.components = {c2}; l2.adjustments.clarity = -0.5f;
                    lm.layers = {l1, l2};
                    sony2fuji::RenderParams rp{};
                    rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    rp.basicV3 = true; rp.displayInput = true;
                    rp.atmosphere.clarity = 0.5f; rp.localMasks = lm;
                    const auto cRef = runCpuClarity(tImg, false, sony2fuji::ExportColorSpace::sRGB, 0.5f, lm);
                    sony2fuji::GlesPhotoRenderer gRes, gBand;
                    sony2fuji::ImageData oRes, oBand;
                    const bool okRes = gRes.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 0u, oRes);
                    // 32x448 (>384 long edge): image=168 KB > 144 KB cap -> genuine multi-band, clarity field 27x384=121.5 KB <= 144 KB.
                    const uint32_t bw = 32, bh = 448;
                    sony2fuji::ImageData bImg(static_cast<int>(bw), static_cast<int>(bh));
                    for (uint32_t y = 0; y < bh; ++y)
                        for (uint32_t x = 0; x < bw; ++x)
                            bImg.at(static_cast<int>(x), static_cast<int>(y)) = tImg.at(static_cast<int>(x % tw), static_cast<int>(y % th));
                    const auto cRefBand = runCpuClarity(bImg, false, sony2fuji::ExportColorSpace::sRGB, 0.5f, lm);
                    const size_t savedCap = rawlabtest::glesVmConfig().maxSsboBytes;
                    rawlabtest::glesVmConfig().maxSsboBytes = 144u * 1024u;
                    sony2fuji::RenderParams rpBand = rp;
                    rpBand.atmosphereSourceWidth = 32; rpBand.atmosphereSourceHeight = 32;
                    const bool okBand = gBand.render(bImg, sony2fuji::ColorSpace::sRGB, rpBand, bw, bh, 0u, oBand);
                    const auto repBand = gBand.lastExecutionReport();
                    rawlabtest::glesVmConfig().maxSsboBytes = savedCap;
                    const double dRes = maxPixelDiff(oRes, cRef) * 255.0;
                    const double dBand = maxPixelDiff(oBand, cRefBand) * 255.0;
                    checkPass(okRes && okBand && repBand.tier == sony2fuji::GpuExecutionTier::Banded && dRes <= 1.0 && dBand <= 1.0,
                        "GLES 07 BasicV5 clarity whole+2-layer masks dRes=" + std::to_string(dRes) +
                        " dBand=" + std::to_string(dBand));
                }
                // GLES clarity cache hit on drag (builds == 1) and rebuild on exposure / gamut / version change.
                {
                    sony2fuji::GlesPhotoRenderer g;
                    sony2fuji::ClarityField cache;
                    sony2fuji::RenderParams rp{};
                    rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    rp.basicV3 = true; rp.displayInput = true;
                    rp.intent = sony2fuji::RenderIntent::Preview;
                    rp.atmosphere.clarity = 0.4f;
                    rp.clarityCache = &cache;
                    sony2fuji::ImageData o1, o2, o3, o4;
                    checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 901u, o1) && cache.builds == 1,
                        "GLES 07 clarity cache initial build=1");
                    rp.atmosphere.clarity = -0.8f;
                    checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 901u, o2) && cache.builds == 1 && maxPixelDiff(o1, o2) > 1e-3,
                        "GLES 07 clarity drag hits cache (builds=" + std::to_string(cache.builds) + ")");
                    rp.exposureEV = 0.5f;
                    checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 901u, o3) && cache.builds == 2,
                        "GLES 07 exposure change rebuilds clarity cache (builds=" + std::to_string(cache.builds) + ")");
                    rp.exportColorSpace = sony2fuji::ExportColorSpace::DisplayP3;
                    checkPass(g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 901u, o4) && cache.builds == 3,
                        "GLES 07 gamut change rebuilds clarity cache (builds=" + std::to_string(cache.builds) + ")");
                }
                // GLES 07b: simultaneous whole clarity (0.4) + mask clarity (0.5) independent GPU/CPU cache slots,
                // compact single-buffer single-map readback, and mKey mixing precomputedClarity.
                {
                    sony2fuji::GlesPhotoRenderer g;
                    sony2fuji::ClarityField wholeCache, maskCache;
                    sony2fuji::RenderParams rp{};
                    rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    rp.basicV3 = true; rp.displayInput = true;
                    rp.intent = sony2fuji::RenderIntent::Preview;
                    rp.atmosphere.clarity = 0.4f;
                    rp.clarityCache = &wholeCache;
                    rp.maskClarityCache = &maskCache;
                    auto makeRadialMask = [](float cl) {
                        sony2fuji::LocalMaskStackOptions lm;
                        sony2fuji::LocalMaskLayer l; l.id = "m07b"; l.enabled = true; l.amount = 100.0f;
                        sony2fuji::MaskComponent c; c.id = "c07b"; c.kind = sony2fuji::MaskComponentKind::RadialGradient;
                        c.radial = {{0.5f, 0.5f}, 0.4f, 0.4f, 0.0f, 30.0f, 50.0f};
                        l.components = {c}; l.adjustments.clarity = cl;
                        lm.layers = {l};
                        return lm;
                    };
                    rp.localMasks = makeRadialMask(0.5f);
                    sony2fuji::ImageData o1, o2, o3, o4, o5, o6, o7;
                    const bool ok1 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 910u, o1);
                    const uint64_t rb1 = g.readbackCount();
                    const size_t ws1 = g.workspaceBytes();
                    // Compact single-map readback: 1 whole smallLE + 1 mask smallLE + 1 final output = 3 readbacks.
                    checkPass(ok1 && wholeCache.builds == 1 && maskCache.builds == 1 && rb1 == 3 && ws1 > 0,
                        "GLES 07b whole+mask initial builds=(1,1) compact rb=3 got=(" +
                        std::to_string(wholeCache.builds) + "," + std::to_string(maskCache.builds) +
                        ") rb=" + std::to_string(rb1) + " ws=" + std::to_string(ws1));
                    // Drag mask clarity (+0.5 -> +0.85 -> -0.6): 0 field rebuilds, 0 clarity readbacks (only 1 output readback).
                    rp.localMasks = makeRadialMask(0.85f);
                    const bool ok2 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 910u, o2);
                    const uint64_t rb2 = g.readbackCount();
                    const auto cRef2 = runCpuClarity(tImg, false, sony2fuji::ExportColorSpace::sRGB, 0.4f, rp.localMasks);
                    checkPass(ok2 && wholeCache.builds == 1 && maskCache.builds == 1 && (rb2 - rb1) == 1 &&
                              maxPixelDiff(o1, o2) > 1e-3 && maxPixelDiff(o2, cRef2) * 255.0 <= 1.0,
                        "GLES 07b mask clarity drag +0.85 hits both slots (0 clarity readbacks, dRb=" +
                        std::to_string(rb2 - rb1) + ")");
                    rp.localMasks = makeRadialMask(-0.6f);
                    const bool ok3 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 910u, o3);
                    const uint64_t rb3 = g.readbackCount();
                    checkPass(ok3 && wholeCache.builds == 1 && maskCache.builds == 1 && (rb3 - rb2) == 1 &&
                              maxPixelDiff(o2, o3) > 1e-3,
                        "GLES 07b mask clarity drag -0.6 hits both slots (dRb=" + std::to_string(rb3 - rb2) + ")");
                    // Drag whole clarity (0.4 -> 0.8): whole slot hits (0 whole readbacks), mask slot rebuilds (+1 readback +1 output = 2).
                    rp.atmosphere.clarity = 0.8f;
                    const bool ok4 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 910u, o4);
                    const uint64_t rb4 = g.readbackCount();
                    const auto cRef4 = runCpuClarity(tImg, false, sony2fuji::ExportColorSpace::sRGB, 0.8f, rp.localMasks);
                    checkPass(ok4 && wholeCache.builds == 1 && maskCache.builds == 2 && (rb4 - rb3) == 2 &&
                              maxPixelDiff(o4, cRef4) * 255.0 <= 1.0,
                        "GLES 07b whole clarity drag keeps whole=1, rebuilds mask=2 (dRb=" + std::to_string(rb4 - rb3) + ")");
                    // Subsequent mask drag at whole=0.8 hits both slots (0 clarity readbacks).
                    rp.localMasks = makeRadialMask(0.7f);
                    const bool ok5 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 910u, o5);
                    const uint64_t rb5 = g.readbackCount();
                    checkPass(ok5 && wholeCache.builds == 1 && maskCache.builds == 2 && (rb5 - rb4) == 1,
                        "GLES 07b mask drag at whole=0.8 hits both slots (dRb=" + std::to_string(rb5 - rb4) + ")");
                    // Gamut change rebuilds both slots.
                    rp.exportColorSpace = sony2fuji::ExportColorSpace::DisplayP3;
                    const bool ok6 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 910u, o6);
                    checkPass(ok6 && wholeCache.builds == 2 && maskCache.builds == 3,
                        "GLES 07b gamut change rebuilds both slots (" +
                        std::to_string(wholeCache.builds) + "," + std::to_string(maskCache.builds) + ")");
                    // Photo switch (different sourceRevision) rebuilds both slots.
                    const bool ok7 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rp, tw, th, 911u, o7);
                    checkPass(ok7 && wholeCache.builds == 3 && maskCache.builds == 4,
                        "GLES 07b source change rebuilds both slots (" +
                        std::to_string(wholeCache.builds) + "," + std::to_string(maskCache.builds) + ")");
                    // Release workspace clears maskClarityFieldCap and resets workspaceBytes to 0.
                    g.releaseWorkspace();
                    checkPass(g.workspaceBytes() == 0,
                        "GLES 07b releaseWorkspace frees maskClarityFieldBuf (ws=" + std::to_string(g.workspaceBytes()) + ")");
                    // 07b-4: mKey mixes precomputedClarity identity hash when only precomputedClarity is supplied.
                    {
                        auto preA = std::make_shared<sony2fuji::ClarityField>(wholeCache);
                        preA->fingerprint = 0x1111222233334444ull;
                        auto preB = std::make_shared<sony2fuji::ClarityField>(wholeCache);
                        preB->fingerprint = 0x5555666677778888ull;
                        sony2fuji::ClarityField mPreCache;
                        sony2fuji::RenderParams rpPre = rp;
                        rpPre.exportColorSpace = sony2fuji::ExportColorSpace::sRGB;
                        rpPre.clarityCache = nullptr;
                        rpPre.maskClarityCache = &mPreCache;
                        rpPre.precomputedClarity = preA;
                        rpPre.precomputedMaskClarity.reset();
                        sony2fuji::ImageData pOut1, pOut2;
                        const bool okP1 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rpPre, tw, th, 912u, pOut1);
                        rpPre.precomputedClarity = preB;
                        const bool okP2 = g.render(tImg, sony2fuji::ColorSpace::sRGB, rpPre, tw, th, 912u, pOut2);
                        checkPass(okP1 && okP2 && mPreCache.builds == 2,
                            "GLES 07b-4 mKey mixes precomputedClarity (builds=" + std::to_string(mPreCache.builds) + ")");
                    }
                }
                // D3D11 static HLSL & struct layout verification for BasicV5 clarity.
                {
                    static_assert(sizeof(sony2fuji::SpatialGpuParams) == 240, "SpatialGpuParams layout unchanged");
                    const bool hasSpatial = sony2fuji::kD3DSpatialShader.find("spClarityV5Eval") != std::string::npos &&
                                            sony2fuji::kD3DSpatialShader.find("spV5ProPhotoEffect") != std::string::npos;
                    const bool hasAtmo = sony2fuji::kD3DAtmoShader.find("atmoClarityV5Luma") != std::string::npos &&
                                         sony2fuji::kD3DAtmoShader.find("atmoClarityV5LogL") != std::string::npos &&
                                         sony2fuji::kD3DAtmoShader.find("(atBasicV3 & 4u)") != std::string::npos;
                    const bool hasMask = sony2fuji::kD3DLocalMaskShader.find("lmApplyLayerClarityV5") != std::string::npos &&
                                         sony2fuji::kD3DLocalMaskShader.find("passMode == 11u") != std::string::npos;
                    checkPass(hasSpatial && hasAtmo && hasMask,
                        "D3D11 shaders contain BasicV5 clarity spatial/atmo/local-mask kernels and passMode 11u");
                }
                // GLES 08: BasicV5 continuous area-average downscale (Resident, Banded, Simple cache v4<->v5, single-axis, D3D11 static).
                {
                    sony2fuji::ImageData cb(256, 256);
                    for (int y = 0; y < 256; ++y)
                        for (int x = 0; x < 256; ++x) {
                            const float v = ((x + y) & 1) ? 1.0f : 0.0f;
                            cb.at(x, y) = {v, v, v};
                        }
                    sony2fuji::RenderParams rp{};
                    rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    rp.basicV3 = true; rp.displayInput = true;
                    rp.intent = sony2fuji::RenderIntent::Final;
                    sony2fuji::GlesPhotoRenderer gRes, gBand;
                    sony2fuji::ImageData oRes, oBand;
                    const size_t dstBytes48 = size_t(48u) * 48u * sizeof(sony2fuji::RGB);
                    const size_t srcBytes256 = cb.pixels.size() * sizeof(sony2fuji::RGB);
                    rawlabtest::glesVmStats().resetCounters();
                    const bool okRes = gRes.render(cb, sony2fuji::ColorSpace::sRGB, rp, 48u, 48u, 920u, oRes);
                    const size_t resMapRead = rawlabtest::glesVmStats().totalMapReadBytes;
                    const size_t resUploadBytes = rawlabtest::glesVmStats().totalBufferSubDataBytes;
                    checkPass(okRes && gRes.lastExecutionReport().tier == sony2fuji::GpuExecutionTier::Resident &&
                        gRes.readbackCount() == 1 && resMapRead == dstBytes48 && resUploadBytes <= srcBytes256 + 16384u,
                        "GLES 08b BasicV5 Final shrink uses Resident path with 0 full-res host readback (tier=" +
                        std::to_string(int(gRes.lastExecutionReport().tier)) + " rb=" + std::to_string(gRes.readbackCount()) +
                        " mapRead=" + std::to_string(resMapRead) + " upload=" + std::to_string(resUploadBytes) + ")");
                    const size_t savedCap = rawlabtest::glesVmConfig().maxSsboBytes;
                    rawlabtest::glesVmConfig().maxSsboBytes = 96u * 1024u;
                    rawlabtest::glesVmStats().resetCounters();
                    const bool okBand = gBand.render(cb, sony2fuji::ColorSpace::sRGB, rp, 48u, 48u, 920u, oBand);
                    const size_t bandMapRead256 = rawlabtest::glesVmStats().totalMapReadBytes;
                    const size_t bandMaxBuf256 = rawlabtest::glesVmStats().maxBufferDataBytes;
                    const size_t bandUpload256 = rawlabtest::glesVmStats().totalBufferSubDataBytes;
                    // Larger source (512x256 -> 48x48) must keep total readback bytes constant == dstBytes48 (independent of source size).
                    sony2fuji::ImageData cb512(512, 256);
                    for (int y = 0; y < 256; ++y)
                        for (int x = 0; x < 512; ++x) {
                            const float v = ((x + y) & 1) ? 1.0f : 0.0f;
                            cb512.at(x, y) = {v, v, v};
                        }
                    sony2fuji::ImageData oBand512;
                    rawlabtest::glesVmStats().resetCounters();
                    const bool okBand512 = gBand.render(cb512, sony2fuji::ColorSpace::sRGB, rp, 48u, 48u, 922u, oBand512);
                    const size_t bandMapRead512 = rawlabtest::glesVmStats().totalMapReadBytes;
                    const size_t bandMaxBuf512 = rawlabtest::glesVmStats().maxBufferDataBytes;
                    rawlabtest::glesVmConfig().maxSsboBytes = savedCap;
                    const auto cpuRef = sony2fuji::resizeAreaOrBilinearCpu(cb.pixels.data(), cb.width, cb.height, 48u, 48u);
                    const double dRes = maxPixelDiff(oRes, cpuRef) * 255.0;
                    const double dBand = maxPixelDiff(oBand, cpuRef) * 255.0;
                    const double dResBand = maxPixelDiff(oRes, oBand) * 255.0;
                    double errHalf = 0.0;
                    for (const auto& p : oRes.pixels) errHalf = std::max(errHalf, std::abs(double(p.r) - 0.5));
                    checkPass(okRes && okBand && okBand512 && dRes <= 1.0 && dBand <= 1.0 && dResBand <= 1.0 && errHalf <= 0.02,
                        "GLES 08 BasicV5 checkerboard Final dRes=" + std::to_string(dRes) +
                        " dBand=" + std::to_string(dBand) + " dResBand=" + std::to_string(dResBand) + " errHalf=" + std::to_string(errHalf));
                    checkPass(bandMapRead256 == dstBytes48 && bandMapRead512 == dstBytes48 &&
                        bandMaxBuf256 <= 96u * 1024u && bandMaxBuf512 <= 96u * 1024u &&
                        bandUpload256 < srcBytes256 * 3u / 2u,
                        "GLES 08b Banded BasicV5 Final shrink reads only output rows (read256=" +
                        std::to_string(bandMapRead256) + " read512=" + std::to_string(bandMapRead512) +
                        " dst=" + std::to_string(dstBytes48) + " upload256=" + std::to_string(bandUpload256) +
                        " maxBuf=" + std::to_string(std::max(bandMaxBuf256, bandMaxBuf512)) + ")");
                    // Single-axis shrink & non-integer shrink on synthetic pattern.
                    const auto tEnc = runCpuClarity(tImg, false, sony2fuji::ExportColorSpace::sRGB, 0.0f, {});
                    const struct { uint32_t dw, dh; const char* name; } cases[] = {
                        {53u, 41u, "non-integer"}, {43u, th, "shrink X only"}, {tw, 43u, "shrink Y only"}
                    };
                    for (const auto& c : cases) {
                        sony2fuji::ImageData out;
                        const bool ok = gRes.render(tImg, sony2fuji::ColorSpace::sRGB, rp, c.dw, c.dh, 0u, out);
                        const auto ref = sony2fuji::resizeAreaOrBilinearCpu(tEnc.pixels.data(), tEnc.width, tEnc.height, c.dw, c.dh);
                        const double d = maxPixelDiff(out, ref) * 255.0;
                        checkPass(ok && d <= 1.0, std::string("GLES 08 BasicV5 ") + c.name + " dDN=" + std::to_string(d));
                    }
                    // Simple PreviewResized cache invalidates cleanly on v4 <-> v5 switch with same sourceRevision.
                    sony2fuji::GlesPhotoRenderer gSimple;
                    sony2fuji::RenderParams rpP{};
                    rpP.basicV3 = true; rpP.displayInput = true;
                    rpP.intent = sony2fuji::RenderIntent::Preview;
                    rpP.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
                    sony2fuji::ImageData oV4, oV5, oV5Fresh;
                    const bool ok4 = gSimple.render(cb, sony2fuji::ColorSpace::sRGB, rpP, 48u, 48u, 921u, oV4);
                    rpP.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    const bool ok5 = gSimple.render(cb, sony2fuji::ColorSpace::sRGB, rpP, 48u, 48u, 921u, oV5);
                    sony2fuji::GlesPhotoRenderer gFresh5;
                    const bool ok5f = gFresh5.render(cb, sony2fuji::ColorSpace::sRGB, rpP, 48u, 48u, 921u, oV5Fresh);
                    checkPass(ok4 && ok5 && ok5f && maxPixelDiff(oV5, oV5Fresh) * 255.0 <= 1e-3 && maxPixelDiff(oV4, oV5) * 255.0 > 50.0,
                        "GLES 08 PreviewResized cache invalidates on v4->v5 switch");
                    // D3D11 static check for BasicV5 area downscale in kD3DPhotoShader.
                    const bool hasD3dArea = sony2fuji::kD3DPhotoShader.find("resizeAreaV5") != std::string::npos &&
                                            sony2fuji::kD3DPhotoShader.find("contrastV5.x != 0.0") != std::string::npos;
                    checkPass(hasD3dArea, "D3D11 photo shader contains BasicV5 resizeAreaV5 gated by contrastV5.x");

                    // 10: BasicV5 display-input exposure, temperature, tint & local masks GLES VM pixel parity (resident & banded).
                    {
                        auto src10 = makeColorfulTestImage(64, 64);
                        auto srgbEnc10 = [](float v) {
                            return (v <= 0.0031308f) ? (v * 12.92f) : (1.055f * std::pow(std::max(v, 0.0f), 1.0f / 2.4f) - 0.055f);
                        };
                        auto runCpu10 = [&](const sony2fuji::RenderParams& p) {
                            sony2fuji::ImageData img = src10;
                            if (p.displayV5ExpWb.active) {
                                for (auto& px : img.pixels) px = sony2fuji::applyDisplayV5ExposureWb(px, p.displayV5ExpWb);
                            }
                            if (p.basicTone.active() && p.basicToneField) {
                                sony2fuji::applyBasicToneV3WithField(img, p.basicTone, *p.basicToneField, {},
                                    sony2fuji::ProcessingVersion::BasicV5, false);
                            }
                            if (p.localMasks.active()) {
                                sony2fuji::applyLocalMasks(img, p.localMasks, true, true, p.basicToneField.get(), true);
                            }
                            for (auto& px : img.pixels) {
                                px = {srgbEnc10(px.r), srgbEnc10(px.g), srgbEnc10(px.b)};
                            }
                            return img;
                        };
                        auto clampDiffDn10 = [](const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
                            if (a.pixels.size() != b.pixels.size() || a.pixels.empty()) return 999.0;
                            double worst = 0.0;
                            for (size_t i = 0; i < a.pixels.size(); ++i) {
                                worst = std::max(worst, double(std::abs(std::clamp(a.pixels[i].r, 0.0f, 1.0f) - std::clamp(b.pixels[i].r, 0.0f, 1.0f))) * 255.0);
                                worst = std::max(worst, double(std::abs(std::clamp(a.pixels[i].g, 0.0f, 1.0f) - std::clamp(b.pixels[i].g, 0.0f, 1.0f))) * 255.0);
                                worst = std::max(worst, double(std::abs(std::clamp(a.pixels[i].b, 0.0f, 1.0f) - std::clamp(b.pixels[i].b, 0.0f, 1.0f))) * 255.0);
                            }
                            return worst;
                        };
                        sony2fuji::RenderParams p10{};
                        p10.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        p10.displayInput = true;
                        p10.basicV3 = true;
                        p10.intent = sony2fuji::RenderIntent::Final;
                        p10.displayV5ExpWb = sony2fuji::makeDisplayV5ExposureWbParams(
                            true, sony2fuji::ProcessingVersion::BasicV5, true,
                            sony2fuji::displayV5KelvinFromTempSlider(55.0), -35.0f, 1.25f, 1.0f, {1, 1, 1});
                        p10.basicTone = {1.0f, 0.5f}; // highlights=-100 (negated), shadows=+50
                        auto postFn = +[](const sony2fuji::RGB& px, const void* ctx) -> sony2fuji::RGB {
                            return sony2fuji::applyDisplayV5ExposureWb(px, *static_cast<const sony2fuji::DisplayV5ExposureWbParams*>(ctx));
                        };
                        const sony2fuji::ColorConverter::Matrix3x3 idM{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
                        auto field10 = std::make_shared<sony2fuji::BasicToneV3Field>(sony2fuji::buildBasicToneV3Field(
                            src10.pixels.data(), src10.width, src10.height, idM, {1, 1, 1}, postFn, &p10.displayV5ExpWb,
                            src10.width, src10.height, sony2fuji::basicToneFieldVarianceEps(sony2fuji::ProcessingVersion::BasicV5), false));
                        p10.basicToneField = field10;
                        p10.basicToneGuideQuantiles = field10->guideQuantiles;

                        sony2fuji::GlesPhotoRenderer g10;
                        sony2fuji::ImageData gOut, gBandOut;
                        const bool ok10 = g10.render(src10, sony2fuji::ColorSpace::sRGB, p10, 64u, 64u, 1001u, gOut);
                        const auto cOut = runCpu10(p10);
                        checkPass(ok10 && clampDiffDn10(gOut, cOut) <= 1.0,
                            "GLES 10 display-v5 exp+WB+HS resident maxDN=" + std::to_string(clampDiffDn10(gOut, cOut)));

                        // 2-layer stacked local masks (exposure + WB) resident & banded
                        sony2fuji::RenderParams pm10 = p10;
                        pm10.basicTone = {}; pm10.basicToneField.reset(); pm10.basicToneGuideQuantiles = {};
                        sony2fuji::LocalMaskLayer ml1{}, ml2{};
                        ml1.id = "gm1"; ml1.enabled = true; ml1.inverted = true; ml1.amount = 70.0f;
                        ml1.adjustments.exposureEv = 1.0f; ml1.adjustments.temperature = 40.0f; ml1.adjustments.tint = -25.0f;
                        ml2.id = "gm2"; ml2.enabled = true; ml2.amount = 80.0f;
                        sony2fuji::MaskComponent mc2{}; mc2.id = "gmc2"; mc2.kind = sony2fuji::MaskComponentKind::LinearGradient;
                        mc2.linear = {{0.1f, 0.2f}, {0.9f, 0.8f}, 50.0f};
                        ml2.components = {mc2}; ml2.adjustments.exposureEv = -0.6f; ml2.adjustments.temperature = -30.0f; ml2.adjustments.tint = 35.0f;
                        pm10.localMasks.layers = {ml1, ml2};
                        const auto cmOut = runCpu10(pm10);
                        const bool okM = g10.render(src10, sony2fuji::ColorSpace::sRGB, pm10, 64u, 64u, 1002u, gOut);
                        const auto savedCfg10 = rawlabtest::glesVmConfig();
                        rawlabtest::glesVmConfig().maxSsboBytes = 40u * 1024u;
                        sony2fuji::GlesPhotoRenderer g10Band;
                        const bool okMB = g10Band.render(src10, sony2fuji::ColorSpace::sRGB, pm10, 64u, 64u, 0u, gBandOut);
                        const auto rep10Band = g10Band.lastExecutionReport();
                        rawlabtest::glesVmConfig() = savedCfg10;
                        checkPass(okM && okMB && rep10Band.tier == sony2fuji::GpuExecutionTier::Banded &&
                            clampDiffDn10(gOut, cmOut) <= 1.0 && clampDiffDn10(gBandOut, cmOut) <= 1.0,
                            "GLES 10 2-layer local mask exp+WB resDN=" + std::to_string(clampDiffDn10(gOut, cmOut)) +
                            " bandDN=" + std::to_string(clampDiffDn10(gBandOut, cmOut)));

                        // 10b-1: GLES pre-exposure saved mask weights (non-spatial, autoMask, cross-layer, and SpatialBlend).
                        auto checkGles10b = [&](const char* label, const sony2fuji::LocalMaskStackOptions& lm, bool needField = false) {
                            sony2fuji::RenderParams rp10b = p10;
                            rp10b.displayV5ExpWb = {};
                            rp10b.basicTone = {};
                            rp10b.basicToneField = needField ? field10 : nullptr;
                            rp10b.basicToneGuideQuantiles = needField ? field10->guideQuantiles : sony2fuji::BasicToneGuideQuantiles{};
                            rp10b.localMasks = lm;
                            const auto cRef = runCpu10(rp10b);
                            sony2fuji::ImageData oRes, oBand;
                            sony2fuji::GlesPhotoRenderer gRes, gBand;
                            const bool okR = gRes.render(src10, sony2fuji::ColorSpace::sRGB, rp10b, 64u, 64u, 1010u, oRes);
                            const auto sc = rawlabtest::glesVmConfig();
                            rawlabtest::glesVmConfig().maxSsboBytes = 40u * 1024u;
                            const bool okB = gBand.render(src10, sony2fuji::ColorSpace::sRGB, rp10b, 64u, 64u, 0u, oBand);
                            const auto rb = gBand.lastExecutionReport();
                            rawlabtest::glesVmConfig() = sc;
                            const double dR = clampDiffDn10(oRes, cRef);
                            const double dB = clampDiffDn10(oBand, cRef);
                            checkPass(okR && okB && rb.tier == sony2fuji::GpuExecutionTier::Banded && dR <= 1.0 && dB <= 1.0,
                                std::string("GLES 10b ") + label + " resDN=" + std::to_string(dR) + " bandDN=" + std::to_string(dB));
                        };
                        {
                            sony2fuji::MaskComponent lum{};
                            lum.id = "glum"; lum.enabled = true; lum.kind = sony2fuji::MaskComponentKind::LuminanceRange;
                            lum.luminanceRange = {0.0f, 0.35f, 0.03f, 0.03f};
                            sony2fuji::LocalMaskLayer la{}; la.id = "gla"; la.enabled = true; la.amount = 100.0f;
                            la.components = {lum}; la.adjustments.exposureEv = 1.5f; la.adjustments.saturation = -1.0f;
                            sony2fuji::LocalMaskStackOptions stA; stA.layers = {la};
                            checkGles10b("luma+exp+sat", stA);

                            sony2fuji::LocalMaskLayer lb{}; lb.id = "glb"; lb.enabled = true; lb.amount = 100.0f;
                            sony2fuji::MaskComponent bc{}; bc.id = "gbc"; bc.enabled = true; bc.kind = sony2fuji::MaskComponentKind::Brush;
                            sony2fuji::BrushStroke bs{}; bs.radius = 0.25f; bs.feather = 20.0f; bs.autoMask = true; bs.points = {{0.5f, 0.5f}};
                            bc.brush.strokes = {bs}; lb.components = {bc}; lb.adjustments.exposureEv = 2.0f; lb.adjustments.highlights = -0.8f;
                            sony2fuji::LocalMaskStackOptions stB; stB.layers = {lb};
                            checkGles10b("autoMask+exp+hl", stB, true);

                            sony2fuji::LocalMaskLayer lc0{}; lc0.id = "glc0"; lc0.enabled = true; lc0.amount = 100.0f;
                            lc0.components = {lum}; lc0.adjustments.saturation = -1.0f;
                            sony2fuji::LocalMaskLayer lc1{}; lc1.id = "glc1"; lc1.enabled = true; lc1.inverted = true; lc1.amount = 100.0f;
                            lc1.adjustments.exposureEv = -1.5f;
                            sony2fuji::LocalMaskStackOptions stC; stC.layers = {lc0, lc1};
                            checkGles10b("L0-luma-sat+L1-exp", stC);

                            sony2fuji::LocalMaskLayer ld = la; ld.id = "gld";
                            ld.adjustments.saturation = 0.0f; ld.adjustments.denoise = 0.8f; ld.adjustments.sharpening = 0.6f;
                            sony2fuji::LocalMaskStackOptions stD; stD.layers = {ld};
                            checkGles10b("luma+exp+SpatialBlend", stD);
                        }

                        // 10b-5: GLES saturated yellow + EV=-1, temp=+30, tint=-25 + mask/whole clarity +0.4:
                        // CPU == GLES (resident & banded) <= 1 DN, and full mask clarity == whole clarity.
                        {
                            sony2fuji::ImageData yImg(64, 64);
                            auto srgbDec = [](float u) {
                                return (u <= 0.04045f) ? (u / 12.92f) : std::pow((u + 0.055f) / 1.055f, 2.4f);
                            };
                            const sony2fuji::RGB yCol(srgbDec(250.0f / 255.0f), srgbDec(235.0f / 255.0f), srgbDec(5.0f / 255.0f));
                            const sony2fuji::RGB bCol(srgbDec(60.0f / 255.0f), srgbDec(55.0f / 255.0f), srgbDec(50.0f / 255.0f));
                            for (int y = 0; y < 64; ++y)
                                for (int x = 0; x < 64; ++x)
                                    yImg.at(x, y) = (x >= 14 && x < 50 && y >= 14 && y < 50) ? yCol : bCol;

                            sony2fuji::RenderParams rpW{};
                            rpW.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                            rpW.displayInput = true; rpW.basicV3 = true; rpW.intent = sony2fuji::RenderIntent::Final;
                            rpW.displayV5ExpWb = sony2fuji::makeDisplayV5ExposureWbParams(
                                true, sony2fuji::ProcessingVersion::BasicV5, true,
                                sony2fuji::displayV5KelvinFromTempSlider(30.0), -25.0f, -1.0f, 1.0f, {1, 1, 1});
                            sony2fuji::RenderParams rpM = rpW;
                            rpW.atmosphere.clarity = 0.4f;
                            sony2fuji::LocalMaskLayer lm5{};
                            lm5.id = "gcl5"; lm5.enabled = true; lm5.inverted = true; lm5.amount = 100.0f;
                            lm5.adjustments.clarity = 0.4f;
                            rpM.localMasks.layers = {lm5};

                            // 32x448 (>384 long edge): image=168 KB > 144 KB cap -> genuine multi-band, clarity field 27x384=121.5 KB <= 144 KB.
                            const uint32_t bw5 = 32, bh5 = 448;
                            sony2fuji::ImageData yBand(static_cast<int>(bw5), static_cast<int>(bh5));
                            for (uint32_t y = 0; y < bh5; ++y)
                                for (uint32_t x = 0; x < bw5; ++x)
                                    yBand.at(int(x), int(y)) = (x >= 6 && x < 26 && y >= 80 && y < 368) ? yCol : bCol;
                            auto runCpuClarityImg = [&](const sony2fuji::ImageData& src, const sony2fuji::RenderParams& p, int aw, int ah) {
                                sony2fuji::ImageData img = src;
                                for (auto& px : img.pixels) px = sony2fuji::applyDisplayV5ExposureWb(px, p.displayV5ExpWb);
                                for (auto& px : img.pixels) px = {srgbEnc10(px.r), srgbEnc10(px.g), srgbEnc10(px.b)};
                                const auto cf = sony2fuji::buildClarityField(img, aw, ah,
                                    sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB);
                                if (p.atmosphere.clarity != 0.0f) sony2fuji::applyClarityWithField(img, p.atmosphere.clarity, cf, {});
                                if (p.localMasks.active()) sony2fuji::applyLocalMasksPostLookClarityV5(img, p.localMasks, cf, {}, nullptr, nullptr);
                                return img;
                            };
                            const auto cW = runCpuClarityImg(yImg, rpW, 64, 64);
                            const auto cM = runCpuClarityImg(yImg, rpM, 64, 64);
                            sony2fuji::GlesPhotoRenderer gResW, gResM, gBandW, gBandM;
                            sony2fuji::ImageData oResW, oResM, oBandW, oBandM;
                            const bool okRW = gResW.render(yImg, sony2fuji::ColorSpace::sRGB, rpW, 64u, 64u, 0u, oResW);
                            const bool okRM = gResM.render(yImg, sony2fuji::ColorSpace::sRGB, rpM, 64u, 64u, 0u, oResM);
                            const auto sc5 = rawlabtest::glesVmConfig();
                            rawlabtest::glesVmConfig().maxSsboBytes = 144u * 1024u;
                            sony2fuji::RenderParams rpBW = rpW, rpBM = rpM;
                            rpBW.atmosphereSourceWidth = rpBM.atmosphereSourceWidth = 32;
                            rpBW.atmosphereSourceHeight = rpBM.atmosphereSourceHeight = 32;
                            const auto cBW = runCpuClarityImg(yBand, rpBW, 32, 32);
                            const auto cBM = runCpuClarityImg(yBand, rpBM, 32, 32);
                            const bool okBW = gBandW.render(yBand, sony2fuji::ColorSpace::sRGB, rpBW, bw5, bh5, 0u, oBandW);
                            const bool okBM = gBandM.render(yBand, sony2fuji::ColorSpace::sRGB, rpBM, bw5, bh5, 0u, oBandM);
                            const auto rBW = gBandW.lastExecutionReport();
                            const auto rBM = gBandM.lastExecutionReport();
                            rawlabtest::glesVmConfig() = sc5;
                            const double dRW = clampDiffDn10(oResW, cW), dBW = clampDiffDn10(oBandW, cBW);
                            const double dRM = clampDiffDn10(oResM, cM), dBM = clampDiffDn10(oBandM, cBM);
                            const double dMWc = clampDiffDn10(cW, cM), dMWg = clampDiffDn10(oResW, oResM);
                            checkPass(okRW && okRM && okBW && okBM &&
                                      rBW.tier == sony2fuji::GpuExecutionTier::Banded &&
                                      rBM.tier == sony2fuji::GpuExecutionTier::Banded &&
                                      dRW <= 1.0 && dBW <= 1.0 && dRM <= 1.0 && dBM <= 1.0 &&
                                      dMWc <= 1.0 && dMWg <= 1.0,
                                "GLES 10b-5 yellow clarity negative sRGB dRW=" + std::to_string(dRW) +
                                " dBW=" + std::to_string(dBW) + " dRM=" + std::to_string(dRM) +
                                " dBM=" + std::to_string(dBM) + " dMWc=" + std::to_string(dMWc) +
                                " dMWg=" + std::to_string(dMWg));
                        }
                    }
                }
            }
        }
    }
}

}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--hardware-gles") {
        std::cout << "SKIP hardware GLES probe: test target uses FAKE_EGL_GLES stub and is not wired to a real EGL/GLES 3.1 driver\n";
        return 77;
    }
    if (argc > 1 && std::string(argv[1]) == "--hardware-d3d11") {
        std::cout << "SKIP hardware D3D11 probe: test target disables D3D11 and is not wired to a real D3D11 adapter\n";
        return 77;
    }

    if (argc > 1 && std::string(argv[1]) == "--only-consolidated") {
        testConsolidatedEvaluateAndWideGamutLutResizeParity();
        if (rawlab::test::failureCount() != 0) {
            std::cerr << rawlab::test::failureCount() << " checkPass(s) failed\n";
            return 1;
        }
        return 0;
    }

    if (argc > 1 && std::string(argv[1]) == "--only-prelook-banded") {
        testPreLookBandedT2GlesParity();
        if (rawlab::test::failureCount() != 0) {
            std::cerr << rawlab::test::failureCount() << " checkPass(s) failed\n";
            return 1;
        }
        return 0;
    }

    if (argc > 1 && std::string(argv[1]) == "--only-basic-v5") {
        testBasicV5FlatDehazeGlesParity();
        testBasicV5ContrastGlesParity();
        if (rawlab::test::failureCount() != 0) {
            std::cerr << rawlab::test::failureCount() << " checkPass(s) failed\n";
            return 1;
        }
        return 0;
    }

    testPixelAndTextureContract();
    testShaderBranchesPixelParity();
    testResizeStagesEffectsAndMultiBand();
    testChromaDenoiseUsesWorkingBands();
    testFilmOpticsAndNegativeGrainParity();
    testCombinedV014AllFeaturesGlesParity();
    testDisplayInputAndViewportRoiGlesParity();
    testT1bGlesUnifiedContextAndResidency();
    testBasicV3AndToneFieldParity();
    testColorScienceGlesParity();
    testSpatialAndDcpLookParity();
    testSpotHealGlesParity();
    testLocalMasksGlesParity();
    testCombinedSpotHealAndLocalMasksGlesParity();
    testFrontEndV4SceneGamutCompression();
    if (!(argc > 1 && std::string(argv[1]) == "--skip-basic-v5")) {
        testBasicV5FlatDehazeGlesParity();
        testBasicV5ContrastGlesParity();
    }
    testFrontEndV4AppendixUnboundedClamps();
    testWideGamutExportGlesParity();
    testConsolidatedEvaluateAndWideGamutLutResizeParity();
    testPreLookBandedT2GlesParity();

    if (rawlab::test::failureCount() != 0) {
        std::cerr << rawlab::test::failureCount() << " checkPass(s) failed\n";
        return 1;
    }
    return 0;
}
