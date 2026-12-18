import RawLabKit
import RawLabNative
import SwiftUI

extension MacAnalogDarkroomControls {
    var negativeScanSection: some View {
        let activePresetID = AnalogNegativeScanPreset.selectionID(for: film.negativeScan)

        return VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 6) {
                Text(L10n.text("扫描预设"))
                    .font(.system(size: 11))
                    .foregroundStyle(.secondary)
                    .frame(width: 72, alignment: .leading)
                Picker(L10n.text("扫描预设"), selection: Binding(
                    get: { activePresetID },
                    set: { newID in
                        guard let preset = AnalogNegativeScanPreset(rawValue: newID) else { return }
                        var next = film
                        next.negativeScan = preset.settings
                        model.settings.filmEmulsionSettings = next
                    }
                )) {
                    ForEach(AnalogNegativeScanPreset.allCases) { preset in
                        Text(L10n.text(preset.titleKey)).tag(preset.id)
                    }
                    if activePresetID == AnalogNegativeScanPreset.customID {
                        Text(L10n.text(AnalogNegativeScanPreset.customTitleKey)).tag(AnalogNegativeScanPreset.customID)
                    }
                }
                .labelsHidden()
                .controlSize(.small)
                .accessibilityIdentifier("analog.film.scanPreset")
            }

            Toggle(L10n.text("扫描自动白平衡"), isOn: Binding(
                get: { film.negativeScan.autoWb == .smallerCast },
                set: { on in
                    var next = film
                    next.negativeScan.autoWb = on ? .smallerCast : .off
                    model.settings.filmEmulsionSettings = next
                }
            ))
            .controlSize(.mini)
            .accessibilityIdentifier("analog.film.scan.autoWb")

            ParameterRow(
                title: L10n.text("扫描曝光"),
                value: Binding(
                    get: { film.negativeScan.exposureEV },
                    set: { val in
                        var next = film
                        next.negativeScan.exposureEV = min(4.0, max(-4.0, val))
                        model.settings.filmEmulsionSettings = next
                    }
                ),
                range: -4...4,
                defaultValue: 0,
                unit: "EV",
                precision: .exposure,
                identifier: "analog.film.scan.exposure",
                onEditingChanged: model.setInteracting,
                compact: true
            )

            ParameterRow(
                title: L10n.text("扫描反差"),
                value: Binding(
                    get: { film.negativeScan.contrast },
                    set: { val in
                        var next = film
                        next.negativeScan.contrast = min(2.0, max(0.5, val))
                        model.settings.filmEmulsionSettings = next
                    }
                ),
                range: 0.5...2.0,
                defaultValue: 1.0,
                unit: "",
                precision: .exposure,
                identifier: "analog.film.scan.contrast",
                onEditingChanged: model.setInteracting,
                compact: true
            )

            ParameterRow(
                title: L10n.text("青色滤色"),
                value: Binding(
                    get: { film.negativeScan.cyan * 100.0 },
                    set: { val in
                        var next = film
                        next.negativeScan.cyan = min(1.0, max(-1.0, val / 100.0))
                        model.settings.filmEmulsionSettings = next
                    }
                ),
                range: -100...100,
                defaultValue: 0,
                unit: "%",
                identifier: "analog.film.scan.cyan",
                onEditingChanged: model.setInteracting,
                compact: true
            )

            ParameterRow(
                title: L10n.text("品红滤色"),
                value: Binding(
                    get: { film.negativeScan.magenta * 100.0 },
                    set: { val in
                        var next = film
                        next.negativeScan.magenta = min(1.0, max(-1.0, val / 100.0))
                        model.settings.filmEmulsionSettings = next
                    }
                ),
                range: -100...100,
                defaultValue: 0,
                unit: "%",
                identifier: "analog.film.scan.magenta",
                onEditingChanged: model.setInteracting,
                compact: true
            )

            ParameterRow(
                title: L10n.text("黄色滤色"),
                value: Binding(
                    get: { film.negativeScan.yellow * 100.0 },
                    set: { val in
                        var next = film
                        next.negativeScan.yellow = min(1.0, max(-1.0, val / 100.0))
                        model.settings.filmEmulsionSettings = next
                    }
                ),
                range: -100...100,
                defaultValue: 0,
                unit: "%",
                identifier: "analog.film.scan.yellow",
                onEditingChanged: model.setInteracting,
                compact: true
            )

            DisclosureGroup(L10n.text("光源光谱参数")) {
                VStack(alignment: .leading, spacing: 6) {
                    ParameterRow(
                        title: L10n.text("红光波长"),
                        value: Binding(
                            get: { film.negativeScan.redNm },
                            set: { val in
                                var next = film
                                next.negativeScan.redNm = min(700.0, max(590.0, val))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 590...700,
                        defaultValue: 650,
                        unit: "nm",
                        identifier: "analog.film.scan.redNm",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                    ParameterRow(
                        title: L10n.text("绿光波长"),
                        value: Binding(
                            get: { film.negativeScan.greenNm },
                            set: { val in
                                var next = film
                                next.negativeScan.greenNm = min(590.0, max(500.0, val))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 500...590,
                        defaultValue: 545,
                        unit: "nm",
                        identifier: "analog.film.scan.greenNm",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                    ParameterRow(
                        title: L10n.text("蓝光波长"),
                        value: Binding(
                            get: { film.negativeScan.blueNm },
                            set: { val in
                                var next = film
                                next.negativeScan.blueNm = min(495.0, max(410.0, val))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 410...495,
                        defaultValue: 450,
                        unit: "nm",
                        identifier: "analog.film.scan.blueNm",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                    ParameterRow(
                        title: L10n.text("光源带宽"),
                        value: Binding(
                            get: { film.negativeScan.bandwidthNm },
                            set: { val in
                                var next = film
                                next.negativeScan.bandwidthNm = min(100.0, max(10.0, val))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 10...100,
                        defaultValue: 40,
                        unit: "nm",
                        identifier: "analog.film.scan.bandwidthNm",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                }
                .padding(.top, 4)
            }
            .font(.system(size: 11, weight: .medium))
            .foregroundStyle(.secondary)
            .accessibilityIdentifier("analog.film.scan.spectrum")
        }
    }
}
