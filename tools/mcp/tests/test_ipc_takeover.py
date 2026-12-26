"""Tests for v25 self-describing MCP schemas, provenance/auto-snapshot sync, and local IPC window takeover."""

from __future__ import annotations

import json
import os
from pathlib import Path
import socket
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

from mcp import Client, StdioServerParameters

SRC = Path(__file__).resolve().parents[1] / "src"
sys.path.insert(0, str(SRC))

import test_adapter  # noqa: E402
from rawlab_mcp import gui_sync  # noqa: E402
from rawlab_mcp.errors import AdapterError  # noqa: E402
from rawlab_mcp.ipc_client import (  # noqa: E402
    IpcClientError,
    IpcTakeoverClient,
    discover_window_session,
    list_live_windows,
)
from rawlab_mcp.server import (  # noqa: E402
    RecipeArguments,
    SavePresetArguments,
    SyncPhotoEditArguments,
)

SERVER_MODULE = "mcp_test_server_runner" if os.name == "nt" else "rawlab_mcp"
TEST_PYTHONPATH = os.pathsep.join((str(SRC), str(Path(__file__).parent)))


class _MockUdsWindowServer:
    def __init__(self, ipc_dir: Path, window_id: str, *, active_photo: str | None = "/tmp/photo.ARW", token: str | None = None):
        self.ipc_dir = ipc_dir
        self.window_id = window_id
        self.active_photo = active_photo
        self.token = token or ("t" * 40)
        self.sock_path = ipc_dir / f"rawlab-agent-v1-{os.getpid()}-{window_id}.sock"
        self.discovery_path = ipc_dir / f"window-{window_id}.json"
        self.requests: list[dict] = []
        self.behavior = "ok"
        self._stop = threading.Event()
        self._sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            self._sock.bind(str(self.sock_path))
            os.chmod(self.sock_path, 0o600)
            self._sock.listen(16)
        except Exception:
            self._sock.close()
            raise
        self._thread = threading.Thread(target=self._serve, daemon=True)

    def start(self, *, write_discovery: bool = True, write_active: bool = False) -> None:
        if write_discovery:
            payload = {
                "version": 1,
                "pid": os.getpid(),
                "endpoint": str(self.sock_path),
                "token": self.token,
                "window_id": self.window_id,
                "active_photo_path": self.active_photo,
                "started_at_ms": 1765800000000,
            }
            self.discovery_path.write_text(json.dumps(payload), encoding="utf-8")
            os.chmod(self.discovery_path, 0o600)
            if write_active:
                active = self.ipc_dir / "active.json"
                active.write_text(json.dumps(payload), encoding="utf-8")
                os.chmod(active, 0o600)
        self._thread.start()

    def close(self) -> None:
        self._stop.set()
        try:
            self._sock.close()
        except OSError:
            pass
        self._thread.join(timeout=2)

    def _serve(self) -> None:
        self._sock.settimeout(0.05)
        while not self._stop.is_set():
            try:
                conn, _ = self._sock.accept()
            except TimeoutError:
                continue
            except OSError:
                break
            with conn:
                buf = bytearray()
                while not buf.endswith(b"\n"):
                    chunk = conn.recv(4096)
                    if not chunk:
                        break
                    buf.extend(chunk)
                if not buf:
                    continue
                req = json.loads(buf.decode("utf-8"))
                self.requests.append(req)
                params = req.get("params") or {}
                token = (params.get("_auth") or {}).get("token")
                if token != self.token:
                    resp = {
                        "jsonrpc": "2.0",
                        "id": req["id"],
                        "error": {"code": -32011, "message": "Invalid session token", "data": {"reason": "permission_denied"}},
                    }
                elif self.behavior == "user_revoked":
                    resp = {
                        "jsonrpc": "2.0",
                        "id": req["id"],
                        "error": {"code": -32010, "message": "User clicked Stop Agent", "data": {"reason": "user_revoked", "window_id": self.window_id}},
                    }
                elif self.behavior == "permission_denied":
                    resp = {
                        "jsonrpc": "2.0",
                        "id": req["id"],
                        "error": {"code": -32011, "message": "External takeover disabled", "data": {"reason": "permission_denied"}},
                    }
                elif self.behavior == "unsupported":
                    resp = {
                        "jsonrpc": "2.0",
                        "id": req["id"],
                        "error": {"code": -32012, "message": "HDR takeover unsupported", "data": {"reason": "unsupported"}},
                    }
                elif self.behavior in ("photo_mismatch", "photo_changed"):
                    resp = {
                        "jsonrpc": "2.0",
                        "id": req["id"],
                        "error": {"code": -32602, "message": "Another photo is open; call get_state", "data": {"reason": self.behavior}},
                    }
                elif self.behavior == "jump_confirm" and not params.get("confirm_large_jump", False):
                    resp = {
                        "jsonrpc": "2.0",
                        "id": req["id"],
                        "error": {"code": -32013, "message": "Large jump confirmation required", "data": {"reason": "jump_confirmation_required"}},
                    }
                else:
                    method = req["method"]
                    if method == "capabilities":
                        result = {"protocol_version": 1, "recipe_schema_version": 25, "window_id": self.window_id, "supported_modes": ["sdr", "hdr"]}
                    elif method == "get_state":
                        result = {"photo_path": self.active_photo, "is_raw": True, "rendition": "sdr", "state_ui": {"light.exposure": 0.0}}
                    elif method == "apply_edits":
                        result = {
                            "applied": True,
                            "baseline_snapshot_id": "00000000-0000-4000-8000-000000000001",
                            "undo_transaction_id": "undo-1",
                            "clamped_fields": [],
                            "provenance": params.get("provenance"),
                        }
                    elif method == "render_preview":
                        result = {"preview_path": "/tmp/zero_write.png", "width": 800, "height": 600, "color_space": "srgb", "rendition": "sdr", "zero_write": True}
                    elif method == "get_scopes":
                        result = {"highlight_clip_pct": 0.3, "shadow_clip_pct": 0.5, "oversat_pct": 0.4, "luma_mean": 0.48, "skin_anchor": {"detected": False, "in_target_window": True}, "histogram": {}}
                    elif method in ("release", "stop"):
                        result = {"released": True, "session_id": params.get("session_id")}
                    else:
                        resp = {"jsonrpc": "2.0", "id": req["id"], "error": {"code": -32601, "message": "Method not found"}}
                        conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))
                        continue
                    resp = {"jsonrpc": "2.0", "id": req["id"], "result": result}
                conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))


class V25AndTakeoverTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self) -> None:
        self.fixture = test_adapter.AdapterTests()
        self.fixture.setUp()
        self.addCleanup(self.fixture.temporary.cleanup)

    def test_v25_schemas_and_provenance_request_building(self) -> None:
        recipe_desc = RecipeArguments.model_json_schema()["properties"]["recipe_path"]["description"]
        self.assertIn("SDR v25", recipe_desc)
        self.assertIn("input_profile", recipe_desc)

        preset_extra = SavePresetArguments.model_json_schema()["properties"]["values"]
        self.assertEqual(preset_extra["x_v25_capabilities"]["recipe_schema_version"], 25)
        self.assertEqual(preset_extra["x_v25_capabilities"]["total_parameters"], 120)
        self.assertEqual(len(preset_extra["x_v25_transfer_fields"]), 117)

        sync_props = SyncPhotoEditArguments.model_json_schema()["properties"]
        self.assertIn("source_kind", sync_props)
        self.assertIn("auto_snapshot", sync_props)
        self.assertIn("snapshot_session_id", sync_props)

        photo = self.fixture.input_path
        req = gui_sync._build_sync_photo_edit_request(
            data_dir=self.fixture.root / "appdata",
            photo_canonical=photo,
            adjustments={"exposure": 0.5},
            is_raster=False,
            source_kind="agent_mcp",
            source_note="MCP shadow lift",
            source_timestamp_ms=1765800001234,
            auto_snapshot=True,
            snapshot_session_id="mcp-sess-1",
            snapshot_name="Before MCP edit",
        )
        self.assertEqual(req["source_kind"], "agent_mcp")
        self.assertEqual(req["source_note"], "MCP shadow lift")
        self.assertEqual(req["source_timestamp_ms"], 1765800001234)
        self.assertIs(req["auto_snapshot"], True)
        self.assertEqual(req["snapshot_session_id"], "mcp-sess-1")
        self.assertEqual(req["snapshot_name"], "Before MCP edit")

        with self.assertRaises(AdapterError):
            gui_sync._build_sync_photo_edit_request(
                data_dir=self.fixture.root / "appdata",
                photo_canonical=photo,
                adjustments={"exposure": 0.5},
                is_raster=False,
                source_kind="invalid_actor",
            )
        with self.assertRaises(AdapterError):
            gui_sync._build_sync_photo_edit_request(
                data_dir=self.fixture.root / "appdata",
                photo_canonical=photo,
                adjustments={"exposure": 0.5},
                is_raster=False,
                source_note="x" * 513,
            )

    @unittest.skipUnless(os.name == "posix", "UDS IPC client test runs on POSIX")
    def test_ipc_discovery_permissions_stale_cleanup_and_disambiguation(self) -> None:
        short_tmp = tempfile.TemporaryDirectory(prefix="rl-ipc-", dir="/tmp")
        self.addCleanup(short_tmp.cleanup)
        ipc_dir = Path(short_tmp.name) / "ipc"
        ipc_dir.mkdir(mode=0o700)
        os.chmod(ipc_dir, 0o700)

        w1 = _MockUdsWindowServer(ipc_dir, "win-1", active_photo="/tmp/1.ARW")
        w2 = _MockUdsWindowServer(ipc_dir, "win-2", active_photo="/tmp/2.ARW")
        w1.start(write_discovery=True, write_active=False)
        w2.start(write_discovery=True, write_active=False)
        self.addCleanup(w1.close)
        self.addCleanup(w2.close)

        dead_sock = ipc_dir / "rawlab-agent-v1-99999999-dead.sock"
        dead_sock.write_text("", encoding="utf-8")
        dead_disc = ipc_dir / "window-dead.json"
        dead_disc.write_text(json.dumps({
            "version": 1,
            "pid": 99999999,
            "endpoint": str(dead_sock),
            "token": "x" * 40,
            "window_id": "dead",
            "active_photo_path": None,
            "started_at_ms": 1765800000000,
        }), encoding="utf-8")
        os.chmod(dead_disc, 0o600)

        with self.assertRaises(IpcClientError) as amb_ctx:
            discover_window_session(ipc_dir=ipc_dir)
        self.assertEqual(amb_ctx.exception.code, "ambiguous_window")
        self.assertEqual(len(amb_ctx.exception.data["candidates"]), 2)
        self.assertFalse(dead_disc.exists())
        self.assertFalse(dead_sock.exists())

        chosen = discover_window_session(window_id="win-2", ipc_dir=ipc_dir)
        self.assertEqual(chosen.window_id, "win-2")
        self.assertEqual(len(list_live_windows(ipc_dir=ipc_dir)), 2)

        with self.assertRaises(IpcClientError) as miss_ctx:
            discover_window_session(window_id="missing-win", ipc_dir=ipc_dir)
        self.assertEqual(miss_ctx.exception.code, "window_not_found")

        os.chmod(w1.discovery_path, 0o644)
        with self.assertRaises(IpcClientError) as perm_ctx:
            discover_window_session(window_id="win-1", ipc_dir=ipc_dir)
        self.assertEqual(perm_ctx.exception.code, "permission_denied")
        os.chmod(w1.discovery_path, 0o600)

        client = IpcTakeoverClient(ipc_dir=ipc_dir, window_id="win-1")
        self.assertEqual(client.capabilities()["recipe_schema_version"], 25)
        self.assertEqual(client.get_state()["photo_path"], "/tmp/1.ARW")
        applied = client.apply_edits(
            session_id="sess-1",
            changes={"light.exposure": 0.5},
            provenance={"source_kind": "agent_mcp", "source_note": "test"},
        )
        self.assertTrue(applied["applied"])
        preview = client.render_preview(adjustments_override={"units": "ui", "changes": {"light.exposure": 0.5}})
        self.assertTrue(preview["zero_write"])
        scopes = client.get_scopes()
        self.assertIn("highlight_clip_pct", scopes)
        self.assertTrue(client.release(session_id="sess-1")["released"])
        self.assertTrue(client.stop(session_id="sess-1")["released"])

        for behavior in ("user_revoked", "permission_denied", "unsupported"):
            w1.behavior = behavior
            with self.assertRaises(IpcClientError) as err_ctx:
                client.get_state()
            self.assertEqual(err_ctx.exception.code, behavior)
            if behavior == "user_revoked":
                self.assertEqual(err_ctx.exception.rpc_code, -32010)

        with patch.dict(os.environ, {"RAWLAB_AGENT_IPC_DIR": str(ipc_dir)}):
            env_disc = discover_window_session(window_id="win-1")
            self.assertEqual(env_disc.window_id, "win-1")

    @unittest.skipUnless(os.name == "posix", "UDS MCP takeover test runs on POSIX")
    async def test_mcp_server_enable_takeover_and_error_propagation(self) -> None:
        f = self.fixture
        short_tmp = tempfile.TemporaryDirectory(prefix="rl-mipc-", dir="/tmp")
        self.addCleanup(short_tmp.cleanup)
        ipc_dir = Path(short_tmp.name) / "ipc"
        ipc_dir.mkdir(mode=0o700)
        os.chmod(ipc_dir, 0o700)

        win = _MockUdsWindowServer(ipc_dir, "win-mcp", active_photo=str(f.input_path))
        win.start(write_discovery=True, write_active=True)
        self.addCleanup(win.close)

        params = StdioServerParameters(
            command=sys.executable,
            args=[
                "-m", SERVER_MODULE,
                "--cli", str(f.cli),
                "--read-root", str(f.read_root),
                "--write-root", str(f.write_root),
                "--enable-takeover",
                "--ipc-dir", str(ipc_dir),
            ],
            env={
                **os.environ,
                "PYTHONPATH": TEST_PYTHONPATH,
                "RAWLAB_MCP_TEST_CLI_SCRIPT": str(f.cli),
                "FAKE_ARGV_LOG": str(f.argv_log),
                "FAKE_RECIPE_LOG": str(f.recipe_log),
            },
        )
        async with Client(params) as client:
            tools = {t.name for t in (await client.list_tools()).tools}
            self.assertTrue({
                "takeover_capabilities",
                "takeover_get_state",
                "takeover_apply_edits",
                "takeover_render_preview",
                "takeover_get_scopes",
                "takeover_release",
                "takeover_stop",
            }.issubset(tools))

            caps = await client.call_tool("takeover_capabilities", {})
            self.assertFalse(caps.is_error, str(caps))
            self.assertEqual(caps.structured_content["result"]["recipe_schema_version"], 25)

            applied = await client.call_tool("takeover_apply_edits", {
                "session_id": "mcp-takeover-1",
                "changes": {"light.exposure": 0.75},
                "provenance": {"source_kind": "agent_mcp", "source_note": "MCP takeover lift"},
            })
            self.assertFalse(applied.is_error, str(applied))
            self.assertTrue(applied.structured_content["result"]["applied"])

            win.behavior = "user_revoked"
            revoked = await client.call_tool("takeover_get_state", {})
            self.assertTrue(revoked.is_error)
            self.assertEqual(revoked.structured_content["error"]["code"], "user_revoked")

            win.behavior = "permission_denied"
            denied = await client.call_tool("takeover_get_state", {})
            self.assertTrue(denied.is_error)
            self.assertEqual(denied.structured_content["error"]["code"], "permission_denied")

            win.behavior = "unsupported"
            unsupp = await client.call_tool("takeover_get_state", {})
            self.assertTrue(unsupp.is_error)
            self.assertEqual(unsupp.structured_content["error"]["code"], "unsupported")

            for reason in ("photo_mismatch", "photo_changed"):
                win.behavior = reason
                refused = await client.call_tool("takeover_apply_edits", {
                    "session_id": "mcp-takeover-1", "target_photo_path": str(f.input_path), "changes": {"light.exposure": 0.75},
                })
                self.assertTrue(refused.is_error)
                self.assertEqual(refused.structured_content["error"]["code"], reason)
                self.assertIn("call get_state", refused.structured_content["error"]["message"])


if __name__ == "__main__":
    unittest.main()
