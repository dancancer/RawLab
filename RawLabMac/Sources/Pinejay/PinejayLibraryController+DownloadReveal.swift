import Foundation

extension PinejayLibraryController {
    /// 已经等过 0.4 秒还没下完的那次下载；三处提示（缩略图、底部状态行、画布细线）只看它。
    /// `downloading` 本身照旧立刻置位，成品图上传靠它让路。
    var visibleDownload: PinejayDownloadProgress? {
        guard downloadRevealed, let downloading, downloading.photoID == downloadRevealedPhotoID else { return nil }
        return downloading
    }

    /// 每换一张（或者开始、结束）都重新计时；同一张的进度刷新不打断计时。
    func downloadingDidChange(from old: PinejayDownloadProgress?) {
        guard downloading?.photoID != old?.photoID || (downloading == nil) != (old == nil) else { return }
        downloadRevealTask?.cancel()
        downloadRevealTask = nil
        if downloadRevealed { downloadRevealed = false }
        downloadRevealedPhotoID = nil
        guard let photoID = downloading?.photoID else { return }
        let delay = downloadRevealDelayNanoseconds
        downloadRevealTask = Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: delay)
            guard let self, !Task.isCancelled, self.downloading?.photoID == photoID else { return }
            self.downloadRevealedPhotoID = photoID
            self.downloadRevealed = true
        }
    }
}
