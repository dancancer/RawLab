import RawLabKit
import SwiftUI
import UIKit

extension ContentView {
    var mobileEditorGroups: [EditorAdjustmentGroup] {
        EditorLayoutPolicy.mobileEditorGroups(isHDREditing: settings.isHDREditing)
    }
    var mobileEditorGroupItems: [MobileEditorGroupItem] {
        EditorLayoutPolicy.mobileEditorGroupItems(isHDREditing: settings.isHDREditing)
    }
    var mobileEditorTools: [EditorToolSelection] {
        let tools = EditorLayoutPolicy.mobileEditorTools(for: selectedGroup)
        guard selectedGroup == .detail else { return tools }
        return coordinator.showsCaptureSharpeningToolEntry ? tools : tools.filter { $0 != .captureSharpening }
    }

    var editorToolHeight: CGFloat {
        EditorLayoutPolicy.editorToolHeight(
            accessibility: UIApplication.shared.preferredContentSizeCategory.isAccessibilityCategory,
            bodyLineHeight: UIFont.preferredFont(forTextStyle: .body).lineHeight,
            standardHeight: toolHeight
        )
    }

    func editorToolRowHeight(width: CGFloat, accessibility: Bool) -> CGFloat {
        guard accessibility else { return editorToolHeight }
        let font = UIFont.preferredFont(forTextStyle: .body)
        let titles = EditorAdjustmentRules.tools(selectedGroup).map(\.title) + [L10n.text("透视"), L10n.text("我的预设")]
        let height = titles.map { title in
            (title as NSString).boundingRect(with: CGSize(width: max(44, width - 79), height: .greatestFiniteMagnitude),
                options: [.usesLineFragmentOrigin, .usesFontLeading], attributes: [.font: font], context: nil).height
        }.max() ?? 0
        return max(editorToolHeight, ceil(height) + 16)
    }

    private func editorToolStripHeight(width: CGFloat, accessibility: Bool) -> CGFloat {
        editorToolRowHeight(width: width, accessibility: accessibility) + (viewModel.quickPresetsVisible ? 0 : editorToolHeight)
    }

    var groupNavigationButtonWidth: CGFloat {
        let font = UIFont.preferredFont(forTextStyle: .caption1)
        return MobileEditorGroupItem.allPossibleCases.map { item in
            for width in stride(from: CGFloat(44), through: 240, by: 2) {
                if groupTextMetrics(item.title, width: width, font: font).lines <= 2 { return width }
            }
            return CGFloat(240)
        }.max() ?? 44
    }

    var groupNavigationButtonHeight: CGFloat {
        let font = UIFont.preferredFont(forTextStyle: .caption1)
        let width = groupNavigationButtonWidth
        let textHeight = MobileEditorGroupItem.allPossibleCases.map {
            groupTextMetrics($0.title, width: width, font: font, lineLimit: 2).height
        }.max() ?? 0
        return max(44, ceil(textHeight) + 8)
    }

    var singleLineGroupNavigationHeight: CGFloat {
        EditorLayoutPolicy.singleLineGroupNavigationHeight(
            captionLineHeight: UIFont.preferredFont(forTextStyle: .caption1).lineHeight
        )
    }

    private func groupTextMetrics(_ title: String, width: CGFloat, font: UIFont,
                                  lineLimit: Int = 0) -> (lines: Int, height: CGFloat) {
        let storage = NSTextStorage(string: title, attributes: [.font: font])
        let layout = NSLayoutManager()
        let container = NSTextContainer(size: CGSize(width: width - 8, height: .greatestFiniteMagnitude))
        container.lineFragmentPadding = 0
        container.maximumNumberOfLines = lineLimit
        storage.addLayoutManager(layout)
        layout.addTextContainer(container)
        var lines = 0
        layout.enumerateLineFragments(forGlyphRange: layout.glyphRange(for: container)) { _, _, _, _, stop in
            lines += 1
            if lines > 2 { stop.pointee = true }
        }
        return (lines, layout.usedRect(for: container).height)
    }

    private func scrollsToolsWithParameters(size: CGSize, accessibility: Bool) -> Bool {
        EditorLayoutPolicy.scrollsToolsWithParameters(
            width: size.width,
            height: size.height,
            accessibility: accessibility,
            bodyLineHeight: UIFont.preferredFont(forTextStyle: .body).lineHeight,
            groupButtonHeight: groupNavigationButtonHeight,
            toolStripHeight: editorToolStripHeight(width: size.width, accessibility: accessibility)
        )
    }

    private func panelMaxHeightBudget(size: CGSize, side: Bool, accessibility: Bool) -> CGFloat {
        CGFloat(EditorLayoutPolicy.curvePanelHeightBudget(totalHeight: size.height, side: side, accessibility: accessibility))
    }

    private func resolvedParameterPanelHeight(size: CGSize, accessibility: Bool) -> Double {
        let base = EditorLayoutPolicy.parameterPanelHeight(
            measuredHeight: parameterContentHeight, totalHeight: size.height, accessibility: accessibility
        )
        guard currentWorkspaceTool == .standard(.adjustment(.toneCurve)) else { return base }
        return min(base, EditorLayoutPolicy.curvePanelHeightBudget(totalHeight: size.height, side: false, accessibility: accessibility))
    }

    func editorWorkspace(size: CGSize, accessibility: Bool) -> some View {
        let side = EditorLayoutPolicy.usesSidePanel(width: size.width, height: size.height, accessibility: accessibility)
        let layout = side ? AnyLayout(HStackLayout(spacing: 0)) : AnyLayout(VStackLayout(spacing: 0))
        let panelWidth = EditorLayoutPolicy.sidePanelWidth(totalWidth: size.width)
        let isTool = toolWorkspaceOpen || viewModel.quickPresetsVisible
        let parameterHeight = resolvedParameterPanelHeight(size: size, accessibility: accessibility)
        return layout {
            previewSection
                .overlay(alignment: .bottom) {
                    if viewModel.hasImage && !photoViewing.previewOnly {
                        VStack(spacing: 8) {
                            if let notice = coordinator.toolNoticeMessage {
                                Text(notice)
                                    .font(.caption)
                                    .foregroundStyle(.white)
                                    .padding(.horizontal, 12).padding(.vertical, 6)
                                    .background(Color.black.opacity(0.75), in: Capsule())
                                    .overlay { Capsule().strokeBorder(Color.white.opacity(0.14), lineWidth: 1) }
                                    .accessibilityIdentifier("editor.tool.notice")
                            }
                            workspaceActions
                        }
                        .padding(.horizontal, 8)
                        .padding(.bottom, 8)
                    }
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            if viewModel.hasImage {
                Divider().opacity(photoViewing.previewOnly ? 0 : 1)
                VStack(spacing: 0) {
                    if !isTool {
                        let isLocalGroup = coordinator.localGroupSelected && !settings.isHDREditing
                        let itemCount = isLocalGroup ? 2 : (mobileEditorTools.count + (selectedGroup == .looks ? 1 : 0))
                        ScrollView(showsIndicators: EditorLayoutPolicy.toolGridShowsScrollIndicators(side: side, accessibility: accessibility, itemCount: itemCount)) {
                            LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 4), count: EditorLayoutPolicy.toolGridColumns(accessibility: accessibility)), spacing: 4) {
                                if isLocalGroup {
                                    localWorkspaceTile(
                                        title: L10n.text("局部蒙版"),
                                        symbol: "theatermask.and.paintbrush",
                                        modified: !settings.isHDREditing && !workingSettings.localMaskSettings.isEmpty,
                                        accessibility: accessibility,
                                        identifier: "tool.localMasks",
                                        tool: .localMasks
                                    )
                                    localWorkspaceTile(
                                        title: L10n.text("污点修复"),
                                        symbol: "bandage",
                                        modified: !settings.isHDREditing && !workingSettings.spotHealSettings.isEmpty,
                                        accessibility: accessibility,
                                        identifier: "tool.spotHeal",
                                        tool: .spotHeal
                                    )
                                } else {
                                    ForEach(mobileEditorTools, id: \.self) { tool in
                                        let disabledByMode = (settings.isHDREditing && !supportsHDR(tool)) ||
                                            (tool == .lens && usesNormalX3f) ||
                                            (tool == .adjustment(.temperature) && !settings.isHDREditing &&
                                                ((viewModel.sourceKind == .raw && viewModel.rawWhiteBalance == nil) ||
                                                 (viewModel.sourceKind == .raster && workingSettings.hasLegacyRecipeTint)))
                                        let tileTitle = settings.isHDREditing && tool == .film ? L10n.text("外观") : tool.title
                                        ZStack {
                                            Button { coordinator.geometryPerspective = false; coordinator.geometryRotation = false; selectEditorTool(tool) } label: {
                                                VStack(spacing: 4) {
                                                    Image(systemName: tool.symbol).font(.system(size: 21)).frame(height: 24)
                                                    Text(tileTitle).font(.caption).multilineTextAlignment(.center)
                                                    Circle().fill(resetModified(.tool(tool)) ? Color.yellow : .clear).frame(width: 3, height: 3)
                                                }.frame(maxWidth: .infinity, minHeight: EditorLayoutPolicy.toolGridMinRowHeight(accessibility: accessibility)).contentShape(Rectangle())
                                            }
                                            .buttonStyle(.plain)
                                            .disabled(editorBusy || disabledByMode)
                                            .opacity(!editorBusy && disabledByMode ? 0.38 : 1)
                                            .accessibilityLabel(tileTitle).accessibilityValue(editorToolAccessibilityValue(tool))
                                            .accessibilityIdentifier("tool.\(tool.stableID)")
                                            if disabledByMode, !editorBusy, let reason = toolUnavailableReason(tool) {
                                                Color.clear
                                                    .contentShape(Rectangle())
                                                    .onTapGesture { coordinator.showToolNotice(reason) }
                                                    .accessibilityHidden(true)
                                            }
                                        }
                                    }
                                    if selectedGroup == .looks {
                                        Button(action: showQuickPresets) {
                                            VStack(spacing: 4) {
                                                Image(systemName: "bookmark").font(.system(size: 21)).frame(height: 24)
                                                Text(L10n.text("我的预设")).font(.caption).multilineTextAlignment(.center)
                                                Circle().fill(Color.clear).frame(width: 3, height: 3)
                                            }.frame(maxWidth: .infinity, minHeight: EditorLayoutPolicy.toolGridMinRowHeight(accessibility: accessibility)).contentShape(Rectangle())
                                        }
                                        .buttonStyle(.plain)
                                        .disabled(editorBusy)
                                        .accessibilityLabel(L10n.text("我的预设"))
                                        .accessibilityIdentifier("tool.presets")
                                    }
                                }
                            }.padding(.horizontal, 8).padding(.vertical, 4)
                        }.frame(height: EditorLayoutPolicy.toolGridHeight(side: side, accessibility: accessibility, itemCount: itemCount).map { CGFloat($0) })
                            .animation(reduceMotion ? nil : .easeOut(duration: 0.16), value: isLocalGroup ? "local" : selectedGroup.rawValue)
                            .accessibilityIdentifier("editor.tools")
                        groupNavigation(side: false, singleLine: true, availableWidth: side ? panelWidth : size.width)
                    } else {
                        let metrics = EditorPanelLayoutMetrics(
                            width: size.width,
                            height: size.height,
                            accessibility: accessibility,
                            buttonWidth: groupNavigationButtonWidth,
                            buttonHeight: groupNavigationButtonHeight,
                            scrollTools: scrollsToolsWithParameters(size: size, accessibility: accessibility),
                            sideWidth: panelWidth,
                            side: side
                        )
                        let maxBudget = panelMaxHeightBudget(size: size, side: side, accessibility: accessibility)
                        ScrollView(.vertical) {
                            adjustmentPanel
                                .environment(\.editorUsesSidePanel, side)
                                .environment(\.editorPanelAvailableWidth, side ? panelWidth : size.width)
                                .environment(\.editorPanelMaxHeight, maxBudget)
                                .onGeometryChange(for: CGFloat.self) { ceil($0.size.height) } action: { parameterContentHeight = $0 }
                        }
                        .id("\(currentWorkspaceTool.stableID).\(coordinator.geometryPerspective).\(coordinator.geometryRotation).\(viewModel.quickPresetsVisible)")
                        .frame(height: side ? nil : parameterHeight)
                        .modifier(OptionalGeometryObserver(action: testHooks.onPanelLayout.map { hook in
                            { frame in hook(frame, metrics) }
                        }))
                        .accessibilityIdentifier("editor.panel")
                        if toolWorkspaceOpen {
                            if !(localMasksSelected && coordinator.objectSelect.state.isOpen) {
                                Divider()
                                editorDraftActions.padding(.horizontal, 8)
                            }
                        } else {
                            Button(L10n.text("关闭"), action: closeQuickPresets).frame(minHeight: 44)
                        }
                    }
                }
                .frame(width: side ? panelWidth : nil, height: photoViewing.previewOnly ? 0 : nil)
                .opacity(photoViewing.previewOnly ? 0 : 1).allowsHitTesting(!photoViewing.previewOnly)
                .accessibilityHidden(photoViewing.previewOnly)
                .frame(maxHeight: side ? .infinity : nil, alignment: .top)
                .background(Color(.secondarySystemBackground))
            }
        }.background(Color(.systemBackground))
    }

    var workspaceActions: some View {
        HStack(spacing: 8) {
            HStack(spacing: 0) {
                Button { if toolWorkspaceOpen { undoEditorDraft() } else { requestAdjustmentAction(.undo) } } label: { Image(systemName: "arrow.uturn.backward").font(.system(size: 19)).frame(width: 44, height: 44).contentShape(Rectangle()) }
                    .disabled((toolWorkspaceOpen ? !coordinator.canUndoEditorDraft : !viewModel.canUndoAdjustment) || editorBusy)
                    .accessibilityLabel(L10n.text("撤销")).accessibilityIdentifier("editor.draft.undo")
                Button { if toolWorkspaceOpen { redoEditorDraft() } else { requestAdjustmentAction(.redo) } } label: { Image(systemName: "arrow.uturn.forward").font(.system(size: 19)).frame(width: 44, height: 44).contentShape(Rectangle()) }
                    .disabled((toolWorkspaceOpen ? workspaceDraft?.canRedo != true : !viewModel.canRedoAdjustment) || editorBusy)
                    .accessibilityLabel(L10n.text("重做")).accessibilityIdentifier("editor.draft.redo")
                workspaceResetControl
                if !toolWorkspaceOpen && !viewModel.quickPresetsVisible {
                    autoAdjustButton
                }
            }
            .padding(.horizontal, 4)
            .background(Color.black.opacity(0.62), in: Capsule())
            .overlay { Capsule().strokeBorder(Color.white.opacity(0.14), lineWidth: 1) }

            Spacer(minLength: 0)

            if toolWorkspaceOpen && localMasksSelected && !coordinator.objectSelect.state.isOpen && !workingSettings.isHDREditing {
                Button {
                    coordinator.maskOverlayVisible.toggle()
                    refreshMaskOverlayIfNeeded(interactive: false)
                } label: {
                    HStack(spacing: 4) {
                        Image(systemName: coordinator.maskOverlayVisible ? "eye" : "eye.slash")
                            .font(.caption.weight(.semibold))
                        Text(L10n.text("蒙版叠加"))
                            .font(.caption.weight(.semibold))
                            .lineLimit(1)
                            .minimumScaleFactor(0.7)
                    }
                    // 这一行浮在照片上，两侧按钮也不随字号变大；再大就会折行挡住照片。
                    .dynamicTypeSize(...DynamicTypeSize.large)
                    .foregroundStyle(coordinator.maskOverlayVisible ? Color(red: 1.0, green: 0.25, blue: 0.72) : Color.white)
                    .padding(.horizontal, 10)
                    .frame(minHeight: 32)
                    .background(Color.black.opacity(0.72), in: Capsule())
                    .overlay {
                        Capsule().strokeBorder(
                            coordinator.maskOverlayVisible ? Color(red: 1.0, green: 0.25, blue: 0.72) : Color.white.opacity(0.2),
                            lineWidth: 1
                        )
                    }
                    .frame(minHeight: 44)
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityLabel(L10n.text("蒙版叠加"))
                .accessibilityValue(L10n.text(coordinator.maskOverlayVisible ? "已开启" : "已关闭"))
                .accessibilityHint(L10n.text("显示或隐藏洋红色的蒙版区域，不影响调整效果"))
                .accessibilityIdentifier("mask.overlay.toggle")
            }
            if toolWorkspaceOpen && coordinator.adjustmentFine {
                Button { coordinator.adjustmentFine = false } label: {
                    Text(L10n.text("精细"))
                        .font(.caption.weight(.semibold))
                        .foregroundStyle(Color.yellow)
                        .padding(.horizontal, 10)
                        .frame(minHeight: 32)
                        .background(Color.black.opacity(0.72), in: Capsule())
                        .overlay { Capsule().strokeBorder(Color.yellow.opacity(0.65), lineWidth: 1) }
                        .frame(minHeight: 44)
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityIdentifier("editor.fine.badge")
            }

            Spacer(minLength: 0)

            HStack(spacing: 0) {
                Button { photoViewing.toggleComparison() } label: { Image(systemName: "square.on.square").font(.system(size: 19)).frame(width: 44, height: 44).contentShape(Rectangle()) }
                    .disabled(geometrySelected).accessibilityLabel(L10n.text("对比"))
                    .accessibilityIdentifier("editor.compare")
                if toolWorkspaceOpen {
                    Menu {
                        Toggle(L10n.text("精细"), isOn: $coordinator.adjustmentFine).accessibilityIdentifier("editor.fine")
                            .modifier(OptionalGeometryObserver(action: testHooks.onFineToggleFrame))
                        if localMasksSelected && !workingSettings.isHDREditing {
                            Toggle(L10n.text("仅显示选中蒙版叠加"), isOn: Binding(
                                get: { coordinator.maskOverlaySelectedLayerOnly },
                                set: {
                                    coordinator.maskOverlaySelectedLayerOnly = $0
                                    refreshMaskOverlayIfNeeded(interactive: false)
                                }
                            ))
                            .accessibilityIdentifier("mask.overlay.layerOnly")
                        }
                        if currentEditorTool == .adjustment(.hsl) { Toggle(L10n.text("目标调整"), isOn: $coordinator.hslTargetEnabled) }
                        if currentEditorTool == .adjustment(.toneCurve) { Toggle(L10n.text("目标调整"), isOn: $coordinator.curveTargetEnabled) }
                        Button(L10n.text("我的预设"), action: showQuickPresets)
                            .accessibilityIdentifier("editor.tool.presets")
                        Menu(L10n.text("对比方式")) { comparisonModeMenu }.disabled(geometrySelected)
                            .accessibilityIdentifier("editor.compare.mode")
                        Toggle(L10n.text("直方图"), isOn: $coordinator.histogramExpanded)
                        Menu(L10n.text("照片信息")) { photoInfoModeMenu }
                            .accessibilityIdentifier("editor.photoInfo").accessibilityValue(coordinator.photoInfoMode.title)
                        Button(L10n.text("纯预览")) { coordinator.photoViewing.togglePreview(isDraft: geometrySelected) }
                        Button(L10n.text("照片处理设置")) { coordinator.presentProcessingContext() }
                    } label: { Image(systemName: "ellipsis").font(.system(size: 19)).frame(width: 44, height: 44) }
                        .accessibilityLabel(L10n.text("更多")).accessibilityIdentifier("editor.tool.more")
                }
            }
            .padding(.horizontal, 4)
            .background(Color.black.opacity(0.62), in: Capsule())
            .overlay { Capsule().strokeBorder(Color.white.opacity(0.14), lineWidth: 1) }
        }
        .buttonStyle(.plain)
        .foregroundStyle(.white)
        .opacity(rulerFocusOpacity)
    }

    var workspaceResetControl: some View {
        let available = viewModel.hasImage && !editorBusy && !viewModel.previewRendering &&
            !viewModel.quickPresetState.isPreparing
        let presentation = EditorWorkspaceResetPresentation.make(
            toolWorkspaceOpen: toolWorkspaceOpen,
            quickPresetsVisible: viewModel.quickPresetsVisible,
            selectedGroup: selectedGroup,
            localGroupSelected: coordinator.localGroupSelected && !settings.isHDREditing,
            currentTool: currentEditorTool,
            workspaceTool: currentWorkspaceTool,
            hslChannel: hslChannel,
            gradingZone: coordinator.gradingZone,
            gradingGlobalSelected: coordinator.gradingGlobalSelected,
            isAvailable: available,
            isModified: resetModified,
            isLocalModified: { scope in
                switch scope {
                case .localMasks: return !settings.isHDREditing && !workingSettings.localMaskSettings.isEmpty
                case .spotHeal: return !settings.isHDREditing && !workingSettings.spotHealSettings.isEmpty
                case .allLocal:
                    return !settings.isHDREditing &&
                        (!workingSettings.localMaskSettings.isEmpty || !workingSettings.spotHealSettings.isEmpty)
                case .shared(let shared): return resetModified(shared)
                }
            }
        )
        return EditorWorkspaceResetControl(
            presentation: presentation,
            onReset: requestEditorReset,
            onLocalReset: requestLocalReset
        )
    }

    @ViewBuilder
    private func localWorkspaceTile(
        title: String,
        symbol: String,
        modified: Bool,
        accessibility: Bool,
        identifier: String,
        tool: IOSEditorWorkspaceTool
    ) -> some View {
        let disabledByMode = settings.isHDREditing
        ZStack {
            Button {
                coordinator.geometryPerspective = false
                coordinator.geometryRotation = false
                selectWorkspaceTool(tool)
            } label: {
                VStack(spacing: 4) {
                    Image(systemName: symbol).font(.system(size: 21)).frame(height: 24)
                    Text(title).font(.caption).multilineTextAlignment(.center)
                    Circle().fill(modified ? Color.yellow : Color.clear).frame(width: 3, height: 3)
                }
                .frame(maxWidth: .infinity, minHeight: EditorLayoutPolicy.toolGridMinRowHeight(accessibility: accessibility))
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .disabled(editorBusy || disabledByMode)
            .opacity(!editorBusy && disabledByMode ? 0.38 : 1)
            .accessibilityLabel(title)
            .accessibilityValue(L10n.text(modified ? "已调整" : "未调整"))
            .accessibilityIdentifier(identifier)
            if disabledByMode && !editorBusy {
                Color.clear
                    .contentShape(Rectangle())
                    .onTapGesture { coordinator.showToolNotice(L10n.text("HDR 模式暂不支持此工具。")) }
                    .accessibilityHidden(true)
            }
        }
    }
}
