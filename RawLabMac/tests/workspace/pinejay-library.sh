#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_native_env
rawlab_mac_make_temp_dir OUT rawlab-mac-pinejay
APP="$OUT/PinejayLibraryTests.app"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
for lproj in "$ROOT"/RawLabMac/Resources/*.lproj; do
    ln -s "$lproj" "$APP/Contents/Resources/$(basename "$lproj")"
done
cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>dev.rawlab.pinejay-library-tests</string>
<key>CFBundleExecutable</key><string>test</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSBackgroundOnly</key><true/>
</dict></plist>
PLIST

rawlab_mac_compile_native editor-model "$OUT/swiftpm" "$APP/Contents/MacOS/test" -- \
    -parse-as-library \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayFingerprint.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayOpenLink.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayImport.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayImportState.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayConnectionStore.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejaySyncModels.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejaySyncStore.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayClient.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayClient+Edits.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayClient+Renders.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayClient+Albums.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayClient+Reference.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayOriginalCache.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayThumbnailCache.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejaySyncCoordinator.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRenderJob.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRenderUploader.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayExifTimeWriter.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayBatchJobRunner.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayAlbumExportModels.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayAlbumExportController.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayAlbumExportController+Execution.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRedoOldModels.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRedoOldController.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRedoOldController+Trial.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRedoOldController+BatchAndUndo.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRedoOldController+Undo.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayReferenceBorrow.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayReferenceController.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+DownloadReveal.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+Folders.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+OpenAndSync.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+Renders.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+Todo.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+AutoRecipe.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+Reference.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+AlbumExport.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayLibraryController+RedoOld.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayBurstZoom.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayAutoRecipe.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejaySidebarView.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayFolderTreeView.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayPhotoGridView.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayTodoViews.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayDownloadIndicators.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayReferencePopover.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayBorrowAdjustmentsView.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayAlbumExportView.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRedoOldTrialView.swift" \
    "$ROOT/RawLabMac/Sources/Pinejay/PinejayRedoOldView.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/AdjustmentRow.swift" \
    "$ROOT/RawLabMac/Sources/Controls/DenoiseControls.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/AdjustmentTransferPresentation.swift" \
    "$ROOT/RawLabMac/Sources/Presentation/MacPhotoViewport.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/WorkspacePillLabel.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayLibraryTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejaySyncTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejaySyncFixTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayReviewFixTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayFakeServer.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayRenderTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayTodoTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayOpenTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayImportTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayAutoRecipeTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejaySidebarLayoutTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayFolderTreeTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayBurstZoomTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayReferenceTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayAlbumExportTests.swift" \
    "$ROOT/RawLabMac/tests/workspace/PinejayRedoOldTests.swift" \
    -Xlinker -rpath -Xlinker "$(pkg-config --variable=libdir opencv4)"

# 用 Python hashlib.blake2b(digest_size=16) 算出与松鸦 server/pinejay/content.py 相同的基准指纹供 Swift 逐字节核对
eval "$(python3 - <<'PY'
import hashlib

def fp(data: bytes) -> str:
    seg = 64 * 1024
    h = hashlib.blake2b(digest_size=16)
    h.update(f"{len(data)}:".encode())
    if len(data) <= 4 * seg:
        h.update(data)
    else:
        for off in (0, (len(data) - seg) // 2, len(data) - seg):
            h.update(data[off:off + seg])
    return h.hexdigest()

small = bytes((i * 17 + 5) & 0xff for i in range(1024))
large = bytes((i * 13 + 7) & 0xff for i in range(600_000))
print(f"export PINEJAY_EXPECTED_SMALL_FP='{fp(small)}'")
print(f"export PINEJAY_EXPECTED_LARGE_FP='{fp(large)}'")
PY
)"

(cd "$ROOT" && "$APP/Contents/MacOS/test")
