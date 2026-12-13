#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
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
# 静态链接进应用的第三方代码：libultrahdr 自带的 image_io/modp_b64 与 Adobe 署名，OpenCV 编入的第三方代码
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
for binary in "$APP/Contents/MacOS/RawLabMac" "$APP"/Contents/Frameworks/*.dylib; do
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
codesign --verify --deep --strict "$APP"
bash "$ROOT/RawLabMac/tests/sparkle-bundle.sh" "$APP"
# 使用统计 SDK：带与不带必须和构建方式一致，不能悄悄缺失或混入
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
# RawLab Analog Pro 资产包：Pro 构建必须含完整物理光学/胶片包，纯开源构建不得残留
if [ -n "${RAWLAB_ANALOG_EXPECTED:-}" ]; then
    if [ "$RAWLAB_ANALOG_EXPECTED" = 1 ]; then
        for asset in diffusion_catalog.roptics film_pack_v3.rfilm; do
            test -s "$APP/Contents/Resources/AnalogAssets/$asset" || {
                echo "FAIL: missing or empty Analog asset $asset in $APP" >&2; exit 1
            }
        done
        test -s "$APP/Contents/Frameworks/librawlab_analog.dylib" || {
            echo "FAIL: missing Analog engine library" >&2; exit 1
        }
    else
        if [ -e "$APP/Contents/Resources/AnalogAssets" ]; then
            echo "FAIL: OSS bundle must not contain AnalogAssets: $APP/Contents/Resources/AnalogAssets" >&2; exit 1
        fi
        if [ -e "$APP/Contents/Frameworks/librawlab_analog.dylib" ]; then
            echo "FAIL: OSS bundle must not contain the Analog engine library" >&2; exit 1
        fi
    fi
    # 引擎闭源，主程序里不得带任何引擎符号（引擎只能经动态库加载）
    if nm -gU "$APP/Contents/MacOS/RawLabMac" 2>/dev/null | grep -F '_rawlab_analog_' >/dev/null; then
        echo "FAIL: main binary must not contain Analog engine symbols" >&2; exit 1
    fi
fi
echo 'PASS: all non-system dynamic dependencies are bundled and signed'
