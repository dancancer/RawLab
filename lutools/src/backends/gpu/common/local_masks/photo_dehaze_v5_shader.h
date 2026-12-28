#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_dehaze_v5.h"
#include "domain/effects/photo_texture_v5.h"
#include "domain/effects/photo_local_masks.h"
#include "backends/gpu/common/local_masks/photo_texture_v5_shader.h"

#include <iomanip>
#include <sstream>
#include <string>

namespace sony2fuji {

// Shared BasicV5 dehaze pixel shader snippet used by photo_spatial_shader.h and photo_local_masks_shader.h.
inline std::string photoDehazeV5ShaderBody(
    const char* prefix,
    const char* fnQual,
    const char* vec3Type,
    const char* vec3Ctor
) {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(9);
    const std::string p(prefix);
    const std::string q(fnQual);
    const std::string v(vec3Type);
    const std::string vc(vec3Ctor);
    auto emitMatSwitch = [&](const char* fnName, bool toProPhoto) {
        ss << q << v << " " << p << fnName << "(" << v << " c, uint gamut) {\n";
        for (int gi = 0; gi < 4; ++gi) {
            const auto g = static_cast<TargetGamut>(gi);
            const auto& m = toProPhoto ? targetToProPhotoMatrix(g) : proPhotoToTargetMatrix(g);
            ss << (gi == 0 ? "    if (gamut == 0u) " : (gi < 3 ? "    if (gamut == " + std::to_string(gi) + "u) " : "    "))
               << "return " << vc << "("
               << m[0][0] << " * c.x + " << m[0][1] << " * c.y + " << m[0][2] << " * c.z, "
               << m[1][0] << " * c.x + " << m[1][1] << " * c.y + " << m[1][2] << " * c.z, "
               << m[2][0] << " * c.x + " << m[2][1] << " * c.y + " << m[2][2] << " * c.z);\n";
        }
        ss << "}\n";
    };
    ss << "\n" << q << "float " << p << "DehazeV5Decode(float x) {\n"
       << "    float a = abs(x);\n"
       << "    float lin = (a <= 0.04045) ? (a / 12.92) : pow((a + 0.055) / 1.055, 2.4);\n"
       << "    return x < 0.0 ? -lin : lin;\n"
       << "}\n"
       << q << "float " << p << "DehazeV5Encode(float x) {\n"
       << "    float a = abs(x);\n"
       << "    float enc = (a <= 0.0031308) ? (a * 12.92) : (1.055 * pow(a, 1.0 / 2.4) - 0.055);\n"
       << "    return x < 0.0 ? -enc : enc;\n"
       << "}\n";
    emitMatSwitch("DehazeV5ToPP", true);
    emitMatSwitch("DehazeV5FromPP", false);
    ss << q << v << " " << p << "DehazeV5Eval(" << v << " enc, float sl, float ic, " << v
       << " air, float w, float pExp, bool isNeg, uint gamut) {\n"
       << "    bool bounded = (enc.x >= 0.0 && enc.x <= 1.0 && enc.y >= 0.0 && enc.y <= 1.0 && enc.z >= 0.0 && enc.z <= 1.0);\n"
       << "    " << v << " lin = " << vc << "(" << p << "DehazeV5Decode(enc.x), " << p << "DehazeV5Decode(enc.y), " << p << "DehazeV5Decode(enc.z));\n"
       << "    " << v << " ppLin = max(" << p << "DehazeV5ToPP(lin, gamut), " << vc << "(0.0, 0.0, 0.0));\n"
       << "    " << v << " pp = " << vc << "(" << p << "DehazeV5Encode(ppLin.x), " << p << "DehazeV5Encode(ppLin.y), " << p << "DehazeV5Encode(ppLin.z));\n"
       << "    float h = clamp(sl * (0.288 * pp.x + 0.712 * pp.y) + ic, 0.0, 1.0);\n"
       << "    float t = max(1.0 - w * pow(max(h, 1e-6), pExp), 0.06);\n"
       << "    float k = isNeg ? t : (1.0 / t);\n"
       << "    " << v << " ppOut = max(air + (pp - air) * k, " << vc << "(0.0, 0.0, 0.0));\n"
       << "    " << v << " ppOutLin = " << vc << "(" << p << "DehazeV5Decode(ppOut.x), " << p << "DehazeV5Decode(ppOut.y), " << p << "DehazeV5Decode(ppOut.z));\n"
       << "    " << v << " linOut = " << p << "DehazeV5FromPP(ppOutLin, gamut);\n"
       << "    if (bounded) linOut = clamp(linOut, " << vc << "(0.0, 0.0, 0.0), " << vc << "(1.0, 1.0, 1.0));\n"
       << "    return " << vc << "(" << p << "DehazeV5Encode(linOut.x), " << p << "DehazeV5Encode(linOut.y), " << p << "DehazeV5Encode(linOut.z));\n"
       << "}\n";
    return ss.str();
}

// Shared helper for GPU atmoAnalysisImage BasicV5 encoded-ProPhoto conversion.
inline std::string photoAtmoV5ProPhotoShader(
    const char* fnQual,
    const char* vec3Type,
    const char* vec3Ctor
) {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(9);
    const std::string q(fnQual);
    const std::string v(vec3Type);
    const std::string vc(vec3Ctor);
    ss << "\n" << q << "float atmoEncodeSrgb(float x) {\n"
       << "    float a = max(x, 0.0);\n"
       << "    return (a <= 0.0031308) ? (12.92 * a) : (1.055 * pow(a, 1.0 / 2.4) - 0.055);\n"
       << "}\n"
       << q << v << " atmoToEncodedProPhoto(" << v << " lin, uint gamut) {\n"
       << "    " << v << " pp;\n";
    for (int gi = 0; gi < 4; ++gi) {
        const auto g = static_cast<TargetGamut>(gi);
        const auto& m = targetToProPhotoMatrix(g);
        ss << (gi == 0 ? "    if (gamut == 0u) " : (gi < 3 ? "    else if (gamut == " + std::to_string(gi) + "u) " : "    else "))
           << "pp = " << vc << "("
           << m[0][0] << " * lin.x + " << m[0][1] << " * lin.y + " << m[0][2] << " * lin.z, "
           << m[1][0] << " * lin.x + " << m[1][1] << " * lin.y + " << m[1][2] << " * lin.z, "
           << m[2][0] << " * lin.x + " << m[2][1] << " * lin.y + " << m[2][2] << " * lin.z);\n";
    }
    ss << "    return " << vc << "(atmoEncodeSrgb(pp.x), atmoEncodeSrgb(pp.y), atmoEncodeSrgb(pp.z));\n"
       << "}\n";
    return ss.str();
}

enum class LocalMaskPostLookV5Kind : uint8_t {
    Dehaze = 0,
    Contrast = 1,
    Texture = 2
};

struct LocalMaskDehazeV5GpuContext {
    uint32_t fieldWidth = 0u;
    uint32_t fieldHeight = 0u;
    TargetGamut targetGamut = TargetGamut::sRGB;
    RGB airlight{0.5f, 0.5f, 0.5f};
    bool useBufferAirlight = false;
    LocalMaskPostLookV5Kind kind = LocalMaskPostLookV5Kind::Dehaze;
    bool useSavedWeights = false;
    bool bandedWeightSlot0 = false;
    int texS = 1;
    int texGx0 = 0;
    int texGy0 = 0;
    int texOriginX = 0;
    int texOriginY = 0;
    bool hasField() const noexcept { return kind == LocalMaskPostLookV5Kind::Dehaze && fieldWidth > 0u && fieldHeight > 0u; }
    bool isPostLookContrast() const noexcept { return kind == LocalMaskPostLookV5Kind::Contrast; }
    bool isPostLookTexture() const noexcept { return kind == LocalMaskPostLookV5Kind::Texture && fieldWidth > 0u && fieldHeight > 0u; }
    bool isPostLook() const noexcept { return hasField() || isPostLookContrast() || isPostLookTexture(); }
    static LocalMaskDehazeV5GpuContext makeContrast(TargetGamut gamut, bool useSavedWeights = false, bool bandedSlot0 = false) noexcept {
        return LocalMaskDehazeV5GpuContext{0u, 0u, gamut, RGB(0.5f, 0.5f, 0.5f), false,
            LocalMaskPostLookV5Kind::Contrast, useSavedWeights, bandedSlot0};
    }
    static LocalMaskDehazeV5GpuContext makeTexture(
        uint32_t gridW, uint32_t gridH, int s, int gx0, int gy0, int originX, int originY,
        TargetGamut gamut, bool useSavedWeights = false, bool bandedSlot0 = false
    ) noexcept {
        return LocalMaskDehazeV5GpuContext{gridW, gridH, gamut, RGB(0.5f, 0.5f, 0.5f), false,
            LocalMaskPostLookV5Kind::Texture, useSavedWeights, bandedSlot0, s, gx0, gy0, originX, originY};
    }
};

inline void packLocalMaskTextureV5LayerParams(
    float textureAmount,
    const LocalMaskDehazeV5GpuContext& ctx,
    float outParams[7],
    uint32_t& outFieldDims
) noexcept {
    outParams[0] = textureV5Gain(textureAmount);
    outParams[1] = static_cast<float>(std::max(1, ctx.texS));
    outParams[2] = static_cast<float>(ctx.texGx0);
    outParams[3] = static_cast<float>(ctx.texGy0);
    outParams[4] = static_cast<float>(ctx.texOriginX);
    outParams[5] = static_cast<float>(ctx.texOriginY);
    outParams[6] = 0.0f;
    outFieldDims = (ctx.fieldWidth & 0xFFFFu) | ((ctx.fieldHeight & 0xFFFFu) << 16u);
}

inline void packLocalMaskDehazeV5LayerParams(
    float dehazeAmount,
    const LocalMaskDehazeV5GpuContext& ctx,
    float outParams[7],
    uint32_t& outFieldDims
) noexcept {
    const DehazeV5Params dp = dehazeV5Params(dehazeAmount);
    outParams[0] = dp.w;
    outParams[1] = dp.p;
    outParams[2] = dp.negative ? 1.0f : 0.0f;
    outParams[3] = ctx.airlight.r;
    outParams[4] = ctx.airlight.g;
    outParams[5] = ctx.airlight.b;
    outParams[6] = ctx.useBufferAirlight ? 1.0f : 0.0f;
    outFieldDims = (ctx.fieldWidth & 0xFFFFu) | ((ctx.fieldHeight & 0xFFFFu) << 16u);
}

inline std::string localMaskDehazeV5ShaderSnippet() {
    return photoDehazeV5ShaderBody("lm", "LM_FN ", "LM_V3", "LM_V3C") +
           photoTextureV5EvalShaderBody("lm", "LM_FN ", "LM_V3", "LM_V3C") + R"lm(
#ifndef LM_DEHAZE_FIELD_F
LM_FN float lmSampleDehazeFieldF(uint fIdx LM_CTX_DECL) {
    LM_V2 pair = LM_BASIC_FIELD_SI(fIdx >> 1u);
    return ((fIdx & 1u) == 0u) ? pair.x : pair.y;
}
#define LM_DEHAZE_FIELD_F(idx) lmSampleDehazeFieldF((idx) LM_CTX_ARG)
#endif
LM_FN float lmSampleDehazeField(uint baseOff, uint fw, uint fh, float u, float v LM_CTX_DECL) {
    float fx = clamp(u * float(fw) - 0.5, 0.0, float(fw - 1u));
    float fy = clamp(v * float(fh) - 0.5, 0.0, float(fh - 1u));
    uint x0 = uint(floor(fx)), y0 = uint(floor(fy));
    uint x1 = min(x0 + 1u, fw - 1u), y1 = min(y0 + 1u, fh - 1u);
    float tx = fx - float(x0), ty = fy - float(y0);
    float top = LM_LERP(LM_DEHAZE_FIELD_F(baseOff + y0 * fw + x0),
                        LM_DEHAZE_FIELD_F(baseOff + y0 * fw + x1), tx);
    float bot = LM_LERP(LM_DEHAZE_FIELD_F(baseOff + y1 * fw + x0),
                        LM_DEHAZE_FIELD_F(baseOff + y1 * fw + x1), tx);
    return LM_LERP(top, bot, ty);
}
LM_FN LM_V3 lmApplyLayerDehazeV5(LM_V3 baseLin, uint layerBase, float u, float v, float finalW LM_CTX_DECL) {
    uint dims = LM_DESC_U(layerBase + 299u);
    if (dims == 0u) return baseLin;
    uint fw = dims & 65535u, fh = dims >> 16u, plane = fw * fh;
    float sl = lmSampleDehazeField(0u, fw, fh, u, v LM_CTX_ARG);
    float ic = lmSampleDehazeField(plane, fw, fh, u, v LM_CTX_ARG);
    LM_V3 air = (LM_DESC_F(layerBase + 298u) > 0.5)
        ? LM_V3C(LM_DEHAZE_FIELD_F(plane * 3u),
                 LM_DEHAZE_FIELD_F(plane * 3u + 1u),
                 LM_DEHAZE_FIELD_F(plane * 3u + 2u))
        : LM_V3C(LM_DESC_F(layerBase + 295u), LM_DESC_F(layerBase + 296u), LM_DESC_F(layerBase + 297u));
    LM_V3 dz = lmDehazeV5Eval(baseLin, sl, ic, air, LM_DESC_F(layerBase + 292u), LM_DESC_F(layerBase + 293u),
        LM_DESC_F(layerBase + 294u) > 0.5, (LM_DESC_U(15u) >> 7u) & 3u);
    return (finalW >= 0.999999) ? dz : LM_LERP(baseLin, dz, finalW);
}
LM_FN LM_V3 lmApplyLayerTextureV5(LM_V3 baseLin, uint layerBase, int x, int y, float finalW LM_CTX_DECL) {
    uint dims = LM_DESC_U(layerBase + 299u);
    if (dims == 0u) return baseLin;
    uint gw = dims & 65535u, gh = dims >> 16u;
    float gain = LM_DESC_F(layerBase + 292u), s = LM_DESC_F(layerBase + 293u);
    float gx0 = LM_DESC_F(layerBase + 294u), gy0 = LM_DESC_F(layerBase + 295u);
    float ox = LM_DESC_F(layerBase + 296u), oy = LM_DESC_F(layerBase + 297u);
    float fx = clamp((ox + float(x) + 0.5) / s - 0.5 - gx0, 0.0, float(gw - 1u));
    float fy = clamp((oy + float(y) + 0.5) / s - 0.5 - gy0, 0.0, float(gh - 1u));
    uint x0 = uint(floor(fx)), y0 = uint(floor(fy));
    uint x1 = min(x0 + 1u, gw - 1u), y1 = min(y0 + 1u, gh - 1u);
    float tx = fx - float(x0), ty = fy - float(y0);
    float w00 = (1.0 - tx) * (1.0 - ty), w10 = tx * (1.0 - ty), w01 = (1.0 - tx) * ty, w11 = tx * ty;
    uint i00 = (y0 * gw + x0) * 4u, i10 = (y0 * gw + x1) * 4u, i01 = (y1 * gw + x0) * 4u, i11 = (y1 * gw + x1) * 4u;
    float A = LM_DEHAZE_FIELD_F(i00) * w00 + LM_DEHAZE_FIELD_F(i10) * w10 + LM_DEHAZE_FIELD_F(i01) * w01 + LM_DEHAZE_FIELD_F(i11) * w11;
    LM_V3 B = LM_V3C(
        LM_DEHAZE_FIELD_F(i00 + 1u) * w00 + LM_DEHAZE_FIELD_F(i10 + 1u) * w10 + LM_DEHAZE_FIELD_F(i01 + 1u) * w01 + LM_DEHAZE_FIELD_F(i11 + 1u) * w11,
        LM_DEHAZE_FIELD_F(i00 + 2u) * w00 + LM_DEHAZE_FIELD_F(i10 + 2u) * w10 + LM_DEHAZE_FIELD_F(i01 + 2u) * w01 + LM_DEHAZE_FIELD_F(i11 + 2u) * w11,
        LM_DEHAZE_FIELD_F(i00 + 3u) * w00 + LM_DEHAZE_FIELD_F(i10 + 3u) * w10 + LM_DEHAZE_FIELD_F(i01 + 3u) * w01 + LM_DEHAZE_FIELD_F(i11 + 3u) * w11);
    LM_V3 outPx = lmTexV5Eval(baseLin, A, B, gain, (LM_DESC_U(15u) >> 7u) & 3u);
    return (finalW >= 0.999999) ? outPx : LM_LERP(baseLin, outPx, finalW);
}
)lm";
}

} // namespace sony2fuji
