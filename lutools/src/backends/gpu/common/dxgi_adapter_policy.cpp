#include "backends/gpu/common/dxgi_adapter_policy.h"

#if defined(_WIN32)
#include <dxgi1_4.h>
#include <wrl/client.h>

namespace sony2fuji {

D3D11AdapterMemory queryD3D11AdapterMemory(IDXGIAdapter* adapter) noexcept {
    D3D11AdapterMemory memory;
    if (!adapter) return memory;
    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(adapter->GetDesc(&desc))) {
        memory.dedicatedVideoMemory = desc.DedicatedVideoMemory;
        memory.sharedSystemMemory = desc.SharedSystemMemory;
    }
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (SUCCEEDED(adapter->QueryInterface(IID_PPV_ARGS(adapter3.GetAddressOf()))) && adapter3 &&
        SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
        memory.hasVideoMemoryInfo = true;
        memory.localBudget = info.Budget;
        memory.localCurrentUsage = info.CurrentUsage;
    }
    return memory;
}

} // namespace sony2fuji
#endif
