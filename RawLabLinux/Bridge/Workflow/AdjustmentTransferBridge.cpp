#include "AdjustmentTransferBridge.h"
#include "sony2fuji_c.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

double clampFinite(double v, double lo, double hi, double fallback) {
    if (!std::isfinite(v)) return fallback;
    return std::clamp(v, lo, hi);
}

QJsonObject buildLookReferenceJson(const DarkroomState& state, const CatalogRepository& catalog) {
    QJsonObject ref;
    if (state.lookKind == QStringLiteral("recipe") && !state.lookId.isEmpty()) {
        ref.insert(QStringLiteral("kind"), QStringLiteral("recipe"));
        ref.insert(QStringLiteral("id"), state.lookId);
        return ref;
    }
    if (state.lookKind == QStringLiteral("builtin") && !state.lookId.isEmpty()) {
        if (state.lookId.startsWith(QStringLiteral("recipe-lut:"))) {
            ref.insert(QStringLiteral("kind"), QStringLiteral("recipe_lut"));
            ref.insert(QStringLiteral("id"), state.lookId.mid(11));
            return ref;
        }
        QString fileId = state.lookId;
        if (const BundledLookInfo* look = catalog.findBundledLook(state.lookId)) {
            if (!look->fileName.isEmpty()) {
                fileId = look->fileName;
            }
        } else if (fileId.startsWith(QStringLiteral("builtin:"))) {
            fileId = fileId.mid(8);
        }
        ref.insert(QStringLiteral("kind"), QStringLiteral("builtin"));
        ref.insert(QStringLiteral("id"), fileId);
        return ref;
    }
    ref.insert(QStringLiteral("kind"), QStringLiteral("neutral"));
    ref.insert(QStringLiteral("id"), QJsonValue::Null);
    return ref;
}

void populateUnscaledV5RecipeRefinements(const MasterRecipeInfo& recipe, QJsonObject& values) {
    if (recipe.rawRecipe.value(QStringLiteral("calibration")).isObject()) {
        const QJsonObject c = recipe.rawRecipe.value(QStringLiteral("calibration")).toObject();
        values.insert(QStringLiteral("color.calibration.shadow_tint"),
                      clampFinite(c.value(QStringLiteral("shadowTint")).toDouble(0.0), -100.0, 100.0, 0.0));
        values.insert(QStringLiteral("color.calibration.red_hue"),
                      clampFinite(c.value(QStringLiteral("redHue")).toDouble(0.0), -100.0, 100.0, 0.0));
        values.insert(QStringLiteral("color.calibration.red_saturation"),
                      clampFinite(c.value(QStringLiteral("redSaturation")).toDouble(0.0), -100.0, 100.0, 0.0));
        values.insert(QStringLiteral("color.calibration.green_hue"),
                      clampFinite(c.value(QStringLiteral("greenHue")).toDouble(0.0), -100.0, 100.0, 0.0));
        values.insert(QStringLiteral("color.calibration.green_saturation"),
                      clampFinite(c.value(QStringLiteral("greenSaturation")).toDouble(0.0), -100.0, 100.0, 0.0));
        values.insert(QStringLiteral("color.calibration.blue_hue"),
                      clampFinite(c.value(QStringLiteral("blueHue")).toDouble(0.0), -100.0, 100.0, 0.0));
        values.insert(QStringLiteral("color.calibration.blue_saturation"),
                      clampFinite(c.value(QStringLiteral("blueSaturation")).toDouble(0.0), -100.0, 100.0, 0.0));
    }
    if (recipe.rawRecipe.value(QStringLiteral("selectiveColor")).isObject()) {
        const QJsonObject src = recipe.rawRecipe.value(QStringLiteral("selectiveColor")).toObject();
        static const QStringList kBands = {
            QStringLiteral("reds"), QStringLiteral("yellows"), QStringLiteral("greens"),
            QStringLiteral("cyans"), QStringLiteral("blues"), QStringLiteral("magentas"),
            QStringLiteral("whites"), QStringLiteral("neutrals"), QStringLiteral("blacks")
        };
        const QJsonObject srcBands = src.value(QStringLiteral("bands")).toObject();
        QJsonObject fullBands;
        for (const QString& bandName : kBands) {
            const QJsonObject sb = srcBands.value(bandName).toObject();
            QJsonObject b;
            b.insert(QStringLiteral("cyan"), clampFinite(sb.value(QStringLiteral("cyan")).toDouble(0.0), -100.0, 100.0, 0.0));
            b.insert(QStringLiteral("magenta"), clampFinite(sb.value(QStringLiteral("magenta")).toDouble(0.0), -100.0, 100.0, 0.0));
            b.insert(QStringLiteral("yellow"), clampFinite(sb.value(QStringLiteral("yellow")).toDouble(0.0), -100.0, 100.0, 0.0));
            b.insert(QStringLiteral("black"), clampFinite(sb.value(QStringLiteral("black")).toDouble(0.0), -100.0, 100.0, 0.0));
            fullBands.insert(bandName, b);
        }
        const QString method = src.value(QStringLiteral("method")).toString(QStringLiteral("relative"));
        values.insert(QStringLiteral("color.selective_color"), QJsonObject{
            {QStringLiteral("method"), method == QStringLiteral("absolute") ? QStringLiteral("absolute") : QStringLiteral("relative")},
            {QStringLiteral("bands"), fullBands}
        });
    }
}

}  // namespace

QString AdjustmentTransferBridge::consumeBlobString(sony2fuji_blob& blob) {
    QString out;
    if (blob.data != nullptr && blob.size_bytes > 0u) {
        out = QString::fromUtf8(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes));
    }
    sony2fuji_release_blob(&blob);
    return out;
}

QString AdjustmentTransferBridge::extractTransferError(sony2fuji_blob& errBlob, sony2fuji_status st) {
    const QString raw = consumeBlobString(errBlob);
    if (!raw.isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
        if (doc.isObject()) {
            const QString msg = doc.object().value(QStringLiteral("message")).toString();
            const QString reason = doc.object().value(QStringLiteral("reason")).toString();
            if (msg.contains(QStringLiteral("camera white balance unavailable"), Qt::CaseInsensitive)) {
                return QStringLiteral("目标照片的拍摄白平衡不可用");
            }
            if (reason == QStringLiteral("missing_look")) {
                return QStringLiteral("缺少对应的外观 LUT 资源");
            }
            if (reason == QStringLiteral("incompatible")) {
                return QStringLiteral("部分参数与目标照片格式不兼容");
            }
            if (reason == QStringLiteral("unrepresentable")) {
                return QStringLiteral("部分参数超出目标照片可表示范围");
            }
            if (reason == QStringLiteral("unsupported_version")) {
                return QStringLiteral("此调整参数文件版本过新，当前 RawLab 版本暂不支持。");
            }
            if (reason == QStringLiteral("invalid_payload") || reason == QStringLiteral("empty_scope")) {
                return QStringLiteral("所选文件不是有效的调整参数 JSON，或包含不支持的字段。");
            }
            if (!msg.isEmpty()) return msg;
            if (!reason.isEmpty()) return reason;
        }
        return raw;
    }
    const char* msg = sony2fuji_status_message(st);
    return QString::fromUtf8(msg != nullptr ? msg : "transfer error");
}

QStringList TransferModuleScope::selectedTransferFields(
    bool includeRecipeRefinements,
    bool includeV6RecipeStyle
) const {
    QStringList f;
    if (looks) {
        f << QStringLiteral("looks.reference") << QStringLiteral("looks.strength")
          << QStringLiteral("looks.optical_diffusion") << QStringLiteral("looks.film_emulsion");
    }
    if (includeV6RecipeStyle) {
        f << QStringLiteral("light.contrast") << QStringLiteral("light.s_curve")
          << QStringLiteral("tone.black_point") << QStringLiteral("tone.white_point")
          << QStringLiteral("light.curve") << QStringLiteral("light.curve.apply_to_luminosity")
          << QStringLiteral("color.vibrance") << QStringLiteral("color.saturation")
          << QStringLiteral("color.grading.shadows") << QStringLiteral("color.grading.midtones")
          << QStringLiteral("color.grading.highlights")
          << QStringLiteral("color.grading.blending") << QStringLiteral("color.grading.balance")
          << QStringLiteral("color.calibration.shadow_tint")
          << QStringLiteral("color.calibration.red_hue") << QStringLiteral("color.calibration.red_saturation")
          << QStringLiteral("color.calibration.green_hue") << QStringLiteral("color.calibration.green_saturation")
          << QStringLiteral("color.calibration.blue_hue") << QStringLiteral("color.calibration.blue_saturation")
          << QStringLiteral("color.selective_color")
          << QStringLiteral("effects.texture") << QStringLiteral("effects.clarity") << QStringLiteral("effects.dehaze")
          << QStringLiteral("effects.grain.amount") << QStringLiteral("effects.grain.size")
          << QStringLiteral("effects.grain.roughness") << QStringLiteral("effects.grain.tone_curve")
          << QStringLiteral("effects.grain.format_preset")
          << QStringLiteral("effects.halation.amount") << QStringLiteral("effects.halation.threshold")
          << QStringLiteral("effects.halation.radius") << QStringLiteral("effects.halation.hue")
          << QStringLiteral("effects.bloom.amount") << QStringLiteral("effects.bloom.threshold")
          << QStringLiteral("effects.bloom.radius");
        static constexpr const char* kCh[8] = {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"};
        for (const char* c : kCh) {
            const QString s = QString::fromLatin1(c);
            f << (QStringLiteral("color.hsl.hue.") + s)
              << (QStringLiteral("color.hsl.saturation.") + s)
              << (QStringLiteral("color.hsl.lightness.") + s);
        }
    }
    if (light) {
        f << QStringLiteral("light.exposure") << QStringLiteral("light.exposure_mode")
          << QStringLiteral("light.contrast") << QStringLiteral("light.highlights")
          << QStringLiteral("light.shadows") << QStringLiteral("light.s_curve")
          << QStringLiteral("tone.black_point") << QStringLiteral("tone.white_point");
    }
    if (curve) {
        f << QStringLiteral("light.curve") << QStringLiteral("light.curve.apply_to_luminosity")
          << QStringLiteral("light.curve.parametric");
    }
    if (wb) {
        f << QStringLiteral("color.white_balance.mode")
          << QStringLiteral("color.white_balance.temperature_kelvin")
          << QStringLiteral("color.white_balance.tint");
    }
    if (color) {
        f << QStringLiteral("color.vibrance") << QStringLiteral("color.saturation")
          << QStringLiteral("color.grading.shadows") << QStringLiteral("color.grading.midtones")
          << QStringLiteral("color.grading.highlights") << QStringLiteral("color.grading.global")
          << QStringLiteral("color.grading.blending") << QStringLiteral("color.grading.balance");
        if (includeRecipeRefinements) {
            f << QStringLiteral("color.calibration.shadow_tint")
              << QStringLiteral("color.calibration.red_hue") << QStringLiteral("color.calibration.red_saturation")
              << QStringLiteral("color.calibration.green_hue") << QStringLiteral("color.calibration.green_saturation")
              << QStringLiteral("color.calibration.blue_hue") << QStringLiteral("color.calibration.blue_saturation")
              << QStringLiteral("color.point_color") << QStringLiteral("color.selective_color")
              << QStringLiteral("color.bw.enabled") << QStringLiteral("color.bw.mixer");
        }
        static constexpr const char* kCh[8] = {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"};
        for (const char* c : kCh) {
            const QString s = QString::fromLatin1(c);
            f << (QStringLiteral("color.hsl.hue.") + s)
              << (QStringLiteral("color.hsl.saturation.") + s)
              << (QStringLiteral("color.hsl.lightness.") + s);
        }
    }
    if (detail) {
        f << QStringLiteral("detail.sharpening") << QStringLiteral("detail.sharpening.luminance_v2")
          << QStringLiteral("detail.sharpening.radius") << QStringLiteral("detail.sharpening.detail")
          << QStringLiteral("detail.sharpening.masking") << QStringLiteral("detail.denoise.raw_level")
          << QStringLiteral("detail.denoise.chroma_mode") << QStringLiteral("detail.denoise.wavelet");
        if (includeRecipeRefinements) {
            f << QStringLiteral("detail.denoise.post_rgb");
        }
    }
    if (effects) {
        f << QStringLiteral("effects.texture") << QStringLiteral("effects.clarity") << QStringLiteral("effects.dehaze")
          << QStringLiteral("effects.vignette.amount") << QStringLiteral("effects.vignette.midpoint")
          << QStringLiteral("effects.vignette.roundness") << QStringLiteral("effects.vignette.feather")
          << QStringLiteral("effects.vignette.highlights") << QStringLiteral("effects.grain.amount")
          << QStringLiteral("effects.grain.size") << QStringLiteral("effects.grain.roughness")
          << QStringLiteral("effects.grain.tone_curve") << QStringLiteral("effects.grain.format_preset")
          << QStringLiteral("effects.halation.amount") << QStringLiteral("effects.halation.threshold")
          << QStringLiteral("effects.halation.radius") << QStringLiteral("effects.halation.hue")
          << QStringLiteral("effects.bloom.amount") << QStringLiteral("effects.bloom.threshold")
          << QStringLiteral("effects.bloom.radius");
    }
    if (geometry) {
        f << QStringLiteral("geometry.crop.x") << QStringLiteral("geometry.crop.y")
          << QStringLiteral("geometry.crop.width") << QStringLiteral("geometry.crop.height")
          << QStringLiteral("geometry.quarter_turns") << QStringLiteral("geometry.flip_horizontal")
          << QStringLiteral("geometry.flip_vertical") << QStringLiteral("geometry.straighten_degrees")
          << QStringLiteral("geometry.perspective.horizontal") << QStringLiteral("geometry.perspective.vertical");
    }
    if (optics) {
        f << QStringLiteral("geometry.lens.distortion") << QStringLiteral("geometry.lens.tca")
          << QStringLiteral("geometry.lens.vignetting") << QStringLiteral("geometry.lens.auto_crop")
          << QStringLiteral("geometry.lens.profile_id") << QStringLiteral("geometry.lens.defringe_purple_amount")
          << QStringLiteral("geometry.lens.defringe_purple_hue") << QStringLiteral("geometry.lens.defringe_green_amount")
          << QStringLiteral("geometry.lens.defringe_green_hue");
    }
    f.removeDuplicates();
    return f;
}

QVariantMap TransferModuleScope::toVariantMap() const {
    return {
        {QStringLiteral("looks"), looks}, {QStringLiteral("light"), light}, {QStringLiteral("curve"), curve},
        {QStringLiteral("wb"), wb}, {QStringLiteral("color"), color}, {QStringLiteral("detail"), detail},
        {QStringLiteral("effects"), effects}, {QStringLiteral("geometry"), geometry},
        {QStringLiteral("optics"), optics}, {QStringLiteral("localMasks"), localMasks},
        {QStringLiteral("spotHeal"), spotHeal}
    };
}

TransferModuleScope TransferModuleScope::fromVariantMap(const QVariantMap& map) {
    TransferModuleScope s{};
    auto rd = [&](const char* k, bool def) {
        const QString key = QString::fromLatin1(k);
        return map.contains(key) ? map.value(key).toBool() : def;
    };
    s.looks = rd("looks", true);
    s.light = rd("light", true);
    s.curve = rd("curve", true);
    s.wb = rd("wb", true);
    s.color = rd("color", true);
    s.detail = rd("detail", true);
    s.effects = rd("effects", true);
    s.geometry = rd("geometry", false);
    s.optics = rd("optics", false);
    s.localMasks = rd("localMasks", false);
    s.spotHeal = rd("spotHeal", false);
    return s;
}

bool AdjustmentTransferBridge::buildFullTransferPayload(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& photoPath,
    QJsonObject& outPayload,
    QString* errorOut
) {
    const bool hasRecipe = (state.lookKind == QStringLiteral("recipe") && !state.lookId.isEmpty());
    const bool hasOverlay = state.hasActiveRecipeOverlay();
    // Use a neutral-look copy so CanonicalRecipeBuilder emits unscaled UI scalars.
    DarkroomState unscaled = state;
    unscaled.lookKind = QStringLiteral("neutral");
    unscaled.lookId.clear();
    unscaled.recipeOverlay.reset();
    unscaled.params.lookPath.clear();
    unscaled.params.rasterInput = isRaster;
    if (isRaster && hasRecipe && !hasOverlay) {
        // Legacy raster recipe keeps WB mode "none" instead of triggering neutral raster-relative WB.
        unscaled.params.wbTempKelvin = 6500.0f;
        unscaled.params.wbTint = 0.0f;
    }

    ExportOptions dummyOutput{};
    dummyOutput.outputPath = QStringLiteral("transfer_out.jpg");
    const std::string recipeJson = buildCanonicalEditStateJson(
        unscaled, catalog, isRaster, photoPath.isEmpty() ? QStringLiteral("photo.dng") : photoPath, &dummyOutput
    );
    sony2fuji_blob payloadBlob{};
    sony2fuji_blob errBlob{};
    const sony2fuji_status st = sony2fuji_edit_recipe_to_transfer_payload_json(recipeJson.c_str(), &payloadBlob, &errBlob);
    if (st != SONY2FUJI_STATUS_OK) {
        sony2fuji_release_blob(&payloadBlob);
        if (errorOut) *errorOut = extractTransferError(errBlob, st);
        else sony2fuji_release_blob(&errBlob);
        return false;
    }
    sony2fuji_release_blob(&errBlob);
    const QJsonDocument doc = QJsonDocument::fromJson(consumeBlobString(payloadBlob).toUtf8());
    if (!doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid transfer payload JSON");
        return false;
    }
    QJsonObject payload = doc.object();
    QJsonObject values = payload.value(QStringLiteral("values")).toObject();
    values.insert(QStringLiteral("looks.reference"), buildLookReferenceJson(state, catalog));
    values.insert(QStringLiteral("looks.strength"), static_cast<double>(state.params.lookStrength));

    int effRecipeVer = state.masterRecipeSettingsVersion;
    if (hasRecipe) {
        if (!hasOverlay) {
            if (isRaster) {
                values.insert(QStringLiteral("color.white_balance.mode"), QStringLiteral("none"));
                values.insert(QStringLiteral("color.white_balance.temperature_kelvin"), QJsonValue::Null);
                values.insert(QStringLiteral("color.white_balance.tint"),
                              static_cast<double>(std::clamp(state.params.wbTint, -150.0f, 150.0f)));
            } else if (values.value(QStringLiteral("color.white_balance.tint")).isNull()) {
                values.insert(QStringLiteral("color.white_balance.tint"),
                              static_cast<double>(std::clamp(state.params.wbTint, -150.0f, 150.0f)));
            }
        }
        if (const MasterRecipeInfo* mr = catalog.findMasterRecipe(state.lookId)) {
            effRecipeVer = state.masterRecipeSettingsVersion > 0 ? state.masterRecipeSettingsVersion : mr->settingsVersion;
            if (effRecipeVer >= 5) {
                populateUnscaledV5RecipeRefinements(*mr, values);
            }
        }
    }
    payload.insert(QStringLiteral("values"), values);

    QJsonObject src = payload.value(QStringLiteral("source")).toObject();
    src.insert(QStringLiteral("identifier"), photoPath.isEmpty() ? QStringLiteral("photo") : photoPath);
    src.insert(QStringLiteral("is_raw"), !isRaster);
    src.insert(QStringLiteral("processing_version"), static_cast<int>(std::clamp<uint32_t>(state.params.processingVersion, 1u, kMaxProcessingVersion)));
    if (hasRecipe) {
        QJsonObject rc;
        rc.insert(QStringLiteral("id"), state.lookId);
        rc.insert(QStringLiteral("strength"), static_cast<double>(state.params.lookStrength));
        if (hasOverlay) {
            rc.insert(QStringLiteral("settings_version"), std::max(effRecipeVer, 6));
            rc.insert(QStringLiteral("recipe_overlay"), state.recipeOverlay->toJson());
        } else {
            rc.insert(QStringLiteral("settings_version"), std::clamp(effRecipeVer, 2, 5));
        }
        src.insert(QStringLiteral("recipe"), rc);
    } else {
        src.remove(QStringLiteral("recipe"));
    }
    payload.insert(QStringLiteral("source"), src);
    outPayload = payload;
    return true;
}

bool AdjustmentTransferBridge::captureTransferPayload(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& photoPath,
    const TransferModuleScope& scope,
    QJsonObject& outPayload,
    QString* errorOut
) {
    if (!scope.anySelected()) {
        if (errorOut) *errorOut = QStringLiteral("未选择任何调整模块");
        return false;
    }
    QJsonObject fullPayload;
    if (!buildFullTransferPayload(state, catalog, isRaster, photoPath, fullPayload, errorOut)) {
        return false;
    }

    const bool hasRecipe = (state.lookKind == QStringLiteral("recipe") && !state.lookId.isEmpty());
    const bool hasOverlay = state.hasActiveRecipeOverlay();
    const bool includeV6Style = hasOverlay && scope.looks;
    const bool includeRecipeDeps = hasRecipe && (
        includeV6Style ||
        (scope.looks && scope.light && scope.curve && scope.wb && scope.color && scope.effects)
    );
    QJsonArray fieldsArr;
    for (const QString& fid : scope.selectedTransferFields(includeRecipeDeps, includeV6Style)) {
        fieldsArr.append(fid);
    }

    QJsonObject req;
    req.insert(QStringLiteral("is_hdr"), false);
    req.insert(QStringLiteral("is_raw"), !isRaster);
    req.insert(QStringLiteral("identifier"), photoPath.isEmpty() ? QStringLiteral("capture") : photoPath);
    req.insert(QStringLiteral("processing_version"), static_cast<int>(std::clamp<uint32_t>(state.params.processingVersion, 1u, kMaxProcessingVersion)));
    req.insert(QStringLiteral("scope"), QStringLiteral("custom"));
    req.insert(QStringLiteral("fields"), fieldsArr);
    req.insert(QStringLiteral("values"), fullPayload.value(QStringLiteral("values")).toObject());
    if (fullPayload.value(QStringLiteral("source")).toObject().contains(QStringLiteral("recipe"))) {
        req.insert(QStringLiteral("recipe"), fullPayload.value(QStringLiteral("source")).toObject().value(QStringLiteral("recipe")));
    }
    req.insert(QStringLiteral("include_masks"), scope.localMasks);
    req.insert(QStringLiteral("include_heal"), scope.spotHeal);
    if (scope.localMasks && fullPayload.contains(QStringLiteral("local_masks"))) {
        req.insert(QStringLiteral("local_masks"), fullPayload.value(QStringLiteral("local_masks")));
    }
    if (scope.spotHeal && fullPayload.contains(QStringLiteral("spot_heal"))) {
        req.insert(QStringLiteral("spot_heal"), fullPayload.value(QStringLiteral("spot_heal")));
    }

    const QByteArray reqBytes = QJsonDocument(req).toJson(QJsonDocument::Compact);
    sony2fuji_blob outBlob{};
    sony2fuji_blob errBlob{};
    const sony2fuji_status st = sony2fuji_transfer_capture_json(reqBytes.constData(), &outBlob, &errBlob);
    if (st != SONY2FUJI_STATUS_OK) {
        sony2fuji_release_blob(&outBlob);
        if (errorOut) *errorOut = extractTransferError(errBlob, st);
        else sony2fuji_release_blob(&errBlob);
        return false;
    }
    sony2fuji_release_blob(&errBlob);
    const QJsonDocument outDoc = QJsonDocument::fromJson(consumeBlobString(outBlob).toUtf8());
    if (!outDoc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid captured transfer payload");
        return false;
    }
    outPayload = outDoc.object();
    return true;
}

bool AdjustmentTransferBridge::validateTransferPayload(
    const QJsonObject& payloadObj,
    QJsonObject* outNormalized,
    QString* errorOut
) {
    const QByteArray bytes = QJsonDocument(payloadObj).toJson(QJsonDocument::Compact);
    sony2fuji_blob normBlob{};
    sony2fuji_blob errBlob{};
    const sony2fuji_status st = sony2fuji_transfer_validate_json(
        bytes.constData(), outNormalized ? &normBlob : nullptr, &errBlob
    );
    if (st != SONY2FUJI_STATUS_OK) {
        sony2fuji_release_blob(&normBlob);
        if (errorOut) *errorOut = extractTransferError(errBlob, st);
        else sony2fuji_release_blob(&errBlob);
        return false;
    }
    sony2fuji_release_blob(&errBlob);
    if (outNormalized) {
        const QJsonDocument doc = QJsonDocument::fromJson(consumeBlobString(normBlob).toUtf8());
        if (!doc.isObject()) {
            if (errorOut) *errorOut = QStringLiteral("Normalized payload is not a JSON object");
            return false;
        }
        *outNormalized = doc.object();
    }
    return true;
}

QString AdjustmentTransferBridge::summarizePayloadBrief(const QJsonObject& payloadObj) {
    const QJsonObject values = payloadObj.value(QStringLiteral("values")).toObject();
    int count = values.size();
    if (payloadObj.contains(QStringLiteral("local_masks"))) ++count;
    if (payloadObj.contains(QStringLiteral("spot_heal"))) ++count;
    return QString::number(count);
}

// 离开应用写进导出文件时，只保留照片文件名，去掉本机目录、用户名和盘符。
QString AdjustmentTransferBridge::exportSourceFileName(const QString& identifier) {
    qsizetype end = identifier.size();
    while (end > 0 && (identifier[end - 1] == QLatin1Char('/') || identifier[end - 1] == QLatin1Char('\\'))) {
        --end;
    }
    const QString trimmed = identifier.left(end);
    const qsizetype sep = std::max(trimmed.lastIndexOf(QLatin1Char('/')), trimmed.lastIndexOf(QLatin1Char('\\')));
    QString name = sep >= 0 ? trimmed.mid(sep + 1) : trimmed;
    if (name.size() >= 2 && name[1] == QLatin1Char(':')) {
        const ushort ch = name[0].unicode();
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
            name = name.mid(2);
        }
    }
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")) {
        return QStringLiteral("photo");
    }
    return name;
}

}  // namespace rawlab
