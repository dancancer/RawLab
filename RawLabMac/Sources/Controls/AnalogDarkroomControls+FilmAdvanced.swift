import RawLabKit
import RawLabNative
import SwiftUI

extension MacAnalogDarkroomControls {
    // MARK: - Stage 2: Advanced Darkroom Drawer

    func filmAdvancedDrawer(isExpanded: Binding<Bool>) -> some View {
        DisclosureGroup(L10n.text("高级暗房参数"), isExpanded: isExpanded) {
            VStack(alignment: .leading, spacing: 6) {
                ParameterRow(
                    title: L10n.text("胶片显影曝光"),
                    value: Binding(
                        get: { film.exposureEV },
                        set: { val in
                            var next = film
                            next.exposureEV = min(4.0, max(-4.0, val))
                            model.settings.filmEmulsionSettings = next
                        }
                    ),
                    range: -4...4,
                    defaultValue: 0,
                    unit: "EV",
                    precision: .exposure,
                    identifier: "analog.film.exposure",
                    onEditingChanged: model.setInteracting,
                    compact: true
                )

                if film.halation.enabled {
                    ParameterRow(
                        title: L10n.text("光晕阈值"),
                        value: Binding(
                            get: { film.halation.thresholdEV },
                            set: { val in
                                var next = film
                                next.halation.thresholdEV = min(5.0, max(-1.0, val))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: -1...5,
                        defaultValue: 1.6,
                        unit: "EV",
                        precision: .exposure,
                        identifier: "analog.film.halation.threshold",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                    ParameterRow(
                        title: L10n.text("光晕扩散半径"),
                        value: Binding(
                            get: { film.halation.radiusScale * 100.0 },
                            set: { val in
                                var next = film
                                next.halation.radiusScale = min(4.0, max(0.25, val / 100.0))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 25...400,
                        defaultValue: 100,
                        unit: "%",
                        identifier: "analog.film.halation.radius",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                    ParameterRow(
                        title: L10n.text("琥珀色比例"),
                        value: Binding(
                            get: { film.halation.amberRatio * 100.0 },
                            set: { val in
                                var next = film
                                next.halation.amberRatio = min(1.0, max(0.0, val / 100.0))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 0...100,
                        defaultValue: 26,
                        unit: "%",
                        identifier: "analog.film.halation.amber",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                }

                if film.grain.enabled {
                    let manualIso = film.grain.isoOverride.flatMap { $0 > 0 ? $0 : nil }
                    Toggle(L10n.text("手动迫冲/降冲 ISO"), isOn: Binding(
                        get: { manualIso != nil },
                        set: { manual in
                            var next = film
                            next.grain.isoOverride = manual ? (selectedStockItem?.nativeIso ?? 400.0) : nil
                            model.settings.filmEmulsionSettings = next
                        }
                    ))
                    .controlSize(.mini)

                    if let isoVal = manualIso {
                        ParameterRow(
                            title: L10n.text("模拟 ISO"),
                            value: Binding(
                                get: { isoVal },
                                set: { val in
                                    var next = film
                                    next.grain.isoOverride = min(AnalogGrainSettings.manualIsoSliderRange.upperBound,
                                                                 max(AnalogGrainSettings.manualIsoSliderRange.lowerBound, val))
                                    model.settings.filmEmulsionSettings = next
                                }
                            ),
                            range: AnalogGrainSettings.manualIsoSliderRange,
                            defaultValue: selectedStockItem?.nativeIso ?? 400.0,
                            unit: "",
                            identifier: "analog.film.grain.iso",
                            onEditingChanged: model.setInteracting,
                            compact: true
                        )
                    }

                    ParameterRow(
                        title: L10n.text("曝光联动强度"),
                        value: Binding(
                            get: { film.grain.exposureCoupling * 100.0 },
                            set: { val in
                                var next = film
                                next.grain.exposureCoupling = min(2.0, max(0.0, val / 100.0))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 0...200,
                        defaultValue: 100,
                        unit: "%",
                        identifier: "analog.film.grain.exposureCoupling",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                }

                Divider()

                Text(L10n.text("冲印暗房调色 (Lab)"))
                    .font(.system(size: 11, weight: .semibold))
                ParameterRow(
                    title: L10n.text("染料鲜艳度"),
                    value: Binding(
                        get: { film.lab.vibrance * 100.0 },
                        set: { val in
                            var next = film
                            next.lab.vibrance = min(1.0, max(-1.0, val / 100.0))
                            model.settings.filmEmulsionSettings = next
                        }
                    ),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    identifier: "analog.film.lab.vibrance",
                    onEditingChanged: model.setInteracting,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("色彩密度"),
                    value: Binding(
                        get: { film.lab.density * 100.0 },
                        set: { val in
                            var next = film
                            next.lab.density = min(1.0, max(-1.0, val / 100.0))
                            model.settings.filmEmulsionSettings = next
                        }
                    ),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    identifier: "analog.film.lab.density",
                    onEditingChanged: model.setInteracting,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("色相分离"),
                    value: Binding(
                        get: { film.lab.separation * 100.0 },
                        set: { val in
                            var next = film
                            next.lab.separation = min(1.0, max(-1.0, val / 100.0))
                            model.settings.filmEmulsionSettings = next
                        }
                    ),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    identifier: "analog.film.lab.separation",
                    onEditingChanged: model.setInteracting,
                    compact: true
                )

                Divider()

                Toggle(L10n.text("化学边缘锐度 (Acutance)"), isOn: Binding(
                    get: { film.acutance.enabled },
                    set: { on in
                        var next = film
                        next.acutance.enabled = on
                        model.settings.filmEmulsionSettings = next
                    }
                ))
                .controlSize(.mini)
                if film.acutance.enabled {
                    ParameterRow(
                        title: L10n.text("锐度强度"),
                        value: Binding(
                            get: { film.acutance.amount * 100.0 },
                            set: { val in
                                var next = film
                                next.acutance.amount = min(1.5, max(0.0, val / 100.0))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 0...150,
                        defaultValue: 25,
                        unit: "%",
                        identifier: "analog.film.acutance.amount",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                }
            }
            .padding(.top, 4)
        }
        .font(.system(size: 11, weight: .medium))
        .foregroundStyle(.secondary)
        .accessibilityIdentifier("analog.film.advanced")
    }
}
