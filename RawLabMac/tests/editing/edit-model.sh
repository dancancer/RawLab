#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_make_temp_dir OUT rawlab-edit-model
rawlab_mac_compile_native editor-model "$OUT/swiftpm" "$OUT/test" -- \
    "$ROOT/RawLabMac/tests/editing/PreviewNoticeChecks.swift" \
    "$ROOT/RawLabMac/tests/editing/RasterWhiteBalanceChecks.swift" \
    "$ROOT/RawLabMac/tests/editing/MasterRecipePreviewChecks.swift" \
    "$ROOT/RawLabMac/tests/rendering/AutoAdjustChecks.swift" \
    "$ROOT/RawLabMac/tests/editing/StoreBackupChecks.swift" \
    "$ROOT/RawLabMac/Sources/Library/PhotoLocationButton.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/AdjustmentTransferPresentation.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/AdjustmentSummaryView.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/AdjustmentScopeEditor.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/AdjustmentTransferView.swift" \
    "$ROOT/RawLabMac/tests/workspace/PhotoIdentityChecks.swift" \
    "$ROOT/RawLabMac/tests/workspace/PhotoIdentityFlowChecks.swift" \
    "$ROOT/RawLabMac/tests/workspace/PhotoIdentityRegressionChecks.swift" \
    "$ROOT/RawLabMac/tests/rendering/LookPreviewChecks.swift" \
    "$ROOT/RawLabMac/tests/rendering/LookPreviewSwitchChecks.swift" \
    "$ROOT/RawLabMac/tests/editing/EditModelTests.swift"
"$OUT/test" "$@"

VIEWING_RAW="${1:-$ROOT/lutools/examples/DJI_20250602164503_0444_D.DNG}"
if [ -f "$VIEWING_RAW" ]; then
    bash "$ROOT/RawLabMac/tests/ui/mac-viewing-model.sh" "$VIEWING_RAW"
fi
