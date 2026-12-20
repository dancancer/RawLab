#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_test_init
rawlab_mac_make_temp_dir OUT rawlab-render-scheduling
rawlabnative_flags link "$OUT/swiftpm" macos 0 types_only
rawlab_mac_swiftc "${RAWLABNATIVE_SWIFTC_FLAGS[@]}" -parse-as-library -O \
    "$ROOT/RawLabMac/Sources/Rendering/RenderScheduling.swift" \
    "$ROOT/RawLabMac/tests/rendering/RenderSchedulingTests.swift" \
    -o "$OUT/render-scheduling"
"$OUT/render-scheduling"

CORE_BUILD="${RAWLAB_BUILD_DIR:-$ROOT/lutools/build-macos}"
if [ -f "$CORE_BUILD/libsony2fuji_core.a" ]; then
    rawlab_mac_compile_native render-engine "$OUT/swiftpm" "$OUT/render-scheduling-native" -- \
        -parse-as-library -D RAWLAB_NATIVE_RENDER_SCHEDULING \
        "$ROOT/RawLabMac/tests/rendering/RenderSchedulingTests.swift"
    "$OUT/render-scheduling-native"
fi
