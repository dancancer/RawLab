#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_native_env
rawlab_mac_make_temp_dir OUT rawlab-snapshot-reference
DNG_FIXTURE="${RAWLAB_TEST_DNG:-$ROOT/lutools/examples/DJI_20250602164503_0444_D.DNG}"
rawlab_mac_compile_native editor-model "$OUT/swiftpm" "$OUT/test" -- \
    "$ROOT/RawLabMac/Sources/Presentation/MacViewingState.swift" \
    "$ROOT/RawLabMac/tests/editing/SnapshotAndReferenceTests.swift" \
    -Xlinker -rpath -Xlinker "$(pkg-config --variable=libdir opencv4)"
"$OUT/test" "$DNG_FIXTURE"
