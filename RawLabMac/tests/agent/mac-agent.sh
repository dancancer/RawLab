#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_native_env
rawlab_mac_make_temp_dir OUT rawlab-mac-agent

rawlab_mac_compile_native full-app "$OUT/swiftpm" "$OUT/test" -- \
    -parse-as-library \
    "$ROOT/RawLabMac/tests/agent/MacAgentTests.swift" \
    "$ROOT/RawLabMac/tests/agent/AgentRightPhotoTests.swift" \
    "$ROOT/RawLabMac/tests/agent/AgentDenoiseTests.swift" \
    "$ROOT/RawLabMac/tests/agent/AgentToneCurveTests.swift" \
    -Xlinker -rpath -Xlinker "$(pkg-config --variable=libdir opencv4)"

cp -R "$ROOT"/RawLabMac/Resources/*.lproj "$OUT/"
(cd "$ROOT" && "$OUT/test")

IPC_DIR="/tmp/rl-e2e-$$"
mkdir -m 0700 -p "$IPC_DIR"
E2E_LOG="$OUT/e2e-server.log"
E2E_PHOTO="$OUT/e2e-sample.png"
python3 - "$E2E_PHOTO" <<'PY'
import sys
from PIL import Image
img = Image.new("RGB", (64, 64), (210, 150, 120))
img.save(sys.argv[1])
PY

"$OUT/test" --serve-for-python-e2e "$IPC_DIR" "$E2E_PHOTO" >"$E2E_LOG" 2>&1 &
SERVER_PID=$!
cleanup_e2e() {
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
    rm -rf "$IPC_DIR"
}
trap cleanup_e2e EXIT

for _ in $(seq 1 100); do
    if grep -q "^READY " "$E2E_LOG" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
grep -q "^READY " "$E2E_LOG" || { cat "$E2E_LOG" >&2; exit 1; }

PYTHONPATH="$ROOT/tools/mcp/src" python3 - "$IPC_DIR" "$E2E_PHOTO" <<'PY'
import pathlib, sys
from rawlab_mcp.ipc_client import IpcClientError, IpcTakeoverClient, discover_window_session

ipc_dir = pathlib.Path(sys.argv[1])
photo_path = sys.argv[2]

disc = discover_window_session(ipc_dir=ipc_dir)
assert disc.window_id == "win-01", disc
assert (disc.path_stat_mode if hasattr(disc, "path_stat_mode") else True)

client = IpcTakeoverClient(ipc_dir=ipc_dir, window_id="win-01")
caps = client.capabilities()
assert caps["recipe_schema_version"] == 25, caps
assert caps["supports_local_masks"] is True, caps

state = client.get_state()
assert state["window_id"] == "win-01", state
assert state["photo_path"] == photo_path, state
assert state["rendition"] in ("sdr", "hdr"), state
assert isinstance(state["state_ui"], dict), state

preview = client.render_preview(
    max_edge_px=256,
    adjustments_override={
        "units": "ui",
        "changes": {"light.exposure": 0.45},
        "mask_stack": [{
            "id": "py-ov-m1", "name": "Py Override Mask", "kind": "radial", "enabled": True,
            "adjustments": {"light.exposure": 0.15},
        }],
    },
)
assert preview["zero_write"] is True, preview
assert 0 < preview["width"] <= 256 and 0 < preview["height"] <= 256 and len(preview["image_base64"]) > 64

scopes = client.get_scopes()
assert "highlight_clip_pct" in scopes and "luma_mean" in scopes, scopes
assert "skin_anchor" in scopes and "saturation_pct" in scopes["skin_anchor"] and "lightness_pct" in scopes["skin_anchor"], scopes

applied_no_sid = client.apply_edits(
    mode="diff",
    changes={"light.exposure": 0.4, "light.shadows": 10.0},
    mask_stack=[{
        "id": "py-m1", "name": "Py Mask", "kind": "radial", "enabled": True,
        "adjustments": {"light.exposure": 0.2},
    }],
    provenance={"source_kind": "agent_mcp", "source_note": "Python E2E check without session_id"},
)
assert applied_no_sid["applied"] is True and applied_no_sid.get("session_id"), applied_no_sid
auto_sid = applied_no_sid["session_id"]
assert abs(applied_no_sid["state"]["state_ui"]["light.exposure"] - 0.4) < 1e-4, applied_no_sid

applied = client.apply_edits(
    session_id=auto_sid,
    mode="diff",
    changes={"light.exposure": 0.25, "light.shadows": 8.0},
    provenance={"source_kind": "agent_mcp", "source_note": "Python E2E check"},
)
assert applied["applied"] is True, applied
assert abs(applied["state"]["parameters"]["light.exposure"] - 0.65) < 1e-4, applied
assert abs(applied["state"]["state_ui"]["light.exposure"] - 0.65) < 1e-4, applied

stopped = client.stop(session_id=auto_sid)
assert stopped["released"] is True and stopped["revoked"] is True

try:
    client.apply_edits(
        session_id=auto_sid,
        changes={"light.exposure": 0.2},
        provenance={"source_kind": "agent_mcp", "source_note": "After stop"},
    )
    raise AssertionError("Expected user_revoked after stop()")
except IpcClientError as err:
    assert err.code == "user_revoked" and err.rpc_code == -32010, (err.code, err.rpc_code)

print("PASS: Python ipc_client.py <-> Mac AgentIpcServer UDS round-trip")
PY
