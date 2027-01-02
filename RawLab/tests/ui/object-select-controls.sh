#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLab/tests/lib/ios-harness.sh"
rawlab_ios_sim_init
DEVICE="${1:-}"
OUT="${2:-}"
OWNED_DEVICE=0
if [ -z "$OUT" ]; then
    rawlab_ios_make_temp_dir OUT rawlab-ios-object-controls
fi
cleanup() {
    if [ "$OWNED_DEVICE" -eq 1 ] && [ -n "$DEVICE" ]; then
        xcrun simctl shutdown "$DEVICE" >/dev/null 2>&1 || true
        xcrun simctl delete "$DEVICE" >/dev/null 2>&1 || true
    fi
    rawlab_ios_cleanup_temp_dirs
}
trap cleanup EXIT

if [ -z "$DEVICE" ]; then
    SIMULATOR_PAIR="$(xcrun simctl list runtimes available -j | python3 -c '
import json, sys
items = json.load(sys.stdin).get("runtimes", [])
available = [item for item in items if item.get("platform") == "iOS" and item.get("isAvailable") and item.get("identifier")]
preferred = ("iPhone 16", "iPhone 15", "iPhone 14")
for runtime in sorted(available, key=lambda item: tuple(map(int, item["version"].split("."))), reverse=True):
    phones = {device["name"]: device["identifier"] for device in runtime.get("supportedDeviceTypes", [])
              if device.get("name", "").startswith("iPhone") and device.get("identifier")}
    if phones:
        name = next((name for name in preferred if name in phones), next(iter(phones)))
        print(runtime["identifier"], phones[name])
        break
else:
    sys.exit("No available iOS simulator runtime supports an iPhone device type")
')"
    read -r RUNTIME DEVICE_TYPE <<< "$SIMULATOR_PAIR"
    DEVICE="$(xcrun simctl create "RawLab Object Controls $$" "$DEVICE_TYPE" "$RUNTIME")"
    OWNED_DEVICE=1
fi
xcrun simctl boot "$DEVICE" >/dev/null 2>&1 || true
xcrun simctl bootstatus "$DEVICE" -b >/dev/null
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
cp -R "$ROOT/RawLab/RawLab/Resources/de.lproj" "$OUT/ObjectControlsTest.app/"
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
    "$ROOT/RawLab/RawLab/UI/Panels/IOSMaskLayerControls.swift" \
    "$ROOT/RawLab/RawLab/UI/Panels/IOSObjectSelectControls.swift" \
    "$ROOT/RawLab/RawLab/UI/Controls/IOSObjectMaskSettingsSection.swift" \
    "$ROOT/RawLab/tests/ui/IOSObjectSelectControlsTests.swift" \
    "$OUT/probe-stub.o" \
    -framework SwiftUI -framework PhotosUI -framework UniformTypeIdentifiers \
    -o "$OUT/ObjectControlsTest.app/object-select-controls"
codesign --force --sign - "$OUT/ObjectControlsTest.app" >/dev/null
xcrun simctl spawn "$DEVICE" "$OUT/ObjectControlsTest.app/object-select-controls"
