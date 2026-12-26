import Foundation
@preconcurrency import RawLabKit
import RawLabNative

public struct AgentMaskEditResolution {
    public let changes: [String: Any]
    public let stack: LocalMaskStackSettings?
    public let hadMaskPart: Bool
    public let reason: AgentMaskEditReason
    public let detail: String
    public let added: Int
    public let changed: Int
    public let removed: Int

    public var isRefused: Bool { hadMaskPart && reason != .ok }
    public var hasChanges: Bool { added > 0 || changed > 0 || removed > 0 }

    public var uiRefusal: String? {
        guard isRefused else { return nil }
        return AgentV25AdvancedMapper.localizedRefusal(for: reason)
    }

    public var replyObject: [String: Any]? {
        guard hadMaskPart else { return nil }
        return [
            "status": isRefused ? "refused" : "applied",
            "reason": reason.rawValue,
            "detail": detail,
            "added": added,
            "changed": changed,
            "removed": removed,
        ]
    }
}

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

    /// 旧版本存下的图层和组件可能没有编号。编号由核心按固定规则补，列给代理、合并和比较用的是同一批。
    static func withMaskIDs(_ stack: LocalMaskStackSettings) -> LocalMaskStackSettings {
        guard stack.layers.contains(where: { $0.id.isEmpty || $0.components.contains { $0.id.isEmpty } }) else { return stack }
        return resolveMaskEdit(in: ["local.masks": [Any]()], stored: stack, isHDREditing: false).stack ?? stack
    }

    /// 顶层 mask_stack 并入 changes；若 changes 中已有一份非 null 蒙版列表且本次亦非 null，则保留两份由 resolveMaskEdit 统一拒绝。
    static func addMaskStack(_ list: Any, to changes: inout [String: Any]) {
        let maskKeys = changes.filter { resolveCanonicalFieldID($0.key) == "local.masks" }
        if list is NSNull {
            if maskKeys.isEmpty { changes["local.masks"] = list }
            return
        }
        let hasOtherNonNull = maskKeys.contains { !($0.value is NSNull) }
        if hasOtherNonNull {
            for alias in ["mask_stack", "local.masks", "local_masks", "masks"] {
                if changes[alias] == nil || changes[alias] is NSNull {
                    changes[alias] = list
                    return
                }
            }
            return
        }
        changes["local.masks"] = list
    }

    /// 统一通过 lutools 单源核心按差异合并蒙版；客户端仅用严格 JSONDecoder 读结果并映射 3 条本地化拒绝提示。
    public static func resolveMaskEdit(
        in changes: [String: Any],
        stored: LocalMaskStackSettings,
        isHDREditing: Bool
    ) -> AgentMaskEditResolution {
        let maskEntries = changes.filter { resolveCanonicalFieldID($0.key) == "local.masks" }
        guard !maskEntries.isEmpty else {
            return AgentMaskEditResolution(
                changes: changes, stack: nil, hadMaskPart: false, reason: .ok, detail: "", added: 0, changed: 0, removed: 0
            )
        }
        var resolved = changes.filter { resolveCanonicalFieldID($0.key) != "local.masks" }
        let nonNullEntries = maskEntries.filter { !($0.value is NSNull) }
        if nonNullEntries.count > 1 {
            return AgentMaskEditResolution(
                changes: resolved, stack: nil, hadMaskPart: true, reason: .multipleLists,
                detail: "More than one mask list in one edit", added: 0, changed: 0, removed: 0
            )
        }
        guard let (_, rawValue) = nonNullEntries.first else {
            return AgentMaskEditResolution(
                changes: resolved, stack: stored, hadMaskPart: true, reason: .ok, detail: "", added: 0, changed: 0, removed: 0
            )
        }
        guard let storedData = try? JSONEncoder().encode(stored),
              let storedJSON = String(data: storedData, encoding: .utf8),
              let editJSON = encodeJSONFragment(rawValue) else {
            return AgentMaskEditResolution(
                changes: resolved, stack: nil, hadMaskPart: true, reason: .malformed,
                detail: "Mask edit value is not valid JSON", added: 0, changed: 0, removed: 0
            )
        }

        let core = AgentMaskEditBridge.apply(storedMasksJSON: storedJSON, editJSON: editJSON)
        guard core.isAccepted else {
            return AgentMaskEditResolution(
                changes: resolved, stack: nil, hadMaskPart: true, reason: core.reason,
                detail: core.detail, added: 0, changed: 0, removed: 0
            )
        }
        if isHDREditing {
            if !core.hasChanges {
                return AgentMaskEditResolution(
                    changes: resolved, stack: stored, hadMaskPart: true, reason: .ok,
                    detail: core.detail, added: 0, changed: 0, removed: 0
                )
            }
            return AgentMaskEditResolution(
                changes: resolved, stack: nil, hadMaskPart: true, reason: .hdrUnsupported,
                detail: "Masks cannot be edited in HDR mode", added: 0, changed: 0, removed: 0
            )
        }
        guard let data = core.canonicalMasksJSON.data(using: .utf8),
              let decoded = try? JSONDecoder().decode(LocalMaskStackSettings.self, from: data),
              let obj = try? JSONSerialization.jsonObject(with: data) else {
            return AgentMaskEditResolution(
                changes: resolved, stack: nil, hadMaskPart: true, reason: .malformed,
                detail: "Canonical mask output failed strict decode", added: 0, changed: 0, removed: 0
            )
        }
        if core.hasChanges {
            resolved["local.masks"] = obj
        }
        return AgentMaskEditResolution(
            changes: resolved, stack: decoded, hadMaskPart: true, reason: .ok,
            detail: core.detail, added: core.addedLayers, changed: core.changedLayers, removed: core.removedLayers
        )
    }

    static func localizedRefusal(for reason: AgentMaskEditReason) -> String {
        switch reason {
        case .hdrUnsupported:
            return L10n.text("HDR 模式下无法编辑蒙版，已保留原有蒙版。")
        case .rasterMismatch:
            return L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。")
        default:
            return L10n.text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。")
        }
    }

    /// 提案卡片仅列出 > 0 的新增/修改/删除蒙版计数，按应用当前语言的 6 语单复数格式化。
    public static func summarizeMaskChanges(from base: LocalMaskStackSettings, to target: LocalMaskStackSettings) -> String {
        let base = withMaskIDs(base), target = withMaskIDs(target)
        let baseIDs = Set(base.layers.map(\.id)), targetIDs = Set(target.layers.map(\.id))
        let added = target.layers.filter { !baseIDs.contains($0.id) }.count
        let changed = target.layers.filter { baseIDs.contains($0.id) && !base.layers.contains($0) }.count
        let removed = base.layers.filter { !targetIDs.contains($0.id) }.count
        var parts: [String] = []
        if added > 0 {
            parts.append(added == 1 ? L10n.text("新增 1 个蒙版") : L10n.format("新增 %@ 个蒙版", String(added)))
        }
        if changed > 0 {
            parts.append(changed == 1 ? L10n.text("修改 1 个蒙版") : L10n.format("修改 %@ 个蒙版", String(changed)))
        }
        if removed > 0 {
            parts.append(removed == 1 ? L10n.text("删除 1 个蒙版") : L10n.format("删除 %@ 个蒙版", String(removed)))
        }
        return parts.joined(separator: " · ")
    }

    /// 将 base -> target 的净蒙版变更编码为差分编辑列表（支持新增、修改、重置滑块/曲线及显式 remove），
    /// 供多步暗房助手生成可重放的 netDiff，预览与应用结果严格一致。
    static func diffMaskEditList(from base: LocalMaskStackSettings, to target: LocalMaskStackSettings) -> JSONValue? {
        let base = withMaskIDs(base), target = withMaskIDs(target)
        guard base != target else { return nil }
        let targetIDs = Set(target.layers.map(\.id))
        var entries: [JSONValue] = []
        for old in base.layers where !targetIDs.contains(old.id) {
            entries.append(.object(["id": .string(old.id), "remove": .bool(true)]))
        }
        for layer in target.layers where !base.layers.contains(layer) {
            guard let data = try? JSONEncoder().encode(layer),
                  let raw = try? JSONSerialization.jsonObject(with: data),
                  var dict = JSONValue.from(foundation: raw)?.objectValue else { continue }
            dict["name"] = .string(layer.name)  // 空名字编码时会省略，核心就会保留旧名或另起一个
            if let old = base.layers.first(where: { $0.id == layer.id }) {
                let newCompIDs = Set(layer.components.map(\.id))
                let rawComps: [JSONValue] = dict["components"]?.arrayValue ?? []
                // 没变的组件不写：没点名就原样保留，图像数据也不用再带一遍。
                var comps = zip(layer.components, rawComps).filter { !old.components.contains($0.0) }.map { comp, value in
                    maskComponentEdit(comp, value, replacing: old.components.first { $0.id == comp.id })
                }
                for oldComp in old.components where !newCompIDs.contains(oldComp.id) {
                    comps.append(.object(["id": .string(oldComp.id), "remove": .bool(true)]))
                }
                dict["components"] = .array(comps)
                var adj = dict["adjustments"]?.objectValue ?? [:]
                let resetChecks: [(String, Double, Double)] = [
                    ("exposure_ev", old.adjustments.exposureEv, layer.adjustments.exposureEv),
                    ("contrast", old.adjustments.contrast, layer.adjustments.contrast),
                    ("highlights", old.adjustments.highlights, layer.adjustments.highlights),
                    ("shadows", old.adjustments.shadows, layer.adjustments.shadows),
                    ("black_point", old.adjustments.blackPoint, layer.adjustments.blackPoint),
                    ("white_point", old.adjustments.whitePoint, layer.adjustments.whitePoint),
                    ("temperature", old.adjustments.temperature, layer.adjustments.temperature),
                    ("tint", old.adjustments.tint, layer.adjustments.tint),
                    ("saturation", old.adjustments.saturation, layer.adjustments.saturation),
                    ("hue_shift", old.adjustments.hueShift, layer.adjustments.hueShift),
                    ("texture", old.adjustments.texture, layer.adjustments.texture),
                    ("clarity", old.adjustments.clarity, layer.adjustments.clarity),
                    ("dehaze", old.adjustments.dehaze, layer.adjustments.dehaze),
                    ("sharpening", old.adjustments.sharpening, layer.adjustments.sharpening),
                    ("denoise", old.adjustments.denoise, layer.adjustments.denoise),
                ]
                for (k, before, after) in resetChecks where before != 0 && after == 0 {
                    adj[k] = .number(0)
                }
                if old.adjustments.toneCurve.mode == .custom && layer.adjustments.toneCurve.mode != .custom {
                    adj["tone_curve"] = .object(["mode": .string("legacy")])
                }
                dict["adjustments"] = .object(adj)
            }
            entries.append(.object(dict))
        }
        return entries.isEmpty ? nil : .array(entries)
    }

    /// 图像没变时只写羽化，不带数据；换了图像就写全，编码时省略的默认值会被核心当成沿用旧值。
    private static func maskComponentEdit(
        _ component: LocalMaskComponent, _ encoded: JSONValue, replacing old: LocalMaskComponent?
    ) -> JSONValue {
        guard case .raster(let raster) = component.payload, case .raster(let oldRaster)? = old?.payload,
              var object = encoded.objectValue, var fields = object["raster"]?.objectValue else { return encoded }
        fields["feather"] = .number(raster.feather)
        if oldRaster.feathered(raster.feather) == raster {
            fields["data"] = nil
        } else {
            fields["source"] = .string(raster.source ?? "")
            fields["rect"] = .array(raster.rect.edges.map(JSONValue.number))
        }
        object["raster"] = .object(fields)
        return .object(object)
    }

    static func decodeStrictMaskStack(_ rawVal: Any) -> LocalMaskStackSettings? {
        guard JSONSerialization.isValidJSONObject(rawVal),
              let data = try? JSONSerialization.data(withJSONObject: rawVal) else { return nil }
        return try? JSONDecoder().decode(LocalMaskStackSettings.self, from: data)
    }

    private static func encodeJSONFragment(_ value: Any) -> String? {
        guard JSONSerialization.isValidJSONObject([value]),
              let data = try? JSONSerialization.data(withJSONObject: [value]),
              let wrapped = String(data: data, encoding: .utf8),
              wrapped.count >= 2 else { return nil }
        return String(wrapped.dropFirst().dropLast())
    }
}
