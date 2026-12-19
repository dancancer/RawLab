#pragma once

#include "base/gpu_memory_budget.h"

#include <cstdint>

#if defined(_WIN32)
struct IDXGIAdapter;
#endif

namespace sony2fuji {

// Matches DXGI_ADAPTER_FLAG_SOFTWARE without requiring <dxgi.h> in cross-platform tests.
inline constexpr uint32_t kDxgiAdapterFlagSoftware = 2u;
// Microsoft Basic Render Driver (WARP) PCI IDs. Some headless or paravirtual Windows VMs
// enumerate this adapter with Flags == 0 (omitting DXGI_ADAPTER_FLAG_SOFTWARE) and still
// return S_OK from D3D11CreateDevice.
inline constexpr uint32_t kDxgiMicrosoftVendorId = 0x1414u;
inline constexpr uint32_t kDxgiMicrosoftBasicRenderDeviceId = 0x008cu;

constexpr bool isHardwareDxgiAdapter(uint32_t flags, uint32_t vendorId, uint32_t deviceId) noexcept {
    return (flags & kDxgiAdapterFlagSoftware) == 0u &&
           !(vendorId == kDxgiMicrosoftVendorId && deviceId == kDxgiMicrosoftBasicRenderDeviceId);
}

constexpr bool isSoftwareDxgiAdapter(uint32_t flags, uint32_t vendorId, uint32_t deviceId) noexcept {
    return !isHardwareDxgiAdapter(flags, vendorId, deviceId);
}

template <typename AdapterDesc>
constexpr bool isHardwareDxgiAdapterDesc(const AdapterDesc& desc) noexcept {
    return isHardwareDxgiAdapter(
        static_cast<uint32_t>(desc.Flags),
        static_cast<uint32_t>(desc.VendorId),
        static_cast<uint32_t>(desc.DeviceId));
}

template <typename AdapterDesc>
constexpr bool isSoftwareDxgiAdapterDesc(const AdapterDesc& desc) noexcept {
    return !isHardwareDxgiAdapterDesc(desc);
}

#if defined(_WIN32)
// 读取适配器描述和本地段 QueryVideoMemoryInfo（IDXGIAdapter3）；后者失败时 hasVideoMemoryInfo 为 false。
D3D11AdapterMemory queryD3D11AdapterMemory(IDXGIAdapter* adapter) noexcept;
#endif

#if defined(_WIN32) && defined(__dxgi_h__)
static_assert(kDxgiAdapterFlagSoftware == static_cast<uint32_t>(DXGI_ADAPTER_FLAG_SOFTWARE),
              "kDxgiAdapterFlagSoftware must match DXGI_ADAPTER_FLAG_SOFTWARE");
#endif

} // namespace sony2fuji
