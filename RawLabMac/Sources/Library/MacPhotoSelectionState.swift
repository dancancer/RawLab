import Foundation

/// 通用的选片网格多选状态（本地文件与松鸦图库共用）：
/// - 单击选中/取消，按住 Shift 选连续区间；
/// - 双击时还原首击造成的选区变化，直接打开照片；
/// - 切换目录/相册/旅行时仅清区间锚点与双击快照，保留跨位置已选照片。
struct MacPhotoSelectionState<ID: Hashable> {
    private struct MouseSnapshot {
        let id: ID
        let selection: [ID]
        let rangeAnchor: ID?
    }

    private(set) var selection: [ID] = []
    private var checked = Set<ID>()
    private var rangeAnchor: ID?
    private var previousMouseSelection: MouseSnapshot?

    var isEmpty: Bool { selection.isEmpty }
    var count: Int { selection.count }

    func includes(_ id: ID) -> Bool {
        checked.contains(id)
    }

    mutating func resetNavigationAnchors() {
        rangeAnchor = nil
        previousMouseSelection = nil
    }

    /// 返回 `true` 表示双击打开，`false` 表示本次点击只更新选择状态。
    mutating func activate(_ id: ID, in ordered: [ID], extending: Bool, mouseClickCount: Int?) -> Bool {
        if let mouseClickCount, mouseClickCount >= 2 {
            if let previousMouseSelection, previousMouseSelection.id == id {
                selection = previousMouseSelection.selection
                checked = Set(selection)
                rangeAnchor = previousMouseSelection.rangeAnchor
            }
            previousMouseSelection = nil
            return true
        }
        let snapshot = mouseClickCount == 1 ? MouseSnapshot(id: id, selection: selection, rangeAnchor: rangeAnchor) : nil
        toggle(id, in: ordered, extending: extending)
        previousMouseSelection = snapshot
        return false
    }

    private mutating func toggle(_ id: ID, in ordered: [ID], extending: Bool) {
        if extending, let rangeAnchor, let first = ordered.firstIndex(of: rangeAnchor), let last = ordered.firstIndex(of: id) {
            let added = ordered[min(first, last)...max(first, last)].filter { checked.insert($0).inserted }
            if !added.isEmpty { selection.append(contentsOf: added) }
        } else if checked.contains(id) {
            remove([id])
        } else {
            checked.insert(id)
            selection.append(id)
        }
        rangeAnchor = id
    }

    mutating func remove(_ ids: [ID]) {
        previousMouseSelection = nil
        let removed = Set(ids)
        checked.subtract(removed)
        selection.removeAll { removed.contains($0) }
        if let rangeAnchor, removed.contains(rangeAnchor) { self.rangeAnchor = nil }
    }

    mutating func clear() {
        checked.removeAll()
        selection.removeAll()
        rangeAnchor = nil
        previousMouseSelection = nil
    }
}
