#!/usr/bin/env bash
set -euo pipefail
export PATH="$PATH:/sbin:/usr/sbin"

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
BUILD_DIR="${RAWLAB_LINUX_BUILD_DIR:-$ROOT/.cache/tmp/linux-headless-build}"
SRC_DIR="$BUILD_DIR/raw-sources"
CACHE_DIR="${RAWLAB_SOURCE_ARCHIVE_CACHE:-$ROOT/.cache/shared}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

mkdir -p "$BUILD_DIR" "$SRC_DIR"

eval "$(python3 "$ROOT/lutools/cmake/libraw/manifest.py" --shell)"

verify_sha256() {
    local file="$1" sha256="$2"
    [[ -f "$file" && ! -L "$file" ]] && echo "$sha256  $file" | sha256sum -c - >/dev/null 2>&1
}

fetch_archive() {
    local archive="$1"
    local sha256="$2"
    local url="$3"
    local dest="$BUILD_DIR/archives/$archive"
    local tmp="$dest.tmp.$$"
    mkdir -p "$(dirname "$dest")"
    rm -f "$tmp"
    if ! verify_sha256 "$dest" "$sha256"; then
        rm -f "$dest"
        if [[ -n "$CACHE_DIR" ]] && verify_sha256 "$CACHE_DIR/$archive" "$sha256"; then
            cp -f "$CACHE_DIR/$archive" "$tmp" && mv -f "$tmp" "$dest"
        elif [[ -n "$CACHE_DIR" ]] && verify_sha256 "$CACHE_DIR/macos-sources/$archive" "$sha256"; then
            cp -f "$CACHE_DIR/macos-sources/$archive" "$tmp" && mv -f "$tmp" "$dest"
        else
            if [[ -n "$CACHE_DIR" && -w "$CACHE_DIR" && ( -f "$CACHE_DIR/$archive" || -L "$CACHE_DIR/$archive" ) ]]; then
                rm -f "$CACHE_DIR/$archive"
            fi
            if ! curl -fL --retry 3 "$url" -o "$tmp" || ! echo "$sha256  $tmp" | sha256sum -c -; then
                rm -f "$tmp"
                return 1
            fi
            mv -f "$tmp" "$dest"
        fi
    fi
    echo "$sha256  $dest" | sha256sum -c -
    if [[ -n "$CACHE_DIR" && -d "$CACHE_DIR" && -w "$CACHE_DIR" ]] && ! verify_sha256 "$CACHE_DIR/$archive" "$sha256"; then
        if [[ ! -d "$CACHE_DIR/$archive" || -L "$CACHE_DIR/$archive" ]]; then
            [[ -L "$CACHE_DIR/$archive" ]] && rm -f "$CACHE_DIR/$archive"
            cp -f "$dest" "$CACHE_DIR/$archive.tmp.$$" && mv -f "$CACHE_DIR/$archive.tmp.$$" "$CACHE_DIR/$archive"
        fi
    fi
}

fetch_archive "$RAWLAB_LIBRAW_ARCHIVE" "$RAWLAB_LIBRAW_SHA256" "$RAWLAB_LIBRAW_URL"
fetch_archive "$RAWLAB_LIBRAW_CMAKE_ARCHIVE" "$RAWLAB_LIBRAW_CMAKE_SHA256" "$RAWLAB_LIBRAW_CMAKE_URL"

patch_inputs=("$ROOT/lutools/cmake/patch-libraw.cmake" "$ROOT/lutools/cmake/libraw/manifest.py")
[[ -f "$ROOT/lutools/cmake/libraw/manifest.json" ]] && patch_inputs+=("$ROOT/lutools/cmake/libraw/manifest.json")
[[ -f "$ROOT/lutools/third_party/rawspeed-camera-calibration.inc" ]] && \
    patch_inputs+=("$ROOT/lutools/third_party/rawspeed-camera-calibration.inc")
for patch_part in "$ROOT/lutools/cmake/libraw-"*.cmake \
                  "$ROOT/lutools/third_party/nikon_he/"* \
                  "$ROOT/lutools/third_party/libraw/"*; do
    [[ -f "$patch_part" ]] && patch_inputs+=("$patch_part")
done
patch_stamp="$(sha256sum "${patch_inputs[@]}" | LC_ALL=C sort | sha256sum | awk '{print $1}')"
if [[ "$(cat "$SRC_DIR/$RAWLAB_LIBRAW_DIRECTORY/.rawlab-patched" 2>/dev/null || true)" != "$patch_stamp" ]]; then
    rm -rf "${SRC_DIR:?}/$RAWLAB_LIBRAW_DIRECTORY" "${SRC_DIR:?}/$RAWLAB_LIBRAW_CMAKE_DIRECTORY" "$BUILD_DIR/core/raw-dependencies"
    tar -xmf "$BUILD_DIR/archives/$RAWLAB_LIBRAW_ARCHIVE" -C "$SRC_DIR"
    tar -xmf "$BUILD_DIR/archives/$RAWLAB_LIBRAW_CMAKE_ARCHIVE" -C "$SRC_DIR"
    cmake -DLIBRAW_SOURCE_DIR="$SRC_DIR/$RAWLAB_LIBRAW_DIRECTORY" \
        -P "$ROOT/lutools/cmake/patch-libraw.cmake"
    printf '%s\n' "$patch_stamp" > "$SRC_DIR/$RAWLAB_LIBRAW_DIRECTORY/.rawlab-patched"
fi

export RAWLAB_SOURCE_ARCHIVE_CACHE="$CACHE_DIR"

CMAKE_ARGS=(
    -S "$ROOT/lutools"
    -B "$BUILD_DIR/core"
    -G Ninja
    -DCMAKE_BUILD_TYPE=Release
    -DBUILD_TESTING=ON
    -DBUILD_CLI=ON
    -DBUILD_SHARED_LIB=ON
    -DSONY2FUJI_ENABLE_GPU=ON
    -DSONY2FUJI_REQUIRE_GLES=ON
    -DSONY2FUJI_ENABLE_X3F=ON
    -DSONY2FUJI_BUILD_RAW_DEPS=ON
    -DLIBRAW_PATH="$SRC_DIR/$RAWLAB_LIBRAW_DIRECTORY"
    -DLIBRAW_CMAKE_SOURCE_DIR="$SRC_DIR/$RAWLAB_LIBRAW_CMAKE_DIRECTORY"
    -DSONY2FUJI_BUILD_TIFF_DEPS=ON
    -DSONY2FUJI_ENABLE_LENSFUN=ON
    -DSONY2FUJI_ENABLE_CHROMA_DENOISE=ON
    -DSONY2FUJI_ENABLE_WAVELET_DENOISE=ON
    -DSONY2FUJI_BUILD_DENOISE_DEPS=ON
)

if [[ -n "${RAWLAB_HDR_SOURCE_CACHE:-}" ]]; then
    CMAKE_ARGS+=(-DRAWLAB_HDR_SOURCE_CACHE="$RAWLAB_HDR_SOURCE_CACHE")
fi
# 带 AI 降噪构建：目录来自 RawLabLinux/Packaging/fetch-ai-runtime.sh。
# 构建目录会重复使用，所以每次都明确开或关，并清掉上次找到的库。
if [[ -n "${RAWLAB_ONNXRUNTIME_ROOT:-}" ]]; then
    CMAKE_ARGS+=(-U "RAWLAB_ORT_*" -DSONY2FUJI_ENABLE_AI_DENOISE=ON -DONNXRUNTIME_ROOT="$RAWLAB_ONNXRUNTIME_ROOT")
else
    CMAKE_ARGS+=(-DSONY2FUJI_ENABLE_AI_DENOISE=OFF)
fi
if [[ -n "${RAWLAB_CARGO_HOME:-}" ]]; then
    export CARGO_HOME="$RAWLAB_CARGO_HOME"
fi

cmake "${CMAKE_ARGS[@]}"
cmake --build "$BUILD_DIR/core" -j "$JOBS"

RAWLAB_ALLOW_SOFTWARE_GLES=1 ctest --test-dir "$BUILD_DIR/core" \
    -R '^(gles_shader|analog_engine_gles_parity|photo_spatial_gpu|spot_heal_gpu|local_masks_gpu|gpu_gles_hdr|gpu_gles_binding_order_.*|gpu_gles_lut_.*|perf_invariants|mobile_memory_budget|gui_store|x3f_.*)$' \
    --no-tests=error \
    --output-on-failure

RAWLAB_ALLOW_SOFTWARE_GLES=1 ctest --test-dir "$BUILD_DIR/core" \
    -LE '^(external_raw|large_photo|ai_model|directml)$' \
    -j "$JOBS" \
    --no-tests=error \
    --output-on-failure

CLI="$BUILD_DIR/core/bin/sony2fuji"
if [[ ! -x "$CLI" ]]; then
    CLI="$BUILD_DIR/core/sony2fuji"
fi
FIXTURE="$ROOT/lutools/tests/fixtures/bayer-demosaic.dng"
PARITY_DIR="$BUILD_DIR/cli-parity"
rm -rf "$PARITY_DIR"
mkdir -p "$PARITY_DIR"

"$CLI" "$FIXTURE" -o "$PARITY_DIR/cpu.png" --no-lut --gpu off
"$CLI" "$FIXTURE" -o "$PARITY_DIR/gpu.png" --no-lut --gpu force

python3 - "$PARITY_DIR/cpu.png" "$PARITY_DIR/gpu.png" <<'PY'
import struct, sys, zlib

def read_png_rgb(path):
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos = 8
    idat = bytearray()
    width = height = bit_depth = color_type = 0
    while pos < len(data):
        length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height, bit_depth, color_type = struct.unpack(">IIBB", chunk[:10])
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    assert bit_depth in (8, 16) and color_type in (2, 6), (bit_depth, color_type)
    channels = 3 if color_type == 2 else 4
    bps = bit_depth // 8
    bpp = channels * bps
    raw = zlib.decompress(bytes(idat))
    stride = width * bpp
    out = bytearray(height * stride)
    src = 0
    for y in range(height):
        ftype = raw[src]
        src += 1
        row_start = y * stride
        for x in range(stride):
            v = raw[src]
            src += 1
            a = out[row_start + x - bpp] if x >= bpp else 0
            b = out[row_start - stride + x] if y > 0 else 0
            c = out[row_start - stride + x - bpp] if (y > 0 and x >= bpp) else 0
            if ftype == 1:
                v = (v + a) & 0xFF
            elif ftype == 2:
                v = (v + b) & 0xFF
            elif ftype == 3:
                v = (v + ((a + b) >> 1)) & 0xFF
            elif ftype == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                v = (v + pr) & 0xFF
            out[row_start + x] = v
    if bit_depth == 16:
        samples = struct.unpack(f">{width * height * channels}H", bytes(out))
        return width, height, bit_depth, channels, samples
    return width, height, bit_depth, channels, list(out)

w1, h1, bd1, ch1, p1 = read_png_rgb(sys.argv[1])
w2, h2, bd2, ch2, p2 = read_png_rgb(sys.argv[2])
assert (w1, h1, bd1, ch1) == (w2, h2, bd2, ch2), ((w1, h1, bd1, ch1), (w2, h2, bd2, ch2))
max_raw = max(abs(a - b) for a, b in zip(p1, p2))
max_dn = (max_raw / 257.0) if bd1 == 16 else float(max_raw)
print(f"Linux CLI CPU vs GLES 3.1 parity: {w1}x{h1} {bd1}-bit max_raw={max_raw} ({max_dn:.4f} DN)")
assert max_dn <= 2.0, f"CPU vs GLES max_dn={max_dn:.4f} exceeds 2.0 DN"
PY
