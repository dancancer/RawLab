# RawLab

Repository instructions for rules that automated CI checks cannot enforce. Machine-checked contracts live in `scripts/ci/` (`python3 -m pytest scripts/ci`).

## Authorization & Governance

- Obtain explicit user approval before: `git push`, creating/merging PRs, tagging, uploading packages, creating Releases, signing/deploying, or modifying `Shared/specs/` `divergence_policy`, relaxing lint/line thresholds, or altering/deleting `scripts/ci/` contract assertions.
- PRs touching paths in [.github/CODEOWNERS](.github/CODEOWNERS) require independent/carbon review bound to the current head/base SHAs.
- Never present static inspection or unexecuted platform/UI/hardware checks as verified; keep local, hosted CI, and pending hardware coverage strictly separate.

## Gitflow & Workspace

- Long-lived branches: `main` (released), `development` (default PR target). Refresh `origin/*` before branching; do not rewrite or remove legacy `codex/*` branches or force-push shared branches.
- Feature work: branch `feature/<short-name>` from `origin/development` in an isolated worktree (`../rawtools-worktrees/<short-name>`). Releases (`release/<version>` from `origin/development`) follow [release-packaging-guide.md](docs/process/release-packaging-guide.md) and private host manifests under `~/.config/rawlab/`. Hotfixes branch from `origin/main` and backport to `development`.
- Put ephemeral task files in system temp or `.cache/tmp/<task>/`; share read-only assets via `.cache/shared/`; clean up temporary outputs when finished; never run `git clean -fdx`.
- Track execution status, task tables, and per-PR evidence in GitHub Issues/Projects and PR descriptions, not repository markdown files.

## Domain & Engineering Invariants

- Make the minimal sufficient change grounded in root causes. Reuse `lutools` / `Shared/` first, then mature platform SDKs/libraries; add observable revert-to-red tests (never private-literal or silent-skip assertions).
- **Single source of math & persistence**: keep geometry coordinate transforms, color/WB/curve math, region sampling, image analysis, and per-pixel overlays in `lutools` — do not re-implement formulas or pixel loops in Swift, Kotlin, C#, or Python.
- **Store merge contract**: cross-process `edits.json` / `presets.json` updates must use read-modify-merge preserving unknown and orthogonal fields (`hdr`, `aiDenoiseEnabled`, etc.) via `lutools` / shared client store locks.
- **Rendering**: GPU `Auto` retains CPU fallback; `Force` fails rather than faking GPU success. AI denoise runs only on hardware GPU backends (Core ML / DirectML) with no CPU neural fallback.
- **UI & lifecycle**: never run full-image or tile CPU pixel loops synchronously on UI threads; clear preview/tile/overlay caches on photo switch and memory pressure; preserve session drafts/modes across config/view recreation; serialize desktop external hot-reload with async saves (or epoch fence).
- Verify UI changes locally before committing (`build-for-testing` compiles without running UI tests).
