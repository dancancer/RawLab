"""Central JIT dispatcher for RawLab's local runner pools (docs/process/ci.md, "Local runner pools").

The dispatcher runs on a machine that never executes CI jobs (phase 1: the Proxmox container
rawlab-jit, as the system account rawlab-jit under scripts/ci/jit/rawlab-jit-dispatcher.service)
and holds the only copy of the fine-grained PAT. It reads GitHub's server-side metadata only --
run repository, workflow path, event, head repository, job labels and status -- never workflow
content, because a fork pull request ships its own workflow YAML.

A queued job may start a local runner only when its labels are exactly [rawlab-<pool>-<run id>]
and run <run id> is a trusted run of .github/workflows/ci.yml in this repository (a push, a
same-repository pull request, a manual or scheduled run). For each such job the dispatcher asks
generate-jitconfig for a single-use runner registered with that one label and hands only the
encoded JIT config, the run id, the slot and its persistent work folder to the pool host's
low-privilege launcher (scripts/ci/jit_launcher.py) over ssh, where the delivery key is forced to
`jit_launcher.py receive`. Nothing is read back from a launcher.

Pools, hosts and slots are configuration (scripts/ci/jit/dispatcher.example.json): a pool gains a
host or slots, or moves to another machine, without a code change. Pool names are label names the
selector (affected_platforms.py) emits, so adding a pool name is a selector change too.

Queue-wide pre-scan: an open job of any other kind that names a pool label blocks that label, and
one that asks only for generic labels a JIT runner may carry (self-hosted, OS, architecture), or
an untrusted one whose labels are not known (`runs-on: {group: ...}`), pauses the pool, until it
leaves the queue. Such runs are logged, not cancelled, so the token needs no Actions write
permission. A registration that is not running a job lives only while its own trusted job still
waits for it: it is deleted at once when its label is blocked or the pool pauses, and after
UNCLAIMED_GRACE when no claimable job is left for its label (a cancelled run), so an idle runner
is never left for a foreign job to take. The job-started guard on the runner is the second gate
for the moments in between (runner_job_guard.py).

Live contract (REST API 2022-11-28; request schema pinned by the 2026-11-14 probe): the POST needs
name, runner_group_id (Default group: 1) and labels, accepts work_folder (documented as relative
to the runner directory; the runner joins it with Path.Combine, so an absolute path is used as
is, which the probe confirmed), creates the registration at once and answers
{"runner": {...}, "encoded_jit_config": "..."}. A failed hand-off deletes that registration.
Fine-grained PAT for this repository only: Administration read/write (generate-jitconfig, list
and delete runners) plus Actions read (queue polling).
"""
import argparse
import base64
import binascii
from collections import Counter, namedtuple
import http.client
import importlib.util
import json
import ntpath
import os
import posixpath
import re
try:
    import pwd
except ImportError:  # Windows: the dispatcher runs on macOS or Linux, tests may not
    pwd = None
import secrets
import stat
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request


API_VERSION = "2022-11-28"
DEFAULT_REPO = "dancancer/RawLab"
WORKFLOW_PATH = ".github/workflows/ci.yml"
TRUSTED_EVENTS = ("push", "pull_request", "workflow_dispatch", "schedule")
POOL_OS = {"apple": "macos", "windows": "windows", "linux": "linux"}
DEFAULT_RUNNER_GROUP_ID = 1
# Runs that can hold open jobs, so every open request is pre-scanned.
RUN_STATUSES = ("queued", "in_progress", "waiting", "pending", "requested")
# Jobs still waiting for a runner. A `waiting` job sits behind an environment gate: not yet
# claimable, but pre-scanned as an open request.
CLAIMABLE_JOB_STATUSES = ("queued", "pending", "requested")
OPEN_JOB_STATUSES = CLAIMABLE_JOB_STATUSES + ("waiting",)
# Labels a JIT runner carries besides its custom label (GitHub adds self-hosted, OS, architecture).
OS_LABELS = frozenset({"macos", "linux", "windows"})
GENERIC_LABELS = OS_LABELS | {"self-hosted", "x64", "x86", "arm64", "arm"}
LOCAL_LABEL = re.compile(r"^rawlab-(apple|windows|linux)-([1-9][0-9]{0,19})$")
HOST_NAME = re.compile(r"^[a-z0-9]{1,12}$")
# At most 11 + 7 + 1 + 12 + 4 + 21 + 7 = 63 characters, inside GitHub's 64.
RUNNER_NAME = re.compile(
    r"^rawlab-jit-(apple|windows|linux)-([a-z0-9]{1,12})-s([1-9][0-9]?)-([1-9][0-9]{0,19})-[0-9a-f]{6}$")
JOB_DOCUMENT_VERSION = 1
MAX_SLOTS = 16
DEFAULT_INTERVAL = 30
# A registration that has not taken a job by then is deleted even though its job still waits:
# its launcher refused or never started it. A JIT runner deregisters itself after its one job.
DEFAULT_IDLE_TIMEOUT = 900
# How long a registration may wait without a claimable job for its label (the runner picking up
# its job, the job list catching up) before it is deleted.
UNCLAIMED_GRACE = 60
# A registration just made may be missing from GitHub's runner list for a moment; count it anyway.
PENDING_GRACE = 120
# A host whose delivery failed gets no new runner for this long, doubling up to the maximum.
HOST_BACKOFF = 60
HOST_BACKOFF_MAX = 900
NOTE_REPEAT = 600
DEFAULT_PAGE_SIZE = 100
MAX_PAGES = 10
STRIPPED_ENV_VARS = ("RAWLAB_JIT_TOKEN", "GITHUB_TOKEN", "GH_TOKEN")
PERMISSIONS_HINT = ("fine-grained PAT for this repository only: Administration read/write plus "
                    "Actions read")
# --probe-jit-config registers a runner with a random label of this form: no workflow asks for it,
# and its name is not a pool runner name, so queue passes neither serve nor delete it.
PROBE_LABEL_PREFIX = "rawlab-probe-"
PROBE_SETTINGS = ("GitHubUrl", "AgentName", "WorkFolder")

Decision = namedtuple("Decision", ("ok", "reason"))
Dispatch = namedtuple("Dispatch", ("run", "label", "host", "slot"))
Plan = namedtuple("Plan", ("dispatch", "delete", "notes"))
Removal = namedtuple("Removal", ("runner", "reason"))
RunnerName = namedtuple("RunnerName", ("pool", "host", "slot", "run_id"))


def _fold(value):
    return str(value or "").casefold()


def pool_label(pool, run_id):
    return f"rawlab-{pool}-{run_id}"


def workflow_path(run):
    """The run's workflow file; some API answers append `@<ref>`."""
    return str(run.get("path") or "").split("@", 1)[0]


def run_trust(run, repo=DEFAULT_REPO):
    """Trust from GitHub's server-side run fields only; nothing the workflow YAML can set."""
    own = _fold(repo)
    repository = _fold((run.get("repository") or {}).get("full_name"))
    if repository != own:
        return Decision(False, f"other repository ({repository or 'none'})")
    if workflow_path(run) != WORKFLOW_PATH:
        return Decision(False, f"workflow {workflow_path(run) or 'none'}")
    event = str(run.get("event") or "")
    if event not in TRUSTED_EVENTS:
        return Decision(False, f"event {event or 'none'}")
    head = (run.get("head_repository") or {}).get("full_name") or ""
    if _fold(head) != own:
        # Fork pull requests (and deleted forks, whose head repository is null) end here.
        return Decision(False, f"head repository {head or 'none'}")
    # GitHub lists only same-repository pull requests here (empty for forks); anything else is odd.
    for pull in run.get("pull_requests") or []:
        for side in ("head", "base"):
            url = _fold((((pull or {}).get(side) or {}).get("repo") or {}).get("url"))
            if not url.endswith("/repos/" + own):
                return Decision(False, f"pull request {side} repository {url or 'none'}")
    return Decision(True, f"trusted {event} of {WORKFLOW_PATH}")


def job_labels(job):
    return [_fold(label) for label in job.get("labels") or []]


def claimable(job, label):
    """A job this label's runner may take: still queued and asking for exactly that one label."""
    return job.get("status") in CLAIMABLE_JOB_STATUSES and job_labels(job) == [label]


def prescan(pool, runs, jobs_by_run, trust):
    """Return (blocked labels, pause reason or None, notes) for one pool.

    Every open job other than a trusted run's own [rawlab-<pool>-<run id>] request is foreign.
    Each label of this pool it names is blocked; one asking only for generic labels this pool's
    runners carry pauses the pool, because a runner started for a trusted job could be handed to
    it instead.
    """
    prefix = f"rawlab-{pool}-"
    blocked, pause, notes = set(), None, []
    for run in runs:
        run_id = run.get("id")
        own = pool_label(pool, run_id)
        for job in jobs_by_run.get(run_id, []):
            if job.get("status") not in OPEN_JOB_STATUSES:
                continue
            labels = job_labels(job)
            if trust[run_id].ok and labels == [own]:
                continue
            named = {label for label in labels if label.startswith(prefix)}
            if named:
                blocked |= named
                notes.append(f"run {run_id} job {job.get('id')} ({trust[run_id].reason}) asks for "
                             f"{sorted(set(labels))}: not serving {sorted(named)}")
            elif pause is not None:
                continue
            elif not labels and not trust[run_id].ok:
                # A runner-group request lists no labels, so nothing says which runners it could take.
                pause = f"run {run_id} job {job.get('id')} ({trust[run_id].reason}) lists no labels"
            elif labels and set(labels) <= GENERIC_LABELS and set(labels) & OS_LABELS <= {POOL_OS[pool]}:
                pause = (f"run {run_id} job {job.get('id')} ({trust[run_id].reason}) asks only for generic "
                         f"labels {sorted(set(labels))}")
    return blocked, pause, notes


def parse_runner_name(name):
    match = RUNNER_NAME.match(str(name or ""))
    return RunnerName(match.group(1), match.group(2), int(match.group(3)), match.group(4)) if match else None


def runner_name(pool, host, slot, run_id, token=None):
    name = f"rawlab-jit-{pool}-{host}-s{slot}-{run_id}-{token or secrets.token_hex(3)}"
    if not RUNNER_NAME.match(name):
        raise ValueError(f"cannot form a runner name for {pool}/{host}/s{slot}/{run_id}")
    return name


def slot_work_folder(pool, host_config, slot):
    paths = ntpath if POOL_OS[pool] == "windows" else posixpath
    return paths.join(host_config["work_root"], f"slot{slot}")


def runner_label(runner, pool):
    """The runner's per-run label of this pool, or None."""
    for label in runner.get("labels") or []:
        name = _fold(label.get("name") if isinstance(label, dict) else label)
        if LOCAL_LABEL.match(name) and name.startswith(f"rawlab-{pool}-"):
            return name
    return None


def plan_pool(pool, pool_config, runs, jobs_by_run, trust, runners, now, first_seen, unclaimed=None,
              unavailable=frozenset(), finished=frozenset()):
    """Decide one pass for one pool: registrations to delete and runners to dispatch.

    Slots in use are the (host, slot) pairs of this pool's registered JIT runners: GitHub's
    runner list is the state, and nothing is read back from launchers. A runner that is not
    running a job is kept only as supply for its own trusted job: it is deleted at once when the
    pool is paused, its label blocked or its run finished (`finished`: run ids GitHub reports
    completed; a run missing from this pass's run lists alone may be list lag), after
    UNCLAIMED_GRACE without a claimable job for its label, and after idle_timeout regardless. A deleted runner's slot is free again (its launcher
    holds the next runner until the old one has exited). Free slots are handed out round-robin
    over the pool's hosts, skipping hosts in `unavailable` (delivery backoff).
    """
    unclaimed = {} if unclaimed is None else unclaimed
    blocked, pause, notes = prescan(pool, runs, jobs_by_run, trust)
    wanted = Counter()
    for run in runs:
        if trust[run.get("id")].ok:
            label = pool_label(pool, run["id"])
            wanted[label] += sum(1 for job in jobs_by_run.get(run["id"], []) if claimable(job, label))
    working = {job.get("runner_name") for jobs in jobs_by_run.values() for job in jobs
               if job.get("status") == "in_progress" and job.get("runner_name")}
    # `runs` is every run in RUN_STATUSES; a label whose run is not among them has no job to come.
    active = {pool_label(pool, run.get("id")) for run in runs}
    delete, idle, used = [], Counter(), set()
    waiting = []
    for runner in runners:
        parsed = parse_runner_name(runner.get("name"))
        if not parsed or parsed.pool != pool:
            continue
        first = first_seen.setdefault(runner["name"], now)
        if runner.get("busy") or runner["name"] in working:
            used.add((parsed.host, parsed.slot))
            unclaimed.pop(runner["name"], None)
            continue
        waiting.append((first, runner["name"], runner, parsed))
    for first, name, runner, parsed in sorted(waiting, key=lambda item: (item[0], item[1])):
        label = runner_label(runner, pool)
        reason = None
        if pause:
            reason = "pool paused"
        elif label is None:
            reason = "no per-run label"
        elif label in blocked:
            reason = f"{label} blocked by a foreign request"
        elif label not in active:
            # Missing from the run lists alone is not enough: they can lag behind a run that just
            # started this runner's job. Kept, with its slot, until GitHub reports the run completed.
            if int(label.rsplit("-", 1)[1]) in finished:
                reason = f"run {label.rsplit('-', 1)[1]} is no longer queued or running"
        elif idle[label] >= wanted[label]:
            # Older registrations serve the waiting jobs first; this one has nothing left to take.
            since = unclaimed.setdefault(name, now)
            if now - since >= UNCLAIMED_GRACE:
                reason = f"no queued job left for {label}"
        else:
            unclaimed.pop(name, None)
        if reason is None and now - first >= pool_config["idle_timeout"]:
            reason = f"idle for {pool_config['idle_timeout']} s"
        if reason is not None and runner.get("id") is not None:
            delete.append(Removal(runner, reason))
            unclaimed.pop(name, None)
            continue
        used.add((parsed.host, parsed.slot))
        if reason is None:
            idle[label] += 1
    if pause:
        return Plan([], delete, notes + [f"pool {pool} paused: {pause}"])
    order = {host["name"]: index for index, host in enumerate(pool_config["hosts"])}
    free = sorted(((host["name"], slot) for host in pool_config["hosts"] for slot in range(1, host["slots"] + 1)
                   if (host["name"], slot) not in used and host["name"] not in unavailable),
                  key=lambda pair: (pair[1], order[pair[0]]))
    dispatch = []
    for run in sorted((run for run in runs if trust[run.get("id")].ok),
                      key=lambda run: (run.get("created_at") or "", run.get("id") or 0)):
        label = pool_label(pool, run["id"])
        if not wanted[label]:
            continue
        if label in blocked:
            notes.append(f"run {run['id']}: {label} blocked by a foreign request")
            continue
        for _ in range(wanted[label] - idle[label]):
            if not free:
                return Plan(dispatch, delete, notes)
            host, slot = free.pop(0)
            dispatch.append(Dispatch(run, label, host, slot))
    return Plan(dispatch, delete, notes)


def job_document(repo, pool, host, run_id, label, name, slot, work_folder, config, now):
    """What a launcher receives: one single-use runner config and where to run it. No token."""
    return {"version": JOB_DOCUMENT_VERSION, "repository": repo, "pool": pool, "host": host,
            "run_id": str(run_id), "label": label, "runner_name": name, "slot": slot,
            "work_folder": work_folder, "encoded_jit_config": config, "created_at": int(now)}


class DeliveryError(RuntimeError):
    """The pool host did not take the job document; that host backs off (HOST_BACKOFF)."""


def _escape(text):
    """One log line per event: remote output must not start lines of its own."""
    return "".join(char if char.isprintable() else repr(char)[1:-1] for char in text)


class SshDelivery:
    """Send the job document on stdin to a forced command on the pool host.

    The only delivery: the token stays on the dispatcher host, and the pool host's CI account
    owns its spool. The authorized key on the target is restricted to `jit_launcher.py receive`,
    so this key can do nothing else there; host keys are pinned and no user ssh configuration or
    agent is used.
    """

    def __init__(self, host, user, identity_file, known_hosts, port=22, ssh="/usr/bin/ssh", timeout=60,
                 run=subprocess.run):
        self.host, self.user, self.port, self.ssh, self.timeout = host, user, int(port), ssh, timeout
        self.identity_file = expand_home(identity_file)
        self.known_hosts = expand_home(known_hosts)
        self._run = run

    def command(self):
        return [self.ssh, "-F", os.devnull, "-T", "-p", str(self.port), "-i", self.identity_file,
                "-o", "BatchMode=yes", "-o", "IdentitiesOnly=yes", "-o", "IdentityAgent=none",
                "-o", "StrictHostKeyChecking=yes", "-o", f"UserKnownHostsFile={self.known_hosts}",
                "-o", "ConnectTimeout=10", "-o", "ServerAliveInterval=10", "-o", "ClearAllForwardings=yes",
                f"{self.user}@{self.host}", "rawlab-jit-receive"]

    def deliver(self, document):
        env = {"PATH": "/usr/bin:/bin", "HOME": expand_home("~")}
        result = self._run(self.command(), input=json.dumps(document, sort_keys=True).encode(),
                           capture_output=True, timeout=self.timeout, env=env)
        if result.returncode != 0:
            detail = _escape(result.stderr.decode(errors="replace").strip()[-300:])
            raise DeliveryError(f"ssh delivery to {self.host} exited {result.returncode}: {detail}")


class ActionsAPI:
    """Thin GitHub REST wrapper; tests inject `request` and never touch the network."""

    def __init__(self, token, repo=DEFAULT_REPO, root=None, request=None):
        self._token = token
        self.repo = repo
        self.root = root or "https://api.github.com"
        self._request = request or self._urllib
        self.last_status = None  # HTTP status of the last request (--probe-jit-config prints it)

    def __repr__(self):
        return f"ActionsAPI(repo={self.repo!r})"  # never the token

    def _urllib(self, method, path, payload):
        data = json.dumps(payload).encode() if payload is not None else None
        request = urllib.request.Request(self.root + path, data=data, method=method, headers={
            "Accept": "application/vnd.github+json", "X-GitHub-Api-Version": API_VERSION,
            "User-Agent": "rawlab-jit-dispatcher"})
        # Never forwarded to a redirect target.
        request.add_unredirected_header("Authorization", f"Bearer {self._token}")
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                self.last_status = response.status
                body = response.read()  # DELETE answers 204 with an empty body (drill 2026-11-14)
                return json.loads(body) if body else {}
        except urllib.error.HTTPError as error:
            self.last_status = error.code
            raise

    def _get_paginated(self, path, params, key):
        """Fetch every page up to MAX_PAGES; fail closed rather than judging a truncated queue."""
        items = []
        for page in range(1, MAX_PAGES + 1):
            query = dict(params, per_page=DEFAULT_PAGE_SIZE)
            if page > 1:
                query["page"] = page
            batch = self._request("GET", f"{path}?{urllib.parse.urlencode(query)}", None)[key]
            items.extend(batch)
            if len(batch) < DEFAULT_PAGE_SIZE:
                return items
        raise RuntimeError(f"{path} exceeded {MAX_PAGES} pages; refusing a truncated queue")

    def active_runs(self):
        runs = {}
        for status in RUN_STATUSES:
            for run in self._get_paginated(f"/repos/{self.repo}/actions/runs", {"status": status}, "workflow_runs"):
                runs[run["id"]] = run
        return list(runs.values())

    def jobs(self, run_id):
        return self._get_paginated(f"/repos/{self.repo}/actions/runs/{int(run_id)}/jobs", {}, "jobs")

    def runners(self):
        return self._get_paginated(f"/repos/{self.repo}/actions/runners", {}, "runners")

    def run_status(self, run_id):
        return self._request("GET", f"/repos/{self.repo}/actions/runs/{int(run_id)}", None).get("status")

    def delete_runner(self, runner_id):
        try:
            self._request("DELETE", f"/repos/{self.repo}/actions/runners/{int(runner_id)}", None)
        except urllib.error.HTTPError as error:
            if error.code != 404:  # a JIT runner deregisters itself after its job
                raise

    def generate_jitconfig(self, payload):
        try:
            return self._request("POST", f"/repos/{self.repo}/actions/runners/generate-jitconfig", payload)
        except urllib.error.HTTPError as error:
            if error.code in (401, 403, 422):
                raise RuntimeError(f"generate-jitconfig failed with HTTP {error.code} ({PERMISSIONS_HINT})") from error
            raise


def dispatch_one(api, delivery, repo, pool, host_config, item, now, log, token=None):
    """Register one single-use runner for item.label and hand its config to the host's launcher.

    The job list is re-read first: if another runner took the job meanwhile, no registration is
    spent. A registration whose config cannot be handed off is deleted again.
    """
    run_id = item.run["id"]
    if not any(claimable(job, item.label) for job in api.jobs(run_id)):
        log(f"run {run_id}: {item.label} no longer queued; no registration spent")
        return None, None
    name = runner_name(pool, item.host, item.slot, run_id, token)
    work_folder = slot_work_folder(pool, host_config, item.slot)
    response = api.generate_jitconfig({"name": name, "runner_group_id": DEFAULT_RUNNER_GROUP_ID,
                                       "labels": [item.label], "work_folder": work_folder})
    runner_id = (response.get("runner") or {}).get("id")
    config = response.get("encoded_jit_config") or ""

    def cleanup():
        if runner_id is None:
            return
        try:
            api.delete_runner(runner_id)
        except (OSError, ValueError, http.client.HTTPException) as error:
            log(f"could not delete registration {name} ({runner_id}): {error}; remove it under Settings > Runners")

    if not config:
        cleanup()
        raise RuntimeError(f"generate-jitconfig returned no encoded_jit_config for run {run_id}")
    try:
        delivery.deliver(job_document(repo, pool, item.host, run_id, item.label, name, item.slot, work_folder,
                                      config, now))
    except BaseException:
        cleanup()
        raise
    log(f"run {run_id}: {item.label} -> {name} ({work_folder})")
    return name, runner_id


def _launcher_module():
    """jit_launcher.py from this file's directory, where both are installed (python -I leaves that
    directory off sys.path). The probe checks a real runner config with the launcher's own code."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "jit_launcher.py")
    spec = importlib.util.spec_from_file_location("rawlab_jit_launcher", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _decode_base64_json(text):
    return json.loads(base64.b64decode(text, validate=True).decode("utf-8-sig"))


def report_jit_config(launcher, encoded, repo, name, work_folder, write):
    """Print the shape of a runner config, never a credential or the config itself, and whether the
    launcher would accept it for this runner name and work folder. True when it would."""
    try:
        files = _decode_base64_json(encoded)
    except (ValueError, TypeError, binascii.Error, UnicodeDecodeError) as error:
        write(f"encoded_jit_config: not base64 JSON ({type(error).__name__})")
        files = None
    if isinstance(files, dict):
        write(f"encoded_jit_config keys: {', '.join(_escape(str(key)) for key in sorted(files))}")
        try:
            settings = _decode_base64_json(files.get(".runner"))
        except (ValueError, TypeError, binascii.Error, UnicodeDecodeError) as error:
            write(f".runner: not base64 JSON ({type(error).__name__})")
            settings = None
        if isinstance(settings, dict):
            write(f".runner keys: {', '.join(_escape(str(key)) for key in sorted(settings))}")
            for setting in PROBE_SETTINGS:
                values = [value for key, value in settings.items() if key.isascii() and key.lower() == setting.lower()]
                shown = _escape(repr(values[0])) if len(values) == 1 else f"{len(values)} keys"
                write(f".runner {setting}: {shown}")
    problems = launcher.jit_config_problems(encoded, {"repository": repo}, {"runner_name": name,
                                                                             "work_folder": work_folder})
    write("launcher check: pass" if not problems else "launcher check: REFUSED: " + _escape("; ".join(problems)))
    return not problems


def probe_jit_config(api, config, pool, write=print, launcher=None, suffix=None):
    """Register one throwaway JIT runner for `pool`'s first host and slot 1, report what GitHub sent,
    check it as that host's launcher would, and delete the registration. True when the launcher
    would accept the config and the registration is gone again."""
    launcher = launcher or _launcher_module()  # before registering: a missing launcher spends nothing
    host = config["pools"][pool]["hosts"][0]
    work_folder = slot_work_folder(pool, host, 1)
    suffix = suffix or secrets.token_hex(4)
    label, name = PROBE_LABEL_PREFIX + suffix, f"rawlab-probe-{pool}-{suffix}"
    write(f"probe: registering {name} with label {label}, work folder {work_folder}")
    try:
        response = api.generate_jitconfig({"name": name, "runner_group_id": DEFAULT_RUNNER_GROUP_ID,
                                           "labels": [label], "work_folder": work_folder})
    finally:
        write(f"generate-jitconfig: HTTP {api.last_status}")
    runner = response.get("runner") or {}
    runner_id = runner.get("id")
    accepted = False
    try:
        labels = [f"{item.get('name')} ({item.get('type')})" if isinstance(item, dict) else str(item)
                  for item in runner.get("labels") or []]
        write(f"runner: id {runner_id}, name {_escape(str(runner.get('name')))}, labels {_escape(', '.join(labels))}")
        accepted = report_jit_config(launcher, response.get("encoded_jit_config") or "", config["repository"], name,
                                     work_folder, write)
    finally:
        if runner_id is None:
            accepted = False
            write(f"no runner id in the response: look for {name} under Settings > Actions > Runners")
        else:
            try:
                api.delete_runner(runner_id)
                write(f"delete registration {runner_id}: HTTP {api.last_status}")
            except (OSError, ValueError, http.client.HTTPException) as error:
                accepted = False
                write(f"delete registration {runner_id} failed ({type(error).__name__}): remove {name} under "
                      "Settings > Actions > Runners")
    return accepted


def expand_home(path):
    """Expand a leading `~` to this account's home from the account database, not from $HOME, so
    the daemon's environment cannot point the token or config somewhere else."""
    path = str(path)
    if pwd is None or not (path == "~" or path.startswith("~/")):
        return os.path.expanduser(path)
    return pwd.getpwuid(os.getuid()).pw_dir + path[1:]


def load_token(path):
    """Read the PAT from a 0600 file owned by this account; `RAWLAB_JIT_TOKEN=` or a bare token."""
    expanded = expand_home(path)
    info = os.stat(expanded)
    if os.name == "posix":
        mode = stat.S_IMODE(info.st_mode)
        if mode & 0o077:
            raise RuntimeError(f"token file '{expanded}' has mode {oct(mode)}; expected 0600 (chmod 600 {expanded})")
        if info.st_uid != os.getuid():
            raise RuntimeError(f"token file '{expanded}' is not owned by this account")
    with open(expanded, encoding="utf-8") as stream:
        lines = [line.strip() for line in stream if line.strip() and not line.lstrip().startswith("#")]
    for line in lines:
        if line.startswith(("RAWLAB_JIT_TOKEN=", "export RAWLAB_JIT_TOKEN=")):
            value = line.split("=", 1)[1].strip()
            return value[1:-1] if len(value) >= 2 and value[0] == value[-1] and value[0] in "'\"" else value
    if len(lines) == 1 and "=" not in lines[0] and " " not in lines[0]:
        return lines[0]
    raise RuntimeError(f"token file '{expanded}' holds no RAWLAB_JIT_TOKEN ({PERMISSIONS_HINT})")


def _absolute(path, windows):
    return bool(re.match(r"^[A-Za-z]:\\", path)) if windows else path.startswith("/")


def _host_config(pool, entry, seen_targets):
    name = str(entry.get("name") or "")
    if not HOST_NAME.match(name):
        raise ValueError(f"pool {pool}: host name {name!r} must be 1-12 lowercase letters or digits")
    slots = entry.get("slots", 1)
    if not isinstance(slots, int) or not 1 <= slots <= MAX_SLOTS:
        raise ValueError(f"pool {pool} host {name}: slots must be 1..{MAX_SLOTS}")
    work_root = str(entry.get("work_root") or "")
    if not _absolute(work_root, POOL_OS[pool] == "windows"):
        raise ValueError(f"pool {pool} host {name}: work_root must be an absolute path on that host")
    delivery = dict(entry.get("delivery") or {})
    if delivery.get("type") != "ssh":
        # Spool delivery needed the dispatcher, and so the token, on the pool host; it was removed.
        raise ValueError(f"pool {pool} host {name}: delivery type must be ssh")
    for key in ("host", "user", "identity_file", "known_hosts"):
        if not delivery.get(key):
            raise ValueError(f"pool {pool} host {name}: ssh delivery needs {key}")
    target = (str(delivery["user"]), str(delivery["host"]), int(delivery.get("port", 22)))
    if target in seen_targets:
        raise ValueError(f"pool {pool} host {name}: {target[0]}@{target[1]}:{target[2]} is used twice")
    seen_targets.add(target)
    return {"name": name, "slots": slots, "work_root": work_root, "delivery": delivery}


def load_config(path):
    """Validate the dispatcher configuration (scripts/ci/jit/dispatcher.example.json)."""
    with open(expand_home(path), encoding="utf-8") as stream:
        raw = json.load(stream)
    repo = raw.get("repository") or DEFAULT_REPO
    if not re.match(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$", repo):
        raise ValueError(f"invalid repository {repo!r}")
    pools, seen_targets = {}, set()
    for pool, entry in (raw.get("pools") or {}).items():
        if pool not in POOL_OS:
            raise ValueError(f"unknown pool {pool!r}; expected one of {', '.join(POOL_OS)}")
        hosts = [_host_config(pool, host, seen_targets) for host in entry.get("hosts") or []]
        if not hosts:
            raise ValueError(f"pool {pool}: no hosts")
        if len({host["name"] for host in hosts}) != len(hosts):
            raise ValueError(f"pool {pool}: host names must be unique")
        pools[pool] = {"hosts": hosts, "idle_timeout": int(entry.get("idle_timeout", DEFAULT_IDLE_TIMEOUT))}
    if not pools:
        raise ValueError("no pools configured")
    return {"repository": repo, "token_file": raw.get("token_file") or "~/.config/rawlab/jit-token",
            "interval": max(int(raw.get("interval", DEFAULT_INTERVAL)), 10), "pools": pools}


def make_delivery(host_config):
    delivery = host_config["delivery"]
    ssh = SshDelivery(delivery["host"], delivery["user"], delivery["identity_file"], delivery["known_hosts"],
                      delivery.get("port", 22), delivery.get("ssh", "/usr/bin/ssh"))
    for path in (ssh.identity_file, ssh.known_hosts, ssh.ssh):
        if not os.path.isfile(path):
            raise RuntimeError(f"{path} is missing")
    if os.name == "posix":
        # The delivery key stays private; the pinned host keys must not be replaceable by others.
        for path, mask in ((ssh.identity_file, 0o077), (ssh.known_hosts, 0o022)):
            info = os.stat(path)
            if stat.S_IMODE(info.st_mode) & mask or info.st_uid != os.getuid():
                raise RuntimeError(f"{path} must be this account's own, mode {oct(0o666 & ~mask)} or stricter")
    return ssh


def finished_runs(api, runs, runners, pools, log):
    """Run ids of idle pool registrations whose run GitHub reports completed (or no longer has).

    Only runs missing from this pass's active run lists are asked about, one GET each; a failed
    lookup keeps the registration until the next pass.
    """
    active, finished, asked = {run.get("id") for run in runs}, set(), set()
    for runner in runners:
        parsed = parse_runner_name(runner.get("name"))
        if not parsed or runner.get("busy") or parsed.pool not in pools:
            continue
        label = runner_label(runner, parsed.pool)
        run_id = int(label.rsplit("-", 1)[1]) if label else None
        if run_id is None or run_id in active or run_id in asked:
            continue
        asked.add(run_id)
        try:
            status = api.run_status(run_id)
        except urllib.error.HTTPError as error:
            if error.code != 404:  # a deleted run has no job left
                log(f"ERROR could not read run {run_id}: HTTP {error.code}")
                continue
            status = "completed"
        except (OSError, ValueError, http.client.HTTPException) as error:
            log(f"ERROR could not read run {run_id}: {error}")
            continue
        if status == "completed":
            finished.add(run_id)
    return finished


def queue_pass(api, config, deliveries, state, log, now, dry_run=False):
    """One poll: every decision uses this pass's snapshot of GitHub's queue and runner list.

    `state` keeps `first_seen` (registration name -> first time listed, for the idle timeout),
    `unclaimed` (name -> since when no claimable job was left for it), `pending` (name -> (time,
    label, runner id) of registrations made but not yet listed) and `backoff` ((pool, host) ->
    (until, delay) after a failed delivery).
    """
    repo = config["repository"]
    first_seen, pending = state.setdefault("first_seen", {}), state.setdefault("pending", {})
    unclaimed, backoff = state.setdefault("unclaimed", {}), state.setdefault("backoff", {})
    runs = api.active_runs()
    jobs_by_run = {run["id"]: api.jobs(run["id"]) for run in runs}
    trust = {run["id"]: run_trust(run, repo) for run in runs}
    runners = api.runners()
    listed = {runner.get("name") for runner in runners}
    for name in [name for name, (made, _label, _id) in pending.items() if name in listed or now - made > PENDING_GRACE]:
        del pending[name]
    runners = runners + [{"name": name, "id": runner_id, "busy": False, "labels": [label]}
                         for name, (_made, label, runner_id) in pending.items()]
    finished = finished_runs(api, runs, runners, config["pools"], log)
    for pool, pool_config in config["pools"].items():
        unavailable = {host for (backoff_pool, host), (until, _delay) in backoff.items()
                       if backoff_pool == pool and now < until}
        plan = plan_pool(pool, pool_config, runs, jobs_by_run, trust, runners, now, first_seen, unclaimed,
                         unavailable, finished)
        for note in plan.notes:
            log(note)
        for removal in plan.delete:
            runner = removal.runner
            if dry_run:
                log(f"would delete registration {runner.get('name')} ({runner.get('id')}): {removal.reason}")
                continue
            log(f"deleting registration {runner.get('name')} ({runner.get('id')}): {removal.reason}")
            try:
                api.delete_runner(runner["id"])
            except (OSError, ValueError, http.client.HTTPException) as error:
                log(f"ERROR could not delete registration {runner.get('name')} ({runner.get('id')}): {error}")
                continue
            first_seen.pop(runner.get("name"), None)
            pending.pop(runner.get("name"), None)
        hosts = {host["name"]: host for host in pool_config["hosts"]}
        for item in plan.dispatch:
            if dry_run:
                log(f"run {item.run['id']}: would start {item.label} on {pool}/{item.host} slot {item.slot}")
                continue
            key = (pool, item.host)
            try:
                name, runner_id = dispatch_one(api, deliveries[key], repo, pool, hosts[item.host], item, now, log)
            except DeliveryError as error:
                delay = min(backoff.get(key, (0, HOST_BACKOFF // 2))[1] * 2, HOST_BACKOFF_MAX)
                backoff[key] = (now + delay, delay)
                log(f"ERROR run {item.run['id']}: delivery to {pool}/{item.host} failed, host paused {delay} s: {error}")
                continue
            except (OSError, RuntimeError, ValueError, subprocess.SubprocessError, http.client.HTTPException) as error:
                log(f"ERROR run {item.run['id']}: dispatch to {pool}/{item.host} failed: {error}")
                continue
            backoff.pop(key, None)
            if name:
                pending[name] = (now, item.label, runner_id)
    for name in [name for name in first_seen if name not in listed and name not in pending]:
        del first_seen[name]
    for name in [name for name in unclaimed if name not in first_seen]:
        del unclaimed[name]


def make_log(clock=time.time, write=None):
    """The queue is polled every few seconds: a repeated note is printed again only after
    NOTE_REPEAT seconds, so the log stays readable. Errors (`ERROR ` lines) are printed every time."""
    write = write or (lambda line: print(line, flush=True))
    seen = {}

    def log(message):
        now = clock()
        if not message.startswith("ERROR ") and now - seen.get(message, now - NOTE_REPEAT) < NOTE_REPEAT:
            return
        if len(seen) > 10000:
            seen.clear()
        seen[message] = now
        write(time.strftime("%Y-%m-%dT%H:%M:%S ", time.localtime(now)) + _escape(message))

    return log


def main(argv=None):
    parser = argparse.ArgumentParser(description="Start single-use local runners for trusted RawLab CI jobs.")
    parser.add_argument("--config", default="~/.config/rawlab/jit-dispatcher.json")
    parser.add_argument("--once", action="store_true", help="one queue pass, then exit")
    parser.add_argument("--dry-run", action="store_true",
                        help="decide and log without registering or deleting runners")
    parser.add_argument("--check", action="store_true",
                        help="validate the configuration, token file and ssh files, then exit (no network)")
    parser.add_argument("--probe-jit-config", metavar="POOL",
                        help="register one throwaway runner for POOL, print the shape of its config (no "
                             "credentials), check it as the launcher would, delete it, then exit")
    args = parser.parse_args(argv)
    if os.environ.get("GITHUB_ACTIONS") or os.environ.get("RUNNER_NAME"):
        print("refusing to run inside a CI job: the dispatcher token must stay out of job accounts", file=sys.stderr)
        return 2
    for name in STRIPPED_ENV_VARS:
        os.environ.pop(name, None)  # the token comes from the file only; children never see one
    try:
        config = load_config(args.config)
        token = load_token(config["token_file"])
        if args.probe_jit_config is not None and args.probe_jit_config not in config["pools"]:
            raise ValueError(f"pool {args.probe_jit_config!r} is not configured")
        deliveries = {} if args.probe_jit_config else {
            (pool, host["name"]): make_delivery(host)
            for pool, pool_config in config["pools"].items() for host in pool_config["hosts"]}
    except (OSError, ValueError, RuntimeError) as error:
        print(f"configuration error: {error}", file=sys.stderr)
        return 2
    if args.probe_jit_config:
        api = ActionsAPI(token, repo=config["repository"])
        del token
        try:
            return 0 if probe_jit_config(api, config, args.probe_jit_config) else 1
        except (OSError, ValueError, RuntimeError, KeyError, http.client.HTTPException) as error:
            print(f"probe failed: {_escape(str(error))}", file=sys.stderr)
            return 1
    if args.check:
        hosts = ", ".join(f"{pool}/{name}" for pool, name in deliveries)
        print(f"configuration of {config['repository']} is valid; pool hosts {hosts}")
        return 0
    api = ActionsAPI(token, repo=config["repository"])
    del token
    state, failures = {}, 0
    log = make_log()

    while True:
        try:
            queue_pass(api, config, deliveries, state, log, time.time(), dry_run=args.dry_run)
            failures = 0
        except (OSError, ValueError, RuntimeError, KeyError, http.client.HTTPException,
                subprocess.SubprocessError) as error:
            failures += 1
            print(time.strftime("%Y-%m-%dT%H:%M:%S ") + f"ERROR queue pass failed: {_escape(str(error))}",
                  file=sys.stderr, flush=True)
            if args.once:
                return 1
        if args.once:
            return 0
        # Back off on repeated failures (rate limits, network) up to five minutes.
        time.sleep(min(config["interval"] * 2 ** min(failures, 4), 300))


if __name__ == "__main__":
    sys.exit(main())
