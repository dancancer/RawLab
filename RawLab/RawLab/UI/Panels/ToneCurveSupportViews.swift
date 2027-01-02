import RawLabKit
import RawLabNative
import SwiftUI

extension ToneCurveAccessibilityStrings {
    static var iosDefault: Self {
        Self(
            pointHint: L10n.text("轻点或拖动曲线添加并调整控制点；双击或拖出画布删除控制点；长按打开重置菜单。"),
            nextPointAction: L10n.text("下一个控制点"),
            previousPointAction: L10n.text("上一个控制点"),
            resetDefaultAction: L10n.text("恢复默认")
        )
    }
}

/// iOS / iPadOS 点曲线图下方单行“输入 / 输出”数字栏（全局曲线与局部蒙版曲线共用，点击数字复用应用原生滚轮输入）。
struct IOSToneCurveCoordinateBar: View {
    let shape: ToneCurveShape
    @Binding var selectedPoint: Int?
    let hoverX: Double?
    let sampledCurve: [ToneCurvePoint]
    var usesExposureStops = false
    var hasActiveLegacySCurve = false
    let scope: String
    let onEditingChanged: (Bool) -> Void
    let onUpdateShape: (ToneCurveShape) -> Void

    @Environment(\.adjustmentInputContext) private var inputContext
    @Environment(\.dynamicTypeSize) private var dynamicTypeSize

    private var editingShape: ToneCurveShape {
        shape.mode == .custom ? shape : .identity
    }

    private var activeIndex: Int? {
        guard !hasActiveLegacySCurve,
              let idx = selectedPoint,
              editingShape.points.indices.contains(idx) else {
            return nil
        }
        return idx
    }

    var body: some View {
        ViewThatFits(in: .horizontal) {
            if !dynamicTypeSize.isAccessibilitySize {
                HStack(spacing: 8) {
                    coordinateItem(horizontal: true)
                    coordinateItem(horizontal: false)
                }
            }
            VStack(spacing: 6) {
                coordinateItem(horizontal: true)
                coordinateItem(horizontal: false)
            }
        }
    }

    @ViewBuilder
    private func coordinateItem(horizontal: Bool) -> some View {
        let title = L10n.text(horizontal ? "输入" : "输出")
        let id = horizontal ? "curve.value.x" : "curve.value.y"

        if let index = activeIndex {
            let point = editingShape.points[index]
            let range = usesExposureStops ? ToneCurveSettings.hdrExposureRange : 0.0...255.0
            let span = range.upperBound - range.lowerBound
            let canEdit = horizontal ? editingShape.canMoveX(index) : editingShape.canMoveY(index)
            let defaultNorm = horizontal
                ? (index == 0 ? 0.0 : (index == editingShape.points.count - 1 ? 1.0 : point.x))
                : point.x
            let defaultVal = usesExposureStops
                ? (range.lowerBound + defaultNorm * span)
                : (defaultNorm * 255.0).rounded()
            let binding = Binding<Double>(
                get: {
                    guard editingShape.points.indices.contains(index) else { return range.lowerBound }
                    let norm = horizontal ? editingShape.points[index].x : editingShape.points[index].y
                    let val = range.lowerBound + norm * span
                    if usesExposureStops { return val }
                    let r = val.rounded()
                    return r == 0 ? 0 : r
                },
                set: { next in
                    guard inputContext.isCurrent(), inputContext.canChange(),
                          editingShape.points.indices.contains(index) else { return }
                    if horizontal { guard editingShape.canMoveX(index) else { return } }
                    else { guard editingShape.canMoveY(index) else { return } }
                    let pt = editingShape.points[index]
                    let norm = min(1.0, max(0.0, (next - range.lowerBound) / span))
                    let updated = editingShape.moving(
                        index: index,
                        x: horizontal ? norm : pt.x,
                        y: horizontal ? pt.y : norm
                    )
                    onUpdateShape(updated)
                }
            )
            AdjustmentControl(
                title: title,
                value: binding,
                range: range,
                step: usesExposureStops ? 0.01 : 1.0,
                defaultValue: defaultVal,
                unit: usesExposureStops ? "EV" : "",
                formatter: { val in
                    if usesExposureStops {
                        let clean = abs(val) < 0.005 ? 0 : val
                        return String(format: "%.2f", locale: L10n.locale, clean)
                    }
                    let r = val.rounded()
                    return String(Int(r == 0 ? 0 : r))
                },
                identifier: id,
                compactNumber: true,
                compactDecimals: usesExposureStops ? 2 : 0,
                reservesUnitSpace: false,
                onEditingChanged: onEditingChanged
            )
            .disabled(!canEdit)
            .id("\(scope).\(index).\(horizontal)")
        } else {
            let readout = hoverReadoutText(horizontal: horizontal)
            HStack(spacing: 4) {
                Text(title)
                    .font(.subheadline)
                    .foregroundStyle(.secondary.opacity(0.65))
                    .lineLimit(1)
                Spacer(minLength: 4)
                Text(readout)
                    .font(.body.weight(.semibold))
                    .monospacedDigit()
                    .foregroundStyle(.secondary.opacity(0.55))
                    .lineLimit(1)
                if usesExposureStops {
                    Text("EV")
                        .font(.caption)
                        .foregroundStyle(.secondary.opacity(0.5))
                        .accessibilityHidden(true)
                }
            }
            .padding(.horizontal, 8)
            .frame(maxWidth: .infinity, minHeight: 44)
            .background(Color(.tertiarySystemBackground).opacity(0.65), in: RoundedRectangle(cornerRadius: 6))
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(L10n.format("%@数值", title))
            .accessibilityValue(usesExposureStops && readout != "—" ? "\(readout) EV" : readout)
            .accessibilityIdentifier("\(id).value")
        }
    }

    private func hoverReadoutText(horizontal: Bool) -> String {
        guard let hx = hoverX, hx.isFinite else { return "—" }
        let clampedX = min(1.0, max(0.0, hx))
        let norm = horizontal ? clampedX : ToneCurveCanvas.interpolateSampledY(sampledCurve, at: clampedX)
        if usesExposureStops {
            let ev = ToneCurveSettings.hdrExposureRange.lowerBound + norm * 16.0
            let clean = abs(ev) < 0.005 ? 0 : ev
            let text = String(format: "%.2f", locale: Locale(identifier: "en_US_POSIX"), clean)
            return clean > 0 ? "+" + text : text
        }
        let rounded = Int((norm * 255.0).rounded())
        return String(rounded == 0 ? 0 : rounded)
    }
}

/// 局部蒙版内的同款正方形白色点曲线编辑器（无顶栏图标，带直方图背景、0–255 输入输出、长按菜单与读屏动作）。
struct IOSLocalMaskToneCurveEditor: View {
    let layerID: String
    let shape: ToneCurveShape
    var histogramCurves: HistogramCurves = .empty
    let onEditingChanged: (Bool) -> Void
    let onUpdateShape: (ToneCurveShape) -> Void

    @Environment(\.adjustmentFine) private var fine
    @Environment(\.adjustmentInputContext) private var inputContext
    @Environment(\.editorPanelAvailableWidth) private var envPanelWidth
    @State private var selectedPoint: Int? = nil
    @State private var hoverX: Double? = nil
    @State private var measuredWidth: CGFloat = 0

    private var effectiveWidth: CGFloat {
        if measuredWidth > 0 { return measuredWidth }
        if envPanelWidth > 0 { return envPanelWidth }
        return 375
    }

    private var graphSide: CGFloat {
        min(340, max(180, floor(effectiveWidth - 28)))
    }

    private var isCurveModified: Bool {
        shape.mode == .custom && !shape.isIdentity
    }

    private var curveBinding: Binding<ToneCurveSettings> {
        let context = inputContext
        return Binding(
            get: {
                ToneCurveSettings(mode: shape.mode, points: shape.points)
            },
            set: { next in
                guard context.isCurrent(), context.canChange(), next.isValid else { return }
                let incoming = next.master
                if incoming.mode == .legacy || (incoming.points.count == 2 && incoming.isIdentity) {
                    onUpdateShape(ToneCurveShape())
                } else {
                    onUpdateShape(ToneCurveShape(mode: .custom, points: incoming.points))
                }
            }
        )
    }

    private func resetMaskCurve() {
        inputContext.onInteractionCancelled()
        guard inputContext.isCurrent(), inputContext.canChange(), isCurveModified else { return }
        onEditingChanged(true)
        onUpdateShape(ToneCurveShape())
        selectedPoint = nil
        onEditingChanged(false)
    }

    var body: some View {
        let side = graphSide
        let scope = "\(inputContext.id).localMask.\(layerID)"
        VStack(spacing: 8) {
            ToneCurveCanvas(
                value: curveBinding,
                selectedPoint: $selectedPoint,
                scope: scope,
                channel: .rgb,
                showSplitMarkers: false,
                allowsPointEditing: true,
                fine: fine,
                histogramCurves: histogramCurves,
                hoverNormalizedX: $hoverX,
                accessibilityStrings: .iosDefault,
                canResetChannel: { isCurveModified },
                onResetChannel: resetMaskCurve,
                isCurrent: inputContext.isCurrent,
                canChange: inputContext.canChange,
                onEditingChanged: onEditingChanged,
                onCancelled: inputContext.onInteractionCancelled
            )
            .frame(width: side, height: side)

            IOSToneCurveCoordinateBar(
                shape: shape,
                selectedPoint: $selectedPoint,
                hoverX: hoverX,
                sampledCurve: curveBinding.wrappedValue.sampledDisplayPoints(
                    channel: .rgb,
                    includeParametric: false
                ),
                usesExposureStops: false,
                scope: scope,
                onEditingChanged: onEditingChanged,
                onUpdateShape: { updated in
                    if updated.points.count == 2 && updated.isIdentity {
                        onUpdateShape(ToneCurveShape())
                    } else if updated.isValid {
                        onUpdateShape(updated)
                    }
                }
            )
            .frame(width: side)
        }
        .frame(maxWidth: .infinity)
        .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { width in
            if width > 0 { measuredWidth = width }
        }
        .onChange(of: layerID) { _, _ in
            selectedPoint = nil
            hoverX = nil
        }
        .onChange(of: shape) { oldShape, nextShape in
            if (nextShape.mode == .legacy || (nextShape.points.count <= 2 && nextShape.isIdentity)) && oldShape != nextShape {
                if nextShape.isIdentity { selectedPoint = nil }
            } else if let sel = selectedPoint, !(nextShape.mode == .custom ? nextShape : .identity).points.indices.contains(sel) {
                selectedPoint = nil
            }
        }
    }
}
