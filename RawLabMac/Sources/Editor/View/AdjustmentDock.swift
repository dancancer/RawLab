import RawLabKit
import RawLabNative
import SwiftUI
import AppKit

extension InspectorExpansionMode {
    var title: String {
        switch self {
        case .exclusive: return L10n.text("全部互斥（单项展开）")
        case .groupExclusive: return L10n.text("仅大类互斥（细项可多开）")
        case .multiByType: return L10n.text("并行（按类型展开）")
        }
    }

    var symbolName: String {
        switch self {
        case .exclusive: return "rectangle.stack"
        case .groupExclusive: return "rectangle.grid.1x2"
        case .multiByType: return "rectangle.expand.vertical"
        }
    }
}

struct AdjustmentDock: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    let resetVersion: Int
    @State private var showFineAdjustments = false
    @State private var showsAnalogDarkroom = false
    private var navigation: EditorAdjustmentNavigation {
        model.adjustmentNavigation.normalized(isHDREditing: model.settings.isHDREditing)
    }

    private var visibleGroups: [EditorAdjustmentGroup] {
        EditorAdjustmentGroup.visibleGroups(isHDREditing: model.settings.isHDREditing)
    }

    private var singleActiveGroup: EditorAdjustmentGroup? {
        let groups = visibleGroups
        if model.inspectorExpansionMode == .groupExclusive {
            return model.inspectorExpansion.orderedExpandedGroups(visibleGroups: groups, navigation: navigation).first
        }
        guard let group = navigation.expandedGroup, groups.contains(group) else { return nil }
        return group
    }

    var body: some View {
        let _ = localizationLocale
        let groups = visibleGroups
        let isLocalActive = (model.localGroupExpanded || model.localEditMode != .none) &&
            model.geometryDraft == nil && !model.quickPresetsVisible
        VStack(spacing: 0) {
            HStack(alignment: .top, spacing: 4) {
                GroupFlowLayout(spacing: 2, lineSpacing: 2) {
                    ForEach(groups) { group in
                        if group == .geometry {
                            localGroupButton
                        }
                        groupButton(group)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                expansionModeButton
            }
            .padding(.horizontal, 6)
            .padding(.vertical, 4)
            Divider()
            if isLocalActive {
                localCategorySections
            } else if model.geometryDraft != nil && !model.quickPresetsVisible {
                MacGeometryWorkspace(model: model)
            } else if model.quickPresetsVisible {
                if !model.settings.isHDREditing {
                    lookStrengthHeader
                    Divider()
                }
                QuickPresetView(model: model)
            } else if model.inspectorExpansionMode == .multiByType {
                let openGroups = model.inspectorExpansion.orderedExpandedGroups(visibleGroups: groups, navigation: navigation)
                if openGroups.isEmpty {
                    Spacer(minLength: 0)
                } else {
                    ScrollView {
                        VStack(alignment: .leading, spacing: 0) {
                            ForEach(openGroups) { group in
                                multiGroupSection(group)
                            }
                        }.frame(maxWidth: .infinity, alignment: .leading)
                    }
                }
            } else if let group = singleActiveGroup {
                if group == .looks && !model.settings.isHDREditing {
                    lookStrengthHeader
                    Divider()
                }
                if group == .looks && model.settings.isHDREditing {
                    hdrLookSection
                } else {
                    ScrollViewReader { proxy in
                        ScrollView {
                            LazyVStack(alignment: .leading, spacing: 0) {
                                Color.clear.frame(height: 0).id("adjustment.start").accessibilityHidden(true)
                                if group == .light { lightSections }
                                else { groupTools(group) }
                            }.frame(maxWidth: .infinity, alignment: .leading)
                        }
                        .onChange(of: group) { _, _ in proxy.scrollTo("adjustment.start", anchor: .top) }
                    }
                }
            } else { Spacer(minLength: 0) }
        }
        .onChange(of: navigation.tool) { _, _ in
            if model.inspectorExpansionMode == .exclusive {
                model.collapsedExclusiveTool = nil
            }
        }
        .frame(maxWidth: .infinity)
        .environment(\.parameterInputScope, parameterInputScopeValue)
        .background(Color(nsColor: .windowBackgroundColor)).tint(.yellow)
    }

    private var expansionModeButton: some View {
        let mode = model.inspectorExpansionMode
        let highlighted = mode != .exclusive
        return Menu {
            Text(L10n.text("面板展开模式"))
            ForEach(InspectorExpansionMode.allCases) { item in
                Button {
                    model.setInspectorExpansionMode(item)
                } label: {
                    if mode == item {
                        Label(item.title, systemImage: "checkmark")
                    } else {
                        Text(item.title)
                    }
                }
            }
        } label: {
            Image(systemName: mode.symbolName)
                .font(.system(size: 11, weight: .medium))
                .foregroundStyle(highlighted ? Color.yellow : Color.secondary)
                .frame(width: 24, height: 29)
                .background(highlighted ? Color.yellow.opacity(0.12) : Color.clear, in: RoundedRectangle(cornerRadius: 4))
                .contentShape(Rectangle())
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .fixedSize()
        .accessibilityIdentifier("inspector.expansionMode")
        .accessibilityLabel(L10n.text("面板展开模式"))
        .accessibilityValue(mode.title)
        .help("\(L10n.text("面板展开模式"))：\(mode.title)\n\(L10n.text("常规调色面板可同时展开；几何与镜头、局部蒙版、污点修复与我的预设仍保持独占，画布吸管同时仅启用一个。"))")
    }

    private var lookStrengthHeader: some View {
        VStack(alignment: .leading, spacing: 3) {
            parameterRow(.strength, title: L10n.text("外观强度"))
                .disabled(model.selectedFilm == nil && model.settings.masterRecipe == nil)
            Text(L10n.text(model.selectedFilm == nil && model.settings.masterRecipe == nil
                          ? "请先选择外观或配方。" : "胶片、导入外观和大师配方共用"))
                .font(.caption).foregroundStyle(.secondary)
        }.padding(.horizontal, 10).padding(.vertical, 5)
            .environment(\.parameterInputScope, inputScope(for: "strength"))
            .accessibilityElement(children: .contain)
            .accessibilityIdentifier("workspace.lookStrength")
    }

    private var hdrLookSection: some View {
        let revision = model.sourceRevision
        return VStack(spacing: 0) {
            HDRLookControls(settings: Binding(
                get: { model.settings.hdr ?? HDRSettings() },
                set: { if model.sourceRevision == revision && model.settings.isHDREditing { model.settings.hdr = $0 } }
            ), onEditingChanged: model.setInteracting, onCancelled: model.cancelAdjustmentInteraction,
               onResourceRestored: { model.schedule(forceExact: true) })
                .padding(.horizontal, 10).padding(.vertical, 6).id(revision).disabled(model.busy)
            Divider()
            QuickPresetView(model: model)
        }
    }

    @ViewBuilder
    private func multiGroupSection(_ group: EditorAdjustmentGroup) -> some View {
        let changed = model.isAdjustmentModified(.group(group))
        VStack(alignment: .leading, spacing: 0) {
            Button { model.selectAdjustmentGroup(group) } label: {
                HStack(spacing: 6) {
                    Image(systemName: "chevron.down")
                        .font(.system(size: 8, weight: .bold))
                        .foregroundStyle(.secondary)
                        .frame(width: 10)
                    Text(group.title)
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(.secondary)
                    if changed {
                        Circle().fill(.yellow).frame(width: 4, height: 4).accessibilityHidden(true)
                    }
                    Spacer(minLength: 4)
                }
                .padding(.horizontal, 10)
                .frame(minHeight: 24)
                .background(Color.primary.opacity(0.04))
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("group.section.\(group.rawValue)")
            .accessibilityLabel(group.title)
            .accessibilityValue(L10n.text("已展开"))
            .help(L10n.format("收起%@组", group.title))
            Divider()
            if group == .looks {
                if model.settings.isHDREditing {
                    hdrLookSection
                } else {
                    lookStrengthHeader
                    Divider()
                    groupTools(.looks)
                }
            } else if group == .light {
                lightSections
            } else {
                groupTools(group)
            }
        }
    }

    private func inputScope(for suffix: String) -> String {
        let base = model.file?.absoluteString ?? ""
        return "\(base).\(suffix)"
    }

    private var parameterInputScopeValue: String {
        let base = model.file?.absoluteString ?? ""
        switch model.localEditMode {
        case .none: return "\(base).\(navigation.tool.rawValue)"
        case .localMasks: return "\(base).localMasks.\(model.selectedMaskLayerID ?? "")"
        case .spotHeal: return "\(base).spotHeal.\(model.selectedSpotHealID ?? "")"
        }
    }

    private func groupButton(_ group: EditorAdjustmentGroup) -> some View {
        let active = model.isAdjustmentGroupExpanded(group)
        let changed = model.isAdjustmentModified(.group(group))
            || (group == .looks && !model.settings.isHDREditing && !model.settings.isAnalogDefault)
        return Button { model.selectAdjustmentGroup(group) } label: {
            HStack(spacing: 3) {
                Text(group.title).font(.system(size: 12, weight: .medium)).fixedSize()
                Circle().fill(.yellow).frame(width: 3, height: 3).opacity(changed ? 1 : 0).accessibilityHidden(true)
            }.padding(.horizontal, 5).frame(minHeight: 29)
                .background(active ? Color.yellow.opacity(0.12) : Color.clear, in: RoundedRectangle(cornerRadius: 4))
                .foregroundStyle(active ? Color.yellow : Color.primary)
                .contentShape(Rectangle())
        }.buttonStyle(.plain)
            .disabled(model.settings.isHDREditing && group != .looks && !group.tools.contains(where: supportsHDR))
            .accessibilityIdentifier("group.\(group.rawValue)")
            .accessibilityLabel(group.title)
            .accessibilityValue([active ? L10n.text("已展开") : L10n.text("已收起"), changed ? L10n.text("已调整") : ""].filter { !$0.isEmpty }.joined(separator: ", "))
            .accessibilityAddTraits(active ? .isSelected : [])
            .help(L10n.format(active ? "收起%@组" : "展开%@组", group.title))
    }

    private var localGroupButton: some View {
        let title = L10n.text("局部")
        let active = (model.localGroupExpanded || model.localEditMode != .none) &&
            model.geometryDraft == nil && !model.quickPresetsVisible
        let changed = !model.settings.localMaskSettings.isEmpty || !model.settings.spotHealSettings.isEmpty
        let disabled = model.settings.isHDREditing
        return Button(action: model.selectLocalCategory) {
            HStack(spacing: 3) {
                Text(title).font(.system(size: 12, weight: .medium)).fixedSize()
                Circle().fill(.yellow).frame(width: 3, height: 3).opacity(changed ? 1 : 0).accessibilityHidden(true)
            }.padding(.horizontal, 5).frame(minHeight: 29)
                .background(active ? Color.yellow.opacity(0.12) : Color.clear, in: RoundedRectangle(cornerRadius: 4))
                .foregroundStyle(active ? Color.yellow : Color.primary)
                .contentShape(Rectangle())
        }.buttonStyle(.plain)
            .disabled(disabled)
            .accessibilityIdentifier("group.local")
            .accessibilityLabel(title)
            .accessibilityValue([active ? L10n.text("已展开") : L10n.text("已收起"), changed ? L10n.text("已调整") : ""].filter { !$0.isEmpty }.joined(separator: ", "))
            .accessibilityAddTraits(active ? .isSelected : [])
            .help(disabled ? L10n.text("HDR 模式暂不支持局部蒙版与污点修复") : L10n.format(active ? "收起%@组" : "展开%@组", title))
            .contextMenu {
                Button(L10n.text("重置局部调整")) { model.resetAllLocalAdjustments() }
                    .disabled(disabled || !changed)
            }
    }

    private var localCategorySections: some View {
        let masksOpen = model.localEditMode == .localMasks
        let spotsOpen = model.localEditMode == .spotHeal
        let masksChanged = !model.settings.localMaskSettings.isEmpty
        let spotsChanged = !model.settings.spotHealSettings.isEmpty
        let masksSummary = !masksOpen && masksChanged ? "\(model.settings.localMaskSettings.layers.count)" : nil
        let spotsSummary = !spotsOpen && spotsChanged ? "\(model.settings.spotHealSettings.items.count)" : nil
        return VStack(alignment: .leading, spacing: 0) {
            localSubSectionHeader(
                title: L10n.text("局部蒙版"),
                symbol: "theatermask.and.paintbrush",
                id: "group.localMasks",
                open: masksOpen,
                changed: masksChanged,
                summary: masksSummary,
                toggle: { model.toggleLocalSubTool(.localMasks) }
            )
            .contextMenu {
                Button(L10n.format("重置%@", L10n.text("局部蒙版"))) { model.resetAllLocalMasks() }
                    .disabled(!masksChanged)
            }
            if masksOpen {
                LocalMaskInspector(model: model, resetVersion: resetVersion)
            }
            Divider()
            localSubSectionHeader(
                title: L10n.text("污点修复"),
                symbol: "bandage",
                id: "group.spotHeal",
                open: spotsOpen,
                changed: spotsChanged,
                summary: spotsSummary,
                toggle: { model.toggleLocalSubTool(.spotHeal) }
            )
            .contextMenu {
                Button(L10n.format("重置%@", L10n.text("污点修复"))) { model.resetAllSpotHeal() }
                    .disabled(!spotsChanged)
            }
            if spotsOpen {
                SpotHealInspector(model: model, resetVersion: resetVersion)
            }
            Divider()
            if !masksOpen && !spotsOpen {
                Spacer(minLength: 0)
            }
        }
    }

    private func localSubSectionHeader(
        title: String,
        symbol: String,
        id: String,
        open: Bool,
        changed: Bool,
        summary: String?,
        toggle: @escaping () -> Void
    ) -> some View {
        Button(action: toggle) {
            HStack(spacing: 7) {
                Image(systemName: open ? "chevron.down" : "chevron.right")
                    .font(.system(size: 9, weight: .semibold))
                    .foregroundStyle(.secondary)
                    .frame(width: 11)
                Image(systemName: symbol)
                    .font(.system(size: 11, weight: .medium))
                    .foregroundStyle(open ? Color.yellow : .secondary)
                    .accessibilityHidden(true)
                Text(title).font(.system(size: 12, weight: .semibold))
                Spacer(minLength: 4)
                if !open, let summary, !summary.isEmpty {
                    Text(summary)
                        .font(.system(size: 11, weight: .regular, design: .monospaced))
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                }
                if changed {
                    Circle().fill(.yellow).frame(width: 4, height: 4).accessibilityHidden(true)
                }
            }
            .frame(minHeight: 31)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .padding(.horizontal, 10)
        .disabled(model.settings.isHDREditing)
        .accessibilityIdentifier(id)
        .accessibilityLabel(title)
        .accessibilityValue([open ? L10n.text("已展开") : L10n.text("已收起"), changed ? L10n.text("已调整") : ""].filter { !$0.isEmpty }.joined(separator: ", "))
        .accessibilityAddTraits(open ? .isSelected : [])
        .help(title)
    }

    private func compositeSectionSummary(_ tools: [EditorAdjustmentTool]) -> String? {
        let parts = tools.compactMap(model.collapsedToolSummary)
        guard !parts.isEmpty else { return nil }
        if parts.count <= 2 { return parts.joined(separator: " · ") }
        return "\(parts[0]) · \(parts[1])…"
    }

    @ViewBuilder private var lightSections: some View {
        let isExclusive = model.inspectorExpansionMode == .exclusive
        let exposureOpen = isExclusive
            ? ([EditorAdjustmentTool.exposure, .contrast].contains(navigation.tool) && model.collapsedExclusiveTool != navigation.tool)
            : model.macLightExposureExpanded
        let tonesOpen = isExclusive
            ? ([EditorAdjustmentTool.highlights, .shadows, .whitePoint, .blackPoint].contains(navigation.tool) && model.collapsedExclusiveTool != navigation.tool)
            : model.macLightTonesExpanded
        let exposureChanged = model.isAdjustmentModified(.tool(.exposure)) || model.isAdjustmentModified(.tool(.contrast))
        let tonesChanged = model.isAdjustmentModified(.tool(.highlights)) || model.isAdjustmentModified(.tool(.shadows)) ||
            model.isAdjustmentModified(.tool(.whitePoint)) || model.isAdjustmentModified(.tool(.blackPoint))
        let exposureSummary = exposureOpen ? nil : compositeSectionSummary([.exposure, .contrast])
        let tonesSummary = tonesOpen ? nil : compositeSectionSummary([.highlights, .shadows, .whitePoint, .blackPoint])
        section(title: L10n.text("曝光"), id: "light.exposure", open: exposureOpen, available: true,
                changed: exposureChanged, summary: exposureSummary, toggle: {
            if isExclusive {
                if exposureOpen {
                    ParameterValueField.cancelPendingInputs()
                    model.collapsedExclusiveTool = navigation.tool
                } else {
                    model.collapsedExclusiveTool = nil
                    model.selectAdjustmentTool(.exposure)
                }
            } else {
                model.macLightExposureExpanded.toggle()
            }
        }) {
            parameterRow(.exposure)
            parameterRow(.contrast)
        }
        .environment(\.parameterInputScope, inputScope(for: "light.exposure"))
        .contextMenu {
            ForEach([EditorAdjustmentTool.exposure, .contrast], id: \.self) { t in
                Button(L10n.format("重置%@", t.title)) { model.requestAdjustmentReset(.tool(t)) }
                    .disabled(!model.isAdjustmentModified(.tool(t)))
            }
        }
        section(title: L10n.text("明暗"), id: "light.tones", open: tonesOpen, available: true,
                changed: tonesChanged, summary: tonesSummary, toggle: {
            if isExclusive {
                if tonesOpen {
                    ParameterValueField.cancelPendingInputs()
                    model.collapsedExclusiveTool = navigation.tool
                } else {
                    model.collapsedExclusiveTool = nil
                    model.selectAdjustmentTool(.highlights)
                }
            } else {
                model.macLightTonesExpanded.toggle()
            }
        }) {
            parameterRow(.highlights, showsTicks: true)
            parameterRow(.shadows)
            parameterRow(.whitePoint)
            parameterRow(.blackPoint)
        }
        .environment(\.parameterInputScope, inputScope(for: "light.tones"))
        .contextMenu {
            ForEach([EditorAdjustmentTool.highlights, .shadows, .whitePoint, .blackPoint], id: \.self) { t in
                Button(L10n.format("重置%@", t.title)) { model.requestAdjustmentReset(.tool(t)) }
                    .disabled(!model.isAdjustmentModified(.tool(t)))
            }
        }
        toolSection(.toneCurve)
    }

    @ViewBuilder private func groupTools(_ group: EditorAdjustmentGroup) -> some View {
        switch group {
        case .color:
            toolSection(.whiteBalance)
            inlineSingleParameterBlock([.saturation, .vibrance])
            ForEach([EditorAdjustmentTool.hsl, .pointColor, .selectiveColor, .bwMixer, .colorGrading, .cameraCalibration]) { tool in
                toolSection(tool)
            }
        case .effects:
            inlineSingleParameterBlock([.clarity, .dehaze, .texture])
            ForEach([EditorAdjustmentTool.vignette, .grain, .halation, .bloom]) { tool in
                toolSection(tool)
            }
        case .hdrRendition:
            inlineSingleParameterBlock([.hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation])
        default:
            ForEach(group.tools) { tool in
                if tool != .strength { toolSection(tool) }
            }
        }
        if group == .looks {
            if !model.settings.isHDREditing && AnalogBridge.isAvailable {
                analogDarkroomSection
            }
            Button(action: model.showQuickPresets) {
                Label(L10n.text("我的预设"), systemImage: "bookmark")
                    .frame(maxWidth: .infinity, minHeight: 32, alignment: .leading).contentShape(Rectangle())
            }.buttonStyle(.plain).padding(.horizontal, 10).disabled(model.lookLibraryBusy)
                .accessibilityIdentifier("preset.library")
        }
    }

    private var analogDarkroomSection: some View {
        let isDefault = model.settings.isAnalogDefault
        return section(
            title: L10n.text("光学暗房"),
            id: "tool.analogDarkroom",
            open: showsAnalogDarkroom,
            available: model.result != nil,
            changed: !isDefault,
            toggle: {
                ParameterValueField.cancelPendingInputs()
                showsAnalogDarkroom.toggle()
            }
        ) {
            MacAnalogDarkroomControls(model: model).id("analogDarkroom.\(resetVersion)")
        }
        .contextMenu {
            Button(L10n.text("重置光学暗房")) {
                ParameterValueField.cancelPendingInputs()
                model.settings.resetAnalog()
            }.disabled(isDefault)
        }
    }

    @ViewBuilder
    private func inlineSingleParameterBlock(_ tools: [EditorAdjustmentTool]) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            ForEach(tools) { tool in
                inlineSingleParameterRow(tool)
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 8)
        Divider()
    }

    @ViewBuilder
    private func inlineSingleParameterRow(_ tool: EditorAdjustmentTool) -> some View {
        let changed = model.isAdjustmentModified(.tool(tool))
        let reason = toolUnavailableReason(tool)
        let available = reason == nil && model.result != nil
        editorContent(tool)
            .disabled(!available)
            .help(reason ?? tool.title)
            .environment(\.parameterInputScope, inputScope(for: tool.rawValue))
            .contextMenu {
                Button(L10n.format("重置%@", tool.title)) { model.requestAdjustmentReset(.tool(tool)) }
                    .disabled(!changed)
            }
    }

    private func toolSection(_ tool: EditorAdjustmentTool) -> some View {
        let open = model.isAdjustmentToolExpanded(tool)
        let changed = model.isAdjustmentModified(.tool(tool))
        let summary = open ? nil : model.collapsedToolSummary(tool)
        let reason = toolUnavailableReason(tool)
        return section(title: tool.title, id: "tool.\(tool.rawValue)", open: open,
                       available: reason == nil && (model.result != nil || (tool == .denoise && model.aiControlsVisible)),
                       changed: changed, summary: summary, reason: reason, toggle: {
            model.toggleAdjustmentTool(tool)
        }) {
            if !tool.usesGeometryDraft { editorContent(tool) }
        }
        .environment(\.parameterInputScope, inputScope(for: tool.rawValue))
        .contextMenu {
            Button(L10n.format("重置%@", tool.title)) { model.requestAdjustmentReset(.tool(tool)) }
                .disabled(!changed)
        }
    }

    private func section<Content: View>(title: String, id: String, open: Bool, available: Bool,
                                        changed: Bool = false, summary: String? = nil, reason: String? = nil,
                                        toggle: @escaping () -> Void,
                                        @ViewBuilder content: () -> Content) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            Button(action: toggle) {
                HStack(spacing: 7) {
                    Image(systemName: open ? "chevron.down" : "chevron.right").font(.system(size: 9, weight: .semibold))
                        .foregroundStyle(.secondary).frame(width: 11)
                    Text(title).font(.system(size: 12, weight: .semibold))
                    Spacer(minLength: 4)
                    if !open, let summary, !summary.isEmpty {
                        Text(summary)
                            .font(.system(size: 11, weight: .regular, design: .monospaced))
                            .monospacedDigit()
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                    }
                    if changed { Circle().fill(.yellow).frame(width: 4, height: 4).accessibilityHidden(true) }
                }.frame(minHeight: 31).contentShape(Rectangle())
            }.buttonStyle(.plain).padding(.horizontal, 10).disabled(!available)
                .accessibilityIdentifier(id).accessibilityLabel(title)
                .accessibilityValue(L10n.text(open ? "已展开" : "已收起"))
                .accessibilityHint(reason ?? "").help(reason ?? title)
                .accessibilityAddTraits(open && id.hasPrefix("tool.") ? .isSelected : [])
            if open {
                if let reason {
                    Text(reason).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                        .padding(.horizontal, 10).padding(.bottom, 6)
                }
                VStack(spacing: 4) { content() }
                    .padding(.horizontal, 10).padding(.bottom, 8).disabled(!available)
            }
            Divider()
        }
    }

    private func toolUnavailableReason(_ tool: EditorAdjustmentTool) -> String? {
        if model.settings.isHDREditing && !supportsHDR(tool) { return L10n.text("HDR 模式暂不支持此工具。") }
        if tool == .lens && !model.canUseLensPanel { return L10n.text("此输入不支持镜头校正") }
        return nil
    }

    @ViewBuilder private func editorContent(_ tool: EditorAdjustmentTool) -> some View {
        if tool == .toneCurve {
            let source = model.sourceRevision
            let hdr = model.settings.isHDREditing
            let toneCurveSpec = AdjustmentParameter.toneCurve.spec(for: model.settings)
            MacToneCurveControls(settings: Binding(get: { model.settings.editingCurveSettings }, set: { model.promoteActiveAdjustmentTool(.toneCurve); model.settings.editingCurveSettings = $0 }),
                legacy: Binding(get: { toneCurveSpec.displayValue(AdjustmentParameter.toneCurve.value(from: model.settings)) },
                                set: { model.promoteActiveAdjustmentTool(.toneCurve); model.settings.set(.toneCurve, to: toneCurveSpec.modelValue($0)) }),
                usesExposureStops: hdr, source: "\(source).\(hdr)",
                isCurrent: { model.sourceRevision == source && model.settings.isHDREditing == hdr &&
                    model.isAdjustmentToolExpanded(.toneCurve) },
                onEditingChanged: model.setInteracting, onCancelled: model.cancelAdjustmentInteraction,
                activeChannel: $model.curveTargetChannel, targetEnabled: $model.curveTargetEnabled,
                targetSample: model.curveTargetInteraction.selection, targetWaiting: model.curveTargetInteraction.isWaiting,
                targetNotice: model.curveTargetNotice, onCancelTarget: model.cancelCurveTarget)
        } else if tool == .colorGrading {
            let source = model.sourceRevision
            let hdr = model.settings.isHDREditing
            MacColorGradingControls(settings: Binding(get: { model.settings.editingGradingSettings }, set: { model.promoteActiveAdjustmentTool(.colorGrading); model.settings.editingGradingSettings = $0 }),
                zone: $model.adjustmentNavigation.selectedGradingZone,
                globalSelected: $model.adjustmentNavigation.gradingGlobalSelected,
                source: "\(source).\(hdr)",
                isCurrent: { model.sourceRevision == source && model.settings.isHDREditing == hdr &&
                    model.isAdjustmentToolExpanded(.colorGrading) },
                onEditingChanged: model.setInteracting, onCancelled: model.cancelAdjustmentInteraction, compact: true)
            ViewThatFits(in: .horizontal) {
                HStack(spacing: 6) { gradingResets }
                VStack(alignment: .leading, spacing: 4) { gradingResets }
            }.controlSize(.small)
        } else if tool == .hsl {
            VStack(spacing: 8) {
                HSLTargetControls(enabled: $model.hslTargetEnabled, axis: $model.hslTargetAxis,
                    sample: model.hslTargetInteraction.selection, waiting: model.hslTargetInteraction.isWaiting,
                    notice: model.hslTargetNotice, onCancel: model.cancelHSLTarget)
                MacHSLMixer(settings: Binding(get: { model.settings.editingHSLSettings }, set: { model.promoteActiveAdjustmentTool(.hsl); model.settings.editingHSLSettings = $0 }),
                    channel: $model.adjustmentNavigation.selectedHSLChannel,
                    onEditingChanged: { editing in
                        if editing { model.cancelHSLTarget() }
                        model.setInteracting(editing)
                    }, onCancelTarget: model.cancelHSLTarget)
            }
        } else if tool == .pointColor {
            MacPointColorControls(
                settings: Binding(get: { model.settings.pointColorSettings }, set: { model.promoteActiveAdjustmentTool(.pointColor); model.settings.pointColorSettings = $0 }),
                selectedIndex: $model.selectedPointColorSwatchIndex,
                eyedropperEnabled: $model.pointColorEyedropperEnabled,
                resetVersion: resetVersion,
                canSample: model.result != nil,
                onEditingChanged: model.setInteracting,
                onCancelEyedropper: model.cancelPointColorEyedropper,
                onReset: { model.requestAdjustmentReset(.tool(.pointColor)) }
            )
            .disabled(model.result == nil)
        } else if tool == .selectiveColor {
            MacSelectiveColorControls(
                settings: Binding(get: { model.settings.selectiveColorSettings }, set: { model.promoteActiveAdjustmentTool(.selectiveColor); model.settings.selectiveColorSettings = $0 }),
                selectedBandIndex: $model.selectedSelectiveColorBandIndex,
                resetVersion: resetVersion,
                onEditingChanged: model.setInteracting,
                onReset: { model.requestAdjustmentReset(.tool(.selectiveColor)) }
            )
            .disabled(model.result == nil)
        } else if tool == .bwMixer {
            MacBwMixerControls(
                settings: Binding(get: { model.settings.bwMixerSettings }, set: { model.promoteActiveAdjustmentTool(.bwMixer); model.settings.bwMixerSettings = $0 }),
                resetVersion: resetVersion,
                onEditingChanged: model.setInteracting,
                onReset: { model.requestAdjustmentReset(.tool(.bwMixer)) }
            )
            .disabled(model.result == nil)
        } else if tool == .cameraCalibration {
            MacCameraCalibrationControls(
                settings: Binding(get: { model.settings.calibrationSettings }, set: { model.promoteActiveAdjustmentTool(.cameraCalibration); model.settings.calibrationSettings = $0 }),
                resetVersion: resetVersion,
                onEditingChanged: model.setInteracting,
                onReset: { model.requestAdjustmentReset(.tool(.cameraCalibration)) }
            )
            .disabled(model.result == nil)
        } else if tool == .denoise {
            if model.settings.isHDREditing {
                VStack(spacing: 8) {
                    parameterRow(.denoiseMode)
                    if model.aiControlsVisible { MacAIDenoiseControls(model: model) }
                }
            } else { DenoiseControls(model: model, onReset: { model.requestAdjustmentReset(.tool(.denoise)) }).id(resetVersion) }
        } else if tool == .halation {
            MacFilmOpticsControls(model: model, kind: .halation, onReset: { model.requestAdjustmentReset(.tool(.halation)) })
                .id("halation.\(resetVersion)")
                .disabled(model.result == nil)
        } else if tool == .bloom {
            MacFilmOpticsControls(model: model, kind: .bloom, onReset: { model.requestAdjustmentReset(.tool(.bloom)) })
                .id("bloom.\(resetVersion)")
                .disabled(model.result == nil)
        } else if let parameter = tool.parameter, parameter.isPhotoEffect {
            PhotoEffectsControls(model: model, tool: parameter, horizontalPadding: 0, onReset: { model.requestAdjustmentReset(.tool(tool)) })
                .id("\(parameter.rawValue).\(resetVersion)")
        } else if let keyPath = tool.hdrRenditionKeyPath {
            hdrRenditionRow(tool, keyPath: keyPath)
        } else if let parameter = tool.parameter {
            if parameter.isWhiteBalance { whiteBalance }
            else if parameter == .sharpening && !model.settings.isHDREditing { sharpeningV2Controls }
            else { parameterRow(parameter) }
        } else if tool == .recipe {
            MasterRecipeDock(model: model)
        } else if tool == .film {
            FilmDock(model: model)
        }
    }

    private func hdrRenditionRow(_ tool: EditorAdjustmentTool, keyPath: WritableKeyPath<HDRRenditionSettings, Double>) -> some View {
        let isEV = tool == .hdrPeakLimit || tool == .hdrSDRExposure
        let range: ClosedRange<Double> = tool == .hdrPeakLimit ? 0...6 : (isEV ? -4...4 : -100...100)
        return ParameterRow(
            title: tool.title,
            value: Binding(
                get: { model.settings.hdr?.renditionSettings[keyPath: keyPath] ?? 0 },
                set: { newValue in
                    guard model.settings.isHDREditing, var state = model.settings.hdr, newValue.isFinite else { return }
                    model.promoteActiveAdjustmentTool(tool)
                    state.renditionSettings[keyPath: keyPath] = newValue
                    guard state.isValid else { return }
                    model.settings.hdr = state
                }
            ),
            range: range,
            defaultValue: 0,
            unit: isEV ? "EV" : "%",
            precision: isEV ? .exposure : .standard,
            identifier: "value.\(tool.rawValue)",
            onEditingChanged: model.setInteracting,
            compact: true
        )
        .id("\(tool.rawValue).\(resetVersion)")
        .disabled(model.result == nil)
    }

    private var whiteBalance: some View {
        let isRaster = model.file.map(RenderEngine.isRasterInput) == true
        let isRaw = !isRaster && !model.settings.isHDREditing
        let isCalibratedRaw = !isRaw || model.settings.asShotWhiteBalance != nil
        let rasterRecipeLocked = isRaster && !model.settings.isHDREditing && model.settings.masterRecipeID != nil
        return VStack(spacing: 4) {
            if model.settings.isHDREditing || isRaster {
                Text(L10n.text("相对白平衡")).font(.caption).foregroundStyle(.secondary)
            } else {
                Picker(L10n.text("白平衡"), selection: Binding(get: { model.settings.whiteBalanceMode }, set: { mode in
                    if mode == .asShot { model.settings.resetWhiteBalance() }
                    else { model.settings.whiteBalanceMode = mode }
                })) {
                    ForEach(WhiteBalanceMode.allCases) { Text($0.title).tag($0) }
                }.controlSize(.small).id(localizationLocale.identifier)
            }
            if !model.settings.isHDREditing {
                HStack {
                    Button {
                        model.cancelWBProbe()
                        model.wbEyedropperEnabled.toggle()
                    } label: {
                        Label(L10n.text("白平衡吸管"), systemImage: "eyedropper")
                    }
                    .buttonStyle(.bordered)
                    .tint(model.wbEyedropperEnabled ? .yellow : .secondary)
                    .disabled(!model.canUseWBProbe || model.result == nil)
                    .accessibilityIdentifier("wb.eyedropper")
                    .accessibilityValue(L10n.text(model.wbEyedropperEnabled ? "开启" : "关闭"))
                    Spacer(minLength: 0)
                }
                if let noticeText = wbProbeNoticeText {
                    Text(noticeText).font(.caption).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("wb.eyedropper.status")
                }
            }
            parameterRow(.temperature)
            parameterRow(.tint)
            if isRaw && model.settings.asShotWhiteBalance == nil {
                Text(L10n.text("此照片没有可用的相机白平衡校准。")).font(.caption).foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }.disabled(!isCalibratedRaw || rasterRecipeLocked)
    }

    private var wbProbeNoticeText: String? {
        if model.wbProbeSampling { return L10n.text("正在取色…") }
        switch model.wbProbeNotice {
        case .overexposed: return L10n.text("此像素不可取样。")
        case .outside: return L10n.text("请在调整后的照片区域取色。")
        case .stale: return L10n.text("预览已变化，请重新取色。")
        case .unavailable, .failed: return L10n.text("取色失败，请重试。")
        case nil: return model.wbEyedropperEnabled ? L10n.text("点击照片中的中性灰区域取样，按 Esc 退出。") : nil
        }
    }

    @ViewBuilder private var gradingResets: some View {
        gradingReset(navigation.currentGradingResetScope, "重置当前分区")
        gradingReset(.allGrading, "重置颜色分级")
    }

    private func gradingReset(_ scope: EditorResetScope, _ title: String) -> some View {
        Button(L10n.text(title)) { model.requestAdjustmentReset(scope) }
            .disabled(model.busy || !model.isAdjustmentModified(scope))
    }

    private func parameterRow(_ parameter: AdjustmentParameter, title: String? = nil, showsTicks: Bool = false) -> some View {
        AdjustmentRow(parameter: parameter, value: Binding(
            get: { parameter.value(from: model.settings) },
            set: { newValue in
                if let tool = Self.tool(for: parameter) {
                    model.promoteActiveAdjustmentTool(tool)
                }
                if parameter.isWhiteBalance, model.file.map(RenderEngine.isRasterInput) == true, !model.settings.isHDREditing {
                    guard newValue.isFinite else { return }
                    let range = parameter.spec(for: model.settings).range
                    let clamped = min(max(newValue, range.lowerBound), range.upperBound)
                    if parameter == .temperature { model.settings.temperature = clamped }
                    else if parameter == .tint { model.settings.tint = clamped }
                    model.settings.whiteBalanceMode = .asShot
                } else if parameter == .sharpening && !model.settings.isHDREditing {
                    model.settings.applySharpenV2Edit(amount: newValue)
                } else {
                    model.settings.set(parameter, to: newValue)
                }
            }
        ), showsTicks: showsTicks, specOverride: parameter.spec(for: model.settings), onEditingChanged: model.setInteracting,
        onAuto: parameter == .exposure ? model.autoExposure : nil,
        autoBusy: model.autoExposing, compact: true, titleOverride: title)
        .id("\(parameter.rawValue).\(resetVersion)")
        .disabled(model.result == nil)
    }

    private var sharpenFineScopeIdentity: String {
        "\(model.sourceRevision.uuidString)|\(resetVersion)|\(model.settings.isHDREditing)"
    }

    private var sharpeningV2Controls: some View {
        let v2 = model.settings.sharpenV2Settings
        let sharpenFineModified = v2.radius != 1.0 || v2.detail != 25.0 || v2.masking != 0.0
        let fineOpen = showFineAdjustments
        let maskingSpec = ParameterRow(
            title: L10n.text("锐化蒙版"),
            value: Binding(
                get: { model.settings.sharpenV2Settings.masking },
                set: { model.settings.applySharpenV2Edit(masking: $0) }
            ),
            range: SharpenV2Settings.maskingRange,
            defaultValue: 0,
            precision: .standard,
            identifier: "value.sharpeningMasking",
            onEditingChanged: { editing in
                model.setInteracting(editing)
                if !editing { model.setSharpenMaskPreview(false) }
            },
            onOptionDraggingChanged: { active in
                model.setSharpenMaskPreview(active)
            },
            externalResetRevision: resetVersion,
            compact: true
        )
        return VStack(alignment: .leading, spacing: 6) {
            parameterRow(.sharpening)
            Toggle(L10n.text("明度锐化"), isOn: Binding(
                get: { v2.luminanceV2 },
                set: { model.settings.applySharpenV2Edit(luminanceV2: $0) }
            ))
            .controlSize(.small)
            .accessibilityIdentifier("sharpening.luminanceV2")
            .disabled(model.result == nil)
            Button {
                ParameterValueField.cancelPendingInputs()
                showFineAdjustments.toggle()
            } label: {
                HStack(spacing: 6) {
                    Image(systemName: fineOpen ? "chevron.down" : "chevron.right")
                        .font(.system(size: 8, weight: .bold))
                        .foregroundStyle(.secondary)
                        .frame(width: 10)
                    Text(L10n.text("精细调整"))
                        .font(.system(size: 11, weight: .medium))
                        .foregroundStyle(.secondary)
                    Spacer(minLength: 4)
                    if sharpenFineModified {
                        Circle().fill(.yellow).frame(width: 4, height: 4).accessibilityHidden(true)
                    }
                }
                .padding(.horizontal, 8)
                .padding(.vertical, 5)
                .background(Color.primary.opacity(0.05), in: RoundedRectangle(cornerRadius: 6))
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .disabled(model.result == nil)
            .accessibilityIdentifier("sharpening.fineAdjustments")
            .accessibilityValue(L10n.text(fineOpen ? "已展开" : "已收起"))
            if fineOpen {
                ParameterRow(
                    title: L10n.text("锐化半径"),
                    value: Binding(
                        get: { model.settings.sharpenV2Settings.radius },
                        set: { model.settings.applySharpenV2Edit(radius: $0) }
                    ),
                    range: SharpenV2Settings.radiusRange,
                    defaultValue: 1.0,
                    precision: .exposure,
                    identifier: "value.sharpeningRadius",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .disabled(model.result == nil)
                ParameterRow(
                    title: L10n.text("锐化细节"),
                    value: Binding(
                        get: { model.settings.sharpenV2Settings.detail },
                        set: { model.settings.applySharpenV2Edit(detail: $0) }
                    ),
                    range: SharpenV2Settings.detailRange,
                    defaultValue: 25,
                    precision: .standard,
                    identifier: "value.sharpeningDetail",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .disabled(model.result == nil)
                maskingSpec
                    .disabled(model.result == nil)
                HStack(spacing: 8) {
                    Text(L10n.text("边缘蒙版预览"))
                        .font(.caption.weight(.medium))
                        .padding(.horizontal, 10)
                        .padding(.vertical, 4)
                        .background(
                            RoundedRectangle(cornerRadius: 6)
                                .fill(model.sharpenMaskPreviewActive ? Color.accentColor.opacity(0.25) : Color.secondary.opacity(0.14))
                        )
                        .overlay(
                            RoundedRectangle(cornerRadius: 6)
                                .stroke(model.sharpenMaskPreviewActive ? Color.accentColor : Color.secondary.opacity(0.35), lineWidth: 1)
                        )
                        .contentShape(Rectangle())
                        .gesture(
                            DragGesture(minimumDistance: 0)
                                .onChanged { _ in
                                    if !model.sharpenMaskPreviewActive { model.setSharpenMaskPreview(true) }
                                }
                                .onEnded { _ in
                                    model.setSharpenMaskPreview(false)
                                }
                        )
                        .disabled(model.result == nil)
                        .accessibilityIdentifier("sharpening.maskPreview")
                    Spacer(minLength: 0)
                }
            }
        }
        .onAppear {
            showFineAdjustments = sharpenFineModified
        }
        .onChange(of: sharpenFineScopeIdentity) { _, _ in
            let current = model.settings.sharpenV2Settings
            showFineAdjustments = current.radius != 1.0 || current.detail != 25.0 || current.masking != 0.0
        }
        .onChange(of: sharpenFineModified) { oldVal, newVal in
            if !oldVal && newVal {
                showFineAdjustments = true
            }
        }
    }

    private static func tool(for parameter: AdjustmentParameter) -> EditorAdjustmentTool? {
        if parameter.isWhiteBalance { return .whiteBalance }
        return EditorAdjustmentTool.allCases.first { $0.parameter == parameter }
    }

    private func supportsHDR(_ tool: EditorAdjustmentTool) -> Bool {
        tool.isAvailableInHDREditing
    }
}

private struct GroupFlowLayout: Layout {
    var spacing: CGFloat = 2
    var lineSpacing: CGFloat = 2

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let maxWidth = proposal.width ?? .infinity
        var x: CGFloat = 0
        var y: CGFloat = 0
        var rowHeight: CGFloat = 0
        var usedWidth: CGFloat = 0
        for subview in subviews {
            let size = subview.sizeThatFits(.unspecified)
            if x > 0 && x + size.width > maxWidth {
                usedWidth = max(usedWidth, x - spacing)
                x = 0
                y += rowHeight + lineSpacing
                rowHeight = 0
            }
            x += size.width + spacing
            rowHeight = max(rowHeight, size.height)
        }
        if x > 0 { usedWidth = max(usedWidth, x - spacing) }
        return CGSize(width: proposal.width ?? usedWidth, height: y + rowHeight)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        var x = bounds.minX
        var y = bounds.minY
        var rowHeight: CGFloat = 0
        for subview in subviews {
            let size = subview.sizeThatFits(.unspecified)
            if x > bounds.minX && x + size.width > bounds.maxX + 0.5 {
                x = bounds.minX
                y += rowHeight + lineSpacing
                rowHeight = 0
            }
            subview.place(at: CGPoint(x: x, y: y), anchor: .topLeading, proposal: ProposedViewSize(size))
            x += size.width + spacing
            rowHeight = max(rowHeight, size.height)
        }
    }
}
