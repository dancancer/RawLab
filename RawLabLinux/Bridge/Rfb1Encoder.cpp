#include "Rfb1Encoder.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rawlab {
namespace {

inline constexpr uint32_t kWireWbModeAsShot = 0u;
inline constexpr uint32_t kWireWbModeCustom = 3u;
inline constexpr uint32_t kWireWbModeRasterRelative = 4u;

inline void writeU16LE(std::vector<uint8_t>& dst, uint16_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

inline void writeU32LE(std::vector<uint8_t>& dst, uint32_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

inline float normalizeZero(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

inline float clampWireUnit(float v) noexcept {
    if (!std::isfinite(v)) return 0.0f;
    return normalizeZero(std::clamp(v, -1.0f, 1.0f));
}

inline float clampWireLookStrength(float v) noexcept {
    if (!std::isfinite(v)) return 1.0f;
    return normalizeZero(std::clamp(v, 0.0f, 2.0f));
}

inline float toWireMultiplier(float delta) noexcept {
    if (!std::isfinite(delta)) return 1.0f;
    return normalizeZero(std::clamp(1.0f + delta, 0.0f, 2.0f));
}

inline float toWireHighlights(float uiHighlights) noexcept {
    // lutools Tag::Highlights (0x0204) is sign-inverted relative to UI delta space (+1 recovers/darkens).
    return normalizeZero(-clampWireUnit(uiHighlights));
}

inline float clampWireExposure(float ev) noexcept {
    if (!std::isfinite(ev)) return 0.0f;
    return normalizeZero(std::clamp(ev, -20.0f, 20.0f));
}

inline float clampWireTemp(float kelvin) noexcept {
    if (!std::isfinite(kelvin)) return 6500.0f;
    return normalizeZero(std::clamp(kelvin, 2000.0f, 50000.0f));
}

inline float clampWireTint(float tint) noexcept {
    if (!std::isfinite(tint)) return 0.0f;
    return normalizeZero(std::clamp(tint, -150.0f, 150.0f));
}

inline uint32_t wireExposureMode(const SdrDevelopParams& p) noexcept {
    if (p.rasterInput) {
        return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SENSOR);
    }
    if (p.exposureMode <= static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY)) {
        return p.exposureMode;
    }
    return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY);
}

inline bool floatBitsEqual(float a, float b) noexcept {
    uint32_t ua = 0u;
    uint32_t ub = 0u;
    const float na = normalizeZero(a);
    const float nb = normalizeZero(b);
    std::memcpy(&ua, &na, sizeof(ua));
    std::memcpy(&ub, &nb, sizeof(ub));
    return ua == ub;
}

inline CaptureSharpeningSettings effectiveCs(const SdrDevelopParams& p) noexcept {
    if (p.rasterInput || p.x3fInput || !supportsRawFrontEndV4(p.processingVersion)) {
        return CaptureSharpeningSettings::v4LegacyDefault();
    }
    return CaptureSharpeningSettings::resolveEffective(p.rawDetail, p.captureSharpening);
}

inline bool usesCaptureSharpeningV2(const SdrDevelopParams& p) noexcept {
    return effectiveCs(p).requiresSchemaV27();
}

inline bool effectiveRawDetailOff(const SdrDevelopParams& p) noexcept {
    return effectiveCs(p).isLegacyV4SimpleOff();
}

SdrDevelopParams normalizeParams(const SdrDevelopParams& raw) noexcept {
    SdrDevelopParams out = raw;
    out.processingVersion = std::clamp(
        raw.processingVersion,
        static_cast<uint32_t>(SONY2FUJI_PROCESSING_LEGACY),
        kMaxProcessingVersion
    );
    out.captureSharpening = effectiveCs(out);
    out.rawDetail = out.captureSharpening.enabled;
    out.exposureMode = wireExposureMode(out);
    out.lookStrength = out.lookPath.empty() ? 1.0f : clampWireLookStrength(raw.lookStrength);
    out.exposureEv = clampWireExposure(raw.exposureEv);
    out.contrast = clampWireUnit(raw.contrast);
    out.highlights = clampWireUnit(raw.highlights);
    out.shadows = clampWireUnit(raw.shadows);
    out.sCurve = clampWireUnit(raw.sCurve);
    out.toneCurve = raw.toneCurve.normalized();
    if (out.toneCurve.master.mode == ToneCurveMode::Custom) {
        out.sCurve = 0.0f;
    }
    out.blackPoint = clampWireUnit(raw.blackPoint);
    out.whitePoint = clampWireUnit(raw.whitePoint);
    out.vibrance = clampWireUnit(raw.vibrance);
    out.saturation = clampWireUnit(raw.saturation);
    out.colorGrading = raw.colorGrading.normalized();
    out.hsl = raw.hsl.normalized();
    out.sharpening = std::isfinite(raw.sharpening) ? normalizeZero(std::clamp(raw.sharpening, 0.0f, 2.0f)) : 0.0f;
    out.sharpenV2 = raw.sharpenV2.normalized();
    out.rawNoiseReduction = out.rasterInput ? 0 : std::clamp(raw.rawNoiseReduction, 0, 2);
    out.chromaDenoise = std::clamp(raw.chromaDenoise, 0, 2);
    out.waveletDenoise = raw.waveletDenoise.normalized();
    out.aiDenoiseStrength = std::isfinite(raw.aiDenoiseStrength)
        ? normalizeZero(std::clamp(raw.aiDenoiseStrength, 0.0f, 100.0f)) : 100.0f;
    out.effects = raw.effects.normalized();
    out.geometry = raw.geometry.normalized();
    out.lensCorrection = raw.lensCorrection.normalized(out.rasterInput);
    out.localMasks = raw.localMasks.normalized();
    out.spotHeal = raw.spotHeal.normalized();
    if (out.rasterInput) {
        const float t = clampWireTemp(raw.wbTempKelvin);
        const float ti = clampWireTint(raw.wbTint);
        if (std::abs(t - 6500.0f) > 1e-3f || std::abs(ti) > 1e-3f) {
            out.wbMode = kWireWbModeRasterRelative;
            out.wbTempKelvin = t;
            out.wbTint = ti;
        } else {
            out.wbMode = kWireWbModeAsShot;
            out.wbTempKelvin = 6500.0f;
            out.wbTint = 0.0f;
        }
    } else if (out.wbMode == kWireWbModeCustom) {
        out.wbTempKelvin = clampWireTemp(raw.wbTempKelvin);
        out.wbTint = clampWireTint(raw.wbTint);
    } else {
        out.wbMode = kWireWbModeAsShot;
        out.wbTempKelvin = 6500.0f;
        out.wbTint = 0.0f;
    }
    return out;
}

uint32_t effectiveSchemaVersion(const SdrDevelopParams& p) noexcept {
    uint32_t ver = p.rasterInput ? std::max<uint32_t>(p.schemaVersion, 5u) : std::max<uint32_t>(p.schemaVersion, 7u);
    if (usesCaptureSharpeningV2(p)) {
        ver = std::max<uint32_t>(ver, 27u);
    }
    if (p.exportColorSpace != 0u ||
        p.tiffCompression != static_cast<uint32_t>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE)) {
        ver = std::max<uint32_t>(ver, 24u);
    }
    if (effectiveRawDetailOff(p)) {
        ver = std::max<uint32_t>(ver, 23u);
    }
    if (!p.localMasks.isDefault() || !p.spotHeal.isDefault()) {
        ver = std::max<uint32_t>(ver, p.localMasks.hasRaster() ? 28u : 22u);
    }
    if (!p.sharpenV2.isDefault() || p.effects.hasV14Extensions() || p.lensCorrection.hasDefringeSettings()) {
        ver = std::max<uint32_t>(ver, 20u);
    }
    if (p.toneCurve.hasFreeEndpointX()) {
        ver = std::max<uint32_t>(ver, 18u);
    }
    if (p.toneCurve.hasV2Extensions() ||
        p.colorGrading.hasV2Extensions() ||
        p.wbMode == kWireWbModeRasterRelative ||
        p.outputSharpening != static_cast<uint32_t>(SONY2FUJI_OUTPUT_SHARPENING_OFF)) {
        ver = std::max<uint32_t>(ver, 17u);
    }
    return ver;
}

void appendFullCaptureSharpening(Rfb1FrameBuilder& fb, const SdrDevelopParams& p) {
    const CaptureSharpeningSettings cs = effectiveCs(p);
    if (cs.isLegacyV4Default()) {
        return;
    }
    if (cs.isLegacyV4SimpleOff()) {
        fb.addU32(Rfb1Tag::RawDetail, 0u);
        return;
    }
    fb.addU32(Rfb1Tag::CaptureSharpeningFlags, cs.encodeFlags());
    fb.addF32(Rfb1Tag::CaptureSharpeningRadius, static_cast<float>(cs.radius));
    fb.addF32(Rfb1Tag::CaptureSharpeningThreshold, static_cast<float>(cs.threshold));
    fb.addU32(Rfb1Tag::CaptureSharpeningIterations, static_cast<uint32_t>(cs.iterations));
    fb.addF32(Rfb1Tag::CaptureSharpeningCornerBoost, static_cast<float>(cs.cornerBoost));
}

void appendCaptureSharpeningPatch(Rfb1FrameBuilder& fb, const SdrDevelopParams& prev, const SdrDevelopParams& next) {
    const CaptureSharpeningSettings oldCs = effectiveCs(prev);
    const CaptureSharpeningSettings curCs = effectiveCs(next);
    const bool prevV2 = oldCs.requiresSchemaV27();
    const bool curV2 = curCs.requiresSchemaV27();
    if (!curV2 && !prevV2) {
        if (oldCs.enabled != curCs.enabled) {
            fb.addU32(Rfb1Tag::RawDetail, curCs.enabled ? 1u : 0u);
        }
        return;
    }
    if (!prevV2) {
        fb.addU32(Rfb1Tag::CaptureSharpeningFlags, curCs.encodeFlags());
        fb.addF32(Rfb1Tag::CaptureSharpeningRadius, static_cast<float>(curCs.radius));
        fb.addF32(Rfb1Tag::CaptureSharpeningThreshold, static_cast<float>(curCs.threshold));
        fb.addU32(Rfb1Tag::CaptureSharpeningIterations, static_cast<uint32_t>(curCs.iterations));
        fb.addF32(Rfb1Tag::CaptureSharpeningCornerBoost, static_cast<float>(curCs.cornerBoost));
        return;
    }
    if (curCs.encodeFlags() != oldCs.encodeFlags()) {
        fb.addU32(Rfb1Tag::CaptureSharpeningFlags, curCs.encodeFlags());
    }
    if (!floatBitsEqual(static_cast<float>(curCs.radius), static_cast<float>(oldCs.radius))) {
        fb.addF32(Rfb1Tag::CaptureSharpeningRadius, static_cast<float>(curCs.radius));
    }
    if (!floatBitsEqual(static_cast<float>(curCs.threshold), static_cast<float>(oldCs.threshold))) {
        fb.addF32(Rfb1Tag::CaptureSharpeningThreshold, static_cast<float>(curCs.threshold));
    }
    if (curCs.iterations != oldCs.iterations) {
        fb.addU32(Rfb1Tag::CaptureSharpeningIterations, static_cast<uint32_t>(curCs.iterations));
    }
    if (!floatBitsEqual(static_cast<float>(curCs.cornerBoost), static_cast<float>(oldCs.cornerBoost))) {
        fb.addF32(Rfb1Tag::CaptureSharpeningCornerBoost, static_cast<float>(curCs.cornerBoost));
    }
}

}  // namespace

CaptureSharpeningSettings SdrDevelopParams::effectiveCaptureSharpening() const noexcept {
    return effectiveCs(*this);
}

bool SdrDevelopParams::hasNeutralAdjustments(
    const CaptureSharpeningSettings& baselineCs,
    const WaveletDenoiseState& baselineWavelet
) const noexcept {
    const SdrDevelopParams n = normalizeParams(*this);
    const CaptureSharpeningSettings expectedCs =
        (n.rasterInput || n.x3fInput || !supportsRawFrontEndV4(n.processingVersion))
            ? CaptureSharpeningSettings::v4LegacyDefault()
            : baselineCs.normalized();
    const WaveletDenoiseState expectedWavelet =
        (n.rasterInput || n.x3fInput)
            ? WaveletDenoiseState::legacyDefault()
            : baselineWavelet.normalized();
    return n.lookPath.empty() &&
           n.exposureEv == 0.0f &&
           n.contrast == 0.0f &&
           n.highlights == 0.0f &&
           n.shadows == 0.0f &&
           n.sCurve == 0.0f &&
           n.toneCurve.isDefault() &&
           n.blackPoint == 0.0f &&
           n.whitePoint == 0.0f &&
           n.vibrance == 0.0f &&
           n.saturation == 0.0f &&
           n.colorGrading.isDefault() &&
           n.hsl.isDefault() &&
           n.wbMode == kWireWbModeAsShot &&
           n.wbTempKelvin == 6500.0f &&
           n.wbTint == 0.0f &&
           n.captureSharpening == expectedCs &&
           n.sharpening == 0.0f &&
           n.sharpenV2.isDefault() &&
           n.rawNoiseReduction == 0 &&
           n.chromaDenoise == 0 &&
           n.waveletDenoise == expectedWavelet &&
           !n.aiDenoiseEnabled &&
           n.aiDenoiseStrength == 100.0f &&
           !n.aiDenoiseQuality &&
           n.effects.isDefault() &&
           n.geometry.isDefault() &&
           n.lensCorrection.isDefault() &&
           n.localMasks.isDefault() &&
           n.spotHeal.isDefault();
}

bool SdrDevelopParams::operator==(const SdrDevelopParams& other) const noexcept {
    const SdrDevelopParams a = normalizeParams(*this);
    const SdrDevelopParams b = normalizeParams(other);
    return effectiveSchemaVersion(a) == effectiveSchemaVersion(b) &&
           a.processingVersion == b.processingVersion &&
           a.x3fMode == b.x3fMode &&
           a.exposureMode == b.exposureMode &&
           a.rawDetail == b.rawDetail &&
           a.captureSharpening == b.captureSharpening &&
           a.rasterInput == b.rasterInput &&
           a.x3fInput == b.x3fInput &&
           a.exportColorSpace == b.exportColorSpace &&
           a.tiffCompression == b.tiffCompression &&
           a.outputSharpening == b.outputSharpening &&
           a.outputLongEdge == b.outputLongEdge &&
           a.lookPath == b.lookPath &&
           floatBitsEqual(a.lookStrength, b.lookStrength) &&
           floatBitsEqual(a.exposureEv, b.exposureEv) &&
           floatBitsEqual(a.contrast, b.contrast) &&
           floatBitsEqual(a.highlights, b.highlights) &&
           floatBitsEqual(a.shadows, b.shadows) &&
           floatBitsEqual(a.sCurve, b.sCurve) &&
           a.toneCurve == b.toneCurve &&
           floatBitsEqual(a.blackPoint, b.blackPoint) &&
           floatBitsEqual(a.whitePoint, b.whitePoint) &&
           floatBitsEqual(a.vibrance, b.vibrance) &&
           floatBitsEqual(a.saturation, b.saturation) &&
           a.colorGrading == b.colorGrading &&
           a.hsl == b.hsl &&
           a.wbMode == b.wbMode &&
           floatBitsEqual(a.wbTempKelvin, b.wbTempKelvin) &&
           floatBitsEqual(a.wbTint, b.wbTint) &&
           floatBitsEqual(a.sharpening, b.sharpening) &&
           a.sharpenV2 == b.sharpenV2 &&
           a.rawNoiseReduction == b.rawNoiseReduction &&
           a.chromaDenoise == b.chromaDenoise &&
           a.waveletDenoise == b.waveletDenoise &&
           a.aiDenoiseEnabled == b.aiDenoiseEnabled &&
           floatBitsEqual(a.aiDenoiseStrength, b.aiDenoiseStrength) &&
           a.aiDenoiseQuality == b.aiDenoiseQuality &&
           a.effects == b.effects &&
           a.geometry == b.geometry &&
           a.lensCorrection == b.lensCorrection &&
           a.localMasks == b.localMasks &&
           a.spotHeal == b.spotHeal;
}

Rfb1FrameBuilder::Rfb1FrameBuilder(Rfb1FrameOp op) noexcept : op_(op) {}

void Rfb1FrameBuilder::addRawRecord(
    uint16_t tag,
    uint8_t valueType,
    uint8_t flags,
    const void* data,
    uint32_t len
) {
    writeU16LE(payload_, tag);
    payload_.push_back(valueType);
    payload_.push_back(flags);
    writeU32LE(payload_, len);
    if (len > 0u && data != nullptr) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        payload_.insert(payload_.end(), bytes, bytes + len);
    }
    ++recordCount_;
}

void Rfb1FrameBuilder::addBool(Rfb1Tag tag, bool value) {
    const uint8_t byte = value ? 1u : 0u;
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(Rfb1ValueType::Bool), 0u, &byte, 1u);
}

void Rfb1FrameBuilder::addU32(Rfb1Tag tag, uint32_t value) {
    uint8_t buf[4] = {
        static_cast<uint8_t>(value & 0xFFu),
        static_cast<uint8_t>((value >> 8u) & 0xFFu),
        static_cast<uint8_t>((value >> 16u) & 0xFFu),
        static_cast<uint8_t>((value >> 24u) & 0xFFu)
    };
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(Rfb1ValueType::U32), 0u, buf, 4u);
}

void Rfb1FrameBuilder::addI32(Rfb1Tag tag, int32_t value) {
    uint32_t raw = 0u;
    std::memcpy(&raw, &value, sizeof(raw));
    uint8_t buf[4] = {
        static_cast<uint8_t>(raw & 0xFFu),
        static_cast<uint8_t>((raw >> 8u) & 0xFFu),
        static_cast<uint8_t>((raw >> 16u) & 0xFFu),
        static_cast<uint8_t>((raw >> 24u) & 0xFFu)
    };
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(Rfb1ValueType::I32), 0u, buf, 4u);
}

void Rfb1FrameBuilder::addF32(Rfb1Tag tag, float value) {
    const float clean = normalizeZero(value);
    uint32_t raw = 0u;
    std::memcpy(&raw, &clean, sizeof(raw));
    uint8_t buf[4] = {
        static_cast<uint8_t>(raw & 0xFFu),
        static_cast<uint8_t>((raw >> 8u) & 0xFFu),
        static_cast<uint8_t>((raw >> 16u) & 0xFFu),
        static_cast<uint8_t>((raw >> 24u) & 0xFFu)
    };
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(Rfb1ValueType::F32), 0u, buf, 4u);
}

void Rfb1FrameBuilder::addUtf8(Rfb1Tag tag, std::string_view value) {
    addRawRecord(
        static_cast<uint16_t>(tag),
        static_cast<uint8_t>(Rfb1ValueType::Utf8),
        0u,
        value.data(),
        static_cast<uint32_t>(value.size())
    );
}

void Rfb1FrameBuilder::addBlob(Rfb1Tag tag, const void* data, uint32_t len) {
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(Rfb1ValueType::Blob), 0u, data, len);
}

void Rfb1FrameBuilder::addWavelet(const WaveletDenoiseState& wavelet) {
    const WaveletDenoiseState w = wavelet.normalized();
    uint8_t buf[16]{};
    const uint32_t en = w.enabled ? 1u : 0u;
    const float vals[3] = {normalizeZero(w.luma), normalizeZero(w.chroma), normalizeZero(w.coarse)};
    buf[0] = static_cast<uint8_t>(en & 0xFFu);
    buf[1] = static_cast<uint8_t>((en >> 8u) & 0xFFu);
    buf[2] = static_cast<uint8_t>((en >> 16u) & 0xFFu);
    buf[3] = static_cast<uint8_t>((en >> 24u) & 0xFFu);
    for (int i = 0; i < 3; ++i) {
        uint32_t raw = 0u;
        std::memcpy(&raw, &vals[i], sizeof(raw));
        const int off = 4 + i * 4;
        buf[off + 0] = static_cast<uint8_t>(raw & 0xFFu);
        buf[off + 1] = static_cast<uint8_t>((raw >> 8u) & 0xFFu);
        buf[off + 2] = static_cast<uint8_t>((raw >> 16u) & 0xFFu);
        buf[off + 3] = static_cast<uint8_t>((raw >> 24u) & 0xFFu);
    }
    addBlob(Rfb1Tag::WaveletDenoise, buf, 16u);
}

void Rfb1FrameBuilder::addNull(Rfb1Tag tag, Rfb1ValueType valueType) {
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(valueType), kRfb1FlagIsNull, nullptr, 0u);
}

std::vector<uint8_t> Rfb1FrameBuilder::build() const {
    std::vector<uint8_t> out;
    out.reserve(kRfb1FrameHeaderBytes + payload_.size());
    out.insert(out.end(), kRfb1Magic, kRfb1Magic + 4);
    writeU16LE(out, kRfb1WireVersion);
    writeU16LE(out, static_cast<uint16_t>(op_));  // SDR bit (0x0004) stays 0
    writeU32LE(out, recordCount_);
    writeU32LE(out, static_cast<uint32_t>(payload_.size()));
    out.insert(out.end(), payload_.begin(), payload_.end());
    return out;
}

std::vector<uint8_t> encodeFullSnapshot(const SdrDevelopParams& params) {
    const SdrDevelopParams p = normalizeParams(params);
    Rfb1FrameBuilder fb(Rfb1FrameOp::FullSnapshot);

    fb.addU32(Rfb1Tag::SchemaVersion, effectiveSchemaVersion(p));
    fb.addU32(Rfb1Tag::ProcessingVersion, p.processingVersion);
    appendFullCaptureSharpening(fb, p);
    fb.addU32(Rfb1Tag::X3fMode, p.x3fMode);
    fb.addBool(Rfb1Tag::RasterInput, p.rasterInput);
    fb.addU32(Rfb1Tag::OutputLongEdge, p.outputLongEdge);
    fb.addU32(Rfb1Tag::OutputSharpening, p.outputSharpening);
    if (p.tiffCompression != static_cast<uint32_t>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE)) {
        fb.addU32(Rfb1Tag::TiffCompression, p.tiffCompression);
    }
    if (p.exportColorSpace != 0u) {
        fb.addU32(Rfb1Tag::ExportColorSpace, p.exportColorSpace);
    }

    if (p.lookPath.empty()) {
        fb.addNull(Rfb1Tag::LookPath, Rfb1ValueType::Utf8);
    } else {
        fb.addUtf8(Rfb1Tag::LookPath, p.lookPath);
    }
    fb.addF32(Rfb1Tag::LookStrength, p.lookStrength);

    fb.addU32(Rfb1Tag::ExposureMode, p.exposureMode);
    fb.addF32(Rfb1Tag::Brightness, 1.0f);
    fb.addF32(Rfb1Tag::ExposureEv, p.exposureEv);
    fb.addF32(Rfb1Tag::Contrast, toWireMultiplier(p.contrast));
    fb.addF32(Rfb1Tag::Highlights, toWireHighlights(p.highlights));
    fb.addF32(Rfb1Tag::Shadows, p.shadows);
    fb.addF32(Rfb1Tag::SCurve, p.sCurve);
    fb.addF32(Rfb1Tag::ToneBlackPoint, p.blackPoint);
    fb.addF32(Rfb1Tag::ToneWhitePoint, p.whitePoint);
    fb.addF32(Rfb1Tag::ColorVibrance, p.vibrance);
    fb.addF32(Rfb1Tag::Saturation, toWireMultiplier(p.saturation));

    fb.addU32(Rfb1Tag::WbMode, p.wbMode);
    fb.addF32(Rfb1Tag::WbTempKelvin, p.wbTempKelvin);
    fb.addF32(Rfb1Tag::WbTint, p.wbTint);
    appendFullCurveAndColor(fb, p);

    fb.addF32(Rfb1Tag::VignetteAmount, p.effects.vignetteAmount);
    fb.addF32(Rfb1Tag::VignetteMidpoint, p.effects.vignetteMidpoint);
    fb.addF32(Rfb1Tag::VignetteRoundness, p.effects.vignetteRoundness);
    fb.addF32(Rfb1Tag::VignetteFeather, p.effects.vignetteFeather);
    fb.addF32(Rfb1Tag::VignetteHighlights, p.effects.vignetteHighlights);
    fb.addF32(Rfb1Tag::GrainAmount, p.effects.grainAmount);
    fb.addF32(Rfb1Tag::GrainSize, p.effects.grainSize);
    fb.addF32(Rfb1Tag::GrainRoughness, p.effects.grainRoughness);
    fb.addU32(Rfb1Tag::GrainToneCurve, p.effects.grainToneCurve);
    fb.addU32(Rfb1Tag::GrainFormatPreset, p.effects.grainFormatPreset);
    fb.addF32(Rfb1Tag::AtmosphereClarity, p.effects.clarity / 100.0f);
    fb.addF32(Rfb1Tag::AtmosphereDehaze, p.effects.dehaze / 100.0f);
    fb.addF32(Rfb1Tag::AtmosphereTexture, p.effects.texture / 100.0f);
    fb.addF32(Rfb1Tag::HalationAmount, p.effects.halationAmount);
    fb.addF32(Rfb1Tag::HalationThreshold, p.effects.halationThreshold);
    fb.addF32(Rfb1Tag::HalationRadius, p.effects.halationRadius);
    fb.addF32(Rfb1Tag::HalationHue, p.effects.halationHue);
    fb.addF32(Rfb1Tag::BloomAmount, p.effects.bloomAmount);
    fb.addF32(Rfb1Tag::BloomThreshold, p.effects.bloomThreshold);
    fb.addF32(Rfb1Tag::BloomRadius, p.effects.bloomRadius);

    fb.addF32(Rfb1Tag::Sharpening, p.sharpening);
    fb.addBool(Rfb1Tag::SharpenV2Luminance, p.sharpenV2.luminanceV2);
    fb.addF32(Rfb1Tag::SharpenV2Radius, p.sharpenV2.radius);
    fb.addF32(Rfb1Tag::SharpenV2Detail, p.sharpenV2.detail);
    fb.addF32(Rfb1Tag::SharpenV2Masking, p.sharpenV2.masking);
    fb.addI32(Rfb1Tag::RawNoiseReduction, p.rawNoiseReduction);
    fb.addI32(Rfb1Tag::ChromaDenoise, p.chromaDenoise);
    fb.addWavelet(p.waveletDenoise);
    fb.addF32(Rfb1Tag::AiDenoiseBlend, p.aiDenoiseBlend());
    fb.addU32(Rfb1Tag::AiDenoiseMode, p.aiDenoiseQuality ? 1u : 0u);
    appendFullGeometryAndOptics(fb, p);
    appendFullLocalTools(fb, p);

    return fb.build();
}

std::vector<uint8_t> encodeIncrementalPatch(
    const SdrDevelopParams& prev,
    const SdrDevelopParams& next,
    uint32_t* outRecordCount
) {
    const SdrDevelopParams a = normalizeParams(prev);
    const SdrDevelopParams b = normalizeParams(next);
    Rfb1FrameBuilder fb(Rfb1FrameOp::IncrementalPatch);

    if (effectiveSchemaVersion(a) != effectiveSchemaVersion(b)) {
        fb.addU32(Rfb1Tag::SchemaVersion, effectiveSchemaVersion(b));
    }
    if (a.processingVersion != b.processingVersion) fb.addU32(Rfb1Tag::ProcessingVersion, b.processingVersion);
    appendCaptureSharpeningPatch(fb, a, b);
    if (a.x3fMode != b.x3fMode) fb.addU32(Rfb1Tag::X3fMode, b.x3fMode);
    if (a.rasterInput != b.rasterInput) fb.addBool(Rfb1Tag::RasterInput, b.rasterInput);
    if (a.exposureMode != b.exposureMode) fb.addU32(Rfb1Tag::ExposureMode, b.exposureMode);
    if (a.outputLongEdge != b.outputLongEdge) fb.addU32(Rfb1Tag::OutputLongEdge, b.outputLongEdge);
    if (a.outputSharpening != b.outputSharpening) fb.addU32(Rfb1Tag::OutputSharpening, b.outputSharpening);
    if (a.tiffCompression != b.tiffCompression) fb.addU32(Rfb1Tag::TiffCompression, b.tiffCompression);
    if (a.exportColorSpace != b.exportColorSpace) fb.addU32(Rfb1Tag::ExportColorSpace, b.exportColorSpace);

    if (a.lookPath != b.lookPath) {
        if (b.lookPath.empty()) {
            fb.addNull(Rfb1Tag::LookPath, Rfb1ValueType::Utf8);
        } else {
            fb.addUtf8(Rfb1Tag::LookPath, b.lookPath);
        }
    }
    if (!floatBitsEqual(a.lookStrength, b.lookStrength)) fb.addF32(Rfb1Tag::LookStrength, b.lookStrength);

    if (!floatBitsEqual(a.exposureEv, b.exposureEv)) fb.addF32(Rfb1Tag::ExposureEv, b.exposureEv);
    if (!floatBitsEqual(a.contrast, b.contrast)) fb.addF32(Rfb1Tag::Contrast, toWireMultiplier(b.contrast));
    if (!floatBitsEqual(a.highlights, b.highlights)) fb.addF32(Rfb1Tag::Highlights, toWireHighlights(b.highlights));
    if (!floatBitsEqual(a.shadows, b.shadows)) fb.addF32(Rfb1Tag::Shadows, b.shadows);
    if (!floatBitsEqual(a.sCurve, b.sCurve)) fb.addF32(Rfb1Tag::SCurve, b.sCurve);
    if (!floatBitsEqual(a.blackPoint, b.blackPoint)) fb.addF32(Rfb1Tag::ToneBlackPoint, b.blackPoint);
    if (!floatBitsEqual(a.whitePoint, b.whitePoint)) fb.addF32(Rfb1Tag::ToneWhitePoint, b.whitePoint);
    if (!floatBitsEqual(a.vibrance, b.vibrance)) fb.addF32(Rfb1Tag::ColorVibrance, b.vibrance);
    if (!floatBitsEqual(a.saturation, b.saturation)) fb.addF32(Rfb1Tag::Saturation, toWireMultiplier(b.saturation));

    if (a.wbMode != b.wbMode) fb.addU32(Rfb1Tag::WbMode, b.wbMode);
    if (!floatBitsEqual(a.wbTempKelvin, b.wbTempKelvin)) fb.addF32(Rfb1Tag::WbTempKelvin, b.wbTempKelvin);
    if (!floatBitsEqual(a.wbTint, b.wbTint)) fb.addF32(Rfb1Tag::WbTint, b.wbTint);
    appendCurveAndColorPatch(fb, a, b);

    if (!floatBitsEqual(a.effects.vignetteAmount, b.effects.vignetteAmount)) fb.addF32(Rfb1Tag::VignetteAmount, b.effects.vignetteAmount);
    if (!floatBitsEqual(a.effects.vignetteMidpoint, b.effects.vignetteMidpoint)) fb.addF32(Rfb1Tag::VignetteMidpoint, b.effects.vignetteMidpoint);
    if (!floatBitsEqual(a.effects.vignetteRoundness, b.effects.vignetteRoundness)) fb.addF32(Rfb1Tag::VignetteRoundness, b.effects.vignetteRoundness);
    if (!floatBitsEqual(a.effects.vignetteFeather, b.effects.vignetteFeather)) fb.addF32(Rfb1Tag::VignetteFeather, b.effects.vignetteFeather);
    if (!floatBitsEqual(a.effects.vignetteHighlights, b.effects.vignetteHighlights)) fb.addF32(Rfb1Tag::VignetteHighlights, b.effects.vignetteHighlights);
    if (!floatBitsEqual(a.effects.grainAmount, b.effects.grainAmount)) fb.addF32(Rfb1Tag::GrainAmount, b.effects.grainAmount);
    if (!floatBitsEqual(a.effects.grainSize, b.effects.grainSize)) fb.addF32(Rfb1Tag::GrainSize, b.effects.grainSize);
    if (!floatBitsEqual(a.effects.grainRoughness, b.effects.grainRoughness)) fb.addF32(Rfb1Tag::GrainRoughness, b.effects.grainRoughness);
    if (a.effects.grainToneCurve != b.effects.grainToneCurve) fb.addU32(Rfb1Tag::GrainToneCurve, b.effects.grainToneCurve);
    if (a.effects.grainFormatPreset != b.effects.grainFormatPreset) fb.addU32(Rfb1Tag::GrainFormatPreset, b.effects.grainFormatPreset);
    if (!floatBitsEqual(a.effects.clarity, b.effects.clarity)) fb.addF32(Rfb1Tag::AtmosphereClarity, b.effects.clarity / 100.0f);
    if (!floatBitsEqual(a.effects.dehaze, b.effects.dehaze)) fb.addF32(Rfb1Tag::AtmosphereDehaze, b.effects.dehaze / 100.0f);
    if (!floatBitsEqual(a.effects.texture, b.effects.texture)) fb.addF32(Rfb1Tag::AtmosphereTexture, b.effects.texture / 100.0f);
    if (!floatBitsEqual(a.effects.halationAmount, b.effects.halationAmount)) fb.addF32(Rfb1Tag::HalationAmount, b.effects.halationAmount);
    if (!floatBitsEqual(a.effects.halationThreshold, b.effects.halationThreshold)) fb.addF32(Rfb1Tag::HalationThreshold, b.effects.halationThreshold);
    if (!floatBitsEqual(a.effects.halationRadius, b.effects.halationRadius)) fb.addF32(Rfb1Tag::HalationRadius, b.effects.halationRadius);
    if (!floatBitsEqual(a.effects.halationHue, b.effects.halationHue)) fb.addF32(Rfb1Tag::HalationHue, b.effects.halationHue);
    if (!floatBitsEqual(a.effects.bloomAmount, b.effects.bloomAmount)) fb.addF32(Rfb1Tag::BloomAmount, b.effects.bloomAmount);
    if (!floatBitsEqual(a.effects.bloomThreshold, b.effects.bloomThreshold)) fb.addF32(Rfb1Tag::BloomThreshold, b.effects.bloomThreshold);
    if (!floatBitsEqual(a.effects.bloomRadius, b.effects.bloomRadius)) fb.addF32(Rfb1Tag::BloomRadius, b.effects.bloomRadius);

    if (!floatBitsEqual(a.sharpening, b.sharpening)) fb.addF32(Rfb1Tag::Sharpening, b.sharpening);
    if (a.sharpenV2.luminanceV2 != b.sharpenV2.luminanceV2) fb.addBool(Rfb1Tag::SharpenV2Luminance, b.sharpenV2.luminanceV2);
    if (!floatBitsEqual(a.sharpenV2.radius, b.sharpenV2.radius)) fb.addF32(Rfb1Tag::SharpenV2Radius, b.sharpenV2.radius);
    if (!floatBitsEqual(a.sharpenV2.detail, b.sharpenV2.detail)) fb.addF32(Rfb1Tag::SharpenV2Detail, b.sharpenV2.detail);
    if (!floatBitsEqual(a.sharpenV2.masking, b.sharpenV2.masking)) fb.addF32(Rfb1Tag::SharpenV2Masking, b.sharpenV2.masking);
    if (a.rawNoiseReduction != b.rawNoiseReduction) fb.addI32(Rfb1Tag::RawNoiseReduction, b.rawNoiseReduction);
    if (a.chromaDenoise != b.chromaDenoise) fb.addI32(Rfb1Tag::ChromaDenoise, b.chromaDenoise);
    if (a.waveletDenoise != b.waveletDenoise) fb.addWavelet(b.waveletDenoise);
    if (!floatBitsEqual(a.aiDenoiseBlend(), b.aiDenoiseBlend())) fb.addF32(Rfb1Tag::AiDenoiseBlend, b.aiDenoiseBlend());
    if (a.aiDenoiseQuality != b.aiDenoiseQuality) fb.addU32(Rfb1Tag::AiDenoiseMode, b.aiDenoiseQuality ? 1u : 0u);
    appendGeometryAndOpticsPatch(fb, a, b);
    appendLocalToolsPatch(fb, a, b);

    if (outRecordCount != nullptr) {
        *outRecordCount = fb.recordCount();
    }
    if (fb.recordCount() == 0u) {
        return {};
    }
    return fb.build();
}

sony2fuji_status SessionCommitTracker::commit(sony2fuji_session* session, const SdrDevelopParams& desired) {
    if (session == nullptr) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const SdrDevelopParams normalized = normalizeParams(desired);
    const bool needsFullSnapshot =
        !hasCommitted_ ||
        (usesCaptureSharpeningV2(committed_) && !usesCaptureSharpeningV2(normalized)) ||
        effectiveRawDetailOff(committed_) != effectiveRawDetailOff(normalized) ||
        committed_.exportColorSpace != normalized.exportColorSpace ||
        committed_.tiffCompression != normalized.tiffCompression;

    if (needsFullSnapshot) {
        const std::vector<uint8_t> frame = encodeFullSnapshot(normalized);
        const sony2fuji_status status = sony2fuji_apply_params_binary(session, frame.data(), frame.size());
        if (status == SONY2FUJI_STATUS_OK) {
            committed_ = normalized;
            hasCommitted_ = true;
            ++fullSnapshotCount_;
        } else {
            invalidate();
        }
        return status;
    }

    uint32_t recordCount = 0u;
    const std::vector<uint8_t> patch = encodeIncrementalPatch(committed_, normalized, &recordCount);
    if (recordCount == 0u) {
        ++skippedCommitCount_;
        return SONY2FUJI_STATUS_OK;
    }

    const sony2fuji_status status = sony2fuji_apply_params_binary(session, patch.data(), patch.size());
    if (status == SONY2FUJI_STATUS_OK) {
        committed_ = normalized;
        ++incrementalPatchCount_;
    } else {
        invalidate();
    }
    return status;
}

void SessionCommitTracker::invalidate() noexcept {
    hasCommitted_ = false;
}

}  // namespace rawlab
