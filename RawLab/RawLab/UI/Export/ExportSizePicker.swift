import RawLabKit
import SwiftUI
import UIKit

struct ExportSizePicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var longEdge: Int?
    var title: String? = nil
    var showsLabel: Bool = false
    var onValidityChanged: (Bool) -> Void = { _ in }
    @State private var customText = ""
    @State private var choice = 0

    private var customSelected: Bool { choice == -1 }
    private var customValueIsValid: Bool {
        !customSelected || (Int(customText).map { ExportSize.isValid($0) } == true)
    }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 8) {
            let picker = Picker(title ?? L10n.text("导出尺寸"), selection: $choice) {
                Text(L10n.text("原始尺寸")).tag(0)
                ForEach(ExportSize.presets, id: \.self) { edge in
                    Text(L10n.format("长边 %@ px", String(describing: edge))).tag(edge)
                }
                Text(L10n.text("指定长边")).tag(-1)
            }
            .pickerStyle(.menu)
            .id(localizationLocale.identifier)

            if showsLabel {
                HStack {
                    Text(title ?? L10n.text("导出尺寸"))
                    Spacer(minLength: 12)
                    picker.labelsHidden()
                }
            } else {
                picker
            }

            if customSelected {
                // 占位文字在填入数字后就不显示了，读屏名称要单独给
                TextField(L10n.text("长边"), text: $customText)
                    .accessibilityLabel(L10n.text("导出长边像素"))
                    .accessibilityHint(L10n.text("请输入 1–65535 之间的像素数"))
                    .keyboardType(.numberPad)
                    .textFieldStyle(.roundedBorder)
                    .onChange(of: customText) { _, value in
                        longEdge = ExportSize.normalized(Int(value))
                        onValidityChanged(customValueIsValid)
                    }
                Text(L10n.text("请输入 1–65535 之间的像素数"))
                    .font(.caption)
                    .foregroundStyle(customValueIsValid ? Color.secondary : Color.orange)
            }
        }
        .onAppear {
            choice = selectionValue(for: longEdge)
            if let longEdge, choice == -1 { customText = String(longEdge) }
            onValidityChanged(customValueIsValid)
        }
        .onChange(of: choice) { _, value in
            if value == 0 {
                longEdge = nil
            } else if value > 0 {
                longEdge = value
            } else {
                longEdge = ExportSize.normalized(Int(customText))
            }
            onValidityChanged(customValueIsValid)
        }
        .onChange(of: longEdge) { _, value in
            guard !customSelected else { return }
            choice = selectionValue(for: value)
            if choice == -1, let value { customText = String(value) }
            onValidityChanged(customValueIsValid)
        }
    }

    private func selectionValue(for value: Int?) -> Int {
        guard let value else { return 0 }
        return ExportSize.presets.contains(value) ? value : -1
    }
}

struct TiffCompressionPicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var compression: TiffCompression

    var body: some View {
        let _ = localizationLocale
        Picker(L10n.text("TIFF 压缩"), selection: $compression) {
            ForEach(TiffCompression.allCases) { mode in
                Text(mode.title).tag(mode)
            }
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .fixedSize()
        .id(localizationLocale.identifier)
        .accessibilityIdentifier("export.tiffCompression")
    }
}

struct ExportColorSpacePicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var colorSpace: ExportColorSpace
    var availableColorSpaces: [ExportColorSpace] = ExportColorSpace.allCases

    var body: some View {
        let _ = localizationLocale
        Picker(L10n.text("色彩空间"), selection: $colorSpace) {
            ForEach(availableColorSpaces) { space in
                Text(space.title).tag(space)
            }
        }
        .id(localizationLocale.identifier)
        .accessibilityIdentifier("export.colorSpace")
    }
}

struct JpegQualityPicker: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var quality: Int
    var estimateState: JpegSizeEstimateState? = nil
    var isBatch = false
    var embedded = false

    private var clampedQuality: Int { ExportJPEGQuality.clamped(quality) }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Text(L10n.text("JPEG 质量"))
                Spacer()
                Text("\(clampedQuality)")
                    .font(.body.weight(.semibold))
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
            HStack(spacing: 8) {
                ForEach(ExportJPEGQuality.presets, id: \.self) { preset in
                    let selected = clampedQuality == preset
                    Button {
                        quality = preset
                    } label: {
                        Text("\(preset)")
                            .font(.subheadline.weight(selected ? .semibold : .medium))
                            .monospacedDigit()
                            .frame(maxWidth: .infinity)
                            .padding(.vertical, 6)
                            .background(
                                RoundedRectangle(cornerRadius: 8)
                                    .fill(selected ? Color.yellow.opacity(0.22) : Color(uiColor: .secondarySystemFill))
                            )
                            .overlay(
                                RoundedRectangle(cornerRadius: 8)
                                    .stroke(selected ? Color.yellow : Color.white.opacity(0.14), lineWidth: 1)
                            )
                            .foregroundStyle(selected ? Color.yellow : Color.secondary)
                    }
                    .buttonStyle(.plain)
                    .accessibilityIdentifier("export.jpegQualityPreset.\(preset)")
                }
            }
            if let estimateState, let text = estimateDisplayText(estimateState) {
                HStack {
                    Text(L10n.text("估算文件大小"))
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Text(text)
                        .font(.footnote.weight(.medium))
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                        .accessibilityIdentifier("export.jpegSizeEstimate")
                }
            }
        }
        .padding(.vertical, embedded ? 4 : 0)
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

struct ExportSizeSheet: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var longEdge: Int?
    @Binding var outputSharpening: OutputSharpening
    @Binding var tiffCompression: TiffCompression
    @Binding var exportColorSpace: ExportColorSpace
    @Binding var jpegQuality: Int
    @Binding var includeLocation: Bool
    @Binding var includeSerialNumbers: Bool
    var format: BatchOutputFormat
    var estimateState: JpegSizeEstimateState?
    var showOutputSharpening: Bool
    var showTiffCompression: Bool
    var showColorSpace: Bool
    var showPrivacyOptions: Bool
    var availableColorSpaces: [ExportColorSpace]
    var title = "保存当前照片"
    let onExport: () -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var sizeIsValid = true

    init(
        longEdge: Binding<Int?>,
        outputSharpening: Binding<OutputSharpening> = .constant(.off),
        tiffCompression: Binding<TiffCompression> = .constant(.deflate),
        exportColorSpace: Binding<ExportColorSpace> = .constant(.sRGB),
        jpegQuality: Binding<Int> = .constant(ExportJPEGQuality.defaultQuality),
        includeLocation: Binding<Bool> = .constant(false),
        includeSerialNumbers: Binding<Bool> = .constant(false),
        format: BatchOutputFormat = .jpeg,
        estimateState: JpegSizeEstimateState? = nil,
        showOutputSharpening: Bool = false,
        showTiffCompression: Bool = false,
        showColorSpace: Bool = false,
        showPrivacyOptions: Bool = false,
        availableColorSpaces: [ExportColorSpace] = ExportColorSpace.allCases,
        title: String = "保存当前照片",
        onExport: @escaping () -> Void
    ) {
        _longEdge = longEdge
        _outputSharpening = outputSharpening
        _tiffCompression = tiffCompression
        _exportColorSpace = exportColorSpace
        _jpegQuality = jpegQuality
        _includeLocation = includeLocation
        _includeSerialNumbers = includeSerialNumbers
        self.format = format
        self.estimateState = estimateState
        self.showOutputSharpening = showOutputSharpening
        self.showTiffCompression = showTiffCompression
        self.showColorSpace = showColorSpace
        self.showPrivacyOptions = showPrivacyOptions
        self.availableColorSpaces = availableColorSpaces
        self.title = title
        self.onExport = onExport
    }

    private var canExport: Bool {
        sizeIsValid
    }

    private var showJpegQuality: Bool {
        format.supportsJpegQuality
    }

    private var showSizeEstimate: Bool {
        format.supportsJpegSizeEstimation && estimateState != nil
    }

    private var detentHeight: CGFloat {
        290
            + (showJpegQuality ? (showSizeEstimate ? 148 : 118) : 0)
            + (showOutputSharpening ? 70 : 0)
            + (showTiffCompression ? 70 : 0)
            + (showColorSpace ? 70 : 0)
            + (showPrivacyOptions ? 140 : 0)
    }

    var body: some View {
        let _ = localizationLocale
        NavigationStack {
            // 标题放在表单顶部而不是导航栏：夹在"取消""导出"之间时，德语、法语等会被截成"…"
            Form {
                Section {
                    ExportSizePicker(longEdge: $longEdge) { sizeIsValid = $0 }
                } header: {
                    Text(L10n.text(title)).font(.headline).foregroundStyle(.primary)
                        .textCase(nil).fixedSize(horizontal: false, vertical: true)
                }
                if showJpegQuality {
                    Section {
                        JpegQualityPicker(
                            quality: $jpegQuality,
                            estimateState: format.supportsJpegSizeEstimation ? estimateState : nil,
                            isBatch: false
                        )
                    }
                }
                if showOutputSharpening || showTiffCompression || showColorSpace {
                    Section {
                        if showOutputSharpening {
                            Picker(L10n.text("输出锐化"), selection: $outputSharpening) {
                                ForEach(OutputSharpening.allCases, id: \.self) { level in
                                    Text(level.title).tag(level)
                                }
                            }
                            .accessibilityIdentifier("editor.export.sharpening")
                        }
                        if showTiffCompression {
                            HStack {
                                Text(L10n.text("TIFF 压缩"))
                                Spacer(minLength: 12)
                                TiffCompressionPicker(compression: $tiffCompression)
                            }
                        }
                        if showColorSpace {
                            ExportColorSpacePicker(colorSpace: $exportColorSpace,
                                                   availableColorSpaces: availableColorSpaces)
                        }
                    }
                }
                if showPrivacyOptions {
                    Section {
                        Toggle(L10n.text("包含位置信息 (GPS)"), isOn: $includeLocation)
                            .accessibilityIdentifier("export.includeLocation")
                        Toggle(L10n.text("包含相机与镜头序列号"), isOn: $includeSerialNumbers)
                            .accessibilityIdentifier("export.includeSerialNumbers")
                    } header: {
                        Text(L10n.text("元数据隐私"))
                    } footer: {
                        Text(L10n.text("默认移除 GPS 坐标以及机身、镜头序列号和所有者信息，以保护隐私。"))
                    }
                }
            }
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button(L10n.text("取消")) { dismiss() }
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Button(L10n.text("导出")) { onExport() }
                        .disabled(!canExport)
                        .accessibilityIdentifier("editor.export.confirm")
                }
            }
        }
        .presentationDetents([.height(detentHeight), .large])
        .preferredColorScheme(.dark)
        .tint(.yellow)
    }
}
