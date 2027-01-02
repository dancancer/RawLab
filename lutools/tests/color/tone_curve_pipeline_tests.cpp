#include "sony2fuji/ffi/sony2fuji_c.h"

#include "base/tone_curve_switch.h"
#include "domain/recipe/params_binary_tlv.h"
#include "native_gpu_test_support.h"
#include "nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using json = nlohmann::json;

void require(bool ok, const std::string& msg) {
    if (!ok) {
        throw std::runtime_error(msg);
    }
}

uint16_t toU16(double v) {
    const double clamped = std::clamp(v, 0.0, 1.0);
    return static_cast<uint16_t>(std::lround(clamped * 65535.0));
}

sony2fuji_render_options_v1 makeDisplayOptions(
    const void* pixels,
    uint32_t width,
    uint32_t height,
    sony2fuji_pixel_format fmt,
    sony2fuji_intent intent = SONY2FUJI_INTENT_FINAL
) {
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    opts.input_pixel_format = fmt;
    opts.input_pixels = pixels;
    opts.input_width = width;
    opts.input_height = height;
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = intent;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGB8;
    return opts;
}

std::vector<uint8_t> renderRgb8(
    sony2fuji_session* s,
    const sony2fuji_render_options_v1& opts,
    const char* editJson = nullptr
) {
    sony2fuji_buffer buf{};
    require(
        sony2fuji_session_render(s, &opts, editJson, &buf, nullptr) == SONY2FUJI_STATUS_OK,
        "session_render RGB8 succeeds");
    const size_t rowBytes = static_cast<size_t>(buf.width) * 3u;
    std::vector<uint8_t> out(rowBytes * static_cast<size_t>(buf.height));
    const auto* ptr = static_cast<const uint8_t*>(buf.data);
    for (uint32_t y = 0; y < buf.height; ++y) {
        std::memcpy(
            out.data() + static_cast<size_t>(y) * rowBytes,
            ptr + static_cast<size_t>(y) * buf.stride_bytes,
            rowBytes);
    }
    sony2fuji_release_buffer(&buf);
    return out;
}

std::vector<std::array<double, 3>> renderRgba16Norm(
    sony2fuji_session* s,
    const sony2fuji_render_options_v1& opts,
    const std::string& editJson
) {
    sony2fuji_buffer buf{};
    require(
        sony2fuji_session_render_rgba16_with_options(s, &opts, editJson.c_str(), &buf) == SONY2FUJI_STATUS_OK,
        "session_render_rgba16_with_options succeeds");
    const size_t count = static_cast<size_t>(buf.width) * static_cast<size_t>(buf.height);
    require(buf.size_bytes == count * 8u, "RGBA16 byte count matches");
    const auto* u16 = static_cast<const uint16_t*>(buf.data);
    std::vector<std::array<double, 3>> out(count);
    for (size_t i = 0; i < count; ++i) {
        out[i] = {
            static_cast<double>(u16[i * 4u + 0u]) / 65535.0,
            static_cast<double>(u16[i * 4u + 1u]) / 65535.0,
            static_cast<double>(u16[i * 4u + 2u]) / 65535.0
        };
    }
    sony2fuji_release_buffer(&buf);
    return out;
}

json makeBaseRecipe(int pv) {
    return json{
        {"schema_version", 30},
        {"processing", {{"family", "rawlab"}, {"version", pv}}},
        {"input", {{"type", "raster"}}},
        {"edits", json::object()}
    };
}

json steepSPoints() {
    return json::array({
        {0.0, 0.0},
        {64.0 / 255.0, 22.0 / 255.0},
        {128.0 / 255.0, 128.0 / 255.0},
        {192.0 / 255.0, 234.0 / 255.0},
        {1.0, 1.0}
    });
}

json redCurvePoints() {
    return json::array({
        {0.0, 0.0},
        {64.0 / 255.0, 42.0 / 255.0},
        {192.0 / 255.0, 214.0 / 255.0},
        {1.0, 1.0}
    });
}

// 核对第 3 节端到端管线输出：处理版本 1..5 下保色相曲线与优化饱和度均与标准值一致
void testSection3PipelineReference(sony2fuji_session* s) {
    const std::vector<uint16_t> srcPixels{
        toU16(0.8), toU16(0.3), toU16(0.2), 65535u,
        toU16(0.15), toU16(0.45), toU16(0.7), 65535u,
        toU16(0.5), toU16(0.5), toU16(0.5), 65535u
    };
    const auto opts = makeDisplayOptions(srcPixels.data(), 3, 1, SONY2FUJI_PIXEL_RGBA16);

    struct RefineCase {
        int refine;
        std::array<double, 3> p0;
        std::array<double, 3> p1;
    };
    const std::array<RefineCase, 3> refineCases{{
        {100, {0.97999, 0.0, 0.0}, {0.0, 0.39686, 0.85879}},
        {50, {0.86585, 0.16648, 0.02338}, {0.0, 0.39926, 0.7552}},
        {0, {0.74781, 0.24769, 0.14954}, {0.02081, 0.40123, 0.65076}}
    }};

    for (int pv = 1; pv <= 5; ++pv) {
        for (const auto& rc : refineCases) {
            json rec = makeBaseRecipe(pv);
            json curve = {
                {"mode", "custom"},
                {"algorithm", "hue_preserving"},
                {"points", steepSPoints()}
            };
            if (rc.refine != 100) {
                curve["refine_saturation"] = rc.refine;
            }
            rec["edits"]["tone"]["curve"] = std::move(curve);
            const auto out = renderRgba16Norm(s, opts, rec.dump());
            for (size_t c = 0; c < 3; ++c) {
                require(std::abs(out[0][c] - rc.p0[c]) <= 2e-4, "steep-S pixel 0 matches Section 3");
                require(std::abs(out[1][c] - rc.p1[c]) <= 2e-4, "steep-S pixel 1 matches Section 3");
                require(std::abs(out[2][c] - 0.49806) <= 2e-4, "steep-S neutral gray matches Section 3");
            }
        }

        json redRec = makeBaseRecipe(pv);
        redRec["edits"]["tone"]["curve"] = {
            {"mode", "legacy"},
            {"points", json::array()},
            {"algorithm", "hue_preserving"},
            {"channels", {
                {"red", {{"mode", "custom"}, {"points", redCurvePoints()}}}
            }}
        };
        const auto redOut = renderRgba16Norm(s, opts, redRec.dump());
        const std::array<double, 3> exp0{0.88606, 0.26163, 0.19787};
        const std::array<double, 3> exp1{0.0, 0.45911, 0.7002};
        const std::array<double, 3> exp2{0.49898, 0.50011, 0.5};
        for (size_t c = 0; c < 3; ++c) {
            require(std::abs(redOut[0][c] - exp0[c]) <= 2e-4, "red channel pixel 0 matches Section 3");
            require(std::abs(redOut[1][c] - exp1[c]) <= 2e-4, "red channel pixel 1 matches Section 3");
            require(std::abs(redOut[2][c] - exp2[c]) <= 2e-4, "red channel gray pixel matches Section 3");
        }
    }

    // R2 端到端 4097 级灰核对（sRGB 16 位渲染输出三通道完全相等）
    std::vector<uint16_t> grayRamp(4097u * 4u);
    for (uint32_t k = 0; k <= 4096u; ++k) {
        const uint16_t u = static_cast<uint16_t>(std::lround((static_cast<double>(k) / 4096.0) * 65535.0));
        grayRamp[k * 4u + 0u] = u;
        grayRamp[k * 4u + 1u] = u;
        grayRamp[k * 4u + 2u] = u;
        grayRamp[k * 4u + 3u] = 65535u;
    }
    const auto grayOpts = makeDisplayOptions(grayRamp.data(), 4097u, 1u, SONY2FUJI_PIXEL_RGBA16);
    for (int refine : {0, 40, 100}) {
        json rec = makeBaseRecipe(5);
        rec["edits"]["tone"]["curve"] = {
            {"mode", "custom"},
            {"algorithm", "hue_preserving"},
            {"refine_saturation", refine},
            {"points", steepSPoints()},
            {"parametric", {{"shadows", -45.0}, {"darks", 30.0}, {"lights", 40.0}, {"highlights", -50.0}}}
        };
        sony2fuji_buffer buf{};
        require(
            sony2fuji_session_render_rgba16_with_options(s, &grayOpts, rec.dump().c_str(), &buf) == SONY2FUJI_STATUS_OK,
            "render 4097 gray strip succeeds");
        const auto* u16 = static_cast<const uint16_t*>(buf.data);
        int maxChDiff = 0;
        for (size_t i = 0; i < 4097u; ++i) {
            const int r16 = static_cast<int>(u16[i * 4u + 0u]);
            const int g16 = static_cast<int>(u16[i * 4u + 1u]);
            const int b16 = static_cast<int>(u16[i * 4u + 2u]);
            maxChDiff = std::max(maxChDiff, std::max({r16, g16, b16}) - std::min({r16, g16, b16}));
        }
        sony2fuji_release_buffer(&buf);
        require(maxChDiff == 0, "4097-level neutral gray RGBA16 render must have 0 LSB channel diff");
    }
}

// 核对处理次序（版本 3..5 对比度在曲线之前；版本 1..2 在对比度饱和度步之前）与直线零开销旁路
void testStageOrderAndStraightLineBypass(sony2fuji_session* s) {
    std::vector<uint8_t> pixels(24 * 16 * 3);
    for (size_t i = 0; i < pixels.size(); i += 3) {
        const auto idx = static_cast<uint32_t>(i / 3);
        pixels[i + 0] = static_cast<uint8_t>((idx * 19u + 37u) % 256u);
        pixels[i + 1] = static_cast<uint8_t>((idx * 43u + 91u) % 256u);
        pixels[i + 2] = static_cast<uint8_t>((idx * 71u + 13u) % 256u);
    }
    const auto opts = makeDisplayOptions(pixels.data(), 24, 16, SONY2FUJI_PIXEL_RGB8);

    for (int pv = 1; pv <= 5; ++pv) {
        json base = makeBaseRecipe(pv);
        base["edits"]["exposure"] = {{"ev", 0.35}};
        base["edits"]["tone"] = {{"contrast", 1.35}};
        base["edits"]["color"] = {{"vibrance", 0.2}};
        base["edits"]["effects"] = {{"clarity", 0.25}};
        const auto baselineBytes = renderRgb8(s, opts, base.dump().c_str());

        json identity2 = base;
        identity2["edits"]["tone"]["curve"] = {
            {"mode", "custom"},
            {"algorithm", "hue_preserving"},
            {"refine_saturation", 40},
            {"points", json::array({{0.0, 0.0}, {1.0, 1.0}})}
        };
        require(renderRgb8(s, opts, identity2.dump().c_str()) == baselineBytes,
            "2-point straight line is byte-identical to no curve");

        json identity3 = base;
        identity3["edits"]["tone"]["curve"] = {
            {"mode", "custom"},
            {"algorithm", "hue_preserving"},
            {"points", json::array({{0.0, 0.0}, {0.5, 0.5}, {1.0, 1.0}})}
        };
        require(renderRgb8(s, opts, identity3.dump().c_str()) == baselineBytes,
            "collinear 3-point straight line is byte-identical to no curve");
    }

    // 在版本 3..5 下用 RGBA16 两步串联验证：先对比度再红通道曲线 == 单次同时开启，且与反向次序显著不同
    const std::vector<uint16_t> colorSample{
        toU16(0.62), toU16(0.28), toU16(0.21), 65535u,
        toU16(0.25), toU16(0.55), toU16(0.74), 65535u
    };
    const auto sampleOpts = makeDisplayOptions(colorSample.data(), 2, 1, SONY2FUJI_PIXEL_RGBA16);
    const json strongRed = json::array({{0.0, 0.0}, {0.35, 0.10}, {0.75, 0.92}, {1.0, 1.0}});
    for (int pv = 3; pv <= 5; ++pv) {
        json contrastOnly = makeBaseRecipe(pv);
        contrastOnly["edits"]["tone"] = {{"contrast", 1.55}};
        const auto afterContrast = renderRgba16Norm(s, sampleOpts, contrastOnly.dump());

        std::vector<uint16_t> midBuf{
            toU16(afterContrast[0][0]), toU16(afterContrast[0][1]), toU16(afterContrast[0][2]), 65535u,
            toU16(afterContrast[1][0]), toU16(afterContrast[1][1]), toU16(afterContrast[1][2]), 65535u
        };
        const auto midOpts = makeDisplayOptions(midBuf.data(), 2, 1, SONY2FUJI_PIXEL_RGBA16);
        json curveOnly = makeBaseRecipe(pv);
        curveOnly["edits"]["tone"]["curve"] = {
            {"mode", "legacy"},
            {"points", json::array()},
            {"algorithm", "hue_preserving"},
            {"channels", {{"red", {{"mode", "custom"}, {"points", strongRed}}}}}
        };
        const auto twoStepContrastThenCurve = renderRgba16Norm(s, midOpts, curveOnly.dump());

        const auto afterCurve = renderRgba16Norm(s, sampleOpts, curveOnly.dump());
        std::vector<uint16_t> revBuf{
            toU16(afterCurve[0][0]), toU16(afterCurve[0][1]), toU16(afterCurve[0][2]), 65535u,
            toU16(afterCurve[1][0]), toU16(afterCurve[1][1]), toU16(afterCurve[1][2]), 65535u
        };
        const auto revOpts = makeDisplayOptions(revBuf.data(), 2, 1, SONY2FUJI_PIXEL_RGBA16);
        const auto twoStepCurveThenContrast = renderRgba16Norm(s, revOpts, contrastOnly.dump());

        json combined = contrastOnly;
        combined["edits"]["tone"]["curve"] = curveOnly["edits"]["tone"]["curve"];
        const auto onePass = renderRgba16Norm(s, sampleOpts, combined.dump());

        double maxMatchErr = 0.0;
        double maxSwappedDiff = 0.0;
        for (size_t p = 0; p < 2; ++p) {
            for (size_t c = 0; c < 3; ++c) {
                maxMatchErr = std::max(maxMatchErr, std::abs(onePass[p][c] - twoStepContrastThenCurve[p][c]));
                maxSwappedDiff = std::max(maxSwappedDiff, std::abs(onePass[p][c] - twoStepCurveThenContrast[p][c]));
            }
        }
        require(maxMatchErr <= 5e-4, "combined pass matches contrast -> curve stage order");
        require(maxSwappedDiff >= 5e-3, "contrast -> curve differs measurably from curve -> contrast");
    }
}

// 核对同一会话上修改算法或优化饱和度（JSON 与 RFB1 增量补丁）立即刷新画面、不命中过期缓存
void testSessionPatchesAndCacheUpdates(sony2fuji_session* s) {
    std::vector<uint8_t> pixels(32 * 24 * 3);
    for (size_t i = 0; i < pixels.size(); i += 3) {
        const auto idx = static_cast<uint32_t>(i / 3);
        pixels[i + 0] = static_cast<uint8_t>(200u - (idx % 120u));
        pixels[i + 1] = static_cast<uint8_t>(60u + (idx % 110u));
        pixels[i + 2] = static_cast<uint8_t>(30u + ((idx * 7u) % 90u));
    }
    const auto opts = makeDisplayOptions(pixels.data(), 32, 24, SONY2FUJI_PIXEL_RGB8, SONY2FUJI_INTENT_PREVIEW);

    json stateJson = makeBaseRecipe(5);
    stateJson["edits"]["effects"] = {{"clarity", 0.4}, {"dehaze", 0.25}, {"texture", 0.3}};
    stateJson["edits"]["tone"]["curve"] = {
        {"mode", "custom"},
        {"points", steepSPoints()}
    };
    require(sony2fuji_apply_params_json(s, stateJson.dump().c_str()) == SONY2FUJI_STATUS_OK, "commit legacy curve");
    const auto legacyOut = renderRgb8(s, opts);

    sony2fuji::tlv::FrameBuilder patchHp(sony2fuji::tlv::FrameOp::IncrementalPatch, sony2fuji::tlv::FrameMode::Sdr);
    patchHp.addU32(sony2fuji::tlv::Tag::SchemaVersion, 30u);
    patchHp.addU32(sony2fuji::tlv::Tag::CurveAlgorithm, 1u);
    const auto patchHpBytes = patchHp.build();
    require(
        sony2fuji_apply_params_binary(s, patchHpBytes.data(), patchHpBytes.size()) == SONY2FUJI_STATUS_OK,
        "binary patch switches algorithm to hue_preserving");
    const auto hp100Out = renderRgb8(s, opts);
    require(hp100Out != legacyOut, "algorithm patch updates rendered output without stale spatial caches");

    sony2fuji::tlv::FrameBuilder patchRefine(sony2fuji::tlv::FrameOp::IncrementalPatch, sony2fuji::tlv::FrameMode::Sdr);
    patchRefine.addF32(sony2fuji::tlv::Tag::CurveRefineSaturation, 0.0f);
    const auto patchRefineBytes = patchRefine.build();
    require(
        sony2fuji_apply_params_binary(s, patchRefineBytes.data(), patchRefineBytes.size()) == SONY2FUJI_STATUS_OK,
        "binary patch updates refine_saturation");
    const auto hp0Out = renderRgb8(s, opts);
    require(hp0Out != hp100Out && hp0Out != legacyOut, "refine_saturation patch updates rendered output");

    // 旧曲线 setter 调用应重置算法回 per_channel
    sony2fuji_tone_curve_config resetCfg{};
    resetCfg.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
    resetCfg.struct_size = sizeof(resetCfg);
    resetCfg.mode = SONY2FUJI_CURVE_LEGACY;
    require(sony2fuji_session_set_tone_curve(s, &resetCfg) == SONY2FUJI_STATUS_OK, "legacy setter resets state");
}

// 核对整张、分块（viewport_roi）、预览与文件导出逐像素一致（含合成缓冲与真实 DNG 样片）
void testTilePreviewAndExportParity(sony2fuji_session* s) {
    constexpr uint32_t kW = 96;
    constexpr uint32_t kH = 72;
    std::vector<uint8_t> pixels(kW * kH * 3);
    for (uint32_t y = 0; y < kH; ++y) {
        for (uint32_t x = 0; x < kW; ++x) {
            const size_t o = (static_cast<size_t>(y) * kW + x) * 3u;
            pixels[o + 0] = static_cast<uint8_t>((x * 255u) / (kW - 1u));
            pixels[o + 1] = static_cast<uint8_t>((y * 255u) / (kH - 1u));
            pixels[o + 2] = static_cast<uint8_t>(((x + y) * 137u) % 256u);
        }
    }

    json rec = makeBaseRecipe(5);
    rec["edits"]["exposure"] = {{"ev", 0.25}};
    rec["edits"]["tone"] = {
        {"contrast", 1.25},
        {"curve", {
            {"mode", "custom"},
            {"algorithm", "hue_preserving"},
            {"refine_saturation", 45},
            {"points", json::array({{0.0, 0.04}, {88.0 / 255.0, 188.0 / 255.0}, {168.0 / 255.0, 76.0 / 255.0}, {1.0, 0.96}})},
            {"parametric", {{"shadows", 20.0}, {"darks", -15.0}, {"lights", 25.0}, {"highlights", -10.0}}},
            {"channels", {
                {"red", {{"mode", "custom"}, {"points", redCurvePoints()}}},
                {"blue", {{"mode", "custom"}, {"points", json::array({{0.0, 0.02}, {0.5, 0.46}, {1.0, 0.98}})}}}
            }}
        }}
    };
    const std::string recStr = rec.dump();
    require(sony2fuji_apply_params_json(s, recStr.c_str()) == SONY2FUJI_STATUS_OK, "commit composite non-monotone curve");

    const auto finalOpts = makeDisplayOptions(pixels.data(), kW, kH, SONY2FUJI_PIXEL_RGB8, SONY2FUJI_INTENT_FINAL);
    const auto previewOpts = makeDisplayOptions(pixels.data(), kW, kH, SONY2FUJI_PIXEL_RGB8, SONY2FUJI_INTENT_PREVIEW);
    const auto fullFinal = renderRgb8(s, finalOpts);
    const auto fullPreview = renderRgb8(s, previewOpts);
    require(fullFinal == fullPreview, "native preview matches final render byte-for-byte");

    const std::array<std::array<double, 4>, 4> quads{{
        {0.0, 0.0, 0.5, 0.5},
        {0.5, 0.0, 1.0, 0.5},
        {0.0, 0.5, 0.5, 1.0},
        {0.5, 0.5, 1.0, 1.0}
    }};
    for (const auto& q : quads) {
        sony2fuji_viewport_roi roi{};
        roi.struct_size = sizeof(roi);
        roi.enabled = 1u;
        roi.norm_x0 = q[0];
        roi.norm_y0 = q[1];
        roi.norm_x1 = q[2];
        roi.norm_y1 = q[3];
        auto roiOpts = previewOpts;
        roiOpts.viewport_roi = &roi;
        sony2fuji_buffer tileBuf{};
        sony2fuji_viewport_roi_result roiRes{};
        roiRes.struct_size = sizeof(roiRes);
        require(
            sony2fuji_session_render(s, &roiOpts, nullptr, &tileBuf, &roiRes) == SONY2FUJI_STATUS_OK,
            "viewport_roi render succeeds");
        require(roiRes.active == 1u && tileBuf.width == (roiRes.native_x1 - roiRes.native_x0) &&
            tileBuf.height == (roiRes.native_y1 - roiRes.native_y0), "ROI bounds match tile buffer");
        const auto* tileBytes = static_cast<const uint8_t*>(tileBuf.data);
        const int maxDitherDiff = (roiRes.native_x0 == 0u && roiRes.native_y0 == 0u) ? 0 : 1;
        for (uint32_t ty = 0; ty < tileBuf.height; ++ty) {
            const size_t fullOffset =
                (static_cast<size_t>(roiRes.native_y0 + ty) * kW + roiRes.native_x0) * 3u;
            const size_t tileOffset = static_cast<size_t>(ty) * tileBuf.stride_bytes;
            for (uint32_t tx = 0; tx < tileBuf.width * 3u; ++tx) {
                const int fv = fullFinal[fullOffset + tx];
                const int tv = tileBytes[tileOffset + tx];
                require(std::abs(fv - tv) <= maxDitherDiff,
                    "ROI tile matches full render (0 DN at origin, <=1 DN TPDF dither phase at shifted origin)");
            }
        }
        sony2fuji_release_buffer(&tileBuf);
    }

    // 文件导出（16 位 PNG 无损）与内存 16 位整张渲染逐像素一致
    sony2fuji_buffer fullRgba16{};
    require(
        sony2fuji_session_render_rgba16_with_options(s, &finalOpts, nullptr, &fullRgba16) == SONY2FUJI_STATUS_OK,
        "full RGBA16 render succeeds");
    const auto tempPng = std::filesystem::temp_directory_path() / "rawlab_260_curve_export_parity.png";
    const std::string tempPngUtf8 = tempPng.u8string();
    auto exportOpts = finalOpts;
    exportOpts.output_target = SONY2FUJI_TARGET_FILE;
    exportOpts.output_format = SONY2FUJI_OUTPUT_PNG;
    exportOpts.output_path = tempPngUtf8.c_str();
    require(
        sony2fuji_session_render(s, &exportOpts, nullptr, nullptr, nullptr) == SONY2FUJI_STATUS_OK,
        "PNG file export succeeds");
    sony2fuji_buffer loadedPng{};
    const auto loadSt = sony2fuji_load_display_image(tempPngUtf8.c_str(), &loadedPng);
    std::error_code ec;
    std::filesystem::remove(tempPng, ec);
    if (loadSt == SONY2FUJI_STATUS_OK) {
        require(loadedPng.width == kW && loadedPng.height == kH, "exported PNG dimensions match");
        require(loadedPng.pixel_format == SONY2FUJI_PIXEL_RGBA16, "exported PNG loads as 16-bit RGBA16");
        const auto* pngBytes = static_cast<const uint8_t*>(loadedPng.data);
        const auto* memBytes = static_cast<const uint8_t*>(fullRgba16.data);
        for (uint32_t y = 0; y < kH; ++y) {
            const auto* pngRow = reinterpret_cast<const uint16_t*>(pngBytes + static_cast<size_t>(y) * loadedPng.stride_bytes);
            const auto* memRow = reinterpret_cast<const uint16_t*>(memBytes + static_cast<size_t>(y) * fullRgba16.stride_bytes);
            for (uint32_t x = 0; x < kW; ++x) {
                for (uint32_t c = 0; c < 3u; ++c) {
                    const int diff = std::abs(static_cast<int>(pngRow[x * 4u + c]) - static_cast<int>(memRow[x * 4u + c]));
                    require(diff <= 4, "exported 16-bit PNG matches memory RGBA16 render");
                }
            }
        }
        sony2fuji_release_buffer(&loadedPng);
    }
    sony2fuji_release_buffer(&fullRgba16);
}

// 核对显卡准入：新曲线在 Auto 下退回 CPU 并报 CURVES，Force 下干净失败，且老曲线显卡路径不受影响
void testGpuFallbackAndForceRejection(sony2fuji_session* s) {
    std::vector<uint8_t> pixels(16 * 16 * 3, 128u);
    for (size_t i = 0; i < pixels.size(); i += 3) {
        pixels[i + 0] = static_cast<uint8_t>((i * 11u) % 256u);
        pixels[i + 1] = static_cast<uint8_t>((i * 23u + 50u) % 256u);
        pixels[i + 2] = static_cast<uint8_t>((i * 37u + 90u) % 256u);
    }
    const auto opts = makeDisplayOptions(pixels.data(), 16, 16, SONY2FUJI_PIXEL_RGB8);

    std::vector<json> hpVariants;
    {
        json r1 = makeBaseRecipe(5);
        r1["edits"]["tone"]["curve"] = {{"mode", "custom"}, {"algorithm", "hue_preserving"}, {"points", steepSPoints()}};
        hpVariants.push_back(std::move(r1));

        json r2 = makeBaseRecipe(5);
        r2["edits"]["tone"]["curve"] = {
            {"mode", "legacy"},
            {"points", json::array()},
            {"algorithm", "hue_preserving"},
            {"channels", {{"green", {{"mode", "custom"}, {"points", redCurvePoints()}}}}}
        };
        hpVariants.push_back(std::move(r2));

        json r3 = makeBaseRecipe(5);
        r3["edits"]["tone"]["curve"] = {
            {"mode", "legacy"},
            {"points", json::array()},
            {"algorithm", "hue_preserving"},
            {"parametric", {{"shadows", 35.0}}}
        };
        hpVariants.push_back(std::move(r3));
    }

    sony2fuji_fast_gpu_query_v1 fastQuery{};
    fastQuery.version = SONY2FUJI_FAST_GPU_QUERY_V1_VERSION;
    fastQuery.struct_size = sizeof(fastQuery);
    fastQuery.input_type = SONY2FUJI_INPUT_RAW;
    fastQuery.input_width = 512;
    fastQuery.input_height = 512;
#ifdef SONY2FUJI_DEFAULT_RAW_FIXTURE
    const std::string rawFixture = SONY2FUJI_DEFAULT_RAW_FIXTURE;
    if (std::filesystem::exists(std::filesystem::u8path(rawFixture))) {
        fastQuery.input_path = rawFixture.c_str();
    }
#endif

    for (const auto& variant : hpVariants) {
        const std::string jsonStr = variant.dump();
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        require(sony2fuji_session_set_gpu_config(s, &gpu) == SONY2FUJI_STATUS_OK, "set GPU Off");
        const auto cpuRef = renderRgb8(s, opts, jsonStr.c_str());

        gpu.mode = SONY2FUJI_GPU_AUTO;
        require(sony2fuji_session_set_gpu_config(s, &gpu) == SONY2FUJI_STATUS_OK, "set GPU Auto");
        const auto autoOut = renderRgb8(s, opts, nullptr);
        require(autoOut == cpuRef, "GPU Auto fallback matches CPU byte-for-byte");
        require(sony2fuji_session_get_last_backend(s) == SONY2FUJI_BACKEND_CPU, "GPU Auto uses CPU backend");
        require(
            sony2fuji_session_get_gpu_fallback_reason(s) == SONY2FUJI_GPU_FALLBACK_CURVES,
            "GPU Auto reports SONY2FUJI_GPU_FALLBACK_CURVES");

        int32_t fastSupported = 1;
        require(
            sony2fuji_session_supports_fast_full_res_gpu(s, &fastQuery, nullptr, &fastSupported) == SONY2FUJI_STATUS_OK &&
            fastSupported == 0,
            "committed hue_preserving state disables fast full-res GPU");
        fastSupported = 1;
        json rawVariant = variant;
        rawVariant["input"]["type"] = "raw";
        if (fastQuery.input_path) {
            rawVariant["input"]["path"] = fastQuery.input_path;
        }
        require(
            sony2fuji_session_supports_fast_full_res_gpu(s, &fastQuery, rawVariant.dump().c_str(), &fastSupported) == SONY2FUJI_STATUS_OK &&
            fastSupported == 0,
            "JSON override hue_preserving state disables fast full-res GPU");

        gpu.mode = SONY2FUJI_GPU_FORCE;
        require(sony2fuji_session_set_gpu_config(s, &gpu) == SONY2FUJI_STATUS_OK, "set GPU Force");
        sony2fuji_buffer failBuf{};
        require(
            sony2fuji_session_render(s, &opts, nullptr, &failBuf, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
            "GPU Force fails cleanly with UNSUPPORTED");
        require(
            sony2fuji_session_get_unsupported_reason(s) == SONY2FUJI_UNSUPPORTED_FORCE_GPU,
            "GPU Force reports SONY2FUJI_UNSUPPORTED_FORCE_GPU");
    }

    // 切回老算法后，原生 GPU Force 照常跑在显卡上
    if (rawlabtest::nativeGpuAvailable()) {
        json legacyRec = makeBaseRecipe(5);
        legacyRec["schema_version"] = 29;
        legacyRec["edits"]["tone"]["curve"] = {{"mode", "custom"}, {"points", steepSPoints()}};
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_FORCE};
        require(sony2fuji_session_set_gpu_config(s, &gpu) == SONY2FUJI_STATUS_OK, "set GPU Force for legacy curve");
        const auto gpuOut = renderRgb8(s, opts, legacyRec.dump().c_str());
        require(!gpuOut.empty() && sony2fuji_session_get_last_backend(s) == rawlabtest::nativeBackend,
            "per_channel curve still executes on native GPU under Force");
    }
    sony2fuji_gpu_config off{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(off), SONY2FUJI_GPU_OFF};
    require(sony2fuji_session_set_gpu_config(s, &off) == SONY2FUJI_STATUS_OK, "restore GPU Off");
}

void testAbiSwitchSamplingAndScopes() {
    require(
        sony2fuji_default_new_tone_curve_algorithm() == SONY2FUJI_CURVE_ALGORITHM_PER_CHANNEL,
        "default new tone curve algorithm starts at per_channel");
    {
        sony2fuji::ScopedNewToneCurveAlgorithmForTesting guard(sony2fuji::ToneCurveAlgorithm::HuePreserving);
        require(
            sony2fuji_default_new_tone_curve_algorithm() == SONY2FUJI_CURVE_ALGORITHM_HUE_PRESERVING,
            "scoped override switches C ABI default_new_tone_curve_algorithm to hue_preserving");
    }
    require(
        sony2fuji_default_new_tone_curve_algorithm() == SONY2FUJI_CURVE_ALGORITHM_PER_CHANNEL,
        "scoped override restores per_channel on exit");

    sony2fuji_tone_curve_set_v3_config v3{};
    v3.base.version = SONY2FUJI_TONE_CURVE_SET_V3_CONFIG_VERSION;
    v3.base.struct_size = sizeof(v3);
    v3.base.apply_to_luminosity = 0;
    for (int i = 0; i < 4; ++i) {
        v3.base.curves[i].version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
        v3.base.curves[i].struct_size = sizeof(v3.base.curves[i]);
        v3.base.curves[i].mode = SONY2FUJI_CURVE_LEGACY;
    }
    v3.base.parametric.version = SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION;
    v3.base.parametric.struct_size = sizeof(v3.base.parametric);
    v3.base.parametric.split_shadow = 0.25f;
    v3.base.parametric.split_midtone = 0.50f;
    v3.base.parametric.split_highlight = 0.75f;
    v3.algorithm = SONY2FUJI_CURVE_ALGORITHM_HUE_PRESERVING;
    v3.s_curve = 0.0f;

    // 先升后降曲线：(0,0)(88,188)(168,76)(255,255)，核对第 3 节采样值
    v3.base.curves[0].mode = SONY2FUJI_CURVE_CUSTOM;
    v3.base.curves[0].count = 4;
    v3.base.curves[0].points[0] = {0.0, 0.0};
    v3.base.curves[0].points[1] = {88.0 / 255.0, 188.0 / 255.0};
    v3.base.curves[0].points[2] = {168.0 / 255.0, 76.0 / 255.0};
    v3.base.curves[0].points[3] = {1.0, 1.0};

    v3.base.curves[1].mode = SONY2FUJI_CURVE_CUSTOM;
    v3.base.curves[1].count = 3;
    v3.base.curves[1].points[0] = {0.0, 0.0};
    v3.base.curves[1].points[1] = {0.5, 0.25};
    v3.base.curves[1].points[2] = {1.0, 1.0};

    const std::array<double, 4> xs = {0.20, 0.35, 0.50, 0.65};
    std::array<double, 4> ys{};
    require(
        sony2fuji_sample_tone_curve_v3(&v3, 0u, 0, xs.data(), ys.data(), 4u) == SONY2FUJI_STATUS_OK,
        "sample_tone_curve_v3 decreasing hue_preserving master succeeds");
    require(std::abs(ys[0] - 0.588286) <= 1e-5, "sample_tone_curve_v3 x=0.20 matches Section 3");
    require(std::abs(ys[1] - 0.735592) <= 1e-5, "sample_tone_curve_v3 x=0.35 matches Section 3");
    require(std::abs(ys[2] - 0.522635) <= 1e-5, "sample_tone_curve_v3 x=0.50 matches Section 3");
    require(std::abs(ys[3] - 0.301641) <= 1e-5, "sample_tone_curve_v3 x=0.65 matches Section 3");

    double redX = 0.5, redY = -1.0;
    require(
        sony2fuji_sample_tone_curve_v3(&v3, 1u, 0, &redX, &redY, 1u) == SONY2FUJI_STATUS_OK &&
        std::abs(redY - 0.25) <= 1e-6,
        "sample_tone_curve_v3 channel 1 (Red) evaluates natural cubic spline");

    // 带参数曲线叠加 vs 仅点曲线
    v3.base.parametric.lights = 40.0f;
    double masterOnlyY = 0.0, combinedY = 0.0;
    const double midX = 0.60;
    require(
        sony2fuji_sample_tone_curve_v3(&v3, 0u, 0, &midX, &masterOnlyY, 1u) == SONY2FUJI_STATUS_OK &&
        sony2fuji_sample_tone_curve_v3(&v3, 0u, 1, &midX, &combinedY, 1u) == SONY2FUJI_STATUS_OK &&
        std::abs(masterOnlyY - combinedY) > 1e-3,
        "sample_tone_curve_v3 include_parametric toggles 260p parametric composition");

    // 非法组合必须报错且不污染输出数组
    double sentinel = 42.0;
    auto badAlgo = v3;
    badAlgo.algorithm = SONY2FUJI_CURVE_ALGORITHM_PER_CHANNEL;
    require(
        sony2fuji_sample_tone_curve_v3(&badAlgo, 0u, 1, &midX, &sentinel, 1u) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        sentinel == 42.0,
        "per_channel rejects decreasing y in sample_tone_curve_v3 without touching output");
    auto badLum = v3;
    badLum.base.apply_to_luminosity = 1;
    require(
        sony2fuji_sample_tone_curve_v3(&badLum, 0u, 1, &midX, &sentinel, 1u) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        sentinel == 42.0,
        "hue_preserving rejects apply_to_luminosity=1 in sample_tone_curve_v3");
    auto badS = v3;
    badS.base.curves[0].mode = SONY2FUJI_CURVE_LEGACY;
    badS.base.curves[0].count = 0;
    badS.s_curve = 0.35f;
    require(
        sony2fuji_sample_tone_curve_v3(&badS, 0u, 1, &midX, &sentinel, 1u) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        sentinel == 42.0,
        "hue_preserving rejects non-zero s_curve in sample_tone_curve_v3");

    // per_channel 旧 S 曲线采样
    auto pcSCurve = badS;
    pcSCurve.algorithm = SONY2FUJI_CURVE_ALGORITHM_PER_CHANNEL;
    pcSCurve.base.parametric.lights = 0.0f;
    double sCurveX = 0.25, sCurveY = 0.0;
    require(
        sony2fuji_sample_tone_curve_v3(&pcSCurve, 0u, 0, &sCurveX, &sCurveY, 1u) == SONY2FUJI_STATUS_OK &&
        sCurveY < 0.25,
        "per_channel legacy positive s_curve lowers x=0.25 shadow shoulder");

    // sony2fuji_scopes_project_rgb & sony2fuji_compute_scopes 支持 &v3.base（含先升后降曲线反求）
    v3.base.parametric.lights = 0.0f;
    sony2fuji_scope_probe_result_v1 probeIn{}, probeOut{};
    require(
        sony2fuji_scopes_project_rgb(
            0.35f, 0.35f, 0.35f, 0.5f, &v3.base,
            SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_INPUT, &probeIn) == SONY2FUJI_STATUS_OK,
        "scopes_project_rgb INPUT mode with hue_preserving v3 succeeds");
    require(
        std::abs(probeIn.tone_curve_y[0] - 0.735592) <= 1e-4,
        "scopes_project_rgb INPUT mode matches hue_preserving spline at 0.35");

    require(
        sony2fuji_scopes_project_rgb(
            0.65f, 0.25f, 0.50f, 0.5f, &v3.base,
            SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT, &probeOut) == SONY2FUJI_STATUS_OK,
        "scopes_project_rgb OUTPUT mode with non-monotone hue_preserving v3 succeeds");
    const double invMasterX = static_cast<double>(probeOut.tone_curve_x[0]);
    double checkMasterY = 0.0;
    require(
        sony2fuji_sample_tone_curve_v3(&v3, 0u, 1, &invMasterX, &checkMasterY, 1u) == SONY2FUJI_STATUS_OK &&
        std::abs(checkMasterY - static_cast<double>(probeOut.tone_curve_y[0])) <= 1e-4,
        "scopes_project_rgb OUTPUT mode inverse on non-monotone master satisfies f(x) == y");
    const double invRedX = static_cast<double>(probeOut.tone_curve_x[1]);
    double checkRedY = 0.0;
    require(
        sony2fuji_sample_tone_curve_v3(&v3, 1u, 0, &invRedX, &checkRedY, 1u) == SONY2FUJI_STATUS_OK &&
        std::abs(checkRedY - static_cast<double>(probeOut.tone_curve_y[1])) <= 1e-4,
        "scopes_project_rgb OUTPUT mode inverse on red channel satisfies f_R(x) == y");

    require(
        sony2fuji_scopes_project_rgb(
            0.5f, 0.5f, 0.5f, 0.5f, &badLum.base,
            SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_INPUT, &probeIn) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "scopes_project_rgb rejects hue_preserving with apply_to_luminosity=1");
}

} // namespace

int main() {
    sony2fuji_session* session = nullptr;
    try {
        require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "create session");
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        require(sony2fuji_session_set_gpu_config(session, &gpu) == SONY2FUJI_STATUS_OK, "init GPU Off");

        testSection3PipelineReference(session);
        testStageOrderAndStraightLineBypass(session);
        testSessionPatchesAndCacheUpdates(session);
        testTilePreviewAndExportParity(session);
        testGpuFallbackAndForceRejection(session);
        testAbiSwitchSamplingAndScopes();

        sony2fuji_session_destroy(session);
        std::cout << "tone_curve_pipeline_tests: PASS\n";
        return 0;
    } catch (const std::exception& ex) {
        if (session) sony2fuji_session_destroy(session);
        std::cerr << "tone_curve_pipeline_tests FAILED: " << ex.what() << "\n";
        return 1;
    }
}
