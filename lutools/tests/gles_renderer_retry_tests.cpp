#define SONY2FUJI_GLES_VM_IMPLEMENT
#include "gles_spirv_vm.h"
#include "gles_test_hooks.h"

#include "domain/recipe/analog_internal.h"
#include "base/processing_cancellation.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/gles/gles_photo.h"
#include "sony2fuji/lut_parser.h"

#include <chrono>
#include <cmath>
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

    // 瞬态 GL_OUT_OF_MEMORY 不应销毁健康 EGL 上下文，也不应触发重建退避。
    rawlabtest::glesVmConfig().injectNextGlError = GL_OUT_OF_MEMORY;
    require(!renderPhoto(renderer, output), "injected GL_OUT_OF_MEMORY must fail the render");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroyedBefore,
        "transient GL_OUT_OF_MEMORY destroyed a healthy GLES context");
    require(renderPhoto(renderer, output),
        "next render after transient GL_OUT_OF_MEMORY should succeed without cooldown or rebuild");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore,
        "transient GL_OUT_OF_MEMORY triggered unnecessary context rebuild");

    // 取消同样不应销毁健康设备或进入退避。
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

    // 瞬态 GL_OUT_OF_MEMORY 不应销毁共享滤镜上下文。
    rawlabtest::glesVmConfig().injectNextGlError = GL_OUT_OF_MEMORY;
    require(!gpuDetailFilter(input, .2f, 0.f), "injected GL_OUT_OF_MEMORY must fail filter");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroyedBefore,
        "transient GL_OUT_OF_MEMORY destroyed healthy GLES filter context");
    require(gpuDetailFilter(input, .2f, 0.f),
        "GLES filter should recover immediately after transient GL_OUT_OF_MEMORY");
    require(rawlabtest::glesVmStats().createContextCalls == createdBefore,
        "transient GL_OUT_OF_MEMORY rebuilt healthy GLES filter context");

    // 不可恢复 EGL_CONTEXT_LOST 应销毁上下文并进入指数退避。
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

    // 17x19 -> 33x35 glBufferData OOM 后，capacities[index] 必须归零，否则后续 17x19 误以为缓冲仍有效。
    rawlabtest::glesVmConfig().failNextBufferDataOom = true;
    require(!renderPhotoSize(renderer, 33, 35, output), "33x35 glBufferData OOM must fail");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysBefore,
        "33x35 glBufferData OOM must preserve healthy context");

    require(renderPhotoSize(renderer, 17, 19, output), "first 17x19 after OOM must succeed");
    require(renderPhotoSize(renderer, 17, 19, output), "second 17x19 after OOM must succeed");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysBefore,
        "17x19 recovery after OOM must not destroy context");

    // 已缓存 A 后切 B，失败的上传会破坏共用纹理；回到 A 也必须重传。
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

    // VM 的 lastError 是尚未被 glGetError 消费的粘滞错误；取消先于 upload 的 checkGL 抛出。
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

    // 尺寸检查先于 glTexImage3D/checkGL，覆盖普通异常 catch 的排空路径。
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

    // glMapBufferRange 失败且 GL 错误为 GL_CONTEXT_LOST 时，必须识别为设备丢失并销毁上下文。
    rawlabtest::glesVmConfig().failNextMapBufferError = GL_CONTEXT_LOST;
    require(!renderPhoto(renderer, output), "glMapBufferRange GL_CONTEXT_LOST must fail");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysBefore + 1,
        "glMapBufferRange GL_CONTEXT_LOST must destroy lost context");
    require(!renderPhoto(renderer, output), "lost context from map failure must enter cooldown");

    gles_test::now += std::chrono::milliseconds(100);
    require(renderPhoto(renderer, output), "recovered after map GL_CONTEXT_LOST cooldown");

    // glUnmapBuffer 失败但为瞬态 GL_OUT_OF_MEMORY 时，保留上下文并排空粘滞错误，下一次应健康成功。
    const size_t destroysMid = rawlabtest::glesVmStats().destroyContextCalls;
    rawlabtest::glesVmConfig().failNextUnmapBufferError = GL_OUT_OF_MEMORY;
    require(!renderPhoto(renderer, output), "glUnmapBuffer OOM must fail");
    require(rawlabtest::glesVmStats().destroyContextCalls == destroysMid,
        "transient glUnmapBuffer OOM must preserve context");
    require(renderPhoto(renderer, output), "healthy render after glUnmapBuffer OOM must succeed");

    // gles_denoise 同理：glMapBufferRange GL_CONTEXT_LOST 销毁并退避，glUnmapBuffer OOM 保留并恢复。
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

// 会话销毁时只让引擎释放绑在本会话 EGLContext 上的对象（此时该上下文仍是当前上下文），
// 不能调用进程级 trim 清掉其他会话的缓存。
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

} // namespace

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
        std::cout << "PASS: gpu_gles_renderer_retry\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
