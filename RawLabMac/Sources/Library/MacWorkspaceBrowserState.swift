import SwiftUI

final class MacWorkspaceBrowserState: ObservableObject {
    struct Location: Hashable {
        let root: URL
        let folder: URL
    }

    @Published private(set) var path: [PhotoFolder] = []
    @Published private(set) var selection: [URL] = []
    @Published private(set) var treeReveal = UUID()
    @Published private(set) var photoReveal = UUID()
    private var selectionState = MacPhotoSelectionState<URL>()
    private var sidebarAnchors: [Location: URL] = [:]
    private var gridAnchors: [Location: URL] = [:]
    private var pendingLocate: UUID?

    var folder: PhotoFolder? { path.last }
    var location: Location? {
        guard let root = path.first, let folder else { return nil }
        return Location(root: root.url, folder: folder.url)
    }

    func reconcile(with library: PhotoLibrary) {
        let surviving = survivingPrefix(of: path, in: library)
        if surviving.isEmpty {
            browse(library.roots.first.map { [$0] } ?? [])
        } else if surviving.count != path.count {
            browse(Array(surviving))
        }
    }

    func refresh(_ folder: PhotoFolder, in library: PhotoLibrary) {
        folder.refresh()
        folder.load { [weak self, weak library] in
            guard let self, let library else { return }
            self.reconcile(with: library)
        }
    }

    private func survivingPrefix(of target: [PhotoFolder], in library: PhotoLibrary) -> ArraySlice<PhotoFolder> {
        guard let root = target.first, library.roots.contains(where: { $0 === root }) else { return target.prefix(0) }
        let firstMissing = target.indices.dropFirst().first { index in
            !target[index - 1].folders.contains { $0 === target[index] }
        }
        return target.prefix(firstMissing ?? target.count)
    }

    func browse(_ target: [PhotoFolder], load: Bool = true) {
        pendingLocate = nil
        if path.map(\.url) != target.map(\.url) || path.first !== target.first {
            selectionState.resetNavigationAnchors()
            path = target
        }
        if load { folder?.load() }
    }

    func goUp(load: Bool = true) {
        guard path.count > 1 else { return }
        browse(Array(path.dropLast()), load: load)
    }

    func collapseBranch() { path.reversed().first(where: \.isExpandedInTree)?.expanded = false }

    func collapseAll(in library: PhotoLibrary) {
        func collapse(_ folder: PhotoFolder) {
            folder.expanded = false
            for child in folder.folders { collapse(child) }
        }
        for root in library.roots { collapse(root) }
    }

    func revealInTree() {
        for folder in path.dropLast() {
            folder.expanded = true
            folder.load()
        }
        treeReveal = UUID()
    }

    func anchor(in location: Location, grid: Bool) -> URL? {
        grid ? gridAnchors[location] : sidebarAnchors[location]
    }

    func remember(_ photo: URL, in location: Location, grid: Bool) {
        if grid { gridAnchors[location] = photo }
        else { sidebarAnchors[location] = photo }
    }

    func restoreAnchor(in location: Location, grid: Bool, photos: [URL]) -> URL? {
        guard let previous = anchor(in: location, grid: grid), let last = photos.last else { return nil }
        if photos.contains(previous) { return previous }
        let nearest = photos.first {
            $0.lastPathComponent.localizedStandardCompare(previous.lastPathComponent) != .orderedAscending
        } ?? last
        remember(nearest, in: location, grid: grid)
        return nearest
    }

    func includes(_ url: URL) -> Bool { selectionState.includes(url) }

    func activate(_ url: URL, in ordered: [URL], extending: Bool, mouseClickCount: Int?) -> Bool {
        let opened = selectionState.activate(url, in: ordered, extending: extending, mouseClickCount: mouseClickCount)
        if selection != selectionState.selection { selection = selectionState.selection }
        return opened
    }

    func removeSelection(_ urls: [URL]) {
        selectionState.remove(urls)
        if selection != selectionState.selection { selection = selectionState.selection }
    }

    func clearSelection() {
        selectionState.clear()
        if !selection.isEmpty { selection = [] }
    }

    func containsDirectory(of photo: URL) -> Bool {
        guard let folder else { return false }
        return folder.url.standardizedFileURL.path == photo.deletingLastPathComponent().standardizedFileURL.path
    }

    func locate(_ photo: URL, in library: PhotoLibrary, otherwise: @escaping () -> Void) {
        let target = photo.deletingLastPathComponent().standardizedFileURL.pathComponents
        let roots = library.roots.filter { target.starts(with: $0.url.standardizedFileURL.pathComponents) }
        let root = roots.first { $0 === path.first }
            ?? roots.max { $0.url.pathComponents.count < $1.url.pathComponents.count }
        guard let root else { otherwise(); return }
        let token = UUID()
        pendingLocate = token
        locate(photo, below: [root], components: target.dropFirst(root.url.standardizedFileURL.pathComponents.count),
               in: library, token: token, otherwise: otherwise)
    }

    private func locate(_ photo: URL, below path: [PhotoFolder], components: ArraySlice<String>,
                        in library: PhotoLibrary, token: UUID, otherwise: @escaping () -> Void) {
        guard let folder = path.last else { return }
        folder.load { [weak self, weak library, weak folder] in
            guard let self, let library, let folder, self.pendingLocate == token,
                  self.survivingPrefix(of: path, in: library).count == path.count else { return }
            if let component = components.first {
                guard let child = folder.folders.first(where: { $0.url.lastPathComponent == component }) else {
                    self.pendingLocate = nil; otherwise(); return
                }
                self.locate(photo, below: path + [child], components: components.dropFirst(), in: library,
                            token: token, otherwise: otherwise)
            } else {
                self.browse(path, load: false)
                self.revealInTree()
                if let location = self.location,
                   let item = folder.photos.first(where: { $0.standardizedFileURL.path == photo.standardizedFileURL.path }) {
                    self.remember(item, in: location, grid: false)
                    self.remember(item, in: location, grid: true)
                    self.photoReveal = UUID()
                }
            }
        }
    }
}
