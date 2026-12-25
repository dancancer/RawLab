import CoreGraphics
import Foundation
import XCTest
@testable import RawLabKit

final class ObjectSelectScenarioTests: XCTestCase {
    private struct Fixture: Decodable {
        let schemaVersion: Int
        let inside: Inside
        let scenarios: [Scenario]
    }
    private struct Inside: Decodable {
        let width, height: Int
        let rect: [Double]
        let coverage: [UInt8]
        let points: [[Double]]
    }
    private struct Scenario: Decodable {
        let id: String
        let steps: [Step]
    }
    private enum Event: String, Decodable, CaseIterable, Hashable {
        case open, draw, click, stepBack, finish, cancel, leave, photoChanged, modelInstalled
        case suspend, resume, opened, selected, settled, refined, mayWrite, written, notWritten
    }
    private struct Step: Decodable {
        let event: Event
        let photo: String?
        let hasRoom: Bool?
        let drag, at: [Double]?
        let hit, times: Int?
        let ticket, result: String?
        let effects: [String]?
        let tool: String
        let hint, slowHint, mask: String?
        let can: [String]?
        let box: [Double]?
        let points: [[Double]]?
        let answer: Bool?
    }
    private struct Look: Equatable {
        let effects: [String]
        let tool: String
        let hint, slowHint: String?
        let can: [String]
        let box: [Double]?
        let points: [[Double]]
        let mask: String?
        let answer: Bool?
    }

    private static let aRevision = UUID(), bRevision = UUID()
    private static let photos: [String: ObjectMaskPhoto] = [
        "a": ObjectMaskPhoto(revision: aRevision, lens: SubjectMaskLensMark(.init(), correctionAvailable: true), x3fMode: .normal),
        "aLens": ObjectMaskPhoto(revision: aRevision, lens: SubjectMaskLensMark(.init(distortion: true), correctionAvailable: true), x3fMode: .normal),
        "aX3f": ObjectMaskPhoto(revision: aRevision, lens: SubjectMaskLensMark(.init(), correctionAvailable: true), x3fMode: .legacy),
        "b": ObjectMaskPhoto(revision: bRevision, lens: SubjectMaskLensMark(.init(), correctionAvailable: true), x3fMode: .normal),
    ]

    func testReplaySharedScenarios() throws {
        let url = RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/fixtures/object-select-v1.json")
        let fixture = try JSONDecoder().decode(Fixture.self, from: Data(contentsOf: url))
        XCTAssertEqual(fixture.schemaVersion, 1)
        try verifyInside(fixture.inside)

        var seenIDs = Set<String>()
        var seenEvents = Set<Event>()
        for scenario in fixture.scenarios {
            XCTAssertTrue(seenIDs.insert(scenario.id).inserted, "duplicate scenario id: \(scenario.id)")
            try replay(scenario, seenEvents: &seenEvents)
        }
        XCTAssertEqual(seenEvents, Set(Event.allCases), "missing events: \(Set(Event.allCases).subtracting(seenEvents))")
    }

    private func verifyInside(_ inside: Inside) throws {
        let rect = try XCTUnwrap(LocalMaskRasterRect(edges: inside.rect))
        let raster = try XCTUnwrap(LocalMaskRaster(width: inside.width, height: inside.height, data: "eA==", rect: rect))
        let selection = ObjectSelection(raster: raster, coverage: Data(inside.coverage), hasFineEdge: true)
        XCTAssertEqual(inside.points.count, 6)
        for point in inside.points {
            XCTAssertEqual(selection.contains(x: point[0], y: point[1]), point[2] == 1, "inside \(point)")
        }
    }

    private func replay(_ scenario: Scenario, seenEvents: inout Set<Event>) throws {
        var state = ObjectSelectState()
        var tickets: [String: ObjectSelectState.Ticket] = [:]

        for (index, step) in scenario.steps.enumerated() {
            seenEvents.insert(step.event)
            let label = "\(scenario.id), step \(index + 1)"
            let count = step.times ?? 1
            XCTAssertGreaterThanOrEqual(count, 1, label)
            var lastEffects: [String] = []
            var answer: Bool?
            for iteration in 0..<count {
                let (rawEffects, mayWriteAnswer) = try send(step, to: &state, tickets: tickets, label: label)
                let recorded = record(rawEffects, state: state, tickets: &tickets, label: label)
                if iteration > 0 { XCTAssertEqual(recorded, lastEffects, "\(label) repeat \(iteration + 1)") }
                lastEffects = recorded
                answer = mayWriteAnswer
            }
            let actual = look(state: state, effects: lastEffects, answer: answer)
            let expected = Look(effects: step.effects ?? [], tool: step.tool, hint: step.hint, slowHint: step.slowHint,
                                can: step.can ?? [], box: step.box, points: step.points ?? [], mask: step.mask, answer: step.answer)
            XCTAssertEqual(actual, expected, "\(label)\nactual: \(jsonLine(step: step, look: actual))")
        }
    }

    private func send(_ step: Step, to state: inout ObjectSelectState,
                      tickets: [String: ObjectSelectState.Ticket], label: String) throws -> ([ObjectSelectState.Effect], Bool?) {
        func photo() throws -> ObjectMaskPhoto { try XCTUnwrap(step.photo.flatMap { Self.photos[$0] }, "\(label): photo") }
        func ticket() throws -> ObjectSelectState.Ticket { try XCTUnwrap(step.ticket.flatMap { tickets[$0] }, "\(label): unknown ticket \(step.ticket ?? "nil")") }
        switch step.event {
        case .open: return (try state.open(photo(), hasRoom: step.hasRoom ?? true), nil)
        case .draw:
            let drag = try XCTUnwrap(step.drag, "\(label): drag")
            return (state.draw(CGRect(x: drag[0], y: drag[1], width: drag[2] - drag[0], height: drag[3] - drag[1])), nil)
        case .click:
            let point = try XCTUnwrap(step.at, "\(label): at")
            return (state.click(x: point[0], y: point[1], hit: step.hit), nil)
        case .stepBack: return (state.stepBack(), nil)
        case .finish: return (state.finish(), nil)
        case .cancel: return (state.cancel(), nil)
        case .leave: return (state.leave(), nil)
        case .photoChanged: return (try state.photoChanged(photo()), nil)
        case .modelInstalled: return (state.modelInstalled(), nil)
        case .suspend: return (state.suspend(), nil)
        case .resume: return (state.resume(), nil)
        case .opened: return (try state.opened(ticket(), openFailure(step.result, label: label)), nil)
        case .selected: return (try state.selected(ticket(), selectionResult(step.result, label: label)), nil)
        case .settled: return (try state.settled(ticket()), nil)
        case .refined: return (try state.refined(ticket(), selectionResult(step.result, label: label)), nil)
        case .mayWrite: return ([], try state.mayWrite(ticket(), photo: photo()))
        case .written: return (try state.written(ticket()), nil)
        case .notWritten: return (try state.notWritten(ticket()), nil)
        }
    }

    private func record(_ effects: [ObjectSelectState.Effect], state: ObjectSelectState,
                        tickets: inout [String: ObjectSelectState.Ticket], label: String) -> [String] {
        func name(_ ticket: ObjectSelectState.Ticket) -> String {
            let photo = Self.photos.first { $0.value == ticket.photo }?.key ?? "?"
            let id = "\(photo).\(ticket.opening).\(ticket.ask)"
            tickets[id] = ticket
            return id
        }
        return effects.map { effect in
            switch effect {
            case .open(let ticket): return "open \(name(ticket))"
            case .select(let ticket, let prompt):
                XCTAssertEqual(prompt, state.prompt, "\(label): select prompt")
                return "select \(name(ticket))"
            case .settle(let ticket): return "settle \(name(ticket))"
            case .refine(let ticket, let prompt):
                XCTAssertEqual(prompt, state.prompt, "\(label): refine prompt")
                return "refine \(name(ticket))"
            case .write(let ticket, let selection): return "write \(name(ticket)) \(selection.raster.source ?? "")"
            case .cancelRefine: return "cancelRefine"
            case .cancel: return "cancel"
            case .idle: return "idle"
            case .close: return "close"
            }
        }
    }

    private func look(state: ObjectSelectState, effects: [String], answer: Bool?) -> Look {
        let hint = hintName(state.hint(slow: false))
        let slow = hintName(state.hint(slow: true))
        let can = (state.canStepBack ? ["stepBack"] : []) + (state.canFinish ? ["finish"] : [])
        return Look(
            effects: effects,
            tool: state.isFinishing ? "finishing" : state.isOpen ? "open" : "closed",
            hint: hint,
            slowHint: slow == hint ? nil : slow,
            can: can,
            box: state.prompt.box.map { [$0.minX, $0.minY, $0.maxX, $0.maxY] },
            points: state.prompt.points.map { [$0.x, $0.y, $0.add ? 1 : 0] },
            mask: state.selection?.raster.source,
            answer: answer
        )
    }

    private func openFailure(_ raw: String?, label: String) throws -> ObjectMaskFailure? {
        let text = try XCTUnwrap(raw, "\(label): result")
        if text == "ready" { return nil }
        return try XCTUnwrap(failure(text), "\(label): unknown opened result \(text)")
    }

    private func selectionResult(_ raw: String?, label: String) throws -> Result<ObjectSelection?, ObjectMaskFailure> {
        let text = try XCTUnwrap(raw, "\(label): result")
        if text == "nothing" { return .success(nil) }
        if let fail = failure(text) { return .failure(fail) }
        XCTAssertNotEqual(text, "ready", "\(label): unexpected ready")
        let raster = try XCTUnwrap(LocalMaskRaster(width: 2, height: 1, data: "eA==", source: text))
        return .success(ObjectSelection(raster: raster, coverage: Data([255, 0]), hasFineEdge: text.hasPrefix("fine")))
    }

    private func failure(_ raw: String) -> ObjectMaskFailure? {
        switch raw {
        case "modelMissing": return .modelMissing
        case "unsupported": return .unsupported
        case "outOfMemory": return .outOfMemory
        case "maskTooLarge": return .maskTooLarge
        case "cancelled": return .cancelled
        case "failed": return .failed
        default: return nil
        }
    }

    private func hintName(_ hint: ObjectSelectState.Hint?) -> String? {
        switch hint {
        case nil: return nil
        case .modelMissing: return "modelMissing"
        case .preparing: return "preparing"
        case .draw: return "draw"
        case .finding: return "finding"
        case .correct: return "correct"
        case .stillWrong: return "stillWrong"
        case .refining: return "refining"
        case .notice(.nothingFound): return "nothingFound"
        case .notice(.edgesNotRefined): return "edgesNotRefined"
        case .notice(.photoChanged): return "photoChanged"
        case .notice(.tooManyPoints): return "tooManyPoints"
        case .notice(.failed): return "failed"
        case .notice(.unsupported): return "unsupported"
        case .notice(.maskTooLarge): return "maskTooLarge"
        case .notice(.outOfMemory): return "outOfMemory"
        case .notice(.stackFull): return "stackFull"
        }
    }

    private func jsonLine(step: Step, look: Look) -> String {
        var object: [String: Any] = ["event": step.event.rawValue, "tool": look.tool]
        if let photo = step.photo { object["photo"] = photo }
        if let hasRoom = step.hasRoom { object["hasRoom"] = hasRoom }
        if let drag = step.drag { object["drag"] = drag }
        if let at = step.at { object["at"] = at }
        if let hit = step.hit { object["hit"] = hit }
        if let ticket = step.ticket { object["ticket"] = ticket }
        if let result = step.result { object["result"] = result }
        if let times = step.times { object["times"] = times }
        if !look.effects.isEmpty { object["effects"] = look.effects }
        if let hint = look.hint { object["hint"] = hint }
        if let slowHint = look.slowHint { object["slowHint"] = slowHint }
        if !look.can.isEmpty { object["can"] = look.can }
        if let box = look.box { object["box"] = box }
        if !look.points.isEmpty { object["points"] = look.points }
        if let mask = look.mask { object["mask"] = mask }
        if let answer = look.answer { object["answer"] = answer }
        let data = (try? JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])) ?? Data()
        return String(decoding: data, as: UTF8.self)
    }
}
