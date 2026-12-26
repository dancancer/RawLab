import Foundation
import RawLabKit

/// 刚移出待修的一张，留着给“撤回”用。
struct PinejayTodoUndo: Equatable, Sendable {
    let albumID: Int
    let item: PinejayPhotoItem
    /// 原来排在它后面的那张；空表示它是最后一张。
    let nextID: Int?
    let index: Int
}

/// 待修清单的界面状态。
struct PinejayTodoState: Equatable {
    /// 松鸦里指定的待修相册；没指定就是空，侧栏不显示。
    var album: PinejayAlbum?
    var undo: PinejayTodoUndo?
    var message: String?
    var working = false
    /// 从待修里打开过、还没移出的照片。
    var opened: Set<Int> = []
}

extension PinejayLibraryController {

    // MARK: - 待修清单

    /// 画布上的照片是从待修里打开的，可以点“完成并下一张”。
    func isTodoPhoto(_ photo: ActivePinejayPhoto?) -> Bool {
        guard let photo, todo.album != nil, photo.libraryID == connection.libraryID else { return false }
        return todo.opened.contains(photo.photoID)
    }

    /// 画布上要不要放待修操作条：能点完成，或者有撤回、出错说明要给用户看。
    func showsTodoBar(in model: EditorModel) -> Bool {
        guard todo.album != nil, model.activeRemotePhoto != nil else { return false }
        return isTodoPhoto(model.activeRemotePhoto) || (category == .todo && (todo.undo != nil || todo.message != nil))
    }

    func canFinishTodoPhoto(in model: EditorModel) -> Bool {
        isTodoPhoto(model.activeRemotePhoto) && !todo.working && downloading == nil
            && !model.exporting && !model.isAgentTakeoverLocked && model.geometryDraft == nil
    }

    /// 从松鸦取待修相册和张数。取不到时保持原样。
    func refreshTodoAlbum() async {
        let lib = connection.libraryID
        guard connection.isConnected else { return }
        do {
            let info = try await client.fetchLibraryInfo(expectedLibraryID: lib)
            var album: PinejayAlbum?
            if let id = info.todoAlbumID { album = try await client.fetchAlbum(id: id, expectedLibraryID: lib) }
            guard connection.libraryID == lib, !todo.working, todo.album != album else { return }
            guard todo.album?.id != album?.id else {
                todo.album = album
                return
            }
            todo = PinejayTodoState(album: album)
            if category == .todo { await loadCategory(album == nil ? .folders : .todo) }
        } catch {}
    }

    /// 完成这一张：编辑存进队列以后，把它移出待修，打开下一张。
    func finishTodoPhoto(in model: EditorModel) async {
        guard canFinishTodoPhoto(in: model), let album = todo.album, let active = model.activeRemotePhoto else { return }
        let openToken = activeOpenToken
        todo.working = true
        defer { todo.working = false }
        todo.message = nil
        guard await isEditSafelyQueued(active, in: model) else {
            todo.message = L10n.text("修改还没有保存好，这张先留在待修里。")
            return
        }
        if category != .todo {
            await loadCategory(.todo)
            if let photosError {
                todo.message = Self.notRemovedMessage(active.fileName, photosError)
                return
            }
        }
        // 要知道它后面是哪张：下一张和撤回的位置都靠它
        while nextCursor != nil, photos.last?.id == active.photoID || !photos.contains(where: { $0.id == active.photoID }) {
            let count = photos.count
            await loadNextPage()
            guard photos.count > count else { break }
        }
        guard category == .todo, connection.libraryID == active.libraryID else { return }

        let index = photos.firstIndex { $0.id == active.photoID }
        let following = index.map { photos.suffix(from: $0 + 1) } ?? []
        let next = following.first(where: \.available) ?? photos.first { $0.available && $0.id != active.photoID }
        let removed = PinejayTodoUndo(
            albumID: album.id, item: index.map { photos[$0] } ?? PinejayPhotoItem(id: active.photoID),
            nextID: following.first?.id, index: index ?? 0
        )
        if let index { photos.remove(at: index) }
        adjustTodoCount(by: -1)
        todo.opened.remove(active.photoID)
        todo.undo = nil
        // 确认保存的工夫用户点开了别的照片，就不自动翻了
        if let next, activeOpenToken == openToken { openPhoto(next, in: model) }

        do {
            let updated = try await client.removePhoto(active.photoID, fromAlbum: album.id, expectedLibraryID: active.libraryID)
            guard connection.libraryID == active.libraryID else { return }
            acceptTodoAlbum(updated)
            todo.undo = removed
        } catch {
            guard connection.libraryID == active.libraryID else { return }
            putBack(removed)
            adjustTodoCount(by: 1)
            todo.message = Self.notRemovedMessage(active.fileName, error.localizedDescription)
        }
    }

    /// 撤回刚才那次移出，照片回到待修里原来的位置。
    func undoTodoRemoval() async {
        guard let undo = todo.undo, undo.albumID == todo.album?.id, !todo.working, connection.isConnected else { return }
        let lib = connection.libraryID
        todo.working = true
        defer { todo.working = false }
        todo.message = nil
        do {
            let updated = try await client.addPhoto(undo.item.id, toAlbum: undo.albumID, expectedLibraryID: lib)
            guard connection.libraryID == lib else { return }
            todo.undo = nil
            acceptTodoAlbum(updated)
        } catch {
            guard connection.libraryID == lib else { return }
            todo.message = L10n.format("没能撤回：%@", error.localizedDescription)
            return
        }
        var restored = true
        if let nextID = undo.nextID {
            do {
                try await client.movePhoto(undo.item.id, before: nextID, inAlbum: undo.albumID, expectedLibraryID: lib)
            } catch {
                restored = false
            }
        }
        guard connection.libraryID == lib else { return }
        if !restored { todo.message = L10n.text("照片已经放回待修，但没能回到原来的位置。") }
        putBack(undo)
        // 松鸦重排了顺序，手上的翻页标记已经失效；没能回原位时本机的顺序也不对了
        if category == .todo, !restored || nextCursor != nil { await loadCategory(.todo) }
    }

    // MARK: - 内部

    private static func notRemovedMessage(_ fileName: String, _ reason: String) -> String {
        L10n.format("“%@”没能移出待修，还留在清单里：%@", fileName, reason)
    }

    private func putBack(_ removed: PinejayTodoUndo) {
        todo.opened.insert(removed.item.id)
        guard category == .todo, !photos.contains(where: { $0.id == removed.item.id }) else { return }
        let index = removed.nextID.flatMap { next in photos.firstIndex { $0.id == next } } ?? min(removed.index, photos.count)
        photos.insert(removed.item, at: index)
    }

    private func adjustTodoCount(by delta: Int) {
        guard var album = todo.album else { return }
        album.photos = max(0, album.photos + delta)
        acceptTodoAlbum(album)
    }

    private func acceptTodoAlbum(_ album: PinejayAlbum) {
        todo.album = album
        if category == .todo { totalPhotos = album.photos }
    }

    /// 画布上的修改已经写进编辑库，也进了待发队列（或者早就同步好了）。
    private func isEditSafelyQueued(_ photo: ActivePinejayPhoto, in model: EditorModel) async -> Bool {
        guard ParameterValueField.resolvePendingInputs() else { return false }
        if model.scheduler.interacting { model.setInteracting(false) }
        guard model.saveEdits(), let store = model.editStore, store.flushPendingCommits(), let url = model.file else { return false }
        let lib = photo.libraryID, fp = photo.fingerprint
        if syncStore.isReadOnly(libraryID: lib, fingerprint: fp) { return true }
        guard let record = try? store.readState(for: url) else { return false }
        // 存盘的通知可能还在排队，等它进队列
        for _ in 0..<20 where !isQueued(record, libraryID: lib, fingerprint: fp) {
            try? await Task.sleep(nanoseconds: 25_000_000)
        }
        if !isQueued(record, libraryID: lib, fingerprint: fp) {
            syncCoordinator.enqueueLocalChange(
                libraryID: lib, fingerprint: fp, state: record.state, isEdited: Self.countsAsEdit(record),
                lookDisplayName: resolveLookDisplayName(for: record.state), photoID: photo.photoID
            )
        }
        return isQueued(record, libraryID: lib, fingerprint: fp) && syncStore.persistenceErrorMessage(for: lib) == nil
    }

    /// 同步时也用这条规则决定是发编辑还是发“没有编辑”。
    private static func countsAsEdit(_ record: MacPhotoEditRecord) -> Bool {
        MacEditPersistence.editedRevision(
            for: record.state, atPath: record.identity.path, analogAvailable: MacEditPersistence.analogAvailable
        ) != nil
    }

    private func isQueued(_ record: MacPhotoEditRecord, libraryID: String, fingerprint: String) -> Bool {
        let stored = syncStore.localSnapshotForReopen(libraryID: libraryID, fingerprint: fingerprint)
        guard let json = stored?.stateJSON else { return !Self.countsAsEdit(record) }
        guard case .decoded(let queued) = PinejayEditCodec.decodeStateJSON(json, unknownSlicesJSON: stored?.unknownSlicesJSON) else {
            return false
        }
        // 编辑库读出来时会修正旧的 X3F 参数，队列里的也按同样的规则修正再比
        return MacPhotoEditRecord(identity: record.identity, state: queued).repairingLegacyNormalX3f().record.state
            .map { queued in record.state?.hasSameAdjustments(as: queued) == true } ?? false
    }
}
