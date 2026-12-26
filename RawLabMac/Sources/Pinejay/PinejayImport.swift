import Foundation
import RawLabKit
import SQLite3

struct PinejayImportItem: Sendable {
    let path: String
    let fingerprint: String
    let payload: Data
}

struct PinejayImportPlan: Sendable {
    var ready: [PinejayImportItem] = []
    var choices: [[PinejayImportItem]] = []
    var existing = 0
    var absent = 0
    var missing = 0
    var unreadable = 0

    func selected(_ paths: [String: String]) -> [PinejayImportItem] {
        ready + choices.compactMap { group in group.first { paths[$0.fingerprint] == $0.path } }
    }
}

struct PinejayImport: Sendable {
    let libraryID: String
    let client: PinejayClient
    let syncStore: PinejaySyncStore
    let cache: PinejayOriginalCache

    // 不经会迁移旧库、写通知的存储入口。只读连接也能看到尚在 WAL 中的已提交编辑。
    private func read(_ database: URL, plan: inout PinejayImportPlan) throws -> [String: [PinejayImportItem]] {
        guard FileManager.default.fileExists(atPath: database.path) else { return [:] }
        var db: OpaquePointer?
        defer { sqlite3_close(db) }
        guard sqlite3_open_v2(database.path, &db, SQLITE_OPEN_READONLY, nil) == SQLITE_OK else {
            throw CocoaError(.fileReadUnknown)
        }
        var stmt: OpaquePointer?
        defer { sqlite3_finalize(stmt) }
        let sql = """
        SELECT photo_key, identity_json, canonical_state_json, unknown_slices_json, is_unusable
        FROM edit_records WHERE deleted_tombstone = 0 ORDER BY photo_key
        """
        guard sqlite3_prepare_v2(db, sql, -1, &stmt, nil) == SQLITE_OK else { throw CocoaError(.fileReadCorruptFile) }
        var groups: [String: [PinejayImportItem]] = [:]
        let decoder = JSONDecoder()
        while true {
            try Task.checkCancellation()
            let result = sqlite3_step(stmt)
            if result == SQLITE_DONE { return groups }
            guard result == SQLITE_ROW else { throw CocoaError(.fileReadUnknown) }
            let path = String(cString: sqlite3_column_text(stmt, 0))
            if cache.isInsideCacheDirectory(path: path) { continue }
            if sqlite3_column_int(stmt, 4) != 0 { plan.unreadable += 1; continue }
            let identity = String(cString: sqlite3_column_text(stmt, 1))
            let url = URL(fileURLWithPath: path)
            guard let expected = try? decoder.decode(OriginalFileIdentity.self, from: Data(identity.utf8)),
                  expected.path == path, (try? OriginalFileIdentity(url)) == expected,
                  let fp = try? PinejayFingerprint.compute(for: url), (try? OriginalFileIdentity(url)) == expected else {
                plan.missing += 1
                continue
            }
            let state = String(cString: sqlite3_column_text(stmt, 2))
            let unknown = String(cString: sqlite3_column_text(stmt, 3))
            guard case .decoded(let edit) = PinejayEditCodec.decodeStateJSON(state, unknownSlicesJSON: unknown),
                  let object = PinejayEditCodec.parseJSONObjectDict(state),
                  let extra = PinejayEditCodec.parseJSONObjectDict(unknown) else {
                plan.unreadable += 1
                continue
            }
            if extra.isEmpty && MacEditPersistence.editedRevision(for: edit, atPath: path, analogAvailable: true) == nil { continue }
            // 同样的修法可能保存于不同时间。只在判断重复时忽略时间，上传保留原始字段。
            if let previous = groups[fp] {
                var comparable = object
                comparable.removeValue(forKey: "updatedAt")
                let duplicate = previous.contains { item in
                    guard let old = try? JSONSerialization.jsonObject(with: item.payload) as? [String: Any],
                          var oldState = old["state"] as? [String: Any],
                          let oldExtra = old["unknown_slices"] as? [String: Any] else { return false }
                    oldState.removeValue(forKey: "updatedAt")
                    return NSDictionary(dictionary: oldState).isEqual(to: comparable) && NSDictionary(dictionary: oldExtra).isEqual(to: extra)
                }
                if duplicate { continue }
            }
            let summary = PinejayEditCodec.extractSummary(from: edit)
            let payload = try JSONSerialization.data(withJSONObject: [
                "fingerprint": fp, "state": object, "unknown_slices": extra, "summary": summary.jsonObject()
            ], options: [.sortedKeys, .withoutEscapingSlashes])
            if payload.count > 2 * 1024 * 1024 { plan.unreadable += 1; continue }
            groups[fp, default: []].append(PinejayImportItem(path: path, fingerprint: fp, payload: payload))
        }
    }

    func scan(database: URL) async throws -> PinejayImportPlan {
        var plan = PinejayImportPlan()
        let groups = try read(database, plan: &plan)
        if groups.isEmpty { return plan }
        let keys = groups.keys.sorted()
        let existing = try await existingFingerprints(keys)
        for start in stride(from: 0, to: keys.count, by: 500) {
            try Task.checkCancellation()
            let batch = Array(keys[start...].prefix(500))
            let body = try JSONEncoder().encode(["fingerprints": batch])
            let result = try await post("/files/lookup", body: body)
            guard let matches = result["matches"] as? [String: [Any]] else { throw PinejayAPIError.invalidResponse }
            for fp in batch {
                guard let variants = groups[fp] else { continue }
                if existing.contains(fp) { plan.existing += 1 }
                else if matches[fp]?.isEmpty != false { plan.absent += 1 }
                else if variants.count > 1 { plan.choices.append(variants) }
                else { plan.ready.append(variants[0]) }
            }
        }
        return plan
    }

    // lookup 只返回文件。复用同步游标，另查此后新增的编辑和清除记录，不推进同步游标。
    private func existingFingerprints(_ keys: [String]) async throws -> Set<String> {
        var (epoch, after) = syncStore.syncCursor(for: libraryID)
        var existing = Set(keys.filter { (syncStore.remoteEdit(libraryID: libraryID, fingerprint: $0)?.version ?? 0) > 0 })
        while true {
            try Task.checkCancellation()
            let page = try await client.fetchEditChanges(after: after, limit: 500, expectedLibraryID: libraryID)
            if let old = epoch, old != page.epoch {
                epoch = page.epoch
                after = 0
                existing = []
                continue
            }
            epoch = page.epoch
            existing.formUnion(page.changes.map(\.fingerprint))
            if !page.hasMore { return existing }
            guard page.nextAfter > after else { throw PinejayAPIError.invalidResponse }
            after = page.nextAfter
        }
    }

    private func post(_ path: String, body: Data) async throws -> [String: Any] {
        try Task.checkCancellation()
        var request = try client.authenticatedRequest(path: "/api/v1" + path, method: "POST", expectedLibraryID: libraryID)
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.httpBody = body
        return try await client.performJSONObject(request, notifyUnauthorized: true)
    }

    func upload(_ items: [PinejayImportItem]) async throws -> Int {
        var sent = 0, imported = 0
        while sent < items.count {
            try Task.checkCancellation()
            var body = Data("{\"items\":[".utf8)
            var count = 0
            for item in items[sent...].prefix(500) {
                if body.count + item.payload.count + 3 > 3_000_000 { break }
                if count > 0 { body.append(44) }
                body.append(item.payload)
                count += 1
            }
            guard count > 0 else { throw PinejayAPIError.invalidResponse }
            body.append(contentsOf: "]}".utf8)
            let response = try await post("/edits/import", body: body)
            guard let added = response["imported"] as? [Any], let skipped = response["skipped"] as? [Any],
                  added.count + skipped.count == count else { throw PinejayAPIError.invalidResponse }
            imported += added.count
            sent += count
        }
        return imported
    }
}
