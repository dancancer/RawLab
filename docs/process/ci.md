# CI: Local Runner Pools

This page covers the local (self-hosted) runner pools of `.github/workflows/ci.yml`. The older
hosted CI verification SOP stays in git history (`docs/process/ci.md` at `079a60a7b`). The
machine-enforced rules live in `scripts/ci/`: `affected_platforms.py` (routing),
`jit_dispatch.py` (central dispatcher), `jit_launcher.py` (pool host launcher),
`runner_job_guard.py` (job-started hook) and their tests.

## What Runs Where

| Job | Hosted label | Local pool | Local when |
| --- | --- | --- | --- |
| macOS arm64 app row and core CTest row | `macos-26` | `apple` | the run may route locally (below) |
| macOS Intel rows | `macos-26-intel` | none | never |
| iOS | `xcode-27` | `apple` | the run may route locally |
| Windows and Windows batch selection | `windows-2022` (or the selector's hosted choice) | `windows` | the run may route locally |
| Android, contracts, selection, CI result | `ubuntu-24.04` | none | never (phase 1) |

A run may route locally only when all of these hold:

- the repository variable `RAWLAB_LOCAL_RUNNERS` lists the pool (comma list, e.g. `apple,windows`);
- the event is a push to this repository, a non-draft pull request whose head is this repository,
  a manual run or a scheduled run;
- the run's group is in `LOCAL_ROUTABLE_GROUPS` in `affected_platforms.py`. Phase 1 is the
  ordinary automatic `models` run only; release/hotfix full gates, build/native/full and manual
  groups stay hosted.

A routed job asks for exactly one label, `rawlab-<pool>-<run id>`, unique to its run. No job ever
asks for `self-hosted` or another generic label. The checks a run selects never depend on where it
runs: only the runner labels differ, and the CI result job rejects a local label outside these rules.

## Switching On and Off

- **On**: set the repository variable `RAWLAB_LOCAL_RUNNERS` to `apple`, `windows` or
  `apple,windows` (Settings > Secrets and variables > Actions > Variables). The dispatcher and the
  pool's launcher must be running.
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
2. **Pre-scan**. Any other open job that names a pool label blocks that label; one that asks only
   for generic labels a local runner carries (`self-hosted`, OS, architecture) pauses the pool until
   it leaves the queue. Such runs are logged, not cancelled, so the token needs no Actions write.
3. **Job-started hook** (`runner_job_guard.py`). The launcher writes the expected repository and
   run id next to each runner and points `ACTIONS_RUNNER_HOOK_JOB_STARTED` at a wrapper that runs
   the guard with a cleared environment and an absolute interpreter. Any other job (another run, a
   fork payload, another workflow) fails before its first step.
4. **Job contents**. Jobs that can run locally have read-only permissions, use no secrets, never
   install with `sudo` or Homebrew, and keep machine-specific cache keys apart from hosted ones
   (`test_workflow.py`).

Accounts: the dispatcher runs under the Mac mini's admin account (`xupeng`), which never runs CI
jobs, and holds the only copy of the fine-grained PAT (this repository only; Administration
read/write and Actions read). Administration write can change settings or delete the repository,
so the token never sits in an account that executes jobs. Launchers and runners run as the CI
account (`rawlab-ci`) and only ever receive one single-use runner config at a time.

## Architecture

- **Dispatcher**: one process, `jit_dispatch.py --config ~/.config/rawlab/jit-dispatcher.json`
  (example: `scripts/ci/jit/dispatcher.example.json`), a LaunchDaemon with `UserName=xupeng`
  (`scripts/ci/jit/com.rawlab.jit-dispatcher.plist`). Each pass (default every 30 s) lists active
  runs, their jobs and the repository's runners, then registers runners with `generate-jitconfig`
  (`labels: [label]`, `runner_group_id: 1`, a unique name and the slot's absolute work folder).
  A pass costs about 6 API calls plus one per active run; at 30 s that is about 700-1500 calls an
  hour of the account's shared 5000. A registration whose hand-off fails is deleted at once; one
  that takes no job within `idle_timeout` (900 s) is deleted later. The dispatcher refuses to run
  inside a CI job and never logs the token or a runner config.
- **Pools, hosts and slots are configuration.** A pool lists hosts; a host has a name, slots, a
  work root and a delivery. Runner names are `rawlab-jit-<pool>-<host>-s<slot>-<run id>-<hex>`, and
  the registered runners are the slot state: nothing is read back from a host. Adding a host, a slot
  or moving a pool to another machine is a config change on the dispatcher and that host.
- **Delivery to the Apple pool** (same Mac): the dispatcher writes `<runner name>.job` into
  `/opt/rawlab-jit/spool/apple`, which only it can add files to (see below), and never reads it
  back.
- **Delivery to Windows and Linux pools**: ssh with a dedicated key, pinned host keys, no agent and
  no user ssh config. The host's `authorized_keys` forces the key to run `jit_launcher.py receive`,
  which checks the document and drops it into that host's spool
  (`scripts/ci/jit/authorized_keys.example`). The token never reaches those hosts.
- **Launcher** (`jit_launcher.py serve`, one per host, as the CI account): reads and deletes each job
  file at once, checks it against its own config (repository, pool, host, slot, label bound to the
  run id, work folder), unpacks the SHA-256-pinned runner archive into a fresh directory, writes
  `.env`, `.path` and the hook, and starts `run.sh` / `run.cmd` with the config in
  `ACTIONS_RUNNER_INPUT_JITCONFIG` (the runner reads and clears it). One runner per slot at a time,
  because a slot's work folder persists between jobs; a 6.5-hour backstop stops a stuck runner; the
  runner directory is deleted when it exits. Service wrappers: `com.rawlab.jit-launcher.plist`
  (LaunchAgent in the CI account's login session, which iOS simulators need),
  `rawlab-jit-launcher.service` (systemd) and `install-jit-launcher.ps1` (Windows startup task).
- **Workflow on local runners**: steps branch on `runner.environment == 'self-hosted'`. Hosted
  paths are unchanged. Local runners take Xcode from `DEVELOPER_DIR`, Python and Rust from `.path`,
  and job limits from `RAWLAB_CI_JOBS`, all set by the launcher config; missing Homebrew tools fail
  with `scripts/ci/require-tools.sh` instead of being installed. Each job cleans its checkout, so
  phase 1 keeps the slot's git clone warm (incremental fetch), not build trees.

## Spool Permissions (Apple Pool)

Created by the admin account (`sudo` only for the directory under the root-owned `/opt`):

```bash
sudo install -d -o "$(id -un)" -g staff -m 755 /opt/rawlab-jit /opt/rawlab-jit/spool /opt/rawlab-jit/logs
install -d -m 700 /opt/rawlab-jit/spool/apple
chmod +a "user:rawlab-ci allow list,search,readattr,readextattr,readsecurity,delete_child" /opt/rawlab-jit/spool/apple
chmod +a "user:rawlab-ci allow read,readattr,readextattr,readsecurity,delete,file_inherit,only_inherit" /opt/rawlab-jit/spool/apple
ls -led /opt/rawlab-jit /opt/rawlab-jit/spool /opt/rawlab-jit/spool/apple
```

The CI account may list the spool, read job files and delete them. It has no `add_file` or
`add_subdirectory` right, so it cannot create, rename or link a file into the spool, and job files
are `0600` files of the admin account, so it cannot rewrite one. Every parent is owned by root or
the admin account and not writable by others, so it cannot replace the spool either. The dispatcher
refuses a spool or parent that is not its own or is group/other-writable.

On ssh-delivered hosts the forced command runs as the CI account, which therefore can write its own
spool. It cannot mint a runner config without the token, so a forged file gives that account
nothing it does not already have; a separate delivery account would close even that and is left for
when those hosts serve more than ordinary runs.

## Attack Verification

Run once after enabling a pool, and again after changing the dispatcher, launcher, hook or routing:

1. From a throwaway fork, open a pull request whose `ci.yml` sets a job to
   `runs-on: rawlab-apple-${{ github.run_id }}`. Expect: the dispatcher logs `not serving` for that
   run, no `rawlab-jit-*` runner appears under Settings > Actions > Runners, and the job only queues.
   Cancel the run.
2. In the same fork, ask for `[self-hosted]`, then `[self-hosted, macos]`. Expect `pool apple paused`
   in the dispatcher log while it is queued, and trusted runs' Apple jobs waiting. Cancel; the pool
   resumes on the next pass.
3. In the fork, ask for the exact label of a trusted run that is queued at that moment. Expect
   `blocked by a foreign request` and the trusted run waiting. Cancel the fork run.
4. On a trusted local job, the log shows the job-started hook and
   `Local runner guard: run <id> of dancancer/RawLab accepted`.
5. As the CI account on the Mac mini: `touch /opt/rawlab-jit/spool/apple/x.job` and
   `cat ~xupeng/.config/rawlab/jit-token` both fail with "Permission denied".
6. Switch the variable off and push: every job runs on its hosted label and the selection summary has
   no "local runners" line.

## Residual Risks

- All local jobs of a pool share the CI account. A trusted job that turns malicious (a compromised
  dependency) can poison persistent state: the slot work folders, tool caches, the shared Python
  venv, the hook script or the runner archive. Only this repository's trusted runs execute there.
- The runner config stays in the environment of the runner's wrapper processes, readable by the
  same account. It is single-use and bound to one run's label.
- The pre-scan and the registration are not atomic: a foreign job queued in between could be handed
  a runner. The job-started hook fails such a job before its first step. The hook relies on the
  runner running `ACTIONS_RUNNER_HOOK_JOB_STARTED` from `.env`, as documented by GitHub.
- A fork run that asks for a trusted label or a generic label can hold back a pool until it is
  cancelled or expires (24 hours). The owner cancels it; the token cannot.
- A pool that goes offline leaves its routed jobs queued; see "Switching On and Off".
- Runner versions: refresh the pinned runner archive when GitHub releases a new runner. An outdated
  runner updates itself on start, and the LAN intercepts some GitHub download hosts.
- Jobs in two slots share tool installs (Homebrew, the venv, rustup); concurrent `pip install` into
  the venv can race.
- The first hosted run after this change rebuilds each platform's native dependency cache once,
  because job definitions changed.

## Phase 2 (Decided, Not Implemented)

- The full gates move to local runners too, except the Intel macOS rows: add the groups to
  `LOCAL_ROUTABLE_GROUPS` and flip their rows in `group_table()` of `test_affected_platforms.py`.
  Full and release gates promise cold native dependencies, so a local full run must not reuse a
  slot's warm dependency cache: it needs a fresh dependency directory per run (for example under the
  job's temp directory, deleted afterwards) or an equivalent.
- Android moves to a `linux` pool (Proxmox VMs), once its CMake FetchContent downloads work through
  the LAN.
- More hosts and slots (Proxmox VMs on the EPYC server, the Windows workstation) are config changes.
- Warm build trees across jobs (checkout without cleaning plus per-slot build directories) behind the
  native cache identity.
