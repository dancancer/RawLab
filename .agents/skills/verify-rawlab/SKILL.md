---
name: verify-rawlab
description: "Drive RawLab user surfaces (sony2fuji CLI, rawlab_mcp stdio server, and RawLabMac native SwiftUI/AppKit desktop UI) in isolated per-run directories to prove behavior and capture surviving evidence. Use whenever verifying RAW/raster development, look/preset workflows, B->S->H diagnosis, persistent edit sync/snapshots, or macOS editor UI changes."
---

# Verify RawLab

RawLab exposes three primary local user and automation surfaces on macOS sharing the `lutools` C++17 core:

1. **`sony2fuji` CLI** (`lutools/build-macos/sony2fuji`) — versioned JSON recipes (`--recipe`), preview/export rendering, B→S→H quantitative diagnosis (`--analyze`), and SQLite WAL edit/preset/snapshot store operations.
2. **`rawlab_mcp` stdio MCP server** (`tools/mcp`) — sandboxed 10-tool read/render protocol plus opt-in `--enable-gui-sync` store tools (`save_preset`, `sync_photo_edit`).
3. **`RawLabMac` native AppKit/SwiftUI desktop editor** (`RawLabMac/tests/mac-ui-smoke.sh` + `RawLabMac/build.sh`) — isolated `EditorView` and `BatchSelectionView` windows driven with real `EditorModel`, `MacEditPersistence`, and `NSHostingView` bitmap rendering.

Other native shells in this repository (`RawLab` iOS via `RawLab/tests/*.sh`, `RawLabAndroid` via Gradle/`adb -s <serial>`, and `RawLabWindows` via WPF runners) share the same `lutools` C ABI; use [`tests/e2e_perf/TEST_INFRA.md`](../../../tests/e2e_perf/TEST_INFRA.md) when a change targets mobile or remote Windows hardware.

Read [`features/README.md`](features/README.md) before driving a journey, then follow the matching feature recipe under `features/`.

## Launch

Every verification run uses a unique `--run-id` so concurrent agents can run side by side without touching `$HOME/Library/Application Support/RawLab` or tracked fixtures.

```bash
RUN_ID="verify-$(date +%s)-$$"
.agents/skills/verify-rawlab/scripts/control-rawlab launch --run-id "$RUN_ID"
```

`launch` creates two sibling trees under `.cache/tmp/verify-rawlab/`:

- **Scratch & isolated app data** (`.cache/tmp/verify-rawlab/runs/$RUN_ID/`): `data/Edits`, `data/Presets`, `work/fixtures` (seeded from `lutools/tests/fixtures/`), and `work/exports`.
- **Persistent proof directory** (`.cache/tmp/verify-rawlab/evidence/$RUN_ID/`): survives `cleanup`.

If `lutools/build-macos/sony2fuji` is absent and `lutools/build-macos/CMakeCache.txt` exists, `launch` builds `--target sony2fuji` automatically; if CMake has never been configured, run `bash lutools/test.sh` once first. Readiness requires `sony2fuji --capabilities --json` to return `ok: true` and `protocol_version: 1`.

## Doctor

Run `doctor` before driving any feature and whenever a command behaves unexpectedly:

```bash
.agents/skills/verify-rawlab/scripts/control-rawlab doctor --run-id "$RUN_ID"
```

Require `ok: true` with `cli_exists: true`, `cli_protocol_v1: true`, `data_dir_isolated: true`, `fixtures_present: true`, and `evidence_dir_exists: true`. Never drive an unisolated `$HOME/Library/Application Support/RawLab` directory.

## Drive

Use `control-rawlab` subcommands with portable directory tokens (`@FIXTURES`, `@WORK`, `@EXPORTS`, `@DATA`, `@EVIDENCE`) so commands never embed workstation-specific paths:

1. **Stage a recipe or store request JSON inside `@WORK`:**
   ```bash
   .agents/skills/verify-rawlab/scripts/control-rawlab write-json \
     --run-id "$RUN_ID" \
     --dest "@WORK/develop.json" \
     --json '{"schema_version":5,"processing":{"family":"rawlab","version":3,"quality":"standard"},"input":{"path":"@FIXTURES/bayer-demosaic.dng","type":"raw"},"edits":{"exposure":{"mode":"scene","ev":0.5},"look":{"path":"@FIXTURES/golden-flog2-look.cube","strength":1.0}},"output":{"path":"@EXPORTS/developed.png","format":"png"}}'
   ```
2. **Drive `sony2fuji` CLI:**
   ```bash
   .agents/skills/verify-rawlab/scripts/control-rawlab cli \
     --run-id "$RUN_ID" \
     --artifact "develop/cli-export" \
     -- --recipe "@WORK/develop.json" --json
   ```
3. **Drive `rawlab_mcp` over stdio JSON-RPC:**
   ```bash
   .agents/skills/verify-rawlab/scripts/control-rawlab mcp \
     --run-id "$RUN_ID" \
     --artifact "develop/mcp-preview" \
     --tool render_preview \
     --args '{"recipe_path":"@WORK/develop.json","output_path":"@EXPORTS/mcp-preview.png","long_edge":512}'
   ```
   Add `--enable-gui-sync` only when testing `save_preset` or `sync_photo_edit` against `@DATA`.
4. **Drive `RawLabMac` native SwiftUI/AppKit views:**
   ```bash
   .agents/skills/verify-rawlab/scripts/control-rawlab mac-ui \
     --run-id "$RUN_ID" \
     --artifact "workspace/single-preview" \
     --scenario single-preview
   ```

## Evidence

Proof artifacts live under `.cache/tmp/verify-rawlab/evidence/$RUN_ID/`:

- `session-manifest.json` — git revision, binary path, and isolated directory roots.
- `<feature>/<step>.cli.json` — exact command, exit code, elapsed time, stdout/stderr, parsed `protocol_version: 1` envelope, and SHA-256 + byte count of copied output files under `<feature>/<step>_outputs/`.
- `<feature>/<step>.mcp.json` — real MCP `initialize`, `tools/list`, and `tools/call` exchange plus copied output artifacts.
- `<feature>/<step>.mac-ui.json` — `PASS:` UI assertions, exit code, and window render transcript from `MacUISmokeRunner`.

Proof standards:

- Exercise the real user surface (`sony2fuji` CLI, `rawlab_mcp` stdio server, or `RawLabMac` `NSHostingView` window), never internal C++ unit helpers alone.
- For mutations (`save_preset`, `sync_photo_edit`, `snapshots_*`), verify the side effect from a second read path (for example, write via MCP `sync_photo_edit`, then inspect `@DATA/Edits/edits.db` + `@DATA/Edits/edits.json` or reopen via `edited-photo`).
- For pixel/export changes, verify both `ok: true` in the envelope and the surviving image file in `<step>_outputs/` (non-empty byte count and deterministic SHA-256 / dimensions).

## Cleanup

Always tear down scratch state when done (including after failed attempts). Preview first with `--dry-run` if needed:

```bash
.agents/skills/verify-rawlab/scripts/control-rawlab cleanup --run-id "$RUN_ID" --dry-run
.agents/skills/verify-rawlab/scripts/control-rawlab cleanup --run-id "$RUN_ID"
```

`cleanup` terminates only PIDs recorded in `runs/$RUN_ID/session.json` (never killing processes by name), deletes `.cache/tmp/verify-rawlab/runs/$RUN_ID/`, and verifies that `.cache/tmp/verify-rawlab/evidence/$RUN_ID/` and all captured proof files remain intact.

## Helpers

- [`.agents/skills/verify-rawlab/scripts/control-rawlab`](scripts/control-rawlab) — executable Python 3 harness providing `launch`, `doctor`, `write-json`, `cli`, `mcp`, `mac-ui`, and `cleanup` (`--help` on root and every subcommand).
