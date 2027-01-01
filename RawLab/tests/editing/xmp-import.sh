#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLab/tests/lib/ios-harness.sh"
rawlab_ios_host_init
rawlab_ios_make_temp_dir OUT rawlab-ios-xmp-import

APP="$OUT/XmpImportTests.app"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"

clang++ -std=c++17 -O2 -w \
    -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
    -I "$ROOT/lutools/third_party/pugixml" \
    -c "$ROOT/lutools/third_party/pugixml/pugixml.cpp" -o "$OUT/pugixml.o"

clang -O2 -w \
    -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
    -I "$ROOT/lutools/third_party/sqlite3" \
    -c "$ROOT/lutools/third_party/sqlite3/sqlite3.c" -o "$OUT/sqlite3.o"

for source in \
    codecs/raster/xmp_import \
    base/pinned_source_file \
    domain/color/lut_parser \
    domain/color/lut_compatibility \
    domain/color/lut_preview_comparison \
    domain/color/dcp_compiler \
    domain/color/dcp_look \
    domain/recipe/capture_sharpening_recipe \
    domain/recipe/master_recipe_overlay \
    domain/tone/photo_display_v5_exposure \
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
    ffi/xmp_c \
    ffi/lut_compatibility_c \
    ffi/dcp_compiler_c \
    ffi/store_c; do
    clang++ -std=c++17 -O2 \
        -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
        -I "$ROOT/lutools/include" -I "$ROOT/lutools/src" \
        -I "$ROOT/lutools/third_party" -I "$ROOT/lutools/third_party/sqlite3" \
        -I "$ROOT/lutools/third_party/pugixml" \
        -c "$ROOT/lutools/src/$source.cpp" -o "$OUT/$(basename "$source").o"
done

cat > "$OUT/xmp_test_stubs.cpp" <<'CPP'
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/dcp_look.h"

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

extern "C" sony2fuji_status sony2fuji_validate_look(
    const char* path,
    sony2fuji_look_format* format,
    uint32_t* format_version
) {
    if (format) *format = SONY2FUJI_LOOK_UNKNOWN;
    if (format_version) *format_version = 0;
    if (!path || !path[0]) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    std::error_code ec;
    const auto file = std::filesystem::u8path(path);
    if (!std::filesystem::is_regular_file(file, ec) || ec) return SONY2FUJI_STATUS_IO_ERROR;
    std::ifstream readable(file, std::ios::binary);
    if (!readable) return SONY2FUJI_STATUS_IO_ERROR;
    readable.close();
    const auto kind = sony2fuji::LUTParser::detectFormat(path);
    if (kind == "rlook") {
        const auto look = sony2fuji::DcpLook::loadCached(path);
        if (!look) return SONY2FUJI_STATUS_UNSUPPORTED;
        if (format) *format = SONY2FUJI_LOOK_RLOOK;
        if (format_version) *format_version = look->formatVersion();
        return SONY2FUJI_STATUS_OK;
    }
    if (kind == "cube" || kind == "vlt") {
        const auto lut = sony2fuji::LUTParser::loadLUT(path);
        if (!lut || !lut->isValid()) return SONY2FUJI_STATUS_UNSUPPORTED;
        if (!lut->isPhotoLUT()) return SONY2FUJI_STATUS_UNSUPPORTED;
        if (format) *format = (kind == "vlt") ? SONY2FUJI_LOOK_VLT : SONY2FUJI_LOOK_CUBE;
        if (format_version && kind == "vlt") *format_version = 1;
        return SONY2FUJI_STATUS_OK;
    }
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

extern "C" sony2fuji_lut_color_state sony2fuji_inspect_lut_color(const char* path) {
    if (!path || !path[0]) return static_cast<sony2fuji_lut_color_state>(6);
    if (sony2fuji::LUTParser::detectFormat(path) == "rlook") {
        return sony2fuji::DcpLook::loadCached(path)
            ? static_cast<sony2fuji_lut_color_state>(static_cast<int32_t>(sony2fuji::LUTContractState::Legacy))
            : static_cast<sony2fuji_lut_color_state>(6);
    }
    const auto lut = sony2fuji::LUTParser::loadLUT(path);
    if (!lut) return static_cast<sony2fuji_lut_color_state>(6);
    return static_cast<sony2fuji_lut_color_state>(static_cast<int32_t>(lut->contractState()));
}
CPP

clang++ -std=c++17 -O2 \
    -isysroot "$RAWLAB_IOS_HOST_SDK" -target "$RAWLAB_IOS_HOST_TARGET" \
    -I "$ROOT/lutools/include" \
    -c "$OUT/xmp_test_stubs.cpp" -o "$OUT/xmp_test_stubs.o"

rawlabnative_flags link "$OUT/swiftpm" macos 0 inspection
rawlab_ios_host_swiftc "${RAWLABNATIVE_SWIFTC_FLAGS[@]}" \
    -parse-as-library \
    -module-cache-path "${RAWLAB_TRANSFER_MODULE_CACHE:-$OUT/module-cache}" \
    -import-objc-header "$ROOT/RawLab/RawLab/Support/RawLab-Bridging-Header.h" \
    -Xcc -I"$ROOT/lutools/include" \
    "$ROOT/Shared/RawLabNative/XmpImportNative.swift" \
    "$ROOT/Shared/RawLabNative/LookLibrary.swift" \
    "$ROOT/Shared/RawLabNative/DCPCompiler.swift" \
    "$ROOT/Shared/RawLabNative/CoreEditStoreBackend.swift" \
    "$ROOT/RawLab/RawLab/Core/Looks/LookImportCoordinator.swift" \
    "$ROOT/RawLab/RawLab/Core/Models/PhotoImportTypes.swift" \
    "$ROOT/RawLab/tests/editing/XmpImportTests.swift" \
    "$OUT"/*.o -lc++ -lz \
    -framework Foundation -framework SwiftUI -framework PhotosUI \
    -framework UniformTypeIdentifiers -framework ImageIO -framework CoreTransferable \
    -o "$APP/Contents/MacOS/XmpImportTests"

cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>dev.rawlab.ios.xmp-import-tests</string>
<key>CFBundleExecutable</key><string>XmpImportTests</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSBackgroundOnly</key><true/>
</dict></plist>
PLIST
for localization in "$ROOT"/RawLab/RawLab/Resources/*.lproj; do
    cp -R "$localization" "$APP/Contents/Resources/"
done
codesign --force --sign - "$APP" >/dev/null
"$APP/Contents/MacOS/XmpImportTests"
