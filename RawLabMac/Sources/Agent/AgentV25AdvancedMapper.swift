import Foundation
import RawLabKit

public enum AgentV25AdvancedMapper {
    private static let fieldAliases: [String: String] = [
        "exposure": "light.exposure",
        "exposure_ev": "light.exposure",
        "contrast": "light.contrast",
        "highlights": "light.highlights",
        "shadows": "light.shadows",
        "s_curve": "light.s_curve",
        "curve": "light.curve",
        "black_point": "tone.black_point",
        "white_point": "tone.white_point",
        "saturation": "color.saturation",
        "vibrance": "color.vibrance",
        "temperature": "color.white_balance.temperature_kelvin",
        "temperature_kelvin": "color.white_balance.temperature_kelvin",
        "tint": "color.white_balance.tint",
        "wb_mode": "color.white_balance.mode",
        "clarity": "effects.clarity",
        "dehaze": "effects.dehaze",
        "texture": "effects.texture",
        "sharpening": "detail.sharpening",
        "calibration": "color.calibration",
        "point_color": "color.point_color",
        "selective_color": "color.selective_color",
        "local_masks": "local.masks",
        "masks": "local.masks",
        "straighten": "geometry.straighten_degrees",
        "crop_x": "geometry.crop.x",
        "crop_y": "geometry.crop.y",
        "crop_width": "geometry.crop.width",
        "crop_height": "geometry.crop.height",
        "perspective_horizontal": "geometry.perspective.horizontal",
        "perspective_vertical": "geometry.perspective.vertical",
    ]

    public static func resolveCanonicalFieldID(_ rawKey: String) -> String {
        fieldAliases[rawKey] ?? rawKey
    }

    private static func wheelJSON(_ wheel: ColorGradingWheel) -> JSONValue {
        .object([
            "hue": .number(wheel.hue),
            "saturation": .number(wheel.saturation),
            "luminance": .number(wheel.luminance),
        ])
    }

    private static func encodeJSONValue<T: Encodable>(_ value: T) -> JSONValue? {
        guard let data = try? JSONEncoder().encode(value),
              let obj = try? JSONSerialization.jsonObject(with: data) else {
            return nil
        }
        return JSONValue.from(foundation: obj)
    }

    public static func mergeAdvancedSnapshot(
        from settings: Adjustments,
        into params: inout [String: JSONValue]
    ) {
        let fx = settings.effectSettings
        params["effects.grain.size"] = .number(fx.grainSize)
        params["effects.grain.roughness"] = .number(fx.grainRoughness)
        params["effects.grain.tone_curve"] = .string(fx.grainToneCurve.rawValue)
        params["effects.grain.format_preset"] = .string(fx.grainFormatPreset.rawValue)

        let optics = settings.filmOpticsSettings
        params["effects.halation.amount"] = .number(optics.halationAmount)
        params["effects.halation.threshold"] = .number(optics.halationThreshold)
        params["effects.halation.radius"] = .number(optics.halationRadius)
        params["effects.halation.hue"] = .number(optics.halationHue)
        params["effects.bloom.amount"] = .number(optics.bloomAmount)
        params["effects.bloom.threshold"] = .number(optics.bloomThreshold)
        params["effects.bloom.radius"] = .number(optics.bloomRadius)

        let grading = settings.gradingSettings
        params["color.grading.shadows"] = wheelJSON(grading.shadows)
        params["color.grading.midtones"] = wheelJSON(grading.midtones)
        params["color.grading.highlights"] = wheelJSON(grading.highlights)
        params["color.grading.global"] = wheelJSON(grading.global)
        params["color.grading.blending"] = .number(grading.blending)
        params["color.grading.balance"] = .number(grading.balance)

        let curve = settings.curveSettings
        if let curveJSON = encodeJSONValue(curve) {
            params["light.curve"] = curveJSON
        }
        params["light.curve.apply_to_luminosity"] = .bool(curve.applyToLuminosity)
        if let paramJSON = encodeJSONValue(curve.parametric) {
            params["light.curve.parametric"] = paramJSON
        }

        if !settings.pointColorSettings.isDefault, let pcJSON = encodeJSONValue(settings.pointColorSettings) {
            params["color.point_color"] = pcJSON
        }
        if !settings.selectiveColorSettings.isDefault, let scJSON = encodeJSONValue(settings.selectiveColorSettings) {
            params["color.selective_color"] = scJSON
        }
        let bwMixer = settings.bwMixerSettings.mixer
        params["color.bw.mixer"] = .object(
            Dictionary(uniqueKeysWithValues: bwMixer.allChannels.map { ($0.0, .number($0.1)) })
        )

        let lens = settings.lensCorrection ?? LensCorrectionSettings()
        params["geometry.lens.defringe_purple_amount"] = .number(lens.defringePurpleAmount)
        params["geometry.lens.defringe_purple_hue"] = .number(lens.defringePurpleHue)
        params["geometry.lens.defringe_green_amount"] = .number(lens.defringeGreenAmount)
        params["geometry.lens.defringe_green_hue"] = .number(lens.defringeGreenHue)

        let geom = settings.geometrySettings
        params["geometry.crop.x"] = .number(geom.cropX * 100.0)
        params["geometry.crop.y"] = .number(geom.cropY * 100.0)
        params["geometry.crop.width"] = .number(geom.cropWidth * 100.0)
        params["geometry.crop.height"] = .number(geom.cropHeight * 100.0)
        params["geometry.quarter_turns"] = .number(Double(geom.quarterTurns))
        params["geometry.flip_horizontal"] = .bool(geom.flipHorizontal)
        params["geometry.flip_vertical"] = .bool(geom.flipVertical)
        params["geometry.straighten_degrees"] = .number(geom.straightenDegrees)
        params["geometry.perspective.horizontal"] = .number(geom.perspectiveHorizontal * 100.0)
        params["geometry.perspective.vertical"] = .number(geom.perspectiveVertical * 100.0)
    }

    public static func sanitizeAdvancedObjectField(
        _ fieldID: String,
        rawVal: Any
    ) -> (value: JSONValue, clamped: Bool)? {
        switch fieldID {
        case "color.grading.shadows", "color.grading.midtones", "color.grading.highlights", "color.grading.global":
            guard let parsed = parseGradingWheel(rawVal) else { return nil }
            return (wheelJSON(parsed.wheel), parsed.clamped)
        case "light.curve":
            guard let parsed = parseToneCurveSettings(rawVal), let json = encodeJSONValue(parsed) else { return nil }
            return (json, false)
        case "light.curve.parametric":
            guard let parsed = parseParametricCurve(rawVal), let json = encodeJSONValue(parsed.parametric) else { return nil }
            return (json, parsed.clamped)
        case "color.point_color":
            guard let parsed = parsePointColorSettings(rawVal), let json = encodeJSONValue(parsed) else { return nil }
            return (json, false)
        case "color.selective_color":
            guard let parsed = parseSelectiveColorSettings(rawVal), let json = encodeJSONValue(parsed) else { return nil }
            return (json, false)
        case "color.bw.mixer":
            guard let parsed = parseBwMixerWeights(rawVal) else { return nil }
            let dict = Dictionary(uniqueKeysWithValues: parsed.weights.allChannels.map { ($0.0, JSONValue.number($0.1)) })
            return (.object(dict), parsed.clamped)
        default:
            return nil
        }
    }

    private static let geometryFieldIDs: Set<String> = [
        "geometry.crop.x", "geometry.crop.y", "geometry.crop.width", "geometry.crop.height",
        "geometry.quarter_turns", "geometry.flip_horizontal", "geometry.flip_vertical",
        "geometry.straighten_degrees", "geometry.perspective.horizontal", "geometry.perspective.vertical",
    ]

    public static func applyAdvancedField(_ fieldID: String, value: Any, to settings: inout Adjustments) -> Bool {
        if geometryFieldIDs.contains(fieldID) { return true }
        if applyGradingOrCurveField(fieldID, value: value, to: &settings) { return true }
        if applyColorOrMixerField(fieldID, value: value, to: &settings) { return true }
        return applyOpticsGrainOrDefringeField(fieldID, value: value, to: &settings)
    }

    public static func applyGeometryBatch(from normalizedChanges: [String: Any], to settings: inout Adjustments) {
        guard normalizedChanges.keys.contains(where: { geometryFieldIDs.contains($0) }) else { return }
        var g = settings.geometrySettings
        if let raw = normalizedChanges["geometry.straighten_degrees"], let v = AgentV25ParameterMapper.numericValue(raw) {
            g.straightenDegrees = clamp(v, -45.0, 45.0)
        }
        if let raw = normalizedChanges["geometry.perspective.horizontal"], let v = AgentV25ParameterMapper.numericValue(raw) {
            g.perspectiveHorizontal = clamp(v / 100.0, -1.0, 1.0)
        }
        if let raw = normalizedChanges["geometry.perspective.vertical"], let v = AgentV25ParameterMapper.numericValue(raw) {
            g.perspectiveVertical = clamp(v / 100.0, -1.0, 1.0)
        }
        if let raw = normalizedChanges["geometry.quarter_turns"], let v = AgentV25ParameterMapper.numericValue(raw) {
            g.quarterTurns = ((Int(v.rounded()) % 4) + 4) % 4
        }
        if let raw = normalizedChanges["geometry.flip_horizontal"], let b = AgentV25ParameterMapper.boolValue(raw) {
            g.flipHorizontal = b
        }
        if let raw = normalizedChanges["geometry.flip_vertical"], let b = AgentV25ParameterMapper.boolValue(raw) {
            g.flipVertical = b
        }
        var cx = g.cropX
        var cy = g.cropY
        var cw = g.cropWidth
        var ch = g.cropHeight
        if let raw = normalizedChanges["geometry.crop.x"], let v = AgentV25ParameterMapper.numericValue(raw) {
            cx = clamp(v / 100.0, 0.0, 0.999)
        }
        if let raw = normalizedChanges["geometry.crop.y"], let v = AgentV25ParameterMapper.numericValue(raw) {
            cy = clamp(v / 100.0, 0.0, 0.999)
        }
        if let raw = normalizedChanges["geometry.crop.width"], let v = AgentV25ParameterMapper.numericValue(raw) {
            cw = clamp(v / 100.0, 0.001, 1.0)
        }
        if let raw = normalizedChanges["geometry.crop.height"], let v = AgentV25ParameterMapper.numericValue(raw) {
            ch = clamp(v / 100.0, 0.001, 1.0)
        }
        cw = min(cw, max(0.001, 1.0 - cx))
        ch = min(ch, max(0.001, 1.0 - cy))
        if cx + cw > 1.0 { cx = max(0.0, 1.0 - cw) }
        if cy + ch > 1.0 { cy = max(0.0, 1.0 - ch) }
        g.cropX = cx
        g.cropY = cy
        g.cropWidth = cw
        g.cropHeight = ch
        settings.setGeometrySettings(g)
    }

    private static func applyGradingOrCurveField(_ fieldID: String, value: Any, to settings: inout Adjustments) -> Bool {
        switch fieldID {
        case "color.grading.shadows":
            guard let p = parseGradingWheel(value) else { return true }
            var g = settings.gradingSettings; g.shadows = p.wheel; settings.gradingSettings = g; return true
        case "color.grading.midtones":
            guard let p = parseGradingWheel(value) else { return true }
            var g = settings.gradingSettings; g.midtones = p.wheel; settings.gradingSettings = g; return true
        case "color.grading.highlights":
            guard let p = parseGradingWheel(value) else { return true }
            var g = settings.gradingSettings; g.highlights = p.wheel; settings.gradingSettings = g; return true
        case "color.grading.global":
            guard let p = parseGradingWheel(value) else { return true }
            var g = settings.gradingSettings; g.global = p.wheel; settings.gradingSettings = g; return true
        case "color.grading.blending":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var g = settings.gradingSettings; g.blending = clamp(v, 0, 100); settings.gradingSettings = g
            }
            return true
        case "color.grading.balance":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var g = settings.gradingSettings; g.balance = clamp(v, -100, 100); settings.gradingSettings = g
            }
            return true
        case "light.curve":
            if let c = parseToneCurveSettings(value) {
                settings.curveSettings = c
                if c.mode == .custom { settings.toneCurve = 0 }
            }
            return true
        case "light.curve.apply_to_luminosity":
            if let b = AgentV25ParameterMapper.boolValue(value) {
                var c = settings.curveSettings; c.applyToLuminosity = b; settings.curveSettings = c
            }
            return true
        case "light.curve.parametric":
            if let p = parseParametricCurve(value) {
                var c = settings.curveSettings; c.parametric = p.parametric; settings.curveSettings = c
            }
            return true
        default:
            return false
        }
    }

    private static func applyColorOrMixerField(_ fieldID: String, value: Any, to settings: inout Adjustments) -> Bool {
        switch fieldID {
        case "color.point_color":
            if let pc = parsePointColorSettings(value) { settings.pointColorSettings = pc }
            return true
        case "color.selective_color":
            if let sc = parseSelectiveColorSettings(value) { settings.selectiveColorSettings = sc }
            return true
        case "color.bw.mixer":
            if let mx = parseBwMixerWeights(value) {
                var bw = settings.bwMixerSettings; bw.mixer = mx.weights; settings.bwMixerSettings = bw
            }
            return true
        default:
            return false
        }
    }

    private static func applyOpticsGrainOrDefringeField(_ fieldID: String, value: Any, to settings: inout Adjustments) -> Bool {
        switch fieldID {
        case "effects.grain.tone_curve":
            if let s = value as? String, let tc = GrainToneCurve(rawValue: s) {
                var e = settings.effectSettings; e.grainToneCurve = tc; settings.effectSettings = e
            }
            return true
        case "effects.grain.format_preset":
            if let s = value as? String, let fp = GrainFormatPreset(rawValue: s) {
                var e = settings.effectSettings; e.grainFormatPreset = fp; settings.effectSettings = e
            }
            return true
        case "effects.halation.amount":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.halationAmount = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.halation.threshold":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.halationThreshold = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.halation.radius":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.halationRadius = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.halation.hue":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.halationHue = clamp(v, -100, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.bloom.amount":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.bloomAmount = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.bloom.threshold":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.bloomThreshold = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.bloom.radius":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.bloomRadius = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "geometry.lens.defringe_purple_amount", "geometry.lens.defringe_purple_hue",
             "geometry.lens.defringe_green_amount", "geometry.lens.defringe_green_hue":
            guard let v = AgentV25ParameterMapper.numericValue(value) else { return true }
            var lc = settings.lensCorrection ?? LensCorrectionSettings()
            switch fieldID {
            case "geometry.lens.defringe_purple_amount": lc.defringePurpleAmount = clamp(v, 0, 20)
            case "geometry.lens.defringe_purple_hue": lc.defringePurpleHue = clamp(v, 0, 100)
            case "geometry.lens.defringe_green_amount": lc.defringeGreenAmount = clamp(v, 0, 20)
            default: lc.defringeGreenHue = clamp(v, 0, 100)
            }
            settings.lensCorrection = (lc.isEnabled || lc.hasDefringeSettings || lc.profileID != nil || !lc.autoCrop) ? lc : nil
            return true
        default:
            return false
        }
    }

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
    /// 其他接受不了的情况去掉蒙版这一项，refusal 是原因。
    static func resolvingImageMasks(
        in changes: [String: Any], from stored: LocalMaskStackSettings, isHDREditing: Bool
    ) throws -> (changes: [String: Any], refusal: String?) {
        let masks = changes.filter { resolveCanonicalFieldID($0.key) == "local.masks" }
        guard let (key, value) = masks.first, stored.containsRaster || masks.values.contains(where: mentionsRaster) else { return (changes, nil) }
        var resolved = changes.filter { masks[$0.key] == nil }
        guard !isHDREditing else { return (resolved, "Image masks cannot be edited in HDR mode") }
        // 一次修改用两个字段名各给一份列表时，后应用的一份会顶替图像蒙版，所以两份都不接受。
        guard masks.count == 1 else { return (resolved, "Image masks were left unchanged: the edit has more than one mask list") }
        guard let stack = try decodeImageMaskStack(value, from: stored).flatMap(AgentV25ParameterMapper.localMasksJSON),
              let list = AgentV25ParameterMapper.sanitizeLocalMasksJSON(stack.foundationObject) else {
            return (resolved, "Image masks were left unchanged: the mask list is invalid or over the limit")
        }
        resolved[key] = list.foundationObject
        return (resolved, nil)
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
            guard var layer = imageMaskLayer(item, index: index) else { return nil }
            if item["name"] == nil, stored.layers.contains(where: { $0.id == layer.id && $0.name.isEmpty }) { layer.name = "" }
            stack.layers.append(layer)
        }
        guard stack.isValid else { return nil }
        // 两项同 id 时分不清代理指的是哪一个，按 id 删除还会一起删掉，所以整次拒绝。
        for ids in [stack.layers.map(\.id)] + stack.layers.map({ $0.components.map(\.id) }) {
            var seen = Set<String>()
            for id in ids where !id.isEmpty && !seen.insert(id).inserted {
                throw AgentRpcError(code: .invalidParams, message: "Two mask layers or components have the id \"\(id)\". Give each one its own id")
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

    /// 列出来的组件和调整先按正式格式读，原样送回时数值不变；读不了的再按简写格式读。
    private static func imageMaskLayer(_ dict: [String: Any], index: Int) -> LocalMaskLayer? {
        guard var layer = shorthandLayer(dict, index: index) else { return nil }
        guard !isAbsent(dict["components"]) else { return keepsKind(dict, layer.components[0]) ? layer : nil }
        guard let items = dict["components"] as? [[String: Any]], items.count <= LocalMaskLimits.maxComponentsPerLayer else { return nil }
        layer.components = []
        for item in items {
            guard let component = decodeStrict(LocalMaskComponent.self, from: item) ?? buildComponent(from: item),
                  keepsKind(item, component) else { return nil }
            layer.components.append(component)
        }
        if let adjustments = dict["adjustments"], let exact = decodeStrict(LocalMaskAdjustments.self, from: adjustments) { layer.adjustments = exact }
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
            AgentRpcError(code: .invalidParams, message: "Image mask not found: layer \"\(layerID)\", component \"\(componentID)\". "
                + "Send it back as listed, with the same ids, size and source")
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

    public static func decodeFlexibleLocalMaskStack(_ rawVal: Any) -> LocalMaskStackSettings? {
        let obj: Any = (rawVal as? [Any]).map { ["layers": $0] } ?? rawVal
        if JSONSerialization.isValidJSONObject(obj),
           let data = try? JSONSerialization.data(withJSONObject: obj),
           let decoded = try? JSONDecoder().decode(LocalMaskStackSettings.self, from: data) {
            let clamped = decoded.canonicalClamped()
            return clamped.isValid ? clamped : nil
        }
        guard let dict = obj as? [String: Any], let rawLayers = dict["layers"] as? [[String: Any]] else {
            return nil
        }
        var layers: [LocalMaskLayer] = []
        for (idx, layerDict) in rawLayers.prefix(LocalMaskLimits.maxLayers).enumerated() {
            guard let layer = shorthandLayer(layerDict, index: idx) else { return nil }
            layers.append(layer)
        }
        let stack = LocalMaskStackSettings(layers: layers).canonicalClamped()
        return stack.isValid ? stack : nil
    }

    /// 没写 id 的图层和组件先留空，读完整个列表后由 givingFreeIDs 统一补。
    private static func shorthandLayer(_ layerDict: [String: Any], index: Int) -> LocalMaskLayer? {
        let id = layerDict["id"] as? String ?? ""
        let name = (layerDict["name"] as? String) ?? "Mask \(index + 1)"
        let enabled = (layerDict["enabled"] as? Bool) ?? true
        let inverted = (layerDict["inverted"] as? Bool) ?? false
        let amount = clamp(AgentV25ParameterMapper.numericValue(layerDict["amount"] as Any) ?? 100.0, 0, 100)
        // 简写格式补不出蒙版数据。数据缺失或无效时整项不改，免得把已有蒙版换成别的形状。
        guard let components = parseShorthandComponents(layerDict) else { return nil }
        let maskAdj = parseShorthandMaskAdjustments(layerDict["adjustments"] as? [String: Any])
        return LocalMaskLayer(id: id, name: name, enabled: enabled, inverted: inverted, amount: amount, components: components, adjustments: maskAdj)
    }

    private static func parseShorthandComponents(_ layerDict: [String: Any]) -> [LocalMaskComponent]? {
        var rawComps = layerDict["components"] as? [[String: Any]] ?? []
        if rawComps.isEmpty { rawComps = [layerDict] }
        var components: [LocalMaskComponent] = []
        for cDict in rawComps.prefix(LocalMaskLimits.maxComponentsPerLayer) {
            guard let component = buildComponent(from: cDict) else { return nil }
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

    private static func inferComponentKind(_ dict: [String: Any]) -> String {
        if dict["luminance_range"] != nil { return "luminance_range" }
        if dict["color_range"] != nil { return "color_range" }
        if dict["low_sat_protect"] != nil { return "low_sat_protect" }
        if dict["linear"] != nil { return "linear_gradient" }
        if dict["raster"] != nil { return "raster" }
        return "radial_gradient"
    }

    private static func parseShorthandMaskAdjustments(_ adjDict: [String: Any]?) -> LocalMaskAdjustments {
        var adj = LocalMaskAdjustments()
        guard let d = adjDict else { return adj }
        if let v = AgentV25ParameterMapper.numericValue(d["light.exposure"] ?? d["exposure_ev"] as Any) { adj.exposureEv = clamp(v, -4, 4) }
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
        return adj
    }

    private static func parsePoint(_ raw: Any?, fallback: LocalMaskPoint) -> LocalMaskPoint {
        guard let d = raw as? [String: Any],
              let x = AgentV25ParameterMapper.numericValue(d["x"] as Any),
              let y = AgentV25ParameterMapper.numericValue(d["y"] as Any) else {
            return fallback
        }
        return LocalMaskPoint(x: clamp(x, -2, 3), y: clamp(y, -2, 3))
    }

    private static func parseGradingWheel(_ raw: Any) -> (wheel: ColorGradingWheel, clamped: Bool)? {
        guard let d = raw as? [String: Any] else { return nil }
        let rawH = AgentV25ParameterMapper.numericValue(d["hue"] as Any) ?? 0.0
        let rawS = AgentV25ParameterMapper.numericValue(d["saturation"] as Any) ?? 0.0
        let rawL = AgentV25ParameterMapper.numericValue(d["luminance"] as Any) ?? 0.0
        let h = wrapHue(rawH)
        let s = clamp(rawS, 0, 100)
        let l = clamp(rawL, -100, 100)
        let clamped = (h != rawH && rawH != 360) || s != rawS || l != rawL
        return (ColorGradingWheel(hue: h, saturation: s, luminance: l), clamped)
    }

    private static func parseToneCurveSettings(_ raw: Any) -> ToneCurveSettings? {
        guard JSONSerialization.isValidJSONObject(raw),
              let data = try? JSONSerialization.data(withJSONObject: raw),
              let decoded = try? JSONDecoder().decode(ToneCurveSettings.self, from: data) else {
            return nil
        }
        return decoded.isValid ? decoded : nil
    }

    private static func parseParametricCurve(_ raw: Any) -> (parametric: ToneCurveParametric, clamped: Bool)? {
        guard let d = raw as? [String: Any] else { return nil }
        let hi = clamp(AgentV25ParameterMapper.numericValue(d["highlights"] as Any) ?? 0, -100, 100)
        let li = clamp(AgentV25ParameterMapper.numericValue(d["lights"] as Any) ?? 0, -100, 100)
        let dk = clamp(AgentV25ParameterMapper.numericValue(d["darks"] as Any) ?? 0, -100, 100)
        let sh = clamp(AgentV25ParameterMapper.numericValue(d["shadows"] as Any) ?? 0, -100, 100)
        let sSh = clamp(AgentV25ParameterMapper.numericValue(d["split_shadow"] as Any) ?? 0.25, 0.05, 0.45)
        let sMid = max(sSh + 0.02, clamp(AgentV25ParameterMapper.numericValue(d["split_midtone"] as Any) ?? 0.50, 0.25, 0.75))
        let sHi = max(sMid + 0.02, clamp(AgentV25ParameterMapper.numericValue(d["split_highlight"] as Any) ?? 0.75, 0.55, 0.95))
        let p = ToneCurveParametric(highlights: hi, lights: li, darks: dk, shadows: sh, splitShadow: sSh, splitMidtone: min(0.75, sMid), splitHighlight: min(0.95, sHi))
        return p.isValid ? (p, false) : nil
    }

    private static func parsePointColorSettings(_ raw: Any) -> PointColorSettings? {
        guard let d = raw as? [String: Any], let arr = d["swatches"] as? [[String: Any]] else { return nil }
        let swatches: [PointColorSwatch] = arr.prefix(8).compactMap { sw in
            guard let sh = AgentV25ParameterMapper.numericValue(sw["src_hue"] ?? sw["srcHue"] as Any),
                  let ss = AgentV25ParameterMapper.numericValue(sw["src_saturation"] ?? sw["srcSaturation"] as Any),
                  let sl = AgentV25ParameterMapper.numericValue(sw["src_luminance"] ?? sw["srcLuminance"] as Any) else {
                return nil
            }
            return PointColorSwatch(
                srcHue: wrapHue(sh),
                srcSaturation: clamp(ss, 0, 1),
                srcLuminance: clamp(sl, 0, 1),
                hueShift: clamp(AgentV25ParameterMapper.numericValue(sw["hue_shift"] ?? sw["hueShift"] as Any) ?? 0, -100, 100),
                saturationShift: clamp(AgentV25ParameterMapper.numericValue(sw["saturation_shift"] ?? sw["saturationShift"] as Any) ?? 0, -100, 100),
                luminanceShift: clamp(AgentV25ParameterMapper.numericValue(sw["luminance_shift"] ?? sw["luminanceShift"] as Any) ?? 0, -100, 100),
                range: clamp(AgentV25ParameterMapper.numericValue(sw["range"] as Any) ?? 50, 0, 100),
                hueRange: clamp(AgentV25ParameterMapper.numericValue(sw["hue_range"] ?? sw["hueRange"] as Any) ?? 50, 0, 100),
                satRange: clamp(AgentV25ParameterMapper.numericValue(sw["sat_range"] ?? sw["satRange"] as Any) ?? 50, 0, 100),
                lumRange: clamp(AgentV25ParameterMapper.numericValue(sw["lum_range"] ?? sw["lumRange"] as Any) ?? 50, 0, 100),
                variance: clamp(AgentV25ParameterMapper.numericValue(sw["variance"] as Any) ?? 0, -100, 100),
                enabled: AgentV25ParameterMapper.boolValue(sw["enabled"] as Any) ?? true
            )
        }
        let pc = PointColorSettings(swatches: swatches)
        return pc.isValid ? pc : nil
    }

    private static func parseSelectiveColorSettings(_ raw: Any) -> SelectiveColorSettings? {
        guard let d = raw as? [String: Any] else { return nil }
        let method = SelectiveColorMethod(rawValue: (d["method"] as? String) ?? "relative") ?? .relative
        let bDict = (d["bands"] as? [String: Any]) ?? d
        func band(_ key: String) -> SelectiveColorBand {
            guard let b = bDict[key] as? [String: Any] else { return .init() }
            return SelectiveColorBand(
                cyan: clamp(AgentV25ParameterMapper.numericValue(b["cyan"] as Any) ?? 0, -100, 100),
                magenta: clamp(AgentV25ParameterMapper.numericValue(b["magenta"] as Any) ?? 0, -100, 100),
                yellow: clamp(AgentV25ParameterMapper.numericValue(b["yellow"] as Any) ?? 0, -100, 100),
                black: clamp(AgentV25ParameterMapper.numericValue(b["black"] as Any) ?? 0, -100, 100)
            )
        }
        return SelectiveColorSettings(
            method: method,
            bands: SelectiveColorBands(
                reds: band("reds"), yellows: band("yellows"), greens: band("greens"),
                cyans: band("cyans"), blues: band("blues"), magentas: band("magentas"),
                whites: band("whites"), neutrals: band("neutrals"), blacks: band("blacks")
            )
        )
    }

    private static func parseBwMixerWeights(_ raw: Any) -> (weights: BwMixerChannelWeights, clamped: Bool)? {
        guard let d = raw as? [String: Any] else { return nil }
        var clamped = false
        func ch(_ k: String) -> Double {
            guard let v = AgentV25ParameterMapper.numericValue(d[k] as Any) else { return 0 }
            let c = clamp(v, -100, 100)
            if c != v { clamped = true }
            return c
        }
        return (BwMixerChannelWeights(
            red: ch("red"), orange: ch("orange"), yellow: ch("yellow"), green: ch("green"),
            aqua: ch("aqua"), blue: ch("blue"), purple: ch("purple"), magenta: ch("magenta")
        ), clamped)
    }

    private static func clamp(_ v: Double, _ lo: Double, _ hi: Double) -> Double {
        guard v.isFinite else { return lo }
        return min(hi, max(lo, v))
    }

    private static func wrapHue(_ raw: Double) -> Double {
        guard raw.isFinite else { return 0 }
        let mod = raw.truncatingRemainder(dividingBy: 360.0)
        let norm = mod < 0 ? mod + 360.0 : mod
        return norm >= 360.0 ? 0.0 : norm
    }
}
