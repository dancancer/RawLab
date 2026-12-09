import RawLabKit
import SwiftUI

struct IOSSpotHealWorkspaceView: View {
    @Binding var settings: RawSettings
    @Binding var selectedSpotID: String?
    @Binding var activeMode: SpotHealMode
    @Binding var activeSourceMode: SpotHealSourceMode
    @Binding var activeRadius: Double
    @Binding var activeFeather: Double
    @Binding var activeOpacity: Double
    let onEditingChanged: (Bool) -> Void
    let onResetAll: () -> Void

    @Environment(\.adjustmentInputContext) private var inputContext

    private var spotHeal: SpotHealSettings { settings.spotHealSettings }
    private var items: [SpotHealItem] { spotHeal.items }

    private var selectedItem: SpotHealItem? {
        if let selectedSpotID, let match = items.first(where: { $0.id == selectedSpotID }) {
            return match
        }
        return items.first
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            modeAndSourceControls
            parameterSliders
            spotStripSection
            if let item = selectedItem {
                selectedSpotActions(item)
            } else {
                Text(L10n.text("轻触或涂抹照片中的瑕疵以创建修复点；拖动边缘绿环可手动设置取样源。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .padding(.horizontal, 14)
            }
        }
        .padding(.vertical, 4)
    }

    private var modeAndSourceControls: some View {
        HStack(spacing: 8) {
            Picker(L10n.text("修复模式"), selection: modeBinding) {
                Text(L10n.text("修复")).tag(SpotHealMode.heal)
                Text(L10n.text("仿制")).tag(SpotHealMode.clone)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .accessibilityIdentifier("spotHeal.mode")

            Picker(L10n.text("取样源"), selection: sourceModeBinding) {
                Text(L10n.text("自动源")).tag(SpotHealSourceMode.auto)
                Text(L10n.text("手动源")).tag(SpotHealSourceMode.manual)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .accessibilityIdentifier("spotHeal.sourceMode")
        }
        .padding(.horizontal, 12)
    }

    private var parameterSliders: some View {
        VStack(spacing: 2) {
            AdjustmentControl(
                title: L10n.text("半径"),
                value: radiusBinding,
                range: SpotHealLimits.radiusRange,
                step: 0.002,
                defaultValue: 0.015,
                unit: "%",
                formatter: { String(format: "%.1f", locale: L10n.locale, $0 * 100) },
                displayScale: 100,
                identifier: "spotHeal.radius",
                compactNumber: true,
                compactDecimals: 1,
                onEditingChanged: selectedItem != nil ? onEditingChanged : { _ in }
            )
            AdjustmentControl(
                title: L10n.text("羽化"),
                value: featherBinding,
                range: SpotHealLimits.percentRange,
                step: 1,
                defaultValue: 50,
                unit: "%",
                formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                identifier: "spotHeal.feather",
                compactNumber: true,
                compactDecimals: 0,
                onEditingChanged: selectedItem != nil ? onEditingChanged : { _ in }
            )
            AdjustmentControl(
                title: L10n.text("不透明度"),
                value: opacityBinding,
                range: SpotHealLimits.percentRange,
                step: 1,
                defaultValue: 100,
                unit: "%",
                formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                identifier: "spotHeal.opacity",
                compactNumber: true,
                compactDecimals: 0,
                onEditingChanged: selectedItem != nil ? onEditingChanged : { _ in }
            )
        }
    }

    private var spotStripSection: some View {
        ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 6) {
                Text("\(items.count)/\(SpotHealLimits.maxItems)")
                    .font(.caption2.weight(.medium))
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
                    .padding(.horizontal, 6)

                ForEach(Array(items.enumerated()), id: \.element.id) { index, item in
                    let isSelected = item.id == selectedItem?.id
                    Button {
                        selectedSpotID = item.id
                        activeMode = item.mode
                        activeSourceMode = item.sourceMode
                        activeRadius = item.radius
                        activeFeather = item.feather
                        activeOpacity = item.opacity
                    } label: {
                        HStack(spacing: 4) {
                            Image(systemName: item.mode == .heal ? "bandage" : "doc.on.doc")
                                .font(.caption2)
                            Text("#\(index + 1)")
                                .font(.caption2.weight(isSelected ? .semibold : .regular))
                                .monospacedDigit()
                            if !item.enabled {
                                Image(systemName: "eye.slash")
                                    .font(.caption2)
                            }
                        }
                        .padding(.horizontal, 8)
                        .frame(minHeight: 32)
                        .foregroundStyle(item.enabled ? (isSelected ? Color.yellow : Color.primary) : Color.secondary)
                        .background(
                            RoundedRectangle(cornerRadius: 6)
                                .fill(isSelected ? Color.yellow.opacity(0.16) : Color.secondary.opacity(0.12))
                        )
                        .overlay(
                            RoundedRectangle(cornerRadius: 6)
                                .strokeBorder(isSelected ? Color.yellow.opacity(0.6) : Color.clear, lineWidth: 1)
                        )
                    }
                    .buttonStyle(.plain)
                    .accessibilityIdentifier("spotHeal.item.\(index)")
                }
            }
            .padding(.horizontal, 12)
        }
    }

    private func selectedSpotActions(_ item: SpotHealItem) -> some View {
        HStack(spacing: 8) {
            Button {
                onEditingChanged(true)
                updateSelectedItem(id: item.id) { $0.enabled.toggle() }
                onEditingChanged(false)
            } label: {
                Label(L10n.text(item.enabled ? "已启用" : "已禁用"), systemImage: item.enabled ? "eye.fill" : "eye.slash")
            }
            .buttonStyle(EditorCompactActionStyle(selected: item.enabled))
            .accessibilityIdentifier("spotHeal.item.enabled")

            Button(role: .destructive) {
                deleteItem(id: item.id)
            } label: {
                Label(L10n.text("删除标记"), systemImage: "trash")
            }
            .buttonStyle(EditorCompactActionStyle())
            .accessibilityIdentifier("spotHeal.item.delete")

            Spacer(minLength: 4)

            if !items.isEmpty {
                Button(role: .destructive) {
                    onResetAll()
                } label: {
                    Text(L10n.text("全部清除"))
                }
                .buttonStyle(EditorCompactActionStyle())
                .accessibilityIdentifier("spotHeal.clearAll")
            }
        }
        .padding(.horizontal, 12)
    }

    // MARK: - Bindings

    private var modeBinding: Binding<SpotHealMode> {
        Binding(
            get: { selectedItem?.mode ?? activeMode },
            set: { next in
                activeMode = next
                if let id = selectedItem?.id, inputContext.isCurrent(), inputContext.canChange() {
                    onEditingChanged(true)
                    updateSelectedItem(id: id) { $0.mode = next }
                    onEditingChanged(false)
                }
            }
        )
    }

    private var sourceModeBinding: Binding<SpotHealSourceMode> {
        Binding(
            get: { selectedItem?.sourceMode ?? activeSourceMode },
            set: { next in
                activeSourceMode = next
                if let id = selectedItem?.id, inputContext.isCurrent(), inputContext.canChange() {
                    onEditingChanged(true)
                    updateSelectedItem(id: id) { item in
                        item.sourceMode = next
                        if next == .manual {
                            let dx = item.source.x - item.target.x
                            let dy = item.source.y - item.target.y
                            if hypot(dx, dy) < 0.01 {
                                let offsetX = item.target.x + 0.08 <= 1.0 ? item.target.x + 0.08 : max(0.0, item.target.x - 0.08)
                                item.source = SpotHealPoint(x: offsetX, y: item.target.y).clamped()
                            }
                        }
                    }
                    onEditingChanged(false)
                }
            }
        )
    }

    private var radiusBinding: Binding<Double> {
        Binding(
            get: { selectedItem?.radius ?? activeRadius },
            set: { next in
                activeRadius = next
                if let id = selectedItem?.id, inputContext.isCurrent(), inputContext.canChange() {
                    updateSelectedItem(id: id) { $0.radius = next }
                }
            }
        )
    }

    private var featherBinding: Binding<Double> {
        Binding(
            get: { selectedItem?.feather ?? activeFeather },
            set: { next in
                activeFeather = next
                if let id = selectedItem?.id, inputContext.isCurrent(), inputContext.canChange() {
                    updateSelectedItem(id: id) { $0.feather = next }
                }
            }
        )
    }

    private var opacityBinding: Binding<Double> {
        Binding(
            get: { selectedItem?.opacity ?? activeOpacity },
            set: { next in
                activeOpacity = next
                if let id = selectedItem?.id, inputContext.isCurrent(), inputContext.canChange() {
                    updateSelectedItem(id: id) { $0.opacity = next }
                }
            }
        )
    }

    private func updateSelectedItem(id: String, _ transform: (inout SpotHealItem) -> Void) {
        var next = settings
        var updated = next.spotHealSettings
        guard let idx = updated.items.firstIndex(where: { $0.id == id }) else { return }
        var item = updated.items[idx]
        transform(&item)
        updated.items[idx] = item.canonicalClamped()
        next.spotHealSettings = updated.canonicalClamped()
        settings = next
    }

    private func deleteItem(id: String) {
        onEditingChanged(true)
        var next = settings
        var updated = next.spotHealSettings
        updated.items.removeAll { $0.id == id }
        next.spotHealSettings = updated.canonicalClamped()
        settings = next
        onEditingChanged(false)
        selectedSpotID = next.spotHealSettings.items.first?.id
    }
}
