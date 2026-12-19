"""Choose the platform checks a CI event runs, then require every chosen check to pass."""
import argparse
import functools
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile

_CI_DIR = str(Path(__file__).resolve().parent)
if _CI_DIR not in sys.path:
    sys.path.insert(0, _CI_DIR)

from high_risk_paths import D3D11_SHADER_DIRECTORIES  # noqa: E402


PLATFORMS = ("macos", "windows", "android", "ios")
CHECK_GROUPS = ("contracts", "models", "build", "native", "full")
# Pure docs, bookkeeping, experiments, and standalone tools covered by `contracts` only.
# Unclassified root/misc paths also default to `set()` (`contracts` only) rather than all 4 platforms.
DOC_PREFIXES = (
    "docs/",
    ".impeccable/",
    "experiments/",
    "tools/camera-transfer/",
    # `contracts` runs `tools/mcp/tests` on every PR (skipping `test_real_cli.py` when
    # `RAWLAB_MCP_CLI` is unset); `macos` `native`/`full` and release/hotfix PRs (which
    # run every platform via `is_release_pull_request()`) cover `mcp-cli-parity`.
    "tools/mcp/",
    ".github/ISSUE_TEMPLATE/",
)
DOC_FILES = {
    "README.md",
    "CHANGELOG.md",
    "DESIGN.md",
    "PRODUCT.md",
    ".gitignore",
    ".dsh-kanban.json",
    ".github/PULL_REQUEST_TEMPLATE.md",
    # Governs Python test discovery in `contracts` only; platform jobs do not consume it.
    "pyproject.toml",
}
DOC_NAMES = {"AGENTS.md", "CLAUDE.md"}
# Clients package these notices/schemas even though they live under doc-like paths.
PACKAGED_DOCS = {"docs/reference/licensing.md", "lutools/third_party/nikon_he/README.md"}
IOS_PACKAGED_DOCS = {"lutools/platform/ios/ThirdPartyNotices.md"}
# Mac artwork, recipes and licenses are packaged by every client; iOS compiles one Mac test fixture
# and sources the shared AX gate (RawLab/tests/ios-reset-entry-ui.sh) from a Mac path.
SHARED_MAC_PREFIXES = ("RawLabMac/Resources/",)
MAC_AND_IOS_FILES = {"RawLabMac/tests/DCPTestFixtures.swift", "RawLabMac/tests/ax-gate.sh", "Package.swift"}
APPLE_SHARED_PREFIXES = ("tests/RawLabKitTests/",)
CLIENT_DIRECTORIES = {"RawLab/": "ios", "RawLabMac/": "macos",
                      "RawLabWindows/": "windows", "RawLabAndroid/": "android"}
CLIENT_FILES = {"global.json": "windows"}
SHARED_PREFIXES = ("lutools/", "Shared/", "scripts/", "tests/", ".github/workflows/")
SHARED_FILES = {".gitattributes", "LICENSE", "LICENSE-ALIYUN-RUM-EXCEPTION", "LICENSE-RAWLAB-ANALOG-EXCEPTION", ".github/actionlint.yaml"}
# Inputs of the core CTest row outside lutools/: looks and externalized assets the tests read,
# CTest drivers and their Python requirements, the row's Rust and dependency-cache helpers, and
# the scripts RawLabMac/build.sh runs up to the core build (RAWLAB_CORE_ONLY skips the Sparkle and
# usage-SDK preparation). lutools/platform/ios/ is iOS framework glue; the iOS job covers it.
CORE_INPUT_FILES = {
    "Shared/assets-manifest.json", "scripts/assets/prepare.py", "scripts/ci/test_abi_layout.py",
    # hdr_display_mapping checks these Metal parity goldens bit-exact against the core.
    "Shared/fixtures/hdr-display-goldens-v1.json",
    "scripts/ci/check_ctest_inventory.py", "scripts/ci/requirements.txt", "scripts/ci/apple-sdk-env.sh",
    "scripts/ci/prepare-rust.sh", "scripts/ci/native_cache.py",
    "RawLabMac/build.sh", "RawLabMac/scripts/build-env.sh", "RawLabMac/scripts/release-config.sh",
    "RawLabMac/scripts/build-dependencies.sh", "RawLabMac/scripts/build-chroma-dependency.sh",
    "RawLabMac/scripts/build-wavelet-dependency.sh", "RawLabMac/scripts/build-tiff-dependency.sh",
    "RawLabMac/scripts/build-lens-dependency.sh",
}
CORE_INPUT_PREFIXES = ("Shared/BundledLooks/",)
CORE_EXCLUDED_PREFIXES = ("lutools/platform/ios/",)
# Trees that RawLabWindows/tests/native/d3d11/CMakeLists.txt compiles or includes from, plus the
# project's own directory. Deliberately whole trees: a file list would go stale with every include.
D3D11_BUILD_INPUT_PREFIXES = (
    "RawLabWindows/tests/native/d3d11/",
    "lutools/src/base/",
    "lutools/src/platform/",
    "lutools/src/codecs/",
    "lutools/src/domain/",
    "lutools/src/backends/cpu_hwy/",
    "lutools/src/pipeline/",
    "lutools/src/ffi/",
    "lutools/src/backends/gpu/",
    "lutools/include/",
    "lutools/third_party/nlohmann/",
    # d3d11_shader_tests.cpp cold-compiles the Analog kernels from analog/gpu/d3d11_analog_shaders.h.
    "lutools/src/analog/gpu/",
)
D3D11_BUILD_INPUT_FILES = {"lutools/tests/d3d11_shader_tests.cpp"}
# Shader sources whose D3D11 compile time and size the `d3d11_shader` CTest guards (#900).
# D3D11_SHADER_DIRECTORIES is imported from scripts/ci/high_risk_paths.py (SSOT).
D3D11_SHADER_TEST = "lutools/tests/d3d11_shader_tests.cpp"
D3D11_SHADER_FILES = {D3D11_SHADER_TEST}
# Where the d3d11_shader target finds a quoted include after the including file's own directory
# (lutools/CMakeLists.txt: the directory's include_directories and the target's INCLUDES src).
D3D11_SHADER_INCLUDE_DIRS = ("lutools/include", "lutools/src")
ROOT = Path(__file__).resolve().parents[2]
# Job names in ci.yml. A description-edit run names its selection job EDIT_JOB, so a later
# edit run can tell automatic runs (which select checks) from earlier edit runs.
SELECT_JOB = "Select affected platforms"
EDIT_JOB = "Reuse the CI result of this head"
RESULT_JOB = "CI result"
# The iOS job's hosted label; the selector emits it (or a local label) as `ios_runner`.
IOS_HOSTED_RUNNER = "xcode-27"
# Local (self-hosted) runner pools, switched on per pool by the repository variable
# RAWLAB_LOCAL_RUNNERS (a comma list). A routed job asks for exactly one label that is unique to
# this run, `rawlab-<pool>-<run id>`, and the JIT dispatcher (scripts/ci/jit_dispatch.py) registers
# a single-job runner for that label only after GitHub's own run metadata shows a trusted run.
# Generic labels (self-hosted, rawlab-apple, ...) are never requested. docs/process/ci.md.
LOCAL_RUNNERS_VARIABLE = "RAWLAB_LOCAL_RUNNERS"
# Phase 1 pools: apple serves the arm64 macOS rows and iOS, windows the Windows and batch-selection
# jobs. Android (the linux pool) stays hosted: the LAN intercepts the TLS of the github.com
# downloads its CMake 3.22 FetchContent needs, so it has no local route yet.
LOCAL_POOLS = ("apple", "windows")
LOCAL_LABEL = re.compile(r"^rawlab-(apple|windows|linux)-([1-9][0-9]{0,19})$")
# Events whose workflow and code come from this repository. A pull request also needs a head in
# this repository and must not be a draft; everything else keeps today's hosted routing.
LOCAL_TRUSTED_EVENTS = ("push", "pull_request", "workflow_dispatch", "schedule")
# The (mode, checks) groups that may use local pools, each with the jobs it may move there: the one
# rule both the choice and the CI result check read. Phase 1: the ordinary automatic models run
# moves its arm64 macOS rows, iOS and Windows. Phase 2 step 1: the automatic full gate (a trusted
# release or hotfix pull request, which reuses an exact native dependency cache) moves only its two
# arm64 macOS rows, the app row and the CTest row; its Intel row, iOS and Windows stay hosted. Every
# manual group stays hosted, including the cold full gate (docs/process/ci.md, "Phase 2").
LOCAL_ROUTED_JOBS = {
    ("automatic", "models"): frozenset({"macos", "ios", "windows"}),
    ("automatic", "full"): frozenset({"macos"}),
}
LOCAL_ROUTABLE_GROUPS = frozenset(LOCAL_ROUTED_JOBS)
# Groups that also need their own word in RAWLAB_LOCAL_RUNNERS next to the pool, `<pool>-<word>`
# (for example `apple,apple-full`), so the owner can switch them off alone.
LOCAL_GROUP_SWITCHES = {("automatic", "full"): "full"}
# The jobs each pool can serve; the macOS job sends only its arm64 rows.
LOCAL_POOL_JOBS = {"apple": frozenset({"macos", "ios"}), "windows": frozenset({"windows"})}
# The Mac mini has 12 cores shared by up to three runner slots.
LOCAL_MACOS_JOBS = "6"
# A development push may reuse the platform checks of a pull_request run that verified the same
# git tree (tree_reference). Only that run knows the tree it tested (its merge commit is gone from
# the run API), so it publishes a record of it as an artifact named after the tree.
TREE_ARTIFACT_PREFIX = "ci-tested-tree-"
TREE_RECORD_FILE = "tested-tree.json"
TREE_RECORD_VERSION = 1
REUSE_REF = "refs/heads/development"
SUB_CHECKS = ("core_ctest", "d3d11_build", "d3d11_shader")
# Bounds of the push-side lookup: artifact pages listed, candidate runs examined, record size.
TREE_ARTIFACT_PAGES = 2
TREE_ARTIFACT_PAGE_SIZE = 20
TREE_CANDIDATES = 5
TREE_RECORD_BYTES = 64 * 1024
# Inputs of the exact-key caches (no restore-keys). Pull request runs read caches that development
# pushes saved, and a reused push saves none, so a push whose diff touches one runs in full. The
# native dependency keys hash native_cache.py's inputs plus each platform job of ci.yml and the
# macOS matrix; test_workflow.py keeps this list in step with ci.yml and native_cache.py.
CACHE_KEY_INPUTS = (
    ".github/workflows/ci.yml", "scripts/ci/affected_platforms.py",
    "Shared/assets-manifest.json", "lutools/x3f-bridge/**",
    "scripts/ci/native_cache.py", "scripts/ci/requirements.txt",
    "lutools/cmake/**/*.cmake", "lutools/cmake/**/CMakeLists.txt", "lutools/cmake/**/*.py",
    "lutools/cmake/**/*.json", "lutools/cmake/**/*.in", "lutools/cmake/**/*.inc",
    "lutools/third_party/rawspeed-camera-calibration.inc", "lutools/third_party/lensfun/*.*",
    "lutools/third_party/nikon_he/*", "lutools/third_party/libraw/*",
    "RawLabMac/build.sh", "RawLabMac/scripts/build*.sh", "RawLabWindows/build.ps1", "RawLabWindows/native/CMakeLists.txt",
    "RawLabAndroid/app/src/main/cpp/CMakeLists.txt", "RawLabAndroid/*.gradle.kts",
    "RawLabAndroid/app/build.gradle.kts", "RawLabAndroid/gradle.properties",
    "RawLabAndroid/gradle/wrapper/gradle-wrapper.properties", "lutools/platform/ios/build-framework.sh",
)


def _is_lutools_doc(path):
    if path in {"lutools/README.md", "lutools/PROJECT_SUMMARY.md"}:
        return True
    # Preserve `lutools/docs/edit-json-v*.schema.json` (packaged by Windows & validated by tests).
    if path.startswith("lutools/docs/") and path.endswith(".md"):
        return True
    if path.startswith("lutools/platform/") and path.endswith("/README.md") and path.count("/") == 3:
        return True
    if path.startswith(("lutools/tools/", "lutools/tests/")) and path.endswith("/README.md"):
        return True
    # Preserve `lutools/x3f-bridge/licenses/` (packaged by `lutools/x3f-bridge/collect_licenses.py`).
    if (path.startswith("lutools/x3f-bridge/")
            and not path.startswith("lutools/x3f-bridge/licenses/")
            and path.endswith(".md")):
        return True
    return False


def platforms_for(path):
    if path in PACKAGED_DOCS:
        return set(PLATFORMS)
    if path in IOS_PACKAGED_DOCS:
        return {"ios"}
    if (path.rsplit("/", 1)[-1] in DOC_NAMES
            or path in DOC_FILES
            or path.startswith(DOC_PREFIXES)
            or _is_lutools_doc(path)):
        return set()
    if path.startswith(SHARED_MAC_PREFIXES):
        return set(PLATFORMS)
    if path in MAC_AND_IOS_FILES or path.startswith(APPLE_SHARED_PREFIXES):
        return {"macos", "ios"}
    if path in CLIENT_FILES:
        return {CLIENT_FILES[path]}
    for prefix, platform in CLIENT_DIRECTORIES.items():
        if path.startswith(prefix):
            return {platform}
    if path in SHARED_FILES or path.startswith(SHARED_PREFIXES):
        return set(PLATFORMS)
    return set()


def is_core_path(path):
    """Whether a changed path can change the result of the macOS core CTest build."""
    if path.startswith("lutools/"):
        return not (path.startswith(CORE_EXCLUDED_PREFIXES) or _is_lutools_doc(path)
                    or path.rsplit("/", 1)[-1] in DOC_NAMES)
    return path in CORE_INPUT_FILES or path.startswith(CORE_INPUT_PREFIXES)


def is_d3d11_build_input(path):
    """Whether a changed path is compiled into the standalone D3D11 test project."""
    if path.rsplit("/", 1)[-1] in DOC_NAMES or (path.startswith("lutools/") and _is_lutools_doc(path)):
        return False
    return path in D3D11_BUILD_INPUT_FILES or path.startswith(D3D11_BUILD_INPUT_PREFIXES)


def wants_d3d11_build(config, platforms, draft, paths):
    """Automatic models runs configure and build the standalone D3D11 project when its inputs changed.

    Build only: the WARP regressions and mutation checks stay on the explicit Windows request.
    `paths` is None when the diff was unavailable; that builds it rather than guessing. The build
    runs inside the Windows job, so it is never selected without that job.
    """
    if config["mode"] != "automatic" or config["checks"] != "models" or draft or "windows" not in platforms:
        return False
    return paths is None or any(is_d3d11_build_input(path) for path in paths)


@functools.lru_cache(maxsize=None)
def d3d11_shader_test_headers():
    """Every lutools header the `d3d11_shader` test compiles, following quoted includes transitively.

    Non-shader headers such as backends/gpu/d3d11/d3d11_photo.h (HLSL prefixes) and backends/gpu/common/compute_denoise.h
    (FilterParams, checked against cbuffer reflection) decide the result as much as the shader
    headers, and the set follows the test's own includes instead of a list that can go stale.
    Angle-bracket includes are system/SDK headers, and quoted names that resolve under
    lutools/third_party or outside lutools (nlohmann, LibRaw) are pinned third-party code: neither
    is lutools source a pull request edits, so neither is followed. A missing test yields no headers.
    """
    root = ROOT.resolve()
    lutools = root / "lutools"
    search = [root / directory for directory in D3D11_SHADER_INCLUDE_DIRS]
    pending, found = [root / D3D11_SHADER_TEST], set()
    while pending:
        source = pending.pop()
        try:
            text = source.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        for name in re.findall(r'(?m)^[ \t]*#[ \t]*include[ \t]*"([^"]+)"', text):
            header = next((base / name for base in (source.parent, *search) if (base / name).is_file()), None)
            header = header.resolve() if header else None
            if header is None or lutools not in header.parents or lutools / "third_party" in header.parents:
                continue
            relative = header.relative_to(root).as_posix()
            if relative not in found:
                found.add(relative)
                pending.append(header)
    return frozenset(found)


def is_d3d11_shader_input(path):
    """Whether a changed path is a shader source, the test itself, or a lutools header the test compiles."""
    directory, _, name = path.rpartition("/")
    return (path in D3D11_SHADER_FILES or (directory in D3D11_SHADER_DIRECTORIES and "shader" in name)
            or path in d3d11_shader_test_headers())


def wants_d3d11_shader(config, platforms, draft, paths):
    """Automatic models runs add the `d3d11_shader` CTest on Windows when a shader source changed.

    Hosted Windows otherwise runs it only in release/hotfix full gates, which is how the 0.17.0
    photo shader's 1339 s FXC compile slipped through. The batch-selection job already builds
    `d3d11_shader_tests`, so this runs that one test and nothing else. `paths` is None when the
    diff was unavailable; that runs it rather than guessing.
    """
    if config["mode"] != "automatic" or config["checks"] != "models" or draft or "windows" not in platforms:
        return False
    return paths is None or any(is_d3d11_shader_input(path) for path in paths)


def wants_core_ctest(config, platforms, draft, paths):
    """Automatic models runs add the arm64 core CTest row when core inputs changed.

    `paths` is None when the diff was unavailable; that runs it rather than guessing. Release and
    hotfix full gates and manual groups keep their own native coverage.
    """
    if config["mode"] != "automatic" or config["checks"] != "models" or draft or "macos" not in platforms:
        return False
    return paths is None or any(is_core_path(path) for path in paths)


def affected(paths):
    selected = set()
    for path in paths:
        selected |= platforms_for(path)
    return selected


def is_external_pull_request(pull):
    head_repo = (pull.get("head") or {}).get("repo") or {}
    base_repo = (pull.get("base") or {}).get("repo") or {}
    return bool(head_repo.get("full_name") and base_repo.get("full_name")
                and head_repo["full_name"] != base_repo["full_name"])


def is_release_pull_request(pull):
    # 外部贡献者的分支名不可信：一个 fork 里的 hotfix/* 不该触发发布全量构建。
    if is_external_pull_request(pull):
        return False
    base, head = pull["base"]["ref"], pull["head"]["ref"]
    return base == "main" or base.startswith("release/") or head.startswith(("release/", "hotfix/"))


def configuration(event_name, event):
    if event_name == "workflow_dispatch":
        inputs = event.get("inputs", {})
        platform, checks = inputs.get("platform", "all"), inputs.get("checks", "models")
        if platform not in ("all", *PLATFORMS) or checks not in CHECK_GROUPS:
            raise ValueError(f"Unknown verification selection: {platform}/{checks}")
        return {"mode": "manual", "platform": platform, "checks": checks,
                "contracts": checks == "contracts" or (platform == "all" and checks == "full")}
    checks = "full" if event_name == "pull_request" and is_release_pull_request(event["pull_request"]) else "models"
    return {"mode": "automatic", "platform": "affected", "checks": checks, "contracts": True}


def macos_matrix(checks, core_ctest=False):
    arm = {"runner": "macos-26", "arch": "arm64", "jobs": "2", "suite": "all"}
    intel = {"runner": "macos-26-intel", "arch": "x86_64", "jobs": "4"}
    if core_ctest and checks != "models":
        raise ValueError("The core CTest row belongs to automatic models runs")
    if checks in ("contracts", "models"):
        # The ctest row reuses the arm64 dependency cache (its key ignores the suite).
        return [arm, {**arm, "suite": "ctest"}] if core_ctest else [arm]
    if checks == "build":
        return [arm, {**intel, "suite": "build"}]
    # full builds x86_64 once (running core, agent and render in turn) so cold manual runs
    # and cache-miss release runs do not repeat dependency/app builds across three Intel shards.
    # native restores the dependency cache, so its parallel shards stay cheaper in wall time.
    # The full gate's arm64 CTest (~22 min, the release critical path) runs in its own core-only
    # row in parallel with the app row, which then skips CTest.
    if checks == "full":
        return [arm, {**arm, "suite": "ctest"}, {**intel, "suite": "intel"}]
    return [arm, *[{**intel, "suite": suite} for suite in ("core", "agent", "render")]]


def select(event_name, event, sha, changed_files, last_success):
    """Return (platforms, cold, draft, reason).

    A push compares against the last successful push run rather than the previous commit:
    cancelled runs never verified their changes, and an unchanged platform is covered by the
    run that last verified its files. Any lookup failure selects every platform.
    """
    every = set(PLATFORMS)
    config = configuration(event_name, event)
    if event_name == "workflow_dispatch":
        platforms = set() if config["checks"] == "contracts" else every if config["platform"] == "all" else {config["platform"]}
        return platforms, config["checks"] == "full", False, f"manual {config['platform']}/{config['checks']}; separate from CI result"
    if event_name == "pull_request":
        pull = event["pull_request"]
        if pull.get("draft"):
            return set(), False, True, "draft pull request: platform checks wait for ready for review"
        if is_release_pull_request(pull):
            return every, False, False, "release or hotfix pull request: full build reusing exact native cache"
        return _from_diff(lambda: changed_files("HEAD^1"), False, "pull request changes")
    if event_name == "push":
        def diff_since_last_success():
            base = last_success("push")
            if not base:
                raise LookupError("no earlier successful push run")
            return changed_files(base)
        return _from_diff(diff_since_last_success, False, "changes since the last successful push run")
    raise ValueError(f"Unsupported verification event: {event_name}")


def _from_diff(diff, cold, reason):
    try:
        paths = diff()
    except (OSError, ValueError, LookupError, KeyError, subprocess.CalledProcessError) as error:
        return set(PLATFORMS), cold, False, f"{reason} unavailable ({error}); running every platform"
    return affected(paths), cold, False, f"{reason}: {len(paths)} files"


def git_changed_files(base):
    if base != "HEAD^1":
        subprocess.run(["git", "fetch", "--no-tags", "--depth=1", "origin", base], check=True)
    output = subprocess.check_output(["git", "diff", "--name-only", "--no-renames", base, "HEAD"], text=True)
    return [line for line in output.splitlines() if line]


def _github_get(path):
    url = f"{os.environ.get('GITHUB_API_URL', 'https://api.github.com')}/repos/{os.environ['GITHUB_REPOSITORY']}/{path}"
    request = urllib.request.Request(url, headers={
        "Accept": "application/vnd.github+json", "X-GitHub-Api-Version": "2022-11-28",
        "Authorization": f"Bearer {os.environ['GITHUB_TOKEN']}"})
    with urllib.request.urlopen(request, timeout=30) as response:
        return json.load(response)


def _github_download(path):
    """Fetch an artifact archive; the API answers with a redirect to signed storage.

    The token is an unredirected header: urllib would otherwise forward it to the storage host,
    which rejects the request (401) and should never see the token anyway.
    """
    url = f"{os.environ.get('GITHUB_API_URL', 'https://api.github.com')}/repos/{os.environ['GITHUB_REPOSITORY']}/{path}"
    request = urllib.request.Request(url, headers={"Accept": "application/vnd.github+json",
                                                   "X-GitHub-Api-Version": "2022-11-28"})
    request.add_unredirected_header("Authorization", f"Bearer {os.environ['GITHUB_TOKEN']}")
    with urllib.request.urlopen(request, timeout=30) as response:
        data = response.read(TREE_RECORD_BYTES + 1)
    if len(data) > TREE_RECORD_BYTES:
        raise ValueError("tested-tree artifact is too large")
    return data


def _workflow_file():
    return os.environ["GITHUB_WORKFLOW_REF"].split("@", 1)[0].rsplit("/", 1)[-1]


def github_last_success(event):
    query = urllib.parse.urlencode({"branch": os.environ["GITHUB_REF_NAME"], "event": event,
                                    "status": "success", "per_page": 1})
    runs = _github_get(f"actions/workflows/{_workflow_file()}/runs?{query}")["workflow_runs"]
    return runs[0]["head_sha"] if runs else None


def is_description_edit(event_name, event):
    return event_name == "pull_request" and event.get("action") == "edited" and not (event.get("changes") or {}).get("base")


def edit_reference(runs, jobs_of, own_id):
    """Return the CI result conclusion of the newest automatic run created before this edit run.

    GitHub evaluates the newest pull_request run of the workflow on the head, so a title/body
    edit run must report the head's existing verdict itself. None means that run has not
    reported yet; a missing, skipped or cancelled result is not a pass. Earlier edit runs are
    passed over, and so is a run cancelled before its selection job was named (normally an edit
    run superseded by the next edit). Any other completed run without a selection job, such as
    one awaiting fork approval (action_required) or a startup_failure, fails closed instead of
    falling back to an older run that may have tested another base.
    """
    for run in sorted((run for run in runs if run["id"] < own_id), key=lambda run: run["id"], reverse=True):
        jobs = {job["name"]: job for job in jobs_of(run)}
        if EDIT_JOB in jobs:
            continue
        selection = jobs.get(SELECT_JOB)
        if selection is None:
            if run["status"] != "completed":
                return None
            if run.get("conclusion") == "cancelled":
                continue
            # Never pass through the run's own conclusion: without a CI result job it proves nothing.
            return f"not started ({run.get('conclusion')})"
        if selection["conclusion"] == "skipped":
            continue
        result = jobs.get(RESULT_JOB)
        if result and result["status"] == "completed":
            return result["conclusion"]
        return "missing" if run["status"] == "completed" else None
    return "missing"


def github_edit_reference(pull, own_id, workflow, get=None, clock=time.monotonic, sleep=time.sleep,
                          poll_seconds=60, limit_minutes=170):
    """Wait for the head's automatic CI result; stays inside the selection job's timeout.

    Jobs of a completed run attempt are fetched once, so each round costs one runs request plus
    one per unfinished run, however many earlier edits the head has.
    """
    get = get or _github_get
    query = urllib.parse.urlencode({"head_sha": pull["head"]["sha"], "event": "pull_request", "per_page": 100})
    finished_jobs = {}

    def runs():
        found = get(f"actions/workflows/{workflow}/runs?{query}")["workflow_runs"]
        return [run for run in found
                if any(item["number"] == pull["number"] for item in run.get("pull_requests") or [])
                or (not run.get("pull_requests") and run.get("head_branch") == pull["head"]["ref"])]

    def jobs_of(run):
        key = (run["id"], run.get("run_attempt"))
        if key in finished_jobs:
            return finished_jobs[key]
        jobs = get(f"actions/runs/{run['id']}/jobs?per_page=100")["jobs"]
        if run["status"] == "completed":
            finished_jobs[key] = jobs
        return jobs

    deadline = clock() + limit_minutes * 60
    while True:
        try:
            conclusion = edit_reference(runs(), jobs_of, own_id)
        except (OSError, urllib.error.URLError, ValueError, KeyError) as error:
            print(f"::warning::Run lookup failed, retrying: {error}", flush=True)
            conclusion = None
        if conclusion is not None:
            return conclusion
        if clock() >= deadline:
            return "still pending"
        sleep(poll_seconds)


def _glob_regex(pattern):
    """A hashFiles/pathlib glob as a regex: `**` spans directories, `*` and `?` stay inside one."""
    regex, index = "", 0
    while index < len(pattern):
        if pattern.startswith("**/", index):
            regex, index = regex + "(?:.*/)?", index + 3
        elif pattern.startswith("**", index):
            regex, index = regex + ".*", index + 2
        elif pattern[index] in "*?":
            regex, index = regex + ("[^/]*" if pattern[index] == "*" else "[^/]"), index + 1
        else:
            regex, index = regex + re.escape(pattern[index]), index + 1
    return re.compile(regex + r"\Z")


def cache_key_input(path):
    return any(_glob_regex(pattern).match(path) for pattern in CACHE_KEY_INPUTS)


def selected_sub_checks(core_ctest, d3d11_build, d3d11_shader):
    return {name for name, selected in zip(SUB_CHECKS, (core_ctest, d3d11_build, d3d11_shader)) if selected}


def tested_tree_record(event_name, event, config, platforms, draft, sub_checks, revisions):
    """What a ready, same-repository pull_request run is about to test; None for any other run.

    Only automatic `models` selections that chose a platform publish: a development push reuses
    nothing else (release and hotfix PRs run `full`, docs-only PRs select no platform).

    `revisions()` gives (tree, merge commit, base commit) of the checked-out merge commit. A fork
    or a deleted head repository never publishes: only a positive same-repository match counts.
    """
    if (event_name != "pull_request" or config["mode"] != "automatic" or config["checks"] != "models"
            or draft or not platforms):
        return None
    pull = event["pull_request"]
    head_repo = ((pull.get("head") or {}).get("repo") or {}).get("full_name")
    base_repo = ((pull.get("base") or {}).get("repo") or {}).get("full_name")
    if pull.get("draft") or not head_repo or head_repo != base_repo:
        return None
    tree, merge_sha, base_sha = revisions()
    return {"version": TREE_RECORD_VERSION, "tree": tree, "merge_sha": merge_sha,
            "head_sha": pull["head"]["sha"], "base_sha": base_sha, "event": event_name,
            "pull_request": pull["number"], "draft": False, "mode": config["mode"], "checks": config["checks"],
            "platforms": sorted(platforms), "sub_checks": sorted(sub_checks)}


def tree_reuse_blocker(event_name, ref, config, platforms, cold, draft, paths):
    """Why this run may not reuse another run's platform checks; None when it may look one up.

    Only ordinary development pushes reuse: releases, hotfixes, full, cold, manual and edit runs
    never do. A push with no platform selected has nothing to reuse, and an unavailable diff
    selects every check instead.
    """
    if event_name != "push" or ref != REUSE_REF:
        return "only development pushes reuse a tested tree"
    if config["mode"] != "automatic" or config["checks"] != "models" or cold or draft:
        return "only automatic models runs reuse a tested tree"
    if not platforms:
        return "no platform check selected"
    if paths is None:
        return "changed files unavailable"
    changed = sorted(path for path in paths if cache_key_input(path))
    if changed:
        return f"exact cache key inputs changed ({', '.join(changed[:3])}): development caches need this run"
    return None


def run_mismatch(run, workflow_id, repository, merged_head):
    """Why a workflow run, as the API reports it, cannot vouch for a tree; None when it can.

    A pull_request run executes the workflow of its own merge commit under the same workflow id,
    so an unmerged PR could pass trivially and claim any tree. Only the run of the head this push
    actually merged (the merge commit's second parent) counts.
    """
    if run.get("workflow_id") != workflow_id:
        return "another workflow"
    if run.get("event") != "pull_request":
        return f"event {run.get('event')}"
    if run.get("head_sha") != merged_head:
        return "not a run of the head this push merged"
    if ((run.get("head_repository") or {}).get("full_name")) != repository:
        return "head repository is not this repository"
    if run.get("status") != "completed":
        return f"status {run.get('status')}"
    if run.get("conclusion") != "success":
        return f"conclusion {run.get('conclusion')}"
    return None


def record_mismatch(record, run, tree, platforms, sub_checks):
    """Why a tested-tree record does not cover this push's selection; None when it does."""
    if not isinstance(record, dict) or record.get("version") != TREE_RECORD_VERSION:
        return "unknown record format"
    if record.get("tree") != tree:
        return "tested another tree"
    if record.get("event") != "pull_request" or record.get("mode") != "automatic" or record.get("draft") is not False:
        return "not a ready automatic pull_request selection"
    # The record comes from the run's own files; the run API is what ties it to that run.
    if record.get("head_sha") != run.get("head_sha"):
        return "record head differs from the run head"
    if record.get("checks") != "models":
        return f"check group {record.get('checks')}"
    tested = {}
    for field in ("platforms", "sub_checks"):
        values = record.get(field)
        if not isinstance(values, list) or not all(isinstance(value, str) for value in values):
            return f"unreadable {field}"
        tested[field] = set(values)
    missing = sorted((set(platforms) - tested["platforms"]) | (set(sub_checks) - tested["sub_checks"]))
    return f"did not run {', '.join(missing)}" if missing else None


def _read_tree_record(archive):
    with zipfile.ZipFile(io.BytesIO(archive)) as bundle:
        info = bundle.getinfo(TREE_RECORD_FILE)
        if info.file_size > TREE_RECORD_BYTES:
            raise ValueError("tested-tree record is too large")
        return json.loads(bundle.read(info))


def github_tree_reference(tree, merged_head, platforms, sub_checks, workflow, repository=None, get=None,
                          download=None):
    """Return (run id, note) of a pull_request run that verified `tree` with these checks, else (None, note).

    Run identity and verdict come from the run API (this workflow, pull_request event, the merged
    head, this repository's head, completed, success); the artifact only says which tree and checks
    the run selected. Lookup errors, missing fields and mismatches all mean "run the checks".
    """
    get, download = get or _github_get, download or _github_download
    name = TREE_ARTIFACT_PREFIX + tree
    rejected = []
    try:
        repository = repository or os.environ["GITHUB_REPOSITORY"]
        workflow_id = get(f"actions/workflows/{workflow}")["id"]
        artifacts = []
        for page in range(1, TREE_ARTIFACT_PAGES + 1):
            query = urllib.parse.urlencode({"name": name, "per_page": TREE_ARTIFACT_PAGE_SIZE, "page": page})
            found = get(f"actions/artifacts?{query}")["artifacts"]
            artifacts += found
            if len(found) < TREE_ARTIFACT_PAGE_SIZE:
                break
        candidates = [artifact for artifact in artifacts
                      if artifact.get("name") == name and artifact.get("expired") is False
                      and artifact["workflow_run"]["head_repository_id"] == artifact["workflow_run"]["repository_id"]]
        for artifact in candidates[:TREE_CANDIDATES]:
            run_id = artifact["workflow_run"]["id"]
            run = get(f"actions/runs/{run_id}")
            why = run_mismatch(run, workflow_id, repository, merged_head)
            if why is None:
                if artifact.get("size_in_bytes", TREE_RECORD_BYTES + 1) > TREE_RECORD_BYTES:
                    why = "record artifact is too large"
                else:
                    record = _read_tree_record(download(f"actions/artifacts/{artifact['id']}/zip"))
                    why = record_mismatch(record, run, tree, platforms, sub_checks)
            if why is None:
                return run_id, f"pull_request run {run_id} verified tree {tree}"
            rejected.append(f"run {run_id}: {why}")
    # Reuse is only a shortcut: whatever goes wrong (transport, zip, JSON, a field), run the checks.
    except Exception as error:
        note = f"tested-tree lookup failed ({type(error).__name__}: {error})"
        print(f"::warning::{note}; running this push's own checks", flush=True)
        return None, note
    if not rejected:
        return None, f"no pull_request run published tree {tree}"
    return None, f"no pull_request run covers tree {tree}: {'; '.join(rejected)}"


def verify(needs, event_name=None, run_id=None):
    """List every way the run differs from 'selected checks passed, unselected checks skipped'."""
    outputs = needs.get("changes", {}).get("outputs", {})
    mode = outputs.get("mode")
    if mode == "edit":
        return _verify_edit(needs, outputs)
    if mode == "reuse":
        # ("reuse", checks) is never locally routable, so any local label here is an error.
        return _verify_reuse(needs, outputs, event_name) + _verify_local_routes(outputs, mode, outputs.get("checks"),
                                                                               run_id)
    checks = outputs.get("checks")
    scope = outputs.get("scope")
    errors = [] if mode in ("automatic", "manual") else [f"Unknown verification mode: {mode}"]
    if checks not in CHECK_GROUPS:
        errors.append(f"Unknown check group: {checks}")
    if mode == "automatic" and checks not in ("models", "full"):
        errors.append("Automatic events must use models or the full release gate")
    expected_cold = mode == "manual" and checks == "full"
    if outputs.get("cold") != ("true" if expected_cold else "false"):
        errors.append(f"Invalid cold-build flag for {mode}/{checks}")
    if (mode == "automatic" and scope != "affected") or (mode == "manual" and scope not in ("all", *PLATFORMS)):
        errors.append(f"Invalid verification scope: {scope}")
    for flag, enabled in (("models", checks in ("models", "full")),
                          ("build", checks in ("build", "native", "full")),
                          ("native", checks in ("native", "full"))):
        if outputs.get(flag) != ("true" if enabled else "false"):
            errors.append(f"Invalid {flag} flag for {checks}")
    contracts = mode == "automatic" or checks == "contracts" or (scope == "all" and checks == "full")
    if outputs.get("contracts") != ("true" if contracts else "false"):
        errors.append("Invalid contracts selection")
    expected_jobs = {"changes": "success", "contracts": "success" if outputs.get("contracts") == "true" else "skipped"}
    errors += [f"{job} finished as {needs.get(job, {}).get('result')}, expected {expected}"
               for job, expected in expected_jobs.items() if needs.get(job, {}).get("result") != expected]
    for platform in PLATFORMS:
        if outputs.get(platform) not in ("true", "false") or (checks == "contracts" and outputs.get(platform) != "false"):
            errors.append(f"Invalid {platform} selection")
        if mode == "manual" or (mode == "automatic" and checks == "full"):
            selected = checks != "contracts" and (scope in ("all", "affected") or scope == platform)
            if outputs.get(platform) != ("true" if selected else "false"):
                errors.append(f"{platform} differs from the requested {scope}/{checks} scope")
        expected = "success" if outputs.get(platform) == "true" else "skipped"
        result = needs.get(platform, {}).get("result")
        if result != expected:
            errors.append(f"{platform} finished as {result}, expected {expected}")
    errors += _verify_core_ctest(needs, outputs, mode, checks)
    errors += _verify_local_routes(outputs, mode, checks, run_id)
    errors += _verify_d3d11_build(needs, outputs, mode)
    errors += _verify_d3d11_shader(needs, outputs, mode, checks)
    batch_selection = mode == "automatic" and checks == "models" and outputs.get("windows") == "true"
    expected = "success" if batch_selection else "skipped"
    result = needs.get("windows-batch-selection", {}).get("result")
    if result != expected:
        errors.append(f"windows-batch-selection finished as {result}, expected {expected}")
    return errors


def _verify_core_ctest(needs, outputs, mode, checks):
    """A core change is only verified by a successful arm64 core CTest row in the macOS job.

    The full gate carries that row whatever changed; no other check group may schedule it.
    """
    flag = outputs.get("core_ctest", "false")
    try:
        rows = json.loads(outputs.get("macos_matrix") or "[]")
    except ValueError:
        return ["Unreadable macOS matrix"]
    # A local arm64 row differs from its hosted twin only in runner label and job count.
    ctest_rows = [hosted_row(row) for row in rows if row.get("suite") == "ctest"]
    if flag == "false" and checks == "full":
        # The full gate always runs arm64 CTest in its own row; the macOS job result covers it.
        if outputs.get("macos") == "true" and ctest_rows != macos_matrix("full")[1:2]:
            return ["The full gate's macOS matrix must carry exactly its arm64 CTest row"]
        return []
    if flag == "false":
        return ["A core CTest row was scheduled without a core change"] if ctest_rows else []
    if flag != "true":
        return [f"Invalid core_ctest flag: {flag}"]
    errors = [] if mode == "automatic" and checks == "models" else ["Core CTest belongs to automatic models runs"]
    if ctest_rows != macos_matrix("models", core_ctest=True)[1:]:
        errors.append("Core code changed but the macOS matrix has no core CTest row")
    result = needs.get("macos", {}).get("result")
    if outputs.get("macos") != "true" or result != "success":
        errors.append(f"Core code changed but the macOS core CTest job finished as {result}, expected success")
    return errors


def _verify_d3d11_build(needs, outputs, mode):
    """A selected standalone D3D11 build is covered by the Windows job result."""
    flag = outputs.get("d3d11_build", "false")
    if flag == "false":
        return []
    if flag != "true":
        return [f"Invalid d3d11_build flag: {flag}"]
    errors = [] if mode == "automatic" else ["D3D11 build belongs to automatic changes"]
    result = needs.get("windows", {}).get("result")
    if outputs.get("windows") != "true" or result != "success":
        errors.append(f"D3D11 build was selected but Windows job finished as {result}, expected success")
    return errors


def _verify_d3d11_shader(needs, outputs, mode, checks):
    """A shader change is only verified by a successful batch-selection job, which runs `d3d11_shader`."""
    flag = outputs.get("d3d11_shader", "false")
    if flag == "false":
        return []
    if flag != "true":
        return [f"Invalid d3d11_shader flag: {flag}"]
    errors = [] if mode == "automatic" and checks == "models" else ["The D3D11 shader CTest belongs to automatic models runs"]
    result = needs.get("windows-batch-selection", {}).get("result")
    if outputs.get("windows") != "true" or result != "success":
        errors.append(f"Shader sources changed but the Windows d3d11_shader job finished as {result}, expected success")
    return errors


def _verify_edit(needs, outputs):
    reference = outputs.get("reference") or "missing"
    errors = [] if reference == "success" else [f"The automatic CI result for this head is {reference}, not success"]
    if outputs.get("contracts") != "false" or any(outputs.get(platform) != "false" for platform in PLATFORMS):
        errors.append("A description edit must not select checks")
    expected = {"changes": "success", "contracts": "skipped", "windows-batch-selection": "skipped",
                **{platform: "skipped" for platform in PLATFORMS}}
    errors += [f"{job} finished as {needs.get(job, {}).get('result')}, expected {result}"
               for job, result in expected.items() if needs.get(job, {}).get("result") != result]
    return errors


def _verify_reuse(needs, outputs, event_name):
    """A development push whose tree a pull_request run verified runs contracts and nothing else."""
    errors = [] if event_name == "push" else [f"Only a push may reuse a tested tree, not {event_name}"]
    if not re.fullmatch(r"[1-9][0-9]*", outputs.get("reference") or ""):
        errors.append("A reused result must name the pull_request run that verified this tree")
    if not re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", outputs.get("tree") or ""):
        errors.append(f"Invalid reused tree: {outputs.get('tree')}")
    expected = {"scope": "affected", "checks": "models", "cold": "false", "draft": "false", "contracts": "true",
                **{flag: "false" for flag in (*PLATFORMS, *SUB_CHECKS)}}
    errors += [f"Invalid {name} for a reused tree: {outputs.get(name)}"
               for name, value in expected.items() if outputs.get(name) != value]
    jobs = {"changes": "success", "contracts": "success", "windows-batch-selection": "skipped",
            **{platform: "skipped" for platform in PLATFORMS}}
    errors += [f"{job} finished as {needs.get(job, {}).get('result')}, expected {result}"
               for job, result in jobs.items() if needs.get(job, {}).get("result") != result]
    return errors


def reuse_summary(outputs):
    """The CI result summary line of a reused run; empty for every other run."""
    if outputs.get("mode") != "reuse":
        return ""
    server, repository = os.environ.get("GITHUB_SERVER_URL", "https://github.com"), os.environ.get("GITHUB_REPOSITORY", "")
    run = f"[{outputs.get('reference')}]({server}/{repository}/actions/runs/{outputs.get('reference')})"
    return (f"Platform checks reused: pull_request run {run} already passed them on tree "
            f"`{outputs.get('tree')}`; this push ran contracts only.\n")


def windows_runner(event_name, cold, checks="full"):
    """Run every Windows group on an isolated GitHub-hosted runner."""
    return "windows-2022"


def local_label(pool, run_id):
    return f"rawlab-{pool}-{run_id}"


def may_route_locally(mode, checks):
    return (mode, checks) in LOCAL_ROUTABLE_GROUPS


def requested_local_words(value):
    """The names the repository variable lists, folded; unknown names are ignored by the callers."""
    return {name.strip().lower() for name in (value or "").split(",")}


def local_routing_pools(event_name, event, config, draft, repository, run_id, variable):
    """Return the pools this run may use; an empty set keeps today's hosted routing exactly.

    Every condition must hold: the variable lists the pool (and, for a group in
    LOCAL_GROUP_SWITCHES, the pool's word for that group), the event is trusted (a push or a
    non-draft pull request whose head is this repository, a manual or scheduled run), the run's
    group is in LOCAL_ROUTABLE_GROUPS and moves a job the pool serves, and the run id makes a valid
    label. The JIT dispatcher re-checks trust from GitHub's server-side run metadata; this choice
    only keeps forks off local labels.
    """
    words = requested_local_words(variable)
    group = (config.get("mode"), config.get("checks"))
    pools = {pool for pool in words & set(LOCAL_POOLS)
             if LOCAL_POOL_JOBS[pool] & LOCAL_ROUTED_JOBS.get(group, frozenset())
             and (group not in LOCAL_GROUP_SWITCHES or f"{pool}-{LOCAL_GROUP_SWITCHES[group]}" in words)}
    if not pools or event_name not in LOCAL_TRUSTED_EVENTS or draft:
        return set()
    if not may_route_locally(*group):
        return set()
    if not repository or not LOCAL_LABEL.match(local_label("apple", run_id or "")):
        return set()
    own = repository.casefold()
    if event_name == "pull_request":
        pull = event.get("pull_request") or {}
        head = ((pull.get("head") or {}).get("repo") or {}).get("full_name") or ""
        if pull.get("draft") or head.casefold() != own:
            return set()
    if event_name == "push":
        if ((event.get("repository") or {}).get("full_name") or "").casefold() != own:
            return set()
    return pools


def route_locally(pools, run_id, rows, windows, ios, jobs):
    """Swap hosted labels for this run's local labels in `jobs`; Intel macOS rows always stay hosted."""
    if "apple" in pools:
        label = local_label("apple", run_id)
        if "macos" in jobs:
            rows = [{**row, "runner": label, "jobs": LOCAL_MACOS_JOBS} if row.get("arch") == "arm64" else row
                    for row in rows]
        if "ios" in jobs:
            ios = label
    if "windows" in pools and "windows" in jobs:
        windows = local_label("windows", run_id)
    return rows, windows, ios


def hosted_row(row):
    """Map a local arm64 macOS row back to the hosted row it replaced, for the matrix checks."""
    match = LOCAL_LABEL.match(str(row.get("runner", "")))
    if match and match.group(1) == "apple" and row.get("arch") == "arm64" and row.get("jobs") == LOCAL_MACOS_JOBS:
        hosted = macos_matrix("models")[0]
        return {**row, "runner": hosted["runner"], "jobs": hosted["jobs"]}
    return row


def _verify_local_routes(outputs, mode, checks, run_id):
    """Local labels appear only where the selector may put them: this run, its pool, arm64, a routable group."""
    try:
        rows = json.loads(outputs.get("macos_matrix") or "[]")
        windows = json.loads(outputs.get("windows_runner") or json.dumps(windows_runner("", False)))
        ios = json.loads(outputs.get("ios_runner") or json.dumps(IOS_HOSTED_RUNNER))
    except ValueError:
        return ["Unreadable runner routing outputs"]
    routes = [("macOS " + str(row.get("arch")), "macos", row.get("runner"), "apple", row.get("arch") == "arm64")
              for row in rows]
    routes += [("Windows", "windows", windows, "windows", True), ("iOS", "ios", ios, "apple", True)]
    errors = []
    for name, job, runner, pool, allowed in routes:
        if not isinstance(runner, str) or not runner.startswith("rawlab-"):
            continue
        match = LOCAL_LABEL.match(runner)
        if not match or match.group(1) != pool or (run_id and match.group(2) != str(run_id)) or not allowed:
            errors.append(f"{name} asks for an invalid local runner label: {runner}")
        elif not may_route_locally(mode, checks):
            errors.append(f"{name} routed to a local runner outside the locally routable groups ({mode}/{checks})")
        elif job not in LOCAL_ROUTED_JOBS[(mode, checks)]:
            errors.append(f"{name} routed to a local runner, but {mode}/{checks} keeps it hosted")
    return errors


def write_selection(platforms, cold, draft, reason, event_name, config, extra=(), core_ctest=False,
                    d3d11_build=False, d3d11_shader=False, local_pools=frozenset(), run_id=None):
    checks = config["checks"]
    flags = {**{platform: platform in platforms for platform in PLATFORMS}, "cold": cold, "draft": draft,
             "contracts": config["contracts"], "models": checks in ("models", "full"),
             "build": checks in ("build", "native", "full"), "native": checks in ("native", "full"),
             "core_ctest": core_ctest, "d3d11_build": d3d11_build, "d3d11_shader": d3d11_shader}
    rows, windows, ios = macos_matrix(checks, core_ctest), windows_runner(event_name, cold, checks), IOS_HOSTED_RUNNER
    if local_pools:
        rows, windows, ios = route_locally(local_pools, run_id, rows, windows, ios,
                                           LOCAL_ROUTED_JOBS[(config["mode"], checks)])
    lines = [f"{name}={'true' if value else 'false'}" for name, value in flags.items()]
    lines.append("windows_runner=" + json.dumps(windows))
    lines.append("ios_runner=" + json.dumps(ios))
    lines += ["mode=" + config["mode"], "scope=" + config["platform"], "checks=" + checks,
              "macos_matrix=" + json.dumps(rows)]
    lines += [f"{name}={value}" for name, value in extra]
    print(reason)
    print("\n".join(lines))
    if os.environ.get("GITHUB_OUTPUT"):
        with open(os.environ["GITHUB_OUTPUT"], "a") as stream:
            stream.write("\n".join(lines) + "\n")
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        chosen = ", ".join(platform for platform in PLATFORMS if platform in platforms) or "none"
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as stream:
            stream.write(f"Platforms: **{chosen}**; checks: **{checks}**; cold dependency build: **{cold}**\n\n{reason}\n")


def git_revisions():
    """(tree, commit, first parent) of the checked-out commit."""
    output = subprocess.check_output(["git", "rev-parse", "HEAD^{tree}", "HEAD", "HEAD^1"], text=True)
    return tuple(output.split())


def tested_tree_outputs(event_name, event, config, platforms, draft, sub_checks, revisions=None):
    """The `tree` and one-line `record` outputs the tested-tree job uploads; empty when none applies."""
    try:
        record = tested_tree_record(event_name, event, config, platforms, draft, sub_checks, revisions or git_revisions)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        # The record only saves a later push some work; never fail the selection over it.
        print(f"::warning::Tested tree not recorded: {error}", flush=True)
        return []
    if not record:
        return []
    return [("tree", record["tree"]), ("record", json.dumps(record, sort_keys=True, separators=(",", ":")))]


def git_merge_revisions():
    """(tree, second parent) of the checked-out commit; fails unless it is a merge commit."""
    output = subprocess.check_output(["git", "rev-parse", "HEAD^{tree}", "HEAD^2"], text=True,
                                     stderr=subprocess.DEVNULL)
    tree, merged_head = output.split()
    return tree, merged_head


def reuse_tested_tree(event_name, config, platforms, cold, draft, sub_checks, paths, revisions=None):
    """(run id, tree, note) of the pull_request run whose checks a development push reuses.

    The run id is None when the push runs its checks; the note then says why, if a lookup happened.
    Only a merge commit can reuse: its second parent names the pull request head it merged, so a
    squash or rebase merge or a direct push runs its own checks.
    """
    blocker = tree_reuse_blocker(event_name, os.environ.get("GITHUB_REF"), config, platforms, cold, draft, paths)
    if blocker:
        # A push that selected platforms says why it did not look for a tested tree.
        return None, None, f"no tree reuse: {blocker}" if event_name == "push" and platforms else None
    try:
        (tree, merged_head), workflow = (revisions or git_merge_revisions)(), _workflow_file()
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        return None, None, f"no tree reuse: not a merge commit, or the workflow is unknown ({error})"
    reference, note = github_tree_reference(tree, merged_head, platforms, sub_checks, workflow)
    return reference, tree, note


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("select", "verify", "classify"))
    parser.add_argument("paths", nargs="*", help="classify: repository-relative paths (default: stdin)")
    args = parser.parse_args()
    if args.mode == "classify":
        paths = args.paths or [line.strip() for line in sys.stdin if line.strip()]
        for path in paths:
            print(f"{','.join(sorted(platforms_for(path))) or '-'}\t{path}")
        print(f"selected: {','.join(p for p in PLATFORMS if p in affected(paths)) or 'none'}")
        return 0
    if args.mode == "verify":
        needs = json.loads(os.environ["NEEDS"])
        errors = verify(needs, os.environ.get("GITHUB_EVENT_NAME"), os.environ.get("GITHUB_RUN_ID"))
        for error in errors:
            print(f"::error::{error}")
        summary = reuse_summary(needs.get("changes", {}).get("outputs", {}))
        if summary and not errors and os.environ.get("GITHUB_STEP_SUMMARY"):
            with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as stream:
                stream.write(summary)
        return 1 if errors else 0
    event_name = os.environ["GITHUB_EVENT_NAME"]
    with open(os.environ["GITHUB_EVENT_PATH"]) as stream:
        event = json.load(stream)
    if is_description_edit(event_name, event):
        pull = event["pull_request"]
        reference = "draft" if pull.get("draft") else github_edit_reference(
            pull, int(os.environ["GITHUB_RUN_ID"]), _workflow_file())
        config = {"mode": "edit", "platform": "none", "checks": "models", "contracts": False}
        write_selection(set(), False, bool(pull.get("draft")),
                        f"title/body edit: CI result reuses this head's automatic result ({reference})",
                        event_name, config, [("reference", reference)])
        return 0
    diffs = []
    def changed_files(base):
        diffs.append(git_changed_files(base))
        return diffs[-1]
    platforms, cold, draft, reason = select(event_name, event, os.environ["GITHUB_SHA"],
                                            changed_files, github_last_success)
    config = configuration(event_name, event)
    core_ctest = wants_core_ctest(config, platforms, draft, diffs[-1] if diffs else None)
    d3d11_build = wants_d3d11_build(config, platforms, draft, diffs[-1] if diffs else None)
    d3d11_shader = wants_d3d11_shader(config, platforms, draft, diffs[-1] if diffs else None)
    if core_ctest:
        reason += "; core inputs changed: macOS arm64 core CTest row added"
    if d3d11_build:
        reason += "; D3D11 test project inputs changed: Windows configure/build added"
    if d3d11_shader:
        reason += "; shader sources changed: Windows d3d11_shader CTest added"
    sub_checks = selected_sub_checks(core_ctest, d3d11_build, d3d11_shader)
    reference, tree, note = reuse_tested_tree(event_name, config, platforms, cold, draft, sub_checks,
                                              diffs[-1] if diffs else None)
    if reference:
        # A reused push runs no platform job, so it routes nothing: every runner output stays hosted
        # and the JIT dispatcher sees no local request from this run.
        covered = ", ".join([*(platform for platform in PLATFORMS if platform in platforms), *sorted(sub_checks)])
        write_selection(set(), False, False, f"{note} with {covered}: platform jobs skipped (without reuse: {reason})",
                        event_name, {**config, "mode": "reuse"}, [("reference", reference), ("tree", tree)])
        return 0
    reason += f"; {note}" if note else ""
    run_id = os.environ.get("GITHUB_RUN_ID", "")
    local_pools = local_routing_pools(event_name, event, config, draft, os.environ.get("GITHUB_REPOSITORY", ""),
                                      run_id, os.environ.get(LOCAL_RUNNERS_VARIABLE, ""))
    if local_pools:
        reason += f"; local runners for this run: {', '.join(sorted(local_pools))}"
    write_selection(platforms, cold, draft, reason, event_name, config,
                    tested_tree_outputs(event_name, event, config, platforms, draft, sub_checks),
                    core_ctest=core_ctest, d3d11_build=d3d11_build, d3d11_shader=d3d11_shader,
                    local_pools=local_pools, run_id=run_id)
    return 0


if __name__ == "__main__":
    sys.exit(main())
