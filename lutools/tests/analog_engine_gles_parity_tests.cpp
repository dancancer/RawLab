#include "analog_engine.h"
#include "analog_engine_entry.h"
#include "export_gate.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "backends/gpu/gles/gles_photo.h"
#include "backends/gpu/gles/gles_recovery.h"
#include "analog_synthetic_assets.h"

#include <EGL/egl.h>
#include <GLES3/gl31.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

sony2fuji::ImageData makeHighDrScene(int w, int h) {
    sony2fuji::ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
        for (int x = 0; x < w; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(std::max(1, w - 1));
            float r = 0.02f + 0.75f * u;
            float g = 0.03f + 0.55f * (1.0f - v);
            float b = 0.02f + 0.45f * u * v;
            const float dx1 = (u - 0.30f);
            const float dy1 = (v - 0.25f);
            if (dx1 * dx1 + dy1 * dy1 < 0.0025f) {
                r = 12.0f; g = 8.5f; b = 3.2f;
            }
            const float dx2 = (u - 0.75f);
            const float dy2 = (v - 0.65f);
            if (dx2 * dx2 + dy2 * dy2 < 0.0018f) {
                r = 4.0f; g = 9.0f; b = 11.0f;
            }
            img.at(x, y) = {r, g, b};
        }
    }
    return img;
}

double computeMae(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    if (a.width != b.width || a.height != b.height || a.pixels.empty()) return 1.0;
    double sum = 0.0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        sum += std::abs(a.pixels[i].r - b.pixels[i].r);
        sum += std::abs(a.pixels[i].g - b.pixels[i].g);
        sum += std::abs(a.pixels[i].b - b.pixels[i].b);
    }
    return sum / (static_cast<double>(a.pixels.size()) * 3.0);
}

sony2fuji::ImageData runCpu(const sony2fuji::ImageData& src, sony2fuji::RenderParams params) {
    sony2fuji::ImageData out = src;
    sony2fuji::CpuStagePass pass{};
    pass.analysisWidth = src.width;
    pass.analysisHeight = src.height;
    const auto st = sony2fuji::runCpuStageChain(out, params, pass);
    check(st == sony2fuji::RenderStatus::Ok, "CPU stage chain succeeded");
    return out;
}

}

int main() {
    sony2fuji::test_analog::ScopedSyntheticAnalogAssets synthAssets;
    check(synthAssets.filesWritten(), "synthetic assets written");

    uint32_t caps = 0;
    check(sony2fuji_analog_available(&caps) == 1, "provider available");
    check((caps & RAWLAB_ANALOG_CAP_GLES) != 0u, "GLES capability advertised");

    rawlab_analog_v1 provider{};
    check(rawlab_analog_get_provider_v1(&provider) == RAWLAB_ANALOG_OK, "get_provider_v1 ok");

    sony2fuji::GlesPhotoRenderer renderer;
    const auto scene = makeHighDrScene(192, 144);

    {
        sony2fuji::RenderParams params{};
        params.intent = sony2fuji::RenderIntent::Preview;
        params.analog.diffusionPresent = true;
        params.analog.diffusionEnabled = true;
        params.analog.diffusionJson = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Light","intensity":1.2,"focal_mm":50,"edge_mode":"mirrored","highlight_boost_ev":1.0,"highlight_recovery":{"enabled":true,"radius":6,"saturation":1.5,"clip_start":1.0}})";

        const auto outCpu = runCpu(scene, params);
        sony2fuji::ImageData outGpu;
        const auto outcome = renderer.renderWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), 0, outGpu);
        check(outcome.succeeded(), "Diffusion GLES render succeeded: " + outcome.message);

        const double mae = computeMae(outCpu, outGpu);
        std::cout << "Diffusion CPU vs GLES MAE = " << mae << "\n";
        check(mae < 0.004, "Diffusion CPU vs GLES MAE < 0.004");
    }

    {
        sony2fuji::RenderParams params{};
        params.intent = sony2fuji::RenderIntent::Preview;
        params.analog.diffusionPresent = true;
        params.analog.diffusionEnabled = true;
        params.analog.diffusionJson = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Wide","intensity":1.0,"focal_mm":35})";
        params.analog.filmPresent = true;
        params.analog.filmEnabled = true;
        params.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"Synthetic Alt Print","format":"35mm","strength":0.85,"exposure_ev":0.25,"halation":{"enabled":true,"amount":0.7,"threshold_ev":1.2,"radius_scale":1.0,"amber_ratio":0.28},"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":777},"lab":{"vibrance":0.3,"density":0.2,"separation":-0.15},"acutance":{"enabled":true,"amount":0.35,"radius":1.5,"ringing":0.25}})";

        const auto outCpu = runCpu(scene, params);
        sony2fuji::ImageData outGpu;
        const auto outcome = renderer.renderWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), 0, outGpu);
        check(outcome.succeeded(), "Full Analog GLES render succeeded: " + outcome.message);

        const double mae = computeMae(outCpu, outGpu);
        std::cout << "Full Analog CPU vs GLES MAE = " << mae << "\n";
        check(mae < 0.004, "Full Analog CPU vs GLES MAE < 0.004");

        sony2fuji_analog_trim_memory();
        sony2fuji::ImageData outGpuAfterTrim;
        const auto outcome2 = renderer.renderWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), 0, outGpuAfterTrim);
        check(outcome2.succeeded(), "GLES render after trim_memory ok");
        check(computeMae(outGpu, outGpuAfterTrim) < 1e-5, "GLES output after trim_memory is deterministic");
        const int fullTex = rawlab::analog::lastFilmFullResTexCountStorage().load(std::memory_order_relaxed);
        check(fullTex >= 2 && fullTex <= 3, "GLES A2 full-res RGBA32F pool strictly <= 3");

        const auto oddScene = makeHighDrScene(193, 145);
        const auto oddCpu = runCpu(oddScene, params);
        sony2fuji::ImageData oddGpu;
        check(renderer.renderWithOutcome(oddScene, sony2fuji::ColorSpace::sRGB, params, 193, 145, 0, oddGpu).succeeded(),
              "GLES A2 odd-dim 193x145 ok");
        check(computeMae(oddCpu, oddGpu) < 0.004, "GLES A2 odd-dim 193x145 CPU vs GLES MAE < 0.004");

        const auto wideScene = makeHighDrScene(2100, 64);
        sony2fuji::RenderParams wideP{};
        wideP.intent = sony2fuji::RenderIntent::Preview;
        wideP.analog.filmPresent = true;
        wideP.analog.filmEnabled = true;
        wideP.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 800","print_profile":"auto","format":"35mm","strength":1.0,"halation":{"enabled":true,"amount":1.0,"threshold_ev":0.8}})";
        const auto wideCpu = runCpu(wideScene, wideP);
        sony2fuji::ImageData wideGpu;
        check(renderer.renderWithOutcome(wideScene, sony2fuji::ColorSpace::sRGB, wideP, 2100, 64, 0, wideGpu).succeeded(),
              "GLES A2 2100x64 unified canvas ok");
        check(computeMae(wideCpu, wideGpu) < 0.004, "GLES A2 2100x64 unified canvas MAE < 0.004");
        const int canvasMax = rawlab::analog::lastHalationCanvasMaxDimStorage().load(std::memory_order_relaxed);
        check(canvasMax == 1050 && canvasMax <= rawlab::analog::kUnifiedSpatialCanvasPx,
              "GLES A2 2100x64 halation canvas max dim == 1050 <= 2048");

        {
            sony2fuji::ImageData patch(32, 32);
            for (auto& px : patch.pixels) px = {0.22f, 0.22f, 0.22f};
            auto runGlesWb = [&](const char* filmJson, bool hasWb, float tempK, float tint,
                                 sony2fuji::ImageData& outCpu, sony2fuji::ImageData& outGpu) {
                sony2fuji::RenderParams wp{};
                wp.intent = sony2fuji::RenderIntent::Preview;
                wp.analog.filmPresent = true;
                wp.analog.filmEnabled = true;
                wp.analog.filmJson = filmJson;
                wp.analog.hasRawShootingWb = hasWb;
                wp.analog.rawShootingTemp = tempK;
                wp.analog.rawShootingTint = tint;
                outCpu = runCpu(patch, wp);
                check(renderer.renderWithOutcome(patch, sony2fuji::ColorSpace::sRGB, wp, 32, 32, 0, outGpu).succeeded(),
                      "GLES RAW WB render ok");
                check(computeMae(outCpu, outGpu) < 0.004, "GLES RAW WB CPU vs GLES MAE < 0.004");
            };
            const char* defJson = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"auto","format":"35mm","strength":1.0})";
            const char* asShotJson = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"auto","format":"35mm","strength":1.0,"scene_illuminant":"as_shot"})";
            sony2fuji::ImageData c0, g0, c1, g1, cDay, gDay, cTung, gTung, cTint, gTint;
            runGlesWb(defJson, false, 5500.0f, 0.0f, c0, g0);
            runGlesWb(defJson, true, 2850.0f, 25.0f, c1, g1);
            check(computeMae(g0, g1) < 1e-6, "GLES default white_balanced has exact zero shift at 2850K/+25 tint");
            runGlesWb(asShotJson, true, 5500.0f, 0.0f, cDay, gDay);
            runGlesWb(asShotJson, true, 2800.0f, 0.0f, cTung, gTung);
            runGlesWb(asShotJson, true, 2800.0f, 25.0f, cTint, gTint);
            check(computeMae(gTung, gTint) < 1e-6, "GLES as_shot tint=+25 introduces zero synthetic shift");
            const auto& dPx = gDay.at(16, 16);
            const auto& tPx = gTung.at(16, 16);
            check(tPx.r / std::max(tPx.g, 1e-4f) > dPx.r / std::max(dPx.g, 1e-4f) + 0.004f,
                  "GLES as_shot 2800K shifts warmer than 5500K");
        }
    }

    {
        if (provider.set_max_unlocked_major) {
            provider.set_max_unlocked_major(provider.context, 1);
        }
        sony2fuji::RenderParams gatedP{};
        gatedP.intent = sony2fuji::RenderIntent::Final;
        gatedP.analog.filmPresent = true;
        gatedP.analog.filmEnabled = true;
        gatedP.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 800","print_profile":"auto","format":"35mm","strength":1.0})";

        sony2fuji::ImageData dst;
        const auto outcome = renderer.renderWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, gatedP,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), 0, dst);
        check(!outcome.succeeded() && outcome.failure == sony2fuji::GpuFailureKind::LicenseRequired,
              "GLES gated Export returns GpuFailureKind::LicenseRequired");
        if (provider.set_max_unlocked_major) {
            provider.set_max_unlocked_major(provider.context, rawlab::analog::kAllMajorsUnlocked);
        }
    }

    {
#if defined(__linux__) && !defined(__ANDROID__)
        EGLDisplay dpy = sony2fuji::openGlesOffscreenDisplay();
        check(dpy != EGL_NO_DISPLAY, "EGL initialized");
        eglBindAPI(EGL_OPENGL_ES_API);
        EGLConfig cfg = nullptr;
        EGLSurface surf = EGL_NO_SURFACE;
        const bool surfReady = dpy != EGL_NO_DISPLAY && sony2fuji::createGlesOffscreenSurface(dpy, true, cfg, surf);
        check(surfReady, "EGL config/surface chosen");
        const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        EGLContext ctx = surfReady ? eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs) : EGL_NO_CONTEXT;
        check(ctx != EGL_NO_CONTEXT &&
              eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE, "EGL ES3.1 context current");

        if (ctx != EGL_NO_CONTEXT) {
#else
        EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        EGLint maj = 0, min = 0;
        check(dpy != EGL_NO_DISPLAY && eglInitialize(dpy, &maj, &min) == EGL_TRUE, "EGL initialized");
        const EGLint cfgAttribs[] = {
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_NONE
        };
        EGLConfig cfg = nullptr;
        EGLint numCfg = 0;
        check(eglChooseConfig(dpy, cfgAttribs, &cfg, 1, &numCfg) == EGL_TRUE && numCfg > 0, "EGL config chosen");
        const EGLint pbAttribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pbAttribs);
        const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs);
        check(surf != EGL_NO_SURFACE && ctx != EGL_NO_CONTEXT &&
              eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE, "EGL ES3.1 context current");

        if (surf != EGL_NO_SURFACE && ctx != EGL_NO_CONTEXT) {
#endif
            const int w = 16, h = 16;
            const size_t n = static_cast<size_t>(w * h);
            std::vector<float> linRgb(n * 3u);
            std::vector<float> linRgba(n * 4u);
            std::vector<float> poisonRgba(n * 4u, -99.0f);
            for (size_t i = 0; i < n; ++i) {
                const float r = 0.12f + 0.002f * static_cast<float>(i % 16);
                const float g = 0.25f;
                const float b = 0.60f;
                linRgb[i * 3 + 0] = r; linRgb[i * 3 + 1] = g; linRgb[i * 3 + 2] = b;
                linRgba[i * 4 + 0] = r; linRgba[i * 4 + 1] = g; linRgba[i * 4 + 2] = b; linRgba[i * 4 + 3] = 1.0f;
            }
            auto makeTex32 = [&](const float* data) -> GLuint {
                GLuint t = 0;
                glGenTextures(1, &t);
                glBindTexture(GL_TEXTURE_2D, t);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, w, h);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_FLOAT, data);
                glBindTexture(GL_TEXTURE_2D, 0);
                return t;
            };
            GLuint inTex = makeTex32(linRgba.data());
            GLuint outTex = makeTex32(poisonRgba.data());

            rawlab_analog_gles_view_v1 panoView{};
            panoView.struct_size = sizeof(panoView);
            panoView.linear_in_tex = inTex;
            panoView.output_tex = outTex;
            panoView.width = 65536;
            panoView.height = 4;
            rawlab_analog_diffusion_exec_v1 diffEx{};
            diffEx.struct_size = sizeof(diffEx);
            diffEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
            diffEx.params_json = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Light","intensity":1.0})";
            check(rawlab::analog::runDiffusionGlesImpl(&panoView, &diffEx) == RAWLAB_ANALOG_UNAVAILABLE,
                  "GLES diffusion returns UNAVAILABLE when width > GL_MAX_TEXTURE_SIZE");

            rawlab_analog_film_exec_v1 filmEx{};
            filmEx.struct_size = sizeof(filmEx);
            filmEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
            filmEx.params_json = R"({"enabled":true,"stock":"Synthetic Neg 160","strength":1.0})";
            check(rawlab::analog::runFilmGlesImpl(&panoView, &filmEx) == RAWLAB_ANALOG_UNAVAILABLE,
                  "GLES film returns UNAVAILABLE when width > GL_MAX_TEXTURE_SIZE");

            rawlab_analog_gles_view_v1 aliasView{};
            aliasView.struct_size = sizeof(aliasView);
            aliasView.linear_in_tex = inTex;
            aliasView.output_tex = inTex;
            aliasView.width = w;
            aliasView.height = h;
            check(rawlab::analog::runFilmGlesImpl(&aliasView, &filmEx) == RAWLAB_ANALOG_INVALID_ARGUMENT,
                  "GLES film rejects aliased linear_in_tex == output_tex with INVALID_ARGUMENT");

            rawlab_analog_gles_view_v1 view = panoView;
            view.width = w;
            view.height = h;
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glEnable(0xFFFF);
            check(rawlab::analog::runFilmGlesImpl(&view, &filmEx) == RAWLAB_ANALOG_OK,
                  "GLES film drains pre-existing sticky GL error instead of failing");

            GLint curProg = -1, curActive = -1, bound2d = -1, unpackAlign = -1;
            glGetIntegerv(GL_CURRENT_PROGRAM, &curProg);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &curActive);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound2d);
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpackAlign);
            check(curProg == 0, "GLES unbinds program on exit");
            check(curActive == GL_TEXTURE0, "GLES restores GL_ACTIVE_TEXTURE to GL_TEXTURE0");
            check(bound2d == 0, "GLES unbinds GL_TEXTURE_2D unit 0 on exit");
            check(unpackAlign == 1, "GLES preserves host GL_UNPACK_ALIGNMENT across 3D LUT upload");

            const char* rbSrc =
                "#version 310 es\n"
                "precision highp float;\n"
                "precision highp int;\n"
                "precision highp sampler2D;\n"
                "layout(local_size_x = 16, local_size_y = 16) in;\n"
                "layout(binding = 0) uniform sampler2D srcTex;\n"
                "layout(std430, binding = 0) writeonly buffer OutBuf { float outData[]; };\n"
                "void main() {\n"
                "    ivec2 xy = ivec2(gl_GlobalInvocationID.xy);\n"
                "    if (xy.x >= 16 || xy.y >= 16) return;\n"
                "    vec3 c = texelFetch(srcTex, xy, 0).rgb;\n"
                "    int idx = (xy.y * 16 + xy.x) * 3;\n"
                "    outData[idx + 0] = c.r; outData[idx + 1] = c.g; outData[idx + 2] = c.b;\n"
                "}\n";
            GLuint sh = glCreateShader(GL_COMPUTE_SHADER);
            glShaderSource(sh, 1, &rbSrc, nullptr);
            glCompileShader(sh);
            GLuint rbProg = glCreateProgram();
            glAttachShader(rbProg, sh);
            glLinkProgram(rbProg);
            glDeleteShader(sh);
            GLuint ssbo = 0;
            glGenBuffers(1, &ssbo);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(n * 3u * sizeof(float)), nullptr, GL_DYNAMIC_READ);

            for (uint32_t isDisp : {0u, 1u}) {
                glBindTexture(GL_TEXTURE_2D, outTex);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_FLOAT, poisonRgba.data());
                glBindTexture(GL_TEXTURE_2D, 0);

                rawlab_analog_film_exec_v1 disEx{};
                disEx.struct_size = sizeof(disEx);
                disEx.purpose = RAWLAB_ANALOG_PURPOSE_EXPORT;
                disEx.is_display_input = isDisp;
                disEx.params_json = R"({"enabled":false})";
                check(rawlab::analog::runFilmGlesImpl(&view, &disEx) == RAWLAB_ANALOG_OK,
                      "GLES film enabled=false succeeds");

                glUseProgram(rbProg);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, outTex);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssbo);
                glDispatchCompute(1, 1, 1);
                glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
                auto* mapped = static_cast<const float*>(glMapBufferRange(
                    GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(n * 3u * sizeof(float)), GL_MAP_READ_BIT));
                std::vector<float> gpuOut(n * 3u, -99.0f);
                if (mapped) {
                    std::copy_n(mapped, n * 3u, gpuOut.begin());
                    glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
                }

                std::vector<float> cpuOut(n * 3u, -99.0f);
                rawlab_analog_linear_view_v1 cpuIn{}, cpuOutV{};
                cpuIn.struct_size = sizeof(cpuIn);
                cpuIn.rgb = linRgb.data();
                cpuIn.width = w;
                cpuIn.height = h;
                cpuOutV = cpuIn;
                cpuOutV.rgb = cpuOut.data();
                check(rawlab::analog::runFilmCpuImpl(&cpuIn, &cpuOutV, &disEx) == RAWLAB_ANALOG_OK,
                      "CPU film enabled=false reference succeeds");
                double maxDiff = 0.0;
                for (size_t i = 0; i < n * 3u; ++i) {
                    maxDiff = std::max(maxDiff, std::abs(static_cast<double>(gpuOut[i] - cpuOut[i])));
                }
                check(maxDiff < 1e-4, "GLES film enabled=false matches CPU neutral display (maxDiff=" + std::to_string(maxDiff) + ")");
            }

            {
#if defined(__linux__) && !defined(__ANDROID__)
                EGLConfig cfgB = nullptr;
                EGLSurface surfB = EGL_NO_SURFACE;
                const bool surfBReady = sony2fuji::createGlesOffscreenSurface(dpy, true, cfgB, surfB);
                EGLContext ctxB = surfBReady ? eglCreateContext(dpy, cfgB, EGL_NO_CONTEXT, ctxAttribs) : EGL_NO_CONTEXT;
                check(ctxB != EGL_NO_CONTEXT &&
                      eglMakeCurrent(dpy, surfB, surfB, ctxB) == EGL_TRUE, "Second EGL context ctxB created & current");
                if (ctxB != EGL_NO_CONTEXT) {
#else
                EGLSurface surfB = eglCreatePbufferSurface(dpy, cfg, pbAttribs);
                EGLContext ctxB = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs);
                check(surfB != EGL_NO_SURFACE && ctxB != EGL_NO_CONTEXT &&
                      eglMakeCurrent(dpy, surfB, surfB, ctxB) == EGL_TRUE, "Second EGL context ctxB created & current");
                if (surfB != EGL_NO_SURFACE && ctxB != EGL_NO_CONTEXT) {
#endif
                    GLuint inTexB = makeTex32(linRgba.data());
                    GLuint outTexB = makeTex32(poisonRgba.data());
                    rawlab_analog_gles_view_v1 viewB{};
                    viewB.struct_size = sizeof(viewB);
                    viewB.linear_in_tex = inTexB;
                    viewB.output_tex = outTexB;
                    viewB.width = w;
                    viewB.height = h;
                    check(rawlab::analog::runFilmGlesImpl(&viewB, &filmEx) == RAWLAB_ANALOG_OK,
                          "GLES film succeeds on second EGLContext ctxB");

                    check(eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_TRUE,
                          "Detached EGL context for off-thread trim test");
                    sony2fuji_analog_trim_memory();

                    check(eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE, "Switched back to ctxA");
                    check(rawlab::analog::runFilmGlesImpl(&view, &filmEx) == RAWLAB_ANALOG_OK,
                          "GLES film succeeds on ctxA after ctxB usage and off-context trim_memory");

                    check(eglMakeCurrent(dpy, surfB, surfB, ctxB) == EGL_TRUE, "Switched back to ctxB");
                    check(rawlab::analog::runFilmGlesImpl(&viewB, &filmEx) == RAWLAB_ANALOG_OK,
                          "GLES film succeeds on ctxB after off-context trim_memory");

                    check(provider.release_gpu_device != nullptr, "provider has release_gpu_device");
                    check(rawlab::analog::glesAnalogHoldsContext(ctx) && rawlab::analog::glesAnalogHoldsContext(ctxB),
                          "GLES cache holds both contexts before release");
                    if (provider.release_gpu_device) {
                        provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_D3D11, ctxB);
                        check(rawlab::analog::glesAnalogHoldsContext(ctxB), "a release for another backend is ignored");
                        provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_GLES, ctxB);
                    }
                    check(!rawlab::analog::glesAnalogHoldsContext(ctxB), "releasing ctxB drops its cache");
                    check(rawlab::analog::glesAnalogHoldsContext(ctx), "releasing ctxB keeps ctxA's cache");
                    check(glGetError() == GL_NO_ERROR, "releasing ctxB leaves no GL error");
                    glDeleteTextures(1, &inTexB);
                    glDeleteTextures(1, &outTexB);
                    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
                    eglDestroyContext(dpy, ctxB);
                    if (surfB != EGL_NO_SURFACE) eglDestroySurface(dpy, surfB);
                    eglMakeCurrent(dpy, surf, surf, ctx);
                    check(rawlab::analog::runFilmGlesImpl(&view, &filmEx) == RAWLAB_ANALOG_OK,
                          "GLES film still succeeds on ctxA after ctxB was released and destroyed");
                }
            }

            glDeleteBuffers(1, &ssbo);
            glDeleteProgram(rbProg);
            glDeleteTextures(1, &inTex);
            glDeleteTextures(1, &outTex);
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(dpy, ctx);
            if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
        }
        if (dpy != EGL_NO_DISPLAY) eglTerminate(dpy);
    }

    if (gFailures == 0) {
        std::cout << "analog_engine_gles_parity_tests: ALL PASSED\n";
    }
    return gFailures == 0 ? 0 : 1;
}
