"""Job-started hook for RawLab's local JIT runners (docs/process/ci.md, "Local runner pools").

The launcher points ACTIONS_RUNNER_HOOK_JOB_STARTED (runner .env) at a wrapper that runs this file
with a cleared environment and an absolute interpreter, passing the expectation the launcher wrote
for this one runner: repository, run id, workflow. A non-zero exit fails the job before any of its
steps run (GitHub's runner hook contract).

This is the second gate after the dispatcher: if a runner registered for a trusted run were handed
some other job (the pre-scan race, a label collision), that job still never runs a step here.
Stays compatible with Python 3.9 and the standard library only.
"""
import json
import os
import sys


TRUSTED_EVENTS = ("push", "pull_request", "workflow_dispatch", "schedule")
WORKFLOW_PATH = ".github/workflows/ci.yml"
# Variables the wrapper passes through; everything else is dropped before this interpreter starts.
PASSED_VARIABLES = ("GITHUB_REPOSITORY", "GITHUB_RUN_ID", "GITHUB_EVENT_NAME", "GITHUB_EVENT_PATH",
                    "GITHUB_WORKFLOW_REF")


def _fold(value):
    return str(value or "").casefold()


def _full_name(payload, *keys):
    node = payload
    for key in keys:
        node = node.get(key) if isinstance(node, dict) else None
    return node if isinstance(node, str) else ""


def check(expected, env, event):
    """Return the reasons this job must not run here; empty when it is the expected trusted job."""
    repository = _fold(expected.get("repository"))
    errors = []
    if not repository or _fold(env.get("GITHUB_REPOSITORY")) != repository:
        errors.append(f"repository {env.get('GITHUB_REPOSITORY') or 'unset'} is not {expected.get('repository')}")
    run_id = str(expected.get("run_id") or "")
    if not run_id or env.get("GITHUB_RUN_ID") != run_id:
        errors.append(f"run {env.get('GITHUB_RUN_ID') or 'unset'} is not run {run_id or 'unset'} this runner was started for")
    event_name = env.get("GITHUB_EVENT_NAME") or ""
    if event_name not in TRUSTED_EVENTS:
        errors.append(f"event {event_name or 'unset'} is not trusted")
    workflow_ref = env.get("GITHUB_WORKFLOW_REF") or ""
    if not _fold(workflow_ref).startswith(f"{repository}/{WORKFLOW_PATH}@"):
        errors.append(f"workflow {workflow_ref or 'unset'} is not {WORKFLOW_PATH} of this repository")
    if event is None:
        errors.append("the event payload is unreadable")
        return errors
    if event_name == "pull_request":
        for side in ("head", "base"):
            name = _full_name(event, "pull_request", side, "repo", "full_name")
            if _fold(name) != repository:
                errors.append(f"pull request {side} repository {name or 'unset'} is not this repository")
    elif _fold(_full_name(event, "repository", "full_name")) != repository:
        errors.append("the event payload names another repository")
    return errors


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) != 1:
        print("::error::runner_job_guard.py needs the expectation file the launcher wrote")
        return 2
    try:
        with open(argv[0], encoding="utf-8") as stream:
            expected = json.load(stream)
    except (OSError, ValueError) as error:
        print(f"::error::Local runner guard cannot read its expectation: {error}")
        return 2
    event = None
    path = os.environ.get("GITHUB_EVENT_PATH") or ""
    if path:
        try:
            with open(path, encoding="utf-8") as stream:
                event = json.load(stream)
        except (OSError, ValueError):
            event = None
    errors = check(expected, os.environ, event if isinstance(event, dict) else None)
    if errors:
        for error in errors:
            print(f"::error::Local runner guard refused this job: {error}")
        return 1
    print(f"Local runner guard: run {expected['run_id']} of {expected['repository']} accepted")
    return 0


if __name__ == "__main__":
    sys.exit(main())
