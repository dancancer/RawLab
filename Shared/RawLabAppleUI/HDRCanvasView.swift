import RawLabKit
import SwiftUI
import MetalKit
#if os(macOS)
import AppKit
#else
import UIKit
#endif

private func applyBoundedDrawableSize(_ view: HDRMTKView, presentation: HDRDisplayImage) {
    view.autoResizeDrawable = false
    let target = CGSize(
        width: CGFloat(max(1, min(2048, presentation.width))),
        height: CGFloat(max(1, min(2048, presentation.height)))
    )
    if view.drawableSize != target {
        view.drawableSize = target
    }
}

private func makeHDRMetalView(presentation: HDRDisplayImage, state: HDRDisplayState, boundedDrawable: Bool) -> (HDRMTKView, HDRCanvasRenderer?) {
    let view = HDRMTKView(frame: .zero, device: MTLCreateSystemDefaultDevice())
    view.colorPixelFormat = .rgba16Float
    if boundedDrawable {
        applyBoundedDrawableSize(view, presentation: presentation)
    }
    #if os(macOS)
    view.colorspace = CGColorSpace(name: CGColorSpace.extendedLinearDisplayP3)
    #endif
    view.framebufferOnly = true
    view.isPaused = true
    view.enableSetNeedsDisplay = true
    view.clearColor = MTLClearColorMake(0, 0, 0, 1)
    if let layer = view.layer as? CAMetalLayer {
        layer.colorspace = CGColorSpace(name: CGColorSpace.extendedLinearDisplayP3)
        layer.wantsExtendedDynamicRangeContent = true
        layer.edrMetadata = nil
    }
    let renderer = view.device.flatMap { try? HDRCanvasRenderer(presentation: presentation, state: state, device: $0, view: view) }
    view.delegate = renderer
    if let renderer {
        view.onEnvironmentChange = { [weak renderer, weak view] in
            if boundedDrawable, let view, let presentation = renderer?.presentation {
                applyBoundedDrawableSize(view, presentation: presentation)
            }
            renderer?.scheduleUpdate()
        }
        renderer.scheduleUpdate()
    } else {
        view.isHidden = true
        DispatchQueue.main.async { state.update(headroom: 1, failed: true) }
    }
    return (view, renderer)
}

#if os(macOS)
struct HDRMetalCanvas: NSViewRepresentable {
    let presentation: HDRDisplayImage
    let state: HDRDisplayState
    let boundedDrawable: Bool
    final class Coordinator { var renderer: HDRCanvasRenderer? }
    func makeCoordinator() -> Coordinator { Coordinator() }
    func makeNSView(context: Context) -> HDRMTKView {
        let (view, renderer) = makeHDRMetalView(presentation: presentation, state: state, boundedDrawable: boundedDrawable)
        context.coordinator.renderer = renderer
        return view
    }
    func updateNSView(_ view: HDRMTKView, context: Context) {
        context.coordinator.renderer?.presentation = presentation
        if boundedDrawable {
            applyBoundedDrawableSize(view, presentation: presentation)
        }
        context.coordinator.renderer?.scheduleUpdate()
    }
    static func dismantleNSView(_ view: HDRMTKView, coordinator: Coordinator) {
        view.isPaused = true
        view.onEnvironmentChange = nil
        view.delegate = nil
        view.releaseDrawables()
        coordinator.renderer?.releaseResources()
        coordinator.renderer = nil
    }
}
#else
struct HDRMetalCanvas: UIViewRepresentable {
    let presentation: HDRDisplayImage
    let state: HDRDisplayState
    let boundedDrawable: Bool
    final class Coordinator { var renderer: HDRCanvasRenderer? }
    func makeCoordinator() -> Coordinator { Coordinator() }
    func makeUIView(context: Context) -> HDRMTKView {
        let (view, renderer) = makeHDRMetalView(presentation: presentation, state: state, boundedDrawable: boundedDrawable)
        context.coordinator.renderer = renderer
        return view
    }
    func updateUIView(_ view: HDRMTKView, context: Context) {
        context.coordinator.renderer?.presentation = presentation
        if boundedDrawable {
            applyBoundedDrawableSize(view, presentation: presentation)
        }
        context.coordinator.renderer?.scheduleUpdate()
    }
    static func dismantleUIView(_ view: HDRMTKView, coordinator: Coordinator) {
        view.isPaused = true
        view.onEnvironmentChange = nil
        view.delegate = nil
        view.releaseDrawables()
        coordinator.renderer?.releaseResources()
        coordinator.renderer = nil
    }
}
#endif

// MARK: - Zero-Copy SDR IOSurface + CAMetalLayer / MTKView Display

final class SDRSurfaceMetalRenderer: NSObject, MTKViewDelegate {
    var surface: IOSurfaceFrame? {
        didSet {
            guard surface !== oldValue else { return }
            boundSurface = nil
            texture = nil
            requestRedraw()
        }
    }
    private weak var view: MTKView?
    private let device: MTLDevice
    private let queue: MTLCommandQueue
    private let renderPipeline: MTLRenderPipelineState
    private weak var boundSurface: AnyObject?
    private var texture: MTLTexture?

    private static let shaderSource = """
    #include <metal_stdlib>
    using namespace metal;
    struct Vertex { float4 position [[position]]; float2 uv; };
    vertex Vertex sdr_vertex(uint i [[vertex_id]]) {
        const float2 p[3] = {float2(-1, -1), float2(3, -1), float2(-1, 3)};
        Vertex v;
        v.position = float4(p[i], 0, 1);
        v.uv = float2((p[i].x + 1) * 0.5, (1 - p[i].y) * 0.5);
        return v;
    }
    fragment float4 sdr_fragment(Vertex v [[stage_in]], texture2d<float> image [[texture(0)]]) {
        constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::linear);
        return image.sample(s, v.uv);
    }
    """

    private static let pipelineLock = NSLock()
    private static var pipelineCache: [UInt64: MTLRenderPipelineState] = [:]

    private static func pipeline(for device: MTLDevice) throws -> MTLRenderPipelineState {
        let key = device.registryID
        pipelineLock.lock()
        if let cached = pipelineCache[key] {
            pipelineLock.unlock()
            return cached
        }
        pipelineLock.unlock()

        let library = try device.makeLibrary(source: shaderSource, options: nil)
        guard let vfn = library.makeFunction(name: "sdr_vertex"),
              let ffn = library.makeFunction(name: "sdr_fragment") else {
            throw HDRDisplayFailure.invalidBuffer
        }
        let desc = MTLRenderPipelineDescriptor()
        desc.vertexFunction = vfn
        desc.fragmentFunction = ffn
        desc.colorAttachments[0].pixelFormat = .bgra8Unorm
        let built = try device.makeRenderPipelineState(descriptor: desc)

        pipelineLock.lock()
        defer { pipelineLock.unlock() }
        if let existing = pipelineCache[key] { return existing }
        pipelineCache[key] = built
        return built
    }

    init(surface: IOSurfaceFrame?, device: MTLDevice, view: MTKView) throws {
        self.surface = surface
        self.view = view
        self.device = device
        guard let queue = device.makeCommandQueue() else { throw HDRDisplayFailure.invalidBuffer }
        self.queue = queue
        self.renderPipeline = try Self.pipeline(for: device)
        super.init()
    }

    func releaseResources() {
        boundSurface = nil
        texture = nil
        view?.releaseDrawables()
    }

    func requestRedraw() {
        guard let view else { return }
        #if os(macOS)
        view.needsDisplay = true
        #else
        view.setNeedsDisplay()
        #endif
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {
        guard size.width > 0, size.height > 0 else { return }
        requestRedraw()
    }

    func draw(in view: MTKView) {
        guard let surface, view.drawableSize.width > 0, view.drawableSize.height > 0 else { return }
        if boundSurface !== surface.surface || texture == nil {
            let ioSurface = unsafeBitCast(surface.surface, to: IOSurfaceRef.self)
            let mtlFormat: MTLPixelFormat = surface.pixelFormat == 3 ? .bgra8Unorm : .rgba8Unorm
            let desc = MTLTextureDescriptor.texture2DDescriptor(
                pixelFormat: mtlFormat,
                width: surface.width,
                height: surface.height,
                mipmapped: false
            )
            desc.usage = .shaderRead
            texture = device.makeTexture(descriptor: desc, iosurface: ioSurface, plane: 0)
            boundSurface = surface.surface
        }
        guard let texture,
              let drawable = view.currentDrawable,
              let pass = view.currentRenderPassDescriptor,
              let command = queue.makeCommandBuffer(),
              let encoder = command.makeRenderCommandEncoder(descriptor: pass) else {
            return
        }
        encoder.setRenderPipelineState(renderPipeline)
        encoder.setFragmentTexture(texture, index: 0)
        encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        encoder.endEncoding()
        command.present(drawable)
        command.commit()
    }
}

private func makeSDRMetalView(surface: IOSurfaceFrame) -> (MTKView, SDRSurfaceMetalRenderer?) {
    let view = MTKView(frame: .zero, device: MTLCreateSystemDefaultDevice())
    view.colorPixelFormat = .bgra8Unorm
    #if os(macOS)
    view.colorspace = CGColorSpace(name: CGColorSpace.sRGB)
    #endif
    view.framebufferOnly = true
    view.isPaused = true
    view.enableSetNeedsDisplay = true
    view.clearColor = MTLClearColorMake(0, 0, 0, 1)
    if let layer = view.layer as? CAMetalLayer {
        layer.colorspace = CGColorSpace(name: CGColorSpace.sRGB)
    }
    let renderer = view.device.flatMap { try? SDRSurfaceMetalRenderer(surface: surface, device: $0, view: view) }
    view.delegate = renderer
    renderer?.requestRedraw()
    return (view, renderer)
}

struct SDRSurfaceCanvas: View {
    let surface: IOSurfaceFrame
    var fallbackImage: (() -> CGImage?)? = nil

    var body: some View {
        if MTLCreateSystemDefaultDevice() != nil {
            SDRMetalSurfaceRepresentable(surface: surface)
                .allowsHitTesting(false)
                .accessibilityHidden(true)
        } else if let cg = fallbackImage?() ?? IOSurfaceDisplaySupport.makeCGImage(from: surface) {
            Image(decorative: cg, scale: 1).resizable().interpolation(.high)
        } else {
            Color.clear
        }
    }
}

#if os(macOS)
private struct SDRMetalSurfaceRepresentable: NSViewRepresentable {
    let surface: IOSurfaceFrame
    final class Coordinator { var renderer: SDRSurfaceMetalRenderer? }
    func makeCoordinator() -> Coordinator { Coordinator() }
    func makeNSView(context: Context) -> MTKView {
        let (view, renderer) = makeSDRMetalView(surface: surface)
        context.coordinator.renderer = renderer
        return view
    }
    func updateNSView(_ view: MTKView, context: Context) {
        context.coordinator.renderer?.surface = surface
    }
    static func dismantleNSView(_ view: MTKView, coordinator: Coordinator) {
        view.isPaused = true
        view.delegate = nil
        view.releaseDrawables()
        coordinator.renderer?.releaseResources()
        coordinator.renderer = nil
    }
}
#else
private struct SDRMetalSurfaceRepresentable: UIViewRepresentable {
    let surface: IOSurfaceFrame
    final class Coordinator { var renderer: SDRSurfaceMetalRenderer? }
    func makeCoordinator() -> Coordinator { Coordinator() }
    func makeUIView(context: Context) -> MTKView {
        let (view, renderer) = makeSDRMetalView(surface: surface)
        context.coordinator.renderer = renderer
        return view
    }
    func updateUIView(_ view: MTKView, context: Context) {
        context.coordinator.renderer?.surface = surface
    }
    static func dismantleUIView(_ view: MTKView, coordinator: Coordinator) {
        view.isPaused = true
        view.delegate = nil
        view.releaseDrawables()
        coordinator.renderer?.releaseResources()
        coordinator.renderer = nil
    }
}

final class SDRSurfaceUIContainerView: UIView {
    private let mtkView: MTKView
    private var renderer: SDRSurfaceMetalRenderer?

    init?(surface: IOSurfaceFrame) {
        guard MTLCreateSystemDefaultDevice() != nil else { return nil }
        let (view, renderer) = makeSDRMetalView(surface: surface)
        guard let renderer else { return nil }
        self.mtkView = view
        self.renderer = renderer
        super.init(frame: .zero)
        isUserInteractionEnabled = false
        mtkView.frame = bounds
        mtkView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        addSubview(mtkView)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    func update(surface: IOSurfaceFrame) {
        renderer?.surface = surface
    }

    func releaseResources() {
        mtkView.isPaused = true
        mtkView.delegate = nil
        mtkView.releaseDrawables()
        renderer?.releaseResources()
        renderer = nil
    }
}
#endif
