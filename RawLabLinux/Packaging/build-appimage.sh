#!/usr/bin/env bash
# 把已构建好的 RawLabLinux 打成单文件 AppImage。先运行 build.sh，外观文件由 scripts/assets/prepare.py 准备。
# 用法：build-appimage.sh <输出目录>。环境变量与 build.sh 相同；核心带 AI 降噪时另设 RAWLAB_ONNXRUNTIME_ROOT。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
TRIAL_FLAGS=()
if [[ "${1:-}" == "--ci-trial-host-abi" ]]; then
    TRIAL_FLAGS=(--ci-trial-host-abi)
    echo "WARNING: --ci-trial-host-abi: 只用于检查，不能发布 (CI trial build only; do not distribute)" >&2
    shift
fi
OUT="${1:?usage: build-appimage.sh <output-dir>}"
QT_VERSION="$(sed -n 's/^QT_VERSION=//p' "$ROOT/RawLabLinux/build.sh")"
QT_ROOT="${RAWLAB_QT_ROOT:-$ROOT/.cache/shared/qt}"
LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR:-${RAWLAB_LINUX_BUILD_DIR:-$ROOT/.cache/tmp/linux-headless-build}/core}"
BUILD_DIR="${RAWLAB_LINUX_APP_BUILD_DIR:-$ROOT/.cache/tmp/rawlab-linux-app}"
PATCHELF_VERSION=0.17.2.4
RUNTIME_TAG=20251108

[[ "$(uname -m)" == x86_64 ]] || { echo "only x86_64 packages are supported" >&2; exit 2; }
RUNTIME_SHA256=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d

VERSION="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["version"])' "$ROOT/Shared/version.json")"
BUILD_NUMBER="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["build"])' "$ROOT/Shared/version.json")"
EXPECTED_CLI_VERSION="RawLab $VERSION (build $BUILD_NUMBER)"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
WORK="$(mktemp -d -p "$OUT")" # 与成品同一磁盘，最后的 mv 才不会留下半个文件
trap 'rm -rf "$WORK"' EXIT

runtime="$QT_ROOT/appimage-runtime-$RUNTIME_TAG-x86_64"
if ! echo "$RUNTIME_SHA256  $runtime" | sha256sum --check --status 2>/dev/null; then
    mkdir -p "$QT_ROOT"
    curl -fL --retry 3 --max-time 120 -o "$WORK/runtime" \
        "https://github.com/AppImage/type2-runtime/releases/download/$RUNTIME_TAG/runtime-x86_64"
    echo "$RUNTIME_SHA256  $WORK/runtime" | sha256sum --check --quiet
    mv "$WORK/runtime" "$runtime"
fi

python3 "$ROOT/RawLabLinux/Packaging/make_appdir.py" \
    --app "$BUILD_DIR/rawlab" --core "$LUTOOLS_BUILD_DIR" --qt "$QT_ROOT/$QT_VERSION/gcc_64" \
    --gphoto "${RAWLAB_GPHOTO2_LIBDIR:-/usr/lib/x86_64-linux-gnu}" --appdir "$WORK/AppDir" \
    ${RAWLAB_BUILT_DEPS_PREFIX:+--built-deps "$RAWLAB_BUILT_DEPS_PREFIX"} \
    ${RAWLAB_ONNXRUNTIME_ROOT:+--ai-runtime "$RAWLAB_ONNXRUNTIME_ROOT"} \
    ${TRIAL_FLAGS[@]+"${TRIAL_FLAGS[@]}"} \
    --patchelf "uvx --from patchelf==$PATCHELF_VERSION patchelf"

# AppImage 就是运行头后面接一个 squashfs。运行头自带的许可按版本存放，换版本时这里会因缺文件而停下。
install -m 644 "$ROOT/RawLabLinux/Packaging/licenses/appimage-runtime-$RUNTIME_TAG.txt" "$WORK/AppDir/usr/share/doc/rawlab/licenses/"
mksquashfs "$WORK/AppDir" "$WORK/app.squashfs" -root-owned -noappend -no-progress -quiet -comp zstd -Xcompression-level 19
package="$OUT/RawLab-Linux-$VERSION-x86_64.AppImage"
cat "$runtime" "$WORK/app.squashfs" > "$WORK/package"
chmod +x "$WORK/package"
# 打开一次主窗口再交付：漏带的库或界面组件在这里就会报错。解包目录也放在 $WORK，否则会留在 /tmp。
check=(timeout 120 env TMPDIR="$WORK" RAWLAB_DATA_DIR="$WORK/data" QT_QPA_PLATFORM=offscreen "$WORK/package" --appimage-extract-and-run)
cli_version="$("${check[@]}" --cli --version | awk 'NR == 1 { print; exit }')"
echo "$cli_version"
if [[ "$cli_version" != "$EXPECTED_CLI_VERSION" ]]; then
    echo "packaged --cli --version returned '$cli_version', expected '$EXPECTED_CLI_VERSION'" >&2
    exit 1
fi
"${check[@]}" --cli --capabilities --json | python3 -c '
import json, sys
features = json.load(sys.stdin)["result"]["optional_features"]
missing = [name for name, built in features.items() if not built]
sys.exit("the core was built without: " + ", ".join(missing) if missing else 0)'
"${check[@]}" --smoke "$WORK/smoke.png" > "$WORK/smoke.log" 2>&1 || { cat "$WORK/smoke.log" >&2; exit 1; }
[[ -s "$WORK/smoke.png" ]] || { echo "the packaged app drew no window" >&2; exit 1; }
mv "$WORK/package" "$package"
(cd "$OUT" && sha256sum "$(basename "$package")")
