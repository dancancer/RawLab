#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLab/tests/lib/ios-harness.sh"
rawlab_ios_sim_init
DEVICE="${1:?Pass dedicated task simulator UUID}"
OUT="${2:?Pass new output directory}"
FRAMEWORK="${3:-$ROOT/lutools/build-ios/sony2fuji.xcframework/ios-arm64-simulator/sony2fuji.framework}"
mkdir -p "$OUT/ViewingRenderTests.app/Frameworks" "$OUT/source"
OUT="$(cd "$OUT" && pwd)"
APP="$OUT/ViewingRenderTests.app"
rawlab_ios_prepare_sim_app "$APP" com.rawlab.tests.viewing-render viewing-render "$FRAMEWORK"
python3 - "$ROOT" "$OUT" <<'PY_SOURCES'
import pathlib,shutil,sys,subprocess,json,hashlib
root,out=map(pathlib.Path,sys.argv[1:]);files=[]
for folder in ['RawLab/RawLab/Core','RawLab/RawLab/UI/Preview','Shared']:
 files.extend(p for p in (root/folder).rglob('*.swift') if 'tests' not in p.relative_to(root).parts)
files.extend([root/'RawLab/RawLab/UI/EditorState/EditorToolDraft.swift',root/'RawLab/tests/rendering/ViewingRenderTests.swift',root/'RawLab/tests/rendering/ImageMaskRenderChecks.swift',root/'RawLab/tests/rendering/ObjectSelectTouchChecks.swift',root/'RawLab/tests/rendering/LargeRawOpenChecks.swift',root/'RawLab/RawLab/Support/RawMetadataBridge.mm',root/'RawLab/RawLab/Support/RawMetadataBridge.h',root/'RawLab/RawLab/Support/RawLab-Bridging-Header.h'])
for p in files:
 dest=out/'source'/p.relative_to(root);dest.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(p,dest)
(out/'source-receipt.json').write_text(json.dumps({'head':subprocess.check_output(['git','rev-parse','HEAD'],cwd=root,text=True).strip(),'sourceSHA256':{str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in files},'scope':'preview view, view model and native processor; no touch input'},indent=2)+'\n')
PY_SOURCES
rawlab_ios_compile_metadata_bridge "$OUT/bridge.o" "$OUT/source/RawLab/RawLab/Support/RawMetadataBridge.mm"
xcrun --sdk iphonesimulator clang -dynamiclib -target "$TARGET" -isysroot "$SDK" -install_name @rpath/libfreememory.dylib \
  "$ROOT/RawLab/tests/rendering/free-memory.c" -o "$APP/Frameworks/libfreememory.dylib"
rawlab_ios_core_shared_sources SOURCES "$OUT/source/RawLab/RawLab/Core" "$OUT/source/RawLab/RawLab/UI/Preview" "$OUT/source/Shared"
rawlabnative_flags link "$OUT/swiftpm" iphonesimulator 0 all
rawlab_ios_sim_swiftc "${RAWLABNATIVE_SWIFTC_FLAGS[@]}" -module-cache-path "$OUT/module-cache" -import-objc-header "$ROOT/RawLab/RawLab/Support/RawLab-Bridging-Header.h" -Xcc -I"$ROOT/lutools/include" "${SOURCES[@]}" "$OUT/source/RawLab/RawLab/UI/EditorState/EditorToolDraft.swift" "$OUT/source/RawLab/tests/rendering/ViewingRenderTests.swift" "$OUT/source/RawLab/tests/rendering/ImageMaskRenderChecks.swift" "$OUT/source/RawLab/tests/rendering/ObjectSelectTouchChecks.swift" "$OUT/source/RawLab/tests/rendering/LargeRawOpenChecks.swift" "$OUT/bridge.o" -F "$APP/Frameworks" -framework sony2fuji -L "$APP/Frameworks" -lfreememory -lc++ -Xlinker -rpath -Xlinker @executable_path/Frameworks -o "$APP/viewing-render"
codesign --force --deep --sign - "$APP" >/dev/null
STATUS=0
xcrun simctl spawn "$DEVICE" "$APP/viewing-render" "$OUT" "${RAWLAB_TEST_RAW:-}" "${RAWLAB_TEST_HDR:-}" "$ROOT/lutools/tests/fixtures/bayer-demosaic.dng" || STATUS=$?
python3 - "$OUT" "$DEVICE" "$STATUS" <<'PY_RECEIPT'
import pathlib,json,hashlib,sys
out=pathlib.Path(sys.argv[1]);app=out/'ViewingRenderTests.app'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
(out/'run-receipt.json').write_text(json.dumps({'device':sys.argv[2],'exitCode':int(sys.argv[3]),'appBinarySHA256':sha(app/'viewing-render'),'nativeBinarySHA256':sha(app/'Frameworks/sony2fuji.framework/sony2fuji'),'sources':str(out/'source-receipt.json'),'input':'direct VM calls, viewport callbacks and real native renders; simulator-spawned executable, not installed UI or touch'},indent=2)+'\n')
PY_RECEIPT
exit "$STATUS"
