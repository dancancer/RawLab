#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
cmp "$ROOT/Shared/master-recipes.json" "${1:-$ROOT/build/RawLab Mac.app}/Contents/Resources/master-recipes.json"
APP="${1:-$ROOT/build/RawLab Mac.app}"
cmp "$ROOT/lutools/third_party/nlohmann/LICENSE.MIT" "$APP/Contents/Resources/Licenses/nlohmann-JSON-MIT.txt"
cmp "$ROOT/lutools/third_party/pugixml/LICENSE.md" "$APP/Contents/Resources/Licenses/pugixml/LICENSE.md"
for name in README.md LICENSE.LGPL-2.1; do
    cmp "$ROOT/lutools/third_party/nikon_he/$name" "$APP/Contents/Resources/Licenses/nikon-he/$name"
done
cmp "$ROOT/Shared/BundledLooks/catalog.json" "$APP/Contents/Resources/bundled-looks.json"
cmp "$ROOT/Shared/ai-models/catalog.json" "$APP/Contents/Resources/ai-model-catalog.json"
if [ "${RAWLAB_RELEASE:-0}" = 1 ] && [ -e "$APP/Contents/Resources/AI/DualDn" ]; then
    echo "FAIL: release app must not bundle AI models: $APP/Contents/Resources/AI/DualDn" >&2; exit 1
fi
for asset in "$ROOT"/Shared/BundledLooks/*.cube; do
    cmp "$asset" "$APP/Contents/Resources/LUTs/$(basename "$asset")"
done
cmp "$ROOT/RawLabMac/Resources/FilmIcons/ektar-100-phuket.png" "$APP/Contents/Resources/FilmIcons/ektar-100-phuket.png"
for asset in "$ROOT"/Shared/BundledLooks/Artwork/*.png; do
    cmp "$asset" "$APP/Contents/Resources/FilmIcons/$(basename "$asset")"
done
cmp "$ROOT/Shared/BundledLooks/NOTICE.md" "$APP/Contents/Resources/Licenses/Bundled-Looks.md"
for language in en zh-Hans de fr ja es; do
    cmp "$ROOT/RawLabMac/Resources/$language.lproj/Localizable.strings" "$APP/Contents/Resources/$language.lproj/Localizable.strings"
done
export DEVELOPER_DIR="${DEVELOPER_DIR:-/Library/Developer/CommandLineTools}"
for asset in "$ROOT"/RawLabMac/Resources/MasterRecipes/*.cube "$ROOT"/RawLabMac/Resources/MasterRecipeIcons/*.png; do
    directory=$(basename "$(dirname "$asset")")
    cmp "$asset" "$APP/Contents/Resources/$directory/$(basename "$asset")" || {
        echo "FAIL: missing or stale recipe asset $(basename "$asset")"; exit 1;
    }
done
for notice in RawLab-GPL-3.0.txt RawLab-Aliyun-RUM-Exception.txt RawLab-Analog-Exception.txt RawLab-Licensing.md libtiff-LICENSE.md; do
    test -f "$APP/Contents/Resources/Licenses/$notice"
done
cmp "$ROOT/LICENSE-ALIYUN-RUM-EXCEPTION" "$APP/Contents/Resources/Licenses/RawLab-Aliyun-RUM-Exception.txt"
cmp "$ROOT/LICENSE-RAWLAB-ANALOG-EXCEPTION" "$APP/Contents/Resources/Licenses/RawLab-Analog-Exception.txt"
for notice in GLib-COPYING PCRE2-LICENCE proxy-libintl-COPYING zlib-LICENSE; do
    test -f "$APP/Contents/Resources/Licenses/Lensfun/$notice"
done
for notice in libultrahdr/image_io-LICENSE libultrahdr/modp_b64-LICENSE libultrahdr/adobe-hdr-gain-map-NOTICE \
        libspng-LICENSE.txt OpenCV/SoftFloat-COPYING.txt OpenCV/mscr-chi_table_LICENSE.txt OpenCV/zlib-LICENSE \
        OpenCV/contrib-LICENSE OpenCV/guided-filter-LICENSE; do
    test -f "$APP/Contents/Resources/Licenses/$notice"
done
if [ "${RAWLAB_ARCH:-}" = arm64 ]; then
    test -f "$APP/Contents/Resources/Licenses/OpenCV/carotene-LICENSE"
fi
for notice in Adobe-DNG-SDK-LICENSE.txt JPEG-XL-LICENSE.txt Brotli-LICENSE.txt \
        Highway-LICENSE.txt Highway-LICENSE-BSD3.txt skcms-LICENSE.txt; do
    test -f "$APP/Contents/Resources/Licenses/dng-sdk/$notice"
done
if [ -n "${MACOSX_DEPLOYMENT_TARGET:-}" ]; then
    minimum=$(/usr/libexec/PlistBuddy -c 'Print :LSMinimumSystemVersion' "$APP/Contents/Info.plist")
    test "$minimum" = "$MACOSX_DEPLOYMENT_TARGET" || {
        echo "FAIL: app minimum macOS is $minimum, expected $MACOSX_DEPLOYMENT_TARGET"; exit 1;
    }
fi
CLI="$APP/Contents/MacOS/sony2fuji"
test -x "$CLI" || { echo "FAIL: missing bundled CLI executable: $CLI"; exit 1; }
for binary in "$APP/Contents/MacOS/RawLabMac" "$CLI" "$APP"/Contents/Frameworks/*.dylib; do
    if [ -n "${RAWLAB_ARCH:-}" ]; then
        test "$(lipo -archs "$binary")" = "$RAWLAB_ARCH" || {
            echo "FAIL: unexpected architecture in $binary"; exit 1;
        }
    fi
    if [ -n "${MACOSX_DEPLOYMENT_TARGET:-}" ]; then
        # 新式 LC_BUILD_VERSION 写 minos；RUM SDK 的 x86_64 库只有旧式 LC_VERSION_MIN_MACOSX
        minimum=$(xcrun vtool -show-build "$binary" | awk '
            $1 == "cmd" { cmd = $2 }
            cmd == "LC_BUILD_VERSION" && $1 == "minos" { print $2; exit }
            cmd == "LC_VERSION_MIN_MACOSX" && $1 == "version" { print $2; exit }')
        awk -v actual="$minimum" -v target="$MACOSX_DEPLOYMENT_TARGET" 'BEGIN {
            if (actual == "") exit 1;
            split(actual, a, "."); split(target, t, ".");
            for (i = 1; i <= 3; i++) {
                if (a[i] + 0 < t[i] + 0) exit 0;
                if (a[i] + 0 > t[i] + 0) exit 1;
            }
        }' || { echo "FAIL: $binary requires macOS $minimum, expected <= $MACOSX_DEPLOYMENT_TARGET"; exit 1; }
    fi
    while IFS= read -r dependency; do
        case "$dependency" in
            /System/*|/usr/lib/*) ;;
            @rpath/*)
                test -f "$APP/Contents/Frameworks/${dependency#@rpath/}" || {
                    echo "FAIL: missing bundled dependency $dependency"; exit 1;
                }
                ;;
            *) echo "FAIL: external dependency $dependency in $binary"; exit 1 ;;
        esac
    done < <(otool -L "$binary" | awk 'NR>1 {print $1}')
    while IFS= read -r rpath; do
        case "$rpath" in
            /System/*|/usr/lib/*|@*) ;;
            /*) echo "FAIL: external runtime search path $rpath in $binary"; exit 1 ;;
        esac
    done < <(otool -l "$binary" | awk '
        $1 == "cmd" && $2 == "LC_RPATH" { rpath = 1; next }
        rpath && $1 == "path" {
            sub(/^[[:space:]]*path /, ""); sub(/ \(offset [0-9]+\)$/, ""); print; rpath = 0
        }')
    codesign --verify --strict "$binary"
done
if otool -L "$CLI" | awk 'NR>1 {print $1}' | grep -q '^@rpath/'; then
    otool -l "$CLI" | awk '
        $1 == "cmd" && $2 == "LC_RPATH" { rpath = 1; next }
        rpath && $1 == "path" {
            sub(/^[[:space:]]*path /, ""); sub(/ \(offset [0-9]+\)$/, "");
            if ($0 == "@executable_path/../Frameworks") found = 1
            rpath = 0
        }
        END { exit(found ? 0 : 1) }' || {
        echo "FAIL: $CLI is missing @executable_path/../Frameworks rpath"; exit 1;
    }
fi
expected_cli_version="$(python3 - "$ROOT/Shared/version.json" <<'PY'
import json, sys
data = json.load(open(sys.argv[1], encoding="utf-8"))
print(f"RawLab {data['version']} (build {data['build']})")
PY
)"
host_arch="$(uname -m)"
cli_arch="${RAWLAB_ARCH:-$(lipo -archs "$CLI")}"
can_run_cli=0
if [ "$cli_arch" = "$host_arch" ]; then
    can_run_cli=1
elif [ "$host_arch" = arm64 ] && [ "$cli_arch" = x86_64 ] && /usr/bin/arch -x86_64 /usr/bin/true 2>/dev/null; then
    can_run_cli=1
fi
if [ "$can_run_cli" = 1 ]; then
    actual_cli_version="$(env -u DYLD_LIBRARY_PATH -u DYLD_FALLBACK_LIBRARY_PATH -u DYLD_FRAMEWORK_PATH -u DYLD_INSERT_LIBRARIES \
        HOME=/var/empty CFFIXED_USER_HOME=/var/empty "$CLI" --version | awk 'NR == 1 { print; exit }')"
    test "$actual_cli_version" = "$expected_cli_version" || {
        echo "FAIL: bundled CLI version is '${actual_cli_version}', expected '${expected_cli_version}'"; exit 1;
    }
fi
codesign --verify --deep --strict "$APP"
bash "$ROOT/RawLabMac/tests/updates/sparkle-bundle.sh" "$APP"
if [ -n "${RAWLAB_RUM_EXPECTED:-}" ]; then
    linked=0
    otool -L "$APP/Contents/MacOS/RawLabMac" | grep -F '@rpath/libalibabacloud_rum.dylib' >/dev/null && linked=1
    for lib in libalibabacloud_rum.dylib libcurl.dylib; do
        present=0; [ -f "$APP/Contents/Frameworks/$lib" ] && present=1
        test "$present" = "$RAWLAB_RUM_EXPECTED" || { echo "FAIL: $lib presence $present, expected $RAWLAB_RUM_EXPECTED"; exit 1; }
    done
    test "$linked" = "$RAWLAB_RUM_EXPECTED" || { echo "FAIL: RUM SDK link state $linked, expected $RAWLAB_RUM_EXPECTED"; exit 1; }
    test -f "$APP/Contents/Resources/Licenses/libcurl-COPYING.txt"
fi
cmp "$ROOT/RawLabMac/Resources/ThirdPartyNotices.md" "$APP/Contents/Resources/Licenses/ThirdPartyNotices.md"
cmp "$ROOT/Shared/AnalogAssets/film_pack_v4.rfilm" "$APP/Contents/Resources/AnalogAssets/film_pack_v4.rfilm"
cmp "$ROOT/Shared/AnalogAssets/diffusion_catalog.roptics" "$APP/Contents/Resources/AnalogAssets/diffusion_catalog.roptics"
if [ -e "$APP/Contents/Resources/AnalogAssets/film_pack_v3.rfilm" ]; then
    echo "FAIL: bundle must not contain legacy film_pack_v3.rfilm: $APP/Contents/Resources/AnalogAssets/film_pack_v3.rfilm" >&2; exit 1
fi
if [ -e "$APP/Contents/Frameworks/librawlab_analog.dylib" ]; then
    echo "FAIL: bundle must not contain a separate Analog engine library" >&2; exit 1
fi
# 打包产物不应包含头文件、modulemap、编译中间文件，主程序与命令行二进制不应残留编译机路径。
python3 - "$APP" "$ROOT" "${RAWLAB_CI_CACHE_HIT:-}" <<'PY'
from pathlib import Path
import os, re, sys

app = Path(sys.argv[1])
repo_root = Path(sys.argv[2]).resolve()
cache_hit = sys.argv[3] == "true"
bad_ext = {".h", ".hpp", ".modulemap", ".a", ".o"}
leftovers = []
for p in app.rglob("*"):
    rel = p.relative_to(app)
    parts = set(rel.parts)
    if p.name in ("Headers", "PrivateHeaders", "Modules") and "Sparkle.framework" in parts:
        leftovers.append(str(rel))
    elif not p.is_symlink() and p.is_file() and p.suffix.lower() in bad_ext:
        leftovers.append(str(rel))
if leftovers:
    sys.exit("FAIL: bundle contains non-runtime development files: " + ", ".join(sorted(leftovers)[:10]))

path_re = re.compile(rb"(?:/Users|/Volumes|/home)/[A-Za-z0-9._/@+\-]+")
current_prefixes = tuple(
    p for p in (
        str(repo_root),
        os.environ.get("RAWLAB_BUILD_DIR", ""),
        os.environ.get("CARGO_HOME", ""),
        os.environ.get("RUSTUP_HOME", ""),
    ) if p
)
for rel_bin in ("Contents/MacOS/RawLabMac", "Contents/MacOS/sony2fuji"):
    binary = app / rel_bin
    hits = sorted({m.group(0).decode("ascii", "ignore") for m in path_re.finditer(binary.read_bytes())})
    if cache_hit:
        # 复用预编译依赖缓存时（如旧缓存中的静态 libtiff.a），只忽略外部依赖目录路径，仍严禁当前构建树/工具链路径。
        hits = [h for h in hits if any(h.startswith(pref) for pref in current_prefixes) or "/build/macos-deps/" not in h]
    if hits:
        sys.exit(f"FAIL: {rel_bin} embeds build-machine paths: " + ", ".join(hits[:5]))
PY
echo 'PASS: all non-system dynamic dependencies are bundled and signed'
