# tools/mcp (`rawlab_mcp`)

Thin process/protocol adapter bridging `sony2fuji` CLI and desktop stores.

- Delegate image decoding, BSH diagnostics, recipe validation, and `edits.json` / `presets.json` writes (`--save-preset`, `--sync-photo-edit`) to `sony2fuji` CLI; do not hand-write JSON scanners or duplicate grading/curve/color math in Python.
- Reject path/symlink escapes through `resolve_controlled_subpath` and preserve the `protocol_version: 1` envelope contract across all native statuses (`0..8`, including `7 = cancelled`, `8 = ai_not_ready`).
- Validate bundled snapshots (`transfer_spec.json`, `catalog_data.json`) with `RAWLAB_REPO` unset so tests exercise packaged data rather than `Shared/`.
