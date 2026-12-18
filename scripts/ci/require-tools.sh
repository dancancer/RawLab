#!/bin/bash
# Local runners: the CI user does not own Homebrew, so the owner preinstalls the tools a job needs.
# Fail at once with the exact list rather than with a configure error halfway through a build.
set -euo pipefail
missing=()
for tool in "$@"; do
    command -v "$tool" >/dev/null 2>&1 || missing+=("$tool")
done
if ((${#missing[@]})); then
    printf '::error::Missing on this local runner (preinstalled by the owner, docs/process/ci.md): %s\n' "${missing[*]}"
    exit 1
fi
