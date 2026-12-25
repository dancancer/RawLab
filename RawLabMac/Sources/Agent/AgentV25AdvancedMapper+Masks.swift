import Foundation
@preconcurrency import RawLabKit

extension AgentV25AdvancedMapper {
    /// 代理看到的蒙版不含栅格数据：它有上百 KB，对模型没有意义。
    static func withoutRasterData(_ value: JSONValue) -> JSONValue {
        switch value {
        case .array(let items):
            return .array(items.map(withoutRasterData))
        case .object(var object):
            if case .object(var raster)? = object["raster"] {
                raster["data"] = nil
                object["raster"] = .object(raster)
            }
            return .object(object.mapValues(withoutRasterData))
        default:
            return value
        }
    }

    /// 代理修改图像蒙版的唯一入口。照片当前的蒙版 stored 和这次修改里都没有图像蒙版时原样返回，解析和回复都不变。
    /// 代理看到的图像蒙版没有数据，在这里从 stored 补齐；找不到唯一对应的蒙版就抛错，调用方不得应用这次修改。
    /// 其他接受不了的情况去掉蒙版这一项：refusal 供外部协议保持英文，uiRefusal 供应用界面显示本地化文案。
    static func resolvingImageMasks(
        in changes: [String: Any], from stored: LocalMaskStackSettings, isHDREditing: Bool
    ) throws -> (changes: [String: Any], refusal: String?, uiRefusal: String?) {
        let masks = changes.filter { resolveCanonicalFieldID($0.key) == "local.masks" }
        guard let (key, value) = masks.first, stored.containsRaster || masks.values.contains(where: mentionsRaster) else { return (changes, nil, nil) }
        var resolved = changes.filter { masks[$0.key] == nil }
        guard !isHDREditing else {
            return (resolved, "Image masks cannot be edited in HDR mode", L10n.text("HDR 模式下无法编辑图像蒙版。"))
        }
        // 一次修改用两个字段名各给一份列表时，后应用的一份会顶替图像蒙版，所以两份都不接受。
        guard masks.count == 1 else {
            return (resolved, "Image masks were left unchanged: the edit has more than one mask list", L10n.text("已保留原有图像蒙版：本次修改包含多份蒙版列表。"))
        }
        guard let stack = try decodeImageMaskStack(value, from: stored).flatMap(AgentV25ParameterMapper.localMasksJSON),
              let list = AgentV25ParameterMapper.sanitizeLocalMasksJSON(stack.foundationObject, stored: stored) else {
            return (resolved, "Image masks were left unchanged: the mask list is invalid or over the limit", L10n.text("已保留原有图像蒙版：蒙版列表无效或超出上限。"))
        }
        resolved[key] = list.foundationObject
        return (resolved, nil, nil)
    }

    private static func mentionsRaster(_ value: Any) -> Bool {
        if let dict = value as? [String: Any] {
            return dict["raster"] != nil || dict["kind"] as? String == "raster" || dict.values.contains(where: mentionsRaster)
        }
        return (value as? [Any])?.contains(where: mentionsRaster) ?? false
    }

    private static func decodeImageMaskStack(_ value: Any, from stored: LocalMaskStackSettings) throws -> LocalMaskStackSettings? {
        guard var items = ((value as? [String: Any])?["layers"] ?? value) as? [[String: Any]] else { return nil }
        for index in items.indices { try fillRasterData(in: &items[index], from: stored) }
        var stack = LocalMaskStackSettings()
        for (index, item) in items.enumerated() {
            guard var layer = imageMaskLayer(item, index: index, stored: stored) else { return nil }
            if item["name"] == nil, stored.layers.contains(where: { $0.id == layer.id && $0.name.isEmpty }) { layer.name = "" }
            stack.layers.append(layer)
        }
        guard stack.isValid else { return nil }
        // 两项同 id 时分不清代理指的是哪一个，按 id 删除还会一起删掉，所以整次拒绝。
        for ids in [stack.layers.map(\.id)] + stack.layers.map({ $0.components.map(\.id) }) {
            var seen = Set<String>()
            for id in ids where !id.isEmpty && !seen.insert(id).inserted {
                throw AgentRpcError(
                    code: .invalidParams,
                    message: "Two mask layers or components have the id \"\(id)\". Give each one its own id",
                    uiMessage: L10n.text("存在重复的蒙版图层或组件编号，已保留当前照片中的蒙版。")
                )
            }
        }
        return givingFreeIDs(to: stack)
    }

    /// mask_stack 参数顶替 changes 里的 local.masks；涉及图像蒙版时两份都留下，由 resolvingImageMasks 一起拒绝。
    static func addMaskStack(_ list: Any, to changes: inout [String: Any], stored: LocalMaskStackSettings) {
        if let other = changes["local.masks"], stored.containsRaster || mentionsRaster(other) || mentionsRaster(list) { changes["local_masks"] = other }
        changes["local.masks"] = list
    }

    /// 存进照片的图层和组件都要有 id，代理才能指明改哪一个。
    static func givingFreeIDs(to stack: LocalMaskStackSettings) -> LocalMaskStackSettings {
        var stack = stack
        let layerIDs = freeIDs(for: stack.layers.map(\.id), prefix: "mask", marker: "-")
        for (index, layerID) in layerIDs.enumerated() {
            stack.layers[index].id = layerID
            let componentIDs = freeIDs(for: stack.layers[index].components.map(\.id), prefix: layerID, marker: "-c")
            for (number, id) in componentIDs.enumerated() { stack.layers[index].components[number].id = id }
        }
        return stack
    }

    /// 空的 id 补成 "<prefix><marker><位置>"。位置号被占用时从列表末尾往后找，超过长度上限时截短 prefix。
    private static func freeIDs(for ids: [String], prefix: String, marker: String) -> [String] {
        var taken = Set(ids)
        return ids.enumerated().map { index, id in
            guard id.isEmpty else { return id }
            var number = index + 1
            while true {
                let suffix = "\(marker)\(number)"
                var head = prefix
                while head.utf8.count + suffix.utf8.count > LocalMaskLimits.maxIDBytes { head.removeLast() }
                if taken.insert(head + suffix).inserted { return head + suffix }
                number = max(number, ids.count) + 1
            }
        }
    }

    private static func findUniqueStoredLayer(id: String, in stored: LocalMaskStackSettings) -> LocalMaskLayer? {
        guard !id.isEmpty else { return nil }
        let matches = stored.layers.filter { $0.id == id }
        return matches.count == 1 ? matches[0] : nil
    }

    /// 列出来的组件和调整先按正式格式读，原样送回时数值不变；读不了的再按简写格式读。
    private static func imageMaskLayer(_ dict: [String: Any], index: Int, stored: LocalMaskStackSettings) -> LocalMaskLayer? {
        guard var layer = shorthandLayer(dict, index: index, stored: stored) else { return nil }
        guard !isAbsent(dict["components"]) else {
            return (layer.components.first.map { keepsKind(dict, $0) } ?? true) ? layer : nil
        }
        guard let items = dict["components"] as? [[String: Any]], items.count <= LocalMaskLimits.maxComponentsPerLayer else { return nil }
        layer.components = []
        for item in items {
            guard let component = decodeStrict(LocalMaskComponent.self, from: item) ?? buildComponent(from: item),
                  keepsKind(item, component) else { return nil }
            layer.components.append(component)
        }
        let existing = findUniqueStoredLayer(id: layer.id, in: stored)
        let isFullCanonicalLayer = existing == nil || (dict["enabled"] != nil && dict["inverted"] != nil && dict["amount"] != nil)
        if isFullCanonicalLayer,
           let adjustments = dict["adjustments"],
           let exact = decodeStrict(LocalMaskAdjustments.self, from: adjustments) {
            layer.adjustments = exact
        }
        return layer
    }

    /// 简写格式把认不出的 kind 和读不了的画笔都当成径向渐变，这里不接受。
    private static func keepsKind(_ dict: [String: Any], _ component: LocalMaskComponent) -> Bool {
        guard !isAbsent(dict["kind"]) else { return true }
        let kind = component.kind.rawValue
        return dict["kind"] as? String == kind || (dict["kind"] as? String).map { "\($0)_gradient" == kind } ?? false
    }

    private static func fillRasterData(in layer: inout [String: Any], from stored: LocalMaskStackSettings) throws {
        let layerID = layer["id"] as? String ?? ""
        let rasters: [(id: String, fields: [String: NSObject])] = stored.layers.filter { $0.id == layerID }.flatMap(\.components).compactMap {
            guard case .raster(let raster) = $0.payload else { return nil }
            var fields: [String: NSObject] = [
                "width": raster.width as NSNumber, "height": raster.height as NSNumber,
                "encoding": LocalMaskRaster.encoding as NSString, "data": raster.data as NSString,
            ]
            fields["source"] = raster.source.map { $0 as NSString }
            if raster.feather != 0 { fields["feather"] = raster.feather as NSNumber }
            if raster.rect != .whole { fields["rect"] = raster.rect.edges as NSArray }
            return ($0.id, fields)
        }
        func notFound(_ componentID: String) -> AgentRpcError {
            AgentRpcError(
                code: .invalidParams,
                message: "Image mask not found: layer \"\(layerID)\", component \"\(componentID)\". "
                    + "Send it back as listed, with the same ids, size and source",
                uiMessage: L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。")
            )
        }
        // 空列表表示删掉全部组件；同时写了形状字段时按新形状读，不能把形状丢掉。
        if (layer["components"] as? [Any])?.isEmpty == true, !layerKeys.isSuperset(of: layer.keys) { layer["components"] = nil }
        guard var components = layer["components"] as? [[String: Any]] else {
            // 没有组件列表的图层会被当成一个新形状，不能让它顶替已有的图像蒙版。
            if isRaster(layer) {
                if (layer["raster"] as? [String: Any])?["data"] == nil { throw notFound(layerID) }
            } else if let raster = rasters.first, !namesShape(layer) {
                throw notFound(raster.id)
            }
            return
        }
        for index in components.indices {
            let id = components[index]["id"] as? String ?? ""
            guard isRaster(components[index]) else {
                let isBare = componentKeys.isSuperset(of: components[index].keys)
                if !namesShape(components[index]), isBare || rasters.contains(where: { $0.id == id }) { throw notFound(id) }
                continue
            }
            let raster = components[index]["raster"]
            guard let given = isAbsent(raster) ? [:] : raster as? [String: Any], given["data"] == nil else { continue }
            // 羽化是可以改的参数，不用来认蒙版。
            let matches = rasters.filter { raster in
                raster.id == id && given.allSatisfy { $0.key == "feather" || raster.fields[$0.key] == $0.value as? NSObject }
            }
            guard let match = matches.first, matches.allSatisfy({ $0.fields == match.fields }) else { throw notFound(id) }
            components[index]["kind"] = "raster"
            var fields: [String: Any] = match.fields
            if let feather = given["feather"] { fields["feather"] = feather }
            components[index]["raster"] = fields
        }
        layer["components"] = components
    }

    private static let layerKeys: Set<String> = ["id", "name", "enabled", "inverted", "amount", "components", "adjustments"]
    /// 只有这些字段的组件没说自己是什么形状。
    private static let componentKeys: Set<String> = ["id", "kind", "raster", "op", "enabled", "inverted", "opacity"]

    private static func isRaster(_ dict: [String: Any]) -> Bool {
        dict["kind"] as? String == "raster" || (isAbsent(dict["kind"]) && !isAbsent(dict["raster"]))
    }

    /// 是否明确写了一种参数形状。认不出的 kind 不算，否则会被简写格式当成径向渐变。
    private static func namesShape(_ dict: [String: Any]) -> Bool {
        let shapes = ["linear", "radial", "brush", "luminance_range", "color_range", "low_sat_protect"]
        guard isAbsent(dict["kind"]) else {
            return (dict["kind"] as? String).map { shapes.contains($0) || $0 == "linear_gradient" || $0 == "radial_gradient" } ?? false
        }
        return shapes.contains { !isAbsent(dict[$0]) }
    }

    private static func isAbsent(_ value: Any?) -> Bool { value == nil || value is NSNull }

    private static func decodeStrict<T: Decodable>(_ type: T.Type, from object: Any) -> T? {
        guard JSONSerialization.isValidJSONObject(object),
              let data = try? JSONSerialization.data(withJSONObject: object) else { return nil }
        return try? JSONDecoder().decode(type, from: data)
    }

    public static func decodeFlexibleLocalMaskStack(_ rawVal: Any, stored: LocalMaskStackSettings = .init()) -> LocalMaskStackSettings? {
        let obj: Any = (rawVal as? [Any]).map { ["layers": $0] } ?? rawVal
        guard let dict = obj as? [String: Any], let rawLayers = dict["layers"] as? [[String: Any]] else {
            return nil
        }
        var layers: [LocalMaskLayer] = []
        for (idx, layerDict) in rawLayers.prefix(LocalMaskLimits.maxLayers).enumerated() {
            guard let layer = flexibleLayer(layerDict, index: idx, stored: stored) else { return nil }
            layers.append(layer)
        }
        let stack = LocalMaskStackSettings(layers: layers).canonicalClamped()
        return stack.isValid ? stack : nil
    }

    /// 逐层判断：完整正式层优先严格解码（保留画笔等所有原样组件与数值），局部简写层走合并路径以保留未点名滑块与组件。
    private static func flexibleLayer(_ layerDict: [String: Any], index: Int, stored: LocalMaskStackSettings) -> LocalMaskLayer? {
        let id = layerDict["id"] as? String ?? ""
        let existing = findUniqueStoredLayer(id: id, in: stored)
        let isFullCanonicalCandidate = !isAbsent(layerDict["components"])
            && (existing == nil || (layerDict["enabled"] != nil && layerDict["inverted"] != nil && layerDict["amount"] != nil))
        if isFullCanonicalCandidate, let exact = decodeStrict(LocalMaskLayer.self, from: layerDict) {
            return exact
        }
        return shorthandLayer(layerDict, index: index, stored: stored)
    }

    /// 没写 id 的图层和组件先留空，读完整个列表后由 givingFreeIDs 统一补。
    /// 命中已有唯一图层 id 时，省略的组件、图层元数据和简写 adjustments 未点名的滑块与曲线保持原值。
    private static func shorthandLayer(_ layerDict: [String: Any], index: Int, stored: LocalMaskStackSettings) -> LocalMaskLayer? {
        let id = layerDict["id"] as? String ?? ""
        let existing = findUniqueStoredLayer(id: id, in: stored)
        let name = (layerDict["name"] as? String) ?? existing?.name ?? "Mask \(index + 1)"
        let enabled = (layerDict["enabled"] as? Bool) ?? existing?.enabled ?? true
        let inverted = (layerDict["inverted"] as? Bool) ?? existing?.inverted ?? false
        let amount = clamp(AgentV25ParameterMapper.numericValue(layerDict["amount"] as Any) ?? existing?.amount ?? 100.0, 0, 100)
        // 简写格式补不出蒙版数据。数据缺失或无效时整项不改，免得把已有蒙版换成别的形状。
        guard let components = parseShorthandComponents(layerDict, existing: existing) else { return nil }
        let maskAdj = parseShorthandMaskAdjustments(layerDict["adjustments"] as? [String: Any], base: existing?.adjustments)
        return LocalMaskLayer(id: id, name: name, enabled: enabled, inverted: inverted, amount: amount, components: components, adjustments: maskAdj)
    }

    private static func parseShorthandComponents(_ layerDict: [String: Any], existing: LocalMaskLayer?) -> [LocalMaskComponent]? {
        if isAbsent(layerDict["components"]) {
            if let existing, !namesShape(layerDict) {
                return existing.components
            }
            guard let single = buildComponent(from: layerDict) else { return nil }
            return [single]
        }
        guard let rawComps = layerDict["components"] as? [[String: Any]] else { return nil }
        if rawComps.isEmpty {
            // 空组件列表同时带内联形状字段时按旧简写兼容解析该形状，否则保持空列表。
            if !layerKeys.isSuperset(of: layerDict.keys) {
                guard let single = buildComponent(from: layerDict) else { return nil }
                return [single]
            }
            return []
        }
        var components: [LocalMaskComponent] = []
        for cDict in rawComps.prefix(LocalMaskLimits.maxComponentsPerLayer) {
            guard let component = decodeStrict(LocalMaskComponent.self, from: cDict) ?? buildComponent(from: cDict) else { return nil }
            components.append(component)
        }
        return components
    }

    private static func buildComponent(from dict: [String: Any]) -> LocalMaskComponent? {
        let id = dict["id"] as? String ?? ""
        let op = LocalMaskBooleanOp(rawValue: (dict["op"] as? String) ?? "add") ?? .add
        let enabled = (dict["enabled"] as? Bool) ?? true
        let inverted = (dict["inverted"] as? Bool) ?? false
        let opacity = clamp(AgentV25ParameterMapper.numericValue(dict["opacity"] as Any) ?? 100.0, 0, 100)
        let kind = (dict["kind"] as? String) ?? inferComponentKind(dict)
        let payload: LocalMaskComponentPayload
        switch kind {
        case "linear", "linear_gradient":
            let l = (dict["linear"] as? [String: Any]) ?? dict
            payload = .linear(LocalMaskLinear(
                start: parsePoint(l["start"], fallback: LocalMaskPoint(x: 0.5, y: 0.0)),
                end: parsePoint(l["end"], fallback: LocalMaskPoint(x: 0.5, y: 1.0)),
                feather: clamp(AgentV25ParameterMapper.numericValue(l["feather"] as Any) ?? 100.0, 0, 100)
            ))
        case "luminance_range":
            let lr = (dict["luminance_range"] as? [String: Any]) ?? dict
            let low = clamp(AgentV25ParameterMapper.numericValue(lr["low"] as Any) ?? 0.0, 0, 1)
            let high = clamp(AgentV25ParameterMapper.numericValue(lr["high"] as Any) ?? 1.0, low, 1)
            payload = .luminanceRange(LocalMaskLuminanceRange(
                low: low,
                high: high,
                lowFeather: clamp(AgentV25ParameterMapper.numericValue(lr["low_feather"] as Any) ?? 0.1, 0, 1),
                highFeather: clamp(AgentV25ParameterMapper.numericValue(lr["high_feather"] as Any) ?? 0.1, 0, 1)
            ))
        case "color_range":
            let cr = (dict["color_range"] as? [String: Any]) ?? dict
            let hue = wrapHue(AgentV25ParameterMapper.numericValue(cr["src_hue"] ?? cr["srcHue"] as Any) ?? 0.0)
            payload = .colorRange(LocalMaskColorRange(
                srcHue: hue,
                srcSaturation: clamp(AgentV25ParameterMapper.numericValue(cr["src_saturation"] ?? cr["srcSaturation"] as Any) ?? 0.5, 0, 1),
                srcLuminance: clamp(AgentV25ParameterMapper.numericValue(cr["src_luminance"] ?? cr["srcLuminance"] as Any) ?? 0.5, 0, 1),
                range: clamp(AgentV25ParameterMapper.numericValue(cr["range"] as Any) ?? 50.0, 0, 100),
                hueRange: clamp(AgentV25ParameterMapper.numericValue(cr["hue_range"] ?? cr["hueRange"] as Any) ?? 50.0, 0, 100),
                satRange: clamp(AgentV25ParameterMapper.numericValue(cr["sat_range"] ?? cr["satRange"] as Any) ?? 50.0, 0, 100),
                lumRange: clamp(AgentV25ParameterMapper.numericValue(cr["lum_range"] ?? cr["lumRange"] as Any) ?? 50.0, 0, 100)
            ))
        case "low_sat_protect":
            let ls = (dict["low_sat_protect"] as? [String: Any]) ?? dict
            payload = .lowSatProtect(LocalMaskLowSatProtect(
                threshold: clamp(AgentV25ParameterMapper.numericValue(ls["threshold"] as Any) ?? 0.35, 0, 1),
                feather: clamp(AgentV25ParameterMapper.numericValue(ls["feather"] as Any) ?? 0.25, 0, 1),
                strength: clamp(AgentV25ParameterMapper.numericValue(ls["strength"] as Any) ?? 100.0, 0, 100)
            ))
        case "brush":
            if let rawBrush = dict["brush"], let brush = decodeStrict(LocalMaskBrush.self, from: rawBrush), !brush.strokes.isEmpty {
                payload = .brush(brush)
            } else if let rawBrush = dict["brush"] as? [String: Any],
                      let rawStrokes = rawBrush["strokes"] as? [[String: Any]], !rawStrokes.isEmpty {
                let strokes = rawStrokes.compactMap(parseShorthandBrushStroke)
                if !strokes.isEmpty {
                    payload = .brush(LocalMaskBrush(strokes: strokes))
                } else {
                    payload = .radial(LocalMaskRadial())
                }
            } else {
                payload = .radial(LocalMaskRadial())
            }
        case "raster":
            guard let raw = dict["raster"] as? [String: Any],
                  let data = try? JSONSerialization.data(withJSONObject: raw),
                  let raster = try? JSONDecoder().decode(LocalMaskRaster.self, from: data) else { return nil }
            payload = .raster(raster)
        default:
            let r = (dict["radial"] as? [String: Any]) ?? dict
            payload = .radial(LocalMaskRadial(
                center: parsePoint(r["center"], fallback: LocalMaskPoint(x: 0.5, y: 0.5)),
                radiusX: clamp(AgentV25ParameterMapper.numericValue(r["radius_x"] as Any) ?? 0.25, 0.0001, 4.0),
                radiusY: clamp(AgentV25ParameterMapper.numericValue(r["radius_y"] as Any) ?? 0.25, 0.0001, 4.0),
                rotationDeg: clamp(AgentV25ParameterMapper.numericValue(r["rotation_deg"] as Any) ?? 0.0, -180, 180),
                feather: clamp(AgentV25ParameterMapper.numericValue(r["feather"] as Any) ?? 50.0, 0, 100),
                midpoint: clamp(AgentV25ParameterMapper.numericValue(r["midpoint"] as Any) ?? 50.0, 0, 100)
            ))
        }
        return LocalMaskComponent(id: id, op: op, enabled: enabled, inverted: inverted, opacity: opacity, payload: payload)
    }

    private static func parseShorthandBrushStroke(_ dict: [String: Any]) -> LocalMaskBrushStroke? {
        guard let rawPoints = dict["points"] as? [Any], !rawPoints.isEmpty else { return nil }
        let points = rawPoints.map { parsePoint($0, fallback: LocalMaskPoint(x: 0.5, y: 0.5)) }
        let radius = clamp(AgentV25ParameterMapper.numericValue(dict["radius"] as Any) ?? 0.05, 0.001, 0.5)
        let feather = clamp(AgentV25ParameterMapper.numericValue(dict["feather"] as Any) ?? 50.0, 0, 100)
        let flow = clamp(AgentV25ParameterMapper.numericValue(dict["flow"] as Any) ?? 100.0, 0, 100)
        let density = clamp(AgentV25ParameterMapper.numericValue(dict["density"] as Any) ?? 100.0, 0, 100)
        let autoMask = (dict["auto_mask"] as? Bool) ?? false
        let erase = (dict["erase"] as? Bool) ?? false
        return LocalMaskBrushStroke(radius: radius, feather: feather, flow: flow, density: density, autoMask: autoMask, erase: erase, points: points)
    }

    private static func inferComponentKind(_ dict: [String: Any]) -> String {
        if dict["brush"] != nil { return "brush" }
        if dict["luminance_range"] != nil { return "luminance_range" }
        if dict["color_range"] != nil { return "color_range" }
        if dict["low_sat_protect"] != nil { return "low_sat_protect" }
        if dict["linear"] != nil { return "linear_gradient" }
        if dict["raster"] != nil { return "raster" }
        return "radial_gradient"
    }

    /// 简写 adjustments 只覆盖明确点名的滑块；传入已有图层的 base 时，未点名滑块与色调曲线全部保留。
    private static func parseShorthandMaskAdjustments(_ adjDict: [String: Any]?, base: LocalMaskAdjustments? = nil) -> LocalMaskAdjustments {
        var adj = base ?? LocalMaskAdjustments()
        guard let d = adjDict else { return adj }
        if let v = AgentV25ParameterMapper.numericValue(d["light.exposure"] ?? d["exposure_ev"] ?? d["exposure"] as Any) { adj.exposureEv = clamp(v, -4, 4) }
        if let v = AgentV25ParameterMapper.numericValue(d["light.contrast"] ?? d["contrast"] as Any) { adj.contrast = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["light.highlights"] ?? d["highlights"] as Any) { adj.highlights = clamp(abs(v) > 1 ? -v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["light.shadows"] ?? d["shadows"] as Any) { adj.shadows = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["tone.black_point"] ?? d["black_point"] as Any) { adj.blackPoint = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["tone.white_point"] ?? d["white_point"] as Any) { adj.whitePoint = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["temperature"] as Any) { adj.temperature = clamp(v, -100, 100) }
        if let v = AgentV25ParameterMapper.numericValue(d["tint"] as Any) { adj.tint = clamp(v, -100, 100) }
        if let v = AgentV25ParameterMapper.numericValue(d["color.saturation"] ?? d["saturation"] as Any) { adj.saturation = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["hue_shift"] as Any) { adj.hueShift = clamp(v, -180, 180) }
        if let v = AgentV25ParameterMapper.numericValue(d["effects.texture"] ?? d["texture"] as Any) { adj.texture = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["effects.clarity"] ?? d["clarity"] as Any) { adj.clarity = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["effects.dehaze"] ?? d["dehaze"] as Any) { adj.dehaze = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["detail.sharpening"] ?? d["sharpening"] as Any) { adj.sharpening = clamp(abs(v) > 1 ? v / 100.0 : v, -1, 1) }
        if let v = AgentV25ParameterMapper.numericValue(d["denoise"] as Any) { adj.denoise = clamp(v > 1 ? v / 100.0 : v, 0, 1) }
        if let rawCurve = d["tone_curve"], let curve = decodeStrict(ToneCurveShape.self, from: rawCurve), curve.isValid {
            adj.toneCurve = curve
        }
        return adj
    }
}
