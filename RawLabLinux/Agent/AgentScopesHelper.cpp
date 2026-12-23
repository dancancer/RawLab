#include "AgentScopesHelper.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace rawlab {

namespace {

QString skinSourceName(sony2fuji_agent_skin_source src) {
    switch (src) {
        case SONY2FUJI_AGENT_SKIN_EXPLICIT_ANCHOR: return QStringLiteral("explicit_anchor");
        case SONY2FUJI_AGENT_SKIN_PROBE_SAMPLE: return QStringLiteral("probe_sample");
        case SONY2FUJI_AGENT_SKIN_ORANGE_HSL: return QStringLiteral("orange_hsl");
        case SONY2FUJI_AGENT_SKIN_NONE:
        default: return QStringLiteral("none");
    }
}

QImage cropNormalizedRoi(const QImage& rgba, const QJsonObject& roiObj, const QString& windowId) {
    const double x = roiObj.value(QStringLiteral("x")).toDouble(-1.0);
    const double y = roiObj.value(QStringLiteral("y")).toDouble(-1.0);
    const double w = roiObj.value(QStringLiteral("w")).toDouble(roiObj.value(QStringLiteral("width")).toDouble(-1.0));
    const double h = roiObj.value(QStringLiteral("h")).toDouble(roiObj.value(QStringLiteral("height")).toDouble(-1.0));
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
        x < 0.0 || y < 0.0 || w <= 0.0 || h <= 0.0 || x + w > 1.0001 || y + h > 1.0001) {
        QJsonObject data;
        data.insert(QStringLiteral("window_id"), windowId);
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Invalid roi_normalized bounds"), data);
    }
    const int px = std::clamp(static_cast<int>(std::floor(x * rgba.width())), 0, std::max(0, rgba.width() - 1));
    const int py = std::clamp(static_cast<int>(std::floor(y * rgba.height())), 0, std::max(0, rgba.height() - 1));
    const int pw = std::clamp(static_cast<int>(std::ceil(w * rgba.width())), 1, std::max(1, rgba.width() - px));
    const int ph = std::clamp(static_cast<int>(std::ceil(h * rgba.height())), 1, std::max(1, rgba.height() - py));
    return rgba.copy(px, py, pw, ph);
}

}  // namespace

std::vector<AgentScopeAnchorRequest> AgentScopesHelper::parseAnchorRequests(const QJsonObject& params) {
    std::vector<AgentScopeAnchorRequest> out;
    const QJsonArray arr = params.value(QStringLiteral("anchors")).toArray();
    for (int i = 0; i < arr.size() && i < 16; ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double x = obj.contains(QStringLiteral("norm_x"))
            ? obj.value(QStringLiteral("norm_x")).toDouble(nan)
            : obj.value(QStringLiteral("x")).toDouble(nan);
        const double y = obj.contains(QStringLiteral("norm_y"))
            ? obj.value(QStringLiteral("norm_y")).toDouble(nan)
            : obj.value(QStringLiteral("y")).toDouble(nan);
        if (!std::isfinite(x) || !std::isfinite(y)) continue;
        AgentScopeAnchorRequest req;
        req.callerIndex = i;
        req.id = obj.value(QStringLiteral("id")).toString(QStringLiteral("anchor_%1").arg(i + 1));
        req.x = std::clamp(x, 0.0, 1.0);
        req.y = std::clamp(y, 0.0, 1.0);
        const QString kind = obj.value(QStringLiteral("kind")).toString(QStringLiteral("sample")).toLower();
        req.kind = (kind == QStringLiteral("skin")) ? QStringLiteral("skin") : QStringLiteral("sample");
        out.push_back(std::move(req));
    }
    return out;
}

QJsonObject AgentScopesHelper::serializeDerivedScopes(
    const sony2fuji_agent_scopes& scopes,
    bool includeHistogram,
    bool includeSkinAnchor,
    const QJsonArray* sampledAnchorsJson,
    const std::vector<int>* sampledCallerIndices
) {
    QJsonObject skinObj;
    const bool detected = includeSkinAnchor && (scopes.skin_detected != 0);
    int mappedIdx = -1;
    if (detected && scopes.skin_anchor_index >= 0) {
        if (sampledCallerIndices != nullptr &&
            static_cast<size_t>(scopes.skin_anchor_index) < sampledCallerIndices->size()) {
            mappedIdx = (*sampledCallerIndices)[static_cast<size_t>(scopes.skin_anchor_index)];
        } else {
            mappedIdx = static_cast<int>(scopes.skin_anchor_index);
        }
    }
    skinObj.insert(QStringLiteral("detected"), detected);
    skinObj.insert(
        QStringLiteral("source"),
        includeSkinAnchor ? skinSourceName(scopes.skin_source) : QStringLiteral("none")
    );
    skinObj.insert(QStringLiteral("anchor_index"), detected ? mappedIdx : -1);
    if (detected) {
        skinObj.insert(QStringLiteral("hue_deg"), scopes.skin_hue_deg);
        skinObj.insert(QStringLiteral("saturation_pct"), scopes.skin_saturation_pct);
        skinObj.insert(QStringLiteral("lightness_pct"), scopes.skin_lightness_pct);
        skinObj.insert(QStringLiteral("luma"), scopes.skin_luma);
        skinObj.insert(QStringLiteral("in_target_window"), scopes.skin_in_target_window != 0);
    } else {
        skinObj.insert(QStringLiteral("hue_deg"), QJsonValue::Null);
        skinObj.insert(QStringLiteral("saturation_pct"), QJsonValue::Null);
        skinObj.insert(QStringLiteral("lightness_pct"), QJsonValue::Null);
        skinObj.insert(QStringLiteral("luma"), 0.0);
        skinObj.insert(QStringLiteral("in_target_window"), true);
    }

    QJsonArray histArr;
    if (includeHistogram && scopes.histogram_bin_count == SONY2FUJI_AGENT_HISTOGRAM_BINS) {
        for (uint32_t i = 0; i < SONY2FUJI_AGENT_HISTOGRAM_BINS; ++i) {
            histArr.append(static_cast<qint64>(scopes.histogram[i]));
        }
    }

    QJsonObject out;
    out.insert(QStringLiteral("highlight_clip_pct"), scopes.highlight_clip_pct);
    out.insert(QStringLiteral("shadow_clip_pct"), scopes.shadow_clip_pct);
    out.insert(QStringLiteral("oversat_pct"), scopes.oversat_pct);
    out.insert(QStringLiteral("luma_mean"), scopes.luma_mean);
    out.insert(QStringLiteral("channel_clip_high_any_pct"), scopes.channel_clip_high_any_pct);
    out.insert(QStringLiteral("skin_anchor"), skinObj);
    out.insert(QStringLiteral("histogram"), histArr);
    if (sampledAnchorsJson != nullptr) {
        out.insert(QStringLiteral("anchors"), *sampledAnchorsJson);
    }
    return out;
}

QJsonObject AgentScopesHelper::analyzeImageScopes(
    const QImage& sourceImage,
    const std::array<uint32_t, 768>* cachedRgbBins,
    const QJsonObject& params,
    const QString& windowId
) {
    if (sourceImage.isNull() || sourceImage.width() <= 0 || sourceImage.height() <= 0) {
        QJsonObject data;
        data.insert(QStringLiteral("window_id"), windowId);
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("No active rendered photo available"), data);
    }

    QImage rgba = (sourceImage.format() == QImage::Format_RGBA8888)
        ? sourceImage
        : sourceImage.convertToFormat(QImage::Format_RGBA8888);

    const bool hasRoi = params.contains(QStringLiteral("roi_normalized")) &&
                        !params.value(QStringLiteral("roi_normalized")).isNull();
    if (hasRoi) {
        if (!params.value(QStringLiteral("roi_normalized")).isObject()) {
            throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("roi_normalized must be an object"));
        }
        rgba = cropNormalizedRoi(rgba, params.value(QStringLiteral("roi_normalized")).toObject(), windowId);
    }

    sony2fuji_buffer view{};
    view.data = const_cast<uchar*>(rgba.constBits());
    view.size_bytes = static_cast<size_t>(rgba.sizeInBytes());
    view.width = static_cast<uint32_t>(rgba.width());
    view.height = static_cast<uint32_t>(rgba.height());
    view.stride_bytes = static_cast<uint32_t>(rgba.bytesPerLine());
    view.pixel_format = SONY2FUJI_PIXEL_RGBA8;

    sony2fuji_bsh_diagnose_options diagOpts{};
    diagOpts.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION;
    diagOpts.struct_size = sizeof(diagOpts);
    diagOpts.sample_stride = 0u;
    diagOpts.reserved = 0u;

    sony2fuji_bsh_diagnosis diag{};
    diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION;
    diag.struct_size = sizeof(diag);
    if (sony2fuji_diagnose_image(&view, &diagOpts, &diag) != SONY2FUJI_STATUS_OK) {
        throw AgentRpcException(AgentRpcErrorCode::InternalError, QStringLiteral("Native BSH diagnosis failed"));
    }

    const std::vector<AgentScopeAnchorRequest> reqAnchors = parseAnchorRequests(params);
    std::vector<sony2fuji_agent_anchor_sample> samples;
    std::vector<int> sampledCallerIndices;
    samples.reserve(reqAnchors.size());
    sampledCallerIndices.reserve(reqAnchors.size());
    QJsonArray sampledAnchorsJson;
    for (const auto& req : reqAnchors) {
        sony2fuji_agent_probe_result probe{};
        probe.version = SONY2FUJI_AGENT_PROBE_VERSION;
        probe.struct_size = sizeof(probe);
        if (sony2fuji_sample_agent_probe(
                &view,
                static_cast<float>(req.x),
                static_cast<float>(req.y),
                req.kind == QStringLiteral("skin") ? 1 : 0,
                &probe
            ) == SONY2FUJI_STATUS_OK) {
            samples.push_back(probe.anchor);
            sampledCallerIndices.push_back(req.callerIndex);
            QJsonObject aObj;
            aObj.insert(QStringLiteral("id"), req.id);
            aObj.insert(QStringLiteral("x"), req.x);
            aObj.insert(QStringLiteral("y"), req.y);
            aObj.insert(QStringLiteral("norm_x"), req.x);
            aObj.insert(QStringLiteral("norm_y"), req.y);
            aObj.insert(QStringLiteral("kind"), req.kind);
            aObj.insert(QStringLiteral("hue_deg"), probe.anchor.hue_deg);
            aObj.insert(QStringLiteral("saturation_pct"), probe.anchor.saturation_pct);
            aObj.insert(QStringLiteral("lightness_pct"), probe.anchor.brightness_pct);
            aObj.insert(QStringLiteral("luma"), probe.anchor.luma);
            aObj.insert(QStringLiteral("r"), static_cast<int>(probe.rgb_8bit[0]));
            aObj.insert(QStringLiteral("g"), static_cast<int>(probe.rgb_8bit[1]));
            aObj.insert(QStringLiteral("b"), static_cast<int>(probe.rgb_8bit[2]));
            sampledAnchorsJson.append(aObj);
        }
    }

    const bool includeHistogram = params.value(QStringLiteral("include_histogram")).toBool(true);
    const bool includeSkinAnchor = params.value(QStringLiteral("include_skin_anchor")).toBool(true);

    std::array<uint32_t, 768> computedBins{};
    const uint32_t* binsPtr = nullptr;
    if (includeHistogram) {
        if (cachedRgbBins != nullptr && !hasRoi) {
            binsPtr = cachedRgbBins->data();
        } else {
            uint32_t sh = 0u;
            uint32_t hi = 0u;
            if (sony2fuji_analyze_image(&view, SONY2FUJI_GPU_AUTO, computedBins.data(), &sh, &hi, nullptr) == SONY2FUJI_STATUS_OK) {
                binsPtr = computedBins.data();
            }
        }
    }

    sony2fuji_agent_scopes derived{};
    derived.version = SONY2FUJI_AGENT_SCOPES_VERSION;
    derived.struct_size = sizeof(derived);
    if (sony2fuji_derive_agent_scopes(
            &diag,
            samples.empty() ? nullptr : samples.data(),
            static_cast<uint32_t>(samples.size()),
            binsPtr,
            &derived
        ) != SONY2FUJI_STATUS_OK) {
        throw AgentRpcException(AgentRpcErrorCode::InternalError, QStringLiteral("Native agent scopes derivation failed"));
    }

    QJsonObject out = serializeDerivedScopes(
        derived, includeHistogram, includeSkinAnchor, &sampledAnchorsJson, &sampledCallerIndices
    );
    out.insert(QStringLiteral("window_id"), windowId);
    return out;
}

}  // namespace rawlab
