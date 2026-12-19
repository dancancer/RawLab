#include "pipeline/sdr/pipeline.h"
#include "domain/geometry/display_lens_correction.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/effects/photo_spot_heal.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "base/hdr_sdr_bridge.h"
#include "pipeline/sdr/pipeline_state.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"
#include "base/processing_cancellation.h"
#include "codecs/raw/white_balance.h"
#include "sony2fuji/sony2fuji.h"

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "backends/ai/ai_session.h"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <utility>

namespace sony2fuji {

RenderStatus Pipeline::createHslProbe(
    const RenderParams& params,
    uint64_t sourceRevision,
    uint64_t requestRevision,
    HslProbeData& outProbe
) {
    if (params.outputTarget != RenderOutputTarget::Buffer) {
        return RenderStatus::InvalidArgument;
    }
    // 分析明确使用 CPU；不改写 gpu_config（避免来回失效 wavelet 缓存），且已发布渲染元信息不泄漏。
    struct Restore {
        PipelineFieldCaches& caches;
        RenderBackend backend;
        uint32_t width;
        uint32_t height;
        UnsupportedReason unsupportedReason;
        GpuFallbackReason gpuFallbackReason;
        GpuExecutionReport gpuExecution;
        std::string gpuErrorDetail;
        ~Restore() {
            caches.lastBackend = backend;
            caches.geometryWidth = width;
            caches.geometryHeight = height;
            caches.unsupportedReason = unsupportedReason;
            caches.gpuFallbackReason = gpuFallbackReason;
            caches.gpuExecution = gpuExecution;
            caches.gpuErrorDetail = std::move(gpuErrorDetail);
        }
    } restore{*fieldCaches_, fieldCaches_->lastBackend, fieldCaches_->geometryWidth, fieldCaches_->geometryHeight,
              fieldCaches_->unsupportedReason, fieldCaches_->gpuFallbackReason, fieldCaches_->gpuExecution,
              fieldCaches_->gpuErrorDetail};

    try {
        beginAiOperation("hsl_probe");
        // 探针只接受缓冲区目标，因此始终处于可取消范围内。
        ProcessingCancellationScope scope(fieldCaches_->cancellation);
        HslProbeData probe;
        OwnedPixelBuffer unused{};
        const auto status = processImpl(params, &unused, &probe.image);
        if (status != RenderStatus::Ok) return status;
        probe.sourceRevision = sourceRevision;
        probe.requestRevision = requestRevision;
        probe.quality = params.intent == RenderIntent::Preview
            ? HslProbeQuality::PreviewCpu
            : HslProbeQuality::ExactCpu;
        outProbe = std::move(probe);
        return RenderStatus::Ok;
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const std::bad_alloc& error) {
        return recordAiError(RenderStatus::OutOfMemory, error.what());
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    } catch (const ai::NotReady& error) {
        return recordAiError(RenderStatus::AiNotReady, error.what());
    } catch (const ai::Unsupported& error) {
        return recordAiError(RenderStatus::Unsupported, error.what());
#endif
    } catch (const std::exception& error) {
        return recordAiError(RenderStatus::ProcessingError, error.what());
    } catch (...) {
        return recordAiError(RenderStatus::ProcessingError, "Unknown native AI failure");
    }
}

RenderStatus Pipeline::estimateAutoExposure(const RenderParams& params, float& outExposureEv) {
    fieldCaches_->x3fError.clear();
    fieldCaches_->unsupportedReason = UnsupportedReason::None;
    fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
    fieldCaches_->gpuErrorDetail.clear();
    if (params.wbMode < RenderWhiteBalanceMode::Camera || params.wbMode > RenderWhiteBalanceMode::Relative) {
        return RenderStatus::InvalidArgument;
    }
    if (params.inputType == RenderInputType::Buffer &&
        params.inputColorSpace != ColorSpace::sRGB &&
        params.inputColorSpace != ColorSpace::FujiFilm_FGamut &&
        params.inputColorSpace != ColorSpace::SonyNative &&
        params.inputColorSpace != ColorSpace::ACEScg &&
        params.inputColorSpace != ColorSpace::AdobeRGB) {
        return RenderStatus::InvalidArgument;
    }
    auto local = params;
    local.outputTarget = RenderOutputTarget::Buffer;
    local.intent = RenderIntent::Final;
    const auto valid = validateRenderParams(local, true);
    if (valid != RenderStatus::Ok) return valid;
    if (local.inputType == RenderInputType::DisplayBuffer &&
        local.wbMode == RenderWhiteBalanceMode::Camera &&
        local.temperature == 6500.0f &&
        local.tint == 0.0f &&
        state_->rasterRelativeWbActive) {
        local.wbMode = RenderWhiteBalanceMode::Relative;
        local.temperature = state_->rasterRelativeTemp;
        local.tint = state_->rasterRelativeTint;
    }

    try {
        beginAiOperation("auto_exposure");
        ImageData image;
        ColorSpace space = ColorSpace::sRGB;
        bool linear = false;
        const bool raw = local.inputType == RenderInputType::Raw;
        auto status = raw ? loadRawImage(local, image, &space, &linear, false)
                          : loadBufferImage(local, image, &space, &linear);
        if (status != RenderStatus::Ok) return status;
        status = ensureLinear(image, space, &linear);
        if (status != RenderStatus::Ok) return status;
        if (space == ColorSpace::SonyNative) return RenderStatus::Unsupported;
        RGB wb(1, 1, 1);
        if (local.wbMode == RenderWhiteBalanceMode::Relative) {
            wb = hdrRelativeWhiteBalance(local.temperature, local.tint);
        } else if (local.wbMode != RenderWhiteBalanceMode::Temperature || (raw && rawCache_->rawDisplayReferred)) {
            const auto reference = whiteBalanceForTempTint(6500.0f, 0.0f);
            const auto selected = whiteBalanceForTempTint(local.temperature, local.tint);
            wb = RGB(
                reference.r / std::max(selected.r, 1e-4f),
                reference.g / std::max(selected.g, 1e-4f),
                reference.b / std::max(selected.b, 1e-4f)
            );
            wb.r /= wb.g;
            wb.b /= wb.g;
            wb.g = 1.0f;
        }
        if ((!raw || rawCache_->rawDisplayReferred) && local.wbMode == RenderWhiteBalanceMode::Custom) {
            wb.r *= local.wbMul[0] / local.wbMul[1];
            wb.b *= local.wbMul[2] / local.wbMul[1];
        }
        float ev = 0.0f;
        const bool ok = raw
            ? sony2fuji::estimateAutoExposure(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, space, wb, ev)
            : sony2fuji::estimateAutoExposure(image, space, wb, ev);
        if (!ok) {
            return RenderStatus::Unsupported;
        }
        outExposureEv = ev;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc& error) {
        return recordAiError(RenderStatus::OutOfMemory, error.what());
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    } catch (const ai::NotReady& error) {
        return recordAiError(RenderStatus::AiNotReady, error.what());
    } catch (const ai::Unsupported& error) {
        return recordAiError(RenderStatus::Unsupported, error.what());
#endif
    } catch (const std::exception& error) {
        return recordAiError(RenderStatus::ProcessingError, error.what());
    } catch (...) {
        return recordAiError(RenderStatus::ProcessingError, "Unknown native AI failure");
    }
}

RenderStatus Pipeline::migrateProcessing(const RenderParams& params, ProcessingMigrationResult& outResult) const {
    outResult = {};
    fieldCaches_->unsupportedReason = UnsupportedReason::None;
    fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
    fieldCaches_->gpuErrorDetail.clear();
    if (gpuConfig_.mode == GpuMode::Force || aiEnabled()) {
        if (gpuConfig_.mode == GpuMode::Force && !aiEnabled()) {
            fieldCaches_->unsupportedReason = UnsupportedReason::ForceGpu;
        }
        return RenderStatus::Unsupported;
    }
    const MigrationParameters initial{
        params.exposureEV, params.contrast, params.highlights, params.shadows, params.saturation,
        state_->toneControls.blackPoint, state_->toneControls.whitePoint, state_->toneControls.vibrance,
        state_->atmosphere.clarity, state_->atmosphere.dehaze
    };
    if (!validMigrationParameters(initial)) return RenderStatus::Unsupported;

    try {
        ProcessingCancellationScope scope(fieldCaches_->cancellation);
        checkProcessingCancellation();
        // 只复制配置，不共享会变化的 RAW、降噪、GPU 或去朦胧缓存。
        Pipeline worker;
        worker.copyConfigurationFrom(*this);
        auto local = params;
        local.outputTarget = RenderOutputTarget::Buffer;
        local.outputFormat = RenderOutputFormat::RGB8;
        local.outputPath.clear();
        local.targetWidth = 0;
        local.targetHeight = 0;

        auto stamp = [](const std::string& path) -> std::string {
            if (path.empty()) return std::string();
            const auto file = std::filesystem::u8path(path);
            return std::filesystem::canonical(file).u8string() + ':' +
                std::to_string(std::filesystem::file_size(file)) + ':' +
                std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(
                    std::filesystem::last_write_time(file).time_since_epoch()).count());
        };
        const auto inputStamp = local.inputType == RenderInputType::Raw ? stamp(local.inputPath) : std::string();
        const auto lookStamp = stamp(local.lutPath);
        if (sony2fuji::usesLegacySonyCrop(state_->processingVersion) &&
            local.inputType == RenderInputType::Raw && !local.inputPath.empty()) {
            bool framingChanged = false;
            const auto status = RAWProcessor::sonyFramingChanged(local.inputPath, framingChanged);
            if (status != ErrorCode::Success) return mapErrorCode(status);
            // A color fit cannot change the reference frame of a saved crop.
            if (framingChanged) return RenderStatus::Unsupported;
        }
        uint32_t evaluations = 0;
        auto render = [&](const MigrationParameters& values, ProcessingVersion version, bool exact,
                          const MigrationFrame* reference = nullptr) {
            checkProcessingCancellation();
            worker.state_->processingVersion = version;
            worker.state_->waveletDenoise.processingVersion = version;
            worker.gpuConfig_.mode = exact ? gpuConfig_.mode : GpuMode::Off;
            worker.viewportCache_->interactivePreview = false;
            worker.viewportCache_->viewportPreview = !exact;
            local.intent = exact ? RenderIntent::Final : RenderIntent::Preview;
            local.sizeMode = exact ? RenderSizeMode::Native : RenderSizeMode::LimitLongEdge;
            local.longEdge = exact ? 0 : 384;
            local.previewLongEdge = 0;
            local.exposureEV = values[0];
            local.contrast = values[1];
            local.highlights = values[2];
            local.shadows = values[3];
            local.saturation = values[4];
            worker.state_->toneControls = {values[5], values[6], values[7]};
            worker.state_->atmosphere = {values[8], values[9], state_->atmosphere.texture};
            MigrationFrame frame;
            frame.retainNativePixels = exact;
            frame.validationReference = reference;
            OwnedPixelBuffer unused{};
            const auto status = worker.processImpl(local, &unused, nullptr, nullptr, &frame);
            if (status != RenderStatus::Ok) throw status;
            ++evaluations;
            return frame;
        };
        auto fitted = initial;
        MigrationQuality quality;
        auto disposition = MigrationDisposition::Unchanged;
        // 迁移目标固定为 v3，直到客户端切换到 v4；已用 v3 基础调节的 v3/v4 不换算也不降级。
        const bool migrates = !usesBasicV3Controls(state_->processingVersion);
        if (migrates) {
            const auto reference = render(initial, state_->processingVersion, false);
            fitted = fitMigrationParameters(initial, reference, [&](const auto& values) {
                return render(values, ProcessingVersion::BasicV3, false);
            });
            // 低清搜索仅产生候选。验收重新处理完整源图，包含原尺寸局部细节。
            const auto exactReference = render(initial, state_->processingVersion, true);
            quality = migrationQuality(exactReference,
                render(fitted, ProcessingVersion::BasicV3, true, &exactReference));
            disposition = quality.accepted() ? MigrationDisposition::Accepted : MigrationDisposition::Rejected;
        }
        if ((local.inputType == RenderInputType::Raw && stamp(local.inputPath) != inputStamp) ||
            stamp(local.lutPath) != lookStamp) {
            return RenderStatus::Cancelled;
        }
        checkProcessingCancellation();
        outResult = {
            static_cast<int32_t>(state_->processingVersion),
            migrates ? 3 : static_cast<int32_t>(state_->processingVersion),
            disposition,
            evaluations,
            fitted,
            quality
        };
        return RenderStatus::Ok;
    } catch (RenderStatus status) {
        return status;
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::filesystem::filesystem_error&) {
        return RenderStatus::IoError;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

namespace {

struct ProbeWindow {
    int x0 = 0, x1 = -1, y0 = 0, y1 = -1, stepX = 1, stepY = 1;
};

// 吸管窗口按调用方请求输出尺寸下的像素计：缩小预览上的一个像素对应全分辨率里的一整块，两个方向各按各的比例。
// 目标输出尺寸按全分辨率（含几何变换后的原生尺寸）计算，再换算到当前采样缓存的像素尺度，
// 这样半尺寸交互 RAW 代理在 Native / LimitLongEdge / 高倍率 FitLongEdge 下不会把窗口放大两倍，
// 同时不改变常规 FitLongEdge 或全尺寸缓存的行为。
// 每个方向最多取 kMaxSamplesPerAxis 个点，目标尺寸极小时也不会同步遍历整张图。
ProbeWindow probeWindow(const RenderParams& request, int half, int cx, int cy,
                        int width, int height, int nativeWidth, int nativeHeight) {
    constexpr int64_t kMaxSamplesPerAxis = 128;
    double scaleX = 1.0, scaleY = 1.0;
    const int refWidth = std::max(width, nativeWidth);
    const int refHeight = std::max(height, nativeHeight);
    uint32_t targetWidth = 0, targetHeight = 0;
    if (computeTargetSize(request, static_cast<uint32_t>(refWidth), static_cast<uint32_t>(refHeight),
                          &targetWidth, &targetHeight) == RenderStatus::Ok && targetWidth > 0 && targetHeight > 0) {
        scaleX = double(width) / std::min<double>(targetWidth, refWidth);
        scaleY = double(height) / std::min<double>(targetHeight, refHeight);
    }
    auto axis = [&](double scale, int center, int extent, int& first, int& last, int& step) {
        // 半径可能大于图像边长（如 5x5 窗口遇到 1 像素宽），先取下限再按边长封顶，不能交给上下限颠倒的 clamp。
        const auto reach = static_cast<int64_t>(std::min(std::max(0.0, std::floor((half + 0.5) * scale)), double(extent)));
        first = static_cast<int>(std::max<int64_t>(0, int64_t(center) - reach));
        last = static_cast<int>(std::min<int64_t>(int64_t(extent) - 1, int64_t(center) + reach));
        const int64_t span = int64_t(last) - first + 1;
        step = static_cast<int>(std::max<int64_t>(1, (span + kMaxSamplesPerAxis - 1) / kMaxSamplesPerAxis));
    };
    ProbeWindow window;
    axis(scaleX, cx, width, window.x0, window.x1, window.stepX);
    axis(scaleY, cy, height, window.y0, window.y1, window.stepY);
    return window;
}

} // namespace

RenderStatus Pipeline::sampleWbProbe(
    const RenderParams& params,
    const WbProbeQuery& query,
    WbProbeResult& outResult
) {
    outResult = {};
    if (query.windowSize != 0 && query.windowSize != 1 && query.windowSize != 3 && query.windowSize != 5) {
        return RenderStatus::InvalidArgument;
    }
    RenderParams local = params;
    local.outputTarget = RenderOutputTarget::Buffer;
    local.outputPath.clear();
    // 取样范围按调用方真正的输出尺寸算；下面改成 Preview 只为复用预览 RAW 缓存。
    const RenderParams sizing = local;
    local.intent = RenderIntent::Preview;
    const RenderStatus valid = validateRenderParams(local, true);
    if (valid != RenderStatus::Ok) {
        return valid;
    }
    if (!std::isfinite(query.normX) || !std::isfinite(query.normY) ||
        query.normX < 0.0f || query.normX > 1.0f ||
        query.normY < 0.0f || query.normY > 1.0f) {
        outResult.availability = WbProbeAvailability::Outside;
        return RenderStatus::Ok;
    }
    if (local.inputType == RenderInputType::Buffer) {
        outResult.availability = WbProbeAvailability::Unavailable;
        return RenderStatus::Ok;
    }
    try {
        const int windowSize = query.windowSize == 0 ? 3 : static_cast<int>(query.windowSize);
        const int half = windowSize / 2;

        if (local.inputType == RenderInputType::Raw) {
            if (isNormalX3f(local.inputPath.c_str(), state_->x3fMode)) {
                outResult.availability = WbProbeAvailability::Unavailable;
                return RenderStatus::Ok;
            }
            const RenderStatus loadStatus = loadRawForWbProbe(local);
            if (loadStatus != RenderStatus::Ok) {
                return loadStatus;
            }
            if (!rawCache_->hasCachedRawWb || !rawCache_->cachedRawWb.available() || rawCache_->rawCache.empty()) {
                outResult.availability = WbProbeAvailability::Unavailable;
                return RenderStatus::Ok;
            }
            const auto outSize = geometryOutputSize(rawCache_->rawCache.width, rawCache_->rawCache.height, state_->geometry);
            const int outW = outSize.first;
            const int outH = outSize.second;
            if (outW <= 0 || outH <= 0) {
                outResult.availability = WbProbeAvailability::Unavailable;
                return RenderStatus::Ok;
            }
            const auto sampler = makeGeometrySampler(rawCache_->rawCache.width, rawCache_->rawCache.height, state_->geometry);
            const auto reader = [&](int sx, int sy) { return rawCache_->rawCache.at(sx, sy); };
            const int cx = static_cast<int>(std::lround(double(query.normX) * (outW - 1)));
            const int cy = static_cast<int>(std::lround(double(query.normY) * (outH - 1)));
            const int nativeRawW = rawCache_->rawNativeSize.first > 0 ? rawCache_->rawNativeSize.first : rawCache_->rawCache.width;
            const int nativeRawH = rawCache_->rawNativeSize.second > 0 ? rawCache_->rawNativeSize.second : rawCache_->rawCache.height;
            const auto nativeOutSize = geometryOutputSize(nativeRawW, nativeRawH, state_->geometry);
            const auto window = probeWindow(sizing, half, cx, cy, outW, outH, nativeOutSize.first, nativeOutSize.second);
            const auto adobeToSrgb = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
            const float invBaseline = 1.0f / std::exp2(rawCache_->cachedBaselineEv);

            double sumR = 0.0, sumG = 0.0, sumB = 0.0;
            for (int64_t row = window.y0; row <= window.y1; row += window.stepY) {
                const int py = static_cast<int>(row);
                for (int64_t col = window.x0; col <= window.x1; col += window.stepX) {
                    const int px = static_cast<int>(col);
                    const RGB adobe = sampler(px, py, reader);
                    RGB srgb = ColorConverter::applyMatrix(adobe, adobeToSrgb);
                    srgb.r *= invBaseline;
                    srgb.g *= invBaseline;
                    srgb.b *= invBaseline;
                    if (!std::isfinite(srgb.r) || !std::isfinite(srgb.g) || !std::isfinite(srgb.b) ||
                        std::max({srgb.r, srgb.g, srgb.b}) >= 0.98f) {
                        ++outResult.rejectedOverexposedCount;
                        continue;
                    }
                    sumR += srgb.r;
                    sumG += srgb.g;
                    sumB += srgb.b;
                    ++outResult.validPixelCount;
                }
            }
            if (outResult.validPixelCount == 0) {
                outResult.availability = WbProbeAvailability::Overexposed;
                return RenderStatus::Ok;
            }
            const double count = static_cast<double>(outResult.validPixelCount);
            const RGB mean(static_cast<float>(sumR / count), static_cast<float>(sumG / count), static_cast<float>(sumB / count));
            outResult.sampledRgb = {mean.r, mean.g, mean.b};

            ColorConverter::Matrix3x3 invRgbCam{};
            try {
                invRgbCam = ColorConverter::invertMatrix(rawCache_->cachedRgbCam);
            } catch (...) {
                outResult.availability = WbProbeAvailability::Unavailable;
                return RenderStatus::Ok;
            }
            const RGB camWb = ColorConverter::applyMatrix(mean, invRgbCam);
            const double camRaw[3] = {
                std::max(1e-6, static_cast<double>(camWb.r) / rawCache_->cachedWbUsed[0]),
                std::max(1e-6, static_cast<double>(camWb.g) / rawCache_->cachedWbUsed[1]),
                std::max(1e-6, static_cast<double>(camWb.b) / rawCache_->cachedWbUsed[2])
            };
            const std::array<double, 3> neutral = {
                camRaw[0] / camRaw[1],
                1.0,
                camRaw[2] / camRaw[1]
            };
            TemperatureTint solved{};
            if (!rawCache_->cachedRawWb.solveTemperatureTint(neutral, solved)) {
                outResult.availability = WbProbeAvailability::Unavailable;
                return RenderStatus::Ok;
            }
            outResult.temperature = static_cast<float>(std::clamp(solved.temperature, 2000.0, 50000.0));
            outResult.tint = static_cast<float>(std::clamp(solved.tint, -150.0, 150.0));
            outResult.wbMul = {
                static_cast<float>(camRaw[1] / camRaw[0]),
                1.0f,
                static_cast<float>(camRaw[1] / camRaw[2])
            };
            outResult.availability = WbProbeAvailability::Available;
            return RenderStatus::Ok;
        }

        // DisplayBuffer (SDR raster)
        ImageData image;
        ColorSpace space = ColorSpace::sRGB;
        bool isLinear = false;
        RenderStatus status = loadBufferImage(local, image, &space, &isLinear);
        if (status != RenderStatus::Ok) return status;
        status = ensureLinear(image, space, &isLinear);
        if (status != RenderStatus::Ok) return status;
        if (state_->hasDisplayLensMetadata) {
            ensureLensDatabase();
            (void)applyDisplayLensCorrection(image, state_->lensDatabase,
                state_->displayLensMetadata, state_->lensCorrection, state_->displayLensOrientation);
        }
        const auto outSize = geometryOutputSize(image.width, image.height, state_->geometry);
        const int outW = outSize.first;
        const int outH = outSize.second;
        if (outW <= 0 || outH <= 0) {
            outResult.availability = WbProbeAvailability::Unavailable;
            return RenderStatus::Ok;
        }
        const auto sampler = makeGeometrySampler(image.width, image.height, state_->geometry);
        const auto reader = [&](int sx, int sy) { return image.at(sx, sy); };
        const int cx = static_cast<int>(std::lround(double(query.normX) * (outW - 1)));
        const int cy = static_cast<int>(std::lround(double(query.normY) * (outH - 1)));
        const auto window = probeWindow(sizing, half, cx, cy, outW, outH, outW, outH);

        double sumR = 0.0, sumG = 0.0, sumB = 0.0;
        for (int64_t row = window.y0; row <= window.y1; row += window.stepY) {
            const int py = static_cast<int>(row);
            for (int64_t col = window.x0; col <= window.x1; col += window.stepX) {
                const int px = static_cast<int>(col);
                const RGB srgb = sampler(px, py, reader);
                if (!std::isfinite(srgb.r) || !std::isfinite(srgb.g) || !std::isfinite(srgb.b) ||
                    std::max({srgb.r, srgb.g, srgb.b}) >= 0.98f) {
                    ++outResult.rejectedOverexposedCount;
                    continue;
                }
                sumR += srgb.r;
                sumG += srgb.g;
                sumB += srgb.b;
                ++outResult.validPixelCount;
            }
        }
        if (outResult.validPixelCount == 0) {
            outResult.availability = WbProbeAvailability::Overexposed;
            return RenderStatus::Ok;
        }
        const double count = static_cast<double>(outResult.validPixelCount);
        const RGB mean(static_cast<float>(sumR / count), static_cast<float>(sumG / count), static_cast<float>(sumB / count));
        outResult.sampledRgb = {mean.r, mean.g, mean.b};

        constexpr double eps = 1e-5;
        const double r = std::max<double>(mean.r, eps);
        const double g = std::max<double>(mean.g, eps);
        const double b = std::max<double>(mean.b, eps);
        const double m = std::clamp(std::log2(b / r), -2.25, 0.87);
        const double temp = std::clamp(6500.0 / (1.0 - m), 2000.0, 50000.0);
        const double tint = std::clamp(600.0 * std::log2(g / std::sqrt(r * b)), -150.0, 150.0);
        const RGB gain = hdrRelativeWhiteBalance(static_cast<float>(temp), static_cast<float>(tint));
        outResult.temperature = static_cast<float>(temp);
        outResult.tint = static_cast<float>(tint);
        outResult.wbMul = {gain.r / gain.g, 1.0f, gain.b / gain.g};
        outResult.availability = WbProbeAvailability::Available;
        return RenderStatus::Ok;
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::renderMaskOverlayWithOptions(
    const RenderExecutionOptions& options,
    const MaskOverlayOptions& overlayOptions,
    const MaskOverlayBaseView* baseImage,
    OwnedPixelBuffer& outOverlay
) {
    outOverlay.reset();
    if (options.outputTarget != RenderOutputTarget::Buffer) {
        return RenderStatus::InvalidArgument;
    }
    if (!overlayOptions.applyGeometry && options.viewportRoi.enabled) {
        return RenderStatus::InvalidArgument;
    }
    if (!std::isfinite(overlayOptions.opacity) || overlayOptions.opacity < 0.0f || overlayOptions.opacity > 1.0f ||
        !std::isfinite(overlayOptions.tintR) || overlayOptions.tintR < 0.0f || overlayOptions.tintR > 1.0f ||
        !std::isfinite(overlayOptions.tintG) || overlayOptions.tintG < 0.0f || overlayOptions.tintG > 1.0f ||
        !std::isfinite(overlayOptions.tintB) || overlayOptions.tintB < 0.0f || overlayOptions.tintB > 1.0f) {
        return RenderStatus::InvalidArgument;
    }

    CanonicalEditState committed{};
    if (!requireSdrCommittedState(committed)) {
        return RenderStatus::InvalidArgument;
    }

    PipelineEditState stateSnap{};
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        stateSnap = *state_;
    }

    if (!stateSnap.localMasks.valid()) {
        return RenderStatus::InvalidArgument;
    }
    if (overlayOptions.layerId != nullptr && *overlayOptions.layerId != '\0') {
        const std::string targetId(overlayOptions.layerId);
        const bool found = std::any_of(stateSnap.localMasks.layers.begin(), stateSnap.localMasks.layers.end(),
            [&](const LocalMaskLayer& l) { return l.id == targetId; });
        if (!found) {
            return RenderStatus::InvalidArgument;
        }
    } else if (overlayOptions.layerIndex != -1) {
        if (overlayOptions.layerIndex < 0 ||
            static_cast<size_t>(overlayOptions.layerIndex) >= stateSnap.localMasks.layers.size()) {
            return RenderStatus::InvalidArgument;
        }
    }

    struct Restore {
        PipelineFieldCaches& caches;
        PipelineViewportCache& viewport;
        RenderBackend backend;
        uint32_t width;
        uint32_t height;
        UnsupportedReason unsupportedReason;
        GpuFallbackReason gpuFallbackReason;
        GpuExecutionReport gpuExecution;
        std::string gpuErrorDetail;
        std::string x3fError;
        bool lastRenderRendered;
        bool lastRenderWasRaw;
        bool lastRenderWasNormalX3f;
        LensCorrectionReport lensReport;
        LensCorrectionReport rawLensReport;
        ViewportRoiResult roiResult;
        ~Restore() {
            caches.lastBackend = backend;
            caches.geometryWidth = width;
            caches.geometryHeight = height;
            caches.unsupportedReason = unsupportedReason;
            caches.gpuFallbackReason = gpuFallbackReason;
            caches.gpuExecution = gpuExecution;
            caches.gpuErrorDetail = std::move(gpuErrorDetail);
            caches.x3fError = std::move(x3fError);
            caches.lastRenderRendered = lastRenderRendered;
            caches.lastRenderWasRaw = lastRenderWasRaw;
            caches.lastRenderWasNormalX3f = lastRenderWasNormalX3f;
            caches.lensReport = lensReport;
            caches.rawLensReport = rawLensReport;
            viewport.viewportRoiResult = roiResult;
        }
    } restore{*fieldCaches_, *viewportCache_, fieldCaches_->lastBackend,
              fieldCaches_->geometryWidth, fieldCaches_->geometryHeight,
              fieldCaches_->unsupportedReason, fieldCaches_->gpuFallbackReason,
              fieldCaches_->gpuExecution,
              fieldCaches_->gpuErrorDetail, fieldCaches_->x3fError,
              fieldCaches_->lastRenderRendered, fieldCaches_->lastRenderWasRaw,
              fieldCaches_->lastRenderWasNormalX3f,
              fieldCaches_->lensReport, fieldCaches_->rawLensReport,
              viewportCache_->viewportRoiResult};

    try {
        ProcessingCancellationScope cancelScope(fieldCaches_->cancellation);

        RenderParams local{};
        const RenderStatus paramStatus = prepareStatefulParams(options, nullptr, local, true);
        if (paramStatus != RenderStatus::Ok) {
            return paramStatus;
        }
        if (local.outputTarget != RenderOutputTarget::Buffer) {
            return RenderStatus::InvalidArgument;
        }
        const RenderStatus validParams = validateRenderParams(local, true);
        if (validParams != RenderStatus::Ok) {
            return validParams;
        }

        const bool displayInput = local.inputType == RenderInputType::DisplayBuffer ||
            (local.inputType == RenderInputType::Raw && isNormalX3f(local.inputPath.c_str(), stateSnap.x3fMode));
        const bool normalX3f = local.inputType == RenderInputType::Raw &&
            isNormalX3f(local.inputPath.c_str(), stateSnap.x3fMode);
        if (normalX3f && (stateSnap.rawNoiseReduction != 0 || stateSnap.lensCorrection.active())) {
            return RenderStatus::Unsupported;
        }

        RGB wb{1.0f, 1.0f, 1.0f};
        float exposure = std::pow(2.0f, local.exposureEV) * local.brightness;
        if (local.wbMode == RenderWhiteBalanceMode::Relative) {
            wb = hdrRelativeWhiteBalance(local.temperature, local.tint);
        } else if (local.wbMode != RenderWhiteBalanceMode::Temperature || displayInput) {
            const auto reference = whiteBalanceForTempTint(6500.0f, 0.0f);
            const auto selected = whiteBalanceForTempTint(local.temperature, local.tint);
            wb = RGB(
                reference.r / std::max(selected.r, 1e-4f),
                reference.g / std::max(selected.g, 1e-4f),
                reference.b / std::max(selected.b, 1e-4f)
            );
            wb.r /= wb.g;
            wb.b /= wb.g;
            wb.g = 1.0f;
        }

        const BasicToneV3 basicTone{-local.highlights, local.shadows};
        const bool basicV3 = usesBasicV3Controls(stateSnap.processingVersion);
        const bool basicToneActive = basicV3 && basicTone.active();
        const GeometryOptions& geom = stateSnap.geometry;
        const bool geometryActive = overlayOptions.applyGeometry && geom.active();

        ImageData srcFullImage;
        bool hasFullSource = false;
        ColorSpace rawColorSpace = ColorSpace::AdobeRGB;
        bool rawIsLinear = true;
        ColorConverter::Matrix3x3 rawToSrgb = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
        int canvasW = 0;
        int canvasH = 0;
        float analogFocal35mm = 0.0f;

        if (local.inputType == RenderInputType::Raw) {
            if (local.inputPath.empty()) return RenderStatus::InvalidArgument;
            std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
            const bool keysOk = buildRawCacheWbKeys(local, baseSourceKey, fileKey, wbBaseKey, previewExposureKey);
            bool usedCachedRaw = false;
            if (keysOk && !rawCache_->rawCache.empty() && rawCache_->processorKey == fileKey &&
                !rawCache_->rawDisplayReferred && rawCache_->rawCacheWbValid &&
                rawCache_->rawCacheWbBaseKey == wbBaseKey &&
                rawCache_->rawNativeSize.first > 0 && rawCache_->rawNativeSize.second > 0 &&
                rawCache_->rawCache.width == rawCache_->rawNativeSize.first &&
                rawCache_->rawCache.height == rawCache_->rawNativeSize.second) {
                canvasW = rawCache_->rawNativeSize.first;
                canvasH = rawCache_->rawNativeSize.second;
                rawColorSpace = ColorSpace::AdobeRGB;
                rawIsLinear = true;
                rawToSrgb = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
                if (local.wbMode != RenderWhiteBalanceMode::Camera && local.wbMode != RenderWhiteBalanceMode::Auto &&
                    rawCache_->rawProcessor) {
                    float targetMul[3]{};
                    bool hasTarget = false;
                    if (local.wbMode == RenderWhiteBalanceMode::Temperature) {
                        hasTarget = rawCache_->rawProcessor->computeTemperatureWhiteBalanceMultipliers(
                            local.temperature, local.tint, targetMul);
                    } else if (local.wbMode == RenderWhiteBalanceMode::Custom &&
                               std::isfinite(local.wbMul[0]) && local.wbMul[0] > 0.0f &&
                               std::isfinite(local.wbMul[1]) && local.wbMul[1] > 0.0f &&
                               std::isfinite(local.wbMul[2]) && local.wbMul[2] > 0.0f) {
                        targetMul[0] = local.wbMul[0] / local.wbMul[1];
                        targetMul[1] = 1.0f;
                        targetMul[2] = local.wbMul[2] / local.wbMul[1];
                        hasTarget = true;
                    }
                    if (hasTarget) {
                        float ratio[3]{};
                        bool validRatio = true;
                        for (int c = 0; c < 3; ++c) {
                            const float denom = rawCache_->rawCacheAppliedWbMul[c];
                            if (!(denom > 0.0f) || !std::isfinite(targetMul[c]) || !(targetMul[c] > 0.0f)) {
                                validRatio = false;
                                break;
                            }
                            ratio[c] = targetMul[c] / denom;
                        }
                        if (validRatio) {
                            ColorConverter::Matrix3x3 M;
                            for (int r = 0; r < 3; ++r)
                                for (int c = 0; c < 3; ++c)
                                    M[r][c] = rawCache_->rawCacheCamToSrgb[r][c];
                            const auto M_inv = ColorConverter::invertMatrix(M);
                            const ColorConverter::Matrix3x3 D{{
                                {ratio[0], 0.0f, 0.0f},
                                {0.0f, ratio[1], 0.0f},
                                {0.0f, 0.0f, ratio[2]}
                            }};
                            const auto W = ColorConverter::multiplyMatrices(M, ColorConverter::multiplyMatrices(D, M_inv));
                            const auto B = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
                            const auto T = ColorConverter::multiplyMatrices(W, B);
                            bool finiteT = true;
                            for (const auto& row : T)
                                for (float v : row)
                                    if (!std::isfinite(v)) finiteT = false;
                            if (finiteT) {
                                rawToSrgb = T;
                                usedCachedRaw = true;
                            }
                        }
                    }
                } else if (local.wbMode == RenderWhiteBalanceMode::Camera) {
                    usedCachedRaw = true;
                }
                if (usedCachedRaw) analogFocal35mm = rawCache_->rawFocal35mm;
            }
            if (!usedCachedRaw) {
                // Decode RAW read-only without mutating rawCache_.
                RAWProcessor localProc(sony2fuji::usesLegacySonyCrop(stateSnap.processingVersion));
                const auto loaded = localProc.loadFile(local.inputPath, stateSnap.x3fMode);
                if (loaded != ErrorCode::Success) return mapErrorCode(loaded);
                RAWProcessOptions wbOpts = rawWhiteBalanceOptions(local);
                wbOpts.halfSize = false;
                wbOpts.outputLinear = true;
                wbOpts.outputAdobe = true;
                const auto dec = localProc.process(wbOpts, srcFullImage);
                if (dec != ErrorCode::Success) return mapErrorCode(dec);
                if (localProc.isDisplayReferred()) {
                    rawColorSpace = ColorSpace::sRGB;
                    rawIsLinear = false;
                } else {
                    rawColorSpace = ColorSpace::AdobeRGB;
                    rawIsLinear = true;
                }
                const RenderStatus linSt = ensureLinear(srcFullImage, rawColorSpace, &rawIsLinear);
                if (linSt != RenderStatus::Ok) return linSt;
                rawToSrgb = ColorConverter::getConversionMatrix(rawColorSpace, ColorSpace::sRGB);
                canvasW = srcFullImage.width;
                canvasH = srcFullImage.height;
                hasFullSource = true;
                analogFocal35mm = localProc.getFocalLength35mm();
            }
        } else {
            // Read-only buffer / DisplayBuffer load: NEVER evict rawCache_ or viewportRawCache.
            ColorSpace bufSpace = ColorSpace::sRGB;
            bool bufLinear = false;
            const RenderStatus loadSt = loadBufferImage(local, srcFullImage, &bufSpace, &bufLinear);
            if (loadSt != RenderStatus::Ok) return loadSt;
            const RenderStatus linSt = ensureLinear(srcFullImage, bufSpace, &bufLinear);
            if (linSt != RenderStatus::Ok) return linSt;
            if (local.inputType == RenderInputType::DisplayBuffer && stateSnap.hasDisplayLensMetadata) {
                ensureLensDatabase();
                (void)applyDisplayLensCorrection(srcFullImage, stateSnap.lensDatabase,
                    stateSnap.displayLensMetadata, stateSnap.lensCorrection, stateSnap.displayLensOrientation);
            }
            if (bufSpace == ColorSpace::SonyNative) return RenderStatus::Unsupported;
            rawColorSpace = bufSpace;
            rawIsLinear = bufLinear;
            rawToSrgb = ColorConverter::getConversionMatrix(rawColorSpace, ColorSpace::sRGB);
            canvasW = srcFullImage.width;
            canvasH = srcFullImage.height;
            hasFullSource = true;
            analogFocal35mm = stateSnap.displayFocal35mm();
        }

        if (canvasW <= 0 || canvasH <= 0) {
            return RenderStatus::ProcessingError;
        }

        uint32_t outW = 0u;
        uint32_t outH = 0u;
        OutputRoiPlan roiPlan{};
        if (options.viewportRoi.enabled) {
            const auto outNat = geometryOutputSize(canvasW, canvasH, geom);
            if (outNat.first <= 0 || outNat.second <= 0) return RenderStatus::InvalidArgument;
            roiPlan = computeOutputRoiPlan(
                outNat.first, outNat.second,
                options.viewportRoi.normX0, options.viewportRoi.normY0,
                options.viewportRoi.normX1, options.viewportRoi.normY1,
                options.viewportRoi.maxOutputLongEdge);
            if (!roiPlan.valid()) return RenderStatus::InvalidArgument;
            outW = static_cast<uint32_t>(roiPlan.outputWidth);
            outH = static_cast<uint32_t>(roiPlan.outputHeight);
        } else {
            const auto outNat = overlayOptions.applyGeometry
                ? geometryOutputSize(canvasW, canvasH, geom)
                : std::pair<int, int>{canvasW, canvasH};
            if (outNat.first <= 0 || outNat.second <= 0) return RenderStatus::InvalidArgument;
            const RenderStatus szSt = computeTargetSize(
                local, static_cast<uint32_t>(outNat.first), static_cast<uint32_t>(outNat.second), &outW, &outH);
            if (szSt != RenderStatus::Ok) return szSt;
        }
        if (outW == 0u || outH == 0u || exceedsOutputPixelCap(outW, outH)) {
            return RenderStatus::InvalidArgument;
        }
        if (baseImage != nullptr) {
            if (baseImage->width != outW || baseImage->height != outH) {
                return RenderStatus::InvalidArgument;
            }
        }

        const SpotHealOptions& spotHeal = stateSnap.spotHeal;
        const bool spotHealActive = spotHeal.active();
        bool spotHealHasAuto = false;
        if (spotHealActive) {
            for (const auto& item : spotHeal.items) {
                if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
                    spotHealHasAuto = true;
                    break;
                }
            }
        }
        const RGB expWB(exposure * wb.r, exposure * wb.g, exposure * wb.b);
        const AnalogOptions analog = analogOptionsForRender(stateSnap.analog);

        auto runStages1to4 = [&](ImageData& work, int aW, int aH, const SubRectMap& roiMap,
                                 const BasicToneV3Field* preBasicField,
                                 BasicToneV3Field* outBasicField = nullptr,
                                 const std::vector<ResolvedSpotHealItem>* resolvedSpotHeal = nullptr,
                                 const SpotHealAuxPatchSet* spotHealAuxPatches = nullptr,
                                 std::vector<ResolvedSpotHealItem>* resolvedSpotHealOut = nullptr) -> RenderStatus {
            const PreparedCameraCalibration prepCal = prepareCameraCalibration(stateSnap.cameraCalibration);
            BasicToneV3Field ownBasicField;
            const BasicToneV3Field* activeBasic =
                (preBasicField != nullptr && !preBasicField->empty()) ? preBasicField : nullptr;
            const bool fieldAfterCal = local.inputType == RenderInputType::DisplayBuffer;
            const bool deferBasicForSpotHeal = spotHealActive;
            if (basicToneActive && !activeBasic && !fieldAfterCal && !deferBasicForSpotHeal) {
                ownBasicField = buildBasicToneV3Field(work, rawToSrgb, expWB, aW, aH);
                activeBasic = &ownBasicField;
                if (outBasicField != nullptr) {
                    *outBasicField = ownBasicField;
                }
            }
            for (size_t i = 0; i < work.pixels.size(); ++i) {
                RGB p = ColorConverter::applyMatrix(work.pixels[i], rawToSrgb);
                p.r *= expWB.r;
                p.g *= expWB.g;
                p.b *= expWB.b;
                if (!spotHealActive && prepCal.active) {
                    p = applyCameraCalibrationPixel(p, prepCal);
                }
                work.pixels[i] = p;
            }
            if (spotHealActive) {
                const bool unboundedHeal = usesSceneGamutCompression(local.processingVersion);
                if (resolvedSpotHealOut != nullptr) {
                    resolveSpotHealSources(work, spotHeal, roiMap, *resolvedSpotHealOut);
                    applySpotHeal(work, spotHeal, roiMap, resolvedSpotHealOut, spotHealAuxPatches, unboundedHeal);
                } else {
                    applySpotHeal(work, spotHeal, roiMap, resolvedSpotHeal, spotHealAuxPatches, unboundedHeal);
                }
            }
            if (basicToneActive && !activeBasic && deferBasicForSpotHeal && !fieldAfterCal) {
                ownBasicField = buildBasicToneV3Field(work, aW, aH);
                activeBasic = &ownBasicField;
                if (outBasicField != nullptr) {
                    *outBasicField = ownBasicField;
                }
            }
            if (spotHealActive && prepCal.active) {
                for (size_t i = 0; i < work.pixels.size(); ++i) {
                    work.pixels[i] = applyCameraCalibrationPixel(work.pixels[i], prepCal);
                }
            }
            if (basicToneActive && fieldAfterCal && !activeBasic) {
                ownBasicField = buildBasicToneV3Field(work, aW, aH);
                activeBasic = &ownBasicField;
                if (outBasicField != nullptr) {
                    *outBasicField = ownBasicField;
                }
            }
            if (basicToneActive && activeBasic && !activeBasic->empty()) {
                applyBasicToneV3WithField(work, basicTone, *activeBasic, roiMap);
            }
            // 与真实管线同序：Hook 1（物理柔光镜）在去紫边和局部蒙版之前；Hook 2 在 Stage 4 之后，叠层不需要。
            if (analog.diffusionEnabled) {
                const RenderStatus diffStatus = runAnalogDiffusionCpu(
                    work, analog, aW, aH, roiMap, analogFocal35mm, displayInput, RAWLAB_ANALOG_PURPOSE_PREVIEW);
                if (diffStatus != RenderStatus::Ok) return diffStatus;
            }
            if (stateSnap.defringe.active()) {
                applyDefringe(work, stateSnap.defringe);
            }
            return RenderStatus::Ok;
        };

        std::vector<float> outWeights(static_cast<size_t>(outW) * static_cast<size_t>(outH), 0.0f);
        if (options.viewportRoi.enabled) {
            int halo = stateSnap.defringe.active() ? 4 : 2;
            if (spotHealActive) {
                const float refDimCanvas = static_cast<float>(std::max(1, std::max(canvasW, canvasH)));
                int spotHalo = 0;
                for (const auto& item : spotHeal.items) {
                    if (!item.active()) continue;
                    const float rPx = std::max(1.0f, item.radius * refDimCanvas);
                    const int rBg = static_cast<int>(std::ceil(std::clamp(1.5f * rPx, 6.0f, 64.0f)));
                    spotHalo = std::max(spotHalo, rBg + 4);
                }
                halo += spotHalo;
            }
            halo += computeLocalMaskRoiHalo(stateSnap.localMasks, canvasW, canvasH);
            RoiSubRect srcRect = computeGeometrySourceBounds(
                canvasW, canvasH, geom, roiPlan.ox0, roiPlan.oy0, roiPlan.ox1, roiPlan.oy1, halo);
            if (srcRect.empty()) return RenderStatus::InvalidArgument;

            std::vector<ResolvedSpotHealItem> resolvedSpotHeal;
            if (spotHealActive && !spotHealHasAuto) {
                resolveSpotHealSources(ImageData{}, spotHeal, SubRectMap{}, resolvedSpotHeal);
            }

            const bool localMasksNeedGuide = stateSnap.localMasks.needsGuide(/*forOverlay=*/true);
            const bool needGuide = basicToneActive || localMasksNeedGuide || (spotHealActive && spotHealHasAuto);
            BasicToneV3Field guideBasicField;
            LocalMaskPreparedAnchors guideAnchors;
            if (needGuide) {
                const int longest = std::max(canvasW, canvasH);
                const double gs = longest > 1024 ? (1024.0 / double(longest)) : 1.0;
                const uint32_t gW = std::max(1u, static_cast<uint32_t>(std::lround(canvasW * gs)));
                const uint32_t gH = std::max(1u, static_cast<uint32_t>(std::lround(canvasH * gs)));
                ImageData guideImg = hasFullSource
                    ? resizeBilinear(srcFullImage, gW, gH)
                    : resizeBilinear(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, gW, gH);
                const RenderStatus guideStatus = runStages1to4(guideImg, canvasW, canvasH, SubRectMap{}, nullptr,
                    basicToneActive ? &guideBasicField : nullptr,
                    (spotHealActive && !spotHealHasAuto) ? &resolvedSpotHeal : nullptr,
                    nullptr,
                    (spotHealActive && spotHealHasAuto) ? &resolvedSpotHeal : nullptr);
                if (guideStatus != RenderStatus::Ok) return guideStatus;
                if (localMasksNeedGuide) {
                    guideAnchors = prepareLocalMaskAnchors(
                        guideImg, stateSnap.localMasks, nullptr, /*includeInactiveAdjustments=*/true);
                }
            }

            SpotHealAuxPatchSet auxPatchSet;
            if (spotHealActive && resolvedSpotHeal.size() == spotHeal.items.size()) {
                const float refDimCanvas = static_cast<float>(std::max(1, std::max(canvasW, canvasH)));
                auto rectsOverlap = [](const RoiSubRect& a, const RoiSubRect& b) noexcept {
                    return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
                };
                auto rectContains = [](const RoiSubRect& outer, const RoiSubRect& inner) noexcept {
                    return inner.x0 >= outer.x0 && inner.y0 >= outer.y0 && inner.x1 <= outer.x1 && inner.y1 <= outer.y1;
                };
                auto itemNormBounds = [](const SpotHealItem& item, float& minU, float& maxU, float& minV, float& maxV) {
                    minU = maxU = item.target.x;
                    minV = maxV = item.target.y;
                    if (item.shape == SpotHealShape::Stroke && !item.points.empty()) {
                        minU = maxU = item.points[0].x;
                        minV = maxV = item.points[0].y;
                        for (const auto& pt : item.points) {
                            minU = std::min(minU, pt.x);
                            maxU = std::max(maxU, pt.x);
                            minV = std::min(minV, pt.y);
                            maxV = std::max(maxV, pt.y);
                        }
                    }
                };
                auto itemTargetRect = [&](const SpotHealItem& item, int extraPad) -> RoiSubRect {
                    float minU = 0.0f, maxU = 0.0f, minV = 0.0f, maxV = 0.0f;
                    itemNormBounds(item, minU, maxU, minV, maxV);
                    const int pad = static_cast<int>(std::ceil(std::max(1.0f, item.radius * refDimCanvas))) + extraPad;
                    RoiSubRect r;
                    r.x0 = std::max(0, static_cast<int>(std::floor(minU * canvasW)) - pad);
                    r.y0 = std::max(0, static_cast<int>(std::floor(minV * canvasH)) - pad);
                    r.x1 = std::min(canvasW, static_cast<int>(std::ceil(maxU * canvasW)) + pad);
                    r.y1 = std::min(canvasH, static_cast<int>(std::ceil(maxV * canvasH)) + pad);
                    return r;
                };
                auto itemSourceRect = [&](const SpotHealItem& item, const ResolvedSpotHealItem& res) -> RoiSubRect {
                    float minU = 0.0f, maxU = 0.0f, minV = 0.0f, maxV = 0.0f;
                    itemNormBounds(item, minU, maxU, minV, maxV);
                    const float rPx = std::max(1.0f, item.radius * refDimCanvas);
                    const float rBg = std::clamp(1.5f * rPx, 6.0f, 64.0f);
                    const int padNative = static_cast<int>(std::ceil(rPx + rBg)) + 4;
                    const float sMinU = std::clamp(minU + res.du, 0.0f, 1.0f);
                    const float sMaxU = std::clamp(maxU + res.du, 0.0f, 1.0f);
                    const float sMinV = std::clamp(minV + res.dv, 0.0f, 1.0f);
                    const float sMaxV = std::clamp(maxV + res.dv, 0.0f, 1.0f);
                    RoiSubRect r;
                    r.x0 = std::max(0, static_cast<int>(std::floor(sMinU * canvasW)) - padNative);
                    r.y0 = std::max(0, static_cast<int>(std::floor(sMinV * canvasH)) - padNative);
                    r.x1 = std::min(canvasW, static_cast<int>(std::ceil(sMaxU * canvasW)) + padNative);
                    r.y1 = std::min(canvasH, static_cast<int>(std::ceil(sMaxV * canvasH)) + padNative);
                    return r;
                };

                for (size_t i = 0; i < spotHeal.items.size(); ++i) {
                    const auto& item = spotHeal.items[i];
                    const auto& res = resolvedSpotHeal[i];
                    if (!item.active() || !res.active) continue;
                    const RoiSubRect tRect = itemTargetRect(item, 4);
                    if (tRect.empty() || !rectsOverlap(tRect, srcRect)) continue;
                    const RoiSubRect sRect = itemSourceRect(item, res);
                    if (sRect.empty() || rectContains(srcRect, sRect)) continue;
                    const RoiSubRect merged{
                        std::min(srcRect.x0, sRect.x0),
                        std::min(srcRect.y0, sRect.y0),
                        std::max(srcRect.x1, sRect.x1),
                        std::max(srcRect.y1, sRect.y1)
                    };
                    const int expandW = merged.width() - srcRect.width();
                    const int expandH = merged.height() - srcRect.height();
                    const uint64_t mergedPixels = static_cast<uint64_t>(merged.width()) * static_cast<uint64_t>(merged.height());
                    if (expandW <= 512 && expandH <= 512 && mergedPixels <= 6000000ULL) {
                        srcRect = merged;
                    }
                }

                auto extractPreparedPatch = [&](const RoiSubRect& patchRect, ImageData& outPatch) -> RenderStatus {
                    outPatch = hasFullSource
                        ? extractImageSubRect(srcFullImage, patchRect)
                        : extractImageSubRect(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, patchRect);
                    if (outPatch.width <= 0 || outPatch.height <= 0) return RenderStatus::ProcessingError;
                    for (auto& px : outPatch.pixels) {
                        RGB p = ColorConverter::applyMatrix(px, rawToSrgb);
                        p.r *= expWB.r;
                        p.g *= expWB.g;
                        p.b *= expWB.b;
                        px = p;
                    }
                    return RenderStatus::Ok;
                };

                auto buildPatchForItem = [&](auto& self, size_t itemIdx, const RoiSubRect& patchRect, int depth, SpotHealAuxPatch& outAux) -> RenderStatus {
                    ImageData patchImg;
                    RenderStatus pStatus = extractPreparedPatch(patchRect, patchImg);
                    if (pStatus != RenderStatus::Ok) return pStatus;

                    if (depth < 8 && itemIdx > 0) {
                        SpotHealOptions priorOpts;
                        std::vector<ResolvedSpotHealItem> priorResolved;
                        SpotHealAuxPatchSet nestedAux;
                        for (size_t j = 0; j < itemIdx; ++j) {
                            const auto& prevItem = spotHeal.items[j];
                            const auto& prevRes = resolvedSpotHeal[j];
                            if (!prevItem.active() || !prevRes.active) continue;
                            const RoiSubRect prevT = itemTargetRect(prevItem, 4);
                            if (prevT.empty() || !rectsOverlap(prevT, patchRect)) continue;
                            if (rectContains(srcRect, prevT)) continue;
                            const RoiSubRect prevS = itemSourceRect(prevItem, prevRes);
                            if (!prevS.empty() && !rectContains(patchRect, prevS)) {
                                SpotHealAuxPatch childAux;
                                pStatus = self(self, j, prevS, depth + 1, childAux);
                                if (pStatus != RenderStatus::Ok) return pStatus;
                                nestedAux.patches.push_back(std::move(childAux));
                            }
                            priorOpts.items.push_back(prevItem);
                            priorResolved.push_back(prevRes);
                        }
                        if (!priorOpts.items.empty()) {
                            const SubRectMap patchRoiMap{
                                canvasW, canvasH,
                                double(patchRect.x0), double(patchRect.y0),
                                double(patchRect.width()), double(patchRect.height())
                            };
                            applySpotHeal(patchImg, priorOpts, patchRoiMap, &priorResolved,
                                nestedAux.empty() ? nullptr : &nestedAux,
                                usesSceneGamutCompression(local.processingVersion));
                        }
                    }

                    outAux.normX0 = static_cast<float>(double(patchRect.x0) / double(canvasW));
                    outAux.normY0 = static_cast<float>(double(patchRect.y0) / double(canvasH));
                    outAux.normX1 = static_cast<float>(double(patchRect.x1) / double(canvasW));
                    outAux.normY1 = static_cast<float>(double(patchRect.y1) / double(canvasH));
                    outAux.width = patchImg.width;
                    outAux.height = patchImg.height;
                    outAux.pixels = std::move(patchImg.pixels);
                    return RenderStatus::Ok;
                };

                for (size_t i = 0; i < spotHeal.items.size(); ++i) {
                    const auto& item = spotHeal.items[i];
                    const auto& res = resolvedSpotHeal[i];
                    if (!item.active() || !res.active) continue;
                    const RoiSubRect tRect = itemTargetRect(item, 4);
                    if (tRect.empty() || !rectsOverlap(tRect, srcRect)) continue;
                    const RoiSubRect sRect = itemSourceRect(item, res);
                    if (sRect.empty() || rectContains(srcRect, sRect)) continue;
                    SpotHealAuxPatch aux;
                    const RenderStatus auxSt = buildPatchForItem(buildPatchForItem, i, sRect, 0, aux);
                    if (auxSt != RenderStatus::Ok) return auxSt;
                    auxPatchSet.patches.push_back(std::move(aux));
                }
            }

            ImageData roiImg = hasFullSource
                ? extractImageSubRect(srcFullImage, srcRect)
                : extractImageSubRect(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, srcRect);
            const SubRectMap roiMap{
                canvasW, canvasH,
                double(srcRect.x0), double(srcRect.y0),
                double(srcRect.width()), double(srcRect.height())
            };
            const RenderStatus roiStatus = runStages1to4(roiImg, canvasW, canvasH, roiMap,
                (basicToneActive && !guideBasicField.empty()) ? &guideBasicField : nullptr,
                nullptr,
                spotHealActive ? &resolvedSpotHeal : nullptr,
                auxPatchSet.empty() ? nullptr : &auxPatchSet,
                nullptr);
            if (roiStatus != RenderStatus::Ok) return roiStatus;

            std::vector<float> srcWeights;
            if (!evaluateLocalMaskOverlayWeights(
                    roiImg, stateSnap.localMasks, overlayOptions.layerIndex, overlayOptions.layerId,
                    roiMap, (localMasksNeedGuide && !guideAnchors.empty()) ? &guideAnchors : nullptr, srcWeights)) {
                return RenderStatus::InvalidArgument;
            }
            ImageData wImg(roiImg.width, roiImg.height);
            for (size_t i = 0; i < wImg.pixels.size(); ++i) {
                wImg.pixels[i] = RGB(srcWeights[i], srcWeights[i], srcWeights[i]);
            }
            ImageData wWarped = applyGeometryROI(wImg, srcRect, canvasW, canvasH, geom, roiPlan);
            if (wWarped.width != static_cast<int>(outW) || wWarped.height != static_cast<int>(outH)) {
                wWarped = resizeBilinear(wWarped, outW, outH);
            }
            for (size_t i = 0; i < outWeights.size(); ++i) {
                outWeights[i] = std::clamp(wWarped.pixels[i].r, 0.0f, 1.0f);
            }
        } else {
            uint32_t workW = outW;
            uint32_t workH = outH;
            if (geometryActive) {
                const auto srcSize = geometryViewportSourceSize(canvasW, canvasH, geom, outW, outH);
                workW = static_cast<uint32_t>(std::max(1, srcSize.first));
                workH = static_cast<uint32_t>(std::max(1, srcSize.second));
                if (workW > static_cast<uint32_t>(canvasW) || workH > static_cast<uint32_t>(canvasH)) {
                    workW = static_cast<uint32_t>(canvasW);
                    workH = static_cast<uint32_t>(canvasH);
                }
            }
            ImageData workImg;
            if (hasFullSource) {
                if (srcFullImage.width == static_cast<int>(workW) && srcFullImage.height == static_cast<int>(workH)) {
                    workImg = std::move(srcFullImage);
                } else {
                    workImg = resizeBilinear(srcFullImage, workW, workH);
                }
            } else {
                workImg = resizeBilinear(
                    rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, workW, workH);
            }
            std::vector<ResolvedSpotHealItem> resolvedSpotHeal;
            RenderStatus workStatus = RenderStatus::Ok;
            if (spotHealActive && !spotHealHasAuto) {
                resolveSpotHealSources(ImageData{}, spotHeal, SubRectMap{}, resolvedSpotHeal);
                workStatus = runStages1to4(workImg, canvasW, canvasH, SubRectMap{}, nullptr, nullptr, &resolvedSpotHeal);
            } else if (spotHealActive && spotHealHasAuto && std::max(workW, workH) > 512u) {
                const uint32_t longest = std::max(workW, workH);
                const float gScale = 512.0f / static_cast<float>(longest);
                const uint32_t gW = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(workW) * gScale)));
                const uint32_t gH = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(workH) * gScale)));
                ImageData spotGuide = resizeBilinear(workImg, gW, gH);
                for (auto& px : spotGuide.pixels) {
                    RGB p = ColorConverter::applyMatrix(px, rawToSrgb);
                    p.r *= expWB.r;
                    p.g *= expWB.g;
                    p.b *= expWB.b;
                    px = p;
                }
                resolveSpotHealSources(spotGuide, spotHeal, SubRectMap{}, resolvedSpotHeal);
                workStatus = runStages1to4(workImg, canvasW, canvasH, SubRectMap{}, nullptr, nullptr, &resolvedSpotHeal);
            } else if (spotHealActive && spotHealHasAuto) {
                workStatus = runStages1to4(
                    workImg, canvasW, canvasH, SubRectMap{}, nullptr, nullptr, nullptr, nullptr, &resolvedSpotHeal);
            } else {
                workStatus = runStages1to4(workImg, canvasW, canvasH, SubRectMap{}, nullptr);
            }
            if (workStatus != RenderStatus::Ok) return workStatus;
            std::vector<float> workWeights;
            if (!evaluateLocalMaskOverlayWeights(
                    workImg, stateSnap.localMasks, overlayOptions.layerIndex, overlayOptions.layerId,
                    SubRectMap{}, nullptr, workWeights)) {
                return RenderStatus::InvalidArgument;
            }
            if (geometryActive) {
                ImageData wWarped(workImg.width, workImg.height);
                for (size_t i = 0; i < wWarped.pixels.size(); ++i) {
                    wWarped.pixels[i] = RGB(workWeights[i], workWeights[i], workWeights[i]);
                }
                if (applyGeometry(wWarped, geom) != ErrorCode::Success) {
                    return RenderStatus::ProcessingError;
                }
                if (wWarped.width != static_cast<int>(outW) || wWarped.height != static_cast<int>(outH)) {
                    wWarped = resizeBilinear(wWarped, outW, outH);
                }
                for (size_t i = 0; i < outWeights.size(); ++i) {
                    outWeights[i] = std::clamp(wWarped.pixels[i].r, 0.0f, 1.0f);
                }
            } else {
                outWeights = std::move(workWeights);
            }
        }

        const bool defaultTint = overlayOptions.tintR == 0.0f &&
                                 overlayOptions.tintG == 0.0f &&
                                 overlayOptions.tintB == 0.0f;
        const float tr = (defaultTint ? 1.0f : overlayOptions.tintR) * 255.0f;
        const float tg = (defaultTint ? 0.15f : overlayOptions.tintG) * 255.0f;
        const float tb = (defaultTint ? 0.75f : overlayOptions.tintB) * 255.0f;
        const float opacity = std::clamp(overlayOptions.opacity, 0.0f, 1.0f);

        auto toU8 = [](float v) noexcept -> uint8_t {
            return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
        };

        if (baseImage != nullptr) {
            const size_t bpp = (baseImage->format == PixelBufferFormat::RGB8) ? 3u : 4u;
            const size_t srcStride = baseImage->strideBytes > 0u
                ? static_cast<size_t>(baseImage->strideBytes)
                : static_cast<size_t>(outW) * bpp;
            const size_t dstStride = static_cast<size_t>(outW) * bpp;
            const size_t totalBytes = static_cast<size_t>(outH) * dstStride;
            void* mem = std::malloc(totalBytes);
            if (!mem) return RenderStatus::OutOfMemory;
            outOverlay.data = mem;
            outOverlay.sizeBytes = totalBytes;
            outOverlay.width = outW;
            outOverlay.height = outH;
            outOverlay.strideBytes = static_cast<uint32_t>(dstStride);
            outOverlay.format = baseImage->format;

            const auto* srcBytes = static_cast<const uint8_t*>(baseImage->data);
            auto* dstBytes = static_cast<uint8_t*>(mem);
            for (uint32_t y = 0u; y < outH; ++y) {
                const uint8_t* srcRow = srcBytes + static_cast<size_t>(y) * srcStride;
                uint8_t* dstRow = dstBytes + static_cast<size_t>(y) * dstStride;
                const float* wRow = outWeights.data() + static_cast<size_t>(y) * static_cast<size_t>(outW);
                for (uint32_t x = 0u; x < outW; ++x) {
                    const float a = std::clamp(wRow[x] * opacity, 0.0f, 1.0f);
                    const float ia = 1.0f - a;
                    const uint8_t* sPx = srcRow + static_cast<size_t>(x) * bpp;
                    uint8_t* dPx = dstRow + static_cast<size_t>(x) * bpp;
                    if (baseImage->format == PixelBufferFormat::BGRA8) {
                        dPx[0] = toU8(static_cast<float>(sPx[0]) * ia + tb * a);
                        dPx[1] = toU8(static_cast<float>(sPx[1]) * ia + tg * a);
                        dPx[2] = toU8(static_cast<float>(sPx[2]) * ia + tr * a);
                        dPx[3] = sPx[3];
                    } else {
                        dPx[0] = toU8(static_cast<float>(sPx[0]) * ia + tr * a);
                        dPx[1] = toU8(static_cast<float>(sPx[1]) * ia + tg * a);
                        dPx[2] = toU8(static_cast<float>(sPx[2]) * ia + tb * a);
                        if (bpp == 4u) {
                            dPx[3] = sPx[3];
                        }
                    }
                }
            }
        } else {
            const size_t dstStride = static_cast<size_t>(outW) * 4u;
            const size_t totalBytes = static_cast<size_t>(outH) * dstStride;
            void* mem = std::malloc(totalBytes);
            if (!mem) return RenderStatus::OutOfMemory;
            outOverlay.data = mem;
            outOverlay.sizeBytes = totalBytes;
            outOverlay.width = outW;
            outOverlay.height = outH;
            outOverlay.strideBytes = static_cast<uint32_t>(dstStride);
            outOverlay.format = PixelBufferFormat::RGBA8;

            const uint8_t trU8 = toU8(tr);
            const uint8_t tgU8 = toU8(tg);
            const uint8_t tbU8 = toU8(tb);
            auto* dstBytes = static_cast<uint8_t*>(mem);
            for (size_t i = 0; i < outWeights.size(); ++i) {
                const float a = std::clamp(outWeights[i] * opacity, 0.0f, 1.0f);
                uint8_t* dPx = dstBytes + i * 4u;
                dPx[0] = trU8;
                dPx[1] = tgU8;
                dPx[2] = tbU8;
                dPx[3] = toU8(a * 255.0f);
            }
        }

        return RenderStatus::Ok;
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::filesystem::filesystem_error&) {
        return RenderStatus::IoError;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

} // namespace sony2fuji
