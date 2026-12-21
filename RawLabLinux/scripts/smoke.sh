#!/usr/bin/env bash
# 无头冒烟：应用要打印核心库 ABI 版本、以 0 退出，且首帧截图是暗色空窗口。
# 用法：smoke.sh [截图路径]，应用取自 build.sh 的输出目录。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD_DIR="${RAWLAB_LINUX_APP_BUILD_DIR:-$ROOT/.cache/tmp/rawlab-linux-app}"
SHOT="${1:-$BUILD_DIR/smoke/first-frame.png}"
LOG="$(dirname "$SHOT")/smoke.log"
mkdir -p "$(dirname "$SHOT")"
rm -f "$SHOT" "$LOG"

export LIBGL_ALWAYS_SOFTWARE=1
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
python3 "$ROOT/RawLabLinux/tests/check_smoke_screenshot.py" "$SHOT" --background 1c1c1e
echo "smoke passed: $SHOT"
