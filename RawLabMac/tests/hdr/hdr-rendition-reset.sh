#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_test_init
rawlab_mac_make_temp_dir OUT rawlab-hdr-rendition-reset
rawlabkit_flags link "$OUT/swiftpm" macos 0
rawlab_mac_swiftc "${RAWLABKIT_SWIFTC_FLAGS[@]}" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvas.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvasRenderer.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvasView.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRMonitoring.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRRenditionMacSlider.swift" \
    "$ROOT/RawLabMac/tests/hdr/HDRRenditionResetTests.swift" \
    -framework SwiftUI -framework AppKit -o "$OUT/test"
"$OUT/test"
