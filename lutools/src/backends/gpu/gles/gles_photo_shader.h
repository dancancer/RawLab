#pragma once
#include <array>
#include <cstdint>
#include <string>

#include "backends/gpu/common/dcp_look_shader.h"
#include "backends/gpu/common/photo_log_shader.h"
#include "backends/gpu/common/photo_spatial_shader.h"
#include "backends/gpu/common/photo_tone_shader.h"
#include "backends/gpu/common/photo_color_grading_shader.h"
#include "backends/gpu/common/photo_tone_curve_shader.h"
#include "backends/gpu/common/photo_color_science_shader.h"
#include "backends/gpu/common/local_masks/photo_display_v5_shader.h"
#include "backends/gpu/common/photo_gamut_shader.h"
#include "backends/gpu/common/photo_spot_heal_shader.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#include "backends/gpu/common/local_masks/gpu_brush_prefix_shader.h"
#include "backends/gpu/common/local_masks/photo_resize_v5_shader.h"

namespace sony2fuji {
inline const std::string kPhotoComputeShader = std::string(R"glsl(#version 310 es
precision highp float;
precision highp int;
)glsl") + toneControlsShader("vec3", ShaderDialect::Glsl) + colorGradingShader("vec3") + toneCurveShader("vec3") + photoLogShader(ShaderDialect::Glsl) + colorScienceShader(ShaderDialect::Glsl) + photoGamutShader(ShaderDialect::Glsl) + displayV5ExposureShader(ShaderDialect::Glsl) + R"glsl(
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer Source { float src[]; };
layout(std430, binding = 1) writeonly buffer Destination { float dst[]; };
layout(std430, binding = 2) readonly buffer AuxField { float auxField[]; };
layout(std430, binding = 3) writeonly buffer DcpInvalid { uint dcpInvalid[]; };
layout(binding = 0) uniform highp sampler3D film;
uniform uvec2 sourceSize;
uniform uvec2 destinationSize;
uniform uint sourceStartRow;
uniform uint destinationStartRow;
uniform uint pixelCount;
uniform uint outputOffset;
uniform int stage;
uniform int evalPhase;
uniform bool useLut;
uniform bool inputIsSRGB;
uniform bool inputIsFLog;
uniform bool outputIsLog;
uniform bool outputIsFLog;
uniform int lutSize;
uniform mat3 toSrgb;
uniform mat3 toFGamut;
uniform vec3 exposureWB;
uniform int displayV5ExpActive;
uniform vec3 displayV5MatRow0;
uniform vec3 displayV5MatRow1;
uniform vec3 displayV5MatRow2;
uniform float strength;
uniform vec3 domainMin;
uniform vec3 domainMax;
uniform vec4 tone; // contrast, saturation, highlights, shadows
uniform float curve;
layout(std140, binding = 0) uniform CurveParams {
    uvec4 curveCounts;
    uvec4 curveFlags;
    vec4 parametricAmps;
    vec4 parametricSplits;
    vec4 curveRanges[128];
    vec4 curveTangents[128];
};
layout(std140, binding = 1) uniform DcpParams {
    vec4 dcpInput[3];
    vec4 dcpOutput[3];
    vec4 dcpExposure;
    uvec4 dcpCalib;
    uvec4 dcpLook;
    uvec4 dcpOffsets; // lookOffset, toneOffset, dataBaseOffset, active
};
uniform bool hslActive;
uniform vec3 toneControls;
uniform vec4 colorGrading[4];
uniform vec4 colorGradingMix;
uniform vec4 hslHue[2];
uniform vec4 hslSaturation[2];
uniform vec4 hslLightness[2];
uniform int basicV3;
uniform vec3 contrastV5;
uniform vec3 basicToneV5S;
uniform vec4 basicToneV5H;
uniform vec4 vibranceV5A;
uniform vec4 vibranceV5B;
uniform int basicToneActive;
uniform uvec2 basicFieldSize;
uniform vec4 basicTone;

vec3 readPixel(uvec2 xy) {
    uint i = ((xy.y - sourceStartRow) * sourceSize.x + xy.x) * 3u;
    return vec3(src[i], src[i + 1u], src[i + 2u]);
}
float neutral(float x) {
    if (x <= 0.0) return 0.0;
    const float gray = 0.1845;
    float linear = 1.0 / (1.0 + (1.0 - gray) / gray * pow(gray / x, 1.5));
    return linear <= 0.0031308 ? 12.92 * linear : 1.055 * pow(linear, 1.0 / 2.4) - 0.055;
}
vec3 neutral3Gamut(vec3 v, bool comp, uint targetGamut) {
    vec3 c = comp ? gmCompressSceneForGamut(v, targetGamut) : v;
    return vec3(neutral(c.r), neutral(c.g), neutral(c.b));
}
vec3 neutral3(vec3 v, bool comp) {
    return neutral3Gamut(v, comp, 0u);
}
float dcpSrgbGamma(float x) {
    return x <= 0.0031308 ? 12.92 * x : 1.055 * pow(max(x, 0.0), 1.0 / 2.4) - 0.055;
}
float glSrgbToLinearSigned(float c) {
    float a = abs(c);
    float lin = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
    return c < 0.0 ? -lin : lin;
}
vec3 glConvertDisplaySrgbToTarget(vec3 displaySrgb, uint targetGamut) {
    if (targetGamut == 0u) return displaySrgb;
    vec3 lin = vec3(
        glSrgbToLinearSigned(displaySrgb.r),
        glSrgbToLinearSigned(displaySrgb.g),
        glSrgbToLinearSigned(displaySrgb.b));
    vec3 tgt = gmPreEncodeForGamut(gmLinearSrgbToTarget(lin, targetGamut), targetGamut);
    return vec3(dcpSrgbGamma(tgt.r), dcpSrgbGamma(tgt.g), dcpSrgbGamma(tgt.b));
}
#define DCP_FN
#define DCP_V3 vec3
#define DCP_V3C(x, y, z) vec3((x), (y), (z))
#define DCP_U3 uvec3
#define DCP_U3C(x, y, z) uvec3((x), (y), (z))
#define DCP_U4 uvec4
#define DCP_CTX_DECL
#define DCP_CTX_ARG
#define DCP_SRGB_GAMMA(x) dcpSrgbGamma(x)
#define DCP_NEUTRAL3(v, comp) neutral3((v), (comp))
#define DCP_NEUTRAL3_GAMUT(v, comp, g) neutral3Gamut((v), (comp), (g))
#define DCP_LINEAR_TO_TARGET(v, g) gmLinearSrgbToTarget((v), (g))
#define DCP_PREENCODE_SRGB(v) gmPreEncodeSrgb(v)
#define DCP_PREENCODE_GAMUT(v, g) gmPreEncodeForGamut((v), (g))
#define DCP_LERP3(a, b, t) mix((a), (b), (t))
#define DCP_FINITE(v) (abs((v).x) <= 3.4e38 && abs((v).y) <= 3.4e38 && abs((v).z) <= 3.4e38)
#define DCP_DATA(idx) auxField[dcpOffsets.z + (idx)]
#define DCP_MARK_INVALID (dcpInvalid[0] = 1u)
)glsl" + dcpLookShaderBody() + R"glsl(
#undef DCP_FN
#undef DCP_V3
#undef DCP_V3C
#undef DCP_U3
#undef DCP_U3C
#undef DCP_U4
#undef DCP_CTX_DECL
#undef DCP_CTX_ARG
#undef DCP_SRGB_GAMMA
#undef DCP_NEUTRAL3
#undef DCP_NEUTRAL3_GAMUT
#undef DCP_LINEAR_TO_TARGET
#undef DCP_PREENCODE_SRGB
#undef DCP_PREENCODE_GAMUT
#undef DCP_LERP3
#undef DCP_FINITE
#undef DCP_DATA
#undef DCP_MARK_INVALID
vec3 lookup(vec3 x) {
    vec3 p = clamp((x - domainMin) / (domainMax - domainMin), 0.0, 1.0) * float(lutSize - 1);
    ivec3 low = ivec3(floor(p));
    ivec3 high = min(low + 1, ivec3(lutSize - 1));
    vec3 t = p - vec3(low);
    vec3 c00 = mix(texelFetch(film, low, 0).rgb,
        texelFetch(film, ivec3(low.xy, high.z), 0).rgb, t.z);
    vec3 c01 = mix(texelFetch(film, ivec3(low.x, high.y, low.z), 0).rgb,
        texelFetch(film, ivec3(low.x, high.yz), 0).rgb, t.z);
    vec3 c10 = mix(texelFetch(film, ivec3(high.x, low.yz), 0).rgb,
        texelFetch(film, ivec3(high.x, low.y, high.z), 0).rgb, t.z);
    vec3 c11 = mix(texelFetch(film, ivec3(high.xy, low.z), 0).rgb,
        texelFetch(film, high, 0).rgb, t.z);
    return mix(mix(c00, c01, t.y), mix(c10, c11, t.y), t.x);
}
float toneCurve(float x) {
    float s = sign(curve) * pow(abs(curve), 1.2);
    vec3 points = clamp(vec3(0.25 - s * 0.2, 0.5 + s * 0.05, 0.75 + s * 0.2), 0.0, 1.0);
    x = clamp(x, 0.0, 1.0);
    if (x <= 0.25) return x * 4.0 * points.x;
    if (x <= 0.5) return mix(points.x, points.y, (x - 0.25) * 4.0);
    if (x <= 0.75) return mix(points.y, points.z, (x - 0.5) * 4.0);
    return mix(points.z, 1.0, (x - 0.75) * 4.0);
}
float customToneCurve(float x, int count, int base) {
    if (count == 0) return x;
    if (x <= curveRanges[base].x) return curveRanges[base].z;
    if (x >= curveRanges[base + count - 1].y) return curveRanges[base + count - 1].w;
    int i = 0;
    while (i + 1 < count && x > curveRanges[base + i].y) ++i;
    vec4 r = curveRanges[base + i];
    vec4 t = curveTangents[base + i];
    return pchipSegment(x, r.x, r.y, r.z, r.w, t.x, t.y);
}
float evalMasterTone(float x) {
    if (curveFlags.y != 0u) {
        x = tcParametric(x, parametricAmps.x, parametricAmps.y, parametricAmps.z, parametricAmps.w,
            parametricSplits.x, parametricSplits.y, parametricSplits.z);
    }
    if (curveCounts.x != 0u) return customToneCurve(x, int(curveCounts.x), 0);
    if (curve != 0.0) return toneCurve(x);
    return x;
}
vec3 applyHsl(vec3 pixel) {
    if (!hslActive) return pixel;
    float maximum = max(pixel.r, max(pixel.g, pixel.b));
    float minimum = min(pixel.r, min(pixel.g, pixel.b));
    float delta = maximum - minimum;
    if (delta <= 1e-6) return pixel;
    float hue = maximum == pixel.r ? 60.0 * (pixel.g - pixel.b) / delta :
        maximum == pixel.g ? 60.0 * ((pixel.b - pixel.r) / delta + 2.0) :
        60.0 * ((pixel.r - pixel.g) / delta + 4.0);
    if (hue < 0.0) hue += 360.0;
    const float centers[9] = float[9](0.0,30.0,60.0,120.0,180.0,240.0,270.0,300.0,360.0);
    int lower = 0;
    while (lower < 7 && hue >= centers[lower + 1]) ++lower;
    int upper = (lower + 1) % 8;
    float blend = (hue - centers[lower]) / (centers[lower + 1] - centers[lower]);
    blend = blend * blend * (3.0 - 2.0 * blend);
    float dh = hslHue[lower / 4][lower % 4] * (1.0 - blend) + hslHue[upper / 4][upper % 4] * blend;
    float ds = hslSaturation[lower / 4][lower % 4] * (1.0 - blend) + hslSaturation[upper / 4][upper % 4] * blend;
    float dl = hslLightness[lower / 4][lower % 4] * (1.0 - blend) + hslLightness[upper / 4][upper % 4] * blend;
    float lightness = clamp((maximum + minimum) * 0.5, 0.0, 1.0);
    float saturation = delta / max(1e-6, 1.0 - abs(2.0 * lightness - 1.0));
    float baseChroma = (1.0 - abs(2.0 * lightness - 1.0)) * clamp(saturation, 0.0, 1.0);
    float colorWeight = clamp(baseChroma * 5.0, 0.0, 1.0);
    dl *= colorWeight * colorWeight * (3.0 - 2.0 * colorWeight);
    if (dh == 0.0 && ds == 0.0 && dl == 0.0) return pixel;
    vec3 residual = vec3(0.0);
    if (minimum < 0.0 || maximum > 1.0) {
        residual = pixel - ((pixel - minimum) * (baseChroma / delta) + (lightness - baseChroma * 0.5));
    }
    hue = mod(hue + dh * 0.3 + 360.0, 360.0);
    saturation = clamp(saturation * (1.0 + ds * 0.01), 0.0, 1.0);
    float lightnessGain = exp2(dl * 0.02);
    lightness = clamp((lightness * lightnessGain) / (lightness * (lightnessGain - 1.0) + 1.0), 0.0, 1.0);
    float chroma = (2.0 * min(lightness, 1.0 - lightness)) * saturation;
    float x = chroma * (1.0 - abs(mod(hue / 60.0, 2.0) - 1.0));
    vec3 rgb = hue < 60.0 ? vec3(chroma,x,0) : hue < 120.0 ? vec3(x,chroma,0) :
        hue < 180.0 ? vec3(0,chroma,x) : hue < 240.0 ? vec3(0,x,chroma) :
        hue < 300.0 ? vec3(x,0,chroma) : vec3(chroma,0,x);
    return clamp(rgb + (lightness - chroma * 0.5), 0.0, 1.0) + residual;
}

vec2 sampleBasicToneField(uvec2 coord, uvec2 coordSize) {
    uint fw = max(1u, basicFieldSize.x);
    uint fh = max(1u, basicFieldSize.y);
    vec2 maxIdx = vec2(float(fw - 1u), float(fh - 1u));
    vec2 uv = basicTone.zw + ((vec2(coord) + 0.5) / vec2(coordSize)) * colorGradingMix.zw;
    vec2 f = clamp(uv * vec2(float(fw), float(fh)) - 0.5, vec2(0.0), maxIdx);
    uvec2 low = uvec2(floor(f));
    uvec2 high = min(low + 1u, uvec2(fw - 1u, fh - 1u));
    vec2 t = f - vec2(low);
    uint i00 = (low.y * fw + low.x) * 2u;
    uint i10 = (low.y * fw + high.x) * 2u;
    uint i01 = (high.y * fw + low.x) * 2u;
    uint i11 = (high.y * fw + high.x) * 2u;
    vec2 v00 = vec2(auxField[i00], auxField[i00 + 1u]);
    vec2 v10 = vec2(auxField[i10], auxField[i10 + 1u]);
    vec2 v01 = vec2(auxField[i01], auxField[i01 + 1u]);
    vec2 v11 = vec2(auxField[i11], auxField[i11 + 1u]);
    return mix(mix(v00, v10, t.x), mix(v01, v11, t.x), t.y);
}

vec3 evaluate(vec3 inputColor, uvec2 coord, uvec2 coordSize) {
    vec3 pixel = inputColor;
    uint targetGamut = (curveFlags.w >> 1u) & 3u;
    if (evalPhase == 6) {
        return targetGamut != 0u ? glConvertDisplaySrgbToTarget(inputColor, targetGamut) : inputColor;
    }
    if (evalPhase != 2 && evalPhase != 3 && evalPhase != 5) {
        vec3 sceneColor = toSrgb * inputColor;
        vec3 linear = csApplyCalibration(displayV5ExpActive != 0
            ? dv5ApplyDisplayV5ExpWb(sceneColor, displayV5MatRow0, displayV5MatRow1, displayV5MatRow2)
            : (sceneColor * exposureWB));
        if (basicToneActive != 0) {
            vec2 si = sampleBasicToneField(coord, coordSize);
            linear = contrastV5.x != 0.0 ? tcApplyBasicToneV5(linear, si.x, si.y, basicToneV5S.x, basicToneV5S.y, basicToneV5S.z, basicToneV5H.x, basicToneV5H.y, basicToneV5H.z, basicToneV5H.w, curveFlags.z != 0u)
                : (linear * tcBasicToneV3Gain(tcLuminance(linear), si.x, si.y, basicTone.x, basicTone.y));
        }
        if (evalPhase == 1) return linear;
        inputColor = linear;
    }
    if (evalPhase != 3) {
        vec3 linear = inputColor;
        bool isDisplay = curveFlags.z != 0u;
        bool sceneCompress = (curveFlags.w & 1u) != 0u;
        bool hasDcp = dcpOffsets.w != 0u;
        bool hasLut = !hasDcp && useLut;
        bool needSrgbLookInput = hasLut && inputIsSRGB && (targetGamut != 0u);
        vec3 baseDisplay = vec3(0.0);
        vec3 srgbLookInput = vec3(0.0);
        vec3 look = vec3(0.0);
        // Keep a single static neutral3Gamut() -> gmCompressSceneForGamut() call site
        // and a single static lookup() call site so mobile GLES drivers do not multiply
        // gamut compression loops across DCP, base display, sRGB-LUT, and log-LUT paths.
        uint stepCount = 1u + (needSrgbLookInput ? 1u : 0u) + (hasLut ? 1u : 0u);
        for (uint step = 0u; step < stepCount; ++step) {
            uint role = (step == 1u && !needSrgbLookInput) ? 2u : step;
            bool runNeutral = true;
            vec3 nIn = vec3(0.0);
            uint nGamut = targetGamut;
            bool nIsDisplay = isDisplay;
            if (role == 0u) {
                nIn = gmLinearSrgbToTarget(linear, targetGamut);
            } else if (role == 1u) {
                nIn = linear;
                nGamut = 0u;
            } else {
                vec3 lookInput = baseDisplay;
                if (inputIsSRGB) {
                    if (targetGamut != 0u) lookInput = srgbLookInput;
                } else {
                    vec3 fgamut = toFGamut * linear;
                    lookInput = vec3(
                        encodePhotoLog(fgamut.r, inputIsFLog),
                        encodePhotoLog(fgamut.g, inputIsFLog),
                        encodePhotoLog(fgamut.b, inputIsFLog));
                }
                look = lookup(lookInput);
                if (outputIsLog) {
                    vec3 decodedLook = vec3(
                        decodePhotoLog(look.r, outputIsFLog),
                        decodePhotoLog(look.g, outputIsFLog),
                        decodePhotoLog(look.b, outputIsFLog));
                    nIn = gmLinearSrgbToTarget(decodedLook, targetGamut);
                    nIsDisplay = false;
                } else {
                    runNeutral = false;
                    if (targetGamut != 0u) {
                        look = glConvertDisplaySrgbToTarget(look, targetGamut);
                    }
                }
            }
            if (runNeutral) {
                vec3 nOut = nIsDisplay
                    ? vec3(dcpSrgbGamma(nIn.r), dcpSrgbGamma(nIn.g), dcpSrgbGamma(nIn.b))
                    : neutral3Gamut(nIn, sceneCompress, nGamut);
                if (role == 0u) baseDisplay = nOut;
                else if (role == 1u) srgbLookInput = nOut;
                else look = nOut;
            }
        }
        if (hasDcp) {
            pixel = dcpApplyLookPixelWithBaseForGamut(
                linear, baseDisplay,
                dcpInput[0].xyz, dcpInput[1].xyz, dcpInput[2].xyz,
                dcpOutput[0].xyz, dcpOutput[1].xyz, dcpOutput[2].xyz,
                dcpExposure.x,
                dcpCalib, dcpLook, dcpOffsets.x, dcpOffsets.y, strength, targetGamut);
        } else {
            pixel = hasLut ? mix(baseDisplay, look, strength) : baseDisplay;
        }
        if (evalPhase == 2 || evalPhase == 4) return pixel;
    }
    vec3 lumaC = gmTargetGamutLuma(targetGamut);
    pixel = csApplyBwMixer(pixel);
    pixel = basicV3 != 0 ? tcBasicBlackWhiteV3(pixel, toneControls.x, toneControls.y)
        : tcBlackWhite(pixel, toneControls.x, toneControls.y);
    if (basicV3 == 0) {
        pixel = hsApplyHighlightsShadows(pixel, tone.z, tone.w);
    }
    bool masterActive = curveFlags.y != 0u || curveCounts.x != 0u || curve != 0.0;
    if (masterActive) {
        if (curveFlags.x != 0u) {
            vec3 pL = vec3(tcSrgbToLinear(pixel.r), tcSrgbToLinear(pixel.g), tcSrgbToLinear(pixel.b));
            float Y = tcLuminosityLinearYWithLuma(pL, lumaC.x, lumaC.z);
            float u = tcLinearToSrgb(max(0.0, Y));
            float uPrime = evalMasterTone(u);
            float Y0 = tcSrgbToLinear(evalMasterTone(0.0));
            pixel = tcLuminosityFinish(pL, Y, uPrime, Y0);
        } else {
            pixel = vec3(evalMasterTone(pixel.r), evalMasterTone(pixel.g), evalMasterTone(pixel.b));
        }
    }
    pixel.r = customToneCurve(pixel.r, int(curveCounts.y), 32);
    pixel.g = customToneCurve(pixel.g, int(curveCounts.z), 64);
    pixel.b = customToneCurve(pixel.b, int(curveCounts.w), 96);
    if (contrastV5.x != 0.0 && tone.x != 1.0) {
        pixel = tcBasicContrastV5Color(pixel, contrastV5.y, contrastV5.z, targetGamut);
    } else if (basicV3 != 0 && tone.x != 1.0) {
        pixel = vec3(tcBasicContrastV3(pixel.r, tone.x - 1.0), tcBasicContrastV3(pixel.g, tone.x - 1.0), tcBasicContrastV3(pixel.b, tone.x - 1.0));
    }
    if ((basicV3 == 0 && tone.x != 1.0) || tone.y != 1.0) {
        if (basicV3 == 0) pixel = (pixel - 0.5) * tone.x + 0.5;
        float luminance = dot(pixel, lumaC);
        pixel = vec3(luminance) + (pixel - luminance) * tone.y;
    }
    vec3 vibranced = contrastV5.x != 0.0
        ? tcBasicVibranceV5(pixel, toneControls.z, vibranceV5A, vibranceV5B, targetGamut)
        : (basicV3 != 0 ? tcBasicVibranceV3(pixel, toneControls.z) : tcVibrance(pixel, toneControls.z));
    vec3 colored = csApplySelectiveColor(csApplyPointColor(applyHsl(vibranced)));
    return cgApply(colored,
        colorGrading[0].xyz, colorGrading[0].w,
        colorGrading[1].xyz, colorGrading[1].w,
        colorGrading[2].xyz, colorGrading[2].w,
        colorGrading[3].xyz, colorGrading[3].w,
        colorGradingMix.x, colorGradingMix.y);
}
)glsl" + photoResizeV5ShaderBody("", "vec3", "", "",
        "readPixel(uvec2(uint(clamp(ix, 0, int(srcW) - 1)), uint(clamp(iy, 0, int(srcH) - 1))))") + R"glsl(
vec3 resizeLinear(uvec2 xy) {
    if (contrastV5.x != 0.0 && (destinationSize.x < sourceSize.x || destinationSize.y < sourceSize.y)) {
        return resizeAreaV5(xy.x, xy.y, sourceSize.x, sourceSize.y, destinationSize.x, destinationSize.y);
    }
    vec2 scale = vec2(destinationSize.x == 1u ? 0.0 : float(sourceSize.x - 1u) / float(destinationSize.x - 1u),
        destinationSize.y == 1u ? 0.0 : float(sourceSize.y - 1u) / float(destinationSize.y - 1u));
    vec2 p = min(vec2(xy) * scale, vec2(sourceSize - 1u));
    uvec2 low = uvec2(floor(p));
    uvec2 high = min(low + 1u, sourceSize - 1u);
    vec2 t = p - vec2(low);
    vec3 a = readPixel(low), b = readPixel(uvec2(high.x, low.y));
    vec3 c = readPixel(uvec2(low.x, high.y)), d = readPixel(high);
    return mix(mix(a, b, t.x), mix(c, d, t.x), t.y);
}
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= pixelCount) return;
    uvec2 xy = uvec2(i % destinationSize.x, destinationStartRow + i / destinationSize.x);
    bool sameSize = all(equal(sourceSize, destinationSize));
    bool needsEval = (stage == 1 || stage == 2 || stage == 3);
    vec3 value = vec3(0.0);
    if (!needsEval) {
        value = sameSize ? readPixel(xy) : resizeLinear(xy);
    } else {
        // Keep a single static evaluate() call site so mobile GLES drivers (Mali/Immortalis/Adreno)
        // do not inline evaluate() 6x across stage branches and 4 bilinear taps.
        // FINAL (stage == 2, resized) evaluates 4 source taps before bilinear mix;
        // PREVIEW (stage == 3) resizes linear input first, then evaluates once.
        bool evalFour = (stage == 2) && !sameSize;
        uvec2 low = uvec2(0u);
        uvec2 high = uvec2(0u);
        vec2 t = vec2(0.0);
        vec3 singleInput = vec3(0.0);
        uvec2 singleCoordSize = (stage == 2) ? sourceSize : destinationSize;
        if (evalFour) {
            vec2 scale = vec2(destinationSize.x == 1u ? 0.0 : float(sourceSize.x - 1u) / float(destinationSize.x - 1u),
                destinationSize.y == 1u ? 0.0 : float(sourceSize.y - 1u) / float(destinationSize.y - 1u));
            vec2 p = min(vec2(xy) * scale, vec2(sourceSize - 1u));
            low = uvec2(floor(p));
            high = min(low + 1u, sourceSize - 1u);
            t = p - vec2(low);
        } else {
            singleInput = (stage == 3 && !sameSize) ? resizeLinear(xy) : readPixel(xy);
        }
        uint tapCount = evalFour ? 4u : 1u;
        vec3 c0 = vec3(0.0), c1 = vec3(0.0), c2 = vec3(0.0), c3 = vec3(0.0);
        for (uint tap = 0u; tap < tapCount; ++tap) {
            uvec2 tapCoord = xy;
            uvec2 tapSize = singleCoordSize;
            vec3 tapColor = singleInput;
            if (evalFour) {
                tapCoord = tap == 0u ? low
                    : (tap == 1u ? uvec2(high.x, low.y)
                    : (tap == 2u ? uvec2(low.x, high.y) : high));
                tapSize = sourceSize;
                tapColor = readPixel(tapCoord);
            }
            vec3 ev = evaluate(tapColor, tapCoord, tapSize);
            if (tap == 0u) c0 = ev;
            else if (tap == 1u) c1 = ev;
            else if (tap == 2u) c2 = ev;
            else c3 = ev;
        }
        value = evalFour ? mix(mix(c0, c1, t.x), mix(c2, c3, t.x), t.y) : c0;
    }
    uint outIndex = (outputOffset + i) * 3u;
    dst[outIndex] = value.r; dst[outIndex + 1u] = value.g; dst[outIndex + 2u] = value.b;
}
)glsl";

inline const std::string kPhotoSpatialShader = std::string(R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer SpatialSrc { float spSrc[]; };
layout(std430, binding = 1) writeonly buffer SpatialDst { float spDst[]; };
layout(std430, binding = 2) readonly buffer SpatialAux { float spAux[]; };
layout(std430, binding = 3) readonly buffer SpatialField { float spField[]; };
layout(std140, binding = 0) uniform SpatialParams {
    uvec4 dims;       // width, height, rowOffset, rows
    uvec4 bandInfo;   // srcRowOffset, auxRowOffset, radius, stage
    vec4 sharpenCfg;  // strength (detailGain for sharpen v2), coring, maskLow, maskSpan
    vec4 defringeCfg; // purpleNorm, purpleCenter, greenNorm, greenCenter
    vec4 spAirlight;  // r, g, b, minTransmission
    uvec4 spFlags;    // basicV3, fieldWidth, fieldHeight, fieldOffset
    uvec4 spBandDims; // srcRows, auxRows, dstWidth, dstHeight
    vec4 spWeights[7];
    vec4 spRoiRect;
};

vec3 spLoadSrc(int x, int y) {
    uint cx = uint(clamp(x, 0, int(dims.x) - 1));
    int minY = int(bandInfo.x);
    int maxY = minY + int(max(1u, spBandDims.x)) - 1;
    uint cy = uint(clamp(y, minY, maxY));
    uint idx = ((cy - bandInfo.x) * dims.x + cx) * 3u;
    return vec3(spSrc[idx], spSrc[idx + 1u], spSrc[idx + 2u]);
}
vec3 spLoadAux(int x, int y) {
    uint cx = uint(clamp(x, 0, int(dims.x) - 1));
    int minY = int(bandInfo.y);
    int maxY = minY + int(max(1u, spBandDims.y)) - 1;
    uint cy = uint(clamp(y, minY, maxY));
    uint idx = ((cy - bandInfo.y) * dims.x + cx) * 3u;
    return vec3(spAux[idx], spAux[idx + 1u], spAux[idx + 2u]);
}
float spReadWeight(uint idx) {
    vec4 wv = spWeights[idx >> 2u];
    uint lane = idx & 3u;
    return lane == 0u ? wv.x : (lane == 1u ? wv.y : (lane == 2u ? wv.z : wv.w));
}

#define SP_V5_UNIFIED 1
#define SP_FN
#define SP_V3 vec3
#define SP_V3C(x, y, z) vec3((x), (y), (z))
#define SP_CTX_DECL
#define SP_CTX_ARG
#define SP_SRC(ix, iy) spLoadSrc((ix), (iy))
#define SP_AUX(ix, iy) spLoadAux((ix), (iy))
#define SP_FIELD(idx) spField[(idx)]
#define SP_FINITE(v) (abs((v).x) <= 3.4e38 && abs((v).y) <= 3.4e38 && abs((v).z) <= 3.4e38)
#define SP_WEIGHT(idx) spReadWeight(idx)
#define SP_WIDTH dims.x
#define SP_HEIGHT dims.y
#define SP_RADIUS bandInfo.z
#define SP_STRENGTH sharpenCfg.x
#define SP_SHARPEN_CORING sharpenCfg.y
#define SP_SHARPEN_MASK_LOW sharpenCfg.z
#define SP_SHARPEN_MASK_SPAN sharpenCfg.w
#define SP_PURPLE_NORM defringeCfg.x
#define SP_PURPLE_CENTER defringeCfg.y
#define SP_GREEN_NORM defringeCfg.z
#define SP_GREEN_CENTER defringeCfg.w
#define SP_AIRLIGHT spAirlight
#define SP_FLAGS spFlags
#define SP_ROI_RECT spRoiRect
)glsl") + photoSpatialShaderBody() + R"glsl(
#undef SP_FN
#undef SP_V3
#undef SP_V3C
#undef SP_CTX_DECL
#undef SP_CTX_ARG
#undef SP_SRC
#undef SP_AUX
#undef SP_FIELD
#undef SP_FINITE
#undef SP_WEIGHT
#undef SP_WIDTH
#undef SP_HEIGHT
#undef SP_RADIUS
#undef SP_STRENGTH
#undef SP_SHARPEN_CORING
#undef SP_SHARPEN_MASK_LOW
#undef SP_SHARPEN_MASK_SPAN
#undef SP_PURPLE_NORM
#undef SP_PURPLE_CENTER
#undef SP_GREEN_NORM
#undef SP_GREEN_CENTER
#undef SP_AIRLIGHT
#undef SP_FLAGS
#undef SP_ROI_RECT

void main() {
    uint i = gl_GlobalInvocationID.x;
    uint count = dims.x * dims.w;
    if (i >= count) return;
    int x = int(i % dims.x);
    int y = int(i / dims.x + dims.z);
    vec3 outCol;
    uint st = bandInfo.w;
    if (st == 0u) outCol = spDefringePixel(x, y);
    else if (st == 9u || ((st == 1u || st == 2u) && (spFlags.x & 2u) != 0u)) outCol = spBasicV5PostPixel(x, y, st);
    else if (st == 1u) outCol = spDehazePixel(x, y);
    else if (st == 2u) outCol = spClarityPixel(x, y);
    else if (st == 3u) outCol = spTextureBlurHPixel(x, y);
    else if (st == 4u) outCol = spTextureApplyVPixel(x, y);
    else if (st == 5u) outCol = spSharpenPrepHPixel(x, y);
    else if (st == 6u) outCol = spSharpenPrepVPixel(x, y);
    else if (st == 7u) outCol = spSharpenMaskHPixel(x, y);
    else outCol = spSharpenApplyPixel(x, y);
    uint outIdx = i * 3u;
    spDst[outIdx] = outCol.x;
    spDst[outIdx + 1u] = outCol.y;
    spDst[outIdx + 2u] = outCol.z;
}
)glsl";

inline const char* kPhotoBasicFieldShader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;

layout(std430, binding = 0) readonly buffer SrcPixels { float srcPixels[]; };
layout(std430, binding = 1) buffer FieldA { float fieldA[]; };
layout(std430, binding = 2) buffer FieldB { float fieldB[]; };

layout(std140, binding = 0) uniform BasicFieldParams {
    uvec4 bfDims;     // srcW, srcH, gw, gh
    uvec4 bfFlags;    // radius, stage, hasMatrix, pad
    vec4 bfRow0;
    vec4 bfRow1;
    vec4 bfRow2;
    vec4 bfWb;
};

float bfPixelLogLuma(uint x, uint y) {
    uint w = bfDims.x;
    uint off = (y * w + x) * 3u;
    vec3 p = vec3(srcPixels[off], srcPixels[off + 1u], srcPixels[off + 2u]);
    if ((bfFlags.z & 1u) != 0u) {
        p = vec3(dot(bfRow0.xyz, p), dot(bfRow1.xyz, p), dot(bfRow2.xyz, p)) * bfWb.xyz;
    }
    float lum = p.y + 0.2126 * (p.x - p.y) + 0.0722 * (p.z - p.y);
    if ((bfFlags.z & 2u) != 0u) {
        float safeY = (lum > 0.0 && lum <= 3.4e38) ? lum : 0.0;
        return safeY <= 0.0 ? -20.81518939 : (safeY <= 1.0 ? clamp(0.666666667 * log2(max((4.420054201 * safeY * 0.994556582) / (1.0 - safeY * 0.994556582), 1e-20)), -20.81518939, 6.43830728) : (log2(safeY) + 6.43830728));
    }
    float safe = (abs(lum) <= 3.4e38) ? max(lum, 1e-7) : 1e-7;
    return log2(safe / 0.1845);
}

void main() {
    uint gid = gl_GlobalInvocationID.x;
    uint gw = bfDims.z;
    uint gh = bfDims.w;
    uint count = gw * gh;
    if (gid >= count) return;
    uint x = gid % gw;
    uint y = gid / gw;
    uint stage = bfFlags.y;
    int r = int(bfFlags.x);

    if (stage == 0u) {
        uint srcW = bfDims.x;
        uint srcH = bfDims.y;
        float sx = float(srcW) / float(gw);
        float sy = float(srcH) / float(gh);
        float invArea = 1.0 / (sx * sy);
        float left = float(x) * sx;
        float right = float(x + 1u) * sx;
        float top = float(y) * sy;
        float bottom = float(y + 1u) * sy;
        int iy0 = int(floor(top));
        int iy1 = min(int(srcH), int(ceil(bottom)));
        int ix0 = int(floor(left));
        int ix1 = min(int(srcW), int(ceil(right)));
        float sum = 0.0;
        for (int iy = iy0; iy < iy1; ++iy) {
            float wy = min(bottom, float(iy + 1)) - max(top, float(iy));
            for (int ix = ix0; ix < ix1; ++ix) {
                float wx = min(right, float(ix + 1)) - max(left, float(ix));
                sum += (wx * wy) * bfPixelLogLuma(uint(ix), uint(iy));
            }
        }
        fieldA[gid] = sum * invArea;
        return;
    }

    if (stage == 1u) {
        int startX = max(0, int(x) - r);
        int endX = min(int(gw) - 1, int(x) + r);
        float sumG = 0.0;
        float sumGG = 0.0;
        uint rowBase = y * gw;
        for (int ix = startX; ix <= endX; ++ix) {
            float v = fieldA[rowBase + uint(ix)];
            sumG += v;
            sumGG += v * v;
        }
        float inv = 1.0 / float(endX - startX + 1);
        fieldB[gid * 2u] = sumG * inv;
        fieldB[gid * 2u + 1u] = sumGG * inv;
        return;
    }

    if (stage == 2u) {
        int startY = max(0, int(y) - r);
        int endY = min(int(gh) - 1, int(y) + r);
        float sumI = 0.0;
        float sumII = 0.0;
        for (int iy = startY; iy <= endY; ++iy) {
            uint p = (uint(iy) * gw + x) * 2u;
            sumI += fieldB[p];
            sumII += fieldB[p + 1u];
        }
        float inv = 1.0 / float(endY - startY + 1);
        float meanI = sumI * inv;
        float meanII = sumII * inv;
        float variance = max(0.0, meanII - meanI * meanI);
        float slope = variance / (variance + bfRow0.w);
        float intercept = meanI * (1.0 - slope);
        fieldA[gid * 2u] = slope;
        fieldA[gid * 2u + 1u] = intercept;
        return;
    }

    if (stage == 3u) {
        int startX = max(0, int(x) - r);
        int endX = min(int(gw) - 1, int(x) + r);
        vec2 sum = vec2(0.0);
        uint rowBase = y * gw;
        for (int ix = startX; ix <= endX; ++ix) {
            uint p = (rowBase + uint(ix)) * 2u;
            sum += vec2(fieldA[p], fieldA[p + 1u]);
        }
        vec2 mean = sum / float(endX - startX + 1);
        fieldB[gid * 2u] = mean.x;
        fieldB[gid * 2u + 1u] = mean.y;
        return;
    }

    if (stage == 4u) {
        int startY = max(0, int(y) - r);
        int endY = min(int(gh) - 1, int(y) + r);
        vec2 sum = vec2(0.0);
        for (int iy = startY; iy <= endY; ++iy) {
            uint p = (uint(iy) * gw + x) * 2u;
            sum += vec2(fieldB[p], fieldB[p + 1u]);
        }
        vec2 mean = sum / float(endY - startY + 1);
        fieldA[gid * 2u] = mean.x;
        fieldA[gid * 2u + 1u] = mean.y;
        return;
    }

    if (stage == 5u) {
        float slope = (bfFlags.w != 0u) ? fieldA[gid * 2u] : fieldB[gid * 2u];
        float intercept = (bfFlags.w != 0u) ? fieldA[gid * 2u + 1u] : fieldB[gid * 2u + 1u];
        fieldA[gid * 2u] = slope;
        fieldA[gid * 2u + 1u] = intercept + bfWb.w * (1.0 - slope);
        return;
    }
}
)glsl";

inline const std::string kPhotoAtmoShader = std::string(R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;

layout(std430, binding = 0) buffer AtmoBuf0 { float buf0[]; };
layout(std430, binding = 1) buffer AtmoBuf1 { float buf1[]; };
layout(std430, binding = 2) buffer AtmoBuf2 { float buf2[]; };
layout(std430, binding = 3) buffer AtmoBuf3 { uint buf3[]; };

layout(std140, binding = 0) uniform AtmoParams {
    uvec4 atDims;     // srcW, srcH, aw, ah
    uvec4 atCfg;      // radius, stage, versionFlags(bit0=v3, bit1=v5, bit2=max), topCount
    uvec4 atExtra;    // airOffset, clearCount, targetGamut, pad1
    vec4 atScalars;   // eps, minTrans, pad0, pad1
};

shared uint gsHist[2048];
shared vec4 gsAirAbove[128];
shared vec4 gsAirEq[128];

float atSrgbDecode(float c) { float x = clamp(c, 0.0, 1.0); return x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4); }
float atLuma(vec3 p) { return p.y + 0.2126 * (p.x - p.y) + 0.0722 * (p.z - p.y); }
float atSmooth(float x) { float t = clamp(x, 0.0, 1.0); return t * t * (3.0 - 2.0 * t); }
)glsl") + photoAtmoV5ProPhotoShader("", "vec3", "vec3") + photoAtmoClarityV5HelpersShader("", "vec3", "vec3") + photoAtmoTexV5HelpersShader("", "vec3", "vec3") + R"glsl(
void main() {
    uint gid = gl_GlobalInvocationID.x;
    uint lid = gl_LocalInvocationID.x;
    uint stage = atCfg.y;
    uint aw = atDims.z;
    uint ah = atDims.w;
    uint plane = aw * ah;

    // Stage 0: downsample src (buf0) -> Analysis vec4(r,g,b,luma) (buf1) + minRGB (buf2)
    if (stage == 0u) {
        if (gid >= plane) return;
        uint srcW = atDims.x, srcH = atDims.y, x = gid % aw, y = gid / aw;
        float sx = float(srcW) / float(aw), sy = float(srcH) / float(ah), invArea = 1.0 / (sx * sy);
        float left = float(x) * sx, right = float(x + 1u) * sx, top = float(y) * sy, bottom = float(y + 1u) * sy;
        int iy0 = int(floor(top)), iy1 = min(int(srcH), int(ceil(bottom))), ix0 = int(floor(left)), ix1 = min(int(srcW), int(ceil(right)));
        bool isClV5 = (atCfg.z & 4u) != 0u;
        vec3 sum = vec3(0.0); float accL = 0.0, accE = 0.0;
        for (int iy = iy0; iy < iy1; ++iy) {
            float wy = min(bottom, float(iy + 1)) - max(top, float(iy)); uint rowBase = uint(iy) * srcW;
            for (int ix = ix0; ix < ix1; ++ix) {
                float w = (min(right, float(ix + 1)) - max(left, float(ix))) * wy; uint off = (rowBase + uint(ix)) * 3u;
                vec3 px = vec3(buf0[off], buf0[off + 1u], buf0[off + 2u]);
                if (isClV5) { float yv = atmoClarityV5Luma(vec3(atmoTexV5Decode(px.x), atmoTexV5Decode(px.y), atmoTexV5Decode(px.z)), atExtra.z); accL += w * atmoClarityV5LogL(yv); accE += w * atmoEncodeSrgb(clamp(yv, 0.0, 1.0)); }
                else sum += vec3(atSrgbDecode(px.x), atSrgbDecode(px.y), atSrgbDecode(px.z)) * w;
            }
        }
        if (isClV5) { buf1[gid] = accL * invArea; buf1[plane + gid] = accE * invArea; return; }
        vec3 lin = sum * invArea; uint outOff = gid * 4u;
        if ((atCfg.z & 2u) != 0u) {
            vec3 pp = atmoToEncodedProPhoto(lin, atExtra.z);
            buf1[outOff] = pp.x; buf1[outOff + 1u] = pp.y; buf1[outOff + 2u] = pp.z;
            buf1[outOff + 3u] = 0.288 * pp.x + 0.712 * pp.y;
            buf2[gid] = min(pp.x, min(pp.y, pp.z)); return;
        }
        buf1[outOff] = lin.x;
        buf1[outOff + 1u] = lin.y;
        buf1[outOff + 2u] = lin.z;
        buf1[outOff + 3u] = atLuma(lin);
        buf2[gid] = min(lin.x, min(lin.y, lin.z));
        return;
    }

    // Stage 1: minH/maxH (buf2 -> buf3 as floatBits)
    if (stage == 1u) {
        if (gid >= plane) return;
        uint x = gid % aw, y = gid / aw;
        int r = int(atCfg.x), startX = max(0, int(x) - r), endX = min(int(aw) - 1, int(x) + r);
        uint rowBase = y * aw;
        float mv = buf2[rowBase + uint(startX)];
        bool isMax = (atCfg.z & 4u) != 0u;
        for (int ix = startX + 1; ix <= endX; ++ix) mv = isMax ? max(mv, buf2[rowBase + uint(ix)]) : min(mv, buf2[rowBase + uint(ix)]);
        buf3[gid] = floatBitsToUint(mv);
        return;
    }

    // Stage 2: minV/maxV (buf3 as floatBits -> buf2)
    if (stage == 2u) {
        if (gid >= plane) return;
        uint x = gid % aw, y = gid / aw;
        int r = int(atCfg.x), startY = max(0, int(y) - r), endY = min(int(ah) - 1, int(y) + r);
        float mv = uintBitsToFloat(buf3[uint(startY) * aw + x]);
        bool isMax = (atCfg.z & 4u) != 0u;
        for (int iy = startY + 1; iy <= endY; ++iy) mv = isMax ? max(mv, uintBitsToFloat(buf3[uint(iy) * aw + x])) : min(mv, uintBitsToFloat(buf3[uint(iy) * aw + x]));
        buf2[gid] = mv;
        return;
    }

    // Stage 15: zero buf3[0..clearCount-1]
    if (stage == 15u) {
        if (gid < atExtra.y) {
            buf3[gid] = 0u;
        }
        return;
    }

    // Stage 3: dark histogram (buf2 -> buf3[0..2047])
    if (stage == 3u) {
        for (uint b = lid; b < 2048u; b += 128u) {
            gsHist[b] = 0u;
        }
        barrier();
        if (gid < plane) {
            int bin = clamp(int(floor(clamp(buf2[gid], 0.0, 1.0) * 2047.0 + 0.5)), 0, 2047);
            atomicAdd(gsHist[uint(bin)], 1u);
        }
        barrier();
        for (uint b = lid; b < 2048u; b += 128u) {
            uint c = gsHist[b];
            if (c > 0u) {
                atomicAdd(buf3[b], c);
            }
        }
        return;
    }

    // Stage 4: single workgroup computes exact topCount threshold + airlight -> buf3[airOffset..+2]
    if (stage == 4u) {
        if (gl_WorkGroupID.x > 0u) return;
        uint topCount = max(1u, atCfg.w);
        if (topCount == 1u) {
            float bestVal = -1e30;
            uint bestIdx = 0u;
            for (uint i = lid; i < plane; i += 128u) {
                float v = buf2[i];
                if (v > bestVal || (v == bestVal && i < bestIdx)) {
                    bestVal = v;
                    bestIdx = i;
                }
            }
            gsAirAbove[lid] = vec4(bestVal, 0.0, 0.0, 0.0);
            gsHist[lid] = bestIdx;
            barrier();
            for (uint stride = 64u; stride > 0u; stride >>= 1u) {
                if (lid < stride) {
                    float vOther = gsAirAbove[lid + stride].x;
                    uint iOther = gsHist[lid + stride];
                    float vSelf = gsAirAbove[lid].x;
                    uint iSelf = gsHist[lid];
                    if (vOther > vSelf || (vOther == vSelf && iOther < iSelf)) {
                        gsAirAbove[lid].x = vOther;
                        gsHist[lid] = iOther;
                    }
                }
                barrier();
            }
            if (lid == 0u) {
                uint idx = gsHist[0];
                vec3 air = vec3(buf1[idx * 4u], buf1[idx * 4u + 1u], buf1[idx * 4u + 2u]);
                float gray = atLuma(air);
                vec3 airlight = ((atCfg.z & 2u) != 0u) ? max(air, vec3(0.05)) : clamp(vec3(0.85 * gray) + 0.15 * air, vec3(0.1), vec3(0.95));
                uint ao = atExtra.x;
                buf3[ao] = floatBitsToUint(airlight.x);
                buf3[ao + 1u] = floatBitsToUint(airlight.y);
                buf3[ao + 2u] = floatBitsToUint(airlight.z);
            }
            return;
        }
        if (lid == 0u) {
            uint acc = 0u;
            int thresh = 0;
            for (int b = 2047; b >= 0; --b) {
                uint c = buf3[uint(b)];
                if (acc + c >= topCount) {
                    thresh = b;
                    break;
                }
                acc += c;
            }
            gsHist[0] = uint(thresh);
        }
        barrier();
        int threshBin = int(gsHist[0]);
        barrier();
        float lo = max(0.0, (float(threshBin) - 0.5) / 2047.0);
        float hi = min(1.0, (float(threshBin) + 0.5) / 2047.0);
        float threshVal = lo;
        uint needEqFinal = 0u;
        for (int it = 0; it < 20; ++it) {
            float mid = 0.5 * (lo + hi);
            uint cg = 0u;
            uint ce = 0u;
            for (uint i = lid; i < plane; i += 128u) {
                float v = clamp(buf2[i], 0.0, 1.0);
                if (v > mid) ++cg;
                else if (v == mid) ++ce;
            }
            gsHist[lid] = cg;
            gsHist[128u + lid] = ce;
            barrier();
            for (uint s = 64u; s > 0u; s >>= 1u) {
                if (lid < s) {
                    gsHist[lid] += gsHist[lid + s];
                    gsHist[128u + lid] += gsHist[128u + lid + s];
                }
                barrier();
            }
            uint totG = gsHist[0];
            uint totE = gsHist[128u];
            barrier();
            if (totG >= topCount) {
                lo = mid;
                threshVal = mid;
                needEqFinal = 0u;
            } else if (totG + totE >= topCount) {
                threshVal = mid;
                needEqFinal = topCount - totG;
                lo = mid;
                hi = mid;
                break;
            } else {
                hi = mid;
                threshVal = mid;
                needEqFinal = topCount - totG;
            }
        }
        vec3 sumAbove = vec3(0.0);
        float cntAbove = 0.0;
        vec3 sumEq = vec3(0.0);
        float cntEq = 0.0;
        for (uint i = lid; i < plane; i += 128u) {
            float v = clamp(buf2[i], 0.0, 1.0);
            if (v > threshVal) {
                uint off = i * 4u;
                sumAbove += vec3(buf1[off], buf1[off + 1u], buf1[off + 2u]);
                cntAbove += 1.0;
            } else if (v == threshVal) {
                uint off = i * 4u;
                sumEq += vec3(buf1[off], buf1[off + 1u], buf1[off + 2u]);
                cntEq += 1.0;
            }
        }
        gsAirAbove[lid] = vec4(sumAbove, cntAbove);
        gsAirEq[lid] = vec4(sumEq, cntEq);
        barrier();
        for (uint stride = 64u; stride > 0u; stride >>= 1u) {
            if (lid < stride) {
                gsAirAbove[lid] += gsAirAbove[lid + stride];
                gsAirEq[lid] += gsAirEq[lid + stride];
            }
            barrier();
        }
        if (lid == 0u) {
            vec4 totAbove = gsAirAbove[0];
            vec4 totEq = gsAirEq[0];
            float needEq = max(0.0, float(topCount) - totAbove.w);
            float eqScale = totEq.w > 0.0 ? min(1.0, needEq / totEq.w) : 0.0;
            vec3 air = (totAbove.xyz + totEq.xyz * eqScale) / float(topCount);
            float gray = atLuma(air);
            vec3 airlight = ((atCfg.z & 2u) != 0u) ? max(air, vec3(0.05)) : clamp(vec3(0.85 * gray) + 0.15 * air, vec3(0.1), vec3(0.95));
            uint ao = atExtra.x;
            buf3[ao] = floatBitsToUint(airlight.x);
            buf3[ao + 1u] = floatBitsToUint(airlight.y);
            buf3[ao + 2u] = floatBitsToUint(airlight.z);
        }
        return;
    }

    // Stage 5: normDark (buf1 + airlight in buf3 -> buf2)
    if (stage == 5u) {
        if (gid >= plane) return;
        uint ao = atExtra.x;
        vec3 air = vec3(uintBitsToFloat(buf3[ao]), uintBitsToFloat(buf3[ao + 1u]), uintBitsToFloat(buf3[ao + 2u]));
        uint off = gid * 4u;
        vec3 p = vec3(buf1[off], buf1[off + 1u], buf1[off + 2u]);
        buf2[gid] = min(p.x / air.x, min(p.y / air.y, p.z / air.z));
        return;
    }

    // Stage 6: dehazeGuideBoxH: reads luma (buf1[off+3]) and rawDark (buf2), writes vec4(mI, mII, mP, mIP) -> buf0
    if (stage == 6u) {
        if (gid >= plane) return;
        uint x = gid % aw;
        uint y = gid / aw;
        int r = int(atCfg.x);
        int startX = max(0, int(x) - r);
        int endX = min(int(aw) - 1, int(x) + r);
        vec4 sum = vec4(0.0);
        uint rowBase = y * aw;
        float minTrans = atScalars.y;
        for (int ix = startX; ix <= endX; ++ix) {
            uint idx = rowBase + uint(ix);
            float I = buf1[idx * 4u + 3u];
            float P = ((atCfg.z & 2u) != 0u) ? buf2[idx] : clamp(1.0 - 0.85 * buf2[idx], minTrans, 1.0);
            sum += vec4(I, I * I, P, I * P);
        }
        vec4 m = sum / float(endX - startX + 1);
        uint outOff = gid * 4u;
        buf0[outOff] = m.x;
        buf0[outOff + 1u] = m.y;
        buf0[outOff + 2u] = m.z;
        buf0[outOff + 3u] = m.w;
        return;
    }

    // Stage 7: guideBoxV_Solve: reads vec4(mI, mII, mP, mIP) from buf0 -> writes vec4(a, b, varI, 0) as floatBits to buf3
    if (stage == 7u) {
        if (gid >= plane) return;
        uint x = gid % aw;
        uint y = gid / aw;
        int r = int(atCfg.x);
        int startY = max(0, int(y) - r);
        int endY = min(int(ah) - 1, int(y) + r);
        vec4 sum = vec4(0.0);
        for (int iy = startY; iy <= endY; ++iy) {
            uint off = (uint(iy) * aw + x) * 4u;
            sum += vec4(buf0[off], buf0[off + 1u], buf0[off + 2u], buf0[off + 3u]);
        }
        vec4 m = sum / float(endY - startY + 1);
        float cov = m.y - m.x * m.x;
        float varI = max(0.0, cov);
        float covIP = m.w - m.x * m.z;
        float a = covIP / (varI + atScalars.x);
        float b = m.z - a * m.x;
        uint outOff = gid * 4u;
        buf3[outOff] = floatBitsToUint(a);
        buf3[outOff + 1u] = floatBitsToUint(b);
        buf3[outOff + 2u] = floatBitsToUint(varI);
        buf3[outOff + 3u] = 0u;
        return;
    }

    // Stage 8: guideAB_H: reads buf3(a,b,varI,0) -> writes buf0(meanH_a, meanH_b, varI, 0)
    if (stage == 8u) {
        if (gid >= plane) return;
        uint x = gid % aw;
        uint y = gid / aw;
        int r = int(atCfg.x);
        int startX = max(0, int(x) - r);
        int endX = min(int(aw) - 1, int(x) + r);
        vec2 sum = vec2(0.0);
        uint rowBase = y * aw;
        for (int ix = startX; ix <= endX; ++ix) {
            uint off = (rowBase + uint(ix)) * 4u;
            sum += vec2(uintBitsToFloat(buf3[off]), uintBitsToFloat(buf3[off + 1u]));
        }
        vec2 m = sum / float(endX - startX + 1);
        uint outOff = gid * 4u;
        buf0[outOff] = m.x;
        buf0[outOff + 1u] = m.y;
        buf0[outOff + 2u] = uintBitsToFloat(buf3[outOff + 2u]);
        buf0[outOff + 3u] = 0.0;
        return;
    }

    // Stage 9: dehazePackOut: reads buf0(meanH_a, meanH_b, varI) + buf3(airlight) -> writes planar buf2[slope, intercept, var, airRGB]
    if (stage == 9u) {
        if (gid >= plane) return;
        uint x = gid % aw;
        uint y = gid / aw;
        int r = int(atCfg.x);
        int startY = max(0, int(y) - r);
        int endY = min(int(ah) - 1, int(y) + r);
        vec2 sum = vec2(0.0);
        for (int iy = startY; iy <= endY; ++iy) {
            uint off = (uint(iy) * aw + x) * 4u;
            sum += vec2(buf0[off], buf0[off + 1u]);
        }
        vec2 m = sum / float(endY - startY + 1);
        float varI = buf0[gid * 4u + 2u];
        buf2[gid] = m.x;
        buf2[plane + gid] = m.y;
        buf2[plane * 2u + gid] = varI;
        if (gid == 0u) {
            uint ao = atExtra.x;
            buf2[plane * 3u] = uintBitsToFloat(buf3[ao]);
            buf2[plane * 3u + 1u] = uintBitsToFloat(buf3[ao + 1u]);
            buf2[plane * 3u + 2u] = uintBitsToFloat(buf3[ao + 2u]);
        }
        return;
    }

    // Stage 10: clarityInit: reads Analysis luma (buf1[off+3]) -> buf2
    if (stage == 10u) {
        if (gid >= plane) return;
        float lum = buf1[gid * 4u + 3u];
        buf2[gid] = (atCfg.z != 0u) ? sqrt(max(lum, 0.0)) : lum;
        return;
    }

    // Stage 11: box1H (buf2 -> buf3 as floatBits)
    if (stage == 11u) {
        if (gid >= plane) return;
        uint x = gid % aw;
        uint y = gid / aw;
        int r = int(atCfg.x);
        int startX = max(0, int(x) - r);
        int endX = min(int(aw) - 1, int(x) + r);
        float sum = 0.0;
        uint rowBase = y * aw;
        for (int ix = startX; ix <= endX; ++ix) {
            sum += buf2[rowBase + uint(ix)];
        }
        buf3[gid] = floatBitsToUint(sum / float(endX - startX + 1));
        return;
    }

    // Stage 12: box1V (buf3 as floatBits -> buf2)
    if (stage == 12u) {
        if (gid >= plane) return;
        uint x = gid % aw;
        uint y = gid / aw;
        int r = int(atCfg.x);
        int startY = max(0, int(y) - r);
        int endY = min(int(ah) - 1, int(y) + r);
        float sum = 0.0;
        for (int iy = startY; iy <= endY; ++iy) {
            sum += uintBitsToFloat(buf3[uint(iy) * aw + x]);
        }
        buf2[gid] = sum / float(endY - startY + 1);
        return;
    }

    // Stage 13: selfGuideBoxH (buf2 -> buf0 vec4(mI, mII, mI, mII))
    if (stage == 13u) {
        if (gid >= plane) return;
        uint x = gid % aw;
        uint y = gid / aw;
        int r = int(atCfg.x);
        int startX = max(0, int(x) - r);
        int endX = min(int(aw) - 1, int(x) + r);
        vec2 sum = vec2(0.0);
        uint rowBase = y * aw;
        for (int ix = startX; ix <= endX; ++ix) {
            float v = buf2[rowBase + uint(ix)];
            sum += vec2(v, v * v);
        }
        vec2 m = sum / float(endX - startX + 1);
        uint outOff = gid * 4u;
        buf0[outOff] = m.x;
        buf0[outOff + 1u] = m.y;
        buf0[outOff + 2u] = m.x;
        buf0[outOff + 3u] = m.y;
        return;
    }

    // Stage 14: clarityPackOut: reads buf0(meanH_a, meanH_b, varI) + buf2(medium) -> writes planar buf3[medium, residual]
    if (stage == 14u) {
        if (gid >= plane) return;
        uint x = gid % aw;
        uint y = gid / aw;
        int r = int(atCfg.x);
        int startY = max(0, int(y) - r);
        int endY = min(int(ah) - 1, int(y) + r);
        vec2 sum = vec2(0.0);
        for (int iy = startY; iy <= endY; ++iy) {
            uint off = (uint(iy) * aw + x) * 4u;
            sum += vec2(buf0[off], buf0[off + 1u]);
        }
        vec2 m = sum / float(endY - startY + 1);
        float varI = buf0[gid * 4u + 2u];
        float med = buf2[gid];
        float diff = med - (m.x * med + m.y);
        float edge = 1.0 / (1.0 + varI / 0.002);
        float res = (atCfg.z != 0u)
            ? clamp(diff, -0.15, 0.15)
            : clamp(diff, -0.08, 0.08) * edge * edge * atSmooth(abs(diff) / 0.001);
        buf3[gid] = floatBitsToUint(med);
        buf3[plane + gid] = floatBitsToUint(res);
        return;
    }
)glsl" + photoTextureV5GlesAtmoStages() + R"glsl(
}
)glsl";

// Chroma denoise: one compute program per stage, mirroring the D3D11/Metal per-stage entry points.
// One shared main() with every stage let drivers inline wgQuantileBuf2 at ~23 call sites (~197 KB
// optimised SPIR-V), the same shape as the 0.17.0 D3D11 cold-compile blow-up (#904). Each program
// below gets only the helpers its stage calls; stage bodies, constants and order are unchanged.
namespace gles_chroma_detail {
inline constexpr const char* kChromaPrelude = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;

layout(std430, binding = 0) buffer ChromaBuf0 { float cBuf0[]; };
layout(std430, binding = 1) buffer ChromaBuf1 { float cBuf1[]; };
layout(std430, binding = 2) coherent buffer ChromaBuf2 { float cBuf2[]; };
layout(std430, binding = 3) buffer ChromaBuf3 { float cBuf3[]; };

layout(std140, binding = 0) uniform ChromaParams {
    uvec4 cDims;     // width, height, pCols, pRows
    uvec4 cTile;     // tx0, ty0, tw, th
    uvec4 cBand;     // bx0, by0, bw, bh
    uvec4 cMisc;     // stage (host bookkeeping only), batchOffset, batchCount, coarseScale
    vec4 cCfg;       // eps, radius, profileConf, profileSigma
    uvec4 cExtra;    // cw, ch, hasPriorCorr, pad
};
)glsl";

inline constexpr const char* kChromaToLabFns = R"glsl(
float cdSrgbDecode(float c) {
    float a = abs(c);
    float lin = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
    return c < 0.0 ? -lin : lin;
}

vec3 cdTargetToSrgbLin(float r, float g, float b, uint targetGamut) {
    if (targetGamut == 1u) {
        return vec3(
            1.224740028 * r - 0.224908710 * g + 0.000168768 * b,
            -0.042057820 * r + 1.042100787 * g - 0.000043081 * b,
            -0.019642184 * r - 0.078656398 * g + 1.098298669 * b);
    }
    if (targetGamut == 2u) {
        return vec3(
            1.398283362 * r - 0.398283184 * g,
            g,
            -0.042938285 * g + 1.042938232 * b);
    }
    if (targetGamut == 3u) {
        return vec3(
            2.034076452 * r - 0.727334321 * g - 0.306741774 * b,
            -0.228813529 * r + 1.231730223 * g - 0.002916921 * b,
            -0.008569776 * r - 0.153286621 * g + 1.161856651 * b);
    }
    return vec3(r, g, b);
}
)glsl";

inline constexpr const char* kChromaFromLabFns = R"glsl(
float cdSrgbEncode(float x) {
    float a = abs(x);
    float enc = a <= 0.0031308 ? a * 12.92 : (1.055 * pow(a, 1.0 / 2.4) - 0.055);
    return x < 0.0 ? -enc : enc;
}

vec3 cdSrgbLinToTarget(float r, float g, float b, uint targetGamut) {
    if (targetGamut == 1u) {
        return vec3(
            0.822594106 * r + 0.177525222 * g - 0.000119479 * b,
            0.033199582 * r + 0.966767907 * g + 0.000032819 * b,
            0.017089067 * r + 0.072411507 * g + 0.910499394 * b);
    }
    if (targetGamut == 2u) {
        return vec3(
            0.715162575 * r + 0.284837186 * g,
            g,
            0.041170489 * g + 0.958829522 * b);
    }
    if (targetGamut == 3u) {
        return vec3(
            0.529345930 * r + 0.330072820 * g + 0.140581265 * b,
            0.098374397 * r + 0.873461008 * g + 0.028164698 * b,
            0.016883194 * r + 0.117672488 * g + 0.865444303 * b);
    }
    return vec3(r, g, b);
}
)glsl";

inline constexpr const char* kChromaReflectFns = R"glsl(
int cdReflect101(int index, int length) {
    if (length <= 1) return 0;
    int period = 2 * (length - 1);
    int r = index < 0 ? (period - 1 - ((-index - 1) % period)) : (index % period);
    return r < length ? r : (period - r);
}

int cdReflect100(int index, int length) {
    if (length <= 1) return 0;
    int period = 2 * length;
    int r = index < 0 ? (period - 1 - ((-index - 1) % period)) : (index % period);
    return r < length ? r : (period - r - 1);
}
)glsl";

inline constexpr const char* kChromaQuantileFns = R"glsl(
shared uint gsLt[128];
shared uint gsEq[128];
shared float gsRedA[128];
shared float gsRedB[128];

float wgQuantileBuf2(uint lid, uint base, uint count, float fraction) {
    if (count == 0u) return 0.0;
    float localMin = 1e30;
    float localMax = -1e30;
    for (uint i = lid; i < count; i += 128u) {
        float v = cBuf2[base + i];
        localMin = min(localMin, v);
        localMax = max(localMax, v);
    }
    gsRedA[lid] = localMin;
    gsRedB[lid] = localMax;
    barrier();
    for (uint s = 64u; s > 0u; s >>= 1u) {
        if (lid < s) {
            gsRedA[lid] = min(gsRedA[lid], gsRedA[lid + s]);
            gsRedB[lid] = max(gsRedB[lid], gsRedB[lid + s]);
        }
        barrier();
    }
    float lo = gsRedA[0];
    float hi = gsRedB[0];
    barrier();
    if (hi <= lo) return lo;

    float pos = float(count - 1u) * fraction;
    uint k0 = uint(floor(pos));
    uint k1 = min(count - 1u, k0 + 1u);
    float frac = pos - float(k0);

    float ans0 = lo;
    float a0 = lo;
    float b0 = hi;
    for (int it = 0; it < 28; ++it) {
        float mid = 0.5 * (a0 + b0);
        uint cl = 0u;
        uint ce = 0u;
        for (uint i = lid; i < count; i += 128u) {
            float v = cBuf2[base + i];
            if (v < mid) ++cl;
            else if (v == mid) ++ce;
        }
        gsLt[lid] = cl;
        gsEq[lid] = ce;
        barrier();
        for (uint s = 64u; s > 0u; s >>= 1u) {
            if (lid < s) {
                gsLt[lid] += gsLt[lid + s];
                gsEq[lid] += gsEq[lid + s];
            }
            barrier();
        }
        uint totL = gsLt[0];
        uint totE = gsEq[0];
        barrier();
        if (k0 < totL) {
            b0 = mid;
        } else if (k0 < totL + totE) {
            ans0 = mid;
            a0 = mid;
            b0 = mid;
            break;
        } else {
            a0 = mid;
        }
        ans0 = 0.5 * (a0 + b0);
    }
    if (k1 == k0 || frac <= 0.0) return ans0;

    float ans1 = lo;
    float a1 = lo;
    float b1 = hi;
    for (int it = 0; it < 28; ++it) {
        float mid = 0.5 * (a1 + b1);
        uint cl = 0u;
        uint ce = 0u;
        for (uint i = lid; i < count; i += 128u) {
            float v = cBuf2[base + i];
            if (v < mid) ++cl;
            else if (v == mid) ++ce;
        }
        gsLt[lid] = cl;
        gsEq[lid] = ce;
        barrier();
        for (uint s = 64u; s > 0u; s >>= 1u) {
            if (lid < s) {
                gsLt[lid] += gsLt[lid + s];
                gsEq[lid] += gsEq[lid + s];
            }
            barrier();
        }
        uint totL = gsLt[0];
        uint totE = gsEq[0];
        barrier();
        if (k1 < totL) {
            b1 = mid;
        } else if (k1 < totL + totE) {
            ans1 = mid;
            a1 = mid;
            b1 = mid;
            break;
        } else {
            a1 = mid;
        }
        ans1 = 0.5 * (a1 + b1);
    }
    return ans0 + (ans1 - ans0) * frac;
}

float wgMadBuf2(uint lid, uint base, uint srcBase, uint count) {
    float center = wgQuantileBuf2(lid, srcBase, count, 0.5);
    for (uint i = lid; i < count; i += 128u) {
        cBuf2[base + i] = abs(cBuf2[srcBase + i] - center);
    }
    memoryBarrierBuffer();
    barrier();
    return wgQuantileBuf2(lid, base, count, 0.5) / 0.67448975;
}
)glsl";

inline constexpr const char* kChromaProfileSigmaFn = R"glsl(
float localProfileSigma(float lightness) {
    uint profBase = 1152u;
    float baseSigma = cBuf3[profBase + 1u];
    uint levelCount = uint(cBuf3[profBase + 2u] + 0.5);
    if (levelCount == 0u) return baseSigma;
    float firstL = cBuf3[profBase + 4u];
    float firstS = cBuf3[profBase + 5u];
    if (lightness <= firstL) return firstS;
    for (uint i = 1u; i < levelCount; ++i) {
        float l1 = cBuf3[profBase + 4u + i * 2u];
        float s1 = cBuf3[profBase + 5u + i * 2u];
        if (lightness < l1) {
            float l0 = cBuf3[profBase + 4u + (i - 1u) * 2u];
            float s0 = cBuf3[profBase + 5u + (i - 1u) * 2u];
            float mixv = (lightness - l0) / max(1e-6, l1 - l0);
            return s0 + (s1 - s0) * mixv;
        }
    }
    return cBuf3[profBase + 4u + (levelCount - 1u) * 2u + 1u];
}
)glsl";

inline constexpr const char* kChromaSolveSym3Fn = R"glsl(
vec3 solveSym3(float s00, float s01, float s02, float s11, float s12, float s22, vec3 rhs) {
    float c00 = s11 * s22 - s12 * s12;
    float c01 = s02 * s12 - s01 * s22;
    float c02 = s01 * s12 - s02 * s11;
    float c11 = s00 * s22 - s02 * s02;
    float c12 = s02 * s01 - s00 * s12;
    float c22 = s00 * s11 - s01 * s01;
    float det = s00 * c00 + s01 * c01 + s02 * c02;
    float invDet = abs(det) > 1e-20 ? (1.0 / det) : 0.0;
    return vec3(
        (c00 * rhs.x + c01 * rhs.y + c02 * rhs.z) * invDet,
        (c01 * rhs.x + c11 * rhs.y + c12 * rhs.z) * invDet,
        (c02 * rhs.x + c12 * rhs.y + c22 * rhs.z) * invDet
    );
}
)glsl";

inline constexpr const char* kChromaMainHead = R"glsl(
void main() {
    uint gid = gl_GlobalInvocationID.x;
    uint lid = gl_LocalInvocationID.x;
    uint w = cDims.x;
    uint h = cDims.y;
    uint totalPx = w * h;
)glsl";

inline constexpr const char* kChromaBandHead = R"glsl(    uint bw = cBand.z;
    uint bh = cBand.w;
    uint bandPx = bw * bh;
)glsl";

// Stage 0: rgb (buf0) -> LabL (buf1) + LabAB (buf2) + copy LabAB -> buf3
inline constexpr const char* kChromaStageRgbToLab = R"glsl(    if (gid >= totalPx) return;
    uint off = gid * 3u;
    uint chGamut = cExtra.w & 0xFFu;
    bool chUnbounded = (cExtra.w & 0x100u) != 0u;
    float pR = cBuf0[off];
    float pG = cBuf0[off + 1u];
    float pB = cBuf0[off + 2u];
    if (!chUnbounded && chGamut == 0u) {
        pR = clamp(pR, 0.0, 1.0);
        pG = clamp(pG, 0.0, 1.0);
        pB = clamp(pB, 0.0, 1.0);
    }
    float r = cdSrgbDecode(pR);
    float g = cdSrgbDecode(pG);
    float b = cdSrgbDecode(pB);
    vec3 sl = cdTargetToSrgbLin(r, g, b, chGamut);
    float X = (0.412453 * sl.x + 0.357580 * sl.y + 0.180423 * sl.z) / 0.950456;
    float Y = (0.212671 * sl.x + 0.715160 * sl.y + 0.072169 * sl.z);
    float Z = (0.019334 * sl.x + 0.119193 * sl.y + 0.950227 * sl.z) / 1.088754;
    float fX = X > 0.008856 ? pow(X, 1.0 / 3.0) : (7.787 * X + 16.0 / 116.0);
    float fY = Y > 0.008856 ? pow(Y, 1.0 / 3.0) : (7.787 * Y + 16.0 / 116.0);
    float fZ = Z > 0.008856 ? pow(Z, 1.0 / 3.0) : (7.787 * Z + 16.0 / 116.0);
    float L = Y > 0.008856 ? (116.0 * fY - 16.0) : (903.3 * Y);
    float A = 500.0 * (fX - fY);
    float B = 200.0 * (fY - fZ);
    cBuf1[gid] = L;
    cBuf2[gid * 2u] = A;
    cBuf2[gid * 2u + 1u] = B;
    cBuf3[gid * 2u] = A;
    cBuf3[gid * 2u + 1u] = B;
    return;
}
)glsl";

// Stage 1: estimate flat-patch noise (1 workgroup per patch in batch)
inline constexpr const char* kChromaStageEstimatePatch = R"glsl(    uint batchIdx = gl_WorkGroupID.x;
    if (batchIdx >= cMisc.z) return;
    uint pIdx = cMisc.y + batchIdx;
    uint pCols = max(1u, cDims.z);
    uint pRows = max(1u, cDims.w);
    uint pxTile = pIdx % pCols;
    uint pyTile = pIdx / pCols;
    uint x0 = (pCols == 1u) ? 0u : uint(float(pxTile) * float(max(0, int(w) - 64)) / float(pCols - 1u));
    uint y0 = (pRows == 1u) ? 0u : uint(float(pyTile) * float(max(0, int(h) - 64)) / float(pRows - 1u));
    uint pw = min(64u, w - x0);
    uint ph = min(64u, h - y0);
    uint nPix = pw * ph;
    uint wBase = batchIdx * 4096u * 9u;
    uint outBase = pIdx * 8u;
    if (min(pw, ph) < 16u) {
        if (lid == 0u) {
            for (uint k = 0u; k < 8u; ++k) cBuf3[outBase + k] = 0.0;
        }
        return;
    }
    for (uint i = lid; i < nPix; i += 128u) {
        uint lx = i % pw;
        uint ly = i / pw;
        uint gIdx = (y0 + ly) * w + (x0 + lx);
        cBuf2[wBase + i] = cBuf0[gIdx];
        cBuf2[wBase + 4096u + i] = cBuf1[gIdx * 2u];
        cBuf2[wBase + 8192u + i] = cBuf1[gIdx * 2u + 1u];
    }
    memoryBarrierBuffer();
    barrier();

    uint scratch = wBase + 3u * 4096u;
    uint scratchMad = wBase + 4u * 4096u;
    float invSqrt6 = 1.0 / sqrt(6.0);
    int dxOff[4] = int[4](1, 0, 1, -1);
    int dyOff[4] = int[4](0, 1, 1, 1);
    float sigmas[3];
    for (uint c = 0u; c < 3u; ++c) {
        uint planeBase = wBase + c * 4096u;
        float bestSig = 1e30;
        uint diffW = pw - 2u;
        uint diffH = ph - 2u;
        uint diffN = diffW * diffH;
        for (int d = 0; d < 4; ++d) {
            int ox = dxOff[d];
            int oy = dyOff[d];
            for (uint i = lid; i < diffN; i += 128u) {
                int lx = int(i % diffW) + 1;
                int ly = int(i / diffW) + 1;
                float v0 = cBuf2[planeBase + uint(ly - oy) * pw + uint(lx - ox)];
                float v1 = cBuf2[planeBase + uint(ly) * pw + uint(lx)];
                float v2 = cBuf2[planeBase + uint(ly + oy) * pw + uint(lx + ox)];
                cBuf2[scratch + i] = (v0 - 2.0 * v1 + v2) * invSqrt6;
            }
            memoryBarrierBuffer();
            barrier();
            bestSig = min(bestSig, wgMadBuf2(lid, scratchMad, scratch, diffN));
        }
        uint hw = pw / 2u;
        uint hh = ph / 2u;
        uint hn = hw * hh;
        for (uint i = lid; i < hn; i += 128u) {
            uint lx = (i % hw) * 2u;
            uint ly = (i / hw) * 2u;
            float a00 = cBuf2[planeBase + ly * pw + lx];
            float a10 = cBuf2[planeBase + (ly + 1u) * pw + lx];
            float a01 = cBuf2[planeBase + ly * pw + lx + 1u];
            float a11 = cBuf2[planeBase + (ly + 1u) * pw + lx + 1u];
            cBuf2[scratch + i] = (a00 - a10 - a01 + a11) * 0.5;
        }
        memoryBarrierBuffer();
        barrier();
        bestSig = min(bestSig, wgMadBuf2(lid, scratchMad, scratch, hn));
        sigmas[c] = bestSig;
    }

    uint resABase = wBase + 5u * 4096u;
    uint resBBase = wBase + 6u * 4096u;
    for (uint i = lid; i < nPix; i += 128u) {
        int lx = int(i % pw);
        int ly = int(i / pw);
        float sumA = 0.0;
        float sumB = 0.0;
        float cnt = 0.0;
        for (int ky = max(0, ly - 2); ky <= min(int(ph) - 1, ly + 2); ++ky) {
            for (int kx = max(0, lx - 2); kx <= min(int(pw) - 1, lx + 2); ++kx) {
                uint idx = uint(ky) * pw + uint(kx);
                sumA += cBuf2[wBase + 4096u + idx];
                sumB += cBuf2[wBase + 8192u + idx];
                cnt += 1.0;
            }
        }
        cBuf2[resABase + i] = cBuf2[wBase + 4096u + i] - sumA / cnt;
        cBuf2[resBBase + i] = cBuf2[wBase + 8192u + i] - sumB / cnt;
    }
    memoryBarrierBuffer();
    barrier();

    uint dftCols = pw / 2u + 1u;
    uint dftN = ph * dftCols;
    uint tmpRe = wBase + 3u * 4096u;
    uint tmpIm = wBase + 4u * 4096u;
    uint powBase = wBase + 7u * 4096u;
    for (uint i = lid; i < dftN; i += 128u) cBuf2[powBase + i] = 0.0;
    memoryBarrierBuffer();
    barrier();
    float twoPi = 6.28318530718;
    for (uint ch = 0u; ch < 2u; ++ch) {
        uint resP = ch == 0u ? resABase : resBBase;
        for (uint idx = lid; idx < ph * dftCols; idx += 128u) {
            uint y = idx / dftCols;
            uint k = idx % dftCols;
            float wy = 0.5 - 0.5 * cos(twoPi * float(y) / float(ph - 1u));
            float re = 0.0;
            float im = 0.0;
            for (uint x = 0u; x < pw; ++x) {
                float wx = 0.5 - 0.5 * cos(twoPi * float(x) / float(pw - 1u));
                float val = wy * wx * cBuf2[resP + y * pw + x];
                float ang = -twoPi * float(k * x) / float(pw);
                re += val * cos(ang);
                im += val * sin(ang);
            }
            cBuf2[tmpRe + idx] = re;
            cBuf2[tmpIm + idx] = im;
        }
        memoryBarrierBuffer();
        barrier();
        for (uint idx = lid; idx < ph * dftCols; idx += 128u) {
            uint v = idx / dftCols;
            uint k = idx % dftCols;
            float re = 0.0;
            float im = 0.0;
            for (uint y = 0u; y < ph; ++y) {
                float inRe = cBuf2[tmpRe + y * dftCols + k];
                float inIm = cBuf2[tmpIm + y * dftCols + k];
                float ang = -twoPi * float(v * y) / float(ph);
                float ca = cos(ang);
                float sa = sin(ang);
                re += inRe * ca - inIm * sa;
                im += inRe * sa + inIm * ca;
            }
            cBuf2[powBase + idx] += re * re + im * im;
        }
        memoryBarrierBuffer();
        barrier();
    }
    float localTot = 0.0;
    for (uint i = lid; i < dftN; i += 128u) localTot += cBuf2[powBase + i];
    gsRedA[lid] = localTot;
    barrier();
    for (uint s = 64u; s > 0u; s >>= 1u) {
        if (lid < s) gsRedA[lid] += gsRedA[lid + s];
        barrier();
    }
    float totalPow = gsRedA[0];
    barrier();
    uint topK = max(1u, dftN / 100u);
    float threshFrac = float(dftN - topK) / float(max(1u, dftN - 1u));
    float pThresh = wgQuantileBuf2(lid, powBase, dftN, threshFrac);
    float localPeak = 0.0;
    uint localCnt = 0u;
    for (uint i = lid; i < dftN; i += 128u) {
        float pv = cBuf2[powBase + i];
        if (pv > pThresh) { localPeak += pv; ++localCnt; }
    }
    gsRedA[lid] = localPeak;
    gsLt[lid] = localCnt;
    barrier();
    for (uint s = 64u; s > 0u; s >>= 1u) {
        if (lid < s) { gsRedA[lid] += gsRedA[lid + s]; gsLt[lid] += gsLt[lid + s]; }
        barrier();
    }
    float peakPow = gsRedA[0];
    uint gtCnt = gsLt[0];
    barrier();
    if (gtCnt < topK) peakPow += float(topK - gtCnt) * pThresh;
    if (peakPow / max(totalPow, 1e-12) > 0.35) {
        if (lid == 0u) {
            for (uint k = 0u; k < 8u; ++k) cBuf3[outBase + k] = 0.0;
        }
        return;
    }

    float gWeights[25];
    float wSum = 0.0;
    for (int k = -12; k <= 12; ++k) {
        float gw = exp(-float(k * k) / 18.0);
        gWeights[k + 12] = gw;
        wSum += gw;
    }
    for (int k = 0; k < 25; ++k) gWeights[k] /= wSum;

    bool isFlat = true;
    uint gradW = pw - 1u;
    uint gradH = ph - 1u;
    uint gradN = gradW * gradH;
    for (uint c = 0u; c < 3u; ++c) {
        uint planeBase = wBase + c * 4096u;
        for (uint i = lid; i < nPix; i += 128u) {
            int lx = int(i % pw);
            int ly = int(i / pw);
            float acc = 0.0;
            for (int k = -12; k <= 12; ++k) {
                int sx = clamp(lx + k, 0, int(pw) - 1);
                acc += cBuf2[planeBase + uint(ly) * pw + uint(sx)] * gWeights[k + 12];
            }
            cBuf2[tmpRe + i] = acc;
        }
        memoryBarrierBuffer();
        barrier();
        for (uint i = lid; i < nPix; i += 128u) {
            int lx = int(i % pw);
            int ly = int(i / pw);
            float acc = 0.0;
            for (int k = -12; k <= 12; ++k) {
                int sy = clamp(ly + k, 0, int(ph) - 1);
                acc += cBuf2[tmpRe + uint(sy) * pw + uint(lx)] * gWeights[k + 12];
            }
            cBuf2[tmpIm + i] = acc;
        }
        memoryBarrierBuffer();
        barrier();
        for (uint i = lid; i < gradN; i += 128u) {
            uint lx = (i % gradW) + 1u;
            uint ly = (i / gradW) + 1u;
            float val = cBuf2[tmpIm + ly * pw + lx];
            float gx = abs(val - cBuf2[tmpIm + ly * pw + lx - 1u]);
            float gy = abs(val - cBuf2[tmpIm + (ly - 1u) * pw + lx]);
            cBuf2[powBase + i] = max(gx, gy);
        }
        memoryBarrierBuffer();
        barrier();
        float q90 = wgQuantileBuf2(lid, powBase, gradN, 0.9);
        if (q90 >= max(0.3, sigmas[c] * 0.5)) isFlat = false;
    }
    if (!isFlat) {
        if (lid == 0u) {
            for (uint k = 0u; k < 8u; ++k) cBuf3[outBase + k] = 0.0;
        }
        return;
    }

    float madA = wgMadBuf2(lid, scratchMad, resABase, nPix);
    float madB = wgMadBuf2(lid, scratchMad, resBBase, nPix);
    float powerSigma = sqrt((madA * madA + madB * madB) / (2.0 * 0.96));
    float sumL = 0.0;
    for (uint i = lid; i < nPix; i += 128u) sumL += cBuf2[wBase + i];
    gsRedA[lid] = sumL;
    barrier();
    for (uint s = 64u; s > 0u; s >>= 1u) {
        if (lid < s) gsRedA[lid] += gsRedA[lid + s];
        barrier();
    }
    if (lid == 0u) {
        cBuf3[outBase] = sigmas[0];
        cBuf3[outBase + 1u] = sigmas[1];
        cBuf3[outBase + 2u] = sigmas[2];
        cBuf3[outBase + 3u] = gsRedA[0] / float(nPix);
        cBuf3[outBase + 4u] = powerSigma;
        cBuf3[outBase + 5u] = 1.0;
        cBuf3[outBase + 6u] = 0.0;
        cBuf3[outBase + 7u] = 0.0;
    }
    return;
}
)glsl";

// Stage 2: single workgroup builds NoiseProfile -> cBuf3[1152..]
inline constexpr const char* kChromaStageBuildProfile = R"glsl(    if (gl_WorkGroupID.x > 0u) return;
    uint pCount = max(1u, cDims.z * cDims.w);
    uint profBase = 1152u;
    uint nValid = 0u;
    for (uint i = 0u; i < pCount; ++i) {
        if (cBuf3[i * 8u + 5u] > 0.5) ++nValid;
    }
    if (lid == 0u) {
        for (uint k = 0u; k < 64u; ++k) cBuf3[profBase + k] = 0.0;
        cBuf3[profBase + 3u] = float(nValid);
    }
    barrier();
    if (nValid < 8u || float(nValid) < float(pCount) * 0.05) {
        return;
    }
    uint bPow = 0u;
    uint bA = 256u;
    uint bB = 512u;
    if (lid == 0u) {
        uint k = 0u;
        for (uint i = 0u; i < pCount; ++i) {
            if (cBuf3[i * 8u + 5u] > 0.5) {
                cBuf2[bPow + k] = cBuf3[i * 8u + 4u];
                cBuf2[bA + k] = cBuf3[i * 8u + 1u];
                cBuf2[bB + k] = cBuf3[i * 8u + 2u];
                ++k;
            }
        }
    }
    memoryBarrierBuffer();
    barrier();
    float sigma = wgQuantileBuf2(lid, bPow, nValid, 0.5);
    float medA = wgQuantileBuf2(lid, bA, nValid, 0.5);
    float medB = wgQuantileBuf2(lid, bB, nValid, 0.5);
    if (lid == 0u) {
        cBuf3[profBase + 1u] = sigma;
    }
    if (sqrt(0.5 * (medA * medA + medB * medB)) <= 0.15) {
        return;
    }
    uint levelCnt = 0u;
    uint bLgt = 1024u;
    uint bLvl = 1280u;
    uint bGA = 1536u;
    uint bGB = 1792u;
    for (int grp = -2; grp <= 10; ++grp) {
        uint gc = 0u;
        if (lid == 0u) {
            for (uint i = 0u; i < pCount; ++i) {
                if (cBuf3[i * 8u + 5u] > 0.5) {
                    int key = int(cBuf3[i * 8u + 3u] / 20.0);
                    if (key == grp) {
                        cBuf2[bLgt + gc] = cBuf3[i * 8u + 3u];
                        cBuf2[bLvl + gc] = cBuf3[i * 8u + 4u];
                        cBuf2[bGA + gc] = cBuf3[i * 8u + 1u];
                        cBuf2[bGB + gc] = cBuf3[i * 8u + 2u];
                        ++gc;
                    }
                }
            }
            gsLt[0] = gc;
        }
        memoryBarrierBuffer();
        barrier();
        gc = gsLt[0];
        barrier();
        if (gc < 3u) continue;
        float qL = wgQuantileBuf2(lid, bLgt, gc, 0.5);
        float qP = wgQuantileBuf2(lid, bLvl, gc, 0.5);
        float cA = wgQuantileBuf2(lid, bGA, gc, 0.5);
        float cB = wgQuantileBuf2(lid, bGB, gc, 0.5);
        for (uint i = lid; i < gc; i += 128u) {
            cBuf2[bGA + i] = abs(cBuf2[bGA + i] - cA);
            cBuf2[bGB + i] = abs(cBuf2[bGB + i] - cB);
        }
        memoryBarrierBuffer();
        barrier();
        float spA = wgQuantileBuf2(lid, bGA, gc, 0.5) / max(cA, 0.15);
        float spB = wgQuantileBuf2(lid, bGB, gc, 0.5) / max(cB, 0.15);
        if (lid == 0u && levelCnt < 24u) {
            cBuf3[profBase + 4u + levelCnt * 2u] = qL;
            cBuf3[profBase + 5u + levelCnt * 2u] = qP;
            cBuf2[2048u + levelCnt] = spA;
            cBuf2[2176u + levelCnt] = spB;
        }
        ++levelCnt;
        memoryBarrierBuffer();
        barrier();
    }
    uint spCnt = levelCnt;
    if (spCnt == 0u) {
        for (uint i = lid; i < nValid; i += 128u) {
            cBuf2[bA + i] = abs(cBuf2[bA + i] - medA);
            cBuf2[bB + i] = abs(cBuf2[bB + i] - medB);
        }
        memoryBarrierBuffer();
        barrier();
        float spA = wgQuantileBuf2(lid, bA, nValid, 0.5) / max(medA, 0.15);
        float spB = wgQuantileBuf2(lid, bB, nValid, 0.5) / max(medB, 0.15);
        if (lid == 0u) {
            cBuf2[2048u] = spA;
            cBuf2[2176u] = spB;
        }
        spCnt = 1u;
        memoryBarrierBuffer();
        barrier();
    }
    float qSpA = wgQuantileBuf2(lid, 2048u, spCnt, 0.5);
    float qSpB = wgQuantileBuf2(lid, 2176u, spCnt, 0.5);
    if (lid == 0u) {
        float conf = clamp(1.0 - max(qSpA, qSpB), 0.0, 1.0);
        if (conf < 0.25) conf = 0.0;
        cBuf3[profBase] = conf;
        cBuf3[profBase + 1u] = sigma;
        cBuf3[profBase + 2u] = float(levelCnt);
    }
    return;
}
)glsl";

// Stage 3: extract and horizontal Gaussian blur (sigma = 0.7, r = 3) on band Lab
inline constexpr const char* kChromaStageExtractBlurGuideH = R"glsl(    if (gid >= bandPx) return;
    uint lx = gid % bw;
    uint ly = gid / bw;
    int gx0 = int(cBand.x);
    int gy = cdReflect101(int(cBand.y) + int(ly), int(h));
    float w3[7] = float[7](0.000059, 0.009619, 0.205400, 0.569846, 0.205400, 0.009619, 0.000059);
    vec3 acc = vec3(0.0);
    for (int k = -3; k <= 3; ++k) {
        int sx = cdReflect101(gx0 + int(lx) + k, int(w));
        uint idx = uint(gy) * w + uint(sx);
        acc += vec3(cBuf0[idx], cBuf1[idx * 2u], cBuf1[idx * 2u + 1u]) * w3[k + 3];
    }
    uint outOff = gid * 4u;
    cBuf2[outOff] = acc.x;
    cBuf2[outOff + 1u] = acc.y;
    cBuf2[outOff + 2u] = acc.z;
    cBuf2[outOff + 3u] = 0.0;
    return;
}
)glsl";

// Stage 4: vertical Gaussian blur (sigma = 0.7, r = 3) -> BandGuide (buf2 -> buf3 vec4)
inline constexpr const char* kChromaStageBlurGuideV = R"glsl(    if (gid >= bandPx) return;
    uint lx = gid % bw;
    uint ly = gid / bw;
    float w3[7] = float[7](0.000059, 0.009619, 0.205400, 0.569846, 0.205400, 0.009619, 0.000059);
    vec3 acc = vec3(0.0);
    for (int k = -3; k <= 3; ++k) {
        int gy = cdReflect101(int(cBand.y) + int(ly) + k, int(h));
        int sy = clamp(gy - int(cBand.y), 0, int(bh) - 1);
        uint off = (uint(sy) * bw + lx) * 4u;
        acc += vec3(cBuf2[off], cBuf2[off + 1u], cBuf2[off + 2u]) * w3[k + 3];
    }
    uint outOff = gid * 4u;
    cBuf3[outOff] = acc.x;
    cBuf3[outOff + 1u] = acc.y;
    cBuf3[outOff + 2u] = acc.z;
    cBuf3[outOff + 3u] = 0.0;
    return;
}
)glsl";

// Stage 5: 3->2 Guided BoxH over BandGuide (buf0) & LabAB (buf1) -> StatsTmp (buf2, 17 floats/px)
inline constexpr const char* kChromaStageGuideBoxH = R"glsl(    if (gid >= bandPx) return;
    uint lx = gid % bw;
    uint ly = gid / bw;
    int r = int(cCfg.y + 0.5);
    int startX = int(lx) - r;
    int endX = int(lx) + r;
    float s[17];
    for (int k = 0; k < 17; ++k) s[k] = 0.0;
    for (int ix = startX; ix <= endX; ++ix) {
        int gx = (cExtra.z != 0u) ? cdReflect100(ix, int(bw)) : cdReflect100(int(cBand.x) + ix, int(w));
        int bx = (cExtra.z != 0u) ? gx : clamp(gx - int(cBand.x), 0, int(bw) - 1);
        uint bIdx = ly * bw + uint(bx);
        uint go = bIdx * 4u;
        float gL = cBuf0[go];
        float gA = cBuf0[go + 1u];
        float gB = cBuf0[go + 2u];
        float pA, pB;
        if (cExtra.z != 0u) {
            pA = cBuf1[bIdx * 2u];
            pB = cBuf1[bIdx * 2u + 1u];
        } else {
            uint gy = uint(clamp(int(cBand.y + ly), 0, int(h) - 1));
            uint gi = gy * w + uint(gx);
            pA = cBuf1[gi * 2u];
            pB = cBuf1[gi * 2u + 1u];
        }
        s[0] += gL; s[1] += gA; s[2] += gB;
        s[3] += gL * gL; s[4] += gL * gA; s[5] += gL * gB;
        s[6] += gA * gA; s[7] += gA * gB; s[8] += gB * gB;
        s[9] += pA; s[10] += pB;
        s[11] += gL * pA; s[12] += gA * pA; s[13] += gB * pA;
        s[14] += gL * pB; s[15] += gA * pB; s[16] += gB * pB;
    }
    float inv = 1.0 / float(2 * r + 1);
    uint outBase = gid * 17u;
    for (int k = 0; k < 17; ++k) cBuf2[outBase + uint(k)] = s[k] * inv;
    if (gid == 0u) {
        cBuf2[bandPx * 17u] = cBuf3[1153u];
        cBuf2[bandPx * 17u + 1u] = cBuf3[1152u];
    }
    return;
}
)glsl";

// Stage 6: Guided BoxV + 3x3 Solve -> AB_Coeff (buf3, 8 floats/px)
inline constexpr const char* kChromaStageGuideBoxVSolve = R"glsl(    if (gid >= bandPx) return;
    float conf = cBuf2[bandPx * 17u + 1u];
    if (conf <= 0.0) {
        uint outBase = gid * 8u;
        for (uint k = 0u; k < 8u; ++k) cBuf3[outBase + k] = 0.0;
        return;
    }
    uint lx = gid % bw;
    uint ly = gid / bw;
    int r = int(cCfg.y + 0.5);
    int startY = int(ly) - r;
    int endY = int(ly) + r;
    float s[17];
    for (int k = 0; k < 17; ++k) s[k] = 0.0;
    for (int iy = startY; iy <= endY; ++iy) {
        int by = (cExtra.z != 0u)
            ? cdReflect100(iy, int(bh))
            : clamp(cdReflect100(int(cBand.y) + iy, int(h)) - int(cBand.y), 0, int(bh) - 1);
        uint inBase = (uint(by) * bw + lx) * 17u;
        for (int k = 0; k < 17; ++k) s[k] += cBuf2[inBase + uint(k)];
    }
    float inv = 1.0 / float(2 * r + 1);
    for (int k = 0; k < 17; ++k) s[k] *= inv;
    float sigma = cBuf2[bandPx * 17u];
    float eps = max(0.05, cCfg.x * sigma * sigma);
    vec3 mI = vec3(s[0], s[1], s[2]);
    float s00 = max(0.0, s[3] - mI.x * mI.x) + eps;
    float s01 = s[4] - mI.x * mI.y;
    float s02 = s[5] - mI.x * mI.z;
    float s11 = max(0.0, s[6] - mI.y * mI.y) + eps;
    float s12 = s[7] - mI.y * mI.z;
    float s22 = max(0.0, s[8] - mI.z * mI.z) + eps;
    vec3 rhsA = vec3(s[11], s[12], s[13]) - mI * s[9];
    vec3 rhsB = vec3(s[14], s[15], s[16]) - mI * s[10];
    vec3 a0 = solveSym3(s00, s01, s02, s11, s12, s22, rhsA);
    vec3 a1 = solveSym3(s00, s01, s02, s11, s12, s22, rhsB);
    float b0 = s[9] - dot(a0, mI);
    float b1 = s[10] - dot(a1, mI);
    uint outBase = gid * 8u;
    cBuf3[outBase + 0u] = a0.x; cBuf3[outBase + 1u] = a0.y; cBuf3[outBase + 2u] = a0.z; cBuf3[outBase + 3u] = b0;
    cBuf3[outBase + 4u] = a1.x; cBuf3[outBase + 5u] = a1.y; cBuf3[outBase + 6u] = a1.z; cBuf3[outBase + 7u] = b1;
    return;
}
)glsl";

// Stage 7: Guided MeanAB_H -> buf2 (8 floats/px)
inline constexpr const char* kChromaStageGuideMeanH = R"glsl(    if (gid >= bandPx) return;
    uint lx = gid % bw;
    uint ly = gid / bw;
    int r = int(cCfg.y + 0.5);
    int startX = int(lx) - r;
    int endX = int(lx) + r;
    vec4 sum0 = vec4(0.0);
    vec4 sum1 = vec4(0.0);
    for (int ix = startX; ix <= endX; ++ix) {
        int bx = (cExtra.z != 0u)
            ? cdReflect100(ix, int(bw))
            : clamp(cdReflect100(int(cBand.x) + ix, int(w)) - int(cBand.x), 0, int(bw) - 1);
        uint inBase = (ly * bw + uint(bx)) * 8u;
        sum0 += vec4(cBuf3[inBase], cBuf3[inBase + 1u], cBuf3[inBase + 2u], cBuf3[inBase + 3u]);
        sum1 += vec4(cBuf3[inBase + 4u], cBuf3[inBase + 5u], cBuf3[inBase + 6u], cBuf3[inBase + 7u]);
    }
    float inv = 1.0 / float(2 * r + 1);
    uint outBase = gid * 8u;
    vec4 m0 = sum0 * inv;
    vec4 m1 = sum1 * inv;
    cBuf2[outBase + 0u] = m0.x; cBuf2[outBase + 1u] = m0.y; cBuf2[outBase + 2u] = m0.z; cBuf2[outBase + 3u] = m0.w;
    cBuf2[outBase + 4u] = m1.x; cBuf2[outBase + 5u] = m1.y; cBuf2[outBase + 6u] = m1.z; cBuf2[outBase + 7u] = m1.w;
    return;
}
)glsl";

// Stage 8: Guided MeanAB_V + Delta -> delta vec2 in buf3
inline constexpr const char* kChromaStageGuideMeanVDelta = R"glsl(    if (gid >= bandPx) return;
    uint lx = gid % bw;
    uint ly = gid / bw;
    int r = int(cCfg.y + 0.5);
    int startY = int(ly) - r;
    int endY = int(ly) + r;
    vec4 sum0 = vec4(0.0);
    vec4 sum1 = vec4(0.0);
    for (int iy = startY; iy <= endY; ++iy) {
        int by = (cExtra.z != 0u)
            ? cdReflect100(iy, int(bh))
            : clamp(cdReflect100(int(cBand.y) + iy, int(h)) - int(cBand.y), 0, int(bh) - 1);
        uint inBase = (uint(by) * bw + lx) * 8u;
        sum0 += vec4(cBuf2[inBase], cBuf2[inBase + 1u], cBuf2[inBase + 2u], cBuf2[inBase + 3u]);
        sum1 += vec4(cBuf2[inBase + 4u], cBuf2[inBase + 5u], cBuf2[inBase + 6u], cBuf2[inBase + 7u]);
    }
    float inv = 1.0 / float(2 * r + 1);
    vec4 m0 = sum0 * inv;
    vec4 m1 = sum1 * inv;
    vec3 g = vec3(cBuf0[gid * 4u], cBuf0[gid * 4u + 1u], cBuf0[gid * 4u + 2u]);
    float qA = dot(m0.xyz, g) + m0.w;
    float qB = dot(m1.xyz, g) + m1.w;
    float pA, pB;
    if (cExtra.z != 0u) {
        pA = cBuf1[gid * 2u];
        pB = cBuf1[gid * 2u + 1u];
    } else {
        uint gx = uint(clamp(int(cBand.x + lx), 0, int(w) - 1));
        uint gy = uint(clamp(int(cBand.y + ly), 0, int(h) - 1));
        uint gi = gy * w + gx;
        pA = cBuf1[gi * 2u];
        pB = cBuf1[gi * 2u + 1u];
    }
    cBuf3[gid * 2u] = qA - pA;
    cBuf3[gid * 2u + 1u] = qB - pB;
    return;
}
)glsl";

// Stage 9: GaussBlurH(sigma=6, r=24) of Delta (buf0) + box5H/power + smoothLH(sigma=3, r=12) -> buf2
inline constexpr const char* kChromaStageGaussPowerSmoothH = R"glsl(    if (gid >= bandPx) return;
    uint lx = gid % bw;
    uint ly = gid / bw;
    vec2 sumD = vec2(0.0);
    float wD = 0.0;
    for (int k = -24; k <= 24; ++k) {
        int gx = cdReflect101(int(cBand.x) + int(lx) + k, int(w));
        int sx = clamp(gx - int(cBand.x), 0, int(bw) - 1);
        float wt = exp(-float(k * k) / 72.0);
        uint di = (ly * bw + uint(sx)) * 2u;
        sumD += vec2(cBuf0[di], cBuf0[di + 1u]) * wt;
        wD += wt;
    }
    vec2 lowH = sumD / wD;
    float sumL = 0.0;
    float wL = 0.0;
    uint gy = uint(clamp(int(cBand.y + ly), 0, int(h) - 1));
    for (int k = -12; k <= 12; ++k) {
        int gx = cdReflect101(int(cBand.x) + int(lx) + k, int(w));
        float wt = exp(-float(k * k) / 18.0);
        sumL += cBuf1[gy * w + uint(gx)] * wt;
        wL += wt;
    }
    float smLH = sumL / wL;
    vec2 sumAB = vec2(0.0);
    for (int ky = -2; ky <= 2; ++ky) {
        int gsy = cdReflect101(int(cBand.y) + int(ly) + ky, int(h));
        for (int kx = -2; kx <= 2; ++kx) {
            int gsx = cdReflect101(int(cBand.x) + int(lx) + kx, int(w));
            uint gi = (uint(gsy) * w + uint(gsx)) * 2u;
            sumAB += vec2(cBuf3[gi], cBuf3[gi + 1u]);
        }
    }
    uint cgi = (gy * w + uint(clamp(int(cBand.x + lx), 0, int(w) - 1))) * 2u;
    vec2 ab = vec2(cBuf3[cgi], cBuf3[cgi + 1u]);
    vec2 high = ab - sumAB / 25.0;
    float pwr = 0.5 * dot(high, high);
    uint outOff = gid * 4u;
    cBuf2[outOff] = lowH.x;
    cBuf2[outOff + 1u] = lowH.y;
    cBuf2[outOff + 2u] = pwr;
    cBuf2[outOff + 3u] = smLH;
    return;
}
)glsl";

// Stage 10: Finalize fine update inside tile interior [tx0..tx0+tw) x [ty0..ty0+th)
inline constexpr const char* kChromaStageFineUpdate = R"glsl(    uint tw = cTile.z;
    uint th = cTile.w;
    if (gid >= tw * th) return;
    float conf = cBuf3[1152u];
    if (conf <= 0.0) return;
    uint tx = cTile.x + (gid % tw);
    uint ty = cTile.y + (gid / tw);
    int lx = int(tx) - int(cBand.x);
    int ly = int(ty) - int(cBand.y);
    vec2 sumD = vec2(0.0);
    float wD = 0.0;
    for (int k = -24; k <= 24; ++k) {
        int gy = cdReflect101(int(ty) + k, int(h));
        int sy = clamp(gy - int(cBand.y), 0, int(bh) - 1);
        float wt = exp(-float(k * k) / 72.0);
        uint off = (uint(sy) * bw + uint(lx)) * 4u;
        sumD += vec2(cBuf1[off], cBuf1[off + 1u]) * wt;
        wD += wt;
    }
    vec2 lowD = sumD / wD;
    vec2 rawD = vec2(cBuf0[(uint(ly) * bw + uint(lx)) * 2u], cBuf0[(uint(ly) * bw + uint(lx)) * 2u + 1u]);
    vec2 hpD = rawD - lowD;
    float sumL = 0.0;
    float wL = 0.0;
    for (int k = -12; k <= 12; ++k) {
        int gy = cdReflect101(int(ty) + k, int(h));
        int sy = clamp(gy - int(cBand.y), 0, int(bh) - 1);
        float wt = exp(-float(k * k) / 18.0);
        sumL += cBuf1[(uint(sy) * bw + uint(lx)) * 4u + 3u] * wt;
        wL += wt;
    }
    float smL = sumL / wL;
    float sumP = 0.0;
    for (int ky = -2; ky <= 2; ++ky) {
        int gy = cdReflect101(int(ty) + ky, int(h));
        int sy = clamp(gy - int(cBand.y), 0, int(bh) - 1);
        for (int kx = -2; kx <= 2; ++kx) {
            int gx = cdReflect101(int(tx) + kx, int(w));
            int sx = clamp(gx - int(cBand.x), 0, int(bw) - 1);
            sumP += cBuf1[(uint(sy) * bw + uint(sx)) * 4u + 2u];
        }
    }
    float avgPow = sumP / 25.0;
    float sig = localProfileSigma(smL);
    float var = max(0.0001, sig * sig * 0.96);
    float prot = clamp((avgPow - 1.5 * var) / (2.0 * var), 0.0, 1.0);
    uint outIdx = (ty * w + tx) * 2u;
    float scale = conf * (1.0 - prot);
    cBuf2[outIdx] += hpD.x * scale;
    cBuf2[outIdx + 1u] += hpD.y * scale;
    return;
}
)glsl";

// Stage 11: Coarse downsample (INTER_AREA) of Lab -> CoarseGuide (buf2, vec4)
inline constexpr const char* kChromaStageCoarseGuide = R"glsl(    uint cw = cExtra.x;
    uint ch = cExtra.y;
    if (gid >= cw * ch) return;
    uint cx = gid % cw;
    uint cy = gid / cw;
    float sx = float(w) / float(cw);
    float sy = float(h) / float(ch);
    float left = float(cx) * sx;
    float right = float(cx + 1u) * sx;
    float top = float(cy) * sy;
    float bottom = float(cy + 1u) * sy;
    float invArea = 1.0 / (sx * sy);
    vec3 acc = vec3(0.0);
    for (int iy = int(floor(top)); iy < min(int(h), int(ceil(bottom))); ++iy) {
        float wy = min(bottom, float(iy + 1)) - max(top, float(iy));
        for (int ix = int(floor(left)); ix < min(int(w), int(ceil(right))); ++ix) {
            float wx = min(right, float(ix + 1)) - max(left, float(ix));
            uint gi = uint(iy) * w + uint(ix);
            acc += vec3(cBuf0[gi], cBuf1[gi * 2u], cBuf1[gi * 2u + 1u]) * (wx * wy);
        }
    }
    acc *= invArea;
    cBuf2[gid * 4u] = acc.x;
    cBuf2[gid * 4u + 1u] = acc.y;
    cBuf2[gid * 4u + 2u] = acc.z;
    cBuf2[gid * 4u + 3u] = 0.0;
    return;
}
)glsl";

// Stage 12: Coarse downsample OutAB (buf0) + optional priorCorr (buf1) -> CoarseSrc (buf2, vec2)
inline constexpr const char* kChromaStageCoarseSource = R"glsl(    uint cw = cExtra.x;
    uint ch = cExtra.y;
    if (gid >= cw * ch) return;
    uint cx = gid % cw;
    uint cy = gid / cw;
    float sx = float(w) / float(cw);
    float sy = float(h) / float(ch);
    float left = float(cx) * sx;
    float right = float(cx + 1u) * sx;
    float top = float(cy) * sy;
    float bottom = float(cy + 1u) * sy;
    float invArea = 1.0 / (sx * sy);
    vec2 acc = vec2(0.0);
    uint pw = cTile.x;
    uint ph = cTile.y;
    for (int iy = int(floor(top)); iy < min(int(h), int(ceil(bottom))); ++iy) {
        float wy = min(bottom, float(iy + 1)) - max(top, float(iy));
        for (int ix = int(floor(left)); ix < min(int(w), int(ceil(right))); ++ix) {
            float wx = min(right, float(ix + 1)) - max(left, float(ix));
            uint gi = (uint(iy) * w + uint(ix)) * 2u;
            vec2 s = vec2(cBuf0[gi], cBuf0[gi + 1u]);
            if (cExtra.z != 0u) {
                float px = (float(ix) + 0.5) * float(pw) / float(w) - 0.5;
                float py = (float(iy) + 0.5) * float(ph) / float(h) - 0.5;
                int x0 = int(floor(px));
                float tx = px - float(x0);
                if (x0 < 0) { x0 = 0; tx = 0.0; }
                if (x0 >= int(pw) - 1) { x0 = int(pw) - 1; tx = 0.0; }
                int x1 = min(int(pw) - 1, x0 + 1);
                int y0 = int(floor(py));
                float ty = py - float(y0);
                if (y0 < 0) { y0 = 0; ty = 0.0; }
                if (y0 >= int(ph) - 1) { y0 = int(ph) - 1; ty = 0.0; }
                int y1 = min(int(ph) - 1, y0 + 1);
                uint i00 = (uint(y0) * pw + uint(x0)) * 2u;
                uint i10 = (uint(y0) * pw + uint(x1)) * 2u;
                uint i01 = (uint(y1) * pw + uint(x0)) * 2u;
                uint i11 = (uint(y1) * pw + uint(x1)) * 2u;
                vec2 t0 = mix(vec2(cBuf1[i00], cBuf1[i00 + 1u]), vec2(cBuf1[i10], cBuf1[i10 + 1u]), tx);
                vec2 t1 = mix(vec2(cBuf1[i01], cBuf1[i01 + 1u]), vec2(cBuf1[i11], cBuf1[i11 + 1u]), tx);
                s += mix(t0, t1, ty);
            }
            acc += s * (wx * wy);
        }
    }
    acc *= invArea;
    cBuf2[gid * 2u] = acc.x;
    cBuf2[gid * 2u + 1u] = acc.y;
    return;
}
)glsl";

// Stage 13: Coarse finalize (mode 2)
inline constexpr const char* kChromaStageCoarseFinalize = R"glsl(    if (gid >= totalPx) return;
    float conf = cBuf3[1152u];
    float sig = cBuf3[1153u];
    if (conf <= 0.0) return;
    uint x = gid % w;
    uint y = gid / w;
    vec2 corr = vec2(0.0);
    {
        uint pw = cTile.x; uint ph = cTile.y;
        float px = (float(x) + 0.5) * float(pw) / float(w) - 0.5;
        float py = (float(y) + 0.5) * float(ph) / float(h) - 0.5;
        int x0 = int(floor(px)); float tx = px - float(x0);
        if (x0 < 0) { x0 = 0; tx = 0.0; } if (x0 >= int(pw) - 1) { x0 = int(pw) - 1; tx = 0.0; }
        int x1 = min(int(pw) - 1, x0 + 1);
        int y0 = int(floor(py)); float ty = py - float(y0);
        if (y0 < 0) { y0 = 0; ty = 0.0; } if (y0 >= int(ph) - 1) { y0 = int(ph) - 1; ty = 0.0; }
        int y1 = min(int(ph) - 1, y0 + 1);
        uint i00 = (uint(y0) * pw + uint(x0)) * 2u; uint i10 = (uint(y0) * pw + uint(x1)) * 2u;
        uint i01 = (uint(y1) * pw + uint(x0)) * 2u; uint i11 = (uint(y1) * pw + uint(x1)) * 2u;
        vec2 t0 = mix(vec2(cBuf1[i00], cBuf1[i00 + 1u]), vec2(cBuf1[i10], cBuf1[i10 + 1u]), tx);
        vec2 t1 = mix(vec2(cBuf1[i01], cBuf1[i01 + 1u]), vec2(cBuf1[i11], cBuf1[i11 + 1u]), tx);
        corr += mix(t0, t1, ty);
    }
    {
        uint pw = cBand.x; uint ph = cBand.y;
        float px = (float(x) + 0.5) * float(pw) / float(w) - 0.5;
        float py = (float(y) + 0.5) * float(ph) / float(h) - 0.5;
        int x0 = int(floor(px)); float tx = px - float(x0);
        if (x0 < 0) { x0 = 0; tx = 0.0; } if (x0 >= int(pw) - 1) { x0 = int(pw) - 1; tx = 0.0; }
        int x1 = min(int(pw) - 1, x0 + 1);
        int y0 = int(floor(py)); float ty = py - float(y0);
        if (y0 < 0) { y0 = 0; ty = 0.0; } if (y0 >= int(ph) - 1) { y0 = int(ph) - 1; ty = 0.0; }
        int y1 = min(int(ph) - 1, y0 + 1);
        uint i00 = (uint(y0) * pw + uint(x0)) * 2u; uint i10 = (uint(y0) * pw + uint(x1)) * 2u;
        uint i01 = (uint(y1) * pw + uint(x0)) * 2u; uint i11 = (uint(y1) * pw + uint(x1)) * 2u;
        vec2 t0 = mix(vec2(cBuf2[i00], cBuf2[i00 + 1u]), vec2(cBuf2[i10], cBuf2[i10 + 1u]), tx);
        vec2 t1 = mix(vec2(cBuf2[i01], cBuf2[i01 + 1u]), vec2(cBuf2[i11], cBuf2[i11 + 1u]), tx);
        corr += mix(t0, t1, ty);
    }
    float limit = 0.5 * sig * 0.35 * conf;
    float norm = sqrt(dot(corr, corr));
    float sc = min(1.0, limit / max(norm, 1e-8));
    cBuf0[gid * 2u] += corr.x * sc;
    cBuf0[gid * 2u + 1u] += corr.y * sc;
    return;
}
)glsl";

// Stage 14: Lab -> RGB (buf0=LabL, buf1=OutAB, buf2=RGB_out, buf3=Profile)
inline constexpr const char* kChromaStageLabToRgb = R"glsl(    if (gid >= totalPx) return;
    float conf = cBuf3[1152u];
    if (conf <= 0.0) return;
    float li = cBuf0[gid];
    float ai = cBuf1[gid * 2u];
    float bi = cBuf1[gid * 2u + 1u];
    float y, fy;
    if (li <= 8.0) {
        y = li / 903.3;
        fy = 7.787 * y + 16.0 / 116.0;
    } else {
        fy = (li + 16.0) / 116.0;
        y = fy * fy * fy;
    }
    float fx = ai / 500.0 + fy;
    float fz = fy - bi / 200.0;
    float fThresh = 6.0 / 29.0;
    float x = fx <= fThresh ? ((fx - 16.0 / 116.0) / 7.787) : (fx * fx * fx);
    float z = fz <= fThresh ? ((fz - 16.0 / 116.0) / 7.787) : (fz * fz * fz);
    x *= 0.950456;
    z *= 1.088754;
    float rLin =  3.240479 * x - 1.537150 * y - 0.498535 * z;
    float gLin = -0.969256 * x + 1.875992 * y + 0.041556 * z;
    float bLin =  0.055648 * x - 0.204043 * y + 1.057311 * z;
    uint chGamut = cExtra.w & 0xFFu;
    bool chUnbounded = (cExtra.w & 0x100u) != 0u;
    vec3 tgt = cdSrgbLinToTarget(rLin, gLin, bLin, chGamut);
    if (!chUnbounded && chGamut == 0u) {
        tgt = clamp(tgt, 0.0, 1.0);
    }
    uint off = gid * 3u;
    cBuf2[off] = cdSrgbEncode(tgt.x);
    cBuf2[off + 1u] = cdSrgbEncode(tgt.y);
    cBuf2[off + 2u] = cdSrgbEncode(tgt.z);
    return;
}
)glsl";

inline std::string chromaStageSource(const std::string& helpers, bool bandVars, const char* body) {
    return std::string(kChromaPrelude) + helpers + kChromaMainHead + (bandVars ? kChromaBandHead : "") + body;
}
} // namespace gles_chroma_detail

inline constexpr uint32_t kPhotoChromaStageCount = 15u;

// Indexed by the stage number the host dispatches; also the program-cache labels.
inline constexpr const char* kPhotoChromaStageNames[kPhotoChromaStageCount] = {
    "photo_chroma_rgb_to_lab",
    "photo_chroma_estimate_patch",
    "photo_chroma_build_profile",
    "photo_chroma_extract_blur_guide_h",
    "photo_chroma_blur_guide_v",
    "photo_chroma_guide_box_h",
    "photo_chroma_guide_box_v_solve",
    "photo_chroma_guide_mean_h",
    "photo_chroma_guide_mean_v_delta",
    "photo_chroma_gauss_power_smooth_h",
    "photo_chroma_fine_update",
    "photo_chroma_coarse_guide",
    "photo_chroma_coarse_source",
    "photo_chroma_coarse_finalize",
    "photo_chroma_lab_to_rgb",
};

inline const std::string& photoChromaStageShader(uint32_t stage) {
    using namespace gles_chroma_detail;
    static const std::array<std::string, kPhotoChromaStageCount> sources = {
        chromaStageSource(kChromaToLabFns, false, kChromaStageRgbToLab),
        chromaStageSource(kChromaQuantileFns, false, kChromaStageEstimatePatch),
        chromaStageSource(kChromaQuantileFns, false, kChromaStageBuildProfile),
        chromaStageSource(kChromaReflectFns, true, kChromaStageExtractBlurGuideH),
        chromaStageSource(kChromaReflectFns, true, kChromaStageBlurGuideV),
        chromaStageSource(kChromaReflectFns, true, kChromaStageGuideBoxH),
        chromaStageSource(std::string(kChromaReflectFns) + kChromaSolveSym3Fn, true, kChromaStageGuideBoxVSolve),
        chromaStageSource(kChromaReflectFns, true, kChromaStageGuideMeanH),
        chromaStageSource(kChromaReflectFns, true, kChromaStageGuideMeanVDelta),
        chromaStageSource(kChromaReflectFns, true, kChromaStageGaussPowerSmoothH),
        chromaStageSource(std::string(kChromaReflectFns) + kChromaProfileSigmaFn, true, kChromaStageFineUpdate),
        chromaStageSource("", false, kChromaStageCoarseGuide),
        chromaStageSource("", false, kChromaStageCoarseSource),
        chromaStageSource("", false, kChromaStageCoarseFinalize),
        chromaStageSource(kChromaFromLabFns, false, kChromaStageLabToRgb),
    };
    return sources.at(stage);
}

inline const char* kPhotoGeometryShader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;

layout(std430, binding = 0) readonly buffer GeomSrc { float geomSrc[]; };
layout(std430, binding = 1) writeonly buffer GeomDst { float geomDst[]; };

layout(std140, binding = 0) uniform GeometryParams {
    uvec4 gDims;      // srcW, srcH, outW, outH
    ivec4 gCanvas;    // canvasLeft, canvasTop, canvasWidth, canvasHeight
    ivec4 gRotFlags;  // rotatedWidth, rotatedHeight, quarterTurns, flipMask(bit0=H, bit1=V)
    uvec4 gMode;      // linearExact, pad0, pad1, pad2
    vec4 gDfTrig;     // cosHi, cosLo, sinHi, sinLo
    vec4 gPersp;      // perspH, perspV, pad0, pad1
};

vec2 dfSplit(float a) {
    float c = 4097.0 * a;
    float big = c - a;
    float hi = c - big;
    float lo = a - hi;
    return vec2(hi, lo);
}

vec2 dfTwoProd(float a, float b) {
    float p = a * b;
    vec2 sa = dfSplit(a);
    vec2 sb = dfSplit(b);
    float err = ((sa.x * sb.x - p) + sa.x * sb.y + sa.y * sb.x) + sa.y * sb.y;
    return vec2(p, err);
}

vec2 dfTwoSum(float a, float b) {
    float s = a + b;
    float v = s - a;
    float e = (a - (s - v)) + (b - v);
    return vec2(s, e);
}

vec2 dfAdd(vec2 a, vec2 b) {
    vec2 s = dfTwoSum(a.x, b.x);
    vec2 t = dfTwoSum(a.y, b.y);
    s.y += t.x;
    s = dfTwoSum(s.x, s.y);
    s.y += t.y;
    return dfTwoSum(s.x, s.y);
}

vec2 dfMulSplit(float a, vec2 b) {
    vec2 p = dfTwoProd(a, b.x);
    p.y += a * b.y;
    return dfTwoSum(p.x, p.y);
}

vec3 loadSrcRgb(uint w, uint x, uint y) {
    uint off = (y * w + x) * 3u;
    return vec3(geomSrc[off], geomSrc[off + 1u], geomSrc[off + 2u]);
}

vec3 geomSampleBilinear(uint w, uint h, float px, float py) {
    float x = clamp(px, 0.0, float(w - 1u));
    float y = clamp(py, 0.0, float(h - 1u));
    uint left = uint(x);
    uint top = uint(y);
    uint right = min(left + 1u, w - 1u);
    uint bottom = min(top + 1u, h - 1u);
    float dx = x - float(left);
    float dy = y - float(top);
    vec3 c00 = loadSrcRgb(w, left, top);
    vec3 c10 = loadSrcRgb(w, right, top);
    vec3 c01 = loadSrcRgb(w, left, bottom);
    vec3 c11 = loadSrcRgb(w, right, bottom);
    return mix(mix(c00, c10, dx), mix(c01, c11, dx), dy);
}

void main() {
    uint gid = gl_GlobalInvocationID.x;
    uint outW = gDims.z;
    uint outH = gDims.w;
    if (gid >= outW * outH) return;
    uint x = gid % outW;
    uint y = gid / outW;
    float px;
    float py;
    if (gMode.x != 0u) {
        px = float(gCanvas.x + int(x));
        py = float(gCanvas.y + int(y));
    } else {
        float dx = float(gCanvas.x + int(x)) - float(gCanvas.z - 1) * 0.5;
        float dy = float(gCanvas.y + int(y)) - float(gCanvas.w - 1) * 0.5;
        vec2 cosDf = vec2(gDfTrig.x, gDfTrig.y);
        vec2 sinDf = vec2(gDfTrig.z, gDfTrig.w);
        vec2 rxDf = dfAdd(dfMulSplit(dx, cosDf), dfMulSplit(dy, sinDf));
        vec2 ryDf = dfAdd(dfMulSplit(-dx, sinDf), dfMulSplit(dy, cosDf));
        float rx = rxDf.x + rxDf.y;
        float ry = ryDf.x + ryDf.y;
        float denom = 1.0 + 0.25 * gPersp.x * (2.0 * rx / float(gRotFlags.x)) +
            0.25 * gPersp.y * (2.0 * ry / float(gRotFlags.y));
        px = float(gRotFlags.x - 1) * 0.5 + rx / denom;
        py = float(gRotFlags.y - 1) * 0.5 + ry / denom;
    }
    if ((gRotFlags.w & 1) != 0) px = float(gRotFlags.x - 1) - px;
    if ((gRotFlags.w & 2) != 0) py = float(gRotFlags.y - 1) - py;
    float sx;
    float sy;
    int turns = gRotFlags.z;
    uint srcW = gDims.x;
    uint srcH = gDims.y;
    if (turns == 1) {
        sx = py;
        sy = float(srcH - 1u) - px;
    } else if (turns == 2) {
        sx = float(srcW - 1u) - px;
        sy = float(srcH - 1u) - py;
    } else if (turns == 3) {
        sx = float(srcW - 1u) - py;
        sy = px;
    } else {
        sx = px;
        sy = py;
    }
    vec3 res;
    if (gMode.x != 0u) {
        int ix = clamp(int(round(sx)), 0, int(srcW) - 1);
        int iy = clamp(int(round(sy)), 0, int(srcH) - 1);
        res = loadSrcRgb(srcW, uint(ix), uint(iy));
    } else {
        res = geomSampleBilinear(srcW, srcH, sx, sy);
    }
    uint outOff = gid * 3u;
    geomDst[outOff] = res.x;
    geomDst[outOff + 1u] = res.y;
    geomDst[outOff + 2u] = res.z;
}
)glsl";

inline const char* kPhotoOutputPostShader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;

layout(std430, binding = 0) readonly buffer PostSrc { float postSrc[]; };
layout(std430, binding = 1) writeonly buffer PostDst { uint postDst[]; };

layout(std140, binding = 0) uniform OutputPostParams {
    uvec4 pDims;      // width, height, channels, stage (0=sharpen, 1=quantizeTpdf)
    vec4 pCfg;        // strength, pad0, pad1, pad2
};

float outSharpenLuma(vec3 p, uint targetGamut) {
    if (targetGamut == 1u) return 0.2289746 * p.x + 0.6917385 * p.y + 0.0792869 * p.z;
    if (targetGamut == 2u) return 0.2973610 * p.x + 0.6273550 * p.y + 0.0752840 * p.z;
    if (targetGamut == 3u) return 0.2880402 * p.x + 0.7118741 * p.y + 0.0000857 * p.z;
    return 0.2126 * p.x + 0.7152 * p.y + 0.0722 * p.z;
}

float opSrgbToLinSigned(float c) {
    float a = abs(c);
    float lin = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
    return c < 0.0 ? -lin : lin;
}

float opEncodeTargetTrc(float lin, uint targetGamut) {
    if (!(lin > 0.0)) return 0.0;
    float c = lin >= 1.0 ? 1.0 : lin;
    if (targetGamut == 2u) return pow(c, 256.0 / 563.0);
    if (targetGamut == 3u) return c < (1.0 / 512.0) ? (16.0 * c) : pow(c, 1.0 / 1.8);
    return c <= 0.0031308 ? (12.92 * c) : (1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

vec3 opSrgbWorkingToTargetTrc(vec3 p, uint targetGamut) {
    if (targetGamut == 0u) return p;
    if (targetGamut == 1u) return clamp(p, 0.0, 1.0);
    vec3 lin = clamp(vec3(opSrgbToLinSigned(p.x), opSrgbToLinSigned(p.y), opSrgbToLinSigned(p.z)), 0.0, 1.0);
    return vec3(
        opEncodeTargetTrc(lin.x, targetGamut),
        opEncodeTargetTrc(lin.y, targetGamut),
        opEncodeTargetTrc(lin.z, targetGamut));
}

vec3 loadPostRgb(uint w, uint x, uint y) {
    uint off = (y * w + x) * 3u;
    return vec3(postSrc[off], postSrc[off + 1u], postSrc[off + 2u]);
}

uint quantizeTpdfChannel(float value, uint x, uint y) {
    if (!(value > 0.0)) return 0u;
    if (value >= 1.0) return 255u;
    uint h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    h *= 0x846CA68Bu;
    h ^= h >> 16u;
    float u1 = float(h & 0xFFFFu) * (1.0 / 65536.0);
    float u2 = float(h >> 16u) * (1.0 / 65536.0);
    float dither = (u1 - u2) * 0.498;
    int q = int(value * 255.0 + dither + 0.5);
    return uint(clamp(q, 0, 255));
}

void main() {
    uint gid = gl_GlobalInvocationID.x;
    uint w = pDims.x;
    uint h = pDims.y;
    uint channels = pDims.z & 0xFFu;
    uint tGamut = (pDims.z >> 28u) & 3u;
    uint stage = pDims.w;

    if (stage == 0u) {
        if (gid >= w * h) return;
        uint x = gid % w;
        uint y = gid / w;
        vec3 cur = loadPostRgb(w, x, y);
        vec3 outRgb = cur;
        if (w > 1u && h > 1u && pCfg.x > 0.0) {
            uint xm = x > 0u ? (x - 1u) : 0u;
            uint xp = (x + 1u < w) ? (x + 1u) : (w - 1u);
            uint ym = y > 0u ? (y - 1u) : 0u;
            uint yp = (y + 1u < h) ? (y + 1u) : (h - 1u);
            float l00 = outSharpenLuma(loadPostRgb(w, xm, ym), tGamut);
            float l10 = outSharpenLuma(loadPostRgb(w, x, ym), tGamut);
            float l20 = outSharpenLuma(loadPostRgb(w, xp, ym), tGamut);
            float l01 = outSharpenLuma(loadPostRgb(w, xm, y), tGamut);
            float l11 = outSharpenLuma(cur, tGamut);
            float l21 = outSharpenLuma(loadPostRgb(w, xp, y), tGamut);
            float l02 = outSharpenLuma(loadPostRgb(w, xm, yp), tGamut);
            float l12 = outSharpenLuma(loadPostRgb(w, x, yp), tGamut);
            float l22 = outSharpenLuma(loadPostRgb(w, xp, yp), tGamut);
            float row0 = (l00 + 2.0 * l10 + l20) * 0.25;
            float row1 = (l01 + 2.0 * l11 + l21) * 0.25;
            float row2 = (l02 + 2.0 * l12 + l22) * 0.25;
            float blur = (row0 + 2.0 * row1 + row2) * 0.25;
            float detail = l11 - blur;
            float weight = clamp((abs(detail) - 0.008) / 0.032, 0.0, 1.0);
            float delta = clamp(detail * weight * pCfg.x, -0.15, 0.15);
            vec3 sharpRgb = cur + vec3(delta);
            outRgb = (pCfg.y > 0.5) ? sharpRgb : clamp(sharpRgb, 0.0, 1.0);
        }
        uint outOff = gid * 3u;
        postDst[outOff] = floatBitsToUint(outRgb.x);
        postDst[outOff + 1u] = floatBitsToUint(outRgb.y);
        postDst[outOff + 2u] = floatBitsToUint(outRgb.z);
        return;
    }

    uint totalBytes = w * h * channels;
    uint wordCount = (totalBytes + 3u) >> 2u;
    if (gid >= wordCount) return;
    uint word = 0u;
    for (uint k = 0u; k < 4u; ++k) {
        uint byteIdx = gid * 4u + k;
        if (byteIdx >= totalBytes) break;
        uint pxIdx = byteIdx / channels;
        uint ch = byteIdx % channels;
        uint bVal = 255u;
        if (ch < 3u) {
            uint x = pxIdx % w;
            uint y = pxIdx / w;
            vec3 qPx = opSrgbWorkingToTargetTrc(loadPostRgb(w, x, y), tGamut);
            float qChan = (ch == 0u) ? qPx.x : ((ch == 1u) ? qPx.y : qPx.z);
            bVal = quantizeTpdfChannel(qChan, x, y);
        }
        word |= (bVal << (k * 8u));
    }
    postDst[gid] = word;
}
)glsl";

inline const std::string kPhotoSpotHealShader = std::string(R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer Source { float shSrc[]; };
layout(std430, binding = 1) writeonly buffer Destination { float shDst[]; };
layout(std430, binding = 2) readonly buffer SpotHealDesc { uint shDesc[]; };
layout(std430, binding = 3) readonly buffer SpotHealAux { float shAux[]; };
uniform uint shPassKind;
uniform uint shActiveItemIdx;
uniform uvec2 shSize;
uniform uvec2 shBboxMin;
uniform uvec2 shBboxMax;
)glsl") + spotHealShaderBody(SpotHealShaderDialect::Glsl) + R"glsl(
void main() {
    uint gid = gl_GlobalInvocationID.x;
    uint passKind = shPassKind;
    uint activeItemIdx = shActiveItemIdx;
    uint w = shSize.x;
    uint h = shSize.y;
    if (passKind == 0u) {
        if (gid >= w * h) return;
        uint idx = gid * 3u;
        shDst[idx + 0u] = shSrc[idx + 0u];
        shDst[idx + 1u] = shSrc[idx + 1u];
        shDst[idx + 2u] = shSrc[idx + 2u];
    } else if (passKind == 1u) {
        uint bw = (shBboxMax.x > shBboxMin.x) ? (shBboxMax.x - shBboxMin.x) : 0u;
        uint bh = (shBboxMax.y > shBboxMin.y) ? (shBboxMax.y - shBboxMin.y) : 0u;
        if (gid >= bw * bh) return;
        uint px = shBboxMin.x + (gid % bw);
        uint py = shBboxMin.y + (gid / bw);
        uint idx = (py * w + px) * 3u;
        shDst[idx + 0u] = shSrc[idx + 0u];
        shDst[idx + 1u] = shSrc[idx + 1u];
        shDst[idx + 2u] = shSrc[idx + 2u];
    } else if (passKind == 3u) {
        if (gid >= w * h) return;
        uint px = gid % w;
        uint py = gid / w;
        uint idx = gid * 3u;
        if (px >= shBboxMin.x && px < shBboxMax.x && py >= shBboxMin.y && py < shBboxMax.y) {
            vec3 res = shComputePixel(px, py, activeItemIdx);
            shDst[idx + 0u] = res.x;
            shDst[idx + 1u] = res.y;
            shDst[idx + 2u] = res.z;
        } else {
            shDst[idx + 0u] = shSrc[idx + 0u];
            shDst[idx + 1u] = shSrc[idx + 1u];
            shDst[idx + 2u] = shSrc[idx + 2u];
        }
    } else {
        uint bw = (shBboxMax.x > shBboxMin.x) ? (shBboxMax.x - shBboxMin.x) : 0u;
        uint bh = (shBboxMax.y > shBboxMin.y) ? (shBboxMax.y - shBboxMin.y) : 0u;
        if (gid >= bw * bh) return;
        uint px = shBboxMin.x + (gid % bw);
        uint py = shBboxMin.y + (gid / bw);
        uint idx = (py * w + px) * 3u;
        vec3 res = shComputePixel(px, py, activeItemIdx);
        shDst[idx + 0u] = res.x;
        shDst[idx + 1u] = res.y;
        shDst[idx + 2u] = res.z;
    }
}
)glsl";

inline const std::string kPhotoLocalMasksShader = std::string(R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer LmSrc { float lmSrc[]; };
layout(std430, binding = 1) writeonly buffer LmDst { float lmDst[]; };
layout(std430, binding = 2) buffer LmDesc { uint lmDesc[]; };
layout(std430, binding = 3) readonly buffer LmAux { float lmAux[]; };
layout(std430, binding = 4) buffer LmPrefix { float lmPrefix[]; };
layout(std430, binding = 5) readonly buffer LmBasicField { float lmBasicField[]; };
layout(std140, binding = 0) uniform LocalMaskCb {
    uvec4 lmDims;     // width, height, layerIndex, passMode
    uvec4 lmDispatch; // blurKind, blurRadius, totalPoints, baseIndex
    vec4 lmBlurCfg;   // blurSigma, 0, 0, 0
};

vec3 lmLoadSrc(int x, int y, uint w, uint h) {
    uint cx = uint(clamp(x, 0, int(max(w, 1u)) - 1)), cy = uint(clamp(y, 0, int(max(h, 1u)) - 1));
    uint idx = (cy * w + cx) * 3u; return vec3(lmSrc[idx], lmSrc[idx + 1u], lmSrc[idx + 2u]);
}
vec3 lmLoadAux(int x, int y, uint w, uint h) {
    uint cx = uint(clamp(x, 0, int(max(w, 1u)) - 1)), cy = uint(clamp(y, 0, int(max(h, 1u)) - 1));
    uint idx = (cy * w + cx) * 3u; return vec3(lmAux[idx], lmAux[idx + 1u], lmAux[idx + 2u]);
}

#define LM_FN
#define LM_V2 vec2
#define LM_V3 vec3
#define LM_V4 vec4
#define LM_V2C(x, y) vec2((x), (y))
#define LM_V3C(x, y, z) vec3((x), (y), (z))
#define LM_V4C(x, y, z, w) vec4((x), (y), (z), (w))
#define LM_LERP(a, b, t) mix((a), (b), (t))
#define LM_DESC_U(idx) lmDesc[(idx)]
#define LM_DESC_F(idx) uintBitsToFloat(lmDesc[(idx)])
#define LM_CTX_DECL
#define LM_CTX_ARG
#define LM_SRC_LOAD(ix, iy) lmLoadSrc((ix), (iy), lmDims.x, lmDims.y)
#define LM_AUX_LOAD(ix, iy) lmLoadAux((ix), (iy), lmDims.x, lmDims.y)
#define LM_PREFIX_LOAD(idx) lmPrefix[(idx)]
#define LM_BASIC_FIELD_SI(idx) vec2(lmBasicField[(idx) * 2u], lmBasicField[(idx) * 2u + 1u])
#define LM_SAVED_WEIGHT_LOAD(idx) lmPrefix[(idx)]
)glsl") + photoLocalMasksShaderBody(ShaderDialect::Glsl, false) + R"glsl(
#undef LM_SAVED_WEIGHT_LOAD
#undef LM_BASIC_FIELD_SI
#undef LM_FN
#undef LM_V2
#undef LM_V3
#undef LM_V4
#undef LM_V2C
#undef LM_V3C
#undef LM_V4C
#undef LM_LERP
#undef LM_DESC_U
#undef LM_DESC_F
#undef LM_CTX_DECL
#undef LM_CTX_ARG
#undef LM_SRC_LOAD
#undef LM_AUX_LOAD
#undef LM_PREFIX_LOAD
void main() {
    uint gid = lmDispatch.w + gl_GlobalInvocationID.x;
    uint passMode = lmDims.w;
    if (passMode == 6u) {
        if (gid >= lmDispatch.z) return;
        uint pBase = lmDesc[12u] + gid * 8u;
        vec4 anc = lmSampleAnchorColor(uintBitsToFloat(lmDesc[pBase + 0u]), uintBitsToFloat(lmDesc[pBase + 1u]), lmDims.x, lmDims.y);
        lmDesc[pBase + 2u] = floatBitsToUint(anc.x); lmDesc[pBase + 3u] = floatBitsToUint(anc.y);
        lmDesc[pBase + 4u] = floatBitsToUint(anc.z); lmDesc[pBase + 5u] = floatBitsToUint(anc.w);
        return;
    }
    uint count = lmDims.x * lmDims.y;
    if (gid >= count) return;
    int x = int(gid % lmDims.x), y = int(gid / lmDims.x);
    vec3 outCol = vec3(0.0);
    if (passMode == 4u) outCol = lmDenoise5x5Pixel(x, y, lmDims.z);
    else outCol = lmCombinedLayerPixel(x, y, lmDims.x, lmDims.y, lmDims.z, passMode);
    if (passMode == 9u) { lmDst[lmDispatch.y + gid] = outCol.x; return; }
    uint outOff = gid * 3u;
    lmDst[outOff] = outCol.x; lmDst[outOff + 1u] = outCol.y; lmDst[outOff + 2u] = outCol.z;
}
)glsl";

inline const std::string kPhotoLocalBlurShader = std::string(R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer LmSrc { float lmSrc[]; };
layout(std430, binding = 1) writeonly buffer LmDst { float lmDst[]; };
layout(std430, binding = 2) readonly buffer LmDesc { uint lmDesc[]; };
layout(std430, binding = 3) readonly buffer LmAux { float lmAux[]; };
layout(std430, binding = 4) buffer LmPrefix { float lmPrefix[]; };
layout(std140, binding = 0) uniform LocalMaskCb {
    uvec4 lmDims;     // width, height, layerIndex, passMode
    uvec4 lmDispatch; // blurKind, blurRadius, totalPoints, baseIndex
    vec4 lmBlurCfg;   // blurSigma, 0, 0, 0
};

vec3 lmLoadSrc(int x, int y, uint w, uint h) {
    uint cx = uint(clamp(x, 0, int(max(w, 1u)) - 1)), cy = uint(clamp(y, 0, int(max(h, 1u)) - 1));
    uint idx = (cy * w + cx) * 3u; return vec3(lmSrc[idx], lmSrc[idx + 1u], lmSrc[idx + 2u]);
}
vec3 lmLoadAux(int x, int y, uint w, uint h) {
    uint cx = uint(clamp(x, 0, int(max(w, 1u)) - 1)), cy = uint(clamp(y, 0, int(max(h, 1u)) - 1));
    uint idx = (cy * w + cx) * 3u; return vec3(lmAux[idx], lmAux[idx + 1u], lmAux[idx + 2u]);
}

#define LM_FN
#define LM_V2 vec2
#define LM_V3 vec3
#define LM_V4 vec4
#define LM_V2C(x, y) vec2((x), (y))
#define LM_V3C(x, y, z) vec3((x), (y), (z))
#define LM_V4C(x, y, z, w) vec4((x), (y), (z), (w))
#define LM_LERP(a, b, t) mix((a), (b), (t))
#define LM_DESC_U(idx) lmDesc[(idx)]
#define LM_DESC_F(idx) uintBitsToFloat(lmDesc[(idx)])
#define LM_CTX_DECL
#define LM_CTX_ARG
#define LM_SRC_LOAD(ix, iy) lmLoadSrc((ix), (iy), lmDims.x, lmDims.y)
#define LM_AUX_LOAD(ix, iy) lmLoadAux((ix), (iy), lmDims.x, lmDims.y)
#define LM_PREFIX_LOAD(idx) lmPrefix[(idx)]
#define LM_BASIC_FIELD_SI(idx) vec2(0.0, 0.0)
#define LM_SAVED_WEIGHT_LOAD(idx) 0.0
#define LM_PREFIX_LOAD_RW(idx) lmPrefix[(idx)]
#define LM_PREFIX_STORE_RW(idx, val) lmPrefix[(idx)] = (val)
)glsl") + photoLocalMasksShaderBody(ShaderDialect::Glsl, true) + photoLocalMasksBrushPrefixShaderBody() + R"glsl(
#undef LM_SAVED_WEIGHT_LOAD
#undef LM_BASIC_FIELD_SI
#undef LM_PREFIX_STORE_RW
#undef LM_PREFIX_LOAD_RW
#undef LM_PREFIX_LOAD
#undef LM_FN
#undef LM_V2
#undef LM_V3
#undef LM_V4
#undef LM_V2C
#undef LM_V3C
#undef LM_V4C
#undef LM_LERP
#undef LM_DESC_U
#undef LM_DESC_F
#undef LM_CTX_DECL
#undef LM_CTX_ARG
#undef LM_SRC_LOAD
#undef LM_AUX_LOAD
void main() {
    uint gid = lmDispatch.w + gl_GlobalInvocationID.x;
    if (lmDims.w == 7u) { if (gid < lmDispatch.z) lmRunBrushPrefixBuildJob(lmDims.z, gid); return; }
    uint count = lmDims.x * lmDims.y;
    if (gid >= count) return;
    int x = int(gid % lmDims.x), y = int(gid / lmDims.x);
    vec3 outCol = (lmDims.w == 2u) ? lmBlurHPixel(x, y, lmDispatch.x, int(lmDispatch.y), lmBlurCfg.x) : ((lmDims.w == 12u) ? lmCombinedLayerPixel(x, y, lmDims.x, lmDims.y, 0u, 12u) : lmBlurVApplyPixel(x, y, lmDims.z, lmDispatch.x, int(lmDispatch.y), lmBlurCfg.x));
    uint outOff = gid * 3u;
    lmDst[outOff] = outCol.x; lmDst[outOff + 1u] = outCol.y; lmDst[outOff + 2u] = outCol.z;
}
)glsl";
}
