#!/bin/bash
# Local runners only: keep the job's SwiftPM build folders in the slot's persistent cache root
# (RAWLAB_LOCAL_CACHE, which the launcher sets and creates per slot; docs/process/ci.md) instead of
# restoring and saving them through the GitHub cache service.
# Usage: local-swiftpm-cache.sh <the key the hosted actions/cache steps use>
# Writes path=<folder> to $GITHUB_OUTPUT: one folder per key under $RAWLAB_LOCAL_CACHE/swiftpm, so
# a key change starts clean. The two most recently used keys are kept, older ones removed.
set -euo pipefail
key="${1:?usage: local-swiftpm-cache.sh <cache key>}"
cache="${RAWLAB_LOCAL_CACHE:-}"
if [[ "$cache" != /* || ! -d "$cache" ]]; then
    # Never fall back to the workspace: the checkout is cleaned for every job.
    echo "::error::Local runners need RAWLAB_LOCAL_CACHE, an existing absolute folder per slot (the launcher config's runner_env and slot_dirs, docs/process/ci.md)." >&2
    exit 1
fi
root="$cache/swiftpm"
# The local key holds the workspace path; a folder name cannot.
folder="$root/${key//\//_}"
mkdir -p "$folder"
touch "$folder"
# Keys never contain spaces or line breaks, so ls output is safe to read line by line.
# shellcheck disable=SC2012
ls -1t "$root" | tail -n +3 | while IFS= read -r old; do
    echo "removing SwiftPM cache of an older key: $root/$old"
    rm -rf "${root:?}/$old"
done
echo "path=$folder" >> "${GITHUB_OUTPUT:?}"
