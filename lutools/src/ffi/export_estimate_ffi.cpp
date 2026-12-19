#include "sony2fuji/ffi/sony2fuji_c.h"

#include "codecs/raster/jpeg_size_estimate.h"
#include "ffi/sony2fuji_c_internal.h"

#include <cstring>
#include <new>

namespace {

static_assert(sizeof(sony2fuji_jpeg_size_estimate_config_v1) == 36,
              "JPEG size estimate config C ABI size");
static_assert(sizeof(sony2fuji_jpeg_size_estimate_result_v1) == 48,
              "JPEG size estimate result C ABI size");

bool toCoreExportColorSpace(uint32_t value, sony2fuji::ExportColorSpace& out) noexcept {
    switch (value) {
        case SONY2FUJI_EXPORT_COLOR_SRGB:
            out = sony2fuji::ExportColorSpace::sRGB;
            return true;
        case SONY2FUJI_EXPORT_COLOR_DISPLAY_P3:
            out = sony2fuji::ExportColorSpace::DisplayP3;
            return true;
        case SONY2FUJI_EXPORT_COLOR_ADOBE_RGB:
            out = sony2fuji::ExportColorSpace::AdobeRGB;
            return true;
        case SONY2FUJI_EXPORT_COLOR_PROPHOTO_RGB:
            out = sony2fuji::ExportColorSpace::ProPhotoRGB;
            return true;
        default:
            return false;
    }
}

} // namespace

extern "C" {

sony2fuji_status sony2fuji_estimate_jpeg_file_size(
    const sony2fuji_buffer* preview_buffer,
    const sony2fuji_jpeg_size_estimate_config_v1* config,
    sony2fuji_jpeg_size_estimate_result_v1* out_result
) {
    if (!config || !out_result ||
        config->version != SONY2FUJI_JPEG_SIZE_ESTIMATE_CONFIG_V1_VERSION ||
        config->struct_size != sizeof(*config) ||
        config->reserved != 0 ||
        out_result->version != SONY2FUJI_JPEG_SIZE_ESTIMATE_RESULT_V1_VERSION ||
        out_result->struct_size != sizeof(*out_result)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    if (sony2fuji::ffi_detail::overlapsBytes(config, sizeof(*config), out_result, sizeof(*out_result))) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    if (preview_buffer != nullptr) {
        if (sony2fuji::ffi_detail::overlapsBytes(preview_buffer, sizeof(*preview_buffer), out_result, sizeof(*out_result)) ||
            (preview_buffer->data && preview_buffer->size_bytes > 0 &&
             sony2fuji::ffi_detail::overlapsBytes(preview_buffer->data, preview_buffer->size_bytes, out_result, sizeof(*out_result)))) {
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
    }

    sony2fuji::ExportColorSpace colorSpace = sony2fuji::ExportColorSpace::sRGB;
    if (!toCoreExportColorSpace(config->color_space, colorSpace)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    if (config->codec != SONY2FUJI_ESTIMATE_SDR_JPEG &&
        config->codec != SONY2FUJI_ESTIMATE_HDR_JPEG) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    sony2fuji::JpegSizeEstimateConfig coreCfg;
    coreCfg.nativeWidth = config->native_width;
    coreCfg.nativeHeight = config->native_height;
    coreCfg.longEdge = config->long_edge;
    coreCfg.jpegQuality = config->jpeg_quality;
    coreCfg.colorSpace = colorSpace;
    coreCfg.isHdrJpeg = (config->codec == SONY2FUJI_ESTIMATE_HDR_JPEG);

    sony2fuji::PixelBufferView previewView{};
    const sony2fuji::PixelBufferView* previewPtr = nullptr;
    if (preview_buffer != nullptr) {
        previewView.data = preview_buffer->data;
        previewView.sizeBytes = preview_buffer->size_bytes;
        previewView.width = preview_buffer->width;
        previewView.height = preview_buffer->height;
        previewView.strideBytes = preview_buffer->stride_bytes;
        previewView.format = static_cast<sony2fuji::PixelBufferFormat>(preview_buffer->pixel_format);
        previewPtr = &previewView;
    }

    try {
        sony2fuji::JpegSizeEstimateResult coreRes{};
        const sony2fuji::RenderStatus status =
            sony2fuji::estimateJpegFileSize(previewPtr, coreCfg, coreRes);
        if (status != sony2fuji::RenderStatus::Ok) {
            return static_cast<sony2fuji_status>(status);
        }

        const uint32_t outSize = out_result->struct_size;
        std::memset(out_result, 0, outSize);
        out_result->version = SONY2FUJI_JPEG_SIZE_ESTIMATE_RESULT_V1_VERSION;
        out_result->struct_size = outSize;
        out_result->output_width = coreRes.outputWidth;
        out_result->output_height = coreRes.outputHeight;
        out_result->used_image_sample = coreRes.usedImageSample ? 1u : 0u;
        out_result->reserved = 0u;
        out_result->estimated_bytes = coreRes.estimatedBytes;
        out_result->min_bytes = coreRes.minBytes;
        out_result->max_bytes = coreRes.maxBytes;
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

} // extern "C"
