import RawLabKit
import RawLabNative
import SwiftUI

struct MacAnalogDarkroomControls: View {
    @Environment(\.locale) private var localizationLocale
    @ObservedObject var model: EditorModel

    @State private var showDiffusionAdvanced = false
    @State private var showFilmAdvanced = false

    private var catalog: AnalogCatalog? { AnalogBridge.catalog() }
    private var licenseStatus: AnalogLicenseStatus {
        let _ = model.analogLicenseVersion
        return AnalogBridge.licenseStatus()
    }

    private var diffusion: OpticalDiffusionSettings { model.settings.opticalDiffusionSettings }
    private var film: FilmEmulsionSettings { model.settings.filmEmulsionSettings }

    private var selectedStockItem: AnalogStockCatalogItem? {
        catalog?.stockItem(named: film.stock)
    }

    private var requiresProForExport: Bool {
        AnalogBridge.requiresProLicenseForExport(
            diffusion: diffusion,
            film: film,
            catalog: catalog,
            status: licenseStatus
        )
    }

    var body: some View {
        let _ = localizationLocale
        let _ = model.analogLicenseVersion
        VStack(alignment: .leading, spacing: 10) {
            headerBar
            diffusionCard
            Divider()
            filmCard
        }
        .frame(maxWidth: 720)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("analog.darkroom.panel")
    }

    // MARK: - Header & License Badge

    private var headerBar: some View {
        HStack(spacing: 6) {
            Button {
                model.showingAnalogLicenseSheet = true
            } label: {
                HStack(spacing: 4) {
                    Image(systemName: licenseStatus.licensed ? "checkmark.seal.fill" : "sparkles")
                        .font(.system(size: 10, weight: .semibold))
                    Text(licenseStatus.licensed ? L10n.text("Analog Pro 已激活") : L10n.text("免费体验版 · 激活 Pro"))
                        .font(.system(size: 11, weight: .medium))
                }
                .padding(.horizontal, 7)
                .padding(.vertical, 3)
                .background(
                    licenseStatus.licensed ? Color.green.opacity(0.18) : Color.yellow.opacity(0.16),
                    in: Capsule()
                )
                .foregroundStyle(licenseStatus.licensed ? Color.green : Color.yellow)
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("analog.license.badge")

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

    // MARK: - Stage 1: Optical Diffusion (Scene-Linear)

    private var diffusionCard: some View {
        let families = catalog?.diffusionFamilies ?? ["Black Pro-Mist", "Glimmer Glass"]
        let presets = catalog?.presets(forFamily: diffusion.family) ?? []
        let activeItem = catalog?.diffusionItem(family: diffusion.family, preset: diffusion.preset)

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

                if diffusion.enabled, let item = activeItem {
                    tierPill(item.tier)
                }
            }

            if diffusion.enabled {
                // Filter Family
                HStack(spacing: 6) {
                    Text(L10n.text("滤镜系列"))
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                        .frame(width: 54, alignment: .leading)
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
                            let hasFree = catalog?.presets(forFamily: fam).contains(where: { $0.tier == .free }) == true
                            Text(hasFree ? "\(fam) · \(L10n.text("含免费"))" : fam).tag(fam)
                        }
                        if !families.contains(diffusion.family) {
                            Text(diffusion.family).tag(diffusion.family)
                        }
                    }
                    .labelsHidden()
                    .controlSize(.small)
                    .accessibilityIdentifier("analog.diffusion.family")
                }

                // Filter Grade / Preset
                if !presets.isEmpty || !diffusion.preset.isEmpty {
                    HStack(spacing: 6) {
                        Text(L10n.text("档位"))
                            .font(.system(size: 11))
                            .foregroundStyle(.secondary)
                            .frame(width: 54, alignment: .leading)
                        Picker(L10n.text("档位"), selection: Binding(
                            get: { diffusion.preset },
                            set: { newPreset in
                                var next = diffusion
                                next.preset = newPreset
                                model.settings.opticalDiffusionSettings = next
                            }
                        )) {
                            ForEach(presets) { item in
                                Text(item.tier == .free ? "\(item.preset) [\(L10n.text("免费"))]" : "\(item.preset) [Pro]")
                                    .tag(item.preset)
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

                // Intensity (0% - 300%)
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

                // EXIF focal readout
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
                        HStack(spacing: 6) {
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

    // MARK: - Stage 2: Film Emulsion (Photochemical Negative/Reversal + 3-Way Grain + Print)

    private var filmCard: some View {
        let stocks = catalog?.stocks ?? []
        let prints = catalog?.prints ?? []
        let groupedSystems: [(id: String, title: String)] = [
            ("PhotoColor", L10n.text("C-41 彩色负片")),
            ("Vision3", L10n.text("Vision3 电影卷")),
            ("PhotoReversal", L10n.text("E-6 彩色反转片")),
            ("PhotoBW", L10n.text("黑白银盐")),
        ]

        return VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 6) {
                Toggle(isOn: Binding(
                    get: { film.enabled },
                    set: { enabled in
                        var next = film
                        next.enabled = enabled
                        model.settings.filmEmulsionSettings = next
                    }
                )) {
                    HStack(spacing: 5) {
                        Text(L10n.text("胶片显影"))
                            .font(.system(size: 12, weight: .semibold))
                        Text("2")
                            .font(.system(size: 9, weight: .bold))
                            .padding(.horizontal, 4)
                            .padding(.vertical, 1)
                            .background(Color.secondary.opacity(0.2), in: Capsule())
                            .foregroundStyle(.secondary)
                    }
                }
                .toggleStyle(.switch)
                .controlSize(.mini)
                .accessibilityIdentifier("analog.film.enabled")

                Spacer(minLength: 4)

                if film.enabled, let item = selectedStockItem {
                    tierPill(item.tier)
                }
            }

            if film.enabled {
                if model.selectedFilm != nil {
                    Text(L10n.text("已接管传统外观色彩渲染，关闭后将自动恢复原所选外观。"))
                        .font(.system(size: 10))
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }

                // Stock Picker grouped by chemistry
                HStack(spacing: 6) {
                    Text(L10n.text("胶卷"))
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                        .frame(width: 54, alignment: .leading)
                    Picker(L10n.text("胶卷"), selection: Binding(
                        get: { film.stock },
                        set: { newStock in
                            var next = film
                            next.stock = newStock
                            model.settings.filmEmulsionSettings = next
                        }
                    )) {
                        ForEach(groupedSystems, id: \.id) { grp in
                            let groupStocks = stocks.filter { $0.system == grp.id }
                            if !groupStocks.isEmpty {
                                Section(grp.title) {
                                    ForEach(groupStocks) { st in
                                        let badge = st.tier == .free ? L10n.text("免费") : "Pro"
                                        Text("\(st.name) (ISO \(Int(st.nativeIso))) [\(badge)]").tag(st.name)
                                    }
                                }
                            }
                        }
                        let knownSystems = Set(groupedSystems.map(\.id))
                        let extraStocks = stocks.filter { !knownSystems.contains($0.system) }
                        if !extraStocks.isEmpty {
                            ForEach(extraStocks) { st in
                                let badge = st.tier == .free ? L10n.text("免费") : "Pro"
                                Text("\(st.name) (ISO \(Int(st.nativeIso))) [\(badge)]").tag(st.name)
                            }
                        }
                        if !stocks.contains(where: { $0.name == film.stock }) {
                            Text(film.stock).tag(film.stock)
                        }
                    }
                    .labelsHidden()
                    .controlSize(.small)
                    .accessibilityIdentifier("analog.film.stock")
                }

                // Film Format (coupled to Selwyn grain pitch & amplitude + halation radius)
                let formatChoices = AnalogFilmFormat.uiCases.contains(film.format)
                    ? AnalogFilmFormat.uiCases
                    : AnalogFilmFormat.uiCases + [film.format]
                HStack(spacing: 6) {
                    Text(L10n.text("画幅"))
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                        .frame(width: 54, alignment: .leading)
                    Picker(L10n.text("画幅"), selection: Binding(
                        get: { film.format },
                        set: { fmt in
                            var next = film
                            next.format = fmt
                            model.settings.filmEmulsionSettings = next
                        }
                    )) {
                        ForEach(formatChoices) { fmt in
                            Text(fmt.label).tag(fmt)
                        }
                    }
                    .pickerStyle(.segmented)
                    .labelsHidden()
                    .controlSize(.small)
                    .accessibilityIdentifier("analog.film.format")
                }

                // Print Profile
                HStack(spacing: 6) {
                    Text(L10n.text("印片纸"))
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                        .frame(width: 54, alignment: .leading)
                    Picker(L10n.text("印片纸"), selection: Binding(
                        get: { film.printProfile },
                        set: { pr in
                            var next = film
                            next.printProfile = pr
                            model.settings.filmEmulsionSettings = next
                        }
                    )) {
                        Text(L10n.text("自动匹配原厂印片")).tag("auto")
                        ForEach(prints, id: \.self) { pr in
                            Text(printDisplayName(pr)).tag(pr)
                        }
                        if film.printProfile != "auto" && film.printProfile != "none" && !prints.contains(film.printProfile) {
                            Text(printDisplayName(film.printProfile)).tag(film.printProfile)
                        }
                        Text(L10n.text("直出负片（无印片）")).tag("none")
                    }
                    .labelsHidden()
                    .controlSize(.small)
                    .accessibilityIdentifier("analog.film.print")
                }

                // Strength
                ParameterRow(
                    title: L10n.text("胶片强度"),
                    value: Binding(
                        get: { film.strength * 100.0 },
                        set: { val in
                            var next = film
                            next.strength = min(1.0, max(0.0, val / 100.0))
                            model.settings.filmEmulsionSettings = next
                        }
                    ),
                    range: 0...100,
                    defaultValue: 100,
                    unit: "%",
                    identifier: "analog.film.strength",
                    onEditingChanged: model.setInteracting,
                    compact: true
                )

                // Emulsion Halation Quick Control
                Toggle(L10n.text("乳剂物理光晕 (Halation)"), isOn: Binding(
                    get: { film.halation.enabled },
                    set: { on in
                        var next = film
                        next.halation.enabled = on
                        model.settings.filmEmulsionSettings = next
                    }
                ))
                .controlSize(.mini)
                .accessibilityIdentifier("analog.film.halation.enabled")

                if film.halation.enabled {
                    ParameterRow(
                        title: L10n.text("光晕强度"),
                        value: Binding(
                            get: { film.halation.amount * 100.0 },
                            set: { val in
                                var next = film
                                next.halation.amount = min(2.5, max(0.0, val / 100.0))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 0...250,
                        defaultValue: 65,
                        unit: "%",
                        identifier: "analog.film.halation.amount",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                }

                // 3-Way Coupled Grain Quick Control
                Toggle(L10n.text("物理联动颗粒（画幅 × ISO × 曝光）"), isOn: Binding(
                    get: { film.grain.enabled },
                    set: { on in
                        var next = film
                        next.grain.enabled = on
                        model.settings.filmEmulsionSettings = next
                    }
                ))
                .controlSize(.mini)
                .accessibilityIdentifier("analog.film.grain.enabled")

                if film.grain.enabled {
                    ParameterRow(
                        title: L10n.text("颗粒强度"),
                        value: Binding(
                            get: { film.grain.amount * 100.0 },
                            set: { val in
                                var next = film
                                next.grain.amount = min(2.5, max(0.0, val / 100.0))
                                model.settings.filmEmulsionSettings = next
                            }
                        ),
                        range: 0...250,
                        defaultValue: 100,
                        unit: "%",
                        identifier: "analog.film.grain.amount",
                        onEditingChanged: model.setInteracting,
                        compact: true
                    )
                    if let st = selectedStockItem {
                        let manualIso = film.grain.isoOverride.flatMap { $0 > 0 ? $0 : nil }
                        let isoLabel = manualIso.map { L10n.format("ISO %d（手动）", Int($0)) }
                            ?? L10n.format("ISO %d（原生）", Int(st.nativeIso))
                        let kind = st.monochrome ? L10n.text("单色银盐") : (st.reversal ? L10n.text("E-6 反转") : L10n.text("负片欠曝增强"))
                        Text("\(film.format.label) · \(isoLabel) · \(kind)")
                            .font(.system(size: 10))
                            .foregroundStyle(.secondary)
                    }
                }

                // Advanced Darkroom Drawer
                DisclosureGroup(L10n.text("高级暗房参数"), isExpanded: $showFilmAdvanced) {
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

                        HStack(spacing: 4) {
                            Text(L10n.text("冲印暗房调色 (Lab)"))
                                .font(.system(size: 11, weight: .semibold))
                            tierPill(.pro)
                        }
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

                        HStack(spacing: 4) {
                            Toggle(L10n.text("化学边缘锐度 (Acutance)"), isOn: Binding(
                                get: { film.acutance.enabled },
                                set: { on in
                                    var next = film
                                    next.acutance.enabled = on
                                    model.settings.filmEmulsionSettings = next
                                }
                            ))
                            .controlSize(.mini)
                            tierPill(.pro)
                        }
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

            if requiresProForExport {
                HStack(alignment: .top, spacing: 6) {
                    Image(systemName: "info.circle.fill")
                        .font(.system(size: 11))
                        .foregroundStyle(.yellow)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(L10n.text("Pro 预设支持实时全画幅预览；导出成片需激活 RawLab Analog Pro 授权。"))
                            .font(.system(size: 10))
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                        Button(L10n.text("输入离线授权码…")) {
                            model.showingAnalogLicenseSheet = true
                        }
                        .buttonStyle(.link)
                        .font(.system(size: 10, weight: .medium))
                    }
                }
                .padding(7)
                .background(Color.yellow.opacity(0.08), in: RoundedRectangle(cornerRadius: 6))
            }
        }
    }

    private func tierPill(_ tier: AnalogTier) -> some View {
        Text(tier == .free ? L10n.text("免费") : "Pro")
            .font(.system(size: 9, weight: .semibold))
            .padding(.horizontal, 5)
            .padding(.vertical, 1.5)
            .background(
                tier == .free ? Color.green.opacity(0.16) : Color.yellow.opacity(0.18),
                in: Capsule()
            )
            .foregroundStyle(tier == .free ? Color.green : Color.yellow)
    }

    private func printDisplayName(_ key: String) -> String {
        switch key {
        case "photocolor_std": return "PhotoColor Standard"
        case "photocolor_ext": return "PhotoColor Extended"
        case "vv83_v3_std": return "Kodak 2383 Standard"
        case "vv83_v3_ext": return "Kodak 2383 Extended"
        case "vv83_v3_neutral": return "Kodak 2383 Neutral"
        case "reversal_velvia50": return "Velvia 50 Slide"
        case "reversal_velvia100": return "Velvia 100 Slide"
        case "reversal_provia100f": return "Provia 100F Slide"
        case "reversal_ektachrome": return "Ektachrome E-6 Slide"
        case "photobw_std": return "Silver Gelatin Standard"
        default: return key
        }
    }
}
