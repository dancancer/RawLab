"""Opaque-box runners for Mac (`mac_probe.swift`, `RawLabMac/tests/*.sh`), iOS, Android, Windows, and Specs."""

from __future__ import annotations

from contextlib import contextmanager
from dataclasses import dataclass
import fcntl
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import threading
import time
from typing import Any, Iterator
import xml.etree.ElementTree as ET

from tests.e2e_perf.config import E2EConfig, canonical_mac_path


_GRADLE_THREAD_LOCK = threading.Lock()

# F02 Android HDR / JNI / Native host unit tests (avoids unrelated 1b2a7ca0c
# SonyLegacyImportSessionTest 5s PTP/IP socket-timeout race, covered by F16).
F02_ANDROID_UNIT_TEST_FILTERS: tuple[str, ...] = (
    "--tests",
    "*HDR*",
    "--tests",
    "*Hdr*",
    "--tests",
    "*NativeFrameContractTest*",
    "--tests",
    "*NativeProcessRequestTest*",
    "--tests",
    "*ProguardJniContractTest*",
    "--tests",
    "*RgbHistogramTest*",
    "--tests",
    "*AbiEnumMirrorTest*",
)


def _count_android_unit_tests(and_dir: Path) -> int:
    results_dir = and_dir / "app/build/test-results/testDebugUnitTest"
    if not results_dir.is_dir():
        return 0
    executed = 0
    for xml_path in results_dir.glob("TEST-*.xml"):
        try:
            root = ET.parse(xml_path).getroot()
        except (ET.ParseError, OSError):
            continue
        tests = int(root.attrib.get("tests", "0"))
        skipped = int(root.attrib.get("skipped", "0"))
        executed += max(0, tests - skipped)
    return executed


@contextmanager
def _android_gradle_lock(config: E2EConfig) -> Iterator[None]:
    config.ensure_runtime_dirs()
    lock_path = config.tmp_root / "android_gradle.lock"
    with _GRADLE_THREAD_LOCK:
        with lock_path.open("a+", encoding="utf-8") as fh:
            fcntl.flock(fh.fileno(), fcntl.LOCK_EX)
            try:
                yield
            finally:
                fcntl.flock(fh.fileno(), fcntl.LOCK_UN)


@dataclass(frozen=True)
class RunnerResult:
    cmd: list[str]
    returncode: int
    stdout: str
    stderr: str
    wall_ms: float
    tests_executed: int | None = None

    @property
    def ok(self) -> bool:
        return self.returncode == 0


class MacProbeDriver:
    """On-demand compiler & runner for `tests/e2e_perf/drivers/mac_probe.swift`."""

    def __init__(self, config: E2EConfig) -> None:
        self.config = config
        self.source_path = Path(__file__).resolve().parent / "mac_probe.swift"
        self.bin_path = self.config.bin_dir / "mac_probe"
        self.swiftpm_dir = self.config.tmp_root / "swiftpm_mac_probe"
        self._compiled = False

    def _has_clipping_flag(self) -> bool:
        engine_swift = self.config.effective_repo_root / "RawLabMac/Sources/Rendering/Engine.swift"
        if not engine_swift.is_file():
            return False
        return "includeClipping:" in engine_swift.read_text(encoding="utf-8", errors="replace")

    def _needs_rebuild(self) -> bool:
        if not self.bin_path.is_file():
            return True
        stamp_path = self.bin_path.with_suffix(".build_dir")
        if not stamp_path.is_file() or stamp_path.read_text(encoding="utf-8").strip() != str(self.config.build_dir):
            return True
        bin_mtime = self.bin_path.stat().st_mtime
        build_root = self.config.effective_repo_root
        deps = [
            self.source_path,
            build_root / "RawLabMac/Sources/Rendering/Engine.swift",
            build_root / "RawLabMac/Sources/Editor/Model/EditorModel.swift",
            build_root / "RawLabMac/Sources/Export/BatchExportModel.swift",
            self.config.build_dir / "libsony2fuji_core.a",
        ]
        for dep in deps:
            if dep.is_file() and dep.stat().st_mtime > bin_mtime:
                return True
        return False

    def ensure_built(self, *, force: bool = False) -> Path:
        if platform.system() != "Darwin":
            raise RuntimeError("mac_probe.swift is only supported on macOS")
        if self._compiled and not force and self.bin_path.is_file():
            return self.bin_path
        self.config.ensure_runtime_dirs()
        self.swiftpm_dir.mkdir(parents=True, exist_ok=True)
        if not force and not self._needs_rebuild():
            self._compiled = True
            return self.bin_path

        build_root = self.config.effective_repo_root
        extra_flags = "-DRAWLAB_HAS_CLIPPING_FLAG" if self._has_clipping_flag() else ""
        script = f'''
set -euo pipefail
ROOT="{build_root}"
export RAWLAB_BUILD_DIR="{self.config.build_dir}"
export RAWLAB_LUTOOLS_BUILD_DIR="{self.config.build_dir}"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_compile_native editor-model "{self.swiftpm_dir}" "{self.bin_path}" -- {extra_flags} "{self.source_path}"
'''
        proc = subprocess.run(
            ["bash", "-c", script],
            cwd=str(build_root),
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"Failed compiling mac_probe.swift ({proc.returncode}):\n"
                f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
            )
        self.bin_path.with_suffix(".build_dir").write_text(str(self.config.build_dir), encoding="utf-8")
        self._compiled = True
        return self.bin_path

    def run(self, subcommand: str, args: list[str] | None = None, *, timeout: float = 180.0) -> tuple[RunnerResult, dict[str, Any]]:
        bin_path = self.ensure_built()
        cmd = [str(bin_path), subcommand, *(args or ())]
        work_tmp = self.config.work_dir / f"mac_probe_home_{os.getpid()}"
        work_tmp.mkdir(parents=True, exist_ok=True)
        env = {
            **os.environ,
            "RAWLAB_APPDATA_ROOT": str(work_tmp / "appdata"),
            "CFFIXED_USER_HOME": str(work_tmp / "home"),
        }
        t0 = time.perf_counter()
        proc = subprocess.run(
            cmd,
            cwd=str(self.config.effective_repo_root),
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        wall_ms = (time.perf_counter() - t0) * 1000.0
        data: dict[str, Any] = {}
        raw_stdout = proc.stdout.strip()
        try:
            parsed = json.loads(raw_stdout or "{}")
            if isinstance(parsed, dict):
                data = parsed
        except json.JSONDecodeError:
            idx = raw_stdout.rfind("\n{")
            if idx == -1 and raw_stdout.startswith("{"):
                idx = 0
            elif idx != -1:
                idx += 1
            if idx != -1:
                try:
                    parsed = json.loads(raw_stdout[idx:])
                    if isinstance(parsed, dict):
                        data = parsed
                    else:
                        data = {"ok": False, "raw_stdout": proc.stdout}
                except json.JSONDecodeError:
                    data = {"ok": False, "raw_stdout": proc.stdout}
            else:
                data = {"ok": False, "raw_stdout": proc.stdout}
        res = RunnerResult(
            cmd=cmd,
            returncode=proc.returncode,
            stdout=proc.stdout,
            stderr=proc.stderr,
            wall_ms=round(wall_ms, 3),
        )
        return res, data


class ClientRunners:
    """Clean isolated wrappers for Mac, iOS, Android, Windows, and Spec contract runners."""

    def __init__(self, config: E2EConfig, win_profiles: tuple[str, ...] = ()) -> None:
        self.config = config
        self.win_profiles = win_profiles

    def _run_cmd(
        self,
        cmd: list[str],
        *,
        cwd: Path | None = None,
        env: dict[str, str] | None = None,
        timeout: float = 600.0,
    ) -> RunnerResult:
        run_env = os.environ.copy()
        if env:
            run_env.update(env)
        t0 = time.perf_counter()
        proc = subprocess.run(
            cmd,
            cwd=str(cwd or self.config.effective_repo_root),
            env=run_env,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        return RunnerResult(
            cmd=cmd,
            returncode=proc.returncode,
            stdout=proc.stdout,
            stderr=proc.stderr,
            wall_ms=round((time.perf_counter() - t0) * 1000.0, 3),
        )

    def _isolated_apple_env(self, work_dir: Path) -> dict[str, str]:
        base = canonical_mac_path(work_dir)
        tmp_dir = base / "tmp"
        home_dir = base / "home"
        appdata_dir = base / "appdata"
        for d in (tmp_dir, home_dir, appdata_dir):
            d.mkdir(parents=True, exist_ok=True)
        return {
            "RAWLAB_TEST_TMP_DIR": str(tmp_dir),
            "RAWLAB_APPDATA_ROOT": str(appdata_dir),
            "CFFIXED_USER_HOME": str(home_dir),
            "RAWLAB_LUTOOLS_BUILD_DIR": str(self.config.build_dir),
        }

    # ---- macOS & iOS ----

    def run_mac_script(self, script_name: str, args: list[str] | None = None, *, work_dir: Path, timeout: float = 600.0) -> RunnerResult:
        target_root = self.config.effective_repo_root
        tests_dir = target_root / "RawLabMac/tests"
        script_path = tests_dir / script_name
        if not script_path.is_file() and "/" not in script_name:
            matches = sorted(p for p in tests_dir.rglob(script_name) if p.is_file())
            if len(matches) == 1:
                script_path = matches[0]
        if not script_path.is_file():
            raise FileNotFoundError(f"Mac test script not found: {script_path}")
        return self._run_cmd(
            ["bash", str(script_path), *(args or ())],
            cwd=target_root,
            env=self._isolated_apple_env(work_dir),
            timeout=timeout,
        )

    def run_ios_script(self, script_name: str, args: list[str] | None = None, *, work_dir: Path, timeout: float = 600.0) -> RunnerResult:
        target_root = self.config.effective_repo_root
        tests_dir = target_root / "RawLab/tests"
        script_path = tests_dir / script_name
        if not script_path.is_file() and "/" not in script_name:
            matches = sorted(p for p in tests_dir.rglob(script_name) if p.is_file())
            if len(matches) == 1:
                script_path = matches[0]
        if not script_path.is_file():
            raise FileNotFoundError(f"iOS test script not found: {script_path}")
        return self._run_cmd(
            ["bash", str(script_path), *(args or ())],
            cwd=target_root,
            env=self._isolated_apple_env(work_dir),
            timeout=timeout,
        )

    def run_swift_test(self, *, package_dir: Path | None = None, filter_expr: str | None = None, timeout: float = 600.0) -> RunnerResult:
        pkg = package_dir or self.config.effective_repo_root
        cmd = ["swift", "test", "--package-path", str(pkg)]
        if filter_expr:
            cmd.extend(["--filter", filter_expr])
        return self._run_cmd(cmd, cwd=pkg, timeout=timeout)

    def run_apple_models(self, target: str = "macos", *, work_dir: Path, timeout: float = 900.0) -> RunnerResult:
        target_root = self.config.effective_repo_root
        return self._run_cmd(
            ["bash", str(target_root / "scripts/ci/apple-models.sh"), target],
            cwd=target_root,
            env=self._isolated_apple_env(work_dir),
            timeout=timeout,
        )

    # ---- Android ----

    def _android_env(self) -> dict[str, str]:
        env: dict[str, str] = {}
        if "JAVA_HOME" not in os.environ and platform.system() == "Darwin":
            try:
                jh = subprocess.check_output(["/usr/libexec/java_home", "-v", "17"], text=True, stderr=subprocess.DEVNULL).strip()
                if jh:
                    env["JAVA_HOME"] = jh
            except (OSError, subprocess.CalledProcessError):
                pass
        if "ANDROID_HOME" not in os.environ:
            cand = Path.home() / "Library/Android/sdk"
            if cand.is_dir():
                env["ANDROID_HOME"] = str(cand)
        return env

    def run_android_unit_tests(self, extra_args: list[str] | None = None, *, timeout: float = 900.0) -> RunnerResult:
        and_dir = self.config.effective_repo_root / "RawLabAndroid"
        gradlew = and_dir / "gradlew"
        args = list(extra_args or ())
        if not any(a.startswith("--max-workers") for a in args):
            args.append("--max-workers=1")
        with _android_gradle_lock(self.config):
            res = self._run_cmd(
                [str(gradlew), ":app:testDebugUnitTest", "--no-daemon", *args],
                cwd=and_dir,
                env=self._android_env(),
                timeout=timeout,
            )
            tests_executed = _count_android_unit_tests(and_dir) if res.ok else 0
            return RunnerResult(
                cmd=res.cmd,
                returncode=res.returncode,
                stdout=res.stdout,
                stderr=res.stderr,
                wall_ms=res.wall_ms,
                tests_executed=tests_executed,
            )

    def run_android_script(
        self,
        script_name: str,
        args: list[str] | None = None,
        *,
        adb_port: int = 5039,
        timeout: float = 600.0,
    ) -> RunnerResult:
        target_root = self.config.effective_repo_root
        script_path = target_root / "RawLabAndroid/tests" / script_name
        if not script_path.is_file():
            raise FileNotFoundError(f"Android test script not found: {script_path}")
        env = {
            **self._android_env(),
            "ADB_SERVER_PORT": str(adb_port),
            "ANDROID_ADB_SERVER_PORT": str(adb_port),
        }
        return self._run_cmd(
            ["bash", str(script_path), *(args or ())],
            cwd=target_root,
            env=env,
            timeout=timeout,
        )

    def probe_adb_physical_device(self, adb_port: int = 5037) -> tuple[bool, str]:
        env = self._android_env()
        sdk = env.get("ANDROID_HOME") or os.environ.get("ANDROID_HOME", "")
        adb_bin = shutil.which("adb") or (str(Path(sdk) / "platform-tools/adb") if sdk else "")
        if not adb_bin or not Path(adb_bin).is_file():
            return False, "adb binary not found"
        res = self._run_cmd([adb_bin, "-P", str(adb_port), "devices", "-l"], env=env, timeout=15.0)
        lines = [ln.strip() for ln in res.stdout.splitlines()[1:] if ln.strip()]
        physical = [ln for ln in lines if not ln.startswith("emulator-") and ("\tdevice" in ln or " device " in ln)]
        return bool(physical), res.stdout.strip() or res.stderr.strip()

    def probe_ios_physical_device(self) -> tuple[bool, str]:
        if platform.system() != "Darwin":
            return False, "Not on macOS"
        res = self._run_cmd(["xcrun", "devicectl", "list", "devices"], timeout=20.0)
        if res.returncode != 0:
            return False, res.stderr.strip() or res.stdout.strip()
        lines = [ln for ln in res.stdout.splitlines() if "connected" in ln.lower() and "simulator" not in ln.lower()]
        return bool(lines), res.stdout.strip()

    # ---- Windows Remote ----

    def has_win_profile(self, profile: str) -> bool:
        return profile in self.win_profiles

    def run_windows_build_remote(
        self,
        profile: str,
        *,
        workspace: str = "C:/RawLabBuild/e2e-perf-suite/rawtools",
        verify_args: list[str] | None = None,
        models: bool = False,
        timeout: float = 1800.0,
    ) -> RunnerResult:
        target_root = self.config.effective_repo_root
        cmd = [
            "python3",
            str(target_root / "RawLabWindows/build-remote.py"),
            "--profile",
            profile,
            "--workspace",
            workspace,
        ]
        if models or verify_args:
            cmd.append("--verify")
        if models:
            cmd.append("--models")
        if verify_args:
            cmd.extend(verify_args)
        return self._run_cmd(cmd, cwd=target_root, timeout=timeout)

    # ---- Specs & CI ----

    def run_spec_check(self) -> RunnerResult:
        target_root = self.config.effective_repo_root
        return self._run_cmd(
            ["python3", str(target_root / "scripts/specs/generate.py"), "--check"],
            cwd=target_root,
            timeout=60.0,
        )

    def run_ci_pytest(self, rel_paths: list[str]) -> RunnerResult:
        target_root = self.config.effective_repo_root
        return self._run_cmd(
            ["python3", "-m", "pytest", "-v", *rel_paths],
            cwd=target_root,
            timeout=180.0,
        )
