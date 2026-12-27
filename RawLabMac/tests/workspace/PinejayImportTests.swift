import Foundation
import RawLabKit

@MainActor
enum PinejayImportTests {
    static func runAll(root: URL) async throws {
        let fake = FakePinejay(host: "pinejay-import.test", libraryID: "lib-import", root: root)
        defer { fake.close() }
        let mac = try PinejayRenderTests.device(fake, root, spy: .init())
        let controller = mac.controller, model = mac.model
        let job = controller.importJob
        let database = model.editDirectory.appendingPathComponent("edits.db")
        try check(mac.connection.takeImportHint() && !mac.connection.takeImportHint(), "只提示一次")

        func save(_ name: String, _ bytes: Data, _ exposure: Double, look: String = "") throws -> URL {
            let url = root.appendingPathComponent(name + ".jpg")
            try bytes.write(to: url)
            var settings = Adjustments()
            settings.exposure = exposure
            try model.editStore!.save(url, state: PhotoEditState(settings: settings, filmID: look, updatedAt: Date()))
            return url
        }
        let one = try fake.addPhoto(1, bytes: PinejayRenderTests.photo(35))
        let two = try fake.addPhoto(2, bytes: PinejayRenderTests.photo(60))
        let three = try fake.addPhoto(3, bytes: PinejayRenderTests.photo(90))
        let four = try fake.addPhoto(4, bytes: PinejayRenderTests.photo(120))
        _ = try save("one", one.bytes, 1, look: "local:custom.cube")
        _ = try save("one-copy", one.bytes, 1, look: "local:custom.cube")
        _ = try save("two", two.bytes, 2)
        let chosen = try save("two-copy", two.bytes, -1)
        _ = try save("three", three.bytes, 1.5)
        _ = try save("four", four.bytes, 0.7)
        _ = try save("absent", PinejayRenderTests.photo(160), 1)
        let missing = try save("missing", PinejayRenderTests.photo(180), 1)
        try FileManager.default.removeItem(at: missing)
        let changed = try save("changed", PinejayRenderTests.photo(200), 1)
        try one.bytes.write(to: changed)
        try fake.editElsewhere(three, exposure: -2)
        fake.write { $0.saveEdit(four.fingerprint, state: NSNull(), unknown: NSNull(), cleared: true) }

        let before = try Data(contentsOf: database)
        let plan = try await job.scan(database: database)
        try check(plan.ready.count == 1 && plan.existing == 2 && plan.choices.count == 1 && plan.absent == 1 &&
                  plan.missing == 2 && plan.unreadable == 0, "各类数量不符：\(plan.ready.count) \(plan.existing) \(plan.choices.count) \(plan.absent) \(plan.missing) \(plan.unreadable)")
        try check(plan.selected([:]).count == 1 && fake.read(\.importBatches).isEmpty, "不预选、不自动上传")
        let items = plan.selected([two.fingerprint: chosen.resolvingSymlinksInPath().path])
        try check(items.count == 2, "按路径选中不同修法")
        print("PASS: 50. 只读真 edits.db，按内容去重、已有及清除、不同修法、未收录、丢失和已变更")

        let flow = controller.localImport
        fake.write { $0.delayLookup = true; $0.requests.removeAll() }
        flow.scan(in: controller)
        try await PinejayRenderTests.eventually("等待批量查找开始") { fake.read { $0.requests.contains("POST /files/lookup") } }
        flow.cancel()
        fake.write { $0.delayLookup = false }
        try await Task.sleep(nanoseconds: 100_000_000)
        guard case .idle = flow.phase else { try check(false, "取消后仍显示扫描结果"); return }
        fake.write { $0.offline = true }
        let offline = try? await job.upload(items)
        try check(offline == nil && fake.read(\.importBatches).isEmpty, "断网意外导入")
        fake.write { $0.offline = false }
        let count = try await job.upload(items)
        let repeated = try await job.upload(items)
        try check(count == 2 && repeated == 0 && fake.version(of: one) == 1 && fake.version(of: three) == 1, "导入只新增")
        let saved = fake.read(\.edits)
        let first = saved[one.fingerprint]?.state as? [String: Any]
        let second = saved[two.fingerprint]?.state as? [String: Any]
        try check(first?["filmID"] as? String == "local:custom.cube", "保留外观引用")
        try check((second?["settings"] as? [String: Any])?["exposure"] as? Double == -1, "上传选中的版本")
        let again = try await job.scan(database: database)
        try check(again.ready.isEmpty && again.existing == 4 && again.choices.isEmpty, "重扫跳过已导入")
        try check(try Data(contentsOf: database) == before, "导入前后数据库必须逐字节相同")
        try check(mac.pendingRenders.isEmpty && fake.uploads.isEmpty, "没有一口气渲染")
        print("PASS: 51. 取消、断网重试、选定版本和外观、重复导入跳过、数据库逐字节相同")
        try await mac.open(fake.item(two))
        try await PinejayRenderTests.eventually("打开时补传成片") { fake.uploads.contains { $0.fingerprint == two.fingerprint } }
        try check(fake.uploads.allSatisfy { $0.fingerprint == two.fingerprint }, "只传打开的那张")
        print("PASS: 52. 只在打开导入照片时补传成片")

        let many = (0..<502).map { i in
            let fp = String(format: "%032x", i)
            let padding = i < 500 ? "" : String(repeating: "a", count: 1_600_000)
            let json = "{\"fingerprint\":\"\(fp)\",\"state\":{\"test\":\"\(padding)\"}}"
            return PinejayImportItem(path: "", fingerprint: fp, payload: Data(json.utf8))
        }
        let batchCount = try await job.upload(many)
        let sizes = fake.read(\.importBatches).suffix(3)
        try check(batchCount == 502 && sizes.map { $0.0 } == [500, 1, 1] && sizes.allSatisfy { $0.1 <= 3_000_000 }, "条数或字节超限")
        print("PASS: 53. 502 条按数量和实际请求体字节分批", sizes)
    }
}
