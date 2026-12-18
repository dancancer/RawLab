"""Contracts for the job-started guard on local JIT runners (docs/process/ci.md, "Local runner pools")."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import runner_job_guard as guard  # noqa: E402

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

    def test_exit_codes(self):
        with tempfile.TemporaryDirectory() as directory:
            expected, event = Path(directory, "expected.json"), Path(directory, "event.json")
            expected.write_text(json.dumps(EXPECTED))
            event.write_text(json.dumps(PUSH))
            script = str(Path(guard.__file__))
            base = {"PATH": "/usr/bin:/bin", **env(), "GITHUB_EVENT_PATH": str(event)}
            run = lambda args, **changes: subprocess.run([sys.executable, "-I", "-E", script, *args],
                                                         env={**base, **changes}, capture_output=True, text=True)
            self.assertEqual(run([str(expected)]).returncode, 0)
            refused = run([str(expected)], GITHUB_RUN_ID="1")
            self.assertEqual(refused.returncode, 1)
            self.assertIn("::error::", refused.stdout)
            self.assertEqual(run([str(Path(directory, "missing.json"))]).returncode, 2)
            self.assertEqual(run([]).returncode, 2)

    def test_stays_python_39_compatible(self):
        # The hook may run on macOS's /usr/bin/python3 (3.9): no match statements, no 3.10+ syntax.
        source = Path(guard.__file__).read_text()
        compile(source, guard.__file__, "exec", flags=0, dont_inherit=True, _feature_version=9)
        self.assertNotIn("match ", source.replace("matches", ""))
        self.assertEqual(os.path.basename(guard.__file__), "runner_job_guard.py")


if __name__ == "__main__":
    unittest.main()
