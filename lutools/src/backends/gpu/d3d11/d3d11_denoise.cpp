#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/compute_denoise_shader.h"
#include "backends/gpu/d3d11/d3d11_eaw_shader.h"
#include "backends/gpu/d3d11/d3d11_filter_shader.h"
#include "backends/gpu/common/eaw_gpu.h"
#include "backends/gpu/common/photo_film_optics_shader.h"
#include "backends/gpu/common/filter_buffer_pool.h"
#include "backends/gpu/common/d3d11_allocator.h"
#include "backends/gpu/d3d11/d3d11_recovery.h"
#include "backends/gpu/d3d11/d3d11_shader_cache.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include "backends/gpu/common/dxgi_adapter_policy.h"
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#if defined(RAWLAB_D3D11_TESTING)
#include "d3d11_test_hooks.h"
#endif

namespace sony2fuji {
namespace {
using Microsoft::WRL::ComPtr;
void checked(HRESULT result) { if (FAILED(result)) throw D3D11Failure(result); }
struct Buffer final : FilterBuffer {
    ComPtr<ID3D11Buffer> data;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};
class Device final : public FilterDevice {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11ComputeShader> captureShader;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;
    FilterBufferPtr dummy;
    FilterBufferPool pool;
    FilterBufferPtr createBuffer(size_t count, const float* input) {
        if (!count || count > UINT32_MAX / sizeof(float)) throw GpuCapabilityLimitError("D3D11 filter buffer too large");
#if defined(RAWLAB_D3D11_TESTING)
        if (count > 1 && d3d11_test::allocationFailures > 0) {
            --d3d11_test::allocationFailures;
            throw std::runtime_error("Injected filter allocation failure");
        }
#endif
        auto buffer = std::make_unique<Buffer>();
        D3D11_BUFFER_DESC desc{}; desc.ByteWidth = static_cast<UINT>(count * sizeof(float)); desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.StructureByteStride = sizeof(float);
        D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = input;
        checked(d3d11CreateBuffer(device.Get(), &desc, input ? &data : nullptr, &buffer->data));
#if defined(RAWLAB_D3D11_TESTING)
        ++d3d11_test::filterAllocations;
#endif
        checked(device->CreateShaderResourceView(buffer->data.Get(), nullptr, &buffer->srv));
        checked(device->CreateUnorderedAccessView(buffer->data.Get(), nullptr, &buffer->uav));
        return buffer;
    }
    struct TrimContext final : FilterContext {
        FilterBufferPool* pool = nullptr;
        explicit TrimContext(FilterBufferPool* p) : pool(p) {}
        ~TrimContext() override {
            if (pool) {
                pool->trimIdleToBudget();
#if defined(RAWLAB_D3D11_TESTING)
                d3d11_test::idleFilterFloats = pool->idleFloats();
#endif
            }
        }
    };
public:
    void initialize(void* nativeDevice = nullptr, void* nativeContext = nullptr) {
        if (GetEnvironmentVariableW(L"RAWLAB_DISABLE_D3D11", nullptr, 0) > 0) throw GpuUnavailableError("D3D11 filters disabled");
        if (nativeDevice && nativeContext) {
            device = static_cast<ID3D11Device*>(nativeDevice);
            context = static_cast<ID3D11DeviceContext*>(nativeContext);
        } else {
#if defined(RAWLAB_D3D11_TESTING)
            d3d11_test::createDevice(device, context, true);
#else
            ComPtr<IDXGIFactory1> factory; checked(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())));
            std::vector<ComPtr<IDXGIAdapter1>> adapters;
            for (UINT i = 0;; ++i) {
                ComPtr<IDXGIAdapter1> adapter;
                const auto result = factory->EnumAdapters1(i, &adapter);
                if (result == DXGI_ERROR_NOT_FOUND) break;
                checked(result);
                DXGI_ADAPTER_DESC1 desc{}; checked(adapter->GetDesc1(&desc));
                if (isHardwareDxgiAdapterDesc(desc)) adapters.push_back(adapter);
            }
            std::stable_sort(adapters.begin(), adapters.end(), [](const auto& a, const auto& b) {
                DXGI_ADAPTER_DESC1 x{}, y{}; a->GetDesc1(&x); b->GetDesc1(&y);
                return x.DedicatedVideoMemory > y.DedicatedVideoMemory;
            });
            const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
            for (const auto& adapter : adapters) if (SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN,
                nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context))) break;
            if (!device) throw GpuUnavailableError("No D3D11 hardware filter adapter");
#endif
        }
        const std::string source = std::string(d3d11FilterFloatShaderPrefix()) + kFilmOpticsSharedShaderBody + filterShaderBody() +
            "\n[numthreads(128,1,1)] void main(uint3 id : SV_DispatchThreadID) { filterPixel(baseIndex + id.x); }\n";
        const auto bytecode = compileD3D11Shader(
            "RawLab filters", source, "main", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
        checked(device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, &shader));
        D3D11_BUFFER_DESC desc{}; desc.ByteWidth = sizeof(FilterParams); desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER; checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &constants));
        dummy = createBuffer(1, nullptr);
    }
    std::unique_ptr<FilterContext> activate() override { return std::make_unique<TrimContext>(&pool); }
    bool deviceLost() const override { return device.Get() && FAILED(d3d11DeviceStatus(*device.Get())); }
    void releaseIdleBuffers() override { pool.releaseIdle(); }
    void trimPool() override {
        pool.trimIdleToBudget();
        constexpr size_t kMaxIdleStagingBytes = 16 * 1024 * 1024;
        if (stagingBytes > kMaxIdleStagingBytes) {
            staging.Reset();
            stagingBytes = 0;
        }
    }
    FilterBufferPtr allocate(size_t count, const float* input = nullptr) override {
        if (!count || count > UINT32_MAX / sizeof(float)) throw GpuCapabilityLimitError("D3D11 filter buffer too large");
        return pool.acquire(count, input,
            [this](size_t n, const float* data) { return createBuffer(n, data); },
            [this](FilterBuffer& buf, size_t n, const float* data) { write(buf, n, data); });
    }
    void write(FilterBuffer& buffer, size_t count, const float* input) override {
        if (!count || count > UINT32_MAX / sizeof(float)) throw std::runtime_error("D3D11 filter write out of range");
        if (!input) return;
        D3D11_BOX box{};
        box.right = static_cast<UINT>(count * sizeof(float));
        box.bottom = box.back = 1;
        context->UpdateSubresource(static_cast<Buffer&>(buffer.underlying()).data.Get(), 0, &box, input, 0, 0);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void dispatch(FilterParams params, FilterBuffer& source, FilterBuffer* other,
                  FilterBuffer& output, FilterBuffer* second = nullptr) override {
        auto& a = static_cast<Buffer&>(source.underlying());
        auto& b = static_cast<Buffer&>((other ? *other : *dummy).underlying());
        auto& c = static_cast<Buffer&>(output.underlying());
        auto& d = static_cast<Buffer&>((second ? *second : *dummy).underlying());
        ID3D11ComputeShader* activeShader = shader.Get();
        if (params.stage >= static_cast<uint32_t>(FilterStage::CaptureGaussH)) {
            if (!captureShader) {
                const std::string csSource = std::string(d3d11FilterFloatShaderPrefix()) + captureSharpeningShaderBody() +
                    "\n[numthreads(128,1,1)] void main(uint3 id : SV_DispatchThreadID) { captureSharpeningPixel(baseIndex + id.x); }\n";
                const auto bytecode = compileD3D11Shader(
                    "RawLab capture sharpening", csSource, "main", "cs_5_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
                checked(device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, &captureShader));
            }
            activeShader = captureShader.Get();
        }
        context->CSSetShader(activeShader, nullptr, 0);
        auto cb = constants.Get(); context->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* views[] = {a.srv.Get(), b.srv.Get()};
        ID3D11UnorderedAccessView* outputs[] = {c.uav.Get(), second ? d.uav.Get() : nullptr};
        context->CSSetShaderResources(0, 2, views); context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
        constexpr uint32_t dispatchLimit = 65535 * 128;
        for (uint32_t offset = 0; offset < params.count;) {
            const auto chunk = std::min(dispatchLimit, params.count - offset);
            params.baseIndex = offset; context->UpdateSubresource(constants.Get(), 0, nullptr, &params, 0, 0);
            context->Dispatch((chunk + 127) / 128, 1, 1); offset += chunk;
        }
        ID3D11ShaderResourceView* emptyViews[2]{}; ID3D11UnorderedAccessView* emptyOutputs[2]{};
        context->CSSetShaderResources(0, 2, emptyViews); context->CSSetUnorderedAccessViews(0, 2, emptyOutputs, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void read(FilterBuffer& buffer, size_t count, float* output) override {
        if (!count || count > UINT32_MAX / sizeof(float)) throw std::runtime_error("D3D11 filter read out of range");
        const size_t bytes = count * sizeof(float);
        if (!staging || stagingBytes < bytes) {
            staging.Reset();
            stagingBytes = 0;
            D3D11_BUFFER_DESC desc{}; desc.ByteWidth = static_cast<UINT>(bytes);
            desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &staging));
            stagingBytes = bytes;
        }
        D3D11_BOX box{}; box.right = static_cast<UINT>(bytes); box.bottom = box.back = 1;
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0,
            static_cast<Buffer&>(buffer.underlying()).data.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{}; checked(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        std::memcpy(output, mapped.pData, bytes); context->Unmap(staging.Get(), 0);
        checked(d3d11DeviceStatus(*device.Get()));
    }
};

enum D3D11EawKernel {
    D3D11EawNormalizeOpponent,
    D3D11EawFilterScale,
    D3D11EawEnergyReduce1,
    D3D11EawEnergyReduce2,
    D3D11EawExtractPatch,
    D3D11EawInvOpponentAndDiff,
    D3D11EawGaussianBlurH,
    D3D11EawGaussianBlurV,
    D3D11EawRestoreCenter,
    D3D11EawKernelCount
};

class D3D11EawDevice final : public EawDevice {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> shaders[D3D11EawKernelCount];
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;
    FilterBufferPtr dummy;
    FilterBufferPool eawPool;

    FilterBufferPtr createEawBuffer(size_t count, const float* input) {
        if (!count || count > UINT32_MAX / sizeof(float)) throw GpuCapabilityLimitError("D3D11 C5 EAW buffer too large");
        auto buffer = std::make_unique<Buffer>();
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(count * sizeof(float));
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = sizeof(float);
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = input;
        checked(d3d11CreateBuffer(device.Get(), &desc, input ? &data : nullptr, &buffer->data));
        checked(device->CreateShaderResourceView(buffer->data.Get(), nullptr, &buffer->srv));
        checked(device->CreateUnorderedAccessView(buffer->data.Get(), nullptr, &buffer->uav));
        return buffer;
    }

    static EawShaderParams makeBaseParams(const EawGpuModel& model, const float opp3[3]) {
        EawShaderParams p{};
        for (int c = 0; c < 3; ++c) {
            p.normA[c] = model.a[c];
            p.normB[c] = model.b[c];
            p.normR[c] = model.r[c];
            p.sqrtB[c] = model.sqrtB[c];
            p.opp[c] = opp3[c];
        }
        return p;
    }

    void runShaderThreads(D3D11EawKernel kernel, EawShaderParams params, size_t totalItems,
                          FilterBuffer* in0, FilterBuffer* in1, FilterBuffer* out0, FilterBuffer* out1) {
        if (totalItems == 0) return;
        auto& a = static_cast<Buffer&>((in0 ? *in0 : *dummy).underlying());
        auto& b = static_cast<Buffer&>((in1 ? *in1 : *dummy).underlying());
        auto& c = static_cast<Buffer&>((out0 ? *out0 : *dummy).underlying());
        auto& d = static_cast<Buffer&>((out1 ? *out1 : *dummy).underlying());
        context->CSSetShader(shaders[kernel].Get(), nullptr, 0);
        auto cb = constants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* views[] = {in0 ? a.srv.Get() : nullptr, in1 ? b.srv.Get() : nullptr};
        ID3D11UnorderedAccessView* outputs[] = {out0 ? c.uav.Get() : nullptr, out1 ? d.uav.Get() : nullptr};
        context->CSSetShaderResources(0, 2, views);
        context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
        constexpr uint32_t dispatchLimit = 65535u * 128u;
        const uint32_t total = static_cast<uint32_t>(totalItems);
        for (uint32_t offset = 0; offset < total;) {
            const uint32_t chunk = std::min(dispatchLimit, total - offset);
            params.extra = offset;
            context->UpdateSubresource(constants.Get(), 0, nullptr, &params, 0, 0);
            context->Dispatch((chunk + 127u) / 128u, 1, 1);
            offset += chunk;
        }
        ID3D11ShaderResourceView* emptyViews[2]{};
        ID3D11UnorderedAccessView* emptyOutputs[2]{};
        context->CSSetShaderResources(0, 2, emptyViews);
        context->CSSetUnorderedAccessViews(0, 2, emptyOutputs, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }

    void runShaderGroups(D3D11EawKernel kernel, const EawShaderParams& params, uint32_t numGroups,
                         FilterBuffer* in0, FilterBuffer* out0) {
        if (numGroups == 0) return;
        auto& a = static_cast<Buffer&>((in0 ? *in0 : *dummy).underlying());
        auto& c = static_cast<Buffer&>((out0 ? *out0 : *dummy).underlying());
        context->CSSetShader(shaders[kernel].Get(), nullptr, 0);
        auto cb = constants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* views[] = {in0 ? a.srv.Get() : nullptr, nullptr};
        ID3D11UnorderedAccessView* outputs[] = {out0 ? c.uav.Get() : nullptr, nullptr};
        context->CSSetShaderResources(0, 2, views);
        context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
        context->UpdateSubresource(constants.Get(), 0, nullptr, &params, 0, 0);
        context->Dispatch(numGroups, 1, 1);
        ID3D11ShaderResourceView* emptyViews[2]{};
        ID3D11UnorderedAccessView* emptyOutputs[2]{};
        context->CSSetShaderResources(0, 2, emptyViews);
        context->CSSetUnorderedAccessViews(0, 2, emptyOutputs, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }

public:
    void initialize(void* nativeDevice = nullptr, void* nativeContext = nullptr) {
        if (GetEnvironmentVariableW(L"RAWLAB_DISABLE_D3D11", nullptr, 0) > 0) {
            throw GpuUnavailableError("D3D11 C5 EAW filters disabled");
        }
        if (nativeDevice && nativeContext) {
            device = static_cast<ID3D11Device*>(nativeDevice);
            context = static_cast<ID3D11DeviceContext*>(nativeContext);
        } else {
#if defined(RAWLAB_D3D11_TESTING)
            d3d11_test::createDevice(device, context, true);
#else
            ComPtr<IDXGIFactory1> factory;
            checked(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())));
            std::vector<ComPtr<IDXGIAdapter1>> adapters;
            for (UINT i = 0;; ++i) {
                ComPtr<IDXGIAdapter1> adapter;
                const auto result = factory->EnumAdapters1(i, &adapter);
                if (result == DXGI_ERROR_NOT_FOUND) break;
                checked(result);
                DXGI_ADAPTER_DESC1 desc{};
                checked(adapter->GetDesc1(&desc));
                if (isHardwareDxgiAdapterDesc(desc)) adapters.push_back(adapter);
            }
            std::stable_sort(adapters.begin(), adapters.end(), [](const auto& a, const auto& b) {
                DXGI_ADAPTER_DESC1 x{}, y{};
                a->GetDesc1(&x);
                b->GetDesc1(&y);
                return x.DedicatedVideoMemory > y.DedicatedVideoMemory;
            });
            const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
            for (const auto& adapter : adapters) {
                if (SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                                &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context))) {
                    break;
                }
            }
            if (!device) throw GpuUnavailableError("No D3D11 hardware adapter for C5 EAW");
#endif
        }
        static const char* kEntries[D3D11EawKernelCount] = {
            "eawNormalizeOpponent",
            "eawFilterScale",
            "eawEnergyReduce1",
            "eawEnergyReduce2",
            "eawExtractPatch",
            "eawInvOpponentAndDiff",
            "eawGaussianBlurH",
            "eawGaussianBlurV",
            "eawRestoreCenter"
        };
        const std::string src = d3d11EawShaderSource();
        for (int i = 0; i < D3D11EawKernelCount; ++i) {
            const auto bytecode = compileD3D11Shader(
                "RawLab eaw", src, kEntries[i], "cs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
            checked(device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, &shaders[i]));
        }
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(EawShaderParams);
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &constants));
        dummy = createEawBuffer(1, nullptr);
    }

    std::unique_ptr<FilterContext> activate() override { return std::make_unique<FilterContext>(); }
    size_t maxBufferFloats() const override { return 256ULL * 1024ULL * 1024ULL / sizeof(float); }
    bool deviceLost() const override { return device.Get() && FAILED(d3d11DeviceStatus(*device.Get())); }

    void releaseIdleBuffers() override { eawPool.releaseIdle(); }
    void trimPool() override {
        eawPool.trimIdleToBudget();
        constexpr size_t kMaxIdleStagingBytes = 16 * 1024 * 1024;
        if (stagingBytes > kMaxIdleStagingBytes) {
            staging.Reset();
            stagingBytes = 0;
        }
    }

    FilterBufferPtr allocate(size_t count, const float* input = nullptr) override {
        if (!count || count > UINT32_MAX / sizeof(float)) throw GpuCapabilityLimitError("D3D11 C5 EAW buffer too large");
        return eawPool.acquire(count, input,
            [this](size_t n, const float* data) { return createEawBuffer(n, data); },
            [this](FilterBuffer& buf, size_t n, const float* data) { write(buf, n, data); });
    }

    void write(FilterBuffer& buffer, size_t count, const float* input) override {
        if (!count || count > UINT32_MAX / sizeof(float)) throw std::runtime_error("D3D11 C5 EAW write out of range");
        if (!input) return;
        D3D11_BOX box{};
        box.right = static_cast<UINT>(count * sizeof(float));
        box.bottom = box.back = 1;
        context->UpdateSubresource(static_cast<Buffer&>(buffer.underlying()).data.Get(), 0, &box, input, 0, 0);
        checked(d3d11DeviceStatus(*device.Get()));
    }

    void read(FilterBuffer& buffer, size_t count, float* output) override {
        if (!count || count > UINT32_MAX / sizeof(float)) throw std::runtime_error("D3D11 C5 EAW read out of range");
        const size_t bytes = count * sizeof(float);
        if (!staging || stagingBytes < bytes) {
            staging.Reset();
            stagingBytes = 0;
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = static_cast<UINT>(bytes);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &staging));
            stagingBytes = bytes;
        }
        D3D11_BOX box{};
        box.right = static_cast<UINT>(bytes);
        box.bottom = box.back = 1;
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0,
            static_cast<Buffer&>(buffer.underlying()).data.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        checked(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        std::memcpy(output, mapped.pData, bytes);
        context->Unmap(staging.Get(), 0);
        checked(d3d11DeviceStatus(*device.Get()));
    }

    void dispatchNormalizeOpponent(
        FilterBuffer& srcRgb, FilterBuffer& coarse,
        int srcWidth, int regionX, int regionY, int regionW, int regionH,
        const EawGpuModel& model, const float opp3[3]) override
    {
        auto p = makeBaseParams(model, opp3);
        p.srcWidth = uint32_t(srcWidth);
        p.outWidth = uint32_t(regionW);
        p.outHeight = uint32_t(regionH);
        p.regionX = uint32_t(regionX);
        p.regionY = uint32_t(regionY);
        runShaderThreads(D3D11EawNormalizeOpponent, p, size_t(regionW) * size_t(regionH),
                         &srcRgb, nullptr, &coarse, nullptr);
    }

    void dispatchFilterScale(
        FilterBuffer& coarse, FilterBuffer& next,
        FilterBuffer* detail, FilterBuffer* filtered,
        int inW, int inH, int outW, int outH,
        int offsetX, int offsetY, int step, const float invVar[3],
        int restoredOffsetX, int restoredOffsetY, int restoredW, int restoredH,
        const float thresholds[3], uint32_t flags) override
    {
        EawShaderParams p{};
        p.inWidth = uint32_t(inW);
        p.inHeight = uint32_t(inH);
        p.outWidth = uint32_t(outW);
        p.outHeight = uint32_t(outH);
        p.offsetX = offsetX;
        p.offsetY = offsetY;
        p.step = uint32_t(step);
        p.restoredOffsetX = restoredOffsetX;
        p.restoredOffsetY = restoredOffsetY;
        p.restoredWidth = uint32_t(restoredW);
        p.restoredHeight = uint32_t(restoredH);
        p.flags = flags;
        for (int c = 0; c < 3; ++c) {
            p.invVar[c] = invVar[c];
            p.thresholds[c] = thresholds[c];
        }
        FilterBuffer* out1 = (flags & 1u) ? detail : filtered;
        runShaderThreads(D3D11EawFilterScale, p, size_t(outW) * size_t(outH),
                         &coarse, nullptr, &next, out1);
    }

    void dispatchEnergyReduce(
        FilterBuffer& detail, FilterBuffer& partial, FilterBuffer& tileEnergyOut,
        int detailW, int detailH, int centerOffsetX, int centerOffsetY, int centerW, int centerH,
        size_t outFloatOffset) override
    {
        (void)detailH;
        const uint32_t count = uint32_t(centerW) * uint32_t(centerH);
        const uint32_t numWg = (count + 127u) / 128u;
        EawShaderParams p1{};
        p1.inWidth = uint32_t(detailW);
        p1.outWidth = uint32_t(centerW);
        p1.offsetX = centerOffsetX;
        p1.offsetY = centerOffsetY;
        p1.count = count;
        runShaderGroups(D3D11EawEnergyReduce1, p1, numWg, &detail, &partial);

        EawShaderParams p2{};
        p2.count = numWg;
        p2.extra = static_cast<uint32_t>(outFloatOffset);
        runShaderGroups(D3D11EawEnergyReduce2, p2, 1u, &partial, &tileEnergyOut);
    }

    void dispatchExtractPatch(
        FilterBuffer& detail, FilterBuffer& patchOut,
        int detailW, int srcOffsetX, int srcOffsetY,
        int dstOffsetX, int dstOffsetY, int copyW, int copyH,
        size_t patchBaseFloats) override
    {
        EawShaderParams p{};
        p.inWidth = uint32_t(detailW);
        p.outWidth = uint32_t(copyW);
        p.outHeight = uint32_t(copyH);
        p.offsetX = srcOffsetX;
        p.offsetY = srcOffsetY;
        p.outBaseX = uint32_t(dstOffsetX);
        p.outBaseY = uint32_t(dstOffsetY);
        p.extra = static_cast<uint32_t>(patchBaseFloats);
        runShaderGroups(D3D11EawExtractPatch, p, (uint32_t(copyW) * uint32_t(copyH) + 127u) / 128u,
                        &detail, &patchOut);
    }

    void dispatchInvOpponentAndDiff(
        FilterBuffer& filtered, FilterBuffer& srcRgb,
        FilterBuffer& normOut, FilterBuffer& diffOut,
        int srcWidth, int regionX, int regionY, int restoredW, int restoredH,
        const EawGpuModel& model, const float opp3[3]) override
    {
        auto p = makeBaseParams(model, opp3);
        p.srcWidth = uint32_t(srcWidth);
        p.regionX = uint32_t(regionX);
        p.regionY = uint32_t(regionY);
        p.restoredWidth = uint32_t(restoredW);
        p.restoredHeight = uint32_t(restoredH);
        runShaderThreads(D3D11EawInvOpponentAndDiff, p, size_t(restoredW) * size_t(restoredH),
                         &filtered, &srcRgb, &normOut, &diffOut);
    }

    void dispatchGaussianBlurH(
        FilterBuffer& diffIn, FilterBuffer& tmpOut,
        int width, int height) override
    {
        EawShaderParams p{};
        p.inWidth = uint32_t(width);
        p.inHeight = uint32_t(height);
        runShaderThreads(D3D11EawGaussianBlurH, p, size_t(width) * size_t(height),
                         &diffIn, nullptr, &tmpOut, nullptr);
    }

    void dispatchGaussianBlurV(
        FilterBuffer& tmpIn, FilterBuffer& varOut,
        int width, int height) override
    {
        EawShaderParams p{};
        p.inWidth = uint32_t(width);
        p.inHeight = uint32_t(height);
        runShaderThreads(D3D11EawGaussianBlurV, p, size_t(width) * size_t(height),
                         &tmpIn, nullptr, &varOut, nullptr);
    }

    void dispatchRestoreCenter(
        FilterBuffer& normIn, FilterBuffer& varIn, FilterBuffer& centerOut,
        int restoredW, int centerOffsetX, int centerOffsetY, int centerW, int centerH,
        const EawGpuModel& model, int outWidth, int outX, int outY) override
    {
        const float zeroOpp[3]{};
        auto p = makeBaseParams(model, zeroOpp);
        p.restoredWidth = uint32_t(restoredW);
        p.outWidth = uint32_t(centerW);
        p.outHeight = uint32_t(centerH);
        p.offsetX = centerOffsetX;
        p.offsetY = centerOffsetY;
        p.outStrideWidth = uint32_t(outWidth);
        p.outBaseX = uint32_t(outX);
        p.outBaseY = uint32_t(outY);
        runShaderThreads(D3D11EawRestoreCenter, p, size_t(centerW) * size_t(centerH),
                         &normIn, &varIn, &centerOut, nullptr);
    }
};
}
std::unique_ptr<FilterDevice> createD3D11FilterDevice(void* nativeDevice, void* nativeContext) {
    auto device = std::make_unique<Device>();
    device->initialize(nativeDevice, nativeContext);
    return device;
}
std::unique_ptr<EawDevice> createD3D11EawDevice(void* nativeDevice, void* nativeContext) {
    auto device = std::make_unique<D3D11EawDevice>();
    device->initialize(nativeDevice, nativeContext);
    return device;
}
}
