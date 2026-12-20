import RawLabKit
import RawLabNative
import SwiftUI

struct IOSAnalogDarkroomPanel: View {
    @Binding var diffusion: OpticalDiffusionSettings
    @Binding var film: FilmEmulsionSettings
    let hasLegacyLook: Bool
    let exifFocal35mm: Double?
    let onEditingChanged: (Bool) -> Void
    let onReset: () -> Void

    @State private var showDiffusionAdvanced = false
    @State private var showFilmAdvanced = false

    var catalog: AnalogCatalog? { AnalogBridge.catalog() }
    var selectedStockItem: AnalogStockCatalogItem? { catalog?.stockItem(named: film.stock) }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                headerBar
                diffusionSection
                Divider()
                filmSection
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 8)
        }
        .frame(maxHeight: 340)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("analog.darkroom.ios.panel")
    }

    private var headerBar: some View {
        HStack(spacing: 8) {
            Spacer()

            Button(action: onReset) {
                Label(L10n.text("重置"), systemImage: "arrow.counterclockwise")
                    .font(.caption.weight(.medium))
            }
            .disabled(diffusion.isDefault && film.isDefault)
            .accessibilityIdentifier("analog.resetAll")
        }
    }

    private var diffusionSection: some View {
        let families = catalog?.diffusionFamilies ?? ["Shadow-Retaining Mist", "Sparkle Highlight Veil"]
        let presets = catalog?.presets(forFamily: diffusion.family) ?? []

        return VStack(alignment: .leading, spacing: 10) {
            HStack {
                Toggle(isOn: $diffusion.enabled) {
                    Text(L10n.text("物理柔光镜")).font(.subheadline.weight(.semibold))
                }
                .tint(.yellow)
                .accessibilityIdentifier("analog.diffusion.enabled")
            }

            if diffusion.enabled {
                HStack {
                    Text(L10n.text("滤镜")).font(.caption).foregroundStyle(.secondary)
                    Spacer()
                    Picker(L10n.text("滤镜"), selection: Binding(
                        get: { diffusion.family },
                        set: { newFamily in
                            diffusion.family = newFamily
                            if let first = catalog?.presets(forFamily: newFamily).first {
                                diffusion.preset = first.preset
                            }
                        }
                    )) {
                        ForEach(families, id: \.self) { fam in
                            Text(fam).tag(fam)
                        }
                        if !families.contains(diffusion.family) {
                            Text(diffusion.family).tag(diffusion.family)
                        }
                    }
                    .pickerStyle(.menu)
                    .accessibilityIdentifier("analog.diffusion.family")

                    if !presets.isEmpty || !diffusion.preset.isEmpty {
                        Picker(L10n.text("档位"), selection: $diffusion.preset) {
                            ForEach(presets) { item in
                                Text(item.preset).tag(item.preset)
                            }
                            if !presets.contains(where: { $0.preset == diffusion.preset }) {
                                Text(diffusion.preset).tag(diffusion.preset)
                            }
                        }
                        .pickerStyle(.menu)
                        .accessibilityIdentifier("analog.diffusion.preset")
                    }
                }

                sliderRow(
                    title: L10n.text("柔光强度"),
                    value: Binding(get: { diffusion.intensity * 100 }, set: { diffusion.intensity = min(3, max(0, $0 / 100)) }),
                    range: 0...300,
                    step: 1,
                    display: "\(Int(round(diffusion.intensity * 100)))%"
                )

                if let manual = diffusion.focalMm {
                    Text(L10n.format("等效焦距：%.0fmm（手动）", manual))
                        .font(.caption2).foregroundStyle(.secondary)
                } else if let exifFocal35mm, exifFocal35mm > 0 {
                    Text(L10n.format("等效焦距：%.0fmm（自动 EXIF）", exifFocal35mm))
                        .font(.caption2).foregroundStyle(.secondary)
                } else {
                    Text(L10n.text("等效焦距：自动 EXIF（默认 50mm）"))
                        .font(.caption2).foregroundStyle(.secondary)
                }

                DisclosureGroup(L10n.text("高级柔光参数"), isExpanded: $showDiffusionAdvanced) {
                    VStack(alignment: .leading, spacing: 10) {
                        Toggle(L10n.text("手动指定等效焦距"), isOn: Binding(
                            get: { diffusion.focalMm != nil },
                            set: { diffusion.focalMm = $0 ? 50.0 : nil }
                        ))
                        .font(.caption)
                        .tint(.yellow)

                        if let focal = diffusion.focalMm {
                            sliderRow(
                                title: L10n.text("焦距"),
                                value: Binding(get: { focal }, set: { diffusion.focalMm = min(300, max(12, $0)) }),
                                range: 12...300,
                                step: 1,
                                display: "\(Int(round(focal)))mm"
                            )
                        }

                        Picker(L10n.text("边缘边界"), selection: $diffusion.edgeMode) {
                            Text(L10n.text("镜像")).tag(OpticalDiffusionEdgeMode.mirrored)
                            Text(L10n.text("重复")).tag(OpticalDiffusionEdgeMode.repeated)
                            Text(L10n.text("暗角")).tag(OpticalDiffusionEdgeMode.vignette)
                        }
                        .pickerStyle(.segmented)

                        sliderRow(
                            title: L10n.text("高光辉光增强"),
                            value: $diffusion.highlightBoostEV,
                            range: 0...4,
                            step: 0.05,
                            display: String(format: "+%.2f EV", diffusion.highlightBoostEV)
                        )

                        Toggle(L10n.text("高光色相恢复"), isOn: $diffusion.highlightRecovery.enabled)
                            .font(.caption)
                            .tint(.yellow)
                    }
                    .padding(.top, 6)
                }
                .font(.caption.weight(.medium))
            }
        }
    }

    private var filmSection: some View {
        let stocks = catalog?.stocks ?? []
        let prints = catalog?.prints ?? []
        let groupedSystems: [(id: String, title: String)] = [
            ("PhotoColor", L10n.text("C-41 彩色负片")),
            ("Vision3", L10n.text("Vision3 电影卷")),
            ("PhotoReversal", L10n.text("E-6 彩色反转片")),
            ("PhotoBW", L10n.text("黑白银盐")),
        ]

        return VStack(alignment: .leading, spacing: 10) {
            Toggle(isOn: $film.enabled) {
                Text(L10n.text("胶片显影")).font(.subheadline.weight(.semibold))
            }
            .tint(.yellow)
            .accessibilityIdentifier("analog.film.enabled")

            if film.enabled {
                if hasLegacyLook {
                    Text(L10n.text("已接管传统外观渲染，关闭后将自动恢复原外观。"))
                        .font(.caption2).foregroundStyle(.secondary)
                }

                HStack(spacing: 8) {
                    Text(L10n.text("胶卷"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: true, vertical: false)
                    Spacer(minLength: 8)
                    Picker(L10n.text("胶卷"), selection: Binding(
                        get: { film.stock },
                        set: { newStock in
                            let oldDefaultAmount = selectedStockItem?.halationDefaultAmount ?? 0.65
                            let oldDefaultAmber = selectedStockItem?.halationDefaultAmber ?? 0.26
                            film.stock = newStock
                            if let target = catalog?.stockItem(named: newStock) {
                                if abs(film.halation.amount - oldDefaultAmount) < 1e-4 {
                                    film.halation.amount = target.halationDefaultAmount
                                }
                                if abs(film.halation.amberRatio - oldDefaultAmber) < 1e-4 {
                                    film.halation.amberRatio = target.halationDefaultAmber
                                }
                            }
                        }
                    )) {
                        ForEach(groupedSystems, id: \.id) { grp in
                            let groupStocks = stocks.filter { $0.system == grp.id }
                            if !groupStocks.isEmpty {
                                Section(grp.title) {
                                    ForEach(groupStocks) { st in
                                        Text("\(st.displayName) (ISO \(Int(st.nativeIso)))").tag(st.name)
                                    }
                                }
                            }
                        }
                        let knownSystems = Set(groupedSystems.map(\.id))
                        let extraStocks = stocks.filter { !knownSystems.contains($0.system) }
                        if !extraStocks.isEmpty {
                            ForEach(extraStocks) { st in
                                Text("\(st.displayName) (ISO \(Int(st.nativeIso)))").tag(st.name)
                            }
                        }
                        if !stocks.contains(where: { $0.name == film.stock }) {
                            Text(film.stock).tag(film.stock)
                        }
                    }
                    .pickerStyle(.menu)
                    .lineLimit(1)
                    .accessibilityIdentifier("analog.film.stock")
                }

                let formatChoices = AnalogFilmFormat.uiCases.contains(film.format)
                    ? AnalogFilmFormat.uiCases
                    : AnalogFilmFormat.uiCases + [film.format]
                Picker(L10n.text("画幅"), selection: $film.format) {
                    ForEach(formatChoices) { fmt in
                        Text(fmt.label).tag(fmt)
                    }
                }
                .pickerStyle(.segmented)
                .accessibilityIdentifier("analog.film.format")

                Picker(L10n.text("输出模式"), selection: $film.outputMode) {
                    Text(L10n.text("暗房印片")).tag(AnalogFilmOutputMode.print)
                    Text(L10n.text("负片扫描")).tag(AnalogFilmOutputMode.negativeScan)
                }
                .pickerStyle(.segmented)
                .accessibilityIdentifier("analog.film.outputMode")

                if film.outputMode == .print {
                    HStack(spacing: 8) {
                        Text(L10n.text("印片纸"))
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: true, vertical: false)
                        Spacer(minLength: 8)
                        Picker(L10n.text("印片纸"), selection: $film.printProfile) {
                            Text(L10n.text("自动匹配")).tag("auto")
                            ForEach(prints, id: \.self) { pr in Text(pr).tag(pr) }
                            if film.printProfile != "auto" && film.printProfile != "none" && !prints.contains(film.printProfile) {
                                Text(film.printProfile).tag(film.printProfile)
                            }
                            Text(L10n.text("无印片")).tag("none")
                        }
                        .pickerStyle(.menu)
                        .lineLimit(1)
                        .accessibilityIdentifier("analog.film.print")
                    }
                } else {
                    negativeScanSection
                }

                sliderRow(
                    title: L10n.text("胶片强度"),
                    value: Binding(get: { film.strength * 100 }, set: { film.strength = min(1, max(0, $0 / 100)) }),
                    range: 0...100,
                    step: 1,
                    display: "\(Int(round(film.strength * 100)))%"
                )

                Toggle(L10n.text("乳剂物理光晕 (Halation)"), isOn: $film.halation.enabled)
                    .font(.caption)
                    .tint(.yellow)

                if film.halation.enabled {
                    sliderRow(
                        title: L10n.text("光晕强度"),
                        value: Binding(get: { film.halation.amount * 100 }, set: { film.halation.amount = min(2.5, max(0, $0 / 100)) }),
                        range: 0...250,
                        step: 1,
                        display: "\(Int(round(film.halation.amount * 100)))%"
                    )
                }

                Toggle(L10n.text("物理联动颗粒（画幅 × ISO × 曝光）"), isOn: $film.grain.enabled)
                    .font(.caption)
                    .tint(.yellow)

                if film.grain.enabled {
                    sliderRow(
                        title: L10n.text("颗粒强度"),
                        value: Binding(get: { film.grain.amount * 100 }, set: { film.grain.amount = min(2.5, max(0, $0 / 100)) }),
                        range: 0...250,
                        step: 1,
                        display: "\(Int(round(film.grain.amount * 100)))%"
                    )
                }

                DisclosureGroup(L10n.text("高级暗房参数"), isExpanded: $showFilmAdvanced) {
                    VStack(alignment: .leading, spacing: 10) {
                        sliderRow(
                            title: L10n.text("胶片显影曝光"),
                            value: $film.exposureEV,
                            range: -4...4,
                            step: 0.05,
                            display: String(format: "%+.2f EV", film.exposureEV)
                        )

                        if film.grain.enabled {
                            sliderRow(
                                title: L10n.text("曝光联动强度"),
                                value: Binding(get: { film.grain.exposureCoupling * 100 }, set: { film.grain.exposureCoupling = min(2, max(0, $0 / 100)) }),
                                range: 0...200,
                                step: 1,
                                display: "\(Int(round(film.grain.exposureCoupling * 100)))%"
                            )
                        }

                        Text(L10n.text("冲印暗房调色 (Lab)")).font(.caption.weight(.semibold))
                        sliderRow(
                            title: L10n.text("染料鲜艳度"),
                            value: Binding(get: { film.lab.vibrance * 100 }, set: { film.lab.vibrance = min(1, max(-1, $0 / 100)) }),
                            range: -100...100,
                            step: 1,
                            display: "\(Int(round(film.lab.vibrance * 100)))%"
                        )
                        sliderRow(
                            title: L10n.text("色彩密度"),
                            value: Binding(get: { film.lab.density * 100 }, set: { film.lab.density = min(1, max(-1, $0 / 100)) }),
                            range: -100...100,
                            step: 1,
                            display: "\(Int(round(film.lab.density * 100)))%"
                        )
                        sliderRow(
                            title: L10n.text("色相分离"),
                            value: Binding(get: { film.lab.separation * 100 }, set: { film.lab.separation = min(1, max(-1, $0 / 100)) }),
                            range: -100...100,
                            step: 1,
                            display: "\(Int(round(film.lab.separation * 100)))%"
                        )

                        Toggle(L10n.text("化学边缘锐度 (Acutance)"), isOn: $film.acutance.enabled)
                            .font(.caption)
                            .tint(.yellow)
                        if film.acutance.enabled {
                            sliderRow(
                                title: L10n.text("锐度强度"),
                                value: Binding(get: { film.acutance.amount * 100 }, set: { film.acutance.amount = min(1.5, max(0, $0 / 100)) }),
                                range: 0...150,
                                step: 1,
                                display: "\(Int(round(film.acutance.amount * 100)))%"
                            )
                        }
                    }
                    .padding(.top, 6)
                }
                .font(.caption.weight(.medium))
            }
        }
    }

    func sliderRow(title: String, value: Binding<Double>, range: ClosedRange<Double>, step: Double, display: String, identifier: String? = nil) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack {
                Text(title).font(.caption).foregroundStyle(.secondary)
                Spacer()
                Text(display).font(.caption.monospacedDigit())
            }
            if let identifier {
                Slider(value: value, in: range, step: step, onEditingChanged: onEditingChanged)
                    .accessibilityIdentifier(identifier)
            } else {
                Slider(value: value, in: range, step: step, onEditingChanged: onEditingChanged)
            }
        }
    }
}
