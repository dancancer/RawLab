import RawLabKit
import RawLabNative
import SwiftUI

extension IOSAnalogDarkroomPanel {
    var negativeScanSection: some View {
        let activePresetID = AnalogNegativeScanPreset.selectionID(for: film.negativeScan)

        return VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: 8) {
                Text(L10n.text("扫描预设"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: true, vertical: false)
                Spacer(minLength: 8)
                Picker(L10n.text("扫描预设"), selection: Binding(
                    get: { activePresetID },
                    set: { newID in
                        guard let preset = AnalogNegativeScanPreset(rawValue: newID) else { return }
                        film.negativeScan = preset.settings
                    }
                )) {
                    ForEach(AnalogNegativeScanPreset.allCases) { preset in
                        Text(L10n.text(preset.titleKey)).tag(preset.id)
                    }
                    if activePresetID == AnalogNegativeScanPreset.customID {
                        Text(L10n.text(AnalogNegativeScanPreset.customTitleKey)).tag(AnalogNegativeScanPreset.customID)
                    }
                }
                .pickerStyle(.menu)
                .lineLimit(1)
                .accessibilityIdentifier("analog.film.scanPreset")
            }

            Toggle(L10n.text("扫描自动白平衡"), isOn: Binding(
                get: { film.negativeScan.autoWb == .smallerCast },
                set: { film.negativeScan.autoWb = $0 ? .smallerCast : .off }
            ))
            .font(.caption)
            .tint(.yellow)
            .accessibilityIdentifier("analog.film.scan.autoWb")

            sliderRow(
                title: L10n.text("扫描曝光"),
                value: $film.negativeScan.exposureEV,
                range: -4...4,
                step: 0.05,
                display: String(format: "%+.2f EV", film.negativeScan.exposureEV),
                identifier: "analog.film.scan.exposure"
            )

            sliderRow(
                title: L10n.text("扫描反差"),
                value: $film.negativeScan.contrast,
                range: 0.5...2.0,
                step: 0.05,
                display: String(format: "%.2f", film.negativeScan.contrast),
                identifier: "analog.film.scan.contrast"
            )

            sliderRow(
                title: L10n.text("青色滤色"),
                value: Binding(
                    get: { film.negativeScan.cyan * 100 },
                    set: { film.negativeScan.cyan = min(1, max(-1, $0 / 100)) }
                ),
                range: -100...100,
                step: 1,
                display: "\(Int(round(film.negativeScan.cyan * 100)))%",
                identifier: "analog.film.scan.cyan"
            )

            sliderRow(
                title: L10n.text("品红滤色"),
                value: Binding(
                    get: { film.negativeScan.magenta * 100 },
                    set: { film.negativeScan.magenta = min(1, max(-1, $0 / 100)) }
                ),
                range: -100...100,
                step: 1,
                display: "\(Int(round(film.negativeScan.magenta * 100)))%",
                identifier: "analog.film.scan.magenta"
            )

            sliderRow(
                title: L10n.text("黄色滤色"),
                value: Binding(
                    get: { film.negativeScan.yellow * 100 },
                    set: { film.negativeScan.yellow = min(1, max(-1, $0 / 100)) }
                ),
                range: -100...100,
                step: 1,
                display: "\(Int(round(film.negativeScan.yellow * 100)))%",
                identifier: "analog.film.scan.yellow"
            )

            DisclosureGroup(L10n.text("光源光谱参数")) {
                VStack(alignment: .leading, spacing: 10) {
                    sliderRow(
                        title: L10n.text("红光波长"),
                        value: $film.negativeScan.redNm,
                        range: 590...700,
                        step: 1,
                        display: "\(Int(round(film.negativeScan.redNm))) nm",
                        identifier: "analog.film.scan.redNm"
                    )
                    sliderRow(
                        title: L10n.text("绿光波长"),
                        value: $film.negativeScan.greenNm,
                        range: 500...590,
                        step: 1,
                        display: "\(Int(round(film.negativeScan.greenNm))) nm",
                        identifier: "analog.film.scan.greenNm"
                    )
                    sliderRow(
                        title: L10n.text("蓝光波长"),
                        value: $film.negativeScan.blueNm,
                        range: 410...495,
                        step: 1,
                        display: "\(Int(round(film.negativeScan.blueNm))) nm",
                        identifier: "analog.film.scan.blueNm"
                    )
                    sliderRow(
                        title: L10n.text("光源带宽"),
                        value: $film.negativeScan.bandwidthNm,
                        range: 10...100,
                        step: 1,
                        display: "\(Int(round(film.negativeScan.bandwidthNm))) nm",
                        identifier: "analog.film.scan.bandwidthNm"
                    )
                }
                .padding(.top, 6)
            }
            .font(.caption.weight(.medium))
            .accessibilityIdentifier("analog.film.scan.spectrum")
        }
    }
}
