import Foundation

// Transient workspace-only state; never persisted into edit_records, PhotoEditState, or CanonicalEditRecipe.
public enum ReferenceSourceKind: Equatable, Sendable {
    case folderPhoto(URL)                   // Pinned photo from active folder
    case externalImage(URL)                 // External read-only image (outside/inside folder, never persisted)
    case snapshot(id: String, name: String) // Saved snapshot of current photo
}

public enum ReferenceLayoutMode: String, CaseIterable, Equatable, Sendable {
    case sideBySide
    case wipe
}

public struct ReferenceViewState: Equatable, Sendable {
    public var isActive: Bool
    public var source: ReferenceSourceKind?
    public var layoutMode: ReferenceLayoutMode
    public var split: Double
    public var synchronizedViewport: Bool

    public init(
        isActive: Bool = false,
        source: ReferenceSourceKind? = nil,
        layoutMode: ReferenceLayoutMode = .sideBySide,
        split: Double = 0.5,
        synchronizedViewport: Bool = true
    ) {
        self.isActive = isActive
        self.source = source
        self.layoutMode = layoutMode
        self.split = split.isFinite ? min(1.0, max(0.0, split)) : 0.5
        self.synchronizedViewport = synchronizedViewport
    }

    public mutating func setSplit(_ value: Double) {
        if value.isFinite {
            split = min(1.0, max(0.0, value))
        }
    }

    public mutating func pin(_ source: ReferenceSourceKind, layoutMode: ReferenceLayoutMode? = nil) {
        self.source = source
        if let layoutMode {
            self.layoutMode = layoutMode
        }
        self.isActive = true
    }

    public mutating func close() {
        isActive = false
        source = nil
    }

    public mutating func resetForPhotoSwitch() {
        isActive = false
        source = nil
        split = 0.5
    }
}
