"""Subprocess wrapper for the `sony2fuji` CLI with JSON envelope parsing and RSS measurement."""

from __future__ import annotations

from dataclasses import dataclass
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import time
from typing import Any

_TIME_L_TAIL_RE = re.compile(r"\n?\s*\d+\.\d+\s+real\s+\d+\.\d+\s+user\s+\d+\.\d+\s+sys\b.*\Z", re.DOTALL)
_MAX_RSS_RE = re.compile(r"^\s*(\d+)\s+maximum resident set size\b", re.MULTILINE)


@dataclass(frozen=True)
class CliResult:
    argv: list[str]
    returncode: int
    stdout: str
    stderr: str
    raw_stderr: str
    wall_ms: float
    max_rss_mib: float
    envelope: dict[str, Any] | None

    @property
    def ok(self) -> bool:
        return self.returncode == 0 and (self.envelope is None or bool(self.envelope.get("ok")))


class CliDriver:
    """Opaque-box subprocess driver for `sony2fuji`."""

    def __init__(self, cli_path: Path, cwd: Path | None = None) -> None:
        self.cli_path = Path(cli_path)
        self.cwd = Path(cwd) if cwd else self.cli_path.parent

    def run(
        self,
        args: list[str],
        *,
        timeout: float = 180.0,
        env: dict[str, str] | None = None,
        cwd: Path | None = None,
        measure_rss: bool = True,
    ) -> CliResult:
        if not self.cli_path.is_file():
            raise FileNotFoundError(f"sony2fuji CLI binary not found: {self.cli_path}")

        argv = [str(self.cli_path), *args]
        exec_cmd = argv
        use_time_l = measure_rss and platform.system() == "Darwin" and Path("/usr/bin/time").is_file()
        if use_time_l:
            exec_cmd = ["/usr/bin/time", "-l", *argv]

        run_env = os.environ.copy()
        if env:
            run_env.update(env)

        t0 = time.perf_counter()
        proc = subprocess.run(
            exec_cmd,
            cwd=str(cwd or self.cwd),
            env=run_env,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        wall_ms = (time.perf_counter() - t0) * 1000.0

        raw_stderr = proc.stderr
        clean_stderr = raw_stderr
        max_rss_mib = 0.0
        if use_time_l:
            m_rss = _MAX_RSS_RE.search(raw_stderr)
            if m_rss:
                max_rss_mib = int(m_rss.group(1)) / (1024.0 * 1024.0)
            clean_stderr = _TIME_L_TAIL_RE.sub("", raw_stderr).rstrip()

        envelope: dict[str, Any] | None = None
        stripped = proc.stdout.strip()
        if stripped.startswith("{") and stripped.endswith("}"):
            try:
                parsed = json.loads(stripped)
                if isinstance(parsed, dict):
                    envelope = parsed
            except json.JSONDecodeError:
                envelope = None

        return CliResult(
            argv=argv,
            returncode=proc.returncode,
            stdout=proc.stdout,
            stderr=clean_stderr,
            raw_stderr=raw_stderr,
            wall_ms=round(wall_ms, 3),
            max_rss_mib=round(max_rss_mib, 3),
            envelope=envelope,
        )

    def capabilities(self, **kwargs: Any) -> CliResult:
        return self.run(["--capabilities", "--json"], **kwargs)

    def info(self, image_path: Path, **kwargs: Any) -> CliResult:
        return self.run(["--info", str(image_path), "--json"], **kwargs)

    def validate_recipe(self, recipe_path: Path, **kwargs: Any) -> CliResult:
        return self.run(["--recipe", str(recipe_path), "--print-recipe", "--json"], **kwargs)

    def print_transfer(self, recipe_path: Path, **kwargs: Any) -> CliResult:
        return self.run(["--recipe", str(recipe_path), "--print-transfer", "--json"], **kwargs)

    def preview(
        self,
        recipe_path: Path,
        out_png: Path,
        *,
        long_edge: int | None = None,
        lens_db: Path | None = None,
        **kwargs: Any,
    ) -> CliResult:
        args = ["--recipe", str(recipe_path), "--preview", str(out_png)]
        if long_edge is not None:
            args.extend(["--long-edge", str(long_edge)])
        if lens_db is not None:
            args.extend(["--lens-database", str(lens_db)])
        args.append("--json")
        return self.run(args, **kwargs)

    def export(
        self,
        recipe_path: Path,
        *,
        lens_db: Path | None = None,
        **kwargs: Any,
    ) -> CliResult:
        args = ["--recipe", str(recipe_path)]
        if lens_db is not None:
            args.extend(["--lens-database", str(lens_db)])
        args.append("--json")
        return self.run(args, **kwargs)

    def analyze(
        self,
        target_path: Path,
        *,
        is_recipe: bool = True,
        samples: list[str] | None = None,
        long_edge: int | None = None,
        lens_db: Path | None = None,
        **kwargs: Any,
    ) -> CliResult:
        args = ["--recipe" if is_recipe else "--input", str(target_path), "--analyze"]
        for s in samples or ():
            args.extend(["--sample", s])
        if long_edge is not None:
            args.extend(["--long-edge", str(long_edge)])
        if lens_db is not None:
            args.extend(["--lens-database", str(lens_db)])
        args.append("--json")
        return self.run(args, **kwargs)

    def save_preset(self, request_path: Path, **kwargs: Any) -> CliResult:
        return self.run(["--save-preset", "--request", str(request_path), "--json"], **kwargs)

    def sync_photo_edit(self, request_path: Path, **kwargs: Any) -> CliResult:
        return self.run(["--sync-photo-edit", "--request", str(request_path), "--json"], **kwargs)

    def legacy_export(
        self,
        input_path: Path,
        output_path: Path,
        extra_args: list[str] | None = None,
        **kwargs: Any,
    ) -> CliResult:
        args = [str(input_path), "-o", str(output_path), *(extra_args or ())]
        return self.run(args, **kwargs)
