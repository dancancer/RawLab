#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
FRAMEWORK="${1:-$ROOT/build-ios/sony2fuji.xcframework}"
libraw_env="$(python3 "$ROOT/cmake/libraw/manifest.py" --shell)"
eval "$libraw_env"

for slice in ios-arm64 ios-arm64_x86_64-simulator; do
    binary="$FRAMEWORK/$slice/sony2fuji.framework/sony2fuji"
    test -f "$binary"
    for marker in "$RAWLAB_LIBRAW_TAG" GFX100RF 'EOS R6 Mark III'; do
        if ! strings "$binary" | grep -F "$marker" >/dev/null; then
            echo "FAIL: $slice is missing patched LibRaw marker: $marker" >&2
            exit 1
        fi
    done
    test -f "$(dirname "$binary")/Lensfun/mil-sony.xml"
    lens_xml=("$(dirname "$binary")/Lensfun/"*.xml)
    if [ "$(find "$(dirname "$binary")/Lensfun" -type f -name '*.xml' | wc -l)" -ne "${#lens_xml[@]}" ]; then
        echo "FAIL: $slice Lensfun database must be a flat XML snapshot" >&2
        exit 1
    fi
    for notice in lgpl-3.0.txt database-CC-BY-SA-3.0.txt GLib-COPYING PCRE2-LICENCE proxy-libintl-COPYING; do
        test -f "$(dirname "$binary")/Licenses/lensfun/$notice"
    done
    nm -gU "$binary" | grep -F '_sony2fuji_session_set_lens_correction' >/dev/null
    nm -gU "$binary" | grep -F '_sony2fuji_session_set_hdr_progress_callback' >/dev/null
    for symbol in session_set_x3f_mode session_x3f_error x3f_available analog_available; do
        nm -gU "$binary" | grep -F "_sony2fuji_$symbol" >/dev/null
    done
    # A6: framework must carry verified Shared/AnalogAssets v4/v3 files and never legacy v3.
    cmp "$ROOT/../Shared/AnalogAssets/film_pack_v4.rfilm" "$(dirname "$binary")/AnalogAssets/film_pack_v4.rfilm"
    cmp "$ROOT/../Shared/AnalogAssets/diffusion_catalog.roptics" "$(dirname "$binary")/AnalogAssets/diffusion_catalog.roptics"
    if [ -e "$(dirname "$binary")/AnalogAssets/film_pack_v3.rfilm" ]; then
        echo "FAIL: $slice framework must not contain legacy film_pack_v3.rfilm" >&2
        exit 1
    fi
    dependencies="$(otool -L "$binary")"
    if printf '%s\n' "$dependencies" | sed -n '/^[[:space:]]/p' | grep -Ev '(@rpath/sony2fuji.framework/sony2fuji|/usr/lib/|/System/Library/)' | grep .; then
        echo "FAIL: $slice has a non-system runtime dependency" >&2
        exit 1
    fi
    for notice in LibRaw-COPYRIGHT LibRaw-LICENSE.CDDL LibRaw-LICENSE.LGPL \
        rawspeed-camera-calibration.inc Adobe-DNG-SDK-LICENSE.txt nlohmann-JSON-MIT.txt libtiff-LICENSE.md ThirdPartyNotices.md \
        RawLab-GPL-3.0.txt RawLab-Aliyun-RUM-Exception.txt RawLab-Licensing.md \
        LibRaw-X3F-BSD.txt X3F-Dependencies.txt x3f-rust/COPYRIGHT-library.html libjpeg-turbo/LICENSE.md libjpeg-turbo/README.ijg \
        libultrahdr/image_io-LICENSE libultrahdr/modp_b64-LICENSE libultrahdr/adobe-hdr-gain-map-NOTICE libspng-LICENSE.txt \
        pugixml/LICENSE.md \
        OpenCV/SoftFloat-COPYING.txt OpenCV/mscr-chi_table_LICENSE.txt OpenCV/contrib-LICENSE OpenCV/guided-filter-LICENSE; do
        test -f "$(dirname "$binary")/Licenses/$notice"
    done
    cmp "$ROOT/../LICENSE-ALIYUN-RUM-EXCEPTION" "$(dirname "$binary")/Licenses/RawLab-Aliyun-RUM-Exception.txt"
    cmp "$ROOT/platform/ios/ThirdPartyNotices.md" "$(dirname "$binary")/Licenses/ThirdPartyNotices.md"
    cmp "$ROOT/third_party/nlohmann/LICENSE.MIT" "$(dirname "$binary")/Licenses/nlohmann-JSON-MIT.txt"
    cmp "$ROOT/third_party/pugixml/LICENSE.md" "$(dirname "$binary")/Licenses/pugixml/LICENSE.md"
    for name in README.md LICENSE.LGPL-2.1; do
        cmp "$ROOT/third_party/nikon_he/$name" "$(dirname "$binary")/Licenses/nikon-he/$name"
    done
    nm -gU "$binary" | grep -F '_sony2fuji_compile_dcp' >/dev/null
    nm -gU "$binary" | grep -E ' _sony2fuji_compile_hdr_camera_dcp$' >/dev/null
    nm -gU "$binary" | grep -F '_sony2fuji_release_blob' >/dev/null
    for symbol in probe decode decode_with_session probe_camera_raw probe_camera_profile decode_camera_raw camera_ai_key decode_camera_raw_with_ai \
        probe_proraw decode_proraw export_proraw render export_jpeg export_jpeg_with_session export_heif_with_session export_sdr export_sdr_with_session export_stream export_tiled release_pair; do
        nm -gU "$binary" | grep -E " _sony2fuji_hdr_${symbol}$" >/dev/null
    done
    for symbol in inspect_file inspect_bytes convert_enhanced_profile_file convert_enhanced_profile_bytes; do
        nm -gU "$binary" | grep -E " _sony2fuji_xmp_${symbol}$" >/dev/null
    done
    for header in sony2fuji_c.h sony2fuji_hdr.h; do
        cmp "$ROOT/include/sony2fuji/ffi/$header" "$(dirname "$binary")/Headers/$header"
    done
    for notice in LICENSE LICENSE-APACHE LICENSE-MIT; do
        test -f "$(dirname "$binary")/Licenses/libultrahdr/$notice"
    done
    dng_licenses="$(dirname "$binary")/Licenses/dng-sdk"
    test -d "$dng_licenses"
    for notice in Adobe-DNG-SDK-LICENSE.txt JPEG-XL-LICENSE.txt Brotli-LICENSE.txt \
        Highway-LICENSE.txt Highway-LICENSE-BSD3.txt skcms-LICENSE.txt; do
        test -f "$dng_licenses/$notice"
    done
done
lipo "$FRAMEWORK/ios-arm64/sony2fuji.framework/sony2fuji" -verify_arch arm64
for arch in arm64 x86_64; do
    lipo "$FRAMEWORK/ios-arm64_x86_64-simulator/sony2fuji.framework/sony2fuji" -verify_arch "$arch"
done

verify_ios_release_embedded_metal() {
    local binary="$1"
    if [ "${RAWLAB_RELEASE:-0}" != 1 ]; then
        return 0
    fi
    if [ ! -f "$binary" ]; then
        echo "FAIL: ios-arm64 release binary missing for MTLB check: $binary" >&2
        return 1
    fi
    python3 - "$binary" "$ROOT/cmake/generate_metal_libraries.py" <<'PY'
import importlib.util
from pathlib import Path
import struct
import sys

binary_path = Path(sys.argv[1])
generator_path = Path(sys.argv[2])

spec = importlib.util.spec_from_file_location("generate_metal_libraries", generator_path)
if spec is None or spec.loader is None:
    sys.stderr.write(f"FAIL: could not load {generator_path}\n")
    sys.exit(1)
generator = importlib.util.module_from_spec(spec)
spec.loader.exec_module(generator)
expected = len(generator.LIBRARY_NAMES)

data = binary_path.read_bytes()
total = len(data)
count = 0
pos = 0
while True:
    pos = data.find(b"MTLB", pos)
    if pos < 0 or pos + 24 > total:
        break
    version_flags = struct.unpack_from("<H", data, pos + 4)[0]
    is_macos = bool(version_flags & 0x8000)
    format_version = version_flags & 0x7FFF
    platform_byte = data[pos + 11]
    # Apple MetalLib header: "MTLB" magic, non-macOS format_version >= 1, optional platform byte
    # (0x80 | PLATFORM_IOS == 0x82 for iphoneos; rejects macOS 0x81 and simulator 0x87),
    # and for v1 a uint64 total blob length >= 88 within the binary.
    platform_ok = (platform_byte & 0x80) == 0 or platform_byte == 0x82
    if not is_macos and 1 <= format_version <= 16 and platform_ok:
        if format_version == 1:
            file_size = struct.unpack_from("<Q", data, pos + 16)[0]
            if 88 <= file_size <= total - pos:
                count += 1
                pos += file_size
                continue
        else:
            count += 1
            pos += 4
            continue
    pos += 4

if count < expected:
    sys.stderr.write(
        f"FAIL: ios-arm64 release binary has {count}/{expected} embedded iOS MTLB blobs "
        f"(RAWLAB_RELEASE=1 requires all precompiled Metal libraries): {binary_path}\n"
    )
    sys.exit(1)
print(f"PASS: ios-arm64 release binary embeds {count}/{expected} iOS MTLB blobs")
PY
}

verify_ios_release_embedded_metal "$FRAMEWORK/ios-arm64/sony2fuji.framework/sony2fuji"
echo "PASS: patched LibRaw, device/simulator slices, licenses and runtime dependencies"
