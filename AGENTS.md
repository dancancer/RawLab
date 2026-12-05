# RawLab

Cross-platform RAW/photo editor (`lutools` C++17 core, `Shared/RawLabKit` Swift, `RawLab` iOS, `RawLabMac`, `RawLabAndroid`, `RawLabWindows`, `tools/mcp` Python).

- Ask explicit user approval before `git push`, PR/merge/tag/release/deploy, or relaxing `Shared/specs/` `divergence_policy` or `scripts/ci/` assertions. PRs touching [.github/CODEOWNERS](.github/CODEOWNERS) require independent review.
- Gitflow: branch `feature/<name>` from `origin/development` in `../rawtools-worktrees/<name>`. Never run `git clean -fdx`.
- Fast targeted checks:
  - CI lints: `python3 -m pytest scripts/ci/test_<area>.py` (full suite: `python3 -m pytest scripts/ci`)
  - MCP: `uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests`
  - Swift (`RawLabKit`): `swift test --filter <Test>` (in nested sandboxes add `--disable-sandbox` with `CLANG_MODULE_CACHE_PATH=/tmp/clang-mod SWIFT_MODULE_CACHE_PATH=/tmp/swift-mod`)
