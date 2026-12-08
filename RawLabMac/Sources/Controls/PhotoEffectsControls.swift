import RawLabKit
import SwiftUI
import AppKit

struct PhotoEffectsControls: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    let tool: AdjustmentParameter
    var horizontalPadding: CGFloat = 16
    var onPreferredHeight: (CGFloat) -> Void = { _ in }
    var onReset: () -> Void = {}
    @State private var advanced = false
    @State private var showFineAdjustments = false

    private var isVignette: Bool { tool == .vignetteAmount }
    private var fineScopeIdentity: String {
        "\(model.sourceRevision.uuidString)|\(tool.rawValue)|\(model.settings.isHDREditing)"
    }
    private var vignetteParameters: [PhotoEffectParameter] {
        PhotoEffectParameter.allCases.filter { parameter in
            parameter.isVignette && (advanced || parameter == .vignetteAmount)
        }
    }

    private var grainFineModified: Bool {
        let effect = model.settings.effectSettings
        if model.settings.isHDREditing {
            return model.settings.editingEffectValue(.grainSize) != 25
                || model.settings.editingEffectValue(.grainRoughness) != 50
        }
        return effect.grainSize != 25 || effect.grainRoughness != 50 || effect.grainToneCurve != .legacy
    }

    var body: some View {
        let _ = localizationLocale
        let fineOpen = showFineAdjustments
        VStack(spacing: 0) {
            HStack(spacing: 12) {
                if isVignette {
                    Button(L10n.text(advanced ? "收起暗角参数" : "展开暗角参数")) {
                        ParameterValueField.cancelPendingInputs()
                        advanced.toggle()
                    }
                        .buttonStyle(.borderless).font(.system(size: 11))
                        .accessibilityIdentifier("effects.advanced.vignette")
                }
                Spacer(minLength: 0)
                Button {
                    ParameterValueField.cancelPendingInputs()
                    onReset()
                } label: {
                    Image(systemName: "arrow.counterclockwise").frame(width: 28, height: 28)
                }.buttonStyle(.borderless)
                    .help(L10n.format("重置%@", tool.spec.title))
                    .accessibilityLabel(L10n.format("重置%@", tool.spec.title))
                    .accessibilityIdentifier("effects.resetGroup.\(tool.rawValue)")
                    .disabled(model.settings.isEffectDefault(tool))
            }.frame(minHeight: 28)
            if isVignette {
                ForEach(vignetteParameters) { parameter in
                    effectParameterRow(parameter)
                }
            } else {
                if !model.settings.isHDREditing {
                    grainFormatPresetPicker
                }
                effectParameterRow(.grainAmount)
                Button {
                    ParameterValueField.cancelPendingInputs()
                    showFineAdjustments.toggle()
                } label: {
                    HStack(spacing: 6) {
                        Image(systemName: fineOpen ? "chevron.down" : "chevron.right")
                            .font(.system(size: 8, weight: .bold))
                            .foregroundStyle(.secondary)
                            .frame(width: 10)
                        Text(L10n.text("精细调整"))
                            .font(.system(size: 11, weight: .medium))
                            .foregroundStyle(.secondary)
                        Spacer(minLength: 4)
                        if grainFineModified {
                            Circle().fill(.yellow).frame(width: 4, height: 4).accessibilityHidden(true)
                        }
                    }
                    .padding(.horizontal, 8)
                    .padding(.vertical, 5)
                    .background(Color.primary.opacity(0.05), in: RoundedRectangle(cornerRadius: 6))
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .padding(.top, 4)
                .accessibilityIdentifier("effects.grain.fineAdjustments")
                .accessibilityValue(L10n.text(fineOpen ? "已展开" : "已收起"))
                if fineOpen {
                    VStack(alignment: .leading, spacing: 4) {
                        effectParameterRow(.grainSize)
                        effectParameterRow(.grainRoughness)
                        if !model.settings.isHDREditing {
                            grainToneCurvePicker
                        }
                    }
                    .padding(.top, 4)
                }
            }
            if let reason = disabledReason {
                Text(reason).font(.system(size: 11)).foregroundStyle(.secondary)
                    .multilineTextAlignment(.center).padding(.top, 4)
                    .accessibilityIdentifier("effects.disabledReason.\(tool.rawValue)")
            }
        }
        .frame(maxWidth: 720)
        .padding(.horizontal, horizontalPadding)
        .onAppear {
            if !isVignette {
                showFineAdjustments = grainFineModified
            }
        }
        .onChange(of: fineScopeIdentity) { _, _ in
            if !isVignette {
                showFineAdjustments = grainFineModified
            }
        }
        .onChange(of: grainFineModified) { oldVal, newVal in
            if !isVignette && !oldVal && newVal {
                showFineAdjustments = true
            }
        }
    }

    private func effectParameterRow(_ parameter: PhotoEffectParameter) -> some View {
        ParameterRow(title: parameter == .grainAmount ? L10n.text("颗粒强度") : parameter.title,
                     value: Binding(
            get: { model.settings.editingEffectValue(parameter) },
            set: { value in
                model.promoteActiveAdjustmentTool(isVignette ? .vignette : .grain)
                if isVignette { model.settings.setEffect(parameter, to: value) }
                else { model.settings.setGrainEffect(parameter, to: value) }
            }
        ), range: parameter.range, defaultValue: parameter.defaultValue,
        identifier: "effects.value.\(parameter.rawValue)", onEditingChanged: model.setInteracting)
            .disabled(isDisabled(parameter))
    }

    private var grainFormatPresetPicker: some View {
        Picker(L10n.text("颗粒画幅"), selection: Binding(
            get: { model.settings.effectSettings.grainFormatPreset },
            set: { preset in
                ParameterValueField.cancelPendingInputs()
                model.promoteActiveAdjustmentTool(.grain)
                model.settings.applyGrainFormatPreset(preset)
            }
        )) {
            ForEach(GrainFormatPreset.allCases) { preset in
                Text(preset.title).tag(preset)
            }
        }.pickerStyle(.menu).controlSize(.small)
            .id(localizationLocale.identifier)
            .accessibilityIdentifier("effects.grain.formatPreset")
            .font(.system(size: 12))
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.bottom, 4)
    }

    private var grainToneCurvePicker: some View {
        Picker(L10n.text("颗粒曲线"), selection: Binding(
            get: { model.settings.effectSettings.grainToneCurve },
            set: { curve in
                ParameterValueField.cancelPendingInputs()
                model.promoteActiveAdjustmentTool(.grain)
                model.settings.applyGrainToneCurve(curve)
            }
        )) {
            ForEach(GrainToneCurve.allCases) { curve in
                Text(curve.title).tag(curve)
            }
        }.pickerStyle(.menu).controlSize(.small)
            .id(localizationLocale.identifier)
            .accessibilityIdentifier("effects.grain.toneCurve")
            .font(.system(size: 12))
            .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var disabledReason: String? {
        if model.settings[keyPath: tool.spec.keyPath] == 0 {
            return L10n.text("强度为 0，其他参数会保留。")
        }
        if isVignette && advanced && model.settings.vignetteAmount >= 0 {
            return L10n.text("仅在暗角强度为负值时可用。")
        }
        return nil
    }

    private func isDisabled(_ parameter: PhotoEffectParameter) -> Bool {
        if parameter == .vignetteHighlights { return model.settings.vignetteAmount >= 0 }
        if parameter == .vignetteAmount || parameter == .grainAmount { return false }
        return model.settings[keyPath: tool.spec.keyPath] == 0
    }
}
