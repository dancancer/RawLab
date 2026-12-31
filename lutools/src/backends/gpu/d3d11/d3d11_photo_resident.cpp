#include "backends/gpu/d3d11/d3d11_photo_internal.h"
#include "domain/effects/photo_defringe.h"
#include "domain/recipe/analog_internal.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace sony2fuji {

using d3d11_detail::fnvHashVal;

namespace {

bool mapAnalogGpuError(RenderStatus st, const char* stageName, GpuRenderOutcome& outcome) {
    if (st == RenderStatus::Ok) return true;
    if (st == RenderStatus::Cancelled) {
        outcome = {GpuFailureKind::Cancelled, GpuBackendFault::None, "Cancelled"};
        return false;
    }
    if (st == RenderStatus::LicenseRequired) {
        outcome = {GpuFailureKind::LicenseRequired, GpuBackendFault::None, "RawLab Analog license required"};
        return false;
    }
    if (st == RenderStatus::OutOfMemory) {
        outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, stageName};
        return false;
    }
    if (st == RenderStatus::Unsupported) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, stageName};
        return false;
    }
    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError, stageName};
    return false;
}

uint64_t computeSourceFingerprint(
    uint64_t revision, const GpuSourceSpan& input, size_t inputCount,
    bool buildBasicFieldOnGpu, bool dehazeActive, bool clarityActive, bool textureActive) {
    uint64_t fp = revision;
    if (fp == 0 && (buildBasicFieldOnGpu || dehazeActive || clarityActive || textureActive)) {
        fp = 14695981039346656037ull;
        fp = fnvHashVal(fp, input.width);
        fp = fnvHashVal(fp, input.height);
        const size_t step = inputCount <= 65536u ? 1u : std::max<size_t>(1u, inputCount / 4096u);
        for (size_t i = 0; i < inputCount; i += step) {
            fp = fnvHashVal(fp, input.pixels[i]);
        }
        if (inputCount > 0) {
            fp = fnvHashVal(fp, input.pixels[inputCount - 1u]);
        }
        if (fp == 0) fp = 1u;
    }
    return fp;
}

uint64_t computeDehazeFingerprint(
    uint64_t sourceFingerprint, const RenderParams& params,
    const d3d11_detail::PhotoPreparedSetup& setup, int diagSrcW, int diagSrcH) {
    if (sourceFingerprint == 0 || (!setup.dehazeActive && !setup.clarityActive && !setup.textureActive)) return 0;
    uint64_t key = 14695981039346656037ull;
    key = fnvHashVal(key, sourceFingerprint);
    key = fnvHashVal(key, setup.pw);
    key = fnvHashVal(key, setup.ph);
    key = fnvHashVal(key, diagSrcW);
    key = fnvHashVal(key, diagSrcH);
    key = fnvHashVal(key, params.processingVersion);
    key = fnvHashVal(key, setup.toSrgb);
    key = fnvHashVal(key, setup.toFilm);
    key = fnvHashVal(key, setup.exposure);
    key = fnvHashVal(key, params.relativeWB);
    key = fnvHashVal(key, params.displayV5ExpWb.hash());
    key = fnvHashVal(key, params.displayInput);
    key = fnvHashVal(key, params.calibration);
    key = fnvHashVal(key, params.basicV3);
    key = fnvHashVal(fnvHashVal(key, params.basicTone), params.basicToneGuideQuantiles.hash());
    key = fnvHashVal(key, params.defringe);
    key = fnvHashVal(key, hashLocalMaskStackPreLook(params.localMasks, usesBasicV5Controls(params.processingVersion)));
    key = fnvHashVal(key, fnvHashSpotHeal(params.spotHeal));
    key = fnvHashVal(key, params.roiMap);
    const void* lutPtr = params.lut.get();
    const void* dcpPtr = params.dcp.get();
    key = fnvHashVal(key, lutPtr);
    key = fnvHashVal(key, dcpPtr);
    key = fnvHashVal(key, setup.p.exposureStrength[3]);
    key = fnvHashVal(key, params.analog.diffusionEnabled);
    key = fnvHashVal(key, params.analog.filmEnabled);
    key = fnvHashVal(key, setup.targetGamut);
    if (setup.analogActive) {
        key = fnvHashVal(key, params.exifFocal35mm);
        for (unsigned char ch : params.analog.diffusionJson) key = fnvHashVal(key, ch);
        for (unsigned char ch : params.analog.filmJson) key = fnvHashVal(key, ch);
    }
    return key;
}

uint64_t computeClarityFingerprint(uint64_t dehazeKey, const RenderParams& params, bool needClarityOrTexV5) {
    if (!needClarityOrTexV5 || dehazeKey == 0) return 0;
    uint64_t key = fnvHashVal(dehazeKey, params.atmosphere.dehaze);
    if (!mixPrecomputedDehazeKey(key, params.precomputedDehaze.get())) return 0;
    key = fnvHashVal(key, hashLocalMaskStackBeforeClarityV5(params.localMasks, usesBasicV5Controls(params.processingVersion)));
    key = fnvHashVal(key, params.highlights);
    key = fnvHashVal(key, params.shadows);
    key = fnvHashVal(key, params.contrast);
    key = fnvHashVal(key, params.saturation);
    key = fnvHashVal(key, params.toneCurve);
    key = fnvHashVal(key, params.curveApplyToLuminosity);
    key = fnvHashVal(key, params.toneControls);
    key = fnvHashVal(key, params.hsl);
    key = fnvHashVal(key, params.colorGrading);
    key = fnvHashVal(key, params.calibration);
    key = fnvHashVal(key, params.bw.hash());
    key = fnvHashVal(key, params.pointColor.hash());
    key = fnvHashVal(key, params.selectiveColor.hash());
    key = fnvHashVal(key, params.parametricCurve);
    key = fnvHashVal(key, params.chromaDenoise);
    key = fnvHashVal(key, params.noiseReduction);
    const auto custom = toneCurveGpuParameters(params.customCurve);
    key = fnvHashVal(key, custom);
    for (const auto& cc : params.channelCurves) {
        const auto ccP = toneCurveGpuParameters(cc);
        key = fnvHashVal(key, ccP);
    }
    return key;
}

}

void D3D11PhotoRenderer::Impl::runSpotHealAndPrepareBasicTone(
    const GpuSourceSpan& input, const RenderParams& params, const PhotoPreparedSetup& setup,
    Buffer*& cur, const std::function<Buffer&()>& nextSlot, Parameters& pId, bool basicFieldAlreadyBuilt) {
    if (params.spotHeal.active()) {
        std::vector<ResolvedSpotHealItem> localResolved;
        const std::vector<ResolvedSpotHealItem>* resolvedPtr =
            resolveSpotHealItems(input, setup.toSrgb, setup.p.exposureStrength, params, localResolved);
        const auto packedSpot = packSpotHealGpuDescriptor(
            setup.pw, setup.ph, params.roiMap, params.spotHeal, *resolvedPtr, params.spotHealAuxPatches.get(),
            usesSceneGamutCompression(params.processingVersion));
        if (packedSpot.valid && !packedSpot.items.empty()) {
            ensureSpotHealShader();
            if (spotHealGpuKey != packedSpot.hash ||
                spotHealDesc.bytes < packedSpot.descWords.size() * sizeof(uint32_t)) {
                allocateTyped(spotHealDesc, packedSpot.descWords.size(), sizeof(uint32_t), false);
                writeBytes(spotHealDesc, packedSpot.descWords.data(), packedSpot.descWords.size() * sizeof(uint32_t));
                if (!packedSpot.auxPixels.empty()) {
                    allocateTyped(spotHealAux, packedSpot.auxPixels.size(), sizeof(float), false);
                    writeBytes(spotHealAux, packedSpot.auxPixels.data(), packedSpot.auxPixels.size() * sizeof(float));
                } else {
                    const float dummyZero = 0.0f;
                    allocateTyped(spotHealAux, 1u, sizeof(float), false);
                    writeBytes(spotHealAux, &dummyZero, sizeof(float));
                }
                spotHealGpuKey = packedSpot.hash;
            }
            if (packedSpot.items.size() == 1u) {
                const auto& gi = packedSpot.items[0];
                Buffer& dst = nextSlot();
                dispatchSpotHeal({3u, 0u, setup.pw, setup.ph, gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1},
                    *cur, dst, setup.pw, setup.ph);
                cur = &dst;
            } else {
                Buffer& initDst = nextSlot();
                dispatchSpotHeal({0u, 0u, setup.pw, setup.ph, 0u, 0u, setup.pw, setup.ph}, *cur, initDst, setup.pw, setup.ph);
                for (size_t k = 0; k < packedSpot.items.size(); ++k) {
                    const auto& gi = packedSpot.items[k];
                    const uint32_t bw = gi.bboxX1 - gi.bboxX0;
                    const uint32_t bh = gi.bboxY1 - gi.bboxY0;
                    Buffer& dst = nextSlot();
                    dispatchSpotHeal({2u, static_cast<uint32_t>(k), setup.pw, setup.ph, gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1},
                        *cur, dst, bw, bh);
                    cur = &dst;
                    if (k + 1u < packedSpot.items.size()) {
                        Buffer& syncDst = nextSlot();
                        dispatchSpotHeal({1u, 0u, setup.pw, setup.ph, gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1},
                            *cur, syncDst, bw, bh);
                    }
                }
            }
        }
    }

    pId = setup.p;
    for (int r = 0; r < 3; ++r) {
        for (int col = 0; col < 3; ++col) {
            pId.toSrgb[r][col] = (r == col) ? 1.0f : 0.0f;
        }
    }
    pId.exposureStrength[0] = 1.0f;
    pId.exposureStrength[1] = 1.0f;
    pId.exposureStrength[2] = 1.0f;
    pId.displayV5Mat[0][3] = 0.0f;
    static const ColorConverter::Matrix3x3 idMat{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
    if (setup.buildBasicFieldOnGpu) {
        const uint32_t postFieldW = std::min(setup.pw, setup.gpuBasicFieldW);
        const uint32_t postFieldH = std::min(setup.ph, setup.gpuBasicFieldH);
        pId.basicV3[1] = (params.basicV3 && params.basicTone.active()) ? 1u : 0u;
        pId.basicV3[2] = postFieldW;
        pId.basicV3[3] = postFieldH;
    }

    const bool needDeferredField = setup.buildBasicFieldOnGpu && !basicFieldAlreadyBuilt;
    if (params.basicToneGpuAfterCalibration) {
        if ((setup.csParams.csFlags[0] & 1u) != 0u) {
            context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &setup.csParams, 0, 0);
            Parameters pCal = pId;
            pCal.basicV3[1] = 0u;
            Buffer& calDst = nextSlot();
            dispatch(*cur, calDst, pCal, 4u, setup.pw, setup.ph, setup.pw, setup.ph, 0u, 0u, setup.ph, 1u);
            cur = &calDst;
        }
        if (needDeferredField) {
            buildBasicFieldGpu(*cur, setup.pw, setup.ph, pId.basicV3[2], pId.basicV3[3], idMat, RGB{1.0f, 1.0f, 1.0f}, 1.0f, 0ULL, params);
        }
        ColorScienceGpuParams csNoCalib = setup.csParams;
        csNoCalib.csFlags[0] = 0u;
        context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &csNoCalib, 0, 0);
    } else {
        if (needDeferredField) {
            buildBasicFieldGpu(*cur, setup.pw, setup.ph, pId.basicV3[2], pId.basicV3[3], idMat, RGB{1.0f, 1.0f, 1.0f}, 1.0f, 0ULL, params);
        }
        context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &setup.csParams, 0, 0);
    }
}

void D3D11PhotoRenderer::Impl::applyDehazeResident(
    const RenderParams& params, const PhotoPreparedSetup& setup,
    uint64_t dehazeKey, int diagSrcW, int diagSrcH, Buffer*& cur, const std::function<Buffer&()>& nextSlot,
    bool& builtGpuDehaze, uint32_t& builtAw, uint32_t& builtAh, uint64_t& builtKey, const Buffer* weightBuf) {
    const auto tgtGamut = static_cast<TargetGamut>(setup.targetGamut);
    SpatialGpuParams spDehaze{};
    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
    spDehaze.strength = params.atmosphere.dehaze;
    Buffer* fieldOverride = nullptr;
    std::vector<float> dehazeData;
    if (params.precomputedDehaze && !params.precomputedDehaze->slope.empty()) {
        packDehazeAnalysisBuffer(*params.precomputedDehaze, dehazeData, spDehaze);
        if (params.atmosphere.dehaze == 0.0f && setup.maskDehazeV5Active) uploadSpField(&dehazeData);
    } else {
        const double scale = std::min(1.0, 1024.0 / std::max(1, std::max(diagSrcW, diagSrcH)));
        const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcW * scale))));
        const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcH * scale))));
        const size_t atmoCount = static_cast<size_t>(aw) * ah;
        const size_t dehazeBytes = (((atmoCount * 3u + 3u) + 1u) & ~size_t(1u)) * sizeof(float);
        const bool basicV5Atmo = usesBasicV5Controls(params.processingVersion);
        const bool gpuHit = dehazeKey != 0 && dehazeGpuKey == dehazeKey && dehazeField.bytes >= dehazeBytes;
        const bool cpuCacheHit = !gpuHit && params.dehazeCache && dehazeKey != 0 &&
            params.dehazeCache->fingerprint == dehazeKey &&
            params.dehazeCache->processingVersion == params.processingVersion &&
            params.dehazeCache->targetGamut == tgtGamut &&
            params.dehazeCache->width == static_cast<int>(aw) &&
            params.dehazeCache->height == static_cast<int>(ah) &&
            params.dehazeCache->slope.size() == atmoCount &&
            params.dehazeCache->intercept.size() == atmoCount &&
            (basicV5Atmo || params.dehazeCache->variance.size() == atmoCount);
        if (gpuHit) {
            spDehaze = dehazeParamsCache;
            spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
            spDehaze.strength = params.atmosphere.dehaze;
            fieldOverride = &dehazeField;
        } else if (cpuCacheHit) {
            packDehazeAnalysisBuffer(*params.dehazeCache, dehazeData, spDehaze);
            allocateTyped(dehazeField, dehazeData.size(), sizeof(float), true);
            writeBytes(dehazeField, dehazeData.data(), dehazeData.size() * sizeof(float));
            dehazeGpuKey = dehazeKey;
            dehazeParamsCache = spDehaze;
            fieldOverride = &dehazeField;
        } else {
            dehazeGpuKey = 0;  // 重算中途取消后，缓冲里不再是旧键对应的内容。
            buildDehazeAnalysisGpu(*cur, setup.pw, setup.ph, aw, ah, params.processingVersion, setup.targetGamut, spDehaze);
            spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
            spDehaze.strength = params.atmosphere.dehaze;
            dehazeGpuKey = dehazeKey;
            dehazeParamsCache = spDehaze;
            fieldOverride = &dehazeField;
            if (params.dehazeCache) {
                ++params.dehazeCache->builds;
                builtGpuDehaze = true;
                builtAw = aw;
                builtAh = ah;
                builtKey = dehazeKey;
            }
        }
    }
    if (params.atmosphere.dehaze != 0.0f) {
        fillSpatialDehazeV5Params(params.atmosphere.dehaze, tgtGamut, spDehaze);
        fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
        Buffer& dst = nextSlot();
        runSpatialResident(*cur, dst, setup.pw, setup.ph, spDehaze, fieldOverride ? nullptr : &dehazeData, fieldOverride);
        cur = &dst;
    }
    if (setup.maskDehazeV5Active) {
        LocalMaskDehazeV5GpuContext dzCtx{spDehaze.flags[1], spDehaze.flags[2], tgtGamut,
            RGB(spDehaze.airlight[0], spDehaze.airlight[1], spDehaze.airlight[2]), spDehaze.airlight[3] < 0.0f,
            LocalMaskPostLookV5Kind::Dehaze, weightBuf != nullptr, false};
        runLocalMasksResident(cur, nextSlot, setup.pw, setup.ph, params, nullptr, &dzCtx, fieldOverride ? fieldOverride : &spField, nullptr, weightBuf);
    }
}

bool D3D11PhotoRenderer::Impl::runResidentDiffusionAndDefringe(
    const RenderParams& params, const PhotoPreparedSetup& setup, int diagSrcW, int diagSrcH,
    Buffer*& cur, const std::function<Buffer&()>& nextSlot, GpuRenderOutcome& outcome) {
    const uint32_t pw = setup.pw, ph = setup.ph;
    const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
    if (setup.analogActive && params.analog.diffusionEnabled) {
        checkProcessingCancellation();
        const auto st = runAnalogDiffusionD3d11(
            device.Get(), context.Get(), cur->srv.Get(), cur->uav.Get(),
            static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
            params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
        if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog diffusion failed", outcome)) {
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
    }
    if (setup.defringeActive) {
        SpatialGpuParams spDefringe{};
        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
        fillSpatialDefringeParams(params.defringe, spDefringe);
        Buffer& defDst = nextSlot();
        runSpatialResident(*cur, defDst, pw, ph, spDefringe, nullptr);
        cur = &defDst;
    }
    return true;
}

bool D3D11PhotoRenderer::Impl::runResidentAnalogFilmLook(
    const RenderParams& params, const PhotoPreparedSetup& setup, const Parameters& activeP,
    int diagSrcW, int diagSrcH, Buffer*& cur, const std::function<Buffer&()>& nextSlot, GpuRenderOutcome& outcome) {
    const uint32_t pw = setup.pw, ph = setup.ph;
    const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
    Buffer& filmDst = nextSlot();
    allocate(filmDst, setup.processingCount, true);
    checkProcessingCancellation();
    const auto st = runAnalogFilmD3d11(
        device.Get(), context.Get(), cur->srv.Get(), filmDst.uav.Get(),
        static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
        params.analog, params.displayInput, analogPurpose, 0u);
    if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog film emulation failed", outcome)) {
        OutputDebugStringA(outcome.message.c_str());
        return false;
    }
    cur = &filmDst;
    if (setup.targetGamut != 0u) {
        Buffer& tgtDst = nextSlot();
        dispatch(*cur, tgtDst, activeP, 4u, pw, ph, pw, ph, 0u, 0u, ph, 6u);
        cur = &tgtDst;
    }
    return true;
}

bool D3D11PhotoRenderer::Impl::runResidentPreLookAndLook(
    const GpuSourceSpan& input, const RenderParams& params, const PhotoPreparedSetup& setup,
    uint64_t dehazeKey, int diagSrcW, int diagSrcH, Buffer*& cur, const std::function<Buffer&()>& nextSlot,
    bool& builtGpuDehaze, uint32_t& builtAw, uint32_t& builtAh, uint64_t& builtKey,
    Buffer& preLookWeightBuf, GpuRenderOutcome& outcome) {
    const uint32_t stageMode = setup.earlyResize ? 0u : 4u;
    const uint32_t pw = setup.pw, ph = setup.ph;
    auto checkDcpValid = [&]() -> bool {
        if (setup.useDcp && hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
        return true;
    };

    if (params.hasPreLookLinearStages()) {
        Parameters pStage2 = setup.p;
        pStage2.basicV3[1] = 0u;
        ColorScienceGpuParams csZero = setup.csParams;
        csZero.csFlags[0] = 0u;
        context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &csZero, 0, 0);
        Buffer& stage2Dst = nextSlot();
        dispatch(*cur, stage2Dst, pStage2, stageMode, setup.inputW, setup.inputH, pw, ph, 0u, 0u, ph, 1u);
        cur = &stage2Dst;
        Parameters pId{};
        const bool fieldBuiltPreStage2 = setup.buildBasicFieldOnGpu &&
            !(params.spotHeal.active() || params.basicToneGpuAfterCalibration || setup.earlyResize);
        runSpotHealAndPrepareBasicTone(input, params, setup, cur, nextSlot, pId, fieldBuiltPreStage2);
        if (setup.analogActive || setup.defringeActive || localMasksHavePreLookWork(params.processingVersion, params.localMasks) || setup.postLookMaskReadsColor) {
            Buffer& preDst = nextSlot();
            dispatch(*cur, preDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 1u);
            cur = &preDst;
            if (!runResidentDiffusionAndDefringe(params, setup, diagSrcW, diagSrcH, cur, nextSlot, outcome)) return false;
            const Buffer* weightPtr = nullptr;
            if (localMasksHavePreLookWork(params.processingVersion, params.localMasks)) {
                LocalMaskBasicV5GpuContext lmBasicCtx{};
                const LocalMaskBasicV5GpuContext* lmBasicCtxPtr = nullptr;
                if (localMasksNeedBasicV5Field(params.processingVersion, params.localMasks)) {
                    lmBasicCtx.fieldWidth = pId.basicV3[2];
                    lmBasicCtx.fieldHeight = pId.basicV3[3];
                    lmBasicCtx.quantiles = setup.resolvedBasicQuantiles;
                    lmBasicCtx.displayInput = params.displayInput;
                    if (lmBasicCtx.hasField()) lmBasicCtxPtr = &lmBasicCtx;
                }
                runLocalMasksResident(cur, nextSlot, pw, ph, params, lmBasicCtxPtr, nullptr, nullptr,
                    setup.postLookMaskReadsColor ? &preLookWeightBuf : nullptr, nullptr);
                if (preLookWeightBuf.srv) weightPtr = &preLookWeightBuf;
            }
            if (setup.analogActive && params.analog.filmEnabled) {
                if (!runResidentAnalogFilmLook(params, setup, pId, diagSrcW, diagSrcH, cur, nextSlot, outcome)) return false;
                if (setup.dehazeActive) applyDehazeResident(params, setup, dehazeKey, diagSrcW, diagSrcH, cur, nextSlot, builtGpuDehaze, builtAw, builtAh, builtKey, weightPtr);
                runToneAndContrastMasksResident(params, setup, pId, 4u, cur, nextSlot, weightPtr);
            } else if (setup.dehazeActive || setup.maskContrastV5Active) {
                Buffer& lookDst = nextSlot();
                dispatch(*cur, lookDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 2u);
                cur = &lookDst;
                if (!checkDcpValid()) return false;
                if (setup.dehazeActive) applyDehazeResident(params, setup, dehazeKey, diagSrcW, diagSrcH, cur, nextSlot, builtGpuDehaze, builtAw, builtAh, builtKey, weightPtr);
                runToneAndContrastMasksResident(params, setup, pId, 4u, cur, nextSlot, weightPtr);
            } else {
                Buffer& lookToneDst = nextSlot();
                dispatch(*cur, lookToneDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 5u);
                cur = &lookToneDst;
                if (!checkDcpValid()) return false;
            }
            if (!setup.maskClarityV5Active && !setup.maskTextureV5Active) preLookWeightBuf = {};
        } else if (setup.dehazeActive || setup.maskContrastV5Active) {
            Buffer& preDst = nextSlot();
            dispatch(*cur, preDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 4u);
            cur = &preDst;
            if (!checkDcpValid()) return false;
            if (setup.dehazeActive) applyDehazeResident(params, setup, dehazeKey, diagSrcW, diagSrcH, cur, nextSlot, builtGpuDehaze, builtAw, builtAh, builtKey);
            runToneAndContrastMasksResident(params, setup, pId, 4u, cur, nextSlot);
        } else {
            Buffer& dst = nextSlot();
            dispatch(*cur, dst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 0u);
            cur = &dst;
            if (!checkDcpValid()) return false;
        }
        return true;
    }

    if (setup.analogActive) {
        Buffer& preDst = nextSlot();
        dispatch(*cur, preDst, setup.p, stageMode, setup.inputW, setup.inputH, pw, ph, 0u, 0u, ph, 1u);
        cur = &preDst;
        if (!runResidentDiffusionAndDefringe(params, setup, diagSrcW, diagSrcH, cur, nextSlot, outcome)) return false;
        if (params.analog.filmEnabled) {
            if (!runResidentAnalogFilmLook(params, setup, setup.p, diagSrcW, diagSrcH, cur, nextSlot, outcome)) return false;
        } else {
            Buffer& lookDst = nextSlot();
            dispatch(*cur, lookDst, setup.p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 2u);
            cur = &lookDst;
            if (!checkDcpValid()) return false;
        }
        if (setup.dehazeActive) applyDehazeResident(params, setup, dehazeKey, diagSrcW, diagSrcH, cur, nextSlot, builtGpuDehaze, builtAw, builtAh, builtKey);
        Buffer& toneDst = nextSlot();
        dispatch(*cur, toneDst, setup.p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 3u);
        cur = &toneDst;
    } else if (setup.defringeActive) {
        Buffer& preDst = nextSlot();
        dispatch(*cur, preDst, setup.p, stageMode, setup.inputW, setup.inputH, pw, ph, 0u, 0u, ph, 1u);
        cur = &preDst;
        if (!runResidentDiffusionAndDefringe(params, setup, diagSrcW, diagSrcH, cur, nextSlot, outcome)) return false;
        if (setup.dehazeActive) {
            Buffer& lookDst = nextSlot();
            dispatch(*cur, lookDst, setup.p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 2u);
            cur = &lookDst;
            if (!checkDcpValid()) return false;
            applyDehazeResident(params, setup, dehazeKey, diagSrcW, diagSrcH, cur, nextSlot, builtGpuDehaze, builtAw, builtAh, builtKey);
            Buffer& toneDst = nextSlot();
            dispatch(*cur, toneDst, setup.p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 3u);
            cur = &toneDst;
        } else {
            Buffer& lookToneDst = nextSlot();
            dispatch(*cur, lookToneDst, setup.p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 5u);
            cur = &lookToneDst;
            if (!checkDcpValid()) return false;
        }
    } else if (setup.dehazeActive) {
        Buffer& preDst = nextSlot();
        dispatch(*cur, preDst, setup.p, stageMode, setup.inputW, setup.inputH, pw, ph, 0u, 0u, ph, 4u);
        cur = &preDst;
        if (!checkDcpValid()) return false;
        applyDehazeResident(params, setup, dehazeKey, diagSrcW, diagSrcH, cur, nextSlot, builtGpuDehaze, builtAw, builtAh, builtKey);
        Buffer& toneDst = nextSlot();
        dispatch(*cur, toneDst, setup.p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 3u);
        cur = &toneDst;
    } else {
        Buffer& dst = nextSlot();
        dispatch(*cur, dst, setup.p, stageMode, setup.inputW, setup.inputH, pw, ph, 0u, 0u, ph, 0u);
        cur = &dst;
        if (!checkDcpValid()) return false;
    }
    return true;
}

void D3D11PhotoRenderer::Impl::runResidentPostLookAndGeometry(
    const RenderParams& params, const PhotoPreparedSetup& setup, uint32_t width, uint32_t height,
    uint64_t dehazeKey, int diagSrcW, int diagSrcH, Buffer*& cur, const std::function<Buffer&()>& nextSlot,
    bool& usedFilterShader, bool& builtGpuClarity, uint32_t& builtClarityAw, uint32_t& builtClarityAh,
    uint64_t& builtClarityKey, Buffer& preLookWeightBuf, GpuRenderOutcome& outcome) {
    const uint32_t pw = setup.pw, ph = setup.ph;
    if (params.chromaDenoise != 0) {
        Buffer& scratch = nextSlot();
        const bool allowUnboundedChroma =
            usesSceneGamutCompression(params.processingVersion) || (setup.targetGamut != 0u);
        runChromaDenoiseGpu(*cur, scratch, pw, ph, params.chromaDenoise, setup.targetGamut, allowUnboundedChroma);
    }
    if (params.noiseReduction > 0) {
        Buffer& dst = nextSlot();
        runDetailResident(*cur, dst, pw, ph, 0u, params.noiseReduction);
        cur = &dst;
        usedFilterShader = true;
    }

    const bool needClarityOrTexV5 = setup.clarityActive || (setup.textureActive && usesBasicV5Controls(params.processingVersion));
    const uint64_t clarityKey = computeClarityFingerprint(dehazeKey, params, needClarityOrTexV5);
    if (setup.clarityActive) {
        if (usesBasicV5Controls(params.processingVersion)) {
            runClarityV5Resident(cur, nextSlot, pw, ph, diagSrcW, diagSrcH, params, setup, clarityKey,
                preLookWeightBuf.srv ? &preLookWeightBuf : nullptr);
        } else {
            SpatialGpuParams spClarity{};
            spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
            spClarity.strength = params.atmosphere.clarity;
            Buffer* fieldOverride = nullptr;
            std::vector<float> clarityData;
            if (params.precomputedClarity && !params.precomputedClarity->empty()) {
                packClarityFieldBuffer(*params.precomputedClarity, clarityData, spClarity);
            } else {
                const double scale = std::min(1.0, 1024.0 / std::max(1, std::max(diagSrcW, diagSrcH)));
                const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcW * scale))));
                const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcH * scale))));
                const size_t atmoCount = static_cast<size_t>(aw) * ah;
                const size_t clarityBytes = atmoCount * 2u * sizeof(float);
                const bool basicV3Atmo = usesBasicV3Controls(params.processingVersion);
                const bool gpuHit = clarityKey != 0 && clarityGpuKey == clarityKey && clarityField.bytes >= clarityBytes;
                const bool cpuCacheHit = !gpuHit && params.clarityCache && clarityKey != 0 &&
                    params.clarityCache->fingerprint == clarityKey && params.clarityCache->version == params.processingVersion &&
                    params.clarityCache->width == static_cast<int>(aw) && params.clarityCache->height == static_cast<int>(ah) &&
                    params.clarityCache->medium.size() == atmoCount && params.clarityCache->residual.size() == atmoCount;
                if (gpuHit) {
                    spClarity = clarityParamsCache; spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                    spClarity.strength = params.atmosphere.clarity; fieldOverride = &clarityField;
                } else if (cpuCacheHit) {
                    packClarityFieldBuffer(*params.clarityCache, clarityData, spClarity);
                    allocateTyped(clarityField, clarityData.size(), sizeof(float), true);
                    writeBytes(clarityField, clarityData.data(), clarityData.size() * sizeof(float));
                    clarityGpuKey = clarityKey; clarityParamsCache = spClarity; fieldOverride = &clarityField;
                } else {
                    clarityGpuKey = 0;
                    buildClarityFieldGpu(*cur, pw, ph, aw, ah, basicV3Atmo, spClarity);
                    spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                    spClarity.strength = params.atmosphere.clarity;
                    clarityGpuKey = clarityKey; clarityParamsCache = spClarity; fieldOverride = &clarityField;
                    if (params.clarityCache) {
                        ++params.clarityCache->builds; builtGpuClarity = true;
                        builtClarityAw = aw; builtClarityAh = ah; builtClarityKey = clarityKey;
                    }
                }
            }
            fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
            Buffer& dst = nextSlot();
            runSpatialResident(*cur, dst, pw, ph, spClarity, fieldOverride ? nullptr : &clarityData, fieldOverride);
            cur = &dst;
        }
    }
    if (setup.textureActive) {
        if (usesBasicV5Controls(params.processingVersion)) {
            uint64_t texKey = clarityKey != 0 ? fnvHashVal(fnvHashVal(clarityKey, params.atmosphere.clarity),
                hashLocalMaskStackBeforeTextureV5(params.localMasks, true)) : 0;
            if (texKey != 0 && (!mixPrecomputedClarityKey(texKey, params.precomputedClarity.get()) ||
                !mixPrecomputedClarityKey(texKey, params.precomputedMaskClarity.get()))) texKey = 0;
            runTextureV5Resident(cur, nextSlot, pw, ph, params, setup, texKey,
                preLookWeightBuf.srv ? &preLookWeightBuf : nullptr);
        } else {
            const auto [texDiagW, texDiagH] = resolveTextureSourceSize(
                static_cast<int>(pw), static_cast<int>(ph), params.roiMap);
            const float texSigma = textureBlurSigma(texDiagW, texDiagH);
            Buffer& dst = nextSlot();
            runTextureResident(*cur, dst, pw, ph, texSigma, params.atmosphere.texture);
            cur = &dst;
        }
    }
    preLookWeightBuf = {};
    const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
    if (params.filmOptics.active()) {
        Buffer& dst = nextSlot();
        if (runFilmOpticsResident(*cur, dst, pw, ph, params.filmOptics,
                                  params.precomputedFilmOptics.get(), params.roiMap, unboundedTail)) {
            cur = &dst;
            usedFilterShader = true;
        }
    }
    if (setup.sharpenV2Active) {
        Buffer& dst = nextSlot();
        runSharpenV2Resident(*cur, dst, pw, ph, params.sharpening, params.sharpenV2, unboundedTail);
        cur = &dst;
    } else if (params.sharpening > 0) {
        Buffer& dst = nextSlot();
        runDetailResident(*cur, dst, pw, ph, 1u, params.sharpening, unboundedTail);
        cur = &dst;
        usedFilterShader = true;
    }
    if (params.effects.active()) {
        Buffer& dst = nextSlot();
        runPhotoEffectsResident(*cur, dst, pw, ph, params.effects, params.roiMap, unboundedTail);
        cur = &dst;
        usedFilterShader = true;
    }

    uint32_t curW = pw, curH = ph;
    if (setup.doGeom) {
        Buffer& gDst = (cur != &processing[1]) ? processing[1] : geomOut;
        runGeometryResident(*cur, gDst, setup.geomCanvas.params);
        cur = &gDst;
        curW = setup.geomW;
        curH = setup.geomH;
        outcome.appliedGeometry = true;
    } else if (params.applyGeometryOnGpu) {
        outcome.appliedGeometry = true;
    }
    if (curW != width || curH != height) {
        dispatch(*cur, resized, setup.p, 1u, curW, curH, width, height);
        cur = &resized;
    }
    if (params.applyOutputSharpeningOnGpu) {
        float osStrength = 0.0f;
        switch (params.outputSharpening) {
            case OutputSharpening::Low: osStrength = 0.20f; break;
            case OutputSharpening::Standard: osStrength = 0.40f; break;
            case OutputSharpening::High: osStrength = 0.70f; break;
            case OutputSharpening::Off: osStrength = 0.0f; break;
        }
        if (osStrength > 0.0f && width > 1u && height > 1u) {
            Buffer& sDst = (cur != &processing[0]) ? processing[0] : processing[1];
            runOutputSharpenResident(*cur, sDst, width, height, osStrength, unboundedTail, setup.targetGamut);
            cur = &sDst;
        }
        outcome.appliedOutputSharpening = true;
    }
}

bool D3D11PhotoRenderer::Impl::publishResidentOutput(
    const RenderParams& params, uint32_t width, uint32_t height, const PhotoPreparedSetup& setup,
    ID3D11Texture2D* sharedTex, const D3D11_TEXTURE2D_DESC& sharedTexDesc,
    Buffer* cur, bool usedFilterShader, ImageData& output, GpuRenderOutcome& outcome) {
    if (params.gpuSurface != nullptr) {
        writeGpuSurfaceAndStats(*cur, width, height, sharedTex, sharedTexDesc, params.gpuStats);
        outcome.appliedGeometry = setup.doGeom || params.applyGeometryOnGpu;
        outcome.appliedOutputSharpening = params.applyOutputSharpeningOnGpu;
        outcome.wroteDirectBuffer = true;
    } else if (params.directOutBuffer != nullptr) {
        runQuantizeTpdfResident(*cur, width, height, setup.directChannels, *params.directOutBuffer, setup.targetGamut);
        outcome.appliedGeometry = setup.doGeom || params.applyGeometryOnGpu;
        outcome.appliedOutputSharpening = params.applyOutputSharpeningOnGpu;
        outcome.wroteDirectBuffer = true;
    } else {
        ImageData result(static_cast<int>(width), static_cast<int>(height));
        read(*cur, result);
        if (usedFilterShader) {
            for (const auto& px : result.pixels) {
                if (!std::isfinite(px.r) || !std::isfinite(px.g) || !std::isfinite(px.b)) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
                        "GPU filter produced non-finite output"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
            }
        }
        output = std::move(result);
    }
    lastResident = true;
    return true;
}

bool D3D11PhotoRenderer::Impl::renderResidentPath(
    const GpuSourceSpan& input, const RenderParams& params, uint32_t width, uint32_t height,
    uint64_t rev, PhotoPreparedSetup& setup, ID3D11Texture2D* sharedTex,
    const D3D11_TEXTURE2D_DESC& sharedTexDesc, ImageData& output, GpuRenderOutcome& outcome) {
    if (ledger && budget.residentBudgetBytes > 0 &&
        ledger->liveDeviceBytes() + lastPlan.residentDeviceBytes > budget.residentBudgetBytes) {
        releaseGroupsOutside(lastPlan.residentGroups);
    }
    if (input.width > 65535 || input.height > 65535) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Source dimensions exceed Direct3D 11 65535 filter limit"};
        OutputDebugStringA(outcome.message.c_str());
        return false;
    }
    const size_t srcBytes = setup.inputCount * sizeof(RGB);
    const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(setup.pw);
    const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(setup.ph);
    const bool cacheHit = rev != 0 && rev == revision &&
        input.width == sourceWidth && input.height == sourceHeight &&
        source.bytes >= srcBytes;
    if (!cacheHit) {
        revision = 0;
        if (rev != 0) {
            basicFieldGpuKey = 0;
            dehazeGpuKey = 0;
            clarityGpuKey = 0;
            maskClarityGpuKey = 0;
            texV5GpuKey = 0;
        }
        allocate(source, setup.inputCount, false);
        write(source, input.pixels, setup.inputCount);
        ++sourceUploads;
        revision = rev;
        sourceWidth = input.width;
        sourceHeight = input.height;
    }
    const uint64_t sourceFingerprint = computeSourceFingerprint(
        rev, input, setup.inputCount, setup.buildBasicFieldOnGpu, setup.dehazeActive, setup.clarityActive, setup.textureActive);
    const bool deferGpuBasicField = params.hasPreLookLinearStages() &&
        (params.spotHeal.active() || params.basicToneGpuAfterCalibration || setup.earlyResize);
    if (setup.buildBasicFieldOnGpu && !deferGpuBasicField) {
        if (params.basicToneGpuAfterCalibration && (setup.csParams.csFlags[0] & 1u) != 0u) {
            buildBasicFieldCpuFallback(input, params, setup.toSrgb, setup.p);
        } else {
            const RGB unitWb = params.computeBasicToneFieldOnGpu ? params.basicToneGpuUnitWB : RGB{1.0f, 1.0f, 1.0f};
            const float scalarExp = params.computeBasicToneFieldOnGpu ? params.basicToneGpuScalarExposure : 1.0f;
            buildBasicFieldGpu(source, setup.inputW, setup.inputH, setup.gpuBasicFieldW, setup.gpuBasicFieldH,
                setup.toSrgb, unitWb, scalarExp, sourceFingerprint, params);
        }
    }

    Buffer* cur = &source;
    auto nextSlot = [&]() -> Buffer& {
        return cur == &processing[0] ? processing[1] : processing[0];
    };

    const uint64_t dehazeKey = computeDehazeFingerprint(sourceFingerprint, params, setup, diagSrcW, diagSrcH);
    bool builtGpuDehaze = false;
    uint32_t builtDehazeAw = 0, builtDehazeAh = 0;
    uint64_t builtDehazeKey = 0;
    Buffer preLookWeightBuf;
    if (!runResidentPreLookAndLook(input, params, setup, dehazeKey, diagSrcW, diagSrcH,
            cur, nextSlot, builtGpuDehaze, builtDehazeAw, builtDehazeAh, builtDehazeKey, preLookWeightBuf, outcome)) {
        return false;
    }

    bool usedFilterShader = false;
    bool builtGpuClarity = false;
    uint32_t builtClarityAw = 0, builtClarityAh = 0;
    uint64_t builtClarityKey = 0;
    runResidentPostLookAndGeometry(params, setup, width, height, dehazeKey, diagSrcW, diagSrcH,
        cur, nextSlot, usedFilterShader, builtGpuClarity, builtClarityAw, builtClarityAh, builtClarityKey,
        preLookWeightBuf, outcome);

    if (params.intent != RenderIntent::Preview) {
        if (builtGpuDehaze && params.dehazeCache && builtDehazeKey != 0) {
            const size_t atmoCount = static_cast<size_t>(builtDehazeAw) * builtDehazeAh;
            const size_t dehazeBytes = (atmoCount * 3u + 3u) * sizeof(float);
            withMappedRead(dehazeField, dehazeBytes, [&](const void* ptr) {
                const auto* f = static_cast<const float*>(ptr);
                auto& dc = *params.dehazeCache;
                dc.processingVersion = params.processingVersion;
                dc.targetGamut = static_cast<TargetGamut>(setup.targetGamut);
                dc.fingerprint = builtDehazeKey;
                dc.sourceWidth = diagSrcW;
                dc.sourceHeight = diagSrcH;
                dc.workingWidth = static_cast<int>(setup.pw);
                dc.workingHeight = static_cast<int>(setup.ph);
                dc.width = static_cast<int>(builtDehazeAw);
                dc.height = static_cast<int>(builtDehazeAh);
                dc.slope.assign(f, f + atmoCount);
                dc.intercept.assign(f + atmoCount, f + 2u * atmoCount);
                if (usesBasicV5Controls(params.processingVersion)) dc.variance.clear();
                else dc.variance.assign(f + 2u * atmoCount, f + 3u * atmoCount);
                dc.airlight = RGB{f[3u * atmoCount], f[3u * atmoCount + 1u], f[3u * atmoCount + 2u]};
            });
        }
        if (builtGpuClarity && params.clarityCache && builtClarityKey != 0) {
            const size_t atmoCount = static_cast<size_t>(builtClarityAw) * builtClarityAh;
            const size_t clarityBytes = atmoCount * 2u * sizeof(float);
            withMappedRead(clarityField, clarityBytes, [&](const void* ptr) {
                const auto* f = static_cast<const float*>(ptr);
                auto& cc = *params.clarityCache;
                cc.version = params.processingVersion;
                cc.fingerprint = builtClarityKey;
                cc.sourceWidth = diagSrcW;
                cc.sourceHeight = diagSrcH;
                cc.workingWidth = static_cast<int>(setup.pw);
                cc.workingHeight = static_cast<int>(setup.ph);
                cc.width = static_cast<int>(builtClarityAw);
                cc.height = static_cast<int>(builtClarityAh);
                cc.medium.assign(f, f + atmoCount);
                cc.residual.assign(f + atmoCount, f + 2u * atmoCount);
            });
        }
    }

    return publishResidentOutput(params, width, height, setup, sharedTex, sharedTexDesc,
        cur, usedFilterShader, output, outcome);
}

}
