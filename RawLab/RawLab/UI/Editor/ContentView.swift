import RawLabKit
import RawLabNative
import Photos
import PhotosUI
import SwiftUI
import UIKit
import UniformTypeIdentifiers

struct LookCompatibilityPresentation: Identifiable {
    let id: UUID
    let source: URL
    let draft: LUTCompatibility

    init(id: UUID = UUID(), source: URL, draft: LUTCompatibility) {
        self.id = id
        self.source = source
        self.draft = draft
    }
}

struct DCPImportOptionsPresentation: Identifiable {
    let id: UUID
    let source: URL
    let reason: DCPCompilerError

    init(id: UUID = UUID(), source: URL, reason: DCPCompilerError) {
        self.id = id
        self.source = source
        self.reason = reason
    }
}

struct XmpLookImportPresentation: Identifiable {
    let id: UUID
    let source: URL
    let conversion: XmpEnhancedProfileConversion

    init(id: UUID = UUID(), source: URL, conversion: XmpEnhancedProfileConversion) {
        self.id = id
        self.source = source
        self.conversion = conversion
    }
}

struct XmpParametricRoutePresentation: Identifiable {
    let id: UUID
    let source: URL
    let inspection: XmpInspectionResult

    init(id: UUID = UUID(), source: URL, inspection: XmpInspectionResult) {
        self.id = id
        self.source = source
        self.inspection = inspection
    }
}

struct ContentView: View {
    @Environment(\.locale) var localizationLocale
    @AppStorage(L10n.preferenceKey) var languagePreference = AppLanguage.system.rawValue
    @AppStorage("rawlab.adjustmentHaptics.enabled") var adjustmentHapticsEnabled = true
    @AppStorage(EditorCoordinator.defaultPhotoMarginPreferenceKey) var defaultPhotoMargin = false
    @Environment(\.dynamicTypeSize) private var dynamicTypeSize
    @Environment(\.horizontalSizeClass) private var horizontalSizeClass
    @Environment(\.accessibilityReduceMotion) var reduceMotion
    @Environment(\.displayScale) var displayScale
    @Environment(\.scenePhase) var scenePhase
    @State var viewModel: RawEditorViewModel
    @State var hdrDisplay = HDRDisplayState()
    @StateObject var photoPreviews = IOSPhotoPreviewLibrary()
    @State var coordinator: EditorCoordinator
    let testHooks: EditorTestHooks
    @State var photoComparisonControlBounds = CGRect.zero
    @ScaledMetric(relativeTo: .caption) var toolHeight = 44.0
    @ScaledMetric(relativeTo: .caption) var filmSize = 72.0
    @State var parameterContentHeight: CGFloat = 0
    @State var delayedActivityBannerVisible = false

    @MainActor
    init(
        viewModel: @autoclosure @escaping () -> RawEditorViewModel = RawEditorViewModel(),
        coordinator: @MainActor @autoclosure @escaping () -> EditorCoordinator? = nil,
        testHooks: EditorTestHooks = EditorTestHooks()
    ) {
        _viewModel = State(initialValue: viewModel())
        _coordinator = State(initialValue: coordinator() ?? EditorCoordinator())
        self.testHooks = testHooks
    }

    var body: some View {
        let _ = localizationLocale
        let _ = coordinator.attachIfNeeded(backend: viewModel)
        let root = editorNavigation
        let presented = applyEditorPresentation(to: root)
        let dataObserved = applyEditorDataObservers(to: presented)
        let draftObserved = applyEditorDraftObservers(to: dataObserved)
        let interactionObserved = applyEditorInteractionObservers(to: draftObserved)
        return applyEditorSheets(to: interactionObserved)
            .fullScreenCover(isPresented: $coordinator.showingCameraWorkspace, onDismiss: {
                guard let url = coordinator.cameraOriginalToOpen else { return }
                coordinator.cameraOriginalToOpen = nil
                requestSystemPhotoImport([url])
            }) {
                IOSCameraWorkspace(onOpenOriginal: { url in
                    coordinator.cameraOriginalToOpen = url
                    coordinator.showingCameraWorkspace = false
                }, onClose: { coordinator.showingCameraWorkspace = false })
            }
            .sheet(isPresented: $coordinator.showingProcessingContext) { processingContextSheet }
            .sheet(isPresented: $coordinator.showingRecentPhotos, onDismiss: finishRecentPhotos) {
                RecentPhotosView(
                    library: photoPreviews,
                    model: viewModel,
                    filter: $coordinator.recentPhotoFilter,
                    scrollID: $coordinator.recentPhotoScrollID,
                    open: { coordinator.recentPhotoToOpen = $0; coordinator.showingRecentPhotos = false },
                    importPhoto: { coordinator.recentImportRequested = true; coordinator.showingRecentPhotos = false },
                    protectedIdentityKeys: activeProtectedLocalCopyKeys,
                    cleanExtraStagingAllowed: canCleanTemporaryImportStaging,
                    isEditorBusy: editorBusy,
                    isCameraWorkspaceActive: coordinator.showingCameraWorkspace,
                    photoMargin: photoMarginPreferenceBinding
                )
            }
            .alert(L10n.text("无法重新打开照片"), isPresented: Binding(get: { coordinator.recentOpenError != nil }, set: { if !$0 { coordinator.recentOpenError = nil } })) {
                Button(L10n.text("从照片图库导入")) {
                    coordinator.recentOpenError = nil
                    requestEditorImport(file: false, recent: coordinator.recentFailedPhoto)
                    coordinator.recentFailedPhoto = nil
                }
                Button(L10n.text("从文件导入")) {
                    coordinator.recentOpenError = nil
                    requestEditorImport(file: true, recent: coordinator.recentFailedPhoto)
                    coordinator.recentFailedPhoto = nil
                }
                Button(L10n.text("取消"), role: .cancel) {
                    coordinator.recentOpenError = nil
                    coordinator.recentFailedPhoto = nil
                }
            } message: { Text(coordinator.recentOpenError ?? "") }
            .onChange(of: viewModel.importedPhotoRevision) { _, _ in
                recordRecentPhoto()
                restoreEditorDraft()
                viewModel.refreshInputProfileStatus(settings: coordinator.settings)
            }
            .onChange(of: viewModel.hslFrameRevision) { _, _ in cacheCurrentPhotoPreview() }
            .onChange(of: viewModel.adjustmentHistoryRevision) { _, _ in
                cacheCurrentPhotoPreview()
                if coordinator.showingRecentPhotos {
                    Task { await photoPreviews.reload(editDirectory: viewModel.editPersistence?.directory) }
                }
            }
            .onChange(of: editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.matchingProcessing, initial: true) { _, busy in photoPreviews.isEditorBusy = busy }
            .onOpenURL { requestSystemPhotoImport([$0]) }
            .onChange(of: editorBusy) { _, busy in
                if !busy { continueSystemPhotoImport() }
            }
    }

    private var editorNavigation: some View {
        NavigationStack {
            GeometryReader { geometry in
                editorWorkspace(size: geometry.size, accessibility: dynamicTypeSize.isAccessibilitySize)
                    .dropDestination(for: PhotoImportFile.self) { files, _ in
                        let urls = stageSystemPhotoImport(files)
                        guard !urls.isEmpty else { return false }
                        requestSystemPhotoImport(urls)
                        return true
                    }
            }
            .background(EditorToolBackGesture(
                enabled: toolWorkspaceOpen && !editorBusy && !draftExitPresented && adjustmentSheet == nil && !photoViewing.previewOnly,
                onBack: requestToolWorkspaceExit))
            .safeAreaInset(edge: .top) {
                if let batchModel, !showingBatchExport {
                    Button { coordinator.showingBatchExport = true } label: {
                        HStack {
                            Image(systemName: "square.stack.3d.up")
                            Text(L10n.format("查看批量任务 · %@ 张", String(describing: batchModel.job.targets.count)))
                            Spacer()
                            Image(systemName: "chevron.right")
                        }.font(.subheadline).padding(12)
                    }.background(Color(.secondarySystemBackground)).accessibilityIdentifier("batch.resume")
                }
            }
            .navigationTitle(toolWorkspaceOpen ? (localMasksSelected ? L10n.text("局部蒙版") : (spotHealSelected ? L10n.text("污点修复") : (settings.isHDREditing && currentEditorTool == .film ? L10n.text("外观") : currentEditorTool.title))) : viewModel.sourceDisplayName ?? "RawLab")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { editorToolbar }
            .toolbar((photoViewing.previewOnly || toolWorkspaceOpen) ? .hidden : .visible, for: .navigationBar)
            .toolbarBackground(Color(.secondarySystemBackground), for: .navigationBar)
            .toolbarBackground(.visible, for: .navigationBar)
        }
    }

    private func applyEditorPresentation<Content: View>(to content: Content) -> some View {
        // 同一宿主只注册一个文件窗口，避免 iPadOS 26 的照片入口被后一个导入器遮蔽。
        let importKind = coordinator.documentImportKind
        return content
        .preferredColorScheme(.dark)
        .tint(.yellow)
        .photosPicker(isPresented: $coordinator.showingPhotoImporter, selection: $coordinator.selectedPhotoItem,
                      matching: .images, preferredItemEncoding: .current, photoLibrary: .shared())
        .sheet(isPresented: $coordinator.showingPrivacy) {
            IOSSettingsView(
                photoPreviews: photoPreviews,
                editDirectory: viewModel.editPersistence?.directory,
                protectedIdentityKeys: activeProtectedLocalCopyKeys,
                cleanExtraStagingAllowed: canCleanTemporaryImportStaging,
                isEditorBusy: editorBusy,
                isCameraWorkspaceActive: coordinator.showingCameraWorkspace,
                externalPhotoMargin: photoMarginPreferenceBinding
            )
        }
        .sheet(isPresented: $coordinator.showingAbout) {
            NavigationStack {
                IOSAboutView(showsDismissButton: true)
            }
            .preferredColorScheme(.dark)
            .tint(.yellow)
        }
        .fileImporter(isPresented: $coordinator.showingDocumentImporter,
                      allowedContentTypes: importKind.contentTypes,
                      allowsMultipleSelection: importKind.allowsMultipleSelection) { result in
            switch importKind {
            case .photo: importFromFile(result)
            case .referencePhoto: importReferenceFromFile(result)
            case .looks: importLooks(result)
            }
        }
        .sheet(item: Binding<LookCompatibilityPresentation?>(
            get: { coordinator.pendingLookCompatibility.flatMap { $0.value as? LookCompatibilityPresentation } },
            set: { coordinator.pendingLookCompatibility = $0.map { EditorOpaquePresentation(value: $0) } }
        ), onDismiss: {
            let completion = coordinator.lookCompatibilityCompletion as? (LUTCompatibility?) -> Void
            let confirmed = coordinator.confirmedLookCompatibility as? LUTCompatibility
            coordinator.lookCompatibilityCompletion = nil
            coordinator.confirmedLookCompatibility = nil
            completion?(confirmed)
        }) { pending in
            IOSLUTCompatibilityView(source: pending.source, draft: pending.draft,
                initialPhoto: viewModel.sourceFile.map { file in
                    LUTPreviewSource(name: file.displayName, localURL: file.persistentLocalURL) { destination in
                        try file.withReadAccess { try FileManager.default.copyItem(at: $0, to: destination) }
                    }
                }) { result in
                coordinator.confirmedLookCompatibility = result
                coordinator.pendingLookCompatibility = nil
            }
        }
        .sheet(item: Binding<DCPImportOptionsPresentation?>(
            get: { coordinator.pendingDCPImportOptions.flatMap { $0.value as? DCPImportOptionsPresentation } },
            set: { coordinator.pendingDCPImportOptions = $0.map { EditorOpaquePresentation(value: $0) } }
        ), onDismiss: {
            let completion = coordinator.dcpImportOptionsCompletion as? (DCPImportOptions?) -> Void
            let options = coordinator.confirmedDCPImportOptions as? DCPImportOptions
            coordinator.dcpImportOptionsCompletion = nil
            coordinator.confirmedDCPImportOptions = nil
            completion?(options)
        }) { pending in
            IOSDCPImportOptionsView(source: pending.source, reason: pending.reason) { options in
                coordinator.confirmedDCPImportOptions = options
                coordinator.pendingDCPImportOptions = nil
            }
        }
        .sheet(item: Binding<XmpLookImportPresentation?>(
            get: { coordinator.pendingXmpLookImport.flatMap { $0.value as? XmpLookImportPresentation } },
            set: { coordinator.pendingXmpLookImport = $0.map { EditorOpaquePresentation(value: $0) } }
        ), onDismiss: {
            let completion = coordinator.xmpLookImportCompletion as? (Bool) -> Void
            let confirmed = coordinator.confirmedXmpLookImport ?? false
            coordinator.xmpLookImportCompletion = nil
            coordinator.confirmedXmpLookImport = nil
            completion?(confirmed)
        }) { pending in
            IOSXmpEnhancedProfileImportView(source: pending.source, conversion: pending.conversion) { accepted in
                coordinator.confirmedXmpLookImport = accepted
                coordinator.pendingXmpLookImport = nil
            }
        }
        .sheet(item: Binding<XmpParametricRoutePresentation?>(
            get: { coordinator.pendingXmpParametricRoute.flatMap { $0.value as? XmpParametricRoutePresentation } },
            set: { coordinator.pendingXmpParametricRoute = $0.map { EditorOpaquePresentation(value: $0) } }
        ), onDismiss: {
            let completion = coordinator.xmpParametricRouteCompletion as? (Bool) -> Void
            let confirmed = coordinator.confirmedXmpParametricRoute ?? false
            coordinator.xmpParametricRouteCompletion = nil
            coordinator.confirmedXmpParametricRoute = nil
            completion?(confirmed)
        }) { pending in
            IOSXmpParametricLookRoutingView(source: pending.source, inspection: pending.inspection) { routeToPresets in
                coordinator.confirmedXmpParametricRoute = routeToPresets
                coordinator.pendingXmpParametricRoute = nil
            }
        }
        .alert(L10n.text("重命名外观"), isPresented: $coordinator.showingLookRename) {
            TextField(L10n.text("外观名称"), text: $coordinator.renamedLUTName)
            Button(L10n.text("取消"), role: .cancel) { coordinator.cancelLookRename() }
            Button(L10n.text("保存")) { coordinator.completeLookRename() }
                .disabled(coordinator.renamedLUTName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ||
                          coordinator.renamedLUTName.trimmingCharacters(in: .whitespacesAndNewlines).rangeOfCharacter(from: .controlCharacters) != nil)
        }
        .alert(L10n.format("移除“%@”？", coordinator.deletingLook?.name ?? ""),
               isPresented: Binding(get: { coordinator.deletingLook != nil }, set: { if !$0 { coordinator.cancelLookDeletion() } }),
               presenting: coordinator.deletingLook) { _ in
            Button(L10n.text("移除"), role: .destructive) {
                coordinator.completeLookDeletion()
            }
            Button(L10n.text("取消"), role: .cancel) {
                coordinator.cancelLookDeletion()
            }
        } message: { _ in
            Text(L10n.text("将移除 RawLab 保存的外观副本，原始文件不会被删除。"))
        }
        .alert("RawLab", isPresented: Binding(
            get: { viewModel.statusMessage != nil },
            set: { if !$0, viewModel.statusMessage != nil { viewModel.statusMessage = nil } }
        )) {
            if let recover = viewModel.resetUnusableImportRecord {
                Button(L10n.text("重置全部调整"), role: .destructive) {
                    viewModel.statusMessage = nil
                    recover { restored in
                        settings = restored
                        if restored.isHDREditing {
                            coordinator.selectedGroup = .light
                            coordinator.selectedAdjustment = .exposure
                            coordinator.selectedHDRRenditionTool = nil
                            coordinator.selectedColorScienceTool = nil
                            coordinator.pointColorEyedropperEnabled = false
                        }
                    }
                }
                .accessibilityIdentifier("edits.resetUnusable")
            }
            if let retry = viewModel.retryLegacyX3fImport {
                Button(L10n.text("使用旧版显影重试")) { retry { settings = $0 } }
                    .accessibilityIdentifier("x3f.retryLegacy")
            }
            if viewModel.statusHasDiagnostics {
                Button(L10n.text("导出错误日志"), action: exportErrorDiagnostics)
                    .disabled(!canStartFileExport)
                    .accessibilityIdentifier("diagnostics.export.alert")
            }
            Button(L10n.text(viewModel.resetUnusableImportRecord == nil ? "关闭" : "取消"), role: .cancel) {
                viewModel.statusMessage = nil
            }
        } message: {
            ScrollView {
                Text(viewModel.statusMessage ?? "")
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            .frame(maxHeight: 320)
        }
    }

    private func applyEditorDataObservers<Content: View>(to content: Content) -> some View {
        content
        .onChange(of: coordinator.settings) { _, newValue in
            coordinator.handleSettingsChange(newValue)
        }
        .onChange(of: viewModel.adjustmentRestoredSettings) { _, restored in
            guard let restored else { return }
            settings = restored
            if restored.isHDREditing && !viewModel.quickPresetsVisible {
                coordinator.selectedGroup = .light
                coordinator.selectedAdjustment = .exposure
                coordinator.selectedHDRRenditionTool = nil
                coordinator.selectedColorScienceTool = nil
                coordinator.pointColorEyedropperEnabled = false
            } else {
                coordinator.normalizeHDRNavigation(isHDREditing: restored.isHDREditing)
            }
            viewModel.adjustmentRestoredSettings = nil
            viewModel.updatePreview(settings: restored, includeHistogram: true, quality: .final)
        }
        .onChange(of: coordinator.selectedPhotoItem) { _, newItem in
            guard let newItem else { return }
            handlePhotoItemSelection(newItem)
        }
        .onChange(of: viewModel.referenceSource) { _, source in
            if let source {
                coordinator.referenceView.pin(source)
            } else {
                coordinator.referenceView.close()
            }
        }
        .onChange(of: coordinator.photoViewing.enabled) { _, enabled in
            if !enabled {
                if viewModel.isReferenceViewActive {
                    viewModel.clearReferenceView(evictCache: true)
                }
                if coordinator.referenceView.isActive {
                    coordinator.referenceView.close()
                }
            }
        }
        .onChange(of: scenePhase) { _, phase in
            coordinator.handleScenePhaseChange(phase)
        }
        .onChange(of: defaultPhotoMargin, initial: true) { _, margin in
            if coordinator.photoViewing.photoMargin != margin {
                coordinator.photoViewing.photoMargin = margin
            }
        }
        .onChange(of: coordinator.photoViewing.photoMargin) { _, margin in
            if defaultPhotoMargin != margin {
                defaultPhotoMargin = margin
            }
        }
    }

    private func applyEditorDraftObservers<Content: View>(to content: Content) -> some View {
        content
        .onChange(of: coordinator.editorDraftSnapshot) { old, draft in
            coordinator.handleDraftSnapshotChange(old: old, draft: draft)
        }
        .onChange(of: coordinator.settings.inputProfile) { _, _ in
            viewModel.refreshInputProfileStatus(settings: coordinator.settings)
        }
        .onChange(of: coordinator.geometryDraftState) { _, _ in coordinator.syncGeometryDraft() }
        .onChange(of: coordinator.geometryDraft) { _, _ in coordinator.syncGeometryDraft() }
        .onChange(of: coordinator.lensDraft) { _, _ in coordinator.syncGeometryDraft() }
        .onChange(of: viewModel.sourceRevision) { _, _ in
            viewModel.clearLocalMaskOverlayCache()
            coordinator.resetForNewSource()
            photoComparisonControlBounds = .zero
            viewModel.refreshInputProfileStatus(settings: coordinator.settings)
        }
        .onChange(of: coordinator.localMasksSelected) { _, active in
            if active {
                refreshMaskOverlayIfNeeded(interactive: false)
            } else {
                viewModel.clearLocalMaskOverlayCache()
            }
        }
        .onChange(of: coordinator.selectedMaskLayerID) { _, _ in
            if coordinator.maskOverlayVisible && coordinator.maskOverlaySelectedLayerOnly {
                refreshMaskOverlayIfNeeded(interactive: false)
            }
        }
        .onChange(of: workingSettings.localMaskSettings) { _, _ in
            if coordinator.localMasksSelected && coordinator.maskOverlayVisible {
                refreshMaskOverlayIfNeeded(interactive: isAdjustingSlider)
            }
        }
        .onChange(of: viewModel.isBusy) { _, busy in
            if !busy, let current = viewModel.batchSelection.selection.current, current != viewModel.sourceIdentity?.key {
                viewModel.batchSelection.selection.returnToCollection()
            }
            if !busy && coordinator.photoImportTask == nil {
                coordinator.isImporting = false
                coordinator.photoImportRequestID = nil
            }
        }
        .onChange(of: viewModel.basePreviewImage) { _, image in
            if image == nil { coordinator.photoViewing.endTemporaryViewing() }
        }
        .onChange(of: coordinator.photoViewing.holdingBefore) { _, _ in
            testHooks.onHoldingBeforeChange?(self)
        }
        .onChange(of: coordinator.photoViewing.enabled || coordinator.photoViewing.holdingBefore || coordinator.inspection.monitorEnabled || !coordinator.inspection.anchors.isEmpty, initial: true) { _, needed in
            viewModel.setDetailNeedsBefore(needed)
        }
    }

    private func applyEditorInteractionObservers<Content: View>(to content: Content) -> some View {
        content
        .onChange(of: coordinator.geometrySelected) { _, active in
            if active {
                coordinator.photoViewing.sourceChanged()
                photoComparisonControlBounds = .zero
                // 裁切 controller 使用 fit 画布，进入时显式收敛唯一视口。
                coordinator.photoViewport = PhotoViewport()
            }
            if coordinator.isAdjustingSlider { setSliderEditing(false) }
        }
        .onChange(of: coordinator.lensSelected) { _, active in
            if active { coordinator.photoViewing.sourceChanged() }
        }
        .onChange(of: coordinator.selectedAdjustment) { _, _ in
            coordinator.cancelHSLTarget()
            coordinator.hslTargetEnabled = false
            coordinator.cancelCurveTarget()
            coordinator.curveTargetEnabled = false
            coordinator.wbEyedropperEnabled = false
            coordinator.wbProbeNotice = nil
            if coordinator.isAdjustingSlider { cancelSliderInteraction() }
            coordinator.cancelRulerFocus()
        }
        .onChange(of: coordinator.selectedHDRRenditionTool) { _, _ in
            coordinator.cancelHSLTarget()
            coordinator.hslTargetEnabled = false
            coordinator.cancelCurveTarget()
            coordinator.curveTargetEnabled = false
            coordinator.wbEyedropperEnabled = false
            coordinator.wbProbeNotice = nil
            coordinator.pointColorEyedropperEnabled = false
            if coordinator.isAdjustingSlider { cancelSliderInteraction() }
            coordinator.cancelRulerFocus()
        }
        .onChange(of: coordinator.selectedColorScienceTool) { _, _ in
            coordinator.cancelHSLTarget()
            coordinator.hslTargetEnabled = false
            coordinator.cancelCurveTarget()
            coordinator.curveTargetEnabled = false
            coordinator.wbEyedropperEnabled = false
            coordinator.wbProbeNotice = nil
            coordinator.pointColorEyedropperEnabled = false
            if coordinator.isAdjustingSlider { cancelSliderInteraction() }
            coordinator.cancelRulerFocus()
        }
        .onChange(of: coordinator.gradingZone) { _, _ in cancelSliderInteraction() }
        .onChange(of: coordinator.gradingGlobalSelected) { _, _ in cancelSliderInteraction() }
        .onChange(of: coordinator.hslChannel) { _, _ in
            coordinator.cancelHSLTarget()
            cancelSliderInteraction()
        }
        .onChange(of: coordinator.hslTargetEnabled) { _, _ in coordinator.photoViewing.endTemporaryViewing() }
        .onChange(of: coordinator.curveTargetEnabled) { _, _ in coordinator.photoViewing.endTemporaryViewing() }
        .onChange(of: coordinator.wbEyedropperEnabled) { _, _ in coordinator.photoViewing.endTemporaryViewing() }
        .onChange(of: coordinator.pointColorEyedropperEnabled) { _, _ in coordinator.photoViewing.endTemporaryViewing() }
        .onChange(of: coordinator.adjustmentFine) { _, _ in cancelSliderInteraction() }
        .onAppear {
            viewModel.loadLUTsIfNeeded()
            handleEditorAppear()
            testHooks.onAppear?(self)
        }
    }

    private func applyEditorSheets<Content: View>(to content: Content) -> some View {
        content
        .safeAreaInset(edge: .bottom, spacing: 0) {
            // Q3/Q4：快捷预设（无粘贴 Sheet）用非阻塞横幅展示提示，数秒后自动消失；
            // Sheet 打开时不显示横幅，提示保留在属性里，由 Sheet 内嵌提示行呈现。
            if viewModel.transferResultNotices.isEmpty || adjustmentSheet != nil {
                Color.clear.frame(height: 0)
            } else {
                Text(viewModel.transferResultNotices.joined(separator: "；"))
                    .font(.footnote)
                    .padding(.vertical, 8).padding(.horizontal, 12)
                    .frame(maxWidth: .infinity, alignment: .center)
                    .background(.bar)
                    .accessibilityIdentifier("adjustment.notices.banner")
                    .task {
                        try? await Task.sleep(nanoseconds: 4_000_000_000)
                        viewModel.transferResultNotices = []
                    }
            }
        }
        .sheet(item: $coordinator.adjustmentSheet, onDismiss: finishAdjustmentSheet) { kind in
            switch kind {
            case .presets, .presetSave:
                IOSAdjustmentPresetView(
                    model: viewModel,
                    settings: settings,
                    initialSave: kind == .presetSave,
                    initialXmpImport: coordinator.pendingXmpPresetImport,
                    onConsumeInitialXmpImport: { coordinator.pendingXmpPresetImport = nil },
                    onLibraryChanged: { coordinator.presetLibraryRevision = UUID() },
                    requestPhotoAction: queuePresetAction
                )
            case .presetApply:
                if let applyingPreset = coordinator.applyingPreset {
                    IOSAdjustmentTransferView(model: viewModel, kind: .paste, settings: settings, preset: applyingPreset)
                }
            default:
                IOSAdjustmentTransferView(model: viewModel, kind: kind, settings: settings)
            }
        }
        .sheet(isPresented: $coordinator.showingBatchSelection, onDismiss: finishBatchSelection) {
            IOSBatchSelectionView(model: viewModel, collection: viewModel.batchSelection, previews: photoPreviews, settings: settings,
                hasPendingBatch: batchModel != nil || coordinator.collectionBatchHandoff.hasPending, resolveDraft: resolveCollectionDraft,
                editPhoto: { coordinator.queuedCollectionEdit = $0; coordinator.showingBatchSelection = false },
                showExistingBatch: { coordinator.queuedCollectionExistingBatch = true; coordinator.showingBatchSelection = false },
                created: { job, journal, automaticallyStart in
                    let batch = BatchExportModel(job: job, journalStore: journal, editor: viewModel)
                    testHooks.onBatchModelCreated?(batch)
                    testHooks.onBatchHandoff?(automaticallyStart, scenePhase)
                    coordinator.collectionBatchHandoff.enqueue(batch,
                        automaticallyStart: automaticallyStart && scenePhase == .active)
                    if coordinator.showingBatchSelection { coordinator.showingBatchSelection = false }
                    else { finishBatchSelection() }
                })
        }
        .sheet(isPresented: $coordinator.showingBatchExport) {
            if let batchModel {
                BatchExportView(model: batchModel)
            }
        }
        .sheet(isPresented: $coordinator.showingSnapshots) {
            IOSSnapshotSheet(viewModel: viewModel, coordinator: coordinator, settings: $coordinator.settings)
                .preferredColorScheme(.dark)
        }
        .sheet(isPresented: $coordinator.showingReferenceRecentPicker) {
            IOSReferenceRecentPhotoSheet(viewModel: viewModel, coordinator: coordinator, photoPreviews: photoPreviews)
                .preferredColorScheme(.dark)
        }
        .sheet(isPresented: $coordinator.showingExportSize) {
            let format = coordinator.singleExportFormat
            let showColorSpace = !settings.isHDREditing && format.supportsExportColorSpace
            ExportSizeSheet(longEdge: $coordinator.exportLongEdge,
                            outputSharpening: $coordinator.exportOutputSharpening,
                            tiffCompression: $coordinator.exportTiffCompression,
                            exportColorSpace: $coordinator.exportColorSpace,
                            jpegQuality: $coordinator.exportJpegQuality,
                            includeLocation: $coordinator.exportIncludeLocation,
                            includeSerialNumbers: $coordinator.exportIncludeSerialNumbers,
                            format: format,
                            estimateState: format.supportsJpegSizeEstimation ? coordinator.exportSizeEstimateState : nil,
                            showOutputSharpening: format != .renderedDNG,
                            showTiffCompression: format == .tiff,
                            showColorSpace: showColorSpace,
                            showPrivacyOptions: format != .renderedDNG,
                            availableColorSpaces: ExportColorSpace.available(isHDR: settings.isHDREditing, format: format),
                            title: format == .renderedDNG ? "导出渲染型 DNG" :
                                format == .hdrHEIF ? format.title :
                                format == .tiff ? "16-bit TIFF" :
                                format == .png ? BatchOutputFormat.png.title : "保存当前照片") {
                coordinator.showingExportSize = false
                coordinator.clearExportSizeEstimate()
                if format == .renderedDNG {
                    exportDNG(longEdge: coordinator.exportLongEdge)
                } else {
                    exportPhoto(longEdge: coordinator.exportLongEdge,
                                format: format,
                                outputSharpening: coordinator.exportOutputSharpening,
                                tiffCompression: format == .tiff ? coordinator.exportTiffCompression : .deflate,
                                exportColorSpace: showColorSpace ? coordinator.exportColorSpace : .sRGB,
                                jpegQuality: coordinator.exportJpegQuality,
                                includeLocation: coordinator.exportIncludeLocation,
                                includeSerialNumbers: coordinator.exportIncludeSerialNumbers)
                }
            }
            .onAppear { scheduleExportSizeEstimate() }
            .onDisappear { coordinator.clearExportSizeEstimate() }
            .onChange(of: coordinator.exportLongEdge) { _, _ in scheduleExportSizeEstimate() }
            .onChange(of: coordinator.exportJpegQuality) { _, _ in scheduleExportSizeEstimate() }
            .onChange(of: coordinator.exportColorSpace) { _, _ in scheduleExportSizeEstimate() }
        }
        .sheet(item: $coordinator.fileExportRequest) { request in
            FileExportPicker(urls: request.urls) { exported in
                coordinator.fileExportRequest = nil
                if exported && request.recordsPhotoExport {
                    UsageAnalytics.shared.record(.exportCompleted)
                    // Q6（B1）：Files 另存成功 = 真实外部出口，登记源照片内容标识。
                    ExportEvidenceStore.shared.record(contentIdentifiers: request.evidenceIdentifiers)
                }
                if request.removeAfterExport {
                    for url in request.urls { try? FileManager.default.removeItem(at: url) }
                }
                viewModel.statusMessage = exported ? request.successMessage : request.cancelMessage
            }
            .interactiveDismissDisabled(!request.recordsPhotoExport)
        }
        .alert(L10n.text("离开前应用更改？"), isPresented: $coordinator.draftExitPresented) {
            Button(L10n.text("应用")) { finishDraftNavigation(apply: true) }
                .disabled(editorBusy || viewModel.previewRendering || viewModel.previewResizePending || viewModel.previewFailed || coordinator.isAdjustingSlider)
            Button(L10n.text("放弃修改"), role: .destructive) { finishDraftNavigation(apply: false) }
            Button(L10n.text("继续编辑"), role: .cancel) { cancelDraftNavigation() }
        }
        .alert(resetConfirmationTitle, isPresented: $coordinator.resetConfirmationPresented) {
            Button(L10n.text("重置"), role: .destructive) { confirmEditorReset() }
            Button(L10n.text("取消"), role: .cancel) { cancelEditorReset() }
        } message: { Text(resetConfirmationMessage) }
        .alert(L10n.text("恢复这张照片的旧调整？"), isPresented: $coordinator.showingLegacyAssetEdit) {
            Button(L10n.text("恢复旧调整")) { coordinator.finishLegacyAssetEditDecision(true) }
            Button(L10n.text("从原片开始"), role: .cancel) { coordinator.finishLegacyAssetEditDecision(false) }
        } message: { Text(L10n.text("旧版记录只有相册标识。确认当前照片与原来的照片一致后，可恢复旧调整。")) }
        .onDisappear {
            cancelSliderInteraction()
            _ = viewModel.saveCurrentSettings(settings)
            coordinator.photoViewing.endTemporaryViewing()
            cancelPhotoImport()
            InspectionSamplerCache.shared.clear()
            InspectionOverlayRenderer.shared.clear()
            testHooks.onDisappear?()
        }
    }

    private func handlePhotoItemSelection(_ newItem: PhotosPickerItem) {
        if coordinator.photoPickerKind == .referencePhoto {
            coordinator.photoPickerKind = .photo
            coordinator.selectedPhotoItem = nil
            let mode: PhotoComparisonMode = coordinator.referenceView.layoutMode == .wipe ? .wipe : .sideBySide
            if !coordinator.photoViewing.enabled || coordinator.photoViewing.preferredMode != mode {
                coordinator.photoViewing.selectMode(mode)
            }
            viewModel.pinExternalReference(from: newItem) {
                if let src = viewModel.referenceSource {
                    coordinator.referenceView.pin(src)
                }
            }
            return
        }
        coordinator.photoImportTask?.cancel()
        let requestID = UUID()
        coordinator.photoImportRequestID = requestID
        viewModel.cancelImageImport()
        coordinator.photoImportTask = Task {
            await importFromPhotoItem(newItem, requestID: requestID)
        }
    }

    private func importReferenceFromFile(_ result: Result<[URL], Error>) {
        coordinator.documentImportKind = .photo
        let urls = PhotoImportFile.fileURLs(from: (try? result.get()) ?? [])
        guard let url = urls.first else { return }
        let mode: PhotoComparisonMode = coordinator.referenceView.layoutMode == .wipe ? .wipe : .sideBySide
        if !coordinator.photoViewing.enabled || coordinator.photoViewing.preferredMode != mode {
            coordinator.photoViewing.selectMode(mode)
        }
        viewModel.pinExternalReference(fromFile: url) {
            if let src = viewModel.referenceSource {
                coordinator.referenceView.pin(src)
            }
        }
    }

    private func handleEditorAppear() {
        if !coordinator.checkedBatchRecovery {
            coordinator.checkedBatchRecovery = true
            recoverBatchExport()
        }
    }

    private var activeProtectedLocalCopyKeys: Set<String> {
        var keys = Set(viewModel.batchSelection.photos.keys)
        if viewModel.hasImage, let currentKey = viewModel.sourceIdentity?.key {
            keys.insert(currentKey)
        }
        if let batch = batchModel {
            keys.insert(batch.job.source.identity.key)
            for target in batch.job.targets {
                keys.insert(target.identity.key)
            }
        }
        return keys
    }

    private var canCleanTemporaryImportStaging: Bool {
        !viewModel.hasImage && viewModel.batchSelection.photos.isEmpty && batchModel == nil && !editorBusy
    }

    private var photoMarginPreferenceBinding: Binding<Bool> {
        Binding(
            get: { coordinator.photoViewing.photoMargin },
            set: { enabled in
                coordinator.photoViewing.photoMargin = enabled
                if defaultPhotoMargin != enabled {
                    defaultPhotoMargin = enabled
                }
            }
        )
    }
}

struct IOSSettingsView: View {
    @Environment(\.dismiss) private var dismiss
    @Environment(\.locale) private var localizationLocale
    @ObservedObject var photoPreviews: IOSPhotoPreviewLibrary
    var editDirectory: URL?
    var protectedIdentityKeys: Set<String> = []
    var cleanExtraStagingAllowed = false
    var isEditorBusy = false
    var isCameraWorkspaceActive = false
    var externalPhotoMargin: Binding<Bool>? = nil

    @AppStorage(L10n.preferenceKey) private var languagePreference = AppLanguage.system.rawValue
    @AppStorage("rawlab.adjustmentHaptics.enabled") private var adjustmentHapticsEnabled = true
    @AppStorage(EditorCoordinator.defaultPhotoMarginPreferenceKey) private var storedPhotoMargin = false

    @ObservedObject private var usage = UsageAnalytics.shared
    @ObservedObject private var diagnostics = DiagnosticCenter.shared
    @State private var userNote = ""
    @State private var copiedCode = false
    @State private var showingPreview = false
    @State private var previewText = ""
    @State private var exportedZipURL: URL?
    @State private var showingZipPicker = false
    @State private var shareZipURL: URL?
    @State private var exportedErrorLogURL: URL?
    @State private var showingErrorLogPicker = false
    @State private var errorLogNotice: String?

    @State private var editedThumbnailBytes: Int64 = 0
    @State private var localCopiesBytes: Int64 = 0
    @State private var cameraStagingBytes: Int64 = 0
    @State private var clearingCache = false
    @State private var cacheClearedNoticeVisible = false

    private var resolvedLocale: Locale {
        Locale(identifier: AppLanguage.resolve(preference: languagePreference, preferredLanguages: Locale.preferredLanguages).rawValue)
    }

    private var shouldCleanExtraStaging: Bool {
        cleanExtraStagingAllowed && protectedIdentityKeys.isEmpty && !isEditorBusy
    }

    private var photoMarginBinding: Binding<Bool> {
        Binding(
            get: { externalPhotoMargin?.wrappedValue ?? storedPhotoMargin },
            set: { enabled in
                storedPhotoMargin = enabled
                externalPhotoMargin?.wrappedValue = enabled
            }
        )
    }

    var body: some View {
        let _ = localizationLocale
        NavigationStack {
            Form {
                Section(L10n.text("通用")) {
                    Picker(L10n.text("语言"), selection: $languagePreference) {
                        ForEach(AppLanguage.allCases) { language in
                            Text(language.nativeName).tag(language.rawValue)
                        }
                    }
                    .accessibilityIdentifier("settings.language")

                    Toggle(L10n.text("调整触觉反馈"), isOn: $adjustmentHapticsEnabled)
                        .accessibilityIdentifier("settings.haptics")

                    Toggle(L10n.text("照片四周留白"), isOn: photoMarginBinding)
                        .accessibilityIdentifier("settings.photoMargin")
                }

                Section(L10n.text("隐私与诊断")) {
                    Toggle(
                        L10n.text("允许使用统计"),
                        isOn: Binding(get: { usage.isEnabled }, set: { usage.setEnabled($0) })
                    )
                    .disabled(!usage.isAvailable && !usage.isEnabled)
                    .accessibilityIdentifier("usage.consent")

                    Text(L10n.text(usage.statusKey))
                        .font(.footnote)
                        .foregroundStyle(.secondary)

                    Text(L10n.text("开启后，由阿里云处理功能使用次数，数据存储在中国大陆；SDK 可能采集设备标识、设备与系统信息、网络/IP、地区及会话信息。"))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                    Text(L10n.text("为统计活跃设备数，应用会在本机保存一个随机生成的安装标识，不含个人信息；关闭统计时一并删除。"))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                    Text(L10n.text("不采集照片、预览、文件名、路径、EXIF 或 AI 内容。关闭后停止新采集，已发出的请求无法撤回。"))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                    Link(
                        L10n.text("阿里云隐私政策"),
                        destination: URL(string: "https://terms.alicdn.com/legal-agreement/terms/privacy_policy_full/20240308104330389/20240308104330389.html")!
                    )
                    .font(.footnote)

                    Toggle(
                        L10n.text("记录详细诊断日志"),
                        isOn: Binding(
                            get: { diagnostics.isRecording },
                            set: { diagnostics.setRecordingEnabled($0) }
                        )
                    )
                    .accessibilityIdentifier("diagnostics.recording")

                    Text(L10n.text(diagnostics.statusSummaryKey))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                    Text(L10n.text("诊断包仅包含应用版本、系统环境、操作步骤摘要与错误代码，不包含照片内容、文件名或个人路径。"))
                        .font(.footnote)
                        .foregroundStyle(.secondary)

                    TextField(L10n.text("问题简述（选填，勿填个人隐私）"), text: $userNote)
                        .accessibilityIdentifier("diagnostics.note")

                    if let reportID = diagnostics.lastUploadedReportID {
                        VStack(alignment: .leading, spacing: 8) {
                            Text(L10n.format("诊断码：%@", reportID))
                                .font(.system(.body, design: .monospaced).bold())
                            Button(L10n.text(copiedCode ? "已复制" : "复制诊断码")) {
                                UIPasteboard.general.string = reportID
                                copiedCode = true
                            }
                            .accessibilityIdentifier("diagnostics.copyCode")
                        }
                    }

                    if let key = diagnostics.feedbackMessageKey {
                        Text(L10n.text(key))
                            .font(.footnote)
                            .foregroundStyle(diagnostics.feedbackIsError ? Color.red : Color.secondary)
                    }

                    if let errorLogNotice {
                        Text(errorLogNotice)
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }

                    Button(L10n.text("保存到设备…")) {
                        prepareZipExport(forShare: false)
                    }
                    .disabled((!diagnostics.hasExportableLogs && !diagnostics.isRecording) || diagnostics.isUploading)
                    .accessibilityIdentifier("diagnostics.saveZip")

                    Button(L10n.text("分享诊断包…")) {
                        prepareZipExport(forShare: true)
                    }
                    .disabled((!diagnostics.hasExportableLogs && !diagnostics.isRecording) || diagnostics.isUploading)
                    .accessibilityIdentifier("diagnostics.shareZip")

                    Button(L10n.text(diagnostics.isUploading ? "正在上传…" : "一键云端上传")) {
                        copiedCode = false
                        Task { _ = await diagnostics.uploadLogs(userNote: userNote) }
                    }
                    .disabled((!diagnostics.hasExportableLogs && !diagnostics.isRecording) || diagnostics.isUploading)
                    .accessibilityIdentifier("diagnostics.upload")

                    Button(L10n.text("预览日志")) {
                        previewText = (try? diagnostics.store.buildReportBundle(userNote: userNote))?.previewText
                            ?? L10n.text("暂无可导出的错误日志。")
                        showingPreview = true
                    }
                    .disabled(!diagnostics.hasExportableLogs && !diagnostics.isRecording)
                    .accessibilityIdentifier("diagnostics.preview")

                    if diagnostics.hasExportableLogs {
                        Button(L10n.text("清除日志"), role: .destructive) {
                            copiedCode = false
                            diagnostics.clearLogs()
                        }
                        .disabled(diagnostics.isUploading)
                        .accessibilityIdentifier("diagnostics.clear")
                    }

                    Button(L10n.text("导出错误日志")) {
                        prepareErrorLogExport()
                    }
                    .disabled(diagnostics.isUploading || showingZipPicker || showingErrorLogPicker || shareZipURL != nil)
                    .accessibilityIdentifier("diagnostics.export")
                }

                Section {
                    HStack(spacing: 12) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(L10n.text("已编辑缩略图缓存"))
                            Text(formatMegabytes(editedThumbnailBytes))
                                .font(.footnote.monospacedDigit())
                                .foregroundStyle(.secondary)
                                .accessibilityIdentifier("settings.cache.editedThumbnails.size")
                        }
                        Spacer(minLength: 0)
                        Button(L10n.text("清理缓存")) {
                            Task {
                                clearingCache = true
                                await photoPreviews.clearEditedPreviewCache()
                                await refreshAllCacheSizes()
                                clearingCache = false
                                cacheClearedNoticeVisible = true
                            }
                        }
                        .buttonStyle(.bordered)
                        .controlSize(.small)
                        .disabled(clearingCache)
                        .accessibilityIdentifier("settings.cache.editedThumbnails.clear")
                    }

                    HStack(spacing: 12) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(L10n.text("本机导入副本缓存"))
                            Text(formatMegabytes(localCopiesBytes))
                                .font(.footnote.monospacedDigit())
                                .foregroundStyle(.secondary)
                                .accessibilityIdentifier("settings.cache.localCopies.size")
                        }
                        Spacer(minLength: 0)
                        Button(L10n.text("清理本机副本")) {
                            Task {
                                clearingCache = true
                                await photoPreviews.clearLocalCopiesCache(
                                    preservingIdentityKeys: protectedIdentityKeys,
                                    extraStagingDirectory: PhotoImportFile.directory,
                                    cleanExtraStaging: shouldCleanExtraStaging,
                                    editDirectory: editDirectory
                                )
                                await refreshAllCacheSizes()
                                clearingCache = false
                                cacheClearedNoticeVisible = true
                            }
                        }
                        .buttonStyle(.bordered)
                        .controlSize(.small)
                        .disabled(clearingCache || isEditorBusy)
                        .accessibilityIdentifier("settings.cache.localCopies.clear")
                    }

                    HStack(spacing: 12) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(L10n.text("相机传输缓存"))
                            Text(formatMegabytes(cameraStagingBytes))
                                .font(.footnote.monospacedDigit())
                                .foregroundStyle(.secondary)
                                .accessibilityIdentifier("settings.cache.cameraStaging.size")
                        }
                        Spacer(minLength: 0)
                        Button(L10n.text("清理缓存")) {
                            Task {
                                clearingCache = true
                                await Task.detached(priority: .utility) {
                                    CameraOriginalStore.clearIdleStagingCache()
                                }.value
                                await refreshAllCacheSizes()
                                clearingCache = false
                                cacheClearedNoticeVisible = true
                            }
                        }
                        .buttonStyle(.bordered)
                        .controlSize(.small)
                        .disabled(clearingCache || isCameraWorkspaceActive)
                        .accessibilityIdentifier("settings.cache.cameraStaging.clear")
                    }

                    if cacheClearedNoticeVisible {
                        Text(L10n.text("已清理缓存。"))
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                            .accessibilityIdentifier("settings.cache.clearedFeedback")
                    }
                } header: {
                    Text(L10n.text("存储与缓存"))
                } footer: {
                    Text(L10n.text("清理不会删除原照片、编辑参数、预设或已导入的外观。"))
                }

                Section(L10n.text("智能助手")) {
                    Label(L10n.text("智能修图助手（v0.18 预留）"), systemImage: "sparkles")
                    Text(L10n.text("默认完全离线；未来开启自然语言修图建议或自定义 API Key 时在此配置，绝不上传原图。"))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                }

                Section {
                    NavigationLink {
                        IOSAboutView(showsDismissButton: false)
                    } label: {
                        Label(L10n.text("关于 RawLab"), systemImage: "info.circle")
                    }
                    .accessibilityIdentifier("settings.about.link")
                }
            }
            .navigationTitle(L10n.text("设置"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button(L10n.text("完成")) { dismiss() }.accessibilityIdentifier("usage.done")
                }
            }
            .onAppear { diagnostics.refreshState() }
            .task { await refreshAllCacheSizes() }
            .sheet(isPresented: $showingZipPicker, onDismiss: cleanupExportedZip) {
                if let url = exportedZipURL {
                    FileExportPicker(urls: [url]) { saved in
                        if saved { diagnostics.recordExportSuccess() }
                        showingZipPicker = false
                    }
                }
            }
            .sheet(isPresented: $showingErrorLogPicker, onDismiss: cleanupExportedErrorLog) {
                if let url = exportedErrorLogURL {
                    FileExportPicker(urls: [url]) { _ in
                        showingErrorLogPicker = false
                    }
                }
            }
            .sheet(
                isPresented: Binding(
                    get: { shareZipURL != nil },
                    set: { if !$0 { cleanupSharedZip() } }
                )
            ) {
                if let url = shareZipURL {
                    DiagnosticActivityShareView(items: [url])
                }
            }
            .sheet(isPresented: $showingPreview) {
                NavigationStack {
                    ScrollView {
                        Text(previewText)
                            .font(.system(.caption, design: .monospaced))
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(16)
                            .textSelection(.enabled)
                    }
                    .navigationTitle(L10n.text("预览日志"))
                    .navigationBarTitleDisplayMode(.inline)
                    .toolbar {
                        ToolbarItem(placement: .confirmationAction) {
                            Button(L10n.text("关闭")) { showingPreview = false }
                        }
                    }
                }
                .preferredColorScheme(.dark)
            }
        }
        .environment(\.locale, resolvedLocale)
        .preferredColorScheme(.dark)
        .tint(.yellow)
    }

    private func formatMegabytes(_ bytes: Int64) -> String {
        guard bytes > 0 else {
            return String(format: "%.1f MB", locale: resolvedLocale, 0.0)
        }
        let mb = Double(bytes) / 1_048_576.0
        if mb < 10 {
            return String(format: "%.2f MB", locale: resolvedLocale, mb)
        }
        return String(format: "%.1f MB", locale: resolvedLocale, mb)
    }

    private func refreshAllCacheSizes() async {
        async let edited = photoPreviews.editedPreviewCacheBytes()
        async let local = photoPreviews.localCopiesCacheBytes(
            preservingIdentityKeys: protectedIdentityKeys,
            extraStagingDirectory: PhotoImportFile.directory,
            cleanExtraStaging: shouldCleanExtraStaging
        )
        async let camera = Task.detached(priority: .utility) { () -> Int64 in
            guard let dir = try? CameraOriginalStore.stagingDirectory() else { return 0 }
            return IOSPhotoPreviewLibrary.directoryByteCount(at: dir)
        }.value
        editedThumbnailBytes = await edited
        localCopiesBytes = await local
        cameraStagingBytes = await camera
    }

    private func prepareErrorLogExport() {
        errorLogNotice = nil
        Task {
            do {
                let file = try await Task.detached(priority: .utility) {
                    try ErrorDiagnostics.app.makeExportFile()
                }.value
                guard let file else {
                    errorLogNotice = L10n.text("暂无可导出的错误日志。")
                    return
                }
                exportedErrorLogURL = file
                showingErrorLogPicker = true
            } catch {
                errorLogNotice = L10n.text("无法导出错误日志。")
            }
        }
    }

    private func prepareZipExport(forShare: Bool) {
        let note = userNote
        let store = diagnostics.store
        Task {
            do {
                let url = try await Task.detached(priority: .utility) {
                    try store.makeTemporaryZipFile(userNote: note, stopActiveRecording: true)
                }.value
                diagnostics.refreshState()
                if forShare {
                    shareZipURL = url
                } else {
                    exportedZipURL = url
                    showingZipPicker = true
                }
            } catch {
                diagnostics.recordExportFailure()
            }
        }
    }

    private func cleanupExportedZip() {
        if let url = exportedZipURL {
            try? FileManager.default.removeItem(at: url)
            exportedZipURL = nil
        }
    }

    private func cleanupExportedErrorLog() {
        if let url = exportedErrorLogURL {
            try? FileManager.default.removeItem(at: url)
            exportedErrorLogURL = nil
        }
    }

    private func cleanupSharedZip() {
        if let url = shareZipURL {
            try? FileManager.default.removeItem(at: url)
            shareZipURL = nil
        }
    }
}

struct IOSAboutView: View {
    @Environment(\.dismiss) private var dismiss
    @Environment(\.locale) private var localizationLocale
    var showsDismissButton = false

    private var currentVersion: String {
        Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "unknown"
    }

    private static func resolveBundleIcon(bundle: Bundle = .main) -> UIImage? {
        for key in ["CFBundleIcons", "CFBundleIcons~ipad"] {
            if let icons = bundle.infoDictionary?[key] as? [String: Any],
               let primary = icons["CFBundlePrimaryIcon"] as? [String: Any] {
                if let files = primary["CFBundleIconFiles"] as? [String],
                   let iconName = files.last,
                   let image = UIImage(named: iconName, in: bundle, compatibleWith: nil) {
                    return image
                }
                if let iconName = primary["CFBundleIconName"] as? String,
                   let image = UIImage(named: iconName, in: bundle, compatibleWith: nil) {
                    return image
                }
            }
        }
        return UIImage(named: "AppIcon", in: bundle, compatibleWith: nil)
    }

    var body: some View {
        let _ = localizationLocale
        Form {
            Section {
                HStack(spacing: 14) {
                    if let icon = Self.resolveBundleIcon() {
                        Image(uiImage: icon)
                            .resizable()
                            .scaledToFit()
                            .frame(width: 48, height: 48)
                            .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
                            .overlay {
                                RoundedRectangle(cornerRadius: 12, style: .continuous)
                                    .strokeBorder(Color.white.opacity(0.12), lineWidth: 0.5)
                            }
                            .accessibilityHidden(true)
                    } else {
                        Text("R")
                            .font(.system(size: 24, weight: .bold, design: .rounded))
                            .foregroundStyle(.yellow)
                            .frame(width: 48, height: 48)
                            .background(Color(white: 0.14), in: RoundedRectangle(cornerRadius: 12, style: .continuous))
                            .overlay {
                                RoundedRectangle(cornerRadius: 12, style: .continuous)
                                    .strokeBorder(Color.white.opacity(0.12), lineWidth: 1)
                            }
                            .accessibilityHidden(true)
                    }
                    VStack(alignment: .leading, spacing: 4) {
                        Text("RawLab")
                            .font(.headline)
                        Text("v\(currentVersion)")
                            .font(.subheadline.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                }
                .padding(.vertical, 4)
            }

            Section {
                Link(destination: URL(string: "https://github.com/dancancer/RawLab")!) {
                    HStack {
                        Label(L10n.text("GitHub 仓库"), systemImage: "chevron.left.forwardslash.chevron.right")
                        Spacer()
                        Image(systemName: "arrow.up.right")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                }
                .accessibilityIdentifier("about.github")

                Link(destination: URL(string: "https://www.xiaohongshu.com/user/profile/6474b1560000000010037c8e")!) {
                    HStack {
                        Label(L10n.text("作者的小红书主页"), systemImage: "person.crop.circle")
                        Spacer()
                        Image(systemName: "arrow.up.right")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                }
                .accessibilityIdentifier("about.xiaohongshu")
            }
        }
        .navigationTitle(L10n.text("关于 RawLab"))
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            if showsDismissButton {
                ToolbarItem(placement: .confirmationAction) {
                    Button(L10n.text("完成")) { dismiss() }
                        .accessibilityIdentifier("about.done")
                }
            }
        }
    }
}

private struct DiagnosticActivityShareView: UIViewControllerRepresentable {
    let items: [Any]

    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: items, applicationActivities: nil)
    }

    func updateUIViewController(_ uiViewController: UIActivityViewController, context: Context) {}
}

#Preview {
    ContentView()
}
