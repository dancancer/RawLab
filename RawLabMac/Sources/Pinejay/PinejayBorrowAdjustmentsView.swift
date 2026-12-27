import RawLabKit
import SwiftUI

/// 从松鸦参考照片借用调整弹窗：
/// - 复用 `AdjustmentTransferPayload` 与 `AdjustmentTransferSession` 应用到当前照片（算一步，支持一步撤销）；
/// - 裁切、旋转、局部调整、修补默认不勾；
/// - 缺失外观文件与本机版本不认识的参数明白列出且不可勾选，其余参数照常可借。
struct PinejayBorrowAdjustmentsView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    @Bindable var pinejay: PinejayLibraryController
    let reference: PinejayReferenceContext
    var preloadedPlan: PinejayReferenceBorrowPlan? = nil
    var onClose: (() -> Void)? = nil

    @Environment(\.dismiss) private var dismiss
    @State private var plan: PinejayReferenceBorrowPlan?
    @State private var loading = false
    @State private var loadError: String?
    @State private var selectedFields: Set<AdjustmentTransferField> = []
    @State private var includeMasks = false
    @State private var includeHeal = false
    @State private var includeCaptureSharpening = false
    @State private var expandedGroups: Set<String> = []
    @State private var applyError: String?
    @State private var applying = false
    @State private var initialized = false

    private var selectedCount: Int {
        selectedFields.count
            + (includeMasks ? 1 : 0)
            + (includeHeal ? 1 : 0)
            + (includeCaptureSharpening ? 1 : 0)
    }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                Text(L10n.text("借用调整")).font(.title2.weight(.semibold))
                Spacer()
                Button(L10n.text("关闭")) { close() }
                    .keyboardShortcut(.cancelAction)
                    .accessibilityIdentifier("pinejay.borrow.close")
            }

            sourceHeader

            if loading {
                VStack(spacing: 10) {
                    ProgressView().controlSize(.small)
                    Text(L10n.text("正在读取参考照片的调整…"))
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, minHeight: 220)
            } else if let loadError {
                VStack(spacing: 10) {
                    Image(systemName: "exclamationmark.triangle")
                        .foregroundStyle(.yellow)
                    Text(loadError)
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .multilineTextAlignment(.center)
                    Button(L10n.text("重试")) { startLoad() }
                        .controlSize(.small)
                }
                .frame(maxWidth: .infinity, minHeight: 220)
            } else if let plan {
                planEditor(plan)
            }

            if let applyError {
                Text(applyError)
                    .font(.callout)
                    .foregroundStyle(.yellow)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("pinejay.borrow.error")
            }
        }
        .padding(24)
        .frame(width: 600)
        .frame(minHeight: 400, maxHeight: 680)
        .background(Color(nsColor: .windowBackgroundColor))
        .preferredColorScheme(.dark)
        .onAppear {
            guard !initialized else { return }
            initialized = true
            if let preloadedPlan {
                applyLoadedPlan(preloadedPlan)
            } else {
                startLoad()
            }
        }
        .onChange(of: model.sourceRevision) { _, _ in close() }
        .onDisappear { model.adjustmentSheetBorrowReference = nil }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.borrow.sheet")
    }

    private var sourceHeader: some View {
        VStack(alignment: .leading, spacing: 3) {
            let refTitle = reference.takenDate.map { "\(reference.fileName) · \($0)" } ?? reference.fileName
            Text(L10n.format("参考来源：%@", refTitle))
                .font(.headline)
                .lineLimit(1)
                .truncationMode(.middle)
            if let targetName = model.displayFileName {
                Text(L10n.format("应用到当前照片：%@", targetName))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
        }
    }

    @ViewBuilder
    private func planEditor(_ plan: PinejayReferenceBorrowPlan) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            if plan.hasWarnings {
                warningsBox(plan)
            }

            HStack(spacing: 10) {
                Text(L10n.format("已选 %@ 项", String(selectedCount)))
                    .font(.callout.weight(.medium))
                    .monospacedDigit()
                Spacer()
                Button(L10n.text("恢复默认选择")) {
                    selectedFields = plan.defaultSelectedFields
                    includeMasks = false
                    includeHeal = false
                    includeCaptureSharpening = false
                    applyError = nil
                }
                .buttonStyle(.bordered)
                .controlSize(.small)
                .accessibilityIdentifier("pinejay.borrow.resetDefault")

                Button(L10n.text("清空选择")) {
                    selectedFields.removeAll()
                    includeMasks = false
                    includeHeal = false
                    includeCaptureSharpening = false
                    applyError = nil
                }
                .buttonStyle(.bordered)
                .controlSize(.small)
                .disabled(selectedCount == 0)
                .accessibilityIdentifier("pinejay.borrow.clear")
            }

            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    if plan.hasMasks || plan.hasHeal || plan.hasCaptureSharpening {
                        localAndDetailOptions(plan)
                        Divider()
                    }

                    Text(L10n.text("裁切、旋转、局部调整和修补默认不勾选。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)

                    if !plan.unknownParameters.isEmpty {
                        unknownParametersSection(plan.unknownParameters)
                        Divider()
                    }

                    ForEach(visibleGroups(for: plan), id: \.self) { group in
                        groupSection(group, plan: plan)
                    }
                }
                .padding(.trailing, 8)
                .frame(maxWidth: .infinity, alignment: .leading)
                .tint(.yellow)
            }
            .frame(minHeight: 220, maxHeight: 380)

            HStack {
                Spacer()
                Button(L10n.text("取消")) { close() }
                    .buttonStyle(.bordered)
                Button(L10n.text("应用到当前照片")) {
                    applyBorrowedAdjustments(plan)
                }
                .buttonStyle(.borderedProminent)
                .tint(.yellow)
                .disabled(selectedCount == 0 || applying || model.isEditingLocked || model.file == nil)
                .accessibilityIdentifier("pinejay.borrow.apply")
            }
        }
    }

    private func warningsBox(_ plan: PinejayReferenceBorrowPlan) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            if let missingLook = plan.missingLookName {
                HStack(alignment: .top, spacing: 6) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .font(.caption)
                        .foregroundStyle(.yellow)
                    Text(L10n.format("参考照片使用了本机没有的外观文件（%@），外观项无法勾选，其他调整仍可借用。", missingLook))
                        .font(.caption)
                        .foregroundStyle(.primary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .accessibilityIdentifier("pinejay.borrow.warning.missingLook")
            }
            if !plan.unknownParameters.isEmpty {
                let sep = localizationLocale.identifier.hasPrefix("zh") || localizationLocale.identifier.hasPrefix("ja") ? "、" : ", "
                HStack(alignment: .top, spacing: 6) {
                    Image(systemName: "info.circle.fill")
                        .font(.caption)
                        .foregroundStyle(.yellow)
                    Text(L10n.format("参考照片包含当前版本不认识的参数（%@），这些项无法勾选，其他调整仍可借用。", plan.unknownParameters.joined(separator: sep)))
                        .font(.caption)
                        .foregroundStyle(.primary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .accessibilityIdentifier("pinejay.borrow.warning.unknownParams")
            }
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(white: 0.16), in: RoundedRectangle(cornerRadius: 6))
        .overlay {
            RoundedRectangle(cornerRadius: 6)
                .strokeBorder(Color.yellow.opacity(0.42), lineWidth: 1)
        }
    }

    @ViewBuilder
    private func localAndDetailOptions(_ plan: PinejayReferenceBorrowPlan) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            if plan.hasMasks {
                Toggle(L10n.text("局部蒙版"), isOn: $includeMasks)
                    .disabled(model.settings.isHDREditing)
                    .accessibilityIdentifier("pinejay.borrow.masks")
            }
            if plan.hasHeal {
                Toggle(L10n.text("污点修复"), isOn: $includeHeal)
                    .disabled(model.settings.isHDREditing)
                    .accessibilityIdentifier("pinejay.borrow.heal")
            }
            if plan.hasCaptureSharpening && model.canTransferCaptureSharpening {
                Toggle(L10n.text("捕获锐化"), isOn: $includeCaptureSharpening)
                    .accessibilityIdentifier("pinejay.borrow.captureSharpening")
            }
        }
    }

    private func visibleGroups(for plan: PinejayReferenceBorrowPlan) -> [String] {
        ["looks", "light", "color", "effects", "detail", "geometry"].filter { group in
            plan.allowedFields.contains { $0.group == group }
        }
    }

    private func groupSection(_ group: String, plan: PinejayReferenceBorrowPlan) -> some View {
        let members = AdjustmentTransferField.allCases.filter { $0.group == group && plan.allowedFields.contains($0) }
        let selectableMembers = members.filter { plan.disabledFields[$0] == nil }
        let selectedInGroup = members.filter { selectedFields.contains($0) }.count
        return DisclosureGroup(isExpanded: Binding(
            get: { expandedGroups.contains(group) },
            set: { if $0 { expandedGroups.insert(group) } else { expandedGroups.remove(group) } }
        )) {
            VStack(alignment: .leading, spacing: 6) {
                Toggle(L10n.text("选择此组"), isOn: groupBinding(selectableMembers))
                    .fontWeight(.medium)
                    .disabled(selectableMembers.isEmpty)
                ForEach(members.filter { $0.hslLocation == nil }, id: \.rawValue) { field in
                    fieldToggle(field, plan: plan)
                }
                if members.contains(where: { $0.hslLocation != nil }) {
                    ForEach(HSLAxis.allCases) { axis in
                        DisclosureGroup("HSL · \(axis.title)") {
                            let items = members.filter { $0.hslLocation?.axis == axis.rawValue }
                            let selectableItems = items.filter { plan.disabledFields[$0] == nil }
                            Toggle(L10n.text("选择此组"), isOn: groupBinding(selectableItems))
                                .disabled(selectableItems.isEmpty)
                            ForEach(items, id: \.rawValue) { field in
                                fieldToggle(field, plan: plan)
                            }
                        }
                        .padding(.leading, 12)
                    }
                }
            }
            .padding(.top, 4)
            .frame(maxWidth: .infinity, alignment: .leading)
        } label: {
            Text(AdjustmentTransferField.groupTitle(group) + " · \(selectedInGroup)/\(members.count)")
                .fontWeight(.medium)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private func fieldToggle(_ field: AdjustmentTransferField, plan: PinejayReferenceBorrowPlan) -> some View {
        let disabledReason = plan.disabledFields[field]
        return Toggle(isOn: Binding(
            get: { disabledReason == nil && selectedFields.contains(field) },
            set: { enabled in
                guard disabledReason == nil else { return }
                if enabled { selectedFields.insert(field) } else { selectedFields.remove(field) }
            }
        )) {
            VStack(alignment: .leading, spacing: 2) {
                Text(field.displayTitle)
                    .foregroundStyle(disabledReason == nil ? .primary : .secondary)
                if let disabledReason {
                    Text(disabledReason)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                } else if let fullPayload = plan.fullPreviewPayload, fullPayload.fields.contains(field) {
                    Text(AdjustmentTransferSummary(payload: fullPayload, analogAvailable: model.adjustmentAnalogAvailable)
                        .valueText(for: field, lookName: model.adjustmentSummaryLookName))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .monospacedDigit()
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
        .disabled(disabledReason != nil)
        .padding(.leading, 12)
        .accessibilityIdentifier("pinejay.borrow.field.\(field.rawValue)")
    }

    private func unknownParametersSection(_ params: [String]) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(L10n.text("本机版本不认识的参数"))
                .font(.subheadline.weight(.medium))
                .foregroundStyle(.secondary)
            ForEach(params, id: \.self) { param in
                Toggle(isOn: .constant(false)) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(param)
                            .foregroundStyle(.secondary)
                        Text(L10n.text("本机版本不认识此参数，无法借用"))
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
                .disabled(true)
                .padding(.leading, 12)
                .accessibilityIdentifier("pinejay.borrow.unknown.\(param)")
            }
        }
    }

    private func groupBinding(_ members: [AdjustmentTransferField]) -> Binding<Bool> {
        Binding(
            get: { !members.isEmpty && Set(members).isSubset(of: selectedFields) },
            set: { selected in
                if selected { selectedFields.formUnion(members) }
                else { selectedFields.subtract(members) }
            }
        )
    }

    private func startLoad() {
        loading = true
        loadError = nil
        applyError = nil
        Task { @MainActor in
            do {
                let loaded = try await pinejay.referenceFinder.loadBorrowPlan(for: reference, in: model)
                loading = false
                applyLoadedPlan(loaded)
            } catch is CancellationError {
                loading = false
            } catch {
                loading = false
                loadError = error.localizedDescription
            }
        }
    }

    private func applyLoadedPlan(_ loaded: PinejayReferenceBorrowPlan) {
        plan = loaded
        selectedFields = loaded.defaultSelectedFields
        includeMasks = false
        includeHeal = false
        includeCaptureSharpening = false
        var initialExpanded = Set(loaded.defaultSelectedFields.map(\.group))
        initialExpanded.formUnion(loaded.disabledFields.keys.map(\.group))
        if initialExpanded.isEmpty { initialExpanded = ["light", "color"] }
        expandedGroups = initialExpanded
    }

    private func applyBorrowedAdjustments(_ plan: PinejayReferenceBorrowPlan) {
        guard let currentFile = model.file else { return }
        applying = true
        applyError = nil
        defer { applying = false }
        do {
            let payload = try plan.previewPayload(
                fields: selectedFields,
                includeMasks: includeMasks,
                includeHeal: includeHeal,
                includeCaptureSharpening: includeCaptureSharpening
            )
            let prepared = try model.prepareAdjustmentPaste(payload: payload, targets: [currentFile], action: .paste)
            if let targetError = prepared.targets.first?.error {
                applyError = model.adjustmentErrorMessage(targetError)
                return
            }
            model.applyAdjustmentPaste(prepared)
            if let failure = model.adjustmentOutcomes.first(where: { [.blocked, .failed, .conflict].contains($0.status) }) {
                applyError = model.adjustmentErrorMessage(failure.error ?? AdjustmentTransferError.incompatible("target"))
                return
            }
            close()
        } catch {
            applyError = model.adjustmentErrorMessage(error)
        }
    }

    private func close() {
        if let onClose { onClose() } else { dismiss() }
    }
}
