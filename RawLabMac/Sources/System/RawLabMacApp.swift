import RawLabKit
import RawLabNative
import SwiftUI
import AppKit
import Combine

@main
struct RawLabMacApp: App {
    @NSApplicationDelegateAdaptor(RawLabMacDelegate.self) private var appDelegate
    @AppStorage(L10n.preferenceKey) private var languagePreference = AppLanguage.system.rawValue
    @AppStorage(InspectorExpansionMode.preferenceKey) private var inspectorExpansionModeRaw = InspectorExpansionMode.exclusive.rawValue
    @AppStorage(MacGPUModePreference.preferenceKey) private var gpuModePreferenceRaw = MacGPUModePreference.auto.rawValue
    @StateObject private var runtime = MacUpdateRuntime()
    @StateObject private var viewCommands = MacViewCommandState()
    @State private var settingsTab: MacSettingsTab = .general
    @Environment(\.openWindow) private var openWindow
    init() {
        RawLabNativeBootstrap.registerAll()
        MacPhotoPreviewPlan.analogAvailable = AnalogBridge.isAvailable
        MacEditPersistence.analogAvailable = AnalogBridge.isAvailable
        SystemMenuLanguage.apply(UserDefaults.standard.string(forKey: L10n.preferenceKey))
        MacBatchExportEnvironment.defaultX3fMode = RenderEngine.x3fDefaultMode(for:)
        let args = CommandLine.arguments
        if args.count == 4 && args[1] == "--smoke" {
            do {
                let input = URL(fileURLWithPath: args[2]), output = URL(fileURLWithPath: args[3])
                try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
                let engine = try RenderEngine()
                guard let film = Film.bundled().first(where: { $0.name == "PROVIA" }) else {
                    throw RenderError.failed("PROVIA resource missing")
                }
                var sceneSettings = Adjustments()
                sceneSettings.exposureMode = .scene
                let neutral = try engine.render(input, settings: sceneSettings, lut: nil, edge: 1200)!
                let rendered = try engine.render(input, settings: sceneSettings, lut: film.url, edge: 1200)!
                var matchedSettings = Adjustments()
                matchedSettings.exposureMode = .preview
                let matched = try engine.render(input, settings: matchedSettings, lut: film.url, edge: 1200)!
                let restored = try engine.render(input, settings: sceneSettings, lut: film.url, edge: 1200)!
                guard (restored.image.dataProvider!.data! as Data) == (rendered.image.dataProvider!.data! as Data),
                      restored.baselineEV == rendered.baselineEV,
                      abs(matched.baselineEV-rendered.baselineEV) > 0.01 else {
                    throw RenderError.failed("Exposure mode cache isolation failed")
                }
                _ = try engine.render(input, settings: sceneSettings, lut: nil, edge: nil, output: output.appendingPathComponent("neutral.jpg"))
                _ = try engine.render(input, settings: sceneSettings, lut: film.url, edge: nil, output: output.appendingPathComponent("PROVIA.png"))
                _ = try engine.render(input, settings: sceneSettings, lut: film.url, edge: nil, output: output.appendingPathComponent("PROVIA.jpg"))
                guard (neutral.image.dataProvider!.data! as Data) != (rendered.image.dataProvider!.data! as Data), rendered.image.width > 0 else {
                    throw RenderError.failed("Film transform produced no change")
                }
                let png = try Data(contentsOf: output.appendingPathComponent("PROVIA.png"))
                guard png.count > 24, png[24] == 16 else { throw RenderError.failed("Not a sixteen-bit PNG") }
                let report: [String: Any] = ["input": input.path, "width": rendered.image.width,
                    "height": rendered.image.height, "film": film.name, "filmCount": Film.bundled().count,
                    "baselineEV": rendered.baselineEV, "metadataEV": rendered.metadataEV,
                    "previewMatchEV": matched.baselineEV, "exposureMode": sceneSettings.exposureMode.rawValue,
                    "highlights": rendered.highlights.map { $0 as Any } ?? NSNull(),
                    "shadows": rendered.shadows.map { $0 as Any } ?? NSNull(), "pngBits": png[24]]
                try JSONSerialization.data(withJSONObject: report, options: [.prettyPrinted,.sortedKeys])
                    .write(to: output.appendingPathComponent("result.json"))
                print("PASS: \(input.lastPathComponent) -> \(output.path)")
                exit(0)
            } catch { fputs("FAIL: \(error.localizedDescription)\n", stderr); exit(1) }
        }
        #if RAWLAB_RUM
        UsageRUM.configure()
        #endif
        NSApplication.shared.appearance = NSAppearance(named: .darkAqua)
        NSApplication.shared.setActivationPolicy(.regular)
    }
    var body: some Scene {
        let _ = bindSystemOpenWindow()
        Window("RawLab Mac", id: "editor") {
            Group {
                if let model = runtime.model, let updates = runtime.controller {
                    ZStack {
                        VStack(spacing: 0) {
                            UpdateAvailabilityBanner(updates: updates) { showUpdateWindow("update-prompt") }
                            EditorView(model: model, viewCommands: viewCommands, pinejay: runtime.pinejay)
                                .disabled(updates.blocksEditing)
                                .onChange(of: runtime.pinejay.connecting) { _, busy in if !busy { retrySystemOpen() } }
                                .onChange(of: model.isAgentTakeoverLocked) { _, busy in if !busy { retrySystemOpen() } }
                                .onChange(of: model.exporting, initial: true) { _, exporting in if !exporting { retrySystemOpen() } }
                                .onChange(of: model.importing, initial: true) { _, importing in if !importing { retrySystemOpen() } }
                                .onChange(of: model.geometryDraftDeparturePending, initial: true) { _, pending in if !pending { retrySystemOpen() } }
                                .onChange(of: model.saveError, initial: true) { _, saveError in if saveError == nil { retrySystemOpen() } }
                        }
                        if updates.blocksEditing {
                            Color.black.opacity(0.45)
                            VStack(spacing: 12) {
                                Text(L10n.text("正在处理更新，编辑暂不可用。"))
                                    .font(.headline)
                                    .multilineTextAlignment(.center)
                                Button(L10n.text("软件更新")) { showUpdateWindow("software-update") }
                                    .buttonStyle(.borderedProminent)
                                    .tint(.yellow)
                            }
                            .padding(22)
                            .frame(maxWidth: 420)
                            .background(Color(nsColor: .windowBackgroundColor), in: RoundedRectangle(cornerRadius: 8))
                            .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(Color(nsColor: .separatorColor), lineWidth: 1) }
                            .padding(24)
                            .accessibilityIdentifier("updates.lock")
                        }
                    }
                } else if let error = runtime.startupError {
                    VStack(alignment: .leading, spacing: 16) {
                        Text(L10n.text(error == "other_instance" ? "请先退出其他 RawLab 实例" : "更新恢复需要处理，编辑暂未开放")).font(.headline)
                        if let updates = runtime.controller { SoftwareUpdateView(updates: updates) }
                        else { Text(L10n.text("请保留现有应用和数据，处理问题后重新启动。")) }
                    }.padding(24).preferredColorScheme(.dark)
                } else { ProgressView(L10n.text("正在检查启动状态…")) }
            }.task {
                await runtime.start(delegate: appDelegate)
                if runtime.model != nil {
                    UsageAnalytics.shared.beginSession()
                    DiagnosticCenter.shared.beginSession()
                }
            }
                .onChange(of: runtime.model != nil, initial: true) { _, ready in
                    if ready { appDelegate.openPhotos = handleSystemOpen }
                }
                .onChange(of: installationActive) { _, active in if !active { retrySystemOpen() } }
                .onReceive(NotificationCenter.default.publisher(for: NSApplication.willTerminateNotification)) { _ in
                    runtime.model?.stopAgentIpcServer()
                    UsageAnalytics.shared.endSession()
                }
                .onChange(of: languagePreference) { _, preference in SystemMenuLanguage.apply(preference) }
                .onChange(of: inspectorExpansionModeRaw) { _, raw in
                    runtime.model?.setInspectorExpansionMode(InspectorExpansionMode.parse(raw), persist: false)
                }
                .onChange(of: gpuModePreferenceRaw) { _, raw in
                    runtime.model?.setGPUModePreference(MacGPUModePreference.parse(raw), persist: false)
                }
                .environment(\.locale, selectedLocale)
                .preferredColorScheme(.dark)
        }.defaultSize(width: 1320, height: 850)
            .commands {
                if let model = runtime.model, !installationActive {
                    FileMenuCommands(
                        model: model,
                        openBatchSelection: { openWindow(id: "batch-selection") },
                        openBatchExport: { openWindow(id: "batch-export") }
                    )
                    AdjustmentCommands(model: model, commands: viewCommands)
                    ViewCommands(model: model, commands: viewCommands)
                } else {
                    CommandGroup(replacing: .newItem) {}
                }
                MacAppMenuCommands(
                    hasUpdateController: runtime.controller != nil,
                    openAbout: { openWindow(id: "about") },
                    openDiagnosticsSettings: { settingsTab = .privacyAndUpdates },
                    openSoftwareUpdate: { showUpdateWindow("software-update") },
                    checkForUpdates: {
                        showUpdateWindow("update-prompt")
                        runtime.controller?.check(manual: true)
                    }
                )
            }
        Settings {
            MacSettingsView(
                runtime: runtime,
                viewCommands: viewCommands,
                selectedTab: $settingsTab,
                openSoftwareUpdateWindow: { showUpdateWindow("software-update") },
                checkForUpdates: {
                    showUpdateWindow("update-prompt")
                    runtime.controller?.check(manual: true)
                }
            )
            .environment(\.locale, selectedLocale)
            .preferredColorScheme(.dark)
        }
        Window(L10n.text("关于 RawLab"), id: "about") {
            AboutView(currentVersion: Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "unknown")
                .environment(\.locale, selectedLocale)
                .preferredColorScheme(.dark)
        }
            .windowResizability(.contentSize)
        Window(L10n.text("软件更新"), id: "software-update") {
            if let updates = runtime.controller { SoftwareUpdateView(updates: updates).environment(\.locale, selectedLocale).preferredColorScheme(.dark) }
        }.defaultSize(width: 560, height: 600)
        Window(L10n.text("RawLab 更新"), id: "update-prompt") {
            if let updates = runtime.controller { SoftwareUpdateView(updates: updates, settings: false).environment(\.locale, selectedLocale).preferredColorScheme(.dark) }
        }.defaultSize(width: 560, height: 520)
        Window(L10n.text("批量编辑"), id: "batch-selection") {
            if let model = runtime.model { BatchSelectionView(model: model).disabled(installationActive).environment(\.locale, selectedLocale) }
        }.defaultSize(width: 1040, height: 720)
        Window(L10n.text("批量导出"), id: "batch-export") {
            if let model = runtime.model { BatchExportWindow(model:model).disabled(installationActive).environment(\.locale, selectedLocale) }
        }.defaultSize(width: 1040, height: 720)
    }

    private var installationActive: Bool { runtime.controller?.blocksEditing ?? false }

    private func bindSystemOpenWindow() {
        appDelegate.openEditorWindow = { openWindow(id: "editor") }
    }

    private func retrySystemOpen() {
        DispatchQueue.main.async { appDelegate.retryOpenPhotos() }
    }

    private func handleSystemOpen(_ urls: [URL], finished: @escaping (Bool) -> Void) {
        guard let model = runtime.model, !installationActive, !model.exporting, !model.importing,
              !model.geometryDraftDeparturePending else { finished(false); return }
        if urls.count == 1, let url = urls.first, url.scheme?.lowercased() == "rawlab" {
            openWindow(id: "editor")
            runtime.pinejay.handleLink(url, in: model, finished: finished)
            return
        }
        let photos = DirectoryContents.photoURLs(from: urls)
        guard let first = photos.first else { model.error = L10n.text("不是支持的图像文件"); finished(true); return }
        openWindow(id: "editor")
        if photos.count == 1 { ParameterValueField.cancelPendingInputs() }
        model.prepareCollectionSource(onStay: { finished(true) }, onFailure: { finished(false) }) {
            if photos.count == 1 { model.open(first) }
            else {
                model.addCollectionPhotos(photos, selectExisting: true)
                openWindow(id: "batch-selection")
            }
            finished(true)
        }
    }

    private func showUpdateWindow(_ id: String) {
        ParameterValueField.preserveInputsForUpdateNavigation()
        openWindow(id: id)
    }

    private var selectedLocale: Locale {
        Locale(identifier: AppLanguage.resolve(preference: languagePreference, preferredLanguages: Locale.preferredLanguages).rawValue)
    }
}

private struct MacAppMenuCommands: Commands {
    @Environment(\.openSettings) private var openSettings
    let hasUpdateController: Bool
    let openAbout: () -> Void
    let openDiagnosticsSettings: () -> Void
    let openSoftwareUpdate: () -> Void
    let checkForUpdates: () -> Void

    var body: some Commands {
        CommandGroup(replacing: .appSettings) {
            SettingsLink {
                Text(L10n.text("设置…"))
            }
            .keyboardShortcut(",", modifiers: .command)
            Button(L10n.text("软件更新…"), action: openSoftwareUpdate)
                .disabled(!hasUpdateController)
        }
        CommandGroup(replacing: .appInfo) {
            Button(L10n.text("关于 RawLab…"), action: openAbout)
            Button(L10n.text("故障诊断…")) {
                openDiagnosticsSettings()
                openSettings()
            }
            Button(L10n.text("检查更新…"), action: checkForUpdates)
                .disabled(!hasUpdateController)
        }
    }
}

// 系统自带的菜单项（编辑、窗口、服务、退出、关闭等）按本应用的 AppleLanguages 选语言，
// 只改 RawLab.language 时菜单栏会中英混排。界面语言选定后同步写入，跟随系统时只撤掉
// 自己写过的值，不动用户在"系统设置"里为本应用选的语言。启动时最先执行；运行中切换
// 语言，系统菜单在下次启动时跟上
enum SystemMenuLanguage {
    static let managedKey = "RawLab.appleLanguagesManaged"

    static func apply(_ preference: String?, defaults: UserDefaults = .standard) {
        if let language = AppLanguage(rawValue: preference ?? ""), language != .system {
            defaults.set([language.rawValue], forKey: "AppleLanguages")
            defaults.set(true, forKey: managedKey)
        } else if defaults.bool(forKey: managedKey) {
            defaults.removeObject(forKey: "AppleLanguages")
            defaults.removeObject(forKey: managedKey)
        }
    }
}

private struct UpdateAvailabilityBanner: View {
    @ObservedObject var updates: DesktopUpdateController
    var open: () -> Void
    var body: some View {
        if updates.state.phase == .available, let version = updates.state.release?.version {
            VStack(spacing: 0) {
                HStack(spacing: 10) {
                    Image(systemName: "arrow.down.circle.fill")
                        .foregroundStyle(.yellow)
                    Text(L10n.format("RawLab %@ 已发布", version))
                        .font(.callout.weight(.medium))
                    Spacer()
                    Button(L10n.text("查看更新"), action: open)
                        .buttonStyle(.borderedProminent)
                        .tint(.yellow)
                        .controlSize(.small)
                }
                .padding(.horizontal, 12)
                .padding(.vertical, 8)
                .background(Color(nsColor: .windowBackgroundColor))
                Divider()
            }
            .preferredColorScheme(.dark)
        }
    }
}
