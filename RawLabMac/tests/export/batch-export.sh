#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_make_temp_dir OUT rawlab-batch
rawlab_mac_compile_native render-engine "$OUT/swiftpm" "$OUT/test" -- \
    "$ROOT/RawLabMac/tests/export/BatchExportTests.swift" \
    "$ROOT/RawLabMac/tests/export/BatchExportX3fTargetTests.swift"
"$OUT/test"
