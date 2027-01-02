#!/usr/bin/env bash
# 在干净的 Ubuntu 22.04、24.04 和 26.04、Debian 12 和 13、Fedora 43 里启动 AppImage：命令行用胶片模拟冲洗一张 RAW，再在窗口里打开它。
# 六个系统同时跑，任何一个失败或导出的图片不一致都以非 0 退出。
# 用法：check-package.sh <AppImage> [RAW 照片]。需要 podman（不用 root）和 python3。
# 第一次要下载系统镜像并装包；装好的镜像留给下次用，不要时运行 podman rmi rawlab-check-{ubuntu22,ubuntu24,ubuntu26,debian12,debian,fedora}。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PACKAGE="$(realpath "${1:?usage: check-package.sh <AppImage> [photo]}")"
PHOTO="$(realpath "${2:-$ROOT/lutools/tests/fixtures/bayer-demosaic.dng}")"
for file in "$PACKAGE" "$PHOTO"; do
    [[ -f "$file" ]] || { echo "no such file: $file" >&2; exit 2; }
done
for tool in podman python3; do
    command -v "$tool" >/dev/null || { echo "$tool is not installed" >&2; exit 2; }
done

# 只装 make_appdir.py 的 SYSTEM_LIBS 里那些要靠系统提供的库，加上 Xvfb 和一种字体。
# 这里多装别的库，会掩盖包里漏带的库，也会掩盖桌面默认没有的库：Ubuntu 26.04 就不预装 libOpenGL.so.0。
APT="apt-get update -q && apt-get install -yq --no-install-recommends xvfb xauth libegl1 libgles2 libgl1-mesa-dri \
libgl1 libx11-6 libx11-xcb1 libxcb1 libsm6 libice6 libfontconfig1 libfreetype6 libdbus-1-3 \
libwayland-client0 fonts-dejavu-core"
DNF="dnf -yq install xorg-x11-server-Xvfb xorg-x11-xauth which mesa-libEGL mesa-libGL mesa-dri-drivers libglvnd-gles \
libX11 libX11-xcb libxcb libSM libICE fontconfig freetype dbus-libs libwayland-client dejavu-sans-fonts"
SYSTEMS=(ubuntu22 ubuntu24 ubuntu26 debian12 debian fedora)
declare -A BASE=([ubuntu22]=docker.io/library/ubuntu:22.04 [ubuntu24]=docker.io/library/ubuntu:24.04
                 [ubuntu26]=docker.io/library/ubuntu:26.04 [debian12]=docker.io/library/debian:12
                 [debian]=docker.io/library/debian:13 [fedora]=registry.fedoraproject.org/fedora:43)
declare -A INSTALL=([ubuntu22]="$APT" [ubuntu24]="$APT" [ubuntu26]="$APT"
                    [debian12]="$APT" [debian]="$APT" [fedora]="$DNF")

WORK="$(mktemp -d)"
cleanup() {
    podman rm --force --ignore --time 0 "${SYSTEMS[@]/#/rawlab-check-$$-}" >/dev/null 2>&1 || true
    rm -rf "$WORK"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# 配方版本取文档里支持胶片模拟的最新一版。
schema="$(grep -l film_emulsion "$ROOT"/lutools/docs/edit-json-v*.schema.json | sed 's/.*-v\([0-9]*\)\.schema\.json/\1/' | sort -n | tail -1)"
photo="/photo.${PHOTO##*.}"
# 导出 LZW 压缩的 TIFF：PNG 用系统的 zlib 压缩，Fedora 的 zlib 不同，像素一样文件也不一样。
cat > "$WORK/recipe.json" <<JSON
{"schema_version": $schema, "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
 "input": {"type": "raw", "path": "$photo"},
 "edits": {"exposure": {"mode": "preview", "ev": 0.3}, "film_emulsion": {"enabled": true, "stock": "Portra 400"}},
 "output": {"path": "/out/film.tif", "color_space": "srgb", "format": "tiff", "tiff_compression": "lzw"}}
JSON
# 容器里没有 FUSE，所以解包运行。
cat > "$WORK/run.sh" <<'SH'
set -e
. /etc/os-release
echo "$PRETTY_NAME, $(ldd --version 2>&1 | head -1)"
export HOME=/tmp RAWLAB_DATA_DIR=/tmp/data LANG=C.UTF-8 LIBGL_ALWAYS_SOFTWARE=1 QT_QPA_PLATFORM=xcb
sed 's/"enabled": true/"enabled": false/; s/film\.tif/plain.tif/' /recipe.json > /tmp/plain.json
for recipe in /recipe.json /tmp/plain.json; do
    /RawLab.AppImage --appimage-extract-and-run --cli --recipe "$recipe" --json
done
xvfb-run -a -s "-screen 0 1920x1080x24" /RawLab.AppImage --appimage-extract-and-run --open "$1" --smoke /out/window.png \
    > /out/window.log 2>&1 || { cat /out/window.log; echo "the window failed"; exit 1; }
SH

check() {
    local system="$1" out="$WORK/$1"
    mkdir "$out"
    podman build -q -t "rawlab-check-$system" - > "$out/build.log" 2>&1 <<EOF || { cat "$out/build.log"; return 1; }
FROM ${BASE[$system]}
RUN ${INSTALL[$system]}
EOF
    podman run --rm --name "rawlab-check-$$-$system" --timeout 300 \
        -v "$PACKAGE:/RawLab.AppImage:ro" -v "$PHOTO:$photo:ro" -v "$WORK/recipe.json:/recipe.json:ro" \
        -v "$WORK/run.sh:/run.sh:ro" -v "$out:/out" "rawlab-check-$system" sh /run.sh "$photo"
    # 包里缺胶片数据时，核心照样导出成功，只是没有胶片效果，所以再和不带胶片的一张比。
    if cmp -s "$out/film.tif" "$out/plain.tif"; then
        echo "the film simulation did not change the picture"
        return 1
    fi
    python3 "$ROOT/RawLabLinux/tests/check_smoke_screenshot.py" "$out/window.png" --background 1c1c1e --expect-photo
    echo passed
}

declare -A jobs
for system in "${SYSTEMS[@]}"; do
    { check "$system" 2>&1 | sed "s/^/[$system] /"; } &
    jobs[$system]=$!
done
failed=()
for system in "${SYSTEMS[@]}"; do
    wait "${jobs[$system]}" || failed+=("$system")
done
if ((${#failed[@]})); then
    echo "the package does not work on: ${failed[*]}" >&2
    exit 1
fi

cd "$WORK"
sha256sum -- */film.tif
if [[ "$(sha256sum -- */film.tif | cut -d' ' -f1 | sort -u | wc -l)" != 1 ]]; then
    echo "the exported pictures differ between the systems" >&2
    exit 1
fi
echo "package check passed: $(basename "$PACKAGE")"
