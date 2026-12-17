#include "core/jpeg_size_estimate.h"

#include <algorithm>
#include <cmath>
#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>

#include <jerror.h>
#include <jpeglib.h>

namespace sony2fuji {
namespace {

constexpr uint32_t kMaxJpegDimension = 65500u;
constexpr uint32_t kMaxSampleEdge = 512u;
constexpr uint64_t kSampleHeaderBytes = 623u;
constexpr double kMaxAspectMismatchRatio = 0.05;

bool scaleEdgeHalfUp(uint32_t src, uint32_t num, uint32_t den, uint32_t& out) noexcept {
    if (den == 0) return false;
    const uint64_t scaled =
        (static_cast<uint64_t>(src) * static_cast<uint64_t>(num) + static_cast<uint64_t>(den / 2u)) /
        static_cast<uint64_t>(den);
    if (scaled > static_cast<uint64_t>(UINT32_MAX)) {
        return false;
    }
    out = static_cast<uint32_t>(std::max<uint64_t>(1u, scaled));
    return true;
}

size_t cachedIccProfileSize(ExportColorSpace cs) {
    static const size_t kSrgb = iccProfileBytes(ExportColorSpace::sRGB).size();
    static const size_t kP3 = iccProfileBytes(ExportColorSpace::DisplayP3).size();
    static const size_t kAdobe = iccProfileBytes(ExportColorSpace::AdobeRGB).size();
    static const size_t kProPhoto = iccProfileBytes(ExportColorSpace::ProPhotoRGB).size();
    switch (cs) {
        case ExportColorSpace::DisplayP3: return kP3;
        case ExportColorSpace::AdobeRGB: return kAdobe;
        case ExportColorSpace::ProPhotoRGB: return kProPhoto;
        case ExportColorSpace::sRGB:
        default:
            return kSrgb;
    }
}

bool validatePreviewBuffer(const PixelBufferView& buf) noexcept {
    if (!buf.data || buf.width == 0 || buf.height == 0) {
        return false;
    }
    uint32_t channels = 0;
    switch (buf.format) {
        case PixelBufferFormat::RGB8:
            channels = 3u;
            break;
        case PixelBufferFormat::RGBA8:
        case PixelBufferFormat::BGRA8:
            channels = 4u;
            break;
        case PixelBufferFormat::RGBA16:
        default:
            return false;
    }
    const uint64_t minStride = static_cast<uint64_t>(buf.width) * channels;
    if (buf.strideBytes < minStride) {
        return false;
    }
    const uint64_t requiredBytes =
        static_cast<uint64_t>(buf.height - 1u) * static_cast<uint64_t>(buf.strideBytes) + minStride;
    return buf.sizeBytes >= requiredBytes;
}

void downsamplePreviewToRgb8(
    const PixelBufferView& src,
    uint32_t dstW,
    uint32_t dstH,
    std::vector<uint8_t>& outRgb
) {
    outRgb.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 3u);
    const auto* base = static_cast<const uint8_t*>(src.data);
    const uint32_t channels = src.format == PixelBufferFormat::RGB8 ? 3u : 4u;
    const bool bgra = src.format == PixelBufferFormat::BGRA8;
    const uint32_t rIdx = bgra ? 2u : 0u;
    const uint32_t gIdx = 1u;
    const uint32_t bIdx = bgra ? 0u : 2u;

    for (uint32_t sy = 0; sy < dstH; ++sy) {
        const uint32_t y = std::min(src.height - 1u,
            static_cast<uint32_t>(((static_cast<uint64_t>(sy) * 2u + 1u) * src.height) / (static_cast<uint64_t>(dstH) * 2u)));
        const uint8_t* row = base + static_cast<size_t>(y) * src.strideBytes;
        for (uint32_t sx = 0; sx < dstW; ++sx) {
            const uint32_t x = std::min(src.width - 1u,
                static_cast<uint32_t>(((static_cast<uint64_t>(sx) * 2u + 1u) * src.width) / (static_cast<uint64_t>(dstW) * 2u)));
            const uint8_t* px = row + static_cast<size_t>(x) * channels;
            const size_t dstOffset = (static_cast<size_t>(sy) * dstW + sx) * 3u;
            outRgb[dstOffset + 0] = px[rIdx];
            outRgb[dstOffset + 1] = px[gIdx];
            outRgb[dstOffset + 2] = px[bIdx];
        }
    }
}

struct MemJpegEncoder {
    jpeg_compress_struct codec{};
    jpeg_error_mgr manager{};
    std::jmp_buf jump{};
    unsigned char* memBuf = nullptr;
    unsigned long memSize = 0;
    bool outOfMemory = false;

    ~MemJpegEncoder() {
        jpeg_destroy_compress(&codec);
        if (memBuf) {
            std::free(memBuf);
            memBuf = nullptr;
        }
    }

    static void fail(j_common_ptr cinfo) {
        auto* self = reinterpret_cast<MemJpegEncoder*>(
            reinterpret_cast<char*>(cinfo->err) - offsetof(MemJpegEncoder, manager));
        self->outOfMemory = cinfo->err->msg_code == JERR_OUT_OF_MEMORY;
        std::longjmp(self->jump, 1);
    }

    bool encode(uint32_t width, uint32_t height, const uint8_t* rgb, uint32_t quality, size_t& outBytes) {
        codec.err = jpeg_std_error(&manager);
        manager.error_exit = &MemJpegEncoder::fail;
        if (setjmp(jump) != 0) {
            return false;
        }
        jpeg_create_compress(&codec);
        jpeg_mem_dest(&codec, &memBuf, &memSize);
        codec.image_width = static_cast<JDIMENSION>(width);
        codec.image_height = static_cast<JDIMENSION>(height);
        codec.input_components = 3;
        codec.in_color_space = JCS_RGB;
        jpeg_set_defaults(&codec);
        const int effectiveQuality = static_cast<int>(std::clamp(quality, 1u, 100u));
        jpeg_set_quality(&codec, effectiveQuality, TRUE);
        // Matches ImageEncoder::saveJPEG: 4:2:0 for q <= 90, 4:4:4 for q > 90.
        const bool subsample = effectiveQuality <= 90;
        codec.comp_info[0].h_samp_factor = subsample ? 2 : 1;
        codec.comp_info[0].v_samp_factor = subsample ? 2 : 1;
        for (int comp = 1; comp < codec.num_components; ++comp) {
            codec.comp_info[comp].h_samp_factor = 1;
            codec.comp_info[comp].v_samp_factor = 1;
        }
        jpeg_start_compress(&codec, TRUE);
        const size_t rowBytes = static_cast<size_t>(width) * 3u;
        while (codec.next_scanline < static_cast<JDIMENSION>(height)) {
            JSAMPROW row = const_cast<JSAMPLE*>(rgb) + static_cast<size_t>(codec.next_scanline) * rowBytes;
            jpeg_write_scanlines(&codec, &row, 1);
        }
        jpeg_finish_compress(&codec);
        outBytes = static_cast<size_t>(memSize);
        return true;
    }
};

double fallbackBytesPerPixel(uint32_t quality) noexcept {
    const double q = static_cast<double>(std::clamp(quality, 1u, 100u));
    if (quality <= 90u) {
        return 0.14 + 0.008 * q + 0.00010 * q * q;
    }
    const double t = q - 90.0;
    return 1.90 + 0.17 * t + 0.018 * t * t;
}

} // namespace

bool computeJpegExportDimensions(
    uint32_t nativeWidth,
    uint32_t nativeHeight,
    uint32_t longEdge,
    uint32_t& outWidth,
    uint32_t& outHeight
) noexcept {
    if (nativeWidth == 0 || nativeHeight == 0 || longEdge > kMaxJpegDimension) {
        return false;
    }
    const uint32_t maxEdge = std::max(nativeWidth, nativeHeight);
    if (longEdge == 0 && maxEdge > kMaxJpegDimension) {
        return false;
    }
    uint32_t width = 0;
    uint32_t height = 0;
    if (longEdge == 0 || longEdge >= maxEdge) {
        width = nativeWidth;
        height = nativeHeight;
    } else {
        if (!scaleEdgeHalfUp(nativeWidth, longEdge, maxEdge, width) ||
            !scaleEdgeHalfUp(nativeHeight, longEdge, maxEdge, height)) {
            return false;
        }
    }
    if (width == 0 || height == 0 || width > kMaxJpegDimension || height > kMaxJpegDimension) {
        return false;
    }
    outWidth = width;
    outHeight = height;
    return true;
}

RenderStatus estimateJpegFileSize(
    const PixelBufferView* previewBuffer,
    const JpegSizeEstimateConfig& config,
    JpegSizeEstimateResult& outResult
) {
    outResult = {};
    if (config.jpegQuality == 0 || config.jpegQuality > 100u ||
        !validExportColorSpace(config.colorSpace)) {
        return RenderStatus::InvalidArgument;
    }

    uint32_t outW = 0;
    uint32_t outH = 0;
    if (!computeJpegExportDimensions(
            config.nativeWidth, config.nativeHeight, config.longEdge, outW, outH)) {
        return RenderStatus::InvalidArgument;
    }

    bool canSample = false;
    if (previewBuffer != nullptr) {
        if (!validatePreviewBuffer(*previewBuffer)) {
            return RenderStatus::InvalidArgument;
        }
        const double previewAspect =
            static_cast<double>(previewBuffer->width) / static_cast<double>(previewBuffer->height);
        const double nativeAspect =
            static_cast<double>(config.nativeWidth) / static_cast<double>(config.nativeHeight);
        const double relDiff = std::abs(previewAspect - nativeAspect) / nativeAspect;
        canSample = (relDiff <= kMaxAspectMismatchRatio);
    }

    const double outPixels = static_cast<double>(outW) * static_cast<double>(outH);
    bool usedSample = false;
    double sdrPayloadBytes = 0.0;

    if (canSample) {
        try {
            const uint32_t outMaxEdge = std::max(outW, outH);
            const uint32_t prevMaxEdge = std::max(previewBuffer->width, previewBuffer->height);
            const uint32_t sampleTargetEdge = std::min({kMaxSampleEdge, outMaxEdge, prevMaxEdge});
            uint32_t sw = 0;
            uint32_t sh = 0;
            if (computeJpegExportDimensions(outW, outH, sampleTargetEdge, sw, sh)) {
                std::vector<uint8_t> sampleRgb;
                downsamplePreviewToRgb8(*previewBuffer, sw, sh, sampleRgb);
                MemJpegEncoder encoder;
                size_t encodedSampleBytes = 0;
                if (encoder.encode(sw, sh, sampleRgb.data(), config.jpegQuality, encodedSampleBytes)) {
                    const double samplePixels = static_cast<double>(sw) * static_cast<double>(sh);
                    const double rawPayload = encodedSampleBytes > kSampleHeaderBytes
                        ? static_cast<double>(encodedSampleBytes - kSampleHeaderBytes)
                        : static_cast<double>(encodedSampleBytes) * 0.25;
                    const double ratio = outPixels / std::max(1.0, samplePixels);
                    // Mild sub-linear scale for full-res smoothness while preserving strict monotonicity in outPixels.
                    const double scaleFactor = ratio <= 1.0 ? ratio : std::pow(ratio, 0.97);
                    const double qualityTiebreak = static_cast<double>(config.jpegQuality) * 8.0;
                    sdrPayloadBytes = rawPayload * scaleFactor + qualityTiebreak;
                    usedSample = true;
                } else if (encoder.outOfMemory) {
                    return RenderStatus::OutOfMemory;
                }
            }
        } catch (const std::bad_alloc&) {
            return RenderStatus::OutOfMemory;
        }
    }

    if (!usedSample) {
        sdrPayloadBytes = outPixels * fallbackBytesPerPixel(config.jpegQuality);
    }

    const size_t iccSize = cachedIccProfileSize(config.colorSpace);
    const uint64_t exifOverhead =
        std::min<uint64_t>(12288u, static_cast<uint64_t>(outPixels / 250.0));
    const uint64_t baseFraming = kSampleHeaderBytes + static_cast<uint64_t>(iccSize) + exifOverhead;

    double totalBytes = static_cast<double>(baseFraming) + sdrPayloadBytes;
    if (config.isHdrJpeg) {
        const double hdrOverhead =
            sdrPayloadBytes * 0.34 +
            static_cast<double>(std::min<uint64_t>(12288u, static_cast<uint64_t>(outPixels / 150.0) + 2048u));
        totalBytes += hdrOverhead;
    }

    const uint64_t estimated = std::max<uint64_t>(1u, static_cast<uint64_t>(std::llround(totalBytes)));
    const double minFactor = usedSample ? 0.78 : 0.55;
    const double maxFactor = usedSample ? 1.25 : 1.60;
    uint64_t minBytes = std::max<uint64_t>(1u, static_cast<uint64_t>(std::llround(double(estimated) * minFactor)));
    uint64_t maxBytes = std::max<uint64_t>(estimated, static_cast<uint64_t>(std::llround(double(estimated) * maxFactor)));
    minBytes = std::min(minBytes, estimated);

    outResult.outputWidth = outW;
    outResult.outputHeight = outH;
    outResult.usedImageSample = usedSample;
    outResult.estimatedBytes = estimated;
    outResult.minBytes = minBytes;
    outResult.maxBytes = maxBytes;
    return RenderStatus::Ok;
}

} // namespace sony2fuji
