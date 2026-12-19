#pragma once

#include "base/gpu_memory_budget.h"

#include <d3d11.h>

#include <cstdint>

namespace sony2fuji {

// lutools 里 D3D11 后端创建缓冲和纹理的唯一入口（scripts/ci/test_d3d11_vram_allocator.py 检查）。
// 每个资源的字节数记到所属设备的账本上，资源销毁时自动扣回，计划器的峰值可以和实测对账。
// 参数与返回值同 ID3D11Device 的同名方法。
HRESULT d3d11CreateBuffer(ID3D11Device* device, const D3D11_BUFFER_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Buffer** buffer) noexcept;
HRESULT d3d11CreateTexture2D(ID3D11Device* device, const D3D11_TEXTURE2D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture2D** texture) noexcept;
HRESULT d3d11CreateTexture3D(ID3D11Device* device, const D3D11_TEXTURE3D_DESC* desc,
    const D3D11_SUBRESOURCE_DATA* initialData, ID3D11Texture3D** texture) noexcept;

// 设备的账本：第一次调用时挂到设备上（SetPrivateDataInterface），随设备释放。device 为空时返回 nullptr。
// 同一设备上的照片渲染器、滤镜设备和 HDR 上下文共用一本账。
GpuMemoryLedger* d3d11DeviceLedger(ID3D11Device* device) noexcept;

// 资源记账口径：缓冲按 ByteWidth；纹理按宽 x 高 x 数组层 x 每像素字节（含全部 mip 级），
// 未登记的格式按 16 B/px 计上界。STAGING 与 DYNAMIC 资源记为 CPU 可见内存，不计入独占显存。
uint64_t d3d11ResourceBytes(const D3D11_BUFFER_DESC& desc) noexcept;
uint64_t d3d11ResourceBytes(const D3D11_TEXTURE2D_DESC& desc) noexcept;
uint64_t d3d11ResourceBytes(const D3D11_TEXTURE3D_DESC& desc) noexcept;
bool d3d11ResourceDeviceLocal(D3D11_USAGE usage) noexcept;

} // namespace sony2fuji
