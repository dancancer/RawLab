import Foundation
import RawLabKit

extension PinejayLibraryController {

    // MARK: - 老照片 AI 降噪批量重修接线与互斥协调

    func wireRedoOld() {
        redoOld.pathRegistry = pathRegistry
        redoOld.onActivityChanged = { [weak self] active in
            guard let self else { return }
            if active {
                self.renderUploader.yieldToForeground()
            } else {
                self.renderUploader.kick()
            }
            self.refreshSyncFooter()
        }
        redoOld.onRequestLogin = { [weak self] in
            guard let self else { return }
            self.redoOld.dismissSheet()
            self.source = .pinejay
        }
        redoOld.onPhotoUpdated = { [weak self] photoID, _, _ in
            guard let self else { return }
            self.detailCache.removeValue(forKey: photoID)
            self.syncRevision &+= 1
            self.refreshSyncFooter()
        }
        redoOld.conflictingTaskTitleProvider = { [weak self] in
            guard let self, self.albumExport.phase.isPausedOrActive else { return nil }
            return self.albumExport.target?.title ?? L10n.text("相册导出")
        }
        redoOld.onOpenConflictingTask = { [weak self] in
            self?.albumExport.reopenSheet()
        }
        albumExport.conflictingTaskTitleProvider = { [weak self] in
            guard let self, self.redoOld.phase.isPausedOrActive || self.redoOld.undoRunning else { return nil }
            return L10n.text("老照片重修")
        }
        albumExport.onOpenConflictingTask = { [weak self] in
            self?.redoOld.reopenSheet()
        }
    }

    func openRedoOld() {
        guard connection.isConnected else { return }
        redoOld.open()
    }

    func handleBatchJobsSessionLost() {
        albumExport.handleSessionLost()
        redoOld.handleSessionLost()
    }

    func handleBatchJobsReconnected(libraryID: String) {
        albumExport.handleReconnected(libraryID: libraryID)
        redoOld.handleReconnected(libraryID: libraryID)
    }
}
