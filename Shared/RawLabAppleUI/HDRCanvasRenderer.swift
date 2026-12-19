import RawLabKit
import SwiftUI
import MetalKit
import Observation
import IOSurface
#if os(macOS)
import AppKit
#else
import UIKit
#endif

extension HDRCanvasRenderer {
    func observeDisplayState() {
        guard !isDisposed else { return }
        final class WeakBox: @unchecked Sendable {
            weak var value: HDRCanvasRenderer?
            init(_ value: HDRCanvasRenderer) { self.value = value }
        }
        let box = WeakBox(self)
        withObservationTracking {
            _ = state.mode
            _ = state.falseColor
        } onChange: {
            DispatchQueue.main.async {
                guard let renderer = box.value, !renderer.isDisposed else { return }
                renderer.scheduleUpdate()
                renderer.observeDisplayState()
            }
        }
    }

    func registerNotifications() {
        let center = NotificationCenter.default
        #if os(macOS)
        let activeNames: [Notification.Name] = [
            NSApplication.didBecomeActiveNotification,
            NSApplication.didChangeScreenParametersNotification
        ]
        for name in activeNames {
            observers.append(center.addObserver(forName: name, object: NSApp, queue: .main) { [weak self] _ in
                self?.scheduleUpdate()
            })
        }
        observers.append(center.addObserver(forName: NSApplication.didResignActiveNotification, object: NSApp, queue: .main) { [weak self] _ in
            self?.releaseResources()
        })
        observers.append(center.addObserver(forName: NSWindow.didChangeScreenNotification, object: nil, queue: .main) { [weak self] note in
            guard let self, let window = self.view?.window, (note.object as AnyObject?) === window else { return }
            self.scheduleUpdate()
        })
        observers.append(center.addObserver(forName: NSWindow.didChangeOcclusionStateNotification, object: nil, queue: .main) { [weak self] note in
            guard let self, let window = self.view?.window, (note.object as AnyObject?) === window else { return }
            if window.occlusionState.contains(.visible) {
                self.scheduleUpdate()
            } else {
                self.releaseResources()
            }
        })
        #else
        let activeNames: [Notification.Name] = [
            UIApplication.didBecomeActiveNotification,
            UIScreen.brightnessDidChangeNotification,
            UIScreen.referenceDisplayModeStatusDidChangeNotification,
            UIScreen.capturedDidChangeNotification,
            UIScreen.modeDidChangeNotification,
            UIScene.didActivateNotification
        ]
        for name in activeNames {
            observers.append(center.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                self?.scheduleUpdate()
            })
        }
        let resignNames: [Notification.Name] = [
            UIApplication.willResignActiveNotification,
            UIApplication.didEnterBackgroundNotification
        ]
        for name in resignNames {
            observers.append(center.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                self?.releaseResources()
            })
        }
        #endif
    }

    private func isViewActive(_ view: MTKView) -> Bool {
        if let override = HDRCanvasTesting.isActiveOverride {
            return override()
        }
        #if os(macOS)
        return NSApp.isActive && view.window?.isVisible == true
        #else
        return UIApplication.shared.applicationState == .active && view.window != nil
        #endif
    }

    private func currentHeadroom(for view: MTKView) -> Double {
        let raw: Double
        if let override = HDRCanvasTesting.headroomOverride {
            raw = override()
        } else {
            #if os(macOS)
            raw = Double(view.window?.screen?.maximumExtendedDynamicRangeColorComponentValue ?? 1)
            #else
            raw = Double(view.window?.windowScene?.screen.currentEDRHeadroom ?? 1)
            #endif
        }
        return HDRDisplayState.quantizedHeadroom(raw)
    }

    private func requestRedraw(_ view: MTKView) {
        (view as? HDRMTKView)?.recordRedrawRequest()
        #if os(macOS)
        view.needsDisplay = true
        #else
        view.setNeedsDisplay()
        #endif
    }

    func releaseResources() {
        guard Thread.isMainThread else {
            DispatchQueue.main.async { [weak self] in self?.releaseResources() }
            return
        }
        generation &+= 1
        inFlightPresentation = nil
        inFlightParameters = nil
        texture = nil
        cachedSurface = nil
        readyPresentation = nil
        readyParameters = nil
        drawnPresentation = nil
        drawnParameters = nil
        cachedSourcePresentation = nil
        cachedSourceBuffers = nil
        view?.releaseDrawables()
    }

    func scheduleUpdate() {
        guard Thread.isMainThread else {
            DispatchQueue.main.async { [weak self] in self?.scheduleUpdate() }
            return
        }
        guard let view else { return }
        guard isViewActive(view) else {
            releaseResources()
            return
        }
        let headroom = currentHeadroom(for: view)
        let desired = HDRDisplayParameters(headroom: headroom, mode: state.mode, falseColor: state.falseColor)
        if readyPresentation !== presentation {
            texture = nil
            readyPresentation = nil
            readyParameters = nil
            drawnPresentation = nil
            drawnParameters = nil
        }
        if readyPresentation === presentation && readyParameters == desired && texture != nil {
            generation &+= 1
            inFlightPresentation = nil
            inFlightParameters = nil
            if view.isHidden {
                view.isHidden = false
                requestRedraw(view)
            } else if drawnPresentation !== presentation || drawnParameters != desired {
                requestRedraw(view)
            }
            return
        }
        prepareIfNeeded(for: desired, in: view)
    }

    private func prepareIfNeeded(for desired: HDRDisplayParameters, in view: HDRMTKView) {
        let targetPresentation = presentation
        if inFlightPresentation === targetPresentation && inFlightParameters == desired {
            return
        }
        generation &+= 1
        let gen = generation
        inFlightPresentation = targetPresentation
        inFlightParameters = desired
        let reusableSource = (cachedSourcePresentation === targetPresentation) ? cachedSourceBuffers : nil

        prepareQueue.async { [weak self, weak view, device, queue, computePipeline] in
            guard let self else { return }
            do {
                // 三条分支都按原尺寸建纹理，超限时直接失败，界面提示"HDR 显示不可用，当前显示 SDR。"
                try Self.requireTextureFits(width: targetPresentation.width, height: targetPresentation.height, device: device)
                let preparedTexture: MTLTexture
                let sourceForCache: LinearSourceBuffers?
                let surfaceForCache: IOSurfaceRef?
                if let surfaceDisplay = targetPresentation as? HDRSurfaceDisplayImage,
                   let ioSurface = Self.makeHDRIOSurface(width: targetPresentation.width, height: targetPresentation.height),
                   try surfaceDisplay.renderDisplaySurface(desired, toSurface: ioSurface as AnyObject) {
                    let desc = MTLTextureDescriptor.texture2DDescriptor(
                        pixelFormat: .rgba16Float,
                        width: targetPresentation.width,
                        height: targetPresentation.height,
                        mipmapped: false
                    )
                    desc.usage = .shaderRead
                    guard let boundTexture = device.makeTexture(descriptor: desc, iosurface: ioSurface, plane: 0) else {
                        throw HDRDisplayFailure.invalidBuffer
                    }
                    preparedTexture = boundTexture
                    sourceForCache = nil
                    surfaceForCache = ioSurface
                } else if let linear = targetPresentation as? HDRLinearDisplayImage {
                    let source: LinearSourceBuffers
                    if let reusableSource {
                        source = reusableSource
                    } else {
                        source = try Self.makeLinearSourceBuffers(linear: linear, device: device)
                    }
                    preparedTexture = try Self.renderComputeTexture(
                        source: source,
                        parameters: desired,
                        device: device,
                        queue: queue,
                        pipeline: computePipeline
                    )
                    sourceForCache = source
                    surfaceForCache = nil
                } else {
                    let data = try targetPresentation.rgba16F(desired)
                    preparedTexture = try Self.makeTexture(
                        fromRGBA16F: data,
                        width: targetPresentation.width,
                        height: targetPresentation.height,
                        device: device
                    )
                    sourceForCache = nil
                    surfaceForCache = nil
                }
                DispatchQueue.main.async { [weak self, weak view] in
                    guard let self, let view, self.generation == gen, self.presentation === targetPresentation else { return }
                    self.inFlightPresentation = nil
                    self.inFlightParameters = nil
                    if let sourceForCache {
                        self.cachedSourcePresentation = targetPresentation
                        self.cachedSourceBuffers = sourceForCache
                    } else {
                        self.cachedSourcePresentation = nil
                        self.cachedSourceBuffers = nil
                    }
                    self.cachedSurface = surfaceForCache
                    self.texture = preparedTexture
                    self.readyPresentation = targetPresentation
                    self.readyParameters = desired
                    view.isHidden = false
                    self.publish(headroom: desired.safeHeadroom, failed: false)
                    self.requestRedraw(view)
                }
            } catch {
                DispatchQueue.main.async { [weak self, weak view] in
                    guard let self, let view, self.generation == gen, self.presentation === targetPresentation else { return }
                    self.inFlightPresentation = nil
                    self.inFlightParameters = nil
                    self.texture = nil
                    self.cachedSurface = nil
                    self.readyPresentation = nil
                    self.readyParameters = nil
                    self.drawnPresentation = nil
                    self.drawnParameters = nil
                    self.cachedSourcePresentation = nil
                    self.cachedSourceBuffers = nil
                    view.isHidden = true
                    view.releaseDrawables()
                    self.publish(headroom: desired.safeHeadroom, failed: true)
                }
            }
        }
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {
        guard size.width > 0, size.height > 0 else { return }
        requestRedraw(view)
        if texture == nil {
            scheduleUpdate()
        }
    }

    func draw(in view: MTKView) {
        (view as? HDRMTKView)?.recordDrawCall()
        HDRCanvasTesting.onDraw?(view)
        guard isViewActive(view) else {
            releaseResources()
            return
        }
        let headroom = currentHeadroom(for: view)
        let desired = HDRDisplayParameters(headroom: headroom, mode: state.mode, falseColor: state.falseColor)
        if readyPresentation !== presentation {
            texture = nil
            readyPresentation = nil
            readyParameters = nil
            drawnPresentation = nil
            drawnParameters = nil
        }
        if readyPresentation !== presentation || readyParameters != desired || texture == nil {
            if let mtk = view as? HDRMTKView {
                prepareIfNeeded(for: desired, in: mtk)
            }
            guard texture != nil, readyPresentation === presentation, readyParameters == desired else {
                return
            }
        } else if inFlightPresentation != nil || inFlightParameters != nil {
            generation &+= 1
            inFlightPresentation = nil
            inFlightParameters = nil
        }
        guard view.drawableSize.width > 0, view.drawableSize.height > 0 else { return }
        guard let texture,
              let drawable = view.currentDrawable,
              let pass = view.currentRenderPassDescriptor,
              let command = queue.makeCommandBuffer(),
              let encoder = command.makeRenderCommandEncoder(descriptor: pass) else {
            view.isHidden = true
            view.releaseDrawables()
            texture = nil
            readyPresentation = nil
            readyParameters = nil
            drawnPresentation = nil
            drawnParameters = nil
            publish(headroom: headroom, failed: true)
            return
        }
        encoder.setRenderPipelineState(renderPipeline)
        encoder.setFragmentTexture(texture, index: 0)
        encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        encoder.endEncoding()
        let framePresentation = presentation
        let frameParameters = desired
        command.addCompletedHandler { [weak self, weak view] completed in
            guard completed.status == .error else { return }
            DispatchQueue.main.async {
                guard let self, let view,
                      self.readyPresentation === framePresentation,
                      self.readyParameters == frameParameters else { return }
                view.isHidden = true
                view.isPaused = true
                view.releaseDrawables()
                self.texture = nil
                self.readyPresentation = nil
                self.readyParameters = nil
                self.drawnPresentation = nil
                self.drawnParameters = nil
                self.state.update(headroom: headroom, failed: true)
            }
        }
        command.present(drawable)
        command.commit()
        drawnPresentation = presentation
        drawnParameters = desired
        view.isHidden = false
        publish(headroom: headroom, failed: false)
    }

    private func publish(headroom: Double, failed: Bool) {
        guard abs(state.headroom - headroom) > 0.004999 || state.displayFailed != failed else { return }
        DispatchQueue.main.async { [weak state] in state?.update(headroom: headroom, failed: failed) }
    }

    /// 超限纹理描述符会让 Metal 断言终止进程，建纹理前先检查。
    static func requireTextureFits(width: Int, height: Int, device: MTLDevice) throws {
        let maxSide = MetalTextureLimits.maxTexture2DSide(device: device)
        guard MetalTextureLimits.fits(width: width, height: height, maxSide: maxSide) else {
            throw HDRDisplayFailure.invalidBuffer
        }
    }

    static func makeHDRIOSurface(width: Int, height: Int) -> IOSurfaceRef? {
        guard width > 0, height > 0 else { return nil }
        let rawRow = width * 8
        let bytesPerRow = (rawRow + 63) & ~63
        let allocSize = bytesPerRow * height
        let props: [CFString: Any] = [
            kIOSurfaceWidth: width,
            kIOSurfaceHeight: height,
            kIOSurfaceBytesPerElement: 8,
            kIOSurfaceBytesPerRow: bytesPerRow,
            kIOSurfaceAllocSize: allocSize,
            kIOSurfacePixelFormat: Int(0x52476841) // 'RGhA'
        ]
        return IOSurfaceCreate(props as CFDictionary)
    }

    static func makeLinearSourceBuffers(linear: HDRLinearDisplayImage, device: MTLDevice) throws -> LinearSourceBuffers {
        let width = linear.width, height = linear.height
        let contentHeadroom = linear.statistics.headroom
        guard width > 0, height > 0, width <= 128_000_000 / height,
              contentHeadroom.isFinite, contentHeadroom >= 1 else {
            throw HDRDisplayFailure.invalidBuffer
        }
        let pixelFloats = width * 3
        let totalFloats = pixelFloats * height
        let byteCount = totalFloats * MemoryLayout<Float>.size
        guard let hdrMetal = device.makeBuffer(length: byteCount, options: .storageModeShared),
              let sdrMetal = device.makeBuffer(length: byteCount, options: .storageModeShared) else {
            throw HDRDisplayFailure.invalidBuffer
        }
        try linear.withLinearPlanes { hdr, hdrStride, sdr, sdrStride in
            guard hdrStride >= pixelFloats, sdrStride >= pixelFloats,
                  hdr.count >= (height - 1) * hdrStride + pixelFloats,
                  sdr.count >= (height - 1) * sdrStride + pixelFloats,
                  let hdrBase = hdr.baseAddress, let sdrBase = sdr.baseAddress else {
                throw HDRDisplayFailure.invalidBuffer
            }
            let hdrDst = hdrMetal.contents().assumingMemoryBound(to: Float.self)
            let sdrDst = sdrMetal.contents().assumingMemoryBound(to: Float.self)
            if hdrStride == pixelFloats {
                memcpy(hdrDst, hdrBase, byteCount)
            } else {
                for row in 0..<height {
                    memcpy(hdrDst + row * pixelFloats, hdrBase + row * hdrStride, pixelFloats * MemoryLayout<Float>.size)
                }
            }
            if sdrStride == pixelFloats {
                memcpy(sdrDst, sdrBase, byteCount)
            } else {
                for row in 0..<height {
                    memcpy(sdrDst + row * pixelFloats, sdrBase + row * sdrStride, pixelFloats * MemoryLayout<Float>.size)
                }
            }
        }
        return LinearSourceBuffers(hdr: hdrMetal, sdr: sdrMetal, width: width, height: height, contentHeadroom: contentHeadroom)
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

    private static func makeTexture(fromRGBA16F data: Data, width: Int, height: Int, device: MTLDevice) throws -> MTLTexture {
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

}
