import RawLabKit
import AppKit
import SwiftUI

@main struct MacCanvasInputTests {
    static func main() {
        setbuf(stdout, nil)
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        var origin: CGFloat?, position: CGFloat = 0, moves = 0, ended = 0
        let input = MacCanvasInput.InputView(frame: NSRect(x: 0, y: 0, width: 400, height: 240))
        input.owner = MacCanvasInput(imageRect: input.bounds, canHold: true, onHold: { _ in }, onPan: { translation in
            if origin == nil { origin = position }
            position = (origin ?? 0) + translation.width; moves += 1
        }, onPanEnd: { origin = nil; ended += 1 }, onDoubleClick: {})
        let window = NSWindow(contentRect: NSRect(x: -1000, y: -1000, width: 400, height: 240), styleMask: [.titled], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false; window.contentView = input; window.orderFront(nil)
        defer { window.contentView = nil; window.close() }
        // Seed the owner callback exactly as an in-progress native pan does.
        // Real recognizer delivery is separately verified through the visible App/CUA fixture.
        input.owner?.onPan(CGSize(width: 50, height: 0))
        MacCanvasInput.dismantleNSView(input, coordinator: ())
        guard origin == nil && ended > 0 else { print("FAIL: native teardown ends the photo pan session before another gesture"); exit(1) }
        let first = position
        input.owner?.onPan(CGSize(width: 40, height: 0)); input.owner?.onPanEnd()
        guard position > first && origin == nil else { print("FAIL: next owner pan starts at the retained focus with a fresh origin"); exit(1) }
        input.owner?.onPan(CGSize(width: 10, height: 0))
        input.cancelOperation(nil)
        guard origin == nil else { print("FAIL: native Escape/cancel ends owner pan"); exit(1) }
        input.owner?.onPan(CGSize(width: 10, height: 0))
        window.makeKey(); window.resignKey()
        guard origin == nil else { print("FAIL: native key-window resignation ends owner pan"); exit(1) }
        input.owner?.onPan(CGSize(width: 10, height: 0))
        NotificationCenter.default.post(name: NSApplication.willResignActiveNotification, object: app)
        guard origin == nil else { print("FAIL: background lifecycle ends owner pan"); exit(1) }
        let endsBeforeDismantle = ended
        MacCanvasInput.dismantleNSView(input, coordinator: ())
        guard ended > endsBeforeDismantle else { print("FAIL: dismantle cancels both before and pan sessions"); exit(1) }
        var samples: [CGPoint] = [], changes: [Double] = [], targetEnds = 0, targetCancels = 0, targetExits = 0, keys: [Double] = []
        let target = HSLTargetCanvasInput(scope: "photo-a:hue", begin: { point in
            samples.append(point)
            // 数值输入预检会结束字段焦点，画布须在预检后才接管本次拖动。
            window.makeFirstResponder(nil)
        }, change: { changes.append($0) },
            end: { targetEnds += 1 }, cancel: { targetCancels += 1 }, key: { keys.append($0); window.makeFirstResponder(nil) }, reject: {}, exit: { targetExits += 1 })
        input.configure(MacCanvasInput(imageRect: CGRect(x: -100, y: 20, width: 500, height: 200),
            excludedRects: [CGRect(x: 0, y: 20, width: 40, height: 40)], target: target,
            canHold: false, onHold: { _ in }, onPan: { _ in }, onPanEnd: {}, onDoubleClick: {}))
        func pointer(_ type: NSEvent.EventType, _ point: CGPoint) -> NSEvent {
            NSEvent.mouseEvent(with: type, location: input.convert(point, to: nil), modifierFlags: .shift,
                timestamp: 0, windowNumber: window.windowNumber, context: nil, eventNumber: 1, clickCount: 1, pressure: 1)!
        }
        let arrow = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: .shift,
            timestamp: 0, windowNumber: window.windowNumber, context: nil, characters: "", charactersIgnoringModifiers: "", isARepeat: false, keyCode: 124)!
        input.mouseDown(with: pointer(.leftMouseDown, CGPoint(x: 10, y: 30)))
        guard samples.isEmpty else { fatalError("Label overlay was sampled") }
        input.mouseDown(with: pointer(.leftMouseDown, CGPoint(x: 150, y: 120)))
        input.mouseDragged(with: pointer(.leftMouseDragged, CGPoint(x: 150, y: 80))); input.keyDown(with: arrow)
        guard samples == [CGPoint(x: 0.5, y: 0.5)] && changes == [5] && keys.isEmpty else { fatalError("Frozen normalized sample, fine drag or pointer/key ownership failed") }
        input.mouseUp(with: pointer(.leftMouseUp, CGPoint(x: 150, y: 80))); input.keyDown(with: arrow)
        guard targetEnds == 1 && keys == [0.1] && window.firstResponder === input else { fatalError("Target release and keyboard fine step failed") }
        let changesBeforeRelease = changes.count
        input.mouseDown(with: pointer(.leftMouseDown, CGPoint(x: 150, y: 120)))
        input.mouseUp(with: pointer(.leftMouseUp, CGPoint(x: 150, y: 80)))
        guard changes.count == changesBeforeRelease + 1 && changes.last == 5 else {
            fatalError("Target release dropped the final pointer position without a delivered drag event")
        }
        input.mouseDown(with: pointer(.leftMouseDown, CGPoint(x: 150, y: 120)))
        let previousCancels = targetCancels; input.cancelOperation(nil); input.mouseUp(with: pointer(.leftMouseUp, CGPoint(x: 150, y: 80)))
        guard targetCancels > previousCancels && targetEnds == 2 else { fatalError("Cancelled target accepted a late mouse-up") }
        guard targetExits == 1 else { fatalError("Escape cancels the gesture and exits target mode") }

        var pinned: [CGPoint] = []
        input.configure(MacCanvasInput(imageRect: CGRect(x: -100, y: 20, width: 500, height: 200),
            excludedRects: [CGRect(x: 0, y: 20, width: 40, height: 40)], target: nil, pinMode: true,
            canHold: false, onHold: { _ in }, onPan: { _ in }, onPanEnd: {}, onDoubleClick: {},
            onPin: { pinned.append($0) }))
        func barePointer(_ type: NSEvent.EventType, _ point: CGPoint) -> NSEvent {
            NSEvent.mouseEvent(with: type, location: input.convert(point, to: nil), modifierFlags: [],
                timestamp: 0, windowNumber: window.windowNumber, context: nil, eventNumber: 2, clickCount: 1, pressure: 1)!
        }
        input.mouseDown(with: barePointer(.leftMouseDown, CGPoint(x: 150, y: 120)))
        input.mouseUp(with: barePointer(.leftMouseUp, CGPoint(x: 150, y: 120)))
        guard pinned == [CGPoint(x: 0.5, y: 0.5)] else { fatalError("Click in pinMode did not pin expected normalized point") }
        input.mouseDown(with: barePointer(.leftMouseDown, CGPoint(x: 150, y: 120)))
        input.mouseUp(with: barePointer(.leftMouseUp, CGPoint(x: 170, y: 120)))
        guard pinned.count == 1 else { fatalError("Drag in pinMode spuriously pinned an anchor") }

        guard MacViewingKeyboard.isCommandEqualsZoomShortcut(modifiers: .command, charactersIgnoringModifiers: "="),
              !MacViewingKeyboard.isCommandEqualsZoomShortcut(modifiers: [.command, .shift], charactersIgnoringModifiers: "="),
              !MacViewingKeyboard.isCommandEqualsZoomShortcut(modifiers: [.command, .option], charactersIgnoringModifiers: "="),
              !MacViewingKeyboard.isCommandEqualsZoomShortcut(modifiers: [], charactersIgnoringModifiers: "="),
              !MacViewingKeyboard.isCommandEqualsZoomShortcut(modifiers: .command, charactersIgnoringModifiers: "-") else {
            fatalError("Command+= zoom-in shortcut matching failed")
        }

        // Lightroom single-click zoom toggle vs drag, Spacebar Hand pan override (even with target active), and right-click menu
        var singleClicks: [CGPoint?] = []
        var spacePans: [CGSize] = []
        var spaceActivities = 0
        var menuPoints: [CGPoint?] = []
        input.configure(MacCanvasInput(
            imageRect: CGRect(x: 0, y: 0, width: 400, height: 240),
            target: nil,
            pinMode: false,
            isZoomed: false,
            spacePanActive: false,
            canHold: false,
            onHold: { _ in },
            onPan: { spacePans.append($0) },
            onPanEnd: {},
            onSingleClickPoint: { singleClicks.append($0) },
            onSpacePanActivity: { spaceActivities += 1 },
            contextMenuProvider: { pt in
                menuPoints.append(pt)
                let menu = NSMenu()
                menu.addItem(MacContextMenuActionItem(title: "Test") {})
                return menu
            }
        ))
        input.mouseDown(with: barePointer(.leftMouseDown, CGPoint(x: 100, y: 60)))
        input.mouseUp(with: barePointer(.leftMouseUp, CGPoint(x: 100, y: 60)))
        guard singleClicks.count == 1 && singleClicks[0] == CGPoint(x: 0.25, y: 0.25) else {
            fatalError("Single click on canvas did not fire Lightroom zoom toggle at clicked image point")
        }
        // Dragging >= 4pt must NOT trigger single-click zoom toggle
        input.mouseDown(with: barePointer(.leftMouseDown, CGPoint(x: 100, y: 60)))
        input.mouseDragged(with: barePointer(.leftMouseDragged, CGPoint(x: 120, y: 60)))
        input.mouseUp(with: barePointer(.leftMouseUp, CGPoint(x: 120, y: 60)))
        guard singleClicks.count == 1 else {
            fatalError("Drag on canvas spuriously triggered single-click zoom toggle")
        }
        // Holding Spacebar overrides target/probe and pans instead of sampling target
        let targetSamplesBeforeSpace = samples.count
        input.configure(MacCanvasInput(
            imageRect: CGRect(x: 0, y: 0, width: 400, height: 240),
            target: target,
            pinMode: false,
            isZoomed: true,
            spacePanActive: true,
            canHold: false,
            onHold: { _ in },
            onPan: { spacePans.append($0) },
            onPanEnd: {},
            onSingleClickPoint: { singleClicks.append($0) },
            onSpacePanActivity: { spaceActivities += 1 }
        ))
        input.mouseDown(with: barePointer(.leftMouseDown, CGPoint(x: 100, y: 100)))
        input.mouseDragged(with: barePointer(.leftMouseDragged, CGPoint(x: 130, y: 115)))
        input.mouseUp(with: barePointer(.leftMouseUp, CGPoint(x: 130, y: 115)))
        guard samples.count == targetSamplesBeforeSpace && spaceActivities > 0 && spacePans.last == CGSize(width: 30, height: 15) else {
            fatalError("Spacebar Hand pan did not override active canvas probe or deliver pan delta")
        }
        // Right-click menu provider receives normalized point
        input.configure(MacCanvasInput(
            imageRect: CGRect(x: 0, y: 0, width: 400, height: 240),
            canHold: false,
            onHold: { _ in },
            onPan: { _ in },
            onPanEnd: {},
            contextMenuProvider: { pt in
                menuPoints.append(pt)
                let menu = NSMenu()
                menu.addItem(MacContextMenuActionItem(title: "Zoom") {})
                return menu
            }
        ))
        let rightClick = NSEvent.mouseEvent(with: .rightMouseDown, location: input.convert(CGPoint(x: 200, y: 120), to: nil),
            modifierFlags: [], timestamp: 0, windowNumber: window.windowNumber, context: nil, eventNumber: 3, clickCount: 1, pressure: 1)!
        let builtMenu = input.menu(for: rightClick)
        guard builtMenu?.items.count == 1 && menuPoints.last == CGPoint(x: 0.5, y: 0.5) else {
            fatalError("Right-click context menu provider did not build menu at normalized image point")
        }
        print("PASS: native cancel, subsequent pan, pinMode tap-vs-drag, single-click zoom, Spacebar Hand pan, context menu, Command+= shortcut, and dismantle lifecycle; Escape exits HSL target mode")
    }
}
