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
        input.mouseDown(with: barePointer(.leftMouseDown, CGPoint(x: 100, y: 60)))
        input.mouseDragged(with: barePointer(.leftMouseDragged, CGPoint(x: 120, y: 60)))
        input.mouseUp(with: barePointer(.leftMouseUp, CGPoint(x: 120, y: 60)))
        guard singleClicks.count == 1 else {
            fatalError("Drag on canvas spuriously triggered single-click zoom toggle")
        }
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
        // 鼠标中键：不用空格也能移动，别的什么都不做。
        var panEnds = 0, activities = 0, middlePins = 0, zooms = 0
        func middle(_ type: NSEvent.EventType, _ point: CGPoint) {
            let event = barePointer(type, point).withMiddleButton()
            switch type {
            case .otherMouseDown: input.otherMouseDown(with: event)
            case .otherMouseDragged: input.otherMouseDragged(with: event)
            default: input.otherMouseUp(with: event)
            }
        }
        for (mode, activeTarget, pins) in [("plain canvas", nil, false), ("canvas probe", target, false), ("pin mode", nil, true)] as [(String, HSLTargetCanvasInput?, Bool)] {
            input.configure(MacCanvasInput(
                imageRect: CGRect(x: 0, y: 0, width: 400, height: 240), target: activeTarget, pinMode: pins, isZoomed: true, canHold: true,
                onHold: { if $0 { fatalError("A middle press showed the photo before the edits") } },
                onPan: { spacePans.append($0) }, onPanEnd: { panEnds += 1 },
                onSingleClickPoint: { singleClicks.append($0) }, onSpacePanActivity: { activities += 1 },
                onMagnify: { _, _ in zooms += 1 }, onPin: { _ in middlePins += 1 }))
            spacePans = []; panEnds = 0
            let clicks = singleClicks.count, sampled = samples.count
            middle(.otherMouseDown, CGPoint(x: 100, y: 100)); middle(.otherMouseUp, CGPoint(x: 100, y: 100))
            guard spacePans.isEmpty else { fatalError("A middle click moved the photo: \(mode)") }
            middle(.otherMouseDown, CGPoint(x: 100, y: 100))
            guard input.isPanning, input.gestureRecognizers.allSatisfy({ !$0.isEnabled }) else { fatalError("The middle button did not take the photo: \(mode)") }
            middle(.otherMouseDragged, CGPoint(x: 130, y: 115))
            input.mouseDown(with: barePointer(.leftMouseDown, CGPoint(x: 200, y: 100)))
            input.mouseDragged(with: barePointer(.leftMouseDragged, CGPoint(x: 300, y: 200)))
            input.mouseUp(with: barePointer(.leftMouseUp, CGPoint(x: 200, y: 100)))
            input.scrollWheel(with: NSEvent(cgEvent: CGEvent(scrollWheelEvent2Source: nil, units: .line, wheelCount: 1, wheel1: 1, wheel2: 0, wheel3: 0)!)!)
            guard input.isPanning, spacePans == [CGSize(width: 30, height: 15)], zooms == 0 else {
                fatalError("The left button or the wheel broke into a middle drag: \(mode)")
            }
            middle(.otherMouseUp, CGPoint(x: 130, y: 115))
            guard !input.isPanning, panEnds > 0, activities > 0, singleClicks.count == clicks, samples.count == sampled, middlePins == 0 else {
                fatalError("A middle drag did more than move the photo: \(mode)")
            }
        }
        input.configure(MacCanvasInput(imageRect: CGRect(x: 0, y: 0, width: 400, height: 240), target: target, isZoomed: true, canHold: false,
            onHold: { _ in }, onPan: { spacePans.append($0) }, onPanEnd: {}))
        spacePans = []
        let endsBeforeMiddle = targetEnds
        input.mouseDown(with: barePointer(.leftMouseDown, CGPoint(x: 100, y: 100)))
        middle(.otherMouseDown, CGPoint(x: 100, y: 100)); middle(.otherMouseDragged, CGPoint(x: 150, y: 100)); middle(.otherMouseUp, CGPoint(x: 150, y: 100))
        input.mouseUp(with: barePointer(.leftMouseUp, CGPoint(x: 100, y: 90)))
        guard spacePans.isEmpty, targetEnds == endsBeforeMiddle + 1 else { fatalError("The middle button broke into a left drag") }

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

        singleClicks.removeAll()
        menuPoints.removeAll()
        let splitX: CGFloat = 200
        input.configure(MacCanvasInput(
            imageRect: CGRect(x: 0, y: 0, width: 400, height: 240),
            excludedRects: [CGRect(x: splitX - 14, y: 0, width: 28, height: 240)],
            canHold: false,
            onHold: { _ in },
            onPan: { _ in },
            onPanEnd: {},
            onSingleClickPoint: { singleClicks.append($0) },
            contextMenuProvider: { pt in
                menuPoints.append(pt)
                return NSMenu()
            }
        ))
        func clickPointer(_ type: NSEvent.EventType, _ point: CGPoint, count: Int) -> NSEvent {
            NSEvent.mouseEvent(with: type, location: input.convert(point, to: nil), modifierFlags: [],
                timestamp: 0, windowNumber: window.windowNumber, context: nil, eventNumber: 4, clickCount: count, pressure: 1)!
        }
        input.mouseDown(with: clickPointer(.leftMouseDown, CGPoint(x: 80, y: 120), count: 1))
        input.mouseUp(with: clickPointer(.leftMouseUp, CGPoint(x: 80, y: 120), count: 1))
        input.mouseDown(with: clickPointer(.leftMouseDown, CGPoint(x: 80, y: 120), count: 2))
        input.mouseUp(with: clickPointer(.leftMouseUp, CGPoint(x: 80, y: 120), count: 2))
        guard singleClicks.count == 1 && singleClicks[0] == CGPoint(x: 0.2, y: 0.5) else {
            fatalError("Double-click on left side of Wipe either suppressed click 1 or fired a second toggle on clickCount == 2")
        }
        input.mouseDown(with: clickPointer(.leftMouseDown, CGPoint(x: 195, y: 120), count: 1))
        input.mouseUp(with: clickPointer(.leftMouseUp, CGPoint(x: 195, y: 120), count: 1))
        guard singleClicks.count == 1 else {
            fatalError("Click inside narrow 28pt Wipe divider handle was not excluded")
        }
        let leftHalfRightClick = clickPointer(.rightMouseDown, CGPoint(x: 80, y: 120), count: 1)
        _ = input.menu(for: leftHalfRightClick)
        guard menuPoints.last == CGPoint(x: 0.2, y: 0.5) else {
            fatalError("Right-click on Wipe Before left half did not receive anchored normalized image point")
        }

        final class CustomFocusableSplitStub: NSView {
            override var acceptsFirstResponder: Bool { true }
        }
        var zoomInCount = 0
        var spaceHeldEvents: [Bool] = [], spaceTaps: [Bool] = []
        var arrowForwardedCount = 0
        let kbView = MacViewingKeyboard.KeyboardView()
        kbView.owner = MacViewingKeyboard(
            canHold: true,
            canSpacePan: true,
            onHold: { _ in },
            onSpaceHoldChanged: { held, cancelled in
                spaceHeldEvents.append(held)
                if !held { spaceTaps.append(!cancelled) }
            },
            onInformation: {},
            onZoomIn: { zoomInCount += 1; return true },
            onEscape: { false },
            onKeyDown: { ev in
                if ev.keyCode == 123 || ev.keyCode == 124 {
                    arrowForwardedCount += 1
                    return true
                }
                return false
            }
        )
        let hostContainer = NSView(frame: NSRect(x: 0, y: 0, width: 400, height: 240))
        let slider = NSSlider(frame: NSRect(x: 0, y: 0, width: 100, height: 22))
        let button = NSButton(frame: NSRect(x: 0, y: 30, width: 80, height: 24))
        let popup = NSPopUpButton(frame: NSRect(x: 0, y: 60, width: 80, height: 24))
        let segmented = NSSegmentedControl(labels: ["A", "B"], trackingMode: .selectOne, target: nil, action: nil)
        let outline = NSOutlineView(frame: NSRect(x: 0, y: 90, width: 100, height: 80))
        outline.addTableColumn(NSTableColumn(identifier: NSUserInterfaceItemIdentifier("col")))
        let table = NSTableView(frame: NSRect(x: 110, y: 90, width: 100, height: 80))
        table.addTableColumn(NSTableColumn(identifier: NSUserInterfaceItemIdentifier("col")))
        let textField = NSTextField(frame: NSRect(x: 0, y: 180, width: 100, height: 24))
        let splitHandle = CustomFocusableSplitStub(frame: NSRect(x: 190, y: 0, width: 28, height: 240))
        for sub in [input, kbView, slider, button, popup, segmented, outline, table, textField, splitHandle] {
            hostContainer.addSubview(sub)
        }
        window.contentView = hostContainer

        func keyEvent(_ type: NSEvent.EventType = .keyDown, keyCode: UInt16, chars: String, mods: NSEvent.ModifierFlags = [], win: NSWindow = window) -> NSEvent {
            NSEvent.keyEvent(with: type, location: .zero, modifierFlags: mods, timestamp: 0,
                             windowNumber: win.windowNumber, context: nil, characters: chars,
                             charactersIgnoringModifiers: chars, isARepeat: false, keyCode: keyCode)!
        }

        _ = window.makeFirstResponder(input)
        let cmdEq = keyEvent(keyCode: 24, chars: "=", mods: .command)
        guard kbView.routeKeyEvent(cmdEq, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window) == nil && zoomInCount == 1 else {
            fatalError("Cmd+= should zoom when editor window is key and canvas is first responder")
        }
        let leftKey = keyEvent(keyCode: 123, chars: "")
        guard kbView.routeKeyEvent(leftKey, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window) == nil && arrowForwardedCount == 1 else {
            fatalError("Left arrow should route to editor photo stepping when canvas is first responder")
        }
        let spaceDown = keyEvent(keyCode: 49, chars: " ")
        let spaceUp = keyEvent(.keyUp, keyCode: 49, chars: " ")
        guard kbView.routeKeyEvent(spaceDown, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window) == nil &&
              kbView.routeKeyEvent(spaceUp, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window) == nil &&
              spaceHeldEvents == [true, false] else {
            fatalError("Spacebar should activate Space-pan when canvas is first responder")
        }

        _ = window.makeFirstResponder(textField)
        guard kbView.routeKeyEvent(cmdEq, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window) != nil && zoomInCount == 1 else {
            fatalError("Cmd+= must not fire while editing text")
        }
        let otherWindow = NSWindow(contentRect: NSRect(x: -900, y: -900, width: 200, height: 120), styleMask: [.titled], backing: .buffered, defer: false)
        otherWindow.isReleasedWhenClosed = false
        defer { otherWindow.close() }
        _ = window.makeFirstResponder(input)
        guard kbView.routeKeyEvent(cmdEq, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: otherWindow) != nil && zoomInCount == 1 else {
            fatalError("Cmd+= must not fire when another window is keyWindow")
        }
        let childPanel = NSPanel(contentRect: NSRect(x: -900, y: -900, width: 120, height: 80), styleMask: [.utilityWindow], backing: .buffered, defer: false)
        childPanel.isReleasedWhenClosed = false
        childPanel.orderFront(nil)
        window.addChildWindow(childPanel, ordered: .above)
        guard kbView.routeKeyEvent(cmdEq, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window) != nil && zoomInCount == 1 else {
            fatalError("Cmd+= must not fire when a child panel/popover is visible")
        }
        window.removeChildWindow(childPanel)
        childPanel.close()

        let sliderChild = NSView(frame: NSRect(x: 0, y: 0, width: 10, height: 10))
        slider.addSubview(sliderChild)
        for control: NSView in [slider, sliderChild, outline, table, button, popup, segmented, splitHandle] {
            if control.acceptsFirstResponder {
                _ = window.makeFirstResponder(control)
            }
            let activeResponder: NSResponder = (window.firstResponder === control) ? window.firstResponder! : control
            guard MacViewingKeyboard.isInteractiveControlResponder(activeResponder) else {
                fatalError("Expected \(type(of: control)) to be recognized as interactive control responder")
            }
            let arrowsBefore = arrowForwardedCount
            let spaceBefore = spaceHeldEvents.count
            guard kbView.routeKeyEvent(leftKey, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window, firstResponderOverride: activeResponder) != nil &&
                  arrowForwardedCount == arrowsBefore else {
                fatalError("MacViewingKeyboard hijacked Left arrow from focused \(type(of: control))")
            }
            guard kbView.routeKeyEvent(spaceDown, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window, firstResponderOverride: activeResponder) != nil &&
                  spaceHeldEvents.count == spaceBefore else {
                fatalError("MacViewingKeyboard hijacked Spacebar from focused \(type(of: control))")
            }
        }
        // 焦点在按钮上：指针在照片上、又允许时空格归照片，别处仍然归按钮。
        input.frame = hostContainer.bounds
        input.configure(MacCanvasInput(imageRect: CGRect(x: 220, y: 20, width: 160, height: 200), canHold: false, onHold: { _ in }, onPan: { _ in }, onPanEnd: {}))
        let overPhoto = input.convert(CGPoint(x: 300, y: 100), to: nil), besidePhoto = input.convert(CGPoint(x: 390, y: 5), to: nil)
        let overButton = button.convert(CGPoint(x: 40, y: 12), to: nil)
        func space(_ event: NSEvent, at pointer: CGPoint) -> Bool {
            kbView.routeKeyEvent(event, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window,
                                 firstResponderOverride: button, pointer: pointer) == nil
        }
        spaceHeldEvents = []
        guard !space(spaceDown, at: overPhoto) else { fatalError("The space bar left a focused button without the object tool") }
        kbView.owner?.takesSpaceFromControls = { true }
        let repeated = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [], timestamp: 0, windowNumber: window.windowNumber,
            context: nil, characters: " ", charactersIgnoringModifiers: " ", isARepeat: true, keyCode: 49)!
        guard !space(spaceDown, at: overButton), !space(spaceDown, at: besidePhoto), !space(repeated, at: overPhoto), spaceHeldEvents.isEmpty else {
            fatalError("The space bar no longer presses a focused button away from the photo")
        }
        guard space(spaceDown, at: overPhoto), space(repeated, at: overButton), space(spaceUp, at: overButton), spaceHeldEvents == [true, false] else {
            fatalError("The space bar over the photo went to the focused button")
        }
        // 单独敲一下空格会切换缩放；中键正按着移动照片时不算。
        middle(.otherMouseDown, CGPoint(x: 300, y: 100))
        guard space(spaceDown, at: overPhoto), space(spaceUp, at: overPhoto) else { fatalError("The space bar was not taken during a middle drag") }
        middle(.otherMouseUp, CGPoint(x: 300, y: 100))
        guard space(spaceDown, at: overPhoto), space(spaceUp, at: overPhoto), spaceTaps.suffix(3) == [true, false, true] else {
            fatalError("Only a tap on the space bar without the middle button may change the zoom: \(spaceTaps)")
        }

        _ = window.makeFirstResponder(nil)
        guard !MacViewingKeyboard.isInteractiveControlResponder(window.firstResponder) &&
              kbView.routeKeyEvent(leftKey, in: window, isAppActive: true, isTargetKeyWindow: true, modalWindow: nil, keyWindow: window) == nil &&
              arrowForwardedCount == 2 else {
            fatalError("Window firstResponder should allow ←/→ photo stepping")
        }

        print("PASS: native cancel, subsequent pan, pinMode tap-vs-drag, single-click zoom (ignoring double-click bounce), Wipe narrow handle exclusion, Spacebar Hand pan, context menu, Command+= & interactive-control keyboard guards, and dismantle lifecycle; Escape exits HSL target mode")
    }
}
