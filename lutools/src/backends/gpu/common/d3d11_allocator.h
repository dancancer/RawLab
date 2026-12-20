#pragma once

#include "base/gpu_memory_budget.h"

#include <d3d11.h>

#include <cstdint>

namespace sony2fuji {

HRESULT d3d11CreateBuffer(ID3D11Device* device, const D3D11_BUFFER_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Buffer** buffer) noexcept;
HRESULT d3d11CreateTexture2D(ID3D11Device* device, const D3D11_TEXTURE2D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture2D** texture) noexcept;
HRESULT d3d11CreateTexture3D(ID3D11Device* device, const D3D11_TEXTURE3D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture3D** texture) noexcept;

GpuMemoryLedger* d3d11DeviceLedger(ID3D11Device* device) noexcept;

uint64_t d3d11ResourceBytes(const D3D11_BUFFER_DESC& desc) noexcept;
uint64_t d3d11ResourceBytes(const D3D11_TEXTURE2D_DESC& desc) noexcept;
uint64_t d3d11ResourceBytes(const D3D11_TEXTURE3D_DESC& desc) noexcept;
bool d3d11ResourceDeviceLocal(D3D11_USAGE usage) noexcept;

}
