import RawLabKit
import RawLabNative
import SwiftUI
import AppKit

struct EditorView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    private let viewCommands: MacViewCommandState?
    @Environment(\.openWindow) private var openWindow
    @StateObject private var library = PhotoLibrary()
    @StateObject private var photoPreviews: MacEditedPhotoPreviews

    init(model: EditorModel, viewCommands: MacViewCommandState? = nil) {
        self.model = model
        self.viewCommands = viewCommands
        _photoPreviews = StateObject(wrappedValue: MacEditedPhotoPreviews(
            editDirectory: model.editDirectory,
            cacheDirectory: model.editedThumbnailCacheDirectory,
            aiModelAccessTracker: model.aiModelAccessTracker
        ))
    }
    @StateObject private var browser = MacWorkspaceBrowserState()
    @AppStorage("workspace.files.width") private var savedLibraryWidth = Double(MacWorkspaceLayout.defaultLibraryWidth)
    @AppStorage("workspace.adjustments.width") private var savedInspectorWidth = Double(MacWorkspaceLayout.defaultInspectorWidth)
    @AppStorage(MacViewingState.defaultMarginsPreferenceKey) private var savedPhotoMargins = false
    @State private var libraryResizeWidth: CGFloat?
    @State private var inspectorResizeWidth: CGFloat?
    @State private var viewing = MacViewingState()
    @Environment(\.displayScale) private var displayScale
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var clipping = false
    @State private var histogramExpanded = true
    @State private var workspaceLayout = MacWorkspaceLayout()
    @State private var windowWidth: CGFloat = 1320
    @State private var showsProcessingSettings = false
    @State private var showsHistogram = false
    @State private var showsSnapshots = false
    @State private var viewport = PhotoViewport()
    @State private var actualToFitRatio: CGFloat = 1
    @State private var spacePanHeld = false
    @State private var spaceDidDrag = false
    @State private var dropTarget = false
    @State private var resetVersion = 0
    @State private var infoMode = PhotoInfoMode.hidden
    @State private var photoInformation: PhotoInformation?
    @State private var geometryViewState: GeometryViewState?
    @State private var queuedQuickPreset: (preset: AdjustmentPreset, source: UUID)?
    @State private var hdrDisplay=HDRDisplayState()
    private struct GeometryViewState {
        let file: URL?
        let viewport: PhotoViewport
        let fullResolution: Bool
    }
    private var showFiles: Bool { workspaceLayout.libraryPresentation(width: windowWidth) != .hidden }
    private var showInspector: Bool { workspaceLayout.showsInspector(hasPhoto: model.file != nil) }
    private var showsPhotoWorkspace: Bool { workspaceLayout.mode != .selection }

    private var editorContent: some View {
        GeometryReader { geometry in
            let width = geometry.size.width
            let filePane = workspaceLayout.libraryPresentation(width: width)
            let filesWidth = MacWorkspaceLayout.libraryWidth(libraryResizeWidth ?? CGFloat(savedLibraryWidth))
            let toolsWidth = MacWorkspaceLayout.inspectorWidth(inspectorResizeWidth ?? CGFloat(savedInspectorWidth), windowWidth: width)
            VStack(spacing: 0) {
                HStack(spacing: 0) {
                    if filePane == .pinned {
                        fileBrowser.frame(width: filesWidth)
                        MacWorkspaceDivider(width: filesWidth, limits: MacWorkspaceLayout.libraryRange, leading: true) { value, finished in
                            libraryResizeWidth = finished ? nil : value
                            if finished { savedLibraryWidth = Double(value) }
                        }
                    }
                    centerPane.frame(maxWidth: .infinity, maxHeight: .infinity)
                    if showInspector {
                        if MacWorkspaceLayout.isCompact(width) { Divider() }
                        else {
                            MacWorkspaceDivider(width: toolsWidth, limits: MacWorkspaceLayout.inspectorRange, leading: false) { value, finished in
                                inspectorResizeWidth = finished ? nil : value
                                if finished { savedInspectorWidth = Double(value) }
                            }
                        }
                    }
                    if model.file != nil {
                        adjustmentInspector.frame(width: toolsWidth)
                            .frame(width: showInspector ? toolsWidth : 0, alignment: .leading)
                            .clipped().opacity(showInspector ? 1 : 0)
                            .allowsHitTesting(showInspector).accessibilityHidden(!showInspector)
                    }
                }
                .overlay(alignment: .leading) {
                    if filePane == .drawer {
                        fileBrowser.frame(width: MacWorkspaceLayout.drawerWidth)
                            .overlay(alignment: .trailing) { Divider() }
                            .shadow(color: .black.opacity(0.35), radius: 12, x: 4)
                            .accessibilityIdentifier("workspace.library.drawer")
                    }
                }
                Divider()
                statusBar
            }
            .onChange(of: width, initial: true) { old, new in
                workspaceLayout.windowResized(from: old, to: new)
                windowWidth = new
            }
        }
        .frame(minWidth: 950, minHeight: 620)
        .preferredColorScheme(.dark)
        .onChange(of: clipping, initial: true) { _, enabled in
            model.setClippingOverlayEnabled(enabled)
        }
        .onChange(of: savedPhotoMargins, initial: true) { _, margins in
            if viewing.margins != margins {
                viewing.margins = margins
            }
        }
        .onChange(of: viewing.margins) { _, margins in
            if savedPhotoMargins != margins {
                savedPhotoMargins = margins
            }
        }
    }

    private var fileBrowser: some View {
        let canCopy = model.file != nil && !model.exporting && !model.missingFilm && !model.missingMasterRecipe
        let canPaste = model.adjustmentClipboard != nil && !model.exporting
        let canAdd = !model.exporting && !model.importing
        return MacWorkspaceLibrary(library: library, navigation: browser, selected: model.file,
            foldersOnly: workspaceLayout.mode == .selection, open: openWorkspacePhoto,
            canApplySettings: model.canApplySettings, applySettings: model.confirmApplySettings,
            canCopySettings: canCopy, copySettings: { model.requestAdjustmentSheet(.copy) },
            canPasteSettings: canPaste, pasteSettings: { model.requestPasteAdjustments(to: $0) },
            canAddToCollection: canAdd, addToCollection: addToCollection)
            .disabled(model.exporting)
    }

    @ViewBuilder private var centerPane: some View {
        if workspaceLayout.mode == .selection {
            let canCopy = model.file != nil && !model.exporting && !model.missingFilm && !model.missingMasterRecipe
            let canPaste = model.adjustmentClipboard != nil && !model.exporting
            MacWorkspaceSelection(library: library, navigation: browser, selected: model.file,
                open: openWorkspacePhoto, canAdd: !model.exporting && !model.importing, onAdd: addToCollection,
                showTree: { if !showFiles { workspaceLayout.toggleLibrary(width: windowWidth) } },
                canApplySettings: model.canApplySettings,
                applySettingsToTargets: { model.confirmApplySettings(to: $0) },
                canCopySettings: canCopy, copySettings: { model.requestAdjustmentSheet(.copy) },
                canPasteSettings: canPaste, pasteSettings: { model.requestPasteAdjustments(to: $0) })
                .disabled(model.exporting)
        } else {
            photoPane
        }
    }

    private var photoPane: some View {
        workspace.frame(maxWidth: .infinity, maxHeight: .infinity)
            .background(Color(nsColor: NSColor(white: 0.12, alpha: 1)))
            .overlay(alignment: .topLeading) {
                if infoMode != .hidden, let photoInformation {
                    VStack(alignment: .leading, spacing: 4) {
                        ForEach(Array(photoInformation.lines(for: infoMode).enumerated()), id: \.offset) { index, line in
                            Text(line).font(.system(size: index == 0 ? 14 : 12, weight: index == 0 ? .semibold : .regular))
                                .lineLimit(2).truncationMode(.middle)
                        }
                    }.foregroundStyle(.white).shadow(color: .black, radius: 2, y: 1)
                        .padding(10).background(.black.opacity(0.65), in: RoundedRectangle(cornerRadius: 4))
                        .frame(maxWidth: 360, alignment: .leading).padding(10)
                        .allowsHitTesting(false).accessibilityElement(children: .combine)
                }
            }
            .overlay(alignment: .top) {
                VStack(spacing: 8) {
                    if model.busy || model.importing {
                        if reduceMotion { Rectangle().fill(.yellow).frame(height: 2) }
                        else { ProgressView().progressViewStyle(.linear).frame(height: 2).clipped() }
                    }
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
                }
            }
            .overlay(alignment: .topTrailing) {
                if model.result != nil && model.geometryDraft == nil {
                    MacInspectionOverlayChip(model: model)
                        .padding(10)
                }
            }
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
                    if model.previewOutdated && (model.lookDegradationNotice == nil || model.error != nil) {
                        HStack(spacing: 8) {
                            Label(L10n.text("预览未更新"), systemImage: "exclamationmark.triangle")
                            Button(L10n.text("重试"), action: model.schedule)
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
                    // 单文件沿用显影入口，让不支持或损坏的文件显示原有错误。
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
            .accessibilityValue(model.busy ? L10n.text("正在显影…") : model.previewOutdated ? L10n.text("预览未更新") : L10n.text("预览已更新"))
    }

    private var observedPreviewEditor: some View {
        editorContent
        .environmentObject(photoPreviews)
        .onChange(of: model.films, initial: true) { _, films in
            guard photoPreviews.films != films else { return }
            photoPreviews.films = films
            photoPreviews.refresh()
        }
        .onChange(of: model.busy || model.importing || model.exporting || model.aiState.isRunning, initial: true) { _, busy in photoPreviews.isEditorBusy = busy }
        .onChange(of: photoPreviews.isRunningAIThumbnail || photoPreviews.aiPreparationProgress != nil, initial: true) { _, active in model.previewThumbnailAIRunning = active }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in photoPreviews.refresh() }
        .onChange(of: model.completedEditPreview.map { ObjectIdentifier($0.image) }) { _, _ in
            guard let preview = model.completedEditPreview else { return }
            photoPreviews.accept(record: preview.record, image: preview.image)
        }
        .onChange(of: model.sourceRevision) { _, _ in
            queuedQuickPreset = nil
            viewing.sourceChanged()
            fit()
            workspaceLayout.photoOpened()
        }
        .onChange(of: model.referenceSource) { _, next in
            if next == nil && viewing.compareSource.isReference {
                viewing.close()
            }
        }
        .onChange(of: viewing.enabled) { _, enabled in
            if !enabled && model.referenceSource != nil {
                model.clearReferenceView(evictCache: true)
            }
        }
        .onChange(of: library.roots.map(\.id), initial: true) { _, _ in
            browser.reconcile(with: library)
        }
        .onChange(of: model.batchSelection.current) { _, current in
            if current != nil { workspaceLayout.photoOpened() }
        }
        .onChange(of: model.hslTargetEnabled) { _, _ in viewing.hold(false, allowed: false) }
        .onChange(of: model.curveTargetEnabled) { _, _ in viewing.hold(false, allowed: false) }
        .onChange(of: model.wbEyedropperEnabled) { _, _ in viewing.hold(false, allowed: false) }
        .onChange(of: model.pointColorEyedropperEnabled) { _, _ in viewing.hold(false, allowed: false) }
        .onChange(of: model.maskRangeEyedropperEnabled) { _, _ in viewing.hold(false, allowed: false) }
    }

    private var observedEditor: some View {
        observedPreviewEditor
        .onChange(of: model.quickPresetsVisible) { _, visible in
            if visible { workspaceLayout.setMode(.editing); workspaceLayout.showInspector() }
        }
        .onChange(of: model.geometryDraft != nil, initial: true) { _, editing in geometryEditingChanged(editing) }
        .onChange(of: viewport.pixelMode) { _, pixel in
            if model.geometryDraft == nil && model.fullResolution != pixel {
                model.fullResolution = pixel
            }
        }
        .onChange(of: model.busy) { _, _ in model.resumeResetToolIfReady() }
        .onChange(of: model.pendingGeometryPresentation) { _, _ in model.resumeResetToolIfReady() }
        .onChange(of: model.settings.geometrySettings) { _, _ in viewport.focus = CGPoint(x: 0.5, y: 0.5) }
        .task(id: model.sourceRevision) {
            await loadPhotoInformation()
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.willTerminateNotification)) { _ in
            cleanupAndSaveBeforeBackgroundOrTermination()
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.willResignActiveNotification)) { _ in
            cleanupAndSaveBeforeBackgroundOrTermination()
        }
        .onDisappear {
            InspectionSamplerCache.shared.clear()
            InspectionOverlayRenderer.shared.clear()
            model.clearMaskOverlayCache()
            model.clearReferenceView(evictCache: true)
        }
        .onChange(of: currentViewCommandSnapshot, initial: true) { _, _ in
            syncViewCommands()
        }
        .toolbar {
            if #available(macOS 26.0, *) {
                editorToolbar.sharedBackgroundVisibility(.hidden)
            } else {
                editorToolbar
            }
        }
    }

    private var presentedEditor: some View {
        observedEditor
        .sheet(item: adjustmentSheetBinding, onDismiss: applyQueuedQuickPreset) { kind in
            if kind == .presets { AdjustmentPresetView(model: model, startSaving: model.adjustmentSheetStartsPresetSave) { preset in
                queuedQuickPreset = (preset, model.sourceRevision); model.adjustmentSheet = nil
            } }
            else { AdjustmentTransferView(model: model, kind: kind, preset: model.adjustmentSheetPreset) }
        }
        .onExitCommand {
            exitHSLTarget(); exitCurveTarget(); exitWBProbe(); exitPointColorEyedropper()
            model.cancelMaskRangeEyedropper()
            if model.isMaskBrushStrokeActive {
                model.cancelMaskBrushStroke()
            } else {
                model.endMaskBrushStroke()
            }
            model.endSpotHealGesture()
            model.cancelAdjustmentInteraction()
        }
        .background(MacViewingKeyboard(
            canHold: canHoldBefore,
            canSpacePan: showsPhotoWorkspace && model.result != nil && model.geometryDraft == nil && !showsProcessingSettings && !showsHistogram && !showsSnapshots,
            onHold: { viewing.hold($0, allowed: canHoldBefore) },
            onSpaceHoldChanged: { held, cancelled in
                if held {
                    spacePanHeld = true
                    spaceDidDrag = false
                    viewing.hold(false, allowed: false)
                } else {
                    let didDrag = spaceDidDrag
                    spacePanHeld = false
                    spaceDidDrag = false
                    if !cancelled && !didDrag && showsPhotoWorkspace && model.result != nil && model.geometryDraft == nil {
                        toggleActualPixels(at: model.inspection.liveOutputPoint)
                    }
                }
            },
            onInformation: { if showsPhotoWorkspace { infoMode = infoMode.next } },
            onToggleGray50: {
                if showsPhotoWorkspace && model.result != nil && model.geometryDraft == nil {
                    model.inspection.toggleNeutralGray50()
                }
            },
            onZoomIn: {
                guard model.adjustmentSheet == nil,
                      !model.geometryDraftDeparturePending,
                      model.resetConfirmation == nil,
                      model.resetBlockedMessage == nil,
                      model.lookImportReport == nil,
                      !showsProcessingSettings,
                      !showsHistogram,
                      !showsSnapshots,
                      model.result != nil,
                      model.geometryDraft == nil,
                      showsPhotoWorkspace else { return false }
                zoom(1.25)
                return true
            },
            onCommandKeyDown: handleCommandShortcut,
            onEscape: {
                if showsSnapshots { showsSnapshots = false; return true }
                if workspaceLayout.dismissDrawer() { return true }
                if model.quickPresetsVisible { model.closeQuickPresets(); return true }
                if model.isMaskBrushStrokeActive {
                    model.cancelMaskBrushStroke()
                    return true
                }
                if model.maskRangeEyedropperActive {
                    model.cancelMaskRangeEyedropper()
                    return true
                }
                if model.hslTargetActive || model.curveTargetActive || model.wbProbeActive || model.pointColorEyedropperActive {
                    exitHSLTarget(); exitCurveTarget(); exitWBProbe(); exitPointColorEyedropper()
                    model.cancelAdjustmentInteraction()
                    return true
                }
                if model.geometryDraft != nil {
                    model.requestLeavingGeometryDraft { model.cancelGeometryDraft() }
                    return true
                }
                if model.inspection.handleEscape() { return true }
                if workspaceLayout.dismissTransient() { return true }
                if viewing.enabled {
                    viewing.close()
                    model.clearReferenceView(evictCache: true)
                    return true
                }
                return false
            },
            onKeyDown: handleEditorShortcut).frame(width: 0, height: 0))
        .background(MacGeometryWindowGuard(
            model: model,
            onWillClose: { [weak model = self.model] in
                model?.clearReferenceView(evictCache: true)
            },
            onWindowChange: { window in
                viewCommands?.attachEditorWindow(window)
            }
        ).frame(width: 0, height: 0))
        .sheet(isPresented: Binding(get: { model.geometryDraftDeparturePending && model.adjustmentSheet != .presets }, set: { _ in })) {
            MacGeometryDeparturePrompt(model: model)
        }
        .alert(resetConfirmationTitle, isPresented: Binding(get: { model.resetConfirmation != nil }, set: { if !$0 && model.resetConfirmation != nil { model.finishAdjustmentReset(confirm: false) } })) {
            Button(L10n.text("取消"), role: .cancel) { model.finishAdjustmentReset(confirm: false) }
            Button(L10n.text("重置"), role: .destructive) { model.finishAdjustmentReset(confirm: true); resetVersion += 1 }
        } message: { Text(resetConfirmationMessage) }
        .alert(L10n.text("无法重置调整"), isPresented: Binding(get: { model.resetBlockedMessage != nil }, set: { if !$0 { model.resetBlockedMessage = nil } })) {
            Button(L10n.text("关闭"), role: .cancel) { model.resetBlockedMessage = nil }
        } message: { Text(model.resetBlockedMessage ?? "") }
    }

    var body: some View {
        let _ = localizationLocale
        presentedEditor
        .onAppear(perform: openCommandLineSample)
        .alert(L10n.text("操作失败"), isPresented: Binding(
            get: { model.result != nil && model.error != nil && model.lookImportReport == nil },
            set: { if !$0 { model.error = nil } }
        )) { Button(L10n.text("关闭"), role: .cancel) { model.error = nil } }
        message: { Text(model.error ?? "") }
        .alert(L10n.text("需要 RawLab Analog Pro 授权"), isPresented: Binding(
            get: { model.analogLicensePromptMessage != nil },
            set: { if !$0 { model.analogLicensePromptMessage = nil } }
        )) {
            Button(L10n.text("输入离线授权码…")) {
                model.analogLicensePromptMessage = nil
                model.showingAnalogLicenseSheet = true
            }
            Button(L10n.text("取消"), role: .cancel) {
                model.analogLicensePromptMessage = nil
            }
        } message: {
            Text(model.analogLicensePromptMessage ?? "")
        }
        .sheet(isPresented: $model.showingAnalogLicenseSheet) {
            MacAnalogLicenseSheet(model: model)
        }
        .sheet(isPresented: Binding(
            get: { model.lookImportReport != nil },
            set: { if !$0 { model.lookImportReport = nil } }
        )) {
            VStack(alignment: .leading, spacing: 16) {
                Text(L10n.text("导入结果")).font(.headline)
                ScrollView {
                    Text(model.lookImportReport ?? "").font(.callout).textSelection(.enabled)
                        .frame(maxWidth: .infinity, alignment: .leading)
                }
                HStack {
                    Spacer()
                    Button(L10n.text("关闭")) { model.lookImportReport = nil }.keyboardShortcut(.defaultAction)
                }
            }.padding(24).frame(width: 520, height: 380)
        }
    }

    private var adjustmentSheetBinding: Binding<AdjustmentSheetKind?> {
        Binding(get: { model.adjustmentSheetInCollection ? nil : model.adjustmentSheet },
                set: { model.adjustmentSheet = $0 })
    }

    private func applyQueuedQuickPreset() {
        guard let queued = queuedQuickPreset else { return }
        queuedQuickPreset = nil
        guard queued.source == model.sourceRevision else { return }
        model.showQuickPresets(); model.applyPresetToCurrentPhoto(queued.preset)
    }

    private func openCommandLineSample() {
        let args = CommandLine.arguments
        if let index = args.firstIndex(of: "--sample"), args.indices.contains(index + 1) {
            model.open(URL(fileURLWithPath: args[index + 1]))
        }
    }

    private var activeLookName: String { model.activeLookName }

    private var adjustmentInspector: some View {
        VStack(spacing: 0) {
            HStack(spacing: 9) {
                Text(L10n.text("调整栏")).font(.system(size: 13, weight: .semibold))
                Spacer(minLength: 6)
                Button {
                    showsSnapshots.toggle()
                } label: {
                    Image(systemName: "photo.stack")
                        .activeTint(showsSnapshots || !model.quarantinedEditSnapshots.isEmpty)
                }
                .buttonStyle(.borderless)
                .help(L10n.text("调色快照"))
                .accessibilityLabel(L10n.text("调色快照"))
                .accessibilityIdentifier("snapshots.open")
                .disabled(model.file == nil || model.exporting || model.importing)
                .popover(isPresented: $showsSnapshots) {
                    SnapshotLibraryPopover(model: model) { snapshot in
                        compareSnapshotInReferenceView(snapshot)
                    }
                }
                resetMenu
                Button(action: toggleInspector) { Image(systemName: "sidebar.right") }
                    .buttonStyle(.borderless).help(L10n.text("收起调整栏"))
                    .accessibilityLabel(L10n.text("收起调整栏"))
            }.padding(.horizontal, 12).frame(minHeight: 34)
            Divider()
            histogram
            if model.geometryDraft == nil {
                Divider()
                MacInspectionHUD(model: model, showingBefore: viewing.holdingBefore, showingReference: isReferenceCompareActive)
            }
            Divider()
            AdjustmentDock(model: model, resetVersion: resetVersion)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .disabled(model.exporting || model.importing)
            if model.geometryDraft == nil {
                Divider()
                HStack(spacing: 8) {
                    Button(action: model.revealLooksGroup) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(L10n.text("当前外观")).foregroundStyle(.secondary)
                            Text(activeLookName).fontWeight(.medium).lineLimit(2).truncationMode(.middle)
                        }.font(.caption).frame(maxWidth: .infinity, alignment: .leading)
                            .contentShape(Rectangle())
                    }.buttonStyle(.plain)
                        .disabled(model.exporting || model.importing)
                        .help(activeLookName)
                        .accessibilityIdentifier("inspector.activeLook")
                    Button { showsProcessingSettings.toggle() } label: {
                        Label(L10n.text("照片处理设置"), systemImage: "slider.horizontal.3")
                            .labelStyle(.iconOnly)
                    }.help(L10n.text("照片处理设置")).accessibilityLabel(L10n.text("照片处理设置"))
                        .accessibilityIdentifier("processing.settings")
                        .popover(isPresented: $showsProcessingSettings) { processingSettings }
                }.controlSize(.small).padding(.horizontal, 12).padding(.vertical, 7)
            }
        }.background(Color(nsColor: .windowBackgroundColor))
            .accessibilityElement(children: .contain)
            .accessibilityLabel(L10n.text("调整栏")).accessibilityIdentifier("workspace.inspector")
    }

    private var isReferenceCompareActive: Bool {
        viewing.enabled && viewing.compareSource.isReference && model.canComparePreview && model.referenceSource != nil
    }

    @ViewBuilder
    private var histogram: some View {
        if isReferenceCompareActive {
            HStack(alignment: .top, spacing: 4) {
                WorkspaceHistogram(
                    frame: model.referenceFrame,
                    before: true,
                    clipping: .constant(false),
                    expanded: $histogramExpanded,
                    hdrDisplay: hdrDisplay,
                    collapsible: true,
                    clippingEnabled: false,
                    luminanceCursor: model.inspectionReferenceLuminanceCursor(),
                    sourceLabelOverride: L10n.text("参考"),
                    showClippingToggle: false,
                    compact: true,
                    accessibilityPrefix: "histogram.reference"
                )
                Divider()
                WorkspaceHistogram(
                    frame: model.result,
                    before: false,
                    clipping: $clipping,
                    expanded: $histogramExpanded,
                    hdrDisplay: hdrDisplay,
                    collapsible: true,
                    clippingEnabled: model.geometryDraft == nil,
                    luminanceCursor: model.inspectionLuminanceCursor(showingBefore: false),
                    sourceLabelOverride: L10n.text("当前"),
                    showClippingToggle: true,
                    compact: true,
                    accessibilityPrefix: "histogram"
                )
            }
        } else {
            WorkspaceHistogram(frame: viewing.holdingBefore ? model.neutral : model.result,
                before: viewing.holdingBefore, clipping: $clipping, expanded: $histogramExpanded,
                hdrDisplay: hdrDisplay, clippingEnabled: model.geometryDraft == nil,
                luminanceCursor: model.inspectionLuminanceCursor(showingBefore: viewing.holdingBefore))
        }
    }

    @ViewBuilder
    private var processingVersionAndDetailControls: some View {
        Picker(L10n.text("处理版本"), selection: $model.settings.processing) {
            Text(L10n.text("处理 v1（旧版）")).tag(ProcessingIdentity.legacy)
            Text(L10n.text("处理 v2")).tag(ProcessingIdentity.c5)
            Text(L10n.text("处理 v3")).tag(ProcessingIdentity.v3)
            Text(L10n.text("处理 v4")).tag(ProcessingIdentity.v4)
        }.id(localizationLocale.identifier).accessibilityIdentifier("processing.version")
            .disabled(model.geometryDraft != nil)
        if model.showsRawDetailToggle {
            Toggle(L10n.text("RAW 细节优化"), isOn: Binding(get: { model.settings.rawDetail }, set: model.setRawDetail))
                .disabled(!model.canToggleRawDetail)
                .accessibilityIdentifier("processing.rawDetail")
            Text(L10n.text(model.settings.activeAIDenoise ? "AI 降噪开启时不生效。" : "恢复镜头和传感器损失的细节，让焦内更清晰。"))
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("processing.rawDetail.caption")
        }
    }

    private var cameraInputProfileSelectionLabel: String {
        guard let ip = model.settings.inputProfile else {
            return L10n.text("内嵌矩阵")
        }
        switch ip.source {
        case .dngEmbedded:
            return String(format: L10n.text("DNG 内嵌：%@"), ip.displayName)
        case .dcpFile:
            return ip.displayName
        }
    }

    @ViewBuilder
    private var cameraInputProfileControls: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(L10n.text("相机输入配置"))
                Spacer(minLength: 8)
                Menu(cameraInputProfileSelectionLabel) {
                    Button(L10n.text("内嵌矩阵"), action: model.selectEmbeddedMatrixInputProfile)
                    if !model.dngEmbeddedProfiles.isEmpty {
                        Divider()
                        ForEach(model.dngEmbeddedProfiles) { entry in
                            Button(String(format: L10n.text("DNG 内嵌：%@"), entry.displayName)) {
                                model.selectDngEmbeddedInputProfile(index: entry.dngProfileIndex)
                            }
                        }
                    }
                    if !model.importedInputProfiles.isEmpty {
                        Divider()
                        ForEach(model.importedInputProfiles) { record in
                            Button(record.displayName) {
                                model.selectImportedInputProfile(record)
                            }
                        }
                    }
                    Divider()
                    Button(L10n.text("导入 DCP…"), action: model.importCameraInputProfilePanel)
                }
                .disabled(!model.canEditCameraInputProfile)
                .accessibilityIdentifier("processing.inputProfile.picker")
            }

            if model.inputProfileMissing {
                Text(L10n.text("相机输入配置缺失，当前已回退为内嵌矩阵，原编辑记录保持不变。"))
                    .font(.caption).foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("processing.inputProfile.missing")
                HStack(spacing: 8) {
                    Button(L10n.text("重新导入 DCP…"), action: model.importCameraInputProfilePanel)
                        .disabled(!model.canEditCameraInputProfile)
                    Button(L10n.text("改用内嵌矩阵"), action: model.selectEmbeddedMatrixInputProfile)
                        .disabled(!model.canEditCameraInputProfile)
                }
            } else if let ip = model.settings.inputProfile {
                Toggle(L10n.text("基础表（HueSatMap）"),
                       isOn: Binding(get: { ip.hueSatMap }, set: model.setInputProfileHueSatMap))
                    .disabled(!model.canEditCameraInputProfile)
                    .accessibilityIdentifier("processing.inputProfile.hueSatMap")
                Toggle(L10n.text("外观表（LookTable）"),
                       isOn: Binding(get: { ip.lookTable }, set: model.setInputProfileLookTable))
                    .disabled(!model.canEditCameraInputProfile)
                    .accessibilityIdentifier("processing.inputProfile.lookTable")
                Toggle(L10n.text("DCP 色调曲线"),
                       isOn: Binding(get: { ip.toneCurve }, set: model.setInputProfileToneCurve))
                    .disabled(!model.canEditCameraInputProfile)
                    .accessibilityIdentifier("processing.inputProfile.toneCurve")
                Text(L10n.text("开启后将与 RawLab 显示曲线叠加，观感更接近 Adobe。"))
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("processing.inputProfile.toneCurve.caption")
            }

            if let errorMessage = model.inputProfileError {
                Text(errorMessage)
                    .font(.caption).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("processing.inputProfile.error")
            }
        }
        .onAppear { model.refreshInputProfileOptions() }
        .onChange(of: model.sourceRevision) { _, _ in model.refreshInputProfileOptions() }
        .onChange(of: model.settings.inputProfile) { _, _ in model.refreshInputProfileStatus() }
    }

    private var processingSettings: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                Text(L10n.text("照片处理设置")).font(.headline)
                if model.sourceIsHDR || model.sourceSupportsCameraHDR {
                    Toggle(L10n.text("HDR 编辑"),isOn:Binding(get:{ model.settings.isHDREditing },set:model.setHDREditing))
                        .disabled(!model.canExport).accessibilityIdentifier("hdr.editMode")
                }
                if model.settings.isHDREditing {
                    HDRMonitoringControls(state:hdrDisplay)
                    if model.sourceIsBayerHDR, let hdr = model.settings.hdr {
                        HDRCameraDevelopmentControls(settings: hdr.cameraDevelopmentSettings,
                            supportsBayerDevelopment: model.rawHDRSource?.supportsBayerDevelopment == true,
                            apply: model.applyHDRCameraDevelopment,
                            onResourceRestored: { model.schedule(forceExact: true) })
                            .id(model.sourceRevision).disabled(!model.canApplyHDRCameraDevelopment)
                        processingVersionAndDetailControls
                    }
                } else {
                    Text(activeLookName)
                        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    processingVersionAndDetailControls
                    if model.showsCameraInputProfileControls {
                        cameraInputProfileControls
                    }
                    if let status = model.processingMigrationStatus {
                        Text(L10n.text(status)).font(.caption).foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                            .accessibilityIdentifier("processing.migration.status")
                    }
                    if model.processingMigrationReceipt?.status == .migrated {
                        Button(L10n.text("回到迁移前"), action: model.rollbackProcessingMigration)
                            .disabled(!model.canRollbackProcessingMigration)
                            .accessibilityIdentifier("processing.migration.rollback")
                    }
                    if RenderEngine.isX3fInput(model.file) {
                        Picker(L10n.text("X3F 显影"), selection: Binding(get: { model.settings.x3fMode }, set: model.selectX3fMode)) {
                            ForEach(X3fMode.allCases) { mode in
                                Text(mode.title).tag(mode).disabled(mode == .normal && !RenderEngine.x3fAvailable)
                            }
                        }.accessibilityIdentifier("x3f.mode").disabled(model.geometryDraft != nil)
                        Text(L10n.text(model.settings.x3fMode == .normal ?
                            "以文件保存的显影为基准，白平衡作相对调整。" : "保留旧版的特殊色彩。"))
                            .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    }
                    Picker(L10n.text("曝光基准"), selection: $model.settings.exposureMode) {
                        ForEach(ExposureMode.allCases) { Text($0.title).tag($0) }
                    }.id(localizationLocale.identifier)
                        .disabled(RenderEngine.isRasterInput(model.file) || model.geometryDraft != nil ||
                            (RenderEngine.isX3fInput(model.file) && model.settings.x3fMode == .normal))
                    Text(RenderEngine.isRasterInput(model.file) ? "-- EV" : model.result.map { String(format: "%+.2f EV", $0.baselineEV) } ?? "-- EV")
                        .font(.caption).monospacedDigit().foregroundStyle(.secondary).help(L10n.text("基础曝光偏移"))
                }
            }.padding(18)
        }
        .frame(width: 320)
        .frame(maxHeight: 520)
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
                                      wipe: true, wipeFrame: refFrame, activeTitle: L10n.text("当前编辑"))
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
                    Text(model.file?.lastPathComponent ?? L10n.text("照片")).font(.headline).lineLimit(1)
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

    private var statusBar: some View {
        HStack(spacing: 8) {
            Text(model.file?.lastPathComponent ?? L10n.text("未打开照片")).lineLimit(1).truncationMode(.middle)
                .help(model.file?.path ?? L10n.text("未打开照片"))
            Spacer(minLength: 8)
            if let failure = model.saveError {
                Button {
                    if model.geometryDraft != nil { _ = model.applyGeometryDraft() }
                    else { _ = model.saveEdits() }
                } label: { Label(L10n.text("调整未保存 · 重试"), systemImage: "exclamationmark.triangle") }
                    .buttonStyle(.plain).foregroundStyle(.yellow).help(failure)
            } else if !model.saveStatus.isEmpty {
                Label(model.saveStatus, systemImage: "checkmark").foregroundStyle(.secondary)
            }
            if model.batch?.job.interrupted == true {
                Button(L10n.text("继续上次批量任务")) { openWindow(id: "batch-export") }
            }
            if model.busy || model.exporting {
                ProgressView().controlSize(.mini)
                Text(model.exporting ? L10n.text("正在导出…") : L10n.text("正在显影…"))
            } else {
                if model.detailLoading {
                    ProgressView().controlSize(.mini)
                }
                Text(model.status).foregroundStyle(.secondary).lineLimit(1).truncationMode(.middle)
            }
        }.font(.system(size: 11)).padding(.horizontal, 12).frame(height: 30).background(.bar)
    }

    @ToolbarContentBuilder private var editorToolbar: some ToolbarContent {
        ToolbarItemGroup(placement: .navigation) {
            Button { workspaceLayout.toggleLibrary(width: windowWidth) } label: { Image(systemName: "sidebar.left").activeTint(showFiles) }
                .help(L10n.text("显示或收起文件树")).accessibilityLabel(L10n.text("文件树"))
                .accessibilityValue(showFiles ? L10n.text("已展开") : L10n.text("已收起"))
                .accessibilityIdentifier("workspace.library.toggle").disabled(workspaceLayout.mode == .preview)
            Button(action: model.openPanel) { Image(systemName: "folder") }
                .help(L10n.text("打开照片")).accessibilityLabel(L10n.text("打开照片")).disabled(model.exporting)
        }
        ToolbarItem(placement: .principal) {
            HStack(spacing: 2) {
                ForEach(MacWorkspaceMode.allCases, id: \.self) { mode in workspaceModeButton(mode) }
            }
                .accessibilityElement(children: .contain).accessibilityLabel(L10n.text("工作区"))
        }
        ToolbarItemGroup {
            Menu {
                Button(L10n.text("复制调整…")) { model.requestAdjustmentSheet(.copy) }
                    .disabled(model.file == nil || model.missingFilm || model.missingMasterRecipe)
                Button(L10n.text("粘贴调整…")) { model.requestAdjustmentSheet(.paste) }.disabled(model.adjustmentClipboard == nil)
                Divider()
                Button(L10n.text("导入调整参数 JSON…")) { model.importAdjustmentTransferPanel() }
                    .disabled(!model.canImportAdjustmentTransfer)
                Button(L10n.text("导出调整参数 JSON…")) { model.exportAdjustmentTransferPanel() }
                    .disabled(!model.canExportAdjustmentTransfer || model.missingFilm || model.missingMasterRecipe)
                Divider()
                Button(L10n.text("撤销"), action: model.undoAdjustment).disabled(!model.canUndoAdjustment)
                Button(L10n.text("重做"), action: model.redoAdjustment).disabled(!model.canRedoAdjustment)
                Button(L10n.text("本次会话历史…")) { model.requestAdjustmentSheet(.history) }
                Divider()
                Button(L10n.text("直方图")) { openHistogram() }
                    .disabled(model.result == nil || !showsPhotoWorkspace)
                Toggle(L10n.text("显示裁切提示"), isOn: $clipping)
                    .disabled(model.result == nil || model.geometryDraft != nil || !showsPhotoWorkspace)
                Button(L10n.text(model.batchSelection.current == nil ? "批量编辑…" : "返回选片集合"), action: openCollection)
                    .accessibilityIdentifier("collection.open")
            } label: { Image(systemName: "ellipsis.circle") }
                .help(L10n.text("更多编辑操作")).accessibilityLabel(L10n.text("更多编辑操作"))
                .accessibilityIdentifier("adjustment.more").disabled(model.exporting)
                .popover(isPresented: $showsHistogram) {
                    if isReferenceCompareActive {
                        HStack(alignment: .top, spacing: 8) {
                            WorkspaceHistogram(
                                frame: model.referenceFrame,
                                before: true,
                                clipping: .constant(false),
                                expanded: .constant(true),
                                hdrDisplay: hdrDisplay,
                                collapsible: false,
                                clippingEnabled: false,
                                luminanceCursor: model.inspectionReferenceLuminanceCursor(),
                                sourceLabelOverride: model.referenceDisplayTitle,
                                showClippingToggle: false,
                                accessibilityPrefix: "histogram.reference"
                            )
                            Divider()
                            WorkspaceHistogram(
                                frame: model.result,
                                before: false,
                                clipping: $clipping,
                                expanded: .constant(true),
                                hdrDisplay: hdrDisplay,
                                collapsible: false,
                                clippingEnabled: model.geometryDraft == nil,
                                luminanceCursor: model.inspectionLuminanceCursor(showingBefore: false),
                                sourceLabelOverride: L10n.text("当前编辑"),
                                showClippingToggle: true,
                                accessibilityPrefix: "histogram"
                            )
                        }
                        .frame(width: 540)
                    } else {
                        WorkspaceHistogram(frame: viewing.holdingBefore ? model.neutral : model.result,
                            before: viewing.holdingBefore, clipping: $clipping, expanded: .constant(true),
                            hdrDisplay: hdrDisplay, collapsible: false, clippingEnabled: model.geometryDraft == nil,
                            luminanceCursor: model.inspectionLuminanceCursor(showingBefore: viewing.holdingBefore))
                            .frame(width: 286)
                    }
                }
            Menu {
                Toggle(L10n.text("取样监视"), isOn: Binding(
                    get: { model.inspection.monitorEnabled },
                    set: { enabled in
                        model.inspection.monitorEnabled = enabled
                        if !enabled { model.inspection.pinModeEnabled = false }
                    }
                ))
                Toggle(L10n.text("点选添加锚点"), isOn: Binding(
                    get: { model.inspection.pinModeEnabled },
                    set: { enabled in
                        if enabled { model.inspection.monitorEnabled = true }
                        model.inspection.pinModeEnabled = enabled
                    }
                ))
                    .disabled(!model.inspection.canPinMore)
                Button(L10n.text("清除锚点")) { model.inspection.clearAnchors() }
                    .disabled(model.inspection.anchors.isEmpty)
                Divider()
                Toggle(L10n.text("显示对焦点"), isOn: Binding(
                    get: { model.inspection.focusPointOverlayEnabled },
                    set: { model.setFocusPointOverlayEnabled($0) }
                ))
                    .accessibilityIdentifier("inspection.focusPoint")
                Divider()
                Section(L10n.text("观察层")) {
                    ForEach(InspectionOverlayMode.allCases) { mode in
                        Button {
                            model.inspection.selectOverlay(mode)
                        } label: {
                            if model.inspection.overlay == mode {
                                Label(L10n.text(mode.titleKey), systemImage: "checkmark")
                            } else {
                                Text(L10n.text(mode.titleKey))
                            }
                        }
                    }
                }
            } label: {
                Image(systemName: "scope")
                    .activeTint(model.inspection.overlay != .none || model.inspection.monitorEnabled || model.inspection.pinModeEnabled || model.inspection.focusPointOverlayEnabled)
            }
                .help(L10n.text("观察层"))
                .accessibilityLabel(L10n.text("观察层"))
                .accessibilityIdentifier("inspection.menu")
                .disabled(model.result == nil || model.geometryDraft != nil || !showsPhotoWorkspace)
            Button { model.inspection.toggleNeutralGray50() } label: {
                Image(systemName: "square.lefthalf.filled")
                    .activeTint(model.inspection.overlay == .neutralGray50)
            }
                .help(L10n.text("50% 中性灰"))
                .accessibilityLabel(L10n.text("50% 中性灰"))
                .accessibilityIdentifier("inspection.gray50")
                .disabled(model.result == nil || model.geometryDraft != nil || !showsPhotoWorkspace)
            Menu {
                Button(L10n.text("并排")) { viewing.select(.sideBySide) }
                Button(L10n.text("分割线")) { viewing.select(.wipe) }
                if viewing.compareSource.isReference {
                    Button(L10n.text("对比调整前与调整后")) {
                        model.clearReferenceView(evictCache: true)
                        viewing.select(viewing.preferredMode, source: .beforeNeutral)
                    }
                }
                Button(L10n.text("关闭对比")) {
                    viewing.close()
                    model.clearReferenceView(evictCache: true)
                }
                Divider()
                let folderCandidates = model.activeFolderReferenceCandidates(folderPhotos: browser.folder?.photos)
                Menu(L10n.text("对比当前文件夹照片")) {
                    if folderCandidates.isEmpty {
                        Text(L10n.text("当前文件夹没有其他照片"))
                    } else {
                        ForEach(folderCandidates, id: \.self) { url in
                            Button(url.lastPathComponent) {
                                model.pinFolderReferencePhoto(url)
                                viewing.selectReference(.folderPhoto(url))
                            }
                        }
                    }
                }
                Button(L10n.text("打开外部参考图…")) {
                    model.openExternalReferencePanel()
                    if let kind = model.referenceSource {
                        viewing.selectReference(kind)
                    }
                }
                Menu(L10n.text("对比已保存快照")) {
                    if model.editSnapshots.isEmpty {
                        Text(L10n.text("暂无快照"))
                    } else {
                        ForEach(model.editSnapshots) { snapshot in
                            Button(snapshot.name) {
                                compareSnapshotInReferenceView(snapshot)
                            }
                        }
                    }
                }
                if isReferenceCompareActive {
                    Divider()
                    Button(L10n.text("退出参考视图")) {
                        viewing.close()
                        model.clearReferenceView(evictCache: true)
                    }
                }
            } label: {
                Image(systemName: "rectangle.split.2x1").activeTint(viewing.enabled)
            } primaryAction: {
                viewing.toggle()
                if !viewing.enabled {
                    model.clearReferenceView(evictCache: true)
                }
            }
                .help(L10n.text("对比与参考视图")).accessibilityLabel(L10n.text("对比"))
                .accessibilityValue(viewing.enabled ? L10n.text("已开启") : L10n.text("已关闭"))
                .accessibilityIdentifier("compare.toggle").disabled(model.result == nil || !model.canComparePreview || !showsPhotoWorkspace)
            Button { infoMode = infoMode.next } label: { Image(systemName: "info.circle").activeTint(infoMode != .hidden) }
                .help(L10n.text("照片信息")).accessibilityLabel(L10n.text("照片信息")).accessibilityValue(infoMode.title)
                .accessibilityIdentifier("photo.information")
                .disabled(model.file == nil || !showsPhotoWorkspace)
            Menu {
                Button(L10n.text("适合窗口"), action: fit)
                Button(L10n.text("实际像素 · 100%")) { actualPixels() }
                Divider()
                Button(L10n.text("放大")) { zoom(1.25) }
                Button(L10n.text("缩小")) { zoom(1 / 1.25) }
            } label: { Image(systemName: "magnifyingglass") }
                .help(L10n.text("缩放与显示")).accessibilityLabel(L10n.text("缩放与显示"))
                .disabled(model.result == nil || model.geometryDraft != nil || !showsPhotoWorkspace)
            Button(action: toggleInspector) { Image(systemName: "sidebar.right").activeTint(showInspector) }
                .help(showInspector ? L10n.text("收起调整栏") : L10n.text("展开调整栏"))
                .accessibilityLabel(L10n.text("调整栏")).accessibilityValue(showInspector ? L10n.text("已展开") : L10n.text("已收起"))
                .accessibilityIdentifier("workspace.inspector.toggle")
                .disabled(model.file == nil || workspaceLayout.mode != .editing)
            Menu {
                // 与批量导出的格式选择同名：JPEG、16 位 PNG、DNG · 渲染型
                ForEach(ExportFormat.available(isHDR:model.settings.isHDREditing)) { format in
                    Button(format.title + "…") { model.export(format: format) }
                        .disabled(!model.canExport)
                }
                Divider()
                Button(L10n.text("使用当前调整批量导出…")) {
                    if model.prepareBatch() { openWindow(id: "batch-export") }
                }.disabled(!model.canExport)
                if model.batch != nil {
                    Button(L10n.text("查看批量任务…")) { openWindow(id: "batch-export") }
                }
            } label: { Label(L10n.text("导出"), systemImage: "square.and.arrow.up") }
            .disabled((model.file == nil && model.batch == nil) || !showsPhotoWorkspace)
            .help(model.geometryDraft != nil ? L10n.text("草稿未应用，无法导出或复制设置。") : L10n.text("导出"))
        }
    }

    private func workspaceModeButton(_ mode: MacWorkspaceMode) -> some View {
        let title: String
        let symbol: String
        switch mode {
        case .editing: title = L10n.text("编辑"); symbol = "slider.horizontal.3"
        case .selection: title = L10n.text("选片"); symbol = "square.grid.2x2"
        case .preview: title = L10n.text("纯预览"); symbol = "arrow.up.left.and.arrow.down.right"
        }
        let active = workspaceLayout.mode == mode
        return Button { switchWorkspace(to: mode) } label: {
            HStack(spacing: 4) { Image(systemName: symbol); Text(title) }
                .font(.system(size: 12, weight: active ? .semibold : .regular)).fixedSize()
                .padding(.horizontal, 8).frame(minHeight: 25)
                .background(active ? Color.primary.opacity(0.14) : .clear, in: RoundedRectangle(cornerRadius: 4))
                .contentShape(Rectangle())
        }.buttonStyle(.plain).help(title)
            .accessibilityLabel(title).accessibilityIdentifier("workspace.mode.\(mode.rawValue)")
            .accessibilityAddTraits(active ? .isSelected : [])
            .disabled(model.exporting || model.importing || (mode == .preview && model.result == nil))
    }

    private func switchWorkspace(to mode: MacWorkspaceMode) {
        guard workspaceLayout.mode != mode else { return }
        let switchMode = {
            if model.hasActiveInteractiveCurveOrGrading {
                model.cancelAdjustmentInteraction()
            }
            exitHSLTarget()
            exitCurveTarget()
            exitWBProbe()
            exitPointColorEyedropper()
            model.cancelMaskRangeEyedropper()
            model.endMaskBrushStroke()
            model.endSpotHealGesture()
            model.inspection.pinModeEnabled = false
            viewing.hold(false, allowed: false)
            workspaceLayout.setMode(mode)
        }
        if model.geometryDraft != nil { model.requestLeavingGeometryDraft(switchMode) }
        else if ParameterValueField.resolvePendingInputs() { switchMode() }
    }

    private func openWorkspacePhoto(_ url: URL) {
        model.open(url)
        if model.file?.standardizedFileURL == url.standardizedFileURL, !model.geometryDraftDeparturePending {
            workspaceLayout.photoOpened()
        }
    }

    private func addToCollection(_ urls: [URL]) {
        guard !urls.isEmpty else { return }
        model.prepareCollectionSource {
            let accepted = model.addCollectionPhotos(urls, selectExisting: true)
            browser.removeSelection(accepted)
            openWindow(id: "batch-selection")
        }
    }

    private func openCollection() {
        if model.batchSelection.current != nil { model.returnToBatchSelection { openWindow(id: "batch-selection") } }
        else { openWindow(id: "batch-selection") }
    }

    private var resetMenu: some View {
        Menu {
            let isLocalActive = (model.localGroupExpanded || model.localEditMode != .none) &&
                model.geometryDraft == nil && !model.quickPresetsVisible && !model.settings.isHDREditing
            let tool = model.adjustmentNavigation.normalized(isHDREditing: model.settings.isHDREditing).tool
            if isLocalActive {
                if model.localEditMode == .spotHeal {
                    Button(L10n.text("重置全部污点")) { model.resetAllSpotHeal(); resetVersion += 1 }
                        .disabled(model.settings.spotHealSettings.isEmpty)
                    Button(L10n.text("重置全部蒙版")) { model.resetAllLocalMasks(); resetVersion += 1 }
                        .disabled(model.settings.localMaskSettings.isEmpty)
                } else {
                    Button(L10n.text("重置全部蒙版")) { model.resetAllLocalMasks(); resetVersion += 1 }
                        .disabled(model.settings.localMaskSettings.isEmpty)
                    Button(L10n.text("重置全部污点")) { model.resetAllSpotHeal(); resetVersion += 1 }
                        .disabled(model.settings.spotHealSettings.isEmpty)
                }
                Button(L10n.text("重置局部调整")) { model.resetAllLocalAdjustments(); resetVersion += 1 }
                    .disabled(model.settings.localMaskSettings.isEmpty && model.settings.spotHealSettings.isEmpty)
                resetButton(.all, title: L10n.text("重置全部调整…"))
            } else {
                if tool == .colorGrading {
                    resetButton(model.adjustmentNavigation.currentGradingResetScope, title: L10n.text("重置当前分区"))
                    resetButton(.allGrading, title: L10n.text("重置颜色分级"))
                } else if tool == .hsl {
                    resetButton(.hslColor(model.adjustmentNavigation.selectedHSLChannel),
                        title: L10n.format("重置当前颜色（%@）", L10n.text(HSLSettings.channelNames[model.adjustmentNavigation.selectedHSLChannel])))
                    resetButton(.hslAll, title: L10n.text("重置全部 HSL…"))
                } else if tool.group == .light && tool != .toneCurve {
                    let lightTools: [EditorAdjustmentTool] = [.exposure, .contrast, .highlights, .shadows, .whitePoint, .blackPoint]
                    let modifiedLightTools = lightTools.filter { model.isAdjustmentModified(.tool($0)) }
                    let items = modifiedLightTools.isEmpty ? [tool] : modifiedLightTools
                    ForEach(items, id: \.self) { lightTool in
                        resetButton(.tool(lightTool), title: L10n.format("重置%@", lightTool.title))
                    }
                } else {
                    resetButton(.tool(tool), title: L10n.format("重置%@", tool.title))
                }
                resetButton(.group(tool.group), title: L10n.format("重置%@组…", tool.group.title))
                resetButton(.all, title: L10n.text("重置全部调整…"))
            }
        } label: { Image(systemName: "arrow.counterclockwise") }
            .menuStyle(.borderlessButton).fixedSize().help(L10n.text("重置调整"))
            .accessibilityLabel(L10n.text("重置调整")).accessibilityIdentifier("editor.reset.menu")
            .disabled(model.busy || model.exporting || model.geometryDraftDeparturePending || model.resetReturnTool != nil)
    }

    private func resetButton(_ scope: EditorResetScope, title: String) -> some View {
        Button(title) { model.requestAdjustmentReset(scope) }
            .disabled(!model.isAdjustmentModified(scope))
    }

    private var resetConfirmationTitle: String {
        switch model.resetConfirmationScope {
        case .all: return L10n.text("重置全部调整？")
        case .group(let group): return L10n.format("重置%@组？", group.title)
        case .allGrading, .tool(.colorGrading): return L10n.text("重置颜色分级")
        case .hslAll, .tool(.hsl): return L10n.text("重置全部 HSL？")
        default: return L10n.text("重置调整")
        }
    }

    private var resetConfirmationMessage: String {
        var message: String
        switch model.resetConfirmationScope {
        case .all: message = L10n.text("恢复当前照片的全部调整，不改写原始照片。")
        case .allGrading, .tool(.colorGrading): message = L10n.text("恢复阴影、中间调、高光、全局、融合和平衡的默认值？")
        case .hslAll, .tool(.hsl): message = L10n.text("八个色域的色相、饱和度和明度都会恢复为 0。其他调整保持不变。")
        case .group(let group): message = L10n.format("此操作只恢复%@组内的调整，其他分组保持不变。", group.title)
        default: message = ""
        }
        if model.resetConfirmationScope != .all, let prepared = model.resetConfirmation {
            let conversions = model.resetConversions(prepared)
            if !conversions.isEmpty { message += "\n" + L10n.format("将以下项目转为独立调整，以保留其他分组的当前效果：%@", conversions.joined(separator: "、")) }
        }
        return message
    }

    private struct ViewCommandSnapshot: Equatable {
        let showFiles: Bool
        let canToggleLibrary: Bool
        let showInspector: Bool
        let canToggleInspector: Bool
        let canOpenHistogram: Bool
        let canZoom: Bool
        let margins: Bool
        let canCompare: Bool
        let compareEnabled: Bool
        let compareMode: MacCompareMode
        let canToggleClipping: Bool
        let clipping: Bool
        let canShowInfo: Bool
        let infoActive: Bool
        let canInspect: Bool
    }

    private var currentViewCommandSnapshot: ViewCommandSnapshot {
        ViewCommandSnapshot(
            showFiles: showFiles,
            canToggleLibrary: workspaceLayout.mode != .preview,
            showInspector: showInspector,
            canToggleInspector: model.file != nil && workspaceLayout.mode == .editing,
            canOpenHistogram: model.result != nil && showsPhotoWorkspace,
            canZoom: model.result != nil && model.geometryDraft == nil && showsPhotoWorkspace,
            margins: viewing.margins,
            canCompare: model.result != nil && model.canComparePreview && showsPhotoWorkspace,
            compareEnabled: viewing.enabled,
            compareMode: viewing.preferredMode,
            canToggleClipping: model.result != nil && model.geometryDraft == nil && showsPhotoWorkspace,
            clipping: clipping,
            canShowInfo: model.file != nil && showsPhotoWorkspace,
            infoActive: infoMode != .hidden,
            canInspect: model.result != nil && model.geometryDraft == nil && showsPhotoWorkspace
        )
    }

    private func syncViewCommands() {
        guard let viewCommands else { return }
        let snapshot = currentViewCommandSnapshot
        viewCommands.showFiles = snapshot.showFiles
        viewCommands.canToggleLibrary = snapshot.canToggleLibrary
        viewCommands.showInspector = snapshot.showInspector
        viewCommands.canToggleInspector = snapshot.canToggleInspector
        viewCommands.canOpenHistogram = snapshot.canOpenHistogram
        viewCommands.canZoom = snapshot.canZoom
        viewCommands.margins = snapshot.margins
        viewCommands.canCompare = snapshot.canCompare
        viewCommands.compareEnabled = snapshot.compareEnabled
        viewCommands.compareMode = snapshot.compareMode
        viewCommands.canToggleClipping = snapshot.canToggleClipping
        viewCommands.clipping = snapshot.clipping
        viewCommands.canShowInfo = snapshot.canShowInfo
        viewCommands.infoActive = snapshot.infoActive
        viewCommands.canInspect = snapshot.canInspect
        viewCommands.toggleLibrary = { workspaceLayout.toggleLibrary(width: windowWidth) }
        viewCommands.toggleInspector = toggleInspector
        viewCommands.openHistogram = openHistogram
        viewCommands.fit = fit
        viewCommands.actualPixels = { actualPixels() }
        viewCommands.zoomIn = { zoom(1.25) }
        viewCommands.zoomOut = { zoom(1 / 1.25) }
        viewCommands.setMargins = {
            viewing.margins = $0
            if savedPhotoMargins != $0 {
                savedPhotoMargins = $0
            }
        }
        viewCommands.toggleCompare = {
            viewing.toggle()
            if !viewing.enabled { model.clearReferenceView(evictCache: true) }
        }
        viewCommands.selectCompareMode = { viewing.select($0) }
        viewCommands.closeCompare = {
            viewing.close()
            model.clearReferenceView(evictCache: true)
        }
        viewCommands.setClipping = { clipping = $0 }
        viewCommands.cycleInfo = { infoMode = infoMode.next }
    }

    private func openHistogram() {
        guard model.result != nil && showsPhotoWorkspace else { return }
        if showInspector { histogramExpanded = true }
        else { showsHistogram = true }
    }

    private func fit() {
        viewing.holdingBefore = false; viewport.fit()
        if model.fullResolution { model.fullResolution = false }
    }
    private func actualPixels(at anchor: CGPoint? = nil) {
        viewing.holdingBefore = false
        viewport.actualPixels(anchor: anchor ?? CGPoint(x: 0.5, y: 0.5))
        if !model.fullResolution { model.fullResolution = true }
    }
    private func zoom(_ multiplier: CGFloat, anchor: CGPoint? = nil) {
        viewing.holdingBefore = false
        viewport.zoomClampedToFit(by: multiplier, anchor: anchor ?? model.inspection.liveOutputPoint, fitRatio: actualToFitRatio)
        if model.fullResolution != viewport.pixelMode { model.fullResolution = viewport.pixelMode }
    }
    private func toggleActualPixels(at anchor: CGPoint? = nil) {
        viewing.holdingBefore = false
        viewport.toggleActualPixels(anchor: anchor)
        if !viewport.pixelMode { viewport.focus = CGPoint(x: 0.5, y: 0.5) }
        if model.fullResolution != viewport.pixelMode { model.fullResolution = viewport.pixelMode }
    }
    private var anyTargetActive: Bool {
        model.hslTargetActive || model.curveTargetActive || model.wbProbeActive || model.pointColorEyedropperActive || model.maskRangeEyedropperActive
    }
    private var canHoldBefore: Bool { showsPhotoWorkspace && !anyTargetActive && model.result != nil && model.neutral != nil && model.canComparePreview && !viewing.enabled }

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

    private func compareSnapshotInReferenceView(_ snapshot: EditSnapshotEntry) {
        guard model.geometryDraft == nil, model.result != nil else { return }
        model.pinSnapshotReference(snapshot)
        viewing.selectReference(.snapshot(id: snapshot.snapshotID, name: snapshot.name))
    }

    private func referenceImagePane(_ refFrame: RenderedImage, title: String) -> some View {
        PhotoCanvas(
            frame: refFrame,
            viewport: $viewport,
            sourceWidth: refFrame.nativeWidth ?? refFrame.pixelWidth,
            clipping: false,
            margins: viewing.margins,
            comparisonLabel: title,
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

    private func imagePane(_ frame: RenderedImage, title: String, showMask: Bool, wipe: Bool = false, wipeFrame: RenderedImage? = nil, activeTitle: String? = nil) -> some View {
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
            (model.canUseLocalMaskCanvasTools || model.canUseSpotHealCanvasTools) &&
            localEditSourceSize != nil
        let localOverlayBuilder = localEditOverlayActive
            ? makeLocalEditOverlayBuilder(sourceSize: localEditSourceSize ?? CGSize(width: frame.pixelWidth, height: frame.pixelHeight))
            : nil
        let isActiveResultPane = model.result?.storageIdentity === frame.storageIdentity && !wipe && !viewing.holdingBefore
        return PhotoCanvas(frame: frame, viewport: $viewport, sourceWidth: model.result?.nativeWidth ?? frame.pixelWidth,
                    clipping: showMask && !anyTargetActive, margins: viewing.margins, beforeFrame: wipe ? (wipeFrame ?? model.neutral) : nil,
                    split: wipe ? $viewing.split : nil,
                    comparisonLabel: (viewing.enabled && model.canComparePreview) || viewing.holdingBefore ? title : nil,
                    activeComparisonLabel: activeTitle,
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
                    sourceHeight: model.result?.nativeHeight,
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
                    sharpenMaskOverlay: model.geometryDraft == nil ? model.sharpenMaskOverlay : nil,
                    detailTiles: model.geometryDraft == nil ? model.detailTiles : [],
                    onDetailRequest: model.geometryDraft == nil ? { model.updateDetailRequest($0) } : nil,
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

    private func exitHSLTarget() {
        model.cancelHSLTarget(); model.hslTargetEnabled = false
    }

    private func cleanupAndSaveBeforeBackgroundOrTermination() {
        if model.quickPresetState.isPreparing { model.cancelQuickPreset() }
        model.cancelHSLTarget()
        model.cancelCurveTarget()
        model.cancelWBProbe()
        model.cancelPointColorEyedropper()
        model.cancelMaskRangeEyedropper()
        model.endMaskBrushStroke()
        model.endSpotHealGesture()
        if model.hasActiveInteractiveCurveOrGrading {
            model.cancelAdjustmentInteraction()
        }
        model.saveEdits()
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

    private func loadPhotoInformation() async {
        photoInformation = nil
        guard let file = model.file else { return }
        let info: PhotoInformation? = await Task.detached(priority: .utility) {
            PhotoInformation.read(file)
        }.value
        if !Task.isCancelled && model.file == file {
            photoInformation = info
        }
    }

    private func exitCurveTarget() {
        model.cancelCurveTarget(); model.curveTargetEnabled = false
    }

    private func exitWBProbe() {
        model.cancelWBProbe(); model.wbEyedropperEnabled = false
    }

    private func exitPointColorEyedropper() {
        model.cancelPointColorEyedropper()
    }

    private func toggleBothSidebars() {
        guard workspaceLayout.mode != .preview else { return }
        if workspaceLayout.mode == .selection {
            workspaceLayout.toggleLibrary(width: windowWidth)
            return
        }
        let willHideInspector = showInspector && (showFiles || showInspector)
        if willHideInspector {
            ParameterValueField.cancelPendingInputs()
            model.requestLeavingGeometryDraft {
                exitHSLTarget()
                exitCurveTarget()
                exitWBProbe()
                exitPointColorEyedropper()
                model.cancelMaskRangeEyedropper()
                model.endMaskBrushStroke()
                model.endSpotHealGesture()
                model.inspection.pinModeEnabled = false
                model.closeQuickPresets()
                workspaceLayout.toggleBothPanels(width: windowWidth, hasPhoto: model.file != nil)
            }
        } else {
            workspaceLayout.toggleBothPanels(width: windowWidth, hasPhoto: model.file != nil)
        }
    }

    private func handleCommandShortcut(_ event: NSEvent) -> Bool {
        guard model.adjustmentSheet == nil,
              !model.geometryDraftDeparturePending,
              model.resetConfirmation == nil,
              model.resetBlockedMessage == nil,
              model.lookImportReport == nil,
              !showsProcessingSettings,
              !showsHistogram,
              !showsSnapshots else { return false }
        let mods = event.modifierFlags.intersection([.command, .option, .control, .shift])
        let key = event.charactersIgnoringModifiers?.lowercased() ?? ""
        if mods == .command {
            switch key {
            case "z":
                guard model.canUndoAdjustment else { return false }
                model.undoAdjustment()
                return true
            case "y":
                guard model.canRedoAdjustment else { return false }
                model.redoAdjustment()
                return true
            case "u":
                guard !event.isARepeat, model.canAutoExposure else { return false }
                model.autoExposure()
                return true
            case "0":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                fit()
                return true
            case "1":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                actualPixels()
                return true
            case "+", "=":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                zoom(1.25)
                return true
            case "-":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                zoom(1 / 1.25)
                return true
            default:
                return false
            }
        }
        if mods == [.command, .shift] {
            switch key {
            case "z":
                guard model.canRedoAdjustment else { return false }
                model.redoAdjustment()
                return true
            case "r":
                guard !event.isARepeat, model.canResetAllAdjustments else { return false }
                model.requestAdjustmentReset(.all)
                return true
            case "+", "=":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                zoom(1.25)
                return true
            default:
                return false
            }
        }
        return false
    }

    private func handleEditorShortcut(_ event: NSEvent) -> Bool {
        guard model.adjustmentSheet == nil, !showsProcessingSettings, !showsHistogram, !showsSnapshots else { return false }
        let mods = event.modifierFlags.intersection([.command, .option, .control, .shift])
        guard mods.isSubset(of: [.shift]) else { return false }
        let shift = mods.contains(.shift)

        if event.keyCode == 48 {
            guard !event.isARepeat, workspaceLayout.mode != .preview else { return false }
            toggleBothSidebars()
            return true
        }
        if !shift && (event.keyCode == 123 || event.keyCode == 124) {
            guard !MacViewingKeyboard.isInteractiveControlResponder(event.window?.firstResponder ?? NSApp?.keyWindow?.firstResponder),
                  showsPhotoWorkspace, model.geometryDraft == nil, !anyTargetActive,
                  !model.exporting, !model.importing else { return false }
            return stepAdjacentPhoto(delta: event.keyCode == 123 ? -1 : 1)
        }
        if showsPhotoWorkspace && model.handleLocalEditKeyDown(
            charactersIgnoringModifiers: event.charactersIgnoringModifiers,
            modifiers: event.modifierFlags
        ) {
            return true
        }
        guard !event.isARepeat, let key = event.charactersIgnoringModifiers?.lowercased() else { return false }
        switch key {
        case "g" where !shift:
            guard !model.exporting && !model.importing else { return false }
            switchWorkspace(to: .selection)
            return true
        case "d" where !shift:
            guard !model.exporting && !model.importing else { return false }
            switchWorkspace(to: .editing)
            return true
        case "f" where !shift:
            guard !model.exporting && !model.importing else { return false }
            if workspaceLayout.mode == .preview {
                switchWorkspace(to: .editing)
                return true
            }
            guard model.result != nil else { return false }
            switchWorkspace(to: .preview)
            return true
        case "z" where !shift:
            guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
            toggleActualPixels(at: model.inspection.liveOutputPoint)
            return true
        case "j" where !shift:
            guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
            clipping.toggle()
            return true
        case "y":
            guard showsPhotoWorkspace, model.result != nil, model.canComparePreview, model.neutral != nil else { return false }
            let targetMode: MacCompareMode = shift ? .wipe : .sideBySide
            if viewing.enabled && viewing.preferredMode == targetMode {
                viewing.close()
            } else {
                viewing.select(targetMode)
            }
            return true
        case "r" where !shift:
            return toggleCropShortcut()
        case "w" where !shift:
            return toggleWBProbeShortcut()
        case "q" where !shift:
            return toggleSpotHealShortcut()
        case "k" where !shift:
            return activateLocalMaskShortcut(kind: .brush)
        case "m":
            return activateLocalMaskShortcut(kind: shift ? .radialGradient : .linearGradient)
        default:
            return false
        }
    }

    private func stepAdjacentPhoto(delta: Int) -> Bool {
        guard let current = model.file else { return false }
        let currentStd = current.standardizedFileURL
        let folderPhotos: [URL]
        if let browsed = browser.folder?.photos,
           browsed.contains(where: { $0.standardizedFileURL == currentStd }) {
            folderPhotos = browsed
        } else {
            folderPhotos = (try? DirectoryContents.read(current.deletingLastPathComponent()).photos) ?? []
        }
        guard let index = folderPhotos.firstIndex(where: { $0.standardizedFileURL == currentStd }) else { return false }
        let targetIndex = index + delta
        guard folderPhotos.indices.contains(targetIndex) else { return false }
        openWorkspacePhoto(folderPhotos[targetIndex])
        return true
    }

    @discardableResult
    private func toggleCropShortcut() -> Bool {
        guard model.file != nil, model.result != nil, !model.exporting, !model.importing else { return false }
        if model.geometryDraft != nil {
            if model.geometryDraftTab != .crop {
                _ = model.selectGeometryDraftTab(.crop)
            } else {
                model.requestLeavingGeometryDraft { model.cancelGeometryDraft() }
            }
            return true
        }
        if workspaceLayout.mode != .editing { workspaceLayout.setMode(.editing) }
        workspaceLayout.showInspector()
        model.selectAdjustmentGeometryTab(.crop)
        return true
    }

    @discardableResult
    private func toggleWBProbeShortcut() -> Bool {
        guard model.file != nil, model.result != nil, !model.exporting, !model.importing else { return false }
        if model.wbEyedropperEnabled {
            exitWBProbe()
            return true
        }
        let enableWB = {
            if workspaceLayout.mode != .editing { workspaceLayout.setMode(.editing) }
            workspaceLayout.showInspector()
            model.selectAdjustmentTool(.whiteBalance)
            model.wbEyedropperEnabled = true
        }
        if model.geometryDraft != nil {
            model.requestLeavingGeometryDraft(enableWB)
        } else if ParameterValueField.resolvePendingInputs() {
            enableWB()
        }
        return true
    }

    @discardableResult
    private func toggleSpotHealShortcut() -> Bool {
        guard model.file != nil, model.result != nil, !model.settings.isHDREditing,
              !model.exporting, !model.importing else { return false }
        if model.localEditMode == .spotHeal {
            model.selectLocalEditMode(.none, restoreExpansion: true, keepCategoryOpen: false)
            return true
        }
        let enterSpot = {
            if workspaceLayout.mode != .editing { workspaceLayout.setMode(.editing) }
            workspaceLayout.showInspector()
            model.selectLocalEditMode(.spotHeal, restoreExpansion: false, keepCategoryOpen: true)
        }
        if model.geometryDraft != nil {
            model.requestLeavingGeometryDraft(enterSpot)
        } else if ParameterValueField.resolvePendingInputs() {
            enterSpot()
        }
        return true
    }

    @discardableResult
    private func activateLocalMaskShortcut(kind: LocalMaskComponentKind) -> Bool {
        guard model.file != nil, model.result != nil, !model.settings.isHDREditing,
              !model.exporting, !model.importing else { return false }
        if model.localEditMode == .localMasks && model.selectedMaskComponent?.kind == kind {
            model.selectLocalEditMode(.none, restoreExpansion: true, keepCategoryOpen: false)
            return true
        }
        let enterMask = {
            if workspaceLayout.mode != .editing { workspaceLayout.setMode(.editing) }
            workspaceLayout.showInspector()
            model.activateLocalMaskTool(kind: kind)
        }
        if model.geometryDraft != nil {
            model.requestLeavingGeometryDraft(enterMask)
        } else if ParameterValueField.resolvePendingInputs() {
            enterMask()
        }
        return true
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
            enabled: model.canUndoAdjustment
        ) { model.undoAdjustment() })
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
        menu.addItem(MacContextMenuActionItem(
            title: L10n.text("在 Finder 中打开"),
            enabled: model.file != nil
        ) {
            if let file = model.file {
                NSWorkspace.shared.activateFileViewerSelecting([file])
            }
        })
        return menu
    }

    private func toggleInspector() {
        if showInspector {
            ParameterValueField.cancelPendingInputs()
            model.requestLeavingGeometryDraft {
                exitHSLTarget()
                exitCurveTarget()
                exitWBProbe()
                exitPointColorEyedropper()
                model.cancelMaskRangeEyedropper()
                model.endMaskBrushStroke()
                model.endSpotHealGesture()
                model.inspection.pinModeEnabled = false
                model.closeQuickPresets()
                workspaceLayout.toggleInspector()
            }
        } else {
            workspaceLayout.showInspector()
        }
    }

    private func geometryEditingChanged(_ editing: Bool) {
        if editing {
            viewing.holdingBefore = false
            if viewing.compareSource.isReference || viewing.enabled {
                viewing.close()
                model.clearReferenceView(evictCache: true)
            }
            showsSnapshots = false
            geometryViewState = GeometryViewState(file: model.file, viewport: viewport,
                fullResolution: model.fullResolution)
            workspaceLayout.setMode(.editing)
            workspaceLayout.showInspector()
            fit()
        } else if let previous = geometryViewState {
            geometryViewState = nil
            if previous.file == model.file {
                viewport = previous.viewport
                if model.fullResolution != previous.fullResolution { model.fullResolution = previous.fullResolution }
            } else { fit() }
        }
    }
}

// ----------------------------------------------------------------------------
//  工具栏开关的开启状态：macOS 26 的工具栏不理会 .tint，开启时直接把图标染成黄色
// ----------------------------------------------------------------------------
private extension View {
    @ViewBuilder func activeTint(_ active: Bool) -> some View {
        if active { foregroundStyle(Color.yellow) } else { self }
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
