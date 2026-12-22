#include "ffi/sony2fuji_hdr_internal.h"

#include <mutex>

namespace sony2fuji::hdr_ffi {

ThreadMemoryShortfall& lastMemoryShortfall() noexcept {
    static thread_local ThreadMemoryShortfall shortfall;
    return shortfall;
}

}

namespace {
using namespace sony2fuji;
using namespace sony2fuji::hdr_ffi;

sony2fuji_hdr_source_info_v1 toFfiSourceInfo(const HDRSourceInfo& i, uint32_t structSize) {
    sony2fuji_hdr_source_info_v1 r{1, structSize, i.width, i.height, i.orientation, i.container, i.protocol,
                                   i.colorDescription, i.contentHeadroom, i.headroomKind, {}};
    std::copy_n(i.sourceSha256, 32, r.source_sha256);
    return r;
}

template <class ProbeFn>
sony2fuji_status probeFileEntry(
    const char* file,
    sony2fuji_hdr_source_info_v1* info,
    sony2fuji_hdr_diagnostic_v1* diag,
    ProbeFn fn
) {
    return boundary(diag, [&] {
        header(info, SONY2FUJI_HDR_FIELD_RESULT);
        clearOutput(info);
        requirePath(file);
        *info = toFfiSourceInfo(fn(file), info->struct_size);
    });
}

sony2fuji_status decodeCameraRawEntry(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    const sony2fuji_hdr_camera_development_v1* development,
    bool ai,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "Camera RAW HDR development is CPU only", true);
        header(options, SONY2FUJI_HDR_FIELD_REQUEST);
        requirePath(file);
        hdr::validateDecodeSize(options->intent, options->long_edge, true);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        sony2fuji_hdr_camera_development_v2 profiled{};
        const auto spec = buildCameraRawDevSpec(session, development, options->intent == SONY2FUJI_INTENT_PREVIEW,
            options->long_edge, ai, profiled);
        auto decoded = hdr::decodeCameraRaw(file, spec);
        hdr::ExportSourceMetadata meta{{}, file, {}, decoded.usedCameraProfile ? profiled.profile_path : ""};
        const RAWCaptureSharpeningReport csReport = decoded.captureSharpeningReport;
        publishPair(std::move(decoded.pixels), 0.0f, 0.0f, decoded.sourceHeadroomKind, std::move(meta), result, &csReport);
        reportHdrProgress(1000, 1000);
        if (session) {
            hdrSessionSetCaptureSharpeningReport(session, &csReport);
            hdrSessionDidDecodeRaw(session);
            hdrSessionDidRenderCPU(session);
        }
    });
}

sony2fuji_status decodeCameraRawJsonEntry(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    const char* edit_state_json,
    bool generateSdr,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "Camera RAW HDR development is CPU only", true);
        header(options, SONY2FUJI_HDR_FIELD_REQUEST);
        requirePath(file);
        hdr::validateDecodeSize(options->intent, options->long_edge, true);
        const auto state = resolveHdrEditStateForJson(session ? &session : nullptr, edit_state_json, false);
        std::string profilePath;
        const auto spec = buildCameraRawDevSpecFromState(
            session, state, options->intent == SONY2FUJI_INTENT_PREVIEW, options->long_edge, profilePath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        auto decoded = hdr::decodeCameraRaw(file, spec, generateSdr);
        hdr::ExportSourceMetadata meta{{}, file, {}, decoded.usedCameraProfile ? std::move(profilePath) : ""};
        const RAWCaptureSharpeningReport csReport = decoded.captureSharpeningReport;
        publishPair(std::move(decoded.pixels), 0.0f, 0.0f, decoded.sourceHeadroomKind, std::move(meta), result, &csReport);
        reportHdrProgress(1000, 1000);
        if (session) {
            hdrSessionSetCaptureSharpeningReport(session, &csReport);
            hdrSessionDidDecodeRaw(session);
            hdrSessionDidRenderCPU(session);
        }
    });
}

sony2fuji_status encodeHdrDisplay8Buffer(
    const sony2fuji_hdr_buffer_v1* source,
    bool bgra,
    sony2fuji_buffer* outBuf
) noexcept {
    if (!outBuf || !source || overlaps(source, sizeof(*source), outBuf, sizeof(*outBuf))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (source->struct_size >= sizeof(*source) && source->data && source->size_bytes > 0 &&
        overlaps(source->data, source->size_bytes, outBuf, sizeof(*outBuf))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    *outBuf = {};
    sony2fuji_status err = SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!validateHdrFloatSourceFor8Bit(source, err)) {
        return err;
    }
    try {
        sony2fuji::OwnedPixelBuffer owned;
        const auto status = sony2fuji::encodeDisplay8BufferFromFloatRgb(
            static_cast<const float*>(source->data),
            source->width,
            source->height,
            source->stride_bytes,
            bgra,
            owned);
        if (status != sony2fuji::RenderStatus::Ok) {
            return toFfiStatus(status);
        }
        *outBuf = toFfiBuffer(owned);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}
}

extern "C" {
sony2fuji_status sony2fuji_hdr_encode_rgba16(
    const sony2fuji_hdr_buffer_v1* source,
    sony2fuji_buffer* out_rgba16
) {
    if (!out_rgba16 || !source || overlaps(source, sizeof(*source), out_rgba16, sizeof(*out_rgba16))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (source->struct_size >= sizeof(*source) && source->data && source->size_bytes > 0 &&
        overlaps(source->data, source->size_bytes, out_rgba16, sizeof(*out_rgba16))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    *out_rgba16 = {};
    if (source->version != SONY2FUJI_HDR_VERSION) {
        return SONY2FUJI_STATUS_UNSUPPORTED;
    }
    if (source->struct_size < sizeof(*source) || !source->data ||
        source->width == 0 || source->height == 0 ||
        source->width > UINT32_MAX / 8u ||
        static_cast<uint64_t>(source->width) * static_cast<uint64_t>(source->height) > UINT32_MAX ||
        source->pixel_format != SONY2FUJI_HDR_RGB32F_LINEAR ||
        source->color_encoding != SONY2FUJI_HDR_LINEAR_SRGB) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint64_t rowBytes = static_cast<uint64_t>(source->width) * 3u * sizeof(float);
    if (source->stride_bytes < rowBytes ||
        (source->height > 1u &&
         source->stride_bytes > (std::numeric_limits<uint64_t>::max() - rowBytes) / (source->height - 1u))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint64_t requiredBytes = static_cast<uint64_t>(source->height - 1u) * source->stride_bytes + rowBytes;
    if (requiredBytes > source->size_bytes || source->size_bytes > std::numeric_limits<size_t>::max()) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::OwnedPixelBuffer rgba16 = sony2fuji::encodeRgba16BufferFromFloatRgb(
            static_cast<const float*>(source->data),
            source->width,
            source->height,
            source->stride_bytes,
            true);
        if (!rgba16.data) {
            return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        }
        *out_rgba16 = toFfiBuffer(rgba16);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_hdr_encode_rgba8(
    const sony2fuji_hdr_buffer_v1* source,
    sony2fuji_buffer* out_rgba8
) {
    return encodeHdrDisplay8Buffer(source, false, out_rgba8);
}

sony2fuji_status sony2fuji_hdr_encode_bgra8(
    const sony2fuji_hdr_buffer_v1* source,
    sony2fuji_buffer* out_bgra8
) {
    return encodeHdrDisplay8Buffer(source, true, out_bgra8);
}

sony2fuji_status sony2fuji_hdr_encode_rgba8_into(
    const sony2fuji_hdr_buffer_v1* source,
    void* dst,
    uint64_t dst_size_bytes,
    uint64_t dst_stride_bytes
) {
    if (!source || !dst || overlaps(source, sizeof(*source), dst, dst_size_bytes)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji_status err = SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!validateHdrFloatSourceFor8Bit(source, err)) {
        return err;
    }
    if (overlaps(source->data, source->size_bytes, dst, dst_size_bytes)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        return toFfiStatus(sony2fuji::encodeDisplay8IntoFloatRgb(
            static_cast<const float*>(source->data),
            source->width,
            source->height,
            source->stride_bytes,
            false,
            dst,
            dst_size_bytes,
            dst_stride_bytes));
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_hdr_analyze_luminance(
    const sony2fuji_hdr_buffer_v1* image,
    uint32_t* ev_bins,
    uint32_t* above_white,
    float* peak_luminance
) {
    if (!ev_bins || !above_white || !peak_luminance) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji_status err = SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!validateHdrDisplayPlane(image, err)) return err;
    try {
        hdr::LuminanceStatistics stats;
        if (!hdr::analyzeLuminance(static_cast<const float*>(image->data), image->width, image->height,
                static_cast<size_t>(image->stride_bytes / sizeof(float)), stats)) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        std::copy(std::begin(stats.bins), std::end(stats.bins), ev_bins);
        *above_white = stats.aboveWhite;
        *peak_luminance = stats.peak;
        return SONY2FUJI_STATUS_OK;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_hdr_display_into(
    const sony2fuji_hdr_buffer_v1* hdrPlane,
    const sony2fuji_hdr_buffer_v1* sdrPlane,
    float display_headroom,
    float content_headroom,
    uint32_t flags,
    void* dst,
    uint64_t dst_size_bytes,
    uint64_t dst_stride_bytes
) {
    static_assert(uint32_t(hdr::kDisplaySdr) == SONY2FUJI_HDR_DISPLAY_SDR &&
        uint32_t(hdr::kDisplayFalseColor) == SONY2FUJI_HDR_DISPLAY_FALSE_COLOR &&
        uint32_t(hdr::kDisplayP3) == SONY2FUJI_HDR_DISPLAY_P3 &&
        uint32_t(hdr::kDisplayClampSdr) == SONY2FUJI_HDR_DISPLAY_CLAMP_SDR &&
        uint32_t(hdr::kDisplayBgra8Srgb) == SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB, "HDR display flags");
    const bool falseColor = (flags & SONY2FUJI_HDR_DISPLAY_FALSE_COLOR) != 0;
    const bool bgra8 = (flags & SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB) != 0;
    const bool contradictory = bgra8 &&
        ((flags & SONY2FUJI_HDR_DISPLAY_P3) != 0 || (!falseColor && (flags & SONY2FUJI_HDR_DISPLAY_SDR) == 0));
    if (!dst || (flags & ~uint32_t(hdr::kDisplayAllFlags)) != 0 || contradictory || (!sdrPlane && !falseColor) ||
        !std::isfinite(content_headroom) || content_headroom < 1.0f) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji_status err = SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!validateHdrDisplayPlane(hdrPlane, err) || (sdrPlane && !validateHdrDisplayPlane(sdrPlane, err))) return err;
    if (sdrPlane && (sdrPlane->width != hdrPlane->width || sdrPlane->height != hdrPlane->height)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint64_t rowBytes = uint64_t(hdrPlane->width) * (bgra8 ? 4u : 8u);
    if (dst_stride_bytes < rowBytes ||
        (hdrPlane->height > 1u &&
         dst_stride_bytes > (std::numeric_limits<uint64_t>::max() - rowBytes) / (hdrPlane->height - 1u)) ||
        uint64_t(hdrPlane->height - 1u) * dst_stride_bytes + rowBytes > dst_size_bytes ||
        dst_size_bytes > std::numeric_limits<size_t>::max() ||
        overlaps(hdrPlane->data, hdrPlane->size_bytes, dst, dst_size_bytes) ||
        (sdrPlane && overlaps(sdrPlane->data, sdrPlane->size_bytes, dst, dst_size_bytes))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        hdr::DisplayPlanes planes;
        planes.hdr = static_cast<const float*>(hdrPlane->data);
        planes.hdrStride = static_cast<size_t>(hdrPlane->stride_bytes / sizeof(float));
        if (sdrPlane) {
            planes.sdr = static_cast<const float*>(sdrPlane->data);
            planes.sdrStride = static_cast<size_t>(sdrPlane->stride_bytes / sizeof(float));
        }
        planes.dst = static_cast<uint8_t*>(dst);
        planes.dstStride = static_cast<size_t>(dst_stride_bytes);
        planes.width = hdrPlane->width;
        planes.height = hdrPlane->height;
        switch (hdr::mapDisplay(planes, display_headroom, content_headroom, flags)) {
            case hdr::DisplayResult::Ok: return SONY2FUJI_STATUS_OK;
            case hdr::DisplayResult::NonFinite: return SONY2FUJI_STATUS_INVALID_ARGUMENT;
            case hdr::DisplayResult::Unrepresentable: return SONY2FUJI_STATUS_PROCESSING_ERROR;
        }
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_hdr_display_surface(
    const sony2fuji_hdr_buffer_v1* hdrPlane,
    const sony2fuji_hdr_buffer_v1* sdrPlane,
    float display_headroom,
    float content_headroom,
    uint32_t flags,
    const sony2fuji_gpu_surface_desc_v1* target_surface
) {
    const bool falseColor = (flags & SONY2FUJI_HDR_DISPLAY_FALSE_COLOR) != 0;
    const bool bgra8 = (flags & SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB) != 0;
    const bool contradictory = bgra8 &&
        ((flags & SONY2FUJI_HDR_DISPLAY_P3) != 0 || (!falseColor && (flags & SONY2FUJI_HDR_DISPLAY_SDR) == 0));
    if (!target_surface ||
        target_surface->version != SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION ||
        target_surface->struct_size < sizeof(*target_surface) ||
        target_surface->width == 0 ||
        target_surface->height == 0 ||
        !target_surface->native_handle ||
        (flags & ~uint32_t(hdr::kDisplayAllFlags)) != 0 ||
        contradictory ||
        (!sdrPlane && !falseColor) ||
        !std::isfinite(content_headroom) ||
        content_headroom < 1.0f) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji_status err = SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!validateHdrDisplayPlane(hdrPlane, err) || (sdrPlane && !validateHdrDisplayPlane(sdrPlane, err))) {
        return err;
    }
    if ((sdrPlane && (sdrPlane->width != hdrPlane->width || sdrPlane->height != hdrPlane->height)) ||
        target_surface->width != hdrPlane->width ||
        target_surface->height != hdrPlane->height) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (bgra8) {
        if (target_surface->pixel_format != SONY2FUJI_PIXEL_BGRA8 &&
            target_surface->pixel_format != SONY2FUJI_PIXEL_RGBA8) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
    } else {
        if (target_surface->pixel_format != SONY2FUJI_PIXEL_RGBA16) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
    }
    try {
        hdr::DisplayPlanes planes;
        planes.hdr = static_cast<const float*>(hdrPlane->data);
        planes.hdrStride = static_cast<size_t>(hdrPlane->stride_bytes / sizeof(float));
        if (sdrPlane) {
            planes.sdr = static_cast<const float*>(sdrPlane->data);
            planes.sdrStride = static_cast<size_t>(sdrPlane->stride_bytes / sizeof(float));
        }
        planes.dst = nullptr;
        planes.dstStride = 0;
        planes.width = hdrPlane->width;
        planes.height = hdrPlane->height;

        sony2fuji::GpuSurfaceDesc coreSurface;
        coreSurface.kind = static_cast<sony2fuji::GpuSurfaceKind>(target_surface->surface_kind);
        coreSurface.pixelFormat = target_surface->pixel_format;
        coreSurface.width = target_surface->width;
        coreSurface.height = target_surface->height;
        coreSurface.strideBytes = target_surface->stride_bytes;
        coreSurface.flags = target_surface->flags;
        coreSurface.nativeHandle = target_surface->native_handle;
        coreSurface.resourceOffset = target_surface->resource_offset;
        coreSurface.usageFlags = target_surface->usage_flags;
        coreSurface.adapterLuidLow = target_surface->adapter_luid_low;
        coreSurface.adapterLuidHigh = target_surface->adapter_luid_high;

        hdr::DisplayResult outResult = hdr::DisplayResult::Ok;
        hdr::HdrFacadeOutcome outcome;
        const bool ok = hdr::mapHdrDisplaySurfaceFacade(
            planes, display_headroom, content_headroom, flags,
            coreSurface, outResult, hdr::currentHdrGpuFacadeMode(), &outcome);
        if (!ok) {
            return outcome.supported ? SONY2FUJI_STATUS_PROCESSING_ERROR : SONY2FUJI_STATUS_UNSUPPORTED;
        }
        switch (outResult) {
            case hdr::DisplayResult::Ok: return SONY2FUJI_STATUS_OK;
            case hdr::DisplayResult::NonFinite: return SONY2FUJI_STATUS_INVALID_ARGUMENT;
            case hdr::DisplayResult::Unrepresentable: return SONY2FUJI_STATUS_PROCESSING_ERROR;
        }
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_hdr_probe(const char* f, sony2fuji_hdr_source_info_v1* i, sony2fuji_hdr_diagnostic_v1* d) { return probeFileEntry(f, i, d, hdr::probeFile); }
sony2fuji_status sony2fuji_hdr_probe_proraw(const char* f, sony2fuji_hdr_source_info_v1* i, sony2fuji_hdr_diagnostic_v1* d) { return probeFileEntry(f, i, d, hdr::probeProRAW); }
sony2fuji_status sony2fuji_hdr_probe_apple_proraw(const char* f, sony2fuji_hdr_source_info_v1* i, sony2fuji_hdr_diagnostic_v1* d) {
#if defined(__APPLE__)
    return probeFileEntry(f, i, d, hdr::probeAppleProRAW);
#else
    return boundary(d, [&] {
        header(i, SONY2FUJI_HDR_FIELD_RESULT);
        clearOutput(i);
        requirePath(f);
        fail(SONY2FUJI_HDR_REASON_UNSUPPORTED_SYSTEM, SONY2FUJI_HDR_FIELD_SOURCE,
             "Apple ProRAW probing requires an Apple runtime", SONY2FUJI_STATUS_UNSUPPORTED);
    });
#endif
}
sony2fuji_status sony2fuji_hdr_probe_camera_raw(const char* f, sony2fuji_hdr_source_info_v1* i, sony2fuji_hdr_diagnostic_v1* d) { return sony2fuji_hdr_probe_camera_raw_with_processing(f, SONY2FUJI_PROCESSING_LEGACY, i, d); }

sony2fuji_status sony2fuji_hdr_probe_look(const char* file, sony2fuji_hdr_look_info_v1* info, sony2fuji_hdr_diagnostic_v1* diagnostic) {
    return boundary(diagnostic, [&] {
        header(info, SONY2FUJI_HDR_FIELD_RESULT);
        clearOutput(info);
        const auto look = hdr::loadLookResource(file);
        info->grid_size = uint32_t(look->gridSize());
        const auto &low = look->domainMin(), &high = look->domainMax();
        info->domain_min[0] = low.r; info->domain_min[1] = low.g; info->domain_min[2] = low.b;
        info->domain_max[0] = high.r; info->domain_max[1] = high.g; info->domain_max[2] = high.b;
        std::copy_n(look->fingerprint().begin(), 64, info->sha256);
    });
}

sony2fuji_status sony2fuji_hdr_probe_camera_profile(const char* file, sony2fuji_hdr_camera_profile_info_v1* info, sony2fuji_hdr_diagnostic_v1* diagnostic) {
    return boundary(diagnostic, [&] {
        header(info, SONY2FUJI_HDR_FIELD_RESULT);
        clearOutput(info);
        const auto res = hdr::loadCameraProfileResource(file);
        std::copy_n(res.profile.cameraModel.data(), std::min(res.profile.cameraModel.size(), sizeof(info->camera_model) - 1), info->camera_model);
        std::copy_n(res.digest.c_str(), 65, info->sha256);
    });
}

sony2fuji_status sony2fuji_hdr_decode_with_session(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        prepareOutput(result);
        header(options, SONY2FUJI_HDR_FIELD_REQUEST);
        requirePath(file);
        SessionLease session;
        requireSession(sessionHandle, session, true);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        checkProcessingCancellation();
        hdr::validateDecodeSize(options->intent, options->long_edge, false);
        reportHdrProgress(0, 1000);
        publishDecoded(hdr::decodeFile(file, {options->intent, options->long_edge}), file, result);
        reportHdrProgress(1000, 1000);
        if (session) {
            hdrSessionSetCaptureSharpeningReport(session, nullptr);
        }
    });
}

sony2fuji_status sony2fuji_hdr_decode(
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return sony2fuji_hdr_decode_with_session(nullptr, file, options, result, diagnostic);
}

sony2fuji_status sony2fuji_hdr_probe_camera_raw_with_processing(
    const char* file,
    sony2fuji_processing_version processing,
    sony2fuji_hdr_source_info_v1* info,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(info, SONY2FUJI_HDR_FIELD_RESULT);
        clearOutput(info);
        requirePath(file);
        const auto probed = hdr::probeCameraRaw(file, static_cast<ProcessingVersion>(processing));
        info->container = SONY2FUJI_HDR_CONTAINER_CAMERA_RAW;
        info->color_description = SONY2FUJI_HDR_COLOR_SRGB;
        info->width = probed.width;
        info->height = probed.height;
        info->orientation = 1;
        if (info->struct_size >= sizeof(sony2fuji_hdr_camera_source_info_v1)) {
            uint32_t caps = 0;
            if (probed.supportsNoiseReduction) caps |= SONY2FUJI_HDR_CAMERA_SOURCE_BAYER;
            if (probed.supportsCaptureSharpening) caps |= SONY2FUJI_HDR_CAMERA_SOURCE_CAPTURE_SHARPENING;
            if (probed.supportsDualDemosaic) caps |= SONY2FUJI_HDR_CAMERA_SOURCE_DUAL_DEMOSAIC;
            std::memcpy(reinterpret_cast<unsigned char*>(info) + offsetof(sony2fuji_hdr_camera_source_info_v1, capabilities), &caps, sizeof(caps));
        }
    });
}

sony2fuji_status sony2fuji_hdr_decode_camera_raw(sony2fuji_session* s, const char* f, const sony2fuji_hdr_decode_options_v1* o,
    sony2fuji_hdr_image_pair_v1* r, sony2fuji_hdr_diagnostic_v1* d) { return decodeCameraRawEntry(s, f, o, nullptr, false, r, d); }
sony2fuji_status sony2fuji_hdr_decode_camera_raw_with_development(sony2fuji_session* s, const char* f, const sony2fuji_hdr_decode_options_v1* o,
    const sony2fuji_hdr_camera_development_v1* dev, sony2fuji_hdr_image_pair_v1* r, sony2fuji_hdr_diagnostic_v1* d) { return decodeCameraRawEntry(s, f, o, dev, false, r, d); }
sony2fuji_status sony2fuji_hdr_decode_camera_raw_with_ai(sony2fuji_session* s, const char* f, const sony2fuji_hdr_decode_options_v1* o,
    const sony2fuji_hdr_camera_development_v1* dev, sony2fuji_hdr_image_pair_v1* r, sony2fuji_hdr_diagnostic_v1* d) { return decodeCameraRawEntry(s, f, o, dev, true, r, d); }

sony2fuji_status sony2fuji_hdr_prepare_camera_raw_ai(
    sony2fuji_session* sessionHandle,
    const char* file,
    sony2fuji_ai_progress_callback progress,
    void* context,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        SessionLease session;
        requireCpuSession(sessionHandle, session, "Camera RAW HDR development is CPU only", true);
        requirePath(file);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        hdrSessionPrepareCameraAI(session, file, hdr::stampCameraRawFile(std::filesystem::u8path(file)).size, progress, context);
    });
}

sony2fuji_status sony2fuji_hdr_camera_ai_key(
    sony2fuji_session* sessionHandle,
    const char* file,
    char* key,
    uint32_t capacity,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (!key || capacity < 65) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_RESULT, "Truncated HDR camera AI key buffer");
        key[0] = '\0';
        requirePath(file);
        SessionLease session;
        requireSession(sessionHandle, session, true);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        hdr::stampCameraRawFile(std::filesystem::u8path(file));
        std::memcpy(key, hdrSessionCameraAIKey(session, file).c_str(), 65);
    });
}

sony2fuji_status sony2fuji_hdr_decode_proraw(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    const char* temporaryRoot,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        prepareOutput(result);
        header(options, SONY2FUJI_HDR_FIELD_REQUEST);
        requirePath(file);
        requirePath(temporaryRoot);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "ProRAW development is CPU only", true);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        publishDecoded(hdr::decodeProRAW(file, {options->intent, options->long_edge}, std::filesystem::u8path(temporaryRoot)), file, result);
        reportHdrProgress(1000, 1000);
        if (session) {
            hdrSessionSetCaptureSharpeningReport(session, nullptr);
            hdrSessionDidDecodeRaw(session);
            hdrSessionDidRenderCPU(session);
        }
    });
}

void sony2fuji_hdr_clear_session_cache(sony2fuji_session* sessionHandle) {
    SessionLease session;
    if (SessionLease::acquire(sessionHandle, session, false)) {
        hdrSessionClearRoiCache(session);
    }
}

void sony2fuji_hdr_release_pair(sony2fuji_hdr_image_pair_v1* image) {
    if (!image || image->version != 1 || image->struct_size < sizeof(*image)) return;
    const size_t size = image->struct_size;
    hdr::releasePairRecord(image->owner_token);
    std::memset(image, 0, size);
}

int32_t sony2fuji_hdr_get_last_memory_shortfall(
    uint64_t* out_needed_bytes,
    uint64_t* out_available_bytes
) {
    const auto& shortfall = lastMemoryShortfall();
    if (!shortfall.valid) {
        if (out_needed_bytes) *out_needed_bytes = 0;
        if (out_available_bytes) *out_available_bytes = 0;
        return 0;
    }
    if (out_needed_bytes) *out_needed_bytes = shortfall.neededBytes;
    if (out_available_bytes) *out_available_bytes = shortfall.availableBytes;
    return 1;
}

sony2fuji_status sony2fuji_hdr_format_memory_pair(
    uint64_t needed_bytes,
    uint64_t available_bytes,
    char* out_needed,
    uint32_t needed_capacity,
    char* out_available,
    uint32_t available_capacity
) {
    if (!out_needed || !out_available || needed_capacity == 0 || available_capacity == 0) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    out_needed[0] = '\0';
    out_available[0] = '\0';
    try {
        const auto formatted = hdr::formatMemoryPair(needed_bytes, available_bytes);
        if (formatted.first.size() + 1 > needed_capacity || formatted.second.size() + 1 > available_capacity) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        std::memcpy(out_needed, formatted.first.c_str(), formatted.first.size() + 1);
        std::memcpy(out_available, formatted.second.c_str(), formatted.second.size() + 1);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_hdr_decode_camera_raw_json(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    const char* edit_state_json,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return decodeCameraRawJsonEntry(sessionHandle, file, options, edit_state_json, true, result, diagnostic);
}

sony2fuji_status sony2fuji_hdr_decode_camera_raw_lazy_json(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    const char* edit_state_json,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return decodeCameraRawJsonEntry(sessionHandle, file, options, edit_state_json, false, result, diagnostic);
}

sony2fuji_status sony2fuji_hdr_ensure_sdr(
    const sony2fuji_hdr_image_pair_v1* pair,
    sony2fuji_hdr_buffer_v1* out_sdr,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(pair, SONY2FUJI_HDR_FIELD_SOURCE);
        header(out_sdr, SONY2FUJI_HDR_FIELD_RESULT);
        if (overlaps(pair, sizeof(*pair), out_sdr, sizeof(*out_sdr))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "SDR output aliases source");
        }
        clearOutput(out_sdr);
        if (pair->sdr.data) {
            if (!pair->owner_token) {
                const auto desc = toBufferDescriptor(pair->sdr, SONY2FUJI_HDR_FIELD_SDR_BUFFER);
                hdr::validateBufferDescriptor(desc, false);
            } else {
                (void)readPair(pair);
            }
            const uint32_t outSize = out_sdr->struct_size;
            *out_sdr = pair->sdr;
            out_sdr->struct_size = outSize;
            return;
        }
        if (!pair->owner_token) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_SDR_BUFFER, "Missing SDR buffer");
        }
        auto owned = readPair(pair);
        if (!owned->pixels.derivedSdr) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_SDR_BUFFER, "Missing SDR buffer");
        }
        std::lock_guard<std::mutex> lock(owned->sdrMutex);
        if (owned->materializedSdr.pixels.empty()) {
            hdr::admitMemory(owned->pixels.hdr.pixels.size() * sizeof(RGB));
            auto sdr = materializeCameraSdr(owned->pixels.hdr);
            const float headroom = hdr::measureContentHeadroom(sdr, 0.0f);
            owned->materializedSdr = std::move(sdr);
            owned->materializedSdrHeadroom = headroom;
        }
        const auto& sdr = owned->materializedSdr;
        out_sdr->data = const_cast<RGB*>(sdr.pixels.data());
        out_sdr->width = static_cast<uint32_t>(sdr.width);
        out_sdr->height = static_cast<uint32_t>(sdr.height);
        out_sdr->stride_bytes = uint64_t(sdr.width) * 12;
        out_sdr->size_bytes = sdr.pixels.size() * sizeof(RGB);
        out_sdr->pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
        out_sdr->color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
        out_sdr->headroom_kind = SONY2FUJI_HDR_HEADROOM_MEASURED;
        out_sdr->content_headroom = owned->materializedSdrHeadroom;
    });
}

sony2fuji_status sony2fuji_hdr_decode_camera_raw_committed(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_decode_options_v1* options,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "Camera RAW HDR development is CPU only");
        header(options, SONY2FUJI_HDR_FIELD_REQUEST);
        requirePath(file);
        hdr::validateDecodeSize(options->intent, options->long_edge, true);
        const auto state = resolveHdrEditStateForCommitted(session);
        std::string profilePath;
        const auto spec = buildCameraRawDevSpecFromState(
            session, state, options->intent == SONY2FUJI_INTENT_PREVIEW, options->long_edge, profilePath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        auto decoded = hdr::decodeCameraRaw(file, spec);
        hdr::ExportSourceMetadata meta{{}, file, {}, decoded.usedCameraProfile ? std::move(profilePath) : ""};
        const RAWCaptureSharpeningReport csReport = decoded.captureSharpeningReport;
        publishPair(std::move(decoded.pixels), 0.0f, 0.0f, decoded.sourceHeadroomKind, std::move(meta), result, &csReport);
        reportHdrProgress(1000, 1000);
        hdrSessionSetCaptureSharpeningReport(session, &csReport);
        hdrSessionDidDecodeRaw(session);
        hdrSessionDidRenderCPU(session);
    });
}
}
