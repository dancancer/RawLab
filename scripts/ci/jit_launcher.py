"""Low-privilege launcher for RawLab's local JIT runners (docs/process/ci.md, "Local runner pools").

Runs as the CI account on a pool host and never holds the dispatcher's token. It receives job
documents from the central dispatcher (scripts/ci/jit_dispatch.py): one single-use runner config,
the run id it was registered for, a slot and that slot's persistent work folder.

  serve    Watch the spool directory. Each job file is read and deleted at once, checked against
           this host's configuration, and started in a fresh runner directory unpacked from a
           SHA-256-pinned runner archive. The runner's .env points the job-started hook at
           runner_job_guard.py with the expected run id, so a runner that is handed any other job
           fails it before a step runs. One runner per slot at a time; a slot's next runner waits
           until the previous one has exited, because they share the slot's work folder.
  receive  The ssh forced command for hosts the dispatcher reaches over ssh: read one job document
           from stdin, check it and drop it into the spool.

On the Mac mini the dispatcher writes the spool itself, and this account may only read and delete
there (docs/process/ci.md, "Spool permissions"). The config travels to the runner in
ACTIONS_RUNNER_INPUT_JITCONFIG, which the runner reads and removes from its environment, so it is
never on a command line, in a step's environment or on disk after the job file is deleted.
Self-contained on purpose: the pool host gets this file and runner_job_guard.py, nothing else.
"""
import argparse
import hashlib
import json
import ntpath
import os
import posixpath
import re
import shutil
import signal
import stat
import subprocess
import sys
import tarfile
import time
import zipfile


POOL_OS = {"apple": "macos", "windows": "windows", "linux": "linux"}
LOCAL_LABEL = re.compile(r"^rawlab-(apple|windows|linux)-([1-9][0-9]{0,19})$")
HOST_NAME = re.compile(r"^[a-z0-9]{1,12}$")
RUNNER_NAME = re.compile(
    r"^rawlab-jit-(apple|windows|linux)-([a-z0-9]{1,12})-s([1-9][0-9]?)-([1-9][0-9]{0,19})-[0-9a-f]{6}$")
JOB_DOCUMENT_VERSION = 1
JOB_DOCUMENT_KEYS = frozenset({"version", "repository", "pool", "host", "run_id", "label", "runner_name", "slot",
                               "work_folder", "encoded_jit_config", "created_at"})
DOCUMENT_LIMIT = 64 * 1024
JIT_CONFIG = re.compile(r"^[A-Za-z0-9+/=]{16,32768}$")
MAX_SLOTS = 16
DEFAULT_MAX_AGE = 600
# GitHub stops a job after 6 hours; the backstop adds time for checkout, hooks and log upload.
DEFAULT_JOB_TIMEOUT = 6 * 3600 + 1800
KILL_GRACE = 60
LOG_KEEP_SECONDS = 7 * 86400
ENV_NAME = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
# Never forwarded to a runner or written to its .env: the hook and JIT input are the launcher's,
# and no token of any kind belongs on a local runner.
FORBIDDEN_ENV_PREFIXES = ("RAWLAB_JIT_", "ACTIONS_RUNNER_", "GITHUB_", "RUNNER_")
FORBIDDEN_ENV_WORDS = ("TOKEN", "SECRET", "PASSWORD", "CREDENTIAL")
GUARD_VARIABLES = ("GITHUB_REPOSITORY", "GITHUB_RUN_ID", "GITHUB_EVENT_NAME", "GITHUB_EVENT_PATH",
                   "GITHUB_WORKFLOW_REF")


def _fold(value):
    return str(value or "").casefold()


def _windows(config):
    return POOL_OS[config["pool"]] == "windows"


def _paths(config):
    return ntpath if _windows(config) else posixpath


def _absolute(path, windows):
    return bool(re.match(r"^[A-Za-z]:\\", path)) if windows else path.startswith("/")


def forbidden_env_name(name):
    upper = name.upper()
    return upper.startswith(FORBIDDEN_ENV_PREFIXES) or any(word in upper for word in FORBIDDEN_ENV_WORDS)


def load_config(path):
    """Validate this host's launcher configuration (scripts/ci/jit/launcher-*.example.json)."""
    with open(path, encoding="utf-8") as stream:
        raw = json.load(stream)
    pool = raw.get("pool")
    if pool not in POOL_OS:
        raise ValueError(f"unknown pool {pool!r}")
    windows = POOL_OS[pool] == "windows"
    config = {
        "repository": str(raw.get("repository") or ""), "pool": pool, "host": str(raw.get("host") or ""),
        "spool": str(raw.get("spool") or ""), "runners_root": str(raw.get("runners_root") or ""),
        "work_root": str(raw.get("work_root") or ""), "slots": raw.get("slots", 1),
        "runner_archive": str(raw.get("runner_archive") or ""),
        "runner_archive_sha256": str(raw.get("runner_archive_sha256") or "").lower(),
        "runner_env": raw.get("runner_env") or {}, "runner_path": raw.get("runner_path") or [],
        "slot_dirs": raw.get("slot_dirs") or [], "hook_python": str(raw.get("hook_python") or ""),
        "guard_script": str(raw.get("guard_script") or os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                                     "runner_job_guard.py")),
        "job_timeout": int(raw.get("job_timeout", DEFAULT_JOB_TIMEOUT)),
        "max_age": int(raw.get("max_age", DEFAULT_MAX_AGE)), "poll": float(raw.get("poll", 2)),
    }
    if not re.match(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$", config["repository"]):
        raise ValueError("repository must be owner/name")
    if not HOST_NAME.match(config["host"]):
        raise ValueError("host must be 1-12 lowercase letters or digits (the dispatcher's host name)")
    if not isinstance(config["slots"], int) or not 1 <= config["slots"] <= MAX_SLOTS:
        raise ValueError(f"slots must be 1..{MAX_SLOTS}")
    for key in ("spool", "runners_root", "work_root", "runner_archive", "hook_python", "guard_script"):
        if not _absolute(config[key], windows):
            raise ValueError(f"{key} must be an absolute path")
        if any(quote in config[key] for quote in "'\"\n\r"):
            raise ValueError(f"{key} must not contain quotes or line breaks")
    if not re.match(r"^[0-9a-f]{64}$", config["runner_archive_sha256"]):
        raise ValueError("runner_archive_sha256 must be the archive's SHA-256")
    if not isinstance(config["runner_env"], dict):
        raise ValueError("runner_env must be an object")
    for name, value in config["runner_env"].items():
        if not ENV_NAME.match(name) or forbidden_env_name(name):
            raise ValueError(f"runner_env may not set {name}")
        if not isinstance(value, str) or "\n" in value or "\r" in value:
            raise ValueError(f"runner_env {name} must be a one-line string")
    for key in ("runner_path", "slot_dirs"):
        if not isinstance(config[key], list) or not all(isinstance(item, str) and "\n" not in item
                                                         for item in config[key]):
            raise ValueError(f"{key} must be a list of one-line strings")
    return config


def render(template, slot, work_folder):
    return template.replace("{slot}", str(slot)).replace("{work_folder}", work_folder)


def validate_document(document, config):
    """Return why this job document must not start a runner here; empty when it may."""
    if not isinstance(document, dict) or set(document) != JOB_DOCUMENT_KEYS:
        return ["unexpected job document fields"]
    errors = []
    if document["version"] != JOB_DOCUMENT_VERSION:
        errors.append(f"version {document['version']!r}")
    if _fold(document["repository"]) != _fold(config["repository"]):
        errors.append(f"repository {document['repository']!r}")
    if document["pool"] != config["pool"] or document["host"] != config["host"]:
        errors.append(f"meant for {document['pool']}/{document['host']}, not {config['pool']}/{config['host']}")
    run_id = document["run_id"]
    label = document["label"]
    match = LOCAL_LABEL.match(label) if isinstance(label, str) else None
    if not isinstance(run_id, str) or not match or label != f"rawlab-{config['pool']}-{run_id}":
        errors.append(f"label {label!r} is not rawlab-{config['pool']}-<run id> for run {run_id!r}")
    name = RUNNER_NAME.match(document["runner_name"]) if isinstance(document["runner_name"], str) else None
    slot = document["slot"]
    if not isinstance(slot, int) or isinstance(slot, bool) or not 1 <= slot <= config["slots"]:
        errors.append(f"slot {slot!r} outside 1..{config['slots']}")
    elif not name or (name.group(1), name.group(2), int(name.group(3)), name.group(4)) != (
            config["pool"], config["host"], slot, run_id):
        errors.append(f"runner name {document['runner_name']!r} does not match pool, host, slot and run")
    elif document["work_folder"] != _paths(config).join(config["work_root"], f"slot{slot}"):
        errors.append(f"work folder {document['work_folder']!r} is not slot {slot}'s")
    config_value = document["encoded_jit_config"]
    if not isinstance(config_value, str) or not JIT_CONFIG.match(config_value):
        errors.append("encoded_jit_config is not a base64 runner config")
    if not isinstance(document["created_at"], int) or isinstance(document["created_at"], bool):
        errors.append("created_at is not a time")
    return errors


def child_environment(base):
    """The launcher's environment without anything that could carry a token or steer the runner."""
    return {name: value for name, value in base.items() if not forbidden_env_name(name)}


def verify_archive(path, sha256):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    if digest.hexdigest() != sha256:
        raise RuntimeError(f"runner archive {path} does not match its pinned SHA-256")


def extract_runner(path, sha256, target):
    """Unpack the pinned runner archive into a new directory, refusing paths that leave it."""
    verify_archive(path, sha256)
    os.makedirs(target)
    if path.lower().endswith(".zip"):
        with zipfile.ZipFile(path) as archive:
            for member in archive.namelist():
                parts = member.replace("\\", "/").split("/")
                if member.startswith(("/", "\\")) or ".." in parts or re.match(r"^[A-Za-z]:", member):
                    raise RuntimeError(f"runner archive member {member!r} leaves the runner directory")
            archive.extractall(target)
        return
    if not hasattr(tarfile, "data_filter"):
        raise RuntimeError("this Python lacks tarfile's data filter; use Python 3.10.12, 3.11.4, 3.12 or newer")
    with tarfile.open(path) as archive:
        archive.extractall(target, filter="data")


def hook_files(config, document, hook_dir):
    """Return {file name: text} for the job-started hook: expectation plus a cleared-env wrapper."""
    paths = _paths(config)
    expected = paths.join(hook_dir, "expected.json")
    files = {"expected.json": json.dumps({"repository": config["repository"], "run_id": document["run_id"],
                                          "pool": config["pool"], "label": document["label"],
                                          "runner_name": document["runner_name"]}, sort_keys=True) + "\n"}
    if _windows(config):
        # ASCII only: Windows PowerShell 5.1 reads BOM-less files in the system code page.
        names = ",".join(f"'{name}'" for name in ("SystemRoot", *GUARD_VARIABLES))
        files["job-started.ps1"] = "\r\n".join([
            "# Written by jit_launcher.py: run the job guard with a cleared environment.",
            "$ErrorActionPreference = 'Stop'",
            "$info = New-Object System.Diagnostics.ProcessStartInfo",
            f"$info.FileName = '{config['hook_python']}'",
            f"$info.Arguments = '-I -E \"{config['guard_script']}\" \"{expected}\"'",
            "$info.UseShellExecute = $false",
            "$info.EnvironmentVariables.Clear()",
            f"foreach ($name in @({names})) {{",
            "  $value = [Environment]::GetEnvironmentVariable($name)",
            "  if ($null -ne $value) { $info.EnvironmentVariables[$name] = $value }",
            "}",
            "$process = [System.Diagnostics.Process]::Start($info)",
            "$process.WaitForExit()",
            "exit $process.ExitCode",
            ""])
    else:
        passed = " ".join(f'{name}="${{{name}-}}"' for name in GUARD_VARIABLES)
        files["job-started.sh"] = "\n".join([
            "#!/bin/bash",
            "# Written by jit_launcher.py: run the job guard with a cleared environment.",
            f"exec /usr/bin/env -i PATH=/usr/bin:/bin {passed} \\",
            f"  '{config['hook_python']}' -I -E '{config['guard_script']}' '{expected}'",
            ""])
    return files


def runner_files(config, document, hook_path):
    """Return {file name: text} for the runner's .env (and .path when configured)."""
    slot, work_folder = document["slot"], document["work_folder"]
    lines = [f"{name}={render(value, slot, work_folder)}" for name, value in sorted(config["runner_env"].items())]
    lines.append(f"ACTIONS_RUNNER_HOOK_JOB_STARTED={hook_path}")
    files = {".env": "\n".join(lines) + "\n"}
    if config["runner_path"]:
        separator = ";" if _windows(config) else ":"
        files[".path"] = separator.join(render(item, slot, work_folder) for item in config["runner_path"]) + "\n"
    return files


def _write(path, text, mode=0o600, exclusive=True):
    flags = os.O_WRONLY | os.O_CREAT | (os.O_EXCL if exclusive else os.O_TRUNC)
    descriptor = os.open(path, flags, mode)
    with os.fdopen(descriptor, "w", encoding="utf-8", newline="") as stream:
        stream.write(text)


def _remove_tree(path):
    if not os.path.lexists(path):
        return True
    shutil.rmtree(path, ignore_errors=True)
    return not os.path.lexists(path)


def _windows_in_use(path):
    """Whether a Windows runner directory is still in use: a running runner keeps files open in
    it, so it cannot be renamed. A directory that can be renamed is removed."""
    if not os.path.lexists(path):
        return False
    try:
        os.rename(path, path + ".gone")
    except OSError:
        return True
    _remove_tree(path + ".gone")
    return False


class Launcher:
    def __init__(self, config, clock=time.time, popen=subprocess.Popen, run=subprocess.run, log=None,
                 environ=None):
        self.config = config
        self.clock = clock
        self._popen = popen
        self._run = run
        self.log = log or (lambda message: print(time.strftime("%Y-%m-%dT%H:%M:%S ") + message, flush=True))
        self.environ = os.environ if environ is None else environ
        self.running = {}   # slot -> {"name", "process" or None, "pid", "deadline", "killed"}
        self.held = {}      # slot -> [(document, received)] waiting for the slot to free up
        self.unreadable = set()

    # Paths -----------------------------------------------------------------------------------
    def runner_dir(self, name):
        return _paths(self.config).join(self.config["runners_root"], name)

    def hook_dir(self, name):
        return self.runner_dir(name) + ".hook"

    def log_path(self, name):
        return _paths(self.config).join(self.config["runners_root"], "logs", f"{name}.log")

    # Spool -----------------------------------------------------------------------------------
    def take_spool(self):
        """Read and delete every job file; queue valid ones for their slot."""
        now = self.clock()
        try:
            entries = sorted(os.scandir(self.config["spool"]), key=lambda entry: entry.name)
        except FileNotFoundError:
            return
        for entry in entries:
            if not entry.name.endswith(".job") or not RUNNER_NAME.match(entry.name[:-4]):
                continue
            if entry.name in self.unreadable:
                continue
            try:
                info = entry.stat(follow_symlinks=False)
                data = b""
                if stat.S_ISREG(info.st_mode) and info.st_size <= DOCUMENT_LIMIT:
                    flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0)
                    descriptor = os.open(entry.path, flags)
                    with os.fdopen(descriptor, "rb") as stream:
                        data = stream.read(DOCUMENT_LIMIT + 1)
                os.unlink(entry.path)  # single use: off the disk before anything else happens
            except FileNotFoundError:
                continue
            except OSError as error:
                self.unreadable.add(entry.name)
                self.log(f"cannot consume {entry.name}: {error}")
                continue
            if now - info.st_mtime > self.config["max_age"]:
                self.log(f"dropped {entry.name}: older than {self.config['max_age']} s")
                continue
            try:
                document = json.loads(data)
            except ValueError:
                document = None
            errors = validate_document(document, self.config)
            if errors:
                self.log(f"refused {entry.name}: {'; '.join(errors)}")
                continue
            self.held.setdefault(document["slot"], []).append((document, now))

    # Runners ---------------------------------------------------------------------------------
    def start(self, document):
        config, name, slot = self.config, document["runner_name"], document["slot"]
        runner_dir, hook_dir = self.runner_dir(name), self.hook_dir(name)
        for path in (runner_dir, hook_dir):
            if not _remove_tree(path):
                raise RuntimeError(f"cannot clear {path}")
        extract_runner(config["runner_archive"], config["runner_archive_sha256"], runner_dir)
        os.makedirs(hook_dir, mode=0o700)
        hooks = hook_files(config, document, hook_dir)
        for file_name, text in hooks.items():
            _write(_paths(config).join(hook_dir, file_name), text, 0o700 if file_name.startswith("job-") else 0o600)
        hook_path = _paths(config).join(hook_dir, next(name for name in hooks if name.startswith("job-")))
        for file_name, text in runner_files(config, document, hook_path).items():
            _write(_paths(config).join(runner_dir, file_name), text, exclusive=False)
        os.makedirs(document["work_folder"], exist_ok=True)
        for template in config["slot_dirs"]:
            os.makedirs(render(template, slot, document["work_folder"]), exist_ok=True)
        os.makedirs(_paths(config).dirname(self.log_path(name)), exist_ok=True)
        env = child_environment(self.environ)
        env["ACTIONS_RUNNER_INPUT_JITCONFIG"] = document["encoded_jit_config"]
        with open(self.log_path(name), "ab") as output:
            if _windows(config):
                command = ["cmd.exe", "/d", "/c", _paths(config).join(runner_dir, "run.cmd")]
                process = self._popen(command, cwd=runner_dir, env=env, stdin=subprocess.DEVNULL, stdout=output,
                                      stderr=subprocess.STDOUT,
                                      creationflags=getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0))
            else:
                command = [_paths(config).join(runner_dir, "run.sh")]
                process = self._popen(command, cwd=runner_dir, env=env, stdin=subprocess.DEVNULL, stdout=output,
                                      stderr=subprocess.STDOUT, start_new_session=True)
        _write(_paths(config).join(hook_dir, "pid"), f"{process.pid}\n")
        self.running[slot] = {"name": name, "process": process, "pid": process.pid,
                              "deadline": self.clock() + config["job_timeout"], "killed": None}
        self.log(f"started {name} for run {document['run_id']} in slot {slot}")

    def _alive(self, record):
        if record["process"] is not None:
            return record["process"].poll() is None
        if _windows(self.config):
            return _windows_in_use(self.runner_dir(record["name"]))
        try:
            os.kill(record["pid"], 0)
        except (ProcessLookupError, PermissionError):
            return False
        result = self._run(["/bin/ps", "-o", "command=", "-p", str(record["pid"])], capture_output=True, text=True)
        return self.runner_dir(record["name"]) in result.stdout

    def _kill(self, record, force):
        if _windows(self.config):
            self._run(["taskkill", "/T", "/F", "/PID", str(record["pid"])], capture_output=True)
            return
        try:
            os.killpg(record["pid"], signal.SIGKILL if force else signal.SIGTERM)
        except (ProcessLookupError, PermissionError):
            pass

    def reap(self):
        now = self.clock()
        for slot, record in list(self.running.items()):
            if self._alive(record):
                if now >= record["deadline"] and record["killed"] is None:
                    self.log(f"{record['name']} passed its {self.config['job_timeout']} s backstop; stopping it")
                    self._kill(record, force=False)
                    record["killed"] = now
                elif record["killed"] is not None and now - record["killed"] >= KILL_GRACE:
                    self._kill(record, force=True)
                continue
            code = record["process"].returncode if record["process"] is not None else None
            self.log(f"{record['name']} exited ({code if code is not None else 'adopted'}); slot {slot} free")
            _remove_tree(self.runner_dir(record["name"]))
            _remove_tree(self.hook_dir(record["name"]))
            del self.running[slot]

    def adopt_leftovers(self):
        """After a launcher restart: runners still running keep their slot; the rest are removed."""
        root = self.config["runners_root"]
        if not os.path.isdir(root):
            os.makedirs(root, exist_ok=True)
            return
        for entry in os.scandir(root):
            if entry.name.endswith(".gone"):
                _remove_tree(entry.path)
                continue
            name = entry.name[:-5] if entry.name.endswith(".hook") else entry.name
            match = RUNNER_NAME.match(name)
            if not match:
                continue
            slot = int(match.group(3))
            if slot in self.running or match.group(2) != self.config["host"]:
                continue
            try:
                with open(_paths(self.config).join(self.hook_dir(name), "pid"), encoding="utf-8") as stream:
                    pid = int(stream.read().strip())
            except (OSError, ValueError):
                pid = None
            record = {"name": name, "process": None, "pid": pid, "killed": None,
                      "deadline": self.clock() + self.config["job_timeout"]}
            if pid is not None and self._alive(record):
                self.running[slot] = record
                self.log(f"adopted running {name} in slot {slot}")
            else:
                _remove_tree(self.runner_dir(name))
                _remove_tree(self.hook_dir(name))

    def prune_logs(self):
        directory = _paths(self.config).join(self.config["runners_root"], "logs")
        now = self.clock()
        try:
            entries = list(os.scandir(directory))
        except FileNotFoundError:
            return
        for entry in entries:
            if entry.name.endswith(".log") and now - entry.stat().st_mtime > LOG_KEEP_SECONDS:
                os.unlink(entry.path)

    def step(self):
        self.reap()
        self.take_spool()
        now = self.clock()
        for slot in sorted(self.held):
            queue = []
            for document, received in self.held[slot]:
                if now - received > self.config["max_age"]:
                    self.log(f"dropped {document['runner_name']}: slot {slot} stayed busy")
                else:
                    queue.append((document, received))
            self.held[slot] = queue
            if slot in self.running or not queue:
                continue
            document, _received = queue.pop(0)
            try:
                self.start(document)
            except (OSError, RuntimeError, ValueError, tarfile.TarError, zipfile.BadZipFile) as error:
                self.log(f"could not start {document['runner_name']}: {error}")
                _remove_tree(self.runner_dir(document["runner_name"]))
                _remove_tree(self.hook_dir(document["runner_name"]))

    def serve(self):
        verify_archive(self.config["runner_archive"], self.config["runner_archive_sha256"])
        self.adopt_leftovers()
        while True:
            self.step()
            self.prune_logs()
            time.sleep(self.config["poll"])


def receive(config, stream, clock=time.time):
    """Forced-command entry: check one job document from stdin and drop it into the spool."""
    data = stream.read(DOCUMENT_LIMIT + 1)
    if len(data) > DOCUMENT_LIMIT:
        return "job document too large"
    try:
        document = json.loads(data)
    except ValueError:
        return "job document is not JSON"
    errors = validate_document(document, config)
    if errors:
        return "; ".join(errors)
    name = document["runner_name"]
    temporary = os.path.join(config["spool"], f".{name}.tmp")
    final = os.path.join(config["spool"], f"{name}.job")
    if os.path.lexists(final):
        return "job document already delivered"
    _write(temporary, json.dumps(document, sort_keys=True))
    os.replace(temporary, final)
    return None


def main(argv=None):
    parser = argparse.ArgumentParser(description="Start single-use RawLab runners from dispatcher job files.")
    parser.add_argument("command", choices=("serve", "receive"))
    parser.add_argument("--config", required=True)
    args = parser.parse_args(argv)
    try:
        config = load_config(args.config)
    except (OSError, ValueError) as error:
        print(f"configuration error: {error}", file=sys.stderr)
        return 2
    if args.command == "receive":
        try:
            error = receive(config, sys.stdin.buffer)
        except OSError as failure:
            error = str(failure)
        if error:
            print(f"refused: {error}", file=sys.stderr)
            return 1
        return 0
    Launcher(config).serve()
    return 0


if __name__ == "__main__":
    sys.exit(main())
