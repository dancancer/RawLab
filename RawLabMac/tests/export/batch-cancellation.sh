#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
RAWLAB_BATCH_TEST_SOURCE="$ROOT/RawLabMac/tests/export/BatchCancellationTests.swift" \
    bash "$ROOT/RawLabMac/tests/export/batch-render.sh" "$ROOT/lutools/tests/fixtures/bayer-demosaic.dng"
