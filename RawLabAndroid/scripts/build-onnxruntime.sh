#!/usr/bin/env bash
# 从官方源码编译选择主体用的 ONNX Runtime：WebGPU，仅 arm64，约 15 分钟，临时占用约 4 GB。
# 用法：bash scripts/build-onnxruntime.sh，完成后按提示把目录传给 Gradle。
# 需要 cmake 3.28+、ninja、python3.10+ 和 ANDROID_HOME。
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/onnxruntime.properties"
NDK="${ANDROID_HOME:?Set ANDROID_HOME to your Android SDK}/ndk/27.2.12479018"
COMMON_GIT="$(git -C "$HERE" rev-parse --path-format=absolute --git-common-dir)"
CACHE="$(dirname "$COMMON_GIT")/.cache"
DEST="${1:-$CACHE/shared/onnxruntime-android/$ORT_ANDROID_VERSION}"
case "$(uname -s)" in
  Darwin) TOOLS="$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin" ;;
  Linux) TOOLS="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin" ;;
  *) printf 'Build ONNX Runtime from macOS or Linux.\n' >&2; exit 1 ;;
esac
sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | awk '{print $1}'; }
finish() {
  printf 'PASS: %s\nBuild the app with: ./gradlew -PrawlabOnnxRuntime=%s :app:assembleDebug\n' "$1" "$DEST"
}
LIBRARY="$DEST/jniLibs/arm64-v8a/libonnxruntime.so"
if [[ -f "$LIBRARY" && "$(sha256 "$LIBRARY")" == "$ORT_ANDROID_SHA256" ]]; then
  finish "reusing $LIBRARY"
  exit 0
fi
if [[ -e "$DEST" && ! -f "$LIBRARY" ]]; then
  printf '%s exists and is not an earlier build; not replacing it.\n' "$DEST" >&2
  exit 1
fi

mkdir -p "$CACHE/tmp"
WORK="$(cd "$(mktemp -d "$CACHE/tmp/onnxruntime-android.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT
git init -q "$WORK/src"
git -C "$WORK/src" fetch -q --depth 1 https://github.com/microsoft/onnxruntime.git "$ORT_ANDROID_COMMIT"
git -C "$WORK/src" -c advice.detachedHead=false checkout -q FETCH_HEAD
git -C "$WORK/src" submodule -q update --init --depth 1 cmake/external/onnx

# 源码路径会进报错信息：换成固定前缀，产物才不含本机目录，在哪里编译都一样。
export CFLAGS="-ffile-prefix-map=$WORK=ort" CXXFLAGS="-ffile-prefix-map=$WORK=ort" SOURCE_DATE_EPOCH=0
# KleidiAI 和 ai.onnx.ml 算子只用于处理器推理，这里只用显卡，不编入。
python3 "$WORK/src/tools/ci_build/build.py" --build_dir "$WORK/out" --config MinSizeRel --parallel \
  --cmake_generator Ninja --cmake_path "$(command -v cmake)" --ctest_path "$(command -v ctest)" \
  --android --android_sdk_path "$ANDROID_HOME" --android_ndk_path "$NDK" --android_abi arm64-v8a --android_api 26 \
  --skip_submodule_sync --build_shared_lib --use_webgpu --skip_tests --disable_rtti --disable_ml_ops --no_kleidiai --no_telemetry \
  --cmake_extra_defines onnxruntime_BUILD_UNIT_TESTS=OFF ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON

STAGE="$WORK/stage"
OUT="$WORK/out/MinSizeRel"
DEPS="$OUT/_deps"
mkdir -p "$STAGE/include" "$STAGE/jniLibs/arm64-v8a" "$STAGE/licenses"
BUILT="$STAGE/jniLibs/arm64-v8a/libonnxruntime.so"
"$TOOLS/llvm-strip" --strip-unneeded -o "$BUILT" "$OUT/libonnxruntime.so"
"$TOOLS/llvm-readelf" -lW "$BUILT" | awk '$1 == "LOAD" { count++; if ($NF != "0x4000") bad=1 } END { exit (bad || !count) }' ||
  { printf 'libonnxruntime.so is not 16 KB aligned.\n' >&2; exit 2; }
if grep -aq "$WORK" "$BUILT"; then printf 'libonnxruntime.so contains local paths.\n' >&2; exit 2; fi
cp "$WORK"/src/include/onnxruntime/core/session/onnxruntime_*.{h,inc} "$STAGE/include/"
cp "$WORK/src/LICENSE" "$STAGE/licenses/ONNX-Runtime-LICENSE.txt"
cp "$WORK/src/ThirdPartyNotices.txt" "$STAGE/licenses/ONNX-Runtime-ThirdPartyNotices.txt"
# ONNX Runtime 的声明不含 Dawn 自带的依赖，单独补上。
cp "$DEPS/dawn-src/LICENSE" "$STAGE/licenses/Dawn-LICENSE.txt"
cp "$DEPS/dawn-src/third_party/vulkan-headers/src/LICENSE.md" "$STAGE/licenses/Vulkan-Headers-LICENSE.md"
cp "$DEPS/dawn-src/third_party/vulkan-headers/src/LICENSES/Apache-2.0.txt" "$STAGE/licenses/Vulkan-Headers-Apache-2.0.txt"
cp "$DEPS/dawn-src/third_party/spirv-headers/src/LICENSE" "$STAGE/licenses/SPIRV-Headers-LICENSE.txt"
cp "$DEPS/protobuf-src/third_party/utf8_range/LICENSE" "$STAGE/licenses/utf8_range-LICENSE.txt"
ACTUAL="$(sha256 "$BUILT")"
rm -rf "$DEST"
mkdir -p "$(dirname "$DEST")"
mv "$STAGE" "$DEST"
if [[ "$ACTUAL" != "$ORT_ANDROID_SHA256" ]]; then
  printf 'Built %s\nSHA-256 %s differs from ORT_ANDROID_SHA256 in scripts/onnxruntime.properties.\n' "$LIBRARY" "$ACTUAL" >&2
  exit 3
fi
finish "built $LIBRARY"
