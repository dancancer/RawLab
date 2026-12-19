"""Contracts for the central JIT dispatcher (docs/process/ci.md, "Local runner pools")."""
import contextlib
import io
import json
import os
from pathlib import Path
import plistlib
import re
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import urllib.error

sys.path.insert(0, str(Path(__file__).resolve().parent))
import affected_platforms  # noqa: E402
import jit_dispatch as dispatch  # noqa: E402
import jit_launcher  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
REPO = "dancancer/RawLab"
RUN = 43556316863
FORK = 43556316999
APPLE = f"rawlab-apple-{RUN}"
CONFIG_VALUE = "ZmFrZS1qaXQtY29uZmlnLWZvci10ZXN0cw=="


def run(run_id=RUN, event="push", head=REPO, repository=REPO, path=".github/workflows/ci.yml",
        pulls=None, created="2026-12-18T01:00:00Z"):
    return {"id": run_id, "event": event, "path": path, "created_at": created,
            "repository": {"full_name": repository},
            "head_repository": {"full_name": head} if head is not None else None,
            "pull_requests": pulls or []}


def job(labels, status="queued", job_id=1, runner_name=None):
    return {"id": job_id, "status": status, "labels": labels, "runner_name": runner_name}


def apple_pool(hosts=(("mini", 2),), idle_timeout=900):
    return {"idle_timeout": idle_timeout,
            "hosts": [{"name": name, "slots": slots, "work_root": f"/Volumes/RawLabCI/work-{name}",
                       "delivery": {"type": "ssh", "host": f"{name}.lan", "user": "rawlab-ci",
                                    "identity_file": "/k", "known_hosts": "/kh"}} for name, slots in hosts]}


def registration(run_id=RUN, slot=1, busy=False, runner_id=8, host="mini", suffix="abcdef"):
    return {"id": runner_id, "name": f"rawlab-jit-apple-{host}-s{slot}-{run_id}-{suffix}", "busy": busy,
            "status": "online", "labels": [{"name": "self-hosted"}, {"name": f"rawlab-apple-{run_id}"}]}


def windows_pool():
    return {"idle_timeout": 900, "hosts": [{"name": "ws125", "slots": 1, "work_root": "E:\\RawLabCI\\work",
                                            "delivery": {"type": "ssh"}}]}


class FakeAPI:
    def __init__(self, runs=(), jobs=None, runners=(), config=CONFIG_VALUE, statuses=None):
        self.runs, self.job_map, self.runner_list = list(runs), dict(jobs or {}), list(runners)
        self.posts, self.deleted, self.config, self.next_id = [], [], config, 900
        self.statuses, self.status_reads = dict(statuses or {}), []

    def active_runs(self):
        return list(self.runs)

    def jobs(self, run_id):
        return list(self.job_map.get(run_id, []))

    def runners(self):
        return list(self.runner_list)

    def run_status(self, run_id):
        self.status_reads.append(run_id)
        status = self.statuses.get(run_id, "completed")
        if isinstance(status, Exception):
            raise status
        return status

    def delete_runner(self, runner_id):
        self.deleted.append(runner_id)

    def generate_jitconfig(self, payload):
        # The request schema the 2026-11-14 probe pinned; anything else is a contract change.
        assert set(payload) == {"name", "runner_group_id", "labels", "work_folder"}, payload
        assert payload["runner_group_id"] == 1 and isinstance(payload["labels"], list) and len(payload["labels"]) == 1
        self.posts.append(payload)
        self.next_id += 1
        return {"runner": {"id": self.next_id, "name": payload["name"]}, "encoded_jit_config": self.config}


class FakeDelivery:
    def __init__(self, fail=None):
        self.documents, self.fail = [], fail

    def deliver(self, document):
        if self.fail:
            raise self.fail
        self.documents.append(document)


class TrustTests(unittest.TestCase):
    def test_trusted_runs(self):
        pull = {"head": {"repo": {"url": f"https://api.github.com/repos/{REPO}"}},
                "base": {"repo": {"url": "https://api.github.com/repos/DanCancer/rawlab"}}}
        for case in (run(), run(event="pull_request", pulls=[pull]), run(event="workflow_dispatch"),
                     run(event="schedule"), run(path=".github/workflows/ci.yml@refs/heads/development"),
                     run(head="DanCancer/rawlab")):
            with self.subTest(case=case):
                self.assertTrue(dispatch.run_trust(case, REPO).ok, dispatch.run_trust(case, REPO))

    def test_untrusted_runs(self):
        fork_pull = {"head": {"repo": {"url": "https://api.github.com/repos/contributor/RawLab"}},
                     "base": {"repo": {"url": f"https://api.github.com/repos/{REPO}"}}}
        for reason, case in (
                ("fork pull request", run(event="pull_request", head="contributor/RawLab")),
                ("deleted fork", run(event="pull_request", head=None)),
                ("look-alike fork", run(event="pull_request", head="dancancer/RawLab-fork")),
                ("foreign pull request entry", run(event="pull_request", pulls=[fork_pull])),
                ("other workflow", run(path=".github/workflows/release.yml")),
                ("workflow prefix", run(path=".github/workflows/ci.yml.evil")),
                ("other repository", run(repository="contributor/RawLab", head="contributor/RawLab")),
                *[(event, run(event=event)) for event in ("pull_request_target", "workflow_run", "issue_comment",
                                                          "merge_group", "dynamic", "release", "")]):
            with self.subTest(reason=reason):
                self.assertFalse(dispatch.run_trust(case, REPO).ok)


class PlanTests(unittest.TestCase):
    def plan(self, runs, jobs, runners=(), pool=None, now=1000.0, first_seen=None, name="apple", unclaimed=None,
             unavailable=frozenset(), finished=frozenset()):
        trust = {item["id"]: dispatch.run_trust(item, REPO) for item in runs}
        return dispatch.plan_pool(name, pool or apple_pool(), runs, jobs, trust, list(runners), now,
                                  {} if first_seen is None else first_seen, unclaimed, unavailable, finished)

    @staticmethod
    def deleted(plan):
        return [(removal.runner["id"], removal.reason) for removal in plan.delete]

    def test_claimable_means_queued_with_exactly_this_one_label(self):
        for labels, status, expected in (([APPLE], "queued", True), ([APPLE.upper()], "pending", True),
                                         ([APPLE], "requested", True), ([APPLE], "in_progress", False),
                                         ([APPLE], "waiting", False), ([APPLE], "completed", False),
                                         ([APPLE, "self-hosted"], "queued", False), (["self-hosted", APPLE], "queued", False),
                                         ([APPLE, APPLE], "queued", False), ([], "queued", False)):
            with self.subTest(labels=labels, status=status):
                self.assertEqual(dispatch.claimable(job(labels, status=status), APPLE), expected)

    def test_claims_only_the_exact_single_label(self):
        for labels, wanted in (([APPLE], 1), ([APPLE.upper()], 1), ([APPLE, "self-hosted"], 0), (["self-hosted"], 0),
                               ([f"rawlab-apple-{RUN + 1}"], 0), (["rawlab-apple"], 0), (["macos-26"], 0)):
            with self.subTest(labels=labels):
                plan = self.plan([run()], {RUN: [job(labels)]})
                self.assertEqual(len(plan.dispatch), wanted)

    def test_a_run_of_hosted_jobs_only_is_neither_served_nor_a_reason_to_pause(self):
        # A development push that reuses a tested tree (affected_platforms mode "reuse") runs only
        # hosted jobs: selection, contracts, CI result; a pull_request run adds the tested-tree upload.
        reused = run(run_id=RUN - 1, created="2026-12-18T00:59:00Z")
        hosted = [job(["ubuntu-24.04"], status=status, job_id=index)
                  for index, status in enumerate(("completed", "in_progress", "queued", "waiting"), start=11)]
        for name, pool, label in (("apple", apple_pool(), APPLE), ("windows", windows_pool(), f"rawlab-windows-{RUN}")):
            with self.subTest(pool=name):
                alone = self.plan([reused], {RUN - 1: hosted}, pool=pool, name=name)
                self.assertEqual((alone.dispatch, alone.delete, alone.notes), ([], [], []))
                # It neither pauses the pool nor blocks a routed run queued after it.
                both = self.plan([reused, run()], {RUN - 1: hosted, RUN: [job([label], job_id=1)]}, pool=pool, name=name)
                self.assertEqual([(item.run["id"], item.label) for item in both.dispatch], [(RUN, label)])
                self.assertEqual(both.notes, [])

    def test_untrusted_runs_never_dispatch(self):
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        plan = self.plan([fork], {FORK: [job([f"rawlab-apple-{FORK}"])]})
        self.assertEqual(plan.dispatch, [])

    def test_a_foreign_request_for_a_trusted_label_blocks_it(self):
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        plan = self.plan([run(), fork], {RUN: [job([APPLE])], FORK: [job([APPLE], job_id=2)]})
        self.assertEqual(plan.dispatch, [])
        self.assertTrue(any("blocked" in note for note in plan.notes), plan.notes)
        # The same request from another trusted run blocks too: only a run's own label is served.
        other = run(run_id=RUN + 1)
        plan = self.plan([run(), other], {RUN: [job([APPLE])], RUN + 1: [job([APPLE], job_id=3)]})
        self.assertEqual(plan.dispatch, [])

    def test_a_foreign_generic_request_pauses_only_the_pools_it_could_reach(self):
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        for labels, apple_paused, windows_paused in ((["self-hosted"], True, True), (["self-hosted", "macos"], True, False),
                                                     (["self-hosted", "windows", "x64"], False, True),
                                                     (["arm64"], True, True), (["ubuntu-24.04"], False, False),
                                                     (["self-hosted", "gpu"], False, False)):
            jobs = {RUN: [job([APPLE]), job([f"rawlab-windows-{RUN}"], job_id=5)], FORK: [job(labels, job_id=2)]}
            with self.subTest(labels=labels):
                self.assertEqual(not self.plan([run(), fork], jobs).dispatch, apple_paused)
                windows = self.plan([run(), fork], jobs, pool=windows_pool(), name="windows")
                self.assertEqual(not windows.dispatch, windows_paused)

    def test_an_untrusted_job_without_labels_pauses_the_pool(self):
        # `runs-on: {group: ...}` lists no labels, so nothing tells which runners it could take.
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        jobs = {RUN: [job([APPLE])], FORK: [job([], job_id=2)]}
        plan = self.plan([run(), fork], jobs)
        self.assertEqual(plan.dispatch, [])
        self.assertTrue(any("lists no labels" in note for note in plan.notes), plan.notes)
        # A trusted run's job whose labels are not known yet is not foreign.
        jobs = {RUN: [job([APPLE]), job([], job_id=3)]}
        self.assertEqual(len(self.plan([run()], jobs).dispatch), 1)

    def test_finished_foreign_jobs_do_not_block(self):
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        jobs = {RUN: [job([APPLE])], FORK: [job(["self-hosted"], status="completed", job_id=2),
                                            job([APPLE], status="in_progress", job_id=3)]}
        self.assertEqual(len(self.plan([run(), fork], jobs).dispatch), 1)

    def test_slots_follow_registered_runners_and_spread_over_hosts(self):
        pool = apple_pool(hosts=(("mini", 2), ("vm2", 2)))
        jobs = {RUN: [job([APPLE], job_id=index) for index in range(5)]}
        plan = self.plan([run()], jobs, pool=pool)
        self.assertEqual([(item.host, item.slot) for item in plan.dispatch],
                         [("mini", 1), ("vm2", 1), ("mini", 2), ("vm2", 2)])
        busy = {"id": 7, "name": f"rawlab-jit-apple-mini-s1-{RUN - 5}-abcdef", "busy": True,
                "labels": [{"name": f"rawlab-apple-{RUN - 5}"}]}
        plan = self.plan([run()], jobs, runners=[busy], pool=pool)
        self.assertNotIn(("mini", 1), [(item.host, item.slot) for item in plan.dispatch])
        self.assertEqual(len(plan.dispatch), 3)

    def test_idle_registrations_count_as_supply_then_expire(self):
        idle = registration()
        first_seen = {}
        plan = self.plan([run()], {RUN: [job([APPLE])]}, runners=[idle], now=1000, first_seen=first_seen)
        self.assertEqual((plan.dispatch, plan.delete), ([], []))
        plan = self.plan([run()], {RUN: [job([APPLE])]}, runners=[idle], now=1000 + 900, first_seen=first_seen)
        self.assertEqual(self.deleted(plan), [(8, "idle for 900 s")])
        # The deleted registration's slot is free again; the launcher holds the new runner until
        # the old one has exited.
        self.assertEqual([(item.host, item.slot) for item in plan.dispatch], [("mini", 1)])

    def test_an_idle_registration_without_a_queued_job_is_deleted_after_the_grace(self):
        # A trusted run cancelled after its runner registered: nothing may be left listening on
        # rawlab-apple-<run> (or on the generic labels) for a foreign job to take.
        idle, first_seen, unclaimed = registration(), {}, {}
        for now, deleted in ((1000, []), (1000 + dispatch.UNCLAIMED_GRACE - 1, []),
                             (1000 + dispatch.UNCLAIMED_GRACE, [(8, f"no queued job left for {APPLE}")])):
            with self.subTest(now=now):
                plan = self.plan([run()], {RUN: [job([APPLE], status="completed")]}, runners=[idle], now=now,
                                 first_seen=first_seen, unclaimed=unclaimed)
                self.assertEqual(self.deleted(plan), deleted)
        self.assertEqual(unclaimed, {})

    def test_a_registration_whose_run_has_finished_is_deleted_at_once(self):
        # Review L-4: a completed or cancelled run is no longer listed among the active runs; its
        # job will not come back, so its registration goes without waiting out the grace.
        idle = registration()
        other = run(run_id=RUN + 1)
        for runs, jobs in (([], {}), ([other], {RUN + 1: [job([f"rawlab-apple-{RUN + 1}"])]})):
            with self.subTest(active=[item["id"] for item in runs]):
                unclaimed = {}
                plan = self.plan(runs, jobs, runners=[idle], now=1000, first_seen={idle["name"]: 1000},
                                 unclaimed=unclaimed, finished={RUN})
                self.assertEqual(self.deleted(plan), [(8, f"run {RUN} is no longer queued or running")])
                self.assertEqual(unclaimed, {})
                # Round-3 review hint 6: missing from the run lists alone may be list lag (the run
                # just started this runner's job). The registration stays, and keeps its slot.
                plan = self.plan(runs, jobs, runners=[idle], now=1000, first_seen={idle["name"]: 1000})
                self.assertEqual(plan.delete, [])
                self.assertNotIn(("mini", 1), [(item.host, item.slot) for item in plan.dispatch])
                # It still goes after idle_timeout.
                plan = self.plan(runs, jobs, runners=[idle], now=1000 + 900, first_seen={idle["name"]: 1000})
                self.assertEqual(self.deleted(plan), [(8, "idle for 900 s")])

    def test_a_job_coming_back_resets_the_grace_and_surplus_goes_first(self):
        older, newer = registration(), registration(slot=2, runner_id=9, suffix="fedcba")
        first_seen, unclaimed = {older["name"]: 900, newer["name"]: 950}, {}
        jobs = {RUN: [job([APPLE])]}
        plan = self.plan([run()], jobs, runners=[newer, older], now=1000, first_seen=first_seen, unclaimed=unclaimed)
        self.assertEqual(plan.delete, [])
        self.assertEqual(set(unclaimed), {newer["name"]})  # one job, two runners: the newer one is surplus
        plan = self.plan([run()], jobs, runners=[newer, older], now=1000 + dispatch.UNCLAIMED_GRACE,
                         first_seen=first_seen, unclaimed=unclaimed)
        self.assertEqual(self.deleted(plan), [(9, f"no queued job left for {APPLE}")])
        self.assertEqual(plan.dispatch, [])
        two = {RUN: [job([APPLE]), job([APPLE], job_id=2)]}
        unclaimed = {newer["name"]: 0}
        self.plan([run()], two, runners=[newer, older], now=1000, first_seen=first_seen, unclaimed=unclaimed)
        self.assertEqual(unclaimed, {})

    def test_a_paused_pool_or_blocked_label_deletes_idle_registrations_at_once(self):
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        for reason, foreign in (("pool paused", [job(["self-hosted", "macos"], job_id=2)]),
                                (f"{APPLE} blocked by a foreign request", [job([APPLE], job_id=2)]),
                                ("pool paused", [job([], job_id=2)])):
            with self.subTest(reason=reason, labels=foreign[0]["labels"]):
                plan = self.plan([run(), fork], {RUN: [job([APPLE])], FORK: foreign}, runners=[registration()],
                                 first_seen={registration()["name"]: 1000}, now=1000)
                self.assertEqual(self.deleted(plan), [(8, reason)])
                self.assertEqual(plan.dispatch, [])

    def test_a_registration_without_its_label_is_deleted(self):
        bare = dict(registration(), labels=[{"name": "self-hosted"}, {"name": "macOS"}])
        plan = self.plan([run()], {RUN: [job([APPLE])]}, runners=[bare])
        self.assertEqual(self.deleted(plan), [(8, "no per-run label")])

    def test_busy_or_working_registrations_are_never_deleted(self):
        busy = registration(busy=True, runner_id=9)
        plan = self.plan([run()], {}, runners=[busy], now=10 ** 9, first_seen={busy["name"]: 0})
        self.assertEqual(plan.delete, [])
        # The runner list may lag behind the job list: a runner named by an in-progress job is busy.
        idle = registration()
        jobs = {RUN: [job([APPLE], status="in_progress", runner_name=idle["name"])]}
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        plan = self.plan([run(), fork], {**jobs, FORK: [job(["self-hosted"], job_id=2)]}, runners=[idle],
                         now=10 ** 9, first_seen={idle["name"]: 0})
        self.assertEqual(plan.delete, [])

    def test_hosts_in_backoff_get_no_runner(self):
        pool = apple_pool(hosts=(("mini", 1), ("vm2", 1)))
        jobs = {RUN: [job([APPLE], job_id=index) for index in range(2)]}
        plan = self.plan([run()], jobs, pool=pool, unavailable={"mini"})
        self.assertEqual([(item.host, item.slot) for item in plan.dispatch], [("vm2", 1)])

    def test_older_runs_are_served_first(self):
        newer = run(run_id=RUN + 1, created="2026-12-18T02:00:00Z")
        jobs = {RUN: [job([APPLE])], RUN + 1: [job([f"rawlab-apple-{RUN + 1}"], job_id=2)]}
        plan = self.plan([newer, run()], jobs, pool=apple_pool(hosts=(("mini", 1),)))
        self.assertEqual([item.run["id"] for item in plan.dispatch], [RUN])


class DispatchTests(unittest.TestCase):
    def item(self, host="mini", slot=1):
        return dispatch.Dispatch(run(), APPLE, host, slot)

    def host(self):
        return apple_pool()["hosts"][0]

    def test_registers_one_label_with_an_absolute_slot_folder_and_hands_off_no_token(self):
        api, delivery, logs = FakeAPI(jobs={RUN: [job([APPLE])]}), FakeDelivery(), []
        name, runner_id = dispatch.dispatch_one(api, delivery, REPO, "apple", self.host(), self.item(slot=2), 1234.0,
                                                logs.append, token="abc123")
        self.assertEqual((name, runner_id), (f"rawlab-jit-apple-mini-s2-{RUN}-abc123", 901))
        self.assertEqual(api.posts, [{"name": name, "runner_group_id": 1, "labels": [APPLE],
                                      "work_folder": "/Volumes/RawLabCI/work-mini/slot2"}])
        document = delivery.documents[0]
        self.assertEqual(set(document), jit_launcher.JOB_DOCUMENT_KEYS)
        self.assertEqual((document["run_id"], document["label"], document["slot"], document["host"]),
                         (str(RUN), APPLE, 2, "mini"))
        self.assertNotIn(CONFIG_VALUE, "\n".join(logs))

    def test_windows_slot_folders_use_windows_paths(self):
        host = windows_pool()["hosts"][0]
        self.assertEqual(dispatch.slot_work_folder("windows", host, 1), "E:\\RawLabCI\\work\\slot1")

    def test_a_job_taken_meanwhile_spends_no_registration(self):
        api = FakeAPI(jobs={RUN: [job([APPLE], status="in_progress")]})
        self.assertEqual(dispatch.dispatch_one(api, FakeDelivery(), REPO, "apple", self.host(), self.item(), 0, print),
                         (None, None))
        self.assertEqual(api.posts, [])

    def test_failed_hand_off_or_empty_config_deletes_the_registration(self):
        api = FakeAPI(jobs={RUN: [job([APPLE])]})
        with self.assertRaises(dispatch.DeliveryError):
            dispatch.dispatch_one(api, FakeDelivery(fail=dispatch.DeliveryError("unreachable")), REPO, "apple",
                                  self.host(), self.item(), 0, print)
        self.assertEqual(api.deleted, [901])
        api = FakeAPI(jobs={RUN: [job([APPLE])]}, config="")
        with self.assertRaises(RuntimeError):
            dispatch.dispatch_one(api, FakeDelivery(), REPO, "apple", self.host(), self.item(), 0, print)
        self.assertEqual(api.deleted, [901])

    def test_runner_names_fit_and_parse(self):
        name = dispatch.runner_name("windows", "abcdefghijkl", 16, "9" * 20)
        self.assertLessEqual(len(name), 64)
        self.assertEqual(dispatch.parse_runner_name(name)[:3], ("windows", "abcdefghijkl", 16))
        with self.assertRaises(ValueError):
            dispatch.runner_name("apple", "Mini", 1, RUN)

    def test_dispatcher_launcher_and_selector_agree_on_names_and_labels(self):
        self.assertEqual(dispatch.RUNNER_NAME.pattern, jit_launcher.RUNNER_NAME.pattern)
        self.assertEqual(dispatch.LOCAL_LABEL.pattern, jit_launcher.LOCAL_LABEL.pattern)
        self.assertEqual(dispatch.LOCAL_LABEL.pattern, affected_platforms.LOCAL_LABEL.pattern)
        self.assertEqual(dispatch.HOST_NAME.pattern, jit_launcher.HOST_NAME.pattern)
        self.assertEqual(dispatch.POOL_OS, jit_launcher.POOL_OS)
        self.assertEqual(dispatch.JOB_DOCUMENT_VERSION, jit_launcher.JOB_DOCUMENT_VERSION)
        self.assertEqual(set(dispatch.TRUSTED_EVENTS), set(affected_platforms.LOCAL_TRUSTED_EVENTS))
        self.assertLessEqual(set(affected_platforms.LOCAL_POOLS), set(dispatch.POOL_OS))


class QueuePassTests(unittest.TestCase):
    CONFIG = {"repository": REPO, "interval": 30, "pools": {"apple": apple_pool()}}

    def test_trusted_jobs_dispatch_once_and_forks_never(self):
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        api = FakeAPI(runs=[run(), fork], jobs={RUN: [job([APPLE]), job([APPLE], job_id=2)],
                                               FORK: [job([f"rawlab-apple-{FORK}"], job_id=3)]})
        delivery, state = FakeDelivery(), {}
        dispatch.queue_pass(api, self.CONFIG, {("apple", "mini"): delivery}, state, print, 1000.0)
        self.assertEqual([post["labels"] for post in api.posts], [[APPLE], [APPLE]])
        # The next pass sees the registrations as pending supply even before GitHub lists them.
        dispatch.queue_pass(api, self.CONFIG, {("apple", "mini"): delivery}, state, print, 1010.0)
        self.assertEqual(len(api.posts), 2)
        self.assertEqual(len(delivery.documents), 2)

    def test_dry_run_registers_and_deletes_nothing(self):
        api = FakeAPI(runs=[run()], jobs={RUN: [job([APPLE])]})
        delivery, logs = FakeDelivery(), []
        dispatch.queue_pass(api, self.CONFIG, {("apple", "mini"): delivery}, {}, logs.append, 0, dry_run=True)
        self.assertEqual((api.posts, delivery.documents), ([], []))
        self.assertTrue(any("would start" in line for line in logs))
        api = FakeAPI(runs=[], runners=[registration()])
        dispatch.queue_pass(api, self.CONFIG, {("apple", "mini"): delivery}, {"unclaimed": {registration()["name"]: 0}},
                            logs.append, 1000, dry_run=True)
        self.assertEqual(api.deleted, [])
        self.assertTrue(any("would delete" in line for line in logs))

    def test_a_registration_not_yet_listed_is_deleted_when_the_pool_pauses(self):
        api = FakeAPI(runs=[run()], jobs={RUN: [job([APPLE])]})
        delivery, state = FakeDelivery(), {}
        dispatch.queue_pass(api, self.CONFIG, {("apple", "mini"): delivery}, state, print, 1000.0)
        self.assertEqual(api.deleted, [])
        fork = run(run_id=FORK, event="pull_request", head="contributor/RawLab")
        api.runs.append(fork)
        api.job_map[FORK] = [job(["self-hosted"], job_id=2)]
        dispatch.queue_pass(api, self.CONFIG, {("apple", "mini"): delivery}, state, print, 1010.0)
        self.assertEqual(api.deleted, [901])
        self.assertEqual(state["pending"], {})

    def test_a_run_missing_from_the_lists_is_confirmed_before_its_registration_goes(self):
        # Round-3 review hint 6: the five run lists can lag; GET /actions/runs/{id} decides.
        idle = registration()
        for status, deleted in (("in_progress", []), ("queued", []), ("completed", [8]),
                                (urllib.error.HTTPError("u", 404, "Not Found", None, None), [8]),
                                (urllib.error.HTTPError("u", 502, "Bad Gateway", None, None), []),
                                (OSError("network down"), [])):
            with self.subTest(status=repr(status)):
                api, logs = FakeAPI(runs=[], runners=[idle], statuses={RUN: status}), []
                dispatch.queue_pass(api, self.CONFIG, {("apple", "mini"): FakeDelivery()},
                                    {"first_seen": {idle["name"]: 1000}}, logs.append, 1000.0)
                self.assertEqual(api.deleted, deleted)
                self.assertEqual(api.status_reads, [RUN])
                if isinstance(status, Exception) and deleted == []:
                    self.assertTrue(any(line.startswith(f"ERROR could not read run {RUN}") for line in logs), logs)
        # Runs in the lists, busy registrations and other pools' registrations cost no lookup.
        busy = registration(busy=True, runner_id=9, slot=2, suffix="fedcba")
        api = FakeAPI(runs=[run()], jobs={RUN: [job([APPLE])]}, runners=[idle, busy,
                                                                         dict(registration(run_id=RUN + 7), busy=True)])
        dispatch.queue_pass(api, self.CONFIG, {("apple", "mini"): FakeDelivery()}, {}, print, 1000.0)
        self.assertEqual(api.status_reads, [])

    def test_a_failed_delivery_backs_off_that_host(self):
        api = FakeAPI(runs=[run()], jobs={RUN: [job([APPLE])]})
        failing, logs, state = FakeDelivery(fail=dispatch.DeliveryError("exited 255: no route")), [], {}
        deliveries = {("apple", "mini"): failing}
        dispatch.queue_pass(api, self.CONFIG, deliveries, state, logs.append, 1000.0)
        self.assertEqual(state["backoff"], {("apple", "mini"): (1000.0 + dispatch.HOST_BACKOFF, dispatch.HOST_BACKOFF)})
        self.assertTrue(logs[-1].startswith("ERROR "), logs)
        dispatch.queue_pass(api, self.CONFIG, deliveries, state, logs.append, 1030.0)
        self.assertEqual(len(api.posts), 1)  # backing off: no registration spent
        dispatch.queue_pass(api, self.CONFIG, deliveries, state, logs.append, 1000.0 + dispatch.HOST_BACKOFF)
        self.assertEqual(len(api.posts), 2)
        self.assertEqual(state["backoff"][("apple", "mini")][1], 2 * dispatch.HOST_BACKOFF)
        failing.fail = None
        dispatch.queue_pass(api, self.CONFIG, deliveries, state, logs.append, 10 ** 6)
        self.assertEqual((len(failing.documents), state["backoff"]), (1, {}))


class LogTests(unittest.TestCase):
    def test_notes_repeat_after_a_while_and_errors_always_print(self):
        clock, lines = [0.0], []
        log = dispatch.make_log(clock=lambda: clock[0], write=lines.append)
        for _ in range(3):
            log("pool apple paused: x")
            log("ERROR delivery failed")
        self.assertEqual(sum("paused" in line for line in lines), 1)
        self.assertEqual(sum("ERROR" in line for line in lines), 3)
        clock[0] = dispatch.NOTE_REPEAT
        log("pool apple paused: x")
        self.assertEqual(sum("paused" in line for line in lines), 2)

    def test_remote_output_cannot_forge_log_lines(self):
        lines = []
        dispatch.make_log(write=lines.append)("ERROR refused\n2026-12-18T00:00:00 run 1: fake\r")
        self.assertEqual(len(lines), 1)
        self.assertNotIn("\n", lines[0])
        self.assertIn("\\n2026", lines[0])

        def failing(command, **kwargs):
            return subprocess.CompletedProcess(command, 1, b"", b"refused\nERROR forged line")

        with self.assertRaises(dispatch.DeliveryError) as raised:
            dispatch.SshDelivery("h", "u", "/k", "/kh", run=failing).deliver({"runner_name": "x"})
        self.assertNotIn("\n", str(raised.exception))


class DeliveryTests(unittest.TestCase):
    def document(self, name=f"rawlab-jit-apple-mini-s1-{RUN}-abcdef"):
        return dispatch.job_document(REPO, "apple", "mini", RUN, APPLE, name, 1, "/w/slot1", CONFIG_VALUE, 5)

    def test_ssh_delivery_pins_keys_uses_no_agent_and_passes_no_token(self):
        calls = []

        def fake_run(command, **kwargs):
            calls.append((command, kwargs))
            return subprocess.CompletedProcess(command, 0, b"", b"")

        os.environ["GH_TOKEN"] = "leak"
        try:
            ssh = dispatch.SshDelivery("192.168.88.125", "rawlab-ci", "~/.ssh/jit", "~/.config/rawlab/hosts",
                                       port=2222, run=fake_run)
            ssh.deliver(self.document())
        finally:
            del os.environ["GH_TOKEN"]
        command, kwargs = calls[0]
        for option in ("BatchMode=yes", "IdentitiesOnly=yes", "IdentityAgent=none", "StrictHostKeyChecking=yes"):
            self.assertIn(option, command)
        self.assertEqual(command[1:3], ["-F", os.devnull])
        self.assertEqual(set(kwargs["env"]), {"PATH", "HOME"})
        self.assertEqual(json.loads(kwargs["input"])["label"], APPLE)

        def failing(command, **kwargs):
            return subprocess.CompletedProcess(command, 1, b"", b"refused: label")

        with self.assertRaisesRegex(dispatch.DeliveryError, "exited 1"):
            dispatch.SshDelivery("h", "u", "k", "kh", run=failing).deliver(self.document())


class TokenAndConfigTests(unittest.TestCase):
    def test_token_file_must_be_private(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory, "jit-token")
            for text in ("RAWLAB_JIT_TOKEN=github_pat_x\n", "export RAWLAB_JIT_TOKEN='github_pat_x'\n",
                         "# comment\ngithub_pat_x\n"):
                path.write_text(text)
                path.chmod(0o600)
                self.assertEqual(dispatch.load_token(str(path)), "github_pat_x")
            path.chmod(0o640)
            with self.assertRaisesRegex(RuntimeError, "0600"):
                dispatch.load_token(str(path))
            path.write_text("OTHER=1\n")
            path.chmod(0o600)
            with self.assertRaisesRegex(RuntimeError, "RAWLAB_JIT_TOKEN"):
                dispatch.load_token(str(path))
        self.assertNotIn("secret-value", repr(dispatch.ActionsAPI("secret-value")))

    def test_the_token_is_never_forwarded_to_a_redirect(self):
        seen = []

        class Response(io.BytesIO):
            status = 204

            def __enter__(self):
                return self

            def __exit__(self, *args):
                return False

        def fake_urlopen(request, timeout):
            seen.append(request)
            return Response(b"")

        original = dispatch.urllib.request.urlopen
        dispatch.urllib.request.urlopen = fake_urlopen
        api = dispatch.ActionsAPI("secret-value")
        try:
            api.delete_runner(5)
        finally:
            dispatch.urllib.request.urlopen = original
        self.assertEqual(api.last_status, 204)  # what --probe-jit-config prints
        self.assertEqual(seen[0].unredirected_hdrs.get("Authorization"), "Bearer secret-value")
        self.assertNotIn("Authorization", seen[0].headers)

    def test_home_comes_from_the_account_database_not_the_environment(self):
        import pwd
        home = pwd.getpwuid(os.getuid()).pw_dir
        saved = os.environ.get("HOME")
        os.environ["HOME"] = "/tmp/elsewhere"
        try:
            self.assertEqual(dispatch.expand_home("~/.config/rawlab/jit-token"), home + "/.config/rawlab/jit-token")
            self.assertEqual(dispatch.expand_home("/etc/x"), "/etc/x")
        finally:
            if saved is None:
                del os.environ["HOME"]
            else:
                os.environ["HOME"] = saved

    def test_api_errors_and_pagination_fail_closed(self):
        def forbidden(method, path, payload):
            raise urllib.error.HTTPError(path, 403, "Forbidden", {}, io.BytesIO(b""))

        with self.assertRaisesRegex(RuntimeError, "Administration"):
            dispatch.ActionsAPI("t", request=forbidden).generate_jitconfig({})

        def endless(method, path, payload):
            return {"workflow_runs": [{"id": index} for index in range(dispatch.DEFAULT_PAGE_SIZE)]}

        with self.assertRaisesRegex(RuntimeError, "truncated"):
            dispatch.ActionsAPI("t", request=endless).active_runs()

        def missing(method, path, payload):
            raise urllib.error.HTTPError(path, 404, "Not Found", {}, io.BytesIO(b""))

        dispatch.ActionsAPI("t", request=missing).delete_runner(5)  # already gone is fine

    def test_example_and_invalid_configurations(self):
        config = dispatch.load_config(str(ROOT / "scripts/ci/jit/dispatcher.example.json"))
        self.assertEqual(config["repository"], REPO)
        self.assertNotIn("token", json.dumps(config["pools"]).lower())
        base = json.loads((ROOT / "scripts/ci/jit/dispatcher.example.json").read_text())
        for change, message in (
                (lambda raw: raw["pools"].update(gpu=raw["pools"]["apple"]), "unknown pool"),
                (lambda raw: raw["pools"]["apple"]["hosts"][0].update(name="Mac-Mini"), "host name"),
                (lambda raw: raw["pools"]["apple"]["hosts"][0].update(work_root="work"), "absolute"),
                (lambda raw: raw["pools"].update(windows={"hosts": [dict(raw["pools"]["apple"]["hosts"][0],
                                                                         work_root="/c/work")]}), "absolute"),
                (lambda raw: raw["pools"]["apple"]["hosts"][0].update(slots=0), "slots"),
                (lambda raw: raw["pools"]["apple"]["hosts"].append(dict(raw["pools"]["apple"]["hosts"][0], name="mini2")),
                 "used twice"),
                (lambda raw: raw["pools"]["apple"]["hosts"].append(dict(
                    raw["pools"]["apple"]["hosts"][0], delivery=dict(raw["pools"]["apple"]["hosts"][0]["delivery"],
                                                                     host="192.168.88.180"))), "unique"),
                (lambda raw: raw["pools"]["apple"]["hosts"][0]["delivery"].pop("known_hosts"), "known_hosts"),
                (lambda raw: raw["pools"]["apple"]["hosts"][0].update(delivery={"type": "spool", "directory": "/s"}),
                 "must be ssh")):
            raw = json.loads(json.dumps(base))
            change(raw)
            with self.subTest(message=message), tempfile.NamedTemporaryFile("w", suffix=".json") as stream:
                json.dump(raw, stream)
                stream.flush()
                with self.assertRaisesRegex(ValueError, message):
                    dispatch.load_config(stream.name)

    @unittest.skipIf(os.name != "posix", "POSIX file modes")
    def test_ssh_files_must_exist_and_be_private(self):
        with tempfile.TemporaryDirectory() as directory:
            key, hosts = Path(directory, "deliver_apple"), Path(directory, "known_hosts_apple")
            host = {"name": "mini", "delivery": {"host": "h", "user": "u", "identity_file": str(key),
                                                 "known_hosts": str(hosts), "ssh": "/bin/sh"}}
            with self.assertRaisesRegex(RuntimeError, "missing"):
                dispatch.make_delivery(host)
            key.write_text("k")
            hosts.write_text("h")
            key.chmod(0o600)
            hosts.chmod(0o644)
            self.assertIsInstance(dispatch.make_delivery(host), dispatch.SshDelivery)
            for path, mode in ((key, 0o640), (hosts, 0o664)):
                path.chmod(mode)
                with self.subTest(path=path.name), self.assertRaisesRegex(RuntimeError, "stricter"):
                    dispatch.make_delivery(host)
                path.chmod(0o600)

    def test_refuses_to_run_inside_a_ci_job(self):
        for variable in ("GITHUB_ACTIONS", "RUNNER_NAME"):
            os.environ[variable] = "true"
            stderr = io.StringIO()
            try:
                with contextlib.redirect_stderr(stderr):
                    self.assertEqual(dispatch.main(["--config", "/nonexistent", "--once"]), 2)
            finally:
                del os.environ[variable]
            self.assertIn("refusing to run inside a CI job", stderr.getvalue())


CREDENTIAL_MARKER = "probe-private-key-material"


def b64(text):
    import base64
    return base64.b64encode(text.encode()).decode()


def encoded_config(payload, repository=REPO, **settings):
    """A runner config shaped like generate-jitconfig's: base64 JSON of base64 file contents."""
    runner = {"AgentId": 901, "AgentName": payload["name"], "PoolId": 1, "Ephemeral": True,
              "GitHubUrl": f"https://github.com/{repository}", "WorkFolder": payload["work_folder"]}
    runner.update(settings)
    return b64(json.dumps({".runner": b64(json.dumps(runner)),
                           ".credentials": b64(json.dumps({"Scheme": "OAuthAccessToken", "Data": {"token": CREDENTIAL_MARKER}})),
                           ".credentials_rsaparams": b64(json.dumps({"d": CREDENTIAL_MARKER}))}))


class ProbeAPI:
    def __init__(self, make_config=encoded_config, runner_id=901, delete_error=None, generate_error=None):
        self.make_config, self.runner_id = make_config, runner_id
        self.delete_error, self.generate_error = delete_error, generate_error
        self.posts, self.deleted, self.last_status, self.encoded = [], [], None, []

    def generate_jitconfig(self, payload):
        self.posts.append(payload)
        if self.generate_error:
            self.last_status = 422
            raise self.generate_error
        self.last_status = 201
        self.encoded.append(self.make_config(payload))
        runner = {"name": payload["name"], "os": "unknown", "status": "offline",
                  "labels": [{"id": 1, "name": "self-hosted", "type": "read-only"},
                             {"id": 2, "name": "macOS", "type": "read-only"},
                             {"id": 3, "name": "ARM64", "type": "read-only"},
                             {"id": 4, "name": payload["labels"][0], "type": "custom"}]}
        if self.runner_id is not None:
            runner["id"] = self.runner_id
        return {"runner": runner, "encoded_jit_config": self.encoded[-1]}

    def delete_runner(self, runner_id):
        if self.delete_error:
            self.last_status = 500
            raise self.delete_error
        self.deleted.append(runner_id)
        self.last_status = 204


class ProbeTests(unittest.TestCase):
    """--probe-jit-config: see the real runner config's shape before go-live, without printing it."""
    CONFIG = {"repository": REPO, "pools": {"apple": apple_pool()}}

    def probe(self, api, **options):
        lines = []
        result = dispatch.probe_jit_config(api, self.CONFIG, "apple", write=lines.append, suffix="0a1b2c3d", **options)
        return result, "\n".join(lines) + "\n"

    def assert_no_secret(self, api, output):
        self.assertNotIn(CREDENTIAL_MARKER, output)
        for encoded in api.encoded:
            self.assertNotIn(encoded, output)
            try:
                files = json.loads(__import__("base64").b64decode(encoded))
            except ValueError:
                continue
            for name in (".credentials", ".credentials_rsaparams"):
                if name in files:
                    self.assertNotIn(files[name], output)

    def test_a_config_the_launcher_accepts_is_reported_and_deleted(self):
        api = ProbeAPI()
        accepted, output = self.probe(api)
        self.assertTrue(accepted, output)
        payload = api.posts[0]
        self.assertEqual(payload, {"name": "rawlab-probe-apple-0a1b2c3d", "runner_group_id": 1,
                                   "labels": ["rawlab-probe-0a1b2c3d"],
                                   "work_folder": "/Volumes/RawLabCI/work-mini/slot1"})
        # No workflow asks for the label, and queue passes neither serve nor delete the registration.
        self.assertIsNone(dispatch.LOCAL_LABEL.match(payload["labels"][0]))
        self.assertIsNone(dispatch.parse_runner_name(payload["name"]))
        for line in ("generate-jitconfig: HTTP 201",
                     "runner: id 901, name rawlab-probe-apple-0a1b2c3d, labels self-hosted (read-only), "
                     "macOS (read-only), ARM64 (read-only), rawlab-probe-0a1b2c3d (custom)",
                     "encoded_jit_config keys: .credentials, .credentials_rsaparams, .runner",
                     ".runner keys: AgentId, AgentName, Ephemeral, GitHubUrl, PoolId, WorkFolder",
                     ".runner GitHubUrl: 'https://github.com/dancancer/RawLab'",
                     ".runner AgentName: 'rawlab-probe-apple-0a1b2c3d'",
                     ".runner WorkFolder: '/Volumes/RawLabCI/work-mini/slot1'",
                     "launcher check: pass", "delete registration 901: HTTP 204"):
            self.assertIn(line + "\n", output)
        self.assertEqual(api.deleted, [901])
        self.assert_no_secret(api, output)

    def test_a_config_the_launcher_would_refuse_says_why_and_is_still_deleted(self):
        for reason, make in (("default work folder", lambda payload: encoded_config(payload, WorkFolder="_work")),
                             ("no work folder", lambda payload: b64(json.dumps({".runner": b64(json.dumps(
                                 {"agentName": payload["name"], "gitHubUrl": f"https://github.com/{REPO}"}))}))),
                             ("not a runner config", lambda payload: b64("opaque"))):
            with self.subTest(reason=reason):
                api = ProbeAPI(make)
                accepted, output = self.probe(api)
                self.assertFalse(accepted)
                self.assertIn("launcher check: REFUSED: ", output)
                self.assertEqual(api.deleted, [901])
                self.assert_no_secret(api, output)

    def test_a_registration_that_cannot_be_deleted_fails_the_probe(self):
        api = ProbeAPI(delete_error=OSError("network down"))
        accepted, output = self.probe(api)
        self.assertFalse(accepted)
        self.assertIn("remove rawlab-probe-apple-0a1b2c3d under Settings > Actions > Runners", output)
        api = ProbeAPI(runner_id=None)
        accepted, output = self.probe(api)
        self.assertFalse(accepted)
        self.assertIn("no runner id in the response", output)

    def test_a_failed_registration_reports_its_status_and_deletes_nothing(self):
        api = ProbeAPI(generate_error=RuntimeError("generate-jitconfig failed with HTTP 422"))
        lines = []
        with self.assertRaisesRegex(RuntimeError, "422"):
            dispatch.probe_jit_config(api, self.CONFIG, "apple", write=lines.append)
        self.assertIn("generate-jitconfig: HTTP 422", lines)
        self.assertEqual(api.deleted, [])

    def test_the_probe_uses_the_launcher_installed_next_to_it_and_registers_nothing_without_it(self):
        self.assertEqual(Path(dispatch._launcher_module().__file__).resolve(),
                         Path(dispatch.__file__).resolve().parent / "jit_launcher.py")
        # The container gets it next to the dispatcher, root-owned like the dispatcher.
        installer = (ROOT / "scripts/ci/jit/install-lxc-dispatcher.sh").read_text()
        self.assertIn("\nscripts/ci/jit_launcher.py $LIBEXEC/jit_launcher.py 644\n", installer)
        self.assertIn("\nLIBEXEC=/usr/local/libexec/rawlab-jit\n", installer)
        api = ProbeAPI()
        with mock.patch.object(dispatch, "_launcher_module", side_effect=FileNotFoundError("jit_launcher.py")), \
                self.assertRaises(FileNotFoundError):
            dispatch.probe_jit_config(api, self.CONFIG, "apple", write=lambda line: None)
        self.assertEqual(api.posts, [])

    def test_main_probes_without_delivery_files_and_prints_no_token(self):
        with tempfile.TemporaryDirectory() as directory:
            token = Path(directory, "jit-token")
            token.write_text("github_pat_probe_secret\n")
            token.chmod(0o600)
            config = Path(directory, "dispatcher.json")
            config.write_text(json.dumps({"repository": REPO, "token_file": str(token),
                                          "pools": {"apple": apple_pool()}}))  # its ssh files do not exist
            api = ProbeAPI()
            made = []

            def actions_api(value, repo):
                made.append((value, repo))
                return api

            stdout, stderr = io.StringIO(), io.StringIO()
            with mock.patch.object(dispatch, "ActionsAPI", actions_api), contextlib.redirect_stdout(stdout), \
                    contextlib.redirect_stderr(stderr):
                self.assertEqual(dispatch.main(["--config", str(config), "--probe-jit-config", "apple"]), 0,
                                 stderr.getvalue())
                self.assertEqual(dispatch.main(["--config", str(config), "--probe-jit-config", "windows"]), 2)
            self.assertEqual(made, [("github_pat_probe_secret", REPO)])
            self.assertIn("launcher check: pass", stdout.getvalue())
            self.assertIn("is not configured", stderr.getvalue())
            self.assertNotIn("github_pat_probe_secret", stdout.getvalue() + stderr.getvalue())
            self.assert_no_secret(api, stdout.getvalue())


class ServiceFileTests(unittest.TestCase):
    """The service files start the right program as the right account and carry no secret."""

    JIT = ROOT / "scripts/ci/jit"
    CLT_PYTHON = "/Library/Developer/CommandLineTools/usr/bin/python3"
    LIBEXEC = "/usr/local/libexec/rawlab-jit"
    MINI_CONFIG = "/Volumes/RawLabCI/jit/launcher.json"

    def plist(self, name):
        with open(self.JIT / name, "rb") as stream:
            return plistlib.load(stream)

    def unit(self, name):
        lines = [line for line in (self.JIT / name).read_text().splitlines() if line and not line.startswith("#")]
        return {key: value for key, _, value in (line.partition("=") for line in lines if "=" in line)}, lines

    def test_no_service_file_or_example_carries_a_token(self):
        for path in sorted(self.JIT.iterdir()):
            text = path.read_text()
            with self.subTest(path=path.name):
                self.assertNotRegex(text, r"(?i)github_pat_|ghp_[A-Za-z0-9]|RAWLAB_JIT_TOKEN=|GH_TOKEN|GITHUB_TOKEN")
        environment = self.plist("com.rawlab.jit-launcher.plist").get("EnvironmentVariables", {})
        self.assertFalse([key for key in environment if dispatch_env_secret(key)])

    def test_the_dispatcher_runs_sandboxed_as_its_own_account(self):
        # Phase 1: a container that never runs CI; the old LaunchDaemon on the Mac mini is gone.
        self.assertFalse((self.JIT / "com.rawlab.jit-dispatcher.plist").exists())
        unit, lines = self.unit("rawlab-jit-dispatcher.service")
        self.assertEqual(unit["User"], "rawlab-jit")
        self.assertEqual(unit["ExecStart"], f"/usr/bin/python3 -I {self.LIBEXEC}/jit_dispatch.py")
        for key, value in (("NoNewPrivileges", "yes"), ("ProtectSystem", "strict"), ("ProtectHome", "yes"),
                           ("PrivateTmp", "yes"), ("UMask", "0077"), ("CapabilityBoundingSet", "")):
            self.assertEqual(unit.get(key), value, key)
        self.assertNotIn("ReadWritePaths", unit)  # state in memory, log in the journal
        self.assertFalse([line for line in lines if line.startswith("Environment=")
                          and (dispatch_env_secret(line) or "HOME=" in line)], lines)
        self.assertNotIn("rawlab-ci", "\n".join(lines))

    def test_the_mini_launcher_runs_root_owned_code_in_the_ci_accounts_session(self):
        agent = self.plist("com.rawlab.jit-launcher.plist")
        self.assertEqual(agent["LimitLoadToSessionType"], "Aqua")
        self.assertNotIn("UserName", agent)
        self.assertEqual(agent["ProgramArguments"],
                         [self.CLT_PYTHON, "-I", f"{self.LIBEXEC}/jit_launcher.py", "serve", "--config", self.MINI_CONFIG,
                          "--account", "rawlab-ci", "--log", "/Volumes/RawLabCI/jit/logs/launcher.log"])
        # Review L-5: launchd opens these in every login session before the account check, following
        # links on the CI-writable volume; the launcher opens its own log instead.
        self.assertFalse({"StandardOutPath", "StandardErrorPath", "StandardInPath"} & set(agent))
        self.assertEqual(agent["KeepAlive"], {"SuccessfulExit": False})  # other sessions exit 0 and stay down
        launcher_config = json.loads((self.JIT / "launcher-apple.example.json").read_text())
        self.assertEqual(launcher_config["spool"], "/Volumes/RawLabCI/jit/spool")
        unit, _lines = self.unit("rawlab-jit-launcher.service")
        self.assertEqual(unit["User"], "rawlab-ci")
        self.assertTrue(unit["ExecStart"].startswith(f"/usr/bin/python3 -I {self.LIBEXEC}/jit_launcher.py serve"))
        installer = (self.JIT / "install-jit-launcher.ps1").read_bytes()
        installer.decode("ascii")  # Windows PowerShell 5.1 reads BOM-less files in the system code page
        self.assertIn(b"-RunLevel Limited", installer)
        self.assertIn(b"$Account = 'rawlab-ci'", installer)
        self.assertIn(b"(OI)(CI)RX", installer)

    def test_delivery_keys_are_forced_to_the_installed_receive_command(self):
        lines = [line for line in (self.JIT / "authorized_keys.example").read_text().splitlines()
                 if line and not line.startswith("#")]
        self.assertEqual(len(lines), 3)
        for line in lines:
            options = line.split(" ssh-ed25519 ")[0]
            self.assertTrue(options.startswith('restrict,from="192.168.88.248",command="'), line)
            self.assertIn("jit_launcher.py receive --config", options)
        # The Mac mini's forced command pins the same interpreter, launcher and config as the agent.
        self.assertIn(f'command="{self.CLT_PYTHON} -I {self.LIBEXEC}/jit_launcher.py receive --config '
                      f'{self.MINI_CONFIG}" ssh-ed25519 ', lines[0])
        self.assertTrue(lines[0].endswith(" rawlab-jit-deliver-apple"))
        example = json.loads((self.JIT / "dispatcher.example.json").read_text())
        delivery = example["pools"]["apple"]["hosts"][0]["delivery"]
        self.assertEqual((delivery["user"], delivery["host"]), ("rawlab-ci", "192.168.88.179"))
        self.assertEqual(set(example["pools"]), {"apple"})  # phase 1: the Mac mini only


class InstallScriptTests(unittest.TestCase):
    """The owner and container install scripts accept only an archive of the named commit."""

    JIT = ROOT / "scripts/ci/jit"
    COMMIT = "0123456789abcdef0123456789abcdef01234567"

    def archive(self, directory, members, commit=COMMIT):
        path = Path(directory, "archive.tar")
        import tarfile
        with tarfile.open(path, "w", format=tarfile.PAX_FORMAT, pax_headers={"comment": commit}) as stream:
            for member in members:
                data = (ROOT / member).read_bytes()
                info = tarfile.TarInfo(member)
                info.size = len(data)
                stream.addfile(info, io.BytesIO(data))
        return path

    def members(self, script):
        text = (self.JIT / script).read_text()
        archive_command = text.split("git archive --format=tar", 1)[1].split("\n#\n", 1)[0]
        return [word for word in archive_command.replace("\\", " ").replace("#", " ").split()
                if word.startswith("scripts/")]

    def test_the_documented_archives_hold_what_the_scripts_install(self):
        for script, installed in (("install-mini-owner.sh", {"scripts/ci/jit_launcher.py", "scripts/ci/runner_job_guard.py",
                                                             "scripts/ci/jit/job-started.sh",
                                                             "scripts/ci/jit/com.rawlab.jit-launcher.plist"}),
                                  ("install-lxc-dispatcher.sh", {"scripts/ci/jit_dispatch.py",
                                                                 "scripts/ci/jit_launcher.py",
                                                                 "scripts/ci/jit/rawlab-jit-dispatcher.service",
                                                                 "scripts/ci/jit/dispatcher.example.json"})):
            with self.subTest(script=script):
                members = self.members(script)
                self.assertLessEqual(installed, set(members))
                self.assertIn(f"scripts/ci/jit/{script}", members)
                for member in members:
                    self.assertTrue((ROOT / member).is_file(), member)
                text = (self.JIT / script).read_text()
                self.assertIn("set -euo pipefail", text)
                self.assertNotIn("/Users/", text)
        # The commit id inside an archive is only a label: the owner script runs as root and must not
        # take an archive the CI account could swap (review T-7: the file or any folder above it),
        # and reads only its own copy after checking.
        mini = (self.JIT / "install-mini-owner.sh").read_text()
        self.assertIn('  path="$archive_real"\n  while :; do\n'
                      '    if /usr/bin/sudo -u "$ACCOUNT" /bin/test -w "$path"; then', mini)
        self.assertIn('    [ "$path" = / ] && break\n    path="$(dirname "$path")"\n', mini)
        before, after = mini.split('/bin/cp "$archive_real" "$copy"\n', 1)
        self.assertIn('stage="$(mktemp -d)"', before)
        self.assertNotRegex(after, r'\$\{?archive(_real)?\b', "after the copy only the copy is read")
        self.assertIn("' \"$copy\" \"$commit\" \"$stage\" || die", after)
        self.assertIn("tar -xOf ~/rawlab-jit-mini.tar scripts/ci/jit/install-mini-owner.sh | \\\n"
                      "#     sudo bash -s -- --commit", mini)

    FAKE_LAUNCHCTL = """#!/bin/bash
# A launchd stand-in: a booted-out service stays visible for $state/linger more prints, and a
# bootstrap fails while it does (as on the mini) or while $state/fail counts down.
state="$FAKE_STATE"
echo "$*" >> "$state/calls"
count() { cat "$state/$1" 2>/dev/null || echo 0; }
case "$1" in
  bootout)
    [ -e "$state/loaded" ] || exit 3
    rm -f "$state/loaded"
    echo "$LINGER" > "$state/linger" ;;
  print)
    if [ -e "$state/loaded" ]; then printf '\tstate = %s\n\tpid = 42\n' "$RUN_STATE"; exit 0; fi
    left=$(count linger)
    [ "$left" -gt 0 ] || exit 113
    echo $((left - 1)) > "$state/linger"
    printf '\tstate = running\n' ;;
  bootstrap)
    left=$(count linger) fails=$(count fail)
    if [ "$left" -gt 0 ] || [ "$fails" -gt 0 ]; then
      echo $((fails > 0 ? fails - 1 : 0)) > "$state/fail"
      echo "Bootstrap failed: 5: Input/output error" >&2
      exit 5
    fi
    touch "$state/loaded" ;;
esac
"""

    def load_agent(self, directory, linger=0, fail=0, run_state="running", loaded=True):
        """Run install-mini-owner.sh's load_agent against FAKE_LAUNCHCTL (sleep stubbed out)."""
        text = (self.JIT / "install-mini-owner.sh").read_text()
        function = "load_agent() {" + text.split("\nload_agent() {", 1)[1].split("\n}\n", 1)[0] + "\n}\n"
        settings = "".join(line + "\n" for line in text.splitlines()
                           if line.split("=", 1)[0] in ("ACCOUNT", "AGENT", "LABEL"))
        state = Path(directory, "state")
        state.mkdir()
        if loaded:
            (state / "loaded").write_text("")
        (state / "fail").write_text(str(fail))
        fake = Path(directory, "launchctl")
        fake.write_text(self.FAKE_LAUNCHCTL)
        fake.chmod(0o755)
        script = (settings + f'LAUNCHCTL="{fake}"\n' + "say() { printf '%s\\n' \"$*\"; }\n"
                  + 'sleep() { echo "sleep $*" >> "$FAKE_STATE/calls"; }\n' + function
                  + 'set -euo pipefail\nload_agent 502 || exit 1\n')
        result = subprocess.run(["/bin/bash", "-c", script], capture_output=True, text=True, timeout=30,
                                env={"PATH": "/usr/bin:/bin", "FAKE_STATE": str(state), "LINGER": str(linger),
                                     "RUN_STATE": run_state})
        calls = (state / "calls").read_text().splitlines()
        return result, calls

    @unittest.skipIf(os.name == "nt", "bash")
    def test_the_agent_is_reloaded_only_after_the_old_one_is_gone_and_must_run(self):
        # Go-live: a bootstrap right after bootout failed on the mini and left the agent unloaded.
        label, agent = "com.rawlab.jit-launcher", "/Library/LaunchAgents/com.rawlab.jit-launcher.plist"
        recovery = f"launchctl bootstrap gui/$(id -u) {agent}"
        with tempfile.TemporaryDirectory() as directory:
            result, calls = self.load_agent(directory, linger=3)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("state = running", result.stdout)
            self.assertEqual([call for call in calls if call.startswith("bootstrap")], [f"bootstrap gui/502 {agent}"])
            # It waited: the bootstrap comes after the last print that still showed the old service.
            self.assertEqual(calls[:6], [f"bootout gui/502/{label}"] + [f"print gui/502/{label}", "sleep 1"] * 2
                             + [f"print gui/502/{label}"])
        for case, settings in (("no agent loaded before", {"loaded": False}),
                               ("bootstrap fails twice, then works", {"fail": 2})):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as directory:
                result, calls = self.load_agent(directory, **settings)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(sum(call.startswith("bootstrap") for call in calls), settings.get("fail", 0) + 1)
        with tempfile.TemporaryDirectory() as directory:
            result, calls = self.load_agent(directory, fail=99)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(sum(call.startswith("bootstrap") for call in calls), 5)
            self.assertIn(recovery, result.stderr)
            self.assertIn("As rawlab-ci, run:", result.stderr)
        with tempfile.TemporaryDirectory() as directory:
            result, calls = self.load_agent(directory, run_state="spawn scheduled")
            self.assertEqual(result.returncode, 1)
            self.assertIn("loaded but not running", result.stderr)
            self.assertIn("state = spawn scheduled", result.stderr)
        mini = (self.JIT / "install-mini-owner.sh").read_text()
        self.assertIn("\nLAUNCHCTL=/bin/launchctl\n", mini)  # set by the script, not taken from the environment
        self.assertIn('  load_agent "$uid" || exit 1\n', mini)
        self.assertNotIn("/bin/launchctl bootstrap", mini)

    @unittest.skipIf(os.name == "nt", "bash")
    def test_reload_requires_two_matching_pids_and_accurate_recovery(self):
        label, agent = "com.rawlab.jit-launcher", "/Library/LaunchAgents/com.rawlab.jit-launcher.plist"
        text = (self.JIT / "install-mini-owner.sh").read_text()
        function = "load_agent() {" + text.split("\nload_agent() {", 1)[1].split("\n}\n", 1)[0] + "\n}\n"
        settings = "".join(line + "\n" for line in text.splitlines()
                           if line.split("=", 1)[0] in ("ACCOUNT", "AGENT", "LABEL"))

        def run_case(fake_body, loaded=True):
            with tempfile.TemporaryDirectory() as directory:
                state = Path(directory, "state")
                state.mkdir()
                if loaded:
                    (state / "loaded").write_text("")
                (state / "seq").write_text("0")
                fake = Path(directory, "launchctl")
                fake.write_text("#!/bin/bash\n" + fake_body)
                fake.chmod(0o755)
                script = (settings + f'LAUNCHCTL="{fake}"\n' + "say() { printf '%s\\n' \"$*\"; }\n"
                          + 'sleep() { echo "sleep $*" >> "$FAKE_STATE/calls"; }\n' + function
                          + 'set -euo pipefail\nload_agent 502 || exit 1\n')
                res = subprocess.run(["/bin/bash", "-c", script], capture_output=True, text=True, timeout=30,
                                     env={"PATH": "/usr/bin:/bin", "FAKE_STATE": str(state)})
                calls = (state / "calls").read_text().splitlines()
                return res, calls

        # 1. Changing PID on every poll (crash-loop) must fail even though every poll says state = running.
        crash_loop = """
state="$FAKE_STATE"
echo "$*" >> "$state/calls"
case "$1" in
  bootout) rm -f "$state/loaded" ;;
  print)
    [ -e "$state/loaded" ] || exit 113
    n=$(cat "$state/seq"); n=$((n + 1)); echo "$n" > "$state/seq"
    printf '\\tstate = running\\n\\tpid = %s\\n' "$((100 + n))" ;;
  bootstrap) touch "$state/loaded" ;;
esac
"""
        res, calls = run_case(crash_loop)
        self.assertEqual(res.returncode, 1)
        self.assertIn("loaded but not running", res.stderr)
        self.assertIn("stable pid", res.stderr)
        self.assertEqual(sum(c.startswith("print ") for c in calls), 12)  # 1 wait + 10 polls + 1 diag

        # 2. Non-consecutive running readings with same PID must wait until two consecutive matches.
        flaky = """
state="$FAKE_STATE"
echo "$*" >> "$state/calls"
case "$1" in
  bootout) rm -f "$state/loaded" ;;
  print)
    [ -e "$state/loaded" ] || exit 113
    n=$(cat "$state/seq"); n=$((n + 1)); echo "$n" > "$state/seq"
    if [ "$n" = 2 ]; then
      printf '\\tstate = spawn scheduled\\n\\tpid = 42\\n'
    else
      printf '\\tstate = running\\n\\tpid = 42\\n'
    fi ;;
  bootstrap) touch "$state/loaded" ;;
esac
"""
        res, calls = run_case(flaky)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("state = running (pid 42)", res.stdout)
        # Poll 1: running 42; poll 2: spawn scheduled (resets); poll 3: running 42; poll 4: running 42.
        self.assertEqual(sum(c.startswith("print ") for c in calls), 5)  # 1 wait + 4 polls

        # 3. Single running reading without a PID must never pass.
        no_pid = """
state="$FAKE_STATE"
echo "$*" >> "$state/calls"
case "$1" in
  bootout) rm -f "$state/loaded" ;;
  print)
    [ -e "$state/loaded" ] || exit 113
    printf '\\tstate = running\\n' ;;
  bootstrap) touch "$state/loaded" ;;
esac
"""
        res, _ = run_case(no_pid)
        self.assertEqual(res.returncode, 1)
        self.assertIn("loaded but not running", res.stderr)

        # 4. bootout failure + still-loaded service + bootstrap failure prints bootout + bootstrap recovery.
        stuck_bootout = """
state="$FAKE_STATE"
echo "$*" >> "$state/calls"
case "$1" in
  bootout) exit 1 ;;
  print) printf '\\tstate = running\\n\\tpid = 42\\n'; exit 0 ;;
  bootstrap) echo "Bootstrap failed: 5: Input/output error" >&2; exit 5 ;;
esac
"""
        res, _ = run_case(stuck_bootout)
        self.assertEqual(res.returncode, 1)
        self.assertIn(f"launchctl bootout gui/$(id -u)/{label}", res.stderr)
        self.assertIn(f"launchctl bootstrap gui/$(id -u) {agent}", res.stderr)

        # 5. bootout failure when no service was loaded still prints bootout + bootstrap (not bootstrap-only).
        missing_bootout = """
state="$FAKE_STATE"
echo "$*" >> "$state/calls"
case "$1" in
  bootout) exit 3 ;;
  print) exit 113 ;;
  bootstrap) echo "Bootstrap failed: 5: Input/output error" >&2; exit 5 ;;
esac
"""
        res, _ = run_case(missing_bootout, loaded=False)
        self.assertEqual(res.returncode, 1)
        self.assertIn(f"launchctl bootout gui/$(id -u)/{label}", res.stderr)
        self.assertIn(f"launchctl bootstrap gui/$(id -u) {agent}", res.stderr)

        # 6. bootout success + gone confirmed prints bootstrap-only recovery.
        with tempfile.TemporaryDirectory() as directory:
            res, _ = self.load_agent(directory, fail=99, loaded=True)
            self.assertEqual(res.returncode, 1)
            self.assertNotIn("launchctl bootout", res.stderr)
            self.assertIn(f"launchctl bootstrap gui/$(id -u) {agent}", res.stderr)

        # 7. Nested child pid inside a sub-block must not be mistaken for the agent's top-level pid.
        nested_pid = """
state="$FAKE_STATE"
echo "$*" >> "$state/calls"
case "$1" in
  bootout) rm -f "$state/loaded" ;;
  print)
    [ -e "$state/loaded" ] || exit 113
    n=$(cat "$state/seq"); n=$((n + 1)); echo "$n" > "$state/seq"
    printf 'gui/502/com.rawlab.jit-launcher = {\\n'
    printf '\\tendpoints = {\\n\\t\\tpid = 9999\\n\\t}\\n'
    printf '\\tstate = running\\n\\tpid = %s\\n' "$((200 + n))"
    printf '}\\n' ;;
  bootstrap) touch "$state/loaded" ;;
esac
"""
        res, _ = run_case(nested_pid)
        self.assertEqual(res.returncode, 1)
        self.assertIn("loaded but not running", res.stderr)
        self.assertIn("stable pid", res.stderr)

    def test_the_mini_gets_the_hook_shell_the_launcher_puts_first_on_path(self):
        # Review L-2: the launcher refuses to start a runner unless the hook's bash is this link.
        # Round-4 low-1: the same for the tar the worker unpacks the job's actions with.
        mini = (self.JIT / "install-mini-owner.sh").read_text()
        libexec = mini.split("\nLIBEXEC=", 1)[1].split("\n", 1)[0]
        self.assertEqual(libexec, "/usr/local/libexec/rawlab-jit")
        self.assertIn("\nSHELL_DIR=$LIBEXEC/shell\n", mini)
        self.assertEqual(jit_launcher.installed_shell_directory(False, here=libexec), f"{libexec}/shell")
        shims = mini.split('\nSHIMS="', 1)[1].split('"\n', 1)[0]
        self.assertEqual(shims, "bash /bin/bash\ntar /usr/bin/tar")
        self.assertEqual([line.split()[0] for line in shims.splitlines()], list(jit_launcher.POSIX_RUNNER_TOOLS))
        self.assertIn('os.symlink(target, new)\nos.replace(new, link)\' "$link" "$target"', mini)
        self.assertEqual(mini.count('done <<< "$SHIMS"'), 2, "created and verified")
        self.assertIn('[ "$(/usr/bin/readlink "$link")" = "$target" ] || die', mini)
        self.assertIn('"$SHELL_DIR" "$SHELL_DIR/bash" "$SHELL_DIR/tar" /Library/LaunchAgents "$AGENT"; do', mini)
        installer = (self.JIT / "install-jit-launcher.ps1").read_text()
        self.assertIn(f"$bash = '{jit_launcher.WINDOWS_SHELL_DIRECTORY}\\bash.exe'", installer)
        self.assertIn("$realBash = 'C:\\Program Files\\Git\\usr\\bin\\bash.exe'", installer)
        self.assertIn("foreach ($path in @($python, $Config, $bash, $realBash))", installer)
        self.assertIn("'scripts\\ci\\jit\\job-started-windows.sh' = 'job-started-windows.sh'", installer)
        self.assertNotIn("'scripts\\ci\\jit\\job-started.ps1'", installer)
        self.assertIn("if ($Root -match '\\s')", installer)
        self.assertIn("ReparsePoint", installer)
        self.assertIn("SetAccessRuleProtection($true, $false)", installer)
        self.assertIn("'*S-1-5-32-544:(OI)(CI)F' '*S-1-5-18:(OI)(CI)F'", installer)
        self.assertIn('icacls "$Root\\*" /reset /T /C', installer)
        self.assertIn("icacls $Root /setowner '*S-1-5-32-544' /T /C", installer)
        self.assertGreater(installer.index("/setowner '*S-1-5-32-544'"), installer.index("Copy-Item"),
                           "/setowner must run after Copy-Item so copied files are admin-owned")
        self.assertIn("$retired = Join-Path $Root 'job-started.ps1'", installer)
        self.assertIn("if ($hookBytes -contains 13)", installer)

    def test_reinstalls_replace_files_without_a_moment_in_which_they_are_missing(self):
        # Round-3 review hint 4: a hook that starts during a reinstall must find the wrapper, the
        # guard and the hook shell. Older macOS install unlinks the target first unless -S is given;
        # GNU install always does, so the container script installs next to the target and renames.
        mini = (self.JIT / "install-mini-owner.sh").read_text()
        code = "\n".join(line for line in mini.splitlines() if not line.lstrip().startswith("#"))
        installs = re.findall(r"/usr/bin/install (?!-d)[^\n]*", code)
        self.assertTrue(installs)
        for line in installs:
            self.assertTrue(line.startswith("/usr/bin/install -S "), line)
        self.assertNotRegex(code, r"rm -f \"\$link\"")
        self.assertNotRegex(code, r"\bln -s")
        lxc = (self.JIT / "install-lxc-dispatcher.sh").read_text()
        code = "\n".join(line for line in lxc.splitlines() if not line.lstrip().startswith("#"))
        self.assertIn('    install -o root -g root -m "$mode" "$source" "$target.new"\n'
                      '    mv -fT "$target.new" "$target"\n', code)
        self.assertEqual(re.findall(r'install -o root -g root -m "\$mode" [^\n]*', code),
                         ['install -o root -g root -m "$mode" "$source" "$target.new"'])

    def run_script(self, script, archive, commit=COMMIT):
        return subprocess.run(["/bin/bash", str(self.JIT / script), "--commit", commit, "--archive", str(archive),
                               "--dry-run"], capture_output=True, text=True, env={"PATH": "/usr/bin:/bin"})

    def test_dry_runs_check_the_commit_and_the_members(self):
        scripts = [("install-lxc-dispatcher.sh", "/usr/bin/python3"),
                   ("install-mini-owner.sh", "/Library/Developer/CommandLineTools/usr/bin/python3")]
        ran = 0
        for script, python in scripts:
            if not os.access(python, os.X_OK):
                continue
            ran += 1
            members = self.members(script)
            with self.subTest(script=script), tempfile.TemporaryDirectory() as directory:
                good = self.run_script(script, self.archive(directory, members))
                self.assertEqual(good.returncode, 0, good.stdout + good.stderr)
                self.assertIn("dry run: nothing changed", good.stdout)
                if script == "install-mini-owner.sh":
                    self.assertIn("would link /usr/local/libexec/rawlab-jit/shell/bash -> /bin/bash", good.stdout)
                    self.assertIn("would link /usr/local/libexec/rawlab-jit/shell/tar -> /usr/bin/tar", good.stdout)
                self.assertIn("(commit 0123456789ab)", good.stdout)
                other = self.run_script(script, self.archive(directory, members, commit="f" * 40))
                self.assertNotEqual(other.returncode, 0)
                self.assertIn("not " + self.COMMIT, other.stderr)
                missing = self.run_script(script, self.archive(directory, members[1:]))
                self.assertNotEqual(missing.returncode, 0)
                self.assertIn("has no", missing.stderr)
                short = self.run_script(script, self.archive(directory, members), commit="0123456")
                self.assertNotEqual(short.returncode, 0)
                if script == "install-mini-owner.sh":
                    link = Path(directory, "link.tar")
                    link.symlink_to(self.archive(directory, members))
                    linked = self.run_script(script, link)
                    self.assertNotEqual(linked.returncode, 0)
                    self.assertIn("symbolic link", linked.stderr)
        if not ran:
            self.skipTest("no interpreter the install scripts use is present")


def dispatch_env_secret(name):
    return any(word in name.upper() for word in ("TOKEN", "SECRET", "PASSWORD", "CREDENTIAL"))


if __name__ == "__main__":
    unittest.main()
