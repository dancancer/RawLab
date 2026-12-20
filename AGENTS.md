# RawLab

Cross-platform RAW/photo editor (`lutools` C++17, `Shared/RawLabKit`, `RawLab`, `RawLabMac`, `RawLabAndroid`, `RawLabWindows`, `tools/mcp`). Baseline: [baseline.md](docs/architecture/baseline.md). CI rules: `scripts/ci/`.

## Authorization & Governance

- Explicit user approval required before: `git push`, PR create/merge, tagging, package upload, Release, signing/deploy, `force-push`, or modifying `Shared/specs/` `divergence_policy`, complexity/line limits, or `scripts/ci/` contract assertions.
- High-risk paths in [high_risk_paths.py](scripts/ci/high_risk_paths.py) require `R-GOV-1` (`test_contract_monotonicity.py`) and `/interrogate` review bound to current head/base SHAs ([integration-workflow.md](docs/process/integration-workflow.md)).
- Report local, hosted CI, static, and pending physical device/GPU checks separately (`build-for-testing` compiles without running UI tests).

## Gitflow & Workspace

- Long-lived: `main` (released), `development` (PR target). Refresh `origin/*` first; keep legacy `codex/*` branches untouched.
- Branches: `feature/<name>` from `origin/development` in `../rawtools-worktrees/<name>`; `release/<ver>` per [release-packaging-guide.md](docs/process/release-packaging-guide.md) (launch smoke required; host manifests in `~/.config/rawlab/`) backported to `development`; `hotfix/<name>` from `origin/main` backported to `development` and active `release/*`.
- Ephemeral files: system temp or `.cache/tmp/<task>/`; shared fixtures: `.cache/shared/`. Clean temps; never run `git clean -fdx`. Track status/evidence in GitHub Issues/Projects and PRs.

## Invariants

- Minimal sufficient change; reuse `lutools` / `Shared/` first; anchor fixes with revert-to-red tests (no private-literal assertions or silent skips).
- **Single source of math**: geometry transforms, color/WB/curve math, region sampling, image analysis, and per-pixel overlays live in `lutools` only.
- **Persistence**: cross-process `edits.json` / `presets.json` updates use read-modify-merge preserving unknown/orthogonal fields via native locks (`lutools/src/domain/store/edit_store_sqlite.cpp` / shared client locks).
- **Rendering**: GPU `Auto` keeps CPU fallback; `Force` fails cleanly; AI denoise runs on hardware GPU only (Core ML / DirectML, no CPU fallback). See [color-contract.md](lutools/docs/color-contract.md).
- **UI & lifecycle**: no synchronous full-image/tile CPU pixel loops on UI threads; clear caches on photo switch/memory pressure; preserve drafts across recreation; serialize external hot-reload with async saves.

## Verification

| Scope | Entry Point |
| --- | --- |
| CI contracts | `python3 -m pytest scripts/ci/test_<area>.py` (full: `python3 -m pytest scripts/ci`) |
| Core (`lutools`) | `bash lutools/test.sh` or `ctest --test-dir lutools/build-macos --output-on-failure` |
| Swift (`RawLabKit`) | `swift test --filter <Test>` (`--disable-sandbox` + `CLANG_MODULE_CACHE_PATH=/tmp/clang-mod SWIFT_MODULE_CACHE_PATH=/tmp/swift-mod` in nested sandboxes) |
| macOS / iOS | `bash RawLabMac/build.sh` & `RawLabMac/tests/**/*.sh`; `RawLab/RawLab.xcodeproj` & `RawLab/tests/**/*.sh` (`IOS_SIMULATOR_UDID` for `editor-ui.sh`); manifest `scripts/ci/apple-shell-manifest.json` |
| Android / Windows | Gradle in `RawLabAndroid/` (`adb -s <serial>`); `RawLabWindows/` build & tests |
| MCP (`tools/mcp`) | `uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests` |
