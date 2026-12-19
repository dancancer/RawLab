#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLab/tests/lib/ios-harness.sh"
rawlab_ios_host_init
rawlab_ios_make_temp_dir OUT rawlab-ios-system-open
clang++ -std=c++17 -O2 \
    -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
    -I "$ROOT/lutools/include" -I "$ROOT/lutools/src" \
    -c "$ROOT/lutools/src/codecs/raster/file_detect.cpp" -o "$OUT/file_detect.o"
clang++ -std=c++17 -O2 \
    -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
    -I "$ROOT/lutools/include" -I "$ROOT/lutools/src" \
    -c "$ROOT/lutools/src/ffi/file_detect_c.cpp" -o "$OUT/file_detect_c.o"
rawlabkit_flags link "$OUT/swiftpm" macos 0
rawlab_ios_host_swiftc "${RAWLABKIT_SWIFTC_FLAGS[@]}" -module-cache-path "$OUT/module-cache" \
    -I "$ROOT/lutools/include/sony2fuji/ffi" \
    "$ROOT/Shared/RawLabNative/FileDetectNative.swift" \
    "$ROOT/RawLab/RawLab/Core/Models/PhotoImportTypes.swift" \
    "$ROOT/RawLab/tests/workspace/SystemOpenTests.swift" \
    "$OUT/file_detect.o" "$OUT/file_detect_c.o" -lc++ -o "$OUT/test"
"$OUT/test"
