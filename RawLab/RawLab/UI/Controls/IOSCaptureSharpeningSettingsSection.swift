import RawLabKit
import SwiftUI

struct IOSCaptureSharpeningSettingsSection: View {
    @AppStorage(CaptureSharpeningDefaults.enabledPreferenceKey)
    private var enabled = true
    @AppStorage(CaptureSharpeningDefaults.radiusModePreferenceKey)
    private var radiusModeRaw = CaptureSharpeningDefaultRadiusMode.auto.rawValue
    @AppStorage(CaptureSharpeningDefaults.radiusPxPreferenceKey)
    private var fixedRadiusPx = CaptureSharpeningSettings.defaultRadius

    private var clampedRadiusBinding: Binding<Double> {
        Binding(
            get: { CaptureSharpeningDefaults.clampedRadius(fixedRadiusPx) },
            set: { fixedRadiusPx = CaptureSharpeningDefaults.clampedRadius(($0 * 100).rounded() / 100) }
        )
    }

    var body: some View {
        Section {
            Toggle(L10n.text("默认开启捕获锐化"), isOn: $enabled)
                .accessibilityIdentifier("settings.captureSharpening.enabled")

            Picker(L10n.text("初始半径"), selection: $radiusModeRaw) {
                Text(L10n.text("自动")).tag(CaptureSharpeningDefaultRadiusMode.auto.rawValue)
                Text(L10n.text("指定数值")).tag(CaptureSharpeningDefaultRadiusMode.fixed.rawValue)
            }
            .disabled(!enabled)
            .accessibilityIdentifier("settings.captureSharpening.radiusMode")

            if enabled && radiusModeRaw == CaptureSharpeningDefaultRadiusMode.fixed.rawValue {
                VStack(alignment: .leading, spacing: 6) {
                    HStack {
                        Text(L10n.text("半径"))
                        Spacer()
                        Text(String(format: "%.2f px", locale: L10n.locale, CaptureSharpeningDefaults.clampedRadius(fixedRadiusPx)))
                            .foregroundStyle(.secondary)
                            .monospacedDigit()
                    }
                    Slider(
                        value: clampedRadiusBinding,
                        in: CaptureSharpeningSettings.radiusRange,
                        step: 0.01
                    )
                    .accessibilityLabel(L10n.text("初始半径"))
                    .accessibilityIdentifier("settings.captureSharpening.radiusPx")
                }
            }
        } header: {
            Text(L10n.text("捕获锐化（新建 RAW）"))
        } footer: {
            Text(L10n.text("仅对尚未编辑的新 RAW 生效，不影响已有编辑记录。"))
        }
    }
}
