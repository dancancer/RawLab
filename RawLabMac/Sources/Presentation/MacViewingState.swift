import Foundation
import RawLabKit

// Workspace-only state; never part of a photo edit or recipe.
enum MacCompareMode: Equatable { case sideBySide, wipe }

enum MacCompareSource: Equatable {
    case beforeNeutral
    case reference(ReferenceSourceKind)

    var isReference: Bool {
        if case .reference = self { return true }
        return false
    }

    var referenceKind: ReferenceSourceKind? {
        if case .reference(let kind) = self { return kind }
        return nil
    }
}

struct MacViewingState: Equatable {
    static let defaultMarginsPreferenceKey = "workspace.photo.margins.v2"
    var enabled = false
    var preferredMode = MacCompareMode.sideBySide
    var compareSource = MacCompareSource.beforeNeutral
    var referenceView = ReferenceViewState()
    var split = 0.5
    var holdingBefore = false
    var margins = false

    mutating func toggle() {
        enabled.toggle()
        holdingBefore = false
        if !enabled {
            compareSource = .beforeNeutral
            referenceView.close()
        }
    }

    mutating func select(_ mode: MacCompareMode) {
        preferredMode = mode
        if !enabled {
            compareSource = .beforeNeutral
            referenceView.close()
        } else if case .reference(let kind) = compareSource {
            referenceView.pin(kind, layoutMode: mode == .wipe ? .wipe : .sideBySide)
        }
        enabled = true
        holdingBefore = false
    }

    mutating func select(_ mode: MacCompareMode, source: MacCompareSource) {
        preferredMode = mode
        compareSource = source
        enabled = true
        holdingBefore = false
        switch source {
        case .beforeNeutral:
            referenceView.close()
        case .reference(let kind):
            referenceView.pin(kind, layoutMode: mode == .wipe ? .wipe : .sideBySide)
        }
    }

    mutating func selectReference(_ kind: ReferenceSourceKind, mode: MacCompareMode? = nil) {
        if let mode { preferredMode = mode }
        compareSource = .reference(kind)
        enabled = true
        holdingBefore = false
        referenceView.pin(kind, layoutMode: preferredMode == .wipe ? .wipe : .sideBySide)
    }

    mutating func close() {
        enabled = false
        holdingBefore = false
        compareSource = .beforeNeutral
        referenceView.close()
    }

    mutating func sourceChanged() {
        enabled = false
        holdingBefore = false
        split = 0.5
        compareSource = .beforeNeutral
        referenceView.resetForPhotoSwitch()
    }

    mutating func hold(_ value: Bool, allowed: Bool) {
        holdingBefore = value && allowed && !enabled
    }

    mutating func setSplit(_ value: Double) {
        if value.isFinite {
            split = min(1, max(0, value))
            referenceView.setSplit(split)
        }
    }

    mutating func moveSplit(_ delta: Double) {
        setSplit(split + delta)
    }

    static func horizontalPanes(in size: CGSize) -> Bool { size.width >= size.height }
}
