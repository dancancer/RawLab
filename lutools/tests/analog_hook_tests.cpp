#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "core/gpu_admission.h"
#include "core/pipeline.h"
#include "core/photo_pipeline_stages.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct MockState {
    std::vector<std::string> callOrder;
    std::string lastDiffJson;
    std::string lastFilmJson;
    float lastFocal = -1.0f;
    uint32_t lastDiffPurpose = 999u;
    uint32_t lastFilmPurpose = 999u;
    bool requireLicenseOnExport = false;
    bool licensed = false;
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
    auto* st = static_cast<MockState*>(ctx);
    st->callOrder.push_back("diffusion");
    st->lastDiffJson = exec->params_json ? exec->params_json : "";
    st->lastFocal = exec->exif_focal_35mm;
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
    auto* st = static_cast<MockState*>(ctx);
    st->callOrder.push_back("film");
    st->lastFilmJson = exec->params_json ? exec->params_json : "";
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
    // Trigger any compile-time static init before unregistering so the test is deterministic
    // in both standalone open-source builds and RawLab-Analog-linked builds.
    (void)sony2fuji_analog_available(nullptr);
    sony2fuji_unregister_analog_extension();

    uint32_t caps = 999u;
    assert(sony2fuji_analog_available(&caps) == 0);
    assert(caps == RAWLAB_ANALOG_CAP_NONE);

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

    // Preview intent succeeds even when unlicensed (Freemium preview), and runs Diffusion -> Film in order.
    sony2fuji::ImageData imgPrev = img;
    assert(sony2fuji::runCpuStageChain(imgPrev, params, pass) == sony2fuji::RenderStatus::Ok);
    assert(mock.callOrder.size() == 2u);
    assert(mock.callOrder[0] == "diffusion" && mock.callOrder[1] == "film");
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

} // namespace

int main() {
    testRecipeRoundTrip();
    testHooksOrderLicenseAndHostApi();
    testGpuAdmissionWithAnalog();
    std::printf("analog_hook_tests: PASS\n");
    return 0;
}
