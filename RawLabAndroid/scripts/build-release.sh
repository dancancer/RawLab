#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${ANDROID_HOME:?Set ANDROID_HOME to your Android SDK}"
KEYSTORE="${RAWLAB_RELEASE_KEYSTORE:?Set the release keystore path outside the repository}"
PASSWORD="${RAWLAB_RELEASE_PASSWORD_FILE:?Set the private keystore password file path}"
ALIAS="${RAWLAB_RELEASE_KEY_ALIAS:-rawlab-android-release}"
TOOLS="$SDK/build-tools/35.0.0"
OUTPUT="$ROOT/app/build/outputs/apk/release/RawLab-Android-release.apk"
RUM="${RAWLAB_RUM_RELEASE:-true}"
test -r "$KEYSTORE"
test -r "$PASSWORD"
python3 "$ROOT/tests/test_rum_jni_class_check.py"
# 没有推理运行库时应用照样能打包，但“选择主体”和“选择物体”两个按钮会消失。
source "$ROOT/scripts/onnxruntime.properties"
COMMON_GIT="$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir)"
ONNXRUNTIME="${RAWLAB_ANDROID_ONNXRUNTIME_ROOT:-$(dirname "$COMMON_GIT")/.cache/shared/onnxruntime-android/$ORT_ANDROID_VERSION}"
bash "$ROOT/scripts/build-onnxruntime.sh" "$ONNXRUNTIME"
"$ROOT/gradlew" -p "$ROOT" -PrawlabRumRelease="$RUM" -PrawlabOnnxRuntime="$ONNXRUNTIME" :app:assembleRelease
UNSIGNED="$ROOT/app/build/outputs/apk/release/app-release-unsigned.apk"
python3 - "$UNSIGNED" "$ROOT/.." <<'PY'
import hashlib, sys, zipfile
from pathlib import Path
repo = Path(sys.argv[2])
expected = {
    "assets/AnalogAssets/film_pack_v4.rfilm": hashlib.sha256((repo / "Shared/AnalogAssets/film_pack_v4.rfilm").read_bytes()).hexdigest(),
    "assets/AnalogAssets/diffusion_catalog.roptics": hashlib.sha256((repo / "Shared/AnalogAssets/diffusion_catalog.roptics").read_bytes()).hexdigest(),
}
banned_hashes = {
    "df105f0033e2e98c4200430f3dbe6b751e8dafefb3858514bdf32f33e4c09e63",
    "7e7f4279d1494d73960916e4c50cae182aa8da0e4e1a44a9221d4319afdb0f2c",
}
with zipfile.ZipFile(sys.argv[1], "r") as zf:
    names = zf.namelist()
    analog_entries = sorted(name for name in names if name.startswith("assets/AnalogAssets/"))
    if analog_entries != sorted(expected):
        sys.exit(f"Release APK AnalogAssets mismatch: got {analog_entries}, expected {sorted(expected)}")
    for entry, exp_sha in expected.items():
        actual_sha = hashlib.sha256(zf.read(entry)).hexdigest()
        if actual_sha in banned_hashes or actual_sha != exp_sha:
            sys.exit(f"Release APK {entry} SHA-256 mismatch: {actual_sha} != {exp_sha}")
engine_entries = [name for name in names if name.endswith("/librawlab_analog.so")]
if engine_entries:
    sys.exit(f"Release APK must not contain a separate Analog engine: {engine_entries}")
PY
if ! unzip -Z1 "$UNSIGNED" lib/arm64-v8a/libonnxruntime.so > /dev/null 2>&1; then
  printf 'Release APK is missing the ONNX Runtime for Select Subject and Select Object; refusing to sign it.\n' >&2
  exit 2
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
