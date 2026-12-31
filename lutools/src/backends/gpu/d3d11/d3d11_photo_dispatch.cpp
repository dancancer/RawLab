#include "backends/gpu/d3d11/d3d11_photo_internal.h"
#include "backends/gpu/common/d3d11_allocator.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace sony2fuji {

using d3d11_detail::checked;

namespace {

void buildSpotHealBandAuxSlice(
    const ImageData& host, const SubRectMap& outerRoi, const SpotHealAuxPatchSet* outerAuxPatches,
    uint32_t pw, uint32_t ph, uint32_t bandFirst, uint32_t bandLast, uint32_t row, uint32_t outRows,
    const ResolvedSpotHealItem& res, float rBgV, int sX0, int sX1,
    double outerOffX, double outerOffY, double outerScaleX, double outerScaleY, double invFullH,
    SpotHealAuxPatchSet& bandAux) {
    const double vMin = outerOffY + ((static_cast<double>(row) + 0.5) / ph) * outerScaleY;
    const double vMax = outerOffY + ((static_cast<double>(row + outRows) - 0.5) / ph) * outerScaleY;
    const double srcVMin = std::clamp(vMin + res.dv - rBgV - 2.0 * invFullH, 0.0, 1.0);
    const double srcVMax = std::clamp(vMax + res.dv + rBgV + 2.0 * invFullH, 0.0, 1.0);
    const int sY0 = std::clamp(static_cast<int>(std::floor((srcVMin - outerOffY) / outerScaleY * ph)) - 2, 0, static_cast<int>(ph));
    const int sY1 = std::clamp(static_cast<int>(std::ceil((srcVMax - outerOffY) / outerScaleY * ph)) + 2, 0, static_cast<int>(ph));
    if (sX0 < sX1 && sY0 < sY1 && (sY0 < static_cast<int>(bandFirst) || sY1 > static_cast<int>(bandLast) + 1)) {
        SpotHealAuxPatch slice;
        slice.normX0 = static_cast<float>(outerOffX + (static_cast<double>(sX0) / pw) * outerScaleX);
        slice.normY0 = static_cast<float>(outerOffY + (static_cast<double>(sY0) / ph) * outerScaleY);
        slice.normX1 = static_cast<float>(outerOffX + (static_cast<double>(sX1) / pw) * outerScaleX);
        slice.normY1 = static_cast<float>(outerOffY + (static_cast<double>(sY1) / ph) * outerScaleY);
        slice.width = sX1 - sX0;
        slice.height = sY1 - sY0;
        slice.pixels.resize(static_cast<size_t>(slice.width) * slice.height);
        for (int dy = 0; dy < slice.height; ++dy) {
            std::memcpy(
                slice.pixels.data() + static_cast<size_t>(dy) * slice.width,
                host.pixels.data() + static_cast<size_t>(sY0 + dy) * pw + sX0,
                static_cast<size_t>(slice.width) * sizeof(RGB));
        }
        bandAux.patches.push_back(std::move(slice));
    }
    if (outerRoi.active() && outerAuxPatches && !outerAuxPatches->empty()) {
        for (const auto& pAux : outerAuxPatches->patches) {
            bandAux.patches.push_back(pAux);
        }
    }
}

}

void D3D11PhotoRenderer::Impl::ensureStagingBytes(size_t bytes) {
    if (stagingBytes >= bytes) return;
    staging.Reset();
    stagingBytes = 0;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>(bytes);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &staging));
    stagingBytes = bytes;
}

void D3D11PhotoRenderer::Impl::setBasicToneField(const RenderParams& params) {
    if (renderParamsNeedBasicToneField(params) && params.basicToneField && !params.basicToneField->empty()) {
        const auto existing = cachedBasicField.lock();
        if (existing == params.basicToneField && basicField.bytes >= params.basicToneField->slope.size() * sizeof(float) * 2u) {
            return;
        }
        const auto& f = *params.basicToneField;
        const size_t n = f.slope.size();
        std::vector<float> packed(n * 2);
        for (size_t i = 0; i < n; ++i) {
            packed[i * 2] = f.slope[i];
            packed[i * 2 + 1] = f.intercept[i];
        }
        cachedBasicField.reset();
        basicFieldGpuKey = 0;
        allocateTyped(basicField, n, sizeof(float) * 2, false);
        writeBytes(basicField, packed.data(), packed.size() * sizeof(float));
        cachedBasicField = params.basicToneField;
    } else if (basicField.bytes == 0) {
        const float dummy[2]{0.0f, 0.0f};
        cachedBasicField.reset();
        basicFieldGpuKey = 0;
        allocateTyped(basicField, 1, sizeof(float) * 2, false);
        writeBytes(basicField, dummy, sizeof(dummy));
    }
}

void D3D11PhotoRenderer::Impl::setLut(const std::shared_ptr<LUT3D>& lut) {
    if (!lut || (cachedLut == lut && film.bytes > 0)) return;
    const auto n = lut->getSize();
    std::vector<RGB> values;
    values.reserve(static_cast<size_t>(n) * n * n);
    for (int b = 0; b < n; ++b) for (int g = 0; g < n; ++g) for (int r = 0; r < n; ++r) values.push_back(lut->getValue(r, g, b));
    cachedLut.reset();
    allocate(film, values.size(), false);
    write(film, values.data(), values.size());
    cachedLut = lut;
}

void D3D11PhotoRenderer::Impl::setDcp(const std::shared_ptr<const DcpLook>& dcp) {
    if (dcpInvalid.bytes == 0) {
        allocateTyped(dcpInvalid, 1, sizeof(uint32_t), true);
    }
    if (!dcp) {
        cachedDcp.reset();
        currentDcpUniforms = {};
        if (dcpData.bytes == 0) {
            const float dummy[1]{0.0f};
            allocateTyped(dcpData, 1, sizeof(float), false);
            writeBytes(dcpData, dummy, sizeof(dummy));
        }
        return;
    }
    if (cachedDcp != dcp || dcpData.bytes == 0) {
        std::vector<float> data;
        DcpGpuUniforms uniforms{};
        if (!packDcpLookGpuData(*dcp, uniforms, data)) {
            throw std::runtime_error("Invalid DCP look data");
        }
        cachedDcp.reset();
        allocateTyped(dcpData, data.size(), sizeof(float), false);
        writeBytes(dcpData, data.data(), data.size() * sizeof(float));
        currentDcpUniforms = uniforms;
        cachedDcp = dcp;
    }
}

void D3D11PhotoRenderer::Impl::clearDcpInvalid() {
    const uint32_t zero = 0u;
    allocateTyped(dcpInvalid, 1, sizeof(uint32_t), true);
    writeBytes(dcpInvalid, &zero, sizeof(zero));
}

bool D3D11PhotoRenderer::Impl::hasDcpInvalid() {
    checkProcessingCancellation();
    const size_t bytes = sizeof(uint32_t);
    ensureStagingBytes(bytes);
    D3D11_BOX box{}; box.right = static_cast<UINT>(bytes); box.bottom = box.back = 1;
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, dcpInvalid.data.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    checked(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    uint32_t flag = 0u;
    std::memcpy(&flag, mapped.pData, sizeof(uint32_t));
    context->Unmap(staging.Get(), 0);
    checked(d3d11DeviceStatus(*device.Get()));
    return flag != 0u;
}

void D3D11PhotoRenderer::Impl::dispatch(Buffer& input, Buffer& output, Parameters params, uint32_t stage,
    uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
    uint32_t sourceRow, uint32_t outputRow, uint32_t rows, uint32_t evalPhase) {
    checkProcessingCancellation();
    if (!rows) rows = dh;
    allocate(output, static_cast<size_t>(dw) * rows, true);
    params.dimensions[0] = sw; params.dimensions[1] = sh; params.dimensions[2] = dw; params.dimensions[3] = dh;
    params.control[0] = stage;
    params.band[0] = sourceRow; params.band[1] = outputRow; params.band[2] = rows; params.band[3] = evalPhase;
    context->UpdateSubresource(constants.Get(), 0, nullptr, &params, 0, 0);
    context->UpdateSubresource(dcpConstants.Get(), 0, nullptr, &currentDcpUniforms, 0, 0);
    context->CSSetShader(shader.Get(), nullptr, 0);
    ID3D11Buffer* cbs[3] = {constants.Get(), dcpConstants.Get(), colorScienceConstants.Get()};
    context->CSSetConstantBuffers(0, 3, cbs);
    ID3D11ShaderResourceView* views[] = {
        input.srv.Get(),
        params.control[2] == 1u ? film.srv.Get() : nullptr,
        basicField.srv.Get(),
        dcpData.srv.Get()
    };
    context->CSSetShaderResources(0, 4, views);
    ID3D11UnorderedAccessView* uavs[2] = {output.uav.Get(), dcpInvalid.uav.Get()};
    context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    context->Dispatch((dw + 15) / 16, (rows + 15) / 16, 1);
    // Unbind before ping-pong: the next pass may read the previous UAV.
    ID3D11ShaderResourceView* emptyViews[4]{}; ID3D11UnorderedAccessView* emptyUavs[2]{};
    context->CSSetShaderResources(0, 4, emptyViews); context->CSSetUnorderedAccessViews(0, 2, emptyUavs, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::readRange(Buffer& buffer, size_t offsetPixels, RGB* output, size_t count) {
    const auto bytes = count * sizeof(RGB);
    withMappedReadRange(buffer, offsetPixels * sizeof(RGB), bytes, [&](const void* ptr) {
        std::memcpy(output, ptr, bytes);
    });
    ++readbacks;
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::read(Buffer& buffer, RGB* output, size_t count) {
    readRange(buffer, 0u, output, count);
}

void D3D11PhotoRenderer::Impl::read(Buffer& buffer, ImageData& output) {
    read(buffer, output.pixels.data(), output.pixels.size());
}

void D3D11PhotoRenderer::Impl::readBanded(Buffer& buffer, ImageData& output) {
    const size_t totalPixels = output.pixels.size();
    if (totalPixels == 0u) return;
    const size_t chunkPixels = std::max<size_t>(1u, kPhotoTileBytes / sizeof(RGB));
    const size_t maxChunkBytes = std::min(totalPixels, chunkPixels) * sizeof(RGB);
    ensureStagingBytes(maxChunkBytes);
    for (size_t offset = 0u; offset < totalPixels; offset += chunkPixels) {
        checkProcessingCancellation();
        const size_t count = std::min(chunkPixels, totalPixels - offset);
        const size_t bytes = count * sizeof(RGB);
        D3D11_BOX box{};
        box.left = static_cast<UINT>(offset * sizeof(RGB));
        box.right = static_cast<UINT>((offset + count) * sizeof(RGB));
        box.top = 0u;
        box.bottom = 1u;
        box.front = 0u;
        box.back = 1u;
        context->CopySubresourceRegion(staging.Get(), 0u, 0u, 0u, 0u, buffer.data.Get(), 0u, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        checked(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped));
        struct Unmapper {
            ID3D11DeviceContext* ctx;
            ID3D11Buffer* buf;
            ~Unmapper() { ctx->Unmap(buf, 0u); }
        } unmap{context.Get(), staging.Get()};
        std::memcpy(output.pixels.data() + offset, mapped.pData, bytes);
    }
    ++readbacks;
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::runStage2BandedInto(const GpuSourceSpan& input, Buffer& dstFull, Parameters pStage2,
    uint32_t stageMode, uint32_t pw, uint32_t ph) {
    const uint32_t inputW = static_cast<uint32_t>(input.width);
    const uint32_t inputH = static_cast<uint32_t>(input.height);
    const size_t fullCount = static_cast<size_t>(pw) * static_cast<size_t>(ph);
    allocate(dstFull, fullCount, true);
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(pw) * (65535 * 16));
    const bool areaDown = (pStage2.contrastV5[0] != 0.0f) && (pw < inputW || ph < inputH);
    const PhotoBands plan(inputW, inputH, pw, ph, kPhotoTileBytes, dispatchLimit, areaDown);
    size_t sourceCapacity = 0, outputCapacity = 0;
    for (uint32_t row = 0; row < ph;) {
        const auto band = plan.at(row);
        sourceCapacity = std::max(sourceCapacity, size_t(band.last - band.first + 1) * inputW);
        outputCapacity = std::max(outputCapacity, size_t(band.rows) * pw);
        row += band.rows;
    }
    allocate(tileSource, sourceCapacity, false);
    Buffer bandOut;
    allocate(bandOut, outputCapacity, true);
    for (uint32_t row = 0; row < ph;) {
        checkProcessingCancellation();
        const auto band = plan.at(row);
        const size_t srcCount = size_t(band.last - band.first + 1) * inputW;
        write(tileSource, input.pixels + size_t(band.first) * inputW, srcCount);
        dispatch(tileSource, bandOut, pStage2, stageMode, inputW, inputH, pw, ph,
            band.first, row, band.rows, 1u);
        const size_t bandBytes = size_t(band.rows) * pw * sizeof(RGB);
        const size_t dstOffset = size_t(row) * pw * sizeof(RGB);
        D3D11_BOX srcBox{};
        srcBox.left = 0u;
        srcBox.right = static_cast<UINT>(bandBytes);
        srcBox.top = 0u;
        srcBox.bottom = 1u;
        srcBox.front = 0u;
        srcBox.back = 1u;
        context->CopySubresourceRegion(dstFull.data.Get(), 0u, static_cast<UINT>(dstOffset), 0u, 0u,
            bandOut.data.Get(), 0u, &srcBox);
        row += band.rows;
    }
    tileSource = {};
    ++sourceUploads;
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::bands(const GpuSourceSpan& input, uint32_t width, uint32_t height, Parameters params,
    uint32_t stage, ImageData& output, uint32_t evalPhase) {
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(width) * (65535 * 16));
    const bool areaDown = (params.contrastV5[0] != 0.0f) && (width < static_cast<uint32_t>(input.width) || height < static_cast<uint32_t>(input.height));
    const PhotoBands plan(input.width, input.height, width, height, kPhotoTileBytes, dispatchLimit, areaDown);
    size_t sourceCapacity = 0, outputCapacity = 0;
    for (uint32_t row = 0; row < height;) {
        const auto band = plan.at(row);
        sourceCapacity = std::max(sourceCapacity, size_t(band.last - band.first + 1) * input.width);
        outputCapacity = std::max(outputCapacity, size_t(band.rows) * width);
        row += band.rows;
    }
    allocate(tileSource, sourceCapacity, false);
    allocate(processing[0], outputCapacity, true);
    for (uint32_t row = 0; row < height;) {
        checkProcessingCancellation();
        const auto band = plan.at(row);
        const auto count = size_t(band.last - band.first + 1) * input.width;
        write(tileSource, input.pixels + size_t(band.first) * input.width, count);
        dispatch(tileSource, processing[0], params, stage, input.width, input.height, width, height,
            band.first, row, band.rows, evalPhase);
        read(processing[0], output.pixels.data() + size_t(row) * width, size_t(band.rows) * width);
        row += band.rows;
    }
}

void D3D11PhotoRenderer::Impl::bands(const ImageData& input, uint32_t width, uint32_t height, Parameters params,
    uint32_t stage, ImageData& output, uint32_t evalPhase) {
    bands(GpuSourceSpan::fromImageData(input), width, height, params, stage, output, evalPhase);
}

void D3D11PhotoRenderer::Impl::dispatchSpotHeal(
    D3DSpotHealGpuParams sp, Buffer& srcBuf, Buffer& dstBuf, uint32_t gw, uint32_t gh) {
    checkProcessingCancellation();
    allocate(dstBuf, static_cast<size_t>(sp.width) * sp.height, true);
    context->UpdateSubresource(spotHealConstants.Get(), 0, nullptr, &sp, 0, 0);
    context->CSSetShader(spotHealShader.Get(), nullptr, 0);
    ID3D11Buffer* cb = spotHealConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* srvs[3] = {
        srcBuf.srv.Get(),
        spotHealDesc.srv.Get(),
        spotHealAux.srv.Get()
    };
    context->CSSetShaderResources(0, 3, srvs);
    ID3D11UnorderedAccessView* uav = dstBuf.uav.Get();
    context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context->Dispatch((gw + 15u) / 16u, (gh + 15u) / 16u, 1u);
    ID3D11ShaderResourceView* emptySrvs[3]{};
    ID3D11UnorderedAccessView* emptyUav = nullptr;
    context->CSSetShaderResources(0, 3, emptySrvs);
    context->CSSetUnorderedAccessViews(0, 1, &emptyUav, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

const std::vector<ResolvedSpotHealItem>* D3D11PhotoRenderer::Impl::resolveSpotHealItems(
    const GpuSourceSpan& input,
    const ColorConverter::Matrix3x3& toSrgb,
    const float exposureStrength[3],
    const RenderParams& params,
    std::vector<ResolvedSpotHealItem>& localResolved) {
    if (params.resolvedSpotHeal && params.resolvedSpotHeal->size() == params.spotHeal.items.size()) {
        return params.resolvedSpotHeal.get();
    }
    bool needGuide = false;
    for (const auto& item : params.spotHeal.items) {
        if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
            needGuide = true;
            break;
        }
    }
    ImageData linearGuide;
    if (needGuide && input.pixels != nullptr && input.width > 0 && input.height > 0) {
        const int longest = std::max(input.width, input.height);
        const float gs = (longest > 512) ? (512.0f / static_cast<float>(longest)) : 1.0f;
        const uint32_t gw = std::max(1u, static_cast<uint32_t>(std::lround(input.width * gs)));
        const uint32_t gh = std::max(1u, static_cast<uint32_t>(std::lround(input.height * gs)));
        linearGuide = downsampleSpotHealGuide(input.pixels, input.width, input.height, gw, gh);
        for (auto& px : linearGuide.pixels) {
            const RGB q = ColorConverter::applyMatrix(px, toSrgb);
            px = params.displayV5ExpWb.active
                ? applyDisplayV5ExposureWb(q, params.displayV5ExpWb)
                : RGB(q.r * exposureStrength[0], q.g * exposureStrength[1], q.b * exposureStrength[2]);
        }
    }
    resolveSpotHealSources(linearGuide, params.spotHeal, params.roiMap, localResolved);
    return &localResolved;
}

void D3D11PhotoRenderer::Impl::runSpotHealItemBanded(
    ImageData& host, const SpotHealItem& item, const ResolvedSpotHealItem& res,
    const SubRectMap& outerRoi, const SpotHealAuxPatchSet* outerAuxPatches,
    uint32_t pw, uint32_t ph, bool unbounded) {
    SpotHealOptions singleOpts;
    singleOpts.items.push_back(item);
    std::vector<ResolvedSpotHealItem> singleResolved{res};
    const auto itemPacked = packSpotHealGpuDescriptor(
        pw, ph, outerRoi, singleOpts, singleResolved, nullptr, unbounded);
    if (!itemPacked.valid || itemPacked.items.empty()) return;
    const auto& gi = itemPacked.items[0];
    if (gi.bboxX0 >= gi.bboxX1 || gi.bboxY0 >= gi.bboxY1) return;

    const bool outerRoiActive = outerRoi.active();
    const double outerOffX = outerRoiActive ? (outerRoi.sourceX0 / static_cast<double>(outerRoi.fullWidth)) : 0.0;
    const double outerOffY = outerRoiActive ? (outerRoi.sourceY0 / static_cast<double>(outerRoi.fullHeight)) : 0.0;
    const double outerScaleX = outerRoiActive ? std::max(1e-6, outerRoi.sourceSpanX / static_cast<double>(outerRoi.fullWidth)) : 1.0;
    const double outerScaleY = outerRoiActive ? std::max(1e-6, outerRoi.sourceSpanY / static_cast<double>(outerRoi.fullHeight)) : 1.0;
    const double fullWorkW = static_cast<double>(pw) / outerScaleX;
    const double fullWorkH = static_cast<double>(ph) / outerScaleY;
    const double invFullW = 1.0 / std::max(1.0, fullWorkW);
    const double invFullH = 1.0 / std::max(1.0, fullWorkH);
    const size_t rowBytes = static_cast<size_t>(pw) * sizeof(RGB);
    const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, static_cast<size_t>(pw) * (65535u * 16u));

    const uint32_t halo = static_cast<uint32_t>(spotHealItemHaloPx(
        item, std::max(1, static_cast<int>(std::lround(fullWorkW))), std::max(1, static_cast<int>(std::lround(fullWorkH)))));
    const size_t minBandRows = std::min<size_t>(
        ph, static_cast<size_t>(2u) * (static_cast<size_t>(halo) + 2u) + std::min<size_t>(ph, 32u));
    const size_t haloBytes = minBandRows <= (std::numeric_limits<size_t>::max() / rowBytes)
        ? (minBandRows * rowBytes) : std::numeric_limits<size_t>::max();
    const size_t bandLimit = std::max(kPhotoTileBytes, haloBytes);
    if (budget.maxBufferBytes > 0u && bandLimit > budget.maxBufferBytes) {
        throw GpuCapabilityLimitError("Spot heal band exceeds Direct3D 11 buffer limit");
    }
    const double uMin = outerOffX + ((static_cast<double>(gi.bboxX0) + 0.5) / pw) * outerScaleX;
    const double uMax = outerOffX + ((static_cast<double>(gi.bboxX1) - 0.5) / pw) * outerScaleX;
    const double srcUMin = std::clamp(uMin + res.du - gi.rBgU - 2.0 * invFullW, 0.0, 1.0);
    const double srcUMax = std::clamp(uMax + res.du + gi.rBgU + 2.0 * invFullW, 0.0, 1.0);
    const int sX0 = std::clamp(static_cast<int>(std::floor((srcUMin - outerOffX) / outerScaleX * pw)) - 2, 0, static_cast<int>(pw));
    const int sX1 = std::clamp(static_cast<int>(std::ceil((srcUMax - outerOffX) / outerScaleX * pw)) + 2, 0, static_cast<int>(pw));
    const uint32_t auxWidth = sX1 > sX0 ? static_cast<uint32_t>(sX1 - sX0) : 0u;
    uint32_t maxAuxOutRows = gi.bboxY1 - gi.bboxY0;
    if (auxWidth > 0u) {
        const size_t auxRowBytes = static_cast<size_t>(auxWidth) * sizeof(RGB);
        const size_t maxAuxHeight = std::max<size_t>(1u, kPhotoTileBytes / std::max<size_t>(1u, auxRowBytes));
        const size_t padH = static_cast<size_t>(2u * halo + 4u);
        maxAuxOutRows = static_cast<uint32_t>(std::max<size_t>(1u, maxAuxHeight > padH ? maxAuxHeight - padH : 1u));
    }

    const PhotoBands plan(pw, ph, pw, ph, bandLimit, dispatchLimit);
    size_t sourceCap = 0u;
    for (uint32_t row = gi.bboxY0; row < gi.bboxY1;) {
        const auto band = plan.at(row, halo);
        const uint32_t outRows = std::min({band.rows, gi.bboxY1 - row, maxAuxOutRows});
        sourceCap = std::max(sourceCap, static_cast<size_t>(band.last - band.first + 1u) * pw);
        row += outRows;
    }
    allocate(tileSource, sourceCap, false);
    allocate(processing[0], sourceCap, true);

    const uint32_t bw = gi.bboxX1 - gi.bboxX0;
    const uint32_t bh = gi.bboxY1 - gi.bboxY0;
    ImageData itemOut(static_cast<int>(bw), static_cast<int>(bh));

    for (uint32_t row = gi.bboxY0; row < gi.bboxY1;) {
        checkProcessingCancellation();
        const auto band = plan.at(row, halo);
        const uint32_t outRows = std::min({band.rows, gi.bboxY1 - row, maxAuxOutRows});
        const uint32_t bandRows = band.last - band.first + 1u;
        write(tileSource, host.pixels.data() + static_cast<size_t>(band.first) * pw, static_cast<size_t>(bandRows) * pw);

        const SubRectMap bandRoi = composeBandSubRectMap(outerRoi, pw, ph, band.first, bandRows);
        SpotHealAuxPatchSet bandAux;
        buildSpotHealBandAuxSlice(host, outerRoi, outerAuxPatches, pw, ph, band.first, band.last,
            row, outRows, res, gi.rBgV, sX0, sX1, outerOffX, outerOffY, outerScaleX, outerScaleY, invFullH, bandAux);
        const auto bandPacked = packSpotHealGpuDescriptor(
            pw, bandRows, bandRoi, singleOpts, singleResolved,
            bandAux.empty() ? nullptr : &bandAux, unbounded);
        if (!bandPacked.valid || bandPacked.items.empty()) {
            for (uint32_t dy = 0u; dy < outRows; ++dy) {
                std::memcpy(
                    itemOut.pixels.data() + static_cast<size_t>(row - gi.bboxY0 + dy) * bw,
                    host.pixels.data() + static_cast<size_t>(row + dy) * pw + gi.bboxX0,
                    static_cast<size_t>(bw) * sizeof(RGB));
            }
            row += outRows;
            continue;
        }
        const auto& bgi = bandPacked.items[0];
        allocateTyped(spotHealDesc, bandPacked.descWords.size(), sizeof(uint32_t), false);
        writeBytes(spotHealDesc, bandPacked.descWords.data(), bandPacked.descWords.size() * sizeof(uint32_t));
        if (!bandPacked.auxPixels.empty()) {
            allocateTyped(spotHealAux, bandPacked.auxPixels.size(), sizeof(float), false);
            writeBytes(spotHealAux, bandPacked.auxPixels.data(), bandPacked.auxPixels.size() * sizeof(float));
        } else {
            const float dummyZero = 0.0f;
            allocateTyped(spotHealAux, 1u, sizeof(float), false);
            writeBytes(spotHealAux, &dummyZero, sizeof(float));
        }
        spotHealGpuKey = 0u;
        dispatchSpotHeal({3u, 0u, pw, bandRows, bgi.bboxX0, bgi.bboxY0, bgi.bboxX1, bgi.bboxY1},
                         tileSource, processing[0], pw, bandRows);
        const size_t outOffsetBytes = static_cast<size_t>(row - band.first) * pw * sizeof(RGB);
        const size_t outBytes = static_cast<size_t>(outRows) * pw * sizeof(RGB);
        withMappedReadRange(processing[0], outOffsetBytes, outBytes, [&](const void* ptr) {
            const auto* srcRows = static_cast<const RGB*>(ptr);
            for (uint32_t dy = 0u; dy < outRows; ++dy) {
                std::memcpy(
                    itemOut.pixels.data() + static_cast<size_t>(row - gi.bboxY0 + dy) * bw,
                    srcRows + static_cast<size_t>(dy) * pw + gi.bboxX0,
                    static_cast<size_t>(bw) * sizeof(RGB));
            }
        });
        ++readbacks;
        checked(d3d11DeviceStatus(*device.Get()));
        row += outRows;
    }
    for (uint32_t dy = 0u; dy < bh; ++dy) {
        std::memcpy(
            host.pixels.data() + static_cast<size_t>(gi.bboxY0 + dy) * pw + gi.bboxX0,
            itemOut.pixels.data() + static_cast<size_t>(dy) * bw,
            static_cast<size_t>(bw) * sizeof(RGB));
    }
}

void D3D11PhotoRenderer::Impl::runSpotHealBanded(
    ImageData& host, const GpuSourceSpan& input,
    const ColorConverter::Matrix3x3& toSrgb, const float exposureStrength[3],
    uint32_t pw, uint32_t ph, const RenderParams& params) {
    if (pw == 0u || ph == 0u || !params.spotHeal.active()) return;
    std::vector<ResolvedSpotHealItem> localResolved;
    const auto* resolvedPtr = resolveSpotHealItems(input, toSrgb, exposureStrength, params, localResolved);
    if (!resolvedPtr || resolvedPtr->size() != params.spotHeal.items.size()) return;
    const bool unbounded = usesSceneGamutCompression(params.processingVersion);
    ensureSpotHealShader();
    struct BandGuard {
        Impl& impl;
        ~BandGuard() noexcept {
            impl.tileSource = {};
            impl.processing[0] = {};
            impl.processing[1] = {};
            impl.spotHealAux = {};
            impl.trimDxgi();
        }
    } guard{*this};
    for (size_t i = 0; i < params.spotHeal.items.size(); ++i) {
        const SpotHealItem& item = params.spotHeal.items[i];
        const ResolvedSpotHealItem& res = (*resolvedPtr)[i];
        if (!item.active() || !res.active) continue;
        runSpotHealItemBanded(host, item, res, params.roiMap, params.spotHealAuxPatches.get(), pw, ph, unbounded);
    }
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
                    usesSceneGamutCompression(params.processingVersion), nullptr, true, nullptr, &texCtx, params.displayInput)) {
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
