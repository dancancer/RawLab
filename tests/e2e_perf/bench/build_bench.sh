#!/bin/bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
OUT_DIR="${RAWLAB_E2E_BENCH_BIN_DIR:-$ROOT/.cache/tmp/e2e_perf_bin}"
mkdir -p "$OUT_DIR"

source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_native_env

PKG_LIBS=($(pkg-config --libs libraw_r rawlab-dng-sdk opencv4 wavelib lensfun libtiff-4))

echo "[build_bench] Compiling rawlab_perf_driver -> $OUT_DIR/rawlab_perf_driver"
rawlab_mac_clangxx -std=c++17 -O2 \
    -I"$ROOT/lutools/include" \
    -I"$ROOT/lutools/third_party" \
    "$ROOT/tests/e2e_perf/bench/rawlab_perf_driver.cpp" \
    "${CORE_LINK[@]}" \
    "${PKG_LIBS[@]}" \
    -lc++ -lz -framework AppKit -framework ImageIO -framework IOSurface -framework Metal -framework MetalKit -framework Foundation \
    -o "$OUT_DIR/rawlab_perf_driver"

echo "[build_bench] Compiling denoise_cache_benchmark (with -include shim, source unmodified) -> $OUT_DIR/denoise_cache_benchmark"
rawlab_mac_clangxx -std=c++17 -O2 \
    -include "$ROOT/lutools/include/sony2fuji/ffi/sony2fuji_c.h" \
    -I"$ROOT/lutools/include" \
    -I"$ROOT/lutools/src" \
    -I"$ROOT/lutools/third_party" \
    "$ROOT/lutools/tests/denoise_cache_benchmark.cpp" \
    "${CORE_LINK[@]}" \
    "${PKG_LIBS[@]}" \
    -lc++ -lz -framework AppKit -framework ImageIO -framework IOSurface -framework Metal -framework MetalKit -framework Foundation \
    -o "$OUT_DIR/denoise_cache_benchmark"

CLIPPING_FLAG=""
if grep -q 'includeClipping:' "$ROOT/RawLabMac/Sources/Rendering/Engine.swift"; then
    CLIPPING_FLAG="-DRAWLAB_HAS_CLIPPING_FLAG"
fi

echo "[build_bench] Compiling MacPerfBench.swift -> $OUT_DIR/mac_perf_bench"
rawlab_mac_compile_native render-engine "$OUT_DIR/swiftpm" "$OUT_DIR/mac_perf_bench" -- \
    ${CLIPPING_FLAG:+$CLIPPING_FLAG} \
    "$ROOT/RawLabMac/Sources/Export/BatchExportModel.swift" \
    "$ROOT/RawLabMac/Sources/Library/FileLibrary.swift" \
    "$ROOT/tests/e2e_perf/bench/MacPerfBench.swift"

echo "[build_bench] Done: $OUT_DIR"
