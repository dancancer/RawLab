#if defined(SONY2FUJI_ENABLE_GLES)

#include "backends/gpu/gles/gles_hdr_internal.h"

namespace sony2fuji::hdr::detail {

bool glesHdrAvailable() noexcept {
    auto& ctx = sharedGlesContext();
    return ctx.ensureReady(nullptr);
}

uint64_t glesHdrBandedDispatchCount() noexcept {
    return sharedGlesContext().bandedDispatches.load(std::memory_order_relaxed);
}

bool glesHdrRenderPair(
    const HDRImagePair& source, HDRImagePair* reusableSource,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& hdrPlan, const HdrGpuRenderPlan& sdrPlan,
    HDRImagePair& outPair, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }

    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        ctx.retry.failed(DeviceRetry::Clock::now());
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }

    try {
        GlesBuffer lutBuf;
        if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
            const auto lutTable = extractHdrLookTable(*options.look);
            lutBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, lutTable.size() * sizeof(RGB), lutTable.data());
        } else {
            const RGB dummy{};
            lutBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(RGB), &dummy);
        }

        float editedHeadroom = 1.0f;
        float editedSdrMax = 0.0f;
        ImageData outHdr;
        ImageData outSdr;
        ImageData* reuseHdr = reusableSource ? &reusableSource->hdr : nullptr;
        ImageData* reuseSdr = reusableSource ? &reusableSource->sdr : nullptr;

        runGlesPlanePipeline(ctx, source.hdr, reuseHdr, options, hdrPlan, lutBuf, &editedHeadroom, outHdr);
        checkProcessingCancellation();
        ImageData derivedSdr;
        const ImageData* sdrSrc = &source.sdr;
        if (!reusableSource && source.sdr.pixels.empty() && source.derivedSdr) {
            derivedSdr = materializeCameraSdr(source.hdr);
            sdrSrc = &derivedSdr;
            reuseSdr = &derivedSdr;
        }
        runGlesPlanePipeline(ctx, *sdrSrc, reuseSdr, options, sdrPlan, lutBuf, &editedSdrMax, outSdr);

        const bool inertLater = !options.geometry.active() && !options.hasDetail() &&
            !options.hasPhotoEffects() && options.outputSharpening == OutputSharpening::Off &&
            (options.longEdge == 0 || options.longEdge >= uint32_t(std::max(source.hdr.width, source.hdr.height)));

        outPair = reusableSource ? std::move(*reusableSource) : HDRImagePair{};
        outPair.hdr = std::move(outHdr);
        outPair.sdr = std::move(outSdr);
        outPair.derivedSdr = false;
        outPair.nativeWidth = source.nativeWidth;
        outPair.nativeHeight = source.nativeHeight;
        const auto nativeOut = geometryOutputSize(
            static_cast<int>(source.nativeWidth), static_cast<int>(source.nativeHeight), options.geometry);
        outPair.outputNativeWidth = static_cast<uint32_t>(nativeOut.first);
        outPair.outputNativeHeight = static_cast<uint32_t>(nativeOut.second);
        outPair.sourceHeadroom = source.sourceHeadroom;
        outPair.editedHeadroom = editedHeadroom;
        outPair.editedSdrHeadroom = (inertLater && sdrPlan.hasEdit) ? std::max(1.0f, editedSdrMax) : 0.0f;
        outPair.decodeRevision = source.decodeRevision;
        outPair.sourceQuality = source.sourceQuality;
        outPair.renderQuality = options.intent;
        outPair.isProxy = source.isProxy || options.intent == HDRQuality::Preview;
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const std::invalid_argument&) {
        throw;
    } catch (const std::overflow_error&) {
        throw;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrRenderPlane(
    const ImageData& sourcePlane, ImageData* reusablePlane,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& plan,
    ImageData& outPlane, float* outContentMax, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        ctx.retry.failed(DeviceRetry::Clock::now());
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        GlesBuffer lutBuf;
        if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
            const auto lutTable = extractHdrLookTable(*options.look);
            lutBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, lutTable.size() * sizeof(RGB), lutTable.data());
        } else {
            const RGB dummy{};
            lutBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(RGB), &dummy);
        }
        runGlesPlanePipeline(ctx, sourcePlane, reusablePlane, options, plan, lutBuf, outContentMax, outPlane);
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const std::invalid_argument&) {
        throw;
    } catch (const std::overflow_error&) {
        throw;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrRenderDetail(
    const HDRDetailPlan& plan, const RGB* input, RGB* output, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(plan.width) * plan.height;
        const HdrBandBudget budget = effectiveGlesHdrBudget(ctx);
        const size_t rgbBytes = count * sizeof(RGB);
        const float veil = static_cast<float>(plan.veil);
        if (hdrShouldBandDetail(static_cast<uint32_t>(plan.width), static_cast<uint32_t>(plan.height), budget)) {
            runGlesDetailBanded(ctx, input, output, plan.width, plan.height,
                plan.settings, &veil, static_cast<float>(plan.peak), budget);
        } else {
            GlesBuffer bufA = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, input);
            GlesBuffer bufB = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes);
            GlesBuffer* cur = &bufA;
            GlesBuffer* nxt = &bufB;
            runGlesDetailPasses(ctx, cur, nxt, plan.width, plan.height, plan.settings, &veil, static_cast<float>(plan.peak));
            readBuffer(cur->id, rgbBytes, output);
        }
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrRenderOutputSharpening(
    OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const HdrBandBudget budget = effectiveGlesHdrBudget(ctx);
        const size_t rgbBytes = count * sizeof(RGB);
        const auto dp = buildHdrOutputSharpenGpuParams(width, height, level, static_cast<float>(peak));
        if (hdrShouldBandOutputSharpen(static_cast<uint32_t>(width), static_cast<uint32_t>(height), budget)) {
            runGlesOutputSharpenBanded(ctx, input, output, width, height, dp, budget);
        } else {
            GlesBuffer bufSrc = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, input);
            GlesBuffer bufDst = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes);
            const auto passUbo = makeDetailUbo(dp);
            uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bufDst.id);
            dispatch1D(ctx, ctx.outSharpenProg, count);
            readBuffer(bufDst.id, rgbBytes, output);
        }
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrAnalyzeLuminance(
    const float* packedRgb, uint32_t width, uint32_t height,
    LuminanceStatistics& outStats, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const size_t groups = std::max<size_t>(1u, (count + 127u) / 128u);
        const HdrBandBudget budget = effectiveGlesHdrBudget(ctx);
        const size_t rgbBytes = count * sizeof(RGB);
        std::vector<uint32_t> zeroBins(258u, 0u);
        GlesBuffer binsBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, 258u * sizeof(uint32_t), zeroBins.data());
        const auto passUbo = makeDisplayUbo(buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u));
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

        float peak = 1.0f;
        if (hdrShouldBandAnalyze(width, height, 128u, budget)) {
            GlesBuffer bandSrc, peakBuf;
            std::vector<float> hostPeaks;
            runHdrBandedAnalyze(
                packedRgb, width, height, budget, peak, throwGlesBandLimit,
                [&](const HdrBandSlice& slice, const float* bandRgb, size_t bandPixels, float& bandPeak) {
                    const size_t bandGroups = std::max<size_t>(1u, (bandPixels + 127u) / 128u);
                    ensureGlesSsbo(ctx, bandSrc, bandPixels * sizeof(RGB), bandRgb);
                    ensureGlesSsbo(ctx, peakBuf, bandGroups * sizeof(float));
                    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
                    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
                    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, binsBuf.id);
                    dispatch1D(ctx, ctx.analyzeProg, bandPixels, slice.dstY0, 0u, slice.dstRows);
                    hostPeaks.resize(bandGroups);
                    readBuffer(peakBuf.id, bandGroups * sizeof(float), hostPeaks.data());
                    for (float v : hostPeaks) bandPeak = std::max(bandPeak, v);
                    return true;
                });
        } else {
            GlesBuffer srcBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, packedRgb);
            GlesBuffer peakBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, groups * sizeof(float));
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, srcBuf.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, binsBuf.id);
            dispatch1D(ctx, ctx.analyzeProg, count);
            std::vector<float> hostPeaks(groups);
            readBuffer(peakBuf.id, groups * sizeof(float), hostPeaks.data());
            for (float v : hostPeaks) peak = std::max(peak, v);
        }

        std::vector<uint32_t> hostBins(258u);
        readBuffer(binsBuf.id, 258u * sizeof(uint32_t), hostBins.data());
        if (hostBins[257] != 0u) {
            outcome = {true, true, HdrGpuBackend::Gles, "Nonfinite HDR pixel"};
            return false;
        }
        LuminanceStatistics result;
        for (size_t i = 0; i < kLuminanceBins; ++i) result.bins[i] = hostBins[i];
        result.aboveWhite = hostBins[256];
        result.peak = peak;
        outStats = result;
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrMapDisplay(
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome) {
    outResult = DisplayResult::Ok;
    if ((dstStride % 4u) != 0u) {
        outcome = {false, false, HdrGpuBackend::Gles, "Unaligned stride for GLES word store"};
        return false;
    }
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const size_t pixelRowBytes = static_cast<size_t>(width) * ((flags & kDisplayBgra8Srgb) ? 4u : 8u);
        const size_t outputBytes = static_cast<size_t>(height - 1u) * dstStride + pixelRowBytes;
        const size_t rgbBytes = count * sizeof(RGB);
        const HdrBandBudget budget = effectiveGlesHdrBudget(ctx);
        const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
        GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
        const auto passUbo = makeDisplayUbo(buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(dstStride)));
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

        if (hdrShouldBandDisplay(width, height, dstStride, pixelRowBytes, budget)) {
            GlesBuffer bandHdr, bandSdr, bandOut;
            bool hitError = false;
            runHdrBandedDisplay(
                packedHdr, packedSdr, width, height, dst, dstStride, pixelRowBytes, budget, throwGlesBandLimit,
                [&](const HdrBandSlice& slice, const RGB* hdrPtr, const RGB* sdrPtr,
                    size_t bandPixels, size_t bandOutBytes, std::vector<uint8_t>& hostOut,
                    const uint8_t*& bandOutPtr, bool& earlyStop) {
                    ensureGlesSsbo(ctx, bandHdr, bandPixels * sizeof(RGB), hdrPtr);
                    ensureGlesSsbo(ctx, bandSdr, bandPixels * sizeof(RGB), sdrPtr);
                    ensureGlesSsbo(ctx, bandOut, bandOutBytes);
                    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandHdr.id);
                    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, bandSdr.id);
                    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
                    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7u, bandOut.id);
                    dispatch1D(ctx, ctx.displayProg, bandPixels, slice.dstY0, 0u, slice.dstRows);

                    uint32_t hostFlags[4]{};
                    readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
                    if (checkHdrDisplayFlags(hostFlags, packedHdr, packedSdr, width, height, dst, dstStride,
                                             displayHeadroom, contentHeadroom, flags, outResult, outcome)) {
                        hitError = true;
                        earlyStop = true;
                        return true;
                    }
                    hostOut.resize(bandOutBytes);
                    readBuffer(bandOut.id, bandOutBytes, hostOut.data());
                    bandOutPtr = nullptr;
                    return true;
                });
            if (!hitError) {
                outcome = {true, true, HdrGpuBackend::Gles, {}};
            }
            return true;
        }

        GlesBuffer hdrBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, packedHdr);
        GlesBuffer sdrBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, packedSdr);
        GlesBuffer outBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, outputBytes);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, hdrBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, sdrBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7u, outBuf.id);
        dispatch1D(ctx, ctx.displayProg, count);

        uint32_t hostFlags[4]{};
        readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
        if (checkHdrDisplayFlags(hostFlags, packedHdr, packedSdr, width, height, dst, dstStride,
                                 displayHeadroom, contentHeadroom, flags, outResult, outcome)) {
            return true;
        }
        std::vector<uint8_t> hostOut(outputBytes);
        readBuffer(outBuf.id, outputBytes, hostOut.data());
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        hostOut.data() + static_cast<size_t>(y) * dstStride,
                        pixelRowBytes);
        }
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_GLES
