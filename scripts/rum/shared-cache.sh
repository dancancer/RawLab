#!/bin/bash
RUM_REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
RUM_COMMON_GIT="$(git -C "$RUM_REPO" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)"
RUM_CACHE_ROOT="${RAWLAB_RUM_CACHE:-$(dirname "${RUM_COMMON_GIT:-$RUM_REPO/.git}")/.cache/shared/aliyun-rum}"
