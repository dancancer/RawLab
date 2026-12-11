import RawLabKit
import RawLabNative
import SwiftUI

struct IOSAnalogDarkroomPanel: View {
    @Binding var diffusion: OpticalDiffusionSettings
    @Binding var film: FilmEmulsionSettings
    let hasLegacyLook: Bool
    let exifFocal35mm: Double?
    let licenseVersion: Int
    let onEditingChanged: (Bool) -> Void
    let onOpenLicense: () -> Void
    let onReset: () -> Void

    @State private var showDiffusionAdvanced = false
    @State private var showFilmAdvanced = false

    private var catalog: AnalogCatalog? { AnalogBridge.catalog() }
    private var licenseStatus: AnalogLicenseStatus {
        let _ = licenseVersion
        return AnalogBridge.licenseStatus()
    }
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
            Button(action: onOpenLicense) {
                HStack(spacing: 4) {
                    Image(systemName: licenseStatus.licensed ? "checkmark.seal.fill" : "sparkles")
                        .font(.caption2.weight(.semibold))
                    Text(licenseStatus.licensed ? L10n.text("Analog Pro 已激活") : L10n.text("免费体验版 · 激活 Pro"))
                        .font(.caption.weight(.medium))
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 6)
                .background(
                    licenseStatus.licensed ? Color.green.opacity(0.18) : Color.yellow.opacity(0.16),
                    in: Capsule()
                )
                .foregroundStyle(licenseStatus.licensed ? Color.green : Color.yellow)
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("analog.license.badge")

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
        let families = catalog?.diffusionFamilies ?? ["Black Pro-Mist", "Glimmer Glass"]
        let presets = catalog?.presets(forFamily: diffusion.family) ?? []
        let activeItem = catalog?.diffusionItem(family: diffusion.family, preset: diffusion.preset)

        return VStack(alignment: .leading, spacing: 10) {
            HStack {
                Toggle(isOn: $diffusion.enabled) {
                    HStack(spacing: 6) {
                        Text(L10n.text("物理柔光镜")).font(.subheadline.weight(.semibold))
                        if diffusion.enabled, let item = activeItem {
                            tierPill(item.tier)
                        }
                    }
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
                                Text(item.tier == .free ? "\(item.preset) (\(L10n.text("免费")))" : "\(item.preset) (Pro)")
                                    .tag(item.preset)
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
                HStack(spacing: 6) {
                    Text(L10n.text("胶片显影")).font(.subheadline.weight(.semibold))
                    if film.enabled, let item = selectedStockItem {
                        tierPill(item.tier)
                    }
                }
            }
            .tint(.yellow)
            .accessibilityIdentifier("analog.film.enabled")

            if film.enabled {
                if hasLegacyLook {
                    Text(L10n.text("已接管传统外观渲染，关闭后将自动恢复原外观。"))
                        .font(.caption2).foregroundStyle(.secondary)
                }

                HStack {
                    Text(L10n.text("胶卷")).font(.caption).foregroundStyle(.secondary)
                    Spacer()
                    Picker(L10n.text("胶卷"), selection: $film.stock) {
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
                    .pickerStyle(.menu)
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

                HStack {
                    Text(L10n.text("印片纸")).font(.caption).foregroundStyle(.secondary)
                    Spacer()
                    Picker(L10n.text("印片纸"), selection: $film.printProfile) {
                        Text(L10n.text("自动匹配")).tag("auto")
                        ForEach(prints, id: \.self) { pr in Text(pr).tag(pr) }
                        if film.printProfile != "auto" && film.printProfile != "none" && !prints.contains(film.printProfile) {
                            Text(film.printProfile).tag(film.printProfile)
                        }
                        Text(L10n.text("无印片")).tag("none")
                    }
                    .pickerStyle(.menu)
                    .accessibilityIdentifier("analog.film.print")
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

                        HStack {
                            Text(L10n.text("冲印暗房调色 (Lab)")).font(.caption.weight(.semibold))
                            tierPill(.pro)
                        }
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

                        HStack {
                            Toggle(L10n.text("化学边缘锐度 (Acutance)"), isOn: $film.acutance.enabled)
                                .font(.caption)
                                .tint(.yellow)
                            tierPill(.pro)
                        }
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

            if requiresProForExport {
                HStack(alignment: .top, spacing: 8) {
                    Image(systemName: "info.circle.fill").foregroundStyle(.yellow)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(L10n.text("Pro 预设支持实时全画幅预览；导出成片需激活 RawLab Analog Pro 离线授权。"))
                            .font(.caption2).foregroundStyle(.secondary)
                        Button(L10n.text("输入离线授权码…"), action: onOpenLicense)
                            .font(.caption.weight(.medium))
                    }
                }
                .padding(8)
                .background(Color.yellow.opacity(0.08), in: RoundedRectangle(cornerRadius: 8))
            }
        }
    }

    private func sliderRow(title: String, value: Binding<Double>, range: ClosedRange<Double>, step: Double, display: String) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack {
                Text(title).font(.caption).foregroundStyle(.secondary)
                Spacer()
                Text(display).font(.caption.monospacedDigit())
            }
            Slider(value: value, in: range, step: step, onEditingChanged: onEditingChanged)
        }
    }

    private func tierPill(_ tier: AnalogTier) -> some View {
        Text(tier == .free ? L10n.text("免费") : "Pro")
            .font(.caption2.weight(.semibold))
            .padding(.horizontal, 6)
            .padding(.vertical, 2)
            .background(tier == .free ? Color.green.opacity(0.16) : Color.yellow.opacity(0.18), in: Capsule())
            .foregroundStyle(tier == .free ? Color.green : Color.yellow)
    }
}

struct IOSAnalogLicenseSheet: View {
    @Environment(\.dismiss) private var dismiss
    @Binding var licenseVersion: Int

    @State private var tokenInput = ""
    @State private var feedbackMessage: String?
    @State private var feedbackIsError = false

    private var status: AnalogLicenseStatus {
        let _ = licenseVersion
        return AnalogBridge.licenseStatus()
    }

    var body: some View {
        NavigationStack {
            Form {
                Section(L10n.text("当前状态")) {
                    HStack {
                        Text(L10n.text("授权状态"))
                        Spacer()
                        Text(status.licensed ? L10n.text("Pro 已激活") : L10n.text("免费体验版"))
                            .foregroundStyle(status.licensed ? Color.green : Color.yellow)
                    }
                    if status.licensed {
                        if !status.uid.isEmpty {
                            LabeledContent(L10n.text("授权编号"), value: status.uid)
                        }
                        if let exp = status.expiresAt {
                            let date = Date(timeIntervalSince1970: TimeInterval(exp))
                            LabeledContent(L10n.text("有效期至"), value: DateFormatter.localizedString(from: date, dateStyle: .medium, timeStyle: .none))
                        } else {
                            LabeledContent(L10n.text("授权类型"), value: L10n.text("永久离线授权"))
                        }
                    } else {
                        Text(L10n.text("免费体验版包含 Black Pro-Mist 1/4、Glimmer Glass 1、Portra 160 与 Tri-X 400 的无限制导出，其余全部预设均支持实时预览。粘贴您的离线授权码（RLA1-...）即可本地解锁全量导出。"))
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                Section(L10n.text("输入离线授权码")) {
                    TextEditor(text: $tokenInput)
                        .font(.system(.caption, design: .monospaced))
                        .frame(minHeight: 80)
                        .autocorrectionDisabled()
                        .textInputAutocapitalization(.never)
                        .accessibilityIdentifier("analog.license.input")

                    Button(L10n.text("离线激活")) { activate() }
                        .disabled(tokenInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                        .accessibilityIdentifier("analog.license.activate")

                    if let feedbackMessage {
                        Text(feedbackMessage)
                            .font(.caption)
                            .foregroundStyle(feedbackIsError ? Color.red : Color.green)
                    }
                }

                if status.licensed {
                    Section {
                        Button(L10n.text("移除当前授权"), role: .destructive) {
                            AnalogBridge.clearLicense()
                            licenseVersion &+= 1
                            feedbackIsError = false
                            feedbackMessage = L10n.text("已移除授权，恢复为免费体验版。")
                        }
                    }
                }
            }
            .navigationTitle(L10n.text("RawLab Analog 授权"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button(L10n.text("完成")) { dismiss() }
                }
            }
        }
        .preferredColorScheme(.dark)
        .tint(.yellow)
    }

    private func activate() {
        let result = AnalogBridge.activateLicense(tokenInput)
        licenseVersion &+= 1
        if result.ok {
            feedbackIsError = false
            feedbackMessage = L10n.text("授权验证通过，已解锁全部 RawLab Analog Pro 导出功能。")
            tokenInput = ""
        } else {
            feedbackIsError = true
            switch result.status.reason {
            case "expired":
                feedbackMessage = L10n.text("此授权码已过期。")
            case "version_unsupported":
                feedbackMessage = L10n.text("此授权码不支持当前主版本。")
            case "invalid_signature":
                feedbackMessage = L10n.text("授权码签名校验失败，请检查是否完整复制。")
            default:
                feedbackMessage = L10n.text("授权码格式无效，应以 RLA1- 开头。")
            }
        }
    }
}
