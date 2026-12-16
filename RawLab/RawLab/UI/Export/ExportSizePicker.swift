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

struct ExportSizeSheet: View {
    @Environment(\.locale) private var localizationLocale
    @Binding var longEdge: Int?
    @Binding var outputSharpening: OutputSharpening
    @Binding var tiffCompression: TiffCompression
    @Binding var exportColorSpace: ExportColorSpace
    @Binding var includeLocation: Bool
    @Binding var includeSerialNumbers: Bool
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
        includeLocation: Binding<Bool> = .constant(false),
        includeSerialNumbers: Binding<Bool> = .constant(false),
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
        _includeLocation = includeLocation
        _includeSerialNumbers = includeSerialNumbers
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

    private var detentHeight: CGFloat {
        290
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
