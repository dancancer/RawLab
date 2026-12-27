import RawLabKit
import RawLabNative
import SwiftUI
import AppKit

struct ObservationBoundary<Content: View>: View {
    let content: () -> Content
    init(@ViewBuilder _ content: @escaping () -> Content) { self.content = content }
    var body: some View { content() }
}

extension EditorView {
    func loadPhotoInformation() async {
        photoInformation = nil
        guard let file = model.file else { return }
        let info: PhotoInformation? = await Task.detached(priority: .utility) {
            PhotoInformation.read(file)
        }.value
        if !Task.isCancelled && model.file == file {
            photoInformation = info
        }
    }

    func openCommandLineSample() {
        let args = CommandLine.arguments
        if let index = args.firstIndex(of: "--sample"), args.indices.contains(index + 1) {
            model.open(URL(fileURLWithPath: args[index + 1]))
        }
    }

    @ToolbarContentBuilder var editorToolbar: some ToolbarContent {
        ToolbarItemGroup(placement: .navigation) {
            Button { workspaceLayout.toggleLibrary(width: windowWidth) } label: { Image(systemName: "sidebar.left").activeTint(showFiles) }
                .help(L10n.text("显示或收起文件树")).accessibilityLabel(L10n.text("文件树"))
                .accessibilityValue(showFiles ? L10n.text("已展开") : L10n.text("已收起"))
                .accessibilityIdentifier("workspace.library.toggle").disabled(workspaceLayout.mode == .preview)
            Button(action: model.openPanel) { Image(systemName: "folder") }
                .help(L10n.text("打开照片")).accessibilityLabel(L10n.text("打开照片")).disabled(model.exporting || model.isAgentTakeoverLocked)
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
                    .disabled(model.file == nil || model.missingFilm || model.missingMasterRecipe || model.isAgentTakeoverLocked)
                Button(L10n.text("粘贴调整…")) { model.requestAdjustmentSheet(.paste) }.disabled(model.adjustmentClipboard == nil || model.isEditingLocked)
                Divider()
                Button(L10n.text("导入调整参数 JSON…")) { model.importAdjustmentTransferPanel() }
                    .disabled(!model.canImportAdjustmentTransfer || model.isEditingLocked)
                Button(L10n.text("导出调整参数 JSON…")) { model.exportAdjustmentTransferPanel() }
                    .disabled(!model.canExportAdjustmentTransfer || model.missingFilm || model.missingMasterRecipe)
                Divider()
                Button(L10n.text("撤销"), action: model.undoStep).disabled(!model.canUndoStep)
                Button(L10n.text("重做"), action: model.redoAdjustment).disabled(!model.canRedoAdjustment)
                Button(L10n.text("本次会话历史…")) { model.requestAdjustmentSheet(.history) }
                    .disabled(model.isAgentTakeoverLocked)
                Divider()
                Button(L10n.text("直方图")) { openHistogram() }
                    .disabled(!model.hasResult || !showsPhotoWorkspace)
                Toggle(L10n.text("显示裁切提示"), isOn: $clipping)
                    .disabled(!model.hasResult || model.geometryDraft != nil || !showsPhotoWorkspace)
                Button(L10n.text(model.batchSelection.current == nil ? "批量编辑…" : "返回选片集合"), action: openCollection)
                    .accessibilityIdentifier("collection.open")
                    .disabled(model.isAgentTakeoverLocked)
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
                Toggle(L10n.text("专业示波器"), isOn: Binding(
                    get: { model.scopesPanelExpanded },
                    set: { model.setScopesPanelExpanded($0) }
                ))
                    .accessibilityIdentifier("scopes.menuToggle")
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
                    .activeTint(model.inspection.overlay != .none || model.inspection.monitorEnabled || model.inspection.pinModeEnabled || model.inspection.focusPointOverlayEnabled || model.scopesPanelExpanded)
            }
                .help(L10n.text("观察层"))
                .accessibilityLabel(L10n.text("观察层"))
                .accessibilityIdentifier("inspection.menu")
                .disabled(!model.hasResult || model.geometryDraft != nil || !showsPhotoWorkspace)
            Button { model.inspection.toggleNeutralGray50() } label: {
                Image(systemName: "square.lefthalf.filled")
                    .activeTint(model.inspection.overlay == .neutralGray50)
            }
                .help(L10n.text("50% 中性灰"))
                .accessibilityLabel(L10n.text("50% 中性灰"))
                .accessibilityIdentifier("inspection.gray50")
                .disabled(!model.hasResult || model.geometryDraft != nil || !showsPhotoWorkspace)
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
                Button(L10n.text("从松鸦找修过的参考…")) {
                    openPinejayReferencePopover()
                }
                .disabled(!canOpenPinejayReference)
                .help(pinejayReferenceUnavailableReason ?? L10n.text("从松鸦找修过的参考"))
                .accessibilityIdentifier("compare.pinejayReference")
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
                .accessibilityIdentifier("compare.toggle").disabled(!model.hasResult || !model.canComparePreview || !showsPhotoWorkspace)
                .popover(isPresented: pinejayReferencePopoverBinding, arrowEdge: .bottom) {
                    PinejayReferencePopover(
                        pinejay: pinejay,
                        model: model,
                        onSelectReference: { kind in
                            viewing.selectReference(kind)
                        },
                        onClose: {
                            pinejay.referenceFinder.close()
                        }
                    )
                }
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
                .disabled(!model.hasResult || model.geometryDraft != nil || !showsPhotoWorkspace)
            Button(action: toggleInspector) { Image(systemName: "sidebar.right").activeTint(showInspector) }
                .help(showInspector ? L10n.text("收起调整栏") : L10n.text("展开调整栏"))
                .accessibilityLabel(L10n.text("调整栏")).accessibilityValue(showInspector ? L10n.text("已展开") : L10n.text("已收起"))
                .accessibilityIdentifier("workspace.inspector.toggle")
                .disabled(model.file == nil || workspaceLayout.mode != .editing)
            Button {
                model.agentController.assistantSidebarOpen.toggle()
            } label: {
                Image(systemName: "sparkles").activeTint(model.agentController.assistantSidebarOpen)
            }
                .help(L10n.text("暗房助手")).accessibilityLabel(L10n.text("暗房助手"))
                .accessibilityIdentifier("toolbar.agent.assistant")
                .disabled(model.file == nil || model.geometryDraft != nil || !showsPhotoWorkspace || model.isExternalTakeoverActive)
            Menu {
                ForEach(ExportFormat.available(isHDR: model.isHDREditing)) { format in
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
            .disabled((model.file == nil && model.batch == nil) || !showsPhotoWorkspace || model.isAgentTakeoverLocked)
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
            WorkspacePillLabel(title: title, symbol: symbol, active: active)
        }.buttonStyle(.plain).help(title)
            .accessibilityLabel(title).accessibilityIdentifier("workspace.mode.\(mode.rawValue)")
            .accessibilityAddTraits(active ? .isSelected : [])
            .disabled(model.exporting || model.importing || (mode == .preview && !model.hasResult))
    }

    func switchWorkspace(to mode: MacWorkspaceMode) {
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

    func openWorkspacePhoto(_ url: URL) {
        guard !model.isAgentTakeoverLocked else { return }
        model.updateBrowsingFolderPhotos(browser.folder?.photos)
        model.open(url)
        if model.file?.standardizedFileURL == url.standardizedFileURL, !model.geometryDraftDeparturePending {
            workspaceLayout.photoOpened()
        }
    }

    func addToCollection(_ urls: [URL]) {
        guard !urls.isEmpty else { return }
        model.prepareCollectionSource {
            let accepted = model.addCollectionPhotos(urls, selectExisting: true)
            browser.removeSelection(accepted)
            pinejay.removePhotoSelection(accepted.compactMap { model.remotePhoto(for: $0)?.photoID })
            openWindow(id: "batch-selection")
        }
    }

    private func openCollection() {
        if model.batchSelection.current != nil { model.returnToBatchSelection { openWindow(id: "batch-selection") } }
        else { openWindow(id: "batch-selection") }
    }

    var resetMenu: some View {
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

    var resetConfirmationTitle: String {
        switch model.resetConfirmationScope {
        case .all: return L10n.text("重置全部调整？")
        case .group(let group): return L10n.format("重置%@组？", group.title)
        case .allGrading, .tool(.colorGrading): return L10n.text("重置颜色分级")
        case .hslAll, .tool(.hsl): return L10n.text("重置全部 HSL？")
        default: return L10n.text("重置调整")
        }
    }

    var resetConfirmationMessage: String {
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

    var pinejayReferenceUnavailableReason: String? {
        if model.activeRemotePhoto == nil {
            return L10n.text("仅对从松鸦打开的照片可用。")
        }
        if !pinejay.connection.isConnected || pinejay.connection.sessionExpired {
            return L10n.text("请先连接松鸦图库。")
        }
        if model.geometryDraft != nil {
            return L10n.text("请先应用或放弃几何草稿。")
        }
        return nil
    }

    var canOpenPinejayReference: Bool {
        pinejayReferenceUnavailableReason == nil
    }

    var pinejayReferencePopoverBinding: Binding<Bool> {
        Binding(
            get: { pinejay.referenceFinder.isOpen },
            set: { open in
                if !open {
                    pinejay.referenceFinder.close()
                }
            }
        )
    }

    func openPinejayReferencePopover() {
        guard canOpenPinejayReference, let activeRemote = model.activeRemotePhoto else { return }
        pinejay.referenceFinder.open(for: activeRemote)
    }

    func openHistogram() {
        guard model.result != nil && showsPhotoWorkspace else { return }
        if showInspector { histogramExpanded = true }
        else { showsHistogram = true }
    }

    func toggleInspector() {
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
}

// 工具栏开关的开启状态：macOS 26 的工具栏不理会 .tint，开启时直接把图标染成黄色
extension View {
    @ViewBuilder func activeTint(_ active: Bool) -> some View {
        if active { foregroundStyle(Color.yellow) } else { self }
    }
}
