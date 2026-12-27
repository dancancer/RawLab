import Foundation
import RawLabKit

extension PinejayLibraryController {

    // MARK: - 按松鸦相册/旅行批量导出成片

    func wireAlbumExport() {
        albumExport.onExportActivityChanged = { [weak self] active in
            guard let self else { return }
            if active {
                self.renderUploader.yieldToForeground()
            } else {
                self.renderUploader.kick()
            }
            self.refreshSyncFooter()
        }
        albumExport.onRequestLogin = { [weak self] in
            guard let self else { return }
            self.albumExport.dismissSheet()
            self.source = .pinejay
        }
    }

    /// 当前正在浏览的可导出目标（相册、待修或旅行）；文件夹/星标/外链暂不支持整本导出。
    var currentExportableTarget: PinejayAlbumExportTarget? {
        switch category {
        case .albums:
            guard let album = activeAlbum else { return nil }
            return .album(id: album.id, title: album.title, totalHint: album.photos, isTodo: false, isAuto: album.isAuto)
        case .todo:
            guard let album = todo.album else { return nil }
            return .album(id: album.id, title: album.title, totalHint: album.photos, isTodo: true, isAuto: album.isAuto)
        case .trips:
            guard let trip = activeTrip else { return nil }
            return .trip(title: trip.title, from: trip.from, to: trip.to, totalHint: trip.photos)
        case .folders, .starred, .linked:
            return nil
        }
    }

    func openAlbumExport(for album: PinejayAlbum, isTodo: Bool = false) {
        guard connection.isConnected else { return }
        albumExport.open(for: .album(id: album.id, title: album.title, totalHint: album.photos, isTodo: isTodo, isAuto: album.isAuto))
    }

    func openAlbumExport(for trip: PinejayTrip) {
        guard connection.isConnected else { return }
        albumExport.open(for: .trip(title: trip.title, from: trip.from, to: trip.to, totalHint: trip.photos))
    }

    func openCurrentTargetExport() {
        guard connection.isConnected, let target = currentExportableTarget else { return }
        albumExport.open(for: target)
    }
}
