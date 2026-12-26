import Foundation
import RawLabKit

extension PinejayClient {
    func fetchLibraryInfo(expectedLibraryID: String) async throws -> PinejayLibraryInfo {
        let req = try authenticatedRequest(path: "/api/v1/library", expectedLibraryID: expectedLibraryID)
        return try await decodeJSON(PinejayLibraryInfo.self, for: req)
    }

    func fetchAlbum(id: Int, expectedLibraryID: String) async throws -> PinejayAlbum {
        let req = try authenticatedRequest(path: "/api/v1/albums/\(id)", expectedLibraryID: expectedLibraryID)
        return try await decodeJSON(PinejayAlbum.self, for: req)
    }

    /// 加到相册末尾。
    @discardableResult
    func addPhoto(_ photoID: Int, toAlbum albumID: Int, expectedLibraryID: String) async throws -> PinejayAlbum {
        try await changeAlbum(albumID, "photos", ["photo_ids": [photoID]], expectedLibraryID)
    }

    @discardableResult
    func removePhoto(_ photoID: Int, fromAlbum albumID: Int, expectedLibraryID: String) async throws -> PinejayAlbum {
        try await changeAlbum(albumID, "photos/remove", ["photo_ids": [photoID]], expectedLibraryID)
    }

    func movePhoto(_ photoID: Int, before nextID: Int, inAlbum albumID: Int, expectedLibraryID: String) async throws {
        try await changeAlbum(albumID, "photos/move", ["photo_ids": [photoID], "before": nextID], expectedLibraryID)
    }

    @discardableResult
    private func changeAlbum(_ albumID: Int, _ action: String, _ body: [String: Any], _ expectedLibraryID: String) async throws -> PinejayAlbum {
        var req = try authenticatedRequest(path: "/api/v1/albums/\(albumID)/\(action)", method: "POST", expectedLibraryID: expectedLibraryID)
        req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        req.httpBody = try JSONSerialization.data(withJSONObject: body)
        return try await decodeJSON(PinejayAlbum.self, for: req)
    }
}
