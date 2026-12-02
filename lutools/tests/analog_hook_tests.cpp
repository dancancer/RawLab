#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "core/gpu_admission.h"
#include "core/pipeline.h"
#include "core/photo_pipeline_stages.h"
#include "gpu/photo_gpu.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
    bool requireLicenseOnExport = false;
    bool licensed = false;
    int32_t forceMetalStatus = RAWLAB_ANALOG_OK;
    int metalCallCount = 0;
    int trimCount = 0;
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

int32_t mockLicenseStatus(void* ctx, char** outJson) {
    auto* st = static_cast<MockState*>(ctx);
    *outJson = copyCStr(st->licensed ? R"({"licensed":true})" : R"({"licensed":false})");
    return RAWLAB_ANALOG_OK;
}

int32_t mockActivateLicense(void* ctx, const char* token, char** outStatus) {
    auto* st = static_cast<MockState*>(ctx);
    if (std::string(token) != "VALID-TEST-TOKEN") return RAWLAB_ANALOG_INVALID_ARGUMENT;
    st->licensed = true;
    if (outStatus) *outStatus = copyCStr(R"({"licensed":true})");
    return RAWLAB_ANALOG_OK;
}

int32_t mockClearLicense(void* ctx) {
    static_cast<MockState*>(ctx)->licensed = false;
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
    if (st->requireLicenseOnExport && !st->licensed && exec->purpose == RAWLAB_ANALOG_PURPOSE_EXPORT) {
        return RAWLAB_ANALOG_LICENSE_REQUIRED;
    }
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
    if (st->requireLicenseOnExport && !st->licensed && exec->purpose == RAWLAB_ANALOG_PURPOSE_EXPORT) {
        return RAWLAB_ANALOG_LICENSE_REQUIRED;
    }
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

void testHooksOrderLicenseAndHostApi() {
    // Unregister BEFORE any sony2fuji_analog_available() call: static init must NOT overwrite it.
    sony2fuji_unregister_analog_extension();

    uint32_t caps = 999u;
    assert(sony2fuji_analog_available(&caps) == 0);
    assert(caps == RAWLAB_ANALOG_CAP_NONE);

    // Registration rejects missing GLES / D3D11 callbacks when those caps are declared.
    {
        rawlab_analog_v1 badGles{};
        badGles.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        badGles.struct_size = sizeof(badGles);
        badGles.capabilities = RAWLAB_ANALOG_CAP_GLES;
        assert(sony2fuji_register_analog_extension(&badGles) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badGles.run_diffusion_gles = dummyGlesDiffusion;
        assert(sony2fuji_register_analog_extension(&badGles) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badGles.run_film_gles = dummyGlesFilm;
        assert(sony2fuji_register_analog_extension(&badGles) == RAWLAB_ANALOG_OK);

        rawlab_analog_v1 badD3d{};
        badD3d.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        badD3d.struct_size = sizeof(badD3d);
        badD3d.capabilities = RAWLAB_ANALOG_CAP_D3D11;
        assert(sony2fuji_register_analog_extension(&badD3d) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badD3d.run_diffusion_d3d11 = dummyD3dDiffusion;
        assert(sony2fuji_register_analog_extension(&badD3d) == RAWLAB_ANALOG_INVALID_ARGUMENT);
        badD3d.run_film_d3d11 = dummyD3dFilm;
        assert(sony2fuji_register_analog_extension(&badD3d) == RAWLAB_ANALOG_OK);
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

    // Without provider: must fail with Unsupported rather than silently succeeding.
    assert(sony2fuji::runCpuStageChain(img, params, pass) == sony2fuji::RenderStatus::Unsupported);

    // Disabled Analog bypasses cleanly without any provider.
    sony2fuji::RenderParams disabled = params;
    disabled.analog.diffusionEnabled = false;
    disabled.analog.filmEnabled = false;
    sony2fuji::ImageData imgNeutral = img;
    assert(sony2fuji::runCpuStageChain(imgNeutral, disabled, pass) == sony2fuji::RenderStatus::Ok);

    // Register mock provider.
    MockState mock{};
    mock.requireLicenseOnExport = true;
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(rawlab_analog_v1);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
    provider.context = &mock;
    provider.query_catalog_json = mockCatalogJson;
    provider.free_string = freeCStr;
    provider.trim_memory = mockTrimMemory;
    provider.get_license_status_json = mockLicenseStatus;
    provider.activate_license_token = mockActivateLicense;
    provider.clear_license_token = mockClearLicense;
    provider.run_diffusion_cpu = mockDiffusionCpu;
    provider.run_film_cpu = mockFilmCpu;
    assert(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK);

    assert(sony2fuji_analog_available(&caps) == 1);
    assert(caps == RAWLAB_ANALOG_CAP_CPU);

    // Host catalog / license / trim_memory C API round-trip.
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

    // Final/Export intent returns LicenseRequired when unlicensed!
    sony2fuji::RenderParams exportParams = params;
    exportParams.intent = sony2fuji::RenderIntent::Final;
    sony2fuji::ImageData imgExp = img;
    assert(sony2fuji::runCpuStageChain(imgExp, exportParams, pass) == sony2fuji::RenderStatus::LicenseRequired);
    assert(mock.lastDiffPurpose == RAWLAB_ANALOG_PURPOSE_EXPORT);

    // Invalid token rejected; valid token activates and unblocks Export!
    assert(sony2fuji_analog_activate_license("BAD-TOKEN", nullptr) == RAWLAB_ANALOG_INVALID_ARGUMENT);
    char* licStatus = nullptr;
    assert(sony2fuji_analog_activate_license("VALID-TEST-TOKEN", &licStatus) == RAWLAB_ANALOG_OK && licStatus != nullptr);
    assert(std::string(licStatus).find("true") != std::string::npos);
    sony2fuji_analog_free_string(licStatus);

    imgExp = img;
    assert(sony2fuji::runCpuStageChain(imgExp, exportParams, pass) == sony2fuji::RenderStatus::Ok);
    assert(sony2fuji_analog_clear_license() == RAWLAB_ANALOG_OK);
    assert(sony2fuji::runCpuStageChain(imgExp, exportParams, pass) == sony2fuji::RenderStatus::LicenseRequired);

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
        int lastFullW = 0;
        int lastFullH = 0;
        uint32_t lastPurpose = 0;
        int32_t forcedStatus = RAWLAB_ANALOG_OK;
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
        return m->forcedStatus;
    };

    rawlab_analog_v1 p{};
    p.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    p.struct_size = sizeof(rawlab_analog_v1);
    p.capabilities = RAWLAB_ANALOG_CAP_CPU | RAWLAB_ANALOG_CAP_GLES | RAWLAB_ANALOG_CAP_D3D11;
    p.context = &gm;
    p.run_diffusion_cpu = mockDiffusionCpu;
    p.run_film_cpu = mockFilmCpu;
    p.run_diffusion_gles = glesDiff;
    p.run_film_gles = glesFilm;
    p.run_diffusion_d3d11 = d3dDiff;
    p.run_film_d3d11 = d3dFilm;
    assert(sony2fuji_register_analog_extension(&p) == RAWLAB_ANALOG_OK);
    assert(sony2fuji::analogSupportsGlesGpu());
    assert(sony2fuji::analogSupportsD3d11Gpu());

    sony2fuji::AnalogOptions opt{};
    opt.diffusionPresent = true;
    opt.diffusionEnabled = true;
    opt.diffusionJson = R"({"enabled":true,"family":"Black Pro-Mist","preset":"Quarter"})";
    opt.filmPresent = true;
    opt.filmEnabled = true;
    opt.filmJson = R"({"enabled":true,"stock":"Portra 160"})";

    int dummy = 0;
    assert(sony2fuji::runAnalogDiffusionGles(0u, 16, 16, 6000, 4000, opt, 50.0f, false, RAWLAB_ANALOG_PURPOSE_PREVIEW)
        == sony2fuji::RenderStatus::InvalidArgument);
    assert(sony2fuji::runAnalogDiffusionGles(11u, 16, 16, 6000, 4000, opt, 50.0f, false, RAWLAB_ANALOG_PURPOSE_PREVIEW)
        == sony2fuji::RenderStatus::Ok);
    assert(gm.glesDiffCalls == 1 && gm.lastFullW == 6000 && gm.lastFullH == 4000);
    assert(sony2fuji::runAnalogFilmGles(11u, 22u, 16, 16, 6000, 4000, opt, false, RAWLAB_ANALOG_PURPOSE_EXPORT, 42u)
        == sony2fuji::RenderStatus::Ok);
    assert(gm.glesFilmCalls == 1 && gm.lastPurpose == RAWLAB_ANALOG_PURPOSE_EXPORT);

    assert(sony2fuji::runAnalogDiffusionD3d11(&dummy, &dummy, &dummy, &dummy, 16, 16, 6000, 4000, opt, 50.0f, false, RAWLAB_ANALOG_PURPOSE_PREVIEW)
        == sony2fuji::RenderStatus::Ok);
    assert(gm.d3dDiffCalls == 1 && gm.lastFullW == 6000 && gm.lastFullH == 4000);

    gm.forcedStatus = RAWLAB_ANALOG_LICENSE_REQUIRED;
    assert(sony2fuji::runAnalogFilmD3d11(&dummy, &dummy, &dummy, &dummy, 16, 16, 6000, 4000, opt, false, RAWLAB_ANALOG_PURPOSE_EXPORT, 0u)
        == sony2fuji::RenderStatus::LicenseRequired);
    assert(gm.d3dFilmCalls == 1);

    sony2fuji_unregister_analog_extension();
}

} // namespace

int main() {
    testHooksOrderLicenseAndHostApi();
    testRecipeRoundTrip();
    testRecipeValidationAndSerializationErrors();
    testGpuAdmissionWithAnalog();
    testPipelineCopyConfigSupportsFastGpuAndRasterFocal();
    testGlesAndD3d11AnalogRegistryWrappers();
    std::printf("analog_hook_tests: PASS\n");
    return 0;
}
