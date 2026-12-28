#include "Rfb1Encoder.h"

#include <cstring>
#include <vector>

namespace rawlab {
namespace {

inline float normZeroF(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

inline double normZeroD(double v) noexcept {
    return v == 0.0 ? 0.0 : v;
}

inline void appendU32LE(std::vector<uint8_t>& dst, uint32_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

inline void appendF32LE(std::vector<uint8_t>& dst, float v) {
    const float clean = normZeroF(v);
    uint32_t raw = 0u;
    std::memcpy(&raw, &clean, sizeof(raw));
    appendU32LE(dst, raw);
}

inline void appendF64LE(std::vector<uint8_t>& dst, double v) {
    const double clean = normZeroD(v);
    uint64_t raw = 0u;
    std::memcpy(&raw, &clean, sizeof(raw));
    for (int i = 0; i < 8; ++i) {
        dst.push_back(static_cast<uint8_t>((raw >> (i * 8)) & 0xFFu));
    }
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

void Rfb1FrameBuilder::addF64(Rfb1Tag tag, double value) {
    std::vector<uint8_t> buf;
    buf.reserve(8u);
    appendF64LE(buf, value);
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(Rfb1ValueType::F64), 0u, buf.data(), 8u);
}

void Rfb1FrameBuilder::addToneCurve(Rfb1Tag tag, const ToneCurveShape& curve) {
    const ToneCurveShape clean = curve.normalized();
    const uint32_t count = (clean.mode == ToneCurveMode::Custom)
        ? static_cast<uint32_t>(clean.points.size())
        : 0u;
    std::vector<uint8_t> buf;
    buf.reserve(8u + static_cast<size_t>(count) * 16u);
    appendU32LE(buf, static_cast<uint32_t>(clean.mode));
    appendU32LE(buf, count);
    for (uint32_t i = 0; i < count; ++i) {
        appendF64LE(buf, clean.points[i].x);
        appendF64LE(buf, clean.points[i].y);
    }
    addBlob(tag, buf.data(), static_cast<uint32_t>(buf.size()));
}

void Rfb1FrameBuilder::addParametricCurve(const ToneCurveParametricState& parametric) {
    const ToneCurveParametricState p = parametric.normalized();
    std::vector<uint8_t> buf;
    buf.reserve(28u);
    appendF32LE(buf, p.highlights);
    appendF32LE(buf, p.lights);
    appendF32LE(buf, p.darks);
    appendF32LE(buf, p.shadows);
    appendF32LE(buf, p.splitShadow);
    appendF32LE(buf, p.splitMidtone);
    appendF32LE(buf, p.splitHighlight);
    addBlob(Rfb1Tag::ParametricCurve, buf.data(), 28u);
}

void Rfb1FrameBuilder::addGradingWheel(Rfb1Tag tag, const ColorGradingWheelState& wheel) {
    const ColorGradingWheelState w = wheel.normalized();
    std::vector<uint8_t> buf;
    buf.reserve(12u);
    appendF32LE(buf, w.hue);
    appendF32LE(buf, w.saturation);
    appendF32LE(buf, w.luminance);
    addBlob(tag, buf.data(), 12u);
}

void Rfb1FrameBuilder::addHslAll(const HslState& hsl) {
    const HslState h = hsl.normalized();
    std::vector<uint8_t> buf;
    buf.reserve(96u);
    for (float v : h.hue) appendF32LE(buf, v);
    for (float v : h.saturation) appendF32LE(buf, v);
    for (float v : h.lightness) appendF32LE(buf, v);
    addBlob(Rfb1Tag::HslAll, buf.data(), 96u);
}

void appendFullCurveAndColor(Rfb1FrameBuilder& fb, const SdrDevelopParams& p) {
    fb.addToneCurve(Rfb1Tag::ToneCurveMaster, p.toneCurve.master);
    fb.addToneCurve(Rfb1Tag::ToneCurveRed, p.toneCurve.red);
    fb.addToneCurve(Rfb1Tag::ToneCurveGreen, p.toneCurve.green);
    fb.addToneCurve(Rfb1Tag::ToneCurveBlue, p.toneCurve.blue);
    fb.addBool(Rfb1Tag::CurveApplyToLuminosity, p.toneCurve.applyToLuminosity);
    fb.addParametricCurve(p.toneCurve.parametric);

    fb.addGradingWheel(Rfb1Tag::GradingShadows, p.colorGrading.shadows);
    fb.addGradingWheel(Rfb1Tag::GradingMidtones, p.colorGrading.midtones);
    fb.addGradingWheel(Rfb1Tag::GradingHighlights, p.colorGrading.highlights);
    fb.addGradingWheel(Rfb1Tag::GradingGlobal, p.colorGrading.global);
    fb.addF32(Rfb1Tag::GradingBlending, p.colorGrading.blending);
    fb.addF32(Rfb1Tag::GradingBalance, p.colorGrading.balance);
    fb.addHslAll(p.hsl);
}

void appendCurveAndColorPatch(Rfb1FrameBuilder& fb, const SdrDevelopParams& a, const SdrDevelopParams& b) {
    if (a.toneCurve.master != b.toneCurve.master) fb.addToneCurve(Rfb1Tag::ToneCurveMaster, b.toneCurve.master);
    if (a.toneCurve.red != b.toneCurve.red) fb.addToneCurve(Rfb1Tag::ToneCurveRed, b.toneCurve.red);
    if (a.toneCurve.green != b.toneCurve.green) fb.addToneCurve(Rfb1Tag::ToneCurveGreen, b.toneCurve.green);
    if (a.toneCurve.blue != b.toneCurve.blue) fb.addToneCurve(Rfb1Tag::ToneCurveBlue, b.toneCurve.blue);
    if (a.toneCurve.applyToLuminosity != b.toneCurve.applyToLuminosity) {
        fb.addBool(Rfb1Tag::CurveApplyToLuminosity, b.toneCurve.applyToLuminosity);
    }
    if (a.toneCurve.parametric != b.toneCurve.parametric) fb.addParametricCurve(b.toneCurve.parametric);

    if (a.colorGrading.shadows != b.colorGrading.shadows) fb.addGradingWheel(Rfb1Tag::GradingShadows, b.colorGrading.shadows);
    if (a.colorGrading.midtones != b.colorGrading.midtones) fb.addGradingWheel(Rfb1Tag::GradingMidtones, b.colorGrading.midtones);
    if (a.colorGrading.highlights != b.colorGrading.highlights) fb.addGradingWheel(Rfb1Tag::GradingHighlights, b.colorGrading.highlights);
    if (a.colorGrading.global != b.colorGrading.global) fb.addGradingWheel(Rfb1Tag::GradingGlobal, b.colorGrading.global);
    if (!floatBitsEq(a.colorGrading.blending, b.colorGrading.blending)) fb.addF32(Rfb1Tag::GradingBlending, b.colorGrading.blending);
    if (!floatBitsEq(a.colorGrading.balance, b.colorGrading.balance)) fb.addF32(Rfb1Tag::GradingBalance, b.colorGrading.balance);
    if (a.hsl != b.hsl) fb.addHslAll(b.hsl);
}

}  // namespace rawlab
