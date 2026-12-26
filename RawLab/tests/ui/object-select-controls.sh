#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLab/tests/lib/ios-harness.sh"
rawlab_ios_sim_init
DEVICE="${1:?Dedicated simulator UUID}"
OUT="${2:?New output directory}"
mkdir -p "$OUT/ObjectControlsTest.app"
OUT="$(cd "$OUT" && pwd)"
python3 - "$OUT/ObjectControlsTest.app" <<'PY'
import pathlib, plistlib, sys
app = pathlib.Path(sys.argv[1])
plistlib.dump({
    "CFBundleExecutable": "object-select-controls",
    "CFBundleIdentifier": "com.rawlab.tests.object-select-controls",
    "CFBundlePackageType": "APPL",
    "CFBundleVersion": "1",
    "MinimumOSVersion": "18.0",
}, (app / "Info.plist").open("wb"))
PY
cat > "$OUT/probe-stub.c" <<'C'
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "RawLab/RawLab/Support/RawMetadataBridge.h"
sony2fuji_status sony2fuji_detect_file_kind(const char* p, const char* n, const char* m, sony2fuji_file_kind* k, sony2fuji_file_container* c) { (void)p;(void)n;(void)m;(void)k;(void)c; return SONY2FUJI_STATUS_INVALID_ARGUMENT; }
RawFileKind rawlab_probe_raw_file(const char* p) { (void)p; return RAWLAB_FILE_NOT_RAW; }
C
xcrun --sdk iphonesimulator clang -target "$RAWLAB_IOS_SIM_TARGET" -isysroot "$RAWLAB_IOS_SIM_SDK" \
    -I"$ROOT" -I"$ROOT/lutools/include" -c "$OUT/probe-stub.c" -o "$OUT/probe-stub.o"
rawlabkit_flags link "$OUT/swiftpm" iphonesimulator 0
rawlab_ios_sim_swiftc "${RAWLABKIT_SWIFTC_FLAGS[@]}" -DRAWLAB_UI_CONTROLS_ONLY -module-cache-path "${RAWLAB_TRANSFER_MODULE_CACHE:-$OUT/module-cache}" \
    -import-objc-header "$ROOT/RawLab/RawLab/Support/RawLab-Bridging-Header.h" -Xcc -I"$ROOT/lutools/include" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorCoordinator.swift" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorCoordinator+Preview.swift" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorCoordinator+PresetsAndXMP.swift" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorCoordinator+DraftLifecycle.swift" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorCoordinator+ImageMask.swift" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorCoordinator+ObjectMask.swift" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorCoordinator+LookLibrary.swift" \
    "$ROOT/RawLab/RawLab/UI/EditorState/EditorToolDraft.swift" \
    "$ROOT/RawLab/RawLab/Core/ViewModel/EditorResetTransaction.swift" \
    "$ROOT/RawLab/RawLab/Core/Models/PhotoImportTypes.swift" \
    "$ROOT/RawLab/RawLab/UI/Preview/PhotoZoomGeometry.swift" \
    "$ROOT/RawLab/RawLab/UI/Panels/IOSObjectSelectControls.swift" \
    "$ROOT/RawLab/RawLab/UI/Controls/IOSObjectMaskSettingsSection.swift" \
    "$ROOT/RawLab/tests/ui/IOSObjectSelectControlsTests.swift" \
    "$OUT/probe-stub.o" \
    -framework SwiftUI -framework PhotosUI -framework UniformTypeIdentifiers \
    -o "$OUT/ObjectControlsTest.app/object-select-controls"
codesign --force --sign - "$OUT/ObjectControlsTest.app" >/dev/null
xcrun simctl spawn "$DEVICE" "$OUT/ObjectControlsTest.app/object-select-controls"
