#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_test_init
rawlab_mac_make_temp_dir OUT rawlab-folder-drop
clang++ -std=c++17 -O2 \
    -isysroot "$RAWLAB_MAC_SDK" -target "$RAWLAB_MAC_TARGET" \
    -I "$ROOT/lutools/include" -I "$ROOT/lutools/src" \
    -c "$ROOT/lutools/src/codecs/raster/file_detect.cpp" -o "$OUT/file_detect.o"
clang++ -std=c++17 -O2 \
    -isysroot "$RAWLAB_MAC_SDK" -target "$RAWLAB_MAC_TARGET" \
    -I "$ROOT/lutools/include" -I "$ROOT/lutools/src" \
    -c "$ROOT/lutools/src/ffi/file_detect_c.cpp" -o "$OUT/file_detect_c.o"
rawlabkit_flags link "$OUT/swiftpm" macos 0
rawlab_mac_swiftc "${RAWLABKIT_SWIFTC_FLAGS[@]}" -O \
    -I "$ROOT/lutools/include/sony2fuji/ffi" \
    "$ROOT/Shared/RawLabNative/FileDetectNative.swift" \
    "$ROOT/RawLabMac/Sources/Library/FileLibrary.swift" \
    "$ROOT/RawLabMac/tests/workspace/FolderDropTests.swift" \
    "$OUT/file_detect.o" "$OUT/file_detect_c.o" -lc++ \
    -framework SwiftUI -framework AppKit -framework ImageIO -o "$OUT/folder-drop"
"$OUT/folder-drop"
