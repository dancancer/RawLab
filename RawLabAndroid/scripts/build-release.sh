#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$ROOT/.." && pwd)"
ANALOG_DIR="${RAWLAB_ANALOG_DIR:-}"
# Pro 正式包把根公钥编进引擎；缺失时必须在 keystore 检查与任何构建之前失败
if [[ -n "$ANALOG_DIR" ]]; then
  if [[ -z "${RAWLAB_ANALOG_ROOT_PUBKEYS:-}" ]]; then
    printf 'RAWLAB_ANALOG_ROOT_PUBKEYS is required for a Pro release build (root-a and root-b public keys)\n' >&2
    exit 2
  fi
  ANALOG_FLAGS=(-PrawlabAnalogOfficial=true "-PrawlabAnalogRootPubkeys=$RAWLAB_ANALOG_ROOT_PUBKEYS")
else
  ANALOG_FLAGS=(-PrawlabAnalogOfficial=false)
fi
SDK="${ANDROID_HOME:?Set ANDROID_HOME to your Android SDK}"
KEYSTORE="${RAWLAB_RELEASE_KEYSTORE:?Set the release keystore path outside the repository}"
PASSWORD="${RAWLAB_RELEASE_PASSWORD_FILE:?Set the private keystore password file path}"
ALIAS="${RAWLAB_RELEASE_KEY_ALIAS:-rawlab-android-release}"
TOOLS="$SDK/build-tools/35.0.0"
OUTPUT="$ROOT/app/build/outputs/apk/release/RawLab-Android-release.apk"
# 正式包默认必须带使用统计 SDK（先运行 scripts/fetch-rum-sdk.sh）；只有离线打包才显式设为 false
RUM="${RAWLAB_RUM_RELEASE:-true}"
test -r "$KEYSTORE"
test -r "$PASSWORD"
python3 "$ROOT/tests/test_rum_jni_class_check.py"
"$ROOT/gradlew" -p "$ROOT" -PrawlabRumRelease="$RUM" -PrawlabAnalogDir="$ANALOG_DIR" "${ANALOG_FLAGS[@]}" :app:assembleRelease
UNSIGNED="$ROOT/app/build/outputs/apk/release/app-release-unsigned.apk"
python3 - "$UNSIGNED" "$ANALOG_DIR" <<'PY'
import sys, zipfile
apk_path, analog_dir = sys.argv[1], sys.argv[2].strip()
required = ("assets/AnalogAssets/diffusion_catalog.roptics", "assets/AnalogAssets/film_pack_v3.rfilm")
engines = ("lib/arm64-v8a/librawlab_analog.so", "lib/x86_64/librawlab_analog.so")
with zipfile.ZipFile(apk_path, "r") as zf:
    infos = {info.filename: info for info in zf.infolist()}
    analog_entries = [name for name in infos if name.startswith("assets/AnalogAssets/")]
    engine_entries = [name for name in infos if name.endswith("/librawlab_analog.so")]
    if analog_dir:
        for req in required:
            info = infos.get(req)
            if info is None or info.file_size <= 0:
                sys.exit(f"Release APK is missing or empty Analog asset: {req}")
            if info.compress_type != zipfile.ZIP_STORED:
                sys.exit(f"Release APK Analog asset must be stored uncompressed (ZIP_STORED): {req}")
        for engine in engines:
            info = infos.get(engine)
            if info is None or info.file_size <= 0:
                sys.exit(f"Release APK is missing or empty Analog engine: {engine}")
    else:
        if analog_entries:
            sys.exit(f"OSS release APK must not contain AnalogAssets entries: {analog_entries}")
        if engine_entries:
            sys.exit(f"OSS release APK must not contain the Analog engine: {engine_entries}")
PY
if [[ -n "$ANALOG_DIR" ]]; then
  python3 "$REPO/scripts/release/check_analog_engine.py" --expect official --roots "$RAWLAB_ANALOG_ROOT_PUBKEYS" \
    "$UNSIGNED!lib/arm64-v8a/librawlab_analog.so" "$UNSIGNED!lib/x86_64/librawlab_analog.so"
fi
if [[ "$RUM" == true ]]; then
  if ! unzip -Z1 "$UNSIGNED" lib/arm64-v8a/libproducer.so > /dev/null 2>&1; then
    printf 'Release APK is missing the Aliyun RUM SDK; refusing to sign it.\n' >&2
    exit 2
  fi
  python3 "$ROOT/tests/check-rum-jni-classes.py" "$UNSIGNED" \
    --apkanalyzer "$SDK/cmdline-tools/latest/bin/apkanalyzer"
else
  python3 "$ROOT/tests/check-rum-jni-classes.py" "$UNSIGNED" \
    --apkanalyzer "$SDK/cmdline-tools/latest/bin/apkanalyzer" --no-rum
fi
TEMP="$(mktemp -d)"
trap 'rm -rf "$TEMP"' EXIT
"$TOOLS/zipalign" -f -P 16 4 "$UNSIGNED" "$TEMP/aligned.apk"
"$TOOLS/apksigner" sign --ks "$KEYSTORE" --ks-key-alias "$ALIAS" \
  --ks-pass "file:$PASSWORD" --debuggable-apk-permitted false \
  --out "$OUTPUT" "$TEMP/aligned.apk"
"$TOOLS/apksigner" verify --verbose --print-certs "$OUTPUT"
bash "$ROOT/scripts/check-native.sh" "$OUTPUT"
printf 'Signed release: %s\n' "$OUTPUT"
printf 'Next (required before publishing): bash %s/scripts/smoke-release-apk.sh %s --avd <avd-name>\n' "$ROOT" "$OUTPUT"
