#define SONY2FUJI_GLES_VM_IMPLEMENT
#include "gles_spirv_vm.h"
#include "gles_test_hooks.h"

#include "domain/recipe/analog_internal.h"
#include "base/gpu_software_filter.h"
#include "base/processing_cancellation.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/gles/gles_photo.h"
#include "backends/gpu/gles/gles_recovery.h"
#include "sony2fuji/lut_parser.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

using namespace sony2fuji;

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

RenderParams makeParams() {
    RenderParams p{};
    p.inputType = RenderInputType::Buffer;
    p.brightness = 1.f;
    p.contrast = 1.f;
    p.saturation = 1.f;
    return p;
}

bool renderPhotoSize(GlesPhotoRenderer& renderer, int w, int h, ImageData& output,
                     const std::shared_ptr<LUT3D>& lut = {}) {
    ImageData input(w, h);
    for (auto& p : input.pixels) p = RGB(.2f, .3f, .4f);
    auto params = makeParams();
    params.lut = lut;
    params.lutStrength = lut ? 1.0f : 0.0f;
    return renderer.render(input, ColorSpace::sRGB, params,
                           static_cast<uint32_t>(w), static_cast<uint32_t>(h), 0, output);
}

bool renderPhoto(GlesPhotoRenderer& renderer, ImageData& output) {
    return renderPhotoSize(renderer, 17, 19, output);
}

std::shared_ptr<LUT3D> makeSimpleLut(float scale = .9f) {
    std::ostringstream ss;
    ss << "#Gamma:FLog2\n#Gamut:FGamut\nLUT_3D_SIZE 2\n";
    for (int b = 0; b < 2; ++b)
        for (int g = 0; g < 2; ++g)
            for (int r = 0; r < 2; ++r)
                ss << (r * scale) << ' ' << (g * scale) << ' ' << (b * scale) << '\n';
    auto lut = std::make_shared<LUT3D>();
    require(lut->loadFromData(ss.str()) == ErrorCode::Success, "failed to load test LUT");
    return lut;
}

void photoInitBackoff() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    gles_test::now = {};

    GlesPhotoRenderer renderer;
    ImageData output(1, 1);
    output.pixels[0] = RGB(7, 8, 9);

    rawlabtest::glesVmConfig().failCreateContextRemaining = 2;
    require(!renderPhoto(renderer, output), "injected initialization failure must return false");
    require(rawlabtest::glesVmStats().createContextCalls == 1, "first attempt should try eglCreateContext once");
    require(!renderPhoto(renderer, output), "cooldown must skip immediate rebuild");
    require(rawlabtest::glesVmStats().createContextCalls == 1, "immediate retry rebuilt failed GLES renderer");
    require(output.width == 1 && output.pixels[0].r == 7, "failed render must not overwrite output");

    gles_test::now += std::chrono::milliseconds(100);
    require(!renderPhoto(renderer, output), "second initialization failure must return false");
    require(rawlabtest::glesVmStats().createContextCalls == 2, "100ms elapsed should allow second attempt");

    gles_test::now += std::chrono::milliseconds(100);
    require(!renderPhoto(renderer, output), "second cooldown must double to 200ms");
    require(rawlabtest::glesVmStats().createContextCalls == 2, "exponential cooldown was not retained");

    gles_test::now += std::chrono::milliseconds(100);
    require(renderPhoto(renderer, output), "GLES renderer did not recover after 200ms cooldown");
    require(rawlabtest::glesVmStats().createContextCalls == 3, "recovery did not rebuild exactly once");
    require(output.width == 17 && output.height == 19, "recovered render did not produce output");
}

void photoTransientGlErrorPreservesContext() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    gles_test::now = {};

    GlesPhotoRenderer renderer;
    ImageData output;
    require(renderPhoto(renderer, output), "initial healthy GLES render must succeed");
    const size_t createdBefore = rawlabtest::glesVmStats().createContextCalls;
    const size_t destroyedBefore = rawlabtest::glesVmStats().destroyContextCalls;

    rawlabtest::glesVmConfig().injectNextGlError = GL_OUT_OF_MEMORY;
    require(!renderPhoto(renderer, output), "injected GL_OUT_OF_MEMORY must fail the render");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroyedBefore,
        "transient GL_OUT_OF_MEMORY destroyed a healthy GLES context");
    require(renderPhoto(renderer, output),
        "next render after transient GL_OUT_OF_MEMORY should succeed without cooldown or rebuild");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore,
        "transient GL_OUT_OF_MEMORY triggered unnecessary context rebuild");

    try {
        ProcessingCancellationScope scope({[](void*) -> int32_t { return 1; }, nullptr});
        renderPhoto(renderer, output);
        require(false, "cancellation was swallowed");
    } catch (const ProcessingCancelled&) {}
    require(rawlabtest::glesVmStats().destroyContextCalls == destroyedBefore,
        "cancellation destroyed a healthy GLES context");
    require(renderPhoto(renderer, output), "cancellation incorrectly entered cooldown");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore,
        "cancellation triggered unnecessary context rebuild");
}

void photoContextLostTriggersBackoff() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    gles_test::now = {};

    GlesPhotoRenderer renderer;
    ImageData output;
    require(renderPhoto(renderer, output), "initial healthy GLES render must succeed");
    const size_t createdBefore = rawlabtest::glesVmStats().createContextCalls;
    const size_t destroyedBefore = rawlabtest::glesVmStats().destroyContextCalls;

    rawlabtest::glesVmConfig().injectNextMakeCurrentError = EGL_CONTEXT_LOST;
    require(!renderPhoto(renderer, output), "EGL_CONTEXT_LOST must fail the render");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroyedBefore + 1,
        "EGL_CONTEXT_LOST must destroy the lost GLES context");
    require(!renderPhoto(renderer, output), "lost GLES context must enter cooldown");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore,
        "lost GLES context rebuilt immediately without cooldown");

    gles_test::now += std::chrono::milliseconds(100);
    require(renderPhoto(renderer, output), "lost GLES context did not recover after cooldown");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore + 1,
        "lost GLES context did not rebuild exactly once after cooldown");
}

void filterTransientErrorAndContextLoss() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    gles_test::now = {};

    ImageData input(17, 19);
    for (auto& p : input.pixels) p = RGB(.25f, .35f, .45f);
    require(gpuDetailFilter(input, .2f, 0.f), "initial healthy GLES filter must succeed");
    const size_t createdBefore = rawlabtest::glesVmStats().createContextCalls;
    const size_t destroyedBefore = rawlabtest::glesVmStats().destroyContextCalls;

    rawlabtest::glesVmConfig().injectNextGlError = GL_OUT_OF_MEMORY;
    require(!gpuDetailFilter(input, .2f, 0.f), "injected GL_OUT_OF_MEMORY must fail filter");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroyedBefore,
        "transient GL_OUT_OF_MEMORY destroyed healthy GLES filter context");
    require(gpuDetailFilter(input, .2f, 0.f),
        "GLES filter should recover immediately after transient GL_OUT_OF_MEMORY");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore,
        "transient GL_OUT_OF_MEMORY rebuilt healthy GLES filter context");

    rawlabtest::glesVmConfig().injectNextMakeCurrentError = EGL_CONTEXT_LOST;
    require(!gpuDetailFilter(input, .2f, 0.f), "EGL_CONTEXT_LOST must fail filter");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroyedBefore + 1,
        "EGL_CONTEXT_LOST must destroy lost GLES filter context");
    require(!gpuDetailFilter(input, .2f, 0.f), "lost GLES filter context must enter cooldown");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore,
        "lost GLES filter context rebuilt immediately");

    gles_test::now += std::chrono::milliseconds(100);
    require(gpuDetailFilter(input, .2f, 0.f), "lost GLES filter context did not recover after cooldown");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore + 1,
        "lost GLES filter context did not rebuild once after cooldown");
}

void photoResizeOomAndLutOomResetState() {
    rawlabtest::glesVmConfig() = {};
    gles_test::now = {};

    GlesPhotoRenderer renderer;
    ImageData output;
    require(renderPhotoSize(renderer, 17, 19, output), "initial 17x19 render must succeed");
    const size_t destroysBefore = rawlabtest::glesVmStats().destroyContextCalls;

    rawlabtest::glesVmConfig().failNextBufferDataOom = true;
    require(!renderPhotoSize(renderer, 33, 35, output), "33x35 glBufferData OOM must fail");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysBefore,
        "33x35 glBufferData OOM must preserve healthy context");

    require(renderPhotoSize(renderer, 17, 19, output), "first 17x19 after OOM must succeed");
    require(renderPhotoSize(renderer, 17, 19, output), "second 17x19 after OOM must succeed");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysBefore,
        "17x19 recovery after OOM must not destroy context");

    auto lutA = makeSimpleLut();
    auto lutB = makeSimpleLut(.6f);
    require(renderPhotoSize(renderer, 17, 19, output, lutA), "initial LUT A upload must succeed");
    const ImageData expected = output;
    const size_t texUploadsBefore = rawlabtest::glesVmStats().texImage3DCalls;
    rawlabtest::glesVmConfig().failNextTexImage3DOom = true;
    require(!renderPhotoSize(renderer, 17, 19, output, lutB), "LUT B glTexImage3D OOM must fail");
    require(rawlabtest::glesVmStats().texImage3DCalls == texUploadsBefore + 1,
        "failed glTexImage3D should have attempted upload");
    require(renderPhotoSize(renderer, 17, 19, output, lutA), "LUT A after LUT B OOM must re-upload and succeed");
    require(output.width == expected.width && output.height == expected.height,
        "recovered LUT A output dimensions changed");
    for (size_t i = 0; i < expected.pixels.size(); ++i) {
        require(std::abs(output.pixels[i].r - expected.pixels[i].r) < 1e-6f &&
                std::abs(output.pixels[i].g - expected.pixels[i].g) < 1e-6f &&
                std::abs(output.pixels[i].b - expected.pixels[i].b) < 1e-6f,
            "LUT A sampled a damaged texture after LUT B upload OOM");
    }
    require(rawlabtest::glesVmStats().texImage3DCalls == texUploadsBefore + 2,
        "cachedLut was not reset before glTexImage3D, skipping re-upload");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysBefore,
        "LUT upload OOM recovery must preserve healthy context");
}

void photoStickyErrorsAreDrainedAfterNonGlExceptions() {
    rawlabtest::glesVmConfig() = {};
    rawlabtest::glesVmConfig().maxTexture3DSize = 1;
    gles_test::now = {};

    GlesPhotoRenderer renderer;
    ImageData output;
    require(renderPhoto(renderer, output), "initial sticky-error fixture render must succeed");
    const size_t destroysBefore = rawlabtest::glesVmStats().destroyContextCalls;
    const size_t createsBefore = rawlabtest::glesVmStats().createContextCalls;

    rawlabtest::detail::state().lastError = GL_OUT_OF_MEMORY;
    bool cancelled = false;
    try {
        ProcessingCancellationScope scope({[](void*) -> int32_t { return 1; }, nullptr});
        renderPhoto(renderer, output);
    } catch (const ProcessingCancelled&) {
        cancelled = true;
    }
    require(cancelled, "sticky-error fixture must reach ProcessingCancelled catch");
    require(renderPhoto(renderer, output), "healthy frame after cancellation must not inherit sticky GL error");

    rawlabtest::detail::state().lastError = GL_OUT_OF_MEMORY;
    require(!renderPhotoSize(renderer, 17, 19, output, makeSimpleLut()),
        "LUT exceeding device texture limit must fail");
    require(renderPhoto(renderer, output), "healthy frame after texture-limit exception must not inherit sticky GL error");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysBefore &&
            rawlabtest::glesVmStats().createContextCalls == createsBefore,
        "non-GL exceptions must preserve context without rebuild or cooldown");
}

void readbackMapUnmapErrorsAndStickyDrain() {
    rawlabtest::glesVmConfig() = {};
    gles_test::now = {};

    GlesPhotoRenderer renderer;
    ImageData output;
    require(renderPhoto(renderer, output), "initial render must succeed");
    const size_t destroysBefore = rawlabtest::glesVmStats().destroyContextCalls;

    rawlabtest::glesVmConfig().failNextMapBufferError = GL_CONTEXT_LOST;
    require(!renderPhoto(renderer, output), "glMapBufferRange GL_CONTEXT_LOST must fail");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysBefore + 1,
        "glMapBufferRange GL_CONTEXT_LOST must destroy lost context");
    require(!renderPhoto(renderer, output), "lost context from map failure must enter cooldown");

    gles_test::now += std::chrono::milliseconds(100);
    require(renderPhoto(renderer, output), "recovered after map GL_CONTEXT_LOST cooldown");

    const size_t destroysMid = rawlabtest::glesVmStats().destroyContextCalls;
    rawlabtest::glesVmConfig().failNextUnmapBufferError = GL_OUT_OF_MEMORY;
    require(!renderPhoto(renderer, output), "glUnmapBuffer OOM must fail");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysMid,
        "transient glUnmapBuffer OOM must preserve context");
    require(renderPhoto(renderer, output), "healthy render after glUnmapBuffer OOM must succeed");

    ImageData filterImg(17, 19);
    for (auto& p : filterImg.pixels) p = RGB(.3f, .4f, .5f);
    require(gpuDetailFilter(filterImg, .2f, 0.f), "initial filter must succeed");
    const size_t filterDestroys = rawlabtest::glesVmStats().destroyContextCalls;
    rawlabtest::glesVmConfig().failNextUnmapBufferError = GL_OUT_OF_MEMORY;
    require(!gpuDetailFilter(filterImg, .2f, 0.f), "filter unmap OOM must fail");
    require(rawlabtest::glesVmStats().destroyContextCalls == filterDestroys,
        "filter unmap OOM must preserve context");
    require(gpuDetailFilter(filterImg, .2f, 0.f), "filter after unmap OOM must succeed");

    rawlabtest::glesVmConfig().failNextMapBufferError = GL_CONTEXT_LOST;
    require(!gpuDetailFilter(filterImg, .2f, 0.f), "filter map GL_CONTEXT_LOST must fail");
    require(rawlabtest::glesVmStats().destroyContextCalls == filterDestroys + 1,
        "filter map GL_CONTEXT_LOST must destroy context");
    gles_test::now += std::chrono::milliseconds(100);
    require(gpuDetailFilter(filterImg, .2f, 0.f), "filter must recover after cooldown");
}

void photoOutcomeDistinguishesUnsupportedFromProcessingError() {
    rawlabtest::glesVmConfig() = {};
    rawlabtest::glesVmConfig().maxTexture3DSize = 1;
    gles_test::now = {};

    GlesPhotoRenderer renderer;
    ImageData input(17, 19), output;
    for (auto& p : input.pixels) p = RGB(.2f, .3f, .4f);
    auto params = makeParams();
    params.lut = makeSimpleLut();
    params.lutStrength = 1.0f;

    const auto unsupported = renderer.renderWithOutcome(input, ColorSpace::sRGB, params, 17, 19, 0, output);
    require(unsupported.failure == GpuFailureKind::Unsupported &&
            unsupported.fault == GpuBackendFault::UnsupportedCapability &&
            !unsupported.message.empty(),
        "oversized 3D LUT must report Unsupported / UnsupportedCapability with diagnostic message");

    params.lut.reset();
    params.lutStrength = 0.0f;
    rawlabtest::glesVmConfig().maxTexture3DSize = 64;
    rawlabtest::glesVmConfig().failNextMapBufferError = GL_CONTEXT_LOST;
    const auto lost = renderer.renderWithOutcome(input, ColorSpace::sRGB, params, 17, 19, 0, output);
    require(lost.failure == GpuFailureKind::ProcessingError &&
            lost.fault == GpuBackendFault::DeviceError &&
            !lost.message.empty(),
        "GL_CONTEXT_LOST readback fault must report ProcessingError / DeviceError with diagnostic message");

    const auto cooldown = renderer.renderWithOutcome(input, ColorSpace::sRGB, params, 17, 19, 0, output);
    require(cooldown.failure == GpuFailureKind::ProcessingError &&
            cooldown.fault == GpuBackendFault::Cooldown &&
            !cooldown.message.empty(),
        "post-lost-device cooldown must report ProcessingError / Cooldown with diagnostic message");
}

struct GlesReleaseProbe {
    int releaseCalls = 0;
    uint32_t backend = 0;
    void* device = nullptr;
    void* currentAtRelease = nullptr;
    int trimCalls = 0;
};

int32_t glesProbeDiffusion(void*, const rawlab_analog_gles_view_v1*, const rawlab_analog_diffusion_exec_v1*) {
    return RAWLAB_ANALOG_OK;
}
int32_t glesProbeFilm(void*, const rawlab_analog_gles_view_v1*, const rawlab_analog_film_exec_v1*) {
    return RAWLAB_ANALOG_OK;
}
int32_t glesProbeHalo(void*, const rawlab_analog_halo_query_v1*, int32_t* outHalo) {
    *outHalo = 0;
    return RAWLAB_ANALOG_OK;
}
void glesProbeRelease(void* ctx, uint32_t backend, void* device) {
    auto* probe = static_cast<GlesReleaseProbe*>(ctx);
    ++probe->releaseCalls;
    probe->backend = backend;
    probe->device = device;
    probe->currentAtRelease = static_cast<void*>(eglGetCurrentContext());
}
void glesProbeTrim(void* ctx) {
    ++static_cast<GlesReleaseProbe*>(ctx)->trimCalls;
}

void photoTeardownReleasesOwnContextOnly() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    gles_test::now = {};

    GlesReleaseProbe probe;
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(provider);
    provider.capabilities = RAWLAB_ANALOG_CAP_GLES;
    provider.context = &probe;
    provider.trim_memory = glesProbeTrim;
    provider.run_diffusion_gles = glesProbeDiffusion;
    provider.run_film_gles = glesProbeFilm;
    provider.query_roi_halo_px = glesProbeHalo;
    provider.release_gpu_device = glesProbeRelease;
    require(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK, "register GLES release probe");

    void* sessionContext = nullptr;
    {
        GlesPhotoRenderer renderer;
        ImageData output;
        require(renderPhoto(renderer, output), "initial healthy GLES render must succeed");
        sessionContext = renderer.glesContextHandle();
        require(sessionContext != nullptr, "renderer owns an EGL context");
        require(probe.releaseCalls == 0, "rendering does not release the device");
    }
    sony2fuji_unregister_analog_extension();
    require(probe.releaseCalls == 1, "session teardown releases its device exactly once");
    require(probe.backend == RAWLAB_ANALOG_GPU_GLES, "teardown names the GLES backend");
    require(probe.device == sessionContext, "teardown passes the session's own EGLContext");
    require(probe.currentAtRelease == sessionContext, "the session context is current during release");
    require(probe.trimCalls == 0, "session teardown no longer trims the whole engine");
}

struct ScopedEnvVar {
    std::string name;
    bool hadPrev = false;
    std::string prevVal;
    ScopedEnvVar(std::string key, const char* value) : name(std::move(key)) {
        if (const char* cur = std::getenv(name.c_str())) {
            hadPrev = true;
            prevVal = cur;
        }
        set(value);
    }
    ~ScopedEnvVar() { set(hadPrev ? prevVal.c_str() : nullptr); }
    void set(const char* value) const {
#if defined(_WIN32)
        _putenv_s(name.c_str(), value ? value : "");
#else
        if (value) ::setenv(name.c_str(), value, 1);
        else ::unsetenv(name.c_str());
#endif
    }
};

struct ScopedDrmRootOverride {
    std::filesystem::path prev;
    explicit ScopedDrmRootOverride(std::filesystem::path next)
        : prev(std::move(gles_test::drmClassRootOverride)) {
        gles_test::drmClassRootOverride = std::move(next);
    }
    ~ScopedDrmRootOverride() { gles_test::drmClassRootOverride = std::move(prev); }
};

void nouveauDriverRejectedWithoutShaderCompile() {
    ScopedEnvVar clearAllow("RAWLAB_ALLOW_NOUVEAU_GLES", nullptr);
    ScopedEnvVar clearSw("LIBGL_ALWAYS_SOFTWARE", nullptr);
    ScopedEnvVar clearLoader("MESA_LOADER_DRIVER_OVERRIDE", nullptr);
    ScopedEnvVar clearGallium("GALLIUM_DRIVER", nullptr);
    ScopedDrmRootOverride clearDrm({});

    // 1. Mesa 23+ reports GL_VENDOR="Mesa" and chipset-only GL_RENDERER="NV117".
    // EGL_MESA_query_driver ("nouveau") must reject before creating any EGL context.
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    rawlabtest::glesVmConfig().glVendor = "Mesa";
    rawlabtest::glesVmConfig().glRenderer = "NV117";
    rawlabtest::glesVmConfig().eglDisplayExtensions = "EGL_MESA_query_driver";
    rawlabtest::glesVmConfig().eglDriverName = "nouveau";
    gles_test::now = {};

    GlesPhotoRenderer renderer;
    ImageData input(17, 19), output;
    for (auto& p : input.pixels) p = RGB(.2f, .3f, .4f);
    const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output);
    require(outcome.failure == GpuFailureKind::Unsupported &&
            outcome.fault == GpuBackendFault::NoAdapter &&
            outcome.message.find("nouveau") != std::string::npos,
        "Mesa 23+ GL_VENDOR=Mesa / GL_RENDERER=NV117 with driver name nouveau must fail as Unsupported / NoAdapter");
    require(rawlabtest::glesVmStats().createContextCalls == 0,
        "EGL_MESA_query_driver nouveau guard must reject before creating an EGL context");
    require(rawlabtest::glesVmStats().compileShaderCalls == 0,
        "Nouveau guard must abort before compiling GLES compute shaders");
    require(rawlabtest::glesVmStats().dispatchCalls == 0,
        "Nouveau guard must abort before dispatching compute work");

    ImageData filterImg(17, 19);
    for (auto& p : filterImg.pixels) p = RGB(.25f, .35f, .45f);
    require(!gpuDetailFilter(filterImg, .2f, 0.f),
        "GLES detail filter must reject Mesa nouveau cleanly");
    require(rawlabtest::glesVmStats().createContextCalls == 0,
        "GLES detail filter Nouveau guard must reject before creating an EGL context");
    require(rawlabtest::glesVmStats().compileShaderCalls == 0,
        "GLES detail filter Nouveau guard must abort before compiling shaders");

    // Verify openGlesOffscreenDisplay checks every display path it can return
    // (EGL_DEFAULT_DISPLAY, surfaceless EXT, and surfaceless EGL 1.5).
    bool rejected = false;
    require(openGlesOffscreenDisplay(&rejected) == EGL_NO_DISPLAY && rejected,
        "openGlesOffscreenDisplay must reject default display with driver name nouveau");
    rawlabtest::glesVmConfig().failDefaultDisplayInit = true;
    rawlabtest::glesVmConfig().eglClientExtensions = "EGL_MESA_platform_surfaceless";
    rawlabtest::glesVmConfig().exposeGetPlatformDisplayExt = true;
    rawlabtest::glesVmConfig().surfacelessDisplayExtensions = "EGL_MESA_query_driver";
    rawlabtest::glesVmConfig().surfacelessDriverName = "nouveau";
    require(openGlesOffscreenDisplay(&rejected) == EGL_NO_DISPLAY && rejected,
        "openGlesOffscreenDisplay must reject surfaceless EXT display with driver name nouveau");
    rawlabtest::glesVmConfig().exposeGetPlatformDisplayExt = false;
    rawlabtest::glesVmConfig().exposeGetPlatformDisplay15 = true;
    require(openGlesOffscreenDisplay(&rejected) == EGL_NO_DISPLAY && rejected,
        "openGlesOffscreenDisplay must reject surfaceless EGL 1.5 display with driver name nouveau");

    // Explicit opt-in allows testing Nouveau without recompiling.
    {
        ScopedEnvVar allowNouveau("RAWLAB_ALLOW_NOUVEAU_GLES", "1");
        rawlabtest::glesVmConfig().failDefaultDisplayInit = false;
        require(openGlesOffscreenDisplay(&rejected) != EGL_NO_DISPLAY && !rejected,
            "RAWLAB_ALLOW_NOUVEAU_GLES=1 must allow openGlesOffscreenDisplay on nouveau");
        GlesPhotoRenderer optInRenderer;
        require(optInRenderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output).succeeded(),
            "RAWLAB_ALLOW_NOUVEAU_GLES=1 must opt back into Nouveau GLES");
    }
}

void linuxDrmNouveauDetectionPolicies() {
    require(isNouveauEglDriverName("nouveau"), "EGL driver name nouveau must match");
    require(!isNouveauEglDriverName("zink"), "EGL driver name zink must not match");
    require(!isNouveauEglDriverName("iris"), "EGL driver name iris must not match");
    require(isNouveauGlesDriver("nouveau", "NV117"), "legacy vendor nouveau must match");
    require(isNouveauGlesDriver("Mesa", "Gallium 0.4 on nouveau"), "renderer nouveau must match");
    require(!isNouveauGlesDriver("NVIDIA Corporation", "NVIDIA GeForce RTX 4070"), "proprietary nvidia must not match");
    require(!isNouveauGlesDriver("Mesa", "zink Vulkan 1.3(NVIDIA GeForce RTX 4070 (NVK))"), "zink/NVK must not match");
    require(!isNouveauGlesDriver("AMD", "AMD Radeon RX 7800 XT"), "AMD must not match");
    require(!isNouveauGlesDriver("Intel", "Mesa Intel(R) Xe Graphics"), "Intel must not match");
    require(!isNouveauGlesDriver("Mesa", "llvmpipe (LLVM 19.1.1, 256 bits)"), "llvmpipe must not match");

#if !defined(_WIN32)
    ScopedEnvVar clearAllow("RAWLAB_ALLOW_NOUVEAU_GLES", nullptr);
    ScopedEnvVar clearSw("LIBGL_ALWAYS_SOFTWARE", nullptr);
    ScopedEnvVar clearLoader("MESA_LOADER_DRIVER_OVERRIDE", nullptr);
    ScopedEnvVar clearGallium("GALLIUM_DRIVER", nullptr);

    const auto root = std::filesystem::temp_directory_path() /
        std::filesystem::u8path("rawlab_nouveau_drm_test_" + std::to_string(static_cast<unsigned long>(::getpid())));
    struct DirCleanup {
        std::filesystem::path p;
        ~DirCleanup() {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
    } cleanup{root};
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    const auto driversDir = root / "drivers";
    const auto drmDir = root / "drm";
    std::filesystem::create_directories(driversDir / "nouveau");
    std::filesystem::create_directories(driversDir / "simpledrm");
    std::filesystem::create_directories(driversDir / "i915");
    std::filesystem::create_directories(driversDir / "nvidia");
    std::filesystem::create_directories(drmDir);

    auto addNode = [&](const std::string& nodeName, const std::string& drvName) {
        const auto devDir = drmDir / nodeName / "device";
        std::filesystem::create_directories(devDir);
        std::filesystem::create_symlink(driversDir / drvName, devDir / "driver");
    };

    ImageData input(17, 19), output;
    for (auto& p : input.pixels) p = RGB(.2f, .3f, .4f);

    // Empty or software-only DRM tree must not trigger sysfs Nouveau fallback.
    require(!linuxDrmSystemUsesOnlyNouveau(drmDir), "empty drm root must return false");
    addNode("card0", "simpledrm");
    require(!linuxDrmSystemUsesOnlyNouveau(drmDir), "simpledrm-only must return false");

    // Kernel driver nouveau only (+ simpledrm + connector entry).
    addNode("card1", "nouveau");
    addNode("renderD128", "nouveau");
    std::filesystem::create_directories(drmDir / "card1-HDMI-A-1");
    require(linuxDrmSystemUsesOnlyNouveau(drmDir), "Nouveau + simpledrm must detect Nouveau-only");

    ScopedDrmRootOverride useSynthDrm(drmDir);

    // 2. Kernel driver nouveau only, but Mesa reports driver name "zink" (Mesa 25.1+ NVK): MUST be allowed.
    {
        rawlabtest::resetGlesVmState();
        rawlabtest::glesVmConfig() = {};
        rawlabtest::glesVmConfig().glVendor = "Mesa";
        rawlabtest::glesVmConfig().glRenderer = "zink Vulkan 1.3(NVIDIA GeForce RTX 4070 (NVK))";
        rawlabtest::glesVmConfig().eglDisplayExtensions = "EGL_MESA_query_driver";
        rawlabtest::glesVmConfig().eglDriverName = "zink";
        gles_test::now = {};
        bool rejected = false;
        require(!isUnsupportedLinuxEglDisplayDriver("zink", drmDir),
            "driver name zink must override nouveau-only kernel driver");
        require(openGlesOffscreenDisplay(&rejected) != EGL_NO_DISPLAY && !rejected,
            "openGlesOffscreenDisplay must allow zink on nouveau kernel driver");
        rawlabtest::glesVmConfig().failDefaultDisplayInit = true;
        rawlabtest::glesVmConfig().eglClientExtensions = "EGL_MESA_platform_surfaceless";
        rawlabtest::glesVmConfig().exposeGetPlatformDisplayExt = true;
        rawlabtest::glesVmConfig().surfacelessDisplayExtensions = "EGL_MESA_query_driver";
        rawlabtest::glesVmConfig().surfacelessDriverName = "zink";
        require(openGlesOffscreenDisplay(&rejected) != EGL_NO_DISPLAY && !rejected,
            "openGlesOffscreenDisplay surfaceless must allow zink on nouveau kernel driver");
        rawlabtest::glesVmConfig().failDefaultDisplayInit = false;
        GlesPhotoRenderer renderer;
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output).succeeded(),
            "GlesPhotoRenderer must allow zink even when kernel driver is nouveau only");
    }

    // 3. Extension EGL_MESA_query_driver missing + kernel driver nouveau only: MUST reject before context creation.
    {
        rawlabtest::resetGlesVmState();
        rawlabtest::glesVmConfig() = {};
        rawlabtest::glesVmConfig().glVendor = "Mesa";
        rawlabtest::glesVmConfig().glRenderer = "NV117";
        rawlabtest::glesVmConfig().eglDisplayExtensions.clear();
        rawlabtest::glesVmConfig().eglDriverName.clear();
        gles_test::now = {};
        bool rejected = false;
        require(isUnsupportedLinuxEglDisplayDriver("", drmDir),
            "missing extension must fall back to nouveau-only sysfs rejection");
        require(openGlesOffscreenDisplay(&rejected) == EGL_NO_DISPLAY && rejected,
            "openGlesOffscreenDisplay must reject via sysfs fallback when extension is missing");
        GlesPhotoRenderer renderer;
        const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output);
        require(outcome.failure == GpuFailureKind::Unsupported && outcome.fault == GpuBackendFault::NoAdapter,
            "missing extension + nouveau-only kernel driver must fail cleanly");
        require(rawlabtest::glesVmStats().createContextCalls == 0,
            "sysfs fallback must reject before creating an EGL context");
        require(rawlabtest::glesVmStats().compileShaderCalls == 0,
            "sysfs fallback must abort before compiling shaders");
    }

    {
        ScopedEnvVar sw("LIBGL_ALWAYS_SOFTWARE", "1");
        require(!linuxDrmSystemUsesOnlyNouveau(drmDir), "LIBGL_ALWAYS_SOFTWARE=1 must bypass Nouveau sysfs fallback");
    }
    {
        ScopedEnvVar zink("MESA_LOADER_DRIVER_OVERRIDE", "zink");
        require(!linuxDrmSystemUsesOnlyNouveau(drmDir), "MESA_LOADER_DRIVER_OVERRIDE=zink must bypass Nouveau sysfs fallback");
    }
    {
        ScopedEnvVar allow("RAWLAB_ALLOW_NOUVEAU_GLES", "1");
        require(!linuxDrmSystemUsesOnlyNouveau(drmDir), "RAWLAB_ALLOW_NOUVEAU_GLES=1 must bypass Nouveau sysfs fallback");
    }

    // 4. Hybrid i915 + nouveau: driver name "nouveau" rejected before context creation; "iris" allowed.
    addNode("card2", "i915");
    addNode("renderD129", "i915");
    require(!linuxDrmSystemUsesOnlyNouveau(drmDir), "hybrid i915 + nouveau must not trigger sysfs-only block");
    {
        rawlabtest::resetGlesVmState();
        rawlabtest::glesVmConfig() = {};
        rawlabtest::glesVmConfig().glVendor = "Mesa";
        rawlabtest::glesVmConfig().glRenderer = "NV117";
        rawlabtest::glesVmConfig().eglDisplayExtensions = "EGL_MESA_query_driver";
        rawlabtest::glesVmConfig().eglDriverName = "nouveau";
        gles_test::now = {};
        bool rejected = false;
        require(openGlesOffscreenDisplay(&rejected) == EGL_NO_DISPLAY && rejected,
            "hybrid i915 + nouveau must reject display when EGL driver name is nouveau");
        GlesPhotoRenderer renderer;
        const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output);
        require(outcome.failure == GpuFailureKind::Unsupported && outcome.fault == GpuBackendFault::NoAdapter,
            "hybrid i915 + nouveau must reject GlesPhotoRenderer when EGL driver name is nouveau");
        require(rawlabtest::glesVmStats().createContextCalls == 0,
            "hybrid nouveau rejection must happen before creating an EGL context");
    }
    {
        rawlabtest::resetGlesVmState();
        rawlabtest::glesVmConfig() = {};
        rawlabtest::glesVmConfig().glVendor = "Intel";
        rawlabtest::glesVmConfig().glRenderer = "Mesa Intel(R) Xe Graphics";
        rawlabtest::glesVmConfig().eglDisplayExtensions = "EGL_MESA_query_driver";
        rawlabtest::glesVmConfig().eglDriverName = "iris";
        gles_test::now = {};
        bool rejected = false;
        require(openGlesOffscreenDisplay(&rejected) != EGL_NO_DISPLAY && !rejected,
            "hybrid i915 + nouveau must allow display when EGL driver name is iris");
        GlesPhotoRenderer renderer;
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output).succeeded(),
            "hybrid i915 + nouveau must allow GlesPhotoRenderer when EGL driver name is iris");
    }
    // Missing extension on hybrid + legacy Mesa vendor "nouveau" still caught via vendor fallback.
    {
        rawlabtest::resetGlesVmState();
        rawlabtest::glesVmConfig() = {};
        rawlabtest::glesVmConfig().glVendor = "nouveau";
        rawlabtest::glesVmConfig().glRenderer = "NV117";
        rawlabtest::glesVmConfig().eglDisplayExtensions.clear();
        rawlabtest::glesVmConfig().eglDriverName.clear();
        gles_test::now = {};
        GlesPhotoRenderer renderer;
        const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output);
        require(outcome.failure == GpuFailureKind::Unsupported && outcome.fault == GpuBackendFault::NoAdapter,
            "missing extension on hybrid with legacy vendor nouveau must fall back to vendor check");
        require(rawlabtest::glesVmStats().compileShaderCalls == 0,
            "vendor fallback must still abort before shader compilation");
    }

    // Proprietary NVIDIA without EGL_MESA_query_driver remains allowed.
    std::filesystem::remove_all(drmDir, ec);
    std::filesystem::create_directories(drmDir);
    addNode("card0", "nvidia");
    addNode("renderD128", "nvidia");
    require(!linuxDrmSystemUsesOnlyNouveau(drmDir), "proprietary nvidia must not trigger sysfs block");
    {
        rawlabtest::resetGlesVmState();
        rawlabtest::glesVmConfig() = {};
        rawlabtest::glesVmConfig().glVendor = "NVIDIA Corporation";
        rawlabtest::glesVmConfig().glRenderer = "NVIDIA GeForce GTX 1060/PCIe/SSE2";
        rawlabtest::glesVmConfig().eglDisplayExtensions.clear();
        rawlabtest::glesVmConfig().eglDriverName.clear();
        gles_test::now = {};
        GlesPhotoRenderer renderer;
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output).succeeded(),
            "proprietary NVIDIA without EGL_MESA_query_driver must remain allowed");
    }
#endif
}

}

int main() {
    try {
        photoInitBackoff();
        photoTransientGlErrorPreservesContext();
        photoContextLostTriggersBackoff();
        filterTransientErrorAndContextLoss();
        photoResizeOomAndLutOomResetState();
        photoStickyErrorsAreDrainedAfterNonGlExceptions();
        readbackMapUnmapErrorsAndStickyDrain();
        photoOutcomeDistinguishesUnsupportedFromProcessingError();
        photoTeardownReleasesOwnContextOnly();
        nouveauDriverRejectedWithoutShaderCompile();
        linuxDrmNouveauDetectionPolicies();
        std::cout << "PASS: gpu_gles_renderer_retry\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
