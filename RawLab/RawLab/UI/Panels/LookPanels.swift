import RawLabKit
import RawLabNative
import SwiftUI
import UIKit

extension MasterRecipe {
    var title: String { L10n.text(name) }
}

extension ContentView {
    func filmPanel(imageSize: CGFloat) -> some View {
        let choices = FilmGroup.sections(viewModel.availableLUTs, group: { FilmPresentation(fileName: $0.id).group }).flatMap { $0 }
        let items = choices.map { LookBrowserItem(id: $0.id, name: $0.name, group: FilmPresentation(fileName: $0.id).group,
            isCustom: viewModel.lutMap[$0.id]?.isCustom == true) }
        let visible = viewModel.lookBrowser.visibleIDs(in: items, recent: viewModel.recentLooks.ids.filter(viewModel.readableLookBrowserIDs.contains))
        let looks = visible.compactMap { id in choices.first { $0.id == id } }
        let showsNeutral = viewModel.lookBrowser.category == .all && viewModel.lookBrowser.query.isEmpty
        let orderedPreviewIDs = (showsNeutral ? [LookPreviewPlan.neutralFilmItemID] : []) + looks.map(\.id)
        let filmControlsDisabled = !viewModel.hasImage || editingLocked || viewModel.isLoadingLUTs || viewModel.isLookLibraryBusy
        return VStack(spacing: 4) {
            if AnalogBridge.isAvailable {
                Picker("", selection: $coordinator.showingAnalogDarkroomTab) {
                    Text(L10n.text("胶片外观")).tag(false)
                    Text(L10n.text("光学暗房")).tag(true)
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .padding(.horizontal, 16)
                .padding(.bottom, 4)
                .accessibilityIdentifier("looks.analog.switcher")
            }
            if AnalogBridge.isAvailable && coordinator.showingAnalogDarkroomTab {
                IOSAnalogDarkroomPanel(
                    diffusion: Binding(
                        get: { workingSettings.opticalDiffusionSettings },
                        set: { var next = workingSettings; next.opticalDiffusionSettings = $0; applySettingsChange(next) }
                    ),
                    film: Binding(
                        get: { workingSettings.filmEmulsionSettings },
                        set: { var next = workingSettings; next.filmEmulsionSettings = $0; applySettingsChange(next) }
                    ),
                    hasLegacyLook: workingSettings.lutID != nil,
                    exifFocal35mm: workingSettings.lensCorrection?.focalLength.map { $0 * (workingSettings.lensCorrection?.cropFactor ?? 1.0) },
                    onEditingChanged: setSliderEditing,
                    onReset: {
                        var next = workingSettings
                        next.resetAnalog()
                        applySettingsChange(next)
                    }
                )
            } else {
            VStack(spacing: 4) {
            HStack(spacing: 4) {
                Menu {
                    Picker(L10n.text("外观分类"), selection: $viewModel.lookBrowser.category) {
                        ForEach(LookBrowserCategory.allCases, id: \.self) { Text(L10n.text($0.titleKey)).tag($0) }
                    }
                } label: {
                    HStack { Text(L10n.text(viewModel.lookBrowser.category.titleKey)); Image(systemName: "chevron.down").font(.caption); Spacer() }
                        .frame(minHeight: 44).contentShape(Rectangle())
                }.accessibilityLabel(L10n.text("外观分类")).accessibilityIdentifier("looks.category")
                    .disabled(filmControlsDisabled)
                Button { coordinator.lookSearchExpanded.toggle(); if !coordinator.lookSearchExpanded { viewModel.lookBrowser.query = "" } } label: {
                    Image(systemName: coordinator.lookSearchExpanded ? "xmark" : "magnifyingglass").frame(width: 44, height: 44)
                }.accessibilityLabel(L10n.text(coordinator.lookSearchExpanded ? "清除搜索" : "搜索外观"))
                    .accessibilityIdentifier(coordinator.lookSearchExpanded ? "looks.search.close" : "looks.search.open")
                    .disabled(filmControlsDisabled)
                IOSLookLivePreviewToggleButton(viewModel: viewModel, accessibilityIdentifier: "looks.livePreviews")
                Button(action: requestLookImport) { Image(systemName: "plus").frame(width: 44, height: 44) }
                    .accessibilityLabel(L10n.text("导入外观")).accessibilityIdentifier("looks.import")
                    .disabled(filmControlsDisabled || editorBusy)
            }.padding(.horizontal, 16)
            if !viewModel.unreadableLooks.isEmpty {
                Button { coordinator.presentUnreadableLooks() } label: {
                    Label(L10n.text("不可读外观") + " (\(viewModel.unreadableLooks.count))", systemImage: "exclamationmark.triangle")
                        .frame(maxWidth: .infinity, minHeight: 44, alignment: .leading)
                }.padding(.horizontal, 16).accessibilityIdentifier("looks.unreadable")
                    .disabled(filmControlsDisabled)
            }
            if coordinator.lookSearchExpanded {
                TextField(L10n.text("搜索外观"), text: $viewModel.lookBrowser.query)
                    .textFieldStyle(.roundedBorder).frame(minHeight: 44).padding(.horizontal, 16)
                    .autocorrectionDisabled().textInputAutocapitalization(.never).accessibilityIdentifier("looks.search")
                    .disabled(filmControlsDisabled)
            }
            if looks.isEmpty && !showsNeutral && !viewModel.isLoadingLUTs {
                VStack(spacing: 4) {
                    Text(L10n.text("没有匹配的外观")).font(.subheadline).foregroundStyle(.secondary)
                    Button {
                        if viewModel.lookBrowser.query.isEmpty { viewModel.lookBrowser.category = .all }
                        else { viewModel.lookBrowser.query = "" }
                    } label: { Text(L10n.text(viewModel.lookBrowser.query.isEmpty ? "全部外观" : "清除搜索")).frame(minHeight: 44) }
                }.frame(maxWidth: .infinity).accessibilityIdentifier("looks.empty")
                    .disabled(filmControlsDisabled)
            } else {
                ScrollViewReader { proxy in
                    ScrollView(.horizontal, showsIndicators: false) {
                        LazyHStack(spacing: 8) {
                            if showsNeutral { filmButton(name: L10n.text("中性"), id: nil, imageSize: imageSize) }
                            ForEach(looks) { lut in
                                filmButton(name: lut.name, id: lut.id, imageSize: imageSize, colorNotice: lut.colorNotice, isCompatibility: lut.isCompatibility)
                                    .contextMenu {
                                        if viewModel.lutMap[lut.id]?.isCustom == true {
                                            Button(L10n.text("重命名外观"), systemImage: "pencil") {
                                                coordinator.beginLookRename(id: lut.id, name: lut.name)
                                            }.disabled(editingLocked || viewModel.isLookLibraryBusy)
                                            Button(L10n.text("移除外观…"), systemImage: "trash", role: .destructive) {
                                                coordinator.beginLookDeletion(id: lut.id, name: lut.name)
                                            }.disabled(editingLocked || viewModel.isLookLibraryBusy)
                                        }
                                    }
                            }
                        }.padding(.horizontal, 16)
                    }.accessibilityIdentifier("film.choices")
                        .onAppear { proxy.scrollTo(workingSettings.lutID ?? "neutral", anchor: .center) }
                        .onChange(of: workingSettings.lutID) { _, id in proxy.scrollTo(id ?? "neutral", anchor: .center) }
                }
                .disabled(filmControlsDisabled)
            }
            AdjustmentControl(title: L10n.text("强度"), value: adjustmentBinding(.strength),
                range: RawSettings.lutStrengthRange, step: 0.01, defaultValue: 1, unit: "%",
                formatter: { String(format: "%.0f", locale: L10n.locale, $0 * 100) }, displayScale: 100,
                identifier: "film.strength", onEditingChanged: setSliderEditing)
                .environment(\.compactAdjustmentRows, true).padding(.horizontal, 16)
                .disabled(filmControlsDisabled || !workingSettings.hasLook)
            }
            .onAppear {
                viewModel.setFilmPreviewCatalog(orderedPreviewIDs, settings: workingSettings)
                viewModel.setFilmPreviewPanelVisible(true, settings: workingSettings)
            }
            .onDisappear { viewModel.setFilmPreviewPanelVisible(false, settings: workingSettings) }
            .onChange(of: orderedPreviewIDs) { _, next in
                viewModel.setFilmPreviewCatalog(next, settings: workingSettings)
            }
            .onChange(of: ObservedValue(viewModel.filmPreviewKey(for: workingSettings))) { _, _ in
                viewModel.scheduleFilmPreviews(for: workingSettings)
            }
            }
        }
        .sheet(isPresented: $coordinator.showingUnreadableLooks) {
            IOSUnreadableLooksView(model: viewModel)
        }
        .overlay {
            if viewModel.isLoadingLUTs { ProgressView(L10n.text("正在加载胶片")).padding(8).background(.regularMaterial) }

        }
    }


    var masterRecipePanel: some View {
        let recipes = MasterRecipe.selectableRecipes
        let tileWidth = max(120, filmSize + 40)
        let canApplyFromOriginal = viewModel.hasImage && !editingLocked && workingSettings.canApplyRecipeFromOriginal(
            isRaw: viewModel.sourceKind == .raw,
            cameraTemperature: viewModel.rawWhiteBalance?.temperature,
            cameraTint: viewModel.rawWhiteBalance?.tint
        )
        return VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                if workingSettings.masterRecipe != nil {
                    Text(L10n.text("配方会调整多个参数。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                Spacer(minLength: 0)
                Button {
                    var updated = workingSettings
                    if updated.applyCurrentRecipeFromOriginal(
                        isRaw: viewModel.sourceKind == .raw,
                        cameraTemperature: viewModel.rawWhiteBalance?.temperature,
                        cameraTint: viewModel.rawWhiteBalance?.tint
                    ) {
                        applySettingsChange(updated)
                    }
                } label: {
                    Label(L10n.text("从原片套用"), systemImage: "arrow.counterclockwise")
                        .font(.caption.weight(.medium))
                }
                .buttonStyle(.bordered)
                .buttonBorderShape(.capsule)
                .controlSize(.small)
                .disabled(!canApplyFromOriginal)
                .accessibilityIdentifier("masterRecipe.applyFromOriginal")
                .accessibilityHint(L10n.text("把曝光、色温、色调、高光和阴影恢复到原片，再套用当前配方"))
                IOSLookLivePreviewToggleButton(viewModel: viewModel, accessibilityIdentifier: "recipe.livePreviews")
            }
            .padding(.horizontal, 16)
            .opacity(rulerFocusOpacity)
            ScrollViewReader { proxy in
                ScrollView(.horizontal, showsIndicators: false) {
                    LazyHStack(alignment: .top, spacing: 8) {
                        masterRecipeButton(nil, width: tileWidth).id("neutral")
                        ForEach(recipes) { recipe in masterRecipeButton(recipe, width: tileWidth).id(recipe.id) }
                    }
                    .padding(.horizontal, 16)
                }
                .onAppear { proxy.scrollTo(workingSettings.masterRecipeID ?? "neutral", anchor: .center) }
                .onChange(of: workingSettings.masterRecipeID) { _, id in proxy.scrollTo(id ?? "neutral", anchor: .center) }
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("masterRecipe.choices")
            .opacity(rulerFocusOpacity)
            AdjustmentControl(title: L10n.text("强度"), value: adjustmentBinding(.strength),
                              range: RawSettings.lutStrengthRange, step: 0.01, defaultValue: 1,
                              unit: "%", formatter: { String(format: "%.0f", locale: L10n.locale, $0 * 100) },
                              displayScale: 100, identifier: "masterRecipe.strength", onEditingChanged: setSliderEditing)
                .environment(\.compactAdjustmentRows, true)
                .padding(.horizontal, 16)
                .disabled(!viewModel.hasImage || editingLocked || workingSettings.masterRecipeID == nil)
        }
        .onAppear { viewModel.setMasterRecipePreviewPanelVisible(true, settings: workingSettings) }
        .onDisappear { viewModel.setMasterRecipePreviewPanelVisible(false, settings: workingSettings) }
        .onChange(of: ObservedValue(viewModel.masterRecipePreviewKey(for: workingSettings))) { _, _ in
            viewModel.scheduleMasterRecipePreviews(for: workingSettings)
        }
    }

    func masterRecipeButton(_ recipe: MasterRecipe?, width: CGFloat) -> some View {
        let selected = workingSettings.masterRecipeID == recipe?.id
        return Button {
            var updated = workingSettings
            if let recipe {
                guard !recipe.isRetired,
                      updated.applyMasterRecipe(recipe, fromOriginal: false, isRaw: viewModel.sourceKind == .raw) else { return }
            } else {
                if let reason = updated.clearMasterRecipe(context: resetContext) {
                    viewModel.statusMessage = resetBlockedMessage(reason); return
                }
                updated.lutID = nil
            }
            applySettingsChange(updated)
        } label: {
            VStack(spacing: 6) {
                Color.clear
                    .frame(width: filmSize, height: filmSize)
                    .overlay {
                        if let recipe,
                           let live = viewModel.liveMasterRecipePreview(for: recipe.id, settings: workingSettings) {
                            Image(uiImage: live).resizable().interpolation(.high).scaledToFill()
                        } else if let url = recipe?.artworkURL(), let image = UIImage(contentsOfFile: url.path) {
                            Image(uiImage: image).resizable().scaledToFit()
                        } else {
                            Image(systemName: "square.stack.3d.up").font(.title2)
                        }
                    }
                    .clipped()
                    .clipShape(RoundedRectangle(cornerRadius: 4))
                    .accessibilityHidden(true)
                Text(recipe?.title ?? L10n.text("无配方"))
                    .font(.subheadline)
                    .multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
                Text(L10n.text(recipe?.subtitle ?? "中性直出"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(6)
            .frame(width: width)
            .foregroundStyle(selected ? Color.yellow : Color.primary)
            .background(selected ? Color.yellow.opacity(0.08) : .clear, in: RoundedRectangle(cornerRadius: 6))
            .overlay { RoundedRectangle(cornerRadius: 6).strokeBorder(selected ? Color.yellow : .clear, lineWidth: 1) }
        }.disabled(!viewModel.hasImage || editingLocked)
            .onAppear {
                if let recipe { viewModel.setMasterRecipePreviewItemVisible(recipe.id, visible: true) }
            }
            .onDisappear {
                if let recipe { viewModel.setMasterRecipePreviewItemVisible(recipe.id, visible: false) }
            }
            .accessibilityLabel(recipe?.title ?? L10n.text("无配方")).accessibilityIdentifier("recipe.\(recipe?.id ?? "neutral")")
            .accessibilityAddTraits(selected ? .isSelected : [])
    }

    func filmButton(name: String, id: String?, imageSize: CGFloat, colorNotice: String? = nil, isCompatibility: Bool = false) -> some View {
        let previewID = id ?? LookPreviewPlan.neutralFilmItemID
        return Button {
            if workingSettings.masterRecipeID != nil || workingSettings.lutID != id {
                let kind: UsageFilmKind = id == nil ? .none :
                    (id.flatMap { viewModel.lutMap[$0]?.isCustom } == true ? .custom : .builtIn)
                UsageAnalytics.shared.record(.filmSelected(kind))
            }
            var updated = workingSettings
            if let reason = updated.clearMasterRecipe(context: resetContext) {
                viewModel.statusMessage = resetBlockedMessage(reason); return
            }
            updated.lutID = id
            applySettingsChange(updated)
        } label: {
            FilmLabel(name: name, artworkName: id.flatMap { FilmPresentation(fileName: $0).artworkName },
                      neutral: id == nil, selected: workingSettings.lutID == id, imageSize: imageSize,
                      livePreview: viewModel.liveFilmPreview(for: previewID, settings: workingSettings),
                      colorNotice: colorNotice, isCompatibility: isCompatibility)
        }
        .buttonStyle(.plain)
        .id(id ?? "neutral")
        .onAppear { viewModel.setFilmPreviewItemVisible(previewID, visible: true) }
        .onDisappear { viewModel.setFilmPreviewItemVisible(previewID, visible: false) }
        .accessibilityLabel(colorNotice.map { name + " · " + $0 } ?? name)
        .accessibilityAddTraits(workingSettings.lutID == id ? .isSelected : [])
    }
}

struct IOSUnreadableLooksView: View {
    @Bindable var model: RawEditorViewModel
    @Environment(\.dismiss) private var dismiss
    @State private var deleting: LookLibrary.UnreadableLook?

    var body: some View {
        NavigationStack {
            List {
                ForEach(Array(model.unreadableLooks.enumerated()), id: \.offset) { _, entry in
                    VStack(alignment: .leading, spacing: 8) {
                        Text(entry.displayName).font(.headline)
                        Text(entry.reason).font(.subheadline).foregroundStyle(.secondary)
                        Button(L10n.text("删除"), role: .destructive) { deleting = entry }
                            .frame(minHeight: 44).disabled(model.isLookLibraryBusy)
                            .accessibilityIdentifier("looks.deleteUnreadable")
                    }.accessibilityElement(children: .contain).accessibilityIdentifier("looks.rowUnreadable")
                }
            }
            .navigationTitle(L10n.text("不可读外观"))
            .toolbar { ToolbarItem(placement: .confirmationAction) { Button(L10n.text("完成")) { dismiss() } } }
            .alert(L10n.format("移除“%@”？", deleting?.displayName ?? ""),
                   isPresented: Binding(get: { deleting != nil }, set: { if !$0 { deleting = nil } }), presenting: deleting) { entry in
                Button(L10n.text("删除"), role: .destructive) { model.removeUnreadableLook(entry) }
                    .accessibilityIdentifier("looks.deleteUnreadable.confirm")
                Button(L10n.text("取消"), role: .cancel) {}
            } message: { _ in Text(L10n.text("将移除 RawLab 保存的外观副本，原始文件不会被删除。")) }
        }
    }
}
