#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_make_temp_dir OUT rawlab-close-missing-photo
rawlab_mac_compile_native full-app "$OUT/swiftpm" "$OUT/test" -- \
    "$ROOT/RawLabMac/tests/workspace/CloseMissingPhotoTests.swift"
"$OUT/test"
