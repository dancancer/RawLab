#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLab/tests/lib/ios-harness.sh"
rawlab_ios_host_init
rawlab_ios_make_temp_dir OUT rawlab-ios-tool-drafts
rawlabkit_flags link "$OUT/swiftpm" macos 0
rawlab_ios_host_swiftc "${RAWLABKIT_SWIFTC_FLAGS[@]}" -whole-module-optimization -module-cache-path "$OUT/modules" \
    "$ROOT/RawLab/RawLab/Core/Models/PhotoImportTypes.swift" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorToolDraft.swift" \
    "$ROOT/RawLab/RawLab/UI/Editor/IOSAdjustmentTransferPresentation.swift" \
    "$ROOT/RawLab/RawLab/UI/Editor/IOSAdjustmentSummaryView.swift" \
    "$ROOT/RawLab/RawLab/UI/Editor/IOSAdjustmentScopeEditor.swift" \
    "$ROOT/RawLab/tests/editing/EditorToolDraftTests.swift" \
    -framework SwiftUI -o "$OUT/tests"
cd "$ROOT"
"$OUT/tests"
