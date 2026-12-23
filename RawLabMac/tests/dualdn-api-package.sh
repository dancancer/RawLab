#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

HOST_ARCH="$(uname -m)"
if [ "$HOST_ARCH" != "arm64" ]; then
    echo "error: Core ML AI hardware gate requires a physical Apple Silicon (arm64) Mac; got $HOST_ARCH" >&2
    exit 1
fi
if [ -n "${RAWLAB_ARCH:-}" ] && [ "$RAWLAB_ARCH" != "arm64" ]; then
    echo "error: Core ML AI hardware gate requires RAWLAB_ARCH=arm64 (or unset); got $RAWLAB_ARCH" >&2
    exit 1
fi
export RAWLAB_ARCH=arm64

PATH="$PATH:/usr/sbin"
if ! HV_VMM="$(sysctl -n kern.hv_vmm_present 2>/dev/null)" || [ "$HV_VMM" != "0" ]; then
    echo "error: Core ML AI hardware gate requires bare-metal Apple Silicon (kern.hv_vmm_present=0); got '${HV_VMM:-<error>}'" >&2
    exit 1
fi

export DEVELOPER_DIR="${DEVELOPER_DIR:-$(xcode-select -p)}"
if [ -z "${RAWLAB_ONNXRUNTIME_ROOT:-}" ] || [ -z "${RAWLAB_DUALDN_MODEL_DIR:-}" ]; then
    AI_INPUTS="$(env -u GITHUB_ENV python3 scripts/ci/ai-inputs.py --platform macos --arch arm64)"
    eval "$(printf '%s' "$AI_INPUTS" | python3 -c 'import json,sys
for key, value in json.load(sys.stdin).items():
    if key.startswith("RAWLAB_"):
        print(f"export {key}={value!r}")')"
fi
: "${RAWLAB_ONNXRUNTIME_ROOT:?RAWLAB_ONNXRUNTIME_ROOT (ONNX Runtime 1.23.2 root) is required; export it or let scripts/ci/ai-inputs.py resolve it}"
: "${RAWLAB_DUALDN_MODEL_DIR:?RAWLAB_DUALDN_MODEL_DIR (validated DualDn package directory) is required; export it or let scripts/ci/ai-inputs.py resolve it}"
[ -d "$RAWLAB_ONNXRUNTIME_ROOT" ] || { echo "error: RAWLAB_ONNXRUNTIME_ROOT does not exist: $RAWLAB_ONNXRUNTIME_ROOT" >&2; exit 1; }
[ -f "$RAWLAB_DUALDN_MODEL_DIR/manifest.json" ] || { echo "error: RAWLAB_DUALDN_MODEL_DIR has no manifest.json: $RAWLAB_DUALDN_MODEL_DIR" >&2; exit 1; }
source "$ROOT/RawLabMac/scripts/build-env.sh"
source "$ROOT/RawLabMac/tests/lib/compile.sh"

BUILD="${1:-$ROOT/lutools/build-ai-package}"
cmake -S "$ROOT/lutools" -B "$BUILD" -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Debug \
    -DSONY2FUJI_ENABLE_OPENMP=OFF -DSONY2FUJI_ENABLE_CHROMA_DENOISE=ON \
    -DSONY2FUJI_ENABLE_AI_DENOISE=ON -DONNXRUNTIME_ROOT="$RAWLAB_ONNXRUNTIME_ROOT" \
    -DRAWLAB_DUALDN_TEST_PACKAGE="$RAWLAB_DUALDN_MODEL_DIR" \
    -DOpenCV_DIR="$RAWLAB_DEPENDENCY_PREFIX/lib/cmake/opencv4"
cmake --build "$BUILD" \
    --target ai_session_memory_tests dualdn_native_tests dualdn_api_tests \
    -j "${CMAKE_BUILD_PARALLEL_LEVEL:-6}"

rawlab_mac_make_temp_dir GATE_TMP rawlab-mac-ai-hw-gate
JUNIT_XML="$GATE_TMP/ctest.xml"
CTEST_LOG="$GATE_TMP/ctest.log"

ctest --test-dir "$BUILD" --parallel 1 \
    -R '^(ai_session_memory|dualdn_native|dualdn_api)$' \
    --output-on-failure --verbose --no-tests=error \
    --output-junit "$JUNIT_XML" 2>&1 | tee "$CTEST_LOG"

python3 - "$JUNIT_XML" "$CTEST_LOG" ai_session_memory dualdn_native dualdn_api <<'PY'
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

junit_path = Path(sys.argv[1])
log_path = Path(sys.argv[2])
expected = sys.argv[3:]

if not junit_path.is_file():
    sys.exit(f"FAIL: missing CTest JUnit report: {junit_path}")

root = ET.parse(junit_path).getroot()
cases = {tc.attrib.get("name"): tc for tc in root.findall(".//testcase")}
missing = [name for name in expected if name not in cases]
unexpected = sorted(set(cases) - set(expected))
if missing or unexpected:
    sys.exit(f"FAIL: Core ML hardware gate test mismatch (missing={missing}, unexpected={unexpected})")

for name in expected:
    tc = cases[name]
    if tc.find("skipped") is not None:
        sys.exit(f"FAIL: hardware gate test {name} was skipped; a physical Apple Silicon GPU pass is required")
    if tc.find("failure") is not None or tc.find("error") is not None:
        sys.exit(f"FAIL: hardware gate test {name} failed")
    status = tc.attrib.get("status", "")
    if status != "run":
        sys.exit(f"FAIL: hardware gate test {name} did not run (status={status!r})")

log_text = log_path.read_text(encoding="utf-8", errors="replace")
if "hardware inference NOT REACHED" in log_text:
    sys.exit("FAIL: dualdn_api reported 'hardware inference NOT REACHED'; physical Core ML GPU is required")
if "PASS Saving-phase cancellation publishes no final AI cache" not in log_text:
    sys.exit("FAIL: dualdn_api did not complete the hardware Core ML GPU Saving-phase cancellation path")
if "PASS native float32 Core ML" not in log_text and "PASS v2 Core ML GPU placement" not in log_text:
    sys.exit("FAIL: dualdn_native did not complete native Core ML GPU verification")
if "PASS Bayer RGB cache-miss prepare executed on hardware GPU" not in log_text:
    sys.exit("FAIL: ai_session_memory did not execute Bayer RGB cache-miss prepare on hardware GPU")

print(f"PASS: Apple Silicon Core ML hardware gate ({len(expected)}/{len(expected)}: {', '.join(expected)})")
PY
