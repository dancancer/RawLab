#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/tone/photo_tone_math.h"

#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace sony2fuji {

#define RAWLAB_TONE_SHADER_STR(...) #__VA_ARGS__
#define RAWLAB_TONE_SHADER_TEXT(body) RAWLAB_TONE_SHADER_STR(body)

// Single-source generator for v5 wide-gamut (ProPhoto D50) hue-preserving contrast across
// Metal, GLES 3.10, D3D11 HLSL, and both main pipeline and local masks. Matrix constants are
// emitted directly from photo_gamut.h so CPU and all GPU backends share one definition.
inline std::string basicContrastV5ColorShader(
    const char* prefix,
    const char* fnQual,
    const char* vectorType,
    bool multiGamut = false
) {
    const auto& fwdSrgb = targetToProPhotoMatrix(TargetGamut::sRGB);
    const auto& invSrgb = proPhotoToTargetMatrix(TargetGamut::sRGB);
    const auto& fwdP3 = targetToProPhotoMatrix(TargetGamut::DisplayP3);
    const auto& invP3 = proPhotoToTargetMatrix(TargetGamut::DisplayP3);
    const auto& fwdAdobe = targetToProPhotoMatrix(TargetGamut::AdobeRGB);
    const auto& invAdobe = proPhotoToTargetMatrix(TargetGamut::AdobeRGB);
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::fixed << std::setprecision(9);
    const std::string p(prefix), q(fnQual), v(vectorType);
    auto emitMatMul = [&](const char* outVar, const char* inVar, const GamutMat3& m) {
        ss << outVar << " = " << v << "(\n"
           << "        " << m[0][0] << " * " << inVar << ".x + " << m[0][1] << " * " << inVar << ".y + " << m[0][2] << " * " << inVar << ".z,\n"
           << "        " << m[1][0] << " * " << inVar << ".x + " << m[1][1] << " * " << inVar << ".y + " << m[1][2] << " * " << inVar << ".z,\n"
           << "        " << m[2][0] << " * " << inVar << ".x + " << m[2][1] << " * " << inVar << ".y + " << m[2][2] << " * " << inVar << ".z);\n";
    };
    ss << "\n" << q << v << " " << p << "SrgbDecSigned3(" << v << " val) {\n"
       << "    " << v << " a = abs(val);\n"
       << "    " << v << " k = " << v << "(0.04045, 0.04045, 0.04045);\n"
       << "    " << v << " t = max(sign(a - k), " << v << "(0.0, 0.0, 0.0));\n"
       << "    " << v << " hi = pow(max((a + " << v << "(0.055, 0.055, 0.055)) / 1.055, k), " << v << "(2.4, 2.4, 2.4));\n"
       << "    return sign(val) * ((a / 12.92) * (" << v << "(1.0, 1.0, 1.0) - t) + hi * t);\n"
       << "}\n"
       << q << v << " " << p << "SrgbEncSigned3(" << v << " val) {\n"
       << "    " << v << " a = abs(val);\n"
       << "    " << v << " k = " << v << "(0.0031308, 0.0031308, 0.0031308);\n"
       << "    " << v << " t = max(sign(a - k), " << v << "(0.0, 0.0, 0.0));\n"
       << "    " << v << " hi = 1.055 * pow(max(a, k), " << v << "(0.416666657, 0.416666657, 0.416666657)) - " << v << "(0.055, 0.055, 0.055);\n"
       << "    return sign(val) * ((a * 12.92) * (" << v << "(1.0, 1.0, 1.0) - t) + hi * t);\n"
       << "}\n"
       << q << v << " " << p << "BasicContrastV5Color(" << v << " pixel, float exponent, float pivotScale"
       << (multiGamut ? ", uint targetGamut" : "") << ") {\n"
       << "    if (exponent == 1.0) return pixel;\n";
    if (multiGamut) {
        ss << "    " << v << " d = pixel;\n"
           << "    if (targetGamut != 3u) {\n"
           << "        " << v << " lin = " << p << "SrgbDecSigned3(pixel);\n"
           << "        " << v << " pp;\n"
           << "        if (targetGamut == 1u) {\n            ";
        emitMatMul("pp", "lin", fwdP3);
        ss << "        } else if (targetGamut == 2u) {\n            ";
        emitMatMul("pp", "lin", fwdAdobe);
        ss << "        } else {\n            ";
        emitMatMul("pp", "lin", fwdSrgb);
        ss << "        }\n"
           << "        d = " << p << "SrgbEncSigned3(pp);\n"
           << "    }\n";
    } else {
        ss << "    " << v << " lin = " << p << "SrgbDecSigned3(pixel);\n"
           << "    " << v << " pp;\n    ";
        emitMatMul("pp", "lin", fwdSrgb);
        ss << "    " << v << " d = " << p << "SrgbEncSigned3(pp);\n";
    }
    ss << "    float mx = max(d.x, max(d.y, d.z));\n"
       << "    float mn = min(d.x, min(d.y, d.z));\n"
       << "    " << v << " ev = " << v << "(exponent, exponent, exponent);\n"
       << "    " << v << " mm = " << v << "(mx, mn, 0.5);\n"
       << "    " << v << " lo = pow(max(mm, " << v << "(1e-7, 1e-7, 1e-7)), ev);\n"
       << "    " << v << " hi = pivotScale * pow(max(" << v << "(1.0, 1.0, 1.0) - mm, " << v << "(1e-7, 1e-7, 1e-7)), ev);\n"
       << "    " << v << " ab = lo / (lo + hi);\n"
       << "    float a = (mx <= 0.0 || mx >= 1.0) ? mx : ab.x;\n"
       << "    float b = (mn <= 0.0 || mn >= 1.0) ? mn : ab.y;\n"
       << "    float span = mx - mn;\n"
       << "    " << v << " dp = span > 1e-6 ? (" << v << "(b, b, b) + (d - " << v << "(mn, mn, mn)) * ((a - b) / span)) : " << v << "(a, a, a);\n";
    if (multiGamut) {
        ss << "    if (targetGamut == 3u) return dp;\n"
           << "    " << v << " ppOut = " << p << "SrgbDecSigned3(dp);\n"
           << "    " << v << " linOut;\n"
           << "    if (targetGamut == 1u) {\n        ";
        emitMatMul("linOut", "ppOut", invP3);
        ss << "    } else if (targetGamut == 2u) {\n        ";
        emitMatMul("linOut", "ppOut", invAdobe);
        ss << "    } else {\n        ";
        emitMatMul("linOut", "ppOut", invSrgb);
        ss << "    }\n"
           << "    return " << p << "SrgbEncSigned3(linOut);\n"
           << "}\n";
    } else {
        ss << "    " << v << " ppOut = " << p << "SrgbDecSigned3(dp);\n"
           << "    " << v << " linOut;\n    ";
        emitMatMul("linOut", "ppOut", invSrgb);
        ss << "    return " << p << "SrgbEncSigned3(linOut);\n"
           << "}\n";
    }
    return ss.str();
}

inline std::string basicToneV5Shader(
    const char* vectorType,
    const char* prefix = "tc",
    const char* fnQual = "",
    const char* smoothFn = "tcSmooth",
    const char* lumaFn = "tcLuminance"
) {
    const auto& fwd = targetToProPhotoMatrix(TargetGamut::sRGB);
    const auto& inv = proPhotoToTargetMatrix(TargetGamut::sRGB);
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::fixed << std::setprecision(9);
    const std::string v(vectorType), p(prefix), q(fnQual), sm(smoothFn), lm(lumaFn);
    auto emitMatMul = [&](const char* outVar, const char* inVar, const GamutMat3& m) {
        ss << "    " << v << " " << outVar << " = " << v << "(\n"
           << "        " << m[0][0] << " * " << inVar << ".x + " << m[0][1] << " * " << inVar << ".y + " << m[0][2] << " * " << inVar << ".z,\n"
           << "        " << m[1][0] << " * " << inVar << ".x + " << m[1][1] << " * " << inVar << ".y + " << m[1][2] << " * " << inVar << ".z,\n"
           << "        " << m[2][0] << " * " << inVar << ".x + " << m[2][1] << " * " << inVar << ".y + " << m[2][2] << " * " << inVar << ".z);\n";
    };
    ss << "\n" << q << "float " << p << "BasicToneV5LogLuma(float y, bool unrollLuma) {\n"
       << "    float safeY = (y > 0.0 && y <= 3.4e38) ? y : 0.0;\n"
       << "    if (!unrollLuma) return log2(max(safeY, 1e-7) / 0.1845);\n"
       << "    if (safeY <= 0.0) return -20.81518939;\n"
       << "    if (safeY <= 1.0) {\n"
       << "        float t = safeY * 0.994556582;\n"
       << "        float v = (4.420054201 * t) / (1.0 - t);\n"
       << "        return clamp(0.666666667 * log2(max(v, 1e-20)), -20.81518939, 6.43830728);\n"
       << "    }\n"
       << "    return log2(safeY) + 6.43830728;\n"
       << "}\n"
       << q << "float " << p << "BasicToneV5RecompressChan(float y, float k, float k15) {\n"
       << "    if (y == 0.0) return 0.0;\n"
       << "    float a = abs(y);\n"
       << "    float outMag;\n"
       << "    if (a <= 1.0) {\n"
       << "        float t = a * 0.994556582;\n"
       << "        outMag = (a * k15) / (1.0 - t + t * k15);\n"
       << "    } else {\n"
       << "        float u = a * k;\n"
       << "        if (u <= 1.0) {\n"
       << "            float u15 = u * sqrt(u);\n"
       << "            outMag = u15 / (0.005443418 + 0.994556582 * u15);\n"
       << "        } else if (k <= 1.0) {\n"
       << "            outMag = u;\n"
       << "        } else {\n"
       << "            float u15 = u * sqrt(u);\n"
       << "            outMag = max(a, u15 / (0.005443418 + 0.994556582 * u15));\n"
       << "        }\n"
       << "    }\n"
       << "    return y < 0.0 ? -outMag : outMag;\n"
       << "}\n"
       << q << v << " " << p << "ApplyBasicToneV5(" << v << " pixel, float slope, float intercept,\n"
       << "    float sLo, float sSpan, float sCoeff, float hLo, float hSpan, float hCoeff,\n"
       << "    float displayMix, bool displayInput) {\n"
       << "    float light = " << lm << "(pixel);\n"
       << "    if (!(light > 0.0 && light <= 3.4e38)) return pixel;\n"
       << "    float base = slope * " << p << "BasicToneV5LogLuma(light, displayInput) + intercept;\n"
       << "    float wS = 1.0 - " << sm << "((base - sLo) / sSpan);\n"
       << "    float wH = " << sm << "((base - hLo) / hSpan);\n"
       << "    float gain = exp2(sCoeff * wS + hCoeff * wH);\n"
       << "    if (!displayInput) {\n"
       << "        " << v << " x = pixel * gain;\n"
       << "        float pull = max(0.0, -hCoeff * wH);\n"
       << "        if (!(pull > 0.0)) return x;\n"
       << "        float maxIn = max(pixel.x, max(pixel.y, pixel.z));\n"
       << "        if (!(maxIn > 0.0)) return x;\n"
       << "        float fade = 1.0 - " << sm << "((log2(maxIn / 0.1845) - 3.0) / 1.5);\n"
       << "        float a = 0.5 * (1.0 - exp2(-2.5 * pull)) * fade;\n"
       << "        if (!(a > 0.0)) return x;\n"
       << "        int iLo = 0, iMd = 1, iHi = 2;\n"
       << "        float vLo = x.x, vMd = x.y, vHi = x.z;\n"
       << "        if (vLo > vMd) { float tv = vLo; vLo = vMd; vMd = tv; int ti = iLo; iLo = iMd; iMd = ti; }\n"
       << "        if (vMd > vHi) { float tv = vMd; vMd = vHi; vHi = tv; int ti = iMd; iMd = iHi; iHi = ti; }\n"
       << "        if (vLo > vMd) { float tv = vLo; vLo = vMd; vMd = tv; int ti = iLo; iLo = iMd; iMd = ti; }\n"
       << "        float hi = vHi;\n"
       << "        float md = max(vMd, 0.0);\n"
       << "        float lo = max(vLo, 0.0);\n"
       << "        float span = hi - lo;\n"
       << "        if (md <= 0.0 || !(span > 1e-6 * max(1.0, hi))) return x;\n"
       << "        float t = (md - lo) / span;\n"
       << "        float omt = 1.0 - t;\n"
       << "        float kC = 0.350284795;\n"
       << "        float uLo = lo > 0.0 ? lo * sqrt(lo) : 0.0;\n"
       << "        float dLo = uLo + kC;\n"
       << "        float nLo = uLo / dLo, qLo = kC / dLo;\n"
       << "        float uMd = md * sqrt(md);\n"
       << "        float dMd = uMd + kC;\n"
       << "        float nMd = uMd / dMd, qMd = kC / dMd;\n"
       << "        float uHi = hi * sqrt(hi);\n"
       << "        float dHi = uHi + kC;\n"
       << "        float nHi = uHi / dHi, qHi = kC / dHi;\n"
       << "        float p = omt * nLo + t * nHi;\n"
       << "        float qP = omt * qLo + t * qHi;\n"
       << "        float oma = 1.0 - a;\n"
       << "        float tgt = oma * nMd + a * p;\n"
       << "        float qTgt = oma * qMd + a * qP;\n"
       << "        float newMd = (tgt > 0.0 && qTgt > 0.0)\n"
       << "            ? clamp(pow(kC * (tgt / qTgt), 0.666666687), lo, hi) : lo;\n"
       << "        if (iMd == 0) x.x = newMd;\n"
       << "        else if (iMd == 1) x.y = newMd;\n"
       << "        else x.z = newMd;\n"
       << "        return x;\n"
       << "    }\n"
       << "    float k15 = gain * sqrt(gain);\n";
    emitMatMul("pp", "pixel", fwd);
    ss << "    " << v << " ppOut = " << v << "(\n"
       << "        " << p << "BasicToneV5RecompressChan(pp.x, gain, k15),\n"
       << "        " << p << "BasicToneV5RecompressChan(pp.y, gain, k15),\n"
       << "        " << p << "BasicToneV5RecompressChan(pp.z, gain, k15));\n";
    emitMatMul("linOut", "ppOut", inv);
    ss << "    if (!(displayMix > 0.0)) return linOut;\n"
       << "    float ratio = " << lm << "(linOut) / light;\n"
       << "    return linOut * (1.0 - displayMix) + pixel * (ratio * displayMix);\n"
       << "}\n";
    return ss.str();
}

struct LocalMaskBasicV5GpuContext {
    uint32_t fieldWidth = 0u;
    uint32_t fieldHeight = 0u;
    BasicToneGuideQuantiles quantiles{};
    bool displayInput = false;
    bool hasField() const noexcept { return fieldWidth > 0u && fieldHeight > 0u; }
};

inline bool packLocalMaskBasicV5ToneParams(
    float highlights, float shadows, bool basicV5, const LocalMaskBasicV5GpuContext* ctx,
    float outParams[7], uint32_t& outFieldDims
) noexcept {
    if (!basicV5 || !ctx || !ctx->hasField() || (highlights == 0.0f && shadows == 0.0f)) return false;
    const auto stats = basicToneV5StatsFromQuantiles(ctx->quantiles);
    const auto btV5 = basicToneV5GainParams(ProcessingVersion::BasicV5, -highlights, shadows,
                                            stats.valid ? &stats : nullptr);
    outParams[0] = btV5.sLo; outParams[1] = btV5.sSpan; outParams[2] = btV5.sCoeff;
    outParams[3] = btV5.hLo; outParams[4] = btV5.hSpan; outParams[5] = btV5.hCoeff;
    outParams[6] = btV5.displayMix;
    outFieldDims = (ctx->fieldWidth & 0xFFFFu) | ((ctx->fieldHeight & 0xFFFFu) << 16u);
    return true;
}

inline std::string localMaskBasicToneV5Shader() {
    return basicToneV5Shader("LM_V3", "lm", "LM_FN ", "lmSmoothstep01", "lmRec709Luma") + R"lm(
LM_FN LM_V2 lmSampleBasicToneField(float u, float v, uint fw, uint fh LM_CTX_DECL) {
    float fx = clamp(u * float(fw) - 0.5, 0.0, float(fw - 1u));
    float fy = clamp(v * float(fh) - 0.5, 0.0, float(fh - 1u));
    uint x0 = uint(floor(fx)), y0 = uint(floor(fy));
    uint x1 = min(x0 + 1u, fw - 1u), y1 = min(y0 + 1u, fh - 1u);
    float tx = fx - float(x0), ty = fy - float(y0);
    LM_V2 v00 = LM_BASIC_FIELD_SI(y0 * fw + x0);
    LM_V2 v10 = LM_BASIC_FIELD_SI(y0 * fw + x1);
    LM_V2 v01 = LM_BASIC_FIELD_SI(y1 * fw + x0);
    LM_V2 v11 = LM_BASIC_FIELD_SI(y1 * fw + x1);
    return LM_LERP(LM_LERP(v00, v10, tx), LM_LERP(v01, v11, tx), ty);
}
LM_FN LM_V3 lmApplyLayerBasicToneV5(LM_V3 expLin, uint layerBase, float u, float v LM_CTX_DECL) {
    uint flags = LM_DESC_U(15u);
    if ((flags & 32u) == 0u) return expLin;
    uint dims = LM_DESC_U(layerBase + 299u);
    if (dims == 0u) return expLin;
    uint fw = dims & 65535u, fh = dims >> 16u;
    LM_V2 si = lmSampleBasicToneField(u, v, fw, fh LM_CTX_ARG);
    return lmApplyBasicToneV5(expLin, si.x, si.y,
        LM_DESC_F(layerBase + 292u), LM_DESC_F(layerBase + 293u), LM_DESC_F(layerBase + 294u),
        LM_DESC_F(layerBase + 295u), LM_DESC_F(layerBase + 296u), LM_DESC_F(layerBase + 297u),
        LM_DESC_F(layerBase + 298u), (flags & 16u) != 0u);
}
)lm";
}

// 三种 shader 共用同一公式和常量；只替换语言的向量类型。
inline std::string toneControlsShader(const char* vectorType) {
    return std::string("\n#define TC_RGB ") + vectorType + R"shader(
float tcSmooth(float t) {
    t=clamp(t,0.0,1.0); return t*t*(3.0-2.0*t);
}
float tcLuminance(TC_RGB p) {
    return p.g+0.2126*(p.r-p.g)+0.0722*(p.b-p.g);
}
TC_RGB tcBlackWhite(TC_RGB pixel, float blackPoint, float whitePoint) {
    if (blackPoint==0.0 && whitePoint==0.0) return pixel;
    float y=tcLuminance(pixel);
    float offset=0.20*(blackPoint*(1.0-tcSmooth(y/0.35))+whitePoint*tcSmooth((y-0.65)/0.35));
    return clamp(pixel+offset,0.0,1.0);
}
float tcSkinMask(TC_RGB p, float maximum, float chroma, float y) {
    float hue;
    if (maximum==p.r) hue=(p.g-p.b)/chroma;
    else if (maximum==p.g) hue=(p.b-p.r)/chroma+2.0;
    else hue=(p.r-p.g)/chroma+4.0;
    hue*=60.0;
    if (hue<0.0) hue+=360.0;
    float distance=abs(hue-35.0); distance=min(distance,360.0-distance);
    float hueWeight=1.0-tcSmooth(distance/45.0);
    float lightWeight=tcSmooth((y-0.08)/0.12)*(1.0-tcSmooth((y-0.75)/0.20));
    float chromaWeight=tcSmooth((chroma-0.02)/0.08)*(1.0-tcSmooth((chroma-0.60)/0.25));
    return hueWeight*lightWeight*chromaWeight;
}
TC_RGB tcVibrance(TC_RGB p, float vibrance) {
    if (vibrance==0.0) return p;
    float maximum=max(max(p.r,p.g),p.b), minimum=min(min(p.r,p.g),p.b);
    float chroma=maximum-minimum;
    if (chroma==0.0) return p;
    bool inGamut=minimum>=0.0 && maximum<=1.0;
    if (vibrance>0.0 && !inGamut) return p;
    float y=tcLuminance(p), gain;
    if (vibrance<0.0) gain=1.0+vibrance;
    else {
        float saturation=chroma/maximum;
        float lowSaturation=(1.0-saturation)*(1.0-saturation);
        gain=1.0+vibrance*lowSaturation*(1.0-0.75*tcSkinMask(p,maximum,chroma,y));
        for (int channel=0;channel<3;++channel) {
            float difference=p[channel]-y;
            if (difference>0.0) gain=min(gain,(1.0-y)/difference);
            else if (difference<0.0) gain=min(gain,-y/difference);
        }
    }
    if (gain==1.0) return p;
    TC_RGB result=TC_RGB(y,y,y)+(p-TC_RGB(y,y,y))*gain;
    return inGamut ? clamp(result,0.0,1.0) : result;
}
float tcBasicContrastV3(float value, float amount) {
    if (amount == 0.0 || value <= 0.0 || value >= 1.0) return value;
    float exponent = exp2(clamp(amount, -1.0, 1.0) * 0.75);
    float low = pow(value, exponent);
    float high = pow(1.0 - value, exponent);
    return low / (low + high);
}
)shader" + basicContrastV5ColorShader("tc", "", vectorType, true) + R"shader(
TC_RGB tcBasicBlackWhiteV3(TC_RGB pixel, float blackPoint, float whitePoint) {
    if (blackPoint == 0.0 && whitePoint == 0.0) return pixel;
    TC_RGB result = pixel;
    if (blackPoint < 0.0) {
        float black = 0.24 * blackPoint * blackPoint;
        float scale = 1.0 / (1.0 - black);
        result = (result - TC_RGB(black, black, black)) * scale;
    } else if (blackPoint > 0.0) {
        float y = clamp(tcLuminance(result), 0.0, 1.0);
        float o = 1.0 - y;
        float o2 = o * o;
        float o7 = o2 * o2 * o2 * o;
        float black = pow(blackPoint, 1.4) * (0.15 * (1.0 - exp(-y / 0.06)) + 0.01 * o7);
        result = result * (1.0 - black) + TC_RGB(black, black, black);
    }
    if (whitePoint < 0.0) {
        float y = max(0.0, tcLuminance(result));
        result *= 1.0 / (1.0 - 0.18 * whitePoint * y);
    } else if (whitePoint > 0.0) {
        float y = max(0.0, tcLuminance(result));
        float scale = y > 0.0 ? 1.0 + 0.18 * pow(whitePoint, 1.4) * tcSmooth(y / 0.8) / y : 1.0;
        result *= scale;
    }
    return result;
}
TC_RGB tcBasicVibranceV3(TC_RGB pixel, float amount) {
    if (amount == 0.0) return pixel;
    float maximum = max(max(pixel.r, pixel.g), pixel.b);
    float minimum = min(min(pixel.r, pixel.g), pixel.b);
    float chroma = maximum - minimum;
    if (chroma <= 0.0 || maximum <= 0.0) return pixel;
    float saturation = clamp(chroma / maximum, 0.0, 1.0);
    float y = tcLuminance(pixel);
    float gain;
    if (amount < 0.0) {
        gain = 1.0 + amount * (0.95 - 0.45 * saturation * saturation);
    } else {
        if (minimum < 0.0 || maximum > 1.0) return pixel;
        float hue;
        if (maximum == pixel.r) hue = 60.0 * ((pixel.g - pixel.b) / chroma);
        else if (maximum == pixel.g) hue = 60.0 * ((pixel.b - pixel.r) / chroma + 2.0);
        else hue = 60.0 * ((pixel.r - pixel.g) / chroma + 4.0);
        if (hue < 0.0) hue += 360.0;
        float distance = min(abs(hue - 35.0), 360.0 - abs(hue - 35.0));
        float skin = (1.0 - tcSmooth(distance / 45.0)) * tcSmooth((y - 0.08) / 0.12) *
            (1.0 - tcSmooth((y - 0.75) / 0.2)) * tcSmooth((chroma - 0.02) / 0.08);
        gain = 1.0 + 2.0 * amount * (1.0 - saturation) * (1.0 - 0.6 * skin);
        for (int channel = 0; channel < 3; ++channel) {
            float difference = pixel[channel] - y;
            if (difference > 0.0) gain = min(gain, (1.0 - y) / difference);
            else if (difference < 0.0) gain = min(gain, -y / difference);
        }
    }
    return TC_RGB(y, y, y) + (pixel - TC_RGB(y, y, y)) * gain;
}
float tcBasicToneV3Gain(float light, float slope, float intercept, float highlights, float shadows) {
    if (!(light > 0.0 && light <= 3.4e38)) return 1.0;
    float sh = clamp(shadows, -1.0, 1.0);
    float hi = clamp(highlights, -1.0, 1.0);
    float logLight = log2(max(light, 1e-7) / 0.1845);
    float base = slope * logLight + intercept;
    float shadowWeight = 1.0 - tcSmooth((base + 6.0) / 7.0);
    float highlightWeight = tcSmooth((base + 1.0) / 6.0);
    return exp2(3.5 * sh * shadowWeight + 3.0 * hi * highlightWeight);
}
)shader" + basicToneV5Shader(vectorType) + R"shader(
#define RAWLAB_HS_FN
#define RAWLAB_HS_RGB TC_RGB
#define RAWLAB_HS_RGB3(r, g, b) TC_RGB((r), (g), (b))
#define RAWLAB_HS_CLAMP(x, low, high) clamp((x), (low), (high))
#define RAWLAB_HS_CLAMP01(x) clamp((x), 0.0f, 1.0f)
#define RAWLAB_HS_POW(x, y) pow((x), (y))
)shader" + RAWLAB_TONE_SHADER_TEXT(RAWLAB_HIGHLIGHTS_SHADOWS_BODY) + R"shader(
#undef RAWLAB_HS_FN
#undef RAWLAB_HS_RGB
#undef RAWLAB_HS_RGB3
#undef RAWLAB_HS_CLAMP
#undef RAWLAB_HS_CLAMP01
#undef RAWLAB_HS_POW
#undef TC_RGB
)shader";
}

#undef RAWLAB_TONE_SHADER_TEXT
#undef RAWLAB_TONE_SHADER_STR

} // namespace sony2fuji
