#include "gpu/d3d11_photo.h"
#include "gpu/d3d11_photo_shader.h"
#include "gpu/photo_color_science_shader.h"
#include "core/photo_atmosphere.h"
#include "core/photo_defringe.h"
#include "core/photo_lut.h"
#include "core/photo_sharpen_v2.h"
#include "core/chroma_denoise.h"
#include "core/processing_cancellation.h"
#include "gpu/compute_denoise.h"
#include "gpu/compute_denoise_shader.h"
#include "gpu/denoise.h"
#include "gpu/d3d11_recovery.h"
#include "gpu/d3d11_shader_cache.h"
#include "gpu/photo_bands.h"
#include "gpu/photo_film_optics_shader.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <iostream>
#include <new>
#include <stdexcept>
#include <cstddef>
#include <vector>
#if defined(RAWLAB_D3D11_TESTING)
#include "d3d11_test_hooks.h"
#endif

namespace sony2fuji {
namespace {
using Microsoft::WRL::ComPtr;
void checked(HRESULT result) {
    if (FAILED(result)) throw D3D11Failure(result);
}
struct alignas(16) Parameters {
    uint32_t dimensions[4], control[4];
    float toSrgb[3][4], toFilm[3][4];
    float exposureStrength[4], tone[4], detail[4], domainLow[4], domainHigh[4];
    uint32_t logTransfer[4];
    float hslHue[2][4], hslSaturation[2][4], hslLightness[2][4];
    float toneControls[4];
    float colorGrading[3][4];
    float curveRanges[128][4], curveTangents[128][4];
    uint32_t curveCounts[4];
    uint32_t curveFlags[4];
    float parametricAmps[4];
    float parametricSplits[4];
    float colorGradingGlobal[4];
    float colorGradingMix[4];
    uint32_t band[4]; // source row, destination row, output rows, reserved
    uint32_t basicV3[4];
    float basicTone[4];
};
static_assert(sizeof(Parameters) == 4624);
static_assert(offsetof(Parameters, hslHue) == 224);
static_assert(offsetof(Parameters, colorGrading) == 336);
static_assert(offsetof(Parameters, curveRanges) == 384);
static_assert(offsetof(Parameters, curveTangents) == 2432);
static_assert(offsetof(Parameters, curveCounts) == 4480);
static_assert(offsetof(Parameters, curveFlags) == 4496);
static_assert(offsetof(Parameters, parametricAmps) == 4512);
static_assert(offsetof(Parameters, parametricSplits) == 4528);
static_assert(offsetof(Parameters, colorGradingGlobal) == 4544);
static_assert(offsetof(Parameters, colorGradingMix) == 4560);
static_assert(offsetof(Parameters, band) == 4576);
static_assert(offsetof(Parameters, basicV3) == 4592);
static_assert(offsetof(Parameters, basicTone) == 4608);
static_assert(sizeof(RGB) == 12);
struct Buffer {
    ComPtr<ID3D11Buffer> data;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    size_t bytes = 0;
    size_t stride = 0;
};
}
struct D3D11PhotoRenderer::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> shader, spatialShader, filterRgbShader, filterProxyShader;
    ComPtr<ID3D11Buffer> constants, dcpConstants, colorScienceConstants, spatialConstants, filterConstants, staging;
    Buffer source, tileSource, processing[2], resized, film, basicField;
    Buffer dcpData, dcpInvalid, spAux1, spAux2, spField;
    Buffer filterDummy, filterProxyA, filterProxyTmp, filterProxyCore, filterProxyTail, filterGlowCombined;
    uint64_t revision = 0;
    int sourceWidth = 0, sourceHeight = 0;
    size_t stagingBytes = 0;
    size_t residentBudget = kPhotoTileBytes;
    uint64_t sourceUploads = 0, readbacks = 0;
    bool lastResident = false;
    std::shared_ptr<LUT3D> cachedLut;
    std::shared_ptr<const DcpLook> cachedDcp;
    std::weak_ptr<const BasicToneV3Field> cachedBasicField;
    DcpGpuUniforms currentDcpUniforms{};

    void initialize() {
#if defined(RAWLAB_D3D11_TESTING)
        d3d11_test::createDevice(device, context, false);
        residentBudget = kPhotoTileBytes;
#else
        ComPtr<IDXGIFactory1> factory;
        checked(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())));
        std::vector<ComPtr<IDXGIAdapter1>> adapters;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (adapter && SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                adapters.push_back(adapter);
        }
        std::stable_sort(adapters.begin(), adapters.end(), [](const auto& a, const auto& b) {
            DXGI_ADAPTER_DESC1 x{}, y{}; a->GetDesc1(&x); b->GetDesc1(&y);
            return x.DedicatedVideoMemory > y.DedicatedVideoMemory;
        });
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        for (const auto& adapter : adapters) {
            // Hardware adapters only. WARP is never reported as GPU acceleration.
            if (SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context))) {
                DXGI_ADAPTER_DESC1 chosenDesc{};
                if (SUCCEEDED(adapter->GetDesc1(&chosenDesc))) {
                    const size_t vram = chosenDesc.DedicatedVideoMemory > 0
                        ? static_cast<size_t>(chosenDesc.DedicatedVideoMemory)
                        : static_cast<size_t>(chosenDesc.SharedSystemMemory);
                    residentBudget = std::clamp<size_t>(vram / 16u, kPhotoTileBytes, size_t(128) * 1024 * 1024);
                }
                break;
            }
        }
        if (!device) throw GpuUnavailableError("No Direct3D 11 hardware adapter");
#endif
        const auto bytecode = compileD3D11Shader(
            "RawLab photo shader", kD3DPhotoShader, "main", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
        checked(device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, &shader));
        const auto spatialBytecode = compileD3D11Shader(
            "RawLab spatial shader", kD3DSpatialShader, "main", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
        checked(device->CreateComputeShader(spatialBytecode.data(), spatialBytecode.size(), nullptr, &spatialShader));
        auto createCb = [&](UINT size, ComPtr<ID3D11Buffer>& outCb) {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = size; desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            checked(device->CreateBuffer(&desc, nullptr, &outCb));
        };
        createCb(sizeof(Parameters), constants);
        createCb(sizeof(DcpGpuUniforms), dcpConstants);
        createCb(sizeof(ColorScienceGpuParams), colorScienceConstants);
        createCb(sizeof(SpatialGpuParams), spatialConstants);
    }
    void allocateTyped(Buffer& buffer, size_t count, size_t stride, bool writable) {
        if (!count || count > std::numeric_limits<UINT>::max() / stride) throw GpuCapabilityLimitError("GPU buffer too large");
        const auto bytes = count * stride;
        if (buffer.bytes >= bytes && buffer.stride == stride) return;
        buffer = {};
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(bytes); desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_UNORDERED_ACCESS : 0);
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.StructureByteStride = static_cast<UINT>(stride);
        checked(device->CreateBuffer(&desc, nullptr, &buffer.data));
#if defined(RAWLAB_D3D11_TESTING)
        d3d11_test::largestPhotoBuffer = std::max(d3d11_test::largestPhotoBuffer, bytes);
#endif
        checked(device->CreateShaderResourceView(buffer.data.Get(), nullptr, &buffer.srv));
        if (writable) checked(device->CreateUnorderedAccessView(buffer.data.Get(), nullptr, &buffer.uav));
        buffer.bytes = bytes;
        buffer.stride = stride;
    }
    void allocate(Buffer& buffer, size_t count, bool writable) {
        allocateTyped(buffer, count, sizeof(RGB), writable);
    }
    void writeBytes(Buffer& buffer, const void* data, size_t bytes) {
        D3D11_BOX box{};
        box.right = static_cast<UINT>(bytes);
        box.bottom = box.back = 1;
        context->UpdateSubresource(buffer.data.Get(), 0, &box, data, 0, 0);
    }
    void write(Buffer& buffer, const RGB* pixels, size_t count) {
        writeBytes(buffer, pixels, count * sizeof(RGB));
    }
    void setBasicToneField(const RenderParams& params) {
        if (params.basicV3 && params.basicTone.active() && params.basicToneField && !params.basicToneField->empty()) {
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
            allocateTyped(basicField, n, sizeof(float) * 2, false);
            writeBytes(basicField, packed.data(), packed.size() * sizeof(float));
            cachedBasicField = params.basicToneField;
        } else if (basicField.bytes == 0) {
            const float dummy[2]{0.0f, 0.0f};
            allocateTyped(basicField, 1, sizeof(float) * 2, false);
            writeBytes(basicField, dummy, sizeof(dummy));
        }
    }
    void setLut(const std::shared_ptr<LUT3D>& lut) {
        if (!lut || (cachedLut == lut && film.bytes > 0)) return;
        const auto n = lut->getSize();
        std::vector<RGB> values;
        values.reserve(static_cast<size_t>(n)*n*n);
        for (int b=0;b<n;++b) for (int g=0;g<n;++g) for (int r=0;r<n;++r) values.push_back(lut->getValue(r,g,b));
        // 分配失败时设备仍可复用，但旧 LUT 缓冲可能已释放，缓存标识也必须失效。
        cachedLut.reset();
        allocate(film,values.size(),false);
        write(film, values.data(), values.size());
        cachedLut = lut;
    }
    void setDcp(const std::shared_ptr<const DcpLook>& dcp) {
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
    void clearDcpInvalid() {
        const uint32_t zero = 0u;
        allocateTyped(dcpInvalid, 1, sizeof(uint32_t), true);
        writeBytes(dcpInvalid, &zero, sizeof(zero));
    }
    bool hasDcpInvalid() {
        checkProcessingCancellation();
        const size_t bytes = sizeof(uint32_t);
        if (stagingBytes < bytes) {
            staging.Reset(); stagingBytes = 0;
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = static_cast<UINT>(bytes);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            checked(device->CreateBuffer(&desc, nullptr, &staging));
            stagingBytes = bytes;
        }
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
    void dispatch(Buffer& input, Buffer& output, Parameters params, uint32_t stage,
        uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
        uint32_t sourceRow = 0, uint32_t outputRow = 0, uint32_t rows = 0, uint32_t evalPhase = 0) {
        // 阶段边界即安全边界（对齐 gles_photo）：每次 GPU 提交前轮询一次，取消时上一阶段的
        // 结果仍在临时缓冲，output 直到末尾 read 才发布，重抛不会留下半成品。
        checkProcessingCancellation();
        if (!rows) rows = dh;
        allocate(output,static_cast<size_t>(dw)*rows,true);
        params.dimensions[0]=sw; params.dimensions[1]=sh; params.dimensions[2]=dw; params.dimensions[3]=dh;
        params.control[0]=stage;
        params.band[0]=sourceRow;params.band[1]=outputRow;params.band[2]=rows;params.band[3]=evalPhase;
        context->UpdateSubresource(constants.Get(),0,nullptr,&params,0,0);
        context->UpdateSubresource(dcpConstants.Get(),0,nullptr,&currentDcpUniforms,0,0);
        context->CSSetShader(shader.Get(),nullptr,0);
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
        context->Dispatch((dw+15)/16,(rows+15)/16,1);
        // Unbind before ping-pong: the next pass may read the previous UAV.
        ID3D11ShaderResourceView* emptyViews[4]{}; ID3D11UnorderedAccessView* emptyUavs[2]{};
        context->CSSetShaderResources(0, 4, emptyViews); context->CSSetUnorderedAccessViews(0, 2, emptyUavs, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    template<class Fn>
    void withMappedRead(Buffer& buffer, size_t bytes, Fn&& fn) {
        checkProcessingCancellation();
        if (stagingBytes < bytes) {
            staging.Reset(); stagingBytes = 0;
            D3D11_BUFFER_DESC desc{}; desc.ByteWidth = static_cast<UINT>(bytes);
            desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            checked(device->CreateBuffer(&desc, nullptr, &staging)); stagingBytes = bytes;
        }
        D3D11_BOX box{}; box.right = static_cast<UINT>(bytes); box.bottom = box.back = 1;
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, buffer.data.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        checked(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        struct Unmapper {
            ID3D11DeviceContext* ctx;
            ID3D11Buffer* buf;
            ~Unmapper() { ctx->Unmap(buf, 0); }
        } unmap{context.Get(), staging.Get()};
        fn(mapped.pData);
    }
    void read(Buffer& buffer, RGB* output, size_t count) {
        // 读回同样是阶段边界：取消时不启动这次 CPU 拷贝，output 保持未发布。
        const auto bytes = count * sizeof(RGB);
        withMappedRead(buffer, bytes, [&](const void* ptr) {
            std::memcpy(output, ptr, bytes);
        });
        ++readbacks;
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void read(Buffer& buffer, ImageData& output) {
        read(buffer, output.pixels.data(), output.pixels.size());
    }
    void bands(const ImageData& input, uint32_t width, uint32_t height, Parameters params,
               uint32_t stage, ImageData& output, uint32_t evalPhase = 0) {
        const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(width) * (65535 * 16));
        const PhotoBands plan(input.width, input.height, width, height, kPhotoTileBytes, dispatchLimit);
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
            write(tileSource, input.pixels.data() + size_t(band.first) * input.width, count);
            dispatch(tileSource, processing[0], params, stage, input.width, input.height, width, height,
                band.first, row, band.rows, evalPhase);
            read(processing[0], output.pixels.data() + size_t(row) * width, size_t(band.rows) * width);
            row += band.rows;
        }
    }
    void uploadSpField(const std::vector<float>* data) {
        if (data && !data->empty()) {
            allocateTyped(spField, data->size(), sizeof(float), false);
            writeBytes(spField, data->data(), data->size() * sizeof(float));
        } else if (spField.bytes == 0) {
            const float dummy[1]{0.0f};
            allocateTyped(spField, 1, sizeof(float), false);
            writeBytes(spField, dummy, sizeof(dummy));
        }
    }
    void dispatchSpatial(const SpatialGpuParams& sp, Buffer& srcBuf, Buffer& dstBuf, Buffer& auxBuf) {
        checkProcessingCancellation();
        allocate(dstBuf, static_cast<size_t>(sp.width) * sp.rows, true);
        context->UpdateSubresource(spatialConstants.Get(), 0, nullptr, &sp, 0, 0);
        context->CSSetShader(spatialShader.Get(), nullptr, 0);
        auto cb = spatialConstants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* views[3] = {srcBuf.srv.Get(), auxBuf.srv.Get(), spField.srv.Get()};
        context->CSSetShaderResources(0, 3, views);
        auto uav = dstBuf.uav.Get();
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context->Dispatch((sp.width + 15u) / 16u, (sp.rows + 15u) / 16u, 1u);
        ID3D11ShaderResourceView* emptyViews[3]{};
        ID3D11UnorderedAccessView* emptyUav = nullptr;
        context->CSSetShaderResources(0, 3, emptyViews);
        context->CSSetUnorderedAccessViews(0, 1, &emptyUav, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void spatialBands(const ImageData& input, ImageData& output, SpatialGpuParams spTemplate, uint32_t halo,
                      const std::vector<float>* fieldData) {
        uploadSpField(fieldData);
        if (spAux1.bytes == 0) allocate(spAux1, 1, true);
        const uint32_t w = static_cast<uint32_t>(input.width);
        const uint32_t h = static_cast<uint32_t>(input.height);
        const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(w) * (65535 * 16));
        const PhotoBands plan(w, h, w, h, kPhotoTileBytes, dispatchLimit);
        size_t sourceCap = 0, outputCap = 0;
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, halo);
            sourceCap = std::max(sourceCap, size_t(band.last - band.first + 1) * w);
            outputCap = std::max(outputCap, size_t(band.rows) * w);
            row += band.rows;
        }
        allocate(tileSource, sourceCap, false);
        allocate(processing[0], outputCap, true);
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, halo);
            const uint32_t bandRows = band.last - band.first + 1u;
            write(tileSource, input.pixels.data() + size_t(band.first) * w, size_t(bandRows) * w);
            auto sp = spTemplate;
            sp.width = w; sp.height = h;
            sp.rowOffset = row; sp.rows = band.rows;
            sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
            sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
            dispatchSpatial(sp, tileSource, processing[0], spAux1);
            read(processing[0], output.pixels.data() + size_t(row) * w, size_t(band.rows) * w);
            row += band.rows;
        }
    }
    void spatialTextureBands(const ImageData& input, ImageData& output, float sigma, float strength) {
        uploadSpField(nullptr);
        const uint32_t w = static_cast<uint32_t>(input.width);
        const uint32_t h = static_cast<uint32_t>(input.height);
        SpatialGpuParams spBase{};
        spBase.strength = strength;
        fillSpatialGaussianWeights(sigma, 12, spBase);
        const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(w) * (65535 * 16));
        const PhotoBands plan(w, h, w, h, kPhotoTileBytes, dispatchLimit);
        size_t sourceCap = 0, outputCap = 0;
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, spBase.radius);
            sourceCap = std::max(sourceCap, size_t(band.last - band.first + 1) * w);
            outputCap = std::max(outputCap, size_t(band.rows) * w);
            row += band.rows;
        }
        allocate(tileSource, sourceCap, false);
        allocate(spAux1, sourceCap, true);
        allocate(processing[0], outputCap, true);
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, spBase.radius);
            const uint32_t bandRows = band.last - band.first + 1u;
            write(tileSource, input.pixels.data() + size_t(band.first) * w, size_t(bandRows) * w);
            auto spH = spBase;
            spH.width = w; spH.height = h;
            spH.rowOffset = band.first; spH.rows = bandRows;
            spH.srcRowOffset = band.first; spH.auxRowOffset = band.first;
            spH.bandDims[0] = bandRows; spH.bandDims[1] = bandRows;
            spH.stage = static_cast<uint32_t>(SpatialKernel::TextureBlurH);
            dispatchSpatial(spH, tileSource, spAux1, tileSource);
            auto spV = spH;
            spV.rowOffset = row; spV.rows = band.rows;
            spV.stage = static_cast<uint32_t>(SpatialKernel::TextureApplyV);
            dispatchSpatial(spV, tileSource, processing[0], spAux1);
            read(processing[0], output.pixels.data() + size_t(row) * w, size_t(band.rows) * w);
            row += band.rows;
        }
    }
    void spatialSharpenV2Bands(const ImageData& input, ImageData& output, float amount,
                               const SharpenV2Options& opts) {
        uploadSpField(nullptr);
        const uint32_t w = static_cast<uint32_t>(input.width);
        const uint32_t h = static_cast<uint32_t>(input.height);
        const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
        SpatialGpuParams spSharp{};
        fillSpatialSharpenV2Params(amount, opts, spSharp);
        fillSpatialGaussianWeights(radius, 9, spSharp);
        const uint32_t rMask = opts.masking > 0.0f
            ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * radius)), 1, 5))
            : 0u;
        const uint32_t halo = rMask + std::max(spSharp.radius, 1u) + 1u;
        const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(w) * (65535 * 16));
        const PhotoBands plan(w, h, w, h, kPhotoTileBytes, dispatchLimit);
        size_t sourceCap = 0, outputCap = 0;
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, halo);
            sourceCap = std::max(sourceCap, size_t(band.last - band.first + 1) * w);
            outputCap = std::max(outputCap, size_t(band.rows) * w);
            row += band.rows;
        }
        allocate(tileSource, sourceCap, false);
        allocate(spAux1, sourceCap, true);
        allocate(spAux2, sourceCap, true);
        allocate(processing[0], outputCap, true);
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, halo);
            const uint32_t bandRows = band.last - band.first + 1u;
            write(tileSource, input.pixels.data() + size_t(band.first) * w, size_t(bandRows) * w);
            auto sp = spSharp;
            sp.width = w; sp.height = h;
            sp.rowOffset = band.first; sp.rows = bandRows;
            sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
            sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
            sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepH);
            dispatchSpatial(sp, tileSource, spAux1, tileSource);
            sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepV);
            dispatchSpatial(sp, spAux1, spAux2, spAux1);
            Buffer* auxPtr = &spAux2;
            auto spApply = sp;
            if (rMask > 0u) {
                auto spMask = sp;
                fillSpatialGaussianWeights(0.5f * radius, 5, spMask);
                spMask.stage = static_cast<uint32_t>(SpatialKernel::SharpenMaskH);
                dispatchSpatial(spMask, spAux2, spAux1, spAux2);
                auxPtr = &spAux1;
                spApply = spMask;
            }
            spApply.rowOffset = row; spApply.rows = band.rows;
            spApply.stage = static_cast<uint32_t>(SpatialKernel::SharpenApply);
            dispatchSpatial(spApply, tileSource, processing[0], *auxPtr);
            read(processing[0], output.pixels.data() + size_t(row) * w, size_t(band.rows) * w);
            row += band.rows;
        }
    }
    void ensureFilterShaders() {
        if (filterRgbShader && filterProxyShader) return;
        const std::string tail = std::string(kFilmOpticsSharedShaderBody) + filterShaderBody() +
            "\n[numthreads(128,1,1)] void main(uint3 id : SV_DispatchThreadID) { filterPixel(baseIndex + id.x); }\n";
        if (!filterRgbShader) {
            const auto rgbBytecode = compileD3D11Shader(
                "RawLab photo rgb filters", std::string(d3d11FilterRgbShaderPrefix()) + tail, "main", "cs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
            checked(device->CreateComputeShader(rgbBytecode.data(), rgbBytecode.size(), nullptr, &filterRgbShader));
        }
        if (!filterProxyShader) {
            const auto proxyBytecode = compileD3D11Shader(
                "RawLab photo proxy filters", std::string(d3d11FilterProxyShaderPrefix()) + tail, "main", "cs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
            checked(device->CreateComputeShader(proxyBytecode.data(), proxyBytecode.size(), nullptr, &filterProxyShader));
        }
        if (!filterConstants) {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = sizeof(FilterParams);
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            checked(device->CreateBuffer(&desc, nullptr, &filterConstants));
        }
        if (filterDummy.bytes == 0) {
            const float dummy = 0.0f;
            allocateTyped(filterDummy, 1, sizeof(float), false);
            writeBytes(filterDummy, &dummy, sizeof(dummy));
        }
    }
    void dispatchFilterRgb(FilterParams fp, Buffer& srcRgb, Buffer* srcFloatB, Buffer& dstRgb) {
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
    void dispatchFilterProxy(FilterParams fp, Buffer& srcRgb, Buffer* srcA, Buffer* srcB, Buffer& dstA) {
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
    void runSpatialResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
                            SpatialGpuParams sp, const std::vector<float>* fieldData) {
        uploadSpField(fieldData);
        if (spAux1.bytes == 0) allocate(spAux1, 1, true);
        sp.width = w; sp.height = h;
        sp.rowOffset = 0u; sp.rows = h;
        sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
        sp.bandDims[0] = h; sp.bandDims[1] = h;
        dispatchSpatial(sp, srcBuf, dstBuf, spAux1);
    }
    void runTextureResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, float sigma, float strength) {
        uploadSpField(nullptr);
        const size_t count = static_cast<size_t>(w) * h;
        allocate(spAux1, count, true);
        SpatialGpuParams sp{};
        sp.width = w; sp.height = h;
        sp.rowOffset = 0u; sp.rows = h;
        sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
        sp.bandDims[0] = h; sp.bandDims[1] = h;
        sp.strength = strength;
        fillSpatialGaussianWeights(sigma, 12, sp);
        sp.stage = static_cast<uint32_t>(SpatialKernel::TextureBlurH);
        dispatchSpatial(sp, srcBuf, spAux1, srcBuf);
        sp.stage = static_cast<uint32_t>(SpatialKernel::TextureApplyV);
        dispatchSpatial(sp, srcBuf, dstBuf, spAux1);
    }
    void runSharpenV2Resident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
                              float amount, const SharpenV2Options& opts) {
        uploadSpField(nullptr);
        const size_t count = static_cast<size_t>(w) * h;
        allocate(spAux1, count, true);
        allocate(spAux2, count, true);
        const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
        SpatialGpuParams sp{};
        sp.width = w; sp.height = h;
        sp.rowOffset = 0u; sp.rows = h;
        sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
        sp.bandDims[0] = h; sp.bandDims[1] = h;
        fillSpatialSharpenV2Params(amount, opts, sp);
        fillSpatialGaussianWeights(radius, 9, sp);
        const uint32_t rMask = opts.masking > 0.0f
            ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * radius)), 1, 5))
            : 0u;
        sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepH);
        dispatchSpatial(sp, srcBuf, spAux1, srcBuf);
        sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepV);
        dispatchSpatial(sp, spAux1, spAux2, spAux1);
        Buffer* auxPtr = &spAux2;
        auto spApply = sp;
        if (rMask > 0u) {
            auto spMask = sp;
            fillSpatialGaussianWeights(0.5f * radius, 5, spMask);
            spMask.stage = static_cast<uint32_t>(SpatialKernel::SharpenMaskH);
            dispatchSpatial(spMask, spAux2, spAux1, spAux2);
            auxPtr = &spAux1;
            spApply = spMask;
        }
        spApply.stage = static_cast<uint32_t>(SpatialKernel::SharpenApply);
        dispatchSpatial(spApply, srcBuf, dstBuf, *auxPtr);
    }
    void runDetailResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, uint32_t direction, float amount) {
        allocate(dstBuf, static_cast<size_t>(w) * h, true);
        FilterParams fp{};
        fp.width = w; fp.height = h;
        fp.stage = static_cast<uint32_t>(FilterStage::Detail);
        fp.direction = direction;
        fp.strength = direction == 0u ? std::clamp(amount, 0.f, 1.f) : std::clamp(amount, 0.f, 2.f);
        fp.sourceRow = 0u; fp.outputRow = 0u;
        fp.count = w * h;
        dispatchFilterRgb(fp, srcBuf, nullptr, dstBuf);
    }
    void runPhotoEffectsResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
                                 const PhotoEffectsOptions& settings, const SubRectMap& roiMap = {}) {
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
        fp.sourceRow = 0u; fp.outputRow = 0u;
        fp.count = w * h;
        dispatchFilterRgb(fp, srcBuf, nullptr, dstBuf);
    }
    bool runFilmOpticsResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
                               const FilmOpticsOptions& options,
                               const FilmOpticsField* precomputedField = nullptr,
                               const SubRectMap& roiMap = {}) {
        const bool usePrecomputed = precomputedField && !precomputedField->empty();
        const bool hasHal = options.halationAmount > 0.0f &&
            (!usePrecomputed || (precomputedField->halWidth > 0 && precomputedField->halHeight > 0 &&
                                 !precomputedField->halGlow.empty()));
        const bool hasBloom = options.bloomAmount > 0.0f &&
            (!usePrecomputed || (precomputedField->bloomWidth > 0 && precomputedField->bloomHeight > 0 &&
                                 !precomputedField->bloomGlow.empty()));
        if (!hasHal && !hasBloom) return false;

        auto buildProxy = [&](bool isBloom, float thresh, float radiusParam,
                              uint32_t& outW, uint32_t& outH, size_t& outFloats) {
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
        };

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
            buildProxy(false, filmOpticsThresholdNorm(options.halationThreshold), options.halationRadius,
                       halW, halH, halFloats);
            allocateTyped(filterGlowCombined, halFloats + expectedBloomFloats, sizeof(float), false);
            D3D11_BOX halBox{};
            halBox.right = static_cast<UINT>(halFloats * sizeof(float));
            halBox.bottom = halBox.back = 1;
            context->CopySubresourceRegion(
                filterGlowCombined.data.Get(), 0, 0, 0, 0, filterProxyTail.data.Get(), 0, &halBox);
            buildProxy(true, filmOpticsThresholdNorm(options.bloomThreshold), options.bloomRadius,
                       bloomW, bloomH, bloomFloats);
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
            buildProxy(false, filmOpticsThresholdNorm(options.halationThreshold), options.halationRadius,
                       halW, halH, halFloats);
        } else {
            buildProxy(true, filmOpticsThresholdNorm(options.bloomThreshold), options.bloomRadius,
                       bloomW, bloomH, bloomFloats);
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
        comp.sourceRow = 0u; comp.outputRow = 0u;
        comp.count = w * h;
        comp.stage = static_cast<uint32_t>(FilterStage::FilmOpticsComposite);
        dispatchFilterRgb(comp, srcBuf, glowBuf, dstBuf);
        return true;
    }
    void releaseSourceCache() noexcept {
        revision = 0;
        sourceWidth = 0;
        sourceHeight = 0;
        source = {};
    }
    void releaseWorkspace() noexcept {
        tileSource = {};
        processing[0] = {};
        processing[1] = {};
        resized = {};
        basicField = {};
        cachedBasicField.reset();
        dcpData = {};
        cachedDcp.reset();
        currentDcpUniforms = {};
        dcpInvalid = {};
        spAux1 = {};
        spAux2 = {};
        spField = {};
        filterProxyA = {};
        filterProxyTmp = {};
        filterProxyCore = {};
        filterProxyTail = {};
        filterGlowCombined = {};
        staging.Reset();
        stagingBytes = 0;
    }
};
D3D11PhotoRenderer::D3D11PhotoRenderer() = default;
D3D11PhotoRenderer::~D3D11PhotoRenderer() = default;
GpuRenderOutcome D3D11PhotoRenderer::renderWithOutcome(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    try {
        (void)renderImpl(input, inputSpace, params, width, height, revision, output, outcome);
    } catch (const std::bad_alloc& error) {
        outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
        OutputDebugStringA(outcome.message.c_str());
    }
    return outcome;
}
bool D3D11PhotoRenderer::render(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    return renderImpl(input, inputSpace, params, width, height, revision, output, outcome);
}

bool D3D11PhotoRenderer::disabledByEnvironment() noexcept {
    return GetEnvironmentVariableW(L"RAWLAB_DISABLE_D3D11", nullptr, 0) > 0;
}

bool D3D11PhotoRenderer::isReadyForQuery() const noexcept {
    if (disabledByEnvironment()) {
        return false;
    }
    return impl_ != nullptr || (!initUnavailable_ && retry_.ready(d3d11RetryNow()));
}

void D3D11PhotoRenderer::releaseSourceCache() noexcept {
    if (impl_) {
        impl_->releaseSourceCache();
    }
}

void D3D11PhotoRenderer::releaseWorkspace() noexcept {
    if (impl_) {
        impl_->releaseWorkspace();
    }
}

uint64_t D3D11PhotoRenderer::sourceUploadCount() const noexcept {
    return impl_ ? impl_->sourceUploads : 0u;
}

uint64_t D3D11PhotoRenderer::readbackCount() const noexcept {
    return impl_ ? impl_->readbacks : 0u;
}

bool D3D11PhotoRenderer::lastRenderResident() const noexcept {
    return impl_ ? impl_->lastResident : false;
}
bool D3D11PhotoRenderer::renderImpl(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output,
    GpuRenderOutcome& outcome) {
    outcome = {};
    if (params.lut && params.lut->requiresCPU()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, "LUT requires CPU evaluation"};
        return false;
    }
    const bool useDcp = params.dcp && params.lutStrength > 0.0f;
    const bool useLut = params.lut && params.lutStrength > 0.0f;
    if (useDcp && useLut) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Cannot combine DCP look and 3D LUT in Direct3D 11 pass"};
        return false;
    }
    const bool defringeActive = params.defringe.active();
    const bool dehazeActive = params.atmosphere.dehaze != 0.0f;
    const bool clarityActive = params.atmosphere.clarity != 0.0f;
    const bool textureActive = params.atmosphere.texture != 0.0f;
    const bool sharpenV2Active = params.sharpening > 0.0f && params.sharpenV2.luminanceV2;
    const bool nativeFilters = defringeActive || params.atmosphere.active() || sharpenV2Active ||
        params.effects.active() || params.filmOptics.active() || params.chromaDenoise != 0 ||
        params.noiseReduction > 0 || params.sharpening > 0 || params.preserveSourceResolution ||
        params.roiMap.active();
    if (input.width <= 0 || input.height <= 0 || width == 0 || height == 0 || width > 65535 || height > 65535 ||
        (nativeFilters && (input.width > 65535 || input.height > 65535)) ||
        input.pixels.size() != static_cast<size_t>(input.width) * input.height || !params.validForGpu()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Image dimensions or parameters exceed Direct3D 11 limits"};
        return false;
    }
    // Diagnostic switch also exercises Auto fallback and Force failure in regression tests.
    if (GetEnvironmentVariableW(L"RAWLAB_DISABLE_D3D11", nullptr, 0) > 0) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled,
            "Direct3D 11 disabled by RAWLAB_DISABLE_D3D11"};
        OutputDebugStringA(outcome.message.c_str());
        return false;
    }
    if (!impl_ && !retry_.ready(d3d11RetryNow())) {
        if (initUnavailable_) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::Cooldown,
                lastInitError_.empty() ? "Direct3D 11 hardware adapter unavailable (retry cooldown)" : lastInitError_};
        } else {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::Cooldown,
                lastInitError_.empty() ? "Direct3D 11 device recovery cooldown" : lastInitError_};
        }
        OutputDebugStringA(outcome.message.c_str());
        return false;
    }
    bool initializing = !impl_;
    try {
        if (!impl_) { impl_=std::make_unique<Impl>();impl_->initialize(); }
        initializing = false;
        auto& c=*impl_;
        Parameters p{};
        const auto toSrgb = params.hasCustomToSrgb
            ? params.customToSrgb
            : ColorConverter::getConversionMatrix(inputSpace,ColorSpace::sRGB);
        const auto toFilm=photoLUTInputMatrix(params.lut ? params.lut->inputTransfer() : LUTTransfer::FLog2);
        for (int row=0;row<3;++row) for (int col=0;col<3;++col) {
            p.toSrgb[row][col]=toSrgb[row][col];p.toFilm[row][col]=toFilm[row][col];
        }
        const float exposure=std::exp2(params.exposureEV)*params.brightness;
        p.exposureStrength[0]=params.relativeWB.r*exposure;
        p.exposureStrength[1]=params.relativeWB.g*exposure;
        p.exposureStrength[2]=params.relativeWB.b*exposure;
        p.exposureStrength[3]=std::clamp(params.lutStrength,0.f,2.f);
        p.tone[0]=std::clamp(params.contrast,0.f,2.f);p.tone[1]=std::clamp(params.saturation,0.f,2.f);
        p.tone[2]=std::clamp(params.highlights,-1.f,1.f);p.tone[3]=std::clamp(params.shadows,-1.f,1.f);
        p.detail[0]=params.toneCurve;p.detail[1]=params.noiseReduction;p.detail[2]=params.sharpening;
        const auto custom = toneCurveGpuParameters(params.customCurve);
        p.detail[3] = static_cast<float>(custom.count);
        p.curveCounts[0] = custom.count;
        if (custom.count) {
            std::memcpy(&p.curveRanges[0], custom.ranges, sizeof(custom.ranges));
            std::memcpy(&p.curveTangents[0], custom.tangents, sizeof(custom.tangents));
        }
        for (size_t ch = 0; ch < 3; ++ch) {
            const auto chParams = toneCurveGpuParameters(params.channelCurves[ch]);
            p.curveCounts[ch + 1] = chParams.count;
            if (chParams.count) {
                const size_t base = (ch + 1) * 32;
                std::memcpy(&p.curveRanges[base], chParams.ranges, sizeof(chParams.ranges));
                std::memcpy(&p.curveTangents[base], chParams.tangents, sizeof(chParams.tangents));
            }
        }
        p.curveFlags[0] = params.curveApplyToLuminosity ? 1u : 0u;
        const auto parametric = toneCurveParametricGpuParameters(params.parametricCurve);
        p.curveFlags[1] = parametric.active;
        p.curveFlags[2] = params.displayInput ? 1u : 0u;
        std::memcpy(p.parametricAmps, parametric.amps, sizeof(parametric.amps));
        std::memcpy(p.parametricSplits, parametric.splits, sizeof(parametric.splits));
        p.control[1]=params.hsl.active();
        p.toneControls[0]=params.toneControls.blackPoint; p.toneControls[1]=params.toneControls.whitePoint;
        p.toneControls[2]=params.toneControls.vibrance;
        float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(params.roiMap, roiRect);
        const bool bt = params.basicV3 && params.basicTone.active() &&
            params.basicToneField && !params.basicToneField->empty();
        p.basicV3[0] = params.basicV3 ? 1u : 0u;
        p.basicV3[1] = bt ? 1u : 0u;
        p.basicV3[2] = bt ? static_cast<uint32_t>(params.basicToneField->width) : 1u;
        p.basicV3[3] = bt ? static_cast<uint32_t>(params.basicToneField->height) : 1u;
        p.basicTone[0] = bt ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f;
        p.basicTone[1] = bt ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f;
        p.basicTone[2] = roiRect[0];
        p.basicTone[3] = roiRect[1];
        c.setBasicToneField(params);
        const ColorScienceGpuParams csParams = colorScienceGpuParameters(params);
        c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csParams, 0, 0);
        const auto grading=colorGradingParameters(params.colorGrading);
        for (size_t zone=0;zone<3;++zone) {
            p.colorGrading[zone][0]=grading.coefficients[zone].r;
            p.colorGrading[zone][1]=grading.coefficients[zone].g;
            p.colorGrading[zone][2]=grading.coefficients[zone].b;
            p.colorGrading[zone][3]=grading.luminance[zone];
        }
        p.colorGradingGlobal[0]=grading.coefficients[3].r;
        p.colorGradingGlobal[1]=grading.coefficients[3].g;
        p.colorGradingGlobal[2]=grading.coefficients[3].b;
        p.colorGradingGlobal[3]=grading.luminance[3];
        p.colorGradingMix[0]=grading.blending;
        p.colorGradingMix[1]=grading.balance;
        p.colorGradingMix[2]=roiRect[2];
        p.colorGradingMix[3]=roiRect[3];
        for (size_t index=0;index<8;++index) {
            p.hslHue[index/4][index%4]=params.hsl.hue[index];
            p.hslSaturation[index/4][index%4]=params.hsl.saturation[index];
            p.hslLightness[index/4][index%4]=params.hsl.lightness[index];
        }
        if (useDcp) {
            c.setDcp(params.dcp);
            c.clearDcpInvalid();
            p.control[2] = 2u;
        } else if (useLut) {
            c.setDcp(nullptr);
            c.setLut(params.lut);
            p.control[2] = 1u;
            p.control[3] = params.lut->getSize();
            p.logTransfer[0]=params.lut->inputTransfer()==LUTTransfer::FLog;
            p.logTransfer[1]=params.lut->outputTransfer()!=LUTTransfer::Display;
            p.logTransfer[2]=params.lut->outputTransfer()==LUTTransfer::FLog;
            p.logTransfer[3]=params.lut->inputTransfer()==LUTTransfer::SRGB;
            auto low=params.lut->domainMin(),high=params.lut->domainMax();
            p.domainLow[0]=low.r;p.domainLow[1]=low.g;p.domainLow[2]=low.b;
            p.domainHigh[0]=high.r;p.domainHigh[1]=high.g;p.domainHigh[2]=high.b;
        } else {
            c.setDcp(nullptr);
        }
        c.lastResident = false;
        const size_t srcBytes = input.pixels.size() * sizeof(RGB);
        const uint64_t dstPixels64 = uint64_t(width) * height;
        const bool fitsResident = srcBytes <= c.residentBudget &&
            dstPixels64 <= c.residentBudget / sizeof(RGB);
        if (nativeFilters && fitsResident) {
            if (input.width > 65535 || input.height > 65535) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Source dimensions exceed Direct3D 11 65535 filter limit"};
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            const uint32_t pw = static_cast<uint32_t>(input.width);
            const uint32_t ph = static_cast<uint32_t>(input.height);
            const uint32_t stageMode = params.intent == RenderIntent::Preview ? 0u : 4u;
            const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(pw);
            const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(ph);
            if (revision == 0 || revision != c.revision || input.width != c.sourceWidth || input.height != c.sourceHeight) {
                c.revision = 0;
                c.allocate(c.source, input.pixels.size(), false);
                c.write(c.source, input.pixels.data(), input.pixels.size());
                ++c.sourceUploads;
                c.revision = revision;
                c.sourceWidth = input.width;
                c.sourceHeight = input.height;
            }
            Buffer* cur = &c.source;
            auto nextSlot = [&]() -> Buffer& {
                return cur == &c.processing[0] ? c.processing[1] : c.processing[0];
            };
            auto applyDehazeResident = [&]() {
                DehazeAnalysis dehazeScratch;
                std::vector<float> dehazeData;
                SpatialGpuParams spDehaze{};
                spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                spDehaze.strength = params.atmosphere.dehaze;
                if (params.precomputedDehaze && !params.precomputedDehaze->slope.empty()) {
                    packDehazeAnalysisBuffer(*params.precomputedDehaze, dehazeData, spDehaze);
                } else {
                    c.withMappedRead(*cur, srcBytes, [&](const void* ptr) {
                        const auto& dehazeState = resolveDehazeAnalysis(
                            static_cast<const RGB*>(ptr), static_cast<int>(pw), static_cast<int>(ph),
                            params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, dehazeScratch);
                        packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
                    });
                    checked(d3d11DeviceStatus(*c.device.Get()));
                }
                fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                Buffer& dst = nextSlot();
                c.runSpatialResident(*cur, dst, pw, ph, spDehaze, &dehazeData);
                cur = &dst;
            };
            if (defringeActive) {
                Buffer& preDst = nextSlot();
                c.dispatch(*cur, preDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 1u);
                cur = &preDst;
                SpatialGpuParams spDefringe{};
                spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                fillSpatialDefringeParams(params.defringe, spDefringe);
                Buffer& defDst = nextSlot();
                c.runSpatialResident(*cur, defDst, pw, ph, spDefringe, nullptr);
                cur = &defDst;
                Buffer& lookDst = nextSlot();
                c.dispatch(*cur, lookDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 2u);
                cur = &lookDst;
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                if (dehazeActive) {
                    applyDehazeResident();
                }
                Buffer& toneDst = nextSlot();
                c.dispatch(*cur, toneDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 3u);
                cur = &toneDst;
            } else if (dehazeActive) {
                Buffer& preDst = nextSlot();
                c.dispatch(*cur, preDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 4u);
                cur = &preDst;
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                applyDehazeResident();
                Buffer& toneDst = nextSlot();
                c.dispatch(*cur, toneDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 3u);
                cur = &toneDst;
            } else {
                Buffer& dst = nextSlot();
                c.dispatch(*cur, dst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 0u);
                cur = &dst;
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
            }
            auto failFilter = [&](const char* fallbackMessage, ErrorCode err = ErrorCode::ProcessingError) {
                const auto filterOutcome = lastGpuFilterOutcome();
                if (err == ErrorCode::OutOfMemory || filterOutcome.failure == GpuFailureKind::OutOfMemory) {
                    outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                } else if (err == ErrorCode::Unsupported || filterOutcome.failure == GpuFailureKind::Unsupported) {
                    outcome = {GpuFailureKind::Unsupported,
                        filterOutcome.fault != GpuBackendFault::None ? filterOutcome.fault : GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                } else {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                }
                OutputDebugStringA(outcome.message.c_str());
                return false;
            };
            if (params.chromaDenoise != 0) {
                ImageData chromaBuf(static_cast<int>(pw), static_cast<int>(ph));
                c.read(*cur, chromaBuf);
                lastGpuFilterOutcome() = {};
                const auto chromaErr = applyChromaDenoiseWorking(chromaBuf, params.chromaDenoise, nullptr, GpuMode::Force);
                if (chromaErr != ErrorCode::Success) {
                    return failFilter("D3D11 chroma denoise failed", chromaErr);
                }
                Buffer& dst = nextSlot();
                c.allocate(dst, chromaBuf.pixels.size(), true);
                c.write(dst, chromaBuf.pixels.data(), chromaBuf.pixels.size());
                cur = &dst;
            }
            bool usedFilterShader = false;
            if (params.noiseReduction > 0) {
                Buffer& dst = nextSlot();
                c.runDetailResident(*cur, dst, pw, ph, 0u, params.noiseReduction);
                cur = &dst;
                usedFilterShader = true;
            }
            if (clarityActive) {
                std::vector<float> clarityData;
                SpatialGpuParams spClarity{};
                spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                spClarity.strength = params.atmosphere.clarity;
                if (params.precomputedClarity && !params.precomputedClarity->empty()) {
                    packClarityFieldBuffer(*params.precomputedClarity, clarityData, spClarity);
                } else {
                    c.withMappedRead(*cur, srcBytes, [&](const void* ptr) {
                        const auto clarityState = buildClarityField(
                            static_cast<const RGB*>(ptr), static_cast<int>(pw), static_cast<int>(ph),
                            diagSrcW, diagSrcH, params.processingVersion);
                        packClarityFieldBuffer(clarityState, clarityData, spClarity);
                    });
                    checked(d3d11DeviceStatus(*c.device.Get()));
                }
                fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
                Buffer& dst = nextSlot();
                c.runSpatialResident(*cur, dst, pw, ph, spClarity, &clarityData);
                cur = &dst;
            }
            if (textureActive) {
                const auto [texDiagW, texDiagH] = resolveTextureSourceSize(
                    static_cast<int>(pw), static_cast<int>(ph), params.roiMap);
                const float texSigma = textureBlurSigma(texDiagW, texDiagH);
                Buffer& dst = nextSlot();
                c.runTextureResident(*cur, dst, pw, ph, texSigma, params.atmosphere.texture);
                cur = &dst;
            }
            if (params.filmOptics.active()) {
                Buffer& dst = nextSlot();
                if (c.runFilmOpticsResident(*cur, dst, pw, ph, params.filmOptics,
                                            params.precomputedFilmOptics.get(), params.roiMap)) {
                    cur = &dst;
                    usedFilterShader = true;
                }
            }
            if (sharpenV2Active) {
                Buffer& dst = nextSlot();
                c.runSharpenV2Resident(*cur, dst, pw, ph, params.sharpening, params.sharpenV2);
                cur = &dst;
            } else if (params.sharpening > 0) {
                Buffer& dst = nextSlot();
                c.runDetailResident(*cur, dst, pw, ph, 1u, params.sharpening);
                cur = &dst;
                usedFilterShader = true;
            }
            if (params.effects.active()) {
                Buffer& dst = nextSlot();
                c.runPhotoEffectsResident(*cur, dst, pw, ph, params.effects, params.roiMap);
                cur = &dst;
                usedFilterShader = true;
            }
            if (pw != width || ph != height) {
                c.dispatch(*cur, c.resized, p, 1u, pw, ph, width, height);
                cur = &c.resized;
            }
            ImageData result(static_cast<int>(width), static_cast<int>(height));
            c.read(*cur, result);
            if (usedFilterShader) {
                for (const auto& px : result.pixels) {
                    if (!std::isfinite(px.r) || !std::isfinite(px.g) || !std::isfinite(px.b)) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
                            "GPU filter produced non-finite output"};
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                }
            }
            output = std::move(result);
            c.lastResident = true;
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
            return true;
        }
        if (nativeFilters || !fitsResident) {
            if (nativeFilters && (input.width > 65535 || input.height > 65535)) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Source dimensions exceed Direct3D 11 65535 filter limit"};
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            const uint32_t pw = nativeFilters ? input.width : width, ph = nativeFilters ? input.height : height;
            const uint32_t stageMode = params.intent == RenderIntent::Preview ? 0u : 4u;
            const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(pw);
            const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(ph);
            ImageData native(static_cast<int>(pw), static_cast<int>(ph));
            if (nativeFilters && defringeActive) {
                c.bands(input, pw, ph, p, stageMode, native, 1u);
                SpatialGpuParams spDefringe{};
                spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                fillSpatialDefringeParams(params.defringe, spDefringe);
                ImageData defringed(static_cast<int>(pw), static_cast<int>(ph));
                c.spatialBands(native, defringed, spDefringe, 3u, nullptr);
                c.bands(defringed, pw, ph, p, stageMode, native, 2u);
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                if (dehazeActive) {
                    const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
                    DehazeAnalysis localDehaze;
                    const DehazeAnalysis& dehazeState = hasPre
                        ? *params.precomputedDehaze
                        : resolveDehazeAnalysis(native, params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, localDehaze);
                    std::vector<float> dehazeData;
                    SpatialGpuParams spDehaze{};
                    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                    spDehaze.strength = params.atmosphere.dehaze;
                    packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
                    fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                    ImageData dehazed(static_cast<int>(pw), static_cast<int>(ph));
                    c.spatialBands(native, dehazed, spDehaze, 0u, &dehazeData);
                    native = std::move(dehazed);
                }
                ImageData toned(static_cast<int>(pw), static_cast<int>(ph));
                c.bands(native, pw, ph, p, stageMode, toned, 3u);
                native = std::move(toned);
            } else if (nativeFilters && dehazeActive) {
                c.bands(input, pw, ph, p, stageMode, native, 4u);
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
                DehazeAnalysis localDehaze;
                const DehazeAnalysis& dehazeState = hasPre
                    ? *params.precomputedDehaze
                    : resolveDehazeAnalysis(native, params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, localDehaze);
                std::vector<float> dehazeData;
                SpatialGpuParams spDehaze{};
                spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                spDehaze.strength = params.atmosphere.dehaze;
                packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
                fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                ImageData dehazed(static_cast<int>(pw), static_cast<int>(ph));
                c.spatialBands(native, dehazed, spDehaze, 0u, &dehazeData);
                c.bands(dehazed, pw, ph, p, stageMode, native, 3u);
            } else {
                c.bands(input, pw, ph, p, stageMode, native, 0u);
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
            }
            auto failFilter = [&](const char* fallbackMessage, ErrorCode err = ErrorCode::ProcessingError) {
                const auto filterOutcome = lastGpuFilterOutcome();
                if (err == ErrorCode::OutOfMemory || filterOutcome.failure == GpuFailureKind::OutOfMemory) {
                    outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                } else if (err == ErrorCode::Unsupported || filterOutcome.failure == GpuFailureKind::Unsupported) {
                    outcome = {GpuFailureKind::Unsupported,
                        filterOutcome.fault != GpuBackendFault::None ? filterOutcome.fault : GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                } else {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                }
                OutputDebugStringA(outcome.message.c_str());
                return false;
            };
            if (params.chromaDenoise != 0) {
                lastGpuFilterOutcome() = {};
                const auto chromaErr = applyChromaDenoiseWorking(native, params.chromaDenoise, nullptr, GpuMode::Force);
                if (chromaErr != ErrorCode::Success) {
                    return failFilter("D3D11 chroma denoise failed", chromaErr);
                }
            }
            if (params.noiseReduction > 0) {
                lastGpuFilterOutcome() = {};
                if (!gpuDetailFilter(native, params.noiseReduction, 0.0f)) {
                    return failFilter("D3D11 detail filter failed");
                }
            }
            if (clarityActive) {
                const bool hasPre = params.precomputedClarity && !params.precomputedClarity->empty();
                const ClarityField localClarity = hasPre ? ClarityField{}
                    : buildClarityField(native, diagSrcW, diagSrcH, params.processingVersion);
                const ClarityField& clarityState = hasPre ? *params.precomputedClarity : localClarity;
                std::vector<float> clarityData;
                SpatialGpuParams spClarity{};
                spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                spClarity.strength = params.atmosphere.clarity;
                packClarityFieldBuffer(clarityState, clarityData, spClarity);
                fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
                ImageData clarified(static_cast<int>(pw), static_cast<int>(ph));
                c.spatialBands(native, clarified, spClarity, 0u, &clarityData);
                native = std::move(clarified);
            }
            if (textureActive) {
                const auto [texDiagW, texDiagH] = resolveTextureSourceSize(
                    static_cast<int>(pw), static_cast<int>(ph), params.roiMap);
                const float texSigma = textureBlurSigma(texDiagW, texDiagH);
                ImageData textured(static_cast<int>(pw), static_cast<int>(ph));
                c.spatialTextureBands(native, textured, texSigma, params.atmosphere.texture);
                native = std::move(textured);
            }
            if (params.filmOptics.active()) {
                lastGpuFilterOutcome() = {};
                if (!gpuFilmOptics(native, params.filmOptics, params.precomputedFilmOptics.get(), params.roiMap)) {
                    return failFilter("D3D11 film optics filter failed");
                }
            }
            if (sharpenV2Active) {
                ImageData sharpened(static_cast<int>(pw), static_cast<int>(ph));
                c.spatialSharpenV2Bands(native, sharpened, params.sharpening, params.sharpenV2);
                native = std::move(sharpened);
            } else if (params.sharpening > 0) {
                lastGpuFilterOutcome() = {};
                if (!gpuDetailFilter(native, 0.0f, params.sharpening)) {
                    return failFilter("D3D11 detail filter failed");
                }
            }
            if (params.effects.active()) {
                lastGpuFilterOutcome() = {};
                if (!gpuPhotoEffects(native, params.effects, params.roiMap)) {
                    return failFilter("D3D11 photo effects failed");
                }
            }
            if (pw != width || ph != height) {
                ImageData resized(static_cast<int>(width), static_cast<int>(height));
                c.bands(native, width, height, p, 1, resized);
                output = std::move(resized);
            } else output = std::move(native);
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
            return true;
        }
        if (revision == 0 || revision != c.revision || input.width != c.sourceWidth || input.height != c.sourceHeight) {
            c.revision = 0; c.allocate(c.source, input.pixels.size(), false);
            c.write(c.source, input.pixels.data(), input.pixels.size());
            ++c.sourceUploads;
            c.revision = revision; c.sourceWidth = input.width; c.sourceHeight = input.height;
        }
        const bool early = params.intent == RenderIntent::Preview;
        const uint32_t pw = early ? width : input.width, ph = early ? height : input.height;
        c.dispatch(c.source, c.processing[0], p, 0, input.width, input.height, pw, ph);
        if (useDcp && c.hasDcpInvalid()) {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
            OutputDebugStringA(outcome.message.c_str());
            return false;
        }
        auto* final = &c.processing[0];
        if (pw != width || ph != height) { c.dispatch(*final, c.resized, p, 1, pw, ph, width, height); final = &c.resized; }
        ImageData result(static_cast<int>(width), static_cast<int>(height)); c.read(*final, result);
        output = std::move(result); c.lastResident = true; retry_.succeeded(); initUnavailable_ = false; lastInitError_.clear(); return true;
    } catch (const ProcessingCancelled&) {
        // 取消交还调用方，不丢弃健康设备，也不进入重建退避。
        throw;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const GpuUnavailableError& error) {
        OutputDebugStringA(error.what());
        initUnavailable_ = true;
        lastInitError_ = error.what();
        retry_.failed(d3d11RetryNow());
        impl_.reset();
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::NoAdapter, error.what()};
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        OutputDebugStringA(error.what());
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, error.what()};
        return false;
    } catch (const std::exception& error) {
        OutputDebugStringA(error.what());
        if (initializing || d3d11LostDevice(error) ||
            (impl_ && impl_->device && FAILED(d3d11DeviceStatus(*impl_->device.Get())))) {
            initUnavailable_ = false;
            lastInitError_ = error.what();
            retry_.failed(d3d11RetryNow());
            impl_.reset();
        }
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
        return false;
    }
}
}
