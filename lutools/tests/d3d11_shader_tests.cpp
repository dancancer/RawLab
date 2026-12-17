#include "gpu/d3d11_photo_shader.h"
#include "gpu/d3d11_photo.h"
#include "gpu/compute_denoise.h"
#include "gpu/compute_denoise_shader.h"
#include "gpu/photo_film_optics_shader.h"
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <wrl/client.h>
#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

int main() {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3DBlob> code, errors;
    const auto compileStart = std::chrono::steady_clock::now();
    const auto status = D3DCompile(sony2fuji::kD3DPhotoShader.data(), sony2fuji::kD3DPhotoShader.size(),
        "RawLab photo shader", nullptr, nullptr, "main", "cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &code, &errors);
    const auto compileMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - compileStart).count();
    if (FAILED(status)) {
        if (errors) std::cerr << static_cast<const char*>(errors->GetBufferPointer());
        return 1;
    }
    const size_t photoDxbcBytes = code->GetBufferSize();
    std::cout << "kD3DPhotoShader DXBC = " << photoDxbcBytes << " bytes in " << compileMs << " ms\n";
    constexpr size_t kMaxPhotoDxbcBytes = 256u * 1024u;
    constexpr long long kMaxPhotoCompileMs = 60000;
    if (photoDxbcBytes > kMaxPhotoDxbcBytes) {
        std::cerr << "FAIL: kD3DPhotoShader DXBC size " << photoDxbcBytes
                  << " bytes exceeds " << kMaxPhotoDxbcBytes << " byte ceiling (FXC inlining regression)\n";
        return 1;
    }
    if (compileMs > kMaxPhotoCompileMs) {
        std::cerr << "FAIL: kD3DPhotoShader D3DCompile took " << compileMs
                  << " ms (exceeds " << kMaxPhotoCompileMs << " ms ceiling)\n";
        return 1;
    }
    ComPtr<ID3D11ShaderReflection> reflection;
    if (FAILED(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)))) return 1;
    auto* buffer = reflection->GetConstantBufferByName("Params");
    D3D11_SHADER_BUFFER_DESC description{};
    if (FAILED(buffer->GetDesc(&description)) || description.Size != 4624) return 1;
    const char* names[] = {"hslHue", "hslSaturation", "hslLightness"};
    for (unsigned index = 0; index < 3; ++index) {
        D3D11_SHADER_VARIABLE_DESC variable{};
        if (FAILED(buffer->GetVariableByName(names[index])->GetDesc(&variable)) ||
            variable.StartOffset != 224 + index * 32 || variable.Size != 32) return 1;
    }
    D3D11_SHADER_VARIABLE_DESC tone{};
    if (FAILED(buffer->GetVariableByName("toneControls")->GetDesc(&tone)) ||
        tone.StartOffset!=320 || tone.Size!=16) return 1;
    D3D11_SHADER_VARIABLE_DESC grading{};
    if (FAILED(buffer->GetVariableByName("colorGrading")->GetDesc(&grading)) ||
        grading.StartOffset!=336 || grading.Size!=48) return 1;
    D3D11_SHADER_VARIABLE_DESC ranges{}, tangents{};
    if (FAILED(buffer->GetVariableByName("curveRanges")->GetDesc(&ranges)) ||
        ranges.StartOffset != 384 || ranges.Size != 2048) return 1;
    if (FAILED(buffer->GetVariableByName("curveTangents")->GetDesc(&tangents)) ||
        tangents.StartOffset != 2432 || tangents.Size != 2048) return 1;
    D3D11_SHADER_VARIABLE_DESC curveCounts{}, curveFlags{}, parametricAmps{}, parametricSplits{};
    if (FAILED(buffer->GetVariableByName("curveCounts")->GetDesc(&curveCounts)) ||
        curveCounts.StartOffset != 4480 || curveCounts.Size != 16) return 1;
    if (FAILED(buffer->GetVariableByName("curveFlags")->GetDesc(&curveFlags)) ||
        curveFlags.StartOffset != 4496 || curveFlags.Size != 16) return 1;
    if (FAILED(buffer->GetVariableByName("parametricAmps")->GetDesc(&parametricAmps)) ||
        parametricAmps.StartOffset != 4512 || parametricAmps.Size != 16) return 1;
    if (FAILED(buffer->GetVariableByName("parametricSplits")->GetDesc(&parametricSplits)) ||
        parametricSplits.StartOffset != 4528 || parametricSplits.Size != 16) return 1;
    D3D11_SHADER_VARIABLE_DESC gradingGlobal{}, gradingMix{};
    if (FAILED(buffer->GetVariableByName("colorGradingGlobal")->GetDesc(&gradingGlobal)) ||
        gradingGlobal.StartOffset != 4544 || gradingGlobal.Size != 16) return 1;
    if (FAILED(buffer->GetVariableByName("colorGradingMix")->GetDesc(&gradingMix)) ||
        gradingMix.StartOffset != 4560 || gradingMix.Size != 16) return 1;
    D3D11_SHADER_VARIABLE_DESC band{}, basicV3{}, basicTone{};
    if (FAILED(buffer->GetVariableByName("band")->GetDesc(&band)) || band.StartOffset != 4576 || band.Size != 16) return 1;
    if (FAILED(buffer->GetVariableByName("basicV3")->GetDesc(&basicV3)) || basicV3.StartOffset != 4592 || basicV3.Size != 16) return 1;
    if (FAILED(buffer->GetVariableByName("basicTone")->GetDesc(&basicTone)) || basicTone.StartOffset != 4608 || basicTone.Size != 16) return 1;

    ComPtr<ID3DBlob> spatialCode, spatialErrors;
    const auto spatialStatus = D3DCompile(sony2fuji::kD3DSpatialShader.data(), sony2fuji::kD3DSpatialShader.size(),
        "RawLab spatial shader", nullptr, nullptr, "main", "cs_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &spatialCode, &spatialErrors);
    if (FAILED(spatialStatus)) {
        if (spatialErrors) std::cerr << static_cast<const char*>(spatialErrors->GetBufferPointer());
        return 1;
    }
    ComPtr<ID3D11ShaderReflection> spatialReflection;
    if (FAILED(D3DReflect(spatialCode->GetBufferPointer(), spatialCode->GetBufferSize(), IID_PPV_ARGS(&spatialReflection)))) return 1;
    auto* spatialBuffer = spatialReflection->GetConstantBufferByName("SpatialParamsBuffer");
    D3D11_SHADER_BUFFER_DESC spatialDesc{};
    if (FAILED(spatialBuffer->GetDesc(&spatialDesc)) || spatialDesc.Size != sizeof(sony2fuji::SpatialGpuParams)) return 1;

    const std::string filterTail = std::string(sony2fuji::kFilmOpticsSharedShaderBody) + filterShaderBody() +
        "\n[numthreads(128,1,1)] void main(uint3 id : SV_DispatchThreadID) { filterPixel(baseIndex + id.x); }\n";
    for (const auto& entry : {
             std::pair<const char*, std::string>{"RawLab photo rgb filters", std::string(sony2fuji::d3d11FilterRgbShaderPrefix()) + filterTail},
             std::pair<const char*, std::string>{"RawLab photo proxy filters", std::string(sony2fuji::d3d11FilterProxyShaderPrefix()) + filterTail}}) {
        ComPtr<ID3DBlob> filterCode, filterErrors;
        const auto filterStatus = D3DCompile(entry.second.data(), entry.second.size(),
            entry.first, nullptr, nullptr, "main", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &filterCode, &filterErrors);
        if (FAILED(filterStatus)) {
            if (filterErrors) std::cerr << entry.first << ": " << static_cast<const char*>(filterErrors->GetBufferPointer());
            return 1;
        }
        ComPtr<ID3D11ShaderReflection> filterReflection;
        if (FAILED(D3DReflect(filterCode->GetBufferPointer(), filterCode->GetBufferSize(), IID_PPV_ARGS(&filterReflection)))) return 1;
        auto* filterBuffer = filterReflection->GetConstantBufferByName("Parameters");
        D3D11_SHADER_BUFFER_DESC filterDesc{};
        if (FAILED(filterBuffer->GetDesc(&filterDesc)) || filterDesc.Size != sizeof(sony2fuji::FilterParams)) return 1;
    }

    struct Wave3bCheck {
        const char* name;
        const std::string* src;
        const char* entry;
        const char* cbName;
        size_t expectedCbBytes;
    };
    const std::vector<Wave3bCheck> wave3bChecks = {
        {"RawLab basic field shader", &sony2fuji::kD3DBasicFieldShader, "main", "BasicFieldCb", sizeof(sony2fuji::D3DBasicFieldGpuParams)},
        {"RawLab geometry shader", &sony2fuji::kD3DGeometryShader, "main", "GeometryCb", sizeof(sony2fuji::D3DGeometryGpuParams)},
        {"RawLab output sharpen shader", &sony2fuji::kD3DOutputPostShader, "outputSharpen3x3", "OutputPostCb", sizeof(sony2fuji::D3DOutputPostGpuParams)},
        {"RawLab quantize TPDF shader", &sony2fuji::kD3DOutputPostShader, "quantizeTpdfUint8", "OutputPostCb", sizeof(sony2fuji::D3DOutputPostGpuParams)},
        {"RawLab atmo analysis", &sony2fuji::kD3DAtmoShader, "atmoAnalysisImage", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo minH", &sony2fuji::kD3DAtmoShader, "atmoMinH", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo minV", &sony2fuji::kD3DAtmoShader, "atmoMinV", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo darkHist", &sony2fuji::kD3DAtmoShader, "atmoDarkHistogram", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo findThresh", &sony2fuji::kD3DAtmoShader, "atmoFindAirlightThreshold", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo sumPartials", &sony2fuji::kD3DAtmoShader, "atmoSumAirlightPartials", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo finalizeAir", &sony2fuji::kD3DAtmoShader, "atmoFinalizeAirlight", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo normDark", &sony2fuji::kD3DAtmoShader, "atmoDehazeNormDark", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo trans", &sony2fuji::kD3DAtmoShader, "atmoDehazeTransmission", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo box4H", &sony2fuji::kD3DAtmoShader, "atmoBoxMean4H", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo box4V", &sony2fuji::kD3DAtmoShader, "atmoBoxMean4VCoeff", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo box4HVec", &sony2fuji::kD3DAtmoShader, "atmoBoxMean4HVec", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo box4VPack", &sony2fuji::kD3DAtmoShader, "atmoBoxMean4VPackDehaze", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo box1H", &sony2fuji::kD3DAtmoShader, "atmoBoxMean1H", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo box1V", &sony2fuji::kD3DAtmoShader, "atmoBoxMean1V", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo selfCoeff", &sony2fuji::kD3DAtmoShader, "atmoSelfGuidedCoeff", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo selfVCoeff", &sony2fuji::kD3DAtmoShader, "atmoSelfGuidedVCoeff", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab atmo packClarity", &sony2fuji::kD3DAtmoShader, "atmoPackClarityField", "AtmoCb", sizeof(sony2fuji::D3DAtmoFieldGpuParams)},
        {"RawLab chroma rgbToLab", &sony2fuji::kD3DChromaShader, "chromaRgbToLab", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma labToRgb", &sony2fuji::kD3DChromaShader, "chromaLabToRgb", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma estPatch", &sony2fuji::kD3DChromaShader, "chromaEstimatePatch", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma buildProf", &sony2fuji::kD3DChromaShader, "chromaBuildProfile", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma extBlurH", &sony2fuji::kD3DChromaShader, "chromaExtractAndBlurGuideH", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma blurH", &sony2fuji::kD3DChromaShader, "chromaBlurGuideH", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma blurV", &sony2fuji::kD3DChromaShader, "chromaBlurGuideV", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma guideProd", &sony2fuji::kD3DChromaShader, "chromaGuideProducts", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma guideMR", &sony2fuji::kD3DChromaShader, "chromaGuideMeanRows", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma guideMC", &sony2fuji::kD3DChromaShader, "chromaGuideMeanCols", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma guideCoeff", &sony2fuji::kD3DChromaShader, "chromaGuideCoefficients", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma guideRec", &sony2fuji::kD3DChromaShader, "chromaGuideReconstructDelta", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma gaussH", &sony2fuji::kD3DChromaShader, "chromaGaussBlur2H", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma gaussV", &sony2fuji::kD3DChromaShader, "chromaGaussBlur2VSub", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma highPass", &sony2fuji::kD3DChromaShader, "chromaHighPassPowerAndSmoothLH", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma fineUp", &sony2fuji::kD3DChromaShader, "chromaApplyFineUpdate", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma coarseDS", &sony2fuji::kD3DChromaShader, "chromaCoarseDownsampleArea", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma coarseUS", &sony2fuji::kD3DChromaShader, "chromaCoarseUpsampleAdd", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab chroma coarseFin", &sony2fuji::kD3DChromaShader, "chromaCoarseFinalize", "ChromaCb", sizeof(sony2fuji::D3DChromaGpuParams)},
        {"RawLab spot heal shader", &sony2fuji::kD3DSpotHealShader, "main", "SpotHealCb", sizeof(sony2fuji::D3DSpotHealGpuParams)},
        {"RawLab local masks execute", &sony2fuji::kD3DLocalMaskShader, "localMasksExecute", "LocalMaskCb", sizeof(sony2fuji::D3DLocalMaskGpuParams)},
        {"RawLab local masks sample anchors", &sony2fuji::kD3DLocalMaskShader, "localMasksSampleAnchors", "LocalMaskCb", sizeof(sony2fuji::D3DLocalMaskGpuParams)},
    };
    for (const auto& chk : wave3bChecks) {
        ComPtr<ID3DBlob> cCode, cErr;
        const auto cStat = D3DCompile(chk.src->data(), chk.src->size(), chk.name, nullptr, nullptr, chk.entry, "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &cCode, &cErr);
        if (FAILED(cStat)) {
            std::cerr << chk.name << " (" << chk.entry << ") failed:\n";
            if (cErr) std::cerr << static_cast<const char*>(cErr->GetBufferPointer());
            return 1;
        }
        ComPtr<ID3D11ShaderReflection> refl;
        if (FAILED(D3DReflect(cCode->GetBufferPointer(), cCode->GetBufferSize(), IID_PPV_ARGS(&refl)))) return 1;
        auto* cb = refl->GetConstantBufferByName(chk.cbName);
        D3D11_SHADER_BUFFER_DESC cbDesc{};
        if (FAILED(cb->GetDesc(&cbDesc)) || cbDesc.Size != chk.expectedCbBytes) {
            std::cerr << chk.name << " (" << chk.entry << ") cbuffer " << chk.cbName
                      << " size mismatch: got " << cbDesc.Size << ", expected " << chk.expectedCbBytes << "\n";
            return 1;
        }
    }

    std::cout << "PASS: cs_5_0 color, spatial, resident filter & Wave3B shaders compile; reflected constants match host layouts ("
              << description.Size << "B, " << spatialDesc.Size << "B, " << sizeof(sony2fuji::FilterParams) << "B)\n";
    std::cout << "Shader compilation/reflection does not establish hardware GPU execution\n";
    return 0;
}
