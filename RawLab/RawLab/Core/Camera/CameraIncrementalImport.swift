import Foundation

enum CameraImportFormat: String, Codable, CaseIterable, Identifiable {
    case raw, jpeg, rawAndJPEG

    var id: Self { self }
    var title: String {
        switch self {
        case .raw: return "RAW"
        case .jpeg: return "JPEG"
        case .rawAndJPEG: return "RAW + JPEG"
        }
    }

    var kinds: [String] {
        switch self {
        case .raw: return ["RAW"]
        case .jpeg: return ["JPEG"]
        case .rawAndJPEG: return ["RAW", "JPEG"]
        }
    }

    func includes(_ asset: CameraAssetSnapshot) -> Bool { kinds.contains(asset.kind) }
}

struct CameraJPEGOptions: Codable, Equatable {
    var adjust = false
    var longEdge: Int?
    var quality = 90

    var isValid: Bool {
        (1...100).contains(quality) && longEdge.map { (1...65535).contains($0) } != false
    }
}

struct CameraIncrementalPlan: Codable {
    let format: CameraImportFormat
    let jpeg: CameraJPEGOptions
    // Older manifests used one boundary for both formats.
    let boundary: CameraImportBoundary?
    var owner: UUID?
    var boundaries: [String: CameraImportBoundary]?
}

struct CameraImportBoundary: Codable {
    let date: Date
    let storage: Set<UInt32>
    let keys: Set<String>
    let anchors: Set<String>
    let owner: UUID

    static func latest(from assets: [CameraAssetSnapshot], storage: Set<UInt32>, owner: UUID) -> Self? {
        let dated = assets.compactMap { asset in asset.captureDate.map { (asset, $0) } }
        guard let date = dated.map(\.1).max() else { return nil }
        let tail = dated.filter { $0.1 == date }.map(\.0)
        return Self(date: date, storage: storage, keys: Set(tail.map(\.key)),
                    anchors: Set(tail.map(\.anchorKey)), owner: owner)
    }
}

struct CameraIncrementalScan {
    static let maximumAssets = 10_000

    let assets: [CameraRemoteAsset]
    let undatedCount: Int
    let start: Date
    let needsCutoffConfirmation: Bool
    let nextBoundaries: [String: CameraImportBoundary]

    init(assets: [CameraRemoteAsset], boundaries: [String: CameraImportBoundary], cutoff: Date, customCutoff: Date?,
         format: CameraImportFormat, includeUndated: Bool, savedKeys: Set<String> = [], skippedKeys: Set<String> = []) {
        let cutoffMs = Int64((cutoff.timeIntervalSince1970 * 1000.0).rounded())
        let customCutoffMs = customCutoff.map { Int64(($0.timeIntervalSince1970 * 1000.0).rounded()) }
        var swiftToCppKey: [String: String] = [:]
        var cppToSwiftKey: [String: String] = [:]
        for asset in assets {
            let s = asset.snapshot
            let cppKey = "\(s.effectiveSlot):\(s.storage):\(s.content):\(s.file):\(s.name):\(s.size)"
            swiftToCppKey[s.key] = cppKey
            cppToSwiftKey[cppKey] = s.key
        }
        let assetJSONs = assets.map(Self.remoteAssetJSON)
        var boundaryMap: [String: Any] = [:]
        for (k, b) in boundaries {
            boundaryMap[k] = [
                "date_ms": Int64((b.date.timeIntervalSince1970 * 1000.0).rounded()),
                "storage": b.storage.sorted(),
                "keys": b.keys.map { swiftToCppKey[$0] ?? $0 }.sorted(),
                "anchors": b.anchors.sorted(),
                "owner": b.owner.uuidString.lowercased()
            ]
        }
        var request: [String: Any] = [
            "assets": assetJSONs,
            "boundaries": boundaryMap,
            "cutoff_ms": cutoffMs,
            "allowed_kinds": format.kinds,
            "include_undated": includeUndated,
            "saved_keys": savedKeys.map { swiftToCppKey[$0] ?? $0 }.sorted(),
            "skipped_keys": skippedKeys.map { swiftToCppKey[$0] ?? $0 }.sorted()
        ]
        if let customCutoffMs { request["custom_cutoff_ms"] = customCutoffMs }
        if let reqData = try? JSONSerialization.data(withJSONObject: request, options: []),
           let reqStr = String(data: reqData, encoding: .utf8) {
            var blob = sony2fuji_blob()
            defer { sony2fuji_release_blob(&blob) }
            let status = reqStr.withCString { sony2fuji_sony_import_scan_json($0, &blob) }
            if status == SONY2FUJI_STATUS_OK, let ptr = blob.data, blob.size_bytes > 0,
               let resObj = try? JSONSerialization.jsonObject(with: Data(bytes: ptr, count: blob.size_bytes)) as? [String: Any] {
                let rawAssets = resObj["assets"] as? [[String: Any]] ?? []
                let byKey: [String: CameraRemoteAsset] = Dictionary(assets.map { ("\($0.owner.uuidString.lowercased()):\($0.snapshot.key)", $0) }, uniquingKeysWith: { first, _ in first })
                self.assets = rawAssets.compactMap { entry in
                    guard let snap = Self.decodeAsset(entry) else { return nil }
                    let lookup = "\(snap.owner.uuidString.lowercased()):\(snap.snapshot.key)"
                    return byKey[lookup] ?? snap
                }
                self.undatedCount = (resObj["undated_count"] as? NSNumber)?.intValue ?? 0
                let startMs = (resObj["start_ms"] as? NSNumber)?.int64Value ?? cutoffMs
                self.start = Date(timeIntervalSince1970: Double(startMs) / 1000.0)
                self.needsCutoffConfirmation = resObj["needs_cutoff_confirmation"] as? Bool ?? false
                var next: [String: CameraImportBoundary] = [:]
                if let nextObj = resObj["next_boundaries"] as? [String: [String: Any]] {
                    for (kind, bObj) in nextObj {
                        if let b = Self.decodeBoundary(bObj, cppToSwiftKey: cppToSwiftKey) {
                            next[kind] = b
                        }
                    }
                }
                self.nextBoundaries = next
                return
            }
        }
        self.assets = []
        self.undatedCount = 0
        self.start = cutoff
        self.needsCutoffConfirmation = false
        self.nextBoundaries = [:]
    }

    static func remoteAssetJSON(_ asset: CameraRemoteAsset) -> [String: Any] {
        [
            "owner": asset.owner.uuidString.lowercased(),
            "snapshot": snapshotJSON(asset.snapshot)
        ]
    }

    static func snapshotJSON(_ s: CameraAssetSnapshot) -> [String: Any] {
        [
            "content": s.content,
            "file": s.file,
            "storage": s.storage,
            "format": s.format,
            "name": s.name,
            "size": s.size,
            "created": s.created,
            "modified": s.modified,
            "slot": s.effectiveSlot,
            "kind": s.kind
        ]
    }

    private static func decodeAsset(_ obj: [String: Any]) -> CameraRemoteAsset? {
        guard let ownerStr = obj["owner"] as? String,
              let owner = UUID(uuidString: ownerStr),
              let sObj = obj["snapshot"] as? [String: Any] else { return nil }
        let snap = CameraAssetSnapshot(
            content: (sObj["content"] as? NSNumber)?.uint32Value ?? 0,
            file: (sObj["file"] as? NSNumber)?.uint32Value ?? 0,
            storage: (sObj["storage"] as? NSNumber)?.uint32Value ?? 0,
            format: (sObj["format"] as? NSNumber)?.uint16Value ?? 0,
            name: sObj["name"] as? String ?? "",
            size: (sObj["size"] as? NSNumber)?.uint64Value ?? 0,
            created: sObj["created"] as? String ?? "",
            modified: sObj["modified"] as? String ?? "",
            slot: (sObj["slot"] as? NSNumber)?.uint32Value ?? 1
        )
        return CameraRemoteAsset(owner: owner, snapshot: snap)
    }

    private static func decodeBoundary(_ obj: [String: Any], cppToSwiftKey: [String: String]) -> CameraImportBoundary? {
        guard let ownerStr = obj["owner"] as? String,
              let owner = UUID(uuidString: ownerStr),
              let dateMs = (obj["date_ms"] as? NSNumber)?.int64Value else { return nil }
        let storage = Set((obj["storage"] as? [NSNumber] ?? []).map(\.uint32Value))
        let keys = Set((obj["keys"] as? [String] ?? []).map { cppToSwiftKey[$0] ?? $0 })
        let anchors = Set(obj["anchors"] as? [String] ?? [])
        return CameraImportBoundary(
            date: Date(timeIntervalSince1970: Double(dateMs) / 1000.0),
            storage: storage,
            keys: keys,
            anchors: anchors,
            owner: owner
        )
    }
}

extension CameraTransferJob {
    func bindToListing(_ assets: [CameraRemoteAsset]) -> [UUID: CameraRemoteAsset] {
        guard !assets.isEmpty else { return [:] }
        let request: [String: Any] = [
            "original_listing_owner": originalListingOwner?.uuidString.lowercased() ?? "",
            "items": items.map { item -> [String: Any] in
                var entry: [String: Any] = [
                    "item_id": item.id.uuidString.lowercased(),
                    "asset": CameraIncrementalScan.snapshotJSON(item.asset)
                ]
                if let digest = item.sourceDigest {
                    entry["source_digest"] = digest
                }
                return entry
            },
            "assets": assets.map(CameraIncrementalScan.remoteAssetJSON)
        ]
        guard let reqData = try? JSONSerialization.data(withJSONObject: request, options: []),
              let reqStr = String(data: reqData, encoding: .utf8) else { return [:] }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = reqStr.withCString { sony2fuji_sony_import_bind_listing_json($0, &blob) }
        guard status == SONY2FUJI_STATUS_OK, let ptr = blob.data, blob.size_bytes > 0,
              let resObj = try? JSONSerialization.jsonObject(with: Data(bytes: ptr, count: blob.size_bytes)) as? [String: [String: Any]] else {
            return [:]
        }
        let byKey: [String: CameraRemoteAsset] = Dictionary(assets.map { ("\($0.owner.uuidString.lowercased()):\($0.snapshot.key)", $0) }, uniquingKeysWith: { first, _ in first })
        var out: [UUID: CameraRemoteAsset] = [:]
        for (idStr, entry) in resObj {
            guard let id = UUID(uuidString: idStr),
                  let ownerStr = entry["owner"] as? String,
                  let sObj = entry["snapshot"] as? [String: Any],
                  let name = sObj["name"] as? String else { continue }
            let slot = (sObj["slot"] as? NSNumber)?.uint32Value ?? 1
            let storageVal = (sObj["storage"] as? NSNumber)?.uint32Value ?? 0
            let content = (sObj["content"] as? NSNumber)?.uint32Value ?? 0
            let file = (sObj["file"] as? NSNumber)?.uint32Value ?? 0
            let format = (sObj["format"] as? NSNumber)?.uint16Value ?? 0
            let size = (sObj["size"] as? NSNumber)?.uint64Value ?? 0
            let created = sObj["created"] as? String ?? ""
            let modified = sObj["modified"] as? String ?? ""
            let snap = CameraAssetSnapshot(content: content, file: file, storage: storageVal, format: format, name: name, size: size, created: created, modified: modified, slot: slot)
            let lookup = "\(ownerStr.lowercased()):\(snap.key)"
            out[id] = byKey[lookup] ?? CameraRemoteAsset(owner: UUID(uuidString: ownerStr) ?? UUID(), snapshot: snap)
        }
        return out
    }
}

extension CameraAssetSnapshot {
    var captureDate: Date? {
        var epochMs: Int64 = 0
        var valid: Int32 = 0
        let status = created.withCString {
            sony2fuji_sony_import_parse_capture_date_ms(format, storage, $0, &epochMs, &valid)
        }
        guard status == SONY2FUJI_STATUS_OK, valid != 0 else { return nil }
        return Date(timeIntervalSince1970: Double(epochMs) / 1000.0)
    }

    var anchorKey: String {
        let base = "\(storage):\(format):\(name):\(size):\(created):\(modified)"
        return effectiveSlot == 1 ? base : "slot\(effectiveSlot):\(base)"
    }

    var withoutLocator: CameraAssetSnapshot {
        CameraAssetSnapshot(content: 0, file: 0, storage: storage, format: format, name: name,
                            size: size, created: created, modified: modified, slot: slot)
    }
}
