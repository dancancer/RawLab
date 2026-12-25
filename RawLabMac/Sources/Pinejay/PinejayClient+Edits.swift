import Foundation
import RawLabKit

extension PinejayClient {

    // MARK: - RawLab 编辑双向同步与冲突快照接口（docs/api.md）

    func fetchFileEdit(fileID: Int) async throws -> PinejayFileEditResponse {
        let req = try authenticatedRequest(path: "/api/v1/files/\(fileID)/edit")
        let obj = try await performJSONObject(req, notifyUnauthorized: true)
        guard let epoch = obj["epoch"] as? String,
              let fid = obj["file_id"] as? Int,
              let pid = obj["photo_id"] as? Int,
              let name = obj["file_name"] as? String else {
            throw PinejayAPIError.serverTooOld
        }
        let prev: PinejayPreviousEdit? = {
            guard let p = obj["previous"] as? [String: Any],
                  let pfp = p["fingerprint"] as? String,
                  let pver = p["version"] as? Int,
                  let pState = PinejayEditCodec.parseJSONObjectString(p["state"]) else {
                return nil
            }
            return PinejayPreviousEdit(
                fingerprint: pfp.lowercased(),
                version: pver,
                stateJSON: pState,
                unknownSlicesJSON: PinejayEditCodec.parseJSONObjectString(p["unknown_slices"]),
                summary: Self.decodeSummary(p["summary"]),
                updatedAt: p["updated_at"] as? String
            )
        }()
        return PinejayFileEditResponse(
            epoch: epoch,
            fileID: fid,
            photoID: pid,
            fileName: name,
            fingerprint: (obj["fingerprint"] as? String)?.lowercased(),
            version: obj["version"] as? Int ?? 0,
            seq: obj["seq"] as? Int ?? 0,
            cleared: obj["cleared"] as? Bool ?? false,
            stateJSON: PinejayEditCodec.parseJSONObjectString(obj["state"]),
            unknownSlicesJSON: PinejayEditCodec.parseJSONObjectString(obj["unknown_slices"]),
            summary: Self.decodeSummary(obj["summary"]),
            updatedAt: obj["updated_at"] as? String,
            snapshotsCount: obj["snapshots"] as? Int ?? 0,
            previous: prev
        )
    }

    func putEdit(
        fingerprint: String,
        expectedVersion: Int,
        expectedEpoch: String?,
        stateJSON: String,
        unknownSlicesJSON: String?,
        summary: PinejayEditSummary?,
        saveSnapshot: Bool = false
    ) async throws -> PinejayRemoteEditRecord {
        guard let stateDict = PinejayEditCodec.parseJSONObjectDict(stateJSON) else {
            throw PinejayAPIError.invalidResponse
        }
        var payload: [String: Any] = [
            "expected_version": expectedVersion,
            "state": stateDict,
            "save_snapshot": saveSnapshot
        ]
        if let expectedEpoch, !expectedEpoch.isEmpty {
            payload["expected_epoch"] = expectedEpoch
        }
        if let unk = PinejayEditCodec.parseJSONObjectDict(unknownSlicesJSON) {
            payload["unknown_slices"] = unk
        }
        if let summary {
            payload["summary"] = summary.jsonObject()
        }
        var req = try authenticatedRequest(path: "/api/v1/edits/\(fingerprint.lowercased())", method: "PUT")
        req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        req.httpBody = try JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys])
        let obj = try await performEditMutationObject(req)
        return try Self.parseRemoteEditRecord(obj)
    }

    func deleteEdit(
        fingerprint: String,
        expectedVersion: Int,
        expectedEpoch: String?,
        saveSnapshot: Bool = false
    ) async throws -> PinejayRemoteEditRecord {
        var query = [URLQueryItem(name: "expected_version", value: String(expectedVersion))]
        if let expectedEpoch, !expectedEpoch.isEmpty {
            query.append(URLQueryItem(name: "expected_epoch", value: expectedEpoch))
        }
        if saveSnapshot {
            query.append(URLQueryItem(name: "save_snapshot", value: "true"))
        }
        let req = try authenticatedRequest(
            path: "/api/v1/edits/\(fingerprint.lowercased())",
            method: "DELETE",
            queryItems: query
        )
        let obj = try await performEditMutationObject(req)
        return try Self.parseRemoteEditRecord(obj)
    }

    func fetchEditChanges(after: Int, limit: Int = 100) async throws -> PinejayEditChangesResponse {
        let req = try authenticatedRequest(
            path: "/api/v1/edits/changes",
            queryItems: [
                URLQueryItem(name: "after", value: String(max(0, after))),
                URLQueryItem(name: "limit", value: String(min(500, max(1, limit))))
            ]
        )
        let obj = try await performJSONObject(req, notifyUnauthorized: true)
        guard let epoch = obj["epoch"] as? String,
              let rawChanges = obj["changes"] as? [[String: Any]] else {
            throw PinejayAPIError.serverTooOld
        }
        let parsed = try rawChanges.map { try Self.parseRemoteEditRecord($0, fallbackEpoch: epoch) }
        return PinejayEditChangesResponse(
            epoch: epoch,
            changes: parsed,
            nextAfter: obj["next_after"] as? Int ?? after,
            hasMore: obj["has_more"] as? Bool ?? false,
            latestSeq: obj["latest_seq"] as? Int ?? after
        )
    }

    func listEditSnapshots(fingerprint: String) async throws -> [PinejayRemoteSnapshotMeta] {
        let req = try authenticatedRequest(path: "/api/v1/edits/\(fingerprint.lowercased())/snapshots")
        let obj = try await performJSONObject(req, notifyUnauthorized: true)
        let list = obj["snapshots"] as? [[String: Any]] ?? []
        return list.compactMap { item in
            guard let id = item["id"] as? Int, let version = item["version"] as? Int else { return nil }
            return PinejayRemoteSnapshotMeta(
                id: id,
                version: version,
                summary: Self.decodeSummary(item["summary"]),
                createdAt: item["created_at"] as? String
            )
        }
    }

    @discardableResult
    func createEditSnapshot(
        fingerprint: String,
        version: Int,
        stateJSON: String,
        unknownSlicesJSON: String?,
        summary: PinejayEditSummary?
    ) async throws -> PinejayRemoteSnapshotMeta {
        guard let stateDict = PinejayEditCodec.parseJSONObjectDict(stateJSON) else {
            throw PinejayAPIError.invalidResponse
        }
        var payload: [String: Any] = [
            "version": max(0, version),
            "state": stateDict
        ]
        if let unk = PinejayEditCodec.parseJSONObjectDict(unknownSlicesJSON) {
            payload["unknown_slices"] = unk
        }
        if let summary {
            payload["summary"] = summary.jsonObject()
        }
        var req = try authenticatedRequest(path: "/api/v1/edits/\(fingerprint.lowercased())/snapshots", method: "POST")
        req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        req.httpBody = try JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys])
        let obj = try await performJSONObject(req, notifyUnauthorized: true)
        guard let id = obj["id"] as? Int, let ver = obj["version"] as? Int else {
            throw PinejayAPIError.invalidResponse
        }
        return PinejayRemoteSnapshotMeta(
            id: id,
            version: ver,
            summary: Self.decodeSummary(obj["summary"]),
            createdAt: obj["created_at"] as? String
        )
    }

    func fetchEditSnapshot(fingerprint: String, snapshotID: Int) async throws -> PinejayRemoteSnapshotDetail {
        let req = try authenticatedRequest(path: "/api/v1/edits/\(fingerprint.lowercased())/snapshots/\(snapshotID)")
        let obj = try await performJSONObject(req, notifyUnauthorized: true)
        guard let id = obj["id"] as? Int,
              let ver = obj["version"] as? Int,
              let fp = obj["fingerprint"] as? String,
              let stateJSON = PinejayEditCodec.parseJSONObjectString(obj["state"]) else {
            throw PinejayAPIError.invalidResponse
        }
        return PinejayRemoteSnapshotDetail(
            id: id,
            version: ver,
            fingerprint: fp.lowercased(),
            stateJSON: stateJSON,
            unknownSlicesJSON: PinejayEditCodec.parseJSONObjectString(obj["unknown_slices"]),
            summary: Self.decodeSummary(obj["summary"]),
            createdAt: obj["created_at"] as? String
        )
    }

    // MARK: - 内部 JSON 与 409 冲突解析

    private func performJSONObject(_ req: URLRequest, notifyUnauthorized: Bool) async throws -> [String: Any] {
        let (data, response) = try await performData(req)
        guard let http = response as? HTTPURLResponse else { throw PinejayAPIError.invalidResponse }
        if http.statusCode == 404 {
            let envelope = try? JSONDecoder().decode(PinejayErrorEnvelope.self, from: data)
            if envelope?.error.code == "not_found" && envelope?.error.message == "没有这个地址" {
                throw PinejayAPIError.serverTooOld
            }
        }
        try validateStatus(http, body: data, notifyUnauthorized: notifyUnauthorized)
        guard let obj = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else {
            throw PinejayAPIError.invalidResponse
        }
        return obj
    }

    private func performEditMutationObject(_ req: URLRequest) async throws -> [String: Any] {
        let (data, response) = try await performData(req)
        guard let http = response as? HTTPURLResponse else { throw PinejayAPIError.invalidResponse }
        if http.statusCode == 409,
           let root = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
           let err = root["error"] as? [String: Any],
           (err["code"] as? String) == "conflict",
           let details = err["details"] as? [String: Any],
           let epoch = details["epoch"] as? String,
           let currentDict = details["current"] as? [String: Any],
           let current = try? Self.parseRemoteEditRecord(currentDict, fallbackEpoch: epoch) {
            let reasonStr = details["reason"] as? String ?? ""
            let reason = PinejayEditConflict.Reason(rawValue: reasonStr) ?? .unknown
            throw PinejayEditConflict(reason: reason, epoch: epoch, current: current)
        }
        try validateStatus(http, body: data, notifyUnauthorized: true)
        guard let obj = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else {
            throw PinejayAPIError.invalidResponse
        }
        return obj
    }

    private static func parseRemoteEditRecord(_ obj: [String: Any], fallbackEpoch: String? = nil) throws -> PinejayRemoteEditRecord {
        guard let fp = obj["fingerprint"] as? String,
              let epoch = (obj["epoch"] as? String) ?? fallbackEpoch else {
            throw PinejayAPIError.invalidResponse
        }
        let rawFiles = obj["files"] as? [[String: Any]] ?? []
        let files: [PinejayEditFileRef] = rawFiles.compactMap { f in
            guard let fid = f["file_id"] as? Int, let pid = f["photo_id"] as? Int else { return nil }
            return PinejayEditFileRef(fileID: fid, photoID: pid)
        }
        return PinejayRemoteEditRecord(
            epoch: epoch,
            fingerprint: fp.lowercased(),
            files: files,
            version: obj["version"] as? Int ?? 0,
            seq: obj["seq"] as? Int ?? 0,
            cleared: obj["cleared"] as? Bool ?? false,
            stateJSON: PinejayEditCodec.parseJSONObjectString(obj["state"]),
            unknownSlicesJSON: PinejayEditCodec.parseJSONObjectString(obj["unknown_slices"]),
            summary: decodeSummary(obj["summary"]),
            updatedAt: obj["updated_at"] as? String,
            snapshotsCount: obj["snapshots"] as? Int ?? 0
        )
    }

    private static func decodeSummary(_ raw: Any?) -> PinejayEditSummary? {
        guard let dict = raw as? [String: Any],
              let data = try? JSONSerialization.data(withJSONObject: dict) else {
            return nil
        }
        return try? JSONDecoder().decode(PinejayEditSummary.self, from: data)
    }
}
