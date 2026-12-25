import CoreGraphics
import XCTest
@testable import RawLabKit

/// 不碰模型的识别：每一步都记下来，可以卡住，等测试放行。
private final class FakeCore: ObjectMaskCore, @unchecked Sendable {
    private let lock = NSLock()
    private var log: [String] = []
    private var gates: [String: DispatchSemaphore] = [:]
    var directory: URL? = URL(fileURLWithPath: "/model")
    var failure: Error?

    var calls: [String] { lock.withLock { log } }
    /// 下一次 `name` 开始以后停住，直到返回的信号量放行。
    func hold(_ name: String) -> DispatchSemaphore {
        let gate = DispatchSemaphore(value: 0)
        lock.withLock { gates[name] = gate }
        return gate
    }

    private func note(_ name: String, detail: String = "") {
        let gate = lock.withLock { () -> DispatchSemaphore? in
            log.append(name + detail)
            return gates.removeValue(forKey: name)
        }
        gate?.wait()
    }

    func modelDirectory() throws -> URL {
        note("model")
        guard let directory else { throw ObjectMaskFailure.modelMissing }
        return directory
    }
    func open(_ image: CGImage, modelDirectory: URL, request: SubjectMaskRequest) throws {
        note("open", detail: " \(modelDirectory.path) \(image.width)")
        if let failure { throw failure }
    }
    private func selection(_ request: SubjectMaskRequest) throws -> ObjectSelection {
        try request.checkCancellation()
        return ObjectSelection(raster: LocalMaskRaster(width: 1, height: 1, data: "eA==", source: "sam")!, coverage: Data([255]), hasFineEdge: true)
    }
    func select(_ prompt: ObjectPrompt, request: SubjectMaskRequest) throws -> ObjectSelection? {
        note("select", detail: " \(prompt.points.count)")
        return try selection(request)
    }
    func refine(_ prompt: ObjectPrompt, freePixels: Int, freeCharacters: Int, request: SubjectMaskRequest) throws -> ObjectSelection? {
        note("refine", detail: " \(freePixels) \(freeCharacters)")
        return try selection(request)
    }
    func idle() { note("idle") }
    func close() { note("close") }
}

private final class Client {
    var state = ObjectSelectState()
    var runner: ObjectMaskRunner!
    var writes: [ObjectSelection] = []
    var pictures: [(SubjectMaskRequest, (Result<CGImage, Error>) -> Void)] = []
    let photo = ObjectMaskPhoto(revision: UUID(), lens: SubjectMaskLensMark(.init(), correctionAvailable: true), x3fMode: .normal)
    static let image = CGContext(data: nil, width: 3, height: 2, bitsPerComponent: 8, bytesPerRow: 12, space: CGColorSpaceCreateDeviceRGB(),
                                 bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!.makeImage()!

    init(_ core: FakeCore) {
        runner = ObjectMaskRunner(core: core) { [weak self] change in self?.apply(change) }
    }

    func apply(_ change: (inout ObjectSelectState) -> [ObjectSelectState.Effect]) {
        for effect in change(&state) {
            if case .write(let ticket, let selection) = effect {
                writes.append(selection)
                apply { $0.written(ticket) }
            } else {
                runner.perform(effect, picture: { self.pictures.append(($0, $1)) }, free: (7, 9))
            }
        }
    }

    func deliverPicture() {
        let (_, deliver) = pictures.removeFirst()
        DispatchQueue.global().async { deliver(.success(Self.image)) }
    }
}

@MainActor
final class ObjectMaskRunnerTests: XCTestCase {
    private let core = FakeCore()
    private lazy var client = Client(core)

    private func wait(_ message: String, line: UInt = #line, _ condition: () -> Bool) {
        let end = Date().addingTimeInterval(5)
        while !condition(), Date() < end { RunLoop.main.run(until: Date().addingTimeInterval(0.005)) }
        XCTAssertTrue(condition(), message, line: line)
    }

    private func open() {
        client.apply { $0.open(self.client.photo) }
        client.deliverPicture()
        wait("ready") { client.state.hint(slow: true) == .draw }
    }

    func testFromOpenToDone() {
        open()
        client.apply { $0.draw(CGRect(x: 0, y: 0, width: 1, height: 1)) }
        wait("the coarse selection") { client.state.selection != nil }
        XCTAssertEqual(core.calls, ["model", "open /model 3", "select 0"])
        wait("refined after the pause") { core.calls.last == "refine 7 9" }
        client.apply { $0.finish() }
        wait("one layer") { client.writes.count == 1 && core.calls.last == "idle" }
        XCTAssertEqual(client.writes[0].raster.source, "sam;lens=off", "the lens setting is remembered with the mask")
        client.runner = nil
        wait("nothing stays open") { core.calls.last == "close" }
    }

    func testAMissingModelIsKnownBeforeThePicture() {
        core.directory = nil
        client.apply { $0.open(self.client.photo) }
        wait("told at once") { client.state.hint(slow: true) == .modelMissing }
        XCTAssertTrue(client.pictures[0].0.isCancelled, "the picture is not needed any more")
        client.pictures[0].1(.failure(CancellationError()))
        core.directory = URL(fileURLWithPath: "/model")
        client.pictures.removeAll()
        client.apply { $0.modelInstalled() }
        client.deliverPicture()
        wait("ready") { client.state.hint(slow: true) == .draw }
        XCTAssertEqual(core.calls, ["model", "model", "open /model 3"])
    }

    func testAPictureThatComesTooLateOpensNothing() {
        client.apply { $0.open(self.client.photo) }
        client.apply { $0.cancel() }
        XCTAssertTrue(client.pictures[0].0.isCancelled)
        client.deliverPicture()
        wait("closed") { core.calls.contains("close") }
        RunLoop.main.run(until: Date().addingTimeInterval(0.1))
        XCTAssertFalse(core.calls.contains { $0.hasPrefix("open") })
    }

    func testOnlyTheNewestPromptIsAskedWhileOneRuns() {
        open()
        let gate = core.hold("select")
        client.apply { $0.click(x: 0.1, y: 0.1) }
        for index in 2...6 { client.apply { $0.click(x: 0.1 * Double(index), y: 0.1) } }
        gate.signal()
        wait("the newest") { client.state.selection != nil }
        XCTAssertEqual(core.calls.filter { $0.hasPrefix("select") }, ["select 1", "select 6"])
    }

    func testANewPromptStopsTheRefinementAndCancelStopsEverything() {
        open()
        let gate = core.hold("refine")
        client.apply { $0.click(x: 0.1, y: 0.1) }
        wait("refining") { core.calls.contains { $0.hasPrefix("refine") } }
        client.apply { $0.click(x: 0.2, y: 0.1) }
        gate.signal()
        wait("asked again") { core.calls.filter { $0.hasPrefix("select") }.count == 2 }
        wait("answered") { !client.state.isFinding }

        let second = core.hold("refine")
        client.apply { $0.finish() }
        wait("refining") { core.calls.filter { $0.hasPrefix("refine") }.count == 2 }
        client.apply { $0.cancel() }
        second.signal()
        wait("models released") { core.calls.last == "idle" }
        XCTAssertEqual(client.writes.count, 0)
        XCTAssertFalse(client.state.isOpen)
    }

    func testAnUnknownErrorIsAFailure() {
        struct Broken: Error {}
        core.failure = Broken()
        client.apply { $0.open(self.client.photo) }
        client.deliverPicture()
        wait("opened once more by itself") { client.pictures.count == 1 }
        client.deliverPicture()
        wait("then says so") { client.state.hint(slow: true) == .notice(.failed) }
    }
}
