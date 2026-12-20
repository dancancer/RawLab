#!/bin/bash
rawlab_ax_gate() {
    local out verdict
    rawlab_mac_test_init
    rawlab_mac_make_temp_dir out rawlab-ax-gate || return 0
    printf 'import ApplicationServices\nprint(AXIsProcessTrusted())\n' > "$out/probe.swift"
    if rawlab_mac_swiftc "$out/probe.swift" -o "$out/probe" 2>/dev/null; then
        verdict="$("$out/probe" 2>/dev/null || echo unknown)"
    else
        verdict=unknown
    fi
    rm -rf "$out"
    [ "$verdict" = "true" ] && return 0
    [ "$verdict" = "false" ] || return 0
    if [ -n "${RAWLAB_REQUIRE_AX:-}" ]; then
        echo "FAIL: RAWLAB_REQUIRE_AX is set but accessibility is not granted; the AX checks cannot run" >&2
        exit 1
    fi
    local notice="SKIP: accessibility is not trusted here; the AX checks did not run"
    echo "$notice"
    echo "::warning::$notice"
    exit 0
}
