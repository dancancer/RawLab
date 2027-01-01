import Foundation

/// 实时小图所属面板类型：大师配方与胶片外观共用同一套排队、取消与缓存上限。
public enum LookPreviewDomain: Hashable, Sendable {
    case masterRecipe
    case film
}

/// 统一标识大师配方或胶片外观的单个小图条目。
public struct LookPreviewItemID: Hashable, Sendable {
    public let domain: LookPreviewDomain
    public let itemID: String

    public init(domain: LookPreviewDomain, itemID: String) {
        self.domain = domain
        self.itemID = itemID
    }
}

/// 决定胶片外观实时小图像素的完整基线键：包含当前照片身份、裁切/方向、白平衡、曝光、蒙版、外观强度等全部用户调整，
/// 唯独排除当前选中的胶片项本身，切换胶片时命中缓存无需重算。
public struct FilmLookPreviewKey: Equatable {
    public let sourceID: String
    public let isRaw: Bool
    public let analogAvailable: Bool
    public let normalizedSettings: Adjustments

    public init(
        sourceID: String,
        isRaw: Bool,
        analogAvailable: Bool,
        normalizedSettings: Adjustments
    ) {
        self.sourceID = sourceID
        self.isRaw = isRaw
        self.analogAvailable = analogAvailable
        self.normalizedSettings = normalizedSettings
    }
}

/// 大师配方与胶片外观实时小图的共用策略：尺寸、防抖、可视窗口优先排序与缓存上限。
public enum LookPreviewPlan {
    /// 与大师配方沿用同一缩略图长边与防抖时间。
    public static let thumbnailLongEdge = MasterRecipePreviewPlan.thumbnailLongEdge
    public static let refreshDebounceMilliseconds = MasterRecipePreviewPlan.refreshDebounceMilliseconds
    /// 胶片列表“中性”项的预览标识（与 `selectedFilmID == ""` 对齐）。
    public static let neutralFilmItemID = ""
    /// 胶片列表在可视项前后额外预算的邻近项数量（3 列 × 2 行）。
    public static let defaultFilmNeighborPadding = 6
    /// 大师配方与胶片预览合并后的缓存条目上限，避免外观众多时内存无界增长。
    public static let defaultMaxCachedEntries = 48

    /// 按“点选某胶片后”的规则归一化参数：保留裁切、方向、白平衡、曝光、曲线、色彩、局部蒙版、污点修复与外观强度，
    /// 仅移除当前外观选择与旧大师配方叠加。
    public static func filmPreviewSettings(
        from base: Adjustments,
        isRaw: Bool,
        analogAvailable: Bool = true
    ) -> Adjustments {
        var result = base
        if result.masterRecipeID != nil {
            if !result.clearMasterRecipe(isRaw: isRaw) {
                result.masterRecipeID = nil
                result.masterRecipeSettingsVersion = 3
                result.recipeOverlay = nil
            }
        }
        result.lutID = nil
        result.hdr = nil
        result.hdrCameraAIEnabled = false
        result.proRAWDecodeVersion = nil
        if !analogAvailable {
            result.opticalDiffusion = nil
            result.filmEmulsion = nil
        }
        return result
    }

    public static func makeFilmKey(
        sourceID: String?,
        settings: Adjustments,
        isRaw: Bool,
        analogAvailable: Bool = true
    ) -> FilmLookPreviewKey? {
        guard let sourceID, !sourceID.isEmpty, !settings.isHDREditing else { return nil }
        let normalized = filmPreviewSettings(
            from: settings,
            isRaw: isRaw,
            analogAvailable: analogAvailable
        )
        return FilmLookPreviewKey(
            sourceID: sourceID,
            isRaw: isRaw,
            analogAvailable: analogAvailable,
            normalizedSettings: normalized
        )
    }

    /// 按可视项优先、其次紧邻可视区的少量项排序；窗口之外的项不进入队列。
    public static func prioritizedFilmWindow(
        ordered: [String],
        visible: Set<String>,
        neighborPadding: Int = defaultFilmNeighborPadding
    ) -> (visible: [String], nearby: [String]) {
        guard !ordered.isEmpty, !visible.isEmpty else { return ([], []) }
        var visibleIndices: [Int] = []
        var visibleIDs: [String] = []
        var seen = Set<String>()
        for (index, id) in ordered.enumerated() {
            if visible.contains(id), seen.insert(id).inserted {
                visibleIndices.append(index)
                visibleIDs.append(id)
            }
        }
        guard let firstVisible = visibleIndices.first, let lastVisible = visibleIndices.last else {
            return ([], [])
        }
        let pad = max(0, neighborPadding)
        let lower = max(0, firstVisible - pad)
        let upper = min(ordered.count - 1, lastVisible + pad)
        var candidates: [(distance: Int, afterVisible: Bool, index: Int, id: String)] = []
        for index in lower...upper {
            let id = ordered[index]
            guard !seen.contains(id), seen.insert(id).inserted else { continue }
            var minDistance = Int.max
            var isAfterNearest = true
            for vIdx in visibleIndices {
                let d = abs(index - vIdx)
                if d < minDistance {
                    minDistance = d
                    isAfterNearest = index > vIdx
                }
            }
            candidates.append((minDistance, isAfterNearest, index, id))
        }
        // 距离可视区越近越先算；同距离优先算下方即将滚入的项。
        candidates.sort { lhs, rhs in
            if lhs.distance != rhs.distance { return lhs.distance < rhs.distance }
            if lhs.afterVisible != rhs.afterVisible { return lhs.afterVisible && !rhs.afterVisible }
            return lhs.index < rhs.index
        }
        return (visibleIDs, candidates.map(\.id))
    }

    /// 按当前可见项优先排列大师配方（大师配方在无 Analog 时仍能用其余参数降级渲染，故不过滤条目）。
    public static func prioritizedMasterRecipes(
        recipes: [MasterRecipe] = MasterRecipe.selectableRecipes,
        visible: Set<String> = []
    ) -> (visible: [MasterRecipe], remaining: [MasterRecipe]) {
        guard !visible.isEmpty else { return ([], recipes) }
        var vis: [MasterRecipe] = []
        var rem: [MasterRecipe] = []
        for recipe in recipes {
            if visible.contains(recipe.id) {
                vis.append(recipe)
            } else {
                rem.append(recipe)
            }
        }
        return (vis, rem)
    }
}

/// 大师配方与胶片外观共用的有界 LRU 小图缓存与状态跟踪器。
/// 两个面板同时打开时共享同一份上限，淘汰时优先保留当前可见项，切换照片或内存吃紧时整表清空。
public struct LookPreviewCache<Image> {
    private struct Entry {
        var image: Image
        var lastUsed: UInt64
        var stale: Bool = false
    }

    public let maxEntries: Int
    public private(set) var masterRecipeKey: MasterRecipePreviewKey?
    public private(set) var filmKey: FilmLookPreviewKey?
    public private(set) var masterRecipeGeneration: UInt64 = 0
    public private(set) var filmGeneration: UInt64 = 0

    private var entries: [LookPreviewItemID: Entry] = [:]
    private var failedMasterRecipeIDs: Set<String> = []
    private var failedFilmIDs: Set<String> = []
    private var clock: UInt64 = 0

    public init(maxEntries: Int = LookPreviewPlan.defaultMaxCachedEntries) {
        self.maxEntries = max(1, maxEntries)
    }

    public var totalCount: Int { entries.count }

    public var masterRecipeImages: [String: Image] {
        var out: [String: Image] = [:]
        for (item, entry) in entries where item.domain == .masterRecipe {
            out[item.itemID] = entry.image
        }
        return out
    }

    public var filmImages: [String: Image] {
        var out: [String: Image] = [:]
        for (item, entry) in entries where item.domain == .film {
            out[item.itemID] = entry.image
        }
        return out
    }

    public func image(for item: LookPreviewItemID) -> Image? {
        entries[item]?.image
    }

    public func hasImage(for item: LookPreviewItemID) -> Bool {
        entries[item] != nil
    }

    public func isStale(_ item: LookPreviewItemID) -> Bool {
        entries[item]?.stale == true
    }

    public func hasFailed(_ item: LookPreviewItemID) -> Bool {
        switch item.domain {
        case .masterRecipe: return failedMasterRecipeIDs.contains(item.itemID)
        case .film: return failedFilmIDs.contains(item.itemID)
        }
    }

    public mutating func clear() {
        masterRecipeGeneration &+= 1
        filmGeneration &+= 1
        masterRecipeKey = nil
        filmKey = nil
        entries.removeAll(keepingCapacity: false)
        failedMasterRecipeIDs.removeAll(keepingCapacity: false)
        failedFilmIDs.removeAll(keepingCapacity: false)
    }

    public mutating func clearDomain(_ domain: LookPreviewDomain) {
        switch domain {
        case .masterRecipe:
            masterRecipeGeneration &+= 1
            masterRecipeKey = nil
            failedMasterRecipeIDs.removeAll(keepingCapacity: false)
        case .film:
            filmGeneration &+= 1
            filmKey = nil
            failedFilmIDs.removeAll(keepingCapacity: false)
        }
        entries = entries.filter { $0.key.domain != domain }
    }

    public mutating func cancelInFlight(domain: LookPreviewDomain? = nil) {
        switch domain {
        case .masterRecipe:
            masterRecipeGeneration &+= 1
        case .film:
            filmGeneration &+= 1
        case nil:
            masterRecipeGeneration &+= 1
            filmGeneration &+= 1
        }
    }

    /// 同步大师配方基线键；同一张照片仅改参数时保留旧图并标为待更新，换照片或清空时立即清掉旧图。
    @discardableResult
    public mutating func syncMasterRecipeKey(_ nextKey: MasterRecipePreviewKey?) -> Bool {
        guard let nextKey else {
            let hadState = masterRecipeKey != nil || entries.keys.contains { $0.domain == .masterRecipe }
            clearDomain(.masterRecipe)
            return hadState
        }
        guard masterRecipeKey != nextKey else { return false }
        let sameSource = masterRecipeKey?.sourceID == nextKey.sourceID
        masterRecipeKey = nextKey
        masterRecipeGeneration &+= 1
        failedMasterRecipeIDs.removeAll(keepingCapacity: false)
        if sameSource {
            for key in entries.keys where key.domain == .masterRecipe {
                entries[key]?.stale = true
            }
        } else {
            entries = entries.filter { $0.key.domain != .masterRecipe }
        }
        return true
    }

    /// 同步胶片外观基线键；同一张照片仅改参数时保留旧图并标为待更新，换照片或清空时立即清掉旧图。
    @discardableResult
    public mutating func syncFilmKey(_ nextKey: FilmLookPreviewKey?) -> Bool {
        guard let nextKey else {
            let hadState = filmKey != nil || entries.keys.contains { $0.domain == .film }
            clearDomain(.film)
            return hadState
        }
        guard filmKey != nextKey else { return false }
        let sameSource = filmKey?.sourceID == nextKey.sourceID
        filmKey = nextKey
        filmGeneration &+= 1
        failedFilmIDs.removeAll(keepingCapacity: false)
        if sameSource {
            for key in entries.keys where key.domain == .film {
                entries[key]?.stale = true
            }
        } else {
            entries = entries.filter { $0.key.domain != .film }
        }
        return true
    }

    /// 外观库修改（删除/重命名/替换）时只作废受影响的胶片小图。
    public mutating func invalidateFilmItems(_ ids: Set<String>) {
        guard !ids.isEmpty else { return }
        filmGeneration &+= 1
        for id in ids {
            entries.removeValue(forKey: LookPreviewItemID(domain: .film, itemID: id))
            failedFilmIDs.remove(id)
        }
    }

    /// 标记当前可见项为最近使用，防止滚动或两面板同开时被 LRU 提前淘汰。
    public mutating func touchVisible(_ items: Set<LookPreviewItemID>) {
        for item in items where entries[item] != nil {
            clock &+= 1
            entries[item]?.lastUsed = clock
        }
    }

    /// 接收大师配方小图；过期代号或键不匹配时丢弃，超出上限时按 LRU 淘汰非可见项。
    @discardableResult
    public mutating func acceptMasterRecipe(
        _ image: Image,
        for recipeID: String,
        generation: UInt64,
        key: MasterRecipePreviewKey,
        protectedVisible: Set<LookPreviewItemID> = []
    ) -> Bool {
        guard masterRecipeGeneration == generation, masterRecipeKey == key else { return false }
        let item = LookPreviewItemID(domain: .masterRecipe, itemID: recipeID)
        failedMasterRecipeIDs.remove(recipeID)
        insert(image, for: item, protectedVisible: protectedVisible)
        return true
    }

    /// 接收胶片外观小图；过期代号或键不匹配时丢弃，超出上限时按 LRU 淘汰非可见项。
    @discardableResult
    public mutating func acceptFilm(
        _ image: Image,
        for filmID: String,
        generation: UInt64,
        key: FilmLookPreviewKey,
        protectedVisible: Set<LookPreviewItemID> = []
    ) -> Bool {
        guard filmGeneration == generation, filmKey == key else { return false }
        let item = LookPreviewItemID(domain: .film, itemID: filmID)
        failedFilmIDs.remove(filmID)
        insert(image, for: item, protectedVisible: protectedVisible)
        return true
    }

    public mutating func markMasterRecipeFailed(
        _ recipeID: String,
        generation: UInt64,
        key: MasterRecipePreviewKey
    ) {
        guard masterRecipeGeneration == generation, masterRecipeKey == key else { return }
        failedMasterRecipeIDs.insert(recipeID)
        entries.removeValue(forKey: LookPreviewItemID(domain: .masterRecipe, itemID: recipeID))
    }

    public mutating func markFilmFailed(
        _ filmID: String,
        generation: UInt64,
        key: FilmLookPreviewKey
    ) {
        guard filmGeneration == generation, filmKey == key else { return }
        failedFilmIDs.insert(filmID)
        entries.removeValue(forKey: LookPreviewItemID(domain: .film, itemID: filmID))
    }

    /// 选出下一个最该渲染的小图：始终先算任一可见面板的当前可见项，再算邻近项与其余项。
    public func nextPendingItem(
        masterPanelVisible: Bool,
        masterRecipes: [MasterRecipe] = MasterRecipe.selectableRecipes,
        visibleMasterRecipeIDs: Set<String> = [],
        filmPanelVisible: Bool,
        orderedFilmIDs: [String] = [],
        visibleFilmIDs: Set<String> = [],
        filmNeighborPadding: Int = LookPreviewPlan.defaultFilmNeighborPadding,
        analogAvailable: Bool = true,
        isFilmEligible: (String) -> Bool = { _ in true }
    ) -> LookPreviewItemID? {
        let masterPlan: (visible: [MasterRecipe], remaining: [MasterRecipe]) =
            (masterPanelVisible && masterRecipeKey != nil)
            ? LookPreviewPlan.prioritizedMasterRecipes(
                recipes: masterRecipes,
                visible: visibleMasterRecipeIDs
            )
            : ([], [])
        let filmPlan: (visible: [String], nearby: [String]) =
            (filmPanelVisible && filmKey != nil)
            ? LookPreviewPlan.prioritizedFilmWindow(
                ordered: orderedFilmIDs,
                visible: visibleFilmIDs,
                neighborPadding: filmNeighborPadding
            )
            : ([], [])

        // 第一梯队：当前看得见的项（两面板同开时优先保证屏幕内卡片尽快出图）
        for id in filmPlan.visible where isFilmEligible(id) {
            let item = LookPreviewItemID(domain: .film, itemID: id)
            if needsRender(item) { return item }
        }
        for recipe in masterPlan.visible {
            let item = LookPreviewItemID(domain: .masterRecipe, itemID: recipe.id)
            if needsRender(item) { return item }
        }

        // 第二梯队：胶片可视区附近几项，以及大师配方其余项
        for id in filmPlan.nearby where isFilmEligible(id) {
            let item = LookPreviewItemID(domain: .film, itemID: id)
            if needsRender(item) { return item }
        }
        for recipe in masterPlan.remaining {
            let item = LookPreviewItemID(domain: .masterRecipe, itemID: recipe.id)
            if needsRender(item) { return item }
        }
        return nil
    }

    /// 返回指定域当前排队的待渲染 ID 列表（用于状态观察与测试）。
    public func pendingIDs(
        for domain: LookPreviewDomain,
        masterPanelVisible: Bool,
        masterRecipes: [MasterRecipe] = MasterRecipe.selectableRecipes,
        visibleMasterRecipeIDs: Set<String> = [],
        filmPanelVisible: Bool,
        orderedFilmIDs: [String] = [],
        visibleFilmIDs: Set<String> = [],
        filmNeighborPadding: Int = LookPreviewPlan.defaultFilmNeighborPadding,
        analogAvailable: Bool = true,
        isFilmEligible: (String) -> Bool = { _ in true }
    ) -> [String] {
        switch domain {
        case .masterRecipe:
            guard masterPanelVisible, masterRecipeKey != nil else { return [] }
            let plan = LookPreviewPlan.prioritizedMasterRecipes(
                recipes: masterRecipes,
                visible: visibleMasterRecipeIDs
            )
            return (plan.visible + plan.remaining).map(\.id).filter {
                needsRender(LookPreviewItemID(domain: .masterRecipe, itemID: $0))
            }
        case .film:
            guard filmPanelVisible, filmKey != nil else { return [] }
            let plan = LookPreviewPlan.prioritizedFilmWindow(
                ordered: orderedFilmIDs,
                visible: visibleFilmIDs,
                neighborPadding: filmNeighborPadding
            )
            return (plan.visible + plan.nearby).filter {
                isFilmEligible($0) && needsRender(LookPreviewItemID(domain: .film, itemID: $0))
            }
        }
    }

    private func needsRender(_ item: LookPreviewItemID) -> Bool {
        guard !hasFailed(item) else { return false }
        guard let entry = entries[item] else { return true }
        return entry.stale
    }

    private mutating func insert(
        _ image: Image,
        for item: LookPreviewItemID,
        protectedVisible: Set<LookPreviewItemID>
    ) {
        clock &+= 1
        entries[item] = Entry(image: image, lastUsed: clock, stale: false)
        while entries.count > maxEntries {
            let candidate = entries
                .filter { $0.key != item && !protectedVisible.contains($0.key) }
                .min { $0.value.lastUsed < $1.value.lastUsed }?.key
                ?? entries
                    .filter { $0.key != item }
                    .min { $0.value.lastUsed < $1.value.lastUsed }?.key
            guard let victim = candidate else { break }
            entries.removeValue(forKey: victim)
        }
    }
}
