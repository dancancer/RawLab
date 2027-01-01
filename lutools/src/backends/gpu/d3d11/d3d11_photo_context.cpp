#include "backends/gpu/d3d11/d3d11_photo_internal.h"
#include "backends/gpu/common/compute_denoise_shader.h"
#include "backends/gpu/common/dxgi_adapter_policy.h"
#include "domain/recipe/analog_internal.h"
#include "backends/gpu/common/d3d11_allocator.h"
#include "backends/gpu/d3d11/d3d11_shader_cache.h"

#include <d3dcompiler.h>
#if defined(RAWLAB_D3D11_TESTING)
#include "d3d11_test_hooks.h"
#endif
#ifdef RGB
#undef RGB
#endif

#include <algorithm>
#include <limits>
#include <vector>

namespace sony2fuji {
namespace {

using d3d11_detail::checked;

void compileShaderEntry(
    ID3D11Device* device, Microsoft::WRL::ComPtr<ID3D11ComputeShader>& outShader,
    const char* name, const std::string& src, const char* entry) {
    if (outShader) return;
    const auto bytecode = compileD3D11Shader(
        name, src, entry, "cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
    checked(device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, &outShader));
}

}

D3D11PhotoRenderer::Impl::~Impl() {
    if (device) {
        analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_D3D11, device.Get());
    }
}

GpuMemoryBudget D3D11PhotoRenderer::Impl::currentBudget() const noexcept {
#if defined(RAWLAB_D3D11_TESTING)
    if (d3d11_test::photoBudget) return *d3d11_test::photoBudget;
#endif
    if (!budgetAdapter) return budget;
    D3D11AdapterMemory memory = queryD3D11AdapterMemory(budgetAdapter.Get());
    memory.ledgerLiveBytes = ledger ? ledger->liveDeviceBytes() : 0u;
    return d3d11MemoryBudget(memory, kPhotoTileBytes);
}

void D3D11PhotoRenderer::Impl::initialize() {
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

void D3D11PhotoRenderer::Impl::createCbBuffer(UINT size, ComPtr<ID3D11Buffer>& outCb) {
    if (outCb) return;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = size; desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &outCb));
}

void D3D11PhotoRenderer::Impl::ensureFilterShaders() {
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

void D3D11PhotoRenderer::Impl::ensureLocalMaskShaders() {
    createCbBuffer(sizeof(D3DLocalMaskGpuParams), localMaskConstants);
    compileShaderEntry(device.Get(), localMasksExecuteShader, "RawLab local masks shader", kD3DLocalMaskShader, "localMasksExecute");
    compileShaderEntry(device.Get(), localMasksSampleAnchorsShader, "RawLab local masks anchor shader", kD3DLocalMaskShader, "localMasksSampleAnchors");
    compileShaderEntry(device.Get(), localMasksBuildBrushPrefixShader, "RawLab local masks prefix shader", kD3DLocalMaskShader, "localMasksBuildBrushPrefix");
    if (filterDummy.bytes == 0) {
        const float dummy = 0.0f;
        allocateTyped(filterDummy, 1, sizeof(float), false);
        writeBytes(filterDummy, &dummy, sizeof(dummy));
    }
}

void D3D11PhotoRenderer::Impl::ensureBasicFieldShader() {
    compileShaderEntry(device.Get(), basicFieldShader, "RawLab basic field shader", kD3DBasicFieldShader, "main");
    createCbBuffer(sizeof(D3DBasicFieldGpuParams), basicFieldConstants);
}

void D3D11PhotoRenderer::Impl::ensureAtmoShaders() {
    createCbBuffer(sizeof(D3DAtmoFieldGpuParams), atmoConstants);
    compileShaderEntry(device.Get(), atmoAnalysisShader, "RawLab atmo shader", kD3DAtmoShader, "atmoAnalysisImage");
    compileShaderEntry(device.Get(), atmoMinHShader, "RawLab atmo shader", kD3DAtmoShader, "atmoMinH");
    compileShaderEntry(device.Get(), atmoMinVShader, "RawLab atmo shader", kD3DAtmoShader, "atmoMinV");
    compileShaderEntry(device.Get(), atmoDarkHistShader, "RawLab atmo shader", kD3DAtmoShader, "atmoDarkHistogram");
    compileShaderEntry(device.Get(), atmoFindThreshShader, "RawLab atmo shader", kD3DAtmoShader, "atmoFindAirlightThreshold");
    compileShaderEntry(device.Get(), atmoSumPartialsShader, "RawLab atmo shader", kD3DAtmoShader, "atmoSumAirlightPartials");
    compileShaderEntry(device.Get(), atmoFinalizeAirShader, "RawLab atmo shader", kD3DAtmoShader, "atmoFinalizeAirlight");
    compileShaderEntry(device.Get(), atmoNormDarkShader, "RawLab atmo shader", kD3DAtmoShader, "atmoDehazeNormDark");
    compileShaderEntry(device.Get(), atmoTransShader, "RawLab atmo shader", kD3DAtmoShader, "atmoDehazeTransmission");
    compileShaderEntry(device.Get(), atmoBox4HShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean4H");
    compileShaderEntry(device.Get(), atmoBox4VShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean4VCoeff");
    compileShaderEntry(device.Get(), atmoBox4HVecShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean4HVec");
    compileShaderEntry(device.Get(), atmoBox4VPackShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean4VPackDehaze");
    compileShaderEntry(device.Get(), atmoBox1HShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean1H");
    compileShaderEntry(device.Get(), atmoBox1VShader, "RawLab atmo shader", kD3DAtmoShader, "atmoBoxMean1V");
    compileShaderEntry(device.Get(), atmoSelfCoeffShader, "RawLab atmo shader", kD3DAtmoShader, "atmoSelfGuidedCoeff");
    compileShaderEntry(device.Get(), atmoSelfVCoeffShader, "RawLab atmo shader", kD3DAtmoShader, "atmoSelfGuidedVCoeff");
    compileShaderEntry(device.Get(), atmoPackClarityShader, "RawLab atmo shader", kD3DAtmoShader, "atmoPackClarityField");
    compileShaderEntry(device.Get(), atmoTexV5DownsampleShader, "RawLab atmo shader", kD3DAtmoShader, "atmoTexV5Downsample");
    compileShaderEntry(device.Get(), atmoTexV5BoxHShader, "RawLab atmo shader", kD3DAtmoShader, "atmoTexV5BoxH");
    compileShaderEntry(device.Get(), atmoTexV5VarPrepVShader, "RawLab atmo shader", kD3DAtmoShader, "atmoTexV5VarPrepV");
    compileShaderEntry(device.Get(), atmoTexV5FinalHShader, "RawLab atmo shader", kD3DAtmoShader, "atmoTexV5FinalH");
    compileShaderEntry(device.Get(), atmoTexV5FinalVShader, "RawLab atmo shader", kD3DAtmoShader, "atmoTexV5FinalV");
}

void D3D11PhotoRenderer::Impl::ensureSpotHealShader() {
    compileShaderEntry(device.Get(), spotHealShader, "RawLab spot heal shader", kD3DSpotHealShader, "main");
    createCbBuffer(sizeof(D3DSpotHealGpuParams), spotHealConstants);
}

void D3D11PhotoRenderer::Impl::ensureChromaShaders() {
    createCbBuffer(sizeof(D3DChromaGpuParams), chromaConstants);
    compileShaderEntry(device.Get(), chromaRgbToLabShader, "RawLab chroma shader", kD3DChromaShader, "chromaRgbToLab");
    compileShaderEntry(device.Get(), chromaLabToRgbShader, "RawLab chroma shader", kD3DChromaShader, "chromaLabToRgb");
    compileShaderEntry(device.Get(), chromaEstimatePatchShader, "RawLab chroma shader", kD3DChromaShader, "chromaEstimatePatch");
    compileShaderEntry(device.Get(), chromaBuildProfileShader, "RawLab chroma shader", kD3DChromaShader, "chromaBuildProfile");
    compileShaderEntry(device.Get(), chromaExtractBlurHShader, "RawLab chroma shader", kD3DChromaShader, "chromaExtractAndBlurGuideH");
    compileShaderEntry(device.Get(), chromaBlurHShader, "RawLab chroma shader", kD3DChromaShader, "chromaBlurGuideH");
    compileShaderEntry(device.Get(), chromaBlurVShader, "RawLab chroma shader", kD3DChromaShader, "chromaBlurGuideV");
    compileShaderEntry(device.Get(), chromaGuideProdShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideProducts");
    compileShaderEntry(device.Get(), chromaGuideMeanRowsShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideMeanRows");
    compileShaderEntry(device.Get(), chromaGuideMeanColsShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideMeanCols");
    compileShaderEntry(device.Get(), chromaGuideCoeffShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideCoefficients");
    compileShaderEntry(device.Get(), chromaGuideReconstructShader, "RawLab chroma shader", kD3DChromaShader, "chromaGuideReconstructDelta");
    compileShaderEntry(device.Get(), chromaGaussHShader, "RawLab chroma shader", kD3DChromaShader, "chromaGaussBlur2H");
    compileShaderEntry(device.Get(), chromaGaussVSubShader, "RawLab chroma shader", kD3DChromaShader, "chromaGaussBlur2VSub");
    compileShaderEntry(device.Get(), chromaHighPassShader, "RawLab chroma shader", kD3DChromaShader, "chromaHighPassPowerAndSmoothLH");
    compileShaderEntry(device.Get(), chromaFineUpdateShader, "RawLab chroma shader", kD3DChromaShader, "chromaApplyFineUpdate");
    compileShaderEntry(device.Get(), chromaCoarseDsShader, "RawLab chroma shader", kD3DChromaShader, "chromaCoarseDownsampleArea");
    compileShaderEntry(device.Get(), chromaCoarseUsShader, "RawLab chroma shader", kD3DChromaShader, "chromaCoarseUpsampleAdd");
    compileShaderEntry(device.Get(), chromaCoarseFinalizeShader, "RawLab chroma shader", kD3DChromaShader, "chromaCoarseFinalize");
}

void D3D11PhotoRenderer::Impl::ensureGeometryShader() {
    compileShaderEntry(device.Get(), geometryShader, "RawLab geometry shader", kD3DGeometryShader, "main");
    createCbBuffer(sizeof(D3DGeometryGpuParams), geometryConstants);
}

void D3D11PhotoRenderer::Impl::ensureOutputPostShaders() {
    createCbBuffer(sizeof(D3DOutputPostGpuParams), outputPostConstants);
    compileShaderEntry(device.Get(), outputSharpenShader, "RawLab output post shader", kD3DOutputPostShader, "outputSharpen3x3");
    compileShaderEntry(device.Get(), quantizeTpdfShader, "RawLab output post shader", kD3DOutputPostShader, "quantizeTpdfUint8");
}

void D3D11PhotoRenderer::Impl::ensureSurfaceShaders() {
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

void D3D11PhotoRenderer::Impl::simulateDeviceOom() const {
    if (deviceOomTierMask != 0u && lastPlanValid &&
        ((deviceOomTierMask >> static_cast<unsigned>(lastPlan.tier)) & 1u) != 0u) {
        checked(E_OUTOFMEMORY);
    }
}

void D3D11PhotoRenderer::Impl::allocateRawBytes(Buffer& buffer, size_t totalBytes) {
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

void D3D11PhotoRenderer::Impl::allocateTyped(Buffer& buffer, size_t count, size_t stride, bool writable) {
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

void D3D11PhotoRenderer::Impl::allocate(Buffer& buffer, size_t count, bool writable) {
    allocateTyped(buffer, count, sizeof(RGB), writable);
}

void D3D11PhotoRenderer::Impl::writeBytes(Buffer& buffer, const void* data, size_t bytes) {
    D3D11_BOX box{};
    box.right = static_cast<UINT>(bytes);
    box.bottom = box.back = 1;
    context->UpdateSubresource(buffer.data.Get(), 0, &box, data, 0, 0);
}

void D3D11PhotoRenderer::Impl::write(Buffer& buffer, const RGB* pixels, size_t count) {
    writeBytes(buffer, pixels, count * sizeof(RGB));
}

size_t D3D11PhotoRenderer::Impl::workspaceBytes() const noexcept {
    return tileSource.bytes + processing[0].bytes + processing[1].bytes + resized.bytes +
        geomOut.bytes + uint8Out.bytes + film.bytes + basicField.bytes +
        basicBaseField.bytes + basicTmpField.bytes + basicScratchField.bytes +
        dcpData.bytes + dcpInvalid.bytes + spAux1.bytes + spAux2.bytes + spField.bytes +
        filterDummy.bytes + filterProxyA.bytes + filterProxyTmp.bytes +
        filterProxyCore.bytes + filterProxyTail.bytes + filterGlowCombined.bytes +
        atmoAnalysis.bytes + atmoDark.bytes + atmoLuma.bytes + atmoTmp1.bytes +
        atmoTmp4A.bytes + atmoTmp4B.bytes + atmoHist.bytes + atmoState.bytes +
        atmoPartials.bytes + dehazeField.bytes + clarityField.bytes + maskClarityField.bytes + texV5Field.bytes +
        chromaLab.bytes + chromaAb.bytes + chromaDelta.bytes + chromaCand.bytes +
        chromaTmp2.bytes + chromaTmp3.bytes + chromaScA.bytes + chromaScB.bytes +
        chromaGuidedA.bytes + chromaGuidedB.bytes + chromaPatchWork.bytes +
        chromaTileNoise.bytes + chromaProfile.bytes +
        spotHealDesc.bytes + spotHealAux.bytes +
        localMaskDesc.bytes + localMaskBuildDesc.bytes + localMaskPrefix.bytes +
        localMaskWork0.bytes + localMaskWork1.bytes + localMaskAux.bytes +
        surfaceStatsTotals.bytes + surfaceStatsClipDummy.bytes + surfaceStatsClipOut.bytes;
}

void D3D11PhotoRenderer::Impl::trimDxgi() noexcept {
    if (context) {
        context->Flush();
    }
    if (!device) return;
    ComPtr<IDXGIDevice3> dxgi3;
    if (SUCCEEDED(device.As(&dxgi3)) && dxgi3) {
        dxgi3->Trim();
    }
}

void D3D11PhotoRenderer::Impl::releaseSourceCache() noexcept {
    const bool hadSource = (source.data != nullptr) || (localMaskPrefix.data != nullptr);
    revision = 0;
    sourceWidth = 0;
    sourceHeight = 0;
    source = {};
    localMaskPrefix = {};
    localMaskBuildDesc = {};
    localMaskBrushPool.clear();
    basicFieldGpuKey = 0;
    basicQuantilesKey = 0;
    basicQuantiles = {};
    dehazeGpuKey = 0;
    clarityGpuKey = 0;
    maskClarityGpuKey = 0;
    texV5GpuKey = 0;
    if (hadSource) {
        trimDxgi();
    }
}

void D3D11PhotoRenderer::Impl::releaseGroupsOutside(uint64_t keepGroups) noexcept {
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

void D3D11PhotoRenderer::Impl::releaseTransientAnalysisAndProxyBuffers() noexcept {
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
    maskClarityField = {};
    texV5Field = {};
    dehazeGpuKey = 0;
    clarityGpuKey = 0;
    maskClarityGpuKey = 0;
    texV5GpuKey = 0;
    filterProxyA = {};
    filterProxyTmp = {};
    filterProxyCore = {};
    filterProxyTail = {};
    filterGlowCombined = {};
}

void D3D11PhotoRenderer::Impl::releaseBandScratch() noexcept {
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

void D3D11PhotoRenderer::Impl::releaseWorkspace() noexcept {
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
    basicQuantilesKey = 0;
    basicQuantiles = {};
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
    maskClarityField = {};
    texV5Field = {};
    dehazeGpuKey = 0;
    clarityGpuKey = 0;
    maskClarityGpuKey = 0;
    texV5GpuKey = 0;
    dehazeParamsCache = {};
    clarityParamsCache = {};
    maskClarityParamsCache = {};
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
    localMaskBuildDesc = {};
    localMaskPrefix = {};
    localMaskBrushPool.clear();
    localMaskWork0 = {};
    localMaskWork1 = {};
    localMaskAux = {};
    localMaskDescHash = 0;
    localMaskDescNeedsSample = false;
    staging.Reset();
    stagingBytes = 0;
    trimDxgi();
}

}
