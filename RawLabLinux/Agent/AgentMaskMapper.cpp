#include "AgentMaskMapper.h"
#include "Bridge/Workflow/AdjustmentTransferBridge.h"

#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace rawlab {
namespace {

// 栅格数据只有 lutools 能解码；字段合规不代表能渲染。
bool rasterDataDecodes(const LocalMaskStackState& masks) {
    if (!masks.hasRaster()) return true;
    const QJsonObject source{
        {QStringLiteral("identifier"), QStringLiteral("masks")}, {QStringLiteral("is_raw"), false},
        {QStringLiteral("processing_version"), 1}, {QStringLiteral("recipe"), QJsonValue::Null}
    };
    const QJsonObject payload{
        {QStringLiteral("payload_version"), 1}, {QStringLiteral("scope_version"), 1}, {QStringLiteral("source"), source},
        {QStringLiteral("values"), QJsonObject{}}, {QStringLiteral("local_masks"), masks.toJson()}
    };
    return AdjustmentTransferBridge::validateTransferPayload(payload, nullptr, nullptr);
}

std::vector<QJsonObject> rastersInLayer(const QJsonArray& layers, const QString& layerId) {
    std::vector<QJsonObject> rasters;
    for (const QJsonValue& layer : layers) {
        if (layer[QStringLiteral("id")].toString() != layerId) continue;
        for (const QJsonValue& component : layer[QStringLiteral("components")].toArray()) {
            if (component[QStringLiteral("kind")].toString() == QStringLiteral("raster")) rasters.push_back(component.toObject());
        }
    }
    return rasters;
}

// 代理送回的图像蒙版没有 data，从照片当前的蒙版补齐：图层 id、组件 id 和给出的其他栅格字段都要一致。
// 找不到唯一对应的蒙版就抛错。漏写组件列表或 kind 写错也一样，否则解析时会悄悄丢掉这个组件。
QJsonArray fillRasterData(QJsonArray layers, const LocalMaskStackState& storedMasks) {
    static const QStringList kShapeKinds = {
        QStringLiteral("linear_gradient"), QStringLiteral("radial_gradient"), QStringLiteral("brush"),
        QStringLiteral("luminance_range"), QStringLiteral("color_range"), QStringLiteral("low_sat_protect")
    };
    static const QStringList kLayerKeys = {
        QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("enabled"), QStringLiteral("inverted"),
        QStringLiteral("amount"), QStringLiteral("components"), QStringLiteral("adjustments")
    };
    const QJsonArray stored = storedMasks.toJson().value(QStringLiteral("layers")).toArray();
    for (qsizetype li = 0; li < layers.size(); ++li) {
        if (!layers.at(li).isObject()) continue;
        QJsonObject layer = layers.at(li).toObject();
        const QString layerId = layer.value(QStringLiteral("id")).toString();
        const std::vector<QJsonObject> rasters = rastersInLayer(stored, layerId);
        const auto notFound = [&](const QString& componentId) {
            return AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral(
                "Image mask not found: layer \"%1\", component \"%2\". Send it back as listed, with the same ids, size and source")
                .arg(layerId, componentId));
        };
        const QStringList layerKeys = layer.keys();
        if (layer.value(QStringLiteral("components")).toArray().isEmpty() &&
            std::any_of(layerKeys.begin(), layerKeys.end(), [](const QString& key) { return !kLayerKeys.contains(key); })) {
            // 形状直接写在图层上时这里读不出来，存下来会是一个空图层。
            throw AgentRpcException(AgentRpcErrorCode::InvalidParams,
                QStringLiteral("Mask layer \"%1\" must list its shape in components").arg(layerId));
        }
        if (!layer.value(QStringLiteral("components")).isArray()) {
            if (!rasters.empty()) throw notFound(rasters.front().value(QStringLiteral("id")).toString());
            layers.replace(li, layer);
            continue;
        }
        QJsonArray components = layer.value(QStringLiteral("components")).toArray();
        for (qsizetype ci = 0; ci < components.size(); ++ci) {
            QJsonObject component = components.at(ci).toObject();
            const QString id = component.value(QStringLiteral("id")).toString();
            const auto hasId = [&](const QJsonObject& raster) { return raster.value(QStringLiteral("id")).toString() == id; };
            const bool hasRaster = component.value(QStringLiteral("raster")).isObject();
            if (component.value(QStringLiteral("kind")).toString().isEmpty() && hasRaster) {
                component.insert(QStringLiteral("kind"), QStringLiteral("raster"));
            }
            const QString kind = component.value(QStringLiteral("kind")).toString();
            if (kind != QStringLiteral("raster")) {
                if (!kShapeKinds.contains(kind)) throw notFound(id);
                components.replace(ci, component);
                continue;
            }
            const QJsonValue givenValue = component.value(QStringLiteral("raster"));
            const QJsonObject given = givenValue.toObject();
            if (given.contains(QStringLiteral("data")) || !(givenValue.isUndefined() || givenValue.isObject())) {
                components.replace(ci, component);
                continue;
            }
            QJsonObject match;
            for (const QJsonObject& candidate : rasters) {
                const QJsonObject raster = candidate.value(QStringLiteral("raster")).toObject();
                const QStringList keys = given.keys();
                if (!hasId(candidate) || !std::all_of(keys.begin(), keys.end(), [&](const QString& key) {
                        // 羽化是可以改的参数，不用来认蒙版。
                        return key == QStringLiteral("feather") || raster.value(key) == given.value(key);
                    })) {
                    continue;
                }
                if (!match.isEmpty() && match != raster) throw notFound(id);
                match = raster;
            }
            if (match.isEmpty()) throw notFound(id);
            if (given.contains(QStringLiteral("feather"))) {
                match.insert(QStringLiteral("feather"), given.value(QStringLiteral("feather")));
            }
            component.insert(QStringLiteral("raster"), match);
            components.replace(ci, component);
        }
        layer.insert(QStringLiteral("components"), components);
        layers.replace(li, layer);
    }
    return layers;
}

// 没有 id 的图层和组件，代理以后没法指明改哪一个，这里补成 "<prefix><marker><位置>"。位置号被占用时从列表末尾往后找，
// 超过长度上限时截短 prefix。两项同 id 时分不清代理指的是哪一个，按 id 删除还会一起删掉，所以整次拒绝。
template <typename Items>
void giveFreeIds(Items& items, const std::string& prefix, const std::string& marker) {
    std::set<std::string> taken;
    for (const auto& item : items) {
        if (item.id.empty() || taken.insert(item.id).second) continue;
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral(
            "Two mask layers or components have the id \"%1\". Give each one its own id").arg(QString::fromStdString(item.id)));
    }
    size_t position = 0u;
    for (auto& item : items) {
        size_t number = ++position;
        while (item.id.empty()) {
            const std::string suffix = marker + std::to_string(number);
            const std::string id = sanitizeLocalEditUtf8(prefix, kLocalMaskMaxIdBytes - suffix.size()) + suffix;
            if (taken.insert(id).second) item.id = id;
            number = std::max(number, items.size()) + 1u;
        }
    }
}

}  // namespace

// 给代理看的蒙版不带 raster.data：它有上百 KB，对模型没有意义。
QJsonArray layersWithoutRasterData(const LocalMaskStackState& masks) {
    QJsonArray layers = masks.toJson().value(QStringLiteral("layers")).toArray();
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

bool mentionsRaster(const QJsonValue& value) {
    if (value.isArray()) {
        const QJsonArray items = value.toArray();
        return std::any_of(items.begin(), items.end(), [](const QJsonValue& item) { return mentionsRaster(item); });
    }
    const QJsonObject object = value.toObject();
    return object.contains(QStringLiteral("raster")) || object.value(QStringLiteral("kind")).toString() == QStringLiteral("raster") ||
           std::any_of(object.begin(), object.end(), [](const QJsonValue& field) { return mentionsRaster(field); });
}

LocalMaskStackState masksFromAgent(const QJsonValue& value, const LocalMaskStackState& storedMasks) {
    if (!value.isArray() && !value.isObject()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("local.masks must be an array or object"));
    }
    QJsonObject wrapper = value.toObject();
    if (value.isArray()) wrapper.insert(QStringLiteral("layers"), value.toArray());
    // 照片当前的蒙版和这次修改里都没有图像蒙版时，照原来的读法。
    if (!storedMasks.hasRaster() && !mentionsRaster(value)) return LocalMaskStackState::fromJson(wrapper).normalized();
    if (!wrapper.value(QStringLiteral("layers")).isArray()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("local.masks.layers must be an array"));
    }
    const QJsonArray layers = fillRasterData(wrapper.value(QStringLiteral("layers")).toArray(), storedMasks);
    wrapper.insert(QStringLiteral("layers"), layers);
    LocalMaskStackState masks = LocalMaskStackState::fromJson(wrapper).normalized();
    qsizetype sent = 0;
    for (const QJsonValue& layer : layers) {
        for (const QJsonValue& component : layer[QStringLiteral("components")].toArray()) {
            sent += component[QStringLiteral("kind")].toString() == QStringLiteral("raster") ? 1 : 0;
        }
    }
    qsizetype kept = 0;
    for (const auto& layer : masks.layers) {
        kept += std::count_if(layer.components.begin(), layer.components.end(),
                              [](const auto& component) { return component.kind == MaskComponentKind::Raster; });
    }
    giveFreeIds(masks.layers, "mask", "-");
    for (auto& layer : masks.layers) giveFreeIds(layer.components, layer.id, "-c");
    // 不合规、解不开或因超出图层数量被截掉的图像蒙版，写进照片后无法还原，整次修改都不接受。
    if (kept != sent || !masks.rastersValid() || !rasterDataDecodes(masks)) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("local.masks contains an invalid raster component"));
    }
    return masks;
}

}  // namespace rawlab
