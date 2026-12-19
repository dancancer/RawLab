import RawLabKit
import SwiftUI
import MetalKit
import Observation
import IOSurface
import ObjectiveC.runtime
#if canImport(CryptoKit)
import CryptoKit
#endif
#if os(macOS)
import AppKit
#else
import UIKit
#endif

@Observable
final class HDRDisplayState {
    var mode = HDRPreviewMode.automatic
    var falseColor = false
    var retry = 0
    private(set) var headroom = 1.0
    private(set) var displayFailed = false

    static func quantizedHeadroom(_ raw: Double) -> Double {
        let safe = raw.isFinite ? min(65504.0, max(1.0, raw)) : 1.0
        return (safe * 200.0).rounded() / 200.0
    }

    func update(headroom: Double, failed: Bool) {
        if abs(self.headroom - headroom) > 0.004999 { self.headroom = headroom }
        if displayFailed != failed { displayFailed = failed }
    }
}

enum HDRCanvasTesting {
    static var isActiveOverride: (() -> Bool)?
    static var headroomOverride: (() -> Double)?
    static var onDraw: ((MTKView) -> Void)?
    static var precompiledLibraryURLOverride: URL?
}

struct HDRCanvas: View {
    let presentation: HDRDisplayImage
    var state: HDRDisplayState
    var boundedDrawable: Bool = false
    var body: some View {
        ZStack {
            Image(decorative: presentation.sdrImage, scale: 1).resizable().interpolation(.high)
            HDRMetalCanvas(presentation: presentation, state: state, boundedDrawable: boundedDrawable).id(state.retry)
        }.allowsHitTesting(false).accessibilityHidden(true)
    }
}

final class HDRMTKView: MTKView {
    var onEnvironmentChange: (() -> Void)?
    private(set) var drawCallCount = 0
    private(set) var pendingRedrawRequest = false

    func recordRedrawRequest() {
        pendingRedrawRequest = true
    }

    func recordDrawCall() {
        pendingRedrawRequest = false
        drawCallCount &+= 1
    }

    func resetDrawCallCount() {
        drawCallCount = 0
    }

    #if os(macOS)
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        onEnvironmentChange?()
    }

    override func viewDidChangeBackingProperties() {
        super.viewDidChangeBackingProperties()
        onEnvironmentChange?()
    }
    #else
    override func didMoveToWindow() {
        super.didMoveToWindow()
        onEnvironmentChange?()
    }
    #endif
}

struct HDRToneMapUniforms {
    var width: UInt32
    var height: UInt32
    var contentHeadroom: Float
    var safeHeadroom: Float
    var shoulderA: Float
    var isHDR: UInt32
    var falseColor: UInt32
}

struct LinearSourceBuffers {
    let hdr: MTLBuffer
    let sdr: MTLBuffer
    let width: Int
    let height: Int
    let contentHeadroom: Float
}

final class HDRCanvasRenderer: NSObject, MTKViewDelegate {
    var presentation: HDRDisplayImage
    let state: HDRDisplayState
    weak var view: HDRMTKView?
    let device: MTLDevice
    let queue: MTLCommandQueue
    let renderPipeline: MTLRenderPipelineState
    let computePipeline: MTLComputePipelineState
    let prepareQueue = DispatchQueue(label: "com.rawlab.hdr-canvas.prepare", qos: .userInitiated)

    var texture: MTLTexture?
    var cachedSurface: IOSurfaceRef?
    weak var readyPresentation: AnyObject?
    var readyParameters: HDRDisplayParameters?
    weak var drawnPresentation: AnyObject?
    var drawnParameters: HDRDisplayParameters?
    weak var cachedSourcePresentation: AnyObject?
    var cachedSourceBuffers: LinearSourceBuffers?
    var inFlightPresentation: AnyObject?
    var inFlightParameters: HDRDisplayParameters?
    var generation: UInt64 = 0
    var isDisposed = false
    var observers: [NSObjectProtocol] = []

    private static let metalSource = """
    #include <metal_stdlib>
    using namespace metal;

    struct HDRUniforms {
        uint width;
        uint height;
        float contentHeadroom;
        float safeHeadroom;
        float shoulderA;
        uint isHDR;
        uint falseColor;
    };

    kernel void hdr_tonemap(
        device const float* hdr [[buffer(0)]],
        device const float* sdr [[buffer(1)]],
        constant HDRUniforms& u [[buffer(2)]],
        device atomic_uint* errorFlag [[buffer(3)]],
        texture2d<half, access::write> outTex [[texture(0)]],
        uint2 gid [[thread_position_in_grid]])
    {
        if (gid.x >= u.width || gid.y >= u.height) { return; }
        uint idx = (gid.y * u.width + gid.x) * 3u;
        float3 h = float3(hdr[idx], hdr[idx + 1u], hdr[idx + 2u]);
        float3 s = float3(sdr[idx], sdr[idx + 1u], sdr[idx + 2u]);
        if (!isfinite(h.x) || !isfinite(h.y) || !isfinite(h.z) ||
            !isfinite(s.x) || !isfinite(s.y) || !isfinite(s.z) ||
            !isfinite(u.contentHeadroom) || u.contentHeadroom < 1.0f) {
            atomic_store_explicit(errorFlag, 1u, memory_order_relaxed);
            return;
        }
        float y = 0.2126f * h.x + 0.7152f * h.y + 0.0722f * h.z;
        float3 p;
        if (u.falseColor != 0u) {
            if (y > u.safeHeadroom) { p = float3(1.0f, 0.0f, 0.35f); }
            else if (y > 1.0f) { p = float3(1.0f, 0.6f, 0.0f); }
            else if (y <= 0.01f) { p = float3(0.02f, 0.15f, 0.7f); }
            else { p = float3(0.35f); }
        } else {
            float3 val = (u.isHDR != 0u) ? h : s;
            if (u.isHDR != 0u && y > 1.0f && u.contentHeadroom > u.safeHeadroom) {
                float mapped = 1.0f + (y - 1.0f) / (1.0f + u.shoulderA * (y - 1.0f));
                val *= (mapped / y);
            }
            p = float3(
                0.8224619687143623f * val.x + 0.17753803128563775f * val.y,
                0.03319419885096156f * val.x + 0.9668058011490385f * val.y,
                0.01708263072112004f * val.x + 0.07239744066396347f * val.y + 0.9105199286149166f * val.z
            );
            if (u.isHDR == 0u) {
                p = clamp(p, 0.0f, 1.0f);
            }
        }
        half3 hp = half3(p);
        if (!isfinite(hp.x) || !isfinite(hp.y) || !isfinite(hp.z)) {
            atomic_store_explicit(errorFlag, 1u, memory_order_relaxed);
            return;
        }
        outTex.write(half4(hp, half(1.0h)), gid);
    }

    struct Vertex { float4 position [[position]]; float2 uv; };
    vertex Vertex hdr_vertex(uint i [[vertex_id]]) {
        const float2 p[3] = {float2(-1, -1), float2(3, -1), float2(-1, 3)};
        Vertex v;
        v.position = float4(p[i], 0, 1);
        v.uv = float2((p[i].x + 1) * 0.5, (1 - p[i].y) * 0.5);
        return v;
    }
    fragment half4 hdr_fragment(Vertex v [[stage_in]], texture2d<half> image [[texture(0)]]) {
        constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::linear);
        return image.sample(s, v.uv);
    }
    """

    private struct CachedMetalPipelines {
        let compute: MTLComputePipelineState
        let render: MTLRenderPipelineState
    }

    private static let pipelineCacheLock = NSLock()
    private static var pipelineCache: [UInt64: CachedMetalPipelines] = [:]
    static var compiledPipelineBuildCount: Int {
        pipelineCacheLock.lock()
        defer { pipelineCacheLock.unlock() }
        return _compiledPipelineBuildCount
    }
    private static var _compiledPipelineBuildCount = 0

    private static let archiveLibraryName = "hdr_canvas"

    private static func isUsableArchiveDirectory(_ directoryURL: URL) -> Bool {
        var isDirectory: ObjCBool = false
        return FileManager.default.fileExists(atPath: directoryURL.path, isDirectory: &isDirectory)
            && isDirectory.boolValue
    }

    private static func isLowerHexArchiveDigest(_ text: Substring) -> Bool {
        !text.isEmpty && text.utf8.allSatisfy { ($0 >= 48 && $0 <= 57) || ($0 >= 97 && $0 <= 102) }
    }

    private static func pruneStaleArchives(keeping keepURL: URL) {
        let dirURL = keepURL.deletingLastPathComponent()
        let keepName = keepURL.lastPathComponent
        guard !keepName.isEmpty else { return }
        let prefix = "\(archiveLibraryName)_"
        let suffix = ".metallibarchive"
        let fm = FileManager.default
        guard let entries = try? fm.contentsOfDirectory(atPath: dirURL.path) else { return }
        for entry in entries {
            if entry.caseInsensitiveCompare(keepName) == .orderedSame { continue }
            guard entry.hasPrefix(prefix), entry.hasSuffix(suffix),
                  entry.count > prefix.count + suffix.count else { continue }
            let digest = entry.dropFirst(prefix.count).dropLast(suffix.count)
            guard isLowerHexArchiveDigest(digest) else { continue }
            let fullPath = dirURL.appendingPathComponent(entry).path
            // Only delete regular files; attributesOfItem(atPath:) does not follow symlinks,
            // so symlinks, directories, and special files matching the pattern are preserved.
            guard let attrs = try? fm.attributesOfItem(atPath: fullPath),
                  (attrs[.type] as? FileAttributeType) == .typeRegular else { continue }
            try? fm.removeItem(atPath: fullPath)
        }
    }

    static func archiveURL(for device: MTLDevice, precompiledLibrary: Data? = nil) -> URL? {
        let envDir = ProcessInfo.processInfo.environment["RAWLAB_METAL_ARCHIVE_DIR"]
        let baseDir: URL
        if let envDir, !envDir.isEmpty {
            baseDir = URL(fileURLWithPath: envDir, isDirectory: true)
        } else if let caches = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first {
            baseDir = caches
                .appendingPathComponent("RawLab", isDirectory: true)
                .appendingPathComponent("MetalArchives", isDirectory: true)
        } else {
            return nil
        }
        try? FileManager.default.createDirectory(at: baseDir, withIntermediateDirectories: true)
        guard isUsableArchiveDirectory(baseDir) else { return nil }
        var fingerprint = Data("\(archiveLibraryName)\n\(Self.metalSource)\n\(device.name)\n\(ProcessInfo.processInfo.operatingSystemVersionString)\n".utf8)
        // Same rule as computeMetalArchiveKey(): an archive only serves the library binary it was
        // built from and is not added to once loaded, so key on the origin (0.17.x had no
        // HDRCanvas.metallib and compiled from source) and on the precompiled bytes.
        if let precompiledLibrary {
            fingerprint.append(Data("precompiled\n".utf8))
            fingerprint.append(precompiledLibrary)
        } else {
            fingerprint.append(Data("source".utf8))
        }
        let key: String
        #if canImport(CryptoKit)
        let digest = SHA256.hash(data: fingerprint)
        key = digest.prefix(16).map { String(format: "%02x", $0) }.joined()
        #else
        var hash: UInt64 = 14695981039346656037
        for byte in fingerprint {
            hash ^= UInt64(byte)
            hash = hash &* 1099511628211
        }
        key = String(format: "%016llx", hash)
        #endif
        return baseDir.appendingPathComponent("\(archiveLibraryName)_\(key).metallibarchive")
    }

    private static func objcObjectGetter(
        on object: AnyObject,
        selectorName: String,
        allowForwarding: Bool
    ) -> (invoked: Bool, value: AnyObject?) {
        guard let nsObject = object as? NSObjectProtocol else {
            return (false, nil)
        }
        let selector = NSSelectorFromString(selectorName)
        if let cls: AnyClass = object_getClass(object),
           let method = class_getInstanceMethod(cls, selector) {
            var returnType = [CChar](repeating: 0, count: 8)
            method_getReturnType(method, &returnType, returnType.count)
            guard returnType[0] == CChar(UInt8(ascii: "@")) else {
                return (false, nil)
            }
            return (true, nsObject.perform(selector)?.takeUnretainedValue())
        }
        if allowForwarding, nsObject.responds(to: selector) {
            return (true, nsObject.perform(selector)?.takeUnretainedValue())
        }
        return (false, nil)
    }

    // Mirrors sony2fuji::metalDeviceAllowsPrecompiledAndArchive() in metal_library_loader.h.
    // Avoids Swift's non-optional `device.architecture` / `arch.name` getters because virtualized
    // Metal devices can return nil at runtime and trigger a Swift bridge trap.
    static func deviceArchitectureAllowsPrecompiledAndArchive(_ device: AnyObject) -> Bool {
        autoreleasepool {
            if #available(macOS 14.0, iOS 17.0, *) {
                let archResult = objcObjectGetter(on: device, selectorName: "architecture", allowForwarding: true)
                if archResult.invoked {
                    guard let arch = archResult.value else {
                        return false
                    }
                    let nameResult = objcObjectGetter(on: arch, selectorName: "name", allowForwarding: true)
                    if nameResult.invoked {
                        guard let archName = nameResult.value as? String else {
                            return false
                        }
                        let trimmed = archName.trimmingCharacters(in: .whitespacesAndNewlines)
                        if trimmed.isEmpty || trimmed.caseInsensitiveCompare("unknown") == .orderedSame {
                            return false
                        }
                    }
                }
            }
            #if os(macOS)
            // +[MTLLoader sliceIDForDevice:legacyDriverVersion:airntDriverVersion:] aborts on
            // nil targetDeviceArchitecture on virtualized macOS devices. Guarded to macOS only so
            // iOS targets carry zero private API selector references.
            let targetResult = objcObjectGetter(
                on: device,
                selectorName: "targetDeviceArchitecture",
                allowForwarding: false
            )
            if targetResult.invoked, targetResult.value == nil {
                return false
            }
            #endif
            return true
        }
    }

    static func allowsPrecompiledAndArchive(for device: MTLDevice) -> Bool {
        #if targetEnvironment(simulator)
        _ = device
        return false
        #else
        return deviceArchitectureAllowsPrecompiledAndArchive(device)
        #endif
    }

    private static func pipelines(for device: MTLDevice) throws -> CachedMetalPipelines {
        let key = device.registryID
        pipelineCacheLock.lock()
        if let cached = pipelineCache[key] {
            pipelineCacheLock.unlock()
            return cached
        }
        pipelineCacheLock.unlock()

        let allowPrecompiledAndArchive = Self.allowsPrecompiledAndArchive(for: device)
        var library: MTLLibrary?
        var precompiledLibraryData: Data?
        if allowPrecompiledAndArchive,
           let libURL = HDRCanvasTesting.precompiledLibraryURLOverride
            ?? Bundle.main.url(forResource: "HDRCanvas", withExtension: "metallib") {
            library = try? device.makeLibrary(URL: libURL)
            if library != nil { precompiledLibraryData = try? Data(contentsOf: libURL) }
        }
        let resolvedLibrary = try library ?? device.makeLibrary(source: Self.metalSource, options: nil)
        guard let computeFunction = resolvedLibrary.makeFunction(name: "hdr_tonemap"),
              let vertexFunction = resolvedLibrary.makeFunction(name: "hdr_vertex"),
              let fragmentFunction = resolvedLibrary.makeFunction(name: "hdr_fragment") else {
            throw HDRDisplayFailure.invalidBuffer
        }

        let computeDescriptor = MTLComputePipelineDescriptor()
        computeDescriptor.computeFunction = computeFunction
        let renderDescriptor = MTLRenderPipelineDescriptor()
        renderDescriptor.vertexFunction = vertexFunction
        renderDescriptor.fragmentFunction = fragmentFunction
        renderDescriptor.colorAttachments[0].pixelFormat = .rgba16Float

        var archive: MTLBinaryArchive?
        var archiveFileURL: URL?
        var archiveFromDisk = false
        let shaderValidation = ProcessInfo.processInfo.environment["MTL_SHADER_VALIDATION"] == "1"
        if allowPrecompiledAndArchive,
           !shaderValidation,
           library == nil || precompiledLibraryData != nil,
           #available(macOS 11.0, iOS 14.0, *),
           let url = archiveURL(for: device, precompiledLibrary: precompiledLibraryData) {
            archiveFileURL = url
            let desc = MTLBinaryArchiveDescriptor()
            if FileManager.default.fileExists(atPath: url.path) {
                desc.url = url
                if let loaded = try? device.makeBinaryArchive(descriptor: desc) {
                    archive = loaded
                    archiveFromDisk = true
                }
            }
            if archive == nil {
                desc.url = nil
                archive = try? device.makeBinaryArchive(descriptor: desc)
            }
            if let archive {
                computeDescriptor.binaryArchives = [archive]
                renderDescriptor.binaryArchives = [archive]
            }
        }

        let compute = try device.makeComputePipelineState(
            descriptor: computeDescriptor, options: [], reflection: nil)
        let render = try device.makeRenderPipelineState(descriptor: renderDescriptor)

        // MTLBinaryArchive.serialize(to:) aborts inside airntSerializeToURL when the parent
        // directory path is a regular file or symlink to one (#914, #934); skip unless it is a directory.
        if #available(macOS 11.0, iOS 14.0, *),
           let archive, let url = archiveFileURL, !archiveFromDisk,
           Self.isUsableArchiveDirectory(url.deletingLastPathComponent()) {
            var added = false
            if (try? archive.addComputePipelineFunctions(descriptor: computeDescriptor)) != nil {
                added = true
            }
            if (try? archive.addRenderPipelineFunctions(descriptor: renderDescriptor)) != nil {
                added = true
            }
            if added, Self.isUsableArchiveDirectory(url.deletingLastPathComponent()) {
                do {
                    try archive.serialize(to: url)
                    Self.pruneStaleArchives(keeping: url)
                } catch {
                    // Binary archive is an optional acceleration cache.
                }
            }
        }

        let built = CachedMetalPipelines(compute: compute, render: render)

        pipelineCacheLock.lock()
        defer { pipelineCacheLock.unlock() }
        if let existing = pipelineCache[key] {
            return existing
        }
        pipelineCache[key] = built
        _compiledPipelineBuildCount += 1
        return built
    }

    init(presentation: HDRDisplayImage, state: HDRDisplayState, device: MTLDevice, view: HDRMTKView) throws {
        self.presentation = presentation
        self.state = state
        self.view = view
        self.device = device
        guard let queue = device.makeCommandQueue() else { throw HDRDisplayFailure.invalidBuffer }
        self.queue = queue
        let cached = try Self.pipelines(for: device)
        computePipeline = cached.compute
        renderPipeline = cached.render
        super.init()

        observeDisplayState()
        registerNotifications()
    }

    deinit {
        isDisposed = true
        for token in observers {
            NotificationCenter.default.removeObserver(token)
        }
    }


    static func renderComputeTexture(
        source: LinearSourceBuffers,
        parameters: HDRDisplayParameters,
        device: MTLDevice,
        queue: MTLCommandQueue,
        pipeline: MTLComputePipelineState
    ) throws -> MTLTexture {
        try requireTextureFits(width: source.width, height: source.height, device: device)
        let desc = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: .rgba16Float,
            width: source.width,
            height: source.height,
            mipmapped: false
        )
        desc.usage = [.shaderRead, .shaderWrite]
        desc.storageMode = .private
        guard let outTexture = device.makeTexture(descriptor: desc),
              let errorBuffer = device.makeBuffer(length: MemoryLayout<UInt32>.size, options: .storageModeShared),
              let command = queue.makeCommandBuffer(),
              let encoder = command.makeComputeCommandEncoder() else {
            throw HDRDisplayFailure.invalidBuffer
        }
        errorBuffer.contents().assumingMemoryBound(to: UInt32.self).pointee = 0
        let h = parameters.safeHeadroom
        let c = Double(source.contentHeadroom)
        let isHDR = parameters.mode == .automatic && h > 1
        let shoulderA: Float = (isHDR && c > h) ? Float((c - h) / ((h - 1.0) * (c - 1.0))) : 0
        var uniforms = HDRToneMapUniforms(
            width: UInt32(source.width),
            height: UInt32(source.height),
            contentHeadroom: source.contentHeadroom,
            safeHeadroom: Float(h),
            shoulderA: shoulderA,
            isHDR: isHDR ? 1 : 0,
            falseColor: parameters.falseColor ? 1 : 0
        )
        encoder.setComputePipelineState(pipeline)
        encoder.setBuffer(source.hdr, offset: 0, index: 0)
        encoder.setBuffer(source.sdr, offset: 0, index: 1)
        encoder.setBytes(&uniforms, length: MemoryLayout<HDRToneMapUniforms>.size, index: 2)
        encoder.setBuffer(errorBuffer, offset: 0, index: 3)
        encoder.setTexture(outTexture, index: 0)
        let w = pipeline.threadExecutionWidth
        let tgH = max(1, pipeline.maxTotalThreadsPerThreadgroup / w)
        let threadsPerThreadgroup = MTLSize(width: w, height: tgH, depth: 1)
        let threadgroups = MTLSize(
            width: (source.width + w - 1) / w,
            height: (source.height + tgH - 1) / tgH,
            depth: 1
        )
        encoder.dispatchThreadgroups(threadgroups, threadsPerThreadgroup: threadsPerThreadgroup)
        encoder.endEncoding()
        command.commit()
        command.waitUntilCompleted()
        guard command.status == .completed else {
            throw HDRDisplayFailure.invalidBuffer
        }
        if errorBuffer.contents().assumingMemoryBound(to: UInt32.self).pointee != 0 {
            throw HDRDisplayFailure.unrepresentable
        }
        return outTexture
    }

    static func makeTexture(fromRGBA16F data: Data, width: Int, height: Int, device: MTLDevice) throws -> MTLTexture {
        guard width > 0, height > 0, data.count >= width * height * 8 else {
            throw HDRDisplayFailure.invalidBuffer
        }
        try requireTextureFits(width: width, height: height, device: device)
        let desc = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: .rgba16Float,
            width: width,
            height: height,
            mipmapped: false
        )
        desc.usage = .shaderRead
        desc.storageMode = .shared
        guard let replacement = device.makeTexture(descriptor: desc) else {
            throw HDRDisplayFailure.invalidBuffer
        }
        data.withUnsafeBytes { bytes in
            guard let baseAddress = bytes.baseAddress else { return }
            replacement.replace(
                region: MTLRegionMake2D(0, 0, desc.width, desc.height),
                mipmapLevel: 0,
                withBytes: baseAddress,
                bytesPerRow: desc.width * 8
            )
        }
        return replacement
    }

    /// Executes the exact Metal compute pipeline and reads back the `.rgba16Float` output bytes for parity verification.
    static func metalRGBA16F(linear: HDRLinearDisplayImage, parameters: HDRDisplayParameters, device: MTLDevice) throws -> Data {
        guard let queue = device.makeCommandQueue() else { throw HDRDisplayFailure.invalidBuffer }
        let library = try device.makeLibrary(source: metalSource, options: nil)
        guard let computeFunction = library.makeFunction(name: "hdr_tonemap") else {
            throw HDRDisplayFailure.invalidBuffer
        }
        let pipeline = try device.makeComputePipelineState(function: computeFunction)
        let source = try makeLinearSourceBuffers(linear: linear, device: device)
        let texture = try renderComputeTexture(source: source, parameters: parameters, device: device, queue: queue, pipeline: pipeline)
        let bytesPerRow = source.width * 8
        let byteCount = bytesPerRow * source.height
        guard let readback = device.makeBuffer(length: byteCount, options: .storageModeShared),
              let command = queue.makeCommandBuffer(),
              let blit = command.makeBlitCommandEncoder() else {
            throw HDRDisplayFailure.invalidBuffer
        }
        blit.copy(
            from: texture,
            sourceSlice: 0,
            sourceLevel: 0,
            sourceOrigin: MTLOrigin(x: 0, y: 0, z: 0),
            sourceSize: MTLSize(width: source.width, height: source.height, depth: 1),
            to: readback,
            destinationOffset: 0,
            destinationBytesPerRow: bytesPerRow,
            destinationBytesPerImage: byteCount
        )
        blit.endEncoding()
        command.commit()
        command.waitUntilCompleted()
        guard command.status == .completed else {
            throw HDRDisplayFailure.invalidBuffer
        }
        return Data(bytes: readback.contents(), count: byteCount)
    }
}
