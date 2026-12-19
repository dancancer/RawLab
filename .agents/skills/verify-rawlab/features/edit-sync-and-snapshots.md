# Sync photo edits and snapshots

Sync photo edits and snapshots lets a user or opted-in MCP agent persist per-photo non-destructive adjustments into RawLab's SQLite WAL store (`Edits/edits.db` + bridged `Edits/edits.json`), manage named SDR/HDR edit snapshots (`create`, `list`, `get`, `rename`, `delete`), and reopen an edited photo in `RawLab Mac` with its saved exposure restored.

## Sub-features

- `sync-mcp-guard` hides and rejects `sync_photo_edit` when `--enable-gui-sync` is not enabled.
- `sync-mcp-write` persists per-photo adjustments into `@DATA/Edits/` when `--enable-gui-sync` is passed.
- `snapshots-lifecycle` creates, lists, renames, fetches, and deletes a named edit snapshot in `@DATA/Edits/edits.db`.
- `sync-mac-reopen` saves an edit via `MacEditPersistence` and confirms `RawLab Mac` restores `exposure == 1.2` upon reopening the photo.

## How to get to it (user POV)

- Edit a photo in `RawLab Mac` (auto-saved locally per photo and restored on reopen) or sync from an AI agent via `rawlab_mcp --enable-gui-sync` (`sync_photo_edit`).
- Manage named snapshots through `sony2fuji --snapshots-{create,list,get,rename,delete} --request <req.json> --json`.

## Driving it with control-rawlab

Preconditions:

- `control-rawlab doctor --run-id "$RUN_ID"` returns `ok: true` with `data_dir_isolated: true`.
- `@FIXTURES/golden-raster.png` exists in the isolated run directory.

- **Confirm GUI sync is disabled by default.** Attempt `sync_photo_edit` without `--enable-gui-sync`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "sync/guard-default-off" --tool sync_photo_edit --expect-error --args '{"photo_path":"@FIXTURES/golden-raster.png","adjustments":{"exposure":0.8}}'`. MCP rejects the call (`is_error: true`) and `registered_tools` has only the 10 default read/render tools (omitting `save_preset` and `sync_photo_edit`).
- **Sync photo edit into isolated store.** Enable `--enable-gui-sync` and write `+0.85 EV` to `@DATA/Edits/`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "sync/mcp-write" --enable-gui-sync --tool sync_photo_edit --args '{"photo_path":"@FIXTURES/golden-raster.png","adjustments":{"exposure":0.85,"contrast":10}}'`. Response `structured_content.ok` is `true` and `@DATA/Edits/edits.db` plus `@DATA/Edits/edits.json` exist.
- **Create and list a named snapshot via CLI.** Stage a snapshot create request and execute `--snapshots-create`, then `--snapshots-list`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab write-json --run-id "$RUN_ID" --dest "@WORK/snap-create.json" --json '{"data_dir":"@DATA","photo_key":"@FIXTURES/golden-raster.png","rendition":"sdr","name":"Warm Draft v1","schema_version":23,"payload":{"light.exposure":0.85}}'` and `.agents/skills/verify-rawlab/scripts/control-rawlab cli --run-id "$RUN_ID" --artifact "sync/snap-create" -- --snapshots-create --request "@WORK/snap-create.json" --json`, then `.agents/skills/verify-rawlab/scripts/control-rawlab write-json --run-id "$RUN_ID" --dest "@WORK/snap-list.json" --json '{"data_dir":"@DATA","photo_key":"@FIXTURES/golden-raster.png","rendition":"sdr"}'` and `.agents/skills/verify-rawlab/scripts/control-rawlab cli --run-id "$RUN_ID" --artifact "sync/snap-list" -- --snapshots-list --request "@WORK/snap-list.json" --json`. The list response contains `"Warm Draft v1"` with a canonical UUIDv4 `snapshot_id`.
- **Confirm Mac editor reopen restoration.** Run the `edited-photo` UI scenario. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mac-ui --run-id "$RUN_ID" --artifact "sync/mac-reopen" --scenario edited-photo`. Output lists `PASS: Edited photo restores persisted exposure` and `PASS: Edited photo editor snapshot renders`.

## Gotchas

- Never pass `$HOME/Library/Application Support/RawLab` as `data_dir` in verification tests; `control-rawlab` binds `@DATA` to `.cache/tmp/verify-rawlab/runs/$RUN_ID/data`.
- Controlled subdirectories (`@DATA/Edits` and `@DATA/Presets`) and store files must be regular directories/files — `gui_sync` and `EditStoreSqlite` reject symbolic links to prevent store escape.
