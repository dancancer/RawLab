import RawLabKit
import SwiftUI

struct DarkroomAssistantView: View {
    @Bindable var model: EditorModel
    @State private var promptText: String = ""
    @State private var isRunning: Bool = false
    @State private var proposal: DarkroomAssistantProposal? = nil
    @State private var previewEnabled: Bool = true
    @State private var errorText: String? = nil
    @State private var statusNotice: String? = nil
    @State private var showingSavePresetField: Bool = false
    @State private var presetNameDraft: String = ""

    var seededProposalForPreview: DarkroomAssistantProposal? = nil

    private var activeProposal: DarkroomAssistantProposal? {
        proposal ?? seededProposalForPreview
    }

    private var providerSummaryText: String {
        let store = model.agentController.settingsStore
        let kind = store.providerKind
        let offlineTag = store.offlineOnly || !kind.isCloud ? L10n.text("离线") : L10n.text("云端")
        return "\(kind.defaultModel == store.model ? store.model : store.model) · \(offlineTag)"
    }

    var body: some View {
        VStack(spacing: 0) {
            headerBar
            Divider()
            ScrollView(.vertical, showsIndicators: true) {
                VStack(alignment: .leading, spacing: 12) {
                    promptComposerCard
                    anchorsCard
                    if !model.agentController.steps.isEmpty {
                        stepsTimelineCard
                    }
                    if let current = activeProposal {
                        proposalCard(current)
                    }
                    if let errorText, !errorText.isEmpty {
                        statusBanner(text: errorText, isError: true)
                    }
                    if let statusNotice, !statusNotice.isEmpty {
                        statusBanner(text: statusNotice, isError: false)
                    }
                }
                .padding(12)
            }
        }
        .background(Color(nsColor: .windowBackgroundColor))
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("agent.assistant.sidebar")
        .onChange(of: model.file) { _, _ in
            proposal = nil
            errorText = nil
            statusNotice = nil
            showingSavePresetField = false
            model.agentController.resetForPhotoSwitch()
        }
    }

    private var headerBar: some View {
        HStack(spacing: 6) {
            Image(systemName: "sparkles")
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(.yellow)
            Text(L10n.text("暗房助手"))
                .font(.system(size: 13, weight: .semibold))
                .lineLimit(1)
                .fixedSize(horizontal: true, vertical: false)
            Spacer(minLength: 4)
            Text(providerSummaryText)
                .font(.caption2)
                .foregroundStyle(.secondary)
                .lineLimit(1)
                .truncationMode(.middle)
            Button {
                model.agentController.assistantSidebarOpen = false
            } label: {
                Image(systemName: "xmark")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(.secondary)
            }
            .buttonStyle(.borderless)
            .help(L10n.text("关闭暗房助手"))
            .accessibilityLabel(L10n.text("关闭暗房助手"))
            .accessibilityIdentifier("agent.assistant.close")
        }
        .padding(.horizontal, 12)
        .frame(minHeight: 34)
    }

    private var promptComposerCard: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(L10n.text("修图意图"))
                .font(.caption.weight(.semibold))
                .foregroundStyle(.secondary)

            TextField(
                L10n.text("例如：压低过曝高光并保留温暖肤色"),
                text: $promptText,
                axis: .vertical
            )
            .textFieldStyle(.plain)
            .lineLimit(2...4)
            .padding(8)
            .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 6))
            .overlay(
                RoundedRectangle(cornerRadius: 6)
                    .strokeBorder(Color.primary.opacity(0.1), lineWidth: 1)
            )
            .accessibilityIdentifier("agent.assistant.promptField")

            HStack(spacing: 6) {
                quickSuggestionChip(
                    L10n.text("去灰通透"),
                    prompt: L10n.text("去灰提升局部反差，保持高光与阴影细节平衡")
                )
                quickSuggestionChip(
                    L10n.text("保肤色控高光"),
                    prompt: L10n.text("压回高光并确保肤色处于正常亮度与色相区间")
                )
                quickSuggestionChip(
                    L10n.text("日系清透"),
                    prompt: L10n.text("轻微提亮暗部，温和低饱和清透色调")
                )
            }

            skillSelectorRow

            HStack(spacing: 8) {
                Button {
                    runAssistant()
                } label: {
                    HStack(spacing: 5) {
                        if isRunning {
                            ProgressView().controlSize(.small)
                        } else {
                            Image(systemName: "wand.and.stars")
                        }
                        Text(L10n.text(isRunning ? "分析中…" : "生成建议"))
                            .font(.caption.weight(.semibold))
                    }
                    .foregroundStyle(.black)
                    .frame(maxWidth: .infinity)
                    .padding(.vertical, 6)
                    .background(
                        (isRunning || model.file == nil) ? Color.yellow.opacity(0.4) : Color.yellow,
                        in: RoundedRectangle(cornerRadius: 6)
                    )
                }
                .buttonStyle(.plain)
                .disabled(isRunning || model.file == nil)
                .accessibilityIdentifier("agent.assistant.runButton")

                if isRunning {
                    Button(role: .destructive) {
                        model.agentController.stopActiveTakeover()
                        isRunning = false
                    } label: {
                        Text(L10n.text("停止"))
                            .font(.caption.weight(.semibold))
                    }
                    .buttonStyle(.bordered)
                    .accessibilityIdentifier("agent.assistant.stopButton")
                }
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.55), in: RoundedRectangle(cornerRadius: 8))
        .overlay(
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.primary.opacity(0.08), lineWidth: 1)
        )
    }

    private var skillSelectorRow: some View {
        let store = model.agentController.settingsStore
        return HStack(spacing: 6) {
            Picker(L10n.text("调色技能"), selection: Binding(
                get: { store.skillProfile },
                set: { store.skillProfile = $0 }
            )) {
                ForEach(DarkroomSkillProfile.allCases) { profile in
                    Text(profile.localizedTitle).tag(profile)
                }
            }
            .labelsHidden()
            .controlSize(.small)
            .accessibilityIdentifier("assistant.skillPicker")

            Button {
                if let path = DarkroomSkillFilePicker.pickMarkdownFile() {
                    store.customSkillPath = path
                }
            } label: {
                Image(systemName: store.customSkillPath.isEmpty ? "doc.badge.plus" : "doc.text.fill")
                    .font(.caption)
            }
            .buttonStyle(.bordered)
            .controlSize(.small)
            .help(store.customSkillPath.isEmpty
                  ? L10n.text("选择技能 (.md)…")
                  : URL(fileURLWithPath: store.customSkillPath).lastPathComponent)
            .accessibilityIdentifier("assistant.customSkillButton")

            if !store.customSkillPath.isEmpty {
                Button {
                    store.customSkillPath = ""
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .font(.caption)
                }
                .buttonStyle(.plain)
                .foregroundStyle(.secondary)
                .help(L10n.text("移除自定义技能"))
                .accessibilityIdentifier("assistant.clearCustomSkillButton")
            }
        }
    }

    private func quickSuggestionChip(_ label: String, prompt: String) -> some View {
        Button {
            promptText = prompt
        } label: {
            Text(label)
                .font(.caption2)
                .lineLimit(1)
                .padding(.horizontal, 7)
                .padding(.vertical, 3)
                .background(Color.primary.opacity(0.06), in: RoundedRectangle(cornerRadius: 4))
        }
        .buttonStyle(.plain)
        .disabled(isRunning)
    }

    private var anchorsCard: some View {
        let anchors = model.inspection.anchors
        let collected = model.collectAgentRegionAnchors()
        return VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(L10n.text("色彩锚点"))
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.secondary)
                Text("\(anchors.count)/\(InspectionAnchor.maxCount)")
                    .font(.caption2.monospacedDigit())
                    .foregroundStyle(.secondary)
                Spacer()
                Button {
                    model.inspection.pinModeEnabled.toggle()
                } label: {
                    HStack(spacing: 4) {
                        Image(systemName: "eyedropper")
                            .font(.system(size: 10))
                        Text(L10n.text(model.inspection.pinModeEnabled ? "点选画布中" : "点选锚点"))
                            .font(.caption2.weight(.medium))
                    }
                    .padding(.horizontal, 7)
                    .padding(.vertical, 3)
                    .background(
                        model.inspection.pinModeEnabled ? Color.yellow.opacity(0.22) : Color.primary.opacity(0.07),
                        in: RoundedRectangle(cornerRadius: 4)
                    )
                    .foregroundStyle(model.inspection.pinModeEnabled ? .yellow : .primary)
                }
                .buttonStyle(.plain)
                .disabled(model.file == nil)
                .accessibilityIdentifier("agent.assistant.pinAnchorButton")
            }

            if anchors.isEmpty {
                Text(L10n.text("在画布上点击最多 4 个参考区域（如皮肤、高光天空），辅助 AI 精准校色。"))
                    .font(.caption2)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                LazyVGrid(columns: [GridItem(.flexible(), spacing: 6), GridItem(.flexible(), spacing: 6)], spacing: 6) {
                    ForEach(Array(zip(anchors, collected)), id: \.0.id) { anchor, info in
                        HStack(spacing: 6) {
                            RoundedRectangle(cornerRadius: 3)
                                .fill(Color(
                                    red: Double(info.r) / 255.0,
                                    green: Double(info.g) / 255.0,
                                    blue: Double(info.b) / 255.0
                                ))
                                .frame(width: 14, height: 14)
                                .overlay(
                                    RoundedRectangle(cornerRadius: 3)
                                        .strokeBorder(Color.primary.opacity(0.2), lineWidth: 0.5)
                                )
                            VStack(alignment: .leading, spacing: 1) {
                                Text("#\(info.id.replacingOccurrences(of: "anchor_", with: "")) · L\(Int((info.luma * 100).rounded()))%")
                                    .font(.system(size: 10, weight: .semibold).monospacedDigit())
                                    .lineLimit(1)
                                Text("\(info.r) \(info.g) \(info.b)")
                                    .font(.system(size: 10, design: .monospaced))
                                    .foregroundStyle(.secondary)
                                    .lineLimit(1)
                                    .minimumScaleFactor(0.8)
                            }
                            Spacer(minLength: 2)
                            Button {
                                model.inspection.removeAnchor(id: anchor.id)
                            } label: {
                                Image(systemName: "xmark")
                                    .font(.system(size: 9))
                                    .foregroundStyle(.secondary)
                            }
                            .buttonStyle(.plain)
                        }
                        .padding(.horizontal, 6)
                        .padding(.vertical, 5)
                        .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 5))
                        .overlay(
                            RoundedRectangle(cornerRadius: 5)
                                .strokeBorder(Color.primary.opacity(0.08), lineWidth: 1)
                        )
                    }
                }
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.55), in: RoundedRectangle(cornerRadius: 8))
        .overlay(
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.primary.opacity(0.08), lineWidth: 1)
        )
    }

    private var stepsTimelineCard: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(L10n.text("推理轨迹"))
                .font(.caption.weight(.semibold))
                .foregroundStyle(.secondary)

            ForEach(model.agentController.steps) { step in
                HStack(alignment: .top, spacing: 7) {
                    stepIcon(step.status)
                    VStack(alignment: .leading, spacing: 2) {
                        Text("\(step.stepIndex). \(step.title)")
                            .font(.caption.weight(.medium))
                        if !step.detail.isEmpty {
                            Text(step.detail)
                                .font(.caption2)
                                .foregroundStyle(.secondary)
                                .lineLimit(2)
                        }
                    }
                }
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.55), in: RoundedRectangle(cornerRadius: 8))
        .overlay(
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.primary.opacity(0.08), lineWidth: 1)
        )
    }

    @ViewBuilder
    private func proposalChangeRows(_ item: DarkroomAssistantProposal) -> some View {
        let sortedKeys = item.proposedChanges.keys.sorted()
        let resolved = model.resolveDarkroomProposal(item)
        VStack(alignment: .leading, spacing: 4) {
            ForEach(sortedKeys, id: \.self) { key in
                HStack {
                    Text(key)
                        .font(.system(size: 11, design: .monospaced))
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                        .truncationMode(.middle)
                    Spacer()
                    Text(formatProposedValue(item.proposedChanges[key], key: key, item: item, resolved: resolved))
                        .font(.system(size: 11, weight: .semibold, design: .monospaced))
                }
            }
        }
        if !model.isDarkroomProposalApplied(item), resolved.masksSkippedBecauseChanged {
            Text(L10n.text("照片蒙版已更改，应用时将跳过蒙版部分。"))
                .font(.caption2)
                .foregroundStyle(.secondary)
                .padding(8)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color.yellow.opacity(0.12), in: RoundedRectangle(cornerRadius: 6))
        }
    }

    private func proposalCard(_ item: DarkroomAssistantProposal) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Text(L10n.text("建议参数"))
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.secondary)
                Spacer()
                if item.convergenceTriggered {
                    Text(L10n.text("已收敛校色"))
                        .font(.caption2.weight(.medium))
                        .padding(.horizontal, 6)
                        .padding(.vertical, 2)
                        .background(Color.green.opacity(0.16), in: RoundedRectangle(cornerRadius: 4))
                        .foregroundStyle(.green)
                }
            }

            HStack(spacing: 10) {
                scopePill(label: L10n.text("高光裁切"), value: String(format: "%.1f%%", item.finalScopes.highlightClipPct))
                scopePill(label: L10n.text("过饱和"), value: String(format: "%.1f%%", item.finalScopes.oversatPct))
                scopePill(label: L10n.text("平均亮度"), value: String(format: "%.2f", item.finalScopes.lumaMean))
            }

            Divider()

            proposalChangeRows(item)

            if item.requiresJumpConfirmation && !item.jumpConfirmed {
                VStack(alignment: .leading, spacing: 6) {
                    Text(L10n.text("检测到较大幅度曝光或阴影调整，请确认后应用："))
                        .font(.caption2.weight(.semibold))
                        .foregroundStyle(.yellow)
                    Text(item.jumpCheck.reasons.joined(separator: " · "))
                        .font(.caption2.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Button(L10n.text("确认大幅度调整")) {
                        if var updated = proposal {
                            updated.jumpConfirmed = true
                            proposal = updated
                        }
                    }
                    .buttonStyle(.bordered)
                    .controlSize(.small)
                    .accessibilityIdentifier("agent.assistant.confirmJump")
                }
                .padding(8)
                .background(Color.yellow.opacity(0.12), in: RoundedRectangle(cornerRadius: 6))
            }

            Toggle(isOn: Binding(
                get: { previewEnabled },
                set: { next in
                    previewEnabled = next
                    model.toggleAssistantZeroWritePreview(activeProposal, enabled: next)
                }
            )) {
                Text(L10n.text("零写入实时预览"))
                    .font(.caption)
            }
            .toggleStyle(.switch)
            .controlSize(.small)
            .accessibilityIdentifier("agent.assistant.zeroWritePreviewToggle")

            HStack(spacing: 8) {
                let applyDisabled = item.isEmpty || model.isDarkroomProposalApplied(item) || (item.requiresJumpConfirmation && !item.jumpConfirmed)
                Button {
                    applyCurrentProposal(item)
                } label: {
                    Text(L10n.text("应用建议"))
                        .font(.caption.weight(.semibold))
                        .foregroundStyle(.black)
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 5)
                        .background(
                            applyDisabled
                                ? Color.yellow.opacity(0.4)
                                : Color.yellow,
                            in: RoundedRectangle(cornerRadius: 6)
                        )
                }
                .buttonStyle(.plain)
                .disabled(applyDisabled)
                .accessibilityIdentifier("agent.assistant.applyButton")

                Button {
                    if presetNameDraft.isEmpty {
                        presetNameDraft = item.prompt.isEmpty ? L10n.text("暗房助手预设") : String(item.prompt.prefix(24))
                    }
                    showingSavePresetField.toggle()
                } label: {
                    Text(L10n.text("存为预设"))
                        .font(.caption)
                }
                .buttonStyle(.bordered)
                .disabled(item.isEmpty)
                .accessibilityIdentifier("agent.assistant.savePresetButton")

                Button {
                    model.agentController.clearPreviewOverride()
                    model.undoAdjustment()
                    statusNotice = L10n.text("已单步撤销")
                } label: {
                    Image(systemName: "arrow.uturn.backward")
                        .font(.caption)
                }
                .buttonStyle(.bordered)
                .disabled(!model.canUndoAdjustment)
                .help(L10n.text("单步撤销调整"))
                .accessibilityLabel(L10n.text("单步撤销调整"))
                .accessibilityIdentifier("agent.assistant.undoButton")
            }

            if showingSavePresetField {
                HStack(spacing: 6) {
                    TextField(L10n.text("输入预设名称"), text: $presetNameDraft)
                        .textFieldStyle(.roundedBorder)
                        .controlSize(.small)
                    Button(L10n.text("保存")) {
                        saveAsPreset(item)
                    }
                    .buttonStyle(.borderedProminent)
                    .controlSize(.small)
                    .disabled(presetNameDraft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                }
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.55), in: RoundedRectangle(cornerRadius: 8))
        .overlay(
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.primary.opacity(0.08), lineWidth: 1)
        )
        .accessibilityIdentifier("agent.assistant.proposalCard")
    }

    private func scopePill(label: String, value: String) -> some View {
        VStack(alignment: .leading, spacing: 1) {
            Text(label)
                .font(.system(size: 10))
                .foregroundStyle(.secondary)
            Text(value)
                .font(.system(size: 11, weight: .semibold, design: .monospaced))
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.horizontal, 6)
        .padding(.vertical, 4)
        .background(Color.primary.opacity(0.05), in: RoundedRectangle(cornerRadius: 4))
    }

    private func statusBanner(text: String, isError: Bool) -> some View {
        Text(text)
            .font(.caption2)
            .foregroundStyle(isError ? Color(nsColor: .systemRed) : .secondary)
            .padding(8)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(
                (isError ? Color.red : Color.yellow).opacity(0.12),
                in: RoundedRectangle(cornerRadius: 6)
            )
    }

    @ViewBuilder
    private func stepIcon(_ status: AgentStepRecord.Status) -> some View {
        switch status {
        case .running:
            ProgressView().controlSize(.mini)
        case .completed:
            Image(systemName: "checkmark.circle.fill").font(.caption).foregroundStyle(.green)
        case .failed:
            Image(systemName: "xmark.circle.fill").font(.caption).foregroundStyle(.red)
        case .cancelled:
            Image(systemName: "stop.circle.fill").font(.caption).foregroundStyle(.orange)
        }
    }

    private func formatProposedValue(
        _ val: JSONValue?,
        key: String = "",
        item: DarkroomAssistantProposal? = nil,
        resolved: ResolvedDarkroomProposal? = nil
    ) -> String {
        guard let val else { return "—" }
        if AgentV25AdvancedMapper.resolveCanonicalFieldID(key) == "local.masks", let item {
            let targetMasks = resolved?.targetSettings.localMaskSettings
                ?? AgentV25AdvancedMapper.resolveMaskEdit(in: ["local.masks": val.foundationObject], stored: item.baseMasks, isHDREditing: false).stack
                ?? item.targetSettings.localMaskSettings
            let summary = AgentV25AdvancedMapper.summarizeMaskChanges(from: item.baseMasks, to: targetMasks)
            return summary.isEmpty ? "—" : summary
        }
        switch val {
        case .number(let n):
            return String(format: "%.2f", n)
        case .bool(let b):
            return b ? "true" : "false"
        case .string(let s):
            return s
        case .object:
            return "{…}"
        case .array(let arr):
            return "[\(arr.count)]"
        case .null:
            return "null"
        }
    }

    private func runAssistant() {
        errorText = nil
        statusNotice = nil
        isRunning = true
        let prompt = promptText.trimmingCharacters(in: .whitespacesAndNewlines)
        Task { @MainActor in
            defer { isRunning = false }
            do {
                let result = try await model.runDarkroomAssistant(
                    prompt: prompt.isEmpty ? L10n.text("均衡明暗与色彩") : prompt
                )
                proposal = result
                previewEnabled = true
            } catch {
                errorText = AgentSecretRedactor.redact(error.localizedDescription)
            }
        }
    }

    private func applyCurrentProposal(_ item: DarkroomAssistantProposal) {
        errorText = nil
        do {
            _ = try model.applyDarkroomProposal(item, confirmLargeJump: item.jumpConfirmed)
            previewEnabled = false
            statusNotice = model.agentController.statusMessage ?? L10n.text("已应用调整并写入版本历史")
        } catch {
            errorText = AgentSecretRedactor.redact(error.localizedDescription)
        }
    }

    private func saveAsPreset(_ item: DarkroomAssistantProposal) {
        errorText = nil
        let clean = presetNameDraft.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !clean.isEmpty else { return }
        do {
            let preset = try model.saveDarkroomProposalAsPreset(item, name: clean)
            showingSavePresetField = false
            statusNotice = L10n.format("已保存预设：%@", preset.name)
        } catch {
            errorText = error.localizedDescription
        }
    }
}
