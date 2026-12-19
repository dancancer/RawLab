#include "domain/recipe/adjustment_transfer.h"
#include "domain/effects/photo_local_masks.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/color/photo_point_color.h"
#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_state.h"
#include "nlohmann/json.hpp"
#include "platform/file_lock.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/gui_store.h"
#include "domain/recipe/params_binary_tlv.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++gFailures;
    }
}

bool near(float a, float b, float eps = 1.0e-3f) {
    return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= eps;
}

sony2fuji::ImageData makeGradientTestImage(int w, int h) {
    sony2fuji::ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / float(w);
            const float v = (y + 0.5f) / float(h);
            img.at(x, y) = sony2fuji::RGB(0.05f + 0.5f * u, 0.08f + 0.35f * v, 0.04f + 0.4f * (1.0f - u));
        }
    }
    return img;
}

std::vector<uint8_t> makeSolidSrgbBuffer(int w, int h, uint8_t r, uint8_t g, uint8_t b, int ch = 3) {
    std::vector<uint8_t> buf(size_t(w) * h * ch);
    for (int i = 0; i < w * h; ++i) {
        buf[i * ch + 0] = r;
        buf[i * ch + 1] = g;
        buf[i * ch + 2] = b;
        if (ch == 4) buf[i * ch + 3] = 255u;
    }
    return buf;
}

void testSubComponentsAndBooleans() {
    using namespace sony2fuji;
    // 1. Linear gradient + Radial gradient midpoint + Invert + Subtract + Intersect + Inverted Empty Layer
    const int w = 64, h = 64;
    ImageData base = makeGradientTestImage(w, h);
    for (auto& px : base.pixels) px = RGB(0.2f, 0.2f, 0.2f);

    // Linear gradient top (0,0) -> bottom (0,1), exposureEv = +1.0
    LocalMaskStackOptions linOpts;
    LocalMaskLayer linLayer;
    linLayer.id = "lin";
    linLayer.adjustments.exposureEv = 1.0f;
    MaskComponent cLin;
    cLin.id = "c1";
    cLin.kind = MaskComponentKind::LinearGradient;
    cLin.linear.start = {0.5f, 0.0f};
    cLin.linear.end = {0.5f, 1.0f};
    cLin.linear.feather = 100.0f;
    linLayer.components.push_back(cLin);
    linOpts.layers.push_back(linLayer);

    ImageData linImg = base;
    applyLocalMasks(linImg, linOpts);
    check(linImg.at(32, 0).r > linImg.at(32, 63).r + 0.15f, "Linear gradient strongest at start and weakest at end");

    // Radial gradient midpoint check: midpoint = 25 shrinks core vs midpoint = 75 pushes 50% outward
    auto runRadialMid = [&](float midpoint) {
        LocalMaskStackOptions opts;
        LocalMaskLayer l;
        l.id = "rad";
        l.adjustments.exposureEv = 1.0f;
        MaskComponent c;
        c.id = "r1";
        c.kind = MaskComponentKind::RadialGradient;
        c.radial.center = {0.5f, 0.5f};
        c.radial.radiusX = 0.4f;
        c.radial.radiusY = 0.4f;
        c.radial.feather = 100.0f;
        c.radial.midpoint = midpoint;
        l.components.push_back(c);
        opts.layers.push_back(l);
        ImageData img = base;
        applyLocalMasks(img, opts);
        return img.at(32 + 12, 32).r; // d = 12/64 / 0.4 = 0.46875 in transition band
    };
    const float rLowMid = runRadialMid(20.0f);
    const float rHighMid = runRadialMid(80.0f);
    check(rHighMid > rLowMid + 0.02f, "Radial midpoint shifts 50% falloff outward");

    // Inverted empty-component layer -> amount * 0.01f everywhere
    LocalMaskStackOptions invEmpty;
    LocalMaskLayer invLayer;
    invLayer.id = "inv_empty";
    invLayer.inverted = true;
    invLayer.amount = 50.0f;
    invLayer.adjustments.exposureEv = 1.0f;
    invEmpty.layers.push_back(invLayer);
    ImageData invImg = base;
    applyLocalMasks(invImg, invEmpty);
    check(near(invImg.at(0, 0).r, 0.3f, 0.005f) && near(invImg.at(63, 63).r, 0.3f, 0.005f),
        "Inverted empty-component layer scales uniform adjustment by amount * 0.01");

    // Subtract + Intersect Porter-Duff checks
    LocalMaskStackOptions boolOpts;
    LocalMaskLayer bl;
    bl.id = "bool";
    bl.adjustments.exposureEv = 1.0f;
    MaskComponent addComp;
    addComp.id = "add";
    addComp.kind = MaskComponentKind::RadialGradient;
    addComp.radial = {{0.5f, 0.5f}, 0.4f, 0.4f, 0.0f, 0.0f, 50.0f};
    MaskComponent subComp;
    subComp.id = "sub";
    subComp.op = MaskBooleanOp::Subtract;
    subComp.kind = MaskComponentKind::RadialGradient;
    subComp.radial = {{0.5f, 0.5f}, 0.15f, 0.15f, 0.0f, 0.0f, 50.0f};
    bl.components = {addComp, subComp};
    boolOpts.layers.push_back(bl);
    ImageData boolImg = base;
    applyLocalMasks(boolImg, boolOpts);
    check(near(boolImg.at(32, 32).r, 0.2f, 0.002f), "Subtract punches hole at center");
    check(near(boolImg.at(32 + 16, 32).r, 0.4f, 0.01f), "Ring outside subtract retains Add weight");
    check(near(boolImg.at(0, 0).r, 0.2f, 0.002f), "Tight bbox radial zeroed outside bounds");

    // Intersect + comp.inverted breaks tight bbox and produces non-trivial region outside subcomp
    LocalMaskStackOptions interOpts;
    LocalMaskLayer il;
    il.id = "inter";
    il.adjustments.exposureEv = 1.0f;
    MaskComponent cA;
    cA.id = "a";
    cA.kind = MaskComponentKind::RadialGradient;
    cA.radial = {{0.5f, 0.5f}, 0.45f, 0.45f, 0.0f, 0.0f, 50.0f};
    MaskComponent cB;
    cB.id = "b";
    cB.op = MaskBooleanOp::Intersect;
    cB.inverted = true;
    cB.kind = MaskComponentKind::RadialGradient;
    cB.radial = {{0.5f, 0.5f}, 0.15f, 0.15f, 0.0f, 0.0f, 50.0f};
    il.components = {cA, cB};
    interOpts.layers.push_back(il);
    ImageData interImg = base;
    applyLocalMasks(interImg, interOpts);
    check(near(interImg.at(32, 32).r, 0.2f, 0.002f) && near(interImg.at(32 + 16, 32).r, 0.4f, 0.01f),
        "Intersect with inverted radial component preserves donut without tight-bbox error");

    // ColorRange (matches PointColor HSB) + LowSatProtect
    ImageData colorImg(4, 1);
    colorImg.at(0, 0) = RGB(0.8f, 0.02f, 0.02f); // saturated red
    colorImg.at(1, 0) = RGB(0.3f, 0.3f, 0.3f);   // neutral gray
    colorImg.at(2, 0) = RGB(0.02f, 0.8f, 0.02f); // green
    colorImg.at(3, 0) = RGB(0.02f, 0.02f, 0.8f); // blue
    LocalMaskStackOptions crOpts;
    LocalMaskLayer crL;
    crL.id = "cr";
    crL.adjustments.saturation = -0.8f;
    MaskComponent crC;
    crC.id = "red_range";
    crC.kind = MaskComponentKind::ColorRange;
    crC.colorRange = {0.0f, 0.9f, 0.9f, 40.0f, 40.0f, 50.0f, 80.0f};
    MaskComponent lsp;
    lsp.id = "lsp";
    lsp.op = MaskBooleanOp::Subtract;
    lsp.kind = MaskComponentKind::LowSatProtect;
    lsp.lowSatProtect = {0.35f, 0.25f, 100.0f};
    crL.components = {crC, lsp};
    crOpts.layers.push_back(crL);
    ImageData crOut = colorImg;
    applyLocalMasks(crOut, crOpts);
    check(crOut.at(0, 0).g > colorImg.at(0, 0).g + 0.05f, "ColorRange desaturates matching saturated red");
    check(near(crOut.at(1, 0).r, 0.3f, 1e-4f), "LowSatProtect leaves neutral gray untouched");
    check(near(crOut.at(2, 0).g, 0.8f, 1e-3f), "ColorRange rejects unrelated hue");

    // Edge-Aware Brush: stroke with autoMask selects similar color and rejects strong edge
    ImageData edgeImg(32, 32);
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            edgeImg.at(x, y) = (x < 16) ? RGB(0.6f, 0.1f, 0.1f) : RGB(0.05f, 0.6f, 0.1f);
        }
    }
    LocalMaskStackOptions brOpts;
    LocalMaskLayer brL;
    brL.id = "brush";
    brL.adjustments.exposureEv = 1.0f;
    MaskComponent brC;
    brC.id = "b";
    brC.kind = MaskComponentKind::Brush;
    BrushStroke st;
    st.radius = 0.25f;
    st.feather = 20.0f;
    st.autoMask = true;
    st.points = {{0.35f, 0.5f}, {0.42f, 0.5f}};
    BrushStroke eraseSt;
    eraseSt.radius = 0.08f;
    eraseSt.feather = 0.0f;
    eraseSt.erase = true;
    eraseSt.points = {{0.28f, 0.5f}};
    brC.brush.strokes = {st, eraseSt};
    brL.components.push_back(brC);
    brOpts.layers.push_back(brL);
    ImageData brOut = edgeImg;
    applyLocalMasks(brOut, brOpts);
    check(brOut.at(13, 16).r > 0.95f, "AutoMask brush boosts matched color inside radius");
    check(brOut.at(17, 16).g < 0.70f, "AutoMask brush rejects cross-edge dissimilar color even within radius");
    check(near(brOut.at(9, 16).r, 0.6f, 0.05f), "Erase stroke punches back inside brush");

    // LuminanceRange sub-component checks (low/high + lowFeather/highFeather transitions)
    ImageData lumImg(4, 1);
    lumImg.at(0, 0) = RGB(0.005f, 0.005f, 0.005f); // sRGB ~0.064 (below low - lowFeather = 0.25)
    lumImg.at(1, 0) = RGB(0.07f, 0.07f, 0.07f);    // sRGB ~0.296 (inside lowFeather [0.25, 0.40])
    lumImg.at(2, 0) = RGB(0.25f, 0.25f, 0.25f);    // sRGB ~0.537 (inside full core [0.40, 0.80])
    lumImg.at(3, 0) = RGB(0.90f, 0.90f, 0.90f);    // sRGB ~0.955 (above high + highFeather = 0.90)
    LocalMaskStackOptions lumOpts;
    LocalMaskLayer lumL;
    lumL.id = "lum_only";
    lumL.adjustments.exposureEv = 1.0f;
    MaskComponent lumC;
    lumC.id = "lr";
    lumC.kind = MaskComponentKind::LuminanceRange;
    lumC.luminanceRange = {0.40f, 0.80f, 0.15f, 0.10f};
    lumL.components.push_back(lumC);
    lumOpts.layers.push_back(lumL);
    ImageData lumOut = lumImg;
    applyLocalMasks(lumOut, lumOpts);
    check(near(lumOut.at(0, 0).r, 0.005f, 1e-5f), "LuminanceRange leaves pixels below low-lowFeather untouched");
    check(lumOut.at(1, 0).r > 0.07f + 0.005f && lumOut.at(1, 0).r < 0.14f - 0.005f,
        "LuminanceRange smoothly feathers transition band");
    check(near(lumOut.at(2, 0).r, 0.50f, 1e-3f), "LuminanceRange applies full weight inside [low, high]");
    check(near(lumOut.at(3, 0).r, 0.90f, 1e-5f), "LuminanceRange leaves pixels above high+highFeather untouched");

    // Zero-overhead exact bypass when inactive
    LocalMaskStackOptions inactiveOpts;
    LocalMaskLayer disL = linLayer;
    disL.enabled = false;
    inactiveOpts.layers.push_back(disL);
    ImageData bypassImg = base;
    applyLocalMasks(bypassImg, inactiveOpts);
    for (size_t i = 0; i < base.pixels.size(); ++i) {
        if (bypassImg.pixels[i].r != base.pixels[i].r ||
            bypassImg.pixels[i].g != base.pixels[i].g ||
            bypassImg.pixels[i].b != base.pixels[i].b) {
            check(false, "Inactive stack bypasses bit-identically");
            break;
        }
    }
}

void test16OperatorsAndExtendedRangeHeadroom() {
    using namespace sony2fuji;
    // Highlight headroom above 1.0f in working linear space must not be clipped at 1.0f!
    ImageData hdrWork(4, 4);
    for (auto& px : hdrWork.pixels) px = RGB(3.0f, 2.5f, 2.0f);

    LocalMaskStackOptions idOpts;
    LocalMaskLayer idL;
    idL.id = "neutral_id";
    idL.inverted = true;
    idL.adjustments.saturation = 0.01f; // minimal active op to engage extended pipeline
    idOpts.layers.push_back(idL);
    ImageData roundtrip = hdrWork;
    applyLocalMasks(roundtrip, idOpts);
    check(roundtrip.at(1, 1).r > 2.8f && roundtrip.at(1, 1).b > 1.85f,
        "Extended-range linear->sRGB->linear preserves >1.0 RAW highlight headroom");

    LocalMaskStackOptions recOpts;
    LocalMaskLayer recL;
    recL.id = "hl_rec";
    recL.inverted = true;
    recL.adjustments.highlights = -1.0f;
    recOpts.layers.push_back(recL);
    ImageData recovered = hdrWork;
    applyLocalMasks(recovered, recOpts);
    check(recovered.at(1, 1).r < hdrWork.at(1, 1).r - 0.5f && recovered.at(1, 1).r > 1.0f,
        "Negative highlights smoothly scales down HDR headroom without flat-top clipping");

    // Exercise all 16 operators on textured gradient image without NaN/Inf and verify non-trivial delta
    ImageData grad = makeGradientTestImage(48, 48);
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 48; ++x) {
            if (((x + y) & 1) == 0) {
                grad.at(x, y).r *= 1.15f;
                grad.at(x, y).g *= 1.15f;
                grad.at(x, y).b *= 1.15f;
            }
        }
    }
    LocalMaskStackOptions all16;
    LocalMaskLayer l16;
    l16.id = "all16";
    l16.inverted = true;
    auto& a = l16.adjustments;
    a.exposureEv = 0.25f;
    a.temperature = 15.0f;
    a.tint = -10.0f;
    a.dehaze = 0.25f;
    a.highlights = -0.3f;
    a.shadows = 0.35f;
    a.whitePoint = 0.2f;
    a.blackPoint = -0.15f;
    a.contrast = 0.3f;
    a.toneCurve.mode = ToneCurveMode::Custom;
    a.toneCurve.count = 3;
    a.toneCurve.points[0] = {0.0, 0.0};
    a.toneCurve.points[1] = {0.5, 0.58};
    a.toneCurve.points[2] = {1.0, 1.0};
    a.hueShift = 12.0f;
    a.saturation = 0.2f;
    a.denoise = 0.4f;
    a.clarity = 0.35f;
    a.texture = 0.3f;
    a.sharpening = 0.4f;
    all16.layers.push_back(l16);
    ImageData out16 = grad;
    applyLocalMasks(out16, all16);
    bool finiteAll = true;
    float maxDiff = 0.0f;
    for (size_t i = 0; i < grad.pixels.size(); ++i) {
        const RGB& p = out16.pixels[i];
        if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) {
            finiteAll = false;
            break;
        }
        maxDiff = std::max(maxDiff, std::abs(p.r - grad.pixels[i].r));
    }
    check(finiteAll && maxDiff > 0.05f, "All 16 operators run finite and produce expected adjustment");
}

void testMaskOverlayAbiValidationAndIsolation() {
    using namespace sony2fuji;
    const int w = 64, h = 48;
    auto baseBuf = makeSolidSrgbBuffer(w, h, 80, 120, 160, 4);

    Pipeline pipe;
    sony2fuji_session* sess = nullptr;
    check(sony2fuji_session_create(&sess) == SONY2FUJI_STATUS_OK && sess != nullptr, "create C ABI session");

    std::string stateJson = R"json({
        "schema_version": 22,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "edits": {
            "exposure": {"mode": "preview", "ev": 0.0},
            "local_masks": {
                "layers": [
                    {
                        "id": "layer_a",
                        "name": "Top Grad",
                        "enabled": true,
                        "inverted": false,
                        "amount": 100.0,
                        "components": [
                            {
                                "id": "lin_top",
                                "kind": "linear_gradient",
                                "op": "add",
                                "enabled": true,
                                "inverted": false,
                                "opacity": 100.0,
                                "linear": {"start": {"x": 0.5, "y": 0.0}, "end": {"x": 0.5, "y": 1.0}, "feather": 100.0}
                            }
                        ],
                        "adjustments": {}
                    },
                    {
                        "id": "layer_empty_inv",
                        "name": "Empty Inv",
                        "enabled": true,
                        "inverted": true,
                        "amount": 40.0,
                        "components": [],
                        "adjustments": {"exposure_ev": 1.0}
                    }
                ]
            }
        }
    })json";

    sony2fuji_render_options_v1 ro{};
    ro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    ro.struct_size = sizeof(ro);
    ro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    ro.input_pixels = baseBuf.data();
    ro.input_width = uint32_t(w);
    ro.input_height = uint32_t(h);
    ro.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
    ro.input_color_space = SONY2FUJI_COLOR_SRGB;
    ro.output_target = SONY2FUJI_TARGET_BUFFER;
    ro.output_format = SONY2FUJI_OUTPUT_RGBA8;
    ro.size_mode = SONY2FUJI_SIZE_NATIVE;
    ro.intent = SONY2FUJI_INTENT_PREVIEW;

    sony2fuji_mask_overlay_options_v1 mo{};
    mo.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
    mo.struct_size = sizeof(mo);
    mo.layer_index = 0;
    mo.opacity = 1.0f;
    mo.apply_geometry = 1u;

    sony2fuji_buffer outOv{};
    // Missing committed state must fail cleanly
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &outOv) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "renderMaskOverlay rejects missing committed edit state");

    // Commit edit state via render
    sony2fuji_buffer rendered{};
    const auto rSt = sony2fuji_session_render(sess, &ro, stateJson.c_str(), &rendered, nullptr);
    check(rSt == SONY2FUJI_STATUS_OK, "commit edit state via render");
    check(rendered.width == uint32_t(w) && rendered.height == uint32_t(h), "baseline render matches dims");

    // Validation checks: target != buffer, apply_geometry==0 + roi, RGBA16 base, overlap BEFORE zeroing out_overlay
    ro.output_target = SONY2FUJI_TARGET_FILE;
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &outOv) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "rejects TARGET_FILE");
    ro.output_target = SONY2FUJI_TARGET_BUFFER;

    sony2fuji_viewport_roi roi{};
    roi.struct_size = sizeof(roi);
    roi.enabled = 1u;
    roi.norm_x1 = 0.5;
    roi.norm_y1 = 0.5;
    ro.viewport_roi = &roi;
    mo.apply_geometry = 0u;
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &outOv) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "rejects apply_geometry == 0 with enabled viewport_roi");
    ro.viewport_roi = nullptr;
    mo.apply_geometry = 1u;

    // Overlap check: sentinels inside base must NOT be clobbered when base == out_overlay or aliased!
    sony2fuji_buffer sentinelBuf{};
    sentinelBuf.data = baseBuf.data();
    sentinelBuf.size_bytes = baseBuf.size();
    sentinelBuf.width = uint32_t(w);
    sentinelBuf.height = uint32_t(h);
    sentinelBuf.stride_bytes = uint32_t(w * 4);
    sentinelBuf.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, &sentinelBuf, &sentinelBuf) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        sentinelBuf.data == baseBuf.data() && sentinelBuf.width == uint32_t(w),
        "rejects base_image == out_overlay BEFORE zeroing");

    // Reject RGBA16 base_image
    std::vector<uint16_t> rgba16Buf(size_t(w) * h * 4u, 32768u);
    sony2fuji_buffer base16{};
    base16.data = rgba16Buf.data();
    base16.size_bytes = rgba16Buf.size() * sizeof(uint16_t);
    base16.width = uint32_t(w);
    base16.height = uint32_t(h);
    base16.pixel_format = SONY2FUJI_PIXEL_RGBA16;
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, &base16, &outOv) == SONY2FUJI_STATUS_UNSUPPORTED,
        "rejects RGBA16 base_image with UNSUPPORTED");

    // Missing layer_id / out-of-range layer_index
    mo.layer_id = "does_not_exist";
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &outOv) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "rejects unknown layer_id");
    mo.layer_id = nullptr;
    mo.layer_index = 99;
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &outOv) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "rejects out-of-range layer_index");

    // Layer 0 with inactive adjustments still previews magenta! Base nullptr -> pure RGBA8
    mo.layer_index = 0;
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &outOv) == SONY2FUJI_STATUS_OK,
        "layer 0 with inactive adjustments succeeds");
    const auto* ovBytes = static_cast<const uint8_t*>(outOv.data);
    check(ovBytes != nullptr, "pure RGBA8 overlay allocates buffer");
    if (ovBytes != nullptr) {
        check(ovBytes[3] > 230u && ovBytes[(size_t(h - 1) * w) * 4u + 3u] < 25u,
            "pure RGBA8 overlay alpha tracks top->bottom linear gradient");
        check(ovBytes[0] == 255u && std::abs(int(ovBytes[1]) - 38) <= 1 && std::abs(int(ovBytes[2]) - 191) <= 1,
            "default RawLab magenta tint (1.0, 0.15, 0.75)");
    }
    sony2fuji_release_buffer(&outOv);

    // Base RGBA8 preserves original alpha channel & uses layer_id precedence
    std::vector<uint8_t> customAlpha = makeSolidSrgbBuffer(w, h, 80u, 120u, 160u, 4);
    for (int i = 0; i < w * h; ++i) customAlpha[i * 4 + 3] = 200u;
    sony2fuji_buffer customBaseBuf{customAlpha.data(), customAlpha.size(), uint32_t(w), uint32_t(h), uint32_t(w * 4), SONY2FUJI_PIXEL_RGBA8};
    mo.layer_index = 0;
    mo.layer_id = "layer_empty_inv";
    mo.opacity = 1.0f;
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, &customBaseBuf, &outOv) == SONY2FUJI_STATUS_OK,
        "layer_id takes precedence over layer_index and composites onto RGBA8");
    const auto* compBytes = static_cast<const uint8_t*>(outOv.data);
    check(compBytes != nullptr, "RGBA8 composite allocates buffer");
    if (compBytes != nullptr) {
        check(compBytes[3] == 200u, "RGBA8 composite preserves base_image pixel alpha untouched");
        check(compBytes[0] > 80u, "inverted empty layer tint applies uniformly");
    }
    sony2fuji_release_buffer(&outOv);

    // Domain separation: post-look base_image colors do NOT trick ColorRange/LuminanceRange overlay!
    std::vector<uint8_t> trickedBase = makeSolidSrgbBuffer(w, h, 255u, 0u, 0u, 4); // bright red look base
    // Meanwhile input_pixels is neutral gray (128,128,128) -> stage [5] has neutral low saturation, NOT red!
    auto grayInput = makeSolidSrgbBuffer(w, h, 128u, 128u, 128u, 4);
    ro.input_pixels = grayInput.data();
    std::string crStateJson = R"json({
        "schema_version": 22,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "edits": {
            "local_masks": {
                "layers": [{
                    "id": "red_only",
                    "enabled": true,
                    "amount": 100.0,
                    "components": [{
                        "id": "cr",
                        "kind": "color_range",
                        "color_range": {"src_hue": 0.0, "src_saturation": 1.0, "src_luminance": 1.0, "range": 30.0, "hue_range": 30.0, "sat_range": 30.0, "lum_range": 30.0}
                    }],
                    "adjustments": {"exposure_ev": 1.0}
                }]
            }
        }
    })json";
    sony2fuji_buffer grayRendered{};
    check(sony2fuji_session_render(sess, &ro, crStateJson.c_str(), &grayRendered, nullptr) == SONY2FUJI_STATUS_OK,
        "commit color_range state");
    sony2fuji_release_buffer(&grayRendered);
    sony2fuji_buffer baseRedBuf{trickedBase.data(), trickedBase.size(), uint32_t(w), uint32_t(h), uint32_t(w * 4), SONY2FUJI_PIXEL_RGBA8};
    mo.layer_id = nullptr;
    mo.layer_index = 0;
    mo.tint_r = 0.0f; mo.tint_g = 1.0f; mo.tint_b = 0.0f; // green tint if activated
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, &baseRedBuf, &outOv) == SONY2FUJI_STATUS_OK,
        "overlay domain separation succeeds");
    const auto* sepBytes = static_cast<const uint8_t*>(outOv.data);
    check(sepBytes != nullptr && sepBytes[0] == 255u && sepBytes[1] == 0u && sepBytes[2] == 0u,
        "ColorRange evaluates pre-look gray input (0 overlay weight) rather than red post-look base_image");
    sony2fuji_release_buffer(&outOv);

    sony2fuji_release_buffer(&rendered);
    sony2fuji_session_destroy(sess);
}

void testPhotoSwitchAndPipelineOrdering() {
    using namespace sony2fuji;
    // Verify DisplayBuffer photo A -> photo B (identical dims) leaves zero stale localMaskCache
    const int w = 32, h = 32;
    std::vector<uint8_t> photoA(size_t(w) * h * 3u, 0u);
    std::vector<uint8_t> photoB(size_t(w) * h * 3u, 0u);
    for (int i = 0; i < w * h; ++i) {
        // Photo A is warm red on left edge, dark blue elsewhere
        photoA[i * 3 + 0] = (i % w < 8) ? 220u : 20u;
        photoA[i * 3 + 1] = 20u;
        photoA[i * 3 + 2] = (i % w < 8) ? 20u : 220u;
        // Photo B is completely bright green everywhere
        photoB[i * 3 + 0] = 20u;
        photoB[i * 3 + 1] = 220u;
        photoB[i * 3 + 2] = 20u;
    }

    Pipeline pipe;
    Pipeline::RenderExecutionOptions opts;
    opts.inputType = RenderInputType::DisplayBuffer;
    opts.inputWidth = uint32_t(w);
    opts.inputHeight = uint32_t(h);
    opts.inputPixelFormat = PixelBufferFormat::RGB8;
    opts.outputTarget = RenderOutputTarget::Buffer;
    opts.outputFormat = RenderOutputFormat::RGB8;
    opts.sizeMode = RenderSizeMode::Native;
    opts.intent = RenderIntent::Preview;

    const char* maskJson = R"json({
        "schema_version": 22,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "edits": {
            "local_masks": {
                "layers": [{
                    "id": "ea",
                    "enabled": true,
                    "amount": 100.0,
                    "components": [{
                        "id": "br",
                        "kind": "brush",
                        "brush": {"strokes": [{"radius": 0.4, "feather": 0.0, "auto_mask": true, "points": [{"x": 0.1, "y": 0.5}]}]}
                    }],
                    "adjustments": {"exposure_ev": 1.5}
                }]
            }
        }
    })json";

    OwnedPixelBuffer outA, outB;
    opts.inputPixels = photoA.data();
    const auto stA = pipe.renderWithOptions(opts, maskJson, &outA);
    check(stA == RenderStatus::Ok, "render photo A");
    opts.inputPixels = photoB.data();
    const auto stB = pipe.renderWithOptions(opts, maskJson, &outB);
    check(stB == RenderStatus::Ok, "render photo B identical dims");
    const auto* bBytes = static_cast<const uint8_t*>(outB.data);
    // Pixel (10, 16) is well inside circle radius 0.4 around (0.1, 0.5) on photo B -> green strongly boosted!
    const int idxMid = (16 * w + 10) * 3;
    check(bBytes != nullptr && bBytes[idxMid + 1] > 235u, "Photo switch clears autoMask anchor cache even with identical dimensions");

    // Verify ROI halo additive cap <= 128 and 0 for point-wise ops
    LocalMaskStackOptions ptOnly;
    LocalMaskLayer ptl;
    ptl.id = "pt";
    ptl.inverted = true;
    ptl.adjustments.exposureEv = 0.5f;
    ptOnly.layers.push_back(ptl);
    check(computeLocalMaskRoiHalo(ptOnly, 6000, 4000) == 0, "Point-wise local mask adds 0 ROI halo");

    LocalMaskStackOptions spMany;
    for (int k = 0; k < 4; ++k) {
        LocalMaskLayer sl;
        sl.id = "sp" + std::to_string(k);
        sl.inverted = true;
        sl.adjustments.clarity = 0.5f;
        spMany.layers.push_back(sl);
    }
    check(computeLocalMaskRoiHalo(spMany, 6000, 4000) == 128, "Multi-layer spatial halo sums and caps cleanly at 128");
}

void testGeometryStressPreviewRoiAndExport() {
    using namespace sony2fuji;
    // Create a crisp asymmetric test image (240x160) with distinct color quadrants & fine checkerboard
    const int w = 240, h = 160;
    std::vector<uint8_t> srcRgb(size_t(w) * h * 3u, 0u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / float(w);
            const float v = (y + 0.5f) / float(h);
            const int chk = (((x / 4) + (y / 4)) & 1) ? 16 : -16;
            const int r = std::clamp(int(std::lround(40 + 160 * u)) + chk, 10, 240);
            const int g = std::clamp(int(std::lround(40 + 140 * v)) - chk, 10, 240);
            const int b = std::clamp(int(std::lround(180 - 130 * u)), 10, 240);
            const size_t idx = (size_t(y) * w + x) * 3u;
            srcRgb[idx + 0] = static_cast<uint8_t>(r);
            srcRgb[idx + 1] = static_cast<uint8_t>(g);
            srcRgb[idx + 2] = static_cast<uint8_t>(b);
        }
    }

    for (int qTurns : {1, 3}) {
        // Multi-layer boolean masks (Add/Subtract/Intersect/Invert, incl. inverted empty layer)
        // under simultaneous quarter_turns, flip_h, flip_v, straighten, perspective, and non-square crop.
        std::string recipe = R"json({
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {
                "geometry": {
                    "quarter_turns": )json" + std::to_string(qTurns) + R"json(,
                    "flip_horizontal": true,
                    "flip_vertical": true,
                    "straighten_degrees": 7.5,
                    "perspective": {"horizontal": 0.25, "vertical": -0.20},
                    "crop": {"x": 0.12, "y": 0.08, "width": 0.68, "height": 0.55}
                },
                "local_masks": {
                    "layers": [
                        {
                            "id": "geo_spatial",
                            "enabled": true,
                            "inverted": false,
                            "amount": 90.0,
                            "components": [
                                {
                                    "id": "lin",
                                    "kind": "linear_gradient",
                                    "op": "add",
                                    "linear": {"start": {"x": 0.25, "y": 0.25}, "end": {"x": 0.75, "y": 0.75}, "feather": 60.0}
                                },
                                {
                                    "id": "rad_sub",
                                    "kind": "radial_gradient",
                                    "op": "subtract",
                                    "radial": {"center": {"x": 0.5, "y": 0.5}, "radius_x": 0.14, "radius_y": 0.10, "rotation_deg": 25.0, "feather": 40.0, "midpoint": 50.0}
                                },
                                {
                                    "id": "lum_int",
                                    "kind": "luminance_range",
                                    "op": "intersect",
                                    "luminance_range": {"low": 0.15, "high": 0.90, "low_feather": 0.10, "high_feather": 0.10}
                                }
                            ],
                            "adjustments": {
                                "exposure_ev": 0.65,
                                "dehaze": 0.4,
                                "clarity": 0.5,
                                "texture": 0.35,
                                "sharpening": 0.45,
                                "denoise": 0.3
                            }
                        },
                        {
                            "id": "inv_empty_layer",
                            "enabled": true,
                            "inverted": true,
                            "amount": 25.0,
                            "components": [],
                            "adjustments": {
                                "contrast": 0.35,
                                "clarity": -0.25
                            }
                        }
                    ]
                }
            }
        })json";

        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);

        // 1. Full export (Native, Final)
        Pipeline::RenderExecutionOptions fullOpts{};
        fullOpts.inputType = RenderInputType::DisplayBuffer;
        fullOpts.inputPixels = srcRgb.data();
        fullOpts.inputWidth = uint32_t(w);
        fullOpts.inputHeight = uint32_t(h);
        fullOpts.inputPixelFormat = PixelBufferFormat::RGB8;
        fullOpts.inputColorSpace = ColorSpace::sRGB;
        fullOpts.outputTarget = RenderOutputTarget::Buffer;
        fullOpts.outputFormat = RenderOutputFormat::RGB8;
        fullOpts.sizeMode = RenderSizeMode::Native;
        fullOpts.intent = RenderIntent::Final;
        OwnedPixelBuffer fullOut;
        check(pipe.renderWithOptions(fullOpts, recipe.c_str(), &fullOut) == RenderStatus::Ok,
            "Geometry stress full export succeeds");
        const int fullW = int(fullOut.width);
        const int fullH = int(fullOut.height);
        check(fullW > 40 && fullH > 40 && fullW != fullH, "Cropped rotated output has expected non-square dims");

        // 2. Two adjacent 1:1 ViewportROI tiles splitting the output at x = 0.5 (vertical seam!)
        Pipeline::RenderExecutionOptions leftOpts = fullOpts;
        leftOpts.intent = RenderIntent::Preview;
        leftOpts.viewportRoi.enabled = true;
        leftOpts.viewportRoi.normX0 = 0.0;
        leftOpts.viewportRoi.normY0 = 0.0;
        leftOpts.viewportRoi.normX1 = 0.5;
        leftOpts.viewportRoi.normY1 = 1.0;
        OwnedPixelBuffer leftOut;
        Pipeline::ViewportRoiResult leftRes{};
        check(pipe.renderWithOptions(leftOpts, recipe.c_str(), &leftOut, &leftRes) == RenderStatus::Ok,
            "Geometry stress left 1:1 ROI tile succeeds");

        Pipeline::RenderExecutionOptions rightOpts = fullOpts;
        rightOpts.intent = RenderIntent::Preview;
        rightOpts.viewportRoi.enabled = true;
        rightOpts.viewportRoi.normX0 = 0.5;
        rightOpts.viewportRoi.normY0 = 0.0;
        rightOpts.viewportRoi.normX1 = 1.0;
        rightOpts.viewportRoi.normY1 = 1.0;
        OwnedPixelBuffer rightOut;
        Pipeline::ViewportRoiResult rightRes{};
        check(pipe.renderWithOptions(rightOpts, recipe.c_str(), &rightOut, &rightRes) == RenderStatus::Ok,
            "Geometry stress right 1:1 ROI tile succeeds");

        const auto* fullBytes = static_cast<const uint8_t*>(fullOut.data);
        const auto* leftBytes = static_cast<const uint8_t*>(leftOut.data);
        const auto* rightBytes = static_cast<const uint8_t*>(rightOut.data);
        int maxRoiDiff = 0;
        auto checkTileMatchesFull = [&](const OwnedPixelBuffer& tile, const uint8_t* tBytes, const Pipeline::ViewportRoiResult& res) {
            const int tw = int(tile.width);
            const int th = int(tile.height);
            check(tw == int(res.nativeX1 - res.nativeX0) && th == int(res.nativeY1 - res.nativeY0),
                "1:1 ROI tile matches native rect dimensions");
            for (int y = 0; y < th; ++y) {
                for (int x = 0; x < tw; ++x) {
                    const int fx = int(res.nativeX0) + x;
                    const int fy = int(res.nativeY0) + y;
                    const size_t tIdx = (size_t(y) * tw + x) * 3u;
                    const size_t fIdx = (size_t(fy) * fullW + fx) * 3u;
                    for (int c = 0; c < 3; ++c) {
                        maxRoiDiff = std::max(maxRoiDiff, std::abs(int(tBytes[tIdx + c]) - int(fullBytes[fIdx + c])));
                    }
                }
            }
        };
        checkTileMatchesFull(leftOut, leftBytes, leftRes);
        checkTileMatchesFull(rightOut, rightBytes, rightRes);
        if (maxRoiDiff > 2) {
            std::cerr << "FAIL detail: qTurns=" << qTurns << " maxRoiDiff=" << maxRoiDiff << "\n";
        }
        check(maxRoiDiff <= 2, "1:1 ViewportROI tiles match full export within <= 2 DN with zero spatial seam");

        // 3. Low-res preview vs full export <= 1 px alignment check (smooth image + sharp mask edges under extreme geometry)
        {
            std::vector<uint8_t> smoothRgb(size_t(w) * h * 3u, 90u);
            std::string alignRecipe = R"json({
                "schema_version": 22,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "edits": {
                    "geometry": {
                        "quarter_turns": )json" + std::to_string(qTurns) + R"json(,
                        "flip_horizontal": true,
                        "flip_vertical": true,
                        "straighten_degrees": 7.5,
                        "perspective": {"horizontal": 0.25, "vertical": -0.20},
                        "crop": {"x": 0.12, "y": 0.08, "width": 0.68, "height": 0.55}
                    },
                    "local_masks": {
                        "layers": [{
                            "id": "sharp_geo",
                            "enabled": true,
                            "amount": 100.0,
                            "components": [
                                {
                                    "id": "rad_sharp",
                                    "kind": "radial_gradient",
                                    "op": "add",
                                    "radial": {"center": {"x": 0.45, "y": 0.45}, "radius_x": 0.18, "radius_y": 0.12, "rotation_deg": 25.0, "feather": 0.0, "midpoint": 50.0}
                                },
                                {
                                    "id": "br_sub",
                                    "kind": "brush",
                                    "op": "subtract",
                                    "brush": {"strokes": [{"radius": 0.06, "feather": 0.0, "points": [{"x": 0.42, "y": 0.42}, {"x": 0.50, "y": 0.46}]}]}
                                }
                            ],
                            "adjustments": {"exposure_ev": 1.2}
                        }]
                    }
                }
            })json";
            Pipeline::RenderExecutionOptions alignFullOpts = fullOpts;
            alignFullOpts.inputPixels = smoothRgb.data();
            OwnedPixelBuffer alignFullOut;
            check(pipe.renderWithOptions(alignFullOpts, alignRecipe.c_str(), &alignFullOut) == RenderStatus::Ok,
                "Alignment full export succeeds");

            Pipeline::RenderExecutionOptions alignPrevOpts = alignFullOpts;
            alignPrevOpts.intent = RenderIntent::Preview;
            alignPrevOpts.sizeMode = RenderSizeMode::LimitLongEdge;
            alignPrevOpts.longEdge = 80;
            alignPrevOpts.viewportPreview = true;
            alignPrevOpts.interactivePreview = true;
            OwnedPixelBuffer alignPrevOut;
            check(pipe.renderWithOptions(alignPrevOpts, alignRecipe.c_str(), &alignPrevOut) == RenderStatus::Ok,
                "Alignment low-res preview succeeds");

            // Compare mask boundary alignment (threshold midpoint 122 between base 90 and +1.2EV 152):
            // every foreground/background pixel in preview must match a pixel within +-1 preview px in full export!
            const auto* afBytes = static_cast<const uint8_t*>(alignFullOut.data);
            const auto* apBytes = static_cast<const uint8_t*>(alignPrevOut.data);
            int misalignedPx = 0;
            const uint8_t midThresh = 122u;
            const int radX = std::max(1, int(std::ceil(float(alignFullOut.width) / float(alignPrevOut.width))));
            const int radY = std::max(1, int(std::ceil(float(alignFullOut.height) / float(alignPrevOut.height))));
            for (uint32_t py = 1; py + 1 < alignPrevOut.height; ++py) {
                for (uint32_t px = 1; px + 1 < alignPrevOut.width; ++px) {
                    const int pVal = apBytes[(size_t(py) * alignPrevOut.width + px) * 3u];
                    const bool pInside = pVal >= midThresh;
                    const int cx = std::clamp(int(std::lround(((px + 0.5f) / float(alignPrevOut.width)) * float(alignFullOut.width) - 0.5f)), 0, int(alignFullOut.width) - 1);
                    const int cy = std::clamp(int(std::lround(((py + 0.5f) / float(alignPrevOut.height)) * float(alignFullOut.height) - 0.5f)), 0, int(alignFullOut.height) - 1);
                    bool foundWithin1Px = false;
                    for (int dy = -radY; dy <= radY && !foundWithin1Px; ++dy) {
                        for (int dx = -radX; dx <= radX; ++dx) {
                            const int fx = std::clamp(cx + dx, 0, int(alignFullOut.width) - 1);
                            const int fy = std::clamp(cy + dy, 0, int(alignFullOut.height) - 1);
                            const int fVal = afBytes[(size_t(fy) * alignFullOut.width + fx) * 3u];
                            if ((fVal >= midThresh) == pInside) {
                                foundWithin1Px = true;
                                break;
                            }
                        }
                    }
                    if (!foundWithin1Px) {
                        ++misalignedPx;
                    }
                }
            }
            if (misalignedPx > 0) {
                std::cerr << "FAIL detail: qTurns=" << qTurns << " misalignedPx=" << misalignedPx
                          << " full=" << alignFullOut.width << "x" << alignFullOut.height
                          << " prev=" << alignPrevOut.width << "x" << alignPrevOut.height << "\n";
            }
            check(misalignedPx == 0, "Low-res preview mask boundary aligns within <= 1 px of full export under extreme geometry");
        }

        // 4. Overlay C ABI parity across Full vs 1:1 ViewportROI under extreme geometry
        sony2fuji_session* sess = nullptr;
        check(sony2fuji_session_create(&sess) == SONY2FUJI_STATUS_OK && sess != nullptr, "create overlay geo session");
        sony2fuji_render_options_v1 ro{};
        ro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        ro.struct_size = sizeof(ro);
        ro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        ro.input_pixels = srcRgb.data();
        ro.input_width = uint32_t(w);
        ro.input_height = uint32_t(h);
        ro.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
        ro.input_color_space = SONY2FUJI_COLOR_SRGB;
        ro.output_target = SONY2FUJI_TARGET_BUFFER;
        ro.output_format = SONY2FUJI_OUTPUT_RGB8;
        ro.size_mode = SONY2FUJI_SIZE_NATIVE;
        ro.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_buffer commitBuf{};
        check(sony2fuji_session_render(sess, &ro, recipe.c_str(), &commitBuf, nullptr) == SONY2FUJI_STATUS_OK,
            "commit geo overlay recipe");

        sony2fuji_mask_overlay_options_v1 mo{};
        mo.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
        mo.struct_size = sizeof(mo);
        mo.layer_index = -1;
        mo.opacity = 1.0f;
        mo.apply_geometry = 1u;

        sony2fuji_buffer ovFull{};
        check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &ovFull) == SONY2FUJI_STATUS_OK,
            "full mask overlay under extreme geometry succeeds");
        check(ovFull.width == commitBuf.width && ovFull.height == commitBuf.height,
            "full mask overlay matches cropped geometry dims");

        sony2fuji_viewport_roi roi{};
        roi.struct_size = sizeof(roi);
        roi.enabled = 1u;
        roi.norm_x0 = 0.0;
        roi.norm_y0 = 0.0;
        roi.norm_x1 = 0.5;
        roi.norm_y1 = 1.0;
        ro.viewport_roi = &roi;
        ro.intent = SONY2FUJI_INTENT_PREVIEW;
        sony2fuji_buffer ovRoi{};
        check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &ovRoi) == SONY2FUJI_STATUS_OK,
            "ROI mask overlay under extreme geometry succeeds");
        check(ovRoi.width == leftOut.width && ovRoi.height == leftOut.height,
            "ROI mask overlay matches ROI tile dims");

        const auto* ovFullBytes = static_cast<const uint8_t*>(ovFull.data);
        const auto* ovRoiBytes = static_cast<const uint8_t*>(ovRoi.data);
        int maxOvRoiAlphaDiff = 0;
        for (uint32_t y = 0; y < ovRoi.height; ++y) {
            for (uint32_t x = 0; x < ovRoi.width; ++x) {
                const uint32_t fx = leftRes.nativeX0 + x;
                const uint32_t fy = leftRes.nativeY0 + y;
                const uint8_t aRoi = ovRoiBytes[(size_t(y) * ovRoi.width + x) * 4u + 3u];
                const uint8_t aFull = ovFullBytes[(size_t(fy) * ovFull.width + fx) * 4u + 3u];
                maxOvRoiAlphaDiff = std::max(maxOvRoiAlphaDiff, std::abs(int(aRoi) - int(aFull)));
            }
        }
        if (maxOvRoiAlphaDiff > 2) {
            std::cerr << "FAIL detail: qTurns=" << qTurns << " maxOvRoiAlphaDiff=" << maxOvRoiAlphaDiff << "\n";
        }
        check(maxOvRoiAlphaDiff <= 2, "Overlay ROI alpha matches full overlay within <= 2 DN");

        // Verify apply_geometry = 0 emits uncropped source dimensions
        ro.viewport_roi = nullptr;
        mo.apply_geometry = 0u;
        sony2fuji_buffer ovUncropped{};
        check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &ovUncropped) == SONY2FUJI_STATUS_OK,
            "apply_geometry=0 overlay succeeds");
        check(ovUncropped.width == uint32_t(w) && ovUncropped.height == uint32_t(h),
            "apply_geometry=0 overlay emits uncropped oriented source dimensions");

        sony2fuji_release_buffer(&ovUncropped);
        sony2fuji_release_buffer(&ovRoi);
        sony2fuji_release_buffer(&ovFull);
        sony2fuji_release_buffer(&commitBuf);
        sony2fuji_session_destroy(sess);
    }
}

void testOverlayEdgeCasesAndExportBitIdentity() {
    using namespace sony2fuji;
    const int w = 48, h = 36;
    std::vector<uint8_t> srcRgb(size_t(w) * h * 3u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (size_t(y) * w + x) * 3u;
            srcRgb[i + 0] = static_cast<uint8_t>(40 + x * 4);
            srcRgb[i + 1] = static_cast<uint8_t>(30 + y * 5);
            srcRgb[i + 2] = static_cast<uint8_t>(200 - x * 3);
        }
    }

    sony2fuji_session* sess = nullptr;
    check(sony2fuji_session_create(&sess) == SONY2FUJI_STATUS_OK && sess != nullptr, "create edge-case session");

    // 1. HDR state rejection
    sony2fuji_session* hdrSess = nullptr;
    check(sony2fuji_session_create(&hdrSess) == SONY2FUJI_STATUS_OK && hdrSess != nullptr, "create hdr session");
    const char* hdrJson = R"json({
        "schema_version": 10,
        "hdr": {
            "enabled": true,
            "working_space": "rec2020_linear",
            "exposure_ev": 0.0,
            "highlights": 0.0,
            "shadows": 0.0,
            "contrast": 1.0,
            "saturation": 1.0,
            "tone_curve": {"mode": "legacy"},
            "gain_map": {"mode": "none", "headroom_stops": 2.0}
        },
        "output": {"format": "hdr_jpeg", "quality": 95}
    })json";
    if (sony2fuji_apply_params(hdrSess, hdrJson) == SONY2FUJI_STATUS_OK) {
        sony2fuji_render_options_v1 hro{};
        hro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        hro.struct_size = sizeof(hro);
        hro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        hro.input_pixels = srcRgb.data();
        hro.input_width = uint32_t(w);
        hro.input_height = uint32_t(h);
        hro.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
        hro.input_color_space = SONY2FUJI_COLOR_SRGB;
        hro.output_target = SONY2FUJI_TARGET_BUFFER;
        hro.output_format = SONY2FUJI_OUTPUT_RGB8;
        hro.size_mode = SONY2FUJI_SIZE_NATIVE;
        hro.intent = SONY2FUJI_INTENT_PREVIEW;
        sony2fuji_mask_overlay_options_v1 hmo{};
        hmo.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
        hmo.struct_size = sizeof(hmo);
        hmo.opacity = 1.0f;
        hmo.apply_geometry = 1u;
        sony2fuji_buffer hdrOv{};
        check(sony2fuji_session_render_mask_overlay(hdrSess, &hro, &hmo, nullptr, &hdrOv) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "render_mask_overlay rejects committed HDR session");
    }
    sony2fuji_session_destroy(hdrSess);
    // Reset to valid SDR recipe with active/inactive/union layers + geometry
    const char* sdrJson = R"json({
        "schema_version": 22,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "edits": {
            "geometry": {"quarter_turns": 1, "flip_horizontal": true},
            "look": {"strength": 0.5},
            "local_masks": {
                "layers": [
                    {
                        "id": "disabled_layer",
                        "enabled": false,
                        "inverted": true,
                        "amount": 100.0,
                        "components": [],
                        "adjustments": {"exposure_ev": 1.0}
                    },
                    {
                        "id": "rad_layer",
                        "enabled": true,
                        "amount": 80.0,
                        "components": [{
                            "id": "r",
                            "kind": "radial_gradient",
                            "radial": {"center": {"x": 0.5, "y": 0.5}, "radius_x": 0.3, "radius_y": 0.3, "feather": 0.0}
                        }],
                        "adjustments": {"exposure_ev": 0.8}
                    },
                    {
                        "id": "zero_amt",
                        "enabled": true,
                        "inverted": true,
                        "amount": 0.0,
                        "components": [],
                        "adjustments": {"exposure_ev": 1.0}
                    }
                ]
            }
        }
    })json";

    sony2fuji_render_options_v1 ro{};
    ro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    ro.struct_size = sizeof(ro);
    ro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    ro.input_pixels = srcRgb.data();
    ro.input_width = uint32_t(w);
    ro.input_height = uint32_t(h);
    ro.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    ro.input_color_space = SONY2FUJI_COLOR_SRGB;
    ro.output_target = SONY2FUJI_TARGET_BUFFER;
    ro.output_format = SONY2FUJI_OUTPUT_RGB8;
    ro.size_mode = SONY2FUJI_SIZE_NATIVE;
    ro.intent = SONY2FUJI_INTENT_FINAL;

    sony2fuji_buffer preExport{};
    check(sony2fuji_session_render(sess, &ro, sdrJson, &preExport, nullptr) == SONY2FUJI_STATUS_OK,
        "pre-overlay export succeeds");
    // Quarter turn swaps w=48, h=36 -> outW=36, outH=48
    const uint32_t outW = preExport.width;
    const uint32_t outH = preExport.height;
    check(outW == uint32_t(h) && outH == uint32_t(w), "quarter_turns=1 swaps output dims");

    std::vector<uint8_t> preBytes(preExport.size_bytes);
    std::memcpy(preBytes.data(), preExport.data, preExport.size_bytes);
    sony2fuji_release_buffer(&preExport);

    // 2. Test RGB8 and BGRA8 base_image with padded stride_bytes!
    const uint32_t paddedStrideBgra = outW * 4u + 16u;
    std::vector<uint8_t> bgraPadded(size_t(outH) * paddedStrideBgra, 0u);
    for (uint32_t y = 0; y < outH; ++y) {
        for (uint32_t x = 0; x < outW; ++x) {
            const size_t p = size_t(y) * paddedStrideBgra + size_t(x) * 4u;
            bgraPadded[p + 0] = 20u;  // B
            bgraPadded[p + 1] = 40u;  // G
            bgraPadded[p + 2] = 60u;  // R
            bgraPadded[p + 3] = 177u; // A sentinel
        }
    }
    sony2fuji_buffer bgraBase{bgraPadded.data(), bgraPadded.size(), outW, outH, paddedStrideBgra, SONY2FUJI_PIXEL_BGRA8};
    sony2fuji_mask_overlay_options_v1 mo{};
    mo.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
    mo.struct_size = sizeof(mo);
    mo.layer_index = -1;
    mo.opacity = 1.0f;
    mo.apply_geometry = 1u;

    sony2fuji_buffer ovBgra{};
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, &bgraBase, &ovBgra) == SONY2FUJI_STATUS_OK,
        "BGRA8 padded stride overlay succeeds");
    check(ovBgra.pixel_format == SONY2FUJI_PIXEL_BGRA8 && ovBgra.width == outW && ovBgra.height == outH,
        "BGRA8 overlay preserves format and dims");
    if (ovBgra.data) {
        const auto* b = static_cast<const uint8_t*>(ovBgra.data);
        const size_t centerIdx = (size_t(outH / 2) * ovBgra.stride_bytes) + size_t(outW / 2) * 4u;
        // Default magenta (255, 38, 191) -> BGRA = (191, 38, 255, 177) at weight 0.8
        check(b[centerIdx + 2] > b[centerIdx + 0] && b[centerIdx + 3] == 177u,
            "BGRA8 overlay swaps R/B channels properly and preserves alpha=177");
    }
    sony2fuji_release_buffer(&ovBgra);

    // RGB8 base_image
    std::vector<uint8_t> rgbBaseData(size_t(outW) * outH * 3u, 50u);
    sony2fuji_buffer rgbBase{rgbBaseData.data(), rgbBaseData.size(), outW, outH, outW * 3u, SONY2FUJI_PIXEL_RGB8};
    sony2fuji_buffer ovRgb{};
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, &rgbBase, &ovRgb) == SONY2FUJI_STATUS_OK,
        "RGB8 base_image overlay succeeds");
    check(ovRgb.pixel_format == SONY2FUJI_PIXEL_RGB8, "RGB8 overlay preserves RGB8 format");
    sony2fuji_release_buffer(&ovRgb);

    // 3. Disabled layer & zero-amount layer & empty layer_id fallback
    mo.layer_id = "";
    mo.layer_index = 0; // disabled_layer
    sony2fuji_buffer ovDis{};
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &ovDis) == SONY2FUJI_STATUS_OK,
        "disabled layer with empty layer_id falls back to layer_index and succeeds with 0 alpha");
    if (ovDis.data) {
        const auto* b = static_cast<const uint8_t*>(ovDis.data);
        check(b[3] == 0u && b[(size_t(outH / 2) * outW + outW / 2) * 4u + 3u] == 0u,
            "disabled layer produces 0 overlay alpha");
    }
    sony2fuji_release_buffer(&ovDis);

    // 4. Overlap & invalid base_image checks BEFORE zeroing out_overlay
    // Place the sony2fuji_buffer struct itself inside input_pixels to verify overlap check fires before zeroing
    std::vector<uint8_t> aliasedInput(srcRgb.size());
    std::memcpy(aliasedInput.data(), srcRgb.data(), srcRgb.size());
    auto* aliasedOut = reinterpret_cast<sony2fuji_buffer*>(aliasedInput.data() + 16);
    aliasedOut->data = reinterpret_cast<void*>(0x12345678ULL);
    aliasedOut->width = 777u;
    sony2fuji_render_options_v1 aliasedRo = ro;
    aliasedRo.input_pixels = aliasedInput.data();
    check(sony2fuji_session_render_mask_overlay(sess, &aliasedRo, &mo, nullptr, aliasedOut) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        aliasedOut->data == reinterpret_cast<void*>(0x12345678ULL) && aliasedOut->width == 777u,
        "rejects out_overlay overlapping input_pixels BEFORE zeroing");

    // Also reject base_image->data overlapping input_pixels
    sony2fuji_buffer aliasedBase{aliasedInput.data(), aliasedInput.size(), outW, outH, outW * 3u, SONY2FUJI_PIXEL_RGB8};
    sony2fuji_buffer cleanOut{};
    cleanOut.width = 888u;
    check(sony2fuji_session_render_mask_overlay(sess, &aliasedRo, &mo, &aliasedBase, &cleanOut) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "rejects base_image->data overlapping input_pixels");

    // 5. Invalid stride_bytes & dimension mismatch
    sony2fuji_buffer badStride{rgbBaseData.data(), rgbBaseData.size(), outW, outH, outW * 2u, SONY2FUJI_PIXEL_RGB8};
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, &badStride, &ovRgb) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "rejects base_image stride_bytes < width * bpp");
    sony2fuji_buffer badDims{rgbBaseData.data(), rgbBaseData.size(), outW + 1u, outH, (outW + 1u) * 3u, SONY2FUJI_PIXEL_RGB8};
    check(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, &badDims, &ovRgb) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "rejects mismatched base_image dimensions");

    // 6. Post-overlay export MUST be bit-identical to pre-overlay export!
    sony2fuji_buffer postExport{};
    check(sony2fuji_session_render(sess, &ro, sdrJson, &postExport, nullptr) == SONY2FUJI_STATUS_OK,
        "post-overlay export succeeds");
    check(postExport.size_bytes == preBytes.size() &&
        std::memcmp(postExport.data, preBytes.data(), preBytes.size()) == 0,
        "Subsequent export is BIT-IDENTICAL to pre-overlay export");
    sony2fuji_release_buffer(&postExport);
    sony2fuji_session_destroy(sess);

    // 7. Edge-Aware Brush with empty adjustments ({}) in ViewportROI when anchor point is outside ROI
    {
        const int bw = 64, bh = 64;
        std::vector<uint8_t> splitImg(size_t(bw) * bh * 3u, 0u);
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                const size_t i = (size_t(y) * bw + x) * 3u;
                if (x < 16) {
                    splitImg[i + 0] = 220u; splitImg[i + 1] = 20u; splitImg[i + 2] = 20u;
                } else {
                    splitImg[i + 0] = 20u; splitImg[i + 1] = 220u; splitImg[i + 2] = 20u;
                }
            }
        }
        const char* emptyAdjBrushJson = R"json({
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {
                "local_masks": {
                    "layers": [{
                        "id": "ea_empty_adj",
                        "enabled": true,
                        "amount": 100.0,
                        "components": [{
                            "id": "b",
                            "kind": "brush",
                            "brush": {"strokes": [{"radius": 0.4, "feather": 0.0, "auto_mask": true, "points": [{"x": 0.1, "y": 0.5}, {"x": 0.6, "y": 0.5}]}]}
                        }],
                        "adjustments": {}
                    }]
                }
            }
        })json";
        sony2fuji_session* bSess = nullptr;
        check(sony2fuji_session_create(&bSess) == SONY2FUJI_STATUS_OK && bSess != nullptr, "create empty-adj brush session");
        sony2fuji_render_options_v1 bro{};
        bro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        bro.struct_size = sizeof(bro);
        bro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        bro.input_pixels = splitImg.data();
        bro.input_width = uint32_t(bw);
        bro.input_height = uint32_t(bh);
        bro.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
        bro.input_color_space = SONY2FUJI_COLOR_SRGB;
        bro.output_target = SONY2FUJI_TARGET_BUFFER;
        bro.output_format = SONY2FUJI_OUTPUT_RGB8;
        bro.size_mode = SONY2FUJI_SIZE_NATIVE;
        bro.intent = SONY2FUJI_INTENT_PREVIEW;
        sony2fuji_buffer bTmp{};
        check(sony2fuji_session_render(bSess, &bro, emptyAdjBrushJson, &bTmp, nullptr) == SONY2FUJI_STATUS_OK,
            "commit empty-adj autoMask brush");
        sony2fuji_release_buffer(&bTmp);

        sony2fuji_mask_overlay_options_v1 bmo{};
        bmo.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
        bmo.struct_size = sizeof(bmo);
        bmo.layer_index = 0;
        bmo.opacity = 1.0f;
        bmo.apply_geometry = 1u;

        sony2fuji_buffer ovFull{};
        check(sony2fuji_session_render_mask_overlay(bSess, &bro, &bmo, nullptr, &ovFull) == SONY2FUJI_STATUS_OK,
            "full-frame empty-adj autoMask overlay");
        sony2fuji_viewport_roi bRoi{};
        bRoi.struct_size = sizeof(bRoi);
        bRoi.enabled = 1u;
        bRoi.norm_x0 = 0.5; bRoi.norm_y0 = 0.0; bRoi.norm_x1 = 1.0; bRoi.norm_y1 = 1.0;
        bro.viewport_roi = &bRoi;
        sony2fuji_buffer ovRoi{};
        check(sony2fuji_session_render_mask_overlay(bSess, &bro, &bmo, nullptr, &ovRoi) == SONY2FUJI_STATUS_OK,
            "ROI empty-adj autoMask overlay");
        if (ovFull.data && ovRoi.data) {
            const auto* f = static_cast<const uint8_t*>(ovFull.data);
            const auto* r = static_cast<const uint8_t*>(ovRoi.data);
            int maxAlphaDiff = 0;
            for (uint32_t y = 0; y < ovRoi.height; ++y) {
                for (uint32_t x = 0; x < ovRoi.width; ++x) {
                    const uint32_t fx = (ovFull.width - ovRoi.width) + x;
                    const int d = std::abs(int(r[(y * ovRoi.width + x) * 4u + 3u]) -
                                           int(f[(y * ovFull.width + fx) * 4u + 3u]));
                    maxAlphaDiff = std::max(maxAlphaDiff, d);
                }
            }
            if (maxAlphaDiff > 2) {
                std::cerr << "FAIL detail: empty-adj autoMask brush ROI vs Full maxAlphaDiff=" << maxAlphaDiff << "\n";
            }
            check(maxAlphaDiff <= 2,
                "Empty-adjustment autoMask brush overlay in ViewportROI matches full-frame weights (<= 2 DN)");
        }
        sony2fuji_release_buffer(&ovFull);
        sony2fuji_release_buffer(&ovRoi);
        sony2fuji_session_destroy(bSess);
    }

    // 8. DisplayBuffer + ViewportROI + BasicToneV3 overlay regression (Reviewer #1):
    // BasicToneV3 shadows=+1.0 lifts dark regions above LuminanceRange low=0.25 in both Full & ViewportROI overlays.
    {
        const int bw = 64, bh = 64;
        std::vector<uint8_t> darkImg(size_t(bw) * bh * 3u, 55u); // sRGB ~0.216 (< 0.25) -> lifted > 0.28 by BasicToneV3 shadows=+1.0
        const char* btJson = R"json({
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {
                "tone": {"shadows": 1.0},
                "local_masks": {
                    "layers": [{
                        "id": "bt_lum",
                        "enabled": true,
                        "amount": 100.0,
                        "components": [{
                            "id": "lr",
                            "kind": "luminance_range",
                            "luminance_range": {"low": 0.25, "high": 0.95, "low_feather": 0.02, "high_feather": 0.05}
                        }],
                        "adjustments": {}
                    }]
                }
            }
        })json";
        sony2fuji_session* btSess = nullptr;
        check(sony2fuji_session_create(&btSess) == SONY2FUJI_STATUS_OK && btSess != nullptr, "create BasicToneV3 overlay session");
        sony2fuji_render_options_v1 btro{};
        btro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        btro.struct_size = sizeof(btro);
        btro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        btro.input_pixels = darkImg.data();
        btro.input_width = uint32_t(bw);
        btro.input_height = uint32_t(bh);
        btro.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
        btro.input_color_space = SONY2FUJI_COLOR_SRGB;
        btro.output_target = SONY2FUJI_TARGET_BUFFER;
        btro.output_format = SONY2FUJI_OUTPUT_RGB8;
        btro.size_mode = SONY2FUJI_SIZE_NATIVE;
        btro.intent = SONY2FUJI_INTENT_PREVIEW;
        sony2fuji_buffer btTmp{};
        check(sony2fuji_session_render(btSess, &btro, btJson, &btTmp, nullptr) == SONY2FUJI_STATUS_OK,
            "commit BasicToneV3 + LuminanceRange state");
        sony2fuji_release_buffer(&btTmp);

        sony2fuji_mask_overlay_options_v1 btmo{};
        btmo.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
        btmo.struct_size = sizeof(btmo);
        btmo.layer_index = 0;
        btmo.opacity = 1.0f;
        btmo.apply_geometry = 1u;

        sony2fuji_buffer ovBtFull{};
        check(sony2fuji_session_render_mask_overlay(btSess, &btro, &btmo, nullptr, &ovBtFull) == SONY2FUJI_STATUS_OK,
            "full-frame BasicToneV3 DisplayBuffer overlay");
        sony2fuji_viewport_roi btRoi{};
        btRoi.struct_size = sizeof(btRoi);
        btRoi.enabled = 1u;
        btRoi.norm_x0 = 0.0; btRoi.norm_y0 = 0.0; btRoi.norm_x1 = 0.5; btRoi.norm_y1 = 0.5;
        btro.viewport_roi = &btRoi;
        sony2fuji_buffer ovBtRoi{};
        check(sony2fuji_session_render_mask_overlay(btSess, &btro, &btmo, nullptr, &ovBtRoi) == SONY2FUJI_STATUS_OK,
            "ROI BasicToneV3 DisplayBuffer overlay");
        if (ovBtFull.data && ovBtRoi.data) {
            const auto* f = static_cast<const uint8_t*>(ovBtFull.data);
            const auto* r = static_cast<const uint8_t*>(ovBtRoi.data);
            const uint8_t fullCenterA = f[(size_t(bh / 4) * ovBtFull.width + bw / 4) * 4u + 3u];
            const uint8_t roiCenterA = r[(size_t(ovBtRoi.height / 2) * ovBtRoi.width + ovBtRoi.width / 2) * 4u + 3u];
            check(fullCenterA > 200u, "BasicToneV3 lifts dark shadows into LuminanceRange mask on Full overlay");
            check(std::abs(int(roiCenterA) - int(fullCenterA)) <= 2,
                "DisplayBuffer + ViewportROI + BasicToneV3 overlay matches full-frame alpha (<= 2 DN)");
        }
        sony2fuji_release_buffer(&ovBtFull);
        sony2fuji_release_buffer(&ovBtRoi);
        sony2fuji_session_destroy(btSess);
    }

    // 9. BUG-2 regression: interactive half-size RAW preview cache must NOT break subsequent ViewportROI overlay
#ifdef TEST_FIXTURE_DIR
    {
        const std::string dngPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        if (std::filesystem::exists(dngPath)) {
            const char* rawMaskJson = R"json({
                "schema_version": 22,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "edits": {
                    "local_masks": {
                        "layers": [{
                            "id": "raw_ea",
                            "enabled": true,
                            "amount": 100.0,
                            "components": [{
                                "id": "b",
                                "kind": "brush",
                                "brush": {"strokes": [{"radius": 0.4, "feather": 20.0, "auto_mask": true, "points": [{"x": 0.5, "y": 0.5}]}]}
                            }],
                            "adjustments": {}
                        }]
                    }
                }
            })json";

            sony2fuji_session* rawHalfSess = nullptr;
            sony2fuji_session* rawCleanSess = nullptr;
            check(sony2fuji_session_create(&rawHalfSess) == SONY2FUJI_STATUS_OK && rawHalfSess != nullptr, "create rawHalfSess");
            check(sony2fuji_session_create(&rawCleanSess) == SONY2FUJI_STATUS_OK && rawCleanSess != nullptr, "create rawCleanSess");

            sony2fuji_render_options_v1 prevOpts{};
            prevOpts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
            prevOpts.struct_size = sizeof(prevOpts);
            prevOpts.input_type = SONY2FUJI_INPUT_RAW;
            prevOpts.input_path = dngPath.c_str();
            prevOpts.output_target = SONY2FUJI_TARGET_BUFFER;
            prevOpts.output_format = SONY2FUJI_OUTPUT_RGB8;
            prevOpts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
            prevOpts.long_edge = 16u;
            prevOpts.preview_long_edge = 16u;
            prevOpts.interactive_preview = 1;
            prevOpts.viewport_preview = 1;
            prevOpts.intent = SONY2FUJI_INTENT_PREVIEW;
            sony2fuji_buffer halfBuf{};
            check(sony2fuji_session_render(rawHalfSess, &prevOpts, rawMaskJson, &halfBuf, nullptr) == SONY2FUJI_STATUS_OK,
                "interactive half-size RAW preview populates half-res cache");
            sony2fuji_release_buffer(&halfBuf);

            check(sony2fuji_apply_params(rawCleanSess, rawMaskJson) == SONY2FUJI_STATUS_OK, "commit clean RAW mask state");

            sony2fuji_viewport_roi rawRoi{};
            rawRoi.struct_size = sizeof(rawRoi);
            rawRoi.enabled = 1u;
            rawRoi.norm_x0 = 0.2; rawRoi.norm_y0 = 0.2; rawRoi.norm_x1 = 0.8; rawRoi.norm_y1 = 0.8;

            sony2fuji_render_options_v1 ovRawOpts{};
            ovRawOpts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
            ovRawOpts.struct_size = sizeof(ovRawOpts);
            ovRawOpts.input_type = SONY2FUJI_INPUT_RAW;
            ovRawOpts.input_path = dngPath.c_str();
            ovRawOpts.output_target = SONY2FUJI_TARGET_BUFFER;
            ovRawOpts.output_format = SONY2FUJI_OUTPUT_RGB8;
            ovRawOpts.size_mode = SONY2FUJI_SIZE_NATIVE;
            ovRawOpts.intent = SONY2FUJI_INTENT_PREVIEW;
            ovRawOpts.viewport_roi = &rawRoi;

            sony2fuji_mask_overlay_options_v1 rawMo{};
            rawMo.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
            rawMo.struct_size = sizeof(rawMo);
            rawMo.layer_index = 0;
            rawMo.opacity = 1.0f;
            rawMo.apply_geometry = 1u;

            sony2fuji_buffer ovHalfCache{}, ovClean{};
            check(sony2fuji_session_render_mask_overlay(rawHalfSess, &ovRawOpts, &rawMo, nullptr, &ovHalfCache) == SONY2FUJI_STATUS_OK,
                "ViewportROI overlay succeeds after half-size interactive RAW preview");
            check(sony2fuji_session_render_mask_overlay(rawCleanSess, &ovRawOpts, &rawMo, nullptr, &ovClean) == SONY2FUJI_STATUS_OK,
                "clean full-res RAW ViewportROI overlay succeeds");
            check(ovHalfCache.size_bytes == ovClean.size_bytes && ovHalfCache.size_bytes > 0u &&
                  std::memcmp(ovHalfCache.data, ovClean.data, ovHalfCache.size_bytes) == 0,
                "Half-size cached RAW session produces bit-identical ViewportROI overlay vs clean full-res RAW");

            sony2fuji_release_buffer(&ovHalfCache);
            sony2fuji_release_buffer(&ovClean);
            sony2fuji_session_destroy(rawHalfSess);
            sony2fuji_session_destroy(rawCleanSess);
        }
    }
#endif
}

void testOverflowCapsTlvRollbackAndZeroOverhead() {
    using namespace sony2fuji;

    // 1. 16 layers x 16 components succeeds; 17th layer / 17th component / 129th stroke / 513th point / 32769th total rejects
    LocalMaskStackOptions ok16;
    for (size_t li = 0; li < kLocalMaskMaxLayers; ++li) {
        LocalMaskLayer l;
        l.id = "l_" + std::to_string(li);
        l.adjustments.exposureEv = 0.05f;
        for (size_t ci = 0; ci < kLocalMaskMaxComponentsPerLayer; ++ci) {
            MaskComponent c;
            c.id = "c_" + std::to_string(ci);
            c.kind = MaskComponentKind::RadialGradient;
            l.components.push_back(c);
        }
        ok16.layers.push_back(l);
    }
    check(ok16.valid(), "16 layers x 16 components validates");
    ImageData tiny(16, 16);
    for (auto& px : tiny.pixels) px = RGB(0.2f, 0.2f, 0.2f);
    applyLocalMasks(tiny, ok16);
    check(std::isfinite(tiny.at(8, 8).r) && tiny.at(8, 8).r > 0.25f, "16x16 stack applies cleanly");

    LocalMaskStackOptions over17Layers = ok16;
    over17Layers.layers.push_back(ok16.layers[0]);
    over17Layers.layers.back().id = "l_16";
    check(!over17Layers.valid(), "17th layer rejected by valid()");

    LocalMaskStackOptions over17Comps = ok16;
    over17Comps.layers[0].components.push_back(ok16.layers[0].components[0]);
    over17Comps.layers[0].components.back().id = "c_16";
    check(!over17Comps.valid(), "17th component rejected by valid()");

    LocalMaskStackOptions overStrokes;
    LocalMaskLayer sl;
    sl.id = "sl";
    MaskComponent bc;
    bc.id = "bc";
    bc.kind = MaskComponentKind::Brush;
    for (size_t si = 0; si <= kLocalMaskMaxStrokesPerBrush; ++si) {
        BrushStroke s;
        s.points = {{0.5f, 0.5f}};
        bc.brush.strokes.push_back(s);
    }
    sl.components.push_back(bc);
    overStrokes.layers.push_back(sl);
    check(!overStrokes.valid(), "129th stroke rejected by valid()");

    LocalMaskStackOptions overPts;
    sl.components[0].brush.strokes.resize(1);
    sl.components[0].brush.strokes[0].points.assign(kLocalMaskMaxPointsPerStroke + 1u, {0.5f, 0.5f});
    overPts.layers.push_back(sl);
    check(!overPts.valid(), "513th stroke point rejected by valid()");

    // 2. C ABI JSON & TLV atomic rollback on 17th layer
    sony2fuji_session* sess = nullptr;
    check(sony2fuji_session_create(&sess) == SONY2FUJI_STATUS_OK && sess != nullptr, "create rollback session");
    const char* validCommit = R"json({
        "schema_version": 22,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "edits": {"exposure": {"mode": "preview", "ev": 0.5}}
    })json";
    check(sony2fuji_apply_params(sess, validCommit) == SONY2FUJI_STATUS_OK, "commit baseline state");

    std::string json17 = R"json({"schema_version":22,"processing":{"family":"rawlab","version":3,"quality":"standard"},"edits":{"exposure":{"mode":"preview","ev":-1.5},"local_masks":{"layers":[)json";
    for (int i = 0; i < 17; ++i) {
        if (i > 0) json17 += ",";
        json17 += "{\"id\":\"l" + std::to_string(i) + "\",\"enabled\":true,\"inverted\":true,\"adjustments\":{\"exposure_ev\":0.2}}";
    }
    json17 += "]}}}";
    check(sony2fuji_apply_params(sess, json17.c_str()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "17th layer JSON rejected by apply_params");

    // Verify TLV invalid Tag::LocalMasks rejects and preserves prior committed ev=0.5!
    std::vector<uint8_t> tlvBad{'R', 'F', 'B', '1', 1, 0, 0, 0};
    auto appendTlvStr = [&](uint16_t tag, const std::string& val) {
        tlvBad.push_back(uint8_t(tag & 0xFF));
        tlvBad.push_back(uint8_t((tag >> 8) & 0xFF));
        const uint32_t len = uint32_t(val.size());
        tlvBad.push_back(uint8_t(len & 0xFF));
        tlvBad.push_back(uint8_t((len >> 8) & 0xFF));
        tlvBad.push_back(uint8_t((len >> 16) & 0xFF));
        tlvBad.push_back(uint8_t((len >> 24) & 0xFF));
        tlvBad.insert(tlvBad.end(), val.begin(), val.end());
    };
    std::string layers17Arr = "[";
    for (int i = 0; i < 17; ++i) {
        if (i > 0) layers17Arr += ",";
        layers17Arr += "{\"id\":\"t" + std::to_string(i) + "\"}";
    }
    layers17Arr += "]";
    appendTlvStr(0x0A00u, "{\"layers\":" + layers17Arr + "}");
    check(sony2fuji_apply_params_binary(sess, tlvBad.data(), tlvBad.size()) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
        "17th layer TLV rejected by apply_params_binary");

    // Verify prior state (ev = 0.5) is intact via render comparison
    auto gray = makeSolidSrgbBuffer(16, 16, 100, 100, 100, 3);
    sony2fuji_render_options_v1 ro{};
    ro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    ro.struct_size = sizeof(ro);
    ro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    ro.input_pixels = gray.data();
    ro.input_width = 16;
    ro.input_height = 16;
    ro.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    ro.input_color_space = SONY2FUJI_COLOR_SRGB;
    ro.output_target = SONY2FUJI_TARGET_BUFFER;
    ro.output_format = SONY2FUJI_OUTPUT_RGB8;
    ro.size_mode = SONY2FUJI_SIZE_NATIVE;
    ro.intent = SONY2FUJI_INTENT_PREVIEW;
    sony2fuji_buffer outAfterReject{};
    check(sony2fuji_session_render(sess, &ro, nullptr, &outAfterReject, nullptr) == SONY2FUJI_STATUS_OK,
        "render after rejected params uses preserved valid state");
    // Input sRGB 100 with ev=+0.5 becomes ~118; rejected ev=-1.5 would be ~55
    const uint8_t pxAfterReject = outAfterReject.data ? static_cast<const uint8_t*>(outAfterReject.data)[0] : 0u;
    check(pxAfterReject >= 112u && pxAfterReject <= 125u,
        "prior ev=0.5 preserved atomically after rejected JSON/TLV");
    sony2fuji_release_buffer(&outAfterReject);

    // 3. Zero-overhead exact bypass on legacy recipe vs empty/disabled mask stack
    const char* legacyJson = R"json({
        "schema_version": 20,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "edits": {"exposure": {"mode": "preview", "ev": 0.25}, "tone": {"contrast": 1.15}}
    })json";
    const char* disabledStackJson = R"json({
        "schema_version": 22,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "edits": {
            "exposure": {"mode": "preview", "ev": 0.25},
            "tone": {"contrast": 1.15},
            "local_masks": {
                "layers": [{"id": "off", "enabled": false, "inverted": true, "adjustments": {"exposure_ev": 2.0, "clarity": 1.0}}]
            }
        }
    })json";
    sony2fuji_buffer legBuf{}, disBuf{};
    check(sony2fuji_session_render(sess, &ro, legacyJson, &legBuf, nullptr) == SONY2FUJI_STATUS_OK, "legacy render");
    check(sony2fuji_session_render(sess, &ro, disabledStackJson, &disBuf, nullptr) == SONY2FUJI_STATUS_OK, "disabled stack render");
    check(legBuf.size_bytes == disBuf.size_bytes &&
        std::memcmp(legBuf.data, disBuf.data, legBuf.size_bytes) == 0,
        "Disabled mask stack produces 0 DN bit-identical output vs legacy recipe");
    sony2fuji_release_buffer(&legBuf);
    sony2fuji_release_buffer(&disBuf);
    sony2fuji_session_destroy(sess);
}

void testV22TransferPayloadAndGuiStoreSync() {
    using namespace sony2fuji::transfer;
    using Json = nlohmann::json;

    const Json sampleMasks = {
        {"layers", Json::array({
            {
                {"id", "mask-1"},
                {"name", "Sky"},
                {"enabled", true},
                {"inverted", false},
                {"amount", 85.0},
                {"components", Json::array({
                    {
                        {"id", "lin-1"},
                        {"kind", "linear_gradient"},
                        {"op", "add"},
                        {"enabled", true},
                        {"inverted", false},
                        {"opacity", 100.0},
                        {"linear", {{"start", {{"x", 0.5}, {"y", 0.0}}}, {"end", {{"x", 0.5}, {"y", 0.7}}}, {"feather", 90.0}}}
                    },
                    {
                        {"id", "lsp-1"},
                        {"kind", "low_sat_protect"},
                        {"op", "subtract"},
                        {"enabled", true},
                        {"inverted", false},
                        {"opacity", 100.0},
                        {"low_sat_protect", {{"threshold", 0.3}, {"feather", 0.2}, {"strength", 80.0}}}
                    }
                })},
                {"adjustments", {
                    {"exposure_ev", -0.35},
                    {"dehaze", 0.2},
                    {"tone_curve", {{"mode", "custom"}, {"points", Json::array({{0.0, 0.05}, {0.5, 0.55}, {1.0, 0.95}})}}}
                }}
            }
        })}
    };
    const Json sampleHeal = {
        {"items", Json::array({
            {
                {"id", "spot-1"},
                {"mode", "heal"},
                {"shape", "circle"},
                {"source_mode", "manual"},
                {"enabled", true},
                {"radius", 0.025},
                {"feather", 45.0},
                {"opacity", 100.0},
                {"target", {{"x", 0.65}, {"y", 0.35}}},
                {"source", {{"x", 0.25}, {"y", 0.35}}}
            },
            {
                {"id", "spot-2"},
                {"mode", "clone"},
                {"shape", "stroke"},
                {"source_mode", "auto"},
                {"enabled", true},
                {"radius", 0.015},
                {"feather", 50.0},
                {"opacity", 90.0},
                {"target", {{"x", 0.4}, {"y", 0.4}}},
                {"points", Json::array({{{"x", 0.4}, {"y", 0.4}}, {{"x", 0.45}, {"y", 0.42}}})}
            }
        })}
    };

    // 1. Capture omits local_masks & spot_heal by default in all/modified/custom
    for (const char* scope : {"all", "modified"}) {
        const Json capDefault = captureTransferJson({
            {"identifier", "src.arw"},
            {"is_raw", true},
            {"processing_version", 3},
            {"scope", scope},
            {"values", {{"light.exposure", 0.5}}},
            {"local_masks", sampleMasks},
            {"spot_heal", sampleHeal},
        });
        check(!capDefault.contains("local_masks") && !capDefault.contains("spot_heal"),
            "captureTransferJson omits local_masks and spot_heal by default");
    }

    // 2. Opt-in capture with empty values succeeds & summarizes cleanly
    const Json capOptIn = captureTransferJson({
        {"identifier", "src.arw"},
        {"is_raw", true},
        {"processing_version", 3},
        {"scope", "custom"},
        {"fields", Json::array()},
        {"values", Json::object()},
        {"include_masks", true},
        {"include_heal", true},
        {"local_masks", sampleMasks},
        {"spot_heal", sampleHeal},
    });
    check(capOptIn.at("values").empty(), "opt-in masks/heal allows empty values");
    check(capOptIn.contains("local_masks") && capOptIn.contains("spot_heal"),
        "opt-in capture includes local_masks and spot_heal");

    const TransferPayload parsedOptIn = TransferPayload::parseAndValidate(capOptIn);
    const Json summary = summarizeTransferPayload(parsedOptIn);
    check(summary.at("count").get<int>() == 2, "summarize counts local_masks and spot_heal");

    // 3. prepareTransferJson: SDR applies & detects unchanged, HDR rejects with Incompatible
    const Json sdrTarget = {{"kind", "sdr_raw"}, {"processing_version", 3}};
    const Json prepApplied = prepareTransferJson(capOptIn, sdrTarget);
    check(prepApplied.at("status") == "applied", "SDR target applies masks+heal");
    check(prepApplied.contains("local_masks") && prepApplied.contains("spot_heal"),
        "prepareTransferJson forwards local_masks and spot_heal");

    Json sdrTargetSame = sdrTarget;
    sdrTargetSame["local_masks"] = prepApplied.at("local_masks");
    sdrTargetSame["spot_heal"] = prepApplied.at("spot_heal");
    const Json prepUnchanged = prepareTransferJson(capOptIn, sdrTargetSame);
    check(prepUnchanged.at("status") == "unchanged", "matching target masks+heal yields unchanged");

    const Json hdrTarget = {{"kind", "hdr"}, {"processing_version", 3}, {"hdr_processing_version", 10}};
    bool hdrThrew = false;
    try {
        (void)prepareTransferJson(capOptIn, hdrTarget);
    } catch (const TransferError& err) {
        hdrThrew = (err.reason == TransferErrorReason::Incompatible);
    }
    check(hdrThrew, "HDR target rejects local_masks/spot_heal transfer with Incompatible");

    bool hdrDirectThrew = false;
    try {
        (void)prepareHdrTransferJson(capOptIn, hdrTarget, true);
    } catch (const TransferError& err) {
        hdrDirectThrew = (err.reason == TransferErrorReason::Incompatible);
    }
    check(hdrDirectThrew, "prepareHdrTransferJson rejects local_masks/spot_heal with Incompatible");

    // Modified scope with empty masks + include_masks=true omits empty masks and throws EmptyScope
    bool emptyModThrew = false;
    try {
        (void)captureTransferJson({
            {"identifier", "src.arw"},
            {"is_raw", true},
            {"processing_version", 3},
            {"scope", "modified"},
            {"values", Json::object()},
            {"include_masks", true},
            {"local_masks", {{"layers", Json::array()}}},
        });
    } catch (const TransferError& err) {
        emptyModThrew = (err.reason == TransferErrorReason::EmptyScope);
    }
    check(emptyModThrew, "modified scope with empty masks throws EmptyScope");

    // Invalid bounds rejected in TransferPayload::parseAndValidate
    Json badMasksPayload = capOptIn;
    badMasksPayload["spot_heal"]["items"][0]["radius"] = 0.0001;
    bool badRadiusThrew = false;
    try {
        (void)TransferPayload::parseAndValidate(badMasksPayload);
    } catch (const TransferError& err) {
        badRadiusThrew = (err.reason == TransferErrorReason::InvalidPayload);
    }
    check(badRadiusThrew, "TransferPayload rejects out-of-range spot_heal radius");

    // 4. recipeToTransferPayload emits v22 local_masks/spot_heal at top level
    sony2fuji::EditRecipe v22Recipe;
    v22Recipe.schemaVersion = 22;
    v22Recipe.inputPath = "v22.dng";
    v22Recipe.outputPath = "v22.png";
    sony2fuji::EditLocalMaskLayerConfig lcfg;
    lcfg.id = "l0";
    lcfg.adjustments.exposureEv = 0.5f;
    v22Recipe.localMasks.layers.push_back(lcfg);
    sony2fuji::EditSpotHealItemConfig scfg;
    scfg.id = "s0";
    v22Recipe.spotHeal.items.push_back(scfg);
    const Json rPayload = sony2fuji::recipeToTransferPayload(v22Recipe);
    check(rPayload.contains("local_masks") && rPayload.contains("spot_heal"),
        "recipeToTransferPayload emits top-level local_masks and spot_heal");
    (void)TransferPayload::parseAndValidate(rPayload);

    // 5. gui_store::syncPhotoEditFromRequestJson v22 round-trip on Mac & Windows + explicit null reset
    const std::filesystem::path tmpRoot = std::filesystem::temp_directory_path() /
        ("rawlab-gui-v22-" + sony2fuji::platform::generateUuidV4Lowercase());
    std::filesystem::create_directories(tmpRoot);
    auto cleanup = [&]() {
        std::error_code ec;
        std::filesystem::remove_all(tmpRoot, ec);
    };
    const std::filesystem::path photoPath = tmpRoot / "photo.dng";
    {
        std::FILE* fp = std::fopen(photoPath.string().c_str(), "wb");
        check(fp != nullptr, "create temp photo for gui_store v22 test");
        if (fp) {
            std::fwrite("DNG", 1, 3, fp);
            std::fclose(fp);
        }
    }

    auto makeOpts = [&](sony2fuji::gui_store::GuiStorePlatform plat) {
        sony2fuji::gui_store::GuiStoreOptions opts;
        opts.targetPlatform = plat;
        opts.readIdentity = [&](const std::string& p, sony2fuji::gui_store::GuiStorePlatform) {
            sony2fuji::gui_store::GuiStoreFileIdentity id;
            id.path = p;
            id.size = 3;
            id.macFileNumber = 123;
            id.winFileId = "win-123";
            return id;
        };
        return opts;
    };

    auto readFile = [](const std::filesystem::path& p) -> std::string {
        std::FILE* fp = std::fopen(p.string().c_str(), "rb");
        if (!fp) return {};
        std::string out;
        char buf[4096];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) out.append(buf, n);
        std::fclose(fp);
        return out;
    };

    // Mac round-trip + orthogonal preservation + explicit null reset
    const auto macDir = tmpRoot / "mac-data";
    const auto macOpts = makeOpts(sony2fuji::gui_store::GuiStorePlatform::MacOS);
    const Json syncV22 = {
        {"data_dir", macDir.string()},
        {"photo_path", photoPath.string()},
        {"is_raster", false},
        {"adjustments", {{"local_masks", sampleMasks}, {"spot_heal", sampleHeal}}},
    };
    check(sony2fuji::gui_store::syncPhotoEditFromRequestJson(syncV22.dump(), macOpts).ok,
        "Mac sync_photo_edit v22 succeeds");
    Json macDoc = Json::parse(readFile(macDir / "Edits" / "edits.json"));
    const Json& macSettings = macDoc.at("records").at(photoPath.string()).at("state").at("settings");
    check(macSettings.value("schemaVersion", 0) == 22, "Mac sets schemaVersion=22");
    check(macSettings.at("localMasks").at("layers").size() == 1u, "Mac persists localMasks");
    check(macSettings.at("spotHeal").at("items").size() == 2u, "Mac persists spotHeal");

    const Json macReset = {
        {"data_dir", macDir.string()},
        {"photo_path", photoPath.string()},
        {"is_raster", false},
        {"adjustments", {{"local_masks", nullptr}, {"spot_heal", {{"items", Json::array()}}}}},
    };
    check(sony2fuji::gui_store::syncPhotoEditFromRequestJson(macReset.dump(), macOpts).ok,
        "Mac reset v22 succeeds");
    Json macAfter = Json::parse(readFile(macDir / "Edits" / "edits.json"));
    const Json& macSettingsAfter = macAfter.at("records").at(photoPath.string()).at("state").at("settings");
    check(!macSettingsAfter.contains("localMasks") && !macSettingsAfter.contains("spotHeal") &&
          !macSettingsAfter.contains("schemaVersion"),
        "Mac reset erases localMasks, spotHeal, and schemaVersion");

    // Windows round-trip + explicit null reset
    const auto winDir = tmpRoot / "win-data";
    const auto winOpts = makeOpts(sony2fuji::gui_store::GuiStorePlatform::Windows);
    Json winSyncV22 = syncV22;
    winSyncV22["data_dir"] = winDir.string();
    check(sony2fuji::gui_store::syncPhotoEditFromRequestJson(winSyncV22.dump(), winOpts).ok,
        "Windows sync_photo_edit v22 succeeds");
    Json winDoc = Json::parse(readFile(winDir / "Edits" / "edits.json"));
    const Json& winSettings = winDoc.at("Records").at(photoPath.string()).at("Settings");
    check(winSettings.value("SchemaVersion", 0) == 22, "Windows sets SchemaVersion=22");
    check(winSettings.at("LocalMasks").at("layers").size() == 1u, "Windows persists LocalMasks");
    check(winSettings.at("SpotHeal").at("items").size() == 2u, "Windows persists SpotHeal");

    Json winReset = macReset;
    winReset["data_dir"] = winDir.string();
    check(sony2fuji::gui_store::syncPhotoEditFromRequestJson(winReset.dump(), winOpts).ok,
        "Windows reset v22 succeeds");
    Json winAfter = Json::parse(readFile(winDir / "Edits" / "edits.json"));
    const Json& winSettingsAfter = winAfter.at("Records").at(photoPath.string()).at("Settings");
    check(!winSettingsAfter.contains("LocalMasks") && !winSettingsAfter.contains("SpotHeal") &&
          !winSettingsAfter.contains("SchemaVersion"),
        "Windows reset erases LocalMasks, SpotHeal, and SchemaVersion");

    // Invalid local_masks in gui_store rejected
    Json badGuiSync = syncV22;
    badGuiSync["adjustments"]["local_masks"]["layers"][0]["amount"] = 150.0;
    const auto badGuiRes = sony2fuji::gui_store::syncPhotoEditFromRequestJson(badGuiSync.dump(), macOpts);
    check(!badGuiRes.ok && badGuiRes.status == sony2fuji::gui_store::GuiStoreStatus::InvalidArgument,
        "gui_store rejects out-of-range local_masks amount");

    cleanup();
}

} // namespace

int main() {
    testSubComponentsAndBooleans();
    test16OperatorsAndExtendedRangeHeadroom();
    testMaskOverlayAbiValidationAndIsolation();
    testPhotoSwitchAndPipelineOrdering();
    testGeometryStressPreviewRoiAndExport();
    testOverlayEdgeCasesAndExportBitIdentity();
    testOverflowCapsTlvRollbackAndZeroOverhead();
    testV22TransferPayloadAndGuiStoreSync();
    if (gFailures != 0) {
        std::cerr << gFailures << " check(s) failed\n";
        return 1;
    }
    std::cout << "PASS: local_masks_engine_tests\n";
    return 0;
}
