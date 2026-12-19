#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_test_init
rawlab_mac_make_temp_dir OUT rawlab-mac-hdr-canvas
rawlabkit_flags link "$OUT/swiftpm" macos 0
rawlab_mac_swiftc "${RAWLABKIT_SWIFTC_FLAGS[@]}" \
    -module-cache-path "${RAWLAB_TRANSFER_MODULE_CACHE:-$OUT/module-cache}" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvas.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvasRenderer.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvasView.swift" \
    "$ROOT/Shared/tests/HDRDisplayGoldens.swift" \
    "$ROOT/RawLabMac/tests/hdr/HDRCanvasTests.swift" \
    -framework SwiftUI -framework AppKit -framework Metal -framework MetalKit -framework Combine \
    -o "$OUT/test"
"$OUT/test"
