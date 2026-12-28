#include "backends/gpu/d3d11/d3d11_photo_internal.h"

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
    const Buffer* dehazeFieldBuf, bool postLookDehaze) {
    const size_t totalPixels = static_cast<size_t>(w) * h;
    const uint32_t pixelCount = static_cast<uint32_t>(totalPixels);
    const uint32_t brushChunk = gpuLocalMaskMaxPixelsPerDispatch(meta.directBrushPoints);
    const Buffer* boundPrefix = (prefixBuf && prefixBuf->srv) ? prefixBuf : &filterDummy;
    const Buffer* boundField = basicField.srv ? &basicField : &filterDummy;
    const Buffer* boundDehaze = (dehazeFieldBuf && dehazeFieldBuf->srv) ? dehazeFieldBuf : &filterDummy;
    D3DLocalMaskGpuParams lp{};
    lp.width = w; lp.height = h;
    lp.layerIndex = li;
    lp.totalPoints = totalPoints;
    if (!meta.hasSpatialOps) {
        Buffer& dst = nextSlotFn();
        allocate(dst, totalPixels, true);
        lp.passMode = static_cast<uint32_t>(postLookDehaze ? LocalMaskGpuPassMode::PostLookDehaze : LocalMaskGpuPassMode::NonSpatial);
        const Buffer* srvs[6]{curPtr, &localMaskDesc, curPtr, boundPrefix, boundField, boundDehaze};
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
    const LocalMaskDehazeV5GpuContext* dehazeV5Ctx, const Buffer* dehazeFieldBuf) {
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
    for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
        executeLocalMaskLayer(li, pack.layers[li], w, h, pack.totalPoints, curPtr, nextSlotFn, prefixPtr,
                              dehazeFieldBuf, dehazeV5Ctx != nullptr);
    }
}

void D3D11PhotoRenderer::Impl::runLocalMaskBandedGroup(
    ImageData& host, uint32_t pw, uint32_t ph, const RenderParams& params,
    const LocalMaskPreparedAnchors* anchorsPtr, bool unbounded, bool basicV5, const LocalMaskGpuPackResult& fullPack,
    uint32_t li, uint32_t groupEnd, uint32_t yStart, uint32_t yEnd,
    const LocalMaskBasicV5GpuContext* basicV5Ctx,
    const LocalMaskDehazeV5GpuContext* dehazeV5Ctx, const Buffer* dehazeFieldBuf) {
    const bool isSpatial = fullPack.layers[li].hasSpatialOps;
    const size_t rowBytes = static_cast<size_t>(pw) * sizeof(RGB);
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, static_cast<size_t>(pw) * (65535u * 16u));
    const uint32_t groupHalo = isSpatial ? localMaskLayerBandHalo(fullPack.layers[li]) : 0u;
    const size_t minBandRows = std::min<size_t>(
        ph, static_cast<size_t>(2u) * (static_cast<size_t>(groupHalo) + 2u) + std::min<size_t>(ph, 32u));
    const size_t haloBytes = minBandRows <= (std::numeric_limits<size_t>::max() / rowBytes)
        ? (minBandRows * rowBytes) : std::numeric_limits<size_t>::max();
    const size_t bandLimit = std::max(kPhotoTileBytes, haloBytes);
    if (budget.maxBufferBytes > 0u && bandLimit > budget.maxBufferBytes) {
        throw GpuCapabilityLimitError("Local mask band exceeds Direct3D 11 buffer limit");
    }
    const PhotoBands plan(pw, ph, pw, ph, bandLimit, dispatchLimit);
    size_t sourceCap = 0u;
    for (uint32_t row = yStart; row < yEnd;) {
        const auto band = plan.at(row, groupHalo);
        const uint32_t outRows = std::min(band.rows, yEnd - row);
        sourceCap = std::max(sourceCap, static_cast<size_t>(band.last - band.first + 1u) * pw);
        row += outRows;
    }
    if (sourceCap == 0u) return;
    allocate(processing[0], sourceCap, true);
    allocate(processing[1], sourceCap, true);
    if (isSpatial) {
        allocate(localMaskWork0, sourceCap, true);
        allocate(localMaskWork1, sourceCap, true);
        allocate(localMaskAux, sourceCap, true);
    }
    ImageData passOut(static_cast<int>(pw), static_cast<int>(yEnd - yStart));
    LocalMaskGpuPackResult bandPack;
    for (uint32_t row = yStart; row < yEnd;) {
        checkProcessingCancellation();
        const auto band = plan.at(row, groupHalo);
        const uint32_t outRows = std::min(band.rows, yEnd - row);
        const uint32_t bandRows = band.last - band.first + 1u;
        const size_t bandPixels = static_cast<size_t>(bandRows) * pw;
        write(processing[0], host.pixels.data() + static_cast<size_t>(band.first) * pw, bandPixels);
        const SubRectMap bandRoi = composeBandSubRectMap(params.roiMap, pw, ph, band.first, bandRows);
        float bandRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(bandRoi, bandRoiRect);
        if (!packLocalMasksGpuDescriptor(
                params.localMasks, anchorsPtr, static_cast<int>(pw), static_cast<int>(bandRows),
                bandRoiRect, bandPack, unbounded, nullptr, basicV5, basicV5Ctx, dehazeV5Ctx)) {
            throw GpuCapabilityLimitError("Local masks band descriptor packing failed for Direct3D 11");
        }
        localMaskDescHash = 0u;
        localMaskDescNeedsSample = false;
        allocateTyped(localMaskDesc, bandPack.words.size(), sizeof(uint32_t), true);
        writeBytes(localMaskDesc, bandPack.words.data(), bandPack.words.size() * sizeof(uint32_t));
        Buffer* curPtr = &processing[0];
        auto nextSlot = [&]() -> Buffer& {
            return curPtr == &processing[0] ? processing[1] : processing[0];
        };
        for (uint32_t gi = li; gi < groupEnd; ++gi) {
            executeLocalMaskLayer(gi, bandPack.layers[gi], pw, bandRows, bandPack.totalPoints, curPtr, nextSlot,
                                  nullptr, dehazeFieldBuf, dehazeV5Ctx != nullptr);
        }
        const size_t outOffsetPixels = static_cast<size_t>(row - band.first) * pw;
        readRange(*curPtr, outOffsetPixels,
                  passOut.pixels.data() + static_cast<size_t>(row - yStart) * pw,
                  static_cast<size_t>(outRows) * pw);
        row += outRows;
    }
    if (yStart == 0u && yEnd == ph) {
        host = std::move(passOut);
    } else {
        std::memcpy(host.pixels.data() + static_cast<size_t>(yStart) * pw,
                    passOut.pixels.data(),
                    passOut.pixels.size() * sizeof(RGB));
    }
}

void D3D11PhotoRenderer::Impl::runLocalMasksBanded(
    ImageData& host, uint32_t pw, uint32_t ph, const RenderParams& params,
    const LocalMaskBasicV5GpuContext* basicV5Ctx,
    const LocalMaskDehazeV5GpuContext* dehazeV5Ctx, const Buffer* dehazeFieldBuf) {
    if (pw == 0u || ph == 0u) return;
    ensureLocalMaskShaders();
    const bool unbounded = usesSceneGamutCompression(params.processingVersion);
    const bool basicV5 = usesBasicV5Controls(params.processingVersion);
    if (dehazeV5Ctx == nullptr && !localMasksHavePreLookWork(params.processingVersion, params.localMasks)) return;
    float outerRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(params.roiMap, outerRoiRect);
    LocalMaskGpuPackResult fullPack;
    if (!packLocalMasksGpuDescriptor(
            params.localMasks, params.precomputedLocalMaskAnchors,
            static_cast<int>(pw), static_cast<int>(ph), outerRoiRect, fullPack, unbounded, nullptr, basicV5, basicV5Ctx, dehazeV5Ctx)) {
        throw GpuCapabilityLimitError("Local masks descriptor packing failed for Direct3D 11");
    }
    LocalMaskPreparedAnchors localAnchors;
    const LocalMaskPreparedAnchors* anchorsPtr = params.precomputedLocalMaskAnchors;
    if (fullPack.anyAutoMask && anchorsPtr == nullptr) {
        localAnchors = prepareLocalMaskAnchors(
            host, params.localMasks, params.roiMap.active() ? &params.roiMap : nullptr);
        anchorsPtr = &localAnchors;
    }
    struct BandGuard {
        Impl& impl;
        ~BandGuard() noexcept {
            impl.tileSource = {};
            impl.processing[0] = {};
            impl.processing[1] = {};
            impl.localMaskWork0 = {};
            impl.localMaskWork1 = {};
            impl.localMaskAux = {};
            impl.trimDxgi();
        }
    } guard{*this};

    const double outerOffY = params.roiMap.active()
        ? (params.roiMap.sourceY0 / static_cast<double>(params.roiMap.fullHeight)) : 0.0;
    const double outerScaleY = params.roiMap.active()
        ? std::max(1e-6, params.roiMap.sourceSpanY / static_cast<double>(params.roiMap.fullHeight)) : 1.0;
    const uint32_t layersWordOffset = fullPack.words[9u];
    auto layerRowRange = [&](uint32_t li, uint32_t& outY0, uint32_t& outY1) {
        const uint32_t base = layersWordOffset + li * kLocalMaskGpuLayerWords;
        const uint32_t tightValid = fullPack.words[base + 285u];
        if (!tightValid) {
            outY0 = 0u;
            outY1 = ph;
            return;
        }
        float by0 = 0.0f, by1 = 0.0f;
        std::memcpy(&by0, &fullPack.words[base + 289u], sizeof(float));
        std::memcpy(&by1, &fullPack.words[base + 291u], sizeof(float));
        if (by1 < by0) {
            outY0 = 0u;
            outY1 = 0u;
            return;
        }
        const double py0 = (static_cast<double>(by0) - outerOffY) / outerScaleY * static_cast<double>(ph);
        const double py1 = (static_cast<double>(by1) - outerOffY) / outerScaleY * static_cast<double>(ph);
        outY0 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::floor(py0)) - 2, 0, ph));
        outY1 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::ceil(py1)) + 2, 0, ph));
    };

    const uint32_t layerCount = static_cast<uint32_t>(fullPack.layers.size());
    for (uint32_t li = 0u; li < layerCount;) {
        const bool isSpatial = fullPack.layers[li].hasSpatialOps;
        uint32_t groupEnd = li + 1u;
        uint32_t yStart = 0u, yEnd = 0u;
        layerRowRange(li, yStart, yEnd);
        if (!isSpatial) {
            while (groupEnd < layerCount && !fullPack.layers[groupEnd].hasSpatialOps) {
                uint32_t ly0 = 0u, ly1 = 0u;
                layerRowRange(groupEnd, ly0, ly1);
                if (ly0 < ly1) {
                    if (yStart >= yEnd) { yStart = ly0; yEnd = ly1; }
                    else { yStart = std::min(yStart, ly0); yEnd = std::max(yEnd, ly1); }
                }
                ++groupEnd;
            }
        }
        if (yStart < yEnd) {
            runLocalMaskBandedGroup(host, pw, ph, params, anchorsPtr, unbounded, basicV5, fullPack, li, groupEnd, yStart, yEnd,
                                    basicV5Ctx, dehazeV5Ctx, dehazeFieldBuf);
        }
        li = groupEnd;
    }
}

void D3D11PhotoRenderer::Impl::runGeometryResident(Buffer& srcBuf, Buffer& dstBuf, D3DGeometryGpuParams gp) {
    ensureGeometryShader();
    const uint32_t outCount = gp.outWidth * gp.outHeight;
    allocate(dstBuf, outCount, true);
    context->CSSetShader(geometryShader.Get(), nullptr, 0);
    auto cb = geometryConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    auto srv = srcBuf.srv.Get();
    auto uav = dstBuf.uav.Get();
    context->CSSetShaderResources(0, 1, &srv);
    context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    constexpr uint32_t kChunk = 65535u * 128u;
    for (uint32_t off = 0; off < outCount; off += kChunk) {
        checkProcessingCancellation();
        const uint32_t chunk = std::min(kChunk, outCount - off);
        gp.baseIndex = off;
        context->UpdateSubresource(cb, 0, nullptr, &gp, 0, 0);
        context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
    }
    ID3D11ShaderResourceView* emptyS = nullptr;
    ID3D11UnorderedAccessView* emptyU = nullptr;
    context->CSSetShaderResources(0, 1, &emptyS);
    context->CSSetUnorderedAccessViews(0, 1, &emptyU, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

}
