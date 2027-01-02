import RawLabKit
import RawLabNative
import SwiftUI

struct ToneCurveAccessibilityStrings {
    var pointHint: String
    var nextPointAction: String
    var previousPointAction: String
    var resetDefaultAction: String
}

struct ToneCurveCanvas: View {
    static let plotInset: CGFloat = 14

    @Binding var value: ToneCurveSettings
    @Binding var selectedPoint: Int?
    let scope: String
    var channel: ToneCurveChannel = .rgb
    var showSplitMarkers = false
    var allowsPointEditing = true
    var allowsParametricEditing = false
    var fine = false
    var usesExposureStops = false
    var isLocalMask = false
    var legacyPercent: Double = 0
    var blockLegacyPercent: Double? = nil
    var readBlockSettings: (() -> ToneCurveSettings)? = nil
    var clearLegacy: () -> Void = {}
    var histogramCurves: HistogramCurves = .empty
    var scopeLoci: [ToneCurveScopeLocus] = []
    var selectedSplit: Binding<ToneCurveParametricSplit?>? = nil
    var hoverNormalizedX: Binding<Double?>? = nil
    var activeParametricBand: Binding<ToneCurveParametricBand?>? = nil
    var accessibilityStrings: ToneCurveAccessibilityStrings? = nil
    var canResetChannel: () -> Bool = { false }
    var onResetChannel: (() -> Void)? = nil
    var canResetAll: () -> Bool = { false }
    var onResetAll: (() -> Void)? = nil
    var onResetParametricBands: (() -> Void)? = nil
    var onResetParametricSplits: (() -> Void)? = nil
    var isCurrent: () -> Bool = { true }
    var canChange: () -> Bool = { true }
    var prepareEditing: () -> Bool = { true }
    var onEditingChanged: (Bool) -> Void = { _ in }
    var onCancelled: () -> Void = {}
    @State private var localSelectedSplit: ToneCurveParametricSplit? = nil
    @State private var localHoverX: Double? = nil
    @State private var localActiveBand: ToneCurveParametricBand? = nil
    @Environment(\.isEnabled) private var enabled

    init(
        value: Binding<ToneCurveSettings>,
        selectedPoint: Binding<Int?>,
        scope: String,
        channel: ToneCurveChannel = .rgb,
        showSplitMarkers: Bool = false,
        allowsPointEditing: Bool = true,
        allowsParametricEditing: Bool = false,
        fine: Bool = false,
        usesExposureStops: Bool = false,
        isLocalMask: Bool = false,
        legacyPercent: Double = 0,
        blockLegacyPercent: Double? = nil,
        readBlockSettings: (() -> ToneCurveSettings)? = nil,
        clearLegacy: @escaping () -> Void = {},
        histogramCurves: HistogramCurves = .empty,
        scopeLoci: [ToneCurveScopeLocus] = [],
        selectedSplit: Binding<ToneCurveParametricSplit?>? = nil,
        hoverNormalizedX: Binding<Double?>? = nil,
        activeParametricBand: Binding<ToneCurveParametricBand?>? = nil,
        accessibilityStrings: ToneCurveAccessibilityStrings? = nil,
        canResetChannel: @escaping () -> Bool = { false },
        onResetChannel: (() -> Void)? = nil,
        canResetAll: @escaping () -> Bool = { false },
        onResetAll: (() -> Void)? = nil,
        onResetParametricBands: (() -> Void)? = nil,
        onResetParametricSplits: (() -> Void)? = nil,
        isCurrent: @escaping () -> Bool = { true },
        canChange: @escaping () -> Bool = { true },
        prepareEditing: @escaping () -> Bool = { true },
        onEditingChanged: @escaping (Bool) -> Void = { _ in },
        onCancelled: @escaping () -> Void = {}
    ) {
        self._value = value
        self._selectedPoint = selectedPoint
        self.scope = scope
        self.channel = channel
        self.showSplitMarkers = showSplitMarkers
        self.allowsPointEditing = allowsPointEditing
        self.allowsParametricEditing = allowsParametricEditing
        self.fine = fine
        self.usesExposureStops = usesExposureStops
        self.isLocalMask = isLocalMask
        self.legacyPercent = legacyPercent
        self.blockLegacyPercent = blockLegacyPercent
        self.readBlockSettings = readBlockSettings
        self.clearLegacy = clearLegacy
        self.histogramCurves = histogramCurves
        self.scopeLoci = scopeLoci
        self.selectedSplit = selectedSplit
        self.hoverNormalizedX = hoverNormalizedX
        self.activeParametricBand = activeParametricBand
        self.accessibilityStrings = accessibilityStrings
        self.canResetChannel = canResetChannel
        self.onResetChannel = onResetChannel
        self.canResetAll = canResetAll
        self.onResetAll = onResetAll
        self.onResetParametricBands = onResetParametricBands
        self.onResetParametricSplits = onResetParametricSplits
        self.isCurrent = isCurrent
        self.canChange = canChange
        self.prepareEditing = prepareEditing
        self.onEditingChanged = onEditingChanged
        self.onCancelled = onCancelled
    }

    private var strokeColor: Color {
        switch channel {
        case .rgb: return .white
        case .red: return Color(red: 0.96, green: 0.36, blue: 0.34)
        case .green: return Color(red: 0.34, green: 0.86, blue: 0.44)
        case .blue: return Color(red: 0.38, green: 0.62, blue: 0.98)
        }
    }

    private var isParametricView: Bool { showSplitMarkers && channel == .rgb }
    private var currentHoverX: Double? { hoverNormalizedX?.wrappedValue ?? localHoverX }
    private var currentActiveBand: ToneCurveParametricBand? { activeParametricBand?.wrappedValue ?? localActiveBand }
    private var currentSelectedSplit: ToneCurveParametricSplit? { selectedSplit?.wrappedValue ?? localSelectedSplit }

    private func setHoverX(_ next: Double?) {
        localHoverX = next
        hoverNormalizedX?.wrappedValue = next
    }

    private func setActiveBand(_ next: ToneCurveParametricBand?) {
        localActiveBand = next
        activeParametricBand?.wrappedValue = next
    }

    private func setSelectedSplit(_ next: ToneCurveParametricSplit?) {
        localSelectedSplit = next
        selectedSplit?.wrappedValue = next
    }

    private var effectiveLegacyPercent: Double {
        channel == .rgb ? legacyPercent : 0
    }

    private var sampledCurvePoints: [ToneCurvePoint] {
        if isParametricView {
            // 参数曲线图显示实际生效的总曲线（参数曲线叠加点曲线或旧 S 曲线）。
            return value.sampledDisplayPoints(
                channel: .rgb,
                includeParametric: true,
                legacyPercent: effectiveLegacyPercent,
                isHDR: usesExposureStops
            )
        }
        return value.sampledDisplayPoints(
            channel: .rgb,
            includeParametric: false,
            legacyPercent: effectiveLegacyPercent,
            isHDR: usesExposureStops
        )
    }

    private var displayedPoints: [ToneCurvePoint] {
        if value.mode == .custom {
            return value.points
        }
        if abs(effectiveLegacyPercent) > 1e-6 {
            // 旧 S 曲线尚未转换前只画曲线形状，不画虚假控制点。
            return []
        }
        return ToneCurveShape.identity.points
    }

    static func interpolateSampledY(_ samples: [ToneCurvePoint], at x: Double) -> Double {
        let clamped = min(1.0, max(0.0, x))
        guard samples.count >= 2 else { return clamped }
        let scaled = clamped * Double(samples.count - 1)
        let lo = min(samples.count - 2, max(0, Int(scaled)))
        let frac = scaled - Double(lo)
        return samples[lo].y + (samples[lo + 1].y - samples[lo].y) * frac
    }

    private var effectiveBlockLegacyPercent: Double {
        blockLegacyPercent ?? legacyPercent
    }

    private var effectiveCanvasAlgorithm: ToneCurveAlgorithm {
        ToneCurveSettings.resolveAlgorithmForInteraction(
            before: readBlockSettings?() ?? value,
            legacySCurve: effectiveBlockLegacyPercent / 100.0,
            isHDR: usesExposureStops,
            isLocalMask: isLocalMask
        )
    }

    private func parametricBandEnvelope(for band: ToneCurveParametricBand) -> (lower: [ToneCurvePoint], upper: [ToneCurvePoint]) {
        let algo = effectiveCanvasAlgorithm
        var lowSettings = value
        lowSettings.algorithm = algo
        lowSettings.parametric = value.parametric.settingBand(band, to: -100)
        var highSettings = value
        highSettings.algorithm = algo
        highSettings.parametric = value.parametric.settingBand(band, to: 100)
        let low = lowSettings.sampledDisplayPoints(
            channel: .rgb,
            includeParametric: true,
            legacyPercent: effectiveLegacyPercent,
            isHDR: usesExposureStops,
            count: 65
        )
        let high = highSettings.sampledDisplayPoints(
            channel: .rgb,
            includeParametric: true,
            legacyPercent: effectiveLegacyPercent,
            isHDR: usesExposureStops,
            count: 65
        )
        return (low, high)
    }

    var body: some View {
        #if canImport(UIKit)
        if isParametricView && allowsParametricEditing {
            ZStack {
                canvasCore
                parametricSplitAccessibilityOverlay
            }
            .accessibilityElement(children: .contain)
        } else {
            pointAccessibilityWrapped(canvasCore)
        }
        #else
        canvasCore
        #endif
    }

    private var canvasCore: some View {
        let samples = sampledCurvePoints
        let bandEnvelope = isParametricView ? currentActiveBand.map(parametricBandEnvelope(for:)) : nil
        return ZStack {
            if !isParametricView && channel != .rgb {
                ToneCurveChannelCornerTint(channel: channel, inset: Self.plotInset)
                    .equatable()
            }
            if !histogramCurves.isEmpty {
                ToneCurveHistogramBackdrop(
                    curves: histogramCurves,
                    channel: isParametricView ? .rgb : channel,
                    inset: Self.plotInset
                )
                .equatable()
            }
            Canvas { context, size in
                drawOverlay(in: &context, size: size, samples: samples, bandEnvelope: bandEnvelope)
            }
            .accessibilityHidden(true)
            if allowsPointEditing && !isParametricView {
                ToneCurveInput(
                    configuration: pointConfiguration,
                    menuActions: pointMenuActions,
                    onHoverX: setHoverX
                )
            } else if isParametricView && allowsParametricEditing {
                ToneCurveParametricInput(
                    configuration: parametricConfiguration,
                    menuActions: parametricMenuActions,
                    onHoverX: setHoverX,
                    onHoverBand: setActiveBand
                )
            }
        }
        .background(Color.black.opacity(0.26), in: RoundedRectangle(cornerRadius: 6))
        .overlay {
            RoundedRectangle(cornerRadius: 6)
                .strokeBorder(Color.white.opacity(0.10), lineWidth: 1)
                .allowsHitTesting(false)
        }
        .opacity(enabled ? 1 : 0.4)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(L10n.text(isParametricView ? "参数曲线" : "曲线"))
        .accessibilityValue(accessibilityValueText)
        .accessibilityHint(accessibilityHintText)
        .accessibilityIdentifier("curve.canvas")
    }

    private var accessibilityHintText: String {
        if isParametricView {
            return L10n.text("在画布内上下拖动调节对应明暗段；拖动底边三角调节分割位置，双击三角复位。")
        }
        if let customHint = accessibilityStrings?.pointHint {
            return customHint
        }
        return L10n.text("点击添加控制点；双击控制点或拖出画布可删除。")
    }

    private var accessibilityValueText: String {
        if isParametricView {
            return L10n.text(value.parametric.isDefault ? "未调整" : "已调整")
        }
        if value.mode == .legacy && abs(effectiveLegacyPercent) > 1e-6 {
            return L10n.text("已调整")
        }
        let pts = value.mode == .custom ? value.points : ToneCurveShape.identity.points
        let summary = L10n.format("多点曲线（%d 个控制点）", pts.count)
        #if canImport(UIKit)
        if let sel = selectedPoint, pts.indices.contains(sel) {
            let pt = pts[sel]
            let xText = formatAccessibilityCoord(pt.x)
            let yText = formatAccessibilityCoord(pt.y)
            return "\(summary) · \(L10n.text("输入")) \(xText), \(L10n.text("输出")) \(yText)"
        }
        #endif
        return summary
    }

    #if canImport(UIKit)
    private func formatAccessibilityCoord(_ norm: Double) -> String {
        if usesExposureStops {
            let ev = ToneCurveSettings.hdrExposureRange.lowerBound + norm * 16.0
            let clean = abs(ev) < 0.005 ? 0 : ev
            let text = String(format: "%.2f EV", locale: L10n.locale, clean)
            return clean > 0 ? "+" + text : text
        }
        return String(Int((norm * 255.0).rounded()))
    }

    @ViewBuilder
    private func pointAccessibilityWrapped<Content: View>(_ content: Content) -> some View {
        let hasActiveLegacy = value.mode == .legacy && abs(effectiveLegacyPercent) > 1e-6
        let editingPts = value.mode == .custom ? value.points : ToneCurveShape.identity.points
        let canAdd = enabled && isCurrent() && canChange() &&
            (hasActiveLegacy ? 5 : editingPts.count) < 33
        let canDeleteInterior = enabled && isCurrent() && canChange() &&
            selectedPoint.map { value.mode == .custom && value.isInterior($0) } == true
        let canResetOne = enabled && onResetChannel != nil && canResetChannel()
        let canResetEverything = enabled && onResetAll != nil && canResetAll()

        content
            .modifier(ToneCurveConditionalAXAction(
                enabled: enabled && !hasActiveLegacy && editingPts.count >= 2 && accessibilityStrings != nil,
                name: accessibilityStrings?.nextPointAction ?? "",
                action: { selectAdjacentPoint(step: 1) }
            ))
            .modifier(ToneCurveConditionalAXAction(
                enabled: enabled && !hasActiveLegacy && editingPts.count >= 2 && accessibilityStrings != nil,
                name: accessibilityStrings?.previousPointAction ?? "",
                action: { selectAdjacentPoint(step: -1) }
            ))
            .modifier(ToneCurveConditionalAXAction(
                enabled: canAdd,
                name: L10n.text("添加控制点"),
                action: insertPointInLargestGap
            ))
            .modifier(ToneCurveConditionalAXAction(
                enabled: canDeleteInterior,
                name: L10n.text("删除控制点"),
                action: deleteSelectedPoint
            ))
            .modifier(ToneCurveConditionalAXAction(
                enabled: canResetOne,
                name: L10n.text("重置这条曲线"),
                action: { onResetChannel?() }
            ))
            .modifier(ToneCurveConditionalAXAction(
                enabled: canResetEverything,
                name: L10n.text("重置全部曲线"),
                action: { onResetAll?() }
            ))
    }

    private func selectAdjacentPoint(step: Int) {
        guard enabled, isCurrent(), !(value.mode == .legacy && abs(effectiveLegacyPercent) > 1e-6) else { return }
        let pts = value.mode == .custom ? value.points : ToneCurveShape.identity.points
        guard !pts.isEmpty else { return }
        if let current = selectedPoint, pts.indices.contains(current) {
            selectedPoint = (current + step + pts.count) % pts.count
        } else {
            selectedPoint = step >= 0 ? 0 : (pts.count - 1)
        }
    }

    private func insertPointInLargestGap() {
        onCancelled()
        guard enabled, isCurrent(), canChange(), prepareEditing() else { return }
        let hasActiveLegacy = value.mode == .legacy && abs(effectiveLegacyPercent) > 1e-6
        let baseShape: ToneCurveShape
        if value.mode == .custom {
            baseShape = value.master
        } else if hasActiveLegacy {
            baseShape = ToneCurveShape.fromLegacySCurve(percent: effectiveLegacyPercent, isHDR: usesExposureStops)
        } else {
            baseShape = .identity
        }
        guard baseShape.points.count >= 2, baseShape.points.count < 33,
              let gapEnd = baseShape.points.indices.dropFirst().max(by: {
                  baseShape.points[$0].x - baseShape.points[$0 - 1].x <
                      baseShape.points[$1].x - baseShape.points[$1 - 1].x
              }) else { return }
        let midX = (baseShape.points[gapEnd - 1].x + baseShape.points[gapEnd].x) * 0.5
        let baseSettings = value.replacing(.rgb, with: baseShape)
        let curveY = baseSettings.sampledPointCurveValue(
            at: midX,
            channel: .rgb,
            legacyPercent: 0,
            isHDR: usesExposureStops
        )
        let updatedShape = baseShape.inserting(x: midX, y: curveY)
        guard updatedShape != baseShape,
              let insertedIdx = updatedShape.points.firstIndex(where: { $0.x == midX }) else { return }
        onEditingChanged(true)
        if hasActiveLegacy { clearLegacy() }
        value = value.replacing(.rgb, with: updatedShape)
        selectedPoint = insertedIdx
        onEditingChanged(false)
    }

    private func deleteSelectedPoint() {
        onCancelled()
        guard enabled, isCurrent(), canChange(), prepareEditing(),
              let idx = selectedPoint,
              value.mode == .custom, value.isInterior(idx) else { return }
        let updated = value.removing(index: idx)
        guard updated != value else { return }
        onEditingChanged(true)
        value = updated
        if updated.master.isIdentity || updated.points.isEmpty {
            selectedPoint = nil
        } else {
            selectedPoint = min(idx, updated.points.count - 1)
        }
        onEditingChanged(false)
    }

    private var parametricSplitAccessibilityOverlay: some View {
        GeometryReader { geo in
            let inset = Self.plotInset
            let plotWidth = max(1, geo.size.width - inset * 2)
            ForEach(ToneCurveParametricSplit.allCases) { split in
                let splitVal = value.parametric.value(for: split)
                let pct = Int((splitVal * 100.0).rounded())
                let centerX = inset + splitVal * plotWidth
                Color.clear
                    .frame(width: 44, height: 28)
                    .position(x: centerX, y: geo.size.height - 14)
                    .allowsHitTesting(false)
                    .accessibilityElement(children: .ignore)
                    .accessibilityLabel(parametricSplitTitle(split))
                    .accessibilityValue("\(pct)%")
                    .accessibilityIdentifier("curve.parametric.split.\(split.rawValue)")
                    .accessibilityAdjustableAction { direction in
                        switch direction {
                        case .increment: stepParametricSplit(split, delta: ToneCurveParametricSession.normalSplitKeyStep)
                        case .decrement: stepParametricSplit(split, delta: -ToneCurveParametricSession.normalSplitKeyStep)
                        @unknown default: break
                        }
                    }
                    .modifier(ToneCurveConditionalAXAction(
                        enabled: accessibilityStrings != nil,
                        name: accessibilityStrings?.resetDefaultAction ?? "",
                        action: { resetSingleParametricSplit(split) }
                    ))
            }
        }
        .allowsHitTesting(false)
    }

    private func parametricSplitTitle(_ split: ToneCurveParametricSplit) -> String {
        switch split {
        case .shadow: return L10n.text("阴影拆分")
        case .midtone: return L10n.text("中间调拆分")
        case .highlight: return L10n.text("高光拆分")
        }
    }

    private func stepParametricSplit(_ split: ToneCurveParametricSplit, delta: Double) {
        onCancelled()
        guard enabled, isCurrent(), canChange(), prepareEditing() else { return }
        let current = value.parametric
        let next = current.settingSplit(split, to: current.value(for: split) + delta)
        setSelectedSplit(split)
        guard next != current else { return }
        onEditingChanged(true)
        var copy = value
        copy.parametric = next
        value = copy
        onEditingChanged(false)
    }

    private func resetSingleParametricSplit(_ split: ToneCurveParametricSplit) {
        onCancelled()
        guard enabled, isCurrent(), canChange(), prepareEditing() else { return }
        let current = value.parametric
        let next = current.resettingSplit(split)
        setSelectedSplit(split)
        guard next != current else { return }
        onEditingChanged(true)
        var copy = value
        copy.parametric = next
        value = copy
        onEditingChanged(false)
    }
    #endif

    private func drawOverlay(
        in context: inout GraphicsContext,
        size: CGSize,
        samples: [ToneCurvePoint],
        bandEnvelope: (lower: [ToneCurvePoint], upper: [ToneCurvePoint])?
    ) {
        let inset = Self.plotInset
        let rect = CGRect(origin: .zero, size: size).insetBy(dx: inset, dy: inset)
        guard rect.width > 0, rect.height > 0 else { return }
        func point(_ p: ToneCurvePoint) -> CGPoint {
            CGPoint(x: rect.minX + p.x * rect.width, y: rect.maxY - p.y * rect.height)
        }

        if isParametricView, let band = currentActiveBand {
            let interval = value.parametric.bandInterval(for: band)
            let x0 = rect.minX + interval.lowerBound * rect.width
            let x1 = rect.minX + interval.upperBound * rect.width
            let zoneRect = CGRect(x: x0, y: rect.minY, width: max(0, x1 - x0), height: rect.height)
            context.fill(Path(zoneRect), with: .color(.white.opacity(0.055)))
            if let env = bandEnvelope, env.upper.count >= 2, env.lower.count == env.upper.count {
                var envPath = Path()
                envPath.move(to: point(env.upper[0]))
                for pt in env.upper.dropFirst() { envPath.addLine(to: point(pt)) }
                for pt in env.lower.reversed() { envPath.addLine(to: point(pt)) }
                envPath.closeSubpath()
                context.fill(envPath, with: .color(.white.opacity(0.09)))
            }
        }

        var grid = Path()
        for i in 0...4 {
            let offset = Double(i) / 4.0
            grid.move(to: point(.init(x: offset, y: 0)))
            grid.addLine(to: point(.init(x: offset, y: 1)))
            grid.move(to: point(.init(x: 0, y: offset)))
            grid.addLine(to: point(.init(x: 1, y: offset)))
        }
        context.stroke(grid, with: .color(.white.opacity(0.14)), lineWidth: 1)

        if isParametricView {
            var splits = Path()
            for s in [value.parametric.splitShadow, value.parametric.splitMidtone, value.parametric.splitHighlight] {
                splits.move(to: point(.init(x: s, y: 0)))
                splits.addLine(to: point(.init(x: s, y: 1)))
            }
            context.stroke(splits, with: .color(.white.opacity(0.30)), style: StrokeStyle(lineWidth: 1, dash: [2, 3]))
        }

        var identity = Path()
        identity.move(to: point(.init(x: 0, y: 0)))
        identity.addLine(to: point(.init(x: 1, y: 1)))
        context.stroke(identity, with: .color(.white.opacity(0.30)), lineWidth: 1)

        if let first = samples.first {
            var curve = Path()
            curve.move(to: point(first))
            for sample in samples.dropFirst() { curve.addLine(to: point(sample)) }
            context.stroke(curve, with: .color(.black.opacity(0.45)), style: StrokeStyle(lineWidth: 3.2, lineJoin: .round))
            context.stroke(curve, with: .color(strokeColor), style: StrokeStyle(lineWidth: 2.0, lineJoin: .round))
        }

        if !isParametricView {
            let pts = displayedPoints
            let activeSelected = (value.mode == .legacy && abs(effectiveLegacyPercent) > 1e-6) ? nil : selectedPoint
            for (index, p) in pts.enumerated() {
                let isSelected = activeSelected == index
                let center = point(p)
                let radius: CGFloat = isSelected ? 5.5 : 3.8
                let circle = Path(ellipseIn: CGRect(x: center.x - radius, y: center.y - radius, width: radius * 2, height: radius * 2))
                context.fill(circle, with: .color(isSelected ? .yellow : strokeColor))
                context.stroke(circle, with: .color(.black.opacity(0.85)), lineWidth: 1.2)
            }
            if let hx = currentHoverX, hx.isFinite {
                let clampedX = min(1.0, max(0.0, hx))
                let hy = Self.interpolateSampledY(samples, at: clampedX)
                let hoverCenter = point(.init(x: clampedX, y: hy))
                let overlapsExisting = pts.contains { existing in
                    let c = point(existing)
                    return hypot(c.x - hoverCenter.x, c.y - hoverCenter.y) <= 8.0
                }
                if !overlapsExisting {
                    let ring = Path(ellipseIn: CGRect(x: hoverCenter.x - 4, y: hoverCenter.y - 4, width: 8, height: 8))
                    context.stroke(ring, with: .color(.black.opacity(0.85)), lineWidth: 2.6)
                    context.stroke(ring, with: .color(strokeColor), lineWidth: 1.5)
                }
            }
        } else {
            let activeSplit = currentSelectedSplit
            for split in ToneCurveParametricSplit.allCases {
                let sx = rect.minX + value.parametric.value(for: split) * rect.width
                let isSelected = activeSplit == split
                var tri = Path()
                tri.move(to: CGPoint(x: sx, y: rect.maxY - 3.5))
                tri.addLine(to: CGPoint(x: sx - 5.2, y: rect.maxY + 4.8))
                tri.addLine(to: CGPoint(x: sx + 5.2, y: rect.maxY + 4.8))
                tri.closeSubpath()
                context.fill(tri, with: .color(isSelected ? .yellow : Color(white: 0.84)))
                context.stroke(tri, with: .color(.black.opacity(0.85)), lineWidth: 1)
            }
        }

        drawScopeLoci(in: &context, rect: rect, point: point)
    }

    private func drawScopeLoci(
        in context: inout GraphicsContext,
        rect: CGRect,
        point: (ToneCurvePoint) -> CGPoint
    ) {
        for locus in scopeLoci {
            guard locus.probe.valid,
                  let pt = locus.probe.toneCurvePoint(for: channel),
                  pt.x.isFinite, pt.y.isFinite else { continue }
            let clamped = ToneCurvePoint(x: min(1, max(0, pt.x)), y: min(1, max(0, pt.y)))
            let center = point(clamped)
            if locus.isLive {
                var guide = Path()
                guide.move(to: CGPoint(x: center.x, y: rect.maxY))
                guide.addLine(to: center)
                guide.addLine(to: CGPoint(x: rect.minX, y: center.y))
                context.stroke(guide, with: .color(Color(red: 0.39, green: 0.80, blue: 0.84).opacity(0.35)), style: StrokeStyle(lineWidth: 1, dash: [2, 2]))
                let ring = Path(ellipseIn: CGRect(x: center.x - 5, y: center.y - 5, width: 10, height: 10))
                context.stroke(ring, with: .color(.black.opacity(0.85)), lineWidth: 2.5)
                context.stroke(ring, with: .color(Color(red: 0.39, green: 0.80, blue: 0.84)), lineWidth: 1.5)
            } else {
                if locus.isSelected {
                    var guide = Path()
                    guide.move(to: CGPoint(x: center.x, y: rect.maxY))
                    guide.addLine(to: center)
                    guide.addLine(to: CGPoint(x: rect.minX, y: center.y))
                    context.stroke(guide, with: .color(.yellow.opacity(0.35)), style: StrokeStyle(lineWidth: 1, dash: [2, 2]))
                }
                let radius: CGFloat = locus.isSelected ? 7.5 : 6.5
                let badgeRect = CGRect(x: center.x - radius, y: center.y - radius, width: radius * 2, height: radius * 2)
                let badge = Path(ellipseIn: badgeRect)
                context.fill(badge, with: .color(locus.isSelected ? .yellow : Color(white: 0.14).opacity(0.92)))
                context.stroke(badge, with: .color(locus.isSelected ? .black.opacity(0.85) : .white.opacity(0.92)), lineWidth: 1.25)
                if !locus.badgeText.isEmpty {
                    let label = Text(locus.badgeText)
                        .font(.system(size: locus.isSelected ? 9 : 8, weight: .bold).monospacedDigit())
                        .foregroundColor(locus.isSelected ? .black : .white)
                    context.draw(label, at: center, anchor: .center)
                }
            }
        }
    }

    private var pointConfiguration: ToneCurveInputConfiguration {
        let isHDR = usesExposureStops
        let legacyPct = effectiveLegacyPercent
        return ToneCurveInputConfiguration(
            read: { value },
            selected: (value.mode == .legacy && abs(effectiveLegacyPercent) > 1e-6) ? nil : selectedPoint,
            scope: scope,
            fine: fine,
            enabled: enabled,
            isHDR: isHDR,
            isLocalMask: isLocalMask,
            readBlockSettings: readBlockSettings,
            readBlockLegacyPercent: { effectiveBlockLegacyPercent },
            readLegacyPercent: { effectiveLegacyPercent },
            clearLegacy: clearLegacy,
            evaluateY: { curve, x in
                curve.sampledPointCurveValue(at: x, channel: .rgb, legacyPercent: legacyPct, isHDR: isHDR)
            },
            isCurrent: isCurrent,
            prepare: { isCurrent() && canChange() && prepareEditing() },
            begin: { onEditingChanged(true); return isCurrent() && canChange() },
            select: { selectedPoint = $0 },
            change: { if isCurrent(), canChange() { value = $0 } },
            end: { if isCurrent() { onEditingChanged(false) } },
            cancel: onCancelled
        )
    }

    private var pointMenuActions: ToneCurvePointMenuActions {
        ToneCurvePointMenuActions(
            canResetChannel: canResetChannel,
            onResetChannel: onResetChannel,
            canResetAll: canResetAll,
            onResetAll: onResetAll
        )
    }

    private var parametricConfiguration: ToneCurveParametricInputConfiguration {
        ToneCurveParametricInputConfiguration(
            read: { value.parametric },
            selectedSplit: currentSelectedSplit,
            scope: "\(scope).parametric",
            fine: fine,
            enabled: enabled,
            isHDR: usesExposureStops,
            readBlockSettings: readBlockSettings ?? { value },
            readLegacyPercent: { effectiveBlockLegacyPercent },
            isCurrent: isCurrent,
            prepare: { isCurrent() && canChange() && prepareEditing() },
            begin: { onEditingChanged(true); return isCurrent() && canChange() },
            selectSplit: setSelectedSplit,
            activeBandChanged: setActiveBand,
            change: { next in
                guard isCurrent(), canChange() else { return }
                var copy = value
                copy.parametric = next
                value = copy
            },
            changeWithAlgorithm: { next, algo in
                guard isCurrent(), canChange() else { return }
                var copy = value
                copy.algorithm = algo
                if algo == .huePreserving {
                    clearLegacy()
                    copy.applyToLuminosity = false
                }
                copy.parametric = next
                value = copy
            },
            end: { if isCurrent() { onEditingChanged(false) } },
            cancel: onCancelled
        )
    }

    private var parametricMenuActions: ToneCurveParametricMenuActions {
        ToneCurveParametricMenuActions(
            canResetBands: { !value.parametric.isIdentity },
            onResetBands: onResetParametricBands,
            canResetSplits: { !value.parametric.areSplitsDefault },
            onResetSplits: onResetParametricSplits,
            canResetAll: canResetChannel,
            onResetAll: onResetChannel
        )
    }
}

#if canImport(UIKit)
private struct ToneCurveConditionalAXAction: ViewModifier {
    let enabled: Bool
    let name: String
    let action: () -> Void

    @ViewBuilder
    func body(content: Content) -> some View {
        if enabled {
            content.accessibilityAction(named: name, action)
        } else {
            content
        }
    }
}
#endif
