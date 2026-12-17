"""Tell jobs that never got a runner apart from real failures, and re-run them once.

GitHub cancels a job it cannot place on a hosted machine and annotates its check run with
"The job was not acquired by Runner of type hosted even after multiple attempts". Such a job ran
nothing, so it says nothing about the code; the run still stays red until the job passes.

`summary` runs in the CI result job after `affected_platforms.py verify`: it lists these jobs
apart from test failures and superseded jobs and always exits 0, so the verdict stays verify's.
`retry` runs in the CI retry workflow after a Hosted CI run fails: it asks GitHub to re-run the
failed jobs once, and only when every failed job is one that never got a runner.
"""
import argparse
import json
import os
import re
import sys
import urllib.parse
import urllib.request

from affected_platforms import EDIT_JOB


NOT_ACQUIRED = re.compile(r"The job was not acquired by Runner of type \S+ even after multiple attempts")
SUPERSEDED = re.compile(r"Canceling since a higher priority waiting request for .+ exists")
NOT_ACQUIRED_TITLE = "not acquired by a runner (infrastructure)"
BOT = "github-actions[bot]"
AUTOMATIC_EVENTS = ("push", "pull_request")
# Backstop against loops: the bot check below already stops a re-run from re-running itself, this
# also bounds the attempts if GitHub ever reported a person as the actor of a bot re-run.
MAX_RETRIED_ATTEMPT = 3
# One hosted macOS full run at a time: a re-run must not add a macOS/iOS job while another run's
# heavy (manual native/build or release full) macOS/iOS job holds the few hosted Apple machines.
APPLE_JOBS = ("macOS ", "iOS ")
HEAVY_APPLE_JOBS = tuple(f"{platform}{checks}" for platform in APPLE_JOBS for checks in ("full", "native", "build"))
CATEGORIES = (
    ("not_acquired", f"Not acquired by a runner (infrastructure): GitHub never started these jobs on a "
                     "machine, so they ran no checks"),
    ("failure", "Failed"),
    ("cancelled", "Cancelled for another reason"),
    ("superseded", "Superseded by a newer run of the same branch or pull request"),
)


def is_result_job(name):
    # A cancelled run leaves the result job's name expression unevaluated.
    return name == "CI result" or name.startswith("Manual verification (") or "'CI result'" in name


def classify(job, annotations):
    """Return None for a passed, skipped or unfinished job; otherwise the reason it did not pass."""
    if job.get("status") != "completed" or job.get("conclusion") in ("success", "skipped", "neutral"):
        return None
    messages = [item.get("message") or "" for item in annotations if item.get("annotation_level") == "failure"]
    if any(SUPERSEDED.search(message) for message in messages):
        return "superseded"
    if any(NOT_ACQUIRED.search(message) for message in messages):
        return "not_acquired"
    return "cancelled" if job.get("conclusion") == "cancelled" else "failure"


def classify_jobs(jobs, annotations_of):
    """Group the jobs that did not pass by reason; annotations are fetched only for those jobs."""
    groups = {category: [] for category, _ in CATEGORIES}
    for job in jobs:
        if classify(job, []) is None:
            continue
        category = classify(job, annotations_of(job))
        # The result job fails because another job did not pass; the other job is the reason.
        if is_result_job(job.get("name", "")) and category != "not_acquired":
            continue
        groups[category].append(job["name"])
    return groups


def retry_note(groups, event, triggering_actor, attempt, fork):
    """Say whether CI retry may re-run this attempt; what it cannot know yet stays conditional."""
    by_hand = "re-run the failed jobs by hand once hosted runners are available."
    if event not in AUTOMATIC_EVENTS:
        return f"{event} runs are not re-run automatically; {by_hand}"
    if fork:
        return f"Pull requests from forks are not re-run automatically; {by_hand}"
    if triggering_actor == BOT:
        return f"This attempt already is the automatic re-run; {by_hand}"
    if int(attempt) > MAX_RETRIED_ATTEMPT:
        return f"Attempts after {MAX_RETRIED_ATTEMPT} are not re-run automatically; {by_hand}"
    if any(names for category, names in groups.items() if category != "not_acquired"):
        return f"Other jobs did not pass either, so nothing is re-run automatically; {by_hand}"
    return ("The CI retry workflow may re-run these jobs once. It does not when a newer run supersedes this one "
            "or another run's macOS/iOS full job holds the hosted Apple runners; its run summary records the decision.")


def summary_text(groups, note):
    lines = []
    for category, title in CATEGORIES:
        if groups.get(category):
            lines += [f"**{title}**", "", *[f"- {name}" for name in groups[category]], ""]
            if category == "not_acquired":
                lines += [note, ""]
    if not lines:
        return ""
    return "\n".join(["### Jobs that did not pass", "", *lines])


def retry_decision(run, groups, newer_run_ids, busy_heavy_apple_runs):
    """Return (retry, reason) for a completed Hosted CI run attempt."""
    if run.get("conclusion") != "failure":
        return False, f"run concluded {run.get('conclusion')}, not failure"
    if run.get("event") not in AUTOMATIC_EVENTS:
        return False, f"{run.get('event')} runs are not re-run automatically"
    if (run.get("triggering_actor") or {}).get("login") == BOT:
        return False, "this attempt already is the automatic re-run"
    if int(run.get("run_attempt", 1)) > MAX_RETRIED_ATTEMPT:
        return False, f"attempt {run.get('run_attempt')} is past the automatic re-run limit"
    if not groups.get("not_acquired"):
        return False, "no job was left without a runner"
    others = [name for category, names in groups.items() if category != "not_acquired" for name in names]
    if others:
        return False, "other jobs did not pass either: " + ", ".join(others)
    if newer_run_ids:
        return False, "a newer run supersedes this one: " + ", ".join(map(str, newer_run_ids))
    if busy_heavy_apple_runs and any(name.startswith(APPLE_JOBS) for name in groups["not_acquired"]):
        return False, ("another run's macOS/iOS full job holds the hosted Apple runners: "
                       + ", ".join(map(str, busy_heavy_apple_runs)))
    return True, "re-running the jobs not acquired by a runner: " + ", ".join(groups["not_acquired"])


def _api(path, method="GET"):
    url = f"{os.environ.get('GITHUB_API_URL', 'https://api.github.com')}/repos/{os.environ['GITHUB_REPOSITORY']}/{path}"
    request = urllib.request.Request(url, method=method, headers={
        "Accept": "application/vnd.github+json", "X-GitHub-Api-Version": "2022-11-28",
        "Authorization": f"Bearer {os.environ['GITHUB_TOKEN']}"})
    with urllib.request.urlopen(request, timeout=30) as response:
        body = response.read()
        return json.loads(body) if body else None


def attempt_jobs(run_id, attempt, get):
    jobs, page = [], 1
    while True:
        found = get(f"actions/runs/{run_id}/attempts/{attempt}/jobs?per_page=100&page={page}")["jobs"]
        jobs += found
        if len(found) < 100:
            return jobs
        page += 1


def annotations(job, get):
    return get(f"check-runs/{job['id']}/annotations?per_page=100")


def newer_runs(run, get):
    """Newer runs of the branch or pull request; re-running this one would cancel or repeat them."""
    query = urllib.parse.urlencode({"branch": run["head_branch"], "event": run["event"], "per_page": 20})
    found = get(f"actions/workflows/{run['workflow_id']}/runs?{query}")["workflow_runs"]
    newer = []
    for item in found:
        if item["id"] <= run["id"]:
            continue
        names = {job["name"] for job in get(f"actions/runs/{item['id']}/jobs?per_page=100")["jobs"]}
        # A title/body edit run sits in its own concurrency group and only reports this head's result again.
        if EDIT_JOB not in names:
            newer.append(item["id"])
    return newer


def busy_heavy_apple_runs(run, get):
    busy = []
    for status in ("queued", "in_progress"):
        found = get(f"actions/workflows/{run['workflow_id']}/runs?status={status}&per_page=50")["workflow_runs"]
        for item in found:
            if item["id"] == run["id"] or item["id"] in busy:
                continue
            jobs = get(f"actions/runs/{item['id']}/jobs?per_page=100")["jobs"]
            if any(job["name"].startswith(HEAVY_APPLE_JOBS) and job["status"] != "completed" for job in jobs):
                busy.append(item["id"])
    return busy


def write_summary(text):
    if text and os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as stream:
            stream.write(text + "\n")


def is_fork_pull_request(env):
    if env.get("GITHUB_EVENT_NAME") != "pull_request" or not env.get("GITHUB_EVENT_PATH"):
        return False
    with open(env["GITHUB_EVENT_PATH"], encoding="utf-8") as stream:
        head = json.load(stream)["pull_request"]["head"]
    return (head.get("repo") or {}).get("full_name") != env.get("GITHUB_REPOSITORY")


def summarize(env, get):
    jobs = attempt_jobs(env["GITHUB_RUN_ID"], env.get("GITHUB_RUN_ATTEMPT", "1"), get)
    groups = classify_jobs(jobs, lambda job: annotations(job, get))
    for name in groups["not_acquired"]:
        print(f"::error title={NOT_ACQUIRED_TITLE}::{name} never got a hosted runner, so it ran no checks")
    note = retry_note(groups, env.get("GITHUB_EVENT_NAME"), env.get("GITHUB_TRIGGERING_ACTOR"),
                      env.get("GITHUB_RUN_ATTEMPT", "1"), is_fork_pull_request(env))
    text = summary_text(groups, note)
    print(text or "Every finished job passed or was skipped.")
    write_summary(text)


def run_summary(env, get):
    """Report why jobs of this attempt did not pass; always exits 0, the verdict stays with verify."""
    try:
        summarize(env, get)
    except Exception as error:  # noqa: BLE001 - an explanation must never turn a passing CI result red
        print(f"::warning::Could not classify the jobs that did not pass: {error!r}")
    return 0


def run_retry(event, get, post):
    run = event["workflow_run"]
    attempt = run.get("run_attempt", 1)
    groups = classify_jobs(attempt_jobs(run["id"], attempt, get), lambda job: annotations(job, get))
    busy = busy_heavy_apple_runs(run, get) if groups["not_acquired"] else []
    retry, reason = retry_decision(run, groups, [], busy)
    if retry:
        # Look for newer runs last, right before the request: the re-run joins this run's concurrency
        # group, so it would cancel a push that arrived while the scans above were running.
        retry, reason = retry_decision(run, groups, newer_runs(run, get), busy)
    print(("Re-run requested: " if retry else "Not re-run: ") + reason)
    write_summary(f"### Hosted CI run {run['id']} attempt {attempt}\n\n"
                  + ("Re-run requested: " if retry else "Not re-run: ") + reason)
    if retry:
        post(f"actions/runs/{run['id']}/rerun-failed-jobs")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("summary", "retry"))
    args = parser.parse_args()
    if args.mode == "summary":
        return run_summary(os.environ, _api)
    with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as stream:
        event = json.load(stream)
    return run_retry(event, _api, lambda path: _api(path, method="POST"))


if __name__ == "__main__":
    sys.exit(main())
