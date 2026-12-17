import AppKit
import CoreGraphics
import RawLabKit
import RawLabNative
import SwiftUI
import UniformTypeIdentifiers

struct ScopesPanel: View {
    @Bindable var model: EditorModel
    @Environment(\.locale) private var localizationLocale
    @State private var draggedCard: ScopeCardKind?
    @State private var cachedGeneration: UInt64 = 0
    @State private var cachedSide: ScopeComparisonSide = .after
    @State private var waveformImage: CGImage?
    @State private var paradeImage: CGImage?
    @State private var vectorscopeImage: CGImage?

    private var expanded: Bool { model.scopesPanelExpanded }
    private var canInteract: Bool { model.result != nil && model.geometryDraft == nil }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            headerRow
            if expanded {
                if !canInteract {
                    Text(L10n.text(model.geometryDraft != nil ? "几何编辑期间暂不显示示波器" : "打开照片后显示示波器"))
                        .font(.caption2)
                        .foregroundStyle(.secondary)
                        .padding(.vertical, 4)
                } else {
                    anchorStrip
                    VStack(spacing: 5) {
                        ForEach(Array(model.orderedScopeCards.enumerated()), id: \.element) { index, kind in
                            scopeCard(kind, index: index, total: model.orderedScopeCards.count)
                        }
                    }
                    .padding(.bottom, 2)
                }
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 6)
        .onChange(of: model.scopesSnapshot?.generation) { _, _ in
            rebuildTraceImagesIfNeeded()
        }
        .onChange(of: model.scopesSnapshot?.side) { _, _ in
            rebuildTraceImagesIfNeeded()
        }
        .onAppear {
            rebuildTraceImagesIfNeeded()
        }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("scopes.panel")
    }

    private var headerRow: some View {
        HStack(spacing: 6) {
            Button {
                model.setScopesPanelExpanded(!expanded)
            } label: {
                HStack(spacing: 4) {
                    Image(systemName: expanded ? "chevron.down" : "chevron.right")
                        .font(.system(size: 9, weight: .semibold))
                        .foregroundStyle(.secondary)
                        .frame(width: 11)
                    Text(L10n.text("专业示波器"))
                        .font(.system(size: 12, weight: .semibold))
                        .lineLimit(1)
                    if !expanded && !model.inspection.anchors.isEmpty {
                        Text("(\(model.inspection.anchors.count))")
                            .font(.caption2.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                }
                .frame(minHeight: 24)
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .help(L10n.text(expanded ? "收起示波器" : "展开示波器"))
            .accessibilityLabel(L10n.text(expanded ? "收起示波器" : "展开示波器"))
            .accessibilityValue(L10n.text(expanded ? "已展开" : "已收起"))
            .accessibilityIdentifier("scopes.toggle")

            Spacer(minLength: 4)

            if expanded {
                Picker(L10n.text("采样来源"), selection: Binding(
                    get: { model.effectiveScopesSide },
                    set: { model.setScopesComparisonSide($0) }
                )) {
                    Text(L10n.text("调整前")).tag(ScopeComparisonSide.before)
                        .disabled(!model.scopesCanShowBefore)
                    Text(L10n.text("调整后")).tag(ScopeComparisonSide.after)
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .controlSize(.mini)
                .frame(width: 112)
                .disabled(!canInteract)
                .help(L10n.text("切换示波器分析调整前或调整后画面"))
                .accessibilityIdentifier("scopes.sidePicker")

                Toggle(isOn: Binding(
                    get: { model.inspection.pinModeEnabled },
                    set: { enabled in
                        if enabled { model.inspection.monitorEnabled = true }
                        model.inspection.pinModeEnabled = enabled
                    }
                )) {
                    Image(systemName: "plus.viewfinder")
                }
                .toggleStyle(.button)
                .buttonStyle(.borderless)
                .foregroundStyle(model.inspection.pinModeEnabled ? Color.yellow : Color.secondary)
                .help(L10n.text("点选添加锚点"))
                .accessibilityLabel(L10n.text("点选添加锚点"))
                .accessibilityIdentifier("scopes.pinMode")
                .disabled(!canInteract || !model.inspection.canPinMore)
            }
        }
    }

    private var anchorStrip: some View {
        let anchors = model.scopeAnchorDisplayInfo()
        let live = model.scopesSnapshot?.liveProbe
        return HStack(spacing: 6) {
            if let live, live.valid {
                HStack(spacing: 4) {
                    Circle()
                        .fill(Color(red: Double(live.r), green: Double(live.g), blue: Double(live.b)))
                        .frame(width: 8, height: 8)
                        .overlay(Circle().stroke(.white.opacity(0.45), lineWidth: 0.75))
                    Text(String(format: "Y' %.0f%%", live.luma * 100))
                        .font(.caption2.monospacedDigit())
                        .foregroundStyle(.secondary)
                }
                .accessibilityIdentifier("scopes.liveReadout")
            } else {
                Text("Y' --%")
                    .font(.caption2.monospacedDigit())
                    .foregroundStyle(.tertiary)
                    .accessibilityIdentifier("scopes.liveReadout")
            }

            Spacer(minLength: 4)

            if !anchors.isEmpty {
                ScrollView(.horizontal, showsIndicators: false) {
                    HStack(spacing: 4) {
                        ForEach(anchors, id: \.id) { entry in
                            anchorChip(index: entry.index, id: entry.id, selected: entry.selected, probe: entry.probe)
                        }
                    }
                }
                Button {
                    model.inspection.clearAnchors()
                } label: {
                    Image(systemName: "xmark.circle")
                        .font(.system(size: 10))
                        .foregroundStyle(.secondary)
                }
                .buttonStyle(.borderless)
                .help(L10n.text("清除锚点"))
                .accessibilityLabel(L10n.text("清除锚点"))
                .accessibilityIdentifier("scopes.clearAnchors")
            } else {
                Text(L10n.text("最多固定 4 个颜色锚点"))
                    .font(.caption2)
                    .foregroundStyle(.tertiary)
                    .lineLimit(1)
                    .truncationMode(.tail)
            }
        }
        .frame(minHeight: 20)
    }

    private func anchorChip(index: Int, id: UUID, selected: Bool, probe: ScopeProbeLocus?) -> some View {
        HStack(spacing: 3) {
            Button {
                model.inspection.selectedAnchorID = id
            } label: {
                HStack(spacing: 3) {
                    if let probe, probe.valid {
                        Circle()
                            .fill(Color(red: Double(probe.r), green: Double(probe.g), blue: Double(probe.b)))
                            .frame(width: 7, height: 7)
                            .overlay(Circle().stroke(.white.opacity(0.45), lineWidth: 0.6))
                    }
                    Text("\(index)")
                        .font(.system(size: 10, weight: .bold).monospacedDigit())
                        .foregroundStyle(selected ? .yellow : .primary)
                        .fixedSize()
                }
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("scopes.anchor.\(index)")
            .accessibilityAddTraits(selected ? .isSelected : [])

            Button {
                model.inspection.removeAnchor(id: id)
            } label: {
                Image(systemName: "xmark")
                    .font(.system(size: 7.5, weight: .semibold))
                    .foregroundStyle(.secondary)
            }
            .buttonStyle(.borderless)
            .help(L10n.text("移除"))
            .accessibilityLabel(L10n.format("移除锚点 %d", index))
            .accessibilityIdentifier("scopes.anchor.\(index).remove")
        }
        .padding(.horizontal, 5)
        .padding(.vertical, 2)
        .background(selected ? Color.yellow.opacity(0.14) : Color.black.opacity(0.24), in: RoundedRectangle(cornerRadius: 4))
        .overlay(
            RoundedRectangle(cornerRadius: 4)
                .stroke(selected ? Color.yellow.opacity(0.55) : Color.white.opacity(0.10), lineWidth: 1)
        )
    }

    @ViewBuilder
    private func scopeCard(_ kind: ScopeCardKind, index: Int, total: Int) -> some View {
        let collapsed = model.isScopeCardCollapsed(kind)
        VStack(alignment: .leading, spacing: 4) {
            HStack(spacing: 6) {
                Button {
                    model.toggleScopeCardCollapsed(kind)
                } label: {
                    HStack(spacing: 4) {
                        Image(systemName: collapsed ? "chevron.right" : "chevron.down")
                            .font(.system(size: 8.5, weight: .semibold))
                            .foregroundStyle(.secondary)
                            .frame(width: 10)
                        Text(L10n.text(kind.titleKey))
                            .font(.system(size: 11, weight: .semibold))
                            .lineLimit(1)
                    }
                    .frame(minHeight: 20)
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityIdentifier("\(kind.accessibilityIdentifier).toggle")
                .accessibilityValue(L10n.text(collapsed ? "已收起" : "已展开"))

                Spacer(minLength: 4)

                HStack(spacing: 2) {
                    Button {
                        model.moveScopeCard(kind, offset: -1)
                    } label: {
                        Image(systemName: "arrow.up")
                            .font(.system(size: 9, weight: .semibold))
                            .frame(width: 16, height: 16)
                    }
                    .buttonStyle(.borderless)
                    .disabled(index == 0)
                    .help(L10n.text("上移示波器卡片"))
                    .accessibilityLabel(L10n.text("上移示波器卡片"))
                    .accessibilityIdentifier("\(kind.accessibilityIdentifier).moveUp")

                    Button {
                        model.moveScopeCard(kind, offset: 1)
                    } label: {
                        Image(systemName: "arrow.down")
                            .font(.system(size: 9, weight: .semibold))
                            .frame(width: 16, height: 16)
                    }
                    .buttonStyle(.borderless)
                    .disabled(index >= total - 1)
                    .help(L10n.text("下移示波器卡片"))
                    .accessibilityLabel(L10n.text("下移示波器卡片"))
                    .accessibilityIdentifier("\(kind.accessibilityIdentifier).moveDown")
                }
                .foregroundStyle(.secondary)
            }
            .padding(.horizontal, 8)
            .padding(.top, 5)
            .padding(.bottom, collapsed ? 5 : 0)

            if !collapsed {
                scopePlot(kind)
                    .padding(.horizontal, 6)
                    .padding(.bottom, 6)
            }
        }
        .background(Color.black.opacity(0.24), in: RoundedRectangle(cornerRadius: 4))
        .overlay(
            RoundedRectangle(cornerRadius: 4)
                .stroke(draggedCard == kind ? Color.yellow.opacity(0.5) : Color.white.opacity(0.08), lineWidth: 1)
        )
        .onDrag {
            draggedCard = kind
            return NSItemProvider(object: kind.rawValue as NSString)
        }
        .onDrop(
            of: [UTType.text],
            delegate: ScopeCardDropDelegate(
                target: kind,
                draggedCard: $draggedCard,
                onMoveBefore: { source, target in
                    model.moveScopeCard(source, before: target)
                }
            )
        )
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier(kind.accessibilityIdentifier)
    }

    @ViewBuilder
    private func scopePlot(_ kind: ScopeCardKind) -> some View {
        let loci = activeScopeLoci
        switch kind {
        case .lumaWaveform:
            LumaWaveformScopePlot(
                traceImage: waveformImage,
                colStats: model.scopesSnapshot?.waveformColStats ?? [],
                loci: loci
            )
            .frame(height: 60)
            .background(Color.black.opacity(0.45), in: RoundedRectangle(cornerRadius: 3))
            .accessibilityIdentifier("scopes.plot.waveform")

        case .rgbParade:
            RGBParadeScopePlot(
                traceImage: paradeImage,
                loci: loci
            )
            .frame(height: 60)
            .background(Color.black.opacity(0.45), in: RoundedRectangle(cornerRadius: 3))
            .accessibilityIdentifier("scopes.plot.parade")

        case .vectorscope:
            VectorscopeScopePlot(
                traceImage: vectorscopeImage,
                targets: model.scopesSnapshot?.vectorscopeTargets ?? [],
                skinLineStart: model.scopesSnapshot?.skinLineStart ?? CGPoint(x: 0.5, y: 0.5),
                skinLineEnd: model.scopesSnapshot?.skinLineEnd ?? CGPoint(x: 0.5, y: 0.5),
                loci: loci
            )
            .frame(height: 100)
            .background(Color.black.opacity(0.45), in: RoundedRectangle(cornerRadius: 3))
            .accessibilityIdentifier("scopes.plot.vectorscope")
        }
    }

    private var activeScopeLoci: [ToneCurveScopeLocus] {
        model.toneCurveScopeLoci
    }

    private func rebuildTraceImagesIfNeeded() {
        guard let snapshot = model.scopesSnapshot else {
            waveformImage = nil
            paradeImage = nil
            vectorscopeImage = nil
            cachedGeneration = 0
            return
        }
        if cachedGeneration == snapshot.generation && cachedSide == snapshot.side {
            return
        }
        cachedGeneration = snapshot.generation
        cachedSide = snapshot.side
        waveformImage = ScopeTraceImageRenderer.makeLumaWaveformImage(snapshot: snapshot)
        paradeImage = ScopeTraceImageRenderer.makeRGBParadeImage(snapshot: snapshot)
        vectorscopeImage = ScopeTraceImageRenderer.makeVectorscopeImage(snapshot: snapshot)
    }
}

private struct ScopeCardDropDelegate: DropDelegate {
    let target: ScopeCardKind
    @Binding var draggedCard: ScopeCardKind?
    let onMoveBefore: (ScopeCardKind, ScopeCardKind) -> Void

    func performDrop(info: DropInfo) -> Bool {
        draggedCard = nil
        return true
    }

    func dropEntered(info: DropInfo) {
        guard let source = draggedCard, source != target else { return }
        onMoveBefore(source, target)
    }
}

private struct LumaWaveformScopePlot: View {
    let traceImage: CGImage?
    let colStats: [ScopeWaveformColumnStats]
    let loci: [ToneCurveScopeLocus]

    var body: some View {
        Canvas { context, size in
            let plotRect = CGRect(x: 22, y: 4, width: max(1, size.width - 26), height: max(1, size.height - 8))
            if let traceImage {
                context.draw(Image(decorative: traceImage, scale: 1), in: plotRect)
            }

            // IRE / % graticule
            let levels: [(Double, String)] = [(1.0, "100"), (0.75, "75"), (0.50, "50"), (0.25, "25"), (0.0, "0")]
            for (level, label) in levels {
                let y = plotRect.maxY - CGFloat(level) * plotRect.height
                var line = Path()
                line.move(to: CGPoint(x: plotRect.minX, y: y))
                line.addLine(to: CGPoint(x: plotRect.maxX, y: y))
                context.stroke(line, with: .color(.white.opacity(level == 0 || level == 1 ? 0.16 : 0.08)), lineWidth: 0.75)
                let txt = Text(label)
                    .font(.system(size: 8.5, weight: .regular).monospacedDigit())
                    .foregroundColor(Color.white.opacity(0.48))
                context.draw(txt, at: CGPoint(x: 19, y: y), anchor: .trailing)
            }

            // Subtle median trace from column stats
            if colStats.count >= 2 {
                var medianPath = Path()
                for (i, stat) in colStats.enumerated() {
                    let nx = CGFloat(i) / CGFloat(colStats.count - 1)
                    let px = plotRect.minX + nx * plotRect.width
                    let py = plotRect.maxY - CGFloat(min(1, max(0, stat.p50Luma))) * plotRect.height
                    if i == 0 { medianPath.move(to: CGPoint(x: px, y: py)) }
                    else { medianPath.addLine(to: CGPoint(x: px, y: py)) }
                }
                context.stroke(medianPath, with: .color(.white.opacity(0.18)), style: StrokeStyle(lineWidth: 0.8, dash: [2, 2]))
            }

            // Live probe + pinned anchors
            for locus in loci {
                let px = plotRect.minX + CGFloat(min(1, max(0, locus.probe.waveformX))) * plotRect.width
                let py = plotRect.maxY - CGFloat(min(1, max(0, locus.probe.waveformY))) * plotRect.height
                ScopeLocusOverlay.drawMarker(context: &context, center: CGPoint(x: px, y: py), plotRect: plotRect, locus: locus)
            }
        }
        .accessibilityHidden(true)
    }
}

private struct RGBParadeScopePlot: View {
    let traceImage: CGImage?
    let loci: [ToneCurveScopeLocus]

    var body: some View {
        Canvas { context, size in
            let plotRect = CGRect(x: 22, y: 4, width: max(1, size.width - 26), height: max(1, size.height - 8))
            if let traceImage {
                context.draw(Image(decorative: traceImage, scale: 1), in: plotRect)
            }

            for level in [0.0, 0.5, 1.0] {
                let y = plotRect.maxY - CGFloat(level) * plotRect.height
                var line = Path()
                line.move(to: CGPoint(x: plotRect.minX, y: y))
                line.addLine(to: CGPoint(x: plotRect.maxX, y: y))
                context.stroke(line, with: .color(.white.opacity(level == 0.5 ? 0.08 : 0.14)), lineWidth: 0.75)
                let label = level == 1.0 ? "100" : (level == 0.5 ? "50" : "0")
                context.draw(
                    Text(label).font(.system(size: 8.5).monospacedDigit()).foregroundColor(.white.opacity(0.45)),
                    at: CGPoint(x: 19, y: y),
                    anchor: .trailing
                )
            }

            let channelWidth = plotRect.width / 3.0
            let channelMeta: [(String, Color)] = [
                ("R", Color(red: 0.95, green: 0.42, blue: 0.40)),
                ("G", Color(red: 0.44, green: 0.86, blue: 0.50)),
                ("B", Color(red: 0.42, green: 0.65, blue: 0.98)),
            ]
            for (idx, meta) in channelMeta.enumerated() {
                let subMinX = plotRect.minX + CGFloat(idx) * channelWidth
                if idx > 0 {
                    var sep = Path()
                    sep.move(to: CGPoint(x: subMinX, y: plotRect.minY))
                    sep.addLine(to: CGPoint(x: subMinX, y: plotRect.maxY))
                    context.stroke(sep, with: .color(.white.opacity(0.14)), lineWidth: 0.75)
                }
                context.draw(
                    Text(meta.0).font(.system(size: 8.5, weight: .bold)).foregroundColor(meta.1.opacity(0.9)),
                    at: CGPoint(x: subMinX + 4, y: plotRect.minY + 6),
                    anchor: .topLeading
                )
            }

            for locus in loci {
                let ys = [locus.probe.paradeR, locus.probe.paradeG, locus.probe.paradeB]
                for (chIdx, chY) in ys.enumerated() {
                    let subRect = CGRect(
                        x: plotRect.minX + CGFloat(chIdx) * channelWidth,
                        y: plotRect.minY,
                        width: channelWidth,
                        height: plotRect.height
                    )
                    let px = subRect.minX + CGFloat(min(1, max(0, locus.probe.paradeX))) * subRect.width
                    let py = subRect.maxY - CGFloat(min(1, max(0, chY))) * subRect.height
                    ScopeLocusOverlay.drawMarker(
                        context: &context,
                        center: CGPoint(x: px, y: py),
                        plotRect: subRect,
                        locus: locus,
                        compact: true
                    )
                }
            }
        }
        .accessibilityHidden(true)
    }
}

private struct VectorscopeScopePlot: View {
    let traceImage: CGImage?
    let targets: [ScopeVectorscopeTarget]
    let skinLineStart: CGPoint
    let skinLineEnd: CGPoint
    let loci: [ToneCurveScopeLocus]

    var body: some View {
        Canvas { context, size in
            let side = max(24, min(size.width - 24, size.height - 18))
            let scopeRect = CGRect(
                x: (size.width - side) * 0.5,
                y: (size.height - side) * 0.5,
                width: side,
                height: side
            )

            // Clip trace inside circular graticule
            context.drawLayer { layer in
                layer.clip(to: Path(ellipseIn: scopeRect))
                if let traceImage {
                    layer.draw(Image(decorative: traceImage, scale: 1), in: scopeRect)
                }
            }

            // 100% outer circle & 75% inner circle
            context.stroke(Path(ellipseIn: scopeRect), with: .color(.white.opacity(0.18)), lineWidth: 1)
            let inset75 = scopeRect.width * 0.125
            let innerRect = scopeRect.insetBy(dx: inset75, dy: inset75)
            context.stroke(Path(ellipseIn: innerRect), with: .color(.white.opacity(0.10)), style: StrokeStyle(lineWidth: 0.75, dash: [3, 3]))

            // Crosshairs
            var axes = Path()
            axes.move(to: CGPoint(x: scopeRect.minX, y: scopeRect.midY))
            axes.addLine(to: CGPoint(x: scopeRect.maxX, y: scopeRect.midY))
            axes.move(to: CGPoint(x: scopeRect.midX, y: scopeRect.minY))
            axes.addLine(to: CGPoint(x: scopeRect.midX, y: scopeRect.maxY))
            context.stroke(axes, with: .color(.white.opacity(0.10)), lineWidth: 0.75)

            // 123 deg skin-tone line
            let sx0 = scopeRect.minX + skinLineStart.x * scopeRect.width
            let sy0 = scopeRect.minY + skinLineStart.y * scopeRect.height
            let sx1 = scopeRect.minX + skinLineEnd.x * scopeRect.width
            let sy1 = scopeRect.minY + skinLineEnd.y * scopeRect.height
            var skinPath = Path()
            skinPath.move(to: CGPoint(x: sx0, y: sy0))
            skinPath.addLine(to: CGPoint(x: sx1, y: sy1))
            context.stroke(
                skinPath,
                with: .color(Color(red: 0.94, green: 0.70, blue: 0.50).opacity(0.55)),
                style: StrokeStyle(lineWidth: 1, dash: [3, 2])
            )

            // Rec.709 75% and 100% target boxes
            let targetColors: [Color] = [
                Color(red: 0.95, green: 0.38, blue: 0.36),
                Color(red: 0.92, green: 0.85, blue: 0.35),
                Color(red: 0.40, green: 0.88, blue: 0.46),
                Color(red: 0.39, green: 0.84, blue: 0.86),
                Color(red: 0.42, green: 0.62, blue: 0.98),
                Color(red: 0.86, green: 0.45, blue: 0.88),
            ]
            for (idx, target) in targets.enumerated() {
                let color = targetColors.indices.contains(idx) ? targetColors[idx] : .white
                let p75 = CGPoint(
                    x: scopeRect.minX + CGFloat(target.x75) * scopeRect.width,
                    y: scopeRect.minY + CGFloat(target.y75) * scopeRect.height
                )
                let p100 = CGPoint(
                    x: scopeRect.minX + CGFloat(target.x100) * scopeRect.width,
                    y: scopeRect.minY + CGFloat(target.y100) * scopeRect.height
                )
                let box75 = CGRect(x: p75.x - 3, y: p75.y - 3, width: 6, height: 6)
                context.stroke(Path(box75), with: .color(color.opacity(0.75)), lineWidth: 1)
                let tick100 = CGRect(x: p100.x - 1.5, y: p100.y - 1.5, width: 3, height: 3)
                context.stroke(Path(tick100), with: .color(color.opacity(0.45)), lineWidth: 0.75)

                let dx = p75.x - scopeRect.midX
                let dy = p75.y - scopeRect.midY
                let len = max(1, hypot(dx, dy))
                let labelPos = CGPoint(x: p75.x + (dx / len) * 11.5, y: p75.y + (dy / len) * 11.5)
                context.draw(
                    Text(target.label).font(.system(size: 8, weight: .semibold)).foregroundColor(color.opacity(0.85)),
                    at: labelPos,
                    anchor: .center
                )
            }

            // Live probe + pinned anchors
            for locus in loci {
                let px = scopeRect.minX + CGFloat(min(1, max(0, locus.probe.vectorscopeX))) * scopeRect.width
                let py = scopeRect.minY + CGFloat(min(1, max(0, locus.probe.vectorscopeY))) * scopeRect.height
                ScopeLocusOverlay.drawMarker(context: &context, center: CGPoint(x: px, y: py), plotRect: scopeRect, locus: locus)
            }
        }
        .accessibilityHidden(true)
    }
}

private enum ScopeLocusOverlay {
    static func drawMarker(
        context: inout GraphicsContext,
        center: CGPoint,
        plotRect: CGRect,
        locus: ToneCurveScopeLocus,
        compact: Bool = false
    ) {
        guard center.x.isFinite, center.y.isFinite else { return }
        if locus.isLive {
            let cyan = Color(red: 0.39, green: 0.80, blue: 0.84)
            let radius: CGFloat = compact ? 3.5 : 4.5
            let ring = Path(ellipseIn: CGRect(x: center.x - radius, y: center.y - radius, width: radius * 2, height: radius * 2))
            context.stroke(ring, with: .color(.black.opacity(0.85)), lineWidth: 2.2)
            context.stroke(ring, with: .color(cyan), lineWidth: 1.4)
            if !compact {
                var hair = Path()
                hair.move(to: CGPoint(x: max(plotRect.minX, center.x - 9), y: center.y))
                hair.addLine(to: CGPoint(x: max(plotRect.minX, center.x - radius - 1), y: center.y))
                hair.move(to: CGPoint(x: min(plotRect.maxX, center.x + radius + 1), y: center.y))
                hair.addLine(to: CGPoint(x: min(plotRect.maxX, center.x + 9), y: center.y))
                context.stroke(hair, with: .color(cyan.opacity(0.65)), lineWidth: 0.9)
            }
        } else {
            let radius: CGFloat = compact ? (locus.isSelected ? 5.5 : 4.5) : (locus.isSelected ? 6.8 : 5.8)
            let rect = CGRect(x: center.x - radius, y: center.y - radius, width: radius * 2, height: radius * 2)
            let circle = Path(ellipseIn: rect)
            context.fill(circle, with: .color(locus.isSelected ? .yellow : Color(white: 0.14).opacity(0.94)))
            context.stroke(circle, with: .color(locus.isSelected ? .black.opacity(0.9) : .white.opacity(0.92)), lineWidth: 1.2)
            if !locus.badgeText.isEmpty {
                let text = Text(locus.badgeText)
                    .font(.system(size: compact ? 7 : 8, weight: .bold).monospacedDigit())
                    .foregroundColor(locus.isSelected ? .black : .white)
                context.draw(text, at: center, anchor: .center)
            }
        }
    }
}

enum ScopeTraceImageRenderer {
    static func makeLumaWaveformImage(snapshot: ScopesSnapshot) -> CGImage? {
        let cols = snapshot.waveformCols
        let rows = snapshot.waveformRows
        guard cols > 0, rows > 0, snapshot.lumaWaveform.count >= cols * rows else { return nil }

        var rgba = Data(count: cols * rows * 4)
        rgba.withUnsafeMutableBytes { raw in
            guard let ptr = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return }
            for outRow in 0..<rows {
                // Core buffer row 0 = 0.0 (bottom), row rows-1 = 1.0 (top). CGImage row 0 is top.
                let srcRow = rows - 1 - outRow
                let srcBase = srcRow * cols
                let dstBase = outRow * cols * 4
                for col in 0..<cols {
                    let v = snapshot.lumaWaveform[srcBase + col]
                    if v <= 0 { continue }
                    let lifted = powf(min(1, max(0, v)), 0.45)
                    let off = dstBase + col * 4
                    ptr[off] = UInt8(min(255, Int((40 + 185 * lifted).rounded())))
                    ptr[off + 1] = UInt8(min(255, Int((155 + 100 * lifted).rounded())))
                    ptr[off + 2] = UInt8(min(255, Int((70 + 145 * lifted).rounded())))
                    ptr[off + 3] = UInt8(min(255, Int((90 + 165 * lifted).rounded())))
                }
            }
        }
        return makeCGImage(rgba: rgba, width: cols, height: rows)
    }

    static func makeRGBParadeImage(snapshot: ScopesSnapshot) -> CGImage? {
        let cols = snapshot.paradeCols
        let rows = snapshot.paradeRows
        let totalCols = cols * 3
        guard cols > 0, rows > 0,
              snapshot.paradeR.count >= cols * rows,
              snapshot.paradeG.count >= cols * rows,
              snapshot.paradeB.count >= cols * rows else { return nil }

        var rgba = Data(count: totalCols * rows * 4)
        rgba.withUnsafeMutableBytes { raw in
            guard let ptr = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return }
            for outRow in 0..<rows {
                let srcRow = rows - 1 - outRow
                let srcBase = srcRow * cols
                let dstRowBase = outRow * totalCols * 4
                for col in 0..<cols {
                    let vr = snapshot.paradeR[srcBase + col]
                    if vr > 0 {
                        let lifted = powf(min(1, max(0, vr)), 0.45)
                        let off = dstRowBase + col * 4
                        ptr[off] = UInt8(min(255, Int((185 + 70 * lifted).rounded())))
                        ptr[off + 1] = UInt8(min(255, Int((58 + 140 * lifted).rounded())))
                        ptr[off + 2] = UInt8(min(255, Int((55 + 135 * lifted).rounded())))
                        ptr[off + 3] = UInt8(min(255, Int((95 + 160 * lifted).rounded())))
                    }

                    let vg = snapshot.paradeG[srcBase + col]
                    if vg > 0 {
                        let lifted = powf(min(1, max(0, vg)), 0.45)
                        let off = dstRowBase + (cols + col) * 4
                        ptr[off] = UInt8(min(255, Int((55 + 145 * lifted).rounded())))
                        ptr[off + 1] = UInt8(min(255, Int((175 + 80 * lifted).rounded())))
                        ptr[off + 2] = UInt8(min(255, Int((78 + 130 * lifted).rounded())))
                        ptr[off + 3] = UInt8(min(255, Int((95 + 160 * lifted).rounded())))
                    }

                    let vb = snapshot.paradeB[srcBase + col]
                    if vb > 0 {
                        let lifted = powf(min(1, max(0, vb)), 0.45)
                        let off = dstRowBase + (cols * 2 + col) * 4
                        ptr[off] = UInt8(min(255, Int((60 + 135 * lifted).rounded())))
                        ptr[off + 1] = UInt8(min(255, Int((125 + 105 * lifted).rounded())))
                        ptr[off + 2] = UInt8(min(255, Int((205 + 50 * lifted).rounded())))
                        ptr[off + 3] = UInt8(min(255, Int((95 + 160 * lifted).rounded())))
                    }
                }
            }
        }
        return makeCGImage(rgba: rgba, width: totalCols, height: rows)
    }

    static func makeVectorscopeImage(snapshot: ScopesSnapshot) -> CGImage? {
        let size = snapshot.vectorscopeSize
        guard size > 0, snapshot.vectorscope.count >= size * size else { return nil }

        var rgba = Data(count: size * size * 4)
        let invScale: Float = 1.0 / 0.8
        rgba.withUnsafeMutableBytes { raw in
            guard let ptr = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return }
            for y in 0..<size {
                let ny = (Float(y) + 0.5) / Float(size)
                let cr = (0.5 - ny) * invScale
                let rowBase = y * size
                for x in 0..<size {
                    let v = snapshot.vectorscope[rowBase + x]
                    if v <= 0 { continue }
                    let nx = (Float(x) + 0.5) / Float(size)
                    let cb = (nx - 0.5) * invScale
                    let lifted = powf(min(1, max(0, v)), 0.42)

                    // Rec.709 YCbCr -> RGB chromatic tint centered around Y=0.72
                    let yBase: Float = 0.72
                    let rChroma = min(1, max(0, yBase + 1.5748 * cr))
                    let gChroma = min(1, max(0, yBase - 0.1873 * cb - 0.4681 * cr))
                    let bChroma = min(1, max(0, yBase + 1.8556 * cb))
                    let whiteMix = 0.15 + 0.55 * lifted
                    let r = rChroma * (1 - whiteMix * 0.35) + whiteMix * 0.35
                    let g = gChroma * (1 - whiteMix * 0.35) + whiteMix * 0.35
                    let b = bChroma * (1 - whiteMix * 0.35) + whiteMix * 0.35

                    let off = (rowBase + x) * 4
                    ptr[off] = UInt8(min(255, Int((r * 255).rounded())))
                    ptr[off + 1] = UInt8(min(255, Int((g * 255).rounded())))
                    ptr[off + 2] = UInt8(min(255, Int((b * 255).rounded())))
                    ptr[off + 3] = UInt8(min(255, Int((115 + 140 * lifted).rounded())))
                }
            }
        }
        return makeCGImage(rgba: rgba, width: size, height: size)
    }

    private static func makeCGImage(rgba: Data, width: Int, height: Int) -> CGImage? {
        guard let space = CGColorSpace(name: CGColorSpace.sRGB),
              let provider = CGDataProvider(data: rgba as CFData) else {
            return nil
        }
        let info = CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.last.rawValue)
        return CGImage(
            width: width,
            height: height,
            bitsPerComponent: 8,
            bitsPerPixel: 32,
            bytesPerRow: width * 4,
            space: space,
            bitmapInfo: info,
            provider: provider,
            decode: nil,
            shouldInterpolate: true,
            intent: .defaultIntent
        )
    }
}
