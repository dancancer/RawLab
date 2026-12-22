"""Semantic invariant guards for the hosted CI workflows."""
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest

import yaml

if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from affected_platforms import (CACHE_KEY_INPUTS, EDIT_JOB, IOS_HOSTED_RUNNER, LOCAL_LABEL, PLATFORMS, SELECT_JOB,
                                SUB_CHECKS, TREE_ARTIFACT_PREFIX, TREE_RECORD_FILE, affected, macos_matrix, select,
                                windows_runner)


ROOT = Path(__file__).resolve().parents[2]
WORKFLOW = ROOT / ".github/workflows/ci.yml"
CLEANUP = ROOT / ".github/workflows/pr-cache-cleanup.yml"
RETRY = ROOT / ".github/workflows/ci-retry.yml"
ACTIONLINT = ROOT / ".github/actionlint.yaml"
APPLE_MODELS = ROOT / "scripts/ci/apple-models.sh"
WINDOWS_MODELS = ROOT / "scripts/ci/windows-models.ps1"
STANDARD_HOSTED_PREFIXES = ("ubuntu-", "windows-", "macos-")
SELECTOR_RUNS_ON = {
    "macos": "${{ matrix.runner }}",
    "windows": "${{ fromJSON(needs.changes.outputs.windows_runner) }}",
    "windows-batch-selection": "${{ fromJSON(needs.changes.outputs.windows_runner) }}",
    "linux": "${{ fromJSON(needs.changes.outputs.linux_runner) }}",
    "ios": "${{ fromJSON(needs.changes.outputs.ios_runner) }}",
}
SELF_HOSTED_BRANCHES = (
    "runner.environment == 'self-hosted'",
    '"$CI_RUNNER_ENVIRONMENT" == self-hosted',
    "$env:CI_RUNNER_ENVIRONMENT -eq 'self-hosted'",
)
TESTED_TREE_JOB = "tested-tree"
TESTED_TREE_ARTIFACT = TREE_ARTIFACT_PREFIX + "${{ needs.changes.outputs.tree }}"
ALLOWED_ARTIFACT_EXTENSIONS = (".log", ".json", ".jsonl", ".xml")
NATIVE_BUILD_MARKERS = (
    "native_cache.py",
    "build-framework.sh",
    "RawLabMac/build.sh",
    "RawLabWindows/build.ps1",
    "assembleDebug",
    "assembleRelease",
    "run-v08.ps1",
)
UI_TEST_MARKERS = (
    "test-without-building",
    "connectedDebugAndroidTest",
    "hdr-rendition-ui.sh",
    "update-ui.sh",
    "offline.ps1",
    "horizontal-picker-native.sh",
    "mac-straighten-preview.sh",
    "parameter-value.sh",
    "mac-canvas-input.sh",
)


def _norm(value):
    return " ".join(str(value).split())


def _strip_expr(value):
    text = _norm(value)
    if text.startswith("${{") and text.endswith("}}"):
        return text[3:-2].strip()
    return text


def _gha_truthy(value):
    if value is None or value is False:
        return False
    if isinstance(value, (int, float)):
        return value != 0
    if isinstance(value, str):
        return value != ""
    return bool(value)


def _gha_tokenize(expr):
    tokens = []
    i = 0
    n = len(expr)
    while i < n:
        ch = expr[i]
        if ch.isspace():
            i += 1
            continue
        if expr.startswith("&&", i) or expr.startswith("||", i) or expr.startswith("==", i) or expr.startswith("!=", i):
            tokens.append(("OP", expr[i:i + 2]))
            i += 2
            continue
        if ch in "(),!":
            tokens.append((ch, ch))
            i += 1
            continue
        if ch == "'":
            j = i + 1
            buf = []
            while j < n:
                if expr[j] == "'":
                    if j + 1 < n and expr[j + 1] == "'":
                        buf.append("'")
                        j += 2
                        continue
                    break
                buf.append(expr[j])
                j += 1
            else:
                raise ValueError(f"Unterminated string in expression: {expr}")
            tokens.append(("STR", "".join(buf)))
            i = j + 1
            continue
        if ch.isalpha() or ch == "_":
            j = i
            while j < n and (expr[j].isalnum() or expr[j] in "._-"):
                j += 1
            ident = expr[i:j]
            tokens.append(("IDENT", ident))
            i = j
            continue
        if ch.isdigit():
            j = i
            while j < n and (expr[j].isdigit() or expr[j] == "."):
                j += 1
            tokens.append(("NUM", float(expr[i:j]) if "." in expr[i:j] else int(expr[i:j])))
            i = j
            continue
        raise ValueError(f"Unsupported token at {i} in expression: {expr}")
    return tokens


def _eval_gha_expr(expr, context):
    tokens = _gha_tokenize(expr)
    pos = 0

    def peek():
        return tokens[pos] if pos < len(tokens) else (None, None)

    def consume(expected_kind=None, expected_val=None):
        nonlocal pos
        tok = peek()
        if expected_kind is not None and tok[0] != expected_kind:
            raise ValueError(f"Expected {expected_kind}, got {tok} in {expr}")
        if expected_val is not None and tok[1] != expected_val:
            raise ValueError(f"Expected {expected_val}, got {tok} in {expr}")
        pos += 1
        return tok

    def resolve(path):
        cur = context
        for part in path.split("."):
            if isinstance(cur, dict) and part in cur:
                cur = cur[part]
            else:
                return None
        return cur

    def parse_or():
        val = parse_and()
        while peek() == ("OP", "||"):
            consume()
            rhs = parse_and()
            val = val if _gha_truthy(val) else rhs
        return val

    def parse_and():
        val = parse_eq()
        while peek() == ("OP", "&&"):
            consume()
            rhs = parse_eq()
            val = rhs if _gha_truthy(val) else val
        return val

    def parse_eq():
        val = parse_unary()
        while peek()[0] == "OP" and peek()[1] in ("==", "!="):
            op = consume()[1]
            rhs = parse_unary()
            eq = val == rhs
            val = eq if op == "==" else not eq
        return val

    def parse_unary():
        if peek()[0] == "!":
            consume()
            return not _gha_truthy(parse_unary())
        return parse_primary()

    def parse_primary():
        kind, val = peek()
        if kind == "(":
            consume("(")
            inner = parse_or()
            consume(")")
            return inner
        if kind in ("STR", "NUM"):
            consume()
            return val
        if kind == "IDENT":
            consume()
            if peek()[0] == "(":
                consume("(")
                args = []
                if peek()[0] != ")":
                    args.append(parse_or())
                    while peek()[0] == ",":
                        consume(",")
                        args.append(parse_or())
                consume(")")
                if val == "success":
                    return bool(context.get("_success", True))
                if val == "cancelled":
                    return bool(context.get("_cancelled", False))
                if val == "format":
                    fmt = str(args[0])
                    return fmt.format(*["" if a is None else a for a in args[1:]])
                if val == "fromJSON":
                    return json.loads(str(args[0]))
                raise ValueError(f"Unsupported function {val} in {expr}")
            if val == "true":
                return True
            if val == "false":
                return False
            if val == "null":
                return None
            return resolve(val)
        raise ValueError(f"Unexpected token {kind, val} in {expr}")

    result = parse_or()
    if pos != len(tokens):
        raise ValueError(f"Trailing tokens {tokens[pos:]} in {expr}")
    return result


def _eval_gha_template(template, context):
    def repl(match):
        val = _eval_gha_expr(match.group(1), context)
        return "" if val is None else str(val)

    return re.sub(r"\$\{\{(.*?)\}\}", repl, str(template))


def _expr_root_contexts(expr):
    contexts = set()
    i = 0
    n = len(expr)
    while i < n:
        ch = expr[i]
        if ch == "'":
            i += 1
            while i < n:
                if expr[i] == "'":
                    if i + 1 < n and expr[i + 1] == "'":
                        i += 2
                        continue
                    i += 1
                    break
                i += 1
            continue
        if ch.isalpha() or ch == "_":
            j = i
            while j < n and (expr[j].isalnum() or expr[j] in "._-"):
                j += 1
            ident = expr[i:j]
            k = j
            while k < n and expr[k].isspace():
                k += 1
            is_call = k < n and expr[k] == "("
            prev_is_dot = i > 0 and expr[i - 1] == "."
            ident_lower = ident.lower()
            if not is_call and not prev_is_dot and ident_lower not in {"true", "false", "null"}:
                contexts.add(ident_lower.split(".", 1)[0])
            i = j
            continue
        i += 1
    return contexts


def _extract_gha_expressions(text):
    exprs = []
    s = str(text)
    i = 0
    n = len(s)
    while i < n:
        start = s.find("${{", i)
        if start == -1:
            break
        j = start + 3
        in_quote = False
        end = -1
        while j < n:
            ch = s[j]
            if in_quote:
                if ch == "'":
                    if j + 1 < n and s[j + 1] == "'":
                        j += 2
                        continue
                    in_quote = False
                j += 1
                continue
            if ch == "'":
                in_quote = True
                j += 1
                continue
            if s.startswith("}}", j):
                end = j
                break
            j += 1
        if end == -1:
            break
        exprs.append(s[start + 3:end])
        i = end + 2
    return exprs


def _env_expr_root_contexts(env_map):
    refs = []
    if not isinstance(env_map, dict):
        return refs
    for key, value in env_map.items():
        for field, raw in (("key", key), ("value", value)):
            for expr in _extract_gha_expressions(raw):
                refs.append((str(key), field, expr.strip(), _expr_root_contexts(expr)))
    return refs


WORKFLOW_ENV_FORBIDDEN_CONTEXTS = {"env", "secrets", "runner", "steps", "job", "needs", "strategy", "matrix"}
JOB_ENV_FORBIDDEN_CONTEXTS = {"env", "runner", "steps", "job"}


def _invalid_env_context_errors(wf_data, rel="workflow"):
    errors = []
    if not isinstance(wf_data, dict):
        return errors
    for key, field, expr, roots in _env_expr_root_contexts(wf_data.get("env")):
        bad = sorted(roots & WORKFLOW_ENV_FORBIDDEN_CONTEXTS)
        if bad:
            errors.append(
                f"{rel} workflow-level env[{key!r}] ({field}) references invalid contexts {bad} in: {expr}"
            )
    for job_id, job in (wf_data.get("jobs") or {}).items():
        if not isinstance(job, dict):
            continue
        for key, field, expr, roots in _env_expr_root_contexts(job.get("env")):
            bad = sorted(roots & JOB_ENV_FORBIDDEN_CONTEXTS)
            if bad:
                errors.append(
                    f"{rel} jobs.{job_id}.env[{key!r}] ({field}) references invalid contexts {bad} in: {expr}"
                )
    return errors


def _needs_set(job):
    needs = job.get("needs", [])
    if isinstance(needs, str):
        return {needs}
    return set(needs)


def _non_comment_text(script):
    return "\n".join(line for line in script.splitlines() if not line.lstrip().startswith("#"))


def _ctest_invocations(run_script):
    joined = re.sub(r"\\\r?\n\s*", " ", run_script)
    invocations = []
    for raw_line in joined.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if re.search(r"(?:^|[;&|\s])ctest(?:\.exe)?\s+(?:--?[A-Za-z]|@\()", line):
            invocations.append(line)
    return invocations


NATIVE_BUILD_IF = {platform: "needs.changes.outputs.build == 'true'" for platform in PLATFORMS}
NATIVE_BUILD_IF["macos"] = "needs.changes.outputs.build == 'true' || matrix.suite == 'ctest'"
# These jobs split a fast models step from a native build behind an exact native cache. The Linux headless core job
# has no fast model suite and compiles its dependencies in the CMake tree (native_cache.py has no linux platform).
CACHED_NATIVE_PLATFORMS = tuple(platform for platform in PLATFORMS if platform != "linux")


class WorkflowContractTests(unittest.TestCase):
    def setUp(self):
        self.assertTrue(WORKFLOW.is_file(), "Hosted CI workflow is missing")
        self.text = WORKFLOW.read_text(encoding="utf-8")
        # BaseLoader keeps GitHub's YAML 1.2 `on` key intact.
        self.workflow = yaml.load(self.text, Loader=yaml.BaseLoader)

    def test_events_do_not_publish(self):
        events = self.workflow["on"]
        self.assertEqual(set(events), {"pull_request", "push", "workflow_dispatch"})
        self.assertNotIn("tags", events["push"])
        self.assertNotIn("schedule", events)
        inputs = events["workflow_dispatch"]["inputs"]
        self.assertEqual(inputs["platform"]["options"], ["all", *PLATFORMS])
        self.assertEqual(inputs["checks"]["options"], ["contracts", "models", "build", "native", "full"])

        self.assertEqual(self.workflow["permissions"], {"contents": "read"})
        self.assertNotIn("secrets.", self.text)
        self.assertNotIn("environment", self.workflow)
        self.assertNotRegex(self.text, r"(?m)^\s*environment:")

        group = self.workflow["concurrency"]["group"]
        self.assertIn("github.event_name", group)
        self.assertIn("github.event.pull_request.number", group)
        self.assertIn("github.ref", group)
        self.assertIn("inputs.platform", group)
        self.assertIn("inputs.checks", group)

        for job in self.workflow["jobs"].values():
            self.assertNotIn("environment", job)
            self.assertNotIn("continue-on-error", job)
            for step in job["steps"]:
                if "continue-on-error" in step:
                    self.assertTrue(step.get("uses", "").startswith("actions/cache/restore@"))

    def test_jobs_not_acquired_by_a_runner_are_reported_and_retried_without_changing_the_verdict(self):
        steps = self.workflow["jobs"]["result"]["steps"]
        verify = next(i for i, step in enumerate(steps) if "affected_platforms.py verify" in step.get("run", ""))
        summary = [i for i, step in enumerate(steps) if "runner_acquisition.py" in step.get("run", "")]
        self.assertEqual(summary, [verify + 1], "the summary explains verify's verdict, so it runs right after it")
        self.assertNotIn("if", steps[verify], "verify must always decide the result job's conclusion")
        self.assertEqual(_strip_expr(steps[verify + 1]["if"]), "!cancelled()", "explain failed runs too")
        self.assertEqual(steps[verify + 1]["run"].strip(), "python3 scripts/ci/runner_acquisition.py summary")
        self.assertEqual(steps[verify + 1]["env"], {"GITHUB_TOKEN": "${{ github.token }}"})
        for step in steps:
            self.assertNotIn("continue-on-error", step)

        retry = yaml.load(RETRY.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
        self.assertEqual(retry["on"], {"workflow_run": {"workflows": [self.workflow["name"]], "types": ["completed"]}})
        self.assertEqual(retry["permissions"], {"contents": "read", "actions": "write", "checks": "read"})
        self.assertEqual(retry["concurrency"], {"group": "ci-retry", "cancel-in-progress": "false"})
        self.assertEqual(set(retry["jobs"]), {"retry"})
        job = retry["jobs"]["retry"]
        self.assertEqual(_norm(job["if"]),
                         "github.event.workflow_run.conclusion == 'failure' && "
                         "github.event.workflow_run.head_repository.full_name == github.repository")
        self.assertNotIn("permissions", job)
        self.assertNotIn("self-hosted", str(job["runs-on"]))
        self.assertLessEqual(int(job["timeout-minutes"]), 10)
        checkout, run = job["steps"]
        self.assertRegex(checkout["uses"], r"^actions/checkout@[0-9a-f]{40}$")
        self.assertEqual(checkout["with"], {"persist-credentials": "false", "sparse-checkout": "scripts/ci"})
        self.assertEqual(run["run"].strip(), "python3 scripts/ci/runner_acquisition.py retry")
        self.assertEqual(run["env"], {"GITHUB_TOKEN": "${{ github.token }}"})
        self.assertNotIn("if", run)

    def test_pr_cache_cleanup_only_deletes_its_own_merge_ref(self):
        cleanup = yaml.load(CLEANUP.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
        self.assertEqual(cleanup["on"], {"pull_request": {"types": ["closed"]}})
        self.assertEqual(cleanup["permissions"], {"actions": "write"})
        job = cleanup["jobs"]["cleanup"]
        self.assertEqual(_norm(job["if"]), "github.event.pull_request.head.repo.full_name == github.repository")
        self.assertEqual([step for step in job["steps"] if "uses" in step], [], "Do not run repository code")
        run_steps = [step for step in job["steps"] if "run" in step]
        self.assertEqual(len(run_steps), 1)
        step = run_steps[0]
        self.assertEqual(step["env"]["CACHE_REF"], "refs/pull/${{ github.event.pull_request.number }}/merge")
        self.assertIn("actions/caches?ref=$CACHE_REF", step["run"])
        self.assertEqual(step["run"].count("--method DELETE"), 1)

    def test_all_platforms_are_selected_bounded_and_gated(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(set(jobs), {"changes", "contracts", *PLATFORMS, "windows-batch-selection", TESTED_TREE_JOB,
                                     "result"})
        for name, job in jobs.items():
            with self.subTest(job=name):
                timeout = int(job["timeout-minutes"])
                self.assertGreater(timeout, 0)
                self.assertLessEqual(timeout, 180)
                if name == "changes":
                    self.assertEqual(job["permissions"], {"contents": "read", "actions": "read"})
                elif name == "result":
                    self.assertEqual(job["permissions"], {"contents": "read", "actions": "read", "checks": "read"})
                else:
                    self.assertNotIn("permissions", job)
                self.assertNotIn("self-hosted", str(job["runs-on"]))
                if name in PLATFORMS or name == "contracts":
                    self.assertIn("changes", _needs_set(job))
                    self.assertEqual(_strip_expr(job["if"]), f"needs.changes.outputs.{name} == 'true'")

        selection = jobs["changes"]
        self.assertTrue(
            {*PLATFORMS, "cold", "draft", "windows_runner", "ios_runner", "mode", "scope",
             "checks", "contracts", "models", "build", "native", "macos_matrix"}.issubset(set(selection["outputs"]))
        )
        self.assertIn("affected_platforms.py select",
                      "\n".join(step.get("run", "") for step in selection["steps"]))

        for row in macos_matrix("full"):
            self.assertNotIn("self-hosted", str(row["runner"]))
        self.assertNotIn("self-hosted", windows_runner("pull_request", False, "full"))

        result = jobs["result"]
        self.assertEqual(_needs_set(result), set(jobs) - {"result", TESTED_TREE_JOB})
        result_if = _strip_expr(result["if"])
        self.assertIn("!cancelled()", result_if)
        self.assertIn("needs.changes.outputs.draft != 'true'", result_if)
        verify_steps = [step for step in result["steps"] if "affected_platforms.py verify" in step.get("run", "")]
        self.assertEqual(len(verify_steps), 1)
        self.assertEqual(verify_steps[0]["env"]["NEEDS"], "${{ toJSON(needs) }}")

    def test_actions_and_artifact_paths_are_constrained(self):
        for name, job in self.workflow["jobs"].items():
            uploads = []
            for step in job["steps"]:
                uses = step.get("uses")
                if not uses:
                    continue
                self.assertRegex(uses, r"^[^@]+@[0-9a-f]{40}$")
                if uses.startswith("actions/checkout@"):
                    self.assertEqual(step["with"]["persist-credentials"], "false")
                if uses.startswith("actions/upload-artifact@"):
                    uploads.append(step)
                    self.assertEqual(_strip_expr(step["if"]), "always()")
                    retention = int(step["with"]["retention-days"])
                    self.assertGreaterEqual(retention, 1)
                    self.assertLessEqual(retention, 30)
                    paths = [line.strip() for line in step["with"]["path"].splitlines() if line.strip()]
                    self.assertTrue(paths)
                    for path in paths:
                        self.assertTrue(path.startswith("build/ci/"), f"{name}: unsafe artifact path {path}")
                        self.assertNotIn("..", path.split("/"))
                        self.assertTrue(path.endswith(ALLOWED_ARTIFACT_EXTENSIONS),
                                        f"{name}: non-log/report artifact path {path}")
            names = [step["with"]["name"] for step in uploads]
            if name == TESTED_TREE_JOB:
                self.assertEqual(names, [TESTED_TREE_ARTIFACT])
            else:
                self.assertFalse([upload for upload in names if upload.startswith(TREE_ARTIFACT_PREFIX)], name)
            if name in ("changes", "result"):
                self.assertEqual(uploads, [], name)
            elif name != TESTED_TREE_JOB:
                self.assertGreaterEqual(len(uploads), 1, name)

    def test_actionlint_declares_custom_hosted_labels_without_legacy_self_hosted(self):
        self.assertTrue(ACTIONLINT.is_file(), "Declare custom labels for actionlint")
        policy = yaml.load(ACTIONLINT.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
        labels = policy["self-hosted-runner"]["labels"]
        self.assertTrue(labels)
        for label in labels:
            self.assertFalse(label.startswith("rawlab-"), f"Legacy self-hosted label left in actionlint.yaml: {label}")
            self.assertNotEqual(label, "self-hosted")

        custom_runs_on = set()
        cleanup = yaml.load(CLEANUP.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
        for workflow in (self.workflow, cleanup):
            for job in workflow["jobs"].values():
                runs_on = job["runs-on"]
                items = runs_on if isinstance(runs_on, list) else [runs_on]
                for item in items:
                    if not str(item).startswith("${{") and not str(item).startswith(STANDARD_HOSTED_PREFIXES):
                        custom_runs_on.add(str(item))
        for row in macos_matrix("full"):
            if not row["runner"].startswith(STANDARD_HOSTED_PREFIXES):
                custom_runs_on.add(row["runner"])
        win_runner = windows_runner("pull_request", False, "full")
        if not win_runner.startswith(STANDARD_HOSTED_PREFIXES):
            custom_runs_on.add(win_runner)
        self.assertTrue(custom_runs_on.issubset(set(labels)),
                        f"Missing custom runner labels in actionlint.yaml: {custom_runs_on - set(labels)}")

    def test_exact_native_caches_are_reused_except_by_cold_builds(self):
        for name in CACHED_NATIVE_PLATFORMS:
            with self.subTest(job=name):
                steps = self.workflow["jobs"][name]["steps"]
                restores = [s for s in steps if s.get("uses", "").startswith("actions/cache/restore@")]
                saves = [s for s in steps if s.get("uses", "").startswith("actions/cache/save@")]

                native_restores = [s for s in restores if s.get("id") == "native-cache"]
                self.assertEqual(len(native_restores), 1)
                restore = native_restores[0]
                native_saves = [s for s in saves if s["with"].get("key") == restore["with"].get("key")]
                self.assertEqual(len(native_saves), 1)
                save = native_saves[0]

                local_native_platforms = ("windows", "macos", "ios")
                local_cache_script = "local_windows_cache.py" if name == "windows" else "local_apple_cache.py"

                def _guarded(env_name, clause):
                    wrapped = f"({clause})" if " || " in clause else clause
                    return f"runner.environment == '{env_name}' && {wrapped}"

                expected_restore_if = (
                    _guarded("github-hosted", NATIVE_BUILD_IF[name])
                    if name in local_native_platforms
                    else NATIVE_BUILD_IF[name]
                )
                self.assertEqual(_strip_expr(restore["if"]), expected_restore_if)
                self.assertEqual(restore.get("continue-on-error"), "true")
                self.assertEqual(_norm(restore["with"].get("lookup-only")),
                                 "${{ needs.changes.outputs.cold == 'true' }}")
                self.assertNotIn("restore-keys", restore["with"])
                self.assertEqual(save["with"], {k: restore["with"][k] for k in ("key", "path")})
                save_if = _strip_expr(save["if"])
                self.assertIn("success()", save_if)
                if name in local_native_platforms:
                    self.assertIn("runner.environment == 'github-hosted'", save_if)
                self.assertIn("steps.native-cache.outcome == 'success'", save_if)
                self.assertIn("steps.native-cache.outputs.cache-hit != 'true'", save_if)

                builds = [s for s in steps if "run" in s and _strip_expr(s.get("if", "")) == NATIVE_BUILD_IF[name]
                          and "RAWLAB_CI_CACHE_HIT" in s.get("env", {})]
                self.assertEqual(len(builds), 1)
                build = builds[0]
                cache_hit_expr = _norm(build["env"]["RAWLAB_CI_CACHE_HIT"])
                self.assertIn("needs.changes.outputs.cold != 'true'", cache_hit_expr)
                self.assertIn("steps.native-cache.outputs.cache-hit == 'true'", cache_hit_expr)
                if name in local_native_platforms:
                    self.assertIn("steps.native-local.outputs.cache-hit == 'true'", cache_hit_expr)
                self.assertLess(steps.index(restore), steps.index(build))
                self.assertLess(steps.index(build), steps.index(save))
                if name in local_native_platforms:
                    local_restores = [s for s in steps if s.get("id") == "native-local"]
                    self.assertEqual(len(local_restores), 1)
                    local_restore = local_restores[0]
                    self.assertEqual(_strip_expr(local_restore["if"]),
                                     _guarded("self-hosted", NATIVE_BUILD_IF[name]))
                    self.assertNotIn("continue-on-error", local_restore)
                    self.assertIn(f"{local_cache_script} restore", local_restore["run"])
                    self.assertLess(steps.index(local_restore), steps.index(build))
                    local_saves = [s for s in steps if f"{local_cache_script} save" in s.get("run", "")]
                    self.assertEqual(len(local_saves), 1)
                    local_save = local_saves[0]
                    self.assertLess(steps.index(build), steps.index(local_save))
                    local_save_if = _strip_expr(local_save["if"])
                    base_local_ctx = {
                        "_success": True,
                        "runner": {"environment": "self-hosted"},
                        "needs": {"changes": {"outputs": {"build": "true"}}},
                        "matrix": {"suite": "all"},
                        "github": {"repository": "dancancer/RawLab", "event_name": "push", "event": {}},
                        "steps": {"native-local": {"outcome": "success", "outputs": {"cache-hit": "false"}}},
                    }
                    self.assertTrue(_gha_truthy(_eval_gha_expr(local_save_if, base_local_ctx)))
                    self.assertFalse(_gha_truthy(_eval_gha_expr(local_save_if, {**base_local_ctx, "runner": {"environment": "github-hosted"}})))
                    self.assertFalse(_gha_truthy(_eval_gha_expr(local_save_if, {**base_local_ctx, "needs": {"changes": {"outputs": {"build": "false"}}}})))
                    if name == "macos":
                        self.assertTrue(_gha_truthy(_eval_gha_expr(local_save_if, {
                            **base_local_ctx,
                            "needs": {"changes": {"outputs": {"build": "false"}}},
                            "matrix": {"suite": "ctest"},
                        })))
                    self.assertFalse(_gha_truthy(_eval_gha_expr(local_save_if, {**base_local_ctx, "_success": False})))
                    self.assertFalse(_gha_truthy(_eval_gha_expr(local_save_if, {
                        **base_local_ctx,
                        "steps": {"native-local": {"outcome": "success", "outputs": {"cache-hit": "true"}}},
                    })))

                extra_restores = [s for s in restores if s is not restore]
                for extra in extra_restores:
                    self.assertEqual(extra.get("continue-on-error"), "true")
                    if name in local_native_platforms:
                        self.assertIn("runner.environment == 'github-hosted'", _strip_expr(extra.get("if", "")))
                    extra_id = extra["id"]
                    matching_saves = [s for s in saves if s["with"].get("key") == extra["with"].get("key")]
                    self.assertEqual(len(matching_saves), 1)
                    extra_save = matching_saves[0]
                    extra_save_if = _strip_expr(extra_save["if"])
                    self.assertIn("success()", extra_save_if)
                    if name in local_native_platforms:
                        self.assertIn("runner.environment == 'github-hosted'", extra_save_if)
                    self.assertIn(f"steps.{extra_id}.outcome == 'success'", extra_save_if)
                    self.assertIn(f"steps.{extra_id}.outputs.cache-hit != 'true'", extra_save_if)
                    self.assertLess(steps.index(extra), steps.index(build))
                    self.assertLess(steps.index(build), steps.index(extra_save))

    def test_fast_models_are_separate_from_native_builds_on_every_platform(self):
        for platform in CACHED_NATIVE_PLATFORMS:
            with self.subTest(platform=platform):
                steps = self.workflow["jobs"][platform]["steps"]
                model_steps = [s for s in steps if "needs.changes.outputs.models" in s.get("if", "")]
                self.assertEqual(len(model_steps), 1)
                model_run = model_steps[0]["run"]
                for marker in NATIVE_BUILD_MARKERS:
                    self.assertNotIn(marker, model_run)
                if platform in ("macos", "ios"):
                    self.assertIn("apple-models.sh", model_run)
                for step in steps:
                    clause = f"({NATIVE_BUILD_IF[platform]})" if " || " in NATIVE_BUILD_IF[platform] else NATIVE_BUILD_IF[platform]
                    if step.get("id") == "native-cache" and platform in ("windows", "macos", "ios"):
                        self.assertEqual(_strip_expr(step.get("if", "")),
                                         f"runner.environment == 'github-hosted' && {clause}")
                    elif step.get("id") == "native-local" and platform in ("windows", "macos", "ios"):
                        self.assertEqual(_strip_expr(step.get("if", "")),
                                         f"runner.environment == 'self-hosted' && {clause}")
                    elif step.get("id") in ("native-key", "native-cache") or "RAWLAB_CI_CACHE_HIT" in step.get("env", {}):
                        self.assertEqual(_strip_expr(step.get("if", "")), NATIVE_BUILD_IF[platform])

    def test_builds_are_not_feature_reduced_and_ui_stays_local(self):
        self.assertNotRegex(self.text, r"SONY2FUJI_ENABLE_\w+=OFF")
        self.assertNotRegex(self.text, r"RAWLAB_RUM_LOCAL[=: ]+['\"]?1")
        self.assertNotIn("-Test -SelfContained", self.text)

        sources = [
            *(_non_comment_text(step.get("run", ""))
              for job in self.workflow["jobs"].values()
              for step in job["steps"]),
            _non_comment_text(APPLE_MODELS.read_text(encoding="utf-8")),
            _non_comment_text(WINDOWS_MODELS.read_text(encoding="utf-8")),
        ]
        for source in sources:
            for ui_marker in UI_TEST_MARKERS:
                self.assertNotIn(ui_marker, source)

        for job in self.workflow["jobs"].values():
            for step in job["steps"]:
                for line in _non_comment_text(step.get("run", "")).splitlines():
                    if "presentation.sh" in line:
                        self.assertIn("--models-only", line)

    def test_ctest_never_silently_skips_and_hosted_ci_needs_no_private_dcp(self):
        invocations = []
        for job_name, job in self.workflow["jobs"].items():
            for step in job["steps"]:
                for invocation in _ctest_invocations(step.get("run", "")):
                    invocations.append((job_name, invocation))
                    self.assertIn("--no-tests=error", invocation, f"{job_name}: ctest missing --no-tests=error")
                    if job_name.startswith("windows"):
                        self.assertNotRegex(invocation, r"(?i)-C\s+['\"]?Debug['\"]?")
        self.assertGreaterEqual(len(invocations), 2)
        self.assertNotRegex(self.text, r"\bRAWLAB_TEST_(?:CANON_)?DCP\b",
                            "Hosted CI must not require private DCP profiles")

    def test_warp_regressions_require_an_explicit_windows_request(self):
        warp_steps = [
            step for step in self.workflow["jobs"]["windows"]["steps"]
            if "d3d11" in step.get("run", "") and "check-mutations.ps1" in step.get("run", "")
        ]
        self.assertEqual(len(warp_steps), 1)
        step = warp_steps[0]
        self.assertEqual(_strip_expr(step["if"]),
                         "github.event_name == 'workflow_dispatch' && inputs.platform == 'windows' && inputs.checks == 'models'")
        self.assertNotIn("continue-on-error", step)
        self.assertIn("--no-tests=error", step["run"])
        self.assertIn("$LASTEXITCODE", step["run"])

    def test_automatic_d3d11_step_only_builds_and_follows_the_selection(self):
        self.assertEqual(self.workflow["jobs"]["changes"]["outputs"]["d3d11_build"],
                         "${{ steps.select.outputs.d3d11_build }}")
        self.assertIn("windows", _needs_set(self.workflow["jobs"]["result"]))
        steps = self.workflow["jobs"]["windows"]["steps"]
        builds = [step for step in steps if "cmake -S RawLabWindows/tests/native/d3d11" in step.get("run", "")]
        self.assertEqual(len(builds), 2, "one build-only automatic step and the existing manual regression step")
        automatic = next(step for step in builds if "check-mutations.ps1" not in step["run"])
        self.assertEqual(_strip_expr(automatic["if"]), "needs.changes.outputs.d3d11_build == 'true'")
        self.assertIn("cmake --build build/d3d11-warp", automatic["run"])
        self.assertNotIn("ctest", automatic["run"])
        self.assertNotIn("check-mutations.ps1", automatic["run"])
        self.assertNotIn("continue-on-error", automatic)
        self.assertIn("$LASTEXITCODE", automatic["run"])
        d3d11_dir = ROOT / "RawLabWindows/tests/native/d3d11"
        self.assertEqual(sorted(path.name for path in d3d11_dir.glob("*.ps1")), ["check-mutations.ps1"])
        for step in steps:
            if step is not automatic and "check-mutations.ps1" not in step.get("run", ""):
                self.assertNotIn("d3d11-warp", step.get("run", ""), step.get("name"))

    def test_shader_changes_run_only_the_d3d11_shader_ctest_after_the_batch_selection_build(self):
        self.assertEqual(self.workflow["jobs"]["changes"]["outputs"]["d3d11_shader"],
                         "${{ steps.select.outputs.d3d11_shader }}")
        steps = self.workflow["jobs"]["windows-batch-selection"]["steps"]
        guards = [step for step in steps if "d3d11_shader" in step.get("if", "")]
        self.assertEqual(len(guards), 1)
        guard = guards[0]
        self.assertEqual(_strip_expr(guard["if"]), "needs.changes.outputs.d3d11_shader == 'true'")
        self.assertNotIn("continue-on-error", guard)
        invocations = _ctest_invocations(guard["run"])
        self.assertEqual(len(invocations), 1)
        args = invocations[0]
        self.assertRegex(args, r"--test-dir\s+build/windows-native")
        self.assertRegex(args, r"-C\s+Release")
        self.assertRegex(args, r"-R\s+'\^d3d11_shader\$'", "exactly the one shader test, not the native label set")
        self.assertNotRegex(args, r"\s-L\s")
        self.assertIn("--no-tests=error", args)
        self.assertIn("$LASTEXITCODE", guard["run"])
        build = next(step for step in steps if "RawLabWindows/native" in step.get("run", ""))
        self.assertIn("'d3d11_shader_tests'", build["run"])
        self.assertLess(steps.index(build), steps.index(guard))
        self.assertNotIn("build.ps1", guard["run"])
        for step in self.workflow["jobs"]["windows"]["steps"]:
            self.assertNotIn("d3d11_shader", step.get("if", ""), "the Windows native job is not started for shader changes")

    def test_gpu_ai_inputs_are_gated_to_arm64_full_checks(self):
        mac_steps = [step for step in self.workflow["jobs"]["macos"]["steps"]
                     if "ai-inputs.py" in step.get("run", "")]
        self.assertEqual(len(mac_steps), 1)
        self.assertEqual(_strip_expr(mac_steps[0]["if"]), "needs.changes.outputs.checks == 'full' && matrix.arch == 'arm64'")
        full_matrix = macos_matrix("full")
        self.assertTrue(any(row["arch"] == "arm64" for row in full_matrix))
        self.assertTrue(any(row["arch"] == "x86_64" for row in full_matrix))

        win_steps = [step for step in self.workflow["jobs"]["windows"]["steps"]
                     if "ai-inputs.py" in step.get("run", "")]
        for step in win_steps:
            self.assertEqual(_strip_expr(step["if"]), "needs.changes.outputs.checks == 'full'")

    @unittest.skipUnless(shutil.which("bash") and os.name != "nt", "POSIX bash")
    def test_local_full_rows_keep_ai_inputs_in_their_slot_cache(self):
        step = next(s for s in self.workflow["jobs"]["macos"]["steps"] if "ai-inputs.py" in s.get("run", ""))
        self.assertEqual(step["env"], {"CI_RUNNER_ENVIRONMENT": "${{ runner.environment }}"})
        with tempfile.TemporaryDirectory() as directory:
            bin_dir, seen = Path(directory, "bin"), Path(directory, "seen")
            bin_dir.mkdir()
            python = bin_dir / "python"
            python.write_text('#!/bin/sh\nprintf "%s|%s\\n" "${RAWLAB_AI_SHARED_CACHE-unset}" "$*" >> "$SEEN"\n')
            python.chmod(0o755)
            slot = Path(directory, "cache", "slot2")
            slot.mkdir(parents=True)
            for environment, cache, expected in (
                    ("github-hosted", None, "unset"),
                    ("github-hosted", str(slot), "unset"),
                    ("self-hosted", str(slot), f"{slot}/ai"),
                    ("self-hosted", None, None),
                    ("self-hosted", "cache/slot2", None),
                    ("self-hosted", str(Path(directory, "missing")), None)):
                with self.subTest(environment=environment, cache=cache):
                    seen.write_text("")
                    env = {"PATH": f"{bin_dir}:/usr/bin:/bin", "SEEN": str(seen), "RAWLAB_ARCH": "arm64",
                           "CI_RUNNER_ENVIRONMENT": environment}
                    if cache is not None:
                        env["RAWLAB_LOCAL_CACHE"] = cache
                    result = subprocess.run(["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", step["run"]],
                                            env=env, capture_output=True, text=True, timeout=30)
                    if expected is None:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("::error::", result.stdout)
                        self.assertEqual(seen.read_text(), "", "no download outside the slot cache")
                    else:
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertEqual(seen.read_text(),
                                         f"{expected}|scripts/ci/ai-inputs.py --platform macos --arch arm64\n")

    def test_batch_selection_is_an_isolated_automatic_job_on_the_windows_route(self):
        job = self.workflow["jobs"]["windows-batch-selection"]
        self.assertIn("changes", _needs_set(job))
        self.assertEqual(job["runs-on"], SELECTOR_RUNS_ON["windows-batch-selection"])
        self.assertEqual(_strip_expr(job["if"]),
                         "needs.changes.outputs.windows == 'true' && "
                         "needs.changes.outputs.mode == 'automatic' && "
                         "needs.changes.outputs.checks == 'models'")
        suite_steps = [step for step in job["steps"] if "run-v08.ps1" in step.get("run", "")]
        self.assertEqual(len(suite_steps), 1)
        suite = suite_steps[0]
        self.assertNotIn("if", suite)
        self.assertNotIn("continue-on-error", suite)
        self.assertRegex(suite["run"], r"-Only\s+['\"]batch-selection['\"]")

    def test_every_job_runs_on_a_pinned_hosted_label_or_a_selector_output(self):
        labels = set(yaml.load(ACTIONLINT.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)["self-hosted-runner"]["labels"])
        for name, job in self.workflow["jobs"].items():
            with self.subTest(job=name):
                runs_on = job["runs-on"]
                if name in SELECTOR_RUNS_ON:
                    self.assertEqual(runs_on, SELECTOR_RUNS_ON[name])
                    self.assertIn("changes", _needs_set(job))
                    continue
                self.assertIsInstance(runs_on, str)
                self.assertTrue(runs_on.startswith(STANDARD_HOSTED_PREFIXES) or runs_on in labels, runs_on)
                self.assertNotIn("${{", runs_on)
        self.assertEqual(self.workflow["jobs"]["macos"]["strategy"]["matrix"]["include"],
                         "${{ fromJSON(needs.changes.outputs.macos_matrix) }}")
        self.assertEqual(IOS_HOSTED_RUNNER, "xcode-27")
        self.assertIn(IOS_HOSTED_RUNNER, labels)
        self.assertTrue(windows_runner("push", False, "models").startswith(STANDARD_HOSTED_PREFIXES))

    def test_jobs_that_can_run_locally_are_read_only_and_secret_free(self):
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})
        self.assertNotIn("pull_request_target", self.workflow["on"])
        for name in SELECTOR_RUNS_ON:
            with self.subTest(job=name):
                job = self.workflow["jobs"][name]
                self.assertNotIn("permissions", job)
                self.assertNotIn("environment", job)
                text = yaml.safe_dump(job)
                self.assertNotIn("secrets.", text)
                self.assertNotIn("github.token", text, "a local job gets no token beyond the runner's own")
                self.assertNotIn("GITHUB_TOKEN", text)
                for step in job["steps"]:
                    if step.get("uses", "").startswith("actions/checkout@"):
                        self.assertEqual(step["with"]["persist-credentials"], "false")
        select = next(step for step in self.workflow["jobs"]["changes"]["steps"] if step.get("id") == "select")
        self.assertEqual(select["env"]["RAWLAB_LOCAL_RUNNERS"], "${{ vars.RAWLAB_LOCAL_RUNNERS }}")
        self.assertEqual(self.text.count("vars.RAWLAB_LOCAL_RUNNERS"), 1)
        self.assertEqual(self.workflow["jobs"]["changes"]["outputs"]["ios_runner"], "${{ steps.select.outputs.ios_runner }}")
        self.assertEqual(self.workflow["jobs"]["changes"]["outputs"]["linux_runner"], "${{ steps.select.outputs.linux_runner }}")

    def test_local_runner_steps_never_install_with_sudo_or_homebrew(self):
        for job in self.workflow["jobs"].values():
            for step in job["steps"]:
                self.assertNotRegex(_non_comment_text(step.get("run", "")), r"\bsudo\b")
        for name in SELECTOR_RUNS_ON:
            for step in self.workflow["jobs"][name]["steps"]:
                with self.subTest(job=name, step=step.get("name") or step.get("uses")):
                    if step.get("uses", "").startswith("actions/setup-python@"):
                        self.assertEqual(_strip_expr(step["if"]), "runner.environment == 'github-hosted'")
                    run = step.get("run", "")
                    if "apt-get" in _non_comment_text(run):
                        self.assertEqual(_strip_expr(step["if"]), "runner.environment == 'github-hosted'")
                    if "brew install" not in run:
                        continue
                    self.assertEqual(step["env"]["CI_RUNNER_ENVIRONMENT"], "${{ runner.environment }}")
                    lines = run.splitlines()
                    guard = next(i for i, line in enumerate(lines) if '"$CI_RUNNER_ENVIRONMENT" == self-hosted' in line)
                    other = next(i for i, line in enumerate(lines) if line.strip() == "else")
                    end = next(i for i, line in enumerate(lines) if line.strip() == "fi")
                    self.assertTrue(all(guard < other < i < end for i, line in enumerate(lines) if "brew " in line))
                    self.assertIn("scripts/ci/require-tools.sh", "\n".join(lines[guard:other]))

    def test_ios_takes_xcode_from_the_runner_env_locally_and_pins_it_hosted(self):
        job = self.workflow["jobs"]["ios"]
        self.assertNotIn("DEVELOPER_DIR", job.get("env", {}))
        steps = job["steps"]
        self.assertTrue(steps[0]["uses"].startswith("actions/checkout@"))
        select = steps[1]
        self.assertEqual(select["env"]["CI_RUNNER_ENVIRONMENT"], "${{ runner.environment }}")
        self.assertNotIn("if", select)
        script = select["run"]
        hosted_branch = script.split("else", 1)[1]
        self.assertIn('echo "DEVELOPER_DIR=/Applications/Xcode_27.1.app/Contents/Developer" >> "$GITHUB_ENV"', hosted_branch)
        with tempfile.TemporaryDirectory() as directory:
            for environment, developer_dir, expected in (
                    ("github-hosted", "", "DEVELOPER_DIR=/Applications/Xcode_27.1.app/Contents/Developer\n"),
                    ("self-hosted", directory, "JOBS=6\nCMAKE_BUILD_PARALLEL_LEVEL=6\n"),
                    ("self-hosted", "", None),
                    ("self-hosted", str(Path(directory, "missing")), None)):
                with self.subTest(environment=environment, developer_dir=developer_dir):
                    github_env = Path(directory, "github_env")
                    github_env.write_text("")
                    env = {"PATH": os.environ["PATH"], "GITHUB_ENV": str(github_env),
                           "CI_RUNNER_ENVIRONMENT": environment}
                    if developer_dir:
                        env["DEVELOPER_DIR"] = developer_dir
                    result = subprocess.run(["bash", "--noprofile", "--norc", "-e", "-o", "pipefail", "-c", script],
                                            env=env, capture_output=True, text=True)
                    if expected is None:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("::error::", result.stdout)
                    else:
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertEqual(github_env.read_text(), expected)

    def test_caches_that_differ_by_machine_get_local_keys_and_hosted_keys_stay_unchanged(self):
        hosted = {"runner": {"environment": "github-hosted", "os": "Windows"}}
        local = {"runner": {"environment": "self-hosted", "os": "Windows"}}
        steps = self.workflow["jobs"]["windows-batch-selection"]["steps"]
        keys = [step["with"]["key"] for step in steps if "x3f-rust" in str(step.get("with", {}).get("key", ""))]
        self.assertEqual(len(keys), 2, "restore and save")
        for key in keys:
            prefix = key.split("${{ hashFiles", 1)[0]
            self.assertEqual(_eval_gha_template(prefix, hosted), "rawlab-x3f-rust-v1-Windows-1.99.1-")
            self.assertEqual(_eval_gha_template(prefix, local), "rawlab-x3f-rust-v1-Windows-local-1.99.1-")

    VERIFIED_CACHES = {
        "rawlab-assets-v1-": "scripts/assets/prepare.py checks every asset's SHA-256",
        "rawlab-source-archives-v1-": "build-env.sh and download-archive.cmake check every archive's SHA-256",
        "${{ steps.dep-archives-key.outputs.key }}": "download-archive.cmake checks every archive's SHA-256",
        "rawlab-dep-archives-v1-": "the same archives, restored by prefix",
        "${{ steps.native-key.outputs.key }}": "native_cache.py: the key covers the workspace and ImageOS (local)",
    }

    def test_every_cache_of_a_locally_routable_job_is_separated_or_verified(self):
        seen = 0
        routable = sorted(name for name, job in self.workflow["jobs"].items() if "${{" in str(job.get("runs-on")))
        self.assertEqual(routable, ["ios", "linux", "macos", "windows", "windows-batch-selection"])
        for job_name in routable:
            job = self.workflow["jobs"][job_name]
            for step in job["steps"]:
                if not str(step.get("uses", "")).startswith("actions/cache"):
                    continue
                keys = [step["with"]["key"], *(line.strip() for line in str(step["with"].get("restore-keys", "")).splitlines()
                                               if line.strip())]
                for key in keys:
                    seen += 1
                    with self.subTest(job=job_name, step=step.get("name"), key=key[:60]):
                        if any(key.startswith(prefix) for prefix in self.VERIFIED_CACHES):
                            continue
                        prefix = key.split("${{ hashFiles", 1)[0]
                        context = {"github": {"job": job_name, "workspace": "/Volumes/RawLabCI/work/slot1/RawLab/RawLab"},
                                   "matrix": {"runner": "macos-26", "arch": "arm64"}}
                        hosted = _eval_gha_template(prefix, {**context, "runner": {"environment": "github-hosted",
                                                                                     "os": "macOS"}})
                        local = _eval_gha_template(prefix, {**context, "runner": {"environment": "self-hosted",
                                                                                    "os": "macOS"}})
                        self.assertIn("local-", local)
                        self.assertFalse(local.startswith(hosted) or hosted.startswith(local), (hosted, local))
        self.assertGreater(seen, 20)

    def test_unverified_batch_selection_caches_keep_their_hosted_keys(self):
        hosted = {"runner": {"environment": "github-hosted", "os": "Windows"}}
        local = {"runner": {"environment": "self-hosted", "os": "Windows"}}
        steps = self.workflow["jobs"]["windows-batch-selection"]["steps"]
        for kind, hosted_prefix, local_prefix in (("cargo", "rawlab-cargo-v1-Windows-", "rawlab-cargo-v1-local-Windows-"),
                                                  ("pip", "rawlab-pip-v1-Windows-3.12-", "rawlab-pip-v1-local-Windows-3.12-")):
            keys = [step["with"]["key"] for step in steps if f"rawlab-{kind}-v1" in str(step.get("with", {}).get("key", ""))]
            self.assertEqual(len(keys), 2, f"{kind}: restore and save")
            for key in keys:
                prefix = key.split("${{ hashFiles", 1)[0]
                with self.subTest(kind=kind):
                    self.assertEqual(_eval_gha_template(prefix, hosted), hosted_prefix)
                    self.assertEqual(_eval_gha_template(prefix, local), local_prefix)

    def test_batch_selection_installs_dotnet_where_a_local_runner_can_write(self):
        # Review M1: setup-dotnet's default directory is under Program Files on Windows.
        steps = self.workflow["jobs"]["windows-batch-selection"]["steps"]
        setup = next(index for index, step in enumerate(steps) if str(step.get("uses", "")).startswith("actions/setup-dotnet@"))
        env_idx = next(index for index, step in enumerate(steps) if step.get("id") == "windows-env")
        self.assertLess(env_idx, setup)
        step = steps[env_idx]
        self.assertIn("if ($env:CI_RUNNER_ENVIRONMENT -eq 'self-hosted') {", step["run"])
        self.assertIn('"DOTNET_INSTALL_DIR=$ciRoot\\dotnet"', step["run"])
        self.assertIn("throw 'Local Windows runners set RAWLAB_CI_ROOT in the runner .env.'", step["run"])

    def test_windows_runner_limits_cover_hosted_and_local_runners_only(self):
        for job_name in ("windows", "windows-batch-selection"):
            with self.subTest(job=job_name):
                step = next(s for s in self.workflow["jobs"][job_name]["steps"] if s.get("id") == "windows-env")
                self.assertEqual(step["env"]["CI_RUNNER_ENVIRONMENT"], "${{ runner.environment }}")
                script = step["run"]
                self.assertIn("if ($env:CI_RUNNER_ENVIRONMENT -eq 'self-hosted') {", script)
                self.assertIn("elseif ($env:CI_RUNNER_ENVIRONMENT -eq 'github-hosted') {", script)
                self.assertIn("throw 'Unknown Windows runner environment.'", script.split("else {", 1)[-1])
                local = script.split("elseif", 1)[0]
                self.assertIn("$ciRoot = $env:RAWLAB_CI_ROOT", local)
                self.assertIn("throw 'Local Windows runners set RAWLAB_CI_ROOT in the runner .env.'", local)
                hosted = script.split("elseif", 1)[1].split("else {", 1)[0]
                for line in ('$ciRoot = "$env:RUNNER_TEMP\\rawlab-ci"', "$jobs = 4", "$compilerProcesses = 4"):
                    self.assertIn(line, hosted)
                self.assertIn('"RAWLAB_ASSET_CACHE=$ciRoot\\cache\\assets"', script)

    def test_manual_concurrency_groups_isolate_platform_and_checks(self):
        group_tmpl = self.workflow["concurrency"]["group"]
        seen = {}
        for platform in ("all", *PLATFORMS):
            for checks in ("contracts", "models", "build", "native", "full"):
                ctx = {
                    "github": {
                        "workflow": "Hosted CI",
                        "event_name": "workflow_dispatch",
                        "ref": "refs/heads/development",
                        "event": {},
                    },
                    "inputs": {"platform": platform, "checks": checks},
                }
                group = _eval_gha_template(group_tmpl, ctx)
                self.assertNotIn(group, seen, f"Duplicate concurrency group for {(platform, checks)} and {seen.get(group)}")
                seen[group] = (platform, checks)
                self.assertEqual(group, _eval_gha_template(group_tmpl, ctx))

        push_group = _eval_gha_template(group_tmpl, {
            "github": {
                "workflow": "Hosted CI",
                "event_name": "push",
                "ref": "refs/heads/development",
                "event": {},
            },
            "inputs": {},
        })
        self.assertNotIn(push_group, seen)

    def test_fork_pull_requests_never_save_caches(self):
        save_steps = []
        local_save_steps = []
        for job_name, job in self.workflow["jobs"].items():
            for step in job["steps"]:
                uses = step.get("uses", "")
                if uses.startswith("actions/cache@"):
                    self.fail(f"{job_name}: bare actions/cache@ is forbidden; split restore and fork-gated save")
                if uses.startswith("actions/setup-") and "cache" in step.get("with", {}):
                    self.fail(f"{job_name}: {uses} must not configure built-in cache")
                if uses.startswith("actions/cache/save@"):
                    save_steps.append((job_name, step))
                if "local_windows_cache.py save" in step.get("run", "") or "local_apple_cache.py save" in step.get("run", ""):
                    local_save_steps.append((job_name, step))

        self.assertGreaterEqual(len(save_steps), 12)
        self.assertEqual(len(local_save_steps), 5)
        base_steps = {
            "assets-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "native-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "native-local": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "dep-archives-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "gradle-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "pip-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "cargo-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "x3f-rust-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "x3f-rust-local": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "swiftpm-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            "source-archives-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
        }
        base_matrix = {"suite": "all"}
        base_needs = {"changes": {"outputs": {"build": "true"}}}
        for kind, target_steps, active_env, inactive_env in (
            ("hosted", save_steps, "github-hosted", None),
            ("local", local_save_steps, "self-hosted", "github-hosted"),
        ):
            for job_name, step in target_steps:
                with self.subTest(kind=kind, job=job_name, step=step.get("name")):
                    expr = _strip_expr(step["if"])
                    fork_ctx = {
                        "_success": True,
                        "github": {
                            "repository": "dancancer/RawLab",
                            "event_name": "pull_request",
                            "event": {"pull_request": {"head": {"repo": {"full_name": "contributor/RawLab"}}}},
                        },
                        "needs": base_needs,
                        "steps": base_steps,
                        "matrix": base_matrix,
                        "runner": {"environment": active_env},
                    }
                    deleted_fork_ctx = {
                        **fork_ctx,
                        "github": {
                            "repository": "dancancer/RawLab",
                            "event_name": "pull_request",
                            "event": {"pull_request": {"head": {"repo": None}}},
                        },
                    }
                    internal_pr_ctx = {
                        **fork_ctx,
                        "github": {
                            "repository": "dancancer/RawLab",
                            "event_name": "pull_request",
                            "event": {"pull_request": {"head": {"repo": {"full_name": "dancancer/RawLab"}}}},
                        },
                    }
                    push_ctx = {
                        **fork_ctx,
                        "github": {"repository": "dancancer/RawLab", "event_name": "push", "event": {}},
                    }
                    dispatch_ctx = {
                        **fork_ctx,
                        "github": {"repository": "dancancer/RawLab", "event_name": "workflow_dispatch", "event": {}},
                    }
                    self.assertFalse(_gha_truthy(_eval_gha_expr(expr, fork_ctx)))
                    self.assertFalse(_gha_truthy(_eval_gha_expr(expr, deleted_fork_ctx)))
                    self.assertTrue(_gha_truthy(_eval_gha_expr(expr, internal_pr_ctx)))
                    self.assertTrue(_gha_truthy(_eval_gha_expr(expr, push_ctx)))
                    self.assertTrue(_gha_truthy(_eval_gha_expr(expr, dispatch_ctx)))
                    if inactive_env is not None:
                        self.assertFalse(_gha_truthy(_eval_gha_expr(expr, {**push_ctx, "runner": {"environment": inactive_env}})))
                        self.assertFalse(_gha_truthy(_eval_gha_expr(expr, {**push_ctx, "_success": False})))

    def test_edited_pull_requests_only_rerun_on_base_change(self):
        pr_cfg = self.workflow["on"]["pull_request"]
        self.assertIn("edited", pr_cfg["types"])

        self.assertNotIn("if", self.workflow["jobs"]["changes"])
        changes_name = _strip_expr(self.workflow["jobs"]["changes"]["name"])
        self.assertEqual(self.workflow["jobs"]["changes"]["outputs"]["reference"], "${{ steps.select.outputs.reference }}")
        result_if = _strip_expr(self.workflow["jobs"]["result"]["if"])
        group_tmpl = self.workflow["concurrency"]["group"]

        title_edit_ctx = {
            "github": {
                "workflow": "Hosted CI",
                "event_name": "pull_request",
                "ref": "refs/pull/42/merge",
                "event": {"action": "edited", "pull_request": {"number": 42}, "changes": {"title": {"from": "old"}}},
            },
        }
        base_edit_ctx = {
            "github": {
                "workflow": "Hosted CI",
                "event_name": "pull_request",
                "ref": "refs/pull/42/merge",
                "event": {
                    "action": "edited",
                    "pull_request": {"number": 42},
                    "changes": {"base": {"ref": {"from": "development"}}},
                },
            },
        }
        sync_ctx = {
            "github": {
                "workflow": "Hosted CI",
                "event_name": "pull_request",
                "ref": "refs/pull/42/merge",
                "event": {"action": "synchronize", "pull_request": {"number": 42}},
            },
        }
        push_ctx = {
            "github": {
                "workflow": "Hosted CI",
                "event_name": "push",
                "ref": "refs/heads/development",
                "event": {},
            },
        }
        dispatch_ctx = {
            "github": {
                "workflow": "Hosted CI",
                "event_name": "workflow_dispatch",
                "ref": "refs/heads/development",
                "event": {},
            },
            "inputs": {"platform": "all", "checks": "models"},
        }

        self.assertEqual(_eval_gha_expr(changes_name, title_edit_ctx), EDIT_JOB)
        for ctx in (base_edit_ctx, sync_ctx, push_ctx, dispatch_ctx):
            self.assertEqual(_eval_gha_expr(changes_name, ctx), SELECT_JOB)

        edit_outputs = {**{platform: "false" for platform in PLATFORMS}, "contracts": "false",
                        "mode": "edit", "checks": "models", "draft": "false", "reference": "success"}
        edit_needs = {"_cancelled": False, "needs": {"changes": {"result": "success", "outputs": edit_outputs}}}
        for name, job in self.workflow["jobs"].items():
            if name in ("changes", "result"):
                continue
            with self.subTest(job=name):
                self.assertFalse(_gha_truthy(_eval_gha_expr(_strip_expr(job["if"]), edit_needs)))
        self.assertTrue(_gha_truthy(_eval_gha_expr(result_if, edit_needs)))

        self.assertNotEqual(
            _eval_gha_template(group_tmpl, title_edit_ctx),
            _eval_gha_template(group_tmpl, sync_ctx),
            "PR title/body edit must not cancel an active PR check run",
        )
        self.assertEqual(
            _eval_gha_template(group_tmpl, base_edit_ctx),
            _eval_gha_template(group_tmpl, sync_ctx),
            "PR base edit should supersede stale runs on the old base branch",
        )

        self.assertFalse(_gha_truthy(_eval_gha_expr(result_if, {
            "_cancelled": False,
            "needs": {"changes": {"result": "skipped", "outputs": {"draft": ""}}},
        })))
        self.assertTrue(_gha_truthy(_eval_gha_expr(result_if, {
            "_cancelled": False,
            "needs": {"changes": {"result": "failure", "outputs": {"draft": ""}}},
        })))
        self.assertFalse(_gha_truthy(_eval_gha_expr(result_if, {
            "_cancelled": False,
            "needs": {"changes": {"result": "success", "outputs": {"draft": "true"}}},
        })))
        self.assertTrue(_gha_truthy(_eval_gha_expr(result_if, {
            "_cancelled": False,
            "needs": {"changes": {"result": "success", "outputs": {"draft": "false"}}},
        })))

    def test_only_ready_internal_pull_request_selections_publish_their_tested_tree(self):
        jobs = self.workflow["jobs"]
        job = jobs[TESTED_TREE_JOB]
        self.assertEqual(job["runs-on"], "ubuntu-24.04")
        self.assertNotIn(TESTED_TREE_JOB, SELECTOR_RUNS_ON)
        self.assertEqual(_needs_set(job), {"changes"})
        self.assertNotIn("permissions", job)
        self.assertNotIn(TESTED_TREE_JOB, _needs_set(jobs["result"]))
        self.assertEqual(jobs["changes"]["outputs"]["tree"], "${{ steps.select.outputs.tree }}")
        self.assertEqual(jobs["changes"]["outputs"]["record"], "${{ steps.select.outputs.record }}")
        self.assertEqual([step.get("uses", "").split("@")[0] for step in job["steps"]], ["", "actions/upload-artifact"])
        write, upload = job["steps"]
        self.assertEqual(write["env"], {"RECORD": "${{ needs.changes.outputs.record }}"})
        self.assertIn('test -n "$RECORD"', write["run"])
        self.assertIn(f'"$RECORD" > build/ci/{TREE_RECORD_FILE}', write["run"])
        self.assertEqual(upload["with"], {"name": TESTED_TREE_ARTIFACT, "path": f"build/ci/{TREE_RECORD_FILE}",
                                          "if-no-files-found": "error", "retention-days": "7", "overwrite": "true"})
        for step in job["steps"]:
            self.assertNotIn("continue-on-error", step)

        condition = _strip_expr(job["if"])

        def context(event_name="pull_request", head="dancancer/RawLab", draft=False, mode="automatic", tree="1" * 40):
            pull = {"head": {"repo": None if head is None else {"full_name": head}}, "draft": draft}
            return {"github": {"repository": "dancancer/RawLab", "event_name": event_name,
                               "event": {"pull_request": pull} if event_name == "pull_request" else {}},
                    "needs": {"changes": {"result": "success", "outputs": {"mode": mode, "tree": tree}}}}

        self.assertTrue(_gha_truthy(_eval_gha_expr(condition, context())))
        for label, ctx in (("fork", context(head="contributor/RawLab")), ("deleted fork", context(head=None)),
                           ("draft", context(draft=True)), ("title/body edit", context(mode="edit")),
                           ("no record", context(tree="")), ("push", context(event_name="push")),
                           ("reused push", context(event_name="push", mode="reuse")),
                           ("manual", context(event_name="workflow_dispatch", mode="manual"))):
            with self.subTest(label):
                self.assertFalse(_gha_truthy(_eval_gha_expr(condition, ctx)))

    def test_a_reused_push_runs_contracts_and_the_ci_result_only(self):
        jobs = self.workflow["jobs"]
        outputs = {**{flag: "false" for flag in (*PLATFORMS, *SUB_CHECKS)}, "contracts": "true", "mode": "reuse",
                   "checks": "models", "draft": "false", "reference": "77", "tree": "1" * 40}
        needs = {"_cancelled": False, "needs": {"changes": {"result": "success", "outputs": outputs}}}
        for name, job in jobs.items():
            if name in ("changes", "result"):
                continue
            with self.subTest(job=name):
                self.assertEqual(_gha_truthy(_eval_gha_expr(_strip_expr(job["if"]), needs)), name == "contracts")
        self.assertTrue(_gha_truthy(_eval_gha_expr(_strip_expr(jobs["result"]["if"]), needs)))
        self.assertEqual(jobs["changes"]["outputs"]["reference"], "${{ steps.select.outputs.reference }}")
        verify = next(step for step in jobs["result"]["steps"] if "affected_platforms.py verify" in step.get("run", ""))
        self.assertNotIn("GITHUB_EVENT_NAME", verify.get("env", {}))
        select = next(step for step in jobs["changes"]["steps"] if step.get("id") == "select")
        self.assertEqual(select["env"]["GITHUB_TOKEN"], "${{ github.token }}")
        self.assertEqual(jobs["changes"]["permissions"], {"contents": "read", "actions": "read"})

    def test_pushes_that_change_exact_cache_key_inputs_never_reuse_a_tested_tree(self):
        import native_cache
        import affected_platforms

        required = {".github/workflows/ci.yml", "scripts/ci/affected_platforms.py", *native_cache.COMMON_INPUTS,
                    *(pattern for patterns in native_cache.PLATFORM_INPUTS.values() for pattern in patterns)}
        self.assertIs(native_cache.macos_matrix, affected_platforms.macos_matrix)
        exact = 0
        for job_name, job in self.workflow["jobs"].items():
            for step in job["steps"]:
                if not step.get("uses", "").startswith("actions/cache/restore@") or "restore-keys" in step["with"]:
                    continue
                exact += 1
                key = step["with"]["key"]
                with self.subTest(job=job_name, key=key):
                    if key == "${{ steps.native-key.outputs.key }}":
                        native = next(item for item in job["steps"] if item.get("id") == "native-key")
                        self.assertIn("native_cache.py key", native["run"])
                        continue
                    patterns = re.findall(r"'([^']+)'", " ".join(re.findall(r"hashFiles\(([^)]*)\)", key)))
                    self.assertTrue(patterns, f"exact cache key {key} has no file inputs the reuse guard can track")
                    required.update(patterns)
        self.assertGreater(exact, 0)
        self.assertEqual(sorted(required - set(CACHE_KEY_INPUTS)), [])

    def test_windows_ci_drops_legacy_self_hosted_and_batch_selection_builds_tests(self):
        mentions = len(re.findall(r"self-hosted", self.text))
        branches = sum(self.text.count(branch) for branch in SELF_HOSTED_BRANCHES)
        self.assertEqual(mentions, branches, "self-hosted outside a runner-environment branch")
        self.assertNotIn("RawLabCI", self.text)

        batch_job = self.workflow["jobs"]["windows-batch-selection"]
        build_steps = [
            step for step in batch_job["steps"]
            if "RawLabWindows/native" in step.get("run", "")
        ]
        self.assertEqual(len(build_steps), 1)
        script = build_steps[0]["run"]
        self.assertNotIn("-DBUILD_TESTING=OFF", script)
        self.assertIn("-DBUILD_TESTING=ON", script)
        self.assertIn("check_ctest_inventory.py", script)
        for target in (
            "sony2fuji",
            "windows_display_image_tests",
            "display_image_portable_tests",
            "edit_pixel_golden_tests",
            "hdr_portable_tests",
            "d3d11_shader_tests",
        ):
            self.assertIn(target, script)

        guard_steps = [
            step for step in batch_job["steps"]
            if "display_image_portable" in step.get("run", "") and "ctest --test-dir" in step.get("run", "")
        ]
        self.assertEqual(len(guard_steps), 1)
        guard_run = guard_steps[0]["run"]
        self.assertIn("windows_display_image|display_image_portable", guard_run)
        self.assertIn("build\\windows-batch-selection", guard_run)
        self.assertIn("--no-tests=error", guard_run)
        self.assertNotIn("if", guard_steps[0])
        self.assertLess(batch_job["steps"].index(build_steps[0]), batch_job["steps"].index(guard_steps[0]))

    def test_windows_test_runners_guard_against_zero_matches_and_source_reads(self):
        models_ps1 = WINDOWS_MODELS.read_text(encoding="utf-8")
        run_v08 = (ROOT / "RawLabWindows/tests/run-v08.ps1").read_text(encoding="utf-8")
        runner_checks = (ROOT / "RawLabWindows/tests/RunnerSelectionChecks.ps1").read_text(encoding="utf-8")

        for content in (models_ps1, run_v08):
            self.assertIn("RAWLAB_APPDATA_ROOT", content)
            self.assertIn("trx;LogFileName=", content)
            self.assertIn("Test-TrxExecution", content)

        self.assertIn("zero-tests", runner_checks)
        self.assertIn("missing-trx", runner_checks)

        match = re.search(r"\$names\s*=\s*@\(([^)]+)\)", run_v08)
        self.assertIsNotNone(match, "run-v08.ps1 must declare $names")
        declared_suites = set(re.findall(r"'([^']+)'", match.group(1))) - {"build"}

        dedicated_suites = {"default", "ai-denoise", "benchmark", "updates-sdk-offline"}
        tests_root = ROOT / "RawLabWindows/tests"
        discovered_suites = set()
        for cs_path in sorted(tests_root.rglob("*.cs")):
            text = cs_path.read_text(encoding="utf-8")
            discovered_suites.update(re.findall(r'\[Trait\("Suite",\s*"([^"]+)"\)\]', text))
            if cs_path.name not in {"StaticKeyChecks.cs", "LocalizationTests.cs"}:
                self.assertNotRegex(
                    text,
                    r'File\.ReadAll(?:Text|Lines)\([^\n]*(?:\.cs|\.xaml|RenderEngine\.cs|RenderedDngChecks\.cs)',
                    f"Source-text test assertion left in {cs_path.relative_to(ROOT)}",
                )

        self.assertEqual(discovered_suites - dedicated_suites, declared_suites)

        pwsh = os.environ.get("RAWLAB_TEST_PWSH") or shutil.which("pwsh")
        if pwsh:
            self._exercise_windows_runners_with_pwsh(pwsh)

    def _exercise_windows_runners_with_pwsh(self, pwsh):
        with tempfile.TemporaryDirectory(prefix="rawlab-win-runners-") as tmp:
            sandbox = Path(tmp)
            (sandbox / "scripts/ci").mkdir(parents=True)
            (sandbox / "RawLabWindows/tests").mkdir(parents=True)
            shutil.copy2(WINDOWS_MODELS, sandbox / "scripts/ci/windows-models.ps1")
            shutil.copy2(ROOT / "RawLabWindows/tests/run-v08.ps1", sandbox / "RawLabWindows/tests/run-v08.ps1")
            shutil.copy2(ROOT / "RawLabWindows/tests/CheckProcess.ps1", sandbox / "RawLabWindows/tests/CheckProcess.ps1")
            native = sandbox / "native"
            (native / "ExifTool").mkdir(parents=True)
            for rel in ("sony2fuji.dll", "raw.dll", "ExifTool/sentinel"):
                (native / rel).write_text("stub", encoding="utf-8")
            (sandbox / "fixture.arw").write_text("raw", encoding="utf-8")

            stub = sandbox / "dotnet-stub.py"
            stub.write_text(
                "#!/usr/bin/env python3\n"
                "import os, pathlib, sys\n"
                "args = sys.argv[1:]\n"
                "mode = os.environ.get('STUB_MODE', 'ok')\n"
                "if args and args[0] == 'msbuild':\n"
                "    out = pathlib.Path(os.environ['STUB_TARGET'])\n"
                "    out.mkdir(parents=True, exist_ok=True)\n"
                "    print(str(out) + os.sep)\n"
                "    sys.exit(0)\n"
                "if args and args[0] == 'test':\n"
                "    if not os.environ.get('RAWLAB_APPDATA_ROOT', '').strip():\n"
                "        sys.stderr.write('missing RAWLAB_APPDATA_ROOT\\n')\n"
                "        sys.exit(9)\n"
                "    if '--list-tests' in args:\n"
                "        print('The following Tests are available:')\n"
                "        if mode != 'zero-list':\n"
                "            print('    RawLab.Windows.Tests.AppPathsTests.DefaultProfileUsesTestIsolationRootAndRoutesStaticDefaults')\n"
                "        sys.exit(0)\n"
                "    trx = next((a.split('trx;LogFileName=', 1)[1] for a in args if a.startswith('trx;LogFileName=')), None)\n"
                "    if trx and mode != 'missing-trx':\n"
                "        path = pathlib.Path(trx)\n"
                "        path.parent.mkdir(parents=True, exist_ok=True)\n"
                "        count = '0' if mode == 'zero-exec' else '1'\n"
                "        path.write_text(f'<TestRun><ResultSummary outcome=\"Completed\"><Counters total=\"{count}\" executed=\"{count}\" passed=\"{count}\" failed=\"0\" /></ResultSummary></TestRun>', encoding='utf-8')\n"
                "sys.exit(0)\n",
                encoding="utf-8",
            )
            stub.chmod(stub.stat().st_mode | stat.S_IXUSR)

            base_env = {k: v for k, v in os.environ.items() if k != "RAWLAB_APPDATA_ROOT"}
            base_env["STUB_TARGET"] = str(sandbox / "target")

            ok_models = subprocess.run(
                [pwsh, "-NoProfile", "-File", str(sandbox / "scripts/ci/windows-models.ps1"), "-DotNet", str(stub)],
                env={**base_env, "STUB_MODE": "ok"},
                capture_output=True, text=True,
            )
            self.assertEqual(ok_models.returncode, 0, ok_models.stdout + ok_models.stderr)

            for bad_mode in ("zero-exec", "zero-list", "missing-trx"):
                bad_models = subprocess.run(
                    [pwsh, "-NoProfile", "-File", str(sandbox / "scripts/ci/windows-models.ps1"), "-DotNet", str(stub)],
                    env={**base_env, "STUB_MODE": bad_mode},
                    capture_output=True, text=True,
                )
                self.assertNotEqual(bad_models.returncode, 0, f"windows-models.ps1 passed on {bad_mode}")

            for bad_mode in ("zero-exec", "missing-trx"):
                bad_v08 = subprocess.run(
                    [pwsh, "-NoProfile", "-File", str(sandbox / "RawLabWindows/tests/run-v08.ps1"),
                     "-RawPath", str(sandbox / "fixture.arw"),
                     "-NativeArtifacts", str(native),
                     "-DotNet", str(stub),
                     "-Only", "about"],
                    env={**base_env, "STUB_MODE": bad_mode},
                    capture_output=True, text=True,
                )
                self.assertNotEqual(bad_v08.returncode, 0, f"run-v08.ps1 passed on {bad_mode}")

    def test_android_build_verifies_minified_release_apk_jni_and_alignment(self):
        steps = self.workflow["jobs"]["android"]["steps"]
        build_steps = [
            step for step in steps
            if _strip_expr(step.get("if", "")) == "needs.changes.outputs.build == 'true'"
            and "RAWLAB_CI_CACHE_HIT" in step.get("env", {})
        ]
        self.assertEqual(len(build_steps), 1)
        run = _non_comment_text(build_steps[0]["run"])
        self.assertIn("fetch-rum-sdk.sh", run)
        self.assertIn(":app:assembleRelease", run)
        self.assertIn("libproducer.so", run)
        self.assertIn("check-rum-jni-classes.py", run)
        self.assertIn("app-release-unsigned.apk", run)
        self.assertIn("zipalign", run)
        self.assertIn("check-native.sh", run)
        self.assertNotIn("--no-rum", run)
        self.assertNotIn("apksigner sign", run)
        self.assertNotIn("RAWLAB_RELEASE_KEYSTORE", run)

    def test_android_uses_split_gradle_cache_and_bounded_workers(self):
        steps = self.workflow["jobs"]["android"]["steps"]
        restores = [s for s in steps if s.get("id") == "gradle-cache"]
        self.assertEqual(len(restores), 1)
        restore = restores[0]
        self.assertTrue(restore["uses"].startswith("actions/cache/restore@"))
        self.assertEqual(restore.get("continue-on-error"), "true")
        self.assertIn("~/.gradle/caches", restore["with"]["path"])
        self.assertIn("~/.gradle/wrapper", restore["with"]["path"])

        saves = [
            s for s in steps
            if s.get("uses", "").startswith("actions/cache/save@")
            and s["with"].get("key") == restore["with"].get("key")
        ]
        self.assertEqual(len(saves), 1)
        save_if = _strip_expr(saves[0]["if"])
        self.assertIn("steps.gradle-cache.outcome == 'success'", save_if)
        self.assertIn("steps.gradle-cache.outputs.cache-hit != 'true'", save_if)

        models_step = [s for s in steps if "testDebugUnitTest" in s.get("run", "")]
        self.assertEqual(len(models_step), 1)
        self.assertIn("--max-workers=4", models_step[0]["run"])
        self.assertIn(":app:lintDebug", models_step[0]["run"])

        build_step = [s for s in steps if ":app:assembleRelease" in s.get("run", "")]
        self.assertEqual(len(build_step), 1)
        self.assertIn("--max-workers=2", build_step[0]["run"])

    def test_batch_selection_reuses_windows_native_cargo_and_pip_caches(self):
        steps = self.workflow["jobs"]["windows-batch-selection"]["steps"]
        restores = [s for s in steps if s.get("uses", "").startswith("actions/cache/restore@")]
        saves = [s for s in steps if s.get("uses", "").startswith("actions/cache/save@")]

        key_steps = [s for s in steps if s.get("id") == "native-key"]
        self.assertEqual(len(key_steps), 1)
        self.assertIn("native_cache.py key --platform windows --arch x86_64", key_steps[0]["run"])

        by_id = {s.get("id"): s for s in restores}
        for required_id in ("native-cache", "cargo-cache", "x3f-rust-cache", "pip-cache", "assets-cache", "dep-archives-cache"):
            self.assertIn(required_id, by_id, f"Missing restore step {required_id} in windows-batch-selection")
            restore = by_id[required_id]
            self.assertEqual(_strip_expr(restore.get("if", "")), "runner.environment == 'github-hosted'")
            self.assertEqual(restore.get("continue-on-error"), "true")
            matching_saves = [s for s in saves if s["with"].get("key") == restore["with"].get("key")]
            self.assertEqual(len(matching_saves), 1, f"Expected single save step for {required_id}")
            save_if = _strip_expr(matching_saves[0]["if"])
            self.assertIn("success()", save_if)
            self.assertIn("runner.environment == 'github-hosted'", save_if)
            self.assertIn(f"steps.{required_id}.outcome == 'success'", save_if)
            self.assertIn(f"steps.{required_id}.outputs.cache-hit != 'true'", save_if)

        self.assertEqual(_norm(by_id["native-cache"]["with"].get("lookup-only")), "${{ needs.changes.outputs.cold == 'true' }}")
        self.assertNotIn("restore-keys", by_id["native-cache"]["with"])
        self.assertNotIn("restore-keys", by_id["x3f-rust-cache"]["with"])

        local_restores = {s.get("id"): s for s in steps if s.get("id") in ("native-local", "x3f-rust-local")}
        self.assertEqual(set(local_restores), {"native-local", "x3f-rust-local"})
        local_saves = [s for s in steps if "local_windows_cache.py save" in s.get("run", "")]
        self.assertEqual(len(local_saves), 2)
        for local_id, restore_step in local_restores.items():
            self.assertEqual(_strip_expr(restore_step.get("if", "")), "runner.environment == 'self-hosted'")
            self.assertIn("local_windows_cache.py restore", restore_step["run"])
            self.assertNotIn("continue-on-error", restore_step)
        for save_step, step_id in zip(local_saves, ("native-local", "x3f-rust-local")):
            save_if = _strip_expr(save_step.get("if", ""))
            ctx = {
                "_success": True,
                "runner": {"environment": "self-hosted"},
                "github": {"repository": "dancancer/RawLab", "event_name": "push", "event": {}},
                "steps": {step_id: {"outcome": "success", "outputs": {"cache-hit": "false"}}},
            }
            self.assertTrue(_gha_truthy(_eval_gha_expr(save_if, ctx)))
            self.assertFalse(_gha_truthy(_eval_gha_expr(save_if, {**ctx, "runner": {"environment": "github-hosted"}})))
            self.assertFalse(_gha_truthy(_eval_gha_expr(save_if, {**ctx, "_success": False})))
            self.assertFalse(_gha_truthy(_eval_gha_expr(save_if, {
                **ctx,
                "steps": {step_id: {"outcome": "success", "outputs": {"cache-hit": "true"}}},
            })))
            self.assertFalse(_gha_truthy(_eval_gha_expr(save_if, {
                **ctx,
                "steps": {step_id: {"outcome": "failure", "outputs": {"cache-hit": "false"}}},
            })))

        builds = [s for s in steps if "RawLabWindows/native" in s.get("run", "")]
        self.assertEqual(len(builds), 1)
        build = builds[0]
        cache_hit_expr = _norm(build.get("env", {}).get("RAWLAB_CI_CACHE_HIT", ""))
        self.assertIn("needs.changes.outputs.cold != 'true'", cache_hit_expr)
        self.assertIn("steps.native-cache.outputs.cache-hit == 'true'", cache_hit_expr)
        self.assertIn("steps.native-local.outputs.cache-hit == 'true'", cache_hit_expr)
        self.assertIn("'--parallel', $env:JOBS", build["run"])
        for restore in (*restores, *local_restores.values()):
            self.assertLess(steps.index(restore), steps.index(build))
        for save in (*saves, *local_saves):
            self.assertLess(steps.index(build), steps.index(save))

        self.assertNotIn("rust-docs", build["run"])
        self.assertIn("-DRAWLAB_COLLECT_X3F_LICENSES=OFF", build["run"])
        self.assertIn("'inventory'", build["run"])

        job_env = self.workflow["jobs"]["windows-batch-selection"].get("env", {})
        self.assertNotIn("PIP_CACHE_DIR", job_env)
        self.assertNotIn("JOBS", job_env)
        self.assertNotIn("CMAKE_BUILD_PARALLEL_LEVEL", job_env)
        self.assertNotIn("CL_MPCount", job_env)
        pip_restore_path = by_id["pip-cache"]["with"]["path"]
        self.assertEqual(pip_restore_path, "${{ runner.temp }}/rawlab-ci/cache/pip")
        win_env_step = next(s for s in steps if s.get("id") == "windows-env")
        dep_key_steps = [s for s in steps if s.get("id") == "dep-archives-key"]
        self.assertEqual(len(dep_key_steps), 1)
        self.assertIn('"PIP_CACHE_DIR=$ciRoot\\cache\\pip"', win_env_step["run"])
        self.assertLess(steps.index(win_env_step), steps.index(dep_key_steps[0]))
        self.assertLess(steps.index(dep_key_steps[0]), steps.index(build))

        win_steps = self.workflow["jobs"]["windows"]["steps"]
        win_rust = [s for s in win_steps if "rustup" in s.get("run", "")]
        self.assertEqual(len(win_rust), 1)
        self.assertIn("--component rust-docs", win_rust[0]["run"])
        win_build = [s for s in win_steps if "RawLabWindows/build.ps1" in s.get("run", "")]
        self.assertEqual(len(win_build), 1)
        self.assertNotIn("RAWLAB_COLLECT_X3F_LICENSES=OFF", win_build[0]["run"])

    def test_windows_native_ctest_runs_in_parallel_without_sccache(self):
        steps = self.workflow["jobs"]["windows"]["steps"]
        win_build = [s for s in steps if "RawLabWindows/build.ps1" in s.get("run", "")]
        self.assertEqual(len(win_build), 1)
        invocations = _ctest_invocations(win_build[0]["run"])
        self.assertEqual(len(invocations), 1)
        self.assertIn("--parallel", invocations[0])
        self.assertIn("$env:JOBS", invocations[0])
        self.assertNotIn("sccache", self.text)

    def test_apple_jobs_wire_swiftpm_caches(self):
        hosted = {"runner": {"environment": "github-hosted"}, "matrix": macos_matrix("models")[0],
                  "github": {"workspace": "/hosted/work/RawLab/RawLab"}}
        slot1, slot2 = "/Volumes/RawLabCI/work/slot1/RawLab/RawLab", "/Volumes/RawLabCI/work/slot2/RawLab/RawLab"
        local = {"runner": {"environment": "self-hosted"}, "github": {"workspace": slot1},
                 "matrix": {**macos_matrix("models")[0], "runner": "rawlab-apple-1", "jobs": "6"}}
        other_slot = {**local, "github": {"workspace": slot2}}
        for job_name, hosted_prefix, local_prefix in (
            ("macos", "rawlab-swiftpm-v1-macos-macos-26-arm64-", f"rawlab-swiftpm-v1-macos-local-{slot1}-arm64-"),
            ("ios", "rawlab-swiftpm-v1-ios-xcode27-", f"rawlab-swiftpm-v1-ios-local-{slot1}-xcode27-"),
        ):
            with self.subTest(job=job_name):
                steps = self.workflow["jobs"][job_name]["steps"]
                restores = [s for s in steps if s.get("id") == "swiftpm-cache"]
                self.assertEqual(len(restores), 1)
                restore = restores[0]
                prefix = restore["with"]["restore-keys"].strip()
                self.assertTrue(restore["with"]["key"].startswith(prefix))
                self.assertEqual(_eval_gha_template(prefix, hosted), hosted_prefix)
                self.assertEqual(_eval_gha_template(prefix, local), local_prefix)
                self.assertFalse(local_prefix.startswith(hosted_prefix) or hosted_prefix.startswith(local_prefix))
                other_prefix = _eval_gha_template(prefix, other_slot)
                self.assertFalse(other_prefix.startswith(local_prefix) or local_prefix.startswith(other_prefix))
                saves = [s for s in steps if str(s.get("uses", "")).startswith("actions/cache/save@")
                         and "rawlab-swiftpm-" in str(s["with"]["key"])]
                self.assertEqual([s["with"]["key"] for s in saves], [restore["with"]["key"]])
                self.assertEqual(saves[0]["with"]["path"], restore["with"]["path"])
                self.assertEqual(restore["with"]["path"], ".cache/ci/swiftpm")
                local_steps = [s for s in steps if s.get("id") == "swiftpm-local"]
                self.assertEqual(len(local_steps), 1)
                local_step = local_steps[0]
                self.assertEqual(local_step["env"], {"SWIFTPM_KEY": restore["with"]["key"]})
                self.assertEqual(local_step["run"], 'bash scripts/ci/local-swiftpm-cache.sh "$SWIFTPM_KEY"')
                self.assertNotIn("continue-on-error", local_step)
                condition = _strip_expr(restore["if"])
                self.assertTrue(condition.startswith("runner.environment == 'github-hosted' && ("), condition)
                self.assertEqual(_strip_expr(local_step["if"]), condition.replace("github-hosted", "self-hosted", 1))
                self.assertTrue(_strip_expr(saves[0]["if"]).startswith("success() && runner.environment == 'github-hosted' && "))
                users = [s for s in steps if "RAWLAB_CI_SWIFTPM_CACHE" in s.get("env", {})]
                model_steps = [s for s in steps if "apple-models.sh" in s.get("run", "")]
                self.assertEqual(len(model_steps), 1)
                self.assertIn(model_steps[0], users)
                for step in users:
                    value = step["env"]["RAWLAB_CI_SWIFTPM_CACHE"]
                    self.assertEqual(value, "${{ steps.swiftpm-local.outputs.path || '.cache/ci/swiftpm' }}")
                    self.assertLess(steps.index(local_step), steps.index(step))
                    self.assertEqual(_eval_gha_template(value, {"steps": {"swiftpm-local": {"outputs": {}}}}),
                                     restore["with"]["path"])
                    self.assertEqual(_eval_gha_template(value, {"steps": {"swiftpm-local": {"outputs": {
                        "path": "/Volumes/RawLabCI/cache/slot1/swiftpm/k"}}}}), "/Volumes/RawLabCI/cache/slot1/swiftpm/k")
                    self.assertNotIn(".cache/ci/swiftpm", step.get("run", ""))
                self.assertLess(steps.index(local_step), steps.index(restore))
                self.assertLess(steps.index(restore), steps.index(model_steps[0]))

    def test_ios_look_import_reuses_the_swiftpm_directory_the_models_step_prebuilt(self):
        steps = self.workflow["jobs"]["ios"]["steps"]
        models = next(s for s in steps if "apple-models.sh" in s.get("run", ""))
        build = next(s for s in steps if "build-framework.sh" in s.get("run", ""))
        self.assertLess(steps.index(models), steps.index(build))
        self.assertEqual(build["env"]["RAWLAB_CI_SWIFTPM_CACHE"], models["env"]["RAWLAB_CI_SWIFTPM_CACHE"])
        self.assertIn('export RAWLAB_SWIFTPM_CACHE="$_ci_swiftpm_cache/deps"', APPLE_MODELS.read_text(encoding="utf-8"))
        run_lines = [line.strip() for line in build["run"].splitlines()]
        index = next(i for i, line in enumerate(run_lines) if "look-import.sh" in line)
        look_import = run_lines[index - 2:index + 1]
        self.assertEqual(look_import,
                         ['swiftpm_cache="$RAWLAB_CI_SWIFTPM_CACHE"',
                          '[[ "$swiftpm_cache" == /* ]] || swiftpm_cache="$PWD/$swiftpm_cache"',
                          'env RAWLAB_SWIFTPM_CACHE="$swiftpm_cache/deps" bash RawLab/tests/editing/look-import.sh'])
        self.assertIn('rawlabnative_flags link "$OUT/swiftpm" iphonesimulator 0 all',
                      (ROOT / "RawLab/tests/editing/look-import.sh").read_text(encoding="utf-8"))
        swift_stub = textwrap.dedent("""\
            #!/bin/bash
            previous="" scratch=""
            for arg in "$@"; do
                if [ "$previous" = --scratch-path ]; then scratch="$arg"; fi
                previous="$arg"
            done
            if [ "${@: -1}" = --show-bin-path ]; then
                mkdir -p "$scratch/bin"
                for t in RawLabKit RawLabNativeTypes RawLabNative; do
                    touch "$scratch/bin/$t.swiftmodule" "$scratch/bin/lib$t.a"
                done
                echo "$scratch/bin"
            else
                echo "$scratch" >> "$CALLS"
            fi
            """)
        script = textwrap.dedent("""\
            source "$ROOT/scripts/ci/swiftpm-rawlabkit.sh"
            (
                _ci_swiftpm_cache="$RAWLAB_CI_SWIFTPM_CACHE"
                [[ "$_ci_swiftpm_cache" == /* ]] || _ci_swiftpm_cache="$PWD/$_ci_swiftpm_cache"
                export RAWLAB_SWIFTPM_CACHE="$_ci_swiftpm_cache/deps"
                rawlabkit_flags link "$RAWLAB_SWIFTPM_CACHE" iphonesimulator 0
            )
            OUT="$PWD/look-import-tmp"
            look_import() { rawlabnative_flags link "$OUT/swiftpm" iphonesimulator 0 all; }
            """) + "\n".join(look_import[:2]) + "\n" + look_import[2].replace("env ", "export ", 1).replace(
                " bash RawLab/tests/editing/look-import.sh", "; look_import") + "\n"
        self.assertIn('[[ "$_ci_swiftpm_cache" != /* ]]', APPLE_MODELS.read_text(encoding="utf-8"))
        for runner, outputs in (("hosted", {}), ("local", {"path": "slot-cache/swiftpm/key"})):
            with self.subTest(runner=runner), tempfile.TemporaryDirectory() as directory:
                folder = _eval_gha_template(build["env"]["RAWLAB_CI_SWIFTPM_CACHE"],
                                            {"steps": {"swiftpm-local": {"outputs": {
                                                key: str(Path(directory, value)) for key, value in outputs.items()}}}})
                expected = Path(directory, ".cache/ci/swiftpm/deps" if runner == "hosted" else "slot-cache/swiftpm/key/deps")
                calls, stubs = Path(directory, "calls"), Path(directory, "stubs")
                stubs.mkdir()
                Path(stubs, "swift").write_text(swift_stub, encoding="utf-8")
                Path(stubs, "swift").chmod(0o755)
                subprocess.run(["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", script], cwd=directory,
                               check=True, capture_output=True, text=True,
                               env={**{name: value for name, value in os.environ.items()
                                       if not name.startswith(("GITHUB_", "RUNNER_"))},
                                    "PATH": f"{stubs}{os.pathsep}{os.environ['PATH']}",
                                    "ROOT": str(ROOT), "CALLS": str(calls), "SIM_SDK": "/sdk/iPhoneSimulator.sdk",
                                    "RAWLAB_ARCH": "arm64", "RAWLAB_CI_SWIFTPM_CACHE": folder})
                scratches = set(calls.read_text().split())
                self.assertEqual(len(scratches), 1, scratches)
                self.assertTrue(os.path.realpath(scratches.pop()).startswith(os.path.realpath(expected)))

    def test_apple_swiftpm_cache_is_never_saved_when_unpopulated(self):
        base_github = {
            "repository": "dancancer/RawLab",
            "event_name": "workflow_dispatch",
            "event": {},
        }
        for checks in ("models", "build", "native", "full"):
            changes_outputs = {
                "checks": checks,
                "models": "true" if checks in ("models", "full") else "false",
                "build": "true" if checks in ("build", "native", "full") else "false",
                "native": "true" if checks in ("native", "full") else "false",
            }
            for row in macos_matrix(checks):
                with self.subTest(job="macos", checks=checks, arch=row["arch"], suite=row["suite"]):
                    steps = self.workflow["jobs"]["macos"]["steps"]
                    restore = next(s for s in steps if s.get("id") == "swiftpm-cache")
                    save = next(
                        s for s in steps
                        if s.get("uses", "").startswith("actions/cache/save@")
                        and s["with"].get("key") == restore["with"].get("key")
                    )
                    ctx = {
                        "_success": True,
                        "github": base_github,
                        "needs": {"changes": {"outputs": changes_outputs}},
                        "matrix": row,
                        "runner": {"environment": "github-hosted"},
                    }
                    restore_runs = _gha_truthy(_eval_gha_expr(_strip_expr(restore["if"]), ctx))
                    expected = (checks == "models" and row["arch"] == "arm64") or (
                        checks in ("native", "full") and row["suite"] in ("all", "core", "intel")
                    )
                    self.assertEqual(restore_runs, expected)
                    self.assert_local_runners_skip_the_swiftpm_cache_service(steps, restore, save, ctx, expected)

                    save_expr = _strip_expr(save["if"])
                    sim_ctx = {
                        **ctx,
                        "steps": {"swiftpm-cache": {"outcome": "success" if restore_runs else "skipped", "outputs": {"cache-hit": "false"}}},
                    }
                    standalone_ctx = {
                        **ctx,
                        "steps": {"swiftpm-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}}},
                    }
                    self.assertEqual(_gha_truthy(_eval_gha_expr(save_expr, sim_ctx)), expected)
                    self.assertEqual(_gha_truthy(_eval_gha_expr(save_expr, standalone_ctx)), expected)
                    if checks == "build" or row["suite"] in ("build", "agent", "render"):
                        self.assertFalse(_gha_truthy(_eval_gha_expr(save_expr, sim_ctx)))
                        self.assertFalse(_gha_truthy(_eval_gha_expr(save_expr, standalone_ctx)))

            with self.subTest(job="ios", checks=checks):
                steps = self.workflow["jobs"]["ios"]["steps"]
                restore = next(s for s in steps if s.get("id") == "swiftpm-cache")
                save = next(
                    s for s in steps
                    if s.get("uses", "").startswith("actions/cache/save@")
                    and s["with"].get("key") == restore["with"].get("key")
                )
                ctx = {
                    "_success": True,
                    "github": base_github,
                    "needs": {"changes": {"outputs": changes_outputs}},
                    "runner": {"environment": "github-hosted"},
                }
                restore_runs = _gha_truthy(_eval_gha_expr(_strip_expr(restore["if"]), ctx))
                expected = checks in ("models", "full")
                self.assertEqual(restore_runs, expected)
                self.assert_local_runners_skip_the_swiftpm_cache_service(steps, restore, save, ctx, expected)

                save_expr = _strip_expr(save["if"])
                sim_ctx = {
                    **ctx,
                    "steps": {"swiftpm-cache": {"outcome": "success" if restore_runs else "skipped", "outputs": {"cache-hit": "false"}}},
                }
                standalone_ctx = {
                    **ctx,
                    "steps": {"swiftpm-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}}},
                }
                self.assertEqual(_gha_truthy(_eval_gha_expr(save_expr, sim_ctx)), expected)
                self.assertEqual(_gha_truthy(_eval_gha_expr(save_expr, standalone_ctx)), expected)
                if checks in ("build", "native"):
                    self.assertFalse(_gha_truthy(_eval_gha_expr(save_expr, sim_ctx)))
                    self.assertFalse(_gha_truthy(_eval_gha_expr(save_expr, standalone_ctx)))

        mac_build = next(
            s for s in self.workflow["jobs"]["macos"]["steps"]
            if "RawLabMac/build.sh" in s.get("run", "")
        )
        run_lines = mac_build["run"].splitlines()
        core_idx = next(i for i, line in enumerate(run_lines) if "if in_suite core; then" in line)
        mkdir_idx = next(i for i, line in enumerate(run_lines) if 'mkdir -p "$swiftpm_cache/deps"' in line)
        self.assertGreater(mkdir_idx, core_idx)

    def assert_local_runners_skip_the_swiftpm_cache_service(self, steps, restore, save, hosted, expected):
        """Go-live: on a local runner the SwiftPM restore and save never run, whatever the restore's
        outcome; the slot-cache step runs exactly where a hosted runner restores."""
        local_step = next(s for s in steps if s.get("id") == "swiftpm-local")
        local = {**hosted, "runner": {"environment": "self-hosted"}}
        self.assertEqual(_gha_truthy(_eval_gha_expr(_strip_expr(local_step["if"]), local)), expected)
        self.assertFalse(_gha_truthy(_eval_gha_expr(_strip_expr(local_step["if"]), hosted)))
        self.assertFalse(_gha_truthy(_eval_gha_expr(_strip_expr(restore["if"]), local)))
        for outcome in ("success", "skipped"):
            ctx = {**local, "steps": {"swiftpm-cache": {"outcome": outcome, "outputs": {"cache-hit": "false"}}}}
            self.assertFalse(_gha_truthy(_eval_gha_expr(_strip_expr(save["if"]), ctx)))

    @unittest.skipUnless(shutil.which("bash") and os.name != "nt", "POSIX bash")
    def test_local_swiftpm_folders_live_in_the_slot_cache_one_per_key(self):
        script = ROOT / "scripts/ci/local-swiftpm-cache.sh"
        key = "rawlab-swiftpm-v1-macos-local-/Volumes/RawLabCI/work/slot1/RawLab/RawLab-arm64-0123abcd"

        def run(directory, cache, run_key=key):
            output = Path(directory, "github-output")
            output.write_text("")
            env = {"PATH": "/usr/bin:/bin", "GITHUB_OUTPUT": str(output)}
            if cache is not None:
                env["RAWLAB_LOCAL_CACHE"] = cache
            result = subprocess.run(["bash", str(script), run_key], capture_output=True, text=True, env=env, timeout=30)
            return result, output.read_text()

        with tempfile.TemporaryDirectory() as directory:
            cache = Path(directory, "cache", "slot1")
            cache.mkdir(parents=True)
            result, output = run(directory, str(cache))
            self.assertEqual(result.returncode, 0, result.stderr)
            folder = cache / "swiftpm" / key.replace("/", "_")
            self.assertEqual(output, f"path={folder}\n")
            self.assertTrue(folder.is_dir())
            (folder / "deps").mkdir()
            self.assertEqual(run(directory, str(cache))[1], f"path={folder}\n")
            self.assertTrue((folder / "deps").is_dir())
            siblings = []
            for age, name in ((300, "rawlab-swiftpm-v1-macos-local-old"), (200, "rawlab-swiftpm-v1-macos-local-older"),
                              (100, "rawlab-swiftpm-v1-macos-local-previous")):
                sibling = cache / "swiftpm" / name
                (sibling / "deps").mkdir(parents=True)
                os.utime(sibling, (time.time() - age * 1000, time.time() - age))
                siblings.append(sibling)
            new_key = key.replace("0123abcd", "4567ef01")
            result, output = run(directory, str(cache), new_key)
            self.assertEqual(result.returncode, 0, result.stderr)
            new_folder = cache / "swiftpm" / new_key.replace("/", "_")
            self.assertEqual(output, f"path={new_folder}\n")
            self.assertEqual(sorted(path.name for path in (cache / "swiftpm").iterdir()),
                             sorted([new_folder.name, folder.name]))
            for case, value in (("unset", None), ("relative", "cache/slot1"), ("missing", str(Path(directory, "none")))):
                with self.subTest(case=case):
                    result, output = run(directory, value)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("::error::", result.stderr)
                    self.assertIn("RAWLAB_LOCAL_CACHE", result.stderr)
                    self.assertEqual(output, "")
            self.assertFalse(Path(directory, "none").exists())

    def test_workflows_pass_actionlint(self):
        pinned = re.search(r"actionlint/releases/download/v([0-9.]+)/", self.text).group(1)
        binary = os.environ.get("RAWLAB_ACTIONLINT") or shutil.which("actionlint")
        if not binary:
            if os.environ.get("CI"):
                self.fail("CI must provide actionlint through RAWLAB_ACTIONLINT")
            self.skipTest(f"actionlint {pinned} is not installed (brew install actionlint)")
        version = subprocess.run([binary, "-version"], capture_output=True, text=True).stdout.splitlines()[0].strip()
        if os.environ.get("CI"):
            self.assertEqual(version, pinned, "CI must lint with the pinned actionlint")
        result = subprocess.run([binary, "-no-color"], cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, f"actionlint {version}:\n{result.stdout}{result.stderr}")

    def test_mac_suite_selection_runs_each_suite_once_per_architecture(self):
        mac_build = next(s for s in self.workflow["jobs"]["macos"]["steps"] if "RawLabMac/build.sh" in s.get("run", ""))
        match = re.search(r"^ *in_suite\(\) \{(?:[^\n]*\}$|\n.*?^ *\}$)", mac_build["run"], re.S | re.M)
        self.assertIsNotNone(match, "in_suite() must stay a standalone shell function")
        groups = ("core", "agent", "render", "model")
        for checks in ("native", "full"):
            for arch in ("arm64", "x86_64"):
                ran = []
                for row in (r for r in macos_matrix(checks) if r["arch"] == arch):
                    script = match.group(0) + "\nfor g in " + " ".join(groups) + "; do in_suite $g && echo $g; done; true\n"
                    result = subprocess.run(["bash", "-c", script], capture_output=True, text=True, check=True,
                                            env={**os.environ, "RAWLAB_CI_NATIVE": "true", "RAWLAB_MAC_SUITE": row["suite"]})
                    ran += result.stdout.split()
                with self.subTest(checks=checks, arch=arch):
                    expected = list(groups) if arch == "arm64" else ["core", "agent", "render"]
                    self.assertEqual(sorted(ran), sorted(expected), "each suite group runs exactly once")
        result = subprocess.run(["bash", "-c", match.group(0) + "\nin_suite core"], capture_output=True, text=True,
                                env={**os.environ, "RAWLAB_CI_NATIVE": "false", "RAWLAB_MAC_SUITE": "intel"})
        self.assertNotEqual(result.returncode, 0, "build-only runs must not enter native suites")
        self.assertEqual(len([r for r in macos_matrix("full") if r["arch"] == "x86_64"]), 1,
                         "the cold full gate must build x86_64 once")

    def test_native_and_full_gates_run_ctest_exactly_once_per_architecture(self):
        for checks in ("native", "full"):
            for arch in ("arm64", "x86_64"):
                with self.subTest(checks=checks, arch=arch):
                    runs = [call for row in macos_matrix(checks) if row["arch"] == arch
                            for call in self._run_mac_build(row["suite"], "true", arch, checks=checks)
                            if call.startswith("ctest ")]
                    self.assertEqual(len(runs), 1, runs)

    def _models_ctx(self, row, event_name="pull_request", environment="github-hosted"):
        outputs = {"checks": "models", "models": "true", "build": "false", "native": "false", "cold": "false"}
        github = {"repository": "dancancer/RawLab", "event_name": event_name,
                  "event": {"pull_request": {"head": {"repo": {"full_name": "dancancer/RawLab"}}}}}
        return {"_success": True, "github": github, "needs": {"changes": {"outputs": outputs}}, "matrix": row,
                "runner": {"environment": environment}}

    def _runs(self, step, ctx):
        return "if" not in step or _gha_truthy(_eval_gha_expr(_strip_expr(step["if"]), ctx))

    @staticmethod
    def _is_native_step(step):
        return (step.get("id") in ("native-key", "native-cache", "cargo-cache", "source-archives-cache")
                or "RAWLAB_CI_CACHE_HIT" in step.get("env", {})
                or any(marker in step.get("run", "") for marker in NATIVE_BUILD_MARKERS)
                or step.get("name") in ("Prepare X3F Rust renderer toolchain", "Install offline GLES shader validator"))

    def test_models_runs_build_natively_only_in_the_core_ctest_row(self):
        self.assertEqual(self.workflow["jobs"]["changes"]["outputs"]["core_ctest"], "${{ steps.select.outputs.core_ctest }}")
        # The Linux job has no fast model suite, so its core gate is the selection: the job's `if` reads what the
        # selector chose for the diff.
        def selected(paths):
            return {platform: "true" if platform in affected(paths) else "false" for platform in PLATFORMS}
        for name in PLATFORMS:
            rows = macos_matrix("models") if name == "macos" else [{}]
            for row in rows:
                for step in self.workflow["jobs"][name]["steps"]:
                    if self._is_native_step(step):
                        with self.subTest(job=name, row=row.get("suite"), step=step.get("name")):
                            runs = self._runs(step, self._models_ctx(row))
                            if name == "linux":
                                ctx = self._models_ctx(row)
                                ctx["needs"]["changes"]["outputs"].update(selected(["scripts/ci/test_workflow.py"]))
                                runs = runs and self._runs(self.workflow["jobs"][name], ctx)
                            self.assertFalse(runs, "a models run without core changes must not build natively")
        linux = self.workflow["jobs"]["linux"]
        core = self._models_ctx({})
        core["needs"]["changes"]["outputs"].update(selected(["lutools/src/pipeline/sdr/pipeline.cpp"]))
        self.assertTrue(self._runs(linux, core))
        native = [step for step in linux["steps"] if self._is_native_step(step)]
        self.assertGreaterEqual(len(native), 3)
        for step in native:
            with self.subTest(linux_core_change=step.get("name")):
                self.assertTrue(self._runs(step, core))
        steps = self.workflow["jobs"]["macos"]["steps"]
        arm, ctest = macos_matrix("models", core_ctest=True)
        native = [step for step in steps if self._is_native_step(step)]
        self.assertGreaterEqual(len(native), 7)
        for step in native:
            with self.subTest(step=step.get("name")):
                self.assertTrue(self._runs(step, self._models_ctx(ctest)))
                self.assertFalse(self._runs(step, self._models_ctx(arm)))
        models = next(step for step in steps if "apple-models.sh" in step.get("run", ""))
        swiftpm = next(step for step in steps if step.get("id") == "swiftpm-cache")
        for step in (models, swiftpm):
            self.assertTrue(self._runs(step, self._models_ctx(arm)))
            self.assertFalse(self._runs(step, self._models_ctx(ctest)), "the ctest row runs no models and no SwiftPM")
        local = next(step for step in steps if step.get("id") == "swiftpm-local")
        for step in (models, local):
            self.assertTrue(self._runs(step, self._models_ctx(arm, environment="self-hosted")))
            self.assertFalse(self._runs(step, self._models_ctx(ctest, environment="self-hosted")))
        save = next(step for step in steps if step.get("uses", "").startswith("actions/cache/save@")
                    and step["with"]["key"] == "${{ steps.native-key.outputs.key }}")
        for event_name in ("push", "pull_request"):
            ctx = {**self._models_ctx(ctest, event_name),
                   "steps": {"native-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}}}}
            self.assertTrue(self._runs(save, ctx), "a successful ctest row saves the shared arm64 dependency cache")
        self.assertEqual({k: v for k, v in ctest.items() if k != "suite"},
                         {k: v for k, v in macos_matrix("full")[0].items() if k != "suite"},
                         "the ctest row must share the arm64 native dependency key")

    def _run_mac_build(self, suite, native, arch="arm64", checks="", environment="github-hosted", files=None):
        step = next(s for s in self.workflow["jobs"]["macos"]["steps"] if "RawLabMac/build.sh" in s.get("run", ""))
        stubs = "".join(f'{name}() {{ printf "%s\\n" "{name} $*" >> "$CALLS"; }}\n'
                        for name in ("git", "sw_vers", "xcodebuild", "sysctl", "python", "bash", "env", "swift", "ctest",
                                     "vm_stat"))
        stubs += 'xcode-select() { echo /dev; }\nxcrun() { echo /sdk; }\n'
        with tempfile.TemporaryDirectory() as directory:
            calls = Path(directory, "calls")
            subprocess.run(["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", stubs + step["run"]], cwd=directory,
                           check=True, capture_output=True, text=True,
                           env={**os.environ, "CALLS": str(calls), "RAWLAB_MAC_SUITE": suite,
                                "RAWLAB_CI_NATIVE": native, "RAWLAB_ARCH": arch, "RAWLAB_CI_CHECKS": checks,
                                "CI_RUNNER_ENVIRONMENT": environment})
            if files is not None:
                files.update(path.relative_to(directory).as_posix() for path in Path(directory).rglob("*"))
            return calls.read_text().splitlines()

    @unittest.skipUnless(shutil.which("bash") and os.name != "nt", "POSIX bash")
    def test_local_mac_builds_log_host_memory_and_hosted_builds_do_not(self):
        step = next(s for s in self.workflow["jobs"]["macos"]["steps"] if "RawLabMac/build.sh" in s.get("run", ""))
        self.assertEqual(step["env"]["CI_RUNNER_ENVIRONMENT"], "${{ runner.environment }}")
        for environment in ("self-hosted", "github-hosted"):
            for suite, native in (("all", "true"), ("ctest", "false")):
                with self.subTest(environment=environment, suite=suite):
                    files = set()
                    calls = self._run_mac_build(suite, native, checks="full", environment=environment, files=files)
                    self.assertIn("python scripts/ci/native_cache.py inventory --platform macos --arch arm64", calls,
                                  "the step still runs to its end")
                    if environment == "github-hosted":
                        self.assertEqual([c for c in calls if c.startswith("vm_stat")], [])
                        self.assertNotIn("build/ci/macos-vmstat.log", files)
        block = re.search(r'\n( *if \[\[ "\$CI_RUNNER_ENVIRONMENT" == self-hosted \]\]; then\n(?:.*\n)*? *vm_stat 20 .*\n(?:.*\n)*? *fi\n)',
                          step["run"]).group(1)
        self.assertLess(step["run"].index(block), step["run"].index("git rev-parse HEAD"), "sampling starts before the build")
        with tempfile.TemporaryDirectory() as directory:
            bin_dir = Path(directory, "bin")
            bin_dir.mkdir()
            (bin_dir / "vm_stat").write_text('#!/bin/sh\necho "sample every $1 s"\n')
            (bin_dir / "vm_stat").chmod(0o755)
            script = 'mkdir -p build/ci\n' + textwrap.dedent(block) + 'wait "$memory_log"\ntrap -p EXIT\n'
            for environment, log in (("self-hosted", "sample every 20 s\n"), ("github-hosted", None)):
                with self.subTest(block=environment):
                    result = subprocess.run(["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", script], cwd=directory,
                                            env={"PATH": f"{bin_dir}:/usr/bin:/bin", "CI_RUNNER_ENVIRONMENT": environment},
                                            capture_output=True, text=True, timeout=30)
                    path = Path(directory, "build/ci/macos-vmstat.log")
                    if log is None:
                        self.assertFalse(path.exists())
                        continue
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(path.read_text(), log)
                    self.assertIn("""trap -- 'kill "$memory_log" 2>/dev/null || true' EXIT""", result.stdout)
                    path.unlink()

    def test_offline_gles_shader_validator_runs_only_on_arm64(self):
        steps = self.workflow["jobs"]["macos"]["steps"]
        glslang = next(s for s in steps if s.get("name") == "Install offline GLES shader validator")
        self.assertIn("HOMEBREW_NO_AUTO_UPDATE=1", glslang["run"])
        for checks in ("models", "build", "native", "full"):
            outputs = {
                "checks": checks,
                "models": "true" if checks in ("models", "full") else "false",
                "build": "true" if checks in ("build", "native", "full") else "false",
                "native": "true" if checks in ("native", "full") else "false",
                "cold": "false",
            }
            rows = macos_matrix("models", core_ctest=True) if checks == "models" else macos_matrix(checks)
            for row in rows:
                with self.subTest(checks=checks, arch=row["arch"], suite=row["suite"]):
                    ctx = {"_success": True, "needs": {"changes": {"outputs": outputs}}, "matrix": row}
                    expected = row["arch"] == "arm64" and (checks in ("native", "full") or row["suite"] == "ctest")
                    self.assertEqual(self._runs(glslang, ctx), expected)

    def test_ctest_row_builds_only_the_core_and_runs_the_whole_label_set(self):
        calls = self._run_mac_build("ctest", "false")
        self.assertIn("env RAWLAB_CORE_ONLY=1 bash RawLabMac/build.sh", calls)
        self.assertNotIn("bash RawLabMac/build.sh", calls, "the ctest row must not build the app")
        self.assertEqual([c for c in calls if c.startswith(("swift ", "bash RawLabMac/tests/"))], [],
                         "the ctest row runs no SwiftPM, model, agent or render suites")
        ctests = [c for c in calls if c.startswith("ctest ")]
        self.assertEqual(len(ctests), 1)
        args = ctests[0].split()
        self.assertEqual(args[args.index("-L") + 1], "^ci_macos_arm64$")
        self.assertIn("--no-tests=error", args)
        for narrowing in ("-R", "-E", "-LE", "-I", "-U", "--tests-regex", "--exclude-regex", "--label-exclude",
                          "--tests-information", "--rerun-failed", "--exclude-fixture"):
            self.assertNotIn(narrowing, args)
        inventory = next(i for i, c in enumerate(calls) if "check_ctest_inventory.py" in c)
        self.assertIn("--ci-label ci_macos_arm64", calls[inventory])
        self.assertLess(inventory, calls.index(ctests[0]))
        for suite, arch in (("all", "arm64"), ("core", "x86_64"), ("intel", "x86_64")):
            with self.subTest(suite=suite):
                native = self._run_mac_build(suite, "true", arch)
                self.assertIn("bash RawLabMac/build.sh", native)
                self.assertNotIn("env RAWLAB_CORE_ONLY=1 bash RawLabMac/build.sh", native)
                self.assertEqual(len([c for c in native if c.startswith("ctest ")]), 1)
        build_only = self._run_mac_build("all", "false")
        self.assertEqual([c for c in build_only if c.startswith("ctest ")], [])

    def test_mac_native_model_suite_runs_ai_denoise_and_edited_photo_previews(self):
        mac_build = next(s for s in self.workflow["jobs"]["macos"]["steps"] if "RawLabMac/build.sh" in s.get("run", ""))
        run_text = _non_comment_text(mac_build["run"])
        self.assertIn("ci_timed ai-denoise bash RawLabMac/tests/ai/ai-denoise.sh", run_text)
        self.assertIn("ci_timed edited-photo-previews bash RawLabMac/tests/workspace/edited-photo-previews.sh", run_text)

        arm_all = self._run_mac_build("all", "true", "arm64")
        self.assertIn("bash RawLabMac/tests/ai/ai-denoise.sh", arm_all)
        self.assertIn("bash RawLabMac/tests/workspace/edited-photo-previews.sh", arm_all)

        for suite, native, arch in (("intel", "true", "x86_64"), ("all", "false", "arm64"), ("ctest", "false", "arm64")):
            with self.subTest(suite=suite, native=native, arch=arch):
                calls = self._run_mac_build(suite, native, arch)
                self.assertNotIn("bash RawLabMac/tests/ai/ai-denoise.sh", calls)
                self.assertNotIn("bash RawLabMac/tests/workspace/edited-photo-previews.sh", calls)

    def test_build_jobs_cache_cargo_and_source_archives_around_the_native_build(self):
        build_markers = {"macos": "RawLabMac/build.sh", "windows": "build.ps1", "android": "assembleRelease",
                         "ios": "build-framework.sh"}
        same_repo = "github.event.pull_request.head.repo.full_name == github.repository"
        for job_name, marker in build_markers.items():
            steps = self.workflow["jobs"][job_name]["steps"]
            names = [step.get("name", "") for step in steps]
            build = next(i for i, step in enumerate(steps) if marker in step.get("run", ""))
            prep = names.index("Prepare X3F Rust renderer toolchain")
            caches = [("cargo-cache", "Save Cargo registry and git cache")]
            if job_name != "windows":
                caches.append(("source-archives-cache", "Save dependency source archives"))
            for cache_id, save_name in caches:
                with self.subTest(job=job_name, cache=cache_id):
                    restore = next(i for i, step in enumerate(steps) if step.get("id") == cache_id)
                    self.assertLess(prep, restore, "restore after the Rust toolchain owns CARGO_HOME")
                    self.assertLess(restore, build, "restore before the native build downloads anything")
                    save = steps[names.index(save_name)]
                    self.assertGreater(names.index(save_name), build)
                    self.assertEqual(save["with"]["key"], steps[restore]["with"]["key"])
                    self.assertEqual(save["with"]["path"], steps[restore]["with"]["path"],
                                     "restore and save must use the same paths or the cache version differs")
                    self.assertIn(same_repo, save["if"])
                    self.assertIn(f"steps.{cache_id}.outputs.cache-hit != 'true'", save["if"])
                    self.assertEqual(steps[restore].get("continue-on-error"), "true")
            if job_name == "windows":
                continue
            env = steps[build].get("env", {})
            cached = steps[next(i for i, step in enumerate(steps) if step.get("id") == "source-archives-cache")]["with"]["path"]
            for variable in ("RAWLAB_SOURCE_ARCHIVE_CACHE", "RAWLAB_LENS_SOURCE_CACHE"):
                if variable in env:
                    relative = env[variable].replace("${{ github.workspace }}/", "")
                    with self.subTest(job=job_name, variable=variable):
                        self.assertIn(relative, cached.split())
            self.assertIn("RAWLAB_SOURCE_ARCHIVE_CACHE", env)
        cargo_paths = self.workflow["jobs"]["windows"]["steps"]
        restore = next(step for step in cargo_paths if step.get("id") == "cargo-cache")
        self.assertIn("${{ runner.temp }}/rawlab-x3f-tools/cargo/registry/cache", restore["with"]["path"],
                      "the cached registry must live in the CARGO_HOME the Rust prep step exports")

    def _run_linux_step(self, step, directory, env=None):
        stubs = "".join(f'{name}() {{ printf "%s|%s|%s|%s\\n" "{name} $*" "${{RAWLAB_LINUX_BUILD_DIR-}}" '
                        f'"${{RAWLAB_SOURCE_ARCHIVE_CACHE-}}" "${{RAWLAB_MCP_CLI-}}" >> "$CALLS"; }}\n'
                        for name in ("git", "nproc", "bash", "uv"))
        calls = Path(directory, "calls")
        calls.write_text("")
        subprocess.run(["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", stubs + step["run"]], cwd=directory,
                       check=True, capture_output=True, text=True,
                       env={"PATH": os.environ["PATH"], "CALLS": str(calls), "GITHUB_ENV": str(Path(directory, "env")),
                            **(env or {})})
        return [line.split("|") for line in calls.read_text().splitlines()]

    @unittest.skipUnless(shutil.which("bash") and os.name != "nt", "POSIX bash")
    def test_linux_headless_core_job_builds_then_drives_tools_mcp_behind_the_core_gate(self):
        jobs = self.workflow["jobs"]
        self.assertIn("linux", set(jobs), "the hosted Linux headless core job is missing")
        job = jobs["linux"]
        self.assertEqual(_strip_expr(job["if"]), "needs.changes.outputs.linux == 'true'")
        self.assertEqual(jobs["changes"]["outputs"]["linux"], "${{ steps.select.outputs.linux }}")
        self.assertIn("linux", _needs_set(jobs["result"]))
        self.assertEqual(job["runs-on"], SELECTOR_RUNS_ON["linux"])
        container = job["container"]
        self.assertIsInstance(container, str, "container must stay a string expression so empty disables Docker")
        for runner_label, want_image in (("ubuntu-24.04", "ubuntu:24.04"), ("rawlab-linux-123", "")):
            ctx = {"needs": {"changes": {"outputs": {"linux_runner": json.dumps(runner_label)}}}}
            self.assertEqual(_eval_gha_template(container, ctx), want_image)
        self.assertEqual(job["env"]["LIBGL_ALWAYS_SOFTWARE"], "1")
        self.assertEqual(job["env"]["PYTHONDONTWRITEBYTECODE"], "1")

        steps = job["steps"]
        names = [step.get("name", "") for step in steps]
        install = next(i for i, step in enumerate(steps) if "apt-get install" in step.get("run", ""))
        checkout = next(i for i, step in enumerate(steps) if step.get("uses", "").startswith("actions/checkout@"))
        configure = names.index("Configure the Linux runner")
        self.assertIn(" git ", f" {_norm(steps[install]['run'])} ", "git before checkout keeps .git for git check-attr")
        self.assertLess(install, checkout)
        self.assertLess(checkout, configure)
        builds = [i for i, step in enumerate(steps) if "bash lutools/platform/linux/verify-headless.sh" in step.get("run", "")]
        mcps = [i for i, step in enumerate(steps)
                if "python -m unittest discover -s tools/mcp/tests" in step.get("run", "")]
        apps = [i for i, step in enumerate(steps) if "bash RawLabLinux/scripts/ci-build-smoke.sh" in step.get("run", "")]
        self.assertEqual((len(builds), len(mcps), len(apps)), (1, 1, 1))
        build, mcp, app = builds[0], mcps[0], apps[0]
        self.assertLess(configure, build)
        self.assertLess(build, mcp, "tools/mcp drives the CLI verify-headless.sh built")
        self.assertLess(mcp, app, "RawLabLinux links libsony2fuji.so after core and tools/mcp pass")
        for index in (build, mcp, app):
            self.assertNotIn("if", steps[index], "a selected Linux job always builds and runs every Linux suite")
            self.assertNotIn("continue-on-error", steps[index])

        with tempfile.TemporaryDirectory() as directory:
            workspace = str(Path(directory).resolve())
            self._run_linux_step(steps[configure], workspace, {"CI_RUNNER_ENVIRONMENT": "github-hosted"})
            hosted_env = dict(line.split("=", 1) for line in Path(workspace, "env").read_text().splitlines())
            built = self._run_linux_step(steps[build], workspace, hosted_env)
            verify = [call for call in built if call[0] == "bash lutools/platform/linux/verify-headless.sh"]
            self.assertEqual(len(verify), 1, built)
            _, build_dir, archives, _ = verify[0]
            exported = dict(line.split("=", 1) for line in Path(workspace, "env").read_text().splitlines())
            self.assertEqual(exported.get("RAWLAB_LINUX_BUILD_DIR"), build_dir)
            self.assertTrue(build_dir.startswith(workspace + "/"), build_dir)
            driven = self._run_linux_step(steps[mcp], workspace, exported)
            runs = [call for call in driven if call[0].startswith("uv run --project tools/mcp --frozen python -m unittest")]
            self.assertEqual(len(runs), 1, driven)
            self.assertEqual(runs[0][3], f"{build_dir}/core/bin/sony2fuji", "RAWLAB_MCP_CLI is the CLI the build made")
        script = (ROOT / "lutools/platform/linux/verify-headless.sh").read_text(encoding="utf-8")
        self.assertIn('BUILD_DIR="${RAWLAB_LINUX_BUILD_DIR:-', script)
        self.assertIn('CLI="$BUILD_DIR/core/bin/sony2fuji"', script)
        ctest_calls = _ctest_invocations(script)
        self.assertEqual(len(ctest_calls), 2, ctest_calls)
        for invocation in ctest_calls:
            self.assertIn("--no-tests=error", invocation, f"verify-headless.sh ctest missing --no-tests=error: {invocation}")
        self.assertIn("patch-libraw.cmake", script)
        self.assertIn("manifest.py", script)
        self.assertIn("patch_stamp=", script)
        self.assertIn("tar -xmf", script)
        self.assertIn("$BUILD_DIR/core/raw-dependencies", script)
        self.assertNotIn('touch "$SRC_DIR/$RAWLAB_LIBRAW_DIRECTORY/.rawlab-patched"', script)
        self.assertIn("$CACHE_DIR/$archive.tmp.$$", script)
        self.assertIn("verify_sha256", script)

        # Behavior check: fetch_archive must self-heal truncated warm archives and corrupt cache entries.
        import hashlib
        fetch_start = script.index("verify_sha256() {")
        fetch_end = script.index('fetch_archive "$RAWLAB_LIBRAW_ARCHIVE"')
        fetch_defs = script[fetch_start:fetch_end]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_dir = root / "build"
            cache_dir = root / "cache"
            cache_dir.mkdir()
            payload = b"valid-libraw-tarball-bytes\n"
            good_sha = hashlib.sha256(payload).hexdigest()
            (build_dir / "archives").mkdir(parents=True)
            (build_dir / "archives" / "a.tar.gz").write_bytes(b"truncated")
            (cache_dir / "a.tar.gz").write_bytes(b"corrupt-cache")
            stub_bin = root / "bin"
            stub_bin.mkdir()
            curl_stub = stub_bin / "curl"
            curl_stub.write_text(
                "#!/usr/bin/env bash\n"
                "out=''\n"
                "while [[ $# -gt 0 ]]; do\n"
                "  if [[ \"$1\" == '-o' ]]; then out=\"$2\"; shift 2; else shift; fi\n"
                "done\n"
                f"printf 'valid-libraw-tarball-bytes\\n' > \"$out\"\n",
                encoding="utf-8",
            )
            curl_stub.chmod(0o755)
            probe_env = {**os.environ, "PATH": f"{stub_bin}:{os.environ.get('PATH', '')}",
                         "BUILD_DIR": str(build_dir), "CACHE_DIR": str(cache_dir)}
            res = subprocess.run(
                ["bash", "--noprofile", "--norc", "-euo", "pipefail", "-c",
                 fetch_defs + f'\nfetch_archive "a.tar.gz" "{good_sha}" "https://example.invalid/a.tar.gz"\n'],
                env=probe_env, capture_output=True, text=True, timeout=15,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertEqual((build_dir / "archives" / "a.tar.gz").read_bytes(), payload)
            self.assertEqual((cache_dir / "a.tar.gz").read_bytes(), payload)

        # Behavior check: patch_stamp must change when LibRaw third_party payload files change.
        stamp_start = script.index("patch_inputs=(")
        stamp_end = script.index('if [[ "$(cat "$SRC_DIR/')
        stamp_block = script[stamp_start:stamp_end]
        with tempfile.TemporaryDirectory() as tmp:
            fake_root = Path(tmp)
            for rel in (
                "lutools/cmake/patch-libraw.cmake",
                "lutools/cmake/libraw/manifest.py",
                "lutools/cmake/libraw/manifest.json",
                "lutools/cmake/libraw-aahd.cmake",
                "lutools/third_party/rawspeed-camera-calibration.inc",
                "lutools/third_party/nikon_he/codec.h",
                "lutools/third_party/libraw/sony_arw6.cpp",
            ):
                dst = fake_root / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_text(f"initial-{rel}\n", encoding="utf-8")

            def compute_stamp():
                out = subprocess.run(
                    ["bash", "--noprofile", "--norc", "-euo", "pipefail", "-c",
                     'export PATH="$PATH:/sbin:/usr/sbin"\n' + stamp_block + '\nprintf "%s" "$patch_stamp"\n'],
                    env={**os.environ, "ROOT": str(fake_root)},
                    capture_output=True, text=True, timeout=15,
                )
                self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
                return out.stdout.strip()

            base_stamp = compute_stamp()
            for mutated in (
                "lutools/third_party/nikon_he/codec.h",
                "lutools/third_party/libraw/sony_arw6.cpp",
                "lutools/third_party/rawspeed-camera-calibration.inc",
            ):
                p = fake_root / mutated
                p.write_text("mutated\n", encoding="utf-8")
                self.assertNotEqual(compute_stamp(), base_stamp, f"patch_stamp missed {mutated}")
                p.write_text(f"initial-{mutated}\n", encoding="utf-8")

        if shutil.which("cmake"):
            # Behavior check: warm HDR CMakeCache recovers across git clean and cache-root switches including raw-jpeg.cmake.
            with tempfile.TemporaryDirectory() as tmp:
                probe = Path(tmp)
                cmake_dir = probe / "cmake"
                cmake_dir.mkdir()
                shutil.copy2(ROOT / "lutools/cmake/hdr-codec.cmake", cmake_dir / "hdr-codec.cmake")
                shutil.copy2(ROOT / "lutools/cmake/hdr-portable.cmake", cmake_dir / "hdr-portable.cmake")
                shutil.copy2(ROOT / "lutools/cmake/raw-jpeg.cmake", cmake_dir / "raw-jpeg.cmake")
                log_file = probe / "hdr_calls.log"
                (cmake_dir / "hdr_sources.py").write_text(
                    "import pathlib, sys\n"
                    f"log = pathlib.Path({str(log_file)!r})\n"
                    "log.open('a', encoding='utf-8').write(' '.join(sys.argv[1:]) + '\\n')\n"
                    "root = pathlib.Path(sys.argv[sys.argv.index('--cache-root') + 1]) if '--cache-root' in sys.argv else "
                    f"pathlib.Path({str(probe / 'default_shared')!r})\n"
                    "dirs = [root / n for n in ('uhdr', 'jpeg', 'heif', 'de265', 'lcms')]\n"
                    "for d in dirs:\n"
                    "    d.mkdir(parents=True, exist_ok=True)\n"
                    "jpeg = dirs[1]\n"
                    "(jpeg / 'LICENSE.md').write_text('ok\\n', encoding='utf-8')\n"
                    "(jpeg / 'README.ijg').write_text('ok\\n', encoding='utf-8')\n"
                    "(jpeg / 'CMakeLists.txt').write_text(\n"
                    "    'cmake_minimum_required(VERSION 3.20)\\nproject(stub_jpeg NONE)\\n'\n"
                    "    'install(FILES LICENSE.md DESTINATION include)\\n', encoding='utf-8')\n"
                    "print(';'.join(f'{d}//' for d in (dirs if '--portable' in sys.argv else dirs[:2])))\n",
                    encoding="utf-8",
                )
                (cmake_dir / "probe.cmake").write_text(
                    'file(READ "${CMAKE_CURRENT_LIST_DIR}/hdr-codec.cmake" _hc)\n'
                    'string(FIND "${_hc}" "set(patched_uhdr_dir" _hc_cut)\n'
                    'string(SUBSTRING "${_hc}" 0 ${_hc_cut} _hc_head)\n'
                    'string(APPEND _hc_head "message(STATUS \\"UHDR=\\${rawlab_ultrahdr_SOURCE_DIR}\\")\\n'
                    'message(STATUS \\"JPEG=\\${rawlab_jpeg_source_SOURCE_DIR}\\")\\nendfunction()\\nrawlab_add_hdr_codec()\\n")\n'
                    'file(WRITE "${CMAKE_CURRENT_LIST_DIR}/hc_stub.cmake" "${_hc_head}")\n'
                    'file(READ "${CMAKE_CURRENT_LIST_DIR}/hdr-portable.cmake" _hp)\n'
                    'string(FIND "${_hp}" "set(BUILD_SHARED_LIBS OFF)" _hp_cut)\n'
                    'string(SUBSTRING "${_hp}" 0 ${_hp_cut} _hp_head)\n'
                    'string(APPEND _hp_head "endfunction()\\nrawlab_add_portable_hdr_codecs()\\n")\n'
                    'file(WRITE "${CMAKE_CURRENT_LIST_DIR}/hp_stub.cmake" "${_hp_head}")\n'
                    'include("${CMAKE_CURRENT_LIST_DIR}/hc_stub.cmake")\n'
                    'include("${CMAKE_CURRENT_LIST_DIR}/hp_stub.cmake")\n',
                    encoding="utf-8",
                )
                src = probe / "src"
                src.mkdir()
                (src / "CMakeLists.txt").write_text(
                    'cmake_minimum_required(VERSION 3.20)\nproject(hdr_probe NONE)\n'
                    f'include("{cmake_dir / "probe.cmake"}")\n',
                    encoding="utf-8",
                )
                bld = probe / "bld"
                env_no_hdr = {k: v for k, v in os.environ.items() if k != "RAWLAB_HDR_SOURCE_CACHE"}
                r1 = subprocess.run(["cmake", "-S", str(src), "-B", str(bld)], env=env_no_hdr,
                                    capture_output=True, text=True, timeout=30)
                self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)
                shutil.rmtree(probe / "default_shared")
                log_file.write_text("", encoding="utf-8")
                slot1 = probe / "slot1"
                r2 = subprocess.run(["cmake", "-S", str(src), "-B", str(bld)],
                                    env={**env_no_hdr, "RAWLAB_HDR_SOURCE_CACHE": str(slot1)},
                                    capture_output=True, text=True, timeout=30)
                self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
                self.assertEqual(log_file.read_text(encoding="utf-8").splitlines(),
                                 [f"--cache-root {slot1}", f"--portable --cache-root {slot1}"])
                self.assertIn(f"UHDR={slot1 / 'uhdr'}", r2.stdout)
                self.assertIn(f"JPEG={slot1 / 'jpeg'}", r2.stdout)
                # Warm cache-root switch while slot1 still exists must update both hdr-codec and raw-jpeg.
                log_file.write_text("", encoding="utf-8")
                slot2 = probe / "slot2"
                r3 = subprocess.run(["cmake", "-S", str(src), "-B", str(bld), f"-DRAWLAB_HDR_SOURCE_CACHE={slot2}"],
                                    env={**env_no_hdr, "RAWLAB_HDR_SOURCE_CACHE": str(slot2)},
                                    capture_output=True, text=True, timeout=30)
                self.assertEqual(r3.returncode, 0, r3.stdout + r3.stderr)
                self.assertEqual(log_file.read_text(encoding="utf-8").splitlines(),
                                 [f"--cache-root {slot2}", f"--portable --cache-root {slot2}"])
                self.assertIn(f"UHDR={slot2 / 'uhdr'}", r3.stdout)
                self.assertIn(f"JPEG={slot2 / 'jpeg'}", r3.stdout)
                # Warm user override of FETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR must not be clobbered.
                custom_uhdr = probe / "custom_uhdr"
                custom_uhdr.mkdir()
                r3b = subprocess.run(
                    ["cmake", "-S", str(src), "-B", str(bld),
                     f"-DFETCHCONTENT_SOURCE_DIR_RAWLAB_ULTRAHDR={custom_uhdr}"],
                    env={**env_no_hdr, "RAWLAB_HDR_SOURCE_CACHE": str(slot2)},
                    capture_output=True, text=True, timeout=30,
                )
                self.assertEqual(r3b.returncode, 0, r3b.stdout + r3b.stderr)
                self.assertIn(f"UHDR={custom_uhdr}", r3b.stdout)
                self.assertIn(f"JPEG={slot2 / 'jpeg'}", r3b.stdout)
                bld_empty = probe / "bld_empty"
                log_file.write_text("", encoding="utf-8")
                r4 = subprocess.run(["cmake", "-S", str(src), "-B", str(bld_empty), "-DRAWLAB_HDR_SOURCE_CACHE="],
                                    env={**env_no_hdr, "RAWLAB_HDR_SOURCE_CACHE": str(slot1)},
                                    capture_output=True, text=True, timeout=30)
                self.assertEqual(r4.returncode, 0, r4.stdout + r4.stderr)
                self.assertEqual(log_file.read_text(encoding="utf-8").splitlines(), ["", "--portable"])
                # Windows/Android/iOS order: pre-existing rawlab_jpeg target must not cache JPEG_SOURCE.
                src_pre = probe / "src_pre"
                src_pre.mkdir()
                (src_pre / "CMakeLists.txt").write_text(
                    'cmake_minimum_required(VERSION 3.20)\nproject(hdr_pre NONE)\n'
                    'add_library(rawlab_jpeg STATIC IMPORTED GLOBAL)\n'
                    f'include("{cmake_dir / "probe.cmake"}")\n',
                    encoding="utf-8",
                )
                bld_pre = probe / "bld_pre"
                r5 = subprocess.run(["cmake", "-S", str(src_pre), "-B", str(bld_pre)],
                                    env={**env_no_hdr, "RAWLAB_HDR_SOURCE_CACHE": str(slot1)},
                                    capture_output=True, text=True, timeout=30)
                self.assertEqual(r5.returncode, 0, r5.stdout + r5.stderr)
                self.assertNotIn("FETCHCONTENT_SOURCE_DIR_RAWLAB_JPEG_SOURCE:PATH=",
                                 (bld_pre / "CMakeCache.txt").read_text(encoding="utf-8"))

        prep = names.index("Prepare X3F Rust renderer toolchain")
        self.assertIn("scripts/ci/prepare-rust.sh", steps[prep]["run"])
        self.assertLess(prep, build)
        restores = {step.get("id"): i for i, step in enumerate(steps) if step.get("uses", "").startswith("actions/cache/restore@")}
        saves = [step for step in steps if step.get("uses", "").startswith("actions/cache/save@")]
        self.assertTrue({"assets-cache", "cargo-cache", "source-archives-cache"}.issubset(restores), restores)
        self.assertLess(prep, restores["cargo-cache"], "restore after the Rust toolchain owns CARGO_HOME")
        source_path = steps[restores["source-archives-cache"]]["with"]["path"].strip()
        self.assertEqual(archives, f"{workspace}/{source_path}", "the build reads the archives the cache restored")
        self.assertEqual(steps[restores["assets-cache"]]["with"]["path"].strip(), ".cache/shared/assets")
        fork = {"_success": True, "runner": {"environment": "github-hosted"},
                "github": {"repository": "dancancer/RawLab", "event_name": "pull_request",
                           "event": {"pull_request": {"head": {"repo": {"full_name": "contributor/RawLab"}}}}}}
        internal = {**fork, "github": {**fork["github"], "event": {"pull_request": {"head": {"repo": {"full_name": "dancancer/RawLab"}}}}}}
        push = {**fork, "github": {"repository": "dancancer/RawLab", "event_name": "push", "event": {}}}
        local_push = {**push, "runner": {"environment": "self-hosted"}}
        for cache_id, restore in restores.items():
            with self.subTest(cache=cache_id):
                self.assertLess(restore, build, "restore before the build downloads anything")
                self.assertEqual(steps[restore].get("continue-on-error"), "true")
                self.assertEqual(_strip_expr(steps[restore].get("if", "")), "runner.environment == 'github-hosted'")
                matching = [step for step in saves if step["with"]["key"] == steps[restore]["with"]["key"]]
                self.assertEqual(len(matching), 1)
                save = matching[0]
                self.assertEqual(save["with"]["path"], steps[restore]["with"]["path"])
                self.assertGreater(steps.index(save), mcp)
                self.assertGreater(steps.index(save), app)
                expr = _strip_expr(save["if"])
                outcome = {"steps": {cache_id: {"outcome": "success", "outputs": {"cache-hit": "false"}}}}
                self.assertFalse(_gha_truthy(_eval_gha_expr(expr, {**fork, **outcome})), "fork pull requests never save")
                self.assertFalse(_gha_truthy(_eval_gha_expr(expr, {**local_push, **outcome})), "self-hosted runners never save actions/cache")
                self.assertTrue(_gha_truthy(_eval_gha_expr(expr, {**internal, **outcome})))
                self.assertTrue(_gha_truthy(_eval_gha_expr(expr, {**push, **outcome})))
                hit = {"steps": {cache_id: {"outcome": "success", "outputs": {"cache-hit": "true"}}}}
                self.assertFalse(_gha_truthy(_eval_gha_expr(expr, {**push, **hit})))
        self.assertEqual(len(saves), len(restores))

        def linux_job_runs(event_name, event, changed=()):
            platforms = select(event_name, event, "s", lambda base: list(changed), lambda kind: "base")[0]
            outputs = {platform: "true" if platform in platforms else "false" for platform in PLATFORMS}
            return _gha_truthy(_eval_gha_expr(_strip_expr(job["if"]), {"needs": {"changes": {"outputs": outputs}}}))

        pull = {"pull_request": {"base": {"ref": "development"}, "head": {"ref": "feature/x"}, "draft": False}}
        for changed, expected in ((["lutools/src/pipeline/sdr/pipeline.cpp"], True),
                                  (["RawLabLinux/App/main.cpp"], True),
                                  (["tools/mcp/src/rawlab_mcp/server.py"], True),
                                  (["scripts/ci/affected_platforms.py", "scripts/ci/test_workflow.py"], False),
                                  ([".github/workflows/ci.yml"], False), (["RawLabMac/build.sh"], False),
                                  (["docs/process/ci.md"], False)):
            for event_name, event in (("pull_request", pull), ("push", {})):
                with self.subTest(gate=event_name, changed=changed):
                    self.assertEqual(linux_job_runs(event_name, event, changed), expected)
        release = {"pull_request": {"base": {"ref": "main"}, "head": {"ref": "release/1.0.0"}, "draft": False}}
        self.assertTrue(linux_job_runs("pull_request", release), "release and hotfix full gates always run it")
        for platform in ("linux", "all"):
            for checks in ("models", "build", "native", "full"):
                with self.subTest(manual=platform, checks=checks):
                    self.assertTrue(linux_job_runs("workflow_dispatch", {"inputs": {"platform": platform, "checks": checks}}))
        self.assertFalse(linux_job_runs("workflow_dispatch", {"inputs": {"platform": "linux", "checks": "contracts"}}))
        self.assertFalse(linux_job_runs("workflow_dispatch", {"inputs": {"platform": "macos", "checks": "native"}}))
        self.assertIn("linux", self.workflow["on"]["workflow_dispatch"]["inputs"]["platform"]["options"])

    @unittest.skipUnless(shutil.which("bash") and os.name != "nt", "POSIX bash")
    def test_linux_local_runner_caches_warm_tree_and_configuration_contracts(self):
        job = self.workflow["jobs"]["linux"]
        steps = job["steps"]

        container = job["container"]
        self.assertIsInstance(container, str)
        self.assertEqual(
            _eval_gha_template(container, {"needs": {"changes": {"outputs": {"linux_runner": json.dumps("ubuntu-24.04")}}}}),
            "ubuntu:24.04",
        )
        self.assertEqual(
            _eval_gha_template(container, {"needs": {"changes": {"outputs": {"linux_runner": json.dumps("rawlab-linux-123")}}}}),
            "",
        )
        self.assertEqual(job["env"].get("PYTHONDONTWRITEBYTECODE"), "1")

        hosted_only_names = {"Install the headless core toolchain", "Prepare X3F Rust renderer toolchain"}
        local_ctx = {
            "_success": True,
            "runner": {"environment": "self-hosted"},
            "github": {"repository": "dancancer/RawLab", "event_name": "push", "event": {}},
            "steps": {
                "assets-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
                "cargo-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
                "source-archives-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
            },
        }
        hosted_ctx = {**local_ctx, "runner": {"environment": "github-hosted"}}
        seen_hosted_only = set()
        seen_caches = 0
        for step in steps:
            name = step.get("name", "")
            uses = step.get("uses", "")
            if name in hosted_only_names or uses.startswith(("actions/cache/restore@", "actions/cache/save@")):
                expr = _strip_expr(step.get("if", ""))
                self.assertIn("runner.environment == 'github-hosted'", expr, name or uses)
                self.assertFalse(_gha_truthy(_eval_gha_expr(expr, local_ctx)), f"{name or uses} must skip self-hosted")
                self.assertTrue(_gha_truthy(_eval_gha_expr(expr, hosted_ctx)), f"{name or uses} must run github-hosted")
                if name in hosted_only_names:
                    seen_hosted_only.add(name)
                else:
                    seen_caches += 1
        self.assertEqual(seen_hosted_only, hosted_only_names)
        self.assertEqual(seen_caches, 6)

        checkout_idx, checkout = next((i, s) for i, s in enumerate(steps) if s.get("uses", "").startswith("actions/checkout@"))
        clean_idx, clean_step = next(
            (i, s) for i, s in enumerate(steps)
            if s.get("name") == "Clean untracked workspace files outside the warm build tree"
        )
        cfg_idx, cfg_step = next(
            (i, s) for i, s in enumerate(steps)
            if s.get("name") == "Configure the Linux runner"
        )
        self.assertLess(checkout_idx, clean_idx)
        self.assertLess(clean_idx, cfg_idx)
        self.assertEqual(clean_step.get("run", "").strip(), "git clean -ffdx -e /build/linux-headless/")
        checkout_clean = _strip_expr(checkout["with"].get("clean", ""))
        clean_if = _strip_expr(clean_step.get("if", ""))
        hosted_warm = {"runner": {"environment": "github-hosted"}, "needs": {"changes": {"outputs": {"cold": "false"}}}}
        local_warm = {"runner": {"environment": "self-hosted"}, "needs": {"changes": {"outputs": {"cold": "false"}}}}
        local_cold = {"runner": {"environment": "self-hosted"}, "needs": {"changes": {"outputs": {"cold": "true"}}}}
        self.assertTrue(_gha_truthy(_eval_gha_expr(checkout_clean, hosted_warm)))
        self.assertTrue(_gha_truthy(_eval_gha_expr(checkout_clean, local_cold)))
        self.assertFalse(_gha_truthy(_eval_gha_expr(checkout_clean, local_warm)))
        self.assertFalse(_gha_truthy(_eval_gha_expr(clean_if, hosted_warm)))
        self.assertFalse(_gha_truthy(_eval_gha_expr(clean_if, local_cold)))
        self.assertTrue(_gha_truthy(_eval_gha_expr(clean_if, local_warm)))

        self.assertEqual(cfg_step.get("env", {}).get("CI_RUNNER_ENVIRONMENT"), "${{ runner.environment }}")
        self.assertIn("egl=/usr/share/glvnd/egl_vendor.d/50_mesa.json", cfg_step["run"])
        pinned_toolchain = re.search(
            r"^rustup toolchain install ([0-9][0-9.]*) ",
            (ROOT / "scripts/ci/prepare-rust.sh").read_text(encoding="utf-8"),
            re.MULTILINE,
        ).group(1)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            work = root / "work"
            (work / "scripts/ci").mkdir(parents=True)
            for rel in ("scripts/ci/require-tools.sh", "scripts/ci/prepare-rust.sh"):
                shutil.copy2(ROOT / rel, work / rel)
            bin_dir = root / "bin"
            bin_dir.mkdir()
            git_log = root / "git.log"
            for tool in ("cc", "c++", "clang", "cmake", "ninja", "pkg-config", "nasm",
                         "glslangValidator", "curl", "python3", "uv", "uvx"):
                p = bin_dir / tool
                p.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
                p.chmod(0o755)
            (bin_dir / "nproc").write_text("#!/bin/sh\necho 8\n", encoding="utf-8")
            (bin_dir / "nproc").chmod(0o755)
            (bin_dir / "git").write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$GIT_LOG"\n', encoding="utf-8")
            (bin_dir / "git").chmod(0o755)
            (bin_dir / "rustup").write_text(
                f'#!/bin/sh\n'
                f'if [ "$2" = target ]; then printf "%s-unknown-linux-gnu\\n" "$(uname -m)"; exit 0; fi\n'
                f'if [ "$2" = component ]; then printf "rust-docs-%s-unknown-linux-gnu\\n" "$(uname -m)"; exit 0; fi\n'
                f'exit 1\n',
                encoding="utf-8",
            )
            (bin_dir / "rustup").chmod(0o755)

            mesa = root / "50_mesa.json"
            mesa.write_text('{"file_format_version": "1.0.0"}\n', encoding="utf-8")
            script = cfg_step["run"].replace("/usr/share/glvnd/egl_vendor.d/50_mesa.json", str(mesa))
            slot_dir = root / "slot1"
            slot_dir.mkdir()
            link_dir = root / "slot_link"
            os.symlink(slot_dir, link_dir)
            gh_env = root / "github_env"
            base_env = {
                "PATH": f"{bin_dir}:/usr/bin:/bin",
                "GITHUB_ENV": str(gh_env),
                "GIT_LOG": str(git_log),
                "HOME": str(root / "home"),
            }
            (root / "home").mkdir()

            def run_cfg(extra_env):
                gh_env.write_text("", encoding="utf-8")
                git_log.write_text("", encoding="utf-8")
                return subprocess.run(
                    ["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", script],
                    cwd=str(work),
                    env={**base_env, **extra_env},
                    capture_output=True,
                    text=True,
                    timeout=30,
                )

            ok = run_cfg({
                "CI_RUNNER_ENVIRONMENT": "self-hosted",
                "RAWLAB_LOCAL_CACHE": str(slot_dir) + "/",
                "RAWLAB_CI_JOBS": "16",
            })
            self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)
            exported = dict(line.split("=", 1) for line in gh_env.read_text().splitlines() if "=" in line)
            self.assertEqual(exported, {
                "JOBS": "16",
                "CMAKE_BUILD_PARALLEL_LEVEL": "16",
                "RUSTUP_TOOLCHAIN": pinned_toolchain,
                "CARGO_HOME": str(slot_dir / "cargo"),
                "RAWLAB_SOURCE_ARCHIVE_CACHE": str(slot_dir / "source-archives"),
                "RAWLAB_HDR_SOURCE_CACHE": str(slot_dir),
                "RAWLAB_ASSET_CACHE": str(slot_dir / "assets"),
                "RAWLAB_QT_ROOT": str(slot_dir / "qt"),
                "UV_CACHE_DIR": str(slot_dir / "uv"),
                "UV_PYTHON_DOWNLOADS": "never",
                "__EGL_VENDOR_LIBRARY_FILENAMES": str(mesa),
            })
            for sub in ("cargo", "source-archives", "assets", "uv", "qt"):
                self.assertTrue((slot_dir / sub).is_dir(), sub)
            rust_stamp = work / "build/linux-headless/.rust-toolchain"
            self.assertTrue(rust_stamp.is_file(), "Configure step must stamp build/linux-headless/.rust-toolchain")
            self.assertEqual(rust_stamp.read_text(encoding="utf-8").strip(), pinned_toolchain)

            # Warm x3f-rust survives when the stamp matches, and is purged when the stamp is stale or missing.
            x3f_rust = work / "build/linux-headless/core/x3f-rust"
            x3f_rust.mkdir(parents=True)
            (x3f_rust / "marker").write_text("warm", encoding="utf-8")
            ok_warm = run_cfg({
                "CI_RUNNER_ENVIRONMENT": "self-hosted",
                "RAWLAB_LOCAL_CACHE": str(slot_dir),
                "RAWLAB_CI_JOBS": "16",
            })
            self.assertEqual(ok_warm.returncode, 0, ok_warm.stdout + ok_warm.stderr)
            self.assertTrue((x3f_rust / "marker").is_file(), "matching toolchain stamp must preserve warm x3f-rust")

            for stale_state in ("0.0.1", None):
                with self.subTest(stale_rust_stamp=stale_state):
                    x3f_rust.mkdir(parents=True, exist_ok=True)
                    (x3f_rust / "marker").write_text("stale", encoding="utf-8")
                    if stale_state is None:
                        rust_stamp.unlink(missing_ok=True)
                    else:
                        rust_stamp.write_text(stale_state + "\n", encoding="utf-8")
                    ok_stale = run_cfg({
                        "CI_RUNNER_ENVIRONMENT": "self-hosted",
                        "RAWLAB_LOCAL_CACHE": str(slot_dir),
                        "RAWLAB_CI_JOBS": "16",
                    })
                    self.assertEqual(ok_stale.returncode, 0, ok_stale.stdout + ok_stale.stderr)
                    self.assertFalse(x3f_rust.exists(), f"stale toolchain stamp ({stale_state!r}) must purge x3f-rust")
                    self.assertEqual(rust_stamp.read_text(encoding="utf-8").strip(), pinned_toolchain)

            # Large rustup output must not trip SIGPIPE under bash -eo pipefail.
            rustup_stub = bin_dir / "rustup"
            orig_rustup = rustup_stub.read_text(encoding="utf-8")
            rustup_stub.write_text(
                '#!/bin/sh\n'
                'if [ "$2" = target ]; then\n'
                '  printf "%s-unknown-linux-gnu\\n" "$(uname -m)"\n'
                '  i=0; while [ "$i" -lt 4000 ]; do printf "extra-target-%d-padding-padding-padding\\n" "$i"; i=$((i+1)); done\n'
                '  exit 0\n'
                'fi\n'
                'if [ "$2" = component ]; then\n'
                '  printf "rust-docs-%s-unknown-linux-gnu\\n" "$(uname -m)"\n'
                '  i=0; while [ "$i" -lt 4000 ]; do printf "extra-component-%d-padding-padding-padding\\n" "$i"; i=$((i+1)); done\n'
                '  exit 0\n'
                'fi\n'
                'exit 1\n',
                encoding="utf-8",
            )
            ok_large = run_cfg({
                "CI_RUNNER_ENVIRONMENT": "self-hosted",
                "RAWLAB_LOCAL_CACHE": str(slot_dir),
                "RAWLAB_CI_JOBS": "16",
            })
            self.assertEqual(ok_large.returncode, 0, ok_large.stdout + ok_large.stderr)

            # Missing target or missing rust-docs must fail closed with ::error::.
            for label, body in (
                ("missing_target",
                 '#!/bin/sh\n'
                 'if [ "$2" = target ]; then printf "aarch64-unknown-none\\n"; exit 0; fi\n'
                 'if [ "$2" = component ]; then printf "rust-docs-%s-unknown-linux-gnu\\n" "$(uname -m)"; exit 0; fi\n'
                 'exit 1\n'),
                ("missing_rust_docs",
                 '#!/bin/sh\n'
                 'if [ "$2" = target ]; then printf "%s-unknown-linux-gnu\\n" "$(uname -m)"; exit 0; fi\n'
                 'if [ "$2" = component ]; then printf "cargo-%s-unknown-linux-gnu\\n" "$(uname -m)"; exit 0; fi\n'
                 'exit 1\n'),
            ):
                with self.subTest(rustup_failure=label):
                    rustup_stub.write_text(body, encoding="utf-8")
                    res = run_cfg({
                        "CI_RUNNER_ENVIRONMENT": "self-hosted",
                        "RAWLAB_LOCAL_CACHE": str(slot_dir),
                        "RAWLAB_CI_JOBS": "16",
                    })
                    self.assertNotEqual(res.returncode, 0, f"accepted {label}")
                    self.assertIn("::error::", res.stdout + res.stderr)
            rustup_stub.write_text(orig_rustup, encoding="utf-8")

            for bad_env in ("unknown", ""):
                with self.subTest(bad_runner_env=bad_env):
                    res = run_cfg({"CI_RUNNER_ENVIRONMENT": bad_env})
                    self.assertNotEqual(res.returncode, 0, f"accepted bad CI_RUNNER_ENVIRONMENT={bad_env!r}")
                    self.assertIn("::error::", res.stdout + res.stderr)

            for bad_cache in (None, "/", "rel/cache", str(root / "missing"), str(link_dir), str(link_dir) + "/"):
                with self.subTest(bad_cache=bad_cache):
                    env = {"CI_RUNNER_ENVIRONMENT": "self-hosted", "RAWLAB_CI_JOBS": "16"}
                    if bad_cache is not None:
                        env["RAWLAB_LOCAL_CACHE"] = bad_cache
                    res = run_cfg(env)
                    self.assertNotEqual(res.returncode, 0, f"accepted bad RAWLAB_LOCAL_CACHE={bad_cache!r}")
                    self.assertIn("::error::", res.stdout + res.stderr)

            for bad_jobs in (None, "0", "-4", "abc"):
                with self.subTest(bad_jobs=bad_jobs):
                    env = {"CI_RUNNER_ENVIRONMENT": "self-hosted", "RAWLAB_LOCAL_CACHE": str(slot_dir)}
                    if bad_jobs is not None:
                        env["RAWLAB_CI_JOBS"] = bad_jobs
                    res = run_cfg(env)
                    self.assertNotEqual(res.returncode, 0, f"accepted bad RAWLAB_CI_JOBS={bad_jobs!r}")
                    self.assertIn("::error::", res.stdout + res.stderr)

            mesa.unlink()
            missing_mesa = run_cfg({
                "CI_RUNNER_ENVIRONMENT": "self-hosted",
                "RAWLAB_LOCAL_CACHE": str(slot_dir),
                "RAWLAB_CI_JOBS": "16",
            })
            self.assertNotEqual(missing_mesa.returncode, 0)
            self.assertIn("::error::", missing_mesa.stdout + missing_mesa.stderr)

            hosted = run_cfg({"CI_RUNNER_ENVIRONMENT": "github-hosted"})
            self.assertEqual(hosted.returncode, 0, hosted.stdout + hosted.stderr)
            hosted_exported = dict(line.split("=", 1) for line in gh_env.read_text().splitlines() if "=" in line)
            self.assertEqual(hosted_exported, {
                "JOBS": "8",
                "CMAKE_BUILD_PARALLEL_LEVEL": "8",
                "RAWLAB_SOURCE_ARCHIVE_CACHE": str(work / ".cache/ci/rawlab-deps"),
            })
            self.assertIn(f"config --global --add safe.directory {work}", git_log.read_text())

    def test_workflow_and_job_env_do_not_reference_invalid_contexts(self):
        workflow_files = sorted(
            list((ROOT / ".github/workflows").glob("*.yml"))
            + list((ROOT / ".github/workflows").glob("*.yaml"))
        )
        self.assertTrue(workflow_files, "No GitHub workflow files found")

        for wf_path in workflow_files:
            wf_data = yaml.load(wf_path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
            rel = wf_path.relative_to(ROOT).as_posix()
            with self.subTest(workflow=rel):
                self.assertEqual(_invalid_env_context_errors(wf_data, rel=rel), [])

        self.assertEqual(_expr_root_contexts("runner.temp"), {"runner"})
        self.assertEqual(_expr_root_contexts("runner['temp']"), {"runner"})
        self.assertEqual(_expr_root_contexts("RUNNER.temp"), {"runner"})
        self.assertEqual(_expr_root_contexts("Runner['TEMP']"), {"runner"})
        self.assertEqual(_expr_root_contexts("format('{0}', steps.foo.outputs.bar)"), {"steps"})
        self.assertEqual(_expr_root_contexts("'runner.temp'"), set())
        self.assertEqual(_expr_root_contexts("TRUE || FALSE || NULL"), set())

        self.assertEqual(
            _env_expr_root_contexts({"TRICKY": "${{ format('}} {0}', runner.temp) }}"}),
            [("TRICKY", "value", "format('}} {0}', runner.temp)", {"runner"})],
        )
        self.assertEqual(
            _env_expr_root_contexts({"TRICKY_ESCAPED": "${{ format('''}} {0}', runner.temp) }}"}),
            [("TRICKY_ESCAPED", "value", "format('''}} {0}', runner.temp)", {"runner"})],
        )

        self.assertEqual(
            _invalid_env_context_errors({
                "env": {"OK": "${{ vars.FOO }}-${{ github.ref }}-${{ inputs.bar }}"},
                "jobs": {"build": {"env": {"OK": "${{ matrix.os }}-${{ needs.prep.outputs.x }}-${{ secrets.TOK }}"}}},
            }),
            [],
        )

        self.assertTrue(_invalid_env_context_errors({"env": {"BAD": "${{ env.FOO }}"}}))
        self.assertTrue(_invalid_env_context_errors({"env": {"BAD": "${{ secrets.TOKEN }}"}}))
        self.assertTrue(_invalid_env_context_errors({"jobs": {"b": {"env": {"BAD": "${{ env.FOO }}"}}}}))
        self.assertTrue(_invalid_env_context_errors({"jobs": {"b": {"env": {"BAD": "${{ RUNNER.temp }}"}}}}))
        self.assertTrue(
            _invalid_env_context_errors({"jobs": {"b": {"env": {"BAD": "${{ format('}} {0}', runner.temp) }}"}}}})
        )

    def test_macos_hosted_ci_excludes_coreml_hw_ai_gate_with_visible_notice(self):
        mac_steps = self.workflow["jobs"]["macos"]["steps"]
        for step in mac_steps:
            run_text = _non_comment_text(step.get("run", ""))
            self.assertNotRegex(
                run_text,
                r"(?m)^\s*(?:bash\s+)?RawLabMac/tests/dualdn-api-package\.sh\b",
                f"hosted macOS step must not execute dualdn-api-package.sh: {step.get('name')}",
            )

        mac_build = next(s for s in mac_steps if "RawLabMac/build.sh" in s.get("run", ""))
        self.assertEqual(
            _strip_expr(mac_build["env"]["RAWLAB_CI_CHECKS"]),
            "needs.changes.outputs.checks",
        )
        full_app_calls = self._run_mac_build("all", "true", "arm64", checks="full")
        self.assertEqual([c for c in full_app_calls if c.startswith("ctest ") or "check_ctest_inventory.py" in c], [])
        full_arm_calls = self._run_mac_build("ctest", "true", "arm64", checks="full")
        self.assertIn("env RAWLAB_CORE_ONLY=1 bash RawLabMac/build.sh", full_arm_calls)
        self.assertEqual(len([c for c in full_arm_calls if c.startswith("ctest ")]), 1)
        full_inv = next(c for c in full_arm_calls if "check_ctest_inventory.py" in c)
        self.assertIn("--ai-enabled", full_inv)
        self.assertIn("--ai-package-enabled", full_inv)
        self.assertIn("--notice-log", full_inv)
        self.assertIn("build/ci/macos-ai-hardware-gate.log", full_inv)
        self.assertIn("--write-step-summary", full_inv)

        for label_case, suite, native_flag, arch, checks in (
            ("native-arm64", "all", "true", "arm64", "native"),
            ("full-x86_64", "intel", "true", "x86_64", "full"),
            ("models-ctest", "ctest", "false", "arm64", "models"),
        ):
            with self.subTest(case=label_case):
                calls = self._run_mac_build(suite, native_flag, arch, checks=checks)
                inv = next(c for c in calls if "check_ctest_inventory.py" in c)
                self.assertNotIn("--ai-enabled", inv)
                self.assertNotIn("--ai-package-enabled", inv)

        notice_steps = [
            step for step in mac_steps
            if "NOT APPLICABLE ON HOSTED MACOS" in step.get("run", "")
        ]
        self.assertEqual(len(notice_steps), 1, "expected one explicit macOS native Core ML notice step")
        notice_step = notice_steps[0]
        expr = _strip_expr(notice_step["if"])

        self.assertTrue(
            _gha_truthy(_eval_gha_expr(expr, {
                "_success": True,
                "needs": {"changes": {"outputs": {"checks": "native"}}},
                "matrix": {"arch": "arm64"},
            })),
            ("native", "arm64"),
        )
        for checks, arch in (
            ("full", "arm64"),
            ("native", "x86_64"),
            ("full", "x86_64"),
            ("models", "arm64"),
            ("build", "arm64"),
            ("contracts", "arm64"),
        ):
            ctx = {
                "_success": True,
                "needs": {"changes": {"outputs": {"checks": checks}}},
                "matrix": {"arch": arch},
            }
            self.assertFalse(_gha_truthy(_eval_gha_expr(expr, ctx)), (checks, arch))

        with tempfile.TemporaryDirectory() as tmp:
            summary = Path(tmp) / "summary.md"
            res = subprocess.run(
                ["bash", "--noprofile", "--norc", "-euo", "pipefail", "-c", notice_step["run"]],
                cwd=tmp,
                env={**os.environ, "GITHUB_STEP_SUMMARY": str(summary)},
                capture_output=True,
                text=True,
                check=True,
            )
            log_file = Path(tmp) / "build/ci/macos-ai-hardware-gate.log"
            self.assertTrue(log_file.is_file())
            log_text = log_file.read_text(encoding="utf-8")
            summary_text = summary.read_text(encoding="utf-8")
            for label, content in (("stdout", res.stdout), ("log", log_text), ("summary", summary_text)):
                for test_name in ("ai_session_memory", "dualdn_native", "dualdn_api", "dualdn_api_disabled"):
                    self.assertIn(test_name, content, f"{label} missing {test_name}")
                self.assertIn("RawLabMac/tests/dualdn-api-package.sh", content, label)
                self.assertRegex(content.lower(), r"not applicable on hosted", label)
                self.assertNotIn("native/full", content, f"{label} must accurately describe native, not conflate native/full")
                self.assertNotRegex(content, r"(?m)^SKIP\b", f"{label} must not emit line-leading SKIP")

    def test_macos_native_notice_step_self_hosted_wording(self):
        mac_steps = self.workflow["jobs"]["macos"]["steps"]
        notice_step = next(
            step for step in mac_steps
            if "NOT APPLICABLE ON HOSTED MACOS" in step.get("run", "")
        )
        self.assertEqual(notice_step.get("env"), {"CI_RUNNER_ENVIRONMENT": "${{ runner.environment }}"})
        with tempfile.TemporaryDirectory() as tmp:
            summary = Path(tmp) / "summary.md"
            res = subprocess.run(
                ["bash", "--noprofile", "--norc", "-euo", "pipefail", "-c", notice_step["run"]],
                cwd=tmp,
                env={
                    **os.environ,
                    "CI_RUNNER_ENVIRONMENT": "self-hosted",
                    "GITHUB_STEP_SUMMARY": str(summary),
                },
                capture_output=True,
                text=True,
                check=True,
            )
            log_text = (Path(tmp) / "build/ci/macos-ai-hardware-gate.log").read_text(encoding="utf-8")
            summary_text = summary.read_text(encoding="utf-8")
            for label, content in (("stdout", res.stdout), ("log", log_text), ("summary", summary_text)):
                for test_name in ("ai_session_memory", "dualdn_native", "dualdn_api", "dualdn_api_disabled"):
                    self.assertIn(test_name, content, f"{label} missing {test_name}")
                self.assertIn("RawLabMac/tests/dualdn-api-package.sh", content, label)
                self.assertRegex(content.lower(), r"not applicable on local", label)
                self.assertNotRegex(content.lower(), r"hosted macos|hosted machines|no physical apple silicon gpu", label)
                self.assertNotIn("托管机器", content, label)
                self.assertNotRegex(content, r"(?m)^SKIP\b", f"{label} must not emit line-leading SKIP")

    def test_macos_coreml_hardware_gate_script_runs_exact_three_and_refuses_no_gpu(self):
        script = ROOT / "RawLabMac/tests/dualdn-api-package.sh"
        script_text = script.read_text(encoding="utf-8")
        self.assertIn('PATH="$PATH:/usr/sbin"', script_text)
        self.assertNotIn("|| echo 0", script_text)
        self.assertNotIn("RAWLAB_HARDWARE_GATE", script_text)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ort_dir = root / "ort"
            model_dir = root / "model"
            ort_dir.mkdir()
            model_dir.mkdir()
            (model_dir / "manifest.json").write_text("{}", encoding="utf-8")
            calls_log = root / "calls.log"
            build_dir = root / "build-ai"

            def run_gate(
                arch: str,
                hv_vmm: str | None,
                ctest_mode: str,
                extra_env: dict[str, str] | None = None,
            ) -> subprocess.CompletedProcess[str]:
                bin_dir = root / f"bin-{arch}-{hv_vmm}-{ctest_mode}-{len(list(root.glob('bin-*')))}"
                bin_dir.mkdir(exist_ok=True)
                (bin_dir / "uname").write_text(f"#!/bin/bash\necho '{arch}'\n", encoding="utf-8")
                sysctl_stub = bin_dir / "sysctl"
                if hv_vmm is None:
                    sysctl_stub.write_text("#!/bin/bash\nexit 1\n", encoding="utf-8")
                else:
                    sysctl_stub.write_text(f"#!/bin/bash\nprintf '%s\\n' '{hv_vmm}'\n", encoding="utf-8")
                (bin_dir / "xcode-select").write_text("#!/bin/bash\necho /Applications/Xcode.app/Contents/Developer\n", encoding="utf-8")
                (bin_dir / "cmake").write_text(
                    f'#!/bin/bash\nprintf "cmake %s\\n" "$*" >> "{calls_log}"\nexit 0\n',
                    encoding="utf-8",
                )
                if ctest_mode == "pass":
                    junit_body = (
                        '<testsuite name="ctest">'
                        '<testcase name="ai_session_memory" status="run"/>'
                        '<testcase name="dualdn_native" status="run"/>'
                        '<testcase name="dualdn_api" status="run"/>'
                        '</testsuite>'
                    )
                    ctest_out = (
                        "PASS Bayer RGB cache-miss prepare executed on hardware GPU\\n"
                        "PASS AI session residency release, prepare cleanup, 16.77MP Bayer peak RSS, and Bayer RGB cache-miss prepare\\n"
                        "PASS native float32 Core ML, tensor validation, GPU-only Auto and Force failure\\n"
                        "PASS Saving-phase cancellation publishes no final AI cache\\n"
                    )
                elif ctest_mode == "skipped_native":
                    junit_body = (
                        '<testsuite name="ctest">'
                        '<testcase name="ai_session_memory" status="run"/>'
                        '<testcase name="dualdn_native" status="notrun"><skipped message="SKIP_RETURN_CODE=77"/></testcase>'
                        '<testcase name="dualdn_api" status="run"/>'
                        '</testsuite>'
                    )
                    ctest_out = (
                        "PASS Bayer RGB cache-miss prepare executed on hardware GPU\\n"
                        "SKIP native Core ML resources or Apple Silicon GPU unavailable\\n"
                        "PASS Saving-phase cancellation publishes no final AI cache\\n"
                    )
                elif ctest_mode == "no_gpu_api":
                    junit_body = (
                        '<testsuite name="ctest">'
                        '<testcase name="ai_session_memory" status="run"/>'
                        '<testcase name="dualdn_native" status="run"/>'
                        '<testcase name="dualdn_api" status="run"/>'
                        '</testsuite>'
                    )
                    ctest_out = (
                        "PASS Bayer RGB cache-miss prepare executed on hardware GPU\\n"
                        "PASS native float32 Core ML\\n"
                        "PASS unavailable GPU rejected; hardware inference NOT REACHED\\n"
                    )
                elif ctest_mode == "no_gpu_memory":
                    junit_body = (
                        '<testsuite name="ctest">'
                        '<testcase name="ai_session_memory" status="run"/>'
                        '<testcase name="dualdn_native" status="run"/>'
                        '<testcase name="dualdn_api" status="run"/>'
                        '</testsuite>'
                    )
                    ctest_out = (
                        "PASS AI session residency release, prepare cleanup, 16.77MP Bayer peak RSS, and Bayer RGB cache-miss prepare\\n"
                        "PASS native float32 Core ML\\n"
                        "PASS Saving-phase cancellation publishes no final AI cache\\n"
                    )
                elif ctest_mode == "missing_one":
                    junit_body = (
                        '<testsuite name="ctest">'
                        '<testcase name="dualdn_api" status="run"/>'
                        '</testsuite>'
                    )
                    ctest_out = (
                        "PASS Bayer RGB cache-miss prepare executed on hardware GPU\\n"
                        "PASS native float32 Core ML\\n"
                        "PASS Saving-phase cancellation publishes no final AI cache\\n"
                    )
                else:
                    raise ValueError(ctest_mode)

                (bin_dir / "ctest").write_text(
                    "#!/bin/bash\nset -euo pipefail\n"
                    f'printf "ctest %s\\n" "$*" >> "{calls_log}"\n'
                    'junit=""\n'
                    'while [ "$#" -gt 0 ]; do\n'
                    '  if [ "$1" = "--output-junit" ]; then junit="$2"; shift 2; else shift; fi\n'
                    'done\n'
                    f'if [ -n "$junit" ]; then printf %s \'{junit_body}\' > "$junit"; fi\n'
                    f'printf "{ctest_out}"\n',
                    encoding="utf-8",
                )
                for p in bin_dir.iterdir():
                    p.chmod(0o755)

                calls_log.write_text("", encoding="utf-8")
                env = {
                    **{k: v for k, v in os.environ.items() if k != "RAWLAB_ARCH"},
                    "PATH": f"{bin_dir}:{os.environ['PATH']}",
                    "RAWLAB_ONNXRUNTIME_ROOT": str(ort_dir),
                    "RAWLAB_DUALDN_MODEL_DIR": str(model_dir),
                }
                if extra_env:
                    env.update(extra_env)
                return subprocess.run(
                    ["bash", str(script), str(build_dir)],
                    env=env,
                    capture_output=True,
                    text=True,
                )

            res_x86 = run_gate("x86_64", "0", "pass")
            self.assertNotEqual(res_x86.returncode, 0)
            self.assertIn("arm64", res_x86.stderr)

            res_ambient_arch = run_gate("arm64", "0", "pass", extra_env={"RAWLAB_ARCH": "x86_64"})
            self.assertNotEqual(res_ambient_arch.returncode, 0)
            self.assertIn("RAWLAB_ARCH=arm64", res_ambient_arch.stderr)

            res_vm = run_gate("arm64", "1", "pass")
            self.assertNotEqual(res_vm.returncode, 0)
            self.assertIn("kern.hv_vmm_present=0", res_vm.stderr)
            res_sysctl_err = run_gate("arm64", None, "pass")
            self.assertNotEqual(res_sysctl_err.returncode, 0)
            res_sysctl_empty = run_gate("arm64", "", "pass")
            self.assertNotEqual(res_sysctl_empty.returncode, 0)

            res_skip = run_gate("arm64", "0", "skipped_native")
            self.assertNotEqual(res_skip.returncode, 0)
            self.assertIn("skipped", res_skip.stderr)

            res_nogpu = run_gate("arm64", "0", "no_gpu_api")
            self.assertNotEqual(res_nogpu.returncode, 0)
            self.assertIn("hardware inference NOT REACHED", res_nogpu.stderr)

            res_nogpu_mem = run_gate("arm64", "0", "no_gpu_memory")
            self.assertNotEqual(res_nogpu_mem.returncode, 0)
            self.assertIn("ai_session_memory", res_nogpu_mem.stderr)

            res_missing = run_gate("arm64", "0", "missing_one")
            self.assertNotEqual(res_missing.returncode, 0)
            self.assertIn("missing=", res_missing.stderr)

            res_ok = run_gate("arm64", "0", "pass", extra_env={"CTEST_PARALLEL_LEVEL": "8"})
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            self.assertIn("PASS: Apple Silicon Core ML hardware gate (3/3:", res_ok.stdout)
            recorded = calls_log.read_text(encoding="utf-8")
            self.assertIn("--target ai_session_memory_tests dualdn_native_tests dualdn_api_tests", recorded)
            self.assertIn("--parallel 1", recorded)
            self.assertIn("-R ^(ai_session_memory|dualdn_native|dualdn_api)$", recorded)
            self.assertIn("--no-tests=error", recorded)

    def test_windows_local_warm_build_tree_and_exiftool_cache_contracts(self):
        for job_name, build_marker, expected_scope, expect_x3f in (
            (
                "windows",
                "RawLabWindows/build.ps1",
                "windows-${{ needs.changes.outputs.checks == 'full' && 'full' || 'default' }}",
                False,
            ),
            ("windows-batch-selection", "RawLabWindows/native", "windows-batch-selection", True),
        ):
            with self.subTest(job=job_name):
                steps = self.workflow["jobs"][job_name]["steps"]
                checkout = steps[0]
                self.assertTrue(checkout["uses"].startswith("actions/checkout@"))
                clean_expr = _strip_expr(checkout["with"].get("clean", ""))
                self.assertTrue(clean_expr, f"{job_name} checkout must declare clean expression")
                hosted_warm = {"runner": {"environment": "github-hosted"}, "needs": {"changes": {"outputs": {"cold": "false"}}}}
                local_warm = {"runner": {"environment": "self-hosted"}, "needs": {"changes": {"outputs": {"cold": "false"}}}}
                local_cold = {"runner": {"environment": "self-hosted"}, "needs": {"changes": {"outputs": {"cold": "true"}}}}
                self.assertTrue(_gha_truthy(_eval_gha_expr(clean_expr, hosted_warm)))
                self.assertTrue(_gha_truthy(_eval_gha_expr(clean_expr, local_cold)))
                self.assertFalse(_gha_truthy(_eval_gha_expr(clean_expr, local_warm)))

                clean_step = steps[1]
                self.assertIn("git -c core.longpaths=true clean -ffdx -e /build/windows-native/", clean_step.get("run", ""))
                clean_if = _strip_expr(clean_step.get("if", ""))
                self.assertFalse(_gha_truthy(_eval_gha_expr(clean_if, hosted_warm)))
                self.assertFalse(_gha_truthy(_eval_gha_expr(clean_if, local_cold)))
                self.assertTrue(_gha_truthy(_eval_gha_expr(clean_if, local_warm)))

                native_local = next(s for s in steps if s.get("id") == "native-local")
                self.assertIn(f"--warm-dir build/windows-native --warm-scope {expected_scope}", native_local["run"])
                if expect_x3f:
                    x3f_local = next(s for s in steps if s.get("id") == "x3f-rust-local")
                    self.assertIn(f"--warm-dir build/windows-native --warm-scope {expected_scope}", x3f_local["run"])

                build_idx = next(i for i, s in enumerate(steps) if build_marker in s.get("run", ""))
                stamp_steps = [
                    (i, s) for i, s in enumerate(steps)
                    if "local_windows_cache.py stamp" in s.get("run", "")
                ]
                self.assertEqual(len(stamp_steps), 1)
                stamp_idx, stamp_step = stamp_steps[0]
                self.assertGreater(stamp_idx, build_idx)
                self.assertIn(f"--warm-dir build/windows-native --warm-scope {expected_scope}", stamp_step["run"])
                if expect_x3f:
                    self.assertIn("--bucket x3f-rust", stamp_step["run"])
                stamp_if = _strip_expr(stamp_step.get("if", ""))
                for forbidden in ("always()", "failure()", "cancelled()"):
                    self.assertNotIn(forbidden, stamp_if)
                base_stamp_ctx = {
                    "_success": True,
                    "runner": {"environment": "self-hosted"},
                    "needs": {"changes": {"outputs": {"cold": "false", "build": "true"}}},
                    "github": {
                        "repository": "dancancer/RawLab",
                        "event_name": "pull_request",
                        "event": {"pull_request": {"head": {"repo": {"full_name": "dancancer/RawLab"}}}},
                    },
                }
                self.assertTrue(_gha_truthy(_eval_gha_expr(stamp_if, base_stamp_ctx)))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {**base_stamp_ctx, "_success": False})))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {**base_stamp_ctx, "runner": {"environment": "github-hosted"}})))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {**base_stamp_ctx, "needs": {"changes": {"outputs": {"cold": "true", "build": "true"}}}})))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {
                    **base_stamp_ctx,
                    "github": {
                        "repository": "dancancer/RawLab",
                        "event_name": "pull_request",
                        "event": {"pull_request": {"head": {"repo": {"full_name": "contributor/RawLab"}}}},
                    },
                })))
                if job_name == "windows":
                    self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {**base_stamp_ctx, "needs": {"changes": {"outputs": {"cold": "false", "build": "false"}}}})))
                    d3d11_steps = [s for s in steps if "RawLabWindows/tests/native/d3d11" in s.get("run", "")]
                    self.assertEqual(len(d3d11_steps), 2)
                    for d3d11_step in d3d11_steps:
                        self.assertIn("-DRAWLAB_DNG_SOURCE_DIR=", d3d11_step["run"])

        exif_script = (ROOT / "RawLabWindows/scripts/build-exiftool.ps1").read_bytes()
        self.assertTrue(all(b <= 127 for b in exif_script), "build-exiftool.ps1 must stay ASCII-safe for PS 5.1")
        exif_text = exif_script.decode("ascii")
        self.assertIn("RAWLAB_SOURCE_ARCHIVE_CACHE", exif_text)
        self.assertIn("-TimeoutSec 60", exif_text)
        self.assertIn("FileShare]::None", exif_text)

    def test_apple_local_caches_and_warm_build_tree_contracts(self):
        shared_clean = "git clean -ffdx -e /build/macos-deps/ -e /build/lensfun/ -e /lutools/build-macos/ -e /lutools/build-ios-libraw/"
        for job_name, expected_bucket, build_marker in (
            ("macos", "macos-native", "RawLabMac/build.sh"),
            ("ios", "ios-native", "build-framework.sh"),
        ):
            with self.subTest(job=job_name):
                steps = self.workflow["jobs"][job_name]["steps"]
                checkout = steps[0]
                self.assertTrue(checkout["uses"].startswith("actions/checkout@"))
                clean_expr = _strip_expr(checkout["with"].get("clean", ""))
                hosted_warm = {"runner": {"environment": "github-hosted"}, "needs": {"changes": {"outputs": {"cold": "false"}}}}
                local_warm = {"runner": {"environment": "self-hosted"}, "needs": {"changes": {"outputs": {"cold": "false"}}}}
                local_cold = {"runner": {"environment": "self-hosted"}, "needs": {"changes": {"outputs": {"cold": "true"}}}}
                self.assertTrue(_gha_truthy(_eval_gha_expr(clean_expr, hosted_warm)))
                self.assertTrue(_gha_truthy(_eval_gha_expr(clean_expr, local_cold)))
                self.assertFalse(_gha_truthy(_eval_gha_expr(clean_expr, local_warm)))

                clean_idx, clean_step = next(
                    (i, s) for i, s in enumerate(steps)
                    if s.get("name") == "Clean untracked workspace files outside warm build tree"
                )
                self.assertGreater(clean_idx, 0)
                self.assertEqual(clean_step.get("run", "").strip(), shared_clean)
                clean_if = _strip_expr(clean_step.get("if", ""))
                self.assertFalse(_gha_truthy(_eval_gha_expr(clean_if, hosted_warm)))
                self.assertFalse(_gha_truthy(_eval_gha_expr(clean_if, local_cold)))
                self.assertTrue(_gha_truthy(_eval_gha_expr(clean_if, local_warm)))

                cfg_idx, cfg_step = next(
                    (i, s) for i, s in enumerate(steps)
                    if s.get("name") == "Configure Apple local cache paths"
                )
                prepare_idx = next(i for i, s in enumerate(steps) if "scripts/assets/prepare.py" in s.get("run", ""))
                self.assertLess(clean_idx, prepare_idx)
                self.assertLess(cfg_idx, prepare_idx)
                self.assertEqual(_strip_expr(cfg_step.get("if", "")), "runner.environment == 'self-hosted'")
                if job_name == "macos":
                    self.assertIn("hashFiles('RawLabMac/scripts/prepare-sparkle.sh')", cfg_step.get("env", {}).get("SPARKLE_KEY", ""))

                if shutil.which("bash") and os.name != "nt":
                    with tempfile.TemporaryDirectory() as tmp:
                        root = Path(tmp)
                        slot_dir = root / "slot1"
                        slot_dir.mkdir()
                        link_dir = root / "slot_link"
                        os.symlink(slot_dir, link_dir)
                        gh_env = root / "gh_env"
                        gh_env.write_text("", encoding="utf-8")
                        base_env = {"PATH": "/usr/bin:/bin", "GITHUB_ENV": str(gh_env)}
                        if job_name == "macos":
                            base_env["SPARKLE_KEY"] = "deadbeef1234"
                        res_ok = subprocess.run(
                            ["bash", "-eo", "pipefail", "-c", cfg_step["run"]],
                            env={**base_env, "RAWLAB_LOCAL_CACHE": str(slot_dir) + "/"},
                            capture_output=True, text=True, timeout=30,
                        )
                        self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
                        exported = dict(l.split("=", 1) for l in gh_env.read_text().splitlines() if "=" in l)
                        self.assertEqual(exported["RAWLAB_ASSET_CACHE"], str(slot_dir / "assets"))
                        self.assertEqual(exported["RAWLAB_APPLE_LOCAL_SOURCE_ARCHIVES"], str(slot_dir / "rawlab-deps"))
                        self.assertEqual(exported["RAWLAB_HDR_SOURCE_CACHE"], str(slot_dir))
                        self.assertEqual(exported["RAWLAB_RUM_CACHE"], str(slot_dir / "rum"))
                        self.assertEqual(exported["PIP_CACHE_DIR"], str(slot_dir / "pip"))
                        if job_name == "macos":
                            self.assertEqual(exported["RAWLAB_SOURCE_CACHE"], str(slot_dir / "macos-sources"))
                            self.assertEqual(exported["RAWLAB_SPARKLE_CACHE"], str(slot_dir / "sparkle/deadbeef1234"))
                            self.assertEqual(exported["RAWLAB_AI_SHARED_CACHE"], str(slot_dir / "ai"))
                        for bad_val in (None, "/", "rel/cache", str(root / "missing"), str(link_dir), str(link_dir) + "/"):
                            bad_env = dict(base_env)
                            if bad_val is not None:
                                bad_env["RAWLAB_LOCAL_CACHE"] = bad_val
                            res_bad = subprocess.run(
                                ["bash", "-eo", "pipefail", "-c", cfg_step["run"]],
                                env=bad_env, capture_output=True, text=True, timeout=30,
                            )
                            self.assertNotEqual(res_bad.returncode, 0, f"{job_name}: accepted bad RAWLAB_LOCAL_CACHE={bad_val!r}")
                            self.assertIn("::error::", res_bad.stdout + res_bad.stderr)

                for step in steps:
                    uses = step.get("uses", "")
                    if uses.startswith(("actions/cache/restore@", "actions/cache/save@")):
                        expr = _strip_expr(step.get("if", ""))
                        self.assertIn("runner.environment == 'github-hosted'", expr, f"{job_name}:{step.get('name')}")
                        local_ctx = {
                            "_success": True,
                            "runner": {"environment": "self-hosted"},
                            "needs": {"changes": {"outputs": {"build": "true", "checks": "full", "models": "true", "cold": "false"}}},
                            "matrix": {"arch": "arm64", "suite": "ctest"},
                            "github": {"repository": "dancancer/RawLab", "event_name": "push", "event": {}},
                            "steps": {
                                "assets-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
                                "cargo-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
                                "source-archives-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
                                "native-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
                                "swiftpm-cache": {"outcome": "success", "outputs": {"cache-hit": "false"}},
                            },
                        }
                        self.assertFalse(_gha_truthy(_eval_gha_expr(expr, local_ctx)), f"{job_name}:{step.get('name')} must skip self-hosted")

                build_idx = next(i for i, s in enumerate(steps) if build_marker in s.get("run", ""))
                self.assertIn("RAWLAB_APPLE_LOCAL_SOURCE_ARCHIVES", steps[build_idx]["run"])
                if job_name == "macos":
                    models_step = next(s for s in steps if "apple-models.sh macos" in s.get("run", ""))
                    self.assertIn('RAWLAB_BUILD_DIR="$PWD/build/ci/no-native-build"', models_step["run"])
                else:
                    build_run = steps[build_idx]["run"]
                    self.assertIn("sony2fuji.framework/Licenses", build_run)
                    self.assertIn("sony2fuji.framework/Headers", build_run)
                    self.assertLess(build_run.index("sony2fuji.framework/Licenses"), build_run.index("build-framework.sh"))

                native_local = next(s for s in steps if s.get("id") == "native-local")
                local_save = next(s for s in steps if "local_apple_cache.py save" in s.get("run", ""))
                stamp_steps = [(i, s) for i, s in enumerate(steps) if "local_apple_cache.py stamp" in s.get("run", "")]
                self.assertEqual(len(stamp_steps), 1)
                stamp_idx, stamp_step = stamp_steps[0]
                self.assertGreater(stamp_idx, build_idx)

                self.assertIn(f"--bucket {expected_bucket}", native_local["run"])
                self.assertIn(f"--bucket {expected_bucket}", local_save["run"])
                self.assertIn(f"--bucket {expected_bucket}", stamp_step["run"])
                self.assertIn("--sub-clear", native_local["run"])
                expected_x3f_expr = "${{ hashFiles('lutools/x3f-bridge/**', 'scripts/ci/prepare-rust.sh') }}"
                self.assertEqual(native_local["env"].get("X3F_KEY"), expected_x3f_expr)
                self.assertEqual(stamp_step["env"].get("X3F_KEY"), expected_x3f_expr)
                self.assertEqual(native_local["env"].get("WARM_SCOPE"), stamp_step["env"].get("WARM_SCOPE"))
                for flag in ("--warm-dir", "--warm-sentinel", "--warm-scope"):
                    restore_flags = re.findall(rf"{flag}\s+\S+", native_local["run"])
                    stamp_flags = re.findall(rf"{flag}\s+\S+", stamp_step["run"])
                    self.assertTrue(restore_flags, f"{job_name}: missing {flag}")
                    self.assertEqual(restore_flags, stamp_flags, f"{job_name}: restore/stamp {flag} mismatch")

                stamp_if = _strip_expr(stamp_step.get("if", ""))
                for forbidden in ("always()", "failure()", "cancelled()"):
                    self.assertNotIn(forbidden, stamp_if)
                base_stamp_ctx = {
                    "_success": True,
                    "runner": {"environment": "self-hosted"},
                    "needs": {"changes": {"outputs": {"cold": "false", "build": "true"}}},
                    "matrix": {"suite": "all"},
                    "github": {
                        "repository": "dancancer/RawLab",
                        "event_name": "pull_request",
                        "event": {"pull_request": {"head": {"repo": {"full_name": "dancancer/RawLab"}}}},
                    },
                }
                self.assertTrue(_gha_truthy(_eval_gha_expr(stamp_if, base_stamp_ctx)))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {**base_stamp_ctx, "_success": False})))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {**base_stamp_ctx, "runner": {"environment": "github-hosted"}})))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {**base_stamp_ctx, "needs": {"changes": {"outputs": {"cold": "true", "build": "true"}}}})))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {**base_stamp_ctx, "needs": {"changes": {"outputs": {"cold": "false", "build": "false"}}}})))
                if job_name == "macos":
                    self.assertTrue(_gha_truthy(_eval_gha_expr(stamp_if, {
                        **base_stamp_ctx,
                        "needs": {"changes": {"outputs": {"cold": "false", "build": "false"}}},
                        "matrix": {"suite": "ctest"},
                    })))
                self.assertFalse(_gha_truthy(_eval_gha_expr(stamp_if, {
                    **base_stamp_ctx,
                    "github": {
                        "repository": "dancancer/RawLab",
                        "event_name": "pull_request",
                        "event": {"pull_request": {"head": {"repo": {"full_name": "contributor/RawLab"}}}},
                    },
                })))

    def test_contracts_checkout_fetches_parent_history_and_runs_pytest(self):
        contracts = self.workflow["jobs"]["contracts"]
        steps = contracts["steps"]
        checkout = steps[0]
        self.assertTrue(checkout["uses"].startswith("actions/checkout@"))
        fetch_depth = int(checkout["with"].get("fetch-depth", 1))
        self.assertGreaterEqual(fetch_depth, 2, "contracts job needs fetch-depth >= 2 for R-GOV-1 diff base")
        combined_run = "\n".join(step.get("run", "") for step in steps)
        self.assertIn("python -m pytest -v", combined_run)
        self.assertTrue((ROOT / "scripts/ci/test_contract_monotonicity.py").is_file())

    @unittest.skipUnless(shutil.which("bash") and os.name != "nt", "POSIX bash")
    def test_macos_build_shares_swiftpm_cache_and_bounds_ctest_parallelism(self):
        step = next(s for s in self.workflow["jobs"]["macos"]["steps"] if "RawLabMac/build.sh" in s.get("run", ""))
        stubs = "".join(f'{name}() {{ printf "%s\\n" "{name} $*" >> "$CALLS"; }}\n'
                        for name in ("git", "sw_vers", "xcodebuild", "sysctl", "python", "env", "swift", "ctest",
                                     "vm_stat"))
        stubs += (
            'bash() { printf "bash %s|cache=%s|prebuilt=%s\\n" "$*" "${RAWLAB_SWIFTPM_CACHE:-}" '
            '"${RAWLAB_SWIFTPM_PREBUILT_MACOS:-}" >> "$CALLS"; }\n'
            'xcode-select() { echo /dev; }\nxcrun() { echo /sdk; }\n'
        )
        for suite, arch, jobs, expected_parallel in (
            ("all", "arm64", "2", "2"),
            ("intel", "x86_64", "4", "4"),
            ("ctest", "arm64", "6", "4"),
            ("agent", "x86_64", "4", None),
        ):
            with self.subTest(suite=suite, arch=arch, jobs=jobs), tempfile.TemporaryDirectory() as directory:
                calls = Path(directory, "calls")
                subprocess.run(
                    ["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c", stubs + step["run"]],
                    cwd=directory, check=True, capture_output=True, text=True,
                    env={
                        **{k: v for k, v in os.environ.items() if k not in ("RAWLAB_SWIFTPM_CACHE", "RAWLAB_SWIFTPM_PREBUILT_MACOS")},
                        "CALLS": str(calls),
                        "RAWLAB_MAC_SUITE": suite,
                        "RAWLAB_CI_NATIVE": "true" if suite != "ctest" else "false",
                        "RAWLAB_ARCH": arch,
                        "RAWLAB_CI_CHECKS": "native" if suite == "agent" else "full",
                        "RAWLAB_CI_SWIFTPM_CACHE": ".cache/ci/swiftpm",
                        "JOBS": jobs,
                        "CI_RUNNER_ENVIRONMENT": "github-hosted",
                    },
                )
                recorded = calls.read_text().splitlines()
                expected_deps = str(Path(directory).resolve() / ".cache/ci/swiftpm/deps")
                if suite == "ctest":
                    self.assertIn("env RAWLAB_CORE_ONLY=1 bash RawLabMac/build.sh", recorded)
                    self.assertFalse(Path(directory, ".cache/ci/swiftpm/deps").exists())
                else:
                    build_line = next(line for line in recorded if line.startswith("bash RawLabMac/build.sh|"))
                    self.assertEqual(build_line, f"bash RawLabMac/build.sh|cache={expected_deps}|prebuilt=")
                    downstream = [line for line in recorded if line.startswith("bash RawLabMac/tests/")]
                    self.assertTrue(downstream, recorded)
                    for line in downstream:
                        self.assertIn(f"|cache={expected_deps}|prebuilt=1", line)
                ctests = [line for line in recorded if line.startswith("ctest ")]
                if expected_parallel is None or (suite == "all" and arch == "arm64"):
                    self.assertEqual(ctests, [])
                else:
                    self.assertEqual(len(ctests), 1)
                    self.assertIn(f"--parallel {expected_parallel}", ctests[0])

    @unittest.skipUnless(shutil.which("bash") and os.name != "nt", "POSIX bash")
    def test_ios_build_framework_bounds_slice_jobs_when_parallel_slices_enabled(self):
        script_text = (ROOT / "lutools/platform/ios/build-framework.sh").read_text(encoding="utf-8")
        self.assertIn('cmake --build "$core" --config Release --target sony2fuji -j "$SLICE_JOBS"', script_text)
        start = script_text.index('JOBS="${JOBS:-6}"')
        end = script_text.index('export DEVELOPER_DIR=', start)
        snippet = script_text[start:end]
        for jobs, parallel, expected in (
            ("6", "1", "2"),
            ("9", "1", "3"),
            ("3", "1", "2"),
            ("2", "1", "2"),
            ("08", "1", "08"),
            ("6", "0", "6"),
        ):
            with self.subTest(jobs=jobs, parallel=parallel):
                res = subprocess.run(
                    ["/bin/bash", "-euo", "pipefail", "-c", snippet + '\nprintf "%s" "$SLICE_JOBS"'],
                    env={"PATH": "/usr/bin:/bin", "JOBS": jobs, "RAWLAB_IOS_PARALLEL_SLICES": parallel},
                    capture_output=True, text=True, check=True,
                )
                self.assertEqual(res.stdout, expected)
                self.assertEqual(res.stderr, "")


if __name__ == "__main__":
    unittest.main()
