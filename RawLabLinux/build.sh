#!/usr/bin/env bash
# 用 aqtinstall 装的官方 Qt 构建 RawLabLinux，链接已构建好的 lutools（libsony2fuji.so）。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
QT_VERSION=6.11.3
AQT_VERSION=3.3.0
QT_ROOT="${RAWLAB_QT_ROOT:-$ROOT/.cache/shared/qt}"
LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR:-${RAWLAB_LINUX_BUILD_DIR:-$ROOT/.cache/tmp/linux-headless-build}/core}"
BUILD_DIR="${RAWLAB_LINUX_APP_BUILD_DIR:-$ROOT/.cache/tmp/rawlab-linux-app}"
JOBS="${JOBS:-$(nproc)}"

case "$(uname -m)" in
    x86_64) qt_host=linux qt_arch=linux_gcc_64 qt_dir=gcc_64 ;;
    aarch64) qt_host=linux_arm64 qt_arch=linux_gcc_arm64 qt_dir=gcc_arm64 ;;
    *) echo "unsupported architecture: $(uname -m)" >&2; exit 2 ;;
esac
# Qt 缓存目录可能被多个构建同时使用：先转绝对路径再加锁检查标记，中途失败的半成品会被清掉重装。
mkdir -p "$QT_ROOT"
QT_ROOT="$(cd "$QT_ROOT" && pwd)"
QT_PREFIX="$QT_ROOT/$QT_VERSION/$qt_dir"
if [[ -d "$LUTOOLS_BUILD_DIR" ]]; then
    LUTOOLS_BUILD_DIR="$(cd "$LUTOOLS_BUILD_DIR" && pwd)"
fi
exec 9>"$QT_ROOT/.install.lock"
flock 9
if [[ ! -f "$QT_PREFIX/.rawlab-installed" || ! -f "$QT_PREFIX/lib/cmake/Qt6/Qt6Config.cmake" ]]; then
    rm -rf "$QT_PREFIX"
    # aqt 把 aqtinstall.log 写到当前目录，在缓存目录里运行，免得落进仓库根目录。
    (cd "$QT_ROOT" && uvx --from "aqtinstall==$AQT_VERSION" aqt install-qt "$qt_host" desktop "$QT_VERSION" "$qt_arch" \
        --outputdir .)
    test -f "$QT_PREFIX/lib/cmake/Qt6/Qt6Config.cmake"
    touch "$QT_PREFIX/.rawlab-installed"
fi
flock -u 9
exec 9>&-

# CMakeCache 记着各 Qt 模块的绝对路径，换 Qt 版本后只改 CMAKE_PREFIX_PATH 仍会链接旧版本。
if [[ -f "$BUILD_DIR/CMakeCache.txt" ]] && ! grep -q "^Qt6_DIR:PATH=$QT_PREFIX/" "$BUILD_DIR/CMakeCache.txt"; then
    rm -rf "$BUILD_DIR/CMakeCache.txt" "$BUILD_DIR/CMakeFiles"
fi
cmake -S "$ROOT/RawLabLinux" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$QT_PREFIX" \
    -DRAWLAB_LUTOOLS_BUILD_DIR="$LUTOOLS_BUILD_DIR" \
    -DRAWLAB_GPHOTO2="${RAWLAB_GPHOTO2:-AUTO}" \
    -DRAWLAB_VIRTUAL_CAMERA_PREFIX="${RAWLAB_VIRTUAL_CAMERA_PREFIX:-}"
cmake --build "$BUILD_DIR" -j "$JOBS"
echo "built $BUILD_DIR/rawlab"
