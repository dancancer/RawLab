import Foundation
import SwiftUI

enum MacWorkspaceMode: String, CaseIterable {
    case editing, selection, preview
}

enum MacLibraryPresentation: Equatable {
    case hidden, pinned, drawer
}

struct MacWorkspaceLayout {
    static let compactThreshold: CGFloat = 1180
    static let libraryRange: ClosedRange<CGFloat> = 200...288
    static let inspectorRange: ClosedRange<CGFloat> = 280...360
    static let defaultLibraryWidth: CGFloat = 232
    static let defaultInspectorWidth: CGFloat = 304
    static let drawerWidth: CGFloat = 264

    private(set) var mode: MacWorkspaceMode = .editing
    private var modeBeforePreview: MacWorkspaceMode = .editing
    private var libraryPinned = true
    private var inspectorPinned = true
    private var drawerOpen = false
    private var drawerBeforePreview = false

    static func isCompact(_ width: CGFloat) -> Bool { width < compactThreshold }

    static func libraryWidth(_ width: CGFloat) -> CGFloat {
        min(libraryRange.upperBound, max(libraryRange.lowerBound, width))
    }

    static func inspectorWidth(_ width: CGFloat, windowWidth: CGFloat) -> CGFloat {
        if isCompact(windowWidth) { return inspectorRange.lowerBound }
        return min(inspectorRange.upperBound, max(inspectorRange.lowerBound, width))
    }

    func libraryPresentation(width: CGFloat) -> MacLibraryPresentation {
        guard mode != .preview else { return .hidden }
        if Self.isCompact(width) { return drawerOpen ? .drawer : .hidden }
        return libraryPinned ? .pinned : .hidden
    }

    func showsInspector(hasPhoto: Bool) -> Bool { mode == .editing && inspectorPinned && hasPhoto }

    mutating func toggleLibrary(width: CGFloat) {
        guard mode != .preview else { return }
        if Self.isCompact(width) { drawerOpen.toggle() }
        else { libraryPinned.toggle() }
    }

    mutating func toggleInspector() { inspectorPinned.toggle() }
    mutating func showInspector() { inspectorPinned = true }

    mutating func toggleBothPanels(width: CGFloat, hasPhoto: Bool) {
        if mode == .selection {
            toggleLibrary(width: width)
            return
        }
        guard mode == .editing else { return }
        let libraryVisible = libraryPresentation(width: width) != .hidden
        let inspectorVisible = showsInspector(hasPhoto: hasPhoto)
        if libraryVisible || inspectorVisible {
            if Self.isCompact(width) { drawerOpen = false }
            else { libraryPinned = false }
            inspectorPinned = false
        } else {
            if Self.isCompact(width) {
                if hasPhoto { inspectorPinned = true }
                else { drawerOpen = true }
            } else {
                libraryPinned = true
                if hasPhoto { inspectorPinned = true }
            }
        }
    }

    mutating func setMode(_ next: MacWorkspaceMode) {
        guard mode != next else { return }
        if next == .preview {
            modeBeforePreview = mode
            drawerBeforePreview = drawerOpen
        }
        drawerOpen = mode == .preview && next == modeBeforePreview && drawerBeforePreview
        mode = next
    }

    mutating func windowResized(from oldWidth: CGFloat, to newWidth: CGFloat) {
        if Self.isCompact(oldWidth) != Self.isCompact(newWidth) {
            drawerOpen = false
            drawerBeforePreview = false
        }
    }

    mutating func photoOpened() {
        drawerOpen = false
        drawerBeforePreview = false
        if mode == .selection { setMode(.editing) }
    }

    @discardableResult mutating func dismissDrawer() -> Bool {
        guard drawerOpen else { return false }
        drawerOpen = false
        return true
    }

    @discardableResult mutating func dismissTransient() -> Bool {
        if drawerOpen { drawerOpen = false; return true }
        if mode == .preview { setMode(modeBeforePreview); return true }
        return false
    }
}

enum AdjustmentPanelLayout {}

extension AdjustmentPanelLayout {
    enum RecipeCard {
        static let columns = 3
        static let columnSpacing: CGFloat = 5
        static let rowSpacing: CGFloat = 7
        static let cardPadding: CGFloat = 4
        static let artworkSize: CGFloat = 46
        static let previewAspectRatio: CGFloat = 4.0 / 3.0
        static let previewCornerRadius: CGFloat = 3
        static let titleSize: CGFloat = 11
        static let subtitleSize: CGFloat = 10

        static func textWidth(inspectorWidth: CGFloat, sectionHorizontalPadding: CGFloat = 20) -> CGFloat {
            let gridWidth = inspectorWidth - sectionHorizontalPadding - columnSpacing * CGFloat(columns - 1)
            return max(0, gridWidth / CGFloat(columns) - cardPadding * 2)
        }
    }
}

struct GroupFlowLayout: Layout {
    var spacing: CGFloat = 2
    var lineSpacing: CGFloat = 2

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let maxWidth = proposal.width ?? .infinity
        var x: CGFloat = 0
        var y: CGFloat = 0
        var rowHeight: CGFloat = 0
        var usedWidth: CGFloat = 0
        for subview in subviews {
            let size = subview.sizeThatFits(.unspecified)
            if x > 0 && x + size.width > maxWidth {
                usedWidth = max(usedWidth, x - spacing)
                x = 0
                y += rowHeight + lineSpacing
                rowHeight = 0
            }
            x += size.width + spacing
            rowHeight = max(rowHeight, size.height)
        }
        if x > 0 { usedWidth = max(usedWidth, x - spacing) }
        return CGSize(width: proposal.width ?? usedWidth, height: y + rowHeight)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        var x = bounds.minX
        var y = bounds.minY
        var rowHeight: CGFloat = 0
        for subview in subviews {
            let size = subview.sizeThatFits(.unspecified)
            if x > bounds.minX && x + size.width > bounds.maxX + 0.5 {
                x = bounds.minX
                y += rowHeight + lineSpacing
                rowHeight = 0
            }
            subview.place(at: CGPoint(x: x, y: y), anchor: .topLeading, proposal: ProposedViewSize(size))
            x += size.width + spacing
            rowHeight = max(rowHeight, size.height)
        }
    }
}
