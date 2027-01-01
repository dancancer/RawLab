import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes

extension Sony2FujiProcessor {
    final class PreviewSession {
        struct HDRCaptureSharpeningReportKey: Hashable {
            let url: URL
            let cameraStamp: HDRSourceInfo.CameraStamp?
            let cameraProcessingVersion: UInt32
            let captureSharpening: CaptureSharpeningSettings
            let camera: HDRCameraDevelopmentSettings
            let edge: Int
        }

        private let lock = NSLock()
        private let handleLock = NSLock()
        private var session: OpaquePointer?
        private let paramChannel = RFB1SessionChannelState()
        private var lastHDRCaptureSharpeningReport: CaptureSharpeningReport?
        private var hdrCaptureSharpeningReports: [HDRCaptureSharpeningReportKey: CaptureSharpeningReport] = [:]

        deinit { destroy() }

        private func destroy() {
            let old = handleLock.withLock { () -> OpaquePointer? in
                let s = session
                session = nil
                return s
            }
            if let old { sony2fuji_session_destroy(old) }
        }

        /// 连同解码好的 RAW 一起放掉，下一次渲染重新建立。
        func release() {
            lock.lock()
            defer { lock.unlock() }
            paramChannel.invalidate()
            destroy()
        }

        func use<T>(reuse: Bool, create: () throws -> OpaquePointer,
                    body: (OpaquePointer, RFB1SessionChannelState) throws -> T) throws -> T {
            lock.lock()
            defer { lock.unlock() }
            if !reuse {
                paramChannel.invalidate()
                let old = handleLock.withLock { () -> OpaquePointer? in
                    let s = session
                    session = nil
                    lastHDRCaptureSharpeningReport = nil
                    return s
                }
                if let old { sony2fuji_session_destroy(old) }
                let temporary = try create()
                defer { sony2fuji_session_destroy(temporary) }
                let temporaryChannel = RFB1SessionChannelState()
                return try body(temporary, temporaryChannel)
            }
            if handleLock.withLock({ session == nil }) {
                paramChannel.invalidate()
                let created = try create()
                handleLock.withLock { session = created }
            }
            guard let activeSession = handleLock.withLock({ session }) else {
                throw ProcessorError.sessionCreateFailed("Preview session unavailable")
            }
            do { return try body(activeSession, paramChannel) }
            catch {
                paramChannel.invalidate()
                // 取消不是故障，会话还能接着用。销毁它会丢掉已解码的 RAW，下一张画面又要多等几秒。
                if error is CancellationError { throw error }
                destroy()
                throw error
            }
        }

        func clearHDRCacheIfActive() {
            lock.lock()
            defer { lock.unlock() }
            let activeSession = handleLock.withLock { () -> OpaquePointer? in
                lastHDRCaptureSharpeningReport = nil
                hdrCaptureSharpeningReports.removeAll()
                return self.session
            }
            if let session = activeSession {
                HDRImage.clearSessionCache(session: session)
            }
        }

        func recordHDRCaptureSharpeningReport(
            _ report: CaptureSharpeningReport?,
            for key: HDRCaptureSharpeningReportKey?
        ) {
            handleLock.withLock {
                if let key {
                    if let report {
                        if hdrCaptureSharpeningReports.keys.contains(where: { $0.url != key.url }) ||
                            hdrCaptureSharpeningReports.count >= 16 {
                            hdrCaptureSharpeningReports.removeAll(keepingCapacity: true)
                        }
                        hdrCaptureSharpeningReports[key] = report
                        lastHDRCaptureSharpeningReport = report
                    } else {
                        lastHDRCaptureSharpeningReport = hdrCaptureSharpeningReports[key]
                    }
                } else {
                    lastHDRCaptureSharpeningReport = report
                }
            }
        }

        func captureSharpeningReport(query: (OpaquePointer) -> CaptureSharpeningReport?) -> CaptureSharpeningReport? {
            lock.lock()
            defer { lock.unlock() }
            return handleLock.withLock {
                if let session {
                    return query(session)
                }
                return lastHDRCaptureSharpeningReport
            }
        }

        func projectFocusPoint(
            _ info: FocusPointInfo,
            inputURL: URL?,
            geometry: GeometrySettings
        ) -> FocusPointProjection? {
            handleLock.withLock {
                if let session {
                    return FocusPointNative.project(
                        session: session,
                        inputURL: inputURL,
                        info: info,
                        geometry: geometry
                    )
                }
                return FocusPointNative.project(info: info, geometry: geometry)
            }
        }
    }

    private final class SessionCancellationBox {
        let check: () -> Bool
        init(_ check: @escaping () -> Bool) { self.check = check }
    }

    func resolveInputProfile(
        for settings: RawSettings,
        isRaster: Bool,
        isExport: Bool
    ) throws -> (path: String?, include: Bool) {
        guard !isRaster,
              !settings.isHDREditing,
              settings.processing.supportsRawFrontEndV4,
              let profile = settings.inputProfile,
              profile.isValid else {
            return (nil, false)
        }
        switch profile.source {
        case .dngEmbedded:
            return (nil, true)
        case .dcpFile:
            do {
                let url = try CameraInputProfileStore.verifiedURL(for: profile, in: inputProfileDirectory)
                return (url.path, true)
            } catch let error as CameraInputProfileStoreError {
                if isExport {
                    throw ProcessorError.nativeFailure(SONY2FUJI_STATUS_IO_ERROR, error.localizedMessage)
                }
                return (nil, false)
            } catch {
                if isExport {
                    throw ProcessorError.nativeFailure(
                        SONY2FUJI_STATUS_IO_ERROR,
                        CameraInputProfileStoreError.ioFailed.localizedMessage
                    )
                }
                return (nil, false)
            }
        }
    }

    func clearHDRSessionCache() {
        previewSession.clearHDRCacheIfActive()
        AnalogBridge.trimMemory()
    }

    func projectFocusPoint(
        _ info: FocusPointInfo,
        inputURL: URL?,
        geometry: GeometrySettings
    ) -> FocusPointProjection? {
        previewSession.projectFocusPoint(info, inputURL: inputURL, geometry: geometry)
    }

    func withRawSession<T>(reuse: Bool, inputType: sony2fuji_input_type = SONY2FUJI_INPUT_RAW, body: (OpaquePointer) throws -> T) throws -> T {
        try withRawSessionChannel(reuse: reuse, inputType: inputType) { session, paramChannel in
            paramChannel.invalidate()
            return try body(session)
        }
    }

    func withRawSessionChannel<T>(reuse: Bool, inputType: sony2fuji_input_type = SONY2FUJI_INPUT_RAW, body: (OpaquePointer, RFB1SessionChannelState) throws -> T) throws -> T {
        let create = { () throws -> OpaquePointer in
            let session = try createSession()
            do { try loadLensDatabase(session, inputType: inputType) }
            catch { destroySession(session); throw error }
            return session
        }
        return try previewSession.use(reuse: reuse, create: create, body: body)
    }

    func withSessionCancellation<T>(
        _ session: OpaquePointer,
        cancelled: () -> Bool,
        body: (() -> Bool) throws -> T
    ) throws -> T {
        try withoutActuallyEscaping(cancelled) { escapingCancelled in
            let box = SessionCancellationBox(escapingCancelled)
            return try withExtendedLifetime(box) {
                let context = Unmanaged.passUnretained(box).toOpaque()
                _ = sony2fuji_session_set_cancellation_callback(session, { pointer in
                    guard let pointer else { return 0 }
                    return Unmanaged<SessionCancellationBox>.fromOpaque(pointer).takeUnretainedValue().check() ? 1 : 0
                }, context)
                defer { _ = sony2fuji_session_set_cancellation_callback(session, nil, nil) }
                return try body(box.check)
            }
        }
    }
}
