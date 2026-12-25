import RawLabKit
import RawLabNative
import SwiftUI
import AppKit

struct EditorView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    private let viewCommands: MacViewCommandState?
    let seededAssistantProposal: DarkroomAssistantProposal?
    @Bindable var pinejay: PinejayLibraryController
    @Environment(\.openWindow) var openWindow
    @StateObject var library = PhotoLibrary()
    @StateObject private var photoPreviews: MacEditedPhotoPreviews

    init(model: EditorModel, viewCommands: MacViewCommandState? = nil, seededAssistantProposal: DarkroomAssistantProposal? = nil, pinejay: PinejayLibraryController? = nil) {
        self.model = model
        self.viewCommands = viewCommands
        self.seededAssistantProposal = seededAssistantProposal
        self.pinejay = pinejay ?? PinejayLibraryController()
        _photoPreviews = StateObject(wrappedValue: MacEditedPhotoPreviews(
            editDirectory: model.editDirectory,
            cacheDirectory: model.editedThumbnailCacheDirectory,
            aiModelAccessTracker: model.aiModelAccessTracker
        ))
    }
    @StateObject var browser = MacWorkspaceBrowserState()
    @AppStorage("workspace.files.width") private var savedLibraryWidth = Double(MacWorkspaceLayout.defaultLibraryWidth)
    @AppStorage("workspace.adjustments.width") private var savedInspectorWidth = Double(MacWorkspaceLayout.defaultInspectorWidth)
    @AppStorage(MacViewingState.defaultMarginsPreferenceKey) private var savedPhotoMargins = false
    @State private var libraryResizeWidth: CGFloat?
    @State private var inspectorResizeWidth: CGFloat?
    @State var viewing = MacViewingState()
    @Environment(\.displayScale) var displayScale
    @Environment(\.accessibilityReduceMotion) var reduceMotion
    @State var clipping = false
    @State var histogramExpanded = true
    @State var workspaceLayout = MacWorkspaceLayout()
    @State var windowWidth: CGFloat = 1320
    @State var showsProcessingSettings = false
    @State var showsHistogram = false
    @State var showsSnapshots = false
    @State var viewport = PhotoViewport()
    @State var actualToFitRatio: CGFloat = 1
    @State var spacePanHeld = false
    @State var spaceDidDrag = false
    @State var dropTarget = false
    @State var resetVersion = 0
    @State var infoMode = PhotoInfoMode.hidden
    @State var photoInformation: PhotoInformation?
    @State private var geometryViewState: GeometryViewState?
    @State private var topInspectionContentHeight: CGFloat = 0
    @State private var queuedQuickPreset: (preset: AdjustmentPreset, source: UUID)?
    @State var hdrDisplay=HDRDisplayState()
    private struct GeometryViewState {
        let file: URL?
        let viewport: PhotoViewport
        let fullResolution: Bool
    }
    var showFiles: Bool { workspaceLayout.libraryPresentation(width: windowWidth) != .hidden }
    var showInspector: Bool { workspaceLayout.showsInspector(hasPhoto: model.file != nil) }
    var showsPhotoWorkspace: Bool { workspaceLayout.mode != .selection }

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
                    agentAssistantSidebarPane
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
                ObservationBoundary { statusBar }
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
        let localSelected = model.activeRemotePhoto == nil ? model.file : nil
        return VStack(spacing: 0) {
            Picker("", selection: $pinejay.source) {
                Text("本地文件").tag(WorkspaceLibrarySource.localFiles)
                Text("松鸦图库").tag(WorkspaceLibrarySource.pinejay)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .padding(.horizontal, 8)
            .padding(.vertical, 6)
            .background(Color(nsColor: .windowBackgroundColor))
            .accessibilityIdentifier("workspace.library.sourcePicker")
            Divider()
            if pinejay.source == .localFiles {
                MacWorkspaceLibrary(library: library, navigation: browser, selected: localSelected,
                    foldersOnly: workspaceLayout.mode == .selection, open: openWorkspacePhoto,
                    canApplySettings: model.canApplySettings, applySettings: model.confirmApplySettings,
                    canCopySettings: canCopy, copySettings: { model.requestAdjustmentSheet(.copy) },
                    canPasteSettings: canPaste, pasteSettings: { model.requestPasteAdjustments(to: $0) },
                    canAddToCollection: canAdd, addToCollection: addToCollection)
            } else {
                PinejaySidebarView(
                    pinejay: pinejay,
                    model: model,
                    foldersOnly: workspaceLayout.mode == .selection,
                    onPhotoOpened: { workspaceLayout.photoOpened() }
                )
            }
        }
        .disabled(model.exporting || model.isAgentTakeoverLocked)
    }

    @ViewBuilder private var centerPane: some View {
        if workspaceLayout.mode == .selection {
            if pinejay.source == .pinejay {
                PinejaySelectionView(
                    pinejay: pinejay,
                    model: model,
                    onPhotoOpened: { workspaceLayout.photoOpened() }
                )
                .disabled(model.exporting || model.isAgentTakeoverLocked)
            } else {
                let canCopy = model.file != nil && !model.exporting && !model.missingFilm && !model.missingMasterRecipe
                let canPaste = model.adjustmentClipboard != nil && !model.exporting
                let localSelected = model.activeRemotePhoto == nil ? model.file : nil
                MacWorkspaceSelection(library: library, navigation: browser, selected: localSelected,
                    open: openWorkspacePhoto, canAdd: !model.exporting && !model.importing, onAdd: addToCollection,
                    showTree: { if !showFiles { workspaceLayout.toggleLibrary(width: windowWidth) } },
                    canApplySettings: model.canApplySettings,
                    applySettingsToTargets: { model.confirmApplySettings(to: $0) },
                    canCopySettings: canCopy, copySettings: { model.requestAdjustmentSheet(.copy) },
                    canPasteSettings: canPaste, pasteSettings: { model.requestPasteAdjustments(to: $0) })
                    .disabled(model.exporting || model.isAgentTakeoverLocked)
            }
        } else {
            ObservationBoundary { photoPane }
        }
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
        .onAppear {
            let controller = pinejay
            model.onLocalEditCommitted = { [weak controller] record, remote in
                controller?.handleLocalEditCommitted(record, activePhoto: remote)
            }
            model.onRemotePhotoCleared = { [weak controller] in
                guard let controller else { return }
                Task { await controller.originalCache.setActive(libraryID: nil, fingerprint: nil) }
            }
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            photoPreviews.refresh()
            model.markAgentWindowActive()
        }
        .modifier(AgentModalsViewModifier(controller: model.agentController))
        .modifier(CompletedEditPreviewObserver(model: model, previews: photoPreviews))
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
        .onChange(of: model.committedGeometry) { _, _ in viewport.focus = CGPoint(x: 0.5, y: 0.5) }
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
            AgentProbeSamplerCache.shared.clear()
            InspectionOverlayRenderer.shared.clear()
            model.clearMaskOverlayCache()
            model.clearReferenceView(evictCache: true)
        }
        .onChange(of: currentViewCommandSnapshot, initial: true) { _, _ in
            syncViewCommands()
        }
        .modifier(CaptureSharpeningEditorObserver(
            model: model,
            actualPixelZoomRatio: viewport.pixelMode ? viewport.magnification : (actualToFitRatio.isFinite && actualToFitRatio > 0 ? viewport.magnification / actualToFitRatio : 0),
            showsProcessingSettings: $showsProcessingSettings, workspaceLayout: $workspaceLayout, zoomToActualPixels: { actualPixels() }
        ))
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
            canSpacePan: showsPhotoWorkspace && model.hasResult && model.geometryDraft == nil && !showsProcessingSettings && !showsHistogram && !showsSnapshots,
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
                    if !cancelled && !didDrag && showsPhotoWorkspace && model.hasResult && model.geometryDraft == nil {
                        toggleActualPixels(at: model.inspection.liveOutputPoint)
                    }
                }
            },
            onInformation: { if showsPhotoWorkspace { infoMode = infoMode.next } },
            onToggleGray50: {
                if showsPhotoWorkspace && model.hasResult && model.geometryDraft == nil {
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
                      model.hasResult,
                      model.geometryDraft == nil,
                      showsPhotoWorkspace else { return false }
                zoom(1.25)
                return true
            },
            onCommandKeyDown: handleCommandShortcut,
            onEscape: {
                if showsSnapshots { showsSnapshots = false; return true }
                if showsPhotoWorkspace, model.objectSelect.state.isOpen { model.cancelObjectSelect(); return true }
                if workspaceLayout.dismissDrawer() { return true }
                if model.quickPresetsVisible { model.closeQuickPresets(); return true }
                if model.isMaskBrushStrokeActive {
                    model.cancelMaskBrushStroke()
                    return true
                }
                if model.cancelLocalEditDrag() { return true }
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
            get: { model.hasResult && model.error != nil && model.lookImportReport == nil },
            set: { if !$0 { model.error = nil } }
        )) { Button(L10n.text("关闭"), role: .cancel) { model.error = nil } }
        message: { Text(model.error ?? "") }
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
                .disabled(model.file == nil || model.exporting || model.importing || model.isAgentTakeoverLocked)
                .popover(isPresented: $showsSnapshots) {
                    SnapshotLibraryPopover(model: model) { snapshot in
                        compareSnapshotInReferenceView(snapshot)
                    }
                }
                Button {
                    model.agentController.assistantSidebarOpen.toggle()
                } label: {
                    Image(systemName: "sparkles")
                        .activeTint(model.agentController.assistantSidebarOpen)
                }
                .buttonStyle(.borderless)
                .help(L10n.text("暗房助手"))
                .accessibilityLabel(L10n.text("暗房助手"))
                .accessibilityIdentifier("agent.assistant.toggle")
                .disabled(model.file == nil || model.geometryDraft != nil || model.isExternalTakeoverActive)
                ObservationBoundary { resetMenu }
                    .disabled(model.isAgentTakeoverLocked)
                Button(action: toggleInspector) { Image(systemName: "sidebar.right") }
                    .buttonStyle(.borderless).help(L10n.text("收起调整栏"))
                    .accessibilityLabel(L10n.text("收起调整栏"))
            }.padding(.horizontal, 12).frame(minHeight: 34)
            Divider()
            if model.scopesPanelExpanded && model.geometryDraft == nil {
                GeometryReader { inspectorGeo in
                    let ratio: CGFloat = model.hasActiveInteractiveCurveOrGrading ? 0.44 : 0.69
                    let ceiling: CGFloat = model.hasActiveInteractiveCurveOrGrading ? 360 : 560
                    let topCap = max(200, min(ceiling, inspectorGeo.size.height * ratio))
                    let effectiveTopHeight = topInspectionContentHeight > 0 ? min(topCap, topInspectionContentHeight) : topCap
                    VStack(spacing: 0) {
                        ScrollView(.vertical, showsIndicators: true) {
                            VStack(spacing: 0) {
                                ObservationBoundary { histogram }
                                Divider()
                                WorkspaceScopesSection(model: model)
                                Divider()
                                MacInspectionHUD(model: model, showingBefore: viewing.holdingBefore, showingReference: isReferenceCompareActive)
                            }
                            .background(GeometryReader { contentGeo in
                                Color.clear.preference(key: TopInspectionHeightPreferenceKey.self, value: contentGeo.size.height)
                            })
                        }
                        .frame(height: effectiveTopHeight)
                        .onPreferenceChange(TopInspectionHeightPreferenceKey.self) { measured in
                            if abs(topInspectionContentHeight - measured) > 0.5 {
                                topInspectionContentHeight = measured
                            }
                        }
                        Divider()
                        AdjustmentDock(model: model, resetVersion: resetVersion)
                            .frame(maxWidth: .infinity, maxHeight: .infinity)
                            .disabled(model.exporting || model.importing || model.isAgentTakeoverLocked)
                    }
                }
            } else {
                ObservationBoundary { histogram }
                if model.geometryDraft == nil {
                    Divider()
                    WorkspaceScopesSection(model: model)
                    Divider()
                    MacInspectionHUD(model: model, showingBefore: viewing.holdingBefore, showingReference: isReferenceCompareActive)
                }
                Divider()
                AdjustmentDock(model: model, resetVersion: resetVersion)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                    .disabled(model.exporting || model.importing || model.isAgentTakeoverLocked)
            }
            if model.geometryDraft == nil {
                Divider()
                ObservationBoundary {
                    HStack(spacing: 8) {
                        Button(action: model.revealLooksGroup) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(L10n.text("当前外观")).foregroundStyle(.secondary)
                                Text(activeLookName).fontWeight(.medium).lineLimit(2).truncationMode(.middle)
                            }.font(.caption).frame(maxWidth: .infinity, alignment: .leading)
                                .contentShape(Rectangle())
                        }.buttonStyle(.plain)
                            .disabled(model.exporting || model.importing || model.isAgentTakeoverLocked)
                            .help(activeLookName)
                            .accessibilityIdentifier("inspector.activeLook")
                        Button { showsProcessingSettings.toggle() } label: {
                            Label(L10n.text("照片处理设置"), systemImage: "slider.horizontal.3")
                                .labelStyle(.iconOnly)
                        }.help(L10n.text("照片处理设置")).accessibilityLabel(L10n.text("照片处理设置"))
                            .accessibilityIdentifier("processing.settings")
                            .disabled(model.exporting || model.importing || model.isAgentTakeoverLocked)
                            .popover(isPresented: $showsProcessingSettings) { processingSettings }
                    }.controlSize(.small).padding(.horizontal, 12).padding(.vertical, 7)
                }
            }
        }.background(Color(nsColor: .windowBackgroundColor))
            .accessibilityElement(children: .contain)
            .accessibilityLabel(L10n.text("调整栏")).accessibilityIdentifier("workspace.inspector")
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
        if model.showsCaptureSharpeningControls { CaptureSharpeningProcessingStatusRow(model: model) }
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

    private var statusBar: some View {
        HStack(spacing: 8) {
            Text(model.displayFileName ?? L10n.text("未打开照片")).lineLimit(1).truncationMode(.middle)
                .help(model.displayFileTooltip ?? L10n.text("未打开照片"))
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
            if model.showsRenderProgress || model.exporting {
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
            canOpenHistogram: model.hasResult && showsPhotoWorkspace,
            canZoom: model.hasResult && model.geometryDraft == nil && showsPhotoWorkspace,
            margins: viewing.margins,
            canCompare: model.hasResult && model.canComparePreview && showsPhotoWorkspace,
            compareEnabled: viewing.enabled,
            compareMode: viewing.preferredMode,
            canToggleClipping: model.hasResult && model.geometryDraft == nil && showsPhotoWorkspace,
            clipping: clipping,
            canShowInfo: model.file != nil && showsPhotoWorkspace,
            infoActive: infoMode != .hidden,
            canInspect: model.hasResult && model.geometryDraft == nil && showsPhotoWorkspace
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
