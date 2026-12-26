import AppKit
import Foundation
import ImageIO
import RawLabKit

/// 第三步第一件事：成品图传回松鸦（Groups 30–37）。
enum PinejayRenderTests {
    @MainActor
    static func runAll(root: URL) async throws {
        try await testUploadsAfterSyncWithRealRender(root: root)
        print("PASS: 30. 同步完成才传成品图：正开着的等停手，切走就传，尺寸、拍摄时间、地点都对，临时文件不留")
        try await testEditDuringRenderRestartsWithNewVersion(root: root)
        print("PASS: 31. 渲染中又改了：旧的取消，只传最新版本")
        try await testYieldsToForegroundWork(root: root)
        print("PASS: 32. 拖滑块、导出时让路，停下来再重做")
        try await testOfflineAndRelaunchResume(root: root)
        print("PASS: 33. 断网后补传；退出重开接着传，清掉上次留下的临时文件")
        try await testVersionConflictRequeuesLatest(root: root)
        print("PASS: 34. 409：按松鸦上的最新版本重新渲染再传")
        try await testRefusedRenderIsNotRetried(root: root)
        print("PASS: 35. 413、400 不重试，底部说明原因")
        try await testLibrarySwitchKeepsRendersApart(root: root)
        print("PASS: 36. 换另一个松鸦：没传完的留在原图库，连回来再传")
        try await testSmallRenderCatchUpReadOnlyAndOldServer(root: root)
        print("PASS: 37. 关掉全尺寸只传长边 2048；打开旧图补传；只读不传；旧版松鸦不受影响")
    }

    // MARK: - 夹具

    @MainActor
    final class Device {
        let controller: PinejayLibraryController
        let model: EditorModel
        let connection: PinejayConnectionStore
        let directory: URL

        init(_ fake: FakePinejay, directory: URL, connection: PinejayConnectionStore? = nil) throws {
            self.directory = directory
            if let connection {
                self.connection = connection
            } else {
                let defaults = UserDefaults(suiteName: "pinejay-render-\(UUID().uuidString)")!
                self.connection = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
                try self.connection.saveConnectedSession(
                    baseURL: URL(string: "http://\(fake.host):8080")!,
                    library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: fake.libraryID, photos: 1, starred: 0, albums: 0),
                    token: "tok_\(fake.libraryID)"
                )
            }
            controller = PinejayLibraryController(
                connection: self.connection,
                originalCacheDirectory: directory.appendingPathComponent("orig"),
                thumbnailCacheDirectory: directory.appendingPathComponent("thumb"),
                syncStoreDirectory: directory.appendingPathComponent("sync"),
                legacyMirrorDirectory: nil,
                urlSessionConfiguration: makeIsolatedConfig(),
                syncDebounceNanoseconds: 30_000_000,
                enableNetworkMonitor: false
            )
            controller.renderUploader.idleDelay = 0.3
            controller.renderUploader.quietDelay = 0.05
            model = PinejayLibraryTests.makeIsolatedEditorModel(root: directory.appendingPathComponent("model"))
        }

        func attach() { controller.attach(to: model) }

        func open(_ item: PinejayPhotoItem) async throws {
            controller.openPhoto(item, in: model)
            try await PinejaySyncTests.waitUntilOpen(photoID: item.id, in: model)
        }

        func edit(exposure: Double) async throws {
            model.settings.exposure = exposure
            try check(model.saveEdits(), "saveEdits")
            try await eventually("编辑同步") { self.controller.pendingSyncCount == 0 }
        }

        var pendingRenders: [String: Int] { controller.syncStore.pendingRenders(for: connection.libraryID) }

        /// 相当于退出程序。
        func quit() { controller.renderUploader.stop(); controller.syncCoordinator.cancelDebounceTimers() }
    }

    @MainActor
    static func eventually(_ what: String, timeout: TimeInterval = 15, _ condition: () -> Bool) async throws {
        let start = Date()
        while !condition() {
            try check(Date().timeIntervalSince(start) < timeout, "等不到：\(what)")
            try await Task.sleep(nanoseconds: 15_000_000)
        }
    }

    /// 记下每次渲染，可以卡住不返回，直到放行或被取消。
    final class RenderSpy: @unchecked Sendable {
        private let lock = NSLock()
        private var _exposures: [Double] = []
        private var _cancelled = 0
        private var _held = false
        var exposures: [Double] { lock.withLock { _exposures } }
        var cancelled: Int { lock.withLock { _cancelled } }
        var held: Bool {
            get { lock.withLock { _held } }
            set { lock.withLock { _held = newValue } }
        }

        func render(_ request: PinejayRenderRequest, _ token: AIPreparation) throws {
            lock.withLock { _exposures.append(request.state.settings.exposure) }
            while held && !token.isCancelled { Thread.sleep(forTimeInterval: 0.005) }
            if token.isCancelled {
                lock.withLock { _cancelled += 1 }
                throw RenderError.cancelled
            }
            try Data("jpeg".utf8).write(to: request.output)
        }
    }

    @MainActor
    static func device(_ fake: FakePinejay, _ root: URL, spy: RenderSpy? = nil) throws -> Device {
        let device = try Device(fake, directory: root.appendingPathComponent("render-\(UUID().uuidString)", isDirectory: true))
        if let spy { device.controller.renderUploader.renderOperation = { try spy.render($0, $1) } }
        device.attach()
        return device
    }

    static func leftovers(in directory: URL) -> [String] {
        (try? FileManager.default.contentsOfDirectory(atPath: directory.appendingPathComponent("PinejayRenders").path)) ?? []
    }

    static func photo(_ shade: UInt8) throws -> Data {
        try makeSyntheticJPEG(width: 120, height: 80, r: shade, g: 120, b: 80, paddingBytes: 20_000)
    }

    // MARK: - 30

    @MainActor
    static func testUploadsAfterSyncWithRealRender(root: URL) async throws {
        let fake = FakePinejay(host: "pinejay-render30.test", libraryID: "lib-30", root: root)
        defer { fake.close() }
        let first = try fake.addPhoto(1, bytes: try makeTaggedJPEG(width: 2600, height: 400, shade: 180))
        let second = try fake.addPhoto(2, bytes: try photo(60))
        let mac = try device(fake, root)
        mac.controller.renderUploader.idleDelay = 60

        try await mac.open(fake.item(first))
        try await Task.sleep(nanoseconds: 200_000_000)
        try check(mac.pendingRenders.isEmpty && fake.version(of: first) == 0, "只看不改，不渲染也不产生编辑")

        // 断网时编辑还没同步，不能先记下成品图
        fake.write { $0.offline = true }
        mac.model.settings.exposure = 0.8
        try check(mac.model.saveEdits(), "saveEdits")
        try await Task.sleep(nanoseconds: 200_000_000)
        try check(mac.pendingRenders.isEmpty, "编辑没同步完，不能排成品图")
        fake.write { $0.offline = false }
        await mac.controller.syncCoordinator.syncNow()
        try check(mac.pendingRenders == [first.fingerprint: 1], "同步完记下指纹和版本，得到 \(mac.pendingRenders)")
        try await Task.sleep(nanoseconds: 300_000_000)
        try check(fake.uploads.isEmpty, "正开着的照片没停手够久，不能渲染")
        try check(mac.controller.syncFooterState == .synced, "等停手时底部仍是已同步，得到 \(mac.controller.syncFooterState)")

        try await mac.open(fake.item(second))
        try await eventually("切走后传成品图") { fake.uploads.count == 1 && mac.pendingRenders.isEmpty }
        try check(fake.uploads == [.init(fingerprint: first.fingerprint, version: 1, full: true)], "版本和全尺寸标记，得到 \(fake.uploads)")
        let source = CGImageSourceCreateWithData(fake.read(\.lastRenderBody) as CFData, nil)
        let info = source.flatMap { CGImageSourceCopyPropertiesAtIndex($0, 0, nil) } as? [CFString: Any] ?? [:]
        try check(info[kCGImagePropertyPixelWidth] as? Int == 2600, "成品图要是全尺寸，得到 \(info[kCGImagePropertyPixelWidth] ?? "无")")
        let exif = info[kCGImagePropertyExifDictionary] as? [CFString: Any], gps = info[kCGImagePropertyGPSDictionary] as? [CFString: Any]
        try check(exif?[kCGImagePropertyExifDateTimeOriginal] as? String == "2026:05:01 08:30:00", "拍摄时间要带上")
        try check(abs((gps?[kCGImagePropertyGPSLatitude] as? Double ?? 0) - 31.2) < 0.001, "地点要带上")
        try await eventually("底部回到已同步") { mac.controller.syncFooterState == .synced }
        try check(leftovers(in: mac.directory).isEmpty, "临时文件用完就删")
        mac.quit()
    }

    // MARK: - 31

    @MainActor
    static func testEditDuringRenderRestartsWithNewVersion(root: URL) async throws {
        let fake = FakePinejay(host: "pinejay-render31.test", libraryID: "lib-31", root: root)
        defer { fake.close() }
        let photo = try fake.addPhoto(1, bytes: try photo(200))
        let spy = RenderSpy()
        let mac = try device(fake, root, spy: spy)
        try await mac.open(fake.item(photo))
        spy.held = true
        try await mac.edit(exposure: 0.4)
        try await eventually("停手后开始渲染") { spy.exposures == [0.4] }
        try check(mac.controller.syncFooterState == .sendingRenders(1), "底部说正在传，得到 \(mac.controller.syncFooterState)")
        mac.model.settings.exposure = 0.9
        try check(mac.model.saveEdits(), "saveEdits")
        try await eventually("旧的渲染取消") { spy.cancelled == 1 }
        spy.held = false
        try await eventually("传完") { mac.controller.pendingSyncCount == 0 && !fake.uploads.isEmpty && mac.pendingRenders.isEmpty }
        try check(fake.uploads == [.init(fingerprint: photo.fingerprint, version: 2, full: true)], "只传最新版本，得到 \(fake.uploads)")
        try check(spy.exposures.last == 0.9, "渲染的是最新的编辑")
        mac.quit()
    }

    // MARK: - 32

    @MainActor
    static func testYieldsToForegroundWork(root: URL) async throws {
        let fake = FakePinejay(host: "pinejay-render32.test", libraryID: "lib-32", root: root)
        defer { fake.close() }
        let first = try fake.addPhoto(1, bytes: try photo(210)), second = try fake.addPhoto(2, bytes: try photo(70))
        let spy = RenderSpy()
        let mac = try device(fake, root, spy: spy)
        try await mac.open(fake.item(first))
        try await mac.edit(exposure: 0.5)
        spy.held = true
        try await mac.open(fake.item(second))
        try await eventually("开始渲染切走的那张") { spy.exposures.count == 1 }

        mac.model.setInteracting(true)
        try await eventually("拖滑块时取消") { spy.cancelled == 1 }
        try await Task.sleep(nanoseconds: 200_000_000)
        try check(spy.exposures.count == 1, "还在拖，不能重新开始")
        mac.model.setInteracting(false)
        try await eventually("松手后重做") { spy.exposures.count == 2 }

        mac.model.exporting = true
        try await eventually("导出时取消") { spy.cancelled == 2 }
        try await Task.sleep(nanoseconds: 200_000_000)
        try check(spy.exposures.count == 2, "还在导出，不能重新开始")
        mac.model.exporting = false
        spy.held = false
        try await eventually("导出完传上去") { fake.uploads.count == 1 && mac.pendingRenders.isEmpty }
        mac.quit()
    }

    // MARK: - 33

    @MainActor
    static func testOfflineAndRelaunchResume(root: URL) async throws {
        let fake = FakePinejay(host: "pinejay-render33.test", libraryID: "lib-33", root: root)
        defer { fake.close() }
        let photo = try fake.addPhoto(1, bytes: try photo(220))
        let spy = RenderSpy()
        let mac = try device(fake, root, spy: spy)
        try await mac.open(fake.item(photo))
        try await mac.edit(exposure: 0.6)
        fake.write { $0.offline = true }
        try await eventually("断网后底部提示失败") {
            if case .failed(1, _) = mac.controller.syncFooterState { return true } else { return false }
        }
        try check(mac.pendingRenders == [photo.fingerprint: 1], "没传完的要留着")
        fake.write { $0.offline = false }
        mac.controller.retrySyncNow()
        try await eventually("联网重试后传完") { fake.uploads.count == 1 && mac.pendingRenders.isEmpty }
        try await eventually("底部回到已同步") { mac.controller.syncFooterState == .synced }

        // 渲染到一半退出，再开起来什么都不点
        spy.held = true
        try await mac.edit(exposure: 0.7)
        try await eventually("又开始渲染") { spy.exposures.last == 0.7 }
        mac.quit()
        spy.held = false
        let temporary = mac.directory.appendingPathComponent("PinejayRenders")
        try FileManager.default.createDirectory(at: temporary, withIntermediateDirectories: true)
        try Data("旧".utf8).write(to: temporary.appendingPathComponent("leftover.jpg"))
        let saved = try String(contentsOf: mac.directory.appendingPathComponent("sync/lib-33/outbox.json"), encoding: .utf8)
        try check(saved == "{\"outbox\":{},\"renders\":{\"\(photo.fingerprint)\":2}}", "盘上只记指纹和版本，得到 \(saved)")

        let again = try Device(fake, directory: mac.directory, connection: mac.connection)
        again.controller.renderUploader.renderOperation = { try spy.render($0, $1) }
        try check(leftovers(in: mac.directory).isEmpty, "启动时清掉遗留的临时文件")
        again.attach()
        try await eventually("重开后接着传") { fake.uploads.count == 2 && again.pendingRenders.isEmpty }
        try check(fake.uploads.last?.version == 2, "传的是退出前那一版")
        again.quit()
    }

    // MARK: - 34

    @MainActor
    static func testVersionConflictRequeuesLatest(root: URL) async throws {
        let fake = FakePinejay(host: "pinejay-render34.test", libraryID: "lib-34", root: root)
        defer { fake.close() }
        let photo = try fake.addPhoto(1, bytes: try photo(230))
        let spy = RenderSpy()
        let mac = try device(fake, root, spy: spy)
        try await mac.open(fake.item(photo))
        fake.write { $0.beforeRender = { try? fake.editElsewhere(photo, exposure: -0.5) } }
        try await mac.edit(exposure: 0.3)
        try await eventually("重排后传完") { fake.uploads.count == 2 && mac.pendingRenders.isEmpty }
        try check(fake.uploads.map(\.version) == [1, 2], "先 409，再传最新版本，得到 \(fake.uploads)")
        try check(spy.exposures == [0.3, -0.5], "第二次渲染的是松鸦上的最新编辑，得到 \(spy.exposures)")
        mac.quit()
    }

    // MARK: - 35

    @MainActor
    static func testRefusedRenderIsNotRetried(root: URL) async throws {
        let fake = FakePinejay(host: "pinejay-render35.test", libraryID: "lib-35", root: root)
        defer { fake.close() }
        let first = try fake.addPhoto(1, bytes: try photo(240)), second = try fake.addPhoto(2, bytes: try photo(40))
        let spy = RenderSpy()
        let mac = try device(fake, root, spy: spy)
        for (status, target) in [(413, first), (400, second)] {
            let before = fake.uploads.count
            fake.write { $0.renderStatuses = [status] }
            try await mac.open(fake.item(target))
            try await mac.edit(exposure: 0.2)
            try await eventually("\(status) 之后底部说明原因") {
                guard case .renderRefused(let text) = mac.controller.syncFooterState else { return false }
                return text.contains(target.name) && text.contains("\(status)")
            }
            try check(mac.pendingRenders.isEmpty, "\(status) 不再排队")
            await mac.controller.syncCoordinator.syncNow()
            try await Task.sleep(nanoseconds: 500_000_000)
            try check(fake.uploads.count == before + 1, "\(status) 不能重试")
        }
        // 同一版本再打开也不重试；改出新版本才再传
        let before = fake.uploads.count
        mac.controller.detailCache.removeAll()
        try await mac.open(fake.item(first))
        try await Task.sleep(nanoseconds: 600_000_000)
        try check(fake.uploads.count == before, "打开同一版本不再重试")
        try await mac.edit(exposure: 0.25)
        try await eventually("新版本再传，提示消失") { fake.uploads.count == before + 1 && mac.controller.syncFooterState == .synced }
        mac.quit()
    }

    // MARK: - 36

    @MainActor
    static func testLibrarySwitchKeepsRendersApart(root: URL) async throws {
        let home = FakePinejay(host: "pinejay-render36a.test", libraryID: "lib-36a", root: root)
        let other = FakePinejay(host: "pinejay-render36b.test", libraryID: "lib-36b", root: root)
        defer { home.close(); other.close() }
        let bytes = try photo(250)
        let photo = try home.addPhoto(1, bytes: bytes)
        // 另一个松鸦里恰好也有同一张照片，还修过
        try other.editElsewhere(try other.addPhoto(1, bytes: bytes), exposure: 1.5)
        let spy = RenderSpy()
        let mac = try device(home, root, spy: spy)
        try await mac.open(home.item(photo))
        spy.held = true
        try await mac.edit(exposure: 0.45)
        try await eventually("开始渲染") { spy.exposures.count == 1 }
        let connected = await mac.controller.connect(serverURL: "http://\(other.host):8080", password: "x")
        try check(connected, "连上另一个松鸦：\(mac.controller.connectionError ?? "")")
        spy.held = false
        try await Task.sleep(nanoseconds: 600_000_000)
        try check(other.uploads.isEmpty && home.uploads.isEmpty, "没传完的不能传到新的松鸦")
        try check(mac.controller.syncStore.pendingRenders(for: "lib-36a") == [photo.fingerprint: 1], "留在原图库名下")
        try check(mac.pendingRenders.isEmpty && mac.controller.syncFooterState == .synced, "新图库的底部不算它")
        let back = await mac.controller.connect(serverURL: "http://\(home.host):8080", password: "x")
        try check(back, "连回原来的松鸦")
        try await eventually("连回来接着传") { home.uploads == [.init(fingerprint: photo.fingerprint, version: 1, full: true)] && mac.pendingRenders.isEmpty }
        try check(other.uploads.isEmpty, "另一个松鸦始终没收到")
        mac.quit()
    }

    // MARK: - 37

    @MainActor
    static func testSmallRenderCatchUpReadOnlyAndOldServer(root: URL) async throws {
        let fake = FakePinejay(host: "pinejay-render37.test", libraryID: "lib-37", root: root)
        defer { fake.close() }
        let wide = try fake.addPhoto(1, bytes: try makeTaggedJPEG(width: 2600, height: 400, shade: 150))
        let edited = try fake.addPhoto(2, bytes: try photo(90)), locked = try fake.addPhoto(3, bytes: try photo(30))
        try fake.editElsewhere(edited, exposure: 0.3)
        try fake.editElsewhere(locked, exposure: 0.3, requiredFeatures: ["future"])
        let mac = try device(fake, root)
        mac.connection.sendsFullSizeRender = false
        await mac.controller.syncCoordinator.syncNow()
        try await Task.sleep(nanoseconds: 300_000_000)
        try check(mac.pendingRenders.isEmpty && fake.uploads.isEmpty, "连上时不能把全库都渲染一遍")

        try await mac.open(fake.item(wide))
        try await mac.edit(exposure: 0.35)
        try await eventually("只传小图") { fake.uploads == [.init(fingerprint: wide.fingerprint, version: 1, full: false)] && mac.pendingRenders.isEmpty }
        let small = CGImageSourceCreateWithData(fake.read(\.lastRenderBody) as CFData, nil).flatMap { CGImageSourceCreateImageAtIndex($0, 0, nil) }
        try check(small?.width == 2048, "长边 2048，得到 \(small?.width ?? 0)")

        let spy = RenderSpy()
        mac.controller.renderUploader.renderOperation = { try spy.render($0, $1) }
        try await mac.open(fake.item(edited))
        try await eventually("打开修过、没有成品图的照片就补传") { fake.uploads.count == 2 && mac.pendingRenders.isEmpty }
        try await mac.open(fake.item(locked))
        try await mac.open(fake.item(edited))
        try await Task.sleep(nanoseconds: 600_000_000)
        try check(fake.uploads.count == 2 && spy.exposures.count == 1, "只读的不渲染；已经是最新的不重复传")
        try fake.editElsewhere(edited, exposure: 0.6)
        mac.controller.detailCache.removeAll()
        try await mac.open(fake.item(wide))
        try await mac.open(fake.item(edited))
        try await eventually("成品图旧了再补") { fake.uploads.last == .init(fingerprint: edited.fingerprint, version: 2, full: false) && mac.pendingRenders.isEmpty }

        // 旧版松鸦没有收成品图的接口
        fake.write { $0.supportsRender = false }
        let count = fake.uploads.count
        try await mac.edit(exposure: 0.65)
        try await eventually("旧版松鸦：丢掉不重试") { mac.pendingRenders.isEmpty && mac.controller.syncFooterState == .synced }
        try check(fake.uploads.count == count, "不能往旧版松鸦发")
        mac.quit()
    }
}
