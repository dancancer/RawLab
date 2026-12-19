#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
RAWLAB_HISTORY_TEST_SOURCE="$ROOT/RawLabMac/tests/editing/ProcessingMigrationInputTests.swift" \
    bash "$ROOT/RawLabMac/tests/editing/adjustment-history-model.sh" "$@"
