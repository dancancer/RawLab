#include "core/pipeline.h"

#include "core/display_lens_correction.h"
#include "core/photo_pipeline_stages.h"
#include "core/pipeline_field_caches.h"
#include "core/pipeline_raw_cache.h"
#include "core/pipeline_state.h"
#include "core/pipeline_viewport_cache.h"
#include "core/processing_cancellation.h"
#include "core/white_balance.h"
#include "sony2fuji/sony2fuji.h"

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "ai/ai_session.h"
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
        std::string gpuErrorDetail;
        ~Restore() {
            caches.lastBackend = backend;
            caches.geometryWidth = width;
            caches.geometryHeight = height;
            caches.unsupportedReason = unsupportedReason;
            caches.gpuFallbackReason = gpuFallbackReason;
            caches.gpuErrorDetail = std::move(gpuErrorDetail);
        }
    } restore{*fieldCaches_, fieldCaches_->lastBackend, fieldCaches_->geometryWidth, fieldCaches_->geometryHeight,
              fieldCaches_->unsupportedReason, fieldCaches_->gpuFallbackReason, fieldCaches_->gpuErrorDetail};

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
        if (state_->processingVersion != ProcessingVersion::BasicV3) {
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
            3,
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
            const auto adobeToSrgb = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
            const float invBaseline = 1.0f / std::exp2(rawCache_->cachedBaselineEv);

            double sumR = 0.0, sumG = 0.0, sumB = 0.0;
            for (int dy = -half; dy <= half; ++dy) {
                const int py = cy + dy;
                if (py < 0 || py >= outH) continue;
                for (int dx = -half; dx <= half; ++dx) {
                    const int px = cx + dx;
                    if (px < 0 || px >= outW) continue;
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

        double sumR = 0.0, sumG = 0.0, sumB = 0.0;
        for (int dy = -half; dy <= half; ++dy) {
            const int py = cy + dy;
            if (py < 0 || py >= outH) continue;
            for (int dx = -half; dx <= half; ++dx) {
                const int px = cx + dx;
                if (px < 0 || px >= outW) continue;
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

} // namespace sony2fuji
