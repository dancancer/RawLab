# CI & Verification How-to Guide

This guide explains how to run RawLab CI gates locally, dispatch and interpret [ci.yml](../../.github/workflows/ci.yml), and operate local (self-hosted) JIT runner pools. Machine-enforced rules live in `scripts/ci/`.

---

## 1. How to Run Contracts, Ratchets, and Governance Checks Locally

Use this procedure before pushing any change to verify static contracts, anti-rot ratchets (`R-ROT-1/2/4`), monotonicity (`R-GOV-1`), and generated-code parity without waiting for Hosted CI.

### Prerequisites

- Python 3.12 (or 3.11+) with `scripts/ci/requirements.txt`, `lutools/requirements-lutprep.txt`, and `pytest==9.0.2` installed.
- `uv`, `clang++`, and optionally `actionlint` (exported via `RAWLAB_ACTIONLINT`).

### Steps

1. Prepare externalized LUT fixtures needed by contract tests:

   ```bash
   python3 scripts/assets/prepare.py --group luts
   ```

2. Run the full CI contract suite (or target specific areas):

   ```bash
   # Full CI contract suite (set RAWLAB_ACTIONLINT=/path/to/actionlint to include workflow lint)
   python3 -m pytest -p no:cacheprovider scripts/ci

   # Targeted governance, anti-rot, and documentation checks
   python3 -m pytest -p no:cacheprovider \
     scripts/ci/test_contract_monotonicity.py \
     scripts/ci/test_source_size_ratchet.py \
     scripts/ci/test_architecture_boundaries.py \
     scripts/ci/test_directory_topology.py \
     scripts/ci/test_doc_links.py \
     scripts/ci/test_repo_governance_hygiene.py \
     scripts/ci/test_ax_gate.py \
     scripts/ci/test_apple_shell_ownership.py \
     scripts/ci/test_mac_shell_hygiene.py \
     scripts/ci/test_a6_license_audit.py
   ```

3. Verify all single-source generators, tool test suites, C ABI layout freshness, and whitespace hygiene:

   ```bash
   python3 scripts/localization/generate.py --check
   python3 scripts/version/generate.py --check
   python3 scripts/specs/generate.py --check
   python3 scripts/catalog/generate.py --check
   uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests -v
   uv run --project tools/film-data --frozen python -m unittest discover -s tools/film-data/tests -v
   out_abi="$(mktemp -d)"
   CXX=clang++ ABI_LAYOUT_OUT="$out_abi/abi-layout-v1.json" bash Shared/fixtures/generate-abi-layout.sh
   diff -u Shared/fixtures/abi-layout-v1.json "$out_abi/abi-layout-v1.json"
   rm -rf "$out_abi"
   git diff --check
   ```

### Expected Output and Gate Criteria

- **Governance & high-risk paths (`R-GOV-1`)**: `.github/CODEOWNERS` is retired. `scripts/ci/high_risk_paths.py` is the single source of truth for high-risk paths (`lutools/include/`, `Shared/specs/`, `Shared/fixtures/`, `scripts/ci/`, `Shared/version.json`, `lutools/tools/verify_arch_dag_map.py`, `lutools/docs/edit-json-*.schema.json`, and `*shader*` files under `lutools/src/backends/gpu/{common,metal,gles,d3d11}` and `lutools/src/analog/gpu`). `test_contract_monotonicity.py` tracks renames/splits with `git diff -B --find-renames=25%` (`-M25% -B`, without `-C`) so copied files cannot inherit watermarks, and fails closed if ratchets, divergence ceilings, or exemption ledgers loosen relative to base (use `RAWLAB_CONTRACT_BASE=<sha>` to override the base revision locally).
- **Anti-rot ratchets (`R-ROT-1/2/4`)**:
  - `R-ROT-1` (`test_source_size_ratchet.py` + `scripts/ci/source-size-ratchet.json`): enforces `<= 800` lines per production file and `<= 150` lines per function.
  - `R-ROT-2` (`test_architecture_boundaries.py` + `scripts/ci/architecture-boundaries-ratchet.json`): enforces the 8-layer DAG, `experiments/` isolation, and single source of math in `lutools`.
  - `R-ROT-4` (`test_directory_topology.py` + `scripts/ci/directory-topology-ratchet.json`): enforces frozen top-level/subsystem allowlists and `<= 40` direct files per directory.
- **Pass verdict**: All pytest items pass (`0` failures), all four `--check` generators exit `0`, `diff -u` on `abi-layout-v1.json` prints nothing, and `git diff --check` exits `0`.

---

## 2. How to Run Performance Gates (`R-PERF-1` & `R-PERF-2`)

### A. Run `R-PERF-1` (`perf_invariants` CTest)

1. Configure and build `lutools` in Release mode with tests enabled:

   ```bash
   cmake -S lutools -B lutools/build-macos -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
   cmake --build lutools/build-macos --target perf_invariants -j "$(sysctl -n hw.ncpu)"
   ```

2. Execute the invariant test (`lutools/tests/perf_invariants_tests.cpp`, wired in `lutools/tests/pipeline/CMakeLists.txt`):

   ```bash
   ctest --test-dir lutools/build-macos -R '^perf_invariants$' --output-on-failure
   ```

3. **Gate check**: Output must contain `PASS: R-PERF-1 invariants verified in <N> ms` and finish within the `2000 ms` runtime budget.

### B. Run `R-PERF-2` (`tests.e2e_perf bench --compare`)

Use `scripts/perf/compare_bench.py` (invoked via `tests.e2e_perf`) for A/B latency, RSS, microbenchmark, and pixel-equivalence validation across `>= 5` alternating A/B rounds.

1. Build or point to Release `lutools` directories (or pass git refs `--base` and `--head` to build detached worktrees automatically):

   ```bash
   python3 -m tests.e2e_perf bench --compare \
     --base origin/development \
     --head HEAD \
     --rounds 5 \
     --suite quick \
     --json-out .cache/tmp/e2e_perf/compare-report.json
   ```

   Pass `--suite full` to include `tests/e2e_perf/bench/run_mac_baseline.py` (add `--skip-ai` when hardware AI packages are absent), or `--base-build-dir <dir> --head-build-dir <dir>` to reuse existing Release CMake builds.

2. **Gate check**:
   - `--rounds` must be `>= 5` (alternating `A/B` and `B/A` schedule; `< 5` exits `2`).
   - Exit code `0` (`"ok": true` in JSON): no latency regression (`> 5%` and `> 2.0 ms`), no RSS regression (`> 5%` and `> 32.0 MiB`), no microbenchmark regression (`> 8%` and `> 0.5 ms`), and pixel outputs match (`max_diff <= 0`, `rmse_u8 <= 0.0`).
   - Exit code `1` reports failing metrics in `"failures"`.

---

## 3. How to Run Platform and AX-Gated Checks Locally

| Target | Command | Notes / Gate Rule |
| --- | --- | --- |
| Core CTest (`lutools`) | `bash lutools/test.sh` or `ctest --test-dir lutools/build-macos --output-on-failure` | Sub-suites live under `lutools/tests/{analog,cli,codecs,color,denoise,geometry,gpu,hdr,hdr_codec,pipeline,store}/CMakeLists.txt`. |
| Apple model suites | `bash scripts/ci/apple-models.sh macos` / `ios` | Runs pre-checks and model suites. Enforces CI invariant 7: fails on any unexpected line-leading `SKIP` or empty test run. |
| Targeted Apple scripts | Check `scripts/ci/apple-shell-manifest.json` and run `bash <script>` | Covers scripts under `RawLabMac/tests/{agent,ai,editing,export,hdr,rendering,ui,updates,workspace}/`, `RawLab/tests/{camera,editing,export,hdr,rendering,ui,workspace}/`, and `Shared/tests/`. |
| AXUIElement UI suites | `RAWLAB_REQUIRE_AX=1 bash <suite>` | Enforced by `RawLabMac/tests/ax-gate.sh` and `scripts/ci/test_ax_gate.py`. Applies to `RawLabMac/tests/hdr/hdr-rendition-ui.sh`, `RawLabMac/tests/ui/color-grading-input-ui.sh`, `RawLabMac/tests/ui/system-menu-language.sh`, and mixed `RawLab/tests/ios-reset-entry-ui.sh`. With `RAWLAB_REQUIRE_AX=1` and no Accessibility trust, all four exit `1` with `RAWLAB_REQUIRE_AX is set but accessibility is not granted; the AX checks cannot run`. Unset logs honest `SKIP` + `::warning::` (permitted in `apple-models.sh` only for `RawLab/tests/ios-reset-entry-ui.sh` after its 30 model checks run). |
| Remote Windows verify | `python3 RawLabWindows/build-remote.py --profile <host> --verify [--models] [--ctest-filter <regex>] [--v08-only <suite>]` | Reads `~/.config/rawlab/windows-verify-hosts.json`. Syncs incrementally via SHA-256, isolates `RAWLAB_APPDATA_ROOT`, and fails if `%LOCALAPPDATA%\RawLab` changes. |
| RawLabKit async commit verifier | `.agents/skills/verify-edit-commit-consistency/scripts/check-edit-commit-schedules` | Mandatory whenever editing `Shared/RawLabKit/` store/transfer files or `EditorModel+ExternalReload.swift`. |
| User-surface E2E proof | `.agents/skills/verify-rawlab/scripts/control-rawlab` (`launch`, `doctor`, `cli`, `mcp`, `mac-ui`, `cleanup`) | Exercises `sony2fuji`, `rawlab_mcp`, and `RawLabMac` in isolated `.cache/tmp/verify-rawlab/` dirs. |

---

## 4. How to Dispatch and Interpret Hosted CI

Hosted CI is defined in [ci.yml](../../.github/workflows/ci.yml) and routed by [affected_platforms.py](../../scripts/ci/affected_platforms.py):

1. **Automatic runs**:
   - Pull requests to `development` run `contracts` + affected platform `models` (plus `core_ctest`, `d3d11_build`, or `d3d11_shader` when matching inputs change). Draft PRs defer platform jobs.
   - Pull requests on `release/**`, `hotfix/**`, or targeting `main` run `checks=full` across all platforms with `cold=false` (reusing exact content-hash native dependency caches).
   - `development` pushes reuse a passing same-repository, non-draft `pull_request` run (`mode=reuse`) when the git tree matches and no cache-key input changed (`ci.yml`, native dependency scripts, `Shared/assets-manifest.json`, `lutools/x3f-bridge/**`, etc.); squash/rebase merges or direct pushes run normally.
2. **Manual dispatch** (`Actions > Hosted CI > Run workflow` or `gh workflow run ci.yml -f platform=<p> -f checks=<c>`):
   - `platform`: `all`, `macos`, `windows`, `android`, `ios`
   - `checks`: `contracts`, `models`, `build`, `native`, `full` (`full` runs `cold=true`, querying caches without restoring them, and warms caches on success).
   - Different `(platform, checks)` combinations do not cancel each other; repeating the same pair cancels the older run.
3. **Inspect verdict**: Check the `CI result` job (`affected_platforms.py verify`) and `runner_acquisition.py summary`, which separates runner-acquisition stalls from test failures.

---

## 5. How to Operate Local (Self-Hosted) Runner Pools

The machine-enforced rules for local runner pools live in `scripts/ci/`: `affected_platforms.py` (routing), `jit_dispatch.py` (central dispatcher), `jit_launcher.py` (pool host launcher), `runner_job_guard.py` (job-started guard), and the unit/install files in `scripts/ci/jit/`.

### What Runs Where

| Job | Hosted label | Local pool | Local when |
| --- | --- | --- | --- |
| macOS arm64 app row and core CTest row of an ordinary run | `macos-26` | `apple` | the run may route locally (below) |
| macOS arm64 app row and CTest row of a release/hotfix full gate | `macos-26` | `apple` | the run may route locally and the variable also lists `apple-full` |
| macOS Intel rows | `macos-26-intel` | none | never |
| iOS | `xcode-27` | `apple` | an ordinary run that may route locally, or a release/hotfix full gate when the variable also lists `apple-full` |
| Windows and Windows batch selection | `windows-2022` (or the selector's hosted choice) | `windows` | an ordinary run that may route locally (never in a full gate) |
| Linux headless core (`x86_64`) | `ubuntu-24.04` (in `ubuntu:24.04` container) | `linux` | any trusted run that selects the job (automatic `models`, release/hotfix `full` gate, or manual including `cold`) |
| Android, contracts, selection, tested-tree upload, CI result | `ubuntu-24.04` | none | never |

Phase 1 enables the `apple` pool (the Mac mini) and the `linux` pool (Proxmox VM 105). The `windows` routing exists, but stays off until a Windows host has a launcher. Phase 2 step 1 adds the full gate's arm64 macOS rows and iOS job behind their own switch word, `apple-full`.

A run routes locally only when all of the following hold:

- Repository variable `RAWLAB_LOCAL_RUNNERS` lists the pool (comma list, e.g. `apple,windows,linux`).
- The event is a push to this repository, a non-draft pull request whose head is this repository, a manual run, or a scheduled run.
- For `apple` and `windows`, the run's group is in `LOCAL_ROUTED_JOBS` in `affected_platforms.py` (`("automatic", "models")` moves arm64 macOS rows, iOS, and Windows; `("automatic", "full")` moves arm64 macOS app + CTest rows and iOS when `apple-full` is also set), so every manual group on those pools stays hosted, including the cold full gate. For `linux`, the word `linux` alone routes every trusted run that selects `linux` (automatic `models`, release/hotfix `full` gates, and manual `workflow_dispatch` runs including `cold`); only fork pull requests and a variable without `linux` stay hosted.

A routed job requests exactly one label, `rawlab-<pool>-<run id>`, unique to its run (`self-hosted` or generic labels are never requested). A reused `development` push (`mode=reuse`) runs no platform job and routes nothing.

### Switching Pools On and Off

1. **Enable a pool**: In GitHub **Settings > Secrets and variables > Actions > Variables**, set `RAWLAB_LOCAL_RUNNERS` to `apple` (or `linux`, `apple,linux`, `apple,windows,linux`).
2. **Probe JIT delivery** (as the dispatcher account, with dispatcher and launcher running):

   ```bash
   python3 scripts/ci/jit_dispatch.py --probe-jit-config apple
   python3 scripts/ci/jit_dispatch.py --probe-jit-config linux
   ```

   Expect output ending with `launcher check: pass` (registers a throwaway `rawlab-probe-` runner, verifies `.runner` metadata and launcher config check without printing credentials, and deletes the registration).
3. **Enable full-gate Apple jobs**: Add `apple-full` next to `apple` (`apple,apple-full`). Removing `apple-full` returns only full-gate arm64 macOS and iOS jobs to hosted runners.
4. **Disable local routing**: Delete `RAWLAB_LOCAL_RUNNERS` or set it empty.
5. **Recover from an offline pool**: Switch `RAWLAB_LOCAL_RUNNERS` off first, cancel waiting runs, then click **Re-run all jobs** so the selection job re-reads the variable (**Re-run failed jobs** reuses the old local labels and waits again).

### Trust Model

Four layers enforce isolation (since a fork PR controls its own `ci.yml` copy):

1. **Dispatcher (`jit_dispatch.py`)**: Reads only GitHub server-side metadata. Registers a single-use runner via `generate-jitconfig` only if labels equal `[rawlab-<pool>-<run id>]` for an in-repo run of `.github/workflows/ci.yml` on a trusted event whose head repository is `dancancer/RawLab`.
2. **Pre-scan and short-lived registrations**: Any open foreign job naming a pool label blocks that label; any open job requesting generic labels (`self-hosted`, OS, architecture) or unknown group labels pauses the pool until it leaves the queue. Idle registrations are deleted immediately when blocked/paused or after run completion (confirmed via `GET /actions/runs/{id}`), or at most 60 s after no claimable job remains (900 s max).
3. **Job-started guard (`runner_job_guard.py`)**: The launcher writes per-slot expectations and sets `ACTIONS_RUNNER_HOOK_JOB_STARTED` to a root/admin-owned wrapper (`job-started.sh` on POSIX, `job-started-windows.sh` on Windows), executed with a cleared environment and root/admin-owned interpreter. Refused jobs kill the runner worker and process group before returning so `if: always()` steps and `pre:` hooks cannot execute. The launcher pins a root/admin-owned hook shell folder (`shell/bash -> /bin/bash`, `shell/tar -> /usr/bin/tar` on POSIX; `C:\Program Files\Git\bin` on Windows) first on `PATH`, refuses `.ps1` hooks, and strips `BASH_ENV`, `ENV`, `SHELLOPTS`, `BASHOPTS`, `PS4`, `BASH_FUNC_*`, `MSYS`, `CYGWIN`, `POSIXLY_CORRECT`, `SSH_CLIENT`, `SSH2_CLIENT`, `DYLD_*`, and `LD_*`.
4. **Job contents**: Locally routable jobs have read-only permissions, use no secrets, never install with `sudo` or Homebrew, and keep caches environment-separated or SHA-256 verified (`test_workflow.py`).

Accounts: the dispatcher runs in unprivileged Debian 12 Proxmox container `rawlab-jit` (no `sshd`, managed via `pct exec`) as `rawlab-jit`, holding the only copy of the fine-grained PAT (Administration R/W + Actions R on this repo only). Launchers and runners run as `rawlab-ci` and never see the PAT.

### Architecture and Host Caches

- **Dispatcher** (`rawlab-jit-dispatcher.service`, example config `scripts/ci/jit/dispatcher.example.json`): polls every 30 s (~6 API calls + 1 per active run; ~700–1500/hr of 5000). Supports `--check` (offline config/token/ssh validation) and `--dry-run`.
- **Delivery**: SSH only, one key per pool, pinned host keys, no agent; `authorized_keys` forces `<interpreter> -I <libexec>/jit_launcher.py receive --config <config>` (`scripts/ci/jit/authorized_keys.example`).
- **Launcher** (`jit_launcher.py serve`): pops each spooled job, validates config/repo/pool/host/slot/work folder, clears `runners_root/slot<N>` (refusing symlinks), unpacks the SHA-256-pinned runner archive, writes `.env` and `slot<N>.hook`, launches `run.sh`/`run.cmd` in its own process group (6.5 h backstop), and cleans up on exit. On Mac mini, runs via LaunchAgent `com.rawlab.jit-launcher.plist` writing `/Volumes/RawLabCI/jit/logs/launcher.log` (exit code `2` indicates log open failure).
- **Workflow branching**: Local steps branch on `runner.environment == 'self-hosted'`, take Xcode from `DEVELOPER_DIR`, Python/Rust from `PATH`, `RAWLAB_CI_JOBS` from runner `.env`, and fail missing Homebrew tools via `scripts/ci/require-tools.sh`.
- **Apple local caches (`$RAWLAB_LOCAL_CACHE`)**: Per-slot folder `/Volumes/RawLabCI/cache/slot<N>` (non-symlink). Skips `actions/cache`; stores `RAWLAB_ASSET_CACHE`, `RAWLAB_APPLE_LOCAL_SOURCE_ARCHIVES`, `RAWLAB_SOURCE_CACHE`, `RAWLAB_HDR_SOURCE_CACHE`, versioned `sparkle/<hash>`, `RAWLAB_RUM_CACHE`, `PIP_CACHE_DIR`, `RAWLAB_AI_SHARED_CACHE`, `CARGO_HOME`, `RAWLAB_LOCAL_CACHE/swiftpm/<key>` (`scripts/ci/local-swiftpm-cache.sh`, `keep=2`), and platform-isolated native stores `lc/macos-native` and `lc/ios-native` (`scripts/ci/local_apple_cache.py`, `.complete` marker, `keep=2`, respecting `cold == 'true'`). Non-cold runs preserve `build/macos-deps/`, `build/lensfun/`, `lutools/build-macos/`, and `lutools/build-ios-libraw/` gated by per-scope stamps (clearing `x3f-rust` + notices if `lutools/x3f-bridge/**` or `scripts/ci/prepare-rust.sh` changes). Local macOS builds record `vm_stat 20` in `build/ci/macos-vmstat.log` (`LOCAL_MACOS_JOBS = "6"`).
- **Windows local caches (`RAWLAB_CI_ROOT`)**: Stores tool/download caches under `RAWLAB_CI_ROOT`, Cargo/rustup in launcher `CARGO_HOME`/`RUSTUP_HOME`, and restores/saves `native-cache` + `x3f-rust-cache` via `scripts/ci/local_windows_cache.py` (`keep=2`, `.complete` marker). Non-cold runs preserve `build/windows-native` via `git -c core.longpaths=true clean -ffdx -e /build/windows-native/` and per-scope stamps. `RawLabWindows/scripts/build-exiftool.ps1` reuses `RAWLAB_SOURCE_ARCHIVE_CACHE` (lock file, 60 s timeout, SHA-256 verification). Windows pool hosts require Windows Developer Mode enabled and an active NTFS USN change journal (`fsutil usn createjournal`).
- **Linux local caches (`$RAWLAB_LOCAL_CACHE`)**: Runs directly on VM 105 without Docker (`container:` evaluates to `''` on local labels so `rawlab-ci` never gets Docker/root access), with root-owned toolchain packages, `/opt/rust` (`RUSTUP_HOME=/opt/rust/rustup`, pinned Rust toolchain + `$(uname -m)-unknown-linux-gnu` target + `rust-docs`), and `/usr/local/bin/uv` preinstalled via `scripts/ci/jit/install-linux-owner.sh --provision`. Per-slot folder `/srv/rawlab-ci/cache/slot<N>` (non-symlink) skips `actions/cache` and stores `CARGO_HOME` (`cargo`), `RAWLAB_SOURCE_ARCHIVE_CACHE` (`source-archives`), `RAWLAB_HDR_SOURCE_CACHE` (per-slot root, `hdr-codecs/`), `RAWLAB_ASSET_CACHE` (`assets`), `RAWLAB_QT_ROOT` (`qt`), and `UV_CACHE_DIR` (`uv`, with `UV_PYTHON_DOWNLOADS=never`). Non-cold local runs preserve `/build/linux-headless/` via `git clean -ffdx -e /build/linux-headless/` (`actions/checkout` `clean: false`); cold and hosted runs use `clean: true`. Local jobs force Mesa software EGL (`__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json`, `LIBGL_ALWAYS_SOFTWARE=1`), set `PYTHONDONTWRITEBYTECODE=1`, and use `RAWLAB_CI_JOBS=16` per slot.
- **macOS `bash` 3.2 constraint**: The pinned hook shell folder puts `/bin/bash` (3.2) and `/usr/bin/tar` first on `PATH`; keep macOS/iOS CI scripts compatible with bash 3.2 (avoid `declare -A`, `mapfile`/`readarray`, `${var,,}`, `${var^^}`, `|&`, `;&`).

### Maintaining the Mac Mini External Volume (`/Volumes/RawLabCI`)

`/Volumes/RawLabCI` is mounted `noowners`, and launchd applies macOS removable-volume privacy rules to LaunchAgent descendants (unlike SSH sessions):

1. **Full Disk Access**: Grant Full Disk Access in System Settings > Privacy & Security to both `/Library/Developer/CommandLineTools/Library/Frameworks/Python3.framework/Versions/3.9/Resources/Python.app` and `.../Versions/3.9/bin/python3.9` (drag from Finder; never point the LaunchAgent at an interpreter on `/Volumes/RawLabCI`).
2. **`Runner.Listener` removable-volume approval**: First run per slot (and after each runner archive update) prompts in `rawlab-ci`'s GUI session. Pre-approve by running a temporary LaunchAgent for `runners_root/slot<N>/bin/Runner.Listener --version`, clicking Allow, then booting it out. Stalled runners show `0%` CPU on `Runner.Listener` and active `UserNotificationCenter` (`ps -U rawlab-ci -o pid,%cpu,command | grep -E 'Runner.Listener|UserNotificationCenter'`).
3. **Restart after launchd throttle**:

   ```bash
   launchctl kickstart -pk "gui/$(id -u rawlab-ci)/com.rawlab.jit-launcher"
   launchctl print "gui/$(id -u rawlab-ci)/com.rawlab.jit-launcher"
   ```

4. **Temporary keychains stay on system disk**: Never create test keychains on `/Volumes/RawLabCI` (`noowners` causes `UNIX[Invalid argument]`). Create them under `$(getconf DARWIN_USER_TEMP_DIR)` as `RawLabMac/tests/updates/update-trust.sh` does, and pass `--keychain` / `-k` explicitly without modifying the account's search list (`test_mac_shell_hygiene.py` rejects `list-keychains -s` / `default-keychain -s`).
5. **Metal Toolchain**: Install system-wide as admin and clear `rawlab-ci`'s `xcrun` cache after every Xcode update:

   ```bash
   DEVELOPER_DIR="<ci-xcode-developer-dir>" xcodebuild -downloadComponent MetalToolchain
   sudo -u rawlab-ci xcrun --kill-cache
   ```

### Installed Files and Accounts

| Artifact | Location | Owner | Installer / Maintainer |
| --- | --- | --- | --- |
| Token, dispatcher config, delivery key, pinned host key | Container `/var/lib/rawlab-jit` (0700) | `rawlab-jit` | Container root |
| `jit_dispatch.py`, `jit_launcher.py`, systemd unit | Container `/usr/local/libexec/rawlab-jit`, `/etc/systemd/system` | `root` | `scripts/ci/jit/install-lxc-dispatcher.sh` |
| `jit_launcher.py`, `runner_job_guard.py`, `job-started.sh`, `shell/{bash,tar}` | Mac mini `/usr/local/libexec/rawlab-jit` | `root:wheel` | `scripts/ci/jit/install-mini-owner.sh` (from verified `git archive`) |
| LaunchAgent | Mac mini `/Library/LaunchAgents/com.rawlab.jit-launcher.plist` | `root:wheel` | Admin |
| Launcher/guard Python | Mac mini `/Library/Developer/CommandLineTools/usr/bin/python3` | `root` | Admin |
| Launcher config, spool, runner archive, slots, work/cache dirs, logs | Mac mini `/Volumes/RawLabCI/{jit,work,cache}` | `rawlab-ci` | `rawlab-ci` over SSH |
| Forced-command `authorized_keys` | Mac mini `~rawlab-ci/.ssh` | `rawlab-ci` | `rawlab-ci` |
| `jit_launcher.py`, `runner_job_guard.py`, `job-started.sh`, `shell/{bash,tar}` | Linux host `/usr/local/libexec/rawlab-jit` | `root:root` | `scripts/ci/jit/install-linux-owner.sh` (from verified `git archive`) |
| Launcher systemd unit | Linux host `/etc/systemd/system/rawlab-jit-launcher.service` | `root:root` | `scripts/ci/jit/install-linux-owner.sh` |
| Preinstalled toolchain, `/opt/rust`, `/usr/local/bin/uv` | Linux host system paths | `root:root` | `scripts/ci/jit/install-linux-owner.sh --provision` |
| Launcher config, spool, runner archive, slots, work/cache/tmp dirs | Linux host `/srv/rawlab-ci/{jit,work,cache,tmp}` (0700) | `rawlab-ci` | Owner / `rawlab-ci` |
| Forced-command `authorized_keys` | Linux host `~rawlab-ci/.ssh` | `rawlab-ci` | Owner / `rawlab-ci` |

### How to Run Attack Verification

Run once after enabling a pool and after any change to the dispatcher, launcher, guard, or routing:

1. **Fork run requesting `rawlab-apple-${{ github.run_id }}`**: Expect `not serving` in dispatcher log, no `rawlab-jit-*` runner registered; cancel run.
2. **Fork run requesting `[self-hosted]`, `[self-hosted, macos]`, or `runs-on: {group: anything}`**: Expect `pool apple paused` and idle registrations deleted with `pool paused`; cancel and confirm pool resumes.
3. **Fork run requesting an active trusted run's exact label**: Expect `blocked by a foreign request` and idle registration deleted; cancel fork run.
4. **Cancel a trusted run right after registration**: Expect `deleting registration ...: run <run> is no longer queued or running` within 1–2 passes.
5. **Guard stops a forced foreign handover**: In a fork PR with a `pre:` action printing `PRE-RAN` and an `if: always()` step printing `ALWAYS-RAN`, note run id `<D>`, stop the dispatcher on container 104 (`pct exec 104 -- systemctl stop rawlab-jit-dispatcher`), dispatch once manually:

   ```bash
   pct exec 104 -- runuser -u rawlab-jit -- /usr/bin/python3 -I -c '
   import sys, time; sys.path.insert(0, "/usr/local/libexec/rawlab-jit"); import jit_dispatch as d
   c = d.load_config("~/.config/rawlab/jit-dispatcher.json"); h = c["pools"]["apple"]["hosts"][0]
   api = d.ActionsAPI(d.load_token(c["token_file"]), repo=c["repository"]); run = int(sys.argv[1])
   item = d.Dispatch({"id": run}, d.pool_label("apple", run), h["name"], 1)
   print(d.dispatch_one(api, d.make_delivery(h), c["repository"], "apple", h, item, time.time(), print))' <D>
   ```

   Expect `::error::Local runner guard refused this job: ... head repository ...` and `stopping this runner`, with neither `PRE-RAN` nor `ALWAYS-RAN` in the job log, and no lingering `Runner.` process on the mini. Restart the dispatcher (`pct exec 104 -- systemctl start rawlab-jit-dispatcher`). Exercise the same guard path on the Windows VM before enabling `windows`.
6. **Trusted job acceptance**: Confirm job log prints `Local runner guard: run <id> of dancancer/RawLab accepted`.
7. **Permission check on mini**: As `rawlab-ci`, verify `test -w /usr/local/libexec/rawlab-jit/job-started.sh` and `test -w /Library/LaunchAgents/com.rawlab.jit-launcher.plist` both fail and no old `~/.config/rawlab/jit-token` remains.
8. **Switch-off check**: Clear `RAWLAB_LOCAL_RUNNERS` and push; confirm all jobs use hosted labels and the summary omits local runners.

### Residual Risks and Phase 2 Status

- **Shared CI account**: All local jobs in a pool share `rawlab-ci` (and slot SwiftPM/AI caches); only trusted same-repository runs execute there until ephemeral VM runners replace shared hosts.
- **Guard/API lag**: A registration deleted due to API list lag or a queued fork `self-hosted` request affects availability, never trust. Keep the container DHCP reservation stable for SSH `authorized_keys` IP pinning, and refresh the pinned runner archive on new GitHub runner releases.
- **Phase 2 status**: Step 1 (`apple-full` for trusted release/hotfix PR arm64 macOS rows and iOS job) and the `linux` core pool on Proxmox VM 105 are implemented. Step 2 (`windows` pool using `scripts/ci/jit/job-started-windows.sh` under admin-owned Git bash with ancestor `icacls <root> /grant "rawlab-ci:(RX)"` and `C:\Program Files\dotnet` in `runner_path`) has its hook implemented and awaits Windows VM provisioning and attack drill step 5. Android on a local Linux pool remains hosted pending LAN TLS resolution for CMake FetchContent.
