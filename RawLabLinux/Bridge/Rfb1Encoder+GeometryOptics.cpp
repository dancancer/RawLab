#include "Rfb1Encoder.h"

#include <cstring>

namespace rawlab {
namespace {

inline float normZeroF(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

inline bool floatBitsEq(float a, float b) noexcept {
    uint32_t ua = 0u;
    uint32_t ub = 0u;
    const float na = normZeroF(a);
    const float nb = normZeroF(b);
    std::memcpy(&ua, &na, sizeof(ua));
    std::memcpy(&ub, &nb, sizeof(ub));
    return ua == ub;
}

}  // namespace

void appendFullGeometryAndOptics(Rfb1FrameBuilder& fb, const SdrDevelopParams& p) {
    const GeometryState g = p.geometry.normalized();
    fb.addF32(Rfb1Tag::CropX, static_cast<float>(g.cropX));
    fb.addF32(Rfb1Tag::CropY, static_cast<float>(g.cropY));
    fb.addF32(Rfb1Tag::CropWidth, static_cast<float>(g.cropWidth));
    fb.addF32(Rfb1Tag::CropHeight, static_cast<float>(g.cropHeight));
    fb.addI32(Rfb1Tag::QuarterTurns, g.quarterTurns);
    fb.addBool(Rfb1Tag::FlipHorizontal, g.flipHorizontal);
    fb.addBool(Rfb1Tag::FlipVertical, g.flipVertical);
    fb.addF32(Rfb1Tag::StraightenDegrees, static_cast<float>(g.straightenDegrees));
    fb.addF32(Rfb1Tag::PerspectiveHorizontal, static_cast<float>(g.perspectiveHorizontal));
    fb.addF32(Rfb1Tag::PerspectiveVertical, static_cast<float>(g.perspectiveVertical));

    const LensCorrectionState lc = p.lensCorrection.normalized(p.rasterInput);
    fb.addBool(Rfb1Tag::LensDistortion, lc.distortion);
    fb.addBool(Rfb1Tag::LensTca, lc.tca);
    fb.addBool(Rfb1Tag::LensVignetting, lc.vignetting);
    fb.addBool(Rfb1Tag::LensAutoCrop, lc.autoCrop);
    const std::string cid = lc.coreProfileId(p.rasterInput);
    if (cid.empty()) {
        fb.addNull(Rfb1Tag::LensProfileId, Rfb1ValueType::Utf8);
    } else {
        fb.addUtf8(Rfb1Tag::LensProfileId, cid);
    }
    fb.addF32(Rfb1Tag::DefringePurpleAmount, lc.defringePurpleAmount);
    fb.addF32(Rfb1Tag::DefringePurpleHue, lc.defringePurpleHue);
    fb.addF32(Rfb1Tag::DefringeGreenAmount, lc.defringeGreenAmount);
    fb.addF32(Rfb1Tag::DefringeGreenHue, lc.defringeGreenHue);
}

void appendGeometryAndOpticsPatch(Rfb1FrameBuilder& fb, const SdrDevelopParams& a, const SdrDevelopParams& b) {
    const GeometryState ga = a.geometry.normalized();
    const GeometryState gb = b.geometry.normalized();
    if (!floatBitsEq(static_cast<float>(ga.cropX), static_cast<float>(gb.cropX))) {
        fb.addF32(Rfb1Tag::CropX, static_cast<float>(gb.cropX));
    }
    if (!floatBitsEq(static_cast<float>(ga.cropY), static_cast<float>(gb.cropY))) {
        fb.addF32(Rfb1Tag::CropY, static_cast<float>(gb.cropY));
    }
    if (!floatBitsEq(static_cast<float>(ga.cropWidth), static_cast<float>(gb.cropWidth))) {
        fb.addF32(Rfb1Tag::CropWidth, static_cast<float>(gb.cropWidth));
    }
    if (!floatBitsEq(static_cast<float>(ga.cropHeight), static_cast<float>(gb.cropHeight))) {
        fb.addF32(Rfb1Tag::CropHeight, static_cast<float>(gb.cropHeight));
    }
    if (ga.quarterTurns != gb.quarterTurns) fb.addI32(Rfb1Tag::QuarterTurns, gb.quarterTurns);
    if (ga.flipHorizontal != gb.flipHorizontal) fb.addBool(Rfb1Tag::FlipHorizontal, gb.flipHorizontal);
    if (ga.flipVertical != gb.flipVertical) fb.addBool(Rfb1Tag::FlipVertical, gb.flipVertical);
    if (!floatBitsEq(static_cast<float>(ga.straightenDegrees), static_cast<float>(gb.straightenDegrees))) {
        fb.addF32(Rfb1Tag::StraightenDegrees, static_cast<float>(gb.straightenDegrees));
    }
    if (!floatBitsEq(static_cast<float>(ga.perspectiveHorizontal), static_cast<float>(gb.perspectiveHorizontal))) {
        fb.addF32(Rfb1Tag::PerspectiveHorizontal, static_cast<float>(gb.perspectiveHorizontal));
    }
    if (!floatBitsEq(static_cast<float>(ga.perspectiveVertical), static_cast<float>(gb.perspectiveVertical))) {
        fb.addF32(Rfb1Tag::PerspectiveVertical, static_cast<float>(gb.perspectiveVertical));
    }

    const LensCorrectionState la = a.lensCorrection.normalized(a.rasterInput);
    const LensCorrectionState lb = b.lensCorrection.normalized(b.rasterInput);
    if (la.distortion != lb.distortion) fb.addBool(Rfb1Tag::LensDistortion, lb.distortion);
    if (la.tca != lb.tca) fb.addBool(Rfb1Tag::LensTca, lb.tca);
    if (la.vignetting != lb.vignetting) fb.addBool(Rfb1Tag::LensVignetting, lb.vignetting);
    if (la.autoCrop != lb.autoCrop) fb.addBool(Rfb1Tag::LensAutoCrop, lb.autoCrop);
    const std::string cidA = la.coreProfileId(a.rasterInput);
    const std::string cidB = lb.coreProfileId(b.rasterInput);
    if (cidA != cidB) {
        if (cidB.empty()) {
            fb.addNull(Rfb1Tag::LensProfileId, Rfb1ValueType::Utf8);
        } else {
            fb.addUtf8(Rfb1Tag::LensProfileId, cidB);
        }
    }
    if (!floatBitsEq(la.defringePurpleAmount, lb.defringePurpleAmount)) {
        fb.addF32(Rfb1Tag::DefringePurpleAmount, lb.defringePurpleAmount);
    }
    if (!floatBitsEq(la.defringePurpleHue, lb.defringePurpleHue)) {
        fb.addF32(Rfb1Tag::DefringePurpleHue, lb.defringePurpleHue);
    }
    if (!floatBitsEq(la.defringeGreenAmount, lb.defringeGreenAmount)) {
        fb.addF32(Rfb1Tag::DefringeGreenAmount, lb.defringeGreenAmount);
    }
    if (!floatBitsEq(la.defringeGreenHue, lb.defringeGreenHue)) {
        fb.addF32(Rfb1Tag::DefringeGreenHue, lb.defringeGreenHue);
    }
}

}  // namespace rawlab
