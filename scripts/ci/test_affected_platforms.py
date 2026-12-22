import importlib.util
import contextlib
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
import urllib.parse
import zipfile


ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("affected_platforms", Path(__file__).with_name("affected_platforms.py"))
selection = importlib.util.module_from_spec(spec)
spec.loader.exec_module(selection)
EVERY = set(selection.PLATFORMS)


def pull(base="development", head="feature/x", draft=False, external=False, action=None, changes=None):
    event = {"pull_request": {"base": {"ref": base}, "head": {"ref": head}, "draft": draft}}
    if action is not None:
        event["action"] = action
    if changes is not None:
        event["changes"] = changes
    if external:
        event["pull_request"]["base"]["repo"] = {"full_name": "dancancer/RawLab"}
        event["pull_request"]["head"]["repo"] = {"full_name": "contributor/RawLab"}
    return event


def unavailable(*_):
    raise AssertionError("This event must not inspect history")


class ClassificationTests(unittest.TestCase):
    def test_client_directories_select_only_their_platform(self):
        for path, expected in (("RawLab/RawLab/Views/Editor.swift", {"ios"}),
                               ("RawLabMac/Sources/Editor/Model/EditorModel.swift", {"macos"}),
                               ("RawLabMac/build.sh", {"macos"}),
                               ("RawLabWindows/README.md", {"windows"}),
                               ("RawLabWindows/Directory.Build.props", {"windows"}),
                               ("RawLabWindows/.editorconfig", {"windows"}),
                               ("RawLabWindows/RawLabWindows.sln", {"windows"}),
                               ("global.json", {"windows"}),
                               ("RawLabAndroid/app/build.gradle.kts", {"android"})):
            with self.subTest(path=path):
                self.assertEqual(selection.platforms_for(path), expected)

    def test_files_other_clients_consume_select_them_too(self):
        for path in ("RawLabMac/Resources/FilmIcons/acros.png", "RawLabMac/Resources/Licenses/stb-MIT-LICENSE.txt",
                     "docs/reference/licensing.md", "lutools/docs/edit-json-v1.schema.json",
                     "lutools/docs/edit-json-v15.schema.json", "lutools/third_party/nikon_he/README.md",
                     "lutools/x3f-bridge/licenses/zune-core-0.4.12-LICENSE.md",
                     ".gitattributes", "LICENSE", "LICENSE-ALIYUN-RUM-EXCEPTION",
                     "LICENSE-RAWLAB-ANALOG-EXCEPTION"):
            with self.subTest(path=path):
                self.assertEqual(selection.platforms_for(path), EVERY)
        self.assertEqual(selection.platforms_for("lutools/platform/ios/ThirdPartyNotices.md"), {"ios"})
        self.assertEqual(selection.platforms_for("RawLabMac/tests/DCPTestFixtures.swift"), {"macos", "ios"})
        self.assertEqual(selection.platforms_for("RawLabMac/tests/ax-gate.sh"), {"macos", "ios"})

    def test_shared_code_tooling_and_ci_workflows_select_every_platform(self):
        for path in ("lutools/src/codecs/raw/raw_processor.cpp", "Shared/LookLibrary.swift",
                     "Shared/version.json", "scripts/version/generate.py",
                     "scripts/ci/native_cache.py", ".github/workflows/ci.yml",
                     ".github/workflows/pr-cache-cleanup.yml", ".github/actionlint.yaml",
                     "tests/test_localization.py"):
            with self.subTest(path=path):
                self.assertEqual(selection.platforms_for(path), EVERY)

    def test_documentation_bookkeeping_and_unclassified_select_no_platform(self):
        for path in ("docs/process/ci.md", "docs/luts/source-audit-2026-10-16.json",
                     "README.md", "CHANGELOG.md", "DESIGN.md", "PRODUCT.md", ".gitignore",
                     ".dsh-kanban.json", "AGENTS.md", "RawLab/AGENTS.md", "lutools/AGENTS.md", "CLAUDE.md",
                     ".impeccable/design.json",
                     "experiments/hamada-neural/runs/a.cube",
                     "tools/camera-transfer/cmd/rawlab-camera/main.go",
                     "tools/mcp/README.md",
                     ".github/PULL_REQUEST_TEMPLATE.md",
                     ".github/ISSUE_TEMPLATE/bug.yml",
                     "lutools/README.md", "lutools/PROJECT_SUMMARY.md", "lutools/docs/color-contract.md",
                     "lutools/platform/ios/README.md",
                     "lutools/tools/dualdn/README.md", "lutools/x3f-bridge/README.md",
                     "lutools/x3f-bridge/vendor/x3f-sys/RAWLAB.md",
                     "lutools/x3f-bridge/vendor/x3f-sys/README.md",
                     "lutools/tests/fixtures/README.md", "lutools/tests/fixtures/hdr/README.md",
                     "lutools/tests/hdr_codec/README.md", "pyproject.toml",
                     "new-top-level/file", "notes.txt"):
            with self.subTest(path=path):
                self.assertEqual(selection.platforms_for(path), set())

    def test_other_clients_only_consume_classified_mac_files(self):
        consumers = {"RawLabMac/": ("RawLab/", "RawLabWindows/", "RawLabAndroid/", "lutools/platform/ios/")}
        listed = subprocess.check_output(["git", "grep", "-lE", r"RawLabMac/[A-Za-z]",
                                          "--", *consumers["RawLabMac/"]], cwd=ROOT, text=True).split()
        references = subprocess.check_output(["git", "grep", "-hoE", r"RawLabMac/[A-Za-z][A-Za-z0-9_./-]*",
                                              "--", *listed], cwd=ROOT, text=True).split()
        for reference in sorted(set(references)):
            with self.subTest(reference=reference):
                self.assertTrue(f"{reference.rstrip('/')}/".startswith(selection.SHARED_MAC_PREFIXES)
                                or reference in selection.MAC_AND_IOS_FILES, reference)


class SelectionTests(unittest.TestCase):
    def test_manual_platform_and_group_are_explicit(self):
        for platform in ("all", *selection.PLATFORMS):
            for checks in selection.CHECK_GROUPS:
                event = {"inputs": {"platform": platform, "checks": checks}}
                result = selection.select("workflow_dispatch", event, "s", unavailable, unavailable)
                chosen = set() if checks == "contracts" else EVERY if platform == "all" else {platform}
                self.assertEqual(result[:3], (chosen, checks == "full", False))
                config = selection.configuration("workflow_dispatch", event)
                self.assertEqual(config["mode"], "manual")
                self.assertEqual(config["contracts"], checks == "contracts" or (platform == "all" and checks == "full"))
        for inputs in ({"platform": "typo"}, {"checks": "ui"}, {"checks": ""}):
            with self.assertRaises(ValueError):
                selection.configuration("workflow_dispatch", {"inputs": inputs})

    def test_ordinary_events_are_models_and_release_prs_are_full(self):
        for event_name, event in (("pull_request", pull()), ("push", {})):
            self.assertEqual(selection.configuration(event_name, event)["checks"], "models")
        for base, head in (("main", "release/1.0"), ("development", "hotfix/crash"), ("release/1.0", "fix/x")):
            self.assertEqual(selection.configuration("pull_request", pull(base, head))["checks"], "full")

    def test_pull_requests_select_changed_platforms_and_reuse_caches(self):
        files = {"HEAD^1": ["RawLab/RawLab/App.swift", "docs/process/ci.md"]}
        platforms, cold, draft, _ = selection.select("pull_request", pull(), "s", files.__getitem__, unavailable)
        self.assertEqual((platforms, cold, draft), ({"ios"}, False, False))

    def test_apple_spm_files_select_macos_and_ios(self):
        for path in ("Package.swift", "tests/RawLabKitTests/HDRTransferTests.swift"):
            with self.subTest(path=path):
                self.assertEqual(selection.affected([path]), {"macos", "ios"})

    def test_docs_and_bookkeeping_pull_request_runs_only_contracts(self):
        files = {"HEAD^1": [
            ".dsh-kanban.json",
            "docs/process/ci.md",
            "lutools/README.md",
            "experiments/hamada-neural/runs/a.cube",
            "tools/mcp/README.md",
            "pyproject.toml",
            "new-top-level/notes.txt",
        ]}
        platforms, cold, draft, _ = selection.select("pull_request", pull(), "s", files.__getitem__, unavailable)
        config = selection.configuration("pull_request", pull())
        self.assertEqual((platforms, cold, draft), (set(), False, False))
        self.assertTrue(config["contracts"])
        needs = VerifyTests().needs(platforms, dict.fromkeys(selection.PLATFORMS, "skipped"))
        self.assertEqual(selection.verify(needs), [])

    def test_drafts_defer_platform_checks(self):
        platforms, _, draft, _ = selection.select("pull_request", pull(draft=True), "s", unavailable, unavailable)
        self.assertEqual((platforms, draft), (set(), True))

    def test_edited_pull_request_reselects_only_when_base_changed(self):
        self.assertTrue(selection.is_description_edit("pull_request", pull(action="edited", changes={"title": {"from": "old"}})))

        to_main = pull(base="main", action="edited", changes={"base": {"ref": {"from": "development"}}})
        self.assertEqual(
            selection.select("pull_request", to_main, "s", unavailable, unavailable)[:3],
            (EVERY, False, False),
        )
        self.assertEqual(selection.configuration("pull_request", to_main)["checks"], "full")

        files = {"HEAD^1": ["RawLab/RawLab/App.swift"]}
        to_dev = pull(base="development", action="edited", changes={"base": {"ref": {"from": "release/0.10.0"}}})
        self.assertEqual(
            selection.select("pull_request", to_dev, "s", files.__getitem__, unavailable)[:3],
            ({"ios"}, False, False),
        )
        self.assertEqual(selection.configuration("pull_request", to_dev)["checks"], "models")

        ext_to_main = pull(base="main", external=True, action="edited", changes={"base": {"ref": {"from": "development"}}})
        self.assertEqual(selection.configuration("pull_request", ext_to_main)["checks"], "models")

    def test_release_and_hotfix_pull_requests_run_full_with_exact_cache(self):
        for base, head in (("main", "release/0.9.0"), ("main", "hotfix/crash"),
                           ("development", "release/0.9.0"), ("release/0.9.0", "fix/x")):
            with self.subTest(base=base, head=head):
                event = pull(base, head)
                result = selection.select("pull_request", event, "s", unavailable, unavailable)
                self.assertEqual(result[:3], (EVERY, False, False))
                self.assertEqual(selection.configuration("pull_request", event)["checks"], "full")

    def test_external_branch_names_never_trigger_a_release_full_build(self):
        for base, head in (("main", "hotfix/crash"), ("development", "release/0.9.0")):
            with self.subTest(base=base, head=head):
                external = selection.configuration("pull_request", pull(base, head, external=True))
                internal = selection.configuration("pull_request", pull(base, head))
                self.assertEqual(external["checks"], "models")
                self.assertEqual(internal["checks"], "full")

    def test_fork_pull_requests_select_the_same_hosted_platforms(self):
        for path in ("Shared/RawLabKit/AdjustmentTransfer.swift", "RawLab/RawLab/App.swift", "RawLabMac/build.sh"):
            with self.subTest(path=path):
                files = {"HEAD^1": [path]}
                internal, _, _, _ = selection.select("pull_request", pull(), "s", files.__getitem__, unavailable)
                external, cold, _, _ = selection.select("pull_request", pull(external=True), "s", files.__getitem__, unavailable)
                self.assertEqual(external, internal)
                self.assertEqual(external, selection.affected([path]))
                self.assertFalse(cold)

    def test_fork_pull_request_leaves_a_consistent_verify_result(self):
        files = {"HEAD^1": ["Shared/RawLabKit/AdjustmentTransfer.swift"]}
        platforms, _, _, _ = selection.select("pull_request", pull(external=True), "s", files.__getitem__, unavailable)
        self.assertEqual(platforms, EVERY - {"linux"})
        results = {platform: "success" if platform in platforms else "skipped" for platform in selection.PLATFORMS}
        needs = VerifyTests().needs(platforms, results)
        self.assertEqual(selection.verify(needs), [])
        for platform in ("macos", "ios"):
            needs[platform]["result"] = "skipped"
            self.assertTrue(selection.verify(needs), "a selected hosted Apple check must not silently skip")
            needs[platform]["result"] = "success"

    def test_pushes_compare_with_the_last_successful_push_run(self):
        seen = []
        def files(base):
            seen.append(base)
            return ["RawLabAndroid/app/src/main/A.kt"]
        result = selection.select("push", {}, "new", files, {"push": "verified"}.get)
        self.assertEqual(result[:3], ({"android"}, False, False))
        self.assertEqual(seen, ["verified"])

    def test_missing_history_runs_every_platform(self):
        def broken(_):
            raise subprocess.CalledProcessError(128, "git fetch")
        for files, last in ((broken, {"push": "old"}.get), (unavailable, {}.get)):
            with self.subTest(files=files):
                self.assertEqual(selection.select("push", {}, "s", files, last)[0], EVERY)
        self.assertEqual(selection.select("pull_request", pull(), "s", broken, unavailable)[0], EVERY)

    def test_no_scheduled_full_run_and_manual_defaults_to_models(self):
        with self.assertRaises(ValueError):
            selection.select("schedule", {}, "s", unavailable, unavailable)
        self.assertEqual(selection.select("workflow_dispatch", {}, "s", unavailable, unavailable)[:2], (EVERY, False))
        manual_full = {"inputs": {"platform": "all", "checks": "full"}}
        self.assertEqual(selection.select("workflow_dispatch", manual_full, "s", unavailable, unavailable)[:3], (EVERY, True, False))

    def test_mac_matrix_preserves_native_architectures_on_hosted_runners(self):
        for checks in selection.CHECK_GROUPS:
            rows = selection.macos_matrix(checks)
            self.assertEqual(rows[0], {"runner": "macos-26", "arch": "arm64", "jobs": "2", "suite": "all"})
            for row in rows[1:]:
                if row["suite"] == "ctest":
                    self.assertEqual(row, {**rows[0], "suite": "ctest"})
                    continue
                self.assertEqual(row["runner"], "macos-26-intel")
                self.assertEqual(row["arch"], "x86_64")
                self.assertEqual(row["jobs"], "4")

    def test_mac_matrix_runs_models_once_and_builds_once_per_architecture(self):
        self.assertEqual([(r["arch"], r["suite"]) for r in selection.macos_matrix("models")], [("arm64", "all")])
        self.assertEqual([(r["arch"], r["suite"]) for r in selection.macos_matrix("build")], [("arm64", "all"), ("x86_64", "build")])
        self.assertEqual([(r["arch"], r["suite"]) for r in selection.macos_matrix("native")],
            [("arm64", "all"), ("x86_64", "core"), ("x86_64", "agent"), ("x86_64", "render")])
        self.assertEqual([(r["arch"], r["suite"]) for r in selection.macos_matrix("full")],
            [("arm64", "all"), ("arm64", "ctest"), ("x86_64", "intel")])


class WindowsSchedulingTests(unittest.TestCase):
    def test_every_windows_group_uses_hosted_windows(self):
        for event in ("pull_request", "push", "workflow_dispatch"):
            for cold in (False, True):
                for checks in selection.CHECK_GROUPS:
                    with self.subTest(event=event, cold=cold, checks=checks):
                        self.assertEqual(selection.windows_runner(event, cold, checks), "windows-2022")

    def test_selection_cli_emits_a_json_runner_for_the_workflow(self):
        for event_name, event, want in (
            ("pull_request", pull(), "windows-2022"),
            ("pull_request", pull("main", "release/0.9.0"),
             "windows-2022"),
            ("workflow_dispatch", {}, "windows-2022"),
            ("workflow_dispatch", {"inputs": {"platform": "windows", "checks": "full"}},
             "windows-2022"),
        ):
            with self.subTest(event=event_name, payload=event), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                payload, output = root / "event.json", root / "output"
                payload.write_text(json.dumps(event))
                result = subprocess.run(
                    [os.sys.executable, str(ROOT / "scripts/ci/affected_platforms.py"), "select"],
                    cwd=ROOT, env={**os.environ, "GITHUB_EVENT_NAME": event_name,
                                   "GITHUB_EVENT_PATH": str(payload), "GITHUB_OUTPUT": str(output),
                                   "GITHUB_SHA": "current", "GITHUB_STEP_SUMMARY": ""},
                    capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                values = dict(line.split("=", 1) for line in output.read_text().splitlines())
                self.assertIn("windows_runner", values)
                self.assertEqual(json.loads(values["windows_runner"]), want)
                self.assertEqual(json.loads(values["linux_runner"]), "ubuntu-24.04")
                self.assertEqual(values["mode"], "manual" if event_name == "workflow_dispatch" else "automatic")
                config = selection.configuration(event_name, event)
                self.assertEqual(values["checks"], config["checks"])
                self.assertEqual(values["build"], "false" if config["checks"] == "models" else "true")
                self.assertEqual(values["models"], "true")


class DescriptionEditTests(unittest.TestCase):
    @staticmethod
    def workflow_run(run_id, status, *jobs, conclusion=None):
        return ({"id": run_id, "status": status, "conclusion": conclusion},
                [{"name": name, "status": job_status, "conclusion": job_conclusion}
                 for name, job_status, job_conclusion in jobs])

    def reference(self, *runs, own_id=100):
        jobs = {run["id"]: run_jobs for run, run_jobs in runs}
        return selection.edit_reference([run for run, _ in runs], lambda run: jobs[run["id"]], own_id)

    SELECTED = (selection.SELECT_JOB, "completed", "success")
    EDIT = (selection.EDIT_JOB, "completed", "success")

    def test_only_title_and_body_edits_reuse_the_head_result(self):
        self.assertTrue(selection.is_description_edit("pull_request", pull(action="edited", changes={"body": {"from": ""}})))
        self.assertFalse(selection.is_description_edit(
            "pull_request", pull(action="edited", changes={"base": {"ref": {"from": "development"}}})))
        self.assertFalse(selection.is_description_edit("pull_request", pull(action="synchronize")))
        self.assertFalse(selection.is_description_edit("push", {}))

    def test_edit_after_a_passing_run_reports_that_result(self):
        for conclusion in ("success", "failure", "cancelled"):
            with self.subTest(conclusion=conclusion):
                automatic = self.workflow_run(10, "completed", self.SELECTED, (selection.RESULT_JOB, "completed", conclusion))
                earlier_edit = self.workflow_run(11, "completed", self.EDIT, (selection.RESULT_JOB, "completed", "success"))
                pre_change_edit = self.workflow_run(12, "completed", (selection.SELECT_JOB, "completed", "skipped"))
                self.assertEqual(self.reference(automatic, earlier_edit, pre_change_edit), conclusion)

    def test_edit_waits_while_the_automatic_run_is_unfinished(self):
        not_started = self.workflow_run(10, "queued")
        running = self.workflow_run(10, "in_progress", self.SELECTED, ("Android models", "in_progress", None))
        for automatic in (not_started, running):
            with self.subTest(jobs=len(automatic[1])):
                self.assertIsNone(self.reference(automatic))

    def test_newest_automatic_run_decides_even_after_an_older_pass(self):
        older_pass = self.workflow_run(10, "completed", self.SELECTED, (selection.RESULT_JOB, "completed", "success"))
        base_change = self.workflow_run(20, "in_progress", self.SELECTED)
        self.assertIsNone(self.reference(older_pass, base_change))
        failed = self.workflow_run(20, "completed", self.SELECTED, (selection.RESULT_JOB, "completed", "failure"))
        self.assertEqual(self.reference(older_pass, failed), "failure")

    def test_missing_or_never_reported_results_are_not_a_pass(self):
        draft_run = self.workflow_run(10, "completed", self.SELECTED)
        self.assertEqual(self.reference(draft_run), "missing")
        self.assertEqual(self.reference(), "missing")
        cancelled_before_start = self.workflow_run(11, "completed", conclusion="cancelled")
        self.assertEqual(self.reference(cancelled_before_start), "missing")
        later_run = self.workflow_run(150, "completed", self.SELECTED, (selection.RESULT_JOB, "completed", "success"))
        self.assertEqual(self.reference(later_run), "missing")

    UNNAMED = ("${{ github.event_name == 'pull_request' && 'x' || 'y' }}", "completed", "cancelled")

    def test_superseded_runs_cancelled_before_start_are_passed_over(self):
        older_pass = self.workflow_run(10, "completed", self.SELECTED, (selection.RESULT_JOB, "completed", "success"))
        for jobs in ((), (self.UNNAMED,)):
            with self.subTest(jobs=len(jobs)):
                cancelled = self.workflow_run(20, "completed", *jobs, conclusion="cancelled")
                self.assertEqual(self.reference(older_pass, cancelled), "success")

    def test_runs_that_never_started_otherwise_fail_closed(self):
        older_pass = self.workflow_run(10, "completed", self.SELECTED, (selection.RESULT_JOB, "completed", "success"))
        for conclusion, expected in (("action_required", "not started (action_required)"),
                                     ("startup_failure", "not started (startup_failure)"),
                                     ("stale", "not started (stale)"), (None, "not started (None)"),
                                     ("success", "not started (success)")):
            for jobs in ((), (self.UNNAMED[:2] + (conclusion,),)):
                with self.subTest(conclusion=conclusion, jobs=len(jobs)):
                    never_ran = self.workflow_run(20, "completed", *jobs, conclusion=conclusion)
                    self.assertEqual(self.reference(older_pass, never_ran), expected)
        unnamed_running = self.workflow_run(20, "in_progress", (self.UNNAMED[0], "queued", None))
        self.assertIsNone(self.reference(older_pass, unnamed_running))

    def needs(self, reference, **results):
        outputs = {platform: "false" for platform in selection.PLATFORMS}
        outputs.update(mode="edit", contracts="false", reference=reference)
        jobs = {"changes": "success", "contracts": "skipped", "windows-batch-selection": "skipped",
                **{platform: "skipped" for platform in selection.PLATFORMS}, **results}
        return {job: {"result": result, **({"outputs": outputs} if job == "changes" else {})}
                for job, result in jobs.items()}

    def test_edit_gate_passes_only_on_the_reused_success(self):
        self.assertEqual(selection.verify(self.needs("success")), [])
        for reference in ("failure", "cancelled", "missing", "still pending", ""):
            with self.subTest(reference=reference):
                self.assertTrue(selection.verify(self.needs(reference)))
        self.assertTrue(selection.verify(self.needs("success", android="success")))
        self.assertTrue(selection.verify(self.needs("success", changes="failure")))


class EditPollingTests(unittest.TestCase):
    PULL = {"number": 42, "head": {"sha": "abc", "ref": "feature/x"}}

    def api(self, runs, jobs, error=None):
        calls = []
        def get(path):
            calls.append(path)
            if error:
                raise error
            if "/jobs" in path:
                run_id = int(path.split("actions/runs/")[1].split("/")[0])
                return {"jobs": jobs(run_id) if callable(jobs) else jobs[run_id]}
            return {"workflow_runs": runs() if callable(runs) else runs}
        return get, calls

    def clock(self):
        now = [0.0]
        return (lambda: now[0]), (lambda seconds: now.__setitem__(0, now[0] + seconds))

    def poll(self, get, limit_minutes=10):
        clock, sleep = self.clock()
        with contextlib.redirect_stdout(io.StringIO()):
            return selection.github_edit_reference(self.PULL, 100, "ci.yml", get=get, clock=clock, sleep=sleep,
                                                   limit_minutes=limit_minutes)

    @staticmethod
    def workflow_run(run_id, status="completed", conclusion="success", pulls=(42,), branch="feature/x", attempt=1):
        return {"id": run_id, "status": status, "conclusion": conclusion, "run_attempt": attempt,
                "pull_requests": [{"number": number} for number in pulls], "head_branch": branch}

    @staticmethod
    def jobs(result):
        return [{"name": selection.SELECT_JOB, "status": "completed", "conclusion": "success"},
                {"name": selection.RESULT_JOB, "status": "completed", "conclusion": result}]

    def test_only_runs_of_this_pull_request_count(self):
        runs = [self.workflow_run(10), self.workflow_run(20, pulls=(7,)), self.workflow_run(30, pulls=(), branch="contributor:other")]
        jobs = {10: self.jobs("failure"), 20: self.jobs("success"), 30: self.jobs("success")}
        self.assertEqual(self.poll(self.api(runs, jobs)[0]), "failure")
        fork_run = [self.workflow_run(10), self.workflow_run(30, pulls=())]
        self.assertEqual(self.poll(self.api(fork_run, {10: self.jobs("failure"), 30: self.jobs("success")})[0]), "success")

    def test_lookup_errors_and_timeouts_never_pass(self):
        import urllib.error
        failing, calls = self.api([], {}, error=urllib.error.URLError("unreachable"))
        self.assertEqual(self.poll(failing), "still pending")
        self.assertGreater(len(calls), 1)
        running = [self.workflow_run(10, status="in_progress", conclusion=None)]
        pending, _ = self.api(running, {10: [{"name": selection.SELECT_JOB, "status": "completed", "conclusion": "success"}]})
        self.assertEqual(self.poll(pending), "still pending")

    def test_a_transient_error_is_retried(self):
        outcomes = [urllib_error(), None]
        def get(path):
            if outcomes and outcomes.pop(0):
                raise urllib_error()
            if "/jobs" in path:
                return {"jobs": self.jobs("success")}
            return {"workflow_runs": [self.workflow_run(10)]}
        self.assertEqual(self.poll(get), "success")

    def test_a_rerun_attempt_is_fetched_again(self):
        rounds = []
        def runs():
            rounds.append(None)
            rerun = len(rounds) > 2
            return [self.workflow_run(10, status="in_progress", conclusion=None),
                    self.workflow_run(11, conclusion="success" if rerun else "cancelled", attempt=2 if rerun else 1)]
        def jobs(run_id):
            if run_id == 10:
                return self.jobs("failure")[:1]
            return self.jobs("success") if len(rounds) > 2 else []
        get, calls = self.api(runs, jobs)
        self.assertEqual(self.poll(get), "success")
        self.assertEqual(len([path for path in calls if "runs/11/jobs" in path]), 2)

    def test_requests_do_not_grow_with_earlier_edits(self):
        edits = 7
        rounds = []
        def runs():
            rounds.append(None)
            done = len(rounds) > 20
            automatic = self.workflow_run(10, status="completed" if done else "in_progress", conclusion="success" if done else None)
            return [automatic] + [self.workflow_run(11 + index, conclusion="cancelled") for index in range(edits)]
        def jobs(run_id):
            if run_id != 10:
                return [{"name": selection.EDIT_JOB, "status": "completed", "conclusion": "cancelled"}]
            return self.jobs("success") if len(rounds) > 20 else self.jobs("success")[:1]
        get, calls = self.api(runs, jobs)
        self.assertEqual(self.poll(get, limit_minutes=60), "success")
        job_calls = [path for path in calls if "/jobs" in path]
        self.assertEqual(len(job_calls), edits + len(rounds))
        self.assertEqual(len(calls), edits + 2 * len(rounds))


def urllib_error():
    import urllib.error
    return urllib.error.URLError("transient")


class EditPollingDefaultTransportTests(unittest.TestCase):
    PULL = EditPollingTests.PULL
    TOKEN = "fake-token-for-tests"
    ENV = {"GITHUB_API_URL": "https://ghe.example.test/api/v3", "GITHUB_REPOSITORY": "o/r", "GITHUB_TOKEN": TOKEN}

    def poll(self, urlopen, env=None):
        now = [0.0]
        stdout = io.StringIO()
        with mock.patch.dict(os.environ, env or self.ENV, clear=True), \
                mock.patch.object(selection.urllib.request, "urlopen", urlopen), \
                contextlib.redirect_stdout(stdout):
            result = selection.github_edit_reference(
                self.PULL, 100, "ci.yml", clock=lambda: now[0],
                sleep=lambda seconds: now.__setitem__(0, now[0] + seconds), limit_minutes=10)
        self.assertNotIn(self.TOKEN, stdout.getvalue())
        return result

    def api(self, jobs_result="failure"):
        requests = []
        def urlopen(request, timeout=None):
            requests.append((request, timeout))
            path = urllib.parse.urlsplit(request.full_url).path
            if path.endswith("/jobs"):
                payload = {"jobs": EditPollingTests.jobs(jobs_result)}
            else:
                payload = {"workflow_runs": [EditPollingTests.workflow_run(10)]}
            return io.BytesIO(json.dumps(payload).encode())
        return urlopen, requests

    def test_default_client_calls_the_repository_actions_api_with_the_environment_token(self):
        urlopen, requests = self.api("failure")
        self.assertEqual(self.poll(urlopen), "failure")
        self.assertEqual(len(requests), 2)
        for request, timeout in requests:
            self.assertEqual(request.get_method(), "GET")
            self.assertEqual(request.get_header("Authorization"), f"Bearer {self.TOKEN}")
            self.assertEqual(request.get_header("Accept"), "application/vnd.github+json")
            self.assertTrue(timeout and timeout > 0, "a GitHub request must not wait forever")
        runs, jobs = (urllib.parse.urlsplit(request.full_url) for request, _ in requests)
        self.assertEqual((runs.scheme, runs.netloc, runs.path),
                         ("https", "ghe.example.test", "/api/v3/repos/o/r/actions/workflows/ci.yml/runs"))
        self.assertEqual(urllib.parse.parse_qs(runs.query),
                         {"head_sha": ["abc"], "event": ["pull_request"], "per_page": ["100"]})
        self.assertEqual((jobs.netloc, jobs.path), ("ghe.example.test", "/api/v3/repos/o/r/actions/runs/10/jobs"))
        self.assertEqual(urllib.parse.parse_qs(jobs.query), {"per_page": ["100"]})

    def test_default_client_uses_the_public_api_without_an_override(self):
        urlopen, requests = self.api("success")
        env = {key: value for key, value in self.ENV.items() if key != "GITHUB_API_URL"}
        self.assertEqual(self.poll(urlopen, env), "success")
        self.assertEqual({urllib.parse.urlsplit(request.full_url)[:2] for request, _ in requests},
                         {("https", "api.github.com")})
        self.assertTrue(all(urllib.parse.urlsplit(request.full_url).path.startswith("/repos/o/r/actions/")
                            for request, _ in requests))

    def test_http_transport_and_decoding_errors_fail_closed(self):
        import urllib.error
        url = "https://ghe.example.test/api/v3/repos/o/r/actions/workflows/ci.yml/runs"
        failures = {
            "http 401": urllib.error.HTTPError(url, 401, "Bad credentials", {}, None),
            "http 503": urllib.error.HTTPError(url, 503, "Service Unavailable", {}, None),
            "transport": urllib.error.URLError("connection refused"),
            "timeout": TimeoutError("timed out"),
        }
        for label, error in failures.items():
            with self.subTest(label):
                calls = []
                def urlopen(request, timeout=None, error=error):
                    calls.append(request)
                    raise error
                self.assertEqual(self.poll(urlopen), "still pending")
                self.assertGreater(len(calls), 1, "a failed lookup is retried until the deadline")
        with self.subTest("not json"):
            self.assertEqual(self.poll(lambda request, timeout=None: io.BytesIO(b"<html>rate limited</html>")),
                             "still pending")


class EditSelectionOutputTests(unittest.TestCase):
    def outputs(self, event, reference="success"):
        with tempfile.TemporaryDirectory() as directory:
            event_path, output_path = Path(directory, "event.json"), Path(directory, "output")
            event_path.write_text(json.dumps(event))
            env = {"GITHUB_EVENT_NAME": "pull_request", "GITHUB_EVENT_PATH": str(event_path),
                   "GITHUB_OUTPUT": str(output_path), "GITHUB_RUN_ID": "100", "GITHUB_SHA": "m",
                   "GITHUB_WORKFLOW_REF": "o/r/.github/workflows/ci.yml@refs/pull/1/merge"}
            calls = []
            def lookup(pull, own_id, workflow):
                calls.append((own_id, workflow))
                return reference
            original, argv, saved = selection.github_edit_reference, sys.argv, {k: os.environ.get(k) for k in env}
            selection.github_edit_reference, sys.argv = lookup, ["affected_platforms.py", "select"]
            os.environ.update(env)
            try:
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(selection.main(), 0)
            finally:
                selection.github_edit_reference, sys.argv = original, argv
                for key, value in saved.items():
                    if value is None:
                        os.environ.pop(key, None)
                    else:
                        os.environ[key] = value
            values = dict(line.split("=", 1) for line in output_path.read_text().splitlines())
            return values, calls

    def test_title_or_body_edit_selects_no_checks(self):
        values, calls = self.outputs(pull(action="edited", changes={"title": {"from": "old"}}))
        self.assertEqual(calls, [(100, "ci.yml")])
        self.assertEqual({key: values[key] for key in (*selection.PLATFORMS, "contracts", "draft", "mode", "reference")},
                         {**{platform: "false" for platform in selection.PLATFORMS}, "contracts": "false",
                          "draft": "false", "mode": "edit", "reference": "success"})

    def test_draft_edit_stays_skipped_without_a_lookup(self):
        values, calls = self.outputs(pull(draft=True, action="edited", changes={"body": {"from": ""}}))
        self.assertEqual(calls, [])
        self.assertEqual((values["draft"], values["reference"], values["mode"]), ("true", "draft", "edit"))


class CoreCtestSelectionTests(unittest.TestCase):
    CORE = ("lutools/src/pipeline/sdr/pipeline.cpp", "lutools/include/sony2fuji_c_api.h", "lutools/tests/viewport_roi_tests.cpp",
            "lutools/CMakeLists.txt", "lutools/cmake/lens-dependencies.json", "lutools/examples/DJI_20250602164503_0444_D.DNG",
            "lutools/docs/edit-json-v3.schema.json", "lutools/x3f-bridge/Cargo.lock", "lutools/lutprep/dcp.py",
            "lutools/requirements-lutprep.txt", "lutools/third_party/lensfun/README.md",
            "Shared/BundledLooks/HDR/HDR Silver.cube", "Shared/assets-manifest.json", "scripts/assets/prepare.py",
            "Shared/fixtures/hdr-display-goldens-v1.json",
            "scripts/ci/test_abi_layout.py", "scripts/ci/check_ctest_inventory.py", "scripts/ci/requirements.txt",
            "scripts/ci/apple-sdk-env.sh", "scripts/ci/prepare-rust.sh", "scripts/ci/native_cache.py",
            "RawLabMac/build.sh", "RawLabMac/scripts/build-env.sh", "RawLabMac/scripts/release-config.sh",
            "RawLabMac/scripts/build-dependencies.sh", "RawLabMac/scripts/build-lens-dependency.sh")
    NOT_CORE = ("lutools/README.md", "lutools/PROJECT_SUMMARY.md", "lutools/AGENTS.md", "lutools/docs/color-contract.md",
                "lutools/tests/README.md", "lutools/x3f-bridge/NOTES.md", "lutools/platform/ios/build-framework.sh",
                "lutools/platform/ios/ThirdPartyNotices.md", "RawLabMac/Sources/Editor/Model/EditorModel.swift",
                "RawLabMac/scripts/build-icon.sh", "RawLabMac/scripts/sign-bundle.sh", "RawLabMac/tests/editing/edit-model.sh",
                "RawLab/RawLab/App.swift", "RawLabWindows/README.md", "RawLabAndroid/app/build.gradle.kts",
                "Shared/specs/adjustments.json", "Shared/RawLabKit/Edit.swift", "scripts/ci/affected_platforms.py",
                ".github/workflows/ci.yml", "docs/process/ci.md", "README.md", "tools/mcp/server.py",
                "RawLabMac/scripts/prepare-sparkle.sh", "scripts/rum/prepare-macos.sh", "scripts/rum/shared-cache.sh")

    def test_core_inputs_are_exactly_what_feeds_the_core_ctest_build(self):
        for path in self.CORE:
            with self.subTest(path=path):
                self.assertTrue(selection.is_core_path(path))
                self.assertIn("macos", selection.platforms_for(path))
        for path in self.NOT_CORE:
            with self.subTest(path=path):
                self.assertFalse(selection.is_core_path(path))

    def outputs(self, event_name, event, changed=None, diff_error=None):
        with tempfile.TemporaryDirectory() as directory:
            event_path, output_path = Path(directory, "event.json"), Path(directory, "output")
            event_path.write_text(json.dumps(event))
            env = {"GITHUB_EVENT_NAME": event_name, "GITHUB_EVENT_PATH": str(event_path),
                   "GITHUB_OUTPUT": str(output_path), "GITHUB_SHA": "m"}
            def changed_files(base):
                if diff_error:
                    raise diff_error
                return list(changed)
            saved = {name: getattr(selection, name) for name in ("git_changed_files", "github_last_success")}
            saved_env, argv = {k: os.environ.get(k) for k in env}, sys.argv
            selection.git_changed_files, selection.github_last_success = changed_files, lambda event: "base"
            sys.argv = ["affected_platforms.py", "select"]
            os.environ.update(env)
            try:
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(selection.main(), 0)
            finally:
                for name, value in saved.items():
                    setattr(selection, name, value)
                sys.argv = argv
                for key, value in saved_env.items():
                    if value is None:
                        os.environ.pop(key, None)
                    else:
                        os.environ[key] = value
            values = dict(line.split("=", 1) for line in output_path.read_text().splitlines())
            values["macos_matrix"] = json.loads(values["macos_matrix"])
            return values

    ARM = {"runner": "macos-26", "arch": "arm64", "jobs": "2", "suite": "all"}
    CTEST = {**ARM, "suite": "ctest"}

    def test_core_changes_add_the_ctest_row_to_automatic_models_runs(self):
        for event_name, event in (("pull_request", pull(action="synchronize")), ("push", {})):
            for path in ("lutools/src/pipeline/sdr/pipeline.cpp", "Shared/BundledLooks/RawLab_look_2383_sRGB_v1.cube",
                         "RawLabMac/build.sh"):
                with self.subTest(event=event_name, path=path):
                    values = self.outputs(event_name, event, changed=["docs/process/ci.md", path])
                    self.assertEqual((values["core_ctest"], values["checks"], values["macos"]), ("true", "models", "true"))
                    self.assertEqual(values["macos_matrix"], [self.ARM, self.CTEST])

    def test_other_changes_add_no_row(self):
        for changed in (["lutools/README.md", "lutools/docs/color-contract.md"], ["lutools/platform/ios/build-framework.sh"],
                        ["RawLab/RawLab/App.swift"], ["RawLabMac/Sources/Editor/Model/EditorModel.swift"],
                        ["Shared/RawLabKit/Edit.swift"], [".github/workflows/ci.yml"], ["docs/process/ci.md"]):
            with self.subTest(changed=changed):
                values = self.outputs("pull_request", pull(action="synchronize"), changed=changed)
                self.assertEqual(values["core_ctest"], "false")
                self.assertNotIn(self.CTEST, values["macos_matrix"])

    def test_an_unavailable_diff_runs_the_row(self):
        values = self.outputs("pull_request", pull(action="synchronize"), diff_error=subprocess.CalledProcessError(1, "git"))
        self.assertEqual((values["core_ctest"], values["macos"]), ("true", "true"))
        self.assertEqual(values["macos_matrix"], [self.ARM, self.CTEST])

    def test_drafts_release_gates_and_manual_runs_keep_their_coverage(self):
        core = ["lutools/src/pipeline/sdr/pipeline.cpp"]
        draft = self.outputs("pull_request", pull(draft=True, action="opened"), changed=core)
        self.assertEqual((draft["core_ctest"], draft["macos_matrix"]), ("false", [self.ARM]))
        release = self.outputs("pull_request", pull(base="main", head="release/1.0.0", action="synchronize"), changed=core)
        self.assertEqual((release["core_ctest"], release["checks"]), ("false", "full"))
        self.assertEqual(release["macos_matrix"], selection.macos_matrix("full"))
        for checks in ("models", "native", "full"):
            manual = self.outputs("workflow_dispatch", {"inputs": {"platform": "macos", "checks": checks}})
            with self.subTest(checks=checks):
                self.assertEqual(manual["core_ctest"], "false")
                self.assertEqual(manual["macos_matrix"], selection.macos_matrix(checks))

    def test_the_row_only_exists_in_the_models_matrix(self):
        self.assertEqual(selection.macos_matrix("models", core_ctest=True), [self.ARM, self.CTEST])
        for checks in ("contracts", "models", "build", "native"):
            self.assertNotIn("ctest", [row["suite"] for row in selection.macos_matrix(checks)])
        self.assertEqual(selection.macos_matrix("full")[:2], [self.ARM, self.CTEST])
        self.assertEqual([row for row in selection.macos_matrix("full") if row["suite"] == "ctest"], [self.CTEST])
        for checks in ("build", "native", "full"):
            with self.assertRaises(ValueError):
                selection.macos_matrix(checks, core_ctest=True)

    def needs(self, macos_result="success", core_ctest="true", rows=None, checks="models", mode="automatic"):
        outputs = {platform: "true" for platform in selection.PLATFORMS}
        outputs.update(mode=mode, scope="affected", checks=checks, contracts="true", models="true", build="false",
                       native="false", cold="false", core_ctest=core_ctest,
                       macos_matrix=json.dumps(rows if rows is not None else [self.ARM, self.CTEST]))
        return {"changes": {"result": "success", "outputs": outputs}, "contracts": {"result": "success"},
                "windows-batch-selection": {"result": "success"},
                **{platform: {"result": "success"} for platform in selection.PLATFORMS}, "macos": {"result": macos_result}}

    def test_ci_result_requires_the_row_to_succeed_after_a_core_change(self):
        self.assertEqual(selection.verify(self.needs()), [])
        for result in ("failure", "cancelled", "skipped", None):
            with self.subTest(result=result):
                errors = selection.verify(self.needs(macos_result=result))
                self.assertTrue(any("core CTest job finished as" in error for error in errors), errors)
        missing = selection.verify(self.needs(rows=[self.ARM]))
        self.assertTrue(any("no core CTest row" in error for error in missing), missing)
        unplanned = selection.verify(self.needs(core_ctest="false"))
        self.assertTrue(any("without a core change" in error for error in unplanned), unplanned)
        self.assertTrue(selection.verify(self.needs(core_ctest="maybe")))

    def test_ci_result_requires_the_row_in_every_full_gate_and_nowhere_else(self):
        def ctest_errors(rows, checks="full", macos="true", core_ctest="false"):
            needs = self.needs(core_ctest=core_ctest, rows=rows, checks=checks)
            needs["changes"]["outputs"]["macos"] = macos
            return [error for error in selection.verify(needs) if "CTest" in error]

        full = selection.macos_matrix("full")
        ctest = [row for row in full if row["suite"] == "ctest"]
        without = [row for row in full if row["suite"] != "ctest"]
        self.assertEqual(ctest_errors(full), [])
        for label, rows in (("missing", without), ("twice", full + ctest),
                            ("other runner settings", [full[0], {**ctest[0], "jobs": "3"}, full[2]])):
            with self.subTest(label):
                self.assertEqual(ctest_errors(rows), ["The full gate's macOS matrix must carry exactly its arm64 CTest row"])
        self.assertEqual(ctest_errors(without, macos="false"), [])
        for checks in ("contracts", "build", "native"):
            with self.subTest(checks=checks):
                self.assertEqual(ctest_errors(selection.macos_matrix(checks) + ctest, checks=checks),
                                 ["A core CTest row was scheduled without a core change"])
        self.assertIn("Core CTest belongs to automatic models runs", ctest_errors(full, core_ctest="true"))


class LinuxSelectionTests(unittest.TestCase):
    # Every Linux job builds the core cold and runs all of CTest plus the CLI-driven tools/mcp tests, so automatic
    # models runs start it only when one of its inputs changed.
    INPUTS = ("lutools/src/backends/gpu/gles/gles_recovery.h", "lutools/platform/linux/verify-headless.sh",
              "lutools/CMakeLists.txt", "lutools/cmake/libraw/manifest.py", "lutools/x3f-bridge/Cargo.lock",
              "lutools/tests/fixtures/bayer-demosaic.dng", "lutools/docs/edit-json-v15.schema.json",
              "RawLabLinux/CMakeLists.txt", "tools/mcp/src/rawlab_mcp/server.py", "tools/mcp/tests/test_real_cli.py",
              "tools/mcp/uv.lock", "Shared/specs/agent-policy-v1.json", "Shared/fixtures/agent-ipc-v1.json",
              "Shared/BundledLooks/HDR/HDR Silver.cube", "Shared/ai-models/catalog.json", "Shared/assets-manifest.json",
              "scripts/assets/prepare.py", "scripts/ci/test_abi_layout.py", "scripts/ci/prepare-rust.sh")
    NOT_INPUTS = ("scripts/ci/affected_platforms.py", "scripts/ci/test_workflow.py", "scripts/ci/native_cache.py",
                  "scripts/ci/apple-sdk-env.sh", "scripts/version/generate.py", ".github/workflows/ci.yml",
                  ".github/actionlint.yaml", "tests/test_localization.py", "Shared/RawLabKit/Edit.swift",
                  "Shared/version.json", "Shared/strings/en.json", "RawLabMac/Resources/FilmIcons/acros.png",
                  "RawLabMac/build.sh", "RawLabMac/Sources/Editor/Model/EditorModel.swift", "RawLab/RawLab/App.swift",
                  "RawLabWindows/App.xaml.cs", "global.json", "RawLabAndroid/app/build.gradle.kts", "Package.swift",
                  "tests/RawLabKitTests/HDRTransferTests.swift", "lutools/platform/ios/build-framework.sh",
                  "lutools/platform/ios/ThirdPartyNotices.md", "lutools/README.md", "lutools/docs/color-contract.md",
                  "lutools/AGENTS.md", "tools/mcp/README.md", "docs/process/ci.md", "docs/reference/licensing.md",
                  "LICENSE", ".gitattributes", "README.md")

    def test_linux_only_directories_select_only_linux(self):
        for path in ("RawLabLinux/CMakeLists.txt", "RawLabLinux/App/main.cpp", "tools/mcp/src/rawlab_mcp/server.py",
                     "tools/mcp/tests/test_real_cli.py", "tools/mcp/pyproject.toml"):
            with self.subTest(path=path):
                self.assertEqual(selection.platforms_for(path), {"linux"})
                self.assertEqual(selection.affected([path]), {"linux"})
        for path in ("tools/mcp/README.md", "RawLabLinux/AGENTS.md"):
            with self.subTest(path=path):
                self.assertEqual(selection.affected([path]), set())

    def test_automatic_runs_start_linux_only_for_its_inputs(self):
        for path in self.INPUTS:
            with self.subTest(path=path):
                self.assertIn("linux", selection.affected([path]))
                self.assertIn("linux", selection.affected(["scripts/ci/test_workflow.py", path, "docs/process/ci.md"]))
        for path in self.NOT_INPUTS:
            with self.subTest(path=path):
                self.assertEqual(selection.affected([path]), selection.platforms_for(path) - {"linux"},
                                 "the Linux gate drops only Linux")
        self.assertEqual(selection.affected(["scripts/ci/affected_platforms.py"]), {"macos", "windows", "android", "ios"})

    def test_pull_requests_and_pushes_apply_the_gate(self):
        for event_name, event in (("pull_request", pull()), ("push", {})):
            for changed, linux in ((["lutools/src/pipeline/sdr/pipeline.cpp"], True), (["tools/mcp/src/rawlab_mcp/cli.py"], True),
                                   (["RawLabLinux/CMakeLists.txt"], True), (["scripts/ci/affected_platforms.py"], False),
                                   ([".github/workflows/ci.yml"], False), (["RawLabMac/build.sh"], False),
                                   (["docs/process/ci.md"], False)):
                with self.subTest(event=event_name, changed=changed):
                    files = lambda base: list(changed)
                    platforms, cold, draft, _ = selection.select(event_name, event, "s", files, {"push": "base"}.get)
                    self.assertEqual(("linux" in platforms, cold, draft), (linux, False, False))

    def test_unavailable_diffs_release_gates_and_manual_runs_always_select_linux(self):
        def broken(_):
            raise subprocess.CalledProcessError(128, "git fetch")
        self.assertIn("linux", selection.select("pull_request", pull(), "s", broken, unavailable)[0])
        self.assertIn("linux", selection.select("push", {}, "s", broken, {"push": "base"}.get)[0])
        release = selection.select("pull_request", pull("main", "release/1.0.0"), "s", unavailable, unavailable)
        self.assertIn("linux", release[0])
        self.assertEqual(selection.configuration("pull_request", pull("main", "release/1.0.0"))["checks"], "full")
        for platform in ("linux", "all"):
            for checks in ("models", "build", "native", "full"):
                with self.subTest(platform=platform, checks=checks):
                    event = {"inputs": {"platform": platform, "checks": checks}}
                    self.assertIn("linux", selection.select("workflow_dispatch", event, "s", unavailable, unavailable)[0])
        contracts = {"inputs": {"platform": "linux", "checks": "contracts"}}
        self.assertEqual(selection.select("workflow_dispatch", contracts, "s", unavailable, unavailable)[0], set())
        other = {"inputs": {"platform": "macos", "checks": "native"}}
        self.assertNotIn("linux", selection.select("workflow_dispatch", other, "s", unavailable, unavailable)[0])

    def test_selection_outputs_carry_the_gate(self):
        outputs = CoreCtestSelectionTests().outputs
        for changed, linux in ((["lutools/src/pipeline/sdr/pipeline.cpp"], "true"), (["tools/mcp/src/rawlab_mcp/cli.py"], "true"),
                               (["scripts/ci/test_workflow.py"], "false"), (["RawLabMac/build.sh"], "false"),
                               (["docs/process/ci.md"], "false")):
            with self.subTest(changed=changed):
                self.assertEqual(outputs("pull_request", pull(action="synchronize"), changed=changed)["linux"], linux)
        manual = outputs("workflow_dispatch", {"inputs": {"platform": "linux", "checks": "native"}})
        self.assertEqual((manual["linux"], manual["macos"], manual["build"]), ("true", "false", "true"))

    def needs(self, linux="true", result="success", mode="automatic", scope="affected", checks="models"):
        outputs = {platform: "false" for platform in selection.PLATFORMS}
        outputs.update(linux=linux, mode=mode, scope=scope, checks=checks, contracts="true" if mode == "automatic" else "false",
                       models=str(checks in ("models", "full")).lower(), build=str(checks != "models").lower(),
                       native=str(checks in ("native", "full")).lower(), cold="false")
        return {"changes": {"result": "success", "outputs": outputs},
                "contracts": {"result": "success" if mode == "automatic" else "skipped"},
                "windows-batch-selection": {"result": "skipped"},
                **{platform: {"result": "skipped"} for platform in selection.PLATFORMS}, "linux": {"result": result}}

    def test_ci_result_requires_the_linux_job_exactly_when_selected(self):
        self.assertEqual(selection.verify(self.needs()), [])
        self.assertEqual(selection.verify(self.needs(linux="false", result="skipped")), [])
        for linux, result in (("true", "failure"), ("true", "cancelled"), ("true", "skipped"), ("true", None),
                              ("false", "success"), ("maybe", "skipped")):
            with self.subTest(linux=linux, result=result):
                errors = selection.verify(self.needs(linux=linux, result=result))
                self.assertTrue(any("linux" in error for error in errors), errors)
        manual = self.needs(mode="manual", scope="linux", checks="native")
        self.assertEqual(selection.verify(manual), [])
        for linux, result in (("false", "skipped"), ("true", "skipped")):
            with self.subTest(manual=linux, result=result):
                errors = selection.verify(self.needs(linux=linux, result=result, mode="manual", scope="linux", checks="native"))
                self.assertTrue(any("linux" in error for error in errors), errors)


class VerifyTests(unittest.TestCase):
    def needs(self, selected, results, changes="success", contracts="success"):
        outputs = {platform: "true" if platform in selected else "false" for platform in selection.PLATFORMS}
        outputs.update(mode="automatic", scope="affected", checks="models", contracts="true", models="true", build="false", native="false", cold="false")
        return {"changes": {"result": changes, "outputs": outputs}, "contracts": {"result": contracts},
                "windows-batch-selection": {"result": "success" if "windows" in selected else "skipped"},
                **{platform: {"result": result} for platform, result in results.items()}}

    def test_selected_checks_pass_and_unselected_checks_stay_skipped(self):
        results = {"macos": "skipped", "windows": "skipped", "android": "success", "ios": "skipped", "linux": "skipped"}
        self.assertEqual(selection.verify(self.needs({"android"}, results)), [])

    def test_failed_cancelled_or_unexpected_checks_fail_the_gate(self):
        for platform, result in (("android", "failure"), ("android", "cancelled"), ("android", "skipped"),
                                 ("ios", "success"), ("ios", "failure")):
            with self.subTest(platform=platform, result=result):
                results = {"macos": "skipped", "windows": "skipped", "android": "success", "ios": "skipped",
                           "linux": "skipped", platform: result}
                self.assertTrue(selection.verify(self.needs({"android"}, results)))

    def test_selection_or_contract_failures_fail_the_gate(self):
        skipped = dict.fromkeys(selection.PLATFORMS, "skipped")
        self.assertTrue(selection.verify(self.needs(set(), skipped, changes="failure")))
        self.assertTrue(selection.verify(self.needs(set(), skipped, contracts="failure")))
        self.assertTrue(selection.verify({}))

    def test_automatic_windows_requires_the_batch_selection_job_to_succeed(self):
        results = dict.fromkeys(selection.PLATFORMS, "skipped") | {"windows": "success"}
        needs = self.needs({"windows"}, results)
        self.assertEqual(selection.verify(needs), [])
        for result in ("failure", "cancelled", "skipped", None):
            with self.subTest(result=result):
                needs["windows-batch-selection"]["result"] = result
                self.assertTrue(selection.verify(needs))

    def test_d3d11_build_requires_the_windows_job_to_succeed(self):
        results = dict.fromkeys(selection.PLATFORMS, "skipped") | {"windows": "success"}
        needs = self.needs({"windows"}, results)
        needs["changes"]["outputs"]["d3d11_build"] = "true"
        self.assertEqual(selection.verify(needs), [])
        for result in ("failure", "cancelled", "skipped", None):
            with self.subTest(result=result):
                needs["windows"]["result"] = result
                errors = selection.verify(needs)
                self.assertTrue(any("D3D11 build was selected" in error for error in errors), errors)
        needs["windows"]["result"] = "skipped"
        needs["changes"]["outputs"]["windows"] = "false"
        errors = selection.verify(needs)
        self.assertTrue(any("D3D11 build was selected" in error for error in errors), errors)

    def test_unselected_batch_selection_cannot_report_success(self):
        needs = self.needs(set(), dict.fromkeys(selection.PLATFORMS, "skipped"))
        needs["windows-batch-selection"]["result"] = "success"
        self.assertTrue(selection.verify(needs))

    def test_manual_verification_requires_exact_selected_results(self):
        results = dict.fromkeys(selection.PLATFORMS, "skipped") | {"windows": "success"}
        needs = self.needs({"windows"}, results, contracts="skipped")
        needs["changes"]["outputs"].update(mode="manual", scope="windows", checks="full", contracts="false", build="true", native="true", cold="true")
        needs["windows-batch-selection"]["result"] = "skipped"
        self.assertEqual(selection.verify(needs), [])
        for field, value in (("windows", "false"), ("ios", "true"), ("mode", "automatic"), ("mode", "unknown"), ("checks", "ui"), ("build", "false"), ("native", "false")):
            changed = json.loads(json.dumps(needs))
            changed["changes"]["outputs"][field] = value
            self.assertTrue(selection.verify(changed))
        for result in ("failure", "cancelled", "skipped"):
            needs["windows"]["result"] = result
            self.assertTrue(selection.verify(needs))

    def test_automatic_full_release_gate_reuses_exact_cache_and_rejects_cold_flag(self):
        needs = self.needs(EVERY, dict.fromkeys(selection.PLATFORMS, "success"))
        needs["changes"]["outputs"].update(mode="automatic", scope="affected", checks="full", build="true", native="true", cold="false",
                                           macos_matrix=json.dumps(selection.macos_matrix("full")))
        needs["windows-batch-selection"]["result"] = "skipped"
        self.assertEqual(selection.verify(needs), [])
        no_ctest_row = json.loads(json.dumps(needs))
        no_ctest_row["changes"]["outputs"]["macos_matrix"] = json.dumps(
            [row for row in selection.macos_matrix("full") if row["suite"] != "ctest"])
        self.assertIn("The full gate's macOS matrix must carry exactly its arm64 CTest row", selection.verify(no_ctest_row))
        for field, value in (("contracts", "false"), ("cold", "true"), ("windows", "false")):
            changed = json.loads(json.dumps(needs))
            changed["changes"]["outputs"][field] = value
            if field in ("contracts", "windows"):
                changed[field]["result"] = "skipped"
            self.assertTrue(selection.verify(changed))

    def test_manual_all_full_requires_contracts_cold_and_every_platform(self):
        needs = self.needs(EVERY, dict.fromkeys(selection.PLATFORMS, "success"))
        needs["changes"]["outputs"].update(mode="manual", scope="all", checks="full", build="true", native="true", cold="true",
                                           macos_matrix=json.dumps(selection.macos_matrix("full")))
        needs["windows-batch-selection"]["result"] = "skipped"
        self.assertEqual(selection.verify(needs), [])
        no_ctest_row = json.loads(json.dumps(needs))
        no_ctest_row["changes"]["outputs"]["macos_matrix"] = json.dumps(
            [row for row in selection.macos_matrix("full") if row["suite"] != "ctest"])
        self.assertIn("The full gate's macOS matrix must carry exactly its arm64 CTest row", selection.verify(no_ctest_row))
        for field, value in (("contracts", "false"), ("cold", "false"), ("windows", "false")):
            changed = json.loads(json.dumps(needs))
            changed["changes"]["outputs"][field] = value
            if field in ("contracts", "windows"):
                changed[field]["result"] = "skipped"
            self.assertTrue(selection.verify(changed))

    def test_contracts_only_cannot_select_a_platform(self):
        needs = self.needs(set(), dict.fromkeys(selection.PLATFORMS, "skipped"))
        needs["changes"]["outputs"].update(mode="manual", scope="all", checks="contracts", models="false")
        self.assertEqual(selection.verify(needs), [])
        needs["changes"]["outputs"]["windows"] = "true"
        needs["windows"]["result"] = "success"
        self.assertTrue(selection.verify(needs))


class D3D11BuildSelectionTests(unittest.TestCase):
    def outputs(self, event_name, event, changed=None, diff_error=None):
        with tempfile.TemporaryDirectory() as directory:
            event_path, output_path = Path(directory, "event.json"), Path(directory, "output")
            event_path.write_text(json.dumps(event))
            env = {"GITHUB_EVENT_NAME": event_name, "GITHUB_EVENT_PATH": str(event_path),
                   "GITHUB_OUTPUT": str(output_path), "GITHUB_SHA": "m"}

            def changed_files(base):
                if diff_error:
                    raise diff_error
                return list(changed or [])

            saved = {name: getattr(selection, name) for name in ("git_changed_files", "github_last_success")}
            saved_env, argv = {key: os.environ.get(key) for key in env}, sys.argv
            selection.git_changed_files, selection.github_last_success = changed_files, lambda event: "base"
            sys.argv = ["affected_platforms.py", "select"]
            os.environ.update(env)
            try:
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(selection.main(), 0)
            finally:
                for name, value in saved.items():
                    setattr(selection, name, value)
                sys.argv = argv
                for key, value in saved_env.items():
                    if value is None:
                        os.environ.pop(key, None)
                    else:
                        os.environ[key] = value
            return dict(line.split("=", 1) for line in output_path.read_text().splitlines())

    def test_automatic_selection_tracks_only_standalone_d3d11_inputs(self):
        inputs = {
            "lutools/src/domain/effects/photo_effects.cpp": True,
            "lutools/src/backends/gpu/d3d11/d3d11_photo.cpp": True,
            "lutools/include/sony2fuji/common.h": True,
            "lutools/third_party/nlohmann/json.hpp": True,
            "lutools/tests/d3d11_shader_tests.cpp": True,
            "RawLabWindows/tests/native/d3d11/CMakeLists.txt": True,
            "RawLabWindows/tests/native/d3d11/check-mutations.ps1": True,
            "RawLabWindows/tests/native/d3d11/AGENTS.md": False,
            "lutools/src/domain/effects/AGENTS.md": False,
            "lutools/src/backends/gpu/d3d11/CLAUDE.md": False,
            "lutools/include/AGENTS.md": False,
            "RawLabWindows/src/Rendering/Renderer.cs": False,
            "lutools/src/backends/ai/directml_device.cpp": False,
            "Shared/specs/adjustments.json": False,
            "docs/process/ci.md": False,
        }
        for event_name, event in (("pull_request", pull(action="synchronize")), ("push", {})):
            for path, expected in inputs.items():
                with self.subTest(event=event_name, path=path):
                    values = self.outputs(event_name, event, changed=[path])
                    self.assertEqual(values["d3d11_build"], str(expected).lower())
                    if expected:
                        self.assertEqual(values["windows"], "true")
        mixed = self.outputs("pull_request", pull(action="synchronize"),
                             changed=["lutools/src/domain/effects/AGENTS.md", "RawLabWindows/README.md"])
        self.assertEqual(mixed["d3d11_build"], "false")

    def test_analog_d3d11_shader_header_alone_selects_the_standalone_d3d11_build(self):
        values = self.outputs("pull_request", pull(action="synchronize"),
                              changed=["lutools/src/analog/gpu/d3d11_analog_shaders.h"])
        self.assertEqual((values["d3d11_build"], values["windows"]), ("true", "true"))

    def test_diff_failure_builds_conservatively_and_manual_dispatch_does_not_add_a_build(self):
        automatic = self.outputs("pull_request", pull(action="synchronize"),
                                 diff_error=subprocess.CalledProcessError(1, "git"))
        self.assertEqual((automatic["d3d11_build"], automatic["windows"]), ("true", "true"))
        manual = self.outputs("workflow_dispatch", {"inputs": {"platform": "windows", "checks": "models"}})
        self.assertEqual((manual["d3d11_build"], manual["windows"]), ("false", "true"))
        release = self.outputs("pull_request", pull("main", "release/0.9.0"),
                               changed=["lutools/src/backends/gpu/d3d11/d3d11_photo.cpp"])
        self.assertEqual((release["d3d11_build"], release["windows"]), ("false", "true"))
        draft = self.outputs("pull_request", pull(action="synchronize", draft=True),
                             changed=["lutools/src/backends/gpu/d3d11/d3d11_photo.cpp"])
        self.assertEqual(draft["d3d11_build"], "false")



class D3D11ShaderSelectionTests(unittest.TestCase):
    outputs = D3D11BuildSelectionTests.outputs

    def test_shader_sources_add_the_d3d11_shader_ctest_to_automatic_runs(self):
        inputs = {
            "lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h": True,
            "lutools/src/backends/gpu/common/photo_gamut_shader.h": True,
            "lutools/src/backends/gpu/common/compute_denoise_shader.h": True,
            "lutools/src/backends/gpu/gles/gles_photo_shader.h": True,
            "lutools/src/analog/gpu/d3d11_analog_shaders.h": True,
            "lutools/tests/d3d11_shader_tests.cpp": True,
            "lutools/src/backends/gpu/d3d11/d3d11_photo.h": True,
            "lutools/src/backends/gpu/common/compute_denoise.h": True,
            "lutools/src/backends/gpu/d3d11/d3d11_photo.cpp": False,
            "lutools/src/analog/gpu/d3d11_analog.cpp": False,
            "lutools/src/backends/gpu/d3d11/nested/extra_shader.h": False,
            "lutools/src/backends/gpu/d3d11/AGENTS.md": False,
            "lutools/src/domain/effects/photo_effects.cpp": False,
            "lutools/docs/shader-notes.md": False,
            "RawLabWindows/native/CMakeLists.txt": False,
            "docs/process/shader.md": False,
        }
        for event_name, event in (("pull_request", pull(action="synchronize")), ("push", {})):
            for path, expected in inputs.items():
                with self.subTest(event=event_name, path=path):
                    values = self.outputs(event_name, event, changed=["docs/process/ci.md", path])
                    self.assertEqual(values["d3d11_shader"], str(expected).lower())
                    if expected:
                        self.assertEqual((values["windows"], values["checks"], values["mode"]),
                                         ("true", "models", "automatic"))

    BUILD_TIME_DEPENDENCY_HEADERS = {"Adobe DNG SDK": re.compile(r"dng_[A-Za-z0-9_]+\.h")}

    def test_every_lutools_header_the_shader_test_compiles_selects_it(self):
        root = Path(__file__).resolve().parents[2]
        lutools = root / "lutools"
        third_party = lutools / "third_party"
        search = (lutools / "include", lutools / "src")
        test = lutools / "tests/d3d11_shader_tests.cpp"
        pending, compiled, unexplained = [test], set(), []
        while pending:
            source = pending.pop()
            for name in re.findall(r'(?m)^[ \t]*#[ \t]*include[ \t]*"([^"]+)"', source.read_text(encoding="utf-8")):
                header = next((base / name for base in (source.parent, *search) if (base / name).is_file()), None)
                if header is None:
                    pinned = any(path.as_posix().endswith(f"/{name}") for path in third_party.rglob(Path(name).name))
                    fetched = any(pattern.fullmatch(name) for pattern in self.BUILD_TIME_DEPENDENCY_HEADERS.values())
                    if not (pinned or fetched):
                        unexplained.append(f"{source.relative_to(root)}: {name}")
                    continue
                header = header.resolve()
                if lutools not in header.parents or third_party in header.parents:
                    continue
                if header not in compiled:
                    compiled.add(header)
                    pending.append(header)
        self.assertEqual(unexplained, [], "quoted includes of the d3d11_shader test that resolve nowhere")
        headers = sorted(path.relative_to(root).as_posix() for path in compiled)
        self.assertIn("lutools/src/backends/gpu/d3d11/d3d11_photo.h", headers)
        self.assertIn("lutools/src/backends/gpu/common/compute_denoise.h", headers)
        self.assertTrue(any(path.startswith("lutools/include/") for path in headers), headers)
        self.assertEqual([path for path in headers if not selection.is_d3d11_shader_input(path)], [],
                         "the d3d11_shader test compiles these lutools headers, but changing them does not select it")

    def test_unavailable_diff_runs_it_and_other_events_keep_their_own_coverage(self):
        automatic = self.outputs("pull_request", pull(action="synchronize"),
                                 diff_error=subprocess.CalledProcessError(1, "git"))
        self.assertEqual((automatic["d3d11_shader"], automatic["windows"]), ("true", "true"))
        shader = ["lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h"]
        release = self.outputs("pull_request", pull("main", "release/0.18.0"), changed=shader)
        self.assertEqual((release["d3d11_shader"], release["checks"], release["windows"]), ("false", "full", "true"))
        for checks in ("models", "native", "full"):
            with self.subTest(checks=checks):
                manual = self.outputs("workflow_dispatch", {"inputs": {"platform": "windows", "checks": checks}})
                self.assertEqual(manual["d3d11_shader"], "false")
        draft = self.outputs("pull_request", pull(action="synchronize", draft=True), changed=shader)
        self.assertEqual(draft["d3d11_shader"], "false")

    def needs(self, batch_result="success", flag="true", mode="automatic", checks="models", windows="true"):
        outputs = {platform: "false" for platform in selection.PLATFORMS}
        outputs.update(windows=windows, mode=mode, scope="affected", checks=checks, contracts="true",
                       models="true", build="false", native="false", cold="false",
                       macos_matrix=json.dumps(selection.macos_matrix("models")), d3d11_shader=flag)
        results = {platform: {"result": "skipped"} for platform in selection.PLATFORMS}
        results["windows"] = {"result": "success" if windows == "true" else "skipped"}
        return {"changes": {"result": "success", "outputs": outputs}, "contracts": {"result": "success"},
                "windows-batch-selection": {"result": batch_result}, **results}

    def test_ci_result_requires_the_shader_ctest_to_pass(self):
        self.assertEqual(selection.verify(self.needs()), [])
        self.assertEqual(selection.verify(self.needs(flag="false")), [])
        for result in ("failure", "cancelled", "skipped", None):
            with self.subTest(result=result):
                errors = selection.verify(self.needs(batch_result=result))
                self.assertTrue(any("d3d11_shader job finished as" in error for error in errors), errors)
        unselected = selection.verify(self.needs(windows="false", batch_result="skipped"))
        self.assertTrue(any("d3d11_shader job finished as" in error for error in unselected), unselected)
        self.assertTrue(any("Invalid d3d11_shader flag" in error for error in selection.verify(self.needs(flag="maybe"))))
        manual = self.needs(mode="manual")
        manual["changes"]["outputs"].update(scope="windows", contracts="false")
        manual["contracts"]["result"] = "skipped"
        self.assertTrue(any("belongs to automatic models runs" in error for error in selection.verify(manual)))



class LocalRunnerRoutingTests(unittest.TestCase):
    OWN = "dancancer/RawLab"
    RUN = "43556316863"
    APPLE = f"rawlab-apple-{RUN}"
    WINDOWS = f"rawlab-windows-{RUN}"
    LINUX = f"rawlab-linux-{RUN}"
    CHANGED = ["lutools/src/pipeline/sdr/pipeline.cpp"]

    def outputs(self, event_name, event, variable=None, run_id=RUN, repository=OWN, changed=None,
                ref="refs/heads/feature/x", tested_tree=None):
        with tempfile.TemporaryDirectory() as directory:
            event_path, output_path = Path(directory, "event.json"), Path(directory, "output")
            event_path.write_text(json.dumps(event))
            env = {"GITHUB_EVENT_NAME": event_name, "GITHUB_EVENT_PATH": str(event_path),
                   "GITHUB_OUTPUT": str(output_path), "GITHUB_SHA": "m", "GITHUB_RUN_ID": run_id,
                   "GITHUB_REPOSITORY": repository, "GITHUB_STEP_SUMMARY": "", "GITHUB_REF": ref,
                   "GITHUB_WORKFLOW_REF": f"{repository}/.github/workflows/ci.yml@{ref}"}
            saved = {name: getattr(selection, name) for name in ("git_changed_files", "github_last_success",
                                                                 "git_revisions", "git_merge_revisions",
                                                                 "github_tree_reference")}
            saved_env = {k: os.environ.get(k) for k in (*env, selection.LOCAL_RUNNERS_VARIABLE)}
            argv = sys.argv
            selection.git_changed_files = lambda base: list(self.CHANGED if changed is None else changed)
            selection.github_last_success = lambda event: "base"
            selection.git_revisions = lambda: ("1" * 40, "m" * 40, "b" * 40)
            selection.git_merge_revisions = lambda: ("1" * 40, "h" * 40)
            selection.github_tree_reference = lambda tree, head, platforms, sub_checks, workflow: (
                (tested_tree, f"pull_request run {tested_tree} verified tree {tree}") if tested_tree
                else (None, f"no pull_request run published tree {tree}"))
            sys.argv = ["affected_platforms.py", "select"]
            os.environ.update(env)
            os.environ.pop(selection.LOCAL_RUNNERS_VARIABLE, None)
            if variable is not None:
                os.environ[selection.LOCAL_RUNNERS_VARIABLE] = variable
            try:
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(selection.main(), 0)
            finally:
                for name, value in saved.items():
                    setattr(selection, name, value)
                sys.argv = argv
                for key, value in saved_env.items():
                    if value is None:
                        os.environ.pop(key, None)
                    else:
                        os.environ[key] = value
            return dict(line.split("=", 1) for line in output_path.read_text().splitlines())

    def same_repo_pull(self, **kwargs):
        event = pull(**kwargs)
        event["pull_request"]["base"]["repo"] = {"full_name": self.OWN}
        event["pull_request"]["head"].update(repo={"full_name": self.OWN}, sha="h" * 40)
        event["pull_request"]["number"] = 7
        return event

    def push(self, repository=OWN):
        return {"repository": {"full_name": repository}}

    def labels(self, values):
        rows = json.loads(values["macos_matrix"])
        return [row["runner"] for row in rows], json.loads(values["windows_runner"]), json.loads(values["ios_runner"])

    def assert_hosted(self, values):
        rows, windows, ios = self.labels(values)
        self.assertEqual((windows, ios, json.loads(values["linux_runner"])), ("windows-2022", "xcode-27", "ubuntu-24.04"))
        self.assertTrue(all(not runner.startswith("rawlab-") for runner in rows), rows)

    def cases(self):
        return [
            ("push", self.push()),
            ("pull_request", self.same_repo_pull()),
            ("pull_request", self.same_repo_pull(draft=True)),
            ("pull_request", pull(external=True)),
            ("pull_request", self.same_repo_pull(base="main", head="release/0.18.0")),
            ("pull_request", self.same_repo_pull(head="hotfix/x")),
            *[("workflow_dispatch", {"inputs": {"platform": "all", "checks": checks}})
              for checks in selection.CHECK_GROUPS],
        ]

    def test_switched_off_routing_is_exactly_todays_hosted_routing(self):
        for event_name, event in self.cases():
            baseline = self.outputs(event_name, event)
            self.assert_hosted(baseline)
            for variable in ("", " ", ",", "nope", "linuxes", "linux-full", "rawlab-linux", "APPLES", "self-hosted",
                             "rawlab-apple", "apple-full", "windows-full,apple-full", "full"):
                with self.subTest(event=event_name, payload=event, variable=variable):
                    self.assertEqual(self.outputs(event_name, event, variable=variable), baseline)

    def test_trusted_automatic_models_runs_ask_for_this_runs_labels(self):
        for event_name, event in (("push", self.push()), ("pull_request", self.same_repo_pull())):
            with self.subTest(event=event_name):
                hosted = self.outputs(event_name, event)
                values = self.outputs(event_name, event, variable="apple, Windows")
                rows, windows, ios = self.labels(values)
                self.assertEqual(rows, [self.APPLE, self.APPLE], "the arm64 app row and its core CTest row")
                self.assertEqual((windows, ios), (self.WINDOWS, self.APPLE))
                for row, hosted_row in zip(json.loads(values["macos_matrix"]), json.loads(hosted["macos_matrix"])):
                    self.assertEqual(row, {**hosted_row, "runner": self.APPLE, "jobs": selection.LOCAL_MACOS_JOBS})
                strip = lambda v: {k: x for k, x in v.items() if k not in ("macos_matrix", "windows_runner", "ios_runner")}
                self.assertEqual(strip(values), strip(hosted))

    def test_a_reused_push_routes_nothing_and_any_other_push_routes_as_before(self):
        development = "refs/heads/development"
        reused = self.outputs("push", self.push(), variable="apple, windows", ref=development, tested_tree="77")
        self.assertEqual((reused["mode"], reused["reference"]), ("reuse", "77"))
        self.assertTrue(all(reused[platform] == "false" for platform in selection.PLATFORMS))
        self.assert_hosted(reused)
        needs = {"changes": {"result": "success", "outputs": reused}, "contracts": {"result": "success"},
                 "windows-batch-selection": {"result": "skipped"},
                 **{platform: {"result": "skipped"} for platform in selection.PLATFORMS}}
        self.assertEqual(selection.verify(needs, "push", run_id=self.RUN), [])
        rows = json.loads(reused["macos_matrix"])
        rows[0]["runner"] = self.APPLE
        needs["changes"]["outputs"] = {**reused, "macos_matrix": json.dumps(rows)}
        self.assertTrue(any("outside the locally routable groups (reuse/models)" in error
                            for error in selection.verify(needs, "push", run_id=self.RUN)))
        for ref in (development, "refs/heads/feature/x"):
            with self.subTest(ref=ref):
                values = self.outputs("push", self.push(), variable="apple, windows", ref=ref)
                self.assertEqual(values["mode"], "automatic")
                rows, windows, ios = self.labels(values)
                self.assertEqual((rows, windows, ios), ([self.APPLE, self.APPLE], self.WINDOWS, self.APPLE))
        values = self.outputs("pull_request", self.same_repo_pull(), variable="apple")
        self.assertEqual(values["tree"], "1" * 40)
        self.assertEqual(json.loads(values["record"])["platforms"], sorted(selection.PLATFORMS))

    def test_each_pool_switches_independently(self):
        rows, windows, ios = self.labels(self.outputs("push", self.push(), variable="apple"))
        self.assertEqual((rows, windows, ios), ([self.APPLE, self.APPLE], "windows-2022", self.APPLE))
        rows, windows, ios = self.labels(self.outputs("push", self.push(), variable="windows"))
        self.assertEqual((windows, ios), (self.WINDOWS, "xcode-27"))
        self.assertTrue(all(runner == "macos-26" for runner in rows))

    def full_gates(self):
        return [("release", self.same_repo_pull(base="main", head="release/0.18.0")),
                ("hotfix", self.same_repo_pull(head="hotfix/x"))]

    def test_the_full_gate_moves_only_its_arm64_rows_and_only_with_its_own_switch(self):
        strip = lambda v: {k: x for k, x in v.items() if k not in ("macos_matrix", "windows_runner", "ios_runner")}
        for case, event in self.full_gates():
            hosted = self.outputs("pull_request", event)
            self.assertEqual(hosted["checks"], "full")
            for variable in ("apple", "apple,windows", "apple-full", "full", "apple full", "windows,windows-full",
                             "apple-full,windows-full", "apple-fulls", "apple-models"):
                with self.subTest(case=case, variable=variable):
                    self.assertEqual(self.outputs("pull_request", event, variable=variable), hosted)
            for variable in ("apple,apple-full", " Apple , APPLE-Full ", self.EVERYTHING):
                with self.subTest(case=case, variable=variable):
                    values = self.outputs("pull_request", event, variable=variable)
                    self.assertEqual(strip(values), strip(hosted), "only runner labels differ")
                    rows, windows, ios = self.labels(values)
                    self.assertEqual((windows, ios), ("windows-2022", self.APPLE),
                                     "Windows stays hosted while iOS routes with apple-full")
                    expected = [{**row, "runner": self.APPLE, "jobs": selection.LOCAL_MACOS_JOBS}
                                if row["arch"] == "arm64" else row for row in json.loads(hosted["macos_matrix"])]
                    self.assertEqual(json.loads(values["macos_matrix"]), expected)
                    self.assertEqual([row["suite"] for row in expected if row["runner"] == self.APPLE], ["all", "ctest"])

    def test_the_full_switch_word_leaves_ordinary_runs_alone(self):
        for event_name, event in (("push", self.push()), ("pull_request", self.same_repo_pull())):
            with self.subTest(event=event_name):
                self.assertEqual(self.outputs(event_name, event, variable="apple,apple-full"),
                                 self.outputs(event_name, event, variable="apple"))

    def test_verify_accepts_a_routed_full_gate_and_rejects_jobs_it_keeps_hosted(self):
        for case, event in self.full_gates():
            values = self.outputs("pull_request", event, variable="apple,apple-full")
            needs = {"changes": {"result": "success", "outputs": values}, "contracts": {"result": "success"},
                     "windows-batch-selection": {"result": "skipped"},
                     **{platform: {"result": "success"} for platform in selection.PLATFORMS}}
            with self.subTest(case=case):
                self.assertEqual(selection.verify(needs, "pull_request", run_id=self.RUN), [])
            rows = json.loads(values["macos_matrix"])
            intel = [{**row, "runner": self.APPLE} if row["arch"] == "x86_64" else row for row in rows]
            ctest = [{**row, "jobs": "12"} if row["suite"] == "ctest" else row for row in rows]
            for field, bad, error in (
                    ("ios_runner", json.dumps(self.WINDOWS), f"iOS asks for an invalid local runner label: {self.WINDOWS}"),
                    ("windows_runner", json.dumps(self.WINDOWS),
                     "Windows routed to a local runner, but automatic/full keeps it hosted"),
                    ("macos_matrix", json.dumps(intel), f"macOS x86_64 asks for an invalid local runner label: {self.APPLE}"),
                    ("macos_matrix", json.dumps(ctest), "The full gate's macOS matrix must carry exactly its arm64 CTest row")):
                with self.subTest(case=case, field=field, error=error):
                    broken = {**needs, "changes": {"result": "success", "outputs": {**values, field: bad}}}
                    self.assertIn(error, selection.verify(broken, "pull_request", run_id=self.RUN))

    EVERYTHING = "apple,windows,apple-full,windows-full"
    ALL_POOLS = EVERYTHING + ",linux"

    def group_table(self):
        release = self.same_repo_pull(base="main", head="release/0.18.0")
        models = {"macos", "ios", "windows", "linux"}
        return [
            ("push", "push", self.push(), "automatic", "models", models),
            ("same-repository pull request", "pull_request", self.same_repo_pull(), "automatic", "models", models),
            ("release pull request", "pull_request", release, "automatic", "full", {"macos", "ios", "linux"}),
            ("hotfix pull request", "pull_request", self.same_repo_pull(head="hotfix/x"), "automatic", "full",
             {"macos", "ios", "linux"}),
            *[(f"manual {checks}", "workflow_dispatch", {"inputs": {"platform": "all", "checks": checks}},
               "manual", checks, set() if checks == "contracts" else {"linux"}) for checks in selection.CHECK_GROUPS],
        ]

    def test_the_group_table_decides_which_runs_route_locally(self):
        table = self.group_table()
        routable = {(mode, checks) for *_, mode, checks, jobs in table if jobs}
        self.assertEqual(set(selection.LOCAL_ROUTABLE_GROUPS), routable)
        self.assertEqual(selection.LOCAL_ROUTED_JOBS, {(mode, checks): jobs for *_, mode, checks, jobs in table if jobs})
        for mode in ("automatic", "manual"):
            for checks in selection.CHECK_GROUPS:
                with self.subTest(mode=mode, checks=checks):
                    self.assertEqual(selection.may_route_locally(mode, checks), (mode, checks) in routable)
        for case, event_name, event, mode, checks, jobs in table:
            with self.subTest(case=case):
                values = self.outputs(event_name, event, variable=self.ALL_POOLS)
                self.assertEqual((values["mode"], values["checks"]), (mode, checks))
                if jobs:
                    rows, windows, ios = self.labels(values)
                    arm = [runner for row, runner in zip(json.loads(values["macos_matrix"]), rows) if row["arch"] == "arm64"]
                    moved = {job for job, local in (("macos", set(arm) == {self.APPLE}), ("ios", ios == self.APPLE),
                                                    ("windows", windows == self.WINDOWS),
                                                    ("linux", json.loads(values["linux_runner"]) == self.LINUX))
                             if local}
                    self.assertEqual(moved, jobs)
                    self.assertTrue(all(row["runner"] == "macos-26-intel" for row in json.loads(values["macos_matrix"])
                                        if row["arch"] == "x86_64"))
                    continue
                self.assert_hosted(values)
                needs = self.verify_needs(self.outputs("push", self.push(), variable="apple,windows",
                                                       changed=["docs/x.md"]), mode=mode, checks=checks)
                self.assertTrue(any("outside the locally routable groups" in error
                                    for error in selection.verify(needs, run_id=self.RUN)), case)

    def test_untrusted_runs_stay_hosted_with_the_switch_on(self):
        for event_name, event in (
                ("pull_request", pull(external=True)),
                ("pull_request", pull()),
                ("pull_request", self.same_repo_pull(draft=True)),
                ("pull_request", pull(head="hotfix/x", external=True)),
                ("pull_request", pull(base="main", head="release/0.18.0")),
                ("pull_request", self.same_repo_pull(base="main", head="release/0.18.0", draft=True)),
                ("push", self.push("contributor/RawLab")),
                ("push", {}),
                ("workflow_dispatch", {"inputs": {"platform": "linux", "checks": "full"},
                                       "repository": {"full_name": "contributor/RawLab"}})):
            with self.subTest(event=event_name, payload=event):
                self.assert_hosted(self.outputs(event_name, event, variable=self.ALL_POOLS))

    def test_a_fork_cannot_pass_as_this_repository_by_case_or_prefix(self):
        for head in ("dancancer/RawLab-fork", "dancancer/RawLa", "contributor/dancancer/RawLab", ""):
            event = self.same_repo_pull()
            event["pull_request"]["head"]["repo"] = {"full_name": head}
            with self.subTest(head=head):
                self.assert_hosted(self.outputs("pull_request", event, variable="apple,windows,linux"))
        event = self.same_repo_pull()
        event["pull_request"]["head"]["repo"] = None
        self.assert_hosted(self.outputs("pull_request", event, variable="apple,windows,linux"))

    def test_untrusted_event_names_never_route_locally(self):
        config = {"mode": "automatic", "checks": "models"}
        event = self.same_repo_pull()
        for event_name in ("pull_request_target", "workflow_run", "issue_comment", "merge_group", "release", ""):
            with self.subTest(event=event_name):
                self.assertEqual(selection.local_routing_pools(event_name, event, config, False, self.OWN, self.RUN,
                                                               "apple,windows"), set())
        self.assertEqual(selection.local_routing_pools("pull_request", event, config, False, self.OWN, self.RUN,
                                                       "apple,windows"), {"apple", "windows"})

    def test_labels_are_single_and_bound_to_a_valid_run_id(self):
        for run_id in ("", "0", "abc", "12a", "-5", "1" * 21, "12 34"):
            with self.subTest(run_id=run_id):
                self.assert_hosted(self.outputs("push", self.push(), variable="apple,windows", run_id=run_id))
        self.assert_hosted(self.outputs("push", self.push(), variable="apple,windows", repository=""))
        values = self.outputs("push", self.push(), variable="apple,windows")
        rows, windows, ios = self.labels(values)
        for label in (*rows, windows, ios):
            self.assertIsInstance(label, str, "one label, never a list of generic labels")
            match = selection.LOCAL_LABEL.match(label)
            self.assertIsNotNone(match, label)
            self.assertEqual(match.group(2), self.RUN)
        self.assertEqual({*rows, windows, ios}, {self.APPLE, self.WINDOWS})

    def test_intel_rows_never_route_locally(self):
        for checks in selection.CHECK_GROUPS:
            rows, _ = selection.route_locally({"apple", "windows", "linux"}, self.RUN, selection.macos_matrix(checks),
                                              selection.hosted_runners(), {"macos", "ios", "windows", "linux"})
            with self.subTest(checks=checks):
                for row in rows:
                    if row["arch"] == "x86_64":
                        self.assertEqual(row["runner"], "macos-26-intel")
                    else:
                        self.assertEqual(row["runner"], self.APPLE)

    def verify_needs(self, values, mode="automatic", checks="models"):
        outputs = {key: values[key] for key in ("macos_matrix", "windows_runner", "ios_runner", "linux_runner")}
        outputs.update({platform: "false" for platform in selection.PLATFORMS}, mode=mode, scope="affected",
                       checks=checks, contracts="true", models="true", build="false", native="false",
                       cold="false", core_ctest="false")
        return {"changes": {"result": "success", "outputs": outputs}, "contracts": {"result": "success"},
                "windows-batch-selection": {"result": "skipped"},
                **{platform: {"result": "skipped"} for platform in selection.PLATFORMS}}

    def test_verify_accepts_routed_runs_and_rejects_labels_outside_the_rules(self):
        routed = self.outputs("push", self.push(), variable="apple,windows", changed=["docs/x.md"])
        self.assertEqual(selection.verify(self.verify_needs(routed), run_id=self.RUN), [])
        self.assertEqual(selection.verify(self.verify_needs(routed), run_id=None), [])
        self.assertTrue(any("invalid local runner label" in e for e in selection.verify(self.verify_needs(routed), run_id="999")))
        manual = selection.verify(self.verify_needs(routed, mode="manual"), run_id=self.RUN)
        self.assertIn("Windows routed to a local runner, but manual/models keeps it hosted", manual)
        self.assertIn("iOS routed to a local runner, but manual/models keeps it hosted", manual)
        contracts = selection.verify(self.verify_needs(routed, mode="manual", checks="contracts"), run_id=self.RUN)
        self.assertTrue(any("outside the locally routable groups (manual/contracts)" in e for e in contracts), contracts)
        for field, bad in (("windows_runner", json.dumps(f"rawlab-apple-{self.RUN}")),
                           ("ios_runner", json.dumps(f"rawlab-windows-{self.RUN}")),
                           ("ios_runner", json.dumps("rawlab-apple")),
                           ("ios_runner", json.dumps(f"rawlab-linux-{self.RUN}")),
                           ("linux_runner", json.dumps(f"rawlab-apple-{self.RUN}")),
                           ("linux_runner", json.dumps("rawlab-linux")),
                           ("macos_matrix", json.dumps([{"runner": self.APPLE, "arch": "x86_64", "jobs": "4"}]))):
            with self.subTest(field=field, bad=bad):
                needs = self.verify_needs(routed)
                needs["changes"]["outputs"][field] = bad
                self.assertTrue(any("invalid local runner label" in e for e in selection.verify(needs, run_id=self.RUN)))

    def passing_needs(self, values):
        batch = values["mode"] == "automatic" and values["checks"] == "models" and values["windows"] == "true"
        return {"changes": {"result": "success", "outputs": values},
                "contracts": {"result": "success" if values["contracts"] == "true" else "skipped"},
                "windows-batch-selection": {"result": "success" if batch else "skipped"},
                **{platform: {"result": "success" if values[platform] == "true" else "skipped"}
                   for platform in selection.PLATFORMS}}

    def linux_groups(self):
        return [("push", self.push()), ("pull_request", self.same_repo_pull()),
                *[("pull_request", event) for _, event in self.full_gates()],
                *[("workflow_dispatch", {"inputs": {"platform": platform, "checks": checks}})
                  for platform in ("linux", "all") for checks in ("models", "build", "native", "full")]]

    def test_every_trusted_linux_run_asks_for_the_linux_pool_with_its_word_alone(self):
        for event_name, event in self.linux_groups():
            hosted = self.outputs(event_name, event)
            self.assertEqual(hosted["linux"], "true")
            for variable in ("linux", " Linux ", "LINUX,windows-full,apple-full"):
                with self.subTest(event=event_name, payload=event, variable=variable):
                    values = self.outputs(event_name, event, variable=variable)
                    self.assertEqual(json.loads(values["linux_runner"]), self.LINUX)
                    self.assertEqual({**values, "linux_runner": hosted["linux_runner"]}, hosted,
                                     "only the Linux label differs")
                    self.assertEqual(selection.verify(self.passing_needs(values), event_name, run_id=self.RUN), [])
        own_manual = self.outputs(
            "workflow_dispatch",
            {"inputs": {"platform": "linux", "checks": "full"}, "repository": {"full_name": self.OWN}},
            variable="linux",
        )
        self.assertEqual(json.loads(own_manual["linux_runner"]), self.LINUX)

    def test_manual_runs_move_only_the_linux_job(self):
        for event_name, event in self.linux_groups():
            if event_name != "workflow_dispatch":
                continue
            with self.subTest(payload=event):
                values = self.outputs(event_name, event, variable=self.ALL_POOLS)
                self.assertEqual(json.loads(values["linux_runner"]), self.LINUX)
                rows, windows, ios = self.labels(values)
                self.assertEqual((windows, ios), ("windows-2022", "xcode-27"))
                self.assertTrue(all(not runner.startswith("rawlab-") for runner in rows), rows)
                self.assertEqual(selection.verify(self.passing_needs(values), event_name, run_id=self.RUN), [])
        contracts = self.outputs("workflow_dispatch", {"inputs": {"platform": "linux", "checks": "contracts"}},
                                 variable=self.ALL_POOLS)
        self.assertEqual(contracts["linux"], "false")
        self.assert_hosted(contracts)

    def test_linux_stays_hosted_without_its_own_word(self):
        for event_name, event in self.linux_groups():
            for variable in ("apple,windows,apple-full,windows-full", "linux-full", "linuxes", "rawlab-linux"):
                with self.subTest(event=event_name, payload=event, variable=variable):
                    values = self.outputs(event_name, event, variable=variable)
                    self.assertEqual(json.loads(values["linux_runner"]), "ubuntu-24.04")

    def test_verify_rejects_linux_labels_outside_the_rules(self):
        values = self.outputs("workflow_dispatch", {"inputs": {"platform": "linux", "checks": "full"}}, variable="linux")
        self.assertEqual(values["cold"], "true", "the manual cold gate routes locally too")
        needs = self.passing_needs(values)
        self.assertEqual(selection.verify(needs, "workflow_dispatch", run_id=self.RUN), [])
        for field, bad, error in (
                ("linux_runner", json.dumps(self.APPLE), f"Linux asks for an invalid local runner label: {self.APPLE}"),
                ("linux_runner", json.dumps("rawlab-linux-999"),
                 "Linux asks for an invalid local runner label: rawlab-linux-999"),
                ("ios_runner", json.dumps(self.LINUX), f"iOS asks for an invalid local runner label: {self.LINUX}"),
                ("windows_runner", json.dumps(self.WINDOWS),
                 "Windows routed to a local runner, but manual/full keeps it hosted"),
                ("ios_runner", json.dumps(self.APPLE), "iOS routed to a local runner, but manual/full keeps it hosted")):
            with self.subTest(field=field, bad=bad):
                broken = {**needs, "changes": {"result": "success", "outputs": {**values, field: bad}}}
                self.assertIn(error, selection.verify(broken, "workflow_dispatch", run_id=self.RUN))
        reused = self.outputs("push", self.push(), variable="linux", ref="refs/heads/development", tested_tree="77")
        self.assertEqual(json.loads(reused["linux_runner"]), "ubuntu-24.04", "a reused push routes nothing")
        broken = {"changes": {"result": "success", "outputs": {**reused, "linux_runner": json.dumps(self.LINUX)}},
                  "contracts": {"result": "success"}, "windows-batch-selection": {"result": "skipped"},
                  **{platform: {"result": "skipped"} for platform in selection.PLATFORMS}}
        self.assertIn("Linux routed to a local runner outside the locally routable groups (reuse/models)",
                      selection.verify(broken, "push", run_id=self.RUN))

    def test_verify_recognises_the_local_core_ctest_row(self):
        values = self.outputs("push", self.push(), variable="apple")
        needs = self.verify_needs(values)
        needs["changes"]["outputs"].update(macos="true", core_ctest="true")
        needs["macos"] = {"result": "success"}
        self.assertEqual(selection.verify(needs, run_id=self.RUN), [])
        rows = json.loads(values["macos_matrix"])
        rows[1]["jobs"] = "12"
        needs["changes"]["outputs"]["macos_matrix"] = json.dumps(rows)
        self.assertIn("Core code changed but the macOS matrix has no core CTest row", selection.verify(needs, run_id=self.RUN))


TREE = "1" * 40
OTHER_TREE = "2" * 40


def record_archive(record, name=None):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as bundle:
        bundle.writestr(name or selection.TREE_RECORD_FILE, record if isinstance(record, (str, bytes)) else json.dumps(record))
    return buffer.getvalue()


class TreeReuseLookupTests(unittest.TestCase):
    WORKFLOW_ID = 7
    REPOSITORY = "o/r"

    @staticmethod
    def run_payload(run_id, **fields):
        run = {"id": run_id, "workflow_id": TreeReuseLookupTests.WORKFLOW_ID, "event": "pull_request",
               "head_repository": {"full_name": TreeReuseLookupTests.REPOSITORY}, "status": "completed",
               "conclusion": "success", "head_sha": f"head{run_id}"}
        run.update(fields)
        return run

    @staticmethod
    def record(run_id, **fields):
        record = {"version": selection.TREE_RECORD_VERSION, "tree": TREE, "merge_sha": "m", "head_sha": f"head{run_id}",
                  "base_sha": "b", "event": "pull_request", "pull_request": 5, "draft": False, "mode": "automatic",
                  "checks": "models", "platforms": ["android", "macos", "windows"], "sub_checks": ["core_ctest"]}
        record.update(fields)
        return record

    @staticmethod
    def artifact(artifact_id, run_id, **fields):
        artifact = {"id": artifact_id, "name": selection.TREE_ARTIFACT_PREFIX + TREE, "expired": False, "size_in_bytes": 400,
                    "workflow_run": {"id": run_id, "repository_id": 1, "head_repository_id": 1, "head_sha": f"head{run_id}"}}
        artifact.update(fields)
        return artifact

    def lookup(self, artifacts, runs=None, records=None, platforms=("macos", "windows"), sub_checks=("core_ctest",),
               get_error=None, download_error=None, merged_head="head3"):
        calls, names = [], []
        runs = runs or {}
        records = records or {}
        pages = artifacts if callable(artifacts) else (lambda page: artifacts[page - 1] if page <= len(artifacts) else [])

        def get(path):
            calls.append(path)
            if get_error and get_error[0] in path:
                raise get_error[1]
            if path == "actions/workflows/ci.yml":
                return {"id": self.WORKFLOW_ID}
            if path.startswith("actions/artifacts?"):
                query = urllib.parse.parse_qs(urllib.parse.urlsplit(path).query)
                names.append(query["name"])
                return {"artifacts": pages(int(query["page"][0]))}
            run_id = int(path.rsplit("/", 1)[1])
            return runs.get(run_id) or self.run_payload(run_id)

        def download(path):
            calls.append(path)
            if download_error:
                raise download_error
            artifact_id = int(path.split("/")[2])
            payload = records.get(artifact_id)
            return payload if isinstance(payload, bytes) else record_archive(payload or self.record(artifact_id // 10))

        with contextlib.redirect_stdout(io.StringIO()) as log:
            reference, note = selection.github_tree_reference(TREE, merged_head, set(platforms), set(sub_checks),
                                                              "ci.yml", repository=self.REPOSITORY, get=get,
                                                              download=download)
        self.log = log.getvalue()
        self.assertTrue(all(name == [selection.TREE_ARTIFACT_PREFIX + TREE] for name in names), names)
        return reference, note, calls

    def test_a_passing_same_repository_run_of_this_tree_is_reused(self):
        reference, note, calls = self.lookup([[self.artifact(30, 3)]])
        self.assertEqual(reference, 3)
        self.assertIn(TREE, note)
        self.assertEqual(calls, ["actions/workflows/ci.yml",
                                 f"actions/artifacts?name={selection.TREE_ARTIFACT_PREFIX}{TREE}&per_page=20&page=1",
                                 "actions/runs/3", "actions/artifacts/30/zip"])

    def test_no_record_or_another_tree_is_not_reused(self):
        self.assertEqual(self.lookup([[]])[:2], (None, f"no pull_request run published tree {TREE}"))
        renamed = self.artifact(30, 3, name=selection.TREE_ARTIFACT_PREFIX + OTHER_TREE)
        self.assertIsNone(self.lookup([[renamed]])[0])
        reference, note, _ = self.lookup([[self.artifact(30, 3)]], records={30: record_archive(self.record(3, tree=OTHER_TREE))})
        self.assertIsNone(reference)
        self.assertIn("tested another tree", note)

    def test_fork_runs_are_not_reused(self):
        reference, note, calls = self.lookup([[self.artifact(30, 3)]],
                                             runs={3: self.run_payload(3, head_repository={"full_name": "fork/r"})})
        self.assertIsNone(reference)
        self.assertIn("head repository is not this repository", note)
        self.assertNotIn("actions/artifacts/30/zip", calls, "a fork's record is never read")
        for head in (None, {}):
            with self.subTest(head_repository=head):
                self.assertIsNone(self.lookup([[self.artifact(30, 3)]], runs={3: self.run_payload(3, head_repository=head)})[0])
        fork_artifact = self.artifact(30, 3, workflow_run={"id": 3, "repository_id": 1, "head_repository_id": 2})
        reference, _, calls = self.lookup([[fork_artifact]])
        self.assertIsNone(reference)
        self.assertNotIn("actions/runs/3", calls)

    def test_a_record_from_an_unmerged_pull_request_is_rejected(self):
        forged = self.artifact(90, 9)
        reference, note, calls = self.lookup([[forged]], records={90: record_archive(
            self.record(9, platforms=list(selection.PLATFORMS), sub_checks=list(selection.SUB_CHECKS)))})
        self.assertIsNone(reference)
        self.assertIn("not a run of the head this push merged", note)
        self.assertNotIn("actions/artifacts/90/zip", calls, "the record of another head is never read")
        self.assertEqual(self.lookup([[forged, self.artifact(30, 3)]])[0], 3)

    def test_unfinished_runs_are_not_reused(self):
        for status in ("queued", "in_progress", "waiting", None):
            for conclusion in (None, "success"):
                with self.subTest(status=status, conclusion=conclusion):
                    run = self.run_payload(3, status=status, conclusion=conclusion)
                    self.assertIsNone(self.lookup([[self.artifact(30, 3)]], runs={3: run})[0])

    def test_failed_or_cancelled_runs_are_not_reused(self):
        for conclusion in ("failure", "cancelled", "skipped", "timed_out", "action_required", "neutral", None):
            with self.subTest(conclusion=conclusion):
                run = self.run_payload(3, conclusion=conclusion)
                reference, note, _ = self.lookup([[self.artifact(30, 3)]], runs={3: run})
                self.assertIsNone(reference)
                self.assertIn(f"conclusion {conclusion}", note)

    def test_other_workflows_and_events_are_not_reused(self):
        for fields in ({"workflow_id": 8}, {"workflow_id": None}, {"event": "push"}, {"event": "workflow_dispatch"}):
            with self.subTest(**fields):
                self.assertIsNone(self.lookup([[self.artifact(30, 3)]], runs={3: self.run_payload(3, **fields)})[0])

    def test_draft_and_edit_records_are_not_reused(self):
        for fields in ({"draft": True}, {"draft": None}, {"draft": "false"}, {"mode": "edit"}, {"mode": "manual"},
                       {"event": "push"}):
            with self.subTest(**fields):
                records = {30: record_archive(self.record(3, **fields))}
                self.assertIsNone(self.lookup([[self.artifact(30, 3)]], records=records)[0])

    def test_another_check_group_is_not_reused(self):
        for checks in ("full", "build", "native", "contracts", None):
            with self.subTest(checks=checks):
                reference, note, _ = self.lookup([[self.artifact(30, 3)]], records={30: record_archive(self.record(3, checks=checks))})
                self.assertIsNone(reference)
                self.assertIn(f"check group {checks}", note)

    def test_records_that_skipped_a_selected_check_are_not_reused(self):
        for fields, missing in (({"platforms": ["macos"]}, "windows"), ({"platforms": []}, "macos, windows"),
                                ({"sub_checks": []}, "core_ctest"), ({"sub_checks": ["d3d11_shader"]}, "core_ctest")):
            with self.subTest(**fields):
                reference, note, _ = self.lookup([[self.artifact(30, 3)]], records={30: record_archive(self.record(3, **fields))})
                self.assertIsNone(reference)
                self.assertIn(f"did not run {missing}", note)
        for fields in ({"platforms": "macos,windows"}, {"platforms": None}, {"sub_checks": [1]}):
            with self.subTest(unreadable=fields):
                self.assertIsNone(self.lookup([[self.artifact(30, 3)]], records={30: record_archive(self.record(3, **fields))})[0])
        self.assertEqual(self.lookup([[self.artifact(30, 3)]], platforms=("macos",), sub_checks=())[0], 3)

    def test_the_record_must_belong_to_the_run_the_api_reports(self):
        records = {30: record_archive(self.record(3, head_sha="someone-else"))}
        reference, note, _ = self.lookup([[self.artifact(30, 3)]], records=records)
        self.assertIsNone(reference)
        self.assertIn("record head differs", note)
        for fields in ({"version": 2}, {"version": None}):
            with self.subTest(**fields):
                self.assertIsNone(self.lookup([[self.artifact(30, 3)]], records={30: record_archive(self.record(3, **fields))})[0])

    def test_a_later_candidate_can_vouch_for_the_tree(self):
        artifacts = [[self.artifact(40, 4), self.artifact(30, 3)]]
        reference, _, calls = self.lookup(artifacts, runs={4: self.run_payload(4, conclusion="failure", head_sha="head3")})
        self.assertEqual(reference, 3)
        self.assertNotIn("actions/artifacts/40/zip", calls)

    def test_expired_or_oversized_records_are_not_read(self):
        for fields in ({"expired": True}, {"expired": None}, {"size_in_bytes": selection.TREE_RECORD_BYTES + 1},
                       {"size_in_bytes": None}):
            with self.subTest(**fields):
                reference, _, calls = self.lookup([[self.artifact(30, 3, **fields)]])
                self.assertIsNone(reference)
                self.assertNotIn("actions/artifacts/30/zip", calls)

    def test_lookup_errors_fail_closed(self):
        import urllib.error
        url = "https://api.github.com/repos/o/r/actions/artifacts"
        for label, kwargs in (
                ("transport", {"get_error": ("actions/artifacts?", urllib.error.URLError("unreachable"))}),
                ("http 403", {"get_error": ("actions/runs/", urllib.error.HTTPError(url, 403, "rate limited", {}, None))}),
                ("workflow", {"get_error": ("actions/workflows/", KeyError("id"))}),
                ("download 410", {"download_error": urllib.error.HTTPError(url, 410, "Gone", {}, None)}),
                ("download timeout", {"download_error": TimeoutError("timed out")}),
                ("not a zip", {"records": {30: b"<html>error</html>"}}),
                ("no record file", {"records": {30: record_archive(self.record(3), name="other.json")}}),
                ("not json", {"records": {30: record_archive("{not json")}}),
                ("not an object", {"records": {30: record_archive("[1, 2]")}})):
            with self.subTest(label):
                reference, note, _ = self.lookup([[self.artifact(30, 3)]], **kwargs)
                self.assertIsNone(reference)
        for label, artifact in (("no run", {"id": 30, "name": selection.TREE_ARTIFACT_PREFIX + TREE, "expired": False}),
                                ("null run", self.artifact(30, 3, workflow_run=None))):
            with self.subTest(label):
                reference, note, _ = self.lookup([[artifact]])
                self.assertIsNone(reference)
                self.assertIn("lookup failed", note)

    def test_any_other_failure_falls_back_to_the_push_checks_with_one_log_line(self):
        import http.client
        import zlib
        nested = "[" * 100000 + "]" * 100000
        for label, kwargs in (
                ("truncated body", {"download_error": http.client.IncompleteRead(b"partial", 10)}),
                ("corrupt deflate", {"download_error": zlib.error("invalid stored block lengths")}),
                ("encrypted zip", {"download_error": RuntimeError("File is encrypted, password required")}),
                ("unsupported compression", {"download_error": NotImplementedError("compression method")}),
                ("deeply nested json", {"records": {30: record_archive(nested)}}),
                ("listing", {"get_error": ("actions/artifacts?", RuntimeError("unexpected"))})):
            with self.subTest(label):
                reference, note, _ = self.lookup([[self.artifact(30, 3)]], **kwargs)
                self.assertIsNone(reference)
                self.assertIn("lookup failed", note)
                warnings = [line for line in self.log.splitlines() if line.startswith("::warning::")]
                self.assertEqual(len(warnings), 1, self.log)
                self.assertIn("running this push's own checks", warnings[0])

    def test_pagination_and_candidates_are_bounded(self):
        pages = []
        def endless(page):
            pages.append(page)
            return [self.artifact(page * 1000 + index * 10, page * 100 + index)
                    for index in range(selection.TREE_ARTIFACT_PAGE_SIZE)]
        failing = lambda run_id: self.run_payload(run_id, conclusion="failure")
        runs = {page * 100 + index: failing(page * 100 + index)
                for page in range(1, 5) for index in range(selection.TREE_ARTIFACT_PAGE_SIZE)}
        reference, _, calls = self.lookup(endless, runs=runs)
        self.assertIsNone(reference)
        self.assertEqual(pages, list(range(1, selection.TREE_ARTIFACT_PAGES + 1)))
        self.assertEqual(len([path for path in calls if path.startswith("actions/runs/")]), selection.TREE_CANDIDATES)
        self.assertLessEqual(len(calls), 1 + selection.TREE_ARTIFACT_PAGES + 2 * selection.TREE_CANDIDATES)
        pages.clear()
        self.lookup(lambda page: pages.append(page) or [self.artifact(30, 3)])
        self.assertEqual(pages, [1])


class TreeReuseDownloadTransportTests(unittest.TestCase):
    def test_the_token_reaches_the_api_but_not_the_storage_redirect(self):
        import http.server
        import threading
        seen = {}
        archive = record_archive({"tree": TREE})

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                seen[self.path.split("?")[0]] = self.headers.get("Authorization")
                if self.path.startswith("/api/repos/o/r/actions/artifacts/30/zip"):
                    self.send_response(302)
                    self.send_header("Location", f"http://127.0.0.1:{self.server.server_port}/storage/blob?sig=x")
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Length", str(len(archive)))
                self.end_headers()
                self.wfile.write(archive)

            def log_message(self, *_):
                pass

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        env = {"GITHUB_API_URL": f"http://127.0.0.1:{server.server_port}/api", "GITHUB_REPOSITORY": "o/r",
               "GITHUB_TOKEN": "fake-token-for-tests"}
        try:
            with mock.patch.dict(os.environ, env, clear=True), \
                    mock.patch.dict(os.environ, {"no_proxy": "*", "NO_PROXY": "*"}):
                data = selection._github_download("actions/artifacts/30/zip")
        finally:
            server.shutdown()
            server.server_close()
        self.assertEqual(data, archive)
        self.assertEqual(seen, {"/api/repos/o/r/actions/artifacts/30/zip": "Bearer fake-token-for-tests",
                                "/storage/blob": None})

    def test_oversized_archives_are_refused(self):
        class Response(io.BytesIO):
            def __enter__(self):
                return self
        big = Response(b"x" * (selection.TREE_RECORD_BYTES + 1))
        env = {"GITHUB_REPOSITORY": "o/r", "GITHUB_TOKEN": "t"}
        with mock.patch.dict(os.environ, env, clear=True), \
                mock.patch.object(selection.urllib.request, "urlopen", lambda request, timeout=None: big):
            with self.assertRaises(ValueError):
                selection._github_download("actions/artifacts/30/zip")


class TreeReuseEligibilityTests(unittest.TestCase):
    MODELS = {"mode": "automatic", "platform": "affected", "checks": "models", "contracts": True}

    def blocker(self, event_name="push", ref=selection.REUSE_REF, config=None, platforms=("macos",), cold=False,
                draft=False, paths=("RawLabMac/Sources/A.swift",)):
        return selection.tree_reuse_blocker(event_name, ref, config or self.MODELS, set(platforms), cold, draft,
                                            None if paths is None else list(paths))

    def test_only_ordinary_development_pushes_may_reuse(self):
        self.assertIsNone(self.blocker())
        for label, kwargs in (("pull request", {"event_name": "pull_request", "ref": "refs/pull/1/merge"}),
                              ("manual", {"event_name": "workflow_dispatch",
                                          "config": {**self.MODELS, "mode": "manual", "platform": "all"}}),
                              ("schedule", {"event_name": "schedule"}),
                              ("main push", {"ref": "refs/heads/main"}),
                              ("release push", {"ref": "refs/heads/release/0.18.0"}),
                              ("hotfix push", {"ref": "refs/heads/hotfix/x"}),
                              ("full group", {"config": {**self.MODELS, "checks": "full"}}),
                              ("build group", {"config": {**self.MODELS, "checks": "build"}}),
                              ("cold", {"cold": True}),
                              ("draft", {"draft": True}),
                              ("no platform", {"platforms": ()}),
                              ("diff unavailable", {"paths": None})):
            with self.subTest(label):
                self.assertIsNotNone(self.blocker(**kwargs))

    def test_exact_cache_key_inputs_make_the_push_run_in_full(self):
        for path in (".github/workflows/ci.yml", "scripts/ci/affected_platforms.py", "scripts/ci/native_cache.py",
                     "Shared/assets-manifest.json", "lutools/x3f-bridge/src/lib.rs", "lutools/x3f-bridge/Cargo.lock",
                     "lutools/cmake/LibRawSources.cmake", "lutools/cmake/libraw/CMakeLists.txt",
                     "lutools/third_party/lensfun/db.xml", "lutools/third_party/libraw/version.txt",
                     "RawLabMac/scripts/build-dependencies.sh", "RawLabMac/build.sh", "RawLabWindows/build.ps1",
                     "RawLabAndroid/settings.gradle.kts", "RawLabAndroid/app/build.gradle.kts",
                     "lutools/platform/ios/build-framework.sh",
                     "lutools/platform/linux/verify-headless.sh"):
            with self.subTest(path=path):
                self.assertTrue(selection.cache_key_input(path))
                self.assertIn("exact cache key inputs changed", self.blocker(paths=("README.md", path)))
        self.assertIn("lutools/platform/linux/verify-headless.sh", selection.CACHE_KEY_INPUTS)
        for path in ("lutools/src/pipeline/sdr/pipeline.cpp", "RawLabMac/Sources/Editor/A.swift", "RawLabMac/tests/editing/edit-model.sh",
                     "lutools/third_party/lensfun/data/db/x.xml", "lutools/cmake/README", "RawLabAndroid/app/src/main/A.kt",
                     "scripts/ci/test_workflow.py", ".github/workflows/ci-retry.yml", "Shared/assets-manifest.jsonx"):
            with self.subTest(path=path):
                self.assertFalse(selection.cache_key_input(path))

    def pull_event(self, head="o/r", base="o/r", draft=False):
        event = pull(draft=draft)
        event["pull_request"].update(number=9)
        event["pull_request"]["head"].update(sha="h", repo=None if head is None else {"full_name": head})
        event["pull_request"]["base"]["repo"] = {"full_name": base}
        return event

    def record(self, event_name="pull_request", event=None, config=None, platforms=("macos", "android"), draft=False,
               sub_checks=("core_ctest",)):
        revisions = lambda: (TREE, "merge", "base")
        return selection.tested_tree_record(event_name, event or self.pull_event(), config or self.MODELS,
                                            set(platforms), draft, set(sub_checks), revisions)

    def test_ready_internal_pull_requests_record_what_they_test(self):
        self.assertEqual(self.record(), {
            "version": selection.TREE_RECORD_VERSION, "tree": TREE, "merge_sha": "merge", "head_sha": "h",
            "base_sha": "base", "event": "pull_request", "pull_request": 9, "draft": False, "mode": "automatic",
            "checks": "models", "platforms": ["android", "macos"], "sub_checks": ["core_ctest"]})

    def test_forks_drafts_and_other_events_record_nothing(self):
        for label, kwargs in (("fork", {"event": self.pull_event(head="fork/r")}),
                              ("deleted fork", {"event": self.pull_event(head=None)}),
                              ("no repositories", {"event": pull()}),
                              ("draft flag", {"draft": True}),
                              ("draft payload", {"event": self.pull_event(draft=True)}),
                              ("no platform", {"platforms": ()}),
                              ("full release gate", {"config": {**self.MODELS, "checks": "full"}}),
                              ("push", {"event_name": "push", "event": {}}),
                              ("edit", {"config": {**self.MODELS, "mode": "edit"}}),
                              ("manual", {"event_name": "workflow_dispatch", "config": {**self.MODELS, "mode": "manual"}})):
            with self.subTest(label):
                self.assertIsNone(self.record(**kwargs))

    def test_the_record_leaves_the_selection_as_one_output_line(self):
        revisions = lambda: (TREE, "merge", "base")
        args = ("pull_request", self.pull_event(), self.MODELS, {"macos"}, False, set())
        outputs = dict(selection.tested_tree_outputs(*args, revisions=revisions))
        self.assertEqual(set(outputs), {"tree", "record"})
        self.assertEqual(outputs["tree"], TREE)
        self.assertNotIn("\n", outputs["record"])
        self.assertEqual(json.loads(outputs["record"]), self.record(platforms=("macos",), sub_checks=()))
        fork = ("pull_request", self.pull_event(head="fork/r"), self.MODELS, {"macos"}, False, set())
        self.assertEqual(selection.tested_tree_outputs(*fork, revisions=revisions), [])
        def broken():
            raise subprocess.CalledProcessError(128, "git rev-parse")
        with contextlib.redirect_stdout(io.StringIO()) as log:
            self.assertEqual(selection.tested_tree_outputs(*args, revisions=broken), [])
        self.assertIn("::warning::", log.getvalue())

    def test_only_a_merge_commit_names_the_head_it_merged(self):
        with tempfile.TemporaryDirectory() as directory:
            def git(*args):
                return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid",
                                       "-c", "commit.gpgsign=false", *args], cwd=directory, check=True,
                                      capture_output=True, text=True).stdout.strip()
            git("init", "-q", "-b", "development")
            Path(directory, "a").write_text("a")
            git("add", "a")
            git("commit", "-q", "-m", "base")
            git("checkout", "-q", "-b", "feature")
            Path(directory, "b").write_text("b")
            git("add", "b")
            git("commit", "-q", "-m", "feature")
            head = git("rev-parse", "HEAD")
            git("checkout", "-q", "development")
            git("merge", "-q", "--no-ff", "-m", "merge", "feature")
            with contextlib.chdir(directory):
                self.assertEqual(selection.git_merge_revisions(), (git("rev-parse", "HEAD^{tree}"), head))
                git("checkout", "-q", "feature")
                with self.assertRaises(subprocess.CalledProcessError):
                    selection.git_merge_revisions()


class TreeReuseSelectionOutputTests(unittest.TestCase):
    def outputs(self, event_name, event, ref, files, lookup=None, merge=(TREE, "head3")):
        with tempfile.TemporaryDirectory() as directory:
            event_path, output_path = Path(directory, "event.json"), Path(directory, "output")
            event_path.write_text(json.dumps(event))
            env = {"GITHUB_EVENT_NAME": event_name, "GITHUB_EVENT_PATH": str(event_path), "GITHUB_OUTPUT": str(output_path),
                   "GITHUB_SHA": "m", "GITHUB_REF": ref, "GITHUB_REPOSITORY": "o/r",
                   "GITHUB_WORKFLOW_REF": f"o/r/.github/workflows/ci.yml@{ref}"}
            calls = []
            def tree_lookup(tree, merged_head, platforms, sub_checks, workflow):
                calls.append((tree, merged_head, set(platforms), set(sub_checks), workflow))
                return lookup(tree) if lookup else (None, "no pull_request run published tree")
            def merge_revisions():
                if merge is None:
                    raise subprocess.CalledProcessError(128, "git rev-parse HEAD^2")
                return merge
            with mock.patch.dict(os.environ, env, clear=True), \
                    mock.patch.object(sys, "argv", ["affected_platforms.py", "select"]), \
                    mock.patch.object(selection, "git_changed_files", lambda base: list(files)), \
                    mock.patch.object(selection, "github_last_success", lambda event: "verified"), \
                    mock.patch.object(selection, "git_revisions", lambda: (TREE, "m", "base")), \
                    mock.patch.object(selection, "git_merge_revisions", merge_revisions), \
                    mock.patch.object(selection, "github_tree_reference", tree_lookup), \
                    contextlib.redirect_stdout(io.StringIO()) as log:
                self.assertEqual(selection.main(), 0)
            values = dict(line.split("=", 1) for line in output_path.read_text().splitlines())
            return values, calls, log.getvalue()

    CORE_AND_WINDOWS = ("lutools/src/pipeline/sdr/pipeline.cpp", "RawLabWindows/App.xaml.cs")

    def test_a_development_push_reuses_a_run_that_covered_its_own_selection(self):
        values, calls, log = self.outputs("push", {}, selection.REUSE_REF, self.CORE_AND_WINDOWS,
                                             lookup=lambda tree: (77, f"pull_request run 77 verified tree {tree}"))
        self.assertEqual(calls, [(TREE, "head3", set(selection.PLATFORMS), {"core_ctest", "d3d11_build"}, "ci.yml")])
        self.assertEqual({key: values[key] for key in (*selection.PLATFORMS, *selection.SUB_CHECKS)},
                         dict.fromkeys((*selection.PLATFORMS, *selection.SUB_CHECKS), "false"))
        self.assertEqual((values["mode"], values["reference"], values["tree"], values["contracts"], values["checks"]),
                         ("reuse", "77", TREE, "true", "models"))
        self.assertIn("pull_request run 77 verified tree", log)
        needs = {"changes": {"result": "success", "outputs": values}, "contracts": {"result": "success"},
                 "windows-batch-selection": {"result": "skipped"},
                 **{platform: {"result": "skipped"} for platform in selection.PLATFORMS}}
        self.assertEqual(selection.verify(needs, "push"), [])

    def test_a_push_without_a_covering_run_selects_its_checks_as_before(self):
        values, calls, log = self.outputs("push", {}, selection.REUSE_REF, ("RawLabAndroid/app/src/main/A.kt",))
        self.assertEqual(len(calls), 1)
        self.assertEqual((values["mode"], values["android"], values["macos"]), ("automatic", "true", "false"))
        self.assertNotIn("tree", values)
        self.assertNotIn("reference", values)
        self.assertIn("no pull_request run published tree", log)

    def test_a_push_that_is_not_a_merge_commit_runs_its_own_checks(self):
        values, calls, log = self.outputs("push", {}, selection.REUSE_REF, ("RawLabAndroid/app/src/main/A.kt",),
                                          lookup=lambda tree: (77, "should not be asked"), merge=None)
        self.assertEqual(calls, [])
        self.assertEqual((values["mode"], values["android"]), ("automatic", "true"))
        self.assertIn("no tree reuse: not a merge commit", log)

    def test_pushes_that_may_not_reuse_never_look_up_a_tree(self):
        for label, ref, files in (("cache key input", selection.REUSE_REF, (".github/workflows/ci.yml",)),
                                  ("docs only", selection.REUSE_REF, ("docs/process/x.md",)),
                                  ("another branch", "refs/heads/main", ("RawLabAndroid/app/src/main/A.kt",))):
            with self.subTest(label):
                values, calls, _ = self.outputs("push", {}, ref, files)
                self.assertEqual(calls, [])
                self.assertEqual(values["mode"], "automatic")

    def internal_pull(self, **kwargs):
        event = pull(**kwargs)
        event["pull_request"].update(number=9)
        event["pull_request"]["head"].update(sha="h", repo={"full_name": "o/r"})
        event["pull_request"]["base"]["repo"] = {"full_name": "o/r"}
        return event

    def test_pull_requests_publish_their_tested_tree_and_never_look_one_up(self):
        values, calls, _ = self.outputs("pull_request", self.internal_pull(), "refs/pull/9/merge",
                                        ("RawLabAndroid/app/src/main/A.kt",))
        self.assertEqual(calls, [])
        self.assertEqual((values["mode"], values["tree"]), ("automatic", TREE))
        record = json.loads(values["record"])
        self.assertEqual((record["tree"], record["platforms"], record["sub_checks"], record["pull_request"]),
                         (TREE, ["android"], [], 9))
        fork = pull(external=True)
        fork["pull_request"]["head"]["sha"] = "h"
        release = self.internal_pull()
        release["pull_request"]["head"]["ref"] = "release/0.18.0"
        for label, event in (("fork", fork), ("draft", self.internal_pull(draft=True)), ("release", release)):
            with self.subTest(label):
                values, calls, _ = self.outputs("pull_request", event, "refs/pull/9/merge",
                                                ("RawLabAndroid/app/src/main/A.kt",))
                self.assertEqual(calls, [])
                self.assertNotIn("tree", values)
                self.assertNotIn("record", values)


class TreeReuseVerifyTests(unittest.TestCase):
    def needs(self, **changes):
        outputs = {**{flag: "false" for flag in (*selection.PLATFORMS, *selection.SUB_CHECKS)},
                   "mode": "reuse", "scope": "affected", "checks": "models", "cold": "false", "draft": "false",
                   "contracts": "true", "models": "true", "reference": "77", "tree": TREE}
        results = {"changes": "success", "contracts": "success", "windows-batch-selection": "skipped",
                   **{platform: "skipped" for platform in selection.PLATFORMS}}
        for key, value in changes.items():
            (results if key in results else outputs)[key.replace("_job", "")] = value
        return {job: {"result": result, **({"outputs": outputs} if job == "changes" else {})}
                for job, result in results.items()}

    def test_a_reused_push_passes_only_with_its_reference(self):
        self.assertEqual(selection.verify(self.needs(), "push"), [])
        for label, kwargs, event in (
                ("pull request", {}, "pull_request"), ("manual", {}, "workflow_dispatch"), ("no event", {}, None),
                ("no reference", {"reference": ""}, "push"), ("edit verdict", {"reference": "success"}, "push"),
                ("zero", {"reference": "0"}, "push"), ("no tree", {"tree": ""}, "push"),
                ("short tree", {"tree": "abc"}, "push"),
                ("platform selected", {"android": "true"}, "push"), ("sub-check", {"core_ctest": "true"}, "push"),
                ("full", {"checks": "full"}, "push"), ("cold", {"cold": "true"}, "push"),
                ("draft", {"draft": "true"}, "push"), ("no contracts", {"contracts": "false"}, "push"),
                ("platform ran", {"macos": "success"}, "push"), ("platform failed", {"ios": "failure"}, "push"),
                ("batch ran", {"windows-batch-selection": "success"}, "push"),
                ("contracts failed", {"contracts": "failure"}, "push"),
                ("contracts skipped", {"contracts": "skipped"}, "push"),
                ("selection failed", {"changes": "failure"}, "push")):
            with self.subTest(label):
                self.assertTrue(selection.verify(self.needs(**kwargs), event))

    def test_ci_result_summary_names_the_reused_run(self):
        outputs = self.needs()["changes"]["outputs"]
        with mock.patch.dict(os.environ, {"GITHUB_SERVER_URL": "https://github.com", "GITHUB_REPOSITORY": "o/r"}):
            summary = selection.reuse_summary(outputs)
        self.assertIn("https://github.com/o/r/actions/runs/77", summary)
        self.assertIn(TREE, summary)
        self.assertEqual(selection.reuse_summary({**outputs, "mode": "automatic"}), "")
        with tempfile.TemporaryDirectory() as directory:
            summary_path = Path(directory, "summary")
            for needs, written in ((self.needs(), True), (self.needs(android="true"), False)):
                summary_path.write_text("")
                env = {"NEEDS": json.dumps(needs), "GITHUB_EVENT_NAME": "push", "GITHUB_STEP_SUMMARY": str(summary_path),
                       "GITHUB_REPOSITORY": "o/r"}
                with mock.patch.dict(os.environ, env, clear=True), \
                        mock.patch.object(sys, "argv", ["affected_platforms.py", "verify"]), \
                        contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(selection.main(), 0 if written else 1)
                self.assertEqual("Platform checks reused" in summary_path.read_text(), written)


if __name__ == "__main__":
    unittest.main()
