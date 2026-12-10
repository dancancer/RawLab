import RawLabKit
import SwiftUI

struct SpotHealInspector: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    let resetVersion: Int

    private var items: [SpotHealItem] {
        model.settings.spotHealSettings.items
    }

    var body: some View {
        let _ = localizationLocale
        ScrollView {
            VStack(alignment: .leading, spacing: 10) {
                if model.settings.isHDREditing {
                    Text(L10n.text("HDR 模式暂不支持污点修复。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .padding(10)
                        .accessibilityIdentifier("spotHeal.hdrDisabled")
                } else {
                    toolSettingsSection
                    Divider()
                    itemsListSection
                }
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 8)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .disabled(model.result == nil && !model.settings.isHDREditing)
    }

    private var toolSettingsSection: some View {
        let selected = model.selectedSpotHealItem
        return VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(L10n.text("修复模式"))
                    .font(.system(size: 12, weight: .semibold))
                Spacer()
                Text("\(items.count)/\(SpotHealLimits.maxItems)")
                    .font(.caption2.monospacedDigit())
                    .foregroundStyle(.secondary)
                Button {
                    model.resetAllSpotHeal()
                } label: {
                    Image(systemName: "arrow.counterclockwise")
                }
                .buttonStyle(.borderless)
                .controlSize(.small)
                .disabled(items.isEmpty)
                .help(L10n.text("重置全部污点"))
                .accessibilityLabel(L10n.text("重置全部污点"))
                .accessibilityIdentifier("spotHeal.resetAll")
            }

            Picker(L10n.text("修复模式"), selection: Binding(
                get: { selected?.mode ?? model.spotHealToolMode },
                set: { next in
                    model.spotHealToolMode = next
                    if let sid = model.selectedSpotHealID {
                        model.updateSpotHealItem(id: sid) { $0.mode = next }
                    }
                }
            )) {
                Text(L10n.text("修复")).tag(SpotHealMode.heal)
                Text(L10n.text("仿制")).tag(SpotHealMode.clone)
            }
            .pickerStyle(.segmented)
            .controlSize(.small)
            .accessibilityIdentifier("spotHeal.mode")

            Picker(L10n.text("采样源"), selection: Binding(
                get: { selected?.sourceMode ?? model.spotHealToolSourceMode },
                set: { next in
                    model.spotHealToolSourceMode = next
                    if let sid = model.selectedSpotHealID {
                        model.updateSpotHealItem(id: sid) { item in
                            if item.sourceMode != next {
                                item.sourceMode = next
                                if next == .manual {
                                    item.source = EditorModel.defaultManualSource(near: item.target, radius: item.radius)
                                }
                            }
                        }
                    }
                }
            )) {
                Text(L10n.text("自动源")).tag(SpotHealSourceMode.auto)
                Text(L10n.text("手动源")).tag(SpotHealSourceMode.manual)
            }
            .pickerStyle(.segmented)
            .controlSize(.small)
            .accessibilityIdentifier("spotHeal.sourceMode")

            ParameterRow(
                title: L10n.text("大小"),
                value: Binding(
                    get: { (selected?.radius ?? model.spotHealToolRadius) * 100.0 },
                    set: { val in
                        let next = val / 100.0
                        model.spotHealToolRadius = next
                        if let sid = model.selectedSpotHealID {
                            model.updateSpotHealItem(id: sid) { $0.radius = next }
                        }
                    }
                ),
                range: 0.05...25.0,
                defaultValue: 1.5,
                unit: "%",
                precision: .exposure,
                identifier: "spotHeal.value.radius",
                onEditingChanged: model.setInteracting,
                externalResetRevision: resetVersion,
                compact: true
            )
            .id("spotRadius.\(selected?.id ?? "tool").\(resetVersion)")

            ParameterRow(
                title: L10n.text("羽化"),
                value: Binding(
                    get: { selected?.feather ?? model.spotHealToolFeather },
                    set: { val in
                        model.spotHealToolFeather = val
                        if let sid = model.selectedSpotHealID {
                            model.updateSpotHealItem(id: sid) { $0.feather = val }
                        }
                    }
                ),
                range: 0...100,
                defaultValue: 50,
                unit: "%",
                precision: .standard,
                identifier: "spotHeal.value.feather",
                onEditingChanged: model.setInteracting,
                externalResetRevision: resetVersion,
                compact: true
            )
            .id("spotFeather.\(selected?.id ?? "tool").\(resetVersion)")

            ParameterRow(
                title: L10n.text("不透明度"),
                value: Binding(
                    get: { selected?.opacity ?? model.spotHealToolOpacity },
                    set: { val in
                        model.spotHealToolOpacity = val
                        if let sid = model.selectedSpotHealID {
                            model.updateSpotHealItem(id: sid) { $0.opacity = val }
                        }
                    }
                ),
                range: 0...100,
                defaultValue: 100,
                unit: "%",
                precision: .standard,
                identifier: "spotHeal.value.opacity",
                onEditingChanged: model.setInteracting,
                externalResetRevision: resetVersion,
                compact: true
            )
            .id("spotOpacity.\(selected?.id ?? "tool").\(resetVersion)")

            Text(L10n.text("点击或涂抹添加污点修复；按住 Option 点击设置手动源，或在照片上拖动采样源圈。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    @ViewBuilder
    private var itemsListSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(L10n.text("污点列表"))
                .font(.system(size: 12, weight: .semibold))
            if items.isEmpty {
                Text(L10n.text("尚无污点修复条目。直接在照片上点击或拖动即可修复。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .accessibilityIdentifier("spotHeal.empty")
            } else {
                VStack(spacing: 4) {
                    ForEach(Array(items.enumerated()), id: \.element.id) { index, item in
                        spotRow(item, index: index)
                    }
                }
            }
        }
    }

    private func spotRow(_ item: SpotHealItem, index: Int) -> some View {
        let selected = item.id == model.selectedSpotHealID
        return HStack(spacing: 6) {
            Button {
                model.selectedSpotHealID = item.id
                model.spotHealToolMode = item.mode
                model.spotHealToolSourceMode = item.sourceMode
                model.spotHealToolRadius = item.radius
                model.spotHealToolFeather = item.feather
                model.spotHealToolOpacity = item.opacity
            } label: {
                HStack(spacing: 5) {
                    Image(systemName: item.shape == .stroke ? "scribble.variable" : "circle.dashed")
                        .font(.system(size: 11))
                        .foregroundStyle(selected ? .yellow : .secondary)
                    Text("#\(index + 1) · \(L10n.text(item.mode == .heal ? "修复" : "仿制"))")
                        .font(.system(size: 11, weight: selected ? .semibold : .regular))
                        .monospacedDigit()
                    Text(L10n.text(item.sourceMode == .auto ? "自动" : "手动"))
                        .font(.system(size: 10))
                        .foregroundStyle(.secondary)
                    Spacer(minLength: 2)
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("spotHeal.item.\(index)")
            .accessibilityAddTraits(selected ? .isSelected : [])
            .accessibilityValue(L10n.text(item.enabled ? "已启用" : "已停用"))

            Button {
                model.updateSpotHealItem(id: item.id) { $0.enabled.toggle() }
            } label: {
                Image(systemName: item.enabled ? "eye" : "eye.slash")
                    .font(.system(size: 11))
                    .foregroundStyle(item.enabled ? .primary : .secondary)
            }
            .buttonStyle(.borderless)
            .help(L10n.text(item.enabled ? "停用" : "启用"))
            .accessibilityIdentifier("spotHeal.item.toggle.\(index)")

            Button {
                model.deleteSpotHealItem(id: item.id)
            } label: {
                Image(systemName: "trash")
                    .font(.system(size: 10))
            }
            .buttonStyle(.borderless)
            .help(L10n.text("删除"))
            .accessibilityIdentifier("spotHeal.item.delete.\(index)")
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 4)
        .background(selected ? Color.yellow.opacity(0.14) : Color.primary.opacity(0.04), in: RoundedRectangle(cornerRadius: 5))
        .overlay {
            if selected {
                RoundedRectangle(cornerRadius: 5).stroke(Color.yellow.opacity(0.55), lineWidth: 1)
            }
        }
    }
}
