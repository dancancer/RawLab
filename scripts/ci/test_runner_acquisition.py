"""Jobs GitHub never started on a runner are reported apart from failures and re-run once (#905)."""
import contextlib
import http.client
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import urllib.error
import urllib.parse

SCRIPT = Path(__file__).with_name("runner_acquisition.py")
if str(SCRIPT.parent) not in sys.path:
    sys.path.insert(0, str(SCRIPT.parent))
spec = importlib.util.spec_from_file_location("runner_acquisition", SCRIPT)
acquisition = importlib.util.module_from_spec(spec)
spec.loader.exec_module(acquisition)

from affected_platforms import EDIT_JOB, SELECT_JOB  # noqa: E402

# Annotation texts and job shapes copied from the GitHub API for runs of dancancer/RawLab.
NOT_ACQUIRED = {"annotation_level": "failure",
                "message": "The job was not acquired by Runner of type hosted even after multiple attempts"}
CAPACITY = {"annotation_level": "notice",
            "message": "Due to capacity constraints, jobs targeting macOS arm64 runners may experience longer queue times."}
SUPERSEDED = {"annotation_level": "failure",
              "message": "Canceling since a higher priority waiting request for ci-Hosted CI-push-refs/heads/development exists"}
OPERATION_CANCELED = {"annotation_level": "failure", "message": "The operation was canceled."}
EXIT_8 = {"annotation_level": "failure", "message": "Process completed with exit code 8."}
EXIT_1 = {"annotation_level": "failure", "message": "Process completed with exit code 1."}
VERIFY_CANCELLED = {"annotation_level": "failure", "message": "macos finished as cancelled, expected success"}
RESULT_EXPRESSION = ("github.event_name == 'workflow_dispatch' && format('Manual verification ({0}, {1})', "
                     "inputs.platform, inputs.checks) || 'CI result'")


def job(job_id, name, conclusion, status="completed"):
    return {"id": job_id, "name": name, "status": status, "conclusion": conclusion}


def passed(job_id, name):
    return job(job_id, name, "success")


PASSING_JOBS = [passed(153981720520, SELECT_JOB), passed(153981818510, "Windows models"),
                passed(153981818526, "Android models"), passed(153981818527, "Windows batch-selection"),
                passed(153981818596, "Contracts and CI policy"), passed(153981818731, "iOS models")]

# Run 49956744192 (push to development): both macOS rows never got a runner, everything else passed.
NOT_ACQUIRED_RUN = {
    "jobs": [*PASSING_JOBS,
             job(153981818610, "macOS models (arm64, ctest)", "cancelled"),
             job(153981818614, "macOS models (arm64, all)", "cancelled"),
             job(153989352491, "CI result", "failure")],
    "annotations": {153981818610: [NOT_ACQUIRED, CAPACITY], 153981818614: [NOT_ACQUIRED, CAPACITY],
                    153989352491: [EXIT_1, VERIFY_CANCELLED]},
}
# Run 50023804459: a newer push superseded the run while one macOS row was still waiting for a runner.
SUPERSEDED_RUN = {
    "jobs": [*PASSING_JOBS,
             job(154203849351, "macOS models (arm64, all)", "cancelled"),
             job(154203849447, "macOS models (arm64, ctest)", "cancelled"),
             job(154223027990, RESULT_EXPRESSION, "cancelled")],
    "annotations": {154203849351: [NOT_ACQUIRED, CAPACITY, CAPACITY],
                    154203849447: [SUPERSEDED, OPERATION_CANCELED, CAPACITY], 154223027990: []},
}
# Run 49978885718: a real test failure (metal_wave3a_gpu, #914).
FAILED_RUN = {
    "jobs": [*PASSING_JOBS,
             passed(154055007100, "macOS models (arm64, all)"),
             job(154055007194, "macOS models (arm64, ctest)", "failure"),
             job(154076186075, "CI result", "failure")],
    "annotations": {154055007194: [EXIT_8, CAPACITY], 154076186075: [EXIT_1]},
}


def groups(not_acquired=(), failure=(), cancelled=(), superseded=()):
    return {"not_acquired": list(not_acquired), "failure": list(failure),
            "cancelled": list(cancelled), "superseded": list(superseded)}


def workflow_run(run_id=49956744192, **overrides):
    run = {"id": run_id, "workflow_id": 211, "event": "push", "head_branch": "development",
           "conclusion": "failure", "status": "completed", "run_attempt": 1,
           "triggering_actor": {"login": "dancancer"}}
    run.update(overrides)
    return run


class FakeGitHub:
    """Answers the GET requests runner_acquisition makes, from fixed runs."""

    def __init__(self, runs, workflow_runs=()):
        self.runs = runs
        self.workflow_runs = list(workflow_runs)
        self.paths = []
        self.posts = []
        # Lets a test change what GitHub reports while the script is still reading it.
        self.before_get = lambda path: None

    def get(self, path):
        self.before_get(path)
        self.paths.append(path)
        route, _, query = path.partition("?")
        params = {key: values[0] for key, values in urllib.parse.parse_qs(query).items()}
        if match := re.fullmatch(r"check-runs/(\d+)/annotations", route):
            job_id = int(match[1])
            return next(run["annotations"].get(job_id, []) for run in self.runs.values()
                        if any(item["id"] == job_id for item in run["jobs"]))
        if match := re.fullmatch(r"actions/runs/(\d+)(?:/attempts/\d+)?/jobs", route):
            return {"jobs": self.runs[int(match[1])]["jobs"]}
        if re.fullmatch(r"actions/workflows/211/runs", route):
            if "status" in params:
                return {"workflow_runs": [run for run in self.workflow_runs if run["status"] == params["status"]]}
            return {"workflow_runs": [run for run in self.workflow_runs
                                      if (run["head_branch"], run["event"]) == (params["branch"], params["event"])]}
        raise AssertionError(f"unexpected request {path}")

    def post(self, path):
        self.posts.append(path)


def classified(run):
    return acquisition.classify_jobs(run["jobs"], lambda item: run["annotations"][item["id"]])


class ClassificationTests(unittest.TestCase):
    def test_real_runs_are_told_apart_by_their_annotations(self):
        self.assertEqual(classified(NOT_ACQUIRED_RUN),
                         groups(not_acquired=["macOS models (arm64, ctest)", "macOS models (arm64, all)"]))
        self.assertEqual(classified(SUPERSEDED_RUN),
                         groups(not_acquired=["macOS models (arm64, all)"], superseded=["macOS models (arm64, ctest)"]))
        self.assertEqual(classified(FAILED_RUN), groups(failure=["macOS models (arm64, ctest)"]))

    def test_only_a_failure_annotation_saying_so_marks_a_job_not_acquired(self):
        cancelled = job(1, "macOS models (arm64, all)", "cancelled")
        # Zero steps, no runner and a long wait look the same for a job cancelled by hand.
        self.assertEqual(acquisition.classify({**cancelled, "steps": [], "runner_name": ""}, [CAPACITY]), "cancelled")
        self.assertEqual(acquisition.classify(cancelled, [{**NOT_ACQUIRED, "annotation_level": "notice"}]), "cancelled")
        self.assertEqual(acquisition.classify(cancelled, [NOT_ACQUIRED]), "not_acquired")
        larger = {"annotation_level": "failure",
                  "message": "The job was not acquired by Runner of type larger-runner even after multiple attempts"}
        self.assertEqual(acquisition.classify(cancelled, [larger]), "not_acquired")
        self.assertEqual(acquisition.classify(job(1, "x", "failure"), [NOT_ACQUIRED]), "not_acquired")
        self.assertEqual(acquisition.classify(job(1, "x", "failure"), [EXIT_8]), "failure")
        self.assertEqual(acquisition.classify(job(1, "x", "timed_out"), []), "failure")
        # A newer push cancels the run, whatever else its jobs say.
        self.assertEqual(acquisition.classify(cancelled, [NOT_ACQUIRED, SUPERSEDED]), "superseded")
        for conclusion in ("success", "skipped", "neutral"):
            self.assertIsNone(acquisition.classify(job(1, "x", conclusion), [NOT_ACQUIRED]))
        self.assertIsNone(acquisition.classify(job(1, "x", None, status="in_progress"), [NOT_ACQUIRED]))

    def test_annotations_are_read_only_for_jobs_that_did_not_pass(self):
        github = FakeGitHub({49956744192: NOT_ACQUIRED_RUN})
        acquisition.classify_jobs(NOT_ACQUIRED_RUN["jobs"], lambda item: acquisition.annotations(item, github.get))
        self.assertEqual(github.paths, [f"check-runs/{job_id}/annotations?per_page=100"
                                        for job_id in (153981818610, 153981818614, 153989352491)])

    def test_the_result_job_counts_only_when_it_never_got_a_runner_itself(self):
        jobs = [job(1, "CI result", "failure"), job(2, "Manual verification (all, full)", "failure"),
                job(3, RESULT_EXPRESSION, "cancelled")]
        self.assertEqual(acquisition.classify_jobs(jobs, lambda item: [EXIT_1]), groups())
        self.assertEqual(acquisition.classify_jobs(jobs[:1], lambda item: [NOT_ACQUIRED]),
                         groups(not_acquired=["CI result"]))


class RetryDecisionTests(unittest.TestCase):
    def test_retries_only_runs_whose_every_failed_job_never_got_a_runner(self):
        macos = groups(not_acquired=["macOS models (arm64, all)"])
        windows = groups(not_acquired=["Windows models"])
        cases = [
            ("push", workflow_run(), macos, [], [], True),
            ("pull request", workflow_run(event="pull_request"), macos, [], [], True),
            ("third attempt started by hand", workflow_run(run_attempt=3), macos, [], [], True),
            ("other runs busy without heavy Apple jobs", workflow_run(), windows, [], [50000000001], True),
            ("run cancelled", workflow_run(conclusion="cancelled"), macos, [], [], False),
            ("run passed", workflow_run(conclusion="success"), macos, [], [], False),
            ("manual run", workflow_run(event="workflow_dispatch"), macos, [], [], False),
            ("already the automatic re-run", workflow_run(run_attempt=2, triggering_actor={"login": acquisition.BOT}),
             macos, [], [], False),
            ("attempt limit", workflow_run(run_attempt=4), macos, [], [], False),
            ("real failure too", workflow_run(), {**macos, "failure": ["Android models"]}, [], [], False),
            ("superseded job too", workflow_run(), {**macos, "superseded": ["iOS models"]}, [], [], False),
            ("cancelled job too", workflow_run(), {**macos, "cancelled": ["iOS models"]}, [], [], False),
            ("only failures", workflow_run(), groups(failure=["macOS models (arm64, ctest)"]), [], [], False),
            ("newer run", workflow_run(), macos, [50000000002], [], False),
            ("heavy Apple run in flight", workflow_run(), macos, [], [50000000003], False),
        ]
        for label, run, found, newer, busy, expected in cases:
            with self.subTest(label):
                retry, reason = acquisition.retry_decision(run, found, newer, busy)
                self.assertEqual(retry, expected, reason)
                self.assertTrue(reason)

    def test_a_real_not_acquired_run_is_re_run_once_through_the_failed_jobs_endpoint(self):
        github = FakeGitHub({49956744192: NOT_ACQUIRED_RUN}, [workflow_run()])
        acquisition.run_retry({"workflow_run": workflow_run()}, github.get, github.post)
        self.assertEqual(github.posts, ["actions/runs/49956744192/rerun-failed-jobs"])
        self.assertIn("actions/runs/49956744192/attempts/1/jobs?per_page=100&page=1", github.paths)

        # The re-run attempt is started by the bot; when it is not acquired again it stays red.
        github = FakeGitHub({49956744192: NOT_ACQUIRED_RUN})
        rerun = workflow_run(run_attempt=2, triggering_actor={"login": acquisition.BOT})
        acquisition.run_retry({"workflow_run": rerun}, github.get, github.post)
        self.assertEqual(github.posts, [])

    def test_failed_and_superseded_runs_are_not_re_run(self):
        for run_id, run, conclusion in ((49978885718, FAILED_RUN, "failure"),
                                        (50023804459, SUPERSEDED_RUN, "cancelled")):
            with self.subTest(run_id=run_id):
                github = FakeGitHub({run_id: run})
                acquisition.run_retry({"workflow_run": workflow_run(run_id, conclusion=conclusion)},
                                      github.get, github.post)
                self.assertEqual(github.posts, [])

    def test_a_newer_run_blocks_the_re_run_but_a_title_edit_run_does_not(self):
        edit_run = {"jobs": [passed(9, EDIT_JOB), passed(10, "CI result")], "annotations": {}}
        new_push = {"jobs": [passed(11, SELECT_JOB)], "annotations": {}}
        for newer_jobs, expected in ((edit_run, ["actions/runs/49956744192/rerun-failed-jobs"]), (new_push, [])):
            with self.subTest(newer=newer_jobs["jobs"][0]["name"]):
                github = FakeGitHub({49956744192: NOT_ACQUIRED_RUN, 49956744999: newer_jobs},
                                    [workflow_run(), workflow_run(49956744999, status="in_progress", conclusion=None)])
                acquisition.run_retry({"workflow_run": workflow_run()}, github.get, github.post)
                self.assertEqual(github.posts, expected)

    def test_newer_runs_are_looked_up_last_so_a_push_during_the_scans_still_blocks_the_re_run(self):
        new_push = {"jobs": [job(11, SELECT_JOB, None, status="in_progress")], "annotations": {}}
        github = FakeGitHub({49956744192: NOT_ACQUIRED_RUN, 49956744999: new_push}, [workflow_run()])

        def push_arrives(path):
            if "status=" in path and all(run["id"] != 49956744999 for run in github.workflow_runs):
                github.workflow_runs.append(workflow_run(49956744999, status="queued", conclusion=None))

        github.before_get = push_arrives
        acquisition.run_retry({"workflow_run": workflow_run()}, github.get, github.post)
        self.assertEqual(github.posts, [], "the re-run would cancel the push in the same concurrency group")
        scans = [i for i, path in enumerate(github.paths) if "status=" in path]
        lookups = [i for i, path in enumerate(github.paths) if "branch=" in path]
        self.assertTrue(scans and lookups)
        self.assertGreater(min(lookups), max(scans))

    def test_retry_mode_fails_visibly_when_github_cannot_be_read(self):
        def broken(path):
            raise urllib.error.URLError("rate limited")

        with self.assertRaises(urllib.error.URLError):
            acquisition.run_retry({"workflow_run": workflow_run()}, broken, lambda path: self.fail(path))

    def test_a_macos_re_run_waits_for_no_one_but_yields_to_a_full_apple_run_in_flight(self):
        full_run = {"jobs": [passed(20, SELECT_JOB), job(21, "macOS full (x86_64, intel)", None, status="queued")],
                    "annotations": {}}
        models_run = {"jobs": [passed(30, SELECT_JOB), job(31, "macOS models (arm64, all)", None, status="queued")],
                      "annotations": {}}
        for other, expected in ((full_run, []), (models_run, ["actions/runs/49956744192/rerun-failed-jobs"])):
            with self.subTest(other=other["jobs"][1]["name"]):
                other_run = workflow_run(50100000000, event="pull_request", head_branch="feature/x",
                                         status="in_progress", conclusion=None)
                github = FakeGitHub({49956744192: NOT_ACQUIRED_RUN, 50100000000: other}, [workflow_run(), other_run])
                acquisition.run_retry({"workflow_run": workflow_run()}, github.get, github.post)
                self.assertEqual(github.posts, expected)


class SummaryTests(unittest.TestCase):
    ENV = {"GITHUB_RUN_ID": "49956744192", "GITHUB_RUN_ATTEMPT": "1", "GITHUB_EVENT_NAME": "push",
           "GITHUB_TRIGGERING_ACTOR": "dancancer"}

    def summarize(self, run, env=None):
        # In the result job the result job itself is still running.
        jobs = [item if item["name"] != "CI result" else job(item["id"], "CI result", None, status="in_progress")
                for item in run["jobs"]]
        github = FakeGitHub({49956744192: {**run, "jobs": jobs}})
        output = io.StringIO()
        with tempfile.TemporaryDirectory() as temporary, contextlib.redirect_stdout(output):
            summary_file = Path(temporary, "summary.md")
            with mock.patch.dict(os.environ, {"GITHUB_STEP_SUMMARY": str(summary_file)}):
                code = acquisition.run_summary({**self.ENV, **(env or {})}, github.get)
            written = summary_file.read_text(encoding="utf-8") if summary_file.exists() else ""
        return code, output.getvalue(), written

    def test_not_acquired_jobs_are_listed_apart_from_failures(self):
        mixed = {"jobs": [*NOT_ACQUIRED_RUN["jobs"][:-2], job(40, "Android models", "failure"),
                          NOT_ACQUIRED_RUN["jobs"][-2], NOT_ACQUIRED_RUN["jobs"][-1]],
                 "annotations": {**NOT_ACQUIRED_RUN["annotations"], 40: [EXIT_1]}}
        code, output, written = self.summarize(mixed)
        self.assertEqual(code, 0)
        self.assertIn("::error title=not acquired by a runner (infrastructure)::macOS models (arm64, all) "
                      "never got a hosted runner, so it ran no checks", output)
        self.assertNotIn("::error title=not acquired by a runner (infrastructure)::Android models", output)
        sections = written.split("**")
        not_acquired = sections[sections.index(acquisition.CATEGORIES[0][1]) + 1]
        failed = sections[sections.index("Failed") + 1]
        self.assertIn("(infrastructure)", acquisition.CATEGORIES[0][1])
        self.assertIn("- macOS models (arm64, all)", not_acquired)
        self.assertNotIn("Android models", not_acquired)
        self.assertEqual(failed.split(), ["-", "Android", "models"])
        self.assertIn("Other jobs did not pass either, so nothing is re-run automatically", written)

    def test_the_summary_promises_no_re_run_it_cannot_know_about(self):
        _, _, written = self.summarize(NOT_ACQUIRED_RUN)
        self.assertIn("may re-run these jobs once", written)
        self.assertIn("another run's macOS/iOS full job holds the hosted Apple runners", written)
        self.assertNotIn(" will ", written)
        with tempfile.TemporaryDirectory() as temporary:
            event = Path(temporary, "event.json")
            for head_repository, expected in (("someone/RawLab", "Pull requests from forks are not re-run automatically"),
                                              ("dancancer/RawLab", "may re-run these jobs once")):
                with self.subTest(head_repository=head_repository):
                    event.write_text(json.dumps({"pull_request": {"head": {"repo": {"full_name": head_repository}}}}),
                                     encoding="utf-8")
                    _, _, written = self.summarize(NOT_ACQUIRED_RUN, {
                        "GITHUB_EVENT_NAME": "pull_request", "GITHUB_EVENT_PATH": str(event),
                        "GITHUB_REPOSITORY": "dancancer/RawLab"})
                    self.assertIn(expected, written)

    def test_the_summary_says_when_no_automatic_re_run_follows(self):
        _, _, written = self.summarize(NOT_ACQUIRED_RUN, {"GITHUB_RUN_ATTEMPT": "2",
                                                          "GITHUB_TRIGGERING_ACTOR": acquisition.BOT})
        self.assertIn("already is the automatic re-run", written)
        _, _, written = self.summarize(NOT_ACQUIRED_RUN, {"GITHUB_EVENT_NAME": "workflow_dispatch"})
        self.assertIn("workflow_dispatch runs are not re-run automatically", written)

    def test_failed_runs_report_no_infrastructure_problem(self):
        code, output, written = self.summarize(FAILED_RUN)
        self.assertEqual(code, 0)
        self.assertNotIn("not acquired", output)
        self.assertNotIn("Not acquired", written)
        self.assertIn("**Failed**\n\n- macOS models (arm64, ctest)", written)
        code, output, written = self.summarize({"jobs": PASSING_JOBS, "annotations": {}})
        self.assertEqual((code, written), (0, ""))
        self.assertIn("Every finished job passed or was skipped.", output)

    def test_a_failed_lookup_only_warns(self):
        def broken(path):
            raise urllib.error.URLError("rate limited")

        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertEqual(acquisition.run_summary(self.ENV, broken), 0)
        self.assertIn("::warning::Could not classify", output.getvalue())

    def test_the_summary_always_exits_0(self):
        def incomplete(path):
            raise http.client.IncompleteRead(b"{")

        def odd_payload(path):
            return {"jobs": ["not a job"]}

        cases = [("incomplete read", incomplete, {}), ("odd payload", odd_payload, {}),
                 ("unreadable event", FakeGitHub({49956744192: NOT_ACQUIRED_RUN}).get,
                  {"GITHUB_EVENT_NAME": "pull_request", "GITHUB_EVENT_PATH": "/nonexistent/event.json"}),
                 ("odd attempt", FakeGitHub({49956744192: NOT_ACQUIRED_RUN}).get, {"GITHUB_RUN_ATTEMPT": "first"})]
        for label, get, env in cases:
            with self.subTest(label):
                output = io.StringIO()
                with contextlib.redirect_stdout(output):
                    self.assertEqual(acquisition.run_summary({**self.ENV, **env}, get), 0)
                self.assertIn("::warning::Could not classify", output.getvalue())

    def test_the_script_runs_from_a_sparse_scripts_ci_checkout(self):
        completed = subprocess.run([sys.executable, str(SCRIPT), "--help"], capture_output=True, text=True,
                                   cwd=SCRIPT.parents[2], check=False)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertIn("{summary,retry}", completed.stdout)


if __name__ == "__main__":
    unittest.main()
