import RawLabKit
import SwiftUI

struct ExportSizeAccessory: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    var format: ExportFormat = .jpeg
    var showOutputSharpening = true
    var showTiffCompression = false
    var showColorSpace = false
    var showPrivacyOptions = false
    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 10) {
            ExportSizePicker(longEdge: $model.exportLongEdge)
            if format.supportsJpegQuality {
                JpegQualityPicker(
                    quality: $model.exportJpegQuality,
                    estimateState: format.supportsJpegSizeEstimation ? model.exportSizeEstimateState : nil,
                    isBatch: false
                )
            }
            if showOutputSharpening {
                OutputSharpeningPicker(outputSharpening: $model.exportOutputSharpening)
            }
            if showTiffCompression {
                TiffCompressionPicker(compression: $model.exportTiffCompression)
            }
            if showColorSpace {
                ExportColorSpacePicker(
                    colorSpace: $model.exportColorSpace,
                    availableColorSpaces: ExportColorSpace.available(isHDR: model.settings.isHDREditing)
                )
            }
            if showPrivacyOptions {
                MetadataPrivacyPicker(
                    includeLocation: $model.exportIncludeLocation,
                    includeSerialNumbers: $model.exportIncludeSerialNumbers
                )
            }
        }
        .onAppear { model.scheduleExportSizeEstimate(format: format) }
        .onDisappear { model.clearExportSizeEstimate() }
        .onChange(of: model.exportLongEdge) { _, _ in model.scheduleExportSizeEstimate(format: format) }
        .onChange(of: model.exportJpegQuality) { _, _ in model.scheduleExportSizeEstimate(format: format) }
        .onChange(of: model.exportColorSpace) { _, _ in model.scheduleExportSizeEstimate(format: format) }
    }
}

struct JpegQualityPicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var quality: Int
    var estimateState: JpegSizeEstimateState? = nil
    var isBatch = false

    private var clampedQuality: Int { ExportJPEGQuality.clamped(quality) }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Text(L10n.text("JPEG 质量")).font(.subheadline)
                Spacer()
                Text("\(clampedQuality)")
                    .font(.subheadline.weight(.semibold))
                    .monospacedDigit()
                    .foregroundStyle(.primary)
                    .accessibilityIdentifier("export.jpegQualityValue")
            }
            Slider(
                value: Binding(
                    get: { Double(clampedQuality) },
                    set: { quality = ExportJPEGQuality.clamped(Int($0.rounded())) }
                ),
                in: Double(ExportJPEGQuality.range.lowerBound)...Double(ExportJPEGQuality.range.upperBound),
                step: 1
            )
            .tint(.yellow)
            .accessibilityIdentifier("export.jpegQualitySlider")
            HStack(spacing: 6) {
                ForEach(ExportJPEGQuality.presets, id: \.self) { preset in
                    let selected = clampedQuality == preset
                    Button {
                        quality = preset
                    } label: {
                        Text("\(preset)")
                            .font(.caption.weight(selected ? .semibold : .medium))
                            .monospacedDigit()
                            .frame(maxWidth: .infinity)
                            .padding(.vertical, 3)
                            .background(
                                RoundedRectangle(cornerRadius: 6)
                                    .fill(selected ? Color.yellow.opacity(0.24) : Color(nsColor: .controlBackgroundColor))
                            )
                            .overlay(
                                RoundedRectangle(cornerRadius: 6)
                                    .stroke(selected ? Color.yellow : Color.white.opacity(0.12), lineWidth: 1)
                            )
                            .foregroundStyle(selected ? Color.yellow : Color.secondary)
                    }
                    .buttonStyle(.plain)
                    .accessibilityIdentifier("export.jpegQualityPreset.\(preset)")
                }
            }
            if let estimateState, let estimateText = estimateDisplayText(estimateState) {
                HStack(spacing: 6) {
                    Text(L10n.text("估算文件大小"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Text(estimateText)
                        .font(.caption.weight(.medium))
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                        .accessibilityIdentifier("export.jpegSizeEstimate")
                }
                .padding(.top, 1)
            }
        }
    }

    private func estimateDisplayText(_ state: JpegSizeEstimateState) -> String? {
        switch state {
        case .idle:
            return nil
        case .estimating:
            return L10n.text("估算中…")
        case .ready(let estimate):
            return isBatch
                ? JpegSizeEstimateState.formatApproximateBatchBytes(estimate.estimatedBytes)
                : JpegSizeEstimateState.formatApproximateBytes(estimate.estimatedBytes)
        case .unavailable:
            return "—"
        }
    }
}

struct MetadataPrivacyPicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var includeLocation: Bool
    @Binding var includeSerialNumbers: Bool
    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            Text(L10n.text("元数据隐私")).font(.subheadline)
            Toggle(L10n.text("包含位置信息 (GPS)"), isOn: $includeLocation)
                .toggleStyle(.checkbox)
                .accessibilityIdentifier("export.includeLocation")
            Toggle(L10n.text("包含相机与镜头序列号"), isOn: $includeSerialNumbers)
                .toggleStyle(.checkbox)
                .accessibilityIdentifier("export.includeSerialNumbers")
            Text(L10n.text("默认移除 GPS 坐标以及机身、镜头序列号和所有者信息，以保护隐私。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}

struct TiffCompressionPicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var compression: TiffCompression
    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            Text(L10n.text("TIFF 压缩")).font(.subheadline)
            Picker(L10n.text("TIFF 压缩"), selection: $compression) {
                ForEach(TiffCompression.allCases) { mode in
                    Text(mode.title).tag(mode)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .id(localizationLocale.identifier)
            .help(L10n.text("默认使用 Deflate (ZIP) 无损压缩；旧版使用 LZW 压缩以兼容旧软件。"))
            .accessibilityIdentifier("export.tiffCompression")
        }
    }
}

struct ExportColorSpacePicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var colorSpace: ExportColorSpace
    var availableColorSpaces: [ExportColorSpace] = ExportColorSpace.allCases
    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            Text(L10n.text("色彩空间")).font(.subheadline)
            Picker(L10n.text("色彩空间"), selection: $colorSpace) {
                ForEach(availableColorSpaces) { space in
                    Text(space.title).tag(space)
                }
            }
            .labelsHidden()
            .id(localizationLocale.identifier)
            .accessibilityIdentifier("export.colorSpace")
        }
    }
}

struct OutputSharpeningPicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var outputSharpening: OutputSharpening
    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            Text(L10n.text("输出锐化")).font(.subheadline)
            Picker(L10n.text("输出锐化"), selection: $outputSharpening) {
                ForEach(OutputSharpening.allCases, id: \.self) { level in
                    Text(level.title).tag(level)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .id(localizationLocale.identifier)
            .accessibilityIdentifier("export.outputSharpening")
        }
    }
}

struct ExportSizePicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var longEdge: Int?
    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 8) {
            Text(L10n.text("导出尺寸")).font(.subheadline)
            Picker(L10n.text("导出尺寸"), selection: Binding(get: { longEdge != nil }, set: { longEdge = $0 ? 2048 : nil })) {
                Text(L10n.text("原始尺寸")).tag(false)
                Text(L10n.text("指定长边")).tag(true)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .id(localizationLocale.identifier)
            if longEdge != nil {
                HStack(spacing: 8) {
                    Text(L10n.text("长边"))
                    TextField(L10n.text("像素"), value: Binding(get: { longEdge ?? 2048 }, set: {
                        longEdge = min(65500, max(1, $0))
                    }), format: .number.grouping(.never))
                        .frame(width: 80).textFieldStyle(.roundedBorder).accessibilityLabel(L10n.text("导出长边像素"))
                    Text("px").foregroundStyle(.secondary)
                    Menu {
                        ForEach([2048, 3000, 4096], id: \.self) { edge in
                            Button("\(edge) px") { longEdge = edge }
                        }
                    } label: { Image(systemName: "chevron.down") }
                        .menuStyle(.borderlessButton).fixedSize().help(L10n.text("常用尺寸")).accessibilityLabel(L10n.text("常用导出尺寸"))
                }
            }
        }
    }
}
