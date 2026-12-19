"""Low-privilege launcher for RawLab's local JIT runners (docs/process/ci.md, "Local runner pools").

Runs as the CI account on a pool host and never holds the dispatcher's token. It receives job
documents from the central dispatcher (scripts/ci/jit_dispatch.py): one single-use runner config,
the run id it was registered for, a slot and that slot's persistent work folder.

  receive  The ssh forced command of the dispatcher's delivery key: read one job document from
           stdin, check it against this host's configuration and drop it into the spool.
  serve    Watch the spool. Each job file is read and deleted at once, checked again, and started
           in the slot's runner directory (runners_root/slot<N>), emptied and unpacked afresh from
           a SHA-256-pinned runner archive for every runner. The runner's
           .env points the job-started hook at the wrapper installed next to this file
           (job-started.sh or job-started-windows.sh) and at this runner's expectation, so a runner
           that is handed any other job is stopped before its next step (runner_job_guard.py). The
           runner starts with only the hook shell folder and system folders on PATH; its jobs'
           PATH (runner_path) reaches it through .env. One runner per slot at a time; a slot's
           next runner waits until the previous one has exited, because they share the slot's
           work folder.

The hook comes from this file's own directory, never from the configuration: the install puts this
file, the guard and the wrapper in a directory the CI account cannot write (docs/process/ci.md,
"Installed Files and Accounts"), and `serve` refuses to start otherwise. The runner config travels
to the runner in ACTIONS_RUNNER_INPUT_JITCONFIG, which the runner reads and removes from its
environment, so it is never on a command line, in a step's environment or on disk after the job
file is deleted.
Self-contained and compatible with Python 3.9 (the root-owned Command Line Tools interpreter).
"""
import argparse
import base64
import binascii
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
# The files a runner config holds; the runner writes each one into its own directory under its key.
JIT_CONFIG_FILES = frozenset({".runner", ".credentials", ".credentials_rsaparams"})
MAX_SLOTS = 16
DEFAULT_MAX_AGE = 600
# GitHub stops a job after 6 hours; the backstop adds time for checkout, hooks and log upload.
DEFAULT_JOB_TIMEOUT = 6 * 3600 + 1800
KILL_GRACE = 60
# A slot's runner directory: runners_root/slot<N>. Stable per slot, because macOS asks once per
# executable path (and code signature) whether Runner.Listener may open files on a removable volume
# (TCC). A new path for every runner raised that dialog again for every job, and the runner stalled
# until someone answered it in the CI account's session. The registration name stays per runner.
SLOT_DIRECTORY = re.compile(r"^slot([1-9][0-9]?)$")
STALE_STOP_TRIES = 10
LOG_KEEP_SECONDS = 7 * 86400
ENV_NAME = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
# Never forwarded to a runner or written to its .env: the hook and JIT input are the launcher's,
# and no token of any kind belongs on a local runner.
FORBIDDEN_ENV_PREFIXES = ("RAWLAB_JIT_", "ACTIONS_RUNNER_", "GITHUB_", "RUNNER_")
FORBIDDEN_ENV_WORDS = ("TOKEN", "SECRET", "PASSWORD", "CREDENTIAL")
# Also never forwarded or written: what the job-started hook's shell or the dynamic loader acts on
# before the wrapper's first line runs (startup files, imported options and functions, PS4 under
# xtrace, preloaded libraries), and PATH/PATHEXT, which decide which shell runs the hook. The
# launcher sets PATH itself.
SHELL_ENV_NAMES = frozenset({"PATH", "PATHEXT", "BASH_ENV", "ENV", "SHELLOPTS", "BASHOPTS", "PS4", "IFS",
                             "CDPATH", "GLOBIGNORE", "MSYS", "CYGWIN", "POSIXLY_CORRECT", "SSH_CLIENT",
                             "SSH2_CLIENT"})
SHELL_ENV_PREFIXES = ("BASH_FUNC_", "DYLD_", "LD_")
HOOK_WRAPPERS = {"windows": "job-started-windows.sh", "posix": "job-started.sh"}
GUARD_SCRIPT = "runner_job_guard.py"
# The runner looks up the hook's shell on PATH (HostContext.GetDefaultShellForScript: `bash`, and
# only without one `sh`, for .sh), and later PATH entries such as cargo/bin and the venv belong to
# the CI account. So every runner's PATH starts with a directory the CI account cannot change that
# holds that shell: <install dir>/shell/bash -> /bin/bash (install-mini-owner.sh), on Windows the
# admin-owned Git for Windows bin directory (C:\Program Files\Git\bin\bash.exe). A .ps1 hook is
# never used on Windows: runner v2.339.1 invokes `pwsh -command` without `-NoProfile`, which would
# run CI-writable PowerShell profiles before the guard starts.
SHELL_DIRECTORY = "shell"
WINDOWS_SHELL_DIRECTORY = "C:\\Program Files\\Git\\bin"
WINDOWS_SHELL = "c:\\program files\\git\\bin\\bash.exe"
WINDOWS_GIT_ROOT = "c:\\program files\\git"
WINDOWS_GIT_USR = "c:\\program files\\git\\usr"
WINDOWS_GIT_USR_BIN = "c:\\program files\\git\\usr\\bin"
WINDOWS_REAL_SHELL = "c:\\program files\\git\\usr\\bin\\bash.exe"
WINDOWS_GIT_HELPERS = (
    WINDOWS_REAL_SHELL,
    "c:\\program files\\git\\usr\\bin\\env.exe",
    "c:\\program files\\git\\usr\\bin\\cygpath.exe",
)
# Well-known Windows administrative SIDs allowed to own or write the launcher, guard, hook and hook
# shell: BUILTIN\Administrators, NT AUTHORITY\SYSTEM, NT SERVICE\TrustedInstaller. Built-in local
# Administrator accounts (S-1-5-21-...-500) are also accepted by _is_windows_admin_sid().
WINDOWS_ADMIN_SIDS = frozenset({
    "S-1-5-32-544",
    "S-1-5-18",
    "S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",
})
WINDOWS_CREATOR_OWNER_SID = "S-1-3-0"
WINDOWS_INHERIT_ONLY_ACE = 0x08
WINDOWS_ACCESS_ALLOWED_ACE_TYPE = 0x00
WINDOWS_ACCESS_ALLOWED_CALLBACK_ACE_TYPE = 0x09
WINDOWS_ACCESS_ALLOWED_ACE_TYPES = frozenset({
    WINDOWS_ACCESS_ALLOWED_ACE_TYPE,
    WINDOWS_ACCESS_ALLOWED_CALLBACK_ACE_TYPE,
})
# ACCESS_DENIED_ACE, ACCESS_DENIED_OBJECT_ACE, ACCESS_DENIED_CALLBACK_ACE,
# ACCESS_DENIED_CALLBACK_OBJECT_ACE; any other non-allow ACE type fails closed.
WINDOWS_ACCESS_DENIED_ACE_TYPES = frozenset({0x01, 0x06, 0x0A, 0x0C})
WINDOWS_FILE_ATTRIBUTE_REPARSE_POINT = 0x0400
WINDOWS_INVALID_FILE_ATTRIBUTES = 0xFFFFFFFF
# Any NTFS permission that lets an account replace, modify, delete, or change ownership/ACL of a
# file or directory: GENERIC_ALL, GENERIC_WRITE, WRITE_OWNER, WRITE_DAC, DELETE,
# FILE_WRITE_ATTRIBUTES, FILE_DELETE_CHILD, FILE_WRITE_EA,
# FILE_APPEND_DATA/FILE_ADD_SUBDIRECTORY, FILE_WRITE_DATA/FILE_ADD_FILE.
WINDOWS_WRITE_MASK = (0x10000000 | 0x40000000 | 0x00080000 | 0x00040000 | 0x00010000
                      | 0x00000100 | 0x00000040 | 0x00000010 | 0x00000004 | 0x00000002)
# What the runner itself looks up on the jobs' PATH before the job-started hook has run: the hook's
# shell, and tar, with which the worker unpacks the job's actions during "Set up job". Each must be
# the root-owned link of that name in the shell folder (install-mini-owner.sh: shell/bash ->
# /bin/bash, shell/tar -> /usr/bin/tar), never a planted copy further down PATH.
POSIX_RUNNER_TOOLS = ("bash", "tar")
# WhichUtil's list when PATHEXT is unset; the launcher never passes PATHEXT to a runner.
RUNNER_PATHEXT = ".COM;.EXE;.BAT;.CMD;.VBS;.VBE;.JS;.JSE;.WSF;.WSH;.MSC"
# run.sh and run-helper.sh call dirname, readlink, cp and rm by name before the listener has read
# .env, and runner_path's CI-owned folders could hold planted copies that strip the hook from .env.
# So run.sh (run.cmd alike) starts with the hook shell folder and these system folders only; the
# listener then loads the jobs' PATH from .env into its own environment (Program.LoadAndSetEnv,
# runner v2.339.1), and the worker and the job-started hook inherit it.
RUNNER_START_PATH = {"posix": ("/usr/bin", "/bin", "/usr/sbin", "/sbin"),
                     "windows": ("C:\\Windows\\System32", "C:\\Windows", "C:\\Windows\\System32\\Wbem",
                                 "C:\\Windows\\System32\\WindowsPowerShell\\v1.0")}


def _fold(value):
    """ASCII case folding: what .NET's OrdinalIgnoreCase does to the ASCII names compared here.
    str.casefold() is wider (the Kelvin sign U+212A folds to k, the long s U+017F to s), so text
    the runner reads differently could pass for a name here. Non-ASCII text is left as it is and
    never equals an ASCII name."""
    text = str(value or "")
    return text.lower() if text.isascii() else text


def _windows(config):
    return POOL_OS[config["pool"]] == "windows"


def _paths(config):
    return ntpath if _windows(config) else posixpath


# The slot's persistent cache root (runner_env), which local jobs keep their SwiftPM builds in
# (.github/workflows/ci.yml, "Use the slot's SwiftPM cache"); one per slot, created like slot_dirs.
LOCAL_CACHE = "RAWLAB_LOCAL_CACHE"


def _absolute(path, windows):
    return bool(re.match(r"^[A-Za-z]:\\", path)) if windows else path.startswith("/")


def forbidden_env_name(name):
    upper = name.upper()
    return (upper.startswith(FORBIDDEN_ENV_PREFIXES + SHELL_ENV_PREFIXES) or upper in SHELL_ENV_NAMES
            or any(word in upper for word in FORBIDDEN_ENV_WORDS))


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
        "slot_dirs": raw.get("slot_dirs") or [],
        "job_timeout": int(raw.get("job_timeout", DEFAULT_JOB_TIMEOUT)),
        "max_age": int(raw.get("max_age", DEFAULT_MAX_AGE)), "poll": float(raw.get("poll", 2)),
    }
    if not re.match(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$", config["repository"]):
        raise ValueError("repository must be owner/name")
    if not HOST_NAME.match(config["host"]):
        raise ValueError("host must be 1-12 lowercase letters or digits (the dispatcher's host name)")
    if not isinstance(config["slots"], int) or not 1 <= config["slots"] <= MAX_SLOTS:
        raise ValueError(f"slots must be 1..{MAX_SLOTS}")
    for key in ("spool", "runners_root", "work_root", "runner_archive"):
        if not _absolute(config[key], windows):
            raise ValueError(f"{key} must be an absolute path")
        if any(quote in config[key] for quote in "'\"\n\r"):
            raise ValueError(f"{key} must not contain quotes or line breaks")
    retired = sorted({"hook_python", "guard_script"} & set(raw))
    if retired:
        raise ValueError(f"{', '.join(retired)} no longer configurable: the hook is installed next to the launcher")
    if not re.match(r"^[0-9a-f]{64}$", config["runner_archive_sha256"]):
        raise ValueError("runner_archive_sha256 must be the archive's SHA-256")
    if not isinstance(config["runner_env"], dict):
        raise ValueError("runner_env must be an object")
    for name, value in config["runner_env"].items():
        if name.upper() == "PATH":
            raise ValueError("runner_env may not set PATH: list it in runner_path")
        if not ENV_NAME.match(name) or forbidden_env_name(name):
            raise ValueError(f"runner_env may not set {name}")
        if not isinstance(value, str) or "\n" in value or "\r" in value:
            raise ValueError(f"runner_env {name} must be a one-line string")
    for key in ("runner_path", "slot_dirs"):
        if not isinstance(config[key], list) or not all(isinstance(item, str) and "\n" not in item and "\r" not in item
                                                         for item in config[key]):
            raise ValueError(f"{key} must be a list of one-line strings")
    cache = config["runner_env"].get(LOCAL_CACHE)
    if cache is not None and ("{slot}" not in cache or not _absolute(cache, windows)
                              or cache.rstrip("/\\") not in [item.rstrip("/\\") for item in config["slot_dirs"]]):
        # Two slots run at once; a shared cache folder would be written by both.
        raise ValueError(f"runner_env {LOCAL_CACHE} must be an absolute folder per slot ({{slot}}) that "
                         "slot_dirs also lists, so the launcher creates it")
    return config


def render(template, slot, work_folder):
    return template.replace("{slot}", str(slot)).replace("{work_folder}", work_folder)


def make_slot_directory(path):
    """Create one of slot_dirs (the slot's TMPDIR, its RAWLAB_LOCAL_CACHE, ...). A symlink in its
    place is refused, as for the slot's runner folder: the runner would write through it."""
    if os.path.islink(path.rstrip("/\\") or path):
        raise RuntimeError(f"{path} is a symbolic link; remove it by hand")
    os.makedirs(path, exist_ok=True)


def _unique_keys(pairs):
    """Keys are ASCII and unique ignoring ASCII case: the runner reads .runner with case-insensitive
    names, so keys that differ only in case, or a non-ASCII key that some folding maps onto a
    setting's name, could show this check one value and the runner another."""
    result = {}
    for key, value in pairs:
        if not key.isascii():
            raise ValueError(f"non-ASCII key {key!r}")
        if key.lower() in result:
            raise ValueError(f"duplicate key {key!r}")
        result[key.lower()] = value
    return result


def _decode_json(text):
    return json.loads(base64.b64decode(text, validate=True).decode("utf-8-sig"), object_pairs_hook=_unique_keys)


def jit_config_problems(value, config, document):
    """Why the runner config itself is not this document's runner; empty when it is.

    A job document's fields are only what the dispatcher says; the config decides what the runner
    does. Its .runner must name this repository, this document's runner name and this slot's work
    folder, so a config for another repository, runner or folder never starts here.

    This catches misdelivery (a config meant for another runner, slot or repository), not forgery:
    whoever can write a job document can also write a .runner that passes. The credentials decide
    which registration the runner gets jobs for, and the job-started guard is the real check.
    """
    try:
        files = _decode_json(value)
        if not isinstance(files, dict) or ".runner" not in files or not set(files) <= JIT_CONFIG_FILES \
                or not all(isinstance(item, str) for item in files.values()):
            return ["encoded_jit_config does not hold a runner's configuration files"]
        runner = _decode_json(files[".runner"])
    except (ValueError, TypeError, binascii.Error, UnicodeDecodeError) as error:
        return [f"encoded_jit_config cannot be read: {error}"]
    if not isinstance(runner, dict):
        return ["encoded_jit_config has no runner settings"]
    problems = []
    url = runner.get("githuburl")
    if not isinstance(url, str) or _fold(url.rstrip("/")) != _fold(f"https://github.com/{config['repository']}"):
        problems.append(f"runner config is for {url!r}, not https://github.com/{config['repository']}")
    if runner.get("agentname") != document["runner_name"]:
        problems.append(f"runner config names {runner.get('agentname')!r}, not {document['runner_name']!r}")
    if runner.get("workfolder") != document["work_folder"]:
        problems.append(f"runner config works in {runner.get('workfolder')!r}, not {document['work_folder']!r}")
    return problems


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
    elif not errors:
        errors.extend(jit_config_problems(config_value, config, document))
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


def _leaves(name):
    parts = name.replace("\\", "/").split("/")
    return name.startswith(("/", "\\")) or ".." in parts or bool(re.match(r"^[A-Za-z]:", name))


def _checked_members(archive):
    """Python 3.9.6 (the Command Line Tools interpreter) has no tarfile data filter: accept only
    plain files, directories and links that stay inside the runner directory, without set-id bits."""
    members = []
    for member in archive.getmembers():
        if _leaves(member.name):
            raise RuntimeError(f"runner archive member {member.name!r} leaves the runner directory")
        if member.issym() or member.islnk():
            base = posixpath.dirname(member.name) if member.issym() else ""
            target = posixpath.normpath(posixpath.join(base, member.linkname))
            if member.linkname.startswith("/") or target == ".." or target.startswith("../"):
                raise RuntimeError(f"runner archive link {member.name!r} points outside the runner directory")
        elif not (member.isfile() or member.isdir()):
            raise RuntimeError(f"runner archive member {member.name!r} is not a file, directory or link")
        member.mode &= 0o755
        members.append(member)
    return members


def extract_runner(path, sha256, target):
    """Unpack the pinned runner archive into a new directory, refusing paths that leave it."""
    verify_archive(path, sha256)
    os.makedirs(target)
    if path.lower().endswith(".zip"):
        with zipfile.ZipFile(path) as archive:
            for member in archive.namelist():
                if _leaves(member):
                    raise RuntimeError(f"runner archive member {member!r} leaves the runner directory")
            archive.extractall(target)
        return
    with tarfile.open(path) as archive:
        if hasattr(tarfile, "data_filter"):
            archive.extractall(target, filter="data")
        else:
            archive.extractall(target, members=_checked_members(archive))


def installed_hook(windows, here=None):
    """The job-started wrapper installed next to this launcher (never taken from the config)."""
    here = here or os.path.dirname(os.path.abspath(__file__))
    return (ntpath if windows else posixpath).join(here, HOOK_WRAPPERS["windows" if windows else "posix"])


def installed_shell_directory(windows, here=None):
    """The directory that comes first on every runner's PATH (never taken from the config)."""
    if windows:
        return WINDOWS_SHELL_DIRECTORY
    return posixpath.join(here or os.path.dirname(os.path.abspath(__file__)), SHELL_DIRECTORY)


def hook_problems(hook_wrapper, windows):
    """Why this job-started hook path must not be used; empty when safe.

    A .ps1 hook is refused: runner v2.339.1 invokes `pwsh -command` without `-NoProfile`, which
    executes CI-writable PowerShell profile scripts before the guard runs. Only an exact lowercase
    `.sh` hook (HostContext.GetDefaultShellForScript uses a case-sensitive C# switch) with no
    whitespace (ScriptHandlerHelpers passes `-e {0}` unquoted) is accepted.
    """
    text = str(hook_wrapper or "")
    paths = ntpath if windows else posixpath
    problems = []
    extension = paths.splitext(text)[1]
    if extension != ".sh":
        problems.append(f"job-started hook {hook_wrapper!r} must end with .sh (refusing {extension or 'no extension'})")
    if any(ch.isspace() for ch in text):
        problems.append(f"job-started hook {hook_wrapper!r} must not contain whitespace")
    return problems


def _is_windows_admin_sid(sid):
    return sid in WINDOWS_ADMIN_SIDS or (sid.startswith("S-1-5-21-") and sid.endswith("-500"))


def _windows_descriptor_problems(path, owner_sid, aces, current_sid=None):
    """Pure NTFS ownership/DACL check for `path`: must be admin-owned and non-writable by non-admin
    accounts (including the CI account). `aces` is a list of (ace_type, ace_flags, mask, sid) or
    None when the object has a NULL DACL (grants Everyone full control). Fails closed on any
    unsupported non-deny ACE type."""
    problems = []
    if not owner_sid or not _is_windows_admin_sid(owner_sid) or (current_sid and owner_sid == current_sid):
        problems.append(f"{path} is not owned by an administrator ({owner_sid or 'unknown'})")
    if aces is None:
        problems.append(f"{path} has a null DACL (writable by everyone)")
        return problems
    for ace_type, ace_flags, mask, sid in aces:
        if ace_type in WINDOWS_ACCESS_DENIED_ACE_TYPES:
            continue
        if ace_type not in WINDOWS_ACCESS_ALLOWED_ACE_TYPES:
            problems.append(f"{path} has unsupported non-deny ACE type 0x{ace_type:02x}")
            break
        if not (mask & WINDOWS_WRITE_MASK):
            continue
        if _is_windows_admin_sid(sid):
            continue
        if sid == WINDOWS_CREATOR_OWNER_SID and (ace_flags & WINDOWS_INHERIT_ONLY_ACE):
            continue
        problems.append(f"{path} grants write access to non-admin SID {sid or 'unknown'}")
        break
    return problems


def _is_windows_reparse_point(path):
    """Whether `path` is an NTFS symlink, directory junction or other reparse point."""
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetFileAttributesW.argtypes = (wintypes.LPCWSTR,)
    kernel32.GetFileAttributesW.restype = wintypes.DWORD
    attrs = int(kernel32.GetFileAttributesW(path))
    if attrs == WINDOWS_INVALID_FILE_ATTRIBUTES:
        raise OSError(ctypes.get_last_error(), f"GetFileAttributesW failed for {path}")
    return bool(attrs & WINDOWS_FILE_ATTRIBUTE_REPARSE_POINT)


def _windows_current_user_sid():
    """Return the string SID of the current process's user account on Windows."""
    import ctypes
    from ctypes import wintypes

    class SidAndAttributes(ctypes.Structure):
        _fields_ = [("Sid", ctypes.c_void_p), ("Attributes", wintypes.DWORD)]

    advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetCurrentProcess.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
    kernel32.CloseHandle.restype = wintypes.BOOL
    kernel32.LocalFree.argtypes = (ctypes.c_void_p,)
    kernel32.LocalFree.restype = ctypes.c_void_p
    advapi32.OpenProcessToken.argtypes = (wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE))
    advapi32.OpenProcessToken.restype = wintypes.BOOL
    advapi32.GetTokenInformation.argtypes = (wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
                                             ctypes.POINTER(wintypes.DWORD))
    advapi32.GetTokenInformation.restype = wintypes.BOOL
    advapi32.ConvertSidToStringSidW.argtypes = (ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p))
    advapi32.ConvertSidToStringSidW.restype = wintypes.BOOL

    token = wintypes.HANDLE()
    if not advapi32.OpenProcessToken(kernel32.GetCurrentProcess(), 0x0008, ctypes.byref(token)):  # TOKEN_QUERY
        raise OSError(ctypes.get_last_error(), "OpenProcessToken failed")
    try:
        needed = wintypes.DWORD(0)
        advapi32.GetTokenInformation(token, 1, None, 0, ctypes.byref(needed))  # TokenUser
        if not needed.value:
            raise OSError(ctypes.get_last_error(), "GetTokenInformation(TokenUser) size failed")
        buf = ctypes.create_string_buffer(needed.value)
        if not advapi32.GetTokenInformation(token, 1, buf, needed.value, ctypes.byref(needed)):
            raise OSError(ctypes.get_last_error(), "GetTokenInformation(TokenUser) failed")
        user = SidAndAttributes.from_buffer(buf)
        text_ptr = ctypes.c_void_p()
        if not advapi32.ConvertSidToStringSidW(user.Sid, ctypes.byref(text_ptr)):
            raise OSError(ctypes.get_last_error(), "ConvertSidToStringSidW failed")
        try:
            return ctypes.wstring_at(text_ptr)
        finally:
            kernel32.LocalFree(text_ptr)
    finally:
        kernel32.CloseHandle(token)


def _read_windows_security(path):
    """Return (owner_sid, aces) for `path` on Windows via Win32 GetNamedSecurityInfoW."""
    import ctypes
    from ctypes import wintypes

    class AclSizeInfo(ctypes.Structure):
        _fields_ = [("AceCount", wintypes.DWORD), ("AclBytesInUse", wintypes.DWORD), ("AclBytesFree", wintypes.DWORD)]

    class AceHeader(ctypes.Structure):
        _fields_ = [("AceType", ctypes.c_ubyte), ("AceFlags", ctypes.c_ubyte), ("AceSize", ctypes.c_ushort)]

    class AccessAllowedAce(ctypes.Structure):
        _fields_ = [("Header", AceHeader), ("Mask", wintypes.DWORD), ("SidStart", ctypes.c_ubyte)]

    advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    advapi32.GetNamedSecurityInfoW.argtypes = (
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
        ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_void_p),
    )
    advapi32.GetNamedSecurityInfoW.restype = wintypes.DWORD
    advapi32.ConvertSidToStringSidW.argtypes = (ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p))
    advapi32.ConvertSidToStringSidW.restype = wintypes.BOOL
    advapi32.GetAclInformation.argtypes = (ctypes.c_void_p, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD)
    advapi32.GetAclInformation.restype = wintypes.BOOL
    advapi32.GetAce.argtypes = (ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p))
    advapi32.GetAce.restype = wintypes.BOOL
    kernel32.LocalFree.argtypes = (ctypes.c_void_p,)
    kernel32.LocalFree.restype = ctypes.c_void_p

    def sid_to_string(sid_ptr):
        if not sid_ptr:
            return ""
        text_ptr = ctypes.c_void_p()
        if not advapi32.ConvertSidToStringSidW(sid_ptr, ctypes.byref(text_ptr)):
            return ""
        try:
            return ctypes.wstring_at(text_ptr)
        finally:
            kernel32.LocalFree(text_ptr)

    owner_ptr, dacl_ptr, sd_ptr = ctypes.c_void_p(), ctypes.c_void_p(), ctypes.c_void_p()
    status = advapi32.GetNamedSecurityInfoW(
        path, 1, 0x00000001 | 0x00000004,  # SE_FILE_OBJECT, OWNER | DACL
        ctypes.byref(owner_ptr), None, ctypes.byref(dacl_ptr), None, ctypes.byref(sd_ptr))
    if status != 0:
        raise OSError(status, f"GetNamedSecurityInfoW failed for {path}")
    try:
        owner_sid = sid_to_string(owner_ptr)
        if not dacl_ptr.value:
            return owner_sid, None
        size_info = AclSizeInfo()
        if not advapi32.GetAclInformation(dacl_ptr, ctypes.byref(size_info), ctypes.sizeof(size_info), 2):
            raise OSError(ctypes.get_last_error(), f"GetAclInformation failed for {path}")
        aces = []
        for index in range(size_info.AceCount):
            ace_ptr = ctypes.c_void_p()
            if not advapi32.GetAce(dacl_ptr, index, ctypes.byref(ace_ptr)):
                raise OSError(ctypes.get_last_error(), f"GetAce failed for {path}")
            header = AceHeader.from_address(ace_ptr.value)
            if header.AceType in WINDOWS_ACCESS_ALLOWED_ACE_TYPES:
                ace = AccessAllowedAce.from_address(ace_ptr.value)
                sid = sid_to_string(ctypes.c_void_p(ace_ptr.value + AccessAllowedAce.SidStart.offset))
                aces.append((header.AceType, header.AceFlags, int(ace.Mask), sid))
            elif header.AceType not in WINDOWS_ACCESS_DENIED_ACE_TYPES:
                # Preserve any unknown non-deny ACE so _windows_descriptor_problems fails closed.
                aces.append((header.AceType, header.AceFlags, 0, ""))
        return owner_sid, aces
    finally:
        if sd_ptr.value:
            kernel32.LocalFree(sd_ptr)


def _windows_acl_problems(path, current_sid=None):
    """Check on Windows that `path` exists, is not a symlink/junction reparse point, is
    admin-owned and is not writable by non-admin SIDs."""
    if not os.path.lexists(path):
        return [f"{path} is missing"]
    try:
        if _is_windows_reparse_point(path):
            return [f"{path} is a symbolic link or junction (reparse point)"]
        owner_sid, aces = _read_windows_security(path)
        if current_sid is None:
            current_sid = _windows_current_user_sid()
    except OSError as error:
        return [f"cannot verify permissions of {path}: {error}"]
    return _windows_descriptor_problems(path, owner_sid, aces, current_sid=current_sid)


def hook_shell(path_value, windows, exists=os.path.lexists, isdir=os.path.isdir, tool="bash"):
    """The file the runner would run the job-started hook with, found as its WhichUtil does: the
    first `bash` on PATH; on Windows the first `bash` with a PATHEXT extension anywhere on PATH,
    and only without one the first `sh` (HostContext.GetDefaultShellForScript for .sh). Empty PATH
    entries are skipped, as there. On POSIX, `tool` looks up another of POSIX_RUNNER_TOOLS the same
    way."""
    paths = ntpath if windows else posixpath
    entries = [entry for entry in path_value.split(";" if windows else ":") if entry]
    if windows:
        extensions = [extension.lower() for extension in RUNNER_PATHEXT.split(";")]
        lookups = [[f"bash{extension}" for extension in extensions],
                   [f"sh{extension}" for extension in extensions]]
    else:
        lookups = [[tool]]
    for names in lookups:
        for entry in entries:
            for name in names:
                candidate = paths.join(entry, name)
                if exists(candidate) and not isdir(candidate):
                    return candidate
    return None


def shell_problems(path, windows, shell_directory, uid=None, tool="bash", acl_check=None):
    """Why the hook's shell `path` (or another of POSIX_RUNNER_TOOLS, `tool`) could be one the CI
    account controls; empty when it cannot.

    It must be the one in `shell_directory` (the first PATH entry), and that link, its directory,
    the file it resolves to and that file's directory must not be owned or writable by this account.
    """
    if path is None:
        return [f"no {tool} for the runner on the jobs' PATH"]
    if windows:
        expected_dir = ntpath.normcase(WINDOWS_SHELL_DIRECTORY)
        if ntpath.normcase(shell_directory) != expected_dir or ntpath.normcase(path) != WINDOWS_SHELL:
            return [f"the job-started hook would run with {path}, not {WINDOWS_SHELL_DIRECTORY}\\bash.exe"]
        check = _windows_acl_problems if (acl_check is None and os.name == "nt") else acl_check
        if check is None:
            return []
        problems = []
        checked = []
        items = [path, shell_directory, WINDOWS_GIT_ROOT, WINDOWS_GIT_USR, WINDOWS_GIT_USR_BIN, *WINDOWS_GIT_HELPERS]
        if os.name == "nt" and acl_check is None:
            for binary in (path, *WINDOWS_GIT_HELPERS):
                resolved = os.path.realpath(binary)
                items.extend([resolved, ntpath.dirname(resolved)])
        for item in items:
            key = ntpath.normcase(item)
            if key in checked:
                continue
            checked.append(key)
            problems.extend(check(item))
        if os.name == "nt" and acl_check is None and not problems:
            for binary in (path, *WINDOWS_GIT_HELPERS):
                if not os.path.isfile(binary):
                    problems.append(f"{binary} is not an executable file")
        return problems
    if posixpath.dirname(path) != shell_directory:
        return [f"the runner would run {path}, not the {tool} in {shell_directory}"]
    uid = os.getuid() if uid is None else uid
    target = os.path.realpath(path)
    problems = []
    for item, follow in ((path, False), (shell_directory, True), (target, True), (os.path.dirname(target), True)):
        try:
            info = os.stat(item) if follow else os.lstat(item)
        except OSError:
            problems.append(f"{item} is missing")
            continue
        # A symlink's own mode bits mean nothing; its owner and directory do.
        writable_bits = 0 if stat.S_ISLNK(info.st_mode) else info.st_mode & 0o022
        if info.st_uid == uid or writable_bits or os.access(item, os.W_OK):
            problems.append(f"{item} is owned or writable by this account")
    if not problems and not (os.path.isfile(target) and os.access(target, os.X_OK)):
        problems.append(f"{target} is not an executable file")
    return problems


def runner_tool_problems(path_value, windows, shell_directory, uid=None, acl_check=None):
    """shell_problems for every tool the runner looks up on `path_value` before the hook runs."""
    if windows:
        return shell_problems(hook_shell(path_value, True), True, shell_directory, uid, "bash", acl_check=acl_check)
    return [problem for tool in POSIX_RUNNER_TOOLS
            for problem in shell_problems(hook_shell(path_value, False, tool=tool), False, shell_directory, uid, tool)]


def check_installed(paths, uid=None, acl_check=None):
    """Refuse to serve when this account could change the launcher, the guard or the hook wrapper:
    a job of this account must not be able to rewrite what checks the next job."""
    if os.name == "nt" or acl_check is not None:
        check = _windows_acl_problems if acl_check is None else acl_check
        problems = []
        checked_dirs = set()
        for path in paths:
            directory = ntpath.dirname(path)
            key = ntpath.normcase(directory)
            if directory and key not in checked_dirs:
                checked_dirs.add(key)
                problems.extend(check(directory))
            if os.name == "nt" and acl_check is None:
                try:
                    info = os.lstat(path)
                except OSError:
                    problems.append(f"{path} is missing")
                    continue
                if not stat.S_ISREG(info.st_mode):
                    problems.append(f"{path} is not a regular file")
            problems.extend(check(path))
        return problems
    uid = os.getuid() if uid is None else uid
    problems = []
    for path in paths:
        try:
            info = os.lstat(path)
        except OSError:
            problems.append(f"{path} is missing")
            continue
        if not stat.S_ISREG(info.st_mode):
            problems.append(f"{path} is not a regular file")
        directory = os.path.dirname(path)
        for item, item_info in ((path, info), (directory, os.stat(directory))):
            if item_info.st_uid == uid or os.access(item, os.W_OK) or item_info.st_mode & 0o022:
                problems.append(f"{item} is writable or owned by this account")
    return problems


def expectation_text(config, document):
    """What runner_job_guard.py accepts for this runner: this repository's run, nothing else."""
    return json.dumps({"repository": config["repository"], "run_id": document["run_id"], "pool": config["pool"],
                       "label": document["label"], "runner_name": document["runner_name"]}, sort_keys=True) + "\n"


def runner_files(config, document, hook_wrapper, expectation, path):
    """Return {file name: text} for the runner directory: its .env (read by the runner listener).

    `path` is the jobs' PATH (job_path). It is the only PATH line: runner_env cannot set one, and
    the launcher's own lines come last, where the listener's later assignment wins.
    """
    slot, work_folder = document["slot"], document["work_folder"]
    bad_hook = hook_problems(hook_wrapper, _windows(config))
    if bad_hook:
        raise ValueError("; ".join(bad_hook))
    refused = sorted(name for name in config["runner_env"] if forbidden_env_name(name))
    if refused:
        raise ValueError(f"runner_env may not set {', '.join(refused)}")
    lines = [f"{name}={render(value, slot, work_folder)}" for name, value in sorted(config["runner_env"].items())]
    lines.append(f"PATH={path}")
    lines.append(f"ACTIONS_RUNNER_HOOK_JOB_STARTED={hook_wrapper}")
    lines.append(f"RAWLAB_JIT_EXPECTATION={expectation}")
    # The listener splits .env at \r as well as \n: a break inside a value would add a line.
    if any("\r" in line or "\n" in line for line in lines):
        raise ValueError("a runner .env value spans lines")
    return {".env": "\n".join(lines) + "\n"}


def runner_path(config, document, inherited):
    """The configured runner_path, or the launcher's own PATH: what jobs find after the hook shell.

    The runner's run.sh / run.cmd and its listener never read a .path file (only the service
    wrapper runsvc.sh does); the listener reads .env, so this goes there (job_path).
    """
    if not config["runner_path"]:
        return inherited
    separator = ";" if _windows(config) else ":"
    return separator.join(render(item, document["slot"], document["work_folder"]) for item in config["runner_path"])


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
    _remove_tree(path + ".gone")  # a leftover from an earlier removal would block the rename
    try:
        os.rename(path, path + ".gone")
    except OSError:
        return True
    _remove_tree(path + ".gone")
    return False


class Launcher:
    def __init__(self, config, clock=time.time, popen=subprocess.Popen, run=subprocess.run, log=None,
                 environ=None, hook_wrapper=None, shell_directory=None, uid=None, acl_check=None):
        self.config = config
        self.uid = uid  # the CI account's uid for the ownership checks; None: this process's
        self.acl_check = acl_check  # Windows NTFS ownership/ACL check override for tests; None: Win32 on nt
        self.hook_wrapper = hook_wrapper or installed_hook(_windows(config))
        self.shell_directory = shell_directory or installed_shell_directory(_windows(config))
        self.clock = clock
        self._popen = popen
        self._run = run
        self.log = log or (lambda message: print(time.strftime("%Y-%m-%dT%H:%M:%S ") + message, flush=True))
        self.environ = os.environ if environ is None else environ
        self.running = {}   # slot -> {"name", "process" or None, "pid", "deadline", "killed"}
        self.held = {}      # slot -> [(document, received)] waiting for the slot to free up
        self.unreadable = set()

    # Paths -----------------------------------------------------------------------------------
    def runner_dir(self, slot):
        """The slot's runner directory, the same for every runner of the slot (SLOT_DIRECTORY)."""
        return _paths(self.config).join(self.config["runners_root"], f"slot{int(slot)}")

    def hook_dir(self, slot):
        """The slot's expectation and pid file, outside the runner directory."""
        return self.runner_dir(slot) + ".hook"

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
    def job_path(self, document):
        """PATH of the runner's jobs and its job-started hook (written to .env): the hook shell
        folder, then runner_path. RuntimeError when the hook could run with a shell the CI account
        controls."""
        windows = _windows(self.config)
        inherited = next((value for key, value in self.environ.items() if key.upper() == "PATH"), "")
        path = (";" if windows else ":").join([self.shell_directory, runner_path(self.config, document, inherited)])
        problems = runner_tool_problems(path, windows, self.shell_directory, self.uid, acl_check=self.acl_check)
        if problems:
            raise RuntimeError(f"refusing to start {document['runner_name']}: {'; '.join(problems)}")
        return path

    def runner_environment(self, document):
        """The environment run.sh / run.cmd start with: no PATH folder the CI account owns."""
        windows = _windows(self.config)
        env = child_environment(self.environ)  # drops PATH, PATHEXT and the shell variables
        env["PATH"] = (";" if windows else ":").join(
            [self.shell_directory, *RUNNER_START_PATH["windows" if windows else "posix"]])
        env["ACTIONS_RUNNER_INPUT_JITCONFIG"] = document["encoded_jit_config"]
        return env

    def _own_processes(self):
        """(pid, command line) of this account's processes. `-ww`: without it procps cuts each line to
        80 columns whenever it finds no terminal width (as under pytest on a hosted runner), and a
        slot path past that column would go unseen."""
        result = self._run(["/bin/ps", "-ww", "-U", str(os.getuid()), "-o", "pid=,command="],
                           capture_output=True, text=True)
        processes = []
        for line in result.stdout.splitlines():
            pid, _, command = line.strip().partition(" ")
            if pid.isdigit():
                processes.append((int(pid), command))
        return processes

    def _stop_processes_in(self, directory):
        """Kill this account's processes that run something from `directory` (a previous runner of
        the slot that has not fully exited: its listener, worker or an action's node), and make sure
        they are gone before the directory is replaced."""
        needle = directory.rstrip("/") + "/"  # slot1/ must not match slot10/
        for attempt in range(STALE_STOP_TRIES):
            pids = [pid for pid, command in self._own_processes() if needle in command and pid != os.getpid()]
            if not pids:
                return
            if attempt == 0:
                self.log(f"stopping leftover processes of {directory}: {', '.join(map(str, pids))}")
            for pid in pids:
                try:
                    os.kill(pid, signal.SIGKILL)
                except (ProcessLookupError, PermissionError):
                    pass
            time.sleep(0.2)
        raise RuntimeError(f"processes still run from {directory}")

    def clear_slot(self, slot, directories=None):
        """Remove a slot's runner and hook directories, after stopping whatever still runs from the
        runner directory. RuntimeError when that is not possible: a slot's next runner always starts
        from a fresh copy of the pinned archive, and nothing of the previous one survives."""
        runner_dir, hook_dir = directories or (self.runner_dir(slot), self.hook_dir(slot))
        for path in (runner_dir, hook_dir):
            if os.path.islink(path):
                raise RuntimeError(f"{path} is a symbolic link; remove it by hand")
        if _windows(self.config):
            if _windows_in_use(runner_dir):
                raise RuntimeError(f"{runner_dir} is still in use")
        elif os.path.lexists(runner_dir):
            self._stop_processes_in(runner_dir)
        for path in (runner_dir, hook_dir):
            if not _remove_tree(path):
                raise RuntimeError(f"cannot clear {path}")

    def start(self, document):
        config, name, slot = self.config, document["runner_name"], document["slot"]
        bad_hook = hook_problems(self.hook_wrapper, _windows(config))
        if bad_hook:
            raise RuntimeError(f"refusing to start {name}: {'; '.join(bad_hook)}")
        runner_dir, hook_dir = self.runner_dir(slot), self.hook_dir(slot)
        jobs_path = self.job_path(document)
        env = self.runner_environment(document)
        self.clear_slot(slot)
        extract_runner(config["runner_archive"], config["runner_archive_sha256"], runner_dir)
        os.makedirs(hook_dir, mode=0o700)
        expectation = _paths(config).join(hook_dir, "expected.json")
        _write(expectation, expectation_text(config, document))
        for file_name, text in runner_files(config, document, self.hook_wrapper, expectation, jobs_path).items():
            _write(_paths(config).join(runner_dir, file_name), text, exclusive=False)
        os.makedirs(document["work_folder"], exist_ok=True)
        for template in config["slot_dirs"]:
            make_slot_directory(render(template, slot, document["work_folder"]))
        os.makedirs(_paths(config).dirname(self.log_path(name)), exist_ok=True)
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
        record = {"name": name, "slot": slot, "dir": runner_dir, "hook": hook_dir, "process": process,
                  "pid": process.pid, "deadline": self.clock() + config["job_timeout"], "killed": None}
        try:
            # The guard finds the runner's process tree through this file.
            _write(_paths(config).join(hook_dir, "pid"), f"{process.pid}\n")
        except BaseException:
            self._kill(record, force=True)
            raise
        self.running[slot] = record
        self.log(f"started {name} for run {document['run_id']} in slot {slot}")

    def _alive(self, record):
        if record["process"] is not None:
            return record["process"].poll() is None
        if _windows(self.config):
            return _windows_in_use(record["dir"])
        try:
            os.kill(record["pid"], 0)
        except (ProcessLookupError, PermissionError):
            return False
        result = self._run(["/bin/ps", "-ww", "-o", "command=", "-p", str(record["pid"])], capture_output=True, text=True)
        return record["dir"].rstrip("/") + "/" in result.stdout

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
            if record["process"] is not None and not _windows(self.config):
                try:  # what the job left in the runner's process group (started as its own session)
                    os.killpg(record["pid"], signal.SIGKILL)
                except (ProcessLookupError, PermissionError):
                    pass
            try:
                self.clear_slot(slot, (record["dir"], record["hook"]))
            except (OSError, RuntimeError) as error:
                self.log(f"could not clear slot {slot} yet: {error}; its next runner clears it first")
            del self.running[slot]

    def adopt_leftovers(self):
        """After a launcher restart: runners still running keep their slot; the rest are removed.

        Also handles runner directories named after their registration (the layout before
        SLOT_DIRECTORY), so a launcher update does not strand a runner that is still running.
        """
        root = self.config["runners_root"]
        if not os.path.isdir(root):
            os.makedirs(root, exist_ok=True)
            return
        found = {}
        for entry in os.scandir(root):
            if entry.name.endswith(".gone"):
                _remove_tree(entry.path)
                continue
            base = entry.name[:-5] if entry.name.endswith(".hook") else entry.name
            match, old = SLOT_DIRECTORY.match(base), RUNNER_NAME.match(base)
            if match:
                slot = int(match.group(1))
            elif old and old.group(2) == self.config["host"]:
                slot = int(old.group(3))
            else:
                continue
            found.setdefault(slot, set()).add(base)
        paths = _paths(self.config)
        for slot in sorted(found):
            for base in sorted(found[slot]):
                runner_dir = paths.join(root, base)
                hook_dir = runner_dir + ".hook"
                try:
                    with open(paths.join(hook_dir, "pid"), encoding="utf-8") as stream:
                        pid = int(stream.read().strip())
                except (OSError, ValueError):
                    pid = None
                record = {"name": base, "slot": slot, "dir": runner_dir, "hook": hook_dir, "process": None,
                          "pid": pid, "killed": None, "deadline": self.clock() + self.config["job_timeout"]}
                if slot not in self.running and pid is not None and self._alive(record):
                    self.running[slot] = record
                    self.log(f"adopted running {base} in slot {slot}")
                    continue
                try:
                    self.clear_slot(slot, (runner_dir, hook_dir))
                except (OSError, RuntimeError) as error:
                    self.log(f"could not clear {runner_dir}: {error}")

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
                try:
                    self.clear_slot(slot)
                except (OSError, RuntimeError) as failure:
                    self.log(f"could not clear slot {slot}: {failure}")

    def serve(self):
        windows = _windows(self.config)
        paths = _paths(self.config)
        here = paths.dirname(self.hook_wrapper)
        problems = hook_problems(self.hook_wrapper, windows)
        installed = [os.path.abspath(__file__), self.hook_wrapper, paths.join(here, GUARD_SCRIPT)]
        if windows:
            installed.append(paths.join(here, "python", "python.exe"))
        problems += check_installed(installed, self.uid, acl_check=self.acl_check)
        problems += runner_tool_problems(self.shell_directory, windows, self.shell_directory, self.uid,
                                         acl_check=self.acl_check)
        if problems:
            raise RuntimeError("install the launcher, guard, hook and hook shell links read-only for this account first: "
                               + "; ".join(problems))
        verify_archive(self.config["runner_archive"], self.config["runner_archive_sha256"])
        os.makedirs(self.config["spool"], mode=0o700, exist_ok=True)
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


def open_log(path):
    """Send this process's stdout and stderr to `path`, appending.

    Opened here, by the launcher's own account after the account check, never through a symlink
    and only as a regular file. launchd would open a StandardOutPath itself, in every login session
    that loads the agent (the admin's included) and before the account check, following links on
    the CI-writable volume. A missing log directory is created (0700); one that is a symbolic link
    is refused. Without this the agent would exit 2 every time launchd restarts it, with nothing
    in any log.
    """
    directory = os.path.dirname(os.path.abspath(path))
    os.makedirs(directory, mode=0o700, exist_ok=True)
    if os.name == "nt":
        if _is_windows_reparse_point(directory):
            raise OSError(f"{directory} is a symbolic link or junction (refused)")
        if os.path.lexists(path) and _is_windows_reparse_point(path):
            raise OSError(f"{path} is a symbolic link or junction (refused)")
    if not stat.S_ISDIR(os.lstat(directory).st_mode):
        raise OSError(f"{directory} is not a directory (symbolic links are refused)")
    flags = os.O_WRONLY | os.O_APPEND | os.O_CREAT | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_NONBLOCK", 0)
    descriptor = os.open(path, flags, 0o600)
    try:
        if not stat.S_ISREG(os.fstat(descriptor).st_mode):
            raise OSError(f"{path} is not a regular file")
        for stream in (sys.stdout, sys.stderr):
            if stream is not None:
                try:
                    stream.flush()
                except (OSError, ValueError):
                    pass
        os.dup2(descriptor, 1)
        os.dup2(descriptor, 2)
        if os.name == "nt":
            # Windows startup console streams (_WindowsConsoleIO) cache Win32 HANDLEs that
            # UCRT dup2() closes; rebind Python's streams onto fd 1/2 so later writes and
            # flushes never fail with WinError 6 ("lost sys.stderr", exit 120).
            sys.stdout = open(1, "w", encoding="utf-8", errors="replace", buffering=1, closefd=False)
            sys.stderr = open(2, "w", encoding="utf-8", errors="replace", buffering=1, closefd=False)
    finally:
        os.close(descriptor)


def main(argv=None):
    parser = argparse.ArgumentParser(description="Start single-use RawLab runners from dispatcher job files.")
    parser.add_argument("command", choices=("serve", "receive"))
    parser.add_argument("--config", required=True)
    parser.add_argument("--account", help="serve only as this account; any other login session exits quietly")
    parser.add_argument("--log", help="append stdout and stderr to this regular file (opened after --account)")
    args = parser.parse_args(argv)
    if args.account and os.name != "nt":
        import pwd
        if pwd.getpwuid(os.getuid()).pw_name != args.account:
            # The LaunchAgent is installed for every login session; only the CI account's runs it.
            print(f"not {args.account}; nothing to do in this session", file=sys.stderr)
            return 0
    if args.log:
        try:
            open_log(args.log)
        except OSError as error:
            print(f"cannot open the log: {error}", file=sys.stderr)
            return 2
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
    try:
        Launcher(config).serve()
    except RuntimeError as error:
        print(f"cannot serve: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
