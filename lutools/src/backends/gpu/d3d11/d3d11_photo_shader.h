#pragma once
#include "backends/gpu/common/dcp_look_shader.h"
#include "backends/gpu/common/photo_log_shader.h"
#include "backends/gpu/common/photo_spatial_shader.h"
#include "backends/gpu/common/photo_tone_shader.h"
#include "backends/gpu/common/photo_color_grading_shader.h"
#include "backends/gpu/common/photo_tone_curve_shader.h"
#include "backends/gpu/common/photo_color_science_shader.h"
#include "backends/gpu/common/photo_gamut_shader.h"
#include "backends/gpu/common/photo_spot_heal_shader.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#include "backends/gpu/common/local_masks/gpu_brush_prefix_shader.h"
#include "backends/gpu/common/local_masks/photo_resize_v5_shader.h"
#include <cstdint>
namespace sony2fuji {
inline const std::string kD3DPhotoShader = toneControlsShader("float3", ShaderDialect::Hlsl) + colorGradingShader("float3") + toneCurveShader("float3") + photoLogShader(ShaderDialect::Hlsl) + colorScienceShader(ShaderDialect::Hlsl) + photoGamutShader(ShaderDialect::Hlsl) + R"hlsl(
cbuffer Params : register(b0) {
    uint4 dimensions; // source width/height, destination width/height
    uint4 control; // stage, HSL active, use LUT/DCP (0=none, 1=LUT, 2=DCP), LUT size
    float4 toSrgb[3];
    float4 toFilm[3];
    float4 exposureStrength;
    float4 tone; // contrast, saturation, highlights, shadows
    float4 detail; // legacy curve, noise, sharpening, custom interval count
    float4 domainLow;
    float4 domainHigh;
    uint4 logTransfer; // input is F-Log, output is Log, output is F-Log, input is sRGB
    float4 hslHue[2], hslSaturation[2], hslLightness[2];
    float4 toneControls;
    float4 colorGrading[3];
    float4 curveRanges[128], curveTangents[128];
    uint4 curveCounts; // master, R, G, B
    uint4 curveFlags;  // applyToLuminosity, parametricActive, displayInput, sceneGamutCompress
    float4 parametricAmps;
    float4 parametricSplits;
    float4 colorGradingGlobal;
    float4 colorGradingMix; // blending, balance, roiScaleX, roiScaleY
    uint4 band; // source row, destination row, output rows, evalPhase
    uint4 basicV3; // basicV3, basicToneActive, fieldWidth, fieldHeight
    float4 basicTone; // highlights, shadows, roiOffsetX, roiOffsetY
    float4 contrastV5; // basicV5, exponent, pivotScale, unused
    float4 basicToneV5A; float4 basicToneV5B; float4 vibranceV5A; float4 vibranceV5B;
};
cbuffer DcpParamsBuffer : register(b1) {
    float4 dcpInput[3];
    float4 dcpOutput[3];
    float4 dcpExposure;
    uint4 dcpCalib;
    uint4 dcpLook;
    uint4 dcpOffsets;
};
StructuredBuffer<float3> source : register(t0);
StructuredBuffer<float3> film : register(t1);
StructuredBuffer<float2> basicToneField : register(t2);
StructuredBuffer<float> dcpData : register(t3);
RWStructuredBuffer<float3> destination : register(u0);
RWStructuredBuffer<uint> dcpInvalid : register(u1);
float neutral(float x) {
    if (x <= 0) return 0;
    float gray=0.1845;
    float scene=1/(1+(1-gray)/gray*pow(gray/x,1.5));
    return scene<=0.0031308 ? scene*12.92 : 1.055*pow(scene,1/2.4)-0.055;
}
float3 neutral3Gamut(float3 v, bool comp, uint targetGamut) {
    float3 c = comp ? gmCompressSceneForGamut(v, targetGamut) : v;
    return float3(neutral(c.r), neutral(c.g), neutral(c.b));
}
float3 neutral3(float3 v, bool comp) {
    return neutral3Gamut(v, comp, 0u);
}
float dcpSrgbGamma(float x) {
    return x <= 0.0031308 ? 12.92 * x : 1.055 * pow(max(x, 0.0), 1.0 / 2.4) - 0.055;
}
float d3dSrgbToLinearSigned(float c) {
    float a = abs(c);
    float lin = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
    return c < 0.0 ? -lin : lin;
}
float3 d3dConvertDisplaySrgbToTarget(float3 displaySrgb, uint targetGamut) {
    if (targetGamut == 0u) return displaySrgb;
    float3 lin = float3(
        d3dSrgbToLinearSigned(displaySrgb.x),
        d3dSrgbToLinearSigned(displaySrgb.y),
        d3dSrgbToLinearSigned(displaySrgb.z));
    float3 tgt = gmPreEncodeForGamut(gmLinearSrgbToTarget(lin, targetGamut), targetGamut);
    return float3(dcpSrgbGamma(tgt.x), dcpSrgbGamma(tgt.y), dcpSrgbGamma(tgt.z));
}
#define DCP_FN
#define DCP_V3 float3
#define DCP_V3C(x, y, z) float3((x), (y), (z))
#define DCP_U3 uint3
#define DCP_U3C(x, y, z) uint3((x), (y), (z))
#define DCP_U4 uint4
#define DCP_CTX_DECL
#define DCP_CTX_ARG
#define DCP_SRGB_GAMMA(x) dcpSrgbGamma(x)
#define DCP_NEUTRAL3(v, comp) neutral3((v), (comp))
#define DCP_NEUTRAL3_GAMUT(v, comp, g) neutral3Gamut((v), (comp), (g))
#define DCP_LINEAR_TO_TARGET(v, g) gmLinearSrgbToTarget((v), (g))
#define DCP_PREENCODE_SRGB(v) gmPreEncodeSrgb(v)
#define DCP_PREENCODE_GAMUT(v, g) gmPreEncodeForGamut((v), (g))
#define DCP_LERP3(a, b, t) lerp((a), (b), (t))
#define DCP_FINITE(v) all(isfinite(v))
#define DCP_DATA(idx) dcpData[(idx)]
#define DCP_MARK_INVALID InterlockedOr(dcpInvalid[0], 1u)
)hlsl" + dcpLookShaderBody() + R"hlsl(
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
float3 sampleLut(uint3 p) { return film[(p.z*control.w+p.y)*control.w+p.x]; }
float3 lookup(float3 x) {
    float3 p=saturate((x-domainLow.xyz)/(domainHigh.xyz-domainLow.xyz))*(control.w-1);
    uint3 low=(uint3)floor(p),high=min(low+1,control.w-1); float3 t=p-low;
    float3 c00=lerp(sampleLut(low),sampleLut(uint3(low.xy,high.z)),t.z);
    float3 c01=lerp(sampleLut(uint3(low.x,high.y,low.z)),sampleLut(uint3(low.x,high.yz)),t.z);
    float3 c10=lerp(sampleLut(uint3(high.x,low.yz)),sampleLut(uint3(high.x,low.y,high.z)),t.z);
    float3 c11=lerp(sampleLut(uint3(high.xy,low.z)),sampleLut(high),t.z);
    return lerp(lerp(c00,c01,t.y),lerp(c10,c11,t.y),t.x);
}
float curve(float x) {
    float s=sign(detail.x)*pow(abs(detail.x),1.2);
    float3 p=saturate(float3(.25-s*.2,.5+s*.05,.75+s*.2));x=saturate(x);
    if(x<=.25)return x*4*p.x;
    if(x<=.5)return lerp(p.x,p.y,(x-.25)*4);
    if(x<=.75)return lerp(p.y,p.z,(x-.5)*4);
    return lerp(p.z,1,(x-.75)*4);
}
float customToneCurve(float x, uint count, uint base) {
    if (count == 0u) return x;
    if (x <= curveRanges[base].x) return curveRanges[base].z;
    if (x >= curveRanges[base + count - 1u].y) return curveRanges[base + count - 1u].w;
    uint i = 0u;
    while (i + 1u < count && x > curveRanges[base + i].y) ++i;
    float4 r = curveRanges[base + i];
    float4 t = curveTangents[base + i];
    return pchipSegment(x, r.x, r.y, r.z, r.w, t.x, t.y);
}
float evalMasterTone(float x) {
    if (curveFlags.y != 0u) {
        x = tcParametric(x, parametricAmps.x, parametricAmps.y, parametricAmps.z, parametricAmps.w,
            parametricSplits.x, parametricSplits.y, parametricSplits.z);
    }
    if (curveCounts.x != 0u) return customToneCurve(x, curveCounts.x, 0u);
    if (detail.x != 0.0) return curve(x);
    return x;
}
float3 applyHsl(float3 pixel) {
    if (control.y == 0) return pixel;
    float maximum = max(pixel.r, max(pixel.g, pixel.b));
    float minimum = min(pixel.r, min(pixel.g, pixel.b));
    float delta = maximum - minimum;
    if (delta <= 1e-6) return pixel;
    float hue = maximum == pixel.r ? 60.0 * (pixel.g - pixel.b) / delta :
        maximum == pixel.g ? 60.0 * ((pixel.b - pixel.r) / delta + 2.0) :
        60.0 * ((pixel.r - pixel.g) / delta + 4.0);
    if (hue < 0.0) hue += 360.0;
    const float centers[9] = {0,30,60,120,180,240,270,300,360};
    uint lower = 0;
    while (lower < 7 && hue >= centers[lower + 1]) ++lower;
    uint upper = (lower + 1) % 8;
    float blend = (hue - centers[lower]) / (centers[lower + 1] - centers[lower]);
    blend = blend * blend * (3.0 - 2.0 * blend);
    float dh = hslHue[lower / 4][lower % 4] * (1.0 - blend) + hslHue[upper / 4][upper % 4] * blend;
    float ds = hslSaturation[lower / 4][lower % 4] * (1.0 - blend) + hslSaturation[upper / 4][upper % 4] * blend;
    float dl = hslLightness[lower / 4][lower % 4] * (1.0 - blend) + hslLightness[upper / 4][upper % 4] * blend;
    float lightness = saturate((maximum + minimum) * 0.5);
    float saturation = delta / max(1e-6, 1.0 - abs(2.0 * lightness - 1.0));
    float baseChroma = (1.0 - abs(2.0 * lightness - 1.0)) * clamp(saturation, 0.0, 1.0);
    float colorWeight = clamp(baseChroma * 5.0, 0.0, 1.0);
    dl *= colorWeight * colorWeight * (3.0 - 2.0 * colorWeight);
    if (dh == 0.0 && ds == 0.0 && dl == 0.0) return pixel;
    float3 residual = float3(0.0, 0.0, 0.0);
    if (minimum < 0.0 || maximum > 1.0) {
        residual = pixel - ((pixel - minimum) * (baseChroma / delta) + (lightness - baseChroma * 0.5));
    }
    hue = fmod(hue + dh * 0.3 + 360.0, 360.0);
    saturation = saturate(saturation * (1.0 + ds * 0.01));
    float lightnessGain = exp2(dl * 0.02);
    lightness = saturate((lightness * lightnessGain) / (lightness * (lightnessGain - 1.0) + 1.0));
    float chroma = (2.0 * min(lightness, 1.0 - lightness)) * saturation;
    float x = chroma * (1.0 - abs(fmod(hue / 60.0, 2.0) - 1.0));
    float3 rgb = hue < 60.0 ? float3(chroma,x,0) : hue < 120.0 ? float3(x,chroma,0) :
        hue < 180.0 ? float3(0,chroma,x) : hue < 240.0 ? float3(0,x,chroma) :
        hue < 300.0 ? float3(x,0,chroma) : float3(chroma,0,x);
    return saturate(rgb + (lightness - chroma * 0.5)) + residual;
}

float2 sampleBasicToneField(uint2 coord, uint2 coordSize) {
    uint fw = max(1u, basicV3.z);
    uint fh = max(1u, basicV3.w);
    float2 uv = basicTone.zw + ((float2(coord) + 0.5) / float2(coordSize)) * colorGradingMix.zw;
    float2 f = clamp(uv * float2(fw, fh) - 0.5, float2(0.0, 0.0), float2(fw - 1u, fh - 1u));
    uint2 low = (uint2)floor(f);
    uint2 high = min(low + 1u, uint2(fw - 1u, fh - 1u));
    float2 t = f - float2(low);
    float2 v00 = basicToneField[low.y * fw + low.x];
    float2 v10 = basicToneField[low.y * fw + high.x];
    float2 v01 = basicToneField[high.y * fw + low.x];
    float2 v11 = basicToneField[high.y * fw + high.x];
    return lerp(lerp(v00, v10, t.x), lerp(v01, v11, t.x), t.y);
}
float3 evaluate(float3 inputColor, uint2 coord, uint2 coordSize) {
    uint evalPhase = band.w;
    float3 pixel = inputColor;
    uint targetGamut = (curveFlags.w >> 1u) & 3u;
    if (evalPhase == 6u) {
        return targetGamut != 0u ? d3dConvertDisplaySrgbToTarget(inputColor, targetGamut) : inputColor;
    }
    if (evalPhase != 2u && evalPhase != 3u && evalPhase != 5u) {
        float3 scene=csApplyCalibration(float3(dot(toSrgb[0].xyz,inputColor),dot(toSrgb[1].xyz,inputColor),dot(toSrgb[2].xyz,inputColor))*exposureStrength.xyz);
        if(basicV3.y!=0) {
            float2 si=sampleBasicToneField(coord,coordSize);
            scene=contrastV5.x!=0.0 ? tcApplyBasicToneV5(scene,si.x,si.y,basicToneV5A.x,basicToneV5A.y,basicToneV5A.z,basicToneV5A.w,basicToneV5B.x,basicToneV5B.y,basicToneV5B.z,curveFlags.z!=0u)
                : (scene*tcBasicToneV3Gain(tcLuminance(scene),si.x,si.y,basicTone.x,basicTone.y));
        }
        if (evalPhase == 1u) return scene;
        inputColor = scene;
    }
    if (evalPhase != 3u) {
        float3 scene = inputColor;
        bool isDisplay = curveFlags.z != 0u;
        bool sceneCompress = (curveFlags.w & 1u) != 0u;
        bool hasDcp = (control.z == 2u);
        bool hasLut = (control.z == 1u);
        bool needSrgbLookInput = hasLut && (logTransfer.w != 0u) && (targetGamut != 0u);
        float3 baseDisplay = float3(0.0, 0.0, 0.0);
        float3 srgbLookInput = float3(0.0, 0.0, 0.0);
        float3 look = float3(0.0, 0.0, 0.0);
        // Keep a single static neutral3Gamut() -> gmCompressSceneForGamut() call site under [loop]
        // and a single static lookup() call site so FXC does not inline gamut compression 4x
        // across DCP, base display, sRGB-LUT, and log-LUT paths.
        uint stepCount = 1u + (needSrgbLookInput ? 1u : 0u) + (hasLut ? 1u : 0u);
        [loop] for (uint step = 0u; step < stepCount; ++step) {
            uint role = (step == 1u && !needSrgbLookInput) ? 2u : step;
            bool runNeutral = true;
            float3 nIn = float3(0.0, 0.0, 0.0);
            uint nGamut = targetGamut;
            bool nIsDisplay = isDisplay;
            if (role == 0u) {
                nIn = gmLinearSrgbToTarget(scene, targetGamut);
            } else if (role == 1u) {
                nIn = scene;
                nGamut = 0u;
            } else {
                float3 lutInput = baseDisplay;
                if (logTransfer.w != 0u) {
                    if (targetGamut != 0u) lutInput = srgbLookInput;
                } else {
                    float3 fg = float3(dot(toFilm[0].xyz, scene), dot(toFilm[1].xyz, scene), dot(toFilm[2].xyz, scene));
                    lutInput = float3(
                        encodePhotoLog(fg.r, logTransfer.x != 0u),
                        encodePhotoLog(fg.g, logTransfer.x != 0u),
                        encodePhotoLog(fg.b, logTransfer.x != 0u));
                }
                look = lookup(lutInput);
                if (logTransfer.y != 0u) {
                    float3 decodedLook = float3(
                        decodePhotoLog(look.r, logTransfer.z != 0u),
                        decodePhotoLog(look.g, logTransfer.z != 0u),
                        decodePhotoLog(look.b, logTransfer.z != 0u));
                    nIn = gmLinearSrgbToTarget(decodedLook, targetGamut);
                    nIsDisplay = false;
                } else {
                    runNeutral = false;
                    if (targetGamut != 0u) {
                        look = d3dConvertDisplaySrgbToTarget(look, targetGamut);
                    }
                }
            }
            if (runNeutral) {
                float3 nOut = nIsDisplay
                    ? float3(dcpSrgbGamma(nIn.r), dcpSrgbGamma(nIn.g), dcpSrgbGamma(nIn.b))
                    : neutral3Gamut(nIn, sceneCompress, nGamut);
                if (role == 0u) baseDisplay = nOut;
                else if (role == 1u) srgbLookInput = nOut;
                else look = nOut;
            }
        }
        if (hasDcp) {
            pixel = dcpApplyLookPixelWithBaseForGamut(
                scene, baseDisplay,
                dcpInput[0].xyz, dcpInput[1].xyz, dcpInput[2].xyz,
                dcpOutput[0].xyz, dcpOutput[1].xyz, dcpOutput[2].xyz,
                dcpExposure.x,
                dcpCalib, dcpLook, dcpOffsets.x, dcpOffsets.y, exposureStrength.w, targetGamut);
        } else {
            pixel = hasLut ? lerp(baseDisplay, look, exposureStrength.w) : baseDisplay;
        }
        if (evalPhase == 2u || evalPhase == 4u) return pixel;
    }
    float3 lumaC = gmTargetGamutLuma(targetGamut);
    pixel=csApplyBwMixer(pixel);
    pixel=basicV3.x!=0 ? tcBasicBlackWhiteV3(pixel,toneControls.x,toneControls.y)
        : tcBlackWhite(pixel,toneControls.x,toneControls.y);
    if(basicV3.x==0) {
        pixel=hsApplyHighlightsShadows(pixel,tone.z,tone.w);
    }
    bool masterActive=curveFlags.y!=0u || curveCounts.x!=0u || detail.x!=0.0;
    if(masterActive) {
        if(curveFlags.x!=0u) {
            float3 pL=float3(tcSrgbToLinear(pixel.r),tcSrgbToLinear(pixel.g),tcSrgbToLinear(pixel.b));
            float Y=tcLuminosityLinearYWithLuma(pL,lumaC.x,lumaC.z);
            float u=tcLinearToSrgb(max(0.0,Y));
            float uPrime=evalMasterTone(u);
            float Y0=tcSrgbToLinear(evalMasterTone(0.0));
            pixel=tcLuminosityFinish(pL,Y,uPrime,Y0);
        } else {
            pixel=float3(evalMasterTone(pixel.r),evalMasterTone(pixel.g),evalMasterTone(pixel.b));
        }
    }
    pixel.r=customToneCurve(pixel.r,curveCounts.y,32u);
    pixel.g=customToneCurve(pixel.g,curveCounts.z,64u);
    pixel.b=customToneCurve(pixel.b,curveCounts.w,96u);
    if(contrastV5.x!=0.0 && tone.x!=1) {
        pixel=tcBasicContrastV5Color(pixel,contrastV5.y,contrastV5.z,targetGamut);
    } else if(basicV3.x!=0 && tone.x!=1) {
        pixel=float3(tcBasicContrastV3(pixel.r,tone.x-1.0),tcBasicContrastV3(pixel.g,tone.x-1.0),tcBasicContrastV3(pixel.b,tone.x-1.0));
    }
    if((basicV3.x==0 && tone.x!=1) || tone.y!=1) {
        if(basicV3.x==0)pixel=(pixel-.5)*tone.x+.5;
        float light=dot(pixel,lumaC);
        pixel=light+(pixel-light)*tone.y;
    }
    float3 vibranced=contrastV5.x!=0.0 ? tcBasicVibranceV5(pixel,toneControls.z,vibranceV5A,vibranceV5B,targetGamut) : (basicV3.x!=0 ? tcBasicVibranceV3(pixel,toneControls.z) : tcVibrance(pixel,toneControls.z));
    float3 colored=csApplySelectiveColor(csApplyPointColor(applyHsl(vibranced)));
    return cgApply(colored,
        colorGrading[0].xyz,colorGrading[0].w,
        colorGrading[1].xyz,colorGrading[1].w,
        colorGrading[2].xyz,colorGrading[2].w,
        colorGradingGlobal.xyz,colorGradingGlobal.w,
        colorGradingMix.x,colorGradingMix.y);
}
float3 readPixel(uint2 p) { return source[(p.y-band.x)*dimensions.x+p.x]; }
)hlsl" + photoResizeV5ShaderBody("", "float3", "", "[loop] ", "readPixel(uint2((uint)clamp(ix, 0, (int)srcW - 1), (uint)clamp(iy, 0, (int)srcH - 1)))") + R"hlsl(
float3 resizeLinear(uint2 xy) {
    if (contrastV5.x != 0.0 && (dimensions.z < dimensions.x || dimensions.w < dimensions.y)) return resizeAreaV5(xy.x, xy.y, dimensions.x, dimensions.y, dimensions.z, dimensions.w);
    float2 scale=float2(dimensions.z==1 ? 0 : float(dimensions.x-1)/float(dimensions.z-1), dimensions.w==1 ? 0 : float(dimensions.y-1)/float(dimensions.w-1));
    float2 p=min(xy*scale,float2(dimensions.xy-1));uint2 low=(uint2)floor(p),high=min(low+1,dimensions.xy-1);float2 t=p-low;
    return lerp(lerp(readPixel(low),readPixel(uint2(high.x,low.y)),t.x),lerp(readPixel(uint2(low.x,high.y)),readPixel(high),t.x),t.y); }
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=dimensions.z || id.y>=band.z)return;
    uint2 xy=uint2(id.x,id.y+band.y);
    float3 pixel=0;
    if(control.x==0u || control.x==4u) {
        // Keep a single static evaluate() call site under [loop] so FXC does not inline evaluate() 14x.
        // FINAL (control.x==4) evaluates source taps before bilinear resize; PREVIEW (control.x==0) resizes linear input first.
        bool resized=!all(dimensions.xy==dimensions.zw);
        bool evalFour=(control.x==4u) && resized;
        uint2 low=0, high=0;
        float2 t=0;
        if(evalFour) {
            float2 scale=float2(dimensions.z==1 ? 0 : float(dimensions.x-1)/float(dimensions.z-1),
                dimensions.w==1 ? 0 : float(dimensions.y-1)/float(dimensions.w-1));
            float2 p=min(xy*scale,float2(dimensions.xy-1));
            low=(uint2)floor(p);
            high=min(low+1,dimensions.xy-1);
            t=p-low;
        }
        uint tapCount=evalFour ? 4u : 1u;
        float3 c0=0, c1=0, c2=0, c3=0;
        [loop] for(uint tap=0u; tap<tapCount; ++tap) {
            uint2 tapCoord=xy;
            uint2 tapSize=dimensions.xy;
            float3 tapColor=0;
            if(evalFour) {
                tapCoord=tap==0u ? low : (tap==1u ? uint2(high.x,low.y) : (tap==2u ? uint2(low.x,high.y) : high));
                tapColor=readPixel(tapCoord);
            } else if(control.x==0u) {
                tapColor=resized ? resizeLinear(xy) : readPixel(xy);
                tapSize=dimensions.zw;
            } else {
                tapColor=readPixel(xy);
            }
            float3 ev=evaluate(tapColor, tapCoord, tapSize);
            if(tap==0u) c0=ev;
            else if(tap==1u) c1=ev;
            else if(tap==2u) c2=ev;
            else c3=ev;
        }
        pixel=evalFour ? lerp(lerp(c0,c1,t.x),lerp(c2,c3,t.x),t.y) : c0;
    } else if(control.x==1u) {
        pixel=resizeLinear(xy);
    } else {
        float3 sum=0; float weight=0;
        [unroll] for(int y=-1;y<=1;y++) [unroll] for(int x=-1;x<=1;x++) {
            uint2 p=(uint2)clamp(int2(xy)+int2(x,y),int2(0,0),int2(dimensions.xy)-1);
            sum+=readPixel(p);weight+=1;
        }
        pixel=readPixel(xy);float3 blurred=sum/weight;
        float3 sharpVal=pixel+clamp(detail.z,0,2)*(pixel-blurred);
        pixel=control.x==2 ? lerp(pixel,blurred,saturate(detail.y)*.4) : (((curveFlags.w & 1u)!=0u) ? sharpVal : saturate(sharpVal));
    }
    destination[id.y*dimensions.z+id.x]=pixel;
}
)hlsl";

inline const std::string kD3DSpatialShader = std::string(R"hlsl(
cbuffer SpatialParamsBuffer : register(b0) {
    uint4 spDims;        // width, height, rowOffset, rows
    uint4 spBandInfo;    // srcRowOffset, auxRowOffset, radius, stage
    float4 spSharpenCfg; // strength (detailGain for sharpen v2), coring, maskLow, maskSpan
    float4 spDefringeCfg;// purpleNorm, purpleCenter, greenNorm, greenCenter
    float4 spAirlight;
    uint4 spFlags;
    uint4 spBandDims;    // srcRows, auxRows, dstWidth, dstHeight
    float4 spWeights[7];
    float4 spRoiRect;
};
StructuredBuffer<float3> spSrc : register(t0);
StructuredBuffer<float3> spAux : register(t1);
StructuredBuffer<float> spField : register(t2);
RWStructuredBuffer<float3> spDst : register(u0);

float3 spLoadSrc(int x, int y) {
    uint cx = (uint)clamp(x, 0, (int)spDims.x - 1);
    int minY = (int)spBandInfo.x;
    int maxY = minY + (int)max(1u, spBandDims.x) - 1;
    uint cy = (uint)clamp(y, minY, maxY);
    return spSrc[(cy - spBandInfo.x) * spDims.x + cx];
}
float3 spLoadAux(int x, int y) {
    uint cx = (uint)clamp(x, 0, (int)spDims.x - 1);
    int minY = (int)spBandInfo.y;
    int maxY = minY + (int)max(1u, spBandDims.y) - 1;
    uint cy = (uint)clamp(y, minY, maxY);
    return spAux[(cy - spBandInfo.y) * spDims.x + cx];
}
float spReadWeight(uint idx) {
    float4 wv = spWeights[idx >> 2u];
    uint lane = idx & 3u;
    return lane == 0u ? wv.x : (lane == 1u ? wv.y : (lane == 2u ? wv.z : wv.w));
}

#define SP_FN
#define SP_V3 float3
#define SP_V3C(x, y, z) float3((x), (y), (z))
#define SP_CTX_DECL
#define SP_CTX_ARG
#define SP_SRC(ix, iy) spLoadSrc((ix), (iy))
#define SP_AUX(ix, iy) spLoadAux((ix), (iy))
#define SP_FIELD(idx) spField[(idx)]
#define SP_FINITE(v) all(isfinite(v))
#define SP_WEIGHT(idx) spReadWeight(idx)
#define SP_WIDTH spDims.x
#define SP_HEIGHT spDims.y
#define SP_RADIUS spBandInfo.z
#define SP_STRENGTH spSharpenCfg.x
#define SP_SHARPEN_CORING spSharpenCfg.y
#define SP_SHARPEN_MASK_LOW spSharpenCfg.z
#define SP_SHARPEN_MASK_SPAN spSharpenCfg.w
#define SP_PURPLE_NORM spDefringeCfg.x
#define SP_PURPLE_CENTER spDefringeCfg.y
#define SP_GREEN_NORM spDefringeCfg.z
#define SP_GREEN_CENTER spDefringeCfg.w
#define SP_AIRLIGHT spAirlight
#define SP_FLAGS spFlags
#define SP_ROI_RECT spRoiRect
)hlsl") + photoSpatialShaderBody() + R"hlsl(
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

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= spDims.x || id.y >= spDims.w) return;
    int x = (int)id.x;
    int y = (int)(id.y + spDims.z);
    float3 outCol;
    uint st = spBandInfo.w;
    if (st == 0u) outCol = spDefringePixel(x, y);
    else if (st == 1u) outCol = spDehazePixel(x, y);
    else if (st == 2u) outCol = spClarityPixel(x, y);
    else if (st == 3u) outCol = spTextureBlurHPixel(x, y);
    else if (st == 4u) outCol = spTextureApplyVPixel(x, y);
    else if (st == 5u) outCol = spSharpenPrepHPixel(x, y);
    else if (st == 6u) outCol = spSharpenPrepVPixel(x, y);
    else if (st == 7u) outCol = spSharpenMaskHPixel(x, y);
    else if (st == 9u) outCol = spTextureV5ApplyPixel(x, y);
    else outCol = spSharpenApplyPixel(x, y);
    spDst[id.y * spDims.x + id.x] = outCol;
}
)hlsl";

struct alignas(16) D3DBasicFieldGpuParams {
    uint32_t srcWidth = 0;
    uint32_t srcHeight = 0;
    uint32_t fieldWidth = 0;
    uint32_t fieldHeight = 0;
    uint32_t radius = 0;
    float log2Exposure = 0.0f;
    uint32_t stage = 0;
    uint32_t baseIndex = 0;
    float matrixRows[3][4]{};
    float wb[4]{1.0f, 1.0f, 1.0f, 0.0f};
};
static_assert(sizeof(D3DBasicFieldGpuParams) == 96);

struct alignas(16) D3DAtmoFieldGpuParams {
    uint32_t srcWidth = 0;
    uint32_t srcHeight = 0;
    uint32_t aw = 0;
    uint32_t ah = 0;
    uint32_t radius = 0;
    uint32_t basicV3 = 0;
    float epsilon = 0.0f;
    float minTransmission = 0.0f;
    uint32_t topCount = 0;
    uint32_t totalPixels = 0;
    uint32_t numGroups = 0;
    uint32_t baseIndex = 0;
};
static_assert(sizeof(D3DAtmoFieldGpuParams) == 48);

struct alignas(16) D3DChromaGpuParams {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t coarse = 0;
    uint32_t patchCols = 0;
    uint32_t patchRows = 0;
    uint32_t patchCount = 0;
    uint32_t radius = 0;
    float epsilon = 0.0f;
    uint32_t tileOffsetY = 0;
    uint32_t tileRows = 0;
    uint32_t bufWidth = 0;
    uint32_t bufHeight = 0;
    uint32_t srcOffsetY = 0;
    uint32_t channels = 0;
    uint32_t baseIndex = 0;
    uint32_t pad0 = 0;
    float weights[7][4]{};
};
static_assert(sizeof(D3DChromaGpuParams) == 176);

struct D3DChromaTileNoiseGpu {
    float sigma0 = 0.0f;
    float sigma1 = 0.0f;
    float sigma2 = 0.0f;
    float lightness = 0.0f;
    float powerSigma = 0.0f;
    uint32_t valid = 0;
};
static_assert(sizeof(D3DChromaTileNoiseGpu) == 24);

struct D3DChromaNoiseProfileGpu {
    uint32_t tiles = 0;
    float confidence = 0.0f;
    float sigma = 0.0f;
    uint32_t levelCount = 0;
    float levelLights[8]{};
    float levelSigmas[8]{};
};
static_assert(sizeof(D3DChromaNoiseProfileGpu) == 80);

struct alignas(16) D3DGeometryGpuParams {
    uint32_t srcWidth = 0;
    uint32_t srcHeight = 0;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    int32_t canvasLeft = 0;
    int32_t canvasTop = 0;
    int32_t canvasWidth = 0;
    int32_t canvasHeight = 0;
    int32_t rotatedWidth = 0;
    int32_t rotatedHeight = 0;
    uint32_t quarterTurns = 0;
    uint32_t flipH = 0;
    uint32_t flipV = 0;
    uint32_t linearExact = 0;
    float cosHi = 1.0f;
    float cosLo = 0.0f;
    float sinHi = 0.0f;
    float sinLo = 0.0f;
    float perspH = 0.0f;
    float perspV = 0.0f;
    uint32_t baseIndex = 0;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
    uint32_t pad2 = 0;
};
static_assert(sizeof(D3DGeometryGpuParams) == 96);

struct alignas(16) D3DOutputPostGpuParams {
    uint32_t width = 0;
    uint32_t height = 0;
    float strength = 0.0f;
    uint32_t channels = 3;
    uint32_t baseIndex = 0;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
    uint32_t pad2 = 0;
};
static_assert(sizeof(D3DOutputPostGpuParams) == 32);

inline const std::string kD3DBasicFieldShader = R"hlsl(
cbuffer BasicFieldCb : register(b0) {
    uint4 bfDims;     // srcWidth, srcHeight, fieldWidth, fieldHeight
    uint bfRadius;
    float bfLog2Exp;
    uint bfStage;     // 0=guide, 1=boxMean2H, 2=boxMean2VSlope, 3=boxMean2VOut, 4=deriveExp
    uint bfBaseIndex;
    float4 bfMatrix[3];
    float4 bfWb;
};
StructuredBuffer<float3> srcRgb : register(t0);
StructuredBuffer<float2> srcF2 : register(t1);
RWStructuredBuffer<float2> dstF2 : register(u0);

[numthreads(128, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint fw = bfDims.z;
    uint fh = bfDims.w;
    uint count = fw * fh;
    uint gid = bfBaseIndex + id.x;
    if (gid >= count) return;
    if (bfStage == 0u) {
        uint x = gid % fw;
        uint y = gid / fw;
        float sx = float(bfDims.x) / float(fw);
        float sy = float(bfDims.y) / float(fh);
        float invArea = 1.0 / (sx * sy);
        float left = float(x) * sx;
        float right = float(x + 1u) * sx;
        float top = float(y) * sy;
        float bottom = float(y + 1u) * sy;
        int iy0 = int(top);
        int iy1 = min(int(bfDims.y), int(ceil(bottom)));
        int ix0 = int(left);
        int ix1 = min(int(bfDims.x), int(ceil(right)));
        float sum = 0.0;
        for (int iy = iy0; iy < iy1; ++iy) {
            float wy = min(bottom, float(iy + 1)) - max(top, float(iy));
            uint rowBase = uint(iy) * bfDims.x;
            for (int ix = ix0; ix < ix1; ++ix) {
                float wx = min(right, float(ix + 1)) - max(left, float(ix));
                float3 raw = srcRgb[rowBase + uint(ix)];
                float r = dot(bfMatrix[0].xyz, raw) * bfWb.x;
                float g = dot(bfMatrix[1].xyz, raw) * bfWb.y;
                float b = dot(bfMatrix[2].xyz, raw) * bfWb.z;
                float lum = g + 0.2126 * (r - g) + 0.0722 * (b - g);
                float safeL = (isfinite(lum) && lum > 0.0) ? lum : 0.0;
                float logV = bfMatrix[0].w != 0.0
                    ? (safeL <= 0.0 ? -20.81518939 : (safeL <= 1.0 ? clamp(0.666666667 * log2(max((4.420054201 * safeL * 0.994556582) / (1.0 - safeL * 0.994556582), 1e-20)), -20.81518939, 6.43830728) : (log2(safeL) + 6.43830728)))
                    : log2(max(safeL, 1e-7) / 0.1845);
                sum += (wx * wy) * logV;
            }
        }
        float val = sum * invArea;
        dstF2[gid] = float2(val, val * val);
    } else if (bfStage == 1u) {
        int x = int(gid % fw);
        int y = int(gid / fw);
        int first = max(0, x - int(bfRadius));
        int last = min(int(fw) - 1, x + int(bfRadius));
        uint base = uint(y) * fw;
        float2 sum = float2(0.0, 0.0);
        for (int kx = first; kx <= last; ++kx) {
            sum += srcF2[base + uint(kx)];
        }
        dstF2[gid] = sum / float(last - first + 1);
    } else if (bfStage == 2u) {
        int x = int(gid % fw);
        int y = int(gid / fw);
        int first = max(0, y - int(bfRadius));
        int last = min(int(fh) - 1, y + int(bfRadius));
        float2 sum = float2(0.0, 0.0);
        for (int ky = first; ky <= last; ++ky) {
            sum += srcF2[uint(ky) * fw + uint(x)];
        }
        float2 mean2 = sum / float(last - first + 1);
        float variance = max(0.0, mean2.y - mean2.x * mean2.x);
        float slope = variance / (variance + bfWb.w);
        float intercept = mean2.x * (1.0 - slope);
        dstF2[gid] = float2(slope, intercept);
    } else if (bfStage == 3u) {
        int x = int(gid % fw);
        int y = int(gid / fw);
        int first = max(0, y - int(bfRadius));
        int last = min(int(fh) - 1, y + int(bfRadius));
        float2 sum = float2(0.0, 0.0);
        for (int ky = first; ky <= last; ++ky) {
            sum += srcF2[uint(ky) * fw + uint(x)];
        }
        dstF2[gid] = sum / float(last - first + 1);
    } else {
        float2 sb = srcF2[gid];
        dstF2[gid] = float2(sb.x, sb.y + bfLog2Exp * (1.0 - sb.x));
    }
}
)hlsl";

inline const std::string kD3DGeometryShader = R"hlsl(
cbuffer GeometryCb : register(b0) {
    uint4 gDims;    // srcWidth, srcHeight, outWidth, outHeight
    int4 gCanvas;   // canvasLeft, canvasTop, canvasWidth, canvasHeight
    int2 gRotated;  // rotatedWidth, rotatedHeight
    uint gTurns;
    uint gFlipH;
    uint gFlipV;
    uint gLinearExact;
    float gCosHi;
    float gCosLo;
    float gSinHi;
    float gSinLo;
    float gPerspH;
    float gPerspV;
    uint gBaseIndex;
    uint3 gPad;
};
StructuredBuffer<float3> srcRgb : register(t0);
RWStructuredBuffer<float3> dstRgb : register(u0);

float2 dfTwoProd(float a, float b) {
    precise float p = a * b;
    const float kSplit = 4097.0;
    precise float ca = kSplit * a;
    precise float aHi = ca - (ca - a);
    precise float aLo = a - aHi;
    precise float cb = kSplit * b;
    precise float bHi = cb - (cb - b);
    precise float bLo = b - bHi;
    precise float e = ((aHi * bHi - p) + aHi * bLo + aLo * bHi) + aLo * bLo;
    return float2(p, e);
}
float2 dfTwoSum(float a, float b) {
    precise float s = a + b;
    precise float v = s - a;
    precise float e = (a - (s - v)) + (b - v);
    return float2(s, e);
}
float2 dfAdd(float2 a, float2 b) {
    float2 s = dfTwoSum(a.x, b.x);
    float2 t = dfTwoSum(a.y, b.y);
    s.y += t.x;
    s = dfTwoSum(s.x, s.y);
    s.y += t.y;
    return dfTwoSum(s.x, s.y);
}
float2 dfMulSplit(float a, float2 b) {
    float2 p = dfTwoProd(a, b.x);
    p.y += a * b.y;
    return dfTwoSum(p.x, p.y);
}
float3 geomSampleBilinear(uint w, uint h, float px, float py) {
    float x = clamp(px, 0.0, float(w - 1u));
    float y = clamp(py, 0.0, float(h - 1u));
    uint left = uint(x);
    uint top = uint(y);
    uint right = min(left + 1u, w - 1u);
    uint bottom = min(top + 1u, h - 1u);
    float dx = x - float(left);
    float dy = y - float(top);
    float3 c00 = srcRgb[top * w + left];
    float3 c10 = srcRgb[top * w + right];
    float3 c01 = srcRgb[bottom * w + left];
    float3 c11 = srcRgb[bottom * w + right];
    return lerp(lerp(c00, c10, dx), lerp(c01, c11, dx), dy);
}

[numthreads(128, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint count = gDims.z * gDims.w;
    uint gid = gBaseIndex + id.x;
    if (gid >= count) return;
    uint x = gid % gDims.z;
    uint y = gid / gDims.z;
    float px;
    float py;
    if (gLinearExact != 0u) {
        px = float(gCanvas.x + int(x));
        py = float(gCanvas.y + int(y));
    } else {
        float dx = float(gCanvas.x + int(x)) - float(gCanvas.z - 1) * 0.5;
        float dy = float(gCanvas.y + int(y)) - float(gCanvas.w - 1) * 0.5;
        float2 cosDf = float2(gCosHi, gCosLo);
        float2 sinDf = float2(gSinHi, gSinLo);
        float2 rxDf = dfAdd(dfMulSplit(dx, cosDf), dfMulSplit(dy, sinDf));
        float2 ryDf = dfAdd(dfMulSplit(-dx, sinDf), dfMulSplit(dy, cosDf));
        float rx = rxDf.x + rxDf.y;
        float ry = ryDf.x + ryDf.y;
        float denom = 1.0 + 0.25 * gPerspH * (2.0 * rx / float(gRotated.x)) +
            0.25 * gPerspV * (2.0 * ry / float(gRotated.y));
        px = float(gRotated.x - 1) * 0.5 + rx / denom;
        py = float(gRotated.y - 1) * 0.5 + ry / denom;
    }
    if (gFlipH != 0u) px = float(gRotated.x - 1) - px;
    if (gFlipV != 0u) py = float(gRotated.y - 1) - py;
    float sx;
    float sy;
    if (gTurns == 1u) {
        sx = py;
        sy = float(gDims.y - 1u) - px;
    } else if (gTurns == 2u) {
        sx = float(gDims.x - 1u) - px;
        sy = float(gDims.y - 1u) - py;
    } else if (gTurns == 3u) {
        sx = float(gDims.x - 1u) - py;
        sy = px;
    } else {
        sx = px;
        sy = py;
    }
    if (gLinearExact != 0u) {
        int ix = clamp(int(round(sx)), 0, int(gDims.x) - 1);
        int iy = clamp(int(round(sy)), 0, int(gDims.y) - 1);
        dstRgb[gid] = srcRgb[uint(iy) * gDims.x + uint(ix)];
    } else {
        dstRgb[gid] = geomSampleBilinear(gDims.x, gDims.y, sx, sy);
    }
}
)hlsl";

inline const std::string kD3DOutputPostShader = R"hlsl(
cbuffer OutputPostCb : register(b0) {
    uint opWidth;
    uint opHeight;
    float opStrength;
    uint opChannels;
    uint opBaseIndex;
    uint3 opPad;
};
StructuredBuffer<float3> srcRgb : register(t0);
RWStructuredBuffer<float3> dstRgb : register(u0);
RWByteAddressBuffer dstBytes : register(u1);

float outSharpenLuma(float3 p, uint targetGamut) {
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

float3 opSrgbWorkingToTargetTrc(float3 p, uint targetGamut) {
    if (targetGamut == 0u) return p;
    if (targetGamut == 1u) return clamp(p, 0.0, 1.0);
    float3 lin = clamp(float3(opSrgbToLinSigned(p.x), opSrgbToLinSigned(p.y), opSrgbToLinSigned(p.z)), 0.0, 1.0);
    return float3(
        opEncodeTargetTrc(lin.x, targetGamut),
        opEncodeTargetTrc(lin.y, targetGamut),
        opEncodeTargetTrc(lin.z, targetGamut));
}

[numthreads(128, 1, 1)]
void outputSharpen3x3(uint3 id : SV_DispatchThreadID) {
    uint count = opWidth * opHeight;
    uint gid = opBaseIndex + id.x;
    if (gid >= count) return;
    uint x = gid % opWidth;
    uint y = gid / opWidth;
    float3 cur = srcRgb[gid];
    if (opWidth <= 1u || opHeight <= 1u || opStrength <= 0.0) {
        dstRgb[gid] = cur;
        return;
    }
    uint tGamut = opPad.y;
    uint xm = x > 0u ? (x - 1u) : 0u;
    uint xp = (x + 1u < opWidth) ? (x + 1u) : (opWidth - 1u);
    uint ym = y > 0u ? (y - 1u) : 0u;
    uint yp = (y + 1u < opHeight) ? (y + 1u) : (opHeight - 1u);

    float l00 = outSharpenLuma(srcRgb[ym * opWidth + xm], tGamut);
    float l10 = outSharpenLuma(srcRgb[ym * opWidth + x], tGamut);
    float l20 = outSharpenLuma(srcRgb[ym * opWidth + xp], tGamut);
    float l01 = outSharpenLuma(srcRgb[y * opWidth + xm], tGamut);
    float l11 = outSharpenLuma(cur, tGamut);
    float l21 = outSharpenLuma(srcRgb[y * opWidth + xp], tGamut);
    float l02 = outSharpenLuma(srcRgb[yp * opWidth + xm], tGamut);
    float l12 = outSharpenLuma(srcRgb[yp * opWidth + x], tGamut);
    float l22 = outSharpenLuma(srcRgb[yp * opWidth + xp], tGamut);

    float row0 = (l00 + 2.0 * l10 + l20) * 0.25;
    float row1 = (l01 + 2.0 * l11 + l21) * 0.25;
    float row2 = (l02 + 2.0 * l12 + l22) * 0.25;
    float blurLuma = (row0 + 2.0 * row1 + row2) * 0.25;
    float detail = l11 - blurLuma;
    float weight = clamp((abs(detail) - 0.008) / 0.032, 0.0, 1.0);
    float delta = clamp(detail * weight * opStrength, -0.15, 0.15);
    float3 outRgb = cur + float3(delta, delta, delta);
    dstRgb[gid] = (opPad.x != 0u) ? outRgb : clamp(outRgb, 0.0, 1.0);
}

uint quantizeTpdfChannel(float value, uint x, uint y) {
    if (!(value > 0.0)) return 0u;
    if (value >= 1.0) return 255u;
    uint h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    float u1 = float(h & 0xFFFFu) * (1.0 / 65536.0);
    float u2 = float(h >> 16) * (1.0 / 65536.0);
    float dither = (u1 - u2) * 0.498;
    int q = int(value * 255.0 + dither + 0.5);
    return uint(clamp(q, 0, 255));
}

[numthreads(128, 1, 1)]
void quantizeTpdfUint8(uint3 id : SV_DispatchThreadID) {
    uint totalBytes = opWidth * opHeight * opChannels;
    uint totalWords = (totalBytes + 3u) / 4u;
    uint wordIdx = opBaseIndex + id.x;
    if (wordIdx >= totalWords) return;
    if (opChannels == 4u) {
        uint pix = wordIdx;
        uint x = pix % opWidth;
        uint y = pix / opWidth;
        float3 px = opSrgbWorkingToTargetTrc(srcRgb[pix], opPad.y);
        uint r = quantizeTpdfChannel(px.x, x, y);
        uint g = quantizeTpdfChannel(px.y, x, y);
        uint b = quantizeTpdfChannel(px.z, x, y);
        dstBytes.Store(wordIdx * 4u, r | (g << 8) | (b << 16) | (255u << 24));
        return;
    }
    uint word = 0u;
    uint cachedPix = 0xFFFFFFFFu;
    float3 cachedRgb = float3(0.0, 0.0, 0.0);
    uint cachedX = 0u;
    uint cachedY = 0u;
    [unroll] for (uint bIdx = 0u; bIdx < 4u; ++bIdx) {
        uint bytePos = wordIdx * 4u + bIdx;
        if (bytePos < totalBytes) {
            uint pix = bytePos / 3u;
            uint ch = bytePos % 3u;
            if (pix != cachedPix) {
                cachedPix = pix;
                cachedRgb = opSrgbWorkingToTargetTrc(srcRgb[pix], opPad.y);
                cachedX = pix % opWidth;
                cachedY = pix / opWidth;
            }
            float val = (ch == 0u) ? cachedRgb.x : ((ch == 1u) ? cachedRgb.y : cachedRgb.z);
            uint q = quantizeTpdfChannel(val, cachedX, cachedY);
            word |= (q << (bIdx * 8u));
        }
    }
    dstBytes.Store(wordIdx * 4u, word);
}
)hlsl";

inline const std::string kD3DAtmoShader = std::string(R"hlsl(
cbuffer AtmoCb : register(b0) {
    uint4 atDims;   // srcWidth, srcHeight, aw, ah
    uint atRadius;
    uint atBasicV3;
    float atEpsilon;
    float atMinTrans;
    uint atTopCount;
    uint atTotalPixels;
    uint atNumGroups;
    uint atBaseIndex;
};
StructuredBuffer<float3> srcRgb : register(t0);
StructuredBuffer<float> srcF1 : register(t1);
StructuredBuffer<float4> srcF4 : register(t2);
StructuredBuffer<float> srcF1B : register(t3);
StructuredBuffer<uint> srcU1 : register(t4);
StructuredBuffer<float4> srcF4B : register(t5);
RWStructuredBuffer<float> dstF1 : register(u0);
RWStructuredBuffer<float3> dstRgb : register(u1);
RWStructuredBuffer<float4> dstF4 : register(u2);
RWStructuredBuffer<uint> dstU1 : register(u3);
RWStructuredBuffer<float> dstF1B : register(u4);

float atmoDecodeSrgb(float x) { float c = clamp(x, 0.0, 1.0); return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float atmoLuma(float3 p) { return p.y + 0.2126 * (p.x - p.y) + 0.0722 * (p.z - p.y); }
float atmoSmooth(float x) { float c = clamp(x, 0.0, 1.0); return c * c * (3.0 - 2.0 * c); }
)hlsl") + photoAtmoV5ProPhotoShader("", "float3", "float3") + photoAtmoClarityV5HelpersShader("", "float3", "float3") + R"hlsl(
[numthreads(128, 1, 1)]
void atmoAnalysisImage(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    uint x = gid % atDims.z, y = gid / atDims.z;
    float sx = float(atDims.x) / float(atDims.z), sy = float(atDims.y) / float(atDims.w), invArea = 1.0 / (sx * sy);
    float left = float(x) * sx, right = float(x + 1u) * sx, top = float(y) * sy, bottom = float(y + 1u) * sy;
    int iy0 = int(top), iy1 = min(int(atDims.y), int(ceil(bottom))), ix0 = int(left), ix1 = min(int(atDims.x), int(ceil(right)));
    bool isClV5 = (atBasicV3 & 4u) != 0u; uint gamut = (atBasicV3 >> 3u) & 3u;
    float3 acc = float3(0.0, 0.0, 0.0); float accL = 0.0, accE = 0.0;
    for (int iy = iy0; iy < iy1; ++iy) {
        float wy = min(bottom, float(iy + 1)) - max(top, float(iy));
        uint rowBase = uint(iy) * atDims.x;
        for (int ix = ix0; ix < ix1; ++ix) {
            float w = (min(right, float(ix + 1)) - max(left, float(ix))) * wy;
            float3 px = srcRgb[rowBase + uint(ix)];
            if (isClV5) { float yv = atmoClarityV5Luma(float3(atmoClarityV5Decode(px.x), atmoClarityV5Decode(px.y), atmoClarityV5Decode(px.z)), gamut); accL += w * atmoClarityV5LogL(yv); accE += w * atmoEncodeSrgb(clamp(yv, 0.0, 1.0)); }
            else acc += w * float3(atmoDecodeSrgb(px.x), atmoDecodeSrgb(px.y), atmoDecodeSrgb(px.z));
        }
    }
    if (isClV5) { dstF1[gid] = accL * invArea; dstF1B[gid] = accE * invArea; return; }
    float3 rgb = acc * invArea;
    if ((atBasicV3 & 2u) != 0u) {
        float3 pp = atmoToEncodedProPhoto(rgb, gamut);
        dstRgb[gid] = pp; dstF1[gid] = min(pp.x, min(pp.y, pp.z)); dstF1B[gid] = 0.288 * pp.x + 0.712 * pp.y; return;
    }
    dstRgb[gid] = rgb; dstF1[gid] = min(rgb.x, min(rgb.y, rgb.z));
    float lum = atmoLuma(rgb); dstF1B[gid] = (atBasicV3 & 1u) != 0u ? sqrt(max(lum, 0.0)) : lum;
}

[numthreads(128, 1, 1)]
void atmoMinH(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z), y = int(gid / atDims.z);
    int first = max(0, x - int(atRadius)), last = min(int(atDims.z) - 1, x + int(atRadius));
    uint base = uint(y) * atDims.z;
    float m = srcF1[base + uint(first)];
    bool isMax = (atBasicV3 & 4u) != 0u;
    for (int kx = first + 1; kx <= last; ++kx) m = isMax ? max(m, srcF1[base + uint(kx)]) : min(m, srcF1[base + uint(kx)]);
    dstF1[gid] = m;
}

[numthreads(128, 1, 1)]
void atmoMinV(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z), y = int(gid / atDims.z);
    int first = max(0, y - int(atRadius)), last = min(int(atDims.w) - 1, y + int(atRadius));
    float m = srcF1[uint(first) * atDims.z + uint(x)];
    bool isMax = (atBasicV3 & 4u) != 0u;
    for (int ky = first + 1; ky <= last; ++ky) m = isMax ? max(m, srcF1[uint(ky) * atDims.z + uint(x)]) : min(m, srcF1[uint(ky) * atDims.z + uint(x)]);
    dstF1[gid] = m;
}

groupshared uint gsLocalHist[4096];

[numthreads(256, 1, 1)]
void atmoDarkHistogram(uint3 gidVec : SV_DispatchThreadID, uint3 tidVec : SV_GroupThreadID) {
    uint gid = atBaseIndex + gidVec.x;
    uint tid = tidVec.x;
    for (uint i = tid; i < 4096u; i += 256u) gsLocalHist[i] = 0u;
    GroupMemoryBarrierWithGroupSync();
    if (gid < atTotalPixels) {
        float v = clamp(srcF1[gid], 0.0, 1.0);
        uint bin = min(4095u, uint(v * 4095.0));
        uint prev;
        InterlockedAdd(gsLocalHist[bin], 1u, prev);
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint j = tid; j < 4096u; j += 256u) {
        uint c = gsLocalHist[j];
        if (c > 0u) {
            uint prevG;
            InterlockedAdd(dstU1[j], c, prevG);
        }
    }
}

groupshared uint gsRefG[128]; groupshared uint gsRefE[128]; groupshared uint gsRefBin;
[numthreads(128, 1, 1)]
void atmoFindAirlightThreshold(uint3 tidVec : SV_GroupThreadID) {
    uint tid = tidVec.x, target = max(1u, atTopCount);
    if (tid == 0u) {
        uint cum = 0u, threshBin = 0u, remaining = target;
        for (int b = 4095; b >= 0; --b) {
            uint c = srcU1[uint(b)];
            if (cum + c >= target) { threshBin = uint(b); remaining = target - cum; break; }
            cum += c;
        }
        gsRefBin = threshBin; dstU1[0] = threshBin; dstU1[1] = remaining;
    }
    if ((atBasicV3 & 2u) == 0u) return;
    GroupMemoryBarrierWithGroupSync();
    float lo = float(gsRefBin) / 4095.0, hi = min(1.0, float(gsRefBin + 1u) / 4095.0), tv = lo;
    uint needEq = target;
    for (int it = 0; it < 20; ++it) {
        float mid = (it == 19) ? lo : 0.5 * (lo + hi); uint cg = 0u, ce = 0u;
        for (uint i = tid; i < atTotalPixels; i += 128u) {
            float v = clamp(srcF1[i], 0.0, 1.0);
            if (v > mid) ++cg; else if (v == mid) ++ce;
        }
        gsRefG[tid] = cg; gsRefE[tid] = ce; GroupMemoryBarrierWithGroupSync();
        for (uint st = 64u; st > 0u; st >>= 1u) {
            if (tid < st) { gsRefG[tid] += gsRefG[tid + st]; gsRefE[tid] += gsRefE[tid + st]; }
            GroupMemoryBarrierWithGroupSync();
        }
        uint totG = gsRefG[0], totE = gsRefE[0]; GroupMemoryBarrierWithGroupSync();
        if (totG >= target) { lo = mid; tv = mid; needEq = 0u; }
        else if (totG + totE >= target) { tv = mid; needEq = target - totG; break; }
        else { hi = mid; tv = mid; needEq = target - totG; }
    }
    if (tid == 0u) { dstU1[1] = needEq; dstU1[2] = asuint(tv); }
}

groupshared float4 gsStrict[256];
groupshared float4 gsBound[256];

[numthreads(256, 1, 1)]
void atmoSumAirlightPartials(uint3 gidVec : SV_DispatchThreadID, uint3 tidVec : SV_GroupThreadID, uint3 groupVec : SV_GroupID) {
    uint gid = gidVec.x, tid = tidVec.x, groupId = groupVec.x, gridThreads = atNumGroups * 256u;
    uint threshBin = srcU1[0]; float threshVal = asfloat(srcU1[2]);
    bool isV5 = (atBasicV3 & 2u) != 0u;
    float4 strictAcc = float4(0.0, 0.0, 0.0, 0.0), boundAcc = float4(0.0, 0.0, 0.0, 0.0);
    for (uint i = gid; i < atTotalPixels; i += gridThreads) {
        float v = clamp(srcF1[i], 0.0, 1.0);
        if (isV5) {
            if (v > threshVal) strictAcc += float4(srcRgb[i], 1.0);
            else if (v == threshVal) boundAcc += float4(srcRgb[i], 1.0);
        } else {
            uint bin = min(4095u, uint(v * 4095.0));
            if (bin > threshBin) strictAcc += float4(srcRgb[i], 1.0);
            else if (bin == threshBin) boundAcc += float4(srcRgb[i], 1.0);
        }
    }
    gsStrict[tid] = strictAcc; gsBound[tid] = boundAcc;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128u; stride > 0u; stride >>= 1u) {
        if (tid < stride) { gsStrict[tid] += gsStrict[tid + stride]; gsBound[tid] += gsBound[tid + stride]; }
        GroupMemoryBarrierWithGroupSync();
    }
    if (tid == 0u) { dstF4[groupId * 2u] = gsStrict[0]; dstF4[groupId * 2u + 1u] = gsBound[0]; }
}

[numthreads(1, 1, 1)]
void atmoFinalizeAirlight(uint3 tidVec : SV_GroupThreadID) {
    if (tidVec.x != 0u) return;
    float4 strictSum = float4(0.0, 0.0, 0.0, 0.0);
    float4 boundSum = float4(0.0, 0.0, 0.0, 0.0);
    for (uint g = 0u; g < atNumGroups; ++g) {
        strictSum += srcF4[g * 2u];
        boundSum += srcF4[g * 2u + 1u];
    }
    float remaining = float(srcU1[1]);
    float takeRatio = boundSum.w > 0.0 ? min(1.0, remaining / boundSum.w) : 0.0;
    float3 totalRgb = strictSum.xyz + boundSum.xyz * takeRatio;
    float totalCount = max(1.0, strictSum.w + boundSum.w * takeRatio);
    float3 air = totalRgb / totalCount;
    float gray = atmoLuma(air);
    float3 finalAir = ((atBasicV3 & 2u) != 0u) ? max(air, float3(0.05, 0.05, 0.05)) : clamp(float3(gray, gray, gray) * 0.85 + 0.15 * air, 0.1, 0.95);
    uint airOffset = atTotalPixels * 3u;
    dstF1[airOffset] = finalAir.x;
    dstF1[airOffset + 1u] = finalAir.y;
    dstF1[airOffset + 2u] = finalAir.z;
}
)hlsl" + R"hlsl(
[numthreads(128, 1, 1)]
void atmoDehazeNormDark(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    uint airOffset = atTotalPixels * 3u;
    float3 air = float3(srcF1B[airOffset], srcF1B[airOffset + 1u], srcF1B[airOffset + 2u]);
    float3 px = srcRgb[gid];
    dstF1[gid] = min(px.x / air.x, min(px.y / air.y, px.z / air.z));
}

[numthreads(128, 1, 1)]
void atmoDehazeTransmission(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    dstF1[gid] = clamp(1.0 - 0.85 * srcF1[gid], atMinTrans, 1.0);
}

[numthreads(128, 1, 1)]
void atmoBoxMean4H(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, x - int(atRadius));
    int last = min(int(atDims.z) - 1, x + int(atRadius));
    uint base = uint(y) * atDims.z;
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (int kx = first; kx <= last; ++kx) {
        uint idx = base + uint(kx);
        float g = srcF1[idx];
        float q = srcF1B[idx];
        sum += float4(g, q, g * g, g * q);
    }
    dstF4[gid] = sum / float(last - first + 1);
}

[numthreads(128, 1, 1)]
void atmoBoxMean4VCoeff(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, y - int(atRadius));
    int last = min(int(atDims.w) - 1, y + int(atRadius));
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (int ky = first; ky <= last; ++ky) sum += srcF4[uint(ky) * atDims.z + uint(x)];
    float4 m = sum / float(last - first + 1);
    float variance = max(0.0, m.z - m.x * m.x);
    float a = (m.w - m.x * m.y) / (variance + atEpsilon);
    float b = m.y - a * m.x;
    dstF4[gid] = float4(a, b, variance, 0.0);
}

[numthreads(128, 1, 1)]
void atmoBoxMean4HVec(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, x - int(atRadius));
    int last = min(int(atDims.z) - 1, x + int(atRadius));
    uint base = uint(y) * atDims.z;
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (int kx = first; kx <= last; ++kx) sum += srcF4[base + uint(kx)];
    dstF4[gid] = sum / float(last - first + 1);
}

[numthreads(128, 1, 1)]
void atmoBoxMean4VPackDehaze(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, y - int(atRadius));
    int last = min(int(atDims.w) - 1, y + int(atRadius));
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (int ky = first; ky <= last; ++ky) sum += srcF4[uint(ky) * atDims.z + uint(x)];
    float4 avg = sum / float(last - first + 1);
    dstF1[gid] = avg.x;
    dstF1[atTotalPixels + gid] = avg.y;
    dstF1[atTotalPixels * 2u + gid] = srcF4B[gid].z;
}

[numthreads(128, 1, 1)]
void atmoBoxMean1H(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, x - int(atRadius));
    int last = min(int(atDims.z) - 1, x + int(atRadius));
    uint base = uint(y) * atDims.z;
    float sum = 0.0;
    for (int kx = first; kx <= last; ++kx) sum += srcF1[base + uint(kx)];
    dstF1[gid] = sum / float(last - first + 1);
}

[numthreads(128, 1, 1)]
void atmoBoxMean1V(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, y - int(atRadius));
    int last = min(int(atDims.w) - 1, y + int(atRadius));
    float sum = 0.0;
    for (int ky = first; ky <= last; ++ky) sum += srcF1[uint(ky) * atDims.z + uint(x)];
    dstF1[gid] = sum / float(last - first + 1);
}

[numthreads(128, 1, 1)]
void atmoSelfGuidedCoeff(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, x - int(atRadius));
    int last = min(int(atDims.z) - 1, x + int(atRadius));
    uint base = uint(y) * atDims.z;
    float2 sum = float2(0.0, 0.0);
    for (int kx = first; kx <= last; ++kx) {
        float g = srcF1[base + uint(kx)];
        sum += float2(g, g * g);
    }
    dstF4[gid] = float4(sum / float(last - first + 1), 0.0, 0.0);
}

[numthreads(128, 1, 1)]
void atmoSelfGuidedVCoeff(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, y - int(atRadius));
    int last = min(int(atDims.w) - 1, y + int(atRadius));
    float2 sum = float2(0.0, 0.0);
    for (int ky = first; ky <= last; ++ky) sum += srcF4[uint(ky) * atDims.z + uint(x)].xy;
    float2 m = sum / float(last - first + 1);
    float cov = m.y - m.x * m.x;
    float variance = max(0.0, cov);
    float a = cov / (variance + atEpsilon);
    float b = m.x - a * m.x;
    dstF4[gid] = float4(a, b, variance, 0.0);
}

[numthreads(128, 1, 1)]
void atmoPackClarityField(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z);
    int y = int(gid / atDims.z);
    int first = max(0, y - int(atRadius));
    int last = min(int(atDims.w) - 1, y + int(atRadius));
    float2 sum = float2(0.0, 0.0);
    for (int ky = first; ky <= last; ++ky) sum += srcF4[uint(ky) * atDims.z + uint(x)].xy;
    float2 ab = sum / float(last - first + 1);
    float med = srcF1[gid];
    float diff = med - (ab.x * med + ab.y);
    float variance = srcF4B[gid].z;
    float edge = 1.0 / (1.0 + variance / 0.002);
    float res = atBasicV3 != 0u
        ? clamp(diff, -0.15, 0.15)
        : clamp(diff, -0.08, 0.08) * edge * edge * atmoSmooth(abs(diff) / 0.001);
    dstF1[gid] = med;
    dstF1[atTotalPixels + gid] = res;
}
)hlsl" + photoTextureV5D3d11AtmoKernels();

inline const std::string kD3DChromaShader = std::string(R"hlsl(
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
cbuffer ChromaCb : register(b0) {
    uint cWidth;
    uint cHeight;
    uint cCoarse;
    uint cPatchCols;
    uint cPatchRows;
    uint cPatchCount;
    uint cRadius;
    float cEpsilon;
    uint cTileOffsetY;
    uint cTileRows;
    uint cBufWidth;
    uint cBufHeight;
    uint cSrcOffsetY;
    uint cChannels;
    uint cBaseIndex;
    uint cPad0;
    float4 cWeights[7];
};
StructuredBuffer<float3> srvRgb : register(t0);
StructuredBuffer<float2> srvAb : register(t1);
StructuredBuffer<float> srvF1 : register(t2);
StructuredBuffer<float> srvF1B : register(t3);
StructuredBuffer<ChromaTileNoiseGpu> srvTiles : register(t4);
StructuredBuffer<ChromaNoiseProfileGpu> srvProfile : register(t5);
RWStructuredBuffer<float3> uavRgb : register(u0);
RWStructuredBuffer<float2> uavAb : register(u1);
RWStructuredBuffer<float> uavF1 : register(u2);
RWStructuredBuffer<float> uavF1B : register(u3);
RWStructuredBuffer<ChromaTileNoiseGpu> uavTiles : register(u4);
RWStructuredBuffer<ChromaNoiseProfileGpu> uavProfile : register(u5);

float cdWeight(int k) { return cWeights[uint(k) >> 2][uint(k) & 3u]; }

int cdReflect101(int index, int length) {
    if (length <= 1) return 0;
    int period = 2 * (length - 1);
    index %= period;
    if (index < 0) index += period;
    return index < length ? index : (period - index);
}
int cdReflect100(int index, int length) {
    if (length <= 1) return 0;
    int period = 2 * length;
    index %= period;
    if (index < 0) index += period;
    return index < length ? index : (period - index - 1);
}
float cdSrgbDecode(float c) {
    float a = abs(c);
    float lin = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
    return c < 0.0 ? -lin : lin;
}
float cdSrgbEncode(float x) {
    float a = abs(x);
    float enc = a <= 0.0031308 ? a * 12.92 : (1.055 * pow(a, 1.0 / 2.4) - 0.055);
    return x < 0.0 ? -enc : enc;
}

float3 cdTargetToSrgbLin(float r, float g, float b, uint targetGamut) {
    if (targetGamut == 1u) {
        return float3(
            1.224740028 * r - 0.224908710 * g + 0.000168768 * b,
            -0.042057820 * r + 1.042100787 * g - 0.000043081 * b,
            -0.019642184 * r - 0.078656398 * g + 1.098298669 * b);
    }
    if (targetGamut == 2u) {
        return float3(
            1.398283362 * r - 0.398283184 * g,
            g,
            -0.042938285 * g + 1.042938232 * b);
    }
    if (targetGamut == 3u) {
        return float3(
            2.034076452 * r - 0.727334321 * g - 0.306741774 * b,
            -0.228813529 * r + 1.231730223 * g - 0.002916921 * b,
            -0.008569776 * r - 0.153286621 * g + 1.161856651 * b);
    }
    return float3(r, g, b);
}

float3 cdSrgbLinToTarget(float r, float g, float b, uint targetGamut) {
    if (targetGamut == 1u) {
        return float3(
            0.822594106 * r + 0.177525222 * g - 0.000119479 * b,
            0.033199582 * r + 0.966767907 * g + 0.000032819 * b,
            0.017089067 * r + 0.072411507 * g + 0.910499394 * b);
    }
    if (targetGamut == 2u) {
        return float3(
            0.715162575 * r + 0.284837186 * g,
            g,
            0.041170489 * g + 0.958829522 * b);
    }
    if (targetGamut == 3u) {
        return float3(
            0.529345930 * r + 0.330072820 * g + 0.140581265 * b,
            0.098374397 * r + 0.873461008 * g + 0.028164698 * b,
            0.016883194 * r + 0.117672488 * g + 0.865444303 * b);
    }
    return float3(r, g, b);
}

[numthreads(128, 1, 1)]
void chromaRgbToLab(uint3 id : SV_DispatchThreadID) {
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    uint chGamut = cPad0 & 0xFFu;
    bool chUnbounded = (cPad0 & 0x100u) != 0u;
    float3 p = srvRgb[gid];
    if (!chUnbounded && chGamut == 0u) {
        p = clamp(p, 0.0, 1.0);
    }
    float r = cdSrgbDecode(p.x);
    float g = cdSrgbDecode(p.y);
    float b = cdSrgbDecode(p.z);
    float3 sl = cdTargetToSrgbLin(r, g, b, chGamut);
    float X = (0.412453 * sl.x + 0.357580 * sl.y + 0.180423 * sl.z) * (1.0 / 0.950456);
    float Y = (0.212671 * sl.x + 0.715160 * sl.y + 0.072169 * sl.z);
    float Z = (0.019334 * sl.x + 0.119193 * sl.y + 0.950227 * sl.z) * (1.0 / 1.088754);
    float fX = X > 0.008856 ? pow(X, 1.0 / 3.0) : (7.787 * X + 16.0 / 116.0);
    float fY = Y > 0.008856 ? pow(Y, 1.0 / 3.0) : (7.787 * Y + 16.0 / 116.0);
    float fZ = Z > 0.008856 ? pow(Z, 1.0 / 3.0) : (7.787 * Z + 16.0 / 116.0);
    float L = Y > 0.008856 ? (116.0 * fY - 16.0) : (903.3 * Y);
    float A = 500.0 * (fX - fY);
    float B = 200.0 * (fY - fZ);
    uavRgb[gid] = float3(L, A, B);
}

[numthreads(128, 1, 1)]
void chromaLabToRgb(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    float li = srvRgb[gid].x;
    float2 ch = srvAb[gid];
    float ai = ch.x;
    float bi = ch.y;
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
    float r = 3.240479 * x - 1.53715 * y - 0.498535 * z;
    float g = -0.969256 * x + 1.875991 * y + 0.041556 * z;
    float b = 0.055648 * x - 0.204043 * y + 1.057311 * z;
    uint chGamut = cPad0 & 0xFFu;
    bool chUnbounded = (cPad0 & 0x100u) != 0u;
    float3 tgt = cdSrgbLinToTarget(r, g, b, chGamut);
    if (!chUnbounded && chGamut == 0u) {
        tgt = clamp(tgt, 0.0, 1.0);
    }
    uavRgb[gid] = float3(cdSrgbEncode(tgt.x), cdSrgbEncode(tgt.y), cdSrgbEncode(tgt.z));
}

groupshared float gsSharedVals[4096];

void tgBitonicSort4096(uint count, uint tid, uint threads) {
    uint n = 1u;
    while (n < count) n <<= 1u;
    for (uint i = tid + count; i < n; i += threads) {
        gsSharedVals[i] = 3.402823466e+38;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = 2u; k <= n; k <<= 1u) {
        for (uint j = k >> 1u; j > 0u; j >>= 1u) {
            for (uint ii = tid; ii < n; ii += threads) {
                uint ixj = ii ^ j;
                if (ixj > ii) {
                    bool asc = ((ii & k) == 0u);
                    float a = gsSharedVals[ii];
                    float b = gsSharedVals[ixj];
                    if ((asc && a > b) || (!asc && a < b)) {
                        gsSharedVals[ii] = b;
                        gsSharedVals[ixj] = a;
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
}
float tgQuantile(uint count, float fraction) {
    if (count == 0u) return 0.0;
    float pos = float(count - 1u) * fraction;
    uint lower = uint(pos);
    float a = gsSharedVals[lower];
    if (lower + 1u >= count) return a;
    float b = gsSharedVals[lower + 1u];
    return a + (b - a) * (pos - float(lower));
}
float tgMad(uint count, uint tid, uint threads) {
    if (count == 0u) return 0.0;
    tgBitonicSort4096(count, tid, threads);
    float center = tgQuantile(count, 0.5);
    GroupMemoryBarrierWithGroupSync();
    for (uint i = tid; i < count; i += threads) {
        gsSharedVals[i] = abs(gsSharedVals[i] - center);
    }
    GroupMemoryBarrierWithGroupSync();
    tgBitonicSort4096(count, tid, threads);
    float res = tgQuantile(count, 0.5) / 0.67448975;
    GroupMemoryBarrierWithGroupSync();
    return res;
}
)hlsl") + R"hlsl(
[numthreads(256, 1, 1)]
void chromaEstimatePatch(uint3 groupVec : SV_GroupID, uint3 tidVec : SV_GroupThreadID) {
    uint groupId = groupVec.x;
    uint tid = tidVec.x;
    uint threads = 256u;
    if (groupId >= cPatchCount) return;
    ChromaTileNoiseGpu zeroTile;
    zeroTile.sigma0 = 0.0; zeroTile.sigma1 = 0.0; zeroTile.sigma2 = 0.0;
    zeroTile.lightness = 0.0; zeroTile.powerSigma = 0.0; zeroTile.valid = 0u;

    uint tx = groupId % cPatchCols;
    uint ty = groupId / cPatchCols;
    uint px0 = cPatchCols == 1u ? 0u : uint(float(tx) * float(max(0, int(cWidth) - 64)) / float(cPatchCols - 1u));
    uint py0 = cPatchRows == 1u ? 0u : uint(float(ty) * float(max(0, int(cHeight) - 64)) / float(cPatchRows - 1u));
    uint pw = min(64u, cWidth - px0);
    uint ph = min(64u, cHeight - py0);
    if (pw < 16u || ph < 16u) {
        if (tid == 0u) uavTiles[groupId] = zeroTile;
        return;
    }

    uint pBase = groupId * (4096u * 9u);
    uint pL = pBase;
    uint pA = pBase + 4096u;
    uint pB = pBase + 8192u;
    uint rA = pBase + 12288u;
    uint rB = pBase + 16384u;
    uint dRe = pBase + 20480u;
    uint dIm = pBase + 24576u;
    uint sm0 = pBase + 28672u;
    uint sm1 = pBase + 32768u;

    uint nPix = pw * ph;
    for (uint i = tid; i < nPix; i += threads) {
        uint lx = i % pw;
        uint ly = i / pw;
        float3 v = srvRgb[(py0 + ly) * cWidth + (px0 + lx)];
        uavF1[pL + i] = v.x;
        uavF1[pA + i] = v.y;
        uavF1[pB + i] = v.z;
    }
    AllMemoryBarrierWithGroupSync();

    const int dxArr[4] = {1, 0, 1, -1};
    const int dyArr[4] = {0, 1, 1, 1};
    float sig[3] = {1e30, 1e30, 1e30};
    uint diffCount = (pw - 2u) * (ph - 2u);
    uint haarCols = pw / 2u;
    uint haarRows = ph / 2u;
    uint haarCount = haarCols * haarRows;
    float invSqrt6 = 1.0 / sqrt(6.0);

    for (int ch = 0; ch < 3; ++ch) {
        uint chBase = (ch == 0) ? pL : ((ch == 1) ? pA : pB);
        for (int d = 0; d < 4; ++d) {
            int ddx = dxArr[d];
            int ddy = dyArr[d];
            for (uint ii = tid; ii < diffCount; ii += threads) {
                int lx = 1 + int(ii % (pw - 2u));
                int ly = 1 + int(ii / (pw - 2u));
                float vm = uavF1[chBase + uint(ly - ddy) * pw + uint(lx - ddx)];
                float vc = uavF1[chBase + uint(ly) * pw + uint(lx)];
                float vp = uavF1[chBase + uint(ly + ddy) * pw + uint(lx + ddx)];
                gsSharedVals[ii] = (vm - 2.0 * vc + vp) * invSqrt6;
            }
            GroupMemoryBarrierWithGroupSync();
            sig[ch] = min(sig[ch], tgMad(diffCount, tid, threads));
        }
        for (uint ih = tid; ih < haarCount; ih += threads) {
            uint lx = (ih % haarCols) * 2u;
            uint ly = (ih / haarCols) * 2u;
            float v00 = uavF1[chBase + ly * pw + lx];
            float v10 = uavF1[chBase + (ly + 1u) * pw + lx];
            float v01 = uavF1[chBase + ly * pw + lx + 1u];
            float v11 = uavF1[chBase + (ly + 1u) * pw + lx + 1u];
            gsSharedVals[ih] = (v00 - v10 - v01 + v11) * 0.5;
        }
        GroupMemoryBarrierWithGroupSync();
        sig[ch] = min(sig[ch], tgMad(haarCount, tid, threads));
    }

    for (uint ir = tid; ir < nPix; ir += threads) {
        int lx = int(ir % pw);
        int ly = int(ir / pw);
        float2 sum = float2(0.0, 0.0);
        for (int dy = -2; dy <= 2; ++dy) {
            int sy = cdReflect101(ly + dy, int(ph));
            uint rowBase = uint(sy) * pw;
            for (int dx = -2; dx <= 2; ++dx) {
                int sx = cdReflect101(lx + dx, int(pw));
                uint idx = rowBase + uint(sx);
                sum += float2(uavF1[pA + idx], uavF1[pB + idx]);
            }
        }
        float2 avg = sum * (1.0 / 25.0);
        uavF1[rA + ir] = uavF1[pA + ir] - avg.x;
        uavF1[rB + ir] = uavF1[pB + ir] - avg.y;
    }
    AllMemoryBarrierWithGroupSync();

    uint halfCols = pw / 2u + 1u;
    uint specSize = ph * halfCols;
    for (uint iz = tid; iz < specSize; iz += threads) gsSharedVals[iz] = 0.0;
    GroupMemoryBarrierWithGroupSync();

    for (int chD = 0; chD < 2; ++chD) {
        uint srcR = (chD == 0) ? rA : rB;
        uint rowTasks = ph * halfCols;
        for (uint idf = tid; idf < rowTasks; idf += threads) {
            uint ly = idf / halfCols;
            uint kx = idf % halfCols;
            float wy = 0.5 - 0.5 * cos(2.0 * 3.14159265 * float(ly) / float(ph - 1u));
            float2 acc = float2(0.0, 0.0);
            for (uint lx = 0u; lx < pw; ++lx) {
                float wx = 0.5 - 0.5 * cos(2.0 * 3.14159265 * float(lx) / float(pw - 1u));
                float val = (wy * wx) * uavF1[srcR + ly * pw + lx];
                float ang = -2.0 * 3.14159265 * float(kx * lx) / float(pw);
                acc += float2(val * cos(ang), val * sin(ang));
            }
            uavF1[dRe + idf] = acc.x;
            uavF1[dIm + idf] = acc.y;
        }
        AllMemoryBarrierWithGroupSync();
        for (uint is = tid; is < specSize; is += threads) {
            uint ky = is / halfCols;
            uint kx = is % halfCols;
            float2 acc = float2(0.0, 0.0);
            for (uint ly = 0u; ly < ph; ++ly) {
                float2 v = float2(uavF1[dRe + ly * halfCols + kx], uavF1[dIm + ly * halfCols + kx]);
                float ang = -2.0 * 3.14159265 * float(ky * ly) / float(ph);
                float cs = cos(ang);
                float sn = sin(ang);
                acc += float2(v.x * cs - v.y * sn, v.x * sn + v.y * cs);
            }
            gsSharedVals[is] += dot(acc, acc);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    float totalPow = 0.0;
    for (uint j = 0u; j < specSize; ++j) totalPow += gsSharedVals[j];
    GroupMemoryBarrierWithGroupSync();
    tgBitonicSort4096(specSize, tid, threads);
    uint peakCount = max(1u, specSize / 100u);
    float peakPow = 0.0;
    for (uint jp = specSize - peakCount; jp < specSize; ++jp) peakPow += gsSharedVals[jp];
    GroupMemoryBarrierWithGroupSync();
    bool validPatch = (peakPow / max(totalPow, 1e-12) <= 0.35);

    const float gw[13] = {
        0.13298076, 0.12579441, 0.10648267, 0.08065691, 0.05467002, 0.03315905, 0.01799699,
        0.00874063, 0.00379866, 0.00147728, 0.00051409, 0.00016009, 0.00004461
    };
    uint gradCount = (pw - 1u) * (ph - 1u);
    for (int chF = 0; chF < 3; ++chF) {
        uint chBase = (chF == 0) ? pL : ((chF == 1) ? pA : pB);
        for (uint ig = tid; ig < nPix; ig += threads) {
            int lx = int(ig % pw);
            int ly = int(ig / pw);
            uint rowBase = uint(ly) * pw;
            float sum = gw[0] * uavF1[chBase + rowBase + uint(lx)];
            for (int k = 1; k <= 12; ++k) {
                sum += gw[k] * (uavF1[chBase + rowBase + uint(cdReflect101(lx - k, int(pw)))] +
                                uavF1[chBase + rowBase + uint(cdReflect101(lx + k, int(pw)))]);
            }
            uavF1[sm0 + ig] = sum;
        }
        AllMemoryBarrierWithGroupSync();
        for (uint iv = tid; iv < nPix; iv += threads) {
            int lx = int(iv % pw);
            int ly = int(iv / pw);
            float sum = gw[0] * uavF1[sm0 + uint(ly) * pw + uint(lx)];
            for (int k = 1; k <= 12; ++k) {
                sum += gw[k] * (uavF1[sm0 + uint(cdReflect101(ly - k, int(ph))) * pw + uint(lx)] +
                                uavF1[sm0 + uint(cdReflect101(ly + k, int(ph))) * pw + uint(lx)]);
            }
            uavF1[sm1 + iv] = sum;
        }
        AllMemoryBarrierWithGroupSync();
        for (uint igr = tid; igr < gradCount; igr += threads) {
            uint lx = 1u + (igr % (pw - 1u));
            uint ly = 1u + (igr / (pw - 1u));
            float val = uavF1[sm1 + ly * pw + lx];
            float gx = abs(val - uavF1[sm1 + ly * pw + (lx - 1u)]);
            float gy = abs(val - uavF1[sm1 + (ly - 1u) * pw + lx]);
            gsSharedVals[igr] = max(gx, gy);
        }
        GroupMemoryBarrierWithGroupSync();
        tgBitonicSort4096(gradCount, tid, threads);
        float q90 = tgQuantile(gradCount, 0.9);
        GroupMemoryBarrierWithGroupSync();
        if (q90 >= max(0.3, sig[chF] * 0.5)) validPatch = false;
    }
)hlsl" + R"hlsl(
    for (uint ia = tid; ia < nPix; ia += threads) gsSharedVals[ia] = uavF1[rA + ia];
    GroupMemoryBarrierWithGroupSync();
    float mA = tgMad(nPix, tid, threads);
    for (uint ib = tid; ib < nPix; ib += threads) gsSharedVals[ib] = uavF1[rB + ib];
    GroupMemoryBarrierWithGroupSync();
    float mB = tgMad(nPix, tid, threads);
    float powerSigma = sqrt((mA * mA + mB * mB) / (2.0 * 0.96));
    if (tid == 0u) {
        if (!validPatch) {
            uavTiles[groupId] = zeroTile;
        } else {
            float lSum = 0.0;
            for (uint il = 0u; il < nPix; ++il) lSum += uavF1[pL + il];
            ChromaTileNoiseGpu okTile;
            okTile.sigma0 = sig[0]; okTile.sigma1 = sig[1]; okTile.sigma2 = sig[2];
            okTile.lightness = lSum / float(nPix);
            okTile.powerSigma = powerSigma;
            okTile.valid = 1u;
            uavTiles[groupId] = okTile;
        }
    }
}

groupshared ChromaTileNoiseGpu gsValidTiles[144];
groupshared float gsSortBuf[4][144]; // [0]=powers/gLights, [1]=aVals/gPowers, [2]=bVals/gSigA, [3]=gSigB
groupshared float gsSpreadA[144];
groupshared float gsSpreadB[144];
groupshared float gsLevelLights[8];
groupshared float gsLevelSigmas[8];

void sortGroupRow(uint row, int count) {
    for (int i = 1; i < count; ++i) {
        float key = gsSortBuf[row][i];
        int j = i - 1;
        while (j >= 0 && gsSortBuf[row][j] > key) {
            gsSortBuf[row][j + 1] = gsSortBuf[row][j];
            --j;
        }
        gsSortBuf[row][j + 1] = key;
    }
}
void sortSpreadRow(bool isB, int count) {
    for (int i = 1; i < count; ++i) {
        float key = isB ? gsSpreadB[i] : gsSpreadA[i];
        int j = i - 1;
        while (j >= 0) {
            float prev = isB ? gsSpreadB[j] : gsSpreadA[j];
            if (prev <= key) break;
            if (isB) gsSpreadB[j + 1] = prev; else gsSpreadA[j + 1] = prev;
            --j;
        }
        if (isB) gsSpreadB[j + 1] = key; else gsSpreadA[j + 1] = key;
    }
}
float quantileGroupRow(uint row, int count, float frac) {
    if (count <= 0) return 0.0;
    float pos = float(count - 1) * frac;
    int lo = int(pos);
    float a = gsSortBuf[row][lo];
    if (lo + 1 >= count) return a;
    return a + (gsSortBuf[row][lo + 1] - a) * (pos - float(lo));
}
float quantileSpreadRow(bool isB, int count, float frac) {
    if (count <= 0) return 0.0;
    float pos = float(count - 1) * frac;
    int lo = int(pos);
    float a = isB ? gsSpreadB[lo] : gsSpreadA[lo];
    if (lo + 1 >= count) return a;
    float b = isB ? gsSpreadB[lo + 1] : gsSpreadA[lo + 1];
    return a + (b - a) * (pos - float(lo));
}

[numthreads(1, 1, 1)]
void chromaBuildProfile(uint3 tidVec : SV_GroupThreadID) {
    if (tidVec.x != 0u) return;
    ChromaNoiseProfileGpu prof;
    prof.tiles = 0u;
    prof.confidence = 0.0;
    prof.sigma = 0.0;
    prof.levelCount = 0u;
    [unroll] for (int zi = 0; zi < 8; ++zi) {
        prof.levelLights[zi] = 0.0;
        prof.levelSigmas[zi] = 0.0;
        gsLevelLights[zi] = 0.0;
        gsLevelSigmas[zi] = 0.0;
    }

    uint total = 0u;
    for (uint py = 0u; py < cPatchRows; ++py) {
        uint py0 = cPatchRows == 1u ? 0u : uint(float(py) * float(max(0, int(cHeight) - 64)) / float(cPatchRows - 1u));
        uint ph = min(64u, cHeight - py0);
        for (uint px = 0u; px < cPatchCols; ++px) {
            uint px0 = cPatchCols == 1u ? 0u : uint(float(px) * float(max(0, int(cWidth) - 64)) / float(cPatchCols - 1u));
            uint pw = min(64u, cWidth - px0);
            if (pw >= 16u && ph >= 16u) ++total;
        }
    }
    int n = 0;
    for (uint i = 0u; i < cPatchCount && i < 144u; ++i) {
        if (srvTiles[i].valid != 0u) gsValidTiles[n++] = srvTiles[i];
    }
    prof.tiles = uint(n);
    if (n < 8 || float(n) < float(total) * 0.05) {
        uavProfile[0] = prof;
        return;
    }

    for (int i1 = 0; i1 < n; ++i1) {
        gsSortBuf[0][i1] = gsValidTiles[i1].powerSigma;
        gsSortBuf[1][i1] = gsValidTiles[i1].sigma1;
        gsSortBuf[2][i1] = gsValidTiles[i1].sigma2;
    }
    sortGroupRow(0u, n);
    sortGroupRow(1u, n);
    sortGroupRow(2u, n);
    prof.sigma = quantileGroupRow(0u, n, 0.5);
    float medianA = quantileGroupRow(1u, n, 0.5);
    float medianB = quantileGroupRow(2u, n, 0.5);
    if (sqrt((medianA * medianA + medianB * medianB) * 0.5) <= 0.15) {
        uavProfile[0] = prof;
        return;
    }

    int sCount = 0;
    int lvlCount = 0;
    for (int grp = -1; grp <= 6; ++grp) {
        int gn = 0;
        for (int ig = 0; ig < n; ++ig) {
            int bucket = int(gsValidTiles[ig].lightness / 20.0);
            if (bucket == grp) {
                gsSortBuf[0][gn] = gsValidTiles[ig].lightness;
                gsSortBuf[1][gn] = gsValidTiles[ig].powerSigma;
                gsSortBuf[2][gn] = gsValidTiles[ig].sigma1;
                gsSortBuf[3][gn] = gsValidTiles[ig].sigma2;
                ++gn;
            }
        }
        if (gn < 3) continue;
        sortGroupRow(0u, gn);
        sortGroupRow(1u, gn);
        if (lvlCount < 8) {
            gsLevelLights[lvlCount] = quantileGroupRow(0u, gn, 0.5);
            gsLevelSigmas[lvlCount] = quantileGroupRow(1u, gn, 0.5);
            ++lvlCount;
        }
        sortGroupRow(2u, gn);
        float cA = quantileGroupRow(2u, gn, 0.5);
        for (int jA = 0; jA < gn; ++jA) gsSortBuf[2][jA] = abs(gsSortBuf[2][jA] - cA);
        sortGroupRow(2u, gn);
        gsSpreadA[sCount] = quantileGroupRow(2u, gn, 0.5) / max(cA, 0.15);

        sortGroupRow(3u, gn);
        float cB = quantileGroupRow(3u, gn, 0.5);
        for (int jB = 0; jB < gn; ++jB) gsSortBuf[3][jB] = abs(gsSortBuf[3][jB] - cB);
        sortGroupRow(3u, gn);
        gsSpreadB[sCount] = quantileGroupRow(3u, gn, 0.5) / max(cB, 0.15);
        ++sCount;
    }
    prof.levelCount = uint(lvlCount);
    if (sCount == 0) {
        for (int i2 = 0; i2 < n; ++i2) {
            gsSortBuf[1][i2] = abs(gsValidTiles[i2].sigma1 - medianA);
            gsSortBuf[2][i2] = abs(gsValidTiles[i2].sigma2 - medianB);
        }
        sortGroupRow(1u, n);
        sortGroupRow(2u, n);
        gsSpreadA[0] = quantileGroupRow(1u, n, 0.5) / max(medianA, 0.15);
        gsSpreadB[0] = quantileGroupRow(2u, n, 0.5) / max(medianB, 0.15);
        sCount = 1;
    }
    sortSpreadRow(false, sCount);
    sortSpreadRow(true, sCount);
    float conf = clamp(1.0 - max(quantileSpreadRow(false, sCount, 0.5),
                                 quantileSpreadRow(true, sCount, 0.5)), 0.0, 1.0);
    prof.confidence = conf < 0.25 ? 0.0 : conf;
    [unroll] for (int zc = 0; zc < 8; ++zc) {
        prof.levelLights[zc] = gsLevelLights[zc];
        prof.levelSigmas[zc] = gsLevelSigmas[zc];
    }
    uavProfile[0] = prof;
}

[numthreads(128, 1, 1)]
void chromaExtractAndBlurGuideH(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    int x = int(gid % cWidth);
    int y = int(gid / cWidth);
    uavAb[gid] = srvRgb[gid].yz;
    uint rowBase = uint(y) * cWidth;
    float3 sum = cdWeight(0) * srvRgb[rowBase + uint(x)];
    for (int k = 1; k <= int(cRadius); ++k) {
        float3 left = srvRgb[rowBase + uint(cdReflect101(x - k, int(cWidth)))];
        float3 right = srvRgb[rowBase + uint(cdReflect101(x + k, int(cWidth)))];
        sum += cdWeight(k) * (left + right);
    }
    uavRgb[gid] = sum;
}

[numthreads(128, 1, 1)]
void chromaBlurGuideH(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    int x = int(gid % cWidth);
    int y = int(gid / cWidth);
    uint rowBase = uint(y) * cWidth;
    float3 sum = cdWeight(0) * srvRgb[rowBase + uint(x)];
    for (int k = 1; k <= int(cRadius); ++k) {
        float3 left = srvRgb[rowBase + uint(cdReflect101(x - k, int(cWidth)))];
        float3 right = srvRgb[rowBase + uint(cdReflect101(x + k, int(cWidth)))];
        sum += cdWeight(k) * (left + right);
    }
    uavRgb[gid] = sum;
}

[numthreads(128, 1, 1)]
void chromaBlurGuideV(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    int x = int(gid % cWidth);
    int y = int(gid / cWidth);
    float3 sum = cdWeight(0) * srvRgb[uint(y) * cWidth + uint(x)];
    for (int k = 1; k <= int(cRadius); ++k) {
        float3 top = srvRgb[uint(cdReflect101(y - k, int(cHeight))) * cWidth + uint(x)];
        float3 bot = srvRgb[uint(cdReflect101(y + k, int(cHeight))) * cWidth + uint(x)];
        sum += cdWeight(k) * (top + bot);
    }
    uavRgb[gid] = sum;
}
)hlsl" + R"hlsl(
[numthreads(128, 1, 1)]
void chromaGuideProducts(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cBufWidth * cBufHeight;
    if (gid >= count) return;
    uint x = gid % cBufWidth;
    uint y = cSrcOffsetY + gid / cBufWidth;
    uint srcIdx = y * cBufWidth + x;
    float3 g = srvRgb[srcIdx];
    float2 q = srvAb[srcIdx];
    uint dstBase = gid * 17u;
    uavF1[dstBase + 0u] = g.x * g.x; uavF1[dstBase + 1u] = g.x * g.y; uavF1[dstBase + 2u] = g.x * g.z;
    uavF1[dstBase + 3u] = g.y * g.y; uavF1[dstBase + 4u] = g.y * g.z; uavF1[dstBase + 5u] = g.z * g.z;
    uavF1[dstBase + 6u] = g.x; uavF1[dstBase + 7u] = g.y; uavF1[dstBase + 8u] = g.z;
    uavF1[dstBase + 9u] = q.x; uavF1[dstBase + 10u] = q.y;
    uavF1[dstBase + 11u] = g.x * q.x; uavF1[dstBase + 12u] = g.y * q.x; uavF1[dstBase + 13u] = g.z * q.x;
    uavF1[dstBase + 14u] = g.x * q.y; uavF1[dstBase + 15u] = g.y * q.y; uavF1[dstBase + 16u] = g.z * q.y;
}

[numthreads(128, 1, 1)]
void chromaGuideMeanRows(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cBufWidth * cBufHeight * cChannels;
    if (gid >= count) return;
    uint ch = gid % cChannels;
    uint pix = gid / cChannels;
    int x = int(pix % cBufWidth);
    int y = int(pix / cBufWidth);
    int r = int(cRadius);
    uint rowBase = uint(y) * cBufWidth * cChannels + ch;
    float sum = 0.0;
    for (int dx = -r; dx <= r; ++dx) {
        int sx = cdReflect100(x + dx, int(cBufWidth));
        sum += srvF1[rowBase + uint(sx) * cChannels];
    }
    uavF1[gid] = sum / float(2 * r + 1);
}

[numthreads(128, 1, 1)]
void chromaGuideMeanCols(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cBufWidth * cBufHeight * cChannels;
    if (gid >= count) return;
    uint ch = gid % cChannels;
    uint pix = gid / cChannels;
    int x = int(pix % cBufWidth);
    int y = int(pix / cBufWidth);
    int r = int(cRadius);
    float sum = 0.0;
    for (int dy = -r; dy <= r; ++dy) {
        int sy = cdReflect100(y + dy, int(cBufHeight));
        sum += srvF1[(uint(sy) * cBufWidth + uint(x)) * cChannels + ch];
    }
    uavF1[gid] = sum / float(2 * r + 1);
}

[numthreads(128, 1, 1)]
void chromaGuideCoefficients(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cBufWidth * cBufHeight;
    if (gid >= count) return;
    uint mBase = gid * 17u;
    float mx = srvF1[mBase + 6u], my = srvF1[mBase + 7u], mz = srvF1[mBase + 8u];
    float mp0 = srvF1[mBase + 9u], mp1 = srvF1[mBase + 10u];
    float sig = srvProfile[0].sigma;
    float scaleEps = cCoarse != 0u ? max(0.05, 4.0 * sig * sig) : max(0.05, 16.0 * sig * sig);
    float s00 = srvF1[mBase + 0u] - mx * mx + scaleEps;
    float s01 = srvF1[mBase + 1u] - mx * my;
    float s02 = srvF1[mBase + 2u] - mx * mz;
    float s11 = srvF1[mBase + 3u] - my * my + scaleEps;
    float s12 = srvF1[mBase + 4u] - my * mz;
    float s22 = srvF1[mBase + 5u] - mz * mz + scaleEps;

    float c00 = s11 * s22 - s12 * s12;
    float c01 = s02 * s12 - s01 * s22;
    float c02 = s01 * s12 - s02 * s11;
    float c11 = s00 * s22 - s02 * s02;
    float c12 = s01 * s02 - s00 * s12;
    float c22 = s00 * s11 - s01 * s01;
    float det = s00 * c00 + s01 * c01 + s02 * c02;
    float invDet = abs(det) > 1e-12 ? (1.0 / det) : 0.0;

    float cv0 = srvF1[mBase + 11u] - mx * mp0, cv1 = srvF1[mBase + 12u] - my * mp0, cv2 = srvF1[mBase + 13u] - mz * mp0;
    float a00 = (c00 * cv0 + c01 * cv1 + c02 * cv2) * invDet;
    float a01 = (c01 * cv0 + c11 * cv1 + c12 * cv2) * invDet;
    float a02 = (c02 * cv0 + c12 * cv1 + c22 * cv2) * invDet;
    float b0 = mp0 - (a00 * mx + a01 * my + a02 * mz);

    float cw0 = srvF1[mBase + 14u] - mx * mp1, cw1 = srvF1[mBase + 15u] - my * mp1, cw2 = srvF1[mBase + 16u] - mz * mp1;
    float a10 = (c00 * cw0 + c01 * cw1 + c02 * cw2) * invDet;
    float a11 = (c01 * cw0 + c11 * cw1 + c12 * cw2) * invDet;
    float a12 = (c02 * cw0 + c12 * cw1 + c22 * cw2) * invDet;
    float b1 = mp1 - (a10 * mx + a11 * my + a12 * mz);

    uint dBase = gid * 8u;
    uavF1[dBase + 0u] = a00; uavF1[dBase + 1u] = a01; uavF1[dBase + 2u] = a02; uavF1[dBase + 3u] = b0;
    uavF1[dBase + 4u] = a10; uavF1[dBase + 5u] = a11; uavF1[dBase + 6u] = a12; uavF1[dBase + 7u] = b1;
}

[numthreads(128, 1, 1)]
void chromaGuideReconstructDelta(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint outCount = cBufWidth * cTileRows;
    if (gid >= outCount) return;
    uint x = gid % cBufWidth;
    uint dstY = cTileOffsetY + gid / cBufWidth;
    uint localY = dstY - cSrcOffsetY;
    uint fullIdx = dstY * cBufWidth + x;
    uint abBase = (localY * cBufWidth + x) * 8u;
    float3 g = srvRgb[fullIdx];
    float2 filtered = float2(
        srvF1[abBase + 0u] * g.x + srvF1[abBase + 1u] * g.y + srvF1[abBase + 2u] * g.z + srvF1[abBase + 3u],
        srvF1[abBase + 4u] * g.x + srvF1[abBase + 5u] * g.y + srvF1[abBase + 6u] * g.z + srvF1[abBase + 7u]
    );
    uavAb[fullIdx] = filtered - srvAb[fullIdx];
}

[numthreads(128, 1, 1)]
void chromaGaussBlur2H(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    int x = int(gid % cWidth);
    int y = int(gid / cWidth);
    uint rowBase = uint(y) * cWidth;
    float2 sum = cdWeight(0) * srvAb[rowBase + uint(x)];
    for (int k = 1; k <= int(cRadius); ++k) {
        sum += cdWeight(k) * (srvAb[rowBase + uint(cdReflect101(x - k, int(cWidth)))] +
                              srvAb[rowBase + uint(cdReflect101(x + k, int(cWidth)))]);
    }
    uavAb[gid] = sum;
}

[numthreads(128, 1, 1)]
void chromaGaussBlur2VSub(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    int x = int(gid % cWidth);
    int y = int(gid / cWidth);
    float2 sum = cdWeight(0) * srvAb[uint(y) * cWidth + uint(x)];
    for (int k = 1; k <= int(cRadius); ++k) {
        sum += cdWeight(k) * (srvAb[uint(cdReflect101(y - k, int(cHeight))) * cWidth + uint(x)] +
                              srvAb[uint(cdReflect101(y + k, int(cHeight))) * cWidth + uint(x)]);
    }
    uavAb[gid] -= sum;
}
)hlsl" + R"hlsl(
[numthreads(128, 1, 1)]
void chromaHighPassPowerAndSmoothLH(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    int x = int(gid % cWidth);
    int y = int(gid / cWidth);
    float2 sumAb = float2(0.0, 0.0);
    for (int dy = -2; dy <= 2; ++dy) {
        uint rowBase = uint(cdReflect101(y + dy, int(cHeight))) * cWidth;
        for (int dx = -2; dx <= 2; ++dx) sumAb += srvAb[rowBase + uint(cdReflect101(x + dx, int(cWidth)))];
    }
    float2 high = srvAb[gid] - sumAb * (1.0 / 25.0);
    uavF1[gid] = 0.5 * dot(high, high);

    uint rowBaseL = uint(y) * cWidth;
    float lSum = cdWeight(0) * srvRgb[rowBaseL + uint(x)].x;
    for (int k = 1; k <= int(cRadius); ++k) {
        float lL = srvRgb[rowBaseL + uint(cdReflect101(x - k, int(cWidth)))].x;
        float lR = srvRgb[rowBaseL + uint(cdReflect101(x + k, int(cWidth)))].x;
        lSum += cdWeight(k) * (lL + lR);
    }
    uavF1B[gid] = lSum;
}

float cdLocalSigma(float lightness) {
    uint lc = srvProfile[0].levelCount;
    if (lc == 0u) return srvProfile[0].sigma;
    if (lightness <= srvProfile[0].levelLights[0]) return srvProfile[0].levelSigmas[0];
    for (uint i = 1u; i < lc; ++i) {
        if (lightness < srvProfile[0].levelLights[i]) {
            float mixV = (lightness - srvProfile[0].levelLights[i - 1u]) /
                (srvProfile[0].levelLights[i] - srvProfile[0].levelLights[i - 1u]);
            return srvProfile[0].levelSigmas[i - 1u] +
                (srvProfile[0].levelSigmas[i] - srvProfile[0].levelSigmas[i - 1u]) * mixV;
        }
    }
    return srvProfile[0].levelSigmas[lc - 1u];
}

[numthreads(128, 1, 1)]
void chromaApplyFineUpdate(uint3 id : SV_DispatchThreadID) {
    float conf = srvProfile[0].confidence;
    if (conf <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    int x = int(gid % cWidth);
    int y = int(gid / cWidth);
    float pSum = 0.0;
    for (int dy = -2; dy <= 2; ++dy) {
        uint rowBase = uint(cdReflect101(y + dy, int(cHeight))) * cWidth;
        for (int dx = -2; dx <= 2; ++dx) pSum += srvF1[rowBase + uint(cdReflect101(x + dx, int(cWidth)))];
    }
    float pwr = pSum * (1.0 / 25.0);
    float smoothL = cdWeight(0) * srvF1B[uint(y) * cWidth + uint(x)];
    for (int k = 1; k <= int(cRadius); ++k) {
        smoothL += cdWeight(k) * (
            srvF1B[uint(cdReflect101(y - k, int(cHeight))) * cWidth + uint(x)] +
            srvF1B[uint(cdReflect101(y + k, int(cHeight))) * cWidth + uint(x)]
        );
    }
    float sigma = cdLocalSigma(smoothL);
    float variance = max(0.0001, sigma * sigma * 0.96);
    float protect = clamp((pwr - 1.5 * variance) / (2.0 * variance), 0.0, 1.0);
    uavAb[gid] += srvAb[gid] * (conf * (1.0 - protect));
}

[numthreads(128, 1, 1)]
void chromaCoarseDownsampleArea(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cBufWidth * cBufHeight;
    if (gid >= count) return;
    uint x = gid % cBufWidth;
    uint y = gid / cBufWidth;
    float scaleX = float(cWidth) / float(cBufWidth);
    float scaleY = float(cHeight) / float(cBufHeight);
    float left = float(x) * scaleX;
    float right = float(x + 1u) * scaleX;
    float top = float(y) * scaleY;
    float bottom = float(y + 1u) * scaleY;
    int sy0 = int(floor(top));
    int sy1 = min(int(cHeight), int(ceil(bottom)));
    int sx0 = int(floor(left));
    int sx1 = min(int(cWidth), int(ceil(right)));
    float3 accLab = float3(0.0, 0.0, 0.0);
    float2 accAb = float2(0.0, 0.0);
    for (int sy = sy0; sy < sy1; ++sy) {
        float wy = (min(bottom, float(sy + 1)) - max(top, float(sy))) / scaleY;
        float3 rowLab = float3(0.0, 0.0, 0.0);
        float2 rowAb = float2(0.0, 0.0);
        for (int sx = sx0; sx < sx1; ++sx) {
            float wx = (min(right, float(sx + 1)) - max(left, float(sx))) / scaleX;
            uint fullIdx = uint(sy) * cWidth + uint(sx);
            rowLab += srvRgb[fullIdx] * wx;
            rowAb += srvAb[fullIdx] * wx;
        }
        accLab += rowLab * wy;
        accAb += rowAb * wy;
    }
    uavRgb[gid] = accLab;
    uavAb[gid] = accAb;
}

[numthreads(128, 1, 1)]
void chromaCoarseUpsampleAdd(uint3 id : SV_DispatchThreadID) {
    if (srvProfile[0].confidence <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    uint x = gid % cWidth;
    uint y = gid / cWidth;
    float posX = (float(x) + 0.5) * float(cBufWidth) / float(cWidth) - 0.5;
    float posY = (float(y) + 0.5) * float(cBufHeight) / float(cHeight) - 0.5;
    int x0 = int(floor(posX));
    float tx = posX - float(x0);
    if (x0 < 0) { x0 = 0; tx = 0.0; }
    if (x0 >= int(cBufWidth) - 1) { x0 = int(cBufWidth) - 1; tx = 0.0; }
    int x1 = min(int(cBufWidth) - 1, x0 + 1);
    int y0 = int(floor(posY));
    float ty = posY - float(y0);
    if (y0 < 0) { y0 = 0; ty = 0.0; }
    if (y0 >= int(cBufHeight) - 1) { y0 = int(cBufHeight) - 1; ty = 0.0; }
    int y1 = min(int(cBufHeight) - 1, y0 + 1);
    float2 top = srvAb[uint(y0) * cBufWidth + uint(x0)] * (1.0 - tx) +
                 srvAb[uint(y0) * cBufWidth + uint(x1)] * tx;
    float2 bot = srvAb[uint(y1) * cBufWidth + uint(x0)] * (1.0 - tx) +
                 srvAb[uint(y1) * cBufWidth + uint(x1)] * tx;
    uavAb[gid] += top * (1.0 - ty) + bot * ty;
}

[numthreads(128, 1, 1)]
void chromaCoarseFinalize(uint3 id : SV_DispatchThreadID) {
    float conf = srvProfile[0].confidence;
    if (conf <= 0.0) return;
    uint gid = cBaseIndex + id.x;
    uint count = cWidth * cHeight;
    if (gid >= count) return;
    float2 base = uavAb[gid];
    float2 corr = srvAb[gid] - base;
    float norm = sqrt(dot(corr, corr));
    float limit = 0.5 * srvProfile[0].sigma * 0.35 * conf;
    uavAb[gid] = base + corr * min(1.0, limit / max(norm, 1e-8));
}
)hlsl";

struct alignas(16) D3DSpotHealGpuParams {
    uint32_t passKind = 0;      // 0 = full copy, 1 = bbox copy, 2 = bbox heal, 3 = full single-item heal
    uint32_t activeItemIdx = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bboxX0 = 0;
    uint32_t bboxY0 = 0;
    uint32_t bboxX1 = 0;
    uint32_t bboxY1 = 0;
};
static_assert(sizeof(D3DSpotHealGpuParams) == 32);

inline const std::string kD3DSpotHealShader = std::string(R"hlsl(
cbuffer SpotHealCb : register(b0) {
    uint shPassKind;
    uint shActiveItemIdx;
    uint shWidth;
    uint shHeight;
    uint shBboxX0;
    uint shBboxY0;
    uint shBboxX1;
    uint shBboxY1;
};
StructuredBuffer<float3> shSrc : register(t0);
StructuredBuffer<uint> shDesc : register(t1);
StructuredBuffer<float> shAux : register(t2);
RWStructuredBuffer<float3> shDst : register(u0);
)hlsl") + spotHealShaderBody(SpotHealShaderDialect::Hlsl) + R"hlsl(
[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (shPassKind == 0u) {
        if (id.x >= shWidth || id.y >= shHeight) return;
        uint idx = id.y * shWidth + id.x;
        shDst[idx] = shSrc[idx];
    } else if (shPassKind == 1u) {
        uint bw = (shBboxX1 > shBboxX0) ? (shBboxX1 - shBboxX0) : 0u;
        uint bh = (shBboxY1 > shBboxY0) ? (shBboxY1 - shBboxY0) : 0u;
        if (id.x >= bw || id.y >= bh) return;
        uint px = shBboxX0 + id.x;
        uint py = shBboxY0 + id.y;
        uint idx = py * shWidth + px;
        shDst[idx] = shSrc[idx];
    } else if (shPassKind == 3u) {
        if (id.x >= shWidth || id.y >= shHeight) return;
        uint idx = id.y * shWidth + id.x;
        if (id.x >= shBboxX0 && id.x < shBboxX1 && id.y >= shBboxY0 && id.y < shBboxY1) {
            shDst[idx] = shComputePixel(id.x, id.y, shActiveItemIdx);
        } else {
            shDst[idx] = shSrc[idx];
        }
    } else {
        uint bw = (shBboxX1 > shBboxX0) ? (shBboxX1 - shBboxX0) : 0u;
        uint bh = (shBboxY1 > shBboxY0) ? (shBboxY1 - shBboxY0) : 0u;
        if (id.x >= bw || id.y >= bh) return;
        uint px = shBboxX0 + id.x;
        uint py = shBboxY0 + id.y;
        uint idx = py * shWidth + px;
        shDst[idx] = shComputePixel(px, py, shActiveItemIdx);
    }
}
)hlsl";

struct alignas(16) D3DLocalMaskGpuParams {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t layerIndex = 0;
    uint32_t passMode = 0;
    uint32_t blurKind = 0;
    uint32_t blurRadius = 0;
    float blurSigma = 1.0f;
    uint32_t baseIndex = 0;
    uint32_t totalPoints = 0;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
    uint32_t pad2 = 0;
};
static_assert(sizeof(D3DLocalMaskGpuParams) == 48);

inline const std::string kD3DLocalMaskShader = std::string(R"hlsl(
cbuffer LocalMaskCb : register(b0) {
    uint lmWidth;
    uint lmHeight;
    uint lmLayerIndex;
    uint lmPassMode;
    uint lmBlurKind;
    uint lmBlurRadius;
    float lmBlurSigma;
    uint lmBaseIndex;
    uint lmTotalPoints;
    uint lmPad0;
    uint lmPad1;
    uint lmPad2;
};
StructuredBuffer<float3> lmSrc : register(t0);
StructuredBuffer<uint> lmDesc : register(t1);
StructuredBuffer<float3> lmAux : register(t2);
StructuredBuffer<float> lmPrefix : register(t3);
StructuredBuffer<float2> lmBasicField : register(t4);
StructuredBuffer<float> lmDehazeField : register(t5);
RWStructuredBuffer<float3> lmDst : register(u0);
RWStructuredBuffer<uint> lmDescRW : register(u1);
RWStructuredBuffer<float> lmPrefixRW : register(u2);

float3 lmLoadBufferPixel(StructuredBuffer<float3> buf, int x, int y, uint w, uint h) {
    uint cx = uint(clamp(x, 0, int(max(w, 1u)) - 1)), cy = uint(clamp(y, 0, int(max(h, 1u)) - 1));
    return buf[cy * w + cx];
}

#define LM_FN
#define LM_V2 float2
#define LM_V3 float3
#define LM_V4 float4
#define LM_V2C(x, y) float2((x), (y))
#define LM_V3C(x, y, z) float3((x), (y), (z))
#define LM_V4C(x, y, z, w) float4((x), (y), (z), (w))
#define LM_LERP(a, b, t) lerp((a), (b), (t))
#define LM_DESC_U(idx) lmDesc[(idx)]
#define LM_DESC_F(idx) asfloat(lmDesc[(idx)])
#define LM_CTX_DECL
#define LM_CTX_ARG
#define LM_SRC_LOAD(ix, iy) lmLoadBufferPixel(lmSrc, (ix), (iy), lmWidth, lmHeight)
#define LM_AUX_LOAD(ix, iy) lmLoadBufferPixel(lmAux, (ix), (iy), lmWidth, lmHeight)
#define LM_PREFIX_LOAD(idx) lmPrefix[(idx)]
#define LM_BASIC_FIELD_SI(idx) lmBasicField[(idx)]
#define LM_DEHAZE_FIELD_F(idx) lmDehazeField[(idx)]
#define LM_SAVED_WEIGHT_LOAD(idx) lmPrefix[(idx)]
)hlsl") + photoLocalMasksShaderBody(ShaderDialect::Hlsl) + R"hlsl(
#undef LM_SAVED_WEIGHT_LOAD
#undef LM_DEHAZE_FIELD_F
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
[numthreads(128, 1, 1)]
void localMasksExecute(uint3 id : SV_DispatchThreadID) {
    uint gid = lmBaseIndex + id.x;
    uint count = lmWidth * lmHeight;
    if (gid >= count) return;
    int x = int(gid % lmWidth), y = int(gid / lmWidth);
    float3 outCol = float3(0.0, 0.0, 0.0);
    if (lmPassMode == 2u) outCol = lmBlurHPixel(x, y, lmBlurKind, int(lmBlurRadius), lmBlurSigma);
    else if (lmPassMode == 3u) outCol = lmBlurVApplyPixel(x, y, lmLayerIndex, lmBlurKind, int(lmBlurRadius), lmBlurSigma);
    else if (lmPassMode == 4u) outCol = lmDenoise5x5Pixel(x, y, lmLayerIndex);
    else outCol = lmCombinedLayerPixel(x, y, lmWidth, lmHeight, lmLayerIndex, lmPassMode);
    if (lmPassMode == 9u) { lmPrefixRW[lmBlurRadius + gid] = outCol.x; return; }
    lmDst[gid] = outCol;
}
[numthreads(128, 1, 1)]
void localMasksSampleAnchors(uint3 id : SV_DispatchThreadID) {
    uint gid = lmBaseIndex + id.x;
    if (gid >= lmTotalPoints) return;
    uint pBase = lmDescRW[12u] + gid * 8u;
    float4 anc = lmSampleAnchorColor(asfloat(lmDescRW[pBase + 0u]), asfloat(lmDescRW[pBase + 1u]), lmWidth, lmHeight);
    lmDescRW[pBase + 2u] = asuint(anc.x); lmDescRW[pBase + 3u] = asuint(anc.y);
    lmDescRW[pBase + 4u] = asuint(anc.z); lmDescRW[pBase + 5u] = asuint(anc.w);
}
)hlsl" + d3d11BrushPrefixKernelSource();
// 共享表面呈现（vs/ps）与 8 位统计（cs），d3d11_photo.cpp 使用；放在头文件里让 d3d11_shader_tests 能冷编译它。
inline const char* kD3DSurfaceShaderSource = R"hlsl(
cbuffer SurfaceCb : register(b0) {
    uint surfWidth;
    uint surfHeight;
    uint surfIncludeClipping;
    uint surfDispatchGroupsX;
};
StructuredBuffer<float3> srcRgb : register(t0);
RWStructuredBuffer<uint> dstTotals : register(u0);
RWByteAddressBuffer dstClipping : register(u1);

uint surfaceQuantizeTpdfChannel(float value, uint x, uint y) {
    if (!(value > 0.0)) return 0u;
    if (value >= 1.0) return 255u;
    uint h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    float u1 = float(h & 0xFFFFu) * (1.0 / 65536.0);
    float u2 = float(h >> 16) * (1.0 / 65536.0);
    float dither = (u1 - u2) * 0.498;
    int q = int(value * 255.0 + dither + 0.5);
    return uint(clamp(q, 0, 255));
}

void surfaceVs(uint id : SV_VertexID, out float4 pos : SV_POSITION) {
    float2 uv = float2((id << 1) & 2u, id & 2u);
    pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 surfacePs(float4 pos : SV_POSITION) : SV_TARGET {
    uint x = min(uint(pos.x), surfWidth - 1u);
    uint y = min(uint(pos.y), surfHeight - 1u);
    float3 px = srcRgb[y * surfWidth + x];
    float r = float(surfaceQuantizeTpdfChannel(px.x, x, y)) / 255.0;
    float g = float(surfaceQuantizeTpdfChannel(px.y, x, y)) / 255.0;
    float b = float(surfaceQuantizeTpdfChannel(px.z, x, y)) / 255.0;
    return float4(r, g, b, 1.0);
}

groupshared uint gsTotals[770];

[numthreads(256, 1, 1)]
void surfaceStatsCs(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint tid = gtId.x;
    for (uint i = tid; i < 770u; i += 256u) {
        gsTotals[i] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint totalPixels = surfWidth * surfHeight;
    uint gid = (groupId.y * surfDispatchGroupsX + groupId.x) * 256u + tid;
    if (gid < totalPixels) {
        uint x = gid % surfWidth;
        uint y = gid / surfWidth;
        float3 px = srcRgb[gid];
        uint r = surfaceQuantizeTpdfChannel(px.x, x, y);
        uint g = surfaceQuantizeTpdfChannel(px.y, x, y);
        uint b = surfaceQuantizeTpdfChannel(px.z, x, y);
        uint dummy = 0u;
        InterlockedAdd(gsTotals[r], 1u, dummy);
        InterlockedAdd(gsTotals[256u + g], 1u, dummy);
        InterlockedAdd(gsTotals[512u + b], 1u, dummy);
        uint packedMask = 0u;
        if (r == 255u || g == 255u || b == 255u) {
            InterlockedAdd(gsTotals[769], 1u, dummy);
            packedMask = 255u | (160u << 24u);
        } else if (r == 0u && g == 0u && b == 0u) {
            InterlockedAdd(gsTotals[768], 1u, dummy);
            packedMask = (130u << 8u) | (255u << 16u) | (160u << 24u);
        }
        if (surfIncludeClipping != 0u) {
            dstClipping.Store(gid * 4u, packedMask);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint j = tid; j < 770u; j += 256u) {
        uint v = gsTotals[j];
        if (v != 0u) {
            uint dummy = 0u;
            InterlockedAdd(dstTotals[j], v, dummy);
        }
    }
}
)hlsl";
}
