#include "ffi/sony2fuji_hdr_internal.h"

namespace {
using namespace sony2fuji;
using namespace sony2fuji::hdr_ffi;

HDRExportConfig toCoreExportConfig(const sony2fuji_hdr_export_config_v1& c) {
    constexpr uint32_t kAllowedPolicy =
        SONY2FUJI_HDR_METADATA_ISO_XMP | SONY2FUJI_HDR_METADATA_ISO |
        SONY2FUJI_HDR_METADATA_INCLUDE_LOCATION | SONY2FUJI_HDR_METADATA_INCLUDE_SERIAL_NUMBERS;
    if ((c.metadata_policy & ~kAllowedPolicy) != 0) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_EXPORT, "Unsupported HDR metadata policy");
    }
    HDRExportConfig r{c.jpeg_quality, c.base_color, c.metadata_policy, c.metadata_source_path, {}};
    std::copy_n(c.source_sha256, 32, r.sourceSha256);
    return r;
}

void beginStreamExport(
    const sony2fuji_hdr_export_config_v1* config,
    sony2fuji_hdr_stream_result_v1* result,
    const sony2fuji_hdr_request_v1* request,
    bool extraAlias,
    const char* file,
    const char* temporaryRoot,
    const char* aliasMsg
) {
    header(config, SONY2FUJI_HDR_FIELD_EXPORT);
    header(result, SONY2FUJI_HDR_FIELD_RESULT);
    if (extraAlias || overlaps(config, sizeof(*config), result, sizeof(*result)) || requestAliases(request, result, sizeof(*result))) {
        fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, aliasMsg);
    }
    clearOutput(result);
    requirePath(file);
    requirePath(temporaryRoot);
}

void finishStreamExport(
    sony2fuji_hdr_stream_result_v1* res,
    const HDRStreamResult& enc,
    uint32_t nativeW,
    uint32_t nativeH,
    uint64_t rev,
    const SessionLease& session
) {
    res->width = enc.width;
    res->height = enc.height;
    res->native_width = nativeW;
    res->native_height = nativeH;
    res->output_native_width = enc.outputNativeWidth;
    res->output_native_height = enc.outputNativeHeight;
    res->decode_revision = rev;
    res->source_headroom = enc.sourceHeadroom;
    res->edited_headroom = enc.editedHeadroom;
    hdrSessionDidRenderCPU(session);
}

hdr::StreamSourceSpec toStreamSpec(const sony2fuji_hdr_stream_source_v1* s) {
    auto checkCb = [](sony2fuji_status st, bool fin) {
        if (st == SONY2FUJI_STATUS_OK) return;
        if (st == SONY2FUJI_STATUS_CANCELLED) throw ProcessingCancelled();
        fail(st == SONY2FUJI_STATUS_OUT_OF_MEMORY ? SONY2FUJI_HDR_REASON_OUT_OF_MEMORY
             : (fin ? SONY2FUJI_HDR_REASON_SOURCE_CHANGED : SONY2FUJI_HDR_REASON_INVALID_BUFFER),
             SONY2FUJI_HDR_FIELD_SOURCE, "Stream source callback failed", st);
    };
    hdr::StreamSourceSpec spec{s->native_width, s->native_height, s->orientation_applied, s->source_intent,
                               s->decode_revision, s->decoder_identifier, {}, {}};
    std::copy_n(s->source_sha256, 32, spec.sourceSha256.begin());
    spec.rows.width = s->native_width;
    spec.rows.height = s->native_height;
    if (s->read_rows) {
        spec.rows.read = [s, checkCb](bool isHdr, uint32_t r, uint32_t c, RGB* px) {
            static_assert(sizeof(RGB) == 3 * sizeof(float));
            checkCb(s->read_rows(s->context, isHdr ? 1 : 0, r, c, reinterpret_cast<float*>(px)), false);
        };
    }
    if (s->finish_decode) spec.rows.finish = [s, checkCb] { checkCb(s->finish_decode(s->context), true); };
    return spec;
}

struct StreamCancellation {
    ProcessingCancellation session;
    const sony2fuji_hdr_stream_source_v1* source;
    ProcessingCancellationScope scope;
    StreamCancellation(const SessionLease& lease, const sony2fuji_hdr_stream_source_v1* s)
        : session(hdrSessionCancellation(lease)), source(s), scope({[](void* opaque) {
              const auto& st = *static_cast<StreamCancellation*>(opaque);
              return st.session.cancelled() || (st.source && st.source->is_cancelled && st.source->is_cancelled(st.source->context)) ? 1 : 0;
          }, this}) {}
};

HDRSdrExportConfig parseSdrExportConfig(const sony2fuji_hdr_sdr_export_config_v1* config) {
    if (!config) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_EXPORT, "Missing HDR structure");
    }
    uint32_t metadataPolicy = 0;
    header(config, SONY2FUJI_HDR_FIELD_EXPORT);
    if (config->struct_size >= sizeof(sony2fuji_hdr_sdr_export_config_v2)) {
        sony2fuji_hdr_sdr_export_config_v2 v2{};
        std::memcpy(&v2, config, sizeof(v2));
        constexpr uint32_t kPrivacyMask =
            SONY2FUJI_HDR_METADATA_INCLUDE_LOCATION | SONY2FUJI_HDR_METADATA_INCLUDE_SERIAL_NUMBERS;
        if ((v2.metadata_policy & ~kPrivacyMask) != 0) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_EXPORT, "Unsupported SDR metadata policy");
        }
        metadataPolicy = v2.metadata_policy;
    }
    HDRSdrExportConfig coreCfg{config->output_format, config->quality, config->metadata_source_path, {}, metadataPolicy};
    std::copy_n(config->source_sha256, 32, coreCfg.sourceSha256);
    return coreCfg;
}

#if defined(__APPLE__)
void runTiledExport(
    const SessionLease& session,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_stream_source_v1* stream,
    const char* sourceFile,
    const HDRRenderOptions& options,
    const std::string& lookPath,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t format,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result
) {
    if (format != SONY2FUJI_HDR_TILED_HEIF && format != SONY2FUJI_HDR_TILED_SDR_DNG) {
        fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_EXPORT, "Invalid tiled export configuration");
    }
    StreamCancellation cancellation(session, stream);
    checkProcessingCancellation();
    const HdrProgressScope progress(hdrSessionProgress(session));
    reportHdrProgress(0, 1000);
    std::shared_ptr<hdr::OwnedPairRecord> ownedCamera;
    hdr::StreamSourceSpec streamSpec;
    hdr::TiledSourceInput input{};
    if (source) {
        header(source, SONY2FUJI_HDR_FIELD_SOURCE);
        if (!source->owner_token || config->metadata_source_path) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_SOURCE, "Tiled RAW export requires an owned camera source without copied metadata");
        }
        ownedCamera = readPair(source);
        input.ownedCameraPixels = &ownedCamera->pixels;
        input.ownedCameraMeta = &ownedCamera->meta;
    } else if (stream) {
        streamSpec = toStreamSpec(stream);
        input.stream = &streamSpec;
    }
    const auto exported = hdr::exportTiledStream(input, sourceFile, options, lookPath, toCoreExportConfig(*config),
                                                 format == SONY2FUJI_HDR_TILED_HEIF, temporaryRoot, file);
    reportHdrProgress(1000, 1000);
    finishStreamExport(result, exported.stream, exported.sourceWidth, exported.sourceHeight, exported.decodeRevision, session);
}
#endif

template <class ExportFn>
sony2fuji_status renderExportHeadroomJsonEntry(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    float* out_edited_headroom,
    sony2fuji_hdr_diagnostic_v1* diagnostic,
    ExportFn exportFn
) {
    return boundary(diagnostic, [&] {
        header(config, SONY2FUJI_HDR_FIELD_EXPORT);
        requirePath(file);
        if (out_edited_headroom && sourceAliases(source, out_edited_headroom, sizeof(*out_edited_headroom))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_RESULT, "Invalid HDR headroom output");
        }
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
        auto meta = input->meta;
        meta.lookPath = std::move(lookPath);
        float editedHeadroom = 0.0f;
        exportFn(input->pixels, meta, options, toCoreExportConfig(*config), file,
                 out_edited_headroom ? &editedHeadroom : nullptr);
        if (out_edited_headroom) {
            *out_edited_headroom = editedHeadroom;
        }
        reportHdrProgress(1000, 1000);
        hdrSessionDidRenderBackend(session, mapHdrGpuBackend(hdr::lastHdrFacadeRenderBackend()));
    });
}

template <class ExportFn>
void runFileStreamExportJson(
    sony2fuji_session* sessionHandle,
    const char* sourceFile,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keepHDR,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    const char* aliasMsg,
    const char* cpuMsg,
    const char* keepHdrMsg,
    ExportFn exportFn
) {
    header(config, SONY2FUJI_HDR_FIELD_EXPORT);
    header(result, SONY2FUJI_HDR_FIELD_RESULT);
    if (overlaps(config, sizeof(*config), result, sizeof(*result)) ||
        (exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result)))) {
        fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, aliasMsg);
    }
    clearOutput(result);
    requirePath(file);
    requirePath(temporaryRoot);
    requirePath(sourceFile);
    requirePath(config->metadata_source_path);
    SessionLease session;
    requireCpuSession(sessionHandle, session, cpuMsg);
    std::string lookPath;
    const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, &session, true, &lookPath);
    if (keepHDR > 1) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_EXPORT, keepHdrMsg);
    const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
    const HdrProgressScope progress(hdrSessionProgress(session));
    reportHdrProgress(0, 1000);
    const auto exported = exportFn(sourceFile, options, lookPath, toCoreExportConfig(*config),
                                   keepHDR != 0, temporaryRoot, file);
    reportHdrProgress(1000, 1000);
    finishStreamExport(result, exported.first, exported.second.nativeWidth, exported.second.nativeHeight,
                       exported.second.revision, session);
}
} // namespace

extern "C" {
sony2fuji_status sony2fuji_hdr_export_proraw(
    sony2fuji_session* sessionHandle,
    const char* sourceFile,
    const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keepHDR,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        beginStreamExport(config, result, request, false, file, temporaryRoot, "ProRAW result aliases input");
        requirePath(sourceFile);
        requirePath(config->metadata_source_path);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "ProRAW development is CPU only");
        std::string lookPath;
        const auto options = parseRenderOptions(request, session, &lookPath);
        if (keepHDR > 1) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_EXPORT, "Invalid ProRAW export configuration");
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        reportHdrProgress(0, 1000);
        const auto exported = hdr::exportProRAWStream(sourceFile, options, lookPath, toCoreExportConfig(*config),
                                                      keepHDR != 0, temporaryRoot, file);
        reportHdrProgress(1000, 1000);
        finishStreamExport(result, exported.stream, exported.nativeWidth, exported.nativeHeight, hdr::portableProRAWRevision, session);
    });
}

sony2fuji_status sony2fuji_hdr_export_jpeg_with_session(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(config, SONY2FUJI_HDR_FIELD_EXPORT);
        requirePath(file);
        SessionLease session;
        requireSession(sessionHandle, session, true);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        auto owned = readPair(image);
        hdr::exportImagePairJPEG(owned->pixels, owned->meta, toCoreExportConfig(*config), file);
        reportHdrProgress(1000, 1000);
    });
}

sony2fuji_status sony2fuji_hdr_export_jpeg(
    const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return sony2fuji_hdr_export_jpeg_with_session(nullptr, image, config, file, diagnostic);
}

uint32_t sony2fuji_hdr_heif_export_available(void) { return hdr::heifExportAvailable() ? 1 : 0; }

sony2fuji_status sony2fuji_hdr_export_heif_with_session(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(config, SONY2FUJI_HDR_FIELD_EXPORT);
        requirePath(file);
        header(image, SONY2FUJI_HDR_FIELD_SOURCE);
        SessionLease session;
        requireSession(sessionHandle, session, true);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        const auto coreCfg = toCoreExportConfig(*config);
        const bool borrowed = !image->owner_token;
        if (borrowed) {
            const auto hdrD = toBufferDescriptor(image->hdr, SONY2FUJI_HDR_FIELD_HDR_BUFFER);
            const auto sdrD = toBufferDescriptor(image->sdr, SONY2FUJI_HDR_FIELD_SDR_BUFFER);
            hdr::prepareHEIFExport(coreCfg, &hdrD, &sdrD);
        } else {
            hdr::prepareHEIFExport(coreCfg, nullptr, nullptr);
        }
        auto owned = readPair(image);
        hdr::exportImagePairHEIF(owned->pixels, owned->meta, coreCfg, file, borrowed);
        reportHdrProgress(1000, 1000);
    });
}

sony2fuji_status sony2fuji_hdr_export_heif(
    const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return sony2fuji_hdr_export_heif_with_session(nullptr, image, config, file, diagnostic);
}

sony2fuji_status sony2fuji_hdr_export_sdr_with_session(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_sdr_export_config_v1* config,
    const char* file,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        const auto coreCfg = parseSdrExportConfig(config);
        requirePath(file);
        SessionLease session;
        requireSession(sessionHandle, session, true);
        const ProcessingCancellationScope cancellation(hdrSessionCancellation(session));
        const HdrProgressScope progress(hdrSessionProgress(session));
        checkProcessingCancellation();
        reportHdrProgress(0, 1000);
        auto owned = readPair(image);
        hdr::exportImagePairSDR(owned->pixels, owned->meta, coreCfg, file);
        reportHdrProgress(1000, 1000);
    });
}

sony2fuji_status sony2fuji_hdr_export_sdr(
    const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_sdr_export_config_v1* config,
    const char* file,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return sony2fuji_hdr_export_sdr_with_session(nullptr, image, config, file, diagnostic);
}

sony2fuji_status sony2fuji_hdr_export_stream(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_stream_source_v1* source,
    const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keepHDR,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(source, SONY2FUJI_HDR_FIELD_SOURCE);
        beginStreamExport(config, result, request, overlaps(source, sizeof(*source), result, sizeof(*result)),
                          file, temporaryRoot, "Stream result aliases input");
        requirePath(config->metadata_source_path);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "Streamed HDR processing is CPU only");
        std::string lookPath;
        const auto options = parseRenderOptions(request, session, &lookPath);
        if (keepHDR > 1) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_SOURCE, "Incomplete stream source or export configuration");
        StreamCancellation cancellation(session, source);
        const HdrProgressScope progress(hdrSessionProgress(session));
        reportHdrProgress(0, 1000);
        const auto encoded = hdr::exportRowStream(toStreamSpec(source), options, lookPath, toCoreExportConfig(*config),
                                                  keepHDR != 0, temporaryRoot, file);
        reportHdrProgress(1000, 1000);
        finishStreamExport(result, encoded, source->native_width, source->native_height, source->decode_revision, session);
    });
}

sony2fuji_status sony2fuji_hdr_export_tiled(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_stream_source_v1* stream,
    const char* sourceFile,
    const sony2fuji_hdr_request_v1* request,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t format,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
#if defined(__APPLE__)
        if (source && stream) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_SOURCE, "Specify one tiled source representation");
        if (stream) header(stream, SONY2FUJI_HDR_FIELD_SOURCE);
        const bool srcAlias = (source && sourceAliases(source, result, sizeof(*result))) ||
            (stream && overlaps(stream, sizeof(*stream), result, sizeof(*result)));
        beginStreamExport(config, result, request, srcAlias, file, temporaryRoot, "Tiled result aliases input");
        requirePath(sourceFile);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "Tiled HDR processing is CPU only");
        std::string lookPath;
        const auto options = parseRenderOptions(request, session, &lookPath);
        runTiledExport(session, source, stream, sourceFile, options, lookPath, config, format, temporaryRoot, file, result);
#else
        (void)sessionHandle; (void)source; (void)stream; (void)sourceFile; (void)request;
        (void)config; (void)format; (void)temporaryRoot; (void)file; (void)result;
        fail(SONY2FUJI_HDR_REASON_UNSUPPORTED_SYSTEM, SONY2FUJI_HDR_FIELD_EXPORT, "Tiled HDR file export requires an Apple runtime", SONY2FUJI_STATUS_UNSUPPORTED);
#endif
    });
}

sony2fuji_status sony2fuji_hdr_render_export_jpeg_json(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    float* out_edited_headroom,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return renderExportHeadroomJsonEntry(
        sessionHandle, source, exec_options, edit_state_json, config, file, out_edited_headroom, diagnostic,
        [](const HDRImagePair& pixels, const hdr::ExportSourceMetadata& meta, const HDRRenderOptions& opts,
           const HDRExportConfig& cfg, const char* path, float* outHeadroom) {
            hdr::renderAndExportJPEG(pixels, meta, opts, cfg, path, outHeadroom);
        });
}

sony2fuji_status sony2fuji_hdr_render_export_heif_json(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    const char* file,
    float* out_edited_headroom,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return renderExportHeadroomJsonEntry(
        sessionHandle, source, exec_options, edit_state_json, config, file, out_edited_headroom, diagnostic,
        [](const HDRImagePair& pixels, const hdr::ExportSourceMetadata& meta, const HDRRenderOptions& opts,
           const HDRExportConfig& cfg, const char* path, float* outHeadroom) {
            hdr::renderAndExportHEIF(pixels, meta, opts, cfg, path, outHeadroom);
        });
}

sony2fuji_status sony2fuji_hdr_render_export_sdr_json(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_sdr_export_config_v1* config,
    const char* file,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        const auto coreCfg = parseSdrExportConfig(config);
        requirePath(file);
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
        auto meta = input->meta;
        meta.lookPath = std::move(lookPath);
        hdr::renderAndExportSDR(input->pixels, meta, options, coreCfg, file);
        reportHdrProgress(1000, 1000);
        hdrSessionDidRenderBackend(session, mapHdrGpuBackend(hdr::lastHdrFacadeRenderBackend()));
    });
}

sony2fuji_status sony2fuji_hdr_export_stream_json(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_stream_source_v1* source,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keepHDR,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
        header(source, SONY2FUJI_HDR_FIELD_SOURCE);
        header(config, SONY2FUJI_HDR_FIELD_EXPORT);
        header(result, SONY2FUJI_HDR_FIELD_RESULT);
        if (overlaps(source, sizeof(*source), result, sizeof(*result)) ||
            overlaps(config, sizeof(*config), result, sizeof(*result)) ||
            (exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result)))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "Stream result aliases input");
        }
        clearOutput(result);
        requirePath(file);
        requirePath(temporaryRoot);
        requirePath(config->metadata_source_path);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "Streamed HDR processing is CPU only");
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, &session, true, &lookPath);
        if (keepHDR > 1) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_SOURCE, "Incomplete stream source or export configuration");
        StreamCancellation cancellation(session, source);
        const HdrProgressScope progress(hdrSessionProgress(session));
        reportHdrProgress(0, 1000);
        const auto encoded = hdr::exportRowStream(toStreamSpec(source), options, lookPath, toCoreExportConfig(*config),
                                                  keepHDR != 0, temporaryRoot, file);
        reportHdrProgress(1000, 1000);
        finishStreamExport(result, encoded, source->native_width, source->native_height, source->decode_revision, session);
    });
}

sony2fuji_status sony2fuji_hdr_export_tiled_json(
    sony2fuji_session* sessionHandle,
    const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_stream_source_v1* stream,
    const char* sourceFile,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t format,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
#if defined(__APPLE__)
        if (source && stream) fail(SONY2FUJI_HDR_REASON_INVALID_ARGUMENT, SONY2FUJI_HDR_FIELD_SOURCE, "Specify one tiled source representation");
        if (stream) header(stream, SONY2FUJI_HDR_FIELD_SOURCE);
        header(config, SONY2FUJI_HDR_FIELD_EXPORT);
        header(result, SONY2FUJI_HDR_FIELD_RESULT);
        const bool srcAlias = (source && sourceAliases(source, result, sizeof(*result))) ||
            (stream && overlaps(stream, sizeof(*stream), result, sizeof(*result))) ||
            (exec_options && overlaps(exec_options, sizeof(*exec_options), result, sizeof(*result)));
        if (srcAlias || overlaps(config, sizeof(*config), result, sizeof(*result))) {
            fail(SONY2FUJI_HDR_REASON_INVALID_BUFFER, SONY2FUJI_HDR_FIELD_RESULT, "Tiled result aliases input");
        }
        clearOutput(result);
        requirePath(file);
        requirePath(temporaryRoot);
        requirePath(sourceFile);
        SessionLease session;
        requireCpuSession(sessionHandle, session, "Tiled HDR processing is CPU only");
        std::string lookPath;
        const auto options = buildHdrRenderOptionsFromJson(exec_options, edit_state_json, &session, true, &lookPath);
        runTiledExport(session, source, stream, sourceFile, options, lookPath, config, format, temporaryRoot, file, result);
#else
        (void)sessionHandle; (void)source; (void)stream; (void)sourceFile; (void)exec_options;
        (void)edit_state_json; (void)config; (void)format; (void)temporaryRoot; (void)file; (void)result;
        fail(SONY2FUJI_HDR_REASON_UNSUPPORTED_SYSTEM, SONY2FUJI_HDR_FIELD_EXPORT, "Tiled HDR file export requires an Apple runtime", SONY2FUJI_STATUS_UNSUPPORTED);
#endif
    });
}

sony2fuji_status sony2fuji_hdr_export_proraw_json(
    sony2fuji_session* sessionHandle,
    const char* sourceFile,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keepHDR,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    struct Meta { uint32_t nativeWidth, nativeHeight; uint64_t revision; };
    return boundary(diagnostic, [&] {
        runFileStreamExportJson(
            sessionHandle, sourceFile, exec_options, edit_state_json, config, keepHDR, temporaryRoot, file, result,
            "ProRAW result aliases input", "ProRAW development is CPU only", "Invalid ProRAW export configuration",
            [](const char* src, const HDRRenderOptions& opts, const std::string& look, const HDRExportConfig& cfg,
               bool keep, const char* tmp, const char* out) {
                const auto exported = hdr::exportProRAWStream(src, opts, look, cfg, keep, tmp, out);
                return std::pair<HDRStreamResult, Meta>{exported.stream, {exported.nativeWidth, exported.nativeHeight, hdr::portableProRAWRevision}};
            });
    });
}

sony2fuji_status sony2fuji_hdr_export_raster_stream_json(
    sony2fuji_session* sessionHandle,
    const char* sourceFile,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keepHDR,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    struct Meta { uint32_t nativeWidth, nativeHeight; uint64_t revision; };
    return boundary(diagnostic, [&] {
        runFileStreamExportJson(
            sessionHandle, sourceFile, exec_options, edit_state_json, config, keepHDR, temporaryRoot, file, result,
            "Raster stream result aliases input", "Streamed HDR raster export is CPU only", "Invalid raster stream export configuration",
            [](const char* src, const HDRRenderOptions& opts, const std::string& look, const HDRExportConfig& cfg,
               bool keep, const char* tmp, const char* out) {
                const auto exported = hdr::exportRasterStream(src, opts, look, cfg, keep, tmp, out);
                return std::pair<HDRStreamResult, Meta>{exported.stream, {exported.nativeWidth, exported.nativeHeight, exported.decodeRevision}};
            });
    });
}

sony2fuji_status sony2fuji_hdr_export_apple_proraw_json(
    sony2fuji_session* sessionHandle,
    const char* sourceFile,
    const sony2fuji_hdr_render_options_v1* exec_options,
    const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1* config,
    uint32_t keepHDR,
    const char* temporaryRoot,
    const char* file,
    sony2fuji_hdr_stream_result_v1* result,
    sony2fuji_hdr_diagnostic_v1* diagnostic
) {
    return boundary(diagnostic, [&] {
#if defined(__APPLE__)
        struct Meta { uint32_t nativeWidth, nativeHeight; uint64_t revision; };
        runFileStreamExportJson(
            sessionHandle, sourceFile, exec_options, edit_state_json, config, keepHDR, temporaryRoot, file, result,
            "ProRAW result aliases input", "ProRAW development is CPU only", "Invalid ProRAW export configuration",
            [](const char* src, const HDRRenderOptions& opts, const std::string& look, const HDRExportConfig& cfg,
               bool keep, const char* tmp, const char* out) {
                const auto exported = hdr::exportAppleProRAWStream(src, opts, look, cfg, keep, tmp, out);
                return std::pair<HDRStreamResult, Meta>{exported.stream, {exported.nativeWidth, exported.nativeHeight, hdr::appleProRAWRevision}};
            });
#else
        (void)sessionHandle; (void)sourceFile; (void)exec_options; (void)edit_state_json;
        (void)config; (void)keepHDR; (void)temporaryRoot; (void)file; (void)result;
        fail(SONY2FUJI_HDR_REASON_UNSUPPORTED_SYSTEM, SONY2FUJI_HDR_FIELD_EXPORT,
             "Apple ProRAW export requires an Apple runtime", SONY2FUJI_STATUS_UNSUPPORTED);
#endif
    });
}
} // extern "C"
