import Foundation

public enum LocalMaskDuplicateFailure: Error, Equatable, Sendable {
    case layerNotFound
    case layerLimitReached
    case stackBudgetExceeded
}

public struct LocalMaskDuplicateResult: Equatable {
    public let stack: LocalMaskStackSettings
    public let layer: LocalMaskLayer
    public let index: Int

    public init(stack: LocalMaskStackSettings, layer: LocalMaskLayer, index: Int) {
        self.stack = stack
        self.layer = layer
        self.index = index
    }
}

public extension LocalMaskLayer {
    /// 清理控制字符与首尾空白，并按 UTF-8 字节上限截断，保证不拆断字符。
    static func clampedName(_ raw: String, maxBytes: Int = LocalMaskLimits.maxNameBytes) -> String {
        let stripped = String(raw.unicodeScalars.filter { $0.value >= 0x20 && $0.value != 0x7F })
            .trimmingCharacters(in: .whitespacesAndNewlines)
        guard stripped.utf8.count > maxBytes else { return stripped }
        var out = ""
        var bytes = 0
        for ch in stripped {
            let len = ch.utf8.count
            if bytes + len > maxBytes { break }
            out.append(ch)
            bytes += len
        }
        return out.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// 生成复制图层名称（例如“主体 副本”、“Subject copy”）。
    /// 超出长度上限时截断原名，尽量保留“副本”后缀。
    static func duplicatedName(
        from baseName: String,
        suffix: String,
        maxBytes: Int = LocalMaskLimits.maxNameBytes
    ) -> String {
        let cleanSuffix = clampedName(suffix, maxBytes: maxBytes)
        let cleanBase = clampedName(baseName, maxBytes: maxBytes)
        guard !cleanSuffix.isEmpty else { return cleanBase }
        guard !cleanBase.isEmpty else { return cleanSuffix }
        let joined = "\(cleanBase) \(cleanSuffix)"
        guard joined.utf8.count > maxBytes else { return joined }
        let tail = " \(cleanSuffix)"
        let maxBaseBytes = maxBytes - tail.utf8.count
        guard maxBaseBytes > 0 else { return cleanSuffix }
        let truncatedBase = clampedName(cleanBase, maxBytes: maxBaseBytes)
        guard !truncatedBase.isEmpty else { return cleanSuffix }
        return truncatedBase + tail
    }
}

public extension LocalMaskStackSettings {
    /// 复制指定图层并紧跟原图层之后插入。
    /// - Parameters:
    ///   - id: 原图层编号。
    ///   - invert: 为 true 时反转状态取反、局部调整清零、数量重置为 100%。
    ///   - copySuffix: 拼在原名后的本地化“副本”后缀。
    ///   - fallbackName: 原图层的 `name` 为空时，按原索引提供默认名。
    ///   - makeID: 为新图层与每个新组件生成新编号。
    func duplicatingLayer(
        id: String,
        invert: Bool,
        copySuffix: String,
        fallbackName: ((Int) -> String)? = nil,
        makeID: () -> String = { UUID().uuidString.lowercased() }
    ) -> Result<LocalMaskDuplicateResult, LocalMaskDuplicateFailure> {
        guard let index = layers.firstIndex(where: { $0.id == id }) else {
            return .failure(.layerNotFound)
        }
        guard layers.count < LocalMaskLimits.maxLayers else {
            return .failure(.layerLimitReached)
        }
        var copy = layers[index]
        copy.id = makeID()
        let baseName = copy.name.isEmpty ? (fallbackName?(index) ?? "") : copy.name
        copy.name = LocalMaskLayer.duplicatedName(from: baseName, suffix: copySuffix)
        for compIdx in copy.components.indices {
            copy.components[compIdx].id = makeID()
        }
        if invert {
            copy.inverted.toggle()
            copy.adjustments = LocalMaskAdjustments()
            copy.amount = 100.0
        }
        var next = self
        let insertIndex = index + 1
        next.layers.insert(copy, at: insertIndex)
        guard next.isValid else {
            return .failure(.stackBudgetExceeded)
        }
        return .success(LocalMaskDuplicateResult(stack: next, layer: copy, index: insertIndex))
    }

    /// 临时“只看这一层”：仅保留该图层并在预览中当作启用；图层不存在时返回 nil。
    func isolatingLayer(id: String) -> LocalMaskStackSettings? {
        guard var layer = layers.first(where: { $0.id == id }) else { return nil }
        layer.enabled = true
        return LocalMaskStackSettings(layers: [layer])
    }
}

public extension Adjustments {
    /// 生成“只看这一层”的临时预览参数；保留全部全局调整，HDR 模式或找不到图层时原样返回。
    func isolatingMaskLayer(id: String) -> Adjustments {
        guard !isHDREditing, let isolated = localMaskSettings.isolatingLayer(id: id) else { return self }
        var copy = self
        copy.localMaskSettings = isolated
        return copy
    }
}
