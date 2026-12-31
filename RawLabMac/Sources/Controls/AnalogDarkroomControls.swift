import RawLabKit
import RawLabNative
import SwiftUI

struct MacAnalogDarkroomControls: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel

    @State private var showDiffusionAdvanced: Bool
    @State private var showFilmAdvanced: Bool

    init(model: EditorModel, showDiffusionAdvanced: Bool = false, showFilmAdvanced: Bool = false) {
        self.model = model
        _showDiffusionAdvanced = State(initialValue: showDiffusionAdvanced)
        _showFilmAdvanced = State(initialValue: showFilmAdvanced)
    }

    var catalog: AnalogCatalog? { AnalogBridge.catalog() }

    private var diffusion: OpticalDiffusionSettings { model.settings.opticalDiffusionSettings }
    var film: FilmEmulsionSettings { model.settings.filmEmulsionSettings }

    var selectedStockItem: AnalogStockCatalogItem? {
        catalog?.stockItem(named: film.stock)
    }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 10) {
            headerBar
            diffusionCard
            Divider()
            filmCard(showAdvanced: $showFilmAdvanced)
        }
        .frame(maxWidth: 720)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("analog.darkroom.panel")
    }


    private var headerBar: some View {
        HStack(spacing: 6) {
            Spacer(minLength: 4)

            Button {
                ParameterValueField.cancelPendingInputs()
                model.settings.resetAnalog()
            } label: {
                Image(systemName: "arrow.counterclockwise")
                    .frame(width: 24, height: 24)
            }
            .buttonStyle(.borderless)
            .disabled(model.settings.isAnalogDefault)
            .help(L10n.text("重置光学暗房"))
            .accessibilityLabel(L10n.text("重置光学暗房"))
            .accessibilityIdentifier("analog.resetAll")
        }
    }


    private var diffusionCard: some View {
        let families = catalog?.diffusionFamilies ?? ["Shadow-Retaining Mist", "Sparkle Highlight Veil"]
        let presets = catalog?.presets(forFamily: diffusion.family) ?? []

        return VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 6) {
                Toggle(isOn: Binding(
                    get: { diffusion.enabled },
                    set: { enabled in
                        var next = diffusion
                        next.enabled = enabled
                        model.settings.opticalDiffusionSettings = next
                    }
                )) {
                    HStack(spacing: 5) {
                        Text(L10n.text("物理柔光镜"))
                            .font(.system(size: 12, weight: .semibold))
                        Text("1")
                            .font(.system(size: 9, weight: .bold))
                            .padding(.horizontal, 4)
                            .padding(.vertical, 1)
                            .background(Color.secondary.opacity(0.2), in: Capsule())
                            .foregroundStyle(.secondary)
                    }
                }
                .toggleStyle(.switch)
                .controlSize(.mini)
                .accessibilityIdentifier("analog.diffusion.enabled")

                Spacer(minLength: 4)
            }

            if diffusion.enabled {
                HStack(spacing: 6) {
                    Text(L10n.text("滤镜系列"))
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                        .frame(width: 72, alignment: .leading)
                    Picker(L10n.text("滤镜系列"), selection: Binding(
                        get: { diffusion.family },
                        set: { newFamily in
                            var next = diffusion
                            next.family = newFamily
                            if let first = catalog?.presets(forFamily: newFamily).first {
                                next.preset = first.preset
                            }
                            model.settings.opticalDiffusionSettings = next
                        }
                    )) {
                        ForEach(families, id: \.self) { fam in
                            Text(fam).tag(fam)
                        }
                        if !families.contains(diffusion.family) {
                            Text(diffusion.family).tag(diffusion.family)
                        }
                    }
                    .labelsHidden()
                    .controlSize(.small)
                    .accessibilityIdentifier("analog.diffusion.family")
                }

                if !presets.isEmpty || !diffusion.preset.isEmpty {
                    HStack(spacing: 6) {
                        Text(L10n.text("档位"))
                            .font(.system(size: 11))
                            .foregroundStyle(.secondary)
                            .frame(width: 72, alignment: .leading)
                        Picker(L10n.text("档位"), selection: Binding(
                            get: { diffusion.preset },
                            set: { newPreset in
                                var next = diffusion
                                next.preset = newPreset
                                model.settings.opticalDiffusionSettings = next
                            }
                        )) {
                            ForEach(presets) { item in
                                Text(item.preset).tag(item.preset)
                            }
                            if !presets.contains(where: { $0.preset == diffusion.preset }) {
                                Text(diffusion.preset).tag(diffusion.preset)
                            }
                        }
                        .labelsHidden()
                        .controlSize(.small)
                        .accessibilityIdentifier("analog.diffusion.preset")
                    }
                }

                ParameterRow(
                    title: L10n.text("柔光强度"),
                    value: Binding(
                        get: { diffusion.intensity * 100.0 },
                        set: { val in
                            var next = diffusion
                            next.intensity = min(3.0, max(0.0, val / 100.0))
                            model.settings.opticalDiffusionSettings = next
                        }
                    ),
                    range: 0...300,
                    defaultValue: 100,
                    unit: "%",
                    identifier: "analog.diffusion.intensity",
                    onEditingChanged: model.setInteracting,
                    compact: true
                )

                HStack(spacing: 4) {
                    Image(systemName: "camera.aperture").font(.system(size: 10)).foregroundStyle(.secondary)
                    if let manual = diffusion.focalMm {
                        Text(L10n.format("等效焦距：%.0fmm（手动覆盖）", manual))
                    } else if let exifFocal = model.settings.lensCorrection?.focalLength, exifFocal > 0 {
                        let crop = model.settings.lensCorrection?.cropFactor ?? 1.0
                        Text(L10n.format("等效焦距：%.0fmm（自动 EXIF）", exifFocal * crop))
                    } else {
                        Text(L10n.text("等效焦距：自动读取 EXIF（默认 50mm）"))
                    }
                }
                .font(.system(size: 10))
                .foregroundStyle(.secondary)

                DisclosureGroup(L10n.text("高级柔光参数"), isExpanded: $showDiffusionAdvanced) {
                    VStack(alignment: .leading, spacing: 6) {
                        Toggle(L10n.text("手动指定等效焦距"), isOn: Binding(
                            get: { diffusion.focalMm != nil },
                            set: { manual in
                                var next = diffusion
                                next.focalMm = manual ? 50.0 : nil
                                model.settings.opticalDiffusionSettings = next
                            }
                        ))
                        .controlSize(.mini)
                        if let focal = diffusion.focalMm {
                            ParameterRow(
                                title: L10n.text("焦距"),
                                value: Binding(
                                    get: { focal },
                                    set: { val in
                                        var next = diffusion
                                        next.focalMm = min(300.0, max(12.0, val))
                                        model.settings.opticalDiffusionSettings = next
                                    }
                                ),
                                range: 12...300,
                                defaultValue: 50,
                                unit: "mm",
                                identifier: "analog.diffusion.focal",
                                onEditingChanged: model.setInteracting,
                                compact: true
                            )
                        }
                        VStack(alignment: .leading, spacing: 4) {
                            Text(L10n.text("边缘边界"))
                                .font(.system(size: 11))
                                .foregroundStyle(.secondary)
                            Picker(L10n.text("边缘边界"), selection: Binding(
                                get: { diffusion.edgeMode },
                                set: { mode in
                                    var next = diffusion
                                    next.edgeMode = mode
                                    model.settings.opticalDiffusionSettings = next
                                }
                            )) {
                                Text(L10n.text("镜像")).tag(OpticalDiffusionEdgeMode.mirrored)
                                Text(L10n.text("重复")).tag(OpticalDiffusionEdgeMode.repeated)
                                Text(L10n.text("暗角")).tag(OpticalDiffusionEdgeMode.vignette)
                            }
                            .pickerStyle(.segmented)
                            .labelsHidden()
                            .controlSize(.small)
                            .frame(maxWidth: .infinity, alignment: .leading)
                        }
                        ParameterRow(
                            title: L10n.text("高光辉光增强"),
                            value: Binding(
                                get: { diffusion.highlightBoostEV },
                                set: { val in
                                    var next = diffusion
                                    next.highlightBoostEV = min(4.0, max(0.0, val))
                                    model.settings.opticalDiffusionSettings = next
                                }
                            ),
                            range: 0...4,
                            defaultValue: 0,
                            unit: "EV",
                            precision: .exposure,
                            identifier: "analog.diffusion.highlightBoost",
                            onEditingChanged: model.setInteracting,
                            compact: true
                        )
                        Toggle(L10n.text("高光色相恢复（削波灯源着色）"), isOn: Binding(
                            get: { diffusion.highlightRecovery.enabled },
                            set: { on in
                                var next = diffusion
                                next.highlightRecovery.enabled = on
                                model.settings.opticalDiffusionSettings = next
                            }
                        ))
                        .controlSize(.mini)
                        if diffusion.highlightRecovery.enabled {
                            ParameterRow(
                                title: L10n.text("恢复采样半径"),
                                value: Binding(
                                    get: { diffusion.highlightRecovery.radius },
                                    set: { val in
                                        var next = diffusion
                                        next.highlightRecovery.radius = min(32.0, max(1.0, val))
                                        model.settings.opticalDiffusionSettings = next
                                    }
                                ),
                                range: 1...32,
                                defaultValue: 8,
                                unit: "px",
                                identifier: "analog.diffusion.recoveryRadius",
                                onEditingChanged: model.setInteracting,
                                compact: true
                            )
                            ParameterRow(
                                title: L10n.text("恢复饱和度"),
                                value: Binding(
                                    get: { diffusion.highlightRecovery.saturation * 100.0 },
                                    set: { val in
                                        var next = diffusion
                                        next.highlightRecovery.saturation = min(3.0, max(0.0, val / 100.0))
                                        model.settings.opticalDiffusionSettings = next
                                    }
                                ),
                                range: 0...300,
                                defaultValue: 200,
                                unit: "%",
                                identifier: "analog.diffusion.recoverySat",
                                onEditingChanged: model.setInteracting,
                                compact: true
                            )
                        }
                    }
                    .padding(.top, 4)
                }
                .font(.system(size: 11, weight: .medium))
                .foregroundStyle(.secondary)
                .accessibilityIdentifier("analog.diffusion.advanced")
            }
        }
    }
}
