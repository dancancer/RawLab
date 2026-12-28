import CoreGraphics
import Foundation

/// 「选择物体」工具的状态。只有规则，不碰界面、线程和模型：每件事是一个方法，返回接下来要做的事，由客户端照做，
/// 做完再用同一张 `Ticket` 报告结果。Mac 和 iPhone 共用。
public struct ObjectSelectState: Equatable, Sendable {
    /// 一次请求的身份。返回时 `opening` 和 `ask` 都还是现在的才接受：只比步数不够，退一步再点一个新点，步数相同但提示不同。
    public struct Ticket: Equatable, Sendable {
        public let opening: Int
        public let ask: Int
        public let photo: ObjectMaskPhoto
    }

    public enum Effect: Equatable, Sendable {
        case open(Ticket)
        case select(Ticket, ObjectPrompt)
        /// 停手一会儿以后调用 `settled`。
        case settle(Ticket)
        case refine(Ticket, ObjectPrompt)
        /// 等到可以写入时，用 `mayWrite` 核对，加一层，再报告 `written` 或 `notWritten`。
        case write(Ticket, ObjectSelection)
        case cancelRefine
        /// 中断所有正在做和排队的事。
        case cancel
        /// 放掉模型，留照片和特征。
        case idle
        case close
    }

    public enum Notice: Equatable, Sendable {
        case nothingFound
        case edgesNotRefined
        case photoChanged
        case tooManyPoints
        case failed
        case unsupported
        case maskTooLarge
        case outOfMemory
        case stackFull
    }

    public enum Hint: Equatable, Sendable {
        case modelMissing
        case preparing
        case draw
        case finding
        case correct
        case stillWrong
        case refining
        case notice(Notice)
    }

    private enum Session: Equatable { case closed, opening, ready, modelMissing }

    private enum Stage: Equatable {
        case idle      // 没有要做的：还没有提示，或上一次没成，等用户的下一个动作
        case asking    // 现在的提示还没有答案
        case coarse    // 有选区，边缘还是粗的
        case settling
        case refining
        case refined
        case writing
    }

    private struct Shown: Equatable {
        var ask: Int
        var selection: ObjectSelection?  // nil 表示选区是空的
    }

    private struct Tool: Equatable {
        var photo: ObjectMaskPhoto
        var steps: [ObjectPrompt] = []
        var shown: Shown?
        var stage = Stage.idle
        var finishing = false
        var reopened = false  // 这个提示已经自动重开过一次会话
        var stalled = false   // 会话开不了，等用户的下一个动作再试
    }

    private var tool: Tool?
    private var session = Session.closed
    private var sessionPhoto: ObjectMaskPhoto?
    private var opening = 0
    private var ask = 0
    private var selecting: Int?  // 正在跑的 select 是为哪个提示；它不中断，跑完再问最新的一个
    private var suspended = false
    /// 工具关掉以后也留着，直到下一个动作：不支持、边缘没修细都要在工具关闭后还看得到。
    public private(set) var notice: Notice?

    public init() {}

    // MARK: 给界面看

    public var isOpen: Bool { tool != nil }
    public var isOpening: Bool { session == .opening }
    public var prompt: ObjectPrompt { tool?.steps.last ?? ObjectPrompt() }
    public var selection: ObjectSelection? { tool?.shown?.selection }
    public var canStepBack: Bool { tool?.steps.isEmpty == false }
    public var isFinishing: Bool { tool?.finishing == true }
    /// 现在的提示正在识别。
    public var isFinding: Bool { tool?.stage == .asking && session != .modelMissing }
    /// 现在的提示有蒙版，或还在识别。
    public var canFinish: Bool {
        guard let tool, !tool.finishing else { return false }
        return isFinding || (tool.shown?.ask == ask && tool.shown?.selection != nil)
    }

    /// `slow`：现在的提示已经识别了一会儿还没有结果。
    public func hint(slow: Bool) -> Hint? {
        guard let tool else { return notice.map(Hint.notice) }
        if session == .modelMissing { return .modelMissing }
        if tool.finishing { return .refining }
        if let notice { return .notice(notice) }
        if isFinding && slow { return .finding }
        guard tool.shown?.selection != nil else { return session == .ready ? .draw : .preparing }
        // 从一个点开始时，第一个点不是修改。
        return prompt.points.count - (prompt.box == nil ? 1 : 0) >= 3 ? .stillWrong : .correct
    }

    // MARK: 用户的动作

    /// `hasRoom`：额度里还放得下一个物体。放不下就不打开，免得做完了才说存不下。
    public mutating func open(_ photo: ObjectMaskPhoto, hasRoom: Bool = true) -> [Effect] {
        guard tool == nil else { return [] }
        guard hasRoom else {
            notice = .stackFull
            return []
        }
        // 上一个物体留下的照片特征还能用，就不用重新看一遍。
        if session != .ready || sessionPhoto != photo { session = .closed }
        ask += 1
        notice = nil
        tool = Tool(photo: photo)
        return advance()
    }

    /// 画框也是重新开始。
    public mutating func draw(_ box: CGRect) -> [Effect] {
        let whole = box.standardized.intersection(CGRect(x: 0, y: 0, width: 1, height: 1))
        guard whole.width > 0, whole.height > 0 else { return [] }
        return change { $0.append(ObjectPrompt(box: whole)) }
    }

    /// `hit`：点在屏幕上的哪个已有的点上。
    public mutating func click(x: Double, y: Double, hit: Int? = nil) -> [Effect] {
        guard let tool else { return [] }
        var next = prompt
        if let hit, next.points.indices.contains(hit) {
            next.points.remove(at: hit)
            if next.isEmpty { next = ObjectPrompt() }
        } else if next.isEmpty || (tool.shown?.ask == ask && tool.shown?.selection == nil) {
            next = ObjectPrompt(points: [.init(x: x, y: y, add: true)])
        } else if next.points.count >= ObjectPrompt.maxPoints {
            notice = .tooManyPoints
            return []
        } else {
            next.points.append(.init(x: x, y: y, add: selection?.contains(x: x, y: y) != true))
        }
        return change { $0.append(next) }
    }

    public mutating func stepBack() -> [Effect] {
        guard canStepBack else { return [] }
        return change { $0.removeLast() }
    }

    public mutating func finish() -> [Effect] {
        guard canFinish, var tool else { return [] }
        tool.finishing = true
        if tool.stage == .idle {  // 上一次修边缘没成
            tool.stage = .coarse
            tool.reopened = false
            tool.stalled = false
        }
        self.tool = tool
        if notice != .edgesNotRefined { notice = nil }
        return advance()
    }

    public mutating func cancel() -> [Effect] {
        guard tool != nil else { return [] }
        endTool()
        notice = nil
        guard session == .ready else {
            session = .closed
            return [.cancel, .close]
        }
        return [.cancel, .idle]
    }

    // MARK: 照片、窗口和模型的变化

    /// 换照片、离开蒙版面板、进入 HDR 编辑、删除模型。
    public mutating func leave() -> [Effect] {
        guard tool != nil || session != .closed else {
            notice = nil
            return []
        }
        endTool()
        notice = nil
        session = .closed
        return [.cancel, .close]
    }

    public mutating func photoChanged(_ photo: ObjectMaskPhoto) -> [Effect] {
        guard let tool, tool.photo != photo else { return [] }
        let lost = !tool.steps.isEmpty
        endTool()
        ask += 1
        session = .closed
        self.tool = Tool(photo: photo)
        notice = lost ? .photoChanged : nil
        return [.cancel, .close] + advance()
    }

    public mutating func modelInstalled() -> [Effect] {
        guard session == .modelMissing else { return [] }
        session = .closed
        return advance()
    }

    /// 退到后台、内存不足：步骤和选区留着，`resume` 以后接着做。
    public mutating func suspend() -> [Effect] {
        guard !suspended else { return [] }
        suspended = true
        guard tool != nil || session != .closed else { return [] }
        selecting = nil
        // 换一个编号，中断前发出的请求就都作废。
        let current = tool?.shown?.ask == ask
        ask += 1
        if current { tool?.shown?.ask = ask }
        switch tool?.stage {
        case .settling, .refining: tool?.stage = .coarse
        case .writing: tool?.stage = .refined
        default: break
        }
        if session == .opening { session = .closed }
        return [.cancel, session == .ready ? .idle : .close]
    }

    public mutating func resume() -> [Effect] {
        suspended = false
        return advance()
    }

    // MARK: 结果

    public mutating func opened(_ ticket: Ticket, _ failure: ObjectMaskFailure?) -> [Effect] {
        guard ticket.opening == opening, session == .opening else { return [] }
        session = .closed
        switch failure {
        case nil:
            session = .ready
            sessionPhoto = ticket.photo
        case .modelMissing:
            session = .modelMissing
            tool?.finishing = false
        case let failure?:
            return fail(failure)
        }
        return advance()
    }

    /// `selection` 为 nil 表示什么都没选中。
    public mutating func selected(_ ticket: Ticket, _ result: Result<ObjectSelection?, ObjectMaskFailure>) -> [Effect] {
        guard ticket.opening == opening, selecting == ticket.ask else { return [] }
        selecting = nil
        guard ticket.ask == ask, tool?.stage == .asking else { return advance() }
        return accept(result, as: .coarse)
    }

    public mutating func settled(_ ticket: Ticket) -> [Effect] {
        guard isCurrent(ticket), tool?.stage == .settling else { return [] }
        tool?.stage = .refining
        return [.refine(ticket, prompt)]
    }

    public mutating func refined(_ ticket: Ticket, _ result: Result<ObjectSelection?, ObjectMaskFailure>) -> [Effect] {
        guard isCurrent(ticket), tool?.stage == .refining else { return [] }
        return accept(result, as: .refined)
    }

    /// `photo` 是现在的照片。只有正好等着这一次写入时才返回 true。
    public func mayWrite(_ ticket: Ticket, photo: ObjectMaskPhoto) -> Bool {
        isCurrent(ticket) && tool?.stage == .writing && ticket.photo == photo && !suspended
    }

    public mutating func written(_ ticket: Ticket) -> [Effect] {
        guard isCurrent(ticket), tool?.stage == .writing else { return [] }
        endTool()
        return [.idle]
    }

    /// 蒙版额度满了。选区留着，删掉别的蒙版后可以再按完成。
    public mutating func notWritten(_ ticket: Ticket) -> [Effect] {
        guard isCurrent(ticket), tool?.stage == .writing else { return [] }
        tool?.stage = .refined
        tool?.finishing = false
        notice = .stackFull
        return []
    }

    // MARK: 内部

    private var ticket: Ticket? { tool.map { Ticket(opening: opening, ask: ask, photo: $0.photo) } }

    private func isCurrent(_ ticket: Ticket) -> Bool { ticket == self.ticket }

    private mutating func endTool() {
        tool = nil
        selecting = nil
    }

    private mutating func change(_ edit: (inout [ObjectPrompt]) -> Void) -> [Effect] {
        guard var tool else { return [] }
        let refining = tool.stage == .refining
        edit(&tool.steps)
        ask += 1
        notice = nil
        tool.finishing = false
        tool.reopened = false
        tool.stalled = false
        let empty = tool.steps.last?.isEmpty ?? true
        tool.stage = empty ? .idle : .asking
        if empty { tool.shown = nil }
        self.tool = tool
        return (refining ? [.cancelRefine] : []) + advance()
    }

    private mutating func accept(_ result: Result<ObjectSelection?, ObjectMaskFailure>, as stage: Stage) -> [Effect] {
        switch result {
        case .success(let selection?):
            tool?.shown = Shown(ask: ask, selection: selection)
            tool?.stage = stage
            if stage == .refined && !selection.hasFineEdge { notice = .edgesNotRefined }
        case .success(nil):
            tool?.shown = Shown(ask: ask, selection: nil)
            tool?.stage = .idle
            tool?.finishing = false
            notice = .nothingFound
        case .failure(let failure):
            return fail(failure)
        }
        return advance()
    }

    private mutating func fail(_ failure: ObjectMaskFailure) -> [Effect] {
        guard var tool else { return [] }
        var effects: [Effect] = []
        if failure == .failed || failure == .modelMissing {  // 模型是打开以后才不见的，重开时再说
            effects = session == .ready ? [.close] : []
            session = .closed
            if !tool.reopened {
                tool.reopened = true
                tool.stage = prompt.isEmpty ? .idle : tool.shown?.ask == ask ? .coarse : .asking
                self.tool = tool
                return effects + advance()
            }
        }
        tool.finishing = false
        tool.stage = .idle
        tool.stalled = session == .closed
        self.tool = tool
        switch failure {
        case .failed, .modelMissing: notice = .failed
        case .outOfMemory: notice = .outOfMemory
        case .maskTooLarge: notice = .maskTooLarge
        case .cancelled: break
        case .unsupported:
            endTool()
            session = .closed
            notice = .unsupported
            return [.close]
        }
        return effects
    }

    /// 决定下一步做什么。每次状态变化后都调用，所以不会有哪条路走到一半停下。
    private mutating func advance() -> [Effect] {
        guard var tool, !suspended else { return [] }
        if session == .closed {
            guard !tool.stalled else { return [] }
            opening += 1
            session = .opening
            selecting = nil
            return ticket.map { [.open($0)] } ?? []
        }
        guard session == .ready, let ticket else { return [] }
        let effect: Effect
        switch (tool.stage, tool.finishing) {
        case (.asking, _):
            guard selecting == nil else { return [] }
            selecting = ask
            return [.select(ticket, prompt)]
        case (.coarse, false):
            tool.stage = .settling
            effect = .settle(ticket)
        case (.coarse, true), (.settling, true):
            tool.stage = .refining
            effect = .refine(ticket, prompt)
        case (.refined, true):
            guard let selection = tool.shown?.selection else { return [] }
            tool.stage = .writing
            effect = .write(ticket, selection)
        default:
            return []
        }
        self.tool = tool
        return [effect]
    }
}
