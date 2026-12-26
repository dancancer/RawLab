#include "AgentMaskMapper.h"
#include "AgentParameterMapper.h"
#include "Bridge/LocalizedText.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <vector>

namespace rawlab {

namespace {

QByteArray encodeJsonFragment(const QJsonValue& value) {
    const QByteArray wrapped = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    if (wrapped.size() < 2) return {};
    return wrapped.mid(1, wrapped.size() - 2);
}

}  // namespace

QString AgentMaskEditResolution::reasonWireString() const {
    switch (reason) {
        case SONY2FUJI_AGENT_MASK_EDIT_OK: return QStringLiteral("ok");
        case SONY2FUJI_AGENT_MASK_EDIT_HDR_UNSUPPORTED: return QStringLiteral("hdr_unsupported");
        case SONY2FUJI_AGENT_MASK_EDIT_MULTIPLE_LISTS: return QStringLiteral("multiple_lists");
        case SONY2FUJI_AGENT_MASK_EDIT_MALFORMED: return QStringLiteral("malformed");
        case SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID: return QStringLiteral("duplicate_id");
        case SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED: return QStringLiteral("limit_exceeded");
        case SONY2FUJI_AGENT_MASK_EDIT_UNKNOWN_KIND: return QStringLiteral("unknown_kind");
        case SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA: return QStringLiteral("missing_data");
        case SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH: return QStringLiteral("raster_mismatch");
        case SONY2FUJI_AGENT_MASK_EDIT_CHANGED_SINCE_READ: return QStringLiteral("changed_since_read");
    }
    return QStringLiteral("malformed");
}

QString AgentMaskEditResolution::uiRefusal() const {
    if (!isRefused()) return {};
    switch (reason) {
        case SONY2FUJI_AGENT_MASK_EDIT_HDR_UNSUPPORTED:
            return localizedText(QStringLiteral("HDR 模式下无法编辑蒙版，已保留原有蒙版。"));
        case SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH:
            return localizedText(QStringLiteral("找不到对应的图像蒙版，已保留当前照片中的蒙版。"));
        case SONY2FUJI_AGENT_MASK_EDIT_CHANGED_SINCE_READ:
            return localizedText(QStringLiteral("AI 助手没有看到最新的蒙版，已保留当前蒙版。"));
        default:
            return localizedText(QStringLiteral("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。"));
    }
}

QJsonObject AgentMaskEditResolution::replyObject() const {
    return QJsonObject{
        {QStringLiteral("status"), isRefused() ? QStringLiteral("refused") : QStringLiteral("applied")},
        {QStringLiteral("reason"), reasonWireString()},
        {QStringLiteral("detail"), detail},
        {QStringLiteral("added"), addedLayers},
        {QStringLiteral("changed"), changedLayers},
        {QStringLiteral("removed"), removedLayers},
    };
}

// 旧版本存下的图层和组件可能没有编号；编号由核心按固定规则补，列给代理、合并和比较时用的是同一批。
LocalMaskStackState withMaskIds(const LocalMaskStackState& masks) {
    const auto unnamed = [](const auto& item) { return item.id.empty(); };
    if (std::any_of(masks.layers.begin(), masks.layers.end(), [&](const LocalMaskLayerState& layer) {
            return unnamed(layer) || std::any_of(layer.components.begin(), layer.components.end(), unnamed);
        })) {
        const auto filled = resolveAgentMaskEdit(QJsonObject{{QStringLiteral("local.masks"), QJsonArray{}}}, masks, &masks);
        if (!filled.isRefused()) return filled.stack;
    }
    return masks;
}

// 给代理看的蒙版不带 raster.data：它有上百 KB，对模型没有意义。
QJsonArray layersWithoutRasterData(const LocalMaskStackState& masks) {
    QJsonArray layers = withMaskIds(masks).toJson().value(QStringLiteral("layers")).toArray();
    for (qsizetype li = 0; li < layers.size(); ++li) {
        QJsonObject layer = layers.at(li).toObject();
        QJsonArray components = layer.value(QStringLiteral("components")).toArray();
        for (qsizetype ci = 0; ci < components.size(); ++ci) {
            QJsonObject component = components.at(ci).toObject();
            if (!component.contains(QStringLiteral("raster"))) continue;
            QJsonObject raster = component.value(QStringLiteral("raster")).toObject();
            raster.remove(QStringLiteral("data"));
            component.insert(QStringLiteral("raster"), raster);
            components.replace(ci, component);
        }
        layer.insert(QStringLiteral("components"), components);
        layers.replace(li, layer);
    }
    return layers;
}

// 统一通过 lutools 单源核心按差异合并蒙版；客户端只用严格解码器读取核心输出并映射本地化拒绝提示。
AgentMaskEditResolution resolveAgentMaskEdit(
    const QJsonObject& rawChanges, const LocalMaskStackState& storedMasks, const LocalMaskStackState* knownMasks) {
    AgentMaskEditResolution out;
    std::vector<QJsonValue> nonNullValues;
    for (auto it = rawChanges.constBegin(); it != rawChanges.constEnd(); ++it) {
        if (AgentParameterMapper::normalizeFieldAlias(it.key()) != QStringLiteral("local.masks")) continue;
        out.hadMaskPart = true;
        if (!it.value().isNull()) nonNullValues.push_back(it.value());
    }
    if (!out.hadMaskPart) return out;
    if (nonNullValues.size() > 1u) {
        out.reason = SONY2FUJI_AGENT_MASK_EDIT_MULTIPLE_LISTS;
        out.detail = QStringLiteral("More than one mask list in one edit");
        return out;
    }
    if (nonNullValues.empty()) {
        out.reason = SONY2FUJI_AGENT_MASK_EDIT_OK;
        out.stack = storedMasks;
        return out;
    }

    const QByteArray storedJson = QJsonDocument(storedMasks.toJson()).toJson(QJsonDocument::Compact);
    const QByteArray knownJson = knownMasks == &storedMasks ? storedJson
        : (knownMasks ? QJsonDocument(knownMasks->toJson()).toJson(QJsonDocument::Compact) : QByteArray());
    const QByteArray editJson = encodeJsonFragment(nonNullValues.front());
    if (editJson.isEmpty()) {
        out.reason = SONY2FUJI_AGENT_MASK_EDIT_MALFORMED;
        out.detail = QStringLiteral("Mask edit value is not valid JSON");
        return out;
    }

    sony2fuji_agent_mask_edit_result_v1 coreRes{};
    coreRes.version = SONY2FUJI_AGENT_MASK_EDIT_RESULT_VERSION;
    coreRes.struct_size = sizeof(coreRes);
    const sony2fuji_status status = sony2fuji_apply_agent_mask_edit(
        storedJson.constData(), knownJson.constData(), editJson.constData(), &coreRes);

    const QByteArray canonicalJson = (coreRes.canonical_masks_json.data && coreRes.canonical_masks_json.size_bytes > 0u)
        ? QByteArray(static_cast<const char*>(coreRes.canonical_masks_json.data),
                     static_cast<qsizetype>(coreRes.canonical_masks_json.size_bytes))
        : QByteArray();
    const QString detail = (coreRes.detail_utf8.data && coreRes.detail_utf8.size_bytes > 0u)
        ? QString::fromUtf8(static_cast<const char*>(coreRes.detail_utf8.data),
                            static_cast<qsizetype>(coreRes.detail_utf8.size_bytes))
        : QString();
    sony2fuji_release_blob(&coreRes.canonical_masks_json);
    sony2fuji_release_blob(&coreRes.detail_utf8);

    if (status != SONY2FUJI_STATUS_OK) {
        out.reason = SONY2FUJI_AGENT_MASK_EDIT_MALFORMED;
        out.detail = QStringLiteral("Core mask edit FFI failed");
        return out;
    }

    out.reason = coreRes.reason;
    out.detail = detail;
    if (coreRes.reason != SONY2FUJI_AGENT_MASK_EDIT_OK) {
        return out;
    }

    const QJsonDocument parsed = QJsonDocument::fromJson(canonicalJson);
    if (!parsed.isObject()) {
        out.reason = SONY2FUJI_AGENT_MASK_EDIT_MALFORMED;
        out.detail = QStringLiteral("Canonical mask output failed strict decode");
        return out;
    }
    out.addedLayers = static_cast<int>(coreRes.added_layers);
    out.changedLayers = static_cast<int>(coreRes.changed_layers);
    out.removedLayers = static_cast<int>(coreRes.removed_layers);
    out.stack = LocalMaskStackState::fromJson(parsed.object()).normalized();
    return out;
}

}  // namespace rawlab
