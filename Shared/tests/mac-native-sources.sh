#!/bin/bash
# Used by the Mac app harnesses that compile the full product source set:
# every RawLabMac/Sources file plus every Shared/RawLabAppleUI Swift file. The harnesses
# glob RawLabMac/Sources and pass MAC_SHARED_SWIFT_SOURCES below instead of
# their own RawLabAppleUI glob: keep MAC_NATIVE_SWIFT_SOURCES covering all native
# HDR and bridged files in Shared/RawLabAppleUI.
# scripts/ci/test_mac_native_sources.py fails on drift, so a new file costs
# one line in this list instead of one per harness.
# Harnesses that pass these sources must bridge against sony2fuji_hdr.h, not
# sony2fuji_c.h: Shared/RawLabAppleUI reaches the HDR C ABI, and the HDR header is a
# superset that includes sony2fuji_c.h itself (same choice as the native HDR
# harnesses sourced by Shared/tests/hdr-native-sources.sh).
MAC_NATIVE_SWIFT_SOURCES=(
    # Paired with ProcessingMigration.swift in RawLabKit; subset harnesses
    # compile both or neither.
    "$ROOT/Shared/RawLabAppleUI/ProcessingMigrationNative.swift"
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
    "$ROOT/Shared/RawLabAppleUI/ViewportNative.swift"
)
MAC_SHARED_SWIFT_SOURCES=(
    "$ROOT"/Shared/RawLabAppleUI/*.swift
)
MAC_NATIVE_BRIDGING_HEADER="$ROOT/lutools/include/sony2fuji/ffi/sony2fuji_hdr.h"
