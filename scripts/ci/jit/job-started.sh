#!/bin/bash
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
case "$pid" in
  ''|*[!0-9]*) ;;
  *) /bin/kill -KILL -- "-$pid" 2>/dev/null ;;
esac
/bin/kill -KILL "$PPID" 2>/dev/null
exit "$status"
