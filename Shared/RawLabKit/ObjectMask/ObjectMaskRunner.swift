import CoreGraphics
import Foundation

/// 识别本身。所有调用都来自 `ObjectMaskRunner` 的同一个后台队列，一次一个；失败时抛 `ObjectMaskFailure`。
public protocol ObjectMaskCore: AnyObject, Sendable {
    /// 装在哪里。没有装好或文件坏了时抛 `modelMissing`。
    func modelDirectory() throws -> URL
    /// 看一遍照片。前一个会话在这里关掉。
    func open(_ image: CGImage, modelDirectory: URL, request: SubjectMaskRequest) throws
    func select(_ prompt: ObjectPrompt, request: SubjectMaskRequest) throws -> ObjectSelection?
    func refine(_ prompt: ObjectPrompt, freePixels: Int, freeCharacters: Int, request: SubjectMaskRequest) throws -> ObjectSelection?
    func idle()
    func close()
}

/// 照着 `ObjectSelectState` 的要求排队、取消、计时，再把结果报告给它。除了 `picture` 的回调，都在主线程上用。
public final class ObjectMaskRunner: @unchecked Sendable {
    public typealias Report = (@escaping (inout ObjectSelectState) -> [ObjectSelectState.Effect]) -> Void
    /// 准备识别用的图，可以在任何线程上交回来，但一定要交回来一次。
    public typealias Picture = (SubjectMaskRequest, @escaping (Result<CGImage, Error>) -> Void) -> Void

    public static let settleDelay: TimeInterval = 0.3

    private let queue = DispatchQueue(label: "rawlab.object-mask", qos: .userInitiated)
    private let core: ObjectMaskCore
    private let report: Report
    private var running: [SubjectMaskRequest] = []
    private weak var refining: SubjectMaskRequest?

    public init(core: ObjectMaskCore, report: @escaping Report) {
        self.core = core
        self.report = report
    }

    deinit {
        running.forEach { $0.cancel() }
        queue.async { [core] in core.close() }
    }

    /// `write` 由客户端自己做，不能传进来。
    public func perform(_ effect: ObjectSelectState.Effect, picture: Picture, free: (pixels: Int, characters: Int)) {
        dispatchPrecondition(condition: .onQueue(.main))
        switch effect {
        case .open(let ticket): open(ticket, picture)
        case .select(let ticket, let prompt):
            let request = begin()
            queue.async { [self] in
                let result = Self.outcome(request) { try core.select(prompt, request: request) }
                finish(request) { $0.selected(ticket, result) }
            }
        case .settle(let ticket):
            DispatchQueue.main.asyncAfter(deadline: .now() + Self.settleDelay) { [weak self] in
                self?.report { $0.settled(ticket) }
            }
        case .refine(let ticket, let prompt):
            let request = begin()
            refining = request
            queue.async { [self] in
                let result = Self.outcome(request) {
                    try core.refine(prompt, freePixels: free.pixels, freeCharacters: free.characters, request: request).map {
                        ObjectSelection(raster: $0.raster.marked(ticket.photo.lens), coverage: $0.coverage, hasFineEdge: $0.hasFineEdge)
                    }
                }
                finish(request) { $0.refined(ticket, result) }
            }
        case .cancelRefine: refining?.cancel()
        case .cancel: running.forEach { $0.cancel() }
        case .idle: queue.async { [core] in core.idle() }
        case .close: queue.async { [core] in core.close() }
        case .write: assertionFailure("the client writes the layer")
        }
    }

    private func open(_ ticket: ObjectSelectState.Ticket, _ picture: Picture) {
        let request = begin()
        // 只在 queue 上读写。核对模型和出图同时进行；没有模型时不用等图出来。
        final class Model: @unchecked Sendable { var directory: URL? }
        let model = Model()
        queue.async { [self] in
            guard case .failure(let failure) = Self.outcome(request, { model.directory = try core.modelDirectory() }) else { return }
            request.cancel()
            finish(request) { $0.opened(ticket, failure) }
        }
        picture(request) { [self] image in
            queue.async { [self] in
                let result = Self.outcome(request) {
                    guard let directory = model.directory else { throw ObjectMaskFailure.modelMissing }
                    try core.open(image.get(), modelDirectory: directory, request: request)
                }
                finish(request) {
                    if case .failure(let failure) = result { return $0.opened(ticket, failure) }
                    return $0.opened(ticket, nil)
                }
            }
        }
    }

    private func begin() -> SubjectMaskRequest {
        let request = SubjectMaskRequest()
        running.append(request)
        return request
    }

    private func finish(_ request: SubjectMaskRequest, _ change: @escaping (inout ObjectSelectState) -> [ObjectSelectState.Effect]) {
        DispatchQueue.main.async { [self] in
            running.removeAll { $0 === request }
            report(change)
        }
    }

    private static func outcome<Value>(_ request: SubjectMaskRequest, _ body: () throws -> Value) -> Result<Value, ObjectMaskFailure> {
        guard !request.isCancelled else { return .failure(.cancelled) }
        do {
            return .success(try body())
        } catch {
            return .failure(request.isCancelled ? .cancelled : error as? ObjectMaskFailure ?? .failed)
        }
    }
}
