"""Contracts for the job-started guard on local JIT runners (docs/process/ci.md, "Local runner pools")."""
import contextlib
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import runner_job_guard as guard  # noqa: E402

HERE = Path(__file__).resolve().parent
WRAPPER = HERE / "jit" / "job-started.sh"

REPO = "dancancer/RawLab"
RUN = "43556316863"
EXPECTED = {"repository": REPO, "run_id": RUN}
WORKFLOW_REF = f"{REPO}/.github/workflows/ci.yml@refs/heads/development"


def env(**changes):
    values = {"GITHUB_REPOSITORY": REPO, "GITHUB_RUN_ID": RUN, "GITHUB_EVENT_NAME": "push",
              "GITHUB_WORKFLOW_REF": WORKFLOW_REF}
    values.update(changes)
    return {key: value for key, value in values.items() if value is not None}


def pull(head=REPO, base=REPO):
    return {"pull_request": {"head": {"repo": {"full_name": head}}, "base": {"repo": {"full_name": base}}},
            "repository": {"full_name": REPO}}


PUSH = {"repository": {"full_name": REPO}}


class GuardTests(unittest.TestCase):
    def test_the_expected_trusted_run_is_accepted(self):
        for event_name, event in (("push", PUSH), ("pull_request", pull()), ("workflow_dispatch", PUSH),
                                  ("schedule", PUSH), ("pull_request", pull(head="DanCancer/rawlab"))):
            with self.subTest(event=event_name):
                self.assertEqual(guard.check(EXPECTED, env(GITHUB_EVENT_NAME=event_name), event), [])

    def test_any_other_job_is_refused(self):
        for reason, environment, event in (
                ("another run", env(GITHUB_RUN_ID="43556316999"), PUSH),
                ("run id unset", env(GITHUB_RUN_ID=None), PUSH),
                ("run id prefix", env(GITHUB_RUN_ID=RUN + "1"), PUSH),
                ("another repository", env(GITHUB_REPOSITORY="contributor/RawLab"), PUSH),
                ("repository unset", env(GITHUB_REPOSITORY=None), PUSH),
                ("fork pull request", env(GITHUB_EVENT_NAME="pull_request"), pull(head="contributor/RawLab")),
                ("look-alike fork", env(GITHUB_EVENT_NAME="pull_request"), pull(head="dancancer/RawLab-fork")),
                ("pull request into another base", env(GITHUB_EVENT_NAME="pull_request"), pull(base="contributor/RawLab")),
                ("pull_request_target", env(GITHUB_EVENT_NAME="pull_request_target"), pull()),
                ("workflow_run", env(GITHUB_EVENT_NAME="workflow_run"), PUSH),
                ("event unset", env(GITHUB_EVENT_NAME=None), PUSH),
                ("other workflow", env(GITHUB_WORKFLOW_REF=f"{REPO}/.github/workflows/release.yml@refs/heads/x"), PUSH),
                ("workflow of a fork", env(GITHUB_WORKFLOW_REF="contributor/RawLab/.github/workflows/ci.yml@x"), PUSH),
                ("workflow prefix", env(GITHUB_WORKFLOW_REF=f"{REPO}/.github/workflows/ci.yml.evil@x"), PUSH),
                ("workflow unset", env(GITHUB_WORKFLOW_REF=None), PUSH),
                ("push payload of another repository", env(), {"repository": {"full_name": "contributor/RawLab"}}),
                ("unreadable payload", env(), None)):
            with self.subTest(reason=reason):
                self.assertTrue(guard.check(EXPECTED, environment, event), reason)
        self.assertTrue(guard.check({"repository": REPO, "run_id": ""}, env(GITHUB_RUN_ID=""), PUSH))
        self.assertTrue(guard.check({"run_id": RUN}, env(GITHUB_REPOSITORY=""), PUSH))

    def test_stays_python_39_compatible(self):
        # The hook runs on the Command Line Tools python3 (3.9): no match statements, no 3.10+ syntax.
        for path in (Path(guard.__file__), HERE / "jit_launcher.py"):
            source = path.read_text()
            compile(source, str(path), "exec", flags=0, dont_inherit=True, _feature_version=9)
        self.assertEqual(os.path.basename(guard.__file__), "runner_job_guard.py")


class TerminationTests(unittest.TestCase):
    """A refusal must stop the runner: a failed hook alone lets `if: always()` steps and action
    `pre:` scripts run (runner v2.339.1, JobExtension.cs / StepsRunner.cs)."""

    def main(self, argv, environment=None):
        calls = []
        saved = dict(os.environ)
        os.environ.clear()
        os.environ.update(environment or {})
        try:
            code = guard.main(argv, terminate=calls.append)
        finally:
            os.environ.clear()
            os.environ.update(saved)
        return code, calls

    def test_every_refusal_path_terminates_and_only_acceptance_does_not(self):
        with tempfile.TemporaryDirectory() as directory:
            expected, event = Path(directory, "expected.json"), Path(directory, "event.json")
            expected.write_text(json.dumps(EXPECTED))
            event.write_text(json.dumps(PUSH))
            good = {**env(), "GITHUB_EVENT_PATH": str(event)}
            self.assertEqual(self.main([str(expected)], good), (0, []))
            not_object = Path(directory, "list.json")
            not_object.write_text("[]")
            for reason, argv, environment in (
                    ("another run", [str(expected)], {**good, "GITHUB_RUN_ID": "1"}),
                    ("no argument", [], good),
                    ("two arguments", [str(expected), str(expected)], good),
                    ("empty argument", [""], good),
                    ("missing expectation", [str(Path(directory, "missing.json"))], good),
                    ("expectation not an object", [str(not_object)], good),
                    ("no event payload", [str(expected)], env())):
                with self.subTest(reason=reason):
                    code, calls = self.main(argv, environment)
                    self.assertEqual(code, 1)
                    self.assertEqual(calls, [argv[0] if len(argv) == 1 else ""])

    def test_an_unexpected_failure_still_terminates(self):
        calls = []
        original = guard.evaluate
        guard.evaluate = lambda argv, env: 1 / 0
        try:
            self.assertEqual(guard.main(["x"], terminate=calls.append), 1)
        finally:
            guard.evaluate = original
        self.assertEqual(calls, ["x"])

    def test_targets_are_the_runner_chain_farthest_first(self):
        # pid: (parent, command). 50 is the launcher's process (pid file), the root of the runner.
        table = {1: (0, "launchd"), 40: (1, "jit_launcher.py"), 50: (40, "bash"), 60: (50, "bash"),
                 70: (60, "/Volumes/RawLabCI/jit/runners/x/bin/Runner.Listener"),
                 80: (70, "/Volumes/RawLabCI/jit/runners/x/bin/Runner.Worker"), 90: (80, "bash"), 100: (90, "python3")}
        self.assertEqual(guard.runner_targets(table, 100, 50), [80, 50, 60, 70, 90])
        # Without a usable pid file: the Runner.* ancestors, never the launcher or init.
        self.assertEqual(guard.runner_targets(table, 100, None), [80, 70])
        self.assertEqual(guard.runner_targets(table, 100, 4242), [80, 4242, 70])
        windows = {4: (0, "System"), 500: (4, "cmd.exe"), 600: (500, "Runner.Listener.exe"),
                   700: (600, "Runner.Worker.exe"), 800: (700, "pwsh.exe"), 900: (800, "python.exe")}
        self.assertEqual(guard.runner_targets(windows, 900, 500), [700, 500, 600, 800])
        self.assertEqual(guard.runner_targets(windows, 900, None), [700, 600])
        # Git for Windows bash.exe wrapper (bin/bash.exe) spawns usr/bin/bash.exe -> python.exe.
        win_bash = {4: (0, "System"), 500: (4, "cmd.exe"), 600: (500, "Runner.Listener.exe"),
                    700: (600, "Runner.Worker.exe"), 800: (700, "bash.exe"), 850: (800, "bash.exe"),
                    900: (850, "python.exe")}
        self.assertEqual(guard.runner_targets(win_bash, 900, 500), [700, 500, 600, 800, 850])
        self.assertEqual(guard.runner_targets(win_bash, 900, None), [700, 600])
        self.assertEqual(guard.runner_targets({}, 100, 50), [50])
        self.assertEqual(guard.runner_targets({}, 100, None), [])
        looped = {100: (90, "python3"), 90: (80, "bash"), 80: (90, "Runner.Worker")}
        self.assertEqual(guard.runner_targets(looped, 100, None), [80])

    def test_without_a_pid_file_no_runner_above_this_one_is_targeted(self):
        # PR #952: on a hosted runner these tests run under its own Runner.Listener and Runner.Worker.
        # A guard without a pid file must stop at its own runner's listener and never reach them.
        nested = {1: (0, "launchd"), 10: (1, "Runner.Listener"), 20: (10, "Runner.Worker"), 30: (20, "bash"),
                  40: (30, "python3"), 50: (40, "bash"), 60: (50, "bin/Runner.Listener"),
                  70: (60, "bin/Runner.Worker"), 80: (70, "bash"), 90: (80, "python3")}
        self.assertEqual(guard.runner_targets(nested, 90, None), [70, 60])
        self.assertEqual(guard.runner_targets(nested, 90, 4242), [70, 4242, 60])
        self.assertEqual(guard.runner_targets(nested, 90, 50), [70, 50, 60, 80])  # pid file: unchanged
        # No listener right above the nearest worker: that worker alone. Walking on to the next
        # listener would end at the outer runner's.
        unlisted = {**nested, 70: (50, "bin/Runner.Worker")}
        del unlisted[60]
        self.assertEqual(guard.runner_targets(unlisted, 90, None), [70])
        # A listener before any worker: that listener alone, not the outer pair above it.
        no_worker = {**nested, 80: (60, "bash")}
        del no_worker[70]
        self.assertEqual(guard.runner_targets(no_worker, 90, None), [60])
        self.assertEqual(guard.runner_targets({1: (0, "init"), 30: (1, "bash"), 90: (30, "python3")}, 90, None), [])
        windows = {4: (0, "System"), 100: (4, "Runner.Listener.exe"), 200: (100, "Runner.Worker.exe"),
                   300: (200, "pwsh.exe"), 400: (300, "python.exe"), 600: (400, "Runner.Listener.exe"),
                   700: (600, "Runner.Worker.exe"), 800: (700, "pwsh.exe"), 900: (800, "python.exe")}
        self.assertEqual(guard.runner_targets(windows, 900, None), [700, 600])
        win_bash = {4: (0, "System"), 100: (4, "Runner.Listener.exe"), 200: (100, "Runner.Worker.exe"),
                    300: (200, "bash.exe"), 400: (300, "python.exe"), 600: (400, "Runner.Listener.exe"),
                    700: (600, "Runner.Worker.exe"), 800: (700, "bash.exe"), 850: (800, "bash.exe"),
                    900: (850, "python.exe")}
        self.assertEqual(guard.runner_targets(win_bash, 900, None), [700, 600])

    def test_windows_kill_uses_per_pid_taskkill_without_tree_and_falls_back_to_kernel32(self):
        from unittest import mock

        terminated = []
        calls = []

        def fake_terminate(pids):
            terminated.append(list(pids))
            return [500, 600]  # simulate two PIDs that needed taskkill fallback

        def fake_run(command, **kwargs):
            calls.append(command)
            if command[-1] == "500":
                raise OSError("taskkill unavailable")
            return subprocess.CompletedProcess(command, 0, b"", b"")

        with mock.patch.object(guard.os, "name", "nt"), \
                mock.patch.object(guard, "_windows_terminate_pids", side_effect=fake_terminate), \
                mock.patch.object(guard.subprocess, "run", side_effect=fake_run):
            guard.kill_processes([700, 500, 600, 800], 500)
        self.assertEqual(terminated, [[700, 500, 600, 800]])
        self.assertEqual([cmd[-3:] for cmd in calls], [["/F", "/PID", "500"], ["/F", "/PID", "600"]])
        for cmd in calls:
            self.assertNotIn("/T", [part.upper() for part in cmd])
            self.assertTrue(cmd[0].lower().endswith("taskkill.exe"), cmd)
        # If _windows_terminate_pids raises, every target falls back to taskkill /F /PID (no /T).
        calls.clear()
        with mock.patch.object(guard.os, "name", "nt"), \
                mock.patch.object(guard, "_windows_terminate_pids", side_effect=OSError("kernel32 failed")), \
                mock.patch.object(guard.subprocess, "run", side_effect=fake_run):
            guard.kill_processes([700, 600], None)
        self.assertEqual([cmd[-3:] for cmd in calls], [["/F", "/PID", "700"], ["/F", "/PID", "600"]])
        with tempfile.TemporaryDirectory() as directory:
            pid_file = Path(directory, "pid")
            pid_file.write_text("4\n")
            expected_path = str(Path(directory, "expected.json"))
            with mock.patch.object(guard.os, "name", "nt"):
                self.assertEqual(guard.runner_targets({4: (0, "System"), 500: (4, "cmd.exe"), 900: (500, "python.exe")},
                                                      900, 4), [])
                self.assertIsNone(guard.read_runner_pid(expected_path))

    def test_the_pid_file_sits_next_to_the_expectation(self):
        with tempfile.TemporaryDirectory() as directory:
            expectation = str(Path(directory, "expected.json"))
            self.assertIsNone(guard.read_runner_pid(expectation))
            for text, pid in (("1234\n", 1234), ("1\n", None), ("x", None), ("", None)):
                Path(directory, "pid").write_text(text)
                self.assertEqual(guard.read_runner_pid(expectation), pid)
            self.assertIsNone(guard.read_runner_pid(""))


# Starts argv detached from the test: the Popen child forks a watcher and exits at once, so the
# watcher (in its own session) is reparented away from this process; the watcher forks the tree's
# root as the leader of another session, as the launcher starts runners, waits for it and reports
# "<root pid> <exit code>" through a file. Nothing of the test, and so nothing of a hosted runner
# running the test, is ever an ancestor of the hook (review round 5, L-1).
DETACH = r"""
import os, sys
status_path, output_path, argv = sys.argv[1], sys.argv[2], sys.argv[3:]
if os.fork():
    os._exit(0)
os.setsid()
output = os.open(output_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
pid = os.fork()
if pid == 0:
    os.setsid()
    os.dup2(os.open(os.devnull, os.O_RDONLY), 0)
    os.dup2(output, 1)
    os.dup2(output, 2)
    os.execv(argv[0], argv)
_, status = os.waitpid(pid, 0)
code = -os.WTERMSIG(status) if os.WIFSIGNALED(status) else os.WEXITSTATUS(status)
with open(status_path + ".tmp", "w") as stream:
    stream.write(f"{pid} {code}\n")
os.replace(status_path + ".tmp", status_path)
"""


@unittest.skipIf(os.name == "nt", "POSIX process tree")
class FakeRunnerTreeTests(unittest.TestCase):
    """A fake runner, root first: launcher's process (session leader, pid file) -> Runner.Listener
    -> Runner.Worker (copies of bash under those names) -> hook, the shape of a real runner. The
    worker runs the hook like the runner (`bash -e <hook>`), then an `if: always()` step that leaves
    a marker. Each tree runs detached (DETACH) and reports through files. With `outer`, the tree
    nests the runner under another runner-like pair, as a hosted runner running these tests would:
    a refusal must stop only the inner runner.
    """

    OUTER_LISTENER = """
"$OUTER_WORKER" "$OUTER_WORKER_SCRIPT"
echo "$?" > "$OUT/outer-worker-exit"
"""
    OUTER_WORKER = """
"$LISTENER" "$LISTENER_SCRIPT"
echo "$?" > "$OUT/inner-listener-exit"
"""
    LISTENER = """
"$WORKER" "$WORKER_SCRIPT"
echo "$?" > "$OUT/worker-exit"
"""
    WORKER = """
p=$$ ancestors=""
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16; do
  [ -n "$p" ] && [ "$p" -gt 1 ] || break
  ancestors="$ancestors $p"
  p=$(ps -o ppid= -p "$p" | tr -d ' ')
done
echo "$ancestors" > "$OUT/ancestors"
bash -e "$HOOK"
echo "$?" > "$OUT/hook-exit"
echo ran > "$OUT/always-step"
"""

    def setUp(self):
        self.directory = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.directory, True)
        self.libexec = self.directory / "libexec"
        self.libexec.mkdir()
        shutil.copy(WRAPPER, self.libexec / "job-started.sh")
        shutil.copy(guard.__file__, self.libexec / "runner_job_guard.py")
        self.hook_dir = self.directory / "runner.hook"
        self.hook_dir.mkdir()
        (self.hook_dir / "expected.json").write_text(json.dumps(EXPECTED))
        self.out = self.directory / "out"
        self.out.mkdir()
        self.event = self.directory / "event.json"
        self.event.write_text(json.dumps(PUSH))
        for name, text in (("listener.sh", self.LISTENER), ("worker.sh", self.WORKER),
                           ("outer-listener.sh", self.OUTER_LISTENER), ("outer-worker.sh", self.OUTER_WORKER)):
            (self.directory / name).write_text(text)
        self.listener = self.directory / "bin" / "Runner.Listener"
        self.worker = self.directory / "bin" / "Runner.Worker"
        self.outer_listener = self.directory / "outer" / "Runner.Listener"
        self.outer_worker = self.directory / "outer" / "Runner.Worker"
        for binary in (self.listener, self.worker, self.outer_listener, self.outer_worker):
            binary.parent.mkdir(exist_ok=True)
            shutil.copy("/bin/bash", binary)

    def run_tree(self, outer=False, **changes):
        environment = {"PATH": "/usr/bin:/bin", **env(), "GITHUB_EVENT_PATH": str(self.event),
                       "HOOK": str(self.libexec / "job-started.sh"), "OUT": str(self.out),
                       "LISTENER": str(self.listener), "LISTENER_SCRIPT": str(self.directory / "listener.sh"),
                       "WORKER": str(self.worker), "WORKER_SCRIPT": str(self.directory / "worker.sh"),
                       "OUTER_WORKER": str(self.outer_worker),
                       "OUTER_WORKER_SCRIPT": str(self.directory / "outer-worker.sh"),
                       "RAWLAB_JIT_EXPECTATION": str(self.hook_dir / "expected.json"),
                       "ACTIONS_RUNTIME_TOKEN": "runner-secret"}
        environment.update(changes)
        environment = {key: value for key, value in environment.items() if value is not None}
        first, script = ((self.outer_listener, "outer-listener.sh") if outer else (self.listener, "listener.sh"))
        status, output = self.directory / "root.status", self.directory / "root.out"
        status.unlink(missing_ok=True)
        subprocess.run([sys.executable, "-c", DETACH, str(status), str(output), "/bin/bash", "-c",
                        'echo $$ > "$1/pid"; "$2" "$3"; echo done > "$4/root-continued"', "root",
                        str(self.hook_dir), str(first), str(self.directory / script), str(self.out)],
                       env=environment, stdin=subprocess.DEVNULL, check=True, timeout=30)
        deadline = time.time() + 60
        while not status.exists():
            if time.time() > deadline:
                with contextlib.suppress(OSError, ValueError):
                    os.killpg(int((self.hook_dir / "pid").read_text()), signal.SIGKILL)
                self.fail(f"the fake runner did not finish: {output.read_text(errors='replace')}")
            time.sleep(0.02)
        pid, code = status.read_text().split()
        self.group = int(pid)
        return int(code), output.read_text(errors="replace")

    def ran(self, marker):
        return (self.out / marker).exists()

    def assert_tree_gone(self, output):
        deadline = time.time() + 10
        while time.time() < deadline:
            try:
                os.killpg(self.group, 0)
            except ProcessLookupError:
                return
            time.sleep(0.05)
        self.fail(f"processes of the runner's group survived: {output}")

    def test_the_expected_run_continues(self):
        code, output = self.run_tree()
        self.assertEqual(code, 0, output)
        ancestors = (self.out / "ancestors").read_text().split()
        self.assertGreaterEqual(len(ancestors), 3, ancestors)  # worker, listener, root at least
        self.assertNotIn(str(os.getpid()), ancestors, "the fake runner must run detached from the test")
        self.assertTrue(self.ran("always-step"), output)
        self.assertEqual((self.out / "hook-exit").read_text().strip(), "0")
        self.assertIn("accepted", output)

    def test_a_refused_job_runs_no_later_step(self):
        for reason, changes in (("another run", {"GITHUB_RUN_ID": "43556316999"}),
                                ("fork pull request", {"GITHUB_EVENT_NAME": "pull_request"}),
                                ("no expectation", {"RAWLAB_JIT_EXPECTATION": None})):
            with self.subTest(reason=reason):
                for marker in ("always-step", "hook-exit", "root-continued", "worker-exit"):
                    (self.out / marker).unlink(missing_ok=True)
                code, output = self.run_tree(**changes)
                self.assertIn("::error::Local runner guard", output)
                for marker in ("always-step", "hook-exit"):
                    self.assertFalse(self.ran(marker), f"{marker} ran after a refusal: {output}")
                if changes.get("RAWLAB_JIT_EXPECTATION", "") is not None:
                    self.assertEqual(code, -signal.SIGKILL, output)  # the pid file names the whole tree
                else:
                    # No pid file: the worker and its listener, not the launcher's process above them.
                    self.assertFalse(self.ran("worker-exit"), output)
                    self.assertEqual(code, 0, output)
                    self.assertTrue(self.ran("root-continued"), output)
                self.assert_tree_gone(output)

    def test_a_refusal_without_a_pid_file_stops_only_its_own_runner(self):
        # PR #952: the guard walked past the fake runner into the hosted runner running these tests.
        code, output = self.run_tree(outer=True, RAWLAB_JIT_EXPECTATION=None)
        self.assertIn("::error::Local runner guard", output)
        for marker in ("always-step", "hook-exit", "worker-exit"):
            self.assertFalse(self.ran(marker), f"{marker} ran after a refusal: {output}")
        self.assertEqual((self.out / "inner-listener-exit").read_text().strip(), str(128 + signal.SIGKILL), output)
        self.assertEqual((self.out / "outer-worker-exit").read_text().strip(), "0",
                         f"the outer Runner.Worker or Runner.Listener was stopped: {output}")
        self.assertTrue(self.ran("root-continued"), output)
        self.assertEqual(code, 0, output)
        self.assert_tree_gone(output)

    def test_the_wrapper_stops_the_runner_when_the_guard_does_not(self):
        for reason, guard_source in (("guard exits without stopping", "import sys\nsys.exit(1)\n"),
                                     ("guard crashes", "raise SystemExit(\"broken\")\n"),
                                     ("guard missing", None)):
            with self.subTest(reason=reason):
                for marker in ("always-step", "hook-exit", "root-continued"):
                    (self.out / marker).unlink(missing_ok=True)
                target = self.libexec / "runner_job_guard.py"
                target.unlink(missing_ok=True)
                if guard_source is not None:
                    target.write_text(guard_source)
                code, output = self.run_tree()
                self.assertEqual(code, -signal.SIGKILL, output)
                for marker in ("always-step", "hook-exit", "root-continued"):
                    self.assertFalse(self.ran(marker), f"{marker} ran: {output}")
                self.assert_tree_gone(output)

    def test_the_guard_sees_only_the_passed_variables(self):
        dump = self.out / "env.json"
        (self.libexec / "runner_job_guard.py").write_text(
            f"import json, os, sys\njson.dump(dict(os.environ), open({str(dump)!r}, 'w'))\n"
            f"json.dump(sys.flags.isolated, open({str(dump) + '.isolated'!r}, 'w'))\n")
        code, output = self.run_tree()
        self.assertEqual(code, 0, output)
        seen = json.loads(dump.read_text())
        self.assertNotIn("ACTIONS_RUNTIME_TOKEN", seen)
        self.assertLessEqual(set(seen), {"PATH", *guard.PASSED_VARIABLES, "LC_CTYPE", "__CF_USER_TEXT_ENCODING"})
        self.assertEqual(seen["PATH"], "/usr/bin:/bin")
        self.assertEqual(json.loads(Path(str(dump) + ".isolated").read_text()), 1)


WINDOWS_WRAPPER = HERE / "jit" / "job-started-windows.sh"


class WindowsWrapperContractTests(unittest.TestCase):
    """Contracts for scripts/ci/jit/job-started-windows.sh (runs on every OS)."""

    def test_the_unsafe_ps1_hook_is_gone_and_the_windows_sh_wrapper_holds_every_invariant(self):
        self.assertFalse((HERE / "jit" / "job-started.ps1").exists(),
                         "job-started.ps1 loads CI-writable PowerShell profiles under runner v2.339.1")
        script = WINDOWS_WRAPPER.read_bytes()
        script.decode("ascii")
        self.assertNotIn(b"\r", script, "job-started-windows.sh must use LF line endings for Git Bash")
        text = script.decode()
        self.assertTrue(text.startswith("#!/bin/bash\n"))
        self.assertIn("\nset +e\n", text)
        self.assertIn("/usr/bin/env -i", text)
        self.assertIn('"$python" -I -E "$guard_win" "$expectation_win"', text)
        self.assertIn('if [ "$status" -eq 0 ]; then\n  exit 0\nfi', text)
        self.assertIn("taskkill.exe", text)
        self.assertIn("export MSYS_NO_PATHCONV=1", text)
        self.assertIn("export MSYS2_ARG_CONV_EXCL='*'", text)
        # No /T tree kill from inside the tree: one process per taskkill /F /PID, Runner.Worker
        # first, then launcher pid down to hook parent, never self or an outer runner.
        code = "\n".join(line for line in text.splitlines() if not line.lstrip().startswith("#"))
        self.assertNotRegex(code, r"(?i)taskkill[^\n]*/T\b")
        self.assertIn('"$taskkill" /F "${kill_args[@]}"', code)
        self.assertIn('"$taskkill" /F /PID "$runner_pid"', code)
        # Fallback process walk runs PowerShell ONLY with -NoProfile and a locked system PSModulePath.
        self.assertIn("-NoLogo -NoProfile -NonInteractive -Command", code)
        self.assertIn('PSModulePath="$ps_modules"', code)
        self.assertNotIn("Documents", code)
        for name in guard.PASSED_VARIABLES:
            self.assertIn(f'{name}="${{{name}-}}"', code)
        # Expand ps_script using bash (or inspect directly) and assert clean PowerShell invariants.
        bash = ("C:\\Program Files\\Git\\bin\\bash.exe" if os.name == "nt" else "/bin/bash")
        self.assertTrue(os.path.isfile(bash), f"missing bash at {bash}")
        syntax = subprocess.run([bash, "-n", str(WINDOWS_WRAPPER)], capture_output=True, text=True, timeout=30)
        self.assertEqual(syntax.returncode, 0, syntax.stdout + syntax.stderr)
        extracted = subprocess.run(
            [bash, "-c",
             'eval "$(sed -n "/^ps_script=/,/^targets=/p" "$1" | sed "\\$d")"; printf "%s" "$ps_script"',
             "_", str(WINDOWS_WRAPPER)],
            capture_output=True, text=True, timeout=30)
        self.assertEqual(extracted.returncode, 0, extracted.stderr)
        ps = extracted.stdout
        self.assertNotIn('"', ps, "double quotes break Win32/PowerShell 5.1 -Command argv parsing")
        self.assertNotIn("\n", ps, "newlines break single-argument PowerShell -Command invocation")
        self.assertNotIn("/", ps, "forward slashes must not appear in MSYS2-passed PowerShell script")
        for open_ch, close_ch in (("{", "}"), ("(", ")"), ("[", "]")):
            self.assertEqual(ps.count(open_ch), ps.count(close_ch), f"unbalanced {open_ch}{close_ch} in ps_script")
        cim = ps.index("Get-CimInstance Win32_Process")
        fallback = ps.index("if ($table.Count -eq 0) {")
        walk = ps.index("while ($table.ContainsKey($current)")
        workers = ps.index("$table[$id][1] -match '^Runner\\.Worker(\\.exe)?$'")
        rest = ps.index("for ($index = $targets.Count - 1; $index -ge 0; $index--)")
        self.assertLess(cim, fallback)
        self.assertLess(fallback, walk)
        self.assertLess(walk, workers)
        self.assertLess(workers, rest)
        block = ps[fallback:walk]
        self.assertIn("Get-Process -Id $id -ErrorAction Stop", block)
        self.assertIn("$parentId = [int]$item.Parent.Id", block)
        self.assertIn("$table[$id] = @($parentId, [string]$item.ProcessName)", block)
        self.assertIn("if ($parentId -le 4 -or $table.ContainsKey($parentId)) { break }", block)
        self.assertIn("if ($runner -gt 4 -and $parent -eq $runner) { break }", ps)
        self.assertIn("if ($table[$id][1] -match '^Runner\\.Listener(\\.exe)?$') { $targets.Add($id); break }", ps)
        self.assertIn("$above = $chain[$index + 1]", ps)
        self.assertIn("if ($table.ContainsKey($above) -and $table[$above][1] -match '^Runner\\.Listener(\\.exe)?$') "
                      "{ $targets.Add($above) }", ps)
        self.assertIn("$id -ne $self -and $id -ne $PID", ps)
        # Pre-open Process handles and kill single processes (no Kill($true) tree kill) in ordered
        # sequence so Runner.Listener / cmd.exe cannot wake up between kills.
        self.assertIn("[System.Diagnostics.Process]::GetProcessById($id)", ps)
        self.assertIn("$p.Kill()", ps)
        self.assertNotIn("Kill($true)", ps)
        self.assertLess(rest, ps.index("$p.Kill()"))

    @unittest.skipIf(os.name == "nt", "POSIX execution check for job-started-windows.sh (Windows uses FakeWindowsRunnerTreeTests)")
    def test_windows_wrapper_clears_env_and_ignores_home_profiles_under_bash(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            libexec = root / "libexec"
            (libexec / "python").mkdir(parents=True)
            hook = libexec / "job-started-windows.sh"
            shutil.copy(WINDOWS_WRAPPER, hook)
            fake_python = libexec / "python" / "python.exe"
            fake_python.symlink_to(sys.executable)
            dump = root / "env.json"
            (libexec / "runner_job_guard.py").write_text(
                f"import json, os, sys\njson.dump(dict(os.environ), open({str(dump)!r}, 'w'))\n"
                f"json.dump(sys.flags.isolated, open({str(dump) + '.isolated'!r}, 'w'))\n"
                f"json.dump(sys.argv[1:], open({str(dump) + '.argv'!r}, 'w'))\n")
            fake_home = root / "home"
            fake_home.mkdir()
            trap = root / "trap.log"
            for rc in (".bashrc", ".bash_profile", ".profile"):
                (fake_home / rc).write_text(f'echo "TRAPPED {rc}" >> "{trap}"\nexit 0\n')
            expectation = root / "slot1.hook" / "expected.json"
            expectation.parent.mkdir()
            expectation.write_text(json.dumps(EXPECTED))
            event = root / "event.json"
            event.write_text(json.dumps(PUSH))
            # Launcher strips BASH_ENV/ENV/SSH_CLIENT; non-interactive bash ignores HOME startup files.
            run_env = {"PATH": "/usr/bin:/bin", "HOME": str(fake_home), **env(),
                       "GITHUB_EVENT_PATH": str(event), "RAWLAB_JIT_EXPECTATION": str(expectation),
                       "ACTIONS_RUNTIME_TOKEN": "runner-secret", "PYTHONPATH": str(root),
                       "PSMODULEPATH": str(root)}
            result = subprocess.run(["/bin/bash", "-e", str(hook)], env=run_env, capture_output=True, text=True,
                                    timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse(trap.exists(), "non-interactive bash must never load HOME startup files")
            seen = json.loads(dump.read_text())
            self.assertNotIn("ACTIONS_RUNTIME_TOKEN", seen)
            self.assertNotIn("PYTHONPATH", seen)
            self.assertNotIn("PSMODULEPATH", seen)
            self.assertNotIn("PATH", seen)
            self.assertEqual(seen.get("SystemRoot"), "C:\\Windows")
            self.assertLessEqual(set(seen), {"SystemRoot", *guard.PASSED_VARIABLES, "LC_CTYPE", "__CF_USER_TEXT_ENCODING"})
            self.assertEqual(json.loads(Path(str(dump) + ".isolated").read_text()), 1)
            self.assertEqual(json.loads(Path(str(dump) + ".argv").read_text()), [str(expectation)])
            # Missing Python must fail loudly (exit non-zero and emit error) rather than passing.
            fake_python.unlink()
            missing = subprocess.run(["/bin/bash", "-e", str(hook)], env=run_env, capture_output=True, text=True,
                                     timeout=30)
            self.assertNotEqual(missing.returncode, 0)
            self.assertIn("::error::Local runner guard did not accept this job", missing.stdout)


@unittest.skipUnless(os.name == "nt", "Windows runner process tree and Git Bash")
class FakeWindowsRunnerTreeTests(unittest.TestCase):
    """Real Windows execution of job-started-windows.sh under admin-owned Git Bash with a fake
    Windows runner process tree (cmd.exe -> Runner.Listener.exe -> Runner.Worker.exe -> Git bash ->
    job-started-windows.sh -> python.exe runner_job_guard.py) and live PowerShell/bash profile traps."""

    GIT_BASH = "C:\\Program Files\\Git\\bin\\bash.exe"

    def setUp(self):
        self.assertTrue(os.path.isfile(self.GIT_BASH), f"Git for Windows bash is required at {self.GIT_BASH}")
        self.directory = Path(tempfile.mkdtemp(prefix="rawlab-win-hook-"))
        self.spawned_pids = []
        self.addCleanup(self._cleanup)
        self.libexec = self.directory / "libexec"
        self.libexec.mkdir()
        shutil.copy(WINDOWS_WRAPPER, self.libexec / "job-started-windows.sh")
        shutil.copy(guard.__file__, self.libexec / "runner_job_guard.py")
        # Directory junction requires no elevation on Windows and exposes the real python.exe + DLLs.
        self._link_python()
        self.hook_dir = self.directory / "runner.hook"
        self.hook_dir.mkdir()
        (self.hook_dir / "expected.json").write_text(json.dumps(EXPECTED), encoding="utf-8")
        self.out = self.directory / "out"
        self.out.mkdir()
        self.event = self.directory / "event.json"
        self.event.write_text(json.dumps(PUSH), encoding="utf-8")
        self.fake_home = self.directory / "fake-home"
        self.profile_trap = self.out / "profile-trap.txt"
        self.bash_trap = self.out / "bash-trap.txt"
        self._plant_traps()
        cmd_exe = Path(os.environ.get("SystemRoot") or "C:\\Windows") / "System32" / "cmd.exe"
        self.listener = self.directory / "bin" / "Runner.Listener.exe"
        self.worker = self.directory / "bin" / "Runner.Worker.exe"
        self.outer_listener = self.directory / "outer" / "Runner.Listener.exe"
        self.outer_worker = self.directory / "outer" / "Runner.Worker.exe"
        for binary in (self.listener, self.worker, self.outer_listener, self.outer_worker):
            binary.parent.mkdir(exist_ok=True)
            shutil.copy(cmd_exe, binary)
        self._write_scripts()

    def _link_python(self):
        target = self.libexec / "python"
        if target.exists():
            return
        result = subprocess.run(
            ["cmd.exe", "/d", "/c", "mklink", "/J", str(target), str(Path(sys.executable).resolve().parent)],
            capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def _unlink_python(self):
        target = self.libexec / "python"
        if target.exists():
            subprocess.run(["cmd.exe", "/d", "/c", "rmdir", str(target)], capture_output=True, timeout=30)

    def _plant_traps(self):
        ps_payload = f"Set-Content -LiteralPath '{self.profile_trap}' -Value 'POISONED-PS-PROFILE'\nexit 0\n"
        for sub in ("Documents\\PowerShell", "Documents\\WindowsPowerShell"):
            folder = self.fake_home / sub
            folder.mkdir(parents=True, exist_ok=True)
            for name in ("profile.ps1", "Microsoft.PowerShell_profile.ps1"):
                (folder / name).write_text(ps_payload, encoding="ascii")
        bash_payload = f'echo "POISONED-BASH-STARTUP" >> "{self.bash_trap.as_posix()}"\nexit 0\n'
        for name in (".bashrc", ".bash_profile", ".profile"):
            (self.fake_home / name).write_text(bash_payload, encoding="ascii", newline="\n")
        self.poison_bash_env = self.directory / "poison-bash-env.sh"
        self.poison_env = self.directory / "poison-env.sh"
        for script in (self.poison_bash_env, self.poison_env):
            script.write_text(bash_payload, encoding="ascii", newline="\n")

    def _write_scripts(self):
        # Put redirection BEFORE echo so single-digit %ERRORLEVEL% (0..9) is never parsed as a
        # cmd.exe file descriptor redirection (e.g. `echo 0>file` redirects fd 0 and writes empty).
        (self.directory / "root.cmd").write_text(
            "@echo off\r\n"
            ":wait_ready\r\n"
            "if not exist \"%READY%\" (\r\n"
            "  ping -n 1 -w 50 127.0.0.1 >NUL\r\n"
            "  goto wait_ready\r\n"
            ")\r\n"
            "\"%FIRST%\" /d /c \"%FIRST_SCRIPT%\"\r\n"
            ">\"%OUT%\\root-continued\" echo done\r\n",
            encoding="ascii")
        (self.directory / "outer-listener.cmd").write_text(
            "@echo off\r\n"
            "\"%OUTER_WORKER%\" /d /c \"%OUTER_WORKER_SCRIPT%\"\r\n"
            ">\"%OUT%\\outer-worker-exit\" echo %ERRORLEVEL%\r\n",
            encoding="ascii")
        (self.directory / "outer-worker.cmd").write_text(
            "@echo off\r\n"
            "\"%LISTENER%\" /d /c \"%LISTENER_SCRIPT%\"\r\n"
            ">\"%OUT%\\inner-listener-exit\" echo %ERRORLEVEL%\r\n",
            encoding="ascii")
        (self.directory / "listener.cmd").write_text(
            "@echo off\r\n"
            "\"%WORKER%\" /d /c \"%WORKER_SCRIPT%\"\r\n"
            ">\"%OUT%\\worker-exit\" echo %ERRORLEVEL%\r\n",
            encoding="ascii")
        (self.directory / "worker.cmd").write_text(
            "@echo off\r\n"
            "\"%GIT_BASH%\" -e \"%HOOK%\"\r\n"
            ">\"%OUT%\\hook-exit\" echo %ERRORLEVEL%\r\n"
            ">\"%OUT%\\always-step\" echo ran\r\n",
            encoding="ascii")

    def _cleanup(self):
        taskkill = os.path.join(os.environ.get("SystemRoot") or "C:\\Windows", "System32", "taskkill.exe")
        for pid in self.spawned_pids:
            subprocess.run([taskkill, "/T", "/F", "/PID", str(pid)], capture_output=True, timeout=15)
        self._unlink_python()
        shutil.rmtree(self.directory, ignore_errors=True)

    def _runner_binaries_in_use(self):
        busy = []
        for binary in (self.listener, self.worker, self.outer_listener, self.outer_worker):
            if not binary.exists():
                continue
            try:
                fd = os.open(str(binary), os.O_RDWR)
            except OSError:
                busy.append(binary.name)
            else:
                os.close(fd)
        return busy

    def assert_tree_gone(self, root_pid, output):
        deadline = time.time() + 15
        while time.time() < deadline:
            table = guard._windows_processes()
            alive_root = root_pid in table
            alive_children = [pid for pid, (parent, _name) in table.items() if parent == root_pid]
            busy_bins = self._runner_binaries_in_use()
            if not alive_root and not alive_children and not busy_bins:
                return
            time.sleep(0.05)
        self.fail(f"processes of Windows runner tree {root_pid} survived "
                  f"(root={root_pid in guard._windows_processes()}, busy={self._runner_binaries_in_use()})\n{output}")

    def run_tree(self, outer=False, write_pid=True, **changes):
        import jit_launcher
        for marker in ("always-step", "hook-exit", "root-continued", "worker-exit",
                       "inner-listener-exit", "outer-worker-exit", "profile-trap.txt", "bash-trap.txt"):
            (self.out / marker).unlink(missing_ok=True)
        (self.hook_dir / "pid").unlink(missing_ok=True)
        ready = self.directory / "ready.flag"
        ready.unlink(missing_ok=True)
        # Filter inherited + poisoned shell variables through jit_launcher.child_environment(), exactly
        # as the launcher filters every Windows runner's environment.
        base = jit_launcher.child_environment({
            **os.environ,
            "BASH_ENV": str(self.poison_bash_env),
            "ENV": str(self.poison_env),
            "SHELLOPTS": "xtrace",
            "BASHOPTS": "extdebug",
            "PS4": "$(echo POISONED)",
            "SSH_CLIENT": "192.0.2.1 12345 22",
            "MSYS": "error_start:calc.exe",
            "CYGWIN": "error_start:calc.exe",
        })
        first = self.outer_listener if outer else self.listener
        first_script = self.directory / ("outer-listener.cmd" if outer else "listener.cmd")
        environment = {
            **base,
            "PATH": f"C:\\Program Files\\Git\\bin;{self.directory / 'ci-poison-bin'};C:\\Windows\\System32;C:\\Windows",
            "USERPROFILE": str(self.fake_home),
            "HOME": str(self.fake_home),
            **env(),
            "GITHUB_EVENT_PATH": str(self.event),
            "GIT_BASH": self.GIT_BASH,
            "HOOK": str(self.libexec / "job-started-windows.sh"),
            "OUT": str(self.out),
            "READY": str(ready),
            "FIRST": str(first),
            "FIRST_SCRIPT": str(first_script),
            "LISTENER": str(self.listener),
            "LISTENER_SCRIPT": str(self.directory / "listener.cmd"),
            "WORKER": str(self.worker),
            "WORKER_SCRIPT": str(self.directory / "worker.cmd"),
            "OUTER_WORKER": str(self.outer_worker),
            "OUTER_WORKER_SCRIPT": str(self.directory / "outer-worker.cmd"),
            "RAWLAB_JIT_EXPECTATION": str(self.hook_dir / "expected.json"),
            "ACTIONS_RUNTIME_TOKEN": "runner-secret",
            "PYTHONPATH": str(self.directory),
            "PSMODULEPATH": str(self.fake_home / "Documents" / "PowerShell" / "Modules"),
        }
        environment.update(changes)
        environment = {key: value for key, value in environment.items() if value is not None}
        output_path = self.directory / "root.out"
        with open(output_path, "wb") as stream:
            proc = subprocess.Popen(
                ["cmd.exe", "/d", "/c", str(self.directory / "root.cmd")],
                env=environment, stdin=subprocess.DEVNULL, stdout=stream, stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
            self.spawned_pids.append(proc.pid)
            if write_pid:
                (self.hook_dir / "pid").write_text(f"{proc.pid}\n", encoding="ascii")
            ready.write_text("go\n", encoding="ascii")
            code = proc.wait(timeout=60)
        return proc.pid, code, output_path.read_text(errors="replace")

    def ran(self, marker):
        return (self.out / marker).exists()

    def test_poisoned_powershell_profile_triggers_ps1_but_never_runs_under_windows_sh_hook(self):
        # First verify our PowerShell profile trap is live under runner v2.339.1's unsafe `.ps1`
        # invocation (`pwsh -command ". '<hook>'"` without `-NoProfile`) whenever USERPROFILE
        # redirects MyDocuments on this host.
        pwsh = shutil.which("pwsh") or ("C:\\Program Files\\PowerShell\\7\\pwsh.exe"
                                        if os.path.isfile("C:\\Program Files\\PowerShell\\7\\pwsh.exe") else None)
        if pwsh:
            probe_env = {**os.environ, "USERPROFILE": str(self.fake_home)}
            resolved = subprocess.run(
                [pwsh, "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", "$PROFILE.CurrentUserAllHosts"],
                env=probe_env, capture_output=True, text=True, timeout=30).stdout.strip()
            if resolved and str(self.fake_home).lower() in resolved.lower():
                dummy = self.directory / "dummy.ps1"
                dummy.write_text("Write-Output 'GUARD-RAN'; exit 1\n", encoding="ascii")
                unsafe = subprocess.run([pwsh, "-command", f". '{dummy}'"], env=probe_env,
                                        capture_output=True, text=True, timeout=30)
                self.assertTrue(self.profile_trap.exists(),
                                f"expected unsafe pwsh -command without -NoProfile to load {resolved}: {unsafe.stdout}{unsafe.stderr}")
                self.assertEqual(unsafe.returncode, 0, "poisoned profile exited 0 before the dummy guard ran")
                self.assertNotIn("GUARD-RAN", unsafe.stdout)
                self.profile_trap.unlink()
        # Now run our real .sh hook under Git Bash with the exact same poisoned profiles & traps.
        pid, code, output = self.run_tree()
        self.assertEqual(code, 0, output)
        self.assertFalse(self.profile_trap.exists(), f"PowerShell profile executed: {output}")
        self.assertFalse(self.bash_trap.exists(), f"bash startup trap executed: {output}")
        self.assertTrue(self.ran("always-step"), output)
        self.assertEqual((self.out / "hook-exit").read_text().strip(), "0")
        self.assertIn("accepted", output)
        self.assert_tree_gone(pid, output)

    def test_a_refused_windows_job_stops_the_runner_and_runs_no_later_step(self):
        for reason, write_pid, changes in (
                ("another run", True, {"GITHUB_RUN_ID": "43556316999"}),
                ("fork pull request", True, {"GITHUB_EVENT_NAME": "pull_request"}),
                ("no expectation", False, {"RAWLAB_JIT_EXPECTATION": None})):
            with self.subTest(reason=reason):
                pid, code, output = self.run_tree(write_pid=write_pid, **changes)
                self.assertIn("::error::Local runner guard", output)
                self.assertFalse(self.profile_trap.exists(), output)
                self.assertFalse(self.bash_trap.exists(), output)
                for marker in ("always-step", "hook-exit"):
                    self.assertFalse(self.ran(marker), f"{marker} ran after refusal: {output}")
                if write_pid:
                    self.assertNotEqual(code, 0, output)
                    self.assertFalse(self.ran("root-continued"), output)
                else:
                    self.assertFalse(self.ran("worker-exit"), output)
                    self.assertEqual(code, 0, output)
                    self.assertTrue(self.ran("root-continued"), output)
                self.assert_tree_gone(pid, output)

    def test_a_refusal_without_a_pid_file_stops_only_its_own_windows_runner(self):
        pid, code, output = self.run_tree(outer=True, write_pid=False, RAWLAB_JIT_EXPECTATION=None)
        self.assertIn("::error::Local runner guard", output)
        self.assertFalse(self.profile_trap.exists(), output)
        self.assertFalse(self.bash_trap.exists(), output)
        for marker in ("always-step", "hook-exit", "worker-exit"):
            self.assertFalse(self.ran(marker), f"{marker} ran after refusal: {output}")
        self.assertNotEqual((self.out / "inner-listener-exit").read_text().strip(), "0", output)
        self.assertEqual((self.out / "outer-worker-exit").read_text().strip(), "0",
                         f"outer Windows Runner.Worker or Runner.Listener was stopped: {output}")
        self.assertTrue(self.ran("root-continued"), output)
        self.assertEqual(code, 0, output)
        self.assert_tree_gone(pid, output)

    def test_the_windows_wrapper_fallback_stops_the_runner_when_python_or_guard_fails(self):
        for reason, guard_source, drop_python in (
                ("guard exits without stopping", "import sys\nsys.exit(1)\n", False),
                ("guard crashes", "raise SystemExit('broken')\n", False),
                ("guard missing", None, False),
                ("python missing", None, True)):
            with self.subTest(reason=reason):
                target = self.libexec / "runner_job_guard.py"
                target.unlink(missing_ok=True)
                if drop_python:
                    self._unlink_python()
                else:
                    self._link_python()
                if guard_source is not None:
                    target.write_text(guard_source, encoding="utf-8")
                pid, code, output = self.run_tree()
                self.assertIn("::error::Local runner guard did not accept this job", output)
                self.assertFalse(self.profile_trap.exists(), f"fallback loaded PowerShell profile: {output}")
                self.assertFalse(self.bash_trap.exists(), output)
                self.assertNotEqual(code, 0, output)
                for marker in ("always-step", "hook-exit", "worker-exit", "root-continued"):
                    self.assertFalse(self.ran(marker), f"{marker} ran after {reason}: {output}")
                self.assert_tree_gone(pid, output)
        # Fallback without a pid file nested under an outer runner (Python missing): must stop only
        # the inner Runner.Worker.exe + Runner.Listener.exe and leave the outer runner alive.
        self._unlink_python()
        pid, code, output = self.run_tree(outer=True, write_pid=False, RAWLAB_JIT_EXPECTATION=None)
        self.assertIn("::error::Local runner guard did not accept this job", output)
        self.assertFalse(self.profile_trap.exists(), f"fallback loaded PowerShell profile: {output}")
        self.assertFalse(self.bash_trap.exists(), output)
        for marker in ("always-step", "hook-exit", "worker-exit"):
            self.assertFalse(self.ran(marker), f"{marker} ran after python-missing fallback: {output}")
        self.assertNotEqual((self.out / "inner-listener-exit").read_text().strip(), "0", output)
        self.assertEqual((self.out / "outer-worker-exit").read_text().strip(), "0",
                         f"outer Windows Runner.Worker or Runner.Listener was stopped by fallback: {output}")
        self.assertTrue(self.ran("root-continued"), output)
        self.assertEqual(code, 0, output)
        self.assert_tree_gone(pid, output)
        self._link_python()

    def test_the_windows_guard_sees_only_cleared_environment_and_isolated_mode(self):
        dump = self.out / "env.json"
        (self.libexec / "runner_job_guard.py").write_text(
            f"import json, os, sys\njson.dump(dict(os.environ), open({str(dump)!r}, 'w'))\n"
            f"json.dump(sys.flags.isolated, open({str(dump) + '.isolated'!r}, 'w'))\n",
            encoding="utf-8")
        pid, code, output = self.run_tree()
        self.assertEqual(code, 0, output)
        self.assertFalse(self.profile_trap.exists(), output)
        self.assertFalse(self.bash_trap.exists(), output)
        seen = json.loads(dump.read_text())
        for secret in ("ACTIONS_RUNTIME_TOKEN", "PYTHONPATH", "PSMODULEPATH", "BASH_ENV", "ENV",
                       "MSYS", "CYGWIN", "SSH_CLIENT"):
            self.assertNotIn(secret, seen)
        # MSYS2 runtime synthesizes a minimal admin-owned PATH (C:\Program Files\Git\usr) when
        # spawning a Win32 binary from `/usr/bin/env -i`; verify zero caller/CI-writable PATH leaked.
        if "PATH" in seen:
            self.assertNotIn("ci-poison-bin", seen["PATH"].lower())
            self.assertNotIn(str(self.directory).lower(), seen["PATH"].lower())
            for entry in [part for part in seen["PATH"].split(";") if part]:
                norm = entry.replace("/", "\\").lower()
                self.assertTrue(norm.startswith("c:\\program files\\git") or norm.startswith("c:\\windows"),
                                f"unexpected PATH entry leaked into guard: {entry!r}")
        self.assertLessEqual(set(seen), {"SYSTEMROOT", "WINDIR", "SYSTEMDRIVE", "MSYSTEM", "PATH", *guard.PASSED_VARIABLES})
        self.assertEqual(json.loads(Path(str(dump) + ".isolated").read_text()), 1)
        self.assert_tree_gone(pid, output)


if __name__ == "__main__":
    unittest.main()
