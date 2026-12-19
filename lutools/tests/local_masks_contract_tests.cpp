#include "test_harness.h"

#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/params_binary_tlv.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_spot_heal.h"
#include "pipeline/sdr/pipeline.h"
#include "domain/recipe/render_params.h"
#include "ffi/session_internal.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

using rawlab::test::require;

struct SessionGuard {
    sony2fuji_session* ptr = nullptr;
    SessionGuard() {
        require(sony2fuji_session_create(&ptr) == SONY2FUJI_STATUS_OK && ptr != nullptr,
            "sony2fuji_session_create failed", __FILE__, __LINE__);
    }
    ~SessionGuard() {
        if (ptr) sony2fuji_session_destroy(ptr);
    }
    SessionGuard(const SessionGuard&) = delete;
    SessionGuard& operator=(const SessionGuard&) = delete;
};

sony2fuji::CanonicalEditState inspectCommitted(
    const sony2fuji_session* handle,
    bool* outHas = nullptr,
    uint64_t* outRev = nullptr
) {
    SessionLease lease;
    require(SessionLease::acquire(handle, lease), "SessionLease::acquire failed", __FILE__, __LINE__);
    if (outHas) *outHas = lease.raw()->pipeline.hasCommittedEditState();
    if (outRev) *outRev = lease.raw()->pipeline.editStateRevision();
    sony2fuji::CanonicalEditState st;
    lease.raw()->pipeline.getCommittedEditState(st);
    return st;
}

void testLocalMasksAndSpotHealContracts() {
    using namespace sony2fuji;

    LocalMaskStackOptions masks{};
    LocalMaskLayer layer{};
    layer.id = "layer-1";
    layer.name = "局部压暗";
    layer.enabled = true;
    layer.inverted = false;
    layer.amount = 90.0f;

    MaskComponent lin{};
    lin.id = "c1";
    lin.kind = MaskComponentKind::LinearGradient;
    lin.op = MaskBooleanOp::Add;
    lin.linear = {{-0.1f, 0.0f}, {0.8f, 0.6f}, 75.0f};
    layer.components.push_back(lin);

    MaskComponent rad{};
    rad.kind = MaskComponentKind::RadialGradient;
    rad.op = MaskBooleanOp::Subtract;
    rad.inverted = true;
    rad.opacity = 55.0f;
    rad.radial = {{0.5f, 0.5f}, 0.3f, 0.2f, 15.0f, 60.0f, 40.0f};
    layer.components.push_back(rad);

    MaskComponent brush{};
    brush.kind = MaskComponentKind::Brush;
    brush.op = MaskBooleanOp::Add;
    BrushStroke st{};
    st.radius = 0.03f;
    st.feather = 50.0f;
    st.flow = 85.0f;
    st.density = 95.0f;
    st.autoMask = true;
    st.erase = false;
    st.points = {{-0.0f, 0.2f}, {0.3f, 0.4f}, {0.6f, 0.5f}};
    brush.brush.strokes.push_back(st);
    layer.components.push_back(brush);

    MaskComponent lum{};
    lum.kind = MaskComponentKind::LuminanceRange;
    lum.op = MaskBooleanOp::Intersect;
    lum.luminanceRange = {0.4f, 0.9f, 0.1f, 0.05f};
    layer.components.push_back(lum);

    MaskComponent col{};
    col.kind = MaskComponentKind::ColorRange;
    col.op = MaskBooleanOp::Intersect;
    col.colorRange = {195.0f, 0.5f, 0.6f, 50.0f, 45.0f, 55.0f, 65.0f};
    layer.components.push_back(col);

    MaskComponent lowSat{};
    lowSat.kind = MaskComponentKind::LowSatProtect;
    lowSat.op = MaskBooleanOp::Intersect;
    lowSat.lowSatProtect = {0.35f, 0.25f, 80.0f};
    layer.components.push_back(lowSat);

    layer.adjustments.exposureEv = -0.5f;
    layer.adjustments.contrast = 0.15f;
    layer.adjustments.highlights = -0.25f;
    layer.adjustments.shadows = 0.1f;
    layer.adjustments.blackPoint = -0.05f;
    layer.adjustments.whitePoint = 0.05f;
    layer.adjustments.temperature = -10.0f;
    layer.adjustments.tint = 3.0f;
    layer.adjustments.saturation = 0.2f;
    layer.adjustments.hueShift = 12.0f;
    layer.adjustments.texture = 0.1f;
    layer.adjustments.clarity = 0.15f;
    layer.adjustments.dehaze = 0.2f;
    layer.adjustments.sharpening = -0.1f;
    layer.adjustments.denoise = 0.25f;
    layer.adjustments.toneCurve.mode = ToneCurveMode::Custom;
    layer.adjustments.toneCurve.count = 3;
    layer.adjustments.toneCurve.points[0] = {0.05, 0.02};
    layer.adjustments.toneCurve.points[1] = {0.5, 0.55};
    layer.adjustments.toneCurve.points[2] = {0.95, 0.96};
    masks.layers.push_back(layer);

    SpotHealOptions heal{};
    SpotHealItem cSpot{};
    cSpot.id = "s1";
    cSpot.mode = SpotHealMode::Heal;
    cSpot.shape = SpotHealShape::Circle;
    cSpot.sourceMode = SpotHealSourceMode::Auto;
    cSpot.radius = 0.01f;
    cSpot.target = {0.25f, 0.35f};
    heal.items.push_back(cSpot);

    SpotHealItem strokeSpot{};
    strokeSpot.id = "s2";
    strokeSpot.mode = SpotHealMode::Clone;
    strokeSpot.shape = SpotHealShape::Stroke;
    strokeSpot.sourceMode = SpotHealSourceMode::Manual;
    strokeSpot.radius = 0.02f;
    strokeSpot.feather = 65.0f;
    strokeSpot.opacity = 90.0f;
    strokeSpot.target = {0.6f, 0.7f};
    strokeSpot.source = {0.65f, 0.75f};
    strokeSpot.points = {{0.58f, 0.68f}, {0.62f, 0.72f}};
    heal.items.push_back(strokeSpot);

    require(masks.valid() && masks.active(), "masks fixture must be valid & active", __FILE__, __LINE__);
    require(heal.valid() && heal.active(), "heal fixture must be valid & active", __FILE__, __LINE__);

    // Inverted layer with empty component list is still active (full-canvas inverted mask).
    {
        LocalMaskLayer invEmpty{};
        invEmpty.inverted = true;
        invEmpty.adjustments.exposureEv = 0.5f;
        require(invEmpty.valid() && invEmpty.active(),
            "inverted layer with empty components and active adjustment must be active", __FILE__, __LINE__);
        invEmpty.inverted = false;
        require(invEmpty.valid() && !invEmpty.active(),
            "non-inverted layer with empty components must be inactive", __FILE__, __LINE__);
    }

    // Wave 0 SpotHeal stub remains an exact no-op; Wave 1A applyLocalMasks is active and alters pixels.
    {
        ImageData tiny{};
        tiny.width = 1;
        tiny.height = 1;
        tiny.pixels = {RGB(0.25f, 0.5f, 0.75f)};
        applySpotHeal(tiny, heal);
        require(tiny.pixels[0].r == 0.25f && tiny.pixels[0].g == 0.5f && tiny.pixels[0].b == 0.75f,
            "Wave 0 spot heal stub must not alter pixels", __FILE__, __LINE__);
        applyLocalMasks(tiny, masks);
        require(tiny.pixels[0].r != 0.25f || tiny.pixels[0].g != 0.5f || tiny.pixels[0].b != 0.75f,
            "Active local masks must alter pixels", __FILE__, __LINE__);
    }

    // FullSnapshot RFB1 encode -> apply -> inspect round-trip + signed zero normalization.
    CanonicalEditState snap{};
    snap.schemaVersion = 22u;
    snap.processingVersion = ProcessingVersion::BasicV3;
    snap.exposureEv = 0.3f;
    snap.localMasks = masks;
    snap.spotHeal = heal;
    const auto fullFrame = tlv::encodeFullSnapshot(snap);

    SessionGuard s;
    require(sony2fuji_apply_params_binary(s.ptr, fullFrame.data(), fullFrame.size()) == SONY2FUJI_STATUS_OK,
        "FullSnapshot with v22 localMasks and spotHeal must commit", __FILE__, __LINE__);
    uint64_t rev = 0;
    const auto committed = inspectCommitted(s.ptr, nullptr, &rev);
    require(rev == 1 && committed.schemaVersion == 22u &&
            committed.localMasks == masks && committed.spotHeal == heal,
        "committed v22 localMasks and spotHeal must round-trip identically", __FILE__, __LINE__);
    require(!std::signbit(committed.localMasks.layers[0].components[2].brush.strokes[0].points[0].x),
        "RFB1 local mask blob must normalize -0.0f to +0.0f", __FILE__, __LINE__);

    // Verify JSON session channel (sony2fuji_apply_params_json) matches RFB1 committed state.
    {
        SessionGuard sJson;
        const char* sessionJson = R"({
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.3},
                "local_masks": {
                    "layers": [{
                        "id": "layer-1",
                        "name": "局部压暗",
                        "enabled": true,
                        "inverted": false,
                        "amount": 90.0,
                        "components": [
                            {"id": "c1", "kind": "linear_gradient", "op": "add", "linear": {"start": {"x": -0.1, "y": 0.0}, "end": {"x": 0.8, "y": 0.6}, "feather": 75.0}},
                            {"kind": "radial_gradient", "op": "subtract", "inverted": true, "opacity": 55.0, "radial": {"center": {"x": 0.5, "y": 0.5}, "radius_x": 0.3, "radius_y": 0.2, "rotation_deg": 15.0, "feather": 60.0, "midpoint": 40.0}},
                            {"kind": "brush", "op": "add", "brush": {"strokes": [{"radius": 0.03, "feather": 50.0, "flow": 85.0, "density": 95.0, "auto_mask": true, "erase": false, "points": [{"x": 0.0, "y": 0.2}, {"x": 0.3, "y": 0.4}, {"x": 0.6, "y": 0.5}]}]}},
                            {"kind": "luminance_range", "op": "intersect", "luminance_range": {"low": 0.4, "high": 0.9, "low_feather": 0.1, "high_feather": 0.05}},
                            {"kind": "color_range", "op": "intersect", "color_range": {"src_hue": 195.0, "src_saturation": 0.5, "src_luminance": 0.6, "range": 50.0, "hue_range": 45.0, "sat_range": 55.0, "lum_range": 65.0}},
                            {"kind": "low_sat_protect", "op": "intersect", "low_sat_protect": {"threshold": 0.35, "feather": 0.25, "strength": 80.0}}
                        ],
                        "adjustments": {
                            "exposure_ev": -0.5, "contrast": 0.15, "highlights": -0.25, "shadows": 0.1,
                            "black_point": -0.05, "white_point": 0.05, "temperature": -10.0, "tint": 3.0,
                            "saturation": 0.2, "hue_shift": 12.0, "texture": 0.1, "clarity": 0.15,
                            "dehaze": 0.2, "sharpening": -0.1, "denoise": 0.25,
                            "tone_curve": {"mode": "custom", "points": [[0.05, 0.02], [0.5, 0.55], [0.95, 0.96]]}
                        }
                    }]
                },
                "spot_heal": {
                    "items": [
                        {"id": "s1", "mode": "heal", "shape": "circle", "source_mode": "auto", "radius": 0.01, "target": {"x": 0.25, "y": 0.35}},
                        {"id": "s2", "mode": "clone", "shape": "stroke", "source_mode": "manual", "radius": 0.02, "feather": 65.0, "opacity": 90.0, "target": {"x": 0.6, "y": 0.7}, "source": {"x": 0.65, "y": 0.75}, "points": [{"x": 0.58, "y": 0.68}, {"x": 0.62, "y": 0.72}]}
                    ]
                }
            }
        })";
        require(sony2fuji_apply_params_json(sJson.ptr, sessionJson) == SONY2FUJI_STATUS_OK,
            "sony2fuji_apply_params_json must commit v22 local_masks and spot_heal", __FILE__, __LINE__);
        const auto jCommitted = inspectCommitted(sJson.ptr);
        require(jCommitted.localMasks == committed.localMasks && jCommitted.spotHeal == committed.spotHeal,
            "JSON and RFB1 binary channels must produce identical committed localMasks and spotHeal", __FILE__, __LINE__);
    }

    // IncrementalPatch updates SpotHeal while preserving LocalMasks.
    {
        SpotHealOptions singleHeal{};
        singleHeal.items.push_back(cSpot);
        tlv::FrameBuilder p(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        p.addSpotHeal(singleHeal);
        const auto bytes = p.build();
        require(sony2fuji_apply_params_binary(s.ptr, bytes.data(), bytes.size()) == SONY2FUJI_STATUS_OK,
            "IncrementalPatch updating SpotHeal must succeed", __FILE__, __LINE__);
        const auto cur = inspectCommitted(s.ptr, nullptr, &rev);
        require(rev == 2 && cur.localMasks == masks && cur.spotHeal == singleHeal,
            "IncrementalPatch must preserve untouched LocalMasks", __FILE__, __LINE__);
    }

    // Atomic rollback on malformed/truncated/trailing-byte/wrong-version/reserved/HDR-in-SDR frames.
    const uint64_t stableRev = rev;
    auto expectRollback = [&](const std::vector<uint8_t>& frame, const char* msg) {
        const auto rc = sony2fuji_apply_params_binary(s.ptr, frame.data(), frame.size());
        uint64_t curRev = 0;
        const auto cur = inspectCommitted(s.ptr, nullptr, &curRev);
        require(rc == SONY2FUJI_STATUS_INVALID_ARGUMENT && curRev == stableRev &&
                cur.exposureEv == 0.3f && cur.localMasks == masks && cur.spotHeal.items.size() == 1,
            msg, __FILE__, __LINE__);
    };
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        // 26 加入 A3 negative_scan 后成为合法版本，未知版本改用 27。
        b.addU32(tlv::Tag::SchemaVersion, 27u);
        expectRollback(b.build(), "unsupported schema_version 27 must rollback in RFB1");
    }
    {
        const uint8_t badBlob[8] = {2, 0, 0, 0, 0, 0, 0, 0};
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addBlob(tlv::Tag::LocalMasks, badBlob, sizeof(badBlob));
        expectRollback(b.build(), "LocalMasks unsupported blobVersion must rollback");
    }
    {
        const uint8_t trailingBlob[9] = {1, 0, 0, 0, 0, 0, 0, 0, 0xFF};
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addBlob(tlv::Tag::SpotHeal, trailingBlob, sizeof(trailingBlob));
        expectRollback(b.build(), "SpotHeal trailing byte must rollback");
    }
    {
        const uint8_t shortBlob[6] = {1, 0, 0, 0, 1, 0};
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addBlob(tlv::Tag::LocalMasks, shortBlob, sizeof(shortBlob));
        expectRollback(b.build(), "truncated LocalMasks blob must rollback");
    }
    {
        LocalMaskStackOptions badMasks = masks;
        badMasks.layers[0].adjustments.exposureEv = 9.0f;
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addF32(tlv::Tag::ExposureEv, 1.5f);
        b.addLocalMasks(badMasks);
        expectRollback(b.build(), "out-of-range LocalMasks must atomically rollback whole patch");
    }
    {
        LocalMaskStackOptions nanMasks = masks;
        nanMasks.layers[0].amount = std::numeric_limits<float>::quiet_NaN();
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addLocalMasks(nanMasks);
        expectRollback(b.build(), "NaN inside LocalMasks blob must rollback");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addU32(static_cast<tlv::Tag>(0x0900u), 1u);
        expectRollback(b.build(), "reserved 0x0900 tag must be rejected as unknown");
    }
    {
        tlv::FrameBuilder b(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        b.addU32(tlv::Tag::HdrProcessingVersion, 9u);
        expectRollback(b.build(), "HDR-only tag 0x0700 must still be rejected in SDR frame");
    }
    {
        tlv::FrameBuilder h1(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        h1.addLocalMasks(masks);
        CanonicalEditState tmp{};
        tlv::FrameOp outOp{};
        std::string err;
        require(!tlv::decodeEditStateBinaryFrame(h1.build().data(), h1.build().size(), false, tmp, tmp, outOp, &err),
            "HDR frame must reject Tag::LocalMasks", __FILE__, __LINE__);

        tlv::FrameBuilder h2(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Hdr);
        h2.addSpotHeal(heal);
        require(!tlv::decodeEditStateBinaryFrame(h2.build().data(), h2.build().size(), false, tmp, tmp, outOp, &err),
            "HDR frame must reject Tag::SpotHeal", __FILE__, __LINE__);
    }

    // Nullable clear via IncrementalPatch.
    {
        tlv::FrameBuilder clr(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Sdr);
        clr.addNull(tlv::Tag::LocalMasks, tlv::ValueType::Blob);
        clr.addNull(tlv::Tag::SpotHeal, tlv::ValueType::Blob);
        const auto bytes = clr.build();
        require(sony2fuji_apply_params_binary(s.ptr, bytes.data(), bytes.size()) == SONY2FUJI_STATUS_OK,
            "IS_NULL clear of LocalMasks and SpotHeal must succeed", __FILE__, __LINE__);
        const auto cur = inspectCommitted(s.ptr, nullptr, &rev);
        require(rev == stableRev + 1 && cur.localMasks.isDefault() && cur.spotHeal.isDefault(),
            "IS_NULL must reset LocalMasks and SpotHeal to empty", __FILE__, __LINE__);
    }

    // Total points, UTF-8 control char, and upper-limit guards.
    {
        require(!validLocalEditUtf8(std::string("bad\x01id"), 64), "control byte rejected", __FILE__, __LINE__);
        require(!validLocalEditUtf8(std::string("\xC0\xAF"), 64), "overlong UTF-8 rejected", __FILE__, __LINE__);
        require(!validLocalEditUtf8(std::string(65, 'a'), 64), "oversized label rejected", __FILE__, __LINE__);
        require(validLocalEditUtf8("天空蒙版-01", 64), "valid UTF-8 accepted", __FILE__, __LINE__);

        LocalMaskStackOptions overBrush{};
        LocalMaskLayer bl{};
        MaskComponent bc{};
        bc.kind = MaskComponentKind::Brush;
        BrushStroke bs{};
        bs.radius = 0.02f;
        bs.points.assign(kLocalMaskMaxPointsPerStroke, MaskPoint{0.5f, 0.5f});
        bc.brush.strokes.assign(65u, bs); // 65 * 512 = 33280 > 32768
        bl.components.push_back(std::move(bc));
        overBrush.layers.push_back(std::move(bl));
        require(!overBrush.valid(), "LocalMaskStackOptions must reject > 32768 total brush points", __FILE__, __LINE__);

        SpotHealOptions overHeal{};
        SpotHealItem hi{};
        hi.shape = SpotHealShape::Stroke;
        hi.radius = 0.01f;
        hi.points.assign(kSpotHealMaxPointsPerStroke, SpotHealPoint{0.5f, 0.5f});
        overHeal.items.assign(33u, hi); // 33 * 256 = 8448 > 8192
        require(!overHeal.valid(), "SpotHealOptions must reject > 8192 total stroke points", __FILE__, __LINE__);

        SpotHealOptions overCount{};
        overCount.items.assign(kSpotHealMaxItems + 1u, cSpot);
        require(!overCount.valid(), "SpotHealOptions must reject > 128 items", __FILE__, __LINE__);

        LocalMaskLayer overComps{};
        overComps.components.assign(kLocalMaskMaxComponentsPerLayer + 1u, lin);
        require(!overComps.valid(), "LocalMaskLayer must reject > 16 components", __FILE__, __LINE__);
    }

    // Core single-source coordinate projection wrapper round-trip.
    {
        GeometryOptions g{};
        g.crop_x = 0.05f;
        g.crop_y = 0.1f;
        g.crop_width = 0.8f;
        g.crop_height = 0.75f;
        g.quarter_turns = 3;
        g.flip_vertical = true;
        g.straighten_degrees = -3.0f;
        g.perspective_horizontal = -0.1f;
        g.perspective_vertical = 0.05f;
        MaskPoint src{}, back{};
        require(projectMaskPointOutputToSource(3000, 2000, g, {0.5f, 0.5f}, src) &&
                projectMaskPointSourceToOutput(3000, 2000, g, src, back) &&
                std::abs(back.x - 0.5f) < 1e-3f && std::abs(back.y - 0.5f) < 1e-3f,
            "projectMaskPoint output <-> source wrapper round-trip must succeed", __FILE__, __LINE__);
        SpotHealPoint hs{}, hb{};
        require(projectSpotHealPointOutputToSource(3000, 2000, g, {0.5f, 0.5f}, hs) &&
                projectSpotHealPointSourceToOutput(3000, 2000, g, hs, hb) &&
                std::abs(hb.x - 0.5f) < 1e-3f && std::abs(hb.y - 0.5f) < 1e-3f,
            "projectSpotHealPoint output <-> source wrapper round-trip must succeed", __FILE__, __LINE__);
    }

    // RenderParams::validForGpu() and validateRenderParams() enforce localMasks.valid() and spotHeal.valid().
    {
        RenderParams rp{};
        rp.inputPath = "photo.DNG";
        rp.localMasks = masks;
        rp.spotHeal = heal;
        require(rp.validForGpu(), "RenderParams::validForGpu accepts valid localMasks/spotHeal", __FILE__, __LINE__);
        require(validateRenderParams(rp, true) == RenderStatus::Ok,
            "validateRenderParams accepts valid localMasks/spotHeal", __FILE__, __LINE__);

        RenderParams badMaskRp = rp;
        badMaskRp.localMasks.layers[0].amount = 101.0f;
        require(!badMaskRp.validForGpu(), "RenderParams::validForGpu rejects invalid localMasks", __FILE__, __LINE__);
        require(validateRenderParams(badMaskRp, true) == RenderStatus::InvalidArgument,
            "validateRenderParams rejects invalid localMasks", __FILE__, __LINE__);

        RenderParams badHealRp = rp;
        badHealRp.spotHeal.items[0].radius = 0.0f;
        require(!badHealRp.validForGpu(), "RenderParams::validForGpu rejects invalid spotHeal", __FILE__, __LINE__);
        require(validateRenderParams(badHealRp, true) == RenderStatus::InvalidArgument,
            "validateRenderParams rejects invalid spotHeal", __FILE__, __LINE__);
    }
}

} // namespace

TEST_MAIN(
    testLocalMasksAndSpotHealContracts();
)
