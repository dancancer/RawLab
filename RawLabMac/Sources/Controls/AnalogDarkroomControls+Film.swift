import RawLabKit
import RawLabNative
import SwiftUI

extension MacAnalogDarkroomControls {
    // MARK: - Stage 2: Film Emulsion (Photochemical Negative/Reversal + 3-Way Grain + Print)

    func filmCard(showAdvanced: Binding<Bool>) -> some View {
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
                        .frame(width: 72, alignment: .leading)
                    Picker(L10n.text("胶卷"), selection: Binding(
                        get: { film.stock },
                        set: { newStock in
                            let oldDefaultAmount = selectedStockItem?.halationDefaultAmount ?? 0.65
                            let oldDefaultAmber = selectedStockItem?.halationDefaultAmber ?? 0.26
                            var next = film
                            next.stock = newStock
                            if let target = catalog?.stockItem(named: newStock) {
                                if abs(next.halation.amount - oldDefaultAmount) < 1e-4 {
                                    next.halation.amount = target.halationDefaultAmount
                                }
                                if abs(next.halation.amberRatio - oldDefaultAmber) < 1e-4 {
                                    next.halation.amberRatio = target.halationDefaultAmber
                                }
                            }
                            model.settings.filmEmulsionSettings = next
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
                        .frame(width: 72, alignment: .leading)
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

                // Output Mode (Darkroom Print vs Negative Scan)
                HStack(spacing: 6) {
                    Text(L10n.text("输出模式"))
                        .font(.system(size: 11))
                        .foregroundStyle(.secondary)
                        .frame(width: 72, alignment: .leading)
                    Picker(L10n.text("输出模式"), selection: Binding(
                        get: { film.outputMode },
                        set: { mode in
                            var next = film
                            next.outputMode = mode
                            model.settings.filmEmulsionSettings = next
                        }
                    )) {
                        Text(L10n.text("暗房印片")).tag(AnalogFilmOutputMode.print)
                        Text(L10n.text("负片扫描")).tag(AnalogFilmOutputMode.negativeScan)
                    }
                    .pickerStyle(.segmented)
                    .labelsHidden()
                    .controlSize(.small)
                    .accessibilityIdentifier("analog.film.outputMode")
                }

                if film.outputMode == .print {
                    // Print Profile
                    HStack(spacing: 6) {
                        Text(L10n.text("印片纸"))
                            .font(.system(size: 11))
                            .foregroundStyle(.secondary)
                            .frame(width: 72, alignment: .leading)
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
                } else {
                    negativeScanSection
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
                .controlSize(.small)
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
                        defaultValue: (selectedStockItem?.halationDefaultAmount ?? 0.65) * 100.0,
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
                .controlSize(.small)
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
                filmAdvancedDrawer(isExpanded: showAdvanced)
            }
        }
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
