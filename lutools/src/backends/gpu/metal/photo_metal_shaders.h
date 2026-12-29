#pragma once

#include "backends/gpu/common/photo_color_grading_shader.h"
#include "backends/gpu/common/photo_color_science_shader.h"
#include "backends/gpu/common/photo_gamut_shader.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#include "backends/gpu/common/local_masks/gpu_brush_prefix_shader.h"
#include "backends/gpu/common/local_masks/photo_resize_v5_shader.h"
#include "backends/gpu/common/photo_log_shader.h"
#include "backends/gpu/common/photo_spatial_shader.h"
#include "backends/gpu/common/photo_spot_heal_shader.h"
#include "backends/gpu/common/photo_tone_curve_shader.h"
#include "backends/gpu/common/photo_tone_shader.h"

#include <string>

namespace sony2fuji {

inline const std::string& photoCoreMetalShaderSource() {
    static const std::string source = std::string(R"metal(
#include <metal_stdlib>
using namespace metal;
)metal") + toneControlsShader("float3", ShaderDialect::Metal) + colorGradingShader("float3") + toneCurveShader("float3") +
        photoLogShader(ShaderDialect::Metal) + colorScienceShader(ShaderDialect::Metal) +
        photoGamutShader(ShaderDialect::Metal) + R"metal(
struct Params {
    uint srcWidth;
    uint srcHeight;
    uint dstWidth;
    uint dstHeight;
    uint lutSize;
    uint useLut;
    uint toneEnabled;
    float matrix[9];
    float lutMatrix[9];
    float exposureScale;
    float wbR;
    float wbG;
    float wbB;
    float lutStrength;
    float contrast;
    float saturation;
    float highlights;
    float shadows;
    float toneCurve;
    float noiseReduction;
    float sharpening;
    float domainMin[3];
    float domainMax[3];
    uint inputIsFLog;
    uint outputIsLog;
    uint outputIsFLog;
    uint inputIsSRGB;
    uint hslEnabled;
    float hslHue[8], hslSaturation[8], hslLightness[8];
    uint srcRowOffset, dstRowOffset, srcRows, dstRows;
    float blackPoint, whitePoint, vibrance;
    float colorGrading[12];
    float colorGradingLuminance[4];
    float colorGradingBlending;
    float colorGradingBalance;
    uint customCurveCount;
    float curveRanges[32][4], curveTangents[32][2];
    uint channelCurveCount[3];
    float channelCurveRanges[3][32][4], channelCurveTangents[3][32][2];
    uint curveApplyToLuminosity;
    uint parametricActive;
    float parametricAmps[4];
    float parametricSplits[4];
    uint basicV3;
    uint basicToneActive;
    uint basicFieldWidth;
    uint basicFieldHeight;
    uint fullWorkHeight;
    float basicHighlights;
    float basicShadows;
    uint displayInput;
    float roiOffsetX;
    float roiOffsetY;
    float roiScaleX;
    float roiScaleY;
    uint sceneGamutCompress;
    uint targetGamut;
    uint convertSrgbDisplayToTarget; uint basicV5; float contrastV5Exponent; float contrastV5PivotScale; float basicToneV5[7]; float vibranceV5A[4]; float vibranceV5B[4];
};

inline float customToneCurve(float x, constant Params& p) {
    if (x <= p.curveRanges[0][0]) return p.curveRanges[0][2];
    if (x >= p.curveRanges[p.customCurveCount - 1u][1]) return p.curveRanges[p.customCurveCount - 1u][3];
    uint i = 0;
    while (i + 1u < p.customCurveCount && x > p.curveRanges[i][1]) ++i;
    return pchipSegment(x, p.curveRanges[i][0], p.curveRanges[i][1], p.curveRanges[i][2],
        p.curveRanges[i][3], p.curveTangents[i][0], p.curveTangents[i][1]);
}

inline float channelToneCurve(float x, uint ch, constant Params& p) {
    uint count = p.channelCurveCount[ch];
    if (count == 0u) return x;
    if (x <= p.channelCurveRanges[ch][0][0]) return p.channelCurveRanges[ch][0][2];
    if (x >= p.channelCurveRanges[ch][count - 1u][1]) return p.channelCurveRanges[ch][count - 1u][3];
    uint i = 0;
    while (i + 1u < count && x > p.channelCurveRanges[ch][i][1]) ++i;
    return pchipSegment(x, p.channelCurveRanges[ch][i][0], p.channelCurveRanges[ch][i][1],
        p.channelCurveRanges[ch][i][2], p.channelCurveRanges[ch][i][3],
        p.channelCurveTangents[ch][i][0], p.channelCurveTangents[ch][i][1]);
}

inline float3 lerp3(float3 a, float3 b, float t) {
    return a + (b - a) * t;
}

inline float clamp01(float value) {
    return clamp(value, 0.0f, 1.0f);
}

inline float3 pixelAt(device const packed_float3* pixels, uint width, uint x, uint y) {
    return float3(pixels[y * width + x]);
}

inline float3 sampleBilinear(
    device const packed_float3* pixels,
    uint width,
    uint height,
    float x,
    float y,
    uint rowOffset
) {
    uint x0 = uint(floor(x));
    uint y0 = uint(floor(y));
    uint x1 = min(x0 + 1u, width - 1u);
    uint y1 = min(y0 + 1u, height - 1u);
    float tx = x - float(x0);
    float ty = y - float(y0);
    float3 c00 = pixelAt(pixels, width, x0, y0 - rowOffset);
    float3 c10 = pixelAt(pixels, width, x1, y0 - rowOffset);
    float3 c01 = pixelAt(pixels, width, x0, y1 - rowOffset);
    float3 c11 = pixelAt(pixels, width, x1, y1 - rowOffset);
    float3 cx0 = lerp3(c00, c10, tx);
    float3 cx1 = lerp3(c01, c11, tx);
    return lerp3(cx0, cx1, ty);
}

inline float3 matrixRGB(float3 value, constant Params& params) {
    return float3(
        params.matrix[0] * value.r + params.matrix[1] * value.g + params.matrix[2] * value.b,
        params.matrix[3] * value.r + params.matrix[4] * value.g + params.matrix[5] * value.b,
        params.matrix[6] * value.r + params.matrix[7] * value.g + params.matrix[8] * value.b
    );
}

inline float3 lutMatrixRGB(float3 value, constant Params& params) {
    return float3(
        params.lutMatrix[0] * value.r + params.lutMatrix[1] * value.g + params.lutMatrix[2] * value.b,
        params.lutMatrix[3] * value.r + params.lutMatrix[4] * value.g + params.lutMatrix[5] * value.b,
        params.lutMatrix[6] * value.r + params.lutMatrix[7] * value.g + params.lutMatrix[8] * value.b
    );
}

inline float srgbGamma(float linear) {
    if (linear <= 0.0031308f) {
        return 12.92f * linear;
    }
    return 1.055f * pow(linear, 1.0f / 2.4f) - 0.055f;
}

inline float neutralDisplay(float linear) {
    if (linear <= 0.0f) {
        return 0.0f;
    }
    constexpr float gray = 0.1845f;
    float shoulder = (1.0f - gray) / gray * pow(gray / linear, 1.5f);
    return srgbGamma(1.0f / (1.0f + shoulder));
}

inline float3 neutralDisplay3(float3 v, bool compress) {
    float3 c = compress ? gmCompressSceneSrgb(v) : v;
    return float3(neutralDisplay(c.r), neutralDisplay(c.g), neutralDisplay(c.b));
}

inline float3 neutralDisplay3Gamut(float3 v, bool compress, uint targetGamut) {
    float3 c = compress ? gmCompressSceneForGamut(v, targetGamut) : v;
    return float3(neutralDisplay(c.r), neutralDisplay(c.g), neutralDisplay(c.b));
}

inline float msSrgbToLinearSigned(float c) {
    float a = abs(c);
    float lin = a <= 0.04045f ? a / 12.92f : pow((a + 0.055f) / 1.055f, 2.4f);
    return c < 0.0f ? -lin : lin;
}

inline float msSrgbGammaSigned(float x) {
    float a = abs(x);
    float enc = a <= 0.0031308f ? a * 12.92f : (1.055f * pow(a, 1.0f / 2.4f) - 0.055f);
    return x < 0.0f ? -enc : enc;
}

inline float3 msConvertDisplaySrgbToTarget(float3 displaySrgb, uint targetGamut) {
    if (targetGamut == 0u) return displaySrgb;
    float3 lin = float3(
        msSrgbToLinearSigned(displaySrgb.r),
        msSrgbToLinearSigned(displaySrgb.g),
        msSrgbToLinearSigned(displaySrgb.b));
    float3 tgt = gmPreEncodeForGamut(gmLinearSrgbToTarget(lin, targetGamut), targetGamut);
    return float3(srgbGamma(tgt.r), srgbGamma(tgt.g), srgbGamma(tgt.b));
}

inline float msEncodeTargetTrc(float lin, uint targetGamut) {
    if (!(lin > 0.0f)) return 0.0f;
    float c = lin >= 1.0f ? 1.0f : lin;
    if (targetGamut == 2u) {
        return pow(c, 256.0f / 563.0f);
    }
    if (targetGamut == 3u) {
        return c < (1.0f / 512.0f) ? (16.0f * c) : pow(c, 1.0f / 1.8f);
    }
    return c <= 0.0031308f ? (12.92f * c) : (1.055f * pow(c, 1.0f / 2.4f) - 0.055f);
}

inline float3 msSrgbWorkingToTargetTrc(float3 p, uint targetGamut) {
    if (targetGamut == 0u) return p;
    if (targetGamut == 1u) return clamp(p, 0.0f, 1.0f);
    float3 lin = clamp(float3(
        msSrgbToLinearSigned(p.x),
        msSrgbToLinearSigned(p.y),
        msSrgbToLinearSigned(p.z)), 0.0f, 1.0f);
    return float3(
        msEncodeTargetTrc(lin.x, targetGamut),
        msEncodeTargetTrc(lin.y, targetGamut),
        msEncodeTargetTrc(lin.z, targetGamut));
}

inline float3 readLUT(
    texture3d<float, access::read> lut,
    uint r,
    uint g,
    uint b
) {
    return lut.read(uint3(r, g, b)).xyz;
}

inline float3 applyLUT(
    texture3d<float, access::read> lut,
    float3 value,
    constant Params& params
) {
    float3 normalized = float3(
        clamp((value.r - params.domainMin[0]) /
            (params.domainMax[0] - params.domainMin[0]), 0.0f, 1.0f),
        clamp((value.g - params.domainMin[1]) /
            (params.domainMax[1] - params.domainMin[1]), 0.0f, 1.0f),
        clamp((value.b - params.domainMin[2]) /
            (params.domainMax[2] - params.domainMin[2]), 0.0f, 1.0f)
    );
    float3 coordinate = normalized * float(params.lutSize - 1u);
    uint r0 = min(uint(floor(coordinate.r)), params.lutSize - 1u);
    uint g0 = min(uint(floor(coordinate.g)), params.lutSize - 1u);
    uint b0 = min(uint(floor(coordinate.b)), params.lutSize - 1u);
    uint r1 = min(r0 + 1u, params.lutSize - 1u);
    uint g1 = min(g0 + 1u, params.lutSize - 1u);
    uint b1 = min(b0 + 1u, params.lutSize - 1u);
    float dr = coordinate.r - float(r0);
    float dg = coordinate.g - float(g0);
    float db = coordinate.b - float(b0);

    float3 c000 = readLUT(lut, r0, g0, b0);
    float3 c001 = readLUT(lut, r0, g0, b1);
    float3 c010 = readLUT(lut, r0, g1, b0);
    float3 c011 = readLUT(lut, r0, g1, b1);
    float3 c100 = readLUT(lut, r1, g0, b0);
    float3 c101 = readLUT(lut, r1, g0, b1);
    float3 c110 = readLUT(lut, r1, g1, b0);
    float3 c111 = readLUT(lut, r1, g1, b1);
    float3 c00 = lerp3(c000, c001, db);
    float3 c01 = lerp3(c010, c011, db);
    float3 c10 = lerp3(c100, c101, db);
    float3 c11 = lerp3(c110, c111, db);
    float3 c0 = lerp3(c00, c01, dg);
    float3 c1 = lerp3(c10, c11, dg);
    return lerp3(c0, c1, dr);
}

inline float signedPow(float value, float power) {
    return (value >= 0.0f ? 1.0f : -1.0f) * pow(abs(value), power);
}

inline float applyToneCurve(float value, float p1, float p2, float p3) {
    value = clamp01(value);
    if (value <= 0.25f) {
        return (value / 0.25f) * p1;
    }
    if (value <= 0.5f) {
        return p1 + (p2 - p1) * ((value - 0.25f) / 0.25f);
    }
    if (value <= 0.75f) {
        return p2 + (p3 - p2) * ((value - 0.5f) / 0.25f);
    }
    return p3 + (1.0f - p3) * ((value - 0.75f) / 0.25f);
}

inline float3 blur3x3(
    device const packed_float3* source,
    uint width,
    uint height,
    uint x,
    uint y
) {
    uint y0 = y > 0u ? y - 1u : 0u;
    uint y2 = min(height - 1u, y + 1u);
    uint x0 = x > 0u ? x - 1u : 0u;
    uint x2 = min(width - 1u, x + 1u);
    float3 row0 = pixelAt(source, width, x0, y0) +
        pixelAt(source, width, x, y0) + pixelAt(source, width, x2, y0);
    float3 row1 = pixelAt(source, width, x0, y) +
        pixelAt(source, width, x, y) + pixelAt(source, width, x2, y);
    float3 row2 = pixelAt(source, width, x0, y2) +
        pixelAt(source, width, x, y2) + pixelAt(source, width, x2, y2);
    float3 sum = row0;
    sum += row1 + row2;
    return sum / 9.0f;
}

)metal" + photoResizeV5ShaderBody("inline ", "float3", "device const packed_float3* source, uint srcRowOffset, uint srcRows, ", "", "float3(source[(uint(clamp(iy, int(srcRowOffset), int(srcRowOffset + srcRows) - 1)) - srcRowOffset) * srcW + uint(clamp(ix, 0, int(srcW) - 1))])") + R"metal(
kernel void resizeBilinear(constant Params& params [[buffer(0)]], device const packed_float3* source [[buffer(1)]], device packed_float3* destination [[buffer(2)]], uint gid [[thread_position_in_grid]]) {
    uint count = params.dstWidth * params.dstRows; if (gid >= count) return;
    uint x = gid % params.dstWidth, y = gid / params.dstWidth + params.dstRowOffset;
    float3 result;
    if (params.basicV5 != 0u && (params.dstWidth < params.srcWidth || params.dstHeight < params.srcHeight)) {
        result = resizeAreaV5(source, params.srcRowOffset, params.srcRows, x, y, params.srcWidth, params.srcHeight, params.dstWidth, params.dstHeight);
    } else {
        float sx = params.dstWidth == 1u ? 0.0f : float(params.srcWidth - 1u) / float(params.dstWidth - 1u);
        float sy = params.dstHeight == 1u ? 0.0f : float(params.srcHeight - 1u) / float(params.dstHeight - 1u);
        result = sampleBilinear(source, params.srcWidth, params.srcHeight, float(x) * sx, float(y) * sy, params.srcRowOffset);
    }
    destination[gid] = packed_float3(result); }

kernel void matrixExposure(
    constant Params& params [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    device const float* basicField [[buffer(3)]],
    constant ColorScienceParams& colorScience [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = params.srcWidth * params.srcHeight;
    if (gid >= count) {
        return;
    }
    float3 result = matrixRGB(float3(source[gid]), params);
    result.r *= params.exposureScale * params.wbR;
    result.g *= params.exposureScale * params.wbG;
    result.b *= params.exposureScale * params.wbB;
    result = csApplyCalibration(result, colorScience);
    if (params.basicToneActive != 0u) {
        uint px = gid % params.srcWidth;
        uint py = gid / params.srcWidth + params.srcRowOffset;
        uint fw = params.basicFieldWidth;
        uint fh = params.basicFieldHeight;
        float u = params.roiOffsetX + ((float(px) + 0.5f) / float(params.srcWidth)) * params.roiScaleX;
        float v = params.roiOffsetY + ((float(py) + 0.5f) / float(params.fullWorkHeight)) * params.roiScaleY;
        float fx = clamp(u * float(fw) - 0.5f, 0.0f, float(fw - 1u));
        float fy = clamp(v * float(fh) - 0.5f, 0.0f, float(fh - 1u));
        uint x0 = uint(floor(fx));
        uint y0 = uint(floor(fy));
        uint x1 = min(x0 + 1u, fw - 1u);
        uint y1 = min(y0 + 1u, fh - 1u);
        float tx = fx - float(x0);
        float ty = fy - float(y0);
        uint i00 = (y0 * fw + x0) * 2u;
        uint i10 = (y0 * fw + x1) * 2u;
        uint i01 = (y1 * fw + x0) * 2u;
        uint i11 = (y1 * fw + x1) * 2u;
        float slope = mix(mix(basicField[i00], basicField[i10], tx),
                          mix(basicField[i01], basicField[i11], tx), ty);
        float intercept = mix(mix(basicField[i00 + 1u], basicField[i10 + 1u], tx),
                              mix(basicField[i01 + 1u], basicField[i11 + 1u], tx), ty);
        result = params.basicV5 != 0u
            ? tcApplyBasicToneV5(result, slope, intercept, params.basicToneV5[0], params.basicToneV5[1], params.basicToneV5[2], params.basicToneV5[3], params.basicToneV5[4], params.basicToneV5[5], params.basicToneV5[6], params.displayInput != 0u)
            : (result * tcBasicToneV3Gain(tcLuminance(result), slope, intercept, params.basicHighlights, params.basicShadows));
    }
    destination[gid] = packed_float3(result);
}

kernel void baseAndLUT(
    constant Params& params [[buffer(0)]],
    texture3d<float, access::read> lut [[texture(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = params.srcWidth * params.srcHeight;
    if (gid >= count) {
        return;
    }
    float3 value = float3(source[gid]);
    bool sceneCompress = params.sceneGamutCompress != 0u;
    uint tGamut = params.targetGamut;
    float3 targetValue = gmLinearSrgbToTarget(value, tGamut);
    float3 base = params.displayInput != 0u
        ? float3(srgbGamma(targetValue.r), srgbGamma(targetValue.g), srgbGamma(targetValue.b))
        : neutralDisplay3Gamut(targetValue, sceneCompress, tGamut);
    if (params.useLut == 0u) {
        destination[gid] = packed_float3(base);
        return;
    }
    float3 filmInput = base;
    if (params.inputIsSRGB != 0u) {
        if (tGamut != 0u) {
            filmInput = params.displayInput != 0u
                ? float3(srgbGamma(value.r), srgbGamma(value.g), srgbGamma(value.b))
                : neutralDisplay3(value, sceneCompress);
        }
    } else {
        float3 gamut = lutMatrixRGB(value, params);
        filmInput = float3(encodePhotoLog(gamut.r, params.inputIsFLog != 0u),
            encodePhotoLog(gamut.g, params.inputIsFLog != 0u), encodePhotoLog(gamut.b, params.inputIsFLog != 0u));
    }
    float3 film = applyLUT(lut, filmInput, params);
    if (params.outputIsLog != 0u) {
        float3 decodedFilm = float3(
            decodePhotoLog(film.r, params.outputIsFLog != 0u),
            decodePhotoLog(film.g, params.outputIsFLog != 0u),
            decodePhotoLog(film.b, params.outputIsFLog != 0u));
        film = neutralDisplay3Gamut(gmLinearSrgbToTarget(decodedFilm, tGamut), sceneCompress, tGamut);
    } else if (tGamut != 0u) {
        film = msConvertDisplaySrgbToTarget(film, tGamut);
    }
    destination[gid] = packed_float3(lerp3(base, film, params.lutStrength));
}

inline float3 applyHsl(float3 pixel, constant Params& params) {
    if (params.hslEnabled == 0u) return pixel;
    float maximum = max(pixel.r, max(pixel.g, pixel.b));
    float minimum = min(pixel.r, min(pixel.g, pixel.b));
    float delta = maximum - minimum;
    if (delta <= 1e-6f) return pixel;
    float hue = maximum == pixel.r ? 60.0f * (pixel.g - pixel.b) / delta :
        maximum == pixel.g ? 60.0f * ((pixel.b - pixel.r) / delta + 2.0f) :
        60.0f * ((pixel.r - pixel.g) / delta + 4.0f);
    if (hue < 0.0f) hue += 360.0f;
    const float centers[9] = {0,30,60,120,180,240,270,300,360};
    uint lower = 0u;
    while (lower < 7u && hue >= centers[lower + 1u]) ++lower;
    uint upper = (lower + 1u) % 8u;
    float blend = (hue - centers[lower]) / (centers[lower + 1u] - centers[lower]);
    blend = blend * blend * (3.0f - 2.0f * blend);
    float dh = params.hslHue[lower] * (1.0f - blend) + params.hslHue[upper] * blend;
    float ds = params.hslSaturation[lower] * (1.0f - blend) + params.hslSaturation[upper] * blend;
    float dl = params.hslLightness[lower] * (1.0f - blend) + params.hslLightness[upper] * blend;
    float lightness = clamp((maximum + minimum) * 0.5f, 0.0f, 1.0f);
    float saturation = delta / max(1e-6f, 1.0f - abs(2.0f * lightness - 1.0f));
    float baseChroma = (1.0f - abs(2.0f * lightness - 1.0f)) * clamp(saturation, 0.0f, 1.0f);
    float colorWeight = clamp(baseChroma * 5.0f, 0.0f, 1.0f);
    dl *= colorWeight * colorWeight * (3.0f - 2.0f * colorWeight);
    if (dh == 0.0f && ds == 0.0f && dl == 0.0f) return pixel;
    float3 residual = float3(0.0f);
    if (minimum < 0.0f || maximum > 1.0f) {
        residual = pixel - ((pixel - minimum) * (baseChroma / delta) + (lightness - baseChroma * 0.5f));
    }
    hue = fmod(hue + dh * 0.3f + 360.0f, 360.0f);
    saturation = clamp(saturation * (1.0f + ds * 0.01f), 0.0f, 1.0f);
    float lightnessGain = exp2(dl * 0.02f);
    lightness = clamp((lightness * lightnessGain) / (lightness * (lightnessGain - 1.0f) + 1.0f), 0.0f, 1.0f);
    float chroma = (2.0f * min(lightness, 1.0f - lightness)) * saturation;
    float x = chroma * (1.0f - abs(fmod(hue / 60.0f, 2.0f) - 1.0f));
    float3 rgb = hue < 60.0f ? float3(chroma,x,0) : hue < 120.0f ? float3(x,chroma,0) :
        hue < 180.0f ? float3(0,chroma,x) : hue < 240.0f ? float3(0,x,chroma) :
        hue < 300.0f ? float3(x,0,chroma) : float3(chroma,0,x);
    return clamp(rgb + (lightness - chroma * 0.5f), 0.0f, 1.0f) + residual;
}

float3 applyGrading(float3 pixel, constant Params& params) {
    return cgApply(pixel,
        float3(params.colorGrading[0], params.colorGrading[1], params.colorGrading[2]), params.colorGradingLuminance[0],
        float3(params.colorGrading[3], params.colorGrading[4], params.colorGrading[5]), params.colorGradingLuminance[1],
        float3(params.colorGrading[6], params.colorGrading[7], params.colorGrading[8]), params.colorGradingLuminance[2],
        float3(params.colorGrading[9], params.colorGrading[10], params.colorGrading[11]), params.colorGradingLuminance[3],
        params.colorGradingBlending, params.colorGradingBalance);
}

inline float evalMasterTone(float x, constant Params& params) {
    if (params.parametricActive != 0u) {
        x = tcParametric(x, params.parametricAmps[0], params.parametricAmps[1],
            params.parametricAmps[2], params.parametricAmps[3],
            params.parametricSplits[0], params.parametricSplits[1], params.parametricSplits[2]);
    }
    if (params.customCurveCount != 0u) {
        return customToneCurve(x, params);
    }
    if (params.toneCurve != 0.0f) {
        float curveStrength = signedPow(params.toneCurve, 1.2f);
        float p1 = clamp(0.25f - curveStrength * 0.2f, 0.0f, 1.0f);
        float p2 = clamp(0.5f + curveStrength * 0.05f, 0.0f, 1.0f);
        float p3 = clamp(0.75f + curveStrength * 0.2f, 0.0f, 1.0f);
        return applyToneCurve(x, p1, p2, p3);
    }
    return x;
}

kernel void convertDisplaySrgbToTargetKernel(
    constant Params& params [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = params.srcWidth * params.srcHeight;
    if (gid >= count) {
        return;
    }
    float3 p = float3(source[gid]);
    destination[gid] = packed_float3(
        params.targetGamut != 0u ? msConvertDisplaySrgbToTarget(p, params.targetGamut) : p);
}

kernel void toneAdjustments(
    constant Params& params [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    constant ColorScienceParams& colorScience [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = params.srcWidth * params.srcHeight;
    if (gid >= count) {
        return;
    }
    float3 inPix = float3(source[gid]);
    float3 raw = csApplyBwMixer(inPix, colorScience);
    float3 lumaC = gmTargetGamutLuma(params.targetGamut);
    float3 pixel = params.basicV3 != 0u
        ? tcBasicBlackWhiteV3(raw, params.blackPoint, params.whitePoint)
        : tcBlackWhite(raw, params.blackPoint, params.whitePoint);
    if (params.toneEnabled == 0u) {
        float4 vA(params.vibranceV5A[0], params.vibranceV5A[1], params.vibranceV5A[2], params.vibranceV5A[3]);
        float4 vB(params.vibranceV5B[0], params.vibranceV5B[1], params.vibranceV5B[2], params.vibranceV5B[3]);
        float3 vibranced = params.basicV5 != 0u ? tcBasicVibranceV5(pixel, params.vibrance, vA, vB, params.targetGamut) : (params.basicV3 != 0u ? tcBasicVibranceV3(pixel, params.vibrance) : tcVibrance(pixel, params.vibrance));
        float3 colored = csApplySelectiveColor(
            csApplyPointColor(applyHsl(vibranced, params), colorScience),
            colorScience
        );
        destination[gid] = packed_float3(applyGrading(colored, params));
        return;
    }
    if (params.basicV3 == 0u) {
        pixel = hsApplyHighlightsShadows(pixel, params.highlights, params.shadows);
    }
    bool masterActive = params.parametricActive != 0u || params.customCurveCount != 0u || params.toneCurve != 0.0f;
    if (masterActive) {
        if (params.curveApplyToLuminosity != 0u) {
            float3 pL = float3(tcSrgbToLinear(pixel.r), tcSrgbToLinear(pixel.g), tcSrgbToLinear(pixel.b));
            float Y = tcLuminosityLinearYWithLuma(pL, lumaC.x, lumaC.z);
            float u = tcLinearToSrgb(max(0.0f, Y));
            float uPrime = evalMasterTone(u, params);
            float Y0 = tcSrgbToLinear(evalMasterTone(0.0f, params));
            pixel = tcLuminosityFinish(pL, Y, uPrime, Y0);
        } else {
            pixel = float3(evalMasterTone(pixel.r, params), evalMasterTone(pixel.g, params), evalMasterTone(pixel.b, params));
        }
    }
    pixel.r = channelToneCurve(pixel.r, 0u, params);
    pixel.g = channelToneCurve(pixel.g, 1u, params);
    pixel.b = channelToneCurve(pixel.b, 2u, params);
    float contrast = clamp(params.contrast, 0.0f, 2.0f);
    float saturation = clamp(params.saturation, 0.0f, 2.0f);
    if (params.basicV5 != 0u && contrast != 1.0f) {
        pixel = tcBasicContrastV5Color(pixel, params.contrastV5Exponent, params.contrastV5PivotScale, params.targetGamut);
    } else if (params.basicV3 != 0u && contrast != 1.0f) {
        float amount = contrast - 1.0f;
        pixel = float3(tcBasicContrastV3(pixel.r, amount), tcBasicContrastV3(pixel.g, amount), tcBasicContrastV3(pixel.b, amount));
    }
    if ((params.basicV3 == 0u && contrast != 1.0f) || saturation != 1.0f) {
        if (params.basicV3 == 0u) {
            pixel = (pixel - 0.5f) * contrast + 0.5f;
        }
        float luminance = dot(pixel, lumaC);
        pixel = float3(
            luminance + (pixel.r - luminance) * saturation,
            luminance + (pixel.g - luminance) * saturation,
            luminance + (pixel.b - luminance) * saturation
        );
    }
    float4 vA(params.vibranceV5A[0], params.vibranceV5A[1], params.vibranceV5A[2], params.vibranceV5A[3]);
    float4 vB(params.vibranceV5B[0], params.vibranceV5B[1], params.vibranceV5B[2], params.vibranceV5B[3]);
    float3 vibranced = params.basicV5 != 0u ? tcBasicVibranceV5(pixel, params.vibrance, vA, vB, params.targetGamut) : (params.basicV3 != 0u ? tcBasicVibranceV3(pixel, params.vibrance) : tcVibrance(pixel, params.vibrance));
    float3 colored = csApplySelectiveColor(
        csApplyPointColor(applyHsl(vibranced, params), colorScience),
        colorScience
    );
    destination[gid] = packed_float3(applyGrading(colored, params));
}

kernel void noiseReduction(
    constant Params& params [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = params.srcWidth * params.srcHeight;
    if (gid >= count) {
        return;
    }
    uint x = gid % params.srcWidth;
    uint y = gid / params.srcWidth;
    float strength = clamp(params.noiseReduction, 0.0f, 1.0f);
    float blend = strength * 0.4f;
    float3 current = float3(source[gid]);
    float3 blurred = blur3x3(source, params.srcWidth, params.srcHeight, x, y);
    destination[gid] = packed_float3(lerp3(current, blurred, blend));
}

kernel void sharpen(
    constant Params& params [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = params.srcWidth * params.srcHeight;
    if (gid >= count) {
        return;
    }
    uint x = gid % params.srcWidth;
    uint y = gid / params.srcWidth;
    float strength = clamp(params.sharpening, 0.0f, 2.0f);
    float3 current = float3(source[gid]);
    float3 blurred = blur3x3(source, params.srcWidth, params.srcHeight, x, y);
    float3 sharpVal = current + strength * (current - blurred);
    current = (params.sceneGamutCompress != 0u) ? sharpVal : clamp(sharpVal, 0.0f, 1.0f);
    destination[gid] = packed_float3(current);
}

// =========================================================================
// Wave 3A: BasicToneV3Field GPU synthesis
// =========================================================================
struct BasicFieldGenParams {
    uint srcWidth;
    uint srcHeight;
    uint fieldWidth;
    uint fieldHeight;
    uint radius;
    float log2Exposure;
    float matrix[9];
    float wbR;
    float wbG;
    float wbB; float varianceEps; uint unrollLuma;
};

kernel void basicFieldGuide(
    constant BasicFieldGenParams& p [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device float2* guide2 [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = p.fieldWidth * p.fieldHeight;
    if (gid >= count) return;
    uint x = gid % p.fieldWidth;
    uint y = gid / p.fieldWidth;
    float sx = float(p.srcWidth) / float(p.fieldWidth);
    float sy = float(p.srcHeight) / float(p.fieldHeight);
    float invArea = 1.0f / (sx * sy);
    float left = float(x) * sx;
    float right = float(x + 1u) * sx;
    float top = float(y) * sy;
    float bottom = float(y + 1u) * sy;
    int iy0 = int(top);
    int iy1 = min(int(p.srcHeight), int(ceil(bottom)));
    int ix0 = int(left);
    int ix1 = min(int(p.srcWidth), int(ceil(right)));
    float sum = 0.0f;
    for (int iy = iy0; iy < iy1; ++iy) {
        float wy = min(bottom, float(iy + 1)) - max(top, float(iy));
        uint rowBase = uint(iy) * p.srcWidth;
        for (int ix = ix0; ix < ix1; ++ix) {
            float wx = min(right, float(ix + 1)) - max(left, float(ix));
            float3 raw = float3(source[rowBase + uint(ix)]);
            float r = (p.matrix[0] * raw.x + p.matrix[1] * raw.y + p.matrix[2] * raw.z) * p.wbR;
            float g = (p.matrix[3] * raw.x + p.matrix[4] * raw.y + p.matrix[5] * raw.z) * p.wbG;
            float b = (p.matrix[6] * raw.x + p.matrix[7] * raw.y + p.matrix[8] * raw.z) * p.wbB;
            float lum = g + 0.2126f * (r - g) + 0.0722f * (b - g);
            float safeL = (lum > 0.0f && lum <= 3.4e38f) ? lum : 0.0f;
            float logLum = (p.unrollLuma != 0u) ? tcBasicToneV5LogLuma(lum, true) : log2(max(safeL, 1e-7f) / 0.1845f);
            sum += (wx * wy) * logLum;
        }
    }
    float val = sum * invArea;
    guide2[gid] = float2(val, val * val);
}

kernel void boxMean2H(
    constant BasicFieldGenParams& p [[buffer(0)]],
    device const float2* src [[buffer(1)]],
    device float2* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = p.fieldWidth * p.fieldHeight;
    if (gid >= count) return;
    int x = int(gid % p.fieldWidth);
    int y = int(gid / p.fieldWidth);
    int first = max(0, x - int(p.radius));
    int last = min(int(p.fieldWidth) - 1, x + int(p.radius));
    uint base = uint(y) * p.fieldWidth;
    float2 sum = float2(0.0f);
    for (int kx = first; kx <= last; ++kx) {
        sum += src[base + uint(kx)];
    }
    dst[gid] = sum / float(last - first + 1);
}

kernel void boxMean2VToSlopeIntercept(
    constant BasicFieldGenParams& p [[buffer(0)]],
    device const float2* src [[buffer(1)]],
    device float2* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = p.fieldWidth * p.fieldHeight;
    if (gid >= count) return;
    int x = int(gid % p.fieldWidth);
    int y = int(gid / p.fieldWidth);
    int first = max(0, y - int(p.radius));
    int last = min(int(p.fieldHeight) - 1, y + int(p.radius));
    float2 sum = float2(0.0f);
    for (int ky = first; ky <= last; ++ky) {
        sum += src[uint(ky) * p.fieldWidth + uint(x)];
    }
    float2 mean2 = sum / float(last - first + 1);
    float variance = max(0.0f, mean2.y - mean2.x * mean2.x);
    float slope = variance / (variance + p.varianceEps);
    float intercept = mean2.x * (1.0f - slope);
    dst[gid] = float2(slope, intercept);
}

kernel void boxMean2VOut(
    constant BasicFieldGenParams& p [[buffer(0)]],
    device const float2* src [[buffer(1)]],
    device float* outBaseField [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = p.fieldWidth * p.fieldHeight;
    if (gid >= count) return;
    int x = int(gid % p.fieldWidth);
    int y = int(gid / p.fieldWidth);
    int first = max(0, y - int(p.radius));
    int last = min(int(p.fieldHeight) - 1, y + int(p.radius));
    float2 sum = float2(0.0f);
    for (int ky = first; ky <= last; ++ky) {
        sum += src[uint(ky) * p.fieldWidth + uint(x)];
    }
    float2 mean2 = sum / float(last - first + 1);
    outBaseField[gid * 2u] = mean2.x;
    outBaseField[gid * 2u + 1u] = mean2.y;
}

kernel void basicFieldDeriveExposure(
    constant BasicFieldGenParams& p [[buffer(0)]],
    device const float* baseField [[buffer(1)]],
    device float* derivedField [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = p.fieldWidth * p.fieldHeight;
    if (gid >= count) return;
    float s = baseField[gid * 2u];
    float b = baseField[gid * 2u + 1u];
    derivedField[gid * 2u] = s;
    derivedField[gid * 2u + 1u] = b + p.log2Exposure * (1.0f - s);
}

// =========================================================================
// Wave 3A: End-of-pipeline Geometry, Output Sharpening, TPDF RGB8/RGBA8
// =========================================================================
struct GeometryGpuParams {
    uint srcWidth;
    uint srcHeight;
    uint outWidth;
    uint outHeight;
    int canvasLeft;
    int canvasTop;
    int canvasWidth;
    int canvasHeight;
    int rotatedWidth;
    int rotatedHeight;
    uint quarterTurns;
    uint flipH;
    uint flipV;
    uint linearExact;
    float cosHi;
    float cosLo;
    float sinHi;
    float sinLo;
    float perspH;
    float perspV;
};

inline float2 dfTwoProd(float a, float b) {
    float p = a * b;
    float e = fma(a, b, -p);
    return float2(p, e);
}

inline float2 dfTwoSum(float a, float b) {
    float s = a + b;
    float v = s - a;
    float e = (a - (s - v)) + (b - v);
    return float2(s, e);
}

inline float2 dfAdd(float2 a, float2 b) {
    float2 s = dfTwoSum(a.x, b.x);
    float2 t = dfTwoSum(a.y, b.y);
    s.y += t.x;
    s = dfTwoSum(s.x, s.y);
    s.y += t.y;
    return dfTwoSum(s.x, s.y);
}

inline float2 dfMulSplit(float a, float2 b) {
    float2 p = dfTwoProd(a, b.x);
    p.y += a * b.y;
    return dfTwoSum(p.x, p.y);
}

inline float3 geomSampleBilinear(device const packed_float3* src, uint w, uint h, float px, float py) {
    float x = clamp(px, 0.0f, float(w - 1u));
    float y = clamp(py, 0.0f, float(h - 1u));
    uint left = uint(x);
    uint top = uint(y);
    uint right = min(left + 1u, w - 1u);
    uint bottom = min(top + 1u, h - 1u);
    float dx = x - float(left);
    float dy = y - float(top);
    float3 c00 = float3(src[top * w + left]);
    float3 c10 = float3(src[top * w + right]);
    float3 c01 = float3(src[bottom * w + left]);
    float3 c11 = float3(src[bottom * w + right]);
    return lerp3(lerp3(c00, c10, dx), lerp3(c01, c11, dx), dy);
}

kernel void geometryTransform(
    constant GeometryGpuParams& g [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = g.outWidth * g.outHeight;
    if (gid >= count) return;
    uint x = gid % g.outWidth;
    uint y = gid / g.outWidth;
    float px;
    float py;
    if (g.linearExact != 0u) {
        px = float(g.canvasLeft + int(x));
        py = float(g.canvasTop + int(y));
    } else {
        float dx = float(g.canvasLeft + int(x)) - float(g.canvasWidth - 1) * 0.5f;
        float dy = float(g.canvasTop + int(y)) - float(g.canvasHeight - 1) * 0.5f;
        float2 cosDf = float2(g.cosHi, g.cosLo);
        float2 sinDf = float2(g.sinHi, g.sinLo);
        float2 rxDf = dfAdd(dfMulSplit(dx, cosDf), dfMulSplit(dy, sinDf));
        float2 ryDf = dfAdd(dfMulSplit(-dx, sinDf), dfMulSplit(dy, cosDf));
        float rx = rxDf.x + rxDf.y;
        float ry = ryDf.x + ryDf.y;
        float denom = 1.0f + 0.25f * g.perspH * (2.0f * rx / float(g.rotatedWidth)) +
            0.25f * g.perspV * (2.0f * ry / float(g.rotatedHeight));
        px = float(g.rotatedWidth - 1) * 0.5f + rx / denom;
        py = float(g.rotatedHeight - 1) * 0.5f + ry / denom;
    }
    if (g.flipH != 0u) px = float(g.rotatedWidth - 1) - px;
    if (g.flipV != 0u) py = float(g.rotatedHeight - 1) - py;
    float sx;
    float sy;
    if (g.quarterTurns == 1u) {
        sx = py;
        sy = float(g.srcHeight - 1u) - px;
    } else if (g.quarterTurns == 2u) {
        sx = float(g.srcWidth - 1u) - px;
        sy = float(g.srcHeight - 1u) - py;
    } else if (g.quarterTurns == 3u) {
        sx = float(g.srcWidth - 1u) - py;
        sy = px;
    } else {
        sx = px;
        sy = py;
    }
    if (g.linearExact != 0u) {
        int ix = clamp(int(rint(sx)), 0, int(g.srcWidth) - 1);
        int iy = clamp(int(rint(sy)), 0, int(g.srcHeight) - 1);
        destination[gid] = source[uint(iy) * g.srcWidth + uint(ix)];
    } else {
        destination[gid] = packed_float3(geomSampleBilinear(source, g.srcWidth, g.srcHeight, sx, sy));
    }
}

struct OutputPostParams {
    uint width;
    uint height;
    float strength;
    uint channels;
};

inline float outSharpenLuma(float3 p, uint targetGamut) {
    if (targetGamut == 1u) return 0.2289746f * p.x + 0.6917385f * p.y + 0.0792869f * p.z;
    if (targetGamut == 2u) return 0.2973610f * p.x + 0.6273550f * p.y + 0.0752840f * p.z;
    if (targetGamut == 3u) return 0.2880402f * p.x + 0.7118741f * p.y + 0.0000857f * p.z;
    return 0.2126f * p.x + 0.7152f * p.y + 0.0722f * p.z;
}

kernel void outputSharpen3x3(
    constant OutputPostParams& p [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = p.width * p.height;
    if (gid >= count) return;
    uint x = gid % p.width;
    uint y = gid / p.width;
    float3 cur = float3(source[gid]);
    if (p.width <= 1u || p.height <= 1u || p.strength <= 0.0f) {
        destination[gid] = packed_float3(cur);
        return;
    }
    uint tGamut = (p.channels >> 28) & 0x3u;
    uint xm = x > 0u ? (x - 1u) : 0u;
    uint xp = (x + 1u < p.width) ? (x + 1u) : (p.width - 1u);
    uint ym = y > 0u ? (y - 1u) : 0u;
    uint yp = (y + 1u < p.height) ? (y + 1u) : (p.height - 1u);

    float l00 = outSharpenLuma(float3(source[ym * p.width + xm]), tGamut);
    float l10 = outSharpenLuma(float3(source[ym * p.width + x]), tGamut);
    float l20 = outSharpenLuma(float3(source[ym * p.width + xp]), tGamut);
    float l01 = outSharpenLuma(float3(source[y * p.width + xm]), tGamut);
    float l11 = outSharpenLuma(cur, tGamut);
    float l21 = outSharpenLuma(float3(source[y * p.width + xp]), tGamut);
    float l02 = outSharpenLuma(float3(source[yp * p.width + xm]), tGamut);
    float l12 = outSharpenLuma(float3(source[yp * p.width + x]), tGamut);
    float l22 = outSharpenLuma(float3(source[yp * p.width + xp]), tGamut);

    float row0 = (l00 + 2.0f * l10 + l20) * 0.25f;
    float row1 = (l01 + 2.0f * l11 + l21) * 0.25f;
    float row2 = (l02 + 2.0f * l12 + l22) * 0.25f;
    float blurLuma = (row0 + 2.0f * row1 + row2) * 0.25f;
    float detail = l11 - blurLuma;
    float weight = clamp((abs(detail) - 0.008f) / 0.032f, 0.0f, 1.0f);
    float delta = clamp(detail * weight * p.strength, -0.15f, 0.15f);
    float3 outRgb = cur + float3(delta);
    destination[gid] = packed_float3((p.channels & 0x80000000u) != 0u ? outRgb : clamp(outRgb, 0.0f, 1.0f));
}

inline uchar quantizeTpdfChannel(float value, uint x, uint y) {
    if (!(value > 0.0f)) return uchar(0);
    if (value >= 1.0f) return uchar(255);
    uint h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    float u1 = float(h & 0xFFFFu) * (1.0f / 65536.0f);
    float u2 = float(h >> 16) * (1.0f / 65536.0f);
    float dither = (u1 - u2) * 0.498f;
    int q = int(value * 255.0f + dither + 0.5f);
    return uchar(clamp(q, 0, 255));
}

kernel void quantizeTpdfUint8(
    constant OutputPostParams& p [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device uchar* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = p.width * p.height;
    if (gid >= count) return;
    uint x = gid % p.width;
    uint y = gid / p.width;
    uint chCount = p.channels & 0xFFu;
    uint tGamut = (p.channels >> 28) & 0x3u;
    float3 px = msSrgbWorkingToTargetTrc(float3(source[gid]), tGamut);
    uint off = gid * chCount;
    destination[off] = quantizeTpdfChannel(px.x, x, y);
    destination[off + 1u] = quantizeTpdfChannel(px.y, x, y);
    destination[off + 2u] = quantizeTpdfChannel(px.z, x, y);
    if (chCount == 4u) {
        destination[off + 3u] = uchar(255);
    }
}

kernel void quantizeTpdfTexture(
    constant OutputPostParams& p [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    texture2d<float, access::write> destination [[texture(0)]],
    uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    uint idx = gid.y * p.width + gid.x;
    uint tGamut = (p.channels >> 28) & 0x3u;
    float3 px = msSrgbWorkingToTargetTrc(float3(source[idx]), tGamut);
    float r = float(quantizeTpdfChannel(px.x, gid.x, gid.y)) / 255.0f;
    float g = float(quantizeTpdfChannel(px.y, gid.x, gid.y)) / 255.0f;
    float b = float(quantizeTpdfChannel(px.z, gid.x, gid.y)) / 255.0f;
    destination.write(float4(r, g, b, 1.0f), gid);
}
)metal";
    return source;
}

inline const std::string& photoSpatialMetalShaderSource() {
    static const std::string source = std::string(R"metal(
#include <metal_stdlib>
using namespace metal;

struct SpatialParams {
    uint width;
    uint height;
    uint rowOffset;
    uint rows;
    uint srcRowOffset;
    uint auxRowOffset;
    uint radius;
    uint stage;
    float strength;
    float sharpenCoring;
    float sharpenMaskLow;
    float sharpenMaskSpan;
    float defringePurpleNorm;
    float defringePurpleCenter;
    float defringeGreenNorm;
    float defringeGreenCenter;
    float4 airlight;
    uint4 flags;
    uint4 bandDims;
    float4 weights[7];
    float4 roiRect;
};

inline float3 spLoadBand(device const packed_float3* buf, int x, int y, uint w, uint rowOff, uint rowCount) {
    uint cx = uint(clamp(x, 0, int(w) - 1));
    int minY = int(rowOff);
    int maxY = minY + int(max(1u, rowCount)) - 1;
    uint cy = uint(clamp(y, minY, maxY));
    return float3(buf[(cy - rowOff) * w + cx]);
}

inline float spReadWeight(constant SpatialParams& p, uint idx) {
    float4 wv = p.weights[idx >> 2u];
    uint lane = idx & 3u;
    return lane == 0u ? wv.x : (lane == 1u ? wv.y : (lane == 2u ? wv.z : wv.w));
}

#define SP_FN inline
#define SP_V3 float3
#define SP_V3C(x, y, z) float3((x), (y), (z))
#define SP_CTX_DECL , constant SpatialParams& sp, device const packed_float3* spSrc, device const packed_float3* spAux, device const float* spField
#define SP_CTX_ARG , sp, spSrc, spAux, spField
#define SP_SRC(ix, iy) spLoadBand(spSrc, (ix), (iy), sp.width, sp.srcRowOffset, sp.bandDims.x)
#define SP_AUX(ix, iy) spLoadBand(spAux, (ix), (iy), sp.width, sp.auxRowOffset, sp.bandDims.y)
#define SP_FIELD(idx) spField[(idx)]
#define SP_FINITE(v) all(isfinite(v))
#define SP_WEIGHT(idx) spReadWeight(sp, (idx))
#define SP_WIDTH sp.width
#define SP_HEIGHT sp.height
#define SP_RADIUS sp.radius
#define SP_STRENGTH sp.strength
#define SP_SHARPEN_CORING sp.sharpenCoring
#define SP_SHARPEN_MASK_LOW sp.sharpenMaskLow
#define SP_SHARPEN_MASK_SPAN sp.sharpenMaskSpan
#define SP_PURPLE_NORM sp.defringePurpleNorm
#define SP_PURPLE_CENTER sp.defringePurpleCenter
#define SP_GREEN_NORM sp.defringeGreenNorm
#define SP_GREEN_CENTER sp.defringeGreenCenter
#define SP_AIRLIGHT sp.airlight
#define SP_FLAGS sp.flags
#define SP_ROI_RECT sp.roiRect
)metal") + photoSpatialShaderBody() + R"metal(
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

#define DEFINE_SPATIAL_KERNEL(KERNEL_NAME, HELPER_FN) \
kernel void KERNEL_NAME( \
    constant SpatialParams& sp [[buffer(0)]], \
    device const packed_float3* spSrc [[buffer(1)]], \
    device packed_float3* spDst [[buffer(2)]], \
    device const packed_float3* spAux [[buffer(3)]], \
    device const float* spField [[buffer(4)]], \
    uint gid [[thread_position_in_grid]]) { \
    if (gid >= sp.width * sp.rows) return; \
    int x = int(gid % sp.width); \
    int y = int(gid / sp.width + sp.rowOffset); \
    spDst[gid] = packed_float3(HELPER_FN(x, y, sp, spSrc, spAux, spField)); \
}

DEFINE_SPATIAL_KERNEL(spatialDefringe, spDefringePixel)
DEFINE_SPATIAL_KERNEL(spatialDehaze, spDehazePixel)
DEFINE_SPATIAL_KERNEL(spatialClarity, spClarityPixel)
DEFINE_SPATIAL_KERNEL(spatialTextureBlurH, spTextureBlurHPixel)
DEFINE_SPATIAL_KERNEL(spatialTextureApplyV, spTextureApplyVPixel)
DEFINE_SPATIAL_KERNEL(spatialTextureV5Apply, spTextureV5ApplyPixel)
DEFINE_SPATIAL_KERNEL(spatialSharpenPrepH, spSharpenPrepHPixel)
DEFINE_SPATIAL_KERNEL(spatialSharpenPrepV, spSharpenPrepVPixel)
DEFINE_SPATIAL_KERNEL(spatialSharpenMaskH, spSharpenMaskHPixel)
DEFINE_SPATIAL_KERNEL(spatialSharpenApply, spSharpenApplyPixel)
#undef DEFINE_SPATIAL_KERNEL

// =========================================================================
// Wave 3A: GPU DehazeAnalysis & ClarityField (1024-edge analysis plane)
// =========================================================================
struct AtmoFieldParams {
    uint srcWidth;
    uint srcHeight;
    uint aw;
    uint ah;
    uint radius;
    uint basicV3;
    float epsilon;
    float minTransmission;
    uint topCount;
    uint totalPixels;
    uint numGroups;
    uint pad0;
};

inline float atmoDecodeSrgb(float x) {
    float c = clamp(x, 0.0f, 1.0f);
    return c <= 0.04045f ? c / 12.92f : pow((c + 0.055f) / 1.055f, 2.4f);
}

inline float atmoLuma(float3 p) {
    return p.y + 0.2126f * (p.x - p.y) + 0.0722f * (p.z - p.y);
}

kernel void atmoAnalysisImage(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const packed_float3* src [[buffer(1)]],
    device packed_float3* analysisOut [[buffer(2)]],
    device float* darkOut [[buffer(3)]],
    device float* lumaOut [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = p.aw * p.ah;
    if (gid >= count) return;
    uint x = gid % p.aw, y = gid / p.aw;
    float sx = float(p.srcWidth) / float(p.aw), sy = float(p.srcHeight) / float(p.ah), invArea = 1.0f / (sx * sy);
    float left = float(x) * sx, right = float(x + 1u) * sx, top = float(y) * sy, bottom = float(y + 1u) * sy;
    int iy0 = int(top), iy1 = min(int(p.srcHeight), int(ceil(bottom))), ix0 = int(left), ix1 = min(int(p.srcWidth), int(ceil(right)));
    bool isClV5 = (p.basicV3 & 4u) != 0u;
    float3 acc = float3(0.0f); float accL = 0.0f, accE = 0.0f;
    for (int iy = iy0; iy < iy1; ++iy) {
        float wy = min(bottom, float(iy + 1)) - max(top, float(iy)); uint rowBase = uint(iy) * p.srcWidth;
        for (int ix = ix0; ix < ix1; ++ix) {
            float w = (min(right, float(ix + 1)) - max(left, float(ix))) * wy;
            float3 px = float3(src[rowBase + uint(ix)]);
            if (isClV5) {
                float yv = (isfinite(px.x) && isfinite(px.y) && isfinite(px.z)) ? dot(max(spDehazeV5ToPP(spDehazeV5Decode3(px), p.pad0), float3(0.0f)).xy, float2(0.288f, 0.712f)) : 0.0f;
                float yc = clamp(yv, 0.0f, 1.0f);
                accL += w * log2((spClarityV5Unroll1(yv) + 0.001953125f) * 5.4200542005f);
                accE += w * ((yc <= 0.0031308f) ? (12.92f * yc) : (1.055f * pow(max(yc, 0.0031308f), 0.416666657f) - 0.055f));
            } else acc += w * float3(atmoDecodeSrgb(px.x), atmoDecodeSrgb(px.y), atmoDecodeSrgb(px.z));
        }
    }
    if (isClV5) { darkOut[gid] = accL * invArea; lumaOut[gid] = accE * invArea; return; }
    float3 rgb = acc * invArea;
    if ((p.basicV3 & 2u) != 0u) {
        float3 ppLin = max(spDehazeV5ToPP(rgb, p.pad0), float3(0.0f));
        rgb = spDehazeV5Encode3(ppLin);
        analysisOut[gid] = packed_float3(rgb);
        darkOut[gid] = min(rgb.x, min(rgb.y, rgb.z));
        lumaOut[gid] = 0.288f * rgb.x + 0.712f * rgb.y;
        return;
    }
    analysisOut[gid] = packed_float3(rgb);
    darkOut[gid] = min(rgb.x, min(rgb.y, rgb.z));
    float lum = atmoLuma(rgb);
    lumaOut[gid] = (p.basicV3 & 1u) != 0u ? sqrt(max(lum, 0.0f)) : lum;
}

kernel void atmoMinH(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* src [[buffer(1)]],
    device float* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.aw * p.ah) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, x - int(p.radius));
    int last = min(int(p.aw) - 1, x + int(p.radius));
    uint base = uint(y) * p.aw;
    float m = src[base + uint(first)];
    bool isMax = (p.basicV3 & 4u) != 0u;
    for (int kx = first + 1; kx <= last; ++kx) m = isMax ? max(m, src[base + uint(kx)]) : min(m, src[base + uint(kx)]);
    dst[gid] = m;
}

kernel void atmoMinV(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* src [[buffer(1)]],
    device float* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.aw * p.ah) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, y - int(p.radius));
    int last = min(int(p.ah) - 1, y + int(p.radius));
    float m = src[uint(first) * p.aw + uint(x)];
    bool isMax = (p.basicV3 & 4u) != 0u;
    for (int ky = first + 1; ky <= last; ++ky) m = isMax ? max(m, src[uint(ky) * p.aw + uint(x)]) : min(m, src[uint(ky) * p.aw + uint(x)]);
    dst[gid] = m;
}

kernel void atmoDarkHistogram(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* darkMin [[buffer(1)]],
    device atomic_uint* hist [[buffer(2)]],
    uint gid [[thread_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]],
    uint threads [[threads_per_threadgroup]]) {
    threadgroup atomic_uint localHist[4096];
    for (uint i = tid; i < 4096u; i += threads) {
        atomic_store_explicit(&localHist[i], 0u, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (gid < p.totalPixels) {
        float v = clamp(darkMin[gid], 0.0f, 1.0f);
        uint bin = min(4095u, uint(v * 4095.0f));
        atomic_fetch_add_explicit(&localHist[bin], 1u, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint i = tid; i < 4096u; i += threads) {
        uint c = atomic_load_explicit(&localHist[i], memory_order_relaxed);
        if (c > 0u) {
            atomic_fetch_add_explicit(&hist[i], c, memory_order_relaxed);
        }
    }
}

kernel void atmoFindAirlightThreshold(
    constant AtmoFieldParams& p [[buffer(0)]], device const uint* hist [[buffer(1)]],
    device uint* outState [[buffer(2)]], device const float* darkMin [[buffer(3)]],
    uint tid [[thread_position_in_threadgroup]], uint threads [[threads_per_threadgroup]]) {
    threadgroup uint sG[128], sE[128], sBin;
    uint target = max(1u, p.topCount);
    if (tid == 0u) {
        uint cum = 0u, threshBin = 0u, remaining = target;
        for (int b = 4095; b >= 0; --b) {
            uint c = hist[uint(b)];
            if (cum + c >= target) { threshBin = uint(b); remaining = target - cum; break; }
            cum += c;
        }
        sBin = threshBin; outState[0] = threshBin; outState[1] = remaining;
    }
    if ((p.basicV3 & 2u) == 0u) return;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    float lo = float(sBin) / 4095.0f, hi = min(1.0f, float(sBin + 1u) / 4095.0f), tv = lo;
    uint needEq = target;
    for (int it = 0; it < 20; ++it) {
        float mid = (it == 19) ? lo : 0.5f * (lo + hi); uint cg = 0u, ce = 0u;
        for (uint i = tid; i < p.totalPixels; i += threads) {
            float v = clamp(darkMin[i], 0.0f, 1.0f);
            if (v > mid) ++cg; else if (v == mid) ++ce;
        }
        sG[tid] = cg; sE[tid] = ce; threadgroup_barrier(mem_flags::mem_threadgroup);
        for (uint st = threads >> 1u; st > 0u; st >>= 1u) {
            if (tid < st) { sG[tid] += sG[tid + st]; sE[tid] += sE[tid + st]; }
            threadgroup_barrier(mem_flags::mem_threadgroup);
        }
        uint totG = sG[0], totE = sE[0]; threadgroup_barrier(mem_flags::mem_threadgroup);
        if (totG >= target) { lo = mid; tv = mid; needEq = 0u; }
        else if (totG + totE >= target) { tv = mid; needEq = target - totG; break; }
        else { hi = mid; tv = mid; needEq = target - totG; }
    }
    if (tid == 0u) { outState[1] = needEq; outState[2] = as_type<uint>(tv); }
}

kernel void atmoSumAirlightPartials(
    constant AtmoFieldParams& p [[buffer(0)]], device const packed_float3* analysis [[buffer(1)]],
    device const float* darkMin [[buffer(2)]], device const uint* threshState [[buffer(3)]],
    device float4* partials [[buffer(4)]], uint gid [[thread_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]], uint groupId [[threadgroup_position_in_grid]],
    uint threads [[threads_per_threadgroup]], uint gridThreads [[threads_per_grid]]) {
    threadgroup float4 sStrict[256], sBound[256];
    uint threshBin = threshState[0]; float threshVal = as_type<float>(threshState[2]);
    bool isV5 = (p.basicV3 & 2u) != 0u;
    float4 strictAcc = float4(0.0f), boundAcc = float4(0.0f);
    for (uint i = gid; i < p.totalPixels; i += gridThreads) {
        float v = clamp(darkMin[i], 0.0f, 1.0f);
        if (isV5) {
            if (v > threshVal) strictAcc += float4(float3(analysis[i]), 1.0f);
            else if (v == threshVal) boundAcc += float4(float3(analysis[i]), 1.0f);
        } else {
            uint bin = min(4095u, uint(v * 4095.0f));
            if (bin > threshBin) strictAcc += float4(float3(analysis[i]), 1.0f);
            else if (bin == threshBin) boundAcc += float4(float3(analysis[i]), 1.0f);
        }
    }
    sStrict[tid] = strictAcc; sBound[tid] = boundAcc;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint stride = threads >> 1u; stride > 0u; stride >>= 1u) {
        if (tid < stride) { sStrict[tid] += sStrict[tid + stride]; sBound[tid] += sBound[tid + stride]; }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
    if (tid == 0u) { partials[groupId * 2u] = sStrict[0]; partials[groupId * 2u + 1u] = sBound[0]; }
}

kernel void atmoFinalizeAirlight(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const uint* threshState [[buffer(1)]],
    device const float4* partials [[buffer(2)]],
    device float* dehazeField [[buffer(3)]],
    uint tid [[thread_position_in_threadgroup]]) {
    if (tid != 0u) return;
    float4 strictSum = float4(0.0f), boundSum = float4(0.0f);
    for (uint g = 0u; g < p.numGroups; ++g) { strictSum += partials[g * 2u]; boundSum += partials[g * 2u + 1u]; }
    float remaining = float(threshState[1]);
    float takeRatio = boundSum.w > 0.0f ? min(1.0f, remaining / boundSum.w) : 0.0f;
    float3 air = (strictSum.xyz + boundSum.xyz * takeRatio) / max(1.0f, strictSum.w + boundSum.w * takeRatio);
    float gray = atmoLuma(air);
    float3 finalAir = ((p.basicV3 & 2u) != 0u) ? max(air, float3(0.05f)) : clamp(float3(0.85f * gray) + 0.15f * air, 0.1f, 0.95f);
    uint airOffset = p.totalPixels * 3u;
    dehazeField[airOffset] = finalAir.x; dehazeField[airOffset + 1u] = finalAir.y; dehazeField[airOffset + 2u] = finalAir.z;
}

kernel void atmoDehazeNormDark(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const packed_float3* analysis [[buffer(1)]],
    device const float* dehazeField [[buffer(2)]],
    device float* normDarkOut [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    uint airOffset = p.totalPixels * 3u;
    float3 air = float3(dehazeField[airOffset], dehazeField[airOffset + 1u], dehazeField[airOffset + 2u]);
    float3 px = float3(analysis[gid]);
    normDarkOut[gid] = min(px.x / air.x, min(px.y / air.y, px.z / air.z));
}

kernel void atmoDehazeTransmission(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* darkMin [[buffer(1)]],
    device float* transOut [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    transOut[gid] = clamp(1.0f - 0.85f * darkMin[gid], p.minTransmission, 1.0f);
}

kernel void atmoBoxMean4H(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* guide [[buffer(1)]],
    device const float* input [[buffer(2)]],
    device float4* dst [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, x - int(p.radius));
    int last = min(int(p.aw) - 1, x + int(p.radius));
    uint base = uint(y) * p.aw;
    float4 sum = float4(0.0f);
    for (int kx = first; kx <= last; ++kx) {
        uint idx = base + uint(kx);
        float g = guide[idx];
        float q = input[idx];
        sum += float4(g, q, g * g, g * q);
    }
    dst[gid] = sum / float(last - first + 1);
}

kernel void atmoBoxMean4VCoeff(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float4* src [[buffer(1)]],
    device float4* coeffOut [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, y - int(p.radius));
    int last = min(int(p.ah) - 1, y + int(p.radius));
    float4 sum = float4(0.0f);
    for (int ky = first; ky <= last; ++ky) {
        sum += src[uint(ky) * p.aw + uint(x)];
    }
    float4 m = sum / float(last - first + 1);
    float cov = m.z - m.x * m.x;
    float variance = max(0.0f, cov);
    float a = (m.w - m.x * m.y) / (variance + p.epsilon);
    float b = m.y - a * m.x;
    coeffOut[gid] = float4(a, b, variance, 0.0f);
}

kernel void atmoBoxMean4HVec(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float4* src [[buffer(1)]],
    device float4* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, x - int(p.radius));
    int last = min(int(p.aw) - 1, x + int(p.radius));
    uint base = uint(y) * p.aw;
    float4 sum = float4(0.0f);
    for (int kx = first; kx <= last; ++kx) {
        sum += src[base + uint(kx)];
    }
    dst[gid] = sum / float(last - first + 1);
}

kernel void atmoBoxMean4VPackDehaze(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float4* meanSrc [[buffer(1)]],
    device const float4* varSrc [[buffer(2)]],
    device float* dehazeField [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, y - int(p.radius));
    int last = min(int(p.ah) - 1, y + int(p.radius));
    float4 sum = float4(0.0f);
    for (int ky = first; ky <= last; ++ky) {
        sum += meanSrc[uint(ky) * p.aw + uint(x)];
    }
    float4 avg = sum / float(last - first + 1);
    dehazeField[gid] = avg.x;
    dehazeField[p.totalPixels + gid] = avg.y;
    dehazeField[p.totalPixels * 2u + gid] = varSrc[gid].z;
}

kernel void atmoBoxMean1H(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* src [[buffer(1)]],
    device float* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, x - int(p.radius));
    int last = min(int(p.aw) - 1, x + int(p.radius));
    uint base = uint(y) * p.aw;
    float sum = 0.0f;
    for (int kx = first; kx <= last; ++kx) {
        sum += src[base + uint(kx)];
    }
    dst[gid] = sum / float(last - first + 1);
}

kernel void atmoBoxMean1V(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* src [[buffer(1)]],
    device float* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, y - int(p.radius));
    int last = min(int(p.ah) - 1, y + int(p.radius));
    float sum = 0.0f;
    for (int ky = first; ky <= last; ++ky) {
        sum += src[uint(ky) * p.aw + uint(x)];
    }
    dst[gid] = sum / float(last - first + 1);
}

kernel void atmoSelfGuidedCoeff(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* medium [[buffer(1)]],
    device float4* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, x - int(p.radius));
    int last = min(int(p.aw) - 1, x + int(p.radius));
    uint base = uint(y) * p.aw;
    float2 sum = float2(0.0f);
    for (int kx = first; kx <= last; ++kx) {
        float g = medium[base + uint(kx)];
        sum += float2(g, g * g);
    }
    dst[gid] = float4(sum / float(last - first + 1), 0.0f, 0.0f);
}

kernel void atmoSelfGuidedVCoeff(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float4* src [[buffer(1)]],
    device float4* coeffOut [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, y - int(p.radius));
    int last = min(int(p.ah) - 1, y + int(p.radius));
    float2 sum = float2(0.0f);
    for (int ky = first; ky <= last; ++ky) {
        sum += src[uint(ky) * p.aw + uint(x)].xy;
    }
    float2 m = sum / float(last - first + 1);
    float cov = m.y - m.x * m.x;
    float variance = max(0.0f, cov);
    float a = cov / (variance + p.epsilon);
    float b = m.x - a * m.x;
    coeffOut[gid] = float4(a, b, variance, 0.0f);
}

inline float atmoSmooth(float x) {
    float c = clamp(x, 0.0f, 1.0f);
    return c * c * (3.0f - 2.0f * c);
}

kernel void atmoPackClarityField(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float* medium [[buffer(1)]],
    device const float4* meanCoeffSrc [[buffer(2)]],
    device const float4* varSrc [[buffer(3)]],
    device float* clarityField [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw);
    int y = int(gid / p.aw);
    int first = max(0, y - int(p.radius));
    int last = min(int(p.ah) - 1, y + int(p.radius));
    float2 sum = float2(0.0f);
    for (int ky = first; ky <= last; ++ky) {
        sum += meanCoeffSrc[uint(ky) * p.aw + uint(x)].xy;
    }
    float2 ab = sum / float(last - first + 1);
    float med = medium[gid];
    float diff = med - (ab.x * med + ab.y);
    float variance = varSrc[gid].z;
    float edge = 1.0f / (1.0f + variance / 0.002f);
    float res = p.basicV3 != 0u
        ? clamp(diff, -0.15f, 0.15f)
        : clamp(diff, -0.08f, 0.08f) * edge * edge * atmoSmooth(abs(diff) / 0.001f);
    clarityField[gid] = med;
    clarityField[p.totalPixels + gid] = res;
}
)metal" + photoTextureV5MetalAtmoKernels() + R"metal(
// =========================================================================
// Wave 3A: Fused Metal Chroma Denoise (mode 1 & mode 2)
// =========================================================================
struct ChromaGpuParams {
    uint width;
    uint height;
    uint coarse;
    uint patchCols;
    uint patchRows;
    uint patchCount;
    uint radius;
    float epsilon;
    uint tileOffsetY;
    uint tileRows;
    uint bufWidth;
    uint bufHeight;
    uint srcOffsetY;
    uint channels;
    uint targetGamut;
    uint allowUnbounded;
    float weights[25];
};

struct ChromaTileNoiseGpu {
    float sigma0;
    float sigma1;
    float sigma2;
    float lightness;
    float powerSigma;
    uint valid;
};

struct ChromaNoiseProfileGpu {
    uint tiles;
    float confidence;
    float sigma;
    uint levelCount;
    float levelLights[8];
    float levelSigmas[8];
};

inline int cdReflect101(int index, int length) {
    if (length <= 1) return 0;
    int period = 2 * (length - 1);
    index %= period;
    if (index < 0) index += period;
    return index < length ? index : (period - index);
}

inline int cdReflect100(int index, int length) {
    if (length <= 1) return 0;
    int period = 2 * length;
    index %= period;
    if (index < 0) index += period;
    return index < length ? index : (period - index - 1);
}

inline float cdSrgbDecode(float c) {
    float a = abs(c);
    float lin = a <= 0.04045f ? a / 12.92f : pow((a + 0.055f) / 1.055f, 2.4f);
    return c < 0.0f ? -lin : lin;
}

inline float cdSrgbEncode(float x) {
    float a = abs(x);
    float enc = a <= 0.0031308f ? a * 12.92f : (1.055f * pow(a, 1.0f / 2.4f) - 0.055f);
    return x < 0.0f ? -enc : enc;
}

inline float3 cdTargetToSrgbLin(float r, float g, float b, uint targetGamut) {
    if (targetGamut == 1u) {
        return float3(
            1.224740028f * r - 0.224908710f * g + 0.000168768f * b,
            -0.042057820f * r + 1.042100787f * g - 0.000043081f * b,
            -0.019642184f * r - 0.078656398f * g + 1.098298669f * b);
    }
    if (targetGamut == 2u) {
        return float3(
            1.398283362f * r - 0.398283184f * g,
            g,
            -0.042938285f * g + 1.042938232f * b);
    }
    if (targetGamut == 3u) {
        return float3(
            2.034076452f * r - 0.727334321f * g - 0.306741774f * b,
            -0.228813529f * r + 1.231730223f * g - 0.002916921f * b,
            -0.008569776f * r - 0.153286621f * g + 1.161856651f * b);
    }
    return float3(r, g, b);
}

inline float3 cdSrgbLinToTarget(float r, float g, float b, uint targetGamut) {
    if (targetGamut == 1u) {
        return float3(
            0.822594106f * r + 0.177525222f * g - 0.000119479f * b,
            0.033199582f * r + 0.966767907f * g + 0.000032819f * b,
            0.017089067f * r + 0.072411507f * g + 0.910499394f * b);
    }
    if (targetGamut == 2u) {
        return float3(
            0.715162575f * r + 0.284837186f * g,
            g,
            0.041170489f * g + 0.958829522f * b);
    }
    if (targetGamut == 3u) {
        return float3(
            0.529345930f * r + 0.330072820f * g + 0.140581265f * b,
            0.098374397f * r + 0.873461008f * g + 0.028164698f * b,
            0.016883194f * r + 0.117672488f * g + 0.865444303f * b);
    }
    return float3(r, g, b);
}

kernel void chromaRgbToLab(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* rgb [[buffer(1)]],
    device packed_float3* lab [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint count = c.width * c.height;
    if (gid >= count) return;
    float3 p = float3(rgb[gid]);
    if (c.allowUnbounded == 0u && c.targetGamut == 0u) {
        p = clamp(p, 0.0f, 1.0f);
    }
    float r = cdSrgbDecode(p.x);
    float g = cdSrgbDecode(p.y);
    float b = cdSrgbDecode(p.z);
    float3 srgbLin = cdTargetToSrgbLin(r, g, b, c.targetGamut);
    float X = (0.412453f * srgbLin.x + 0.357580f * srgbLin.y + 0.180423f * srgbLin.z) * (1.0f / 0.950456f);
    float Y = (0.212671f * srgbLin.x + 0.715160f * srgbLin.y + 0.072169f * srgbLin.z);
    float Z = (0.019334f * srgbLin.x + 0.119193f * srgbLin.y + 0.950227f * srgbLin.z) * (1.0f / 1.088754f);
    float fX = X > 0.008856f ? pow(X, 1.0f / 3.0f) : (7.787f * X + 16.0f / 116.0f);
    float fY = Y > 0.008856f ? pow(Y, 1.0f / 3.0f) : (7.787f * Y + 16.0f / 116.0f);
    float fZ = Z > 0.008856f ? pow(Z, 1.0f / 3.0f) : (7.787f * Z + 16.0f / 116.0f);
    float L = Y > 0.008856f ? (116.0f * fY - 16.0f) : (903.3f * Y);
    float A = 500.0f * (fX - fY);
    float B = 200.0f * (fY - fZ);
    lab[gid] = packed_float3(float3(L, A, B));
}

kernel void chromaLabToRgb(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* lab [[buffer(1)]],
    device const float2* ab [[buffer(2)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(3)]],
    device packed_float3* rgb [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    float li = float3(lab[gid]).x;
    float2 ch = ab[gid];
    float ai = ch.x;
    float bi = ch.y;
    float y, fy;
    if (li <= 8.0f) {
        y = li / 903.3f;
        fy = 7.787f * y + 16.0f / 116.0f;
    } else {
        fy = (li + 16.0f) / 116.0f;
        y = fy * fy * fy;
    }
    float fx = ai / 500.0f + fy;
    float fz = fy - bi / 200.0f;
    float fThresh = 6.0f / 29.0f;
    float x = fx <= fThresh ? ((fx - 16.0f / 116.0f) / 7.787f) : (fx * fx * fx);
    float z = fz <= fThresh ? ((fz - 16.0f / 116.0f) / 7.787f) : (fz * fz * fz);
    x *= 0.950456f;
    z *= 1.088754f;
    float sr = 3.240479f * x - 1.53715f * y - 0.498535f * z;
    float sg = -0.969256f * x + 1.875991f * y + 0.041556f * z;
    float sb = 0.055648f * x - 0.204043f * y + 1.057311f * z;
    float3 outTgt = cdSrgbLinToTarget(sr, sg, sb, c.targetGamut);
    if (c.allowUnbounded == 0u && c.targetGamut == 0u) {
        outTgt = clamp(outTgt, 0.0f, 1.0f);
    }
    rgb[gid] = packed_float3(float3(cdSrgbEncode(outTgt.x), cdSrgbEncode(outTgt.y), cdSrgbEncode(outTgt.z)));
}

inline void tgBitonicSort4096(threadgroup float* arr, uint count, uint tid, uint threads) {
    uint n = 1u;
    while (n < count) n <<= 1u;
    for (uint i = tid + count; i < n; i += threads) {
        arr[i] = INFINITY;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint k = 2u; k <= n; k <<= 1u) {
        for (uint j = k >> 1u; j > 0u; j >>= 1u) {
            for (uint i = tid; i < n; i += threads) {
                uint ixj = i ^ j;
                if (ixj > i) {
                    bool asc = ((i & k) == 0u);
                    float a = arr[i];
                    float b = arr[ixj];
                    if ((asc && a > b) || (!asc && a < b)) {
                        arr[i] = b;
                        arr[ixj] = a;
                    }
                }
            }
            threadgroup_barrier(mem_flags::mem_threadgroup);
        }
    }
}

inline float tgQuantile(threadgroup float* sorted, uint count, float fraction) {
    if (count == 0u) return 0.0f;
    float pos = float(count - 1u) * fraction;
    uint lower = uint(pos);
    float a = sorted[lower];
    if (lower + 1u >= count) return a;
    float b = sorted[lower + 1u];
    return a + (b - a) * (pos - float(lower));
}

inline float tgMad(threadgroup float* arr, uint count, uint tid, uint threads) {
    if (count == 0u) return 0.0f;
    tgBitonicSort4096(arr, count, tid, threads);
    float center = tgQuantile(arr, count, 0.5f);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint i = tid; i < count; i += threads) {
        arr[i] = abs(arr[i] - center);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    tgBitonicSort4096(arr, count, tid, threads);
    float res = tgQuantile(arr, count, 0.5f) / 0.67448975f;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    return res;
}

kernel void chromaEstimatePatch(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* lab [[buffer(1)]],
    device float* patchWorkspace [[buffer(2)]],
    device ChromaTileNoiseGpu* outTiles [[buffer(3)]],
    uint groupId [[threadgroup_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]],
    uint threads [[threads_per_threadgroup]]) {
    threadgroup float sharedVals[4096];
    if (groupId >= c.patchCount) return;
    uint tx = groupId % c.patchCols;
    uint ty = groupId / c.patchCols;
    uint px0 = c.patchCols == 1u ? 0u : uint(float(tx) * float(max(0, int(c.width) - 64)) / float(c.patchCols - 1u));
    uint py0 = c.patchRows == 1u ? 0u : uint(float(ty) * float(max(0, int(c.height) - 64)) / float(c.patchRows - 1u));
    uint pw = min(64u, c.width - px0);
    uint ph = min(64u, c.height - py0);
    if (pw < 16u || ph < 16u) {
        if (tid == 0u) outTiles[groupId] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0u};
        return;
    }

    // Per-patch workspace slice: 4096 * 9 floats per tile
    // [0..2]: patch L,a,b; [3..4]: residual a,b; [5..6]: dft scratch Re,Im; [7..8]: smooth tmp L,a/b
    device float* pBase = patchWorkspace + groupId * (4096u * 9u);
    device float* pL = pBase;
    device float* pA = pBase + 4096u;
    device float* pB = pBase + 8192u;
    device float* rA = pBase + 12288u;
    device float* rB = pBase + 16384u;
    device float* dRe = pBase + 20480u;
    device float* dIm = pBase + 24576u;
    device float* sm0 = pBase + 28672u;
    device float* sm1 = pBase + 32768u;

    uint nPix = pw * ph;
    for (uint i = tid; i < nPix; i += threads) {
        uint lx = i % pw;
        uint ly = i / pw;
        float3 v = float3(lab[(py0 + ly) * c.width + (px0 + lx)]);
        pL[i] = v.x;
        pA[i] = v.y;
        pB[i] = v.z;
    }
    threadgroup_barrier(mem_flags::mem_device);

    const int dxArr[4] = {1, 0, 1, -1};
    const int dyArr[4] = {0, 1, 1, 1};
    float sig[3] = {1e30f, 1e30f, 1e30f};
    uint diffCount = (pw - 2u) * (ph - 2u);
    uint haarCols = pw / 2u;
    uint haarRows = ph / 2u;
    uint haarCount = haarCols * haarRows;
    float invSqrt6 = 1.0f / sqrt(6.0f);

    for (int ch = 0; ch < 3; ++ch) {
        device float* chPtr = (ch == 0) ? pL : ((ch == 1) ? pA : pB);
        for (int d = 0; d < 4; ++d) {
            int ddx = dxArr[d];
            int ddy = dyArr[d];
            for (uint i = tid; i < diffCount; i += threads) {
                int lx = 1 + int(i % (pw - 2u));
                int ly = 1 + int(i / (pw - 2u));
                float vm = chPtr[uint(ly - ddy) * pw + uint(lx - ddx)];
                float vc = chPtr[uint(ly) * pw + uint(lx)];
                float vp = chPtr[uint(ly + ddy) * pw + uint(lx + ddx)];
                sharedVals[i] = (vm - 2.0f * vc + vp) * invSqrt6;
            }
            threadgroup_barrier(mem_flags::mem_threadgroup);
            sig[ch] = min(sig[ch], tgMad(sharedVals, diffCount, tid, threads));
        }
        for (uint i = tid; i < haarCount; i += threads) {
            uint lx = (i % haarCols) * 2u;
            uint ly = (i / haarCols) * 2u;
            float v00 = chPtr[ly * pw + lx];
            float v10 = chPtr[(ly + 1u) * pw + lx];
            float v01 = chPtr[ly * pw + lx + 1u];
            float v11 = chPtr[(ly + 1u) * pw + lx + 1u];
            sharedVals[i] = (v00 - v10 - v01 + v11) * 0.5f;
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
        sig[ch] = min(sig[ch], tgMad(sharedVals, haarCount, tid, threads));
    }

    // 5x5 boxFilter on pA, pB -> residual rA, rB
    for (uint i = tid; i < nPix; i += threads) {
        int lx = int(i % pw);
        int ly = int(i / pw);
        float2 sum = float2(0.0f);
        for (int dy = -2; dy <= 2; ++dy) {
            int sy = cdReflect101(ly + dy, int(ph));
            uint rowBase = uint(sy) * pw;
            for (int dx = -2; dx <= 2; ++dx) {
                int sx = cdReflect101(lx + dx, int(pw));
                uint idx = rowBase + uint(sx);
                sum += float2(pA[idx], pB[idx]);
            }
        }
        float2 avg = sum * (1.0f / 25.0f);
        rA[i] = pA[i] - avg.x;
        rB[i] = pB[i] - avg.y;
    }
    threadgroup_barrier(mem_flags::mem_device);

    // 2D Hann-windowed DFT periodic check on rA & rB
    uint halfCols = pw / 2u + 1u;
    uint specSize = ph * halfCols;
    for (uint i = tid; i < specSize; i += threads) {
        sharedVals[i] = 0.0f;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    for (int ch = 0; ch < 2; ++ch) {
        device float* srcR = (ch == 0) ? rA : rB;
        // Row 1D DFT: for each row y and freq kx in [0..halfCols)
        uint rowTasks = ph * halfCols;
        for (uint i = tid; i < rowTasks; i += threads) {
            uint ly = i / halfCols;
            uint kx = i % halfCols;
            float wy = 0.5f - 0.5f * cos(2.0f * 3.14159265f * float(ly) / float(ph - 1u));
            float2 acc = float2(0.0f);
            for (uint lx = 0u; lx < pw; ++lx) {
                float wx = 0.5f - 0.5f * cos(2.0f * 3.14159265f * float(lx) / float(pw - 1u));
                float val = (wy * wx) * srcR[ly * pw + lx];
                float ang = -2.0f * 3.14159265f * float(kx * lx) / float(pw);
                acc += float2(val * cos(ang), val * sin(ang));
            }
            dRe[i] = acc.x;
            dIm[i] = acc.y;
        }
        threadgroup_barrier(mem_flags::mem_device);
        // Column 1D DFT: accumulate magnitude squared into sharedVals[ky * halfCols + kx]
        for (uint i = tid; i < specSize; i += threads) {
            uint ky = i / halfCols;
            uint kx = i % halfCols;
            float2 acc = float2(0.0f);
            for (uint ly = 0u; ly < ph; ++ly) {
                float2 v = float2(dRe[ly * halfCols + kx], dIm[ly * halfCols + kx]);
                float ang = -2.0f * 3.14159265f * float(ky * ly) / float(ph);
                float cs = cos(ang);
                float sn = sin(ang);
                acc += float2(v.x * cs - v.y * sn, v.x * sn + v.y * cs);
            }
            sharedVals[i] += dot(acc, acc);
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }

    float totalPow = 0.0f;
    for (uint j = 0u; j < specSize; ++j) {
        totalPow += sharedVals[j];
    }
    tgBitonicSort4096(sharedVals, specSize, tid, threads);
    uint peakCount = max(1u, specSize / 100u);
    float peakPow = 0.0f;
    for (uint j = specSize - peakCount; j < specSize; ++j) {
        peakPow += sharedVals[j];
    }
    if (peakPow / max(totalPow, 1e-12f) > 0.35f) {
        if (tid == 0u) outTiles[groupId] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0u};
        return;
    }

    // Separable GaussianBlur(sigma=3, r=12) flatness check for L, a, b
    const float gw[13] = {
        0.13298076f, 0.12579441f, 0.10648267f, 0.08065691f, 0.05467002f, 0.03315905f, 0.01799699f,
        0.00874063f, 0.00379866f, 0.00147728f, 0.00051409f, 0.00016009f, 0.00004461f
    };
    uint gradCount = (pw - 1u) * (ph - 1u);
    bool flat = true;
    for (int ch = 0; ch < 3 && flat; ++ch) {
        device float* chPtr = (ch == 0) ? pL : ((ch == 1) ? pA : pB);
        for (uint i = tid; i < nPix; i += threads) {
            int lx = int(i % pw);
            int ly = int(i / pw);
            uint rowBase = uint(ly) * pw;
            float sum = gw[0] * chPtr[rowBase + uint(lx)];
            for (int k = 1; k <= 12; ++k) {
                sum += gw[k] * (chPtr[rowBase + uint(cdReflect101(lx - k, int(pw)))] +
                                chPtr[rowBase + uint(cdReflect101(lx + k, int(pw)))]);
            }
            sm0[i] = sum;
        }
        threadgroup_barrier(mem_flags::mem_device);
        for (uint i = tid; i < nPix; i += threads) {
            int lx = int(i % pw);
            int ly = int(i / pw);
            float sum = gw[0] * sm0[uint(ly) * pw + uint(lx)];
            for (int k = 1; k <= 12; ++k) {
                sum += gw[k] * (sm0[uint(cdReflect101(ly - k, int(ph))) * pw + uint(lx)] +
                                sm0[uint(cdReflect101(ly + k, int(ph))) * pw + uint(lx)]);
            }
            sm1[i] = sum;
        }
        threadgroup_barrier(mem_flags::mem_device);
        for (uint i = tid; i < gradCount; i += threads) {
            uint lx = 1u + (i % (pw - 1u));
            uint ly = 1u + (i / (pw - 1u));
            float val = sm1[ly * pw + lx];
            float gx = abs(val - sm1[ly * pw + (lx - 1u)]);
            float gy = abs(val - sm1[(ly - 1u) * pw + lx]);
            sharedVals[i] = max(gx, gy);
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
        tgBitonicSort4096(sharedVals, gradCount, tid, threads);
        float q90 = tgQuantile(sharedVals, gradCount, 0.9f);
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (q90 >= max(0.3f, sig[ch] * 0.5f)) {
            flat = false;
        }
    }
    if (!flat) {
        if (tid == 0u) outTiles[groupId] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0u};
        return;
    }

    for (uint i = tid; i < nPix; i += threads) sharedVals[i] = rA[i];
    threadgroup_barrier(mem_flags::mem_threadgroup);
    float mA = tgMad(sharedVals, nPix, tid, threads);
    for (uint i = tid; i < nPix; i += threads) sharedVals[i] = rB[i];
    threadgroup_barrier(mem_flags::mem_threadgroup);
    float mB = tgMad(sharedVals, nPix, tid, threads);
    float powerSigma = sqrt((mA * mA + mB * mB) / (2.0f * 0.96f));
    if (tid == 0u) {
        float lSum = 0.0f;
        for (uint i = 0u; i < nPix; ++i) lSum += pL[i];
        outTiles[groupId] = {sig[0], sig[1], sig[2], lSum / float(nPix), powerSigma, 1u};
    }
}

inline void sortSmall(thread float* arr, int count) {
    for (int i = 1; i < count; ++i) {
        float key = arr[i];
        int j = i - 1;
        while (j >= 0 && arr[j] > key) {
            arr[j + 1] = arr[j];
            --j;
        }
        arr[j + 1] = key;
    }
}

inline float quantileSmall(thread float* sorted, int count, float frac) {
    if (count <= 0) return 0.0f;
    float pos = float(count - 1) * frac;
    int lo = int(pos);
    float a = sorted[lo];
    if (lo + 1 >= count) return a;
    return a + (sorted[lo + 1] - a) * (pos - float(lo));
}

kernel void chromaBuildProfile(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const ChromaTileNoiseGpu* tiles [[buffer(1)]],
    device ChromaNoiseProfileGpu* outProfile [[buffer(2)]],
    uint tid [[thread_position_in_threadgroup]]) {
    if (tid != 0u) return;
    outProfile->tiles = 0u;
    outProfile->confidence = 0.0f;
    outProfile->sigma = 0.0f;
    outProfile->levelCount = 0u;
    uint total = 0u;
    for (uint py = 0u; py < c.patchRows; ++py) {
        uint py0 = c.patchRows == 1u ? 0u : uint(float(py) * float(max(0, int(c.height) - 64)) / float(c.patchRows - 1u));
        uint ph = min(64u, c.height - py0);
        for (uint px = 0u; px < c.patchCols; ++px) {
            uint px0 = c.patchCols == 1u ? 0u : uint(float(px) * float(max(0, int(c.width) - 64)) / float(c.patchCols - 1u));
            uint pw = min(64u, c.width - px0);
            if (pw >= 16u && ph >= 16u) ++total;
        }
    }
    ChromaTileNoiseGpu validTiles[144];
    int n = 0;
    for (uint i = 0u; i < c.patchCount && i < 144u; ++i) {
        if (tiles[i].valid != 0u) validTiles[n++] = tiles[i];
    }
    outProfile->tiles = uint(n);
    if (n < 8 || float(n) < float(total) * 0.05f) return;

    float powers[144];
    float aVals[144];
    float bVals[144];
    for (int i = 0; i < n; ++i) {
        powers[i] = validTiles[i].powerSigma;
        aVals[i] = validTiles[i].sigma1;
        bVals[i] = validTiles[i].sigma2;
    }
    sortSmall(powers, n);
    sortSmall(aVals, n);
    sortSmall(bVals, n);
    outProfile->sigma = quantileSmall(powers, n, 0.5f);
    float medianA = quantileSmall(aVals, n, 0.5f);
    float medianB = quantileSmall(bVals, n, 0.5f);
    if (sqrt((medianA * medianA + medianB * medianB) * 0.5f) <= 0.15f) return;

    // Group by int(lightness / 20), buckets 0..7
    float spreadA[144];
    float spreadB[144];
    int sCount = 0;
    int lvlCount = 0;
    for (int grp = -1; grp <= 6; ++grp) {
        float gLights[144];
        float gPowers[144];
        float gSigA[144];
        float gSigB[144];
        int gn = 0;
        for (int i = 0; i < n; ++i) {
            int bucket = int(validTiles[i].lightness / 20.0f);
            if (bucket == grp) {
                gLights[gn] = validTiles[i].lightness;
                gPowers[gn] = validTiles[i].powerSigma;
                gSigA[gn] = validTiles[i].sigma1;
                gSigB[gn] = validTiles[i].sigma2;
                ++gn;
            }
        }
        if (gn < 3) continue;
        sortSmall(gLights, gn);
        sortSmall(gPowers, gn);
        if (lvlCount < 8) {
            outProfile->levelLights[lvlCount] = quantileSmall(gLights, gn, 0.5f);
            outProfile->levelSigmas[lvlCount] = quantileSmall(gPowers, gn, 0.5f);
            ++lvlCount;
        }
        sortSmall(gSigA, gn);
        float cA = quantileSmall(gSigA, gn, 0.5f);
        for (int j = 0; j < gn; ++j) gSigA[j] = abs(gSigA[j] - cA);
        sortSmall(gSigA, gn);
        spreadA[sCount] = quantileSmall(gSigA, gn, 0.5f) / max(cA, 0.15f);

        sortSmall(gSigB, gn);
        float cB = quantileSmall(gSigB, gn, 0.5f);
        for (int j = 0; j < gn; ++j) gSigB[j] = abs(gSigB[j] - cB);
        sortSmall(gSigB, gn);
        spreadB[sCount] = quantileSmall(gSigB, gn, 0.5f) / max(cB, 0.15f);
        ++sCount;
    }
    outProfile->levelCount = uint(lvlCount);
    if (sCount == 0) {
        for (int i = 0; i < n; ++i) {
            aVals[i] = abs(validTiles[i].sigma1 - medianA);
            bVals[i] = abs(validTiles[i].sigma2 - medianB);
        }
        sortSmall(aVals, n);
        sortSmall(bVals, n);
        spreadA[0] = quantileSmall(aVals, n, 0.5f) / max(medianA, 0.15f);
        spreadB[0] = quantileSmall(bVals, n, 0.5f) / max(medianB, 0.15f);
        sCount = 1;
    }
    sortSmall(spreadA, sCount);
    sortSmall(spreadB, sCount);
    float conf = clamp(1.0f - max(quantileSmall(spreadA, sCount, 0.5f),
                                  quantileSmall(spreadB, sCount, 0.5f)), 0.0f, 1.0f);
    outProfile->confidence = conf < 0.25f ? 0.0f : conf;
}

kernel void chromaExtractAndBlurGuideH(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* lab [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device packed_float3* tmpGuide [[buffer(3)]],
    device float2* abOut [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    int x = int(gid % c.width);
    int y = int(gid / c.width);
    abOut[gid] = float3(lab[gid]).yz;
    uint rowBase = uint(y) * c.width;
    float3 sum = c.weights[0] * float3(lab[rowBase + uint(x)]);
    for (int k = 1; k <= int(c.radius); ++k) {
        float3 left = float3(lab[rowBase + uint(cdReflect101(x - k, int(c.width)))]);
        float3 right = float3(lab[rowBase + uint(cdReflect101(x + k, int(c.width)))]);
        sum += c.weights[k] * (left + right);
    }
    tmpGuide[gid] = packed_float3(sum);
}

kernel void chromaBlurGuideH(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* lab [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device packed_float3* tmpGuide [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    int x = int(gid % c.width);
    int y = int(gid / c.width);
    uint rowBase = uint(y) * c.width;
    float3 sum = c.weights[0] * float3(lab[rowBase + uint(x)]);
    for (int k = 1; k <= int(c.radius); ++k) {
        float3 left = float3(lab[rowBase + uint(cdReflect101(x - k, int(c.width)))]);
        float3 right = float3(lab[rowBase + uint(cdReflect101(x + k, int(c.width)))]);
        sum += c.weights[k] * (left + right);
    }
    tmpGuide[gid] = packed_float3(sum);
}

kernel void chromaBlurGuideV(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* tmpGuide [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device packed_float3* guideOut [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    int x = int(gid % c.width);
    int y = int(gid / c.width);
    float3 sum = c.weights[0] * float3(tmpGuide[uint(y) * c.width + uint(x)]);
    for (int k = 1; k <= int(c.radius); ++k) {
        float3 top = float3(tmpGuide[uint(cdReflect101(y - k, int(c.height))) * c.width + uint(x)]);
        float3 bot = float3(tmpGuide[uint(cdReflect101(y + k, int(c.height))) * c.width + uint(x)]);
        sum += c.weights[k] * (top + bot);
    }
    guideOut[gid] = packed_float3(sum);
}

// Strip-tiled GPU guided filter for 3-channel guide (packed_float3) + 2-channel input (float2)
kernel void chromaGuideProducts(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* guide [[buffer(1)]],
    device const float2* input [[buffer(2)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(3)]],
    device float* prodOut [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.bufWidth * c.bufHeight;
    if (gid >= count) return;
    uint x = gid % c.bufWidth;
    uint y = c.srcOffsetY + gid / c.bufWidth;
    uint srcIdx = y * c.bufWidth + x;
    float3 g = float3(guide[srcIdx]);
    float2 q = input[srcIdx];
    device float* dst = prodOut + gid * 17u;
    dst[0] = g.x * g.x; dst[1] = g.x * g.y; dst[2] = g.x * g.z;
    dst[3] = g.y * g.y; dst[4] = g.y * g.z; dst[5] = g.z * g.z;
    dst[6] = g.x; dst[7] = g.y; dst[8] = g.z;
    dst[9] = q.x; dst[10] = q.y;
    dst[11] = g.x * q.x; dst[12] = g.y * q.x; dst[13] = g.z * q.x;
    dst[14] = g.x * q.y; dst[15] = g.y * q.y; dst[16] = g.z * q.y;
}

kernel void chromaGuideMeanRows(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const float* src [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device float* dst [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.bufWidth * c.bufHeight * c.channels;
    if (gid >= count) return;
    uint ch = gid % c.channels;
    uint pix = gid / c.channels;
    int x = int(pix % c.bufWidth);
    int y = int(pix / c.bufWidth);
    int r = int(c.radius);
    uint rowBase = uint(y) * c.bufWidth * c.channels + ch;
    float sum = 0.0f;
    for (int dx = -r; dx <= r; ++dx) {
        int sx = cdReflect100(x + dx, int(c.bufWidth));
        sum += src[rowBase + uint(sx) * c.channels];
    }
    dst[gid] = sum / float(2 * r + 1);
}

kernel void chromaGuideMeanCols(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const float* src [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device float* dst [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.bufWidth * c.bufHeight * c.channels;
    if (gid >= count) return;
    uint ch = gid % c.channels;
    uint pix = gid / c.channels;
    int x = int(pix % c.bufWidth);
    int y = int(pix / c.bufWidth);
    int r = int(c.radius);
    float sum = 0.0f;
    for (int dy = -r; dy <= r; ++dy) {
        int sy = cdReflect100(y + dy, int(c.bufHeight));
        sum += src[(uint(sy) * c.bufWidth + uint(x)) * c.channels + ch];
    }
    dst[gid] = sum / float(2 * r + 1);
}

kernel void chromaGuideCoefficients(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const float* means [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device float* coeffOut [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.bufWidth * c.bufHeight;
    if (gid >= count) return;
    device const float* m = means + gid * 17u;
    float mx = m[6], my = m[7], mz = m[8];
    float mp0 = m[9], mp1 = m[10];
    float scaleEps = c.coarse != 0u ? max(0.05f, 4.0f * profile.sigma * profile.sigma)
                                    : max(0.05f, 16.0f * profile.sigma * profile.sigma);
    float s00 = m[0] - mx * mx + scaleEps;
    float s01 = m[1] - mx * my;
    float s02 = m[2] - mx * mz;
    float s11 = m[3] - my * my + scaleEps;
    float s12 = m[4] - my * mz;
    float s22 = m[5] - mz * mz + scaleEps;

    float c00 = s11 * s22 - s12 * s12;
    float c01 = s02 * s12 - s01 * s22;
    float c02 = s01 * s12 - s02 * s11;
    float c11 = s00 * s22 - s02 * s02;
    float c12 = s01 * s02 - s00 * s12;
    float c22 = s00 * s11 - s01 * s01;
    float det = s00 * c00 + s01 * c01 + s02 * c02;
    float invDet = abs(det) > 1e-12f ? (1.0f / det) : 0.0f;

    float cv0 = m[11] - mx * mp0, cv1 = m[12] - my * mp0, cv2 = m[13] - mz * mp0;
    float a00 = (c00 * cv0 + c01 * cv1 + c02 * cv2) * invDet;
    float a01 = (c01 * cv0 + c11 * cv1 + c12 * cv2) * invDet;
    float a02 = (c02 * cv0 + c12 * cv1 + c22 * cv2) * invDet;
    float b0 = mp0 - (a00 * mx + a01 * my + a02 * mz);

    float cw0 = m[14] - mx * mp1, cw1 = m[15] - my * mp1, cw2 = m[16] - mz * mp1;
    float a10 = (c00 * cw0 + c01 * cw1 + c02 * cw2) * invDet;
    float a11 = (c01 * cw0 + c11 * cw1 + c12 * cw2) * invDet;
    float a12 = (c02 * cw0 + c12 * cw1 + c22 * cw2) * invDet;
    float b1 = mp1 - (a10 * mx + a11 * my + a12 * mz);

    device float* dst = coeffOut + gid * 8u;
    dst[0] = a00; dst[1] = a01; dst[2] = a02; dst[3] = b0;
    dst[4] = a10; dst[5] = a11; dst[6] = a12; dst[7] = b1;
}

kernel void chromaGuideReconstructDelta(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* guide [[buffer(1)]],
    device const float2* abInput [[buffer(2)]],
    device const float* meanCoeffs [[buffer(3)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(4)]],
    device float2* deltaOut [[buffer(5)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint outCount = c.bufWidth * c.tileRows;
    if (gid >= outCount) return;
    uint x = gid % c.bufWidth;
    uint dstY = c.tileOffsetY + gid / c.bufWidth;
    uint localY = dstY - c.srcOffsetY;
    uint fullIdx = dstY * c.bufWidth + x;
    device const float* ab = meanCoeffs + (localY * c.bufWidth + x) * 8u;
    float3 g = float3(guide[fullIdx]);
    float2 filtered = float2(
        ab[0] * g.x + ab[1] * g.y + ab[2] * g.z + ab[3],
        ab[4] * g.x + ab[5] * g.y + ab[6] * g.z + ab[7]
    );
    deltaOut[fullIdx] = filtered - abInput[fullIdx];
}

kernel void chromaGaussBlur2H(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const float2* src [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device float2* dst [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    int x = int(gid % c.width);
    int y = int(gid / c.width);
    uint rowBase = uint(y) * c.width;
    float2 sum = c.weights[0] * src[rowBase + uint(x)];
    for (int k = 1; k <= int(c.radius); ++k) {
        sum += c.weights[k] * (src[rowBase + uint(cdReflect101(x - k, int(c.width)))] +
                               src[rowBase + uint(cdReflect101(x + k, int(c.width)))]);
    }
    dst[gid] = sum;
}

kernel void chromaGaussBlur2VSub(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const float2* tmp [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device float2* delta [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    int x = int(gid % c.width);
    int y = int(gid / c.width);
    float2 sum = c.weights[0] * tmp[uint(y) * c.width + uint(x)];
    for (int k = 1; k <= int(c.radius); ++k) {
        sum += c.weights[k] * (tmp[uint(cdReflect101(y - k, int(c.height))) * c.width + uint(x)] +
                               tmp[uint(cdReflect101(y + k, int(c.height))) * c.width + uint(x)]);
    }
    delta[gid] -= sum;
}

kernel void chromaHighPassPowerAndSmoothLH(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* lab [[buffer(1)]],
    device const float2* ab [[buffer(2)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(3)]],
    device float* powerOut [[buffer(4)]],
    device float* smoothLOut [[buffer(5)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    int x = int(gid % c.width);
    int y = int(gid / c.width);
    // 5x5 boxFilter on ab -> high = ab - boxMean5(ab), store 0.5*dot(high,high)
    float2 sumAb = float2(0.0f);
    for (int dy = -2; dy <= 2; ++dy) {
        uint rowBase = uint(cdReflect101(y + dy, int(c.height))) * c.width;
        for (int dx = -2; dx <= 2; ++dx) {
            sumAb += ab[rowBase + uint(cdReflect101(x + dx, int(c.width)))];
        }
    }
    float2 high = ab[gid] - sumAb * (1.0f / 25.0f);
    powerOut[gid] = 0.5f * dot(high, high);

    uint rowBase = uint(y) * c.width;
    float lSum = c.weights[0] * float3(lab[rowBase + uint(x)]).x;
    for (int k = 1; k <= int(c.radius); ++k) {
        float lL = float3(lab[rowBase + uint(cdReflect101(x - k, int(c.width)))]).x;
        float lR = float3(lab[rowBase + uint(cdReflect101(x + k, int(c.width)))]).x;
        lSum += c.weights[k] * (lL + lR);
    }
    smoothLOut[gid] = lSum;
}

inline float cdLocalSigma(constant ChromaNoiseProfileGpu& prof, float lightness) {
    if (prof.levelCount == 0u) return prof.sigma;
    if (lightness <= prof.levelLights[0]) return prof.levelSigmas[0];
    for (uint i = 1u; i < prof.levelCount; ++i) {
        if (lightness < prof.levelLights[i]) {
            float mixV = (lightness - prof.levelLights[i - 1u]) /
                (prof.levelLights[i] - prof.levelLights[i - 1u]);
            return prof.levelSigmas[i - 1u] +
                (prof.levelSigmas[i] - prof.levelSigmas[i - 1u]) * mixV;
        }
    }
    return prof.levelSigmas[prof.levelCount - 1u];
}

kernel void chromaApplyFineUpdate(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const float* powerRaw [[buffer(1)]],
    device const float* smoothLH [[buffer(2)]],
    device const float2* delta [[buffer(3)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(4)]],
    device float2* ab [[buffer(5)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    int x = int(gid % c.width);
    int y = int(gid / c.width);

    float pSum = 0.0f;
    for (int dy = -2; dy <= 2; ++dy) {
        uint rowBase = uint(cdReflect101(y + dy, int(c.height))) * c.width;
        for (int dx = -2; dx <= 2; ++dx) {
            pSum += powerRaw[rowBase + uint(cdReflect101(x + dx, int(c.width)))];
        }
    }
    float pwr = pSum * (1.0f / 25.0f);

    float smoothL = c.weights[0] * smoothLH[uint(y) * c.width + uint(x)];
    for (int k = 1; k <= int(c.radius); ++k) {
        smoothL += c.weights[k] * (
            smoothLH[uint(cdReflect101(y - k, int(c.height))) * c.width + uint(x)] +
            smoothLH[uint(cdReflect101(y + k, int(c.height))) * c.width + uint(x)]
        );
    }

    float sigma = cdLocalSigma(profile, smoothL);
    float variance = max(0.0001f, sigma * sigma * 0.96f);
    float protect = clamp((pwr - 1.5f * variance) / (2.0f * variance), 0.0f, 1.0f);
    ab[gid] += delta[gid] * (profile.confidence * (1.0f - protect));
}

kernel void chromaCoarseDownsampleArea(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const packed_float3* fullLab [[buffer(1)]],
    device const float2* fullCand [[buffer(2)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(3)]],
    device packed_float3* dsGuide [[buffer(4)]],
    device float2* dsSource [[buffer(5)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.bufWidth * c.bufHeight;
    if (gid >= count) return;
    uint x = gid % c.bufWidth;
    uint y = gid / c.bufWidth;
    float scaleX = float(c.width) / float(c.bufWidth);
    float scaleY = float(c.height) / float(c.bufHeight);
    float left = float(x) * scaleX;
    float right = float(x + 1u) * scaleX;
    float top = float(y) * scaleY;
    float bottom = float(y + 1u) * scaleY;
    int sy0 = int(floor(top));
    int sy1 = min(int(c.height), int(ceil(bottom)));
    int sx0 = int(floor(left));
    int sx1 = min(int(c.width), int(ceil(right)));
    float3 accLab = float3(0.0f);
    float2 accAb = float2(0.0f);
    for (int sy = sy0; sy < sy1; ++sy) {
        float wy = (min(bottom, float(sy + 1)) - max(top, float(sy))) / scaleY;
        float3 rowLab = float3(0.0f);
        float2 rowAb = float2(0.0f);
        for (int sx = sx0; sx < sx1; ++sx) {
            float wx = (min(right, float(sx + 1)) - max(left, float(sx))) / scaleX;
            uint fullIdx = uint(sy) * c.width + uint(sx);
            rowLab += float3(fullLab[fullIdx]) * wx;
            rowAb += fullCand[fullIdx] * wx;
        }
        accLab += rowLab * wy;
        accAb += rowAb * wy;
    }
    dsGuide[gid] = packed_float3(accLab);
    dsSource[gid] = accAb;
}

kernel void chromaCoarseUpsampleAdd(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const float2* dsCorrection [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device float2* candidate [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    uint x = gid % c.width;
    uint y = gid / c.width;
    float posX = (float(x) + 0.5f) * float(c.bufWidth) / float(c.width) - 0.5f;
    float posY = (float(y) + 0.5f) * float(c.bufHeight) / float(c.height) - 0.5f;
    int x0 = int(floor(posX));
    float tx = posX - float(x0);
    if (x0 < 0) { x0 = 0; tx = 0.0f; }
    if (x0 >= int(c.bufWidth) - 1) { x0 = int(c.bufWidth) - 1; tx = 0.0f; }
    int x1 = min(int(c.bufWidth) - 1, x0 + 1);
    int y0 = int(floor(posY));
    float ty = posY - float(y0);
    if (y0 < 0) { y0 = 0; ty = 0.0f; }
    if (y0 >= int(c.bufHeight) - 1) { y0 = int(c.bufHeight) - 1; ty = 0.0f; }
    int y1 = min(int(c.bufHeight) - 1, y0 + 1);
    float2 top = dsCorrection[uint(y0) * c.bufWidth + uint(x0)] * (1.0f - tx) +
                 dsCorrection[uint(y0) * c.bufWidth + uint(x1)] * tx;
    float2 bot = dsCorrection[uint(y1) * c.bufWidth + uint(x0)] * (1.0f - tx) +
                 dsCorrection[uint(y1) * c.bufWidth + uint(x1)] * tx;
    candidate[gid] += top * (1.0f - ty) + bot * ty;
}

kernel void chromaCoarseFinalize(
    constant ChromaGpuParams& c [[buffer(0)]],
    device const float2* candidate [[buffer(1)]],
    constant ChromaNoiseProfileGpu& profile [[buffer(2)]],
    device float2* ab [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (profile.confidence <= 0.0f) return;
    uint count = c.width * c.height;
    if (gid >= count) return;
    float2 base = ab[gid];
    float2 corr = candidate[gid] - base;
    float norm = sqrt(dot(corr, corr));
    float limit = 0.5f * profile.sigma * 0.35f * profile.confidence;
    ab[gid] = base + corr * min(1.0f, limit / max(norm, 1e-8f));
}
)metal" + spotHealShaderBody(SpotHealShaderDialect::Metal) + R"metal(
kernel void spotHealCopy(
    constant SpatialParams& sp [[buffer(0)]],
    device const packed_float3* shSrc [[buffer(1)]],
    device packed_float3* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    uint passKind = sp.flags[0];
    if (passKind == 0u) {
        uint count = sp.width * sp.height;
        if (gid >= count) return;
        dst[gid] = shSrc[gid];
    } else {
        uint x0 = sp.bandDims.x;
        uint y0 = sp.bandDims.y;
        uint x1 = sp.bandDims.z;
        uint y1 = sp.bandDims.w;
        uint bw = (x1 > x0) ? (x1 - x0) : 0u;
        uint bh = (y1 > y0) ? (y1 - y0) : 0u;
        if (gid >= bw * bh) return;
        uint px = x0 + (gid % bw);
        uint py = y0 + (gid / bw);
        uint idx = py * sp.width + px;
        dst[idx] = shSrc[idx];
    }
}

kernel void spotHealApply(
    constant SpatialParams& sp [[buffer(0)]],
    device const packed_float3* shSrc [[buffer(1)]],
    device packed_float3* dst [[buffer(2)]],
    device const uint* shDesc [[buffer(3)]],
    device const float* shAux [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    uint passKind = sp.flags[0];
    uint hasAux = sp.flags[1];
    uint activeItemIdx = sp.stage;
    uint x0 = sp.bandDims.x;
    uint y0 = sp.bandDims.y;
    uint x1 = sp.bandDims.z;
    uint y1 = sp.bandDims.w;
    uint px = 0u;
    uint py = 0u;
    uint idx = 0u;
    bool runHeal = true;
    if (passKind == 3u) {
        uint count = sp.width * sp.height;
        if (gid >= count) return;
        px = gid % sp.width;
        py = gid / sp.width;
        idx = gid;
        runHeal = (px >= x0 && px < x1 && py >= y0 && py < y1);
    } else {
        uint bw = (x1 > x0) ? (x1 - x0) : 0u;
        uint bh = (y1 > y0) ? (y1 - y0) : 0u;
        if (gid >= bw * bh) return;
        px = x0 + (gid % bw);
        py = y0 + (gid / bw);
        idx = py * sp.width + px;
    }
    float3 res = runHeal
        ? shComputePixel(px, py, activeItemIdx, shDesc, shAux, hasAux, shSrc)
        : float3(shSrc[idx]);
    dst[idx] = packed_float3(res);
}

struct LocalMaskDispatchParams {
    uint width;
    uint height;
    uint rowOffset;
    uint rows;
    uint srcRowOffset;
    uint auxRowOffset;
    uint layerIndex;
    uint passMode;
    uint blurKind;
    uint blurRadius;
    float blurSigma;
    uint auxRows;
    uint srcRows;
    uint dstWidth;
    uint dstHeight;
    uint totalPoints;
};

inline float3 lmLoadPixel(device const packed_float3* buf, int x, int y, uint w, uint h) {
    uint cx = uint(clamp(x, 0, int(max(w, 1u)) - 1));
    uint cy = uint(clamp(y, 0, int(max(h, 1u)) - 1));
    return float3(buf[cy * w + cx]);
}

#define LM_FN inline
#define LM_V2 float2
#define LM_V3 float3
#define LM_V4 float4
#define LM_V2C(x, y) float2((x), (y))
#define LM_V3C(x, y, z) float3((x), (y), (z))
#define LM_V4C(x, y, z, w) float4((x), (y), (z), (w))
#define LM_LERP(a, b, t) mix((a), (b), (t))
#define LM_DESC_U(idx) lmDesc[(idx)]
#define LM_DESC_F(idx) as_type<float>(lmDesc[(idx)])
#define LM_CTX_DECL , device const uint* lmDesc, device const packed_float3* lmSrc, device const packed_float3* lmAux, device const float* lmPrefix, device const float* lmBasicField, device float* lmWeights, constant LocalMaskDispatchParams& lmP
#define LM_CTX_ARG , lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP
#define LM_SRC_LOAD(ix, iy) lmLoadPixel(lmSrc, (ix), (iy), lmP.width, lmP.height)
#define LM_AUX_LOAD(ix, iy) lmLoadPixel(lmAux, (ix), (iy), lmP.width, lmP.height)
#define LM_PREFIX_LOAD(idx) lmPrefix[(idx)]
#define LM_BASIC_FIELD_SI(idx) float2(lmBasicField[(idx) * 2u], lmBasicField[(idx) * 2u + 1u])
#define LM_SAVED_WEIGHT_LOAD(idx) lmWeights[(idx)]
)metal" + photoLocalMasksShaderBody(ShaderDialect::Metal) + R"metal(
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
kernel void localMasksExecute(
    constant LocalMaskDispatchParams& lmP [[buffer(0)]],
    device const packed_float3* lmSrc [[buffer(1)]],
    device packed_float3* lmDst [[buffer(2)]],
    device const packed_float3* lmAux [[buffer(3)]],
    device const uint* lmDesc [[buffer(4)]],
    device const float* lmPrefix [[buffer(5)]],
    device const float* lmBasicField [[buffer(6)]],
    device float* lmWeights [[buffer(7)]],
    uint tid [[thread_position_in_grid]]) {
    uint count = lmP.width * lmP.height;
    uint gid = lmP.rowOffset + tid;
    if (gid >= count || (lmP.srcRows > 0u && gid >= lmP.srcRows)) return;
    int x = int(gid % lmP.width), y = int(gid / lmP.width);
    float3 out = float3(0.0f);
    if (lmP.passMode == 2u) out = lmBlurHPixel(x, y, lmP.blurKind, int(lmP.blurRadius), lmP.blurSigma, lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP);
    else if (lmP.passMode == 3u) out = lmBlurVApplyPixel(x, y, lmP.layerIndex, lmP.blurKind, int(lmP.blurRadius), lmP.blurSigma, lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP);
    else if (lmP.passMode == 4u) out = lmDenoise5x5Pixel(x, y, lmP.layerIndex, lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP);
    else out = lmCombinedLayerPixel(x, y, lmP.width, lmP.height, lmP.layerIndex, lmP.passMode, lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP);
    if (lmP.passMode == 9u) { lmWeights[lmP.blurRadius + gid] = out.x; return; }
    lmDst[gid] = packed_float3(out);
}
kernel void localMasksSampleAnchors(
    constant LocalMaskDispatchParams& lmP [[buffer(0)]],
    device const packed_float3* lmSrc [[buffer(1)]],
    device uint* lmDescRW [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= lmP.totalPoints) return;
    uint pBase = lmDescRW[12u] + gid * 8u;
    device const float* noPrefix = nullptr;
    device float* noWeights = nullptr;
    float4 anc = lmSampleAnchorColor(as_type<float>(lmDescRW[pBase + 0u]), as_type<float>(lmDescRW[pBase + 1u]), lmP.width, lmP.height, lmDescRW, lmSrc, lmSrc, noPrefix, noPrefix, noWeights, lmP);
    lmDescRW[pBase + 2u] = as_type<uint>(anc.x); lmDescRW[pBase + 3u] = as_type<uint>(anc.y);
    lmDescRW[pBase + 4u] = as_type<uint>(anc.z); lmDescRW[pBase + 5u] = as_type<uint>(anc.w);
}
)metal" + metalBrushPrefixKernelSource();
    return source;
}

} // namespace sony2fuji
