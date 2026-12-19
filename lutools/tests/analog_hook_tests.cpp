#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "domain/recipe/analog_internal.h"
#include "pipeline/sdr/gpu_admission.h"
#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_state.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "codecs/raw/raw_focal_length.h"
#include "backends/gpu/common/photo_gpu.h"

#include "nlohmann/json.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct MockState {
    std::vector<std::string> callOrder;
    std::string lastDiffJson;
    std::string lastFilmJson;
    float lastFocal = -1.0f;
    int32_t lastDiffW = 0;
    int32_t lastDiffH = 0;
    int32_t lastDiffFullW = 0;
    int32_t lastDiffFullH = 0;
    int32_t lastFilmFullW = 0;
    int32_t lastFilmFullH = 0;
    uint32_t lastDiffPurpose = 999u;
    uint32_t lastFilmPurpose = 999u;
    bool ready = true;
    int32_t maxUnlockedMajor = 2147483647;
    int32_t forceMetalStatus = RAWLAB_ANALOG_OK;
    int metalCallCount = 0;
    int trimCount = 0;
    int haloQueryCount = 0;
};

char* copyCStr(const std::string& s) {
    char* p = static_cast<char*>(std::malloc(s.size() + 1u));
    if (p) std::memcpy(p, s.c_str(), s.size() + 1u);
    return p;
}

void freeCStr(char* p) { std::free(p); }

int32_t mockCatalogJson(void*, char** outJson) {
    *outJson = copyCStr(R"({"diffusion":[{"family":"Black Pro-Mist","preset":"Quarter","tier":"free"}]})");
    return RAWLAB_ANALOG_OK;
}

int32_t mockQueryReady(void* ctx) {
    return static_cast<MockState*>(ctx)->ready ? 1 : 0;
}

void mockSetMaxUnlockedMajor(void* ctx, int32_t major) {
    static_cast<MockState*>(ctx)->maxUnlockedMajor = major;
}

int32_t mockQueryRoiHalo(void* ctx, const rawlab_analog_halo_query_v1*, int32_t* outHalo) {
    ++static_cast<MockState*>(ctx)->haloQueryCount;
    *outHalo = 0;
    return RAWLAB_ANALOG_OK;
}

void mockTrimMemory(void* ctx) {
    ++static_cast<MockState*>(ctx)->trimCount;
}

int32_t mockDiffusionCpu(void* ctx, const rawlab_analog_linear_view_v1* image,
                         const rawlab_analog_diffusion_exec_v1* exec) {
    assert(image && image->struct_size == sizeof(rawlab_analog_linear_view_v1));
    assert(exec && exec->struct_size == sizeof(rawlab_analog_diffusion_exec_v1));
    auto* st = static_cast<MockState*>(ctx);
    st->callOrder.push_back("diffusion");
    st->lastDiffJson = exec->params_json ? exec->params_json : "";
    st->lastFocal = exec->exif_focal_35mm;
    st->lastDiffW = image->width;
    st->lastDiffH = image->height;
    st->lastDiffFullW = image->full_width;
    st->lastDiffFullH = image->full_height;
    st->lastDiffPurpose = exec->purpose;
    const size_t n = static_cast<size_t>(image->width) * static_cast<size_t>(image->height);
    for (size_t i = 0; i < n; ++i) {
        image->rgb[i * 3 + 0] += 0.05f;
        image->rgb[i * 3 + 1] += 0.02f;
    }
    return RAWLAB_ANALOG_OK;
}

int32_t mockFilmCpu(void* ctx, const rawlab_analog_linear_view_v1* inView,
                    const rawlab_analog_linear_view_v1* outView,
                    const rawlab_analog_film_exec_v1* exec) {
    assert(inView && inView->struct_size == sizeof(rawlab_analog_linear_view_v1));
    assert(outView && outView->struct_size == sizeof(rawlab_analog_linear_view_v1));
    assert(exec && exec->struct_size == sizeof(rawlab_analog_film_exec_v1));
    auto* st = static_cast<MockState*>(ctx);
    st->callOrder.push_back("film");
    st->lastFilmJson = exec->params_json ? exec->params_json : "";
    st->lastFilmFullW = inView->full_width;
    st->lastFilmFullH = inView->full_height;
    st->lastFilmPurpose = exec->purpose;
    const size_t n = static_cast<size_t>(inView->width) * static_cast<size_t>(inView->height);
    for (size_t i = 0; i < n; ++i) {
        outView->rgb[i * 3 + 0] = std::min(1.0f, inView->rgb[i * 3 + 0] * 1.5f);
        outView->rgb[i * 3 + 1] = std::min(1.0f, inView->rgb[i * 3 + 1] * 1.2f);
        outView->rgb[i * 3 + 2] = std::min(1.0f, inView->rgb[i * 3 + 2] * 0.9f);
    }
    return RAWLAB_ANALOG_OK;
}

int32_t mockDiffusionMetal(void* ctx, const rawlab_analog_metal_view_v1* view,
                           const rawlab_analog_diffusion_exec_v1* exec) {
    assert(view && view->struct_size == sizeof(rawlab_analog_metal_view_v1));
    assert(exec && exec->struct_size == sizeof(rawlab_analog_diffusion_exec_v1));
    auto* st = static_cast<MockState*>(ctx);
    ++st->metalCallCount;
    st->lastDiffFullW = view->full_width;
    st->lastDiffFullH = view->full_height;
    return st->forceMetalStatus;
}

int32_t mockFilmMetal(void* ctx, const rawlab_analog_metal_view_v1* view,
                      const rawlab_analog_film_exec_v1* exec) {
    assert(view && view->struct_size == sizeof(rawlab_analog_metal_view_v1));
    assert(exec && exec->struct_size == sizeof(rawlab_analog_film_exec_v1));
    auto* st = static_cast<MockState*>(ctx);
    ++st->metalCallCount;
    st->lastFilmFullW = view->full_width;
    st->lastFilmFullH = view->full_height;
    return st->forceMetalStatus;
}

int32_t dummyGlesDiffusion(void*, const rawlab_analog_gles_view_v1*, const rawlab_analog_diffusion_exec_v1*) { return RAWLAB_ANALOG_OK; }
int32_t dummyGlesFilm(void*, const rawlab_analog_gles_view_v1*, const rawlab_analog_film_exec_v1*) { return RAWLAB_ANALOG_OK; }
int32_t dummyD3dDiffusion(void*, const rawlab_analog_d3d11_view_v1*, const rawlab_analog_diffusion_exec_v1*) { return RAWLAB_ANALOG_OK; }
int32_t dummyD3dFilm(void*, const rawlab_analog_d3d11_view_v1*, const rawlab_analog_film_exec_v1*) { return RAWLAB_ANALOG_OK; }
int32_t zeroRoiHalo(void*, const rawlab_analog_halo_query_v1*, int32_t* outHalo) {
    *outHalo = 0;
    return RAWLAB_ANALOG_OK;
}
void noopReleaseGpuDevice(void*, uint32_t, void*) {}

void testRecipeRoundTrip() {
    const std::string doc = R"json({
      "schema_version": 21,
      "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
      "input": { "path": "in.dng", "type": "raw" },
      "edits": {
        "exposure": { "mode": "scene", "ev": 0.0, "brightness": 1.0 },
        "white_balance": { "mode": "camera" },
        "look": { "path": null, "strength": 1.0 },
        "optical_diffusion": { "enabled": true, "family": "Black Pro-Mist", "preset": "Quarter", "intensity": 0.8 },
        "film_emulsion": { "enabled": true, "stock": "Portra 160", "format": "120", "strength": 0.9 }
      },
      "output": { "path": "out.jpg", "format": "jpeg", "jpeg_quality": 95 }
    })json";

    sony2fuji::EditRecipe parsed;
    std::string error;
    assert(sony2fuji::parseEditRecipe(doc, parsed, error));
    assert(parsed.schemaVersion == 21u);
    assert(parsed.analog.diffusionPresent && parsed.analog.diffusionEnabled);
    assert(parsed.analog.filmPresent && parsed.analog.filmEnabled);
    assert(parsed.analog.diffusionJson.find("Black Pro-Mist") != std::string::npos);
    assert(parsed.analog.filmJson.find("Portra 160") != std::string::npos);

    const std::string serialized = sony2fuji::serializeEditRecipe(parsed);
    sony2fuji::EditRecipe roundTripped;
    assert(sony2fuji::parseEditRecipe(serialized, roundTripped, error));
    assert(roundTripped.schemaVersion == 21u);
    assert(roundTripped.analog.diffusionEnabled && roundTripped.analog.filmEnabled);
    assert(roundTripped.analog.diffusionJson.find("Black Pro-Mist") != std::string::npos);
    assert(roundTripped.analog.filmJson.find("Portra 160") != std::string::npos);
}

void testHooksOrderAndHostApi() {
    // Unregister BEFORE any sony2fuji_analog_available() call: engine loading must NOT overwrite it.
    sony2fuji_unregister_analog_extension();

    uint32_t caps = 999u;
    assert(sony2fuji_analog_available(&caps) == 0);
    assert(caps == RAWLAB_ANALOG_CAP_NONE);

    // Registration rejects mismatched abi_version, mismatched struct_size, or missing callbacks.
    {
        rawlab_analog_v1 badAbi{};
        badAbi.abi_version = RAWLAB_ANALOG_ABI_VERSION + 1u;
        badAbi.struct_size = sizeof(badAbi);
        assert(sony2fuji_register_analog_extension(&badAbi) == RAWLAB_ANALOG_INVALID_ARGUMENT);

        rawlab_analog_v1 badSize{};
        badSize.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        badSize.struct_size = sizeof(badSize) - 8u;
        assert(sony2fuji_register_analog_extension(&badSize) == RAWLAB_ANALOG_INVALID_ARGUMENT);

        rawlab_analog_v1 badGles{};
        badGles.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        badGles.struct_size = sizeof(badGles);
        badGles.capabilities = RAWLAB_ANALOG_CAP_GLES;
        assert(sony2fuji_register_analog_extension(&badGles) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badGles.run_diffusion_gles = dummyGlesDiffusion;
        assert(sony2fuji_register_analog_extension(&badGles) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badGles.run_film_gles = dummyGlesFilm;
        // run_* 回调齐全但缺 ROI 预留边查询，或声明了 GPU 能力却缺按设备释放，都要拒绝。
        assert(sony2fuji_register_analog_extension(&badGles) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badGles.query_roi_halo_px = zeroRoiHalo;
        assert(sony2fuji_register_analog_extension(&badGles) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badGles.release_gpu_device = noopReleaseGpuDevice;
        assert(sony2fuji_register_analog_extension(&badGles) == RAWLAB_ANALOG_OK);

        rawlab_analog_v1 badD3d{};
        badD3d.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        badD3d.struct_size = sizeof(badD3d);
        badD3d.capabilities = RAWLAB_ANALOG_CAP_D3D11;
        assert(sony2fuji_register_analog_extension(&badD3d) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badD3d.run_diffusion_d3d11 = dummyD3dDiffusion;
        assert(sony2fuji_register_analog_extension(&badD3d) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badD3d.run_film_d3d11 = dummyD3dFilm;
        badD3d.query_roi_halo_px = zeroRoiHalo;
        assert(sony2fuji_register_analog_extension(&badD3d) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badD3d.release_gpu_device = noopReleaseGpuDevice;
        assert(sony2fuji_register_analog_extension(&badD3d) == RAWLAB_ANALOG_OK);

        // 只有 CPU 能力：缺预留边查询要拒绝；没有 GPU 能力，不需要按设备释放。
        rawlab_analog_v1 cpuOnly{};
        cpuOnly.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        cpuOnly.struct_size = sizeof(cpuOnly);
        cpuOnly.capabilities = RAWLAB_ANALOG_CAP_CPU;
        cpuOnly.run_diffusion_cpu = mockDiffusionCpu;
        cpuOnly.run_film_cpu = mockFilmCpu;
        assert(sony2fuji_register_analog_extension(&cpuOnly) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        cpuOnly.query_roi_halo_px = zeroRoiHalo;
        assert(sony2fuji_register_analog_extension(&cpuOnly) == RAWLAB_ANALOG_OK);
        sony2fuji_unregister_analog_extension();
    }

    sony2fuji::ImageData img(4, 4);
    for (auto& px : img.pixels) px = sony2fuji::RGB(0.2f, 0.2f, 0.2f);

    sony2fuji::RenderParams params{};
    params.intent = sony2fuji::RenderIntent::Preview;
    params.analog.diffusionPresent = true;
    params.analog.diffusionEnabled = true;
    params.analog.diffusionJson = R"({"enabled":true,"family":"Black Pro-Mist","preset":"Quarter"})";
    params.analog.filmPresent = true;
    params.analog.filmEnabled = true;
    params.analog.filmJson = R"({"enabled":true,"stock":"CineStill 800T"})";
    params.exifFocal35mm = 85.0f;

    sony2fuji::CpuStagePass pass{};
    pass.analysisWidth = 4;
    pass.analysisHeight = 4;

    // Low-level guard only: pipeline entry points strip enabled hooks when no engine is registered
    // (see testOpenSourceBuildSkipsEnabledAnalog). An enabled hook that still reaches the chain
    // without a provider must fail instead of silently dropping Hook 2's display transform.
    assert(sony2fuji::runCpuStageChain(img, params, pass) == sony2fuji::RenderStatus::Unsupported);

    // Disabled Analog bypasses cleanly without any provider.
    sony2fuji::RenderParams disabled = params;
    disabled.analog.diffusionEnabled = false;
    disabled.analog.filmEnabled = false;
    sony2fuji::ImageData imgNeutral = img;
    assert(sony2fuji::runCpuStageChain(imgNeutral, disabled, pass) == sony2fuji::RenderStatus::Ok);

    // Register mock provider.
    MockState mock{};
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(rawlab_analog_v1);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
    provider.context = &mock;
    provider.query_catalog_json = mockCatalogJson;
    provider.free_string = freeCStr;
    provider.trim_memory = mockTrimMemory;
    provider.query_ready = mockQueryReady;
    provider.set_max_unlocked_major = mockSetMaxUnlockedMajor;
    provider.run_diffusion_cpu = mockDiffusionCpu;
    provider.run_film_cpu = mockFilmCpu;
    provider.query_roi_halo_px = zeroRoiHalo;
    assert(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK);

    assert(sony2fuji_analog_available(&caps) == 1);
    assert(caps == RAWLAB_ANALOG_CAP_CPU);

    provider.set_max_unlocked_major(provider.context, 2);
    assert(mock.maxUnlockedMajor == 2);

    mock.ready = false;
    caps = 999u;
    assert(sony2fuji_analog_available(&caps) == 0);
    assert(caps == RAWLAB_ANALOG_CAP_NONE);
    mock.ready = true;
    assert(sony2fuji_analog_available(&caps) == 1);
    assert(caps == RAWLAB_ANALOG_CAP_CPU);

    // Host catalog / trim_memory C API round-trip.
    char* cat = nullptr;
    assert(sony2fuji_analog_copy_catalog_json(&cat) == RAWLAB_ANALOG_OK && cat != nullptr);
    assert(std::string(cat).find("Black Pro-Mist") != std::string::npos);
    sony2fuji_analog_free_string(cat);

    sony2fuji_analog_trim_memory();
    assert(mock.trimCount == 1);

    // Preview scale parity: CPU pass with preview image (4x4) + full canvas analysisWidth (6000x4000)
    // must forward full_width=6000, full_height=4000 to match Metal diagSrcW/diagSrcH.
    sony2fuji::CpuStagePass previewScalePass = pass;
    previewScalePass.analysisWidth = 6000;
    previewScalePass.analysisHeight = 4000;
    mock.callOrder.clear();
    sony2fuji::ImageData imgPrev = img;
    assert(sony2fuji::runCpuStageChain(imgPrev, params, previewScalePass) == sony2fuji::RenderStatus::Ok);
    assert(mock.callOrder.size() == 2u);
    assert(mock.callOrder[0] == "diffusion" && mock.callOrder[1] == "film");
    assert(mock.lastDiffW == 4 && mock.lastDiffH == 4);
    assert(mock.lastDiffFullW == 6000 && mock.lastDiffFullH == 4000);
    assert(mock.lastFilmFullW == 6000 && mock.lastFilmFullH == 4000);
    assert(mock.lastDiffPurpose == RAWLAB_ANALOG_PURPOSE_PREVIEW);
    assert(mock.lastFilmPurpose == RAWLAB_ANALOG_PURPOSE_PREVIEW);
    assert(std::abs(mock.lastFocal - 85.0f) < 1e-4f);
    assert(std::abs(imgPrev.pixels[0].r - 0.375f) < 1e-5f);
    assert(std::abs(imgPrev.pixels[0].g - 0.264f) < 1e-5f);
    assert(std::abs(imgPrev.pixels[0].b - 0.180f) < 1e-5f);

    sony2fuji_unregister_analog_extension();
}

void testGpuAdmissionWithAnalog() {
    sony2fuji::GpuAdmissionFacts facts{};
    facts.gpuBackendCompiled = true;
    facts.features.analog = true;

    // Without backend GPU capability: Auto falls back to CPU, Force strictly rejects.
    facts.analogGpuSupported = false;
    facts.gpuMode = sony2fuji::GpuMode::Auto;
    auto autoAdm = sony2fuji::admitGpuBeforeLook(facts);
    autoAdm = sony2fuji::admitGpuAfterLook(facts, autoAdm, {});
    assert(!autoAdm.unsupported && autoAdm.cpuOnlyStages && !autoAdm.gpuPipeline);
    assert(autoAdm.fallbackReason == sony2fuji::GpuFallbackReason::UnsupportedCapability);

    facts.gpuMode = sony2fuji::GpuMode::Force;
    const auto forceAdm = sony2fuji::admitGpuBeforeLook(facts);
    assert(forceAdm.unsupported);
    assert(forceAdm.unsupportedReason == sony2fuji::UnsupportedReason::ForceGpu);

    // With backend GPU capability (e.g., Metal CAP_METAL): both Auto and Force admit GPU pipeline!
    facts.analogGpuSupported = true;
    facts.gpuMode = sony2fuji::GpuMode::Force;
    auto gpuAdm = sony2fuji::admitGpuBeforeLook(facts);
    gpuAdm = sony2fuji::admitGpuAfterLook(facts, gpuAdm, {});
    assert(!gpuAdm.unsupported && !gpuAdm.cpuOnlyStages && gpuAdm.gpuPipeline);
    assert(gpuAdm.fallbackReason == sony2fuji::GpuFallbackReason::None);
}

void testRecipeValidationAndSerializationErrors() {
    // Missing required "enabled" must be rejected.
    sony2fuji::EditRecipe parsed;
    std::string error;
    const std::string missingEnabled = R"json({
      "schema_version": 21,
      "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
      "input": { "path": "in.dng", "type": "raw" },
      "edits": {
        "exposure": { "mode": "scene", "ev": 0.0, "brightness": 1.0 },
        "white_balance": { "mode": "camera" },
        "look": { "path": null, "strength": 1.0 },
        "optical_diffusion": { "family": "Black Pro-Mist", "preset": "Quarter" }
      },
      "output": { "path": "out.jpg", "format": "jpeg", "jpeg_quality": 95 }
    })json";
    assert(!sony2fuji::parseEditRecipe(missingEnabled, parsed, error));

    // Malformed / empty analogJson in serializeEditRecipe must throw std::invalid_argument, never parse_error.
    sony2fuji::EditRecipe bad{};
    bad.schemaVersion = 21u;
    bad.processingVersion = SONY2FUJI_PROCESSING_BASIC_V3;
    bad.inputPath = "in.dng";
    bad.outputPath = "out.jpg";
    bad.analog.diffusionPresent = true;
    bad.analog.diffusionEnabled = false;
    bad.analog.diffusionJson.clear();
    bool threwInvalid = false;
    try { (void)sony2fuji::serializeEditRecipe(bad); }
    catch (const std::invalid_argument&) { threwInvalid = true; }
    assert(threwInvalid);

    bad.analog.diffusionJson = "{not-valid-json";
    threwInvalid = false;
    try { (void)sony2fuji::serializeEditRecipe(bad); }
    catch (const std::invalid_argument&) { threwInvalid = true; }
    assert(threwInvalid);
}

void testPipelineCopyConfigSupportsFastGpuAndRasterFocal() {
    MockState mock{};
    rawlab_analog_v1 cpuProvider{};
    cpuProvider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    cpuProvider.struct_size = sizeof(cpuProvider);
    cpuProvider.capabilities = RAWLAB_ANALOG_CAP_CPU;
    cpuProvider.context = &mock;
    cpuProvider.run_diffusion_cpu = mockDiffusionCpu;
    cpuProvider.run_film_cpu = mockFilmCpu;
    cpuProvider.query_roi_halo_px = zeroRoiHalo;
    assert(sony2fuji_register_analog_extension(&cpuProvider) == RAWLAB_ANALOG_OK);

    // 1. Raster renderWithOptions commits edit state (including analog_), must NOT leak stale RAW focal length,
    //    and migrateProcessing() (which clones worker via copyConfigurationFrom) must preserve analog_!
    sony2fuji::Pipeline src;
    src.setGpuConfig(sony2fuji::GpuMode::Off);
    const std::string analogState = R"json({
      "schema_version": 21,
      "processing": { "family": "rawlab", "version": 1, "quality": "standard" },
      "input": { "type": "raster" },
      "edits": {
        "exposure": { "mode": "sensor", "ev": 0.0, "brightness": 1.0 },
        "white_balance": { "mode": "none" },
        "optical_diffusion": { "enabled": true, "family": "Black Pro-Mist", "preset": "Quarter", "intensity": 0.8 }
      }
    })json";

    std::vector<uint8_t> rgb(8u * 8u * 3u, 128u);
    sony2fuji::Pipeline::RenderExecutionOptions execOpts{};
    execOpts.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    execOpts.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    execOpts.inputPixels = rgb.data();
    execOpts.inputWidth = 8;
    execOpts.inputHeight = 8;
    execOpts.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    execOpts.intent = sony2fuji::RenderIntent::Preview;
    execOpts.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    execOpts.outputFormat = sony2fuji::RenderOutputFormat::RGB8;

    sony2fuji::OwnedPixelBuffer outBuf{};
    mock.callOrder.clear();
    assert(src.renderWithOptions(execOpts, analogState.c_str(), &outBuf) == sony2fuji::RenderStatus::Ok);
    assert(mock.callOrder.size() == 1u && mock.callOrder[0] == "diffusion");
    assert(mock.lastFocal == 0.0f);

    // Display lens metadata focal length should flow cleanly into raster diffusion.
    sony2fuji::LensMetadata meta{};
    meta.focalLength = 35.0f;
    meta.cropFactor = 1.5f;
    src.setDisplayLensMetadata(meta, 1);
    mock.callOrder.clear();
    assert(src.renderWithOptions(execOpts, analogState.c_str(), &outBuf) == sony2fuji::RenderStatus::Ok);
    assert(std::abs(mock.lastFocal - 52.5f) < 1e-3f);

    // Processing migration clones `worker.copyConfigurationFrom(*this)` with hasCommittedEditState_ == true.
    // If copyConfigurationFrom drops analog_, the worker never runs diffusion!
    sony2fuji::RenderParams migParams{};
    migParams.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    migParams.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    migParams.inputPixels = rgb.data();
    migParams.inputWidth = 8;
    migParams.inputHeight = 8;
    migParams.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    migParams.intent = sony2fuji::RenderIntent::Preview;
    migParams.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    migParams.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
    sony2fuji::ProcessingMigrationResult migResult{};
    mock.callOrder.clear();
    const auto migStatus = src.migrateProcessing(migParams, migResult);
    assert(migStatus == sony2fuji::RenderStatus::Ok);
    assert(!mock.callOrder.empty() && mock.callOrder[0] == "diffusion");

    // 2. supportsFastFullResGpu checks analog validity, GPU capability, and Metal buffer budget.
    sony2fuji::Pipeline gpuPipe;
    gpuPipe.setGpuConfig(sony2fuji::GpuMode::Auto);
    sony2fuji::Pipeline::FastFullResGpuQuery q{};
    q.inputType = sony2fuji::RenderInputType::Raw;
    q.inputWidth = 640;
    q.inputHeight = 480;
    bool supported = true;

    const std::string badAnalogState = R"json({
      "schema_version": 21,
      "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
      "input": { "type": "raw" },
      "edits": {
        "exposure": { "mode": "scene", "ev": 0.0, "brightness": 1.0 },
        "white_balance": { "mode": "camera" },
        "optical_diffusion": { "family": "Black Pro-Mist" }
      }
    })json";
    assert(gpuPipe.supportsFastFullResGpu(q, badAnalogState.c_str(), supported) == sony2fuji::RenderStatus::InvalidArgument);

    const std::string validRawAnalog = R"json({
      "schema_version": 21,
      "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
      "input": { "type": "raw" },
      "edits": {
        "exposure": { "mode": "scene", "ev": 0.0, "brightness": 1.0 },
        "white_balance": { "mode": "camera" },
        "look": { "path": "/nonexistent/cpu-only.cube", "strength": 1.0 },
        "film_emulsion": { "enabled": true, "stock": "Portra 160", "format": "35mm" }
      }
    })json";
    // CPU-only provider (no CAP_METAL): supportsFastFullResGpu must return false.
    supported = true;
    assert(gpuPipe.supportsFastFullResGpu(q, validRawAnalog.c_str(), supported) == sony2fuji::RenderStatus::Ok);
    assert(!supported);

#if defined(SONY2FUJI_ENABLE_METAL)
    // Metal-capable provider: within budget returns true (and film_emulsion suppresses look check!),
    // while exceeding Metal analog buffer budget returns false.
    rawlab_analog_v1 metalProvider = cpuProvider;
    metalProvider.capabilities = RAWLAB_ANALOG_CAP_CPU | RAWLAB_ANALOG_CAP_METAL;
    metalProvider.run_diffusion_metal = mockDiffusionMetal;
    metalProvider.run_film_metal = mockFilmMetal;
    metalProvider.release_gpu_device = noopReleaseGpuDevice;
    assert(sony2fuji_register_analog_extension(&metalProvider) == RAWLAB_ANALOG_OK);

    const auto caps = sony2fuji::queryMetalPhotoCapabilities(640, 480);
    if (caps.compiled && caps.ready && caps.dimensionsSupported) {
        supported = false;
        assert(gpuPipe.supportsFastFullResGpu(q, validRawAnalog.c_str(), supported) == sony2fuji::RenderStatus::Ok);
        assert(supported);

        // Oversized dimensions exceeding analogMaxBufferBytes must report false.
        sony2fuji::Pipeline::FastFullResGpuQuery huge = q;
        huge.inputWidth = 10000;
        huge.inputHeight = 10000; // 100MP * 12 bytes = 1.2 GB > 512 MiB cap
        supported = true;
        assert(gpuPipe.supportsFastFullResGpu(huge, validRawAnalog.c_str(), supported) == sony2fuji::RenderStatus::Ok);
        assert(!supported);

        // Metal LicenseRequired & Cancelled outcome propagation.
        sony2fuji::ImageData smallImg(16, 16);
        for (auto& px : smallImg.pixels) px = sony2fuji::RGB(0.2f, 0.2f, 0.2f);
        sony2fuji::RenderParams mp{};
        mp.intent = sony2fuji::RenderIntent::Final;
        mp.analog.diffusionPresent = true;
        mp.analog.diffusionEnabled = true;
        mp.analog.diffusionJson = R"({"enabled":true,"family":"Black Pro-Mist","preset":"Quarter"})";
        sony2fuji::ImageData metalOut;

        mock.forceMetalStatus = RAWLAB_ANALOG_LICENSE_REQUIRED;
        auto licOutcome = sony2fuji::renderPhotoMetalWithOutcome(
            smallImg, sony2fuji::ColorSpace::sRGB, mp, 16, 16, metalOut);
        assert(licOutcome.failure == sony2fuji::GpuFailureKind::LicenseRequired);

        mock.forceMetalStatus = RAWLAB_ANALOG_CANCELLED;
        auto cancelOutcome = sony2fuji::renderPhotoMetalWithOutcome(
            smallImg, sony2fuji::ColorSpace::sRGB, mp, 16, 16, metalOut);
        assert(cancelOutcome.failure == sony2fuji::GpuFailureKind::Cancelled);
    }
#endif
    sony2fuji_unregister_analog_extension();
}

void testGlesAndD3d11AnalogRegistryWrappers() {
    struct GpuMock {
        int glesDiffCalls = 0;
        int glesFilmCalls = 0;
        int d3dDiffCalls = 0;
        int d3dFilmCalls = 0;
        int metalDiffCalls = 0;
        int metalFilmCalls = 0;
        int lastFullW = 0;
        int lastFullH = 0;
        uint32_t lastPurpose = 0;
        int32_t forcedStatus = RAWLAB_ANALOG_OK;
        double lastRoi[4] = {0.0, 0.0, 0.0, 0.0};
        int32_t lastRoiActive = -1;
    } gm{};

    auto glesDiff = [](void* ctx, const rawlab_analog_gles_view_v1* v, const rawlab_analog_diffusion_exec_v1* e) -> int32_t {
        auto* m = static_cast<GpuMock*>(ctx);
        assert(v && v->struct_size == sizeof(rawlab_analog_gles_view_v1));
        assert(e && e->struct_size == sizeof(rawlab_analog_diffusion_exec_v1));
        assert(v->linear_in_tex == 11u && v->output_tex == 11u);
        m->glesDiffCalls++;
        m->lastFullW = v->full_width;
        m->lastFullH = v->full_height;
        m->lastPurpose = e->purpose;
        m->lastRoi[0] = v->roi_x0;
        m->lastRoi[1] = v->roi_y0;
        m->lastRoi[2] = v->roi_span_x;
        m->lastRoi[3] = v->roi_span_y;
        m->lastRoiActive = v->roi_active;
        return m->forcedStatus;
    };
    auto glesFilm = [](void* ctx, const rawlab_analog_gles_view_v1* v, const rawlab_analog_film_exec_v1* e) -> int32_t {
        auto* m = static_cast<GpuMock*>(ctx);
        assert(v && v->struct_size == sizeof(rawlab_analog_gles_view_v1));
        assert(e && e->struct_size == sizeof(rawlab_analog_film_exec_v1));
        assert(v->linear_in_tex == 11u && v->output_tex == 22u);
        m->glesFilmCalls++;
        m->lastFullW = v->full_width;
        m->lastFullH = v->full_height;
        m->lastPurpose = e->purpose;
        m->lastRoi[0] = v->roi_x0;
        m->lastRoi[1] = v->roi_y0;
        m->lastRoi[2] = v->roi_span_x;
        m->lastRoi[3] = v->roi_span_y;
        m->lastRoiActive = v->roi_active;
        return m->forcedStatus;
    };
    auto d3dDiff = [](void* ctx, const rawlab_analog_d3d11_view_v1* v, const rawlab_analog_diffusion_exec_v1* e) -> int32_t {
        auto* m = static_cast<GpuMock*>(ctx);
        assert(v && v->struct_size == sizeof(rawlab_analog_d3d11_view_v1));
        assert(e && e->struct_size == sizeof(rawlab_analog_diffusion_exec_v1));
        assert(v->d3d_device && v->d3d_context && v->linear_in_srv && v->linear_in_uav);
        m->d3dDiffCalls++;
        m->lastFullW = v->full_width;
        m->lastFullH = v->full_height;
        m->lastPurpose = e->purpose;
        m->lastRoi[0] = v->roi_x0;
        m->lastRoi[1] = v->roi_y0;
        m->lastRoi[2] = v->roi_span_x;
        m->lastRoi[3] = v->roi_span_y;
        m->lastRoiActive = v->roi_active;
        return m->forcedStatus;
    };
    auto d3dFilm = [](void* ctx, const rawlab_analog_d3d11_view_v1* v, const rawlab_analog_film_exec_v1* e) -> int32_t {
        auto* m = static_cast<GpuMock*>(ctx);
        assert(v && v->struct_size == sizeof(rawlab_analog_d3d11_view_v1));
        assert(e && e->struct_size == sizeof(rawlab_analog_film_exec_v1));
        assert(v->d3d_device && v->d3d_context && v->linear_in_srv && v->output_uav);
        m->d3dFilmCalls++;
        m->lastFullW = v->full_width;
        m->lastFullH = v->full_height;
        m->lastPurpose = e->purpose;
        m->lastRoi[0] = v->roi_x0;
        m->lastRoi[1] = v->roi_y0;
        m->lastRoi[2] = v->roi_span_x;
        m->lastRoi[3] = v->roi_span_y;
        m->lastRoiActive = v->roi_active;
        return m->forcedStatus;
    };

    auto metalDiff = [](void* ctx, const rawlab_analog_metal_view_v1* v, const rawlab_analog_diffusion_exec_v1* e) -> int32_t {
        auto* m = static_cast<GpuMock*>(ctx);
        assert(v && v->struct_size == sizeof(rawlab_analog_metal_view_v1));
        assert(e && e->struct_size == sizeof(rawlab_analog_diffusion_exec_v1));
        m->metalDiffCalls++;
        m->lastFullW = v->full_width;
        m->lastFullH = v->full_height;
        m->lastRoi[0] = v->roi_x0;
        m->lastRoi[1] = v->roi_y0;
        m->lastRoi[2] = v->roi_span_x;
        m->lastRoi[3] = v->roi_span_y;
        m->lastRoiActive = v->roi_active;
        return m->forcedStatus;
    };
    auto metalFilm = [](void* ctx, const rawlab_analog_metal_view_v1* v, const rawlab_analog_film_exec_v1* e) -> int32_t {
        auto* m = static_cast<GpuMock*>(ctx);
        assert(v && v->struct_size == sizeof(rawlab_analog_metal_view_v1));
        assert(e && e->struct_size == sizeof(rawlab_analog_film_exec_v1));
        m->metalFilmCalls++;
        m->lastRoi[0] = v->roi_x0;
        m->lastRoi[1] = v->roi_y0;
        m->lastRoi[2] = v->roi_span_x;
        m->lastRoi[3] = v->roi_span_y;
        m->lastRoiActive = v->roi_active;
        return m->forcedStatus;
    };

    rawlab_analog_v1 p{};
    p.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    p.struct_size = sizeof(rawlab_analog_v1);
    p.capabilities = RAWLAB_ANALOG_CAP_CPU | RAWLAB_ANALOG_CAP_METAL | RAWLAB_ANALOG_CAP_GLES | RAWLAB_ANALOG_CAP_D3D11;
    p.context = &gm;
    p.run_diffusion_cpu = mockDiffusionCpu;
    p.run_film_cpu = mockFilmCpu;
    p.run_diffusion_metal = metalDiff;
    p.run_film_metal = metalFilm;
    p.run_diffusion_gles = glesDiff;
    p.run_film_gles = glesFilm;
    p.run_diffusion_d3d11 = d3dDiff;
    p.run_film_d3d11 = d3dFilm;
    p.query_roi_halo_px = zeroRoiHalo;
    p.release_gpu_device = noopReleaseGpuDevice;
    assert(sony2fuji_register_analog_extension(&p) == RAWLAB_ANALOG_OK);
    assert(sony2fuji::analogSupportsGlesGpu());
    assert(sony2fuji::analogSupportsD3d11Gpu());

    // GPU 视图的 ROI 字段与 CPU 视图同义：全画幅像素坐标下的源矩形，未启用时 roi_active = 0。
    const sony2fuji::SubRectMap roi{6000, 4000, 1500.0, 1000.0, 600.0, 400.0};
    const sony2fuji::SubRectMap noRoi{};
    auto sawRoi = [&gm](const sony2fuji::SubRectMap& r) {
        return gm.lastRoiActive == 1 && gm.lastRoi[0] == r.sourceX0 && gm.lastRoi[1] == r.sourceY0 &&
            gm.lastRoi[2] == r.sourceSpanX && gm.lastRoi[3] == r.sourceSpanY;
    };

    sony2fuji::AnalogOptions opt{};
    opt.diffusionPresent = true;
    opt.diffusionEnabled = true;
    opt.diffusionJson = R"({"enabled":true,"family":"Black Pro-Mist","preset":"Quarter"})";
    opt.filmPresent = true;
    opt.filmEnabled = true;
    opt.filmJson = R"({"enabled":true,"stock":"Portra 160"})";

    int dummy = 0;
    assert(sony2fuji::runAnalogDiffusionGles(0u, 16, 16, 6000, 4000, roi, opt, 50.0f, false, RAWLAB_ANALOG_PURPOSE_PREVIEW)
        == sony2fuji::RenderStatus::InvalidArgument);
    assert(sony2fuji::runAnalogDiffusionGles(11u, 16, 16, 6000, 4000, roi, opt, 50.0f, false, RAWLAB_ANALOG_PURPOSE_PREVIEW)
        == sony2fuji::RenderStatus::Ok);
    assert(gm.glesDiffCalls == 1 && gm.lastFullW == 6000 && gm.lastFullH == 4000);
    assert(sawRoi(roi));
    assert(sony2fuji::runAnalogFilmGles(11u, 22u, 16, 16, 6000, 4000, noRoi, opt, false, RAWLAB_ANALOG_PURPOSE_EXPORT, 42u)
        == sony2fuji::RenderStatus::Ok);
    assert(gm.glesFilmCalls == 1 && gm.lastPurpose == RAWLAB_ANALOG_PURPOSE_EXPORT);
    assert(gm.lastRoiActive == 0);
    assert(sony2fuji::runAnalogFilmGles(11u, 22u, 16, 16, 6000, 4000, roi, opt, false, RAWLAB_ANALOG_PURPOSE_EXPORT, 42u)
        == sony2fuji::RenderStatus::Ok);
    assert(sawRoi(roi));

    assert(sony2fuji::runAnalogDiffusionD3d11(&dummy, &dummy, &dummy, &dummy, 16, 16, 6000, 4000, roi, opt, 50.0f, false, RAWLAB_ANALOG_PURPOSE_PREVIEW)
        == sony2fuji::RenderStatus::Ok);
    assert(gm.d3dDiffCalls == 1 && gm.lastFullW == 6000 && gm.lastFullH == 4000);
    assert(sawRoi(roi));

    gm.lastRoiActive = -1;
    gm.forcedStatus = RAWLAB_ANALOG_LICENSE_REQUIRED;
    assert(sony2fuji::runAnalogFilmD3d11(&dummy, &dummy, &dummy, &dummy, 16, 16, 6000, 4000, roi, opt, false, RAWLAB_ANALOG_PURPOSE_EXPORT, 0u)
        == sony2fuji::RenderStatus::LicenseRequired);
    assert(gm.d3dFilmCalls == 1);
    assert(sawRoi(roi));

    // Metal 包装只转发不透明指针，可在任何平台上验证视图字段。
    gm.forcedStatus = RAWLAB_ANALOG_OK;
    gm.lastRoiActive = -1;
    assert(sony2fuji::runAnalogDiffusionMetal(&dummy, &dummy, &dummy, 16, 16, 6000, 4000, roi, opt, 50.0f, false, RAWLAB_ANALOG_PURPOSE_PREVIEW)
        == sony2fuji::RenderStatus::Ok);
    assert(gm.metalDiffCalls == 1 && gm.lastFullW == 6000 && gm.lastFullH == 4000);
    assert(sawRoi(roi));
    gm.lastRoiActive = -1;
    assert(sony2fuji::runAnalogFilmMetal(&dummy, &dummy, &dummy, &dummy, 16, 16, 6000, 4000, roi, opt, false, RAWLAB_ANALOG_PURPOSE_PREVIEW, 0u)
        == sony2fuji::RenderStatus::Ok);
    assert(gm.metalFilmCalls == 1);
    assert(sawRoi(roi));

    sony2fuji_unregister_analog_extension();
}

void require(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "analog_hook_tests FAIL: %s\n", what.c_str());
        std::abort();
    }
}

std::vector<uint8_t> makeRasterRgb(int w, int h) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            px[i + 0] = static_cast<uint8_t>(20 + x * 200 / std::max(1, w - 1));
            px[i + 1] = static_cast<uint8_t>(30 + y * 180 / std::max(1, h - 1));
            px[i + 2] = static_cast<uint8_t>(200 - x * 150 / std::max(1, w - 1));
        }
    }
    return px;
}

sony2fuji::Pipeline::RenderExecutionOptions rasterRenderOptions(
    const std::vector<uint8_t>& rgb, int w, int h, sony2fuji::RenderIntent intent) {
    sony2fuji::Pipeline::RenderExecutionOptions o{};
    o.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    o.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    o.inputPixels = rgb.data();
    o.inputWidth = static_cast<uint32_t>(w);
    o.inputHeight = static_cast<uint32_t>(h);
    o.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    o.intent = intent;
    o.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    o.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
    o.sizeMode = sony2fuji::RenderSizeMode::Native;
    return o;
}

bool sameBytes(const sony2fuji::OwnedPixelBuffer& a, const sony2fuji::OwnedPixelBuffer& b) {
    return a.data != nullptr && b.data != nullptr && a.sizeBytes == b.sizeBytes &&
        a.width == b.width && a.height == b.height &&
        std::memcmp(a.data, b.data, a.sizeBytes) == 0;
}

std::string analogSessionState(bool diffusion, bool film, const std::string& lookPath,
                               const std::string& extraEdits = {}, const char* diffusionPreset = "Quarter") {
    const std::string look = lookPath.empty() ? std::string("null") : ("\"" + lookPath + "\"");
    return std::string(R"json({
      "schema_version": 22,
      "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
      "edits": {
        "look": { "path": )json") + look + R"json(, "strength": 1.0 },
        "optical_diffusion": { "enabled": )json" + (diffusion ? "true" : "false") +
        R"json(, "family": "Black Pro-Mist", "preset": ")json" + diffusionPreset + R"json(", "intensity": 0.8 },
        "film_emulsion": { "enabled": )json" + (film ? "true" : "false") +
        R"json(, "stock": "Portra 160", "format": "35mm", "strength": 0.9 })json" + extraEdits + R"json(
      }
    })json";
}

std::string writeTempLookCube() {
    const auto path = std::filesystem::temp_directory_path() /
        ("rawlab-analog-skip-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".cube");
    std::ofstream out(path);
    out << "TITLE \"AnalogSkipLook\"\n"
           "#Gamma: sRGB to sRGB\n"
           "#Gamut: ITU-R BT.709 to ITU-R BT.709\n"
           "LUT_3D_SIZE 2\n"
           "0.10 0.00 0.00\n"
           "0.90 0.10 0.00\n"
           "0.00 0.80 0.10\n"
           "0.80 0.90 0.20\n"
           "0.10 0.00 0.70\n"
           "0.90 0.10 0.80\n"
           "0.20 0.80 0.90\n"
           "1.00 1.00 0.90\n";
    // 路径要嵌入 JSON 字符串；Windows 的反斜杠会让 JSON 非法，用正斜杠形式。
    return path.generic_string();
}

// R1: an open-source build (no engine registered) skips enabled optical_diffusion / film_emulsion on
// every render path and renders exactly as if both were disabled, while the committed session state
// keeps the fields untouched. A registered engine with a missing entry still fails as before.
void testOpenSourceBuildSkipsEnabledAnalog() {
    using namespace sony2fuji;
    sony2fuji_unregister_analog_extension();
    require(sony2fuji_analog_available(nullptr) == 0, "no Analog engine is registered");

    const int w = 24;
    const int h = 16;
    const auto rgb = makeRasterRgb(w, h);
    const std::string lookPath = writeTempLookCube();
    const std::string enabled = analogSessionState(true, true, lookPath);
    const std::string disabled = analogSessionState(false, false, lookPath);
    const std::string withoutLook = analogSessionState(false, false, "");

    struct Case { const char* name; RenderIntent intent; bool roi; };
    const Case cases[] = {
        {"preview", RenderIntent::Preview, false},
        {"export", RenderIntent::Final, false},
        {"viewport ROI preview", RenderIntent::Preview, true},
    };
    for (const auto& c : cases) {
        auto opts = rasterRenderOptions(rgb, w, h, c.intent);
        if (c.roi) {
            opts.viewportRoi.enabled = true;
            opts.viewportRoi.normX0 = 0.25;
            opts.viewportRoi.normY0 = 0.0;
            opts.viewportRoi.normX1 = 0.75;
            opts.viewportRoi.normY1 = 1.0;
        }
        Pipeline offPipe;
        Pipeline onPipe;
        Pipeline plainPipe;
        offPipe.setGpuConfig(GpuMode::Off);
        onPipe.setGpuConfig(GpuMode::Off);
        plainPipe.setGpuConfig(GpuMode::Off);
        OwnedPixelBuffer off;
        OwnedPixelBuffer on;
        OwnedPixelBuffer plain;
        const RenderStatus offStatus = offPipe.renderWithOptions(opts, disabled.c_str(), &off);
        require(offStatus == RenderStatus::Ok,
            std::string(c.name) + ": disabled Analog renders, status " + std::to_string(int(offStatus)));
        const RenderStatus plainStatus = plainPipe.renderWithOptions(opts, withoutLook.c_str(), &plain);
        require(plainStatus == RenderStatus::Ok,
            std::string(c.name) + ": look-free reference renders, status " + std::to_string(int(plainStatus)));
        require(!sameBytes(off, plain), std::string(c.name) + ": test look changes the image");
        const RenderStatus onStatus = onPipe.renderWithOptions(opts, enabled.c_str(), &on);
        require(onStatus == RenderStatus::Ok,
            std::string(c.name) + ": enabled Analog without an engine renders instead of failing, status " +
            std::to_string(int(onStatus)));
        require(sameBytes(off, on),
            std::string(c.name) + ": skipped hooks match disabled output pixel for pixel (look not suppressed)");
    }

    // GPU admission must not degrade or reject the session because of the skipped hooks.
    for (GpuMode mode : {GpuMode::Auto, GpuMode::Force}) {
        const auto opts = rasterRenderOptions(rgb, w, h, RenderIntent::Preview);
        Pipeline offPipe;
        Pipeline onPipe;
        offPipe.setGpuConfig(mode);
        onPipe.setGpuConfig(mode);
        OwnedPixelBuffer off;
        OwnedPixelBuffer on;
        const RenderStatus offStatus = offPipe.renderWithOptions(opts, disabled.c_str(), &off);
        const RenderStatus onStatus = onPipe.renderWithOptions(opts, enabled.c_str(), &on);
        const std::string label = mode == GpuMode::Auto ? "GPU Auto" : "GPU Force";
        require(onStatus == offStatus, label + ": skipped hooks do not change render status");
        require(onPipe.lastBackend() == offPipe.lastBackend() &&
                onPipe.gpuFallbackReason() == offPipe.gpuFallbackReason() &&
                onPipe.unsupportedReason() == offPipe.unsupportedReason(),
            label + ": skipped hooks do not change GPU admission");
        if (offStatus == RenderStatus::Ok) {
            require(sameBytes(off, on), label + ": skipped hooks match disabled output");
        }
    }

    {
        const std::string rawWith = R"json({
          "schema_version": 21,
          "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
          "input": { "type": "raw" },
          "edits": {
            "exposure": { "mode": "scene", "ev": 0.0, "brightness": 1.0 },
            "white_balance": { "mode": "camera" },
            "optical_diffusion": { "enabled": true, "family": "Black Pro-Mist", "preset": "Quarter" },
            "film_emulsion": { "enabled": true, "stock": "Portra 160", "format": "35mm" }
          }
        })json";
        const std::string rawWithout = R"json({
          "schema_version": 21,
          "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
          "input": { "type": "raw" },
          "edits": {
            "exposure": { "mode": "scene", "ev": 0.0, "brightness": 1.0 },
            "white_balance": { "mode": "camera" }
          }
        })json";
        Pipeline queryPipe;
        queryPipe.setGpuConfig(GpuMode::Auto);
        Pipeline::FastFullResGpuQuery q{};
        q.inputType = RenderInputType::Raw;
        q.inputWidth = 640;
        q.inputHeight = 480;
        bool withAnalog = false;
        bool withoutAnalog = true;
        require(queryPipe.supportsFastFullResGpu(q, rawWith.c_str(), withAnalog) == RenderStatus::Ok &&
                queryPipe.supportsFastFullResGpu(q, rawWithout.c_str(), withoutAnalog) == RenderStatus::Ok,
            "fast GPU query accepts both states");
        require(withAnalog == withoutAnalog, "fast GPU query ignores skipped Analog hooks");
    }

    // The committed session state keeps both hooks enabled: once an engine registers, a committed-state
    // render runs them without the client re-sending anything.
    {
        const auto opts = rasterRenderOptions(rgb, w, h, RenderIntent::Preview);
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        OwnedPixelBuffer out;
        require(pipe.renderWithOptions(opts, enabled.c_str(), &out) == RenderStatus::Ok,
            "commit enabled Analog state without an engine");
        MockState mock{};
        rawlab_analog_v1 provider{};
        provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        provider.struct_size = sizeof(provider);
        provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
        provider.context = &mock;
        provider.run_diffusion_cpu = mockDiffusionCpu;
        provider.run_film_cpu = mockFilmCpu;
        provider.query_roi_halo_px = zeroRoiHalo;
        require(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK, "register CPU mock");
        require(pipe.renderWithOptions(opts, nullptr, &out) == RenderStatus::Ok, "committed-state render");
        require(mock.callOrder.size() == 2u && mock.callOrder[0] == "diffusion" && mock.callOrder[1] == "film",
            "committed state still carries both enabled hooks");
        sony2fuji_unregister_analog_extension();
    }

    // A registered engine that lacks the CPU entry keeps failing instead of being skipped.
    {
        rawlab_analog_v1 bare{};
        bare.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        bare.struct_size = sizeof(bare);
        bare.capabilities = RAWLAB_ANALOG_CAP_NONE;
        require(sony2fuji_register_analog_extension(&bare) == RAWLAB_ANALOG_OK, "register entry-less engine");
        const auto opts = rasterRenderOptions(rgb, w, h, RenderIntent::Preview);
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        OwnedPixelBuffer out;
        require(pipe.renderWithOptions(opts, enabled.c_str(), &out) == RenderStatus::Unsupported,
            "registered engine without entry still reports Unsupported");
        sony2fuji_unregister_analog_extension();
    }

    std::error_code ec;
    std::filesystem::remove(lookPath, ec);
}

// Revert-to-red readiness contract: a registered provider whose query_ready() returns 0 must
// report unavailable and render enabled Analog stages identically to disabled (pixel-for-pixel,
// without invoking callbacks or suppressing look), then execute once query_ready() returns 1.
void testRegisteredNotReadyRendersAsDisabled() {
    using namespace sony2fuji;
    sony2fuji_unregister_analog_extension();

    MockState mock{};
    mock.ready = false;
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(provider);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
    provider.context = &mock;
    provider.query_ready = mockQueryReady;
    provider.run_diffusion_cpu = mockDiffusionCpu;
    provider.run_film_cpu = mockFilmCpu;
    provider.query_roi_halo_px = mockQueryRoiHalo;
#if defined(SONY2FUJI_ENABLE_METAL)
    provider.capabilities |= RAWLAB_ANALOG_CAP_METAL;
    provider.run_diffusion_metal = mockDiffusionMetal;
    provider.run_film_metal = mockFilmMetal;
    provider.release_gpu_device = noopReleaseGpuDevice;
#endif
    require(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK,
        "register provider with query_ready() == 0");

    uint32_t caps = 999u;
    require(sony2fuji_analog_available(&caps) == 0 && caps == RAWLAB_ANALOG_CAP_NONE,
        "registered provider with query_ready() == 0 reports unavailable");
    require(analogProviderCapabilities() == RAWLAB_ANALOG_CAP_NONE &&
            !analogSupportsMetalGpu() && !analogSupportsGlesGpu() && !analogSupportsD3d11Gpu(),
        "registered provider with query_ready() == 0 reports no capabilities");

    const int w = 24;
    const int h = 16;
    const auto rgb = makeRasterRgb(w, h);
    const std::string lookPath = writeTempLookCube();
    const std::string enabled = analogSessionState(true, true, lookPath);
    const std::string disabled = analogSessionState(false, false, lookPath);

    struct Case { const char* name; RenderIntent intent; bool roi; };
    const Case cases[] = {
        {"preview", RenderIntent::Preview, false},
        {"export", RenderIntent::Final, false},
        {"viewport ROI preview", RenderIntent::Preview, true},
    };
    for (const auto& c : cases) {
        auto opts = rasterRenderOptions(rgb, w, h, c.intent);
        if (c.roi) {
            opts.viewportRoi.enabled = true;
            opts.viewportRoi.normX0 = 0.25;
            opts.viewportRoi.normY0 = 0.0;
            opts.viewportRoi.normX1 = 0.75;
            opts.viewportRoi.normY1 = 1.0;
        }
        Pipeline offPipe;
        Pipeline onPipe;
        offPipe.setGpuConfig(GpuMode::Off);
        onPipe.setGpuConfig(GpuMode::Off);
        OwnedPixelBuffer off;
        OwnedPixelBuffer on;
        require(offPipe.renderWithOptions(opts, disabled.c_str(), &off) == RenderStatus::Ok,
            std::string(c.name) + ": disabled baseline renders");
        require(onPipe.renderWithOptions(opts, enabled.c_str(), &on) == RenderStatus::Ok,
            std::string(c.name) + ": registered but not-ready Analog renders");
        require(sameBytes(off, on),
            std::string(c.name) + ": registered but not-ready renders identically to disabled");
    }

    for (GpuMode mode : {GpuMode::Auto, GpuMode::Force}) {
        const auto opts = rasterRenderOptions(rgb, w, h, RenderIntent::Preview);
        Pipeline offPipe;
        Pipeline onPipe;
        offPipe.setGpuConfig(mode);
        onPipe.setGpuConfig(mode);
        OwnedPixelBuffer off;
        OwnedPixelBuffer on;
        const RenderStatus offStatus = offPipe.renderWithOptions(opts, disabled.c_str(), &off);
        const RenderStatus onStatus = onPipe.renderWithOptions(opts, enabled.c_str(), &on);
        require(onStatus == offStatus, "not-ready provider does not alter GPU render status");
        require(onPipe.lastBackend() == offPipe.lastBackend() &&
                onPipe.gpuFallbackReason() == offPipe.gpuFallbackReason() &&
                onPipe.unsupportedReason() == offPipe.unsupportedReason(),
            "not-ready provider does not alter GPU admission");
        if (offStatus == RenderStatus::Ok) {
            require(sameBytes(off, on), "not-ready provider matches disabled output on GPU path");
        }
    }

    require(mock.callOrder.empty() && mock.metalCallCount == 0 && mock.haloQueryCount == 0,
        "not-ready provider callbacks must not be invoked during render");

    {
        Pipeline queryPipe;
        queryPipe.setGpuConfig(GpuMode::Auto);
        Pipeline::FastFullResGpuQuery q{};
        q.inputType = RenderInputType::Raw;
        q.inputWidth = 640;
        q.inputHeight = 480;
        bool withAnalog = false;
        bool withoutAnalog = true;
        require(queryPipe.supportsFastFullResGpu(q, enabled.c_str(), withAnalog) == RenderStatus::Ok &&
                queryPipe.supportsFastFullResGpu(q, disabled.c_str(), withoutAnalog) == RenderStatus::Ok,
            "fast GPU query succeeds while not-ready");
        require(withAnalog == withoutAnalog, "not-ready provider does not affect fast GPU query");
    }

    // Committed state while not ready starts executing once query_ready() becomes 1.
    Pipeline committedPipe;
    committedPipe.setGpuConfig(GpuMode::Off);
    const auto prevOpts = rasterRenderOptions(rgb, w, h, RenderIntent::Preview);
    OwnedPixelBuffer offBuf;
    OwnedPixelBuffer committedBuf;
    require(committedPipe.renderWithOptions(prevOpts, disabled.c_str(), &offBuf) == RenderStatus::Ok,
        "render disabled baseline for ready transition");
    require(committedPipe.renderWithOptions(prevOpts, enabled.c_str(), &committedBuf) == RenderStatus::Ok,
        "commit enabled state while not ready");
    require(sameBytes(offBuf, committedBuf), "not-ready committed render still matches disabled");
    require(mock.callOrder.empty(), "still zero callbacks before ready");

    mock.ready = true;
    require(sony2fuji_analog_available(&caps) == 1 && (caps & RAWLAB_ANALOG_CAP_CPU) != 0u,
        "provider reports available once query_ready() returns 1");
    OwnedPixelBuffer readyBuf;
    require(committedPipe.renderWithOptions(prevOpts, nullptr, &readyBuf) == RenderStatus::Ok,
        "committed-state render after query_ready() flips to 1");
    require(mock.callOrder.size() == 2u && mock.callOrder[0] == "diffusion" && mock.callOrder[1] == "film",
        "enabled hooks execute once ready");
    require(!sameBytes(offBuf, readyBuf), "ready render reflects Analog hooks");

    sony2fuji_unregister_analog_extension();
    std::error_code ec;
    std::filesystem::remove(lookPath, ec);
}

struct HookProbe {
    int diffusionCalls = 0;
    int filmCalls = 0;
};

int32_t darkenDiffusionCpu(void* ctx, const rawlab_analog_linear_view_v1* image,
                           const rawlab_analog_diffusion_exec_v1*) {
    ++static_cast<HookProbe*>(ctx)->diffusionCalls;
    const size_t n = static_cast<size_t>(image->width) * static_cast<size_t>(image->height) * 3u;
    for (size_t i = 0; i < n; ++i) image->rgb[i] *= 0.02f;
    return RAWLAB_ANALOG_OK;
}

int32_t whiteFilmCpu(void* ctx, const rawlab_analog_linear_view_v1* in,
                     const rawlab_analog_linear_view_v1* out, const rawlab_analog_film_exec_v1*) {
    ++static_cast<HookProbe*>(ctx)->filmCalls;
    const size_t n = static_cast<size_t>(in->width) * static_cast<size_t>(in->height) * 3u;
    for (size_t i = 0; i < n; ++i) out->rgb[i] = 1.0f;
    return RAWLAB_ANALOG_OK;
}

// Scheme A order: Hook 1 (optical diffusion) runs before LocalMasks (Stage 4), Hook 2 (film emulsion)
// after it. The mask overlay must evaluate ranges on the same post-Hook-1, pre-Hook-2 image.
void testMaskOverlayRunsHook1BeforeStage4() {
    using namespace sony2fuji;
    sony2fuji_unregister_analog_extension();

    const int w = 32;
    const int h = 24;
    const std::vector<uint8_t> gray(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u, 200u);
    const std::string masks = R"json(,
        "local_masks": { "layers": [{
          "id": "lum", "enabled": true, "amount": 100.0,
          "components": [{ "id": "lr", "kind": "luminance_range",
            "luminance_range": { "low": 0.25, "high": 0.95, "low_feather": 0.02, "high_feather": 0.05 } }],
          "adjustments": { "exposure_ev": 1.0 }
        }] })json";
    const std::string none = analogSessionState(false, false, "", masks);
    const std::string diffusionOn = analogSessionState(true, false, "", masks);
    const std::string filmOn = analogSessionState(false, true, "", masks);

    auto overlayAlpha = [&](const std::string& state, bool roi, RenderStatus& status) {
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        auto opts = rasterRenderOptions(gray, w, h, RenderIntent::Preview);
        OwnedPixelBuffer committed;
        status = pipe.renderWithOptions(opts, state.c_str(), &committed);
        std::vector<uint8_t> alpha;
        if (status != RenderStatus::Ok) return alpha;
        if (roi) {
            opts.viewportRoi.enabled = true;
            opts.viewportRoi.normX0 = 0.0;
            opts.viewportRoi.normY0 = 0.0;
            opts.viewportRoi.normX1 = 0.5;
            opts.viewportRoi.normY1 = 1.0;
        }
        Pipeline::MaskOverlayOptions mo{};
        mo.layerIndex = 0;
        mo.opacity = 1.0f;
        OwnedPixelBuffer overlay;
        status = pipe.renderMaskOverlayWithOptions(opts, mo, nullptr, overlay);
        if (status != RenderStatus::Ok || overlay.data == nullptr) return alpha;
        const auto* bytes = static_cast<const uint8_t*>(overlay.data);
        const size_t stride = overlay.strideBytes > 0 ? overlay.strideBytes : size_t(overlay.width) * 4u;
        for (uint32_t y = 0; y < overlay.height; ++y) {
            for (uint32_t x = 0; x < overlay.width; ++x) {
                alpha.push_back(bytes[size_t(y) * stride + size_t(x) * 4u + 3u]);
            }
        }
        return alpha;
    };
    auto minOf = [](const std::vector<uint8_t>& v) { return v.empty() ? 0 : int(*std::min_element(v.begin(), v.end())); };
    auto maxOf = [](const std::vector<uint8_t>& v) { return v.empty() ? 255 : int(*std::max_element(v.begin(), v.end())); };

    RenderStatus status = RenderStatus::Ok;
    const auto skippedNone = overlayAlpha(none, false, status);
    require(status == RenderStatus::Ok && minOf(skippedNone) > 200, "bright gray falls inside the luminance range");
    const auto skippedOn = overlayAlpha(diffusionOn, false, status);
    require(status == RenderStatus::Ok && skippedOn == skippedNone,
        "without an engine the overlay skips Hook 1 like the render does");

    HookProbe probe{};
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(provider);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
    provider.context = &probe;
    provider.run_diffusion_cpu = darkenDiffusionCpu;
    provider.run_film_cpu = whiteFilmCpu;
    provider.query_roi_halo_px = zeroRoiHalo;
    require(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK, "register overlay probe engine");

    for (bool roi : {false, true}) {
        const std::string label = roi ? "ROI overlay" : "full overlay";
        const auto plain = overlayAlpha(none, roi, status);
        require(status == RenderStatus::Ok && !plain.empty() && minOf(plain) > 200, label + ": baseline inside range");

        const auto darkened = overlayAlpha(diffusionOn, roi, status);
        require(status == RenderStatus::Ok && !darkened.empty(), label + ": diffusion overlay renders");
        require(maxOf(darkened) < 10, label + ": Hook 1 darkening is applied before the luminance range");

        probe.filmCalls = 0;
        const auto film = overlayAlpha(filmOn, roi, status);
        require(status == RenderStatus::Ok && film == plain, label + ": Hook 2 film emulsion does not feed Stage 4");
        require(probe.filmCalls == 1, label + ": only the committing render runs Hook 2");
    }
    sony2fuji_unregister_analog_extension();
}

int32_t rotateDiffusionCpu(void* ctx, const rawlab_analog_linear_view_v1* image,
                           const rawlab_analog_diffusion_exec_v1* exec) {
    ++static_cast<HookProbe*>(ctx)->diffusionCalls;
    const bool backward = exec->params_json != nullptr && std::strstr(exec->params_json, "\"Half\"") != nullptr;
    const size_t n = static_cast<size_t>(image->width) * static_cast<size_t>(image->height);
    for (size_t i = 0; i < n; ++i) {
        float* p = image->rgb + i * 3u;
        const float r = p[0], g = p[1], b = p[2];
        if (backward) {
            p[0] = b; p[1] = r; p[2] = g;
        } else {
            p[0] = g; p[1] = b; p[2] = r;
        }
    }
    return RAWLAB_ANALOG_OK;
}

// The ROI local-mask anchor cache is computed after Hook 1, so toggling optical diffusion or changing
// its parameters must miss the cache instead of reusing anchors sampled from the old image.
void testRoiMaskAnchorCacheTracksDiffusion() {
    using namespace sony2fuji;
    sony2fuji_unregister_analog_extension();
    HookProbe probe{};
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(provider);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
    provider.context = &probe;
    provider.run_diffusion_cpu = rotateDiffusionCpu;
    provider.run_film_cpu = whiteFilmCpu;
    provider.query_roi_halo_px = zeroRoiHalo;
    require(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK, "register rotating engine");

    const int w = 48;
    const int h = 32;
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 3u;
            const bool left = x < w / 2;
            rgb[i + 0] = left ? 220u : 30u;
            rgb[i + 1] = 30u;
            rgb[i + 2] = left ? 30u : 220u;
        }
    }
    const std::string masks = R"json(,
        "local_masks": { "layers": [{
          "id": "auto", "enabled": true, "amount": 100.0,
          "components": [{ "id": "br", "kind": "brush",
            "brush": { "strokes": [{ "radius": 0.4, "feather": 0.0, "auto_mask": true,
                                     "points": [{ "x": 0.1, "y": 0.5 }] }] } }],
          "adjustments": { "exposure_ev": 1.5 }
        }] })json";
    const std::string off = analogSessionState(false, false, "", masks);
    const std::string quarter = analogSessionState(true, false, "", masks, "Quarter");
    const std::string half = analogSessionState(true, false, "", masks, "Half");

    auto opts = rasterRenderOptions(rgb, w, h, RenderIntent::Preview);
    opts.viewportRoi.enabled = true;
    opts.viewportRoi.normX0 = 0.0;
    opts.viewportRoi.normY0 = 0.0;
    opts.viewportRoi.normX1 = 0.5;
    opts.viewportRoi.normY1 = 1.0;

    auto coldRender = [&](const std::string& state, OwnedPixelBuffer& out) {
        Pipeline cold;
        cold.setGpuConfig(GpuMode::Off);
        return cold.renderWithOptions(opts, state.c_str(), &out);
    };

    Pipeline warm;
    warm.setGpuConfig(GpuMode::Off);
    OwnedPixelBuffer warmOff;
    require(warm.renderWithOptions(opts, off.c_str(), &warmOff) == RenderStatus::Ok, "warm ROI render without diffusion");

    OwnedPixelBuffer warmQuarter;
    OwnedPixelBuffer coldQuarter;
    require(warm.renderWithOptions(opts, quarter.c_str(), &warmQuarter) == RenderStatus::Ok &&
            coldRender(quarter, coldQuarter) == RenderStatus::Ok, "ROI renders with diffusion on");
    require(!sameBytes(warmOff, coldQuarter), "rotating diffusion changes the ROI output");
    require(sameBytes(warmQuarter, coldQuarter), "toggling diffusion on invalidates the ROI mask anchor cache");

    OwnedPixelBuffer warmHalf;
    OwnedPixelBuffer coldHalf;
    require(warm.renderWithOptions(opts, half.c_str(), &warmHalf) == RenderStatus::Ok &&
            coldRender(half, coldHalf) == RenderStatus::Ok, "ROI renders with changed diffusion parameters");
    require(sameBytes(warmHalf, coldHalf), "changing diffusion parameters invalidates the ROI mask anchor cache");

    OwnedPixelBuffer warmOffAgain;
    require(warm.renderWithOptions(opts, off.c_str(), &warmOffAgain) == RenderStatus::Ok &&
            sameBytes(warmOffAgain, warmOff), "toggling diffusion off invalidates the ROI mask anchor cache");
    sony2fuji_unregister_analog_extension();

    AnalogOptions a{};
    a.diffusionPresent = true;
    a.diffusionJson = R"({"enabled":false,"family":"Black Pro-Mist","preset":"Quarter"})";
    const uint64_t disabledKey = computeAnalogDiffusionCacheKey(a, 50.0f);
    AnalogOptions disabledOther = a;
    disabledOther.diffusionJson = R"({"enabled":false,"family":"Black Pro-Mist","preset":"Half"})";
    require(computeAnalogDiffusionCacheKey(disabledOther, 85.0f) == disabledKey,
        "inactive diffusion parameters do not churn the mask cache key");
    AnalogOptions on = a;
    on.diffusionEnabled = true;
    on.diffusionJson = R"({"enabled":true,"family":"Black Pro-Mist","preset":"Quarter"})";
    const uint64_t onKey = computeAnalogDiffusionCacheKey(on, 50.0f);
    require(onKey != disabledKey, "diffusion switch changes the mask cache key");
    AnalogOptions onHalf = on;
    onHalf.diffusionJson = R"({"enabled":true,"family":"Black Pro-Mist","preset":"Half"})";
    require(computeAnalogDiffusionCacheKey(onHalf, 50.0f) != onKey, "diffusion parameters change the mask cache key");
    require(computeAnalogDiffusionCacheKey(on, 85.0f) != onKey, "35mm-equivalent focal length changes the mask cache key");
    require(computeAnalogDiffusionCacheKey(on, -0.0f) == computeAnalogDiffusionCacheKey(on, 0.0f),
        "unknown focal length hashes the same regardless of sign");
}

// Finding 6: without a 35mm-equivalent tag the physical focal length is only usable when LibRaw names a
// sensor format of known size; otherwise the host reports 0 (ABI: <= 0 means unknown).
void testRawFocalLength35mmResolution() {
    using sony2fuji::resolveRawFocalLength35mm;
    auto data = std::make_unique<libraw_data_t>();
    auto nearly = [](float a, float b) { return std::abs(a - b) < 1e-3f; };

    data->lens.FocalLengthIn35mmFormat = 75;
    data->lens.makernotes.FocalLengthIn35mmFormat = 60.0f;
    data->other.focal_len = 50.0f;
    data->lens.makernotes.CameraFormat = LIBRAW_FORMAT_APSC;
    data->idata.maker_index = LIBRAW_CAMERAMAKER_Nikon;
    require(nearly(resolveRawFocalLength35mm(*data), 75.0f), "EXIF 35mm-equivalent tag wins");

    data->lens.FocalLengthIn35mmFormat = 0;
    require(nearly(resolveRawFocalLength35mm(*data), 60.0f), "makernote 35mm-equivalent tag is the next source");

    data->lens.makernotes.FocalLengthIn35mmFormat = 0.0f;
    require(nearly(resolveRawFocalLength35mm(*data), 75.0f), "APS-C physical focal length is scaled by 1.5");
    data->idata.maker_index = LIBRAW_CAMERAMAKER_Canon;
    require(nearly(resolveRawFocalLength35mm(*data), 80.0f), "Canon APS-C physical focal length is scaled by 1.6");

    data->idata.maker_index = LIBRAW_CAMERAMAKER_Olympus;
    data->lens.makernotes.CameraFormat = LIBRAW_FORMAT_FT;
    data->other.focal_len = 25.0f;
    require(nearly(resolveRawFocalLength35mm(*data), 50.0f), "Micro Four Thirds 25mm is a 50mm equivalent");

    data->lens.makernotes.CameraFormat = LIBRAW_FORMAT_FF;
    data->other.focal_len = 35.0f;
    require(nearly(resolveRawFocalLength35mm(*data), 35.0f), "full-frame physical focal length is already equivalent");

    data->lens.makernotes.CameraFormat = LIBRAW_FORMAT_MF;
    data->other.focal_len = 80.0f;
    require(resolveRawFocalLength35mm(*data) == 0.0f, "ambiguous medium format reports unknown focal length");

    data->lens.makernotes.CameraFormat = LIBRAW_FORMAT_Unknown;
    data->other.focal_len = 12.0f;
    require(resolveRawFocalLength35mm(*data) == 0.0f,
        "unknown sensor format does not pass the physical focal length as 35mm-equivalent");

    data->lens.makernotes.CameraFormat = LIBRAW_FORMAT_FF;
    data->other.focal_len = 0.0f;
    require(resolveRawFocalLength35mm(*data) == 0.0f, "missing physical focal length reports unknown");
    data->other.focal_len = std::nanf("");
    require(resolveRawFocalLength35mm(*data) == 0.0f, "non-finite physical focal length reports unknown");
}

// 以下三个用例各自单独一个进程（CMakeLists 里的 analog_roi_halo / analog_fill_roi / analog_release_device）。

nlohmann::json copyCatalogJson() {
    char* raw = nullptr;
    const int32_t status = sony2fuji_analog_copy_catalog_json(&raw);
    require(status == RAWLAB_ANALOG_OK && raw != nullptr, "engine catalog is readable");
    nlohmann::json json = nlohmann::json::parse(raw, nullptr, false);
    sony2fuji_analog_free_string(raw);
    require(json.is_object(), "engine catalog is a JSON object");
    return json;
}

struct Halo48State {
    bool hasLastView = false;
    rawlab_analog_linear_view_v1 lastView{};
    bool hasLastQuery = false;
    rawlab_analog_halo_query_v1 lastQuery{};
};

int32_t halo48DiffusionCpu(void* ctx, const rawlab_analog_linear_view_v1* image,
                           const rawlab_analog_diffusion_exec_v1*) {
    auto* st = static_cast<Halo48State*>(ctx);
    if (image) {
        st->lastView = *image;
        st->lastView.rgb = nullptr;
        st->hasLastView = true;
    }
    return RAWLAB_ANALOG_OK;
}

int32_t halo48FilmCpu(void*, const rawlab_analog_linear_view_v1*, const rawlab_analog_linear_view_v1*,
                      const rawlab_analog_film_exec_v1*) {
    return RAWLAB_ANALOG_OK;
}

int32_t halo48QueryRoiHaloPx(void* ctx, const rawlab_analog_halo_query_v1* query, int32_t* outHalo) {
    if (!query || !outHalo) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    auto* st = static_cast<Halo48State*>(ctx);
    st->lastQuery = *query;
    st->hasLastQuery = true;
    *outHalo = 48;
    return RAWLAB_ANALOG_OK;
}

int32_t halo48CatalogJson(void* ctx, char** outJson) {
    if (!outJson) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    const auto* st = static_cast<const Halo48State*>(ctx);
    nlohmann::json root = {{"fake", true}};
    if (st->hasLastView) {
        root["last_view"] = {
            {"width", st->lastView.width},
            {"height", st->lastView.height},
            {"full_width", st->lastView.full_width},
            {"full_height", st->lastView.full_height},
            {"roi_x0", st->lastView.roi_x0},
            {"roi_y0", st->lastView.roi_y0},
            {"roi_span_x", st->lastView.roi_span_x},
            {"roi_span_y", st->lastView.roi_span_y},
            {"roi_active", st->lastView.roi_active},
        };
    }
    if (st->hasLastQuery) {
        root["last_halo_query"] = {
            {"struct_size", st->lastQuery.struct_size},
            {"purpose", st->lastQuery.purpose},
            {"has_diffusion", st->lastQuery.diffusion_json != nullptr ? 1 : 0},
            {"has_film", st->lastQuery.film_json != nullptr ? 1 : 0},
            {"full_width", st->lastQuery.full_width},
            {"full_height", st->lastQuery.full_height},
        };
    }
    *outJson = copyCStr(root.dump());
    return *outJson ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_OUT_OF_MEMORY;
}

// 放大预览只渲染视口：只开 Hook 1、其余阶段全是默认值时，管线自身只留 2 像素预留边，
// 所以 Hook 1 收到的视图应当正好是视口四周各外扩引擎报告的 48 像素（贴边处按画幅裁掉）。
int runRoiHaloCase() {
    using namespace sony2fuji;
    Halo48State haloState{};
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(provider);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
    provider.context = &haloState;
    provider.query_catalog_json = halo48CatalogJson;
    provider.free_string = freeCStr;
    provider.run_diffusion_cpu = halo48DiffusionCpu;
    provider.run_film_cpu = halo48FilmCpu;
    provider.query_roi_halo_px = halo48QueryRoiHaloPx;
    require(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK,
            "HALO48 in-process fake provider registers");
    require(sony2fuji_analog_available(nullptr) == 1, "HALO48 fake provider is available");

    constexpr int kHalo = 48;
    const int w = 400;
    const int h = 300;
    const auto rgb = makeRasterRgb(w, h);
    const std::string diffusionOnly = analogSessionState(true, false, "");
    struct Viewport {
        const char* name;
        double x0, y0, x1, y1;
    };
    const Viewport viewports[] = {
        {"interior viewport", 0.25, 0.25, 0.75, 0.75},
        {"viewport on the top-left frame edge", 0.0, 0.0, 0.5, 0.4},
        {"viewport on the bottom-right frame edge", 0.6, 0.7, 1.0, 1.0},
    };
    auto closeTo = [](double a, double b) { return std::abs(a - b) < 1e-9; };
    for (const auto& vp : viewports) {
        const std::string label = vp.name;
        auto opts = rasterRenderOptions(rgb, w, h, RenderIntent::Preview);
        opts.viewportRoi.enabled = true;
        opts.viewportRoi.normX0 = vp.x0;
        opts.viewportRoi.normY0 = vp.y0;
        opts.viewportRoi.normX1 = vp.x1;
        opts.viewportRoi.normY1 = vp.y1;
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        OwnedPixelBuffer out;
        const RenderStatus status = pipe.renderWithOptions(opts, diffusionOnly.c_str(), &out);
        require(status == RenderStatus::Ok, label + ": ROI preview renders, status " + std::to_string(int(status)));
        const auto result = pipe.viewportRoiResult();
        require(result.active, label + ": render took the viewport ROI path");
        const int vx0 = static_cast<int>(result.nativeX0);
        const int vy0 = static_cast<int>(result.nativeY0);
        const int vx1 = static_cast<int>(result.nativeX1);
        const int vy1 = static_cast<int>(result.nativeY1);
        require(out.width == static_cast<uint32_t>(vx1 - vx0) && out.height == static_cast<uint32_t>(vy1 - vy0),
            label + ": output stays at the viewport size");

        const int ex0 = std::max(0, vx0 - kHalo);
        const int ey0 = std::max(0, vy0 - kHalo);
        const int ex1 = std::min(w, vx1 + kHalo);
        const int ey1 = std::min(h, vy1 + kHalo);
        const auto catalog = copyCatalogJson();
        require(catalog.contains("last_view") && catalog["last_view"].is_object(), label + ": Hook 1 ran");
        const auto& view = catalog["last_view"];
        require(view.value("width", -1) == ex1 - ex0 && view.value("height", -1) == ey1 - ey0,
            label + ": Hook 1 view is the viewport padded by the engine halo, clipped at the frame (got " +
            std::to_string(view.value("width", -1)) + "x" + std::to_string(view.value("height", -1)) +
            ", want " + std::to_string(ex1 - ex0) + "x" + std::to_string(ey1 - ey0) + ")");
        require(view.value("roi_active", 0) == 1, label + ": Hook 1 view marks the ROI active");
        require(view.value("full_width", 0) == w && view.value("full_height", 0) == h,
            label + ": Hook 1 view carries the full frame size");
        const double fullW = static_cast<double>(w);
        const double fullH = static_cast<double>(h);
        require(catalog.contains("last_halo_query") && catalog["last_halo_query"].is_object(),
            label + ": host asked the engine for the ROI halo");
        const auto& query = catalog["last_halo_query"];
        require(query.value("struct_size", 0u) == sizeof(rawlab_analog_halo_query_v1) &&
                query.value("purpose", 99u) == RAWLAB_ANALOG_PURPOSE_PREVIEW &&
                query.value("has_diffusion", 0) == 1 && query.value("has_film", 1) == 0,
            label + ": halo query names the preview purpose and only the enabled stage");
        require(query.value("full_width", 0) == w && query.value("full_height", 0) == h,
            label + ": halo query uses the full frame at the ROI's render scale");
        require(closeTo(view.value("roi_x0", -1.0) / fullW, ex0 / fullW) &&
                closeTo(view.value("roi_y0", -1.0) / fullH, ey0 / fullH) &&
                closeTo(view.value("roi_span_x", -1.0) / fullW, (ex1 - ex0) / fullW) &&
                closeTo(view.value("roi_span_y", -1.0) / fullH, (ey1 - ey0) / fullH),
            label + ": ROI fields give the padded viewport's normalized position in the full frame");
    }

    // 超过 6 MP 的块会先缩小再跑 Hook 1/2：引擎报告的 48 是缩小后块里的渲染像素，宿主要按缩小后的
    // 全画幅查询，并按 1/比例 换回画布像素多留，否则视口边缘只剩约 48×比例 个渲染像素。
    {
        const std::string label = "downsampled >6 MP viewport";
        const int bigW = 4000;
        const int bigH = 3000;
        const auto bigRgb = makeRasterRgb(bigW, bigH);
        auto opts = rasterRenderOptions(bigRgb, bigW, bigH, RenderIntent::Preview);
        opts.viewportRoi.enabled = true;
        opts.viewportRoi.normX0 = 0.1;
        opts.viewportRoi.normY0 = 0.1;
        opts.viewportRoi.normX1 = 0.9;
        opts.viewportRoi.normY1 = 0.9;
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        OwnedPixelBuffer out;
        const RenderStatus status = pipe.renderWithOptions(opts, diffusionOnly.c_str(), &out);
        require(status == RenderStatus::Ok, label + ": ROI preview renders, status " + std::to_string(int(status)));
        const auto result = pipe.viewportRoiResult();
        require(result.active, label + ": render took the viewport ROI path");
        const double vx0 = result.nativeX0;
        const double vy0 = result.nativeY0;
        const double vx1 = result.nativeX1;
        const double vy1 = result.nativeY1;
        require((vx1 - vx0) * (vy1 - vy0) > 6000000.0, label + ": viewport alone exceeds 6 MP");
        require(out.width < static_cast<uint32_t>(vx1 - vx0) && out.width <= opts.viewportRoi.maxOutputLongEdge,
            label + ": output is downsampled to the long-edge cap");

        const auto catalog = copyCatalogJson();
        require(catalog.contains("last_view") && catalog.contains("last_halo_query"), label + ": Hook 1 ran");
        const auto& view = catalog["last_view"];
        const auto& query = catalog["last_halo_query"];
        const double roiX0 = view.value("roi_x0", -1.0);
        const double roiY0 = view.value("roi_y0", -1.0);
        const double spanX = view.value("roi_span_x", -1.0);
        const double spanY = view.value("roi_span_y", -1.0);
        const double scaleX = view.value("width", 0) / spanX;
        const double scaleY = view.value("height", 0) / spanY;
        require(view.value("roi_active", 0) == 1 && scaleX < 0.999 && scaleY < 0.999,
            label + ": Hook 1 ran on the downsampled block");
        const double pads[4] = {vx0 - roiX0, vy0 - roiY0, roiX0 + spanX - vx1, roiY0 + spanY - vy1};
        const double scales[4] = {scaleX, scaleY, scaleX, scaleY};
        for (int i = 0; i < 4; ++i) {
            const std::string side = label + " side " + std::to_string(i);
            require(pads[i] * scales[i] >= kHalo - 0.5,
                side + ": margin in the downsampled block covers the engine's 48 render pixels (canvas pad " +
                std::to_string(pads[i]) + ", " + std::to_string(pads[i] * scales[i]) + " render px)");
            require(pads[i] <= std::ceil(kHalo / scales[i]) + 1.0, side + ": margin is not over-reserved");
        }
        require(std::abs(query.value("full_width", 0) - bigW * scaleX) <= 2.0 &&
                std::abs(query.value("full_height", 0) - bigH * scaleY) <= 2.0,
            label + ": halo query uses the full frame at the downsampled render scale (got " +
            std::to_string(query.value("full_width", 0)) + "x" + std::to_string(query.value("full_height", 0)) + ")");
    }
    sony2fuji_unregister_analog_extension();
    return 0;
}

template <class View>
constexpr bool roiFieldsAtEnd() {
    return offsetof(View, reserved_roi) + sizeof(int32_t) == sizeof(View);
}

// CPU 视图和三个 GPU 视图共用 fillAnalogRoi：同一个 SubRectMap 在四种视图里得到同样的五个 ROI 字段。
int runFillRoiCase() {
    using namespace sony2fuji;
    static_assert(roiFieldsAtEnd<rawlab_analog_metal_view_v1>(), "Metal view ROI fields are appended at the end");
    static_assert(roiFieldsAtEnd<rawlab_analog_gles_view_v1>(), "GLES view ROI fields are appended at the end");
    static_assert(roiFieldsAtEnd<rawlab_analog_d3d11_view_v1>(), "D3D11 view ROI fields are appended at the end");

    auto check = [](const SubRectMap& roi, const std::string& label) {
        rawlab_analog_linear_view_v1 cpu{};
        rawlab_analog_metal_view_v1 metal{};
        rawlab_analog_gles_view_v1 gles{};
        rawlab_analog_d3d11_view_v1 d3d{};
        cpu.roi_active = metal.roi_active = gles.roi_active = d3d.roi_active = 7;
        fillAnalogRoi(cpu, roi);
        fillAnalogRoi(metal, roi);
        fillAnalogRoi(gles, roi);
        fillAnalogRoi(d3d, roi);
        const int32_t active = roi.active() ? 1 : 0;
        auto same = [&](const auto& v) {
            return v.roi_x0 == roi.sourceX0 && v.roi_y0 == roi.sourceY0 &&
                v.roi_span_x == roi.sourceSpanX && v.roi_span_y == roi.sourceSpanY && v.roi_active == active;
        };
        require(same(cpu), label + ": CPU view ROI fields");
        require(same(metal), label + ": Metal view ROI fields");
        require(same(gles), label + ": GLES view ROI fields");
        require(same(d3d), label + ": D3D11 view ROI fields");
    };
    check(SubRectMap{6000, 4000, 1234.5, 987.25, 800.0, 533.0}, "active ROI");
    check(SubRectMap{}, "whole frame");
    return 0;
}

struct ReleaseProbe {
    int releaseCalls = 0;
    uint32_t backend = 0;
    void* device = nullptr;
    int trimCalls = 0;
};

void probeReleaseGpuDevice(void* ctx, uint32_t backend, void* device) {
    auto* probe = static_cast<ReleaseProbe*>(ctx);
    ++probe->releaseCalls;
    probe->backend = backend;
    probe->device = device;
}

void probeTrimMemory(void* ctx) {
    ++static_cast<ReleaseProbe*>(ctx)->trimCalls;
}

// 会话销毁只释放它自己的设备：按原样转发给引擎，不触发进程级的 trim_memory。
int runReleaseDeviceCase() {
    using namespace sony2fuji;
    int deviceA = 0;
    int deviceB = 0;

    sony2fuji_unregister_analog_extension();
    analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_D3D11, &deviceA);

    ReleaseProbe probe;
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(provider);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU | RAWLAB_ANALOG_CAP_GLES | RAWLAB_ANALOG_CAP_D3D11;
    provider.context = &probe;
    provider.trim_memory = probeTrimMemory;
    provider.run_diffusion_cpu = mockDiffusionCpu;
    provider.run_film_cpu = mockFilmCpu;
    provider.run_diffusion_gles = dummyGlesDiffusion;
    provider.run_film_gles = dummyGlesFilm;
    provider.run_diffusion_d3d11 = dummyD3dDiffusion;
    provider.run_film_d3d11 = dummyD3dFilm;
    provider.query_roi_halo_px = zeroRoiHalo;
    provider.release_gpu_device = probeReleaseGpuDevice;
    require(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK, "register release probe");

    analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_D3D11, &deviceA);
    require(probe.releaseCalls == 1 && probe.backend == RAWLAB_ANALOG_GPU_D3D11 && probe.device == &deviceA,
        "D3D11 device is forwarded unchanged");
    require(probe.trimCalls == 0, "per-device release does not trim the whole engine");

    analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_GLES, &deviceB);
    require(probe.releaseCalls == 2 && probe.backend == RAWLAB_ANALOG_GPU_GLES && probe.device == &deviceB,
        "GLES context is forwarded unchanged");
    require(probe.trimCalls == 0, "per-device release still does not trim");

    sony2fuji_analog_trim_memory();
    require(probe.trimCalls == 1 && probe.releaseCalls == 2, "global trim stays a separate whole-engine call");

    // 只有 CPU 能力的引擎没有释放回调，什么也不转发。
    ReleaseProbe cpuProbe;
    rawlab_analog_v1 cpuOnly{};
    cpuOnly.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    cpuOnly.struct_size = sizeof(cpuOnly);
    cpuOnly.capabilities = RAWLAB_ANALOG_CAP_CPU;
    cpuOnly.context = &cpuProbe;
    cpuOnly.trim_memory = probeTrimMemory;
    cpuOnly.run_diffusion_cpu = mockDiffusionCpu;
    cpuOnly.run_film_cpu = mockFilmCpu;
    cpuOnly.query_roi_halo_px = zeroRoiHalo;
    require(sony2fuji_register_analog_extension(&cpuOnly) == RAWLAB_ANALOG_OK, "register CPU-only engine");
    analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_D3D11, &deviceA);
    require(cpuProbe.trimCalls == 0 && probe.releaseCalls == 2, "CPU-only engine is left alone");

    sony2fuji_unregister_analog_extension();
    analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_D3D11, &deviceA);
    require(probe.releaseCalls == 2, "no engine: release does nothing");
    return 0;
}

} // namespace

// 栅格输入的裁切系数未知时，不能把物理焦距当作 35mm 等效焦距（ABI：<= 0 表示未知）。
void testRasterDisplayFocal35mm() {
    auto nearly = [](float a, float b) { return std::abs(a - b) < 1e-3f; };
    sony2fuji::PipelineEditState state;
    require(state.displayFocal35mm() == 0.0f, "no lens metadata reports unknown focal length");

    state.hasDisplayLensMetadata = true;
    state.displayLensMetadata.focalLength = 6.86f;
    state.displayLensMetadata.cropFactor = 0.0f;
    require(state.displayFocal35mm() == 0.0f, "unknown crop factor does not pass physical focal length as 35mm-equivalent");

    state.displayLensMetadata.focalLength = 23.0f;
    state.displayLensMetadata.cropFactor = 1.5f;
    require(nearly(state.displayFocal35mm(), 34.5f), "known crop factor scales the physical focal length");
}

int main(int argc, char** argv) {
    std::string caseName;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--case") == 0) {
            caseName = argv[i + 1];
        } else {
            std::fprintf(stderr, "analog_hook_tests: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    if (!caseName.empty()) {
        int rc = 2;
        if (caseName == "roi-halo") {
            rc = runRoiHaloCase();
        } else if (caseName == "fill-roi") {
            rc = runFillRoiCase();
        } else if (caseName == "release-device") {
            rc = runReleaseDeviceCase();
        } else {
            std::fprintf(stderr, "analog_hook_tests: unknown case %s\n", caseName.c_str());
            return 2;
        }
        if (rc == 0) std::printf("analog_hook_tests %s: PASS\n", caseName.c_str());
        return rc;
    }

    testRasterDisplayFocal35mm();
    testRawFocalLength35mmResolution();
    testHooksOrderAndHostApi();
    testRecipeRoundTrip();
    testRecipeValidationAndSerializationErrors();
    testGpuAdmissionWithAnalog();
    testPipelineCopyConfigSupportsFastGpuAndRasterFocal();
    testGlesAndD3d11AnalogRegistryWrappers();
    testOpenSourceBuildSkipsEnabledAnalog();
    testRegisteredNotReadyRendersAsDisabled();
    testMaskOverlayRunsHook1BeforeStage4();
    testRoiMaskAnchorCacheTracksDiffusion();
    std::printf("analog_hook_tests: PASS\n");
    return 0;
}
