#include "analog_engine.h"
#include "export_gate.h"

#if defined(_WIN32) && defined(RAWLAB_ANALOG_ENABLE_D3D11)

#include "gpu/d3d11_analog_shaders.h"
#include "backends/gpu/common/d3d11_allocator.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace rawlab::analog {
namespace {

using Microsoft::WRL::ComPtr;

inline float smoothstepHost(float e0, float e1, float x) noexcept {
    const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

struct alignas(16) ScatterCB {
    uint32_t u0[4]{};
    float f0[4]{};
};
static_assert(sizeof(ScatterCB) == 32);

struct alignas(16) DownsampleCB {
    int32_t dims[4]{};
    uint32_t cfg[4]{};
};
static_assert(sizeof(DownsampleCB) == 32);

struct alignas(16) BlurCB {
    int32_t dims[4]{};
    float cfg[4]{};
    float weights[17][4]{};
};
static_assert(sizeof(BlurCB) == 304);

struct alignas(16) DiffCompCB {
    uint32_t dims[4]{};
    float direct[4]{};
    float w0[4]{};
    float w1[4]{};
    float w2[4]{};
    float w3[4]{};
};
static_assert(sizeof(DiffCompCB) == 96);

struct alignas(16) FilmPrepCB {
    uint32_t u0[4]{}; // width, height, hasUvTable, uvGridN
    float f0[4]{};    // userExpScale, rawWbGainR, rawWbGainG, rawWbGainB
};
static_assert(sizeof(FilmPrepCB) == 32);

struct alignas(16) MtfBlurCB {
    int32_t dims[4]{}; // width, height, radius, 0
    float cfg[4]{};    // mtfStrength, 0, 0, 0
    float weights[17][4]{};
};
static_assert(sizeof(MtfBlurCB) == 304);

struct alignas(16) FilmPierceCanvasCB {
    uint32_t u0[4]{}; // srcWidth, srcHeight, dstWidth, dstHeight
    uint32_t u1[4]{}; // canvasDiv, 0, 0, 0
    float f0[4]{};    // halThreshold, halKnee, 0, 0
};
static_assert(sizeof(FilmPierceCanvasCB) == 48);

struct alignas(16) HalCompCB {
    uint32_t u0[4]{};     // width, height, 0, 0
    float redW[4]{};      // wR0, wR1, wR2, amount
    float greenW[4]{};    // wG0, wG1, wG2, blueLeak
    float uvR[3][4]{};
    float uvG[3][4]{};
    float pad[8]{};
};
static_assert(sizeof(HalCompCB) == 176);

struct alignas(16) DirStepCB {
    uint32_t u0[4]{}; // width, height, 0, 0
    float f0[4]{};    // dirStrength, w0, wCross, blendOrig
};
static_assert(sizeof(DirStepCB) == 32);

struct alignas(16) StockGrainCB {
    uint32_t u0[4]{};
    uint32_t u1[4]{};
    uint32_t u2[4]{};
    float f0[4]{};
    float f1[4]{};
    float f2[4]{};
    float f3[4]{};
    float f4[4]{};  // roiOriginX, roiStepX, roiDenomX, 0 (ViewFrame)
    float f5[4]{};  // roiOriginY, roiStepY, roiDenomY, 0
    float grainCurves[48]{};
};
static_assert(sizeof(StockGrainCB) == 336);

struct alignas(16) AcutanceCB {
    uint32_t u0[4]{};
    float f0[4]{};
};
static_assert(sizeof(AcutanceCB) == 32);

struct alignas(16) ScanAutoWbCB {
    uint32_t u0[4]{}; // width, height, isV4, isMono
    float scanRow0[4]{};
    float scanRow1[4]{};
    float scanRow2[4]{};
    float invGammaHi_pad[4]{};
    float invGammaSh_pad[4]{};
    float blackFloor_pad[4]{};
    float scanGain_pad[4]{};
    float labParams[4]{};
};
static_assert(sizeof(ScanAutoWbCB) == 144);

struct alignas(16) FilmFinishCB {
    uint32_t u0[4]{}; // width, height, hasVib, hasDen
    uint32_t u1[4]{}; // hasSep, hasPrint, displayInput, outputMode
    uint32_t u2[4]{}; // useAutoWb, isMonochrome, 0, 0
    float f0[4]{};    // absVib, absDen, absSep, strength
    float scanRow0[4]{};
    float scanRow1[4]{};
    float scanRow2[4]{};
    float invGammaHi_pad[4]{};
    float invGammaSh_pad[4]{};
    float blackFloor_pad[4]{};
    float scanGain_pad[4]{};
};
static_assert(sizeof(FilmFinishCB) == 176);

struct Tex2D {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    int width = 0;
    int height = 0;
    explicit operator bool() const noexcept { return tex && srv && uav; }
};

struct LutTex3D {
    ComPtr<ID3D11Texture3D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    explicit operator bool() const noexcept { return tex && srv; }
};

struct UvTex2D {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    explicit operator bool() const noexcept { return tex && srv; }
};

void unbindAll(ID3D11DeviceContext* ctx) noexcept {
    ID3D11ShaderResourceView* emptySrvs[8]{};
    ID3D11UnorderedAccessView* emptyUavs[2]{};
    ID3D11Buffer* emptyCbs[1]{};
    ID3D11SamplerState* emptySamplers[1]{};
    ctx->CSSetShaderResources(0, 8, emptySrvs);
    ctx->CSSetUnorderedAccessViews(0, 2, emptyUavs, nullptr);
    ctx->CSSetConstantBuffers(0, 1, emptyCbs);
    ctx->CSSetSamplers(0, 1, emptySamplers);
    ctx->CSSetShader(nullptr, nullptr, 0);
}

constexpr int kMaxD3d11AnalogTexDim = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION; // 16384

bool makeTex2D(ID3D11Device* dev, int w, int h, Tex2D& out) {
    out = {};
    if (!dev || w <= 0 || h <= 0 || w > kMaxD3d11AnalogTexDim || h > kMaxD3d11AnalogTexDim) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(w);
    desc.Height = static_cast<UINT>(h);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(sony2fuji::d3d11CreateTexture2D(dev, &desc, nullptr, &out.tex))) return false;
    if (FAILED(dev->CreateShaderResourceView(out.tex.Get(), nullptr, &out.srv))) return false;
    if (FAILED(dev->CreateUnorderedAccessView(out.tex.Get(), nullptr, &out.uav))) return false;
    out.width = w;
    out.height = h;
    return true;
}

bool makeFloat4Tex2D(ID3D11Device* dev, int w, int h, Tex2D& out, int& counter) {
    out = {};
    if (!dev || w <= 0 || h <= 0 || w > kMaxD3d11AnalogTexDim || h > kMaxD3d11AnalogTexDim) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(w);
    desc.Height = static_cast<UINT>(h);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(sony2fuji::d3d11CreateTexture2D(dev, &desc, nullptr, &out.tex))) return false;
    if (FAILED(dev->CreateShaderResourceView(out.tex.Get(), nullptr, &out.srv))) return false;
    if (FAILED(dev->CreateUnorderedAccessView(out.tex.Get(), nullptr, &out.uav))) return false;
    out.width = w;
    out.height = h;
    ++counter;
    return true;
}

bool compileCS(ID3D11Device* dev, const std::string& hlslSource, const char* macroName, ComPtr<ID3D11ComputeShader>& outShader) {
    const D3D_SHADER_MACRO macros[] = {{macroName, "1"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(
        hlslSource.data(),
        hlslSource.size(),
        macroName,
        macros,
        nullptr,
        "main",
        "cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS,
        0,
        &code,
        &errors);
    if (FAILED(hr) || !code) {
        if (errors && errors->GetBufferPointer() && errors->GetBufferSize() > 0) {
            std::fwrite(errors->GetBufferPointer(), 1, errors->GetBufferSize(), stderr);
            std::fputc('\n', stderr);
        }
        return false;
    }
    return SUCCEEDED(dev->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &outShader));
}

bool createConstBuffer(ID3D11Device* dev, UINT bytes, ComPtr<ID3D11Buffer>& outCb) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = bytes;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    return SUCCEEDED(sony2fuji::d3d11CreateBuffer(dev, &desc, nullptr, &outCb));
}

struct D3D11AnalogState {
    std::mutex mutex;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11ComputeShader> scatterCs;
    ComPtr<ID3D11ComputeShader> downsampleHCs;
    ComPtr<ID3D11ComputeShader> downsampleVCs;
    ComPtr<ID3D11ComputeShader> blurHCs;
    ComPtr<ID3D11ComputeShader> blurVCs;
    ComPtr<ID3D11ComputeShader> diffCompCs;
    ComPtr<ID3D11ComputeShader> filmPrepCs;
    ComPtr<ID3D11ComputeShader> mtfBlurHCs;
    ComPtr<ID3D11ComputeShader> mtfBlurVCs;
    ComPtr<ID3D11ComputeShader> pierceCanvasCs;
    ComPtr<ID3D11ComputeShader> halCompCs;
    ComPtr<ID3D11ComputeShader> stockGrainCs;
    ComPtr<ID3D11ComputeShader> dirStepCs;
    ComPtr<ID3D11ComputeShader> acutanceSubCs;
    ComPtr<ID3D11ComputeShader> acutanceApplyCs;
    ComPtr<ID3D11ComputeShader> scanAutoWbCs;
    ComPtr<ID3D11ComputeShader> filmFinishCs;
    ComPtr<ID3D11SamplerState> linearSampler;
    ComPtr<ID3D11Buffer> cb32;
    ComPtr<ID3D11Buffer> cb48;
    ComPtr<ID3D11Buffer> cb64;
    ComPtr<ID3D11Buffer> cb96;
    ComPtr<ID3D11Buffer> cb128;
    ComPtr<ID3D11Buffer> cb144;
    ComPtr<ID3D11Buffer> cb176;
    ComPtr<ID3D11Buffer> cb304;
    ComPtr<ID3D11Buffer> cb336;
    ComPtr<ID3D11Buffer> autoGainBuf;
    ComPtr<ID3D11ShaderResourceView> autoGainSrv;
    ComPtr<ID3D11UnorderedAccessView> autoGainUav;
    Tex2D dummyTex2D;
    LutTex3D dummyTex3D;
    std::unordered_map<const Lut3DData*, LutTex3D> lutCache;
    std::unordered_map<const UvExposureTable*, UvTex2D> uvCache;

    void clearCachesLocked() {
        lutCache.clear();
        uvCache.clear();
    }

    void resetAllLocked() {
        lutCache.clear();
        uvCache.clear();
        dummyTex3D = {};
        dummyTex2D = {};
        autoGainUav.Reset();
        autoGainSrv.Reset();
        autoGainBuf.Reset();
        cb336.Reset();
        cb304.Reset();
        cb176.Reset();
        cb144.Reset();
        cb128.Reset();
        cb96.Reset();
        cb64.Reset();
        cb48.Reset();
        cb32.Reset();
        linearSampler.Reset();
        filmFinishCs.Reset();
        scanAutoWbCs.Reset();
        acutanceApplyCs.Reset();
        acutanceSubCs.Reset();
        dirStepCs.Reset();
        stockGrainCs.Reset();
        halCompCs.Reset();
        pierceCanvasCs.Reset();
        mtfBlurVCs.Reset();
        mtfBlurHCs.Reset();
        filmPrepCs.Reset();
        diffCompCs.Reset();
        blurVCs.Reset();
        blurHCs.Reset();
        downsampleVCs.Reset();
        downsampleHCs.Reset();
        scatterCs.Reset();
        device.Reset();
    }

    bool ensureReadyLocked(ID3D11Device* dev) {
        if (!dev) return false;
        if (device.Get() == dev && filmFinishCs) {
            if (SUCCEEDED(dev->GetDeviceRemovedReason())) return true;
        }
        resetAllLocked();

        const std::string hlsl = buildD3D11AnalogShaderSource();
        if (!compileCS(dev, hlsl, "KERNEL_SCATTER", scatterCs) ||
            !compileCS(dev, hlsl, "KERNEL_DOWNSAMPLE_H", downsampleHCs) ||
            !compileCS(dev, hlsl, "KERNEL_DOWNSAMPLE_V", downsampleVCs) ||
            !compileCS(dev, hlsl, "KERNEL_BLUR_H", blurHCs) ||
            !compileCS(dev, hlsl, "KERNEL_BLUR_V", blurVCs) ||
            !compileCS(dev, hlsl, "KERNEL_DIFF_COMPOSITE", diffCompCs) ||
            !compileCS(dev, hlsl, "KERNEL_FILM_PREP", filmPrepCs) ||
            !compileCS(dev, hlsl, "KERNEL_MTF_BLUR_H", mtfBlurHCs) ||
            !compileCS(dev, hlsl, "KERNEL_MTF_BLUR_V", mtfBlurVCs) ||
            !compileCS(dev, hlsl, "KERNEL_FILM_PIERCE_CANVAS", pierceCanvasCs) ||
            !compileCS(dev, hlsl, "KERNEL_HALATION_COMP", halCompCs) ||
            !compileCS(dev, hlsl, "KERNEL_STOCK_GRAIN", stockGrainCs) ||
            !compileCS(dev, hlsl, "KERNEL_DIR_STEP", dirStepCs) ||
            !compileCS(dev, hlsl, "KERNEL_ACUTANCE_SUB", acutanceSubCs) ||
            !compileCS(dev, hlsl, "KERNEL_ACUTANCE_APPLY", acutanceApplyCs) ||
            !compileCS(dev, hlsl, "KERNEL_SCAN_AUTOWB", scanAutoWbCs) ||
            !compileCS(dev, hlsl, "KERNEL_FILM_FINISH", filmFinishCs)) {
            resetAllLocked();
            return false;
        }

        D3D11_SAMPLER_DESC sdesc{};
        sdesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sdesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sdesc.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sdesc, &linearSampler)) ||
            !createConstBuffer(dev, 32, cb32) ||
            !createConstBuffer(dev, 48, cb48) ||
            !createConstBuffer(dev, 64, cb64) ||
            !createConstBuffer(dev, 96, cb96) ||
            !createConstBuffer(dev, 128, cb128) ||
            !createConstBuffer(dev, 144, cb144) ||
            !createConstBuffer(dev, 176, cb176) ||
            !createConstBuffer(dev, 304, cb304) ||
            !createConstBuffer(dev, 336, cb336) ||
            !makeTex2D(dev, 1, 1, dummyTex2D)) {
            resetAllLocked();
            return false;
        }

        const float initGain[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        D3D11_BUFFER_DESC agDesc{};
        agDesc.ByteWidth = sizeof(initGain);
        agDesc.Usage = D3D11_USAGE_DEFAULT;
        agDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        agDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        agDesc.StructureByteStride = sizeof(initGain);
        D3D11_SUBRESOURCE_DATA agInit{};
        agInit.pSysMem = initGain;
        D3D11_SHADER_RESOURCE_VIEW_DESC agSrvDesc{};
        agSrvDesc.Format = DXGI_FORMAT_UNKNOWN;
        agSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        agSrvDesc.Buffer.FirstElement = 0;
        agSrvDesc.Buffer.NumElements = 1;
        D3D11_UNORDERED_ACCESS_VIEW_DESC agUavDesc{};
        agUavDesc.Format = DXGI_FORMAT_UNKNOWN;
        agUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        agUavDesc.Buffer.FirstElement = 0;
        agUavDesc.Buffer.NumElements = 1;
        if (FAILED(sony2fuji::d3d11CreateBuffer(dev, &agDesc, &agInit, &autoGainBuf)) ||
            FAILED(dev->CreateShaderResourceView(autoGainBuf.Get(), &agSrvDesc, &autoGainSrv)) ||
            FAILED(dev->CreateUnorderedAccessView(autoGainBuf.Get(), &agUavDesc, &autoGainUav))) {
            resetAllLocked();
            return false;
        }

        const uint16_t zeroHalf4[4] = {0, 0, 0, 0x3C00u};
        D3D11_TEXTURE3D_DESC d3{};
        d3.Width = 1;
        d3.Height = 1;
        d3.Depth = 1;
        d3.MipLevels = 1;
        d3.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d3.Usage = D3D11_USAGE_IMMUTABLE;
        d3.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init3{};
        init3.pSysMem = zeroHalf4;
        init3.SysMemPitch = 8;
        init3.SysMemSlicePitch = 8;
        if (FAILED(sony2fuji::d3d11CreateTexture3D(dev, &d3, &init3, &dummyTex3D.tex)) ||
            FAILED(dev->CreateShaderResourceView(dummyTex3D.tex.Get(), nullptr, &dummyTex3D.srv))) {
            resetAllLocked();
            return false;
        }

        device = dev;
        return true;
    }

    ID3D11ShaderResourceView* getOrUploadLut3DLocked(const Lut3DData* lut) {
        if (!lut || lut->size <= 0) return dummyTex3D.srv.Get();
        auto it = lutCache.find(lut);
        if (it != lutCache.end()) return it->second.srv.Get();

        const int n = lut->size;
        const size_t voxCount = static_cast<size_t>(n) * n * n;
        std::vector<uint16_t> rgba16(voxCount * 4u);
        for (size_t i = 0; i < voxCount; ++i) {
            rgba16[i * 4 + 0] = floatToHalf(lut->rgb[i * 3 + 0]);
            rgba16[i * 4 + 1] = floatToHalf(lut->rgb[i * 3 + 1]);
            rgba16[i * 4 + 2] = floatToHalf(lut->rgb[i * 3 + 2]);
            rgba16[i * 4 + 3] = 0x3C00u;
        }

        D3D11_TEXTURE3D_DESC desc{};
        desc.Width = static_cast<UINT>(n);
        desc.Height = static_cast<UINT>(n);
        desc.Depth = static_cast<UINT>(n);
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = rgba16.data();
        init.SysMemPitch = static_cast<UINT>(n) * 4u * sizeof(uint16_t);
        init.SysMemSlicePitch = init.SysMemPitch * static_cast<UINT>(n);

        LutTex3D entry{};
        if (FAILED(sony2fuji::d3d11CreateTexture3D(device.Get(), &desc, &init, &entry.tex)) ||
            FAILED(device->CreateShaderResourceView(entry.tex.Get(), nullptr, &entry.srv))) {
            return nullptr;
        }
        ID3D11ShaderResourceView* srv = entry.srv.Get();
        lutCache[lut] = std::move(entry);
        return srv;
    }

    ID3D11ShaderResourceView* getOrUploadUvTableLocked(const UvExposureTable* table) {
        if (!table || table->gridN < 8) return dummyTex2D.srv.Get();
        auto it = uvCache.find(table);
        if (it != uvCache.end()) return it->second.srv.Get();

        const int n = table->gridN;
        const size_t pxCount = static_cast<size_t>(n) * static_cast<size_t>(n);
        std::vector<float> rgba32(pxCount * 4u);
        for (size_t i = 0; i < pxCount; ++i) {
            rgba32[i * 4 + 0] = table->rgb[i * 3 + 0];
            rgba32[i * 4 + 1] = table->rgb[i * 3 + 1];
            rgba32[i * 4 + 2] = table->rgb[i * 3 + 2];
            rgba32[i * 4 + 3] = 1.0f;
        }

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(n);
        desc.Height = static_cast<UINT>(n);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = rgba32.data();
        init.SysMemPitch = static_cast<UINT>(n) * 4u * sizeof(float);

        UvTex2D entry{};
        if (FAILED(sony2fuji::d3d11CreateTexture2D(device.Get(), &desc, &init, &entry.tex)) ||
            FAILED(device->CreateShaderResourceView(entry.tex.Get(), nullptr, &entry.srv))) {
            return nullptr;
        }
        ID3D11ShaderResourceView* srv = entry.srv.Get();
        uvCache[table] = std::move(entry);
        return srv;
    }
};

D3D11AnalogState& d3dState() {
    static auto* s = new D3D11AnalogState();
    return *s;
}

inline void dispatch2D(ID3D11DeviceContext* ctx, int w, int h) noexcept {
    ctx->Dispatch(static_cast<UINT>((w + 15) / 16), static_cast<UINT>((h + 15) / 16), 1u);
}

BlurCB makeBlurCB(int w, int h, float sigma, EdgeMode edge, float edgeGain) {
    BlurCB cb{};
    cb.dims[0] = w;
    cb.dims[1] = h;
    cb.dims[3] = static_cast<int32_t>(edge);
    cb.cfg[0] = (edge == EdgeMode::Mirrored) ? std::max(0.0f, edgeGain) : 1.0f;
    auto setWeight = [&](int idx, float val) {
        cb.weights[idx >> 2][idx & 3] = val;
    };
    if (sigma < 0.2f) {
        cb.dims[2] = 0;
        setWeight(0, 1.0f);
        return cb;
    }
    const int rad = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 64);
    cb.dims[2] = rad;
    const float inv2s2 = 0.5f / (sigma * sigma);
    double sum = 1.0;
    float wArr[65]{};
    wArr[0] = 1.0f;
    for (int d = 1; d <= rad; ++d) {
        const float k = std::exp(-static_cast<float>(d * d) * inv2s2);
        wArr[d] = k;
        sum += 2.0 * k;
    }
    const float invSum = 1.0f / static_cast<float>(std::max(sum, 1e-8));
    for (int d = 0; d <= rad; ++d) setWeight(d, wArr[d] * invSum);
    return cb;
}

bool buildDownsampleMips(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    D3D11AnalogState& st,
    const Tex2D& baseTex,
    int maxLevels,
    EdgeMode edge,
    std::vector<Tex2D>& outMips
) {
    outMips.clear();
    outMips.push_back(baseTex);
    for (int level = 1; level < maxLevels; ++level) {
        const Tex2D& prev = outMips.back();
        const int sw = prev.width;
        const int sh = prev.height;
        if (sw <= 2 && sh <= 2) break;
        const int dw = std::max(1, (sw + 1) / 2);
        const int dh = std::max(1, (sh + 1) / 2);

        Tex2D tmp, dst;
        if (!makeTex2D(dev, dw, sh, tmp) || !makeTex2D(dev, dw, dh, dst)) return false;

        DownsampleCB dp{};
        dp.dims[0] = sw; dp.dims[1] = sh; dp.dims[2] = dw; dp.dims[3] = dh;
        dp.cfg[0] = static_cast<uint32_t>(edge);
        ctx->UpdateSubresource(st.cb32.Get(), 0, nullptr, &dp, 0, 0);
        ID3D11Buffer* cb = st.cb32.Get();

        ctx->CSSetShader(st.downsampleHCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* s0 = prev.srv.Get();
        ID3D11UnorderedAccessView* u0 = tmp.uav.Get();
        ctx->CSSetShaderResources(0, 1, &s0);
        ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
        dispatch2D(ctx, dw, sh);
        unbindAll(ctx);

        ctx->CSSetShader(st.downsampleVCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* s1 = tmp.srv.Get();
        ID3D11UnorderedAccessView* u1 = dst.uav.Get();
        ctx->CSSetShaderResources(0, 1, &s1);
        ctx->CSSetUnorderedAccessViews(0, 1, &u1, nullptr);
        dispatch2D(ctx, dw, dh);
        unbindAll(ctx);

        outMips.push_back(std::move(dst));
    }
    return true;
}

bool runSeparableBlur(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    D3D11AnalogState& st,
    const Tex2D& srcTex,
    float sigma,
    EdgeMode edge,
    Tex2D& outTex,
    float edgeGain = 1.0f
) {
    if (sigma < 0.2f) {
        outTex = srcTex;
        return true;
    }
    Tex2D tmp;
    if (!makeTex2D(dev, srcTex.width, srcTex.height, tmp) ||
        !makeTex2D(dev, srcTex.width, srcTex.height, outTex)) {
        return false;
    }

    const BlurCB bp = makeBlurCB(srcTex.width, srcTex.height, sigma, edge, edgeGain);
    ctx->UpdateSubresource(st.cb304.Get(), 0, nullptr, &bp, 0, 0);
    ID3D11Buffer* cb = st.cb304.Get();

    ctx->CSSetShader(st.blurHCs.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* s0 = srcTex.srv.Get();
    ID3D11UnorderedAccessView* u0 = tmp.uav.Get();
    ctx->CSSetShaderResources(0, 1, &s0);
    ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
    dispatch2D(ctx, srcTex.width, srcTex.height);
    unbindAll(ctx);

    ctx->CSSetShader(st.blurVCs.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* s1 = tmp.srv.Get();
    ID3D11UnorderedAccessView* u1 = outTex.uav.Get();
    ctx->CSSetShaderResources(0, 1, &s1);
    ctx->CSSetUnorderedAccessViews(0, 1, &u1, nullptr);
    dispatch2D(ctx, srcTex.width, srcTex.height);
    unbindAll(ctx);
    return true;
}

MtfBlurCB makeMtfBlurCB(int w, int h, const float sigmaPx[3], float strength) {
    MtfBlurCB cb{};
    cb.dims[0] = w;
    cb.dims[1] = h;
    cb.cfg[0] = strength;
    const float maxSig = std::max({sigmaPx[0], sigmaPx[1], sigmaPx[2]});
    const int rad = std::clamp(static_cast<int>(std::ceil(3.5f * maxSig)), 1, 16);
    cb.dims[2] = rad;
    for (int c = 0; c < 3; ++c) {
        const float sig = std::max(0.05f, sigmaPx[c]);
        double sum = 1.0;
        float wArr[17]{};
        wArr[0] = 1.0f;
        for (int d = 1; d <= rad; ++d) {
            const float wk = (sigmaPx[c] <= 0.05f) ? 0.0f : std::exp(-static_cast<float>(d) / sig);
            wArr[d] = wk;
            sum += 2.0 * wk;
        }
        const float inv = 1.0f / static_cast<float>(std::max(sum, 1e-8));
        for (int d = 0; d <= rad; ++d) cb.weights[d][c] = wArr[d] * inv;
    }
    return cb;
}

bool runDownsampleOnce(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    D3D11AnalogState& st,
    const Tex2D& srcTex,
    const Tex2D& dstTex,
    EdgeMode edge
) {
    Tex2D tmp;
    if (!makeTex2D(dev, dstTex.width, srcTex.height, tmp)) return false;
    DownsampleCB dp{};
    dp.dims[0] = srcTex.width;
    dp.dims[1] = srcTex.height;
    dp.dims[2] = dstTex.width;
    dp.dims[3] = dstTex.height;
    dp.cfg[0] = static_cast<uint32_t>(edge);
    ctx->UpdateSubresource(st.cb32.Get(), 0, nullptr, &dp, 0, 0);
    ID3D11Buffer* cb = st.cb32.Get();

    ctx->CSSetShader(st.downsampleHCs.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* s0 = srcTex.srv.Get();
    ID3D11UnorderedAccessView* u0 = tmp.uav.Get();
    ctx->CSSetShaderResources(0, 1, &s0);
    ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
    dispatch2D(ctx, dstTex.width, srcTex.height);
    unbindAll(ctx);

    ctx->CSSetShader(st.downsampleVCs.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* s1 = tmp.srv.Get();
    ID3D11UnorderedAccessView* u1 = dstTex.uav.Get();
    ctx->CSSetShaderResources(0, 1, &s1);
    ctx->CSSetUnorderedAccessViews(0, 1, &u1, nullptr);
    dispatch2D(ctx, dstTex.width, dstTex.height);
    unbindAll(ctx);
    return true;
}

bool runSeparableBlurWithScratch(
    ID3D11DeviceContext* ctx,
    D3D11AnalogState& st,
    const Tex2D& srcTex,
    const Tex2D& tmpTex,
    const Tex2D& dstTex,
    float sigma,
    EdgeMode edge,
    float edgeGain = 1.0f
) {
    const BlurCB bp = makeBlurCB(srcTex.width, srcTex.height, sigma, edge, edgeGain);
    ctx->UpdateSubresource(st.cb304.Get(), 0, nullptr, &bp, 0, 0);
    ID3D11Buffer* cb = st.cb304.Get();

    ctx->CSSetShader(st.blurHCs.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* s0 = srcTex.srv.Get();
    ID3D11UnorderedAccessView* u0 = tmpTex.uav.Get();
    ctx->CSSetShaderResources(0, 1, &s0);
    ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
    dispatch2D(ctx, srcTex.width, srcTex.height);
    unbindAll(ctx);

    ctx->CSSetShader(st.blurVCs.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* s1 = tmpTex.srv.Get();
    ID3D11UnorderedAccessView* u1 = dstTex.uav.Get();
    ctx->CSSetShaderResources(0, 1, &s1);
    ctx->CSSetUnorderedAccessViews(0, 1, &u1, nullptr);
    dispatch2D(ctx, srcTex.width, srcTex.height);
    unbindAll(ctx);
    return true;
}

} // namespace

int32_t runDiffusionD3d11Impl(
    const rawlab_analog_d3d11_view_v1* view,
    const rawlab_analog_diffusion_exec_v1* exec
) {
    if (!view || view->struct_size != sizeof(rawlab_analog_d3d11_view_v1) ||
        !view->d3d_device || !view->d3d_context || !view->linear_in_srv || !view->linear_in_uav ||
        view->width <= 0 || view->height <= 0 ||
        !exec || exec->struct_size != sizeof(rawlab_analog_diffusion_exec_v1) || !exec->params_json) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    if (view->width > kMaxD3d11AnalogTexDim || view->height > kMaxD3d11AnalogTexDim) {
        return RAWLAB_ANALOG_UNAVAILABLE;
    }
    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;

    ParsedDiffusionParams p{};
    if (!parseDiffusionParams(*exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled || p.intensity <= 1e-5f) return RAWLAB_ANALOG_OK;

    const DiffusionRecord* rec = store->findDiffusion(p.family, p.preset);
    if (!rec) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const int32_t gate = checkDiffusionExport(exec->purpose, *rec);
    if (gate != RAWLAB_ANALOG_OK) return gate;

    auto* dev = static_cast<ID3D11Device*>(view->d3d_device);
    auto* ctx = static_cast<ID3D11DeviceContext*>(view->d3d_context);
    auto* linSrv = static_cast<ID3D11ShaderResourceView*>(view->linear_in_srv);
    auto* linUav = static_cast<ID3D11UnorderedAccessView*>(view->linear_in_uav);

    auto& st = d3dState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.ensureReadyLocked(dev)) return RAWLAB_ANALOG_UNAVAILABLE;

    const int w = view->width;
    const int h = view->height;
    // A viewport render scales the PSF from the full frame, not from the (padded) viewport.
    const ViewFrame frame = viewFrame(*view);
    const float sigmaFactor = diffusionSigmaFactor(std::max(frame.frameWidth, frame.frameHeight), p.focalMm);

    struct ScalePlan {
        int level = 0;
        float effSigma = 0.0f;
        std::array<float, 3> weight{};
    };
    std::vector<ScalePlan> plan;
    std::array<float, 3> totalWeight{0.0f, 0.0f, 0.0f};
    int maxLevelNeeded = 0;

    std::vector<std::pair<int, int>> mipDims;
    mipDims.emplace_back(w, h);
    for (int lv = 1; lv < 7; ++lv) {
        if (mipDims.back().first <= 2 && mipDims.back().second <= 2) break;
        mipDims.emplace_back(std::max(1, (mipDims.back().first + 1) / 2),
                             std::max(1, (mipDims.back().second + 1) / 2));
    }

    for (uint32_t k = 0; k < rec->scaleCount && k < 4u; ++k) {
        const float sigmaPx = rec->sigma[k] * sigmaFactor;
        const float wMax = std::max({rec->weight[k][0], rec->weight[k][1], rec->weight[k][2]});
        if (sigmaPx <= 0.05f || wMax <= 1e-6f) continue;

        int level = 0;
        while (level + 1 < static_cast<int>(mipDims.size()) &&
               (sigmaPx / static_cast<float>(1 << level)) > 4.0f) {
            ++level;
        }
        const float mipScale = static_cast<float>(mipDims[level].first) / static_cast<float>(w);
        const float levelSigma = sigmaPx * mipScale;
        const float preVar = level > 0 ? (0.42f * static_cast<float>(level)) : 0.0f;
        const float effSigma = std::sqrt(std::max(0.04f, levelSigma * levelSigma - preVar));

        ScalePlan sp{};
        sp.level = level;
        sp.effSigma = effSigma;
        for (int c = 0; c < 3; ++c) {
            sp.weight[c] = rec->weight[k][c] * p.intensity;
            totalWeight[c] += sp.weight[c];
        }
        maxLevelNeeded = std::max(maxLevelNeeded, level);
        plan.push_back(sp);
    }
    if (plan.empty()) return RAWLAB_ANALOG_OK;

    std::array<float, 3> normScale{1.0f, 1.0f, 1.0f};
    for (int c = 0; c < 3; ++c) {
        if (totalWeight[c] > 0.90f) {
            normScale[c] = 0.90f / totalWeight[c];
            totalWeight[c] = 0.90f;
        }
    }
    for (auto& sp : plan) {
        for (int c = 0; c < 3; ++c) sp.weight[c] *= normScale[c];
    }

    Tex2D scatterBase;
    if (!makeTex2D(dev, w, h, scatterBase)) return RAWLAB_ANALOG_OUT_OF_MEMORY;

    // Pass 1: highlight scatter source
    ScatterCB sc{};
    sc.u0[0] = static_cast<uint32_t>(w);
    sc.u0[1] = static_cast<uint32_t>(h);
    sc.u0[2] = p.recoveryEnabled ? 1u : 0u;
    sc.u0[3] = static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(p.recoveryRadius)), 2, 24));
    sc.f0[0] = std::clamp(p.recoverySaturation, 0.0f, 3.0f);
    sc.f0[1] = p.clipStart;
    sc.f0[2] = p.boostStops;
    sc.f0[3] = std::exp2(std::clamp(p.boostStops, 0.0f, 4.0f));
    ctx->UpdateSubresource(st.cb32.Get(), 0, nullptr, &sc, 0, 0);
    {
        ID3D11Buffer* cb = st.cb32.Get();
        ID3D11UnorderedAccessView* u0 = scatterBase.uav.Get();
        ctx->CSSetShader(st.scatterCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 1, &linSrv);
        ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
        dispatch2D(ctx, w, h);
        unbindAll(ctx);
    }

    // Pass 2: mip pyramid
    std::vector<Tex2D> mips;
    if (!buildDownsampleMips(dev, ctx, st, scatterBase, maxLevelNeeded + 1, p.edgeMode, mips)) {
        return RAWLAB_ANALOG_OUT_OF_MEMORY;
    }

    // Pass 3: per-scale separable Gaussian blur
    std::array<Tex2D, 4> scaleTex{st.dummyTex2D, st.dummyTex2D, st.dummyTex2D, st.dummyTex2D};
    uint32_t sameSizeMask = 0u;
    for (size_t k = 0; k < plan.size(); ++k) {
        Tex2D blurred;
        if (!runSeparableBlur(dev, ctx, st, mips[static_cast<size_t>(plan[k].level)],
                              plan[k].effSigma, p.edgeMode, blurred, p.edgeGain)) {
            return RAWLAB_ANALOG_OUT_OF_MEMORY;
        }
        if (blurred.width == w && blurred.height == h) sameSizeMask |= (1u << k);
        scaleTex[k] = std::move(blurred);
    }

    // Pass 4: energy-conserving composite in-place via linUav
    DiffCompCB cp{};
    cp.dims[0] = static_cast<uint32_t>(w);
    cp.dims[1] = static_cast<uint32_t>(h);
    cp.dims[2] = static_cast<uint32_t>(plan.size());
    cp.dims[3] = sameSizeMask;
    cp.direct[0] = 1.0f - totalWeight[0];
    cp.direct[1] = 1.0f - totalWeight[1];
    cp.direct[2] = 1.0f - totalWeight[2];
    if (plan.size() > 0) { cp.w0[0] = plan[0].weight[0]; cp.w0[1] = plan[0].weight[1]; cp.w0[2] = plan[0].weight[2]; }
    if (plan.size() > 1) { cp.w1[0] = plan[1].weight[0]; cp.w1[1] = plan[1].weight[1]; cp.w1[2] = plan[1].weight[2]; }
    if (plan.size() > 2) { cp.w2[0] = plan[2].weight[0]; cp.w2[1] = plan[2].weight[1]; cp.w2[2] = plan[2].weight[2]; }
    if (plan.size() > 3) { cp.w3[0] = plan[3].weight[0]; cp.w3[1] = plan[3].weight[1]; cp.w3[2] = plan[3].weight[2]; }
    ctx->UpdateSubresource(st.cb96.Get(), 0, nullptr, &cp, 0, 0);
    {
        ID3D11Buffer* cb = st.cb96.Get();
        ID3D11ShaderResourceView* srvs[4] = {
            scaleTex[0].srv.Get(), scaleTex[1].srv.Get(), scaleTex[2].srv.Get(), scaleTex[3].srv.Get()
        };
        ID3D11SamplerState* samp = st.linearSampler.Get();
        ctx->CSSetShader(st.diffCompCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 4, srvs);
        ctx->CSSetSamplers(0, 1, &samp);
        ctx->CSSetUnorderedAccessViews(0, 1, &linUav, nullptr);
        dispatch2D(ctx, w, h);
        unbindAll(ctx);
    }

    return SUCCEEDED(dev->GetDeviceRemovedReason()) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
}

int32_t runFilmD3d11Impl(
    const rawlab_analog_d3d11_view_v1* view,
    const rawlab_analog_film_exec_v1* exec
) {
    if (!view || view->struct_size != sizeof(rawlab_analog_d3d11_view_v1) ||
        !view->d3d_device || !view->d3d_context || !view->linear_in_srv || !view->output_uav ||
        view->width <= 0 || view->height <= 0 ||
        !exec || exec->struct_size < RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE || !exec->params_json) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    if (view->width > kMaxD3d11AnalogTexDim || view->height > kMaxD3d11AnalogTexDim) {
        return RAWLAB_ANALOG_UNAVAILABLE;
    }
    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;

    ParsedFilmParams p{};
    if (!parseFilmParams(*exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled) {
        auto* dev = static_cast<ID3D11Device*>(view->d3d_device);
        auto* ctx = static_cast<ID3D11DeviceContext*>(view->d3d_context);
        auto* linSrv = static_cast<ID3D11ShaderResourceView*>(view->linear_in_srv);
        auto* outUav = static_cast<ID3D11UnorderedAccessView*>(view->output_uav);
        auto& st = d3dState();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (!st.ensureReadyLocked(dev)) return RAWLAB_ANALOG_UNAVAILABLE;

        FilmFinishCB fin{};
        fin.u0[0] = static_cast<uint32_t>(view->width);
        fin.u0[1] = static_cast<uint32_t>(view->height);
        fin.u1[2] = exec->is_display_input ? 1u : 0u;
        fin.f0[3] = 0.0f;
        ctx->UpdateSubresource(st.cb176.Get(), 0, nullptr, &fin, 0, 0);
        ID3D11Buffer* cb = st.cb176.Get();
        ID3D11ShaderResourceView* srvs[8] = {
            linSrv, st.dummyTex2D.srv.Get(),
            st.dummyTex3D.srv.Get(), st.dummyTex3D.srv.Get(), st.dummyTex3D.srv.Get(),
            st.dummyTex3D.srv.Get(), st.dummyTex3D.srv.Get(), st.autoGainSrv.Get()
        };
        ctx->CSSetShader(st.filmFinishCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 8, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, &outUav, nullptr);
        dispatch2D(ctx, view->width, view->height);
        unbindAll(ctx);
        return SUCCEEDED(dev->GetDeviceRemovedReason()) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
    }

    const StockEntry* stock = store->findStock(p.stockName);
    if (!stock || stock->lutIndex >= store->stockLuts.size()) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const int32_t gate = checkFilmExport(exec->purpose, *stock, p.usesProAdvanced());
    if (gate != RAWLAB_ANALOG_OK) return gate;

    const Lut3DData& stockLut = store->stockLuts[stock->lutIndex];
    const bool useNegScan = (p.outputMode == FilmOutputMode::NegativeScan);
    const Lut3DData* printLut = nullptr;
    if (!useNegScan && p.printName != "none") {
        const std::string resolvedPrint = (p.printName == "auto" || p.printName.empty())
            ? stock->defaultPrint : p.printName;
        printLut = store->findPrint(resolvedPrint);
        if (!printLut) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    const bool isV4 = store->filmPackVersion >= 4u;
    const Lut3DData* vibLut = (!isV4 && p.labVibrance != 0.0f) ? store->findLab(p.labVibrance > 0.0f ? "vibrance" : "devibrance") : nullptr;
    const Lut3DData* denLut = (!isV4 && p.labDensity != 0.0f) ? store->findLab(p.labDensity > 0.0f ? "density_add_V2" : "density_subtract") : nullptr;
    const Lut3DData* sepLut = (!isV4 && p.labSeparation != 0.0f) ? store->findLab(p.labSeparation > 0.0f ? "separation_add" : "separation_subtract") : nullptr;

    auto* dev = static_cast<ID3D11Device*>(view->d3d_device);
    auto* ctx = static_cast<ID3D11DeviceContext*>(view->d3d_context);
    auto* linSrv = static_cast<ID3D11ShaderResourceView*>(view->linear_in_srv);
    auto* outUav = static_cast<ID3D11UnorderedAccessView*>(view->output_uav);

    auto& st = d3dState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.ensureReadyLocked(dev)) return RAWLAB_ANALOG_UNAVAILABLE;

    ID3D11ShaderResourceView* stockSrv = st.getOrUploadLut3DLocked(&stockLut);
    ID3D11ShaderResourceView* c2cSrv = (!isV4 && stock->useCctToCineon) ? st.getOrUploadLut3DLocked(&store->cctToCineon) : st.dummyTex3D.srv.Get();
    ID3D11ShaderResourceView* vibSrv = vibLut ? st.getOrUploadLut3DLocked(vibLut) : st.dummyTex3D.srv.Get();
    ID3D11ShaderResourceView* denSrv = denLut ? st.getOrUploadLut3DLocked(denLut) : st.dummyTex3D.srv.Get();
    ID3D11ShaderResourceView* sepSrv = sepLut ? st.getOrUploadLut3DLocked(sepLut) : st.dummyTex3D.srv.Get();
    ID3D11ShaderResourceView* printSrv = printLut ? st.getOrUploadLut3DLocked(printLut) : st.dummyTex3D.srv.Get();
    ID3D11ShaderResourceView* rec709Srv = (!isV4 && printLut) ? st.getOrUploadLut3DLocked(&store->colorspaceRec709) : st.dummyTex3D.srv.Get();
    if (!stockSrv || !c2cSrv || !vibSrv || !denSrv || !sepSrv || !printSrv || !rec709Srv) {
        return RAWLAB_ANALOG_OUT_OF_MEMORY;
    }

    const int w = view->width;
    const int h = view->height;
    const int fullW = view->full_width > 0 ? view->full_width : w;
    const int fullH = view->full_height > 0 ? view->full_height : h;
    const ViewFrame frame = viewFrame(*view);
    const float renderShort = std::min(frame.frameWidth, frame.frameHeight);
    const float frameMaxPx = std::max(frame.frameWidth, frame.frameHeight);
    const StockExtData* stockExt = store->findStockExt(*stock);
    const FilmSpatialGrainParams sp = buildFilmSpatialGrainParams(*store, *stock, stockExt, p, renderShort);
    const UvExposureTable* uvTable = sp.hasUvTable ? &store->uvTables[sp.uvTableIndex] : nullptr;
    ID3D11ShaderResourceView* uvSrv = st.getOrUploadUvTableLocked(uvTable);
    if (!uvSrv) return RAWLAB_ANALOG_OUT_OF_MEMORY;

    const bool runAcutance = p.acutanceEnabled && p.acutanceAmount > 1e-4f;
    const bool needThirdTex = sp.mtfActive || sp.halActive || sp.dirActive || runAcutance;

    // Strictly bounded <= 3 full-size float4 (RGBA32F) intermediate textures.
    int fullResTexCount = 0;
    Tex2D texA, texB, texC;
    if (!makeFloat4Tex2D(dev, w, h, texA, fullResTexCount) ||
        !makeFloat4Tex2D(dev, w, h, texB, fullResTexCount) ||
        (needThirdTex && !makeFloat4Tex2D(dev, w, h, texC, fullResTexCount)) ||
        fullResTexCount > 3) {
        return RAWLAB_ANALOG_OUT_OF_MEMORY;
    }
    lastFilmFullResTexCountStorage().store(fullResTexCount, std::memory_order_relaxed);

    const int halfW = std::max(1, (w + 1) / 2);
    const int halfH = std::max(1, (h + 1) / 2);
    const bool needHalfScratch = sp.dirActive || (runAcutance && p.acutanceRinging > 1e-4f);
    Tex2D half0, half1;
    if (needHalfScratch && (!makeTex2D(dev, halfW, halfH, half0) || !makeTex2D(dev, halfW, halfH, half1))) {
        return RAWLAB_ANALOG_OUT_OF_MEMORY;
    }

    // Pass 1: exposure prep (192x192 u'v' spectral table + D65 neutral anchor + RAW shooting WB) -> texA
    FilmPrepCB fp{};
    fp.u0[0] = static_cast<uint32_t>(w);
    fp.u0[1] = static_cast<uint32_t>(h);
    fp.u0[2] = sp.hasUvTable ? 1u : 0u;
    fp.u0[3] = uvTable ? static_cast<uint32_t>(uvTable->gridN) : 0u;
    fp.f0[0] = sp.expScale;
    fp.f0[1] = sp.rawWbGain[0];
    fp.f0[2] = sp.rawWbGain[1];
    fp.f0[3] = sp.rawWbGain[2];
    ctx->UpdateSubresource(st.cb32.Get(), 0, nullptr, &fp, 0, 0);
    {
        ID3D11Buffer* cb = st.cb32.Get();
        ID3D11ShaderResourceView* srvs[2] = {linSrv, uvSrv};
        ID3D11UnorderedAccessView* u0 = texA.uav.Get();
        ctx->CSSetShader(st.filmPrepCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 2, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
        dispatch2D(ctx, w, h);
        unbindAll(ctx);
    }

    // Pass 1B: per-layer exponential optical MTF (texA -> texC -> texB, swap texA<->texB)
    if (sp.mtfActive) {
        const MtfBlurCB mp = makeMtfBlurCB(w, h, sp.mtfSigmaPx, sp.mtfStrength);
        ctx->UpdateSubresource(st.cb304.Get(), 0, nullptr, &mp, 0, 0);
        ID3D11Buffer* cb = st.cb304.Get();

        ID3D11ShaderResourceView* s0 = texA.srv.Get();
        ID3D11UnorderedAccessView* u0 = texC.uav.Get();
        ctx->CSSetShader(st.mtfBlurHCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 1, &s0);
        ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
        dispatch2D(ctx, w, h);
        unbindAll(ctx);

        ID3D11ShaderResourceView* srvs[2] = {texC.srv.Get(), texA.srv.Get()};
        ID3D11UnorderedAccessView* u1 = texB.uav.Get();
        ctx->CSSetShader(st.mtfBlurVCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 2, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, &u1, nullptr);
        dispatch2D(ctx, w, h);
        unbindAll(ctx);

        std::swap(texA, texB);
    }

    // Pass 2: scene-linear multi-scale halation on <=2048px unified spatial canvas (texA -> canvasTex -> texC, swap texA<->texC)
    if (sp.halActive) {
        const int div = halationCanvasDivisor(frameMaxPx, w, h);
        const int cw = (w + div - 1) / div;
        const int ch = (h + div - 1) / div;
        lastHalationCanvasMaxDimStorage().store(std::max(cw, ch), std::memory_order_relaxed);
        Tex2D canvasTex;
        if (!makeTex2D(dev, cw, ch, canvasTex)) return RAWLAB_ANALOG_OUT_OF_MEMORY;

        FilmPierceCanvasCB pp{};
        pp.u0[0] = static_cast<uint32_t>(w);
        pp.u0[1] = static_cast<uint32_t>(h);
        pp.u0[2] = static_cast<uint32_t>(cw);
        pp.u0[3] = static_cast<uint32_t>(ch);
        pp.u1[0] = static_cast<uint32_t>(div);
        pp.f0[0] = 0.18f * std::exp2(p.halThresholdEv);
        pp.f0[1] = 0.5f * pp.f0[0];
        ctx->UpdateSubresource(st.cb48.Get(), 0, nullptr, &pp, 0, 0);
        {
            ID3D11Buffer* cb = st.cb48.Get();
            ID3D11ShaderResourceView* s0 = texA.srv.Get();
            ID3D11UnorderedAccessView* u0 = canvasTex.uav.Get();
            ctx->CSSetShader(st.pierceCanvasCs.Get(), nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &cb);
            ctx->CSSetShaderResources(0, 1, &s0);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            dispatch2D(ctx, cw, ch);
            unbindAll(ctx);
        }

        std::vector<Tex2D> canvasMips;
        if (!buildDownsampleMips(dev, ctx, st, canvasTex, 6, EdgeMode::Repeated, canvasMips)) {
            return RAWLAB_ANALOG_OUT_OF_MEMORY;
        }
        const float boxVarFull = (div > 1) ? static_cast<float>(div * div - 1) / 12.0f : 0.0f;

        auto blurHalScale = [&](float sigmaPx, Tex2D& dst, float outUvSB[4]) -> bool {
            int level = 0;
            while (level + 1 < static_cast<int>(canvasMips.size()) &&
                   (sigmaPx / static_cast<float>(div << level)) > 4.0f) {
                ++level;
            }
            const float mipScale = 1.0f / static_cast<float>(div << level);
            const float scaledSigma = sigmaPx * mipScale;
            const float effSigma = std::sqrt(std::max(0.16f, scaledSigma * scaledSigma - boxVarFull * mipScale * mipScale));
            const Tex2D& srcMip = canvasMips[static_cast<size_t>(level)];
            halationMipUvTransform(div, level, srcMip.width, srcMip.height, outUvSB);
            return runSeparableBlur(dev, ctx, st, srcMip, effSigma, EdgeMode::Repeated, dst);
        };

        HalCompCB hc{};
        hc.u0[0] = static_cast<uint32_t>(w);
        hc.u0[1] = static_cast<uint32_t>(h);
        hc.redW[0] = sp.halWeightsR[0];
        hc.redW[1] = sp.halWeightsR[1];
        hc.redW[2] = sp.halWeightsR[2];
        hc.redW[3] = sp.halAmount;
        hc.greenW[0] = sp.halWeightsG[0];
        hc.greenW[1] = sp.halWeightsG[1];
        hc.greenW[2] = sp.halWeightsG[2];
        hc.greenW[3] = sp.halBlueLeak;

        std::array<Tex2D, 3> redTex{}, greenTex{};
        for (int k = 0; k < 3; ++k) {
            if (!blurHalScale(sp.halSigmaPx[k], redTex[k], hc.uvR[k]) ||
                !blurHalScale(sp.halSigmaPx[k] * sp.halSigmaGMul, greenTex[k], hc.uvG[k])) {
                return RAWLAB_ANALOG_OUT_OF_MEMORY;
            }
        }

        ctx->UpdateSubresource(st.cb176.Get(), 0, nullptr, &hc, 0, 0);
        {
            ID3D11Buffer* cb = st.cb176.Get();
            ID3D11ShaderResourceView* srvs[7] = {
                texA.srv.Get(),
                redTex[0].srv.Get(), redTex[1].srv.Get(), redTex[2].srv.Get(),
                greenTex[0].srv.Get(), greenTex[1].srv.Get(), greenTex[2].srv.Get()
            };
            ID3D11SamplerState* samp = st.linearSampler.Get();
            ID3D11UnorderedAccessView* u0 = texC.uav.Get();
            ctx->CSSetShader(st.halCompCs.Get(), nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &cb);
            ctx->CSSetShaderResources(0, 7, srvs);
            ctx->CSSetSamplers(0, 1, &samp);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            dispatch2D(ctx, w, h);
            unbindAll(ctx);
        }
        std::swap(texA, texC);
    }

    // Pass 3: Stock 33^3 tetrahedral LUT + cct_to_cineon + 3-way coupled PCG3D grain (texA -> texB)
    StockGrainCB sg{};
    sg.u0[0] = static_cast<uint32_t>(w);
    sg.u0[1] = static_cast<uint32_t>(h);
    sg.u0[2] = (stock->useCctToCineon ? 1u : 0u) | (isV4 ? 2u : 0u);
    sg.u0[3] = sp.runGrain ? 1u : 0u;
    sg.u1[0] = stock->isReversal ? 1u : 0u;
    sg.u1[1] = stock->isMonochrome ? 1u : 0u;
    sg.u1[2] = p.grainSeed;
    sg.u1[3] = p.grainSeed ^ 0x27D4EB2Du;
    sg.u2[0] = sp.hasExtGrainCurves ? 1u : 0u;
    sg.f0[0] = sp.stockExpScale;
    sg.f4[0] = frame.originX;
    sg.f4[1] = frame.stepX;
    sg.f4[2] = frame.denomX;
    sg.f5[0] = frame.originY;
    sg.f5[1] = frame.stepY;
    sg.f5[2] = frame.denomY;
    if (sp.runGrain) {
        const float fullShort = static_cast<float>(std::min(fullW, fullH));
        sg.f0[1] = static_cast<float>(fullW) / std::max(1.0f, fullShort);
        sg.f0[2] = static_cast<float>(fullH) / std::max(1.0f, fullShort);
        sg.f0[3] = sp.grainsPerShort;
        sg.f1[0] = sp.fineNyquist;
        sg.f1[1] = sp.clumpNyquist;
        sg.f1[2] = sp.subPixelClumpBoost;
        sg.f1[3] = sp.ampBase;
        sg.f2[0] = sp.baseClump;
        sg.f2[1] = sp.baseChroma;
        sg.f2[2] = p.grainExposureCoupling;
        sg.f3[0] = sp.chMul[0];
        sg.f3[1] = sp.chMul[1];
        sg.f3[2] = sp.chMul[2];
        if (sp.hasExtGrainCurves) {
            for (int c = 0; c < 3; ++c) {
                for (int k = 0; k < 16; ++k) {
                    sg.grainCurves[c * 16 + k] = sp.grainCurvesRgb[c][k];
                }
            }
        }
    }
    ctx->UpdateSubresource(st.cb336.Get(), 0, nullptr, &sg, 0, 0);
    {
        ID3D11Buffer* cb = st.cb336.Get();
        ID3D11ShaderResourceView* srvs[3] = {texA.srv.Get(), stockSrv, c2cSrv};
        ID3D11UnorderedAccessView* u0 = texB.uav.Get();
        ctx->CSSetShader(st.stockGrainCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 3, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
        dispatch2D(ctx, w, h);
        unbindAll(ctx);
    }

    // Pass 3B: Half-resolution 2-pass DIR adjacency inhibition (texB -> half0/1 -> texC -> half0/1 -> texA, swap texB<->texA)
    if (sp.dirActive && w > 1 && h > 1) {
        const float wCross = 0.35f * (sp.dirInterlayer[1] + sp.dirInterlayer[2]);
        if (!runDownsampleOnce(dev, ctx, st, texB, half0, EdgeMode::Repeated)) return RAWLAB_ANALOG_OUT_OF_MEMORY;
        runSeparableBlurWithScratch(ctx, st, half0, half1, half0, sp.dirHalfSigmaPx, EdgeMode::Repeated);
        {
            DirStepCB dp{};
            dp.u0[0] = static_cast<uint32_t>(w);
            dp.u0[1] = static_cast<uint32_t>(h);
            dp.f0[0] = sp.dirStrength;
            dp.f0[1] = sp.dirInterlayer[0];
            dp.f0[2] = wCross;
            dp.f0[3] = 0.0f;
            ctx->UpdateSubresource(st.cb32.Get(), 0, nullptr, &dp, 0, 0);
            ID3D11Buffer* cb = st.cb32.Get();
            ID3D11ShaderResourceView* srvs[3] = {texB.srv.Get(), texB.srv.Get(), half0.srv.Get()};
            ID3D11SamplerState* samp = st.linearSampler.Get();
            ID3D11UnorderedAccessView* u0 = texC.uav.Get();
            ctx->CSSetShader(st.dirStepCs.Get(), nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &cb);
            ctx->CSSetShaderResources(0, 3, srvs);
            ctx->CSSetSamplers(0, 1, &samp);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            dispatch2D(ctx, w, h);
            unbindAll(ctx);
        }
        if (!runDownsampleOnce(dev, ctx, st, texC, half0, EdgeMode::Repeated)) return RAWLAB_ANALOG_OUT_OF_MEMORY;
        runSeparableBlurWithScratch(ctx, st, half0, half1, half0, std::max(0.5f, sp.dirHalfSigmaPx * 0.7f), EdgeMode::Repeated);
        {
            DirStepCB dp{};
            dp.u0[0] = static_cast<uint32_t>(w);
            dp.u0[1] = static_cast<uint32_t>(h);
            dp.f0[0] = sp.dirStrength;
            dp.f0[1] = sp.dirInterlayer[0];
            dp.f0[2] = wCross;
            dp.f0[3] = 0.5f;
            ctx->UpdateSubresource(st.cb32.Get(), 0, nullptr, &dp, 0, 0);
            ID3D11Buffer* cb = st.cb32.Get();
            ID3D11ShaderResourceView* srvs[3] = {texB.srv.Get(), texC.srv.Get(), half0.srv.Get()};
            ID3D11SamplerState* samp = st.linearSampler.Get();
            ID3D11UnorderedAccessView* u0 = texA.uav.Get();
            ctx->CSSetShader(st.dirStepCs.Get(), nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &cb);
            ctx->CSSetShaderResources(0, 3, srvs);
            ctx->CSSetSamplers(0, 1, &samp);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            dispatch2D(ctx, w, h);
            unbindAll(ctx);
        }
        std::swap(texB, texA);
    }

    // Pass 4: optional chemical acutance in density domain reusing texA & texC (<=3 full-res RGBA32F)
    if (runAcutance) {
        runSeparableBlurWithScratch(ctx, st, texB, texC, texA, std::max(0.4f, p.acutanceRadius), EdgeMode::Repeated);
        AcutanceCB ap{};
        ap.u0[0] = static_cast<uint32_t>(w);
        ap.u0[1] = static_cast<uint32_t>(h);
        ap.f0[0] = p.acutanceAmount;
        ap.f0[1] = p.acutanceRinging;
        ctx->UpdateSubresource(st.cb32.Get(), 0, nullptr, &ap, 0, 0);
        {
            ID3D11Buffer* cb = st.cb32.Get();
            ID3D11ShaderResourceView* srvs[2] = {texB.srv.Get(), texA.srv.Get()};
            ID3D11UnorderedAccessView* u0 = texC.uav.Get();
            ctx->CSSetShader(st.acutanceSubCs.Get(), nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &cb);
            ctx->CSSetShaderResources(0, 2, srvs);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            dispatch2D(ctx, w, h);
            unbindAll(ctx);
        }
        ID3D11ShaderResourceView* hiBlurSrv = st.dummyTex2D.srv.Get();
        if (p.acutanceRinging > 1e-4f) {
            if (w > 1 && h > 1) {
                if (!runDownsampleOnce(dev, ctx, st, texC, half0, EdgeMode::Repeated)) return RAWLAB_ANALOG_OUT_OF_MEMORY;
                runSeparableBlurWithScratch(ctx, st, half0, half1, half0, std::max(0.4f, p.acutanceRadius), EdgeMode::Repeated);
                hiBlurSrv = half0.srv.Get();
            } else {
                hiBlurSrv = texC.srv.Get();
            }
        }
        {
            ID3D11Buffer* cb = st.cb32.Get();
            ID3D11ShaderResourceView* srvs[3] = {texB.srv.Get(), texC.srv.Get(), hiBlurSrv};
            ID3D11SamplerState* samp = st.linearSampler.Get();
            ID3D11UnorderedAccessView* u0 = texA.uav.Get();
            ctx->CSSetShader(st.acutanceApplyCs.Get(), nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &cb);
            ctx->CSSetShaderResources(0, 3, srvs);
            ctx->CSSetSamplers(0, 1, &samp);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            dispatch2D(ctx, w, h);
            unbindAll(ctx);
        }
        std::swap(texB, texA);
    }
    const Tex2D& finalDensityTex = texB;

    // Pass 4.5: optional Negative Scan smaller_cast Auto-WB (16x16 grid reduction, decoupled from Exp/CMY)
    NegativeScanKernelParams scanKernel{};
    if (useNegScan) {
        scanKernel = buildNegativeScanKernelParams(*stock, stockExt, &stockLut, &store->cctToCineon, p.negativeScan);
        if (scanKernel.autoWbSmallerCast && !scanKernel.isMonochrome) {
            ScanAutoWbCB awp{};
            awp.u0[0] = static_cast<uint32_t>(w);
            awp.u0[1] = static_cast<uint32_t>(h);
            awp.u0[2] = isV4 ? 1u : 0u;
            awp.u0[3] = scanKernel.isMonochrome ? 1u : 0u;
            for (int j = 0; j < 4; ++j) {
                awp.scanRow0[j] = scanKernel.scanRow0[j];
                awp.scanRow1[j] = scanKernel.scanRow1[j];
                awp.scanRow2[j] = scanKernel.scanRow2[j];
            }
            for (int j = 0; j < 3; ++j) {
                awp.invGammaHi_pad[j] = scanKernel.invGammaHiContrast[j];
                awp.invGammaSh_pad[j] = scanKernel.invGammaShContrast[j];
                awp.blackFloor_pad[j] = scanKernel.blackFloorRgb[j];
                awp.scanGain_pad[j] = scanKernel.autoWbScanGainRgb[j];
            }
            awp.labParams[0] = isV4 ? p.labVibrance : 0.0f;
            awp.labParams[1] = isV4 ? p.labDensity : 0.0f;
            awp.labParams[2] = isV4 ? p.labSeparation : 0.0f;
            ctx->UpdateSubresource(st.cb144.Get(), 0, nullptr, &awp, 0, 0);
            ID3D11Buffer* cb = st.cb144.Get();
            ID3D11ShaderResourceView* s0 = finalDensityTex.srv.Get();
            ID3D11UnorderedAccessView* u0 = st.autoGainUav.Get();
            ctx->CSSetShader(st.scanAutoWbCs.Get(), nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &cb);
            ctx->CSSetShaderResources(0, 1, &s0);
            ctx->CSSetUnorderedAccessViews(0, 1, &u0, nullptr);
            ctx->Dispatch(1, 1, 1);
            unbindAll(ctx);
        }
    }

    // Pass 5: Lab + Print/NegativeScan + Rec.709 + Neutral strength blend -> outUav
    FilmFinishCB fin{};
    fin.u0[0] = static_cast<uint32_t>(w);
    fin.u0[1] = static_cast<uint32_t>(h);
    fin.u0[2] = vibLut ? 1u : 0u;
    fin.u0[3] = denLut ? 1u : 0u;
    fin.u1[0] = sepLut ? 1u : 0u;
    fin.u1[1] = printLut ? 1u : 0u;
    fin.u1[2] = (exec->is_display_input ? 1u : 0u) | (isV4 ? 2u : 0u) |
                ((isV4 && (store->filmPackFlags & 1u) != 0u) ? 4u : 0u);
    fin.u1[3] = useNegScan ? 1u : 0u;
    fin.u2[0] = (useNegScan && scanKernel.autoWbSmallerCast && !scanKernel.isMonochrome) ? 1u : 0u;
    fin.u2[1] = stock->isMonochrome ? 1u : 0u;
    fin.f0[0] = isV4 ? p.labVibrance : std::abs(p.labVibrance);
    fin.f0[1] = isV4 ? p.labDensity : std::abs(p.labDensity);
    fin.f0[2] = isV4 ? p.labSeparation : std::abs(p.labSeparation);
    fin.f0[3] = p.strength;
    for (int j = 0; j < 4; ++j) {
        fin.scanRow0[j] = scanKernel.scanRow0[j];
        fin.scanRow1[j] = scanKernel.scanRow1[j];
        fin.scanRow2[j] = scanKernel.scanRow2[j];
    }
    for (int j = 0; j < 3; ++j) {
        fin.invGammaHi_pad[j] = scanKernel.invGammaHiContrast[j];
        fin.invGammaSh_pad[j] = scanKernel.invGammaShContrast[j];
        fin.blackFloor_pad[j] = scanKernel.blackFloorRgb[j];
        fin.scanGain_pad[j] = scanKernel.scanGainRgb[j];
    }
    ctx->UpdateSubresource(st.cb176.Get(), 0, nullptr, &fin, 0, 0);
    {
        ID3D11Buffer* cb = st.cb176.Get();
        ID3D11ShaderResourceView* srvs[8] = {
            linSrv, finalDensityTex.srv.Get(), vibSrv, denSrv, sepSrv, printSrv, rec709Srv, st.autoGainSrv.Get()
        };
        ctx->CSSetShader(st.filmFinishCs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 8, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, &outUav, nullptr);
        dispatch2D(ctx, w, h);
        unbindAll(ctx);
    }

    return SUCCEEDED(dev->GetDeviceRemovedReason()) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
}

void trimD3d11AnalogMemory() noexcept {
    auto& st = d3dState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.clearCachesLocked();
}

void releaseD3d11AnalogDevice(void* d3dDevice) noexcept {
    auto& st = d3dState();
    std::lock_guard<std::mutex> lock(st.mutex);
    // Shaders, constant buffers, textures and LUTs all belong to the one cached device, and the cache holds a
    // reference to it; drop them only when that is the device being released.
    if (st.device && st.device.Get() == static_cast<ID3D11Device*>(d3dDevice)) st.resetAllLocked();
}

void* d3d11AnalogCachedDevice() noexcept {
    auto& st = d3dState();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.device.Get();
}

} // namespace rawlab::analog

#endif
