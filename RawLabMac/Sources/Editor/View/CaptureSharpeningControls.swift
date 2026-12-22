import AppKit
import RawLabKit
import SwiftUI

struct CaptureSharpeningControls: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    let resetVersion: Int
    @State private var showFineAdjustments = false
    @State private var pinnedMaskPreview = false
    @State private var optionMaskDragging = false

    private var cs: CaptureSharpeningSettings { model.settings.captureSharpening }
    private var aiActive: Bool { model.settings.activeAIDenoise }
    private var editable: Bool { model.canEditCaptureSharpening && model.result != nil }
    private var controlsEditable: Bool { editable && cs.enabled }
    private var fineScopeIdentity: String {
        "\(model.sourceRevision.uuidString)|\(resetVersion)|\(model.settings.isHDREditing)"
    }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            if model.showsCaptureSharpeningLegacyNotice {
                legacyVersionNotice
            } else if model.showsCaptureSharpeningControls {
                activeControls
            }
        }
        .onAppear {
            showFineAdjustments = cs.hasFineAdjustmentsModified
            pinnedMaskPreview = model.captureSharpeningMaskPreviewActive
        }
        .onChange(of: fineScopeIdentity) { _, _ in
            showFineAdjustments = model.settings.captureSharpening.hasFineAdjustmentsModified
            pinnedMaskPreview = model.captureSharpeningMaskPreviewActive
        }
        .onChange(of: cs.hasFineAdjustmentsModified) { oldVal, newVal in
            if !oldVal && newVal { showFineAdjustments = true }
        }
        .onChange(of: model.captureSharpeningMaskPreviewActive) { _, active in
            if !active && !optionMaskDragging {
                pinnedMaskPreview = false
            }
        }
    }

    private var legacyVersionNotice: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(L10n.text("捕获锐化需使用处理 v4"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("captureSharpening.legacyNotice")
            Button(L10n.text("切换至处理 v4")) {
                model.upgradeProcessingToV4ForCaptureSharpening()
            }
            .buttonStyle(.bordered)
            .controlSize(.small)
            .disabled(model.geometryDraft != nil || model.busy)
            .accessibilityIdentifier("captureSharpening.upgradeV4")
        }
        .padding(.vertical, 2)
    }

    @ViewBuilder
    private var activeControls: some View {
        if aiActive {
            HStack(alignment: .top, spacing: 6) {
                Image(systemName: "info.circle")
                    .font(.caption)
                    .foregroundStyle(.orange)
                Text(L10n.text("AI 降噪开启时已自动停用捕获锐化"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(.horizontal, 8)
            .padding(.vertical, 6)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.orange.opacity(0.10), in: RoundedRectangle(cornerRadius: 6))
            .accessibilityIdentifier("captureSharpening.aiNotice")
        }

        headerRow

        Text(L10n.text("去马赛克后线性反卷积，补偿镜头与衍射模糊"))
            .font(.caption)
            .foregroundStyle(.secondary)
            .fixedSize(horizontal: false, vertical: true)

        if model.showsCaptureSharpeningZoomHint {
            HStack(spacing: 6) {
                Text(L10n.text("建议在 1:1 视图下评估细节"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Spacer(minLength: 4)
                Button(L10n.text("缩放至 1:1")) {
                    model.zoomToActualSizeForCaptureSharpening()
                }
                .buttonStyle(.bordered)
                .controlSize(.mini)
                .accessibilityIdentifier("captureSharpening.zoom100")
            }
            .padding(.horizontal, 8)
            .padding(.vertical, 5)
            .background(Color.primary.opacity(0.05), in: RoundedRectangle(cornerRadius: 6))
        }

        radiusSection
        thresholdSection
        maskPreviewSection
        fineAdjustmentsSection
    }

    private var headerRow: some View {
        HStack(spacing: 6) {
            Toggle(L10n.text("启用"), isOn: Binding(
                get: { cs.enabled },
                set: { enabled in
                    model.updateCaptureSharpening { $0.enabled = enabled }
                    if !enabled {
                        pinnedMaskPreview = false
                        model.setCaptureSharpeningMaskPreview(false)
                    }
                }
            ))
            .controlSize(.small)
            .disabled(!editable)
            .accessibilityIdentifier("captureSharpening.enabled")

            Text(L10n.text("RAW 前端"))
                .font(.system(size: 10, weight: .medium))
                .foregroundStyle(.secondary)
                .padding(.horizontal, 5)
                .padding(.vertical, 2)
                .background(Color.primary.opacity(0.08), in: RoundedRectangle(cornerRadius: 4))

            Spacer(minLength: 4)

            Button(L10n.text("重置")) {
                model.requestAdjustmentReset(.tool(.captureSharpening))
            }
            .buttonStyle(.borderless)
            .font(.caption)
            .disabled(!editable || !model.isAdjustmentModified(.tool(.captureSharpening)))
            .accessibilityIdentifier("captureSharpening.reset")
        }
    }

    private var displayedRadius: Double {
        if cs.radiusMode == .auto {
            if let est = model.captureSharpeningReport?.estimatedAutoSigma,
               CaptureSharpeningSettings.radiusRange.contains(est) {
                return (est * 100).rounded() / 100
            }
            return CaptureSharpeningSettings.defaultRadius
        }
        return cs.radius
    }

    private var radiusSection: some View {
        VStack(alignment: .leading, spacing: 3) {
            HStack {
                Spacer(minLength: 0)
                Toggle(L10n.text("自动"), isOn: Binding(
                    get: { cs.radiusMode == .auto },
                    set: { autoOn in
                        model.updateCaptureSharpening { s in
                            if autoOn {
                                s.radiusMode = .auto
                            } else {
                                s.radiusMode = .manual
                                s.radius = displayedRadius
                            }
                        }
                    }
                ))
                .controlSize(.mini)
                .disabled(!controlsEditable)
                .accessibilityIdentifier("captureSharpening.autoRadius")
            }

            ParameterRow(
                title: L10n.text("半径"),
                value: Binding(
                    get: { displayedRadius },
                    set: { newValue in
                        model.updateCaptureSharpening { s in
                            s.radiusMode = .manual
                            s.radius = newValue
                        }
                    }
                ),
                range: CaptureSharpeningSettings.radiusRange,
                defaultValue: CaptureSharpeningSettings.defaultRadius,
                unit: "px",
                precision: .exposure,
                identifier: "value.captureSharpeningRadius",
                onEditingChanged: model.setInteracting,
                externalResetRevision: resetVersion,
                compact: true
            )
            .disabled(!controlsEditable)

            if cs.radiusMode == .auto {
                Text(Self.autoRadiusCaption(report: model.captureSharpeningReport))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("captureSharpening.autoRadiusInfo")
            }
        }
    }

    private var thresholdSection: some View {
        VStack(alignment: .leading, spacing: 3) {
            HStack {
                Spacer(minLength: 0)
                Toggle(L10n.text("自动"), isOn: Binding(
                    get: { cs.thresholdMode == .auto },
                    set: { autoOn in
                        model.updateCaptureSharpening { s in
                            s.thresholdMode = autoOn ? .auto : .manual
                        }
                    }
                ))
                .controlSize(.mini)
                .disabled(!controlsEditable)
                .accessibilityIdentifier("captureSharpening.autoThreshold")
            }

            ParameterRow(
                title: L10n.text("噪点保护"),
                value: Binding(
                    get: { cs.thresholdMode == .auto ? CaptureSharpeningSettings.defaultThreshold : cs.threshold },
                    set: { newValue in
                        model.updateCaptureSharpening { s in
                            s.thresholdMode = .manual
                            s.threshold = newValue
                        }
                    }
                ),
                range: CaptureSharpeningSettings.thresholdRange,
                defaultValue: CaptureSharpeningSettings.defaultThreshold,
                precision: .standard,
                identifier: "value.captureSharpeningThreshold",
                onEditingChanged: { editing in
                    model.setInteracting(editing)
                    if !editing && optionMaskDragging {
                        optionMaskDragging = false
                        if !pinnedMaskPreview {
                            model.setCaptureSharpeningMaskPreview(false)
                        }
                    }
                },
                onOptionDraggingChanged: { active in
                    optionMaskDragging = active
                    if active {
                        model.setCaptureSharpeningMaskPreview(true)
                    } else if !pinnedMaskPreview {
                        model.setCaptureSharpeningMaskPreview(false)
                    }
                },
                externalResetRevision: resetVersion,
                compact: true
            )
            .disabled(!controlsEditable)
        }
    }

    private var maskPreviewSection: some View {
        VStack(alignment: .leading, spacing: 4) {
            Toggle(isOn: Binding(
                get: { model.captureSharpeningMaskPreviewActive },
                set: { active in
                    pinnedMaskPreview = active
                    model.setCaptureSharpeningMaskPreview(active)
                }
            )) {
                Text(L10n.text("显示作用蒙版"))
                    .font(.caption.weight(.medium))
            }
            .toggleStyle(.button)
            .controlSize(.small)
            .disabled(!controlsEditable)
            .accessibilityIdentifier("captureSharpening.maskPreview")

            Text(L10n.text("白=锐化区 · 黑=噪点保护 · 红=高光保护"))
                .font(.caption2)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private var fineAdjustmentsSection: some View {
        let fineModified = cs.hasFineAdjustmentsModified
        return VStack(alignment: .leading, spacing: 6) {
            Button {
                ParameterValueField.cancelPendingInputs()
                showFineAdjustments.toggle()
            } label: {
                HStack(spacing: 6) {
                    Image(systemName: showFineAdjustments ? "chevron.down" : "chevron.right")
                        .font(.system(size: 8, weight: .bold))
                        .foregroundStyle(.secondary)
                        .frame(width: 10)
                    Text(L10n.text("精细调整"))
                        .font(.system(size: 11, weight: .medium))
                        .foregroundStyle(.secondary)
                    Spacer(minLength: 4)
                    if fineModified {
                        Circle().fill(.yellow).frame(width: 4, height: 4).accessibilityHidden(true)
                    }
                }
                .padding(.horizontal, 8)
                .padding(.vertical, 5)
                .background(Color.primary.opacity(0.05), in: RoundedRectangle(cornerRadius: 6))
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .disabled(!controlsEditable)
            .accessibilityIdentifier("captureSharpening.fineAdjustments")
            .accessibilityValue(L10n.text(showFineAdjustments ? "已展开" : "已收起"))

            if showFineAdjustments {
                ParameterRow(
                    title: L10n.text("迭代次数"),
                    value: Binding(
                        get: { Double(cs.iterations) },
                        set: { newValue in
                            let clamped = min(
                                CaptureSharpeningSettings.iterationsRange.upperBound,
                                max(CaptureSharpeningSettings.iterationsRange.lowerBound, Int(newValue.rounded()))
                            )
                            model.updateCaptureSharpening { $0.iterations = clamped }
                        }
                    ),
                    range: Double(CaptureSharpeningSettings.iterationsRange.lowerBound)...Double(CaptureSharpeningSettings.iterationsRange.upperBound),
                    defaultValue: Double(CaptureSharpeningSettings.defaultIterations),
                    precision: .standard,
                    identifier: "value.captureSharpeningIterations",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .disabled(!controlsEditable)

                Toggle(L10n.text("防振铃限制"), isOn: Binding(
                    get: { cs.antiRinging },
                    set: { on in model.updateCaptureSharpening { $0.antiRinging = on } }
                ))
                .controlSize(.small)
                .disabled(!controlsEditable)
                .accessibilityIdentifier("captureSharpening.antiRinging")

                ParameterRow(
                    title: L10n.text("边角半径补偿"),
                    value: Binding(
                        get: { cs.cornerBoost },
                        set: { newValue in model.updateCaptureSharpening { $0.cornerBoost = newValue } }
                    ),
                    range: CaptureSharpeningSettings.cornerBoostRange,
                    defaultValue: CaptureSharpeningSettings.defaultCornerBoost,
                    unit: "px",
                    precision: .exposure,
                    identifier: "value.captureSharpeningCornerBoost",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .disabled(!controlsEditable)
            }
        }
    }

    static func formatAperture(_ aperture: Double) -> String {
        let posix = Locale(identifier: "en_US_POSIX")
        if abs(aperture - aperture.rounded()) < 0.05 {
            return String(format: "%.0f", locale: posix, aperture)
        }
        return String(format: "%.1f", locale: posix, aperture)
    }

    static func autoRadiusCaption(report: CaptureSharpeningReport?) -> String {
        let posix = Locale(identifier: "en_US_POSIX")
        let sigma: Double
        if let report, CaptureSharpeningSettings.radiusRange.contains(report.estimatedAutoSigma) {
            sigma = report.estimatedAutoSigma
        } else {
            sigma = CaptureSharpeningSettings.defaultRadius
        }
        let pxText = String(format: "%.2f px", locale: posix, sigma)
        guard let report else {
            return "\(pxText) · \(L10n.text("基线"))"
        }
        let sourceText: String
        switch report.autoSource {
        case .exifAndImage:
            if report.aperture > 0 {
                sourceText = L10n.format("EXIF f/%@ 衍射 + 画面锐度", formatAperture(report.aperture))
            } else {
                sourceText = L10n.text("EXIF 衍射 + 画面锐度")
            }
        case .exifOnly:
            if report.aperture > 0 {
                sourceText = L10n.format("EXIF f/%@ 衍射", formatAperture(report.aperture))
            } else {
                sourceText = L10n.text("EXIF 衍射")
            }
        case .imageOnly:
            sourceText = L10n.text("画面锐度估算")
        case .fallback, .none:
            sourceText = L10n.text("基线")
        }
        return "\(pxText) · \(sourceText)"
    }
}

struct CaptureSharpeningProcessingStatusRow: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel

    private var statusSummary: String {
        if model.settings.activeAIDenoise {
            return L10n.text("AI 降噪开启时不生效。")
        }
        let cs = model.settings.captureSharpening
        if !cs.enabled {
            return L10n.text("停用")
        }
        let posix = Locale(identifier: "en_US_POSIX")
        if cs.radiusMode == .auto {
            let est = model.captureSharpeningReport?.estimatedAutoSigma
            let sigma = (est.map { CaptureSharpeningSettings.radiusRange.contains($0) ? $0 : CaptureSharpeningSettings.defaultRadius }) ?? CaptureSharpeningSettings.defaultRadius
            return L10n.format("自动 · %@", String(format: "%.2f px", locale: posix, sigma))
        }
        return String(format: "%.2f px", locale: posix, cs.radius)
    }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 8) {
                Text(L10n.text("捕获锐化"))
                    .font(.callout.weight(.medium))
                Spacer(minLength: 4)
                Text(statusSummary)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
                    .lineLimit(1)
                    .accessibilityIdentifier("processing.captureSharpening.status")
            }
            Button(L10n.text("在细节中调整")) {
                model.jumpToCaptureSharpeningTool()
            }
            .buttonStyle(.link)
            .controlSize(.small)
            .disabled(model.geometryDraft != nil)
            .accessibilityIdentifier("processing.captureSharpening.jump")
        }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("processing.captureSharpening")
    }
}

struct MacCaptureSharpeningSettingsCard: View {
    @Environment(\.locale) private var localizationLocale
    @AppStorage(CaptureSharpeningDefaults.enabledPreferenceKey) private var defaultEnabled = true
    @AppStorage(CaptureSharpeningDefaults.radiusModePreferenceKey) private var defaultRadiusModeRaw = CaptureSharpeningDefaultRadiusMode.auto.rawValue
    @AppStorage(CaptureSharpeningDefaults.radiusPxPreferenceKey) private var defaultRadiusPx = CaptureSharpeningSettings.defaultRadius

    private var radiusMode: CaptureSharpeningDefaultRadiusMode {
        CaptureSharpeningDefaultRadiusMode(rawValue: defaultRadiusModeRaw) ?? .auto
    }

    private var clampedRadius: Double {
        CaptureSharpeningDefaults.clampedRadius(defaultRadiusPx)
    }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 10) {
            Text(L10n.text("捕获锐化（新建 RAW）"))
                .font(.headline)

            Toggle(L10n.text("默认开启捕获锐化"), isOn: $defaultEnabled)
                .accessibilityIdentifier("settings.captureSharpening.defaultEnabled")

            Picker(L10n.text("初始半径"), selection: Binding(
                get: { radiusMode.rawValue },
                set: { defaultRadiusModeRaw = $0 }
            )) {
                Text(L10n.text("自动")).tag(CaptureSharpeningDefaultRadiusMode.auto.rawValue)
                Text(L10n.text("指定数值")).tag(CaptureSharpeningDefaultRadiusMode.fixed.rawValue)
            }
            .id("csDefaultRadius.\(localizationLocale.identifier)")
            .disabled(!defaultEnabled)
            .accessibilityIdentifier("settings.captureSharpening.defaultRadiusMode")

            if radiusMode == .fixed {
                HStack(spacing: 10) {
                    Slider(
                        value: Binding(
                            get: { clampedRadius },
                            set: { defaultRadiusPx = (CaptureSharpeningDefaults.clampedRadius($0) * 100).rounded() / 100 }
                        ),
                        in: CaptureSharpeningSettings.radiusRange,
                        step: 0.01
                    )
                    .disabled(!defaultEnabled)
                    .accessibilityIdentifier("settings.captureSharpening.defaultRadiusPx")

                    Text(String(format: "%.2f px", locale: Locale(identifier: "en_US_POSIX"), clampedRadius))
                        .font(.callout.monospacedDigit())
                        .foregroundStyle(.secondary)
                        .frame(width: 58, alignment: .trailing)
                }
            }

            Text(L10n.text("仅影响尚未编辑的新照片；已保存的编辑记录与预设不受影响。"))
                .font(.callout)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}

struct CaptureSharpeningEditorObserver: ViewModifier {
    @Bindable var model: EditorModel
    let actualPixelZoomRatio: CGFloat
    @Binding var showsProcessingSettings: Bool
    @Binding var workspaceLayout: MacWorkspaceLayout
    let zoomToActualPixels: () -> Void

    func body(content: Content) -> some View {
        content
            .onChange(of: actualPixelZoomRatio, initial: true) { _, ratio in
                if abs(model.viewportActualZoomRatio - ratio) > 0.002 {
                    model.viewportActualZoomRatio = ratio
                }
            }
            .onChange(of: model.captureSharpeningZoomTo100RequestToken) { _, _ in
                guard model.file != nil, model.geometryDraft == nil else { return }
                zoomToActualPixels()
            }
            .onChange(of: model.dismissProcessingSettingsToken) { _, _ in
                showsProcessingSettings = false
                workspaceLayout.setMode(.editing)
                workspaceLayout.showInspector()
            }
    }
}
