#!/usr/bin/env bash
# CI 入口：在已构建好的 lutools 上构建 RawLabLinux、做无头冒烟，再试打一次 AppImage。
# 托管作业以 root 跑在 ubuntu:24.04 容器里，Qt 运行库、xvfb、dbus-daemon（portal_probe_tests 用）、
# libgphoto2 头文件，以及打包用的 squashfs-tools 和 Wayland 库在这里补装；
# 非 root 的本地执行机不装包，缺 xvfb 时 smoke.sh 改用 offscreen 平台，
# 但 libgphoto2-dev 必须预装：CI 要编译真正的 USB 联机代码，不能悄悄退到“此构建不支持”。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"

if [[ "$(id -u)" == 0 ]] && command -v apt-get >/dev/null 2>&1; then
    apt-get update
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        xauth xvfb fonts-dejavu-core dbus-daemon libdbus-1-3 libfontconfig1 libfreetype6 libice6 libsm6 \
        libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-render-util0 \
        libxcb-render0 libxcb-shape0 libxcb-xkb1 libxkbcommon-x11-0 libxkbcommon0 \
        libgphoto2-dev squashfs-tools libwayland-cursor0 libwayland-egl1
fi
# 打包要用的工具先查，免得编译和测试都跑完才发现缺。
bash "$ROOT/scripts/ci/require-tools.sh" mksquashfs uvx curl

RAWLAB_GPHOTO2=ON bash "$ROOT/RawLabLinux/build.sh"
bash "$ROOT/RawLabLinux/scripts/smoke.sh"

# 打包脚本平时只在发布时运行，坏了没人知道，所以每次都试打一次；成品不保留。
# 外观文件在配置核心时已由 lutools/tests/CMakeLists.txt 取好。
# 放在构建目录里：作业被强行中止时，留下的文件会随工作区一起清掉。
trial="${RAWLAB_LINUX_APP_BUILD_DIR:-$ROOT/.cache/tmp/rawlab-linux-app}/trial-package"
trap 'rm -rf "$trial"' EXIT
# 线上 24.04 作业验证完整打包链路；正式发版在 Ubuntu 22.04 环境运行 build-ubuntu22-appimage.sh，不传试打参数。
time bash "$ROOT/RawLabLinux/Packaging/build-appimage.sh" --ci-trial-host-abi "$trial"
echo "trial package passed"
