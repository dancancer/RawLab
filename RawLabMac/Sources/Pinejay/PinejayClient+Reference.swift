import Foundation
import RawLabKit

extension PinejayClient {
    /// 获取当前已连接图库的概况（含 `features.semantic_search` 等开关状态）。
    func fetchCurrentLibrary(expectedLibraryID: String? = nil) async throws -> PinejayLibraryInfo {
        let req = try authenticatedRequest(path: "/api/v1/library", expectedLibraryID: expectedLibraryID)
        return try await decodeJSON(PinejayLibraryInfo.self, for: req)
    }

    /// 流式下载松鸦修好的参考成片（`/api/v1/files/{id}/edited` 或 `/api/v1/photos/{id}/preview?view=edited`），
    /// 经过同源校验并原子落盘到 `destination`，不触碰原图指纹校验。
    func downloadReferenceRender(
        downloadPath: String,
        stagingPartURL: URL,
        destination: URL,
        acceptHeader: String? = nil
    ) async throws -> URL {
        guard let (baseURL, token) = currentCredentials() else { throw PinejayAPIError.unauthorized }
        let url = try resolveSameOriginURL(downloadPath, relativeTo: baseURL)
        try Task.checkCancellation()

        var req = URLRequest(url: url)
        req.httpMethod = "GET"
        req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        req.setValue(acceptLanguageHeader, forHTTPHeaderField: "Accept-Language")
        if let acceptHeader, !acceptHeader.isEmpty {
            req.setValue(acceptHeader, forHTTPHeaderField: "Accept")
        }

        let (data, response) = try await performData(req)
        try Task.checkCancellation()
        guard let http = response as? HTTPURLResponse else { throw PinejayAPIError.invalidResponse }
        try validateStatus(http, body: data, notifyUnauthorized: true)
        guard !data.isEmpty else { throw PinejayAPIError.invalidResponse }

        let fm = FileManager.default
        do {
            try fm.createDirectory(at: stagingPartURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            try data.write(to: stagingPartURL, options: .atomic)
            try fm.createDirectory(at: destination.deletingLastPathComponent(), withIntermediateDirectories: true)
            if fm.fileExists(atPath: destination.path) {
                try? fm.removeItem(at: destination)
            }
            try fm.moveItem(at: stagingPartURL, to: destination)
            return destination
        } catch {
            try? fm.removeItem(at: stagingPartURL)
            if Self.isDiskFullError(error) {
                throw PinejayAPIError.diskFull
            }
            throw error
        }
    }
}
