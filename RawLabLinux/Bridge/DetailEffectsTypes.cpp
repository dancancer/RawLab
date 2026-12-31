#include "DetailEffectsTypes.h"
#include "Generated/AdjustmentFieldSpec.g.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rawlab {
namespace {

inline double cleanZero(double v) noexcept {
    return (v == 0.0 || !std::isfinite(v)) ? 0.0 : v;
}

inline float cleanZeroF(float v) noexcept {
    return (v == 0.0f || !std::isfinite(v)) ? 0.0f : v;
}

inline float clampF(float v, float lo, float hi, float fallback) noexcept {
    if (!std::isfinite(v)) return fallback;
    return cleanZeroF(std::clamp(v, lo, hi));
}

inline double clampD(double v, double lo, double hi, double fallback) noexcept {
    if (!std::isfinite(v)) return fallback;
    return cleanZero(std::clamp(v, lo, hi));
}

inline bool floatBitsEq(float a, float b) noexcept {
    uint32_t ua = 0u;
    uint32_t ub = 0u;
    const float na = cleanZeroF(a);
    const float nb = cleanZeroF(b);
    std::memcpy(&ua, &na, sizeof(ua));
    std::memcpy(&ub, &nb, sizeof(ub));
    return ua == ub;
}

CaptureSharpeningRadiusMode parseRadiusModeValue(const QJsonValue& val) noexcept {
    if (val.isString()) {
        const QString s = val.toString();
        if (s.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0) {
            return CaptureSharpeningRadiusMode::Auto;
        }
        if (s.compare(QStringLiteral("manual"), Qt::CaseInsensitive) == 0) {
            return CaptureSharpeningRadiusMode::Manual;
        }
        return CaptureSharpeningRadiusMode::V4Legacy;
    }
    if (val.isDouble()) {
        const int iv = val.toInt(0);
        if (iv == 1) return CaptureSharpeningRadiusMode::Auto;
        if (iv == 2) return CaptureSharpeningRadiusMode::Manual;
    }
    return CaptureSharpeningRadiusMode::V4Legacy;
}

CaptureSharpeningThresholdMode parseThresholdModeValue(const QJsonValue& val) noexcept {
    if (val.isString()) {
        const QString s = val.toString();
        if (s.compare(QStringLiteral("manual"), Qt::CaseInsensitive) == 0) {
            return CaptureSharpeningThresholdMode::Manual;
        }
        return CaptureSharpeningThresholdMode::Auto;
    }
    if (val.isDouble() && val.toInt(0) == 1) {
        return CaptureSharpeningThresholdMode::Manual;
    }
    return CaptureSharpeningThresholdMode::Auto;
}

}  // namespace

CaptureSharpeningSettings CaptureSharpeningSettings::resolveEffective(
    bool rawDetail,
    const CaptureSharpeningSettings& configured
) noexcept {
    CaptureSharpeningSettings current = configured.normalized();
    if (!rawDetail && current.isLegacyV4Default()) {
        current.enabled = false;
    }
    return current;
}

CaptureSharpeningSettings CaptureSharpeningSettings::normalized() const noexcept {
    CaptureSharpeningSettings out = *this;
    if (out.radiusMode != CaptureSharpeningRadiusMode::Auto &&
        out.radiusMode != CaptureSharpeningRadiusMode::Manual) {
        out.radiusMode = CaptureSharpeningRadiusMode::V4Legacy;
    }
    if (out.thresholdMode != CaptureSharpeningThresholdMode::Manual) {
        out.thresholdMode = CaptureSharpeningThresholdMode::Auto;
    }
    out.radius = clampD(out.radius, kRadiusMin, kRadiusMax, kDefaultRadius);
    out.threshold = clampD(out.threshold, kThresholdMin, kThresholdMax, kDefaultThreshold);
    out.iterations = std::clamp(out.iterations, kIterationsMin, kIterationsMax);
    out.cornerBoost = clampD(out.cornerBoost, kCornerBoostMin, kCornerBoostMax, kDefaultCornerBoost);
    return out;
}

bool CaptureSharpeningSettings::isValid() const noexcept {
    const bool validRadiusMode =
        radiusMode == CaptureSharpeningRadiusMode::V4Legacy ||
        radiusMode == CaptureSharpeningRadiusMode::Auto ||
        radiusMode == CaptureSharpeningRadiusMode::Manual;
    const bool validThreshMode =
        thresholdMode == CaptureSharpeningThresholdMode::Auto ||
        thresholdMode == CaptureSharpeningThresholdMode::Manual;
    return validRadiusMode && validThreshMode &&
           std::isfinite(radius) && radius >= kRadiusMin && radius <= kRadiusMax &&
           std::isfinite(threshold) && threshold >= kThresholdMin && threshold <= kThresholdMax &&
           iterations >= kIterationsMin && iterations <= kIterationsMax &&
           std::isfinite(cornerBoost) && cornerBoost >= kCornerBoostMin && cornerBoost <= kCornerBoostMax;
}

bool CaptureSharpeningSettings::isLegacyV4Default() const noexcept {
    return enabled &&
           radiusMode == CaptureSharpeningRadiusMode::V4Legacy &&
           std::abs(radius - kDefaultRadius) <= 1e-5 &&
           thresholdMode == CaptureSharpeningThresholdMode::Auto &&
           std::abs(threshold - kDefaultThreshold) <= 1e-5 &&
           iterations == kDefaultIterations &&
           antiRinging &&
           std::abs(cornerBoost) <= 1e-6;
}

bool CaptureSharpeningSettings::isLegacyV4SimpleOff() const noexcept {
    return !enabled &&
           radiusMode == CaptureSharpeningRadiusMode::V4Legacy &&
           std::abs(radius - kDefaultRadius) <= 1e-5 &&
           thresholdMode == CaptureSharpeningThresholdMode::Auto &&
           std::abs(threshold - kDefaultThreshold) <= 1e-5 &&
           iterations == kDefaultIterations &&
           antiRinging &&
           std::abs(cornerBoost) <= 1e-6;
}

bool CaptureSharpeningSettings::hasFineAdjustmentsModified() const noexcept {
    return iterations != kDefaultIterations || !antiRinging || std::abs(cornerBoost) > 1e-6;
}

uint32_t CaptureSharpeningSettings::encodeFlags() const noexcept {
    uint32_t flags = kFlagPresent;
    if (enabled) flags |= kFlagEnabled;
    if (radiusMode == CaptureSharpeningRadiusMode::Auto) {
        flags |= kFlagRadiusAuto;
    } else if (radiusMode == CaptureSharpeningRadiusMode::Manual) {
        flags |= kFlagRadiusManual;
    }
    if (thresholdMode == CaptureSharpeningThresholdMode::Manual) {
        flags |= kFlagThresholdManual;
    }
    if (antiRinging) flags |= kFlagAntiRinging;
    return flags;
}

QString CaptureSharpeningSettings::radiusModeWireValue() const {
    switch (radiusMode) {
        case CaptureSharpeningRadiusMode::Auto: return QStringLiteral("auto");
        case CaptureSharpeningRadiusMode::Manual: return QStringLiteral("manual");
        case CaptureSharpeningRadiusMode::V4Legacy:
        default: return QStringLiteral("v4_legacy");
    }
}

QString CaptureSharpeningSettings::thresholdModeWireValue() const {
    return thresholdMode == CaptureSharpeningThresholdMode::Manual
        ? QStringLiteral("manual")
        : QStringLiteral("auto");
}

QJsonObject CaptureSharpeningSettings::toCanonicalJson() const {
    const CaptureSharpeningSettings n = normalized();
    QJsonObject obj;
    obj.insert(QStringLiteral("enabled"), n.enabled);
    obj.insert(QStringLiteral("radius_mode"), n.radiusModeWireValue());
    obj.insert(QStringLiteral("radius"), cleanZero(n.radius));
    obj.insert(QStringLiteral("threshold_mode"), n.thresholdModeWireValue());
    obj.insert(QStringLiteral("threshold"), cleanZero(n.threshold));
    obj.insert(QStringLiteral("iterations"), n.iterations);
    obj.insert(QStringLiteral("anti_ringing"), n.antiRinging);
    obj.insert(QStringLiteral("corner_boost"), cleanZero(n.cornerBoost));
    return obj;
}

QJsonObject CaptureSharpeningSettings::toStoredJson() const {
    const CaptureSharpeningSettings n = normalized();
    QJsonObject obj;
    obj.insert(QStringLiteral("enabled"), n.enabled);
    obj.insert(QStringLiteral("radiusMode"), n.radiusModeWireValue());
    obj.insert(QStringLiteral("radius"), cleanZero(n.radius));
    obj.insert(QStringLiteral("thresholdMode"), n.thresholdModeWireValue());
    obj.insert(QStringLiteral("threshold"), cleanZero(n.threshold));
    obj.insert(QStringLiteral("iterations"), n.iterations);
    obj.insert(QStringLiteral("antiRinging"), n.antiRinging);
    obj.insert(QStringLiteral("cornerBoost"), cleanZero(n.cornerBoost));
    return obj;
}

CaptureSharpeningSettings CaptureSharpeningSettings::fromJson(const QJsonObject& obj) {
    CaptureSharpeningSettings s{};
    auto pick = [&](const char* a, const char* b, const char* c) -> QJsonValue {
        if (obj.contains(QLatin1String(a))) return obj.value(QLatin1String(a));
        if (b && obj.contains(QLatin1String(b))) return obj.value(QLatin1String(b));
        if (c && obj.contains(QLatin1String(c))) return obj.value(QLatin1String(c));
        return QJsonValue::Undefined;
    };
    const QJsonValue en = pick("enabled", "Enabled", nullptr);
    if (en.isBool()) s.enabled = en.toBool(true);
    const QJsonValue rm = pick("radiusMode", "radius_mode", "RadiusMode");
    if (!rm.isUndefined()) s.radiusMode = parseRadiusModeValue(rm);
    const QJsonValue rad = pick("radius", "Radius", nullptr);
    if (rad.isDouble()) s.radius = rad.toDouble(kDefaultRadius);
    const QJsonValue tm = pick("thresholdMode", "threshold_mode", "ThresholdMode");
    if (!tm.isUndefined()) s.thresholdMode = parseThresholdModeValue(tm);
    const QJsonValue thr = pick("threshold", "Threshold", nullptr);
    if (thr.isDouble()) s.threshold = thr.toDouble(kDefaultThreshold);
    const QJsonValue it = pick("iterations", "Iterations", nullptr);
    if (it.isDouble()) s.iterations = it.toInt(kDefaultIterations);
    const QJsonValue ar = pick("antiRinging", "anti_ringing", "AntiRinging");
    if (ar.isBool()) s.antiRinging = ar.toBool(true);
    const QJsonValue cb = pick("cornerBoost", "corner_boost", "CornerBoost");
    if (cb.isDouble()) s.cornerBoost = cb.toDouble(kDefaultCornerBoost);
    return s.normalized();
}

bool CaptureSharpeningSettings::operator==(const CaptureSharpeningSettings& other) const noexcept {
    const CaptureSharpeningSettings a = normalized();
    const CaptureSharpeningSettings b = other.normalized();
    return a.enabled == b.enabled &&
           a.radiusMode == b.radiusMode &&
           std::abs(a.radius - b.radius) <= 1e-6 &&
           a.thresholdMode == b.thresholdMode &&
           std::abs(a.threshold - b.threshold) <= 1e-6 &&
           a.iterations == b.iterations &&
           a.antiRinging == b.antiRinging &&
           std::abs(a.cornerBoost - b.cornerBoost) <= 1e-6;
}

CaptureSharpeningReportInfo CaptureSharpeningReportInfo::fromNative(
    const sony2fuji_capture_sharpening_report_v1& raw
) noexcept {
    CaptureSharpeningReportInfo out{};
    out.valid = true;
    out.requested = raw.requested != 0u;
    out.eligible = raw.eligible != 0u;
    out.applied = raw.applied != 0u;
    out.autoSource = static_cast<uint32_t>(raw.auto_source);
    out.noiseTiles = raw.noise_tiles;
    out.iterations = raw.iterations;
    out.clippedPixels = raw.clipped_pixels;
    out.appliedSigma = std::isfinite(raw.applied_sigma) ? raw.applied_sigma : 0.0f;
    out.estimatedAutoSigma = std::isfinite(raw.estimated_auto_sigma) ? raw.estimated_auto_sigma : 0.0f;
    out.diffractionSigma = std::isfinite(raw.diffraction_sigma) ? raw.diffraction_sigma : 0.0f;
    out.imageSigma = std::isfinite(raw.image_sigma) ? raw.image_sigma : 0.0f;
    out.pixelPitchUm = std::isfinite(raw.pixel_pitch_um) ? raw.pixel_pitch_um : 0.0f;
    out.aperture = std::isfinite(raw.aperture) ? raw.aperture : 0.0f;
    out.cornerBoost = std::isfinite(raw.corner_boost) ? raw.corner_boost : 0.0f;
    out.meanMask = std::isfinite(raw.mean_mask) ? raw.mean_mask : 0.0f;
    return out;
}

QVariantMap CaptureSharpeningReportInfo::toVariantMap() const {
    QVariantMap m;
    m.insert(QStringLiteral("valid"), valid);
    m.insert(QStringLiteral("requested"), requested);
    m.insert(QStringLiteral("eligible"), eligible);
    m.insert(QStringLiteral("applied"), applied);
    m.insert(QStringLiteral("autoSource"), static_cast<int>(autoSource));
    m.insert(QStringLiteral("noiseTiles"), noiseTiles);
    m.insert(QStringLiteral("iterations"), iterations);
    m.insert(QStringLiteral("clippedPixels"), static_cast<qulonglong>(clippedPixels));
    m.insert(QStringLiteral("appliedSigma"), static_cast<double>(appliedSigma));
    m.insert(QStringLiteral("estimatedAutoSigma"), static_cast<double>(estimatedAutoSigma));
    m.insert(QStringLiteral("diffractionSigma"), static_cast<double>(diffractionSigma));
    m.insert(QStringLiteral("imageSigma"), static_cast<double>(imageSigma));
    m.insert(QStringLiteral("pixelPitchUm"), static_cast<double>(pixelPitchUm));
    m.insert(QStringLiteral("aperture"), static_cast<double>(aperture));
    m.insert(QStringLiteral("cornerBoost"), static_cast<double>(cornerBoost));
    m.insert(QStringLiteral("meanMask"), static_cast<double>(meanMask));
    return m;
}

CaptureSharpeningDefaults CaptureSharpeningDefaults::normalized() const {
    CaptureSharpeningDefaults out{};
    out.enabled = enabled;
    out.radiusMode = (radiusMode.compare(QStringLiteral("fixed"), Qt::CaseInsensitive) == 0 ||
                      radiusMode.compare(QStringLiteral("manual"), Qt::CaseInsensitive) == 0)
        ? QStringLiteral("fixed")
        : QStringLiteral("auto");
    const double clamped = clampD(
        radiusPx,
        CaptureSharpeningSettings::kRadiusMin,
        CaptureSharpeningSettings::kRadiusMax,
        CaptureSharpeningSettings::kDefaultRadius
    );
    out.radiusPx = std::round(clamped * 100.0) / 100.0;
    return out;
}

CaptureSharpeningSettings CaptureSharpeningDefaults::toNewRawSettings() const {
    const CaptureSharpeningDefaults norm = normalized();
    CaptureSharpeningSettings out{};
    out.enabled = norm.enabled;
    out.radiusMode = (norm.radiusMode == QStringLiteral("fixed"))
        ? CaptureSharpeningRadiusMode::Manual
        : CaptureSharpeningRadiusMode::Auto;
    out.radius = norm.radiusPx;
    return out.normalized();
}

QVariantMap CaptureSharpeningDefaults::toVariantMap() const {
    const CaptureSharpeningDefaults norm = normalized();
    QVariantMap m;
    m.insert(QStringLiteral("enabled"), norm.enabled);
    m.insert(QStringLiteral("radiusMode"), norm.radiusMode);
    m.insert(QStringLiteral("radiusPx"), norm.radiusPx);
    return m;
}

QString CaptureSharpeningDefaults::filePathForDataDir(const QString& dataDir) {
    return QDir(dataDir).filePath(QStringLiteral("capture_sharpening_defaults.json"));
}

CaptureSharpeningDefaults CaptureSharpeningDefaults::load(const QString& dataDir) {
    CaptureSharpeningDefaults def{};
    if (dataDir.isEmpty()) return def;
    const QString path = filePathForDataDir(dataDir);
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile() || fi.isSymLink() || fi.size() > 16384) {
        return def;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return def;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return def;
    const QJsonObject obj = doc.object();
    if (obj.value(QLatin1String(kEnabledKey)).isBool()) {
        def.enabled = obj.value(QLatin1String(kEnabledKey)).toBool(true);
    }
    if (obj.value(QLatin1String(kRadiusModeKey)).isString()) {
        def.radiusMode = obj.value(QLatin1String(kRadiusModeKey)).toString();
    }
    if (obj.value(QLatin1String(kRadiusPxKey)).isDouble()) {
        def.radiusPx = obj.value(QLatin1String(kRadiusPxKey)).toDouble(CaptureSharpeningSettings::kDefaultRadius);
    }
    return def.normalized();
}

bool CaptureSharpeningDefaults::save(const QString& dataDir) const {
    if (dataDir.isEmpty()) return false;
    const QString path = filePathForDataDir(dataDir);
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (QFileInfo(path).isSymLink()) return false;
    const CaptureSharpeningDefaults norm = normalized();
    QJsonObject obj;
    obj.insert(QLatin1String(kEnabledKey), norm.enabled);
    obj.insert(QLatin1String(kRadiusModeKey), norm.radiusMode);
    obj.insert(QLatin1String(kRadiusPxKey), norm.radiusPx);
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate) || sf.write(bytes) != bytes.size()) {
        return false;
    }
    return sf.commit();
}

bool CaptureSharpeningDefaults::operator==(const CaptureSharpeningDefaults& other) const noexcept {
    const CaptureSharpeningDefaults a = normalized();
    const CaptureSharpeningDefaults b = other.normalized();
    return a.enabled == b.enabled &&
           a.radiusMode == b.radiusMode &&
           std::abs(a.radiusPx - b.radiusPx) <= 1e-6;
}

SharpenV2State SharpenV2State::normalized() const noexcept {
    SharpenV2State out{};
    out.luminanceV2 = luminanceV2;
    out.radius = clampF(radius, 0.5f, 3.0f, 1.0f);
    out.detail = clampF(detail, 0.0f, 100.0f, 25.0f);
    out.masking = clampF(masking, 0.0f, 100.0f, 0.0f);
    return out;
}

bool SharpenV2State::isDefault() const noexcept {
    const SharpenV2State n = normalized();
    return !n.luminanceV2 &&
           std::abs(n.radius - 1.0f) <= 1e-5f &&
           std::abs(n.detail - 25.0f) <= 1e-5f &&
           std::abs(n.masking) <= 1e-5f;
}

bool SharpenV2State::operator==(const SharpenV2State& other) const noexcept {
    const SharpenV2State a = normalized();
    const SharpenV2State b = other.normalized();
    return a.luminanceV2 == b.luminanceV2 &&
           floatBitsEq(a.radius, b.radius) &&
           floatBitsEq(a.detail, b.detail) &&
           floatBitsEq(a.masking, b.masking);
}

bool WaveletDenoiseState::waveletAvailable() noexcept {
    return sony2fuji_wavelet_denoise_available() != 0;
}

WaveletDenoiseState WaveletDenoiseState::newRawDefault(std::optional<bool> available) noexcept {
    if (!available.value_or(waveletAvailable())) {
        return legacyDefault();
    }
    WaveletDenoiseState out{};
    out.enabled = rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultEnabled;
    out.luma = static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultLuma);
    out.chroma = static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultChroma);
    out.coarse = static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultCoarse);
    return out.normalized();
}

WaveletDenoiseState WaveletDenoiseState::baseline(
    uint32_t processingVersion,
    bool isRaster,
    bool isX3f,
    bool isHdr,
    std::optional<bool> available
) noexcept {
    if (processingVersion < static_cast<uint32_t>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultMinProcessingVersion) ||
        isRaster || isX3f || isHdr) {
        return legacyDefault();
    }
    return newRawDefault(available);
}

WaveletDenoiseState WaveletDenoiseState::normalized() const noexcept {
    WaveletDenoiseState out{};
    out.enabled = enabled;
    out.luma = clampF(luma, 0.0f, 100.0f, 0.0f);
    out.chroma = clampF(chroma, 0.0f, 100.0f, 46.0f);
    out.coarse = clampF(coarse, 0.0f, 100.0f, 50.0f);
    return out;
}

bool WaveletDenoiseState::isDefault() const noexcept {
    const WaveletDenoiseState n = normalized();
    return !n.enabled &&
           std::abs(n.luma) <= 1e-5f &&
           std::abs(n.chroma - 46.0f) <= 1e-5f &&
           std::abs(n.coarse - 50.0f) <= 1e-5f;
}

bool WaveletDenoiseState::isLightPreset() const noexcept {
    const WaveletDenoiseState n = normalized();
    return std::abs(n.luma - static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultLuma)) <= 1e-4f &&
           std::abs(n.chroma - static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultChroma)) <= 1e-4f &&
           std::abs(n.coarse - static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultCoarse)) <= 1e-4f;
}

QString WaveletDenoiseState::presetName() const {
    const WaveletDenoiseState n = normalized();
    if (std::abs(n.luma) <= 1e-4f && std::abs(n.chroma - 46.0f) <= 1e-4f && std::abs(n.coarse - 50.0f) <= 1e-4f) {
        return QStringLiteral("detail");
    }
    if (std::abs(n.luma - 10.0f) <= 1e-4f && std::abs(n.chroma - 72.0f) <= 1e-4f && std::abs(n.coarse - 100.0f) <= 1e-4f) {
        return QStringLiteral("clean");
    }
    return QStringLiteral("custom");
}

QString WaveletDenoiseState::displayPresetName() const {
    return isLightPreset() ? QStringLiteral("light") : presetName();
}

void WaveletDenoiseState::applyPreset(const QString& preset) {
    if (preset == QStringLiteral("light")) {
        enabled = true;
        luma = static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultLuma);
        chroma = static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultChroma);
        coarse = static_cast<float>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultCoarse);
    } else if (preset == QStringLiteral("detail")) {
        enabled = true;
        luma = 0.0f;
        chroma = 46.0f;
        coarse = 50.0f;
    } else if (preset == QStringLiteral("clean")) {
        enabled = true;
        luma = 10.0f;
        chroma = 72.0f;
        coarse = 100.0f;
    }
}

bool WaveletDenoiseState::operator==(const WaveletDenoiseState& other) const noexcept {
    const WaveletDenoiseState a = normalized();
    const WaveletDenoiseState b = other.normalized();
    return a.enabled == b.enabled &&
           floatBitsEq(a.luma, b.luma) &&
           floatBitsEq(a.chroma, b.chroma) &&
           floatBitsEq(a.coarse, b.coarse);
}

EffectsState EffectsState::normalized() const noexcept {
    EffectsState o{};
    o.clarity = clampF(clarity, -100.0f, 100.0f, 0.0f);
    o.dehaze = clampF(dehaze, -100.0f, 100.0f, 0.0f);
    o.texture = clampF(texture, -100.0f, 100.0f, 0.0f);
    o.vignetteAmount = clampF(vignetteAmount, -100.0f, 100.0f, 0.0f);
    o.vignetteMidpoint = clampF(vignetteMidpoint, 0.0f, 100.0f, 50.0f);
    o.vignetteRoundness = clampF(vignetteRoundness, -100.0f, 100.0f, 0.0f);
    o.vignetteFeather = clampF(vignetteFeather, 0.0f, 100.0f, 50.0f);
    o.vignetteHighlights = clampF(vignetteHighlights, 0.0f, 100.0f, 0.0f);
    o.grainAmount = clampF(grainAmount, 0.0f, 100.0f, 0.0f);
    o.grainSize = clampF(grainSize, 0.0f, 100.0f, 25.0f);
    o.grainRoughness = clampF(grainRoughness, 0.0f, 100.0f, 50.0f);
    o.grainToneCurve = (grainToneCurve == 1u) ? 1u : 0u;
    o.grainFormatPreset = (grainFormatPreset <= 2u) ? grainFormatPreset : 0u;
    o.halationAmount = clampF(halationAmount, 0.0f, 100.0f, 0.0f);
    o.halationThreshold = clampF(halationThreshold, 0.0f, 100.0f, 75.0f);
    o.halationRadius = clampF(halationRadius, 0.0f, 100.0f, 35.0f);
    o.halationHue = clampF(halationHue, -100.0f, 100.0f, 0.0f);
    o.bloomAmount = clampF(bloomAmount, 0.0f, 100.0f, 0.0f);
    o.bloomThreshold = clampF(bloomThreshold, 0.0f, 100.0f, 70.0f);
    o.bloomRadius = clampF(bloomRadius, 0.0f, 100.0f, 40.0f);
    return o;
}

bool EffectsState::isAtmosphereDefault() const noexcept {
    const EffectsState n = normalized();
    return std::abs(n.clarity) <= 1e-5f && std::abs(n.dehaze) <= 1e-5f && std::abs(n.texture) <= 1e-5f;
}

bool EffectsState::isVignetteDefault() const noexcept {
    const EffectsState n = normalized();
    return std::abs(n.vignetteAmount) <= 1e-5f &&
           std::abs(n.vignetteMidpoint - 50.0f) <= 1e-5f &&
           std::abs(n.vignetteRoundness) <= 1e-5f &&
           std::abs(n.vignetteFeather - 50.0f) <= 1e-5f &&
           std::abs(n.vignetteHighlights) <= 1e-5f;
}

bool EffectsState::isGrainDefault() const noexcept {
    const EffectsState n = normalized();
    return std::abs(n.grainAmount) <= 1e-5f &&
           std::abs(n.grainSize - 25.0f) <= 1e-5f &&
           std::abs(n.grainRoughness - 50.0f) <= 1e-5f &&
           n.grainToneCurve == 0u &&
           n.grainFormatPreset == 0u;
}

bool EffectsState::isHalationDefault() const noexcept {
    const EffectsState n = normalized();
    return std::abs(n.halationAmount) <= 1e-5f &&
           std::abs(n.halationThreshold - 75.0f) <= 1e-5f &&
           std::abs(n.halationRadius - 35.0f) <= 1e-5f &&
           std::abs(n.halationHue) <= 1e-5f;
}

bool EffectsState::isBloomDefault() const noexcept {
    const EffectsState n = normalized();
    return std::abs(n.bloomAmount) <= 1e-5f &&
           std::abs(n.bloomThreshold - 70.0f) <= 1e-5f &&
           std::abs(n.bloomRadius - 40.0f) <= 1e-5f;
}

bool EffectsState::hasV14Extensions() const noexcept {
    const EffectsState n = normalized();
    return std::abs(n.texture) > 1e-5f ||
           n.grainToneCurve != 0u ||
           n.grainFormatPreset != 0u ||
           !n.isFilmOpticsDefault();
}

bool EffectsState::isDefault() const noexcept {
    return isAtmosphereDefault() && isVignetteDefault() && isGrainDefault() && isFilmOpticsDefault();
}

void EffectsState::resetAtmosphere() noexcept {
    clarity = 0.0f;
    dehaze = 0.0f;
    texture = 0.0f;
}

void EffectsState::resetVignette() noexcept {
    vignetteAmount = 0.0f;
    vignetteMidpoint = 50.0f;
    vignetteRoundness = 0.0f;
    vignetteFeather = 50.0f;
    vignetteHighlights = 0.0f;
}

void EffectsState::resetGrain() noexcept {
    grainAmount = 0.0f;
    grainSize = 25.0f;
    grainRoughness = 50.0f;
    grainToneCurve = 0u;
    grainFormatPreset = 0u;
}

void EffectsState::resetHalation() noexcept {
    halationAmount = 0.0f;
    halationThreshold = 75.0f;
    halationRadius = 35.0f;
    halationHue = 0.0f;
}

void EffectsState::resetBloom() noexcept {
    bloomAmount = 0.0f;
    bloomThreshold = 70.0f;
    bloomRadius = 40.0f;
}

void EffectsState::applyGrainFormatPreset(uint32_t preset) noexcept {
    if (preset == 1u) {
        grainFormatPreset = 1u;
        grainSize = 18.0f;
        grainRoughness = 65.0f;
    } else if (preset == 2u) {
        grainFormatPreset = 2u;
        grainSize = 34.0f;
        grainRoughness = 22.0f;
    } else {
        grainFormatPreset = 0u;
    }
}

void EffectsState::syncGrainFormatPresetAfterManualEdit() noexcept {
    if (grainFormatPreset == 1u &&
        (std::abs(grainSize - 18.0f) > 1e-4f || std::abs(grainRoughness - 65.0f) > 1e-4f)) {
        grainFormatPreset = 0u;
    } else if (grainFormatPreset == 2u &&
               (std::abs(grainSize - 34.0f) > 1e-4f || std::abs(grainRoughness - 22.0f) > 1e-4f)) {
        grainFormatPreset = 0u;
    }
}

QString EffectsState::grainToneCurveWireValue(uint32_t v) {
    return (v == 1u) ? QStringLiteral("negative_asymmetric") : QStringLiteral("legacy");
}

uint32_t EffectsState::parseGrainToneCurve(const QString& s) noexcept {
    return (s == QStringLiteral("negative_asymmetric")) ? 1u : 0u;
}

QString EffectsState::grainFormatPresetWireValue(uint32_t v) {
    if (v == 1u) return QStringLiteral("135");
    if (v == 2u) return QStringLiteral("120");
    return QStringLiteral("custom");
}

uint32_t EffectsState::parseGrainFormatPreset(const QString& s) noexcept {
    if (s == QStringLiteral("135")) return 1u;
    if (s == QStringLiteral("120")) return 2u;
    return 0u;
}

bool EffectsState::operator==(const EffectsState& other) const noexcept {
    const EffectsState a = normalized();
    const EffectsState b = other.normalized();
    return floatBitsEq(a.clarity, b.clarity) &&
           floatBitsEq(a.dehaze, b.dehaze) &&
           floatBitsEq(a.texture, b.texture) &&
           floatBitsEq(a.vignetteAmount, b.vignetteAmount) &&
           floatBitsEq(a.vignetteMidpoint, b.vignetteMidpoint) &&
           floatBitsEq(a.vignetteRoundness, b.vignetteRoundness) &&
           floatBitsEq(a.vignetteFeather, b.vignetteFeather) &&
           floatBitsEq(a.vignetteHighlights, b.vignetteHighlights) &&
           floatBitsEq(a.grainAmount, b.grainAmount) &&
           floatBitsEq(a.grainSize, b.grainSize) &&
           floatBitsEq(a.grainRoughness, b.grainRoughness) &&
           a.grainToneCurve == b.grainToneCurve &&
           a.grainFormatPreset == b.grainFormatPreset &&
           floatBitsEq(a.halationAmount, b.halationAmount) &&
           floatBitsEq(a.halationThreshold, b.halationThreshold) &&
           floatBitsEq(a.halationRadius, b.halationRadius) &&
           floatBitsEq(a.halationHue, b.halationHue) &&
           floatBitsEq(a.bloomAmount, b.bloomAmount) &&
           floatBitsEq(a.bloomThreshold, b.bloomThreshold) &&
           floatBitsEq(a.bloomRadius, b.bloomRadius);
}

}  // namespace rawlab
