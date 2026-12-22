import RawLabKit
import SwiftUI

struct IOSAdjustmentScopeEditor: View {
    @Binding var scope: String
    @Binding var fields: Set<AdjustmentTransferField>
    @Binding var includeMasks: Bool
    @Binding var includeHeal: Bool
    @Binding var includeCaptureSharpening: Bool
    let preview: Result<AdjustmentTransferPayload, Error>
    let lookName: (String, String) -> String?
    let errorMessage: (Error) -> String
    var identifier = "adjustment.copy"
    var fieldIdentifier = "adjustment"
    var titleKey = "复制范围"
    var sourceName: String?
    var allowed = AdjustmentTransferField.legacyFields
    var allowMasksAndHeal = false
    var allowCaptureSharpening = false

    init(
        scope: Binding<String>,
        fields: Binding<Set<AdjustmentTransferField>>,
        includeMasks: Binding<Bool> = .constant(false),
        includeHeal: Binding<Bool> = .constant(false),
        includeCaptureSharpening: Binding<Bool> = .constant(false),
        preview: Result<AdjustmentTransferPayload, Error>,
        lookName: @escaping (String, String) -> String?,
        errorMessage: @escaping (Error) -> String,
        identifier: String = "adjustment.copy",
        fieldIdentifier: String = "adjustment",
        titleKey: String = "复制范围",
        sourceName: String? = nil,
        allowed: Set<AdjustmentTransferField> = AdjustmentTransferField.legacyFields,
        allowMasksAndHeal: Bool = false,
        allowCaptureSharpening: Bool = false
    ) {
        _scope = scope
        _fields = fields
        _includeMasks = includeMasks
        _includeHeal = includeHeal
        _includeCaptureSharpening = includeCaptureSharpening
        self.preview = preview
        self.lookName = lookName
        self.errorMessage = errorMessage
        self.identifier = identifier
        self.fieldIdentifier = fieldIdentifier
        self.titleKey = titleKey
        self.sourceName = sourceName
        self.allowed = allowed
        self.allowMasksAndHeal = allowMasksAndHeal
        self.allowCaptureSharpening = allowCaptureSharpening
    }

    var body: some View {
        Section {
            if let sourceName { Text(sourceName).font(.headline) }
            Picker(L10n.text(titleKey), selection: $scope) {
                Text(L10n.text("全部")).tag("all")
                Text(L10n.text("仅已修改")).tag("modified")
                Text(L10n.text("自定义")).tag("custom")
            }.accessibilityIdentifier("\(identifier).scope")
            IOSAdjustmentScopeSummaryView(preview: preview, modified: scope == "modified", lookName: lookName,
                errorMessage: errorMessage, identifier: identifier + ".summary", showsGroups: scope != "custom")
            if allowMasksAndHeal {
                Toggle(isOn: $includeMasks) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(L10n.text("局部蒙版"))
                        if let payload = try? preview.get(),
                           let text = AdjustmentTransferSummary(payload: payload).localMasksText {
                            Text(text)
                                .font(.caption).foregroundStyle(.secondary).monospacedDigit()
                        }
                    }
                }
                .accessibilityIdentifier("\(fieldIdentifier).field.local_masks")

                Toggle(isOn: $includeHeal) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(L10n.text("污点修复"))
                        if let payload = try? preview.get(),
                           let text = AdjustmentTransferSummary(payload: payload).spotHealText {
                            Text(text)
                                .font(.caption).foregroundStyle(.secondary).monospacedDigit()
                        }
                    }
                }
                .accessibilityIdentifier("\(fieldIdentifier).field.spot_heal")
            }
            if allowCaptureSharpening {
                Toggle(isOn: $includeCaptureSharpening) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(L10n.text("捕获锐化"))
                        if let payload = try? preview.get(),
                           let text = AdjustmentTransferSummary(payload: payload).captureSharpeningText {
                            Text(text)
                                .font(.caption).foregroundStyle(.secondary).monospacedDigit()
                        }
                    }
                }
                .accessibilityIdentifier("\(fieldIdentifier).field.capture_sharpening")
            }
        }
        if scope == "custom" {
            Section {
                Button(L10n.text("清空选择")) {
                    fields.removeAll()
                    includeMasks = false
                    includeHeal = false
                    includeCaptureSharpening = false
                }.accessibilityIdentifier("\(identifier).clear")
                ForEach(["looks", "light", "color", "effects", "detail", "geometry"].filter { group in allowed.contains { $0.group==group } }, id: \.self) { group in
                    DisclosureGroup {
                        let members = AdjustmentTransferField.allCases.filter { $0.group == group && allowed.contains($0) }
                        Toggle(L10n.text("选择此组"), isOn: groupBinding(members))
                        ForEach(members.filter { $0.hslLocation == nil }, id: \.rawValue) { fieldToggle($0) }
                        if members.contains(where:{ $0.hslLocation != nil }) {
                            ForEach(HSLAxis.allCases) { axis in
                                DisclosureGroup {
                                    let channelFields = members.filter { $0.hslLocation?.axis == axis.rawValue }
                                    Toggle(L10n.text("选择此组"), isOn: groupBinding(channelFields))
                                    ForEach(channelFields, id: \.rawValue) { fieldToggle($0) }
                                } label: {
                                    Text("HSL · \(axis.title)").accessibilityIdentifier("\(fieldIdentifier).axis.\(axis.rawValue)")
                                }
                            }
                        }
                    } label: {
                        let members = allowed.filter { $0.group == group }
                        Text(AdjustmentTransferField.groupTitle(group) + " · " + String(members.filter { fields.contains($0) }.count) + "/" + String(members.count)).accessibilityIdentifier("\(fieldIdentifier).group.\(group)")
                    }
                }
            }
        }
    }

    private func fieldToggle(_ field: AdjustmentTransferField) -> some View {
        Toggle(isOn: groupBinding([field])) {
            VStack(alignment: .leading, spacing: 3) {
                Text(field.displayTitle)
                if let payload = try? preview.get(), payload.fields.contains(field) {
                    Text(AdjustmentTransferSummary(payload: payload).valueText(for: field, lookName: lookName))
                        .font(.caption).foregroundStyle(.secondary).monospacedDigit()
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier(identifier + ".summary.value." + field.rawValue)
                }
            }
        }.accessibilityIdentifier("\(fieldIdentifier).field.\(field.rawValue)")
    }
    private func groupBinding(_ members: [AdjustmentTransferField]) -> Binding<Bool> {
        Binding(get: { Set(members).isSubset(of: fields) }, set: {
            if $0 { fields.formUnion(members) } else { fields.subtract(members) }
        })
    }
}
