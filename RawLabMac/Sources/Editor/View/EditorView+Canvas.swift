import RawLabKit
import RawLabNative
import SwiftUI
import AppKit

extension EditorView {
    /// 侧栏正显示松鸦图库时，打开出错的提示浮在侧栏照片列表底部；否则放到画布顶部提示条，两处不同时出现。
    var sidebarShowsPinejay: Bool {
        showFiles && workspaceLayout.mode != .preview && pinejay.source == .pinejay && pinejay.connection.isConnected
    }

    var photoPane: some View {
        workspace.frame(maxWidth: .infinity, maxHeight: .infinity)
            .background {
                GeometryReader { area in
                    Color.clear.onChange(of: area.size, initial: true) { _, size in
                        guard model.result == nil, model.file == nil, size.width > 0, size.height > 0 else { return }
                        let initialEdge = viewport.previewLongEdge(
                            canvas: size, displayScale: displayScale,
                            source: CGSize(width: 6000, height: 4000),
                            margin: viewing.margins ? 12 : 0
                        )
                        model.updatePreviewLongEdge(initialEdge)
                    }
                }
            }
            .background(Color(nsColor: NSColor(white: 0.12, alpha: 1)))
            .overlay(alignment: .topLeading) { photoInformationCard }
            .overlay(alignment: .top) {
                // 细进度线单独一层，提示条的位置不再跟着它出现、消失而上下跳。
                VStack(spacing: 8) {
                    agentCanvasOverlayBanners
                    PinejayCanvasBanners(pinejay: pinejay, model: model, showsOpenError: !sidebarShowsPinejay)
                    if let notice = model.lookDegradationNotice {
                        HStack(spacing: 10) {
                            Image(systemName: "exclamationmark.triangle.fill")
                                .foregroundStyle(.yellow)
                            Text(notice)
                                .font(.callout)
                                .foregroundStyle(.primary)
                                .lineLimit(2)
                            Button(action: model.switchToNeutralLook) {
                                Text(L10n.text("改用中性外观"))
                                    .font(.caption.weight(.semibold))
                                    .foregroundStyle(.black)
                                    .padding(.horizontal, 10)
                                    .padding(.vertical, 4)
                                    .background(Color.yellow, in: RoundedRectangle(cornerRadius: 5))
                            }
                            .buttonStyle(.plain)
                            .disabled(model.exporting || model.importing || model.lookLibraryBusy)
                            .accessibilityIdentifier("lookDegradation.switchNeutral")
                            Button(L10n.text("导入外观…"), action: model.chooseLookImport)
                                .buttonStyle(.bordered)
                                .controlSize(.small)
                                .disabled(model.exporting || model.importing || model.lookLibraryBusy || model.geometryDraft != nil)
                                .accessibilityIdentifier("lookDegradation.importLook")
                        }
                        .padding(.horizontal, 12)
                        .padding(.vertical, 8)
                        .background(Color.black.opacity(0.82), in: RoundedRectangle(cornerRadius: 8))
                        .overlay {
                            RoundedRectangle(cornerRadius: 8)
                                .strokeBorder(Color.yellow.opacity(0.45), lineWidth: 1)
                        }
                        .padding(.horizontal, 12)
                        .padding(.top, 8)
                        .accessibilityElement(children: .contain)
                        .accessibilityIdentifier("lookDegradation.banner")
                    }
                    if showsPanTip {
                        VStack(spacing: 0) {
                            // 左右上角的照片信息和观察层也占着这里，提示排在它们下面。
                            ZStack {
                                photoInformationCard
                                inspectionChip
                            }.hidden()
                            ObjectSelectPanTip(tool: model.objectSelect).padding(.horizontal, 12)
                        }
                    }
                }
            }
            .overlay(alignment: .top) {
                if model.showsRenderProgress || model.importing || pinejay.visibleDownload != nil {
                    Group {
                        if reduceMotion { Rectangle().fill(.yellow) }
                        else { ProgressView().progressViewStyle(.linear).clipped() }
                    }
                    .frame(height: 2).allowsHitTesting(false)
                }
            }
            .overlay(alignment: .topTrailing) { inspectionChip }
            .overlay(alignment: .bottomLeading) {
                if model.result != nil && model.geometryDraft == nil {
                    let compareLabelAtBottomLeft = (viewing.enabled && model.canComparePreview) || viewing.holdingBefore
                    MacInspectionReadoutPill(
                        model: model,
                        showingBefore: viewing.holdingBefore,
                        showingReference: isReferenceCompareActive,
                        showLiveReadout: !showInspector
                    )
                    .padding(.leading, 10)
                    .padding(.bottom, compareLabelAtBottomLeft ? 44 : 10)
                }
            }
            .overlay(alignment: .bottomTrailing) { burstLockBadgeOverlay }
            .overlay(alignment: .bottom) {
                VStack(spacing: 8) {
                    if !showInspector && model.hslTargetActive {
                        HSLTargetCanvasControls(axis: model.hslTargetAxis, onExit: exitHSLTarget).padding(8)
                    } else if !showInspector && model.curveTargetActive {
                        CurveTargetCanvasControls(channel: model.curveTargetChannel, onExit: exitCurveTarget).padding(8)
                    } else if !showInspector && model.wbProbeActive {
                        WBProbeCanvasControls(onExit: exitWBProbe).padding(8)
                    } else if !showInspector && model.pointColorEyedropperActive {
                        PointColorEyedropperCanvasControls(onExit: exitPointColorEyedropper).padding(8)
                    } else if model.maskRangeEyedropperActive {
                        HStack(spacing: 10) {
                            Image(systemName: "eyedropper")
                            Text(model.maskRangeEyedropperNotice ?? L10n.text("点击照片取样（基于 Stage 4 线性色彩），按 Esc 取消。"))
                                .font(.caption)
                            Button(L10n.text("取消")) {
                                model.cancelMaskRangeEyedropper()
                            }
                            .buttonStyle(.bordered)
                            .controlSize(.small)
                        }
                        .padding(.horizontal, 12)
                        .padding(.vertical, 6)
                        .background(.ultraThinMaterial, in: Capsule())
                        .padding(8)
                    }
                    if model.hasActiveExternalReloadBanner {
                        HStack(spacing: 10) {
                            Label(L10n.text("检测到外部调色方案更新"), systemImage: "arrow.triangle.2.circlepath")
                            Button(L10n.text("重载滑块"), action: model.reloadFromExternalUpdate)
                                .accessibilityIdentifier("externalReload.reload")
                            Button(L10n.text("保留当前手动草稿"), action: model.keepCurrentManualDraftOnExternalUpdate)
                                .accessibilityIdentifier("externalReload.keepDraft")
                        }
                        .font(.callout)
                        .padding(.horizontal, 12)
                        .padding(.vertical, 8)
                        .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 8))
                        .padding(8)
                        .accessibilityIdentifier("externalReload.banner")
                    }
                    if model.showsPreviewNotUpdated {
                        HStack(spacing: 8) {
                            Label(L10n.text("预览未更新"), systemImage: "exclamationmark.triangle")
                            Button(L10n.text("重试"), action: model.retryPreview)
                                .disabled(!model.canRetryPreview)
                        }.font(.callout).padding(8).background(.black.opacity(0.7), in: RoundedRectangle(cornerRadius: 8)).padding(8)
                    }
                }
            }
            .overlay { if dropTarget { Rectangle().stroke(Color.accentColor, lineWidth: 3).allowsHitTesting(false) } }
            .dropDestination(for: URL.self) { urls, _ in
                guard !model.exporting else { return false }
                let directoriesAdded = library.addDirectories(urls)
                if urls.count == 1, let url = urls.first?.standardizedFileURL.resolvingSymlinksInPath(),
                   url.isFileURL, !directoriesAdded,
                   (try? url.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true {
                    openWorkspacePhoto(url)
                    return true
                }
                let photos = DirectoryContents.photoURLs(from: urls)
                guard let first = photos.first else { return directoriesAdded }
                if photos.count == 1 { openWorkspacePhoto(first) }
                else { addToCollection(photos) }
                return true
            } isTargeted: { dropTarget = $0 }
            .accessibilityElement(children: .contain)
            .accessibilityLabel(L10n.text("照片"))
            .accessibilityIdentifier("workspace.canvas")
            .accessibilityValue(model.previewUpdating ? L10n.text("正在显影…") : model.previewOutdated ? L10n.text("预览未更新") : L10n.text("预览已更新"))
    }

    private var showsPanTip: Bool { model.result != nil && model.objectSelect.showsPanTip }

    @ViewBuilder private var photoInformationCard: some View {
        if infoMode != .hidden, let photoInformation {
            VStack(alignment: .leading, spacing: 4) {
                ForEach(Array(photoInformation.lines(for: infoMode).enumerated()), id: \.offset) { index, line in
                    Text(index == 0 ? (model.activeRemotePhoto?.fileName ?? line) : line)
                        .font(.system(size: index == 0 ? 14 : 12, weight: index == 0 ? .semibold : .regular))
                        .lineLimit(2).truncationMode(.middle)
                }
            }.foregroundStyle(.white).shadow(color: .black, radius: 2, y: 1)
                .padding(10).background(.black.opacity(0.65), in: RoundedRectangle(cornerRadius: 4))
                .frame(maxWidth: 360, alignment: .leading).padding(10)
                .allowsHitTesting(false).accessibilityElement(children: .combine)
        }
    }

    @ViewBuilder private var inspectionChip: some View {
        if model.result != nil && model.geometryDraft == nil {
            MacInspectionOverlayChip(model: model)
                .padding(10)
        }
    }

    var isReferenceCompareActive: Bool {
        viewing.enabled && viewing.compareSource.isReference && model.canComparePreview && model.referenceSource != nil
    }

    @ViewBuilder private var workspace: some View {
        if let result = model.result {
            GeometryReader { area in
                let comparingNeutral = viewing.enabled && !viewing.compareSource.isReference && model.canComparePreview && model.neutral != nil
                let comparingReference = isReferenceCompareActive
                let comparing = comparingNeutral || comparingReference
                let horizontal = MacViewingState.horizontalPanes(in: area.size)
                let paired = comparing && viewing.preferredMode == .sideBySide
                let pane = paired ? CGSize(width: horizontal ? (area.size.width - 1) / 2 : area.size.width,
                                           height: horizontal ? area.size.height : (area.size.height - 1) / 2) : area.size
                let source = CGSize(width: result.nativeWidth ?? result.pixelWidth, height: result.nativeHeight ?? result.pixelHeight)
                let demand = viewport.previewLongEdge(canvas: pane, displayScale: displayScale, source: source,
                    margin: viewing.margins ? 12 : 0)
                let displayedEdge = viewport.displayedLongEdge(canvas: pane, displayScale: displayScale, source: source,
                    margin: viewing.margins ? 12 : 0)
                Group {
                    if paired, comparingReference {
                        if horizontal {
                            HStack(spacing: 1) {
                                referencePane(title: model.referenceDisplayTitle)
                                imagePane(result, title: L10n.text("当前编辑"), showMask: clipping)
                            }
                        } else {
                            VStack(spacing: 1) {
                                referencePane(title: model.referenceDisplayTitle)
                                imagePane(result, title: L10n.text("当前编辑"), showMask: clipping)
                            }
                        }
                    } else if comparingReference, viewing.preferredMode == .wipe {
                        if let refFrame = model.referenceFrame {
                            imagePane(result, title: model.referenceDisplayTitle, showMask: false,
                                      wipe: true, wipeFrame: refFrame, activeTitle: L10n.text("当前编辑"),
                                      referenceBorrowAction: activeReferenceBorrowAction)
                        } else {
                            referencePane(title: model.referenceDisplayTitle)
                        }
                    } else if paired, let before = model.neutral {
                        if horizontal {
                            HStack(spacing: 1) { imagePane(before, title: L10n.text("调整前"), showMask: false); imagePane(result, title: L10n.text("调整后"), showMask: clipping) }
                        } else {
                            VStack(spacing: 1) { imagePane(before, title: L10n.text("调整前"), showMask: false); imagePane(result, title: L10n.text("调整后"), showMask: clipping) }
                        }
                    } else if comparingNeutral, viewing.preferredMode == .wipe {
                        imagePane(result, title: L10n.text("调整前"), showMask: false, wipe: true)
                    } else {
                        imagePane(viewing.holdingBefore ? model.neutral ?? result : result,
                            title: viewing.holdingBefore ? L10n.text("调整前") : L10n.text("调整后"),
                            showMask: clipping && !viewing.holdingBefore && model.geometryDraft == nil)
                    }
                }.onChange(of: demand, initial: true) { _, value in model.updatePreviewLongEdge(value) }
                .onChange(of: displayedEdge, initial: true) { _, value in model.wbProbeDisplayLongEdge = value }
            }
        } else if let transition = pinejay.activeBurstTransitionSnapshot(for: model),
                  model.error == nil,
                  !aiNeedsRetry,
                  !model.aiState.isRunning {
            burstTransitionCanvas(transition)
        } else if let preview = model.openingPreview,
                  model.error == nil,
                  !aiNeedsRetry,
                  !model.aiState.isRunning {
            Image(decorative: preview, scale: 1)
                .resizable()
                .scaledToFit()
                .padding(viewing.margins ? 12 : 0)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        } else {
            VStack(spacing: 16) {
                if model.busy {
                    ProgressView().controlSize(.regular)
                    Text(model.displayFileName ?? L10n.text("照片")).font(.headline).lineLimit(1)
                } else if model.aiState.isRunning {
                    ProgressView().controlSize(.regular)
                    Text(model.aiState.progressTitle).font(.headline)
                    Button(L10n.text("取消"), action: model.cancelAIDenoise)
                        .accessibilityIdentifier("editor.ai.cancel")
                } else if model.file != nil && aiNeedsRetry {
                    Image(systemName: model.aiState == .cancelled ? "xmark.circle" : "exclamationmark.triangle")
                        .font(.system(size: 30)).foregroundStyle(.secondary)
                    Text(L10n.text(model.aiState == .cancelled ? "AI 降噪已取消。" : "AI 降噪失败")).font(.headline)
                    if case .failed(let message) = model.aiState {
                        Text(message).font(.callout).foregroundStyle(.secondary)
                            .multilineTextAlignment(.center).textSelection(.enabled).frame(maxWidth: 420)
                    }
                    HStack {
                        Button(L10n.text("重试"), action: model.requestAIDenoise)
                            .disabled(!model.canStartAI)
                            .accessibilityIdentifier("editor.ai.retry")
                        Button(L10n.text("关闭 AI 降噪")) { model.setAIEnabled(false) }
                            .accessibilityIdentifier("editor.ai.disable")
                    }
                } else if let error = model.error {
                    Image(systemName: "exclamationmark.triangle").font(.system(size: 30)).foregroundStyle(.yellow)
                    Text(L10n.text("操作失败")).font(.headline)
                    Text(error).font(.callout).foregroundStyle(.secondary).multilineTextAlignment(.center)
                        .frame(maxWidth: 340)
                    HStack {
                        Button(L10n.text("重试"), action: model.schedule)
                        if RenderEngine.isX3fInput(model.file) && model.settings.x3fMode == .normal {
                            Button(L10n.text("使用旧版显影重试")) { model.selectX3fMode(.legacy) }
                                .disabled(model.geometryDraft != nil)
                                .accessibilityIdentifier("editor.x3f.retryLegacy")
                        }
                        Button(L10n.text("打开照片"), action: model.openPanel)
                    }
                } else {
                    Image(systemName: "photo.on.rectangle.angled").font(.system(size: 36)).foregroundStyle(.secondary)
                    Button(action: model.openPanel) { Label(L10n.text("打开照片"), systemImage: "folder") }.controlSize(.large)
                        .accessibilityIdentifier("editor.empty.openRAW")
                }
            }.padding(24).frame(maxWidth: .infinity, maxHeight: .infinity)
        }
    }

    private var aiNeedsRetry: Bool {
        switch model.aiState {
        case .cancelled, .failed: return true
        default: return false
        }
    }

    func fit() {
        viewing.holdingBefore = false; viewport.fit()
        if model.fullResolution { model.fullResolution = false }
    }
    func actualPixels(at anchor: CGPoint? = nil) {
        viewing.holdingBefore = false
        viewport.actualPixels(anchor: anchor ?? CGPoint(x: 0.5, y: 0.5))
        if !model.fullResolution { model.fullResolution = true }
    }
    func zoom(_ multiplier: CGFloat, anchor: CGPoint? = nil) {
        viewing.holdingBefore = false
        viewport.zoomClampedToFit(by: multiplier, anchor: anchor ?? model.inspection.liveOutputPoint, fitRatio: actualToFitRatio)
        if model.fullResolution != viewport.pixelMode { model.fullResolution = viewport.pixelMode }
    }
    func toggleActualPixels(at anchor: CGPoint? = nil) {
        viewing.holdingBefore = false
        viewport.toggleActualPixels(anchor: anchor)
        if !viewport.pixelMode { viewport.focus = CGPoint(x: 0.5, y: 0.5) }
        if model.fullResolution != viewport.pixelMode { model.fullResolution = viewport.pixelMode }
    }
    var anyTargetActive: Bool {
        model.hslTargetActive || model.curveTargetActive || model.wbProbeActive || model.pointColorEyedropperActive || model.maskRangeEyedropperActive
    }
    var canHoldBefore: Bool { showsPhotoWorkspace && !anyTargetActive && model.hasResult && model.hasNeutral && model.canComparePreview && !viewing.enabled }

    private var hslTargetInput: HSLTargetCanvasInput {
        let source = model.sourceRevision, axis = model.hslTargetAxis, hdr = model.settings.isHDREditing
        func current() -> Bool { model.sourceRevision == source && model.hslTargetAxis == axis && model.settings.isHDREditing == hdr }
        return HSLTargetCanvasInput(scope: "\(source)-\(axis.rawValue)-\(hdr)",
            begin: { if current() { model.beginHSLTarget($0) } },
            change: { if current() { model.moveHSLTarget($0) } },
            end: { if current() { model.endHSLTarget() } }, cancel: { if current() { model.cancelHSLTarget() } },
            key: { if current() { model.keyHSLTarget($0) } }, reject: { if current() { model.rejectHSLTarget() } },
            exit: exitHSLTarget)
    }

    private var curveTargetInput: HSLTargetCanvasInput {
        let source = model.sourceRevision, channel = model.curveTargetChannel, hdr = model.settings.isHDREditing
        func current() -> Bool { model.sourceRevision == source && model.curveTargetChannel == channel && model.settings.isHDREditing == hdr }
        return HSLTargetCanvasInput(scope: "curve-\(source)-\(channel.rawValue)-\(hdr)",
            begin: { if current() { model.beginCurveTarget($0) } },
            change: { if current() { model.moveCurveTarget($0) } },
            end: { if current() { model.endCurveTarget() } }, cancel: { if current() { model.cancelCurveTarget() } },
            key: { if current() { model.keyCurveTarget($0) } }, reject: { if current() { model.rejectCurveTarget() } },
            exit: exitCurveTarget)
    }

    private var wbProbeInput: HSLTargetCanvasInput {
        let source = model.sourceRevision, hdr = model.settings.isHDREditing
        func current() -> Bool { model.sourceRevision == source && model.settings.isHDREditing == hdr }
        return HSLTargetCanvasInput(scope: "wb-\(source)-\(hdr)",
            begin: { if current() { model.sampleWBProbe(at: $0) } },
            change: { _ in },
            end: {}, cancel: { if current() { model.cancelWBProbe() } },
            key: { _ in }, reject: { if current() { model.rejectWBProbe() } },
            exit: exitWBProbe)
    }

    private var pointColorEyedropperInput: HSLTargetCanvasInput {
        let source = model.sourceRevision, hdr = model.settings.isHDREditing
        func current() -> Bool { model.sourceRevision == source && model.settings.isHDREditing == hdr }
        return HSLTargetCanvasInput(scope: "pointColor-\(source)-\(hdr)",
            begin: { if current() { model.samplePointColor(atOutputPoint: $0) } },
            change: { _ in },
            end: {}, cancel: { if current() { model.cancelPointColorEyedropper() } },
            key: { _ in }, reject: { if current() { model.cancelPointColorEyedropper() } },
            exit: exitPointColorEyedropper)
    }

    @ViewBuilder
    private func referencePane(title: String) -> some View {
        if let refFrame = model.referenceFrame {
            referenceImagePane(refFrame, title: title)
        } else if model.referenceLoading {
            VStack(spacing: 10) {
                ProgressView()
                Text(title)
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .accessibilityIdentifier("reference.loading")
        } else {
            VStack(spacing: 10) {
                Image(systemName: "exclamationmark.triangle")
                    .foregroundStyle(.yellow)
                Text(model.referenceError ?? L10n.text("无法加载参考图像"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 280)
                Button(L10n.text("退出参考视图")) {
                    viewing.close()
                    model.clearReferenceView(evictCache: true)
                }
                .buttonStyle(.bordered)
                .controlSize(.small)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .accessibilityIdentifier("reference.error")
        }
    }

    func compareSnapshotInReferenceView(_ snapshot: EditSnapshotEntry) {
        guard model.geometryDraft == nil, model.result != nil else { return }
        model.pinSnapshotReference(snapshot)
        viewing.selectReference(.snapshot(id: snapshot.snapshotID, name: snapshot.name))
    }

    private var activeReferenceBorrowAction: (() -> Void)? {
        guard model.isPinejayReferenceActive, let ref = model.pinejayReference else { return nil }
        return { model.requestBorrowPinejayReference(ref) }
    }

    private var isReferenceBorrowDisabled: Bool {
        model.isEditingLocked || model.exporting || model.geometryDraft != nil || model.aiState.isRunning
    }

    private func referenceImagePane(_ refFrame: RenderedImage, title: String) -> some View {
        let borrowAction = activeReferenceBorrowAction
        return PhotoCanvas(
            frame: refFrame,
            viewport: $viewport,
            sourceWidth: refFrame.nativeWidth ?? refFrame.pixelWidth,
            clipping: false,
            margins: viewing.margins,
            comparisonLabel: title,
            comparisonActionTitle: borrowAction != nil ? L10n.text("借用调整…") : nil,
            comparisonAction: borrowAction,
            comparisonActionDisabled: isReferenceBorrowDisabled,
            comparisonActionIdentifier: "pinejay.reference.borrow",
            canHold: false,
            spacePanActive: spacePanHeld,
            onSingleClickPoint: { point in
                if model.geometryDraft == nil { toggleActualPixels(at: point) }
            },
            onDoubleClick: {
                if model.geometryDraft == nil { toggleActualPixels() }
            },
            onDoubleClickPoint: { point in
                if model.geometryDraft == nil { toggleActualPixels(at: point) }
            },
            onSpacePanActivity: { spaceDidDrag = true },
            contextMenuProvider: { point in buildCanvasContextMenu(at: point) },
            sourceHeight: refFrame.nativeHeight ?? refFrame.pixelHeight,
            hdrDisplay: hdrDisplay,
            inspectionOverlay: .none,
            inspectionAnchors: model.referenceInspectionMarkerPoints(),
            inspectionPinMode: model.geometryDraft == nil && model.inspection.pinModeEnabled,
            onInspectionHover: { point in model.updateInspectionHover(point) },
            onInspectionPin: { point in _ = model.pinInspectionAnchor(atOutputPoint: point) }
        )
        .accessibilityElement(children: .contain)
        .accessibilityLabel(title)
        .accessibilityIdentifier("reference.pane")
    }

    private func imagePane(_ frame: RenderedImage, title: String, showMask: Bool, wipe: Bool = false, wipeFrame: RenderedImage? = nil, activeTitle: String? = nil, referenceBorrowAction: (() -> Void)? = nil) -> some View {
        let activeTargetInput: HSLTargetCanvasInput? = {
            guard model.result?.storageIdentity === frame.storageIdentity else { return nil }
            if model.pointColorEyedropperActive { return pointColorEyedropperInput }
            if model.wbProbeActive { return wbProbeInput }
            if model.hslTargetActive { return hslTargetInput }
            if model.curveTargetActive { return curveTargetInput }
            return nil
        }()
        let activeTargetPoint = model.hslTargetActive ? model.hslTargetPoint : (model.curveTargetActive ? model.curveTargetPoint : nil)
        let localEditSourceSize = model.effectiveInspectionSourceSize
        let localEditOverlayActive = model.result?.storageIdentity === frame.storageIdentity &&
            model.geometryDraft == nil &&
            model.pendingGeometryPresentation == nil &&
            !model.settings.isHDREditing &&
            model.adjustmentSheet == nil &&
            activeTargetInput == nil &&
            !model.inspection.pinModeEnabled &&
            model.showsLocalEditCanvas &&
            localEditSourceSize != nil
        let localOverlayBuilder = localEditOverlayActive
            ? makeLocalEditOverlayBuilder(sourceSize: localEditSourceSize ?? CGSize(width: frame.pixelWidth, height: frame.pixelHeight))
            : nil
        let isResultFrame = model.result?.storageIdentity === frame.storageIdentity
        let isActiveResultPane = isResultFrame && !wipe && !viewing.holdingBefore
        let showsResultDetailTiles = Self.shouldShowResultDetailTiles(
            geometryDraftActive: model.geometryDraft != nil,
            isResultFrame: isResultFrame,
            holdingBefore: viewing.holdingBefore
        )
        return PhotoCanvas(frame: frame, viewport: $viewport, sourceWidth: frame.nativeWidth ?? (isResultFrame ? model.result?.nativeWidth : nil) ?? frame.pixelWidth,
                    clipping: showMask && !anyTargetActive, margins: viewing.margins, beforeFrame: wipe ? (wipeFrame ?? model.neutral) : nil,
                    split: wipe ? $viewing.split : nil,
                    comparisonLabel: (viewing.enabled && model.canComparePreview) || viewing.holdingBefore ? title : nil,
                    activeComparisonLabel: activeTitle,
                    comparisonActionTitle: referenceBorrowAction != nil ? L10n.text("借用调整…") : nil,
                    comparisonAction: referenceBorrowAction,
                    comparisonActionDisabled: isReferenceBorrowDisabled,
                    comparisonActionIdentifier: "pinejay.reference.borrow",
                    hslTarget: activeTargetInput,
                    hslTargetPoint: activeTargetPoint,
                    canHold: canHoldBefore, spacePanActive: spacePanHeld,
                    onHold: { viewing.hold($0, allowed: canHoldBefore) },
                    onSingleClickPoint: { point in
                        if model.geometryDraft == nil { toggleActualPixels(at: point) }
                    },
                    onDoubleClick: {
                        if model.geometryDraft == nil { toggleActualPixels() }
                    }, onDoubleClickPoint: { point in
                        if model.geometryDraft == nil { toggleActualPixels(at: point) }
                    },
                    onSpacePanActivity: { spaceDidDrag = true },
                    contextMenuProvider: { point in buildCanvasContextMenu(at: point) },
                    sourceHeight: frame.nativeHeight ?? (isResultFrame ? model.result?.nativeHeight : nil),
                    onActualToFitRatioChange: { actualToFitRatio = $0 },
                    cropSettings: model.geometryDraftPreviewReady ? model.geometryDraft?.geometry : nil,
                    pendingGeometry: model.geometryDraft == nil ? model.pendingGeometryPresentation : nil,
                    cropAspectRatio: model.cropAspectRatio, cropGrid: model.cropGridEnabled,
                    onCropChange: model.geometryCropInputEnabled ? { geometry in model.updateGeometryDraft { $0 = geometry } } : nil,
                    onCropEditingChanged: model.geometryCropInputEnabled ? model.setGeometryCropInteracting : nil,
                    prepareCropInteraction: { before in
                        ParameterValueField.commitPendingInputs() && model.geometryDraftSettings == before
                    }, hdrDisplay: hdrDisplay,
                    inspectionOverlay: model.geometryDraft == nil ? model.inspection.overlay : .none,
                    inspectionAnchors: model.inspectionMarkerPoints(),
                    inspectionPinMode: model.geometryDraft == nil && model.inspection.pinModeEnabled,
                    focusPointProjection: isActiveResultPane ? model.activeFocusPointProjection() : nil,
                    onInspectionHover: { point in model.updateInspectionHover(point) },
                    onInspectionPin: { point in _ = model.pinInspectionAnchor(atOutputPoint: point) },
                    onInspectionAnchorTap: { index, optionClick in model.handleInspectionAnchorCanvasTap(index: index, optionClick: optionClick) },
                    sharpenMaskOverlay: (model.geometryDraft == nil && isResultFrame && !viewing.holdingBefore) ? (model.captureSharpeningMaskPreviewImage ?? model.sharpenMaskOverlay) : nil,
                    detailTiles: showsResultDetailTiles ? model.detailTiles : [],
                    onDetailRequest: showsResultDetailTiles ? { model.updateDetailRequest($0) } : nil,
                    maskOverlayImage: model.localEditMode == .localMasks && !localEditOverlayActive && model.result?.storageIdentity === frame.storageIdentity && model.geometryDraft == nil && !model.settings.isHDREditing && model.maskOverlayEnabled ? model.maskOverlayImage : nil,
                    localEditOverlay: localOverlayBuilder)
            .accessibilityElement(children: .contain).accessibilityLabel(title)
            .accessibilityActions {
                if canHoldBefore {
                    Button(L10n.text(viewing.holdingBefore ? "返回调整后" : "查看调整前")) {
                        viewing.hold(!viewing.holdingBefore, allowed: canHoldBefore)
                    }
                }
            }
    }

    static func shouldShowResultDetailTiles(
        geometryDraftActive: Bool,
        isResultFrame: Bool,
        holdingBefore: Bool
    ) -> Bool {
        !geometryDraftActive && isResultFrame && !holdingBefore
    }

    func exitHSLTarget() {
        model.cancelHSLTarget(); model.hslTargetEnabled = false
    }

    private func makeLocalEditOverlayBuilder(sourceSize: CGSize) -> (CGRect, @escaping (CGSize) -> Void, @escaping () -> Void, @escaping (CGFloat, CGPoint) -> Void, @escaping (CGSize) -> Void) -> AnyView {
        let model = model
        let spaceActive = spacePanHeld
        return { rect, onPan, onPanEnd, onMagnify, onScrollPan in
            AnyView(MaskCanvasOverlay(
                model: model,
                imageRect: rect,
                sourceSize: sourceSize,
                geometry: model.settings.geometrySettings,
                spacePanActive: spaceActive,
                onPan: onPan,
                onPanEnd: onPanEnd,
                onSpacePanActivity: { spaceDidDrag = true },
                onMagnify: onMagnify,
                onScrollPan: onScrollPan,
                onHover: { point in model.updateInspectionHover(point) },
                contextMenuProvider: { point in buildCanvasContextMenu(at: point) }
            ))
        }
    }

    func exitCurveTarget() {
        model.cancelCurveTarget(); model.curveTargetEnabled = false
    }

    func exitWBProbe() {
        model.cancelWBProbe(); model.wbEyedropperEnabled = false
    }

    func exitPointColorEyedropper() {
        model.cancelPointColorEyedropper()
    }

    private func buildCanvasContextMenu(at normalizedPoint: CGPoint?) -> NSMenu? {
        guard showsPhotoWorkspace, model.result != nil, !model.exporting, model.geometryDraft == nil else { return nil }
        let menu = NSMenu()
        menu.autoenablesItems = false
        let zoomed = viewport.isZoomed(fitRatio: actualToFitRatio)
        let is100 = viewport.pixelMode && abs(viewport.magnification - 1) < 0.001
        let isFit = !viewport.pixelMode && abs(viewport.magnification - 1) <= 0.005
        let canZoomOut = zoomed || (viewport.pixelMode && viewport.magnification > 1.005)

        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("适合窗口"),
            state: isFit ? .on : .off
        ) { fit() })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("实际像素 · 100%"),
            state: is100 ? .on : .off
        ) { actualPixels(at: normalizedPoint) })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("放大")
        ) { zoom(1.25, anchor: normalizedPoint) })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("缩小"),
            enabled: canZoomOut
        ) { zoom(1 / 1.25) })

        menu.addItem(.separator())

        let canCompare = model.canComparePreview && model.neutral != nil
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("并排"),
            state: (viewing.enabled && viewing.preferredMode == .sideBySide) ? .on : .off,
            enabled: canCompare
        ) {
            if viewing.enabled && viewing.preferredMode == .sideBySide { viewing.close() }
            else { viewing.select(.sideBySide) }
        })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("分割线"),
            state: (viewing.enabled && viewing.preferredMode == .wipe) ? .on : .off,
            enabled: canCompare
        ) {
            if viewing.enabled && viewing.preferredMode == .wipe { viewing.close() }
            else { viewing.select(.wipe) }
        })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("显示裁切提示"),
            state: clipping ? .on : .off
        ) { clipping.toggle() })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("照片信息"),
            state: infoMode != .hidden ? .on : .off,
            enabled: model.file != nil
        ) { infoMode = infoMode.next })

        menu.addItem(.separator())

        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("撤销"),
            enabled: model.canUndoStep
        ) { model.undoStep() })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("重做"),
            enabled: model.canRedoAdjustment
        ) { model.redoAdjustment() })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("自动调整曝光"),
            enabled: model.canAutoExposure
        ) { model.autoExposure() })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("复制调整…"),
            enabled: model.file != nil && !model.missingFilm && !model.missingMasterRecipe
        ) { model.requestAdjustmentSheet(.copy) })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("粘贴调整…"),
            enabled: model.adjustmentClipboard != nil
        ) { model.requestAdjustmentSheet(.paste) })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("重置全部调整…"),
            enabled: model.canResetAllAdjustments
        ) { model.requestAdjustmentReset(.all) })

        menu.addItem(.separator())

        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("裁切")
        ) { _ = toggleCropShortcut() })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("白平衡吸管"),
            state: model.wbProbeActive ? .on : .off
        ) { _ = toggleWBProbeShortcut() })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("局部蒙版"),
            state: model.localEditMode == .localMasks ? .on : .off,
            enabled: !model.settings.isHDREditing
        ) {
            if model.localEditMode == .localMasks {
                model.selectLocalEditMode(.none, restoreExpansion: true, keepCategoryOpen: false)
            } else {
                _ = activateLocalMaskShortcut(kind: .brush)
            }
        })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("污点修复"),
            state: model.localEditMode == .spotHeal ? .on : .off,
            enabled: !model.settings.isHDREditing
        ) { _ = toggleSpotHealShortcut() })

        menu.addItem(.separator())

        let primaryFormat = FileMenuCommands.primaryExportFormat(isHDREditing: model.settings.isHDREditing)
        let exportTitle = primaryFormat == .hdrJPEG ? L10n.text("导出 HDR JPEG…") : L10n.text("导出 JPEG…")
        menu.addItem(MacContextMenuActionItem(
            title: exportTitle,
            enabled: model.canExport
        ) { model.export(format: primaryFormat) })
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("使用当前调整批量导出…"),
            enabled: model.canExport
        ) {
            if model.prepareBatch() { openWindow(id: "batch-export") }
        })
        if model.activeRemotePhoto == nil {
            menu.addItem(MacContextMenuActionItem(
                title: L10n.text("在 Finder 中打开"),
                enabled: model.file != nil
            ) {
                if let file = model.file {
                    NSWorkspace.shared.activateFileViewerSelecting([file])
                }
            })
        }
        return menu
    }
}

private struct WBProbeCanvasControls: View {
    let onExit: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            ViewThatFits(in: .horizontal) {
                HStack(spacing: 12) { title; exitButton }
                VStack(alignment: .leading, spacing: 4) { title; exitButton }
            }
            Text(L10n.text("点击照片中的中性灰区域取样，按 Esc 退出。"))
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
        .padding(10).frame(maxWidth: 560, alignment: .leading)
        .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 8))
        .accessibilityElement(children: .contain).accessibilityIdentifier("wb.eyedropper.canvas")
    }

    private var title: some View {
        Label(L10n.text("白平衡吸管"), systemImage: "eyedropper")
            .font(.callout.weight(.semibold)).fixedSize(horizontal: false, vertical: true)
    }

    private var exitButton: some View {
        Button(L10n.text("退出白平衡吸管"), action: onExit)
            .buttonStyle(.bordered)
            .accessibilityIdentifier("wb.eyedropper.exit")
    }
}

private struct PointColorEyedropperCanvasControls: View {
    let onExit: () -> Void

    var body: some View {
        HStack(spacing: 12) {
            Label(L10n.text("吸管取样"), systemImage: "eyedropper")
                .font(.callout.weight(.semibold))
            Button(L10n.text("取消"), action: onExit)
                .buttonStyle(.bordered)
                .accessibilityIdentifier("pointColor.eyedropper.exit")
        }
        .padding(10)
        .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 8))
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pointColor.eyedropper.canvas")
    }
}
