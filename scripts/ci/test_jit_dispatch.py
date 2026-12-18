"""Contracts for the central JIT dispatcher (docs/process/ci.md, "Local runner pools")."""
import contextlib
import io
import json
import os
from pathlib import Path
import plistlib
import stat
import subprocess
import sys
import tempfile
import unittest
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
    def __init__(self, runs=(), jobs=None, runners=(), config=CONFIG_VALUE):
        self.runs, self.job_map, self.runner_list = list(runs), dict(jobs or {}), list(runners)
        self.posts, self.deleted, self.config, self.next_id = [], [], config, 900

    def active_runs(self):
        return list(self.runs)

    def jobs(self, run_id):
        return list(self.job_map.get(run_id, []))

    def runners(self):
        return list(self.runner_list)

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
             unavailable=frozenset()):
        trust = {item["id"]: dispatch.run_trust(item, REPO) for item in runs}
        return dispatch.plan_pool(name, pool or apple_pool(), runs, jobs, trust, list(runners), now,
                                  {} if first_seen is None else first_seen, unclaimed, unavailable)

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
                                 unclaimed=unclaimed)
                self.assertEqual(self.deleted(plan), [(8, f"run {RUN} is no longer queued or running")])
                self.assertEqual(unclaimed, {})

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
            def __enter__(self):
                return self

            def __exit__(self, *args):
                return False

        def fake_urlopen(request, timeout):
            seen.append(request)
            return Response(b"")

        original = dispatch.urllib.request.urlopen
        dispatch.urllib.request.urlopen = fake_urlopen
        try:
            dispatch.ActionsAPI("secret-value").delete_runner(5)
        finally:
            dispatch.urllib.request.urlopen = original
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

    def test_the_mini_gets_the_hook_shell_the_launcher_puts_first_on_path(self):
        # Review L-2: the launcher refuses to start a runner unless the hook's bash is this link.
        mini = (self.JIT / "install-mini-owner.sh").read_text()
        libexec = mini.split("\nLIBEXEC=", 1)[1].split("\n", 1)[0]
        self.assertEqual(libexec, "/usr/local/libexec/rawlab-jit")
        self.assertIn("\nSHELL_LINK=$LIBEXEC/shell/bash\n", mini)
        self.assertEqual(jit_launcher.installed_shell_directory(False, here=libexec) + "/bash",
                         f"{libexec}/shell/bash")
        self.assertIn('/bin/ln -s /bin/bash "$SHELL_LINK"', mini)
        self.assertIn('[ "$(/usr/bin/readlink "$SHELL_LINK")" = /bin/bash ] || die', mini)
        self.assertIn('"$LIBEXEC/shell" "$SHELL_LINK" /Library/LaunchAgents "$AGENT"; do', mini)
        installer = (self.JIT / "install-jit-launcher.ps1").read_text()
        self.assertIn(f"$pwsh = '{jit_launcher.WINDOWS_SHELL_DIRECTORY}\\pwsh.exe'", installer)
        self.assertIn("foreach ($path in @($python, $Config, $pwsh))", installer)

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
