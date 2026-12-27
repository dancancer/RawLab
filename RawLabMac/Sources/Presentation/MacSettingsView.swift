import AppKit
import RawLabKit
import SwiftUI

enum MacSettingsTab: String, CaseIterable, Identifiable {
    case general
    case pinejay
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
    var initialModelForPreview: EditorModel? = nil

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
    @State private var fallbackAgentSettings = DarkroomAgentSettingsStore()
    @State private var apiKeyInput = ""
    @State private var apiKeyStatusText: String? = nil

    private var agentSettings: DarkroomAgentSettingsStore {
        (runtime.model ?? initialModelForPreview)?.agentController.settingsStore ?? fallbackAgentSettings
    }

    var body: some View {
        let _ = localizationLocale
        TabView(selection: $selectedTab) {
            generalTab
                .tabItem {
                    Label(L10n.text("通用"), systemImage: "gearshape")
                }
                .tag(MacSettingsTab.general)

            MacPinejaySettingsTab(pinejay: runtime.pinejay, model: runtime.model)
                .tabItem {
                    Label(L10n.text("松鸦图库"), systemImage: "photo.on.rectangle.angled")
                }
                .tag(MacSettingsTab.pinejay)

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

                settingsCard {
                    MacCaptureSharpeningSettingsCard()
                }
            }
            .padding(20)
        }
    }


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

                if let manager = ObjectMaskModelPackage.shared?.manager {
                    settingsCard { ObjectMaskModelCard(manager: manager) }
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
                Text(L10n.text("模型各自沿用上游许可（Ansel GPL-3.0、NAFNet MIT、DualDn 仅限非商业用途）。"))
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
                Text(L10n.text("模型各自沿用上游许可（Ansel GPL-3.0、NAFNet MIT、DualDn 仅限非商业用途）。"))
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
                Text(L10n.text("模型各自沿用上游许可（Ansel GPL-3.0、NAFNet MIT、DualDn 仅限非商业用途）。"))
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
                                        await EditorModel.clearEditedThumbnailCacheFilesAsync(at: dir)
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

                MacPinejayCacheSettingsCard(pinejay: runtime.pinejay)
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


    private var smartAssistantTab: some View {
        @Bindable var settings = agentSettings
        return ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                settingsCard {
                    VStack(alignment: .leading, spacing: 12) {
                        HStack {
                            Label(L10n.text("外部 Agent 接管（本地 IPC）"), systemImage: "bolt.shield")
                                .font(.headline)
                            Spacer()
                            Toggle("", isOn: $settings.ipcTakeoverEnabled)
                                .labelsHidden()
                                .toggleStyle(.switch)
                                .accessibilityIdentifier("settings.agent.ipcTakeoverToggle")
                        }
                        Text(L10n.text("默认开启，仅监听本机 0600 权限 Unix 域套接字（禁止 TCP）。首次接管前仍会弹窗确认，并支持随时“停止接管”。"))
                            .font(.callout)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }

                settingsCard {
                    VStack(alignment: .leading, spacing: 12) {
                        Label(L10n.text("暗房助手模型配置"), systemImage: "sparkles")
                            .font(.headline)

                        Picker(L10n.text("推理后端"), selection: Binding(
                            get: { settings.providerKind },
                            set: { next in
                                settings.switchProvider(next)
                                apiKeyInput = ""
                                apiKeyStatusText = nil
                            }
                        )) {
                            Text(L10n.text("本地离线 VLM（Ollama / LM Studio）")).tag(AgentVlmProviderKind.localVLM)
                            Text("OpenAI Compatible (BYOK)").tag(AgentVlmProviderKind.openAICompatible)
                            Text("Anthropic Claude (BYOK)").tag(AgentVlmProviderKind.anthropic)
                            Text("Google Gemini (BYOK)").tag(AgentVlmProviderKind.gemini)
                        }
                        .accessibilityIdentifier("settings.agent.providerPicker")

                        VStack(alignment: .leading, spacing: 6) {
                            Text(L10n.text("接口地址"))
                                .font(.caption.weight(.semibold))
                                .foregroundStyle(.secondary)
                            TextField("http://127.0.0.1:11434/v1", text: $settings.endpointURL)
                                .textFieldStyle(.roundedBorder)
                                .font(.system(size: 12, design: .monospaced))
                                .accessibilityIdentifier("settings.agent.endpointField")
                        }

                        VStack(alignment: .leading, spacing: 6) {
                            Text(L10n.text("模型名称"))
                                .font(.caption.weight(.semibold))
                                .foregroundStyle(.secondary)
                            TextField("qwen2.5vl:7b", text: $settings.model)
                                .textFieldStyle(.roundedBorder)
                                .font(.system(size: 12, design: .monospaced))
                                .accessibilityIdentifier("settings.agent.modelField")
                        }

                        Toggle(isOn: $settings.offlineOnly) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(L10n.text("仅允许本地离线回环地址"))
                                    .font(.callout)
                                Text(L10n.text("启用后将拦截一切非 127.0.0.1 / localhost / ::1 的外网请求。"))
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                            }
                        }
                        .toggleStyle(.switch)
                        .accessibilityIdentifier("settings.agent.offlineOnlyToggle")

                        if settings.providerKind.isCloud {
                            Divider()
                            VStack(alignment: .leading, spacing: 8) {
                                HStack {
                                    Text(L10n.text("API Key（仅保存在 macOS 钥匙串）"))
                                        .font(.caption.weight(.semibold))
                                        .foregroundStyle(.secondary)
                                    Spacer()
                                    Text(settings.hasAPIKey() ? L10n.text("已保存至钥匙串") : L10n.text("未配置"))
                                        .font(.caption2.weight(.medium))
                                        .foregroundStyle(settings.hasAPIKey() ? .green : .secondary)
                                }

                                HStack(spacing: 8) {
                                    SecureField(L10n.text("输入 API Key（不会写入明文配置或日志）"), text: $apiKeyInput)
                                        .textFieldStyle(.roundedBorder)
                                        .accessibilityIdentifier("settings.agent.apiKeyField")

                                    Button(L10n.text("存入钥匙串")) {
                                        do {
                                            try settings.saveAPIKey(apiKeyInput)
                                            apiKeyInput = ""
                                            apiKeyStatusText = L10n.text("已安全存入 macOS 钥匙串")
                                        } catch {
                                            apiKeyStatusText = error.localizedDescription
                                        }
                                    }
                                    .disabled(apiKeyInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                                    .accessibilityIdentifier("settings.agent.saveKeyButton")

                                    if settings.hasAPIKey() {
                                        Button(L10n.text("清除"), role: .destructive) {
                                            do {
                                                try settings.deleteAPIKey()
                                                apiKeyInput = ""
                                                apiKeyStatusText = L10n.text("已从钥匙串删除")
                                            } catch {
                                                apiKeyStatusText = error.localizedDescription
                                            }
                                        }
                                    }
                                }

                                if let apiKeyStatusText {
                                    Text(apiKeyStatusText)
                                        .font(.caption2)
                                        .foregroundStyle(.secondary)
                                }

                                HStack {
                                    Text(settings.cloudUploadConsentGranted
                                         ? L10n.text("云端预览上传已授权（仅传缩放 JPEG，绝不传原图）")
                                         : L10n.text("首次向云端模型发送预览前将弹窗请求明确授权"))
                                        .font(.caption)
                                        .foregroundStyle(.secondary)
                                    Spacer()
                                    if settings.cloudUploadConsentGranted {
                                        Button(L10n.text("撤销上传授权")) {
                                            settings.cloudUploadConsentGranted = false
                                        }
                                        .controlSize(.small)
                                    }
                                }
                            }
                        }
                    }
                }
                settingsCard {
                    MacAgentSkillSettingsSection(settings: settings)
                }
            }
            .padding(20)
        }
        .accessibilityIdentifier("settings.smartAssistantTab")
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
