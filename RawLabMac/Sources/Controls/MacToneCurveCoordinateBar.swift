import AppKit
import RawLabKit
import SwiftUI

/// 点曲线图下方单行“输入 / 输出”数字框（全局曲线与局部蒙版曲线共用）。
struct MacToneCurveCoordinateBar: View {
    let shape: ToneCurveShape
    @Binding var selectedPoint: Int?
    let hoverX: Double?
    let sampledCurve: [ToneCurvePoint]
    var usesExposureStops = false
    var hasActiveLegacySCurve = false
    var resolveAlgorithm: () -> ToneCurveAlgorithm = { .perChannel }
    let scope: String
    let isCurrent: () -> Bool
    let onEditingChanged: (Bool) -> Void
    let onUpdateShape: (ToneCurveShape) -> Void
    var onUpdateShapeWithAlgorithm: ((ToneCurveShape, ToneCurveAlgorithm) -> Void)? = nil
    @State private var editingAlgorithm: ToneCurveAlgorithm? = nil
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
                    Spacer(minLength: 6)
                    coordinateItem(horizontal: false)
                }
            }
            VStack(alignment: .leading, spacing: 4) {
                coordinateItem(horizontal: true)
                coordinateItem(horizontal: false)
            }
        }
        .frame(maxWidth: 340)
    }

    @ViewBuilder
    private func coordinateItem(horizontal: Bool) -> some View {
        let title = L10n.text(horizontal ? "输入" : "输出")
        let id = horizontal ? "curve.value.x" : "curve.value.y"
        let fieldWidth: CGFloat = usesExposureStops ? 64 : 52

        if let index = activeIndex {
            let point = editingShape.points[index]
            let range = usesExposureStops ? ToneCurveSettings.hdrExposureRange : 0.0...255.0
            let span = range.upperBound - range.lowerBound
            let precision: ParameterPrecision = usesExposureStops ? .exposure : .curveByte
            let canEdit = horizontal ? editingShape.canMoveX(index) : editingShape.canMoveY(index)
            let defaultNorm = horizontal
                ? (index == 0 ? 0.0 : (index == editingShape.points.count - 1 ? 1.0 : point.x))
                : point.x
            let binding = Binding<Double>(
                get: {
                    guard editingShape.points.indices.contains(index) else { return range.lowerBound }
                    let norm = horizontal ? editingShape.points[index].x : editingShape.points[index].y
                    let val = range.lowerBound + norm * span
                    return usesExposureStops ? val : val.rounded()
                },
                set: { next in
                    guard isCurrent(), editingShape.points.indices.contains(index) else { return }
                    if horizontal { guard editingShape.canMoveX(index) else { return } }
                    else { guard editingShape.canMoveY(index) else { return } }
                    let algo = editingAlgorithm ?? resolveAlgorithm()
                    let pt = editingShape.points[index]
                    let norm = min(1.0, max(0.0, (next - range.lowerBound) / span))
                    let updated = editingShape.moving(
                        index: index,
                        x: horizontal ? norm : pt.x,
                        y: horizontal ? pt.y : norm,
                        algorithm: algo
                    )
                    if let onUpdateShapeWithAlgorithm {
                        onUpdateShapeWithAlgorithm(updated, algo)
                    } else {
                        onUpdateShape(updated)
                    }
                }
            )
            HStack(spacing: 5) {
                Text(title)
                    .font(.system(size: 12))
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                ParameterValueField(
                    value: binding,
                    range: range,
                    precision: precision,
                    title: title,
                    unit: usesExposureStops ? "EV" : "",
                    identifier: id,
                    defaultValue: usesExposureStops ? (range.lowerBound + defaultNorm * span) : (defaultNorm * 255.0).rounded(),
                    fontSize: 12,
                    minWidth: fieldWidth,
                    inputScope: "\(scope).\(index)",
                    onEditingChanged: { editing in
                        if editing {
                            editingAlgorithm = resolveAlgorithm()
                        } else {
                            editingAlgorithm = nil
                        }
                        onEditingChanged(editing)
                    }
                )
                .frame(width: fieldWidth, height: 25)
                .disabled(!canEdit)
                if usesExposureStops {
                    Text("EV")
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                        .accessibilityHidden(true)
                }
            }
            .id("\(scope).\(index).\(horizontal)")
        } else {
            let readout = hoverReadoutText(horizontal: horizontal)
            HStack(spacing: 5) {
                Text(title)
                    .font(.system(size: 12))
                    .foregroundStyle(.secondary.opacity(0.75))
                    .lineLimit(1)
                Text(readout)
                    .font(.system(size: 12, design: .monospaced))
                    .monospacedDigit()
                    .foregroundStyle(.secondary.opacity(0.7))
                    .frame(width: fieldWidth - 12, alignment: .trailing)
                    .padding(.horizontal, 6)
                    .frame(width: fieldWidth, height: 25)
                    .background(Color(nsColor: NSColor(calibratedWhite: 0.13, alpha: 0.55)), in: RoundedRectangle(cornerRadius: 4))
                    .overlay(
                        RoundedRectangle(cornerRadius: 4)
                            .strokeBorder(Color.white.opacity(0.14), lineWidth: 1)
                    )
                    .accessibilityElement(children: .ignore)
                    .accessibilityLabel(L10n.format("%@数值", title))
                    .accessibilityValue(readout)
                    .accessibilityIdentifier(id)
                if usesExposureStops {
                    Text("EV")
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary.opacity(0.6))
                        .accessibilityHidden(true)
                }
            }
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
        return String(Int((norm * 255.0).rounded()))
    }
}
