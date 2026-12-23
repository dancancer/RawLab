#!/usr/bin/env bash
# 构建带虚拟 USB 相机（vusb，模拟 Nikon D750）的 libgphoto2，只用于测试，不随应用分发。
# 用法：build-virtual-camera.sh <安装目录>，随后以 -DRAWLAB_VIRTUAL_CAMERA_PREFIX=<安装目录> 配置
# RawLabLinux，就会多出 virtual_camera_tests。发行版的 libgphoto2 都不含 vusb，所以要自己编。
set -euo pipefail

PREFIX="${1:?usage: build-virtual-camera.sh <install prefix>}"
VERSION=2.5.31
SHA256=8fc7bf40f979459509b87dd4ff1aae9b6c1c2b4724d37db576081eec15406ace
ARCHIVE="libgphoto2_$VERSION.orig.tar.xz"
CACHE="${RAWLAB_SOURCE_ARCHIVE_CACHE:-$(cd "$(dirname "$0")/../.." && pwd)/.cache/shared/source-archives}"

mkdir -p "$CACHE" "$PREFIX"
PREFIX="$(cd "$PREFIX" && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if ! echo "$SHA256  $CACHE/$ARCHIVE" | sha256sum -c --quiet - 2>/dev/null; then
    for mirror in https://deb.debian.org https://mirrors.tuna.tsinghua.edu.cn; do
        curl -fsSL --retry 2 -o "$WORK/$ARCHIVE" "$mirror/debian/pool/main/libg/libgphoto2/$ARCHIVE" && break
    done
    echo "$SHA256  $WORK/$ARCHIVE" | sha256sum -c -
    mv "$WORK/$ARCHIVE" "$CACHE/$ARCHIVE"
fi

# 只需要 libltdl 的头文件和链接名；解包到临时目录，免去 root 安装。
(cd "$WORK" && apt-get download libltdl-dev libltdl7 >/dev/null && for deb in ./*.deb; do dpkg -x "$deb" ltdl; done)
ltdl_lib="$(dirname "$(find "$WORK/ltdl" -name 'libltdl.so' -print -quit)")"

mkdir "$WORK/src"
tar -xf "$CACHE/$ARCHIVE" -C "$WORK/src" --strip-components=1
cd "$WORK/src"
LTDLINCL="-I$WORK/ltdl/usr/include" LIBLTDL="-L$ltdl_lib -lltdl" ./configure --quiet --prefix="$PREFIX" \
    --enable-vusb --with-camlibs=ptp2 --disable-nls --without-libusb0 --without-libusb-1.0
make --silent -j "${JOBS:-$(nproc)}"
make --silent install
test -f "$PREFIX/lib/libgphoto2.so.6"
echo "installed $PREFIX/lib/libgphoto2.so.6"
