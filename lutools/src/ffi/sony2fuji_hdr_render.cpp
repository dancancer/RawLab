#include "ffi/sony2fuji_hdr_internal.h"

namespace {
using namespace sony2fuji;
using namespace sony2fuji::hdr_ffi;

HDRRoiSpec toCoreRoiSpec(const sony2fuji_hdr_roi_v1* roi) {
    header(roi, SONY2FUJI_HDR_FIELD_REQUEST);
    if ((roi->full_source_width == 0 && roi->full_source_height == 0 && (roi->source_x0 != 0 || roi->source_y0 != 0)) ||
        ((roi->full_source_width == 0) != (roi->full_source_height == 0))) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR ROI source sub-rect metadata");
    }
    return {
        roi->norm_x0, roi->norm_y0, roi->norm_x1, roi->norm_y1,
        roi->max_output_long_edge, roi->base_content_headroom,
        roi->source_x0, roi->source_y0, roi->full_source_width, roi->full_source_height
    };
}

void writeRoiResult(const hdr::RoiRenderOutput& output, sony2fuji_hdr_roi_result_v1* out_roi) {
    if (!out_roi) return;
    out_roi->native_x0 = static_cast<uint32_t>(output.bounds.plan.ox0);
    out_roi->native_y0 = static_cast<uint32_t>(output.bounds.plan.oy0);
    out_roi->native_x1 = static_cast<uint32_t>(output.bounds.plan.ox1);
    out_roi->native_y1 = static_cast<uint32_t>(output.bounds.plan.oy1);
    out_roi->full_native_width = static_cast<uint32_t>(output.bounds.plan.fullNativeWidth);
    out_roi->full_native_height = static_cast<uint32_t>(output.bounds.plan.fullNativeHeight);
    out_roi->is_proxy = output.isProxy ? 1u : 0u;
}

void writeRoiSourceBounds(const HDRRoiSourceBounds& bounds, sony2fuji_hdr_roi_source_bounds_v1* out_bounds) noexcept {
    out_bounds->source_x0 = static_cast<uint32_t>(bounds.sourceRect.x0);
    out_bounds->source_y0 = static_cast<uint32_t>(bounds.sourceRect.y0);
    out_bounds->source_x1 = static_cast<uint32_t>(bounds.sourceRect.x1);
    out_bounds->source_y1 = static_cast<uint32_t>(bounds.sourceRect.y1);
    out_bounds->native_x0 = static_cast<uint32_t>(bounds.plan.ox0);
    out_bounds->native_y0 = static_cast<uint32_t>(bounds.plan.oy0);
    out_bounds->native_x1 = static_cast<uint32_t>(bounds.plan.ox1);
    out_bounds->native_y1 = static_cast<uint32_t>(bounds.plan.oy1);
    out_bounds->full_native_width = static_cast<uint32_t>(bounds.plan.fullNativeWidth);
    out_bounds->full_native_height = static_cast<uint32_t>(bounds.plan.fullNativeHeight);
    out_bounds->output_width = static_cast<uint32_t>(bounds.plan.outputWidth);
    out_bounds->output_height = static_cast<uint32_t>(bounds.plan.outputHeight);
}

void prepareRoiMetadataOut(
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_render_options_v1* execOptions,
    const sony2fuji_hdr_roi_v1* roi,
    const sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* outRoi
) {
    if (!outRoi) return;
    header(outRoi, SONY2FUJI_HDR_FIELD_RESULT);
    if ((source && sourceAliases(source, outRoi, sizeof(*outRoi))) ||
        (request && requestAliases(request, outRoi, sizeof(*outRoi))) ||
        (execOptions && overlaps(execOptions, sizeof(*execOptions), outRoi, sizeof(*outRoi))) ||
        overlaps(roi, sizeof(*roi), outRoi, sizeof(*outRoi)) ||
        overlaps(result, sizeof(*result), outRoi, sizeof(*outRoi))) {
        fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR ROI metadata aliases buffer");
    }
    clearOutput(outRoi);
}
}

extern "C" {
sony2fuji_status sony2fuji_hdr_estimate_auto_exposure(
    const sony2fuji_hdr_image_pair_v1* source,
    float temperature,
    float tint,
    float* exposure,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(source, SONY2FUJI_HDR_FIELD_SOURCE);
        if (!exposure || source->hdr.width > 2048 || source->hdr.height > 2048 ||
            overlaps(exposure, sizeof(*exposure), source, sizeof(*source)) ||
            overlaps(exposure, sizeof(*exposure), source->hdr.data, source->hdr.size_bytes) ||
            overlaps(exposure, sizeof(*exposure), source->sdr.data, source->sdr.size_bytes)) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR metering input or output");
        }
        HDRRenderOptions opts;
        opts.temperature = temperature;
        opts.tint = tint;
        validateHDRRenderOptions(opts);
        if (!source->owner_token) hdr::admitMemory(uint64_t(source->hdr.width) * source->hdr.height * 2 * sizeof(RGB));
        *exposure = hdr::estimateAutoExposureEV(readPair(source)->pixels.hdr, temperature, tint);
    });
}

sony2fuji_status sony2fuji_hdr_geometry_size(
    uint32_t nativeWidth,
    uint32_t nativeHeight,
    const sony2fuji_hdr_request_v1* request,
    uint32_t* width,
    uint32_t* height,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        validateRequestVersion(request);
        if (!width || !height || width == height || !nativeWidth || !nativeHeight ||
            uint64_t(nativeWidth) * nativeHeight > kMaxSourcePixels || request->flip_horizontal > 1 || request->flip_vertical > 1) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR geometry dimensions");
        }
        const GeometryOptions geo{request->crop_x, request->crop_y, request->crop_width, request->crop_height,
            request->quarter_turns, request->flip_horizontal != 0, request->flip_vertical != 0,
            request->straighten_degrees, request->perspective_horizontal, request->perspective_vertical};
        std::tie(*width, *height) = hdr::computeGeometryOutputSize(nativeWidth, nativeHeight, geo);
    });
}

sony2fuji_status sony2fuji_hdr_render(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_request_v1* request,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (sourceAliases(source, result, sizeof(*result)) || requestAliases(request, result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        validateRequestVersion(request);
        auto input = readPair(source);
        std::string lookPath;
        const auto options = parseRenderOptions(request, session, &lookPath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        const hdr::ScopedHdrGpuModeFacade gpuScope(hdrSessionGpuMode(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        auto rendered = hdr::renderPair(input->pixels, source->owner_token != 0, options);
        auto meta = input->meta;
        meta.lookPath = std::move(lookPath);
        const float hdrH = rendered.editedHeadroom, sdrH = rendered.editedSdrHeadroom;
        const RAWCaptureSharpeningReport* csReport = input->hasCaptureSharpeningReport ? &input->captureSharpeningReport : nullptr;
        publishPair(std::move(rendered), hdrH, sdrH, input->sourceHeadroomKind, std::move(meta), result, csReport);
        reportHdrProgress(1000, 1000);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_create_hsl_probe(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_request_v1* request,
    uint64_t sourceRevision,
    uint64_t requestRevision,
    sony2fuji_hsl_probe** outProbe,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (!outProbe || sourceAliases(source, outProbe, sizeof(*outProbe)) || requestAliases(request, outProbe, sizeof(*outProbe))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_RESULT, "Invalid HDR probe output");
        }
        *outProbe = nullptr;
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        const auto options = parseRenderOptions(request, session);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto probe = hdr::createHslProbeImage(readPair(source)->pixels, source->owner_token != 0, options);
        *outProbe = makeHDRHslProbe(std::move(probe), sourceRevision, requestRevision, options.intent == HDRQuality::Preview);
    });
}

sony2fuji_status sony2fuji_hdr_roi_source_bounds(
    uint32_t native_width,
    uint32_t native_height,
    const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_roi_source_bounds_v1* out_bounds,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(out_bounds, SONY2FUJI_HDR_FIELD_RESULT);
        if (requestAliases(request, out_bounds, sizeof(*out_bounds)) ||
            overlaps(roi, sizeof(*roi), out_bounds, sizeof(*out_bounds))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR ROI bounds alias input");
        }
        clearOutput(out_bounds);
        validateRequestVersion(request);
        if (request->flip_horizontal > 1 || request->flip_vertical > 1) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR flip");
        }
        const auto roiSpec = toCoreRoiSpec(roi);
        HDRRenderOptions options;
        options.processingVersion = request->hdr_processing_version;
        options.geometry = {request->crop_x, request->crop_y, request->crop_width, request->crop_height,
            request->quarter_turns, request->flip_horizontal != 0, request->flip_vertical != 0,
            request->straighten_degrees, request->perspective_horizontal, request->perspective_vertical};
        options.intent = static_cast<HDRQuality>(request->intent);
        options.longEdge = request->long_edge;
        if (options.processingVersion >= SONY2FUJI_HDR_PROCESSING_DETAIL_VERSION) {
            const auto e = readExt<sony2fuji_hdr_request_v6>(request);
            options.detail = {e.sharpening, e.clarity, e.dehaze, e.denoise};
        }
        writeRoiSourceBounds(computeHDRRoiSourceBounds(native_width, native_height, options, roiSpec), out_bounds);
    });
}

sony2fuji_status sony2fuji_hdr_render_roi(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (sourceAliases(source, result, sizeof(*result)) || requestAliases(request, result, sizeof(*result)) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(source, request, nullptr, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        validateRequestVersion(request);
        const auto roiSpec = toCoreRoiSpec(roi);
        auto input = readPair(source);
        std::string lookPath;
        const auto options = parseRenderOptions(request, session, &lookPath);
        const ProcessingCancellationScope cancellation(
            options.hasPhotoEffects() || options.hasDetail() || options.look ? hdrSessionCancellation(session) : ProcessingCancellation{});
        auto output = hdr::renderPairROI(input->pixels, lookPath, input->meta, input->sourceHeadroomKind, options, roiSpec);
        writeRoiResult(output, out_roi);
        const RAWCaptureSharpeningReport* csReport = input->hasCaptureSharpeningReport ? &input->captureSharpeningReport : nullptr;
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result, csReport);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_render_camera_raw_roi(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_camera_development_v1* development,
    uint32_t use_ai,
    const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (requestAliases(request, result, sizeof(*result)) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result)) ||
            overlaps(development, sizeof(*development), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(nullptr, request, nullptr, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        requirePath(file);
        if (use_ai > 1) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_CAMERA_DEVELOPMENT, "Invalid AI flag");
        validateRequestVersion(request);
        const auto roiSpec = toCoreRoiSpec(roi);
        if (roiSpec.fullSourceWidth != 0 || roiSpec.fullSourceHeight != 0) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Camera RAW ROI cannot use pre-cropped source metadata");
        }
        std::string lookPath;
        const auto options = parseRenderOptions(request, session, &lookPath);
        sony2fuji_hdr_camera_development_v2 profiled{};
        const auto devSpec = buildCameraRawDevSpec(session, development, false, 0, use_ai != 0, profiled);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto* cache = hdrSessionRoiCache(session);
        auto output = hdr::renderCameraRawROI(*cache, file, devSpec, lookPath, options, roiSpec);
        writeRoiResult(output, out_roi);
        const RAWCaptureSharpeningReport* csReport = output.hasCaptureSharpeningReport ? &output.captureSharpeningReport : nullptr;
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result, csReport);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_render_file_roi(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (requestAliases(request, result, sizeof(*result)) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(nullptr, request, nullptr, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        requirePath(file);
        validateRequestVersion(request);
        const auto roiSpec = toCoreRoiSpec(roi);
        if (roiSpec.fullSourceWidth != 0 || roiSpec.fullSourceHeight != 0) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "HDR file ROI cannot use pre-cropped source metadata");
        }
        std::string lookPath;
        const auto options = parseRenderOptions(request, session, &lookPath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto* cache = hdrSessionRoiCache(session);
        auto output = hdr::renderFileROI(*cache, file, lookPath, options, roiSpec);
        writeRoiResult(output, out_roi);
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result);
        hdrSessionSetCaptureSharpeningReport(session, nullptr);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_geometry_size_json(
    uint32_t native_width,
    uint32_t native_height,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    uint32_t* width,
    uint32_t* height,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (!width || !height || width == height || !native_width || !native_height ||
            uint64_t(native_width) * native_height > kMaxSourcePixels ||
            (exec_options && (overlaps(exec_options, sizeof(*exec_options), width, sizeof(*width)) ||
                              overlaps(exec_options, sizeof(*exec_options), height, sizeof(*height))))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR geometry dimensions");
        }
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, nullptr, false, nullptr);
        std::tie(*width, *height) = hdr::computeGeometryOutputSize(native_width, native_height, options.geometry);
    });
}

sony2fuji_status sony2fuji_hdr_roi_source_bounds_json(
    uint32_t full_source_width,
    uint32_t full_source_height,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_roi_source_bounds_v1* out_bounds,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(out_bounds, SONY2FUJI_HDR_FIELD_RESULT);
        if ((exec_options && overlaps(exec_options, sizeof(*exec_options), out_bounds, sizeof(*out_bounds))) ||
            overlaps(roi, sizeof(*roi), out_bounds, sizeof(*out_bounds))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR ROI bounds alias input");
        }
        clearOutput(out_bounds);
        const auto roiSpec = toCoreRoiSpec(roi);
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, nullptr, false, nullptr);
        writeRoiSourceBounds(computeHDRRoiSourceBounds(full_source_width, full_source_height, options, roiSpec), out_bounds);
    });
}

sony2fuji_status sony2fuji_hdr_render_json(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (sourceAliases(source, result, sizeof(*result)) ||
            (exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result)))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareOutput(result);
        SessionLease session;
        requireSession(sessionHandle, session);
        auto input = readPair(source);
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, &session, true, &lookPath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        const hdr::ScopedHdrGpuModeFacade gpuScope(hdrSessionGpuMode(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        auto rendered = hdr::renderPair(input->pixels, source->owner_token != 0, options);
        auto meta = input->meta;
        meta.lookPath = std::move(lookPath);
        const float hdrH = rendered.editedHeadroom, sdrH = rendered.editedSdrHeadroom;
        const RAWCaptureSharpeningReport* csReport = input->hasCaptureSharpeningReport ? &input->captureSharpeningReport : nullptr;
        publishPair(std::move(rendered), hdrH, sdrH, input->sourceHeadroomKind, std::move(meta), result, csReport);
        reportHdrProgress(1000, 1000);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderBackend(session, mapHdrGpuBackend(hdr::lastHdrFacadeRenderBackend()));
    });
}

sony2fuji_status sony2fuji_hdr_render_roi_json(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (sourceAliases(source, result, sizeof(*result)) ||
            (exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result))) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(source, nullptr, exec_options, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        const auto roiSpec = toCoreRoiSpec(roi);
        auto input = readPair(source);
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, &session, true, &lookPath);
        const ProcessingCancellationScope cancellation(
            options.hasPhotoEffects() || options.hasDetail() || options.look ? hdrSessionCancellation(session) : ProcessingCancellation{});
        auto output = hdr::renderPairROI(input->pixels, lookPath, input->meta, input->sourceHeadroomKind, options, roiSpec);
        writeRoiResult(output, out_roi);
        const RAWCaptureSharpeningReport* csReport = input->hasCaptureSharpeningReport ? &input->captureSharpeningReport : nullptr;
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result, csReport);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_render_camera_raw_roi_json(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if ((exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result))) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(nullptr, nullptr, exec_options, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        requirePath(file);
        const auto roiSpec = toCoreRoiSpec(roi);
        if (roiSpec.fullSourceWidth != 0 || roiSpec.fullSourceHeight != 0) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Camera RAW ROI cannot use pre-cropped source metadata");
        }
        std::string lookPath;
        CanonicalEditState state;
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, &session, true, &lookPath, &state);
        std::string profilePath;
        const auto devSpec = buildCameraRawDevSpecFromState(session, state, false, 0, profilePath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto* cache = hdrSessionRoiCache(session);
        auto output = hdr::renderCameraRawROI(*cache, file, devSpec, lookPath, options, roiSpec);
        writeRoiResult(output, out_roi);
        const RAWCaptureSharpeningReport* csReport = output.hasCaptureSharpeningReport ? &output.captureSharpeningReport : nullptr;
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result, csReport);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_render_file_roi_json(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if ((exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result))) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(nullptr, nullptr, exec_options, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        requirePath(file);
        const auto roiSpec = toCoreRoiSpec(roi);
        if (roiSpec.fullSourceWidth != 0 || roiSpec.fullSourceHeight != 0) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "HDR file ROI cannot use pre-cropped source metadata");
        }
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, &session, true, &lookPath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto* cache = hdrSessionRoiCache(session);
        auto output = hdr::renderFileROI(*cache, file, lookPath, options, roiSpec);
        writeRoiResult(output, out_roi);
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result);
        hdrSessionSetCaptureSharpeningReport(session, nullptr);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_create_hsl_probe_json(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    uint64_t sourceRevision,
    uint64_t requestRevision,
    sony2fuji_hsl_probe** outProbe,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (!outProbe || sourceAliases(source, outProbe, sizeof(*outProbe)) ||
            (exec_options && overlaps(exec_options, sizeof(*exec_options), outProbe, sizeof(*outProbe)))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_RESULT, "Invalid HDR probe output");
        }
        *outProbe = nullptr;
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, &session, true, nullptr);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto probe = hdr::createHslProbeImage(readPair(source)->pixels, source->owner_token != 0, options);
        *outProbe = makeHDRHslProbe(std::move(probe), sourceRevision, requestRevision, options.intent == HDRQuality::Preview);
    });
}

sony2fuji_status sony2fuji_hdr_render_committed(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (sourceAliases(source, result, sizeof(*result)) ||
            (exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result)))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareOutput(result);
        SessionLease session;
        requireSession(sessionHandle, session);
        const auto state = resolveHdrEditStateForCommitted(session);
        auto input = readPair(source);
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromState(exec_options, state, &session, true, &lookPath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        const hdr::ScopedHdrGpuModeFacade gpuScope(hdrSessionGpuMode(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        auto rendered = hdr::renderPair(input->pixels, source->owner_token != 0, options);
        auto meta = input->meta;
        meta.lookPath = std::move(lookPath);
        const float hdrH = rendered.editedHeadroom, sdrH = rendered.editedSdrHeadroom;
        const RAWCaptureSharpeningReport* csReport = input->hasCaptureSharpeningReport ? &input->captureSharpeningReport : nullptr;
        publishPair(std::move(rendered), hdrH, sdrH, input->sourceHeadroomKind, std::move(meta), result, csReport);
        reportHdrProgress(1000, 1000);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderBackend(session, mapHdrGpuBackend(hdr::lastHdrFacadeRenderBackend()));
    });
}

sony2fuji_status sony2fuji_hdr_render_roi_committed(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (sourceAliases(source, result, sizeof(*result)) ||
            (exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result))) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(source, nullptr, exec_options, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        const auto state = resolveHdrEditStateForCommitted(session);
        const auto roiSpec = toCoreRoiSpec(roi);
        auto input = readPair(source);
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromState(exec_options, state, &session, true, &lookPath);
        const ProcessingCancellationScope cancellation(
            options.hasPhotoEffects() || options.hasDetail() || options.look ? hdrSessionCancellation(session) : ProcessingCancellation{});
        auto output = hdr::renderPairROI(input->pixels, lookPath, input->meta, input->sourceHeadroomKind, options, roiSpec);
        writeRoiResult(output, out_roi);
        const RAWCaptureSharpeningReport* csReport = input->hasCaptureSharpeningReport ? &input->captureSharpeningReport : nullptr;
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result, csReport);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_render_camera_raw_roi_committed(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if ((exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result))) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(nullptr, nullptr, exec_options, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        requirePath(file);
        const auto roiSpec = toCoreRoiSpec(roi);
        if (roiSpec.fullSourceWidth != 0 || roiSpec.fullSourceHeight != 0) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Camera RAW ROI cannot use pre-cropped source metadata");
        }
        const auto state = resolveHdrEditStateForCommitted(session);
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromState(exec_options, state, &session, true, &lookPath);
        std::string profilePath;
        const auto devSpec = buildCameraRawDevSpecFromState(session, state, false, 0, profilePath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto* cache = hdrSessionRoiCache(session);
        auto output = hdr::renderCameraRawROI(*cache, file, devSpec, lookPath, options, roiSpec);
        writeRoiResult(output, out_roi);
        const RAWCaptureSharpeningReport* csReport = output.hasCaptureSharpeningReport ? &output.captureSharpeningReport : nullptr;
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result, csReport);
        hdrSessionSetCaptureSharpeningReport(session, csReport);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_render_file_roi_committed(
    sony2fuji_session* sessionHandle,
    const char* file,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if ((exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result))) ||
            overlaps(roi, sizeof(*roi), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR result aliases input");
        }
        prepareRoiMetadataOut(nullptr, nullptr, exec_options, roi, result, out_roi);
        prepareOutput(result);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        requirePath(file);
        const auto roiSpec = toCoreRoiSpec(roi);
        if (roiSpec.fullSourceWidth != 0 || roiSpec.fullSourceHeight != 0) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "HDR file ROI cannot use pre-cropped source metadata");
        }
        const auto state = resolveHdrEditStateForCommitted(session);
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromState(exec_options, state, &session, true, &lookPath);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto* cache = hdrSessionRoiCache(session);
        auto output = hdr::renderFileROI(*cache, file, lookPath, options, roiSpec);
        writeRoiResult(output, out_roi);
        publishPair(std::move(output.pixels), output.hdrHeadroom, output.sdrHeadroom, output.sourceHeadroomKind, std::move(output.meta), result);
        hdrSessionSetCaptureSharpeningReport(session, nullptr);
        hdrSessionDidRenderCPU(session);
    });
}

sony2fuji_status sony2fuji_hdr_geometry_size_committed(
    const sony2fuji_session* sessionHandle,
    uint32_t native_width,
    uint32_t native_height,
    const sony2fuji_hdr_render_options_v1* exec_options,
    uint32_t* width,
    uint32_t* height,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (!width || !height || width == height || !native_width || !native_height ||
            uint64_t(native_width) * native_height > kMaxSourcePixels ||
            (exec_options && (overlaps(exec_options, sizeof(*exec_options), width, sizeof(*width)) ||
                              overlaps(exec_options, sizeof(*exec_options), height, sizeof(*height))))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_REQUEST, "Invalid HDR geometry dimensions");
        }
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        const auto state = resolveHdrEditStateForCommitted(session);
        const auto options = buildHdrRenderOptionsFromState(exec_options, state, &session, false, nullptr);
        std::tie(*width, *height) = hdr::computeGeometryOutputSize(native_width, native_height, options.geometry);
    });
}

sony2fuji_status sony2fuji_hdr_roi_source_bounds_committed(
    const sony2fuji_session* sessionHandle,
    uint32_t full_source_width,
    uint32_t full_source_height,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_roi_source_bounds_v1* out_bounds,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(out_bounds, SONY2FUJI_HDR_FIELD_RESULT);
        if ((exec_options && overlaps(exec_options, sizeof(*exec_options), out_bounds, sizeof(*out_bounds))) ||
            overlaps(roi, sizeof(*roi), out_bounds, sizeof(*out_bounds))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "HDR ROI bounds alias input");
        }
        clearOutput(out_bounds);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        const auto roiSpec = toCoreRoiSpec(roi);
        const auto state = resolveHdrEditStateForCommitted(session);
        const auto options = buildHdrRenderOptionsFromState(exec_options, state, &session, false, nullptr);
        writeRoiSourceBounds(computeHDRRoiSourceBounds(full_source_width, full_source_height, options, roiSpec), out_bounds);
    });
}

sony2fuji_status sony2fuji_hdr_create_hsl_probe_committed(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    uint64_t sourceRevision,
    uint64_t requestRevision,
    sony2fuji_hsl_probe** outProbe,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        if (!outProbe || sourceAliases(source, outProbe, sizeof(*outProbe)) ||
            (exec_options && overlaps(exec_options, sizeof(*exec_options), outProbe, sizeof(*outProbe)))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_RESULT, "Invalid HDR probe output");
        }
        *outProbe = nullptr;
        SessionLease session;
        requireCpuSession(sessionHandle, session, "HDR computation is CPU only");
        const auto state = resolveHdrEditStateForCommitted(session);
        const auto options = buildHdrRenderOptionsFromState(exec_options, state, &session, true, nullptr);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        checkProcessingCancellation();
        auto probe = hdr::createHslProbeImage(readPair(source)->pixels, source->owner_token != 0, options);
        *outProbe = makeHDRHslProbe(std::move(probe), sourceRevision, requestRevision, options.intent == HDRQuality::Preview);
    });
}
}
