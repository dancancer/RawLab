import AppKit
import CoreGraphics
import RawLabKit
import SwiftUI

/// 老照片重修第二步“试一张”视图：
/// 整张小图（带黄色 100% 局部框，可点可拖）+ 100% 局部卷帘对比（可拖分割线也可拖局部平移）
/// + 现有 `ParameterRow` AI 降噪强度控件（改强度不重算 AI）+ 底部入选照片切换条。
struct PinejayRedoOldTrialView: View {
    @Environment(\.locale) private var localizationLocale
    @Environment(\.displayScale) private var displayScale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel

    private var redo: PinejayRedoOldController { pinejay.redoOld }

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 0) {
            trialTopBar
            Divider()
            HStack(spacing: 0) {
                cropCompareStage
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                Divider()
                rightControlColumn
                    .frame(width: 288)
            }
            Divider()
            candidateStrip
        }
    }

    // MARK: - 顶部当前照片信息与试算进度

    private var trialTopBar: some View {
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 8) {
                    Text(redo.trialFileName.isEmpty ? L10n.text("准备试用照片…") : redo.trialFileName)
                        .font(.system(size: 13, weight: .semibold))
                        .lineLimit(1)
                        .truncationMode(.middle)
                    if let iso = redo.trialISO {
                        Text("ISO \(String(iso))")
                            .font(.system(size: 11, weight: .medium).monospacedDigit())
                            .foregroundStyle(.secondary)
                            .padding(.horizontal, 6)
                            .padding(.vertical, 2)
                            .background(Color.white.opacity(0.08), in: RoundedRectangle(cornerRadius: 4))
                    }
                    if let cam = redo.trialCameraName, !cam.isEmpty {
                        Text(cam)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .lineLimit(1)
                    }
                }
                Text(redo.selectingDefaultTrialPhoto
                     ? L10n.text("正在挑选感光度最高的照片…")
                     : redo.trialState.statusText)
                    .font(.caption)
                    .foregroundStyle(isTrialError ? Color.red : Color.secondary)
                    .lineLimit(2)
            }
            Spacer(minLength: 8)
            if redo.trialState.isBusy {
                trialProgressIndicator
                Button(L10n.text("取消")) {
                    redo.cancelTrial()
                }
                .controlSize(.small)
                .accessibilityIdentifier("pinejay.redoOld.trial.cancel")
            } else if case .cancelled = redo.trialState {
                Button(L10n.text("重新试用")) {
                    redo.retryTrial()
                }
                .controlSize(.small)
                .accessibilityIdentifier("pinejay.redoOld.trial.retry")
            } else if case .failed = redo.trialState {
                Button(L10n.text("重试")) {
                    redo.retryTrial()
                }
                .controlSize(.small)
                .accessibilityIdentifier("pinejay.redoOld.trial.retry")
            }
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.45))
    }

    @ViewBuilder
    private var trialProgressIndicator: some View {
        switch redo.trialState {
        case .downloading(let received, let total) where total > 0:
            ProgressView(value: Double(min(received, total)), total: Double(total))
                .tint(.yellow)
                .frame(width: 110)
        case .preparingAI(_, let done, let total) where total > 0:
            ProgressView(value: Double(min(done, total)), total: Double(total))
                .tint(.yellow)
                .frame(width: 110)
        default:
            ProgressView()
                .progressViewStyle(.linear)
                .tint(.yellow)
                .frame(width: 90)
        }
    }

    private var isTrialError: Bool {
        if case .failed = redo.trialState { return true }
        return false
    }

    // MARK: - 100% 局部卷帘对比舞台

    private var cropCompareStage: some View {
        GeometryReader { geo in
            let stageSize = geo.size
            ZStack {
                Color(nsColor: NSColor(white: 0.12, alpha: 1))
                if let before = redo.trialBeforeCrop, let after = redo.trialAfterCrop {
                    wipeCompareCanvas(before: before, after: after, size: stageSize)
                } else {
                    emptyStageOverlay
                }
            }
            .onAppear { updateCropPixelSize(for: stageSize) }
            .onChange(of: stageSize) { _, next in updateCropPixelSize(for: next) }
            .onChange(of: displayScale) { _, _ in updateCropPixelSize(for: stageSize) }
        }
        .clipped()
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.redoOld.trial.compare")
    }

    private func updateCropPixelSize(for size: CGSize) {
        guard size.width >= 120, size.height >= 120 else { return }
        // 和编辑器一样，100% 指一个原图像素对一个屏幕像素；视网膜屏一个点是两个像素
        redo.updateTrialCropPixelSize(CGSize(width: size.width * displayScale, height: size.height * displayScale))
    }

    private func wipeCompareCanvas(before: CGImage, after: CGImage, size: CGSize) -> some View {
        let splitX = max(24, min(size.width - 24, size.width * redo.trialWipeSplit))
        return ZStack {
            // 右侧（底层）：AI 降噪后
            Image(decorative: after, scale: displayScale)
                .frame(width: size.width, height: size.height, alignment: .topLeading)
                .clipped()

            // 左侧（裁切覆盖）：降噪前
            Image(decorative: before, scale: displayScale)
                .frame(width: size.width, height: size.height, alignment: .topLeading)
                .clipped()
                .mask(alignment: .leading) {
                    Rectangle().frame(width: splitX)
                }

            // 拖动局部图本身即可平移 100% 取景位置
            Color.clear
                .contentShape(Rectangle())
                .gesture(
                    DragGesture(minimumDistance: 4)
                        .onEnded { value in
                            guard redo.trialNativeSize.width > 0, redo.trialNativeSize.height > 0 else { return }
                            let dx = -value.translation.width * displayScale / max(1, redo.trialNativeSize.width)
                            let dy = -value.translation.height * displayScale / max(1, redo.trialNativeSize.height)
                            redo.updateTrialCropCenter(CGPoint(
                                x: redo.trialCropCenter.x + dx,
                                y: redo.trialCropCenter.y + dy
                            ))
                        }
                )

            // 卷帘分割线与 30x30 暗底圆形手柄
            Rectangle()
                .fill(Color.white.opacity(0.9))
                .frame(width: 1.5, height: size.height)
                .position(x: splitX, y: size.height / 2)
                .allowsHitTesting(false)

            ZStack {
                Circle()
                    .fill(Color.black.opacity(0.68))
                    .overlay(Circle().stroke(Color.white.opacity(0.45), lineWidth: 1))
                Image(systemName: "arrow.left.and.right")
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(.white)
            }
            .frame(width: 30, height: 30)
            .position(x: splitX, y: size.height / 2)
            .gesture(
                DragGesture(minimumDistance: 0)
                    .onChanged { value in
                        let ratio = value.location.x / max(1, size.width)
                        redo.trialWipeSplit = min(0.95, max(0.05, ratio))
                    }
            )
            .accessibilityIdentifier("pinejay.redoOld.trial.wipeHandle")

            // 左右角落标签
            VStack {
                HStack {
                    badgePill(L10n.text("降噪前"))
                    Spacer()
                    badgePill(L10n.format("降噪后 · %@%%", String(Int(redo.strength.rounded()))))
                }
                .padding(12)
                Spacer()
                HStack {
                    badgePill("100%")
                    Spacer()
                }
                .padding(12)
            }
            .allowsHitTesting(false)
        }
    }

    private func badgePill(_ text: String) -> some View {
        Text(text)
            .font(.system(size: 11, weight: .medium).monospacedDigit())
            .foregroundStyle(.white)
            .padding(.horizontal, 8)
            .padding(.vertical, 4)
            .background(Color.black.opacity(0.68), in: RoundedRectangle(cornerRadius: 5))
    }

    private var emptyStageOverlay: some View {
        VStack(spacing: 10) {
            Image(systemName: isTrialError ? "exclamationmark.triangle" : "sparkles")
                .font(.system(size: 26))
                .foregroundStyle(isTrialError ? Color.red : Color.secondary)
            Text(redo.selectingDefaultTrialPhoto
                 ? L10n.text("正在挑选感光度最高的照片…")
                 : redo.trialState.statusText)
                .font(.callout)
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 320)
        }
        .padding(24)
    }

    // MARK: - 右侧：整张小图导航 + 现有降噪强度控件

    private var rightControlColumn: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                VStack(alignment: .leading, spacing: 6) {
                    Text(L10n.text("整张小图"))
                        .font(.system(size: 12, weight: .semibold))
                    overviewNavigator
                    Text(L10n.text("在小图上点击或拖动，把 100% 局部移到想看的地方。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }

                Divider()

                VStack(alignment: .leading, spacing: 6) {
                    ParameterRow(
                        title: L10n.text("AI 降噪强度"),
                        value: Binding(
                            get: { redo.strength },
                            set: { redo.updateTrialStrength($0) }
                        ),
                        range: 0...100,
                        defaultValue: 100,
                        unit: "%",
                        identifier: "pinejay.redoOld.strength",
                        compact: true
                    )
                    .disabled(redo.aiReadinessBlocker != nil)
                    Text(L10n.text("调整强度直接复用已算好的 AI 结果，无需重新计算。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }

                Divider()

                Label(L10n.text("试修这张不会写入任何编辑，确认满意后再整批重修。"), systemImage: "info.circle")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(14)
        }
    }

    private var overviewNavigator: some View {
        let aspect: CGFloat = {
            if let img = redo.trialOverviewImage, img.height > 0 {
                return CGFloat(img.width) / CGFloat(img.height)
            }
            return 1.5
        }()
        return GeometryReader { geo in
            let w = geo.size.width
            let h = geo.size.height
            let rect = redo.trialActualNormalizedRect
            ZStack {
                Color(nsColor: NSColor(white: 0.14, alpha: 1))
                if let overview = redo.trialOverviewImage {
                    Image(decorative: overview, scale: 1.0)
                        .resizable()
                        .scaledToFill()
                        .frame(width: w, height: h)
                        .clipped()
                } else {
                    Image(systemName: "photo")
                        .font(.system(size: 22))
                        .foregroundStyle(.secondary)
                }
                RoundedRectangle(cornerRadius: 2)
                    .stroke(Color.yellow, lineWidth: 1.5)
                    .background(Color.yellow.opacity(0.08))
                    .frame(
                        width: max(18, rect.width * w),
                        height: max(14, rect.height * h)
                    )
                    .position(
                        x: min(w - 9, max(9, rect.midX * w)),
                        y: min(h - 7, max(7, rect.midY * h))
                    )
            }
            .clipShape(RoundedRectangle(cornerRadius: 4))
            .overlay(RoundedRectangle(cornerRadius: 4).stroke(Color.white.opacity(0.14), lineWidth: 1))
            .contentShape(Rectangle())
            .gesture(
                DragGesture(minimumDistance: 0)
                    .onEnded { value in
                        let nx = min(1, max(0, value.location.x / max(1, w)))
                        let ny = min(1, max(0, value.location.y / max(1, h)))
                        redo.updateTrialCropCenter(CGPoint(x: nx, y: ny))
                    }
            )
            .accessibilityIdentifier("pinejay.redoOld.trial.overview")
        }
        .aspectRatio(max(0.65, min(2.0, aspect)), contentMode: .fit)
        .frame(maxWidth: .infinity, maxHeight: 190)
    }

    // MARK: - 底部候选照片切换条

    private var candidateStrip: some View {
        ScrollView(.horizontal, showsIndicators: true) {
            LazyHStack(spacing: 8) {
                ForEach(redo.selectedCatalogItems) { item in
                    PinejayRedoOldCandidateChip(
                        pinejay: pinejay,
                        item: item,
                        isSelected: redo.trialPhotoID == item.id,
                        onSelect: { redo.selectTrialPhoto(item.id) }
                    )
                }
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 8)
        }
        .frame(height: 82)
        .background(Color(nsColor: NSColor(white: 0.13, alpha: 1)))
    }
}

private struct PinejayRedoOldCandidateChip: View {
    let pinejay: PinejayLibraryController
    let item: PinejayRedoOldItem
    let isSelected: Bool
    let onSelect: () -> Void
    @State private var thumb: NSImage?

    var body: some View {
        Button(action: onSelect) {
            ZStack {
                Color(nsColor: .controlBackgroundColor)
                if let thumb {
                    Image(nsImage: thumb).resizable().scaledToFill()
                } else {
                    Image(systemName: "photo").foregroundStyle(.secondary)
                }
            }
            .frame(width: 80, height: 60)
            .clipped()
            .overlay(alignment: .bottomLeading) {
                if let iso = item.iso {
                    Text("ISO \(String(iso))")
                        .font(.system(size: 9, weight: .medium).monospacedDigit())
                        .foregroundStyle(.white)
                        .padding(.horizontal, 4)
                        .padding(.vertical, 1)
                        .background(Color.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 2))
                        .padding(3)
                }
            }
            .clipShape(RoundedRectangle(cornerRadius: 3))
            .overlay(
                RoundedRectangle(cornerRadius: 3)
                    .stroke(isSelected ? Color.yellow : Color.white.opacity(0.14), lineWidth: isSelected ? 2 : 1)
            )
        }
        .buttonStyle(.plain)
        .help(item.displayName)
        .accessibilityIdentifier("pinejay.redoOld.trial.candidate.\(item.id)")
        .task(id: item.photo.gridThumbURL ?? "") {
            guard let url = item.photo.gridThumbURL, !url.isEmpty else { return }
            if let cached = pinejay.thumbnailCache.cachedImage(libraryID: pinejay.connection.libraryID, thumbURL: url) {
                thumb = cached
                return
            }
            let loaded = await pinejay.thumbnailImage(for: url)
            if !Task.isCancelled { thumb = loaded }
        }
    }
}

struct PinejayRedoOldPickTile: View {
    let pinejay: PinejayLibraryController
    let item: PinejayRedoOldItem
    let onExclude: () -> Void
    @State private var thumb: NSImage?

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            ZStack(alignment: .topTrailing) {
                ZStack {
                    Color(nsColor: .controlBackgroundColor)
                    if let thumb {
                        Image(nsImage: thumb).resizable().scaledToFill()
                    } else {
                        Image(systemName: "photo").foregroundStyle(.secondary)
                    }
                }
                .frame(height: 92)
                .clipped()
                .clipShape(RoundedRectangle(cornerRadius: 3))

                Button(action: onExclude) {
                    Image(systemName: "xmark.circle.fill")
                        .font(.system(size: 15))
                        .foregroundStyle(.white.opacity(0.9), Color.black.opacity(0.68))
                }
                .buttonStyle(.plain)
                .padding(4)
                .help(L10n.text("从本次名单去掉"))
                .accessibilityLabel(L10n.text("去掉这张"))
                .accessibilityIdentifier("pinejay.redoOld.exclude.\(item.id)")
            }

            HStack(spacing: 4) {
                Text(item.photo.takenDateString ?? item.displayName)
                    .font(.system(size: 10).monospacedDigit())
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
                Spacer(minLength: 0)
                if item.photo.starred {
                    Image(systemName: "star.fill")
                        .font(.system(size: 9))
                        .foregroundStyle(.secondary)
                }
            }
        }
        .task(id: item.photo.gridThumbURL ?? "") {
            guard let url = item.photo.gridThumbURL, !url.isEmpty else { return }
            if let cached = pinejay.thumbnailCache.cachedImage(libraryID: pinejay.connection.libraryID, thumbURL: url) {
                thumb = cached
                return
            }
            let loaded = await pinejay.thumbnailImage(for: url)
            if !Task.isCancelled { thumb = loaded }
        }
    }
}

struct PinejayRedoOldBatchRow: View {
    let pinejay: PinejayLibraryController
    let item: PinejayRedoOldItem
    @State private var thumb: NSImage?

    var body: some View {
        HStack(spacing: 12) {
            ZStack {
                Color(nsColor: .controlBackgroundColor)
                if let thumb {
                    Image(nsImage: thumb).resizable().scaledToFill()
                } else {
                    Image(systemName: "photo").foregroundStyle(.secondary)
                }
            }
            .frame(width: 58, height: 46)
            .clipped()
            .clipShape(RoundedRectangle(cornerRadius: 3))

            VStack(alignment: .leading, spacing: 3) {
                HStack(spacing: 6) {
                    Text(item.displayName)
                        .font(.system(size: 12, weight: .medium))
                        .lineLimit(1)
                        .truncationMode(.middle)
                    if let iso = item.iso {
                        Text("ISO \(String(iso))")
                            .font(.caption2.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                }
                statusLabel
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .task(id: item.photo.gridThumbURL ?? "") {
            guard let url = item.photo.gridThumbURL, !url.isEmpty else { return }
            if let cached = pinejay.thumbnailCache.cachedImage(libraryID: pinejay.connection.libraryID, thumbURL: url) {
                thumb = cached
                return
            }
            let loaded = await pinejay.thumbnailImage(for: url)
            if !Task.isCancelled { thumb = loaded }
        }
    }

    @ViewBuilder
    private var statusLabel: some View {
        switch item.status {
        case .waiting:
            Label(item.status.title, systemImage: "clock")
                .font(.caption)
                .foregroundStyle(.secondary)
        case .downloading:
            Label(item.status.title, systemImage: "arrow.down.circle")
                .font(.caption.monospacedDigit())
                .foregroundStyle(.secondary)
        case .rendering:
            Label(item.status.title, systemImage: "sparkles")
                .font(.caption)
                .foregroundStyle(.primary)
        case .saving:
            Label(item.status.title, systemImage: "arrow.up.circle")
                .font(.caption)
                .foregroundStyle(.primary)
        case .succeeded(let notice):
            VStack(alignment: .leading, spacing: 2) {
                Label(item.status.title, systemImage: "checkmark.circle")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                if let notice, !notice.isEmpty {
                    Text(notice)
                        .font(.caption2)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        case .failed(let reason):
            VStack(alignment: .leading, spacing: 2) {
                Label(item.status.title, systemImage: "exclamationmark.circle")
                    .font(.caption)
                    .foregroundStyle(.red)
                Text(reason)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
        case .notDone:
            Label(item.status.title, systemImage: "minus.circle")
                .font(.caption)
                .foregroundStyle(.secondary)
        }
    }
}
