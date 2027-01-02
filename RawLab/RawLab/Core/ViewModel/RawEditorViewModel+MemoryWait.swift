import Foundation

/// 打开一张大照片时，上一张刚放掉的内存可能还没被系统收回，核心会拒绝解码。画面这时停在相机预览上，等内存回来自己更新。
extension RawEditorViewModel {
    /// 由 `renderStateLock` 保护。
    struct MemoryWait {
        var paused = false
        var stoppedPreview = false
    }

    /// 在渲染队列上调用。拖动中的画面不等，也会让正在等的那一张停下。
    func waitingForMemory<T>(_ url: URL, _ renderID: UUID, _ quality: PreviewQuality, _ render: () throws -> T) throws -> T {
        guard quality == .final else { return try render() }
        return try processor.developOnceMemoryIsBack(url, cancelled: { self.stopsWaiting(renderID) }, render)
    }

    private func stopsWaiting(_ renderID: UUID) -> Bool {
        renderStateLock.withLock {
            guard latestRenderID == renderID else { return true }
            guard memoryWait.paused else { return false }
            // 换掉编号，这次渲染就此作废，不算失败；界面仍显示正在更新，回来以后重新开始。
            latestRenderID = UUID()
            memoryWait.stoppedPreview = true
            return true
        }
    }

    /// 应用在后台时不等内存，回来以后接着更新画面。
    func pauseMemoryWait(_ paused: Bool) {
        let resumes = renderStateLock.withLock {
            memoryWait.paused = paused
            return !paused && memoryWait.stoppedPreview
        }
        guard resumes else { return }
        lastPreviewRequest = nil  // 停下的那一帧不会再出来，不能算“正在算”
        updatePreview(settings: currentPreviewSettings, isolatedMaskLayerID: currentPreviewIsolatedMaskLayerID)
    }
}
