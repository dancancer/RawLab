#pragma once

#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include "sony2fuji/pixel_limits.h"
#include "ffi/hdr_session.h"
#include "ffi/session_internal.h"
#include "domain/recipe/bsh_diagnostics.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/hdr/hdr_display.h"
#include "domain/hdr/hdr_look.h"
#include "pipeline/hdr/hdr_pipeline.h"
#include "base/hdr_progress.h"
#include "pipeline/hdr/hdr_gpu_facade.h"
#include "domain/color/photo_rendering.h"
#include "codecs/raw/proraw_source.h"
#include "codecs/hdr/hdr_image.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace sony2fuji::hdr_ffi {

using sony2fuji::hdr::Error;

static_assert(kHdrCameraLensDistortion == SONY2FUJI_HDR_CAMERA_LENS_DISTORTION);
static_assert(kHdrCameraLensTca == SONY2FUJI_HDR_CAMERA_LENS_TCA);
static_assert(kHdrCameraLensAutoCrop == SONY2FUJI_HDR_CAMERA_LENS_AUTO_CROP);
static_assert(kHdrCameraLensVignetting == SONY2FUJI_HDR_CAMERA_LENS_VIGNETTING);

struct ThreadMemoryShortfall {
    bool valid = false;
    uint64_t neededBytes = 0;
    uint64_t availableBytes = 0;
};

ThreadMemoryShortfall& lastMemoryShortfall() noexcept;

[[noreturn]] inline void fail(
    uint32_t reason,
    uint32_t field,
    const char* msg,
    sony2fuji_status status = SONY2FUJI_STATUS_INVALID_ARGUMENT
) {
    throw Error(static_cast<RenderStatus>(status), reason, field, msg);
}

template <class T>
inline T initialized() {
    T v{};
    v.version = 1;
    v.struct_size = sizeof(T);
    return v;
}

template <class T>
inline void header(const T* v, uint32_t field) {
    if (!v) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, field, "Missing HDR structure");
    if (v->version != 1) fail(SONY2FUJI_HDR_REASON_UNSUPPORTED_VERSION, field, "Unsupported HDR structure version", SONY2FUJI_STATUS_UNSUPPORTED);
    if (v->struct_size < sizeof(T)) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, field, "Truncated HDR structure");
}

template <class T>
inline void clearOutput(T* v) {
    const uint32_t s = v->struct_size;
    *v = initialized<T>();
    v->struct_size = s;
}

inline void prepareOutput(sony2fuji_hdr_image_pair_v1* v) {
    header(v, SONY2FUJI_HDR_FIELD_RESULT);
    if (v->owner_token || v->hdr.data || v->sdr.data) {
        fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "Release the previous HDR result first");
    }
    clearOutput(v);
}

template <class Fn>
inline sony2fuji_status boundary(sony2fuji_hdr_diagnostic_v1* diag, Fn fn) noexcept {
    auto& shortfall = lastMemoryShortfall();
    shortfall = {};
    if (diag && (diag->version != 1 || diag->struct_size < sizeof(*diag))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    auto report = [&](uint32_t r, uint32_t f) {
        if (diag) {
            diag->reason = r;
            diag->field = f;
        }
    };
    try {
        fn();
        report(0, 0);
        return SONY2FUJI_STATUS_OK;
    } catch (const ProcessingCancelled&) {
        report(0, 0);
        return SONY2FUJI_STATUS_CANCELLED;
    } catch (const Error& e) {
        if (e.hasMemoryBudget) {
            shortfall = {true, e.neededBytes, e.availableBytes};
        }
        report(e.reason, e.field);
        return static_cast<sony2fuji_status>(e.status);
    } catch (const std::bad_alloc&) {
        report(SONY2FUJI_HDR_REASON_OUT_OF_MEMORY, SONY2FUJI_HDR_FIELD_RESULT);
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::invalid_argument&) {
        report(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST);
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    } catch (...) {
        report(SONY2FUJI_HDR_REASON_NONFINITE, SONY2FUJI_HDR_FIELD_RESULT);
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

inline ToneCurveConfig toCoreToneCurveConfig(const sony2fuji_tone_curve_config& c) {
    if (c.version != SONY2FUJI_TONE_CURVE_CONFIG_VERSION || c.struct_size != sizeof(c)) {
        throw std::invalid_argument("invalid tone curve");
    }
    ToneCurveConfig r;
    r.mode = c.mode == SONY2FUJI_CURVE_CUSTOM ? ToneCurveMode::Custom
        : (c.mode == SONY2FUJI_CURVE_LEGACY ? ToneCurveMode::Legacy : static_cast<ToneCurveMode>(c.mode));
    r.count = c.count;
    for (size_t i = 0; i < kToneCurveMaxPoints; ++i) r.points[i] = {c.points[i].x, c.points[i].y};
    return r;
}

inline hdr::BufferViewDescriptor toBufferDescriptor(const sony2fuji_hdr_buffer_v1& b, uint32_t field) {
    header(&b, field);
    return {b.version, b.struct_size, b.data, b.size_bytes, b.width, b.height, b.stride_bytes, b.pixel_format, b.color_encoding,
            b.pixel_format == SONY2FUJI_HDR_RGB32F_LINEAR && b.color_encoding == SONY2FUJI_HDR_LINEAR_SRGB,
            b.pixel_format == SONY2FUJI_HDR_RGB8_SRGB && b.color_encoding == SONY2FUJI_HDR_DISPLAY_SRGB,
            b.content_headroom, b.headroom_kind};
}

inline hdr::PairSnapshot toPairSnapshot(const sony2fuji_hdr_image_pair_v1* p) {
    hdr::PairSnapshot snap{p->owner_token, toBufferDescriptor(p->hdr, SONY2FUJI_HDR_FIELD_HDR_BUFFER),
        toBufferDescriptor(p->sdr, SONY2FUJI_HDR_FIELD_SDR_BUFFER),
        {p->native_width, p->native_height, p->output_native_width, p->output_native_height, p->orientation_applied,
         p->source_intent, p->render_intent, p->is_proxy, p->decode_revision, p->source_headroom, p->source_headroom_kind}, {}};
    std::copy_n(p->source_sha256, 32, snap.sourceSha256.begin());
    return snap;
}

inline std::shared_ptr<hdr::OwnedPairRecord> readPair(const sony2fuji_hdr_image_pair_v1* p) {
    header(p, SONY2FUJI_HDR_FIELD_SOURCE);
    return hdr::acquirePairRecord(toPairSnapshot(p));
}

inline void publishPair(
    HDRImagePair pixels,
    float hdrHeadroom,
    float sdrHeadroom,
    uint32_t headroomKind,
    hdr::ExportSourceMetadata meta,
    sony2fuji_hdr_image_pair_v1* result,
    const RAWCaptureSharpeningReport* captureSharpeningReport = nullptr
) {
    auto record = std::make_shared<hdr::OwnedPairRecord>();
    record->pixels = std::move(pixels);
    record->hdrContentHeadroom = hdrHeadroom;
    record->sdrContentHeadroom = sdrHeadroom;
    record->sourceHeadroomKind = headroomKind;
    record->meta = std::move(meta);
    if (captureSharpeningReport) {
        record->hasCaptureSharpeningReport = true;
        record->captureSharpeningReport = *captureSharpeningReport;
    }
    auto fillView = [](ImageData& img, float h) {
        static_assert(sizeof(RGB) == 12);
        auto b = initialized<sony2fuji_hdr_buffer_v1>();
        b.data = img.pixels.data();
        b.width = img.width;
        b.height = img.height;
        b.stride_bytes = uint64_t(img.width) * 12;
        b.size_bytes = img.pixels.size() * sizeof(RGB);
        b.pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
        b.color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
        b.headroom_kind = SONY2FUJI_HDR_HEADROOM_MEASURED;
        b.content_headroom = hdr::measureContentHeadroom(img, h);
        return b;
    };
    auto v = initialized<sony2fuji_hdr_image_pair_v1>();
    v.struct_size = result->struct_size;
    v.hdr = fillView(record->pixels.hdr, record->hdrContentHeadroom);
    if (record->pixels.derivedSdr && record->pixels.sdr.pixels.empty()) {
        v.sdr = initialized<sony2fuji_hdr_buffer_v1>();
    } else {
        v.sdr = fillView(record->pixels.sdr, record->sdrContentHeadroom);
    }
    v.native_width = record->pixels.nativeWidth;
    v.native_height = record->pixels.nativeHeight;
    v.output_native_width = record->pixels.outputNativeWidth ? record->pixels.outputNativeWidth : v.native_width;
    v.output_native_height = record->pixels.outputNativeHeight ? record->pixels.outputNativeHeight : v.native_height;
    v.orientation_applied = 1;
    v.source_intent = uint32_t(record->pixels.sourceQuality);
    v.render_intent = uint32_t(record->pixels.renderQuality);
    v.is_proxy = record->pixels.isProxy;
    v.decode_revision = record->pixels.decodeRevision;
    v.source_headroom = record->pixels.sourceHeadroom;
    v.source_headroom_kind = record->sourceHeadroomKind;
    std::copy(record->meta.sourceSha256.begin(), record->meta.sourceSha256.end(), v.source_sha256);
    v.owner_token = hdr::registerPairRecord(std::move(record), toPairSnapshot(&v));
    *result = v;
}

inline void publishDecoded(hdr::DecodedImage decoded, const char* file, sony2fuji_hdr_image_pair_v1* result) {
    hdr::ExportSourceMetadata meta{{}, file, {}, {}};
    std::copy_n(decoded.info.sourceSha256, 32, meta.sourceSha256.begin());
    publishPair(std::move(decoded.pixels), 0.0f, 0.0f, decoded.info.headroomKind, std::move(meta), result);
}

inline void requirePath(const char* v) {
    if (!v || !*v) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_PATH, "Missing HDR file path");
}

inline void requireSession(const sony2fuji_session* h, SessionLease& lease, bool allowNull = false) {
    if (!SessionLease::acquire(h, lease, allowNull)) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_SESSION, h ? "Invalid or busy HDR session" : "Missing HDR session");
    }
}

inline void requireCpuSession(const sony2fuji_session* h, SessionLease& lease, const char* msg, bool allowNull = false) {
    requireSession(h, lease, allowNull);
    if (hdrSessionForcesGPU(lease)) fail(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU, SONY2FUJI_HDR_FIELD_SESSION, msg, SONY2FUJI_STATUS_UNSUPPORTED);
}

inline RenderBackend mapHdrGpuBackend(hdr::HdrFacadeBackend backend) noexcept {
    switch (backend) {
        case hdr::HdrFacadeBackend::Metal: return RenderBackend::Metal;
        case hdr::HdrFacadeBackend::D3D11: return RenderBackend::D3d11;
        case hdr::HdrFacadeBackend::Gles: return RenderBackend::Gles;
        case hdr::HdrFacadeBackend::None: return RenderBackend::Cpu;
    }
    return RenderBackend::Cpu;
}

inline size_t requestSize(uint32_t v) {
    constexpr size_t sizes[] = {0, sizeof(sony2fuji_hdr_request_v1), sizeof(sony2fuji_hdr_request_v2),
        sizeof(sony2fuji_hdr_request_v3), sizeof(sony2fuji_hdr_request_v4), sizeof(sony2fuji_hdr_request_v5),
        sizeof(sony2fuji_hdr_request_v6), sizeof(sony2fuji_hdr_request_v7), sizeof(sony2fuji_hdr_request_v8),
        sizeof(sony2fuji_hdr_request_v9), sizeof(sony2fuji_hdr_request_v9)};
    return v < std::size(sizes) ? sizes[v] : 0;
}

inline void validateRequestVersion(const sony2fuji_hdr_request_v1* req) {
    header(req, SONY2FUJI_HDR_FIELD_REQUEST);
    const size_t size = requestSize(req->hdr_processing_version);
    if (size == 0) fail(SONY2FUJI_HDR_REASON_UNSUPPORTED_VERSION, SONY2FUJI_HDR_FIELD_REQUEST, "Unsupported HDR processing version", SONY2FUJI_STATUS_UNSUPPORTED);
    if (req->struct_size < size) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Truncated HDR processing request");
}

template <class Req>
inline Req readExt(const sony2fuji_hdr_request_v1* req) {
    Req ext;
    std::memcpy(&ext, req, sizeof(ext));
    return ext;
}

inline HDRRenderOptions parseRenderOptions(
    const sony2fuji_hdr_request_v1* req,
    const SessionLease& session,
    std::string* lookPath = nullptr
) {
    validateRequestVersion(req);
    if (req->flip_horizontal > 1 || req->flip_vertical > 1) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR flip");
    HDRRenderOptions o{req->hdr_processing_version, req->exposure_ev, req->temperature, req->tint, req->contrast,
        req->highlights, req->shadows, req->saturation, {req->crop_x, req->crop_y, req->crop_width, req->crop_height,
        req->quarter_turns, req->flip_horizontal != 0, req->flip_vertical != 0, req->straighten_degrees,
        req->perspective_horizontal, req->perspective_vertical}, static_cast<HDRQuality>(req->intent), req->long_edge,
        {}, {}, {}, {}, {}, nullptr, 0.0f};
    if (o.processingVersion >= SONY2FUJI_HDR_PROCESSING_TONE_VERSION) {
        const auto e = readExt<sony2fuji_hdr_request_v2>(req);
        if (e.reserved != 0) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR tone request padding");
        o.tone = {e.black_point, e.white_point, e.curve_strength, toCoreToneCurveConfig(e.curve)};
    }
    if (o.processingVersion >= SONY2FUJI_HDR_PROCESSING_COLOR_VERSION) {
        const auto e = readExt<sony2fuji_hdr_request_v3>(req);
        if (e.reserved != 0) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR color request padding");
        header(&e.hsl, SONY2FUJI_HDR_FIELD_REQUEST);
        header(&e.grading, SONY2FUJI_HDR_FIELD_REQUEST);
        o.color.vibrance = e.vibrance;
        std::copy_n(e.hsl.hue, SONY2FUJI_HSL_CHANNELS, o.color.hsl.hue.begin());
        std::copy_n(e.hsl.saturation, SONY2FUJI_HSL_CHANNELS, o.color.hsl.saturation.begin());
        std::copy_n(e.hsl.lightness, SONY2FUJI_HSL_CHANNELS, o.color.hsl.lightness.begin());
        o.color.grading.wheels = {{{e.grading.shadows_hue, e.grading.shadows_saturation},
            {e.grading.midtones_hue, e.grading.midtones_saturation}, {e.grading.highlights_hue, e.grading.highlights_saturation}}};
    }
    if (o.processingVersion >= SONY2FUJI_HDR_PROCESSING_RENDITION_VERSION) {
        const auto e = readExt<sony2fuji_hdr_request_v4>(req);
        o.rendition = {e.peak_limit_ev, e.sdr_exposure_ev, e.sdr_contrast, e.sdr_saturation};
    }
    if (o.processingVersion >= SONY2FUJI_HDR_PROCESSING_EFFECTS_VERSION) {
        const auto e = readExt<sony2fuji_hdr_request_v5>(req);
        header(&e.effects, SONY2FUJI_HDR_FIELD_REQUEST);
        o.effects = {e.effects.vignette_amount, e.effects.vignette_midpoint, e.effects.vignette_roundness,
            e.effects.vignette_feather, e.effects.vignette_highlights, e.effects.grain_amount, e.effects.grain_size, e.effects.grain_roughness};
    }
    if (o.processingVersion >= SONY2FUJI_HDR_PROCESSING_DETAIL_VERSION) {
        const auto e = readExt<sony2fuji_hdr_request_v6>(req);
        o.detail = {e.sharpening, e.clarity, e.dehaze, e.denoise};
    }
    if (o.processingVersion >= SONY2FUJI_HDR_PROCESSING_LOOK_VERSION) {
        const auto e = readExt<sony2fuji_hdr_request_v7>(req);
        if (e.reserved != 0 || !(e.look_strength >= 0 && e.look_strength <= 2)) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_LOOK, "Invalid HDR look settings");
        }
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        o.look = hdr::loadLookForRequest(e.look_path, e.look_strength, e.look_sha256, lookPath);
        if (o.look) o.lookStrength = e.look_strength;
    }
    if (o.processingVersion >= SONY2FUJI_HDR_PROCESSING_CHANNEL_CURVES_VERSION) {
        const auto e = readExt<sony2fuji_hdr_request_v8>(req);
        for (size_t i = 0; i < 3; ++i) o.tone.channels[i] = toCoreToneCurveConfig(e.channels[i]);
    }
    if (o.processingVersion >= SONY2FUJI_HDR_PROCESSING_V2_GRADING_CURVE_VERSION) {
        const auto e = readExt<sony2fuji_hdr_request_v9>(req);
        if ((e.curve_apply_to_luminosity != 0 && e.curve_apply_to_luminosity != 1) ||
            e.output_sharpening > SONY2FUJI_OUTPUT_SHARPENING_HIGH ||
            e.parametric_curve.version != SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION ||
            e.parametric_curve.struct_size != sizeof(e.parametric_curve) ||
            e.parametric_curve.reserved != 0 ||
            e.grading_v2.version != SONY2FUJI_COLOR_GRADING_V2_CONFIG_VERSION ||
            e.grading_v2.struct_size != sizeof(e.grading_v2)) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR v9 request configuration");
        }
        o.tone.applyToLuminosity = e.curve_apply_to_luminosity != 0;
        o.tone.parametric = {
            e.parametric_curve.highlights,
            e.parametric_curve.lights,
            e.parametric_curve.darks,
            e.parametric_curve.shadows,
            e.parametric_curve.split_shadow,
            e.parametric_curve.split_midtone,
            e.parametric_curve.split_highlight
        };
        o.outputSharpening = static_cast<OutputSharpening>(e.output_sharpening);
        o.color.grading.wheels = {{
            {e.grading_v2.shadows_hue, e.grading_v2.shadows_saturation, e.grading_v2.shadows_luminance},
            {e.grading_v2.midtones_hue, e.grading_v2.midtones_saturation, e.grading_v2.midtones_luminance},
            {e.grading_v2.highlights_hue, e.grading_v2.highlights_saturation, e.grading_v2.highlights_luminance}
        }};
        o.color.grading.global = {
            e.grading_v2.global_hue, e.grading_v2.global_saturation, e.grading_v2.global_luminance
        };
        o.color.grading.blending = e.grading_v2.blending;
        o.color.grading.balance = e.grading_v2.balance;
    }
    validateHDRRenderOptions(o);
    return o;
}

inline bool overlaps(const void* a, uint64_t aSize, const void* b, uint64_t bSize) {
    if (!a || !b || !aSize || !bSize) return false;
    const auto ap = reinterpret_cast<uintptr_t>(a);
    const auto bp = reinterpret_cast<uintptr_t>(b);
    return ap <= bp ? aSize > bp - ap : bSize > ap - bp;
}

inline bool requestAliases(const sony2fuji_hdr_request_v1* req, const void* result, size_t size) {
    size_t bytes = sizeof(*req);
    if (req && req->version == SONY2FUJI_HDR_VERSION && req->struct_size >= bytes) {
        bytes = std::max(bytes, std::min(size_t(req->struct_size), requestSize(req->hdr_processing_version)));
    }
    return overlaps(req, bytes, result, size);
}

inline bool sourceAliases(const sony2fuji_hdr_image_pair_v1* src, const void* result, size_t size) {
    if (!src || !result) return false;
    if (overlaps(src, sizeof(*src), result, size)) return true;
    if (src->version != 1 || src->struct_size < sizeof(*src)) return false;
    return overlaps(src->hdr.data, src->hdr.size_bytes, result, size) ||
           overlaps(src->sdr.data, src->sdr.size_bytes, result, size);
}

inline hdr::CameraRawDevelopmentSpec buildCameraRawDevSpec(
    const SessionLease& session,
    const sony2fuji_hdr_camera_development_v1* development,
    bool preview,
    uint32_t longEdge,
    bool ai,
    sony2fuji_hdr_camera_development_v2& profiledOut
) {
    hdr::CameraRawDevelopmentSpec spec;
    spec.preview = preview;
    spec.longEdge = longEdge;
    spec.processingVersion = hdrSessionProcessingVersion(session);
    spec.legacySonyCrop = usesLegacySonyCrop(spec.processingVersion);
    spec.rawDetail = true;
    spec.useAi = ai;
    if (ai) {
        spec.aiKeyForFile = [&session](const char* f) { return hdrSessionCameraAIKey(session, f); };
        spec.loadAiOverride = [&session](const std::string& k, const RAWBayerSource& m) { return hdrSessionLoadCameraAI(session, k, m); };
    }
    profiledOut = {};
    if (development) {
        if (development->version == 2 && !ai) {
            if (development->struct_size < sizeof(profiledOut)) {
                fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_CAMERA_DEVELOPMENT, "Truncated HDR camera profile configuration");
            }
            std::memcpy(&profiledOut, development, sizeof(profiledOut));
        } else {
            header(development, SONY2FUJI_HDR_FIELD_CAMERA_DEVELOPMENT);
        }
        spec.hasDevelopment = true;
        spec.whiteBalance = development->white_balance;
        spec.exposureReference = development->exposure_reference;
        spec.temperature = development->temperature;
        spec.tint = development->tint;
        spec.fbddLevel = development->fbdd_level;
        spec.lensFlags = development->lens_flags;
        spec.lensProfileId = development->lens_profile_id;
        spec.getLensDatabase = [&session] { return hdrSessionLensDatabase(session); };
        if (profiledOut.base.version == 2) {
            spec.hasCameraProfile = true;
            spec.cameraProfilePath = profiledOut.profile_path;
            spec.cameraProfileSha256 = profiledOut.profile_sha256;
        }
    }
    return spec;
}

inline CanonicalEditState parseHdrJsonState(const char* editStateJson, bool requireHdr = true) {
    CanonicalEditState state;
    if (!editStateJson) {
        state.isHdr = true;
        state.schemaVersion = 16;
        return state;
    }
    if (!*editStateJson) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Empty HDR edit state JSON");
    }
    std::string error;
    if (!parseCanonicalEditState(editStateJson, state, error, {RecipeParseMode::SessionState, true})) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, error.c_str());
    }
    if (requireHdr && !state.isHdr) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Expected HDR CanonicalEditState JSON");
    }
    return state;
}

inline void parseHdrExecOptions(
    const sony2fuji_hdr_render_options_v1* options,
    HDRQuality& outIntent,
    uint32_t& outLongEdge
) {
    if (!options) {
        outIntent = HDRQuality::Final;
        outLongEdge = 0;
        return;
    }
    header(options, SONY2FUJI_HDR_FIELD_REQUEST);
    if (options->intent > SONY2FUJI_INTENT_FINAL) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR render intent");
    }
    outIntent = static_cast<HDRQuality>(options->intent);
    outLongEdge = options->long_edge;
}

inline CanonicalEditState resolveHdrEditStateForJson(
    const SessionLease* session,
    const char* editStateJson,
    bool requireHdr = true
) {
    if (!editStateJson) {
        if (session && *session && hdrSessionHasCommittedEditState(*session)) {
            CanonicalEditState committed;
            if (!hdrSessionGetCommittedEditState(*session, committed) || (requireHdr && !committed.isHdr)) {
                fail(SONY2FUJI_HDR_REASON_NOT_HDR, SONY2FUJI_HDR_FIELD_SESSION, "Committed session edit state is not HDR");
            }
            return committed;
        }
        CanonicalEditState state;
        state.isHdr = true;
        state.schemaVersion = 16;
        return state;
    }
    CanonicalEditState state = parseHdrJsonState(editStateJson, requireHdr);
    if (session && *session && state.isHdr) {
        const auto status = hdrSessionCommitHdrEditState(*session, state);
        if (status != SONY2FUJI_STATUS_OK) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Failed to commit HDR edit state");
        }
    }
    return state;
}

inline CanonicalEditState resolveHdrEditStateForCommitted(const SessionLease& session) {
    if (!session || !hdrSessionHasCommittedEditState(session)) {
        fail(SONY2FUJI_HDR_REASON_NOT_HDR, SONY2FUJI_HDR_FIELD_SESSION, "Session has no committed HDR edit state");
    }
    CanonicalEditState committed;
    if (!hdrSessionGetCommittedEditState(session, committed) || !committed.isHdr) {
        fail(SONY2FUJI_HDR_REASON_NOT_HDR, SONY2FUJI_HDR_FIELD_SESSION, "Committed session edit state is not HDR");
    }
    return committed;
}

inline HDRRenderOptions buildHdrRenderOptionsFromState(
    const sony2fuji_hdr_render_options_v1* execOptions,
    const CanonicalEditState& state,
    const SessionLease* session,
    bool loadLook,
    std::string* outLookPath
) {
    HDRQuality intent = HDRQuality::Final;
    uint32_t longEdge = 0;
    parseHdrExecOptions(execOptions, intent, longEdge);
    if (loadLook && session && *session && !state.lookPath.empty() &&
        state.hdr.processingVersion >= kHdrProcessingLookVersion) {
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(*session));
        auto opts = state.toHdrRenderOptions(intent, longEdge, true);
        if (outLookPath && opts.look) *outLookPath = state.lookPath;
        return opts;
    }
    auto opts = state.toHdrRenderOptions(intent, longEdge, loadLook);
    if (outLookPath && opts.look) *outLookPath = state.lookPath;
    return opts;
}

inline HDRRenderOptions buildHdrRenderOptionsFromJson(
    const sony2fuji_hdr_render_options_v1* execOptions,
    const char* editStateJson,
    const SessionLease* session,
    bool loadLook,
    std::string* outLookPath,
    CanonicalEditState* outState = nullptr
) {
    CanonicalEditState state = resolveHdrEditStateForJson(session, editStateJson, true);
    auto opts = buildHdrRenderOptionsFromState(execOptions, state, session, loadLook, outLookPath);
    if (outState) *outState = std::move(state);
    return opts;
}

inline hdr::CameraRawDevelopmentSpec buildCameraRawDevSpecFromState(
    const SessionLease& session,
    const CanonicalEditState& state,
    bool preview,
    uint32_t longEdge,
    std::string& outProfilePath
) {
    outProfilePath.clear();
    auto spec = state.toCameraRawDevSpec(preview, longEdge, hdrSessionProcessingVersion(session));
    if (spec.hasDevelopment) {
        if (spec.lensFlags) {
            spec.getLensDatabase = [&session] { return hdrSessionLensDatabase(session); };
        }
        if (spec.hasCameraProfile && spec.cameraProfilePath) {
            outProfilePath = spec.cameraProfilePath;
        }
        if (spec.useAi) {
            spec.aiKeyForFile = [&session](const char* f) { return hdrSessionCameraAIKey(session, f); };
            spec.loadAiOverride = [&session](const std::string& k, const RAWBayerSource& m) {
                return hdrSessionLoadCameraAI(session, k, m);
            };
        }
    }
    return spec;
}

inline bool validateHdrFloatSourceFor8Bit(const sony2fuji_hdr_buffer_v1* source, sony2fuji_status& outError) noexcept {
    if (source->version != SONY2FUJI_HDR_VERSION) {
        outError = SONY2FUJI_STATUS_UNSUPPORTED;
        return false;
    }
    if (source->struct_size < sizeof(*source) || !source->data ||
        source->width == 0 || source->height == 0 ||
        source->width > UINT32_MAX / 4u ||
        source->height > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        static_cast<uint64_t>(source->width) * static_cast<uint64_t>(source->height) > UINT32_MAX ||
        source->pixel_format != SONY2FUJI_HDR_RGB32F_LINEAR ||
        source->color_encoding != SONY2FUJI_HDR_LINEAR_SRGB) {
        outError = SONY2FUJI_STATUS_INVALID_ARGUMENT;
        return false;
    }
    const uint64_t rowBytes = static_cast<uint64_t>(source->width) * 3u * sizeof(float);
    if (source->stride_bytes < rowBytes ||
        (source->height > 1u &&
         source->stride_bytes > (std::numeric_limits<uint64_t>::max() - rowBytes) / (source->height - 1u))) {
        outError = SONY2FUJI_STATUS_INVALID_ARGUMENT;
        return false;
    }
    const uint64_t requiredBytes = static_cast<uint64_t>(source->height - 1u) * source->stride_bytes + rowBytes;
    if (requiredBytes > source->size_bytes || source->size_bytes > std::numeric_limits<size_t>::max()) {
        outError = SONY2FUJI_STATUS_INVALID_ARGUMENT;
        return false;
    }
    return true;
}

inline bool validateHdrDisplayPlane(const sony2fuji_hdr_buffer_v1* plane, sony2fuji_status& outError) noexcept {
    if (!plane) {
        outError = SONY2FUJI_STATUS_INVALID_ARGUMENT;
        return false;
    }
    if (!validateHdrFloatSourceFor8Bit(plane, outError)) return false;
    if (uint64_t(plane->width) * plane->height > kMaxSourcePixels || plane->stride_bytes % sizeof(float) != 0 ||
        reinterpret_cast<uintptr_t>(plane->data) % alignof(float) != 0) {
        outError = SONY2FUJI_STATUS_INVALID_ARGUMENT;
        return false;
    }
    return true;
}

}
