import AppKit
import Foundation
import ImageIO
import Observation
import RawLabKit
import SwiftUI

/// 照片画幅方向：横竖变化时退出连拍锁定放大并回到适合窗口。
enum PinejayPhotoOrientation: Equatable, Sendable {
    case landscape
    case portrait
    case square

    static func from(width: CGFloat, height: CGFloat) -> Self? {
        guard width.isFinite, height.isFinite, width > 0, height > 0 else { return nil }
        if abs(width - height) <= 1 { return .square }
        return width > height ? .landscape : .portrait
    }

    static func from(result: RenderedImage?) -> Self? {
        guard let result else { return nil }
        return from(
            width: CGFloat(result.nativeWidth ?? result.pixelWidth),
            height: CGFloat(result.nativeHeight ?? result.pixelHeight)
        )
    }

    /// 打开新图前基于已缓存原图尺寸与即将应用的几何设置预判输出方向（新图首帧渲染后会再次校验）。
    static func predicted(fileURL: URL, item: PinejayPhotoItem, geometry: GeometrySettings?) -> Self? {
        var size = imagePixelSize(at: fileURL)
        if size == nil, let w = item.width, let h = item.height, w > 0, h > 0 {
            size = CGSize(width: CGFloat(w), height: CGFloat(h))
        }
        guard var resolved = size else { return nil }
        if let geometry {
            if abs(geometry.quarterTurns) % 2 == 1 {
                resolved = CGSize(width: resolved.height, height: resolved.width)
            }
            if geometry.cropWidth > 0.001, geometry.cropHeight > 0.001 {
                resolved = CGSize(
                    width: resolved.width * CGFloat(geometry.cropWidth),
                    height: resolved.height * CGFloat(geometry.cropHeight)
                )
            }
        }
        return from(width: resolved.width, height: resolved.height)
    }

    private static func imagePixelSize(at url: URL) -> CGSize? {
        let options: [CFString: Any] = [kCGImageSourceShouldCache: false]
        guard let source = CGImageSourceCreateWithURL(url as CFURL, options as CFDictionary),
              let props = CGImageSourceCopyPropertiesAtIndex(source, 0, options as CFDictionary) as? [CFString: Any],
              let w = props[kCGImagePropertyPixelWidth] as? CGFloat,
              let h = props[kCGImagePropertyPixelHeight] as? CGFloat,
              w > 0, h > 0 else {
            return nil
        }
        let orientation = (props[kCGImagePropertyOrientation] as? UInt32) ?? 1
        if (5...8).contains(orientation) {
            return CGSize(width: h, height: w)
        }
        return CGSize(width: w, height: h)
    }
}

/// 一叠连拍的已加载窗口（支持合并多次长叠续窗结果）。
struct PinejayBurstStack: Equatable, Sendable {
    let libraryID: String
    var coverPhotoID: Int?
    var total: Int
    var itemsByPosition: [Int: PinejayPhotoItem] = [:]
    var positionByPhotoID: [Int: Int] = [:]

    init?(libraryID: String, detail: PinejayPhotoDetail) {
        guard !libraryID.isEmpty,
              let similar = detail.similar,
              similar.burstTotal >= 2,
              !similar.burst.isEmpty else {
            return nil
        }
        self.libraryID = libraryID
        self.coverPhotoID = similar.burstCover
        self.total = similar.burstTotal
        merge(similar: similar)
        guard positionByPhotoID[detail.id] != nil else { return nil }
    }

    mutating func merge(similar: PinejayPhotoSimilar) {
        guard similar.burstTotal >= 2, !similar.burst.isEmpty else { return }
        total = max(total, similar.burstTotal)
        if let cover = similar.burstCover {
            coverPhotoID = cover
        }
        for (offset, item) in similar.burst.enumerated() {
            let pos = similar.burstStart + offset
            guard pos >= 0 else { continue }
            itemsByPosition[pos] = item
            positionByPhotoID[item.id] = pos
        }
    }

    func position(of photoID: Int) -> Int? {
        positionByPhotoID[photoID]
    }

    func item(at position: Int) -> PinejayPhotoItem? {
        itemsByPosition[position]
    }

    func contains(photoID: Int) -> Bool {
        positionByPhotoID[photoID] != nil
    }

    /// 长叠翻到已加载窗口外时，找离目标最近的已加载边缘项，向松鸦请求下一段窗口。
    func nearestLoadedEdge(toward targetPosition: Int, from currentPosition: Int) -> PinejayPhotoItem? {
        if targetPosition > currentPosition {
            guard let maxPos = itemsByPosition.keys.max() else { return nil }
            return itemsByPosition[maxPos]
        } else {
            guard let minPos = itemsByPosition.keys.min() else { return nil }
            return itemsByPosition[minPos]
        }
    }

    /// 距已加载边缘过近时返回需要续窗的边缘照片 ID。
    func edgePhotoIDNeedingExtension(around position: Int, margin: Int = 20) -> Int? {
        guard let minPos = itemsByPosition.keys.min(),
              let maxPos = itemsByPosition.keys.max() else {
            return nil
        }
        if maxPos < total - 1, maxPos - position <= margin {
            return itemsByPosition[maxPos]?.id
        }
        if minPos > 0, position - minPos <= margin {
            return itemsByPosition[minPos]?.id
        }
        return nil
    }

    /// 连拍锁定时的预取列表：当前照片前后各 `radius`（默认 2）张，按最近翻页方向优先。
    func neighborItems(around position: Int, direction: Int, radius: Int = 2) -> [PinejayPhotoItem] {
        guard radius > 0 else { return [] }
        let forward = direction >= 0 ? 1 : -1
        var offsets: [Int] = []
        for step in 1...radius { offsets.append(forward * step) }
        for step in 1...radius { offsets.append(-forward * step) }
        var seen: Set<Int> = []
        var result: [PinejayPhotoItem] = []
        for offset in offsets {
            let pos = position + offset
            guard pos >= 0, pos < total, let item = itemsByPosition[pos], item.available, seen.insert(item.id).inserted else {
                continue
            }
            result.append(item)
        }
        return result
    }
}

/// 锁定放大位置时画布上显示的连拍标记模型。
struct PinejayBurstLockBadge: Equatable, Sendable {
    let position: Int
    let total: Int

    var text: String {
        L10n.format("连拍 %@ / %@", String(position), String(total))
    }
}

/// 绑定单次翻页目标的“保持放大位置”一次性令牌。
struct PinejayBurstViewportPreservation: Equatable {
    let openToken: UUID
    let libraryID: String
    let photoID: Int
    let cacheURL: URL?
    let viewport: PhotoViewport
    let fullResolution: Bool
    let previousOrientation: PinejayPhotoOrientation?
}

/// 新图首帧尚未就绪时的上一张过渡画面快照，避免连拍翻页闪白或先退回适合窗口再跳回。
struct PinejayBurstTransitionSnapshot {
    let openToken: UUID
    let libraryID: String
    let targetPhotoID: Int
    let targetCacheURL: URL
    let frame: RenderedImage
    let detailTiles: [PhotoDetailOverlay]
    let sourceWidth: Int
    let sourceHeight: Int
    let viewport: PhotoViewport
}

/// 连拍放大锁定的全部运行期状态（从 `PinejayLibraryController` 拆出，保持主控制器体积精简）。
@MainActor
@Observable
final class PinejayBurstZoomState {
    var activeStack: PinejayBurstStack?
    var isCanvasZoomed = false
    var transitionSnapshot: PinejayBurstTransitionSnapshot?

    @ObservationIgnored var lastStepDirection = 1
    @ObservationIgnored var pendingPreservation: PinejayBurstViewportPreservation?
    @ObservationIgnored var armedPreservation: PinejayBurstViewportPreservation?
    @ObservationIgnored var pendingOrientationCheck: (sourceRevision: UUID, previousOrientation: PinejayPhotoOrientation)?
    @ObservationIgnored var steppingAnchorPosition: Int?
    @ObservationIgnored var windowExtendTask: Task<Void, Never>?

    func lockBadge(for activePhoto: ActivePinejayPhoto?) -> PinejayBurstLockBadge? {
        guard isCanvasZoomed,
              let activePhoto,
              let stack = activeStack,
              stack.libraryID == activePhoto.libraryID,
              stack.total >= 2,
              let pos = stack.position(of: activePhoto.photoID) else {
            return nil
        }
        return PinejayBurstLockBadge(position: pos + 1, total: stack.total)
    }

    func clearPreservation() {
        pendingPreservation = nil
        armedPreservation = nil
        transitionSnapshot = nil
        steppingAnchorPosition = nil
    }

    func resetAll() {
        clearPreservation()
        pendingOrientationCheck = nil
        windowExtendTask?.cancel()
        windowExtendTask = nil
        activeStack = nil
        lastStepDirection = 1
    }
}

/// 画布右下角的连拍锁定小标记：沿用既有 8pt 圆角暗黑浮层规格，等宽数字，不挡中心构图，不占布局。
struct PinejayBurstLockBadgeView: View {
    @Environment(\.locale) private var localizationLocale
    let badge: PinejayBurstLockBadge

    var body: some View {
        let _ = localizationLocale
        HStack(spacing: 6) {
            Image(systemName: "square.stack.3d.down.right.fill")
                .font(.system(size: 10, weight: .semibold))
                .foregroundStyle(.yellow)
                .accessibilityHidden(true)
            Text(badge.text)
                .font(.caption.weight(.medium).monospacedDigit())
                .foregroundStyle(.white)
                .lineLimit(1)
                .fixedSize()
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 8))
        .allowsHitTesting(false)
        .accessibilityElement(children: .combine)
        .accessibilityLabel(badge.text)
        .accessibilityIdentifier("pinejay.burst.lockBadge")
    }
}

// MARK: - PinejayLibraryController 连拍锁定逻辑

extension PinejayLibraryController {
    func burstLockBadge(for model: EditorModel) -> PinejayBurstLockBadge? {
        burstZoom.lockBadge(for: model.activeRemotePhoto)
    }

    func updateCanvasZoomed(_ zoomed: Bool, for model: EditorModel) {
        let changed = burstZoom.isCanvasZoomed != zoomed
        burstZoom.isCanvasZoomed = zoomed
        if !zoomed {
            burstZoom.clearPreservation()
            burstZoom.pendingOrientationCheck = nil
        }
        if changed,
           let active = model.activeRemotePhoto,
           active.libraryID == connection.libraryID {
            scheduleAdjacentPrefetch(aroundPhotoID: active.photoID)
        }
    }

    func isBurstZoomLocked(
        for model: EditorModel,
        viewport: PhotoViewport? = nil,
        actualToFitRatio: CGFloat = 1
    ) -> Bool {
        guard let active = model.activeRemotePhoto,
              active.libraryID == connection.libraryID,
              let stack = burstZoom.activeStack,
              stack.libraryID == active.libraryID,
              stack.total >= 2,
              stack.contains(photoID: active.photoID) else {
            return false
        }
        if let viewport {
            return viewport.pixelMode || viewport.isZoomed(fitRatio: actualToFitRatio)
        }
        return burstZoom.isCanvasZoomed
    }

    func recordOpenedDetailForBurst(_ detail: PinejayPhotoDetail, libraryID: String) {
        guard let similar = detail.similar, similar.burstTotal >= 2, !similar.burst.isEmpty else {
            burstZoom.activeStack = nil
            burstZoom.windowExtendTask?.cancel()
            burstZoom.windowExtendTask = nil
            return
        }
        if var existing = burstZoom.activeStack,
           existing.libraryID == libraryID,
           (existing.contains(photoID: detail.id) || (existing.coverPhotoID != nil && existing.coverPhotoID == similar.burstCover)) {
            existing.merge(similar: similar)
            burstZoom.activeStack = existing
        } else {
            burstZoom.activeStack = PinejayBurstStack(libraryID: libraryID, detail: detail)
        }
        if let pos = burstZoom.activeStack?.position(of: detail.id) {
            extendBurstWindowIfNeeded(around: pos, libraryID: libraryID)
        }
    }

    private func extendBurstWindowIfNeeded(around position: Int, libraryID: String) {
        guard let edgeID = burstZoom.activeStack?.edgePhotoIDNeedingExtension(around: position) else { return }
        burstZoom.windowExtendTask?.cancel()
        burstZoom.windowExtendTask = Task { @MainActor [weak self] in
            guard let self, !Task.isCancelled else { return }
            do {
                let detail = try await self.client.fetchPhotoDetail(id: edgeID, expectedLibraryID: libraryID)
                guard !Task.isCancelled,
                      self.connection.libraryID == libraryID,
                      var stack = self.burstZoom.activeStack,
                      stack.libraryID == libraryID,
                      let similar = detail.similar else {
                    return
                }
                self.detailCache[edgeID] = detail
                stack.merge(similar: similar)
                self.burstZoom.activeStack = stack
            } catch {}
        }
    }

    func armBurstViewportPreservationIfMatching(
        token: UUID,
        libraryID: String,
        item: PinejayPhotoItem,
        cachedURL: URL,
        geometry: GeometrySettings?,
        model: EditorModel
    ) {
        let pending = burstZoom.pendingPreservation
        burstZoom.pendingPreservation = nil
        burstZoom.steppingAnchorPosition = nil
        guard let pending,
              pending.openToken == token,
              pending.libraryID == libraryID,
              pending.photoID == item.id else {
            burstZoom.armedPreservation = nil
            burstZoom.transitionSnapshot = nil
            return
        }
        let predicted = PinejayPhotoOrientation.predicted(fileURL: cachedURL, item: item, geometry: geometry)
        if let prev = pending.previousOrientation, let predicted, predicted != prev {
            burstZoom.armedPreservation = nil
            burstZoom.transitionSnapshot = nil
            return
        }
        let targetURL = cachedURL.standardizedFileURL
        burstZoom.armedPreservation = PinejayBurstViewportPreservation(
            openToken: token,
            libraryID: libraryID,
            photoID: item.id,
            cacheURL: targetURL,
            viewport: pending.viewport,
            fullResolution: pending.fullResolution,
            previousOrientation: pending.previousOrientation
        )
        if let frame = model.result {
            burstZoom.transitionSnapshot = PinejayBurstTransitionSnapshot(
                openToken: token,
                libraryID: libraryID,
                targetPhotoID: item.id,
                targetCacheURL: targetURL,
                frame: frame,
                detailTiles: model.detailTiles,
                sourceWidth: frame.nativeWidth ?? frame.pixelWidth,
                sourceHeight: frame.nativeHeight ?? frame.pixelHeight,
                viewport: pending.viewport
            )
        } else if let previousSnap = burstZoom.transitionSnapshot, previousSnap.libraryID == libraryID {
            burstZoom.transitionSnapshot = PinejayBurstTransitionSnapshot(
                openToken: token,
                libraryID: libraryID,
                targetPhotoID: item.id,
                targetCacheURL: targetURL,
                frame: previousSnap.frame,
                detailTiles: previousSnap.detailTiles,
                sourceWidth: previousSnap.sourceWidth,
                sourceHeight: previousSnap.sourceHeight,
                viewport: pending.viewport
            )
        } else {
            burstZoom.transitionSnapshot = nil
        }
    }

    /// 一次性消费“保持放大位置”令牌：无论匹配与否都立即清空，绝不残留给下一张不相干的照片。
    func consumeBurstViewportPreservation(
        for activePhoto: ActivePinejayPhoto?,
        sourceRevision: UUID
    ) -> PinejayBurstViewportPreservation? {
        let armed = burstZoom.armedPreservation
        burstZoom.armedPreservation = nil
        burstZoom.pendingOrientationCheck = nil
        guard let armed,
              let activePhoto,
              activePhoto.libraryID == armed.libraryID,
              activePhoto.photoID == armed.photoID,
              armed.cacheURL == nil || armed.cacheURL == activePhoto.cacheURL.standardizedFileURL else {
            burstZoom.transitionSnapshot = nil
            return nil
        }
        if let prev = armed.previousOrientation {
            burstZoom.pendingOrientationCheck = (sourceRevision: sourceRevision, previousOrientation: prev)
        }
        return armed
    }

    func activeBurstTransitionSnapshot(for model: EditorModel) -> PinejayBurstTransitionSnapshot? {
        guard let snap = burstZoom.transitionSnapshot,
              let active = model.activeRemotePhoto,
              active.libraryID == snap.libraryID,
              active.photoID == snap.targetPhotoID,
              active.cacheURL.standardizedFileURL == snap.targetCacheURL else {
            return nil
        }
        return snap
    }

    func clearBurstTransitionSnapshot() {
        if burstZoom.transitionSnapshot != nil {
            burstZoom.transitionSnapshot = nil
        }
    }

    /// 新图首帧渲染后二次核验横竖方向；方向不同时返回 true 让画布回到适合窗口。
    func consumeBurstOrientationMismatch(for result: RenderedImage, sourceRevision: UUID) -> Bool {
        clearBurstTransitionSnapshot()
        guard let check = burstZoom.pendingOrientationCheck else { return false }
        burstZoom.pendingOrientationCheck = nil
        guard check.sourceRevision == sourceRevision,
              let nextOrientation = PinejayPhotoOrientation.from(result: result) else {
            return false
        }
        return nextOrientation != check.previousOrientation
    }

    /// 回到适合窗口后，按列表原样翻页；在相册/旅行/星标等折叠视图停在叠里非封面时，从封面在列表里的位置接着翻。
    func listAnchorIndex(for currentID: Int) -> Int? {
        if let idx = photos.firstIndex(where: { $0.id == currentID }) {
            return idx
        }
        if let stack = burstZoom.activeStack, stack.contains(photoID: currentID) {
            if let coverID = stack.coverPhotoID, let coverIdx = photos.firstIndex(where: { $0.id == coverID }) {
                return coverIdx
            }
            if let anyIdx = photos.firstIndex(where: { stack.contains(photoID: $0.id) }) {
                return anyIdx
            }
        }
        if let coverID = detailCache[currentID]?.similar?.burstCover,
           let coverIdx = photos.firstIndex(where: { $0.id == coverID }) {
            return coverIdx
        }
        return nil
    }

    func preferredPrefetchNeighbors(aroundPhotoID photoID: Int, libraryID: String) -> [PinejayPhotoItem] {
        if burstZoom.isCanvasZoomed,
           let stack = burstZoom.activeStack,
           stack.libraryID == libraryID,
           stack.total >= 2,
           let pos = stack.position(of: photoID) {
            return stack.neighborItems(around: pos, direction: burstZoom.lastStepDirection, radius: 2)
        }
        guard let idx = listAnchorIndex(for: photoID) else { return [] }
        var neighbors: [PinejayPhotoItem] = []
        if idx + 1 < photos.count, photos[idx + 1].available { neighbors.append(photos[idx + 1]) }
        if idx - 1 >= 0, photos[idx - 1].available { neighbors.append(photos[idx - 1]) }
        return neighbors
    }

    /// 锁定放大状态下的连拍翻页：只在叠内移动、头尾停住、支持长叠续窗与连按。
    func stepBurstPhoto(
        delta: Int,
        in model: EditorModel,
        viewport: PhotoViewport,
        actualToFitRatio: CGFloat
    ) -> Bool {
        guard delta != 0,
              !model.exporting,
              !model.importing,
              !model.isAgentTakeoverLocked,
              model.geometryDraft == nil,
              let active = model.activeRemotePhoto,
              let stack = burstZoom.activeStack,
              stack.libraryID == active.libraryID,
              stack.total >= 2,
              let currentPos = stack.position(of: active.photoID) else {
            return false
        }
        let anchorPos = burstZoom.steppingAnchorPosition ?? currentPos
        let targetPos = anchorPos + delta
        guard targetPos >= 0, targetPos < stack.total else { return false }

        burstZoom.lastStepDirection = delta > 0 ? 1 : -1
        let previousOrientation = burstZoom.pendingPreservation?.previousOrientation
            ?? PinejayPhotoOrientation.from(result: model.result)
            ?? burstZoom.pendingOrientationCheck?.previousOrientation
            ?? burstZoom.transitionSnapshot.flatMap {
                PinejayPhotoOrientation.from(width: CGFloat($0.sourceWidth), height: CGFloat($0.sourceHeight))
            }
        let keepFullRes = model.fullResolution || viewport.pixelMode

        if let targetItem = stack.item(at: targetPos) {
            openPhoto(
                targetItem,
                in: model,
                preserveViewport: viewport,
                preserveFullResolution: keepFullRes,
                previousOrientation: previousOrientation,
                burstTargetPosition: targetPos
            )
            return true
        }

        // 长叠翻到已加载窗口边缘外：先经边缘项向松鸦续窗，再打开目标位置。
        openBurstPhotoBeyondWindow(
            targetPosition: targetPos,
            fromPosition: anchorPos,
            libraryID: active.libraryID,
            viewport: viewport,
            fullResolution: keepFullRes,
            previousOrientation: previousOrientation,
            in: model
        )
        return true
    }

    private func openBurstPhotoBeyondWindow(
        targetPosition: Int,
        fromPosition: Int,
        libraryID: String,
        viewport: PhotoViewport,
        fullResolution: Bool,
        previousOrientation: PinejayPhotoOrientation?,
        in model: EditorModel
    ) {
        prepareForegroundOpen(in: model, photoID: nil)
        let token = UUID()
        activeOpenToken = token
        burstZoom.steppingAnchorPosition = targetPosition
        activeOpenTask = Task { @MainActor [weak self, weak model] in
            guard let self, let model else { return }
            do {
                var targetItem: PinejayPhotoItem?
                for _ in 0..<8 {
                    try Task.checkCancellation()
                    guard self.activeOpenToken == token,
                          var stack = self.burstZoom.activeStack,
                          stack.libraryID == libraryID else {
                        return
                    }
                    if let found = stack.item(at: targetPosition) {
                        targetItem = found
                        break
                    }
                    guard let edge = stack.nearestLoadedEdge(toward: targetPosition, from: fromPosition) else { break }
                    let edgeDetail = try await self.client.fetchPhotoDetail(id: edge.id, expectedLibraryID: libraryID)
                    guard self.activeOpenToken == token, !Task.isCancelled else { return }
                    self.detailCache[edge.id] = edgeDetail
                    guard let similar = edgeDetail.similar else { break }
                    let beforeCount = stack.itemsByPosition.count
                    stack.merge(similar: similar)
                    self.burstZoom.activeStack = stack
                    if let found = stack.item(at: targetPosition) {
                        targetItem = found
                        break
                    }
                    if stack.itemsByPosition.count == beforeCount { break }
                }
                guard self.activeOpenToken == token, !Task.isCancelled else { return }
                guard let resolvedItem = targetItem else {
                    self.burstZoom.clearPreservation()
                    return
                }
                self.burstZoom.pendingPreservation = PinejayBurstViewportPreservation(
                    openToken: token,
                    libraryID: libraryID,
                    photoID: resolvedItem.id,
                    cacheURL: nil,
                    viewport: viewport,
                    fullResolution: fullResolution,
                    previousOrientation: previousOrientation
                )
                await self.performOpenPhoto(resolvedItem, token: token, libraryID: libraryID, in: model)
            } catch is CancellationError {
                if self.activeOpenToken == token {
                    self.downloading = nil
                    self.burstZoom.clearPreservation()
                }
            } catch {
                if self.activeOpenToken == token {
                    self.downloading = nil
                    self.burstZoom.clearPreservation()
                    self.openError = error.localizedDescription
                }
            }
        }
    }
}
