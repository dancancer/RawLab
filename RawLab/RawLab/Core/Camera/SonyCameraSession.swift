import Foundation
import CryptoKit

enum CameraSessionPurpose { case importing, tethering }
enum CameraContentsFamily { case mobile, legacy }

/// Thin `CameraByteChannel` driver over `lutools`'s unified Sony PTP/IP session state machine.
/// Production `SonyCameraSession` cutover remains deferred pending streaming C ABI download/getters
/// and physical Sony camera hardware verification (while `sony2fuji_sony_{ptpip,ssh,import}_*`
/// primitives are active in `SonyCameraSession`, `CameraNetwork`, and `CameraOriginalStore`).
final class SonyPtpipSessionDriver {
    private let handle: OpaquePointer
    private let command: CameraByteChannel
    private var event: CameraByteChannel?
    private let openEvent: (() throws -> CameraByteChannel)?

    init(
        purpose: CameraSessionPurpose,
        clientID: UUID,
        clientName: String = "RawLab",
        command: CameraByteChannel,
        openEvent: (() throws -> CameraByteChannel)? = nil
    ) throws {
        self.command = command
        self.openEvent = openEvent
        var guid = clientID.uuid
        var ptr: OpaquePointer?
        let cPurpose = purpose == .tethering ? SONY2FUJI_SONY_SESSION_TETHERING : SONY2FUJI_SONY_SESSION_IMPORTING
        let status = withUnsafeBytes(of: &guid) { rawID -> sony2fuji_status in
            let guidPtr = rawID.bindMemory(to: UInt8.self).baseAddress
            return clientName.withCString { namePtr in
                sony2fuji_sony_session_create(cPurpose, guidPtr, namePtr, &ptr)
            }
        }
        guard status == SONY2FUJI_STATUS_OK, let ptr else {
            throw CameraProtocolError.invalid("Unable to create Sony PTP/IP session machine")
        }
        self.handle = ptr
    }

    deinit {
        sony2fuji_sony_session_destroy(handle)
    }

    private func nowMs() -> UInt64 {
        UInt64(ProcessInfo.processInfo.systemUptime * 1000.0)
    }

    func handshake() throws {
        guard sony2fuji_sony_session_begin_handshake(handle, nowMs()) == SONY2FUJI_STATUS_OK else {
            throw CameraProtocolError.invalid(lastError())
        }
        try drive()
    }

    func keepAlive() throws {
        guard sony2fuji_sony_session_begin_keep_alive(handle) == SONY2FUJI_STATUS_OK else {
            throw CameraProtocolError.invalid(lastError())
        }
        try drive()
    }

    func listAssets(owner: UUID) throws -> [CameraRemoteAsset] {
        guard sony2fuji_sony_session_begin_list_assets(handle) == SONY2FUJI_STATUS_OK else {
            throw CameraProtocolError.invalid(lastError())
        }
        try drive()
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        guard sony2fuji_sony_session_get_assets_json(handle, &blob) == SONY2FUJI_STATUS_OK else {
            throw CameraProtocolError.invalid(lastError())
        }
        guard let ptr = blob.data, blob.size_bytes > 0 else { return [] }
        let arr = (try? JSONSerialization.jsonObject(with: Data(bytes: ptr, count: blob.size_bytes)) as? [[String: Any]]) ?? []
        return arr.compactMap { entry in
            guard let sObj = entry["snapshot"] as? [String: Any] else { return nil }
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
    }

    func preview(content: UInt32, file: UInt32, slot: UInt32, large: Bool) throws -> Data {
        guard sony2fuji_sony_session_begin_preview(handle, content, file, slot, large ? 1 : 0) == SONY2FUJI_STATUS_OK else {
            throw CameraProtocolError.invalid(lastError())
        }
        try drive()
        return try readResultBlob()
    }

    func download(content: UInt32, file: UInt32, slot: UInt32, sizeBytes: UInt64) throws -> Data {
        guard sony2fuji_sony_session_begin_download(handle, content, file, slot, sizeBytes) == SONY2FUJI_STATUS_OK else {
            throw CameraProtocolError.invalid(lastError())
        }
        try drive()
        return try readResultBlob()
    }

    func finish() throws {
        guard sony2fuji_sony_session_begin_finish(handle) == SONY2FUJI_STATUS_OK else {
            throw CameraProtocolError.invalid(lastError())
        }
        try drive()
    }

    private func readResultBlob() throws -> Data {
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        guard sony2fuji_sony_session_get_result_blob(handle, &blob) == SONY2FUJI_STATUS_OK else {
            throw CameraProtocolError.invalid(lastError())
        }
        guard let ptr = blob.data, blob.size_bytes > 0 else { return Data() }
        return Data(bytes: ptr, count: blob.size_bytes)
    }

    private func lastError() -> String {
        sony2fuji_sony_session_last_error(handle).map { String(cString: $0) } ?? "PTP/IP session error"
    }

    private func drive() throws {
        while true {
            var action = SONY2FUJI_SONY_SESSION_ACTION_ERROR
            var neededBytes = 0
            var sleepMs: UInt32 = 0
            guard sony2fuji_sony_session_step(handle, nowMs(), &action, &neededBytes, &sleepMs) == SONY2FUJI_STATUS_OK else {
                throw CameraProtocolError.invalid(lastError())
            }
            switch action {
            case SONY2FUJI_SONY_SESSION_ACTION_DONE:
                return
            case SONY2FUJI_SONY_SESSION_ACTION_SEND_CMD:
                var blob = sony2fuji_blob()
                defer { sony2fuji_release_blob(&blob) }
                guard sony2fuji_sony_session_take_cmd_outgoing(handle, &blob) == SONY2FUJI_STATUS_OK else {
                    throw CameraProtocolError.invalid(lastError())
                }
                if let ptr = blob.data, blob.size_bytes > 0 {
                    try command.write(Data(bytes: ptr, count: blob.size_bytes))
                }
            case SONY2FUJI_SONY_SESSION_ACTION_RECV_CMD:
                let chunk = try command.read(max(1, neededBytes))
                let feedStatus = chunk.withUnsafeBytes { raw in
                    sony2fuji_sony_session_feed_cmd(handle, raw.bindMemory(to: UInt8.self).baseAddress, raw.count)
                }
                guard feedStatus == SONY2FUJI_STATUS_OK else {
                    throw CameraProtocolError.invalid(lastError())
                }
            case SONY2FUJI_SONY_SESSION_ACTION_OPEN_EVT:
                if let openEvent {
                    event = try openEvent()
                }
                guard sony2fuji_sony_session_notify_evt_opened(handle) == SONY2FUJI_STATUS_OK else {
                    throw CameraProtocolError.invalid(lastError())
                }
            case SONY2FUJI_SONY_SESSION_ACTION_SEND_EVT:
                var blob = sony2fuji_blob()
                defer { sony2fuji_release_blob(&blob) }
                guard sony2fuji_sony_session_take_evt_outgoing(handle, &blob) == SONY2FUJI_STATUS_OK else {
                    throw CameraProtocolError.invalid(lastError())
                }
                if let evt = event, let ptr = blob.data, blob.size_bytes > 0 {
                    try evt.write(Data(bytes: ptr, count: blob.size_bytes))
                }
            case SONY2FUJI_SONY_SESSION_ACTION_RECV_EVT:
                guard let evt = event else {
                    throw CameraProtocolError.invalid("Missing event channel")
                }
                let chunk = try evt.read(max(1, neededBytes))
                var evtCode: UInt16 = 0
                var hasEvt: Int32 = 0
                let feedStatus = chunk.withUnsafeBytes { raw in
                    sony2fuji_sony_session_feed_evt(handle, raw.bindMemory(to: UInt8.self).baseAddress, raw.count, &evtCode, &hasEvt)
                }
                guard feedStatus == SONY2FUJI_STATUS_OK else {
                    throw CameraProtocolError.invalid(lastError())
                }
            case SONY2FUJI_SONY_SESSION_ACTION_SLEEP_MS:
                if sleepMs > 0 {
                    Thread.sleep(forTimeInterval: Double(sleepMs) / 1000.0)
                }
            default:
                throw CameraProtocolError.invalid(lastError())
            }
        }
    }
}

struct CameraFocusPointResult {
    let properties: [UInt16: CameraProperty]
    let focusLocked: Bool
}

final class SonyCameraSession {
    static let maximumListedAssets = 10_000
    static let maximumMobilePages = 1_000
    static let mobileDownloadChunkSize: UInt64 = 16 << 20
    static let fallbackMobileDownloadChunkSize: UInt64 = 4 << 20
    static let progressReportInterval: UInt64 = 512 << 10
    static let slotDatesLimit = CameraWire.slotDatesLimit
    private static let chunkSizeRejectionCodes: Set<UInt16> = [0x201d, 0x2006, 0x2002]
    private static let remoteInitRetryOps: Set<UInt16> = [0x923b, 0x923c]
    private static let remoteInitRetryCodes: Set<UInt16> = [0x2002, 0x2005, 0x201e]

    let id = UUID()
    let device: CameraDeviceIdentity
    let family: CameraContentsFamily?
    let purpose: CameraSessionPurpose
    let client: CameraPTPClient
    private(set) var controls: Set<UInt16> = []
    private(set) var enumTables = 2
    private(set) var remoteReady = false
    private(set) var contentsEntered = false
    private var remoteReadyAt: TimeInterval = 0
    private var activeMobileDownloadChunkSize: UInt64 = SonyCameraSession.mobileDownloadChunkSize
    private let stateLock = NSLock()
    private var stopping = false, capturing = false

    static func open(host: String, purpose: CameraSessionPurpose, clientID: UUID,
                     openChannel: ((UInt16) throws -> CameraByteChannel)? = nil,
                     register: (CameraPTPClient) -> Void) throws -> SonyCameraSession {
        let openPTP: () throws -> CameraByteChannel = {
            if let openChannel {
                return try openChannel(15740)
            }
            return try CameraTCPChannel(host: host)
        }
        let command = try openPTP()
        let client = CameraPTPClient(command: command, event: nil)
        register(client)
        do {
            try client.initialize(clientID: clientID, openEvent: openPTP)
            return try SonyCameraSession(client: client, purpose: purpose)
        } catch { client.close(); throw error }
    }

    init(client: CameraPTPClient, purpose: CameraSessionPurpose) throws {
        self.client = client; self.purpose = purpose
        device = try CameraWire.device(client.operation(0x1001, requiresData: true, limit: 1 << 20))
        family = device.supportsMobileContents ? .mobile : device.supportsLegacyContents ? .legacy : nil
        do {
            guard device.operations.contains(0x1002) else { throw CameraProtocolError.unsupported("Camera session operation is unavailable") }
            _ = try client.operation(0x1002, parameters: [1])
            if purpose == .tethering || family == .legacy { try initializeRemote() }
            if purpose == .importing {
                guard family != nil else { throw CameraProtocolError.unsupported("Original photo browsing is unavailable in this camera mode") }
                if family == .legacy { try enterContents() }
            }
        } catch { client.close(); throw error }
    }

    var stopped: Bool { stateLock.lock(); defer { stateLock.unlock() }; return stopping || client.isClosed }
    /// 只读 GetDeviceInfo：空闲导入期间维持相机会话（含 SSH 隧道）不因无流量被相机断开。
    func keepAlive() throws {
        try checkRunning()
        _ = try client.operation(0x1001, requiresData: true, limit: 1 << 20)
    }
    func checkRunning() throws { if stopped { throw CameraProtocolError.cancelled } }
    func requestStop() {
        stateLock.lock(); stopping = true; let mayClose = !capturing; stateLock.unlock()
        if mayClose { client.close() }
    }
    func close() { requestStop() }
    func finish() {
        if contentsEntered, !client.isClosed { _ = try? client.operation(0x9212, parameters: [2, 0, 1]) }
        requestStop()
    }
    private func pause(_ duration: TimeInterval, allowStopped: Bool = false) throws {
        let until = ProcessInfo.processInfo.systemUptime + duration
        while ProcessInfo.processInfo.systemUptime < until {
            if !allowStopped { try checkRunning() }
            Thread.sleep(forTimeInterval: min(0.05, max(0, until - ProcessInfo.processInfo.systemUptime)))
        }
    }

    private func initializeRemote() throws {
        guard device.operations.isSuperset(of: [0x9201, 0x9202, 0x9209]) else {
            throw CameraProtocolError.unsupported("Remote shooting protocol is unavailable")
        }
        _ = try client.operation(0x9201, parameters: [1, 0, 0], limit: 65536)
        _ = try client.operation(0x9201, parameters: [2, 0, 0], limit: 65536)
        var initialized = false
        for _ in 0..<20 {
            try checkRunning()
            let bytes = try client.operation(0x9202, parameters: [0x12c, 1], requiresData: true, limit: 65536)
            if !bytes.isEmpty {
                let raw = Array(bytes)
                var version: UInt16 = 0
                var tables: Int32 = 1
                var descPtr: OpaquePointer?
                let st = raw.withUnsafeBufferPointer { buf in
                    sony2fuji_sony_parse_remote_descriptor(buf.baseAddress, buf.count, &version, &tables, &descPtr)
                }
                if st == SONY2FUJI_STATUS_UNSUPPORTED {
                    throw CameraProtocolError.unsupported("Unsupported Sony remote descriptor version")
                }
                guard st == SONY2FUJI_STATUS_OK, let descPtr else {
                    throw CameraProtocolError.invalid("Invalid Sony remote descriptor")
                }
                defer { sony2fuji_sony_remote_descriptor_free(descPtr) }
                var propCount: UInt32 = 0
                var ctrlCount: UInt32 = 0
                guard sony2fuji_sony_remote_descriptor_properties(descPtr, nil, 0, &propCount) == SONY2FUJI_STATUS_OK,
                      sony2fuji_sony_remote_descriptor_controls(descPtr, nil, 0, &ctrlCount) == SONY2FUJI_STATUS_OK else {
                    throw CameraProtocolError.invalid("Invalid Sony remote descriptor")
                }
                var props = [UInt16](repeating: 0, count: Int(propCount))
                if propCount > 0 {
                    _ = props.withUnsafeMutableBufferPointer { buf in
                        sony2fuji_sony_remote_descriptor_properties(descPtr, buf.baseAddress, propCount, &propCount)
                    }
                }
                var ctrls = [UInt16](repeating: 0, count: Int(ctrlCount))
                if ctrlCount > 0 {
                    _ = ctrls.withUnsafeMutableBufferPointer { buf in
                        sony2fuji_sony_remote_descriptor_controls(descPtr, buf.baseAddress, ctrlCount, &ctrlCount)
                    }
                }
                controls = Set(ctrls.prefix(Int(ctrlCount)))
                enumTables = Int(tables)
                if propCount > 0 || ctrlCount > 0 { initialized = true; break }
            }
            try pause(0.1)
        }
        guard initialized else { throw CameraProtocolError.timeout }
        _ = try client.operation(0x9201, parameters: [3, 0, 0], limit: 65536)
        remoteReady = true; remoteReadyAt = ProcessInfo.processInfo.systemUptime
        if purpose == .tethering, family == .legacy { try pause(3.5) }
    }

    private func storageIDs() throws -> [UInt32] {
        var reader = CameraDataReader(try client.operation(0x1004, requiresData: true, limit: 4096))
        let count = Int(try reader.u32())
        guard count <= 32, reader.remaining == count * 4 else { throw CameraProtocolError.invalid("Invalid camera storage list") }
        return try (0..<count).map { _ in try reader.u32() }
    }
    private func enterContents() throws {
        guard family == .legacy, remoteReady else { throw CameraProtocolError.unsupported("Legacy contents mode is unavailable") }
        try pause(max(0, 3.5 - (ProcessInfo.processInfo.systemUptime - remoteReadyAt)))
        _ = try client.operation(0x9212, parameters: [2, 1, 0])
        contentsEntered = true
        for _ in 0..<20 {
            let ids = try storageIDs()
            if !ids.isEmpty { return }
            try pause(0.25)
        }
        throw CameraProtocolError.unsupported("Camera card is not available")
    }

    private enum MobileSlotState {
        case hasPhotos, empty, unknown
    }

    private func probeMobileSlot(_ slot: UInt32) throws -> MobileSlotState {
        do {
            let bytes = try client.operation(0x923b, parameters: [slot], requiresData: true, limit: Self.slotDatesLimit)
            return try CameraWire.slotDateCount(bytes) > 0 ? .hasPhotos : .empty
        } catch CameraProtocolError.response(let op, let code) where op == 0x923b {
            if code == 0x201d || code == 0x2013 { return .empty }
            if slot == 1 && Self.remoteInitRetryCodes.contains(code) {
                throw CameraProtocolError.response(op, code)
            }
            return slot == 1 ? .unknown : .empty
        }
    }

    private func listMobileSlot(_ slot: UInt32, into assets: inout [CameraRemoteAsset], seen: inout Set<String>) throws {
        var cursor: UInt64 = 0
        for _ in 0..<Self.maximumMobilePages {
            try checkRunning()
            let bytes = try client.operation(
                0x923c,
                parameters: [UInt32(truncatingIfNeeded: cursor), UInt32(cursor >> 32), 100, slot, 0],
                requiresData: true,
                limit: CameraWire.dataLimit
            )
            let page = try CameraWire.mobilePage(bytes, owner: id, slot: slot)
            for asset in page.assets where seen.insert(asset.snapshot.key).inserted {
                assets.append(asset)
            }
            guard assets.count <= Self.maximumListedAssets else { throw CameraProtocolError.photoLimitExceeded }
            if page.count < 100 { return }
            guard page.cursor > cursor else { throw CameraProtocolError.invalid("Camera page cursor did not advance") }
            cursor = page.cursor
        }
        throw CameraProtocolError.photoLimitExceeded
    }

    private func listMobileAssets() throws -> [CameraRemoteAsset] {
        var assets: [CameraRemoteAsset] = [], seen: Set<String> = []
        if device.operations.contains(0x923b) {
            let slot1 = try probeMobileSlot(1)
            if slot1 != .empty {
                try listMobileSlot(1, into: &assets, seen: &seen)
            }
            let slot2 = try probeMobileSlot(2)
            if slot2 == .hasPhotos {
                try listMobileSlot(2, into: &assets, seen: &seen)
            }
            return assets
        }
        try listMobileSlot(1, into: &assets, seen: &seen)
        return assets
    }

    func legacyHandles() throws -> [UInt32] {
        try checkRunning()
        guard family == .legacy, contentsEntered else {
            throw CameraProtocolError.unsupported("Open a separate card session before reading legacy contents")
        }
        do {
            var seen: Set<UInt32> = [], ordered: [UInt32] = []
            for storage in try storageIDs() {
                var reader = CameraDataReader(try client.operation(0x1007, parameters: [storage, 0, 0], requiresData: true, limit: CameraWire.dataLimit))
                let count = Int(try reader.u32())
                guard count >= 0, reader.remaining == count * 4 else { throw CameraProtocolError.invalid("Invalid camera object handles") }
                guard count <= Self.maximumListedAssets, seen.count + count <= Self.maximumListedAssets else {
                    throw CameraProtocolError.photoLimitExceeded
                }
                ordered.reserveCapacity(ordered.count + count)
                for _ in 0..<count {
                    try checkRunning()
                    let handle = try reader.u32()
                    guard seen.insert(handle).inserted else { throw CameraProtocolError.invalid("Duplicate camera handles") }
                    ordered.append(handle)
                }
            }
            return ordered
        } catch CameraProtocolError.response(let op, let code) { throw CameraProtocolError.response(op, code) }
        catch CameraProtocolError.photoLimitExceeded { throw CameraProtocolError.photoLimitExceeded }
        catch { client.close(); throw error }
    }

    func inspectLegacyHandles(_ handles: ArraySlice<UInt32>) throws -> [CameraRemoteAsset] {
        try checkRunning()
        guard family == .legacy, contentsEntered else {
            throw CameraProtocolError.unsupported("Open a separate card session before reading legacy contents")
        }
        do {
            var assets: [CameraRemoteAsset] = []
            for handle in handles {
                try checkRunning()
                let asset = try legacyAsset(handle)
                if CameraWire.photoName(asset.snapshot.name), asset.snapshot.size > 0 { assets.append(asset) }
            }
            return assets
        } catch CameraProtocolError.response(let op, let code) { throw CameraProtocolError.response(op, code) }
        catch { client.close(); throw error }
    }

    func listAssets() throws -> [CameraRemoteAsset] {
        try checkRunning()
        do {
            switch family {
            case .mobile:
                do {
                    return try listMobileAssets()
                } catch CameraProtocolError.response(let op, let code)
                    where purpose == .importing && !remoteReady &&
                        Self.remoteInitRetryOps.contains(op) &&
                        Self.remoteInitRetryCodes.contains(code) &&
                        device.operations.isSuperset(of: [0x9201, 0x9202, 0x9209]) {
                    try initializeRemote()
                    return try listMobileAssets()
                }
            case .legacy:
                let handles = try legacyHandles()
                return try inspectLegacyHandles(handles[...])
            case nil: throw CameraProtocolError.unsupported("Original photo browsing is unavailable")
            }
        } catch CameraProtocolError.response(let op, let code) { throw CameraProtocolError.response(op, code) }
        catch CameraProtocolError.photoLimitExceeded { throw CameraProtocolError.photoLimitExceeded }
        catch { client.close(); throw error }
    }
    private func legacyAsset(_ handle: UInt32) throws -> CameraRemoteAsset {
        try CameraWire.legacyObject(handle, bytes: client.operation(0x1008, parameters: [handle], requiresData: true, limit: 4096), owner: id)
    }
    func preview(_ asset: CameraRemoteAsset, large: Bool = false) throws -> Data {
        try checkRunning()
        guard asset.owner == id else { throw CameraProtocolError.invalid("Camera photo belongs to another session") }
        if family == .mobile {
            guard device.operations.contains(0x923e) else { throw CameraProtocolError.unsupported("Camera previews are unavailable") }
            return try client.operation(0x923e, parameters: [asset.snapshot.content, asset.snapshot.effectiveSlot << 24 | asset.snapshot.file, large ? 2 : 1],
                                        requiresData: true, limit: large ? 8 << 20 : 2 << 20)
        }
        guard contentsEntered, device.operations.contains(0x100a) else { throw CameraProtocolError.unsupported("Camera thumbnails are unavailable") }
        return try client.operation(0x100a, parameters: [asset.snapshot.content], requiresData: true, limit: 2 << 20)
    }

    func download(_ asset: CameraRemoteAsset, to handle: FileHandle, progress: (UInt64) -> Void) throws -> String {
        let digest = try readOriginal(asset, progress: progress) { try handle.write(contentsOf: $0) }
        try handle.synchronize()
        return digest
    }

    func originalDigest(_ asset: CameraRemoteAsset, progress: (UInt64) -> Void) throws -> String {
        try readOriginal(asset, progress: progress) { _ in }
    }

    func readMobileRange(_ asset: CameraRemoteAsset, offset: UInt64, length: Int) throws -> Data {
        try checkRunning()
        guard family == .mobile, asset.owner == id, asset.snapshot.transferable,
              length > 0, UInt64(length) <= asset.snapshot.size, offset <= asset.snapshot.size - UInt64(length) else {
            throw CameraProtocolError.unsupported("Mobile range read is unavailable")
        }
        let bytes = try client.operation(0x923d, parameters: [
            asset.snapshot.content, asset.snapshot.effectiveSlot << 24 | asset.snapshot.file,
            UInt32(truncatingIfNeeded: offset), UInt32(offset >> 32), UInt32(length)
        ], requiresData: true, limit: length)
        guard bytes.count == length else { throw CameraProtocolError.transientTransfer("Original chunk size changed") }
        return bytes
    }

    private func hasMobileAsset(_ asset: CameraRemoteAsset) throws -> Bool {
        guard let targetCreated = UInt64(asset.snapshot.created) else {
            return try listAssets().contains(where: { $0.snapshot == asset.snapshot })
        }
        let slot = asset.snapshot.effectiveSlot
        var cursor: UInt64 = targetCreated > 0 ? targetCreated - 1 : 0
        do {
            for _ in 0..<Self.maximumMobilePages {
                try checkRunning()
                let bytes = try client.operation(
                    0x923c,
                    parameters: [UInt32(truncatingIfNeeded: cursor), UInt32(cursor >> 32), 100, slot, 0],
                    requiresData: true,
                    limit: CameraWire.dataLimit
                )
                let page = try CameraWire.mobilePage(bytes, owner: id, slot: slot)
                if page.assets.contains(where: { $0.snapshot == asset.snapshot }) {
                    return true
                }
                if page.count < 100 || page.cursor > targetCreated {
                    return false
                }
                guard page.cursor > cursor else {
                    throw CameraProtocolError.invalid("Camera page cursor did not advance")
                }
                cursor = page.cursor
            }
            return false
        } catch CameraProtocolError.response(let op, let code) {
            throw CameraProtocolError.response(op, code)
        } catch {
            client.close()
            throw error
        }
    }

    private func readOriginal(_ asset: CameraRemoteAsset, progress: (UInt64) -> Void,
                              consume: (Data) throws -> Void) throws -> String {
        try checkRunning()
        guard asset.owner == id, asset.snapshot.transferable else { throw CameraProtocolError.invalid("Camera original is outside this session or budget") }
        var digest = SHA256(), received: UInt64 = 0, lastReported: UInt64 = 0, prefix = Data()
        func receive(_ data: Data) throws {
            try checkRunning()
            if prefix.count < 4 { prefix.append(data.prefix(4 - prefix.count)) }
            try consume(data)
            digest.update(data: data)
            received += UInt64(data.count)
            if received == asset.snapshot.size || lastReported == 0 || received - lastReported >= Self.progressReportInterval {
                lastReported = received
                progress(received)
            }
        }
        if family == .mobile {
            let slot = asset.snapshot.effectiveSlot
            while received < asset.snapshot.size {
                var attemptChunkLimit = activeMobileDownloadChunkSize
                var retryingWithFallback = false
                while true {
                    let count = min(attemptChunkLimit, asset.snapshot.size - received)
                    let startOffset = received
                    do {
                        try client.streamOperation(
                            0x923d,
                            parameters: [asset.snapshot.content, slot << 24 | asset.snapshot.file,
                                         UInt32(truncatingIfNeeded: startOffset), UInt32(startOffset >> 32), UInt32(count)],
                            requiresData: true,
                            limit: count,
                            exactSize: nil,
                            sink: receive
                        )
                    } catch CameraProtocolError.response(_, let code)
                        where !retryingWithFallback && received == startOffset && count > Self.fallbackMobileDownloadChunkSize &&
                            Self.chunkSizeRejectionCodes.contains(code) && !stopped {
                        attemptChunkLimit = Self.fallbackMobileDownloadChunkSize
                        retryingWithFallback = true
                        continue
                    }
                    guard received - startOffset == count else { throw CameraProtocolError.transientTransfer("Original chunk size changed") }
                    if retryingWithFallback {
                        activeMobileDownloadChunkSize = Self.fallbackMobileDownloadChunkSize
                    }
                    if received > lastReported {
                        lastReported = received
                        progress(received)
                    }
                    break
                }
            }
            guard try hasMobileAsset(asset) else { throw CameraProtocolError.transientTransfer("Original metadata changed during transfer") }
        } else {
            guard contentsEntered, try legacyAsset(asset.snapshot.content).snapshot == asset.snapshot else { throw CameraProtocolError.transientTransfer("Original metadata changed before transfer") }
            try client.streamObject(handle: asset.snapshot.content, size: asset.snapshot.size, sink: receive)
            guard try legacyAsset(asset.snapshot.content).snapshot == asset.snapshot else { throw CameraProtocolError.transientTransfer("Original metadata changed during transfer") }
        }
        guard received == asset.snapshot.size else { throw CameraProtocolError.invalid("Original size mismatch") }
        try CameraWire.validateHeader(name: asset.snapshot.name, data: prefix)
        return digest.finalize().map { String(format: "%02x", $0) }.joined()
    }

    func properties() throws -> [UInt16: CameraProperty] {
        try checkRunning()
        guard remoteReady else { throw CameraProtocolError.unsupported("Remote properties are unavailable") }
        for attempt in 0...2 {
            do {
                return try CameraWire.properties(client.operation(0x9209, parameters: enumTables == 1 ? [] : [0],
                    requiresData: true, limit: CameraWire.dataLimit), enumTables: enumTables)
            } catch CameraProtocolError.response(let op, let code) {
                if op == 0x9209 && code == 0x2019 && attempt < 2 && !stopped {
                    try pause(0.1 * Double(attempt + 1))
                    continue
                }
                throw CameraProtocolError.response(op, code)
            } catch {
                client.close()
                throw error
            }
        }
        throw CameraProtocolError.response(0x9209, 0x2019)
    }
    var canWriteParameters: Bool {
        purpose == .tethering && remoteReady && !contentsEntered && !stopped && enumTables == 2 && device.operations.contains(0x9205)
    }
    var hasShutter: Bool {
        purpose == .tethering && remoteReady && !contentsEntered && !stopped &&
            device.operations.contains(0x9207) && controls.isSuperset(of: [0xd2c1, 0xd2c2])
    }
    func captureReady(_ properties: [UInt16: CameraProperty], cardConfirmed: Bool) -> Bool {
        guard hasShutter, family != nil, properties[0x5013]?.number == 1 else { return false }
        if family == .mobile, let destination = properties[0xd222]?.number { return destination & 0x10 != 0 }
        return cardConfirmed
    }
    static func parameterType(_ code: UInt16) -> UInt16? {
        switch code {
        case 0x5005, 0x5007, 0x500a, 0xd20f, 0xd22c: return 4
        case 0x5010: return 3
        case 0xd20d, 0xd21e, 0xd226: return 6
        default: return nil
        }
    }
    static func isFocusLocked(_ properties: [UInt16: CameraProperty]) -> Bool {
        CameraWire.withPropertyTable(properties) { table in
            var locked: Int32 = 0
            sony2fuji_sony_property_table_focus_indication(table, &locked, nil)
            return locked != 0
        }
    }

    static func isFocusFailed(_ properties: [UInt16: CameraProperty]) -> Bool {
        CameraWire.withPropertyTable(properties) { table in
            var failed: Int32 = 0
            sony2fuji_sony_property_table_focus_indication(table, nil, &failed)
            return failed != 0
        }
    }

    func canCancelTouchFocus(_ properties: [UInt16: CameraProperty]) -> Bool {
        guard purpose == .tethering, remoteReady, !contentsEntered, !stopped else { return false }
        let ctrls = Array(controls)
        let ops = Array(device.operations)
        return CameraWire.withPropertyTable(properties) { table in
            ctrls.withUnsafeBufferPointer { cBuf in
                ops.withUnsafeBufferPointer { oBuf in
                    sony2fuji_sony_property_table_can_cancel_touch_focus(
                        table, cBuf.baseAddress, UInt32(cBuf.count), oBuf.baseAddress, UInt32(oBuf.count), 1
                    ) != 0
                }
            }
        }
    }

    func focusTarget(_ properties: [UInt16: CameraProperty]) -> Result<CameraFocusPointTarget, CameraFocusUnavailableReason> {
        guard purpose == .tethering, remoteReady, !contentsEntered, !stopped else { return .failure(.unsupported) }
        let ctrls = Array(controls)
        let ops = Array(device.operations)
        return CameraWire.withPropertyTable(properties) { table in
            var target = SONY2FUJI_SONY_FOCUS_TARGET_NONE
            var reason = SONY2FUJI_SONY_FOCUS_UNAVAILABLE_UNSUPPORTED
            let status = ctrls.withUnsafeBufferPointer { cBuf in
                ops.withUnsafeBufferPointer { oBuf in
                    sony2fuji_sony_property_table_resolve_focus_target(
                        table, cBuf.baseAddress, UInt32(cBuf.count), oBuf.baseAddress, UInt32(oBuf.count),
                        1, &target, &reason
                    )
                }
            }
            guard status == SONY2FUJI_STATUS_OK else { return .failure(.unsupported) }
            switch target {
            case SONY2FUJI_SONY_FOCUS_TARGET_REMOTE_TOUCH: return .success(.remoteTouch)
            case SONY2FUJI_SONY_FOCUS_TARGET_AF_AREA_POSITION: return .success(.afAreaPosition)
            default:
                switch reason {
                case SONY2FUJI_SONY_FOCUS_UNAVAILABLE_MANUAL_FOCUS: return .failure(.manualFocus)
                case SONY2FUJI_SONY_FOCUS_UNAVAILABLE_AREA_FIXED: return .failure(.focusAreaFixed)
                default: return .failure(.unsupported)
                }
            }
        }
    }

    func setFocusPoint(x: Int, y: Int) throws -> CameraFocusPointResult {
        try checkRunning()
        guard purpose == .tethering, remoteReady, !contentsEntered,
              device.operations.contains(0x9207) else { throw CameraProtocolError.focusUnavailable(.unsupported) }
        guard (0...639).contains(x), (0...479).contains(y) else {
            throw CameraProtocolError.invalid("Focus point outside camera grid")
        }
        var latest = try properties()
        if controls.contains(0xd2e4),
           !(latest[0xd284]?.enabled == 1 && latest[0xd284]?.number == 1),
           canCancelTouchFocus(latest) {
            try sendTouchCancel()
            try pause(0.05)
            latest = try properties()
        }
        let target: CameraFocusPointTarget
        switch focusTarget(latest) {
        case .success(let resolved): target = resolved
        case .failure(let reason): throw CameraProtocolError.focusUnavailable(reason)
        }
        var bytes = Data()
        bytes.appendLE(UInt32((x << 16) | y))
        do {
            _ = try client.operation(0x9207, parameters: [UInt32(target.controlCode)], outgoing: bytes)
        } catch CameraProtocolError.response {
            throw CameraProtocolError.focusRejected
        }
        try pause(0.1)
        latest = try properties()
        let focusLocked = Self.isFocusLocked(latest)
        if !focusLocked, controls.contains(0xd2c1), latest[0x500a]?.number != 1 {
            return try acquireFocusWithHalfPress(initialProperties: latest)
        }
        return CameraFocusPointResult(properties: latest, focusLocked: focusLocked)
    }

    private func acquireFocusWithHalfPress(initialProperties: [UInt16: CameraProperty]) throws -> CameraFocusPointResult {
        stateLock.lock()
        if stopping {
            stateLock.unlock()
            throw CameraProtocolError.cancelled
        }
        capturing = true
        stateLock.unlock()
        defer {
            stateLock.lock()
            capturing = false
            let stop = stopping
            stateLock.unlock()
            if stop { client.close() }
        }

        func sendHalfPress(_ value: UInt16) throws {
            var bytes = Data()
            bytes.appendLE(value)
            _ = try client.operation(0x9207, parameters: [0xd2c1], outgoing: bytes)
        }

        var half = false
        var pressRejectedByCamera = false
        var fatalError: Error?
        var achieved = false
        var current = initialProperties

        do {
            half = true
            try sendHalfPress(2)
            for attempt in 0..<15 {
                try pause(0.1)
                current = try properties()
                guard let indication = current[0xd213]?.number else {
                    if attempt >= 2 { break }
                    continue
                }
                if indication == 2 || indication == 6 {
                    achieved = true
                    break
                }
                if indication == 3 {
                    break
                }
                if indication == 7 && attempt >= 5 {
                    break
                }
            }
        } catch CameraProtocolError.response {
            pressRejectedByCamera = true
        } catch {
            fatalError = error
        }

        if half && !client.isClosed {
            do {
                try sendHalfPress(1)
                half = false
            } catch CameraProtocolError.response {
                half = false
            } catch {
                if fatalError == nil { fatalError = error }
            }
        }
        if let fatalError { throw fatalError }
        if !pressRejectedByCamera && !stopped {
            try? pause(0.05)
            if !stopped, let refreshed = try? properties() {
                current = refreshed
            }
        }
        return CameraFocusPointResult(properties: current, focusLocked: achieved || Self.isFocusLocked(current))
    }

    func cancelTouchFocus() throws -> [UInt16: CameraProperty] {
        try checkRunning()
        let latest = try properties()
        guard canCancelTouchFocus(latest) else { throw CameraProtocolError.focusUnavailable(.unsupported) }
        try sendTouchCancel()
        try pause(0.1)
        return try properties()
    }

    private func sendTouchCancel() throws {
        func send(_ value: UInt16) throws {
            var bytes = Data(); bytes.appendLE(value)
            _ = try client.operation(0x9207, parameters: [0xd2e5], outgoing: bytes)
        }
        var pressed = false
        var failure: Error?
        do {
            pressed = true
            try send(2)
            try pause(0.05)
            try send(1)
            pressed = false
        } catch {
            failure = error
        }
        if pressed, !client.isClosed {
            do { try send(1) }
            catch { if failure == nil { failure = error } }
        }
        if let failure {
            if case CameraProtocolError.response = failure { throw CameraProtocolError.focusRejected }
            throw failure
        }
    }
    func setParameter(_ code: UInt16, value: Int64) throws -> (confirmed: Bool, values: [UInt16: CameraProperty]) {
        guard canWriteParameters, let type = Self.parameterType(code), !(code == 0xd20d && value == 0) else {
            throw CameraProtocolError.unsupported("Camera parameter is read-only")
        }
        var latest = try properties()
        guard let descriptor = latest[code], descriptor.type == type, descriptor.accepts(value) else {
            throw CameraProtocolError.unsupported("Camera parameter value is unavailable")
        }
        if descriptor.number == value { return (true, latest) }
        var bytes = Data()
        if type == 6 { bytes.appendLE(UInt32(truncatingIfNeeded: value)) }
        else { bytes.appendLE(UInt16(truncatingIfNeeded: value)) }
        _ = try client.operation(0x9205, parameters: [UInt32(code)], outgoing: bytes)
        for _ in 0..<12 {
            try pause(0.1); latest = try properties()
            if latest[code]?.number == value { return (true, latest) }
        }
        return (false, latest)
    }

    func capture(cardConfirmed: Bool, beforeSend: () throws -> Void) throws {
        let state: [UInt16: CameraProperty]
        do { state = try properties() } catch { throw CameraProtocolError.captureNotSent(error.localizedDescription) }
        guard captureReady(state, cardConfirmed: cardConfirmed) else {
            throw CameraProtocolError.captureNotSent("Use single-shot drive and save originals to the camera card")
        }
        stateLock.lock()
        if stopping { stateLock.unlock(); throw CameraProtocolError.captureNotSent("Camera operation cancelled") }
        capturing = true; stateLock.unlock()
        var half = false, full = false, failure: Error?
        defer {
            stateLock.lock(); capturing = false; let stop = stopping; stateLock.unlock()
            if stop { client.close() }
        }
        do { try beforeSend(); try checkRunning() }
        catch { throw CameraProtocolError.captureNotSent(error.localizedDescription) }
        func button(_ code: UInt32, _ value: UInt16) throws {
            var bytes = Data(); bytes.appendLE(value)
            _ = try client.operation(0x9207, parameters: [code], outgoing: bytes)
        }
        let pollAutofocus = state[0xd213] != nil && state[0x500a]?.number != 1
        func waitForShutterAutofocus() throws {
            let deadline = ProcessInfo.processInfo.systemUptime + 1.5
            for attempt in 0..<15 where ProcessInfo.processInfo.systemUptime < deadline {
                try pause(0.1)
                let current: [UInt16: CameraProperty]
                do {
                    current = try properties()
                } catch CameraProtocolError.response {
                    // Keep polling until the deadline rather than aborting capture before S2 on
                    // a stream-aligned transient error (e.g. prolonged 0x2019 DeviceBusy).
                    continue
                }
                guard let indication = current[0xd213]?.number else {
                    if attempt >= 4 { break }
                    continue
                }
                if indication == 2 || indication == 6 { break }
                if indication == 3 && attempt >= 4 { break }
            }
        }
        do {
            half = true; try button(0xd2c1, 2)
            if pollAutofocus { try waitForShutterAutofocus() }
            else { try pause(0.5) }
            full = true; try button(0xd2c2, 2); try pause(0.035)
            try button(0xd2c2, 1); full = false; try pause(1)
            try button(0xd2c1, 1); half = false
        } catch { failure = error }
        if !client.isClosed {
            if full { do { try button(0xd2c2, 1) } catch { failure = error } }
            if half, !client.isClosed { do { try button(0xd2c1, 1) } catch { failure = error } }
        }
        if failure != nil { client.close(); throw CameraProtocolError.captureUnknown }
    }
}
