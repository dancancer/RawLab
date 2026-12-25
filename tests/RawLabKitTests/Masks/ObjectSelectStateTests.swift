import CoreGraphics
import XCTest
@testable import RawLabKit

/// 每张蒙版的 source 里写着它是哪次会话、哪张照片、哪个提示的结果，测试才看得出有没有张冠李戴。
private func answer(_ ticket: ObjectSelectState.Ticket, _ prompt: ObjectPrompt, fineEdge: Bool? = nil) -> ObjectSelection {
    let coverage = Data([255, 0])  // 左半边选中，右半边没有
    let label = "\(ticket.opening)/\(ticket.photo.revision.uuidString.prefix(8))/\(prompt.points.count)/\(prompt.box.map { "\($0.minX)" } ?? "-")/\(fineEdge.map(String.init) ?? "coarse")"
    return ObjectSelection(raster: LocalMaskRaster(width: 2, height: 1, data: "eA==", source: label)!, coverage: coverage, hasFineEdge: fineEdge ?? false)
}

private func photo(_ lens: LensCorrectionSettings = .init(), revision: UUID = UUID(), x3f: X3fMode = .normal) -> ObjectMaskPhoto {
    ObjectMaskPhoto(revision: revision, lens: SubjectMaskLensMark(lens, correctionAvailable: true), x3fMode: x3f)
}

final class ObjectSelectStateTests: XCTestCase {
    private typealias State = ObjectSelectState
    private typealias Effect = ObjectSelectState.Effect
    private typealias Ticket = ObjectSelectState.Ticket

    private let here = photo()
    private let box = CGRect(x: 0.125, y: 0.25, width: 0.25, height: 0.5)
    private var state = State()

    override func setUp() { state = State() }

    // MARK: 工具

    private func ticket(_ effects: [Effect], file: StaticString = #filePath, line: UInt = #line) -> Ticket {
        for effect in effects {
            switch effect {
            case .open(let ticket), .select(let ticket, _), .settle(let ticket), .refine(let ticket, _), .write(let ticket, _): return ticket
            case .cancelRefine, .cancel, .idle, .close: break
            }
        }
        XCTFail("no request in \(effects)", file: file, line: line)
        return Ticket(opening: -1, ask: -1, photo: here)
    }

    /// 打开工具并装好会话。
    private func openTool() {
        let opening = ticket(state.open(here))
        XCTAssertEqual(state.opened(opening, nil), [])
    }

    /// 答完最后一个请求的 select，返回停手计时用的编号。
    @discardableResult
    private func answerSelect(_ effects: [Effect]) -> Ticket {
        let asked = ticket(effects)
        let next = state.selected(asked, .success(answer(asked, state.prompt)))
        XCTAssertEqual(next, state.isFinishing ? [.refine(asked, state.prompt)] : [.settle(asked)])
        return asked
    }

    private func refineNow(_ asked: Ticket, fineEdge: Bool = true) -> [Effect] {
        XCTAssertEqual(state.settled(asked), [.refine(asked, state.prompt)])
        return state.refined(asked, .success(answer(asked, state.prompt, fineEdge: fineEdge)))
    }

    // MARK: 3.3 的每一行

    func testOpeningTheToolOpensOneSession() {
        let effects = state.open(here)
        XCTAssertEqual(effects, [.open(ticket(effects))])
        XCTAssertEqual(state.hint(slow: true), .preparing)
        XCTAssertEqual(state.open(here), [], "the tool is open already")
        XCTAssertEqual(state.opened(ticket(effects), nil), [], "nothing drawn, nothing to ask")
        XCTAssertEqual(state.hint(slow: true), .draw)
        XCTAssertFalse(state.canFinish)
        XCTAssertFalse(state.canStepBack)
    }

    func testAPromptDrawnWhilePreparingIsAskedAfterwards() {
        let opening = ticket(state.open(here))
        XCTAssertEqual(state.draw(box), [], "no session to ask yet")
        XCTAssertEqual(state.click(x: 0.5, y: 0.5), [])
        XCTAssertTrue(state.canFinish)
        XCTAssertEqual(state.hint(slow: false), .preparing)
        XCTAssertEqual(state.hint(slow: true), .finding)
        let effects = state.opened(opening, nil)
        XCTAssertEqual(effects, [.select(ticket(effects), ObjectPrompt(box: box, points: [.init(x: 0.5, y: 0.5, add: true)]))], "only the last step")
    }

    func testAMissingModelWaitsForTheDownload() {
        let opening = ticket(state.open(here))
        _ = state.draw(box)
        XCTAssertEqual(state.opened(opening, .modelMissing), [])
        XCTAssertEqual(state.hint(slow: true), .modelMissing)
        XCTAssertFalse(state.canFinish)
        let again = state.modelInstalled()
        XCTAssertEqual(ticket(again).opening, opening.opening + 1)
        XCTAssertEqual(state.prompt.box, box, "what was drawn is still there")
        XCTAssertEqual(state.opened(ticket(again), nil), [.select(ticket(again), state.prompt)])

        state = State()
        _ = state.opened(ticket(state.open(here)), .modelMissing)
        _ = state.cancel()
        XCTAssertEqual(state.modelInstalled(), [], "the tool was closed in the meantime")
    }

    func testEveryChangeOfThePromptAsksAnew() {
        openTool()
        let first = answerSelect(state.draw(box))
        XCTAssertEqual(state.selection, answer(first, state.prompt))
        XCTAssertEqual(state.hint(slow: true), .correct)
        XCTAssertEqual(state.settled(first), [.refine(first, state.prompt)])

        let add = state.click(x: 0.9, y: 0.5)
        XCTAssertEqual(add, [.cancelRefine, .select(ticket(add), ObjectPrompt(box: box, points: [.init(x: 0.9, y: 0.5, add: true)]))])
        XCTAssertGreaterThan(ticket(add).ask, first.ask)
        XCTAssertEqual(state.selection, answer(first, ObjectPrompt(box: box)), "the old selection stays until the new one is there")
        answerSelect(add)
        answerSelect(state.click(x: 0.1, y: 0.5))
        XCTAssertEqual(state.prompt.points.map(\.add), [true, false], "a click inside the selection removes")

        answerSelect(state.click(x: 0.9, y: 0.5, hit: 0))
        XCTAssertEqual(state.prompt.points.map(\.add), [false], "a click on a point takes it away")
        answerSelect(state.stepBack())
        XCTAssertEqual(state.prompt.points.map(\.add), [true, false])

        answerSelect(state.draw(CGRect(x: 0.5, y: 0.5, width: 0.2, height: 0.2)))
        XCTAssertEqual(state.prompt.points, [], "a new box starts again")
        answerSelect(state.stepBack())
        XCTAssertEqual(state.prompt, ObjectPrompt(box: box, points: [.init(x: 0.9, y: 0.5, add: true), .init(x: 0.1, y: 0.5, add: false)]))
        for _ in 0..<4 { _ = state.stepBack() }
        XCTAssertFalse(state.canStepBack)
        XCTAssertNil(state.selection)
        XCTAssertEqual(state.hint(slow: true), .draw)
        XCTAssertEqual(state.stepBack(), [])
    }

    func testRemovingTheLastAddedPointGoesBackToTheStart() {
        openTool()
        answerSelect(state.click(x: 0.2, y: 0.5))
        answerSelect(state.click(x: 0.1, y: 0.5))
        XCTAssertEqual(state.prompt.points.map(\.add), [true, false])
        XCTAssertEqual(state.click(x: 0.2, y: 0.5, hit: 0), [], "nothing to ask with a removing point alone")
        XCTAssertNil(state.selection)
        XCTAssertFalse(state.canFinish)
        XCTAssertEqual(state.prompt, ObjectPrompt())
        answerSelect(state.stepBack())
        XCTAssertEqual(state.prompt.points.map(\.add), [true, false], "a step back finds them again")
    }

    func testAnEmptySelection() {
        openTool()
        let asked = ticket(state.draw(box))
        _ = state.finish()
        XCTAssertEqual(state.selected(asked, .success(nil)), [])
        XCTAssertEqual(state.hint(slow: true), .notice(.nothingFound))
        XCTAssertFalse(state.isFinishing)
        XCTAssertFalse(state.canFinish)
        let next = state.click(x: 0.7, y: 0.7)
        XCTAssertEqual(next, [.select(ticket(next), ObjectPrompt(points: [.init(x: 0.7, y: 0.7, add: true)]))], "another place, without the box that found nothing")
    }

    func testRefiningStartsAfterThePause() {
        openTool()
        let asked = answerSelect(state.draw(box))
        XCTAssertEqual(refineNow(asked), [])
        XCTAssertEqual(state.selection?.hasFineEdge, true)
        XCTAssertEqual(state.settled(asked), [], "once is enough")
        XCTAssertFalse(state.mayWrite(asked, photo: here), "nobody asked for a layer")
        XCTAssertEqual(state.finish(), [.write(asked, answer(asked, state.prompt, fineEdge: true))])
    }

    func testUnrefinedEdgesAreSaidAndStaySaidAfterDone() {
        openTool()
        let asked = answerSelect(state.draw(box))
        XCTAssertEqual(refineNow(asked, fineEdge: false), [])
        XCTAssertEqual(state.hint(slow: true), .notice(.edgesNotRefined))
        _ = state.finish()
        XCTAssertEqual(state.written(asked), [.idle])
        XCTAssertEqual(state.hint(slow: true), .notice(.edgesNotRefined))
        _ = state.open(here)
        XCTAssertNil(state.notice)
    }

    func testDoneAtEveryMoment() {
        // 还在准备照片。
        let opening = ticket(state.open(here))
        _ = state.draw(box)
        XCTAssertEqual(state.finish(), [])
        XCTAssertEqual(state.hint(slow: true), .refining)
        XCTAssertFalse(state.canFinish, "once is enough")
        XCTAssertEqual(state.finish(), [])
        let asked = answerSelect(state.opened(opening, nil))
        let refined = answer(asked, state.prompt, fineEdge: true)
        XCTAssertEqual(state.refined(asked, .success(refined)), [.write(asked, refined)])
        XCTAssertTrue(state.mayWrite(asked, photo: here))
        XCTAssertFalse(state.mayWrite(asked, photo: photo()), "never into another photo")
        XCTAssertEqual(state.written(asked), [.idle])
        XCTAssertFalse(state.isOpen)
        XCTAssertFalse(state.mayWrite(asked, photo: here), "one layer for one Done")
        XCTAssertEqual(state.written(asked), [])

        // 停手计时中；会话还留着，不用再看一遍照片。
        XCTAssertEqual(state.open(here), [])
        XCTAssertEqual(state.hint(slow: true), .draw)
        let second = answerSelect(state.draw(box))
        XCTAssertEqual(state.finish(), [.refine(second, state.prompt)])
        XCTAssertEqual(state.settled(second), [], "the timer must not start a second one")

        // 正在修边缘。
        _ = state.stepBack()
        let third = answerSelect(state.draw(box))
        XCTAssertEqual(state.settled(third), [.refine(third, state.prompt)])
        XCTAssertEqual(state.finish(), [])
        XCTAssertEqual(state.refined(third, .success(refined)), [.write(third, refined)])
        // 还没写入就又点了一下：这次完成不算数。
        _ = state.click(x: 0.9, y: 0.5)
        XCTAssertFalse(state.mayWrite(third, photo: here))
        XCTAssertFalse(state.isFinishing)
    }

    func testAFullStackKeepsTheSelection() {
        openTool()
        let asked = answerSelect(state.draw(box))
        _ = refineNow(asked)
        _ = state.finish()
        XCTAssertEqual(state.notWritten(asked), [])
        XCTAssertEqual(state.hint(slow: true), .notice(.stackFull))
        XCTAssertTrue(state.canFinish)
        XCTAssertEqual(state.finish(), [.write(asked, state.selection!)])
    }

    func testAChangedPhotoStartsAgain() {
        openTool()
        let asked = answerSelect(state.draw(box))
        _ = state.finish()
        for other in [photo(.init(distortion: true), revision: here.revision), photo(revision: here.revision, x3f: .legacy)] {
            let effects = state.photoChanged(other)
            XCTAssertEqual(effects, [.cancel, .close, .open(ticket(effects))])
            XCTAssertGreaterThan(ticket(effects).opening, asked.opening)
            XCTAssertGreaterThan(ticket(effects).ask, asked.ask)
            XCTAssertEqual(ticket(effects).photo, other)
            XCTAssertNil(state.selection)
            XCTAssertFalse(state.canStepBack)
            XCTAssertFalse(state.isFinishing)
            XCTAssertEqual(state.photoChanged(other), [], "the same settings are no change")
            if other.lens != here.lens {
                XCTAssertEqual(state.hint(slow: true), .notice(.photoChanged))
            } else {
                XCTAssertEqual(state.hint(slow: true), .preparing, "nothing was selected, nothing is lost")
            }
        }
        state = State()
        XCTAssertEqual(state.photoChanged(here), [], "the tool is closed")
    }

    func testAFullStackIsSaidBeforeTheWork() {
        var state = State()
        XCTAssertEqual(state.open(here, hasRoom: false), [])
        XCTAssertFalse(state.isOpen)
        XCTAssertEqual(state.hint(slow: false), .notice(.stackFull))
        XCTAssertFalse(state.open(here).isEmpty)
        XCTAssertNil(state.notice)
    }

    func testWhichMasksComeFromObjects() {
        func stack(_ sources: String?...) -> LocalMaskStackSettings {
            LocalMaskStackSettings(layers: sources.map { source in
                let raster = LocalMaskRaster(width: 2, height: 2, data: "eNpj+N/gAAAEQQHA", source: source)!
                let component = LocalMaskComponent(id: UUID().uuidString, op: .add, enabled: true, inverted: false, opacity: 100, payload: .raster(raster))
                return LocalMaskLayer(id: UUID().uuidString, name: "", enabled: true, inverted: false, amount: 100, components: [component], adjustments: .init())
            })
        }
        XCTAssertTrue(stack("sam2.1-small/object/1;edge=vision;lens=off", nil).selectsOnlyObjects)
        XCTAssertFalse(stack("sam2.1-small/object/1;edge=vision;lens=off", "apple-vision/subject/1;lens=off").selectsOnlyObjects)
        XCTAssertFalse(stack("apple-vision/subject/1;lens=off").selectsOnlyObjects)
        XCTAssertFalse(stack().selectsOnlyObjects)
    }

    func testAKeptSessionIsOnlyUsedForTheSamePhoto() {
        openTool()
        XCTAssertEqual(state.cancel(), [.cancel, .idle])
        XCTAssertEqual(state.open(here), [])
        _ = state.cancel()
        let other = photo(.init(distortion: true), revision: here.revision)
        let effects = state.open(other)
        XCTAssertEqual(effects, [.open(ticket(effects))])
        XCTAssertEqual(ticket(effects).photo, other)
    }

    func testBackgroundKeepsTheStepsAndGoesOn() {
        let opening = ticket(state.open(here))
        XCTAssertEqual(state.suspend(), [.cancel, .close])
        XCTAssertEqual(state.opened(opening, .cancelled), [], "the interrupted one")
        let again = state.resume()
        XCTAssertEqual(ticket(again).opening, opening.opening + 1)
        _ = state.opened(ticket(again), nil)

        // 正在识别。
        let asked = ticket(state.draw(box))
        XCTAssertEqual(state.suspend(), [.cancel, .idle])
        XCTAssertEqual(state.suspend(), [])
        XCTAssertEqual(state.selected(asked, .failure(.cancelled)), [])
        let resumed = state.resume()
        XCTAssertEqual(resumed, [.select(ticket(resumed), ObjectPrompt(box: box))])

        // 按了完成，正在修边缘。
        let shown = answerSelect(resumed)
        XCTAssertEqual(state.finish(), [.refine(shown, state.prompt)])
        _ = state.suspend()
        XCTAssertNotNil(state.selection)
        let refine = state.resume()
        XCTAssertEqual(refine, [.refine(ticket(refine), state.prompt)])
        XCTAssertEqual(state.refined(shown, .failure(.cancelled)), [], "the interrupted one answers late")
        XCTAssertTrue(state.isFinishing)
        let fine = answer(ticket(refine), state.prompt, fineEdge: true)
        XCTAssertEqual(state.refined(ticket(refine), .success(fine)), [.write(ticket(refine), fine)])

        // 等着写入。
        _ = state.suspend()
        XCTAssertFalse(state.mayWrite(ticket(refine), photo: here))
        let write = state.resume()
        XCTAssertEqual(write, [.write(ticket(write), fine)])
        XCTAssertTrue(state.mayWrite(ticket(write), photo: here))
        _ = state.written(ticket(write))
        XCTAssertEqual(state.suspend(), [.cancel, .idle], "the kept session gives its memory back, too")
        XCTAssertEqual(state.resume(), [])
        XCTAssertEqual(state.open(here), [])

        // 回来以后还能补点。
        answerSelect(state.draw(box))
        _ = state.suspend()
        XCTAssertEqual(state.click(x: 0.9, y: 0.5), [])
        answerSelect(state.resume())
        XCTAssertEqual(state.prompt.points.count, 1)
    }

    func testAFailureOpensOnceMoreAndThenSaysSo() {
        openTool()
        let asked = ticket(state.draw(box))
        let again = state.selected(asked, .failure(.failed))
        XCTAssertEqual(again, [.close, .open(ticket(again))])
        XCTAssertEqual(state.hint(slow: true), .finding, "no message yet")
        let second = state.opened(ticket(again), nil)
        XCTAssertEqual(second, [.select(ticket(second), ObjectPrompt(box: box))])
        XCTAssertEqual(state.selected(ticket(second), .failure(.failed)), [.close])
        XCTAssertEqual(state.hint(slow: true), .notice(.failed))
        XCTAssertFalse(state.canFinish)
        let next = state.draw(box)
        XCTAssertEqual(next, [.open(ticket(next))], "the next action tries again")

        // 打开时就失败。
        state = State()
        let first = ticket(state.open(here))
        let retry = state.opened(first, .failed)
        XCTAssertEqual(retry, [.open(ticket(retry))])
        XCTAssertEqual(state.opened(ticket(retry), .failed), [])
        XCTAssertEqual(state.hint(slow: true), .notice(.failed))

        // 修边缘时失败：选区留着，完成接着做。
        state = State()
        openTool()
        let shown = answerSelect(state.draw(box))
        _ = state.finish()
        let reopened = state.refined(shown, .failure(.failed))
        XCTAssertEqual(reopened, [.close, .open(ticket(reopened))])
        XCTAssertTrue(state.isFinishing)
        XCTAssertEqual(state.opened(ticket(reopened), nil), [.refine(ticket(reopened), state.prompt)])
        XCTAssertEqual(state.refined(ticket(reopened), .failure(.failed)), [.close])
        XCTAssertFalse(state.isFinishing)
        XCTAssertNotNil(state.selection)
        let done = state.finish()
        XCTAssertEqual(done, [.open(ticket(done))], "pressing Done again tries again")
    }

    func testTheOtherFailures() {
        for (failure, notice) in [(ObjectMaskFailure.outOfMemory, ObjectSelectState.Notice.outOfMemory), (.maskTooLarge, .maskTooLarge)] {
            state = State()
            openTool()
            let asked = answerSelect(state.draw(box))
            _ = state.finish()
            XCTAssertEqual(state.refined(asked, .failure(failure)), [])
            XCTAssertEqual(state.hint(slow: true), .notice(notice))
            XCTAssertNotNil(state.selection)
            XCTAssertTrue(state.canStepBack)
            XCTAssertEqual(state.finish(), [.refine(asked, state.prompt)], "the session is still good")
        }
        state = State()
        XCTAssertEqual(state.opened(ticket(state.open(here)), .outOfMemory), [])
        XCTAssertEqual(state.hint(slow: true), .notice(.outOfMemory))
        let next = state.draw(box)
        XCTAssertEqual(next, [.open(ticket(next))])

        XCTAssertEqual(state.opened(ticket(next), .unsupported), [.close])
        XCTAssertFalse(state.isOpen)
        XCTAssertEqual(state.hint(slow: true), .notice(.unsupported))

        state = State()
        openTool()
        XCTAssertEqual(state.selected(ticket(state.draw(box)), .failure(.cancelled)), [])
        XCTAssertNil(state.notice)
    }

    func testLeavingClosesTheSession() {
        XCTAssertEqual(state.leave(), [], "nothing to close")
        openTool()
        let asked = answerSelect(state.draw(box))
        _ = state.finish()
        XCTAssertEqual(state.leave(), [.cancel, .close])
        XCTAssertFalse(state.isOpen)
        XCTAssertEqual(state.refined(asked, .success(answer(asked, ObjectPrompt(box: box)))), [])
        XCTAssertFalse(state.mayWrite(asked, photo: here))
        XCTAssertFalse(state.open(here).isEmpty, "the next one looks at the photo again")
        XCTAssertEqual(state.cancel(), [.cancel, .close], "an unfinished opening is of no use")
        XCTAssertEqual(state.cancel(), [])
    }

    // MARK: 迟到的结果（设计第 10 节）

    func testLateAnswersNeverReplaceNewOnes() {
        // 框、加点甲、退一步、加点乙，甲的结果晚到。
        openTool()
        answerSelect(state.draw(box))
        let first = state.click(x: 0.9, y: 0.1)
        XCTAssertEqual(state.stepBack(), [], "one question at a time")
        XCTAssertEqual(state.click(x: 0.9, y: 0.9), [])
        let second = state.selected(ticket(first), .success(answer(ticket(first), ObjectPrompt())))
        XCTAssertEqual(second, [.select(ticket(second), ObjectPrompt(box: box, points: [.init(x: 0.9, y: 0.9, add: true)]))])
        XCTAssertEqual(state.selection?.raster.source?.split(separator: "/")[2], "0", "the answer for the first point is not shown")
        answerSelect(second)

        // 改镜头后旧会话的结果晚到。
        let old = ticket(state.click(x: 0.9, y: 0.5))
        let opening = state.photoChanged(photo(.init(distortion: true), revision: here.revision))
        XCTAssertEqual(state.selected(old, .success(answer(old, ObjectPrompt()))), [])
        XCTAssertNil(state.selection)
        _ = state.opened(ticket(opening), nil)
        let new = ticket(state.draw(box))
        XCTAssertEqual(state.selected(old, .success(answer(old, ObjectPrompt()))), [])
        XCTAssertNil(state.selection)

        // 出错重开后旧会话的结果晚到。
        let again = state.selected(new, .failure(.failed))
        XCTAssertEqual(state.selected(new, .success(answer(new, ObjectPrompt()))), [])
        _ = state.opened(ticket(again), nil)
        XCTAssertEqual(state.selected(new, .success(answer(new, ObjectPrompt()))), [])
        XCTAssertEqual(state.refined(new, .success(answer(new, ObjectPrompt()))), [])
        XCTAssertEqual(state.opened(new, nil), [])
        XCTAssertNil(state.selection)
    }

    func testALateRefinementDoesNotReplaceANewSelection() {
        openTool()
        let old = answerSelect(state.draw(box))
        _ = state.settled(old)
        let new = answerSelect(state.click(x: 0.9, y: 0.5))
        XCTAssertEqual(state.refined(old, .success(answer(old, ObjectPrompt(), fineEdge: true))), [])
        XCTAssertEqual(state.selection, answer(new, state.prompt))
        _ = state.settled(new)
        XCTAssertEqual(state.refined(old, .success(answer(old, ObjectPrompt(), fineEdge: true))), [])
        XCTAssertEqual(state.selection, answer(new, state.prompt), "nor while the new one is being refined")
        // 退回到同一个提示，编号也已经不同。
        let back = answerSelect(state.stepBack())
        XCTAssertNotEqual(back.ask, old.ask)
        XCTAssertEqual(state.settled(old), [])
        XCTAssertEqual(state.refined(old, .success(answer(old, ObjectPrompt(), fineEdge: true))), [])
        XCTAssertEqual(state.selection?.hasFineEdge, false)
    }

    // MARK: 点和提示

    func testPoints() {
        openTool()
        answerSelect(state.draw(box))
        for index in 0..<ObjectPrompt.maxPoints {
            XCTAssertEqual(state.hint(slow: true), index < 3 ? .correct : .stillWrong)
            answerSelect(state.click(x: 0.9, y: 0.5))
        }
        XCTAssertEqual(state.click(x: 0.9, y: 0.5), [])
        XCTAssertEqual(state.hint(slow: true), .notice(.tooManyPoints))
        XCTAssertEqual(state.prompt.points.count, ObjectPrompt.maxPoints)
        XCTAssertTrue(state.canFinish)
        answerSelect(state.click(x: 0.9, y: 0.5, hit: 4))
        XCTAssertEqual(state.prompt.points.count, ObjectPrompt.maxPoints - 1)
        XCTAssertEqual(state.draw(CGRect(x: 1.2, y: 0, width: 0.1, height: 0.1)), [], "a box beside the photo")
        XCTAssertEqual(ObjectPrompt.Point(x: -0.2, y: 1.5, add: true), .init(x: 0, y: 1, add: true))
    }

    func testAPointIsInsideWhereTheMaskIsHalfSelected() {
        let raster = LocalMaskRaster(width: 2, height: 2, data: "eA==", rect: LocalMaskRasterRect(edges: [0.5, 0, 1, 0.5])!)!
        let selection = ObjectSelection(raster: raster, coverage: Data([128, 127, 0, 255]), hasFineEdge: true)
        XCTAssertTrue(selection.contains(x: 0.5, y: 0))
        XCTAssertFalse(selection.contains(x: 0.8, y: 0.1), "less than half")
        XCTAssertFalse(selection.contains(x: 0.6, y: 0.4))
        XCTAssertTrue(selection.contains(x: 1, y: 0.5))
        XCTAssertFalse(selection.contains(x: 0.4, y: 0.1), "outside of the stored part")
        XCTAssertFalse(selection.contains(x: 0.6, y: 0.6))
    }

    func testRoomForAnObject() {
        func stack(_ count: Int, side: Int, characters: Int) -> LocalMaskStackSettings {
            let raster = LocalMaskRaster(width: side, height: side, data: String(repeating: "A", count: characters))!
            return .init(layers: (0..<count).map {
                LocalMaskLayer(id: "\($0)", components: [LocalMaskComponent(id: "c\($0)", payload: .raster(raster))])
            })
        }
        XCTAssertTrue(LocalMaskStackSettings().hasRoomForObjectMask)
        XCTAssertTrue(stack(15, side: 64, characters: 10).hasRoomForObjectMask)
        XCTAssertFalse(stack(16, side: 64, characters: 10).hasRoomForObjectMask, "no layer left")
        XCTAssertFalse(stack(2, side: 2048, characters: 10).hasRoomForObjectMask, "no pixels left")
        XCTAssertFalse(stack(3, side: 64, characters: 215_000).hasRoomForObjectMask, "no characters left")
        XCTAssertEqual(stack(1, side: 64, characters: 10).freeRasterBudget.pixels, LocalMaskLimits.maxTotalRasterPixels - 64 * 64)
    }
}

/// 随机操作，结果随机地晚到、失败。识别由一个串行队列做，和真的客户端一样。
final class ObjectSelectStateRandomTests: XCTestCase {
    private typealias State = ObjectSelectState

    private struct Client {
        var state = State()
        var photo = RawLabKitTests.photo()
        var layers: [(photo: ObjectMaskPhoto, selection: ObjectSelection)] = []
        var history = 0
        var session: Int?  // 开着的会话是第几次打开的
        var queue: [State.Effect] = []
        var timers: [State.Ticket] = []
        var writes: [(State.Ticket, ObjectSelection)] = []
        var prompts: [Int: ObjectPrompt] = [:]
        var cancelled = Set<Int>()  // 被取消的请求在队列里的编号
        var numbers: [Int] = []
        var nextNumber = 0
        var touching = false
        var mail: [(inout State) -> [State.Effect]] = []  // 识别完了，还没有送到主线程的结果

        mutating func deliver() {
            guard !mail.isEmpty else { return }
            perform(mail.removeFirst()(&state))
        }

        mutating func perform(_ effects: [State.Effect]) {
            for effect in effects {
                switch effect {
                case .settle(let ticket): timers.append(ticket)
                case .write(let ticket, let selection): writes.append((ticket, selection))
                case .cancel: cancelled.formUnion(numbers)
                case .cancelRefine:
                    for (item, number) in zip(queue, numbers) { if case .refine = item { cancelled.insert(number) } }
                case .open, .select, .refine, .idle, .close:
                    if case .select(let ticket, let prompt) = effect { prompts[ticket.ask] = prompt }
                    if case .refine(let ticket, let prompt) = effect { prompts[ticket.ask] = prompt }
                    queue.append(effect)
                    numbers.append(nextNumber)
                    nextNumber += 1
                }
            }
        }
    }

    private func runNext(_ client: inout Client, _ random: inout SplitMix, broken: Bool) {
        guard !client.queue.isEmpty else { return }
        let effect = client.queue.removeFirst(), number = client.numbers.removeFirst()
        let cancelled = client.cancelled.remove(number) != nil
        let luck = random.next() % 100
        let failure: ObjectMaskFailure? = cancelled ? .cancelled : !broken || luck >= 12 ? nil
            : luck < 6 ? .failed : luck < 8 ? .outOfMemory : luck < 10 ? .maskTooLarge : luck < 11 ? .modelMissing : .unsupported
        switch effect {
        case .open(let ticket):
            client.session = failure == nil ? ticket.opening : nil
            client.mail.append { $0.opened(ticket, failure) }
        case .select(let ticket, let prompt):
            if !cancelled { XCTAssertEqual(client.session, ticket.opening, "asked a session that is not open") }
            let found: ObjectSelection? = broken && random.next() % 10 == 0 ? nil : answer(ticket, prompt)
            let result: Result<ObjectSelection?, ObjectMaskFailure> = failure.map(Result.failure) ?? .success(found)
            client.mail.append { $0.selected(ticket, result) }
        case .refine(let ticket, let prompt):
            if !cancelled { XCTAssertEqual(client.session, ticket.opening, "refined in a session that is not open") }
            let result: Result<ObjectSelection?, ObjectMaskFailure> = failure.map(Result.failure) ?? .success(answer(ticket, prompt, fineEdge: random.next() % 4 > 0))
            client.mail.append { $0.refined(ticket, result) }
        case .close: client.session = nil
        case .idle, .cancel, .cancelRefine, .settle, .write: break
        }
    }

    private func tryToWrite(_ client: inout Client) {
        guard !client.writes.isEmpty, !client.touching else { return }
        let (ticket, selection) = client.writes.removeFirst()
        guard client.state.mayWrite(ticket, photo: client.photo) else { return }
        XCTAssertTrue(client.state.isFinishing)
        XCTAssertEqual(client.state.selection, selection)
        if client.layers.count >= LocalMaskLimits.maxLayers { return client.perform(client.state.notWritten(ticket)) }
        client.layers.append((client.photo, selection))
        client.history += 1
        client.perform(client.state.written(ticket))
        XCTAssertFalse(client.state.isOpen)
        XCTAssertFalse(client.state.mayWrite(ticket, photo: client.photo))
    }

    private func check(_ client: inout Client, step: Int) {
        guard let selection = client.state.selection else { return }
        let label = selection.raster.source!
        XCTAssertTrue(label.contains("/\(client.photo.revision.uuidString.prefix(8))/"), "step \(step): a mask of another photo")
        // 识别完了，显示的就必须是现在这个提示的结果。
        if !client.state.isFinding, client.state.canFinish || client.state.isFinishing {
            let parts = label.split(separator: "/")
            XCTAssertEqual(parts[2], "\(client.state.prompt.points.count)", "step \(step): an old answer is shown")
            XCTAssertEqual(String(parts[3]), client.state.prompt.box.map { "\($0.minX)" } ?? "-", "step \(step): an old answer is shown")
        }
    }

    func testRandomSeries() {
        for seed in 1...20 {
            var random = SplitMix(state: UInt64(seed)), client = Client(), dones = 0, cancels = 0
            for step in 0..<2_000 {
                let layers = client.layers.count, history = client.history
                let x = Double(random.next() % 1000) / 1000, y = Double(random.next() % 1000) / 1000
                switch random.next() % 100 {
                case 0..<8: client.perform(client.state.open(client.photo))
                case 8..<20: client.perform(client.state.draw(CGRect(x: x * 0.9, y: y * 0.9, width: 0.1, height: 0.1)))
                case 20..<36:
                    let hit = random.next() % 5 == 0 ? Int(random.next() % 4) : nil
                    client.perform(client.state.click(x: x, y: y, hit: hit))
                case 36..<40: client.perform(client.state.stepBack())
                case 40..<48:
                    dones += client.state.canFinish ? 1 : 0
                    client.perform(client.state.finish())
                case 48..<50:
                    guard client.state.isOpen else { break }
                    client.perform(client.state.cancel())
                    XCTAssertFalse(client.state.isOpen)
                    XCTAssertNil(client.state.selection)
                    XCTAssertNil(client.state.notice)
                    XCTAssertEqual(client.layers.count, layers)
                    cancels += 1
                case 50:
                    client.photo = photo(.init(distortion: random.next() % 2 == 0), revision: client.photo.revision)
                    client.perform(client.state.photoChanged(client.photo))
                case 51:
                    client.photo = photo()
                    client.perform(client.state.leave())
                case 52: client.perform(client.state.suspend())
                case 53..<56: client.perform(client.state.resume())
                case 56: client.perform(client.state.modelInstalled())
                case 57..<60: client.touching.toggle()
                case 60..<72: if !client.timers.isEmpty { client.perform(client.state.settled(client.timers.remove(at: Int(random.next() % UInt64(client.timers.count))))) }
                case 72..<80: tryToWrite(&client)
                case 80..<90: client.deliver()
                default: runNext(&client, &random, broken: seed % 2 == 0)
                }
                XCTAssertLessThanOrEqual(client.layers.count, layers + 1)
                XCTAssertEqual(client.layers.count - layers, client.history - history, "one undo step for each layer")
                if client.layers.count > 12 { client.layers.removeAll(); client.history = 0 }
                check(&client, step: step)
                if testRun?.failureCount ?? 0 > 0 { return XCTFail("seed \(seed), step \(step)") }
            }
            XCTAssertGreaterThan(dones, 20)
            XCTAssertGreaterThan(cancels, 5)

            // 不管停在哪里，接下来都能正常选一个物体，恰好多一层，会话不留模型。
            client.touching = false
            client.perform(client.state.resume())
            client.perform(client.state.modelInstalled())
            client.perform(client.state.cancel())
            client.perform(client.state.open(client.photo))
            client.perform(client.state.draw(CGRect(x: 0.25, y: 0.25, width: 0.25, height: 0.25)))
            client.perform(client.state.finish())
            let layers = client.layers.count
            for _ in 0..<500 where client.state.isOpen {
                runNext(&client, &random, broken: false)
                client.deliver()
                tryToWrite(&client)
            }
            XCTAssertFalse(client.state.isOpen, "seed \(seed): Done got stuck")
            XCTAssertEqual(client.layers.count, layers + 1)
            for _ in 0..<100 {
                runNext(&client, &random, broken: false)
                client.deliver()
            }
            client.timers.forEach { XCTAssertEqual(client.state.settled($0), []) }
            tryToWrite(&client)
            XCTAssertEqual(client.layers.count, layers + 1)
            XCTAssertEqual(client.layers.last?.photo, client.photo)
        }
    }
}

private struct SplitMix {
    var state: UInt64
    mutating func next() -> UInt64 {
        state &+= 0x9E37_79B9_7F4A_7C15
        var z = state
        z = (z ^ (z >> 30)) &* 0xBF58_476D_1CE4_E5B9
        z = (z ^ (z >> 27)) &* 0x94D0_49BB_1331_11EB
        return z ^ (z >> 31)
    }
}
