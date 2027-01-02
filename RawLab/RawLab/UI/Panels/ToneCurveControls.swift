import RawLabKit
import RawLabNative
import SwiftUI

private struct EditorPanelAvailableWidthKey: EnvironmentKey {
    static let defaultValue: CGFloat = 0
}

private struct EditorPanelMaxHeightKey: EnvironmentKey {
    static let defaultValue: CGFloat = 0
}

extension EnvironmentValues {
    var editorPanelAvailableWidth: CGFloat {
        get { self[EditorPanelAvailableWidthKey.self] }
        set { self[EditorPanelAvailableWidthKey.self] = newValue }
    }
    var editorPanelMaxHeight: CGFloat {
        get { self[EditorPanelMaxHeightKey.self] }
        set { self[EditorPanelMaxHeightKey.self] = newValue }
    }
}

enum IOSToneCurveTab: String, CaseIterable, Identifiable {
    case parametric
    case rgb
    case red
    case green
    case blue

    var id: String { rawValue }

    var channel: ToneCurveChannel {
        switch self {
        case .parametric, .rgb: return .rgb
        case .red: return .red
        case .green: return .green
        case .blue: return .blue
        }
    }

    var isParametric: Bool { self == .parametric }

    var iconKind: ToneCurveHeaderIconKind {
        switch self {
        case .parametric: return .parametric
        case .rgb: return .pointRGB
        case .red: return .channelRed
        case .green: return .channelGreen
        case .blue: return .channelBlue
        }
    }

    var title: String {
        switch self {
        case .parametric: return L10n.text("参数曲线")
        case .rgb: return L10n.text("点曲线")
        case .red: return L10n.text("红")
        case .green: return L10n.text("绿")
        case .blue: return L10n.text("蓝")
        }
    }

    var accessibilityIdentifier: String {
        switch self {
        case .parametric: return "curve.tab.parametric"
        case .rgb: return "curve.channel.rgb"
        case .red: return "curve.channel.red"
        case .green: return "curve.channel.green"
        case .blue: return "curve.channel.blue"
        }
    }
}

private struct ToneCurveButtonFramePreferenceKey: PreferenceKey {
    static var defaultValue: [String: CGRect] = [:]
    static func reduce(value: inout [String: CGRect], nextValue: () -> [String: CGRect]) {
        value.merge(nextValue(), uniquingKeysWith: { _, latest in latest })
    }
}

struct IOSToneCurveControls: View {
    @Binding var settings: ToneCurveSettings
    @Binding var legacy: Double
    var usesExposureStops = false
    var sourceIdentity: AnyHashable = 0
    var histogramCurves: HistogramCurves = .empty
    let onEditingChanged: (Bool) -> Void
    let onCancelled: () -> Void
    var activeChannel: Binding<ToneCurveChannel>? = nil
    var activeParametric: Binding<Bool>? = nil
    var targetEnabled: Binding<Bool>? = nil
    var targetSelectedPoint: Int? = nil
    var targetActiveBand: ToneCurveParametricBand? = nil
    var targetWaiting = false
    var targetNotice: HSLTargetAvailability? = nil
    var onCancelTarget: () -> Void = {}
    var initialTabOverride: IOSToneCurveTab? = nil
    var initialSelectedPointOverride: Int? = nil
    var initialActiveBandOverride: ToneCurveParametricBand? = nil
    var onHeaderFrames: (([String: CGRect]) -> Void)? = nil

    @Environment(\.adjustmentInputContext) private var inputContext
    @Environment(\.adjustmentFine) private var fine
    @Environment(\.isEnabled) private var isEnabled
    @Environment(\.dynamicTypeSize) private var dynamicTypeSize
    @Environment(\.editorPanelAvailableWidth) private var envPanelWidth
    @Environment(\.editorPanelMaxHeight) private var envPanelMaxHeight

    @State private var activeTab: IOSToneCurveTab = .rgb
    @State private var selectedPoint: Int? = nil
    @State private var selectedSplit: ToneCurveParametricSplit? = nil
    @State private var hoverX: Double? = nil
    @State private var activeBand: ToneCurveParametricBand? = nil
    @State private var measuredWidth: CGFloat = 0

    private var pointCurveIsModified: Bool {
        !settings.shape(.rgb).isIdentity || (settings.mode == .legacy && abs(legacy) > 1e-6)
    }

    private var parametricIsModified: Bool {
        !settings.parametric.isDefault
    }

    private var anyCurveModified: Bool {
        pointCurveIsModified || parametricIsModified || !settings.channels.isDefault || settings.applyToLuminosity
    }

    private var preferredInitialTab: IOSToneCurveTab {
        parametricIsModified && !pointCurveIsModified && settings.channels.isDefault ? .parametric : .rgb
    }

    private func isTabModified(_ tab: IOSToneCurveTab) -> Bool {
        switch tab {
        case .parametric: return parametricIsModified
        case .rgb: return pointCurveIsModified
        case .red: return !settings.shape(.red).isIdentity
        case .green: return !settings.shape(.green).isIdentity
        case .blue: return !settings.shape(.blue).isIdentity
        }
    }

    private var effectivePanelWidth: CGFloat {
        if measuredWidth > 0 { return measuredWidth }
        if envPanelWidth > 0 { return envPanelWidth }
        return 375
    }

    private var contentColumnWidth: CGFloat {
        min(340, max(180, floor(effectivePanelWidth - 28)))
    }

    /// 正方形曲线图尺寸：在面板高度预算内尽量放大，同时保证 iPhone SE 等矮屏无需滚动即可看全整张图。
    var resolvedGraphSide: CGFloat {
        let maxByWidth = contentColumnWidth
        guard envPanelMaxHeight > 0 else { return maxByWidth }
        let nonGraphChrome: CGFloat = usesExposureStops ? 86 : 62
        let hardMax = max(176, floor(envPanelMaxHeight - nonGraphChrome))
        if hardMax - 48 >= 272 {
            return min(maxByWidth, max(272, hardMax - 48))
        }
        return min(maxByWidth, hardMax)
    }

    private var scopeKey: String {
        "\(sourceIdentity).\(inputContext.id).\(activeTab.rawValue)"
    }

    private var displayedSelectedPoint: Int? {
        selectedPoint ?? targetSelectedPoint
    }

    private var displayedActiveBand: ToneCurveParametricBand? {
        activeBand ?? targetActiveBand
    }

    private func selectTab(_ next: IOSToneCurveTab) {
        onCancelled()
        onCancelTarget()
        activeTab = next
        selectedPoint = nil
        selectedSplit = nil
        hoverX = nil
        activeBand = nil
        activeChannel?.wrappedValue = next.channel
        activeParametric?.wrappedValue = next.isParametric
    }

    private var activeChannelBinding: Binding<ToneCurveSettings> {
        let owner = activeTab.channel
        let context = inputContext
        return Binding(
            get: {
                let s = settings.shape(owner)
                return ToneCurveSettings(
                    mode: s.mode,
                    points: s.points,
                    channels: settings.channels,
                    applyToLuminosity: settings.applyToLuminosity,
                    parametric: settings.parametric
                )
            },
            set: { next in
                guard owner == activeTab.channel, context.isCurrent(), context.canChange(), next.isValid else { return }
                var nextSettings = settings
                nextSettings.parametric = next.parametric
                let incoming = next.master
                if incoming.mode == .custom && incoming.points.count == 2 && incoming.isIdentity &&
                    (owner != .rgb || abs(legacy) <= 1e-6) {
                    nextSettings = nextSettings.replacing(owner, with: ToneCurveShape())
                } else {
                    nextSettings = nextSettings.replacing(owner, with: incoming)
                }
                settings = nextSettings
            }
        )
    }

    var body: some View {
        VStack(spacing: 6) {
            topIconToolbar
            if let status = targetNoticeStatusText {
                Text(status)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                    .frame(width: contentColumnWidth, alignment: .leading)
                    .accessibilityIdentifier("curve.target.status")
            }
            curvePlotSection
            if activeTab.isParametric {
                parametricReadoutRow
                    .frame(width: contentColumnWidth)
                parametricSliders
                    .frame(width: contentColumnWidth)
            } else {
                IOSToneCurveCoordinateBar(
                    shape: settings.shape(activeTab.channel),
                    selectedPoint: Binding(
                        get: { displayedSelectedPoint },
                        set: { selectedPoint = $0 }
                    ),
                    hoverX: hoverX,
                    sampledCurve: activeChannelBinding.wrappedValue.sampledDisplayPoints(
                        channel: .rgb,
                        includeParametric: false,
                        legacyPercent: activeTab == .rgb ? legacy : 0,
                        isHDR: usesExposureStops
                    ),
                    usesExposureStops: usesExposureStops,
                    hasActiveLegacySCurve: activeTab == .rgb && settings.mode == .legacy && abs(legacy) > 1e-6,
                    scope: scopeKey,
                    onEditingChanged: { editing in
                        if editing { onCancelTarget() }
                        onEditingChanged(editing)
                    },
                    onUpdateShape: { updated in
                        guard inputContext.isCurrent(), inputContext.canChange() else { return }
                        if updated.mode == .custom && updated.points.count == 2 && updated.isIdentity &&
                            (activeTab != .rgb || abs(legacy) <= 1e-6) {
                            settings = settings.replacing(activeTab.channel, with: ToneCurveShape())
                        } else if updated.isValid {
                            settings = settings.replacing(activeTab.channel, with: updated)
                        }
                    }
                )
                .frame(width: contentColumnWidth)

                if activeTab == .rgb {
                    rgbPointExtraControls
                        .frame(width: contentColumnWidth)
                }
            }
        }
        .frame(maxWidth: .infinity)
        .coordinateSpace(name: "ios.tonecurve.panel")
        .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { width in
            if width > 0 { measuredWidth = width }
        }
        .onPreferenceChange(ToneCurveButtonFramePreferenceKey.self) { frames in
            onHeaderFrames?(frames)
        }
        .onAppear {
            let initial = initialTabOverride ?? preferredInitialTab
            activeTab = initial
            if let pt = initialSelectedPointOverride { selectedPoint = pt }
            if let band = initialActiveBandOverride { activeBand = band }
            activeChannel?.wrappedValue = initial.channel
            activeParametric?.wrappedValue = initial.isParametric
        }
        .onChange(of: sourceIdentity) { _, _ in
            let initial = preferredInitialTab
            activeTab = initial
            selectedPoint = nil
            selectedSplit = nil
            hoverX = nil
            activeBand = nil
            activeChannel?.wrappedValue = initial.channel
            activeParametric?.wrappedValue = initial.isParametric
        }
        .onChange(of: settings.shape(activeTab.channel)) { oldShape, shape in
            if (shape.mode == .legacy || (shape.points.count <= 2 && shape.isIdentity)) && oldShape != shape {
                if shape.isIdentity { selectedPoint = nil }
            } else if let sel = selectedPoint, !(shape.mode == .custom ? shape : .identity).points.indices.contains(sel) {
                selectedPoint = nil
            }
        }
    }

    private var topIconToolbar: some View {
        let iconCount: CGFloat = targetEnabled != nil ? 7 : 6
        let availableForIcons = max(iconCount * 44, effectivePanelWidth - 12)
        let spare = max(0, availableForIcons - iconCount * 44)
        let tabSpacing = min(6, floor(spare / 8))

        return HStack(spacing: 0) {
            if let targetEnabled {
                let on = targetEnabled.wrappedValue
                Button {
                    onCancelled()
                    onCancelTarget()
                    targetEnabled.wrappedValue.toggle()
                } label: {
                    Image(systemName: "scope")
                        .font(.system(size: 15, weight: on ? .semibold : .regular))
                        .foregroundStyle(on ? Color.yellow : Color.primary)
                        .frame(width: 30, height: 30)
                        .background {
                            Circle().fill(on ? Color.yellow.opacity(0.16) : Color.white.opacity(0.04))
                        }
                        .overlay {
                            Circle()
                                .inset(by: 0.75)
                                .stroke(on ? Color.yellow : Color.white.opacity(0.10), lineWidth: on ? 1.6 : 1.0)
                        }
                        .frame(width: 44, height: 44)
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .background(buttonFrameRecorder("target"))
                .accessibilityLabel(L10n.text("目标调整"))
                .accessibilityValue(L10n.text(on ? "开启" : "关闭"))
                .accessibilityAddTraits(on ? .isSelected : [])
                .accessibilityIdentifier("curve.target")
            }

            Spacer(minLength: 0)

            HStack(spacing: tabSpacing) {
                ForEach(IOSToneCurveTab.allCases) { tab in
                    let selected = activeTab == tab
                    let modified = isTabModified(tab)
                    Button {
                        selectTab(tab)
                    } label: {
                        ToneCurveHeaderIconGlyph(kind: tab.iconKind, isSelected: selected)
                            .frame(width: 30, height: 30)
                            .background {
                                Circle().fill(selected ? Color.yellow.opacity(0.16) : Color.white.opacity(0.04))
                            }
                            .overlay {
                                Circle()
                                    .inset(by: 0.75)
                                    .stroke(
                                        selected ? Color.yellow : Color.white.opacity(0.10),
                                        lineWidth: selected ? 1.6 : 1.0
                                    )
                            }
                            .overlay(alignment: .topTrailing) {
                                if modified {
                                    Circle()
                                        .fill(Color.yellow)
                                        .frame(width: 5.5, height: 5.5)
                                        .overlay(Circle().stroke(Color.black.opacity(0.85), lineWidth: 0.8))
                                        .offset(x: 0.5, y: 0.5)
                                        .accessibilityHidden(true)
                                }
                            }
                            .frame(width: 44, height: 44)
                            .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                    .background(buttonFrameRecorder(tab.rawValue))
                    .accessibilityLabel(tab.title)
                    .accessibilityValue(L10n.text(modified ? "已调整" : "未调整"))
                    .accessibilityIdentifier(tab.accessibilityIdentifier)
                    .accessibilityAddTraits(selected ? .isSelected : [])
                }
            }

            Spacer(minLength: 0)

            let currentModified = isTabModified(activeTab)
            Button {
                if currentModified { resetActiveTab() }
            } label: {
                Image(systemName: "arrow.counterclockwise")
                    .font(.system(size: 14, weight: .medium))
                    .foregroundStyle(currentModified && isEnabled ? Color.primary : Color.secondary.opacity(0.42))
                    .frame(width: 30, height: 30)
                    .background {
                        Circle().fill(Color.white.opacity(0.04))
                    }
                    .overlay {
                        Circle().inset(by: 0.75).stroke(Color.white.opacity(0.10), lineWidth: 1.0)
                    }
                    .frame(width: 44, height: 44)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .disabled(!isEnabled || (!currentModified && !anyCurveModified))
            .contextMenu {
                Button(L10n.text("重置这条曲线")) { resetActiveTab() }
                    .disabled(!currentModified || !isEnabled)
                Button(L10n.text("重置全部曲线")) { resetAllCurves() }
                    .disabled(!anyCurveModified || !isEnabled)
            }
            .background(buttonFrameRecorder("reset"))
            .accessibilityLabel(L10n.text("重置这条曲线"))
            .accessibilityIdentifier("curve.reset")
            .modifier(OptionalResetAllAXAction(
                enabled: anyCurveModified && isEnabled,
                action: resetAllCurves
            ))
        }
        .padding(.horizontal, 6)
    }

    private func buttonFrameRecorder(_ key: String) -> some View {
        GeometryReader { geo in
            Color.clear.preference(
                key: ToneCurveButtonFramePreferenceKey.self,
                value: [key: geo.frame(in: .named("ios.tonecurve.panel"))]
            )
        }
    }

    private var targetNoticeStatusText: String? {
        guard targetEnabled?.wrappedValue == true else { return nil }
        if targetWaiting { return L10n.text("正在取色…") }
        switch targetNotice {
        case .outside: return L10n.text("请在调整后的照片区域取色。")
        case .stale: return L10n.text("预览已变化，请重新取色。")
        case .nonfinite: return L10n.text("此像素不可取样。")
        case .failed: return L10n.text("取色失败，请重试。")
        default: return nil
        }
    }

    private var curvePlotSection: some View {
        let side = resolvedGraphSide
        return VStack(spacing: 2) {
            ToneCurveCanvas(
                value: activeChannelBinding,
                selectedPoint: Binding(
                    get: { displayedSelectedPoint },
                    set: { selectedPoint = $0 }
                ),
                scope: scopeKey,
                channel: activeTab.channel,
                showSplitMarkers: activeTab.isParametric,
                allowsPointEditing: !activeTab.isParametric,
                allowsParametricEditing: activeTab.isParametric,
                fine: fine,
                usesExposureStops: usesExposureStops,
                legacyPercent: activeTab == .rgb || activeTab.isParametric ? legacy : 0,
                clearLegacy: {
                    if inputContext.isCurrent(), inputContext.canChange() {
                        legacy = 0
                    }
                },
                histogramCurves: histogramCurves,
                selectedSplit: $selectedSplit,
                hoverNormalizedX: $hoverX,
                activeParametricBand: Binding(
                    get: { displayedActiveBand },
                    set: { activeBand = $0 }
                ),
                accessibilityStrings: .iosDefault,
                canResetChannel: { isTabModified(activeTab) },
                onResetChannel: { resetActiveTab() },
                canResetAll: { anyCurveModified },
                onResetAll: { resetAllCurves() },
                onResetParametricBands: { resetParametricBands() },
                onResetParametricSplits: { resetParametricSplits() },
                isCurrent: inputContext.isCurrent,
                canChange: inputContext.canChange,
                onEditingChanged: { editing in
                    if editing { onCancelTarget() }
                    onEditingChanged(editing)
                },
                onCancelled: onCancelled
            )
            .frame(width: side, height: side)

            if usesExposureStops {
                ToneCurveHDRExposureAxis()
                    .frame(width: side)
            }
        }
    }

    private var parametricReadoutRow: some View {
        HStack(spacing: 6) {
            if let band = displayedActiveBand {
                let val = settings.parametric.value(for: band)
                let rounded = val.rounded() == 0 ? 0 : val.rounded()
                let sign = rounded > 0 ? "+" : ""
                Text(bandTitle(band))
                    .font(.subheadline.weight(.medium))
                    .foregroundStyle(.primary)
                Spacer(minLength: 4)
                Text(sign + String(format: "%.0f", locale: Locale(identifier: "en_US_POSIX"), rounded))
                    .font(.subheadline.monospacedDigit().weight(.semibold))
                    .foregroundStyle(rounded == 0 ? Color.secondary : Color.yellow)
            } else if let split = selectedSplit {
                let pct = (settings.parametric.value(for: split) * 100.0).rounded()
                Text(splitTitle(split))
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
                Spacer(minLength: 4)
                Text(String(format: "%.0f%%", locale: Locale(identifier: "en_US_POSIX"), pct))
                    .font(.subheadline.monospacedDigit())
                    .foregroundStyle(.secondary)
            } else {
                Text(L10n.text("参数曲线"))
                    .font(.subheadline)
                    .foregroundStyle(.secondary.opacity(0.65))
                Spacer(minLength: 4)
                Text("—")
                    .font(.subheadline.monospacedDigit())
                    .foregroundStyle(.secondary.opacity(0.5))
            }
        }
        .frame(minHeight: 24)
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("curve.parametric.readout")
    }

    private var rgbPointExtraControls: some View {
        let detected = ToneCurvePointPreset.detect(shape: settings.shape(.rgb), legacyPercent: legacy)
        return Group {
            if usesExposureStops {
                luminosityToggle
                    .frame(minHeight: 44)
            } else {
                ViewThatFits(in: .horizontal) {
                    if !dynamicTypeSize.isAccessibilitySize {
                        HStack(spacing: 12) {
                            pointPresetMenu(detected: detected)
                                .fixedSize(horizontal: true, vertical: false)
                            Spacer(minLength: 6)
                            luminosityToggle
                                .fixedSize(horizontal: true, vertical: false)
                        }
                    }
                    VStack(alignment: .leading, spacing: 4) {
                        HStack(spacing: 8) {
                            Text(L10n.text("点曲线"))
                                .font(.subheadline)
                                .foregroundStyle(.secondary)
                            Spacer(minLength: 6)
                            pointPresetMenu(detected: detected)
                        }
                        luminosityToggle
                            .frame(minHeight: 44)
                    }
                }
            }
        }
    }

    private func pointPresetMenu(detected: ToneCurvePointPreset) -> some View {
        Menu {
            ForEach(ToneCurvePointPreset.selectableCases) { preset in
                Button {
                    applyPointPreset(preset)
                } label: {
                    if detected == preset {
                        Label(pointPresetTitle(preset), systemImage: "checkmark")
                    } else {
                        Text(pointPresetTitle(preset))
                    }
                }
            }
            if detected == .custom {
                Divider()
                Label(pointPresetTitle(.custom), systemImage: "checkmark")
                    .disabled(true)
            }
        } label: {
            HStack(spacing: 4) {
                Text(pointPresetTitle(detected))
                    .font(.subheadline.weight(.medium))
                    .lineLimit(1)
                Image(systemName: "chevron.up.chevron.down")
                    .font(.caption2.weight(.semibold))
                    .foregroundStyle(.secondary)
            }
            .foregroundStyle(.primary)
            .padding(.horizontal, 10)
            .frame(minWidth: 44, minHeight: 44)
            .background(Color(.tertiarySystemBackground), in: RoundedRectangle(cornerRadius: 8))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(L10n.text("点曲线"))
        .accessibilityValue(pointPresetTitle(detected))
        .accessibilityIdentifier("curve.preset")
    }

    private var luminosityToggle: some View {
        Toggle(L10n.text("仅作用于明度"), isOn: Binding(
            get: { settings.applyToLuminosity },
            set: { next in
                onCancelled()
                onCancelTarget()
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                onEditingChanged(true)
                settings.applyToLuminosity = next
                onEditingChanged(false)
            }
        ))
        .font(.subheadline)
        .frame(minHeight: 44)
        .accessibilityIdentifier("curve.luminosity")
    }

    private var parametricSliders: some View {
        let sub = AdjustmentFieldSpec.SubFields.LightCurveParametric.self
        let fmt: (Double) -> String = { String(format: "%.0f", locale: L10n.locale, $0) }
        return VStack(spacing: 6) {
            AdjustmentControl(title: L10n.text("高光"), value: parametricBinding(\.highlights, in: sub.bandRange),
                range: sub.bandRange, step: 1, defaultValue: sub.bandDefault, unit: "", formatter: fmt,
                identifier: "curve.parametric.highlights", onEditingChanged: onEditingChanged)
            AdjustmentControl(title: L10n.text("亮部"), value: parametricBinding(\.lights, in: sub.bandRange),
                range: sub.bandRange, step: 1, defaultValue: sub.bandDefault, unit: "", formatter: fmt,
                identifier: "curve.parametric.lights", onEditingChanged: onEditingChanged)
            AdjustmentControl(title: L10n.text("暗部"), value: parametricBinding(\.darks, in: sub.bandRange),
                range: sub.bandRange, step: 1, defaultValue: sub.bandDefault, unit: "", formatter: fmt,
                identifier: "curve.parametric.darks", onEditingChanged: onEditingChanged)
            AdjustmentControl(title: L10n.text("阴影"), value: parametricBinding(\.shadows, in: sub.bandRange),
                range: sub.bandRange, step: 1, defaultValue: sub.bandDefault, unit: "", formatter: fmt,
                identifier: "curve.parametric.shadows", onEditingChanged: onEditingChanged)
        }
    }

    private func parametricBinding(
        _ keyPath: WritableKeyPath<ToneCurveParametric, Double>,
        in range: ClosedRange<Double>
    ) -> Binding<Double> {
        Binding(
            get: { settings.parametric[keyPath: keyPath] },
            set: { next in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                var copy = settings.parametric
                copy[keyPath: keyPath] = min(range.upperBound, max(range.lowerBound, next))
                guard copy.isValid else { return }
                settings.parametric = copy
            }
        )
    }

    private func applyPointPreset(_ preset: ToneCurvePointPreset) {
        onCancelled()
        onCancelTarget()
        guard inputContext.isCurrent(), inputContext.canChange(),
              let targetShape = preset.shape else { return }
        let currentShape = settings.shape(.rgb)
        guard currentShape != targetShape || abs(legacy) > 1e-6 else { return }
        onEditingChanged(true)
        legacy = 0
        settings = settings.replacing(.rgb, with: targetShape)
        selectedPoint = nil
        onEditingChanged(false)
    }

    private func resetActiveTab() {
        onCancelled()
        onCancelTarget()
        guard inputContext.isCurrent(), inputContext.canChange(), isTabModified(activeTab) else { return }
        onEditingChanged(true)
        switch activeTab {
        case .parametric:
            settings.parametric = ToneCurveParametric()
            selectedSplit = nil
            activeBand = nil
        case .rgb:
            legacy = 0
            settings = settings.replacing(.rgb, with: ToneCurveShape())
            selectedPoint = nil
        case .red, .green, .blue:
            settings = settings.replacing(activeTab.channel, with: ToneCurveShape())
            selectedPoint = nil
        }
        onEditingChanged(false)
    }

    private func resetParametricBands() {
        onCancelled()
        onCancelTarget()
        guard inputContext.isCurrent(), inputContext.canChange(), !settings.parametric.isIdentity else { return }
        onEditingChanged(true)
        settings.parametric = settings.parametric.resettingBands()
        onEditingChanged(false)
    }

    private func resetParametricSplits() {
        onCancelled()
        onCancelTarget()
        guard inputContext.isCurrent(), inputContext.canChange(), !settings.parametric.areSplitsDefault else { return }
        onEditingChanged(true)
        settings.parametric = settings.parametric.resettingSplits()
        selectedSplit = nil
        onEditingChanged(false)
    }

    private func resetAllCurves() {
        onCancelled()
        onCancelTarget()
        guard inputContext.isCurrent(), inputContext.canChange(), anyCurveModified else { return }
        onEditingChanged(true)
        legacy = 0
        settings = ToneCurveSettings()
        selectedPoint = nil
        selectedSplit = nil
        activeBand = nil
        onEditingChanged(false)
    }

    private func pointPresetTitle(_ preset: ToneCurvePointPreset) -> String {
        switch preset {
        case .linear: return L10n.text("线性")
        case .mediumContrast: return L10n.text("中对比度")
        case .strongContrast: return L10n.text("强对比度")
        case .custom: return L10n.text("自定义")
        }
    }

    private func bandTitle(_ band: ToneCurveParametricBand) -> String {
        switch band {
        case .shadows: return L10n.text("阴影")
        case .darks: return L10n.text("暗部")
        case .lights: return L10n.text("亮部")
        case .highlights: return L10n.text("高光")
        }
    }

    private func splitTitle(_ split: ToneCurveParametricSplit) -> String {
        switch split {
        case .shadow: return L10n.text("阴影拆分")
        case .midtone: return L10n.text("中间调拆分")
        case .highlight: return L10n.text("高光拆分")
        }
    }
}

private struct OptionalResetAllAXAction: ViewModifier {
    let enabled: Bool
    let action: () -> Void

    @ViewBuilder
    func body(content: Content) -> some View {
        if enabled {
            content.accessibilityAction(named: L10n.text("重置全部曲线"), action)
        } else {
            content
        }
    }
}
