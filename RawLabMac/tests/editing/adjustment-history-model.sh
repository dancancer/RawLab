#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_make_temp_dir OUT rawlab-adjustment-history
rawlab_mac_compile_native editor-model "$OUT/swiftpm" "$OUT/test" -- \
    "$ROOT/RawLabMac/tests/editing/QuickPresetModelChecks.swift" \
    "$ROOT/RawLabMac/tests/editing/SubjectMaskChecks.swift" \
    "$ROOT/RawLabMac/tests/editing/SubjectMaskBrushChecks.swift" \
    "$ROOT/RawLabMac/tests/editing/ObjectMaskChecks.swift" \
    "$ROOT/RawLabMac/tests/lib/MiddleButtonEvent.swift" \
    "$ROOT/RawLabMac/Sources/Controls/MaskCanvasOverlay.swift" \
    "$ROOT/RawLabMac/Sources/Controls/MaskCanvasGeometry.swift" \
    "$ROOT/RawLabMac/Sources/Controls/ObjectSelectCanvas.swift" \
    "$ROOT/RawLabMac/Sources/Presentation/MacCanvasInput.swift" \
    "${RAWLAB_HISTORY_TEST_SOURCE:-$ROOT/RawLabMac/tests/editing/EditorAdjustmentHistoryTests.swift}"
"$OUT/test" "$@"
