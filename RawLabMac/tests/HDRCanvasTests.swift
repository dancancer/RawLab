import RawLabKit
import AppKit
import SwiftUI
import Metal
import MetalKit
import ObjectiveC.runtime
import Darwin

private final class FakeMetalArch: NSObject {
    private let rawName: NSString?
    init(_ name: String?) {
        self.rawName = name as NSString?
    }
    @objc func name() -> NSString? { rawName }
}

private class FakeArchOnlyDevice: NSObject {
    private let archObj: AnyObject?
    init(architecture: AnyObject?) {
        self.archObj = architecture
    }
    @objc func architecture() -> AnyObject? { archObj }
}

private final class FakeTargetArchDevice: FakeArchOnlyDevice {
    private let targetObj: AnyObject?
    init(architecture: AnyObject?, target: AnyObject?) {
        self.targetObj = target
        super.init(architecture: architecture)
    }
    @objc func targetDeviceArchitecture() -> AnyObject? { targetObj }
}

private final class FakeScalarTargetArchDevice: FakeArchOnlyDevice {
    @objc func targetDeviceArchitecture() -> Int { 0 }
}

private func hostHypervisorPresent() -> Bool {
    var value: Int32 = 0
    var size = MemoryLayout<Int32>.size
    return sysctlbyname("kern.hv_vmm_present", &value, &size, nil, 0) == 0 && value != 0
}

private func isVirtualizedMetalDevice(_ device: MTLDevice) -> Bool {
    device.name.contains("Paravirtual") || hostHypervisorPresent()
}

private func isSymlinkAtPath(_ path: String) -> Bool {
    (try? FileManager.default.attributesOfItem(atPath: path)[.type] as? FileAttributeType) == .typeSymbolicLink
}

private final class MockBinaryArchiveSpy: NSObject {
    var failSerialize = false
    var onAddCompute: (() -> Void)?
    private(set) var addComputeCalled = false
    private(set) var addRenderCalled = false
    private(set) var serializeCalled = false
    private(set) var serializedURLs: [URL] = []

    @objc(addComputePipelineFunctionsWithDescriptor:error:)
    func addComputePipelineFunctions(descriptor: MTLComputePipelineDescriptor, error: NSErrorPointer) -> Bool {
        addComputeCalled = true
        onAddCompute?()
        return true
    }

    @objc(addRenderPipelineFunctionsWithDescriptor:error:)
    func addRenderPipelineFunctions(descriptor: MTLRenderPipelineDescriptor, error: NSErrorPointer) -> Bool {
        addRenderCalled = true
        return true
    }

    @objc(serializeToURL:error:)
    func serialize(to url: URL, error: NSErrorPointer) -> Bool {
        serializeCalled = true
        serializedURLs.append(url)
        if failSerialize {
            error?.pointee = NSError(domain: "RawLabHDRCanvasArchiveMock", code: 1, userInfo: nil)
            return false
        }
        do {
            try Data("MOCK_HDR_ARCHIVE".utf8).write(to: url)
            return true
        } catch let err as NSError {
            error?.pointee = err
            return false
        }
    }
}

private final class FailingSerializeArchiveSpy: NSObject {
    let real: MTLBinaryArchive
    private(set) var serializeCalled = false

    init(real: MTLBinaryArchive) {
        self.real = real
    }

    static func unwrappedForMetal(_ archives: [MTLBinaryArchive]?) -> [MTLBinaryArchive]? {
        guard let archives else { return nil }
        let realOnly: [MTLBinaryArchive] = archives.compactMap { item in
            let obj = item as AnyObject
            if let spy = obj as? FailingSerializeArchiveSpy { return spy.real }
            if obj is MockBinaryArchiveSpy { return nil }
            return item
        }
        return realOnly.isEmpty ? nil : realOnly
    }

    @objc(addComputePipelineFunctionsWithDescriptor:error:)
    func addComputePipelineFunctions(descriptor: MTLComputePipelineDescriptor, error: NSErrorPointer) -> Bool {
        let copy = descriptor.copy() as! MTLComputePipelineDescriptor
        copy.binaryArchives = Self.unwrappedForMetal(descriptor.binaryArchives)
        do {
            try real.addComputePipelineFunctions(descriptor: copy)
            return true
        } catch let err as NSError {
            error?.pointee = err
            return false
        }
    }

    @objc(addRenderPipelineFunctionsWithDescriptor:error:)
    func addRenderPipelineFunctions(descriptor: MTLRenderPipelineDescriptor, error: NSErrorPointer) -> Bool {
        let copy = descriptor.copy() as! MTLRenderPipelineDescriptor
        copy.binaryArchives = Self.unwrappedForMetal(descriptor.binaryArchives)
        do {
            try real.addRenderPipelineFunctions(descriptor: copy)
            return true
        } catch let err as NSError {
            error?.pointee = err
            return false
        }
    }

    @objc(serializeToURL:error:)
    func serialize(to url: URL, error: NSErrorPointer) -> Bool {
        serializeCalled = true
        error?.pointee = NSError(domain: "RawLabHDRCanvasArchiveTest", code: 1, userInfo: nil)
        return false
    }

    override func forwardingTarget(for aSelector: Selector!) -> Any? {
        real
    }

    override func responds(to aSelector: Selector!) -> Bool {
        if super.responds(to: aSelector) { return true }
        return real.responds(to: aSelector)
    }
}

private class ForwardingMTLDeviceSpy: NSObject {
    let real: MTLDevice
    let fakeRegistryID: UInt64
    private let archObj: AnyObject?
    var libraryForURL: ((URL) -> MTLLibrary?)?
    var forwardBinaryArchiveToReal = false
    var binaryArchiveOverride: ((MTLBinaryArchiveDescriptor) -> MTLBinaryArchive?)?
    private(set) var calledNewLibraryWithURL = false
    private(set) var capturedSourceLibrary: MTLLibrary?
    private(set) var binaryArchiveDescriptorHasURL: [Bool] = []
    private(set) var binaryArchiveDescriptorURLs: [URL?] = []

    init(real: MTLDevice, registryID: UInt64, architecture: AnyObject?) {
        self.real = real
        self.fakeRegistryID = registryID
        self.archObj = architecture
    }

    @objc var registryID: UInt64 { fakeRegistryID }
    @objc func architecture() -> AnyObject? { archObj }

    @objc(newLibraryWithURL:error:)
    func newLibrary(url: URL, error: NSErrorPointer) -> MTLLibrary? {
        calledNewLibraryWithURL = true
        return libraryForURL?(url)
    }

    @objc(newLibraryWithSource:options:error:)
    func newLibrary(source: String, options: MTLCompileOptions?, error: NSErrorPointer) -> MTLLibrary? {
        do {
            let lib = try real.makeLibrary(source: source, options: options)
            capturedSourceLibrary = lib
            return lib
        } catch let err as NSError {
            error?.pointee = err
            return nil
        }
    }

    @objc(newComputePipelineStateWithDescriptor:options:reflection:error:)
    func newComputePipelineState(
        descriptor: MTLComputePipelineDescriptor,
        options: MTLPipelineOption,
        reflection: AutoreleasingUnsafeMutablePointer<MTLAutoreleasedComputePipelineReflection?>?,
        error: NSErrorPointer
    ) -> MTLComputePipelineState? {
        let copy = descriptor.copy() as! MTLComputePipelineDescriptor
        copy.binaryArchives = FailingSerializeArchiveSpy.unwrappedForMetal(descriptor.binaryArchives)
        do {
            return try real.makeComputePipelineState(descriptor: copy, options: options, reflection: reflection)
        } catch let err as NSError {
            error?.pointee = err
            return nil
        }
    }

    @objc(newRenderPipelineStateWithDescriptor:error:)
    func newRenderPipelineState(descriptor: MTLRenderPipelineDescriptor, error: NSErrorPointer) -> MTLRenderPipelineState? {
        let copy = descriptor.copy() as! MTLRenderPipelineDescriptor
        copy.binaryArchives = FailingSerializeArchiveSpy.unwrappedForMetal(descriptor.binaryArchives)
        do {
            return try real.makeRenderPipelineState(descriptor: copy)
        } catch let err as NSError {
            error?.pointee = err
            return nil
        }
    }

    @objc(newBinaryArchiveWithDescriptor:error:)
    func newBinaryArchive(descriptor: MTLBinaryArchiveDescriptor, error: NSErrorPointer) -> MTLBinaryArchive? {
        binaryArchiveDescriptorHasURL.append(descriptor.url != nil)
        binaryArchiveDescriptorURLs.append(descriptor.url)
        if let binaryArchiveOverride {
            return binaryArchiveOverride(descriptor)
        }
        if forwardBinaryArchiveToReal {
            do {
                return try real.makeBinaryArchive(descriptor: descriptor)
            } catch let err as NSError {
                error?.pointee = err
                return nil
            }
        }
        return nil
    }

    override func forwardingTarget(for aSelector: Selector!) -> Any? {
        real
    }

    override func responds(to aSelector: Selector!) -> Bool {
        if super.responds(to: aSelector) { return true }
        return real.responds(to: aSelector)
    }
}

private class TargetArchForwardingMTLDeviceSpy: ForwardingMTLDeviceSpy {
    private let targetObj: AnyObject?
    init(real: MTLDevice, registryID: UInt64, architecture: AnyObject?, target: AnyObject?) {
        self.targetObj = target
        super.init(real: real, registryID: registryID, architecture: architecture)
    }
    @objc func targetDeviceArchitecture() -> AnyObject? { targetObj }
}

private func registerMTLDeviceProtocolOnce() {
    _ = class_addProtocol(ForwardingMTLDeviceSpy.self, MTLDevice.self)
    _ = class_addProtocol(TargetArchForwardingMTLDeviceSpy.self, MTLDevice.self)
    _ = class_addProtocol(MockBinaryArchiveSpy.self, MTLBinaryArchive.self)
    _ = class_addProtocol(FailingSerializeArchiveSpy.self, MTLBinaryArchive.self)
}

private final class TestLinearHDRImage: HDRLinearDisplayImage {
    let width: Int
    let height: Int
    let statistics: HDRStatistics
    let sdrImage: CGImage
    let hdrPixels: [Float]
    let sdrPixels: [Float]
    private let lock = NSLock()
    private(set) var linearPlaneAccessThreads: [Bool] = []
    private(set) var rgba16FCallCount = 0

    init(width: Int = 8, height: Int = 4, hdrValues: [Float]? = nil, sdrValues: [Float]? = nil,
         contentHeadroom: Float = 4) throws {
        self.width = width
        self.height = height
        let count = width * height * 3
        var hdr = hdrValues ?? [Float](repeating: 0, count: count)
        var sdr = sdrValues ?? [Float](repeating: 0, count: count)
        if hdrValues == nil {
            for i in 0..<(width * height) {
                let scale = Float(i + 1) * 0.25
                hdr[i * 3] = scale
                hdr[i * 3 + 1] = scale * 0.8
                hdr[i * 3 + 2] = scale * 0.4
                sdr[i * 3] = min(1, scale * 0.5)
                sdr[i * 3 + 1] = min(1, scale * 0.4)
                sdr[i * 3 + 2] = min(1, scale * 0.2)
            }
        }
        self.hdrPixels = hdr
        self.sdrPixels = sdr
        // 统计由共享核心计算，这里只需要 Metal 内核读取的内容峰值。
        self.statistics = HDRStatistics(bins: [Double](repeating: 0, count: 256), aboveWhite: 0,
                                        headroom: contentHeadroom, pixels: width * height)
        let rgba = [UInt8](repeating: 255, count: width * height * 4)
        let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
        let provider = CGDataProvider(data: Data(rgba) as CFData)!
        self.sdrImage = CGImage(
            width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
            bytesPerRow: width * 4, space: colorSpace,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
            provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent
        )!
    }

    var planeAccessCount: Int {
        lock.lock(); defer { lock.unlock() }
        return linearPlaneAccessThreads.count
    }

    var allPlaneAccessesOffMainThread: Bool {
        lock.lock(); defer { lock.unlock() }
        return !linearPlaneAccessThreads.isEmpty && linearPlaneAccessThreads.allSatisfy { !$0 }
    }

    func withLinearPlanes<T>(
        _ body: (_ hdr: UnsafeBufferPointer<Float>, _ hdrStrideFloats: Int,
                 _ sdr: UnsafeBufferPointer<Float>, _ sdrStrideFloats: Int) throws -> T
    ) throws -> T {
        lock.lock()
        linearPlaneAccessThreads.append(Thread.isMainThread)
        lock.unlock()
        return try hdrPixels.withUnsafeBufferPointer { hdrBuf in
            try sdrPixels.withUnsafeBufferPointer { sdrBuf in
                try body(hdrBuf, width * 3, sdrBuf, width * 3)
            }
        }
    }

    func rgba16F(_ parameters: HDRDisplayParameters) throws -> Data {
        lock.lock()
        rgba16FCallCount += 1
        lock.unlock()
        throw HDRDisplayFailure.invalidBuffer
    }
}

private final class SpyFallbackHDRImage: HDRDisplayImage {
    let width = 4
    let height = 4
    let statistics = HDRStatistics(bins: [Double](repeating: 0, count: 256), aboveWhite: 1, headroom: 4.0, pixels: 16)
    let sdrImage: CGImage
    private let lock = NSLock()
    var shouldThrow = false
    private(set) var recordedCalls: [(isMainThread: Bool, parameters: HDRDisplayParameters)] = []

    init() {
        let rgba = [UInt8](repeating: 128, count: 4 * 4 * 4)
        let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
        let provider = CGDataProvider(data: Data(rgba) as CFData)!
        self.sdrImage = CGImage(
            width: 4, height: 4, bitsPerComponent: 8, bitsPerPixel: 32,
            bytesPerRow: 4 * 4, space: colorSpace,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
            provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent
        )!
    }

    var callSnapshot: [(isMainThread: Bool, parameters: HDRDisplayParameters)] {
        lock.lock(); defer { lock.unlock() }
        return recordedCalls
    }

    func rgba16F(_ parameters: HDRDisplayParameters) throws -> Data {
        lock.lock()
        recordedCalls.append((Thread.isMainThread, parameters))
        let fail = shouldThrow
        lock.unlock()
        if fail { throw HDRDisplayFailure.nonfinite }
        var bytes = Data(count: width * height * 8)
        bytes.withUnsafeMutableBytes { raw in
            let out = raw.bindMemory(to: UInt16.self)
            for i in 0..<(width * height) {
                out[i * 4] = 0x3c00
                out[i * 4 + 1] = 0x3c00
                out[i * 4 + 2] = 0x3c00
                out[i * 4 + 3] = 0x3c00
            }
        }
        return bytes
    }
}

private final class SlowRGBA16FSpy: HDRDisplayImage {
    let width = 4
    let height = 4
    let statistics = HDRStatistics(bins: [Double](repeating: 0, count: 256), aboveWhite: 1, headroom: 4.0, pixels: 16)
    let sdrImage: CGImage
    private let lock = NSLock()
    private(set) var calls: [HDRPreviewMode] = []
    let sdrEntered = DispatchSemaphore(value: 0)
    let releaseSDR = DispatchSemaphore(value: 0)
    // Signalled when the blocked .sdr call has really returned, so tests wait on the event
    // instead of guessing how long the released worker takes to resume.
    let sdrExited = DispatchSemaphore(value: 0)

    init() {
        let rgba = [UInt8](repeating: 128, count: 4 * 4 * 4)
        let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
        let provider = CGDataProvider(data: Data(rgba) as CFData)!
        self.sdrImage = CGImage(
            width: 4, height: 4, bitsPerComponent: 8, bitsPerPixel: 32,
            bytesPerRow: 4 * 4, space: colorSpace,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
            provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent
        )!
    }

    var callSnapshot: [HDRPreviewMode] {
        lock.lock(); defer { lock.unlock() }
        return calls
    }

    func rgba16F(_ parameters: HDRDisplayParameters) throws -> Data {
        lock.lock()
        calls.append(parameters.mode)
        lock.unlock()
        defer { if parameters.mode == .sdr { sdrExited.signal() } }
        if parameters.mode == .sdr {
            sdrEntered.signal()
            releaseSDR.wait()
        }
        var bytes = Data(count: width * height * 8)
        bytes.withUnsafeMutableBytes { raw in
            let out = raw.bindMemory(to: UInt16.self)
            for i in 0..<(width * height) {
                out[i * 4] = 0x3c00
                out[i * 4 + 1] = 0x3c00
                out[i * 4 + 2] = 0x3c00
                out[i * 4 + 3] = 0x3c00
            }
        }
        return bytes
    }
}

private func halfBitsToFloat(_ bits: UInt16) -> Float {
    let sign = UInt32(bits >> 15) << 31
    let exp = UInt32((bits >> 10) & 0x1f)
    let mant = UInt32(bits & 0x3ff)
    if exp == 0 {
        if mant == 0 { return Float(bitPattern: sign) }
        var m = mant
        var e: Int32 = 127 - 14
        while (m & 0x400) == 0 { m <<= 1; e -= 1 }
        m &= 0x3ff
        return Float(bitPattern: sign | (UInt32(e) << 23) | (m << 13))
    }
    if exp == 0x1f {
        return Float(bitPattern: sign | 0x7f80_0000 | (mant << 13))
    }
    return Float(bitPattern: sign | ((exp + 112) << 23) | (mant << 13))
}

@main struct HDRCanvasTests {
    enum Failure: Error, CustomStringConvertible {
        case assertion(String)
        var description: String {
            switch self { case .assertion(let msg): return msg }
        }
    }

    static func check(_ condition: @autoclosure () -> Bool, _ message: String) throws {
        guard condition() else { throw Failure.assertion(message) }
        print("PASS: \(message)")
    }

    @MainActor static func findMTKView(in view: NSView) -> HDRMTKView? {
        if let mtk = view as? HDRMTKView { return mtk }
        for sub in view.subviews {
            if let found = findMTKView(in: sub) { return found }
        }
        return nil
    }

    @MainActor static func pumpStep(until limit: Date) {
        if let event = NSApp.nextEvent(matching: .any, until: limit, inMode: .default, dequeue: true) {
            NSApp.sendEvent(event)
        }
        NSApp.updateWindows()
    }

    @MainActor static func pumpMain(seconds: TimeInterval) {
        let deadline = Date().addingTimeInterval(seconds)
        while Date() < deadline {
            pumpStep(until: min(deadline, Date().addingTimeInterval(0.01)))
        }
    }

    // The first visible frame can be followed by layout-driven frames; idle checks must start
    // from a quiet canvas. A canvas that never goes quiet still fails the following idle check.
    @MainActor static func drainPendingDraws(_ mtk: HDRMTKView, quiet: TimeInterval = 0.2, attempts: Int = 15) {
        for _ in 0..<attempts {
            mtk.resetDrawCallCount()
            pumpMain(seconds: quiet)
            if mtk.drawCallCount == 0 { return }
        }
    }

    @MainActor static func waitUntil(timeout: TimeInterval = 3.0, _ condition: () -> Bool) -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if condition() { return true }
            pumpStep(until: Date().addingTimeInterval(0.01))
        }
        return condition()
    }

    @MainActor static func main() {
        setbuf(stdout, nil)
        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        app.finishLaunching()
        do {
            try run()
        } catch {
            fputs("FAIL: \(error)\n", stderr)
            exit(1)
        }
    }

    @MainActor static func run() throws {
        defer {
            HDRCanvasTesting.isActiveOverride = nil
            HDRCanvasTesting.headroomOverride = nil
            HDRCanvasTesting.onDraw = nil
        }

        // 1. Quantized headroom rounding
        try check(HDRDisplayState.quantizedHeadroom(1.0) == 1.0, "quantizedHeadroom preserves 1.0")
        try check(HDRDisplayState.quantizedHeadroom(1.002) == 1.0, "quantizedHeadroom rounds 1.002 down to 1.0")
        try check(HDRDisplayState.quantizedHeadroom(1.003) == 1.005, "quantizedHeadroom rounds 1.003 up to 1.005")
        try check(HDRDisplayState.quantizedHeadroom(.nan) == 1.0, "quantizedHeadroom clamps NaN to 1.0")

        // 2. Idle draw count == 0, paused MTKView, off-main-thread HDRLinearDisplayImage prep, and redraw triggers
        var simulatedHeadroom = 2.0
        HDRCanvasTesting.isActiveOverride = { true }
        HDRCanvasTesting.headroomOverride = { simulatedHeadroom }

        let linear = try TestLinearHDRImage(width: 16, height: 8)
        let state = HDRDisplayState()
        let host = NSHostingView(rootView: HDRCanvas(presentation: linear, state: state))
        host.frame = NSRect(x: 0, y: 0, width: 320, height: 240)
        let window = NSWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = host
        window.orderBack(nil)
        defer { window.contentView = nil; window.close() }
        host.layoutSubtreeIfNeeded()

        let mtk = try findMTKView(in: host) ?? { throw Failure.assertion("HDRMTKView not found in NSHostingView") }()
        try check(mtk.isPaused && mtk.enableSetNeedsDisplay, "MTKView is configured with isPaused=true and enableSetNeedsDisplay=true")

        try check(waitUntil { mtk.drawCallCount >= 1 && linear.planeAccessCount == 1 && !mtk.isHidden },
                  "Initial HDRCanvas render completes off main thread and draws")
        try check(linear.allPlaneAccessesOffMainThread, "HDRLinearDisplayImage plane prep runs off the main thread")
        try check(linear.rgba16FCallCount == 0, "HDRLinearDisplayImage path uses Metal compute instead of CPU rgba16F")

        drainPendingDraws(mtk)
        mtk.resetDrawCallCount()
        pumpMain(seconds: 0.4)
        try check(mtk.drawCallCount == 0, "Idle HDRCanvas produces 0 draw calls over 0.4s (actual: \(mtk.drawCallCount))")

        // Mode change trigger
        mtk.resetDrawCallCount()
        state.mode = .sdr
        try check(waitUntil { mtk.drawCallCount >= 1 }, "Changing state.mode triggers a redraw")
        mtk.resetDrawCallCount()
        pumpMain(seconds: 0.2)
        try check(mtk.drawCallCount == 0, "Canvas returns to 0 idle draws after mode change")

        // False color change trigger
        mtk.resetDrawCallCount()
        state.falseColor = true
        try check(waitUntil { mtk.drawCallCount >= 1 }, "Changing state.falseColor triggers a redraw")
        mtk.resetDrawCallCount()
        pumpMain(seconds: 0.2)
        try check(mtk.drawCallCount == 0, "Canvas returns to 0 idle draws after falseColor change")

        // Resize / drawableSizeWillChange trigger does not re-upload linear planes
        let uploadsBeforeResize = linear.planeAccessCount
        mtk.resetDrawCallCount()
        mtk.delegate?.mtkView(mtk, drawableSizeWillChange: CGSize(width: 400, height: 300))
        try check(waitUntil { mtk.drawCallCount >= 1 }, "drawableSizeWillChange triggers a redraw")
        try check(linear.planeAccessCount == uploadsBeforeResize, "Resize redraw reuses cached linear source buffers")

        // 3. Fallback spy HDRDisplayImage: off-main-thread rgba16F + quantized headroom + failure recovery
        let spy = SpyFallbackHDRImage()
        state.mode = .automatic
        state.falseColor = false
        mtk.resetDrawCallCount()
        host.rootView = HDRCanvas(presentation: spy, state: state)
        host.layoutSubtreeIfNeeded()
        try check(waitUntil { spy.callSnapshot.count >= 1 && mtk.drawCallCount >= 1 },
                  "Updating presentation triggers off-main-thread rgba16F fallback and redraw")
        try check(spy.callSnapshot.allSatisfy { !$0.isMainThread },
                  "Fallback HDRDisplayImage.rgba16F runs strictly off the main thread")

        // Sub-0.005 headroom jitter must NOT trigger re-tone-mapping
        let callsBeforeJitter = spy.callSnapshot.count
        simulatedHeadroom = 2.002
        NotificationCenter.default.post(name: NSApplication.didChangeScreenParametersNotification, object: NSApp)
        pumpMain(seconds: 0.15)
        try check(spy.callSnapshot.count == callsBeforeJitter,
                  "Sub-0.005 headroom noise (2.0 -> 2.002) is quantized and does not re-run tone mapping")

        // Real headroom jump DOES trigger re-tone-mapping
        simulatedHeadroom = 4.0
        mtk.resetDrawCallCount()
        NotificationCenter.default.post(name: NSApplication.didChangeScreenParametersNotification, object: NSApp)
        try check(waitUntil { spy.callSnapshot.count > callsBeforeJitter && mtk.drawCallCount >= 1 },
                  "Significant headroom change triggers background re-prepare and redraw")
        try check(spy.callSnapshot.last?.parameters.headroom == 4.0,
                  "Updated headroom (4.0) reaches HDRDisplayParameters")

        // Failure sets displayFailed and hides view; replacing with valid presentation recovers cleanly
        let failingSpy = SpyFallbackHDRImage()
        failingSpy.shouldThrow = true
        host.rootView = HDRCanvas(presentation: failingSpy, state: state)
        host.layoutSubtreeIfNeeded()
        try check(waitUntil { state.displayFailed && mtk.isHidden },
                  "Render error sets displayFailed=true and hides MTKView")

        mtk.resetDrawCallCount()
        host.rootView = HDRCanvas(presentation: linear, state: state)
        host.layoutSubtreeIfNeeded()
        try check(waitUntil { !state.displayFailed && !mtk.isHidden && mtk.drawCallCount >= 1 },
                  "Replacing failed presentation clears isHidden and resumes rendering")

        // 超过 Metal 纹理上限（16384）时 Metal 会断言终止进程；画布要在建纹理前失败并回到 SDR 提示。
        let oversized = try TestLinearHDRImage(width: 17280, height: 8)
        host.rootView = HDRCanvas(presentation: oversized, state: state)
        host.layoutSubtreeIfNeeded()
        try check(waitUntil { state.displayFailed && mtk.isHidden },
                  "A 17280-wide presentation reports HDR display failure instead of terminating in Metal")
        mtk.resetDrawCallCount()
        host.rootView = HDRCanvas(presentation: linear, state: state)
        host.layoutSubtreeIfNeeded()
        try check(waitUntil { !state.displayFailed && !mtk.isHidden && mtk.drawCallCount >= 1 },
                  "A normal presentation recovers after an over-limit one")

        // 4. Metal compute shader vs shared-core golden pixel parity. Pixels and goldens come from
        // Shared/fixtures/hdr-display-goldens-v1.json, which the core test checks bit-exact.
        let device = MTLCreateSystemDefaultDevice()!
        let goldens = try HDRDisplayGoldenSet.load("mac")
        let parityImage = try TestLinearHDRImage(width: goldens.pixelCount, height: 1, hdrValues: goldens.hdr,
                                                 sdrValues: goldens.sdr, contentHeadroom: goldens.contentHeadroom)
        let parityCases = goldens.cases.map { ($0.parameters, $0.halves) }
        for (params, expected) in parityCases {
            let gpuData = try HDRCanvasRenderer.metalRGBA16F(linear: parityImage, parameters: params, device: device)
            try check(gpuData.count == goldens.pixelCount * 8, "Metal compute output byte count matches RGBA16F")
            try gpuData.withUnsafeBytes { raw in
                let gpuWords = raw.bindMemory(to: UInt16.self)
                for i in 0..<goldens.pixelCount {
                    let expectedBits = expected[(i * 3)..<(i * 3 + 3)].map { $0 }
                    let gpuAlpha = gpuWords[i * 4 + 3]
                    try check(gpuAlpha == 0x3c00, "Metal compute alpha channel is 1.0h")
                    for c in 0..<3 {
                        let gWord = gpuWords[i * 4 + c]
                        try check(gWord & 0x7c00 != 0x7c00, "Metal output half is finite")
                        let gVal = halfBitsToFloat(gWord)
                        let eVal = halfBitsToFloat(expectedBits[c])
                        let tol = max(0.002, abs(eVal) * 0.002)
                        try check(abs(gVal - eVal) <= tol,
                                  "Metal parity pixel \(i) ch \(c) for \(params): gpu=\(gVal) cpu=\(eVal)")
                    }
                }
            }
        }

        // Unrepresentable FP16 overflow check
        let overflowImage = try TestLinearHDRImage(
            width: 1, height: 1,
            hdrValues: [100_000, 0, 0],
            sdrValues: [1, 0, 0]
        )
        var threwOverflow = false
        do {
            _ = try HDRCanvasRenderer.metalRGBA16F(
                linear: overflowImage,
                parameters: HDRDisplayParameters(headroom: 65504, mode: .automatic, falseColor: false),
                device: device
            )
        } catch HDRDisplayFailure.unrepresentable {
            threwOverflow = true
        }
        try check(threwOverflow, "Metal compute rejects FP16 overflow values with HDRDisplayFailure.unrepresentable")

        // 计算分支直接调用：恰好等于纹理上限可以建纹理，多一个像素就在建纹理前报错。
        let atLimit = try TestLinearHDRImage(width: 16384, height: 1)
        let atLimitData = try HDRCanvasRenderer.metalRGBA16F(
            linear: atLimit, parameters: HDRDisplayParameters(headroom: 2), device: device)
        try check(atLimitData.count == 16384 * 8, "Metal compute accepts a 16384-wide texture")
        var threwOverLimit = false
        do {
            _ = try HDRCanvasRenderer.metalRGBA16F(
                linear: try TestLinearHDRImage(width: 16385, height: 1),
                parameters: HDRDisplayParameters(headroom: 2), device: device)
        } catch HDRDisplayFailure.invalidBuffer {
            threwOverLimit = true
        }
        try check(threwOverLimit, "Metal compute rejects a 16385-wide texture before Metal asserts")

        // 5. #506 Stale-generation concurrency race (.automatic -> .sdr [blocked] -> .automatic)
        simulatedHeadroom = 2.0
        let raceState = HDRDisplayState()
        let slowSpy = SlowRGBA16FSpy()
        defer { slowSpy.releaseSDR.signal() }
        let raceHost = NSHostingView(rootView: HDRCanvas(presentation: slowSpy, state: raceState))
        raceHost.frame = NSRect(x: 0, y: 0, width: 320, height: 240)
        let raceWindow = NSWindow(contentRect: raceHost.frame, styleMask: [.titled], backing: .buffered, defer: false)
        raceWindow.isReleasedWhenClosed = false
        raceWindow.contentView = raceHost
        raceWindow.orderBack(nil)
        defer { raceWindow.contentView = nil; raceWindow.close() }
        raceHost.layoutSubtreeIfNeeded()

        let raceMTK = try findMTKView(in: raceHost) ?? { throw Failure.assertion("HDRMTKView not found for race test") }()
        try check(waitUntil { slowSpy.callSnapshot.count >= 1 && raceMTK.drawCallCount >= 1 },
                  "Race test initial .automatic render completes")

        drainPendingDraws(raceMTK)
        raceMTK.resetDrawCallCount()
        raceState.mode = .sdr
        try check(waitUntil { slowSpy.sdrEntered.wait(timeout: .now()) == .success },
                  "Race test enters blocked rgba16F(.sdr)")

        raceState.mode = .automatic
        pumpMain(seconds: 0.15)
        let callsBeforeRelease = slowSpy.callSnapshot.count
        let drawsBeforeRelease = raceMTK.drawCallCount

        slowSpy.releaseSDR.signal()
        try check(waitUntil { slowSpy.sdrExited.wait(timeout: .now()) == .success },
                  "Released stale rgba16F(.sdr) returns")
        // The stale result now hops back to the main queue; give it the same window as before.
        pumpMain(seconds: 0.3)
        let callsAfter = slowSpy.callSnapshot.count
        let drawsAfter = raceMTK.drawCallCount
        try check(callsBeforeRelease == 2 && callsAfter == 2 && drawsBeforeRelease == 0 && drawsAfter == 0,
                  "Stale .sdr completion after .automatic cache hit does not overwrite or redraw (calls=\(callsBeforeRelease)->\(callsAfter), draws=\(drawsBeforeRelease)->\(drawsAfter))")
        try check(HDRCanvasRenderer.compiledPipelineBuildCount == 1,
                  "HDRCanvasRenderer caches compiled Metal pipelines across canvas instances on the same device (builds=\(HDRCanvasRenderer.compiledPipelineBuildCount))")

        // 6. Metal architecture guard prevents Swift nil-bridge traps and skips precompiled
        //    metallib + binary archive on nil / empty / Unknown / nil targetDeviceArchitecture devices.
        try check(!HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(FakeArchOnlyDevice(architecture: nil)),
                  "nil MTLDevice.architecture is rejected without trapping")
        try check(!HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(FakeArchOnlyDevice(architecture: FakeMetalArch(nil))),
                  "nil MTLArchitecture.name is rejected without trapping")
        try check(!HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(FakeArchOnlyDevice(architecture: FakeMetalArch(""))),
                  "empty MTLArchitecture.name is rejected")
        try check(!HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(FakeArchOnlyDevice(architecture: FakeMetalArch("   "))),
                  "whitespace MTLArchitecture.name is rejected")
        try check(!HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(FakeArchOnlyDevice(architecture: FakeMetalArch("Unknown"))),
                  "Unknown MTLArchitecture.name is rejected")
        try check(!HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(FakeArchOnlyDevice(architecture: FakeMetalArch("unknown"))),
                  "lowercase unknown MTLArchitecture.name is rejected")
        try check(!HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(
            FakeTargetArchDevice(architecture: FakeMetalArch("applegpu_g15s"), target: nil)),
                  "macOS device with nil targetDeviceArchitecture is rejected")
        try check(HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(
            FakeTargetArchDevice(architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))),
                  "macOS device with explicit non-nil targetDeviceArchitecture is allowed")
        try check(HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(
            FakeArchOnlyDevice(architecture: FakeMetalArch("applegpu_g15s"))),
                  "device with valid architecture and no targetDeviceArchitecture selector is allowed")
        try check(HDRCanvasRenderer.deviceArchitectureAllowsPrecompiledAndArchive(
            FakeScalarTargetArchDevice(architecture: FakeMetalArch("applegpu_g15s"))),
                  "non-object targetDeviceArchitecture return type is ignored safely")

        // End-to-end pipeline load guard verification via forwarding MTLDevice spies.
        registerMTLDeviceProtocolOnce()
        let prevArchiveDir = ProcessInfo.processInfo.environment["RAWLAB_METAL_ARCHIVE_DIR"]
        let tmpArchiveDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-hdr-canvas-arch-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tmpArchiveDir, withIntermediateDirectories: true)
        setenv("RAWLAB_METAL_ARCHIVE_DIR", tmpArchiveDir.path, 1)
        let dummyMetallibURL = tmpArchiveDir.appendingPathComponent("HDRCanvas.metallib")
        try Data([0x4d, 0x54, 0x4c, 0x42]).write(to: dummyMetallibURL)
        HDRCanvasTesting.precompiledLibraryURLOverride = dummyMetallibURL
        defer {
            HDRCanvasTesting.precompiledLibraryURLOverride = nil
            try? FileManager.default.removeItem(at: tmpArchiveDir)
            if let prevArchiveDir { setenv("RAWLAB_METAL_ARCHIVE_DIR", prevArchiveDir, 1) }
            else { unsetenv("RAWLAB_METAL_ARCHIVE_DIR") }
        }

        let sourceArchiveURL = HDRCanvasRenderer.archiveURL(for: device)
        let precompiledArchiveURL = HDRCanvasRenderer.archiveURL(for: device, precompiledLibrary: Data([0x4d, 0x54, 0x4c, 0x42]))
        let otherPrecompiledArchiveURL = HDRCanvasRenderer.archiveURL(for: device, precompiledLibrary: Data([0x4d, 0x54, 0x4c, 0x43]))
        try check(sourceArchiveURL != nil && sourceArchiveURL == HDRCanvasRenderer.archiveURL(for: device),
                  "archive URL is stable for the source-compiled library")
        try check(sourceArchiveURL != precompiledArchiveURL && precompiledArchiveURL != otherPrecompiledArchiveURL,
                  "archive URL differs by library origin and precompiled bytes, so 0.17.x source archives are not reused")

        let guardedSpies: [(String, ForwardingMTLDeviceSpy)] = [
            ("nil architecture", ForwardingMTLDeviceSpy(real: device, registryID: 0xDEAD_0001, architecture: nil)),
            ("Unknown architecture", ForwardingMTLDeviceSpy(real: device, registryID: 0xDEAD_0002, architecture: FakeMetalArch("Unknown"))),
            ("empty architecture", ForwardingMTLDeviceSpy(real: device, registryID: 0xDEAD_0003, architecture: FakeMetalArch(""))),
            ("nil targetDeviceArchitecture", TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0004, architecture: FakeMetalArch("applegpu_g15s"), target: nil)),
        ]
        for (label, spy) in guardedSpies {
            let proxyDevice = spy as! MTLDevice
            let scratchView = HDRMTKView(frame: NSRect(x: 0, y: 0, width: 16, height: 16), device: device)
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: proxyDevice, view: scratchView)
            try check(!spy.calledNewLibraryWithURL && spy.binaryArchiveDescriptorHasURL.isEmpty,
                      "HDRCanvasRenderer skips makeLibrary(URL:) and makeBinaryArchive for \(label)")
        }

        let validSpy = TargetArchForwardingMTLDeviceSpy(
            real: device,
            registryID: 0xDEAD_0005,
            architecture: FakeMetalArch("applegpu_g15s"),
            target: FakeMetalArch("applegpu_g15s")
        )
        let validScratchView = HDRMTKView(frame: NSRect(x: 0, y: 0, width: 16, height: 16), device: device)
        _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: validSpy as! MTLDevice, view: validScratchView)
        let shaderValidation = ProcessInfo.processInfo.environment["MTL_SHADER_VALIDATION"] == "1"
        try check(validSpy.calledNewLibraryWithURL && (shaderValidation || validSpy.binaryArchiveDescriptorHasURL == [false]),
                  "HDRCanvasRenderer invokes makeLibrary(URL:) and new makeBinaryArchive for valid architecture")

        // Also seed a placeholder archive file directly (never invoking real.makeBinaryArchive on host
        // devices that may lack targetDeviceArchitecture, e.g. macos-26-intel VMs) so the existing-archive
        // load call site (descriptor.url != nil) is exercised safely everywhere.
        if !shaderValidation {
            let seededArchiveDir = tmpArchiveDir.appendingPathComponent("seeded", isDirectory: true)
            try FileManager.default.createDirectory(at: seededArchiveDir, withIntermediateDirectories: true)
            setenv("RAWLAB_METAL_ARCHIVE_DIR", seededArchiveDir.path, 1)
            let reloadValidSpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0008,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            guard let seededURL = HDRCanvasRenderer.archiveURL(for: reloadValidSpy as! MTLDevice) else {
                throw Failure.assertion("archiveURL(for:) returned nil with RAWLAB_METAL_ARCHIVE_DIR set")
            }
            try Data([0x4d, 0x54, 0x4c, 0x41]).write(to: seededURL)
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: reloadValidSpy as! MTLDevice, view: validScratchView)
            try check(reloadValidSpy.binaryArchiveDescriptorHasURL == [true, false],
                      "valid architecture attempts disk makeBinaryArchive(url!=nil) then fallback create (url==nil)")
            let reloadGuardedSpy = ForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0009, architecture: FakeMetalArch("Unknown"))
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: reloadGuardedSpy as! MTLDevice, view: validScratchView)
            try check(!reloadGuardedSpy.calledNewLibraryWithURL && reloadGuardedSpy.binaryArchiveDescriptorHasURL.isEmpty,
                      "Unknown architecture skips disk makeBinaryArchive(url!=nil) and create even when archive file exists on disk")

            // 7. #934 Archive-key origin wiring in HDRCanvasRenderer.pipelines(for:):
            //    Verify that HDRCanvas.metallib bytes are actually passed into archiveURL(for:precompiledLibrary:)
            //    when makeLibrary(URL:) succeeds, and omitted when falling back to source compilation.
            guard let realHDRLibrary = validSpy.capturedSourceLibrary else {
                throw Failure.assertion("expected validSpy to capture compiled HDRCanvas MTLLibrary")
            }
            let originDir = tmpArchiveDir.appendingPathComponent("origin-wiring", isDirectory: true)
            try FileManager.default.createDirectory(at: originDir, withIntermediateDirectories: true)
            setenv("RAWLAB_METAL_ARCHIVE_DIR", originDir.path, 1)
            let metallibAData = Data([0x4d, 0x54, 0x4c, 0x42, 0x01])
            let metallibBData = Data([0x4d, 0x54, 0x4c, 0x42, 0x02])
            let metallibAURL = tmpArchiveDir.appendingPathComponent("HDRCanvas-A.metallib")
            let metallibBURL = tmpArchiveDir.appendingPathComponent("HDRCanvas-B.metallib")
            try metallibAData.write(to: metallibAURL)
            try metallibBData.write(to: metallibBURL)

            guard let expectedOriginSourceURL = HDRCanvasRenderer.archiveURL(for: device),
                  let expectedOriginPreAURL = HDRCanvasRenderer.archiveURL(for: device, precompiledLibrary: metallibAData),
                  let expectedOriginPreBURL = HDRCanvasRenderer.archiveURL(for: device, precompiledLibrary: metallibBData) else {
                throw Failure.assertion("archiveURL(for:precompiledLibrary:) returned nil for valid directory")
            }
            try check(expectedOriginSourceURL != expectedOriginPreAURL && expectedOriginPreAURL != expectedOriginPreBURL,
                      "origin wiring fixture archive URLs are all distinct")
            try Data([0x4d, 0x54, 0x4c, 0x41]).write(to: expectedOriginSourceURL)
            try Data([0x4d, 0x54, 0x4c, 0x41]).write(to: expectedOriginPreAURL)
            try Data([0x4d, 0x54, 0x4c, 0x41]).write(to: expectedOriginPreBURL)

            HDRCanvasTesting.precompiledLibraryURLOverride = metallibAURL
            let originPreASpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0010,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            originPreASpy.libraryForURL = { _ in realHDRLibrary }
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: originPreASpy as! MTLDevice, view: validScratchView)
            try check(originPreASpy.binaryArchiveDescriptorURLs == [expectedOriginPreAURL, nil],
                      "HDRCanvasRenderer wires precompiled HDRCanvas.metallib A bytes into the archive lookup URL")

            HDRCanvasTesting.precompiledLibraryURLOverride = metallibBURL
            let originPreBSpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0011,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            originPreBSpy.libraryForURL = { _ in realHDRLibrary }
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: originPreBSpy as! MTLDevice, view: validScratchView)
            try check(originPreBSpy.binaryArchiveDescriptorURLs == [expectedOriginPreBURL, nil],
                      "HDRCanvasRenderer wires distinct precompiled HDRCanvas.metallib B bytes into a distinct archive lookup URL")

            HDRCanvasTesting.precompiledLibraryURLOverride = metallibAURL
            let originFallbackSpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0012,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            originFallbackSpy.libraryForURL = { _ in nil }
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: originFallbackSpy as! MTLDevice, view: validScratchView)
            try check(originFallbackSpy.binaryArchiveDescriptorURLs == [expectedOriginSourceURL, nil],
                      "HDRCanvasRenderer uses source-origin archive URL when makeLibrary(URL:) falls back to source")

            // 8. #934 Archive-directory safety check (regular file, symlink to file, dangling symlink,
            //    TOCTOU directory-replaced-with-file before serialize, and symlink to directory).
            //    Deterministic mock-archive checks run unconditionally on every host (bare-metal Apple
            //    Silicon, hosted paravirtual arm64, and Intel VMs); real-MTLBinaryArchive assertions
            //    stay strict on non-virtual GPUs and degrade cleanly on virtualized GPUs (#914).
            HDRCanvasTesting.precompiledLibraryURLOverride = nil
            let hostAllowsArchive = HDRCanvasRenderer.allowsPrecompiledAndArchive(for: device)
            let virtualDevice = isVirtualizedMetalDevice(device)
            let blockingFile = tmpArchiveDir.appendingPathComponent("not-a-directory")
            try Data("not-a-dir".utf8).write(to: blockingFile)
            let symlinkToFile = tmpArchiveDir.appendingPathComponent("symlink-to-file")
            try FileManager.default.createSymbolicLink(at: symlinkToFile, withDestinationURL: blockingFile)
            let danglingSymlink = tmpArchiveDir.appendingPathComponent("dangling-symlink")
            try FileManager.default.createSymbolicLink(
                at: danglingSymlink,
                withDestinationURL: tmpArchiveDir.appendingPathComponent("missing-target"))

            let badDirCases: [(String, URL, UInt64)] = [
                ("regular file", blockingFile, 0xDEAD_0013),
                ("symlink to regular file", symlinkToFile, 0xDEAD_0014),
                ("dangling symlink", danglingSymlink, 0xDEAD_0015),
            ]
            for (label, badPath, regID) in badDirCases {
                setenv("RAWLAB_METAL_ARCHIVE_DIR", badPath.path, 1)
                try check(HDRCanvasRenderer.archiveURL(for: device) == nil,
                          "archiveURL(for:) returns nil when archive directory is a \(label)")
                let dirSpy = TargetArchForwardingMTLDeviceSpy(
                    real: device, registryID: regID,
                    architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
                dirSpy.forwardBinaryArchiveToReal = hostAllowsArchive
                _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: dirSpy as! MTLDevice, view: validScratchView)
                try check(dirSpy.binaryArchiveDescriptorURLs.isEmpty,
                          "HDRCanvasRenderer skips binary archive without aborting when archive directory is a \(label)")
            }

            // 8a. Unconditional mock-archive pre-serialize TOCTOU guard (triggers right before serialize(to:),
            //     even after addComputePipelineFunctions succeeds, on every architecture/VM).
            let mockToctouDir = tmpArchiveDir.appendingPathComponent("mock-toctou-dir")
            try FileManager.default.createDirectory(at: mockToctouDir, withIntermediateDirectories: true)
            setenv("RAWLAB_METAL_ARCHIVE_DIR", mockToctouDir.path, 1)
            let mockToctouArchive = MockBinaryArchiveSpy()
            mockToctouArchive.onAddCompute = {
                try? FileManager.default.removeItem(at: mockToctouDir)
                try? Data("replaced-after-add".utf8).write(to: mockToctouDir)
            }
            let mockToctouSpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0020,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            mockToctouSpy.binaryArchiveOverride = { _ in (mockToctouArchive as! MTLBinaryArchive) }
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: mockToctouSpy as! MTLDevice, view: validScratchView)
            var mockToctouIsDir: ObjCBool = true
            try check(mockToctouArchive.addComputeCalled && mockToctouArchive.addRenderCalled && !mockToctouArchive.serializeCalled &&
                      FileManager.default.fileExists(atPath: mockToctouDir.path, isDirectory: &mockToctouIsDir) && !mockToctouIsDir.boolValue,
                      "mock HDRCanvasRenderer pre-serialize guard skips serialize(to:) when directory turns into a file after add")

            // 8b. Unconditional mock-archive symlink-to-directory serialization.
            let mockRealTargetDir = tmpArchiveDir.appendingPathComponent("mock-real-target-dir", isDirectory: true)
            try FileManager.default.createDirectory(at: mockRealTargetDir, withIntermediateDirectories: true)
            let mockSymlinkToDir = tmpArchiveDir.appendingPathComponent("mock-symlink-to-dir")
            try FileManager.default.createSymbolicLink(at: mockSymlinkToDir, withDestinationURL: mockRealTargetDir)
            setenv("RAWLAB_METAL_ARCHIVE_DIR", mockSymlinkToDir.path, 1)
            guard let mockSymArchiveURL = HDRCanvasRenderer.archiveURL(for: device) else {
                throw Failure.assertion("archiveURL(for:) returned nil for mock symlink to directory")
            }
            let mockSymArchive = MockBinaryArchiveSpy()
            let mockSymDirSpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0021,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            mockSymDirSpy.binaryArchiveOverride = { _ in (mockSymArchive as! MTLBinaryArchive) }
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: mockSymDirSpy as! MTLDevice, view: validScratchView)
            let mockSymTargetPath = mockRealTargetDir.appendingPathComponent(mockSymArchiveURL.lastPathComponent).path
            try check(mockSymArchive.serializeCalled && FileManager.default.fileExists(atPath: mockSymTargetPath),
                      "mock HDRCanvasRenderer serializes archive through a symlinked archive directory")

            // 9a. Unconditional mock-archive stale pruning (failed serialize, regular-file-only pruning,
            //     symlink survival, sibling survival, and source -> precompiled upgrade pruning).
            let mockPruneDir = tmpArchiveDir.appendingPathComponent("mock-prune-hdr-canvas", isDirectory: true)
            try FileManager.default.createDirectory(at: mockPruneDir, withIntermediateDirectories: true)
            setenv("RAWLAB_METAL_ARCHIVE_DIR", mockPruneDir.path, 1)
            let mockStaleHex32 = mockPruneDir.appendingPathComponent("hdr_canvas_00000000000000000000000000000001.metallibarchive")
            let mockStaleHex16 = mockPruneDir.appendingPathComponent("hdr_canvas_deadbeefcafebabe.metallibarchive")
            let mockPrefixCollision = mockPruneDir.appendingPathComponent("hdr_canvas_extra_00000000000000000000000000000002.metallibarchive")
            let mockOtherLib = mockPruneDir.appendingPathComponent("photo_core_00000000000000000000000000000003.metallibarchive")
            let mockNonArchive = mockPruneDir.appendingPathComponent("hdr_canvas_notes.txt")
            let mockMatchingSubdir = mockPruneDir.appendingPathComponent("hdr_canvas_00000000000000000000000000000004.metallibarchive", isDirectory: true)
            let mockSymlinkTarget = mockPruneDir.appendingPathComponent("symlink_target.dat")
            let mockMatchingSymlink = mockPruneDir.appendingPathComponent("hdr_canvas_00000000000000000000000000000005.metallibarchive")
            let mockMatchingDanglingSymlink = mockPruneDir.appendingPathComponent("hdr_canvas_00000000000000000000000000000006.metallibarchive")
            try Data("stale32".utf8).write(to: mockStaleHex32)
            try Data("stale16".utf8).write(to: mockStaleHex16)
            try Data("prefix".utf8).write(to: mockPrefixCollision)
            try Data("other".utf8).write(to: mockOtherLib)
            try Data("notes".utf8).write(to: mockNonArchive)
            try FileManager.default.createDirectory(at: mockMatchingSubdir, withIntermediateDirectories: true)
            try Data("keep-target".utf8).write(to: mockSymlinkTarget)
            try FileManager.default.createSymbolicLink(at: mockMatchingSymlink, withDestinationURL: mockSymlinkTarget)
            try FileManager.default.createSymbolicLink(
                at: mockMatchingDanglingSymlink,
                withDestinationURL: mockPruneDir.appendingPathComponent("nonexistent_target"))

            guard let mockExpectedSourceArchive = HDRCanvasRenderer.archiveURL(for: device),
                  let mockExpectedPreAArchive = HDRCanvasRenderer.archiveURL(for: device, precompiledLibrary: metallibAData) else {
                throw Failure.assertion("archiveURL returned nil in mockPruneDir")
            }

            let mockFailArchive = MockBinaryArchiveSpy()
            mockFailArchive.failSerialize = true
            let mockFailSpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0022,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            mockFailSpy.binaryArchiveOverride = { _ in (mockFailArchive as! MTLBinaryArchive) }
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: mockFailSpy as! MTLDevice, view: validScratchView)
            try check(mockFailArchive.serializeCalled &&
                      FileManager.default.fileExists(atPath: mockStaleHex32.path) &&
                      FileManager.default.fileExists(atPath: mockStaleHex16.path),
                      "mock HDRCanvasRenderer does not prune stale archives when serialize(to:) fails")

            let mockOkSourceArchive = MockBinaryArchiveSpy()
            let mockOkSourceSpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0023,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            mockOkSourceSpy.binaryArchiveOverride = { _ in (mockOkSourceArchive as! MTLBinaryArchive) }
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: mockOkSourceSpy as! MTLDevice, view: validScratchView)
            try check(mockOkSourceArchive.serializeCalled &&
                      FileManager.default.fileExists(atPath: mockExpectedSourceArchive.path) &&
                      !FileManager.default.fileExists(atPath: mockStaleHex32.path) &&
                      !FileManager.default.fileExists(atPath: mockStaleHex16.path),
                      "mock HDRCanvasRenderer prunes stale regular hdr_canvas_*.metallibarchive files after save")
            try check(FileManager.default.fileExists(atPath: mockPrefixCollision.path) &&
                      FileManager.default.fileExists(atPath: mockOtherLib.path) &&
                      FileManager.default.fileExists(atPath: mockNonArchive.path) &&
                      FileManager.default.fileExists(atPath: mockMatchingSubdir.path) &&
                      isSymlinkAtPath(mockMatchingSymlink.path) &&
                      FileManager.default.fileExists(atPath: mockSymlinkTarget.path) &&
                      isSymlinkAtPath(mockMatchingDanglingSymlink.path),
                      "mock HDRCanvasRenderer pruning preserves symlinks, prefix-collision libraries, other libraries, non-archives, and directories")

            HDRCanvasTesting.precompiledLibraryURLOverride = metallibAURL
            let mockOkPreAArchive = MockBinaryArchiveSpy()
            let mockOkPreASpy = TargetArchForwardingMTLDeviceSpy(
                real: device, registryID: 0xDEAD_0024,
                architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
            mockOkPreASpy.libraryForURL = { _ in realHDRLibrary }
            mockOkPreASpy.binaryArchiveOverride = { _ in (mockOkPreAArchive as! MTLBinaryArchive) }
            _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: mockOkPreASpy as! MTLDevice, view: validScratchView)
            try check(mockOkPreAArchive.serializeCalled &&
                      FileManager.default.fileExists(atPath: mockExpectedPreAArchive.path) &&
                      !FileManager.default.fileExists(atPath: mockExpectedSourceArchive.path) &&
                      isSymlinkAtPath(mockMatchingSymlink.path) &&
                      FileManager.default.fileExists(atPath: mockPrefixCollision.path) &&
                      FileManager.default.fileExists(atPath: mockOtherLib.path),
                      "mock HDRCanvasRenderer upgrade pruning replaces prior hdr_canvas archive and preserves symlinks/siblings")
            HDRCanvasTesting.precompiledLibraryURLOverride = nil

            // 9b. Real MTLBinaryArchive hardware checks (strict on bare-metal GPUs; clean degradation
            //     on virtualized GPUs where real MTLBinaryArchive intermittently fails per #914).
            if hostAllowsArchive {
                // Real pre-serialize guard (TOCTOU): archive directory exists when archiveURL(for:) runs,
                // then becomes a regular file before archive.serialize(to:) is reached.
                let toctouDir = tmpArchiveDir.appendingPathComponent("toctou-dir")
                try FileManager.default.createDirectory(at: toctouDir, withIntermediateDirectories: true)
                setenv("RAWLAB_METAL_ARCHIVE_DIR", toctouDir.path, 1)
                let toctouSpy = TargetArchForwardingMTLDeviceSpy(
                    real: device, registryID: 0xDEAD_0016,
                    architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
                toctouSpy.binaryArchiveOverride = { desc in
                    try? FileManager.default.removeItem(at: toctouDir)
                    try? Data("replaced-with-file".utf8).write(to: toctouDir)
                    return try? device.makeBinaryArchive(descriptor: desc)
                }
                _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: toctouSpy as! MTLDevice, view: validScratchView)
                var isDir: ObjCBool = true
                try check(FileManager.default.fileExists(atPath: toctouDir.path, isDirectory: &isDir) && !isDir.boolValue,
                          "HDRCanvasRenderer pre-serialize directory guard avoids abort when archive directory turns into a file")

                // Real symlink to a valid directory.
                let realTargetDir = tmpArchiveDir.appendingPathComponent("real-target-dir", isDirectory: true)
                try FileManager.default.createDirectory(at: realTargetDir, withIntermediateDirectories: true)
                let symlinkToDir = tmpArchiveDir.appendingPathComponent("symlink-to-dir")
                try FileManager.default.createSymbolicLink(at: symlinkToDir, withDestinationURL: realTargetDir)
                setenv("RAWLAB_METAL_ARCHIVE_DIR", symlinkToDir.path, 1)
                guard let symArchiveURL = HDRCanvasRenderer.archiveURL(for: device) else {
                    throw Failure.assertion("archiveURL(for:) returned nil for symlink to directory")
                }
                let symDirSpy = TargetArchForwardingMTLDeviceSpy(
                    real: device, registryID: 0xDEAD_0017,
                    architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
                symDirSpy.forwardBinaryArchiveToReal = true
                _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: symDirSpy as! MTLDevice, view: validScratchView)
                let targetArchivePath = realTargetDir.appendingPathComponent(symArchiveURL.lastPathComponent).path
                let symAttrs = try? FileManager.default.attributesOfItem(atPath: targetArchivePath)
                let symSize = (symAttrs?[.size] as? NSNumber)?.intValue ?? 0
                if !virtualDevice {
                    try check(symSize > 0,
                              "HDRCanvasRenderer serializes archive through a symlinked archive directory")
                } else if symSize > 0 {
                    print("PASS: virtual GPU HDRCanvasRenderer serialized archive through symlinked directory")
                }

                // Real stale hdr_canvas_*.metallibarchive pruning after successful save.
                let pruneDir = tmpArchiveDir.appendingPathComponent("prune-hdr-canvas", isDirectory: true)
                try FileManager.default.createDirectory(at: pruneDir, withIntermediateDirectories: true)
                setenv("RAWLAB_METAL_ARCHIVE_DIR", pruneDir.path, 1)
                let staleHex32 = pruneDir.appendingPathComponent("hdr_canvas_00000000000000000000000000000001.metallibarchive")
                let staleHex16 = pruneDir.appendingPathComponent("hdr_canvas_deadbeefcafebabe.metallibarchive")
                let prefixCollision = pruneDir.appendingPathComponent("hdr_canvas_extra_00000000000000000000000000000002.metallibarchive")
                let otherLib = pruneDir.appendingPathComponent("photo_core_00000000000000000000000000000003.metallibarchive")
                let nonArchive = pruneDir.appendingPathComponent("hdr_canvas_notes.txt")
                let matchingSubdir = pruneDir.appendingPathComponent("hdr_canvas_00000000000000000000000000000004.metallibarchive", isDirectory: true)
                let realSymlinkTarget = pruneDir.appendingPathComponent("real_symlink_target.dat")
                let realMatchingSymlink = pruneDir.appendingPathComponent("hdr_canvas_00000000000000000000000000000005.metallibarchive")
                try Data("stale32".utf8).write(to: staleHex32)
                try Data("stale16".utf8).write(to: staleHex16)
                try Data("prefix".utf8).write(to: prefixCollision)
                try Data("other".utf8).write(to: otherLib)
                try Data("notes".utf8).write(to: nonArchive)
                try FileManager.default.createDirectory(at: matchingSubdir, withIntermediateDirectories: true)
                try Data("keep-target".utf8).write(to: realSymlinkTarget)
                try FileManager.default.createSymbolicLink(at: realMatchingSymlink, withDestinationURL: realSymlinkTarget)

                guard let expectedSourceArchive = HDRCanvasRenderer.archiveURL(for: device),
                      let expectedPreAArchive = HDRCanvasRenderer.archiveURL(for: device, precompiledLibrary: metallibAData) else {
                    throw Failure.assertion("archiveURL returned nil in pruneDir")
                }

                // Failed serialize must NOT prune stale archives even in a writable directory.
                var failArchiveSpy: FailingSerializeArchiveSpy?
                let pruneFailSpy = TargetArchForwardingMTLDeviceSpy(
                    real: device, registryID: 0xDEAD_001A,
                    architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
                pruneFailSpy.binaryArchiveOverride = { desc in
                    guard let realArchive = try? device.makeBinaryArchive(descriptor: desc) else { return nil }
                    let spyArchive = FailingSerializeArchiveSpy(real: realArchive)
                    failArchiveSpy = spyArchive
                    return (spyArchive as! MTLBinaryArchive)
                }
                _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: pruneFailSpy as! MTLDevice, view: validScratchView)
                if !virtualDevice {
                    try check(failArchiveSpy?.serializeCalled == true,
                              "failed-serialize test actually invoked archive.serialize(to:)")
                }
                try check(FileManager.default.fileExists(atPath: staleHex32.path) &&
                          FileManager.default.fileExists(atPath: staleHex16.path),
                          "HDRCanvasRenderer does not prune stale archives when serialize(to:) fails")

                // First save (source origin) prunes stale hdr_canvas_* regular files and leaves symlinks/siblings intact.
                let pruneSourceSpy = TargetArchForwardingMTLDeviceSpy(
                    real: device, registryID: 0xDEAD_0018,
                    architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
                pruneSourceSpy.forwardBinaryArchiveToReal = true
                _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: pruneSourceSpy as! MTLDevice, view: validScratchView)
                let srcAttrs = try? FileManager.default.attributesOfItem(atPath: expectedSourceArchive.path)
                let srcSize = (srcAttrs?[.size] as? NSNumber)?.intValue ?? 0
                if !virtualDevice {
                    try check(srcSize > 0, "HDRCanvasRenderer writes current source-origin archive in pruneDir")
                }
                if srcSize > 0 {
                    try check(!FileManager.default.fileExists(atPath: staleHex32.path) &&
                              !FileManager.default.fileExists(atPath: staleHex16.path),
                              "HDRCanvasRenderer prunes stale hdr_canvas_*.metallibarchive files after save")
                    try check(FileManager.default.fileExists(atPath: prefixCollision.path) &&
                              FileManager.default.fileExists(atPath: otherLib.path) &&
                              FileManager.default.fileExists(atPath: nonArchive.path) &&
                              FileManager.default.fileExists(atPath: matchingSubdir.path) &&
                              isSymlinkAtPath(realMatchingSymlink.path) &&
                              FileManager.default.fileExists(atPath: realSymlinkTarget.path),
                              "HDRCanvasRenderer pruning preserves symlinks, prefix-collision libraries, other libraries, non-archives, and directories")

                    // Second save (precompiled A origin) writes a new archive and prunes the previous source-origin archive.
                    HDRCanvasTesting.precompiledLibraryURLOverride = metallibAURL
                    let prunePreASpy = TargetArchForwardingMTLDeviceSpy(
                        real: device, registryID: 0xDEAD_0019,
                        architecture: FakeMetalArch("applegpu_g15s"), target: FakeMetalArch("applegpu_g15s"))
                    prunePreASpy.libraryForURL = { _ in realHDRLibrary }
                    prunePreASpy.forwardBinaryArchiveToReal = true
                    _ = try HDRCanvasRenderer(presentation: linear, state: HDRDisplayState(), device: prunePreASpy as! MTLDevice, view: validScratchView)
                    let preAAttrs = try? FileManager.default.attributesOfItem(atPath: expectedPreAArchive.path)
                    let preASize = (preAAttrs?[.size] as? NSNumber)?.intValue ?? 0
                    if !virtualDevice {
                        try check(preASize > 0, "HDRCanvasRenderer writes newer precompiled archive in pruneDir")
                    }
                    if preASize > 0 {
                        try check(!FileManager.default.fileExists(atPath: expectedSourceArchive.path),
                                  "HDRCanvasRenderer prunes previous hdr_canvas archive when saving a newer key")
                        try check(isSymlinkAtPath(realMatchingSymlink.path) &&
                                  FileManager.default.fileExists(atPath: prefixCollision.path) &&
                                  FileManager.default.fileExists(atPath: otherLib.path),
                                  "HDRCanvasRenderer upgrade pruning leaves symlinks and sibling library archives untouched")
                    }
                }
            }
        }
    }
}
