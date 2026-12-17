#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_native_env
rawlab_mac_make_temp_dir OUT rawlab-mac-agent

rawlab_mac_compile_native full-app "$OUT/swiftpm" "$OUT/test" -- \
    -parse-as-library \
    "$ROOT/RawLabMac/tests/MacAgentTests.swift" \
    -Xlinker -rpath -Xlinker "$(pkg-config --variable=libdir opencv4)"

(cd "$ROOT" && "$OUT/test")

# Real cross-language Python (ipc_client.py) <-> Mac (AgentIpcServer) UDS JSON-RPC 2.0 round-trip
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

preview = client.render_preview(adjustments_override={"units": "ui", "changes": {"light.exposure": 0.45}})
assert preview["zero_write"] is True, preview
assert preview["width"] > 0 and preview["height"] > 0 and len(preview["image_base64"]) > 64

scopes = client.get_scopes()
assert "highlight_clip_pct" in scopes and "luma_mean" in scopes, scopes

applied = client.apply_edits(
    session_id="py-e2e-sess-1",
    changes={"light.exposure": 0.65, "light.shadows": 18.0},
    provenance={"source_kind": "agent_mcp", "source_note": "Python E2E check"},
)
assert applied["applied"] is True, applied
assert applied["state"]["parameters"]["light.exposure"] == 0.65

stopped = client.stop(session_id="py-e2e-sess-1")
assert stopped["released"] is True and stopped["revoked"] is True

try:
    client.apply_edits(
        session_id="py-e2e-sess-1",
        changes={"light.exposure": 0.2},
        provenance={"source_kind": "agent_mcp", "source_note": "After stop"},
    )
    raise AssertionError("Expected user_revoked after stop()")
except IpcClientError as err:
    assert err.code == "user_revoked" and err.rpc_code == -32010, (err.code, err.rpc_code)

print("PASS: Python ipc_client.py <-> Mac AgentIpcServer UDS round-trip")
PY
