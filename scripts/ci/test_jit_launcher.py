"""Contracts for the pool-host launcher and its job-started hook (docs/process/ci.md, "Local runner pools")."""
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import jit_launcher as launcher  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
GUARD = Path(__file__).resolve().parent / "runner_job_guard.py"
REPO = "dancancer/RawLab"
RUN = "43556316863"
CONFIG_VALUE = "ZmFrZS1qaXQtY29uZmlnLWZvci10ZXN0cw=="
FAKE_RUNNER = """#!/bin/bash
# Fake runner: report what it can see, then wait as long as the test asks.
{
  [ -n "${ACTIONS_RUNNER_INPUT_JITCONFIG:-}" ] && echo "jit=yes" || echo "jit=no"
  [ -n "${GH_TOKEN:-}${GITHUB_TOKEN:-}${RAWLAB_JIT_TOKEN:-}" ] && echo "token=yes" || echo "token=no"
  cat .env
} > "$REPORT_DIR/$(basename "$PWD").report"
sleep "${FAKE_SLEEP:-0}"
"""


def name(slot=1, suffix="abcdef", run_id=RUN, host="mini"):
    return f"rawlab-jit-apple-{host}-s{slot}-{run_id}-{suffix}"


class Host:
    """A temporary Apple pool host: spool, runner archive and launcher configuration."""

    def __init__(self, directory, archive_members=None, **overrides):
        self.root = Path(directory)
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
               "hook_python": sys.executable, "guard_script": str(GUARD),
               "runner_env": {"TMPDIR": str(self.root / "tmp" / "slot{slot}"), "RAWLAB_CI_JOBS": "6"},
               "runner_path": ["/usr/bin", "/bin"], "slot_dirs": [str(self.root / "tmp" / "slot{slot}")],
               "max_age": 600, "job_timeout": 3600}
        raw.update(overrides)
        path = self.root / "launcher.json"
        path.write_text(json.dumps(raw))
        self.config = launcher.load_config(str(path))
        self.logs = []
        self.now = [time.time()]
        self.launcher = launcher.Launcher(
            self.config, clock=lambda: self.now[0], log=self.logs.append,
            environ={"PATH": "/usr/bin:/bin", "REPORT_DIR": str(self.reports), "GH_TOKEN": "leak",
                     "RAWLAB_JIT_TOKEN": "leak", "FAKE_SLEEP": "0"})

    def document(self, slot=1, **changes):
        runner = changes.pop("runner_name", name(slot))
        document = {"version": 1, "repository": REPO, "pool": "apple", "host": "mini", "run_id": RUN,
                    "label": f"rawlab-apple-{RUN}", "runner_name": runner, "slot": slot,
                    "work_folder": str(self.root / "work" / f"slot{slot}"), "encoded_jit_config": CONFIG_VALUE,
                    "created_at": 1}
        document.update(changes)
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

    def test_example_configurations_validate(self):
        for pool in ("apple", "windows", "linux"):
            with self.subTest(pool=pool):
                config = launcher.load_config(str(ROOT / f"scripts/ci/jit/launcher-{pool}.example.json"))
                self.assertEqual(config["pool"], pool)

    def test_runner_env_can_carry_no_token_hook_or_runner_input(self):
        with tempfile.TemporaryDirectory() as directory:
            for key in ("GITHUB_TOKEN", "GH_TOKEN", "RAWLAB_JIT_TOKEN", "ACTIONS_RUNNER_HOOK_JOB_STARTED",
                        "ACTIONS_RUNNER_INPUT_JITCONFIG", "NPM_TOKEN", "AWS_SECRET_ACCESS_KEY", "RUNNER_TEMP",
                        "my_password", "1BAD"):
                with self.subTest(key=key), self.assertRaisesRegex(ValueError, "runner_env"):
                    Host(directory if key == "GITHUB_TOKEN" else tempfile.mkdtemp(dir=directory),
                         runner_env={key: "x"})
            self.assertEqual(launcher.child_environment({"PATH": "/bin", "GH_TOKEN": "a", "RAWLAB_JIT_TOKEN": "b",
                                                         "ACTIONS_RUNNER_HOOK_JOB_STARTED": "c", "HOME": "/h"}),
                             {"PATH": "/bin", "HOME": "/h"})

    def test_paths_with_quotes_are_refused(self):
        with tempfile.TemporaryDirectory() as directory, self.assertRaisesRegex(ValueError, "quotes"):
            Host(directory, hook_python="/usr/bin/python3' -c 'import os")


class LauncherTests(unittest.TestCase):
    def test_a_job_file_starts_one_runner_and_leaves_no_config_on_disk(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            host.launcher.environ["FAKE_SLEEP"] = "1"
            job_file = host.drop(host.document())
            host.launcher.step()
            self.assertFalse(job_file.exists(), "the job file is deleted as soon as it is read")
            self.assertIn(1, host.launcher.running)
            self.assertEqual(host.files_containing(CONFIG_VALUE), [])
            host.wait()
            report = (host.reports / f"{name()}.report").read_text()
            self.assertIn("jit=yes", report)
            self.assertIn("token=no", report)
            self.assertIn(f"TMPDIR={host.root / 'tmp' / 'slot1'}", report)
            hook = host.root / "runners" / f"{name()}.hook" / "job-started.sh"
            self.assertIn(f"ACTIONS_RUNNER_HOOK_JOB_STARTED={hook}", report)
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
            self.assertFalse(Path(host.config["runners_root"], name()).exists())

    def test_a_restarted_launcher_adopts_running_runners_and_clears_the_rest(self):
        with tempfile.TemporaryDirectory() as directory:
            host = Host(directory)
            host.launcher.environ["FAKE_SLEEP"] = "2"
            host.drop(host.document())
            host.launcher.step()
            process = host.launcher.running[1]["process"]
            stale = Path(host.config["runners_root"], name(2, "fedcba"))
            stale.mkdir()
            restarted = launcher.Launcher(host.config, log=host.logs.append)
            restarted.adopt_leftovers()
            self.assertEqual(set(restarted.running), {1})
            self.assertFalse(stale.exists())
            process.wait(timeout=10)
            restarted.reap()
            self.assertEqual(restarted.running, {})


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


class HookTests(unittest.TestCase):
    def hook(self, directory, hook_python=sys.executable):
        host = Host(directory, hook_python=hook_python)
        hook_dir = Path(directory, "hook")
        hook_dir.mkdir()
        for file_name, text in launcher.hook_files(host.config, host.document(), str(hook_dir)).items():
            Path(hook_dir, file_name).write_text(text)
        return hook_dir / "job-started.sh"

    def run_hook(self, hook, **env):
        base = {"PATH": "/usr/bin:/bin", "GITHUB_REPOSITORY": REPO, "GITHUB_RUN_ID": RUN, "GITHUB_EVENT_NAME": "push",
                "GITHUB_WORKFLOW_REF": f"{REPO}/.github/workflows/ci.yml@refs/heads/development",
                "SECRET_FROM_THE_RUNNER": "leak"}
        base.update(env)
        return subprocess.run(["/bin/bash", str(hook)], env=base, capture_output=True, text=True)

    def test_the_hook_runs_the_guard_with_a_cleared_environment(self):
        with tempfile.TemporaryDirectory() as directory:
            dump = Path(directory, "env.txt")
            fake = Path(directory, "fake-python")
            fake.write_text(f"#!/bin/bash\nenv > '{dump}'\necho \"$@\" >> '{dump}'\n")
            fake.chmod(0o755)
            self.assertEqual(self.run_hook(self.hook(directory, hook_python=str(fake))).returncode, 0)
            seen = dict(line.split("=", 1) for line in dump.read_text().splitlines() if "=" in line)
            self.assertNotIn("SECRET_FROM_THE_RUNNER", seen)
            self.assertLessEqual(set(seen), {"PATH", "PWD", "SHLVL", "_", *launcher.GUARD_VARIABLES})
            self.assertIn("-I -E", dump.read_text())

    def test_the_guard_accepts_only_the_expected_run(self):
        with tempfile.TemporaryDirectory() as directory:
            hook = self.hook(directory)
            event = Path(directory, "event.json")
            event.write_text(json.dumps({"repository": {"full_name": REPO}}))
            accepted = self.run_hook(hook, GITHUB_EVENT_PATH=str(event))
            self.assertEqual(accepted.returncode, 0, accepted.stdout + accepted.stderr)
            refused = self.run_hook(hook, GITHUB_EVENT_PATH=str(event), GITHUB_RUN_ID="43556316999")
            self.assertEqual(refused.returncode, 1)
            self.assertIn("::error::Local runner guard refused this job", refused.stdout)

    def test_the_windows_hook_clears_its_environment_and_stays_ascii(self):
        with tempfile.TemporaryDirectory() as directory:
            config = launcher.load_config(str(ROOT / "scripts/ci/jit/launcher-windows.example.json"))
            document = {"run_id": RUN, "label": f"rawlab-windows-{RUN}",
                        "runner_name": f"rawlab-jit-windows-ws125-s1-{RUN}-abcdef"}
            files = launcher.hook_files(config, document, "C:\\RawLabCI\\jit\\runners\\x.hook")
            script = files["job-started.ps1"]
            script.encode("ascii")
            self.assertIn("$info.EnvironmentVariables.Clear()", script)
            self.assertIn(f"$info.FileName = '{config['hook_python']}'", script)
            self.assertIn("-I -E", script)
            self.assertEqual(json.loads(files["expected.json"])["run_id"], RUN)


if __name__ == "__main__":
    unittest.main()
