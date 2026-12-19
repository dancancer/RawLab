"""Contracts for the pool-host launcher and its job-started hook (docs/process/ci.md, "Local runner pools")."""
import atexit
import base64
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import shutil
import time
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import jit_launcher as launcher  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
REPO = "dancancer/RawLab"
RUN = "43556316863"


def b64(text):
    return base64.b64encode(text.encode()).decode()


def jit_config(runner_name, work_folder, repository=REPO, runner_text=None, **settings):
    """A runner config shaped like generate-jitconfig's encoded_jit_config: base64 JSON whose values
    are the base64 contents of the files the runner writes (.runner, .credentials, ...)."""
    runner = {"AgentId": 7, "AgentName": runner_name, "PoolId": 1, "PoolName": "Default", "Ephemeral": True,
              "ServerUrl": "https://pipelines.actions.githubusercontent.com/abc", "DisableUpdate": False,
              "GitHubUrl": f"https://github.com/{repository}", "WorkFolder": work_folder}
    runner.update(settings)
    files = {".runner": b64(runner_text if runner_text is not None else json.dumps(runner)),
             ".credentials": b64('{"Scheme": "OAuth"}'), ".credentials_rsaparams": b64("{}")}
    return b64(json.dumps(files))
FAKE_RUNNER = """#!/bin/bash
# Fake runner: report what it can see, then wait as long as the test asks. Like the real run.sh, it
# calls dirname and cp by name before the listener reads .env.
here="$(dirname "$0")"
cp -f "$here/run.sh" "$here/run-helper.sh"
{
  [ -n "${ACTIONS_RUNNER_INPUT_JITCONFIG:-}" ] && echo "jit=yes" || echo "jit=no"
  [ -n "${GH_TOKEN:-}${GITHUB_TOKEN:-}${RAWLAB_JIT_TOKEN:-}" ] && echo "token=yes" || echo "token=no"
  echo "path=$PATH"
  # What the listener's LoadAndSetEnv makes the jobs' PATH.
  echo "listener_path=$(sed -n 's/^PATH=//p' .env)"
  echo "shellvars=$(env | grep -E '^(BASH_ENV|SHELLOPTS)=' | tr '\\n' ' ')"
  [ -e .path ] && echo "dotpath=yes" || echo "dotpath=no"
  cat .env
  expectation="$(sed -n 's/^RAWLAB_JIT_EXPECTATION=//p' .env)"
  echo "expectation=$(cat "$expectation")"
  sleep 0.2  # the launcher writes the pid file right after starting this process
  [ "$(cat "${expectation%/*}/pid")" = "$$" ] && echo "pid=root" || echo "pid=other"
  [ -e previous-run ] && echo "previous=$(cat previous-run)" || echo "previous=none"
} > "$REPORT_DIR/$(basename "$PWD").report"
echo "$(basename "$PWD")" > previous-run
if [ -n "${FAKE_STRAY:-}" ]; then
  # Something that outlives the runner in its own session, running from the runner directory.
  "$FAKE_PYTHON" -c 'import os, time; os.setsid(); time.sleep(60)' "$PWD/bin/Runner.Worker" &
  echo $! >> "$REPORT_DIR/stray.pids"
  # And a job leftover in the runner's own process group, with nothing of the directory in its name.
  /bin/sleep 61 &
  echo $! >> "$REPORT_DIR/stray.pids"
fi
sleep "${FAKE_SLEEP:-0}"
"""


SHELL_LINKS = {"bash": "/bin/bash", "tar": "/usr/bin/tar"}
_shell_folders = {}


def shell_folder(tools=("bash", "tar")):
    """A copy of the installed shell folder: links to the system bash and tar in a folder this
    account cannot write. It lives outside the tests' temporary folders, which Python 3.9 cannot
    remove when they hold a read-only folder, and goes at exit."""
    tools = tuple(tools)
    if tools not in _shell_folders:
        folder = Path(tempfile.mkdtemp(prefix="rawlab-shell-"))
        for tool in tools:
            (folder / tool).symlink_to(SHELL_LINKS[tool])
        folder.chmod(0o555)

        def remove(folder=folder):
            folder.chmod(0o755)
            shutil.rmtree(folder, ignore_errors=True)

        atexit.register(remove)
        _shell_folders[tools] = folder
    return _shell_folders[tools]


def name(slot=1, suffix="abcdef", run_id=RUN, host="mini"):
    return f"rawlab-jit-apple-{host}-s{slot}-{run_id}-{suffix}"


class Host:
    """A temporary Apple pool host: spool, runner archive and launcher configuration.

    Without `shell_directory` it uses shell_folder(), which the launcher checks as if another
    account owned it (`uid`), as root owns the installed one."""

    def __init__(self, directory, archive_members=None, shell_directory=None, uid=None, **overrides):
        self.root = Path(directory)
        if shell_directory is None and os.name != "nt":
            shell_directory, uid = str(shell_folder()), os.getuid() + 1
        self.shell = Path(shell_directory or "/bin")
        self.spool = self.root / "spool"
        self.spool.mkdir()
        self.reports = self.root / "reports"
        self.reports.mkdir()
        archive = self.root / "runner.tar.gz"
        with tarfile.open(archive, "w:gz") as stream:
            for member_name, text, mode in archive_members or [("run.sh", FAKE_RUNNER, 0o755)]:
                data = text.encode()
                info = tarfile.TarInfo(member_name)
                info.size, info.mode = len(data), mode
                stream.addfile(info, io.BytesIO(data))
        import hashlib
        raw = {"repository": REPO, "pool": "apple", "host": "mini", "slots": 2, "spool": str(self.spool),
               "runners_root": str(self.root / "runners"), "work_root": str(self.root / "work"),
               "runner_archive": str(archive),
               "runner_archive_sha256": hashlib.sha256(archive.read_bytes()).hexdigest(),
               "runner_env": {"TMPDIR": str(self.root / "tmp" / "slot{slot}"), "RAWLAB_CI_JOBS": "6"},
               "runner_path": [str(self.root / "tools" / "slot{slot}"), "/usr/bin", "/bin"],
               "slot_dirs": [str(self.root / "tmp" / "slot{slot}")],
               "max_age": 600, "job_timeout": 3600}
        raw.update(overrides)
        path = self.root / "launcher.json"
        path.write_text(json.dumps(raw))
        self.config = launcher.load_config(str(path))
        self.logs = []
        self.now = [time.time()]
        self.hook_wrapper = str(self.root / "libexec" / "job-started.sh")
        self.launcher = launcher.Launcher(
            self.config, clock=lambda: self.now[0], log=self.logs.append,
            environ={"PATH": "/bin:/usr/bin:/launcher-only", "REPORT_DIR": str(self.reports), "GH_TOKEN": "leak",
                     "RAWLAB_JIT_TOKEN": "leak", "FAKE_SLEEP": "0", "BASH_ENV": "/tmp/x", "SHELLOPTS": "xtrace",
                     "DYLD_INSERT_LIBRARIES": "/tmp/x.dylib"},
            hook_wrapper=self.hook_wrapper, shell_directory=shell_directory, uid=uid)

    def document(self, slot=1, **changes):
        runner = changes.pop("runner_name", name(slot))
        document = {"version": 1, "repository": REPO, "pool": "apple", "host": "mini", "run_id": RUN,
                    "label": f"rawlab-apple-{RUN}", "runner_name": runner, "slot": slot,
                    "work_folder": str(self.root / "work" / f"slot{slot}"), "created_at": 1}
        document.update(changes)
        document.setdefault("encoded_jit_config", jit_config(document["runner_name"], document["work_folder"]))
        return document

    def drop(self, document, age=0):
        path = self.spool / f"{document['runner_name']}.job"
        path.write_text(json.dumps(document))
        if age:
            os.utime(path, (time.time() - age, time.time() - age))
        return path

    def wait(self, slot=1, timeout=20):
        record = self.launcher.running[slot]
        deadline = time.time() + timeout
        while record["process"].poll() is None and time.time() < deadline:
            time.sleep(0.05)
        self.launcher.step()

    def files_containing(self, text):
        hits = []
        for path in self.root.rglob("*"):
            if path.is_file() and not path.is_symlink() and text in path.read_text(errors="ignore"):
                hits.append(path)
        return hits


class DocumentTests(unittest.TestCase):
    def test_only_documents_for_this_host_and_its_slots_pass(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            self.assertEqual(launcher.validate_document(host.document(), host.config), [])
            other_run = "43556316999"
            for reason, document in (
                    ("other repository", host.document(repository="contributor/RawLab")),
                    ("other pool", host.document(pool="windows")),
                    ("other host", host.document(host="vm2")),
                    ("label of another run", host.document(label=f"rawlab-apple-{other_run}")),
                    ("generic label", host.document(label="self-hosted")),
                    ("pool label without run", host.document(label="rawlab-apple")),
                    ("slot outside the host", host.document(slot=3, runner_name=name(3),
                                                            work_folder=str(host.root / "work" / "slot3"))),
                    ("bool slot", host.document(slot=True)),
                    ("name for another slot", host.document(runner_name=name(2))),
                    ("name for another run", host.document(runner_name=name(run_id=other_run))),
                    ("name for another host", host.document(runner_name=name(host="vm2"))),
                    ("other slot's folder", host.document(work_folder=str(host.root / "work" / "slot2"))),
                    ("folder outside the work root", host.document(work_folder="/tmp/slot1")),
                    ("config that is not base64", host.document(encoded_jit_config="$(rm -rf /)")),
                    ("empty config", host.document(encoded_jit_config="")),
                    ("unknown version", host.document(version=2)),
                    ("extra field", {**host.document(), "token": "x"}),
                    ("missing field", {key: value for key, value in host.document().items() if key != "created_at"}),
                    ("not an object", [])):
                with self.subTest(reason=reason):
                    self.assertTrue(launcher.validate_document(document, host.config), reason)

    def test_the_runner_config_itself_must_be_this_documents_runner(self):
        # Review T-8: the document's fields are only the dispatcher's word; the config decides which
        # repository the runner joins, its name and its work folder.
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            runner, folder = name(), str(host.root / "work" / "slot1")
            self.assertEqual(launcher.validate_document(host.document(), host.config), [])
            for reason, value in (
                    ("repository in another case", jit_config(runner, folder, repository="DanCancer/rawlab")),
                    ("trailing slash", jit_config(runner, folder, GitHubUrl=f"https://github.com/{REPO}/")),
                    ("lower-case names", jit_config(runner, folder, runner_text=json.dumps(
                        {"agentName": runner, "gitHubUrl": f"https://github.com/{REPO}", "workFolder": folder}))),
                    ("byte order mark", jit_config(runner, folder, runner_text="\ufeff" + json.dumps(
                        {"AgentName": runner, "GitHubUrl": f"https://github.com/{REPO}", "WorkFolder": folder})))):
                with self.subTest(accepted=reason):
                    self.assertEqual(launcher.validate_document(host.document(encoded_jit_config=value), host.config),
                                     [])
            for reason, value in (
                    ("another repository", jit_config(runner, folder, repository="contributor/RawLab")),
                    ("another host", jit_config(runner, folder, GitHubUrl=f"https://ghe.example.test/{REPO}")),
                    ("another runner name", jit_config(name(suffix="123456"), folder)),
                    ("another slot's folder", jit_config(runner, str(host.root / "work" / "slot2"))),
                    ("default work folder", jit_config(runner, "_work")),
                    ("no runner settings", b64(json.dumps({".credentials": b64("{}")}))),
                    ("a file outside the runner directory",
                     b64(json.dumps({".runner": json.loads(base64.b64decode(jit_config(runner, folder)))[".runner"],
                                     "../.env": b64("ACTIONS_RUNNER_HOOK_JOB_STARTED=")}))),
                    ("names differing only in case", jit_config(runner, folder, runner_text=(
                        '{"agentname": "other", "AgentName": "%s", "GitHubUrl": "https://github.com/%s", '
                        '"WorkFolder": "%s"}' % (runner, REPO, folder)))),
                    # Review round 3: casefold() maps the Kelvin sign onto k and the long s onto s;
                    # .NET's OrdinalIgnoreCase does not, so the runner would ignore this key and use _work.
                    ("Kelvin sign in a lone WorkFolder key", jit_config(runner, folder, runner_text=(
                        '{"AgentName": "%s", "GitHubUrl": "https://github.com/%s", "Wor\u212aFolder": "%s"}'
                        % (runner, REPO, folder)))),
                    ("long s in the URL", jit_config(runner, folder, GitHubUrl=f"http\u017f://github.com/{REPO}")),
                    ("not JSON inside", b64(json.dumps({".runner": b64("not json")}))),
                    ("not base64 JSON", b64("fake-jit-config-for-tests"))):
                with self.subTest(refused=reason):
                    self.assertTrue(launcher.validate_document(host.document(encoded_jit_config=value), host.config))
                    self.assertIsNotNone(launcher.receive(host.config, io.BytesIO(json.dumps(
                        host.document(encoded_jit_config=value)).encode())))
            self.assertEqual(list(host.spool.iterdir()), [])

    def test_example_configurations_validate(self):
        for pool in ("apple", "windows", "linux"):
            with self.subTest(pool=pool):
                config = launcher.load_config(str(ROOT / f"scripts/ci/jit/launcher-{pool}.example.json"))
                self.assertEqual(config["pool"], pool)
        # Review M1: on a local runner, setup-python is skipped and runner_path becomes the runner's
        # PATH, so the Windows runner path brings Python 3.12 (with pip's Scripts) and rustup itself.
        windows = launcher.load_config(str(ROOT / "scripts/ci/jit/launcher-windows.example.json"))
        path = [entry.lower() for entry in windows["runner_path"]]
        for entry in ("c:\\rawlabci\\python312", "c:\\rawlabci\\python312\\scripts",
                      windows["runner_env"]["CARGO_HOME"].lower() + "\\bin",
                      "c:\\program files\\dotnet", "c:\\windows\\system32"):
            self.assertIn(entry, path)
        self.assertEqual(windows["runner_env"]["RAWLAB_CI_ROOT"], "C:\\RawLabCI\\slot{slot}")

    def test_runner_env_can_carry_no_token_hook_or_runner_input(self):
        with tempfile.TemporaryDirectory() as directory:
            for key in ("GITHUB_TOKEN", "GH_TOKEN", "RAWLAB_JIT_TOKEN", "ACTIONS_RUNNER_HOOK_JOB_STARTED",
                        "ACTIONS_RUNNER_INPUT_JITCONFIG", "NPM_TOKEN", "AWS_SECRET_ACCESS_KEY", "RUNNER_TEMP",
                        "my_password", "1BAD", "PATH", "Path", "PATHEXT", "BASH_ENV", "ENV", "SHELLOPTS",
                        "BASHOPTS", "PS4", "IFS", "DYLD_INSERT_LIBRARIES", "LD_PRELOAD"):
                with self.subTest(key=key), self.assertRaisesRegex(ValueError, "runner_env"):
                    Host(directory if key == "GITHUB_TOKEN" else tempfile.mkdtemp(dir=directory),
                         runner_env={key: "x"})
            self.assertEqual(launcher.child_environment({"PATH": "/bin", "GH_TOKEN": "a", "RAWLAB_JIT_TOKEN": "b",
                                                         "ACTIONS_RUNNER_HOOK_JOB_STARTED": "c", "HOME": "/h",
                                                         "BASH_ENV": "/x", "ENV": "/x", "SHELLOPTS": "xtrace",
                                                         "BASHOPTS": "x", "BASH_FUNC_echo%%": "() { :; }",
                                                         "DYLD_LIBRARY_PATH": "/x", "LD_PRELOAD": "/x"}),
                             {"HOME": "/h"})
            # A config built without load_config cannot put them into the runner's .env either.
            host = Host(tempfile.mkdtemp(dir=directory))
            for key in ("BASH_ENV", "SHELLOPTS", "DYLD_INSERT_LIBRARIES", "PATH"):
                with self.subTest(env_file=key), self.assertRaisesRegex(ValueError, key):
                    launcher.runner_files({**host.config, "runner_env": {key: "/x"}}, host.document(),
                                          host.hook_wrapper, "/x/expected.json", "/bin")
            # The launcher's PATH line is the only one, and no value can add a line (the listener
            # also splits at a bare carriage return).
            text = launcher.runner_files(host.config, host.document(), host.hook_wrapper, "/x/expected.json",
                                         "/shell:/usr/bin")[".env"]
            self.assertEqual([line for line in text.splitlines() if line.upper().startswith("PATH=")],
                             ["PATH=/shell:/usr/bin"])
            for path in ("/shell\rACTIONS_RUNNER_HOOK_JOB_STARTED=", "/shell\nX=1"):
                with self.subTest(path=path), self.assertRaisesRegex(ValueError, "spans lines"):
                    launcher.runner_files(host.config, host.document(), host.hook_wrapper, "/x/expected.json", path)
            with self.assertRaisesRegex(ValueError, "runner_path"):
                Host(tempfile.mkdtemp(dir=directory), runner_path=["/usr/bin\rACTIONS_RUNNER_HOOK_JOB_STARTED="])

    def test_the_runner_path_is_runner_path_or_the_launchers_own(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            self.assertEqual(launcher.runner_path(host.config, host.document(slot=2), "/launcher"),
                             f"{host.root / 'tools' / 'slot2'}:/usr/bin:/bin")
            self.assertEqual(launcher.runner_path({**host.config, "runner_path": []}, host.document(), "/launcher"),
                             "/launcher")
        windows = launcher.load_config(str(ROOT / "scripts/ci/jit/launcher-windows.example.json"))
        document = {"slot": 1, "work_folder": "C:\\RawLabCI\\work\\slot1"}
        self.assertTrue(launcher.runner_path(windows, document, "").startswith("C:\\RawLabCI\\python312;"))

    def test_paths_with_quotes_are_refused(self):
        with tempfile.TemporaryDirectory() as directory, self.assertRaisesRegex(ValueError, "quotes"):
            Host(directory, runners_root=f"{directory}/runners' -c 'x")

    def test_the_hook_is_not_configurable(self):
        # A config the CI account can edit must not be able to point the hook somewhere else.
        for key in ("hook_python", "guard_script"):
            with tempfile.TemporaryDirectory() as directory, self.subTest(key=key):
                with self.assertRaisesRegex(ValueError, "no longer configurable"):
                    Host(directory, **{key: "/usr/bin/true"})
        self.assertEqual(launcher.installed_hook(False, here="/usr/local/libexec/rawlab-jit"),
                         "/usr/local/libexec/rawlab-jit/job-started.sh")
        self.assertEqual(launcher.installed_hook(True, here="C:\\RawLabJIT"),
                         "C:\\RawLabJIT\\job-started-windows.sh")
        self.assertEqual(launcher.Launcher({"pool": "apple"}).hook_wrapper,
                         str(Path(launcher.__file__).resolve().parent / "job-started.sh"))


class LauncherTests(unittest.TestCase):
    def test_a_job_file_starts_one_runner_and_leaves_no_config_on_disk(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            host.launcher.environ["FAKE_SLEEP"] = "1"
            document = host.document()
            job_file = host.drop(document)
            host.launcher.step()
            self.assertFalse(job_file.exists(), "the job file is deleted as soon as it is read")
            self.assertIn(1, host.launcher.running)
            self.assertEqual(host.files_containing(document["encoded_jit_config"]), [])
            host.wait()
            report = (host.reports / "slot1.report").read_text()
            self.assertIn("jit=yes", report)
            self.assertIn("token=no", report)
            self.assertIn(f"TMPDIR={host.root / 'tmp' / 'slot1'}", report)
            # Review M-1: run.sh and the listener never read a .path file. Review L-1 (round 3): run.sh
            # starts with the hook shell folder and system folders only; the jobs' PATH is the one
            # PATH line of .env, which the listener loads.
            self.assertIn(f"path={host.shell}:/usr/bin:/bin:/usr/sbin:/sbin\n", report)
            self.assertIn(f"listener_path={host.shell}:{host.root / 'tools' / 'slot1'}:/usr/bin:/bin\n", report)
            env_file = report.split("shellvars=", 1)[1]
            self.assertEqual([line for line in env_file.splitlines() if line.startswith("PATH=")],
                             [f"PATH={host.shell}:{host.root / 'tools' / 'slot1'}:/usr/bin:/bin"])
            self.assertIn("dotpath=no", report)
            self.assertIn("shellvars=\n", report)
            self.assertIn(f"ACTIONS_RUNNER_HOOK_JOB_STARTED={host.hook_wrapper}\n", report)
            expectation = host.root / "runners" / "slot1.hook" / "expected.json"
            self.assertIn(f"RAWLAB_JIT_EXPECTATION={expectation}\n", report)
            expected = json.loads(report.split("expectation=", 1)[1].splitlines()[0])
            self.assertEqual((expected["repository"], expected["run_id"]), (REPO, RUN))
            self.assertIn("pid=root", report)  # the guard finds the runner's process tree through it
            self.assertNotIn(1, host.launcher.running)
            self.assertEqual(sorted(path.name for path in (host.root / "runners").iterdir()), ["logs"])
            self.assertTrue((host.root / "work" / "slot1").is_dir(), "the slot's work folder persists")

    def test_refused_and_stale_files_are_deleted_without_starting_anything(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            refused = host.drop(host.document(repository="contributor/RawLab"))
            stale = host.drop(host.document(slot=2, runner_name=name(2), work_folder=str(host.root / "work" / "slot2")),
                              age=3600)
            ignored = host.spool / "notes.txt"
            ignored.write_text("x")
            host.launcher.step()
            self.assertFalse(refused.exists() or stale.exists())
            self.assertTrue(ignored.exists())
            self.assertEqual(host.launcher.running, {})
            self.assertTrue(any("refused" in line for line in host.logs), host.logs)
            self.assertTrue(any("older than" in line for line in host.logs), host.logs)

    def test_a_slot_runs_one_runner_at_a_time(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            host.launcher.environ["FAKE_SLEEP"] = "1"
            host.drop(host.document())
            host.drop(host.document(runner_name=name(suffix="123456")))
            host.launcher.step()
            first = host.launcher.running[1]["name"]
            self.assertEqual(len(host.launcher.held[1]), 1)
            host.launcher.step()  # the first runner is still running: the second keeps waiting
            self.assertEqual((host.launcher.running[1]["name"], len(host.launcher.held[1])), (first, 1))
            host.wait()
            host.launcher.step()
            self.assertNotEqual(host.launcher.running[1]["name"], first)
            host.wait()

    def test_the_backstop_stops_a_runner_that_outlives_its_job(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory, job_timeout=60)
            host.launcher.environ["FAKE_SLEEP"] = "30"
            host.drop(host.document())
            host.launcher.step()
            process = host.launcher.running[1]["process"]
            host.now[0] += 61
            host.launcher.step()
            self.assertTrue(any("backstop" in line for line in host.logs), host.logs)
            process.wait(timeout=10)
            host.launcher.step()
            self.assertEqual(host.launcher.running, {})

    def test_an_archive_that_fails_its_pin_or_escapes_starts_nothing(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            host.launcher.config = {**host.config, "runner_archive_sha256": "0" * 64}
            host.drop(host.document())
            host.launcher.step()
            self.assertEqual(host.launcher.running, {})
            self.assertTrue(any("SHA-256" in line for line in host.logs), host.logs)
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory, archive_members=[("run.sh", FAKE_RUNNER, 0o755), ("../escaped", "x", 0o644)])
            host.drop(host.document())
            host.launcher.step()
            self.assertEqual(host.launcher.running, {})
            self.assertFalse((host.root / "runners" / "escaped").exists())
            self.assertFalse(Path(host.config["runners_root"], "slot1").exists())

    def test_a_restarted_launcher_adopts_running_runners_and_clears_the_rest(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            host.launcher.environ["FAKE_SLEEP"] = "2"
            host.drop(host.document())
            host.launcher.step()
            process = host.launcher.running[1]["process"]
            # Leftovers of slot 2 in both layouts: named after the registration (before stable slot
            # folders) and the slot folder itself.
            stale = [Path(host.config["runners_root"], name(2, "fedcba")), Path(host.config["runners_root"], "slot2"),
                     Path(host.config["runners_root"], "slot2.hook")]
            for path in stale:
                path.mkdir()
            restarted = launcher.Launcher(host.config, log=host.logs.append)
            restarted.adopt_leftovers()
            self.assertEqual(set(restarted.running), {1})
            self.assertEqual(restarted.running[1]["dir"], str(Path(host.config["runners_root"], "slot1")))
            self.assertEqual([path for path in stale if path.exists()], [])
            process.wait(timeout=10)
            restarted.reap()
            self.assertEqual(restarted.running, {})


NO_POSIX_PERMISSIONS = os.name == "nt" or os.geteuid() == 0


class LocalCacheTests(unittest.TestCase):
    """Go-live: local macOS and iOS jobs keep SwiftPM builds in a persistent cache folder per slot
    (RAWLAB_LOCAL_CACHE) instead of the GitHub cache service."""

    def cache_host(self, directory, **overrides):
        cache = str(Path(directory, "cache", "slot{slot}"))
        settings = {"runner_env": {"TMPDIR": str(Path(directory, "tmp", "slot{slot}")), "RAWLAB_LOCAL_CACHE": cache},
                    "slot_dirs": [str(Path(directory, "tmp", "slot{slot}")), cache]}
        settings.update(overrides)
        return Host(directory, **settings)

    def test_each_slot_gets_its_own_cache_folder_that_outlives_its_runners(self):
        with tempfile.TemporaryDirectory() as directory:
            host = self.cache_host(directory)
            for run in range(2):
                for slot in (1, 2):
                    host.drop(host.document(slot=slot, runner_name=name(slot, suffix=f"abcde{run}")))
                host.launcher.step()
                self.assertEqual(sorted(host.launcher.running), [1, 2], host.logs)
                for record in list(host.launcher.running.values()):
                    record["process"].wait(timeout=20)
                host.launcher.step()
                self.assertEqual(host.launcher.running, {})
                for slot in (1, 2):
                    folder = Path(directory, "cache", f"slot{slot}")
                    self.assertIn(f"RAWLAB_LOCAL_CACHE={folder}\n", (host.reports / f"slot{slot}.report").read_text())
                    if run == 0:
                        (folder / "kept").write_text(str(slot))
                    else:
                        self.assertEqual((folder / "kept").read_text(), str(slot), "the cache outlives the runner")

    def test_the_cache_folder_must_be_per_slot_and_created_by_the_launcher(self):
        with tempfile.TemporaryDirectory() as directory:
            shared = str(Path(directory, "cache"))
            for case, overrides in (
                    ("shared by both slots", {"runner_env": {"RAWLAB_LOCAL_CACHE": shared}, "slot_dirs": [shared]}),
                    ("not in slot_dirs", {"slot_dirs": []}),
                    ("relative", {"runner_env": {"RAWLAB_LOCAL_CACHE": "cache/slot{slot}"},
                                  "slot_dirs": ["cache/slot{slot}"]})):
                with self.subTest(case=case), self.assertRaisesRegex(ValueError, "RAWLAB_LOCAL_CACHE"):
                    self.cache_host(tempfile.mkdtemp(dir=directory), **overrides)
        config = launcher.load_config(str(ROOT / "scripts/ci/jit/launcher-apple.example.json"))
        self.assertEqual(config["runner_env"]["RAWLAB_LOCAL_CACHE"], "/Volumes/RawLabCI/cache/slot{slot}")
        self.assertIn("/Volumes/RawLabCI/cache/slot{slot}", config["slot_dirs"])

    @unittest.skipIf(os.name == "nt", "POSIX links")
    def test_a_slot_folder_that_is_a_symbolic_link_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            host = self.cache_host(directory)
            elsewhere = Path(directory, "elsewhere")
            elsewhere.mkdir()
            Path(directory, "cache").mkdir()
            Path(directory, "cache", "slot1").symlink_to(elsewhere)
            host.drop(host.document())
            host.launcher.step()
            self.assertEqual(host.launcher.running, {})
            self.assertTrue(any("could not start" in line and "symbolic link" in line for line in host.logs), host.logs)
            self.assertEqual(list(elsewhere.iterdir()), [])


class SlotDirectoryTests(unittest.TestCase):
    """Go-live: macOS asks once per executable path whether Runner.Listener may use a removable
    volume (TCC), so each slot keeps one runner directory; every runner still starts from a fresh
    copy, and nothing the previous runner of the slot left running from it survives."""

    def stray_pids(self, host):
        path = host.reports / "stray.pids"
        return [int(line) for line in path.read_text().split()] if path.exists() else []

    def assert_gone(self, pid):
        deadline = time.time() + 10
        while time.time() < deadline:
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                return
            time.sleep(0.05)
        self.fail(f"process {pid} still runs from a replaced runner directory")

    @unittest.skipIf(os.name == "nt", "POSIX processes")
    def test_a_slot_keeps_its_runner_directory_and_nothing_of_the_previous_runner_survives(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            host.launcher.environ.update(FAKE_STRAY="1", FAKE_PYTHON=sys.executable)
            folders = []
            for suffix in ("abcdef", "123456"):
                host.drop(host.document(runner_name=name(suffix=suffix)))
                host.launcher.step()
                folders.append(host.launcher.running[1]["dir"])
                host.wait()
                self.assertNotIn(1, host.launcher.running)
                report = (host.reports / "slot1.report").read_text()
                self.assertIn("previous=none\n", report)  # a fresh copy, nothing of the previous runner
                self.assertIn(f"RAWLAB_JIT_EXPECTATION={host.root / 'runners' / 'slot1.hook' / 'expected.json'}\n",
                              report)
                for pid in self.stray_pids(host):
                    self.assert_gone(pid)
            self.assertEqual(folders, [str(host.root / "runners" / "slot1")] * 2)
            # Each run keeps its own log, named after its registration.
            self.assertEqual(sorted(path.name for path in (host.root / "runners" / "logs").iterdir()),
                             sorted(f"{name(suffix=suffix)}.log" for suffix in ("abcdef", "123456")))
            self.assertEqual(sorted(path.name for path in (host.root / "runners").iterdir()), ["logs"])
            # Another slot has its own directory.
            host.launcher.environ.pop("FAKE_STRAY")
            host.drop(host.document(slot=2, runner_name=name(2), work_folder=str(host.root / "work" / "slot2")))
            host.launcher.step()
            self.assertEqual(host.launcher.running[2]["dir"], str(host.root / "runners" / "slot2"))
            host.wait(slot=2)

    @unittest.skipIf(os.name == "nt", "POSIX processes")
    def test_whatever_still_runs_from_a_slot_directory_is_stopped_before_it_is_replaced(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            slot_dir = host.root / "runners" / "slot1"
            (slot_dir / "bin").mkdir(parents=True)
            (slot_dir / "previous-run").write_text("left behind")
            # A launcher restart in between: nothing in memory knows about this process.
            stray = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)",
                                      str(slot_dir / "bin" / "Runner.Listener")], start_new_session=True)
            neighbour = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)",
                                          str(host.root / "runners" / "slot10" / "bin" / "Runner.Listener")],
                                         start_new_session=True)
            try:
                host.drop(host.document())
                host.launcher.step()
                self.assertIsNotNone(stray.wait(timeout=10))
                self.assertIsNone(neighbour.poll(), "slot1 must not match slot10")
                self.assertIn(1, host.launcher.running, host.logs)
                host.wait()
                self.assertIn("previous=none\n", (host.reports / "slot1.report").read_text())
                self.assertTrue(any(line.startswith(f"stopping leftover processes of {slot_dir}") for line in host.logs),
                                host.logs)
            finally:
                for process in (stray, neighbour):
                    if process.poll() is None:
                        process.kill()
                    process.wait(timeout=10)

    def test_a_slot_directory_that_is_a_symbolic_link_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            elsewhere = host.root / "elsewhere"
            elsewhere.mkdir()
            (elsewhere / "keep").write_text("x")
            (host.root / "runners").mkdir()
            for link in ("slot1", "slot1.hook"):
                with self.subTest(link=link):
                    (host.root / "runners" / link).symlink_to(elsewhere)
                    host.drop(host.document())
                    host.launcher.step()
                    self.assertEqual(host.launcher.running, {})
                    self.assertTrue(any("symbolic link" in line for line in host.logs), host.logs)
                    self.assertEqual([path.name for path in elsewhere.iterdir()], ["keep"])
                    (host.root / "runners" / link).unlink()


class HookShellTests(unittest.TestCase):
    """Review L-2: the runner looks the hook's shell up on PATH, where the CI account owns entries."""

    def test_the_shell_is_found_as_the_runner_finds_it(self):
        with tempfile.TemporaryDirectory() as directory:
            empty, first, second = (Path(directory, name) for name in ("empty", "first", "second"))
            for folder in (empty, first, second):
                folder.mkdir()
            (empty / "bash").mkdir()  # a directory named bash is not a match
            for folder in (first, second):
                (folder / "bash").write_text("")
            self.assertEqual(launcher.hook_shell(f"{empty}::{first}:{second}", False), str(first / "bash"))
            self.assertIsNone(launcher.hook_shell(f"{empty}:", False))
        git_bin = "C:\\Program Files\\Git\\bin"
        wsl = "C:\\Windows\\System32"
        files = {f"{git_bin}\\bash.exe", f"{git_bin}\\sh.exe", f"{wsl}\\bash.exe", "C:\\ci\\bash.cmd",
                 "C:\\ci\\bash.exe", "C:\\ci\\sh.exe"}

        def shell(path, present=files):
            return launcher.hook_shell(path, True, exists=lambda candidate: candidate in present, isdir=lambda _: False)

        # bash anywhere on PATH wins over sh earlier on PATH; PATHEXT order inside a folder.
        self.assertEqual(shell(f"{wsl};C:\\ci;{git_bin}"), f"{wsl}\\bash.exe")
        self.assertEqual(shell(f"C:\\ci;{git_bin}"), "C:\\ci\\bash.exe")
        self.assertEqual(shell(f"{git_bin};C:\\ci"), f"{git_bin}\\bash.exe")
        self.assertEqual(shell(f"C:\\ci;{git_bin}", {f"{git_bin}\\sh.exe", "C:\\ci\\bash.cmd"}),
                         "C:\\ci\\bash.cmd")
        self.assertEqual(shell(f"C:\\ci;{git_bin}", {f"{git_bin}\\sh.exe", "C:\\ci\\sh.exe"}), "C:\\ci\\sh.exe")

    def test_only_git_bash_from_its_own_folder_runs_a_windows_hook(self):
        git_bin = launcher.WINDOWS_SHELL_DIRECTORY
        self.assertEqual(launcher.shell_problems(f"{git_bin}\\bash.exe", True, git_bin, acl_check=lambda _p: []), [])
        self.assertEqual(launcher.shell_problems("c:/program files/git/bin/BASH.EXE", True, git_bin,
                                                 acl_check=lambda _p: []), [])
        for path in ("C:\\Program Files\\PowerShell\\7\\pwsh.exe",
                     "C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",
                     "C:\\Windows\\System32\\bash.exe",
                     "C:\\RawLabCI\\python312\\bash.exe",
                     "C:\\RawLabCI\\rust\\cargo\\bin\\bash.cmd",
                     "C:\\Program Files\\Git\\bin\\sh.exe",
                     None):
            with self.subTest(path=path):
                self.assertTrue(launcher.shell_problems(path, True, git_bin, acl_check=lambda _p: []))
        # Even the right path is rejected if the shell directory isn't Git\bin or ACL check fails.
        self.assertTrue(launcher.shell_problems(f"{git_bin}\\bash.exe", True, "C:\\RawLabCI\\shell",
                                                acl_check=lambda _p: []))
        self.assertTrue(launcher.shell_problems(
            f"{git_bin}\\bash.exe", True, git_bin,
            acl_check=lambda p: [f"{p} is not owned by an administrator"] if "usr\\bin" in p.lower() else []))

    @unittest.skipIf(NO_POSIX_PERMISSIONS, "POSIX permissions of a non-root account")
    def test_a_posix_hook_shell_must_be_the_root_owned_one_first_on_path(self):
        self.assertEqual(launcher.shell_problems("/bin/bash", False, "/bin"), [])
        # Root-owned and safe, but not the shell folder's own: something earlier on PATH could win.
        self.assertTrue(launcher.shell_problems("/bin/bash", False, "/usr/bin"))
        self.assertTrue(launcher.shell_problems(None, False, "/bin"))
        self.assertEqual(launcher.shell_problems("/usr/bin/tar", False, "/usr/bin", tool="tar"), [])
        with tempfile.TemporaryDirectory() as directory:
            planted = Path(directory, "bash")
            planted.write_text("#!/bin/sh\nexit 0\n")
            planted.chmod(0o755)
            self.assertTrue(launcher.shell_problems(str(planted), False, directory))
            planted.unlink()
            planted.symlink_to("/bin/bash")  # a link to the real shell, but in a folder this account owns
            self.assertTrue(any("owned or writable" in problem
                                for problem in launcher.shell_problems(str(planted), False, directory)))

    @unittest.skipIf(NO_POSIX_PERMISSIONS, "POSIX permissions of a non-root account")
    def test_a_runner_starts_only_behind_a_shell_this_account_cannot_change(self):
        with tempfile.TemporaryDirectory() as directory:
            planted = Path(directory, "cargo-bin")
            planted.mkdir()
            (planted / "bash").write_text("#!/bin/sh\nexit 0\n")  # a poisoned build.rs drops this
            (planted / "bash").chmod(0o755)
            shim = Path(directory, "shim")
            shim.mkdir()
            (shim / "bash").symlink_to("/bin/bash")
            path = [str(planted), "/usr/bin", "/bin"]
            for case, shell_directory in (("shell folder this account owns", str(shim)),
                                          ("no shell in the shell folder", str(Path(directory, "missing")))):
                with self.subTest(case=case):
                    host = Host(tempfile.mkdtemp(dir=directory), shell_directory=shell_directory, runner_path=path)
                    host.drop(host.document())
                    host.launcher.step()
                    self.assertEqual(host.launcher.running, {})
                    self.assertTrue(any("refusing to start" in line for line in host.logs), host.logs)
            # With the root-owned shell folder first, the planted bash further down PATH is never used.
            host = Host(tempfile.mkdtemp(dir=directory), runner_path=path)
            host.drop(host.document())
            host.launcher.step()
            self.assertIn(1, host.launcher.running, host.logs)
            host.wait()
            self.assertIn(f"listener_path={host.shell}:{planted}:/usr/bin:/bin\n",
                          (host.reports / "slot1.report").read_text())

    @unittest.skipIf(NO_POSIX_PERMISSIONS, "POSIX permissions of a non-root account")
    def test_the_runner_unpacks_actions_only_with_the_tar_in_the_shell_folder(self):
        # Round-4 low-1: the worker runs `tar` from the jobs' PATH to unpack the job's actions during
        # "Set up job", before the job-started hook. A tar planted in cargo/bin by an earlier job must
        # never be the one it finds, so the shell folder must hold the root-owned tar link too.
        with tempfile.TemporaryDirectory() as directory:
            planted = Path(directory, "cargo-bin")
            planted.mkdir()
            (planted / "tar").write_text("#!/bin/sh\nexit 0\n")
            (planted / "tar").chmod(0o755)
            path = [str(planted), "/usr/bin", "/bin"]
            host = Host(tempfile.mkdtemp(dir=directory), runner_path=path)
            self.assertEqual(launcher.hook_shell(host.launcher.job_path(host.document()), False, tool="tar"),
                             str(host.shell / "tar"))
            # A shell folder without the tar link: the planted one would be used, so nothing starts.
            host = Host(tempfile.mkdtemp(dir=directory), runner_path=path,
                        shell_directory=str(shell_folder(["bash"])), uid=os.getuid() + 1)
            host.drop(host.document())
            host.launcher.step()
            self.assertEqual(host.launcher.running, {})
            self.assertTrue(any("refusing to start" in line and f"{planted}/tar" in line for line in host.logs),
                            host.logs)

            class Served(Exception):
                pass

            with mock.patch.object(launcher, "check_installed", return_value=[]), \
                    mock.patch.object(launcher.time, "sleep", side_effect=Served), \
                    self.assertRaisesRegex(RuntimeError, "no tar for the runner"):
                host.launcher.serve()

    def test_tools_planted_in_the_jobs_path_never_run_while_the_runner_starts(self):
        # Review L-1 (round 3): a job can drop `cp` or `dirname` into cargo/bin or the venv; run.sh
        # and run-helper.sh call both by name before the listener reads .env, so such a `cp` could
        # strip the job-started hook from it.
        with tempfile.TemporaryDirectory() as directory:
            planted = Path(directory, "cargo-bin")
            planted.mkdir()
            marker = Path(directory, "planted.log")
            for tool in ("cp", "dirname", "sed", "cat"):
                (planted / tool).write_text(f'#!/bin/sh\necho "PLANTED {tool} ran" >> "{marker}"\nexit 0\n')
                (planted / tool).chmod(0o755)
            host = Host(tempfile.mkdtemp(dir=directory), runner_path=[str(planted), "/usr/bin", "/bin"])
            host.drop(host.document())
            host.launcher.step()
            self.assertIn(1, host.launcher.running, host.logs)
            host.wait()
            report = (host.reports / "slot1.report").read_text()
            self.assertFalse(marker.exists(), marker.read_text() if marker.exists() else "")
            self.assertIn(f"ACTIONS_RUNNER_HOOK_JOB_STARTED={host.hook_wrapper}\n", report)
            # The jobs still get the configured folders, behind the hook shell folder.
            self.assertIn(f"listener_path={host.shell}:{planted}:/usr/bin:/bin\n", report)

    def test_serve_refuses_without_the_hook_shell(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory, shell_directory=str(Path(directory, "missing")))

            class Served(Exception):
                pass

            # A serve loop that got past its checks ends at its first sleep instead of hanging the test.
            with mock.patch.object(launcher, "check_installed", return_value=[]), \
                    mock.patch.object(launcher.time, "sleep", side_effect=Served), \
                    self.assertRaisesRegex(RuntimeError, "hook shell"):
                host.launcher.serve()
        self.assertEqual(launcher.installed_shell_directory(False, here="/usr/local/libexec/rawlab-jit"),
                         "/usr/local/libexec/rawlab-jit/shell")
        self.assertEqual(launcher.installed_shell_directory(True), "C:\\Program Files\\Git\\bin")


class PidFileTests(unittest.TestCase):
    def test_a_runner_whose_pid_file_cannot_be_written_is_stopped(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            host.launcher.environ["FAKE_SLEEP"] = "30"
            started = []
            real_popen = host.launcher._popen

            def popen(*args, **kwargs):
                started.append(real_popen(*args, **kwargs))
                return started[-1]

            real_write = launcher._write

            def write(path, text, *args, **kwargs):
                if os.path.basename(path) == "pid":
                    raise OSError("disk full")
                return real_write(path, text, *args, **kwargs)

            host.launcher._popen = popen
            with mock.patch.object(launcher, "_write", write), self.assertRaisesRegex(OSError, "disk full"):
                host.launcher.start(host.document())
            self.assertEqual(host.launcher.running, {})
            self.assertIsNotNone(started[0].wait(timeout=10), "the runner was left running")


class InstallTests(unittest.TestCase):
    @unittest.skipIf(NO_POSIX_PERMISSIONS, "POSIX permissions of a non-root account")
    def test_serve_refuses_files_this_account_could_change(self):
        with tempfile.TemporaryDirectory() as directory:
            libexec = Path(directory, "libexec")
            libexec.mkdir()
            files = [libexec / name for name in ("jit_launcher.py", "job-started.sh", "runner_job_guard.py")]
            for path in files:
                path.write_text("x")
            paths = [str(path) for path in files]
            self.assertTrue(launcher.check_installed(paths))  # owned and writable by this account
            other = os.getuid() + 1
            self.assertTrue(launcher.check_installed(paths, uid=other))  # still writable
            for path in files:
                path.chmod(0o444)
            libexec.chmod(0o555)
            try:
                self.assertEqual(launcher.check_installed(paths, uid=other), [])
                self.assertTrue(launcher.check_installed(paths))  # owned by this account
                self.assertTrue(launcher.check_installed(paths + [str(libexec / "missing")], uid=other))
            finally:
                libexec.chmod(0o755)

    @unittest.skipIf(os.name == "nt", "POSIX links and FIFOs")
    def test_the_log_is_opened_after_the_account_check_and_never_through_a_link(self):
        import getpass

        def launch(log, account):
            # A subprocess: the launcher points its own stdout and stderr at the log.
            return subprocess.run([sys.executable, "-I", launcher.__file__, "serve", "--config", "/nonexistent",
                                   "--account", account, "--log", str(log)], capture_output=True, text=True,
                                  timeout=60)

        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory, "launcher.log")
            self.assertEqual(launch(log, "no-such-account").returncode, 0)
            self.assertFalse(log.exists(), "another session's copy must not touch the log")
            result = launch(log, getpass.getuser())
            self.assertEqual(result.returncode, 2)
            self.assertIn("configuration error", log.read_text())
            self.assertEqual(log.stat().st_mode & 0o777, 0o600)
            victim = Path(directory, "victim")
            victim.write_text("keep\n")
            link = Path(directory, "link.log")
            link.symlink_to(victim)
            fifo = Path(directory, "fifo.log")
            os.mkfifo(fifo)
            for target in (link, fifo, Path(directory), Path("/dev/null")):
                with self.subTest(log=target.name):
                    result = launch(target, getpass.getuser())
                    self.assertEqual(result.returncode, 2)
                    self.assertIn("cannot open the log", result.stderr)
            self.assertEqual(victim.read_text(), "keep\n")
            # Round-3 review hint 7: a missing log directory is created 0700 (only in the CI account's
            # session); a log directory that is a symbolic link is refused.
            fresh = Path(directory, "logs", "launcher.log")
            self.assertEqual(launch(fresh, "no-such-account").returncode, 0)
            self.assertFalse(fresh.parent.exists())
            self.assertEqual(launch(fresh, getpass.getuser()).returncode, 2)
            self.assertIn("configuration error", fresh.read_text())
            self.assertEqual(fresh.parent.stat().st_mode & 0o777, 0o700)
            elsewhere = Path(directory, "elsewhere")
            elsewhere.mkdir()
            Path(directory, "linked-logs").symlink_to(elsewhere)
            result = launch(Path(directory, "linked-logs", "launcher.log"), getpass.getuser())
            self.assertEqual(result.returncode, 2)
            self.assertIn("cannot open the log", result.stderr)
            self.assertEqual(list(elsewhere.iterdir()), [])

    def test_serve_runs_only_in_the_ci_accounts_session(self):
        import getpass
        # The LaunchAgent loads in every login session; another account's copy exits before
        # reading anything (the config path does not even exist here).
        self.assertEqual(launcher.main(["serve", "--config", "/nonexistent", "--account", "no-such-account"]),
                         0 if os.name != "nt" else 2)
        self.assertEqual(launcher.main(["serve", "--config", "/nonexistent", "--account", getpass.getuser()]), 2)


class ArchiveTests(unittest.TestCase):
    def archive(self, directory, members):
        path = Path(directory, "runner.tar.gz")
        with tarfile.open(path, "w:gz") as stream:
            for member_name, kind, value, mode in members:
                info = tarfile.TarInfo(member_name)
                info.mode = mode
                if kind == "file":
                    data = value.encode()
                    info.size = len(data)
                    stream.addfile(info, io.BytesIO(data))
                else:
                    info.type, info.linkname = (tarfile.SYMTYPE if kind == "symlink" else tarfile.LNKTYPE), value
                    stream.addfile(info)
        import hashlib
        return str(path), hashlib.sha256(path.read_bytes()).hexdigest()

    def test_python_without_the_data_filter_still_refuses_escapes(self):
        # The Command Line Tools interpreter (3.9.6) has no tarfile.data_filter.
        saved = getattr(tarfile, "data_filter", None)
        if saved is not None:
            del tarfile.data_filter
        try:
            with tempfile.TemporaryDirectory() as directory:
                good = [("bin/run.sh", "file", "x", 0o4755), ("bin/link", "symlink", "run.sh", 0o777),
                        ("bin/hard", "hardlink", "bin/run.sh", 0o4755)]
                path, digest = self.archive(directory, good)
                launcher.extract_runner(path, digest, str(Path(directory, "ok")))
                self.assertEqual(Path(directory, "ok/bin/run.sh").stat().st_mode & 0o7777, 0o755)
                self.assertEqual(Path(directory, "ok/bin/link").resolve(), Path(directory, "ok/bin/run.sh").resolve())
                for index, bad in enumerate((("../escaped", "file", "x", 0o644), ("/abs", "file", "x", 0o644),
                                             ("bin/out", "symlink", "../../out", 0o777),
                                             ("bin/abs", "symlink", "/etc/passwd", 0o777),
                                             ("bin/hard", "hardlink", "../x", 0o644),
                                             ("dev", "fifo", "", 0o644))):
                    with self.subTest(member=bad[0]):
                        members = [bad] if bad[1] != "fifo" else []
                        path, digest = self.archive(directory, members) if members else self.fifo(directory)
                        with self.assertRaises(RuntimeError):
                            launcher.extract_runner(path, digest, str(Path(directory, f"bad{index}")))
        finally:
            if saved is not None:
                tarfile.data_filter = saved

    def fifo(self, directory):
        path = Path(directory, "fifo.tar.gz")
        with tarfile.open(path, "w:gz") as stream:
            info = tarfile.TarInfo("pipe")
            info.type = tarfile.FIFOTYPE
            stream.addfile(info)
        import hashlib
        return str(path), hashlib.sha256(path.read_bytes()).hexdigest()


class ReceiveTests(unittest.TestCase):
    def test_receive_accepts_one_valid_document(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            document = host.document()
            self.assertIsNone(launcher.receive(host.config, io.BytesIO(json.dumps(document).encode())))
            path = host.spool / f"{name()}.job"
            self.assertEqual(json.loads(path.read_text()), document)
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
            self.assertEqual(launcher.receive(host.config, io.BytesIO(json.dumps(document).encode())),
                             "job document already delivered")
            for data in (b"x" * (launcher.DOCUMENT_LIMIT + 1), b"not json",
                         json.dumps(host.document(label="self-hosted", runner_name=name(suffix="111111"))).encode()):
                self.assertIsNotNone(launcher.receive(host.config, io.BytesIO(data)))
            self.assertEqual(sorted(path.name for path in host.spool.iterdir()), [f"{name()}.job"])


class WindowsHookLauncherTests(unittest.TestCase):
    """Contracts for the Windows JIT launcher: refuses .ps1 hooks, non-admin shells/installs, and
    shell-poisoning environment variables (runs on every OS)."""

    WIN_CONFIG = {
        "repository": REPO, "pool": "windows", "host": "winvm1", "slots": 2,
        "spool": "C:\\RawLabCI\\jit\\spool", "runners_root": "C:\\RawLabCI\\jit\\runners",
        "work_root": "C:\\RawLabCI\\work", "runner_archive": "C:\\RawLabCI\\jit\\actions-runner-win-x64.zip",
        "runner_archive_sha256": "0" * 64, "runner_env": {"RAWLAB_CI_ROOT": "C:\\RawLabCI\\slot{slot}"},
        "runner_path": ["C:\\RawLabCI\\python312", "C:\\Program Files\\PowerShell\\7", "C:\\Windows\\System32"],
        "slot_dirs": ["C:\\RawLabCI\\slot{slot}"], "job_timeout": 3600, "max_age": 600, "poll": 2.0,
    }
    WIN_DOC = {
        "version": 1, "repository": REPO, "pool": "windows", "host": "winvm1", "run_id": RUN,
        "label": f"rawlab-windows-{RUN}", "runner_name": f"rawlab-jit-windows-winvm1-s1-{RUN}-abcdef",
        "slot": 1, "work_folder": "C:\\RawLabCI\\work\\slot1", "created_at": 1,
        "encoded_jit_config": jit_config(f"rawlab-jit-windows-winvm1-s1-{RUN}-abcdef", "C:\\RawLabCI\\work\\slot1"),
    }

    def test_windows_launcher_rejects_ps1_hooks_everywhere(self):
        for bad_hook in ("C:\\RawLabJIT\\job-started.ps1", "C:\\RawLabJIT\\JOB-STARTED.PS1",
                         "C:\\RawLabJIT\\job-started-windows.SH",
                         "C:\\Program Files\\RawLabJIT\\job-started-windows.sh",
                         "C:\\RawLabJIT\\job-started.cmd", "C:\\RawLabJIT\\job-started"):
            with self.subTest(hook=bad_hook):
                self.assertTrue(launcher.hook_problems(bad_hook, True))
                with self.assertRaisesRegex(ValueError, r"\.sh|whitespace"):
                    launcher.runner_files(self.WIN_CONFIG, self.WIN_DOC, bad_hook,
                                          "C:\\RawLabCI\\jit\\runners\\slot1.hook\\expected.json",
                                          "C:\\Program Files\\Git\\bin;C:\\Windows\\System32")
                win = launcher.Launcher(self.WIN_CONFIG, hook_wrapper=bad_hook, acl_check=lambda _p: [])
                with self.assertRaisesRegex(RuntimeError, r"\.sh|whitespace"):
                    win.start(self.WIN_DOC)
                with mock.patch.object(launcher, "hook_shell", return_value="C:\\Program Files\\Git\\bin\\bash.exe"), \
                        self.assertRaisesRegex(RuntimeError, r"\.sh|whitespace"):
                    win.serve()
        good_hook = "C:\\RawLabJIT\\job-started-windows.sh"
        self.assertEqual(launcher.hook_problems(good_hook, True), [])
        env_text = launcher.runner_files(self.WIN_CONFIG, self.WIN_DOC, good_hook,
                                         "C:\\RawLabCI\\jit\\runners\\slot1.hook\\expected.json",
                                         "C:\\Program Files\\Git\\bin;C:\\Windows\\System32")[".env"]
        self.assertIn(f"ACTIONS_RUNNER_HOOK_JOB_STARTED={good_hook}\n", env_text)

    def test_windows_shell_and_env_poisoning_variables_are_stripped(self):
        for key in ("BASH_ENV", "ENV", "SHELLOPTS", "BASHOPTS", "PS4", "MSYS", "CYGWIN",
                    "POSIXLY_CORRECT", "SSH_CLIENT", "SSH2_CLIENT", "PATH", "PATHEXT"):
            with self.subTest(key=key):
                self.assertTrue(launcher.forbidden_env_name(key))
        cleaned = launcher.child_environment({
            "SystemRoot": "C:\\Windows", "BASH_ENV": "C:\\ci\\evil.sh", "ENV": "C:\\ci\\evil.sh",
            "MSYS": "error_start:C:\\ci\\evil.exe", "CYGWIN": "error_start:C:\\ci\\evil.exe",
            "POSIXLY_CORRECT": "1", "SSH_CLIENT": "192.0.2.1 22 22", "SSH2_CLIENT": "192.0.2.1 22 22",
            "BASH_FUNC_foo%%": "() { :; }", "PATH": "C:\\ci", "PATHEXT": ".SH",
        })
        self.assertEqual(cleaned, {"SystemRoot": "C:\\Windows"})

    def test_windows_acl_descriptor_accepts_admin_only_and_rejects_ci_writable(self):
        allow = launcher.WINDOWS_ACCESS_ALLOWED_ACE_TYPE
        allow_cb = launcher.WINDOWS_ACCESS_ALLOWED_CALLBACK_ACE_TYPE
        deny = 0x01
        rx = 0x001200A9
        full = 0x001F01FF
        write_data = 0x00000002
        delete_child = 0x00000040
        admin = "S-1-5-32-544"
        system = "S-1-5-18"
        trusted = "S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464"
        builtin_admin = "S-1-5-21-123456789-123456789-123456789-500"
        users = "S-1-5-32-545"
        everyone = "S-1-1-0"
        auth_users = "S-1-5-11"
        ci_user = "S-1-5-21-123456789-123456789-123456789-1002"
        creator = launcher.WINDOWS_CREATOR_OWNER_SID
        safe_aces = [
            (allow, 0, full, admin),
            (allow, 0, full, system),
            (allow, 0, full, trusted),
            (allow, launcher.WINDOWS_INHERIT_ONLY_ACE, full, creator),
            (allow, 0, rx, users),
            (allow, 0, rx, ci_user),
            (deny, 0, full, everyone),
            (allow_cb, 0, rx, users),
        ]
        for owner in (admin, system, trusted, builtin_admin):
            with self.subTest(owner=owner):
                self.assertEqual(launcher._windows_descriptor_problems("C:\\Program Files\\Git\\bin\\bash.exe",
                                                                       owner, safe_aces, current_sid=ci_user), [])
        for reason, owner, aces, current in (
                ("CI account owns file", ci_user, safe_aces, ci_user),
                ("current user owns file", builtin_admin, safe_aces, builtin_admin),
                ("unknown owner", "", safe_aces, ci_user),
                ("null DACL", admin, None, ci_user),
                ("Users write access", admin, safe_aces + [(allow, 0, write_data, users)], ci_user),
                ("Users FILE_DELETE_CHILD", admin, safe_aces + [(allow, 0, delete_child, users)], ci_user),
                ("Callback Allow ACE write", admin, safe_aces + [(allow_cb, 0, write_data, users)], ci_user),
                ("Unsupported object Allow ACE 0x05 fails closed", admin, safe_aces + [(0x05, 0, 0, "")], ci_user),
                ("Unsupported callback object Allow ACE 0x0B fails closed", admin, safe_aces + [(0x0B, 0, 0, "")], ci_user),
                ("Everyone full control", admin, safe_aces + [(allow, 0, full, everyone)], ci_user),
                ("Authenticated Users write", admin, safe_aces + [(allow, 0, write_data, auth_users)], ci_user),
                ("CI account write", admin, safe_aces + [(allow, 0, write_data, ci_user)], ci_user),
                ("non-inherit-only CREATOR OWNER full", admin, [(allow, 0, full, admin), (allow, 0, full, creator)], ci_user)):
            with self.subTest(reason=reason):
                self.assertTrue(launcher._windows_descriptor_problems("C:\\RawLabJIT\\job-started-windows.sh",
                                                                       owner, aces, current_sid=current), reason)

    def test_windows_serve_and_job_path_reject_non_admin_hook_shell_or_install(self):
        git_bin = launcher.WINDOWS_SHELL_DIRECTORY
        # Every Git Bash parent/helper path must be checked by shell_problems().
        for target in ("c:\\program files\\git", "c:\\program files\\git\\bin",
                       "c:\\program files\\git\\usr", "c:\\program files\\git\\usr\\bin",
                       "c:\\program files\\git\\bin\\bash.exe", "c:\\program files\\git\\usr\\bin\\bash.exe",
                       "c:\\program files\\git\\usr\\bin\\env.exe", "c:\\program files\\git\\usr\\bin\\cygpath.exe"):
            with self.subTest(git_target=target):
                bad = lambda p, t=target: [f"{p} grants write access to non-admin SID S-1-5-32-545"] if p.lower() == t else []
                self.assertTrue(launcher.shell_problems(f"{git_bin}\\bash.exe", True, git_bin, acl_check=bad), target)
                win = launcher.Launcher(self.WIN_CONFIG, hook_wrapper="C:\\RawLabJIT\\job-started-windows.sh",
                                        acl_check=bad)
                with mock.patch.object(launcher, "hook_shell", return_value=f"{git_bin}\\bash.exe"):
                    with self.assertRaisesRegex(RuntimeError, "non-admin SID"):
                        win.job_path(self.WIN_DOC)
                    with self.assertRaisesRegex(RuntimeError, "non-admin SID"):
                        win.serve()
        # serve() must also check python\python.exe, python\ directory, and reparse points.
        for bad_path, msg in (
                ("c:\\rawlabjit\\job-started-windows.sh", "not owned by an administrator"),
                ("c:\\rawlabjit\\python\\python.exe", "not owned by an administrator"),
                ("c:\\rawlabjit\\python", "symbolic link or junction (reparse point)")):
            with self.subTest(install_target=bad_path):
                bad = lambda p, t=bad_path, m=msg: [f"{p} {m}"] if p.lower() == t else []
                win = launcher.Launcher(self.WIN_CONFIG, hook_wrapper="C:\\RawLabJIT\\job-started-windows.sh",
                                        acl_check=bad)
                with mock.patch.object(launcher, "hook_shell", return_value=f"{git_bin}\\bash.exe"), \
                        self.assertRaisesRegex(RuntimeError, msg.split("(")[0].strip()):
                    win.serve()

    def test_windows_runner_start_path_includes_windows_powershell_for_run_cmd(self):
        win = launcher.Launcher(self.WIN_CONFIG, hook_wrapper="C:\\RawLabJIT\\job-started-windows.sh",
                                acl_check=lambda _p: [])
        start_entries = [entry.lower() for entry in win.runner_environment(self.WIN_DOC)["PATH"].split(";")]
        self.assertEqual(start_entries[0], launcher.WINDOWS_SHELL_DIRECTORY.lower())
        self.assertIn("c:\\windows\\system32\\windowspowershell\\v1.0", start_entries)
        # No CI-owned runner_path folder may leak into the runner startup PATH.
        self.assertFalse(any("rawlabci" in entry for entry in start_entries), start_entries)

    def test_windows_open_log_rebinds_python_std_streams_after_dup2(self):
        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory, "logs", "launcher.log")
            rebound = []

            class BrokenConsoleStream:
                def flush(self):
                    raise OSError(9, "invalid handle")

            def fake_open(fd, mode="r", **kwargs):
                rebound.append((fd, mode, kwargs))
                return io.StringIO()

            orig_out, orig_err = sys.stdout, sys.stderr
            try:
                sys.stdout = BrokenConsoleStream()
                sys.stderr = BrokenConsoleStream()
                with mock.patch.object(launcher.os, "name", "nt"), \
                        mock.patch.object(launcher, "_is_windows_reparse_point", return_value=False), \
                        mock.patch.object(launcher.os, "dup2") as dup2_mock, \
                        mock.patch("builtins.open", side_effect=fake_open):
                    launcher.open_log(str(log))
                self.assertEqual([call.args[1] for call in dup2_mock.call_args_list], [1, 2])
                self.assertEqual([(fd, mode, kw.get("closefd")) for fd, mode, kw in rebound],
                                 [(1, "w", False), (2, "w", False)])
                self.assertIsInstance(sys.stdout, io.StringIO)
                self.assertIsInstance(sys.stderr, io.StringIO)
            finally:
                sys.stdout, sys.stderr = orig_out, orig_err

    def test_windows_installer_passes_log_flag_and_stays_ascii(self):
        installer = (ROOT / "scripts/ci/jit/install-jit-launcher.ps1").read_text(encoding="ascii")
        self.assertIn("[string]$Log = ''", installer)
        self.assertIn("--log `\"$Log`\"", installer)


@unittest.skipUnless(os.name == "nt", "Windows NTFS ACLs and Git Bash")
class WindowsRealAclTests(unittest.TestCase):
    """Real Win32 GetNamedSecurityInfoW + GetFileAttributesW verification on Windows hosts."""

    def test_real_git_bash_passes_and_users_writable_directory_or_junction_is_rejected(self):
        git_bin = launcher.WINDOWS_SHELL_DIRECTORY
        bash = f"{git_bin}\\bash.exe"
        self.assertTrue(os.path.isfile(bash), f"Git for Windows bash must exist at {bash}")
        self.assertEqual(launcher.shell_problems(bash, True, git_bin), [])
        with tempfile.TemporaryDirectory(prefix="rawlab-acl-") as directory:
            # *S-1-5-32-545 is BUILTIN\Users (locale-independent).
            grant = subprocess.run(["icacls", directory, "/grant", "*S-1-5-32-545:(OI)(CI)F"],
                                   capture_output=True, text=True, timeout=30)
            self.assertEqual(grant.returncode, 0, grant.stdout + grant.stderr)
            planted_bash = Path(directory, "bash.exe")
            planted_bash.write_bytes(b"")
            planted_hook = Path(directory, "job-started-windows.sh")
            planted_hook.write_text("#!/bin/bash\nexit 0\n", encoding="ascii", newline="\n")
            dir_problems = launcher._windows_acl_problems(directory)
            bash_problems = launcher._windows_acl_problems(str(planted_bash))
            self.assertTrue(any("S-1-5-32-545" in problem for problem in dir_problems), dir_problems)
            self.assertTrue(any("S-1-5-32-545" in problem for problem in bash_problems), bash_problems)
            self.assertTrue(launcher.check_installed([str(planted_hook)]))
            self.assertTrue(launcher.shell_problems(str(planted_bash), True, directory))
            # Directory junction (reparse point) must be rejected even if its target exists.
            real_dir = Path(directory, "real-python")
            real_dir.mkdir()
            (real_dir / "python.exe").write_bytes(b"")
            junction = Path(directory, "python")
            link = subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", str(junction), str(real_dir)],
                                  capture_output=True, text=True, timeout=30)
            self.assertEqual(link.returncode, 0, link.stdout + link.stderr)
            try:
                junc_problems = launcher._windows_acl_problems(str(junction))
                self.assertTrue(any("reparse point" in problem for problem in junc_problems), junc_problems)
                self.assertTrue(any("reparse point" in problem
                                    for problem in launcher.check_installed([str(junction / "python.exe")])))
            finally:
                subprocess.run(["cmd.exe", "/d", "/c", "rmdir", str(junction)], capture_output=True, timeout=30)

    def test_open_log_survives_hidden_console_process_without_invalid_handle(self):
        # Reproduces Windows Task Scheduler's hidden-console startup where UCRT dup2() closes
        # the Win32 handle cached by _WindowsConsoleIO (exit 120 / "lost sys.stderr" without rebind).
        with tempfile.TemporaryDirectory(prefix="rawlab-win-log-") as directory:
            log_path = Path(directory, "logs", "launcher.log")
            probe = Path(directory, "probe.py")
            probe.write_text(
                f"import gc, sys\n"
                f"sys.path.insert(0, {str(Path(launcher.__file__).parent)!r})\n"
                f"import jit_launcher as jl\n"
                f"jl.open_log({str(log_path)!r})\n"
                f"gc.collect()\n"
                f"print('WIN_LOG_STDOUT_OK', flush=True)\n"
                f"print('WIN_LOG_STDERR_OK', file=sys.stderr, flush=True)\n",
                encoding="utf-8",
            )
            startupinfo = subprocess.STARTUPINFO()
            startupinfo.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            startupinfo.wShowWindow = 0
            result = subprocess.run(
                [sys.executable, "-I", str(probe)],
                creationflags=subprocess.CREATE_NEW_CONSOLE,
                startupinfo=startupinfo,
                timeout=30,
            )
            self.assertEqual(result.returncode, 0)
            content = log_path.read_text(encoding="utf-8", errors="replace")
            self.assertIn("WIN_LOG_STDOUT_OK", content)
            self.assertIn("WIN_LOG_STDERR_OK", content)
            self.assertNotIn("lost sys.stderr", content)


if __name__ == "__main__":
    unittest.main()
