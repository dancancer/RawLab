# RawLab

Cross-platform RAW/photo editor (`lutools` C++17 core, `Shared/RawLabKit` Swift, `RawLab` iOS, `RawLabMac`, `RawLabAndroid`, `RawLabWindows`, `tools/mcp` Python). Architecture overview: [baseline.md](docs/architecture/baseline.md). Machine-enforced contracts live in `scripts/ci/`.

## Authorization & Governance

- Obtain explicit user approval before: `git push`, creating/merging PRs, tagging, uploading packages, creating Releases, signing/deploying, `force-push` on shared branches, or modifying `Shared/specs/` `divergence_policy`, relaxing complexity/line limits, or altering/deleting `scripts/ci/` contract assertions.
- PRs touching high-risk paths in [high_risk_paths.py](scripts/ci/high_risk_paths.py) require `R-GOV-1` (`test_contract_monotonicity.py`) and `/interrogate` adversarial / independent review bound to the current head/base SHAs (see [integration-workflow.md](docs/process/integration-workflow.md)).
- Strictly separate locally executed checks, Hosted CI checks, static checks, and pending physical device/GPU verification. `xcodebuild ... build-for-testing` compiles without running UI tests.

## Gitflow & Workspace

- Long-lived branches: `main` (released), `development` (default PR target). Refresh `origin/*` before branching; do not rewrite or delete legacy `codex/*` branches.
- Feature: `feature/<short-name>` from `origin/development` in `../rawtools-worktrees/<short-name>`. Release: `release/<version>` from `origin/development` per [release-packaging-guide.md](docs/process/release-packaging-guide.md) (each candidate package requires real local launch smoke; private host manifests live in `~/.config/rawlab/`); backport release fixes to `development`. Hotfix: `hotfix/<short-name>` from `origin/main`, backport to `development` and sync affected active `release/*` branches.
- Put ephemeral files in system temp or `.cache/tmp/<task>/`; share read-only fixtures via `.cache/shared/`; clean temporary outputs when done; never run `git clean -fdx`. Track live task status and per-PR evidence in GitHub Issues/Projects and PR descriptions.

## Cross-Platform & Rendering Invariants

- Minimal sufficient change; reuse `lutools` / `Shared/` first, then mature SDKs/libraries; anchor fixes with observable revert-to-red tests (no private-literal assertions or silent skips).
- **Single source of math**: keep geometry coordinate transforms, color/WB/curve math, region sampling, image analysis, and per-pixel overlays in `lutools` — do not duplicate formulas or pixel loops in Swift, Kotlin, C#, or Python.
- **Persistence**: cross-process `edits.json` / `presets.json` updates use read-modify-merge preserving unknown and orthogonal fields via native store locks (`edit_store_sqlite.cpp` / shared client locks).
- **Rendering**: GPU `Auto` retains CPU fallback; `Force` fails rather than faking GPU success. AI denoise runs only on hardware GPU backends (Core ML / DirectML) with no CPU neural fallback. See [color-contract.md](lutools/docs/color-contract.md).
- **UI & lifecycle**: never run full-image or tile CPU pixel loops synchronously on UI threads; clear preview/tile/overlay caches on photo switch and memory pressure; preserve user session drafts/modes across config/view recreation; serialize desktop external hot-reload with async saves (or epoch fence).

## Verification Entry Points

- CI contracts (targeted): `python3 -m pytest scripts/ci/test_<area>.py` (full: `python3 -m pytest scripts/ci`)
- Core (`lutools`): `bash lutools/test.sh` or `ctest --test-dir lutools/build-macos --output-on-failure`
- Swift (`RawLabKit`): `swift test --filter <Test>` (in nested sandboxes add `--disable-sandbox` with `CLANG_MODULE_CACHE_PATH=/tmp/clang-mod SWIFT_MODULE_CACHE_PATH=/tmp/swift-mod`)
- Mac: `bash RawLabMac/build.sh` and affected `RawLabMac/tests/*.sh`; iOS: `RawLab/RawLab.xcodeproj` and `RawLab/tests/*.sh` (`editor-ui.sh` requires dedicated `IOS_SIMULATOR_UDID`); registry in `scripts/ci/apple-shell-manifest.json`
- Android / Windows: Gradle under `RawLabAndroid/` (`adb -s <serial>` on shared devices); build/tests under `RawLabWindows/`
- MCP (`tools/mcp`): `uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests`
