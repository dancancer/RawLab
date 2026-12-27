import Foundation
import RawLabKit

struct PinejayOpenLink {
    let libraryID: String
    let ids: [Int]

    init?(_ url: URL) {
        guard let parts = URLComponents(url: url, resolvingAgainstBaseURL: false),
              parts.scheme?.lowercased() == "rawlab", parts.host == "pinejay",
              parts.user == nil, parts.password == nil, parts.port == nil,
              parts.percentEncodedPath == "/open", parts.fragment == nil,
              let query = parts.queryItems else { return nil }
        let libraries = query.filter { $0.name == "library" }
        let selections = query.filter { $0.name == "photos" }
        guard libraries.count == 1, let library = libraries.first?.value,
              library.utf8.count == 32, library.utf8.allSatisfy({ (48...57).contains($0) || (97...102).contains($0) }),
              selections.count == 1, let value = selections.first?.value else { return nil }
        let numbers = value.split(separator: ",", maxSplits: 500, omittingEmptySubsequences: false)
        guard (1...500).contains(numbers.count) else { return nil }
        var seen = Set<Int>(), ordered: [Int] = []
        for number in numbers {
            guard let id = Int(number), id > 0, String(id) == number else { return nil }
            if seen.insert(id).inserted { ordered.append(id) }
        }
        libraryID = library
        ids = ordered
    }
}

extension PinejayLibraryController {
    // 系统的打开队列在编辑器启动完成后才投递，忙时保留请求，等现有状态变化再重试。
    func handleLink(_ url: URL, in model: EditorModel, finished: @escaping (Bool) -> Void) {
        guard let link = PinejayOpenLink(url) else {
            model.error = L10n.text("松鸦链接无效，请重新选择照片。")
            finished(true)
            return
        }
        guard !connecting, !model.exporting, !model.importing, !model.isAgentTakeoverLocked,
              !model.geometryDraftDeparturePending else { finished(false); return }
        guard connection.isConnected, connection.libraryID == link.libraryID else {
            model.error = L10n.text("这些照片来自另一个松鸦，请先到设置里连接。")
            finished(true)
            return
        }
        Task {
            let details = await client.linkedDetails(link)
            guard connection.isConnected, connection.libraryID == link.libraryID else { finished(true); return }
            guard !model.exporting, !model.importing, !model.isAgentTakeoverLocked,
                  !model.geometryDraftDeparturePending, !connecting else { finished(false); return }
            let items = details.map { PinejayPhotoItem(id: $0.id, edited: !$0.edits.isEmpty, smallURL: $0.thumbnail) }
            guard !items.isEmpty else {
                linkedPhotos = []
                if category == .linked { showLinkedPhotos() }
                model.error = L10n.format("有 %@ 张照片打不开，请检查照片和所在文件夹。", String(link.ids.count))
                finished(true)
                return
            }
            model.prepareCollectionSource(onStay: { finished(true) }, onFailure: { finished(false) }) {
                guard self.connection.isConnected, self.connection.libraryID == link.libraryID else { finished(true); return }
                self.source = .pinejay
                self.linkedPhotos = items
                self.showLinkedPhotos()
                for detail in details { self.detailCache[detail.id] = detail }
                Task {
                    await self.openFirstAvailable(items, total: link.ids.count, in: model)
                    finished(true)
                }
            }
        }
    }

    private func openFirstAvailable(_ items: [PinejayPhotoItem], total: Int, in model: EditorModel) async {
        var failed = total - items.count
        for item in items {
            guard !model.exporting, !model.isAgentTakeoverLocked, connection.isConnected else { return }
            openPhoto(item, in: model)
            let token = activeOpenToken
            await activeOpenTask?.value
            guard token == activeOpenToken else { return }
            if openError == nil { break }
            failed += 1
            linkedPhotos.removeAll { $0.id == item.id }
            if category == .linked { showLinkedPhotos() }
        }
        if failed > 0 {
            openError = L10n.format("有 %@ 张照片打不开，请检查照片和所在文件夹。", String(failed))
        }
    }
}

extension PinejayClient {
    // 只向已连接的图库请求详情。分组限制并发，按链接顺序恢复结果。
    func linkedDetails(_ link: PinejayOpenLink) async -> [PinejayPhotoDetail] {
        var details: [Int: PinejayPhotoDetail] = [:]
        for start in stride(from: 0, to: link.ids.count, by: 8) {
            if Task.isCancelled { break }
            await withTaskGroup(of: PinejayPhotoDetail?.self) { group in
                for id in link.ids[start...].prefix(8) {
                    group.addTask {
                        guard let d = try? await self.fetchPhotoDetail(id: id, expectedLibraryID: link.libraryID),
                              d.id == id, d.available, !d.isVideo, d.preferredFile() != nil else { return nil }
                        return d
                    }
                }
                for await detail in group {
                    if let detail { details[detail.id] = detail }
                }
            }
        }
        return link.ids.compactMap { details[$0] }
    }
}
