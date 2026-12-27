import Foundation
import RawLabKit

/// 指纹在松鸦里对应的照片和文件（`POST /files/lookup`）。
struct PinejayFileMatch: Equatable, Sendable {
    let photoID: Int
    let fileID: Int
}

enum PinejayFileLookup: Equatable, Sendable {
    case found(PinejayFileMatch)
    /// 松鸦还有文件没算完指纹，过会儿再查。
    case indexing
    case missing
}

enum PinejayRenderUploadOutcome: Equatable, Sendable {
    case stored
    /// 松鸦上的编辑已经是别的版本，或者被清除了。
    case versionChanged
    case editMissing
    /// 400 或 413：这张图松鸦不收，重发也没用。
    case refused(String)
}

extension PinejayClient {
    /// 松鸦对成品图的大小上限。传到一半才被断开时分不清是断网还是太大，所以先在本机挡住。
    static let renderUploadLimitBytes: Int64 = 80 * 1024 * 1024

    func lookUpFile(fingerprint: String, expectedLibraryID: String) async throws -> PinejayFileLookup {
        let fp = fingerprint.lowercased()
        var req = try authenticatedRequest(path: "/api/v1/files/lookup", method: "POST", expectedLibraryID: expectedLibraryID)
        req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        req.httpBody = try JSONSerialization.data(withJSONObject: ["fingerprints": [fp]])
        let obj = try await performJSONObject(req, notifyUnauthorized: true)
        guard let matches = obj["matches"] as? [String: Any] else { throw PinejayAPIError.invalidResponse }
        if let first = (matches[fp] as? [[String: Any]])?.first,
           let photoID = first["photo_id"] as? Int, let fileID = first["file_id"] as? Int {
            return .found(PinejayFileMatch(photoID: photoID, fileID: fileID))
        }
        return (obj["pending"] as? Int ?? 0) > 0 ? .indexing : .missing
    }

    func putRender(
        fingerprint: String,
        version: Int,
        full: Bool,
        file: URL,
        expectedLibraryID: String
    ) async throws -> PinejayRenderUploadOutcome {
        var req = try authenticatedRequest(
            path: "/api/v1/edits/\(fingerprint.lowercased())/render",
            method: "PUT",
            queryItems: [
                URLQueryItem(name: "version", value: String(version)),
                URLQueryItem(name: "full", value: full ? "true" : "false")
            ],
            expectedLibraryID: expectedLibraryID
        )
        req.setValue("image/jpeg", forHTTPHeaderField: "Content-Type")
        // 收完图松鸦还要解码、做预览，慢的机器上半分钟不一定够
        req.timeoutInterval = 300
        let (data, response) = try await performUpload(req, file: file)
        guard let http = response as? HTTPURLResponse else { throw PinejayAPIError.invalidResponse }
        let error = (try? JSONDecoder().decode(PinejayErrorEnvelope.self, from: data))?.error
        switch http.statusCode {
        case 409:
            return .versionChanged
        case 404:
            if PinejayErrorEnvelope.isUnknownAddress(code: error?.code, message: error?.message) { throw PinejayAPIError.serverTooOld }
            return .editMissing
        case 400, 413:
            return .refused(error?.message ?? L10n.format("请求失败（HTTP %@）", String(http.statusCode)))
        default:
            try validateStatus(http, body: data, notifyUnauthorized: true)
            return .stored
        }
    }
}
