#include "CatalogModels.h"
#include "LocalizedText.h"
#include "Generated/Catalog.g.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>

namespace rawlab {
namespace {

double clampFinite(double v, double lo, double hi, double fallback) {
    if (!std::isfinite(v)) return fallback;
    return std::clamp(v, lo, hi);
}

QString readStr(const QJsonObject& obj, const QString& key, const QString& def) {
    const QJsonValue v = obj.value(key);
    return v.isString() ? v.toString() : def;
}

bool readBool(const QJsonObject& obj, const QString& key, bool def) {
    const QJsonValue v = obj.value(key);
    return v.isBool() ? v.toBool() : def;
}

double readNum(const QJsonObject& obj, const QString& key, double def, double lo, double hi) {
    const QJsonValue v = obj.value(key);
    return v.isDouble() ? clampFinite(v.toDouble(), lo, hi, def) : def;
}

QJsonObject collectUnknown(const QJsonObject& src, const QSet<QString>& known) {
    QJsonObject out;
    for (auto it = src.constBegin(); it != src.constEnd(); ++it) {
        if (!known.contains(it.key())) {
            out.insert(it.key(), it.value());
        }
    }
    return out;
}

}  // namespace

bool RecipeOverlayState::operator==(const RecipeOverlayState& other) const noexcept {
    return id == other.id &&
           std::abs(exposure - other.exposure) <= 1e-6 &&
           std::abs(highlights - other.highlights) <= 1e-6 &&
           std::abs(shadows - other.shadows) <= 1e-6 &&
           std::abs(tint - other.tint) <= 1e-5;
}

QJsonObject RecipeOverlayState::toJson() const {
    auto nz = [](double v) { return v == 0.0 ? 0.0 : v; };
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("exposure"), nz(clampFinite(exposure, -5.0, 5.0, 0.0)));
    obj.insert(QStringLiteral("highlights"), nz(clampFinite(highlights, -1.0, 1.0, 0.0)));
    obj.insert(QStringLiteral("shadows"), nz(clampFinite(shadows, -1.0, 1.0, 0.0)));
    obj.insert(QStringLiteral("tint"), nz(clampFinite(tint, -150.0, 150.0, 0.0)));
    return obj;
}

QVariantMap RecipeOverlayState::toVariantMap() const {
    return toJson().toVariantMap();
}

std::optional<RecipeOverlayState> RecipeOverlayState::fromJson(const QJsonObject& obj) {
    if (!obj.value(QStringLiteral("id")).isString()) return std::nullopt;
    const QString idVal = obj.value(QStringLiteral("id")).toString();
    if (idVal.isEmpty()) return std::nullopt;
    auto readStrict = [&](const QString& key, double lo, double hi, double& dst) -> bool {
        const QJsonValue v = obj.value(key);
        if (!v.isDouble()) return false;
        const double d = v.toDouble();
        if (!std::isfinite(d) || d < lo || d > hi) return false;
        dst = (d == 0.0) ? 0.0 : d;
        return true;
    };
    RecipeOverlayState out;
    out.id = idVal;
    if (!readStrict(QStringLiteral("exposure"), -5.0, 5.0, out.exposure) ||
        !readStrict(QStringLiteral("highlights"), -1.0, 1.0, out.highlights) ||
        !readStrict(QStringLiteral("shadows"), -1.0, 1.0, out.shadows) ||
        !readStrict(QStringLiteral("tint"), -150.0, 150.0, out.tint)) {
        return std::nullopt;
    }
    return out;
}

RecipeOverlayState RecipeOverlayState::fromMasterRecipe(const MasterRecipeInfo& recipe) {
    auto nz = [](double v) { return v == 0.0 ? 0.0 : v; };
    RecipeOverlayState out;
    out.id = recipe.id;
    out.exposure = nz(clampFinite(recipe.exposureDelta, -5.0, 5.0, 0.0));
    out.highlights = nz(clampFinite(-recipe.highlightsDelta / 100.0, -1.0, 1.0, 0.0));
    out.shadows = nz(clampFinite(recipe.shadowsDelta / 100.0, -1.0, 1.0, 0.0));
    out.tint = nz(clampFinite(recipe.tintDelta, -150.0, 150.0, 0.0));
    return out;
}

bool AnalogDiffusionState::isDefault() const {
    return !enabled &&
           family == QStringLiteral("Shadow-Retaining Mist") &&
           preset == QStringLiteral("Light 1/4") &&
           std::abs(intensity - 1.0) <= 1e-9 &&
           !focalMm.has_value() &&
           edgeMode == QStringLiteral("mirrored") &&
           std::abs(edgeGain - 1.0) <= 1e-9 &&
           std::abs(highlightBoostEv) <= 1e-9 &&
           !highlightRecoveryEnabled &&
           std::abs(highlightRecoveryRadius - 8.0) <= 1e-9 &&
           std::abs(highlightRecoverySaturation - 2.0) <= 1e-9 &&
           std::abs(highlightRecoveryClipStart - 0.95) <= 1e-9 &&
           unknownRoot.isEmpty() &&
           unknownRecovery.isEmpty();
}

QJsonObject AnalogDiffusionState::toJson(bool includeUnknown) const {
    QJsonObject obj = includeUnknown ? unknownRoot : QJsonObject{};
    obj.insert(QStringLiteral("enabled"), enabled);
    obj.insert(QStringLiteral("family"), family);
    obj.insert(QStringLiteral("preset"), preset);
    obj.insert(QStringLiteral("intensity"), clampFinite(intensity, 0.0, 3.0, 1.0));
    if (focalMm.has_value() && std::isfinite(*focalMm)) {
        obj.insert(QStringLiteral("focal_mm"), clampFinite(*focalMm, 12.0, 300.0, 50.0));
    } else {
        obj.remove(QStringLiteral("focal_mm"));
    }
    const QString edge = (edgeMode == QStringLiteral("repeated") || edgeMode == QStringLiteral("vignette"))
        ? edgeMode
        : QStringLiteral("mirrored");
    obj.insert(QStringLiteral("edge_mode"), edge);
    obj.insert(QStringLiteral("edge_gain"), clampFinite(edgeGain, 0.0, 3.0, 1.0));
    obj.insert(QStringLiteral("highlight_boost_ev"), clampFinite(highlightBoostEv, 0.0, 4.0, 0.0));

    QJsonObject hr = includeUnknown ? unknownRecovery : QJsonObject{};
    hr.insert(QStringLiteral("enabled"), highlightRecoveryEnabled);
    hr.insert(QStringLiteral("radius"), clampFinite(highlightRecoveryRadius, 1.0, 32.0, 8.0));
    hr.insert(QStringLiteral("saturation"), clampFinite(highlightRecoverySaturation, 0.0, 3.0, 2.0));
    hr.insert(QStringLiteral("clip_start"), clampFinite(highlightRecoveryClipStart, 0.5, 8.0, 0.95));
    obj.insert(QStringLiteral("highlight_recovery"), hr);
    return obj;
}

QVariantMap AnalogDiffusionState::toVariantMap() const {
    return toJson().toVariantMap();
}

AnalogDiffusionState AnalogDiffusionState::fromJson(const QJsonObject& obj) {
    static const QSet<QString> kRootKeys = {
        QStringLiteral("enabled"), QStringLiteral("family"), QStringLiteral("preset"),
        QStringLiteral("intensity"), QStringLiteral("focal_mm"), QStringLiteral("edge_mode"),
        QStringLiteral("edge_gain"), QStringLiteral("highlight_boost_ev"), QStringLiteral("highlight_recovery")
    };
    static const QSet<QString> kHrKeys = {
        QStringLiteral("enabled"), QStringLiteral("radius"),
        QStringLiteral("saturation"), QStringLiteral("clip_start")
    };
    AnalogDiffusionState out{};
    out.enabled = readBool(obj, QStringLiteral("enabled"), false);
    out.family = readStr(obj, QStringLiteral("family"), out.family);
    out.preset = readStr(obj, QStringLiteral("preset"), out.preset);
    out.intensity = readNum(obj, QStringLiteral("intensity"), 1.0, 0.0, 3.0);
    if (obj.value(QStringLiteral("focal_mm")).isDouble()) {
        const double f = obj.value(QStringLiteral("focal_mm")).toDouble();
        if (std::isfinite(f) && f > 1.0) {
            out.focalMm = std::clamp(f, 12.0, 300.0);
        }
    }
    const QString edge = readStr(obj, QStringLiteral("edge_mode"), QStringLiteral("mirrored"));
    out.edgeMode = (edge == QStringLiteral("repeated") || edge == QStringLiteral("vignette"))
        ? edge
        : QStringLiteral("mirrored");
    out.edgeGain = readNum(obj, QStringLiteral("edge_gain"), 1.0, 0.0, 3.0);
    out.highlightBoostEv = readNum(obj, QStringLiteral("highlight_boost_ev"), 0.0, 0.0, 4.0);
    out.unknownRoot = collectUnknown(obj, kRootKeys);

    if (obj.value(QStringLiteral("highlight_recovery")).isObject()) {
        const QJsonObject hr = obj.value(QStringLiteral("highlight_recovery")).toObject();
        out.highlightRecoveryEnabled = readBool(hr, QStringLiteral("enabled"), false);
        out.highlightRecoveryRadius = readNum(hr, QStringLiteral("radius"), 8.0, 1.0, 32.0);
        out.highlightRecoverySaturation = readNum(hr, QStringLiteral("saturation"), 2.0, 0.0, 3.0);
        out.highlightRecoveryClipStart = readNum(hr, QStringLiteral("clip_start"), 0.95, 0.5, 8.0);
        out.unknownRecovery = collectUnknown(hr, kHrKeys);
    }
    return out;
}

AnalogDiffusionState AnalogDiffusionState::fromVariantMap(
    const QVariantMap& map,
    const AnalogDiffusionState& fallback
) {
    QJsonObject merged = fallback.toJson();
    const QJsonObject patch = QJsonObject::fromVariantMap(map);
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        if (it.value().isObject() && merged.value(it.key()).isObject()) {
            QJsonObject sub = merged.value(it.key()).toObject();
            const QJsonObject subPatch = it.value().toObject();
            for (auto sit = subPatch.constBegin(); sit != subPatch.constEnd(); ++sit) {
                sub.insert(sit.key(), sit.value());
            }
            merged.insert(it.key(), sub);
        } else {
            merged.insert(it.key(), it.value());
        }
    }
    return fromJson(merged);
}

bool AnalogFilmState::isDefault() const {
    return !enabled &&
           stock == QStringLiteral("Portra 160") &&
           printProfile == QStringLiteral("auto") &&
           format == QStringLiteral("35mm") &&
           std::abs(strength - 1.0) <= 1e-9 &&
           std::abs(exposureEv) <= 1e-9 &&
           !halationEnabled &&
           !grainEnabled &&
           !grainChromaCoupling.has_value() &&
           !grainSeed.has_value() &&
           std::abs(labVibrance) <= 1e-9 &&
           std::abs(labDensity) <= 1e-9 &&
           std::abs(labSeparation) <= 1e-9 &&
           !acutanceEnabled &&
           outputMode == QStringLiteral("print") &&
           std::abs(scanExposureEv) <= 1e-9 &&
           std::abs(scanContrast - 1.0) <= 1e-9 &&
           std::abs(scanCyan) <= 1e-9 &&
           std::abs(scanMagenta) <= 1e-9 &&
           std::abs(scanYellow) <= 1e-9 &&
           scanAutoWb == QStringLiteral("off") &&
           unknownRoot.isEmpty() &&
           unknownHalation.isEmpty() &&
           unknownGrain.isEmpty() &&
           unknownLab.isEmpty() &&
           unknownAcutance.isEmpty() &&
           unknownNegativeScan.isEmpty();
}

QJsonObject AnalogFilmState::toJson(bool includeUnknown) const {
    QJsonObject obj = includeUnknown ? unknownRoot : QJsonObject{};
    obj.insert(QStringLiteral("enabled"), enabled);
    obj.insert(QStringLiteral("stock"), stock);
    obj.insert(QStringLiteral("print_profile"), printProfile);
    obj.insert(QStringLiteral("format"), format);
    obj.insert(QStringLiteral("strength"), clampFinite(strength, 0.0, 1.0, 1.0));
    obj.insert(QStringLiteral("exposure_ev"), clampFinite(exposureEv, -4.0, 4.0, 0.0));

    QJsonObject hal = includeUnknown ? unknownHalation : QJsonObject{};
    hal.insert(QStringLiteral("enabled"), halationEnabled);
    hal.insert(QStringLiteral("amount"), clampFinite(halationAmount, 0.0, 2.5, 0.65));
    hal.insert(QStringLiteral("threshold_ev"), clampFinite(halationThresholdEv, -1.0, 5.0, 1.6));
    hal.insert(QStringLiteral("radius_scale"), clampFinite(halationRadiusScale, 0.25, 4.0, 1.0));
    hal.insert(QStringLiteral("amber_ratio"), clampFinite(halationAmberRatio, 0.0, 1.0, 0.26));
    obj.insert(QStringLiteral("halation"), hal);

    QJsonObject gr = includeUnknown ? unknownGrain : QJsonObject{};
    gr.insert(QStringLiteral("enabled"), grainEnabled);
    gr.insert(QStringLiteral("amount"), clampFinite(grainAmount, 0.0, 2.5, 1.0));
    gr.insert(QStringLiteral("iso"), clampFinite(grainIso, 0.0, 6400.0, 0.0));
    if (grainChromaCoupling.has_value() && std::isfinite(*grainChromaCoupling)) {
        gr.insert(QStringLiteral("chroma_coupling"), clampFinite(*grainChromaCoupling, 0.0, 1.0, 0.0));
    } else {
        gr.remove(QStringLiteral("chroma_coupling"));
    }
    gr.insert(QStringLiteral("exposure_coupling"), clampFinite(grainExposureCoupling, 0.0, 2.0, 1.0));
    if (grainSeed.has_value()) {
        gr.insert(QStringLiteral("seed"), static_cast<qint64>(*grainSeed));
    } else {
        gr.remove(QStringLiteral("seed"));
    }
    obj.insert(QStringLiteral("grain"), gr);

    QJsonObject lb = includeUnknown ? unknownLab : QJsonObject{};
    lb.insert(QStringLiteral("vibrance"), clampFinite(labVibrance, -1.0, 1.0, 0.0));
    lb.insert(QStringLiteral("density"), clampFinite(labDensity, -1.0, 1.0, 0.0));
    lb.insert(QStringLiteral("separation"), clampFinite(labSeparation, -1.0, 1.0, 0.0));
    obj.insert(QStringLiteral("lab"), lb);

    QJsonObject ac = includeUnknown ? unknownAcutance : QJsonObject{};
    ac.insert(QStringLiteral("enabled"), acutanceEnabled);
    ac.insert(QStringLiteral("amount"), clampFinite(acutanceAmount, 0.0, 1.5, 0.25));
    ac.insert(QStringLiteral("radius"), clampFinite(acutanceRadius, 0.4, 6.0, 1.5));
    ac.insert(QStringLiteral("ringing"), clampFinite(acutanceRinging, 0.0, 1.0, 0.25));
    obj.insert(QStringLiteral("acutance"), ac);

    if (usesNegativeScan()) {
        obj.insert(QStringLiteral("output_mode"), QStringLiteral("negative_scan"));
        QJsonObject ns = includeUnknown ? unknownNegativeScan : QJsonObject{};
        ns.insert(QStringLiteral("red_nm"), clampFinite(scanRedNm, 590.0, 700.0, 650.0));
        ns.insert(QStringLiteral("green_nm"), clampFinite(scanGreenNm, 500.0, 590.0, 545.0));
        ns.insert(QStringLiteral("blue_nm"), clampFinite(scanBlueNm, 410.0, 495.0, 450.0));
        ns.insert(QStringLiteral("bandwidth_nm"), clampFinite(scanBandwidthNm, 10.0, 100.0, 40.0));
        ns.insert(
            QStringLiteral("auto_wb"),
            scanAutoWb == QStringLiteral("smaller_cast") ? QStringLiteral("smaller_cast") : QStringLiteral("off")
        );
        ns.insert(QStringLiteral("exposure_ev"), clampFinite(scanExposureEv, -4.0, 4.0, 0.0));
        ns.insert(QStringLiteral("contrast"), clampFinite(scanContrast, 0.5, 2.0, 1.0));
        ns.insert(QStringLiteral("cyan"), clampFinite(scanCyan, -1.0, 1.0, 0.0));
        ns.insert(QStringLiteral("magenta"), clampFinite(scanMagenta, -1.0, 1.0, 0.0));
        ns.insert(QStringLiteral("yellow"), clampFinite(scanYellow, -1.0, 1.0, 0.0));
        obj.insert(QStringLiteral("negative_scan"), ns);
    } else {
        obj.remove(QStringLiteral("output_mode"));
        obj.remove(QStringLiteral("negative_scan"));
    }
    return obj;
}

QVariantMap AnalogFilmState::toVariantMap() const {
    QVariantMap out = toJson().toVariantMap();
    if (!out.contains(QStringLiteral("output_mode"))) {
        out.insert(QStringLiteral("output_mode"), QStringLiteral("print"));
    }
    if (!out.contains(QStringLiteral("negative_scan"))) {
        QVariantMap ns;
        ns.insert(QStringLiteral("red_nm"), scanRedNm);
        ns.insert(QStringLiteral("green_nm"), scanGreenNm);
        ns.insert(QStringLiteral("blue_nm"), scanBlueNm);
        ns.insert(QStringLiteral("bandwidth_nm"), scanBandwidthNm);
        ns.insert(QStringLiteral("auto_wb"), scanAutoWb);
        ns.insert(QStringLiteral("exposure_ev"), scanExposureEv);
        ns.insert(QStringLiteral("contrast"), scanContrast);
        ns.insert(QStringLiteral("cyan"), scanCyan);
        ns.insert(QStringLiteral("magenta"), scanMagenta);
        ns.insert(QStringLiteral("yellow"), scanYellow);
        out.insert(QStringLiteral("negative_scan"), ns);
    }
    return out;
}

AnalogFilmState AnalogFilmState::fromJson(const QJsonObject& obj) {
    static const QSet<QString> kRootKeys = {
        QStringLiteral("enabled"), QStringLiteral("stock"), QStringLiteral("print_profile"),
        QStringLiteral("format"), QStringLiteral("strength"), QStringLiteral("exposure_ev"),
        QStringLiteral("halation"), QStringLiteral("grain"), QStringLiteral("lab"),
        QStringLiteral("acutance"), QStringLiteral("output_mode"), QStringLiteral("negative_scan")
    };
    static const QSet<QString> kHalKeys = {
        QStringLiteral("enabled"), QStringLiteral("amount"), QStringLiteral("threshold_ev"),
        QStringLiteral("radius_scale"), QStringLiteral("amber_ratio")
    };
    static const QSet<QString> kGrainKeys = {
        QStringLiteral("enabled"), QStringLiteral("amount"), QStringLiteral("iso"),
        QStringLiteral("chroma_coupling"), QStringLiteral("exposure_coupling"), QStringLiteral("seed")
    };
    static const QSet<QString> kLabKeys = {
        QStringLiteral("vibrance"), QStringLiteral("density"), QStringLiteral("separation")
    };
    static const QSet<QString> kAcKeys = {
        QStringLiteral("enabled"), QStringLiteral("amount"), QStringLiteral("radius"), QStringLiteral("ringing")
    };
    static const QSet<QString> kNsKeys = {
        QStringLiteral("red_nm"), QStringLiteral("green_nm"), QStringLiteral("blue_nm"),
        QStringLiteral("bandwidth_nm"), QStringLiteral("auto_wb"), QStringLiteral("exposure_ev"),
        QStringLiteral("contrast"), QStringLiteral("cyan"), QStringLiteral("magenta"), QStringLiteral("yellow")
    };

    AnalogFilmState out{};
    out.enabled = readBool(obj, QStringLiteral("enabled"), false);
    out.stock = readStr(obj, QStringLiteral("stock"), out.stock);
    out.printProfile = readStr(obj, QStringLiteral("print_profile"), out.printProfile);
    out.format = readStr(obj, QStringLiteral("format"), out.format);
    out.strength = readNum(obj, QStringLiteral("strength"), 1.0, 0.0, 1.0);
    out.exposureEv = readNum(obj, QStringLiteral("exposure_ev"), 0.0, -4.0, 4.0);
    out.outputMode = readStr(obj, QStringLiteral("output_mode"), QStringLiteral("print")) == QStringLiteral("negative_scan")
        ? QStringLiteral("negative_scan")
        : QStringLiteral("print");
    out.unknownRoot = collectUnknown(obj, kRootKeys);

    if (obj.value(QStringLiteral("halation")).isObject()) {
        const QJsonObject h = obj.value(QStringLiteral("halation")).toObject();
        out.halationEnabled = readBool(h, QStringLiteral("enabled"), false);
        out.halationAmount = readNum(h, QStringLiteral("amount"), 0.65, 0.0, 2.5);
        out.halationThresholdEv = readNum(h, QStringLiteral("threshold_ev"), 1.6, -1.0, 5.0);
        out.halationRadiusScale = readNum(h, QStringLiteral("radius_scale"), 1.0, 0.25, 4.0);
        out.halationAmberRatio = readNum(h, QStringLiteral("amber_ratio"), 0.26, 0.0, 1.0);
        out.unknownHalation = collectUnknown(h, kHalKeys);
    }
    if (obj.value(QStringLiteral("grain")).isObject()) {
        const QJsonObject g = obj.value(QStringLiteral("grain")).toObject();
        out.grainEnabled = readBool(g, QStringLiteral("enabled"), false);
        out.grainAmount = readNum(g, QStringLiteral("amount"), 1.0, 0.0, 2.5);
        out.grainIso = readNum(g, QStringLiteral("iso"), 0.0, 0.0, 6400.0);
        if (g.value(QStringLiteral("chroma_coupling")).isDouble()) {
            const double cc = g.value(QStringLiteral("chroma_coupling")).toDouble();
            if (std::isfinite(cc)) out.grainChromaCoupling = std::clamp(cc, 0.0, 1.0);
        }
        out.grainExposureCoupling = readNum(g, QStringLiteral("exposure_coupling"), 1.0, 0.0, 2.0);
        if (g.value(QStringLiteral("seed")).isDouble()) {
            const double sd = g.value(QStringLiteral("seed")).toDouble();
            if (std::isfinite(sd) && sd >= 0.0 && sd <= 4294967295.0) {
                out.grainSeed = static_cast<uint32_t>(std::llround(sd));
            }
        }
        out.unknownGrain = collectUnknown(g, kGrainKeys);
    }
    if (obj.value(QStringLiteral("lab")).isObject()) {
        const QJsonObject l = obj.value(QStringLiteral("lab")).toObject();
        out.labVibrance = readNum(l, QStringLiteral("vibrance"), 0.0, -1.0, 1.0);
        out.labDensity = readNum(l, QStringLiteral("density"), 0.0, -1.0, 1.0);
        out.labSeparation = readNum(l, QStringLiteral("separation"), 0.0, -1.0, 1.0);
        out.unknownLab = collectUnknown(l, kLabKeys);
    }
    if (obj.value(QStringLiteral("acutance")).isObject()) {
        const QJsonObject a = obj.value(QStringLiteral("acutance")).toObject();
        out.acutanceEnabled = readBool(a, QStringLiteral("enabled"), false);
        out.acutanceAmount = readNum(a, QStringLiteral("amount"), 0.25, 0.0, 1.5);
        out.acutanceRadius = readNum(a, QStringLiteral("radius"), 1.5, 0.4, 6.0);
        out.acutanceRinging = readNum(a, QStringLiteral("ringing"), 0.25, 0.0, 1.0);
        out.unknownAcutance = collectUnknown(a, kAcKeys);
    }
    if (obj.value(QStringLiteral("negative_scan")).isObject()) {
        const QJsonObject ns = obj.value(QStringLiteral("negative_scan")).toObject();
        out.scanRedNm = readNum(ns, QStringLiteral("red_nm"), 650.0, 590.0, 700.0);
        out.scanGreenNm = readNum(ns, QStringLiteral("green_nm"), 545.0, 500.0, 590.0);
        out.scanBlueNm = readNum(ns, QStringLiteral("blue_nm"), 450.0, 410.0, 495.0);
        out.scanBandwidthNm = readNum(ns, QStringLiteral("bandwidth_nm"), 40.0, 10.0, 100.0);
        out.scanAutoWb = readStr(ns, QStringLiteral("auto_wb"), QStringLiteral("off"));
        out.scanExposureEv = readNum(ns, QStringLiteral("exposure_ev"), 0.0, -4.0, 4.0);
        out.scanContrast = readNum(ns, QStringLiteral("contrast"), 1.0, 0.5, 2.0);
        out.scanCyan = readNum(ns, QStringLiteral("cyan"), 0.0, -1.0, 1.0);
        out.scanMagenta = readNum(ns, QStringLiteral("magenta"), 0.0, -1.0, 1.0);
        out.scanYellow = readNum(ns, QStringLiteral("yellow"), 0.0, -1.0, 1.0);
        out.unknownNegativeScan = collectUnknown(ns, kNsKeys);
    }
    return out;
}

AnalogFilmState AnalogFilmState::fromVariantMap(const QVariantMap& map, const AnalogFilmState& fallback) {
    QJsonObject merged = QJsonObject::fromVariantMap(fallback.toVariantMap());
    const QJsonObject patch = QJsonObject::fromVariantMap(map);
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        if (it.value().isObject() && merged.value(it.key()).isObject()) {
            QJsonObject sub = merged.value(it.key()).toObject();
            const QJsonObject subPatch = it.value().toObject();
            for (auto sit = subPatch.constBegin(); sit != subPatch.constEnd(); ++sit) {
                sub.insert(sit.key(), sit.value());
            }
            merged.insert(it.key(), sub);
        } else {
            merged.insert(it.key(), it.value());
        }
    }
    return fromJson(merged);
}

bool DarkroomState::hasLookOrAnalog() const {
    return lookKind != QStringLiteral("neutral") ||
           opticalDiffusion.enabled ||
           filmEmulsion.enabled;
}

bool DarkroomState::requiresJsonCommit() const {
    return lookKind == QStringLiteral("recipe") ||
           opticalDiffusion.enabled ||
           filmEmulsion.enabled;
}

bool DarkroomState::isNeutral(const CaptureSharpeningSettings& baselineCs) const {
    return params.hasNeutralAdjustments(baselineCs) &&
           lookKind == QStringLiteral("neutral") &&
           lookId.isEmpty() &&
           !recipeOverlay.has_value() &&
           opticalDiffusion.isDefault() &&
           filmEmulsion.isDefault();
}

CatalogRepository::CatalogRepository() {
    reload();
}

QString CatalogRepository::discoverAssetsRoot() {
    namespace fs = std::filesystem;
    auto isAssetsRoot = [](const fs::path& dir) {
        std::error_code ec;
        return fs::exists(dir / "Shared" / "master-recipes.json", ec) ||
               fs::exists(dir / "Shared" / "BundledLooks" / "catalog.json", ec);
    };

    if (const char* envRoot = std::getenv("RAWLAB_ASSETS_ROOT"); envRoot != nullptr && *envRoot != '\0') {
        const fs::path p(envRoot);
        if (isAssetsRoot(p)) {
            return QString::fromStdString(p.string());
        }
    }

    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        fs::path cursor(appDir.toStdString());
        for (int depth = 0; depth < 7 && !cursor.empty(); ++depth) {
            if (isAssetsRoot(cursor)) {
                return QString::fromStdString(cursor.string());
            }
            const fs::path parent = cursor.parent_path();
            if (parent == cursor) break;
            cursor = parent;
        }
    }

    fs::path cwd(QDir::currentPath().toStdString());
    for (int depth = 0; depth < 4 && !cwd.empty(); ++depth) {
        if (isAssetsRoot(cwd)) {
            return QString::fromStdString(cwd.string());
        }
        const fs::path parent = cwd.parent_path();
        if (parent == cwd) break;
        cwd = parent;
    }
    return {};
}

void CatalogRepository::reload() {
    assetsRoot_ = discoverAssetsRoot();
    loadBundledLooks();
    loadMasterRecipes();
    refreshAnalog();
}

void CatalogRepository::loadBundledLooks() {
    bundledLooks_.clear();
    bundledLooks_.reserve(rawlab::generated::kBundledLooks.size());
    int availableCount = 0;
    const QDir rootDir(assetsRoot_);

    for (const auto& entry : rawlab::generated::kBundledLooks) {
        BundledLookInfo info;
        info.id = QString::fromUtf8(entry.id.data(), static_cast<qsizetype>(entry.id.size()));
        info.name = QString::fromUtf8(entry.name.data(), static_cast<qsizetype>(entry.name.size()));
        info.fileName = QString::fromUtf8(entry.fileName.data(), static_cast<qsizetype>(entry.fileName.size()));
        info.artworkName = QString::fromUtf8(entry.artworkName.data(), static_cast<qsizetype>(entry.artworkName.size()));

        if (!assetsRoot_.isEmpty()) {
            const QString lutCandidate = rootDir.filePath(QStringLiteral("Shared/BundledLooks/%1").arg(info.fileName));
            if (QFileInfo::exists(lutCandidate)) {
                info.lutPath = QDir::cleanPath(lutCandidate);
                info.available = true;
                ++availableCount;
            }
            const QString art1 = rootDir.filePath(QStringLiteral("Shared/BundledLooks/Artwork/%1.png").arg(info.artworkName));
            const QString art2 = rootDir.filePath(QStringLiteral("RawLabMac/Resources/FilmIcons/%1.png").arg(info.artworkName));
            if (QFileInfo::exists(art1)) {
                info.artworkUrl = QUrl::fromLocalFile(QDir::cleanPath(art1));
            } else if (QFileInfo::exists(art2)) {
                info.artworkUrl = QUrl::fromLocalFile(QDir::cleanPath(art2));
            }
        }
        bundledLooks_.push_back(std::move(info));
    }
    lutAssetsAvailable_ = (availableCount == static_cast<int>(rawlab::generated::kBundledLooks.size()));
}

void CatalogRepository::loadMasterRecipes() {
    masterRecipes_.clear();
    masterRecipes_.reserve(rawlab::generated::kMasterRecipes.size());

    QHash<QString, QJsonObject> rawById;
    if (!assetsRoot_.isEmpty()) {
        QFile file(QDir(assetsRoot_).filePath(QStringLiteral("Shared/master-recipes.json")));
        if (file.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
            if (doc.isArray()) {
                for (const QJsonValue& val : doc.array()) {
                    const QJsonObject obj = val.toObject();
                    const QString id = obj.value(QStringLiteral("id")).toString();
                    if (!id.isEmpty()) {
                        rawById.insert(id, obj);
                    }
                }
            }
        }
    }

    const QDir rootDir(assetsRoot_);
    for (const auto& entry : rawlab::generated::kMasterRecipes) {
        MasterRecipeInfo info;
        info.id = QString::fromUtf8(entry.id.data(), static_cast<qsizetype>(entry.id.size()));
        info.name = QString::fromUtf8(entry.name.data(), static_cast<qsizetype>(entry.name.size()));
        info.subtitle = QString::fromUtf8(entry.subtitle.data(), static_cast<qsizetype>(entry.subtitle.size()));
        info.summary = QString::fromUtf8(entry.summary.data(), static_cast<qsizetype>(entry.summary.size()));
        info.lutFileName = QString::fromUtf8(entry.lutFileName.data(), static_cast<qsizetype>(entry.lutFileName.size()));
        info.legacyLutFileName = QString::fromUtf8(
            entry.legacyLutFileName.data(),
            static_cast<qsizetype>(entry.legacyLutFileName.size())
        );
        info.settingsVersion = entry.settingsVersion;
        info.retired = entry.retired;

        if (rawById.contains(info.id)) {
            info.rawRecipe = rawById.value(info.id);
            info.retired = info.retired || info.rawRecipe.value(QStringLiteral("retired")).toBool(false);
            info.exposureDelta = info.rawRecipe.value(QStringLiteral("exposureDelta")).toDouble(0.0);
            info.shadowsDelta = info.rawRecipe.value(QStringLiteral("shadowsDelta")).toDouble(0.0);
            info.highlightsDelta = info.rawRecipe.value(QStringLiteral("highlightsDelta")).toDouble(0.0);
            info.contrastDelta = info.rawRecipe.value(QStringLiteral("contrastDelta")).toDouble(0.0);
            info.saturationDelta = info.rawRecipe.value(QStringLiteral("saturationDelta")).toDouble(0.0);
            info.tintDelta = info.rawRecipe.value(QStringLiteral("tintDelta")).toDouble(0.0);
        }
        if (!assetsRoot_.isEmpty()) {
            const QString art = rootDir.filePath(QStringLiteral("RawLabMac/Resources/MasterRecipeIcons/%1.png").arg(info.id));
            if (QFileInfo::exists(art)) {
                info.artworkUrl = QUrl::fromLocalFile(QDir::cleanPath(art));
            }
        }
        masterRecipes_.push_back(std::move(info));
    }
}

void CatalogRepository::refreshAnalog() {
    // 核心只认安装后的目录布局；从源码目录运行时由这里告诉它胶片数据在哪。
    if (!assetsRoot_.isEmpty() && !qEnvironmentVariableIsSet("RAWLAB_ANALOG_ASSETS_DIR")) {
        const QString dir = QDir(assetsRoot_).filePath(QStringLiteral("Shared/AnalogAssets"));
        if (QFileInfo::exists(dir)) {
            (void)sony2fuji_analog_set_assets_dir(QFile::encodeName(dir).constData());
        }
    }
    uint32_t caps = 0u;
    analogAvailable_ = (sony2fuji_analog_available(&caps) != 0);
    analogCaps_ = analogAvailable_ ? caps : 0u;
    analogCatalog_.clear();
    if (!analogAvailable_) {
        return;
    }
    char* rawJson = nullptr;
    if (sony2fuji_analog_copy_catalog_json(&rawJson) == 0 && rawJson != nullptr) {
        const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(rawJson));
        sony2fuji_analog_free_string(rawJson);
        if (doc.isObject()) {
            analogCatalog_ = doc.object().toVariantMap();
        }
    }
}

const BundledLookInfo* CatalogRepository::findBundledLook(const QString& idOrFileName) const {
    for (const auto& look : bundledLooks_) {
        if (look.id == idOrFileName || look.fileName == idOrFileName) {
            return &look;
        }
    }
    return nullptr;
}

const MasterRecipeInfo* CatalogRepository::findMasterRecipe(const QString& id) const {
    for (const auto& recipe : masterRecipes_) {
        if (recipe.id == id) {
            return &recipe;
        }
    }
    return nullptr;
}

QVariantList CatalogRepository::bundledLooksVariant() const {
    QVariantList list;
    list.reserve(static_cast<qsizetype>(bundledLooks_.size()));
    for (const auto& look : bundledLooks_) {
        QVariantMap m;
        m.insert(QStringLiteral("id"), look.id);
        m.insert(QStringLiteral("name"), look.name);
        m.insert(QStringLiteral("fileName"), look.fileName);
        m.insert(QStringLiteral("artworkUrl"), look.artworkUrl.toString());
        m.insert(QStringLiteral("available"), look.available);
        list.append(m);
    }
    return list;
}

QVariantList CatalogRepository::masterRecipesVariant() const {
    QVariantList list;
    list.reserve(static_cast<qsizetype>(masterRecipes_.size()));
    for (const auto& r : masterRecipes_) {
        if (r.retired) continue;
        QVariantMap m;
        m.insert(QStringLiteral("id"), r.id);
        m.insert(QStringLiteral("name"), localizedText(r.name));
        m.insert(QStringLiteral("subtitle"), localizedText(r.subtitle));
        m.insert(QStringLiteral("summary"), localizedText(r.summary));
        m.insert(QStringLiteral("artworkUrl"), r.artworkUrl.toString());
        m.insert(QStringLiteral("available"), !r.rawRecipe.isEmpty());
        list.append(m);
    }
    return list;
}

}  // namespace rawlab
