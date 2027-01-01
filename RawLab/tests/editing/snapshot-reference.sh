#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLab/tests/lib/ios-harness.sh"
rawlab_ios_host_init
rawlab_ios_make_temp_dir OUT rawlab-ios-snapshot-reference

for source in \
    domain/recipe/capture_sharpening_recipe \
    domain/recipe/master_recipe_overlay \
    domain/store/gui_store_capture_sharpening \
    domain/store/edit_store_android_props \
    domain/store/edit_store_sqlite_raii \
    domain/store/edit_store_legacy_canon \
    domain/store/edit_store_strict_json \
    domain/store/edit_store_sqlite \
    domain/store/edit_store_backup \
    domain/store/edit_store_sqlite_migrate \
    domain/store/edit_store_sqlite_snapshots \
    domain/store/edit_store_sqlite_presets \
    domain/store/edit_store_sqlite_edits \
    domain/store/edit_store_sqlite_identity \
    domain/store/edit_store_sqlite_identity_index \
    domain/store/edit_store_gui_bridge \
    base/atomic_output_transaction \
    platform/file_lock \
    ffi/store_c \
    base/cpu_executor \
    domain/geometry/photo_geometry \
    domain/geometry/inspection_overlay \
    ffi/inspection_c; do
    clang++ -std=c++17 -O2 \
        -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
        -I "$ROOT/lutools/include" -I "$ROOT/lutools/src" \
        -I "$ROOT/lutools/third_party" -I "$ROOT/lutools/third_party/sqlite3" \
        -c "$ROOT/lutools/src/$source.cpp" -o "$OUT/$(basename "$source").o"
done

clang -O2 \
    -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
    -I "$ROOT/lutools/third_party/sqlite3" \
    -c "$ROOT/lutools/third_party/sqlite3/sqlite3.c" -o "$OUT/sqlite3.o"

cat > "$OUT/status_msg_stub.cpp" <<'CPP'
#include <cstdlib>
#include "sony2fuji/ffi/sony2fuji_c.h"
extern "C" void sony2fuji_release_blob(sony2fuji_blob* blob) {
    if (!blob) return;
    std::free(blob->data);
    blob->data = nullptr;
    blob->size_bytes = 0;
}
extern "C" const char* sony2fuji_status_message(sony2fuji_status status) {
    switch (status) {
        case SONY2FUJI_STATUS_OK: return "ok";
        case SONY2FUJI_STATUS_INVALID_ARGUMENT: return "invalid argument";
        case SONY2FUJI_STATUS_UNSUPPORTED: return "unsupported";
        case SONY2FUJI_STATUS_IO_ERROR: return "io error";
        case SONY2FUJI_STATUS_PROCESSING_ERROR: return "processing error";
        case SONY2FUJI_STATUS_OUT_OF_MEMORY: return "out of memory";
        case SONY2FUJI_STATUS_OUTPUT_IO_ERROR: return "output io error";
        case SONY2FUJI_STATUS_CANCELLED: return "cancelled";
        case SONY2FUJI_STATUS_AI_NOT_READY: return "ai not ready";
        case SONY2FUJI_STATUS_LICENSE_REQUIRED: return "license required";
        default: return "error";
    }
}
CPP
clang++ -std=c++17 -O2 \
    -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
    -I "$ROOT/lutools/include" \
    -c "$OUT/status_msg_stub.cpp" -o "$OUT/status_msg_stub.o"

rawlabnative_flags link "$OUT/swiftpm" macos 0 inspection
rawlab_ios_host_swiftc "${RAWLABNATIVE_SWIFTC_FLAGS[@]}" \
    -DRAWLAB_INSPECTION_NATIVE_ONLY \
    -module-cache-path "${RAWLAB_TRANSFER_MODULE_CACHE:-$OUT/module-cache}" \
    "$ROOT/Shared/RawLabNative/CoreEditStoreBackend.swift" \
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
    "$ROOT/RawLab/tests/editing/SnapshotAndReferenceTests.swift" \
    "$OUT"/*.o -lc++ \
    -framework SwiftUI -framework PhotosUI -framework UniformTypeIdentifiers -framework ImageIO \
    -o "$OUT/snapshot-reference-tests"
"$OUT/snapshot-reference-tests"
