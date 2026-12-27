import Foundation
import RawLabKit

extension BatchExportModel {
    /// 将松鸦缓存原图导出的指纹文件名成片重命名为真实原文件名（复用本地重名序号规则）。
    func applyRemoteOutputNames(to snapshot: MacBatchExportJob) -> MacBatchExportJob {
        var updated = snapshot
        for index in updated.items.indices {
            guard updated.items[index].status == .succeeded,
                  let currentOutput = updated.items[index].output else { continue }
            if let mapped = renameOutputIfNeeded(for: updated.items[index], currentOutput: currentOutput, job: updated) {
                updated.items[index].output = mapped
                updated.items[index].completedIdentity = try? OriginalFileIdentity(mapped)
            }
        }
        return updated
    }

    func finalizeRemoteOutputNames(_ work: inout MacBatchExportJob, onQuarantine: (Error) -> Void) {
        var changed = false
        for index in work.items.indices {
            guard work.items[index].status == .succeeded,
                  let currentOutput = work.items[index].output else { continue }
            if let mapped = renameOutputIfNeeded(for: work.items[index], currentOutput: currentOutput, job: work),
               mapped != currentOutput {
                work.items[index].output = mapped
                work.items[index].completedIdentity = try? OriginalFileIdentity(mapped)
                changed = true
            }
        }
        guard changed else { return }
        try? journal.save(work)
        if let quarantined = journal.consumeQuarantinedError() {
            onQuarantine(quarantined)
        }
    }

    private func renameOutputIfNeeded(
        for item: MacBatchExportItem,
        currentOutput: URL,
        job: MacBatchExportJob
    ) -> URL? {
        renameLock.lock()
        defer { renameLock.unlock() }
        if let existing = renamedOutputs[item.id] {
            return existing
        }
        let originalName = displayFileName(item.input)
        guard originalName != item.input.lastPathComponent else { return nil }
        let stem = URL(fileURLWithPath: originalName).deletingPathExtension().lastPathComponent
        let cleanStem = Self.safeRemoteOutputName(stem.isEmpty ? originalName : stem)
        let lookName = (job.mode == .perTargetFrozen ? item.frozen?.lookName : job.lookName) ?? ""
        let baseName = cleanStem + "-" + Self.safeRemoteOutputName(lookName)
        let suffix = currentOutput.pathExtension.isEmpty
            ? ((job.mode == .perTargetFrozen ? item.frozen?.outputFormat.suffix : nil) ?? job.format.suffix)
            : currentOutput.pathExtension
        let directory = currentOutput.deletingLastPathComponent()
        guard FileManager.default.fileExists(atPath: currentOutput.path) else { return nil }
        let target = MacBatchExportRunner.uniqueOutput(directory: directory, name: baseName, suffix: suffix)
        if target.standardizedFileURL == currentOutput.standardizedFileURL {
            renamedOutputs[item.id] = currentOutput
            return currentOutput
        }
        do {
            try FileManager.default.moveItem(at: currentOutput, to: target)
            renamedOutputs[item.id] = target
            return target
        } catch {
            return nil
        }
    }

    private static func safeRemoteOutputName(_ name: String) -> String {
        String(name.components(separatedBy: CharacterSet(charactersIn: "/\\:\n\r")).joined(separator: "-").prefix(80))
    }
}
