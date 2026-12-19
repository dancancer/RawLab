# RawLab verification map

This directory is the maintained source for verifying user-facing behavior across RawLab's local CLI (`sony2fuji`), stdio MCP server (`rawlab_mcp`), and macOS SwiftUI/AppKit desktop editor (`RawLabMac`). Read this index first, then execute the matching feature file.

## Baseline preconditions

- Initialize an isolated run with `.agents/skills/verify-rawlab/scripts/control-rawlab launch --run-id "$RUN_ID"`.
- Run `.agents/skills/verify-rawlab/scripts/control-rawlab doctor --run-id "$RUN_ID"` and require `ok: true` before executing any journey.
- Keep all store writes inside `@DATA` (`.cache/tmp/verify-rawlab/runs/$RUN_ID/data`); never touch `$HOME/Library/Application Support/RawLab`.
- Use seeded fixtures in `@FIXTURES` (`bayer-demosaic.dng`, `golden-raster.png`, `golden-flog2-look.cube`, `golden-srgb-look.cube`, `golden-dcp-look.rlook`); if testing real camera RAW samples (`RAWLAB_TEST_RAW`), read them without modifying originals.

## Driving conventions

- Start every recipe from the baseline state created by `launch`.
- Pass `@FIXTURES`, `@WORK`, `@EXPORTS`, and `@DATA` tokens to `control-rawlab write-json`, `cli`, and `mcp` instead of hardcoding workstation paths.
- Never overwrite an existing output path in `rawlab_mcp` (`render_preview` and `export_photo` enforce exclusive creation).
- Run `control-rawlab cleanup --run-id "$RUN_ID"` after capturing proof, then confirm `surviving_evidence_count > 0`.

## Proof and skip reporting

- Capture both the action response and resulting artifacts under `.cache/tmp/verify-rawlab/evidence/$RUN_ID/`.
- CLI and MCP proof require exit code `0` (or `--expect-error` for negative checks), `protocol_version: 1` envelope validation, and surviving output files in `*_outputs/` for render/export steps.
- Persistence proof requires reading back stored state from a second command or inspecting the projected store snapshot.
- Mac UI proof requires `ok: true` and all expected `PASS:` assertions in `*.mac-ui.json`.
- If an entry point cannot run (for example `mac-ui` on non-macOS hosts or missing optional DualDn GPU weights), report the exact unmet precondition instead of marking it verified via another surface.

## Feature entry contract

Each feature file starts with an H1 title and one paragraph describing user-visible behavior, followed by four H2 sections in exact order:

1. `Sub-features` lists short IDs with one line per behavior.
2. `How to get to it (user POV)` lists every user or agent client entry point.
3. `Driving it with control-rawlab` starts with `Preconditions:` and pairs each action with an exact command and observable result.
4. `Gotchas` lists traps that waste or invalidate a verification run.

## Features

- [Develop and export photos](./develop-and-export.md) covers RAW/raster development, F-Log2 LUT look rendering, preview generation, 16-bit PNG export, and Mac single-photo preview.
- [Diagnose and inspect images](./diagnose-and-inspect.md) covers metadata inspection and quantitative B→S→H exposure/skin/highlight analysis with region sampling across CLI and MCP.
- [Sync photo edits and snapshots](./edit-sync-and-snapshots.md) covers cross-process per-photo edit persistence, named SDR/HDR edit snapshots, and Mac reopen restoration.
- [Presets, looks, and Mac workspace](./presets-and-workspace.md) covers catalog look discovery, preset persistence, Mac quick-preset UI, geometry draft workspace, and batch selection flow.
