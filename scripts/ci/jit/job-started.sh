#!/bin/bash
# Job-started hook of RawLab's local JIT runners (docs/process/ci.md, "Local runner pools").
# Installed root-owned next to runner_job_guard.py; the launcher points
# ACTIONS_RUNNER_HOOK_JOB_STARTED here and RAWLAB_JIT_EXPECTATION at this runner's expectation.
# The guard runs with a cleared environment and a root-owned interpreter and stops the runner
# itself when it refuses the job. A failed hook alone does not stop later `if: always()` steps,
# so if the guard cannot run or returns without stopping the runner, this script stops it.
set +e
expectation="${RAWLAB_JIT_EXPECTATION-}"
guard="${0%/*}/runner_job_guard.py"
python=/usr/bin/python3
if [ -x /Library/Developer/CommandLineTools/usr/bin/python3 ]; then
  python=/Library/Developer/CommandLineTools/usr/bin/python3
fi
status=0
/usr/bin/env -i PATH=/usr/bin:/bin \
  GITHUB_REPOSITORY="${GITHUB_REPOSITORY-}" GITHUB_RUN_ID="${GITHUB_RUN_ID-}" \
  GITHUB_EVENT_NAME="${GITHUB_EVENT_NAME-}" GITHUB_EVENT_PATH="${GITHUB_EVENT_PATH-}" \
  GITHUB_WORKFLOW_REF="${GITHUB_WORKFLOW_REF-}" \
  "$python" -I -E "$guard" "$expectation" || status=$?
if [ "$status" -eq 0 ]; then
  exit 0
fi
echo "::error::Local runner guard did not accept this job (exit $status); stopping this runner."
pid=
if [ -n "$expectation" ] && [ -r "${expectation%/*}/pid" ]; then
  read -r pid < "${expectation%/*}/pid"
fi
# The launcher starts the runner as a session leader: one signal to its process group stops the
# runner and this script together. If that does not reach this script, stop the process that runs
# the job's steps (the runner worker, which started this hook).
case "$pid" in
  ''|*[!0-9]*) ;;
  *) /bin/kill -KILL -- "-$pid" 2>/dev/null ;;
esac
/bin/kill -KILL "$PPID" 2>/dev/null
exit "$status"
