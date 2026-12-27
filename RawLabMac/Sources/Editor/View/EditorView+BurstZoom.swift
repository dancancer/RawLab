import RawLabKit
import SwiftUI

extension EditorView {
    @ViewBuilder var burstLockBadgeOverlay: some View {
        if model.geometryDraft == nil,
           (model.result != nil || pinejay.activeBurstTransitionSnapshot(for: model) != nil),
           let badge = pinejay.burstLockBadge(for: model) {
            let compareLabelAtBottomRight = viewing.enabled && model.canComparePreview && viewing.preferredMode == .wipe
            PinejayBurstLockBadgeView(badge: badge)
                .padding(.trailing, 10)
                .padding(.bottom, compareLabelAtBottomRight ? 44 : 10)
        }
    }

    /// 画布是否处于放大状态（⌘1、双击、加减号、触控板捏合等均会置 true，回到适合窗口置 false）。
    var isCanvasZoomed: Bool {
        viewport.pixelMode || viewport.isZoomed(fitRatio: actualToFitRatio)
    }

    func applyViewportForSourceChange() {
        if let preserved = pinejay.consumeBurstViewportPreservation(
            for: model.activeRemotePhoto,
            sourceRevision: model.sourceRevision
        ) {
            viewing.holdingBefore = false
            preservedViewportSourceRevision = model.sourceRevision
            viewport = preserved.viewport
            let shouldFullRes = preserved.fullResolution || preserved.viewport.pixelMode
            if model.fullResolution != shouldFullRes {
                model.fullResolution = shouldFullRes
            }
            DispatchQueue.main.async {
                if preservedViewportSourceRevision == model.sourceRevision {
                    preservedViewportSourceRevision = nil
                }
            }
        } else {
            preservedViewportSourceRevision = nil
            fit()
        }
    }

    func handleCommittedGeometryChange() {
        if preservedViewportSourceRevision == model.sourceRevision {
            preservedViewportSourceRevision = nil
            return
        }
        viewport.focus = CGPoint(x: 0.5, y: 0.5)
    }

    /// 新图首帧尚未渲染出来时继续展示上一帧的相同位置和倍率，不闪空白也不先退回适合窗口再跳回。
    func burstTransitionCanvas(_ snapshot: PinejayBurstTransitionSnapshot) -> some View {
        PhotoCanvas(
            frame: snapshot.frame,
            viewport: .constant(snapshot.viewport),
            sourceWidth: snapshot.sourceWidth,
            clipping: false,
            margins: viewing.margins,
            sourceHeight: snapshot.sourceHeight,
            hdrDisplay: hdrDisplay,
            detailTiles: snapshot.detailTiles
        )
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}

/// 同步画布缩放状态给松鸦控制器，并在新图首帧到达或出错时核验方向与清理过渡帧。
struct BurstZoomEditorObserver: ViewModifier {
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    let isZoomed: Bool
    let onOrientationMismatch: () -> Void

    private var renderedResultID: ObjectIdentifier? {
        model.result.map { ObjectIdentifier($0.storageIdentity) }
    }

    func body(content: Content) -> some View {
        content
            .onChange(of: isZoomed, initial: true) { _, zoomed in
                pinejay.updateCanvasZoomed(zoomed, for: model)
            }
            .onChange(of: renderedResultID) { _, _ in
                guard let result = model.result else { return }
                if pinejay.consumeBurstOrientationMismatch(for: result, sourceRevision: model.sourceRevision) {
                    onOrientationMismatch()
                }
            }
            .onChange(of: model.error) { _, nextError in
                if nextError != nil {
                    pinejay.clearBurstTransitionSnapshot()
                }
            }
    }
}
