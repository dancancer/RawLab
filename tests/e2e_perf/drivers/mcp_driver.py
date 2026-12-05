"""Persistent stdio JSON-RPC client for `rawlab_mcp` with non-intrusive CLI spawn spy."""

from __future__ import annotations

import asyncio
from dataclasses import dataclass
import json
import os
from pathlib import Path
import queue
import sys
import threading
import time
from typing import TYPE_CHECKING, Any

from tests.e2e_perf.config import E2EConfig

if TYPE_CHECKING:
    from mcp import ClientSession

_SPY_SCRIPT_BODY = """#!/usr/bin/env python3
import json, os, sys, time

log_path = os.environ.get("RAWLAB_E2E_SPAWN_LOG", "")
real_cli = os.environ["RAWLAB_E2E_REAL_CLI"]
if log_path:
    entry = json.dumps({"ts_ns": time.time_ns(), "pid": os.getpid(), "argv": sys.argv[1:]}) + "\\n"
    fd = os.open(log_path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o644)
    try:
        os.write(fd, entry.encode("utf-8"))
    finally:
        os.close(fd)
os.execv(real_cli, [real_cli, *sys.argv[1:]])
"""


@dataclass(frozen=True)
class McpToolResult:
    tool_name: str
    is_error: bool
    structured_content: dict[str, Any] | None
    text: str
    elapsed_ms: float
    spawn_delta: int
    spawns: list[dict[str, Any]]


class McpSession:
    """Synchronous-friendly wrapper around a live `mcp.Client` stdio session."""

    def __init__(
        self,
        *,
        config: E2EConfig,
        read_roots: list[Path],
        write_roots: list[Path],
        enable_gui_sync: bool = False,
        data_dir: Path | None = None,
        work_dir: Path,
    ) -> None:
        self.config = config
        self.work_dir = work_dir
        self.work_dir.mkdir(parents=True, exist_ok=True)
        self.spy_path = self.work_dir / "sony2fuji_spy.py"
        self.spawn_log_path = self.work_dir / "spawn_log.jsonl"
        self.spy_path.write_text(_SPY_SCRIPT_BODY, encoding="utf-8")
        self.spy_path.chmod(0o755)
        self.spawn_log_path.write_text("", encoding="utf-8")

        args = ["-m", "rawlab_mcp", "--cli", str(self.spy_path)]
        for rr in read_roots:
            args.extend(["--read-root", str(rr)])
        for wr in write_roots:
            args.extend(["--write-root", str(wr)])
        if enable_gui_sync:
            args.append("--enable-gui-sync")
            if data_dir is not None:
                args.extend(["--data-dir", str(data_dir)])

        mcp_src = str(self.config.effective_repo_root / "tools/mcp/src")
        prev_pp = os.environ.get("PYTHONPATH", "")
        pythonpath = f"{mcp_src}{os.pathsep}{prev_pp}" if prev_pp else mcp_src
        env = {
            **os.environ,
            "PYTHONPATH": pythonpath,
            "RAWLAB_E2E_REAL_CLI": str(self.config.cli_bin),
            "RAWLAB_E2E_SPAWN_LOG": str(self.spawn_log_path),
        }
        from mcp import StdioServerParameters

        venv_py = self.config.effective_repo_root / "tools/mcp/.venv/bin/python"
        server_python = str(venv_py) if venv_py.is_file() else sys.executable
        self._server_params = StdioServerParameters(
            command=server_python,
            args=args,
            env=env,
        )
        self._loop: asyncio.AbstractEventLoop | None = None
        self._thread: threading.Thread | None = None
        self._ready = threading.Event()
        self._stop_req: asyncio.Event | None = None
        self._client: ClientSession | None = None
        self._startup_error: BaseException | None = None

    def __enter__(self) -> "McpSession":
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def start(self) -> None:
        if self._thread is not None:
            return
        self._ready.clear()

        def _runner() -> None:
            loop = asyncio.new_event_loop()
            asyncio.set_event_loop(loop)
            self._loop = loop
            self._stop_req = asyncio.Event()

            async def _lifecycle() -> None:
                try:
                    from mcp import ClientSession
                    from mcp.client.stdio import stdio_client

                    async with stdio_client(self._server_params) as (read_stream, write_stream):
                        async with ClientSession(read_stream, write_stream) as client:
                            await client.initialize()
                            self._client = client
                            self._ready.set()
                            assert self._stop_req is not None
                            await self._stop_req.wait()
                except BaseException as exc:
                    self._startup_error = exc
                    self._ready.set()
                finally:
                    self._client = None

            try:
                loop.run_until_complete(_lifecycle())
            finally:
                loop.close()

        self._thread = threading.Thread(target=_runner, name="rawlab-mcp-e2e-client", daemon=True)
        self._thread.start()
        self._ready.wait(timeout=30.0)
        if self._startup_error is not None:
            raise RuntimeError(f"MCP client startup failed: {self._startup_error}") from self._startup_error
        if self._client is None:
            raise RuntimeError("MCP client failed to become ready within 30s")

    def close(self) -> None:
        if self._loop is not None and self._stop_req is not None and not self._loop.is_closed():
            self._loop.call_soon_threadsafe(self._stop_req.set)
        if self._thread is not None:
            self._thread.join(timeout=15.0)
            self._thread = None
        self._loop = None

    def read_spawns(self) -> list[dict[str, Any]]:
        if not self.spawn_log_path.is_file():
            return []
        out: list[dict[str, Any]] = []
        for line in self.spawn_log_path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line:
                out.append(json.loads(line))
        return out

    def spawn_count(self) -> int:
        return len(self.read_spawns())

    def list_tools(self) -> list[str]:
        if self._loop is None or self._client is None:
            raise RuntimeError("MCP session is not started")

        async def _op() -> list[str]:
            assert self._client is not None
            tools = await self._client.list_tools()
            return [t.name for t in tools.tools]

        fut = asyncio.run_coroutine_threadsafe(_op(), self._loop)
        return fut.result(timeout=30.0)

    def call_tool(
        self,
        name: str,
        arguments: dict[str, Any] | None = None,
        *,
        timeout: float = 180.0,
    ) -> McpToolResult:
        if self._loop is None or self._client is None:
            raise RuntimeError("MCP session is not started")

        before = self.spawn_count()
        t0 = time.perf_counter()

        async def _op():
            assert self._client is not None
            return await self._client.call_tool(name, arguments or {})

        fut = asyncio.run_coroutine_threadsafe(_op(), self._loop)
        res = fut.result(timeout=timeout)
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        all_spawns = self.read_spawns()
        delta_spawns = all_spawns[before:]
        text_parts = []
        for c in getattr(res, "content", []) or []:
            txt = getattr(c, "text", None)
            if txt:
                text_parts.append(txt)
        is_err = bool(getattr(res, "isError", getattr(res, "is_error", False)))
        structured = getattr(res, "structuredContent", getattr(res, "structured_content", None))
        return McpToolResult(
            tool_name=name,
            is_error=is_err,
            structured_content=structured,
            text="\n".join(text_parts),
            elapsed_ms=round(elapsed_ms, 3),
            spawn_delta=len(delta_spawns),
            spawns=delta_spawns,
        )

    def call_tool_and_cancel(
        self,
        name: str,
        arguments: dict[str, Any],
        *,
        cancel_after_s: float = 0.05,
        timeout: float = 30.0,
    ) -> bool:
        """Start a tool call and cancel the async task mid-flight; returns True if cancelled/aborted cleanly."""
        if self._loop is None or self._client is None:
            raise RuntimeError("MCP session is not started")

        result_q: queue.Queue[str] = queue.Queue()

        async def _cancellable() -> None:
            assert self._client is not None
            task = asyncio.create_task(self._client.call_tool(name, arguments))
            await asyncio.sleep(cancel_after_s)
            if not task.done():
                task.cancel()
            try:
                await task
                result_q.put("completed")
            except asyncio.CancelledError:
                result_q.put("cancelled")
            except Exception as exc:
                result_q.put(f"error:{exc}")

        fut = asyncio.run_coroutine_threadsafe(_cancellable(), self._loop)
        fut.result(timeout=timeout)
        outcome = result_q.get(timeout=5.0)
        return outcome in ("cancelled", "completed") or outcome.startswith("error:")


class McpDriverFactory:
    def __init__(self, config: E2EConfig) -> None:
        self.config = config

    def open(
        self,
        *,
        read_roots: list[Path],
        write_roots: list[Path],
        enable_gui_sync: bool = False,
        data_dir: Path | None = None,
        work_dir: Path | None = None,
    ) -> McpSession:
        resolved_work = work_dir or (self.config.work_dir / f"mcp_{os.getpid()}_{time.time_ns()}")
        return McpSession(
            config=self.config,
            read_roots=read_roots,
            write_roots=write_roots,
            enable_gui_sync=enable_gui_sync,
            data_dir=data_dir,
            work_dir=resolved_work,
        )
