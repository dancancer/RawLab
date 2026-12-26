import AppKit

extension NSEvent {
    /// `mouseEvent(with:)` 建的事件没有按键号，中键的要自己补上。
    func withMiddleButton() -> NSEvent {
        let event = cgEvent!
        event.setIntegerValueField(.mouseEventButtonNumber, value: 2)
        return NSEvent(cgEvent: event)!
    }
}
