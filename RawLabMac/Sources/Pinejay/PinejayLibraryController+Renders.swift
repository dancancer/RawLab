import Foundation
import RawLabKit

extension PinejayLibraryController {

    // MARK: - 成品图传回松鸦

    func wireRenderUploader() {
        renderUploader.activeFingerprint = { [weak self] in self?.pathRegistry.currentActive()?.fingerprint }
        renderUploader.isDownloadingOriginal = { [weak self] in self?.downloading != nil }
        renderUploader.isAlbumExportActive = { [weak self] in
            (self?.albumExport.isBlockingRenderUploader ?? false) || (self?.redoOld.isBlockingRenderUploader ?? false)
        }
        renderUploader.onStateChanged = { [weak self] in self?.refreshSyncFooter() }
        renderUploader.onUploaded = { [weak self] photoID in
            // 详情里记着旧的成品图状态，下次打开重新取
            self?.detailCache.removeValue(forKey: photoID)
        }
        syncCoordinator.onSyncPassFinished = { [weak self] in
            self?.renderUploader.resume()
            Task { await self?.refreshTodoAlbum() }
        }
    }

    nonisolated func yieldRenderToForeground() {
        if Thread.isMainThread {
            MainActor.assumeIsolated {
                renderUploader.yieldToForeground()
                albumExport.yieldToForeground()
                redoOld.yieldToForeground()
            }
        } else {
            Task { @MainActor in
                self.renderUploader.yieldToForeground()
                self.albumExport.yieldToForeground()
                self.redoOld.yieldToForeground()
            }
        }
    }

    /// 编辑的状态优先；编辑都同步了，才轮到说成品图。
    func refreshSyncFooter() {
        var state = syncCoordinator.footerState()
        if state == .synced, connection.isConnected, !connection.libraryID.isEmpty {
            let remaining = renderUploader.remainingCount
            if let failure = renderUploader.failure {
                state = .failed(max(1, remaining), failure)
            } else if remaining > 0 {
                state = .sendingRenders(remaining)
            } else if let refusal = renderUploader.refusal {
                state = .renderRefused(refusal)
            }
        }
        if syncFooterState != state { syncFooterState = state }
    }
}
