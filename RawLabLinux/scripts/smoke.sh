#!/usr/bin/env bash
# 无头冒烟：先跑 CTest（含 develop_viewport_tests），再验证空窗口与 RAW 照片首帧截图。
# 用法：smoke.sh [空窗口截图路径]，应用取自 build.sh 的输出目录。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD_DIR="${RAWLAB_LINUX_APP_BUILD_DIR:-$ROOT/.cache/tmp/rawlab-linux-app}"
SHOT="${1:-$BUILD_DIR/smoke/first-frame.png}"
SHOT_DIR="$(dirname "$SHOT")"
PHOTO_SHOT="$SHOT_DIR/photo-frame.png"
LOG="$SHOT_DIR/smoke.log"
PHOTO_LOG="$SHOT_DIR/photo-smoke.log"
mkdir -p "$SHOT_DIR"
rm -f "$SHOT" "$PHOTO_SHOT" "$LOG" "$PHOTO_LOG"

export LIBGL_ALWAYS_SOFTWARE=1
# 截图检查按 1 倍缩放定位直方图。
unset QT_SCALE_FACTOR QT_SCREEN_SCALE_FACTORS
export RAWLAB_DATA_DIR="$SHOT_DIR/xdg-data"
rm -rf "$RAWLAB_DATA_DIR"

echo "running RawLabLinux ctest suite (offscreen)"
QT_QPA_PLATFORM=offscreen LIBGL_ALWAYS_SOFTWARE=1 RAWLAB_ALLOW_SOFTWARE_GLES=1 ctest --test-dir "$BUILD_DIR" --output-on-failure

launcher=()
if command -v xvfb-run >/dev/null 2>&1; then
    export QT_QPA_PLATFORM=xcb
    launcher=(xvfb-run --auto-servernum --server-num="$((100 + ($$ % 500)))" --server-args="-screen 0 1920x1080x24")
    echo "smoke platform: xcb on Xvfb"
else
    # 不能装包的执行机没有 xvfb，改用 Qt 自带的 offscreen 平台，场景图仍按真实流程渲染。
    export QT_QPA_PLATFORM=offscreen
    echo "smoke platform: offscreen (xvfb-run not installed)"
fi

timeout -k 10 120 "${launcher[@]}" "$BUILD_DIR/rawlab" --smoke "$SHOT" | tee "$LOG"
grep -q '^libsony2fuji request ABI v' "$LOG"
python3 "$ROOT/RawLabLinux/tests/check_smoke_screenshot.py" "$SHOT" --background 1c1c1e --min-coverage 0.65 --max-bright-ratio 0.04

timeout -k 10 120 "${launcher[@]}" "$BUILD_DIR/rawlab" \
    --open "$ROOT/lutools/tests/fixtures/bayer-demosaic.dng" \
    --smoke "$PHOTO_SHOT" | tee "$PHOTO_LOG"
grep -q '^libsony2fuji request ABI v' "$PHOTO_LOG"
python3 "$ROOT/RawLabLinux/tests/check_smoke_screenshot.py" "$PHOTO_SHOT" --background 1c1c1e --expect-photo

echo "smoke passed: $SHOT and $PHOTO_SHOT"
