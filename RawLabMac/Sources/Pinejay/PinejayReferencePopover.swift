import AppKit
import RawLabKit
import SwiftUI

/// 贴着工具栏对比按钮的“从松鸦找修过的参考”弹出面板：
/// - 顶上三个来源按钮使用 `WorkspacePillLabel`（画面相似 / 同一个人 / 同一次旅行）；
/// - 下面是修好的小图网格，当前这张不列，没传成片的标“还没传上来”且不能点；
/// - 点击小图直接进参考对照，面板保持打开可继续切换。
struct PinejayReferencePopover: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    let onSelectReference: (ReferenceSourceKind) -> Void
    let onClose: () -> Void

    private var finder: PinejayReferenceController { pinejay.referenceFinder }

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 0) {
            headerBar
            Divider()
            if let downloadError = finder.referenceDownloadError {
                downloadErrorBanner(downloadError)
                Divider()
            }
            contentArea
        }
        .frame(width: 392, height: 448)
        .background(Color(nsColor: .windowBackgroundColor))
        .preferredColorScheme(.dark)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.reference.popover")
    }

    private var headerBar: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 4) {
                ForEach(PinejayReferenceTab.allCases) { tab in
                    tabButton(tab)
                }
                Spacer(minLength: 4)
                Button(action: onClose) {
                    Image(systemName: "xmark")
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(.secondary)
                        .frame(width: 22, height: 22)
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .help(L10n.text("关闭"))
                .accessibilityLabel(L10n.text("关闭"))
                .accessibilityIdentifier("pinejay.reference.close")
            }

            if let subtitle = activeTabSubtitle {
                Text(subtitle)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 8)
    }

    private func tabButton(_ tab: PinejayReferenceTab) -> some View {
        let availability = finder.availability(for: tab)
        let active = finder.selectedTab == tab && availability.isAvailable
        return Button {
            finder.selectTab(tab)
        } label: {
            WorkspacePillLabel(title: tab.title, symbol: tab.symbol, active: active)
                .opacity(availability.isAvailable ? 1.0 : 0.42)
        }
        .buttonStyle(.plain)
        .disabled(!availability.isAvailable)
        .help(availability.disabledReason ?? tab.title)
        .accessibilityLabel(tab.title)
        .accessibilityValue(availability.disabledReason ?? (active ? L10n.text("已选中") : L10n.text("未选中")))
        .accessibilityIdentifier("pinejay.reference.tab.\(tab.rawValue)")
    }

    private var activeTabSubtitle: String? {
        guard !finder.loadingContext, !finder.allTabsUnavailable else { return nil }
        switch finder.selectedTab {
        case .similar:
            return nil
        case .samePerson:
            if finder.activePeopleCount > 1 {
                return L10n.format("已合并照片中 %@ 位人物的修图，按拍摄时间从近到远排列", String(finder.activePeopleCount))
            }
            return nil
        case .sameTrip:
            if let trip = finder.activeTripTitle, !trip.isEmpty {
                return L10n.format("旅行：%@", trip)
            }
            return nil
        }
    }

    private func downloadErrorBanner(_ message: String) -> some View {
        HStack(spacing: 6) {
            Image(systemName: "exclamationmark.triangle.fill")
                .font(.caption)
                .foregroundStyle(.yellow)
            Text(message)
                .font(.caption)
                .foregroundStyle(.primary)
                .lineLimit(2)
            Spacer(minLength: 4)
            Button {
                finder.referenceDownloadError = nil
            } label: {
                Image(systemName: "xmark")
                    .font(.caption2)
                    .foregroundStyle(.secondary)
            }
            .buttonStyle(.plain)
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(Color.black.opacity(0.32))
        .accessibilityIdentifier("pinejay.reference.downloadError")
    }

    @ViewBuilder
    private var contentArea: some View {
        if finder.loadingContext {
            VStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text(L10n.text("正在查找修过的参考照片…"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .accessibilityIdentifier("pinejay.reference.loading")
        } else if finder.allTabsUnavailable {
            unavailableSummaryView
        } else if finder.loadingList && finder.items.isEmpty {
            VStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text(L10n.text("正在查找修过的参考照片…"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .accessibilityIdentifier("pinejay.reference.loadingList")
        } else if let err = finder.listError, finder.items.isEmpty {
            VStack(spacing: 8) {
                Image(systemName: "exclamationmark.triangle")
                    .foregroundStyle(.yellow)
                Text(err)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 300)
                Button(L10n.text("重试")) { finder.reloadCurrentTab() }
                    .controlSize(.small)
            }
            .padding(16)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .accessibilityIdentifier("pinejay.reference.error")
        } else if finder.items.isEmpty {
            VStack(spacing: 8) {
                Image(systemName: "photo.on.rectangle")
                    .font(.title2)
                    .foregroundStyle(.secondary)
                Text(L10n.text("还没有修过的类似照片"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
            }
            .padding(20)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .accessibilityIdentifier("pinejay.reference.empty")
        } else {
            let columns = Array(repeating: GridItem(.flexible(minimum: 0), spacing: 8), count: 3)
            ScrollView {
                LazyVGrid(columns: columns, spacing: 10) {
                    ForEach(Array(finder.items.enumerated()), id: \.element.id) { index, item in
                        PinejayReferenceTile(
                            pinejay: pinejay,
                            item: item,
                            selectable: finder.canSelectItem(item),
                            selected: model.isPinejayReferenceActive && model.pinejayReference?.photoID == item.id,
                            downloading: finder.downloadingReferencePhotoID == item.id,
                            onSelect: {
                                finder.selectReferenceItem(item, in: model, onPinned: onSelectReference)
                            }
                        )
                        .onAppear {
                            finder.loadMoreIfNeeded(currentIndex: index)
                        }
                    }
                }
                .padding(10)

                if finder.loadingMore {
                    ProgressView().controlSize(.small)
                        .padding(.vertical, 8)
                }
            }
            .accessibilityIdentifier("pinejay.reference.grid")
        }
    }

    private var unavailableSummaryView: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text(L10n.text("当前照片暂时没有可用的参考来源"))
                .font(.callout.weight(.medium))
            VStack(alignment: .leading, spacing: 6) {
                ForEach(PinejayReferenceTab.allCases) { tab in
                    if let reason = finder.availability(for: tab).disabledReason {
                        HStack(alignment: .top, spacing: 6) {
                            Image(systemName: tab.symbol)
                                .font(.caption)
                                .foregroundStyle(.secondary)
                                .frame(width: 14)
                            Text("\(tab.title)：\(reason)")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                    }
                }
            }
        }
        .padding(18)
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .center)
        .accessibilityIdentifier("pinejay.reference.allUnavailable")
    }
}

private struct PinejayReferenceTile: View {
    let pinejay: PinejayLibraryController
    let item: PinejayPhotoItem
    let selectable: Bool
    let selected: Bool
    let downloading: Bool
    let onSelect: () -> Void
    @State private var image: NSImage?

    var body: some View {
        Button(action: onSelect) {
            VStack(spacing: 4) {
                Color.black.opacity(0.35)
                    .aspectRatio(1.42, contentMode: .fit)
                    .overlay {
                        if let image {
                            Image(nsImage: image)
                                .resizable()
                                .scaledToFill()
                        } else {
                            Image(systemName: "photo")
                                .foregroundStyle(.secondary)
                        }
                    }
                    .clipped()
                    .opacity(selectable ? 1.0 : 0.52)
                    .clipShape(RoundedRectangle(cornerRadius: 3))
                    .overlay {
                        RoundedRectangle(cornerRadius: 3)
                            .strokeBorder(selected ? Color.yellow : Color.white.opacity(0.08), lineWidth: selected ? 2 : 1)
                    }
                    .overlay(alignment: .bottom) {
                        if !selectable {
                            Text(L10n.text("还没传上来"))
                                .font(.system(size: 9, weight: .medium))
                                .foregroundStyle(.white.opacity(0.8))
                                .lineLimit(1)
                                .padding(.horizontal, 5)
                                .padding(.vertical, 2)
                                .background(.black.opacity(0.78), in: RoundedRectangle(cornerRadius: 3))
                                .padding(4)
                        } else if downloading {
                            Color.black.opacity(0.45)
                                .overlay { ProgressView().controlSize(.small) }
                                .clipShape(RoundedRectangle(cornerRadius: 3))
                        }
                    }

                Text(item.takenDateString ?? "#\(item.id)")
                    .font(.system(size: 10).monospacedDigit())
                    .foregroundStyle(selected ? Color.yellow : .secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
            .padding(2)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .disabled(!selectable)
        .help(selectable
              ? (item.takenDateString ?? "#\(item.id)")
              : L10n.text("这张照片修好的图还没传到松鸦，暂时无法作为参考。"))
        .accessibilityIdentifier("pinejay.reference.item.\(item.id)")
        .task(id: item.gridThumbURL ?? "") {
            guard let url = item.gridThumbURL, !url.isEmpty else {
                image = nil
                return
            }
            if let cached = pinejay.thumbnailCache.cachedImage(libraryID: pinejay.connection.libraryID, thumbURL: url) {
                image = cached
                return
            }
            let loaded = await pinejay.thumbnailImage(for: url)
            if !Task.isCancelled {
                image = loaded
            }
        }
    }
}
