import asyncio
from dataclasses import asdict, dataclass
import errno
import json
import logging
import os
from pathlib import Path
import shutil
import signal
import tempfile

import anyio

from . import catalog
from .bsh_guidance import enrich_bsh_diagnosis
from .config import ServerConfig, default_data_dir
from .errors import AdapterError
from .gui_sync import NEW_PHOTO_PROCESSING_VERSION
from .ipc_client import IpcClientError, IpcTakeoverClient
from .takeover_spec import build_takeover_agent_spec_v25


REQUIRED_COMMANDS = {"capabilities", "validate_recipe", "info", "preview", "export"}
OPTIONAL_COMMANDS = {
    "analyze", "print_transfer", "import_xmp", "probe_input_profile", "list_dng_profiles",
    "save_preset", "sync_photo_edit", "takeover",
    "snapshots_list", "snapshots_create", "snapshots_get", "snapshots_rename", "snapshots_delete",
}
COMMANDS = REQUIRED_COMMANDS | OPTIONAL_COMMANDS
_WORKER_COMMANDS = {
    "validate_recipe", "info", "preview", "export", "analyze",
    "save_preset", "sync_photo_edit", "print_transfer", "import_xmp",
    "probe_input_profile", "list_dng_profiles",
    "snapshots_list", "snapshots_create", "snapshots_get", "snapshots_rename", "snapshots_delete",
}
RECIPE_VERSIONS = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30}
MIN_NATIVE_STATUS = 1
MAX_NATIVE_STATUS = 9
VALID_ERROR_CODES = frozenset({
    "invalid_argument",
    "unsupported",
    "io_error",
    "processing_error",
    "out_of_memory",
    "output_io_error",
    "invalid_recipe",
    "cancelled",
    "ai_not_ready",
    "license_required",
})
IPC_ERROR_CODES = frozenset({
    "user_revoked", "permission_denied", "unsupported", "window_not_found", "ambiguous_window",
    "jump_confirmation_required", "user_declined_jump", "busy", "invalid_params", "method_not_found",
})
_ALL_ERROR_CODES = VALID_ERROR_CODES | IPC_ERROR_CODES
BUNDLED_AGENT_SPEC_V25_PATH = Path(__file__).resolve().with_name("agent_spec_v25.json")


def load_agent_spec_v25() -> dict:
    return json.loads(BUNDLED_AGENT_SPEC_V25_PATH.read_text(encoding="utf-8"))


def load_takeover_agent_spec_v25() -> dict:
    """加载窗口接管用参数表，仅将降噪项展开为四个桌面端单项名。"""
    return build_takeover_agent_spec_v25(load_agent_spec_v25())
MAX_JSON_BYTES = 4 * 1024 * 1024
IO_ERROR_STATUS = 3
logger = logging.getLogger(__name__)
_RASTER_SUFFIXES = {".jpg", ".jpeg", ".png", ".tif", ".tiff", ".webp", ".bmp", ".heic", ".heif", ".hif"}


def _copy_exclusive(staged, destination):
    with staged.open("rb") as source:
        output = destination.open("xb")
        try:
            with output:
                shutil.copyfileobj(source, output)
        except OSError:
            destination.unlink(missing_ok=True)
            raise


async def _publish(staged, destination):
    if os.name == "nt":
        # Windows rename fails with FileExistsError instead of replacing the target.
        # Staging is created below the destination's canonical parent, so this is
        # an atomic same-volume move and also works on volumes without hard links.
        os.rename(staged, destination)
        return
    try:
        os.link(staged, destination)
        return
    except OSError as error:
        if error.errno not in (errno.ENOTSUP, errno.EOPNOTSUPP, errno.EPERM):
            raise
    # FAT volumes may lack hard links. Reserve the filename before copying.
    copy = asyncio.create_task(asyncio.to_thread(_copy_exclusive, staged, destination))
    try:
        await asyncio.shield(copy)
    except asyncio.CancelledError:
        # 复制线程可能仍在读取暂存文件；屏蔽 AnyIO 重复取消，并等待直接 task.cancel() 后的线程结束。
        with anyio.CancelScope(shield=True):
            while True:
                try:
                    await asyncio.shield(copy)
                    break
                except asyncio.CancelledError:
                    continue
        raise


@dataclass(frozen=True)
class Error:
    code: str
    message: str
    status: int | None = None


@dataclass(frozen=True)
class Envelope:
    command: str
    ok: bool
    result: dict | None = None
    error: Error | None = None
    protocol_version: int = 1

    def as_dict(self):
        return asdict(self)


@dataclass(frozen=True)
class Capabilities:
    recipe_versions: tuple[int, ...]
    result: dict


@dataclass(frozen=True)
class CheckedPath:
    lexical: Path
    canonical: Path


def failure(command, error):
    return Envelope(command, False, error=Error(error.code, str(error), error.status))


class CliAdapter:
    def __init__(self, config: ServerConfig, *, environment=None):
        self.config = config
        self.environment = {**os.environ, **(environment or {})}
        self.capabilities = None
        self._processes = set()
        self._worker = None
        self._worker_stderr_task = None
        self._worker_lock = asyncio.Lock()
        self._supports_worker = False
        self._closed = False

    async def start(self):
        envelope = await self._run("capabilities", ["--capabilities", "--json"])
        if not envelope.ok:
            raise AdapterError(envelope.error.message, envelope.error.code)
        result = envelope.result
        versions = result.get("recipe_versions")
        commands = result.get("commands")
        if (not isinstance(versions, list) or any(type(v) is not int for v in versions)
                or 4 not in versions):
            raise AdapterError("CLI must support recipe schema version 4")
        if (not isinstance(commands, list) or any(not isinstance(c, str) for c in commands)
                or not REQUIRED_COMMANDS.issubset(commands)):
            raise AdapterError("CLI is missing a required command")
        self._supports_worker = result.get("worker_protocol") == 1
        supported = tuple(sorted(RECIPE_VERSIONS.intersection(versions)))
        result = {**result, "recipe_versions": list(supported),
                  "commands": [c for c in commands if c in COMMANDS]}
        self.capabilities = Capabilities(supported, result)
        return self.capabilities

    async def close(self):
        self._closed = True
        await self._stop_worker()
        for process in tuple(self._processes):
            await self._stop(process)

    @staticmethod
    async def _stop(process):
        with anyio.CancelScope(shield=True):
            if process.returncode is None:
                try:
                    if os.name == "posix":
                        os.killpg(process.pid, signal.SIGTERM)
                    else:
                        process.terminate()
                except (ProcessLookupError, PermissionError):
                    # 进程刚结束、还没回收时，macOS 的 killpg 报的是“没有权限”而不是“找不到进程”。
                    pass
                try:
                    await asyncio.wait_for(process.wait(), 2)
                except asyncio.TimeoutError:
                    try:
                        if os.name == "posix":
                            os.killpg(process.pid, signal.SIGKILL)
                        else:
                            process.kill()
                    except (ProcessLookupError, PermissionError):
                        pass
                    await process.wait()

    @staticmethod
    async def _drain_stderr(stream):
        if stream is None:
            return
        try:
            while line := await stream.readline():
                text = line.decode("utf-8", errors="replace").rstrip()
                if text:
                    logger.info("CLI diagnostics: %s", text)
        except Exception:
            pass

    async def _stop_worker(self, worker=None):
        with anyio.CancelScope(shield=True):
            target = worker if worker is not None else self._worker
            if target is not None:
                await self._stop(target)
                self._processes.discard(target)
                if self._worker is target:
                    self._worker = None
            if self._worker_stderr_task is not None and (worker is None or worker is self._worker or self._worker is None):
                self._worker_stderr_task.cancel()
                await asyncio.gather(self._worker_stderr_task, return_exceptions=True)
                self._worker_stderr_task = None

    async def _ensure_worker(self):
        if self._worker is not None and self._worker.returncode is None:
            return self._worker
        if self._worker is not None:
            await self._stop_worker(self._worker)
        launch = asyncio.create_task(asyncio.create_subprocess_exec(
            str(self.config.cli), "--worker",
            stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
            env=self.environment,
            start_new_session=os.name == "posix",
            limit=MAX_JSON_BYTES,
        ))
        try:
            worker = await asyncio.shield(launch)
        except asyncio.CancelledError:
            with anyio.CancelScope(shield=True):
                worker = await launch
                await self._stop(worker)
            raise
        self._processes.add(worker)
        if self._closed:
            await self._stop(worker)
            self._processes.discard(worker)
            raise AdapterError("Server is shutting down", "processing_error")
        self._worker = worker
        self._worker_stderr_task = asyncio.create_task(self._drain_stderr(worker.stderr))
        return worker

    @staticmethod
    def _parse_envelope(raw_bytes, command, *, returncode=None):
        try:
            value = json.loads(raw_bytes)
        except (ValueError, UnicodeError) as e:
            raise AdapterError("CLI returned invalid JSON", "processing_error") from e
        if (not isinstance(value, dict) or set(value) != {"protocol_version", "command", "ok", "result", "error"}
                or type(value.get("protocol_version")) is not int
                or value["protocol_version"] != 1 or value.get("command") != command
                or type(value.get("ok")) is not bool):
            raise AdapterError("CLI protocol or command mismatch", "processing_error")
        if value["ok"]:
            if (returncode is not None and returncode != 0) or not isinstance(value.get("result"), dict) or value.get("error") is not None:
                raise AdapterError("CLI success envelope contradicts its exit status", "processing_error")
            return Envelope(command, True, value["result"])
        error = value.get("error")
        if ((returncode is not None and returncode == 0) or value.get("result") is not None or not isinstance(error, dict)
                or set(error) != {"code", "message", "status"}
                or not isinstance(error.get("code"), str)
                or error.get("code") not in _ALL_ERROR_CODES
                or not isinstance(error.get("message"), str)
                or (
                    error.get("status") is not None
                    and (
                        type(error["status"]) is not int
                        or not MIN_NATIVE_STATUS <= error["status"] <= MAX_NATIVE_STATUS
                    )
                )):
            raise AdapterError("CLI returned an invalid error envelope", "processing_error")
        return Envelope(command, False, error=Error(error["code"], error["message"], error.get("status")))

    async def _run_worker(self, command, args):
        async with self._worker_lock:
            if self._closed:
                raise AdapterError("Server is shutting down", "processing_error")
            try:
                worker = await self._ensure_worker()
            except OSError as e:
                raise AdapterError(f"Could not execute CLI: {e}", "processing_error") from e
            payload = (json.dumps(
                {"protocol_version": 1, "args": [str(a) for a in args]},
                ensure_ascii=False, allow_nan=False,
            ) + "\n").encode("utf-8")
            try:
                async with asyncio.timeout(self.config.timeout):
                    worker.stdin.write(payload)
                    await worker.stdin.drain()
                    line = await worker.stdout.readuntil(b"\n")
                if len(line) > MAX_JSON_BYTES:
                    raise AdapterError("CLI output exceeds the size limit", "processing_error")
                return self._parse_envelope(line, command, returncode=None)
            except asyncio.CancelledError:
                await self._stop_worker(worker)
                raise
            except TimeoutError as e:
                await self._stop_worker(worker)
                raise AdapterError("CLI task timed out", "processing_error") from e
            except asyncio.LimitOverrunError as e:
                await self._stop_worker(worker)
                raise AdapterError("CLI output exceeds the size limit", "processing_error") from e
            except (asyncio.IncompleteReadError, BrokenPipeError, ConnectionResetError) as e:
                await self._stop_worker(worker)
                raise AdapterError("CLI worker exited unexpectedly", "processing_error") from e
            except OSError as e:
                await self._stop_worker(worker)
                raise AdapterError(f"Could not communicate with CLI worker: {e}", "processing_error") from e
            except AdapterError:
                await self._stop_worker(worker)
                raise

    async def _run(self, command, args):
        if self._closed:
            raise AdapterError("Server is shutting down", "processing_error")
        if self._supports_worker and command in _WORKER_COMMANDS:
            return await self._run_worker(command, args)
        return await self._run_oneshot(command, args)

    async def _run_oneshot(self, command, args):
        if self._closed:
            raise AdapterError("Server is shutting down", "processing_error")
        process = None
        launch = asyncio.create_task(asyncio.create_subprocess_exec(
            str(self.config.cli), *map(str, args),
            stdin=asyncio.subprocess.DEVNULL,
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
            env=self.environment, start_new_session=os.name == "posix",
        ))
        try:
            try:
                process = await asyncio.shield(launch)
            except asyncio.CancelledError:
                with anyio.CancelScope(shield=True):
                    process = await launch
                    await self._stop(process)
                raise
            self._processes.add(process)
            if self._closed:
                raise AdapterError("Server is shutting down", "processing_error")

            async def collect(stream):
                data = bytearray()
                while chunk := await stream.read(65536):
                    data.extend(chunk)
                    if len(data) > MAX_JSON_BYTES:
                        raise AdapterError("CLI output exceeds the size limit", "processing_error")
                return bytes(data)

            async with asyncio.timeout(self.config.timeout):
                async with asyncio.TaskGroup() as group:
                    stdout = group.create_task(collect(process.stdout))
                    stderr = group.create_task(collect(process.stderr))
                    group.create_task(process.wait())
            if stderr.result():
                logger.info("CLI diagnostics: %s", stderr.result().decode("utf-8", errors="replace"))
            return self._parse_envelope(stdout.result(), command, returncode=process.returncode)
        except TimeoutError as e:
            raise AdapterError("CLI task timed out", "processing_error") from e
        except ExceptionGroup as e:
            raise AdapterError("CLI output collection failed", "processing_error") from e
        except OSError as e:
            raise AdapterError(f"Could not execute CLI: {e}", "processing_error") from e
        finally:
            if process is not None:
                await self._stop(process)
                self._processes.discard(process)

    @staticmethod
    def _inside(path, roots):
        return any(path == root or root in path.parents for root in roots)

    @staticmethod
    def _path_text(value, description):
        if not isinstance(value, (str, Path)) or not str(value):
            raise AdapterError(f"Expected a nonempty {description}")
        text = str(value)
        try:
            # JSON/CLI 路径必须是有效 Unicode；文件系统编码可能放行未配对代理项。
            text.encode("utf-8")
            encoded = os.fsencode(text)
        except (TypeError, UnicodeError, ValueError) as e:
            raise AdapterError(f"{description.capitalize()} contains an invalid path") from e
        if b"\x00" in encoded:
            raise AdapterError(f"{description.capitalize()} contains an invalid path")
        return text

    def _lexical_path(self, value, base=None, *, description, normalize=True):
        text = self._path_text(value, description)
        path = Path(text)
        if not path.is_absolute():
            if base is None:
                raise AdapterError("Tool paths must be absolute")
            path = base / path
        return Path(os.path.normpath(path)) if normalize else path

    def _read_path(self, value, base=None, *, require_file=True, normalize=True):
        path = self._lexical_path(value, base, description="file path", normalize=normalize)
        try:
            canonical = path.resolve(strict=False)
        except OSError as e:
            raise AdapterError(f"Cannot resolve input file: {value}", "io_error", IO_ERROR_STATUS) from e
        except RuntimeError as e:
            raise AdapterError(f"Cannot resolve input file: {value}") from e
        if not self._inside(canonical, self.config.read_roots):
            raise AdapterError("Input is not a file within an allowed read root")
        if require_file:
            try:
                canonical = path.resolve(strict=True)
            except OSError as e:
                raise AdapterError(f"Cannot resolve input file: {value}", "io_error", IO_ERROR_STATUS) from e
            except RuntimeError as e:
                raise AdapterError(f"Cannot resolve input file: {value}") from e
            if not self._inside(canonical, self.config.read_roots) or not path.is_file():
                raise AdapterError("Input is not a file within an allowed read root")
        return CheckedPath(path, canonical)

    def _output_path(self, value, base=None, *, require_parent=True):
        path = self._lexical_path(value, base, description="output path")
        if require_parent and path.is_symlink():
            raise AdapterError("Output cannot be a symbolic link")
        try:
            canonical = path.resolve()
        except OSError as e:
            raise AdapterError("Cannot resolve output path", "io_error", IO_ERROR_STATUS) from e
        except RuntimeError as e:
            raise AdapterError("Cannot resolve output path") from e
        if not self._inside(canonical, self.config.write_roots):
            raise AdapterError("Output parent must exist within an allowed write root")
        if require_parent and not path.parent.is_dir():
            raise AdapterError("Output parent must exist within an allowed write root")
        return CheckedPath(path, canonical)

    async def _recipe(self, recipe_path, preview_output=None, *, validating=False, ignore_output=False):
        if self.capabilities is None:
            raise AdapterError("CLI negotiation has not completed", "processing_error")
        source = self._read_path(recipe_path, normalize=False)
        validated = await self._run("validate_recipe", ["--recipe", source.lexical, "--print-recipe", "--json"])
        if not validated.ok:
            raise AdapterError(validated.error.message, validated.error.code, validated.error.status)
        recipe = validated.result
        base = source.lexical.parent
        try:
            version = recipe["schema_version"]
            if type(version) is not int or version not in self.capabilities.recipe_versions:
                raise AdapterError("Unsupported recipe schema version")
            def reference(value):
                if not isinstance(value, str) or not value:
                    raise AdapterError("Expected a nonempty recipe path", "invalid_recipe")
                return self._lexical_path(value, base, description="recipe path")

            image = self._read_path(reference(recipe["input"]["path"]), require_file=not validating)
            if not validating:
                recipe["input"]["path"] = str(image.lexical)
            protected = {source.canonical, image.canonical}
            look = recipe.get("edits", {}).get("look")
            if look and look.get("path"):
                look_path = self._read_path(reference(look["path"]), require_file=False)
                protected.add(look_path.canonical)
                if not validating:
                    look["path"] = str(look_path.lexical)
            profile = recipe["input"].get("camera_development", {}).get("camera_profile")
            if profile:
                profile_path = self._read_path(reference(profile["path"]), require_file=not validating)
                protected.add(profile_path.canonical)
                if not validating:
                    profile["path"] = str(profile_path.lexical)
            input_profile = recipe.get("edits", {}).get("input_profile")
            if isinstance(input_profile, dict) and input_profile.get("source") == "dcp_file":
                ip_path = self._read_path(reference(input_profile["path"]), require_file=not validating)
                protected.add(ip_path.canonical)
                if not validating:
                    input_profile["path"] = str(ip_path.lexical)
            if ignore_output:
                output = None
            else:
                output = self._output_path(preview_output if preview_output is not None else reference(recipe["output"]["path"]),
                                           require_parent=not validating)
                if not validating and output.canonical in protected:
                    raise AdapterError("Output cannot overwrite the recipe, input or look")
                if not validating:
                    recipe["output"]["path"] = str(output.lexical)
            return source, recipe, output
        except (KeyError, TypeError, AttributeError, ValueError) as e:
            raise AdapterError(f"Malformed recipe: {e}") from e

    async def image_info(self, image_path):
        try:
            path = self._read_path(image_path)
            return await self._run("info", ["--info", path.lexical, "--json"])
        except AdapterError as e:
            return failure("info", e)

    @staticmethod
    def _validate_sample_arg(value):
        if not isinstance(value, str) or not value:
            raise AdapterError("Each sample must be a nonempty string in 'x,y[,label]' form")
        try:
            value.encode("utf-8")
        except UnicodeError as e:
            raise AdapterError("Sample specification contains invalid Unicode") from e
        if "\x00" in value:
            raise AdapterError("Sample specification contains NUL")
        parts = value.split(",", 2)
        if len(parts) < 2:
            raise AdapterError("Sample specification must be 'x,y' or 'x,y,label'")
        try:
            x = float(parts[0])
            y = float(parts[1])
        except ValueError as e:
            raise AdapterError("Sample coordinates must be numeric") from e
        if not (0.0 <= x <= 1.0 and 0.0 <= y <= 1.0):
            raise AdapterError("Sample coordinates must be in [0.0, 1.0]")
        if len(parts) == 3 and not parts[2].strip():
            raise AdapterError("Sample label cannot be empty when specified")
        return value

    async def diagnose_image(self, image_path=None, recipe_path=None, samples=(), long_edge=1024):
        try:
            if bool(image_path) == bool(recipe_path):
                raise AdapterError("Specify exactly one of image_path or recipe_path")
            if type(long_edge) is not int or not 1 <= long_edge <= 4294967295:
                raise AdapterError("long_edge must be a positive uint32")
            if not isinstance(samples, (list, tuple)) or len(samples) > 16:
                raise AdapterError("samples must be a list of at most 16 entries")
            validated_samples = [self._validate_sample_arg(item) for item in samples]
            if self.capabilities is None:
                raise AdapterError("CLI negotiation has not completed", "processing_error")
            if "analyze" not in self.capabilities.result.get("commands", []):
                raise AdapterError("CLI does not support native BSH diagnostics", "unsupported")

            sample_args = []
            for s in validated_samples:
                sample_args.extend(["--sample", s])

            lens_args = []
            if self.config.lens_database is not None:
                database = self._read_path(self.config.lens_database, require_file=False)
                if not (database.canonical.is_file() or database.canonical.is_dir()):
                    raise AdapterError("Lens database no longer exists within an allowed read root")
                lens_args = ["--lens-database", database.canonical]

            if image_path is not None:
                source = self._read_path(image_path)
                envelope = await self._run(
                    "analyze",
                    ["--input", source.lexical, "--analyze", "--long-edge", str(long_edge), *sample_args, *lens_args, "--json"],
                )
            else:
                with tempfile.TemporaryDirectory(prefix="rawlab-mcp-analyze-") as tmpdir:
                    _, recipe, _ = await self._recipe(recipe_path, validating=False, ignore_output=True)
                    private_recipe = Path(tmpdir) / "recipe.json"
                    private_recipe.write_text(json.dumps(recipe, ensure_ascii=False, allow_nan=False), encoding="utf-8")
                    envelope = await self._run(
                        "analyze",
                        ["--recipe", private_recipe, "--analyze", "--long-edge", str(long_edge), *sample_args, *lens_args, "--json"],
                    )
            if envelope.ok and isinstance(envelope.result, dict):
                return Envelope(
                    ok=envelope.ok,
                    command=envelope.command,
                    result=enrich_bsh_diagnosis(envelope.result),
                    error=envelope.error,
                )
            return envelope
        except AdapterError as e:
            return failure("analyze", e)

    async def list_catalog_looks(self, category="all", query=None):
        try:
            if category not in {"all", "master_recipe", "fuji_flog2", "bundled", "hdr"}:
                raise AdapterError("Unsupported look category")
            if query is not None and not isinstance(query, str):
                raise AdapterError("query must be a string")
            result = catalog.list_looks(category=category, query=query, read_roots=self.config.read_roots)
            return Envelope("list_catalog_looks", True, result)
        except AdapterError as e:
            return failure("list_catalog_looks", e)

    async def save_preset(
        self,
        *,
        name,
        values,
        is_raw=None,
        processing_version=NEW_PHOTO_PROCESSING_VERSION,
        overwrite=False,
        recipe_context=None,
        hdr_processing_version=None,
    ):
        if not self.config.enable_gui_sync:
            return failure("save_preset", AdapterError("GUI sync tools require --enable-gui-sync", "unsupported"))
        from . import gui_sync

        try:
            data_dir = self.config.data_dir or default_data_dir()
            result = await gui_sync.save_preset_async(
                data_dir=data_dir,
                name=name,
                values=values,
                is_raw=is_raw,
                processing_version=processing_version,
                overwrite=overwrite,
                recipe_context=recipe_context,
                hdr_processing_version=hdr_processing_version,
                cli_runner=self._run,
            )
            return Envelope("save_preset", True, result)
        except AdapterError as e:
            return failure("save_preset", e)

    async def sync_photo_edit(
        self,
        *,
        photo_path,
        adjustments,
        film_id="",
        master_recipe_id=None,
        from_original=False,
        source_kind="agent_mcp",
        source_note=None,
        source_timestamp_ms=None,
        auto_snapshot=None,
        snapshot_session_id=None,
        snapshot_name=None,
    ):
        if not self.config.enable_gui_sync:
            return failure("sync_photo_edit", AdapterError("GUI sync tools require --enable-gui-sync", "unsupported"))
        from . import gui_sync

        try:
            checked = self._read_path(photo_path)
            is_raster = checked.canonical.suffix.lower() in _RASTER_SUFFIXES
            data_dir = self.config.data_dir or default_data_dir()
            result = await gui_sync.sync_photo_edit_async(
                data_dir=data_dir,
                photo_canonical=checked.canonical,
                adjustments=adjustments,
                is_raster=is_raster,
                film_id=film_id,
                master_recipe_id=master_recipe_id,
                from_original=from_original,
                source_kind=source_kind,
                source_note=source_note,
                source_timestamp_ms=source_timestamp_ms,
                auto_snapshot=auto_snapshot,
                snapshot_session_id=snapshot_session_id,
                snapshot_name=snapshot_name,
                cli_runner=self._run,
            )
            return Envelope("sync_photo_edit", True, result)
        except AdapterError as e:
            return failure("sync_photo_edit", e)

    def _ipc_client(self, *, window_id: str | None = None) -> IpcTakeoverClient:
        return IpcTakeoverClient(
            ipc_dir=self.config.ipc_dir,
            window_id=window_id,
            timeout=self.config.timeout,
        )

    async def takeover_capabilities(self, *, window_id: str | None = None, include_local_spec: bool = False):
        command = "takeover_capabilities"
        if include_local_spec and not self.config.enable_takeover:
            return Envelope(command, True, load_takeover_agent_spec_v25())
        if not self.config.enable_takeover:
            return failure(command, AdapterError("Takeover tools require --enable-takeover", "unsupported"))
        try:
            result = await self._ipc_client(window_id=window_id).call_async("capabilities")
            return Envelope(command, True, result)
        except IpcClientError as e:
            return failure(command, e)
        except AdapterError as e:
            return failure(command, e)

    async def takeover_get_state(self, *, window_id: str | None = None):
        command = "takeover_get_state"
        if not self.config.enable_takeover:
            return failure(command, AdapterError("Takeover tools require --enable-takeover", "unsupported"))
        try:
            result = await self._ipc_client(window_id=window_id).call_async("get_state")
            return Envelope(command, True, result)
        except AdapterError as e:
            return failure(command, e)

    async def takeover_apply_edits(
        self,
        *,
        window_id: str | None = None,
        session_id: str | None = None,
        target_photo_path: str | None = None,
        mode: str = "diff",
        units: str = "ui",
        changes: dict,
        mask_stack: list | None = None,
        confirm_large_jump: bool = False,
        provenance: dict | None = None,
        undo_group_label: str | None = None,
    ):
        command = "takeover_apply_edits"
        if not self.config.enable_takeover:
            return failure(command, AdapterError("Takeover tools require --enable-takeover", "unsupported"))
        try:
            if target_photo_path is not None:
                checked = self._read_path(target_photo_path, require_file=False)
                target_photo_path = str(checked.canonical)
            client = self._ipc_client(window_id=window_id)
            result = await asyncio.to_thread(
                client.apply_edits,
                session_id=session_id,
                target_photo_path=target_photo_path,
                mode=mode,
                units=units,
                changes=changes,
                mask_stack=mask_stack,
                confirm_large_jump=confirm_large_jump,
                provenance=provenance or {"source_kind": "agent_mcp", "source_note": ""},
                undo_group_label=undo_group_label,
            )
            return Envelope(command, True, result)
        except AdapterError as e:
            return failure(command, e)

    async def takeover_render_preview(
        self,
        *,
        window_id: str | None = None,
        target_photo_path: str | None = None,
        max_edge_px: int | None = None,
        format: str | None = None,
        adjustments_override: dict | None = None,
    ):
        command = "takeover_render_preview"
        if not self.config.enable_takeover:
            return failure(command, AdapterError("Takeover tools require --enable-takeover", "unsupported"))
        try:
            if target_photo_path is not None:
                checked = self._read_path(target_photo_path, require_file=False)
                target_photo_path = str(checked.canonical)
            client = self._ipc_client(window_id=window_id)
            result = await asyncio.to_thread(
                client.render_preview,
                target_photo_path=target_photo_path,
                max_edge_px=max_edge_px,
                format=format,
                adjustments_override=adjustments_override,
            )
            return Envelope(command, True, result)
        except AdapterError as e:
            return failure(command, e)

    async def takeover_get_scopes(
        self,
        *,
        window_id: str | None = None,
        target_photo_path: str | None = None,
        roi_normalized: dict | None = None,
        include_histogram: bool = True,
        include_skin_anchor: bool = True,
    ):
        command = "takeover_get_scopes"
        if not self.config.enable_takeover:
            return failure(command, AdapterError("Takeover tools require --enable-takeover", "unsupported"))
        try:
            if target_photo_path is not None:
                checked = self._read_path(target_photo_path, require_file=False)
                target_photo_path = str(checked.canonical)
            client = self._ipc_client(window_id=window_id)
            result = await asyncio.to_thread(
                client.get_scopes,
                target_photo_path=target_photo_path,
                roi_normalized=roi_normalized,
                include_histogram=include_histogram,
                include_skin_anchor=include_skin_anchor,
            )
            return Envelope(command, True, result)
        except AdapterError as e:
            return failure(command, e)

    async def takeover_release(self, *, window_id: str | None = None, session_id: str | None = None):
        command = "takeover_release"
        if not self.config.enable_takeover:
            return failure(command, AdapterError("Takeover tools require --enable-takeover", "unsupported"))
        try:
            client = self._ipc_client(window_id=window_id)
            result = await asyncio.to_thread(client.release, session_id=session_id)
            return Envelope(command, True, result)
        except AdapterError as e:
            return failure(command, e)

    async def takeover_stop(self, *, window_id: str | None = None, session_id: str | None = None):
        command = "takeover_stop"
        if not self.config.enable_takeover:
            return failure(command, AdapterError("Takeover tools require --enable-takeover", "unsupported"))
        try:
            client = self._ipc_client(window_id=window_id)
            result = await asyncio.to_thread(client.stop, session_id=session_id)
            return Envelope(command, True, result)
        except AdapterError as e:
            return failure(command, e)

    async def darkroom_assist(
        self,
        *,
        intent: str,
        session_id: str = "darkroom-assist-1",
        window_id: str | None = None,
        provider: str = "local_vlm",
        endpoint: str = "http://127.0.0.1:11434/v1/chat/completions",
        model: str = "qwen2.5-vl:7b",
        api_key: str | None = None,
        offline_only: bool = True,
        upload_consent_granted: bool = False,
        region_anchors: list | None = None,
        confirm_large_jump: bool = False,
        skill_profile: str = "auto",
        custom_skill_path: str | None = None,
    ):
        command = "darkroom_assist"
        if not self.config.enable_takeover:
            return failure(command, AdapterError("Darkroom assist requires --enable-takeover", "unsupported"))
        from .darkroom_agent import DarkroomAgentOrchestrator, HttpVlmClient, VlmProviderConfig, redact_secrets
        from .darkroom_skill import resolve_custom_skill_markdown

        secrets = (api_key,) if api_key else ()
        try:
            custom_md = resolve_custom_skill_markdown(custom_skill_path, self._read_path)
            vlm_cfg = VlmProviderConfig(
                provider=provider,
                endpoint=endpoint,
                model=model,
                api_key=api_key,
                offline_only=offline_only,
                upload_consent_granted=upload_consent_granted,
                timeout_s=self.config.timeout,
            )
            vlm_client = HttpVlmClient(vlm_cfg, skill_profile=skill_profile, custom_skill_markdown=custom_md)
            ipc_backend = self._ipc_client(window_id=window_id)
            orch = DarkroomAgentOrchestrator(
                vlm_client=vlm_client,
                backend=ipc_backend,
                secrets_to_redact=secrets,
            )
            res = await orch.run_async(
                intent=intent,
                session_id=session_id,
                region_anchors=region_anchors,
                confirm_large_jump=confirm_large_jump,
                skill_profile=skill_profile,
            )
            if not res.ok:
                return failure(command, AdapterError(res.error_message or "Darkroom assist failed", res.error_code or "processing_error"))
            return Envelope(command, True, res.as_dict())
        except AdapterError as e:
            return failure(command, AdapterError(redact_secrets(str(e), secrets), e.code, e.status))

    async def list_edit_snapshots(self, *, photo_key, rendition="", platform=None):
        if not self.config.enable_gui_sync:
            return failure("snapshots_list", AdapterError("GUI sync tools require --enable-gui-sync", "unsupported"))
        from . import gui_sync

        try:
            checked = self._read_path(photo_key, require_file=False)
            data_dir = self.config.data_dir or default_data_dir()
            result = await gui_sync.list_edit_snapshots_async(
                data_dir=data_dir,
                photo_key=str(checked.canonical),
                rendition=rendition,
                platform=platform,
                cli_runner=self._run,
            )
            return Envelope("snapshots_list", True, result)
        except AdapterError as e:
            return failure("snapshots_list", e)

    async def get_edit_snapshot(self, *, snapshot_id, platform=None):
        if not self.config.enable_gui_sync:
            return failure("snapshots_get", AdapterError("GUI sync tools require --enable-gui-sync", "unsupported"))
        from . import gui_sync

        try:
            data_dir = self.config.data_dir or default_data_dir()
            result = await gui_sync.get_edit_snapshot_async(
                data_dir=data_dir,
                snapshot_id=snapshot_id,
                platform=platform,
                cli_runner=self._run,
            )
            return Envelope("snapshots_get", True, result)
        except AdapterError as e:
            return failure("snapshots_get", e)

    async def create_edit_snapshot(
        self,
        *,
        photo_key,
        rendition,
        name,
        payload,
        schema_version=23,
        snapshot_id=None,
        platform=None,
    ):
        if not self.config.enable_gui_sync:
            return failure("snapshots_create", AdapterError("GUI sync tools require --enable-gui-sync", "unsupported"))
        from . import gui_sync

        try:
            checked = self._read_path(photo_key, require_file=False)
            data_dir = self.config.data_dir or default_data_dir()
            result = await gui_sync.create_edit_snapshot_async(
                data_dir=data_dir,
                photo_key=str(checked.canonical),
                rendition=rendition,
                name=name,
                payload=payload,
                schema_version=schema_version,
                snapshot_id=snapshot_id,
                platform=platform,
                cli_runner=self._run,
            )
            return Envelope("snapshots_create", True, result)
        except AdapterError as e:
            return failure("snapshots_create", e)

    async def rename_edit_snapshot(self, *, snapshot_id, name, platform=None):
        if not self.config.enable_gui_sync:
            return failure("snapshots_rename", AdapterError("GUI sync tools require --enable-gui-sync", "unsupported"))
        from . import gui_sync

        try:
            data_dir = self.config.data_dir or default_data_dir()
            result = await gui_sync.rename_edit_snapshot_async(
                data_dir=data_dir,
                snapshot_id=snapshot_id,
                name=name,
                platform=platform,
                cli_runner=self._run,
            )
            return Envelope("snapshots_rename", True, result)
        except AdapterError as e:
            return failure("snapshots_rename", e)

    async def delete_edit_snapshot(self, *, snapshot_id, platform=None):
        if not self.config.enable_gui_sync:
            return failure("snapshots_delete", AdapterError("GUI sync tools require --enable-gui-sync", "unsupported"))
        from . import gui_sync

        try:
            data_dir = self.config.data_dir or default_data_dir()
            result = await gui_sync.delete_edit_snapshot_async(
                data_dir=data_dir,
                snapshot_id=snapshot_id,
                platform=platform,
                cli_runner=self._run,
            )
            return Envelope("snapshots_delete", True, result)
        except AdapterError as e:
            return failure("snapshots_delete", e)

    async def validate_recipe(self, recipe_path):
        return await self._render("validate_recipe", recipe_path)

    async def render_preview(self, recipe_path, output_path, long_edge=1280):
        if type(long_edge) is not int or not 1 <= long_edge <= 4294967295:
            return failure("preview", AdapterError("long_edge must be a positive uint32"))
        return await self._render("preview", recipe_path, output_path, long_edge)

    async def export_photo(self, recipe_path):
        return await self._render("export", recipe_path)

    async def _render(self, command, recipe_path, preview_output=None, long_edge=1280):
        try:
            async with asyncio.timeout(self.config.timeout):
                return await self._render_task(command, recipe_path, preview_output, long_edge)
        except TimeoutError:
            return failure(command, AdapterError("CLI task timed out", "processing_error"))

    async def _render_task(self, command, recipe_path, preview_output, long_edge):
        folder = None
        try:
            if command == "preview":
                self._output_path(preview_output)
            _, recipe, output = await self._recipe(recipe_path, preview_output, validating=command == "validate_recipe")
            if command == "validate_recipe":
                return Envelope(command, True, recipe)
            if output.lexical.exists() or output.lexical.is_symlink():
                raise AdapterError("Output already exists; overwriting is not allowed")
            folder = Path(tempfile.mkdtemp(prefix=".rawlab-mcp-", dir=output.canonical.parent))
            staged = folder / ("result" + output.lexical.suffix)
            recipe["output"]["path"] = str(staged)
            private_recipe = folder / "recipe.json"
            private_recipe.write_text(json.dumps(recipe, ensure_ascii=False, allow_nan=False), encoding="utf-8")
            args = ["--recipe", private_recipe]
            if self.config.lens_database is not None:
                database = self._read_path(self.config.lens_database, require_file=False)
                if not (database.canonical.is_file() or database.canonical.is_dir()):
                    raise AdapterError("Lens database no longer exists within an allowed read root")
                args += ["--lens-database", database.canonical]
            if command == "preview":
                args += ["--preview", staged, "--long-edge", str(long_edge)]
            result = await self._run(command, [*args, "--json"])
            if not result.ok:
                return result
            if not staged.is_file() or staged.is_symlink() or result.result.get("output_path") != str(staged):
                raise AdapterError("CLI did not produce the expected output", "output_io_error")
            try:
                current_output = self._output_path(output.lexical)
            except AdapterError as e:
                raise AdapterError("Output directory changed during rendering", "output_io_error") from e
            if current_output.canonical != output.canonical:
                raise AdapterError("Output directory changed during rendering", "output_io_error")
            await _publish(staged, output.lexical)
            return Envelope(command, True, {**result.result, "output_path": str(output.lexical)})
        except AdapterError as e:
            return failure(command, e)
        except (OSError, ValueError) as e:
            return failure(command, AdapterError(str(e), "output_io_error"))
        finally:
            if folder is not None:
                try:
                    shutil.rmtree(folder)
                except OSError as error:
                    logger.warning("Could not clean up private staging directory %s: %s", folder, error)

    async def inspect_xmp(
        self,
        *,
        xmp_path: str,
        output_look_path: str | None = None,
        overwrite: bool = False,
    ) -> Envelope:
        command = "import_xmp"
        folder: Path | None = None
        try:
            source = self._read_path(xmp_path)
            args = ["--import-xmp", str(source.lexical), "--json"]
            output = None
            staged: Path | None = None
            if output_look_path is not None:
                output = self._output_path(output_look_path)
                if output.lexical.is_symlink():
                    raise AdapterError(f"Output look path cannot be a symbolic link: {output.lexical}", "output_io_error")
                if output.lexical.exists() and not overwrite:
                    raise AdapterError(f"Output look file already exists: {output.lexical}", "output_io_error")
                folder = Path(tempfile.mkdtemp(prefix=".rawlab-mcp-", dir=output.canonical.parent))
                staged = folder / "look.cube"
                args.extend(["--output-look", str(staged)])
                if overwrite:
                    args.append("--overwrite")
            result = await self._run(command, args)
            if not result.ok:
                return result
            if output is not None and staged is not None:
                if not staged.is_file() or staged.is_symlink():
                    raise AdapterError("CLI did not produce the expected output look file", "output_io_error")
                current_output = self._output_path(output.lexical)
                if current_output.canonical != output.canonical or output.lexical.is_symlink():
                    raise AdapterError("Output directory changed during XMP conversion", "output_io_error")
                if overwrite and output.lexical.exists():
                    os.replace(staged, output.lexical)
                else:
                    await _publish(staged, output.lexical)
                return Envelope(command, True, {**result.result, "output_look_path": str(output.lexical)})
            return result
        except AdapterError as e:
            return failure(command, e)
        except (OSError, ValueError) as e:
            return failure(command, AdapterError(str(e), "output_io_error"))
        finally:
            if folder is not None:
                try:
                    shutil.rmtree(folder)
                except OSError as error:
                    logger.warning("Could not clean up private staging directory %s: %s", folder, error)

    async def import_xmp_preset(
        self,
        *,
        xmp_path: str,
        name: str | None = None,
        is_raw: bool | None = None,
        processing_version: int | None = None,
        overwrite: bool = False,
    ) -> Envelope:
        command = "import_xmp_preset"
        if not self.config.enable_gui_sync:
            return failure(command, AdapterError("GUI sync tools require --enable-gui-sync", "unsupported"))
        from . import gui_sync

        try:
            inspect_res = await self.inspect_xmp(xmp_path=xmp_path)
            if not inspect_res.ok:
                return Envelope(command, False, None, inspect_res.error)
            payload = inspect_res.result.get("preset_payload")
            if not isinstance(payload, dict) or not isinstance(payload.get("values"), dict) or not payload["values"]:
                return failure(
                    command,
                    AdapterError("XMP file contains no mappable parametric preset values", "invalid_argument"),
                )
            source_meta = payload.get("source") if isinstance(payload.get("source"), dict) else {}
            resolved_is_raw = bool(source_meta.get("is_raw", False)) if is_raw is None else is_raw
            resolved_processing_version = (
                int(source_meta.get("processing_version", 5))
                if processing_version is None
                else processing_version
            )
            profile_name = inspect_res.result.get("profile_name")
            resolved_name = (name or "").strip() or (
                profile_name.strip() if isinstance(profile_name, str) and profile_name.strip() else Path(xmp_path).stem
            )
            data_dir = self.config.data_dir or default_data_dir()
            saved = await gui_sync.save_preset_async(
                data_dir=data_dir,
                name=resolved_name,
                values=payload["values"],
                is_raw=resolved_is_raw,
                processing_version=resolved_processing_version,
                overwrite=overwrite,
                cli_runner=self._run,
            )
            return Envelope(command, True, {"import": inspect_res.result, "preset": saved})
        except AdapterError as e:
            return failure(command, e)

    async def probe_camera_input_profile(
        self,
        *,
        dcp_path: str,
        raw_path: str | None = None,
    ) -> Envelope:
        command = "probe_input_profile"
        try:
            dcp = self._read_path(dcp_path)
            args = ["--probe-input-profile", str(dcp.lexical)]
            if raw_path is not None:
                raw = self._read_path(raw_path)
                args.extend(["--input", str(raw.lexical)])
            args.append("--json")
            return await self._run(command, args)
        except AdapterError as e:
            return failure(command, e)

    async def list_dng_embedded_profiles(
        self,
        *,
        dng_path: str,
    ) -> Envelope:
        command = "list_dng_profiles"
        try:
            dng = self._read_path(dng_path)
            return await self._run(command, ["--list-dng-profiles", str(dng.lexical), "--json"])
        except AdapterError as e:
            return failure(command, e)
