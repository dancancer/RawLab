#include "analog_engine.h"
#include "export_gate.h"

#if defined(__ANDROID__) && defined(RAWLAB_ANALOG_ENABLE_GLES)

#include "gpu/gles_analog_shaders.h"

#include <EGL/egl.h>
#include <GLES3/gl31.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rawlab::analog {
namespace {

struct GlTex2D {
    GLuint id = 0;
    int width = 0;
    int height = 0;
    bool owned = false;

    GlTex2D() = default;
    GlTex2D(GLuint texId, int w, int h, bool own) : id(texId), width(w), height(h), owned(own) {}
    GlTex2D(const GlTex2D&) = delete;
    GlTex2D& operator=(const GlTex2D&) = delete;
    GlTex2D(GlTex2D&& o) noexcept : id(o.id), width(o.width), height(o.height), owned(o.owned) {
        o.id = 0; o.width = 0; o.height = 0; o.owned = false;
    }
    GlTex2D& operator=(GlTex2D&& o) noexcept {
        if (this != &o) {
            reset();
            id = o.id; width = o.width; height = o.height; owned = o.owned;
            o.id = 0; o.width = 0; o.height = 0; o.owned = false;
        }
        return *this;
    }
    ~GlTex2D() { reset(); }
    void reset() {
        if (owned && id != 0u) glDeleteTextures(1, &id);
        id = 0; width = 0; height = 0; owned = false;
    }
    explicit operator bool() const noexcept { return id != 0u; }
};

bool makeGlTex2DF16(int w, int h, GlTex2D& out, bool& outOfMemory) {
    out.reset();
    outOfMemory = false;
    GLuint tex = 0;
    glGenTextures(1, &tex);
    if (!tex) return false;
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, w, h);
    const GLenum err = glGetError();
    glBindTexture(GL_TEXTURE_2D, 0);
    if (err != GL_NO_ERROR) {
        glDeleteTextures(1, &tex);
        outOfMemory = (err == GL_OUT_OF_MEMORY);
        return false;
    }
    out = GlTex2D(tex, w, h, true);
    return true;
}

bool makeGlTex2DF32(int w, int h, GlTex2D& out, int& fullResCounter, bool& outOfMemory) {
    out.reset();
    outOfMemory = false;
    GLuint tex = 0;
    glGenTextures(1, &tex);
    if (!tex) return false;
    glBindTexture(GL_TEXTURE_2D, tex);
    // GL_RGBA32F is only guaranteed filterable with GL_NEAREST on core GLES 3.1 (no OES_texture_float_linear).
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, w, h);
    const GLenum err = glGetError();
    glBindTexture(GL_TEXTURE_2D, 0);
    if (err != GL_NO_ERROR) {
        glDeleteTextures(1, &tex);
        outOfMemory = (err == GL_OUT_OF_MEMORY);
        return false;
    }
    ++fullResCounter;
    out = GlTex2D(tex, w, h, true);
    return true;
}

GLuint compileComputeProgram(const char* kernelBody) {
    const std::string src = std::string(kGlesAnalogCommonPrefix) + kernelBody;
    const char* ptr = src.c_str();
    const GLuint sh = glCreateShader(GL_COMPUTE_SHADER);
    if (!sh) return 0u;
    glShaderSource(sh, 1, &ptr, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(sh);
        return 0u;
    }
    const GLuint prog = glCreateProgram();
    if (!prog) {
        glDeleteShader(sh);
        return 0u;
    }
    glAttachShader(prog, sh);
    glLinkProgram(prog);
    glDeleteShader(sh);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return 0u;
    }
    return prog;
}

struct GlesScopeUnbind {
    ~GlesScopeUnbind() noexcept {
        glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
        glBindImageTexture(1, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F);
        for (GLuint unit = 0; unit < 7u; ++unit) {
            glActiveTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D, 0);
            glBindTexture(GL_TEXTURE_3D, 0);
        }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
        glActiveTexture(GL_TEXTURE0);
        glUseProgram(0);
    }
};

struct GlesUniformLocs {
    GLint scatterU0 = -1, scatterF0 = -1;
    GLint downsampleHDims = -1, downsampleHEdge = -1;
    GLint downsampleVDims = -1, downsampleVEdge = -1;
    GLint blurHDims = -1, blurHMirror = -1, blurHWeights = -1;
    GLint blurVDims = -1, blurVMirror = -1, blurVWeights = -1;
    GLint blur32FHDims = -1, blur32FHMirror = -1, blur32FHWeights = -1;
    GLint blur32FVDims = -1, blur32FVMirror = -1, blur32FVWeights = -1;
    GLint diffCompDims = -1, diffCompDirectW = -1;
    GLint diffCompW[4] = {-1, -1, -1, -1};
    GLint copy32FDims = -1;
    GLint filmPrepU0 = -1, filmPrepF0 = -1;
    GLint mtfBlurHU0 = -1, mtfBlurHWeights = -1;
    GLint mtfBlurVU0 = -1, mtfBlurVStrength = -1, mtfBlurVWeights = -1;
    GLint pierceCanvasU0 = -1, pierceCanvasDiv = -1, pierceCanvasF0 = -1;
    GLint halCompDims = -1, halCompRedW = -1, halCompGreenW = -1, halCompUvR = -1, halCompUvG = -1;
    GLint stockGrainU0 = -1, stockGrainU1 = -1, stockGrainHasCurves = -1;
    GLint stockGrainF0 = -1, stockGrainF1 = -1, stockGrainF2 = -1, stockGrainF3 = -1;
    GLint stockGrainF4 = -1, stockGrainF5 = -1, stockGrainCurves = -1;
    GLint dirStepDims = -1, dirStepF0 = -1;
    GLint acutanceSubDims = -1;
    GLint acutanceApplyDims = -1, acutanceApplyCfg = -1;
    GLint scanAutoWbU0 = -1, scanAutoWbRow0 = -1, scanAutoWbRow1 = -1, scanAutoWbRow2 = -1;
    GLint scanAutoWbInvHi = -1, scanAutoWbInvSh = -1, scanAutoWbBlkFloor = -1, scanAutoWbGain = -1, scanAutoWbLab = -1;
    GLint filmFinishU0 = -1, filmFinishU1 = -1, filmFinishU2 = -1, filmFinishF0 = -1;
    GLint filmFinishRow0 = -1, filmFinishRow1 = -1, filmFinishRow2 = -1;
    GLint filmFinishInvHi = -1, filmFinishInvSh = -1, filmFinishBlkFloor = -1, filmFinishGain = -1;
};

struct GlesContextResources {
    bool pendingTrim = false;
    GLint maxTexture2D = 0;
    GlesUniformLocs locs{};
    GLuint scatterProg = 0;
    GLuint downsampleHProg = 0;
    GLuint downsampleVProg = 0;
    GLuint blurHProg = 0;
    GLuint blurVProg = 0;
    GLuint blur32FHProg = 0;
    GLuint blur32FVProg = 0;
    GLuint diffCompProg = 0;
    GLuint copy32FProg = 0;
    GLuint filmPrepProg = 0;
    GLuint mtfBlurHProg = 0;
    GLuint mtfBlurVProg = 0;
    GLuint pierceCanvasProg = 0;
    GLuint halCompProg = 0;
    GLuint stockGrainProg = 0;
    GLuint dirStepProg = 0;
    GLuint acutanceSubProg = 0;
    GLuint acutanceApplyProg = 0;
    GLuint scanAutoWbProg = 0;
    GLuint filmFinishProg = 0;
    GLuint autoGainSsbo = 0;
    GLuint dummyTex2D = 0;
    GLuint dummyTex2DF32 = 0;
    GLuint dummyTex3D = 0;
    std::unordered_map<const Lut3DData*, GLuint> lutCache;
    std::unordered_map<const UvExposureTable*, GLuint> uvCache;

    void forgetHandles() noexcept {
        lutCache.clear();
        uvCache.clear();
        dummyTex2D = 0;
        dummyTex2DF32 = 0;
        dummyTex3D = 0;
        autoGainSsbo = 0;
        maxTexture2D = 0;
        locs = {};
        scatterProg = downsampleHProg = downsampleVProg = 0;
        blurHProg = blurVProg = blur32FHProg = blur32FVProg = diffCompProg = copy32FProg = 0;
        filmPrepProg = mtfBlurHProg = mtfBlurVProg = pierceCanvasProg = halCompProg = stockGrainProg = dirStepProg = 0;
        acutanceSubProg = acutanceApplyProg = scanAutoWbProg = filmFinishProg = 0;
        pendingTrim = false;
    }

    void clearLutsOnCurrentContext() noexcept {
        for (const auto& kv : lutCache) {
            if (kv.second) glDeleteTextures(1, &kv.second);
        }
        lutCache.clear();
        for (const auto& kv : uvCache) {
            if (kv.second) glDeleteTextures(1, &kv.second);
        }
        uvCache.clear();
    }

    void destroyAllOnCurrentContext() noexcept {
        clearLutsOnCurrentContext();
        if (dummyTex2D) glDeleteTextures(1, &dummyTex2D);
        if (dummyTex2DF32) glDeleteTextures(1, &dummyTex2DF32);
        if (dummyTex3D) glDeleteTextures(1, &dummyTex3D);
        if (autoGainSsbo) glDeleteBuffers(1, &autoGainSsbo);
        const GLuint progs[] = {
            scatterProg, downsampleHProg, downsampleVProg, blurHProg, blurVProg, blur32FHProg, blur32FVProg,
            diffCompProg, copy32FProg, filmPrepProg, mtfBlurHProg, mtfBlurVProg, pierceCanvasProg, halCompProg,
            stockGrainProg, dirStepProg, acutanceSubProg, acutanceApplyProg, scanAutoWbProg, filmFinishProg
        };
        for (GLuint p : progs) {
            if (p) glDeleteProgram(p);
        }
        forgetHandles();
    }

    bool compileAndInitOnCurrentContext() {
        forgetHandles();
        while (glGetError() != GL_NO_ERROR) {}
        GLint queriedMaxTex = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &queriedMaxTex);
        maxTexture2D = queriedMaxTex > 0 ? queriedMaxTex : 2048;

        scatterProg = compileComputeProgram(kGlesKernelScatter);
        downsampleHProg = compileComputeProgram(kGlesKernelDownsampleH);
        downsampleVProg = compileComputeProgram(kGlesKernelDownsampleV);
        blurHProg = compileComputeProgram(kGlesKernelBlurH);
        blurVProg = compileComputeProgram(kGlesKernelBlurV);
        blur32FHProg = compileComputeProgram(kGlesKernelBlur32FH);
        blur32FVProg = compileComputeProgram(kGlesKernelBlur32FV);
        diffCompProg = compileComputeProgram(kGlesKernelDiffComp);
        copy32FProg = compileComputeProgram(kGlesKernelCopy32F);
        filmPrepProg = compileComputeProgram(kGlesKernelFilmPrep);
        mtfBlurHProg = compileComputeProgram(kGlesKernelMtfBlurH);
        mtfBlurVProg = compileComputeProgram(kGlesKernelMtfBlurV);
        pierceCanvasProg = compileComputeProgram(kGlesKernelFilmPierceCanvas);
        halCompProg = compileComputeProgram(kGlesKernelHalationComp);
        stockGrainProg = compileComputeProgram(kGlesKernelStockGrain);
        dirStepProg = compileComputeProgram(kGlesKernelDirStep);
        acutanceSubProg = compileComputeProgram(kGlesKernelAcutanceSub);
        acutanceApplyProg = compileComputeProgram(kGlesKernelAcutanceApply);
        scanAutoWbProg = compileComputeProgram(kGlesKernelScanAutoWb);
        filmFinishProg = compileComputeProgram(kGlesKernelFilmFinish);

        if (!scatterProg || !downsampleHProg || !downsampleVProg || !blurHProg || !blurVProg ||
            !blur32FHProg || !blur32FVProg || !diffCompProg || !copy32FProg ||
            !filmPrepProg || !mtfBlurHProg || !mtfBlurVProg || !pierceCanvasProg || !halCompProg ||
            !stockGrainProg || !dirStepProg || !acutanceSubProg || !acutanceApplyProg || !scanAutoWbProg || !filmFinishProg) {
            destroyAllOnCurrentContext();
            return false;
        }

        locs.scatterU0 = glGetUniformLocation(scatterProg, "u0");
        locs.scatterF0 = glGetUniformLocation(scatterProg, "f0");
        locs.downsampleHDims = glGetUniformLocation(downsampleHProg, "dims");
        locs.downsampleHEdge = glGetUniformLocation(downsampleHProg, "edgeMode");
        locs.downsampleVDims = glGetUniformLocation(downsampleVProg, "dims");
        locs.downsampleVEdge = glGetUniformLocation(downsampleVProg, "edgeMode");
        locs.blurHDims = glGetUniformLocation(blurHProg, "dims");
        locs.blurHMirror = glGetUniformLocation(blurHProg, "mirrorGain");
        locs.blurHWeights = glGetUniformLocation(blurHProg, "weights[0]");
        locs.blurVDims = glGetUniformLocation(blurVProg, "dims");
        locs.blurVMirror = glGetUniformLocation(blurVProg, "mirrorGain");
        locs.blurVWeights = glGetUniformLocation(blurVProg, "weights[0]");
        locs.blur32FHDims = glGetUniformLocation(blur32FHProg, "dims");
        locs.blur32FHMirror = glGetUniformLocation(blur32FHProg, "mirrorGain");
        locs.blur32FHWeights = glGetUniformLocation(blur32FHProg, "weights[0]");
        locs.blur32FVDims = glGetUniformLocation(blur32FVProg, "dims");
        locs.blur32FVMirror = glGetUniformLocation(blur32FVProg, "mirrorGain");
        locs.blur32FVWeights = glGetUniformLocation(blur32FVProg, "weights[0]");
        locs.diffCompDims = glGetUniformLocation(diffCompProg, "dims");
        locs.diffCompDirectW = glGetUniformLocation(diffCompProg, "directW");
        locs.diffCompW[0] = glGetUniformLocation(diffCompProg, "w0");
        locs.diffCompW[1] = glGetUniformLocation(diffCompProg, "w1");
        locs.diffCompW[2] = glGetUniformLocation(diffCompProg, "w2");
        locs.diffCompW[3] = glGetUniformLocation(diffCompProg, "w3");
        locs.copy32FDims = glGetUniformLocation(copy32FProg, "dims");
        locs.filmPrepU0 = glGetUniformLocation(filmPrepProg, "u0");
        locs.filmPrepF0 = glGetUniformLocation(filmPrepProg, "f0");
        locs.mtfBlurHU0 = glGetUniformLocation(mtfBlurHProg, "u0");
        locs.mtfBlurHWeights = glGetUniformLocation(mtfBlurHProg, "weights[0]");
        locs.mtfBlurVU0 = glGetUniformLocation(mtfBlurVProg, "u0");
        locs.mtfBlurVStrength = glGetUniformLocation(mtfBlurVProg, "mtfStrength");
        locs.mtfBlurVWeights = glGetUniformLocation(mtfBlurVProg, "weights[0]");
        locs.pierceCanvasU0 = glGetUniformLocation(pierceCanvasProg, "u0");
        locs.pierceCanvasDiv = glGetUniformLocation(pierceCanvasProg, "canvasDiv");
        locs.pierceCanvasF0 = glGetUniformLocation(pierceCanvasProg, "f0");
        locs.halCompDims = glGetUniformLocation(halCompProg, "dims");
        locs.halCompRedW = glGetUniformLocation(halCompProg, "redW");
        locs.halCompGreenW = glGetUniformLocation(halCompProg, "greenW");
        locs.halCompUvR = glGetUniformLocation(halCompProg, "uvR[0]");
        locs.halCompUvG = glGetUniformLocation(halCompProg, "uvG[0]");
        locs.stockGrainU0 = glGetUniformLocation(stockGrainProg, "u0");
        locs.stockGrainU1 = glGetUniformLocation(stockGrainProg, "u1");
        locs.stockGrainHasCurves = glGetUniformLocation(stockGrainProg, "hasExtGrainCurves");
        locs.stockGrainF0 = glGetUniformLocation(stockGrainProg, "f0");
        locs.stockGrainF1 = glGetUniformLocation(stockGrainProg, "f1");
        locs.stockGrainF2 = glGetUniformLocation(stockGrainProg, "f2");
        locs.stockGrainF3 = glGetUniformLocation(stockGrainProg, "f3");
        locs.stockGrainF4 = glGetUniformLocation(stockGrainProg, "f4");
        locs.stockGrainF5 = glGetUniformLocation(stockGrainProg, "f5");
        locs.stockGrainCurves = glGetUniformLocation(stockGrainProg, "grainCurves[0]");
        locs.dirStepDims = glGetUniformLocation(dirStepProg, "dims");
        locs.dirStepF0 = glGetUniformLocation(dirStepProg, "f0");
        locs.acutanceSubDims = glGetUniformLocation(acutanceSubProg, "dims");
        locs.acutanceApplyDims = glGetUniformLocation(acutanceApplyProg, "dims");
        locs.acutanceApplyCfg = glGetUniformLocation(acutanceApplyProg, "cfg");
        locs.scanAutoWbU0 = glGetUniformLocation(scanAutoWbProg, "u0");
        locs.scanAutoWbRow0 = glGetUniformLocation(scanAutoWbProg, "scanRow0");
        locs.scanAutoWbRow1 = glGetUniformLocation(scanAutoWbProg, "scanRow1");
        locs.scanAutoWbRow2 = glGetUniformLocation(scanAutoWbProg, "scanRow2");
        locs.scanAutoWbInvHi = glGetUniformLocation(scanAutoWbProg, "invGammaHi_pad");
        locs.scanAutoWbInvSh = glGetUniformLocation(scanAutoWbProg, "invGammaSh_pad");
        locs.scanAutoWbBlkFloor = glGetUniformLocation(scanAutoWbProg, "blackFloor_pad");
        locs.scanAutoWbGain = glGetUniformLocation(scanAutoWbProg, "scanGain_pad");
        locs.scanAutoWbLab = glGetUniformLocation(scanAutoWbProg, "labParams");
        locs.filmFinishU0 = glGetUniformLocation(filmFinishProg, "u0");
        locs.filmFinishU1 = glGetUniformLocation(filmFinishProg, "u1");
        locs.filmFinishU2 = glGetUniformLocation(filmFinishProg, "u2");
        locs.filmFinishF0 = glGetUniformLocation(filmFinishProg, "f0");
        locs.filmFinishRow0 = glGetUniformLocation(filmFinishProg, "scanRow0");
        locs.filmFinishRow1 = glGetUniformLocation(filmFinishProg, "scanRow1");
        locs.filmFinishRow2 = glGetUniformLocation(filmFinishProg, "scanRow2");
        locs.filmFinishInvHi = glGetUniformLocation(filmFinishProg, "invGammaHi_pad");
        locs.filmFinishInvSh = glGetUniformLocation(filmFinishProg, "invGammaSh_pad");
        locs.filmFinishBlkFloor = glGetUniformLocation(filmFinishProg, "blackFloor_pad");
        locs.filmFinishGain = glGetUniformLocation(filmFinishProg, "scanGain_pad");

        const float initGain[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        glGenBuffers(1, &autoGainSsbo);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, autoGainSsbo);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(initGain), initGain, GL_DYNAMIC_COPY);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);

        const uint16_t zeroHalf4[4] = {0, 0, 0, 0x3C00u};
        glGenTextures(1, &dummyTex2D);
        glBindTexture(GL_TEXTURE_2D, dummyTex2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, 1, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_HALF_FLOAT, zeroHalf4);
        glBindTexture(GL_TEXTURE_2D, 0);

        const float oneFloat4[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        glGenTextures(1, &dummyTex2DF32);
        glBindTexture(GL_TEXTURE_2D, dummyTex2DF32);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 1, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, oneFloat4);
        glBindTexture(GL_TEXTURE_2D, 0);

        glGenTextures(1, &dummyTex3D);
        glBindTexture(GL_TEXTURE_3D, dummyTex3D);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA16F, 1, 1, 1);
        glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_HALF_FLOAT, zeroHalf4);
        glBindTexture(GL_TEXTURE_3D, 0);

        if (glGetError() != GL_NO_ERROR) {
            destroyAllOnCurrentContext();
            return false;
        }
        return true;
    }

    bool isAliveOnCurrentContext() const noexcept {
        return filmFinishProg != 0u &&
               glIsProgram(filmFinishProg) == GL_TRUE &&
               glGetUniformLocation(filmFinishProg, "rec709Lut") >= 0;
    }

    GLuint getOrUploadUvTable(const UvExposureTable* table) {
        if (!table || table->gridN < 8 || table->rgb.size() < static_cast<size_t>(table->gridN) * table->gridN * 3u) {
            return dummyTex2DF32;
        }
        auto it = uvCache.find(table);
        if (it != uvCache.end()) return it->second;

        const int n = table->gridN;
        const size_t pxCount = static_cast<size_t>(n) * static_cast<size_t>(n);
        std::vector<float> rgba32(pxCount * 4u, 1.0f);
        for (size_t i = 0; i < pxCount; ++i) {
            rgba32[i * 4u + 0u] = table->rgb[i * 3u + 0u];
            rgba32[i * 4u + 1u] = table->rgb[i * 3u + 1u];
            rgba32[i * 4u + 2u] = table->rgb[i * 3u + 2u];
        }
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        GLint prevUnpackAlignment = 4;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpackAlignment);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, n, n);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, n, n, GL_RGBA, GL_FLOAT, rgba32.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpackAlignment);
        const GLenum err = glGetError();
        glBindTexture(GL_TEXTURE_2D, 0);
        if (err != GL_NO_ERROR) {
            glDeleteTextures(1, &tex);
            return 0u;
        }
        uvCache[table] = tex;
        return tex;
    }

    GLuint getOrUploadLut3D(const Lut3DData* lut) {
        if (!lut || lut->size <= 0) return dummyTex3D;
        auto it = lutCache.find(lut);
        if (it != lutCache.end()) return it->second;

        const int n = lut->size;
        const size_t voxCount = static_cast<size_t>(n) * n * n;
        std::vector<uint16_t> rgba16(voxCount * 4u);
        for (size_t i = 0; i < voxCount; ++i) {
            rgba16[i * 4 + 0] = floatToHalf(lut->rgb[i * 3 + 0]);
            rgba16[i * 4 + 1] = floatToHalf(lut->rgb[i * 3 + 1]);
            rgba16[i * 4 + 2] = floatToHalf(lut->rgb[i * 3 + 2]);
            rgba16[i * 4 + 3] = 0x3C00u;
        }
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_3D, tex);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        GLint prevUnpackAlignment = 4;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpackAlignment);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA16F, n, n, n);
        glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, n, n, n, GL_RGBA, GL_HALF_FLOAT, rgba16.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpackAlignment);
        const GLenum err = glGetError();
        glBindTexture(GL_TEXTURE_3D, 0);
        if (err != GL_NO_ERROR) {
            glDeleteTextures(1, &tex);
            return 0u;
        }
        lutCache[lut] = tex;
        return tex;
    }
};

struct GlesAnalogState {
    std::mutex mutex;
    std::unordered_map<EGLContext, GlesContextResources> contexts;

    GlesContextResources* ensureReadyLocked(EGLContext curCtx) {
        if (curCtx == EGL_NO_CONTEXT) return nullptr;
        auto& res = contexts[curCtx];
        if (res.isAliveOnCurrentContext()) {
            if (res.pendingTrim) {
                res.clearLutsOnCurrentContext();
                res.pendingTrim = false;
            }
            return &res;
        }
        // New EGLContext or address reused after destruction: compile shaders for this context
        // without invalidating other concurrently alive EGLContexts (e.g. preview vs batch worker).
        if (!res.compileAndInitOnCurrentContext()) {
            contexts.erase(curCtx);
            return nullptr;
        }
        return &res;
    }
};

GlesAnalogState& glesState() {
    static auto* s = new GlesAnalogState();
    return *s;
}

inline void dispatch2D(int w, int h) noexcept {
    glDispatchCompute(static_cast<GLuint>((w + 15) / 16), static_cast<GLuint>((h + 15) / 16), 1u);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
}

inline void bindTex2D(GLuint unit, GLuint tex) noexcept {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tex);
}

inline void bindTex3D(GLuint unit, GLuint tex) noexcept {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_3D, tex);
}

bool buildDownsampleMips(
    GlesContextResources& res,
    GLuint baseTex,
    int baseW,
    int baseH,
    int maxLevels,
    EdgeMode edge,
    std::vector<GlTex2D>& outMips,
    bool& outOfMemory
) {
    outMips.clear();
    outMips.emplace_back(baseTex, baseW, baseH, false);
    for (int level = 1; level < maxLevels; ++level) {
        const GlTex2D& prev = outMips.back();
        const int sw = prev.width;
        const int sh = prev.height;
        if (sw <= 2 && sh <= 2) break;
        const int dw = std::max(1, (sw + 1) / 2);
        const int dh = std::max(1, (sh + 1) / 2);

        GlTex2D tmp, dst;
        if (!makeGlTex2DF16(dw, sh, tmp, outOfMemory) || !makeGlTex2DF16(dw, dh, dst, outOfMemory)) {
            return false;
        }

        glUseProgram(res.downsampleHProg);
        bindTex2D(0, prev.id);
        glBindImageTexture(0, tmp.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glUniform4i(res.locs.downsampleHDims, sw, sh, dw, dh);
        glUniform1ui(res.locs.downsampleHEdge, static_cast<GLuint>(edge));
        dispatch2D(dw, sh);

        glUseProgram(res.downsampleVProg);
        bindTex2D(0, tmp.id);
        glBindImageTexture(0, dst.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glUniform4i(res.locs.downsampleVDims, sw, sh, dw, dh);
        glUniform1ui(res.locs.downsampleVEdge, static_cast<GLuint>(edge));
        dispatch2D(dw, dh);

        outMips.push_back(std::move(dst));
    }
    return true;
}

bool runSeparableBlur(
    GlesContextResources& res,
    const GlTex2D& srcTex,
    float sigma,
    EdgeMode edge,
    GlTex2D& outTex,
    bool& outOfMemory,
    float edgeGain = 1.0f
) {
    outTex.reset();
    if (sigma < 0.2f) {
        outTex = GlTex2D(srcTex.id, srcTex.width, srcTex.height, false);
        return true;
    }
    GlTex2D tmp;
    if (!makeGlTex2DF16(srcTex.width, srcTex.height, tmp, outOfMemory) ||
        !makeGlTex2DF16(srcTex.width, srcTex.height, outTex, outOfMemory)) {
        return false;
    }

    const int rad = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 64);
    const float mirrorGain = (edge == EdgeMode::Mirrored) ? std::max(0.0f, edgeGain) : 1.0f;
    float weights[65]{};
    const float inv2s2 = 0.5f / (sigma * sigma);
    double sum = 1.0;
    weights[0] = 1.0f;
    for (int d = 1; d <= rad; ++d) {
        const float k = std::exp(-static_cast<float>(d * d) * inv2s2);
        weights[d] = k;
        sum += 2.0 * k;
    }
    const float invSum = 1.0f / static_cast<float>(std::max(sum, 1e-8));
    for (int d = 0; d <= rad; ++d) weights[d] *= invSum;

    glUseProgram(res.blurHProg);
    bindTex2D(0, srcTex.id);
    glBindImageTexture(0, tmp.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glUniform4i(res.locs.blurHDims, srcTex.width, srcTex.height, rad, static_cast<GLint>(edge));
    glUniform1f(res.locs.blurHMirror, mirrorGain);
    glUniform1fv(res.locs.blurHWeights, rad + 1, weights);
    dispatch2D(srcTex.width, srcTex.height);

    glUseProgram(res.blurVProg);
    bindTex2D(0, tmp.id);
    glBindImageTexture(0, outTex.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glUniform4i(res.locs.blurVDims, srcTex.width, srcTex.height, rad, static_cast<GLint>(edge));
    glUniform1f(res.locs.blurVMirror, mirrorGain);
    glUniform1fv(res.locs.blurVWeights, rad + 1, weights);
    dispatch2D(srcTex.width, srcTex.height);
    return true;
}

bool runDownsampleOnce(
    GlesContextResources& res,
    const GlTex2D& src,
    const GlTex2D& dstHalf,
    EdgeMode edge,
    bool& outOfMemory
) {
    const int sw = src.width;
    const int sh = src.height;
    const int dw = dstHalf.width;
    const int dh = dstHalf.height;
    GlTex2D tmp;
    if (!makeGlTex2DF16(dw, sh, tmp, outOfMemory)) return false;

    glUseProgram(res.downsampleHProg);
    bindTex2D(0, src.id);
    glBindImageTexture(0, tmp.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glUniform4i(res.locs.downsampleHDims, sw, sh, dw, dh);
    glUniform1ui(res.locs.downsampleHEdge, static_cast<GLuint>(edge));
    dispatch2D(dw, sh);

    glUseProgram(res.downsampleVProg);
    bindTex2D(0, tmp.id);
    glBindImageTexture(0, dstHalf.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glUniform4i(res.locs.downsampleVDims, sw, sh, dw, dh);
    glUniform1ui(res.locs.downsampleVEdge, static_cast<GLuint>(edge));
    dispatch2D(dw, dh);
    return true;
}

void buildGaussianWeights(float sigma, int& outRad, float outWeights[65]) noexcept {
    const int rad = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 64);
    const float inv2s2 = 0.5f / (sigma * sigma);
    double sum = 1.0;
    outWeights[0] = 1.0f;
    for (int d = 1; d <= rad; ++d) {
        const float k = std::exp(-static_cast<float>(d * d) * inv2s2);
        outWeights[d] = k;
        sum += 2.0 * k;
    }
    const float invSum = 1.0f / static_cast<float>(std::max(sum, 1e-8));
    for (int d = 0; d <= rad; ++d) outWeights[d] *= invSum;
    outRad = rad;
}

void runSeparableBlurF16WithScratch(
    GlesContextResources& res,
    const GlTex2D& src,
    const GlTex2D& tmp,
    const GlTex2D& dst,
    float sigma,
    EdgeMode edge,
    float edgeGain = 1.0f
) {
    if (sigma < 0.2f) return;
    int rad = 1;
    float weights[65]{};
    buildGaussianWeights(sigma, rad, weights);
    const float mirrorGain = (edge == EdgeMode::Mirrored) ? std::max(0.0f, edgeGain) : 1.0f;

    glUseProgram(res.blurHProg);
    bindTex2D(0, src.id);
    glBindImageTexture(0, tmp.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glUniform4i(res.locs.blurHDims, src.width, src.height, rad, static_cast<GLint>(edge));
    glUniform1f(res.locs.blurHMirror, mirrorGain);
    glUniform1fv(res.locs.blurHWeights, rad + 1, weights);
    dispatch2D(src.width, src.height);

    glUseProgram(res.blurVProg);
    bindTex2D(0, tmp.id);
    glBindImageTexture(0, dst.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glUniform4i(res.locs.blurVDims, src.width, src.height, rad, static_cast<GLint>(edge));
    glUniform1f(res.locs.blurVMirror, mirrorGain);
    glUniform1fv(res.locs.blurVWeights, rad + 1, weights);
    dispatch2D(src.width, src.height);
}

void runSeparableBlurF32WithScratch(
    GlesContextResources& res,
    const GlTex2D& src,
    const GlTex2D& tmp,
    const GlTex2D& dst,
    float sigma,
    EdgeMode edge,
    float edgeGain = 1.0f
) {
    if (sigma < 0.2f) {
        if (src.id != dst.id) {
            glUseProgram(res.copy32FProg);
            bindTex2D(0, src.id);
            glBindImageTexture(0, dst.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
            glUniform2ui(res.locs.copy32FDims, static_cast<GLuint>(src.width), static_cast<GLuint>(src.height));
            dispatch2D(src.width, src.height);
        }
        return;
    }
    int rad = 1;
    float weights[65]{};
    buildGaussianWeights(sigma, rad, weights);
    const float mirrorGain = (edge == EdgeMode::Mirrored) ? std::max(0.0f, edgeGain) : 1.0f;

    glUseProgram(res.blur32FHProg);
    bindTex2D(0, src.id);
    glBindImageTexture(0, tmp.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glUniform4i(res.locs.blur32FHDims, src.width, src.height, rad, static_cast<GLint>(edge));
    glUniform1f(res.locs.blur32FHMirror, mirrorGain);
    glUniform1fv(res.locs.blur32FHWeights, rad + 1, weights);
    dispatch2D(src.width, src.height);

    glUseProgram(res.blur32FVProg);
    bindTex2D(0, tmp.id);
    glBindImageTexture(0, dst.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glUniform4i(res.locs.blur32FVDims, src.width, src.height, rad, static_cast<GLint>(edge));
    glUniform1f(res.locs.blur32FVMirror, mirrorGain);
    glUniform1fv(res.locs.blur32FVWeights, rad + 1, weights);
    dispatch2D(src.width, src.height);
}

void buildMtfWeights(const float sigmaPx[3], int& outRad, float outWeights[17 * 4]) noexcept {
    const float maxSigma = std::max({sigmaPx[0], sigmaPx[1], sigmaPx[2]});
    const int rad = std::clamp(static_cast<int>(std::ceil(3.5f * maxSigma)), 1, 16);
    std::memset(outWeights, 0, sizeof(float) * 17 * 4);
    for (int ch = 0; ch < 3; ++ch) {
        const float s = sigmaPx[ch];
        if (s < 0.08f) {
            outWeights[ch] = 1.0f;
            continue;
        }
        double sum = 1.0;
        outWeights[ch] = 1.0f;
        for (int d = 1; d <= rad; ++d) {
            const float w = std::exp(-static_cast<float>(d) / s);
            outWeights[d * 4 + ch] = w;
            sum += 2.0 * w;
        }
        const float inv = 1.0f / static_cast<float>(std::max(sum, 1e-8));
        for (int d = 0; d <= rad; ++d) outWeights[d * 4 + ch] *= inv;
    }
    outRad = rad;
}

} // namespace

int32_t runDiffusionGlesImpl(
    const rawlab_analog_gles_view_v1* view,
    const rawlab_analog_diffusion_exec_v1* exec
) {
    if (!view || view->struct_size != sizeof(rawlab_analog_gles_view_v1) ||
        view->linear_in_tex == 0u || view->width <= 0 || view->height <= 0 ||
        !exec || exec->struct_size != sizeof(rawlab_analog_diffusion_exec_v1) || !exec->params_json) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;

    ParsedDiffusionParams p{};
    if (!parseDiffusionParams(*exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled || p.intensity <= 1e-5f) return RAWLAB_ANALOG_OK;

    const DiffusionRecord* rec = store->findDiffusion(p.family, p.preset);
    if (!rec) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const int32_t gate = checkDiffusionExport(exec->purpose, *rec);
    if (gate != RAWLAB_ANALOG_OK) return gate;

    const EGLContext curCtx = eglGetCurrentContext();
    auto& st = glesState();
    std::lock_guard<std::mutex> lock(st.mutex);
    GlesContextResources* resPtr = st.ensureReadyLocked(curCtx);
    if (!resPtr) return RAWLAB_ANALOG_UNAVAILABLE;
    GlesContextResources& res = *resPtr;
    while (glGetError() != GL_NO_ERROR) {}
    if (view->width > res.maxTexture2D || view->height > res.maxTexture2D) {
        return RAWLAB_ANALOG_UNAVAILABLE;
    }
    GlesScopeUnbind scopeUnbind;

    const int w = view->width;
    const int h = view->height;
    // A viewport render scales the PSF from the full frame, not from the (padded) viewport.
    const ViewFrame frame = viewFrame(*view);
    const float sigmaFactor = diffusionSigmaFactor(std::max(frame.frameWidth, frame.frameHeight), p.focalMm);

    struct ScalePlan {
        int level = 0;
        float effSigma = 0.0f;
        std::array<float, 3> weight{};
    };
    std::vector<ScalePlan> plan;
    std::array<float, 3> totalWeight{0.0f, 0.0f, 0.0f};
    int maxLevelNeeded = 0;

    std::vector<std::pair<int, int>> mipDims;
    mipDims.emplace_back(w, h);
    for (int lv = 1; lv < 7; ++lv) {
        if (mipDims.back().first <= 2 && mipDims.back().second <= 2) break;
        mipDims.emplace_back(std::max(1, (mipDims.back().first + 1) / 2),
                             std::max(1, (mipDims.back().second + 1) / 2));
    }

    for (uint32_t k = 0; k < rec->scaleCount && k < 4u; ++k) {
        const float sigmaPx = rec->sigma[k] * sigmaFactor;
        const float wMax = std::max({rec->weight[k][0], rec->weight[k][1], rec->weight[k][2]});
        if (sigmaPx <= 0.05f || wMax <= 1e-6f) continue;

        int level = 0;
        while (level + 1 < static_cast<int>(mipDims.size()) &&
               (sigmaPx / static_cast<float>(1 << level)) > 4.0f) {
            ++level;
        }
        const float mipScale = static_cast<float>(mipDims[level].first) / static_cast<float>(w);
        const float levelSigma = sigmaPx * mipScale;
        const float preVar = level > 0 ? (0.42f * static_cast<float>(level)) : 0.0f;
        const float effSigma = std::sqrt(std::max(0.04f, levelSigma * levelSigma - preVar));

        ScalePlan sp{};
        sp.level = level;
        sp.effSigma = effSigma;
        for (int c = 0; c < 3; ++c) {
            sp.weight[c] = rec->weight[k][c] * p.intensity;
            totalWeight[c] += sp.weight[c];
        }
        maxLevelNeeded = std::max(maxLevelNeeded, level);
        plan.push_back(sp);
    }
    if (plan.empty()) return RAWLAB_ANALOG_OK;

    std::array<float, 3> normScale{1.0f, 1.0f, 1.0f};
    for (int c = 0; c < 3; ++c) {
        if (totalWeight[c] > 0.90f) {
            normScale[c] = 0.90f / totalWeight[c];
            totalWeight[c] = 0.90f;
        }
    }
    for (auto& sp : plan) {
        for (int c = 0; c < 3; ++c) sp.weight[c] *= normScale[c];
    }

    bool oom = false;
    GlTex2D scatterBase;
    if (!makeGlTex2DF16(w, h, scatterBase, oom)) {
        return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
    }

    // Pass 1: highlight scatter source
    glUseProgram(res.scatterProg);
    bindTex2D(0, view->linear_in_tex);
    glBindImageTexture(0, scatterBase.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glUniform4ui(res.locs.scatterU0,
        static_cast<GLuint>(w), static_cast<GLuint>(h),
        p.recoveryEnabled ? 1u : 0u,
        static_cast<GLuint>(std::clamp(static_cast<int>(std::lround(p.recoveryRadius)), 2, 24)));
    glUniform4f(res.locs.scatterF0,
        std::clamp(p.recoverySaturation, 0.0f, 3.0f),
        p.clipStart,
        p.boostStops,
        std::exp2(std::clamp(p.boostStops, 0.0f, 4.0f)));
    dispatch2D(w, h);

    // Pass 2: mip pyramid
    std::vector<GlTex2D> mips;
    if (!buildDownsampleMips(res, scatterBase.id, w, h, maxLevelNeeded + 1, p.edgeMode, mips, oom)) {
        return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
    }

    // Pass 3: per-scale separable blur
    std::array<GlTex2D, 4> scaleTex;
    uint32_t sameSizeMask = 0u;
    for (size_t k = 0; k < plan.size(); ++k) {
        if (!runSeparableBlur(res, mips[static_cast<size_t>(plan[k].level)],
                              plan[k].effSigma, p.edgeMode, scaleTex[k], oom, p.edgeGain)) {
            return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
        }
        if (scaleTex[k].width == w && scaleTex[k].height == h) sameSizeMask |= (1u << k);
    }

    // Pass 4: energy-conserving composite (GLES 3.1 forbids read/write rgba32f image2D,
    // so read directTex via sampler2D, write to a temporary rgba32f texture, then copy back).
    GlTex2D compTmp;
    {
        GLuint id = 0;
        glGenTextures(1, &id);
        if (id == 0) {
            oom = true;
            return RAWLAB_ANALOG_OUT_OF_MEMORY;
        }
        glBindTexture(GL_TEXTURE_2D, id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, w, h);
        glBindTexture(GL_TEXTURE_2D, 0);
        const GLenum err = glGetError();
        if (err != GL_NO_ERROR) {
            glDeleteTextures(1, &id);
            if (err == GL_OUT_OF_MEMORY) oom = true;
            return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
        }
        compTmp = GlTex2D(id, w, h, true);
    }

    glUseProgram(res.diffCompProg);
    for (int k = 0; k < 4; ++k) {
        bindTex2D(static_cast<GLuint>(k), scaleTex[k] ? scaleTex[k].id : res.dummyTex2D);
    }
    bindTex2D(4, view->linear_in_tex);
    glBindImageTexture(0, compTmp.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glUniform4ui(res.locs.diffCompDims,
        static_cast<GLuint>(w), static_cast<GLuint>(h),
        static_cast<GLuint>(plan.size()), sameSizeMask);
    glUniform3f(res.locs.diffCompDirectW,
        1.0f - totalWeight[0], 1.0f - totalWeight[1], 1.0f - totalWeight[2]);
    for (int k = 0; k < 4; ++k) {
        if (static_cast<size_t>(k) < plan.size()) {
            glUniform3f(res.locs.diffCompW[k],
                plan[k].weight[0], plan[k].weight[1], plan[k].weight[2]);
        } else {
            glUniform3f(res.locs.diffCompW[k], 0.0f, 0.0f, 0.0f);
        }
    }
    dispatch2D(w, h);

    // Copy composited linear RGB back into view->linear_in_tex
    glUseProgram(res.copy32FProg);
    bindTex2D(0, compTmp.id);
    glBindImageTexture(0, view->linear_in_tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glUniform2ui(res.locs.copy32FDims,
        static_cast<GLuint>(w), static_cast<GLuint>(h));
    dispatch2D(w, h);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
    return (glGetError() == GL_NO_ERROR) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
}

int32_t runFilmGlesImpl(
    const rawlab_analog_gles_view_v1* view,
    const rawlab_analog_film_exec_v1* exec
) {
    if (!view || view->struct_size != sizeof(rawlab_analog_gles_view_v1) ||
        view->linear_in_tex == 0u || view->output_tex == 0u ||
        view->linear_in_tex == view->output_tex ||
        view->width <= 0 || view->height <= 0 ||
        !exec || exec->struct_size < RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE || !exec->params_json) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;

    ParsedFilmParams p{};
    if (!parseFilmParams(*exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled) {
        const EGLContext curCtx = eglGetCurrentContext();
        auto& st = glesState();
        std::lock_guard<std::mutex> lock(st.mutex);
        GlesContextResources* resPtr = st.ensureReadyLocked(curCtx);
        if (!resPtr) return RAWLAB_ANALOG_UNAVAILABLE;
        GlesContextResources& res = *resPtr;
        while (glGetError() != GL_NO_ERROR) {}
        if (view->width > res.maxTexture2D || view->height > res.maxTexture2D) {
            return RAWLAB_ANALOG_UNAVAILABLE;
        }
        GlesScopeUnbind scopeUnbind;
        glUseProgram(res.filmFinishProg);
        bindTex2D(0, view->linear_in_tex);
        bindTex2D(1, res.dummyTex2D);
        for (GLuint unit = 2; unit <= 6; ++unit) bindTex3D(unit, res.dummyTex3D);
        glBindImageTexture(0, view->output_tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, res.autoGainSsbo);
        glUniform4ui(res.locs.filmFinishU0, static_cast<GLuint>(view->width), static_cast<GLuint>(view->height), 0u, 0u);
        glUniform4ui(res.locs.filmFinishU1, 0u, 0u, exec->is_display_input ? 1u : 0u, 0u);
        glUniform4ui(res.locs.filmFinishU2, 0u, 0u, 0u, 0u);
        glUniform4f(res.locs.filmFinishF0, 0.0f, 0.0f, 0.0f, 0.0f);
        dispatch2D(view->width, view->height);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
        return (glGetError() == GL_NO_ERROR) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
    }

    const StockEntry* stock = store->findStock(p.stockName);
    if (!stock || stock->lutIndex >= store->stockLuts.size()) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const int32_t gate = checkFilmExport(exec->purpose, *stock, p.usesProAdvanced());
    if (gate != RAWLAB_ANALOG_OK) return gate;

    const Lut3DData& stockLut = store->stockLuts[stock->lutIndex];
    const bool useNegScan = (p.outputMode == FilmOutputMode::NegativeScan);
    const Lut3DData* printLut = nullptr;
    if (!useNegScan && p.printName != "none") {
        const std::string resolvedPrint = (p.printName == "auto" || p.printName.empty())
            ? stock->defaultPrint : p.printName;
        printLut = store->findPrint(resolvedPrint);
        if (!printLut) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    const bool isV4 = store->filmPackVersion >= 4u;
    const Lut3DData* vibLut = (!isV4 && p.labVibrance != 0.0f) ? store->findLab(p.labVibrance > 0.0f ? "vibrance" : "devibrance") : nullptr;
    const Lut3DData* denLut = (!isV4 && p.labDensity != 0.0f) ? store->findLab(p.labDensity > 0.0f ? "density_add_V2" : "density_subtract") : nullptr;
    const Lut3DData* sepLut = (!isV4 && p.labSeparation != 0.0f) ? store->findLab(p.labSeparation > 0.0f ? "separation_add" : "separation_subtract") : nullptr;

    const EGLContext curCtx = eglGetCurrentContext();
    auto& st = glesState();
    std::lock_guard<std::mutex> lock(st.mutex);
    GlesContextResources* resPtr = st.ensureReadyLocked(curCtx);
    if (!resPtr) return RAWLAB_ANALOG_UNAVAILABLE;
    GlesContextResources& res = *resPtr;
    while (glGetError() != GL_NO_ERROR) {}
    if (view->width > res.maxTexture2D || view->height > res.maxTexture2D) {
        return RAWLAB_ANALOG_UNAVAILABLE;
    }
    GlesScopeUnbind scopeUnbind;

    const GLuint stockTex = res.getOrUploadLut3D(&stockLut);
    const GLuint c2cTex = (!isV4 && stock->useCctToCineon) ? res.getOrUploadLut3D(&store->cctToCineon) : res.dummyTex3D;
    const GLuint vibTex = vibLut ? res.getOrUploadLut3D(vibLut) : res.dummyTex3D;
    const GLuint denTex = denLut ? res.getOrUploadLut3D(denLut) : res.dummyTex3D;
    const GLuint sepTex = sepLut ? res.getOrUploadLut3D(sepLut) : res.dummyTex3D;
    const GLuint printTex = printLut ? res.getOrUploadLut3D(printLut) : res.dummyTex3D;
    const GLuint rec709Tex = (!isV4 && printLut) ? res.getOrUploadLut3D(&store->colorspaceRec709) : res.dummyTex3D;
    if (!stockTex || !c2cTex || !vibTex || !denTex || !sepTex || !printTex || !rec709Tex) {
        return RAWLAB_ANALOG_OUT_OF_MEMORY;
    }

    const int w = view->width;
    const int h = view->height;
    const int fullW = view->full_width > 0 ? view->full_width : w;
    const int fullH = view->full_height > 0 ? view->full_height : h;
    const ViewFrame frame = viewFrame(*view);
    const float renderShort = std::min(frame.frameWidth, frame.frameHeight);
    const float frameMaxPx = std::max(frame.frameWidth, frame.frameHeight);
    const StockExtData* stockExt = store->findStockExt(*stock);
    const FilmSpatialGrainParams sp = buildFilmSpatialGrainParams(*store, *stock, stockExt, p, renderShort);
    const UvExposureTable* uvTable = sp.hasUvTable ? &store->uvTables[sp.uvTableIndex] : nullptr;
    const GLuint uvTex = res.getOrUploadUvTable(uvTable);
    if (!uvTex) return RAWLAB_ANALOG_OUT_OF_MEMORY;

    const bool runAcutance = p.acutanceEnabled && p.acutanceAmount > 1e-4f;
    const bool needThirdTex = sp.mtfActive || sp.halActive || sp.dirActive || runAcutance;

    // Strictly bounded <= 3 full-size float4 (RGBA32F) intermediate textures.
    bool oom = false;
    int fullResTexCount = 0;
    GlTex2D texA, texB, texC;
    if (!makeGlTex2DF32(w, h, texA, fullResTexCount, oom) ||
        !makeGlTex2DF32(w, h, texB, fullResTexCount, oom) ||
        (needThirdTex && !makeGlTex2DF32(w, h, texC, fullResTexCount, oom)) ||
        fullResTexCount > 3) {
        return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
    }
    lastFilmFullResTexCountStorage().store(fullResTexCount, std::memory_order_relaxed);
    lastHalationCanvasMaxDimStorage().store(0, std::memory_order_relaxed);

    const int halfW = std::max(1, (w + 1) / 2);
    const int halfH = std::max(1, (h + 1) / 2);
    const bool needHalfScratch = sp.dirActive || (runAcutance && p.acutanceRinging > 1e-4f);
    GlTex2D half0, half1;
    if (needHalfScratch && (!makeGlTex2DF16(halfW, halfH, half0, oom) ||
                            !makeGlTex2DF16(halfW, halfH, half1, oom))) {
        return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
    }

    // Pass 1: exposure prep (192x192 u'v' spectral table + D65 neutral anchor + RAW shooting WB) -> texA
    glUseProgram(res.filmPrepProg);
    bindTex2D(0, view->linear_in_tex);
    bindTex2D(1, uvTex);
    glBindImageTexture(0, texA.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glUniform4ui(res.locs.filmPrepU0,
        static_cast<GLuint>(w), static_cast<GLuint>(h),
        sp.hasUvTable ? 1u : 0u, uvTable ? static_cast<GLuint>(uvTable->gridN) : 0u);
    glUniform4f(res.locs.filmPrepF0,
        sp.expScale, sp.rawWbGain[0], sp.rawWbGain[1], sp.rawWbGain[2]);
    dispatch2D(w, h);

    // Pass 1B: per-layer exponential optical MTF (texA -> texC -> texB, swap texA<->texB)
    if (sp.mtfActive) {
        int rad = 1;
        float weights[17 * 4]{};
        buildMtfWeights(sp.mtfSigmaPx, rad, weights);

        glUseProgram(res.mtfBlurHProg);
        bindTex2D(0, texA.id);
        glBindImageTexture(0, texC.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glUniform4ui(res.locs.mtfBlurHU0,
            static_cast<GLuint>(w), static_cast<GLuint>(h), static_cast<GLuint>(rad), 0u);
        glUniform4fv(res.locs.mtfBlurHWeights, rad + 1, weights);
        dispatch2D(w, h);

        glUseProgram(res.mtfBlurVProg);
        bindTex2D(0, texC.id);
        bindTex2D(1, texA.id);
        glBindImageTexture(0, texB.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glUniform4ui(res.locs.mtfBlurVU0,
            static_cast<GLuint>(w), static_cast<GLuint>(h), static_cast<GLuint>(rad), 0u);
        glUniform1f(res.locs.mtfBlurVStrength, sp.mtfStrength);
        glUniform4fv(res.locs.mtfBlurVWeights, rad + 1, weights);
        dispatch2D(w, h);

        std::swap(texA, texB);
    }

    // Pass 2: scene-linear multi-scale halation on <=2048px unified spatial canvas (texA -> canvasTex -> texC, swap texA<->texC)
    if (sp.halActive) {
        const int div = halationCanvasDivisor(frameMaxPx, w, h);
        const int cw = (w + div - 1) / div;
        const int ch = (h + div - 1) / div;
        lastHalationCanvasMaxDimStorage().store(std::max(cw, ch), std::memory_order_relaxed);
        GlTex2D canvasTex;
        if (!makeGlTex2DF16(cw, ch, canvasTex, oom)) {
            return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
        }
        const float halThreshold = 0.18f * std::exp2(p.halThresholdEv);
        glUseProgram(res.pierceCanvasProg);
        bindTex2D(0, texA.id);
        glBindImageTexture(0, canvasTex.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        glUniform4ui(res.locs.pierceCanvasU0,
            static_cast<GLuint>(w), static_cast<GLuint>(h), static_cast<GLuint>(cw), static_cast<GLuint>(ch));
        glUniform1ui(res.locs.pierceCanvasDiv, static_cast<GLuint>(div));
        glUniform4f(res.locs.pierceCanvasF0, halThreshold, 0.5f * halThreshold, 0.0f, 0.0f);
        dispatch2D(cw, ch);

        std::vector<GlTex2D> canvasMips;
        if (!buildDownsampleMips(res, canvasTex.id, cw, ch, 6, EdgeMode::Repeated, canvasMips, oom)) {
            return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
        }
        const float boxVarFull = (div > 1) ? static_cast<float>(div * div - 1) / 12.0f : 0.0f;

        auto blurHalScale = [&](float sigmaPx, GlTex2D& dst, float outUvSB[4]) -> bool {
            int level = 0;
            while (level + 1 < static_cast<int>(canvasMips.size()) &&
                   (sigmaPx / static_cast<float>(div << level)) > 4.0f) {
                ++level;
            }
            const float mipScale = 1.0f / static_cast<float>(div << level);
            const float scaledSigma = sigmaPx * mipScale;
            const float effSigma = std::sqrt(std::max(0.16f, scaledSigma * scaledSigma - boxVarFull * mipScale * mipScale));
            const GlTex2D& srcMip = canvasMips[static_cast<size_t>(level)];
            halationMipUvTransform(div, level, srcMip.width, srcMip.height, outUvSB);
            return runSeparableBlur(res, srcMip, effSigma, EdgeMode::Repeated, dst, oom);
        };

        std::array<GlTex2D, 3> redTex, greenTex;
        float uvRFlat[12]{};
        float uvGFlat[12]{};
        for (int k = 0; k < 3; ++k) {
            if (!blurHalScale(sp.halSigmaPx[k], redTex[k], &uvRFlat[k * 4]) ||
                !blurHalScale(sp.halSigmaPx[k] * sp.halSigmaGMul, greenTex[k], &uvGFlat[k * 4])) {
                return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
            }
        }
        glUseProgram(res.halCompProg);
        bindTex2D(0, texA.id);
        bindTex2D(1, redTex[0].id); bindTex2D(2, redTex[1].id); bindTex2D(3, redTex[2].id);
        bindTex2D(4, greenTex[0].id); bindTex2D(5, greenTex[1].id); bindTex2D(6, greenTex[2].id);
        glBindImageTexture(0, texC.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glUniform2ui(res.locs.halCompDims, static_cast<GLuint>(w), static_cast<GLuint>(h));
        glUniform4f(res.locs.halCompRedW,
            sp.halWeightsR[0], sp.halWeightsR[1], sp.halWeightsR[2], sp.halAmount);
        glUniform4f(res.locs.halCompGreenW,
            sp.halWeightsG[0], sp.halWeightsG[1], sp.halWeightsG[2], sp.halBlueLeak);
        glUniform4fv(res.locs.halCompUvR, 3, uvRFlat);
        glUniform4fv(res.locs.halCompUvG, 3, uvGFlat);
        dispatch2D(w, h);
        std::swap(texA, texC);
    }

    // Pass 3: Stock 33^3 tetrahedral LUT + cct_to_cineon + 3-way coupled PCG3D grain (texA -> texB)
    float f0[4]{sp.stockExpScale, 1.0f, 1.0f, 0.0f};
    float f1[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float f2[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float f3[4]{1.0f, 1.0f, 1.0f, 0.0f};
    // Full-frame grain coordinates (ViewFrame): u = (f4.x + (x + 0.5) * f4.y) / f4.z, v likewise from f5.
    const float f4[4]{frame.originX, frame.stepX, frame.denomX, 0.0f};
    const float f5[4]{frame.originY, frame.stepY, frame.denomY, 0.0f};
    float flatCurves[48]{};
    if (sp.runGrain) {
        const float fullShort = static_cast<float>(std::min(fullW, fullH));
        f0[1] = static_cast<float>(fullW) / std::max(1.0f, fullShort);
        f0[2] = static_cast<float>(fullH) / std::max(1.0f, fullShort);
        f0[3] = sp.grainsPerShort;
        f1[0] = sp.fineNyquist;
        f1[1] = sp.clumpNyquist;
        f1[2] = sp.subPixelClumpBoost;
        f1[3] = sp.ampBase;
        f2[0] = sp.baseClump;
        f2[1] = sp.baseChroma;
        f2[2] = p.grainExposureCoupling;
        f3[0] = sp.chMul[0];
        f3[1] = sp.chMul[1];
        f3[2] = sp.chMul[2];
        if (sp.hasExtGrainCurves) {
            for (int c = 0; c < 3; ++c) {
                for (int k = 0; k < 16; ++k) {
                    flatCurves[c * 16 + k] = sp.grainCurvesRgb[c][k];
                }
            }
        }
    }
    glUseProgram(res.stockGrainProg);
    bindTex2D(0, texA.id);
    bindTex3D(1, stockTex);
    bindTex3D(2, c2cTex);
    glBindImageTexture(0, texB.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glUniform4ui(res.locs.stockGrainU0,
        static_cast<GLuint>(w), static_cast<GLuint>(h),
        (stock->useCctToCineon ? 1u : 0u) | (isV4 ? 2u : 0u), sp.runGrain ? 1u : 0u);
    glUniform4ui(res.locs.stockGrainU1,
        stock->isReversal ? 1u : 0u, stock->isMonochrome ? 1u : 0u,
        p.grainSeed, p.grainSeed ^ 0x27D4EB2Du);
    glUniform1ui(res.locs.stockGrainHasCurves, sp.hasExtGrainCurves ? 1u : 0u);
    glUniform4fv(res.locs.stockGrainF0, 1, f0);
    glUniform4fv(res.locs.stockGrainF1, 1, f1);
    glUniform4fv(res.locs.stockGrainF2, 1, f2);
    glUniform4fv(res.locs.stockGrainF3, 1, f3);
    glUniform4fv(res.locs.stockGrainF4, 1, f4);
    glUniform4fv(res.locs.stockGrainF5, 1, f5);
    if (res.locs.stockGrainCurves >= 0) {
        glUniform1fv(res.locs.stockGrainCurves, 48, flatCurves);
    }
    dispatch2D(w, h);

    // Pass 3B: Half-resolution 2-pass DIR adjacency inhibition (texB -> half0/1 -> texC -> half0/1 -> texA, swap texB<->texA)
    if (sp.dirActive && w > 1 && h > 1) {
        const float wCross = 0.35f * (sp.dirInterlayer[1] + sp.dirInterlayer[2]);
        if (!runDownsampleOnce(res, texB, half0, EdgeMode::Repeated, oom)) {
            return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
        }
        runSeparableBlurF16WithScratch(res, half0, half1, half0, sp.dirHalfSigmaPx, EdgeMode::Repeated);
        glUseProgram(res.dirStepProg);
        bindTex2D(0, texB.id);
        bindTex2D(1, texB.id);
        bindTex2D(2, half0.id);
        glBindImageTexture(0, texC.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glUniform2ui(res.locs.dirStepDims, static_cast<GLuint>(w), static_cast<GLuint>(h));
        glUniform4f(res.locs.dirStepF0, sp.dirStrength, sp.dirInterlayer[0], wCross, 0.0f);
        dispatch2D(w, h);

        if (!runDownsampleOnce(res, texC, half0, EdgeMode::Repeated, oom)) {
            return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
        }
        runSeparableBlurF16WithScratch(res, half0, half1, half0, std::max(0.5f, sp.dirHalfSigmaPx * 0.7f), EdgeMode::Repeated);
        glUseProgram(res.dirStepProg);
        bindTex2D(0, texB.id);
        bindTex2D(1, texC.id);
        bindTex2D(2, half0.id);
        glBindImageTexture(0, texA.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glUniform2ui(res.locs.dirStepDims, static_cast<GLuint>(w), static_cast<GLuint>(h));
        glUniform4f(res.locs.dirStepF0, sp.dirStrength, sp.dirInterlayer[0], wCross, 0.5f);
        dispatch2D(w, h);

        std::swap(texB, texA);
    }

    // Pass 4: optional chemical acutance in density domain reusing texA & texC (<=3 full-res RGBA32F)
    if (runAcutance) {
        runSeparableBlurF32WithScratch(res, texB, texC, texA, std::max(0.4f, p.acutanceRadius), EdgeMode::Repeated);
        glUseProgram(res.acutanceSubProg);
        bindTex2D(0, texB.id);
        bindTex2D(1, texA.id);
        glBindImageTexture(0, texC.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glUniform2ui(res.locs.acutanceSubDims, static_cast<GLuint>(w), static_cast<GLuint>(h));
        dispatch2D(w, h);

        GLuint hiBlurId = res.dummyTex2D;
        float effRinging = 0.0f;
        if (p.acutanceRinging > 1e-4f && w > 1 && h > 1) {
            if (!runDownsampleOnce(res, texC, half0, EdgeMode::Repeated, oom)) {
                return oom ? RAWLAB_ANALOG_OUT_OF_MEMORY : RAWLAB_ANALOG_PROCESSING_ERROR;
            }
            runSeparableBlurF16WithScratch(res, half0, half1, half0, std::max(0.4f, p.acutanceRadius), EdgeMode::Repeated);
            hiBlurId = half0.id;
            effRinging = p.acutanceRinging;
        }
        glUseProgram(res.acutanceApplyProg);
        bindTex2D(0, texB.id);
        bindTex2D(1, texC.id);
        bindTex2D(2, hiBlurId);
        glBindImageTexture(0, texA.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glUniform2ui(res.locs.acutanceApplyDims, static_cast<GLuint>(w), static_cast<GLuint>(h));
        glUniform2f(res.locs.acutanceApplyCfg, p.acutanceAmount, effRinging);
        dispatch2D(w, h);
        std::swap(texB, texA);
    }
    const GLuint finalDensityTexId = texB.id;

    // Pass 4.5: optional Negative Scan smaller_cast Auto-WB (16x16 grid reduction, decoupled from Exp/CMY)
    NegativeScanKernelParams scanKernel{};
    if (useNegScan) {
        scanKernel = buildNegativeScanKernelParams(*stock, stockExt, &stockLut, &store->cctToCineon, p.negativeScan);
        if (scanKernel.autoWbSmallerCast && !scanKernel.isMonochrome) {
            glUseProgram(res.scanAutoWbProg);
            bindTex2D(0, finalDensityTexId);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, res.autoGainSsbo);
            glUniform4ui(res.locs.scanAutoWbU0,
                static_cast<GLuint>(w), static_cast<GLuint>(h),
                isV4 ? 1u : 0u, scanKernel.isMonochrome ? 1u : 0u);
            glUniform4fv(res.locs.scanAutoWbRow0, 1, scanKernel.scanRow0);
            glUniform4fv(res.locs.scanAutoWbRow1, 1, scanKernel.scanRow1);
            glUniform4fv(res.locs.scanAutoWbRow2, 1, scanKernel.scanRow2);
            glUniform4f(res.locs.scanAutoWbInvHi,
                scanKernel.invGammaHiContrast[0], scanKernel.invGammaHiContrast[1], scanKernel.invGammaHiContrast[2], 0.0f);
            glUniform4f(res.locs.scanAutoWbInvSh,
                scanKernel.invGammaShContrast[0], scanKernel.invGammaShContrast[1], scanKernel.invGammaShContrast[2], 0.0f);
            glUniform4f(res.locs.scanAutoWbBlkFloor,
                scanKernel.blackFloorRgb[0], scanKernel.blackFloorRgb[1], scanKernel.blackFloorRgb[2], 0.0f);
            glUniform4f(res.locs.scanAutoWbGain,
                scanKernel.autoWbScanGainRgb[0], scanKernel.autoWbScanGainRgb[1], scanKernel.autoWbScanGainRgb[2], 0.0f);
            glUniform4f(res.locs.scanAutoWbLab,
                isV4 ? p.labVibrance : 0.0f, isV4 ? p.labDensity : 0.0f, isV4 ? p.labSeparation : 0.0f, 0.0f);
            glDispatchCompute(1u, 1u, 1u);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }
    }

    // Pass 5: Lab + Print/NegativeScan + Rec.709 + Neutral strength blend -> output_tex
    glUseProgram(res.filmFinishProg);
    bindTex2D(0, view->linear_in_tex);
    bindTex2D(1, finalDensityTexId);
    bindTex3D(2, vibTex);
    bindTex3D(3, denTex);
    bindTex3D(4, sepTex);
    bindTex3D(5, printTex);
    bindTex3D(6, rec709Tex);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, res.autoGainSsbo);
    glBindImageTexture(0, view->output_tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glUniform4ui(res.locs.filmFinishU0,
        static_cast<GLuint>(w), static_cast<GLuint>(h), vibLut ? 1u : 0u, denLut ? 1u : 0u);
    glUniform4ui(res.locs.filmFinishU1,
        sepLut ? 1u : 0u, printLut ? 1u : 0u,
        (exec->is_display_input ? 1u : 0u) | (isV4 ? 2u : 0u) |
        ((isV4 && (store->filmPackFlags & 1u) != 0u) ? 4u : 0u),
        useNegScan ? 1u : 0u);
    glUniform4ui(res.locs.filmFinishU2,
        (useNegScan && scanKernel.autoWbSmallerCast && !scanKernel.isMonochrome) ? 1u : 0u,
        stock->isMonochrome ? 1u : 0u, 0u, 0u);
    glUniform4f(res.locs.filmFinishF0,
        isV4 ? p.labVibrance : std::abs(p.labVibrance),
        isV4 ? p.labDensity : std::abs(p.labDensity),
        isV4 ? p.labSeparation : std::abs(p.labSeparation),
        p.strength);
    glUniform4fv(res.locs.filmFinishRow0, 1, scanKernel.scanRow0);
    glUniform4fv(res.locs.filmFinishRow1, 1, scanKernel.scanRow1);
    glUniform4fv(res.locs.filmFinishRow2, 1, scanKernel.scanRow2);
    glUniform4f(res.locs.filmFinishInvHi,
        scanKernel.invGammaHiContrast[0], scanKernel.invGammaHiContrast[1], scanKernel.invGammaHiContrast[2], 0.0f);
    glUniform4f(res.locs.filmFinishInvSh,
        scanKernel.invGammaShContrast[0], scanKernel.invGammaShContrast[1], scanKernel.invGammaShContrast[2], 0.0f);
    glUniform4f(res.locs.filmFinishBlkFloor,
        scanKernel.blackFloorRgb[0], scanKernel.blackFloorRgb[1], scanKernel.blackFloorRgb[2], 0.0f);
    glUniform4f(res.locs.filmFinishGain,
        scanKernel.scanGainRgb[0], scanKernel.scanGainRgb[1], scanKernel.scanGainRgb[2], 0.0f);
    dispatch2D(w, h);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
    return (glGetError() == GL_NO_ERROR) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
}

void trimGlesAnalogMemory() noexcept {
    auto& st = glesState();
    std::lock_guard<std::mutex> lock(st.mutex);
    const EGLContext curCtx = eglGetCurrentContext();
    for (auto it = st.contexts.begin(); it != st.contexts.end(); ) {
        if (curCtx != EGL_NO_CONTEXT && it->first == curCtx) {
            if (it->second.isAliveOnCurrentContext()) {
                it->second.clearLutsOnCurrentContext();
                it->second.pendingTrim = false;
                ++it;
            } else {
                it->second.forgetHandles();
                it = st.contexts.erase(it);
            }
        } else {
            it->second.pendingTrim = true;
            ++it;
        }
    }
}

void releaseGlesAnalogContext(void* eglContext) noexcept {
    const auto target = static_cast<EGLContext>(eglContext);
    auto& st = glesState();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto it = st.contexts.find(target);
    if (it == st.contexts.end()) return;
    // The host releases with the context current, so its GL objects can be deleted here. Without that the context
    // is about to be destroyed together with its objects, and only the handles are forgotten.
    if (eglGetCurrentContext() == target && it->second.isAliveOnCurrentContext()) {
        it->second.destroyAllOnCurrentContext();
    } else {
        it->second.forgetHandles();
    }
    st.contexts.erase(it);
}

bool glesAnalogHoldsContext(void* eglContext) noexcept {
    auto& st = glesState();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.contexts.find(static_cast<EGLContext>(eglContext)) != st.contexts.end();
}

} // namespace rawlab::analog

#endif
