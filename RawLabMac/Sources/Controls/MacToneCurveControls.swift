import RawLabKit
import RawLabNative
import SwiftUI

enum MacToneCurveTab: String, CaseIterable, Identifiable {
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

struct MacToneCurveControls: View {
    @Binding var settings: ToneCurveSettings
    @Binding var legacy: Double
    var usesExposureStops = false
    let source: String
    var histogramCurves: HistogramCurves = .empty
    let isCurrent: () -> Bool
    let onEditingChanged: (Bool) -> Void
    let onCancelled: () -> Void
    var activeChannel: Binding<ToneCurveChannel>? = nil
    var activeParametric: Binding<Bool>? = nil
    var targetEnabled: Binding<Bool>? = nil
    var targetSample: HSLTargetSample? = nil
    var targetWaiting = false
    var targetNotice: HSLTargetAvailability? = nil
    var scopeLoci: [ToneCurveScopeLocus] = []
    var onCancelTarget: () -> Void = {}

    @State private var activeTab: MacToneCurveTab = .rgb
    @State private var selectedPoint: Int? = nil
    @State private var selectedSplit: ToneCurveParametricSplit? = nil
    @State private var hoverX: Double? = nil
    @State private var activeBand: ToneCurveParametricBand? = nil
    @State private var sliderInteractionAlgorithm: ToneCurveAlgorithm? = nil
    @Environment(\.isEnabled) private var isEnabled

    /// 是否在白色点曲线页展示“优化饱和度”滑杆（替代“仅作用于明度”勾选框）。
    static func showsRefineSaturation(
        settings: ToneCurveSettings,
        legacyPercent: Double,
        isHDR: Bool,
        isLocalMask: Bool = false
    ) -> Bool {
        guard !isHDR && !isLocalMask else { return false }
        let legacySCurve = legacyPercent / 100.0
        if settings.isBlockDefault(legacySCurve: legacySCurve) {
            return ToneCurveSettings.defaultNewCurveAlgorithm() == .huePreserving
        }
        return settings.algorithm == .huePreserving
    }

    /// “优化饱和度”滑杆在白色点曲线为直线（未改点曲线且无旧 S 曲线）时置灰禁用。
    static func isRefineSaturationEnabled(
        settings: ToneCurveSettings,
        legacyPercent: Double
    ) -> Bool {
        !settings.shape(.rgb).isIdentity || (settings.mode == .legacy && abs(legacyPercent) > 1e-6)
    }

    /// 总开关开启时，已有旧算法曲线的照片在“仅作用于明度”勾选框上给出重置提示；开关为 0 或 HDR/蒙版不显示。
    static func legacyLuminosityTooltip(
        settings: ToneCurveSettings,
        legacyPercent: Double,
        isHDR: Bool,
        isLocalMask: Bool = false
    ) -> String? {
        guard !isHDR && !isLocalMask else { return nil }
        let legacySCurve = legacyPercent / 100.0
        guard !settings.isBlockDefault(legacySCurve: legacySCurve),
              settings.algorithm == .perChannel,
              ToneCurveSettings.defaultNewCurveAlgorithm() == .huePreserving else {
            return nil
        }
        return L10n.text("这张照片的曲线用的是旧版算法。想用新版效果，请先重置全部曲线再调。")
    }

    private var pointCurveIsModified: Bool {
        Self.isRefineSaturationEnabled(settings: settings, legacyPercent: legacy)
    }

    private var refineSaturationIsModified: Bool {
        settings.algorithm == .huePreserving &&
            abs(settings.refineSaturation - ToneCurveSettings.defaultRefineSaturation) > 1e-6
    }

    private var parametricIsModified: Bool {
        !settings.parametric.isDefault
    }

    private var anyCurveModified: Bool {
        pointCurveIsModified || refineSaturationIsModified || parametricIsModified ||
            !settings.channels.isDefault || settings.applyToLuminosity
    }

    private var preferredInitialTab: MacToneCurveTab {
        parametricIsModified && !pointCurveIsModified && !refineSaturationIsModified && settings.channels.isDefault
            ? .parametric : .rgb
    }

    private func isTabModified(_ tab: MacToneCurveTab) -> Bool {
        switch tab {
        case .parametric: return parametricIsModified
        case .rgb: return pointCurveIsModified || refineSaturationIsModified
        case .red: return !settings.shape(.red).isIdentity
        case .green: return !settings.shape(.green).isIdentity
        case .blue: return !settings.shape(.blue).isIdentity
        }
    }

    private func selectTab(_ next: MacToneCurveTab, cancelTarget: Bool = true) {
        onCancelled()
        if cancelTarget { onCancelTarget() }
        guard ParameterValueField.commitPendingInputs() else { return }
        activeTab = next
        selectedPoint = nil
        selectedSplit = nil
        hoverX = nil
        activeBand = nil
        activeChannel?.wrappedValue = next.channel
        activeParametric?.wrappedValue = next.isParametric
    }

    private func resolveCurrentInteractionAlgorithm() -> ToneCurveAlgorithm {
        ToneCurveSettings.resolveAlgorithmForInteraction(
            before: settings,
            legacySCurve: legacy / 100.0,
            isHDR: usesExposureStops
        )
    }

    private var activeChannelBinding: Binding<ToneCurveSettings> {
        let owner = activeTab.channel
        return Binding(
            get: {
                let s = settings.shape(owner)
                return ToneCurveSettings(
                    mode: s.mode,
                    points: s.points,
                    channels: settings.channels,
                    applyToLuminosity: settings.applyToLuminosity,
                    parametric: settings.parametric,
                    algorithm: settings.algorithm,
                    refineSaturation: settings.refineSaturation
                )
            },
            set: { next in
                var nextSettings = settings
                nextSettings.algorithm = next.algorithm
                nextSettings.refineSaturation = next.refineSaturation
                nextSettings.parametric = next.parametric
                let incoming = next.master
                if incoming.mode == .custom && incoming.points.count == 2 && incoming.isIdentity &&
                    (owner != .rgb || abs(legacy) <= 1e-6) {
                    nextSettings = nextSettings.replacing(owner, with: ToneCurveShape())
                } else {
                    nextSettings = nextSettings.replacing(owner, with: incoming)
                }
                if nextSettings.algorithm == .huePreserving {
                    legacy = 0
                    nextSettings.applyToLuminosity = false
                }
                settings = nextSettings.normalized(legacySCurve: legacy / 100.0)
            }
        )
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            topIconToolbar
            if let status = targetNoticeStatusText {
                Text(status)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("curve.target.status")
            }
            curvePlotSection
            if activeTab.isParametric {
                parametricReadoutRow
                parametricSliders
            } else {
                MacToneCurveCoordinateBar(
                    shape: settings.shape(activeTab.channel),
                    selectedPoint: $selectedPoint,
                    hoverX: hoverX,
                    sampledCurve: activeChannelBinding.wrappedValue.sampledDisplayPoints(
                        channel: .rgb,
                        includeParametric: false,
                        legacyPercent: activeTab == .rgb ? legacy : 0,
                        isHDR: usesExposureStops
                    ),
                    usesExposureStops: usesExposureStops,
                    hasActiveLegacySCurve: activeTab == .rgb && settings.mode == .legacy && abs(legacy) > 1e-6,
                    resolveAlgorithm: resolveCurrentInteractionAlgorithm,
                    scope: "\(source).\(activeTab.rawValue)",
                    isCurrent: isCurrent,
                    onEditingChanged: { editing in
                        if editing { onCancelTarget() }
                        onEditingChanged(editing)
                    },
                    onUpdateShape: { updated in
                        applyCoordinateBarUpdate(updated, algorithm: resolveCurrentInteractionAlgorithm())
                    },
                    onUpdateShapeWithAlgorithm: { updated, algo in
                        applyCoordinateBarUpdate(updated, algorithm: algo)
                    }
                )
                if activeTab == .rgb {
                    rgbPointExtraControls
                }
            }
        }
        .onAppear {
            let initial = preferredInitialTab
            activeTab = initial
            activeChannel?.wrappedValue = initial.channel
            activeParametric?.wrappedValue = initial.isParametric
        }
        .onChange(of: source) { _, _ in
            let initial = preferredInitialTab
            activeTab = initial
            selectedPoint = nil
            selectedSplit = nil
            hoverX = nil
            activeBand = nil
            sliderInteractionAlgorithm = nil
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

    private func applyCoordinateBarUpdate(_ updated: ToneCurveShape, algorithm: ToneCurveAlgorithm) {
        let owner = activeTab.channel
        var next = settings
        next.algorithm = algorithm
        if updated.mode == .custom && updated.points.count == 2 && updated.isIdentity &&
            (owner != .rgb || abs(legacy) <= 1e-6) {
            next = next.replacing(owner, with: ToneCurveShape())
        } else {
            next = next.replacing(owner, with: updated)
        }
        if algorithm == .huePreserving {
            legacy = 0
            next.applyToLuminosity = false
        }
        settings = next.normalized(legacySCurve: legacy / 100.0)
    }

    private var topIconToolbar: some View {
        HStack(spacing: 4) {
            if let targetEnabled {
                let on = targetEnabled.wrappedValue
                Button {
                    onCancelled()
                    onCancelTarget()
                    guard ParameterValueField.commitPendingInputs() else { return }
                    targetEnabled.wrappedValue.toggle()
                } label: {
                    Image(systemName: "scope")
                        .font(.system(size: 13, weight: on ? .semibold : .regular))
                        .foregroundStyle(on ? Color.yellow : Color.primary)
                        .frame(width: 26, height: 26)
                        .background {
                            Circle()
                                .fill(on ? Color.yellow.opacity(0.15) : Color.clear)
                        }
                        .overlay {
                            if on {
                                Circle()
                                    .inset(by: 0.75)
                                    .stroke(Color.yellow, lineWidth: 1.5)
                            }
                        }
                        .contentShape(Circle())
                }
                .buttonStyle(.plain)
                .help(L10n.text("目标调整") + " — " + L10n.text("在照片上取色并上下拖动"))
                .accessibilityLabel(L10n.text("目标调整"))
                .accessibilityValue(L10n.text(on ? "开启" : "关闭"))
                .accessibilityIdentifier("curve.target")
            }

            Spacer(minLength: 4)

            HStack(spacing: 5) {
                ForEach(MacToneCurveTab.allCases) { tab in
                    let selected = activeTab == tab
                    let modified = isTabModified(tab)
                    Button {
                        selectTab(tab)
                    } label: {
                        ToneCurveHeaderIconGlyph(kind: tab.iconKind, isSelected: selected)
                            .frame(width: 26, height: 26)
                            .background {
                                Circle()
                                    .fill(selected ? Color.yellow.opacity(0.15) : Color.white.opacity(0.04))
                            }
                            .overlay {
                                Circle()
                                    .inset(by: 0.75)
                                    .stroke(
                                        selected ? Color.yellow : Color.white.opacity(0.10),
                                        lineWidth: selected ? 1.5 : 1.0
                                    )
                            }
                            .overlay(alignment: .topTrailing) {
                                if modified {
                                    Circle()
                                        .fill(Color.yellow)
                                        .frame(width: 5, height: 5)
                                        .overlay(Circle().stroke(Color.black.opacity(0.85), lineWidth: 0.8))
                                        .offset(x: 0.5, y: 0.5)
                                        .accessibilityHidden(true)
                                }
                            }
                            .contentShape(Circle())
                    }
                    .buttonStyle(.plain)
                    .help(tab.title)
                    .accessibilityLabel(tab.title)
                    .accessibilityValue(L10n.text(modified ? "已调整" : "未调整"))
                    .accessibilityIdentifier(tab.accessibilityIdentifier)
                    .accessibilityAddTraits(selected ? .isSelected : [])
                }
            }

            Spacer(minLength: 4)

            let currentModified = isTabModified(activeTab)
            ZStack {
                Button {
                    resetActiveTab()
                } label: {
                    Image(systemName: "arrow.counterclockwise")
                        .font(.system(size: 12, weight: .medium))
                        .foregroundStyle(currentModified && isEnabled ? Color.primary : Color.secondary.opacity(0.45))
                        .frame(width: 28, height: 26)
                        .contentShape(Capsule())
                }
                .buttonStyle(.plain)
                .disabled(!currentModified)
                .help(L10n.text("重置这条曲线"))
                .accessibilityLabel(L10n.text("重置这条曲线"))
                .accessibilityIdentifier("curve.reset")
            }
            .contextMenu {
                Button(L10n.text("重置这条曲线")) { resetActiveTab() }
                    .disabled(!currentModified || !isEnabled)
                Button(L10n.text("重置全部曲线")) { resetAllCurves() }
                    .disabled(!anyCurveModified || !isEnabled)
            }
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
        let helpText = activeTab.isParametric
            ? L10n.text("在画布内上下拖动调节对应明暗段；拖动底边三角调节分割位置，双击三角复位。")
            : L10n.text("点击曲线添加或拖动控制点；按住 Option 慢速微调；双击、拖出画布或按 Delete 删除控制点。")
        return VStack(spacing: 2) {
            ToneCurveCanvas(
                value: activeChannelBinding,
                selectedPoint: $selectedPoint,
                scope: "\(source).\(activeTab.rawValue)",
                channel: activeTab.channel,
                showSplitMarkers: activeTab.isParametric,
                allowsPointEditing: !activeTab.isParametric,
                allowsParametricEditing: activeTab.isParametric,
                usesExposureStops: usesExposureStops,
                legacyPercent: activeTab == .rgb || activeTab.isParametric ? legacy : 0,
                blockLegacyPercent: legacy,
                readBlockSettings: { settings },
                clearLegacy: { legacy = 0 },
                histogramCurves: histogramCurves,
                scopeLoci: scopeLoci,
                selectedSplit: $selectedSplit,
                hoverNormalizedX: $hoverX,
                activeParametricBand: $activeBand,
                canResetChannel: { isTabModified(activeTab) },
                onResetChannel: { resetActiveTab() },
                canResetAll: { anyCurveModified },
                onResetAll: { resetAllCurves() },
                onResetParametricBands: { resetParametricBands() },
                onResetParametricSplits: { resetParametricSplits() },
                isCurrent: isCurrent,
                prepareEditing: ParameterValueField.commitPendingInputs,
                onEditingChanged: { editing in
                    if editing { onCancelTarget() }
                    onEditingChanged(editing)
                },
                onCancelled: onCancelled
            )
            .aspectRatio(1, contentMode: .fit)
            .frame(maxWidth: 340)
            .fixedSize(horizontal: false, vertical: true)
            .help(helpText)

            if usesExposureStops {
                ToneCurveHDRExposureAxis()
                    .frame(maxWidth: 340)
            }
        }
    }

    private var parametricReadoutRow: some View {
        HStack(spacing: 6) {
            if let band = activeBand {
                let val = settings.parametric.value(for: band)
                let rounded = val.rounded() == 0 ? 0 : val.rounded()
                let sign = rounded > 0 ? "+" : ""
                Text(bandTitle(band))
                    .font(.system(size: 12, weight: .medium))
                    .foregroundStyle(.primary)
                Spacer(minLength: 4)
                Text(sign + String(format: "%.0f", locale: Locale(identifier: "en_US_POSIX"), rounded))
                    .font(.system(size: 12, design: .monospaced))
                    .monospacedDigit()
                    .foregroundStyle(rounded == 0 ? Color.secondary : Color.yellow)
            } else if let split = selectedSplit {
                let pct = (settings.parametric.value(for: split) * 100.0).rounded()
                Text(splitTitle(split))
                    .font(.system(size: 12))
                    .foregroundStyle(.secondary)
                Spacer(minLength: 4)
                Text(String(format: "%.0f%%", locale: Locale(identifier: "en_US_POSIX"), pct))
                    .font(.system(size: 12, design: .monospaced))
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
            } else {
                Text(L10n.text("参数曲线"))
                    .font(.system(size: 12))
                    .foregroundStyle(.secondary.opacity(0.6))
                Spacer(minLength: 4)
                Text("—")
                    .font(.system(size: 12, design: .monospaced))
                    .monospacedDigit()
                    .foregroundStyle(.secondary.opacity(0.5))
            }
        }
        .frame(maxWidth: 340, minHeight: 24)
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("curve.parametric.readout")
    }

    private var refineSaturationBinding: Binding<Double> {
        Binding(
            get: { settings.refineSaturation.rounded() },
            set: { next in
                guard isCurrent() else { return }
                let clamped = min(
                    ToneCurveSettings.refineSaturationRange.upperBound,
                    max(ToneCurveSettings.refineSaturationRange.lowerBound, next.rounded())
                )
                var copy = settings
                copy.algorithm = .huePreserving
                copy.applyToLuminosity = false
                copy.refineSaturation = clamped == 0 ? 0 : clamped
                settings = copy.normalized(legacySCurve: legacy / 100.0)
            }
        )
    }

    @ViewBuilder
    private var rgbPointExtraControls: some View {
        let detected = ToneCurvePointPreset.detect(shape: settings.shape(.rgb), legacyPercent: legacy)
        VStack(alignment: .leading, spacing: 6) {
            if !usesExposureStops {
                HStack(spacing: 8) {
                    Text(L10n.text("点曲线"))
                        .font(.system(size: 12))
                        .lineLimit(1)
                    Spacer(minLength: 4)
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
                        Text(pointPresetTitle(detected))
                            .font(.system(size: 12))
                            .lineLimit(1)
                    }
                    .menuStyle(.borderedButton)
                    .controlSize(.small)
                    .fixedSize()
                    .accessibilityLabel(L10n.text("点曲线"))
                    .accessibilityValue(pointPresetTitle(detected))
                    .accessibilityIdentifier("curve.preset")
                }
            }

            if Self.showsRefineSaturation(settings: settings, legacyPercent: legacy, isHDR: usesExposureStops) {
                let refineEnabled = Self.isRefineSaturationEnabled(settings: settings, legacyPercent: legacy)
                ParameterRow(
                    title: L10n.text("优化饱和度"),
                    value: refineSaturationBinding,
                    range: ToneCurveSettings.refineSaturationRange,
                    defaultValue: ToneCurveSettings.defaultRefineSaturation,
                    precision: .relativeTemperature,
                    identifier: "value.curve.refineSaturation",
                    onEditingChanged: { editing in
                        if editing { onCancelTarget() }
                        onEditingChanged(editing)
                    },
                    disabledHelp: L10n.text("先调整点曲线"),
                    compact: true
                )
                .disabled(!refineEnabled)
            } else {
                let luminosityToggle = Toggle(L10n.text("仅作用于明度"), isOn: Binding(
                    get: { settings.applyToLuminosity },
                    set: { next in
                        onCancelled()
                        onCancelTarget()
                        guard isCurrent(), ParameterValueField.commitPendingInputs() else { return }
                        onEditingChanged(true)
                        var copy = settings
                        copy.algorithm = resolveCurrentInteractionAlgorithm()
                        if copy.algorithm == .huePreserving {
                            copy.applyToLuminosity = false
                        } else {
                            copy.applyToLuminosity = next
                        }
                        settings = copy.normalized(legacySCurve: legacy / 100.0)
                        onEditingChanged(false)
                    }
                ))
                .font(.system(size: 12))
                .controlSize(.small)
                .accessibilityIdentifier("curve.luminosity")

                if let tip = Self.legacyLuminosityTooltip(settings: settings, legacyPercent: legacy, isHDR: usesExposureStops) {
                    luminosityToggle.help(tip)
                } else {
                    luminosityToggle
                }
            }
        }
        .frame(maxWidth: 340)
    }

    private var parametricSliders: some View {
        let sub = AdjustmentFieldSpec.SubFields.LightCurveParametric.self
        return VStack(alignment: .leading, spacing: 4) {
            ParameterRow(
                title: L10n.text("高光"),
                value: parametricBinding(\.highlights, in: sub.bandRange),
                range: sub.bandRange,
                defaultValue: sub.bandDefault,
                identifier: "value.curve.highlights",
                onEditingChanged: handleParametricSliderEditing,
                compact: true
            )
            ParameterRow(
                title: L10n.text("亮部"),
                value: parametricBinding(\.lights, in: sub.bandRange),
                range: sub.bandRange,
                defaultValue: sub.bandDefault,
                identifier: "value.curve.lights",
                onEditingChanged: handleParametricSliderEditing,
                compact: true
            )
            ParameterRow(
                title: L10n.text("暗部"),
                value: parametricBinding(\.darks, in: sub.bandRange),
                range: sub.bandRange,
                defaultValue: sub.bandDefault,
                identifier: "value.curve.darks",
                onEditingChanged: handleParametricSliderEditing,
                compact: true
            )
            ParameterRow(
                title: L10n.text("阴影"),
                value: parametricBinding(\.shadows, in: sub.bandRange),
                range: sub.bandRange,
                defaultValue: sub.bandDefault,
                identifier: "value.curve.shadows",
                onEditingChanged: handleParametricSliderEditing,
                compact: true
            )
        }
        .frame(maxWidth: 340)
    }

    private func handleParametricSliderEditing(_ editing: Bool) {
        if editing {
            onCancelTarget()
            sliderInteractionAlgorithm = resolveCurrentInteractionAlgorithm()
        } else {
            sliderInteractionAlgorithm = nil
        }
        onEditingChanged(editing)
    }

    private func parametricBinding(
        _ keyPath: WritableKeyPath<ToneCurveParametric, Double>,
        in range: ClosedRange<Double>
    ) -> Binding<Double> {
        Binding(
            get: { settings.parametric[keyPath: keyPath] },
            set: { next in
                guard isCurrent() else { return }
                var copy = settings.parametric
                copy[keyPath: keyPath] = min(range.upperBound, max(range.lowerBound, next))
                guard copy.isValid else { return }
                let algo = sliderInteractionAlgorithm ?? resolveCurrentInteractionAlgorithm()
                var nextSettings = settings
                nextSettings.algorithm = algo
                if algo == .huePreserving {
                    legacy = 0
                    nextSettings.applyToLuminosity = false
                }
                nextSettings.parametric = copy
                settings = nextSettings.normalized(legacySCurve: legacy / 100.0)
            }
        )
    }

    private func applyPointPreset(_ preset: ToneCurvePointPreset) {
        onCancelled()
        onCancelTarget()
        guard isCurrent(), ParameterValueField.commitPendingInputs(),
              let targetShape = preset.shape else { return }
        let currentShape = settings.shape(.rgb)
        guard currentShape != targetShape || abs(legacy) > 1e-6 else { return }
        let algo = resolveCurrentInteractionAlgorithm()
        onEditingChanged(true)
        legacy = 0
        var next = settings.replacing(.rgb, with: targetShape)
        next.algorithm = algo
        if algo == .huePreserving {
            next.applyToLuminosity = false
        }
        settings = next.normalized(legacySCurve: 0)
        selectedPoint = nil
        onEditingChanged(false)
    }

    private func resetActiveTab() {
        onCancelled()
        onCancelTarget()
        guard isCurrent(), ParameterValueField.commitPendingInputs(), isTabModified(activeTab) else { return }
        onEditingChanged(true)
        switch activeTab {
        case .parametric:
            var next = settings
            next.parametric = ToneCurveParametric()
            settings = next.normalized(legacySCurve: legacy / 100.0)
            selectedSplit = nil
            activeBand = nil
        case .rgb:
            legacy = 0
            var next = settings.replacing(.rgb, with: ToneCurveShape())
            next.refineSaturation = ToneCurveSettings.defaultRefineSaturation
            settings = next.normalized(legacySCurve: 0)
            selectedPoint = nil
        case .red, .green, .blue:
            settings = settings.replacing(activeTab.channel, with: ToneCurveShape()).normalized(legacySCurve: legacy / 100.0)
            selectedPoint = nil
        }
        onEditingChanged(false)
    }

    private func resetParametricBands() {
        onCancelled()
        onCancelTarget()
        guard isCurrent(), ParameterValueField.commitPendingInputs(), !settings.parametric.isIdentity else { return }
        onEditingChanged(true)
        var next = settings
        next.parametric = settings.parametric.resettingBands()
        settings = next.normalized(legacySCurve: legacy / 100.0)
        onEditingChanged(false)
    }

    private func resetParametricSplits() {
        onCancelled()
        onCancelTarget()
        guard isCurrent(), ParameterValueField.commitPendingInputs(), !settings.parametric.areSplitsDefault else { return }
        onEditingChanged(true)
        var next = settings
        next.parametric = settings.parametric.resettingSplits()
        settings = next.normalized(legacySCurve: legacy / 100.0)
        selectedSplit = nil
        onEditingChanged(false)
    }

    private func resetAllCurves() {
        onCancelled()
        onCancelTarget()
        guard isCurrent(), ParameterValueField.commitPendingInputs(), anyCurveModified else { return }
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
