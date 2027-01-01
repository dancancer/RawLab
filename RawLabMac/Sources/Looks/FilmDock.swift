import RawLabKit
import RawLabNative
import SwiftUI

struct FilmDock: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    @State private var unreadableExpanded = true
    @State private var deletingUnreadable: LookLibrary.UnreadableLook?
    var body: some View {
        let _ = localizationLocale
        let choices = FilmGroup.sections(model.filmChoices, group: { $0.group }).flatMap { $0 }
        let items = choices.map { LookBrowserItem(id: $0.browserID, name: $0.name, group: $0.group,
            isCustom: $0.managedID != nil && !$0.isIndependentRecipe) }
        let visible = model.lookBrowser.visibleIDs(in: items, recent: model.recentLooks.ids.filter(model.readableLookBrowserIDs.contains))
        let films = visible.compactMap { id in choices.first { $0.browserID == id } }
        let showsNeutral = model.lookBrowser.category == .all && model.lookBrowser.query.isEmpty
        let orderedPreviewIDs = (showsNeutral ? [LookPreviewPlan.neutralFilmItemID] : []) + films.map(\.id)
        let card = AdjustmentPanelLayout.RecipeCard.self
        VStack(spacing: 8) {
            HStack(spacing: 8) {
                Picker(L10n.text("外观分类"), selection: $model.lookBrowser.category) {
                    ForEach(LookBrowserCategory.allCases, id: \.self) { Text(L10n.text($0.titleKey)).tag($0) }
                }.labelsHidden().frame(maxWidth: .infinity).accessibilityIdentifier("looks.category")
                LookLivePreviewToggleButton(model: model, accessibilityIdentifier: "looks.livePreviews")
                Button(action: model.importLUT) { Label(L10n.text("导入外观"), systemImage: "plus") }
                    .labelStyle(.iconOnly).help(L10n.text("导入外观"))
                    .disabled(model.lookLibraryBusy || model.exporting).accessibilityIdentifier("looks.import")
            }
            HStack(spacing: 8) {
                TextField(L10n.text("搜索外观"), text: $model.lookBrowser.query)
                    .textFieldStyle(.roundedBorder).accessibilityIdentifier("looks.search")
                if !model.lookBrowser.query.isEmpty {
                    Button { model.lookBrowser.query = "" } label: { Image(systemName: "xmark.circle.fill") }
                        .buttonStyle(.plain).help(L10n.text("清除搜索")).accessibilityLabel(L10n.text("清除搜索"))
                }
            }
            if films.isEmpty && !showsNeutral {
                VStack(spacing: 8) {
                    Text(L10n.text("没有匹配的外观")).foregroundStyle(.secondary)
                    Button(L10n.text(model.lookBrowser.query.isEmpty ? "全部外观" : "清除搜索")) {
                        if model.lookBrowser.query.isEmpty { model.lookBrowser.category = .all }
                        else { model.lookBrowser.query = "" }
                    }
                }.frame(maxWidth: .infinity).padding(.vertical, 10).accessibilityIdentifier("looks.empty")
            } else {
                LazyVGrid(
                    columns: Array(
                        repeating: GridItem(.flexible(minimum: 0), spacing: card.columnSpacing, alignment: .top),
                        count: card.columns
                    ),
                    spacing: card.rowSpacing
                ) {
                    if showsNeutral { filmButton(name: L10n.text("中性"), id: LookPreviewPlan.neutralFilmItemID) }
                    ForEach(films) { film in
                        filmButton(name: film.name, id: film.id, isCustom: film.managedID != nil,
                                   colorNotice: film.colorNotice, isCompatibility: film.isCompatibility)
                            .contextMenu {
                                if film.managedID != nil && !film.isIndependentRecipe {
                                    Text(L10n.format("用户外观 · %@", film.url.pathExtension.uppercased()))
                                    Button(L10n.text("重命名…"), systemImage: "pencil") { model.renameLookPanel(film) }
                                        .disabled(model.lookLibraryBusy || model.exporting)
                                    Button(L10n.text("移除外观…"), systemImage: "trash", role: .destructive) { model.removeLookPanel(film) }
                                        .disabled(model.lookLibraryBusy || model.exporting)
                                }
                            }
                    }
                }
            }
            if !model.unreadableLooks.isEmpty {
                DisclosureGroup(L10n.text("不可读外观") + " (\(model.unreadableLooks.count))", isExpanded: $unreadableExpanded) {
                    ForEach(Array(model.unreadableLooks.enumerated()), id: \.offset) { _, entry in
                        HStack(alignment: .top) {
                            VStack(alignment: .leading, spacing: 4) {
                                Text(entry.displayName).font(.callout)
                                Text(entry.reason).font(.caption).foregroundStyle(.secondary)
                                    .fixedSize(horizontal: false, vertical: true)
                            }.frame(maxWidth: .infinity, alignment: .leading)
                            Button(L10n.text("删除"), role: .destructive) { deletingUnreadable = entry }
                                .disabled(model.lookLibraryBusy || model.exporting)
                                .accessibilityIdentifier("looks.deleteUnreadable")
                        }.padding(.vertical, 4).accessibilityIdentifier("looks.rowUnreadable")
                    }
                }.accessibilityIdentifier("looks.unreadable")
            }
        }.frame(maxWidth: .infinity).controlSize(.small).tint(.yellow)
            .onAppear {
                model.setFilmPreviewCatalog(orderedPreviewIDs)
                model.setFilmPreviewPanelVisible(true)
            }
            .onDisappear { model.setFilmPreviewPanelVisible(false) }
            .onChange(of: orderedPreviewIDs) { _, next in model.setFilmPreviewCatalog(next) }
            .onChange(of: model.currentFilmPreviewKey) { _, _ in model.scheduleFilmPreviews() }
            .alert(L10n.format("移除“%@”？", deletingUnreadable?.displayName ?? ""),
                   isPresented: Binding(get: { deletingUnreadable != nil }, set: { if !$0 { deletingUnreadable = nil } }),
                   presenting: deletingUnreadable) { entry in
                Button(L10n.text("删除"), role: .destructive) { model.removeUnreadableLook(entry) }
                    .accessibilityIdentifier("looks.deleteUnreadable.confirm")
                Button(L10n.text("取消"), role: .cancel) {}
            } message: { _ in
                Text(L10n.text("将移除 RawLab 保存的外观副本，原始文件不会被删除。"))
            }
    }

    private func filmButton(name: String, id: String,
                            isCustom: Bool = false, colorNotice: String? = nil, isCompatibility: Bool = false) -> some View {
        let card = AdjustmentPanelLayout.RecipeCard.self
        let selected = model.settings.masterRecipeID == nil && model.selectedFilmID == id
        return Button { model.selectFilm(id) } label: {
            VStack(spacing: 5) {
                Color.clear
                    .frame(maxWidth: .infinity)
                    .aspectRatio(card.previewAspectRatio, contentMode: .fit)
                    .overlay {
                        if let live = model.liveFilmPreview(for: id) {
                            Image(nsImage: live).resizable().interpolation(.high).scaledToFill()
                        } else {
                            FilmPackageImage(name: name, neutral: id.isEmpty, isCustom: isCustom)
                                .frame(width: card.artworkSize, height: card.artworkSize)
                        }
                    }
                    .clipShape(RoundedRectangle(cornerRadius: card.previewCornerRadius))
                    .overlay(alignment: .topTrailing) {
                        if isCompatibility {
                            Image(systemName: "exclamationmark.triangle.fill")
                                .font(.system(size: 13, weight: .semibold)).foregroundStyle(.yellow)
                                .padding(3).background(.black.opacity(0.85), in: RoundedRectangle(cornerRadius: card.previewCornerRadius))
                                .padding(2).accessibilityHidden(true)
                        }
                    }
                    .accessibilityHidden(true)
                VStack(spacing: 2) {
                    Text(name)
                        .font(.system(size: card.titleSize, weight: selected ? .semibold : .regular))
                        .lineLimit(colorNotice == nil ? 2 : 1).multilineTextAlignment(.center)
                        .fixedSize(horizontal: false, vertical: true)
                    if let colorNotice {
                        Text(colorNotice)
                            .font(.system(size: card.subtitleSize))
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                            .minimumScaleFactor(0.75)
                    }
                }
                .frame(height: 29, alignment: .top)
            }
            .padding(card.cardPadding)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .top)
            .contentShape(Rectangle())
            .foregroundStyle(selected ? Color.yellow : Color.primary)
            .background(selected ? Color.yellow.opacity(0.08) : .clear, in: RoundedRectangle(cornerRadius: 6))
            .overlay { RoundedRectangle(cornerRadius: 6).strokeBorder(selected ? Color.yellow : .clear, lineWidth: 1) }
        }
        .buttonStyle(.plain)
        .id(id)
        .onAppear { model.setFilmPreviewItemVisible(id, visible: true) }
        .onDisappear { model.setFilmPreviewItemVisible(id, visible: false) }
        .help(colorNotice.map { name + " · " + $0 } ?? name)
        .accessibilityLabel(colorNotice.map { name + " · " + $0 } ?? name)
        .accessibilityValue(selected ? L10n.text("已选中") : L10n.text("未选中"))
        .accessibilityAddTraits(selected ? .isSelected : [])
    }
}

private struct FilmPackageImage: View {
    @Environment(\.locale) private var localizationLocale
    @Environment(\.displayScale) private var displayScale
    let name: String
    let neutral: Bool
    let isCustom: Bool
    var body: some View {
        let _ = localizationLocale
        if neutral {
            Image(systemName: "circle.lefthalf.filled").font(.system(size: 28)).foregroundStyle(.secondary)
        } else if let image = FilmArtwork.image(for: name, isCustom: isCustom, displayScale: displayScale) {
            Image(nsImage: image).resizable().interpolation(.high).scaledToFit().accessibilityHidden(true)
        } else {
            Image(systemName: "shippingbox").font(.system(size: 28)).foregroundStyle(.secondary)
        }
    }
}

/// 胶片外观与大师配方共用的实时小图开关图标按钮（两处绑定同一份状态，导出期间也可切换）。
struct LookLivePreviewToggleButton: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    let accessibilityIdentifier: String

    var body: some View {
        let _ = localizationLocale
        let enabled = model.lookLivePreviewsEnabled
        Toggle(isOn: Binding(
            get: { model.lookLivePreviewsEnabled },
            set: { model.setLookLivePreviewsEnabled($0) }
        )) {
            Label(L10n.text("实时预览"), systemImage: "photo")
        }
        .labelStyle(.iconOnly)
        .toggleStyle(.button)
        .buttonStyle(.bordered)
        .controlSize(.small)
        .tint(.yellow)
        .environment(\.isEnabled, true)
        .help(L10n.text("用当前照片显示每种外观的效果"))
        .accessibilityLabel(L10n.text("实时预览"))
        .accessibilityValue(L10n.text(enabled ? "已开启" : "已关闭"))
        .accessibilityIdentifier(accessibilityIdentifier)
    }
}
