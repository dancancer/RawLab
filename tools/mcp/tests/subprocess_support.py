"""Test-only support for running Python fake CLIs as direct Windows children."""
import asyncio
import ctypes
import os
from pathlib import Path
import sys
from unittest.mock import patch


_spawn = asyncio.create_subprocess_exec
_SYNCHRONIZE = 0x00100000
_ERROR_INVALID_PARAMETER = 87
_WAIT_OBJECT_0 = 0
_WAIT_TIMEOUT = 258


async def spawn_python_cli(program, *arguments, **options):
    script = options.get("env", {}).get("RAWLAB_MCP_TEST_CLI_SCRIPT")
    if os.name == "nt" and script and Path(program) == Path(script):
        return await _spawn(sys.executable, program, *arguments, **options)
    return await _spawn(program, *arguments, **options)


def python_cli_patch():
    return patch("asyncio.create_subprocess_exec", spawn_python_cli)


def process_exited(pid):
    if os.name != "nt":
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return True
        return False

    from ctypes import wintypes
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel.WaitForSingleObject.restype = wintypes.DWORD
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel.CloseHandle.restype = wintypes.BOOL
    handle = kernel.OpenProcess(_SYNCHRONIZE, False, pid)
    if not handle:
        error = ctypes.get_last_error()
        if error == _ERROR_INVALID_PARAMETER:
            return True
        raise ctypes.WinError(error)
    try:
        result = kernel.WaitForSingleObject(handle, 0)
        if result == _WAIT_OBJECT_0:
            return True
        if result == _WAIT_TIMEOUT:
            return False
        raise ctypes.WinError(ctypes.get_last_error())
    finally:
        kernel.CloseHandle(handle)
