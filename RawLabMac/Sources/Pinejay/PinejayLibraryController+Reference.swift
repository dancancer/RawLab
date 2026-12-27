import Foundation
import RawLabKit

extension PinejayLibraryController {
    func wireReferenceFinder() {
        referenceFinder.library = self
    }

    func clearActiveReferenceProtection() {
        Task { await originalCache.setActiveReference(libraryID: nil, cacheKey: nil) }
    }

    func handleUnrecognizedCacheEdit(
        active: RemotePathRegistry.Entry?,
        cache: PinejayOriginalCache
    ) {
        if let active {
            Task {
                await cache.markFallbackProtected(libraryID: active.libraryID, fingerprint: active.fingerprint)
            }
        }
        let diagErr = NSError(
            domain: "com.rawlab.mac.pinejay",
            code: 1001,
            userInfo: [NSLocalizedDescriptionKey: "Unrecognized edit notification path inside Pinejay cache directory"]
        )
        DiagnosticCenter.appErrorDiagnostics.record(
            diagErr,
            operation: .editPersistence,
            stage: "pinejay.unrecognizedEditPath"
        )
        DiagnosticCenter.recordBreadcrumb(
            level: .error,
            category: "pinejay",
            stage: "unrecognizedEditNotification",
            message: "Detected unregistered edit path inside Pinejay cache directory (not written back)"
        )
        Task { @MainActor [weak self] in
            self?.recordUnrecognizedEditNotification()
        }
    }
}
