import RawLabKit
import SwiftUI

/// 画布顶部的松鸦状态条：原文件被改过（previous）询问、冲突提示、以及无法识别新版本字段的只读提示。
struct PinejayCanvasBanners: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    /// 看不到松鸦侧栏（收起、纯预览、切到本地文件）时，打开出错的提示改在这里显示。
    var showsOpenError = false

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 6) {
            if showsOpenError, let message = pinejay.openError {
                noticeBannerView(PinejaySyncNoticeBanner(fingerprint: "", kind: .openFailed, message: message))
            }
            if let prompt = pinejay.pendingPreviousPrompt,
               model.activeRemotePhoto?.fingerprint == prompt.fingerprint {
                promptBanner(
                    "previous", icon: "doc.badge.clock", text: L10n.text("原文件被别的软件改过，要不要沿用之前的修图？"),
                    acceptTitle: L10n.text("沿用"),
                    accept: { Task { await pinejay.acceptPendingPreviousEdit(in: model) } },
                    startFresh: { Task { await pinejay.dismissPendingPreviousEdit() } }
                )
            }
            if let prompt = pinejay.autoRecipePrompt,
               model.activeRemotePhoto?.fingerprint == prompt.fingerprint {
                promptBanner(
                    "autoRecipe", icon: "wand.and.stars", text: L10n.text("松鸦已经自动修过这张，要接着往下修吗？"),
                    acceptTitle: L10n.text("接着修"),
                    accept: { pinejay.acceptAutoRecipe(in: model) },
                    startFresh: { pinejay.declineAutoRecipe() }
                )
            }
            if let banner = pinejay.noticeBanner,
               model.activeRemotePhoto?.fingerprint == banner.fingerprint {
                noticeBannerView(banner)
            }
            if pinejay.showsTodoBar(in: model) {
                PinejayTodoBar(pinejay: pinejay, model: model)
            }
        }
    }

    private func promptBanner(
        _ identifier: String,
        icon: String,
        text: String,
        acceptTitle: String,
        accept: @escaping () -> Void,
        startFresh: @escaping () -> Void
    ) -> some View {
        HStack(spacing: 10) {
            Image(systemName: icon)
                .foregroundStyle(.yellow)
            Text(text)
                .font(.callout)
                .foregroundStyle(.primary)
                .lineLimit(2)
            Button(action: accept) {
                Text(acceptTitle)
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(.black)
                    .padding(.horizontal, 10)
                    .padding(.vertical, 4)
                    .background(Color.yellow, in: RoundedRectangle(cornerRadius: 5))
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("pinejay.\(identifier).accept")

            Button(L10n.text("从原图开始"), action: startFresh)
                .buttonStyle(.bordered)
                .controlSize(.small)
                .accessibilityIdentifier("pinejay.\(identifier).dismiss")
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(Color.black.opacity(0.84), in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.yellow.opacity(0.45), lineWidth: 1)
        }
        .padding(.horizontal, 12)
        .padding(.top, 6)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.\(identifier).banner")
    }

    private func noticeBannerView(_ banner: PinejaySyncNoticeBanner) -> some View {
        HStack(spacing: 10) {
            Image(systemName: banner.kind == .readOnlyUnsupported ? "lock.fill" : "exclamationmark.triangle.fill")
                .foregroundStyle(.yellow)
            Text(banner.message)
                .font(.callout)
                .foregroundStyle(.primary)
                .lineLimit(banner.kind == .openFailed ? nil : 2)
            if banner.kind != .readOnlyUnsupported {
                Button {
                    if banner.kind == .openFailed { pinejay.openError = nil } else { pinejay.noticeBanner = nil }
                } label: {
                    Image(systemName: "xmark")
                        .font(.caption.weight(.semibold))
                }
                .buttonStyle(.borderless)
                .accessibilityIdentifier("pinejay.notice.dismiss")
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(Color.black.opacity(0.84), in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.yellow.opacity(0.45), lineWidth: 1)
        }
        .padding(.horizontal, 12)
        .padding(.top, 6)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.notice.banner")
    }
}

/// 快照浮层里的「松鸦上的旧版本」分区，支持查看和恢复松鸦冲突快照。
struct PinejayRemoteSnapshotsSection: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    var onRestored: () -> Void = {}

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 6) {
                Text(L10n.text("松鸦上的旧版本"))
                    .font(.subheadline.weight(.semibold))
                Spacer()
                if pinejay.loadingRemoteSnapshots {
                    ProgressView().controlSize(.mini)
                } else {
                    Button {
                        Task { await pinejay.reloadRemoteSnapshots(for: model) }
                    } label: {
                        Image(systemName: "arrow.clockwise")
                            .font(.caption)
                    }
                    .buttonStyle(.borderless)
                    .help(L10n.text("刷新松鸦上的旧版本"))
                }
            }

            if let error = pinejay.remoteSnapshotsError {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.yellow)
                    .fixedSize(horizontal: false, vertical: true)
            } else if !pinejay.loadingRemoteSnapshots && pinejay.remoteSnapshots.isEmpty {
                Text(L10n.text("松鸦上暂无冲突旧版本。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
            } else {
                ForEach(pinejay.remoteSnapshots) { snap in
                    HStack(spacing: 8) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(snapshotTitle(snap))
                                .font(.caption.weight(.medium))
                                .lineLimit(1)
                                .truncationMode(.middle)
                            if let created = snap.createdAt {
                                Text(formattedISO(created))
                                    .font(.caption2)
                                    .foregroundStyle(.secondary)
                            }
                        }
                        Spacer(minLength: 4)
                        Button(L10n.text("恢复")) {
                            Task {
                                if await pinejay.restoreRemoteSnapshot(snap, in: model) {
                                    onRestored()
                                }
                            }
                        }
                        .buttonStyle(.bordered)
                        .controlSize(.small)
                        .disabled(!model.canApplyEditSnapshot || pinejay.restoringRemoteSnapshot)
                        .accessibilityIdentifier("pinejay.snapshots.restore.\(snap.id)")
                    }
                }
            }
        }
        .onAppear {
            Task { await pinejay.reloadRemoteSnapshots(for: model) }
        }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.snapshots.section")
    }

    private func snapshotTitle(_ snap: PinejayRemoteSnapshotMeta) -> String {
        if let look = snap.summary?.look, !look.isEmpty {
            return L10n.format("版本 %@ · %@", String(snap.version), look)
        }
        return L10n.format("版本 %@", String(snap.version))
    }

    private func formattedISO(_ raw: String) -> String {
        guard let date = PinejayEditCodec.parseISO8601Date(raw) else { return raw }
        return DateFormatter.localizedString(from: date, dateStyle: .short, timeStyle: .short)
    }
}
