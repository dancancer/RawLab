#include "backends/gpu/common/d3d11_allocator.h"

#include <atomic>
#include <mutex>
#include <new>

namespace sony2fuji {
namespace {

// {5C0E7A51-2B7D-4C1E-9F3A-6D2B8E41A933}
constexpr GUID kLedgerGuid = {0x5c0e7a51, 0x2b7d, 0x4c1e, {0x9f, 0x3a, 0x6d, 0x2b, 0x8e, 0x41, 0xa9, 0x33}};
// {A3F1C2D4-7E58-4B09-8C6A-1F2E3D4C5933}
constexpr GUID kTokenGuid = {0xa3f1c2d4, 0x7e58, 0x4b09, {0x8c, 0x6a, 0x1f, 0x2e, 0x3d, 0x4c, 0x59, 0x33}};

// 最小的 COM 对象：设备和资源的私有数据只接受 IUnknown，释放时机由 D3D11 管理。
class RefCounted : public IUnknown {
public:
    virtual ~RefCounted() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown)) {
            *out = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1u, std::memory_order_relaxed) + 1u; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = refs_.fetch_sub(1u, std::memory_order_acq_rel) - 1u;
        if (left == 0u) delete this;
        return left;
    }

private:
    std::atomic<ULONG> refs_{1u};
};

class LedgerHolder final : public RefCounted {
public:
    GpuMemoryLedger ledger;
};

// 挂在资源上；资源销毁时 D3D11 释放它，析构里把字节扣回账本。
class AllocationToken final : public RefCounted {
public:
    AllocationToken(LedgerHolder* holder, uint64_t bytes, bool deviceLocal) noexcept
        : holder_(holder), bytes_(bytes), deviceLocal_(deviceLocal) {
        holder_->AddRef();
        holder_->ledger.allocated(bytes_, deviceLocal_);
    }
    ~AllocationToken() override {
        holder_->ledger.released(bytes_, deviceLocal_);
        holder_->Release();
    }

private:
    LedgerHolder* holder_;
    uint64_t bytes_;
    bool deviceLocal_;
};

LedgerHolder* ledgerHolder(ID3D11Device* device) noexcept {
    if (!device) return nullptr;
    // 同一设备可能被多个线程第一次使用（照片和 HDR 各自的工作线程），取或建要串行。
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    IUnknown* existing = nullptr;
    UINT size = sizeof(existing);
    if (SUCCEEDED(device->GetPrivateData(kLedgerGuid, &size, &existing)) && existing) {
        // GetPrivateData 对接口数据会加一次引用；设备仍持有它，这里只借用指针。
        auto* holder = static_cast<LedgerHolder*>(existing);
        holder->Release();
        return holder;
    }
    auto* holder = new (std::nothrow) LedgerHolder();
    if (!holder) return nullptr;
    const HRESULT hr = device->SetPrivateDataInterface(kLedgerGuid, holder);
    holder->Release();
    return SUCCEEDED(hr) ? holder : nullptr;
}

void track(ID3D11Device* device, ID3D11DeviceChild* resource, uint64_t bytes, bool deviceLocal) noexcept {
    LedgerHolder* holder = ledgerHolder(device);
    if (!holder || !resource) return;
    auto* token = new (std::nothrow) AllocationToken(holder, bytes, deviceLocal);
    if (!token) return;
    // 挂不上时 token 在下面的 Release 里析构，账本随即扣回，不会多记。
    resource->SetPrivateDataInterface(kTokenGuid, token);
    token->Release();
}

uint32_t formatBytes(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return 16u;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:
        return 8u;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_TYPELESS:
        return 4u;
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
        return 2u;
    case DXGI_FORMAT_R8_UNORM:
        return 1u;
    default:
        return 16u;
    }
}

} // namespace

uint64_t d3d11ResourceBytes(const D3D11_BUFFER_DESC& desc) noexcept {
    return desc.ByteWidth;
}

uint64_t d3d11ResourceBytes(const D3D11_TEXTURE2D_DESC& desc) noexcept {
    uint64_t total = 0;
    uint64_t w = desc.Width, h = desc.Height;
    const UINT levels = desc.MipLevels == 0u ? 32u : desc.MipLevels;
    for (UINT level = 0; level < levels; ++level) {
        total += w * h;
        if (w == 1u && h == 1u) break;
        w = w > 1u ? w / 2u : 1u;
        h = h > 1u ? h / 2u : 1u;
    }
    return total * formatBytes(desc.Format) * (desc.ArraySize ? desc.ArraySize : 1u) *
        (desc.SampleDesc.Count ? desc.SampleDesc.Count : 1u);
}

uint64_t d3d11ResourceBytes(const D3D11_TEXTURE3D_DESC& desc) noexcept {
    uint64_t total = 0;
    uint64_t w = desc.Width, h = desc.Height, d = desc.Depth;
    const UINT levels = desc.MipLevels == 0u ? 32u : desc.MipLevels;
    for (UINT level = 0; level < levels; ++level) {
        total += w * h * d;
        if (w == 1u && h == 1u && d == 1u) break;
        w = w > 1u ? w / 2u : 1u;
        h = h > 1u ? h / 2u : 1u;
        d = d > 1u ? d / 2u : 1u;
    }
    return total * formatBytes(desc.Format);
}

bool d3d11ResourceDeviceLocal(D3D11_USAGE usage) noexcept {
    return usage != D3D11_USAGE_STAGING && usage != D3D11_USAGE_DYNAMIC;
}

HRESULT d3d11CreateBuffer(ID3D11Device* device, const D3D11_BUFFER_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Buffer** buffer) noexcept {
    if (!device || !desc || !buffer) return E_INVALIDARG;
    const HRESULT hr = device->CreateBuffer(desc, initialData, buffer);
    if (SUCCEEDED(hr)) track(device, *buffer, d3d11ResourceBytes(*desc), d3d11ResourceDeviceLocal(desc->Usage));
    return hr;
}

HRESULT d3d11CreateTexture2D(ID3D11Device* device, const D3D11_TEXTURE2D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture2D** texture) noexcept {
    if (!device || !desc || !texture) return E_INVALIDARG;
    const HRESULT hr = device->CreateTexture2D(desc, initialData, texture);
    if (SUCCEEDED(hr)) track(device, *texture, d3d11ResourceBytes(*desc), d3d11ResourceDeviceLocal(desc->Usage));
    return hr;
}

HRESULT d3d11CreateTexture3D(ID3D11Device* device, const D3D11_TEXTURE3D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture3D** texture) noexcept {
    if (!device || !desc || !texture) return E_INVALIDARG;
    const HRESULT hr = device->CreateTexture3D(desc, initialData, texture);
    if (SUCCEEDED(hr)) track(device, *texture, d3d11ResourceBytes(*desc), d3d11ResourceDeviceLocal(desc->Usage));
    return hr;
}

GpuMemoryLedger* d3d11DeviceLedger(ID3D11Device* device) noexcept {
    LedgerHolder* holder = ledgerHolder(device);
    return holder ? &holder->ledger : nullptr;
}

} // namespace sony2fuji
