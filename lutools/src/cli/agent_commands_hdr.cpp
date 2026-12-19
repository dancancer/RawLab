#include "agent_commands_internal.h"

#include <algorithm>
#include <filesystem>
#include <string>

namespace sony2fuji {
namespace cli_detail {

std::string hdrMemoryErrorDetail(const sony2fuji_hdr_diagnostic_v1& diagnostic) {
    if (diagnostic.reason != SONY2FUJI_HDR_REASON_OUT_OF_MEMORY) return {};
    uint64_t needed = 0;
    uint64_t available = 0;
    if (!sony2fuji_hdr_get_last_memory_shortfall(&needed, &available)) {
        return "not enough memory; try SDR export or a smaller size";
    }
    char neededBuf[64]{};
    char availableBuf[64]{};
    if (sony2fuji_hdr_format_memory_pair(
            needed, available, neededBuf, sizeof(neededBuf),
            availableBuf, sizeof(availableBuf)) != SONY2FUJI_STATUS_OK) {
        return "not enough memory; try SDR export or a smaller size";
    }
    return std::string("needs ") + neededBuf + " but only " + availableBuf +
        " is available; try SDR export or a smaller size";
}

bool exportProRawHdr(
    sony2fuji_session* sessionPtr,
    const EditRecipe& recipe,
    const sony2fuji_hdr_render_options_v1& execOptions,
    const std::string& editState,
    HDRCommandResult& result
) {
    const auto& settings = *recipe.hdr;
    auto info = hdrInitial<sony2fuji_hdr_source_info_v1>();
    result.status = sony2fuji_hdr_probe_proraw(recipe.inputPath.c_str(), &info, &result.diagnostic);
    if (result.status != SONY2FUJI_STATUS_OK) {
        result.error = hdrMemoryErrorDetail(result.diagnostic);
        return false;
    }
    auto config = hdrInitial<sony2fuji_hdr_export_config_v1>();
    config.jpeg_quality = recipe.jpegQuality;
    config.base_color = settings.baseColor;
    config.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    config.metadata_source_path = recipe.inputPath.c_str();
    // 全零 source_sha256：导出内部在 validate 单次读取时自采冻结摘要，CLI 不再前置扫盘（C-10）。
    auto streamed = hdrInitial<sony2fuji_hdr_stream_result_v1>();
    const auto temporary = std::filesystem::temp_directory_path().u8string();
    result.status = sony2fuji_hdr_export_proraw_json(
        sessionPtr, recipe.inputPath.c_str(), &execOptions, editState.c_str(), &config, 1,
        temporary.c_str(), recipe.outputPath.c_str(), &streamed, &result.diagnostic);
    if (result.status != SONY2FUJI_STATUS_OK) result.error = hdrMemoryErrorDetail(result.diagnostic);
    result.sourceHeadroom = streamed.source_headroom;
    result.editedHeadroom = streamed.edited_headroom;
    return true;
}

void fallbackRasterStreamHdr(
    sony2fuji_session* sessionPtr,
    const EditRecipe& recipe,
    const sony2fuji_hdr_render_options_v1& execOptions,
    const std::string& editState,
    HDRPair& source,
    const uint8_t* sha256,
    HDRCommandResult& result
) {
    sony2fuji_hdr_release_pair(&source.value);
    auto config = hdrInitial<sony2fuji_hdr_export_config_v1>();
    config.jpeg_quality = recipe.jpegQuality;
    config.base_color = recipe.hdr->baseColor;
    config.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    config.metadata_source_path = recipe.inputPath.c_str();
    if (sha256) std::copy_n(sha256, 32, config.source_sha256);
    auto streamed = hdrInitial<sony2fuji_hdr_stream_result_v1>();
    const auto temporary = std::filesystem::temp_directory_path().u8string();
    result.status = sony2fuji_hdr_export_raster_stream_json(
        sessionPtr, recipe.inputPath.c_str(), &execOptions, editState.c_str(), &config, 1,
        temporary.c_str(), recipe.outputPath.c_str(), &streamed, &result.diagnostic);
    if (result.status != SONY2FUJI_STATUS_OK) result.error = hdrMemoryErrorDetail(result.diagnostic);
    result.sourceHeadroom = streamed.source_headroom;
    result.editedHeadroom = streamed.edited_headroom;
}

bool decodeHdrSource(
    sony2fuji_session* sessionPtr,
    const EditRecipe& recipe,
    const sony2fuji_hdr_render_options_v1& execOptions,
    const std::string& editState,
    bool directExport,
    bool cameraRAW,
    bool rasterDirectHdr,
    HDRPair& source,
    HDRCommandResult& result
) {
    const auto& settings = *recipe.hdr;
    auto options = hdrInitial<sony2fuji_hdr_decode_options_v1>();
    options.intent = SONY2FUJI_INTENT_FINAL;
    if (cameraRAW) {
        // 相机显影（白平衡、镜头、相机配置）随配方 JSON 的 input.camera_development 传入。
        result.status = directExport
            ? sony2fuji_hdr_decode_camera_raw_lazy_json(
                sessionPtr, recipe.inputPath.c_str(), &options, editState.c_str(), &source.value, &result.diagnostic)
            : sony2fuji_hdr_decode_camera_raw_json(
                sessionPtr, recipe.inputPath.c_str(), &options, editState.c_str(), &source.value, &result.diagnostic);
    } else if (settings.inputType == "proraw") {
        const auto temporary = std::filesystem::temp_directory_path().u8string();
        result.status = sony2fuji_hdr_decode_proraw(
            sessionPtr, recipe.inputPath.c_str(), &options, temporary.c_str(), &source.value, &result.diagnostic);
    } else {
        result.status = sony2fuji_hdr_decode(
            recipe.inputPath.c_str(), &options, &source.value, &result.diagnostic);
    }
    if (result.status != SONY2FUJI_STATUS_OK) {
        if (rasterDirectHdr &&
            (result.status == SONY2FUJI_STATUS_OUT_OF_MEMORY ||
             result.diagnostic.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY)) {
            fallbackRasterStreamHdr(sessionPtr, recipe, execOptions, editState, source, nullptr, result);
            return false;
        }
        result.error = hdrMemoryErrorDetail(result.diagnostic);
        return false;
    }
    return true;
}

void exportHdrDirect(
    sony2fuji_session* sessionPtr,
    const EditRecipe& recipe,
    const sony2fuji_hdr_render_options_v1& execOptions,
    const std::string& editState,
    bool cameraRAW,
    bool rasterDirectHdr,
    const uint8_t* sourceSha256,
    HDRPair& source,
    HDRCommandResult& result
) {
    const auto& settings = *recipe.hdr;
    result.sourceHeadroom = source.value.source_headroom;
    if (!settings.hdrOutput) {
        auto config = hdrInitial<sony2fuji_hdr_sdr_export_config_v1>();
        config.output_format = recipe.outputFormat;
        config.quality = recipe.jpegQuality;
        const bool proRAWDNG = settings.inputType == "proraw" && config.output_format == SONY2FUJI_OUTPUT_DNG;
        config.metadata_source_path = cameraRAW || proRAWDNG ? nullptr : recipe.inputPath.c_str();
        std::copy_n(sourceSha256, 32, config.source_sha256);
        result.status = sony2fuji_hdr_render_export_sdr_json(
            sessionPtr, &source.value, &execOptions, editState.c_str(), &config,
            recipe.outputPath.c_str(), &result.diagnostic);
    } else {
        auto config = hdrInitial<sony2fuji_hdr_export_config_v1>();
        config.jpeg_quality = recipe.jpegQuality;
        config.base_color = recipe.hdr->baseColor;
        config.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        config.metadata_source_path = cameraRAW ? nullptr : recipe.inputPath.c_str();
        std::copy_n(sourceSha256, 32, config.source_sha256);
        result.status = sony2fuji_hdr_render_export_jpeg_json(
            sessionPtr, &source.value, &execOptions, editState.c_str(), &config,
            recipe.outputPath.c_str(), &result.editedHeadroom, &result.diagnostic);
        if (rasterDirectHdr &&
            (result.status == SONY2FUJI_STATUS_OUT_OF_MEMORY ||
             result.diagnostic.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY)) {
            fallbackRasterStreamHdr(sessionPtr, recipe, execOptions, editState, source, sourceSha256, result);
            return;
        }
    }
    if (result.status != SONY2FUJI_STATUS_OK) result.error = hdrMemoryErrorDetail(result.diagnostic);
}

void exportRenderedHdrPair(
    const EditRecipe& recipe,
    bool preview,
    bool cameraRAW,
    const uint8_t* sourceSha256,
    HDRPair& edited,
    HDRCommandResult& result
) {
    const auto& settings = *recipe.hdr;
    if (preview || !settings.hdrOutput) {
        auto config = hdrInitial<sony2fuji_hdr_sdr_export_config_v1>();
        config.output_format = preview ? SONY2FUJI_OUTPUT_PNG : recipe.outputFormat;
        config.quality = recipe.jpegQuality;
        const bool proRAWDNG = settings.inputType == "proraw" && config.output_format == SONY2FUJI_OUTPUT_DNG;
        config.metadata_source_path = cameraRAW || proRAWDNG ? nullptr : recipe.inputPath.c_str();
        std::copy_n(sourceSha256, 32, config.source_sha256);
        result.status = sony2fuji_hdr_export_sdr(&edited.value, &config, recipe.outputPath.c_str(), &result.diagnostic);
    } else {
        auto config = hdrInitial<sony2fuji_hdr_export_config_v1>();
        config.jpeg_quality = recipe.jpegQuality;
        config.base_color = recipe.hdr->baseColor;
        config.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        config.metadata_source_path = cameraRAW ? nullptr : recipe.inputPath.c_str();
        std::copy_n(sourceSha256, 32, config.source_sha256);
        result.status = sony2fuji_hdr_export_jpeg(&edited.value, &config, recipe.outputPath.c_str(), &result.diagnostic);
    }
    if (result.status != SONY2FUJI_STATUS_OK) result.error = hdrMemoryErrorDetail(result.diagnostic);
}

} // namespace cli_detail
} // namespace sony2fuji
