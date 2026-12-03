"""On-demand compiler & JSON-in/JSON-out driver for `cabi_probe.cpp`."""

from __future__ import annotations

from dataclasses import dataclass
import json
import os
from pathlib import Path
import platform
import subprocess
import time
from typing import Any

from tests.e2e_perf.config import E2EConfig


@dataclass(frozen=True)
class CabiResult:
    cmd: list[str]
    returncode: int
    data: dict[str, Any]
    wall_ms: float
    stdout: str
    stderr: str

    @property
    def ok(self) -> bool:
        return self.returncode == 0 and bool(self.data.get("ok"))


class CabiDriver:
    """Compiles `cabi_probe.cpp` lazily into `.cache/tmp/e2e_perf/bin/cabi_probe` and runs subcommands."""

    def __init__(self, config: E2EConfig) -> None:
        self.config = config
        self.source_path = Path(__file__).resolve().parent / "cabi_probe.cpp"
        exe_name = "cabi_probe.exe" if platform.system() == "Windows" else "cabi_probe"
        self.bin_path = self.config.bin_dir / exe_name
        self._compiled = False

    def _needs_rebuild(self) -> bool:
        if not self.bin_path.is_file():
            return True
        stamp_path = self.bin_path.with_suffix(".build_dir")
        if not stamp_path.is_file() or stamp_path.read_text(encoding="utf-8").strip() != str(self.config.build_dir):
            return True
        bin_mtime = self.bin_path.stat().st_mtime
        deps = [
            self.source_path,
            self.config.repo_root / "lutools/include/sony2fuji/ffi/sony2fuji_c.h",
            self.config.repo_root / "lutools/include/sony2fuji/ffi/sony2fuji_hdr.h",
            self.config.repo_root / "lutools/include/sony2fuji/gui_store.h",
            self.config.build_dir / "libsony2fuji_core.a",
        ]
        for dep in deps:
            if dep.is_file() and dep.stat().st_mtime > bin_mtime:
                return True
        return False

    def ensure_built(self, *, force: bool = False) -> Path:
        if self._compiled and not force and self.bin_path.is_file():
            return self.bin_path
        self.config.ensure_runtime_dirs()
        if not force and not self._needs_rebuild():
            self._compiled = True
            return self.bin_path

        if platform.system() != "Darwin":
            raise RuntimeError(
                f"Local cabi_probe compilation is configured for macOS; on {platform.system()} "
                "compile cabi_probe.cpp against build_dir or pass prebuilt binary."
            )

        build_root = self.config.repo_root
        if len(self.config.build_dir.parents) >= 2:
            cand_root = self.config.build_dir.parents[1]
            if (cand_root / "RawLabMac/tests/lib/compile.sh").is_file():
                build_root = cand_root
        root_q = str(build_root)
        out_q = str(self.bin_path)
        src_q = str(self.source_path)
        script = f'''
set -euo pipefail
ROOT="{root_q}"
export RAWLAB_BUILD_DIR="{self.config.build_dir}"
export RAWLAB_LUTOOLS_BUILD_DIR="{self.config.build_dir}"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_native_env
for opt_lib in "$RAWLAB_BUILD_DIR/librawlab_cpu_executor.a" "$RAWLAB_BUILD_DIR/highway/libhwy.a"; do
    if [ -f "$opt_lib" ]; then
        case " ${{CORE_LINK[*]}} " in
            *" $opt_lib "*) ;;
            *) CORE_LINK+=("$opt_lib") ;;
        esac
    fi
done
PKG_LIBS=($(pkg-config --libs libraw_r rawlab-dng-sdk opencv4 wavelib lensfun libtiff-4))
rawlab_mac_clangxx -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter \\
    -I"$ROOT/lutools/include" \\
    -I"$ROOT/lutools/third_party" \\
    "{src_q}" \\
    "${{CORE_LINK[@]}}" \\
    "${{PKG_LIBS[@]}}" \\
    -lc++ -lz -framework AppKit -framework ImageIO -framework Metal -framework MetalKit -framework Foundation \\
    -o "{out_q}"
'''
        proc = subprocess.run(
            ["bash", "-c", script],
            cwd=str(self.config.repo_root),
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"Failed compiling cabi_probe.cpp ({proc.returncode}):\n"
                f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
            )
        self.bin_path.with_suffix(".build_dir").write_text(str(self.config.build_dir), encoding="utf-8")
        self._compiled = True
        return self.bin_path

    def run(
        self,
        subcommand: str,
        args: list[str] | None = None,
        *,
        env: dict[str, str] | None = None,
        timeout: float = 180.0,
    ) -> CabiResult:
        bin_path = self.ensure_built()
        cmd = [str(bin_path), subcommand, *(args or ())]
        run_env = os.environ.copy()
        if env:
            run_env.update(env)
        t0 = time.perf_counter()
        proc = subprocess.run(
            cmd,
            cwd=str(self.config.repo_root),
            env=run_env,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        wall_ms = (time.perf_counter() - t0) * 1000.0
        data: dict[str, Any] = {}
        try:
            parsed = json.loads(proc.stdout.strip() or "{}")
            if isinstance(parsed, dict):
                data = parsed
        except json.JSONDecodeError:
            data = {"ok": False, "raw_stdout": proc.stdout}
        return CabiResult(
            cmd=cmd,
            returncode=proc.returncode,
            data=data,
            wall_ms=round(wall_ms, 3),
            stdout=proc.stdout,
            stderr=proc.stderr,
        )

    def run_json_payload(self, subcommand: str, payload: dict[str, Any], tmp_dir: Path, **kwargs: Any) -> CabiResult:
        req_file = tmp_dir / f"cabi_{subcommand}_{time.time_ns()}.json"
        req_file.write_text(json.dumps(payload), encoding="utf-8")
        return self.run(subcommand, ["--input-json", str(req_file)], **kwargs)
