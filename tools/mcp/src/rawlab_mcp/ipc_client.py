"""Local-only JSON-RPC 2.0 IPC client for RawLab desktop window takeover (agent-ipc-v1)."""

from __future__ import annotations

import asyncio
from dataclasses import dataclass
import json
import os
from pathlib import Path
import socket
import stat
import sys
from typing import Any

from .errors import AdapterError


IPC_PROTOCOL_VERSION = 1
RECIPE_SCHEMA_VERSION = 25
MAX_FRAME_BYTES = 16 * 1024 * 1024  # 16777216 bytes
MIN_TOKEN_LENGTH = 32
REQUIRED_DISCOVERY_KEYS = (
    "version",
    "pid",
    "endpoint",
    "token",
    "window_id",
    "active_photo_path",
    "started_at_ms",
)

TAKEOVER_METHODS = frozenset({
    "capabilities",
    "get_state",
    "apply_edits",
    "render_preview",
    "get_scopes",
    "release",
    "stop",
})

JSONRPC_ERROR_MAP: dict[int, str] = {
    -32602: "invalid_params",
    -32601: "method_not_found",
    -32004: "window_not_found",
    -32010: "user_revoked",
    -32011: "permission_denied",
    -32012: "unsupported",
    -32013: "jump_confirmation_required",
    -32014: "user_declined_jump",
    -32015: "busy",
}


class IpcClientError(AdapterError):
    """Error raised during local IPC discovery, framing, or remote JSON-RPC execution."""

    def __init__(
        self,
        message: str,
        code: str = "processing_error",
        status: int | None = None,
        *,
        rpc_code: int | None = None,
        data: Any = None,
    ):
        super().__init__(message, code, status)
        self.rpc_code = rpc_code
        self.data = data


@dataclass(frozen=True)
class WindowDiscovery:
    version: int
    pid: int
    endpoint: str
    token: str
    window_id: str
    active_photo_path: str | None
    started_at_ms: int
    discovery_path: Path


def default_ipc_dir(override: Path | str | None = None) -> Path:
    if override is not None:
        return Path(os.path.expanduser(str(override)))
    env_dir = os.environ.get("RAWLAB_AGENT_IPC_DIR")
    if env_dir:
        return Path(os.path.expanduser(env_dir))
    if sys.platform == "darwin":
        return Path.home() / "Library" / "Application Support" / "RawLab" / "Agent"
    if os.name == "nt":
        local_app_data = os.environ.get("LOCALAPPDATA")
        base = Path(local_app_data) if local_app_data else (Path.home() / "AppData" / "Local")
        return base / "RawLab" / "Agent"
    xdg_data_home = os.environ.get("XDG_DATA_HOME")
    base = Path(xdg_data_home) if xdg_data_home else (Path.home() / ".local" / "share")
    return base / "RawLab" / "Agent"


def _validate_window_id(window_id: str) -> str:
    if not isinstance(window_id, str) or not window_id:
        raise IpcClientError("window_id must be a nonempty string", "invalid_argument")
    if "/" in window_id or "\\" in window_id or "\x00" in window_id or window_id in (".", "..") or ".." in window_id:
        raise IpcClientError("window_id contains forbidden path characters", "invalid_argument")
    return window_id


def _check_posix_private_dir(path: Path) -> None:
    if os.name != "posix" or not path.exists() and not os.path.islink(path):
        return
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        return
    except OSError as exc:
        raise IpcClientError(f"Cannot inspect IPC directory permissions: {exc}", "permission_denied") from exc
    if stat.S_ISLNK(st.st_mode) or not stat.S_ISDIR(st.st_mode):
        raise IpcClientError("IPC discovery directory must be a real directory, not a symlink", "permission_denied")
    if hasattr(os, "getuid") and st.st_uid != os.getuid():
        raise IpcClientError("IPC discovery directory is not owned by the current user", "permission_denied")
    if (st.st_mode & 0o077) != 0:
        raise IpcClientError("IPC discovery directory permissions must be 0700 (no group/other access)", "permission_denied")


def _check_posix_private_file(path: Path, *, allow_socket: bool = False) -> None:
    if os.name != "posix":
        return
    try:
        st = os.lstat(path)
    except FileNotFoundError:
        raise IpcClientError(f"IPC path not found: {path}", "window_not_found")
    except OSError as exc:
        raise IpcClientError(f"Cannot stat IPC path: {exc}", "permission_denied") from exc
    if stat.S_ISLNK(st.st_mode):
        raise IpcClientError(f"IPC path must not be a symlink: {path}", "permission_denied")
    if allow_socket:
        if not stat.S_ISSOCK(st.st_mode):
            raise IpcClientError(f"IPC endpoint is not a Unix domain socket: {path}", "permission_denied")
    elif not stat.S_ISREG(st.st_mode):
        raise IpcClientError(f"IPC discovery path must be a regular file: {path}", "permission_denied")
    if hasattr(os, "getuid") and st.st_uid != os.getuid():
        raise IpcClientError(f"IPC file is not owned by the current user: {path}", "permission_denied")
    if (st.st_mode & 0o077) != 0:
        raise IpcClientError(f"IPC file permissions must be 0600 (no group/other access): {path}", "permission_denied")


def is_pid_alive(pid: int) -> bool:
    if type(pid) is not int or pid <= 0:
        return False
    if os.name == "nt":
        try:
            import ctypes

            kernel32 = ctypes.windll.kernel32
            PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
            STILL_ACTIVE = 259
            handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
            if not handle:
                return False
            try:
                exit_code = ctypes.c_ulong(0)
                if not kernel32.GetExitCodeProcess(handle, ctypes.byref(exit_code)):
                    return False
                return exit_code.value == STILL_ACTIVE
            finally:
                kernel32.CloseHandle(handle)
        except Exception:
            return False
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False


def _probe_endpoint(endpoint: str, *, timeout: float = 1.0) -> bool:
    if os.name == "nt":
        if not endpoint.startswith("\\\\.\\pipe\\"):
            return False
        try:
            import ctypes

            kernel32 = ctypes.windll.kernel32
            return bool(kernel32.WaitNamedPipeW(str(endpoint), int(max(100, timeout * 1000))))
        except Exception:
            return False
    sock_path = Path(endpoint)
    if not sock_path.exists():
        return False
    try:
        _check_posix_private_file(sock_path, allow_socket=True)
    except IpcClientError:
        return False
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        sock.settimeout(timeout)
        sock.connect(endpoint)
        return True
    except OSError:
        return False
    finally:
        sock.close()


def _parse_discovery_file(path: Path) -> WindowDiscovery | None:
    _check_posix_private_file(path, allow_socket=False)
    try:
        raw = path.read_text(encoding="utf-8")
        data = json.loads(raw)
    except (OSError, UnicodeError, ValueError):
        return None
    if not isinstance(data, dict):
        return None
    for key in REQUIRED_DISCOVERY_KEYS:
        if key not in data:
            return None
    version = data["version"]
    pid = data["pid"]
    endpoint = data["endpoint"]
    token = data["token"]
    window_id = data["window_id"]
    active_photo_path = data["active_photo_path"]
    started_at_ms = data["started_at_ms"]
    if type(version) is not int or version != 1:
        return None
    if type(pid) is not int or pid <= 0:
        return None
    if not isinstance(endpoint, str) or not endpoint.strip():
        return None
    if not isinstance(token, str) or len(token) < MIN_TOKEN_LENGTH:
        return None
    if not isinstance(window_id, str) or not window_id.strip():
        return None
    try:
        _validate_window_id(window_id)
    except IpcClientError:
        return None
    if active_photo_path is not None and not isinstance(active_photo_path, str):
        return None
    if type(started_at_ms) is not int or started_at_ms < 0:
        return None
    expanded_endpoint = os.path.expanduser(endpoint)
    return WindowDiscovery(
        version=version,
        pid=pid,
        endpoint=expanded_endpoint,
        token=token,
        window_id=window_id,
        active_photo_path=active_photo_path,
        started_at_ms=started_at_ms,
        discovery_path=path,
    )


def _unlink_stale(discovery_file: Path, discovery: WindowDiscovery | None, base_dir: Path) -> None:
    try:
        if discovery_file.exists() and not discovery_file.is_symlink():
            discovery_file.unlink(missing_ok=True)
    except OSError:
        pass
    if discovery is not None and os.name != "nt":
        try:
            sock_path = Path(discovery.endpoint)
            base_real = Path(os.path.realpath(base_dir))
            sock_real = Path(os.path.realpath(sock_path.parent)) / sock_path.name
            if sock_real.parent == base_real and sock_path.exists() and not sock_path.is_symlink():
                sock_path.unlink(missing_ok=True)
        except OSError:
            pass


def _is_live_discovery(discovery: WindowDiscovery) -> bool:
    if not is_pid_alive(discovery.pid):
        return False
    return _probe_endpoint(discovery.endpoint)


def _iter_discovery_files(base_dir: Path) -> list[Path]:
    files: list[Path] = []
    if base_dir.is_dir():
        files.extend(sorted(base_dir.glob("window-*.json")))
        sessions_dir = base_dir / "ipc-sessions"
        if sessions_dir.is_dir() and not sessions_dir.is_symlink():
            files.extend(sorted(sessions_dir.glob("*.json")))
    return files


def list_live_windows(*, ipc_dir: Path | str | None = None, cleanup_stale: bool = True) -> list[WindowDiscovery]:
    base_dir = default_ipc_dir(ipc_dir)
    if not base_dir.exists():
        return []
    _check_posix_private_dir(base_dir)
    live: list[WindowDiscovery] = []
    seen_window_ids: set[str] = set()
    for path in _iter_discovery_files(base_dir):
        disc = _parse_discovery_file(path)
        if disc is None:
            if cleanup_stale:
                _unlink_stale(path, None, base_dir)
            continue
        if not _is_live_discovery(disc):
            if cleanup_stale:
                _unlink_stale(path, disc, base_dir)
            continue
        if disc.window_id not in seen_window_ids:
            seen_window_ids.add(disc.window_id)
            live.append(disc)
    return live


def discover_window_session(
    *,
    window_id: str | None = None,
    ipc_dir: Path | str | None = None,
) -> WindowDiscovery:
    base_dir = default_ipc_dir(ipc_dir)
    if not base_dir.exists():
        raise IpcClientError(
            "No live RawLab desktop window found (IPC discovery directory does not exist)",
            "window_not_found",
            rpc_code=-32004,
        )
    _check_posix_private_dir(base_dir)

    if window_id is not None:
        clean_id = _validate_window_id(window_id)
        candidate = base_dir / f"window-{clean_id}.json"
        if not candidate.exists() and not candidate.is_symlink():
            # Fallback check across ipc-sessions/*.json if present
            for fallback in _iter_discovery_files(base_dir):
                disc = _parse_discovery_file(fallback)
                if disc is not None and disc.window_id == clean_id:
                    if _is_live_discovery(disc):
                        return disc
                    _unlink_stale(fallback, disc, base_dir)
            raise IpcClientError(
                f"RawLab window '{clean_id}' not found",
                "window_not_found",
                rpc_code=-32004,
                data={"reason": "window_not_found", "window_id": clean_id},
            )
        disc = _parse_discovery_file(candidate)
        if disc is None or disc.window_id != clean_id or not _is_live_discovery(disc):
            _unlink_stale(candidate, disc, base_dir)
            raise IpcClientError(
                f"RawLab window '{clean_id}' is not running (stale discovery cleaned)",
                "window_not_found",
                rpc_code=-32004,
                data={"reason": "window_not_found", "window_id": clean_id},
            )
        return disc

    # Check active.json / ipc-active.json when window_id is omitted
    for active_name in ("active.json", "ipc-active.json"):
        active_path = base_dir / active_name
        if active_path.exists() or active_path.is_symlink():
            disc = _parse_discovery_file(active_path)
            if disc is not None and _is_live_discovery(disc):
                return disc
            _unlink_stale(active_path, disc, base_dir)

    live = list_live_windows(ipc_dir=base_dir, cleanup_stale=True)
    if not live:
        raise IpcClientError(
            "No live RawLab desktop window found",
            "window_not_found",
            rpc_code=-32004,
            data={"reason": "window_not_found"},
        )
    if len(live) == 1:
        return live[0]
    candidates = [
        {"window_id": w.window_id, "active_photo_path": w.active_photo_path}
        for w in live
    ]
    raise IpcClientError(
        f"Multiple live RawLab windows found ({len(live)}); specify --window-id",
        "ambiguous_window",
        rpc_code=-32004,
        data={"reason": "ambiguous_window", "candidates": candidates},
    )


def _map_jsonrpc_error(err_obj: dict[str, Any]) -> IpcClientError:
    rpc_code = err_obj.get("code")
    message = str(err_obj.get("message") or "Local IPC RPC failed")
    data = err_obj.get("data")
    reason = data.get("reason") if isinstance(data, dict) else None

    if rpc_code == -32010 or reason == "user_revoked":
        return IpcClientError(message, "user_revoked", rpc_code=-32010, data=data)
    if rpc_code == -32011 or reason == "permission_denied":
        return IpcClientError(message, "permission_denied", rpc_code=-32011, data=data)
    if rpc_code == -32012 or reason == "unsupported":
        return IpcClientError(message, "unsupported", status=2, rpc_code=-32012, data=data)
    if rpc_code == -32013 or reason == "jump_confirmation_required":
        return IpcClientError(message, "jump_confirmation_required", rpc_code=-32013, data=data)
    if rpc_code == -32014 or reason == "user_declined_jump":
        return IpcClientError(message, "user_declined_jump", rpc_code=-32014, data=data)
    if rpc_code == -32015 or reason == "busy":
        return IpcClientError(message, "busy", rpc_code=-32015, data=data)
    if rpc_code == -32004:
        mapped = reason if reason in ("window_not_found", "ambiguous_window") else "window_not_found"
        return IpcClientError(message, mapped, rpc_code=-32004, data=data)
    if isinstance(rpc_code, int) and rpc_code in JSONRPC_ERROR_MAP:
        return IpcClientError(message, JSONRPC_ERROR_MAP[rpc_code], rpc_code=rpc_code, data=data)
    return IpcClientError(message, "processing_error", rpc_code=rpc_code if isinstance(rpc_code, int) else None, data=data)


def _send_ndjson_uds(endpoint: str, payload_bytes: bytes, timeout: float) -> bytes:
    _check_posix_private_file(Path(endpoint), allow_socket=True)
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        sock.settimeout(timeout)
        sock.connect(endpoint)
        sock.sendall(payload_bytes)
        buf = bytearray()
        while True:
            chunk = sock.recv(65536)
            if not chunk:
                break
            buf.extend(chunk)
            if len(buf) > MAX_FRAME_BYTES:
                raise IpcClientError("IPC response exceeds max_frame_bytes (16 MiB)", "processing_error")
            nl = buf.find(b"\n")
            if nl != -1:
                return bytes(buf[:nl])
        if not buf:
            raise IpcClientError("IPC peer closed connection without a response", "processing_error")
        return bytes(buf)
    except TimeoutError as exc:
        raise IpcClientError("IPC request timed out", "processing_error") from exc
    except OSError as exc:
        raise IpcClientError(f"IPC socket communication failed: {exc}", "processing_error") from exc
    finally:
        sock.close()


def _send_ndjson_named_pipe(endpoint: str, payload_bytes: bytes, timeout: float) -> bytes:
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.windll.kernel32
    GENERIC_READ = 0x80000000
    GENERIC_WRITE = 0x40000000
    OPEN_EXISTING = 3
    SECURITY_SQOS_PRESENT = 0x00100000
    SECURITY_IDENTIFICATION = 0x00010000
    INVALID_HANDLE_VALUE = wintypes.HANDLE(-1).value

    if not kernel32.WaitNamedPipeW(str(endpoint), int(max(100, timeout * 1000))):
        raise IpcClientError(f"Named pipe unavailable: {endpoint}", "window_not_found", rpc_code=-32004)
    handle = kernel32.CreateFileW(
        str(endpoint),
        GENERIC_READ | GENERIC_WRITE,
        0,
        None,
        OPEN_EXISTING,
        SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
        None,
    )
    if handle == INVALID_HANDLE_VALUE:
        raise IpcClientError(f"Could not open named pipe: {endpoint}", "permission_denied", rpc_code=-32011)
    try:
        written = wintypes.DWORD(0)
        ok = kernel32.WriteFile(handle, payload_bytes, len(payload_bytes), ctypes.byref(written), None)
        if not ok or written.value != len(payload_bytes):
            raise IpcClientError("Failed writing JSON-RPC request to named pipe", "processing_error")
        buf = bytearray()
        chunk_buf = ctypes.create_string_buffer(65536)
        read_bytes = wintypes.DWORD(0)
        while True:
            ok_read = kernel32.ReadFile(handle, chunk_buf, 65536, ctypes.byref(read_bytes), None)
            if read_bytes.value > 0:
                buf.extend(chunk_buf.raw[:read_bytes.value])
                if len(buf) > MAX_FRAME_BYTES:
                    raise IpcClientError("IPC response exceeds max_frame_bytes (16 MiB)", "processing_error")
                nl = buf.find(b"\n")
                if nl != -1:
                    return bytes(buf[:nl])
            if not ok_read or read_bytes.value == 0:
                break
        if not buf:
            raise IpcClientError("IPC peer closed named pipe without response", "processing_error")
        return bytes(buf)
    finally:
        kernel32.CloseHandle(handle)


def _send_ndjson(endpoint: str, payload_bytes: bytes, timeout: float) -> bytes:
    if len(payload_bytes) > MAX_FRAME_BYTES:
        raise IpcClientError("IPC request exceeds max_frame_bytes (16 MiB)", "invalid_argument")
    if os.name == "nt":
        return _send_ndjson_named_pipe(endpoint, payload_bytes, timeout)
    return _send_ndjson_uds(endpoint, payload_bytes, timeout)


class IpcTakeoverClient:
    """Synchronous + async local JSON-RPC 2.0 client for desktop window_takeover mode."""

    def __init__(
        self,
        *,
        ipc_dir: Path | str | None = None,
        window_id: str | None = None,
        timeout: float = 30.0,
    ):
        self.ipc_dir = ipc_dir
        self.window_id = window_id
        self.timeout = timeout
        self._next_id = 1
        self._discovery: WindowDiscovery | None = None

    def discover(self, *, refresh: bool = False) -> WindowDiscovery:
        if self._discovery is None or refresh:
            self._discovery = discover_window_session(
                window_id=self.window_id,
                ipc_dir=self.ipc_dir,
            )
        return self._discovery

    def call(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        if method not in TAKEOVER_METHODS:
            raise IpcClientError(f"Unsupported IPC method: {method}", "unsupported", status=2, rpc_code=-32012)
        disc = self.discover()
        req_id = self._next_id
        self._next_id += 1
        req_params = dict(params or {})
        req_params["_auth"] = {"token": disc.token}
        req_params.setdefault("window_id", disc.window_id)
        frame = json.dumps(
            {
                "jsonrpc": "2.0",
                "id": req_id,
                "method": method,
                "params": req_params,
            },
            ensure_ascii=False,
            allow_nan=False,
        ) + "\n"
        raw_resp = _send_ndjson(disc.endpoint, frame.encode("utf-8"), self.timeout)
        try:
            resp = json.loads(raw_resp.decode("utf-8"))
        except (UnicodeDecodeError, ValueError) as exc:
            raise IpcClientError(f"Invalid JSON-RPC response from desktop IPC: {exc}", "processing_error") from exc
        if not isinstance(resp, dict) or resp.get("jsonrpc") != "2.0" or resp.get("id") != req_id:
            raise IpcClientError("JSON-RPC response envelope or id mismatch", "processing_error")
        if "error" in resp and resp["error"] is not None:
            if not isinstance(resp["error"], dict):
                raise IpcClientError("Malformed JSON-RPC error object", "processing_error")
            raise _map_jsonrpc_error(resp["error"])
        result = resp.get("result")
        if not isinstance(result, dict):
            raise IpcClientError("JSON-RPC result must be an object", "processing_error")
        return result

    async def call_async(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        return await asyncio.to_thread(self.call, method, params)

    def capabilities(self) -> dict[str, Any]:
        return self.call("capabilities")

    def get_state(self) -> dict[str, Any]:
        return self.call("get_state")

    def apply_edits(
        self,
        *,
        mode: str = "diff",
        units: str = "ui",
        changes: dict[str, Any],
        session_id: str | None = None,
        target_photo_path: str | None = None,
        mask_stack: list[dict[str, Any]] | None = None,
        confirm_large_jump: bool = False,
        provenance: dict[str, Any] | None = None,
        undo_group_label: str | None = None,
    ) -> dict[str, Any]:
        params: dict[str, Any] = {
            "mode": mode,
            "units": units,
            "changes": changes,
            "confirm_large_jump": bool(confirm_large_jump),
            "provenance": provenance or {"source_kind": "agent_mcp", "source_note": ""},
        }
        if session_id is not None:
            params["session_id"] = session_id
        if target_photo_path is not None:
            params["target_photo_path"] = target_photo_path
        if mask_stack is not None:
            params["mask_stack"] = mask_stack
        if undo_group_label is not None:
            params["undo_group_label"] = undo_group_label
        return self.call("apply_edits", params)

    def render_preview(
        self,
        *,
        target_photo_path: str | None = None,
        max_edge_px: int | None = None,
        format: str | None = None,
        adjustments_override: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        params: dict[str, Any] = {}
        if target_photo_path is not None:
            params["target_photo_path"] = target_photo_path
        if max_edge_px is not None:
            params["max_edge_px"] = max_edge_px
        if format is not None:
            params["format"] = format
        if adjustments_override is not None:
            params["adjustments_override"] = adjustments_override
        return self.call("render_preview", params)

    def get_scopes(
        self,
        *,
        target_photo_path: str | None = None,
        roi_normalized: dict[str, float] | None = None,
        include_histogram: bool = True,
        include_skin_anchor: bool = True,
    ) -> dict[str, Any]:
        params: dict[str, Any] = {
            "include_histogram": bool(include_histogram),
            "include_skin_anchor": bool(include_skin_anchor),
        }
        if target_photo_path is not None:
            params["target_photo_path"] = target_photo_path
        if roi_normalized is not None:
            params["roi_normalized"] = roi_normalized
        return self.call("get_scopes", params)

    def release(self, *, session_id: str | None = None) -> dict[str, Any]:
        params = {"session_id": session_id} if session_id is not None else {}
        return self.call("release", params)

    def stop(self, *, session_id: str | None = None) -> dict[str, Any]:
        params = {"session_id": session_id} if session_id is not None else {}
        return self.call("stop", params)
