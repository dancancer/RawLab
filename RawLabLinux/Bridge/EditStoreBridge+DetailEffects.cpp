#include "EditStoreBridge.h"
#include "Generated/AdjustmentFieldSpec.g.h"

#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace rawlab::detail_store {

void parseDetailEffectsFromSettings(
    const QJsonObject& settings,
    bool isCanonicalV2,
    SdrDevelopParams& outParams
) {
    // Capture Sharpening v2 / rawDetail
    if (settings.value(QStringLiteral("captureSharpening")).isObject()) {
        outParams.captureSharpening =
            CaptureSharpeningSettings::fromJson(settings.value(QStringLiteral("captureSharpening")).toObject());
        outParams.rawDetail = outParams.captureSharpening.enabled;
    } else if (settings.contains(QStringLiteral("rawDetail")) && settings.value(QStringLiteral("rawDetail")).isBool()) {
        outParams.rawDetail = settings.value(QStringLiteral("rawDetail")).toBool(true);
        outParams.captureSharpening = outParams.rawDetail
            ? CaptureSharpeningSettings::v4LegacyDefault()
            : CaptureSharpeningSettings::v4LegacyOff();
    } else {
        outParams.rawDetail = true;
        outParams.captureSharpening = CaptureSharpeningSettings::v4LegacyDefault();
    }

    // Sharpening + Sharpen v2
    if (settings.contains(QStringLiteral("sharpening")) && settings.value(QStringLiteral("sharpening")).isDouble()) {
        const double raw = settings.value(QStringLiteral("sharpening")).toDouble(0.0);
        const double scaled = isCanonicalV2 ? raw : (raw / 100.0);
        outParams.sharpening = static_cast<float>(std::clamp(std::isfinite(scaled) ? scaled : 0.0, 0.0, 2.0));
    }
    if (settings.value(QStringLiteral("sharpenV2")).isObject()) {
        const QJsonObject sv = settings.value(QStringLiteral("sharpenV2")).toObject();
        outParams.sharpenV2.luminanceV2 = sv.value(QStringLiteral("luminanceV2")).toBool(false);
        outParams.sharpenV2.radius = static_cast<float>(sv.value(QStringLiteral("radius")).toDouble(1.0));
        outParams.sharpenV2.detail = static_cast<float>(sv.value(QStringLiteral("detail")).toDouble(25.0));
        outParams.sharpenV2.masking = static_cast<float>(sv.value(QStringLiteral("masking")).toDouble(0.0));
        outParams.sharpenV2 = outParams.sharpenV2.normalized();
    }

    // RAW FBDD, Chroma, Wavelet Denoise
    if (settings.contains(QStringLiteral("rawNoiseReduction"))) {
        outParams.rawNoiseReduction = std::clamp(settings.value(QStringLiteral("rawNoiseReduction")).toInt(0), 0, 2);
    }
    if (settings.contains(QStringLiteral("chromaNoiseReduction"))) {
        outParams.chromaDenoise = std::clamp(settings.value(QStringLiteral("chromaNoiseReduction")).toInt(0), 0, 2);
    } else if (settings.contains(QStringLiteral("displayChromaDenoise"))) {
        outParams.chromaDenoise = std::clamp(settings.value(QStringLiteral("displayChromaDenoise")).toInt(0), 0, 2);
    }
    const QJsonValue wavVal = settings.contains(QStringLiteral("waveletNoiseReduction"))
        ? settings.value(QStringLiteral("waveletNoiseReduction"))
        : settings.value(QStringLiteral("denoise"));
    if (wavVal.isObject()) {
        const QJsonObject w = wavVal.toObject();
        outParams.waveletDenoise.enabled = w.value(QStringLiteral("enabled")).toBool(false);
        outParams.waveletDenoise.luma = static_cast<float>(w.value(QStringLiteral("luma")).toDouble(0.0));
        outParams.waveletDenoise.chroma = static_cast<float>(w.value(QStringLiteral("chroma")).toDouble(46.0));
        outParams.waveletDenoise.coarse = static_cast<float>(w.value(QStringLiteral("coarse")).toDouble(50.0));
        outParams.waveletDenoise = outParams.waveletDenoise.normalized();
    }

    // AI 降噪：字段名和刻度与 Mac 相同，强度为 100、模式为极速时省略对应键。
    outParams.aiDenoiseEnabled = settings.value(QStringLiteral("aiDenoiseEnabled")).toBool(false);
    const double aiBlend = settings.value(QStringLiteral("aiDenoiseBlend")).toDouble(100.0);
    outParams.aiDenoiseStrength = static_cast<float>(std::clamp(std::isfinite(aiBlend) ? aiBlend : 100.0, 0.0, 100.0));
    outParams.aiDenoiseQuality = settings.value(QStringLiteral("aiDenoiseMode")).toString() == QStringLiteral("quality");

    // Atmosphere (Clarity / Dehaze / Texture)
    if (settings.value(QStringLiteral("atmosphere")).isObject()) {
        const QJsonObject atm = settings.value(QStringLiteral("atmosphere")).toObject();
        outParams.effects.clarity = static_cast<float>(atm.value(QStringLiteral("clarity")).toDouble(0.0));
        outParams.effects.dehaze = static_cast<float>(atm.value(QStringLiteral("dehaze")).toDouble(0.0));
        outParams.effects.texture = static_cast<float>(atm.value(QStringLiteral("texture")).toDouble(0.0));
    }

    // PhotoEffects (Vignette + Film Grain)
    if (settings.value(QStringLiteral("photoEffects")).isObject()) {
        const QJsonObject fx = settings.value(QStringLiteral("photoEffects")).toObject();
        outParams.effects.vignetteAmount = static_cast<float>(fx.value(QStringLiteral("vignetteAmount")).toDouble(0.0));
        outParams.effects.vignetteMidpoint = static_cast<float>(fx.value(QStringLiteral("vignetteMidpoint")).toDouble(50.0));
        outParams.effects.vignetteRoundness = static_cast<float>(fx.value(QStringLiteral("vignetteRoundness")).toDouble(0.0));
        outParams.effects.vignetteFeather = static_cast<float>(fx.value(QStringLiteral("vignetteFeather")).toDouble(50.0));
        outParams.effects.vignetteHighlights = static_cast<float>(fx.value(QStringLiteral("vignetteHighlights")).toDouble(0.0));
        outParams.effects.grainAmount = static_cast<float>(fx.value(QStringLiteral("grainAmount")).toDouble(0.0));
        outParams.effects.grainSize = static_cast<float>(fx.value(QStringLiteral("grainSize")).toDouble(25.0));
        outParams.effects.grainRoughness = static_cast<float>(fx.value(QStringLiteral("grainRoughness")).toDouble(50.0));
        outParams.effects.grainToneCurve = EffectsState::parseGrainToneCurve(fx.value(QStringLiteral("grainToneCurve")).toString());
        outParams.effects.grainFormatPreset = EffectsState::parseGrainFormatPreset(fx.value(QStringLiteral("grainFormatPreset")).toString());
    }

    // FilmOptics (Halation + Bloom)
    if (settings.value(QStringLiteral("filmOptics")).isObject()) {
        const QJsonObject fo = settings.value(QStringLiteral("filmOptics")).toObject();
        outParams.effects.halationAmount = static_cast<float>(fo.value(QStringLiteral("halationAmount")).toDouble(0.0));
        outParams.effects.halationThreshold = static_cast<float>(fo.value(QStringLiteral("halationThreshold")).toDouble(75.0));
        outParams.effects.halationRadius = static_cast<float>(fo.value(QStringLiteral("halationRadius")).toDouble(35.0));
        outParams.effects.halationHue = static_cast<float>(fo.value(QStringLiteral("halationHue")).toDouble(0.0));
        outParams.effects.bloomAmount = static_cast<float>(fo.value(QStringLiteral("bloomAmount")).toDouble(0.0));
        outParams.effects.bloomThreshold = static_cast<float>(fo.value(QStringLiteral("bloomThreshold")).toDouble(70.0));
        outParams.effects.bloomRadius = static_cast<float>(fo.value(QStringLiteral("bloomRadius")).toDouble(40.0));
    }
    outParams.effects = outParams.effects.normalized();
}

void writeDetailEffectsToSettings(
    const SdrDevelopParams& params,
    bool isRaster,
    bool isX3f,
    QJsonObject& settings
) {
    // Capture Sharpening v2 / rawDetail
    if (!isRaster && !isX3f && supportsRawFrontEndV4(params.processingVersion)) {
        const CaptureSharpeningSettings effCs =
            CaptureSharpeningSettings::resolveEffective(params.rawDetail, params.captureSharpening);
        if (effCs.requiresSchemaV27()) {
            settings.remove(QStringLiteral("rawDetail"));
            settings.insert(QStringLiteral("captureSharpening"), effCs.toStoredJson());
        } else if (effCs.isLegacyV4SimpleOff()) {
            settings.remove(QStringLiteral("captureSharpening"));
            settings.insert(QStringLiteral("rawDetail"), false);
        } else {
            settings.remove(QStringLiteral("captureSharpening"));
            settings.remove(QStringLiteral("rawDetail"));
        }
    } else {
        settings.remove(QStringLiteral("captureSharpening"));
        settings.remove(QStringLiteral("rawDetail"));
    }

    // Sharpening + Sharpen v2 (Mac legacy V1 uses 0..200 percentage scale)
    const double sharpPct = std::clamp(static_cast<double>(params.sharpening), 0.0, 2.0) * 100.0;
    settings.insert(QStringLiteral("sharpening"), sharpPct);
    const SharpenV2State sv2 = params.sharpenV2.normalized();
    if (!sv2.isDefault()) {
        QJsonObject sv;
        sv.insert(QStringLiteral("luminanceV2"), sv2.luminanceV2);
        sv.insert(QStringLiteral("radius"), static_cast<double>(sv2.radius));
        sv.insert(QStringLiteral("detail"), static_cast<double>(sv2.detail));
        sv.insert(QStringLiteral("masking"), static_cast<double>(sv2.masking));
        settings.insert(QStringLiteral("sharpenV2"), sv);
    } else {
        settings.remove(QStringLiteral("sharpenV2"));
    }

    // Denoise (RAW FBDD, Chroma, Wavelet)
    const int rawNr = isRaster ? 0 : std::clamp(params.rawNoiseReduction, 0, 2);
    settings.insert(QStringLiteral("rawNoiseReduction"), rawNr);
    const int chromaNr = std::clamp(params.chromaDenoise, 0, 2);
    settings.insert(QStringLiteral("chromaNoiseReduction"), chromaNr);
    settings.remove(QStringLiteral("displayChromaDenoise"));
    settings.remove(QStringLiteral("denoise"));
    const WaveletDenoiseState wav = params.waveletDenoise.normalized();
    const bool writeWavelet =
        params.processingVersion >= static_cast<uint32_t>(rawlab::generated::SubFields::WaveletDenoise::kNewRawDefaultMinProcessingVersion) ||
        !wav.isDefault();
    if (writeWavelet) {
        QJsonObject w;
        w.insert(QStringLiteral("enabled"), wav.enabled);
        w.insert(QStringLiteral("preset"), wav.presetName());
        w.insert(QStringLiteral("luma"), static_cast<double>(wav.luma));
        w.insert(QStringLiteral("chroma"), static_cast<double>(wav.chroma));
        w.insert(QStringLiteral("coarse"), static_cast<double>(wav.coarse));
        settings.insert(QStringLiteral("waveletNoiseReduction"), w);
    } else {
        settings.remove(QStringLiteral("waveletNoiseReduction"));
    }

    settings.insert(QStringLiteral("aiDenoiseEnabled"), params.aiDenoiseEnabled);
    if (params.aiDenoiseStrength != 100.0f) {
        settings.insert(QStringLiteral("aiDenoiseBlend"), static_cast<double>(params.aiDenoiseStrength));
    } else {
        settings.remove(QStringLiteral("aiDenoiseBlend"));
    }
    if (params.aiDenoiseQuality) {
        settings.insert(QStringLiteral("aiDenoiseMode"), QStringLiteral("quality"));
    } else {
        settings.remove(QStringLiteral("aiDenoiseMode"));
    }

    // Atmosphere
    const EffectsState fx = params.effects.normalized();
    if (!fx.isAtmosphereDefault()) {
        QJsonObject atm;
        atm.insert(QStringLiteral("clarity"), static_cast<double>(fx.clarity));
        atm.insert(QStringLiteral("dehaze"), static_cast<double>(fx.dehaze));
        if (std::abs(fx.texture) > 1e-5f) {
            atm.insert(QStringLiteral("texture"), static_cast<double>(fx.texture));
        }
        settings.insert(QStringLiteral("atmosphere"), atm);
    } else {
        settings.remove(QStringLiteral("atmosphere"));
    }

    // PhotoEffects (Vignette + Grain)
    if (!fx.isVignetteDefault() || !fx.isGrainDefault()) {
        QJsonObject pe;
        pe.insert(QStringLiteral("vignetteAmount"), static_cast<double>(fx.vignetteAmount));
        pe.insert(QStringLiteral("vignetteMidpoint"), static_cast<double>(fx.vignetteMidpoint));
        pe.insert(QStringLiteral("vignetteRoundness"), static_cast<double>(fx.vignetteRoundness));
        pe.insert(QStringLiteral("vignetteFeather"), static_cast<double>(fx.vignetteFeather));
        pe.insert(QStringLiteral("vignetteHighlights"), static_cast<double>(fx.vignetteHighlights));
        pe.insert(QStringLiteral("grainAmount"), static_cast<double>(fx.grainAmount));
        pe.insert(QStringLiteral("grainSize"), static_cast<double>(fx.grainSize));
        pe.insert(QStringLiteral("grainRoughness"), static_cast<double>(fx.grainRoughness));
        if (fx.grainToneCurve != 0u) {
            pe.insert(QStringLiteral("grainToneCurve"), EffectsState::grainToneCurveWireValue(fx.grainToneCurve));
        }
        if (fx.grainFormatPreset != 0u) {
            pe.insert(QStringLiteral("grainFormatPreset"), EffectsState::grainFormatPresetWireValue(fx.grainFormatPreset));
        }
        settings.insert(QStringLiteral("photoEffects"), pe);
    } else {
        settings.remove(QStringLiteral("photoEffects"));
    }

    // FilmOptics (Halation + Bloom)
    if (!fx.isFilmOpticsDefault()) {
        QJsonObject fo;
        fo.insert(QStringLiteral("halationAmount"), static_cast<double>(fx.halationAmount));
        fo.insert(QStringLiteral("halationThreshold"), static_cast<double>(fx.halationThreshold));
        fo.insert(QStringLiteral("halationRadius"), static_cast<double>(fx.halationRadius));
        fo.insert(QStringLiteral("halationHue"), static_cast<double>(fx.halationHue));
        fo.insert(QStringLiteral("bloomAmount"), static_cast<double>(fx.bloomAmount));
        fo.insert(QStringLiteral("bloomThreshold"), static_cast<double>(fx.bloomThreshold));
        fo.insert(QStringLiteral("bloomRadius"), static_cast<double>(fx.bloomRadius));
        settings.insert(QStringLiteral("filmOptics"), fo);
    } else {
        settings.remove(QStringLiteral("filmOptics"));
    }
}

}  // namespace rawlab::detail_store
