import AppKit
import RawLabKit
import SwiftUI

enum MacSettingsTab: String, CaseIterable, Identifiable {
    case general
    case performanceAndAI
    case storageAndCache
    case privacyAndUpdates
    case smartAssistant

    var id: String { rawValue }
}

struct MacSettingsView: View {
    @Environment(\.locale) private var localizationLocale
    @ObservedObject var runtime: MacUpdateRuntime
    @ObservedObject var viewCommands: MacViewCommandState
    @Binding var selectedTab: MacSettingsTab
    var openSoftwareUpdateWindow: () -> Void = {}
    var checkForUpdates: () -> Void = {}

    @AppStorage(L10n.preferenceKey) private var languagePreference = AppLanguage.system.rawValue
    @AppStorage(InspectorExpansionMode.preferenceKey) private var inspectorExpansionModeRaw = InspectorExpansionMode.exclusive.rawValue
    @AppStorage(MacViewingState.defaultMarginsPreferenceKey) private var defaultPhotoMargins = false
    @AppStorage(MacGPUModePreference.preferenceKey) private var gpuModePreferenceRaw = MacGPUModePreference.auto.rawValue
    @ObservedObject private var fallbackAIModelManager = EditorModel.sharedAIModelManager

    @State private var showingAILicenses = false
    @State private var confirmingRemoveAIModel = false
    @State private var editedThumbnailCacheBytes: Int64 = 0
    @State private var clearingCache = false
    @State private var cacheClearedFeedbackVisible = false

    var body: some View {
        let _ = localizationLocale
        TabView(selection: $selectedTab) {
            generalTab
                .tabItem {
                    Label(L10n.text("通用"), systemImage: "gearshape")
                }
                .tag(MacSettingsTab.general)

            performanceAndAITab
                .tabItem {
                    Label(L10n.text("性能与 AI"), systemImage: "cpu")
                }
                .tag(MacSettingsTab.performanceAndAI)

            storageAndCacheTab
                .tabItem {
                    Label(L10n.text("存储与缓存"), systemImage: "internaldrive")
                }
                .tag(MacSettingsTab.storageAndCache)

            privacyAndUpdatesTab
                .tabItem {
                    Label(L10n.text("隐私与更新"), systemImage: "hand.raised")
                }
                .tag(MacSettingsTab.privacyAndUpdates)

            smartAssistantTab
                .tabItem {
                    Label(L10n.text("智能助手"), systemImage: "sparkles")
                }
                .tag(MacSettingsTab.smartAssistant)
        }
        .frame(width: 580, height: 470)
        .background(Color(nsColor: .windowBackgroundColor))
        .preferredColorScheme(.dark)
        .sheet(isPresented: $showingAILicenses) {
            MacAIModelLicenseSheet(installedDirectory: activeAIModelManager.store.installedPackageURL())
                .environment(\.locale, localizationLocale)
                .preferredColorScheme(.dark)
        }
        .alert(L10n.text("确定删除已下载的 AI 降噪模型？"), isPresented: $confirmingRemoveAIModel) {
            Button(L10n.text("删除"), role: .destructive) {
                removeDownloadedAIModel()
            }
            Button(L10n.text("取消"), role: .cancel) {}
        } message: {
            if case .installed(_, let unpackedBytes, _) = activeAIModelState {
                Text(L10n.format("删除后将释放约 %@ MB 磁盘空间，需要时可重新下载。",
                                 AIModelPackageError.formatMegabytes(unpackedBytes)))
            }
        }
    }

    // MARK: - Tab 1: General

    private var generalTab: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                settingsCard {
                    VStack(alignment: .leading, spacing: 14) {
                        Picker(L10n.text("语言"), selection: $languagePreference) {
                            ForEach(AppLanguage.allCases) { language in
                                Text(language.nativeName).tag(language.rawValue)
                            }
                        }
                        .id(localizationLocale.identifier)
                        .accessibilityIdentifier("settings.language")

                        Divider()

                        VStack(alignment: .leading, spacing: 6) {
                            Picker(L10n.text("面板展开模式"), selection: Binding(
                                get: { InspectorExpansionMode.parse(inspectorExpansionModeRaw).rawValue },
                                set: { raw in
                                    let mode = InspectorExpansionMode.parse(raw)
                                    inspectorExpansionModeRaw = mode.rawValue
                                    runtime.model?.setInspectorExpansionMode(mode)
                                }
                            )) {
                                ForEach(InspectorExpansionMode.allCases) { mode in
                                    Text(mode.title).tag(mode.rawValue)
                                }
                            }
                            .id("expansion.\(localizationLocale.identifier)")
                            .accessibilityIdentifier("settings.inspectorExpansionMode")

                            Text(L10n.text("常规调色面板可同时展开；几何与镜头、局部蒙版、污点修复与我的预设仍保持独占，画布吸管同时仅启用一个。"))
                                .font(.callout)
                                .foregroundStyle(.secondary)
                                .fixedSize(horizontal: false, vertical: true)
                        }

                        Divider()

                        Toggle(L10n.text("照片四周留白"), isOn: Binding(
                            get: { defaultPhotoMargins },
                            set: { enabled in
                                defaultPhotoMargins = enabled
                                viewCommands.applyDefaultMargins(enabled)
                            }
                        ))
                        .accessibilityIdentifier("settings.photoMargins")
                    }
                }
            }
            .padding(20)
        }
    }

    // MARK: - Tab 2: Performance & AI

    private var activeAIModelManager: AIModelPackageManager {
        runtime.model?.aiModelManager ?? fallbackAIModelManager
    }

    private var activeAIModelState: AIModelPackageState {
        runtime.model?.aiModelPackageState ?? fallbackAIModelManager.state
    }

    private var canRemoveDownloadedAIModel: Bool {
        if let model = runtime.model {
            return model.canRemoveDownloadedAIModel
        }
        return !AIModelAccessTracker.shared.hasActiveReaders
    }

    private var isExportingOrAIRunning: Bool {
        guard let model = runtime.model else { return false }
        return model.aiState.isRunning || model.exporting
    }

    private func startAIModelDownload() {
        if let model = runtime.model {
            model.downloadAIModel()
        } else {
            fallbackAIModelManager.startDownload()
        }
    }

    private func cancelAIModelDownload() {
        if let model = runtime.model {
            model.cancelAIModelDownload()
        } else {
            fallbackAIModelManager.cancelDownload()
        }
    }

    private func removeDownloadedAIModel() {
        if let model = runtime.model {
            model.removeDownloadedAIModel()
        } else if !AIModelAccessTracker.shared.hasActiveReaders {
            fallbackAIModelManager.removeDownloadedModel()
        }
    }

    private var performanceAndAITab: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                settingsCard {
                    VStack(alignment: .leading, spacing: 8) {
                        Picker(L10n.text("渲染加速"), selection: Binding(
                            get: {
                                (runtime.model?.gpuModePreference ?? MacGPUModePreference.parse(gpuModePreferenceRaw)).rawValue
                            },
                            set: { raw in
                                let mode = MacGPUModePreference.parse(raw)
                                gpuModePreferenceRaw = mode.rawValue
                                runtime.model?.setGPUModePreference(mode)
                            }
                        )) {
                            ForEach(MacGPUModePreference.allCases) { mode in
                                Text(mode.title).tag(mode.rawValue)
                            }
                        }
                        .id("gpu.\(localizationLocale.identifier)")
                        .accessibilityIdentifier("settings.gpuMode")

                        Text(L10n.text("GPU 自动会在硬件不可用或显存不足时自动回退至 CPU；强制 GPU 在失败时直接报错，不静默回退。"))
                            .font(.callout)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }

                settingsCard {
                    VStack(alignment: .leading, spacing: 10) {
                        Text(L10n.text("AI 降噪模型管理"))
                            .font(.headline)
                        aiModelPackageContent
                    }
                }
            }
            .padding(20)
        }
        .onAppear {
            activeAIModelManager.refresh()
        }
    }

    @ViewBuilder
    private var aiModelPackageContent: some View {
        switch activeAIModelState {
        case .notInstalled(let downloadBytes, _):
            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.format("尚未下载 AI 降噪模型（约 %@ MB）。",
                                 AIModelPackageError.formatMegabytes(downloadBytes)))
                    .font(.callout)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("settings.ai.model.notInstalled")
                Text(L10n.text("模型（DualDn、Restormer）仅限非商业用途。"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                HStack(spacing: 10) {
                    Button(L10n.text("下载模型")) { startAIModelDownload() }
                        .disabled(isExportingOrAIRunning)
                        .accessibilityIdentifier("settings.ai.model.download")
                    Button(L10n.text("查看许可")) { showingAILicenses = true }
                        .buttonStyle(.link)
                        .accessibilityIdentifier("settings.ai.model.license")
                }
            }

        case .downloading(let completed, let total):
            VStack(alignment: .leading, spacing: 6) {
                if total > 0 {
                    ProgressView(value: Double(completed), total: Double(total))
                } else {
                    ProgressView()
                }
                HStack(spacing: 10) {
                    Text(total > 0
                         ? L10n.format("正在下载 AI 降噪模型… %@ / %@ MB",
                                       AIModelPackageError.formatProgressMegabytes(completed),
                                       AIModelPackageError.formatMegabytes(total))
                         : L10n.text("正在下载 AI 降噪模型…"))
                        .font(.callout)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("settings.ai.model.progress")
                    Spacer(minLength: 0)
                    Button(L10n.text("取消")) { cancelAIModelDownload() }
                        .accessibilityIdentifier("settings.ai.model.cancel")
                }
            }

        case .verifying:
            VStack(alignment: .leading, spacing: 6) {
                ProgressView()
                HStack(spacing: 10) {
                    Text(L10n.text("正在校验 AI 降噪模型…"))
                        .font(.callout)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("settings.ai.model.verifying")
                    Spacer(minLength: 0)
                    Button(L10n.text("取消")) { cancelAIModelDownload() }
                        .accessibilityIdentifier("settings.ai.model.cancel")
                }
            }

        case .installing:
            VStack(alignment: .leading, spacing: 6) {
                ProgressView()
                HStack(spacing: 10) {
                    Text(L10n.text("正在安装 AI 降噪模型…"))
                        .font(.callout)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("settings.ai.model.installing")
                    Spacer(minLength: 0)
                    Button(L10n.text("取消")) { cancelAIModelDownload() }
                        .accessibilityIdentifier("settings.ai.model.cancel")
                }
            }

        case .cancelled(let downloadBytes, _):
            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.text("已取消下载 AI 降噪模型。"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Text(L10n.format("尚未下载 AI 降噪模型（约 %@ MB）。",
                                 AIModelPackageError.formatMegabytes(downloadBytes)))
                    .font(.callout)
                    .fixedSize(horizontal: false, vertical: true)
                Text(L10n.text("模型（DualDn、Restormer）仅限非商业用途。"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                HStack(spacing: 10) {
                    Button(L10n.text("下载模型")) { startAIModelDownload() }
                        .disabled(isExportingOrAIRunning)
                        .accessibilityIdentifier("settings.ai.model.download")
                    Button(L10n.text("查看许可")) { showingAILicenses = true }
                        .buttonStyle(.link)
                        .accessibilityIdentifier("settings.ai.model.license")
                }
            }

        case .failed(let error, _, _):
            let primaryTitle: String = {
                if case .removeFailed = error { return L10n.text("下载模型") }
                return L10n.text("重试")
            }()
            VStack(alignment: .leading, spacing: 6) {
                Text(error.macLocalizedMessage)
                    .font(.callout)
                    .foregroundStyle(.red)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("settings.ai.model.error")
                Text(L10n.text("模型（DualDn、Restormer）仅限非商业用途。"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                HStack(spacing: 10) {
                    Button(primaryTitle) { startAIModelDownload() }
                        .disabled(isExportingOrAIRunning)
                        .accessibilityIdentifier("settings.ai.model.retry")
                    Button(L10n.text("查看许可")) { showingAILicenses = true }
                        .buttonStyle(.link)
                        .accessibilityIdentifier("settings.ai.model.license")
                }
            }

        case .installed(.downloaded, let unpackedBytes, let removeError):
            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.format("已下载 AI 降噪模型（约 %@ MB）。",
                                 AIModelPackageError.formatMegabytes(unpackedBytes)))
                    .font(.callout)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("settings.ai.model.installed")
                if let removeError {
                    Text(removeError.macLocalizedMessage)
                        .font(.callout)
                        .foregroundStyle(.red)
                        .textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)
                }
                HStack(spacing: 12) {
                    Button(L10n.text("查看许可")) { showingAILicenses = true }
                        .buttonStyle(.link)
                        .accessibilityIdentifier("settings.ai.model.license")
                    Spacer(minLength: 0)
                    Button(L10n.text("删除已下载模型"), role: .destructive) {
                        confirmingRemoveAIModel = true
                    }
                    .disabled(isExportingOrAIRunning || !canRemoveDownloadedAIModel)
                    .accessibilityIdentifier("settings.ai.model.remove")
                }
            }

        case .installed(.bundled, let unpackedBytes, _), .installed(.override, let unpackedBytes, _):
            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.format("已下载 AI 降噪模型（约 %@ MB）。",
                                 AIModelPackageError.formatMegabytes(unpackedBytes)))
                    .font(.callout)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("settings.ai.model.installed")
                Button(L10n.text("查看许可")) { showingAILicenses = true }
                    .buttonStyle(.link)
                    .accessibilityIdentifier("settings.ai.model.license")
            }

        case .unavailable:
            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.text(RenderEngine.aiAvailable && !RenderEngine.aiHardwareAvailable
                               ? "AI 降噪需要 Apple Silicon GPU 和 macOS 14.4 或更新版本。"
                               : "此构建未安装 AI 降噪模型。"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Button(L10n.text("查看许可")) { showingAILicenses = true }
                    .buttonStyle(.link)
                    .accessibilityIdentifier("settings.ai.model.license")
            }
        }
    }

    // MARK: - Tab 3: Storage & Cache

    private var activeCacheDirectory: URL {
        runtime.model?.editedThumbnailCacheDirectory ?? EditorModel.defaultEditedThumbnailCacheDirectory
    }

    private func formatMegabytes(_ bytes: Int64) -> String {
        guard bytes > 0 else {
            return String(format: "%.1f MB", locale: L10n.locale, 0.0)
        }
        let mb = Double(bytes) / 1_048_576.0
        if mb < 10 {
            return String(format: "%.2f MB", locale: L10n.locale, mb)
        }
        return String(format: "%.1f MB", locale: L10n.locale, mb)
    }

    private func refreshCacheBytes() async {
        let dir = activeCacheDirectory
        let bytes = await Task.detached(priority: .utility) {
            EditorModel.editedThumbnailCacheBytesOnDisk(at: dir)
        }.value
        editedThumbnailCacheBytes = bytes
    }

    private var storageAndCacheTab: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                settingsCard {
                    VStack(alignment: .leading, spacing: 12) {
                        HStack(alignment: .center, spacing: 12) {
                            VStack(alignment: .leading, spacing: 4) {
                                Text(L10n.text("已编辑缩略图缓存"))
                                    .font(.headline)
                                Text(formatMegabytes(editedThumbnailCacheBytes))
                                    .font(.callout.monospacedDigit())
                                    .foregroundStyle(.secondary)
                                    .accessibilityIdentifier("settings.cache.editedThumbnails.size")
                            }
                            Spacer(minLength: 0)
                            Button(L10n.text("清理缓存")) {
                                let model = runtime.model
                                let dir = activeCacheDirectory
                                clearingCache = true
                                Task {
                                    if let model {
                                        await model.clearEditedThumbnailCacheAsync()
                                    } else {
                                        await Task.detached(priority: .utility) {
                                            EditorModel.purgeEditedThumbnailCacheDiskFiles(at: dir)
                                        }.value
                                        PhotoThumbnails.shared.clearEditedThumbnails()
                                        NotificationCenter.default.post(
                                            name: EditorModel.didClearEditedThumbnailCacheNotification,
                                            object: dir
                                        )
                                    }
                                    await refreshCacheBytes()
                                    clearingCache = false
                                    cacheClearedFeedbackVisible = true
                                }
                            }
                            .disabled(clearingCache)
                            .accessibilityIdentifier("settings.cache.editedThumbnails.clear")
                        }

                        if cacheClearedFeedbackVisible {
                            Text(L10n.text("已清理缓存。"))
                                .font(.callout)
                                .foregroundStyle(.secondary)
                                .accessibilityIdentifier("settings.cache.clearedFeedback")
                        }

                        Divider()

                        Text(L10n.text("清理不会删除原照片、编辑参数、预设或已导入的外观。"))
                            .font(.callout)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
            }
            .padding(20)
        }
        .task(id: selectedTab == .storageAndCache) {
            if selectedTab == .storageAndCache {
                cacheClearedFeedbackVisible = false
                await refreshCacheBytes()
            }
        }
    }

    // MARK: - Tab 4: Privacy & Updates

    private var privacyAndUpdatesTab: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                settingsCard {
                    MacPrivacyAndDiagnosticsSettingsSection()
                }

                settingsCard {
                    VStack(alignment: .leading, spacing: 12) {
                        Text(L10n.text("软件更新")).font(.headline)
                        if let updates = runtime.controller {
                            MacInlineSoftwareUpdateSummary(
                                updates: updates,
                                openSoftwareUpdateWindow: openSoftwareUpdateWindow,
                                checkForUpdates: checkForUpdates
                            )
                        } else {
                            let version = Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "unknown"
                            Text(L10n.format("版本 %@", version))
                                .font(.callout)
                                .foregroundStyle(.secondary)
                            HStack(spacing: 10) {
                                Button(L10n.text("检查更新…"), action: checkForUpdates)
                                    .disabled(true)
                                Button(L10n.text("软件更新…"), action: openSoftwareUpdateWindow)
                                    .disabled(true)
                            }
                        }
                    }
                }
            }
            .padding(20)
        }
    }

    // MARK: - Tab 5: Smart Assistant

    private var smartAssistantTab: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                settingsCard {
                    VStack(alignment: .leading, spacing: 10) {
                        Label(L10n.text("智能修图助手（v0.18 预留）"), systemImage: "sparkles")
                            .font(.headline)
                        Text(L10n.text("默认完全离线；未来开启自然语言修图建议或自定义 API Key 时在此配置，绝不上传原图。"))
                            .font(.callout)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
            }
            .padding(20)
        }
    }

    private func settingsCard<Content: View>(@ViewBuilder content: () -> Content) -> some View {
        content()
            .padding(16)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.white.opacity(0.05), in: RoundedRectangle(cornerRadius: 10))
            .overlay {
                RoundedRectangle(cornerRadius: 10)
                    .strokeBorder(Color.white.opacity(0.10), lineWidth: 1)
            }
    }
}

private struct MacInlineSoftwareUpdateSummary: View {
    @ObservedObject var updates: DesktopUpdateController
    let openSoftwareUpdateWindow: () -> Void
    let checkForUpdates: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text(L10n.format("版本 %@", updates.currentVersion))
                .font(.callout)
                .foregroundStyle(.secondary)

            Toggle(L10n.text("自动检查更新"), isOn: Binding(
                get: { updates.preferences.automaticCheck },
                set: { updates.setAutomaticCheck($0) }
            ))
            .disabled(updates.storageError != nil || updates.requiresRecovery || updates.requiresStartupHealthCheck)
            .accessibilityIdentifier("settings.updates.automaticCheck")

            UpdateNoticeBanner(notice: UpdatePresentation.unavailableNotice(
                unavailableReason: updates.unavailableReason,
                storageError: updates.storageError
            ))
            .font(.callout)
            .foregroundStyle(.secondary)

            if updates.unavailableReason == nil {
                Text(L10n.text(UpdatePresentation.phase(updates.state.phase)))
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }

            if let release = updates.state.release {
                Text(L10n.format("发现新版本 %@", release.version))
                    .font(.callout.weight(.semibold))
            }

            HStack(spacing: 10) {
                Button(L10n.text("检查更新…"), action: checkForUpdates)
                    .disabled(!updates.canCheck)
                    .accessibilityIdentifier("settings.updates.check")
                Button(L10n.text("软件更新…"), action: openSoftwareUpdateWindow)
                    .accessibilityIdentifier("settings.updates.openWindow")
            }
        }
    }
}
