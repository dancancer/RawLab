#include "backends/gpu/d3d11/d3d11_photo_internal.h"
#include "base/simulated_vram.h"
#include "domain/effects/photo_defringe.h"
#include "domain/recipe/analog_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace sony2fuji {

using d3d11_detail::buildD3DGeomCanvas;
using d3d11_detail::checkedPixelCount;
using d3d11_detail::PhotoPreparedSetup;

namespace {

bool validatePhotoRenderInputs(
    const GpuSourceSpan& input, const RenderParams& params, uint32_t width, uint32_t height,
    PhotoPreparedSetup& setup, GpuRenderOutcome& outcome) {
    if (params.outputTarget == RenderOutputTarget::GpuSurface && params.gpuSurface == nullptr) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Missing GPU surface descriptor"};
        return false;
    }
    setup.analogActive = params.analog.active();
    setup.suppressBaseLook = params.analog.filmEnabled;
    if (!setup.suppressBaseLook && params.lut && params.lut->requiresCPU()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, "LUT requires CPU evaluation"};
        return false;
    }
    setup.useDcp = !setup.suppressBaseLook && params.dcp && params.lutStrength > 0.0f;
    setup.useLut = !setup.suppressBaseLook && params.lut && params.lutStrength > 0.0f;
    if (setup.useDcp && setup.useLut) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Cannot combine DCP look and 3D LUT in Direct3D 11 pass"};
        return false;
    }
    setup.defringeActive = params.defringe.active();
    setup.maskDehazeV5Active = localMasksNeedBasicV5Dehaze(params.processingVersion, params.localMasks);
    setup.maskContrastV5Active = localMasksNeedBasicV5Contrast(params.processingVersion, params.localMasks);
    setup.maskClarityV5Active = localMasksNeedBasicV5Clarity(params.processingVersion, params.localMasks);
    setup.maskTextureV5Active = localMasksNeedBasicV5Texture(params.processingVersion, params.localMasks);
    setup.postLookMaskReadsColor = localMasksPostLookV5ReadsColor(params.processingVersion, params.localMasks);
    setup.dehazeActive = (params.atmosphere.dehaze != 0.0f) || setup.maskDehazeV5Active;
    setup.clarityActive = (params.atmosphere.clarity != 0.0f) || setup.maskClarityV5Active;
    setup.textureActive = (params.atmosphere.texture != 0.0f) || setup.maskTextureV5Active;
    setup.sharpenV2Active = params.sharpening > 0.0f && params.sharpenV2.luminanceV2;
    setup.otherNativeFilters = setup.defringeActive || params.atmosphere.active() ||
        localMasksNeedBasicV5PostLook(params.processingVersion, params.localMasks) || setup.sharpenV2Active ||
        params.effects.active() || params.filmOptics.active() || params.chromaDenoise != 0 ||
        params.noiseReduction > 0 || params.sharpening > 0 || params.preserveSourceResolution ||
        params.roiMap.active();
    setup.nativeFilters = setup.otherNativeFilters || setup.analogActive;
    setup.earlyResizeAnalog = setup.analogActive && !setup.otherNativeFilters &&
        params.intent == RenderIntent::Preview &&
        !(params.applyGeometryOnGpu && params.geometry.active()) &&
        (width != static_cast<uint32_t>(input.width) || height != static_cast<uint32_t>(input.height));
    if (!input.valid() || width == 0 || height == 0 || width > 65535 || height > 65535 ||
        !checkedPixelCount(static_cast<uint32_t>(input.width), static_cast<uint32_t>(input.height), &setup.inputCount) ||
        !checkedPixelCount(width, height, &setup.targetCount) ||
        (setup.nativeFilters && (input.width > 65535 || input.height > 65535)) ||
        !params.validForGpu()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Image dimensions or parameters exceed Direct3D 11 limits"};
        return false;
    }
    if (setup.analogActive) {
        if (!analogSupportsD3d11Gpu()) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "RawLab Analog Direct3D 11 backend is unavailable"};
            return false;
        }
        const uint32_t analogW = setup.earlyResizeAnalog ? width : static_cast<uint32_t>(input.width);
        const uint32_t analogH = setup.earlyResizeAnalog ? height : static_cast<uint32_t>(input.height);
        constexpr uint64_t kAnalogD3d11MaxRgbBytes = 512ull * 1024ull * 1024ull;
        constexpr uint32_t kAnalogD3d11MaxTexDim = 16384u;
        const uint64_t analogBytes = static_cast<uint64_t>(analogW) * static_cast<uint64_t>(analogH) * sizeof(RGB);
        if (analogW > kAnalogD3d11MaxTexDim || analogH > kAnalogD3d11MaxTexDim || analogBytes > kAnalogD3d11MaxRgbBytes) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Image exceeds Direct3D 11 RawLab Analog buffer budget"};
            return false;
        }
    }
    if (GetEnvironmentVariableW(L"RAWLAB_DISABLE_D3D11", nullptr, 0) > 0) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled,
            "Direct3D 11 disabled by RAWLAB_DISABLE_D3D11"};
        OutputDebugStringA(outcome.message.c_str());
        return false;
    }
    return true;
}

bool openSharedPhotoSurface(
    ID3D11Device* device, bool isSoftwareAdapter, bool hasAdapterLuid, const LUID& adapterLuid,
    const GpuSurfaceDesc* gs, uint32_t width, uint32_t height,
    Microsoft::WRL::ComPtr<ID3D11Texture2D>& sharedTex, D3D11_TEXTURE2D_DESC& sharedTexDesc,
    GpuRenderOutcome& outcome) {
    if (gs == nullptr) return true;
    if (gs->kind != GpuSurfaceKind::D3D11SharedHandle || gs->nativeHandle == nullptr ||
        gs->width != width || gs->height != height ||
        (gs->pixelFormat != 3u && gs->pixelFormat != 1u)) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Unsupported target surface descriptor for Direct3D 11"};
        return false;
    }
    if (isSoftwareAdapter) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::NoAdapter,
            "Direct3D 11 software/WARP adapter cannot share DXGI surfaces"};
        return false;
    }
    if ((gs->adapterLuidLow != 0u || gs->adapterLuidHigh != 0) && hasAdapterLuid &&
        (gs->adapterLuidLow != static_cast<uint32_t>(adapterLuid.LowPart) ||
         gs->adapterLuidHigh != static_cast<int32_t>(adapterLuid.HighPart))) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "DXGI shared surface adapter LUID mismatch"};
        return false;
    }
    const HRESULT openHr = device->OpenSharedResource(
        static_cast<HANDLE>(gs->nativeHandle), IID_PPV_ARGS(sharedTex.GetAddressOf()));
    if (FAILED(openHr) || !sharedTex) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Failed to open DXGI shared D3D11 surface handle"};
        return false;
    }
    sharedTex->GetDesc(&sharedTexDesc);
    const DXGI_FORMAT expectedFmt = (gs->pixelFormat == 3u)
        ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    if (sharedTexDesc.Width != width || sharedTexDesc.Height != height ||
        sharedTexDesc.Format != expectedFmt) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "DXGI shared surface dimensions or pixel format mismatch"};
        return false;
    }
    return true;
}

BasicToneGuideQuantiles fillD3D11BasicV5Params(const RenderParams& params, const GpuSourceSpan& input,
                            const ColorConverter::Matrix3x3& toSrgb, uint64_t revision,
                            uint64_t* qKey, BasicToneGuideQuantiles* qCache,
                            float contrastOut[4], float toneAOut[4], float toneBOut[4],
                            float vibAOut[4], float vibBOut[4]) {
    const bool isBasicV5 = usesBasicV5Controls(params.processingVersion);
    const auto cv5 = isBasicV5
        ? basicContrastV5Params(std::clamp(params.contrast, 0.0f, 2.0f) - 1.0f)
        : BasicContrastV5Params{};
    const auto btQ = resolveGpuBasicToneGuideQuantilesForParams(params, input, toSrgb, revision, qKey, qCache);
    const auto btV5 = resolveGpuBasicToneV5GainParams(params, btQ);
    const auto vv5 = isBasicV5 ? basicVibranceV5Params(params.toneControls.vibrance) : BasicVibranceV5Params{};
    contrastOut[0] = isBasicV5 ? 1.0f : 0.0f;
    contrastOut[1] = cv5.exponent;
    contrastOut[2] = cv5.pivotScale;
    contrastOut[3] = 0.0f;
    toneAOut[0] = btV5.sLo;
    toneAOut[1] = btV5.sSpan;
    toneAOut[2] = btV5.sCoeff;
    toneAOut[3] = btV5.hLo;
    toneBOut[0] = btV5.hSpan;
    toneBOut[1] = btV5.hCoeff;
    toneBOut[2] = btV5.displayMix;
    toneBOut[3] = 0.0f;
    std::memcpy(vibAOut, vv5.coeffA, sizeof(vv5.coeffA));
    std::memcpy(vibBOut, vv5.coeffB, sizeof(vv5.coeffB));
    return btQ;
}

}

void D3D11PhotoRenderer::Impl::prepareShaderParams(
    const GpuSourceSpan& input, ColorSpace inputSpace, const RenderParams& params,
    uint32_t width, uint32_t height, uint64_t revision, PhotoPreparedSetup& setup) {
    Parameters& p = setup.p;
    p = {};
    const ColorConverter::Matrix3x3 identity{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
    setup.toSrgb = params.hasCustomToSrgb
        ? params.customToSrgb
        : (inputSpace == ColorSpace::sRGB ? identity
            : ColorConverter::getConversionMatrix(inputSpace, ColorSpace::sRGB));
    setup.toFilm = photoLUTInputMatrix(params.lut ? params.lut->inputTransfer() : LUTTransfer::FLog2);
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            p.toSrgb[row][col] = setup.toSrgb[row][col];
            p.toFilm[row][col] = setup.toFilm[row][col];
        }
    }
    setup.exposure = std::exp2(params.exposureEV) * params.brightness;
    p.exposureStrength[0] = params.relativeWB.r * setup.exposure;
    p.exposureStrength[1] = params.relativeWB.g * setup.exposure;
    p.exposureStrength[2] = params.relativeWB.b * setup.exposure;
    p.exposureStrength[3] = std::clamp(params.lutStrength, 0.f, 2.f);
    p.tone[0] = std::clamp(params.contrast, 0.f, 2.f);
    p.tone[1] = std::clamp(params.saturation, 0.f, 2.f);
    p.tone[2] = std::clamp(params.highlights, -1.f, 1.f);
    p.tone[3] = std::clamp(params.shadows, -1.f, 1.f);
    p.detail[0] = params.toneCurve;
    p.detail[1] = params.noiseReduction;
    p.detail[2] = params.sharpening;
    const auto custom = toneCurveGpuParameters(params.customCurve);
    setup.customCurveCount = custom.count;
    p.detail[3] = static_cast<float>(custom.count);
    p.curveCounts[0] = custom.count;
    if (custom.count) {
        std::memcpy(&p.curveRanges[0], custom.ranges, sizeof(custom.ranges));
        std::memcpy(&p.curveTangents[0], custom.tangents, sizeof(custom.tangents));
    }
    for (size_t ch = 0; ch < 3; ++ch) {
        const auto chParams = toneCurveGpuParameters(params.channelCurves[ch]);
        p.curveCounts[ch + 1] = chParams.count;
        if (chParams.count) {
            const size_t base = (ch + 1) * 32;
            std::memcpy(&p.curveRanges[base], chParams.ranges, sizeof(chParams.ranges));
            std::memcpy(&p.curveTangents[base], chParams.tangents, sizeof(chParams.tangents));
        }
    }
    p.curveFlags[0] = params.curveApplyToLuminosity ? 1u : 0u;
    const auto parametric = toneCurveParametricGpuParameters(params.parametricCurve);
    p.curveFlags[1] = parametric.active;
    p.curveFlags[2] = params.displayInput ? 1u : 0u;
    setup.targetGamut = static_cast<uint32_t>(targetGamutFromExportColorSpace(params.exportColorSpace));
    p.curveFlags[3] = (usesSceneGamutCompression(params.processingVersion) ? 1u : 0u) |
                      ((setup.targetGamut & 3u) << 1u);
    std::memcpy(p.parametricAmps, parametric.amps, sizeof(parametric.amps));
    std::memcpy(p.parametricSplits, parametric.splits, sizeof(parametric.splits));
    p.control[1] = params.hsl.active();
    p.toneControls[0] = params.toneControls.blackPoint;
    p.toneControls[1] = params.toneControls.whitePoint;
    p.toneControls[2] = params.toneControls.vibrance;
    float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(params.roiMap, roiRect);

    const bool needBasicField = renderParamsNeedBasicToneField(params);
    const bool btActive = params.basicV3 && params.basicTone.active();
    if (needBasicField) {
        if (!params.computeBasicToneFieldOnGpu && params.basicToneField && !params.basicToneField->empty()) {
            setup.gpuBasicFieldW = static_cast<uint32_t>(params.basicToneField->width);
            setup.gpuBasicFieldH = static_cast<uint32_t>(params.basicToneField->height);
            setBasicToneField(params);
        } else {
            setup.buildBasicFieldOnGpu = true;
            const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : input.width;
            const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : input.height;
            const double scale = std::min(1.0, 768.0 / std::max(1, std::max(diagW, diagH)));
            setup.gpuBasicFieldW = static_cast<uint32_t>(std::max(1, std::min(input.width, static_cast<int>(std::lround(diagW * scale)))));
            setup.gpuBasicFieldH = static_cast<uint32_t>(std::max(1, std::min(input.height, static_cast<int>(std::lround(diagH * scale)))));
        }
    } else {
        setBasicToneField(params);
    }
    p.basicV3[0] = params.basicV3 ? 1u : 0u;
    p.basicV3[1] = btActive ? 1u : 0u;
    p.basicV3[2] = needBasicField ? setup.gpuBasicFieldW : 1u;
    p.basicV3[3] = needBasicField ? setup.gpuBasicFieldH : 1u;
    p.basicTone[0] = btActive ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f;
    p.basicTone[1] = btActive ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f;
    p.basicTone[2] = roiRect[0]; p.basicTone[3] = roiRect[1];
    setup.resolvedBasicQuantiles = fillD3D11BasicV5Params(params, input, setup.toSrgb, revision,
        &basicQuantilesKey, &basicQuantiles, p.contrastV5, p.basicToneV5A, p.basicToneV5B,
        p.vibranceV5A, p.vibranceV5B);

    setup.csParams = colorScienceGpuParameters(params);
    context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &setup.csParams, 0, 0);
    const auto grading = colorGradingParameters(params.colorGrading);
    for (size_t zone = 0; zone < 3; ++zone) {
        p.colorGrading[zone][0] = grading.coefficients[zone].r;
        p.colorGrading[zone][1] = grading.coefficients[zone].g;
        p.colorGrading[zone][2] = grading.coefficients[zone].b;
        p.colorGrading[zone][3] = grading.luminance[zone];
    }
    p.colorGradingGlobal[0] = grading.coefficients[3].r;
    p.colorGradingGlobal[1] = grading.coefficients[3].g;
    p.colorGradingGlobal[2] = grading.coefficients[3].b;
    p.colorGradingGlobal[3] = grading.luminance[3];
    p.colorGradingMix[0] = grading.blending;
    p.colorGradingMix[1] = grading.balance;
    p.colorGradingMix[2] = roiRect[2];
    p.colorGradingMix[3] = roiRect[3];
    for (size_t index = 0; index < 8; ++index) {
        p.hslHue[index / 4][index % 4] = params.hsl.hue[index];
        p.hslSaturation[index / 4][index % 4] = params.hsl.saturation[index];
        p.hslLightness[index / 4][index % 4] = params.hsl.lightness[index];
    }
    if (setup.useDcp) {
        setDcp(params.dcp);
        clearDcpInvalid();
        p.control[2] = 2u;
    } else if (setup.useLut) {
        setDcp(nullptr);
        setLut(params.lut);
        p.control[2] = 1u;
        p.control[3] = params.lut->getSize();
        p.logTransfer[0] = params.lut->inputTransfer() == LUTTransfer::FLog;
        p.logTransfer[1] = params.lut->outputTransfer() != LUTTransfer::Display;
        p.logTransfer[2] = params.lut->outputTransfer() == LUTTransfer::FLog;
        p.logTransfer[3] = params.lut->inputTransfer() == LUTTransfer::SRGB;
        auto low = params.lut->domainMin(), high = params.lut->domainMax();
        p.domainLow[0] = low.r; p.domainLow[1] = low.g; p.domainLow[2] = low.b;
        p.domainHigh[0] = high.r; p.domainHigh[1] = high.g; p.domainHigh[2] = high.b;
    } else {
        setDcp(nullptr);
    }

    setup.inputW = static_cast<uint32_t>(input.width);
    setup.inputH = static_cast<uint32_t>(input.height);
    setup.doGeom = params.applyGeometryOnGpu && params.geometry.active();
    setup.earlyResize = (params.intent == RenderIntent::Preview && !setup.nativeFilters && !setup.doGeom &&
        (width != setup.inputW || height != setup.inputH)) || setup.earlyResizeAnalog;
    setup.pw = setup.earlyResize ? width : setup.inputW;
    setup.ph = setup.earlyResize ? height : setup.inputH;
    setup.geomW = setup.pw;
    setup.geomH = setup.ph;
    if (setup.doGeom) {
        setup.geomCanvas = buildD3DGeomCanvas(setup.pw, setup.ph, params.geometry);
        setup.geomW = setup.geomCanvas.outWidth;
        setup.geomH = setup.geomCanvas.outHeight;
    }
    setup.directChannels = (params.outputFormat == RenderOutputFormat::RGBA8) ? 4u : 3u;
}

D3D11PhotoRenderer::D3D11PhotoRenderer() = default;
D3D11PhotoRenderer::~D3D11PhotoRenderer() = default;

GpuRenderOutcome D3D11PhotoRenderer::renderWithOutcome(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    return renderWithOutcome(GpuSourceSpan::fromImageData(input), inputSpace, params, width, height, revision, output);
}

GpuRenderOutcome D3D11PhotoRenderer::renderWithOutcome(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    try {
        (void)renderWithTierRetries(input, inputSpace, params, width, height, revision, output, outcome);
    } catch (const std::bad_alloc& error) {
        outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
        OutputDebugStringA(outcome.message.c_str());
    }
    return outcome;
}

GpuRenderOutcome D3D11PhotoRenderer::renderToSurface(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, const GpuSurfaceDesc& surface, GpuRenderStatsRequest* stats, uint64_t revision) {
    RenderParams copy = params;
    copy.outputTarget = RenderOutputTarget::GpuSurface;
    copy.outputFormat = RenderOutputFormat::RGBA8;
    copy.directOutBuffer = nullptr;
    copy.gpuSurface = &surface;
    copy.gpuStats = stats;
    ImageData unusedOutput;
    return renderWithOutcome(input, inputSpace, copy, surface.width, surface.height, revision, unusedOutput);
}

bool D3D11PhotoRenderer::render(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    return renderWithTierRetries(GpuSourceSpan::fromImageData(input), inputSpace, params, width, height, revision,
        output, outcome);
}

bool D3D11PhotoRenderer::renderWithTierRetries(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output,
    GpuRenderOutcome& outcome) {
    lastReport_ = {};
    bool rendered = false;
    bool planned = false;
    std::string lastOomMessage;
    const GpuTierRetryResult result = runWithGpuTierStepDown([&](GpuExecutionTier minTier, GpuExecutionPlan& plan) {
        tierFloor_ = minTier;
        deviceOomTierMask_ = simulatedDeviceOomTierMask();
        rendered = renderImpl(input, inputSpace, params, width, height, revision, output, outcome);
        const bool attemptPlanned = impl_ && impl_->lastPlanValid;
        planned = planned || attemptPlanned;
        plan = attemptPlanned ? impl_->lastPlan : GpuExecutionPlan{};
        if (outcome.fault != GpuBackendFault::VramBudget) return GpuTierAttempt::Done;
        if (outcome.failure == GpuFailureKind::OutOfMemory) {
            if (impl_) {
                impl_->releaseSourceCache();
                impl_->releaseWorkspace();
            }
            lastOomMessage = outcome.message;
            return GpuTierAttempt::DeviceOutOfMemory;
        }
        if (minTier != GpuExecutionTier::Resident) return GpuTierAttempt::NoTier;
        // 清空了也放不下，就不请常驻的 AI 模型让路：每一帧预览都会白白放掉它，下次修边又要装几秒。
        return impl_ && impl_->fitsWithoutOthers ? GpuTierAttempt::DoesNotFit : GpuTierAttempt::Done;
    }, requestGpuMemoryYield);
    tierFloor_ = GpuExecutionTier::Resident;
    if (result.exhausted) {
        rendered = false;
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
            "Direct3D 11 video memory exhausted at every execution tier (" + std::to_string(result.retries) +
            " step-down retries)" + (lastOomMessage.empty() ? std::string() : ": " + lastOomMessage)};
        OutputDebugStringA(outcome.message.c_str());
    }
    if (planned) {
        lastReport_ = gpuExecutionReport(result, impl_ ? impl_->budget : defaultD3D11MemoryBudget(kPhotoTileBytes),
            rendered && outcome.succeeded());
    }
    return rendered && outcome.succeeded();
}

bool D3D11PhotoRenderer::disabledByEnvironment() noexcept {
    return GetEnvironmentVariableW(L"RAWLAB_DISABLE_D3D11", nullptr, 0) > 0;
}

bool D3D11PhotoRenderer::isReadyForQuery() const noexcept {
    if (disabledByEnvironment()) return false;
    return impl_ != nullptr || (!initUnavailable_ && retry_.ready(d3d11RetryNow()));
}

void D3D11PhotoRenderer::releaseSourceCache() noexcept {
    if (impl_) impl_->releaseSourceCache();
}

void D3D11PhotoRenderer::releaseWorkspace() noexcept {
    if (impl_) impl_->releaseWorkspace();
}

uint64_t D3D11PhotoRenderer::sourceUploadCount() const noexcept {
    return impl_ ? impl_->sourceUploads : 0u;
}

uint64_t D3D11PhotoRenderer::readbackCount() const noexcept {
    return impl_ ? impl_->readbacks : 0u;
}

uint64_t D3D11PhotoRenderer::textureV5FieldBuilds() const noexcept {
    return impl_ ? impl_->texV5FieldBuilds : 0u;
}

size_t D3D11PhotoRenderer::residentBudgetBytes() const noexcept {
    return impl_ ? static_cast<size_t>(impl_->budget.residentBudgetBytes) : 0u;
}

GpuMemoryBudget D3D11PhotoRenderer::memoryBudget() const noexcept {
    return impl_ ? impl_->budget : defaultD3D11MemoryBudget(kPhotoTileBytes);
}

GpuExecutionPlan D3D11PhotoRenderer::lastExecutionPlan() const noexcept {
    return impl_ ? impl_->lastPlan : GpuExecutionPlan{};
}

GpuExecutionReport D3D11PhotoRenderer::lastExecutionReport() const noexcept {
    return lastReport_;
}

uint64_t D3D11PhotoRenderer::deviceMemoryLiveBytes() const noexcept {
    return impl_ && impl_->ledger ? impl_->ledger->liveDeviceBytes() : 0u;
}

uint64_t D3D11PhotoRenderer::deviceMemoryPeakBytes() const noexcept {
    return impl_ && impl_->ledger ? impl_->ledger->peakDeviceBytes() : 0u;
}

void D3D11PhotoRenderer::resetDeviceMemoryPeak() noexcept {
    if (impl_ && impl_->ledger) impl_->ledger->resetPeak();
}

bool D3D11PhotoRenderer::lastRenderResident() const noexcept {
    return impl_ ? impl_->lastResident : false;
}

size_t D3D11PhotoRenderer::sourceCacheBytes() const noexcept {
    return impl_ ? impl_->source.bytes : 0u;
}

size_t D3D11PhotoRenderer::workspaceBytes() const noexcept {
    return impl_ ? impl_->workspaceBytes() : 0u;
}

void* D3D11PhotoRenderer::d3d11DeviceHandle() const noexcept {
    return impl_ ? impl_->device.Get() : nullptr;
}

void* D3D11PhotoRenderer::d3d11ContextHandle() const noexcept {
    return impl_ ? impl_->context.Get() : nullptr;
}

bool D3D11PhotoRenderer::adapterLuid(uint32_t& outLow, int32_t& outHigh) const noexcept {
    if (!impl_ || !impl_->hasAdapterLuid) {
        outLow = 0u;
        outHigh = 0;
        return false;
    }
    outLow = static_cast<uint32_t>(impl_->adapterLuid.LowPart);
    outHigh = static_cast<int32_t>(impl_->adapterLuid.HighPart);
    return true;
}

bool D3D11PhotoRenderer::isHardwareAdapter() const noexcept {
    return impl_ && impl_->device && !impl_->isSoftwareAdapter;
}

bool D3D11PhotoRenderer::fitsDefaultResidentBudget(uint32_t width, uint32_t height, GpuStageSet stages) noexcept {
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) return false;
    return planGpuExecution(stages, GpuPlanSize::uniform(width, height), defaultD3D11MemoryBudget(kPhotoTileBytes))
        .tier == GpuExecutionTier::Resident;
}

bool D3D11PhotoRenderer::fitsResidentBudget(uint32_t width, uint32_t height, GpuStageSet stages) const noexcept {
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) return false;
    const GpuMemoryBudget budget = impl_ ? impl_->currentBudget() : defaultD3D11MemoryBudget(kPhotoTileBytes);
    return planGpuExecution(stages, GpuPlanSize::uniform(width, height), budget).tier == GpuExecutionTier::Resident;
}

bool D3D11PhotoRenderer::supportsDefaultExecutionPlan(uint32_t width, uint32_t height, GpuStageSet stages) noexcept {
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) return false;
    return planGpuExecution(stages, GpuPlanSize::uniform(width, height), defaultD3D11MemoryBudget(kPhotoTileBytes))
        .tier != GpuExecutionTier::Unsupported;
}

bool D3D11PhotoRenderer::supportsExecutionPlan(uint32_t width, uint32_t height, GpuStageSet stages) const noexcept {
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) return false;
    const GpuMemoryBudget budget = impl_ ? impl_->currentBudget() : defaultD3D11MemoryBudget(kPhotoTileBytes);
    return planGpuExecution(stages, GpuPlanSize::uniform(width, height), budget).tier != GpuExecutionTier::Unsupported;
}

bool D3D11PhotoRenderer::Impl::buildAndCheckExecutionPlan(
    const RenderParams& params, uint32_t width, uint32_t height, GpuExecutionTier tierFloor,
    PhotoPreparedSetup& setup, GpuRenderOutcome& outcome) {
    lastResident = false;
    if (!checkedPixelCount(setup.pw, setup.ph, &setup.processingCount)) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Processing pixel count exceeds Direct3D 11 32-bit limit"};
        return false;
    }
    size_t geomCount = 0;
    if (!checkedPixelCount(setup.geomW, setup.geomH, &geomCount) || setup.geomW > 65535 || setup.geomH > 65535) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Geometry output dimensions exceed Direct3D 11 limits"};
        return false;
    }
    GpuPlanSize planSize;
    planSize.sourceWidth = setup.inputW;
    planSize.sourceHeight = setup.inputH;
    planSize.workWidth = setup.pw;
    planSize.workHeight = setup.ph;
    planSize.geometryWidth = setup.geomW;
    planSize.geometryHeight = setup.geomH;
    planSize.outputWidth = width;
    planSize.outputHeight = height;
    planSize.analysisWidth = params.atmosphereSourceWidth > 0 ? static_cast<uint32_t>(params.atmosphereSourceWidth) : setup.inputW;
    planSize.analysisHeight = params.atmosphereSourceHeight > 0 ? static_cast<uint32_t>(params.atmosphereSourceHeight) : setup.inputH;
    planSize.maskWeightLayers = countSavedWeightLayersV5(params.processingVersion, params.localMasks);
    planSize.areaDownscale = usesBasicV5Controls(params.processingVersion) &&
        (width < setup.geomW || height < setup.geomH || width < setup.inputW || height < setup.inputH);
    budget = currentBudget();
    const GpuStageSet stages = photoGpuStages(params, setup.geomW != width || setup.geomH != height);
    lastPlan = planGpuExecution(stages, planSize, budget, tierFloor);
    lastPlanValid = true;
    fitsWithoutOthers = false;

    if (lastPlan.tier == GpuExecutionTier::Unsupported) {
        fitsWithoutOthers = planGpuExecution(stages, planSize, withoutOtherUsage(budget), tierFloor).tier !=
            GpuExecutionTier::Unsupported;
        if (tierFloor != GpuExecutionTier::Resident) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                "No Direct3D 11 execution tier fits after a device out-of-memory step-down"};
        } else if (params.hasPreLookLinearStages()) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                "Pre-look linear stages require full Direct3D 11 resident buffers"};
        } else if (params.gpuSurface != nullptr) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                "Image exceeds Direct3D 11 resident surface budget"};
        } else {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                "No Direct3D 11 execution tier fits the available video memory budget"};
        }
        return false;
    }
    if (params.gpuSurface != nullptr && lastPlan.tier != GpuExecutionTier::Resident) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
            "Image exceeds Direct3D 11 resident surface budget"};
        return false;
    }
    return true;
}

bool D3D11PhotoRenderer::renderImpl(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output,
    GpuRenderOutcome& outcome) {
    outcome = {};
    if (impl_) {
        impl_->lastPlan = {};
        impl_->lastPlanValid = false;
    }
    PhotoPreparedSetup setup;
    if (!validatePhotoRenderInputs(input, params, width, height, setup, outcome)) {
        return false;
    }
    if (!impl_ && !retry_.ready(d3d11RetryNow())) {
        if (initUnavailable_) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::Cooldown,
                lastInitError_.empty() ? "Direct3D 11 hardware adapter unavailable (retry cooldown)" : lastInitError_};
        } else {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::Cooldown,
                lastInitError_.empty() ? "Direct3D 11 device recovery cooldown" : lastInitError_};
        }
        OutputDebugStringA(outcome.message.c_str());
        return false;
    }
    bool initializing = !impl_;
    try {
        if (!impl_) { impl_ = std::make_unique<Impl>(); impl_->initialize(); }
        initializing = false;
        auto& c = *impl_;
        c.deviceOomTierMask = deviceOomTierMask_;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> sharedTex;
        D3D11_TEXTURE2D_DESC sharedTexDesc{};
        if (!openSharedPhotoSurface(c.device.Get(), c.isSoftwareAdapter, c.hasAdapterLuid, c.adapterLuid,
                params.gpuSurface, width, height, sharedTex, sharedTexDesc, outcome)) {
            return false;
        }
        std::unique_ptr<ScopedFilterContext> localFilterScope;
        if (auto* extCtx = ScopedFilterContext::current()) {
            if (extCtx->nativeDevice != c.device.Get() || extCtx->nativeQueue != c.context.Get()) {
                extCtx->device.reset();
                extCtx->nativeDevice = c.device.Get();
                extCtx->nativeQueue = c.context.Get();
            }
        } else {
            c.ownedFilterCtx.nativeDevice = c.device.Get();
            c.ownedFilterCtx.nativeQueue = c.context.Get();
            localFilterScope = std::make_unique<ScopedFilterContext>(&c.ownedFilterCtx);
        }
        c.prepareShaderParams(input, inputSpace, params, width, height, revision, setup);
        if (!c.buildAndCheckExecutionPlan(params, width, height, tierFloor_, setup, outcome)) {
            return false;
        }

        bool ok = false;
        if (c.lastPlan.tier == GpuExecutionTier::Resident) {
            ok = c.renderResidentPath(input, params, width, height, revision, setup,
                sharedTex.Get(), sharedTexDesc, output, outcome);
        } else if (c.lastPlan.tier == GpuExecutionTier::PartialResident) {
            ok = c.renderPartialResidentPath(input, params, width, height, setup, output, outcome);
        } else {
            ok = c.renderBandedPath(input, params, width, height, revision, setup, output, outcome);
        }
        if (ok) {
            c.localMaskBrushPool.confirmFrame();
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
        } else {
            c.localMaskBrushPool.discardUnconfirmedFrame();
        }
        return ok;
    } catch (const ProcessingCancelled&) {
        if (impl_) {
            impl_->localMaskBrushPool.discardUnconfirmedFrame();
            if (impl_->lastPlan.tier != GpuExecutionTier::Resident) {
                impl_->releaseBandScratch();
            }
        }
        throw;
    } catch (const std::bad_alloc&) {
        if (impl_) impl_->localMaskBrushPool.discardUnconfirmedFrame();
        throw;
    } catch (const GpuUnavailableError& error) {
        OutputDebugStringA(error.what());
        initUnavailable_ = true;
        lastInitError_ = error.what();
        retry_.failed(d3d11RetryNow());
        if (auto* extCtx = ScopedFilterContext::current()) {
            extCtx->device.reset();
            extCtx->nativeDevice = nullptr;
            extCtx->nativeQueue = nullptr;
        }
        impl_.reset();
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::NoAdapter, error.what()};
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        OutputDebugStringA(error.what());
        if (impl_) {
            impl_->localMaskBrushPool.discardUnconfirmedFrame();
            if (impl_->lastPlan.tier != GpuExecutionTier::Resident) {
                impl_->releaseBandScratch();
            }
        }
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, error.what()};
        return false;
    } catch (const std::exception& error) {
        OutputDebugStringA(error.what());
        if (!initializing && d3d11OutOfMemory(error) && impl_ && impl_->device &&
            SUCCEEDED(d3d11DeviceStatus(*impl_->device.Get()))) {
            impl_->releaseSourceCache();
            impl_->releaseWorkspace();
            outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::VramBudget, error.what()};
            return false;
        }
        if (initializing || d3d11LostDevice(error) ||
            (impl_ && impl_->device && FAILED(d3d11DeviceStatus(*impl_->device.Get())))) {
            initUnavailable_ = false;
            lastInitError_ = error.what();
            retry_.failed(d3d11RetryNow());
            if (auto* extCtx = ScopedFilterContext::current()) {
                extCtx->device.reset();
                extCtx->nativeDevice = nullptr;
                extCtx->nativeQueue = nullptr;
            }
            impl_.reset();
        } else if (impl_) {
            impl_->localMaskBrushPool.discardUnconfirmedFrame();
        }
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
        return false;
    }
}

void D3D11PhotoRenderer::Impl::runClarityV5Resident(
    Buffer*& cur, const std::function<Buffer&()>& nextSlot, uint32_t pw, uint32_t ph,
    int diagSrcW, int diagSrcH, const RenderParams& params, const PhotoPreparedSetup& setup,
    uint64_t clarityKey, const Buffer* weightBuf) {
    ensureAtmoShaders();
    const TargetGamut gamut = static_cast<TargetGamut>(setup.targetGamut);
    auto buildOrLoad = [&](Buffer& srcBuf, uint64_t key, bool isMaskSlot,
                           const ClarityField* pre, SpatialGpuParams& spOut) {
        Buffer& slotBuf = isMaskSlot ? maskClarityField : clarityField;
        uint64_t& slotKey = isMaskSlot ? maskClarityGpuKey : clarityGpuKey;
        SpatialGpuParams& slotParams = isMaskSlot ? maskClarityParamsCache : clarityParamsCache;
        ClarityField* cpuCache = isMaskSlot ? params.maskClarityCache : params.clarityCache;
        spOut = {}; spOut.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
        if (pre && !pre->empty()) {
            std::vector<float> d; packClarityFieldBuffer(*pre, d, spOut);
            allocateTyped(slotBuf, d.size(), sizeof(float), true);
            writeBytes(slotBuf, d.data(), d.size() * sizeof(float));
            slotKey = 0; return;
        }
        const auto [awI, ahI] = clarityV5SmallSize(static_cast<int>(pw), static_cast<int>(ph));
        const uint32_t aw = static_cast<uint32_t>(awI), ah = static_cast<uint32_t>(ahI);
        const size_t n = static_cast<size_t>(aw) * ah;
        const size_t fieldBytes = (((n * 3u) + 1u) & ~size_t(1u)) * sizeof(float);
        if (key != 0 && slotKey == key && slotBuf.bytes >= fieldBytes &&
            slotParams.flags[1] == aw && slotParams.flags[2] == ah &&
            ((slotParams.flags[0] & 2u) != 0u) && (((slotParams.flags[0] >> 2u) & 3u) == setup.targetGamut)) {
            spOut = slotParams; spOut.stage = static_cast<uint32_t>(SpatialKernel::Clarity); return;
        }
        if (cpuCache && key != 0 &&
            cpuCache->version == ProcessingVersion::BasicV5 && cpuCache->targetGamut == gamut &&
            cpuCache->fingerprint == key && cpuCache->width == awI && cpuCache->height == ahI &&
            !cpuCache->empty()) {
            std::vector<float> d; packClarityFieldBuffer(*cpuCache, d, spOut);
            allocateTyped(slotBuf, d.size(), sizeof(float), true);
            writeBytes(slotBuf, d.data(), d.size() * sizeof(float));
            slotKey = key; slotParams = spOut; return;
        }
        allocateTyped(atmoAnalysis, 1u, sizeof(RGB), true);
        allocateTyped(atmoDark, n, sizeof(float), true);
        allocateTyped(atmoLuma, n, sizeof(float), true);
        D3DAtmoFieldGpuParams ap{};
        ap.srcWidth = pw; ap.srcHeight = ph; ap.aw = aw; ap.ah = ah;
        ap.basicV3 = 4u | ((setup.targetGamut & 3u) << 3u); ap.totalPixels = static_cast<uint32_t>(n);
        { const Buffer* s[6]{&srcBuf}; const Buffer* u[5]{&atmoDark, &atmoAnalysis, nullptr, nullptr, &atmoLuma};
          dispatchAtmo(atmoAnalysisShader.Get(), ap, s, u, ap.totalPixels, 128u, false); }
        std::vector<float> smallL(n), smallE(n);
        withMappedRead(atmoDark, n * sizeof(float), [&](const void* p) { std::memcpy(smallL.data(), p, n * sizeof(float)); });
        withMappedRead(atmoLuma, n * sizeof(float), [&](const void* p) { std::memcpy(smallE.data(), p, n * sizeof(float)); });
        readbacks += 2u;
        ClarityField built;
        buildClarityV5FieldFromSmall(smallL.data(), smallE.data(), awI, ahI, gamut, built);
        std::vector<float> d; packClarityFieldBuffer(built, d, spOut);
        allocateTyped(slotBuf, d.size(), sizeof(float), true);
        writeBytes(slotBuf, d.data(), d.size() * sizeof(float));
        slotKey = key; slotParams = spOut;
        if (cpuCache) {
            const uint64_t nextBuilds = cpuCache->builds + 1u;
            *cpuCache = std::move(built);
            cpuCache->builds = nextBuilds; cpuCache->fingerprint = key;
            cpuCache->sourceWidth = diagSrcW; cpuCache->sourceHeight = diagSrcH;
            cpuCache->workingWidth = static_cast<int>(pw); cpuCache->workingHeight = static_cast<int>(ph);
        }
    };
    SpatialGpuParams spClarity{};
    buildOrLoad(*cur, clarityKey, false, params.precomputedClarity.get(), spClarity);
    if (params.atmosphere.clarity != 0.0f) {
        fillSpatialClarityV5Params(params.atmosphere.clarity, gamut, spClarity);
        fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
        Buffer& dst = nextSlot();
        runSpatialResident(*cur, dst, pw, ph, spClarity, nullptr, &clarityField);
        cur = &dst;
    }
    if (setup.maskClarityV5Active) {
        SpatialGpuParams spMask = spClarity;
        Buffer* mBuf = &clarityField;
        if (params.atmosphere.clarity != 0.0f) {
            uint64_t mKey = clarityKey != 0 ? d3d11_detail::fnvHashVal(clarityKey, params.atmosphere.clarity) : 0;
            if (mKey != 0 && !mixPrecomputedClarityKey(mKey, params.precomputedClarity.get())) mKey = 0;
            buildOrLoad(*cur, mKey, true, params.precomputedMaskClarity.get(), spMask);
            mBuf = &maskClarityField;
        }
        const LocalMaskDehazeV5GpuContext clCtx = LocalMaskDehazeV5GpuContext::makeClarity(
            spMask.flags[1], spMask.flags[2], gamut, weightBuf != nullptr, false);
        runLocalMasksResident(cur, nextSlot, pw, ph, params, nullptr, &clCtx, mBuf, nullptr, weightBuf);
    }
}

}
