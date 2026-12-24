#!/usr/bin/env bash
# CI 入口：在已构建好的 lutools 上构建 RawLabLinux 并做无头冒烟。
# 托管作业以 root 跑在 ubuntu:24.04 容器里，Qt 运行库、xvfb、dbus-daemon（portal_probe_tests 用）
# 和 libgphoto2 头文件在这里补装；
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
        libgphoto2-dev
fi

RAWLAB_GPHOTO2=ON bash "$ROOT/RawLabLinux/build.sh"
bash "$ROOT/RawLabLinux/scripts/smoke.sh"
