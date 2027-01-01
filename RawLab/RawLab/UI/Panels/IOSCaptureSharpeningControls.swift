import RawLabKit
import SwiftUI

struct IOSCaptureSharpeningControls: View {
    let coordinator: EditorCoordinator
    let viewModel: RawEditorViewModel
    let onEditingChanged: (Bool) -> Void
    @State private var fineExpanded = false

    private var workingSettings: RawSettings { coordinator.workingSettings }
    private var cs: CaptureSharpeningSettings { workingSettings.captureSharpening }
    private var report: CaptureSharpeningReport? { viewModel.captureSharpeningReport }
    private var isV4: Bool { workingSettings.processing.supportsRawFrontEndV4 }
    private var aiActive: Bool { workingSettings.activeAIDenoise }
    private var canEdit: Bool { coordinator.canEditCaptureSharpening }
    private var controlsEnabled: Bool { canEdit && cs.enabled }
    private var canReset: Bool {
        canEdit && coordinator.resetModified(.tool(.captureSharpening))
    }

    private var displayedRadius: Double {
        if cs.radiusMode == .auto, let sigma = report?.estimatedAutoSigma,
           CaptureSharpeningSettings.radiusRange.contains(sigma) {
            return sigma
        }
        return cs.radius
    }

    private var autoEstimateCaption: String? {
        guard let report else { return nil }
        let sigma = report.estimatedAutoSigma > 0 ? report.estimatedAutoSigma : report.appliedSigma
        guard sigma > 0 else { return nil }
        let sigmaText = String(format: "%.2f px", locale: L10n.locale, sigma)
        var parts = [L10n.format("自动估计：%@", sigmaText)]
        if let sourceLabel = autoSourceLabel(report.autoSource) {
            parts.append(sourceLabel)
        }
        if report.aperture > 0 {
            parts.append(String(format: "f/%.1f", locale: L10n.locale, report.aperture))
        }
        if report.pixelPitchUm > 0 {
            parts.append(String(format: "%.2f μm", locale: L10n.locale, report.pixelPitchUm))
        }
        return parts.joined(separator: " · ")
    }

    private func autoSourceLabel(_ source: CaptureSharpeningAutoSource) -> String? {
        switch source {
        case .none: return nil
        case .exifAndImage: return L10n.text("EXIF 衍射 + 图像估计")
        case .exifOnly: return L10n.text("EXIF 衍射估计")
        case .imageOnly: return L10n.text("图像锐度估计")
        case .fallback: return L10n.text("默认基准")
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            headerRow
            Text(L10n.text("恢复镜头和传感器损失的细节，让焦内更清晰。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            if !isV4 {
                v1ToV3Banner
            } else {
                if aiActive {
                    aiDenoiseBanner
                }
                if coordinator.isBelowActualSizeForCaptureSharpening {
                    zoomBanner
                }
                radiusControls
                thresholdControls
                maskPreviewSection
                fineAdjustmentsSection
            }
        }
        .padding(.horizontal, 16)
        .padding(.bottom, 12)
        .onDisappear { viewModel.clearCaptureSharpeningMaskPreviewCache() }
    }

    private var headerRow: some View {
        HStack(spacing: 8) {
            Text(L10n.text("捕获锐化"))
                .font(.subheadline.weight(.semibold))
            Text(L10n.text("RAW 前端"))
                .font(.caption2.weight(.semibold))
                .foregroundStyle(.yellow)
                .padding(.horizontal, 6)
                .padding(.vertical, 2)
                .background(Color.yellow.opacity(0.16), in: Capsule())
            Spacer(minLength: 4)
            Button {
                coordinator.requestEditorReset(.tool(.captureSharpening))
            } label: {
                Image(systemName: "arrow.counterclockwise")
                    .font(.subheadline)
                    .frame(minWidth: 36, minHeight: 36)
            }
            .buttonStyle(.plain)
            .foregroundStyle(canReset ? Color.primary : Color.secondary.opacity(0.5))
            .disabled(!canReset)
            .accessibilityLabel(L10n.text("重置捕获锐化"))
            .accessibilityIdentifier("captureSharpening.reset")

            Toggle(L10n.text("捕获锐化"), isOn: Binding(
                get: { cs.enabled },
                set: { enabled in
                    coordinator.updateCaptureSharpening { $0.enabled = enabled }
                    if !enabled {
                        viewModel.clearCaptureSharpeningMaskPreviewCache()
                    }
                }
            ))
            .labelsHidden()
            .disabled(!canEdit)
            .accessibilityLabel(L10n.text("启用捕获锐化"))
            .accessibilityIdentifier("captureSharpening.enabled")
        }
    }

    private var v1ToV3Banner: some View {
        HStack(spacing: 10) {
            Text(L10n.text("捕获锐化需要处理 v4。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 8)
            Button(L10n.text("切换至 v4")) {
                coordinator.switchProcessingToV4ForCaptureSharpening()
            }
            .buttonStyle(.borderedProminent)
            .controlSize(.small)
            .disabled(coordinator.editorBusy)
            .accessibilityIdentifier("captureSharpening.switchToV4")
        }
        .padding(10)
        .background(Color(.secondarySystemFill), in: RoundedRectangle(cornerRadius: 10))
        .accessibilityIdentifier("captureSharpening.v4Banner")
    }

    private var aiDenoiseBanner: some View {
        Text(L10n.text("AI 降噪开启时不生效。"))
            .font(.caption)
            .foregroundStyle(.orange)
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(10)
            .background(Color.orange.opacity(0.12), in: RoundedRectangle(cornerRadius: 10))
            .accessibilityIdentifier("captureSharpening.aiBanner")
    }

    private var zoomBanner: some View {
        HStack(spacing: 8) {
            Text(L10n.text("建议在 100% 缩放下查看捕获锐化细节。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 4)
            Button(L10n.text("缩放至 1:1")) {
                coordinator.zoomToActualSizeForCaptureSharpening()
            }
            .buttonStyle(.bordered)
            .controlSize(.small)
            .accessibilityIdentifier("captureSharpening.zoomTo100")
        }
        .padding(10)
        .background(Color(.secondarySystemFill), in: RoundedRectangle(cornerRadius: 10))
        .accessibilityIdentifier("captureSharpening.zoomBanner")
    }

    private var radiusControls: some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle(L10n.text("自动半径"), isOn: Binding(
                get: { cs.radiusMode == .auto },
                set: { isAuto in
                    coordinator.updateCaptureSharpening { value in
                        if isAuto {
                            value.radiusMode = .auto
                        } else {
                            value.radiusMode = .manual
                            if let sigma = report?.estimatedAutoSigma,
                               CaptureSharpeningSettings.radiusRange.contains(sigma) {
                                value.radius = (sigma * 100).rounded() / 100
                            }
                        }
                    }
                }
            ))
            .frame(minHeight: 40)
            .disabled(!controlsEnabled)
            .accessibilityIdentifier("captureSharpening.autoRadius")

            AdjustmentControl(
                title: L10n.text("半径"),
                value: Binding(
                    get: { displayedRadius },
                    set: { radius in
                        coordinator.updateCaptureSharpening { value in
                            value.radiusMode = .manual
                            value.radius = CaptureSharpeningDefaults.clampedRadius(radius)
                        }
                    }
                ),
                range: CaptureSharpeningSettings.radiusRange,
                step: 0.01,
                defaultValue: CaptureSharpeningSettings.defaultRadius,
                unit: "px",
                formatter: { String(format: "%.2f", locale: L10n.locale, $0) },
                identifier: "value.captureSharpeningRadius",
                onEditingChanged: onEditingChanged
            )
            .disabled(!controlsEnabled || cs.radiusMode == .auto)

            if let autoEstimateCaption {
                Text(autoEstimateCaption)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("captureSharpening.autoEstimate")
            }
        }
    }

    private var thresholdControls: some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle(L10n.text("自动噪声保护"), isOn: Binding(
                get: { cs.thresholdMode == .auto },
                set: { isAuto in
                    coordinator.updateCaptureSharpening { value in
                        value.thresholdMode = isAuto ? .auto : .manual
                    }
                }
            ))
            .frame(minHeight: 40)
            .disabled(!controlsEnabled)
            .accessibilityIdentifier("captureSharpening.autoThreshold")

            AdjustmentControl(
                title: L10n.text("噪声保护"),
                value: Binding(
                    get: { cs.threshold },
                    set: { threshold in
                        let clamped = min(
                            CaptureSharpeningSettings.thresholdRange.upperBound,
                            max(CaptureSharpeningSettings.thresholdRange.lowerBound, threshold)
                        )
                        coordinator.updateCaptureSharpening { value in
                            value.thresholdMode = .manual
                            value.threshold = clamped
                        }
                    }
                ),
                range: CaptureSharpeningSettings.thresholdRange,
                step: 1,
                defaultValue: CaptureSharpeningSettings.defaultThreshold,
                formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                identifier: "value.captureSharpeningThreshold",
                onEditingChanged: onEditingChanged
            )
            .disabled(!controlsEnabled || cs.thresholdMode == .auto)
        }
    }

    private var maskPreviewSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Button {
                let nextActive = !viewModel.captureSharpeningMaskPreviewActive
                viewModel.setCaptureSharpeningMaskPreview(nextActive, settings: workingSettings)
            } label: {
                Text(L10n.text("锐化蒙版预览"))
                    .font(.subheadline.weight(.medium))
                    .frame(maxWidth: .infinity, minHeight: 44)
                    .background(
                        RoundedRectangle(cornerRadius: 10)
                            .fill(viewModel.captureSharpeningMaskPreviewActive
                                  ? Color.yellow.opacity(0.25)
                                  : Color(.secondarySystemFill))
                    )
                    .overlay(
                        RoundedRectangle(cornerRadius: 10)
                            .stroke(viewModel.captureSharpeningMaskPreviewActive ? Color.yellow : Color.clear, lineWidth: 1)
                    )
            }
            .buttonStyle(.plain)
            .disabled(!controlsEnabled)
            .accessibilityAddTraits(viewModel.captureSharpeningMaskPreviewActive ? .isSelected : [])
            .accessibilityIdentifier("captureSharpening.maskPreview")

            Text(L10n.text("白色：锐化区域 · 黑色：噪声保护 · 红色：高光裁切保护"))
                .font(.caption2)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("captureSharpening.maskLegend")
        }
    }

    private var fineAdjustmentsSection: some View {
        DisclosureGroup(L10n.text("精细调整"), isExpanded: $fineExpanded) {
            VStack(alignment: .leading, spacing: 8) {
                AdjustmentControl(
                    title: L10n.text("迭代次数"),
                    value: Binding(
                        get: { Double(cs.iterations) },
                        set: { count in
                            let clamped = min(
                                CaptureSharpeningSettings.iterationsRange.upperBound,
                                max(CaptureSharpeningSettings.iterationsRange.lowerBound, Int(count.rounded()))
                            )
                            coordinator.updateCaptureSharpening { $0.iterations = clamped }
                        }
                    ),
                    range: Double(CaptureSharpeningSettings.iterationsRange.lowerBound)...Double(CaptureSharpeningSettings.iterationsRange.upperBound),
                    step: 1,
                    defaultValue: Double(CaptureSharpeningSettings.defaultIterations),
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "value.captureSharpeningIterations",
                    onEditingChanged: onEditingChanged
                )
                .disabled(!controlsEnabled)

                Toggle(L10n.text("防振铃"), isOn: Binding(
                    get: { cs.antiRinging },
                    set: { enabled in
                        coordinator.updateCaptureSharpening { $0.antiRinging = enabled }
                    }
                ))
                .frame(minHeight: 40)
                .disabled(!controlsEnabled)
                .accessibilityIdentifier("captureSharpening.antiRinging")

                AdjustmentControl(
                    title: L10n.text("角部半径增强"),
                    value: Binding(
                        get: { cs.cornerBoost },
                        set: { boost in
                            let clamped = min(
                                CaptureSharpeningSettings.cornerBoostRange.upperBound,
                                max(CaptureSharpeningSettings.cornerBoostRange.lowerBound, boost)
                            )
                            coordinator.updateCaptureSharpening { $0.cornerBoost = clamped }
                        }
                    ),
                    range: CaptureSharpeningSettings.cornerBoostRange,
                    step: 0.01,
                    defaultValue: CaptureSharpeningSettings.defaultCornerBoost,
                    unit: "px",
                    formatter: { String(format: "%.2f", locale: L10n.locale, $0) },
                    identifier: "value.captureSharpeningCornerBoost",
                    onEditingChanged: onEditingChanged
                )
                .disabled(!controlsEnabled)
            }
            .padding(.top, 6)
        }
        .accessibilityIdentifier("captureSharpening.fineAdjustments")
    }
}
