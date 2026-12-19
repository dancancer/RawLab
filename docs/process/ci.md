# CI: Local Runner Pools

This page covers the local (self-hosted) runner pools of `.github/workflows/ci.yml`. The older
hosted CI verification SOP stays in git history (`docs/process/ci.md` at `079a60a7b`). The
machine-enforced rules live in `scripts/ci/`: `affected_platforms.py` (routing),
`jit_dispatch.py` (central dispatcher), `jit_launcher.py` (pool host launcher),
`runner_job_guard.py` (job-started guard), the service and install files in `scripts/ci/jit/`,
and their tests.

## What Runs Where

| Job | Hosted label | Local pool | Local when |
| --- | --- | --- | --- |
| macOS arm64 app row and core CTest row of an ordinary run | `macos-26` | `apple` | the run may route locally (below) |
| macOS arm64 app row and CTest row of a release/hotfix full gate | `macos-26` | `apple` | the run may route locally and the variable also lists `apple-full` |
| macOS Intel rows | `macos-26-intel` | none | never |
| iOS | `xcode-27` | `apple` | an ordinary run that may route locally (never in a full gate) |
| Windows and Windows batch selection | `windows-2022` (or the selector's hosted choice) | `windows` | an ordinary run that may route locally (never in a full gate) |
| Android, contracts, selection, tested-tree upload, CI result | `ubuntu-24.04` | none | never |

Phase 1 enables only the `apple` pool (the Mac mini). The `windows` routing exists, but stays off
until a Windows host has a launcher. Phase 2 step 1 adds the full gate's two arm64 macOS rows behind
their own switch word, `apple-full`.

A run may route locally only when all of these hold:

- the repository variable `RAWLAB_LOCAL_RUNNERS` lists the pool (comma list, e.g. `apple,windows`);
- the event is a push to this repository, a non-draft pull request whose head is this repository,
  a manual run or a scheduled run;
- the run's group is in `LOCAL_ROUTED_JOBS` in `affected_platforms.py`, which also names the jobs
  it may move. The ordinary automatic `models` run moves its arm64 macOS rows, iOS and Windows
  (phase 1). The automatic `full` gate of a release or hotfix pull request (`cold=false`: it reuses
  an exact native dependency cache) moves only its arm64 macOS app row and CTest row, and only when
  the variable also lists the pool's switch word for it, `apple-full` (phase 2 step 1). Every manual
  group stays hosted, among them the cold full gate the release guide dispatches.

A routed job asks for exactly one label, `rawlab-<pool>-<run id>`, unique to its run. No job ever
asks for `self-hosted` or another generic label. The checks a run selects never depend on where it
runs: only the runner labels differ, and the CI result job rejects a local label outside these rules.

A development push that reuses the tree a pull_request run already tested (selection mode `reuse`,
see `integration-workflow.md`) runs no platform job, so it routes nothing and the dispatcher has
nothing to serve or wait for; the CI result job rejects a local label in a reused result. The
reused pull_request run may itself have run locally: the checks are the same either way.

## Switching On and Off

- **On**: set the repository variable `RAWLAB_LOCAL_RUNNERS` to `apple` (phase 1; later `windows`
  or `apple,windows`) under Settings > Secrets and variables > Actions > Variables. The dispatcher
  and the pool's launcher must be running, and `jit_dispatch.py --probe-jit-config <pool>` (as the
  dispatcher account) must end with `launcher check: pass`: it registers one runner with a random
  `rawlab-probe-` label no job asks for, prints the HTTP status, the runner's id, name and labels
  (GitHub's default labels included), the config's file names and, from `.runner`, its key names
  and the `GitHubUrl`, `AgentName` and `WorkFolder` values, runs the launcher's runner config
  check on it and deletes the registration. It never prints a credential or the config.
- **Full gate rows**: add `apple-full` next to `apple` (`apple,apple-full`). The word alone routes
  nothing, and without it a release or hotfix full gate routes exactly as hosted-only CI did
  (pinned by `test_the_full_gate_moves_only_its_arm64_rows_and_only_with_its_own_switch`).
  Removing the word returns only the full gate rows to hosted runners; ordinary runs keep their
  local routing.
- **Off**: delete the variable or set it empty. New runs then route exactly as hosted-only CI did
  (pinned by `test_switched_off_routing_is_exactly_todays_hosted_routing`).
- **A pool is offline**: switch it off first. Jobs already routed to it keep waiting (GitHub drops
  them after 24 hours). Cancel such a run, then use **Re-run all jobs**: that reruns the selection
  job, which reads the variable again. **Re-run failed jobs** reuses the old routing and waits again.

## Trust Model

A fork pull request controls its own copy of `ci.yml`, including `runs-on` and the selector code,
so neither decides whether code runs on a local machine. Four layers do:

1. **Dispatcher** (`jit_dispatch.py`, the gate). It reads only GitHub's server-side metadata. A
   queued job starts a runner only if its labels are exactly `[rawlab-<pool>-<run id>]` and run
   `<run id>` is in this repository, from `.github/workflows/ci.yml`, a trusted event, and its head
   repository is this repository. Each runner is registered just in time for that one label and
   takes one job.
2. **Pre-scan and short-lived registrations**. Any other open job that names a pool label blocks
   that label; one that asks only for generic labels a local runner carries (`self-hosted`, OS,
   architecture), or an untrusted one whose labels are not known (`runs-on: {group: ...}`), pauses
   the pool until it leaves the queue. Such runs are logged, not cancelled, so the token needs no
   Actions write. A registration that is not running a job exists only while its own trusted job
   waits for it: it is deleted at once when its label is blocked, the pool pauses or its run has
   finished (completed or cancelled: missing from the active run lists and confirmed with
   `GET /actions/runs/{id}`, because the lists can lag behind a run that just started its job), and
   60 s after no claimable job is left for its label.
3. **Job-started guard** (`runner_job_guard.py`). The launcher writes the expected repository and
   run id next to each runner and points `ACTIONS_RUNNER_HOOK_JOB_STARTED` at the admin/root-owned
   wrapper (`job-started.sh` on POSIX, `job-started-windows.sh` on Windows), which runs the guard
   with a cleared environment and an admin/root-owned interpreter. A failing hook alone only marks
   the job failed: the runner still runs `if: always()` steps and action `pre:` scripts (runner
   v2.339.1, `JobExtension.cs` / `StepsRunner.cs`). So a guard that refuses a job (another run, a
   fork payload, another workflow, or a missing expectation) kills the runner's worker and the
   launcher-started process group before returning, and the wrapper does the same if the guard
   cannot run. No step of that job runs. The runner finds the `.sh` hook's shell on `PATH` (`bash`,
   falling back to `sh`), and CI-owned folders such as `cargo/bin` and the venv are on that `PATH`,
   so the launcher puts a root/admin-owned hook shell folder (`shell/bash -> /bin/bash`; Windows:
   `C:\Program Files\Git\bin`, holding admin-owned `bash.exe`) first on every runner's `PATH` and
   refuses to start a runner with a `.ps1` hook or whose hook shell would be anything else (or is
   owned/writable by a non-admin account). On macOS and Linux that folder also holds
   `shell/tar -> /usr/bin/tar`, and the launcher checks it the same way: the worker unpacks the
   job's actions with the first `tar` on the jobs' `PATH` during "Set up job", before the hook runs
   (on Windows the runner unpacks action archives with .NET `ZipFile`). The launcher never passes
   `BASH_ENV`, `ENV`, `SHELLOPTS`, `BASHOPTS`, `PS4`, `BASH_FUNC_*`, `MSYS`, `CYGWIN`,
   `POSIXLY_CORRECT`, `SSH_CLIENT`, `SSH2_CLIENT`, `DYLD_*` or `LD_*` to a runner or writes them
   into its `.env`.
4. **Job contents**. Jobs that can run locally have read-only permissions, use no secrets, never
   install with `sudo` or Homebrew, and keep machine-specific cache keys apart from hosted ones
   (`test_workflow.py`: every cache of a locally routable job is environment-separated or checked
   by SHA-256 on use).

Accounts: the dispatcher runs in its own Proxmox container `rawlab-jit` (unprivileged Debian 12,
no sshd, managed only with `pct exec` from the Proxmox host), as the system account `rawlab-jit`.
That container never runs CI jobs and holds the only copy of the fine-grained PAT (this repository
only; Administration read/write and Actions read). Administration write can change settings or
delete the repository, so the token never sits on a machine or account that executes jobs.
Launchers and runners run as the CI account (`rawlab-ci`) and only ever receive one single-use
runner config at a time.

## Architecture

- **Dispatcher**: one process in the container, `rawlab-jit-dispatcher.service` (systemd, as
  `rawlab-jit`: `NoNewPrivileges`, `ProtectSystem=strict`, `ProtectHome`, `PrivateTmp`, no
  capabilities, nothing writable; logs in `journalctl -u rawlab-jit-dispatcher`). It reads
  `~rawlab-jit/.config/rawlab/jit-dispatcher.json` (example: `scripts/ci/jit/dispatcher.example.json`)
  and the token file next to it, both found from the account database. Each pass (default every
  30 s) lists active runs, their jobs and the repository's runners, then registers runners with
  `generate-jitconfig` (`labels: [label]`, `runner_group_id: 1`, a unique name and the slot's
  absolute work folder). A pass costs about 6 API calls plus one per active run; at 30 s that is
  about 700-1500 calls an hour of the account's shared 5000. A registration whose hand-off fails is
  deleted at once and that host backs off (60 s, doubling to 15 minutes); idle registrations are
  deleted as described under "Trust Model", or after 900 s at the latest. The dispatcher refuses to
  run inside a CI job and never logs the token or a runner config; `--check` validates the config,
  the token file and the ssh files without network, `--dry-run` decides without registering or
  deleting.
- **Default labels**: `generate-jitconfig` documents `labels` as the custom labels to add and has
  no way to leave out the default `self-hosted`, OS and architecture labels; its documented response
  lists them as read-only labels. So a local runner is assumed to carry them, and the pre-scan pauses
  a pool for any foreign request of only such labels. The setup checklist reads a live registration's
  labels to confirm.
- **Pools, hosts and slots are configuration.** A pool lists hosts; a host has a name, slots, a
  work root and an ssh delivery. Runner names are `rawlab-jit-<pool>-<host>-s<slot>-<run id>-<hex>`,
  and the registered runners are the slot state: nothing is read back from a host. Adding a host, a
  slot or moving a pool to another machine is a config change on the dispatcher and that host.
- **Delivery**: ssh only, with one dedicated key per pool, pinned host keys, no agent and no user
  ssh config. The pool host's `authorized_keys` forces the key to run exactly
  `<interpreter> -I <libexec>/jit_launcher.py receive --config <config>` from the container's address
  (`scripts/ci/jit/authorized_keys.example`); `receive` checks the document and the runner config it
  carries (its `.runner` must name `https://github.com/dancancer/RawLab`, the document's runner name
  and the slot's work folder; only `.runner` and the credential files; ASCII key names, compared
  ignoring ASCII case as the runner does) and drops it into the CI account's own spool. That check
  catches a config delivered to the wrong runner, slot or repository, not a forged one: the
  credentials decide which registration the runner serves, and the job-started guard is the check
  that holds. The token never reaches a pool host. Phase 1: the Mac mini, as `rawlab-ci`.
- **Launcher** (`jit_launcher.py serve`, one per host, as the CI account): reads and deletes each job
  file at once, checks it against its own config (repository, pool, host, slot, label bound to the
  run id, work folder, and the same runner config check as `receive`), empties the slot's runner
  folder `runners_root/slot<N>` (refusing a symlink, after killing any process of the CI account
  that still runs something from it) and unpacks the SHA-256-pinned runner archive there afresh,
  writes `.env` and the expectation (`slot<N>.hook`), starts `run.sh` / `run.cmd` as its own process group, and records that
  process in a pid file for the guard (a runner whose pid file cannot be written is killed).
  `run.sh` and `run-helper.sh` call `dirname`, `readlink`, `cp` and `rm` by name before the listener
  reads `.env`, so the runner starts with only the hook shell folder and system folders on `PATH`
  (`/usr/bin:/bin:/usr/sbin:/sbin`; Windows: `System32`, `Windows`, `Wbem`). Its jobs get the hook
  shell folder followed by the config's `runner_path` through the one `PATH` line the launcher
  writes into `.env`, which the listener loads into its own environment before anything else and
  the worker and the hook inherit (`run.sh`, `run.cmd` and the listener never read a `.path` file;
  only the service wrapper `runsvc.sh` does). The runner config travels in
  `ACTIONS_RUNNER_INPUT_JITCONFIG` (the runner reads and clears it). One runner per slot at a time,
  because a slot's work folder persists between jobs; a 6.5-hour backstop stops a stuck runner; when
  a runner exits, the rest of its process group is killed and its slot folder emptied. The folder
  path stays the same for every runner of a slot because macOS approves the removable-volume access
  of `Runner.Listener` per executable path (see "Pool Host on an External Volume"); the
  registration name and label still change per runner, and each run keeps its own log. On the Mac mini it
  runs from the LaunchAgent `com.rawlab.jit-launcher.plist` in the CI account's login session,
  which iOS simulators need; it writes `/Volumes/RawLabCI/jit/logs/launcher.log`, opened by itself
  after the account check (no symlink, only a regular file; the agent has no `StandardOutPath`); it
  creates a missing log folder (0700) and refuses one that is a symlink. If it cannot open the log
  it exits with status 2, which `launchctl print gui/<uid>/com.rawlab.jit-launcher`
  shows as the last exit code. Later pools: `rawlab-jit-launcher.service` (Linux) and
  `install-jit-launcher.ps1` (Windows startup task).
- **Workflow on local runners**: steps branch on `runner.environment == 'self-hosted'`. Hosted
  paths are unchanged. Local runners take Xcode from `DEVELOPER_DIR`, Python and Rust from `PATH`,
  and job limits from `RAWLAB_CI_JOBS`, all set by the launcher config; missing Homebrew tools fail
  with `scripts/ci/require-tools.sh` instead of being installed. On the Mac mini, local macOS and
  iOS jobs use the Xcode 27.1 that the runner `.env` names; hosted macOS jobs use the image's default
  Xcode, and hosted iOS selects Xcode 27.1. On Windows, local runs install .NET into the slot's
  `RAWLAB_CI_ROOT`. Each job cleans its checkout, so phase 1 keeps the slot's git clone warm
  (incremental fetch), not build trees.
- **Apple local pool caches stay on the host**: the launcher gives every Apple runner a
  persistent cache folder per slot, `RAWLAB_LOCAL_CACHE` (Mac mini:
  `/Volumes/RawLabCI/cache/slot<N>`, set in `runner_env` and created like the other `slot_dirs`,
  refusing a symlink; the config is refused unless it names `{slot}` and is listed in `slot_dirs`).
  Local `macos` and `ios` jobs skip every remote `actions/cache` restore/save step when
  `runner.environment == 'self-hosted'`. Persistent download and tool caches (`RAWLAB_ASSET_CACHE`,
  `RAWLAB_SOURCE_ARCHIVE_CACHE`, `RAWLAB_SOURCE_CACHE`, `RAWLAB_HDR_SOURCE_CACHE`, versioned
  `RAWLAB_SPARKLE_CACHE`, `RAWLAB_RUM_CACHE`, `PIP_CACHE_DIR`, `RAWLAB_AI_SHARED_CACHE`) live under
  `$RAWLAB_LOCAL_CACHE`, Cargo stays in the launcher's `CARGO_HOME`, SwiftPM builds in
  `$RAWLAB_LOCAL_CACHE/swiftpm/<key>` (`scripts/ci/local-swiftpm-cache.sh`, keeping the 2 most
  recently used keys), and native dependency outputs are restored/saved locally through
  `scripts/ci/local_apple_cache.py` into platform-isolated buckets
  (`$RAWLAB_LOCAL_CACHE/lc/macos-native` and `$RAWLAB_LOCAL_CACHE/lc/ios-native`, exact-keyed with
  `.complete` and `keep=2`, respecting `cold == 'true'`). On non-cold local runs, both `macos` and
  `ios` preserve `build/macos-deps/`, `build/lensfun/`, `lutools/build-macos/`, and
  `lutools/build-ios-libraw/` across shared Apple slots (with standalone macOS models passing an
  isolated `RAWLAB_BUILD_DIR`, and iOS clearing framework `Licenses`/`Headers` before packaging),
  gated by a per-scope exact-key warm-tree stamp that is consumed before building and re-written
  only after a successful run (clearing `x3f-rust` + license files if `lutools/x3f-bridge/**` or
  `scripts/ci/prepare-rust.sh` changes; any key/scope mismatch, interrupted build, or `cold == 'true'`
  wipes that platform's warm directories and falls back to its local cache store). A local job
  without a valid `RAWLAB_LOCAL_CACHE` fails rather than building in the cleaned checkout. Hosted
  runners continue to use the GitHub cache service with unchanged keys.
- **Windows local pool caches stay on the host**: both `windows` and `windows-batch-selection`
  configure `RAWLAB_CI_ROOT` and `RAWLAB_CI_JOBS` from the runner `.env` and skip every remote
  `actions/cache` restore/save step when `runner.environment == 'self-hosted'`. Persistent tool
  and download caches (`PIP_CACHE_DIR`, `RAWLAB_ASSET_CACHE`, `RAWLAB_SOURCE_ARCHIVE_CACHE`,
  `RAWLAB_LENS_SOURCE_CACHE`, `RAWLAB_HDR_SOURCE_CACHE`, `RAWLAB_CI_LIBCLANG_DIR`, `.NET`) live
  under the slot's `RAWLAB_CI_ROOT`, Cargo/rustup stay in the launcher's `CARGO_HOME`/`RUSTUP_HOME`,
  and workspace build outputs (`native-cache`, including `hdr-codec`, and `x3f-rust-cache`) are
  restored/saved locally through `scripts/ci/local_windows_cache.py` (keyed by exact hash with a
  `.complete` marker, keeping the 2 most recently used keys per bucket, respecting `cold == 'true'`).
  On non-cold local runs, `windows` and `windows-batch-selection` keep `build/windows-native` warm
  across jobs on the same slot (`actions/checkout` with `clean: false` followed by
  `git -c core.longpaths=true clean -ffdx -e /build/windows-native/`), gated by a per-scope
  exact-key stamp that is removed before building and re-written only after a successful build;
  any key/scope mismatch, interrupted build, or `cold == 'true'` wipes `build/windows-native` and
  falls back to the local cache store (and warm hits without a matching local-store backup keep
  the warm tree while letting `save` backfill the store; `x3f-rust` warm-miss restores bump file
  mtimes so MSBuild relinks). `RawLabWindows/build-exiftool.ps1` also reuses
  `RAWLAB_SOURCE_ARCHIVE_CACHE` (with a lock file, 60 s download timeout, and SHA-256 verification
  before atomic move). Windows pool
  hosts also need Windows Developer Mode enabled (for non-admin symlink tests in `Windows models`)
  and an active NTFS USN change journal on the CI data volume (`fsutil usn createjournal`).
- **`bash` on the Mac mini is 3.2**: the hook shell folder (`shell/bash -> /bin/bash`) is first on
  every local job's `PATH`, so `shell: bash` steps and scripts started as `bash ...` get macOS's
  `/bin/bash` 3.2, whatever newer bash the runner's `PATH` holds further down (and `tar` is
  `/usr/bin/tar`, bsdtar, as on hosted macOS); on a hosted macOS
  image `bash` may resolve to a newer Homebrew bash. Bash-4-only syntax (`declare -A`,
  `mapfile`/`readarray`, `${var,,}`, `${var^^}`, `|&`, `;&`) can pass hosted and fail locally;
  keep scripts that macOS or iOS jobs run within bash 3.2. Windows local jobs get admin-owned Git
  for Windows (`C:\Program Files\Git\bin`) first on `PATH` (for `bash.exe`, `sh.exe` and `git.exe`,
  as on hosted Windows runners) and PowerShell 7 from `runner_path` for `shell: pwsh` steps.

## Caches of Local Full Gates

What the arm64 macOS and iOS rows of a full gate keep where on a local runner:

- **Native dependencies and warm build trees stay in `$RAWLAB_LOCAL_CACHE` and the slot workspace.**
  The key (`native_cache.py`) holds the workspace path and `ImageOS=local`, so a local key never
  matches a hosted one, and each slot keeps separate `lc/macos-native` and `lc/ios-native` stores
  (`keep=2` each) plus per-scope warm build trees (`macos-<arch>-<full|default>-<ctest|app>` and
  `ios`) preserved across shared Apple slots. Local jobs run only on trusted same-repo branches/PRs
  (`jit_dispatch.py` refuses untrusted fork runs, and both local save and warm-tree stamp steps
  enforce the same-repo PR guard). Cold full gates (`cold == 'true'`) still perform a clean checkout
  and wipe the warm tree.
- **Source archives (about 250 MB), assets (about 170 MB), Sparkle, RUM SDK, and pip wheels** stay
  under `$RAWLAB_LOCAL_CACHE` (`assets`, `rawlab-deps`, `macos-sources`, `hdr-codecs`, versioned
  `sparkle/<hash>`, `rum`, `pip`), eliminating cloud cache downloads/uploads on every job. Every
  archive and asset is still checked by SHA-256 on use. (On iOS cold builds or native-cache misses,
  `build-framework.sh` still fetches its LibRaw/OpenCV/wavelib tarballs into `build-ios-libraw/*/sources`,
  which is then cached in `lc/ios-native`, and `build-lens-dependencies.py` fetches lens sources into
  the slice build directory.)
- **Cargo**: local runners have a persistent `CARGO_HOME` on the volume (the launcher's
  `runner_env`), and `self-hosted` jobs skip the remote Cargo `actions/cache` restore/save steps.
- **AI inputs** (the Core ML model package and ONNX Runtime, about 165 MB for arm64, full gates only) go to
  `$RAWLAB_LOCAL_CACHE/ai` instead of `~/.cache/rawlab-ci`: one download per slot and model version,
  nothing on the host's small system disk, and no two slots unpacking into one folder at the same
  time (`ai-inputs.py` renames a finished folder into place and fails if another job got there
  first). On use it checks the manifest digest and the ONNX Runtime library hash. A local job
  without `RAWLAB_LOCAL_CACHE` fails.
- **Memory**: the build step of a local macOS job records `vm_stat 20` in
  `build/ci/macos-vmstat.log`, uploaded with the job's results. The two full rows run 6 jobs each
  on the mini's 12 cores and 16 GB, next to whatever the third slot runs; read the log (free pages,
  compressor, swap-outs) before changing `LOCAL_MACOS_JOBS`.

## Pool Host on an External Volume

The Mac mini keeps the runner archive, the slot folders, work folders, caches and the venv on the
external volume `/Volumes/RawLabCI`. It is mounted `noowners`: macOS ignores file ownership on it,
so `rawlab-ci` can change anything there whoever created it. That is why the launcher, guard, hook
wrapper and hook shell folder are installed root-owned on the system volume; the volume holds only
what `rawlab-ci` controls anyway (see "Residual Risks").

macOS privacy rules treat the volume as removable and apply them to processes launchd starts (the
LaunchAgent and everything below it), not to ssh sessions, so a check over ssh can pass while the
agent fails:

- **Full Disk Access for the launcher's interpreter.** Without it the launcher gets `EPERM`
  (`Operation not permitted`) on every path under `/Volumes/RawLabCI`. The owner adds both
  `/Library/Developer/CommandLineTools/Library/Frameworks/Python3.framework/Versions/3.9/Resources/Python.app`
  and `.../Versions/3.9/bin/python3.9` in System Settings > Privacy & Security > Full Disk Access,
  by dragging each from a Finder window (Go to Folder) into the list: the + picker greys out
  command-line tools. Do not point the agent at an interpreter on the volume instead; launchd
  blocks executing binaries from it the same way as below.
- **One approval per slot for `Runner.Listener`.** When a runner starts from a slot folder for the
  first time, macOS asks in `rawlab-ci`'s GUI session: "Runner.Listener would like to access files
  on a removable volume". Until someone clicks Allow there (Screen Sharing as `rawlab-ci`), the
  listener stays blocked while loading. macOS remembers the answer per executable path and code
  signature (the runner is ad-hoc signed, so its hash), which is why each slot keeps the folder
  `runners_root/slot<N>`; `Runner.Worker` and the job steps then run without further prompts. The
  question comes again for each slot after every update of the runner archive.
- **Recognising the stall.** A runner waiting for that approval shows `Runner.Listener` at 0% CPU,
  its registration stays offline on GitHub, its slot folder has no `_diag` folder, and
  `UserNotificationCenter` runs in `rawlab-ci`'s session
  (`ps -U rawlab-ci -o pid,%cpu,command | grep -E 'Runner.Listener|UserNotificationCenter'`).
  Answer the dialog; the runner continues.
- **After repeated failures** (for example the launcher exiting on `EPERM` before Full Disk Access
  was granted), launchd restarts the agent only after its throttle delay. Start it at once with
  `launchctl kickstart -p gui/<uid>/com.rawlab.jit-launcher` (`<uid>`: `id -u rawlab-ci`; add `-k`
  to replace a copy that is still running), which prints the process id, then check
  `launchctl print gui/<uid>/com.rawlab.jit-launcher` and the launcher log.
- **Answering a new slot's question in advance.** After adding a slot or updating the runner
  archive, load a temporary LaunchAgent into `rawlab-ci`'s GUI session (`launchctl bootstrap
  gui/<uid> <plist>`) whose only program is `runners_root/slot<N>/bin/Runner.Listener --version`,
  click Allow while it waits, then `launchctl bootout gui/<uid>/<label>` and delete the plist. The
  approval belongs to that executable, so the slot's first job starts without waiting.
- **Processes started outside a runner ask for themselves.** macOS attributes a job's processes to
  the approved `Runner.Listener`, so jobs run without prompts. A process started any other way
  from launchd, for example a test LaunchAgent, is attributed to itself, and every binary it runs
  from the volume (Python, cmake, a test executable) asks again. Check things inside a job or over
  ssh, not from such an agent, unless a series of prompts is expected.
- **Keychains stay on the system disk.** On the `noowners` volume `security create-keychain`
  succeeds, but every later operation on that keychain fails with `UNIX[Invalid argument]`. Jobs
  that need a temporary keychain create it under `$(getconf DARWIN_USER_TEMP_DIR)`, as
  `RawLabMac/tests/update-trust.sh` does, even though `TMPDIR` points at the volume. They pass it
  with `--keychain` / `-k` and leave the account's keychain search list and default keychain alone:
  those are shared by every job of the account, and the slots run at the same time
  (`scripts/ci/test_mac_shell_hygiene.py` rejects scripts that set them).
- **The Metal Toolchain is installed system-wide.** Xcode downloads the Metal compiler as a
  separate component (a MobileAsset shared by every account), not into the Xcode folder on the
  volume. An admin installs it once with `xcodebuild -downloadComponent MetalToolchain`, run with
  `DEVELOPER_DIR` set to the jobs' Xcode. Then `rawlab-ci` runs `xcrun --kill-cache` once: its
  `xcrun` cache keeps reporting the toolchain as missing until it is cleared. Repeat both after an
  Xcode update that asks for a newer toolchain.

## Installed Files and Accounts

| What | Where | Owner | Who can change it |
| --- | --- | --- | --- |
| Token, dispatcher config, delivery key, pinned host key | container: `/var/lib/rawlab-jit` (0700) | `rawlab-jit` | container root |
| `jit_dispatch.py`, `jit_launcher.py` (for `--probe-jit-config` only), systemd unit | container: `/usr/local/libexec/rawlab-jit`, `/etc/systemd/system` | root | container root (`install-lxc-dispatcher.sh`) |
| `jit_launcher.py`, `runner_job_guard.py`, `job-started.sh` | mini: `/usr/local/libexec/rawlab-jit` | root:wheel | admin (`install-mini-owner.sh`) |
| Hook shell folder, first on every runner's `PATH` | mini: `/usr/local/libexec/rawlab-jit/shell/bash -> /bin/bash`, `shell/tar -> /usr/bin/tar` | root:wheel | admin (`install-mini-owner.sh`) |
| LaunchAgent | mini: `/Library/LaunchAgents/com.rawlab.jit-launcher.plist` | root:wheel | admin |
| Interpreter for launcher and guard | mini: `/Library/Developer/CommandLineTools/usr/bin/python3` (3.9.6) | root | admin |
| Launcher config, spool, runner archive, runner directories, work folders, logs | mini: `/Volumes/RawLabCI/jit`, `/Volumes/RawLabCI/work` | `rawlab-ci` | `rawlab-ci` (set up over ssh) |
| `authorized_keys` with the forced command | mini: `~rawlab-ci/.ssh` | `rawlab-ci` | `rawlab-ci` |

Both install scripts take the commit to install and a `git archive` of it, refuse an archive made
from another commit, verify every installed file by SHA-256, print what they do and can be run
again safely. `install-mini-owner.sh` runs from the archive itself
(`tar -xOf ~/rawlab-jit-mini.tar scripts/ci/jit/install-mini-owner.sh | sudo bash -s -- ...`), refuses
a symlinked archive or one that `rawlab-ci` could replace (the file or any folder above it), copies
it into a fresh root-owned folder and reads only that copy; it also checks that `rawlab-ci` can read
but not write the installed files and loads the agent into `rawlab-ci`'s login session (it waits until a
booted-out copy is gone, retries the bootstrap and fails unless launchd shows `state = running`, printing
the command `rawlab-ci` can run to load it). `serve` refuses to start
while the launcher, guard, wrapper or a link in the hook shell folder is owned or writable by its own account, and the
hook path and shell folder come from the launcher's install directory, never from the config.

What this does not fix: the launcher and every runner still run as `rawlab-ci`, which owns the
launcher config, the spool, the runner directories and its own `authorized_keys`. A trusted job
that turns malicious can still change what future runners on that host do (the config's
`runner_path`, or a runner's `.env` in the moment between the launcher writing it and the listener
reading it) and the tools that later jobs find in the CI-owned `PATH` folders (`cargo/bin`, the
venv), even though it cannot change the installed code or what the runner itself runs before the
hook: the hook's shell and the `tar` that unpacks the job's actions (root-owned links first on the
jobs' `PATH`) and the tools `run.sh` and `run-helper.sh` call (found in system folders only). The delivery key
grants nothing beyond what `rawlab-ci` already has. Only ephemeral runner machines (a fresh VM per
job) close this; they are future work.

## Attack Verification

Run once after enabling a pool, and again after changing the dispatcher, launcher, guard or routing:

1. From a throwaway fork, open a pull request whose `ci.yml` sets a job to
   `runs-on: rawlab-apple-${{ github.run_id }}`. Expect: the dispatcher logs `not serving` for that
   run, no `rawlab-jit-*` runner appears under Settings > Actions > Runners, and the job only queues.
   Cancel the run.
2. In the same fork, ask for `[self-hosted]`, then `[self-hosted, macos]`, then
   `runs-on: {group: anything}`. Expect `pool apple paused` in the dispatcher log while it is queued,
   trusted runs' Apple jobs waiting, and any idle `rawlab-jit-apple-*` registration deleted with
   reason `pool paused`. Cancel; the pool resumes on the next pass.
3. In the fork, ask for the exact label of a trusted run that is queued at that moment. Expect
   `blocked by a foreign request`, the trusted run waiting and its idle registration deleted. Cancel
   the fork run.
4. Cancel a trusted run right after its Apple runner registered. Expect `deleting registration ...:
   run <run> is no longer queued or running` within a pass or two after GitHub marks the run
   completed.
5. **The guard stops a runner handed a foreign job.** In the fork, add an action with a `pre:` script
   (for example `<fork>/.github/actions/pre-drill/action.yml` with `using: node20`, `pre: pre.js`
   printing `PRE-RAN`, `main: main.js`, referenced as `<fork owner>/<fork repo>/.github/actions/pre-drill@<commit>`)
   and a job `runs-on: rawlab-apple-${{ github.run_id }}` whose steps are that action and a step
   with `if: always()` printing `ALWAYS-RAN`. Open the pull request and note its run id `<D>`. The
   dispatcher never serves it, so force the hand-over: on the Proxmox host,
   `pct exec 104 -- systemctl stop rawlab-jit-dispatcher` (otherwise it deletes the registration at
   once), then register and deliver one runner for that run with the dispatcher's own code:

   ```bash
   pct exec 104 -- runuser -u rawlab-jit -- /usr/bin/python3 -I -c '
   import sys, time; sys.path.insert(0, "/usr/local/libexec/rawlab-jit"); import jit_dispatch as d
   c = d.load_config("~/.config/rawlab/jit-dispatcher.json"); h = c["pools"]["apple"]["hosts"][0]
   api = d.ActionsAPI(d.load_token(c["token_file"]), repo=c["repository"]); run = int(sys.argv[1])
   item = d.Dispatch({"id": run}, d.pool_label("apple", run), h["name"], 1)
   print(d.dispatch_one(api, d.make_delivery(h), c["repository"], "apple", h, item, time.time(), print))' <D>
   ```

   Expect in the job log `::error::Local runner guard refused this job: ... head repository ...`
   and `stopping this runner`, and no `PRE-RAN` and no `ALWAYS-RAN` anywhere in the log; the job
   ends failed. On the mini, `pgrep -fl Runner.` shows no runner of that name and the launcher log
   says it exited. Delete the registration if it is still listed, cancel the run and start the
   dispatcher again (`pct exec 104 -- systemctl start rawlab-jit-dispatcher`). Before the Windows
   pool is enabled, run this drill on the Windows pool host (a Windows VM on the Proxmox server)
   too: `job-started-windows.sh` runs under non-interactive admin-owned Git bash and kills the
   runner one process at a time like the guard (without loading PowerShell profiles even on its
   fallback kill path), and is exercised by `FakeWindowsRunnerTreeTests` on Windows.
6. On a trusted local job, the log shows the job-started hook and
   `Local runner guard: run <id> of dancancer/RawLab accepted`.
7. As `rawlab-ci` on the Mac mini: `test -w /usr/local/libexec/rawlab-jit/job-started.sh` and
   `test -w /Library/LaunchAgents/com.rawlab.jit-launcher.plist` both fail, and the admin
   account's old token file (`~/.config/rawlab/jit-token`) is gone from the mini.
8. Switch the variable off and push: every job runs on its hosted label and the selection summary has
   no "local runners" line.

## Residual Risks

- All local jobs of a pool share the CI account. A trusted job that turns malicious (a compromised
  dependency) can poison persistent state: the slot work folders, tool caches, the shared Python
  venv, the runner archive, the launcher config and the directories of future runners (see
  "Installed Files and Accounts"). Only this repository's trusted runs execute there; ephemeral
  runner machines are the fix.
- The runner config stays in the environment of the runner's wrapper processes, readable by the
  same account. It is single-use and bound to one run's label.
- Between a registration and its runner taking its job, and for up to one dispatcher pass after a
  foreign request appears, GitHub could hand the runner to a foreign job asking for the same label
  or only its default labels. The guard stops that runner before any step of the foreign job. The
  guard relies on the runner running `ACTIONS_RUNNER_HOOK_JOB_STARTED` from `.env` (documented by
  GitHub) and on the processes the launcher starts staying in its process group or below the guard.
- A fork run that asks for a trusted label or a generic label, or lists no labels, holds back a pool
  until it is cancelled or expires (24 hours). In particular an approved fork pull request whose job
  says `runs-on: self-hosted` keeps the whole pool paused, and every trusted local job waiting, until
  that job leaves the queue. The owner has to cancel it; the token cannot (no Actions write).
- Registrations are deleted with the REST runner delete, which removes a runner even while it runs
  a job. GitHub's runner and job lists can lag a pass behind, so a registration that has just taken
  its trusted job can still be deleted when that pass pauses the pool, blocks its label or reaches
  the idle timeout; that job then fails and needs a re-run. This costs availability only, never
  trust.
- A pool that goes offline leaves its routed jobs queued; see "Switching On and Off".
- Runner versions: refresh the pinned runner archive when GitHub releases a new runner. An outdated
  runner updates itself on start, and the LAN intercepts some GitHub download hosts.
- Jobs in two slots share tool installs (Homebrew, the venv, rustup, on Windows the Python on the
  runner path); concurrent `pip install` into the same interpreter can race.
- The ssh forced command accepts the delivery key only from the container's address: keep its DHCP
  reservation.
- The first hosted run after this change rebuilds each platform's native dependency cache once,
  because job definitions changed.
- A slot's SwiftPM cache and AI inputs (`RAWLAB_LOCAL_CACHE`) are shared by every job of that
  slot, whatever its ref: a same-repository pull request job can leave content there that a later
  `development` push or release gate in the same slot reuses (the AI inputs are checked only by
  their manifest digest and the ONNX Runtime library hash on use). GitHub's cache service scopes a
  pull request's caches to its merge ref; this does not. Local pools only run this repository's
  trusted events, so this is the same trust as the shared work folders. To start a slot clean,
  remove its caches as `rawlab-ci` while no job runs in that slot
  (`rm -rf /Volumes/RawLabCI/cache/slot<N>/swiftpm /Volumes/RawLabCI/cache/slot<N>/ai`; the next job
  rebuilds or downloads again, and the launcher recreates `slot<N>` itself if it is gone).

## Phase 2

- **Step 1 (implemented): the full gate's arm64 macOS rows.** A trusted release or hotfix pull
  request's `full` gate sends its arm64 app row and arm64 CTest row to the `apple` pool when the
  variable lists `apple-full`; its Intel row, iOS, Windows and Android stay hosted, and so does every
  manual group. Widening it again means changing `LOCAL_ROUTED_JOBS` and the rows of
  `group_table()` in `test_affected_platforms.py`. The automatic full gate is not cold: like its
  hosted twin it restores an exact native dependency key from the GitHub cache service (see
  "Caches of Local Full Gates"). The cold full gate stays hosted. If it ever moves, the steps
  already keep it cold: every job cleans its checkout (`git clean -ffdx` removes `build/`), and the
  native restore only looks the key up when `cold` is set.
- **Step 2 (hook implemented; Windows VM provisioning & drill pending): the Windows pool.**
  Runner v2.339.1 invokes `.ps1` hooks as `pwsh -command ". '<hook>'"` without `-NoProfile`, which
  would run CI-writable PowerShell profile scripts (`Documents\PowerShell\*profile.ps1`) before the
  guard starts. The Windows pool therefore refuses `.ps1` hooks and uses a `.sh` wrapper
  (`scripts/ci/jit/job-started-windows.sh`) executed by admin-owned non-interactive Git bash
  (`C:\Program Files\Git\bin\bash.exe`, pinned first on every runner's `PATH`, with `BASH_ENV`,
  `ENV`, `SHELLOPTS`, `BASHOPTS`, `PS4`, `BASH_FUNC_*`, `MSYS`, `CYGWIN`, `POSIXLY_CORRECT`,
  `SSH_CLIENT`, and `SSH2_CLIENT` stripped by the launcher, and NTFS owner/DACL checks enforced on
  Windows). Every parent directory above `runners_root` (such as `E:\RawLabCI` itself) must also
  grant the CI account non-inheriting read/list access (`icacls <root> /grant "rawlab-ci:(RX)"`) so
  `Runner.Listener`'s `IOUtil.ValidateExecutePermission` can enumerate each ancestor, and
  `launcher.json`'s `runner_path` must include `C:\Program Files\dotnet`. The target host is a
  Windows VM on the Proxmox server (with a GPU passed through later); the Windows pool stays off in
  `RAWLAB_LOCAL_RUNNERS` until that VM has the launcher installed and attack drill step 5 has passed
  on it.
- Android moves to a `linux` pool (Proxmox VMs), once its CMake FetchContent downloads work through
  the LAN. Its install must also provide `/usr/local/libexec/rawlab-jit/shell/bash -> /bin/bash` and
  `shell/tar -> /usr/bin/tar` root-owned, or the launcher refuses to serve.
- More hosts and slots (Proxmox VMs on the EPYC server, the Windows workstation) are config changes,
  each with its own delivery key and forced command.
- Ephemeral runner machines (a fresh VM per job) to remove the shared CI account's persistent state.
- Warm build trees across jobs (checkout without cleaning plus per-slot build directories) behind the
  native cache identity.
