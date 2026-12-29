#include "backends/gpu/d3d11/d3d11_photo_shader.h"
#include "backends/gpu/d3d11/d3d11_photo.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/compute_denoise_shader.h"
#include "backends/gpu/common/photo_film_optics_shader.h"
#include "backends/gpu/d3d11/d3d11_eaw_shader.h"
#include "backends/gpu/d3d11/d3d11_filter_shader.h"
#include "backends/gpu/d3d11/d3d11_hdr_shader.h"
#include "analog/gpu/d3d11_analog_shaders.h"
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <wrl/client.h>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using namespace sony2fuji;

constexpr size_t KiB = 1024;
constexpr UINT kProductionFlags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS;

struct ShaderCeiling {
    const char* name;
    const std::string* source;
    const char* entry;
    const char* target;
    const char* kernelMacro;
    size_t maxDxbcBytes;
    long long maxCompileMs;
};

struct CompiledShader {
    ComPtr<ID3DBlob> code;
    size_t bytes = 0;
    long long ms = 0;
};

struct CbufferLayout {
    const std::string* source;
    const char* cbName;
    size_t hostBytes;
};

std::string shaderKey(const ShaderCeiling& shader) {
    std::string key = std::string(shader.name) + ':' + shader.entry;
    if (shader.kernelMacro) key += std::string(":") + shader.kernelMacro;
    return key;
}

bool compileCold(const ShaderCeiling& shader, CompiledShader& out) {
    const D3D_SHADER_MACRO macros[] = {{shader.kernelMacro, "1"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> errors;
    const auto start = std::chrono::steady_clock::now();
    const HRESULT status = D3DCompile(shader.source->data(), shader.source->size(), shader.name,
        shader.kernelMacro ? macros : nullptr, nullptr, shader.entry, shader.target, kProductionFlags, 0,
        &out.code, &errors);
    out.ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    if (FAILED(status)) {
        std::cerr << "FAIL: " << shaderKey(shader) << " does not compile\n";
        if (errors) std::cerr << static_cast<const char*>(errors->GetBufferPointer());
        return false;
    }
    out.bytes = out.code->GetBufferSize();
    return true;
}

std::string hresultText(HRESULT status) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(status));
    return text;
}

ID3D11ShaderReflectionConstantBuffer* reflectCbuffer(ID3DBlob* code, const std::string& label, const char* cbName,
                                                     ComPtr<ID3D11ShaderReflection>& reflection,
                                                     D3D11_SHADER_BUFFER_DESC& desc) {
    const HRESULT reflected = D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection));
    if (FAILED(reflected)) {
        std::cerr << "FAIL: " << label << " D3DReflect failed (" << hresultText(reflected) << ")\n";
        return nullptr;
    }
    auto* buffer = reflection->GetConstantBufferByName(cbName);
    const HRESULT described = buffer->GetDesc(&desc);
    if (FAILED(described)) {
        std::cerr << "FAIL: " << label << " cbuffer " << cbName << " is not in the reflection (GetDesc "
                  << hresultText(described) << ")\n";
        return nullptr;
    }
    return buffer;
}

bool cbufferMatches(ID3DBlob* code, const std::string& label, const char* cbName, size_t hostBytes) {
    ComPtr<ID3D11ShaderReflection> reflection;
    D3D11_SHADER_BUFFER_DESC desc{};
    if (!reflectCbuffer(code, label, cbName, reflection, desc)) return false;
    if (desc.Size != hostBytes) {
        std::cerr << "FAIL: " << label << " cbuffer " << cbName << " is " << desc.Size
                  << " B, host struct is " << hostBytes << " B\n";
        return false;
    }
    return true;
}

bool variableAt(ID3D11ShaderReflectionConstantBuffer* buffer, const char* name, UINT offset, UINT size) {
    D3D11_SHADER_VARIABLE_DESC variable{};
    const HRESULT described = buffer->GetVariableByName(name)->GetDesc(&variable);
    if (FAILED(described)) {
        std::cerr << "FAIL: Params." << name << " is not in the reflection (GetDesc " << hresultText(described) << ")\n";
        return false;
    }
    if (variable.StartOffset != offset || variable.Size != size) {
        std::cerr << "FAIL: Params." << name << " is at offset " << variable.StartOffset << " (" << variable.Size
                  << " B), host struct expects " << offset << " (" << size << " B)\n";
        return false;
    }
    return true;
}

bool photoParamsLayoutMatches(ID3DBlob* code) {
    ComPtr<ID3D11ShaderReflection> reflection;
    D3D11_SHADER_BUFFER_DESC description{};
    auto* buffer = reflectCbuffer(code, "RawLab photo shader:main", "Params", reflection, description);
    if (!buffer) return false;
    if (description.Size != 4752) {
        std::cerr << "FAIL: RawLab photo shader:main cbuffer Params is " << description.Size
                  << " B, host struct is 4752 B\n";
        return false;
    }
    const char* hsl[] = {"hslHue", "hslSaturation", "hslLightness"};
    for (UINT index = 0; index < 3; ++index) {
        if (!variableAt(buffer, hsl[index], 224 + index * 32, 32)) return false;
    }
    return variableAt(buffer, "toneControls", 320, 16) && variableAt(buffer, "colorGrading", 336, 48) &&
        variableAt(buffer, "curveRanges", 384, 2048) && variableAt(buffer, "curveTangents", 2432, 2048) &&
        variableAt(buffer, "curveCounts", 4480, 16) && variableAt(buffer, "curveFlags", 4496, 16) &&
        variableAt(buffer, "parametricAmps", 4512, 16) && variableAt(buffer, "parametricSplits", 4528, 16) &&
        variableAt(buffer, "colorGradingGlobal", 4544, 16) && variableAt(buffer, "colorGradingMix", 4560, 16) &&
        variableAt(buffer, "band", 4576, 16) && variableAt(buffer, "basicV3", 4592, 16) &&
        variableAt(buffer, "basicTone", 4608, 16) && variableAt(buffer, "contrastV5", 4624, 16) &&
        variableAt(buffer, "basicToneV5A", 4640, 16) && variableAt(buffer, "basicToneV5B", 4656, 16) &&
        variableAt(buffer, "vibranceV5A", 4672, 16) && variableAt(buffer, "vibranceV5B", 4688, 16) &&
        variableAt(buffer, "displayV5Mat", 4704, 48);
}
}

int main() {
    const std::string filterTail = std::string(kFilmOpticsSharedShaderBody) + filterShaderBody() +
        "\n[numthreads(128,1,1)] void main(uint3 id : SV_DispatchThreadID) { filterPixel(baseIndex + id.x); }\n";
    const std::string filterRgb = std::string(d3d11FilterRgbShaderPrefix()) + filterTail;
    const std::string filterProxy = std::string(d3d11FilterProxyShaderPrefix()) + filterTail;
    const std::string filterFloat = std::string(d3d11FilterFloatShaderPrefix()) + filterTail;
    const std::string captureFloat = std::string(d3d11FilterFloatShaderPrefix()) + captureSharpeningShaderBody() +
        "\n[numthreads(128,1,1)] void main(uint3 id : SV_DispatchThreadID) { captureSharpeningPixel(baseIndex + id.x); }\n";
    const std::string surface = kD3DSurfaceShaderSource;
    const std::string eaw = d3d11EawShaderSource();
    const std::string& hdrShader = hdr::d3d11HdrShaderSource();
    const std::string& hdrSurface = hdr::d3d11HdrDisplaySurfaceShaderSource();
    const std::string analog = rawlab::analog::buildD3D11AnalogShaderSource();

    constexpr size_t kFloorBytes = 8 * KiB;
    constexpr long long kFloorMs = 10000;
    const std::vector<ShaderCeiling> shaders = {
        {"RawLab photo shader", &kD3DPhotoShader, "main", "cs_5_0", nullptr, 256 * KiB, 60000},
        {"RawLab spatial shader", &kD3DSpatialShader, "main", "cs_5_0", nullptr, 84 * KiB, kFloorMs},
        {"RawLab photo rgb filters", &filterRgb, "main", "cs_5_0", nullptr, 112 * KiB, kFloorMs},
        {"RawLab photo proxy filters", &filterProxy, "main", "cs_5_0", nullptr, 100 * KiB, kFloorMs},
        {"RawLab filters", &filterFloat, "main", "cs_5_0", nullptr, 88 * KiB, kFloorMs},
        {"RawLab capture sharpening", &captureFloat, "main", "cs_5_0", nullptr, 64 * KiB, kFloorMs},
        {"RawLab basic field shader", &kD3DBasicFieldShader, "main", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab geometry shader", &kD3DGeometryShader, "main", "cs_5_0", nullptr, 20 * KiB, kFloorMs},
        {"RawLab output post shader", &kD3DOutputPostShader, "outputSharpen3x3", "cs_5_0", nullptr, 16 * KiB, kFloorMs},
        {"RawLab output post shader", &kD3DOutputPostShader, "quantizeTpdfUint8", "cs_5_0", nullptr, 36 * KiB, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoAnalysisImage", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoMinH", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoMinV", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoDarkHistogram", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoFindAirlightThreshold", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoSumAirlightPartials", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoFinalizeAirlight", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoDehazeNormDark", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoDehazeTransmission", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoBoxMean4H", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoBoxMean4VCoeff", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoBoxMean4HVec", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoBoxMean4VPackDehaze", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoBoxMean1H", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoBoxMean1V", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoSelfGuidedCoeff", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoSelfGuidedVCoeff", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoPackClarityField", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoTexV5Downsample", "cs_5_0", nullptr, 16 * KiB, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoTexV5BoxH", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoTexV5VarPrepV", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoTexV5FinalH", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab atmo shader", &kD3DAtmoShader, "atmoTexV5FinalV", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaRgbToLab", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaLabToRgb", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaEstimatePatch", "cs_5_0", nullptr, 60 * KiB, 15000},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaBuildProfile", "cs_5_0", nullptr, 44 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaExtractAndBlurGuideH", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaBlurGuideH", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaBlurGuideV", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaGuideProducts", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaGuideMeanRows", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaGuideMeanCols", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaGuideCoefficients", "cs_5_0", nullptr, 16 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaGuideReconstructDelta", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaGaussBlur2H", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaGaussBlur2VSub", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaHighPassPowerAndSmoothLH", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaApplyFineUpdate", "cs_5_0", nullptr, 16 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaCoarseDownsampleArea", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaCoarseUpsampleAdd", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab chroma shader", &kD3DChromaShader, "chromaCoarseFinalize", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab spot heal shader", &kD3DSpotHealShader, "main", "cs_5_0", nullptr, 92 * KiB, kFloorMs},
        {"RawLab local masks shader", &kD3DLocalMaskShader, "localMasksExecute", "cs_5_0", nullptr, 148 * KiB, kFloorMs},
        {"RawLab local masks anchor shader", &kD3DLocalMaskShader, "localMasksSampleAnchors", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab local masks prefix shader", &kD3DLocalMaskShader, "localMasksBuildBrushPrefix", "cs_5_0", nullptr, 32 * KiB, kFloorMs},
        {"RawLab surface vs", &surface, "surfaceVs", "vs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab surface ps", &surface, "surfacePs", "ps_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab surface stats cs", &surface, "surfaceStatsCs", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab eaw", &eaw, "eawNormalizeOpponent", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab eaw", &eaw, "eawFilterScale", "cs_5_0", nullptr, 40 * KiB, kFloorMs},
        {"RawLab eaw", &eaw, "eawEnergyReduce1", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab eaw", &eaw, "eawEnergyReduce2", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab eaw", &eaw, "eawExtractPatch", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab eaw", &eaw, "eawInvOpponentAndDiff", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab eaw", &eaw, "eawGaussianBlurH", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab eaw", &eaw, "eawGaussianBlurV", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab eaw", &eaw, "eawRestoreCenter", "cs_5_0", nullptr, 12 * KiB, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_edit_main", "cs_5_0", nullptr, 100 * KiB, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_geometry_main", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_resample_h_main", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_resample_v_main", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_detail_stops_main", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_detail_veil_sample_main", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_detail_apply_main", "cs_5_0", nullptr, 16 * KiB, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_effects_main", "cs_5_0", nullptr, 24 * KiB, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_output_sharpen_main", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_analyze_luminance_main", "cs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab HDR shader", &hdrShader, "hdr_map_display_main", "cs_5_0", nullptr, 16 * KiB, kFloorMs},
        {"RawLab HDR surface vs", &hdrSurface, "hdr_map_display_surface_vs", "vs_5_0", nullptr, kFloorBytes, kFloorMs},
        {"RawLab HDR surface ps", &hdrSurface, "hdr_map_display_surface_ps", "ps_5_0", nullptr, kFloorBytes, kFloorMs},
        {"KERNEL_SCATTER", &analog, "main", "cs_5_0", "KERNEL_SCATTER", 20 * KiB, kFloorMs},
        {"KERNEL_DOWNSAMPLE_H", &analog, "main", "cs_5_0", "KERNEL_DOWNSAMPLE_H", 12 * KiB, kFloorMs},
        {"KERNEL_DOWNSAMPLE_V", &analog, "main", "cs_5_0", "KERNEL_DOWNSAMPLE_V", 12 * KiB, kFloorMs},
        {"KERNEL_BLUR_H", &analog, "main", "cs_5_0", "KERNEL_BLUR_H", kFloorBytes, kFloorMs},
        {"KERNEL_BLUR_V", &analog, "main", "cs_5_0", "KERNEL_BLUR_V", kFloorBytes, kFloorMs},
        {"KERNEL_DIFF_COMPOSITE", &analog, "main", "cs_5_0", "KERNEL_DIFF_COMPOSITE", kFloorBytes, kFloorMs},
        {"KERNEL_FILM_PREP", &analog, "main", "cs_5_0", "KERNEL_FILM_PREP", kFloorBytes, kFloorMs},
        {"KERNEL_MTF_BLUR_H", &analog, "main", "cs_5_0", "KERNEL_MTF_BLUR_H", kFloorBytes, kFloorMs},
        {"KERNEL_MTF_BLUR_V", &analog, "main", "cs_5_0", "KERNEL_MTF_BLUR_V", kFloorBytes, kFloorMs},
        {"KERNEL_FILM_PIERCE_CANVAS", &analog, "main", "cs_5_0", "KERNEL_FILM_PIERCE_CANVAS", kFloorBytes, kFloorMs},
        {"KERNEL_HALATION_COMP", &analog, "main", "cs_5_0", "KERNEL_HALATION_COMP", kFloorBytes, kFloorMs},
        {"KERNEL_STOCK_GRAIN", &analog, "main", "cs_5_0", "KERNEL_STOCK_GRAIN", 60 * KiB, kFloorMs},
        {"KERNEL_DIR_STEP", &analog, "main", "cs_5_0", "KERNEL_DIR_STEP", kFloorBytes, kFloorMs},
        {"KERNEL_ACUTANCE_SUB", &analog, "main", "cs_5_0", "KERNEL_ACUTANCE_SUB", kFloorBytes, kFloorMs},
        {"KERNEL_ACUTANCE_APPLY", &analog, "main", "cs_5_0", "KERNEL_ACUTANCE_APPLY", kFloorBytes, kFloorMs},
        {"KERNEL_SCAN_AUTOWB", &analog, "main", "cs_5_0", "KERNEL_SCAN_AUTOWB", 20 * KiB, kFloorMs},
        {"KERNEL_FILM_FINISH", &analog, "main", "cs_5_0", "KERNEL_FILM_FINISH", 40 * KiB, kFloorMs},
    };
    const std::vector<CbufferLayout> cbufferLayouts = {
        {&kD3DSpatialShader, "SpatialParamsBuffer", sizeof(SpatialGpuParams)},
        {&filterRgb, "Parameters", sizeof(FilterParams)},
        {&filterProxy, "Parameters", sizeof(FilterParams)},
        {&filterFloat, "Parameters", sizeof(FilterParams)},
        {&captureFloat, "Parameters", sizeof(FilterParams)},
        {&kD3DBasicFieldShader, "BasicFieldCb", sizeof(D3DBasicFieldGpuParams)},
        {&kD3DGeometryShader, "GeometryCb", sizeof(D3DGeometryGpuParams)},
        {&kD3DOutputPostShader, "OutputPostCb", sizeof(D3DOutputPostGpuParams)},
        {&kD3DAtmoShader, "AtmoCb", sizeof(D3DAtmoFieldGpuParams)},
        {&kD3DChromaShader, "ChromaCb", sizeof(D3DChromaGpuParams)},
        {&kD3DSpotHealShader, "SpotHealCb", sizeof(D3DSpotHealGpuParams)},
        {&kD3DLocalMaskShader, "LocalMaskCb", sizeof(D3DLocalMaskGpuParams)},
    };

    std::map<std::string, CompiledShader> compiled;
    int failures = 0;
    long long totalMs = 0;
    for (const auto& shader : shaders) {
        std::cout << shaderKey(shader) << std::endl;
        CompiledShader result;
        if (!compileCold(shader, result)) {
            ++failures;
            continue;
        }
        totalMs += result.ms;
        std::cout << "  DXBC " << result.bytes << " B (max " << shader.maxDxbcBytes << "), "
                  << result.ms << " ms (max " << shader.maxCompileMs << ")" << std::endl;
        if (result.bytes > shader.maxDxbcBytes) {
            std::cerr << "FAIL: " << shaderKey(shader) << " DXBC " << result.bytes << " B exceeds its "
                      << shader.maxDxbcBytes << " B ceiling (FXC inlining regression?)\n";
            ++failures;
        }
        if (result.ms > shader.maxCompileMs) {
            std::cerr << "FAIL: " << shaderKey(shader) << " cold compile took " << result.ms
                      << " ms, ceiling " << shader.maxCompileMs << " ms\n";
            ++failures;
        }
        compiled.emplace(shaderKey(shader), std::move(result));
    }
    std::cout << shaders.size() << " D3D11 entry points, " << totalMs << " ms of cold FXC compile" << std::endl;
    if (failures != 0) {
        std::cerr << "FAIL: " << failures << " D3D11 shader compile or ceiling failure(s)\n";
        return 1;
    }

    if (!photoParamsLayoutMatches(compiled.at("RawLab photo shader:main").code.Get())) {
        std::cerr << "FAIL: RawLab photo shader Params layout differs from the host struct\n";
        return 1;
    }
    for (const auto& shader : shaders) {
        for (const auto& layout : cbufferLayouts) {
            if (layout.source == shader.source &&
                !cbufferMatches(compiled.at(shaderKey(shader)).code.Get(), shaderKey(shader), layout.cbName,
                                layout.hostBytes)) {
                return 1;
            }
        }
    }

    std::cout << "PASS: " << shaders.size() << " D3D11 entry points compile cold within their DXBC size and "
              << "compile-time ceilings; reflected constants match host layouts (4752B, "
              << sizeof(SpatialGpuParams) << "B, " << sizeof(FilterParams) << "B)\n";
    std::cout << "Shader compilation/reflection does not establish hardware GPU execution\n";
    return 0;
}
