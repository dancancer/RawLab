#!/bin/bash
set -euo pipefail
case "${1:-}" in
    ''|--models-only) ;;
    *) echo "Usage: $0 [--models-only]" >&2; exit 2 ;;
esac
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_make_temp_dir OUT rawlab-presentation
rawlab_mac_compile_native render-engine "$OUT/swiftpm" "$OUT/presentation" -- \
    -O "$ROOT/RawLabMac/Sources/Library/FileLibrary.swift" \
    "$ROOT/RawLabMac/Sources/Presentation/MacPhotoViewport.swift" \
    "$ROOT/RawLabMac/Sources/Library/FilmArtwork.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/AdjustmentPanelLayout.swift" \
    "$ROOT/RawLabMac/tests/ui/PresentationTests.swift"
"$OUT/presentation" "${RAWLAB_FILM_ASSETS:-$ROOT/RawLabMac/Resources/FilmIcons}"

bash "$ROOT/RawLabMac/tests/ui/mac-viewing.sh"

rawlab_mac_make_temp_dir DARKROOM_OUT rawlab-darkroom-layout
DARKROOM_APP="$DARKROOM_OUT/AnalogDarkroomLayoutTests.app"
mkdir -p "$DARKROOM_APP/Contents/MacOS" "$DARKROOM_APP/Contents/Resources"
rawlab_mac_compile_native full-app "$DARKROOM_OUT/swiftpm" "$DARKROOM_APP/Contents/MacOS/AnalogDarkroomLayoutTests" -- \
    -O -parse-as-library \
    "$ROOT/RawLabMac/tests/ui/AnalogDarkroomLayoutTests.swift" \
    -Xlinker -rpath -Xlinker "$(pkg-config --variable=libdir opencv4)"
cat > "$DARKROOM_APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>dev.rawlab.analog-darkroom-layout-tests</string>
<key>CFBundleExecutable</key><string>AnalogDarkroomLayoutTests</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSBackgroundOnly</key><true/>
</dict></plist>
PLIST
for localization in "$ROOT"/RawLabMac/Resources/*.lproj; do
    cp -R "$localization" "$DARKROOM_APP/Contents/Resources/"
done
"$DARKROOM_APP/Contents/MacOS/AnalogDarkroomLayoutTests"

if [[ "${1:-}" != --models-only ]]; then
    bash "$ROOT/RawLabMac/tests/ui/mac-canvas-input.sh"
fi
