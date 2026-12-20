import RawLabKit
import RawLabNative
import SwiftUI

@main
struct RawLabApp: App {
    @AppStorage(L10n.preferenceKey) private var languagePreference = AppLanguage.system.rawValue

    init() {
        RawLabNativeBootstrap.registerAll()
        IOSPhotoPreviewPlan.analogAvailable = AnalogBridge.isAvailable
        let staleImportEntries = (try? FileManager.default.contentsOfDirectory(
            at: PhotoImportFile.directory, includingPropertiesForKeys: nil)) ?? []
        (try? BatchJournalStore.appStore())?.removeOrphanedJobDirectories()
        let batchExportRoot = BatchFileOutputStore.root()
        let batchJournalRoot = BatchArtifactRetention.defaultJournalRoot
        let editsDirectory = EditPersistence.defaultDirectory
        DispatchQueue.global(qos: .utility).async {
            for entry in staleImportEntries { try? FileManager.default.removeItem(at: entry) }
            _ = BatchArtifactRetention.reclaim(exportsRoot: batchExportRoot,
                                               journalRoot: batchJournalRoot)
            _ = EditPersistence.removeStaleAtomicTempFiles(in: editsDirectory)
        }
        BatchExportJob.defaultX3fModeProvider = { try Sony2FujiProcessor().x3fDefaultMode(for: $0) }
        IOSCameraController.exportedContentIdentifiersProvider = {
            ExportEvidenceStore.shared.exportedContentIdentifiers()
        }
    }

    var body: some Scene {
        WindowGroup {
            ContentView().environment(\.locale, Locale(identifier: AppLanguage.resolve(
                preference: languagePreference, preferredLanguages: Locale.preferredLanguages).rawValue))
                .task {
                    DiagnosticCenter.shared.beginSession()
#if RAWLAB_RUM
                    if RawLabRUM.start() { return }
#endif
                    UsageAnalytics.shared.beginSession()
                }
                .onReceive(NotificationCenter.default.publisher(for: UIApplication.didReceiveMemoryWarningNotification)) { _ in
                    AnalogBridge.trimMemory()
                    DiagnosticCenter.recordBreadcrumb(
                        level: .warn,
                        category: "memory",
                        stage: "memoryWarning",
                        message: "Received iOS memory warning"
                    )
                }
        }
    }
}
