"""Job-started guard for RawLab's local JIT runners (docs/process/ci.md, "Local runner pools").

The launcher sets ACTIONS_RUNNER_HOOK_JOB_STARTED (runner .env) to the wrapper installed next to
this file (scripts/ci/jit/job-started.sh, or job-started-windows.sh on Windows) and RAWLAB_JIT_EXPECTATION
to the expectation it wrote for this one runner: repository and run id. The wrapper runs this file
with a cleared environment and a root-owned interpreter.

A failing job-started hook only marks the job failed. The runner (v2.339.1: JobExtension.cs runs
the hook as a pre-step, StepsRunner.cs keeps evaluating later steps) still runs `if: always()`
steps and action `pre:` scripts, whose `pre-if` defaults to always(). So a refusal stops the
runner itself before returning: it kills the processes between this hook and the process tree the
launcher started (its pid file sits next to the expectation), or failing that the nearest
Runner.Worker above this hook and the Runner.Listener that started it, never a runner further up.
Every path that does not accept the job, including
a missing or broken expectation and an unexpected exception, ends in that termination; the
wrapper stops the runner again if this interpreter cannot run or returns without doing so.
Stays compatible with Python 3.9 and the standard library only.
"""
import json
import os
import signal
import subprocess
import sys


TRUSTED_EVENTS = ("push", "pull_request", "workflow_dispatch", "schedule")
WORKFLOW_PATH = ".github/workflows/ci.yml"
# Variables the wrapper passes through; everything else is dropped before this interpreter starts.
PASSED_VARIABLES = ("GITHUB_REPOSITORY", "GITHUB_RUN_ID", "GITHUB_EVENT_NAME", "GITHUB_EVENT_PATH",
                    "GITHUB_WORKFLOW_REF")
WORKER_PROCESSES = frozenset({"runner.worker", "runner.worker.exe"})
LISTENER_PROCESSES = frozenset({"runner.listener", "runner.listener.exe"})
MAX_ANCESTORS = 64


def _fold(value):
    return str(value or "").casefold()


def _full_name(payload, *keys):
    node = payload
    for key in keys:
        node = node.get(key) if isinstance(node, dict) else None
    return node if isinstance(node, str) else ""


def check(expected, env, event):
    """Return the reasons this job must not run here; empty when it is the expected trusted job."""
    repository = _fold(expected.get("repository"))
    errors = []
    if not repository or _fold(env.get("GITHUB_REPOSITORY")) != repository:
        errors.append(f"repository {env.get('GITHUB_REPOSITORY') or 'unset'} is not {expected.get('repository')}")
    run_id = str(expected.get("run_id") or "")
    if not run_id or env.get("GITHUB_RUN_ID") != run_id:
        errors.append(f"run {env.get('GITHUB_RUN_ID') or 'unset'} is not run {run_id or 'unset'} this runner was started for")
    event_name = env.get("GITHUB_EVENT_NAME") or ""
    if event_name not in TRUSTED_EVENTS:
        errors.append(f"event {event_name or 'unset'} is not trusted")
    workflow_ref = env.get("GITHUB_WORKFLOW_REF") or ""
    if not _fold(workflow_ref).startswith(f"{repository}/{WORKFLOW_PATH}@"):
        errors.append(f"workflow {workflow_ref or 'unset'} is not {WORKFLOW_PATH} of this repository")
    if event is None:
        errors.append("the event payload is unreadable")
        return errors
    if event_name == "pull_request":
        for side in ("head", "base"):
            name = _full_name(event, "pull_request", side, "repo", "full_name")
            if _fold(name) != repository:
                errors.append(f"pull request {side} repository {name or 'unset'} is not this repository")
    elif _fold(_full_name(event, "repository", "full_name")) != repository:
        errors.append("the event payload names another repository")
    return errors


def evaluate(argv, env):
    """Return the reasons to refuse this job; a missing or broken expectation is one of them."""
    if len(argv) != 1 or not argv[0]:
        return ["the launcher's expectation file is not set"]
    try:
        with open(argv[0], encoding="utf-8") as stream:
            expected = json.load(stream)
    except (OSError, ValueError) as error:
        return [f"cannot read the launcher's expectation: {error}"]
    if not isinstance(expected, dict):
        return ["the launcher's expectation is not an object"]
    event = None
    path = env.get("GITHUB_EVENT_PATH") or ""
    if path:
        try:
            with open(path, encoding="utf-8") as stream:
                event = json.load(stream)
        except (OSError, ValueError):
            event = None
    return check(expected, env, event if isinstance(event, dict) else None)


def read_runner_pid(expectation):
    """The pid of the process tree the launcher started for this runner, from its pid file."""
    if not expectation:
        return None
    try:
        with open(os.path.join(os.path.dirname(expectation), "pid"), encoding="utf-8") as stream:
            pid = int(stream.read().strip())
    except (OSError, ValueError):
        return None
    min_pid = 4 if os.name == "nt" else 1
    return pid if pid > min_pid else None


def _posix_processes():
    ps = next((path for path in ("/bin/ps", "/usr/bin/ps") if os.access(path, os.X_OK)), None)
    if ps is None:
        return {}
    output = subprocess.run([ps, "-A", "-o", "pid=,ppid=,comm="], capture_output=True, text=True,
                            timeout=20).stdout
    table = {}
    for line in output.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3 and parts[0].isdigit() and parts[1].isdigit():
            table[int(parts[0])] = (int(parts[1]), parts[2].strip())
    return table


def _windows_processes():
    import ctypes
    from ctypes import wintypes

    class Entry(ctypes.Structure):
        _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD),
                    ("th32ProcessID", wintypes.DWORD), ("th32DefaultHeapID", ctypes.c_size_t),
                    ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
                    ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", ctypes.c_long),
                    ("dwFlags", wintypes.DWORD), ("szExeFile", ctypes.c_wchar * 260)]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.Process32FirstW.argtypes = (wintypes.HANDLE, ctypes.POINTER(Entry))
    kernel32.Process32NextW.argtypes = (wintypes.HANDLE, ctypes.POINTER(Entry))
    snapshot = kernel32.CreateToolhelp32Snapshot(0x00000002, 0)  # TH32CS_SNAPPROCESS
    if not snapshot or snapshot == ctypes.c_void_p(-1).value:
        return {}
    table = {}
    try:
        entry = Entry()
        entry.dwSize = ctypes.sizeof(Entry)
        more = kernel32.Process32FirstW(snapshot, ctypes.byref(entry))
        while more:
            table[int(entry.th32ProcessID)] = (int(entry.th32ParentProcessID), entry.szExeFile)
            more = kernel32.Process32NextW(snapshot, ctypes.byref(entry))
    finally:
        kernel32.CloseHandle(snapshot)
    return table


def _name(command):
    return command.replace("\\", "/").rsplit("/", 1)[-1].casefold()


def runner_targets(table, own_pid, runner_pid):
    """Processes to kill, in order: Runner.Worker first, because it is what runs a job's steps,
    then the rest from the launcher's process down.

    With the launcher's process (pid file) among this hook's ancestors, everything from it down to
    this hook's parent is the runner. Without it, the walk ends at the nearest Runner.* ancestor:
    a Runner.Worker together with its parent if that is a Runner.Listener (the listener starts its
    worker directly), or a Runner.Listener alone; plus the recorded pid. Never this process, init,
    anything above the launcher's process, or a runner further up: whatever runs above this
    runner's listener belongs to someone else, such as the hosted runner of a CI job running these
    tests.
    """
    min_pid = 4 if os.name == "nt" else 1
    chain, pid = [], own_pid
    while pid in table and len(chain) < MAX_ANCESTORS:
        parent = table[pid][0]
        if parent <= min_pid or parent == own_pid or parent in chain:
            break
        chain.append(parent)
        if parent == runner_pid:
            break
        pid = parent
    if runner_pid is not None and runner_pid in chain:
        targets = chain
    else:
        targets = []
        for index, pid in enumerate(chain):
            name = _name(table.get(pid, (0, ""))[1])
            if name in LISTENER_PROCESSES:
                targets.append(pid)
                break
            if name in WORKER_PROCESSES:
                targets.append(pid)
                parent = chain[index + 1] if index + 1 < len(chain) else None
                if parent is not None and _name(table.get(parent, (0, ""))[1]) in LISTENER_PROCESSES:
                    targets.append(parent)
                break
        if runner_pid is not None and runner_pid > min_pid:
            targets.append(runner_pid)
    workers = [pid for pid in targets if _name(table.get(pid, (0, ""))[1]) in WORKER_PROCESSES]
    ordered = []
    for pid in workers + list(reversed(targets)):
        if pid not in ordered and pid > min_pid and pid != own_pid:
            ordered.append(pid)
    return ordered


def _windows_terminate_pids(pids):
    """Terminate each PID in exact order via Win32 TerminateProcess after opening all handles
    first, so Runner.Listener / cmd.exe cannot wake up between kills. Returns PIDs that could not
    be terminated directly."""
    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.TerminateProcess.argtypes = (wintypes.HANDLE, wintypes.UINT)
    kernel32.TerminateProcess.restype = wintypes.BOOL
    kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
    kernel32.CloseHandle.restype = wintypes.BOOL
    handles = []
    remaining = []
    for pid in pids:
        handle = kernel32.OpenProcess(0x0001, False, int(pid))  # PROCESS_TERMINATE
        if handle:
            handles.append((pid, handle))
        else:
            remaining.append(pid)
    try:
        for pid, handle in handles:
            if not kernel32.TerminateProcess(handle, 1):
                remaining.append(pid)
    finally:
        for _pid, handle in handles:
            kernel32.CloseHandle(handle)
    return remaining


def kill_processes(targets, runner_pid):
    if os.name == "nt":
        # One process each, no /T: every target is an ancestor of this guard, so a tree kill would
        # include the guard before the list is done. Open all handles first and call
        # TerminateProcess in exact target order (Runner.Worker first) so Runner.Listener / cmd.exe
        # cannot wake up in the ~40 ms window between separate taskkill.exe launches; fall back to
        # taskkill.exe (no /T) for any PID that could not be terminated directly.
        try:
            remaining = _windows_terminate_pids(targets)
        except Exception:
            remaining = list(targets)
        if remaining:
            taskkill = os.path.join(os.environ.get("SystemRoot") or "C:\\Windows", "System32", "taskkill.exe")
            for pid in remaining:
                try:
                    subprocess.run([taskkill, "/F", "/PID", str(pid)], capture_output=True, timeout=30)
                except (OSError, subprocess.SubprocessError):
                    pass
        return
    for pid in targets:
        try:
            os.kill(pid, signal.SIGKILL)
        except OSError:
            pass
    if runner_pid is not None:
        try:
            # The launcher starts each runner as a session leader, so this reaches every process
            # the runner started, this guard included; hence last.
            os.killpg(runner_pid, signal.SIGKILL)
        except OSError:
            pass


def terminate_runner(expectation, table=None, kill=kill_processes):
    runner_pid = read_runner_pid(expectation)
    if table is None:
        try:
            table = _windows_processes() if os.name == "nt" else _posix_processes()
        except Exception:  # without a process table the pid file still names the runner
            table = {}
    targets = runner_targets(table, os.getpid(), runner_pid)
    kill(targets, runner_pid)
    return targets


def _say(message):
    try:
        print(message, flush=True)
    except Exception:  # a closed stdout must not skip the termination
        pass


def main(argv=None, terminate=terminate_runner):
    accepted = False
    expectation = ""
    try:
        argv = sys.argv[1:] if argv is None else list(argv)
        expectation = argv[0] if len(argv) == 1 else ""
        errors = evaluate(argv, os.environ)
        if not errors:
            accepted = True
            _say(f"Local runner guard: run {os.environ.get('GITHUB_RUN_ID')} of "
                 f"{os.environ.get('GITHUB_REPOSITORY')} accepted")
            return 0
        for error in errors:
            _say(f"::error::Local runner guard refused this job: {error}")
    except BaseException as error:  # nothing may skip the termination below
        _say(f"::error::Local runner guard failed: {error!r}")
    finally:
        if not accepted:
            _say("::error::Local runner guard is stopping this runner so that no later step runs.")
            try:
                terminate(expectation)
            except BaseException:
                pass  # the wrapper stops the runner again when this exits non-zero
    return 1


if __name__ == "__main__":
    sys.exit(main())
