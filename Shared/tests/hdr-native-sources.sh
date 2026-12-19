#!/bin/bash
# Used by the native Apple harnesses that compile the product rendering adapters.
HDR_SWIFT_SOURCES=(
    "$ROOT/Shared/RawLabAppleUI/HDRSource.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRSourceCache.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRImage.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRImageExport.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRPresentation.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRCanvas.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRCanvasRenderer.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRCanvasView.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRMonitoring.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRRenditionMacSlider.swift"
    "$ROOT/Shared/RawLabAppleUI/HDRRenditionIOSSlider.swift"
)
