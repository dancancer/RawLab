#!/bin/bash
set -euo pipefail
key="${1:?usage: local-swiftpm-cache.sh <cache key>}"
cache="${RAWLAB_LOCAL_CACHE:-}"
if [[ "$cache" != /* || ! -d "$cache" ]]; then
    echo "::error::Local runners need RAWLAB_LOCAL_CACHE, an existing absolute folder per slot (the launcher config's runner_env and slot_dirs, docs/process/ci.md)." >&2
    exit 1
fi
root="$cache/swiftpm"
folder="$root/${key//\//_}"
mkdir -p "$folder"
touch "$folder"
python3 - "$root" <<'PY'
import os
import shutil
import sys

root = sys.argv[1]
entries = sorted(
    os.scandir(root),
    key=lambda entry: entry.stat(follow_symlinks=False).st_mtime,
    reverse=True,
)
for old in entries[2:]:
    print(f"removing SwiftPM cache of an older key: {old.path}", flush=True)
    if old.is_dir(follow_symlinks=False):
        shutil.rmtree(old.path)
    else:
        os.unlink(old.path)
PY
echo "path=$folder" >> "${GITHUB_OUTPUT:?}"
