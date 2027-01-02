#!/usr/bin/env bash
# 从头搭建隔离的 Ubuntu 22.04（glibc 2.35 / g++-12）构建环境，在私有挂载命名空间内完成
# 核心库（含 AI 降噪）与 RawLabLinux 的编译、全套测试、AppImage 打包及第三方源码归档。
# 用法：bash RawLabLinux/Packaging/build-ubuntu22-appimage.sh <输出目录>
# 不修改宿主机任何软件包；所有外部下载均使用官方地址并核对固定 SHA-256。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:?usage: build-ubuntu22-appimage.sh <output-dir>}"
WORK_ROOT="${RAWLAB_UBUNTU22_WORK:-$ROOT/.cache/tmp/ubuntu22-package}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
if (( JOBS > 8 )) && [[ -z "${RAWLAB_ALLOW_HIGH_JOBS:-}" ]]; then
    JOBS=8
fi

[[ "$(uname -m)" == x86_64 ]] || { echo "only x86_64 packages are supported" >&2; exit 2; }
for tool in sudo unshare chroot findmnt curl sha256sum tar python3 rsync; do
    command -v "$tool" >/dev/null || { echo "$tool is required on the host" >&2; exit 2; }
done

mkdir -p "$OUT" "$WORK_ROOT/downloads" "$WORK_ROOT/work"
OUT="$(cd "$OUT" && pwd)"
WORK_ROOT="$(cd "$WORK_ROOT" && pwd)"
DL_DIR="$WORK_ROOT/downloads"
ROOTFS="$WORK_ROOT/jammy"
SHARED_CACHE="${RAWLAB_SOURCE_ARCHIVE_CACHE:-$ROOT/.cache/shared}"

# 固定版本与官方 SHA-256 清单
UBUNTU_BASE_ARCHIVE="ubuntu-base-22.04.5-base-amd64.tar.gz"
UBUNTU_BASE_URL="https://cdimage.ubuntu.com/ubuntu-base/releases/22.04/release/$UBUNTU_BASE_ARCHIVE"
UBUNTU_BASE_SHA256="242cd8898b33ea806ef5f13b1076ed7c76f9f989d18384452f7166692438ff1a"

UV_ARCHIVE="uv-x86_64-unknown-linux-gnu.tar.gz"
UV_URL="https://github.com/astral-sh/uv/releases/download/0.9.5/$UV_ARCHIVE"
UV_SHA256="2cf10babba653310606f8b49876cfb679928669e7ddaa1fb41fb00ce73e64f66"

CPYTHON_ARCHIVE="cpython-3.12.9+20250317-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz"
CPYTHON_URL="https://github.com/astral-sh/python-build-standalone/releases/download/20250317/cpython-3.12.9%2B20250317-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz"
CPYTHON_SHA256="a36bc60c38fe146e908e2e71fc21266c8558b24a9407226b1d887212839437ef"

CMAKE_ARCHIVE="cmake-3.31.6-linux-x86_64.tar.gz"
CMAKE_URL="https://github.com/Kitware/CMake/releases/download/v3.31.6/$CMAKE_ARCHIVE"
CMAKE_SHA256="5a1133ff103c71eb5120e2cc3de922733e7d8a26a98ae716397e8676adb367bf"

RUSTC_ARCHIVE="rustc-1.99.1-x86_64-unknown-linux-gnu.tar.xz"
RUSTC_URL="https://static.rust-lang.org/dist/$RUSTC_ARCHIVE"
RUSTC_SHA256="2ff05ff9c08a90861e7f6e4065b40a8b87463b4576186fd613871c3e37f2091f"

CARGO_ARCHIVE="cargo-1.99.1-x86_64-unknown-linux-gnu.tar.xz"
CARGO_URL="https://static.rust-lang.org/dist/$CARGO_ARCHIVE"
CARGO_SHA256="53f3521949404d595efb06a55c12c5658d4ed1c75566f33d3d514eaebe70bd8a"

RUST_STD_ARCHIVE="rust-std-1.99.1-x86_64-unknown-linux-gnu.tar.xz"
RUST_STD_URL="https://static.rust-lang.org/dist/$RUST_STD_ARCHIVE"
RUST_STD_SHA256="109b074225bf5b9ea3820890876bfdf4ed161adbfaf94b2b4b5984c85ee5d958"

RUST_DOCS_ARCHIVE="rust-docs-1.99.1-x86_64-unknown-linux-gnu.tar.xz"
RUST_DOCS_URL="https://static.rust-lang.org/dist/$RUST_DOCS_ARCHIVE"
RUST_DOCS_SHA256="f94e0e39c45d4517981d35cd695eef30aeead92a5875f1014cd851fda1b2321e"

SPIRV_TOOLS_ARCHIVE="SPIRV-Tools-2025.1.tar.gz"
SPIRV_TOOLS_URL="https://github.com/KhronosGroup/SPIRV-Tools/archive/refs/tags/v2025.1.tar.gz"
SPIRV_TOOLS_SHA256="6a9313fa68e061d463f616357cd24cdf1c3a27d906ea791d7ba67dd1b6666a40"

SPIRV_HEADERS_COMMIT="09913f088a1197aba4aefd300a876b2ebbaa3391"
SPIRV_HEADERS_ARCHIVE="SPIRV-Headers-$SPIRV_HEADERS_COMMIT.tar.gz"
SPIRV_HEADERS_URL="https://github.com/KhronosGroup/SPIRV-Headers/archive/$SPIRV_HEADERS_COMMIT.tar.gz"
SPIRV_HEADERS_SHA256="6d4aad5a86d7d5af144747aee1d616f624897d64d842f282aca7777f84244318"

GLSLANG_ARCHIVE="glslang-15.1.0.tar.gz"
GLSLANG_URL="https://github.com/KhronosGroup/glslang/archive/refs/tags/15.1.0.tar.gz"
GLSLANG_SHA256="4bdcd8cdb330313f0d4deed7be527b0ac1c115ff272e492853a6e98add61b4bc"

verify_file_sha256() {
    local file="$1" expected="$2"
    [[ -f "$file" && ! -L "$file" ]] && echo "$expected  $file" | sha256sum -c --status - 2>/dev/null
}

download_tool() {
    local archive="$1" sha256="$2" url="$3"
    local dest="$DL_DIR/$archive"
    if verify_file_sha256 "$dest" "$sha256"; then
        return 0
    fi
    for candidate in "$SHARED_CACHE/$archive" "$SHARED_CACHE/macos-sources/$archive" "$SHARED_CACHE/linux-package-sources/$archive"; do
        if verify_file_sha256 "$candidate" "$sha256"; then
            cp -f "$candidate" "$dest.tmp.$$" && mv -f "$dest.tmp.$$" "$dest"
            return 0
        fi
    done
    rm -f "$dest.tmp.$$"
    local attempt ok=0
    for attempt in 1 2 3 4 5; do
        if curl -fL -C - --speed-time 20 --speed-limit 10240 -A "curl/8" "$url" -o "$dest.tmp.$$"; then
            ok=1
            break
        fi
        sleep "$attempt"
    done
    if (( ! ok )) || ! echo "$sha256  $dest.tmp.$$" | sha256sum -c --quiet -; then
        rm -f "$dest.tmp.$$"
        return 1
    fi
    mv -f "$dest.tmp.$$" "$dest"
}

fetch_source() {
    download_tool "$1" "$2" "$3"
    mkdir -p "$WORK_ROOT/work/cache/source-archives"
    if ! verify_file_sha256 "$WORK_ROOT/work/cache/source-archives/$1" "$2"; then
        cp -f "$DL_DIR/$1" "$WORK_ROOT/work/cache/source-archives/$1"
    fi
}

download_tool "$UBUNTU_BASE_ARCHIVE" "$UBUNTU_BASE_SHA256" "$UBUNTU_BASE_URL"
download_tool "$UV_ARCHIVE" "$UV_SHA256" "$UV_URL"
download_tool "$CPYTHON_ARCHIVE" "$CPYTHON_SHA256" "$CPYTHON_URL"
download_tool "$CMAKE_ARCHIVE" "$CMAKE_SHA256" "$CMAKE_URL"
download_tool "$RUSTC_ARCHIVE" "$RUSTC_SHA256" "$RUSTC_URL"
download_tool "$CARGO_ARCHIVE" "$CARGO_SHA256" "$CARGO_URL"
download_tool "$RUST_STD_ARCHIVE" "$RUST_STD_SHA256" "$RUST_STD_URL"
download_tool "$RUST_DOCS_ARCHIVE" "$RUST_DOCS_SHA256" "$RUST_DOCS_URL"
download_tool "$SPIRV_TOOLS_ARCHIVE" "$SPIRV_TOOLS_SHA256" "$SPIRV_TOOLS_URL"
download_tool "$SPIRV_HEADERS_ARCHIVE" "$SPIRV_HEADERS_SHA256" "$SPIRV_HEADERS_URL"
download_tool "$GLSLANG_ARCHIVE" "$GLSLANG_SHA256" "$GLSLANG_URL"

fetch_source "lensfun-0.3.4.tar.gz" "dafb39c08ef24a0e2abd00d05d7341b1bf1f0c38bfcd5a4c69cf5f0ecb6db112" \
    "https://github.com/lensfun/lensfun/archive/refs/tags/v0.3.4.tar.gz"
fetch_source "libgphoto2-2.5.31.tar.xz" "8fc7bf40f979459509b87dd4ff1aae9b6c1c2b4724d37db576081eec15406ace" \
    "https://github.com/gphoto/libgphoto2/releases/download/v2.5.31/libgphoto2-2.5.31.tar.xz"
cp -f "$DL_DIR/libgphoto2-2.5.31.tar.xz" "$WORK_ROOT/work/cache/source-archives/libgphoto2_2.5.31.orig.tar.xz"

# 若共享缓存已有构建期源码归档与 Qt/AI 缓存，考入工作缓存免去重复外网拉取。
mkdir -p "$WORK_ROOT/work/cache/source-archives" "$WORK_ROOT/work/cache/hdr-codecs"
for sub in "" "macos-sources" "linux-package-sources"; do
    src_dir="$SHARED_CACHE${sub:+/$sub}"
    if [[ -d "$src_dir" ]]; then
        dest_sub="$WORK_ROOT/work/cache/source-archives${sub:+/$sub}"
        mkdir -p "$dest_sub"
        rsync -a --ignore-existing "$src_dir/" "$dest_sub/" 2>/dev/null || true
    fi
done
if [[ -d "$SHARED_CACHE/hdr-codecs" ]]; then
    rsync -a --ignore-existing "$SHARED_CACHE/hdr-codecs/" "$WORK_ROOT/work/cache/hdr-codecs/" 2>/dev/null || true
fi

# 同步干净代码树到 /work/src（位于中立路径 /work/src 下，避免二进制嵌入工作站用户目录）。
mkdir -p "$WORK_ROOT/work/src"
rsync -a --delete \
    --exclude '/.git' --exclude '/.cache' --exclude '/build' --exclude '/lutools/build*' \
    "$ROOT/" "$WORK_ROOT/work/src/"

if [[ ! -f "$ROOTFS/.rawlab-jammy-unpacked" ]]; then
    if [[ -n "$(findmnt -Rn "$ROOTFS" 2>/dev/null || true)" ]]; then
        echo "refusing to reset $ROOTFS while mounts are active inside it" >&2
        exit 1
    fi
    sudo rm -rf "$ROOTFS"
    mkdir -p "$ROOTFS"
    sudo tar -xzpf "$DL_DIR/$UBUNTU_BASE_ARCHIVE" -C "$ROOTFS"
    sudo mkdir -p "$ROOTFS/work" "$ROOTFS/downloads" "$ROOTFS/out"
    sudo touch "$ROOTFS/.rawlab-jammy-unpacked"
fi

HOST_UID="$(id -u)"
HOST_GID="$(id -g)"
UBUNTU_MIRROR="${RAWLAB_UBUNTU_MIRROR:-http://archive.ubuntu.com/ubuntu}"
UBUNTU_SECURITY_MIRROR="${RAWLAB_UBUNTU_SECURITY_MIRROR:-http://security.ubuntu.com/ubuntu}"
QT_MIRRORS="${RAWLAB_QT_MIRRORS:-https://download.qt.io https://mirrors.aliyun.com/qt https://mirrors.ustc.edu.cn/qtproject}"

sudo unshare --mount --pid --fork env \
    ROOTFS="$ROOTFS" DL_DIR="$DL_DIR" WORK_DIR="$WORK_ROOT/work" OUT_DIR="$OUT" \
    HOST_UID="$HOST_UID" HOST_GID="$HOST_GID" JOBS="$JOBS" \
    UBUNTU_MIRROR="$UBUNTU_MIRROR" UBUNTU_SECURITY_MIRROR="$UBUNTU_SECURITY_MIRROR" \
    QT_MIRRORS="$QT_MIRRORS" \
    SPIRV_HEADERS_COMMIT="$SPIRV_HEADERS_COMMIT" \
    bash <<'UNSHARE_SCRIPT'
set -euo pipefail

mount --make-rprivate /
mount -t proc proc "$ROOTFS/proc"
mount -t sysfs sys "$ROOTFS/sys"
for dev in null zero full random urandom tty; do
    touch "$ROOTFS/dev/$dev"
    mount --bind "/dev/$dev" "$ROOTFS/dev/$dev"
done
mkdir -p "$ROOTFS/dev/pts" "$ROOTFS/dev/shm" "$ROOTFS/work" "$ROOTFS/downloads" "$ROOTFS/out"
mount -t devpts -o newinstance,ptmxmode=0666,mode=0620 devpts "$ROOTFS/dev/pts"
ln -sfn pts/ptmx "$ROOTFS/dev/ptmx"
mount -t tmpfs -o mode=1777 tmpfs "$ROOTFS/dev/shm"
mount --bind "$DL_DIR" "$ROOTFS/downloads"
mount -o remount,ro,bind "$ROOTFS/downloads"
mount --bind "$WORK_DIR" "$ROOTFS/work"
mount --bind "$OUT_DIR" "$ROOTFS/out"
cp -fL /etc/resolv.conf "$ROOTFS/etc/resolv.conf"

chroot "$ROOTFS" /usr/bin/env \
    HOST_UID="$HOST_UID" HOST_GID="$HOST_GID" JOBS="$JOBS" \
    UBUNTU_MIRROR="$UBUNTU_MIRROR" UBUNTU_SECURITY_MIRROR="$UBUNTU_SECURITY_MIRROR" \
    QT_MIRRORS="$QT_MIRRORS" \
    SPIRV_HEADERS_COMMIT="$SPIRV_HEADERS_COMMIT" \
    /bin/bash <<'CHROOT_ROOT'
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8 LC_ALL=C.UTF-8

cat > /etc/apt/sources.list <<SOURCES
deb $UBUNTU_MIRROR jammy main restricted universe multiverse
deb $UBUNTU_MIRROR jammy-updates main restricted universe multiverse
deb $UBUNTU_SECURITY_MIRROR jammy-security main restricted universe multiverse
SOURCES

# 每次打包前拉取 jammy-security 最新安全补丁，确保随包的 OpenSSL 3、GLib、libxml2 等为最新修复版。
apt-get update -q
apt-get dist-upgrade -yq
apt-get install -yq --no-install-recommends \
    ca-certificates curl git xz-utils unzip rsync file pkg-config patchelf squashfs-tools \
    build-essential gcc-12 g++-12 clang libclang-dev nasm ninja-build autoconf automake libtool gettext autopoint \
    zlib1g-dev libbz2-dev liblzma-dev libzstd-dev libbrotli-dev \
    libglib2.0-dev libexif-dev libusb-1.0-0-dev libltdl-dev libxml2-dev \
    libjpeg-turbo8-dev liblcms2-dev libssl-dev libkrb5-dev \
    libgl-dev libegl-dev libgles-dev libglx-dev libgbm-dev libdrm-dev \
    libgl1-mesa-dri libegl1-mesa libgles2-mesa \
    libx11-dev libx11-xcb-dev libxcb1-dev libxcb-cursor0 libxcb-icccm4 libxcb-image0 \
    libxcb-keysyms1 libxcb-render-util0 libxcb-render0 libxcb-shape0 libxcb-shm0 \
    libxcb-sync1 libxcb-xfixes0 libxcb-xinerama0 libxcb-xkb1 \
    libxkbcommon-dev libxkbcommon-x11-0 libwayland-dev libwayland-cursor0 libwayland-egl1 \
    libfontconfig1-dev libfreetype-dev libdbus-1-dev dbus-daemon \
    libice-dev libsm-dev xvfb xauth x11-utils fonts-dejavu-core openssh-client openssh-server

update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-12 100 \
    --slave /usr/bin/g++ g++ /usr/bin/g++-12 \
    --slave /usr/bin/gcov gcov /usr/bin/gcov-12

# 记录本次打包环境全部已装软件包与版本，便于审计安全补丁与源码对应关系。
dpkg-query -W -f='${Package}\t${Version}\t${source:Package}\t${source:Version}\n' | LC_ALL=C sort \
    > /work/ubuntu22-packages.tsv

# 1. 独立工具目录 /opt/rawlab-tools（不替换 22.04 系统自带的 Python 3.10 与 CMake）
if [[ ! -f /opt/rawlab-tools/.ready-v1 ]]; then
    rm -rf /opt/rawlab-tools
    mkdir -p /opt/rawlab-tools/bin /opt/rawlab-tools/python /opt/rawlab-tools/cmake
    tar -xzf /downloads/uv-x86_64-unknown-linux-gnu.tar.gz --strip-components=1 -C /opt/rawlab-tools/bin
    tar -xzf /downloads/cpython-3.12.9+20250317-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz \
        --strip-components=1 -C /opt/rawlab-tools/python
    tar -xzf /downloads/cmake-3.31.6-linux-x86_64.tar.gz --strip-components=1 -C /opt/rawlab-tools/cmake
    ln -sfn /opt/rawlab-tools/python/bin/python3 /opt/rawlab-tools/bin/python3
    ln -sfn /opt/rawlab-tools/python/bin/python3 /opt/rawlab-tools/bin/python
    ln -sfn /opt/rawlab-tools/cmake/bin/cmake /opt/rawlab-tools/bin/cmake
    ln -sfn /opt/rawlab-tools/cmake/bin/ctest /opt/rawlab-tools/bin/ctest

    tmp_spv="$(mktemp -d)"
    tar -xzf /downloads/SPIRV-Tools-2025.1.tar.gz -C "$tmp_spv"
    mkdir -p "$tmp_spv/SPIRV-Tools-2025.1/external/spirv-headers"
    tar -xzf "/downloads/SPIRV-Headers-$SPIRV_HEADERS_COMMIT.tar.gz" --strip-components=1 \
        -C "$tmp_spv/SPIRV-Tools-2025.1/external/spirv-headers"
    /opt/rawlab-tools/bin/cmake -S "$tmp_spv/SPIRV-Tools-2025.1" -B "$tmp_spv/spv-build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/opt/rawlab-tools \
        -DSPIRV_SKIP_TESTS=ON -DSPIRV_WERROR=OFF \
        -DPython3_EXECUTABLE=/opt/rawlab-tools/bin/python3
    /opt/rawlab-tools/bin/cmake --build "$tmp_spv/spv-build" -j "$JOBS"
    /opt/rawlab-tools/bin/cmake --install "$tmp_spv/spv-build"

    tar -xzf /downloads/glslang-15.1.0.tar.gz -C "$tmp_spv"
    /opt/rawlab-tools/bin/cmake -S "$tmp_spv/glslang-15.1.0" -B "$tmp_spv/glsl-build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/opt/rawlab-tools \
        -DCMAKE_PREFIX_PATH=/opt/rawlab-tools \
        -DENABLE_OPT=ON -DALLOW_EXTERNAL_SPIRV_TOOLS=ON \
        -DENABLE_CTEST=OFF -DBUILD_TESTING=OFF \
        -DPython3_EXECUTABLE=/opt/rawlab-tools/bin/python3
    /opt/rawlab-tools/bin/cmake --build "$tmp_spv/glsl-build" -j "$JOBS"
    /opt/rawlab-tools/bin/cmake --install "$tmp_spv/glsl-build"
    rm -rf "$tmp_spv"
    touch /opt/rawlab-tools/.ready-v1
fi

# 2. 固定版本 Rust 1.99.1（按最小组件加 rust-docs 许可文档安装）
if [[ ! -f /opt/rust/.ready-1.99.1 ]]; then
    rm -rf /opt/rust
    tmp_rust="$(mktemp -d)"
    for comp in rustc cargo rust-std rust-docs; do
        tar -xJf "/downloads/${comp}-1.99.1-x86_64-unknown-linux-gnu.tar.xz" -C "$tmp_rust"
        "$tmp_rust/${comp}-1.99.1-x86_64-unknown-linux-gnu/install.sh" --prefix=/opt/rust >/dev/null
    done
    rm -rf "$tmp_rust"
    touch /opt/rust/.ready-1.99.1
fi

# 3. 从上游固定源码构建 lensfun 0.3.4 与 libgphoto2 2.5.31（补齐许可证文件并注册 ldconfig）
if [[ ! -f /opt/rawlab-deps/.ready-v1 ]]; then
    rm -rf /opt/rawlab-deps
    mkdir -p /opt/rawlab-deps/share/doc/lensfun /opt/rawlab-deps/share/doc/libgphoto2
    tmp_deps="$(mktemp -d)"

    tar -xzf /work/cache/source-archives/lensfun-0.3.4.tar.gz -C "$tmp_deps"
    /opt/rawlab-tools/bin/cmake -S "$tmp_deps/lensfun-0.3.4" -B "$tmp_deps/lensfun-build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/opt/rawlab-deps \
        -DCMAKE_INSTALL_LIBDIR=lib \
        -DBUILD_TESTS=OFF -DBUILD_DOC=OFF -DINSTALL_HELPER_SCRIPTS=OFF \
        -DPYTHON=OFF -DINSTALL_PYTHON_MODULE=OFF
    /opt/rawlab-tools/bin/cmake --build "$tmp_deps/lensfun-build" -j "$JOBS"
    /opt/rawlab-tools/bin/cmake --install "$tmp_deps/lensfun-build"
    cp -f "$tmp_deps/lensfun-0.3.4/docs/"{lgpl-3.0.txt,gpl-3.0.txt,cc-by-sa-3.0.txt} \
        "$tmp_deps/lensfun-0.3.4/README.md" /opt/rawlab-deps/share/doc/lensfun/

    tar -xJf /work/cache/source-archives/libgphoto2-2.5.31.tar.xz -C "$tmp_deps"
    (
        cd "$tmp_deps/libgphoto2-2.5.31"
        ./configure --quiet --prefix=/opt/rawlab-deps --libdir=/opt/rawlab-deps/lib \
            --disable-static --disable-nls --without-libcurl --without-gd
        make --silent -j "$JOBS"
        make --silent install
    )
    for drv in lumix ax203 tp6801 st2205 docupen; do
        rm -f /opt/rawlab-deps/lib/libgphoto2/*/"$drv".so /opt/rawlab-deps/lib/libgphoto2/*/"$drv".la
    done
    rm -f /opt/rawlab-deps/lib/*.la /opt/rawlab-deps/lib/libgphoto2/*/*.la /opt/rawlab-deps/lib/libgphoto2_port/*/*.la
    cp -f "$tmp_deps/libgphoto2-2.5.31/"{COPYING,AUTHORS,README.md} \
        "$tmp_deps/libgphoto2-2.5.31/libgphoto2_port/COPYING.LIB" \
        /opt/rawlab-deps/share/doc/libgphoto2/
    rm -rf "$tmp_deps"
    touch /opt/rawlab-deps/.ready-v1
fi
printf '%s\n' "/opt/rawlab-deps/lib" > /etc/ld.so.conf.d/rawlab-deps.conf
ldconfig

# 4. 建立非 root 构建账号（主目录设在 /var/tmp/rawlab-builder，避免任何工作站路径字样）
if ! getent group "$HOST_GID" >/dev/null; then
    groupadd -g "$HOST_GID" rawlabbld
fi
if ! getent passwd "$HOST_UID" >/dev/null; then
    useradd -m -d /var/tmp/rawlab-builder -u "$HOST_UID" -g "$HOST_GID" -s /bin/bash rawlabbld
fi
BUILDER_USER="$(getent passwd "$HOST_UID" | cut -d: -f1)"
mkdir -p /var/tmp/rawlab-builder
chown -R "$HOST_UID:$HOST_GID" /var/tmp/rawlab-builder /work /out

runuser -u "$BUILDER_USER" -- /usr/bin/env \
    HOME=/var/tmp/rawlab-builder \
    LANG=C.UTF-8 LC_ALL=C.UTF-8 \
    JOBS="$JOBS" QT_MIRRORS="$QT_MIRRORS" \
    PATH="/opt/rawlab-tools/bin:/opt/rust/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin" \
    PKG_CONFIG_PATH="/opt/rawlab-deps/lib/pkgconfig" \
    CMAKE_PREFIX_PATH="/opt/rawlab-deps" \
    UV_PYTHON="/opt/rawlab-tools/bin/python3" \
    UV_PYTHON_PREFERENCE="only-system" \
    UV_NO_PYTHON_DOWNLOADS="1" \
    UV_CACHE_DIR="/work/cache/uv" \
    RAWLAB_CARGO_HOME="/work/cache/cargo" \
    RAWLAB_SOURCE_ARCHIVE_CACHE="/work/cache/source-archives" \
    RAWLAB_HDR_SOURCE_CACHE="/work/cache" \
    RAWLAB_QT_ROOT="/work/cache/qt" \
    RAWLAB_ONNXRUNTIME_ROOT="/work/cache/linux-ai-runtime" \
    RAWLAB_LINUX_BUILD_DIR="/work/build/lutools" \
    RAWLAB_LUTOOLS_BUILD_DIR="/work/build/lutools/core" \
    RAWLAB_LINUX_APP_BUILD_DIR="/work/build/rawlab-linux-app" \
    RAWLAB_VIRTUAL_CAMERA_PREFIX="/work/cache/virtual-camera" \
    RAWLAB_BUILT_DEPS_PREFIX="/opt/rawlab-deps" \
    RAWLAB_GPHOTO2_LIBDIR="/opt/rawlab-deps/lib" \
    /bin/bash <<'BUILDER_SCRIPT'
set -euo pipefail
cd /work/src

python3 scripts/assets/prepare.py --group luts
bash RawLabLinux/Packaging/fetch-ai-runtime.sh "$RAWLAB_ONNXRUNTIME_ROOT"

# 1. 构建带 AI 降噪的核心库并在软件渲染下跑完核心全套测试（Ubuntu 22.04 Mesa 23.2 软件 EGL 无 memfd DMA-BUF）
__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json \
LIBGL_ALWAYS_SOFTWARE=1 \
RAWLAB_TEST_SOFTWARE_EGL_WITHOUT_DMABUF=1 \
    bash lutools/platform/linux/verify-headless.sh

# 2. 预置官方 Qt 6.11.3（支持镜像回退，防止单一镜像断流）与虚拟 USB 相机测试库
qt_version="$(sed -n 's/^QT_VERSION=//p' RawLabLinux/build.sh)"
aqt_version="$(sed -n 's/^AQT_VERSION=//p' RawLabLinux/build.sh)"
mkdir -p "$RAWLAB_QT_ROOT"
if [[ ! -f "$RAWLAB_QT_ROOT/$qt_version/gcc_64/.rawlab-installed" ]]; then
    for base in $QT_MIRRORS; do
        rm -rf "$RAWLAB_QT_ROOT/$qt_version"
        if (cd "$RAWLAB_QT_ROOT" && uvx --from "aqtinstall==$aqt_version" aqt install-qt \
                linux desktop "$qt_version" linux_gcc_64 --base "$base" --outputdir .); then
            test -f "$RAWLAB_QT_ROOT/$qt_version/gcc_64/lib/cmake/Qt6/Qt6Config.cmake"
            touch "$RAWLAB_QT_ROOT/$qt_version/gcc_64/.rawlab-installed"
            break
        fi
    done
    test -f "$RAWLAB_QT_ROOT/$qt_version/gcc_64/.rawlab-installed"
fi

if [[ ! -f "$RAWLAB_VIRTUAL_CAMERA_PREFIX/lib/libgphoto2.so.6" ]]; then
    RAWLAB_SOURCE_ARCHIVE_CACHE=/work/cache/source-archives \
        bash RawLabLinux/scripts/build-virtual-camera.sh "$RAWLAB_VIRTUAL_CAMERA_PREFIX"
fi

# 3. 构建 RawLabLinux 并经 smoke.sh 并发跑完客户端全套测试与 Xvfb 空窗口/照片首帧冒烟
RAWLAB_GPHOTO2=ON bash RawLabLinux/build.sh

__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json \
RAWLAB_TEST_SOFTWARE_EGL_WITHOUT_DMABUF=1 \
CTEST_PARALLEL_LEVEL="$JOBS" \
RAWLAB_ASSETS_ROOT=/work/src \
RAWLAB_LENSFUN_DB_DIR=/work/src/lutools/third_party/lensfun/version_1 \
    bash RawLabLinux/scripts/smoke.sh

# 4. 打包 AppImage（严格执行默认 GLIBC<=2.35 / GLIBCXX<=3.4.30 / CXXABI<=1.3.13 门禁）并收集第三方源码包与包清单
bash RawLabLinux/Packaging/build-appimage.sh /out
version="$(python3 -c 'import json; print(json.load(open("Shared/version.json"))["version"])')"
python3 RawLabLinux/Packaging/collect_sources.py "/out/RawLab-Linux-$version-x86_64.AppImage" /out
cp -f /work/ubuntu22-packages.tsv "/out/RawLab-Linux-$version-ubuntu22-packages.tsv"
BUILDER_SCRIPT
CHROOT_ROOT
UNSHARE_SCRIPT

if [[ -n "$(findmnt -Rn "$ROOTFS" 2>/dev/null || true)" ]]; then
    echo "error: mounts leaked under $ROOTFS" >&2
    exit 1
fi
echo "Ubuntu 22.04 package and source bundle ready in $OUT"
