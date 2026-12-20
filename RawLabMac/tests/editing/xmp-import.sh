#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_test_init
rawlab_mac_make_temp_dir OUT rawlab-xmp-import
APP="$OUT/XmpImportTests.app"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
RPATHS=()
for dependency in libraw_r opencv4 wavelib rawlab-dng-sdk lensfun libtiff-4; do
    RPATHS+=(-Xlinker -rpath -Xlinker "$(pkg-config --variable=libdir "$dependency")")
done
rawlab_mac_compile_native full-app "$OUT/swiftpm" "$APP/Contents/MacOS/XmpImportTests" -- \
    -O -whole-module-optimization -num-threads "${JOBS:-4}" \
    "$ROOT/RawLabMac/tests/editing/XmpImportTests.swift" \
    "${RPATHS[@]}"
cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>dev.rawlab.xmp-import-tests</string>
<key>CFBundleExecutable</key><string>XmpImportTests</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSBackgroundOnly</key><true/>
</dict></plist>
PLIST
for localization in "$ROOT"/RawLabMac/Resources/*.lproj; do cp -R "$localization" "$APP/Contents/Resources/"; done
cp "$ROOT/Shared/master-recipes.json" "$APP/Contents/Resources/"
for resource in FilmIcons MasterRecipeIcons MasterRecipes; do
    mkdir -p "$APP/Contents/Resources/$resource"
    cp -R "$ROOT/RawLabMac/Resources/$resource/." "$APP/Contents/Resources/$resource/"
done
mkdir -p "$APP/Contents/Resources/LUTs"
for lut in "$ROOT"/lutools/flog-2-new/*.cube; do
    case "$lut" in *FLog2-709*|*to_WDR*) continue ;; esac
    cp "$lut" "$APP/Contents/Resources/LUTs/"
done
codesign --force --sign - "$APP"
export DYLD_LIBRARY_PATH="$RAWLAB_DEPENDENCY_PREFIX/lib:$RAWLAB_LENS_PREFIX/lib"
mkdir -p "$OUT/home"
export CFFIXED_USER_HOME="$OUT/home" HOME="$OUT/home"
"$APP/Contents/MacOS/XmpImportTests"
