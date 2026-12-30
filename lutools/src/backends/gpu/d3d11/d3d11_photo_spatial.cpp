#include "backends/gpu/d3d11/d3d11_photo_internal.h"
#include "domain/color/photo_calibration.h"
#include "domain/gpu_plan/chroma_guided_strips.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace sony2fuji {

using d3d11_detail::checked;
using d3d11_detail::fnvHashVal;

namespace d3d11_detail {

void fillChromaGaussianHalfWeights(float sigma, int radius, float weights[7][4]) noexcept {
    for (int i = 0; i < 7; ++i)
        for (int j = 0; j < 4; ++j) weights[i][j] = 0.0f;
    double sum = 1.0;
    double raw[28]{};
    raw[0] = 1.0;
    const double invTwoVar = 0.5 / (static_cast<double>(sigma) * static_cast<double>(sigma));
    for (int k = 1; k <= radius; ++k) {
        const double w = std::exp(-static_cast<double>(k * k) * invTwoVar);
        raw[k] = w;
        sum += 2.0 * w;
    }
    const double invSum = 1.0 / sum;
    for (int k = 0; k <= radius; ++k) {
        weights[k >> 2][k & 3] = static_cast<float>(raw[k] * invSum);
    }
}

}

void D3D11PhotoRenderer::Impl::uploadSpField(const std::vector<float>* data) {
    if (data && !data->empty()) {
        allocateTyped(spField, data->size(), sizeof(float), false);
        writeBytes(spField, data->data(), data->size() * sizeof(float));
    } else if (spField.bytes == 0) {
        const float dummy[1]{0.0f};
        allocateTyped(spField, 1, sizeof(float), false);
        writeBytes(spField, dummy, sizeof(dummy));
    }
}

void D3D11PhotoRenderer::Impl::dispatchSpatial(
    const SpatialGpuParams& sp, Buffer& srcBuf, Buffer& dstBuf, Buffer& auxBuf, Buffer* fieldOverride) {
    checkProcessingCancellation();
    allocate(dstBuf, static_cast<size_t>(sp.width) * sp.rows, true);
    context->UpdateSubresource(spatialConstants.Get(), 0, nullptr, &sp, 0, 0);
    context->CSSetShader(spatialShader.Get(), nullptr, 0);
    auto cb = spatialConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    Buffer& fieldRef = fieldOverride ? *fieldOverride : spField;
    ID3D11ShaderResourceView* views[3] = {srcBuf.srv.Get(), auxBuf.srv.Get(), fieldRef.srv.Get()};
    context->CSSetShaderResources(0, 3, views);
    auto uav = dstBuf.uav.Get();
    context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context->Dispatch((sp.width + 15u) / 16u, (sp.rows + 15u) / 16u, 1u);
    ID3D11ShaderResourceView* emptyViews[3]{};
    ID3D11UnorderedAccessView* emptyUav = nullptr;
    context->CSSetShaderResources(0, 3, emptyViews);
    context->CSSetUnorderedAccessViews(0, 1, &emptyUav, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::spatialBands(
    const ImageData& input, ImageData& output, SpatialGpuParams spTemplate, uint32_t halo,
    const std::vector<float>* fieldData) {
    uploadSpField(fieldData);
    if (spAux1.bytes == 0) allocate(spAux1, 1, true);
    const uint32_t w = static_cast<uint32_t>(input.width);
    const uint32_t h = static_cast<uint32_t>(input.height);
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(w) * (65535 * 16));
    const PhotoBands plan(w, h, w, h, kPhotoTileBytes, dispatchLimit);
    size_t sourceCap = 0, outputCap = 0;
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, halo);
        sourceCap = std::max(sourceCap, size_t(band.last - band.first + 1) * w);
        outputCap = std::max(outputCap, size_t(band.rows) * w);
        row += band.rows;
    }
    allocate(tileSource, sourceCap, false);
    allocate(processing[0], outputCap, true);
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, halo);
        const uint32_t bandRows = band.last - band.first + 1u;
        write(tileSource, input.pixels.data() + size_t(band.first) * w, size_t(bandRows) * w);
        auto sp = spTemplate;
        sp.width = w; sp.height = h;
        sp.rowOffset = row; sp.rows = band.rows;
        sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
        sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
        dispatchSpatial(sp, tileSource, processing[0], spAux1);
        read(processing[0], output.pixels.data() + size_t(row) * w, size_t(band.rows) * w);
        row += band.rows;
    }
}

void D3D11PhotoRenderer::Impl::spatialTextureBands(
    const ImageData& input, ImageData& output, float sigma, float strength) {
    uploadSpField(nullptr);
    const uint32_t w = static_cast<uint32_t>(input.width);
    const uint32_t h = static_cast<uint32_t>(input.height);
    SpatialGpuParams spBase{};
    spBase.strength = strength;
    fillSpatialGaussianWeights(sigma, 12, spBase);
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(w) * (65535 * 16));
    const PhotoBands plan(w, h, w, h, kPhotoTileBytes, dispatchLimit);
    size_t sourceCap = 0, outputCap = 0;
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, spBase.radius);
        sourceCap = std::max(sourceCap, size_t(band.last - band.first + 1) * w);
        outputCap = std::max(outputCap, size_t(band.rows) * w);
        row += band.rows;
    }
    allocate(tileSource, sourceCap, false);
    allocate(spAux1, sourceCap, true);
    allocate(processing[0], outputCap, true);
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, spBase.radius);
        const uint32_t bandRows = band.last - band.first + 1u;
        write(tileSource, input.pixels.data() + size_t(band.first) * w, size_t(bandRows) * w);
        auto spH = spBase;
        spH.width = w; spH.height = h;
        spH.rowOffset = band.first; spH.rows = bandRows;
        spH.srcRowOffset = band.first; spH.auxRowOffset = band.first;
        spH.bandDims[0] = bandRows; spH.bandDims[1] = bandRows;
        spH.stage = static_cast<uint32_t>(SpatialKernel::TextureBlurH);
        dispatchSpatial(spH, tileSource, spAux1, tileSource);
        auto spV = spH;
        spV.rowOffset = row; spV.rows = band.rows;
        spV.stage = static_cast<uint32_t>(SpatialKernel::TextureApplyV);
        dispatchSpatial(spV, tileSource, processing[0], spAux1);
        read(processing[0], output.pixels.data() + size_t(row) * w, size_t(band.rows) * w);
        row += band.rows;
    }
}

void D3D11PhotoRenderer::Impl::spatialSharpenV2Bands(
    const ImageData& input, ImageData& output, float amount, const SharpenV2Options& opts, bool unbounded) {
    uploadSpField(nullptr);
    const uint32_t w = static_cast<uint32_t>(input.width);
    const uint32_t h = static_cast<uint32_t>(input.height);
    const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
    SpatialGpuParams spSharp{};
    fillSpatialSharpenV2Params(amount, opts, spSharp, unbounded);
    fillSpatialGaussianWeights(radius, 9, spSharp);
    const uint32_t rMask = opts.masking > 0.0f
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * radius)), 1, 5))
        : 0u;
    const uint32_t halo = rMask + std::max(spSharp.radius, 1u) + 1u;
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(w) * (65535 * 16));
    const PhotoBands plan(w, h, w, h, kPhotoTileBytes, dispatchLimit);
    size_t sourceCap = 0, outputCap = 0;
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, halo);
        sourceCap = std::max(sourceCap, size_t(band.last - band.first + 1) * w);
        outputCap = std::max(outputCap, size_t(band.rows) * w);
        row += band.rows;
    }
    allocate(tileSource, sourceCap, false);
    allocate(spAux1, sourceCap, true);
    allocate(spAux2, sourceCap, true);
    allocate(processing[0], outputCap, true);
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, halo);
        const uint32_t bandRows = band.last - band.first + 1u;
        write(tileSource, input.pixels.data() + size_t(band.first) * w, size_t(bandRows) * w);
        auto sp = spSharp;
        sp.width = w; sp.height = h;
        sp.rowOffset = band.first; sp.rows = bandRows;
        sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
        sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
        sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepH);
        dispatchSpatial(sp, tileSource, spAux1, tileSource);
        sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepV);
        dispatchSpatial(sp, spAux1, spAux2, spAux1);
        Buffer* auxPtr = &spAux2;
        auto spApply = sp;
        if (rMask > 0u) {
            auto spMask = sp;
            fillSpatialGaussianWeights(0.5f * radius, 5, spMask);
            spMask.stage = static_cast<uint32_t>(SpatialKernel::SharpenMaskH);
            dispatchSpatial(spMask, spAux2, spAux1, spAux2);
            auxPtr = &spAux1;
            spApply = spMask;
        }
        spApply.rowOffset = row; spApply.rows = band.rows;
        spApply.stage = static_cast<uint32_t>(SpatialKernel::SharpenApply);
        dispatchSpatial(spApply, tileSource, processing[0], *auxPtr);
        read(processing[0], output.pixels.data() + size_t(row) * w, size_t(band.rows) * w);
        row += band.rows;
    }
}

void D3D11PhotoRenderer::Impl::runSpatialResident(
    Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
    SpatialGpuParams sp, const std::vector<float>* fieldData, Buffer* fieldOverride) {
    if (!fieldOverride) uploadSpField(fieldData);
    if (spAux1.bytes == 0) allocate(spAux1, 1, true);
    sp.width = w; sp.height = h;
    sp.rowOffset = 0u; sp.rows = h;
    sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
    sp.bandDims[0] = h; sp.bandDims[1] = h;
    dispatchSpatial(sp, srcBuf, dstBuf, spAux1, fieldOverride);
}

void D3D11PhotoRenderer::Impl::runTextureResident(
    Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, float sigma, float strength) {
    uploadSpField(nullptr);
    const size_t count = static_cast<size_t>(w) * h;
    allocate(spAux1, count, true);
    SpatialGpuParams sp{};
    sp.width = w; sp.height = h;
    sp.rowOffset = 0u; sp.rows = h;
    sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
    sp.bandDims[0] = h; sp.bandDims[1] = h;
    sp.strength = strength;
    fillSpatialGaussianWeights(sigma, 12, sp);
    sp.stage = static_cast<uint32_t>(SpatialKernel::TextureBlurH);
    dispatchSpatial(sp, srcBuf, spAux1, srcBuf);
    sp.stage = static_cast<uint32_t>(SpatialKernel::TextureApplyV);
    dispatchSpatial(sp, srcBuf, dstBuf, spAux1);
}

void D3D11PhotoRenderer::Impl::runSharpenV2Resident(
    Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
    float amount, const SharpenV2Options& opts, bool unbounded) {
    uploadSpField(nullptr);
    const size_t count = static_cast<size_t>(w) * h;
    allocate(spAux1, count, true);
    allocate(spAux2, count, true);
    const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
    SpatialGpuParams sp{};
    sp.width = w; sp.height = h;
    sp.rowOffset = 0u; sp.rows = h;
    sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
    sp.bandDims[0] = h; sp.bandDims[1] = h;
    fillSpatialSharpenV2Params(amount, opts, sp, unbounded);
    fillSpatialGaussianWeights(radius, 9, sp);
    const uint32_t rMask = opts.masking > 0.0f
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * radius)), 1, 5))
        : 0u;
    sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepH);
    dispatchSpatial(sp, srcBuf, spAux1, srcBuf);
    sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepV);
    dispatchSpatial(sp, spAux1, spAux2, spAux1);
    Buffer* auxPtr = &spAux2;
    auto spApply = sp;
    if (rMask > 0u) {
        auto spMask = sp;
        fillSpatialGaussianWeights(0.5f * radius, 5, spMask);
        spMask.stage = static_cast<uint32_t>(SpatialKernel::SharpenMaskH);
        dispatchSpatial(spMask, spAux2, spAux1, spAux2);
        auxPtr = &spAux1;
        spApply = spMask;
    }
    spApply.stage = static_cast<uint32_t>(SpatialKernel::SharpenApply);
    dispatchSpatial(spApply, srcBuf, dstBuf, *auxPtr);
}

void D3D11PhotoRenderer::Impl::dispatchBasicField(
    D3DBasicFieldGpuParams p, Buffer* srcRgb, Buffer* srcF2, Buffer& dstF2, uint32_t count) {
    ensureBasicFieldShader();
    context->CSSetShader(basicFieldShader.Get(), nullptr, 0);
    auto cb = basicFieldConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* views[2] = {
        srcRgb ? srcRgb->srv.Get() : nullptr,
        srcF2 ? srcF2->srv.Get() : nullptr
    };
    auto uav = dstF2.uav.Get();
    context->CSSetShaderResources(0, 2, views);
    context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    constexpr uint32_t kChunk = 65535u * 128u;
    for (uint32_t off = 0; off < count; off += kChunk) {
        checkProcessingCancellation();
        const uint32_t chunk = std::min(kChunk, count - off);
        p.baseIndex = off;
        context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
        context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
    }
    ID3D11ShaderResourceView* emptyViews[2]{};
    ID3D11UnorderedAccessView* emptyUav = nullptr;
    context->CSSetShaderResources(0, 2, emptyViews);
    context->CSSetUnorderedAccessViews(0, 1, &emptyUav, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::buildBasicFieldGpu(
    Buffer& srcRgb, uint32_t srcW, uint32_t srcH, uint32_t fw, uint32_t fh,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& unitWb, float scalarExp,
    uint64_t sourceRev, const RenderParams& params) {
    const size_t bfCount = static_cast<size_t>(fw) * fh;
    allocateTyped(basicBaseField, bfCount, sizeof(float) * 2, true);
    allocateTyped(basicField, bfCount, sizeof(float) * 2, true);
    const float varianceEps = basicToneFieldVarianceEps(params.processingVersion);
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(params.processingVersion, !params.displayInput);
    const RGB effectiveWb = unrollLuma
        ? RGB(unitWb.r * scalarExp, unitWb.g * scalarExp, unitWb.b * scalarExp)
        : unitWb;
    const uint32_t unrollFlag = unrollLuma ? 1u : 0u;
    uint64_t bfKey = 0;
    if (sourceRev != 0 && !params.spotHeal.active() && !params.basicToneGpuAfterCalibration) {
        bfKey = 14695981039346656037ull;
        bfKey = fnvHashVal(bfKey, sourceRev);
        bfKey = fnvHashVal(bfKey, srcW);
        bfKey = fnvHashVal(bfKey, srcH);
        bfKey = fnvHashVal(bfKey, fw);
        bfKey = fnvHashVal(bfKey, fh);
        bfKey = fnvHashVal(bfKey, toSrgb);
        bfKey = fnvHashVal(bfKey, effectiveWb);
        bfKey = fnvHashVal(bfKey, varianceEps);
        bfKey = fnvHashVal(bfKey, unrollFlag);
        bfKey = fnvHashVal(bfKey, sony2fuji::fnvHashSpotHeal(params.spotHeal));
    }
    const bool bfHit = bfKey != 0 && bfKey == basicFieldGpuKey &&
        basicBaseField.bytes >= bfCount * sizeof(float) * 2;
    const uint32_t bfRadius = static_cast<uint32_t>(
        std::max(1, static_cast<int>(std::lround(std::max(fw, fh) * 0.025))));
    D3DBasicFieldGpuParams p{};
    p.srcWidth = srcW;
    p.srcHeight = srcH;
    p.fieldWidth = fw;
    p.fieldHeight = fh;
    p.radius = bfRadius;
    p.log2Exposure = unrollLuma ? 0.0f : std::log2(std::max(scalarExp, 1e-7f));
    for (int r = 0; r < 3; ++r)
        for (int col = 0; col < 3; ++col) p.matrixRows[r][col] = toSrgb[r][col];
    p.matrixRows[0][3] = unrollLuma ? 1.0f : 0.0f;
    p.wb[0] = effectiveWb.r; p.wb[1] = effectiveWb.g; p.wb[2] = effectiveWb.b; p.wb[3] = varianceEps;
    const uint32_t total = static_cast<uint32_t>(bfCount);
    if (!bfHit) {
        allocateTyped(basicTmpField, bfCount, sizeof(float) * 2, true);
        allocateTyped(basicScratchField, bfCount, sizeof(float) * 2, true);
        p.stage = 0u; dispatchBasicField(p, &srcRgb, nullptr, basicTmpField, total);
        p.stage = 1u; dispatchBasicField(p, nullptr, &basicTmpField, basicScratchField, total);
        p.stage = 2u; dispatchBasicField(p, nullptr, &basicScratchField, basicTmpField, total);
        p.stage = 1u; dispatchBasicField(p, nullptr, &basicTmpField, basicScratchField, total);
        p.stage = 3u; dispatchBasicField(p, nullptr, &basicScratchField, basicBaseField, total);
        basicFieldGpuKey = bfKey;
        cachedBasicField.reset();
        if (params.basicToneFieldBuildCounter) {
            ++(*params.basicToneFieldBuildCounter);
        }
    }
    p.stage = 4u;
    dispatchBasicField(p, nullptr, &basicBaseField, basicField, total);
}

void D3D11PhotoRenderer::Impl::buildAndUploadBasicField(
    const RenderParams& params, const RGB* srcPixels, int srcW, int srcH,
    const ColorConverter::Matrix3x3& mat, const RGB& exposureWb,
    bool applyCalibBeforeField, Parameters& targetParams,
    BasicToneGuideQuantiles* outQuantiles) {
    const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : srcW;
    const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : srcH;
    const PreparedCameraCalibration prepCal = prepareCameraCalibration(params.calibration);
    const float varianceEps = basicToneFieldVarianceEps(params.processingVersion);
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(params.processingVersion, !params.displayInput);
    const bool applyDv5 = applyCalibBeforeField && params.displayV5ExpWb.active;
    const RGB buildWb = applyDv5 ? RGB(1.0f, 1.0f, 1.0f) : exposureWb;
    const std::pair<const DisplayV5ExposureWbParams*, const PreparedCameraCalibration*> postCtx{
        applyDv5 ? &params.displayV5ExpWb : nullptr,
        (applyCalibBeforeField && prepCal.active) ? &prepCal : nullptr
    };
    auto applyPost = +[](const RGB& linear, const void* ctx) -> RGB {
        const auto& c = *static_cast<const std::pair<const DisplayV5ExposureWbParams*, const PreparedCameraCalibration*>*>(ctx);
        RGB r = c.first ? applyDisplayV5ExposureWb(linear, *c.first) : linear;
        return c.second ? applyCameraCalibrationPixel(r, *c.second) : r;
    };
    const BasicToneV3Field field = buildBasicToneV3Field(srcPixels, srcW, srcH, mat, buildWb,
        (postCtx.first || postCtx.second) ? applyPost : nullptr, &postCtx,
        diagW, diagH, varianceEps, unrollLuma);
    const size_t n = field.slope.size();
    std::vector<float> packed(n * 2u);
    for (size_t i = 0; i < n; ++i) {
        packed[i * 2u] = field.slope[i];
        packed[i * 2u + 1u] = field.intercept[i];
    }
    targetParams.basicV3[2] = static_cast<uint32_t>(field.width);
    targetParams.basicV3[3] = static_cast<uint32_t>(field.height);
    if (outQuantiles && field.guideQuantiles.valid) {
        *outQuantiles = field.guideQuantiles;
    }
    if (field.guideQuantiles.valid && usesBasicV5Controls(params.processingVersion)) {
        const auto btV5 = resolveGpuBasicToneV5GainParams(params, field.guideQuantiles);
        targetParams.contrastV5[3] = 0.0f;
        targetParams.basicToneV5A[0] = btV5.sLo; targetParams.basicToneV5A[1] = btV5.sSpan;
        targetParams.basicToneV5A[2] = btV5.sCoeff; targetParams.basicToneV5A[3] = btV5.hLo;
        targetParams.basicToneV5B[0] = btV5.hSpan; targetParams.basicToneV5B[1] = btV5.hCoeff;
        targetParams.basicToneV5B[2] = btV5.displayMix; targetParams.basicToneV5B[3] = 0.0f;
    }
    cachedBasicField.reset();
    basicFieldGpuKey = 0;
    allocateTyped(basicField, n, sizeof(float) * 2u, false);
    writeBytes(basicField, packed.data(), packed.size() * sizeof(float));
    if (params.basicToneFieldBuildCounter) {
        ++(*params.basicToneFieldBuildCounter);
    }
}

void D3D11PhotoRenderer::Impl::buildBasicFieldCpuFallback(
    const GpuSourceSpan& input, const RenderParams& params,
    const ColorConverter::Matrix3x3& toSrgb, Parameters& p) {
    const RGB unitWb = params.computeBasicToneFieldOnGpu ? params.basicToneGpuUnitWB : RGB{1.0f, 1.0f, 1.0f};
    const float scalarExp = params.computeBasicToneFieldOnGpu ? params.basicToneGpuScalarExposure : 1.0f;
    const RGB exposureWb(scalarExp * unitWb.r, scalarExp * unitWb.g, scalarExp * unitWb.b);
    buildAndUploadBasicField(params, input.pixels, input.width, input.height, toSrgb, exposureWb,
        params.basicToneGpuAfterCalibration, p);
}

void D3D11PhotoRenderer::Impl::dispatchAtmo(
    ID3D11ComputeShader* sh, D3DAtmoFieldGpuParams p,
    const Buffer* srvs[6], const Buffer* uavs[5],
    uint32_t dispatchCount, uint32_t groupSize, bool explicitGroups) {
    context->CSSetShader(sh, nullptr, 0);
    auto cb = atmoConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* sViews[6]{};
    for (int i = 0; i < 6; ++i) sViews[i] = srvs[i] ? srvs[i]->srv.Get() : nullptr;
    ID3D11UnorderedAccessView* uViews[5]{};
    for (int i = 0; i < 5; ++i) uViews[i] = uavs[i] ? uavs[i]->uav.Get() : nullptr;
    context->CSSetShaderResources(0, 6, sViews);
    context->CSSetUnorderedAccessViews(0, 5, uViews, nullptr);
    if (explicitGroups) {
        checkProcessingCancellation();
        context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
        context->Dispatch(dispatchCount, 1u, 1u);
    } else {
        const uint32_t kChunk = 65535u * groupSize;
        for (uint32_t off = 0; off < dispatchCount; off += kChunk) {
            checkProcessingCancellation();
            const uint32_t chunk = std::min(kChunk, dispatchCount - off);
            p.baseIndex = off;
            context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
            context->Dispatch((chunk + groupSize - 1u) / groupSize, 1u, 1u);
        }
    }
    ID3D11ShaderResourceView* emptyS[6]{};
    ID3D11UnorderedAccessView* emptyU[5]{};
    context->CSSetShaderResources(0, 6, emptyS);
    context->CSSetUnorderedAccessViews(0, 5, emptyU, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::buildDehazeAnalysisGpu(
    Buffer& currentRgb, uint32_t pw, uint32_t ph, uint32_t aw, uint32_t ah,
    ProcessingVersion version, uint32_t targetGamut, SpatialGpuParams& outTemplate) {
    ensureAtmoShaders();
    const bool basicV3Atmo = usesBasicV3Controls(version);
    const bool basicV5Atmo = usesBasicV5Controls(version);
    const size_t atmoCount = static_cast<size_t>(aw) * ah;
    constexpr uint32_t kNumAirGroups = 64u;
    allocateTyped(atmoAnalysis, atmoCount, sizeof(RGB), true);
    allocateTyped(atmoDark, atmoCount, sizeof(float), true);
    allocateTyped(atmoLuma, atmoCount, sizeof(float), true);
    allocateTyped(atmoTmp1, atmoCount, sizeof(float), true);
    allocateTyped(atmoTmp4A, atmoCount, sizeof(float) * 4u, true);
    allocateTyped(atmoTmp4B, atmoCount, sizeof(float) * 4u, true);
    allocateTyped(atmoHist, 4096u, sizeof(uint32_t), true);
    allocateTyped(atmoState, 4u, sizeof(uint32_t), true);
    allocateTyped(atmoPartials, kNumAirGroups * 2u, sizeof(float) * 4u, true);
    allocateTyped(dehazeField, ((atmoCount * 3u + 3u) + 1u) & ~size_t(1u), sizeof(float), true);
    std::vector<uint32_t> zeroHist(4096u, 0u);
    writeBytes(atmoHist, zeroHist.data(), zeroHist.size() * sizeof(uint32_t));

    const int longEdge = static_cast<int>(std::max(aw, ah));
    const uint32_t dRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.0075))));
    const uint32_t r2 = basicV5Atmo ? static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.03)))) : dRadius;
    const uint32_t gRadius = basicV5Atmo ? static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.06)))) : (2u * dRadius);
    const uint32_t v5Bits = basicV5Atmo ? (2u | ((targetGamut & 3u) << 3u)) : 0u;
    D3DAtmoFieldGpuParams ap{};
    ap.srcWidth = pw; ap.srcHeight = ph; ap.aw = aw; ap.ah = ah;
    ap.radius = dRadius; ap.basicV3 = v5Bits; ap.epsilon = 0.001f;
    ap.minTransmission = basicV5Atmo ? 0.06f : (basicV3Atmo ? 0.2f : 0.5f);
    ap.topCount = static_cast<uint32_t>(std::max<size_t>(1, atmoCount / (basicV5Atmo ? 200u : 500u)));
    ap.totalPixels = static_cast<uint32_t>(atmoCount);
    ap.numGroups = kNumAirGroups;
    const uint32_t total = ap.totalPixels;

    { const Buffer* s[6]{&currentRgb}; const Buffer* u[5]{&atmoDark, &atmoAnalysis, nullptr, nullptr, &atmoLuma};
      dispatchAtmo(atmoAnalysisShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{&atmoTmp1};
      dispatchAtmo(atmoMinHShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, &atmoTmp1}; const Buffer* u[5]{&atmoDark};
      dispatchAtmo(atmoMinVShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{nullptr, nullptr, nullptr, &atmoHist};
      dispatchAtmo(atmoDarkHistShader.Get(), ap, s, u, total, 256u, false); }
    { const Buffer* s[6]{nullptr, &atmoDark, nullptr, nullptr, &atmoHist}; const Buffer* u[5]{nullptr, nullptr, nullptr, &atmoState};
      dispatchAtmo(atmoFindThreshShader.Get(), ap, s, u, 1u, 128u, true); }
    { const Buffer* s[6]{&atmoAnalysis, &atmoDark, nullptr, nullptr, &atmoState}; const Buffer* u[5]{nullptr, nullptr, &atmoPartials};
      dispatchAtmo(atmoSumPartialsShader.Get(), ap, s, u, kNumAirGroups, 256u, true); }
    { const Buffer* s[6]{nullptr, nullptr, &atmoPartials, nullptr, &atmoState}; const Buffer* u[5]{&dehazeField};
      dispatchAtmo(atmoFinalizeAirShader.Get(), ap, s, u, 1u, 1u, true); }
    { const Buffer* s[6]{&atmoAnalysis, nullptr, nullptr, &dehazeField}; const Buffer* u[5]{&atmoDark};
      dispatchAtmo(atmoNormDarkShader.Get(), ap, s, u, total, 128u, false); }
    ap.radius = r2;
    { const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{&atmoTmp1};
      dispatchAtmo(atmoMinHShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, &atmoTmp1}; const Buffer* u[5]{&atmoDark};
      dispatchAtmo(atmoMinVShader.Get(), ap, s, u, total, 128u, false); }
    Buffer* guideInput = &atmoTmp1;
    if (basicV5Atmo) {
        ap.basicV3 = v5Bits | 4u;
        { const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{&atmoTmp1};
          dispatchAtmo(atmoMinHShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, &atmoTmp1}; const Buffer* u[5]{&atmoDark};
          dispatchAtmo(atmoMinVShader.Get(), ap, s, u, total, 128u, false); }
        ap.basicV3 = v5Bits;
        guideInput = &atmoDark;
    } else {
        const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{&atmoTmp1};
        dispatchAtmo(atmoTransShader.Get(), ap, s, u, total, 128u, false);
    }
    ap.radius = gRadius;
    { const Buffer* s[6]{nullptr, &atmoLuma, nullptr, guideInput}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4A};
      dispatchAtmo(atmoBox4HShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4A}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4B};
      dispatchAtmo(atmoBox4VShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4B}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4A};
      dispatchAtmo(atmoBox4HVecShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4A, nullptr, nullptr, &atmoTmp4B}; const Buffer* u[5]{&dehazeField};
      dispatchAtmo(atmoBox4VPackShader.Get(), ap, s, u, total, 128u, false); }

    outTemplate = {};
    outTemplate.flags[0] = (basicV3Atmo ? 1u : 0u) | (basicV5Atmo ? (2u | ((targetGamut & 3u) << 2u)) : 0u);
    outTemplate.flags[1] = aw;
    outTemplate.flags[2] = ah;
    outTemplate.flags[3] = 0u;
    outTemplate.airlight[3] = -ap.minTransmission;
}

void D3D11PhotoRenderer::Impl::buildClarityFieldGpu(
    Buffer& currentRgb, uint32_t pw, uint32_t ph, uint32_t aw, uint32_t ah,
    bool basicV3Atmo, SpatialGpuParams& outTemplate) {
    ensureAtmoShaders();
    const size_t atmoCount = static_cast<size_t>(aw) * ah;
    allocateTyped(atmoAnalysis, atmoCount, sizeof(RGB), true);
    allocateTyped(atmoDark, atmoCount, sizeof(float), true);
    allocateTyped(atmoLuma, atmoCount, sizeof(float), true);
    allocateTyped(atmoTmp1, atmoCount, sizeof(float), true);
    allocateTyped(atmoTmp4A, atmoCount, sizeof(float) * 4u, true);
    allocateTyped(atmoTmp4B, atmoCount, sizeof(float) * 4u, true);
    allocateTyped(clarityField, atmoCount * 2u, sizeof(float), true);

    const uint32_t cRadius = static_cast<uint32_t>(
        std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.01))));
    const uint32_t medRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(cRadius / 8u)));
    D3DAtmoFieldGpuParams ap{};
    ap.srcWidth = pw; ap.srcHeight = ph; ap.aw = aw; ap.ah = ah;
    ap.radius = medRadius; ap.basicV3 = basicV3Atmo ? 1u : 0u;
    ap.epsilon = basicV3Atmo ? 0.02f : 0.001f;
    ap.totalPixels = static_cast<uint32_t>(atmoCount);
    const uint32_t total = ap.totalPixels;

    { const Buffer* s[6]{&currentRgb}; const Buffer* u[5]{&atmoDark, &atmoAnalysis, nullptr, nullptr, &atmoLuma};
      dispatchAtmo(atmoAnalysisShader.Get(), ap, s, u, total, 128u, false); }
    Buffer* mediumBuf = &atmoLuma;
    if (!basicV3Atmo) {
        { const Buffer* s[6]{nullptr, &atmoLuma}; const Buffer* u[5]{&atmoTmp1};
          dispatchAtmo(atmoBox1HShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, &atmoTmp1}; const Buffer* u[5]{&atmoDark};
          dispatchAtmo(atmoBox1VShader.Get(), ap, s, u, total, 128u, false); }
        mediumBuf = &atmoDark;
    }
    ap.radius = cRadius;
    { const Buffer* s[6]{nullptr, mediumBuf}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4A};
      dispatchAtmo(atmoSelfCoeffShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4A}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4B};
      dispatchAtmo(atmoSelfVCoeffShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4B}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4A};
      dispatchAtmo(atmoBox4HVecShader.Get(), ap, s, u, total, 128u, false); }
    { const Buffer* s[6]{nullptr, mediumBuf, &atmoTmp4A, nullptr, nullptr, &atmoTmp4B}; const Buffer* u[5]{&clarityField};
      dispatchAtmo(atmoPackClarityShader.Get(), ap, s, u, total, 128u, false); }

    outTemplate = {};
    outTemplate.flags[0] = basicV3Atmo ? 1u : 0u;
    outTemplate.flags[1] = aw;
    outTemplate.flags[2] = ah;
    outTemplate.flags[3] = 0u;
}

void D3D11PhotoRenderer::Impl::buildTextureV5FieldGpu(
    Buffer& srcRgb, uint32_t srcW, uint32_t srcH,
    const TextureV5GridParams& grid, int32_t originX, int32_t originY,
    uint32_t targetGamut, bool allowCache, uint64_t cacheKey,
    uint32_t& outGw, uint32_t& outGh, int32_t& outGx0, int32_t& outGy0, TextureV5Field* cachePtr) {
    ensureAtmoShaders();
    const int s = std::max(1, grid.s), q = std::max(1, grid.q);
    auto floorDiv = [](int a, int b) noexcept -> int { const int d = a / b, r = a % b; return (r != 0 && ((r < 0) != (b < 0))) ? (d - 1) : d; };
    outGx0 = floorDiv(originX, s); outGy0 = floorDiv(originY, s);
    outGw = static_cast<uint32_t>(std::max(1, floorDiv(originX + static_cast<int>(srcW) - 1, s) + 1 - outGx0));
    outGh = static_cast<uint32_t>(std::max(1, floorDiv(originY + static_cast<int>(srcH) - 1, s) + 1 - outGy0));
    const size_t gridCount = static_cast<size_t>(outGw) * static_cast<size_t>(outGh);
    const size_t fieldFloats = ((gridCount * 5u) + 1u) & ~size_t(1u);
    const size_t fieldBytes = fieldFloats * sizeof(float);
    if (allowCache && cacheKey != 0 && texV5GpuKey == cacheKey && texV5Field.bytes >= fieldBytes &&
        texV5GridW == outGw && texV5GridH == outGh && texV5Gx0 == outGx0 && texV5Gy0 == outGy0) return;
    texV5GpuKey = 0;
    allocateTyped(atmoTmp4A, gridCount, sizeof(float) * 4u, true);
    allocateTyped(atmoTmp4B, gridCount, sizeof(float) * 4u, true);
    allocateTyped(atmoDark, gridCount, sizeof(float), true);
    allocateTyped(atmoLuma, gridCount, sizeof(float), true);
    allocateTyped(texV5Field, fieldFloats, sizeof(float), true);
    D3DAtmoFieldGpuParams ap{};
    ap.srcWidth = srcW; ap.srcHeight = srcH; ap.aw = outGw; ap.ah = outGh; ap.radius = static_cast<uint32_t>(q);
    ap.basicV3 = (static_cast<uint32_t>(s) & 0xFFu) | ((targetGamut & 3u) << 8u);
    ap.epsilon = static_cast<float>(originX); ap.minTransmission = static_cast<float>(outGy0);
    ap.topCount = static_cast<uint32_t>(originY); ap.numGroups = static_cast<uint32_t>(outGx0);
    ap.totalPixels = static_cast<uint32_t>(gridCount);
    const uint32_t total = ap.totalPixels;
    { const Buffer* sv[6]{&srcRgb}; const Buffer* uv[5]{&atmoDark, nullptr, &atmoTmp4A};
      dispatchAtmo(atmoTexV5DownsampleShader.Get(), ap, sv, uv, total, 128u, false); }
    { const Buffer* sv[6]{nullptr, &atmoDark, &atmoTmp4A}; const Buffer* uv[5]{&atmoLuma, nullptr, &atmoTmp4B};
      dispatchAtmo(atmoTexV5BoxHShader.Get(), ap, sv, uv, total, 128u, false); }
    { const Buffer* sv[6]{nullptr, &atmoLuma, &atmoTmp4B}; const Buffer* uv[5]{&atmoDark, nullptr, &atmoTmp4A};
      dispatchAtmo(atmoTexV5VarPrepVShader.Get(), ap, sv, uv, total, 128u, false); }
    { const Buffer* sv[6]{nullptr, &atmoDark, &atmoTmp4A}; const Buffer* uv[5]{&atmoLuma, nullptr, &atmoTmp4B};
      dispatchAtmo(atmoTexV5FinalHShader.Get(), ap, sv, uv, total, 128u, false); }
    { const Buffer* sv[6]{nullptr, &atmoLuma, &atmoTmp4B}; const Buffer* uv[5]{&texV5Field};
      dispatchAtmo(atmoTexV5FinalVShader.Get(), ap, sv, uv, total, 128u, false); }
    ++texV5FieldBuilds; if (cachePtr) ++cachePtr->builds;
    if (allowCache && cacheKey != 0) {
        texV5GpuKey = cacheKey; texV5GridW = outGw; texV5GridH = outGh; texV5Gx0 = outGx0; texV5Gy0 = outGy0;
    } else { texV5GpuKey = 0; }
}

void D3D11PhotoRenderer::Impl::dispatchChroma(
    ID3D11ComputeShader* sh, D3DChromaGpuParams p,
    const Buffer* srvs[6], const Buffer* uavs[6],
    uint32_t dispatchCount, bool explicitGroups) {
    context->CSSetShader(sh, nullptr, 0);
    auto cb = chromaConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* sViews[6]{};
    for (int i = 0; i < 6; ++i) sViews[i] = srvs[i] ? srvs[i]->srv.Get() : nullptr;
    ID3D11UnorderedAccessView* uViews[6]{};
    for (int i = 0; i < 6; ++i) uViews[i] = uavs[i] ? uavs[i]->uav.Get() : nullptr;
    context->CSSetShaderResources(0, 6, sViews);
    context->CSSetUnorderedAccessViews(0, 6, uViews, nullptr);
    if (explicitGroups) {
        checkProcessingCancellation();
        context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
        context->Dispatch(dispatchCount, 1u, 1u);
    } else {
        constexpr uint32_t kChunk = 65535u * 128u;
        for (uint32_t off = 0; off < dispatchCount; off += kChunk) {
            checkProcessingCancellation();
            const uint32_t chunk = std::min(kChunk, dispatchCount - off);
            p.baseIndex = off;
            context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
            context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
        }
    }
    ID3D11ShaderResourceView* emptyS[6]{};
    ID3D11UnorderedAccessView* emptyU[6]{};
    context->CSSetShaderResources(0, 6, emptyS);
    context->CSSetUnorderedAccessViews(0, 6, emptyU, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::dispatchChromaGuidedStrips(
    const D3DChromaGpuParams& cp, size_t guidedBufBytes,
    Buffer& gBuf, Buffer& inAb, Buffer& outDelta,
    uint32_t gW, uint32_t gH, uint32_t radius, uint32_t isCoarse) {
    const bool planned = chroma_gpu::forEachGuidedStrip(guidedBufBytes, gW, gH, radius,
        [&](const chroma_gpu::GuidedStrip& strip) {
        const uint32_t tRows = strip.outRows;
        const uint32_t bH = strip.srcRows;
        D3DChromaGpuParams gp = cp;
        gp.width = gW; gp.height = gH; gp.bufWidth = gW; gp.bufHeight = bH;
        gp.tileOffsetY = strip.outY0; gp.tileRows = tRows; gp.srcOffsetY = strip.srcY0;
        gp.radius = radius; gp.coarse = isCoarse;
        const uint32_t bufPx = gW * bH;
        { const Buffer* s[6]{&gBuf, &inAb, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedA};
          dispatchChroma(chromaGuideProdShader.Get(), gp, s, u, bufPx, false); }
        gp.channels = 17u;
        { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedA, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedB};
          dispatchChroma(chromaGuideMeanRowsShader.Get(), gp, s, u, bufPx * 17u, false); }
        { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedB, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedA};
          dispatchChroma(chromaGuideMeanColsShader.Get(), gp, s, u, bufPx * 17u, false); }
        { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedA, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedB};
          dispatchChroma(chromaGuideCoeffShader.Get(), gp, s, u, bufPx, false); }
        gp.channels = 8u;
        { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedB, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedA};
          dispatchChroma(chromaGuideMeanRowsShader.Get(), gp, s, u, bufPx * 8u, false); }
        { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedA, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedB};
          dispatchChroma(chromaGuideMeanColsShader.Get(), gp, s, u, bufPx * 8u, false); }
        { const Buffer* s[6]{&gBuf, &inAb, &chromaGuidedB, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &outDelta};
          dispatchChroma(chromaGuideReconstructShader.Get(), gp, s, u, gW * tRows, false); }
        return true;
    });
    if (!planned) throw GpuCapabilityLimitError("D3D11 chroma guided scratch cannot hold one strip");
}

void D3D11PhotoRenderer::Impl::runChromaDenoiseGpu(
    Buffer& currentRgb, Buffer& scratchRgb, uint32_t cw, uint32_t ch, int mode,
    uint32_t targetGamut, bool allowUnbounded) {
    ensureChromaShaders();
    const size_t pxCount = static_cast<size_t>(cw) * ch;
    const uint32_t pCols = std::min<uint32_t>(12u, std::max<uint32_t>(1u, cw / 64u));
    const uint32_t pRows = std::min<uint32_t>(12u, std::max<uint32_t>(1u, ch / 64u));
    const uint32_t pCount = pCols * pRows;
    const size_t guidedBufBytes = chroma_gpu::guidedScratchBytes(cw, ch, mode == 2,
        static_cast<size_t>(budget.legacyResidentBufferBytes));
    const size_t guidedBufFloats = guidedBufBytes / sizeof(float);

    allocateTyped(chromaLab, pxCount, sizeof(RGB), true);
    allocateTyped(chromaAb, pxCount, sizeof(float) * 2u, true);
    allocateTyped(chromaDelta, pxCount, sizeof(float) * 2u, true);
    if (mode == 2) allocateTyped(chromaCand, pxCount, sizeof(float) * 2u, true);
    allocateTyped(chromaTmp2, pxCount, sizeof(float) * 2u, true);
    allocateTyped(chromaTmp3, pxCount, sizeof(RGB), true);
    allocateTyped(chromaScA, pxCount, sizeof(float), true);
    allocateTyped(chromaScB, pxCount, sizeof(float), true);
    allocateTyped(chromaGuidedA, guidedBufFloats, sizeof(float), true);
    allocateTyped(chromaGuidedB, guidedBufFloats, sizeof(float), true);
    allocateTyped(chromaPatchWork, static_cast<size_t>(pCount) * 4096u * 9u, sizeof(float), true);
    allocateTyped(chromaTileNoise, pCount, sizeof(D3DChromaTileNoiseGpu), true);
    allocateTyped(chromaProfile, 1u, sizeof(D3DChromaNoiseProfileGpu), true);
    allocate(scratchRgb, pxCount, true);

    D3DChromaGpuParams cp{};
    cp.width = cw; cp.height = ch; cp.coarse = 0u;
    cp.patchCols = pCols; cp.patchRows = pRows; cp.patchCount = pCount;
    cp.radius = 3u;
    cp.pad0 = (targetGamut & 0xFFu) | ((allowUnbounded || targetGamut != 0u) ? 0x100u : 0u);
    d3d11_detail::fillChromaGaussianHalfWeights(0.7f, 3, cp.weights);
    const uint32_t total = static_cast<uint32_t>(pxCount);

    { const Buffer* s[6]{&currentRgb}; const Buffer* u[6]{&chromaLab};
      dispatchChroma(chromaRgbToLabShader.Get(), cp, s, u, total, false); }
    { const Buffer* s[6]{&chromaLab}; const Buffer* u[6]{nullptr, nullptr, &chromaPatchWork, nullptr, &chromaTileNoise};
      dispatchChroma(chromaEstimatePatchShader.Get(), cp, s, u, pCount, true); }
    { const Buffer* s[6]{nullptr, nullptr, nullptr, nullptr, &chromaTileNoise}; const Buffer* u[6]{nullptr, nullptr, nullptr, nullptr, nullptr, &chromaProfile};
      dispatchChroma(chromaBuildProfileShader.Get(), cp, s, u, 1u, true); }
    { const Buffer* s[6]{&chromaLab, nullptr, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&chromaTmp3, &chromaAb};
      dispatchChroma(chromaExtractBlurHShader.Get(), cp, s, u, total, false); }
    { const Buffer* s[6]{&chromaTmp3, nullptr, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&scratchRgb};
      dispatchChroma(chromaBlurVShader.Get(), cp, s, u, total, false); }

    dispatchChromaGuidedStrips(cp, guidedBufBytes, scratchRgb, chromaAb, chromaDelta, cw, ch, chroma_gpu::kFineRadius, 0u);
    cp.radius = 24u;
    d3d11_detail::fillChromaGaussianHalfWeights(6.0f, 24, cp.weights);
    { const Buffer* s[6]{nullptr, &chromaDelta, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaTmp2};
      dispatchChroma(chromaGaussHShader.Get(), cp, s, u, total, false); }
    { const Buffer* s[6]{nullptr, &chromaTmp2, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaDelta};
      dispatchChroma(chromaGaussVSubShader.Get(), cp, s, u, total, false); }

    cp.radius = 12u;
    d3d11_detail::fillChromaGaussianHalfWeights(3.0f, 12, cp.weights);
    { const Buffer* s[6]{&chromaLab, &chromaAb, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaScA, &chromaScB};
      dispatchChroma(chromaHighPassShader.Get(), cp, s, u, total, false); }
    { const Buffer* s[6]{nullptr, &chromaDelta, &chromaScA, &chromaScB, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaAb};
      dispatchChroma(chromaFineUpdateShader.Get(), cp, s, u, total, false); }

    if (mode == 2) {
        D3DChromaGpuParams copyP = cp;
        copyP.radius = 0u;
        d3d11_detail::fillChromaGaussianHalfWeights(0.7f, 0, copyP.weights);
        copyP.weights[0][0] = 1.0f;
        { const Buffer* s[6]{nullptr, &chromaAb, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaCand};
          dispatchChroma(chromaGaussHShader.Get(), copyP, s, u, total, false); }
        for (uint32_t scaleDiv : chroma_gpu::kCoarseScales) {
            const uint32_t dw = chroma_gpu::coarseExtent(cw, scaleDiv);
            const uint32_t dh = chroma_gpu::coarseExtent(ch, scaleDiv);
            const uint32_t dCount = dw * dh;
            D3DChromaGpuParams dp = cp;
            dp.width = cw; dp.height = ch; dp.bufWidth = dw; dp.bufHeight = dh;
            { const Buffer* s[6]{&chromaLab, &chromaCand, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&chromaTmp3, &chromaTmp2};
              dispatchChroma(chromaCoarseDsShader.Get(), dp, s, u, dCount, false); }
            D3DChromaGpuParams bp = dp;
            bp.width = dw; bp.height = dh; bp.radius = 3u;
            d3d11_detail::fillChromaGaussianHalfWeights(0.7f, 3, bp.weights);
            { const Buffer* s[6]{&chromaTmp3, nullptr, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&scratchRgb};
              dispatchChroma(chromaBlurHShader.Get(), bp, s, u, dCount, false); }
            { const Buffer* s[6]{&scratchRgb, nullptr, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&chromaTmp3};
              dispatchChroma(chromaBlurVShader.Get(), bp, s, u, dCount, false); }
            dispatchChromaGuidedStrips(cp, guidedBufBytes, chromaTmp3, chromaTmp2, chromaDelta, dw, dh, chroma_gpu::kCoarseRadius, 1u);
            { const Buffer* s[6]{nullptr, &chromaDelta, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaCand};
              dispatchChroma(chromaCoarseUsShader.Get(), dp, s, u, total, false); }
        }
        { const Buffer* s[6]{nullptr, &chromaCand, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaAb};
          dispatchChroma(chromaCoarseFinalizeShader.Get(), cp, s, u, total, false); }
    }
    { const Buffer* s[6]{&chromaLab, &chromaAb, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&currentRgb};
      dispatchChroma(chromaLabToRgbShader.Get(), cp, s, u, total, false); }
}

}
