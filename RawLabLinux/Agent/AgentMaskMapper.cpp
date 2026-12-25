#include "AgentMaskMapper.h"
#include "Bridge/LocalizedText.h"
#include "Bridge/Workflow/AdjustmentTransferBridge.h"

#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <cmath>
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
                .arg(layerId, componentId), {}, localizedText(QStringLiteral("找不到对应的图像蒙版，已保留当前照片中的蒙版。")));
        };
        const QStringList layerKeys = layer.keys();
        if (layer.value(QStringLiteral("components")).toArray().isEmpty() &&
            std::any_of(layerKeys.begin(), layerKeys.end(), [](const QString& key) { return !kLayerKeys.contains(key); })) {
            // 形状直接写在图层上时这里读不出来，存下来会是一个空图层。
            throw AgentRpcException(AgentRpcErrorCode::InvalidParams,
                QStringLiteral("Mask layer \"%1\" must list its shape in components").arg(layerId),
                {}, localizedText(QStringLiteral("已保留原有图像蒙版：蒙版列表无效或超出上限。")));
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
                const QJsonValue featherVal = given.value(QStringLiteral("feather"));
                if (featherVal.isDouble() && featherVal.toDouble() == 0.0) {
                    match.remove(QStringLiteral("feather"));
                } else {
                    match.insert(QStringLiteral("feather"), featherVal);
                }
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
            "Two mask layers or components have the id \"%1\". Give each one its own id").arg(QString::fromStdString(item.id)),
            {}, localizedText(QStringLiteral("存在重复的蒙版图层或组件编号，已保留当前照片中的蒙版。")));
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

const LocalMaskLayerState* findUniqueStoredLayer(const LocalMaskStackState& storedMasks, const QString& layerId) {
    if (layerId.isEmpty()) return nullptr;
    const std::string target = layerId.toStdString();
    const LocalMaskLayerState* found = nullptr;
    for (const auto& layer : storedMasks.layers) {
        if (layer.id != target) continue;
        if (found != nullptr) return nullptr;
        found = &layer;
    }
    return found;
}

bool hasShorthandAdjustmentKeys(const QJsonObject& adj) {
    static const QStringList kShorthandKeys = {
        QStringLiteral("light.exposure"), QStringLiteral("exposure"),
        QStringLiteral("light.contrast"), QStringLiteral("light.highlights"),
        QStringLiteral("light.shadows"), QStringLiteral("tone.black_point"),
        QStringLiteral("tone.white_point"), QStringLiteral("color.saturation"),
        QStringLiteral("effects.texture"), QStringLiteral("effects.clarity"),
        QStringLiteral("effects.dehaze"), QStringLiteral("detail.sharpening")
    };
    return std::any_of(kShorthandKeys.cbegin(), kShorthandKeys.cend(),
                       [&](const QString& key) { return adj.contains(key); });
}

bool hasPercentScaleUnitSlider(const QJsonObject& adj) {
    static const QStringList kUnitKeys = {
        QStringLiteral("contrast"), QStringLiteral("highlights"), QStringLiteral("shadows"),
        QStringLiteral("black_point"), QStringLiteral("white_point"), QStringLiteral("saturation"),
        QStringLiteral("texture"), QStringLiteral("clarity"), QStringLiteral("dehaze"),
        QStringLiteral("sharpening"), QStringLiteral("denoise")
    };
    return std::any_of(kUnitKeys.cbegin(), kUnitKeys.cend(), [&](const QString& key) {
        const QJsonValue val = adj.value(key);
        return val.isDouble() && std::isfinite(val.toDouble()) && std::abs(val.toDouble()) > 1.0;
    });
}

bool layerNamesInlineShape(const QJsonObject& layer) {
    static const QStringList kShapes = {
        QStringLiteral("linear"), QStringLiteral("linear_gradient"),
        QStringLiteral("radial"), QStringLiteral("radial_gradient"),
        QStringLiteral("brush"), QStringLiteral("luminance_range"),
        QStringLiteral("color_range"), QStringLiteral("low_sat_protect")
    };
    const QJsonValue kindVal = layer.value(QStringLiteral("kind"));
    if (!kindVal.isUndefined() && !kindVal.isNull()) {
        return kShapes.contains(kindVal.toString());
    }
    return std::any_of(kShapes.cbegin(), kShapes.cend(), [&](const QString& key) {
        return layer.contains(key) && !layer.value(key).isNull();
    });
}

// 简写 adjustments 只覆盖明确点名的滑块；命中已有图层 id 时，保留省略的组件、未点名的滑块、色调曲线与图层元数据。
QJsonArray resolveShorthandLayerAdjustments(QJsonArray layers, const LocalMaskStackState& storedMasks) {
    auto clampF = [](double value, float lo, float hi) -> float {
        return std::isfinite(value) ? static_cast<float>(std::clamp(value, static_cast<double>(lo), static_cast<double>(hi))) : 0.0f;
    };
    auto readNumber = [](const QJsonObject& obj, std::initializer_list<const char*> keys, double& out) -> bool {
        for (const char* key : keys) {
            const QJsonValue val = obj.value(QString::fromLatin1(key));
            if (val.isDouble() && std::isfinite(val.toDouble())) {
                out = val.toDouble();
                return true;
            }
        }
        return false;
    };
    auto scaleUnit = [](double v, bool invertLarge = false) -> double {
        if (std::abs(v) > 1.0) return (invertLarge ? -v : v) / 100.0;
        return v;
    };

    for (qsizetype i = 0; i < layers.size(); ++i) {
        if (!layers.at(i).isObject()) continue;
        QJsonObject layer = layers.at(i).toObject();
        const LocalMaskLayerState* existing = findUniqueStoredLayer(storedMasks, layer.value(QStringLiteral("id")).toString());
        const bool hadComponents = layer.contains(QStringLiteral("components")) && !layer.value(QStringLiteral("components")).isNull();
        const bool isPartialPatch = existing != nullptr &&
            (!hadComponents || !layer.contains(QStringLiteral("enabled")) ||
             !layer.contains(QStringLiteral("inverted")) || !layer.contains(QStringLiteral("amount")));

        // 命中已有非栅格图层且省略 components 时，保留该图层原有组件，避免简写局部改滑块清空画笔/渐变形状。
        if (existing != nullptr && !hadComponents && !layerNamesInlineShape(layer)) {
            const bool existingHasRaster = std::any_of(existing->components.begin(), existing->components.end(),
                                                       [](const MaskComponentState& c) { return c.kind == MaskComponentKind::Raster; });
            if (!existingHasRaster) {
                layer.insert(QStringLiteral("components"), existing->toJson().value(QStringLiteral("components")));
            }
        }

        const QJsonValue adjVal = layer.value(QStringLiteral("adjustments"));
        const QJsonObject adjObj = adjVal.isObject() ? adjVal.toObject() : QJsonObject{};
        const bool shouldMergeAdjustments = adjVal.isObject() &&
            (hasShorthandAdjustmentKeys(adjObj) || hasPercentScaleUnitSlider(adjObj) || isPartialPatch);

        if (shouldMergeAdjustments) {
            // 带点号的 UI 键始终按百分制解析；仅纯名允许 -1..1 规范值；light.exposure 保持 EV。
            auto readUnit = [&](const char* dotKey, const char* plainKey, bool invertPercent, float& target) {
                double val = 0.0;
                if (readNumber(adjObj, {dotKey}, val)) {
                    target = clampF((invertPercent ? -val : val) / 100.0, -1.0f, 1.0f);
                } else if (readNumber(adjObj, {plainKey}, val)) {
                    target = clampF(scaleUnit(val, invertPercent), -1.0f, 1.0f);
                }
            };
            LocalAdjustmentsState merged = existing ? existing->adjustments : LocalAdjustmentsState{};
            double v = 0.0;
            if (readNumber(adjObj, {"light.exposure", "exposure_ev", "exposure"}, v)) merged.exposureEv = clampF(v, -4.0f, 4.0f);
            readUnit("light.contrast", "contrast", false, merged.contrast);
            readUnit("light.highlights", "highlights", true, merged.highlights);
            readUnit("light.shadows", "shadows", false, merged.shadows);
            readUnit("tone.black_point", "black_point", false, merged.blackPoint);
            readUnit("tone.white_point", "white_point", false, merged.whitePoint);
            if (readNumber(adjObj, {"temperature"}, v)) merged.temperature = clampF(v, -100.0f, 100.0f);
            if (readNumber(adjObj, {"tint"}, v)) merged.tint = clampF(v, -100.0f, 100.0f);
            readUnit("color.saturation", "saturation", false, merged.saturation);
            if (readNumber(adjObj, {"hue_shift"}, v)) merged.hueShift = clampF(v, -180.0f, 180.0f);
            readUnit("effects.texture", "texture", false, merged.texture);
            readUnit("effects.clarity", "clarity", false, merged.clarity);
            readUnit("effects.dehaze", "dehaze", false, merged.dehaze);
            readUnit("detail.sharpening", "sharpening", false, merged.sharpening);
            if (readNumber(adjObj, {"denoise"}, v)) merged.denoise = clampF(v > 1.0 ? v / 100.0 : v, 0.0f, 1.0f);
            if (adjObj.value(QStringLiteral("tone_curve")).isObject()) {
                merged.toneCurve = ToneCurveShape::fromJson(adjObj.value(QStringLiteral("tone_curve")).toObject());
            } else if (adjObj.value(QStringLiteral("toneCurve")).isObject()) {
                merged.toneCurve = ToneCurveShape::fromJson(adjObj.value(QStringLiteral("toneCurve")).toObject());
            }
            layer.insert(QStringLiteral("adjustments"), merged.normalized().toJson());
        } else if (isPartialPatch && !adjVal.isObject() && existing != nullptr) {
            layer.insert(QStringLiteral("adjustments"), existing->adjustments.normalized().toJson());
        }

        if (existing != nullptr && (shouldMergeAdjustments || isPartialPatch)) {
            if (!layer.contains(QStringLiteral("name")) && !existing->name.empty()) {
                layer.insert(QStringLiteral("name"), QString::fromStdString(existing->name));
            }
            if (!layer.contains(QStringLiteral("enabled"))) layer.insert(QStringLiteral("enabled"), existing->enabled);
            if (!layer.contains(QStringLiteral("inverted"))) layer.insert(QStringLiteral("inverted"), existing->inverted);
            if (!layer.contains(QStringLiteral("amount"))) layer.insert(QStringLiteral("amount"), static_cast<double>(existing->amount));
        }
        layers.replace(i, layer);
    }
    return layers;
}

LocalMaskStackState masksFromAgent(const QJsonValue& value, const LocalMaskStackState& storedMasks) {
    if (!value.isArray() && !value.isObject()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("local.masks must be an array or object"),
            {}, storedMasks.hasRaster() ? localizedText(QStringLiteral("已保留原有图像蒙版：蒙版列表无效或超出上限。")) : QString());
    }
    QJsonObject wrapper = value.toObject();
    if (value.isArray()) wrapper.insert(QStringLiteral("layers"), value.toArray());
    // 照片当前的蒙版和这次修改里都没有图像蒙版时，照原来的读法（同时支持简写 adjustments 保留未点名滑块与曲线）。
    if (!storedMasks.hasRaster() && !mentionsRaster(value)) {
        if (wrapper.value(QStringLiteral("layers")).isArray()) {
            wrapper.insert(QStringLiteral("layers"), resolveShorthandLayerAdjustments(wrapper.value(QStringLiteral("layers")).toArray(), storedMasks));
        }
        return LocalMaskStackState::fromJson(wrapper).normalized();
    }
    if (!wrapper.value(QStringLiteral("layers")).isArray()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("local.masks.layers must be an array"),
            {}, localizedText(QStringLiteral("已保留原有图像蒙版：蒙版列表无效或超出上限。")));
    }
    const QJsonArray layers = resolveShorthandLayerAdjustments(
        fillRasterData(wrapper.value(QStringLiteral("layers")).toArray(), storedMasks), storedMasks);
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
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("local.masks contains an invalid raster component"),
            {}, localizedText(QStringLiteral("已保留原有图像蒙版：蒙版列表无效或超出上限。")));
    }
    return masks;
}

}  // namespace rawlab
