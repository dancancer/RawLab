#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_test_init
rawlab_mac_make_temp_dir OUT rawlab-mac-crop-interaction
rawlabkit_flags link "$OUT/swiftpm" macos 0
rawlab_mac_swiftc "${RAWLABKIT_SWIFTC_FLAGS[@]}" -module-cache-path "$OUT/ModuleCache" \
    "$ROOT/RawLabMac/Sources/Geometry/MacCropInteraction.swift" \
    "$ROOT/RawLabMac/tests/ui/MacCropInteractionTests.swift" -o "$OUT/tests"
"$OUT/tests"
