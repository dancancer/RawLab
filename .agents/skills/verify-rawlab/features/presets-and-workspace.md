# Presets, looks, and Mac workspace

Presets, looks, and Mac workspace lets a user browse bundled film simulations and master recipes, save reusable adjustment presets, apply quick presets in `RawLab Mac`, open geometry/perspective drafts without losing editor state, and stage multi-photo batch export collections.

## Sub-features

- `looks-catalog` queries built-in F-Log2, bundled look, and master recipe metadata offline via MCP.
- `preset-save` saves a validated transfer-field preset into `@DATA/Presets/` (`presets.db` + bridged `presets.json`).
- `mac-quick-preset` renders the quick-preset popover with a user-created preset in `RawLab Mac`.
- `mac-workspace-geometry` opens a photo in `RawLab Mac`, renders numeric parameter fields, enters and cancels a perspective geometry draft, and captures the host view.
- `mac-batch-selection` populates a multi-photo collection in `BatchSelectionView` and renders the batch workflow UI.

## How to get to it (user POV)

- Browse film looks and master recipes in the bottom look dock of `RawLab Mac` or call `list_catalog_looks` via `rawlab_mcp`.
- Create presets from the Quick Presets menu in `RawLab Mac` or call `save_preset` via `rawlab_mcp --enable-gui-sync` / `sony2fuji --save-preset`.
- Open Geometry controls or Batch Export from the `RawLab Mac` toolbar.

## Driving it with control-rawlab

Preconditions:

- `control-rawlab doctor --run-id "$RUN_ID"` returns `ok: true`.

- **Query catalog looks via MCP.** Filter bundled master recipes. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "workspace/catalog-looks" --tool list_catalog_looks --args '{"category":"master_recipe"}'`. Response `structured_content.ok` is `true` and returns master recipe catalog entries.
- **Save a preset via MCP with GUI sync.** Persist a preset named `Verify High Contrast` into `@DATA/Presets/`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "workspace/save-preset" --enable-gui-sync --tool save_preset --args '{"name":"Verify High Contrast","values":{"light.exposure":0.4,"tone.contrast":18},"is_raw":true,"processing_version":3}'`. Response `structured_content.ok` is `true` and reports `action: "created"` with a lowercase UUIDv4 `id`.
- **Verify duplicate preset protection.** Re-run `save_preset` with the same name and `overwrite: false` using `--expect-error`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "workspace/save-preset-dup" --enable-gui-sync --expect-error --tool save_preset --args '{"name":"Verify High Contrast","values":{"light.exposure":0.6},"is_raw":true,"processing_version":3,"overwrite":false}'`. MCP returns `is_error: true` rather than silently clobbering the preset.
- **Drive Mac quick presets, workspace geometry draft, and batch selection.** Execute the three Mac UI scenarios. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mac-ui --run-id "$RUN_ID" --artifact "workspace/mac-quick-preset" --scenario quick-preset`, `.agents/skills/verify-rawlab/scripts/control-rawlab mac-ui --run-id "$RUN_ID" --artifact "workspace/mac-workspace" --scenario workspace`, and `.agents/skills/verify-rawlab/scripts/control-rawlab mac-ui --run-id "$RUN_ID" --artifact "workspace/mac-batch-flow" --scenario batch-flow`. All three exit `0` with `PASS:` assertions recorded in their `.mac-ui.json` evidence files.

## Gotchas

- `save_preset` keys use canonical transfer field IDs from `Shared/specs/adjustment-fields-v1.json` (such as `light.exposure` and `tone.contrast`), not legacy recipe paths.
- HDR-only transfer fields are rejected unless `hdr_processing_version` is explicitly supplied.
- On headless or non-macOS CI runners, `mac-ui` cannot create an AppKit window; report `mac-ui` as environment-blocked rather than substituting CLI checks for UI assertions.
