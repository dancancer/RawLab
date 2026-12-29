#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_state.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"
#include "platform/sdr_memory_admission.h"

#include "sony2fuji/sony2fuji.h"
#include "base/area_resample.h"
#include "base/parallel_pixels.h"
#include "domain/color/photo_calibration.h"
#include "domain/color/photo_gamut.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "base/quantize_dither.h"
#include "codecs/raster/tiff_encoder.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <memory>

namespace sony2fuji {

namespace {

thread_local SdrMemoryAdmitFn tlsSdrMemoryAdmitHook = nullptr;

RenderStatus validateBufferInputParams(const RenderParams& params, size_t& outPixelBytes, bool& outRgba16) {
    if (!params.inputPixels || params.inputWidth == 0 || params.inputHeight == 0 ||
        exceedsOutputPixelCap(params.inputWidth, params.inputHeight)) {
        return RenderStatus::InvalidArgument;
    }
    outRgba16 = params.inputType == RenderInputType::DisplayBuffer &&
        params.inputPixelFormat == PixelBufferFormat::RGBA16;
    if (params.inputPixelFormat != PixelBufferFormat::RGB8 &&
        params.inputPixelFormat != PixelBufferFormat::RGBA8 && !outRgba16) {
        return RenderStatus::Unsupported;
    }
    outPixelBytes = outRgba16 ? 8 : (params.inputPixelFormat == PixelBufferFormat::RGBA8 ? 4 : 3);
    return RenderStatus::Ok;
}

inline bool decodeBufferPixel(const uint8_t* pixel, bool rgba16, size_t pixelBytes, bool displayBuffer, RGB& out) {
    auto read16 = [](const uint8_t* p) { return (p[0] | (p[1] << 8)) / 65535.0f; };
    if (rgba16) {
        if (pixel[6] != 255 || pixel[7] != 255) return false;
        out = {read16(pixel), read16(pixel + 2), read16(pixel + 4)};
        return true;
    }
    if (displayBuffer && pixelBytes == 4 && pixel[3] != 255) return false;
    out = {pixel[0] / 255.0f, pixel[1] / 255.0f, pixel[2] / 255.0f};
    return true;
}

}

void admitSdrMemory(uint64_t additionalBytes) {
    if (tlsSdrMemoryAdmitHook) {
        tlsSdrMemoryAdmitHook(additionalBytes);
        return;
    }
    hdr::admitMemory(additionalBytes);
}

SdrMemoryAdmitScope::SdrMemoryAdmitScope(SdrMemoryAdmitFn hook) noexcept
    : previous_(tlsSdrMemoryAdmitHook) {
    tlsSdrMemoryAdmitHook = hook;
}

SdrMemoryAdmitScope::~SdrMemoryAdmitScope() noexcept {
    tlsSdrMemoryAdmitHook = previous_;
}

RenderStatus Pipeline::loadBufferImage(
    const RenderParams& params,
    ImageData& image,
    ColorSpace* space,
    bool* isLinear
) {
    size_t pixelBytes = 0;
    bool rgba16 = false;
    const auto valid = validateBufferInputParams(params, pixelBytes, rgba16);
    if (valid != RenderStatus::Ok) return valid;

    try {
        admitSdrMemory(sdrFrameBytes(
            static_cast<uint64_t>(params.inputWidth),
            static_cast<uint64_t>(params.inputHeight),
            sizeof(RGB)));
    } catch (const hdr::Error&) {
        return RenderStatus::OutOfMemory;
    }
    image.width = static_cast<int>(params.inputWidth);
    image.height = static_cast<int>(params.inputHeight);
    image.pixels.resize(static_cast<size_t>(params.inputWidth) * params.inputHeight);

    const uint8_t* data = static_cast<const uint8_t*>(params.inputPixels);
    const bool displayBuffer = params.inputType == RenderInputType::DisplayBuffer;

    std::atomic<bool> unsupported{false};
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        if (unsupported.load(std::memory_order_acquire)) return;
        for (size_t i = first; i < last; ++i) {
            if (!decodeBufferPixel(data + i * pixelBytes, rgba16, pixelBytes, displayBuffer, image.pixels[i])) {
                unsupported.store(true, std::memory_order_release);
                return;
            }
        }
    });
    if (unsupported.load(std::memory_order_acquire)) {
        return RenderStatus::Unsupported;
    }

    if (space) *space = params.inputColorSpace;
    if (isLinear) *isLinear = params.inputIsLinear;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::loadBufferImageROI(
    const RenderParams& params,
    const RoiSubRect& rect,
    ImageData& image,
    ColorSpace* space,
    bool* isLinear
) {
    size_t pixelBytes = 0;
    bool rgba16 = false;
    const auto valid = validateBufferInputParams(params, pixelBytes, rgba16);
    if (valid != RenderStatus::Ok) return valid;
    if (rect.empty() || rect.x0 < 0 || rect.y0 < 0 ||
        rect.x1 > static_cast<int>(params.inputWidth) || rect.y1 > static_cast<int>(params.inputHeight)) {
        return RenderStatus::InvalidArgument;
    }

    const int rw = rect.width();
    const int rh = rect.height();
    image.width = rw;
    image.height = rh;
    image.pixels.resize(static_cast<size_t>(rw) * rh);

    const uint8_t* data = static_cast<const uint8_t*>(params.inputPixels);
    const bool displayBuffer = params.inputType == RenderInputType::DisplayBuffer;
    const size_t fullWidth = static_cast<size_t>(params.inputWidth);

    std::atomic<bool> unsupported{false};
    parallelRowRanges(rh, rw, [&](int firstRow, int lastRow) {
        if (unsupported.load(std::memory_order_acquire)) return;
        for (int y = firstRow; y < lastRow; ++y) {
            const size_t srcRow = (static_cast<size_t>(rect.y0 + y) * fullWidth + static_cast<size_t>(rect.x0)) * pixelBytes;
            RGB* dst = image.pixels.data() + static_cast<size_t>(y) * rw;
            for (int x = 0; x < rw; ++x) {
                if (!decodeBufferPixel(data + srcRow + static_cast<size_t>(x) * pixelBytes,
                        rgba16, pixelBytes, displayBuffer, dst[x])) {
                    unsupported.store(true, std::memory_order_release);
                    return;
                }
            }
        }
    });
    if (unsupported.load(std::memory_order_acquire)) {
        return RenderStatus::Unsupported;
    }

    if (space) *space = params.inputColorSpace;
    if (isLinear) *isLinear = params.inputIsLinear;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::loadBufferImageDownsampled(
    const RenderParams& params,
    uint32_t maxLongEdge,
    ImageData& image,
    ColorSpace* space,
    bool* isLinear
) {
    size_t pixelBytes = 0;
    bool rgba16 = false;
    const auto valid = validateBufferInputParams(params, pixelBytes, rgba16);
    if (valid != RenderStatus::Ok) return valid;

    const uint32_t srcW = params.inputWidth;
    const uint32_t srcH = params.inputHeight;
    const uint32_t longest = std::max(srcW, srcH);
    if (maxLongEdge == 0 || longest <= maxLongEdge) {
        return loadBufferImage(params, image, space, isLinear);
    }

    const double scale = double(maxLongEdge) / double(longest);
    const int dstW = std::max(1, int(std::lround(srcW * scale)));
    const int dstH = std::max(1, int(std::lround(srcH * scale)));
    image.width = dstW;
    image.height = dstH;
    image.pixels.resize(static_cast<size_t>(dstW) * dstH);

    const uint8_t* data = static_cast<const uint8_t*>(params.inputPixels);
    const bool displayBuffer = params.inputType == RenderInputType::DisplayBuffer;

    std::atomic<bool> unsupported{false};
    if (usesBasicV5Controls(params.processingVersion)) {
        std::vector<AreaSpan1D> xSpans(static_cast<size_t>(dstW));
        for (int x = 0; x < dstW; ++x) xSpans[size_t(x)] = computeAreaSpan1D(x, int(srcW), dstW);
        std::vector<AreaSpan1D> ySpans(static_cast<size_t>(dstH));
        for (int y = 0; y < dstH; ++y) ySpans[size_t(y)] = computeAreaSpan1D(y, int(srcH), dstH);
        parallelRowRanges(dstH, dstW, [&](int firstRow, int lastRow) {
            if (unsupported.load(std::memory_order_acquire)) return;
            std::vector<RGB> rowBuf(static_cast<size_t>(dstW));
            int cachedY = -1;
            auto loadRow = [&](int sy) -> bool {
                if (sy == cachedY) return true;
                for (int x = 0; x < dstW; ++x) {
                    const AreaSpan1D& sp = xSpans[size_t(x)];
                    float rr = 0.0f, gg = 0.0f, bb = 0.0f;
                    for (int ix = sp.begin; ix < sp.end; ++ix) {
                        RGB p;
                        if (!decodeBufferPixel(data + (size_t(sy) * srcW + size_t(ix)) * pixelBytes, rgba16, pixelBytes, displayBuffer, p)) {
                            unsupported.store(true, std::memory_order_release);
                            return false;
                        }
                        const float wx = (sp.end - sp.begin == 1) ? 1.0f : (ix == sp.begin ? sp.wFirst : (ix == sp.end - 1 ? sp.wLast : 1.0f));
                        rr += p.r * wx; gg += p.g * wx; bb += p.b * wx;
                    }
                    rowBuf[size_t(x)] = {rr * sp.invSum, gg * sp.invSum, bb * sp.invSum};
                }
                cachedY = sy;
                return true;
            };
            for (int y = firstRow; y < lastRow; ++y) {
                const AreaSpan1D& ys = ySpans[size_t(y)];
                RGB* outRow = image.pixels.data() + size_t(y) * size_t(dstW);
                std::fill_n(outRow, dstW, RGB{0.0f, 0.0f, 0.0f});
                for (int iy = ys.begin; iy < ys.end; ++iy) {
                    if (!loadRow(iy)) return;
                    const float wy = (ys.end - ys.begin == 1) ? 1.0f : (iy == ys.begin ? ys.wFirst : (iy == ys.end - 1 ? ys.wLast : 1.0f));
                    for (int x = 0; x < dstW; ++x) {
                        outRow[x].r += rowBuf[size_t(x)].r * wy;
                        outRow[x].g += rowBuf[size_t(x)].g * wy;
                        outRow[x].b += rowBuf[size_t(x)].b * wy;
                    }
                }
                for (int x = 0; x < dstW; ++x) {
                    outRow[x].r *= ys.invSum; outRow[x].g *= ys.invSum; outRow[x].b *= ys.invSum;
                }
            }
        });
    } else {
        parallelRowRanges(dstH, dstW, [&](int firstRow, int lastRow) {
            if (unsupported.load(std::memory_order_acquire)) return;
            for (int y = firstRow; y < lastRow; ++y) {
                const double sy = std::clamp((double(y) + 0.5) * double(srcH) / dstH - 0.5, 0.0, double(srcH - 1));
                const int y0 = int(std::floor(sy));
                const int y1 = std::min(int(srcH) - 1, y0 + 1);
                const float wy = float(sy - y0);
                for (int x = 0; x < dstW; ++x) {
                    const double sx = std::clamp((double(x) + 0.5) * double(srcW) / dstW - 0.5, 0.0, double(srcW - 1));
                    const int x0 = int(std::floor(sx));
                    const int x1 = std::min(int(srcW) - 1, x0 + 1);
                    const float wx = float(sx - x0);
                    RGB p00, p10, p01, p11;
                    if (!decodeBufferPixel(data + (size_t(y0) * srcW + size_t(x0)) * pixelBytes, rgba16, pixelBytes, displayBuffer, p00) ||
                        !decodeBufferPixel(data + (size_t(y0) * srcW + size_t(x1)) * pixelBytes, rgba16, pixelBytes, displayBuffer, p10) ||
                        !decodeBufferPixel(data + (size_t(y1) * srcW + size_t(x0)) * pixelBytes, rgba16, pixelBytes, displayBuffer, p01) ||
                        !decodeBufferPixel(data + (size_t(y1) * srcW + size_t(x1)) * pixelBytes, rgba16, pixelBytes, displayBuffer, p11)) {
                        unsupported.store(true, std::memory_order_release);
                        return;
                    }
                    auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
                    const RGB top{lerp(p00.r, p10.r, wx), lerp(p00.g, p10.g, wx), lerp(p00.b, p10.b, wx)};
                    const RGB bot{lerp(p01.r, p11.r, wx), lerp(p01.g, p11.g, wx), lerp(p01.b, p11.b, wx)};
                    image.at(x, y) = {lerp(top.r, bot.r, wy), lerp(top.g, bot.g, wy), lerp(top.b, bot.b, wy)};
                }
            }
        });
    }
    if (unsupported.load(std::memory_order_acquire)) {
        return RenderStatus::Unsupported;
    }

    if (space) *space = params.inputColorSpace;
    if (isLinear) *isLinear = params.inputIsLinear;
    return RenderStatus::Ok;
}

ImageData Pipeline::extractImageSubRect(const RGB* pixels, int width, int height, const RoiSubRect& rect) {
    if (!pixels || width <= 0 || height <= 0 || rect.empty() ||
        rect.x0 < 0 || rect.y0 < 0 || rect.x1 > width || rect.y1 > height) {
        return {};
    }
    const int rw = rect.width();
    const int rh = rect.height();
    ImageData out(rw, rh);
    parallelRowRanges(rh, rw, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const RGB* src = pixels + static_cast<size_t>(rect.y0 + y) * width + rect.x0;
            RGB* dst = out.pixels.data() + static_cast<size_t>(y) * rw;
            std::copy_n(src, rw, dst);
        }
    });
    return out;
}

ImageData Pipeline::extractImageSubRect(const ImageData& source, const RoiSubRect& rect) {
    if (source.width <= 0 || source.height <= 0 ||
        source.pixels.size() < static_cast<size_t>(source.width) * static_cast<size_t>(source.height)) {
        return {};
    }
    return extractImageSubRect(source.pixels.data(), source.width, source.height, rect);
}

RenderStatus Pipeline::writeOutputFile(const RenderParams& params, const ImageData& image) {
    if (params.outputPath.empty()) {
        return RenderStatus::InvalidArgument;
    }

    if (params.outputFormat == RenderOutputFormat::TIFF) {
        TiffWriteOptions tiffOpts;
        tiffOpts.compression = params.tiffCompression;
        tiffOpts.colorSpace = params.exportColorSpace;
        tiffOpts.includeLocation = params.includeLocation;
        tiffOpts.includeSerialNumbers = params.includeSerialNumbers;
        if (!params.inputPath.empty()) {
#ifdef _WIN32
            tiffOpts.metadataSourcePath = std::filesystem::u8path(params.inputPath);
#else
            tiffOpts.metadataSourcePath = std::filesystem::path(params.inputPath);
#endif
        }
#ifdef _WIN32
        const std::filesystem::path outPath = std::filesystem::u8path(params.outputPath);
#else
        const std::filesystem::path outPath = std::filesystem::path(params.outputPath);
#endif
        const TiffWriteStatus st = writeTiff16FromImageData(outPath, image, tiffOpts);
        switch (st) {
            case TiffWriteStatus::Ok: return RenderStatus::Ok;
            case TiffWriteStatus::Cancelled: return RenderStatus::Cancelled;
            case TiffWriteStatus::OutOfMemory: return RenderStatus::OutOfMemory;
            case TiffWriteStatus::Unsupported: return RenderStatus::Unsupported;
            case TiffWriteStatus::InvalidArgument: return RenderStatus::InvalidArgument;
            case TiffWriteStatus::PreCommitRejected:
            case TiffWriteStatus::IoError:
            default: return RenderStatus::IoError;
        }
    }

    OutputFormat format = OutputFormat::JPEG;
    if (params.outputFormat == RenderOutputFormat::PNG) {
        format = OutputFormat::PNG;
    } else if (params.outputFormat == RenderOutputFormat::DNG) {
        format = OutputFormat::DNG;
    }

    int quality = static_cast<int>(params.jpegQuality);
    if (quality <= 0 || quality > 100) {
        quality = 95;
    }

    ErrorCode result = ImageEncoder::saveImage(image, params.outputPath, format, quality, params.exportColorSpace);
    return mapErrorCode(result);
}

RenderStatus Pipeline::writeOutputBuffer(
    const RenderParams& params,
    const ImageData& image,
    OwnedPixelBuffer* outBuffer
) {
    if (!outBuffer) {
        return RenderStatus::InvalidArgument;
    }

    uint32_t channels = params.outputFormat == RenderOutputFormat::RGBA8 ? 4 : 3;
    size_t stride = static_cast<size_t>(image.width) * channels;
    size_t total = stride * static_cast<size_t>(image.height);
    try {
        admitSdrMemory(sdrFrameBytes(
            image.width > 0 ? static_cast<uint64_t>(image.width) : 0u,
            image.height > 0 ? static_cast<uint64_t>(image.height) : 0u,
            static_cast<uint64_t>(channels)));
    } catch (const hdr::Error&) {
        return RenderStatus::OutOfMemory;
    }

    std::unique_ptr<void, decltype(&std::free)> buffer(std::malloc(total), std::free);
    if (!buffer) {
        return RenderStatus::OutOfMemory;
    }

    uint8_t* dst = static_cast<uint8_t*>(buffer.get());
    parallelRowRanges(image.height, image.width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            for (int x = 0; x < image.width; ++x) {
                const RGB& pixel = image.at(x, y);
                size_t offset = static_cast<size_t>(y) * stride + static_cast<size_t>(x) * channels;
                dst[offset] = quantizeFloatToUint8Dithered(pixel.r, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                dst[offset + 1] = quantizeFloatToUint8Dithered(pixel.g, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                dst[offset + 2] = quantizeFloatToUint8Dithered(pixel.b, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                if (channels == 4) {
                    dst[offset + 3] = 255;
                }
            }
        }
    });

    outBuffer->data = buffer.release();
    outBuffer->sizeBytes = total;
    outBuffer->width = static_cast<uint32_t>(image.width);
    outBuffer->height = static_cast<uint32_t>(image.height);
    outBuffer->strideBytes = static_cast<uint32_t>(stride);
    outBuffer->format = (channels == 4) ? PixelBufferFormat::RGBA8 : PixelBufferFormat::RGB8;

    return RenderStatus::Ok;
}

RenderStatus Pipeline::finishOutput(
    const RenderParams& params,
    ImageData& image,
    OwnedPixelBuffer* outBuffer,
    uint32_t nativeWidth,
    uint32_t nativeHeight,
    MigrationFrame* migrationFrame,
    ImageData* outImage,
    bool gpuAppliedGeometry,
    bool gpuAppliedOutputSharpening,
    bool gpuWroteDirectBuffer
) {
    if (params.intent != RenderIntent::Preview ||
        (params.outputTarget != RenderOutputTarget::Buffer &&
         params.outputTarget != RenderOutputTarget::GpuSurface)) {
        viewportCache_->clearRoiCaches();
        clearViewportRawCache();
        if (fieldCaches_) {
            fieldCaches_->localMaskCache.reset();
            fieldCaches_->waveletCache.clearRoi();
        }
        if (!state_->retainCachesAcrossExactRender) {
            if (rawCache_->rawCache.byteSize() > WaveletRenderCache::defaultPreviewBudget) {
                rawCache_->rawCache.reset();
                rawCache_->resetProcessorAndWbValidity();
                if (fieldCaches_) fieldCaches_->lastSourceIdentityKey = 0;
            }
            if (fieldCaches_) fieldCaches_->spotHealCache.reset();
            if (runtime_) runtime_->releaseGpuSourceCaches();
            releaseWorkspaces();
        }
    }
    if (!gpuAppliedGeometry && !gpuWroteDirectBuffer) {
        const auto status = finishGeometry(params, image, nativeWidth, nativeHeight);
        if (status != RenderStatus::Ok) return status;
        if (state_->geometry.active()) fieldCaches_->lastBackend = RenderBackend::Cpu;
    }
    if (migrationFrame) {
        *migrationFrame = captureMigrationFrame(image, migrationFrame->retainNativePixels, migrationFrame->validationReference);
        return RenderStatus::Ok;
    }
    if (!gpuAppliedOutputSharpening && !gpuWroteDirectBuffer && params.outputFormat != RenderOutputFormat::DNG) {
        applyOutputSharpening(image, params.outputSharpening,
            usesSceneGamutCompression(params.processingVersion), params.exportColorSpace);
    }
    if (!gpuWroteDirectBuffer && params.outputFormat != RenderOutputFormat::DNG) {
        applyTargetEncodeFromWorkingSrgb(image, params.exportColorSpace);
    }
    if (outImage) {
        *outImage = image;
    }
    if (params.outputTarget == RenderOutputTarget::Buffer && !outBuffer && outImage) {
        fieldCaches_->geometryWidth = nativeWidth;
        fieldCaches_->geometryHeight = nativeHeight;
        return RenderStatus::Ok;
    }
    if (gpuWroteDirectBuffer) {
        fieldCaches_->geometryWidth = nativeWidth;
        fieldCaches_->geometryHeight = nativeHeight;
        return RenderStatus::Ok;
    }
    const auto written = params.outputTarget == RenderOutputTarget::File
        ? writeOutputFile(params, image)
        : writeOutputBuffer(params, image, outBuffer);
    if (written == RenderStatus::Ok) {
        fieldCaches_->geometryWidth = nativeWidth;
        fieldCaches_->geometryHeight = nativeHeight;
    }
    return written;
}

std::string Pipeline::buildFullResBasicToneFieldCacheKey(
    uint64_t sourceIdentityKey, const RenderParams& local, const PipelineEditState& editState,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& wb, float exposure,
    const CameraCalibrationOptions& cal, bool fieldAfterCal,
    int canvasW, int canvasH, float varianceEps, bool unrollLuma,
    bool& outScaleable, RGB& outBuildWb, float& outScalarExposure
) const {
    const float wbScale = (wb.g > 0.0f && std::isfinite(wb.g)) ? wb.g : 1.0f;
    const RGB unitWB(wb.r / wbScale, wb.g / wbScale, wb.b / wbScale);
    const float scalarExposure = exposure * wbScale;
    const bool nonLinearDisplayExp = local.displayV5ExpWb.active;
    const bool scaleable = !unrollLuma && !fieldAfterCal && !nonLinearDisplayExp &&
        std::isfinite(scalarExposure) && scalarExposure > 0.0f;
    outScaleable = scaleable;
    outScalarExposure = scalarExposure;
    outBuildWb = nonLinearDisplayExp ? RGB(1.0f, 1.0f, 1.0f)
        : (scaleable ? unitWB : RGB(exposure * wb.r, exposure * wb.g, exposure * wb.b));
    if (sourceIdentityKey == 0ULL) return {};

    std::string key = "full:" + std::to_string(sourceIdentityKey) +
        ":" + std::to_string(canvasW) + "x" + std::to_string(canvasH) +
        ":u:" + (unrollLuma ? "1" : "0") +
        ":dv5e:" + std::to_string(local.displayV5ExpWb.hash());
    auto appendFloatBits = [&](float value) {
        const float canonical = (value == 0.0f) ? 0.0f : value;
        uint32_t bits = 0;
        std::memcpy(&bits, &canonical, sizeof(bits));
        key.push_back(':');
        key += std::to_string(bits);
    };
    appendFloatBits(varianceEps);
    for (const auto& row : toSrgb) {
        for (float v : row) appendFloatBits(v);
    }
    appendFloatBits(outBuildWb.r);
    appendFloatBits(outBuildWb.g);
    appendFloatBits(outBuildWb.b);
    if (fieldAfterCal && cal.active()) {
        key += ":cal1";
        appendFloatBits(cal.shadowTint);
        appendFloatBits(cal.redHue);
        appendFloatBits(cal.redSaturation);
        appendFloatBits(cal.greenHue);
        appendFloatBits(cal.greenSaturation);
        appendFloatBits(cal.blueHue);
        appendFloatBits(cal.blueSaturation);
    } else {
        key += ":cal0";
    }
    if (local.inputType == RenderInputType::DisplayBuffer && editState.hasDisplayLensMetadata) {
        key += ":dlens:";
        key += editState.lensCorrection.active() ? "1" : "0";
        key += editState.lensCorrection.distortion ? "1" : "0";
        key += editState.lensCorrection.vignetting ? "1" : "0";
        key += editState.lensCorrection.tca ? "1" : "0";
        key += editState.lensCorrection.autoCrop ? "1" : "0";
        key.push_back(':');
        key += editState.lensCorrection.profileID;
        key.push_back(':');
        key += editState.displayLensMetadata.cameraMake;
        key.push_back(':');
        key += editState.displayLensMetadata.cameraModel;
        key.push_back(':');
        key += editState.displayLensMetadata.lensMake;
        key.push_back(':');
        key += editState.displayLensMetadata.lensModel;
        appendFloatBits(editState.displayLensMetadata.focalLength);
        appendFloatBits(editState.displayLensMetadata.aperture);
        appendFloatBits(editState.displayLensMetadata.cropFactor);
        key += editState.displayLensMetadata.embeddedGeometry ? ":1:" : ":0:";
        key += std::to_string(editState.displayLensOrientation);
    } else {
        key += ":dlens0";
    }
    return key;
}

RenderStatus Pipeline::buildFullResBasicToneFieldForRoi(
    uint64_t sourceIdentityKey, const RenderParams& local, ColorSpace rawColorSpace,
    const ImageData& fullDisplayImage, const RGB& wb, float exposure, bool displayInput,
    int canvasW, int canvasH, std::shared_ptr<const BasicToneV3Field>& outField
) const {
    const float varianceEps = basicToneFieldVarianceEps(local.processingVersion);
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(local.processingVersion, !displayInput);
    const bool fieldAfterCal = local.inputType == RenderInputType::DisplayBuffer && local.calibration.active();
    const ColorSpace srcSpace = (local.inputType == RenderInputType::Raw || !fullDisplayImage.pixels.empty())
        ? rawColorSpace
        : local.inputColorSpace;
    const auto toSrgb = local.hasCustomToSrgb
        ? local.customToSrgb
        : ColorConverter::getConversionMatrix(srcSpace, ColorSpace::sRGB);

    bool scaleable = false;
    RGB buildWb{1.0f, 1.0f, 1.0f};
    float scalarExposure = 1.0f;
    const std::string cacheKey = buildFullResBasicToneFieldCacheKey(
        sourceIdentityKey, local, *state_, toSrgb, wb, exposure, local.calibration, fieldAfterCal,
        canvasW, canvasH, varianceEps, unrollLuma, scaleable, buildWb, scalarExposure);

    auto& cache = fieldCaches_->basicToneFieldCache;
    if (!cacheKey.empty() && cache.baseKey == cacheKey && cache.baseField) {
        outField = scaleable
            ? resolveBasicToneFieldDerivedExposure(cache, scalarExposure)
            : cache.baseField;
        return RenderStatus::Ok;
    }

    struct RoiBasicFieldPostCtx {
        const DisplayV5ExposureWbParams* dv5 = nullptr;
        PreparedCameraCalibration cal{};
        bool applyCal = false;
    };
    RoiBasicFieldPostCtx postCtx{
        local.displayV5ExpWb.active ? &local.displayV5ExpWb : nullptr,
        fieldAfterCal ? prepareCameraCalibration(local.calibration) : PreparedCameraCalibration{},
        false
    };
    postCtx.applyCal = fieldAfterCal && postCtx.cal.active;
    const bool needPost = local.displayV5ExpWb.active || postCtx.applyCal;
    auto applyPost = [](const RGB& p, const void* ctx) -> RGB {
        const auto& c = *static_cast<const RoiBasicFieldPostCtx*>(ctx);
        RGB r = c.dv5 ? applyDisplayV5ExposureWb(p, *c.dv5) : p;
        if (c.applyCal) r = applyCameraCalibrationPixel(r, c.cal);
        return r;
    };

    std::shared_ptr<BasicToneV3Field> computed;
    if (local.inputType == RenderInputType::Raw && !rawCache_->rawCache.empty()) {
        computed = std::make_shared<BasicToneV3Field>(buildBasicToneV3Field(
            rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height,
            toSrgb, buildWb, needPost ? +applyPost : nullptr, &postCtx,
            canvasW, canvasH, varianceEps, unrollLuma));
    } else {
        ImageData loaded;
        const ImageData* src = &fullDisplayImage;
        if (fullDisplayImage.pixels.empty()) {
            ColorSpace loadedSpace = srcSpace;
            bool srcLinear = false;
            ++fieldCaches_->basicToneFieldFullLoadCount;
            RenderStatus st = loadBufferImage(local, loaded, &loadedSpace, &srcLinear);
            if (st != RenderStatus::Ok) return st;
            st = ensureLinear(loaded, loadedSpace, &srcLinear);
            if (st != RenderStatus::Ok) return st;
            src = &loaded;
        }
        computed = std::make_shared<BasicToneV3Field>(buildBasicToneV3Field(
            src->pixels.data(), src->width, src->height,
            toSrgb, buildWb, needPost ? +applyPost : nullptr, &postCtx,
            canvasW, canvasH, varianceEps, unrollLuma));
    }
    ++fieldCaches_->basicToneFieldBuildCount;

    if (!cacheKey.empty()) {
        cache.baseKey = cacheKey;
        cache.baseField = computed;
        cache.baseQuantiles = computed->guideQuantiles;
        cache.hasDerivedExposure = false;
        cache.derivedExposureBits = 0;
        cache.derivedField.reset();
        outField = scaleable ? resolveBasicToneFieldDerivedExposure(cache, scalarExposure) : cache.baseField;
    } else {
        outField = std::move(computed);
    }
    return RenderStatus::Ok;
}

}
