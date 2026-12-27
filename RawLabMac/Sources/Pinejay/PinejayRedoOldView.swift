import AppKit
import RawLabKit
import SwiftUI

/// 在 `EditorView` 上挂载老照片重修面板与互斥提示。
struct PinejayRedoOldHostModifier: ViewModifier {
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel

    func body(content: Content) -> some View {
        content
            .sheet(isPresented: Binding(
                get: { pinejay.redoOld.isSheetPresented },
                set: { pinejay.redoOld.isSheetPresented = $0 }
            )) {
                PinejayRedoOldView(pinejay: pinejay, model: model)
            }
            .alert(L10n.text("已有批量任务正在运行"), isPresented: Binding(
                get: { pinejay.redoOld.busyAlertMessage != nil },
                set: { if !$0 { pinejay.redoOld.busyAlertMessage = nil } }
            )) {
                Button(L10n.text("查看当前任务")) {
                    pinejay.redoOld.busyAlertMessage = nil
                    pinejay.redoOld.onOpenConflictingTask()
                }
                Button(L10n.text("好"), role: .cancel) {
                    pinejay.redoOld.busyAlertMessage = nil
                }
            } message: {
                Text(pinejay.redoOld.busyAlertMessage ?? "")
            }
    }
}

/// 松鸦侧栏“待修”下面的“老照片重修…”入口行（未连接时灰掉并说明；运行中复用黄色细进度条）。
struct PinejayRedoOldSidebarRow: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController

    var body: some View {
        let _ = localizationLocale
        let connected = pinejay.connection.isConnected
        VStack(alignment: .leading, spacing: 2) {
            HStack(spacing: 4) {
                Button {
                    pinejay.openRedoOld()
                } label: {
                    HStack(spacing: 6) {
                        Image(systemName: "wand.and.stars")
                            .foregroundStyle(connected ? Color.secondary : Color.secondary.opacity(0.45))
                        Text(L10n.text("老照片重修…"))
                            .foregroundStyle(connected ? Color.primary : Color.secondary)
                        Spacer(minLength: 0)
                    }
                    .font(.system(size: 12))
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .disabled(!connected)
                .help(connected
                      ? L10n.text("挑出高感光度老 RAW 照片，用 AI 降噪重新处理并回传松鸦。")
                      : L10n.text("未连接松鸦，请先连接后再使用老照片重修。"))
                .accessibilityIdentifier("pinejay.redoOld.entry")

                if let progressText = pinejay.redoOld.sidebarProgressText {
                    let isPaused: Bool = {
                        if case .pausedAuthRequired = pinejay.redoOld.phase { return true }
                        return false
                    }()
                    PinejayAlbumExportSidebarBadge(
                        progressText: progressText,
                        fraction: pinejay.redoOld.progressFraction,
                        isPaused: isPaused,
                        helpText: L10n.text("查看老照片重修进度"),
                        accessibilityID: "pinejay.redoOld.sidebarProgress",
                        onTap: { pinejay.redoOld.reopenSheet() }
                    )
                }
            }
            .padding(.horizontal, 8)
            .frame(height: 27)

            if !connected {
                Text(L10n.text("未连接松鸦，连接后可用。"))
                    .font(.system(size: 10))
                    .foregroundStyle(.secondary)
                    .padding(.horizontal, 8)
                    .padding(.bottom, 2)
            }
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 2)
    }
}

/// 老照片重修三步主面板（挑照片 → 试一张 → 整批重修与整批撤销）。
struct PinejayRedoOldView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    @State private var showingLicenses = false

    private var redo: PinejayRedoOldController { pinejay.redoOld }

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 0) {
            headerSection
            bannerSection
            Divider()
            stepBodySection
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            Divider()
            footerSection
        }
        .frame(minWidth: 920, idealWidth: 980, minHeight: 640, idealHeight: 700)
        .background(Color(nsColor: .windowBackgroundColor))
        .preferredColorScheme(.dark)
        .sheet(isPresented: $showingLicenses) {
            MacAIModelLicenseSheet(installedDirectory: model.aiModelManager.store.installedPackageURL())
                .environment(\.locale, localizationLocale)
        }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.redoOld.sheet")
    }

    // MARK: - 顶部标题、三步指示与总进度

    private var headerSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .center, spacing: 12) {
                VStack(alignment: .leading, spacing: 3) {
                    Text(headerTitle)
                        .font(.title2.weight(.semibold))
                    Text(headerSubtitle)
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .monospacedDigit()
                }
                Spacer(minLength: 12)
                if redo.phase == .configuring {
                    stepIndicator
                } else if redo.isRunning {
                    Text(redo.undoRunning
                         ? "\(redo.undoCompletedCount) / \(redo.undoTotalCount)"
                         : "\(redo.finishedCount) / \(redo.totalWorkCount)")
                        .font(.headline.monospacedDigit())
                }
            }
            if redo.undoRunning && redo.undoTotalCount > 0 {
                ProgressView(value: Double(redo.undoCompletedCount), total: Double(redo.undoTotalCount))
                    .tint(.yellow)
                    .accessibilityIdentifier("pinejay.redoOld.undoProgress")
            } else if redo.phase != .configuring && !redo.items.isEmpty {
                ProgressView(value: redo.progressFraction, total: 1.0)
                    .tint(.yellow)
                    .accessibilityIdentifier("pinejay.redoOld.progress")
            }
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 14)
    }

    private var stepIndicator: some View {
        HStack(spacing: 6) {
            ForEach(PinejayRedoOldStep.allCases, id: \.rawValue) { item in
                let active = redo.step == item
                let enabled: Bool = {
                    switch item {
                    case .pick: return true
                    case .trial: return redo.canAdvanceToTrial
                    case .batch: return redo.selectedPhotoCount > 0
                    }
                }()
                Button {
                    redo.goToStep(item)
                } label: {
                    HStack(spacing: 5) {
                        Text("\(item.rawValue + 1)")
                            .font(.system(size: 11, weight: .semibold).monospacedDigit())
                            .foregroundStyle(active ? Color.black : Color.secondary)
                            .frame(width: 18, height: 18)
                            .background(active ? Color.yellow : Color.white.opacity(0.10), in: RoundedRectangle(cornerRadius: 4))
                        Text(item.title)
                            .font(.system(size: 12, weight: active ? .semibold : .regular))
                            .foregroundStyle(active ? Color.yellow : (enabled ? Color.primary : Color.secondary))
                    }
                    .padding(.horizontal, 8)
                    .padding(.vertical, 4)
                    .background(active ? Color.yellow.opacity(0.12) : .clear, in: RoundedRectangle(cornerRadius: 5))
                }
                .buttonStyle(.plain)
                .disabled(!enabled)
                .accessibilityIdentifier("pinejay.redoOld.step.\(item.rawValue)")
            }
        }
    }

    private var headerTitle: String {
        if redo.undoRunning {
            return L10n.text("正在撤销这一批老照片重修…")
        }
        switch redo.phase {
        case .configuring:
            return L10n.text("老照片重修")
        case .running:
            return L10n.text("正在重修老照片")
        case .stopping:
            return L10n.text("正在停止老照片重修…")
        case .pausedAuthRequired:
            return L10n.text("已暂停老照片重修")
        case .stoppedDiskFull:
            return L10n.text("磁盘空间不够 · 已停止重修")
        case .stopped:
            return L10n.text("已停止老照片重修")
        case .completed:
            return L10n.text("老照片重修完成")
        }
    }

    private var headerSubtitle: String {
        if redo.undoRunning {
            return L10n.format("正在退回 %@ / %@ 张…", String(redo.undoCompletedCount), String(redo.undoTotalCount))
        }
        if redo.phase == .configuring {
            if redo.loadingCatalog {
                return L10n.text("正在按条件查找有 RAW 的照片…")
            }
            if redo.excludedPhotoCount > 0 {
                return L10n.format("已选 %@ 张 RAW（已去掉 %@ 张）· 降噪强度 %@%%",
                                   String(redo.selectedPhotoCount),
                                   String(redo.excludedPhotoCount),
                                   String(Int(redo.strength.rounded())))
            }
            return L10n.format("符合条件 %@ 张 RAW · 降噪强度 %@%%",
                               String(redo.selectedPhotoCount),
                               String(Int(redo.strength.rounded())))
        }
        var parts = [
            L10n.format("完成 %@ 张", String(redo.succeededCount)),
            L10n.format("失败 %@ 张", String(redo.failedCount))
        ]
        if !redo.phase.isActiveWork && redo.notDoneCount > 0 {
            parts.append(L10n.format("未做 %@ 张", String(redo.notDoneCount)))
        }
        return parts.joined(separator: " · ")
    }

    // MARK: - 模型下载（复用现有入口）、错误、暂停与上次批次撤销横幅

    @ViewBuilder
    private var bannerSection: some View {
        if redo.needsAIModelDownload {
            VStack(alignment: .leading, spacing: 6) {
                MacAIModelPackageSection(model: model, showingLicenses: $showingLicenses)
            }
            .font(.system(size: 12))
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, 20)
            .padding(.vertical, 10)
            .background(Color(nsColor: .controlBackgroundColor))
        } else if let blocker = redo.aiReadinessBlocker, redo.phase == .configuring {
            bannerRow(symbol: "exclamationmark.triangle", text: blocker, isError: true) {
                EmptyView()
            }
        }

        if let err = redo.catalogError, redo.phase == .configuring {
            bannerRow(symbol: "exclamationmark.triangle", text: err, isError: true) {
                Button(L10n.text("重试")) { redo.reloadCatalog() }
                    .controlSize(.small)
            }
        } else if case .pausedAuthRequired(let reason, let canResume) = redo.phase {
            bannerRow(symbol: "person.crop.circle.badge.exclamationmark", text: reason, isError: false) {
                if canResume {
                    Button(L10n.text("继续重修")) { _ = redo.resumeRemaining() }
                        .buttonStyle(.borderedProminent).tint(.yellow).controlSize(.small)
                } else {
                    Button(L10n.text("重新登录")) { redo.onRequestLogin() }
                        .buttonStyle(.borderedProminent).tint(.yellow).controlSize(.small)
                }
            }
        } else if case .stoppedDiskFull(let reason) = redo.phase {
            bannerRow(symbol: "externaldrive.badge.exclamationmark", text: reason, isError: true) {
                EmptyView()
            }
        } else if redo.phase == .configuring, let record = redo.lastBatchRecord, record.hasUndoableEntries, redo.canUndoLastBatch {
            bannerRow(
                symbol: "arrow.uturn.backward",
                text: L10n.format("上次重修了一批共 %@ 张老照片，如需恢复可以整批撤销。", String(record.pendingUndoCount)),
                isError: false
            ) {
                Button(L10n.text("撤销上一批")) { _ = redo.undoLastBatch() }
                    .controlSize(.small)
                    .accessibilityIdentifier("pinejay.redoOld.undoPrevious")
            }
        }

        if let outcome = redo.undoOutcome {
            undoOutcomeBanner(outcome)
        }
    }

    private func bannerRow<Action: View>(
        symbol: String,
        text: String,
        isError: Bool,
        @ViewBuilder action: () -> Action
    ) -> some View {
        HStack(spacing: 10) {
            Image(systemName: symbol)
                .foregroundStyle(isError ? Color.red : Color.yellow)
            Text(text)
                .font(.callout)
                .foregroundStyle(.primary)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 8)
            action()
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
        .background(Color(nsColor: .controlBackgroundColor))
    }

    // MARK: - 主体三步内容

    @ViewBuilder
    private var stepBodySection: some View {
        if redo.phase != .configuring || redo.step == .batch {
            batchSection
        } else if redo.step == .trial {
            PinejayRedoOldTrialView(pinejay: pinejay, model: model)
        } else {
            pickSection
        }
    }

    // MARK: - 第一步：挑照片

    private var pickSection: some View {
        VStack(spacing: 0) {
            filterBar
            Divider()
            pickGridArea
        }
    }

    private var filterBar: some View {
        HStack(spacing: 14) {
            HStack(spacing: 6) {
                Text(L10n.text("到哪一年为止"))
                    .font(.system(size: 12))
                    .foregroundStyle(.secondary)
                Picker("", selection: Binding(
                    get: { redo.filter.maxYear },
                    set: { year in redo.updateFilter { $0.maxYear = year } }
                )) {
                    ForEach(PinejayRedoOldFilter.availableYears(), id: \.self) { year in
                        Text(L10n.format("%@ 年及以前", String(year))).tag(year)
                    }
                }
                .labelsHidden()
                .frame(width: 128)
                .id(localizationLocale.identifier)
                .accessibilityIdentifier("pinejay.redoOld.filter.maxYear")
            }

            HStack(spacing: 6) {
                Text(L10n.text("感光度"))
                    .font(.system(size: 12))
                    .foregroundStyle(.secondary)
                Picker("", selection: Binding(
                    get: { redo.filter.isoMin },
                    set: { iso in redo.updateFilter { $0.isoMin = iso } }
                )) {
                    ForEach(PinejayRedoOldISOMin.allCases) { iso in
                        Text(iso.label).tag(iso)
                    }
                }
                .labelsHidden()
                .frame(width: 108)
                .id(localizationLocale.identifier)
                .accessibilityIdentifier("pinejay.redoOld.filter.isoMin")
            }

            Toggle(L10n.text("只看星标"), isOn: Binding(
                get: { redo.filter.starredOnly },
                set: { flag in redo.updateFilter { $0.starredOnly = flag } }
            ))
            .toggleStyle(.checkbox)
            .font(.system(size: 12))
            .accessibilityIdentifier("pinejay.redoOld.filter.starred")

            Toggle(L10n.text("只要还没修过的"), isOn: Binding(
                get: { redo.filter.uneditedOnly },
                set: { flag in redo.updateFilter { $0.uneditedOnly = flag } }
            ))
            .toggleStyle(.checkbox)
            .font(.system(size: 12))
            .accessibilityIdentifier("pinejay.redoOld.filter.unedited")

            Spacer(minLength: 4)

            if redo.excludedPhotoCount > 0 {
                Button(L10n.format("恢复去掉的 %@ 张", String(redo.excludedPhotoCount))) {
                    redo.restoreAllExcluded()
                }
                .controlSize(.small)
                .accessibilityIdentifier("pinejay.redoOld.filter.restoreExcluded")
            }
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
        .background(Color(nsColor: .controlBackgroundColor).opacity(0.4))
    }

    private var pickGridArea: some View {
        Group {
            if redo.loadingCatalog {
                VStack(spacing: 10) {
                    ProgressView().controlSize(.small)
                    Text(L10n.text("正在查找符合条件的 RAW 照片…"))
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else if redo.selectedCatalogItems.isEmpty {
                VStack(spacing: 10) {
                    Image(systemName: "photo.on.rectangle.angled")
                        .font(.system(size: 28))
                        .foregroundStyle(.secondary)
                    Text(redo.catalogItems.isEmpty
                         ? L10n.text("没有找到符合条件的 RAW 照片，可以放宽年份或感光度条件试试。")
                         : L10n.text("列表里的照片都已去掉，点上方按钮可以恢复。"))
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .multilineTextAlignment(.center)
                        .frame(maxWidth: 360)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .padding(24)
            } else {
                let columns = [GridItem(.adaptive(minimum: 124, maximum: 156), spacing: 10)]
                ScrollView {
                    LazyVGrid(columns: columns, spacing: 10) {
                        ForEach(redo.selectedCatalogItems) { item in
                            PinejayRedoOldPickTile(
                                pinejay: pinejay,
                                item: item,
                                onExclude: { redo.excludePhoto(item.id) }
                            )
                        }
                    }
                    .padding(16)
                }
                .background(Color(nsColor: NSColor(white: 0.13, alpha: 1)))
            }
        }
    }

    // MARK: - 第三步：整批重修进度、失败与撤销结果

    private var batchSection: some View {
        VStack(spacing: 0) {
            let displayItems = redo.phase == .configuring ? redo.selectedCatalogItems : redo.items
            if displayItems.isEmpty {
                VStack(spacing: 10) {
                    Image(systemName: "photo.stack")
                        .font(.system(size: 26))
                        .foregroundStyle(.secondary)
                    Text(L10n.text("没有待重修的照片。"))
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                ScrollView {
                    LazyVStack(spacing: 0) {
                        ForEach(displayItems) { item in
                            PinejayRedoOldBatchRow(pinejay: pinejay, item: item)
                                .padding(.horizontal, 16)
                                .padding(.vertical, 9)
                            Divider()
                                .padding(.leading, 86)
                        }
                    }
                }
                .background(Color(nsColor: NSColor(white: 0.13, alpha: 1)))
            }
        }
    }

    private func undoOutcomeBanner(_ outcome: PinejayRedoOldUndoOutcome) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                Image(systemName: outcome.failedItems.isEmpty ? "checkmark.circle" : "exclamationmark.triangle")
                    .foregroundStyle(outcome.failedItems.isEmpty ? Color.yellow : Color.red)
                Text(L10n.format("已撤销 %@ 张照片的重修。", String(outcome.revertedCount)))
                    .font(.callout.weight(.semibold))
                Spacer()
                Button {
                    redo.undoOutcome = nil
                } label: {
                    Image(systemName: "xmark")
                        .font(.system(size: 10, weight: .semibold))
                        .foregroundStyle(.secondary)
                }
                .buttonStyle(.plain)
                .help(L10n.text("关闭"))
            }
            if let interrupted = outcome.interruptedReason, !interrupted.isEmpty {
                Text(L10n.format("撤销已中断（%@），恢复后可再次点撤销继续退回剩余照片。", interrupted))
                    .font(.caption)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if !outcome.skippedModified.isEmpty || !outcome.failedItems.isEmpty {
                ScrollView {
                    VStack(alignment: .leading, spacing: 6) {
                        if !outcome.skippedModified.isEmpty {
                            Text(L10n.format("以下 %@ 张在这批之后又被改过，未改动：", String(outcome.skippedModified.count)))
                                .font(.caption)
                                .foregroundStyle(.secondary)
                            ForEach(outcome.skippedModified) { skipped in
                                HStack(spacing: 6) {
                                    Text("• \(skipped.fileName)")
                                        .font(.caption.weight(.medium))
                                    Text(skipped.reason)
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                }
                            }
                        }
                        if !outcome.failedItems.isEmpty {
                            Text(L10n.format("以下 %@ 张未能撤销：", String(outcome.failedItems.count)))
                                .font(.caption)
                                .foregroundStyle(.red)
                            ForEach(outcome.failedItems) { failed in
                                HStack(spacing: 6) {
                                    Text("• \(failed.fileName)")
                                        .font(.caption.weight(.medium))
                                    Text(failed.reason)
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                }
                            }
                        }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
                .frame(maxHeight: 132)
            }
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 12)
        .background(Color(nsColor: .controlBackgroundColor))
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.redoOld.undoOutcome")
    }

    // MARK: - 底部操作栏

    private var footerSection: some View {
        HStack(spacing: 10) {
            Text(footerNote)
                .font(.caption)
                .foregroundStyle(.secondary)
                .lineLimit(2)
            Spacer(minLength: 12)
            footerButtons
        }
        .controlSize(.large)
        .padding(.horizontal, 20)
        .padding(.vertical, 14)
    }

    private var footerNote: String {
        if redo.undoRunning {
            return L10n.text("正在把这批修改和成片退回写之前的样子，请稍候。")
        }
        if redo.phase.isActiveWork {
            return L10n.text("关闭此面板后会在后台继续重修，点侧栏进度可随时回来查看。")
        }
        guard redo.phase == .configuring else {
            return ""
        }
        switch redo.step {
        case .pick:
            return L10n.text("只列出包含 RAW 的照片；点小图右上角可单独去掉不需要重修的照片。")
        case .trial:
            return L10n.format("当前降噪强度 %@%%；试修不会写入任何编辑。", String(Int(redo.strength.rounded())))
        case .batch:
            return L10n.format("将在现有编辑上只打开 AI 降噪（强度 %@%%）并把成片传回松鸦。", String(Int(redo.strength.rounded())))
        }
    }

    @ViewBuilder
    private var footerButtons: some View {
        if redo.undoRunning {
            Button(L10n.text("正在撤销…")) {}
                .disabled(true)
        } else {
            switch redo.phase {
            case .configuring:
                Button(L10n.text("取消")) { redo.dismissSheet() }
                    .keyboardShortcut(.cancelAction)
                if redo.step == .pick {
                    Button(L10n.format("下一步：试一张（共 %@ 张）", String(redo.selectedPhotoCount))) {
                        redo.goToStep(.trial)
                    }
                    .buttonStyle(.borderedProminent)
                    .tint(.yellow)
                    .disabled(!redo.canAdvanceToTrial)
                    .accessibilityIdentifier("pinejay.redoOld.toTrial")
                } else if redo.step == .trial {
                    Button(L10n.text("上一步")) { redo.goToStep(.pick) }
                    Button(L10n.format("整批重修 %@ 张", String(redo.selectedPhotoCount))) {
                        _ = redo.startBatch()
                    }
                    .buttonStyle(.borderedProminent)
                    .tint(.yellow)
                    .disabled(!redo.canStartBatch)
                    .accessibilityIdentifier("pinejay.redoOld.startBatch")
                } else {
                    Button(L10n.text("返回试一张")) { redo.goToStep(.trial) }
                    Button(L10n.format("整批重修 %@ 张", String(redo.selectedPhotoCount))) {
                        _ = redo.startBatch()
                    }
                    .buttonStyle(.borderedProminent)
                    .tint(.yellow)
                    .disabled(!redo.canStartBatch)
                    .accessibilityIdentifier("pinejay.redoOld.startBatch")
                }

            case .running, .stopping:
                Button(L10n.text("后台继续")) { redo.dismissSheet() }
                    .accessibilityIdentifier("pinejay.redoOld.background")
                Button(redo.phase == .stopping ? L10n.text("正在停止…") : L10n.text("停止")) {
                    redo.stopBatch()
                }
                .disabled(redo.phase == .stopping)
                .accessibilityIdentifier("pinejay.redoOld.stop")

            case .pausedAuthRequired(_, let canResume):
                Button(L10n.text("关闭")) { redo.dismissSheet() }
                if redo.canUndoLastBatch {
                    Button(L10n.text("撤销这一批")) { _ = redo.undoLastBatch() }
                        .accessibilityIdentifier("pinejay.redoOld.undoBatch")
                }
                if canResume {
                    Button(L10n.text("继续重修")) { _ = redo.resumeRemaining() }
                        .buttonStyle(.borderedProminent)
                        .tint(.yellow)
                        .accessibilityIdentifier("pinejay.redoOld.resume")
                } else {
                    Button(L10n.text("重新登录")) { redo.onRequestLogin() }
                        .buttonStyle(.borderedProminent)
                        .tint(.yellow)
                }

            case .stopped, .stoppedDiskFull, .completed:
                Button(L10n.text("关闭")) { redo.dismissSheet() }
                    .keyboardShortcut(.cancelAction)
                if redo.canUndoLastBatch {
                    Button(L10n.text("撤销这一批")) { _ = redo.undoLastBatch() }
                        .accessibilityIdentifier("pinejay.redoOld.undoBatch")
                }
                if redo.failedCount > 0 {
                    Button(L10n.format("只重试失败的 %@ 张", String(redo.failedCount))) {
                        _ = redo.retryFailed()
                    }
                    .buttonStyle(.borderedProminent)
                    .tint(.yellow)
                    .accessibilityIdentifier("pinejay.redoOld.retryFailed")
                } else if redo.notDoneCount > 0 {
                    Button(L10n.format("继续未做的 %@ 张", String(redo.notDoneCount))) {
                        _ = redo.resumeRemaining()
                    }
                    .buttonStyle(.borderedProminent)
                    .tint(.yellow)
                    .accessibilityIdentifier("pinejay.redoOld.resume")
                }
            }
        }
    }
}
