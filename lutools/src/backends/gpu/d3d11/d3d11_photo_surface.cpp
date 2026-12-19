#include "backends/gpu/d3d11/d3d11_photo_internal.h"
#include "backends/gpu/common/dxgi_adapter_policy.h"
#include "backends/gpu/common/d3d11_allocator.h"
#if defined(RAWLAB_D3D11_TESTING)
#include "d3d11_test_hooks.h"
#endif
#ifdef RGB
#undef RGB
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <thread>
#include <vector>

namespace sony2fuji {

using d3d11_detail::checked;

void D3D11PhotoRenderer::Impl::runOutputSharpenResident(
    Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, float strength,
    bool unbounded, uint32_t targetGamut) {
    ensureOutputPostShaders();
    const uint32_t count = w * h;
    allocate(dstBuf, count, true);
    D3DOutputPostGpuParams op{};
    op.width = w; op.height = h; op.strength = strength; op.channels = 3u;
    op.pad0 = unbounded ? 1u : 0u;
    op.pad1 = targetGamut;
    context->CSSetShader(outputSharpenShader.Get(), nullptr, 0);
    auto cb = outputPostConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    auto srv = srcBuf.srv.Get();
    auto uav = dstBuf.uav.Get();
    context->CSSetShaderResources(0, 1, &srv);
    context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    constexpr uint32_t kChunk = 65535u * 128u;
    for (uint32_t off = 0; off < count; off += kChunk) {
        checkProcessingCancellation();
        const uint32_t chunk = std::min(kChunk, count - off);
        op.baseIndex = off;
        context->UpdateSubresource(cb, 0, nullptr, &op, 0, 0);
        context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
    }
    ID3D11ShaderResourceView* emptyS = nullptr;
    ID3D11UnorderedAccessView* emptyU = nullptr;
    context->CSSetShaderResources(0, 1, &emptyS);
    context->CSSetUnorderedAccessViews(0, 1, &emptyU, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::runQuantizeTpdfResident(
    Buffer& srcBuf, uint32_t w, uint32_t h, uint32_t channels, OwnedPixelBuffer& outBuf, uint32_t targetGamut) {
    ensureOutputPostShaders();
    const size_t totalBytes = static_cast<size_t>(w) * h * channels;
    allocateRawBytes(uint8Out, totalBytes);
    const uint32_t totalWords = static_cast<uint32_t>((totalBytes + 3u) / 4u);
    D3DOutputPostGpuParams op{};
    op.width = w; op.height = h; op.channels = channels;
    op.pad1 = targetGamut;
    context->CSSetShader(quantizeTpdfShader.Get(), nullptr, 0);
    auto cb = outputPostConstants.Get();
    context->CSSetConstantBuffers(0, 1, &cb);
    auto srv = srcBuf.srv.Get();
    ID3D11UnorderedAccessView* uavs[2] = {nullptr, uint8Out.uav.Get()};
    context->CSSetShaderResources(0, 1, &srv);
    context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    constexpr uint32_t kChunk = 65535u * 128u;
    for (uint32_t off = 0; off < totalWords; off += kChunk) {
        checkProcessingCancellation();
        const uint32_t chunk = std::min(kChunk, totalWords - off);
        op.baseIndex = off;
        context->UpdateSubresource(cb, 0, nullptr, &op, 0, 0);
        context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
    }
    ID3D11ShaderResourceView* emptyS = nullptr;
    ID3D11UnorderedAccessView* emptyU[2]{};
    context->CSSetShaderResources(0, 1, &emptyS);
    context->CSSetUnorderedAccessViews(0, 2, emptyU, nullptr);
    checked(d3d11DeviceStatus(*device.Get()));

    std::unique_ptr<void, decltype(&std::free)> hostBytes(std::malloc(totalBytes), std::free);
    if (!hostBytes) throw std::bad_alloc();
    withMappedRead(uint8Out, uint8Out.bytes, [&](const void* ptr) {
        std::memcpy(hostBytes.get(), ptr, totalBytes);
    });
    ++readbacks;
    outBuf.data = hostBytes.release();
    outBuf.sizeBytes = totalBytes;
    outBuf.width = w;
    outBuf.height = h;
    outBuf.strideBytes = w * channels;
    outBuf.format = (channels == 4u) ? PixelBufferFormat::RGBA8 : PixelBufferFormat::RGB8;
}

void D3D11PhotoRenderer::Impl::flushAndWait() {
    D3D11_QUERY_DESC qd{};
    qd.Query = D3D11_QUERY_EVENT;
    ComPtr<ID3D11Query> fence;
    checked(device->CreateQuery(&qd, &fence));
    context->End(fence.Get());
    context->Flush();
    BOOL done = FALSE;
    for (;;) {
        const HRESULT hr = context->GetData(fence.Get(), &done, sizeof(done), 0);
        if (hr == S_OK && done) break;
        if (hr != S_FALSE) checked(hr);
        checkProcessingCancellation();
        std::this_thread::yield();
    }
    checked(d3d11DeviceStatus(*device.Get()));
}

void D3D11PhotoRenderer::Impl::writeGpuSurfaceAndStats(
    Buffer& srcBuf, uint32_t w, uint32_t h,
    ID3D11Texture2D* sharedTex, const D3D11_TEXTURE2D_DESC& texDesc,
    GpuRenderStatsRequest* stats) {
    ensureSurfaceShaders();
    const uint64_t totalPixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    const uint64_t groups = (totalPixels + 255u) / 256u;
    const uint32_t gx = static_cast<uint32_t>(std::min<uint64_t>(std::max<uint64_t>(groups, 1u), 32768u));
    const uint32_t gy = static_cast<uint32_t>((groups + gx - 1u) / gx);
    const bool wantStats = stats && stats->output && (stats->computeHistogram || stats->computeClipping);
    const bool wantClip = wantStats && stats->computeClipping;

    ComPtr<ID3D11Texture2D> drawTex = sharedTex;
    bool needCopyToShared = false;
    if (!(texDesc.BindFlags & D3D11_BIND_RENDER_TARGET)) {
        D3D11_TEXTURE2D_DESC rtDesc{};
        rtDesc.Width = w;
        rtDesc.Height = h;
        rtDesc.MipLevels = 1u;
        rtDesc.ArraySize = 1u;
        rtDesc.Format = texDesc.Format;
        rtDesc.SampleDesc.Count = 1u;
        rtDesc.Usage = D3D11_USAGE_DEFAULT;
        rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
        checked(d3d11CreateTexture2D(device.Get(), &rtDesc, nullptr, &drawTex));
        needCopyToShared = true;
    }

    ComPtr<ID3D11RenderTargetView> rtv;
    checked(device->CreateRenderTargetView(drawTex.Get(), nullptr, &rtv));

    D3DSurfaceParams sp{};
    sp.width = w;
    sp.height = h;
    sp.includeClipping = wantClip ? 1u : 0u;
    sp.dispatchGroupsX = gx;
    context->UpdateSubresource(surfaceConstants.Get(), 0, nullptr, &sp, 0, 0);

    ID3D11Buffer* cb = surfaceConstants.Get();
    ID3D11ShaderResourceView* srv = srcBuf.srv.Get();
    ID3D11RenderTargetView* rtvs[1]{rtv.Get()};
    D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(surfaceVs.Get(), nullptr, 0);
    context->PSSetShader(surfacePs.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, &cb);
    context->PSSetShaderResources(0, 1, &srv);
    context->RSSetViewports(1, &vp);
    context->RSSetState(surfaceRasterizer.Get());
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    context->OMSetDepthStencilState(nullptr, 0u);
    context->OMSetRenderTargets(1, rtvs, nullptr);
    context->Draw(3u, 0u);

    ID3D11RenderTargetView* nullRtvs[1]{nullptr};
    ID3D11ShaderResourceView* nullSrv = nullptr;
    context->OMSetRenderTargets(1, nullRtvs, nullptr);
    context->PSSetShaderResources(0, 1, &nullSrv);
    if (needCopyToShared) {
        context->CopyResource(sharedTex, drawTex.Get());
    }

    if (wantStats) {
        constexpr size_t kCounterCount = 770u;
        const uint32_t zeroCounters[kCounterCount]{};
        allocateTyped(surfaceStatsTotals, kCounterCount, sizeof(uint32_t), true);
        writeBytes(surfaceStatsTotals, zeroCounters, sizeof(zeroCounters));
        if (wantClip) {
            allocateRawBytes(surfaceStatsClipOut, static_cast<size_t>(totalPixels) * 4u);
        } else if (surfaceStatsClipDummy.bytes == 0) {
            allocateRawBytes(surfaceStatsClipDummy, 4u);
        }
        Buffer& clipBuf = wantClip ? surfaceStatsClipOut : surfaceStatsClipDummy;

        context->CSSetShader(surfaceStatsCs.Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, &cb);
        context->CSSetShaderResources(0, 1, &srv);
        ID3D11UnorderedAccessView* uavs[2]{surfaceStatsTotals.uav.Get(), clipBuf.uav.Get()};
        context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        context->Dispatch(gx, gy, 1u);

        ID3D11UnorderedAccessView* nullUavs[2]{nullptr, nullptr};
        context->CSSetShaderResources(0, 1, &nullSrv);
        context->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);

        uint32_t hostTotals[kCounterCount]{};
        withMappedRead(surfaceStatsTotals, sizeof(hostTotals), [&](const void* ptr) {
            std::memcpy(hostTotals, ptr, sizeof(hostTotals));
        });
        for (size_t i = 0; i < 768u; ++i) {
            stats->output->histogram[i] = hostTotals[i];
        }
        stats->output->shadows = hostTotals[768];
        stats->output->highlights = hostTotals[769];
        if (wantClip) {
            const size_t clipBytes = static_cast<size_t>(totalPixels) * 4u;
            stats->output->clipping.resize(clipBytes);
            withMappedRead(surfaceStatsClipOut, clipBytes, [&](const void* ptr) {
                std::memcpy(stats->output->clipping.data(), ptr, clipBytes);
            });
        } else {
            stats->output->clipping.clear();
        }
        stats->computed = true;
        stats->clippingComputed = wantClip;
    }

    flushAndWait();
}

bool d3d11SupportsSharedSurface(uint32_t& outLuidLow, int32_t& outLuidHigh) noexcept {
    outLuidLow = 0u;
    outLuidHigh = 0;
    if (D3D11PhotoRenderer::disabledByEnvironment()) {
        return false;
    }
#if defined(RAWLAB_D3D11_TESTING)
    return false;
#else
    try {
        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))) || !factory) {
            return false;
        }
        std::vector<Microsoft::WRL::ComPtr<IDXGIAdapter1>> adapters;
        for (UINT i = 0;; ++i) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (adapter && SUCCEEDED(adapter->GetDesc1(&desc)) && isHardwareDxgiAdapterDesc(desc)) {
                adapters.push_back(adapter);
            }
        }
        std::stable_sort(adapters.begin(), adapters.end(), [](const auto& a, const auto& b) {
            DXGI_ADAPTER_DESC1 x{}, y{};
            a->GetDesc1(&x);
            b->GetDesc1(&y);
            return x.DedicatedVideoMemory > y.DedicatedVideoMemory;
        });
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        for (const auto& adapter : adapters) {
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
            if (SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context)) &&
                device) {
                Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
                Microsoft::WRL::ComPtr<IDXGIAdapter> chosenAdapter;
                Microsoft::WRL::ComPtr<IDXGIAdapter1> chosenAdapter1;
                DXGI_ADAPTER_DESC1 adesc{};
                if (SUCCEEDED(device.As(&dxgiDevice)) && dxgiDevice &&
                    SUCCEEDED(dxgiDevice->GetAdapter(&chosenAdapter)) && chosenAdapter &&
                    SUCCEEDED(chosenAdapter.As(&chosenAdapter1)) && chosenAdapter1 &&
                    SUCCEEDED(chosenAdapter1->GetDesc1(&adesc)) &&
                    isHardwareDxgiAdapterDesc(adesc)) {
                    outLuidLow = static_cast<uint32_t>(adesc.AdapterLuid.LowPart);
                    outLuidHigh = static_cast<int32_t>(adesc.AdapterLuid.HighPart);
                    return true;
                }
            }
        }
    } catch (...) {
        outLuidLow = 0u;
        outLuidHigh = 0;
    }
    return false;
#endif
}

} // namespace sony2fuji
