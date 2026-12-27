import Foundation
import RawLabKit

/// 第三步第二件事：待修清单（Groups 38–42）。
enum PinejayTodoTests {
    @MainActor
    static func runAll(root: URL) async throws {
        try await testListAppearsOnlyWhenAssigned(root: root)
        print("PASS: 38. 待修只在松鸦指定以后出现，张数对；只有从待修里打开的照片才有完成按钮")
        try await testFinishQueuesEditThenRemovesAndOpensNext(root: root)
        print("PASS: 39. 完成并下一张：编辑先进队列，再移出，再打开下一张；自动保存和同步成功都不会移出")
        try await testFailedRemovalPutsPhotoBack(root: root)
        print("PASS: 40. 移出失败：照片放回原位并说明，再点一次能成")
        try await testUndoRestoresOriginalPosition(root: root)
        print("PASS: 41. 撤回：中间、末尾、翻页处的照片都回到原来的位置；回不去时说明")
        try await testUnsavedEditKeepsPhotoInList(root: root)
        print("PASS: 42. 编辑存不进队列时不移出")
    }

    private static let albumID = 7

    @MainActor
    private static func setUp(_ name: String, count: Int, root: URL) async throws -> (FakePinejay, PinejayRenderTests.Device) {
        let fake = FakePinejay(host: "pinejay-\(name).test", libraryID: "lib-\(name)", root: root)
        for id in 1...count { try fake.addPhoto(id, bytes: try PinejayRenderTests.photo(UInt8(id % 200 + 20))) }
        fake.write { $0.albums[albumID] = Array(1...count); $0.todoAlbumID = albumID }
        let mac = try PinejayRenderTests.device(fake, root, spy: .init())
        await mac.controller.syncCoordinator.syncNow()
        try await PinejayRenderTests.eventually("待修张数") { mac.controller.todo.album?.photos == count }
        return (fake, mac)
    }

    @MainActor
    private static func openFromList(_ id: Int, _ mac: PinejayRenderTests.Device) async throws {
        try await mac.open(mac.controller.photos.first { $0.id == id }!)
    }

    private static func albumRequests(_ fake: FakePinejay) -> [String] {
        fake.read(\.requests).filter { $0.hasPrefix("POST /albums") }
    }

    // MARK: - 38

    @MainActor
    static func testListAppearsOnlyWhenAssigned(root: URL) async throws {
        let (fake, mac) = try await setUp("todo38", count: 3, root: root)
        defer { fake.close() }
        let c = mac.controller
        try check(!PinejayBrowseCategory.allCases.contains(.todo), "分类栏保持原来四项")
        await c.loadCategory(.starred)
        try await openFromList(2, mac)
        try check(!c.isTodoPhoto(mac.model.activeRemotePhoto) && !c.showsTodoBar(in: mac.model), "不是从待修里打开的，没有完成按钮")
        await c.finishTodoPhoto(in: mac.model)
        try check(albumRequests(fake).isEmpty, "不是从待修里打开的，不能移出")

        await c.loadCategory(.todo)
        try check(c.photos.map(\.id) == [1, 2, 3] && c.totalPhotos == 3, "按相册顺序列出，得到 \(c.photos.map(\.id))")
        try await openFromList(2, mac)
        try check(c.canFinishTodoPhoto(in: mac.model) && c.showsTodoBar(in: mac.model), "从待修里打开的能点完成")

        fake.write { $0.todoAlbumID = nil }
        await c.syncCoordinator.syncNow()
        try await PinejayRenderTests.eventually("取消指定后收起") { c.todo.album == nil && c.category == .folders }
        try check(!c.showsTodoBar(in: mac.model), "没有待修清单就没有按钮")
        mac.quit()
    }

    // MARK: - 39

    @MainActor
    static func testFinishQueuesEditThenRemovesAndOpensNext(root: URL) async throws {
        let (fake, mac) = try await setUp("todo39", count: 3, root: root)
        defer { fake.close() }
        let c = mac.controller
        await c.loadCategory(.todo)
        try await openFromList(1, mac)
        try await mac.edit(exposure: 0.3)
        await c.syncCoordinator.syncNow()
        try check(fake.read { $0.albums[albumID] } == [1, 2, 3] && albumRequests(fake).isEmpty, "自动保存和同步成功都不能移出")

        // 刚拖完还没存盘就点完成；断网时编辑留在队列里也算存好，移出失败另说
        mac.model.settings.exposure = 0.7
        await c.finishTodoPhoto(in: mac.model)
        try check(fake.read { $0.albums[albumID] } == [2, 3], "移出了第一张，得到 \(fake.read { $0.albums[albumID] } ?? [])")
        try check(c.photos.map(\.id) == [2, 3] && c.todo.album?.photos == 2 && c.totalPhotos == 2, "清单和张数跟着变")
        try await PinejaySyncTests.waitUntilOpen(photoID: 2, in: mac.model)
        let first = fake.read { $0.photos[1]! }
        try await PinejayRenderTests.eventually("编辑同步") { c.pendingSyncCount == 0 && fake.version(of: first) == 2 }
        let state = fake.read { $0.edits[first.fingerprint]?.state } as? [String: Any]
        try check((state?["settings"] as? [String: Any])?["exposure"] as? Double == 0.7, "最后那次修改没有丢")

        // 没改过的也能完成；侧栏换到别处，点完成会回到清单；最后一张之后回到开头
        await c.loadCategory(.starred)
        try check(c.isTodoPhoto(mac.model.activeRemotePhoto), "侧栏换到别处，按钮还在")
        await c.loadCategory(.todo)
        try await openFromList(3, mac)
        await c.loadCategory(.starred)
        await c.finishTodoPhoto(in: mac.model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 2, in: mac.model)
        try check(c.category == .todo && c.photos.map(\.id) == [2] && fake.version(of: fake.read { $0.photos[3]! }) == 0, "没改过的不产生编辑")
        await c.finishTodoPhoto(in: mac.model)
        try check(c.photos.isEmpty && fake.read { $0.albums[albumID] } == [] && mac.model.activeRemotePhoto?.photoID == 2, "都修完了，画布留在最后一张")
        try check(c.showsTodoBar(in: mac.model) && !c.isTodoPhoto(mac.model.activeRemotePhoto), "还能撤回，但不能再点完成")
        mac.quit()
    }

    // MARK: - 40

    @MainActor
    static func testFailedRemovalPutsPhotoBack(root: URL) async throws {
        let (fake, mac) = try await setUp("todo40", count: 3, root: root)
        defer { fake.close() }
        let c = mac.controller
        await c.loadCategory(.todo)
        try await openFromList(2, mac)
        fake.write { $0.failingAlbumActions = ["remove"] }
        await c.finishTodoPhoto(in: mac.model)
        try check(c.photos.map(\.id) == [1, 2, 3] && c.todo.album?.photos == 3, "放回原来的位置，得到 \(c.photos.map(\.id))")
        try check(c.todo.message?.contains("P2.JPG") == true && c.todo.undo == nil, "说明是哪张没移出，得到 \(c.todo.message ?? "无")")

        fake.write { $0.failingAlbumActions = [] }
        try await openFromList(2, mac)
        await c.finishTodoPhoto(in: mac.model)
        try check(fake.read { $0.albums[albumID] } == [1, 3] && c.todo.message == nil, "再点一次移出成功，说明收起")
        mac.quit()
    }

    // MARK: - 41

    @MainActor
    static func testUndoRestoresOriginalPosition(root: URL) async throws {
        let (fake, mac) = try await setUp("todo41", count: 130, root: root)
        defer { fake.close() }
        let c = mac.controller, all = Array(1...130)
        await c.loadCategory(.todo)
        // 中间、第一页最后一张、整个清单最后一张
        for id in [2, 100, 130] {
            if c.photos.last!.id < id { await c.loadNextPage() }
            try await openFromList(id, mac)
            await c.finishTodoPhoto(in: mac.model)
            try check(fake.read { $0.albums[albumID] } == all.filter { $0 != id }, "\(id) 移出了")
            try await PinejaySyncTests.waitUntilOpen(photoID: id == 130 ? 1 : id + 1, in: mac.model)
            await c.undoTodoRemoval()
            try check(fake.read { $0.albums[albumID] } == all, "\(id) 在松鸦上回到原来的位置")
            try check(c.photos.map(\.id) == Array(all.prefix(c.photos.count)) && c.todo.album?.photos == 130, "\(id) 在清单里回到原来的位置")
            try check(c.todo.undo == nil && c.todo.message == nil, "只能撤回一次")
        }

        await c.loadCategory(.todo)
        try await openFromList(5, mac)
        await c.finishTodoPhoto(in: mac.model)
        fake.write { $0.failingAlbumActions = ["add"] }
        await c.undoTodoRemoval()
        try check(c.todo.undo != nil && c.todo.message != nil && !c.photos.contains { $0.id == 5 }, "放不回去要说明，还能再试")
        fake.write { $0.failingAlbumActions = ["move"] }
        await c.undoTodoRemoval()
        try check(fake.read { $0.albums[albumID]?.last } == 5 && c.todo.message != nil && c.todo.undo == nil, "放回去了但不在原位，要说明")
        mac.quit()
    }

    // MARK: - 42

    @MainActor
    static func testUnsavedEditKeepsPhotoInList(root: URL) async throws {
        let (fake, mac) = try await setUp("todo42", count: 2, root: root)
        defer { fake.close() }
        let c = mac.controller
        await c.loadCategory(.todo)
        try await openFromList(1, mac)
        // 队列所在的目录写不进去
        let libraryDirectory = mac.directory.appendingPathComponent("sync/lib-todo42", isDirectory: true)
        try check(FileManager.default.fileExists(atPath: libraryDirectory.path), "队列目录应已存在")
        fake.write { $0.offline = true }
        try FileManager.default.setAttributes([.posixPermissions: 0o500], ofItemAtPath: libraryDirectory.path)
        mac.model.settings.exposure = 0.6
        await c.finishTodoPhoto(in: mac.model)
        try FileManager.default.setAttributes([.posixPermissions: 0o700], ofItemAtPath: libraryDirectory.path)
        fake.write { $0.offline = false }
        try check(albumRequests(fake).isEmpty && c.photos.map(\.id) == [1, 2] && mac.model.activeRemotePhoto?.photoID == 1, "没存好就不移出，也不翻页")
        try check(c.todo.message != nil, "要说明原因")

        await c.syncCoordinator.syncNow()
        await c.finishTodoPhoto(in: mac.model)
        try check(fake.read { $0.albums[albumID] } == [2], "存好以后能移出")
        mac.quit()
    }
}
