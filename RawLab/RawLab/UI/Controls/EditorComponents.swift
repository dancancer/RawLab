import RawLabKit
import SwiftUI
import UIKit

struct FilmLabel: View {
    @Environment(\.locale) private var localizationLocale
    @ScaledMetric(relativeTo: .caption) private var labelHeight = 30.0
    @ScaledMetric(relativeTo: .caption) private var minimumWidth = 82.0
    @ScaledMetric(relativeTo: .caption) private var bundledLookWidth = 138.0
    @ScaledMetric(relativeTo: .caption) private var bundledLookLabelHeight = 34.0
    let name: String
    let artworkName: String?
    let neutral: Bool
    let selected: Bool
    let imageSize: CGFloat
    var colorNotice: String? = nil
    var isCompatibility = false

    var body: some View {
        let _ = localizationLocale
        let isBundledLook = BundledLook.all.contains(where: { $0.name == name })
        let itemWidth = max(minimumWidth, imageSize + 18,
                            isBundledLook ? bundledLookWidth : 0)
        VStack(spacing: 6) {
            Group {
                if let artworkName, let image = Self.artwork[artworkName] {
                    Image(uiImage: image).resizable().scaledToFit()
                } else {
                    Image(systemName: neutral ? "circle.lefthalf.filled" : "camera.filters")
                        .font(.largeTitle).foregroundStyle(.secondary)
                }
            }
            .frame(width: imageSize, height: imageSize)
            .clipShape(RoundedRectangle(cornerRadius: 4))
            .overlay(alignment: .topTrailing) {
                if isCompatibility {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .font(.caption).foregroundStyle(.yellow)
                        .padding(3).background(.black.opacity(0.85), in: RoundedRectangle(cornerRadius: 3))
                        .padding(2)
                }
            }
            VStack(spacing: 1) {
                Text(name).font(.caption).lineLimit(colorNotice == nil ? 2 : 1)
                    .multilineTextAlignment(.center)
                if let colorNotice { Text(colorNotice).font(.caption2).foregroundStyle(.secondary).lineLimit(1) }
            }.frame(width: itemWidth - 12, height: isBundledLook ? bundledLookLabelHeight : labelHeight)
        }
        .padding(6)
        .frame(width: itemWidth)
        .foregroundStyle(selected ? Color.yellow : Color.primary)
        .background(selected ? Color.yellow.opacity(0.08) : .clear, in: RoundedRectangle(cornerRadius: 6))
        .overlay { RoundedRectangle(cornerRadius: 6).strokeBorder(selected ? Color.yellow : .clear, lineWidth: 1) }
        .accessibilityHidden(true)
    }

    private static let artwork: [String: UIImage] = {
        var images: [String: UIImage] = [:]
        for name in FilmPresentation.artworkNames.values {
            if let url = Bundle.main.url(forResource: name, withExtension: "png")
                ?? Bundle.main.url(forResource: name, withExtension: "png", subdirectory: "BundledLooks/Artwork"),
               let image = UIImage(contentsOfFile: url.path) {
                images[name] = image
            }
        }
        return images
    }()
}

struct FloatingHistogram: View {
    @Environment(\.locale) private var localizationLocale
    @Environment(\.dynamicTypeSize) private var dynamicTypeSize
    let histogram: Sony2FujiProcessor.RGBHistogram?
    let showingBefore: Bool
    let availableSize: CGSize
    @Binding var expanded: Bool
    var hdr: HDRStatistics? = nil
    var headroom: Double = 1
    var luminanceCursor: Double? = nil
    var sourceLabelOverride: String? = nil
    var identifierPrefix: String = "editor.histogram"

    private var source: String { sourceLabelOverride ?? L10n.text(showingBefore ? "调整前" : "调整后") }
    private var title: String { L10n.text(hdr == nil ? "RGB 直方图" : "HDR 亮度直方图") }
    private var usesPopover: Bool { dynamicTypeSize.isAccessibilitySize || availableSize.height < 160 }
    private var inlineExpanded: Bool { expanded && !usesPopover }

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 0) {
            Button { expanded.toggle() } label: {
                HStack(spacing: 12) {
                    Image(systemName: "chart.bar.xaxis")
                    if inlineExpanded { Spacer(minLength: 0) }
                    Image(systemName: expanded ? "chevron.up" : "chevron.down")
                }
                .font(.caption)
                .dynamicTypeSize(...DynamicTypeSize.xxxLarge)
                .padding(.horizontal, 12)
                .frame(height: 44)
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .accessibilityLabel(title)
            .accessibilityValue(([expanded ? L10n.text("已展开") : L10n.text("已收起"), source]
                + (histogram == nil && hdr == nil ? [L10n.text("统计不可用")] : [])).joined(separator: ", "))
            .accessibilityHint(L10n.text(expanded ? "收起直方图" : "展开直方图"))
            .accessibilityIdentifier(identifierPrefix)
            if inlineExpanded {
                contents(graphHeight: 54).padding(.horizontal, 12).padding(.bottom, 12)
            }
        }
        .frame(width: inlineExpanded ? nil : 76)
        .foregroundStyle(.white)
        .background(.black.opacity(0.65), in: RoundedRectangle(cornerRadius: 8))
        .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(.white.opacity(0.12), lineWidth: 1) }
        // 短画布或辅助字号无法容纳图表时，完整内容在原生浮层中展开。
        .popover(isPresented: Binding(get: { expanded && usesPopover }, set: { expanded = $0 }),
                 attachmentAnchor: .rect(.bounds), arrowEdge: .top) {
            VStack(spacing: 12) {
                Button { expanded = false } label: {
                    Image(systemName: "xmark").frame(width: 44, height: 44)
                }
                .frame(maxWidth: .infinity, alignment: .trailing)
                .accessibilityLabel(L10n.text("收起直方图"))
                .accessibilityIdentifier("\(identifierPrefix).close")
                ScrollView {
                    VStack(spacing: 12) {
                        Text(title).font(.headline)
                            .fixedSize(horizontal: false, vertical: true)
                            .accessibilityAddTraits(.isHeader)
                        contents(graphHeight: 80)
                    }
                }
                .accessibilityIdentifier("\(identifierPrefix).scroll")
            }
            .padding(16)
            .frame(width: min(320, availableSize.width - 24), height: 300)
            .accessibilityElement(children: .contain)
            .accessibilityIdentifier("\(identifierPrefix).popover")
            .presentationCompactAdaptation(.popover)
        }
    }

    private func contents(graphHeight: CGFloat) -> some View {
        VStack(spacing: 6) {
            Text(source).font(.caption).fixedSize(horizontal: false, vertical: true)
            Group {
                if let hdr {
                    HDRLuminanceHistogram(statistics:hdr,headroom:headroom,luminanceCursor:luminanceCursor).frame(height:graphHeight)
                    Text(L10n.format("参考白以上 %@",String(format:"%.2f%%",Double(hdr.aboveWhite)*100/Double(hdr.pixels))))
                        .font(.caption).monospacedDigit()
                } else if let histogram {
                    HistogramView(histogram: histogram, luminanceCursor: luminanceCursor).frame(height: graphHeight)
                } else {
                    Text(L10n.text("统计不可用")).font(.caption)
                        .multilineTextAlignment(.center)
                        .fixedSize(horizontal: false, vertical: true)
                        .frame(maxWidth: .infinity, minHeight: graphHeight)
                }
            }
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(source)
            .accessibilityValue(hdr != nil ? L10n.text("HDR 亮度直方图") : (histogram == nil ? L10n.text("统计不可用") : "R, G, B"))
            .accessibilityIdentifier("\(identifierPrefix).plot")
        }
    }
}

struct HistogramView: View {
    let histogram: Sony2FujiProcessor.RGBHistogram
    var luminanceCursor: Double? = nil

    var body: some View {
        Canvas { context, size in
            let barWidth = size.width / 256
            for bin in 0..<256 {
                for segment in histogram.segments(at: bin) {
                    let channels = segment.channels
                    let color = channels == 7 ? Color(white: 0.75) : Color(
                        red: channels & 1 == 0 ? 0 : 1,
                        green: channels & 2 == 0 ? 0 : 1,
                        blue: channels & 4 == 0 ? 0 : 1)
                    let rect = CGRect(x: CGFloat(bin) * barWidth, y: (1 - segment.upper) * size.height,
                                      width: barWidth, height: (segment.upper - segment.lower) * size.height)
                    context.fill(Path(rect), with: .color(color))
                }
            }
            if let cursor = luminanceCursor, cursor.isFinite {
                let x = min(1.0, max(0.0, cursor)) * size.width
                var line = Path()
                line.move(to: CGPoint(x: x, y: 0))
                line.addLine(to: CGPoint(x: x, y: size.height))
                context.stroke(line, with: .color(.black.opacity(0.9)), lineWidth: 3)
                context.stroke(line, with: .color(.white), lineWidth: 1.2)
                var marker = Path()
                marker.move(to: CGPoint(x: x, y: 5))
                marker.addLine(to: CGPoint(x: x - 4, y: 0))
                marker.addLine(to: CGPoint(x: x + 4, y: 0))
                marker.closeSubpath()
                context.fill(marker, with: .color(.yellow))
            }
        }
    }
}

struct IndeterminateProgressLine: View {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    var height: CGFloat = 3
    var tint: Color = .yellow
    var trackColor: Color = .white.opacity(0.16)
    @State private var startedAt = Date()

    var body: some View {
        Group {
            if reduceMotion {
                Rectangle().fill(tint)
            } else {
                TimelineView(.animation) { context in
                    let segment = IndeterminateProgressMath.segment(elapsed: context.date.timeIntervalSince(startedAt))
                    Canvas { graphics, size in
                        let fullRect = CGRect(origin: .zero, size: size)
                        graphics.fill(Path(fullRect), with: .color(trackColor))
                        let startX = size.width * segment.lowerBound
                        let width = size.width * (segment.upperBound - segment.lowerBound)
                        if width > 0 {
                            let activeRect = CGRect(x: startX, y: 0, width: width, height: size.height)
                            graphics.fill(Path(roundedRect: activeRect, cornerRadius: size.height / 2), with: .color(tint))
                        }
                    }
                }
            }
        }
        .frame(maxWidth: .infinity)
        .frame(height: height)
        .allowsHitTesting(false)
        .onAppear { startedAt = Date() }
    }
}
