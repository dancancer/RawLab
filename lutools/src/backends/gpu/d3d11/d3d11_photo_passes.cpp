#include "backends/gpu/d3d11/d3d11_photo_internal.h"
#include "backends/gpu/common/prelook_bands.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace sony2fuji {

using d3d11_detail::checked;

namespace d3d11_detail {

D3DGeomCanvas buildD3DGeomCanvas(uint32_t srcW, uint32_t srcH, const GeometryOptions& opt) noexcept {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    const int rotW = (opt.quarter_turns % 2) ? static_cast<int>(srcH) : static_cast<int>(srcW);
    const int rotH = (opt.quarter_turns % 2) ? static_cast<int>(srcW) : static_cast<int>(srcH);
    const double cosine = std::cos(static_cast<double>(opt.straighten_degrees) * kRad);
    const double sine = std::sin(static_cast<double>(opt.straighten_degrees) * kRad);
    const double absSin = std::abs(sine);
    const double perspScale = 1.0 / (1.0 + 0.25 * std::abs(opt.perspective_horizontal) +
        0.25 * std::abs(opt.perspective_vertical));
    const double w = std::max(1, static_cast<int>(std::floor(rotW * perspScale)));
    const double h = std::max(1, static_cast<int>(std::floor(rotH * perspScale)));
    const double scale = std::min(w / (w * cosine + h * absSin), h / (w * absSin + h * cosine));
    const int cw = std::max(1, static_cast<int>(std::floor(w * scale)));
    const int ch = std::max(1, static_cast<int>(std::floor(h * scale)));
    const int left = static_cast<int>(std::floor(static_cast<double>(opt.crop_x) * cw));
    const int top = static_cast<int>(std::floor(static_cast<double>(opt.crop_y) * ch));
    const int right = std::min(cw, std::max(left + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_x) + opt.crop_width) * cw))));
    const int bottom = std::min(ch, std::max(top + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_y) + opt.crop_height) * ch))));

    D3DGeomCanvas res;
    res.outWidth = static_cast<uint32_t>(right - left);
    res.outHeight = static_cast<uint32_t>(bottom - top);
    res.params.srcWidth = srcW;
    res.params.srcHeight = srcH;
    res.params.outWidth = res.outWidth;
    res.params.outHeight = res.outHeight;
    res.params.canvasLeft = left;
    res.params.canvasTop = top;
    res.params.canvasWidth = cw;
    res.params.canvasHeight = ch;
    res.params.rotatedWidth = rotW;
    res.params.rotatedHeight = rotH;
    res.params.quarterTurns = static_cast<uint32_t>(opt.quarter_turns);
    res.params.flipH = opt.flip_horizontal ? 1u : 0u;
    res.params.flipV = opt.flip_vertical ? 1u : 0u;
    res.params.linearExact = (opt.straighten_degrees == 0.0f &&
        opt.perspective_horizontal == 0.0f && opt.perspective_vertical == 0.0f) ? 1u : 0u;
    res.params.cosHi = static_cast<float>(cosine);
    res.params.cosLo = static_cast<float>(cosine - static_cast<double>(res.params.cosHi));
    res.params.sinHi = static_cast<float>(sine);
    res.params.sinLo = static_cast<float>(sine - static_cast<double>(res.params.sinHi));
    res.params.perspH = opt.perspective_horizontal;
    res.params.perspV = opt.perspective_vertical;
    return res;
}

}

void D3D11PhotoRenderer::Impl::dispatchFilterRgb(
    FilterParams fp, Buffer& srcRgb, Buffer* srcFloatB, Buffer& dstRgb) {
    ensureFilterShaders();
    context->CSSetShader(filterRgbShader.Get(), nullptr, 0);
    auto cb = filterConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* views[2] = {srcRgb.srv.Get(), (srcFloatB ? *srcFloatB : filterDummy).srv.Get()};
    ID3D11UnorderedAccessView* uavs[2] = {dstRgb.uav.Get(), nullptr};
    context->CSSetShaderResources(0, 2, views);
    context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    constexpr uint32_t kDispatchLimit = 65535u * 128u;
    for (uint32_t offset = 0; offset < fp.count;) {
        checkProcessingCancellation();
        const uint32_t chunk = std::min(kDispatchLimit, fp.count - offset);
        fp.baseIndex = offset;
        context->UpdateSubresource(filterConstants.Get(), 0, nullptr, &fp, 0, 0);
        context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
        offset += chunk;
    }
    ID3D11ShaderResourceView* emptyViews[2]{};
    ID3D11UnorderedAccessView* emptyUavs[2]{};
    context->CSSetShaderResources(0, 2, emptyViews);
    context->CSSetUnorderedAccessViews(0, 2, emptyUavs, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::dispatchFilterProxy(
    FilterParams fp, Buffer& srcRgb, Buffer* srcA, Buffer* srcB, Buffer& dstA) {
    ensureFilterShaders();
    context->CSSetShader(filterProxyShader.Get(), nullptr, 0);
    auto cb = filterConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* views[3] = {
        srcRgb.srv.Get(),
        (srcA ? *srcA : filterDummy).srv.Get(),
        (srcB ? *srcB : filterDummy).srv.Get()
    };
    ID3D11UnorderedAccessView* uavs[2] = {dstA.uav.Get(), nullptr};
    context->CSSetShaderResources(0, 3, views);
    context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    constexpr uint32_t kDispatchLimit = 65535u * 128u;
    for (uint32_t offset = 0; offset < fp.count;) {
        checkProcessingCancellation();
        const uint32_t chunk = std::min(kDispatchLimit, fp.count - offset);
        fp.baseIndex = offset;
        context->UpdateSubresource(filterConstants.Get(), 0, nullptr, &fp, 0, 0);
        context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
        offset += chunk;
    }
    ID3D11ShaderResourceView* emptyViews[3]{};
    ID3D11UnorderedAccessView* emptyUavs[2]{};
    context->CSSetShaderResources(0, 3, emptyViews);
    context->CSSetUnorderedAccessViews(0, 2, emptyUavs, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::runDetailResident(
    Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, uint32_t direction, float amount, bool unbounded) {
    allocate(dstBuf, static_cast<size_t>(w) * h, true);
    FilterParams fp{};
    fp.width = w; fp.height = h;
    fp.stage = static_cast<uint32_t>(FilterStage::Detail);
    fp.direction = direction;
    fp.strength = direction == 0u ? std::clamp(amount, 0.f, 1.f) : std::clamp(amount, 0.f, 2.f);
    fp.sourceRow = 0u; fp.outputRow = 0u;
    fp.count = w * h;
    fp.roiFullSize[2] = unbounded ? 1u : 0u;
    dispatchFilterRgb(fp, srcBuf, nullptr, dstBuf);
}

void D3D11PhotoRenderer::Impl::runPhotoEffectsResident(
    Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
    const PhotoEffectsOptions& settings, const SubRectMap& roiMap, bool unbounded) {
    allocate(dstBuf, static_cast<size_t>(w) * h, true);
    FilterParams fp{};
    fp.width = w; fp.height = h;
    fp.stage = static_cast<uint32_t>(FilterStage::PhotoEffects);
    fp.direction = static_cast<uint32_t>(settings.grainToneCurve);
    fp.firmThreshold = static_cast<uint32_t>(settings.grainFormatPreset);
    fp.vignette[0] = settings.vignetteAmount; fp.vignette[1] = settings.vignetteMidpoint;
    fp.vignette[2] = settings.vignetteRoundness; fp.vignette[3] = settings.vignetteFeather;
    fp.grain[0] = settings.vignetteHighlights; fp.grain[1] = settings.grainAmount;
    fp.grain[2] = settings.grainSize; fp.grain[3] = settings.grainRoughness;
    fillRoiNormalizedRect(roiMap, fp.roiRect);
    if (roiMap.active()) {
        fp.roiFullSize[0] = static_cast<uint32_t>(roiMap.fullWidth);
        fp.roiFullSize[1] = static_cast<uint32_t>(roiMap.fullHeight);
    }
    fp.roiFullSize[2] = unbounded ? 1u : 0u;
    fp.sourceRow = 0u; fp.outputRow = 0u;
    fp.count = w * h;
    dispatchFilterRgb(fp, srcBuf, nullptr, dstBuf);
}

void D3D11PhotoRenderer::Impl::buildFilmOpticsProxy(
    Buffer& srcBuf, uint32_t w, uint32_t h, bool isBloom,
    float thresh, float radiusParam, uint32_t& outW, uint32_t& outH, size_t& outFloats) {
    const auto geom = computeFilmOpticsProxyGeometry(
        static_cast<int>(w), static_cast<int>(h), radiusParam, isBloom, 1024);
    outW = static_cast<uint32_t>(geom.proxyWidth);
    outH = static_cast<uint32_t>(geom.proxyHeight);
    const uint32_t ch = isBloom ? 3u : 1u;
    const size_t totalPixels = static_cast<size_t>(outW) * outH;
    outFloats = totalPixels * ch;
    allocateTyped(filterProxyA, outFloats, sizeof(float), true);
    allocateTyped(filterProxyTmp, outFloats, sizeof(float), true);
    allocateTyped(filterProxyCore, outFloats, sizeof(float), true);
    allocateTyped(filterProxyTail, outFloats, sizeof(float), true);

    FilterParams ds{};
    ds.width = w; ds.height = h;
    ds.step = outW; ds.level = outH;
    ds.channels = isBloom ? 1u : 0u;
    ds.radius = h;
    ds.sourceRow = 0u; ds.outputRow = 0u;
    ds.count = static_cast<uint32_t>(totalPixels);
    ds.epsilon = thresh;
    ds.stage = static_cast<uint32_t>(FilterStage::FilmOpticsDownsample);
    dispatchFilterProxy(ds, srcBuf, nullptr, nullptr, filterProxyA);

    FilterParams blur{};
    blur.width = outW; blur.height = outH;
    blur.channels = ch;
    blur.count = static_cast<uint32_t>(totalPixels);
    blur.radius = static_cast<uint32_t>(geom.coreRadiusPx);
    blur.sigma = geom.coreSigma;
    blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurH);
    dispatchFilterProxy(blur, srcBuf, &filterProxyA, nullptr, filterProxyTmp);
    blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurV);
    dispatchFilterProxy(blur, srcBuf, &filterProxyTmp, nullptr, filterProxyCore);

    blur.radius = static_cast<uint32_t>(geom.tailRadiusPx);
    blur.sigma = geom.tailSigma;
    blur.direction = 1u;
    blur.strength = 0.40f;
    blur.epsilon = 0.60f;
    blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurH);
    dispatchFilterProxy(blur, srcBuf, &filterProxyCore, nullptr, filterProxyTmp);
    blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurV);
    dispatchFilterProxy(blur, srcBuf, &filterProxyTmp, &filterProxyCore, filterProxyTail);
}

bool D3D11PhotoRenderer::Impl::runFilmOpticsResident(
    Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
    const FilmOpticsOptions& options, const FilmOpticsField* precomputedField,
    const SubRectMap& roiMap, bool unbounded) {
    const bool usePrecomputed = precomputedField && !precomputedField->empty();
    const bool hasHal = options.halationAmount > 0.0f &&
        (!usePrecomputed || (precomputedField->halWidth > 0 && precomputedField->halHeight > 0 &&
                             !precomputedField->halGlow.empty()));
    const bool hasBloom = options.bloomAmount > 0.0f &&
        (!usePrecomputed || (precomputedField->bloomWidth > 0 && precomputedField->bloomHeight > 0 &&
                             !precomputedField->bloomGlow.empty()));
    if (!hasHal && !hasBloom) return false;

    uint32_t halW = 0, halH = 0, bloomW = 0, bloomH = 0;
    size_t halFloats = 0, bloomFloats = 0;
    Buffer* glowBuf = &filterProxyTail;
    uint32_t bloomOffsetFloats = 0u;
    if (usePrecomputed) {
        std::vector<float> packedGlow;
        const size_t hCount = hasHal ? precomputedField->halGlow.size() : 0u;
        const size_t bCount = hasBloom ? precomputedField->bloomGlow.size() : 0u;
        packedGlow.reserve(hCount + bCount);
        if (hasHal) {
            halW = static_cast<uint32_t>(precomputedField->halWidth);
            halH = static_cast<uint32_t>(precomputedField->halHeight);
            packedGlow.insert(packedGlow.end(), precomputedField->halGlow.begin(), precomputedField->halGlow.end());
        }
        bloomOffsetFloats = static_cast<uint32_t>(packedGlow.size());
        if (hasBloom) {
            bloomW = static_cast<uint32_t>(precomputedField->bloomWidth);
            bloomH = static_cast<uint32_t>(precomputedField->bloomHeight);
            packedGlow.insert(packedGlow.end(), precomputedField->bloomGlow.begin(), precomputedField->bloomGlow.end());
        }
        if (packedGlow.empty()) return false;
        allocateTyped(filterGlowCombined, packedGlow.size(), sizeof(float), false);
        writeBytes(filterGlowCombined, packedGlow.data(), packedGlow.size() * sizeof(float));
        glowBuf = &filterGlowCombined;
    } else if (hasHal && hasBloom) {
        const auto bloomGeomPre = computeFilmOpticsProxyGeometry(
            static_cast<int>(w), static_cast<int>(h), options.bloomRadius, true, 1024);
        const size_t expectedBloomFloats =
            static_cast<size_t>(bloomGeomPre.proxyWidth) * static_cast<size_t>(bloomGeomPre.proxyHeight) * 3u;
        buildFilmOpticsProxy(srcBuf, w, h, false, filmOpticsThresholdNorm(options.halationThreshold),
            options.halationRadius, halW, halH, halFloats);
        allocateTyped(filterGlowCombined, halFloats + expectedBloomFloats, sizeof(float), false);
        D3D11_BOX halBox{};
        halBox.right = static_cast<UINT>(halFloats * sizeof(float));
        halBox.bottom = halBox.back = 1;
        context->CopySubresourceRegion(
            filterGlowCombined.data.Get(), 0, 0, 0, 0, filterProxyTail.data.Get(), 0, &halBox);
        buildFilmOpticsProxy(srcBuf, w, h, true, filmOpticsThresholdNorm(options.bloomThreshold),
            options.bloomRadius, bloomW, bloomH, bloomFloats);
        D3D11_BOX bloomBox{};
        bloomBox.right = static_cast<UINT>(bloomFloats * sizeof(float));
        bloomBox.bottom = bloomBox.back = 1;
        context->CopySubresourceRegion(
            filterGlowCombined.data.Get(), 0, static_cast<UINT>(halFloats * sizeof(float)), 0, 0,
            filterProxyTail.data.Get(), 0, &bloomBox);
        checked(d3d11DeviceStatus(*device.Get()));
        glowBuf = &filterGlowCombined;
        bloomOffsetFloats = static_cast<uint32_t>(halFloats);
    } else if (hasHal) {
        buildFilmOpticsProxy(srcBuf, w, h, false, filmOpticsThresholdNorm(options.halationThreshold),
            options.halationRadius, halW, halH, halFloats);
    } else {
        buildFilmOpticsProxy(srcBuf, w, h, true, filmOpticsThresholdNorm(options.bloomThreshold),
            options.bloomRadius, bloomW, bloomH, bloomFloats);
    }

    allocate(dstBuf, static_cast<size_t>(w) * h, true);
    FilterParams comp{};
    comp.width = w; comp.height = h;
    comp.step = halW; comp.level = halH;
    comp.channels = bloomOffsetFloats;
    comp.direction = bloomW; comp.firmThreshold = bloomH;
    comp.strength = filmOpticsAmountNorm(options.halationAmount);
    comp.epsilon = filmOpticsHueNorm(options.halationHue);
    comp.vignette[0] = filmOpticsAmountNorm(options.bloomAmount);
    comp.vignette[1] = hasHal ? 1.0f : 0.0f;
    comp.vignette[2] = hasBloom ? 1.0f : 0.0f;
    fillRoiNormalizedRect(roiMap, comp.roiRect);
    comp.roiFullSize[2] = unbounded ? 1u : 0u;
    comp.sourceRow = 0u; comp.outputRow = 0u;
    comp.count = w * h;
    comp.stage = static_cast<uint32_t>(FilterStage::FilmOpticsComposite);
    dispatchFilterRgb(comp, srcBuf, glowBuf, dstBuf);
    return true;
}

void D3D11PhotoRenderer::Impl::dispatchLocalMask(
    ID3D11ComputeShader* sh, D3DLocalMaskGpuParams p,
    const Buffer* srvs[6], const Buffer* uavs[3], uint32_t dispatchCount, uint32_t maxChunkElems) {
    context->CSSetShader(sh, nullptr, 0);
    auto cb = localMaskConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* sViews[6]{};
    for (int i = 0; i < 6; ++i) sViews[i] = srvs[i] ? srvs[i]->srv.Get() : nullptr;
    ID3D11UnorderedAccessView* uViews[3]{};
    for (int i = 0; i < 3; ++i) uViews[i] = uavs[i] ? uavs[i]->uav.Get() : nullptr;
    context->CSSetShaderResources(0, 6, sViews);
    context->CSSetUnorderedAccessViews(0, 3, uViews, nullptr);
    // 取消抛异常时也要解绑 SRV/UAV，防止下一帧把仍在槽位上的前缀 UAV 当作 SRV 绑定触发 D3D11 读写冲突置空。
    struct UnbindGuard {
        ID3D11DeviceContext* ctx;
        ~UnbindGuard() noexcept {
            ID3D11ShaderResourceView* emptyS[6]{};
            ID3D11UnorderedAccessView* emptyU[3]{};
            ctx->CSSetShaderResources(0, 6, emptyS);
            ctx->CSSetUnorderedAccessViews(0, 3, emptyU, nullptr);
        }
    } unbind{context.Get()};
    const uint32_t kChunk = std::max<uint32_t>(4096u, std::min<uint32_t>(65535u * 128u, maxChunkElems));
    const uint32_t initBase = p.baseIndex;
    for (uint32_t off = 0; off < dispatchCount; off += kChunk) {
        checkProcessingCancellation();
        const uint32_t chunk = std::min(kChunk, dispatchCount - off);
        p.baseIndex = initBase + off;
        context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
        context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
    }
    checked(d3d11DeviceStatus(*device.Get()));
}

uint32_t D3D11PhotoRenderer::Impl::localMaskLayerBandHalo(const LocalMaskGpuLayerDispatchMeta& meta) noexcept {
    uint32_t h = 0u;
    if (meta.hasDehaze) h += meta.dehazeRadius;
    if (meta.hasDenoise) h += 2u;
    if (meta.hasClarity) h += meta.clarityRadius;
    if (meta.hasTexture) h += meta.textureRadius;
    if (meta.hasSharpening) h += meta.sharpenRadius;
    return h;
}

void D3D11PhotoRenderer::Impl::executeLocalMaskLayer(
    uint32_t li, const LocalMaskGpuLayerDispatchMeta& meta, uint32_t w, uint32_t h, uint32_t totalPoints,
    Buffer*& curPtr, const std::function<Buffer&()>& nextSlotFn, const Buffer* prefixBuf,
    const Buffer* dehazeFieldBuf, LocalMaskGpuPassMode postLookPassMode,
    const Buffer* weightBuf, bool bandedWeightSlot0) {
    const size_t totalPixels = static_cast<size_t>(w) * h;
    const uint32_t pixelCount = static_cast<uint32_t>(totalPixels);
    const uint32_t brushChunk = gpuLocalMaskMaxPixelsPerDispatch(meta.directBrushPoints);
    const bool isPostLook = (postLookPassMode == LocalMaskGpuPassMode::PostLookDehaze ||
                             postLookPassMode == LocalMaskGpuPassMode::PostLookContrast ||
                             postLookPassMode == LocalMaskGpuPassMode::PostLookClarity ||
                             postLookPassMode == LocalMaskGpuPassMode::PostLookTexture);
    const Buffer* boundPrefix = (prefixBuf && prefixBuf->srv) ? prefixBuf : &filterDummy;
    const Buffer* boundField = basicField.srv ? &basicField : &filterDummy;
    const Buffer* boundDehaze = (dehazeFieldBuf && dehazeFieldBuf->srv) ? dehazeFieldBuf : &filterDummy;
    D3DLocalMaskGpuParams lp{};
    lp.width = w; lp.height = h;
    lp.layerIndex = li;
    lp.totalPoints = totalPoints;
    if (!isPostLook && meta.savedWeightSlot >= 0 && weightBuf && weightBuf->uav) {
        D3DLocalMaskGpuParams wp = lp;
        wp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::SaveWeight);
        wp.blurRadius = static_cast<uint32_t>(bandedWeightSlot0 ? 0 : meta.savedWeightSlot) * pixelCount;
        const Buffer* srvsW[6]{curPtr, &localMaskDesc, curPtr, boundPrefix, boundField, boundDehaze};
        const Buffer* uavsW[3]{nullptr, nullptr, weightBuf};
        dispatchLocalMask(localMasksExecuteShader.Get(), wp, srvsW, uavsW, pixelCount, brushChunk);
    }
    if (!isPostLook && !meta.hasStage6Work) return;
    if (!meta.hasSpatialOps) {
        Buffer& dst = nextSlotFn();
        allocate(dst, totalPixels, true);
        lp.passMode = static_cast<uint32_t>(postLookPassMode);
        const Buffer* boundSlot3 = (isPostLook && meta.savedWeightSlot >= 0 && weightBuf && weightBuf->srv)
            ? weightBuf : boundPrefix;
        const Buffer* srvs[6]{curPtr, &localMaskDesc, curPtr, boundSlot3, boundField, boundDehaze};
        const Buffer* uavs[3]{&dst, nullptr, nullptr};
        dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvs, uavs, pixelCount, brushChunk);
        curPtr = &dst;
        return;
    }
    lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::PrepSrgb);
    {
        const Buffer* srvs[6]{curPtr, &localMaskDesc, curPtr, boundPrefix, boundField, boundDehaze};
        const Buffer* uavs[3]{&localMaskWork0, nullptr, nullptr};
        dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvs, uavs, pixelCount);
    }
    Buffer* curW = &localMaskWork0;
    Buffer* altW = &localMaskWork1;
    if (meta.hasDehaze) {
        lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurH);
        lp.blurKind = static_cast<uint32_t>(LocalMaskGpuBlurKind::DehazeMin);
        lp.blurRadius = meta.dehazeRadius;
        lp.blurSigma = 1.0f;
        const Buffer* srvsH[6]{curW, &localMaskDesc, curW, boundPrefix, boundField, boundDehaze};
        const Buffer* uavsH[3]{&localMaskAux, nullptr, nullptr};
        dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsH, uavsH, pixelCount);
        lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurVApply);
        const Buffer* srvsV[6]{curW, &localMaskDesc, &localMaskAux, boundPrefix, boundField, boundDehaze};
        const Buffer* uavsV[3]{altW, nullptr, nullptr};
        dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsV, uavsV, pixelCount);
        std::swap(curW, altW);
    }
    if (meta.hasDenoise) {
        lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::Denoise5x5);
        const Buffer* srvsD[6]{curW, &localMaskDesc, curW, boundPrefix, boundField, boundDehaze};
        const Buffer* uavsD[3]{altW, nullptr, nullptr};
        dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsD, uavsD, pixelCount);
        std::swap(curW, altW);
    }
    auto runGauss = [&](LocalMaskGpuBlurKind kind, uint32_t rad, float sigma) {
        lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurH);
        lp.blurKind = static_cast<uint32_t>(kind);
        lp.blurRadius = rad;
        lp.blurSigma = sigma;
        const Buffer* srvsH[6]{curW, &localMaskDesc, curW, boundPrefix, boundField, boundDehaze};
        const Buffer* uavsH[3]{&localMaskAux, nullptr, nullptr};
        dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsH, uavsH, pixelCount);
        lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurVApply);
        const Buffer* srvsV[6]{curW, &localMaskDesc, &localMaskAux, boundPrefix, boundField, boundDehaze};
        const Buffer* uavsV[3]{altW, nullptr, nullptr};
        dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsV, uavsV, pixelCount);
        std::swap(curW, altW);
    };
    if (meta.hasClarity) runGauss(LocalMaskGpuBlurKind::ClarityGaussian, meta.clarityRadius, meta.claritySigma);
    if (meta.hasTexture) runGauss(LocalMaskGpuBlurKind::TextureGaussian, meta.textureRadius, meta.textureSigma);
    if (meta.hasSharpening) runGauss(LocalMaskGpuBlurKind::SharpenGaussian, meta.sharpenRadius, meta.sharpenSigma);
    Buffer& dst = nextSlotFn();
    allocate(dst, totalPixels, true);
    lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::SpatialBlend);
    const Buffer* srvsB[6]{curPtr, &localMaskDesc, curW, boundPrefix, boundField, boundDehaze};
    const Buffer* uavsB[3]{&dst, nullptr, nullptr};
    dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsB, uavsB, pixelCount, brushChunk);
    curPtr = &dst;
}

void D3D11PhotoRenderer::Impl::runLocalMasksResident(
    Buffer*& curPtr, const std::function<Buffer&()>& nextSlotFn,
    uint32_t w, uint32_t h, const RenderParams& params,
    const LocalMaskBasicV5GpuContext* basicV5Ctx,
    const LocalMaskDehazeV5GpuContext* dehazeV5Ctx, const Buffer* dehazeFieldBuf,
    Buffer* savedWeightBufOut, const Buffer* savedWeightBufIn) {
    ensureLocalMaskShaders();
    float lmRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(params.roiMap, lmRoiRect);
    const size_t poolBudget = std::min(kDefaultGpuBrushPrefixPoolBytes,
        budget.maxBufferBytes > 0u ? (budget.maxBufferBytes / 2u) : kDefaultGpuBrushPrefixPoolBytes);
    localMaskBrushPool.setBudgetBytes(poolBudget);
    GpuBrushPrefixFramePlan brushPlan = localMaskBrushPool.planFrame(
        params.localMasks, static_cast<int>(w), static_cast<int>(h), lmRoiRect, true);
    const GpuBrushPrefixFramePlan* brushPlanPtr = &brushPlan;
    const Buffer* prefixPtr = nullptr;
    if (brushPlan.requiredPoolFloats > 0u) {
        const size_t needBytes = static_cast<size_t>(brushPlan.requiredPoolFloats) * sizeof(float);
        if (localMaskPrefix.bytes < needBytes) {
            Buffer grown;
            allocateTyped(grown, brushPlan.requiredPoolFloats, sizeof(float), true);
            if (localMaskPrefix.data && localMaskPrefix.bytes > 0u) {
                D3D11_BOX srcBox{0u, 0u, 0u, static_cast<UINT>(localMaskPrefix.bytes), 1u, 1u};
                context->CopySubresourceRegion(grown.data.Get(), 0u, 0u, 0u, 0u,
                                               localMaskPrefix.data.Get(), 0u, &srcBox);
            }
            localMaskPrefix = std::move(grown);
        }
        prefixPtr = &localMaskPrefix;
    }
    if (!brushPlan.buildDispatches.empty() && prefixPtr) {
        allocateTyped(localMaskBuildDesc, brushPlan.buildDescWords.size(), sizeof(uint32_t), false);
        writeBytes(localMaskBuildDesc, brushPlan.buildDescWords.data(),
                   brushPlan.buildDescWords.size() * sizeof(uint32_t));
        const Buffer* srvs[6]{nullptr, &localMaskBuildDesc, nullptr, nullptr, nullptr, nullptr};
        const Buffer* uavs[3]{nullptr, nullptr, prefixPtr};
        for (const auto& d : brushPlan.buildDispatches) {
            D3DLocalMaskGpuParams bp{};
            bp.width = w; bp.height = h;
            bp.layerIndex = d.jobIndex;
            bp.baseIndex = d.pixelOffset;
            bp.totalPoints = d.pixelCount;
            dispatchLocalMask(localMasksBuildBrushPrefixShader.Get(), bp, srvs, uavs, d.pixelCount);
        }
    }
    LocalMaskGpuPackResult pack;
    if (!packLocalMasksGpuDescriptor(
            params.localMasks, params.precomputedLocalMaskAnchors,
            static_cast<int>(w), static_cast<int>(h), lmRoiRect, pack,
            usesSceneGamutCompression(params.processingVersion), brushPlanPtr,
            usesBasicV5Controls(params.processingVersion), basicV5Ctx, dehazeV5Ctx)) {
        throw GpuCapabilityLimitError("Local masks descriptor packing failed for Direct3D 11");
    }
    const size_t totalPixels = static_cast<size_t>(w) * h;
    const bool needAnchorSample = pack.anyAutoMask && (params.precomputedLocalMaskAnchors == nullptr);
    allocateTyped(localMaskDesc, pack.words.size(), sizeof(uint32_t), true);
    const bool reuseDesc = !needAnchorSample && !localMaskDescNeedsSample &&
        localMaskDescHash == pack.descriptorHash &&
        localMaskDesc.bytes >= pack.words.size() * sizeof(uint32_t);
    if (!reuseDesc) {
        writeBytes(localMaskDesc, pack.words.data(), pack.words.size() * sizeof(uint32_t));
        localMaskDescHash = pack.descriptorHash;
        localMaskDescNeedsSample = needAnchorSample;
    }
    if (needAnchorSample && pack.totalPoints > 0u) {
        D3DLocalMaskGpuParams ap{};
        ap.width = w; ap.height = h;
        ap.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::SampleAnchors);
        ap.totalPoints = pack.totalPoints;
        const Buffer* srvs[6]{curPtr, nullptr, nullptr, nullptr, nullptr, nullptr};
        const Buffer* uavs[3]{nullptr, &localMaskDesc, nullptr};
        dispatchLocalMask(localMasksSampleAnchorsShader.Get(), ap, srvs, uavs, pack.totalPoints);
    }
    if (pack.anySpatialOps) {
        allocate(localMaskWork0, totalPixels, true);
        allocate(localMaskWork1, totalPixels, true);
        allocate(localMaskAux, totalPixels, true);
    }
    const Buffer* weightBuf = savedWeightBufIn;
    if (dehazeV5Ctx == nullptr && pack.savedWeightLayerCount > 0u && savedWeightBufOut != nullptr) {
        allocateTyped(*savedWeightBufOut, static_cast<size_t>(pack.savedWeightLayerCount) * totalPixels, sizeof(float), true);
        weightBuf = savedWeightBufOut;
    }
    const auto postPass = dehazeV5Ctx
        ? (dehazeV5Ctx->isPostLookTexture() ? LocalMaskGpuPassMode::PostLookTexture
            : (dehazeV5Ctx->isPostLookClarity() ? LocalMaskGpuPassMode::PostLookClarity
                : (dehazeV5Ctx->isPostLookContrast() ? LocalMaskGpuPassMode::PostLookContrast : LocalMaskGpuPassMode::PostLookDehaze)))
        : LocalMaskGpuPassMode::NonSpatial;
    for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
        executeLocalMaskLayer(li, pack.layers[li], w, h, pack.totalPoints, curPtr, nextSlotFn, prefixPtr,
                              dehazeFieldBuf, postPass, weightBuf, false);
    }
}

void D3D11PhotoRenderer::Impl::runLocalMasksBanded(
    ImageData& host, uint32_t pw, uint32_t ph, const RenderParams& params,
    const LocalMaskBasicV5GpuContext* basicV5Ctx,
    const LocalMaskDehazeV5GpuContext* dehazeV5Ctx, const Buffer* dehazeFieldBuf,
    LocalMaskSavedWeights* savedWeightsOut, const LocalMaskSavedWeights* savedWeightsIn) {
    if (pw == 0u || ph == 0u) return;
    ensureLocalMaskShaders();
    Buffer bandWeightBuf;
    struct BandGuard {
        Impl& impl;
        ~BandGuard() noexcept {
            impl.tileSource = {}; impl.processing[0] = {}; impl.processing[1] = {};
            impl.localMaskWork0 = {}; impl.localMaskWork1 = {}; impl.localMaskAux = {};
            impl.trimDxgi();
        }
    } guard{*this};
    const auto postPass = dehazeV5Ctx
        ? (dehazeV5Ctx->isPostLookTexture() ? LocalMaskGpuPassMode::PostLookTexture
            : (dehazeV5Ctx->isPostLookClarity() ? LocalMaskGpuPassMode::PostLookClarity
                : (dehazeV5Ctx->isPostLookContrast() ? LocalMaskGpuPassMode::PostLookContrast : LocalMaskGpuPassMode::PostLookDehaze)))
        : LocalMaskGpuPassMode::NonSpatial;
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, static_cast<size_t>(pw) * (65535u * 16u));
    prelook_bands::BandLimits limits{kPhotoTileBytes, budget.maxBufferBytes, dispatchLimit, "Direct3D 11"};
    std::vector<float> weightStage;
    prelook_bands::runLocalMasksBanded(host, params, limits, [&](const prelook_bands::LocalMaskBandJob& job) {
        const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
        allocate(processing[0], job.capacityPixels, true);
        allocate(processing[1], job.capacityPixels, true);
        if (job.spatial) {
            allocate(localMaskWork0, job.capacityPixels, true);
            allocate(localMaskWork1, job.capacityPixels, true);
            allocate(localMaskAux, job.capacityPixels, true);
        }
        const Buffer* wBufPtr = nullptr;
        if (job.savedWeightOut != nullptr || job.savedWeightIn != nullptr) {
            allocateTyped(bandWeightBuf, job.capacityPixels, sizeof(float), job.savedWeightOut != nullptr);
            if (job.savedWeightIn != nullptr) {
                weightStage.resize(bandPixels);
                for (size_t i = 0; i < bandPixels; ++i)
                    weightStage[i] = static_cast<float>(job.savedWeightIn[i]) * (1.0f / 65535.0f);
                writeBytes(bandWeightBuf, weightStage.data(), bandPixels * sizeof(float));
            }
            wBufPtr = &bandWeightBuf;
        }
        write(processing[0], job.source, bandPixels);
        localMaskDescHash = 0u; localMaskDescNeedsSample = false;
        allocateTyped(localMaskDesc, job.pack->words.size(), sizeof(uint32_t), true);
        writeBytes(localMaskDesc, job.pack->words.data(), job.pack->words.size() * sizeof(uint32_t));
        Buffer* curPtr = &processing[0];
        auto nextSlot = [&]() -> Buffer& { return curPtr == &processing[0] ? processing[1] : processing[0]; };
        for (uint32_t gi = job.layerBegin; gi < job.layerEnd; ++gi) {
            executeLocalMaskLayer(gi, job.pack->layers[gi], job.width, job.bandRows, job.pack->totalPoints,
                                  curPtr, nextSlot, nullptr, dehazeFieldBuf, postPass, wBufPtr, true);
        }
        if (job.savedWeightOut != nullptr) {
            const size_t outCount = static_cast<size_t>(job.outRows) * job.width;
            const size_t offBytes = static_cast<size_t>(job.outRowOffset) * job.width * sizeof(float);
            withMappedReadRange(bandWeightBuf, offBytes, outCount * sizeof(float), [&](const void* ptr) {
                const auto* srcF = static_cast<const float*>(ptr);
                for (size_t i = 0; i < outCount; ++i)
                    job.savedWeightOut[i] = static_cast<uint16_t>(std::lround(std::clamp(srcF[i], 0.0f, 1.0f) * 65535.0f));
            });
        }
        if (job.modifiesImage && job.out != nullptr) {
            readRange(*curPtr, static_cast<size_t>(job.outRowOffset) * job.width,
                      job.out, static_cast<size_t>(job.outRows) * job.width);
        }
    }, basicV5Ctx, dehazeV5Ctx, savedWeightsOut, savedWeightsIn);
}

void D3D11PhotoRenderer::Impl::runTextureV5Resident(
    Buffer*& cur, const std::function<Buffer&()>& nextSlot, uint32_t pw, uint32_t ph,
    const RenderParams& params, const PhotoPreparedSetup& setup, uint64_t cacheKey, const Buffer* weightBuf) {
    const auto grid = resolveTextureV5GridParamsForImage(
        static_cast<int>(pw), static_cast<int>(ph), params.atmosphereSourceWidth, params.atmosphereSourceHeight, params.roiMap);
    if (!grid.active) return;
    const auto [roiOx, roiOy] = resolveTextureV5OriginPx(static_cast<int>(pw), static_cast<int>(ph), params.roiMap);
    const uint64_t fullKey = (cacheKey != 0) ? d3d11_detail::fnvHashVal(d3d11_detail::fnvHashVal(d3d11_detail::fnvHashVal(
        d3d11_detail::fnvHashVal(d3d11_detail::fnvHashVal(cacheKey, grid.s), grid.q), roiOx), roiOy), setup.targetGamut) : 0;
    const bool allowCache = (params.intent == RenderIntent::Preview) && (fullKey != 0);
    if (params.atmosphere.texture != 0.0f) {
        uint32_t gw = 0u, gh = 0u; int32_t gx0 = 0, gy0 = 0;
        buildTextureV5FieldGpu(*cur, pw, ph, grid, roiOx, roiOy, setup.targetGamut, allowCache, fullKey, gw, gh, gx0, gy0, params.textureV5Cache);
        SpatialGpuParams sp{};
        sp.stage = static_cast<uint32_t>(SpatialKernel::TextureV5Apply);
        sp.strength = textureV5Gain(params.atmosphere.texture);
        sp.flags[0] = (setup.targetGamut & 3u) | ((static_cast<uint32_t>(grid.s) & 0xFFu) << 4u);
        sp.flags[1] = gw; sp.flags[2] = gh; sp.flags[3] = 0u;
        sp.airlight[0] = static_cast<float>(roiOx); sp.airlight[1] = static_cast<float>(roiOy);
        sp.airlight[2] = static_cast<float>(gx0); sp.airlight[3] = static_cast<float>(gy0);
        Buffer& dst = nextSlot();
        runSpatialResident(*cur, dst, pw, ph, sp, nullptr, &texV5Field);
        cur = &dst;
    }
    if (setup.maskTextureV5Active) {
        uint32_t gw = 0u, gh = 0u; int32_t gx0 = 0, gy0 = 0;
        buildTextureV5FieldGpu(*cur, pw, ph, grid, roiOx, roiOy, setup.targetGamut,
            allowCache && (params.atmosphere.texture == 0.0f), fullKey, gw, gh, gx0, gy0, params.textureV5Cache);
        const LocalMaskDehazeV5GpuContext texCtx = LocalMaskDehazeV5GpuContext::makeTexture(
            gw, gh, grid.s, gx0, gy0, roiOx, roiOy, static_cast<TargetGamut>(setup.targetGamut),
            weightBuf && weightBuf->srv != nullptr, false);
        runLocalMasksResident(cur, nextSlot, pw, ph, params, nullptr, &texCtx, &texV5Field, nullptr, weightBuf);
    }
}

void D3D11PhotoRenderer::Impl::spatialTextureV5Bands(
    const ImageData& input, ImageData& output, const RenderParams& params,
    const PhotoPreparedSetup& setup, const LocalMaskSavedWeights* savedWeightsIn) {
    const uint32_t w = static_cast<uint32_t>(input.width), h = static_cast<uint32_t>(input.height);
    const auto grid = resolveTextureV5GridParamsForImage(
        static_cast<int>(w), static_cast<int>(h), params.atmosphereSourceWidth, params.atmosphereSourceHeight, params.roiMap);
    if (!grid.active) { output = input; return; }
    const uint32_t halo = static_cast<uint32_t>(grid.haloPx() + grid.s);
    const auto [roiOx, roiOy] = resolveTextureV5OriginPx(static_cast<int>(w), static_cast<int>(h), params.roiMap);
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(w) * (65535u * 16u));
    const PhotoBands plan(w, h, w, h, kPhotoTileBytes, dispatchLimit);
    size_t bandCap = 0u;
    for (uint32_t row = 0u; row < h;) {
        const auto b = plan.at(row, halo);
        bandCap = std::max(bandCap, size_t(b.last - b.first + 1u) * w);
        row += b.rows;
    }
    allocate(processing[0], bandCap, true);
    allocate(processing[1], bandCap, true);
    if (spAux1.bytes == 0) allocate(spAux1, 1, true);
    if (setup.maskTextureV5Active) ensureLocalMaskShaders();
    Buffer bandWeightBuf; std::vector<float> weightStage;
    float fullRoi[4]{0.0f, 0.0f, 1.0f, 1.0f}; fillRoiNormalizedRect(params.roiMap, fullRoi);
    const float invH = 1.0f / static_cast<float>(std::max(1u, h));
    for (uint32_t row = 0u; row < h;) {
        const auto band = plan.at(row, halo);
        const uint32_t bandRows = band.last - band.first + 1u;
        const size_t bandPixels = size_t(w) * bandRows;
        const int32_t bandOy = roiOy + static_cast<int32_t>(band.first);
        write(processing[0], input.pixels.data() + size_t(band.first) * w, bandPixels);
        Buffer* curPtr = &processing[0];
        auto nextSlot = [&]() -> Buffer& { return curPtr == &processing[0] ? processing[1] : processing[0]; };
        if (params.atmosphere.texture != 0.0f) {
            uint32_t gw = 0u, gh = 0u; int32_t gx0 = 0, gy0 = 0;
            buildTextureV5FieldGpu(*curPtr, w, bandRows, grid, roiOx, bandOy, setup.targetGamut, false, 0, gw, gh, gx0, gy0);
            SpatialGpuParams sp{};
            sp.width = w; sp.height = h; sp.rowOffset = band.first; sp.rows = bandRows;
            sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
            sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
            sp.stage = static_cast<uint32_t>(SpatialKernel::TextureV5Apply);
            sp.strength = textureV5Gain(params.atmosphere.texture);
            sp.flags[0] = (setup.targetGamut & 3u) | ((static_cast<uint32_t>(grid.s) & 0xFFu) << 4u);
            sp.flags[1] = gw; sp.flags[2] = gh; sp.flags[3] = 0u;
            sp.airlight[0] = static_cast<float>(roiOx); sp.airlight[1] = static_cast<float>(roiOy);
            sp.airlight[2] = static_cast<float>(gx0); sp.airlight[3] = static_cast<float>(gy0);
            Buffer& dst = nextSlot();
            dispatchSpatial(sp, *curPtr, dst, spAux1, &texV5Field);
            curPtr = &dst;
        }
        if (setup.maskTextureV5Active) {
            uint32_t gw = 0u, gh = 0u; int32_t gx0 = 0, gy0 = 0;
            buildTextureV5FieldGpu(*curPtr, w, bandRows, grid, roiOx, bandOy, setup.targetGamut, false, 0, gw, gh, gx0, gy0);
            float bandRoi[4]{fullRoi[0], fullRoi[1] + static_cast<float>(band.first) * invH * fullRoi[3],
                fullRoi[2], fullRoi[3] * (static_cast<float>(bandRows) * invH)};
            const bool hasWeights = savedWeightsIn && !savedWeightsIn->empty() && band.first + bandRows <= static_cast<uint32_t>(savedWeightsIn->height);
            const LocalMaskDehazeV5GpuContext texCtx = LocalMaskDehazeV5GpuContext::makeTexture(
                gw, gh, grid.s, gx0, gy0, roiOx, bandOy, static_cast<TargetGamut>(setup.targetGamut), hasWeights, true);
            LocalMaskGpuPackResult pack;
            if (packLocalMasksGpuDescriptor(params.localMasks, params.precomputedLocalMaskAnchors,
                    static_cast<int>(w), static_cast<int>(bandRows), bandRoi, pack,
                    usesSceneGamutCompression(params.processingVersion), nullptr, true, nullptr, &texCtx)) {
                localMaskDescHash = 0u; localMaskDescNeedsSample = false;
                allocateTyped(localMaskDesc, pack.words.size(), sizeof(uint32_t), true);
                writeBytes(localMaskDesc, pack.words.data(), pack.words.size() * sizeof(uint32_t));
                for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
                    const Buffer* wBufPtr = nullptr;
                    const int wSlot = pack.layers[li].savedWeightSlot;
                    if (hasWeights && wSlot >= 0 && wSlot < savedWeightsIn->layerCount) {
                        allocateTyped(bandWeightBuf, bandCap, sizeof(float), false);
                        weightStage.resize(bandPixels);
                        const uint16_t* srcQ = savedWeightsIn->plane(wSlot) + size_t(band.first) * w;
                        for (size_t i = 0; i < bandPixels; ++i) weightStage[i] = static_cast<float>(srcQ[i]) * (1.0f / 65535.0f);
                        writeBytes(bandWeightBuf, weightStage.data(), bandPixels * sizeof(float));
                        wBufPtr = &bandWeightBuf;
                    }
                    executeLocalMaskLayer(li, pack.layers[li], w, bandRows, pack.totalPoints, curPtr, nextSlot,
                        nullptr, &texV5Field, LocalMaskGpuPassMode::PostLookTexture, wBufPtr, true);
                }
            }
        }
        readRange(*curPtr, size_t(row - band.first) * w, output.pixels.data() + size_t(row) * w, size_t(band.rows) * w);
        row += band.rows;
    }
}

namespace {
struct D3DToneSplitParams {
    bool hasPre = false, hasPost = false;
    d3d11_detail::Parameters pPre{}, pPost{};
    ColorScienceGpuParams csPre{}, csPost{};
};

D3DToneSplitParams buildD3DToneSplit(const RenderParams& params, const d3d11_detail::PhotoPreparedSetup& setup,
                                     const d3d11_detail::Parameters& activeP) noexcept {
    D3DToneSplitParams s;
    s.hasPre = (setup.csParams.csFlags[1] != 0u) || activeP.toneControls[0] != 0.0f || activeP.toneControls[1] != 0.0f ||
        activeP.curveFlags[1] != 0u || activeP.curveCounts[0] != 0u || activeP.curveCounts[1] != 0u ||
        activeP.curveCounts[2] != 0u || activeP.curveCounts[3] != 0u || activeP.detail[0] != 0.0f || activeP.tone[0] != 1.0f;
    s.hasPost = activeP.tone[1] != 1.0f || activeP.toneControls[2] != 0.0f || activeP.control[1] != 0u ||
        params.colorGrading.active() || (setup.csParams.csFlags[2] != 0u) || ((setup.csParams.csFlags[3] & 1u) != 0u);
    s.pPre = activeP; s.pPre.tone[1] = 1.0f; s.pPre.toneControls[2] = 0.0f; s.pPre.control[1] = 0u;
    std::memset(s.pPre.colorGrading, 0, sizeof(s.pPre.colorGrading));
    std::memset(s.pPre.colorGradingGlobal, 0, sizeof(s.pPre.colorGradingGlobal));
    s.csPre = setup.csParams; s.csPre.csFlags[0] = 0u; s.csPre.csFlags[2] = 0u; s.csPre.csFlags[3] &= 4u;
    s.pPost = activeP; s.pPost.tone[0] = 1.0f; s.pPost.toneControls[0] = 0.0f; s.pPost.toneControls[1] = 0.0f;
    s.pPost.detail[0] = 0.0f; s.pPost.contrastV5[1] = 1.0f; s.pPost.contrastV5[2] = 1.0f; s.pPost.curveFlags[1] = 0u;
    s.pPost.curveCounts[0] = s.pPost.curveCounts[1] = s.pPost.curveCounts[2] = s.pPost.curveCounts[3] = 0u;
    s.csPost = setup.csParams; s.csPost.csFlags[0] = 0u; s.csPost.csFlags[1] = 0u;
    return s;
}
}

void D3D11PhotoRenderer::Impl::runToneAndContrastMasksResident(
    const RenderParams& params, const PhotoPreparedSetup& setup, const Parameters& activeP,
    uint32_t stageMode, Buffer*& cur, const std::function<Buffer&()>& nextSlot, const Buffer* weightBuf) {
    const uint32_t pw = setup.pw, ph = setup.ph;
    auto runPass = [&](const Parameters& p) { Buffer& dst = nextSlot(); dispatch(*cur, dst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 3u); cur = &dst; };
    if (!setup.maskContrastV5Active) { runPass(activeP); return; }
    const auto s = buildD3DToneSplit(params, setup, activeP);
    if (s.hasPre) { context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &s.csPre, 0, 0); runPass(s.pPre); }
    const auto cCtx = LocalMaskDehazeV5GpuContext::makeContrast(static_cast<TargetGamut>(setup.targetGamut), weightBuf != nullptr, false);
    runLocalMasksResident(cur, nextSlot, pw, ph, params, nullptr, &cCtx, nullptr, nullptr, weightBuf);
    if (s.hasPost) { context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &s.csPost, 0, 0); runPass(s.pPost); }
    ColorScienceGpuParams csRestore = setup.csParams; csRestore.csFlags[0] = 0u;
    context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &csRestore, 0, 0);
}

void D3D11PhotoRenderer::Impl::runToneAndContrastMasksBanded(
    ImageData& img, const RenderParams& params, const PhotoPreparedSetup& setup,
    const Parameters& activeP, uint32_t bpw, uint32_t bph, uint32_t stageMode, const LocalMaskSavedWeights* savedWeightsIn) {
    auto runPass = [&](const Parameters& p) { ImageData out(static_cast<int>(bpw), static_cast<int>(bph)); bands(img, bpw, bph, p, stageMode, out, 3u); img = std::move(out); };
    if (!setup.maskContrastV5Active) { runPass(activeP); return; }
    const auto s = buildD3DToneSplit(params, setup, activeP);
    if (s.hasPre) { context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &s.csPre, 0, 0); runPass(s.pPre); }
    const auto cCtx = LocalMaskDehazeV5GpuContext::makeContrast(static_cast<TargetGamut>(setup.targetGamut), savedWeightsIn && !savedWeightsIn->empty(), true);
    runLocalMasksBanded(img, bpw, bph, params, nullptr, &cCtx, nullptr, nullptr, savedWeightsIn);
    if (s.hasPost) { context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &s.csPost, 0, 0); runPass(s.pPost); }
    ColorScienceGpuParams csRestore = setup.csParams; csRestore.csFlags[0] = 0u;
    context->UpdateSubresource(colorScienceConstants.Get(), 0, nullptr, &csRestore, 0, 0);
}

void D3D11PhotoRenderer::Impl::runGeometryResident(Buffer& srcBuf, Buffer& dstBuf, D3DGeometryGpuParams gp) {
    ensureGeometryShader();
    const uint32_t outCount = gp.outWidth * gp.outHeight;
    allocate(dstBuf, outCount, true);
    context->CSSetShader(geometryShader.Get(), nullptr, 0);
    auto cb = geometryConstants.Get(); context->CSSetConstantBuffers(0, 1, &cb);
    auto srv = srcBuf.srv.Get(); auto uav = dstBuf.uav.Get();
    context->CSSetShaderResources(0, 1, &srv); context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    constexpr uint32_t kChunk = 65535u * 128u;
    for (uint32_t off = 0; off < outCount; off += kChunk) {
        checkProcessingCancellation();
        const uint32_t chunk = std::min(kChunk, outCount - off);
        gp.baseIndex = off; context->UpdateSubresource(cb, 0, nullptr, &gp, 0, 0);
        context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
    }
    ID3D11ShaderResourceView* emptyS = nullptr; ID3D11UnorderedAccessView* emptyU = nullptr;
    context->CSSetShaderResources(0, 1, &emptyS); context->CSSetUnorderedAccessViews(0, 1, &emptyU, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

}
