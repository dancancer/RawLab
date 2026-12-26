import Foundation
import Observation
import RawLabKit

@MainActor
@Observable
final class PinejayImportState {
    enum Phase {
        case idle, scanning, review(PinejayImportPlan), uploading, done(Int, Int), failed(String)
    }

    private(set) var phase = Phase.idle
    var selected: [String: String] = [:]
    var showHint = false
    @ObservationIgnored private var task: Task<Void, Never>?

    func cancel() {
        task?.cancel()
        task = nil
        phase = .idle
        selected = [:]
        showHint = false
    }

    func scan(in controller: PinejayLibraryController) {
        guard let directory = controller.attachedModel?.editDirectory, controller.connection.isConnected else { return }
        cancel()
        let job = controller.importJob
        phase = .scanning
        task = Task {
            do {
                let plan = try await job.scan(database: directory.appendingPathComponent("edits.db"))
                try Task.checkCancellation()
                phase = .review(plan)
            } catch {
                if !Task.isCancelled { phase = .failed(error.localizedDescription) }
            }
        }
    }

    func confirm(in controller: PinejayLibraryController) {
        guard case .review(let plan) = phase else { return }
        let items = plan.selected(selected)
        guard !items.isEmpty else { return }
        let job = controller.importJob
        phase = .uploading
        task = Task {
            do {
                let count = try await job.upload(items)
                try Task.checkCancellation()
                // 不排整库渲染任务。下次打开取最新详情，由 enqueueIfOutdated 补成片。
                controller.detailCache.removeAll()
                phase = .done(count, items.count - count)
            } catch {
                if !Task.isCancelled { phase = .failed(error.localizedDescription) }
            }
        }
    }
}

extension PinejayLibraryController {
    var importJob: PinejayImport {
        PinejayImport(libraryID: connection.libraryID, client: client, syncStore: syncStore, cache: originalCache)
    }
}
