import CSony2Fuji
import Foundation

public enum AgentMaskEditReason: String, Sendable, Equatable {
    case ok = "ok"
    case hdrUnsupported = "hdr_unsupported"
    case multipleLists = "multiple_lists"
    case malformed = "malformed"
    case duplicateId = "duplicate_id"
    case limitExceeded = "limit_exceeded"
    case unknownKind = "unknown_kind"
    case missingData = "missing_data"
    case rasterMismatch = "raster_mismatch"

    init(cReason: sony2fuji_agent_mask_edit_reason) {
        switch cReason {
        case SONY2FUJI_AGENT_MASK_EDIT_OK: self = .ok
        case SONY2FUJI_AGENT_MASK_EDIT_HDR_UNSUPPORTED: self = .hdrUnsupported
        case SONY2FUJI_AGENT_MASK_EDIT_MULTIPLE_LISTS: self = .multipleLists
        case SONY2FUJI_AGENT_MASK_EDIT_MALFORMED: self = .malformed
        case SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID: self = .duplicateId
        case SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED: self = .limitExceeded
        case SONY2FUJI_AGENT_MASK_EDIT_UNKNOWN_KIND: self = .unknownKind
        case SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA: self = .missingData
        case SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH: self = .rasterMismatch
        default: self = .malformed
        }
    }
}

public struct AgentMaskEditCoreResult: Sendable, Equatable {
    public let reason: AgentMaskEditReason
    public let addedLayers: Int
    public let changedLayers: Int
    public let removedLayers: Int
    public let canonicalMasksJSON: String
    public let detail: String

    public var isAccepted: Bool { reason == .ok }
    public var hasChanges: Bool { addedLayers > 0 || changedLayers > 0 || removedLayers > 0 }
}

public enum AgentMaskEditBridge {
    public static func apply(storedMasksJSON: String, editJSON: String) -> AgentMaskEditCoreResult {
        var res = sony2fuji_agent_mask_edit_result_v1()
        res.version = SONY2FUJI_AGENT_MASK_EDIT_RESULT_VERSION
        res.struct_size = UInt32(MemoryLayout<sony2fuji_agent_mask_edit_result_v1>.size)
        defer {
            sony2fuji_release_blob(&res.canonical_masks_json)
            sony2fuji_release_blob(&res.detail_utf8)
        }
        let status = storedMasksJSON.withCString { sPtr in
            editJSON.withCString { ePtr in
                sony2fuji_apply_agent_mask_edit(sPtr, ePtr, &res)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else {
            return AgentMaskEditCoreResult(
                reason: .malformed,
                addedLayers: 0,
                changedLayers: 0,
                removedLayers: 0,
                canonicalMasksJSON: "",
                detail: "Core mask edit FFI failed"
            )
        }
        let json = res.canonical_masks_json.data.map {
            String(decoding: Data(bytes: $0, count: res.canonical_masks_json.size_bytes), as: UTF8.self)
        } ?? ""
        let detail = res.detail_utf8.data.map {
            String(decoding: Data(bytes: $0, count: res.detail_utf8.size_bytes), as: UTF8.self)
        } ?? ""
        return AgentMaskEditCoreResult(
            reason: AgentMaskEditReason(cReason: res.reason),
            addedLayers: Int(res.added_layers),
            changedLayers: Int(res.changed_layers),
            removedLayers: Int(res.removed_layers),
            canonicalMasksJSON: json,
            detail: detail
        )
    }
}
