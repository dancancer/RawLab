#include "sony2fuji/ffi/sony2fuji_raster_mask.h"

#include "domain/effects/raster_mask_codec.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

using namespace sony2fuji;

extern "C" {

int32_t sony2fuji_raster_mask_encode(const uint8_t* pixels, uint32_t width, uint32_t height,
                                     size_t row_bytes, char** out_data) {
    if (!out_data) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out_data = nullptr;
    try {
        std::string data;
        switch (encodeRasterMask(pixels, width, height, row_bytes, data)) {
            case RasterMaskEncodeStatus::Ok: break;
            case RasterMaskEncodeStatus::InvalidArgument: return SONY2FUJI_STATUS_INVALID_ARGUMENT;
            case RasterMaskEncodeStatus::TooLarge: return SONY2FUJI_STATUS_UNSUPPORTED;
            case RasterMaskEncodeStatus::Failed: return SONY2FUJI_STATUS_PROCESSING_ERROR;
        }
        auto* copy = static_cast<char*>(std::malloc(data.size() + 1u));
        if (!copy) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        std::memcpy(copy, data.c_str(), data.size() + 1u);
        *out_data = copy;
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

int32_t sony2fuji_raster_mask_decode(const char* data, uint32_t width, uint32_t height,
                                     uint8_t* out, size_t out_size) {
    if (!data || !out || width == 0u || height == 0u || width > kRasterMaskMaxDimension ||
        height > kRasterMaskMaxDimension || out_size < static_cast<size_t>(width) * height) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        const auto image = decodeRasterMask(width, height, data);
        if (!image) return SONY2FUJI_STATUS_PROCESSING_ERROR;
        std::memcpy(out, image->pixels.data(), image->pixels.size());
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

void sony2fuji_raster_mask_free(char* data) {
    std::free(data);
}

}
