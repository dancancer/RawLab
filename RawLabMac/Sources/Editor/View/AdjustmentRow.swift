import RawLabKit
import AppKit
import SwiftUI

struct RoundParameterSlider: NSViewRepresentable {
    @Environment(\.isEnabled) private var isEnabled
    @Binding var value: Double
    let range: ClosedRange<Double>
    let defaultValue: Double
    let precision: ParameterPrecision
    let mapping: ParameterSliderMapping
    let colors: [Color]
    let onEditingChanged: (Bool) -> Void
    var onOptionDraggingChanged: ((Bool) -> Void)? = nil
    var disabledToolTip: String? = nil

    func makeCoordinator() -> Coordinator { Coordinator(self) }
    func makeNSView(context: Context) -> NativeParameterSlider {
        let slider = NativeParameterSlider()
        slider.cell = RoundParameterSliderCell()
        slider.minValue = 0; slider.maxValue = 1
        slider.isContinuous = true
        slider.target = context.coordinator
        slider.action = #selector(Coordinator.changed(_:))
        slider.onEditingChanged = { [weak coordinator = context.coordinator] in coordinator?.parent.onEditingChanged($0) }
        slider.onOptionDraggingChanged = { [weak coordinator = context.coordinator] in coordinator?.parent.onOptionDraggingChanged?($0) }
        slider.onStep = { [weak coordinator = context.coordinator] direction, fine in
            coordinator?.step(direction, fine: fine)
        }
        return slider
    }
    func updateNSView(_ slider: NativeParameterSlider, context: Context) {
        context.coordinator.parent = self
        slider.isEnabled = isEnabled
        if disabledToolTip != nil || slider.toolTip != nil {
            slider.toolTip = disabledToolTip
        }
        slider.doubleValue = mapping.position(for: value, in: range)
        if let cell = slider.cell as? RoundParameterSliderCell {
            cell.defaultPosition = mapping.position(for: defaultValue, in: range)
            cell.colors = colors.map { NSColor($0) }
        }
        slider.needsDisplay = true
    }
    final class Coordinator: NSObject {
        var parent: RoundParameterSlider
        init(_ parent: RoundParameterSlider) { self.parent = parent }
        @objc func changed(_ slider: NSSlider) {
            parent.value = parent.precision.snapped(parent.mapping.value(at: slider.doubleValue, in: parent.range), in: parent.range)
        }
        func step(_ direction: Int, fine: Bool) {
            guard ParameterValueField.commitPendingInputs() else { return }
            parent.value = parent.precision.stepped(parent.value, direction: direction, fine: fine, in: parent.range)
        }
    }
}

final class NativeParameterSlider: NSSlider {
    var onEditingChanged: ((Bool) -> Void)?
    var onOptionDraggingChanged: ((Bool) -> Void)?
    var onStep: ((Int, Bool) -> Void)?
    override func mouseDown(with event: NSEvent) {
        guard isEnabled, ParameterValueField.commitPendingInputs() else { return }
        onEditingChanged?(true)
        var optionActive = event.modifierFlags.contains(.option)
        if onOptionDraggingChanged != nil { onOptionDraggingChanged?(optionActive) }
        let monitor = onOptionDraggingChanged == nil ? nil : NSEvent.addLocalMonitorForEvents(matching: .flagsChanged) { [weak self] ev in
            let nextOption = ev.modifierFlags.contains(.option)
            if nextOption != optionActive {
                optionActive = nextOption
                self?.onOptionDraggingChanged?(nextOption)
            }
            return ev
        }
        defer {
            if let monitor { NSEvent.removeMonitor(monitor) }
            if optionActive { onOptionDraggingChanged?(false) }
            onEditingChanged?(false)
        }
        super.mouseDown(with: event)
    }
    override func keyDown(with event: NSEvent) {
        if [123, 124, 125, 126].contains(event.keyCode), isEnabled {
            onStep?([124, 126].contains(event.keyCode) ? 1 : -1, event.modifierFlags.contains(.shift))
        } else { super.keyDown(with: event) }
    }
    override func accessibilityPerformIncrement() -> Bool {
        guard isEnabled else { return false }; onStep?(1, true); return true
    }
    override func accessibilityPerformDecrement() -> Bool {
        guard isEnabled else { return false }; onStep?(-1, true); return true
    }
}

final class RoundParameterSliderCell: NSSliderCell {
    var defaultPosition = 0.0
    var colors: [NSColor] = []
    override func drawBar(inside rect: NSRect, flipped: Bool) {
        // AppKit tracks the center of the knob between these insets.
        let inset = knobThickness / 2
        guard rect.width > 2 * inset else { return }
        let track = NSRect(x: rect.minX + inset, y: rect.midY - 1.5, width: rect.width - 2 * inset, height: 3)
        let path = NSBezierPath(roundedRect: track, xRadius: 1.5, yRadius: 1.5)
        NSColor.separatorColor.setFill(); path.fill()
        if colors.count > 1 { NSGradient(colors: colors)?.draw(in: path, angle: 0) }
        let defaultX = track.minX + track.width * defaultPosition
        NSGraphicsContext.saveGraphicsState()
        defer { NSGraphicsContext.restoreGraphicsState() }
        path.addClip()
        NSColor.labelColor.setFill()
        NSBezierPath(ovalIn: NSRect(x: defaultX - 1.5, y: track.midY - 1.5, width: 3, height: 3)).fill()
    }
    override func drawKnob(_ knobRect: NSRect) {
        let circle = NSBezierPath(ovalIn: NSRect(x: knobRect.midX - 7, y: knobRect.midY - 7, width: 14, height: 14))
        (isEnabled ? NSColor.white : NSColor.disabledControlTextColor).setFill(); circle.fill()
        NSColor.black.withAlphaComponent(0.2).setStroke(); circle.lineWidth = 0.5; circle.stroke()
    }
}

struct ParameterRow: View {
    let title: String
    @Binding var value: Double
    let range: ClosedRange<Double>
    let defaultValue: Double
    var unit = ""
    var precision = ParameterPrecision.standard
    let identifier: String
    var onEditingChanged: (Bool) -> Void = { _ in }
    var onOptionDraggingChanged: ((Bool) -> Void)? = nil
    var invalidInputPolicy: ParameterInvalidInputPolicy = .restore
    var onValidityChange: (Bool) -> Void = { _ in }
    var externalResetRevision = 0
    var sliderMapping = ParameterSliderMapping.linear
    @State private var resetRevision = 0

    private func controlIdentifier(_ control: String) -> String {
        if identifier.hasPrefix("value.") { return control + identifier.dropFirst(5) }
        if identifier.contains(".value.") { return identifier.replacingOccurrences(of: ".value.", with: ".\(control).") }
        return identifier + "." + control
    }

    // ScaledMetric does not scale AppKit controls on macOS. Keep the native
    // preferred font and explicitly apply the SwiftUI accessibility size.
    static func textSize(for size: DynamicTypeSize, base: CGFloat = 13) -> CGFloat {
        let factor: CGFloat
        switch size {
        case .xSmall: factor = 0.9
        case .small: factor = 0.95
        case .medium, .large: factor = 1
        case .xLarge: factor = 1.1
        case .xxLarge: factor = 1.2
        case .xxxLarge: factor = 1.35
        case .accessibility1: factor = 1.5
        case .accessibility2: factor = 1.7
        case .accessibility3: factor = 1.9
        case .accessibility4: factor = 2.1
        case .accessibility5: factor = 2.3
        @unknown default: factor = 1
        }
        return max(base, NSFont.preferredFont(forTextStyle: .body).pointSize * base / 13) * factor
    }
    private var textSize: CGFloat { Self.textSize(for: dynamicTypeSize) }
    @State private var validationMessage: String?
    var trackColors: [Color] = []
    var directionHelp = ""
    var disabledHelp: String? = nil
    var accessibilityTitle: String? = nil
    var inputScope = ""
    var compact = false
    var showsTicks = false
    @Environment(\.dynamicTypeSize) private var dynamicTypeSize
    @Environment(\.isEnabled) private var isEnabled

    private func resolveHelp(_ normal: String) -> String {
        if !isEnabled, let disabledHelp { return disabledHelp }
        return normal
    }

    private var valueWidth: CGFloat {
        let font = NSFont.monospacedDigitSystemFont(ofSize: textSize, weight: .regular)
        let widths = [range.lowerBound, range.upperBound].map { bound in
            let sign = range.lowerBound < 0 && bound > 0 ? "+" : ""
            let text = sign + String(format: "%.2f", locale: Locale(identifier: "en_US_POSIX"), bound)
            return (text as NSString).size(withAttributes: [.font: font]).width
        }
        return max(72, ceil(widths.max() ?? 0) + 24)
    }
    private var pointerHelp: String { NSWorkspace.shared.isVoiceOverEnabled ? "" : L10n.text("双击名称或轨道恢复默认值。") }
    private var metadata: String {
        L10n.format("默认值：%@；范围：%@ 至 %@；步进：%@。",
                    precision.text(defaultValue) + unit, precision.text(range.lowerBound) + unit,
                    precision.text(range.upperBound) + unit, precision.fineStepText + unit)
    }
    private func reset() {
        ParameterValueField.cancelPendingInputs()
        if value != defaultValue { value = defaultValue }
        resetRevision += 1
    }
    private var name: some View {
        Text(title).font(.system(size: textSize)).fixedSize(horizontal: false, vertical: true)
            .modifier(ParameterResetGesture(action: reset, guardsDisabled: disabledHelp != nil))
            .help(resolveHelp(metadata + " " + pointerHelp))
    }
    private var number: some View {
        HStack(spacing: 6) {
            ParameterValueField(value: $value, range: range, precision: precision, title: accessibilityTitle ?? title,
                                unit: unit, identifier: identifier, defaultValue: defaultValue, fontSize: textSize, inputScope: identifier + inputScope,
                                onValidationMessage: { validationMessage = $0 },
                                resetRevision: resetRevision &+ externalResetRevision,
                                onEditingChanged: onEditingChanged, invalidInputPolicy: invalidInputPolicy,
                                onValidityChange: onValidityChange)
                .frame(width: valueWidth, height: max(26, textSize + 13))
                .help(resolveHelp(metadata))
            Text(unit).font(.system(size: textSize)).foregroundStyle(.secondary)
                .frame(width: max(22, textSize * 1.7), alignment: .leading).accessibilityHidden(true)
        }.fixedSize()
    }
    private var track: some View {
        RoundParameterSlider(value: $value, range: range, defaultValue: defaultValue,
                             precision: precision, mapping: sliderMapping, colors: trackColors,
                             onEditingChanged: onEditingChanged, onOptionDraggingChanged: onOptionDraggingChanged,
                             disabledToolTip: !isEnabled ? disabledHelp : nil)
            .frame(maxWidth: .infinity, minHeight: 22)
            .modifier(ParameterResetGesture(action: reset, guardsDisabled: disabledHelp != nil))
            .accessibilityLabel(accessibilityTitle ?? title)
            .accessibilityIdentifier(controlIdentifier("slider"))
            .accessibilityValue((precision.text(value, signed: range.lowerBound < 0) + (unit.isEmpty ? "" : " " + unit)) + " · " + L10n.text(value == defaultValue ? "未调整" : "已调整"))
            .accessibilityAction(named: L10n.format("重置%@", title), reset)
            .help(resolveHelp(metadata + " " + directionHelp + " " + pointerHelp))
    }
    private var labeledTrack: some View {
        VStack(spacing: 0) {
            if showsTicks {
                Text("0").foregroundStyle(.primary).frame(maxWidth: .infinity)
                    .overlay(alignment: .leading) { Text("−100") }
                    .overlay(alignment: .trailing) { Text("+100") }
                    .font(.caption2.monospacedDigit()).foregroundStyle(.secondary)
                    .padding(.horizontal, 3).accessibilityHidden(true)
            }
            track
        }
        .alignmentGuide(VerticalAlignment.center) { showsTicks ? $0[VerticalAlignment.bottom] - 11 : $0[VerticalAlignment.center] }
    }

    @ViewBuilder var body: some View {
        let rowContent = VStack(alignment: .leading, spacing: 3) {
            ViewThatFits(in: .horizontal) {
                if !compact && !dynamicTypeSize.isAccessibilitySize {
                    HStack(spacing: 10) {
                        name.frame(width: 120, alignment: .leading)
                        labeledTrack.frame(minWidth: 160)
                        number
                    }
                }
                VStack(spacing: 0) {
                    HStack(spacing: 8) { name; Spacer(minLength: 0); number }
                    labeledTrack
                }
            }
            if let validationMessage {
                Text(validationMessage).font(.system(size: textSize)).foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier(identifier + ".error")
            }
        }
        .frame(minHeight: max(32, textSize + 16)).frame(maxWidth: 720)

        if let disabledHelp {
            rowContent
                .opacity(isEnabled ? 1 : 0.45)
                .help(!isEnabled ? disabledHelp : "")
                .contextMenu { Button(L10n.format("重置%@", title), action: reset).disabled(!isEnabled) }
        } else {
            rowContent
                .contextMenu { Button(L10n.format("重置%@", title), action: reset) }
        }
    }
}

struct ParameterResetGesture: ViewModifier {
    @Environment(\.isEnabled) private var isEnabled
    let action: () -> Void
    var guardsDisabled = false
    @ViewBuilder func body(content: Content) -> some View {
        if NSWorkspace.shared.isVoiceOverEnabled || (guardsDisabled && !isEnabled) { content }
        else { content.simultaneousGesture(TapGesture(count: 2).onEnded(action)) }
    }

}

struct AdjustmentRow: View {
    @Environment(\.locale) private var localizationLocale
    let parameter: AdjustmentParameter
    @Binding var value: Double
    var showsTicks = false
    var specOverride: AdjustmentSpec?
    var whiteBalanceMode: Binding<WhiteBalanceMode>?
    var onEditingChanged: (Bool) -> Void = { _ in }
    var compact = false
    var titleOverride: String?
    private var spec: AdjustmentSpec { specOverride ?? parameter.spec }
    private var precision: ParameterPrecision {
        switch parameter {
        case .exposure: return .exposure
        case .temperature: return spec.reciprocalScale ? .temperature : .relativeTemperature
        default: return .standard
        }
    }

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 2) {
            if let whiteBalanceMode {
                Picker(L10n.text("白平衡"), selection: whiteBalanceMode) {
                    ForEach(WhiteBalanceMode.allCases) { Text($0.title).tag($0) }
                }.labelsHidden().frame(width: 160).id(localizationLocale.identifier)
                    .accessibilityLabel(L10n.text("白平衡"))
            }
            ParameterRow(title: titleOverride ?? spec.title,
                         value: Binding(get: { spec.displayValue(value) }, set: { value = spec.modelValue($0) }),
                         range: spec.displayRange,
                         defaultValue: spec.displayDefault, unit: spec.unit,
                         precision: precision, identifier: "value.\(parameter.rawValue)",
                         onEditingChanged: onEditingChanged,
                         sliderMapping: spec.reciprocalScale ? .reciprocalKelvin : .linear, compact: compact, showsTicks: showsTicks)
        }
        .frame(maxWidth: 720)
    }
}
