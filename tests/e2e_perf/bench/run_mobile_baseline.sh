#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
COMMON_GIT_DIR="$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)"
MAIN_ROOT="$ROOT"
if [[ -n "$COMMON_GIT_DIR" ]]; then
    MAIN_ROOT="$(dirname "$COMMON_GIT_DIR")"
fi

RUN_ANDROID=1
RUN_IOS=1
JSON_OUT=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --android-only) RUN_IOS=0; shift ;;
        --ios-only) RUN_ANDROID=0; shift ;;
        --json-out) JSON_OUT="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

mkdir -p "$ROOT/.cache/tmp"
export TMPDIR="$ROOT/.cache/tmp"
export RAWLAB_TEST_TMP_DIR="$ROOT/.cache/tmp"

RESULT_DIR="$(mktemp -d "$ROOT/.cache/tmp/mobile-results.XXXXXX")"
EMU_PID=""
SIM_UDID=""
PRIV_ADB_PORT=5039
EMU_PORT=5584

cleanup() {
    if [[ -n "$EMU_PID" ]]; then
        "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "emulator-$EMU_PORT" emu kill >/dev/null 2>&1 || true
        kill "$EMU_PID" >/dev/null 2>&1 || true
        wait "$EMU_PID" >/dev/null 2>&1 || true
        "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" kill-server >/dev/null 2>&1 || true
    fi
    if [[ -n "$SIM_UDID" ]]; then
        xcrun simctl shutdown "$SIM_UDID" >/dev/null 2>&1 || true
        xcrun simctl delete "$SIM_UDID" >/dev/null 2>&1 || true
    fi
    rm -rf "$RESULT_DIR"
}
trap cleanup EXIT

ms_now() {
    python3 -c "import time; print(int(time.perf_counter()*1000))"
}

if [[ "$RUN_ANDROID" == "1" ]]; then
    echo "=== Android SDK / Gradle / NDK / AVD Probe ==="
    export JAVA_HOME="$(/usr/libexec/java_home -v 17)"
    export ANDROID_HOME="${ANDROID_HOME:-$HOME/Library/Android/sdk}"

    t0=$(ms_now)
    (cd "$ROOT/RawLabAndroid" && ./gradlew :app:testDebugUnitTest --no-daemon)
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/android_unit_ms"

    t0=$(ms_now)
    bash "$ROOT/RawLabAndroid/tests/jni-session-lock.sh"
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/android_jni_lock_ms"

    t0=$(ms_now)
    bash "$ROOT/RawLabAndroid/tests/ndk-compile.sh"
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/android_ndk_compile_ms"

    AVD_LIST="$("$ANDROID_HOME/emulator/emulator" -list-avds || true)"
    if echo "$AVD_LIST" | grep -qx "rawlab-api35-arm64"; then
        echo "[Android] Booting headless AVD rawlab-api35-arm64 on private ADB port $PRIV_ADB_PORT / emulator-$EMU_PORT"
        export ANDROID_ADB_SERVER_PORT="$PRIV_ADB_PORT"
        export ADB_SERVER_PORT="$PRIV_ADB_PORT"
        export ANDROID_SERIAL="emulator-$EMU_PORT"
        "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" start-server
        "$ANDROID_HOME/emulator/emulator" -avd rawlab-api35-arm64 -port "$EMU_PORT" \
            -read-only -no-snapshot -no-window -no-audio -no-boot-anim -gpu swiftshader_indirect \
            >"$ROOT/.cache/tmp/android-emu.log" 2>&1 &
        EMU_PID=$!

        "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" wait-for-device
        boot_wait=0
        while [[ "$("$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" != "1" ]]; do
            sleep 2
            boot_wait=$((boot_wait + 2))
            if (( boot_wait > 180 )); then
                echo "Android emulator boot timed out" >&2
                exit 1
            fi
        done

        t0=$(ms_now)
        if bash "$ROOT/RawLabAndroid/tests/gles-lut.sh" >"$RESULT_DIR/android_gles_lut.log" 2>&1; then
            echo "PASS" > "$RESULT_DIR/android_gles_lut_status"
        else
            echo "FAILED" > "$RESULT_DIR/android_gles_lut_status"
        fi
        t1=$(ms_now)
        echo "$((t1 - t0))" > "$RESULT_DIR/android_gles_lut_ms"

        # Configure NDK & build rawlab_gpu_tests / rawlab_large_image_tests if not yet configured
        (cd "$ROOT/RawLabAndroid" && ./gradlew :app:externalNativeBuildDebug --no-daemon)
        CXX_DIR="$(find "$ROOT/RawLabAndroid/app/.cxx/Debug" -name "arm64-v8a" -type d | head -n 1)"
        if [[ -n "$CXX_DIR" ]]; then
            "$ANDROID_HOME/cmake/3.22.1/bin/cmake" --build "$CXX_DIR" --target rawlab_gpu_tests rawlab_large_image_tests -j 8
            NDK_CPP_LIB="$ANDROID_HOME/ndk/27.2.12479018/toolchains/llvm/prebuilt/darwin-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so"
            BIN_DIR="$ROOT/RawLabAndroid/app/build/intermediates/cxx/Debug/$(basename "$(dirname "$CXX_DIR")")/obj/arm64-v8a"
            if [[ ! -f "$CXX_DIR/rawlab_gpu_tests" ]]; then
                GPU_BIN="$(find "$ROOT/RawLabAndroid" -name rawlab_gpu_tests -type f | head -n 1)"
                LARGE_BIN="$(find "$ROOT/RawLabAndroid" -name rawlab_large_image_tests -type f | head -n 1)"
                LIBRAW_SO="$(find "$ROOT/RawLabAndroid" -name libraw.so -path '*arm64-v8a*' -type f | head -n 1)"
            else
                GPU_BIN="$CXX_DIR/rawlab_gpu_tests"
                LARGE_BIN="$CXX_DIR/rawlab_large_image_tests"
                LIBRAW_SO="$(find "$CXX_DIR" "$ROOT/RawLabAndroid" -name libraw.so -type f | head -n 1)"
            fi
            REMOTE_TMP="/data/local/tmp/rawlab-e2e-bench-$$"
            "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" shell "mkdir -p '$REMOTE_TMP'"
            [[ -n "${GPU_BIN:-}" ]] && "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" push "$GPU_BIN" "$REMOTE_TMP/"
            [[ -n "${LARGE_BIN:-}" ]] && "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" push "$LARGE_BIN" "$REMOTE_TMP/"
            [[ -n "${LIBRAW_SO:-}" ]] && "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" push "$LIBRAW_SO" "$REMOTE_TMP/"
            [[ -f "$NDK_CPP_LIB" ]] && "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" push "$NDK_CPP_LIB" "$REMOTE_TMP/"
            "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" push "$ROOT/lutools/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube" "$REMOTE_TMP/"
            if [[ -n "${GPU_BIN:-}" ]]; then
                t0=$(ms_now)
                "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" shell "cd '$REMOTE_TMP' && LD_LIBRARY_PATH=. ./rawlab_gpu_tests" > "$RESULT_DIR/android_gpu_tests.log" 2>&1 && echo "PASS" > "$RESULT_DIR/android_gpu_tests_status" || echo "FAILED" > "$RESULT_DIR/android_gpu_tests_status"
                t1=$(ms_now)
                echo "$((t1 - t0))" > "$RESULT_DIR/android_gpu_tests_ms"
            fi
            if [[ -n "${LARGE_BIN:-}" ]]; then
                t0=$(ms_now)
                "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" shell "cd '$REMOTE_TMP' && LD_LIBRARY_PATH=. ./rawlab_large_image_tests scene FLog2_to_PROVIA_65grid_V.1.00.cube 8000x5000" > "$RESULT_DIR/android_large_tests.log" 2>&1 && echo "PASS" > "$RESULT_DIR/android_large_tests_status" || echo "FAILED" > "$RESULT_DIR/android_large_tests_status"
                t1=$(ms_now)
                echo "$((t1 - t0))" > "$RESULT_DIR/android_large_tests_ms"
            fi
            "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" shell "rm -rf '$REMOTE_TMP'" || true
        fi

        "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" -s "$ANDROID_SERIAL" emu kill >/dev/null 2>&1 || true
        wait "$EMU_PID" >/dev/null 2>&1 || true
        EMU_PID=""
        "$ANDROID_HOME/platform-tools/adb" -P "$PRIV_ADB_PORT" kill-server >/dev/null 2>&1 || true
    fi
fi

if [[ "$RUN_IOS" == "1" ]]; then
    echo "=== iOS Simulator Baseline ==="
    t0=$(ms_now)
    RAWLAB_CI_SWIFTPM_CACHE="$ROOT/.cache/tmp/ios-swiftpm" bash "$ROOT/scripts/ci/apple-models.sh" ios
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/ios_models_ms"

    if [[ ! -d "$ROOT/lutools/build-ios/sony2fuji.xcframework" ]]; then
        if [[ -d "$MAIN_ROOT/lutools/build-ios-libraw/0.22.2/sources" ]]; then
            export RAWLAB_IOS_SOURCE_CACHE="$MAIN_ROOT/lutools/build-ios-libraw/0.22.2/sources"
        fi
        RAWLAB_IOS_PARALLEL_SLICES=1 bash "$ROOT/lutools/platform/ios/build-framework.sh"
    fi
    bash "$ROOT/lutools/platform/ios/verify-framework.sh" "$ROOT/lutools/build-ios/sony2fuji.xcframework"

    SIM_NAME="RawLab-E2E-Baseline-$$"
    SIM_UDID="$(xcrun simctl create "$SIM_NAME" com.apple.CoreSimulator.SimDeviceType.iPhone-17 com.apple.CoreSimulator.SimRuntime.iOS-27-2)"
    xcrun simctl boot "$SIM_UDID"
    xcrun simctl bootstatus "$SIM_UDID" -b

    t0=$(ms_now)
    xcodebuild -project "$ROOT/RawLab/RawLab.xcodeproj" -scheme RawLab -configuration Debug \
        -sdk iphonesimulator -destination "platform=iOS Simulator,id=$SIM_UDID" \
        -derivedDataPath "$ROOT/.cache/tmp/ios-derived-data" \
        ARCHS=arm64 ONLY_ACTIVE_ARCH=YES CODE_SIGNING_ALLOWED=NO build-for-testing >/dev/null
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/ios_build_for_testing_ms"

    DSC_RAW="$ROOT/lutools/examples/DSC06251.ARW"
    if [[ ! -f "$DSC_RAW" ]]; then
        DSC_RAW="$MAIN_ROOT/.cache/shared/raw/dc280884db9e0d2e1e7389dca1370958ea8fde749cef8169702f64237d98763f.arw"
    fi

    SIM_FW_DIR="$ROOT/lutools/build-ios/sony2fuji.xcframework/ios-arm64_x86_64-simulator"
    if [[ ! -d "$SIM_FW_DIR" ]]; then
        SIM_FW_DIR="$ROOT/lutools/build-ios/sony2fuji.xcframework/ios-arm64-simulator"
    fi

    IOS_PERF_OUT="$ROOT/.cache/tmp/ios-perf-baseline"
    rm -rf "$IOS_PERF_OUT"
    t0=$(ms_now)
    if bash "$ROOT/RawLab/tests/rendering/preview-performance.sh" \
        "$SIM_FW_DIR" \
        "$SIM_UDID" \
        "$DSC_RAW" \
        "$IOS_PERF_OUT" >"$RESULT_DIR/ios_preview_perf.log" 2>&1; then
        echo "PASS" > "$RESULT_DIR/ios_preview_perf_status"
    else
        echo "FAILED" > "$RESULT_DIR/ios_preview_perf_status"
        # Upstream preview-performance.sh at 1b2a7ca0c omits HDR_SWIFT_SOURCES for Sony2FujiProcessor;
        # run the exact PreviewPerformanceTests binary with HDR_SWIFT_SOURCES so iOS Simulator timings are captured.
        rm -rf "$IOS_PERF_OUT"
        mkdir -p "$IOS_PERF_OUT"
        (
            set -euo pipefail
            source "$ROOT/RawLab/tests/lib/ios-harness.sh"
            source "$ROOT/Shared/tests/hdr-native-sources.sh"
            rawlab_ios_sim_init
            rawlab_ios_make_temp_dir P_TEMP rawlab-e2e-ios-perf
            HARNESS="$P_TEMP/PreviewPerformanceTests.app"
            rawlab_ios_prepare_sim_app "$HARNESS" com.rawlab.tests.preview-performance preview-performance "$SIM_FW_DIR/sony2fuji.framework"
            rawlab_ios_compile_metadata_bridge "$P_TEMP/bridge.o"
            rawlabnative_flags link "$IOS_PERF_OUT/swiftpm" iphonesimulator 0 all
            PROC_ROOT="$ROOT/RawLab/RawLab/Core/RawProcessing"
            rawlab_ios_sim_swiftc "${RAWLABNATIVE_SWIFTC_FLAGS[@]}" -parse-as-library -O \
                -module-cache-path "$P_TEMP/module-cache" \
                -import-objc-header "$ROOT/RawLab/RawLab/Support/RawLab-Bridging-Header.h" \
                -Xcc -I"$ROOT/lutools/include" \
                "$ROOT/Shared/RawLabAppleUI/ProcessingMigrationNative.swift" "$ROOT/Shared/RawLabAppleUI/HSLTargetNative.swift" \
                "${HDR_SWIFT_SOURCES[@]}" \
                "$PROC_ROOT/Sony2FujiProcessor.swift" "$PROC_ROOT/Errors/ProcessorError.swift" \
                "$PROC_ROOT/Sony2FujiProcessor+Helpers.swift" "$PROC_ROOT/Sony2FujiProcessor+Lens.swift" \
                "$ROOT/RawLab/tests/rendering/PreviewPerformanceTests.swift" "$P_TEMP/bridge.o" \
                -F "$HARNESS/Frameworks" -framework sony2fuji -lc++ \
                -Xlinker -rpath -Xlinker @executable_path/Frameworks -o "$HARNESS/preview-performance"
            codesign --force --deep --sign - "$HARNESS" >/dev/null
            SIMCTL_CHILD_RAWLAB_MASTER_RECIPE_CATALOG="$ROOT/Shared/master-recipes.json" \
            SIMCTL_CHILD_RAWLAB_PROCESSOR_SOURCE_ROOT="$PROC_ROOT" \
                xcrun simctl spawn "$SIM_UDID" "$HARNESS/preview-performance" "$ROOT" "$DSC_RAW" "$IOS_PERF_OUT"
        ) >"$RESULT_DIR/ios_preview_perf_shim.log" 2>&1 && echo "PASS" > "$RESULT_DIR/ios_preview_perf_shim_status" || echo "FAILED" > "$RESULT_DIR/ios_preview_perf_shim_status"
    fi
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/ios_preview_perf_ms"
    cp -R "$IOS_PERF_OUT" "$RESULT_DIR/ios_perf_artifacts" 2>/dev/null || true

    t0=$(ms_now)
    if bash "$ROOT/RawLab/tests/workspace/ios-photo-previews.sh" "$SIM_UDID" >"$RESULT_DIR/ios_photo_previews.log" 2>&1; then
        echo "PASS" > "$RESULT_DIR/ios_photo_previews_status"
    else
        echo "FAILED" > "$RESULT_DIR/ios_photo_previews_status"
    fi
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/ios_photo_previews_ms"

    t0=$(ms_now)
    if bash "$ROOT/RawLab/tests/export/raw-unpack-export.sh" \
        "$ROOT/.cache/tmp/ios-derived-data/Build/Products/Debug-iphonesimulator/RawLab.app" \
        "$SIM_UDID" \
        "$DSC_RAW" >"$RESULT_DIR/ios_raw_unpack_export.log" 2>&1; then
        echo "PASS" > "$RESULT_DIR/ios_raw_unpack_export_status"
    else
        echo "FAILED" > "$RESULT_DIR/ios_raw_unpack_export_status"
    fi
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/ios_raw_unpack_export_ms"

    rm -rf "$ROOT/.cache/tmp/ios-viewing-render"
    t0=$(ms_now)
    if RAWLAB_TEST_RAW="$DSC_RAW" bash "$ROOT/RawLab/tests/rendering/viewing-render.sh" \
        "$SIM_UDID" \
        "$ROOT/.cache/tmp/ios-viewing-render" \
        "$SIM_FW_DIR/sony2fuji.framework" >"$RESULT_DIR/ios_viewing_render.log" 2>&1; then
        echo "PASS" > "$RESULT_DIR/ios_viewing_render_status"
    else
        echo "FAILED" > "$RESULT_DIR/ios_viewing_render_status"
    fi
    t1=$(ms_now)
    echo "$((t1 - t0))" > "$RESULT_DIR/ios_viewing_render_ms"

    xcrun simctl shutdown "$SIM_UDID" >/dev/null 2>&1 || true
    xcrun simctl delete "$SIM_UDID" >/dev/null 2>&1 || true
    SIM_UDID=""
fi

python3 - "$RESULT_DIR" "$JSON_OUT" <<'PY'
import json, sys
from pathlib import Path

rdir = Path(sys.argv[1])
out_path = sys.argv[2]

def read_int(name):
    p = rdir / name
    return int(p.read_text().strip()) if p.is_file() else None

def read_text(name):
    p = rdir / name
    return p.read_text(errors="replace").strip() if p.is_file() else None

perf_jsonl = None
art_dir = rdir / "ios_perf_artifacts"
if art_dir.is_dir():
    mpath = art_dir / "metrics.jsonl"
    if mpath.is_file():
        cases = []
        checks = []
        summary = None
        for line in mpath.read_text(encoding="utf-8", errors="replace").splitlines():
            if not line.strip():
                continue
            obj = json.loads(line)
            if obj.get("type") == "case":
                cases.append(obj)
            elif obj.get("type") == "check":
                checks.append(obj)
            elif obj.get("type") == "summary":
                summary = obj
        perf_jsonl = {"cases": cases, "failed_checks": [c for c in checks if not c.get("passed")], "summary": summary}

data = {
    "android": {
        "unit_tests_ms": read_int("android_unit_ms"),
        "jni_session_lock_ms": read_int("android_jni_lock_ms"),
        "ndk_compile_ms": read_int("android_ndk_compile_ms"),
        "avd_swiftshader_gles_lut_ms": read_int("android_gles_lut_ms"),
        "avd_swiftshader_gles_lut_status": read_text("android_gles_lut_status"),
        "avd_swiftshader_gles_lut_log_tail": "\n".join((read_text("android_gles_lut.log") or "").splitlines()[-20:]),
        "avd_swiftshader_gpu_tests_ms": read_int("android_gpu_tests_ms"),
        "avd_swiftshader_gpu_tests_status": read_text("android_gpu_tests_status"),
        "avd_swiftshader_gpu_tests_log": read_text("android_gpu_tests.log"),
        "avd_swiftshader_large_tests_ms": read_int("android_large_tests_ms"),
        "avd_swiftshader_large_tests_status": read_text("android_large_tests_status"),
        "avd_swiftshader_large_tests_log": read_text("android_large_tests.log"),
        "pending_hardware": [
            "Physical Android device (Adreno/Mali hardware GLES 3.1 compute & AHardwareBuffer HDR display)"
        ],
    },
    "ios_simulator": {
        "apple_models_ms": read_int("ios_models_ms"),
        "xcodebuild_for_testing_ms": read_int("ios_build_for_testing_ms"),
        "preview_performance_ms": read_int("ios_preview_perf_ms"),
        "preview_performance_status": read_text("ios_preview_perf_status"),
        "preview_performance_log": read_text("ios_preview_perf.log"),
        "preview_performance_shim_status": read_text("ios_preview_perf_shim_status"),
        "preview_performance_shim_log": read_text("ios_preview_perf_shim.log"),
        "preview_performance_json": perf_jsonl,
        "ios_photo_previews_ms": read_int("ios_photo_previews_ms"),
        "ios_photo_previews_status": read_text("ios_photo_previews_status"),
        "raw_unpack_export_ms": read_int("ios_raw_unpack_export_ms"),
        "raw_unpack_export_status": read_text("ios_raw_unpack_export_status"),
        "viewing_render_ms": read_int("ios_viewing_render_ms"),
        "viewing_render_status": read_text("ios_viewing_render_status"),
        "pending_hardware": [
            "RawLab/tests/hdr/hdr-batch.sh (requires physical HDR-capable iPhone)",
            "Physical iPhone A-series Metal GPU, Photos library, thermal/memory & Wi-Fi/SSH camera tests",
        ],
    },
}

txt = json.dumps(data, indent=2)
if out_path:
    Path(out_path).parent.mkdir(parents=True, exist_ok=True)
    Path(out_path).write_text(txt + "\n", encoding="utf-8")
print(txt)
PY
