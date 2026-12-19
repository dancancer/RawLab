#include "gpu/d3d11_photo.h"
#include "domain/gpu_plan/chroma_guided_strips.h"
#include "gpu/d3d11_photo_shader.h"
#include "base/image_stats.h"
#include "gpu/photo_color_science_shader.h"
#include "domain/recipe/analog_internal.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/color/photo_calibration.h"
#include "domain/effects/photo_defringe.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/color/photo_lut.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/effects/chroma_denoise.h"
#include "base/processing_cancellation.h"
#include "gpu/compute_denoise.h"
#include "gpu/compute_denoise_shader.h"
#include "gpu/denoise.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "gpu/d3d11_allocator.h"
#include "gpu/d3d11_recovery.h"
#include "gpu/d3d11_shader_cache.h"
#include "gpu/photo_bands.h"
#include "gpu/photo_film_optics_shader.h"
#include "gpu/photo_spot_heal_shader.h"
#include "gpu/photo_local_masks_shader.h"
#include "gpu/photo_tone_curve_shader.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_3.h>
#include "gpu/dxgi_adapter_policy.h"
#include "base/simulated_vram.h"
#include <wrl/client.h>
#ifdef RGB
#undef RGB
#endif
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>
#include <type_traits>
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
bool checkedPixelCount(uint32_t w, uint32_t h, size_t* outCount) noexcept {
    if (w == 0 || h == 0) return false;
    const uint64_t p = uint64_t(w) * uint64_t(h);
    if (p > uint64_t(std::numeric_limits<uint32_t>::max())) return false;
    if (outCount) *outCount = static_cast<size_t>(p);
    return true;
}
inline uint64_t fnvHashAppend(uint64_t h, const void* data, size_t bytes) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < bytes; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}
template <typename T>
inline uint64_t fnvHashVal(uint64_t h, const T& value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    return fnvHashAppend(h, &value, sizeof(T));
}
void fillChromaGaussianHalfWeights(float sigma, int radius, float weights[7][4]) noexcept {
    for (int i = 0; i < 7; ++i)
        for (int j = 0; j < 4; ++j) weights[i][j] = 0.0f;
    double sum = 1.0;
    double raw[28]{};
    raw[0] = 1.0;
    const double invTwoVar = 0.5 / (static_cast<double>(sigma) * static_cast<double>(sigma));
    for (int k = 1; k <= radius; ++k) {
        const double w = std::exp(-static_cast<double>(k * k) * invTwoVar);
        raw[k] = w;
        sum += 2.0 * w;
    }
    const double invSum = 1.0 / sum;
    for (int k = 0; k <= radius; ++k) {
        weights[k >> 2][k & 3] = static_cast<float>(raw[k] * invSum);
    }
}
struct D3DGeomCanvas {
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    D3DGeometryGpuParams params{};
};
D3DGeomCanvas buildD3DGeomCanvas(uint32_t srcW, uint32_t srcH, const GeometryOptions& opt) noexcept {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    const int rotW = (opt.quarter_turns % 2) ? static_cast<int>(srcH) : static_cast<int>(srcW);
    const int rotH = (opt.quarter_turns % 2) ? static_cast<int>(srcW) : static_cast<int>(srcH);
    const double cosine = std::cos(static_cast<double>(opt.straighten_degrees) * kRad);
    const double sine = std::sin(static_cast<double>(opt.straighten_degrees) * kRad);
    const double absSin = std::abs(sine);
    const double perspScale = 1.0 / (1.0 + 0.25 * std::abs(opt.perspective_horizontal) +
        0.25 * std::abs(opt.perspective_vertical));
    const double w = std::max(1, static_cast<int>(std::floor(rotW * perspScale)));
    const double h = std::max(1, static_cast<int>(std::floor(rotH * perspScale)));
    const double scale = std::min(w / (w * cosine + h * absSin), h / (w * absSin + h * cosine));
    const int cw = std::max(1, static_cast<int>(std::floor(w * scale)));
    const int ch = std::max(1, static_cast<int>(std::floor(h * scale)));
    const int left = static_cast<int>(std::floor(static_cast<double>(opt.crop_x) * cw));
    const int top = static_cast<int>(std::floor(static_cast<double>(opt.crop_y) * ch));
    const int right = std::min(cw, std::max(left + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_x) + opt.crop_width) * cw))));
    const int bottom = std::min(ch, std::max(top + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_y) + opt.crop_height) * ch))));

    D3DGeomCanvas res;
    res.outWidth = static_cast<uint32_t>(right - left);
    res.outHeight = static_cast<uint32_t>(bottom - top);
    res.params.srcWidth = srcW;
    res.params.srcHeight = srcH;
    res.params.outWidth = res.outWidth;
    res.params.outHeight = res.outHeight;
    res.params.canvasLeft = left;
    res.params.canvasTop = top;
    res.params.canvasWidth = cw;
    res.params.canvasHeight = ch;
    res.params.rotatedWidth = rotW;
    res.params.rotatedHeight = rotH;
    res.params.quarterTurns = static_cast<uint32_t>(opt.quarter_turns);
    res.params.flipH = opt.flip_horizontal ? 1u : 0u;
    res.params.flipV = opt.flip_vertical ? 1u : 0u;
    res.params.linearExact = (opt.straighten_degrees == 0.0f &&
        opt.perspective_horizontal == 0.0f && opt.perspective_vertical == 0.0f) ? 1u : 0u;
    res.params.cosHi = static_cast<float>(cosine);
    res.params.cosLo = static_cast<float>(cosine - static_cast<double>(res.params.cosHi));
    res.params.sinHi = static_cast<float>(sine);
    res.params.sinLo = static_cast<float>(sine - static_cast<double>(res.params.sinHi));
    res.params.perspH = opt.perspective_horizontal;
    res.params.perspV = opt.perspective_vertical;
    return res;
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
struct alignas(16) D3DSurfaceParams {
    uint32_t width;
    uint32_t height;
    uint32_t includeClipping;
    uint32_t dispatchGroupsX;
};
static_assert(sizeof(D3DSurfaceParams) == 16);
}
struct D3D11PhotoRenderer::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> shader, spatialShader, filterRgbShader, filterProxyShader;
    ComPtr<ID3D11ComputeShader> spotHealShader;
    ComPtr<ID3D11ComputeShader> basicFieldShader, geometryShader, outputSharpenShader, quantizeTpdfShader;
    ComPtr<ID3D11ComputeShader> atmoAnalysisShader, atmoMinHShader, atmoMinVShader, atmoDarkHistShader;
    ComPtr<ID3D11ComputeShader> atmoFindThreshShader, atmoSumPartialsShader, atmoFinalizeAirShader;
    ComPtr<ID3D11ComputeShader> atmoNormDarkShader, atmoTransShader, atmoBox4HShader, atmoBox4VShader;
    ComPtr<ID3D11ComputeShader> atmoBox4HVecShader, atmoBox4VPackShader, atmoBox1HShader, atmoBox1VShader;
    ComPtr<ID3D11ComputeShader> atmoSelfCoeffShader, atmoSelfVCoeffShader, atmoPackClarityShader;
    ComPtr<ID3D11ComputeShader> chromaRgbToLabShader, chromaLabToRgbShader, chromaEstimatePatchShader;
    ComPtr<ID3D11ComputeShader> chromaBuildProfileShader, chromaExtractBlurHShader, chromaBlurHShader;
    ComPtr<ID3D11ComputeShader> chromaBlurVShader, chromaGuideProdShader, chromaGuideMeanRowsShader;
    ComPtr<ID3D11ComputeShader> chromaGuideMeanColsShader, chromaGuideCoeffShader, chromaGuideReconstructShader;
    ComPtr<ID3D11ComputeShader> chromaGaussHShader, chromaGaussVSubShader, chromaHighPassShader;
    ComPtr<ID3D11ComputeShader> chromaFineUpdateShader, chromaCoarseDsShader, chromaCoarseUsShader;
    ComPtr<ID3D11ComputeShader> chromaCoarseFinalizeShader;
    ComPtr<ID3D11ComputeShader> localMasksExecuteShader, localMasksSampleAnchorsShader;
    ComPtr<ID3D11VertexShader> surfaceVs;
    ComPtr<ID3D11PixelShader> surfacePs;
    ComPtr<ID3D11ComputeShader> surfaceStatsCs;
    ComPtr<ID3D11RasterizerState> surfaceRasterizer;
    ComPtr<ID3D11Buffer> constants, dcpConstants, colorScienceConstants, spatialConstants, filterConstants;
    ComPtr<ID3D11Buffer> basicFieldConstants, atmoConstants, chromaConstants, geometryConstants, outputPostConstants;
    ComPtr<ID3D11Buffer> surfaceConstants, spotHealConstants, localMaskConstants;
    ComPtr<ID3D11Buffer> staging;
    Buffer source, tileSource, processing[2], resized, geomOut, uint8Out, film, basicField;
    Buffer basicBaseField, basicTmpField, basicScratchField;
    Buffer dcpData, dcpInvalid, spAux1, spAux2, spField;
    Buffer spotHealDesc, spotHealAux;
    uint64_t spotHealGpuKey = 0;
    Buffer localMaskDesc, localMaskWork0, localMaskWork1, localMaskAux;
    uint64_t localMaskDescHash = 0;
    bool localMaskDescNeedsSample = false;
    Buffer filterDummy, filterProxyA, filterProxyTmp, filterProxyCore, filterProxyTail, filterGlowCombined;
    Buffer atmoAnalysis, atmoDark, atmoLuma, atmoTmp1, atmoTmp4A, atmoTmp4B;
    Buffer atmoHist, atmoState, atmoPartials, dehazeField, clarityField;
    Buffer chromaLab, chromaAb, chromaDelta, chromaCand, chromaTmp2, chromaTmp3;
    Buffer chromaScA, chromaScB, chromaGuidedA, chromaGuidedB, chromaPatchWork, chromaTileNoise, chromaProfile;
    Buffer surfaceStatsTotals, surfaceStatsClipDummy, surfaceStatsClipOut;
    LUID adapterLuid{};
    bool hasAdapterLuid = false;
    bool isSoftwareAdapter = false;
    uint64_t revision = 0;
    int sourceWidth = 0, sourceHeight = 0;
    size_t stagingBytes = 0;
    // #933：常驻与否由计划器按总占用判断（planGpuExecution）。设备建好前和 WARP 测试构建用默认预算，
    // 保持“单个缓冲超过一个分带就分带”的旧语义。
    GpuMemoryBudget budget = defaultD3D11MemoryBudget(kPhotoTileBytes);
    GpuExecutionPlan lastPlan{};
    bool lastPlanValid = false;      // 本次渲染已经算出 lastPlan
    uint32_t deviceOomTierMask = 0;  // SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS（#933 G5 回归开关）
    GpuMemoryLedger* ledger = nullptr;
    ComPtr<IDXGIAdapter1> budgetAdapter;  // 建设备用的硬件适配器；WARP 测试构建为空，沿用默认预算

    // 每次渲染和查询前重读 DXGI 额度：同进程的 HDR、DirectML 设备、交换链和其他程序可能在建设备之后
    // 才占用显存，WDDM 超额时静默换页而不报错，只在建设备时读一次会把放不下的配方放成整幅常驻。
    GpuMemoryBudget currentBudget() const noexcept {
        if (!budgetAdapter) return budget;
        D3D11AdapterMemory memory = queryD3D11AdapterMemory(budgetAdapter.Get());
        memory.ledgerLiveBytes = ledger ? ledger->liveDeviceBytes() : 0u;
        return d3d11MemoryBudget(memory, kPhotoTileBytes);
    }
    uint64_t sourceUploads = 0, readbacks = 0;
    bool lastResident = false;
    std::shared_ptr<LUT3D> cachedLut;
    std::shared_ptr<const DcpLook> cachedDcp;
    std::weak_ptr<const BasicToneV3Field> cachedBasicField;
    DcpGpuUniforms currentDcpUniforms{};
    uint64_t basicFieldGpuKey = 0;
    uint64_t dehazeGpuKey = 0;
    uint64_t clarityGpuKey = 0;
    SpatialGpuParams dehazeParamsCache{};
    SpatialGpuParams clarityParamsCache{};
    FilterExecutionContext ownedFilterCtx{};

    ~Impl() {
        if (device) {
            // 只释放引擎里绑在本会话设备上的对象；进程级 trim 会清掉其他会话的缓存。
            analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_D3D11, device.Get());
        }
    }

    void initialize() {
#if defined(RAWLAB_D3D11_TESTING)
        d3d11_test::createDevice(device, context, false);
        budget = defaultD3D11MemoryBudget(kPhotoTileBytes);
#else
        ComPtr<IDXGIFactory1> factory;
        checked(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())));
        std::vector<ComPtr<IDXGIAdapter1>> adapters;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (adapter && SUCCEEDED(adapter->GetDesc1(&desc)) && isHardwareDxgiAdapterDesc(desc))
                adapters.push_back(adapter);
        }
        std::stable_sort(adapters.begin(), adapters.end(), [](const auto& a, const auto& b) {
            DXGI_ADAPTER_DESC1 x{}, y{}; a->GetDesc1(&x); b->GetDesc1(&y);
            return x.DedicatedVideoMemory > y.DedicatedVideoMemory;
        });
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        for (const auto& adapter : adapters) {
            // Hardware adapters only. WARP is never reported as GPU acceleration.
            if (SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context))) {
                budgetAdapter = adapter;
                break;
            }
        }
        if (!device) throw GpuUnavailableError("No Direct3D 11 hardware adapter");
#endif
        ledger = d3d11DeviceLedger(device.Get());
        budget = currentBudget();
        adapterLuid = {};
        hasAdapterLuid = false;
        isSoftwareAdapter = false;
        ComPtr<IDXGIDevice> dxgiDevice;
        if (device && SUCCEEDED(device.As(&dxgiDevice))) {
            ComPtr<IDXGIAdapter> adapter;
            if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
                ComPtr<IDXGIAdapter1> adapter1;
                DXGI_ADAPTER_DESC1 adesc{};
                if (SUCCEEDED(adapter.As(&adapter1)) && adapter1 && SUCCEEDED(adapter1->GetDesc1(&adesc))) {
                    adapterLuid = adesc.AdapterLuid;
                    hasAdapterLuid = true;
                    isSoftwareAdapter = isSoftwareDxgiAdapterDesc(adesc);
                }
            }
        }
        ownedFilterCtx.nativeDevice = device.Get();
        ownedFilterCtx.nativeQueue = context.Get();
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
            checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &outCb));
        };
        createCb(sizeof(Parameters), constants);
        createCb(sizeof(DcpGpuUniforms), dcpConstants);
        createCb(sizeof(ColorScienceGpuParams), colorScienceConstants);
        createCb(sizeof(SpatialGpuParams), spatialConstants);
    }
    void createCbBuffer(UINT size, ComPtr<ID3D11Buffer>& outCb) {
        if (outCb) return;
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = size; desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &outCb));
    }
    void compileShaderEntry(ComPtr<ID3D11ComputeShader>& outShader, const char* name,
                            const std::string& src, const char* entry) {
        if (outShader) return;
        const auto bytecode = compileD3D11Shader(
            name, src, entry, "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
        checked(device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, &outShader));
    }
    // #933 G5 回归开关：计划层级在 SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS 里时，照片缓冲的每次分配（含复用）
    // 都按设备显存不足（E_OUTOFMEMORY）失败，走真实的降级重试路径。
    void simulateDeviceOom() const {
        if (deviceOomTierMask != 0u && lastPlanValid &&
            ((deviceOomTierMask >> static_cast<unsigned>(lastPlan.tier)) & 1u) != 0u) {
            checked(E_OUTOFMEMORY);
        }
    }
    void allocateRawBytes(Buffer& buffer, size_t totalBytes) {
        simulateDeviceOom();
        const size_t totalWords = std::max<size_t>(1u, (totalBytes + 3u) / 4u);
        if (totalWords > std::numeric_limits<UINT>::max() / 4u) throw GpuCapabilityLimitError("GPU buffer too large");
        const size_t bytes = totalWords * 4u;
        if (buffer.bytes >= bytes && buffer.stride == 4u && buffer.uav) return;
        buffer = {};
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(bytes);
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &buffer.data));
#if defined(RAWLAB_D3D11_TESTING)
        d3d11_test::largestPhotoBuffer = std::max(d3d11_test::largestPhotoBuffer, bytes);
#endif
        D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
        uavDesc.Format = DXGI_FORMAT_R32_TYPELESS;
        uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        uavDesc.Buffer.FirstElement = 0;
        uavDesc.Buffer.NumElements = static_cast<UINT>(totalWords);
        uavDesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        checked(device->CreateUnorderedAccessView(buffer.data.Get(), &uavDesc, &buffer.uav));
        buffer.bytes = bytes;
        buffer.stride = 4u;
    }
    void allocateTyped(Buffer& buffer, size_t count, size_t stride, bool writable) {
        simulateDeviceOom();
        if (!count || count > std::numeric_limits<UINT>::max() / stride) throw GpuCapabilityLimitError("GPU buffer too large");
        const auto bytes = count * stride;
        if (buffer.bytes >= bytes && buffer.stride == stride && (!writable || buffer.uav)) return;
        buffer = {};
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(bytes); desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_UNORDERED_ACCESS : 0);
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.StructureByteStride = static_cast<UINT>(stride);
        checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &buffer.data));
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
            checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &staging));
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
    void withMappedReadRange(Buffer& buffer, size_t offsetBytes, size_t bytes, Fn&& fn) {
        checkProcessingCancellation();
        if (bytes == 0u) return;
        if (stagingBytes < bytes) {
            staging.Reset(); stagingBytes = 0;
            D3D11_BUFFER_DESC desc{}; desc.ByteWidth = static_cast<UINT>(bytes);
            desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &staging)); stagingBytes = bytes;
        }
        D3D11_BOX box{};
        box.left = static_cast<UINT>(offsetBytes);
        box.right = static_cast<UINT>(offsetBytes + bytes);
        box.bottom = box.back = 1;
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
    template<class Fn>
    void withMappedRead(Buffer& buffer, size_t bytes, Fn&& fn) {
        withMappedReadRange(buffer, 0u, bytes, std::forward<Fn>(fn));
    }
    void readRange(Buffer& buffer, size_t offsetPixels, RGB* output, size_t count) {
        const auto bytes = count * sizeof(RGB);
        withMappedReadRange(buffer, offsetPixels * sizeof(RGB), bytes, [&](const void* ptr) {
            std::memcpy(output, ptr, bytes);
        });
        ++readbacks;
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void read(Buffer& buffer, RGB* output, size_t count) {
        // 读回同样是阶段边界：取消时不启动这次 CPU 拷贝，output 保持未发布。
        readRange(buffer, 0u, output, count);
    }
    void read(Buffer& buffer, ImageData& output) {
        read(buffer, output.pixels.data(), output.pixels.size());
    }
    // 分块读回整幅 GPU 缓冲（#933 G3）：staging 保持 <= kPhotoTileBytes（16 MiB），
    // 避免 100 MP T1 中转额外分配 1.2 GB 主机可见 staging 缓冲。
    void readBanded(Buffer& buffer, ImageData& output) {
        const size_t totalPixels = output.pixels.size();
        if (totalPixels == 0u) return;
        const size_t chunkPixels = std::max<size_t>(1u, kPhotoTileBytes / sizeof(RGB));
        const size_t maxChunkBytes = std::min(totalPixels, chunkPixels) * sizeof(RGB);
        if (stagingBytes < maxChunkBytes) {
            staging.Reset();
            stagingBytes = 0;
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = static_cast<UINT>(maxChunkBytes);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &staging));
            stagingBytes = maxChunkBytes;
        }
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
    // T1 前段第 2 步（矩阵 + 曝光/白平衡 [+ 早期缩放]）：从主机输入分带上传并拷贝进整幅 dstFull，
    // 不分配整幅 source（省 12 B/px），结果与 T0 整幅 dispatch 逐位一致。
    void runStage2BandedInto(const GpuSourceSpan& input, Buffer& dstFull, Parameters pStage2,
                             uint32_t stageMode, uint32_t pw, uint32_t ph) {
        const uint32_t inputW = static_cast<uint32_t>(input.width);
        const uint32_t inputH = static_cast<uint32_t>(input.height);
        const size_t fullCount = static_cast<size_t>(pw) * static_cast<size_t>(ph);
        allocate(dstFull, fullCount, true);
        const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, size_t(pw) * (65535 * 16));
        const PhotoBands plan(inputW, inputH, pw, ph, kPhotoTileBytes, dispatchLimit);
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
    void bands(const GpuSourceSpan& input, uint32_t width, uint32_t height, Parameters params,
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
            write(tileSource, input.pixels + size_t(band.first) * input.width, count);
            dispatch(tileSource, processing[0], params, stage, input.width, input.height, width, height,
                band.first, row, band.rows, evalPhase);
            read(processing[0], output.pixels.data() + size_t(row) * width, size_t(band.rows) * width);
            row += band.rows;
        }
    }
    void bands(const ImageData& input, uint32_t width, uint32_t height, Parameters params,
               uint32_t stage, ImageData& output, uint32_t evalPhase = 0) {
        bands(GpuSourceSpan::fromImageData(input), width, height, params, stage, output, evalPhase);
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
    void dispatchSpatial(const SpatialGpuParams& sp, Buffer& srcBuf, Buffer& dstBuf, Buffer& auxBuf,
                         Buffer* fieldOverride = nullptr) {
        checkProcessingCancellation();
        allocate(dstBuf, static_cast<size_t>(sp.width) * sp.rows, true);
        context->UpdateSubresource(spatialConstants.Get(), 0, nullptr, &sp, 0, 0);
        context->CSSetShader(spatialShader.Get(), nullptr, 0);
        auto cb = spatialConstants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        Buffer& fieldRef = fieldOverride ? *fieldOverride : spField;
        ID3D11ShaderResourceView* views[3] = {srcBuf.srv.Get(), auxBuf.srv.Get(), fieldRef.srv.Get()};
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
                               const SharpenV2Options& opts, bool unbounded = false) {
        uploadSpField(nullptr);
        const uint32_t w = static_cast<uint32_t>(input.width);
        const uint32_t h = static_cast<uint32_t>(input.height);
        const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
        SpatialGpuParams spSharp{};
        fillSpatialSharpenV2Params(amount, opts, spSharp, unbounded);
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
            checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &filterConstants));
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
                            SpatialGpuParams sp, const std::vector<float>* fieldData,
                            Buffer* fieldOverride = nullptr) {
        if (!fieldOverride) uploadSpField(fieldData);
        if (spAux1.bytes == 0) allocate(spAux1, 1, true);
        sp.width = w; sp.height = h;
        sp.rowOffset = 0u; sp.rows = h;
        sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
        sp.bandDims[0] = h; sp.bandDims[1] = h;
        dispatchSpatial(sp, srcBuf, dstBuf, spAux1, fieldOverride);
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
                              float amount, const SharpenV2Options& opts, bool unbounded = false) {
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
        fillSpatialSharpenV2Params(amount, opts, sp, unbounded);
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
    void ensureLocalMaskShaders() {
        createCbBuffer(sizeof(D3DLocalMaskGpuParams), localMaskConstants);
        compileShaderEntry(localMasksExecuteShader, "RawLab local masks shader", kD3DLocalMaskShader, "localMasksExecute");
        compileShaderEntry(localMasksSampleAnchorsShader, "RawLab local masks anchor shader", kD3DLocalMaskShader, "localMasksSampleAnchors");
    }
    void dispatchLocalMask(ID3D11ComputeShader* sh, D3DLocalMaskGpuParams p,
                           const Buffer* srvs[3], const Buffer* uavs[2], uint32_t dispatchCount) {
        context->CSSetShader(sh, nullptr, 0);
        auto cb = localMaskConstants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* sViews[3]{};
        for (int i = 0; i < 3; ++i) sViews[i] = srvs[i] ? srvs[i]->srv.Get() : nullptr;
        ID3D11UnorderedAccessView* uViews[2]{};
        for (int i = 0; i < 2; ++i) uViews[i] = uavs[i] ? uavs[i]->uav.Get() : nullptr;
        context->CSSetShaderResources(0, 3, sViews);
        context->CSSetUnorderedAccessViews(0, 2, uViews, nullptr);
        constexpr uint32_t kChunk = 65535u * 128u;
        for (uint32_t off = 0; off < dispatchCount; off += kChunk) {
            checkProcessingCancellation();
            const uint32_t chunk = std::min(kChunk, dispatchCount - off);
            p.baseIndex = off;
            context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
            context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
        }
        ID3D11ShaderResourceView* emptyS[3]{};
        ID3D11UnorderedAccessView* emptyU[2]{};
        context->CSSetShaderResources(0, 3, emptyS);
        context->CSSetUnorderedAccessViews(0, 2, emptyU, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    static uint32_t localMaskLayerBandHalo(const LocalMaskGpuLayerDispatchMeta& meta) noexcept {
        uint32_t h = 0u;
        if (meta.hasDehaze) h += meta.dehazeRadius;
        if (meta.hasDenoise) h += 2u;
        if (meta.hasClarity) h += meta.clarityRadius;
        if (meta.hasTexture) h += meta.textureRadius;
        if (meta.hasSharpening) h += meta.sharpenRadius;
        return h;
    }
    template <typename NextSlotFn>
    void executeLocalMaskLayer(uint32_t li, const LocalMaskGpuLayerDispatchMeta& meta,
                               uint32_t w, uint32_t h, uint32_t totalPoints,
                               Buffer*& curPtr, NextSlotFn&& nextSlotFn) {
        const size_t totalPixels = static_cast<size_t>(w) * h;
        const uint32_t pixelCount = static_cast<uint32_t>(totalPixels);
        D3DLocalMaskGpuParams lp{};
        lp.width = w; lp.height = h;
        lp.layerIndex = li;
        lp.totalPoints = totalPoints;
        if (!meta.hasSpatialOps) {
            Buffer& dst = nextSlotFn();
            allocate(dst, totalPixels, true);
            lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::NonSpatial);
            const Buffer* srvs[3]{curPtr, &localMaskDesc, curPtr};
            const Buffer* uavs[2]{&dst, nullptr};
            dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvs, uavs, pixelCount);
            curPtr = &dst;
            return;
        }
        lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::PrepSrgb);
        {
            const Buffer* srvs[3]{curPtr, &localMaskDesc, curPtr};
            const Buffer* uavs[2]{&localMaskWork0, nullptr};
            dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvs, uavs, pixelCount);
        }
        Buffer* curW = &localMaskWork0;
        Buffer* altW = &localMaskWork1;
        if (meta.hasDehaze) {
            lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurH);
            lp.blurKind = static_cast<uint32_t>(LocalMaskGpuBlurKind::DehazeMin);
            lp.blurRadius = meta.dehazeRadius;
            lp.blurSigma = 1.0f;
            const Buffer* srvsH[3]{curW, &localMaskDesc, curW};
            const Buffer* uavsH[2]{&localMaskAux, nullptr};
            dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsH, uavsH, pixelCount);
            lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurVApply);
            const Buffer* srvsV[3]{curW, &localMaskDesc, &localMaskAux};
            const Buffer* uavsV[2]{altW, nullptr};
            dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsV, uavsV, pixelCount);
            std::swap(curW, altW);
        }
        if (meta.hasDenoise) {
            lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::Denoise5x5);
            const Buffer* srvsD[3]{curW, &localMaskDesc, curW};
            const Buffer* uavsD[2]{altW, nullptr};
            dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsD, uavsD, pixelCount);
            std::swap(curW, altW);
        }
        auto runGauss = [&](LocalMaskGpuBlurKind kind, uint32_t rad, float sigma) {
            lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurH);
            lp.blurKind = static_cast<uint32_t>(kind);
            lp.blurRadius = rad;
            lp.blurSigma = sigma;
            const Buffer* srvsH[3]{curW, &localMaskDesc, curW};
            const Buffer* uavsH[2]{&localMaskAux, nullptr};
            dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsH, uavsH, pixelCount);
            lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurVApply);
            const Buffer* srvsV[3]{curW, &localMaskDesc, &localMaskAux};
            const Buffer* uavsV[2]{altW, nullptr};
            dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsV, uavsV, pixelCount);
            std::swap(curW, altW);
        };
        if (meta.hasClarity) runGauss(LocalMaskGpuBlurKind::ClarityGaussian, meta.clarityRadius, meta.claritySigma);
        if (meta.hasTexture) runGauss(LocalMaskGpuBlurKind::TextureGaussian, meta.textureRadius, meta.textureSigma);
        if (meta.hasSharpening) runGauss(LocalMaskGpuBlurKind::SharpenGaussian, meta.sharpenRadius, meta.sharpenSigma);
        Buffer& dst = nextSlotFn();
        allocate(dst, totalPixels, true);
        lp.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::SpatialBlend);
        const Buffer* srvsB[3]{curPtr, &localMaskDesc, curW};
        const Buffer* uavsB[2]{&dst, nullptr};
        dispatchLocalMask(localMasksExecuteShader.Get(), lp, srvsB, uavsB, pixelCount);
        curPtr = &dst;
    }
    template <typename NextSlotFn>
    void runLocalMasksResident(Buffer*& curPtr, NextSlotFn&& nextSlotFn,
                               uint32_t w, uint32_t h, const RenderParams& params) {
        ensureLocalMaskShaders();
        float lmRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(params.roiMap, lmRoiRect);
        LocalMaskGpuPackResult pack;
        if (!packLocalMasksGpuDescriptor(
                params.localMasks, params.precomputedLocalMaskAnchors,
                static_cast<int>(w), static_cast<int>(h), lmRoiRect, pack,
                usesSceneGamutCompression(params.processingVersion))) {
            throw GpuCapabilityLimitError("Local masks descriptor packing failed for Direct3D 11");
        }
        // 工作区（含 localMaskWork0/1/Aux）是否放得下已由 renderImpl 的执行计划按总量判断。
        const size_t totalPixels = static_cast<size_t>(w) * h;
        const bool needAnchorSample = pack.anyAutoMask && (params.precomputedLocalMaskAnchors == nullptr);
        allocateTyped(localMaskDesc, pack.words.size(), sizeof(uint32_t), true);
        const bool reuseDesc = !needAnchorSample && !localMaskDescNeedsSample &&
            localMaskDescHash == pack.descriptorHash &&
            localMaskDesc.bytes >= pack.words.size() * sizeof(uint32_t);
        if (!reuseDesc) {
            writeBytes(localMaskDesc, pack.words.data(), pack.words.size() * sizeof(uint32_t));
            localMaskDescHash = pack.descriptorHash;
            localMaskDescNeedsSample = needAnchorSample;
        }
        if (needAnchorSample && pack.totalPoints > 0u) {
            D3DLocalMaskGpuParams ap{};
            ap.width = w; ap.height = h;
            ap.passMode = static_cast<uint32_t>(LocalMaskGpuPassMode::SampleAnchors);
            ap.totalPoints = pack.totalPoints;
            const Buffer* srvs[3]{curPtr, nullptr, nullptr};
            const Buffer* uavs[2]{nullptr, &localMaskDesc};
            dispatchLocalMask(localMasksSampleAnchorsShader.Get(), ap, srvs, uavs, pack.totalPoints);
        }
        if (pack.anySpatialOps) {
            allocate(localMaskWork0, totalPixels, true);
            allocate(localMaskWork1, totalPixels, true);
            allocate(localMaskAux, totalPixels, true);
        }
        for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
            executeLocalMaskLayer(li, pack.layers[li], w, h, pack.totalPoints, curPtr, nextSlotFn);
        }
    }
    // #933 G4（T2 分带局部蒙版）：复用 composeBandSubRectMap + 既有着色器与池化缓冲，
    // 连续非空间层合并为一趟（halo = 0），空间层逐层按精确半径和分带，退出作用域即释放全部带缓冲。
    void runLocalMasksBanded(ImageData& host, uint32_t pw, uint32_t ph, const RenderParams& params) {
        if (pw == 0u || ph == 0u) return;
        ensureLocalMaskShaders();
        const bool unbounded = usesSceneGamutCompression(params.processingVersion);
        float outerRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(params.roiMap, outerRoiRect);
        LocalMaskGpuPackResult fullPack;
        if (!packLocalMasksGpuDescriptor(
                params.localMasks, params.precomputedLocalMaskAnchors,
                static_cast<int>(pw), static_cast<int>(ph), outerRoiRect, fullPack, unbounded)) {
            throw GpuCapabilityLimitError("Local masks descriptor packing failed for Direct3D 11");
        }
        LocalMaskPreparedAnchors localAnchors;
        const LocalMaskPreparedAnchors* anchorsPtr = params.precomputedLocalMaskAnchors;
        if (fullPack.anyAutoMask && anchorsPtr == nullptr) {
            localAnchors = prepareLocalMaskAnchors(
                host, params.localMasks, params.roiMap.active() ? &params.roiMap : nullptr);
            anchorsPtr = &localAnchors;
        }
        struct BandGuard {
            Impl& impl;
            ~BandGuard() noexcept {
                impl.tileSource = {};
                impl.processing[0] = {};
                impl.processing[1] = {};
                impl.localMaskWork0 = {};
                impl.localMaskWork1 = {};
                impl.localMaskAux = {};
                impl.trimDxgi();
            }
        } guard{*this};

        const double outerOffY = params.roiMap.active()
            ? (params.roiMap.sourceY0 / static_cast<double>(params.roiMap.fullHeight)) : 0.0;
        const double outerScaleY = params.roiMap.active()
            ? std::max(1e-6, params.roiMap.sourceSpanY / static_cast<double>(params.roiMap.fullHeight)) : 1.0;
        const uint32_t layersWordOffset = fullPack.words[9u];
        auto layerRowRange = [&](uint32_t li, uint32_t& outY0, uint32_t& outY1) {
            const uint32_t base = layersWordOffset + li * kLocalMaskGpuLayerWords;
            const uint32_t tightValid = fullPack.words[base + 285u];
            if (!tightValid) {
                outY0 = 0u;
                outY1 = ph;
                return;
            }
            float by0 = 0.0f, by1 = 0.0f;
            std::memcpy(&by0, &fullPack.words[base + 289u], sizeof(float));
            std::memcpy(&by1, &fullPack.words[base + 291u], sizeof(float));
            if (by1 < by0) {
                outY0 = 0u;
                outY1 = 0u;
                return;
            }
            const double py0 = (static_cast<double>(by0) - outerOffY) / outerScaleY * static_cast<double>(ph);
            const double py1 = (static_cast<double>(by1) - outerOffY) / outerScaleY * static_cast<double>(ph);
            outY0 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::floor(py0)) - 2, 0, ph));
            outY1 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::ceil(py1)) + 2, 0, ph));
        };

        const size_t rowBytes = static_cast<size_t>(pw) * sizeof(RGB);
        const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, static_cast<size_t>(pw) * (65535u * 16u));
        const uint32_t layerCount = static_cast<uint32_t>(fullPack.layers.size());
        for (uint32_t li = 0u; li < layerCount;) {
            const bool isSpatial = fullPack.layers[li].hasSpatialOps;
            uint32_t groupEnd = li + 1u;
            uint32_t yStart = 0u, yEnd = 0u;
            layerRowRange(li, yStart, yEnd);
            if (!isSpatial) {
                while (groupEnd < layerCount && !fullPack.layers[groupEnd].hasSpatialOps) {
                    uint32_t ly0 = 0u, ly1 = 0u;
                    layerRowRange(groupEnd, ly0, ly1);
                    if (ly0 < ly1) {
                        if (yStart >= yEnd) { yStart = ly0; yEnd = ly1; }
                        else { yStart = std::min(yStart, ly0); yEnd = std::max(yEnd, ly1); }
                    }
                    ++groupEnd;
                }
            }
            if (yStart >= yEnd) {
                li = groupEnd;
                continue;
            }
            const uint32_t groupHalo = isSpatial ? localMaskLayerBandHalo(fullPack.layers[li]) : 0u;
            const size_t minBandRows = std::min<size_t>(
                ph, static_cast<size_t>(2u) * (static_cast<size_t>(groupHalo) + 2u) + std::min<size_t>(ph, 32u));
            const size_t haloBytes = minBandRows <= (std::numeric_limits<size_t>::max() / rowBytes)
                ? (minBandRows * rowBytes) : std::numeric_limits<size_t>::max();
            const size_t bandLimit = std::max(kPhotoTileBytes, haloBytes);
            if (budget.maxBufferBytes > 0u && bandLimit > budget.maxBufferBytes) {
                throw GpuCapabilityLimitError("Local mask band exceeds Direct3D 11 buffer limit");
            }
            const PhotoBands plan(pw, ph, pw, ph, bandLimit, dispatchLimit);
            size_t sourceCap = 0u;
            for (uint32_t row = yStart; row < yEnd;) {
                const auto band = plan.at(row, groupHalo);
                const uint32_t outRows = std::min(band.rows, yEnd - row);
                sourceCap = std::max(sourceCap, static_cast<size_t>(band.last - band.first + 1u) * pw);
                row += outRows;
            }
            if (sourceCap == 0u) {
                li = groupEnd;
                continue;
            }
            allocate(processing[0], sourceCap, true);
            allocate(processing[1], sourceCap, true);
            if (isSpatial) {
                allocate(localMaskWork0, sourceCap, true);
                allocate(localMaskWork1, sourceCap, true);
                allocate(localMaskAux, sourceCap, true);
            }
            ImageData passOut(static_cast<int>(pw), static_cast<int>(yEnd - yStart));
            LocalMaskGpuPackResult bandPack;
            for (uint32_t row = yStart; row < yEnd;) {
                checkProcessingCancellation();
                const auto band = plan.at(row, groupHalo);
                const uint32_t outRows = std::min(band.rows, yEnd - row);
                const uint32_t bandRows = band.last - band.first + 1u;
                const size_t bandPixels = static_cast<size_t>(bandRows) * pw;
                write(processing[0], host.pixels.data() + static_cast<size_t>(band.first) * pw, bandPixels);
                const SubRectMap bandRoi = composeBandSubRectMap(params.roiMap, pw, ph, band.first, bandRows);
                float bandRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
                fillRoiNormalizedRect(bandRoi, bandRoiRect);
                if (!packLocalMasksGpuDescriptor(
                        params.localMasks, anchorsPtr, static_cast<int>(pw), static_cast<int>(bandRows),
                        bandRoiRect, bandPack, unbounded)) {
                    throw GpuCapabilityLimitError("Local masks band descriptor packing failed for Direct3D 11");
                }
                localMaskDescHash = 0u;
                localMaskDescNeedsSample = false;
                allocateTyped(localMaskDesc, bandPack.words.size(), sizeof(uint32_t), true);
                writeBytes(localMaskDesc, bandPack.words.data(), bandPack.words.size() * sizeof(uint32_t));
                Buffer* curPtr = &processing[0];
                auto nextSlot = [&]() -> Buffer& {
                    return curPtr == &processing[0] ? processing[1] : processing[0];
                };
                for (uint32_t gi = li; gi < groupEnd; ++gi) {
                    executeLocalMaskLayer(gi, bandPack.layers[gi], pw, bandRows, bandPack.totalPoints, curPtr, nextSlot);
                }
                const size_t outOffsetPixels = static_cast<size_t>(row - band.first) * pw;
                readRange(*curPtr, outOffsetPixels,
                          passOut.pixels.data() + static_cast<size_t>(row - yStart) * pw,
                          static_cast<size_t>(outRows) * pw);
                row += outRows;
            }
            if (yStart == 0u && yEnd == ph) {
                host = std::move(passOut);
            } else {
                std::memcpy(host.pixels.data() + static_cast<size_t>(yStart) * pw,
                            passOut.pixels.data(),
                            passOut.pixels.size() * sizeof(RGB));
            }
            li = groupEnd;
        }
    }
    void runDetailResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, uint32_t direction, float amount,
                           bool unbounded = false) {
        allocate(dstBuf, static_cast<size_t>(w) * h, true);
        FilterParams fp{};
        fp.width = w; fp.height = h;
        fp.stage = static_cast<uint32_t>(FilterStage::Detail);
        fp.direction = direction;
        fp.strength = direction == 0u ? std::clamp(amount, 0.f, 1.f) : std::clamp(amount, 0.f, 2.f);
        fp.sourceRow = 0u; fp.outputRow = 0u;
        fp.count = w * h;
        fp.roiFullSize[2] = unbounded ? 1u : 0u;
        dispatchFilterRgb(fp, srcBuf, nullptr, dstBuf);
    }
    void runPhotoEffectsResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
                                 const PhotoEffectsOptions& settings, const SubRectMap& roiMap = {},
                                 bool unbounded = false) {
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
        fp.roiFullSize[2] = unbounded ? 1u : 0u;
        fp.sourceRow = 0u; fp.outputRow = 0u;
        fp.count = w * h;
        dispatchFilterRgb(fp, srcBuf, nullptr, dstBuf);
    }
    bool runFilmOpticsResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
                               const FilmOpticsOptions& options,
                               const FilmOpticsField* precomputedField = nullptr,
                               const SubRectMap& roiMap = {}, bool unbounded = false) {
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
        comp.roiFullSize[2] = unbounded ? 1u : 0u;
        comp.sourceRow = 0u; comp.outputRow = 0u;
        comp.count = w * h;
        comp.stage = static_cast<uint32_t>(FilterStage::FilmOpticsComposite);
        dispatchFilterRgb(comp, srcBuf, glowBuf, dstBuf);
        return true;
    }

    void ensureBasicFieldShader() {
        compileShaderEntry(basicFieldShader, "RawLab basic field shader", kD3DBasicFieldShader, "main");
        createCbBuffer(sizeof(D3DBasicFieldGpuParams), basicFieldConstants);
    }
    void dispatchBasicField(D3DBasicFieldGpuParams p, Buffer* srcRgb, Buffer* srcF2, Buffer& dstF2, uint32_t count) {
        ensureBasicFieldShader();
        context->CSSetShader(basicFieldShader.Get(), nullptr, 0);
        auto cb = basicFieldConstants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* views[2] = {
            srcRgb ? srcRgb->srv.Get() : nullptr,
            srcF2 ? srcF2->srv.Get() : nullptr
        };
        auto uav = dstF2.uav.Get();
        context->CSSetShaderResources(0, 2, views);
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        constexpr uint32_t kChunk = 65535u * 128u;
        for (uint32_t off = 0; off < count; off += kChunk) {
            checkProcessingCancellation();
            const uint32_t chunk = std::min(kChunk, count - off);
            p.baseIndex = off;
            context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
            context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
        }
        ID3D11ShaderResourceView* emptyViews[2]{};
        ID3D11UnorderedAccessView* emptyUav = nullptr;
        context->CSSetShaderResources(0, 2, emptyViews);
        context->CSSetUnorderedAccessViews(0, 1, &emptyUav, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void buildBasicFieldGpu(Buffer& srcRgb, uint32_t srcW, uint32_t srcH, uint32_t fw, uint32_t fh,
                            const ColorConverter::Matrix3x3& toSrgb, const RGB& unitWb, float scalarExp,
                            uint64_t sourceRev, const RenderParams& params) {
        const size_t bfCount = static_cast<size_t>(fw) * fh;
        allocateTyped(basicBaseField, bfCount, sizeof(float) * 2, true);
        allocateTyped(basicField, bfCount, sizeof(float) * 2, true);
        uint64_t bfKey = 0;
        if (sourceRev != 0 && !params.spotHeal.active() && !params.basicToneGpuAfterCalibration) {
            bfKey = 14695981039346656037ull;
            bfKey = fnvHashVal(bfKey, sourceRev);
            bfKey = fnvHashVal(bfKey, srcW);
            bfKey = fnvHashVal(bfKey, srcH);
            bfKey = fnvHashVal(bfKey, fw);
            bfKey = fnvHashVal(bfKey, fh);
            bfKey = fnvHashVal(bfKey, toSrgb);
            bfKey = fnvHashVal(bfKey, unitWb);
            bfKey = fnvHashVal(bfKey, sony2fuji::fnvHashSpotHeal(params.spotHeal));
        }
        const bool bfHit = bfKey != 0 && bfKey == basicFieldGpuKey &&
            basicBaseField.bytes >= bfCount * sizeof(float) * 2;
        const uint32_t bfRadius = static_cast<uint32_t>(
            std::max(1, static_cast<int>(std::lround(std::max(fw, fh) * 0.025))));
        D3DBasicFieldGpuParams p{};
        p.srcWidth = srcW;
        p.srcHeight = srcH;
        p.fieldWidth = fw;
        p.fieldHeight = fh;
        p.radius = bfRadius;
        p.log2Exposure = std::log2(std::max(scalarExp, 1e-7f));
        for (int r = 0; r < 3; ++r)
            for (int col = 0; col < 3; ++col) p.matrixRows[r][col] = toSrgb[r][col];
        p.wb[0] = unitWb.r; p.wb[1] = unitWb.g; p.wb[2] = unitWb.b;
        const uint32_t total = static_cast<uint32_t>(bfCount);
        if (!bfHit) {
            allocateTyped(basicTmpField, bfCount, sizeof(float) * 2, true);
            allocateTyped(basicScratchField, bfCount, sizeof(float) * 2, true);
            p.stage = 0u; dispatchBasicField(p, &srcRgb, nullptr, basicTmpField, total);
            p.stage = 1u; dispatchBasicField(p, nullptr, &basicTmpField, basicScratchField, total);
            p.stage = 2u; dispatchBasicField(p, nullptr, &basicScratchField, basicTmpField, total);
            p.stage = 1u; dispatchBasicField(p, nullptr, &basicTmpField, basicScratchField, total);
            p.stage = 3u; dispatchBasicField(p, nullptr, &basicScratchField, basicBaseField, total);
            basicFieldGpuKey = bfKey;
            cachedBasicField.reset();
            if (params.basicToneFieldBuildCounter) {
                ++(*params.basicToneFieldBuildCounter);
            }
        }
        p.stage = 4u;
        dispatchBasicField(p, nullptr, &basicBaseField, basicField, total);
    }

    void ensureAtmoShaders() {
        createCbBuffer(sizeof(D3DAtmoFieldGpuParams), atmoConstants);
        compileShaderEntry(atmoAnalysisShader, "RawLab atmo shader", kD3DAtmoShader, "atmoAnalysisImage");
        compileShaderEntry(atmoMinHShader, "RawLab atmo shader", kD3DAtmoShader, "atmoMinH");
        compileShaderEntry(atmoMinVShader, "RawLab atmo shader", kD3DAtmoShader, "atmoMinV");
        compileShaderEntry(atmoDarkHistShader, "RawLab atmo shader", kD3DAtmoShader, "atmoDarkHistogram");
        compileShaderEntry(atmoFindThreshShader, "RawLab atmo shader", kD3DAtmoShader, "atmoFindAirlightThreshold");
        compileShaderEntry(atmoSumPartialsShader, "RawLab atmo shader", kD3DAtmoShader, "atmoSumAirlightPartials");
        compileShaderEntry(atmoFinalizeAirShader, "RawLab atmo shader", kD3DAtmoShader, "atmoFinalizeAirlight");
        compileShaderEntry(atmoNormDarkShader, "RawLab atmo shader", kD3DAtmoShader, "atmoDehazeNormDark");
        compileShaderEntry(atmoTransShader, "RawLab atmo shader", kD3DAtmoShader, "atmoDehazeTransmission");
        compileShaderEntry(atmoBox4HShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean4H");
        compileShaderEntry(atmoBox4VShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean4VCoeff");
        compileShaderEntry(atmoBox4HVecShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean4HVec");
        compileShaderEntry(atmoBox4VPackShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean4VPackDehaze");
        compileShaderEntry(atmoBox1HShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean1H");
        compileShaderEntry(atmoBox1VShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean1V");
        compileShaderEntry(atmoSelfCoeffShader, "RawLab atmo shader", kD3DAtmoShader, "atmoSelfGuidedCoeff");
        compileShaderEntry(atmoSelfVCoeffShader, "RawLab atmo shader", kD3DAtmoShader, "atmoSelfGuidedVCoeff");
        compileShaderEntry(atmoPackClarityShader, "RawLab atmo shader", kD3DAtmoShader, "atmoPackClarityField");
    }
    void dispatchAtmo(ID3D11ComputeShader* sh, D3DAtmoFieldGpuParams p,
                      const Buffer* srvs[6], const Buffer* uavs[5],
                      uint32_t dispatchCount, uint32_t groupSize, bool explicitGroups) {
        context->CSSetShader(sh, nullptr, 0);
        auto cb = atmoConstants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* sViews[6]{};
        for (int i = 0; i < 6; ++i) sViews[i] = srvs[i] ? srvs[i]->srv.Get() : nullptr;
        ID3D11UnorderedAccessView* uViews[5]{};
        for (int i = 0; i < 5; ++i) uViews[i] = uavs[i] ? uavs[i]->uav.Get() : nullptr;
        context->CSSetShaderResources(0, 6, sViews);
        context->CSSetUnorderedAccessViews(0, 5, uViews, nullptr);
        if (explicitGroups) {
            checkProcessingCancellation();
            context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
            context->Dispatch(dispatchCount, 1u, 1u);
        } else {
            const uint32_t kChunk = 65535u * groupSize;
            for (uint32_t off = 0; off < dispatchCount; off += kChunk) {
                checkProcessingCancellation();
                const uint32_t chunk = std::min(kChunk, dispatchCount - off);
                p.baseIndex = off;
                context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
                context->Dispatch((chunk + groupSize - 1u) / groupSize, 1u, 1u);
            }
        }
        ID3D11ShaderResourceView* emptyS[6]{};
        ID3D11UnorderedAccessView* emptyU[5]{};
        context->CSSetShaderResources(0, 6, emptyS);
        context->CSSetUnorderedAccessViews(0, 5, emptyU, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void buildDehazeAnalysisGpu(Buffer& currentRgb, uint32_t pw, uint32_t ph, uint32_t aw, uint32_t ah,
                                bool basicV3Atmo, SpatialGpuParams& outTemplate) {
        ensureAtmoShaders();
        const size_t atmoCount = static_cast<size_t>(aw) * ah;
        constexpr uint32_t kNumAirGroups = 64u;
        allocateTyped(atmoAnalysis, atmoCount, sizeof(RGB), true);
        allocateTyped(atmoDark, atmoCount, sizeof(float), true);
        allocateTyped(atmoLuma, atmoCount, sizeof(float), true);
        allocateTyped(atmoTmp1, atmoCount, sizeof(float), true);
        allocateTyped(atmoTmp4A, atmoCount, sizeof(float) * 4u, true);
        allocateTyped(atmoTmp4B, atmoCount, sizeof(float) * 4u, true);
        allocateTyped(atmoHist, 4096u, sizeof(uint32_t), true);
        allocateTyped(atmoState, 4u, sizeof(uint32_t), true);
        allocateTyped(atmoPartials, kNumAirGroups * 2u, sizeof(float) * 4u, true);
        allocateTyped(dehazeField, atmoCount * 3u + 3u, sizeof(float), true);
        std::vector<uint32_t> zeroHist(4096u, 0u);
        writeBytes(atmoHist, zeroHist.data(), zeroHist.size() * sizeof(uint32_t));

        const uint32_t dRadius = static_cast<uint32_t>(
            std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.0075))));
        D3DAtmoFieldGpuParams ap{};
        ap.srcWidth = pw; ap.srcHeight = ph; ap.aw = aw; ap.ah = ah;
        ap.radius = dRadius; ap.basicV3 = 0u; ap.epsilon = 0.001f;
        ap.minTransmission = basicV3Atmo ? 0.2f : 0.5f;
        ap.topCount = static_cast<uint32_t>(std::max<size_t>(1, atmoCount / 500u));
        ap.totalPixels = static_cast<uint32_t>(atmoCount);
        ap.numGroups = kNumAirGroups;
        const uint32_t total = ap.totalPixels;

        { const Buffer* s[6]{&currentRgb}; const Buffer* u[5]{&atmoDark, &atmoAnalysis, nullptr, nullptr, &atmoLuma};
          dispatchAtmo(atmoAnalysisShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{&atmoTmp1};
          dispatchAtmo(atmoMinHShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, &atmoTmp1}; const Buffer* u[5]{&atmoDark};
          dispatchAtmo(atmoMinVShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{nullptr, nullptr, nullptr, &atmoHist};
          dispatchAtmo(atmoDarkHistShader.Get(), ap, s, u, total, 256u, false); }
        { const Buffer* s[6]{nullptr, nullptr, nullptr, nullptr, &atmoHist}; const Buffer* u[5]{nullptr, nullptr, nullptr, &atmoState};
          dispatchAtmo(atmoFindThreshShader.Get(), ap, s, u, 1u, 1u, true); }
        { const Buffer* s[6]{&atmoAnalysis, &atmoDark, nullptr, nullptr, &atmoState}; const Buffer* u[5]{nullptr, nullptr, &atmoPartials};
          dispatchAtmo(atmoSumPartialsShader.Get(), ap, s, u, kNumAirGroups, 256u, true); }
        { const Buffer* s[6]{nullptr, nullptr, &atmoPartials, nullptr, &atmoState}; const Buffer* u[5]{&dehazeField};
          dispatchAtmo(atmoFinalizeAirShader.Get(), ap, s, u, 1u, 1u, true); }
        { const Buffer* s[6]{&atmoAnalysis, nullptr, nullptr, &dehazeField}; const Buffer* u[5]{&atmoDark};
          dispatchAtmo(atmoNormDarkShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{&atmoTmp1};
          dispatchAtmo(atmoMinHShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, &atmoTmp1}; const Buffer* u[5]{&atmoDark};
          dispatchAtmo(atmoMinVShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, &atmoDark}; const Buffer* u[5]{&atmoTmp1};
          dispatchAtmo(atmoTransShader.Get(), ap, s, u, total, 128u, false); }
        ap.radius = 2u * dRadius;
        { const Buffer* s[6]{nullptr, &atmoLuma, nullptr, &atmoTmp1}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4A};
          dispatchAtmo(atmoBox4HShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4A}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4B};
          dispatchAtmo(atmoBox4VShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4B}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4A};
          dispatchAtmo(atmoBox4HVecShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4A, nullptr, nullptr, &atmoTmp4B}; const Buffer* u[5]{&dehazeField};
          dispatchAtmo(atmoBox4VPackShader.Get(), ap, s, u, total, 128u, false); }

        outTemplate = {};
        outTemplate.flags[0] = basicV3Atmo ? 1u : 0u;
        outTemplate.flags[1] = aw;
        outTemplate.flags[2] = ah;
        outTemplate.flags[3] = 0u;
        outTemplate.airlight[3] = -ap.minTransmission;
    }
    void buildClarityFieldGpu(Buffer& currentRgb, uint32_t pw, uint32_t ph, uint32_t aw, uint32_t ah,
                              bool basicV3Atmo, SpatialGpuParams& outTemplate) {
        ensureAtmoShaders();
        const size_t atmoCount = static_cast<size_t>(aw) * ah;
        allocateTyped(atmoAnalysis, atmoCount, sizeof(RGB), true);
        allocateTyped(atmoDark, atmoCount, sizeof(float), true);
        allocateTyped(atmoLuma, atmoCount, sizeof(float), true);
        allocateTyped(atmoTmp1, atmoCount, sizeof(float), true);
        allocateTyped(atmoTmp4A, atmoCount, sizeof(float) * 4u, true);
        allocateTyped(atmoTmp4B, atmoCount, sizeof(float) * 4u, true);
        allocateTyped(clarityField, atmoCount * 2u, sizeof(float), true);

        const uint32_t cRadius = static_cast<uint32_t>(
            std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.01))));
        const uint32_t medRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(cRadius / 8u)));
        D3DAtmoFieldGpuParams ap{};
        ap.srcWidth = pw; ap.srcHeight = ph; ap.aw = aw; ap.ah = ah;
        ap.radius = medRadius; ap.basicV3 = basicV3Atmo ? 1u : 0u;
        ap.epsilon = basicV3Atmo ? 0.02f : 0.001f;
        ap.totalPixels = static_cast<uint32_t>(atmoCount);
        const uint32_t total = ap.totalPixels;

        { const Buffer* s[6]{&currentRgb}; const Buffer* u[5]{&atmoDark, &atmoAnalysis, nullptr, nullptr, &atmoLuma};
          dispatchAtmo(atmoAnalysisShader.Get(), ap, s, u, total, 128u, false); }
        Buffer* mediumBuf = &atmoLuma;
        if (!basicV3Atmo) {
            { const Buffer* s[6]{nullptr, &atmoLuma}; const Buffer* u[5]{&atmoTmp1};
              dispatchAtmo(atmoBox1HShader.Get(), ap, s, u, total, 128u, false); }
            { const Buffer* s[6]{nullptr, &atmoTmp1}; const Buffer* u[5]{&atmoDark};
              dispatchAtmo(atmoBox1VShader.Get(), ap, s, u, total, 128u, false); }
            mediumBuf = &atmoDark;
        }
        ap.radius = cRadius;
        { const Buffer* s[6]{nullptr, mediumBuf}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4A};
          dispatchAtmo(atmoSelfCoeffShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4A}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4B};
          dispatchAtmo(atmoSelfVCoeffShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, nullptr, &atmoTmp4B}; const Buffer* u[5]{nullptr, nullptr, &atmoTmp4A};
          dispatchAtmo(atmoBox4HVecShader.Get(), ap, s, u, total, 128u, false); }
        { const Buffer* s[6]{nullptr, mediumBuf, &atmoTmp4A, nullptr, nullptr, &atmoTmp4B}; const Buffer* u[5]{&clarityField};
          dispatchAtmo(atmoPackClarityShader.Get(), ap, s, u, total, 128u, false); }

        outTemplate = {};
        outTemplate.flags[0] = basicV3Atmo ? 1u : 0u;
        outTemplate.flags[1] = aw;
        outTemplate.flags[2] = ah;
        outTemplate.flags[3] = 0u;
    }

    void ensureSpotHealShader() {
        compileShaderEntry(spotHealShader, "RawLab spot heal shader", kD3DSpotHealShader, "main");
        createCbBuffer(sizeof(D3DSpotHealGpuParams), spotHealConstants);
    }
    void dispatchSpotHeal(D3DSpotHealGpuParams sp, Buffer& srcBuf, Buffer& dstBuf, uint32_t gw, uint32_t gh) {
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
    static const std::vector<ResolvedSpotHealItem>* resolveSpotHealItems(
        const GpuSourceSpan& input,
        const ColorConverter::Matrix3x3& toSrgb,
        const float exposureStrength[3],
        const RenderParams& params,
        std::vector<ResolvedSpotHealItem>& localResolved
    ) {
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
                px = RGB(q.r * exposureStrength[0], q.g * exposureStrength[1], q.b * exposureStrength[2]);
            }
        }
        resolveSpotHealSources(linearGuide, params.spotHeal, params.roiMap, localResolved);
        return &localResolved;
    }
    // #933 G4（T2 分带污点修复）：逐个修复点按目标包围盒分带执行，远端源区域通过 SpotHealAuxPatch
    // 从已包含前序修复点的主机缓冲切片上传，退出作用域即释放全部带缓冲与辅助块。
    void runSpotHealBanded(ImageData& host, const GpuSourceSpan& input,
                           const ColorConverter::Matrix3x3& toSrgb, const float exposureStrength[3],
                           uint32_t pw, uint32_t ph, const RenderParams& params) {
        if (pw == 0u || ph == 0u || !params.spotHeal.active()) return;
        std::vector<ResolvedSpotHealItem> localResolved;
        const auto* resolvedPtr = resolveSpotHealItems(input, toSrgb, exposureStrength, params, localResolved);
        if (!resolvedPtr || resolvedPtr->size() != params.spotHeal.items.size()) return;
        const bool unbounded = usesSceneGamutCompression(params.processingVersion);
        const bool outerRoiActive = params.roiMap.active();
        const double outerOffX = outerRoiActive
            ? (params.roiMap.sourceX0 / static_cast<double>(params.roiMap.fullWidth)) : 0.0;
        const double outerOffY = outerRoiActive
            ? (params.roiMap.sourceY0 / static_cast<double>(params.roiMap.fullHeight)) : 0.0;
        const double outerScaleX = outerRoiActive
            ? std::max(1e-6, params.roiMap.sourceSpanX / static_cast<double>(params.roiMap.fullWidth)) : 1.0;
        const double outerScaleY = outerRoiActive
            ? std::max(1e-6, params.roiMap.sourceSpanY / static_cast<double>(params.roiMap.fullHeight)) : 1.0;
        const double fullWorkW = static_cast<double>(pw) / outerScaleX;
        const double fullWorkH = static_cast<double>(ph) / outerScaleY;
        const double invFullW = 1.0 / std::max(1.0, fullWorkW);
        const double invFullH = 1.0 / std::max(1.0, fullWorkH);
        const size_t rowBytes = static_cast<size_t>(pw) * sizeof(RGB);
        const size_t dispatchLimit = std::min<size_t>(UINT32_MAX, static_cast<size_t>(pw) * (65535u * 16u));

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

        const int fullWorkWInt = std::max(1, static_cast<int>(std::lround(fullWorkW)));
        const int fullWorkHInt = std::max(1, static_cast<int>(std::lround(fullWorkH)));
        for (size_t i = 0; i < params.spotHeal.items.size(); ++i) {
            const SpotHealItem& item = params.spotHeal.items[i];
            const ResolvedSpotHealItem& res = (*resolvedPtr)[i];
            if (!item.active() || !res.active) continue;
            SpotHealOptions singleOpts;
            singleOpts.items.push_back(item);
            std::vector<ResolvedSpotHealItem> singleResolved{res};
            const auto itemPacked = packSpotHealGpuDescriptor(
                pw, ph, params.roiMap, singleOpts, singleResolved, nullptr, unbounded);
            if (!itemPacked.valid || itemPacked.items.empty()) continue;
            const auto& gi = itemPacked.items[0];
            if (gi.bboxX0 >= gi.bboxX1 || gi.bboxY0 >= gi.bboxY1) continue;

            const uint32_t halo = static_cast<uint32_t>(spotHealItemHaloPx(item, fullWorkWInt, fullWorkHInt));
            const size_t minBandRows = std::min<size_t>(
                ph, static_cast<size_t>(2u) * (static_cast<size_t>(halo) + 2u) + std::min<size_t>(ph, 32u));
            const size_t haloBytes = minBandRows <= (std::numeric_limits<size_t>::max() / rowBytes)
                ? (minBandRows * rowBytes) : std::numeric_limits<size_t>::max();
            const size_t bandLimit = std::max(kPhotoTileBytes, haloBytes);
            if (budget.maxBufferBytes > 0u && bandLimit > budget.maxBufferBytes) {
                throw GpuCapabilityLimitError("Spot heal band exceeds Direct3D 11 buffer limit");
            }
            // 依据源采样宽度约束单带输出行数，保证超大半径（如 0.25）下 aux 切片也严格有界。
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
                const size_t bandPixels = static_cast<size_t>(bandRows) * pw;
                write(tileSource, host.pixels.data() + static_cast<size_t>(band.first) * pw, bandPixels);

                const SubRectMap bandRoi = composeBandSubRectMap(params.roiMap, pw, ph, band.first, bandRows);
                SpotHealAuxPatchSet bandAux;
                const double vMin = outerOffY + ((static_cast<double>(row) + 0.5) / ph) * outerScaleY;
                const double vMax = outerOffY + ((static_cast<double>(row + outRows) - 0.5) / ph) * outerScaleY;
                const double srcVMin = std::clamp(vMin + res.dv - gi.rBgV - 2.0 * invFullH, 0.0, 1.0);
                const double srcVMax = std::clamp(vMax + res.dv + gi.rBgV + 2.0 * invFullH, 0.0, 1.0);
                const int sY0 = std::clamp(static_cast<int>(std::floor((srcVMin - outerOffY) / outerScaleY * ph)) - 2, 0, static_cast<int>(ph));
                const int sY1 = std::clamp(static_cast<int>(std::ceil((srcVMax - outerOffY) / outerScaleY * ph)) + 2, 0, static_cast<int>(ph));
                if (sX0 < sX1 && sY0 < sY1 && (sY0 < static_cast<int>(band.first) || sY1 > static_cast<int>(band.last) + 1)) {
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
                if (outerRoiActive && params.spotHealAuxPatches && !params.spotHealAuxPatches->empty()) {
                    for (const auto& pAux : params.spotHealAuxPatches->patches) {
                        bandAux.patches.push_back(pAux);
                    }
                }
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
    }
    void ensureChromaShaders() {
        createCbBuffer(sizeof(D3DChromaGpuParams), chromaConstants);
        compileShaderEntry(chromaRgbToLabShader, "RawLab chroma shader", kD3DChromaShader, "chromaRgbToLab");
        compileShaderEntry(chromaLabToRgbShader, "RawLab chroma shader", kD3DChromaShader, "chromaLabToRgb");
        compileShaderEntry(chromaEstimatePatchShader, "RawLab chroma shader", kD3DChromaShader, "chromaEstimatePatch");
        compileShaderEntry(chromaBuildProfileShader, "RawLab chroma shader", kD3DChromaShader, "chromaBuildProfile");
        compileShaderEntry(chromaExtractBlurHShader, "RawLab chroma shader", kD3DChromaShader, "chromaExtractAndBlurGuideH");
        compileShaderEntry(chromaBlurHShader, "RawLab chroma shader", kD3DChromaShader, "chromaBlurGuideH");
        compileShaderEntry(chromaBlurVShader, "RawLab chroma shader", kD3DChromaShader, "chromaBlurGuideV");
        compileShaderEntry(chromaGuideProdShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideProducts");
        compileShaderEntry(chromaGuideMeanRowsShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideMeanRows");
        compileShaderEntry(chromaGuideMeanColsShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideMeanCols");
        compileShaderEntry(chromaGuideCoeffShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideCoefficients");
        compileShaderEntry(chromaGuideReconstructShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideReconstructDelta");
        compileShaderEntry(chromaGaussHShader, "RawLab chroma shader", kD3DChromaShader, "chromaGaussBlur2H");
        compileShaderEntry(chromaGaussVSubShader, "RawLab chroma shader", kD3DChromaShader, "chromaGaussBlur2VSub");
        compileShaderEntry(chromaHighPassShader, "RawLab chroma shader", kD3DChromaShader, "chromaHighPassPowerAndSmoothLH");
        compileShaderEntry(chromaFineUpdateShader, "RawLab chroma shader", kD3DChromaShader, "chromaApplyFineUpdate");
        compileShaderEntry(chromaCoarseDsShader, "RawLab chroma shader", kD3DChromaShader, "chromaCoarseDownsampleArea");
        compileShaderEntry(chromaCoarseUsShader, "RawLab chroma shader", kD3DChromaShader, "chromaCoarseUpsampleAdd");
        compileShaderEntry(chromaCoarseFinalizeShader, "RawLab chroma shader", kD3DChromaShader, "chromaCoarseFinalize");
    }
    void dispatchChroma(ID3D11ComputeShader* sh, D3DChromaGpuParams p,
                        const Buffer* srvs[6], const Buffer* uavs[6],
                        uint32_t dispatchCount, bool explicitGroups) {
        context->CSSetShader(sh, nullptr, 0);
        auto cb = chromaConstants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        ID3D11ShaderResourceView* sViews[6]{};
        for (int i = 0; i < 6; ++i) sViews[i] = srvs[i] ? srvs[i]->srv.Get() : nullptr;
        ID3D11UnorderedAccessView* uViews[6]{};
        for (int i = 0; i < 6; ++i) uViews[i] = uavs[i] ? uavs[i]->uav.Get() : nullptr;
        context->CSSetShaderResources(0, 6, sViews);
        context->CSSetUnorderedAccessViews(0, 6, uViews, nullptr);
        if (explicitGroups) {
            checkProcessingCancellation();
            context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
            context->Dispatch(dispatchCount, 1u, 1u);
        } else {
            constexpr uint32_t kChunk = 65535u * 128u;
            for (uint32_t off = 0; off < dispatchCount; off += kChunk) {
                checkProcessingCancellation();
                const uint32_t chunk = std::min(kChunk, dispatchCount - off);
                p.baseIndex = off;
                context->UpdateSubresource(cb, 0, nullptr, &p, 0, 0);
                context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
            }
        }
        ID3D11ShaderResourceView* emptyS[6]{};
        ID3D11UnorderedAccessView* emptyU[6]{};
        context->CSSetShaderResources(0, 6, emptyS);
        context->CSSetUnorderedAccessViews(0, 6, emptyU, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void runChromaDenoiseGpu(Buffer& currentRgb, Buffer& scratchRgb, uint32_t cw, uint32_t ch, int mode,
                             uint32_t targetGamut = 0u, bool allowUnbounded = false) {
        ensureChromaShaders();
        const size_t pxCount = static_cast<size_t>(cw) * ch;
        const uint32_t pCols = std::min<uint32_t>(12u, std::max<uint32_t>(1u, cw / 64u));
        const uint32_t pRows = std::min<uint32_t>(12u, std::max<uint32_t>(1u, ch / 64u));
        const uint32_t pCount = pCols * pRows;
        const size_t guidedBufBytes = chroma_gpu::guidedScratchBytes(cw, ch, mode == 2,
            static_cast<size_t>(budget.legacyResidentBufferBytes));
        const size_t guidedBufFloats = guidedBufBytes / sizeof(float);

        allocateTyped(chromaLab, pxCount, sizeof(RGB), true);
        allocateTyped(chromaAb, pxCount, sizeof(float) * 2u, true);
        allocateTyped(chromaDelta, pxCount, sizeof(float) * 2u, true);
        if (mode == 2) allocateTyped(chromaCand, pxCount, sizeof(float) * 2u, true);
        allocateTyped(chromaTmp2, pxCount, sizeof(float) * 2u, true);
        allocateTyped(chromaTmp3, pxCount, sizeof(RGB), true);
        allocateTyped(chromaScA, pxCount, sizeof(float), true);
        allocateTyped(chromaScB, pxCount, sizeof(float), true);
        allocateTyped(chromaGuidedA, guidedBufFloats, sizeof(float), true);
        allocateTyped(chromaGuidedB, guidedBufFloats, sizeof(float), true);
        allocateTyped(chromaPatchWork, static_cast<size_t>(pCount) * 4096u * 9u, sizeof(float), true);
        allocateTyped(chromaTileNoise, pCount, sizeof(D3DChromaTileNoiseGpu), true);
        allocateTyped(chromaProfile, 1u, sizeof(D3DChromaNoiseProfileGpu), true);
        allocate(scratchRgb, pxCount, true);

        D3DChromaGpuParams cp{};
        cp.width = cw; cp.height = ch; cp.coarse = 0u;
        cp.patchCols = pCols; cp.patchRows = pRows; cp.patchCount = pCount;
        cp.radius = 3u;
        cp.pad0 = (targetGamut & 0xFFu) | ((allowUnbounded || targetGamut != 0u) ? 0x100u : 0u);
        fillChromaGaussianHalfWeights(0.7f, 3, cp.weights);
        const uint32_t total = static_cast<uint32_t>(pxCount);

        { const Buffer* s[6]{&currentRgb}; const Buffer* u[6]{&chromaLab};
          dispatchChroma(chromaRgbToLabShader.Get(), cp, s, u, total, false); }
        { const Buffer* s[6]{&chromaLab}; const Buffer* u[6]{nullptr, nullptr, &chromaPatchWork, nullptr, &chromaTileNoise};
          dispatchChroma(chromaEstimatePatchShader.Get(), cp, s, u, pCount, true); }
        { const Buffer* s[6]{nullptr, nullptr, nullptr, nullptr, &chromaTileNoise}; const Buffer* u[6]{nullptr, nullptr, nullptr, nullptr, nullptr, &chromaProfile};
          dispatchChroma(chromaBuildProfileShader.Get(), cp, s, u, 1u, true); }
        { const Buffer* s[6]{&chromaLab, nullptr, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&chromaTmp3, &chromaAb};
          dispatchChroma(chromaExtractBlurHShader.Get(), cp, s, u, total, false); }
        { const Buffer* s[6]{&chromaTmp3, nullptr, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&scratchRgb};
          dispatchChroma(chromaBlurVShader.Get(), cp, s, u, total, false); }

        // 分条必须装进 guided 暂存：宽图上 16 MiB 不足一条带 halo 的分条时，原来会越过缓冲末尾读写 (#936)。
        auto encodeGuidedStrips = [&](Buffer& gBuf, Buffer& inAb, Buffer& outDelta,
                                      uint32_t gW, uint32_t gH, uint32_t radius, uint32_t isCoarse) {
            const bool planned = chroma_gpu::forEachGuidedStrip(guidedBufBytes, gW, gH, radius,
                [&](const chroma_gpu::GuidedStrip& strip) {
                const uint32_t tRows = strip.outRows;
                const uint32_t bH = strip.srcRows;
                D3DChromaGpuParams gp = cp;
                gp.width = gW; gp.height = gH; gp.bufWidth = gW; gp.bufHeight = bH;
                gp.tileOffsetY = strip.outY0; gp.tileRows = tRows; gp.srcOffsetY = strip.srcY0;
                gp.radius = radius; gp.coarse = isCoarse;
                const uint32_t bufPx = gW * bH;
                { const Buffer* s[6]{&gBuf, &inAb, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedA};
                  dispatchChroma(chromaGuideProdShader.Get(), gp, s, u, bufPx, false); }
                gp.channels = 17u;
                { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedA, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedB};
                  dispatchChroma(chromaGuideMeanRowsShader.Get(), gp, s, u, bufPx * 17u, false); }
                { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedB, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedA};
                  dispatchChroma(chromaGuideMeanColsShader.Get(), gp, s, u, bufPx * 17u, false); }
                { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedA, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedB};
                  dispatchChroma(chromaGuideCoeffShader.Get(), gp, s, u, bufPx, false); }
                gp.channels = 8u;
                { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedB, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedA};
                  dispatchChroma(chromaGuideMeanRowsShader.Get(), gp, s, u, bufPx * 8u, false); }
                { const Buffer* s[6]{nullptr, nullptr, &chromaGuidedA, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaGuidedB};
                  dispatchChroma(chromaGuideMeanColsShader.Get(), gp, s, u, bufPx * 8u, false); }
                { const Buffer* s[6]{&gBuf, &inAb, &chromaGuidedB, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &outDelta};
                  dispatchChroma(chromaGuideReconstructShader.Get(), gp, s, u, gW * tRows, false); }
                return true;
            });
            if (!planned) throw GpuCapabilityLimitError("D3D11 chroma guided scratch cannot hold one strip");
        };

        encodeGuidedStrips(scratchRgb, chromaAb, chromaDelta, cw, ch, chroma_gpu::kFineRadius, 0u);
        cp.radius = 24u;
        fillChromaGaussianHalfWeights(6.0f, 24, cp.weights);
        { const Buffer* s[6]{nullptr, &chromaDelta, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaTmp2};
          dispatchChroma(chromaGaussHShader.Get(), cp, s, u, total, false); }
        { const Buffer* s[6]{nullptr, &chromaTmp2, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaDelta};
          dispatchChroma(chromaGaussVSubShader.Get(), cp, s, u, total, false); }

        cp.radius = 12u;
        fillChromaGaussianHalfWeights(3.0f, 12, cp.weights);
        { const Buffer* s[6]{&chromaLab, &chromaAb, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, nullptr, &chromaScA, &chromaScB};
          dispatchChroma(chromaHighPassShader.Get(), cp, s, u, total, false); }
        { const Buffer* s[6]{nullptr, &chromaDelta, &chromaScA, &chromaScB, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaAb};
          dispatchChroma(chromaFineUpdateShader.Get(), cp, s, u, total, false); }

        if (mode == 2) {
            D3DChromaGpuParams copyP = cp;
            copyP.radius = 0u;
            fillChromaGaussianHalfWeights(0.7f, 0, copyP.weights);
            copyP.weights[0][0] = 1.0f;
            { const Buffer* s[6]{nullptr, &chromaAb, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaCand};
              dispatchChroma(chromaGaussHShader.Get(), copyP, s, u, total, false); }
            for (uint32_t scaleDiv : chroma_gpu::kCoarseScales) {
                const uint32_t dw = chroma_gpu::coarseExtent(cw, scaleDiv);
                const uint32_t dh = chroma_gpu::coarseExtent(ch, scaleDiv);
                const uint32_t dCount = dw * dh;
                D3DChromaGpuParams dp = cp;
                dp.width = cw; dp.height = ch; dp.bufWidth = dw; dp.bufHeight = dh;
                { const Buffer* s[6]{&chromaLab, &chromaCand, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&chromaTmp3, &chromaTmp2};
                  dispatchChroma(chromaCoarseDsShader.Get(), dp, s, u, dCount, false); }
                D3DChromaGpuParams bp = dp;
                bp.width = dw; bp.height = dh; bp.radius = 3u;
                fillChromaGaussianHalfWeights(0.7f, 3, bp.weights);
                { const Buffer* s[6]{&chromaTmp3, nullptr, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&scratchRgb};
                  dispatchChroma(chromaBlurHShader.Get(), bp, s, u, dCount, false); }
                { const Buffer* s[6]{&scratchRgb, nullptr, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&chromaTmp3};
                  dispatchChroma(chromaBlurVShader.Get(), bp, s, u, dCount, false); }
                encodeGuidedStrips(chromaTmp3, chromaTmp2, chromaDelta, dw, dh, chroma_gpu::kCoarseRadius, 1u);
                { const Buffer* s[6]{nullptr, &chromaDelta, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaCand};
                  dispatchChroma(chromaCoarseUsShader.Get(), dp, s, u, total, false); }
            }
            { const Buffer* s[6]{nullptr, &chromaCand, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{nullptr, &chromaAb};
              dispatchChroma(chromaCoarseFinalizeShader.Get(), cp, s, u, total, false); }
        }
        { const Buffer* s[6]{&chromaLab, &chromaAb, nullptr, nullptr, nullptr, &chromaProfile}; const Buffer* u[6]{&currentRgb};
          dispatchChroma(chromaLabToRgbShader.Get(), cp, s, u, total, false); }
    }

    void runGeometryResident(Buffer& srcBuf, Buffer& dstBuf, D3DGeometryGpuParams gp) {
        compileShaderEntry(geometryShader, "RawLab geometry shader", kD3DGeometryShader, "main");
        createCbBuffer(sizeof(D3DGeometryGpuParams), geometryConstants);
        const uint32_t outCount = gp.outWidth * gp.outHeight;
        allocate(dstBuf, outCount, true);
        context->CSSetShader(geometryShader.Get(), nullptr, 0);
        auto cb = geometryConstants.Get();
        context->CSSetConstantBuffers(0, 1, &cb);
        auto srv = srcBuf.srv.Get();
        auto uav = dstBuf.uav.Get();
        context->CSSetShaderResources(0, 1, &srv);
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        constexpr uint32_t kChunk = 65535u * 128u;
        for (uint32_t off = 0; off < outCount; off += kChunk) {
            checkProcessingCancellation();
            const uint32_t chunk = std::min(kChunk, outCount - off);
            gp.baseIndex = off;
            context->UpdateSubresource(cb, 0, nullptr, &gp, 0, 0);
            context->Dispatch((chunk + 127u) / 128u, 1u, 1u);
        }
        ID3D11ShaderResourceView* emptyS = nullptr;
        ID3D11UnorderedAccessView* emptyU = nullptr;
        context->CSSetShaderResources(0, 1, &emptyS);
        context->CSSetUnorderedAccessViews(0, 1, &emptyU, nullptr);
        checked(d3d11DeviceStatus(*device.Get()));
    }
    void ensureOutputPostShaders() {
        createCbBuffer(sizeof(D3DOutputPostGpuParams), outputPostConstants);
        compileShaderEntry(outputSharpenShader, "RawLab output post shader", kD3DOutputPostShader, "outputSharpen3x3");
        compileShaderEntry(quantizeTpdfShader, "RawLab output post shader", kD3DOutputPostShader, "quantizeTpdfUint8");
    }
    void runOutputSharpenResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, float strength,
                                  bool unbounded = false, uint32_t targetGamut = 0u) {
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
    void runQuantizeTpdfResident(Buffer& srcBuf, uint32_t w, uint32_t h, uint32_t channels, OwnedPixelBuffer& outBuf,
                                 uint32_t targetGamut = 0u) {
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

    void ensureSurfaceShaders() {
        createCbBuffer(sizeof(D3DSurfaceParams), surfaceConstants);
        if (!surfaceVs) {
            const auto vsBc = compileD3D11Shader(
                "RawLab surface vs", kD3DSurfaceShaderSource, "surfaceVs", "vs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
            checked(device->CreateVertexShader(vsBc.data(), vsBc.size(), nullptr, &surfaceVs));
        }
        if (!surfacePs) {
            const auto psBc = compileD3D11Shader(
                "RawLab surface ps", kD3DSurfaceShaderSource, "surfacePs", "ps_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
            checked(device->CreatePixelShader(psBc.data(), psBc.size(), nullptr, &surfacePs));
        }
        if (!surfaceStatsCs) {
            const auto csBc = compileD3D11Shader(
                "RawLab surface stats cs", kD3DSurfaceShaderSource, "surfaceStatsCs", "cs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
            checked(device->CreateComputeShader(csBc.data(), csBc.size(), nullptr, &surfaceStatsCs));
        }
        if (!surfaceRasterizer) {
            D3D11_RASTERIZER_DESC rd{};
            rd.FillMode = D3D11_FILL_SOLID;
            rd.CullMode = D3D11_CULL_NONE;
            rd.DepthClipEnable = TRUE;
            checked(device->CreateRasterizerState(&rd, &surfaceRasterizer));
        }
    }

    void flushAndWait() {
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

    void writeGpuSurfaceAndStats(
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

    size_t workspaceBytes() const noexcept {
        return tileSource.bytes + processing[0].bytes + processing[1].bytes + resized.bytes +
            geomOut.bytes + uint8Out.bytes + film.bytes + basicField.bytes +
            basicBaseField.bytes + basicTmpField.bytes + basicScratchField.bytes +
            dcpData.bytes + dcpInvalid.bytes + spAux1.bytes + spAux2.bytes + spField.bytes +
            filterDummy.bytes + filterProxyA.bytes + filterProxyTmp.bytes +
            filterProxyCore.bytes + filterProxyTail.bytes + filterGlowCombined.bytes +
            atmoAnalysis.bytes + atmoDark.bytes + atmoLuma.bytes + atmoTmp1.bytes +
            atmoTmp4A.bytes + atmoTmp4B.bytes + atmoHist.bytes + atmoState.bytes +
            atmoPartials.bytes + dehazeField.bytes + clarityField.bytes +
            chromaLab.bytes + chromaAb.bytes + chromaDelta.bytes + chromaCand.bytes +
            chromaTmp2.bytes + chromaTmp3.bytes + chromaScA.bytes + chromaScB.bytes +
            chromaGuidedA.bytes + chromaGuidedB.bytes + chromaPatchWork.bytes +
            chromaTileNoise.bytes + chromaProfile.bytes +
            spotHealDesc.bytes + spotHealAux.bytes +
            localMaskDesc.bytes + localMaskWork0.bytes + localMaskWork1.bytes + localMaskAux.bytes +
            surfaceStatsTotals.bytes + surfaceStatsClipDummy.bytes + surfaceStatsClipOut.bytes;
    }

    void trimDxgi() noexcept {
        if (context) {
            context->Flush();
        }
        if (!device) return;
        ComPtr<IDXGIDevice3> dxgi3;
        if (SUCCEEDED(device.As(&dxgi3)) && dxgi3) {
            dxgi3->Trim();
        }
    }

    void releaseSourceCache() noexcept {
        const bool hadSource = source.data != nullptr;
        revision = 0;
        sourceWidth = 0;
        sourceHeight = 0;
        source = {};
        basicFieldGpuKey = 0;
        dehazeGpuKey = 0;
        clarityGpuKey = 0;
        if (hadSource) {
            trimDxgi();
        }
    }
    // 缓冲只增不减、跨渲染保留；本次计划用不到的大块整幅组在总量吃紧时先放掉。
    // 带 GPU 缓存键的组（分析图、色调场、胶片光学代理）不动，它们只有几十 MB。
    void releaseGroupsOutside(uint64_t keepGroups) noexcept {
        auto drop = [keepGroups](GpuBufferGroup group) { return (keepGroups & gpuGroupBit(group)) == 0; };
        if (drop(GpuBufferGroup::Resized)) resized = {};
        if (drop(GpuBufferGroup::GeometryOut)) geomOut = {};
        if (drop(GpuBufferGroup::DirectUint8)) uint8Out = {};
        if (drop(GpuBufferGroup::SurfaceTarget)) surfaceStatsClipOut = {};
        if (drop(GpuBufferGroup::SpatialAux1)) spAux1 = {};
        if (drop(GpuBufferGroup::SpatialAux2)) spAux2 = {};
        if (drop(GpuBufferGroup::LocalMaskWork)) {
            localMaskWork0 = {};
            localMaskWork1 = {};
            localMaskAux = {};
        }
        if (drop(GpuBufferGroup::ChromaWork)) {
            chromaLab = {};
            chromaAb = {};
            chromaDelta = {};
            chromaTmp2 = {};
            chromaTmp3 = {};
            chromaScA = {};
            chromaScB = {};
        }
        if (drop(GpuBufferGroup::ChromaCandidate)) chromaCand = {};
        if (drop(GpuBufferGroup::ChromaGuided)) {
            chromaGuidedA = {};
            chromaGuidedB = {};
        }
        if (drop(GpuBufferGroup::ChromaPatches)) chromaPatchWork = {};
    }
    void releaseTransientAnalysisAndProxyBuffers() noexcept {
        atmoAnalysis = {};
        atmoDark = {};
        atmoLuma = {};
        atmoTmp1 = {};
        atmoTmp4A = {};
        atmoTmp4B = {};
        atmoHist = {};
        atmoState = {};
        atmoPartials = {};
        dehazeField = {};
        clarityField = {};
        dehazeGpuKey = 0;
        clarityGpuKey = 0;
        filterProxyA = {};
        filterProxyTmp = {};
        filterProxyCore = {};
        filterProxyTail = {};
        filterGlowCombined = {};
    }
    void releaseBandScratch() noexcept {
        const bool hadAny = (tileSource.data != nullptr) || (processing[0].data != nullptr) ||
            (processing[1].data != nullptr) || (spAux1.data != nullptr) || (spAux2.data != nullptr) ||
            (localMaskWork0.data != nullptr) || (localMaskWork1.data != nullptr) ||
            (localMaskAux.data != nullptr) || (localMaskDesc.data != nullptr) ||
            (spotHealDesc.data != nullptr) || (spotHealAux.data != nullptr);
        tileSource = {};
        processing[0] = {};
        processing[1] = {};
        spAux1 = {};
        spAux2 = {};
        localMaskWork0 = {};
        localMaskWork1 = {};
        localMaskAux = {};
        localMaskDesc = {};
        localMaskDescHash = 0u;
        localMaskDescNeedsSample = false;
        spotHealDesc = {};
        spotHealAux = {};
        spotHealGpuKey = 0u;
        if (hadAny) {
            trimDxgi();
        }
    }
    void releaseWorkspace() noexcept {
        tileSource = {};
        processing[0] = {};
        processing[1] = {};
        resized = {};
        geomOut = {};
        uint8Out = {};
        basicField = {};
        basicBaseField = {};
        basicTmpField = {};
        basicScratchField = {};
        cachedBasicField.reset();
        basicFieldGpuKey = 0;
        dcpData = {};
        cachedDcp.reset();
        currentDcpUniforms = {};
        dcpInvalid = {};
        spAux1 = {};
        spAux2 = {};
        spField = {};
        spotHealDesc = {};
        spotHealAux = {};
        spotHealGpuKey = 0;
        filterProxyA = {};
        filterProxyTmp = {};
        filterProxyCore = {};
        filterProxyTail = {};
        filterGlowCombined = {};
        atmoAnalysis = {};
        atmoDark = {};
        atmoLuma = {};
        atmoTmp1 = {};
        atmoTmp4A = {};
        atmoTmp4B = {};
        atmoHist = {};
        atmoState = {};
        atmoPartials = {};
        dehazeField = {};
        clarityField = {};
        dehazeGpuKey = 0;
        clarityGpuKey = 0;
        dehazeParamsCache = {};
        clarityParamsCache = {};
        chromaLab = {};
        chromaAb = {};
        chromaDelta = {};
        chromaCand = {};
        chromaTmp2 = {};
        chromaTmp3 = {};
        chromaScA = {};
        chromaScB = {};
        chromaGuidedA = {};
        chromaGuidedB = {};
        chromaPatchWork = {};
        chromaTileNoise = {};
        chromaProfile = {};
        surfaceStatsTotals = {};
        surfaceStatsClipDummy = {};
        surfaceStatsClipOut = {};
        localMaskDesc = {};
        localMaskWork0 = {};
        localMaskWork1 = {};
        localMaskAux = {};
        localMaskDescHash = 0;
        localMaskDescNeedsSample = false;
        staging.Reset();
        stagingBytes = 0;
        trimDxgi();
    }
};
D3D11PhotoRenderer::D3D11PhotoRenderer() = default;
D3D11PhotoRenderer::~D3D11PhotoRenderer() = default;
GpuRenderOutcome D3D11PhotoRenderer::renderWithOutcome(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    return renderWithOutcome(GpuSourceSpan::fromImageData(input), inputSpace, params, width, height, revision, output);
}
GpuRenderOutcome D3D11PhotoRenderer::renderWithOutcome(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    try {
        (void)renderWithTierRetries(input, inputSpace, params, width, height, revision, output, outcome);
    } catch (const std::bad_alloc& error) {
        outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
        OutputDebugStringA(outcome.message.c_str());
    }
    return outcome;
}
GpuRenderOutcome D3D11PhotoRenderer::renderToSurface(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, const GpuSurfaceDesc& surface, GpuRenderStatsRequest* stats, uint64_t revision) {
    RenderParams copy = params;
    copy.outputTarget = RenderOutputTarget::GpuSurface;
    copy.outputFormat = RenderOutputFormat::RGBA8;
    copy.directOutBuffer = nullptr;
    copy.gpuSurface = &surface;
    copy.gpuStats = stats;
    ImageData unusedOutput;
    return renderWithOutcome(input, inputSpace, copy, surface.width, surface.height, revision, unusedOutput);
}
bool D3D11PhotoRenderer::render(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    return renderWithTierRetries(GpuSourceSpan::fromImageData(input), inputSpace, params, width, height, revision,
        output, outcome);
}

bool D3D11PhotoRenderer::renderWithTierRetries(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output,
    GpuRenderOutcome& outcome) {
    lastReport_ = {};
    deviceOomTierMask_ = simulatedDeviceOomTierMask();
    bool rendered = false;
    bool planned = false;
    std::string lastOomMessage;
    const GpuTierRetryResult result = runWithGpuTierStepDown([&](GpuExecutionTier minTier, GpuExecutionPlan& plan) {
        tierFloor_ = minTier;
        rendered = renderImpl(input, inputSpace, params, width, height, revision, output, outcome);
        const bool attemptPlanned = impl_ && impl_->lastPlanValid;
        planned = planned || attemptPlanned;
        plan = attemptPlanned ? impl_->lastPlan : GpuExecutionPlan{};
        if (outcome.fault != GpuBackendFault::VramBudget) return GpuTierAttempt::Done;
        if (outcome.failure == GpuFailureKind::OutOfMemory) {
            if (impl_) {
                impl_->releaseSourceCache();
                impl_->releaseWorkspace();
            }
            lastOomMessage = outcome.message;
            return GpuTierAttempt::DeviceOutOfMemory;
        }
        return minTier == GpuExecutionTier::Resident ? GpuTierAttempt::Done : GpuTierAttempt::NoTier;
    });
    tierFloor_ = GpuExecutionTier::Resident;
    if (result.exhausted) {
        rendered = false;
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
            "Direct3D 11 video memory exhausted at every execution tier (" + std::to_string(result.retries) +
            " step-down retries)" + (lastOomMessage.empty() ? std::string() : ": " + lastOomMessage)};
        OutputDebugStringA(outcome.message.c_str());
    }
    if (planned) {
        lastReport_ = gpuExecutionReport(result, impl_ ? impl_->budget : defaultD3D11MemoryBudget(kPhotoTileBytes),
            rendered && outcome.succeeded());
    }
    return rendered && outcome.succeeded();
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

size_t D3D11PhotoRenderer::residentBudgetBytes() const noexcept {
    return impl_ ? static_cast<size_t>(impl_->budget.residentBudgetBytes) : 0u;
}

GpuMemoryBudget D3D11PhotoRenderer::memoryBudget() const noexcept {
    return impl_ ? impl_->budget : defaultD3D11MemoryBudget(kPhotoTileBytes);
}

GpuExecutionPlan D3D11PhotoRenderer::lastExecutionPlan() const noexcept {
    return impl_ ? impl_->lastPlan : GpuExecutionPlan{};
}

GpuExecutionReport D3D11PhotoRenderer::lastExecutionReport() const noexcept {
    return lastReport_;
}

uint64_t D3D11PhotoRenderer::deviceMemoryLiveBytes() const noexcept {
    return impl_ && impl_->ledger ? impl_->ledger->liveDeviceBytes() : 0u;
}

uint64_t D3D11PhotoRenderer::deviceMemoryPeakBytes() const noexcept {
    return impl_ && impl_->ledger ? impl_->ledger->peakDeviceBytes() : 0u;
}

void D3D11PhotoRenderer::resetDeviceMemoryPeak() noexcept {
    if (impl_ && impl_->ledger) impl_->ledger->resetPeak();
}

bool D3D11PhotoRenderer::lastRenderResident() const noexcept {
    return impl_ ? impl_->lastResident : false;
}

size_t D3D11PhotoRenderer::sourceCacheBytes() const noexcept {
    return impl_ ? impl_->source.bytes : 0u;
}

size_t D3D11PhotoRenderer::workspaceBytes() const noexcept {
    return impl_ ? impl_->workspaceBytes() : 0u;
}

void* D3D11PhotoRenderer::d3d11DeviceHandle() const noexcept {
    return impl_ ? impl_->device.Get() : nullptr;
}

void* D3D11PhotoRenderer::d3d11ContextHandle() const noexcept {
    return impl_ ? impl_->context.Get() : nullptr;
}

bool D3D11PhotoRenderer::adapterLuid(uint32_t& outLow, int32_t& outHigh) const noexcept {
    if (!impl_ || !impl_->hasAdapterLuid) {
        outLow = 0u;
        outHigh = 0;
        return false;
    }
    outLow = static_cast<uint32_t>(impl_->adapterLuid.LowPart);
    outHigh = static_cast<int32_t>(impl_->adapterLuid.HighPart);
    return true;
}

bool D3D11PhotoRenderer::isHardwareAdapter() const noexcept {
    return impl_ && impl_->device && !impl_->isSoftwareAdapter;
}

bool D3D11PhotoRenderer::fitsDefaultResidentBudget(uint32_t width, uint32_t height, GpuStageSet stages) noexcept {
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) {
        return false;
    }
    return planGpuExecution(stages, GpuPlanSize::uniform(width, height), defaultD3D11MemoryBudget(kPhotoTileBytes))
        .tier == GpuExecutionTier::Resident;
}

bool D3D11PhotoRenderer::fitsResidentBudget(uint32_t width, uint32_t height, GpuStageSet stages) const noexcept {
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) {
        return false;
    }
    const GpuMemoryBudget budget = impl_ ? impl_->currentBudget() : defaultD3D11MemoryBudget(kPhotoTileBytes);
    return planGpuExecution(stages, GpuPlanSize::uniform(width, height), budget).tier == GpuExecutionTier::Resident;
}

bool D3D11PhotoRenderer::supportsDefaultExecutionPlan(uint32_t width, uint32_t height, GpuStageSet stages) noexcept {
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) {
        return false;
    }
    return planGpuExecution(stages, GpuPlanSize::uniform(width, height), defaultD3D11MemoryBudget(kPhotoTileBytes))
        .tier != GpuExecutionTier::Unsupported;
}

bool D3D11PhotoRenderer::supportsExecutionPlan(uint32_t width, uint32_t height, GpuStageSet stages) const noexcept {
    if (width == 0u || height == 0u || width > 65535u || height > 65535u) {
        return false;
    }
    const GpuMemoryBudget budget = impl_ ? impl_->currentBudget() : defaultD3D11MemoryBudget(kPhotoTileBytes);
    return planGpuExecution(stages, GpuPlanSize::uniform(width, height), budget).tier != GpuExecutionTier::Unsupported;
}

bool D3D11PhotoRenderer::renderImpl(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output,
    GpuRenderOutcome& outcome) {
    outcome = {};
    // 计划之前的早返回不能留下上一次渲染的计划，否则 lastExecutionPlan() 会描述别的图。
    if (impl_) {
        impl_->lastPlan = {};
        impl_->lastPlanValid = false;
    }
    if (params.outputTarget == RenderOutputTarget::GpuSurface && params.gpuSurface == nullptr) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Missing GPU surface descriptor"};
        return false;
    }
    const bool analogActive = params.analog.active();
    const bool suppressBaseLook = params.analog.filmEnabled;
    if (!suppressBaseLook && params.lut && params.lut->requiresCPU()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, "LUT requires CPU evaluation"};
        return false;
    }
    const bool useDcp = !suppressBaseLook && params.dcp && params.lutStrength > 0.0f;
    const bool useLut = !suppressBaseLook && params.lut && params.lutStrength > 0.0f;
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
    const bool otherNativeFilters = defringeActive || params.atmosphere.active() || sharpenV2Active ||
        params.effects.active() || params.filmOptics.active() || params.chromaDenoise != 0 ||
        params.noiseReduction > 0 || params.sharpening > 0 || params.preserveSourceResolution ||
        params.roiMap.active();
    const bool nativeFilters = otherNativeFilters || analogActive;
    const bool earlyResizeAnalog = analogActive && !otherNativeFilters &&
        params.intent == RenderIntent::Preview &&
        !(params.applyGeometryOnGpu && params.geometry.active()) &&
        (width != static_cast<uint32_t>(input.width) || height != static_cast<uint32_t>(input.height));
    size_t inputCount = 0;
    size_t targetCount = 0;
    if (!input.valid() || width == 0 || height == 0 || width > 65535 || height > 65535 ||
        !checkedPixelCount(static_cast<uint32_t>(input.width), static_cast<uint32_t>(input.height), &inputCount) ||
        !checkedPixelCount(width, height, &targetCount) ||
        (nativeFilters && (input.width > 65535 || input.height > 65535)) ||
        !params.validForGpu()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Image dimensions or parameters exceed Direct3D 11 limits"};
        return false;
    }
    if (analogActive) {
        if (!analogSupportsD3d11Gpu()) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "RawLab Analog Direct3D 11 backend is unavailable"};
            return false;
        }
        const uint32_t analogW = earlyResizeAnalog ? width : static_cast<uint32_t>(input.width);
        const uint32_t analogH = earlyResizeAnalog ? height : static_cast<uint32_t>(input.height);
        constexpr uint64_t kAnalogD3d11MaxRgbBytes = 512ull * 1024ull * 1024ull;
        constexpr uint32_t kAnalogD3d11MaxTexDim = 16384u;
        const uint64_t analogBytes = static_cast<uint64_t>(analogW) * static_cast<uint64_t>(analogH) * sizeof(RGB);
        if (analogW > kAnalogD3d11MaxTexDim || analogH > kAnalogD3d11MaxTexDim || analogBytes > kAnalogD3d11MaxRgbBytes) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Image exceeds Direct3D 11 RawLab Analog buffer budget"};
            return false;
        }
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
        c.deviceOomTierMask = deviceOomTierMask_;
        ComPtr<ID3D11Texture2D> sharedTex;
        D3D11_TEXTURE2D_DESC sharedTexDesc{};
        if (params.gpuSurface != nullptr) {
            const GpuSurfaceDesc* gs = params.gpuSurface;
            if (gs->kind != GpuSurfaceKind::D3D11SharedHandle || gs->nativeHandle == nullptr ||
                gs->width != width || gs->height != height ||
                (gs->pixelFormat != 3u && gs->pixelFormat != 1u)) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Unsupported target surface descriptor for Direct3D 11"};
                return false;
            }
            if (c.isSoftwareAdapter) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::NoAdapter,
                    "Direct3D 11 software/WARP adapter cannot share DXGI surfaces"};
                return false;
            }
            if ((gs->adapterLuidLow != 0u || gs->adapterLuidHigh != 0) && c.hasAdapterLuid &&
                (gs->adapterLuidLow != static_cast<uint32_t>(c.adapterLuid.LowPart) ||
                 gs->adapterLuidHigh != static_cast<int32_t>(c.adapterLuid.HighPart))) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "DXGI shared surface adapter LUID mismatch"};
                return false;
            }
            const HRESULT openHr = c.device->OpenSharedResource(
                static_cast<HANDLE>(gs->nativeHandle), IID_PPV_ARGS(sharedTex.GetAddressOf()));
            if (FAILED(openHr) || !sharedTex) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Failed to open DXGI shared D3D11 surface handle"};
                return false;
            }
            sharedTex->GetDesc(&sharedTexDesc);
            const DXGI_FORMAT expectedFmt = (gs->pixelFormat == 3u)
                ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
            if (sharedTexDesc.Width != width || sharedTexDesc.Height != height ||
                sharedTexDesc.Format != expectedFmt) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "DXGI shared surface dimensions or pixel format mismatch"};
                return false;
            }
        }
        std::unique_ptr<ScopedFilterContext> localFilterScope;
        if (auto* extCtx = ScopedFilterContext::current()) {
            if (extCtx->nativeDevice != c.device.Get() || extCtx->nativeQueue != c.context.Get()) {
                extCtx->device.reset();
                extCtx->nativeDevice = c.device.Get();
                extCtx->nativeQueue = c.context.Get();
            }
        } else {
            c.ownedFilterCtx.nativeDevice = c.device.Get();
            c.ownedFilterCtx.nativeQueue = c.context.Get();
            localFilterScope = std::make_unique<ScopedFilterContext>(&c.ownedFilterCtx);
        }

        Parameters p{};
        const ColorConverter::Matrix3x3 identity{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
        const auto toSrgb = params.hasCustomToSrgb
            ? params.customToSrgb
            : (inputSpace == ColorSpace::sRGB ? identity
                : ColorConverter::getConversionMatrix(inputSpace, ColorSpace::sRGB));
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
        const uint32_t targetGamut = static_cast<uint32_t>(targetGamutFromExportColorSpace(params.exportColorSpace));
        p.curveFlags[3] = (usesSceneGamutCompression(params.processingVersion) ? 1u : 0u) |
                          ((targetGamut & 3u) << 1u);
        std::memcpy(p.parametricAmps, parametric.amps, sizeof(parametric.amps));
        std::memcpy(p.parametricSplits, parametric.splits, sizeof(parametric.splits));
        p.control[1]=params.hsl.active();
        p.toneControls[0]=params.toneControls.blackPoint; p.toneControls[1]=params.toneControls.whitePoint;
        p.toneControls[2]=params.toneControls.vibrance;
        float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(params.roiMap, roiRect);

        bool buildBasicFieldOnGpu = false;
        uint32_t gpuBasicFieldW = 1u;
        uint32_t gpuBasicFieldH = 1u;
        bool btActive = false;
        if (params.basicV3 && params.basicTone.active()) {
            btActive = true;
            if (!params.computeBasicToneFieldOnGpu && params.basicToneField && !params.basicToneField->empty()) {
                gpuBasicFieldW = static_cast<uint32_t>(params.basicToneField->width);
                gpuBasicFieldH = static_cast<uint32_t>(params.basicToneField->height);
                c.setBasicToneField(params);
            } else {
                buildBasicFieldOnGpu = true;
                const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : input.width;
                const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : input.height;
                const double scale = std::min(1.0, 768.0 / std::max(1, std::max(diagW, diagH)));
                gpuBasicFieldW = static_cast<uint32_t>(
                    std::max(1, std::min(input.width, static_cast<int>(std::lround(diagW * scale)))));
                gpuBasicFieldH = static_cast<uint32_t>(
                    std::max(1, std::min(input.height, static_cast<int>(std::lround(diagH * scale)))));
            }
        } else {
            c.setBasicToneField(params);
        }
        p.basicV3[0] = params.basicV3 ? 1u : 0u;
        p.basicV3[1] = btActive ? 1u : 0u;
        p.basicV3[2] = btActive ? gpuBasicFieldW : 1u;
        p.basicV3[3] = btActive ? gpuBasicFieldH : 1u;
        p.basicTone[0] = btActive ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f;
        p.basicTone[1] = btActive ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f;
        p.basicTone[2] = roiRect[0];
        p.basicTone[3] = roiRect[1];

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
        const uint32_t inputW = static_cast<uint32_t>(input.width);
        const uint32_t inputH = static_cast<uint32_t>(input.height);
        const bool doGeom = params.applyGeometryOnGpu && params.geometry.active();
        const bool earlyResize = (params.intent == RenderIntent::Preview && !nativeFilters && !doGeom &&
            (width != inputW || height != inputH)) || earlyResizeAnalog;
        const uint32_t pw = earlyResize ? width : inputW;
        const uint32_t ph = earlyResize ? height : inputH;
        size_t processingCount = 0;
        if (!checkedPixelCount(pw, ph, &processingCount)) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Processing pixel count exceeds Direct3D 11 32-bit limit"};
            return false;
        }
        uint32_t geomW = pw, geomH = ph;
        D3DGeomCanvas geomCanvas{};
        if (doGeom) {
            geomCanvas = buildD3DGeomCanvas(pw, ph, params.geometry);
            geomW = geomCanvas.outWidth;
            geomH = geomCanvas.outHeight;
        }
        size_t geomCount = 0;
        if (!checkedPixelCount(geomW, geomH, &geomCount) || geomW > 65535 || geomH > 65535) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Geometry output dimensions exceed Direct3D 11 limits"};
            return false;
        }
        {
            GpuPlanSize planSize;
            planSize.sourceWidth = inputW;
            planSize.sourceHeight = inputH;
            planSize.workWidth = pw;
            planSize.workHeight = ph;
            planSize.geometryWidth = geomW;
            planSize.geometryHeight = geomH;
            planSize.outputWidth = width;
            planSize.outputHeight = height;
            planSize.analysisWidth = params.atmosphereSourceWidth > 0
                ? static_cast<uint32_t>(params.atmosphereSourceWidth) : inputW;
            planSize.analysisHeight = params.atmosphereSourceHeight > 0
                ? static_cast<uint32_t>(params.atmosphereSourceHeight) : inputH;
            c.budget = c.currentBudget();
            c.lastPlan = planGpuExecution(photoGpuStages(params, geomW != width || geomH != height), planSize,
                c.budget, tierFloor_);
            c.lastPlanValid = true;
        }
        const size_t srcBytes = inputCount * sizeof(RGB);
        const uint32_t directChannels = (params.outputFormat == RenderOutputFormat::RGBA8) ? 4u : 3u;
        // #933 G2/G3：能分带的配方仍按旧规则（每个缓冲 <= 显存 / 16）选择 T0 或 T2；含局部蒙版、污点修复
        // 的配方依次尝试 T0 整幅常驻与 T1 部分常驻（前段线性阶段常驻、后段分带）；共享纹理输出只支持 T0。
        // 仍放不下时下面两条拒绝保持原文，Auto 退 CPU、Force 失败。
        const bool fullResident = c.lastPlan.tier == GpuExecutionTier::Resident;
        const bool partialResident = c.lastPlan.tier == GpuExecutionTier::PartialResident;
        const bool bandedPreLook = c.lastPlan.tier == GpuExecutionTier::Banded;

        // #933 G5：计划器判定没有放得下的层级时全部报告 VRAM budget（回退原因 15），前段与共享纹理沿用既有文案。
        if (c.lastPlan.tier == GpuExecutionTier::Unsupported) {
            if (tierFloor_ != GpuExecutionTier::Resident) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                    "No Direct3D 11 execution tier fits after a device out-of-memory step-down"};
            } else if (params.hasPreLookLinearStages()) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                    "Pre-look linear stages require full Direct3D 11 resident buffers"};
            } else if (params.gpuSurface != nullptr) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                    "Image exceeds Direct3D 11 resident surface budget"};
            } else {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                    "No Direct3D 11 execution tier fits the available video memory budget"};
            }
            return false;
        }
        if (params.gpuSurface != nullptr && !fullResident) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::VramBudget,
                "Image exceeds Direct3D 11 resident surface budget"};
            return false;
        }
        (void)bandedPreLook;

        // 与 CPU 参考链（photo_pipeline_stages.cpp）和 Metal 分带一致的基础色调场 CPU 建场顺序：
        // DisplayBuffer 且开启相机校准时在校准之后建场，否则在矩阵与曝光/白平衡之后、校准之前建场。
        auto buildAndUploadBasicField = [&](const RGB* srcPixels, int srcW, int srcH,
                                            const ColorConverter::Matrix3x3& mat, const RGB& exposureWb,
                                            bool applyCalibBeforeField, Parameters& targetParams) {
            const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : srcW;
            const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : srcH;
            const PreparedCameraCalibration prepCal = prepareCameraCalibration(params.calibration);
            const BasicToneV3Field field = (applyCalibBeforeField && prepCal.active)
                ? buildBasicToneV3Field(srcPixels, srcW, srcH, mat, exposureWb,
                    +[](const RGB& linear, const void* ctx) -> RGB {
                        return applyCameraCalibrationPixel(
                            linear, *static_cast<const PreparedCameraCalibration*>(ctx));
                    }, &prepCal, diagW, diagH)
                : buildBasicToneV3Field(srcPixels, srcW, srcH, mat, exposureWb, diagW, diagH);
            const size_t n = field.slope.size();
            std::vector<float> packed(n * 2u);
            for (size_t i = 0; i < n; ++i) {
                packed[i * 2u] = field.slope[i];
                packed[i * 2u + 1u] = field.intercept[i];
            }
            targetParams.basicV3[2] = static_cast<uint32_t>(field.width);
            targetParams.basicV3[3] = static_cast<uint32_t>(field.height);
            c.cachedBasicField.reset();
            c.basicFieldGpuKey = 0;
            c.allocateTyped(c.basicField, n, sizeof(float) * 2u, false);
            c.writeBytes(c.basicField, packed.data(), packed.size() * sizeof(float));
            if (params.basicToneFieldBuildCounter) {
                ++(*params.basicToneFieldBuildCounter);
            }
        };
        auto buildBasicFieldCpuFallback = [&]() {
            const RGB unitWb = params.computeBasicToneFieldOnGpu ? params.basicToneGpuUnitWB : RGB{1.0f, 1.0f, 1.0f};
            const float scalarExp = params.computeBasicToneFieldOnGpu ? params.basicToneGpuScalarExposure : 1.0f;
            const RGB exposureWb(scalarExp * unitWb.r, scalarExp * unitWb.g, scalarExp * unitWb.b);
            buildAndUploadBasicField(input.pixels, input.width, input.height, toSrgb, exposureWb,
                params.basicToneGpuAfterCalibration, p);
        };

        // T0 与 T1 共用的前段污点修复 [3] + 校准与基础色调场建场顺序 [4a]：
        // 统一先完成污点修复再建基础色调场，DisplayBuffer+校准时先校准再建场，与 CPU 参考一致。
        auto runSpotHealAndPrepareBasicTone = [&](Buffer*& cur, auto&& nextSlot, Parameters& pId) {
            if (params.spotHeal.active()) {
                std::vector<ResolvedSpotHealItem> localResolved;
                const std::vector<ResolvedSpotHealItem>* resolvedPtr =
                    Impl::resolveSpotHealItems(input, toSrgb, p.exposureStrength, params, localResolved);
                const auto packedSpot = packSpotHealGpuDescriptor(
                    pw, ph, params.roiMap, params.spotHeal, *resolvedPtr, params.spotHealAuxPatches.get(),
                    usesSceneGamutCompression(params.processingVersion));
                if (packedSpot.valid && !packedSpot.items.empty()) {
                    c.ensureSpotHealShader();
                    if (c.spotHealGpuKey != packedSpot.hash ||
                        c.spotHealDesc.bytes < packedSpot.descWords.size() * sizeof(uint32_t)) {
                        c.allocateTyped(c.spotHealDesc, packedSpot.descWords.size(), sizeof(uint32_t), false);
                        c.writeBytes(c.spotHealDesc, packedSpot.descWords.data(), packedSpot.descWords.size() * sizeof(uint32_t));
                        if (!packedSpot.auxPixels.empty()) {
                            c.allocateTyped(c.spotHealAux, packedSpot.auxPixels.size(), sizeof(float), false);
                            c.writeBytes(c.spotHealAux, packedSpot.auxPixels.data(), packedSpot.auxPixels.size() * sizeof(float));
                        } else {
                            const float dummyZero = 0.0f;
                            c.allocateTyped(c.spotHealAux, 1u, sizeof(float), false);
                            c.writeBytes(c.spotHealAux, &dummyZero, sizeof(float));
                        }
                        c.spotHealGpuKey = packedSpot.hash;
                    }
                    if (packedSpot.items.size() == 1u) {
                        const auto& gi = packedSpot.items[0];
                        Buffer& dst = nextSlot();
                        c.dispatchSpotHeal({3u, 0u, pw, ph, gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1},
                            *cur, dst, pw, ph);
                        cur = &dst;
                    } else {
                        Buffer& initDst = nextSlot();
                        c.dispatchSpotHeal({0u, 0u, pw, ph, 0u, 0u, pw, ph}, *cur, initDst, pw, ph);
                        for (size_t k = 0; k < packedSpot.items.size(); ++k) {
                            const auto& gi = packedSpot.items[k];
                            const uint32_t bw = gi.bboxX1 - gi.bboxX0;
                            const uint32_t bh = gi.bboxY1 - gi.bboxY0;
                            Buffer& dst = nextSlot();
                            c.dispatchSpotHeal({2u, static_cast<uint32_t>(k), pw, ph, gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1},
                                *cur, dst, bw, bh);
                            cur = &dst;
                            if (k + 1u < packedSpot.items.size()) {
                                Buffer& syncDst = nextSlot();
                                c.dispatchSpotHeal({1u, 0u, pw, ph, gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1},
                                    *cur, syncDst, bw, bh);
                            }
                        }
                    }
                }
            }

            // [4a] Calibration & deferred BasicToneV3 after SpotHeal [3].
            pId = p;
            for (int r = 0; r < 3; ++r) {
                for (int col = 0; col < 3; ++col) {
                    pId.toSrgb[r][col] = (r == col) ? 1.0f : 0.0f;
                }
            }
            pId.exposureStrength[0] = 1.0f;
            pId.exposureStrength[1] = 1.0f;
            pId.exposureStrength[2] = 1.0f;
            static const ColorConverter::Matrix3x3 idMat{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
            if (buildBasicFieldOnGpu) {
                const uint32_t postFieldW = std::min(pw, gpuBasicFieldW);
                const uint32_t postFieldH = std::min(ph, gpuBasicFieldH);
                pId.basicV3[1] = 1u;
                pId.basicV3[2] = postFieldW;
                pId.basicV3[3] = postFieldH;
            }

            if (params.basicToneGpuAfterCalibration) {
                if ((csParams.csFlags[0] & 1u) != 0u) {
                    c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csParams, 0, 0);
                    Parameters pCal = pId;
                    pCal.basicV3[1] = 0u;
                    Buffer& calDst = nextSlot();
                    c.dispatch(*cur, calDst, pCal, 4u, pw, ph, pw, ph, 0u, 0u, ph, 1u);
                    cur = &calDst;
                }
                if (buildBasicFieldOnGpu) {
                    c.buildBasicFieldGpu(*cur, pw, ph, pId.basicV3[2], pId.basicV3[3], idMat, RGB{1.0f, 1.0f, 1.0f}, 1.0f, 0ULL, params);
                }
                ColorScienceGpuParams csNoCalib = csParams;
                csNoCalib.csFlags[0] = 0u;
                c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csNoCalib, 0, 0);
            } else {
                if (buildBasicFieldOnGpu) {
                    c.buildBasicFieldGpu(*cur, pw, ph, pId.basicV3[2], pId.basicV3[3], idMat, RGB{1.0f, 1.0f, 1.0f}, 1.0f, 0ULL, params);
                }
                c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csParams, 0, 0);
            }
        };

        auto mapAnalogGpuError = [&](RenderStatus st, const char* stageName) -> bool {
            if (st == RenderStatus::Ok) return true;
            if (st == RenderStatus::Cancelled) {
                outcome = {GpuFailureKind::Cancelled, GpuBackendFault::None, "Cancelled"};
                return false;
            }
            if (st == RenderStatus::LicenseRequired) {
                outcome = {GpuFailureKind::LicenseRequired, GpuBackendFault::None, "RawLab Analog license required"};
                return false;
            }
            if (st == RenderStatus::OutOfMemory) {
                outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, stageName};
                return false;
            }
            if (st == RenderStatus::Unsupported) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, stageName};
                return false;
            }
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError, stageName};
            return false;
        };

        if (fullResident) {
            if (c.ledger && c.budget.residentBudgetBytes > 0 &&
                c.ledger->liveDeviceBytes() + c.lastPlan.residentDeviceBytes > c.budget.residentBudgetBytes) {
                c.releaseGroupsOutside(c.lastPlan.residentGroups);
            }
            if (input.width > 65535 || input.height > 65535) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Source dimensions exceed Direct3D 11 65535 filter limit"};
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            const uint32_t stageMode = earlyResize ? 0u : 4u;
            const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(pw);
            const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(ph);
            const bool cacheHit = revision != 0 && revision == c.revision &&
                input.width == c.sourceWidth && input.height == c.sourceHeight &&
                c.source.bytes >= srcBytes;
            if (!cacheHit) {
                c.revision = 0;
                if (revision != 0) {
                    c.basicFieldGpuKey = 0;
                    c.dehazeGpuKey = 0;
                    c.clarityGpuKey = 0;
                }
                c.allocate(c.source, inputCount, false);
                c.write(c.source, input.pixels, inputCount);
                ++c.sourceUploads;
                c.revision = revision;
                c.sourceWidth = input.width;
                c.sourceHeight = input.height;
            }
            uint64_t sourceFingerprint = revision;
            if (sourceFingerprint == 0 && (buildBasicFieldOnGpu || dehazeActive || clarityActive)) {
                sourceFingerprint = 14695981039346656037ull;
                sourceFingerprint = fnvHashVal(sourceFingerprint, input.width);
                sourceFingerprint = fnvHashVal(sourceFingerprint, input.height);
                const size_t step = inputCount <= 65536u ? 1u : std::max<size_t>(1u, inputCount / 4096u);
                for (size_t i = 0; i < inputCount; i += step) {
                    sourceFingerprint = fnvHashVal(sourceFingerprint, input.pixels[i]);
                }
                if (inputCount > 0) {
                    sourceFingerprint = fnvHashVal(sourceFingerprint, input.pixels[inputCount - 1u]);
                }
                if (sourceFingerprint == 0) sourceFingerprint = 1u;
            }
            if (buildBasicFieldOnGpu && !params.hasPreLookLinearStages()) {
                if (params.basicToneGpuAfterCalibration && (csParams.csFlags[0] & 1u) != 0u) {
                    buildBasicFieldCpuFallback();
                } else {
                    const RGB unitWb = params.computeBasicToneFieldOnGpu ? params.basicToneGpuUnitWB : RGB{1.0f, 1.0f, 1.0f};
                    const float scalarExp = params.computeBasicToneFieldOnGpu ? params.basicToneGpuScalarExposure : 1.0f;
                    c.buildBasicFieldGpu(c.source, inputW, inputH, gpuBasicFieldW, gpuBasicFieldH,
                        toSrgb, unitWb, scalarExp, sourceFingerprint, params);
                }
            }

            Buffer* cur = &c.source;
            auto nextSlot = [&]() -> Buffer& {
                return cur == &c.processing[0] ? c.processing[1] : c.processing[0];
            };

            uint64_t dehazeKey = 0;
            if (sourceFingerprint != 0 && (dehazeActive || clarityActive)) {
                dehazeKey = 14695981039346656037ull;
                dehazeKey = fnvHashVal(dehazeKey, sourceFingerprint);
                dehazeKey = fnvHashVal(dehazeKey, pw);
                dehazeKey = fnvHashVal(dehazeKey, ph);
                dehazeKey = fnvHashVal(dehazeKey, diagSrcW);
                dehazeKey = fnvHashVal(dehazeKey, diagSrcH);
                dehazeKey = fnvHashVal(dehazeKey, params.processingVersion);
                dehazeKey = fnvHashVal(dehazeKey, toSrgb);
                dehazeKey = fnvHashVal(dehazeKey, toFilm);
                dehazeKey = fnvHashVal(dehazeKey, exposure);
                dehazeKey = fnvHashVal(dehazeKey, params.relativeWB);
                dehazeKey = fnvHashVal(dehazeKey, params.displayInput);
                dehazeKey = fnvHashVal(dehazeKey, params.calibration);
                dehazeKey = fnvHashVal(dehazeKey, params.basicV3);
                dehazeKey = fnvHashVal(dehazeKey, params.basicTone);
                dehazeKey = fnvHashVal(dehazeKey, params.defringe);
                dehazeKey = fnvHashVal(dehazeKey, hashLocalMaskStack(params.localMasks));
                dehazeKey = fnvHashVal(dehazeKey, fnvHashSpotHeal(params.spotHeal));
                dehazeKey = fnvHashVal(dehazeKey, params.roiMap);
                const void* lutPtr = params.lut.get();
                const void* dcpPtr = params.dcp.get();
                dehazeKey = fnvHashVal(dehazeKey, lutPtr);
                dehazeKey = fnvHashVal(dehazeKey, dcpPtr);
                dehazeKey = fnvHashVal(dehazeKey, p.exposureStrength[3]);
                dehazeKey = fnvHashVal(dehazeKey, params.analog.diffusionEnabled);
                dehazeKey = fnvHashVal(dehazeKey, params.analog.filmEnabled);
                dehazeKey = fnvHashVal(dehazeKey, targetGamut);
                if (analogActive) {
                    dehazeKey = fnvHashVal(dehazeKey, params.exifFocal35mm);
                    for (unsigned char ch : params.analog.diffusionJson) dehazeKey = fnvHashVal(dehazeKey, ch);
                    for (unsigned char ch : params.analog.filmJson) dehazeKey = fnvHashVal(dehazeKey, ch);
                }
            }

            bool builtGpuDehaze = false;
            uint32_t builtDehazeAw = 0, builtDehazeAh = 0;
            uint64_t builtDehazeKey = 0;
            auto applyDehazeResident = [&]() {
                SpatialGpuParams spDehaze{};
                spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                spDehaze.strength = params.atmosphere.dehaze;
                Buffer* fieldOverride = nullptr;
                std::vector<float> dehazeData;
                if (params.precomputedDehaze && !params.precomputedDehaze->slope.empty()) {
                    packDehazeAnalysisBuffer(*params.precomputedDehaze, dehazeData, spDehaze);
                } else {
                    const double scale = std::min(1.0, 1024.0 / std::max(1, std::max(diagSrcW, diagSrcH)));
                    const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcW * scale))));
                    const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcH * scale))));
                    const size_t atmoCount = static_cast<size_t>(aw) * ah;
                    const size_t dehazeBytes = (atmoCount * 3u + 3u) * sizeof(float);
                    const bool basicV3Atmo = usesBasicV3Controls(params.processingVersion);
                    const bool gpuHit = dehazeKey != 0 && c.dehazeGpuKey == dehazeKey && c.dehazeField.bytes >= dehazeBytes;
                    const bool cpuCacheHit = !gpuHit && params.dehazeCache && dehazeKey != 0 &&
                        params.dehazeCache->fingerprint == dehazeKey &&
                        params.dehazeCache->width == static_cast<int>(aw) &&
                        params.dehazeCache->height == static_cast<int>(ah) &&
                        params.dehazeCache->slope.size() == atmoCount &&
                        params.dehazeCache->intercept.size() == atmoCount &&
                        params.dehazeCache->variance.size() == atmoCount;
                    if (gpuHit) {
                        spDehaze = c.dehazeParamsCache;
                        spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                        spDehaze.strength = params.atmosphere.dehaze;
                        fieldOverride = &c.dehazeField;
                    } else if (cpuCacheHit) {
                        packDehazeAnalysisBuffer(*params.dehazeCache, dehazeData, spDehaze);
                        c.allocateTyped(c.dehazeField, dehazeData.size(), sizeof(float), true);
                        c.writeBytes(c.dehazeField, dehazeData.data(), dehazeData.size() * sizeof(float));
                        c.dehazeGpuKey = dehazeKey;
                        c.dehazeParamsCache = spDehaze;
                        fieldOverride = &c.dehazeField;
                    } else {
                        c.buildDehazeAnalysisGpu(*cur, pw, ph, aw, ah, basicV3Atmo, spDehaze);
                        spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                        spDehaze.strength = params.atmosphere.dehaze;
                        c.dehazeGpuKey = dehazeKey;
                        c.dehazeParamsCache = spDehaze;
                        fieldOverride = &c.dehazeField;
                        if (params.dehazeCache) {
                            ++params.dehazeCache->builds;
                            builtGpuDehaze = true;
                            builtDehazeAw = aw;
                            builtDehazeAh = ah;
                            builtDehazeKey = dehazeKey;
                        }
                    }
                }
                fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                Buffer& dst = nextSlot();
                c.runSpatialResident(*cur, dst, pw, ph, spDehaze, fieldOverride ? nullptr : &dehazeData, fieldOverride);
                cur = &dst;
            };

            const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
                ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
            if (params.hasPreLookLinearStages()) {
                // [2] Matrix * exposureWB only (Calibration & BasicToneV3 deferred past SpotHeal [3]).
                Parameters pStage2 = p;
                pStage2.basicV3[1] = 0u;
                ColorScienceGpuParams csZero = csParams;
                csZero.csFlags[0] = 0u;
                c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csZero, 0, 0);
                Buffer& stage2Dst = nextSlot();
                c.dispatch(*cur, stage2Dst, pStage2, stageMode, inputW, inputH, pw, ph, 0u, 0u, ph, 1u);
                cur = &stage2Dst;

                Parameters pId{};
                runSpotHealAndPrepareBasicTone(cur, nextSlot, pId);

                if (analogActive || defringeActive || params.localMasks.active()) {
                    Buffer& preDst = nextSlot();
                    c.dispatch(*cur, preDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 1u);
                    cur = &preDst;
                    if (analogActive && params.analog.diffusionEnabled) {
                        checkProcessingCancellation();
                        const auto st = runAnalogDiffusionD3d11(
                            c.device.Get(), c.context.Get(),
                            cur->srv.Get(), cur->uav.Get(),
                            static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
                            params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                        if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog diffusion failed")) {
                            OutputDebugStringA(outcome.message.c_str());
                            return false;
                        }
                    }
                    if (defringeActive) {
                        SpatialGpuParams spDefringe{};
                        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                        fillSpatialDefringeParams(params.defringe, spDefringe);
                        Buffer& defDst = nextSlot();
                        c.runSpatialResident(*cur, defDst, pw, ph, spDefringe, nullptr);
                        cur = &defDst;
                    }
                    if (params.localMasks.active()) {
                        c.runLocalMasksResident(cur, nextSlot, pw, ph, params);
                    }
                    if (analogActive && params.analog.filmEnabled) {
                        Buffer& filmDst = nextSlot();
                        c.allocate(filmDst, processingCount, true);
                        checkProcessingCancellation();
                        const auto st = runAnalogFilmD3d11(
                            c.device.Get(), c.context.Get(),
                            cur->srv.Get(), filmDst.uav.Get(),
                            static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
                            params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                        if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog film emulation failed")) {
                            OutputDebugStringA(outcome.message.c_str());
                            return false;
                        }
                        cur = &filmDst;
                        if (targetGamut != 0u) {
                            Buffer& tgtDst = nextSlot();
                            c.dispatch(*cur, tgtDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 6u);
                            cur = &tgtDst;
                        }
                        if (dehazeActive) {
                            applyDehazeResident();
                        }
                        Buffer& toneDst = nextSlot();
                        c.dispatch(*cur, toneDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 3u);
                        cur = &toneDst;
                    } else if (dehazeActive) {
                        Buffer& lookDst = nextSlot();
                        c.dispatch(*cur, lookDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 2u);
                        cur = &lookDst;
                        if (useDcp && c.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            OutputDebugStringA(outcome.message.c_str());
                            return false;
                        }
                        applyDehazeResident();
                        Buffer& toneDst = nextSlot();
                        c.dispatch(*cur, toneDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 3u);
                        cur = &toneDst;
                    } else {
                        Buffer& lookToneDst = nextSlot();
                        c.dispatch(*cur, lookToneDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 5u);
                        cur = &lookToneDst;
                        if (useDcp && c.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            OutputDebugStringA(outcome.message.c_str());
                            return false;
                        }
                    }
                } else if (dehazeActive) {
                    Buffer& preDst = nextSlot();
                    c.dispatch(*cur, preDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 4u);
                    cur = &preDst;
                    if (useDcp && c.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                    applyDehazeResident();
                    Buffer& toneDst = nextSlot();
                    c.dispatch(*cur, toneDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 3u);
                    cur = &toneDst;
                } else {
                    Buffer& dst = nextSlot();
                    c.dispatch(*cur, dst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 0u);
                    cur = &dst;
                    if (useDcp && c.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                }
            } else if (analogActive) {
                // Scheme A physical order on Direct3D 11 (resident):
                //   Matrix/Exposure/WB/Calibration/BasicToneV3 -> Hook 1 Diffusion -> Defringe -> Hook 2 Film (or BaseLook).
                Buffer& preDst = nextSlot();
                c.dispatch(*cur, preDst, p, stageMode, inputW, inputH, pw, ph, 0u, 0u, ph, 1u);
                cur = &preDst;
                if (params.analog.diffusionEnabled) {
                    checkProcessingCancellation();
                    const auto st = runAnalogDiffusionD3d11(
                        c.device.Get(), c.context.Get(),
                        cur->srv.Get(), cur->uav.Get(),
                        static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
                        params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                    if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog diffusion failed")) {
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                }
                if (defringeActive) {
                    SpatialGpuParams spDefringe{};
                    spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                    fillSpatialDefringeParams(params.defringe, spDefringe);
                    Buffer& defDst = nextSlot();
                    c.runSpatialResident(*cur, defDst, pw, ph, spDefringe, nullptr);
                    cur = &defDst;
                }
                if (params.analog.filmEnabled) {
                    Buffer& filmDst = nextSlot();
                    c.allocate(filmDst, processingCount, true);
                    checkProcessingCancellation();
                    const auto st = runAnalogFilmD3d11(
                        c.device.Get(), c.context.Get(),
                        cur->srv.Get(), filmDst.uav.Get(),
                        static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
                        params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                    if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog film emulation failed")) {
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                    cur = &filmDst;
                    if (targetGamut != 0u) {
                        Buffer& tgtDst = nextSlot();
                        c.dispatch(*cur, tgtDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 6u);
                        cur = &tgtDst;
                    }
                } else {
                    Buffer& lookDst = nextSlot();
                    c.dispatch(*cur, lookDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 2u);
                    cur = &lookDst;
                    if (useDcp && c.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                }
                if (dehazeActive) {
                    applyDehazeResident();
                }
                Buffer& toneDst = nextSlot();
                c.dispatch(*cur, toneDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 3u);
                cur = &toneDst;
            } else if (defringeActive) {
                Buffer& preDst = nextSlot();
                c.dispatch(*cur, preDst, p, stageMode, inputW, inputH, pw, ph, 0u, 0u, ph, 1u);
                cur = &preDst;
                SpatialGpuParams spDefringe{};
                spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                fillSpatialDefringeParams(params.defringe, spDefringe);
                Buffer& defDst = nextSlot();
                c.runSpatialResident(*cur, defDst, pw, ph, spDefringe, nullptr);
                cur = &defDst;
                if (dehazeActive) {
                    Buffer& lookDst = nextSlot();
                    c.dispatch(*cur, lookDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 2u);
                    cur = &lookDst;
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
                    Buffer& lookToneDst = nextSlot();
                    c.dispatch(*cur, lookToneDst, p, stageMode, pw, ph, pw, ph, 0u, 0u, ph, 5u);
                    cur = &lookToneDst;
                    if (useDcp && c.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                }
            } else if (dehazeActive) {
                Buffer& preDst = nextSlot();
                c.dispatch(*cur, preDst, p, stageMode, inputW, inputH, pw, ph, 0u, 0u, ph, 4u);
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
                c.dispatch(*cur, dst, p, stageMode, inputW, inputH, pw, ph, 0u, 0u, ph, 0u);
                cur = &dst;
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
            }

            if (params.chromaDenoise != 0) {
                Buffer& scratch = nextSlot();
                const bool allowUnboundedChroma =
                    usesSceneGamutCompression(params.processingVersion) || (targetGamut != 0u);
                c.runChromaDenoiseGpu(*cur, scratch, pw, ph, params.chromaDenoise, targetGamut, allowUnboundedChroma);
            }
            bool usedFilterShader = false;
            if (params.noiseReduction > 0) {
                Buffer& dst = nextSlot();
                c.runDetailResident(*cur, dst, pw, ph, 0u, params.noiseReduction);
                cur = &dst;
                usedFilterShader = true;
            }

            uint64_t clarityKey = 0;
            if (clarityActive && dehazeKey != 0) {
                clarityKey = dehazeKey;
                clarityKey = fnvHashVal(clarityKey, params.atmosphere.dehaze);
                clarityKey = fnvHashVal(clarityKey, params.highlights);
                clarityKey = fnvHashVal(clarityKey, params.shadows);
                clarityKey = fnvHashVal(clarityKey, params.contrast);
                clarityKey = fnvHashVal(clarityKey, params.saturation);
                clarityKey = fnvHashVal(clarityKey, params.toneCurve);
                clarityKey = fnvHashVal(clarityKey, params.curveApplyToLuminosity);
                clarityKey = fnvHashVal(clarityKey, params.toneControls);
                clarityKey = fnvHashVal(clarityKey, params.hsl);
                clarityKey = fnvHashVal(clarityKey, params.colorGrading);
                clarityKey = fnvHashVal(clarityKey, params.calibration);
                clarityKey = fnvHashVal(clarityKey, params.bw);
                clarityKey = fnvHashVal(clarityKey, params.pointColor);
                clarityKey = fnvHashVal(clarityKey, params.selectiveColor);
                clarityKey = fnvHashVal(clarityKey, params.parametricCurve);
                clarityKey = fnvHashVal(clarityKey, params.chromaDenoise);
                clarityKey = fnvHashVal(clarityKey, params.noiseReduction);
                clarityKey = fnvHashVal(clarityKey, custom);
                for (const auto& cc : params.channelCurves) {
                    const auto ccP = toneCurveGpuParameters(cc);
                    clarityKey = fnvHashVal(clarityKey, ccP);
                }
            }
            bool builtGpuClarity = false;
            uint32_t builtClarityAw = 0, builtClarityAh = 0;
            uint64_t builtClarityKey = 0;
            if (clarityActive) {
                SpatialGpuParams spClarity{};
                spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                spClarity.strength = params.atmosphere.clarity;
                Buffer* fieldOverride = nullptr;
                std::vector<float> clarityData;
                if (params.precomputedClarity && !params.precomputedClarity->empty()) {
                    packClarityFieldBuffer(*params.precomputedClarity, clarityData, spClarity);
                } else {
                    const double scale = std::min(1.0, 1024.0 / std::max(1, std::max(diagSrcW, diagSrcH)));
                    const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcW * scale))));
                    const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcH * scale))));
                    const size_t atmoCount = static_cast<size_t>(aw) * ah;
                    const size_t clarityBytes = atmoCount * 2u * sizeof(float);
                    const bool basicV3Atmo = usesBasicV3Controls(params.processingVersion);
                    const bool gpuHit = clarityKey != 0 && c.clarityGpuKey == clarityKey && c.clarityField.bytes >= clarityBytes;
                    const bool cpuCacheHit = !gpuHit && params.clarityCache && clarityKey != 0 &&
                        params.clarityCache->fingerprint == clarityKey &&
                        params.clarityCache->width == static_cast<int>(aw) &&
                        params.clarityCache->height == static_cast<int>(ah) &&
                        params.clarityCache->medium.size() == atmoCount &&
                        params.clarityCache->residual.size() == atmoCount;
                    if (gpuHit) {
                        spClarity = c.clarityParamsCache;
                        spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                        spClarity.strength = params.atmosphere.clarity;
                        fieldOverride = &c.clarityField;
                    } else if (cpuCacheHit) {
                        packClarityFieldBuffer(*params.clarityCache, clarityData, spClarity);
                        c.allocateTyped(c.clarityField, clarityData.size(), sizeof(float), true);
                        c.writeBytes(c.clarityField, clarityData.data(), clarityData.size() * sizeof(float));
                        c.clarityGpuKey = clarityKey;
                        c.clarityParamsCache = spClarity;
                        fieldOverride = &c.clarityField;
                    } else {
                        c.buildClarityFieldGpu(*cur, pw, ph, aw, ah, basicV3Atmo, spClarity);
                        spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                        spClarity.strength = params.atmosphere.clarity;
                        c.clarityGpuKey = clarityKey;
                        c.clarityParamsCache = spClarity;
                        fieldOverride = &c.clarityField;
                        if (params.clarityCache) {
                            ++params.clarityCache->builds;
                            builtGpuClarity = true;
                            builtClarityAw = aw;
                            builtClarityAh = ah;
                            builtClarityKey = clarityKey;
                        }
                    }
                }
                fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
                Buffer& dst = nextSlot();
                c.runSpatialResident(*cur, dst, pw, ph, spClarity, fieldOverride ? nullptr : &clarityData, fieldOverride);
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
            const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
            if (params.filmOptics.active()) {
                Buffer& dst = nextSlot();
                if (c.runFilmOpticsResident(*cur, dst, pw, ph, params.filmOptics,
                                            params.precomputedFilmOptics.get(), params.roiMap, unboundedTail)) {
                    cur = &dst;
                    usedFilterShader = true;
                }
            }
            if (sharpenV2Active) {
                Buffer& dst = nextSlot();
                c.runSharpenV2Resident(*cur, dst, pw, ph, params.sharpening, params.sharpenV2, unboundedTail);
                cur = &dst;
            } else if (params.sharpening > 0) {
                Buffer& dst = nextSlot();
                c.runDetailResident(*cur, dst, pw, ph, 1u, params.sharpening, unboundedTail);
                cur = &dst;
                usedFilterShader = true;
            }
            if (params.effects.active()) {
                Buffer& dst = nextSlot();
                c.runPhotoEffectsResident(*cur, dst, pw, ph, params.effects, params.roiMap, unboundedTail);
                cur = &dst;
                usedFilterShader = true;
            }

            uint32_t curW = pw, curH = ph;
            if (doGeom) {
                Buffer& gDst = (cur != &c.processing[1]) ? c.processing[1] : c.geomOut;
                c.runGeometryResident(*cur, gDst, geomCanvas.params);
                cur = &gDst;
                curW = geomW;
                curH = geomH;
                outcome.appliedGeometry = true;
            } else if (params.applyGeometryOnGpu) {
                outcome.appliedGeometry = true;
            }
            if (curW != width || curH != height) {
                c.dispatch(*cur, c.resized, p, 1u, curW, curH, width, height);
                cur = &c.resized;
            }
            if (params.applyOutputSharpeningOnGpu) {
                float osStrength = 0.0f;
                switch (params.outputSharpening) {
                    case OutputSharpening::Low: osStrength = 0.20f; break;
                    case OutputSharpening::Standard: osStrength = 0.40f; break;
                    case OutputSharpening::High: osStrength = 0.70f; break;
                    case OutputSharpening::Off: osStrength = 0.0f; break;
                }
                if (osStrength > 0.0f && width > 1u && height > 1u) {
                    Buffer& sDst = (cur != &c.processing[0]) ? c.processing[0] : c.processing[1];
                    c.runOutputSharpenResident(*cur, sDst, width, height, osStrength, unboundedTail, targetGamut);
                    cur = &sDst;
                }
                outcome.appliedOutputSharpening = true;
            }
            if (params.intent != RenderIntent::Preview) {
                if (builtGpuDehaze && params.dehazeCache && builtDehazeKey != 0) {
                    const size_t atmoCount = static_cast<size_t>(builtDehazeAw) * builtDehazeAh;
                    const size_t dehazeBytes = (atmoCount * 3u + 3u) * sizeof(float);
                    c.withMappedRead(c.dehazeField, dehazeBytes, [&](const void* ptr) {
                        const auto* f = static_cast<const float*>(ptr);
                        auto& dc = *params.dehazeCache;
                        dc.processingVersion = params.processingVersion;
                        dc.fingerprint = builtDehazeKey;
                        dc.sourceWidth = diagSrcW;
                        dc.sourceHeight = diagSrcH;
                        dc.workingWidth = static_cast<int>(pw);
                        dc.workingHeight = static_cast<int>(ph);
                        dc.width = static_cast<int>(builtDehazeAw);
                        dc.height = static_cast<int>(builtDehazeAh);
                        dc.slope.assign(f, f + atmoCount);
                        dc.intercept.assign(f + atmoCount, f + 2u * atmoCount);
                        dc.variance.assign(f + 2u * atmoCount, f + 3u * atmoCount);
                        dc.airlight = RGB{f[3u * atmoCount], f[3u * atmoCount + 1u], f[3u * atmoCount + 2u]};
                    });
                }
                if (builtGpuClarity && params.clarityCache && builtClarityKey != 0) {
                    const size_t atmoCount = static_cast<size_t>(builtClarityAw) * builtClarityAh;
                    const size_t clarityBytes = atmoCount * 2u * sizeof(float);
                    c.withMappedRead(c.clarityField, clarityBytes, [&](const void* ptr) {
                        const auto* f = static_cast<const float*>(ptr);
                        auto& cc = *params.clarityCache;
                        cc.version = params.processingVersion;
                        cc.fingerprint = builtClarityKey;
                        cc.sourceWidth = diagSrcW;
                        cc.sourceHeight = diagSrcH;
                        cc.workingWidth = static_cast<int>(pw);
                        cc.workingHeight = static_cast<int>(ph);
                        cc.width = static_cast<int>(builtClarityAw);
                        cc.height = static_cast<int>(builtClarityAh);
                        cc.medium.assign(f, f + atmoCount);
                        cc.residual.assign(f + atmoCount, f + 2u * atmoCount);
                    });
                }
            }
            if (params.gpuSurface != nullptr) {
                c.writeGpuSurfaceAndStats(*cur, width, height, sharedTex.Get(), sharedTexDesc, params.gpuStats);
                outcome.appliedGeometry = doGeom || params.applyGeometryOnGpu;
                outcome.appliedOutputSharpening = params.applyOutputSharpeningOnGpu;
                outcome.wroteDirectBuffer = true;
            } else if (params.directOutBuffer != nullptr) {
                c.runQuantizeTpdfResident(*cur, width, height, directChannels, *params.directOutBuffer, targetGamut);
                outcome.appliedGeometry = doGeom || params.applyGeometryOnGpu;
                outcome.appliedOutputSharpening = params.applyOutputSharpeningOnGpu;
                outcome.wroteDirectBuffer = true;
            } else {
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
            }
            c.lastResident = true;
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
            return true;
        }

        auto applyDehazeBanded = [&](ImageData& img, uint32_t bpw, uint32_t bph, int diagSrcW, int diagSrcH) {
            const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
            DehazeAnalysis localDehaze;
            const DehazeAnalysis& dehazeState = hasPre
                ? *params.precomputedDehaze
                : resolveDehazeAnalysis(img, params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, localDehaze);
            std::vector<float> dehazeData;
            SpatialGpuParams spDehaze{};
            spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
            spDehaze.strength = params.atmosphere.dehaze;
            packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
            fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
            ImageData dehazed(static_cast<int>(bpw), static_cast<int>(bph));
            c.spatialBands(img, dehazed, spDehaze, 0u, &dehazeData);
            img = std::move(dehazed);
        };

        auto failFilter = [&](const char* fallbackMessage, ErrorCode err = ErrorCode::ProcessingError) {
            const auto filterOutcome = lastGpuFilterOutcome();
            if (err == ErrorCode::OutOfMemory || filterOutcome.failure == GpuFailureKind::OutOfMemory) {
                outcome = {GpuFailureKind::OutOfMemory,
                    filterOutcome.fault == GpuBackendFault::VramBudget
                        ? GpuBackendFault::VramBudget : GpuBackendFault::FilterError,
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

        auto runBandedPostLookTail = [&](ImageData& native, uint32_t bpw, uint32_t bph,
                                         uint32_t bandOutW, uint32_t bandOutH,
                                         int diagSrcW, int diagSrcH) -> bool {
            if (params.chromaDenoise != 0) {
                lastGpuFilterOutcome() = {};
                const bool allowUnboundedChroma =
                    usesSceneGamutCompression(params.processingVersion) || (targetGamut != 0u);
                const auto chromaErr = applyChromaDenoiseWorking(
                    native, params.chromaDenoise, nullptr, GpuMode::Force, params.exportColorSpace, allowUnboundedChroma);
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
                ImageData clarified(static_cast<int>(bpw), static_cast<int>(bph));
                c.spatialBands(native, clarified, spClarity, 0u, &clarityData);
                native = std::move(clarified);
            }
            if (textureActive) {
                const auto [texDiagW, texDiagH] = resolveTextureSourceSize(
                    static_cast<int>(bpw), static_cast<int>(bph), params.roiMap);
                const float texSigma = textureBlurSigma(texDiagW, texDiagH);
                ImageData textured(static_cast<int>(bpw), static_cast<int>(bph));
                c.spatialTextureBands(native, textured, texSigma, params.atmosphere.texture);
                native = std::move(textured);
            }
            const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
            if (params.filmOptics.active()) {
                lastGpuFilterOutcome() = {};
                if (!gpuFilmOptics(native, params.filmOptics, params.precomputedFilmOptics.get(), params.roiMap, unboundedTail)) {
                    return failFilter("D3D11 film optics filter failed");
                }
            }
            if (sharpenV2Active) {
                ImageData sharpened(static_cast<int>(bpw), static_cast<int>(bph));
                c.spatialSharpenV2Bands(native, sharpened, params.sharpening, params.sharpenV2, unboundedTail);
                native = std::move(sharpened);
            } else if (params.sharpening > 0) {
                lastGpuFilterOutcome() = {};
                if (!gpuDetailFilter(native, 0.0f, params.sharpening, unboundedTail)) {
                    return failFilter("D3D11 detail filter failed");
                }
            }
            if (params.effects.active()) {
                lastGpuFilterOutcome() = {};
                if (!gpuPhotoEffects(native, params.effects, params.roiMap, unboundedTail)) {
                    return failFilter("D3D11 photo effects failed");
                }
            }
            if (bpw != bandOutW || bph != bandOutH) {
                ImageData resizedOut(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
                c.bands(native, bandOutW, bandOutH, p, 1u, resizedOut);
                output = std::move(resizedOut);
            } else {
                output = std::move(native);
            }
            return true;
        };

        if (partialResident) {
            // #933 G3（T1 部分常驻）：前段线性阶段（矩阵/曝光 → 污点修复 → 校准/基础色调场 → 扩散 → 去紫边 → 局部蒙版）
            // 在 GPU 常驻执行，分块读回主机线性图并立即释放全部整幅前段显存后，后段（外观/去雾/色度降噪/细节/清晰度/纹理/
            // 胶片光学/锐化/效果）走既有分带路径，峰值显存仅受前段工作集制约。
            if (input.width > 65535 || input.height > 65535) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Source dimensions exceed Direct3D 11 65535 filter limit"};
                OutputDebugStringA(outcome.message.c_str());
                return false;
            }
            c.releaseSourceCache();
            c.releaseGroupsOutside(c.lastPlan.partialResidentGroups);
            c.releaseTransientAnalysisAndProxyBuffers();
            const size_t workBytes = processingCount * sizeof(RGB);
            if (c.processing[0].bytes > workBytes) c.processing[0] = {};
            // runStage2BandedInto 期间同时占用 tileSource + bandOut，先释放 processing[1] 避免叠加旧槽。
            c.processing[1] = {};
            if (c.localMaskWork0.bytes > workBytes) c.localMaskWork0 = {};
            if (c.localMaskWork1.bytes > workBytes) c.localMaskWork1 = {};
            if (c.localMaskAux.bytes > workBytes) c.localMaskAux = {};
            c.trimDxgi();

            const uint32_t stageMode = earlyResize ? 0u : 4u;
            const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(pw);
            const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(ph);
            const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
                ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;

            ImageData preLookLinear(static_cast<int>(pw), static_cast<int>(ph));
            {
                // RAII 守卫：无论正常完成、扩散报错返回还是取消/异常抛出，退出前段作用域立即释放全部整幅前段显存。
                struct PreLookGuard {
                    Impl& impl;
                    ~PreLookGuard() noexcept {
                        impl.tileSource = {};
                        impl.processing[0] = {};
                        impl.processing[1] = {};
                        impl.localMaskWork0 = {};
                        impl.localMaskWork1 = {};
                        impl.localMaskAux = {};
                        impl.trimDxgi();
                    }
                } preLookRelease{c};

                Parameters pStage2 = p;
                pStage2.basicV3[1] = 0u;
                ColorScienceGpuParams csZero = csParams;
                csZero.csFlags[0] = 0u;
                c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csZero, 0, 0);
                c.runStage2BandedInto(input, c.processing[0], pStage2, stageMode, pw, ph);

                Buffer* cur = &c.processing[0];
                auto nextSlot = [&]() -> Buffer& {
                    return cur == &c.processing[0] ? c.processing[1] : c.processing[0];
                };

                Parameters pId{};
                runSpotHealAndPrepareBasicTone(cur, nextSlot, pId);

                const bool needCalibNow = !params.basicToneGpuAfterCalibration && ((csParams.csFlags[0] & 1u) != 0u);
                const bool needBasicToneNow = (pId.basicV3[1] != 0u);
                if (needCalibNow || needBasicToneNow) {
                    Buffer& preDst = nextSlot();
                    c.dispatch(*cur, preDst, pId, 4u, pw, ph, pw, ph, 0u, 0u, ph, 1u);
                    cur = &preDst;
                }
                if (analogActive && params.analog.diffusionEnabled) {
                    checkProcessingCancellation();
                    const auto st = runAnalogDiffusionD3d11(
                        c.device.Get(), c.context.Get(),
                        cur->srv.Get(), cur->uav.Get(),
                        static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
                        params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                    if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog diffusion failed")) {
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                }
                if (defringeActive) {
                    SpatialGpuParams spDefringe{};
                    spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                    fillSpatialDefringeParams(params.defringe, spDefringe);
                    Buffer& defDst = nextSlot();
                    c.runSpatialResident(*cur, defDst, pw, ph, spDefringe, nullptr);
                    cur = &defDst;
                }
                if (params.localMasks.active()) {
                    c.runLocalMasksResident(cur, nextSlot, pw, ph, params);
                }
                c.readBanded(*cur, preLookLinear);
            }
            c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csParams, 0, 0);

            const uint32_t bandOutW = doGeom ? pw : width;
            const uint32_t bandOutH = doGeom ? ph : height;
            ImageData native;
            if (analogActive && params.analog.filmEnabled) {
                {
                    Buffer analogLinear;
                    c.allocate(analogLinear, processingCount, true);
                    c.write(analogLinear, preLookLinear.pixels.data(), processingCount);
                    preLookLinear = {};
                    Buffer analogDisplay;
                    c.allocate(analogDisplay, processingCount, true);
                    checkProcessingCancellation();
                    const auto st = runAnalogFilmD3d11(
                        c.device.Get(), c.context.Get(),
                        analogLinear.srv.Get(), analogDisplay.uav.Get(),
                        static_cast<int>(pw), static_cast<int>(ph), diagSrcW, diagSrcH, params.roiMap,
                        params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                    if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog film emulation failed")) {
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                    analogLinear = {};
                    native = ImageData(static_cast<int>(pw), static_cast<int>(ph));
                    c.readBanded(analogDisplay, native);
                }
                c.trimDxgi();
                if (targetGamut != 0u) {
                    ImageData tgtOut(static_cast<int>(pw), static_cast<int>(ph));
                    c.bands(native, pw, ph, p, 4u, tgtOut, 6u);
                    native = std::move(tgtOut);
                }
                if (dehazeActive) {
                    applyDehazeBanded(native, pw, ph, diagSrcW, diagSrcH);
                }
                ImageData toned(static_cast<int>(pw), static_cast<int>(ph));
                c.bands(native, pw, ph, p, 4u, toned, 3u);
                native = std::move(toned);
            } else if (dehazeActive) {
                native = ImageData(static_cast<int>(pw), static_cast<int>(ph));
                c.bands(preLookLinear, pw, ph, p, 4u, native, 2u);
                preLookLinear = {};
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                applyDehazeBanded(native, pw, ph, diagSrcW, diagSrcH);
                ImageData toned(static_cast<int>(pw), static_cast<int>(ph));
                c.bands(native, pw, ph, p, 4u, toned, 3u);
                native = std::move(toned);
            } else {
                native = ImageData(static_cast<int>(pw), static_cast<int>(ph));
                c.bands(preLookLinear, pw, ph, p, 4u, native, 5u);
                preLookLinear = {};
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
            }
            if (!runBandedPostLookTail(native, pw, ph, bandOutW, bandOutH, diagSrcW, diagSrcH)) {
                return false;
            }
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
            return true;
        }

        // Non-resident (> residentBudget) banded path: release stale unrelated caches to free VRAM.
        if (c.source.bytes > 0 && (revision == 0 || revision != c.revision ||
                input.width != c.sourceWidth || input.height != c.sourceHeight)) {
            c.releaseSourceCache();
        }
        if (params.hasPreLookLinearStages()) {
            c.localMaskWork0 = {};
            c.localMaskWork1 = {};
            c.localMaskAux = {};
            c.spotHealAux = {};
            c.releaseGroupsOutside(0u);
            c.releaseTransientAnalysisAndProxyBuffers();
            c.trimDxgi();
            const uint32_t bpw = pw;
            const uint32_t bph = ph;
            const uint32_t stageMode = earlyResize ? 0u : 4u;
            const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(bpw);
            const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(bph);
            const uint32_t bandOutW = doGeom ? bpw : width;
            const uint32_t bandOutH = doGeom ? bph : height;
            const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
                ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;

            // [2] 矩阵 * 曝光/白平衡（+ 可选预览早期缩放），延迟校准与基础色调场至污点修复之后。
            Parameters pStage2 = p;
            pStage2.basicV3[1] = 0u;
            ColorScienceGpuParams csZero = csParams;
            csZero.csFlags[0] = 0u;
            c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csZero, 0, 0);
            ImageData native(static_cast<int>(bpw), static_cast<int>(bph));
            c.bands(input, bpw, bph, pStage2, stageMode, native, 1u);

            // [3] 分带污点修复（T2）。
            if (params.spotHeal.active()) {
                c.runSpotHealBanded(native, input, toSrgb, p.exposureStrength, bpw, bph, params);
            }

            // [4a] 与 T0/T1/CPU 一致的校准与基础色调场建场顺序：
            // 始终在污点修复之后建场；DisplayBuffer + 校准时在校准之后建场。
            Parameters pId = p;
            for (int r = 0; r < 3; ++r) {
                for (int col = 0; col < 3; ++col) {
                    pId.toSrgb[r][col] = (r == col) ? 1.0f : 0.0f;
                }
            }
            pId.exposureStrength[0] = 1.0f;
            pId.exposureStrength[1] = 1.0f;
            pId.exposureStrength[2] = 1.0f;
            static const ColorConverter::Matrix3x3 idMat{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
            const bool hasCalib = (csParams.csFlags[0] & 1u) != 0u;
            ColorScienceGpuParams csNoCalib = csParams;
            csNoCalib.csFlags[0] = 0u;

            if (params.basicToneGpuAfterCalibration) {
                if (hasCalib) {
                    c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csParams, 0, 0);
                    Parameters pCal = pId;
                    pCal.basicV3[1] = 0u;
                    ImageData calibrated(static_cast<int>(bpw), static_cast<int>(bph));
                    c.bands(native, bpw, bph, pCal, 4u, calibrated, 1u);
                    native = std::move(calibrated);
                }
                if (buildBasicFieldOnGpu) {
                    buildAndUploadBasicField(native.pixels.data(), static_cast<int>(bpw), static_cast<int>(bph),
                        idMat, RGB{1.0f, 1.0f, 1.0f}, false, pId);
                }
                c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csNoCalib, 0, 0);
                if (pId.basicV3[1] != 0u) {
                    ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
                    c.bands(native, bpw, bph, pId, 4u, toned, 1u);
                    native = std::move(toned);
                }
            } else {
                if (buildBasicFieldOnGpu) {
                    buildAndUploadBasicField(native.pixels.data(), static_cast<int>(bpw), static_cast<int>(bph),
                        idMat, RGB{1.0f, 1.0f, 1.0f}, false, pId);
                }
                c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csParams, 0, 0);
                if (hasCalib || pId.basicV3[1] != 0u) {
                    ImageData preDst(static_cast<int>(bpw), static_cast<int>(bph));
                    c.bands(native, bpw, bph, pId, 4u, preDst, 1u);
                    native = std::move(preDst);
                }
                c.context->UpdateSubresource(c.colorScienceConstants.Get(), 0, nullptr, &csNoCalib, 0, 0);
            }
            pId.basicV3[1] = 0u;

            // [4b] Analog 扩散与 [4c] 去紫边。
            if (analogActive && params.analog.diffusionEnabled) {
                const size_t pixelCount = static_cast<size_t>(bpw) * static_cast<size_t>(bph);
                Buffer analogLinear;
                c.allocate(analogLinear, pixelCount, true);
                c.write(analogLinear, native.pixels.data(), pixelCount);
                checkProcessingCancellation();
                const auto st = runAnalogDiffusionD3d11(
                    c.device.Get(), c.context.Get(),
                    analogLinear.srv.Get(), analogLinear.uav.Get(),
                    static_cast<int>(bpw), static_cast<int>(bph), diagSrcW, diagSrcH, params.roiMap,
                    params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog diffusion failed")) {
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                c.readBanded(analogLinear, native);
            }
            if (defringeActive) {
                SpatialGpuParams spDefringe{};
                spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                fillSpatialDefringeParams(params.defringe, spDefringe);
                ImageData defringed(static_cast<int>(bpw), static_cast<int>(bph));
                c.spatialBands(native, defringed, spDefringe, 3u, nullptr);
                native = std::move(defringed);
            }

            // [4d] 分带局部蒙版（T2）。
            if (params.localMasks.active()) {
                c.runLocalMasksBanded(native, bpw, bph, params);
            }

            // [5+] 外观 / 去雾 / 基础影调（沿用 pId + csNoCalib，避免重复矩阵/曝光/校准/基础色调场）。
            ImageData postLook;
            if (analogActive && params.analog.filmEnabled) {
                {
                    const size_t pixelCount = static_cast<size_t>(bpw) * static_cast<size_t>(bph);
                    Buffer analogLinear;
                    c.allocate(analogLinear, pixelCount, true);
                    c.write(analogLinear, native.pixels.data(), pixelCount);
                    native = {};
                    Buffer analogDisplay;
                    c.allocate(analogDisplay, pixelCount, true);
                    checkProcessingCancellation();
                    const auto st = runAnalogFilmD3d11(
                        c.device.Get(), c.context.Get(),
                        analogLinear.srv.Get(), analogDisplay.uav.Get(),
                        static_cast<int>(bpw), static_cast<int>(bph), diagSrcW, diagSrcH, params.roiMap,
                        params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                    if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog film emulation failed")) {
                        OutputDebugStringA(outcome.message.c_str());
                        return false;
                    }
                    analogLinear = {};
                    postLook = ImageData(static_cast<int>(bpw), static_cast<int>(bph));
                    c.readBanded(analogDisplay, postLook);
                }
                c.trimDxgi();
                if (targetGamut != 0u) {
                    ImageData tgtOut(static_cast<int>(bpw), static_cast<int>(bph));
                    c.bands(postLook, bpw, bph, pId, 4u, tgtOut, 6u);
                    postLook = std::move(tgtOut);
                }
                if (dehazeActive) {
                    applyDehazeBanded(postLook, bpw, bph, diagSrcW, diagSrcH);
                }
                ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
                c.bands(postLook, bpw, bph, pId, 4u, toned, 3u);
                postLook = std::move(toned);
            } else if (dehazeActive) {
                postLook = ImageData(static_cast<int>(bpw), static_cast<int>(bph));
                c.bands(native, bpw, bph, pId, 4u, postLook, 2u);
                native = {};
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                applyDehazeBanded(postLook, bpw, bph, diagSrcW, diagSrcH);
                ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
                c.bands(postLook, bpw, bph, pId, 4u, toned, 3u);
                postLook = std::move(toned);
            } else {
                postLook = ImageData(static_cast<int>(bpw), static_cast<int>(bph));
                c.bands(native, bpw, bph, pId, 4u, postLook, 5u);
                native = {};
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
            }
            if (!runBandedPostLookTail(postLook, bpw, bph, bandOutW, bandOutH, diagSrcW, diagSrcH)) {
                return false;
            }
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
            return true;
        }
        if (buildBasicFieldOnGpu) {
            buildBasicFieldCpuFallback();
        }
        const uint32_t bandOutW = doGeom ? inputW : width;
        const uint32_t bandOutH = doGeom ? inputH : height;
        if (!nativeFilters) {
            const uint32_t stageMode = earlyResize ? 0u : 4u;
            ImageData result(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
            c.bands(input, bandOutW, bandOutH, p, stageMode, result);
            output = std::move(result);
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
            return true;
        }
        {
            const uint32_t bpw = earlyResizeAnalog ? width : inputW;
            const uint32_t bph = earlyResizeAnalog ? height : inputH;
            const uint32_t stageMode = params.intent == RenderIntent::Preview ? 0u : 4u;
            const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(bpw);
            const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(bph);
            ImageData native(static_cast<int>(bpw), static_cast<int>(bph));
            if (analogActive) {
                c.bands(input, bpw, bph, p, earlyResizeAnalog ? 0u : stageMode, native, 1u);
                const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
                    ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
                const size_t pixelCount = static_cast<size_t>(bpw) * static_cast<size_t>(bph);
                {
                    Buffer analogLinear;
                    c.allocate(analogLinear, pixelCount, true);
                    c.write(analogLinear, native.pixels.data(), pixelCount);
                    if (params.analog.diffusionEnabled) {
                        checkProcessingCancellation();
                        const auto st = runAnalogDiffusionD3d11(
                            c.device.Get(), c.context.Get(),
                            analogLinear.srv.Get(), analogLinear.uav.Get(),
                            static_cast<int>(bpw), static_cast<int>(bph), diagSrcW, diagSrcH, params.roiMap,
                            params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                        if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog diffusion failed")) {
                            OutputDebugStringA(outcome.message.c_str());
                            return false;
                        }
                        if (defringeActive || !params.analog.filmEnabled) {
                            c.read(analogLinear, native);
                        }
                    }
                    if (defringeActive) {
                        SpatialGpuParams spDefringe{};
                        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                        fillSpatialDefringeParams(params.defringe, spDefringe);
                        ImageData defringed(static_cast<int>(bpw), static_cast<int>(bph));
                        c.spatialBands(native, defringed, spDefringe, 3u, nullptr);
                        native = std::move(defringed);
                        if (params.analog.filmEnabled) {
                            c.write(analogLinear, native.pixels.data(), pixelCount);
                        }
                    }
                    if (params.analog.filmEnabled) {
                        Buffer analogDisplay;
                        c.allocate(analogDisplay, pixelCount, true);
                        checkProcessingCancellation();
                        const auto st = runAnalogFilmD3d11(
                            c.device.Get(), c.context.Get(),
                            analogLinear.srv.Get(), analogDisplay.uav.Get(),
                            static_cast<int>(bpw), static_cast<int>(bph), diagSrcW, diagSrcH, params.roiMap,
                            params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                        if (!mapAnalogGpuError(st, "Direct3D 11 RawLab Analog film emulation failed")) {
                            OutputDebugStringA(outcome.message.c_str());
                            return false;
                        }
                        c.read(analogDisplay, native);
                        analogDisplay = {};
                        if (targetGamut != 0u) {
                            ImageData tgtOut(static_cast<int>(bpw), static_cast<int>(bph));
                            c.bands(native, bpw, bph, p, stageMode, tgtOut, 6u);
                            native = std::move(tgtOut);
                        }
                    } else {
                        analogLinear = {};
                        ImageData baseOut(static_cast<int>(bpw), static_cast<int>(bph));
                        c.bands(native, bpw, bph, p, stageMode, baseOut, 2u);
                        if (useDcp && c.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            OutputDebugStringA(outcome.message.c_str());
                            return false;
                        }
                        native = std::move(baseOut);
                    }
                }
                if (dehazeActive) {
                    applyDehazeBanded(native, bpw, bph, diagSrcW, diagSrcH);
                }
                ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
                c.bands(native, bpw, bph, p, stageMode, toned, 3u);
                native = std::move(toned);
            } else if (defringeActive) {
                c.bands(input, bpw, bph, p, stageMode, native, 1u);
                SpatialGpuParams spDefringe{};
                spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                fillSpatialDefringeParams(params.defringe, spDefringe);
                ImageData defringed(static_cast<int>(bpw), static_cast<int>(bph));
                c.spatialBands(native, defringed, spDefringe, 3u, nullptr);
                c.bands(defringed, bpw, bph, p, stageMode, native, 2u);
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                if (dehazeActive) {
                    applyDehazeBanded(native, bpw, bph, diagSrcW, diagSrcH);
                }
                ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
                c.bands(native, bpw, bph, p, stageMode, toned, 3u);
                native = std::move(toned);
            } else if (dehazeActive) {
                c.bands(input, bpw, bph, p, stageMode, native, 4u);
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
                applyDehazeBanded(native, bpw, bph, diagSrcW, diagSrcH);
                ImageData toned(static_cast<int>(bpw), static_cast<int>(bph));
                c.bands(native, bpw, bph, p, stageMode, toned, 3u);
                native = std::move(toned);
            } else {
                c.bands(input, bpw, bph, p, stageMode, native, 0u);
                if (useDcp && c.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    OutputDebugStringA(outcome.message.c_str());
                    return false;
                }
            }
            if (!runBandedPostLookTail(native, bpw, bph, bandOutW, bandOutH, diagSrcW, diagSrcH)) {
                return false;
            }
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
            return true;
        }
    } catch (const ProcessingCancelled&) {
        // 取消交还调用方，不丢弃健康设备，也不进入重建退避；非 T0 路径立即释放分带/工作缓冲。
        if (impl_ && impl_->lastPlan.tier != GpuExecutionTier::Resident) {
            impl_->releaseBandScratch();
        }
        throw;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const GpuUnavailableError& error) {
        OutputDebugStringA(error.what());
        initUnavailable_ = true;
        lastInitError_ = error.what();
        retry_.failed(d3d11RetryNow());
        if (auto* extCtx = ScopedFilterContext::current()) {
            extCtx->device.reset();
            extCtx->nativeDevice = nullptr;
            extCtx->nativeQueue = nullptr;
        }
        impl_.reset();
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::NoAdapter, error.what()};
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        OutputDebugStringA(error.what());
        if (impl_ && impl_->lastPlan.tier != GpuExecutionTier::Resident) {
            impl_->releaseBandScratch();
        }
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, error.what()};
        return false;
    } catch (const std::exception& error) {
        OutputDebugStringA(error.what());
        // #933 G5：设备显存不足而设备仍健康：放掉本次的整幅与工作缓冲，交给 renderWithTierRetries 降一级重试。
        if (!initializing && d3d11OutOfMemory(error) && impl_ && impl_->device &&
            SUCCEEDED(d3d11DeviceStatus(*impl_->device.Get()))) {
            impl_->releaseSourceCache();
            impl_->releaseWorkspace();
            outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::VramBudget, error.what()};
            return false;
        }
        if (initializing || d3d11LostDevice(error) ||
            (impl_ && impl_->device && FAILED(d3d11DeviceStatus(*impl_->device.Get())))) {
            initUnavailable_ = false;
            lastInitError_ = error.what();
            retry_.failed(d3d11RetryNow());
            if (auto* extCtx = ScopedFilterContext::current()) {
                extCtx->device.reset();
                extCtx->nativeDevice = nullptr;
                extCtx->nativeQueue = nullptr;
            }
            impl_.reset();
        }
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
        return false;
    }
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
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))) || !factory) {
            return false;
        }
        std::vector<ComPtr<IDXGIAdapter1>> adapters;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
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
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11DeviceContext> context;
            if (SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context)) &&
                device) {
                ComPtr<IDXGIDevice> dxgiDevice;
                ComPtr<IDXGIAdapter> chosenAdapter;
                ComPtr<IDXGIAdapter1> chosenAdapter1;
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
}
