#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CORE_ONLY="${RAWLAB_CORE_ONLY:-0}"
if [ "$CORE_ONLY" = 1 ] && [ "${RAWLAB_RELEASE:-0}" = 1 ]; then
    echo "RAWLAB_CORE_ONLY=1 builds no app and cannot be combined with RAWLAB_RELEASE=1." >&2; exit 2
fi
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Library/Developer/CommandLineTools}"
source "$ROOT/RawLabMac/scripts/build-env.sh"
PYTHON_EXECUTABLE="$(command -v "${PYTHON:-python3}" || true)"
if [ -n "$PYTHON_EXECUTABLE" ]; then
    case "$PYTHON_EXECUTABLE" in
        /*) ;;
        *) PYTHON_EXECUTABLE="$(cd "$(dirname "$PYTHON_EXECUTABLE")" && pwd -P)/$(basename "$PYTHON_EXECUTABLE")" ;;
    esac
    test -x "$PYTHON_EXECUTABLE" || PYTHON_EXECUTABLE=""
fi
test -n "$PYTHON_EXECUTABLE" || { echo "Python interpreter not found: ${PYTHON:-python3}" >&2; exit 2; }
source "$ROOT/RawLabMac/scripts/release-config.sh"
BUILD="${RAWLAB_BUILD_DIR:-$ROOT/lutools/build-macos}"
APP="${RAWLAB_APP_PATH:-$ROOT/build/RawLab Mac.app}"
if [ "${RAWLAB_RELEASE:-0}" = 1 ]; then
    APP="${RAWLAB_APP_PATH:-$ROOT/build/release-$RAWLAB_RELEASE_VERSION-$RAWLAB_RELEASE_BUILD-$ARCH/RawLab Mac.app}"
    test ! -e "$APP" || { echo "Release app output already exists: $APP" >&2; exit 2; }
fi
SPARKLE_FRAMEWORK=""
if [ "$CORE_ONLY" != 1 ]; then SPARKLE_FRAMEWORK="$(bash "$ROOT/RawLabMac/scripts/prepare-sparkle.sh")"; fi
DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET"
AI_CMAKE_FLAGS=(-DSONY2FUJI_ENABLE_AI_DENOISE=OFF)
AI_LINK_FLAGS=()
if [ "${RAWLAB_DUALDN:-0}" = 1 ]; then
    : "${RAWLAB_ONNXRUNTIME_ROOT:?Set RAWLAB_ONNXRUNTIME_ROOT to ONNX Runtime 1.23.2}"
    if [ "$(cat "$RAWLAB_ONNXRUNTIME_ROOT/VERSION_NUMBER")" != 1.23.2 ]; then
        echo "DualDn currently requires ONNX Runtime 1.23.2." >&2; exit 2
    fi
    case "$ARCH" in
        arm64) ORT_SHA256=d306d2bc768540766c7ed8a1e0ff05d2870c77a934ebeee4a7bafa1b732ef299 ;;
        x86_64) ORT_SHA256=8c9c78de65ea3786f987c0d980e9c1b13a3a5fbc6b3e2965ba05b450e6e4c054 ;;
    esac
    printf '%s  %s\n' "$ORT_SHA256" "$RAWLAB_ONNXRUNTIME_ROOT/lib/libonnxruntime.1.23.2.dylib" | shasum -a 256 -c -
    AI_CMAKE_FLAGS=(-DSONY2FUJI_ENABLE_AI_DENOISE=ON -DONNXRUNTIME_ROOT="$RAWLAB_ONNXRUNTIME_ROOT"
        -DRAWLAB_DUALDN_TEST_PACKAGE="${RAWLAB_DUALDN_MODEL_DIR:-}")
    AI_LINK_FLAGS=("$BUILD/librawlab_dualdn_runtime.a" "$BUILD/librawlab_dualdn_core.a" -L "$RAWLAB_ONNXRUNTIME_ROOT/lib" -lonnxruntime)
fi
RUM_FLAGS=(-swift-version 5)
RUM_LIB=""
if [ "${RAWLAB_RUM_LOCAL:-0}" = 1 ]; then
    if [ "${RAWLAB_RELEASE:-0}" = 1 ] || [ "${CONFIGURATION:-}" = Release ]; then
        echo "RUM local validation builds cannot be release builds." >&2; exit 2
    fi
    APP="$(swift -e 'import Foundation; print(URL(fileURLWithPath: CommandLine.arguments[1]).standardizedFileURL.resolvingSymlinksInPath().path)' "$APP")"
    LOCAL_ROOT="$(cd "$ROOT" && pwd -P)/.cache/tmp"
    case "$APP" in
        "$LOCAL_ROOT/"*) ;;
        *) echo "RUM local app output must stay under .cache/tmp/." >&2; exit 2 ;;
    esac
    RUM_FLAGS+=(-D RAWLAB_RUM_LOCAL)
fi
if [ "$CORE_ONLY" != 1 ] && { [ "${RAWLAB_RUM:-1}" = 1 ] || [ "${RAWLAB_RUM_LOCAL:-0}" = 1 ]; }; then
    RUM_BUILD="$BUILD/rum-sdk"
    bash "$ROOT/scripts/rum/prepare-macos.sh" "$RUM_BUILD"
    RUM_LIB="$RUM_BUILD/AlibabaCloud_RUM_macOS_0.4.4/lib/$ARCH/Release"
    RUM_FLAGS+=(-D RAWLAB_RUM -I "$RUM_BUILD/module" -L "$RUM_LIB" -lalibabacloud_rum)
fi
CHROMA_PREFIX="$RAWLAB_DEPENDENCY_PREFIX"
LENS_PREFIX="$RAWLAB_LENS_PREFIX"
LIBRAW_PYTHON="$(command -v python3 || true)"
if [ -z "$LIBRAW_PYTHON" ]; then LIBRAW_PYTHON="$PYTHON_EXECUTABLE"; fi
libraw_env="$("$LIBRAW_PYTHON" "$ROOT/lutools/cmake/libraw/manifest.py" --shell)"
eval "$libraw_env"
if [ "${RAWLAB_CI_CACHE_HIT:-}" != true ]; then
    if ! pkg-config --exists "libraw_r >= $RAWLAB_LIBRAW_VERSION" 'rawlab-dng-sdk >= 1.7.1' || ! rawlab_libraw_patch_current; then
        RAWLAB_ARCH="$ARCH" bash "$ROOT/RawLabMac/scripts/build-dependencies.sh"
    fi
    if [ ! -f "$CHROMA_PREFIX/lib/pkgconfig/opencv4.pc" ] || ! pkg-config --exact-version=4.12.0 opencv4 ||
        { [ "$ARCH" = arm64 ] && [ ! -f "$CHROMA_PREFIX/share/licenses/opencv4/carotene-LICENSE" ]; }; then
        RAWLAB_ARCH="$ARCH" bash "$ROOT/RawLabMac/scripts/build-chroma-dependency.sh"
    fi
    RAWLAB_ARCH="$ARCH" bash "$ROOT/RawLabMac/scripts/build-wavelet-dependency.sh"
    RAWLAB_ARCH="$ARCH" bash "$ROOT/RawLabMac/scripts/build-tiff-dependency.sh"
fi
RAWLAB_ARCH="$ARCH" MACOSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" PYTHON="$PYTHON_EXECUTABLE" bash "$ROOT/RawLabMac/scripts/build-lens-dependency.sh"
pkg-config --exists "libraw_r >= $RAWLAB_LIBRAW_VERSION" 'rawlab-dng-sdk >= 1.7.1' 'opencv4 = 4.12.0' \
    'wavelib >= 1.0.0' 'lensfun >= 0.3.4' 'libtiff-4 >= 4.7.1'
REQUIRE_EMBEDDED_METAL=OFF
if [ "${RAWLAB_RELEASE:-0}" = 1 ]; then REQUIRE_EMBEDDED_METAL=ON; fi
cmake -S "$ROOT/lutools" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="$ARCH" -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" -DSONY2FUJI_ENABLE_GPU=ON -DSONY2FUJI_ENABLE_CHROMA_DENOISE=ON -DSONY2FUJI_ENABLE_OPENMP=OFF -DSONY2FUJI_ENABLE_LENSFUN=ON -DSONY2FUJI_ENABLE_DNGSDK=ON -DBUILD_SHARED_LIB=OFF -DBUILD_TESTING=ON "-DSONY2FUJI_REQUIRE_EMBEDDED_METAL=$REQUIRE_EMBEDDED_METAL" "-DPython3_EXECUTABLE=$PYTHON_EXECUTABLE" "${AI_CMAKE_FLAGS[@]}"
cmake --build "$BUILD" -j "${JOBS:-$(sysctl -n hw.ncpu)}"
X3F_LINK_FLAGS=()
if grep -qs '^SONY2FUJI_ENABLE_X3F:BOOL=ON$' "$BUILD/CMakeCache.txt"; then
    case "$ARCH" in arm64) X3F_TARGET=aarch64-apple-darwin ;; x86_64) X3F_TARGET=x86_64-apple-darwin ;; esac
    X3F_LINK_FLAGS=("$BUILD/x3f-rust/$X3F_TARGET/release/librawlab_x3f.a" -liconv)
fi
"$BUILD/dng_jxl_tests"
if [ "$CORE_ONLY" = 1 ]; then exit 0; fi
if [ "${RAWLAB_RELEASE:-0}" != 1 ]; then
    test -n "$APP" && test "$APP" != "/"
    rm -rf "$APP"
fi
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/LUTs" "$APP/Contents/Resources/MasterRecipes" "$APP/Contents/Resources/MasterRecipeIcons" "$APP/Contents/Resources/FilmIcons" "$APP/Contents/Frameworks"
mkdir -p "$APP/Contents/Resources/Licenses"
if [ "${#X3F_LINK_FLAGS[@]}" -gt 0 ]; then
    cp "$BUILD/x3f-licenses.txt" "$APP/Contents/Resources/Licenses/X3F-Dependencies.txt"
    cp -R "$BUILD/x3f-rust-licenses" "$APP/Contents/Resources/Licenses/"
fi
cp "$ROOT/LICENSE" "$APP/Contents/Resources/Licenses/RawLab-GPL-3.0.txt"
cp "$ROOT/LICENSE-ALIYUN-RUM-EXCEPTION" "$APP/Contents/Resources/Licenses/RawLab-Aliyun-RUM-Exception.txt"
cp "$ROOT/LICENSE-RAWLAB-ANALOG-EXCEPTION" "$APP/Contents/Resources/Licenses/RawLab-Analog-Exception.txt"
cp "$ROOT/docs/reference/licensing.md" "$APP/Contents/Resources/Licenses/RawLab-Licensing.md"
rm -rf "$APP/Contents/Resources/AI/DualDn" "$APP/Contents/Resources/Licenses/DualDn"
if [ "${RAWLAB_DUALDN:-0}" = 1 ]; then
    mkdir -p "$APP/Contents/Resources/Licenses/DualDn"
    cp "$RAWLAB_ONNXRUNTIME_ROOT/LICENSE" "$APP/Contents/Resources/Licenses/DualDn/ONNX-Runtime-LICENSE"
    cp "$RAWLAB_ONNXRUNTIME_ROOT/ThirdPartyNotices.txt" "$APP/Contents/Resources/Licenses/DualDn/ONNX-Runtime-ThirdPartyNotices.txt"
    if [ -n "${RAWLAB_DUALDN_MODEL_DIR:-}" ]; then
        "$BUILD/dualdn_probe" --validate "$RAWLAB_DUALDN_MODEL_DIR"
        if [ "${RAWLAB_RELEASE:-0}" != 1 ]; then
            mkdir -p "$APP/Contents/Resources/AI/DualDn"
            if grep -q '"rawlab-ai-denoise-v2"' "$RAWLAB_DUALDN_MODEL_DIR/manifest.json"; then
                cp "$RAWLAB_DUALDN_MODEL_DIR/manifest.json" "$APP/Contents/Resources/AI/DualDn/"
                for resource in Ansel-LICENSE.txt DualDn-LICENSE.txt NAFNet-LICENSE.txt; do
                    cp "$RAWLAB_DUALDN_MODEL_DIR/$resource" "$APP/Contents/Resources/AI/DualDn/"
                    cp "$RAWLAB_DUALDN_MODEL_DIR/$resource" "$APP/Contents/Resources/Licenses/DualDn/"
                done
                for resource in ansel_coarse_bayer.onnx ansel_coarse_xtrans.onnx ansel_fine.onnx raw.onnx blind_rgb.onnx; do
                    if [ -f "$RAWLAB_DUALDN_MODEL_DIR/$resource" ]; then
                        cp "$RAWLAB_DUALDN_MODEL_DIR/$resource" "$APP/Contents/Resources/AI/DualDn/"
                    fi
                done
                for resource in ansel_coarse_bayer.mlmodelc ansel_coarse_xtrans.mlmodelc ansel_fine.mlmodelc raw.mlmodelc blind_rgb.mlmodelc; do
                    if [ -d "$RAWLAB_DUALDN_MODEL_DIR/$resource" ]; then
                        cp -R "$RAWLAB_DUALDN_MODEL_DIR/$resource" "$APP/Contents/Resources/AI/DualDn/"
                    fi
                done
                "$BUILD/dualdn_probe" --validate "$APP/Contents/Resources/AI/DualDn"
                cp "$RAWLAB_DUALDN_MODEL_DIR/DualDn-LICENSE.txt" "$APP/Contents/Resources/Licenses/DualDn/LICENSE"
            else
                for resource in manifest.json raw.onnx isp.onnx rgb.onnx DualDn-LICENSE.txt; do
                    cp "$RAWLAB_DUALDN_MODEL_DIR/$resource" "$APP/Contents/Resources/AI/DualDn/"
                done
                for resource in blind_rgb.onnx Restormer-LICENSE.txt; do
                    if [ -f "$RAWLAB_DUALDN_MODEL_DIR/$resource" ]; then
                        cp "$RAWLAB_DUALDN_MODEL_DIR/$resource" "$APP/Contents/Resources/AI/DualDn/"
                    fi
                done
                for resource in raw.mlmodelc rgb.mlmodelc blind_rgb.mlmodelc; do
                    if [ -d "$RAWLAB_DUALDN_MODEL_DIR/$resource" ]; then
                        cp -R "$RAWLAB_DUALDN_MODEL_DIR/$resource" "$APP/Contents/Resources/AI/DualDn/"
                    fi
                done
                "$BUILD/dualdn_probe" --validate "$APP/Contents/Resources/AI/DualDn"
                cp "$RAWLAB_DUALDN_MODEL_DIR/DualDn-LICENSE.txt" "$APP/Contents/Resources/Licenses/DualDn/LICENSE"
                if [ -f "$RAWLAB_DUALDN_MODEL_DIR/Restormer-LICENSE.txt" ]; then
                    cp "$RAWLAB_DUALDN_MODEL_DIR/Restormer-LICENSE.txt" "$APP/Contents/Resources/Licenses/DualDn/"
                fi
            fi
        fi
    fi
fi
cp "$ROOT/lutools/third_party/Adobe-DNG-SDK-LICENSE.txt" "$APP/Contents/Resources/Licenses/"
cp "$ROOT/lutools/third_party/nlohmann/LICENSE.MIT" "$APP/Contents/Resources/Licenses/nlohmann-JSON-MIT.txt"
cp -R "$ROOT/RawLabMac/Resources/Licenses/." "$APP/Contents/Resources/Licenses/"
cp "$ROOT/RawLabMac/Resources/ThirdPartyNotices.md" "$APP/Contents/Resources/Licenses/"
mkdir -p "$APP/Contents/Resources/Licenses/nikon-he"
cp "$ROOT/lutools/third_party/nikon_he/README.md" "$ROOT/lutools/third_party/nikon_he/LICENSE.LGPL-2.1" "$APP/Contents/Resources/Licenses/nikon-he/"
mkdir -p "$APP/Contents/Resources/Lensfun" "$APP/Contents/Resources/Licenses/Lensfun"
cp -R "$ROOT/lutools/third_party/lensfun/version_1/." "$APP/Contents/Resources/Lensfun/"
cp "$ROOT/lutools/third_party/lensfun/"*.txt "$ROOT/lutools/third_party/lensfun/"*.md "$APP/Contents/Resources/Licenses/Lensfun/"
cp -R "$LENS_PREFIX/licenses/lensfun/." "$APP/Contents/Resources/Licenses/Lensfun/"
OPENCV_PREFIX="$(pkg-config --variable=prefix opencv4)"
mkdir -p "$APP/Contents/Resources/Licenses/OpenCV"
cp -R "$OPENCV_PREFIX/share/licenses/opencv4/." "$APP/Contents/Resources/Licenses/OpenCV/"
rm -f "$APP/Contents/Resources/Licenses/OpenCV/ade-LICENSE" "$APP/Contents/Resources/Licenses/OpenCV/flatbuffers-LICENSE.txt"
cp "$CHROMA_PREFIX/share/licenses/wavelib/COPYRIGHT" "$APP/Contents/Resources/Licenses/wavelib-COPYRIGHT"
cp "$CHROMA_PREFIX/share/licenses/libtiff/LICENSE.md" "$APP/Contents/Resources/Licenses/libtiff-LICENSE.md"
mkdir -p "$APP/Contents/Resources/Licenses/dng-sdk"
cp "$CHROMA_PREFIX/share/licenses/rawlab-dng-sdk/"*.txt "$APP/Contents/Resources/Licenses/dng-sdk/"
cp -R "$BUILD/licenses/libultrahdr" "$APP/Contents/Resources/Licenses/"
cp -R "$BUILD/licenses/libjpeg-turbo" "$APP/Contents/Resources/Licenses/"
cp -R "$BUILD/licenses/libspng" "$APP/Contents/Resources/Licenses/"
mkdir -p "$APP/Contents/Resources/Licenses/pugixml"
cp "$ROOT/lutools/third_party/pugixml/LICENSE.md" "$APP/Contents/Resources/Licenses/pugixml/LICENSE.md"
SDK="$(rawlab_mac_sdk_path)"
RAW_LIB="$(pkg-config --variable=libdir libraw_r)"
_HAS_SWIFTPM_HELPER=0
if [ -f "$ROOT/scripts/ci/swiftpm-rawlabkit.sh" ]; then
    source "$ROOT/scripts/ci/swiftpm-rawlabkit.sh"
    _HAS_SWIFTPM_HELPER=1
    SWIFTPM_SCRATCH="$(_rawlab_swiftpm_scratch_dir "$BUILD/swiftpm" macos "$ARCH" "$SDK" "$DEPLOYMENT_TARGET" "${RAWLAB_RUM_LOCAL:-0}")"
else
    SWIFTPM_SCRATCH="$BUILD/swiftpm"
fi
mkdir -p "$SWIFTPM_SCRATCH"
SWIFTPM_FLAGS=(--package-path "$ROOT" --scratch-path "$SWIFTPM_SCRATCH" -c release --arch "$ARCH"
    -Xswiftc -sdk -Xswiftc "$SDK" -Xswiftc -target -Xswiftc "$ARCH-apple-macosx$DEPLOYMENT_TARGET"
    -Xswiftc -DRAWLAB_BUNDLED_APP
    -Xswiftc -file-prefix-map -Xswiftc "$ROOT=/rawlab"
    -Xswiftc -debug-prefix-map -Xswiftc "$ROOT=/rawlab"
    -Xswiftc -file-prefix-map -Xswiftc "$SWIFTPM_SCRATCH=/rawlab-build/swiftpm"
    -Xswiftc -debug-prefix-map -Xswiftc "$SWIFTPM_SCRATCH=/rawlab-build/swiftpm"
    -Xcc "-ffile-prefix-map=$ROOT=/rawlab")
if [ "${RAWLAB_RUM_LOCAL:-0}" = 1 ]; then
    SWIFTPM_FLAGS+=(-Xswiftc -DRAWLAB_RUM_LOCAL)
fi
SWIFTPM_BIN=""
if [ "$_HAS_SWIFTPM_HELPER" = 1 ] && [ "${RAWLAB_RUM_LOCAL:-0}" = 0 ] && { [ "${RAWLAB_SWIFTPM_PREBUILT:-0}" = 1 ] || [ "${RAWLAB_SWIFTPM_PREBUILT_MACOS:-0}" = 1 ]; } && [ -s "$SWIFTPM_SCRATCH/.rawlab-bin-path" ]; then
    _cached_bin="$(cat "$SWIFTPM_SCRATCH/.rawlab-bin-path")"
    _prebuilt_ok=1
    if [ -d "$_cached_bin" ]; then
        for spm_target in RawLabKit RawLabNativeTypes RawLabInspectionNative RawLabNative; do
            if ! _rawlab_swiftpm_has_module "$_cached_bin" "$spm_target" || [ ! -f "$_cached_bin/lib$spm_target.a" ]; then
                _prebuilt_ok=0
                break
            fi
        done
    else
        _prebuilt_ok=0
    fi
    if [ "$_prebuilt_ok" = 1 ]; then
        SWIFTPM_BIN="$_cached_bin"
    fi
fi
if [ -z "$SWIFTPM_BIN" ]; then
    if [ "$_HAS_SWIFTPM_HELPER" = 1 ]; then
        _swiftpm_lock_dir="$SWIFTPM_SCRATCH.lock"
        (
            lock_owned=0
            reclaim_owned=0
            lock_token=""
            cleanup_lock() {
                [ "$reclaim_owned" -eq 1 ] && rmdir "$_swiftpm_lock_dir.reclaim" 2>/dev/null || true
                [ "$lock_owned" -eq 1 ] && _rawlab_swiftpm_release_lock "$_swiftpm_lock_dir" "$lock_token"
            }
            trap 'cleanup_lock' EXIT
            trap 'cleanup_lock; exit 130' INT
            trap 'cleanup_lock; exit 143' TERM
            _rawlab_swiftpm_acquire_lock "$_swiftpm_lock_dir"
            SDKROOT="$SDK" swift build "${SWIFTPM_FLAGS[@]}"
            _built_bin="$(SDKROOT="$SDK" swift build "${SWIFTPM_FLAGS[@]}" --show-bin-path)"
            for spm_target in RawLabKit RawLabNativeTypes RawLabInspectionNative RawLabNative; do
                if ! _rawlab_swiftpm_has_module "$_built_bin" "$spm_target"; then
                    SDKROOT="$SDK" swift build "${SWIFTPM_FLAGS[@]}" --target "$spm_target"
                fi
                if ! _rawlab_swiftpm_has_module "$_built_bin" "$spm_target"; then
                    echo "error: $spm_target.swiftmodule not found under $_built_bin" >&2
                    exit 1
                fi
                test -f "$_built_bin/lib$spm_target.a" || {
                    echo "error: lib$spm_target.a not found under $_built_bin" >&2
                    exit 1
                }
            done
            _rawlab_swiftpm_write_bin_path "$SWIFTPM_SCRATCH" "$_built_bin"
        )
        SWIFTPM_BIN="$(cat "$SWIFTPM_SCRATCH/.rawlab-bin-path")"
    else
        SDKROOT="$SDK" swift build "${SWIFTPM_FLAGS[@]}"
        SWIFTPM_BIN="$(SDKROOT="$SDK" swift build "${SWIFTPM_FLAGS[@]}" --show-bin-path)"
        for spm_target in RawLabKit RawLabNativeTypes RawLabInspectionNative RawLabNative; do
            if [ ! -e "$SWIFTPM_BIN/$spm_target.swiftmodule" ] && [ ! -e "$SWIFTPM_BIN/Modules/$spm_target.swiftmodule" ]; then
                SDKROOT="$SDK" swift build "${SWIFTPM_FLAGS[@]}" --target "$spm_target"
            fi
            if [ ! -e "$SWIFTPM_BIN/$spm_target.swiftmodule" ] && [ ! -e "$SWIFTPM_BIN/Modules/$spm_target.swiftmodule" ]; then
                echo "error: $spm_target.swiftmodule not found under $SWIFTPM_BIN" >&2
                exit 1
            fi
            test -f "$SWIFTPM_BIN/lib$spm_target.a" || {
                echo "error: lib$spm_target.a not found under $SWIFTPM_BIN" >&2
                exit 1
            }
        done
    fi
fi
SWIFTPM_INCLUDE_FLAGS=(-I "$SWIFTPM_BIN")
if [ -d "$SWIFTPM_BIN/Modules" ]; then
    SWIFTPM_INCLUDE_FLAGS+=(-I "$SWIFTPM_BIN/Modules")
fi
SWIFTPM_INCLUDE_FLAGS+=(-Xcc "-fmodule-map-file=$ROOT/lutools/include/sony2fuji/ffi/module.modulemap")
APP_SOURCES=()
while IFS= read -r -d '' source; do APP_SOURCES+=("$source"); done < <(find "$ROOT/RawLabMac/Sources" -name '*.swift' -print0)
swiftc -O -whole-module-optimization -num-threads "${JOBS:-$(sysctl -n hw.ncpu)}" \
    -sdk "$SDK" -target "$ARCH-apple-macosx$DEPLOYMENT_TARGET" \
    -file-prefix-map "$ROOT=/rawlab" -debug-prefix-map "$ROOT=/rawlab" \
    -Xcc "-ffile-prefix-map=$ROOT=/rawlab" \
    "${SWIFTPM_INCLUDE_FLAGS[@]}" \
    "${RUM_FLAGS[@]}" \
    -F "$(dirname "$SPARKLE_FRAMEWORK")" -framework Sparkle \
    -import-objc-header "$ROOT/lutools/include/sony2fuji/ffi/sony2fuji_hdr.h" \
    "${APP_SOURCES[@]}" "$ROOT"/Shared/RawLabAppleUI/*.swift \
    "$SWIFTPM_BIN/libRawLabNative.a" "$SWIFTPM_BIN/libRawLabInspectionNative.a" "$SWIFTPM_BIN/libRawLabNativeTypes.a" "$SWIFTPM_BIN/libRawLabKit.a" "$BUILD/libsony2fuji_core.a" "$BUILD/librawlab_cpu_executor.a" "$BUILD/highway/libhwy.a" ${AI_LINK_FLAGS[@]+"${AI_LINK_FLAGS[@]}"} ${X3F_LINK_FLAGS[@]+"${X3F_LINK_FLAGS[@]}"} \
    "$BUILD/hdr-codec/lib/libuhdr.a" "$BUILD/raw-jpeg/install/lib/libjpeg.a" \
    $(pkg-config --libs libraw_r rawlab-dng-sdk opencv4 wavelib lensfun libtiff-4) -lc++ -lz -framework SwiftUI -framework AppKit -framework ImageIO -framework CoreImage -framework Metal -framework MetalKit -framework CoreML -framework CoreVideo -framework Vision -framework Security \
    -Xlinker -rpath -Xlinker @executable_path/../Frameworks \
    -o "$APP/Contents/MacOS/RawLabMac"
cp "$ROOT/RawLabMac/Info.plist" "$APP/Contents/Info.plist"
if [ "${RAWLAB_RELEASE:-0}" = 1 ]; then
    "$PYTHON_EXECUTABLE" "$ROOT/scripts/release/macos_config.py" configure "$APP/Contents/Info.plist" "$ARCH"
fi
HDR_CANVAS_METAL_FLAGS=()
if [ "$REQUIRE_EMBEDDED_METAL" = ON ]; then HDR_CANVAS_METAL_FLAGS=(--require); fi
"$PYTHON_EXECUTABLE" "$ROOT/lutools/cmake/generate_metal_libraries.py" \
    --swift-metal-source "$ROOT/Shared/RawLabAppleUI/HDRCanvas.swift" \
    --output-metallib "$APP/Contents/Resources/HDRCanvas.metallib" \
    --sdk macosx --deployment-target "$DEPLOYMENT_TARGET" ${HDR_CANVAS_METAL_FLAGS[@]+"${HDR_CANVAS_METAL_FLAGS[@]}"}
ditto "$SPARKLE_FRAMEWORK" "$APP/Contents/Frameworks/Sparkle.framework"
# 去掉 Sparkle.framework 内仅编译时使用的头文件与 modulemap，签名前清理并由 sign-bundle.sh 重签。
rm -rf "$APP/Contents/Frameworks/Sparkle.framework/Headers" \
    "$APP/Contents/Frameworks/Sparkle.framework/PrivateHeaders" \
    "$APP/Contents/Frameworks/Sparkle.framework/Modules" \
    "$APP/Contents/Frameworks/Sparkle.framework/Versions/"*/Headers \
    "$APP/Contents/Frameworks/Sparkle.framework/Versions/"*/PrivateHeaders \
    "$APP/Contents/Frameworks/Sparkle.framework/Versions/"*/Modules
cp "$(dirname "$(dirname "$(dirname "$SPARKLE_FRAMEWORK")")")/LICENSE" "$APP/Contents/Resources/Licenses/Sparkle-LICENSE.txt"
cp "$ROOT/Shared/master-recipes.json" "$APP/Contents/Resources/master-recipes.json"
for localization in "$ROOT"/RawLabMac/Resources/*.lproj; do
    cp -R "$localization" "$APP/Contents/Resources/"
done
if [ "${RAWLAB_RUM_LOCAL:-0}" = 1 ]; then
    /usr/libexec/PlistBuddy -c 'Set :CFBundleIdentifier com.rawlab.mac.rumlocal' "$APP/Contents/Info.plist"
    /usr/libexec/PlistBuddy -c 'Add :RawLabRUMLocal bool true' "$APP/Contents/Info.plist"
fi
bash "$ROOT/RawLabMac/scripts/build-icon.sh" "$APP/Contents/Resources/AppIcon.icns"
/usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion $DEPLOYMENT_TARGET" "$APP/Contents/Info.plist"
"$PYTHON_EXECUTABLE" "$ROOT/scripts/assets/prepare.py" --group luts
for lut in "$ROOT"/lutools/flog-2-new/*.cube; do
    case "$lut" in *FLog2-709*|*to_WDR*) continue ;; esac
    cp "$lut" "$APP/Contents/Resources/LUTs/"
done
cp "$ROOT"/Shared/BundledLooks/*.cube "$APP/Contents/Resources/LUTs/"
mkdir -p "$APP/Contents/Resources/BundledLooks/HDR"
cp "$ROOT"/Shared/BundledLooks/HDR/* "$APP/Contents/Resources/BundledLooks/HDR/"
cp "$ROOT/Shared/BundledLooks/catalog.json" "$APP/Contents/Resources/bundled-looks.json"
cp "$ROOT/Shared/ai-models/catalog.json" "$APP/Contents/Resources/ai-model-catalog.json"
rm -rf "$APP/Contents/Resources/AnalogAssets"
mkdir -p "$APP/Contents/Resources/AnalogAssets"
cp "$ROOT/Shared/AnalogAssets/film_pack_v4.rfilm" \
   "$ROOT/Shared/AnalogAssets/diffusion_catalog.roptics" \
   "$APP/Contents/Resources/AnalogAssets/"
cp "$ROOT"/Shared/BundledLooks/Artwork/*.png "$APP/Contents/Resources/FilmIcons/"
cp "$ROOT/Shared/BundledLooks/NOTICE.md" "$APP/Contents/Resources/Licenses/Bundled-Looks.md"
if [ -d "$ROOT/RawLabMac/Resources/MasterRecipes" ]; then
    cp -R "$ROOT/RawLabMac/Resources/MasterRecipes/." "$APP/Contents/Resources/MasterRecipes/"
fi
cp "$ROOT"/RawLabMac/Resources/MasterRecipeIcons/*.png "$APP/Contents/Resources/MasterRecipeIcons/"
for artwork in "$ROOT"/RawLabMac/Resources/FilmIcons/*; do
    case "$artwork" in
        *.png|*.jpg|*.jpeg) cp "$artwork" "$APP/Contents/Resources/FilmIcons/" ;;
    esac
done
FILM_ICONS="$APP/Contents/Resources/FilmIcons"
mkdir -p "$FILM_ICONS/Thumbnails"
for artwork in "$FILM_ICONS/"*.png; do
    name="$(basename "$artwork" .png)"
    for scale in 1 2; do
        sips --resampleHeightWidthMax "$((46 * scale))" "$artwork" \
            --out "$FILM_ICONS/Thumbnails/$name@${scale}x.png" >/dev/null
    done
done

rm -f "$APP/Contents/Frameworks/"*.dylib
embed_dependency() {
    local binary="$1"
    local dependency source name rpath
    while IFS= read -r dependency; do
        case "$dependency" in
            /System/*|/usr/lib/*) continue ;;
            @rpath/Sparkle.framework/*) continue ;;
            @rpath/*)
                source="$RAW_LIB/${dependency#@rpath/}"
                if [ ! -f "$source" ]; then source="$OPENCV_PREFIX/lib/${dependency#@rpath/}"; fi
                if [ ! -f "$source" ]; then source="$LENS_PREFIX/lib/${dependency#@rpath/}"; fi
                if [ ! -f "$source" ] && [ "${RAWLAB_DUALDN:-0}" = 1 ]; then source="$RAWLAB_ONNXRUNTIME_ROOT/lib/${dependency#@rpath/}"; fi
                if [ ! -f "$source" ] && [ -n "$RUM_LIB" ]; then source="$RUM_LIB/${dependency#@rpath/}"; fi
                ;;
            @loader_path/*)
                if [ -z "$RUM_LIB" ]; then echo "Unexpected loader-relative dependency" >&2; exit 1; fi
                source="$RUM_LIB/${dependency#@loader_path/}"
                ;;
            /*) source="$dependency" ;;
            *) echo "Unsupported dependency path: $dependency" >&2; exit 1 ;;
        esac
        name="$(basename "$dependency")"
        if [ ! -f "$APP/Contents/Frameworks/$name" ]; then
            cp "$source" "$APP/Contents/Frameworks/$name"
            chmod u+w "$APP/Contents/Frameworks/$name"
            install_name_tool -id "@rpath/$name" "$APP/Contents/Frameworks/$name"
            embed_dependency "$APP/Contents/Frameworks/$name"
        fi
        install_name_tool -change "$dependency" "@rpath/$name" "$binary"
    done < <(otool -L "$binary" | awk 'NR>1 {print $1}')
    while IFS= read -r rpath; do
        case "$rpath" in
            /System/*|/usr/lib/*) ;;
            /*) install_name_tool -delete_rpath "$rpath" "$binary" ;;
        esac
    done < <(otool -l "$binary" | awk '
        $1 == "cmd" && $2 == "LC_RPATH" { rpath = 1; next }
        rpath && $1 == "path" {
            sub(/^[[:space:]]*path /, ""); sub(/ \(offset [0-9]+\)$/, ""); print; rpath = 0
        }')
}
embed_dependency "$APP/Contents/MacOS/RawLabMac"
# 仅移除 STABS/DWARF 调试符号中的编译机 .o/.a 路径，保留函数符号表以便崩溃栈符号化。
strip -S "$APP/Contents/MacOS/RawLabMac"
# 随应用包分发同一次编译的命令行程序：去符号、复用包内动态库、补齐相对查找路径，不留编译机路径。
test -x "$BUILD/sony2fuji" || { echo "CLI executable not found: $BUILD/sony2fuji" >&2; exit 2; }
cp "$BUILD/sony2fuji" "$APP/Contents/MacOS/sony2fuji"
chmod u+w "$APP/Contents/MacOS/sony2fuji"
strip "$APP/Contents/MacOS/sony2fuji"
embed_dependency "$APP/Contents/MacOS/sony2fuji"
if ! otool -l "$APP/Contents/MacOS/sony2fuji" | awk '
    $1 == "cmd" && $2 == "LC_RPATH" { rpath = 1; next }
    rpath && $1 == "path" {
        sub(/^[[:space:]]*path /, ""); sub(/ \(offset [0-9]+\)$/, "");
        if ($0 == "@executable_path/../Frameworks") found = 1
        rpath = 0
    }
    END { exit(found ? 0 : 1) }'; then
    install_name_tool -add_rpath @executable_path/../Frameworks "$APP/Contents/MacOS/sony2fuji"
fi
bash "$ROOT/RawLabMac/scripts/sign-bundle.sh" "$APP"
RAWLAB_RUM_EXPECTED="$([ -n "$RUM_LIB" ] && echo 1 || echo 0)" \
    RAWLAB_ARCH="$ARCH" \
    MACOSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" bash "$ROOT/RawLabMac/tests/updates/bundle.sh" "$APP"
if [ "${RAWLAB_RELEASE:-0}" = 1 ]; then
    if [ -e "$APP/Contents/Resources/AI/DualDn" ]; then
        echo "Release app must not contain bundled AI models: $APP/Contents/Resources/AI/DualDn" >&2; exit 2
    fi
    test -f "$APP/Contents/Resources/ai-model-catalog.json" || {
        echo "Release app is missing ai-model-catalog.json: $APP" >&2; exit 2
    }
    RELEASE_ZIP="${RAWLAB_RELEASE_ZIP:-$(dirname "$APP")/RawLab-Mac-$RAWLAB_RELEASE_VERSION-$ARCH.zip}"
    test ! -e "$RELEASE_ZIP" || { echo "Release archive already exists: $RELEASE_ZIP" >&2; exit 2; }
    ditto -c -k --keepParent "$APP" "$RELEASE_ZIP"
    shasum -a 256 "$RELEASE_ZIP"
fi
echo "$APP"
