import Foundation

/// 文件夹树里的一个位置；`dir` 为空就是松鸦里添加的那个文件夹本身。
struct PinejayFolderLocation: Hashable, Sendable {
    let folderID: Int
    let dir: String
}

/// 松鸦的文件夹树：读过哪些位置、哪些展开着。子文件夹展开时才去松鸦取。
struct PinejayFolderTree {
    struct Row: Identifiable {
        let id: PinejayFolderLocation
        let folder: PinejayFolder
        let name: String
        let photos: Int
        let depth: Int
        let canExpand: Bool
        let isExpanded: Bool
        let isLoading: Bool
    }

    /// 断开重连后换一棵新树，旧树发出去的请求晚到了不能写进来。
    let id = UUID()
    var children: [PinejayFolderLocation: [PinejayFolderChild]] = [:]
    var expanded: Set<PinejayFolderLocation> = []
    var loading: Set<PinejayFolderLocation> = []

    func rows(in folders: [PinejayFolder]) -> [Row] {
        var rows: [Row] = []
        func append(_ location: PinejayFolderLocation, folder: PinejayFolder, name: String, photos: Int, depth: Int, mayExpand: Bool) {
            let known = children[location]
            let canExpand = known.map { !$0.isEmpty } ?? mayExpand
            let isExpanded = canExpand && expanded.contains(location)
            rows.append(Row(
                id: location, folder: folder, name: name, photos: photos, depth: depth,
                canExpand: canExpand, isExpanded: isExpanded, isLoading: loading.contains(location)
            ))
            guard isExpanded else { return }
            for child in known ?? [] {
                append(
                    PinejayFolderLocation(folderID: folder.id, dir: child.dir), folder: folder,
                    name: child.name, photos: child.photos, depth: depth + 1, mayExpand: child.hasChildren
                )
            }
        }
        for folder in folders {
            append(PinejayFolderLocation(folderID: folder.id, dir: ""), folder: folder,
                   name: folder.name, photos: folder.photos, depth: 0, mayExpand: true)
        }
        return rows
    }
}

extension PinejayLibraryController {
    var activeFolderLocation: PinejayFolderLocation? {
        activeFolder.map { PinejayFolderLocation(folderID: $0.id, dir: activeDir) }
    }

    /// 上一级的名字；已经在最上层时为 `nil`。
    var parentFolderName: String? {
        guard let folder = activeFolder, !activeDir.isEmpty else { return nil }
        return activeDir.split(separator: "/").dropLast().last.map(String.init) ?? folder.name
    }

    func goUpFolder() async {
        guard let folder = activeFolder, !activeDir.isEmpty else { return }
        await browseFolder(folder, dir: activeDir.split(separator: "/").dropLast().joined(separator: "/"))
    }

    /// 点文件夹名字：看它里面的照片，同时展开它的子文件夹。
    func browseFolder(_ folder: PinejayFolder, dir: String) async {
        folderTree.expanded.insert(PinejayFolderLocation(folderID: folder.id, dir: dir))
        await openFolder(folder, dir: dir)
    }

    /// 点箭头：只展开或收起，不换正在看的照片。
    func toggleFolder(_ location: PinejayFolderLocation) async {
        if folderTree.expanded.remove(location) != nil { return }
        folderTree.expanded.insert(location)
        guard folderTree.children[location] == nil, !folderTree.loading.contains(location) else { return }
        let treeID = folderTree.id
        folderTree.loading.insert(location)
        do {
            let response = try await client.fetchFolderChildren(folderID: location.folderID, dir: location.dir)
            guard folderTree.id == treeID else { return }
            folderTree.children[location] = response.children
        } catch {
            guard folderTree.id == treeID else { return }
            folderTree.expanded.remove(location)
            if !(error is CancellationError) { openError = error.localizedDescription }
        }
        folderTree.loading.remove(location)
    }

    func openFolder(_ folder: PinejayFolder, dir: String) async {
        if activeFolder?.id != folder.id || activeDir != dir { resetPhotoSelectionAnchors() }
        let location = PinejayFolderLocation(folderID: folder.id, dir: dir)
        let treeID = folderTree.id
        activeFolder = folder
        activeDir = dir
        openError = nil
        navError = nil
        loadingNav = false
        let gen = UUID()
        navGeneration = gen
        folderTree.loading.insert(location)

        do {
            let response = try await client.fetchFolderChildren(folderID: folder.id, dir: dir)
            guard folderTree.id == treeID else { return }
            folderTree.loading.remove(location)
            folderTree.children[location] = response.children
            guard navGeneration == gen else { return }

            var query: [URLQueryItem] = [
                URLQueryItem(name: "folder_id", value: String(folder.id)),
                URLQueryItem(name: "include_subfolders", value: "false"),
                URLQueryItem(name: "sort", value: "name")
            ]
            if !dir.isEmpty { query.append(URLQueryItem(name: "dir", value: dir)) }
            if response.directPhotos > 0 {
                await loadPhotosFeed(query: query)
            } else {
                clearPhotosFeed()
                totalPhotos = 0
            }
        } catch {
            guard folderTree.id == treeID else { return }
            folderTree.loading.remove(location)
            guard navGeneration == gen, !(error is CancellationError) else { return }
            // 树留着不动，出错写在照片区，换个文件夹或重试都行
            clearPhotosFeed()
            photosError = error.localizedDescription
        }
    }

    /// 刷新时把其他展开着的文件夹也重新读一遍；读不到的先留着原来的内容。
    func reloadExpandedFolders() async {
        let treeID = folderTree.id
        let shown = folderTree.rows(in: folders).filter { $0.isExpanded && $0.id != activeFolderLocation }.map(\.id)
        for location in shown {
            let response = try? await client.fetchFolderChildren(folderID: location.folderID, dir: location.dir)
            guard folderTree.id == treeID else { return }
            if let response { folderTree.children[location] = response.children }
        }
    }
}
