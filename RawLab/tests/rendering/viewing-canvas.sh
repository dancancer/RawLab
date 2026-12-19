#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLab/tests/lib/ios-harness.sh"
rawlab_ios_sim_init
DEVICE="${1:?Dedicated simulator UUID}"
OUT="${2:?New output directory}"
mkdir -p "$OUT/ViewingCanvas.app" "$OUT/cpps"
OUT="$(cd "$OUT" && pwd)"
python3 - "$OUT/ViewingCanvas.app" <<'PY'
import pathlib,plistlib,sys
app=pathlib.Path(sys.argv[1]);plistlib.dump({'CFBundleExecutable':'viewing-canvas','CFBundleIdentifier':'com.rawlab.tests.viewing-canvas','CFBundlePackageType':'APPL','CFBundleVersion':'1','MinimumOSVersion':'18.0'},(app/'Info.plist').open('wb'))
PY
for source in base/cpu_executor domain/geometry/photo_geometry domain/geometry/inspection_overlay ffi/inspection_c; do
    xcrun --sdk iphonesimulator clang++ -std=c++17 -O2 \
        -target "$RAWLAB_IOS_SIM_TARGET" -isysroot "$RAWLAB_IOS_SIM_SDK" \
        -I "$ROOT/lutools/include" -I "$ROOT/lutools/src" \
        -c "$ROOT/lutools/src/$source.cpp" -o "$OUT/cpps/$(basename "$source").o"
done
cat > "$OUT/MaskCanvasStubs.swift" <<'SWIFT'
import CoreGraphics
import UIKit

struct MaskCanvasRenderOverlayState: Equatable {
    var isLocalMasksActive: Bool = false
    var isSpotHealActive: Bool = false
}

struct MaskCanvasToolInput {
    let scope: String
    let canAcceptPoint: (_ viewPoint: CGPoint, _ imageRect: CGRect) -> Bool
    let begin: (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void
    let change: (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void
    let end: (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void
    let cancel: () -> Void
}

enum MaskCanvasGeometry {
    static func viewPointToOutputNorm(_ viewPoint: CGPoint, imageRect: CGRect) -> CGPoint? {
        guard imageRect.width > 0, imageRect.height > 0 else { return nil }
        return CGPoint(
            x: (viewPoint.x - imageRect.minX) / imageRect.width,
            y: (viewPoint.y - imageRect.minY) / imageRect.height
        )
    }
}

final class PhotoMaskToolRecognizer: UIGestureRecognizer {
    var canBegin: ((CGPoint) -> Bool)?
    var point: CGPoint = .zero
    func consumePendingBeginPoint() -> CGPoint? { nil }
}

final class MaskOverlayCanvasView: UIView {
    var imageRect: CGRect = .zero
    var renderState: MaskCanvasRenderOverlayState = .init()
}
SWIFT
rawlabnative_flags link "$OUT/swiftpm" iphonesimulator 0 inspection
rawlab_ios_sim_swiftc "${RAWLABNATIVE_SWIFTC_FLAGS[@]}" -DRAWLAB_INSPECTION_NATIVE_ONLY -module-cache-path "$OUT/module-cache" \
    "$ROOT/RawLab/RawLab/UI/Preview/PhotoZoomGeometry.swift" \
    "$OUT/MaskCanvasStubs.swift" \
    "$ROOT/RawLab/RawLab/UI/Preview/ZoomablePhoto.swift" \
    "$ROOT/RawLab/RawLab/UI/Preview/PhotoCanvasView.swift" \
    "$ROOT/RawLab/RawLab/UI/Preview/PhotoCanvasView+Overlays.swift" \
    "$ROOT/RawLab/RawLab/UI/Preview/PhotoScrollView.swift" \
    "$ROOT/RawLab/RawLab/UI/Preview/PhotoScrollView+Detail.swift" \
    "$ROOT/RawLab/RawLab/UI/Preview/InspectionOverlayViews.swift" \
    "$ROOT/RawLab/RawLab/UI/Preview/PhotoHSLTargetInput.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvas.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvasRenderer.swift" \
    "$ROOT/Shared/RawLabAppleUI/HDRCanvasView.swift" \
    "$ROOT/RawLab/tests/rendering/ViewingCanvasTests.swift" \
    "$OUT"/cpps/*.o -lc++ \
    -o "$OUT/ViewingCanvas.app/viewing-canvas"
codesign --force --sign - "$OUT/ViewingCanvas.app" >/dev/null
xcrun simctl spawn "$DEVICE" "$OUT/ViewingCanvas.app/viewing-canvas"
