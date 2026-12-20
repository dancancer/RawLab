#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
AX_HONEST_SKIP_SUITES=(RawLab/tests/ios-reset-entry-ui.sh)
AX_GATE_SKIP_LINE="SKIP: accessibility is not trusted here; the AX checks did not run"
ax_honest_skip_allowed() {
    local suite="$1" log="$2" known
    for known in ${AX_HONEST_SKIP_SUITES[@]+"${AX_HONEST_SKIP_SUITES[@]}"}; do
        [ "$suite" = "$known" ] || continue
        [ "$(grep -c -E '^[[:space:]]*SKIP([[:space:]:]|$)' "$log")" = 1 ] || return 1
        grep -qxF "$AX_GATE_SKIP_LINE" "$log" || return 1
        grep -qxF "::warning::$AX_GATE_SKIP_LINE" "$log" || return 1
        return 0
    done
    return 1
}
fail_on_logged_skip() {
    if grep -q -E '^[[:space:]]*SKIP([[:space:]:]|$)' "$1"; then
        ax_honest_skip_allowed "$2" "$1" && return 0
        printf 'error: %s logged SKIP (forbidden by CI invariant 7)\n' "$2" >&2
        return 1
    fi
}
fail_on_empty_swift_test() {
    local log="$1" label="$2"
    if [ ! -s "$log" ] \
        || grep -q -E 'Executed 0 tests\b|warning: No matching test cases were run' "$log" \
        || { grep -q -E 'Test run with 0 tests\b' "$log" && ! grep -q -E 'Executed [1-9][0-9]* tests?' "$log"; }; then
        printf 'error: %s executed 0 tests (forbidden empty test run)\n' "$label" >&2
        return 1
    fi
}
# XCTSkip 与 Swift Testing 的 .disabled 不会打印行首 SKIP，只体现在汇总行和逐条结果里。
fail_on_skipped_swift_test() {
    if grep -q -E '^[[:space:]]*Executed [0-9]+ tests?, with [1-9][0-9]* tests? skipped |^[^[:alnum:]]*Test .+ skipped(: |\.?$)' "$1"; then
        printf 'error: %s reported skipped tests (forbidden by CI invariant 7)\n' "$2" >&2
        return 1
    fi
}
if [ "${1:-}" = --check-skip ]; then
    fail_on_logged_skip "$2" "$3"
    exit $?
fi
export DEVELOPER_DIR="${DEVELOPER_DIR:-$(xcode-select -p)}"
SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"
export SDKROOT
case "${1:-}" in
    macos)
        python3 "$ROOT/scripts/assets/prepare.py" --group luts --quiet
        pre_checks=(RawLabMac/tests/test_build_environment.py lutools/tests/test_lens_dependencies.py)
        suites=(Shared/tests/hdr-native-typecheck.sh Shared/tests/hdr-native-request.sh Shared/tests/hdr-source-probe.sh Shared/tests/color-grading-interaction.sh
            RawLabMac/tests/hdr/hdr-canvas.sh RawLabMac/tests/hdr/hdr-rendition-reset.sh
            RawLabMac/tests/ui/horizontal-picker.sh RawLabMac/tests/ui/mac-viewing.sh
            RawLabMac/tests/editing/reset-scenarios.sh
            RawLabMac/tests/editing/edit-records.sh
            RawLabMac/tests/updates/update-install.sh RawLabMac/tests/workspace/thumbnail-cache.sh
            RawLabMac/tests/workspace/workspace-browser.sh
            RawLabMac/tests/workspace/workspace-layout.sh RawLabMac/tests/rendering/render-scheduling.sh
            RawLabMac/tests/rendering/histogram.sh RawLabMac/tests/ui/mac-crop-interaction.sh
            RawLabMac/tests/ui/mac-inspection-suite.sh
            RawLabMac/tests/updates/update-trust.sh RawLabMac/tests/workspace/usage-privacy-presentation.sh
            RawLabMac/tests/workspace/usage-termination.sh RawLabMac/tests/ui/text-fit.sh)
        ;;
    ios)
        python3 "$ROOT/scripts/assets/prepare.py" --group luts --quiet
        pre_checks=(scripts/rum/test_embed_ios.py)
        suites=(Shared/tests/hdr-native-typecheck.sh Shared/tests/hdr-native-request.sh Shared/tests/color-grading-interaction.sh
            RawLab/tests/hdr/hdr-canvas.sh RawLab/tests/hdr/hdr-resource-notice.sh
            RawLab/tests/camera/camera-protocol.sh RawLab/tests/camera/camera-originals.sh RawLab/tests/export/retention.sh RawLab/tests/editing/editor-tool-drafts.sh
            RawLab/tests/editing/editor-coordinator.sh RawLab/tests/ios-reset-entry-ui.sh
            RawLab/tests/ui/ios-inspection-suite.sh
            RawLab/tests/ui/presentation.sh RawLab/tests/editing/adjustment-scale.sh RawLab/tests/editing/edit-memory.sh
            RawLab/tests/editing/reset-scenarios.sh RawLab/tests/editing/edit-records.sh
            RawLab/tests/export/batch-export.sh
            RawLab/tests/workspace/rum-threading.sh RawLab/tests/workspace/rum-transport.sh
            RawLab/tests/workspace/system-open.sh RawLab/tests/ui/viewing-state.sh RawLab/tests/editing/lut-library-selection.sh)
        ;;
    *) echo "Usage: $0 macos|ios" >&2; exit 2 ;;
esac
_tmp_base="${TMPDIR:-/tmp}"
while [[ "$_tmp_base" == */ && "$_tmp_base" != "/" ]]; do
    _tmp_base="${_tmp_base%/}"
done
: "${_tmp_base:=/}"
MODEL_CACHE="$(mktemp -d "${_tmp_base%/}/rawlab-apple-models.XXXXXX")"
pids=()
idxs=()
_apple_models_cleaned=0
_collect_process_tree() {
    local target="$1"
    local child children
    printf '%s\n' "$target"
    children="$(pgrep -P "$target" 2>/dev/null || true)"
    if [[ -n "$children" ]]; then
        while IFS= read -r child; do
            [[ -n "$child" ]] || continue
            _collect_process_tree "$child"
        done <<< "$children"
    fi
}
cleanup_apple_models() {
    local pid p tree_line
    local all_pids=()
    if [ "$_apple_models_cleaned" -eq 1 ]; then
        return 0
    fi
    _apple_models_cleaned=1
    for pid in ${pids[@]+"${pids[@]}"}; do
        while IFS= read -r tree_line; do
            [[ -n "$tree_line" ]] || continue
            all_pids+=("$tree_line")
        done <<< "$(_collect_process_tree "$pid")"
    done
    for p in ${all_pids[@]+"${all_pids[@]}"}; do
        kill -TERM "$p" 2>/dev/null || true
    done
    for pid in ${pids[@]+"${pids[@]}"}; do
        wait "$pid" 2>/dev/null || true
    done
    local tries=0
    while [ "$tries" -lt 50 ]; do
        local any_alive=0
        for p in ${all_pids[@]+"${all_pids[@]}"}; do
            if kill -0 "$p" 2>/dev/null; then
                any_alive=1
                break
            fi
        done
        [ "$any_alive" -eq 0 ] && break
        sleep 0.02
        tries=$((tries + 1))
    done
    rm -rf "$MODEL_CACHE"
}
trap cleanup_apple_models EXIT
trap 'cleanup_apple_models; exit 130' INT
trap 'cleanup_apple_models; exit 143' TERM
export RAWLAB_TRANSFER_MODULE_CACHE="$MODEL_CACHE/transfer"
if [[ -n "${RAWLAB_CI_SWIFTPM_CACHE:-}" ]]; then
    _ci_swiftpm_cache="$RAWLAB_CI_SWIFTPM_CACHE"
    if [[ "$_ci_swiftpm_cache" != /* ]]; then
        _ci_swiftpm_cache="$ROOT/$_ci_swiftpm_cache"
    fi
    mkdir -p "$_ci_swiftpm_cache/deps" "$_ci_swiftpm_cache/tests"
    export RAWLAB_SWIFTPM_CACHE="$_ci_swiftpm_cache/deps"
    SWIFTPM_TEST_SCRATCH="$_ci_swiftpm_cache/tests"
    SWIFTPM_RELEASE_TEST_SCRATCH="$_ci_swiftpm_cache/tests-release"
else
    export RAWLAB_SWIFTPM_CACHE="$MODEL_CACHE/swiftpm"
    SWIFTPM_TEST_SCRATCH="$MODEL_CACHE/swiftpm-tests"
    SWIFTPM_RELEASE_TEST_SCRATCH="$MODEL_CACHE/swiftpm-tests-release"
fi

for pre in ${pre_checks[@]+"${pre_checks[@]}"}; do
    printf '[check] %s\n' "$pre"
    pre_log="$MODEL_CACHE/pre.log"
    python3 "$pre" 2>&1 | tee "$pre_log"
    fail_on_logged_skip "$pre_log" "$pre"
done
printf '[spm] swift test (RawLabKitTests)\n'
spm_log="$MODEL_CACHE/swift-test.log"
swift test --package-path "$ROOT" --scratch-path "$SWIFTPM_TEST_SCRATCH" 2>&1 | tee "$spm_log"
fail_on_logged_skip "$spm_log" "swift test"
fail_on_empty_swift_test "$spm_log" "swift test"
fail_on_skipped_swift_test "$spm_log" "swift test"

if [[ "$1" == macos ]]; then
    mkdir -p "$SWIFTPM_RELEASE_TEST_SCRATCH"
    printf '[spm] swift test release (RawLabKitTests)\n'
    spm_release_log="$MODEL_CACHE/swift-test-release.log"
    swift test --package-path "$ROOT" -c release -Xswiftc -enable-testing \
        --scratch-path "$SWIFTPM_RELEASE_TEST_SCRATCH" 2>&1 | tee "$spm_release_log"
    fail_on_logged_skip "$spm_release_log" "swift test (release)"
    fail_on_empty_swift_test "$spm_release_log" "swift test (release)"
    fail_on_skipped_swift_test "$spm_release_log" "swift test (release)"
fi

if [[ -f "$ROOT/scripts/ci/swiftpm-rawlabkit.sh" ]]; then
    printf '[spm] prewarm RawLabNative/RawLabKit (%s)\n' "$1"
    source "$ROOT/scripts/ci/swiftpm-rawlabkit.sh"
    rawlabnative_flags link "$RAWLAB_SWIFTPM_CACHE" macos 0 all
    if [[ "$1" == ios ]]; then
        rawlabkit_flags link "$RAWLAB_SWIFTPM_CACHE" iphonesimulator 0
    fi
    export RAWLAB_SWIFTPM_PREBUILT_MACOS=1
    export RAWLAB_SWIFTPM_PREBUILT=1
fi

max_jobs="${RAWLAB_APPLE_MODELS_JOBS:-4}"
case "$max_jobs" in
    ''|*[!0-9]*) max_jobs=4 ;;
esac
if [ "$max_jobs" -lt 1 ]; then
    max_jobs=1
fi

# 并行调度与日志回放交给 Python：bash 3.2 的内建 printf/cat 往 tee 管道写时会被子进程的
# SIGCHLD 打断（EINTR，"write error: Interrupted system call"）而误判失败；Python 自动重试。
python3 "$ROOT/scripts/ci/apple_models_scheduler.py" --platform "$1" --jobs "$max_jobs" \
    --cache "$MODEL_CACHE" --checker "$ROOT/scripts/ci/apple-models.sh" -- "${suites[@]}" &
pids=("$!")
scheduler_rc=0
wait "${pids[0]}" || scheduler_rc=$?
pids=()
exit "$scheduler_rc"
