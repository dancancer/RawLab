# Develop and export photos

Develop and export lets a user or MCP client decode a RAW or raster photo, apply exposure and film look adjustments (`F-Log2` `.cube` or `.rlook`), render a bounded preview, export a full-resolution 16-bit PNG/JPEG/rendered DNG without overwriting existing files, and preview neutral-vs-edited output in the Mac desktop window.

## Sub-features

- `develop-validate` validates a v5 edit recipe and emits explicit normalized defaults without opening image pixels.
- `develop-cli-export` renders a full-resolution 16-bit PNG from a DNG RAW input with an F-Log2 LUT look.
- `develop-mcp-preview` renders a downsampled PNG preview over stdio MCP without clobbering existing destinations.
- `develop-mcp-no-overwrite` rejects exporting or previewing to an already-existing output path.
- `develop-mac-preview` opens a photo in the Mac desktop `EditorView`, adjusts exposure, and renders settled neutral and result bitmaps.

## How to get to it (user POV)

- Run `sony2fuji --recipe <recipe.json> [--preview <out.png> --long-edge <px>] --json` in a terminal.
- Call MCP tools `validate_recipe`, `render_preview`, and `export_photo` on `rawlab_mcp`.
- Open a photo in `RawLab Mac`, select the Exposure tool in the bottom dock, and adjust EV in split comparison view.

## Driving it with control-rawlab

Preconditions:

- `control-rawlab doctor --run-id "$RUN_ID"` returns `ok: true`.
- `@FIXTURES/bayer-demosaic.dng` and `@FIXTURES/golden-flog2-look.cube` exist in the run's seeded fixtures.
- `@EXPORTS/cli-developed.png` and `@EXPORTS/mcp-preview.png` do not yet exist.

- **Stage recipe.** Write a v5 RAW recipe targeting `@EXPORTS/cli-developed.png`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab write-json --run-id "$RUN_ID" --dest "@WORK/develop-v5.json" --json '{"schema_version":5,"processing":{"family":"rawlab","version":3,"quality":"standard"},"input":{"path":"@FIXTURES/bayer-demosaic.dng","type":"raw"},"edits":{"exposure":{"mode":"scene","ev":0.6},"look":{"path":"@FIXTURES/golden-flog2-look.cube","strength":1.0}},"output":{"path":"@EXPORTS/cli-developed.png","format":"png"}}'`. Output JSON reports `ok: true`.
- **Validate recipe via MCP.** Call `validate_recipe`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "develop/validate" --tool validate_recipe --args '{"recipe_path":"@WORK/develop-v5.json"}'`. Response `structured_content.ok` is `true` and normalized defaults are populated.
- **Export 16-bit PNG via CLI.** Execute final export. Run `.agents/skills/verify-rawlab/scripts/control-rawlab cli --run-id "$RUN_ID" --artifact "develop/cli-export" -- --recipe "@WORK/develop-v5.json" --json`. Exit code is `0`, `envelope.ok` is `true`, and `captured_outputs` records a non-empty PNG copy with SHA-256 in `.cache/tmp/verify-rawlab/evidence/$RUN_ID/develop/cli-export_outputs/`.
- **Render preview via MCP.** Render a 256px preview through stdio MCP. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "develop/mcp-preview" --tool render_preview --args '{"recipe_path":"@WORK/develop-v5.json","output_path":"@EXPORTS/mcp-preview.png","long_edge":256}'`. Response `ok` is `true` and `mcp-preview.png` is captured in `develop/mcp-preview_outputs/`.
- **Verify overwrite protection.** Repeat `render_preview` to the same `@EXPORTS/mcp-preview.png` with `--expect-error`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "develop/mcp-no-overwrite" --tool render_preview --expect-error --args '{"recipe_path":"@WORK/develop-v5.json","output_path":"@EXPORTS/mcp-preview.png","long_edge":256}'`. MCP returns `is_error: true` refusing to overwrite the existing file.
- **Drive Mac single-photo preview.** Exercise `EditorView` preview rendering and `+0.75 EV` adjustment on macOS. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mac-ui --run-id "$RUN_ID" --artifact "develop/mac-single-preview" --scenario single-preview`. Output JSON lists `PASS: Single preview renders result and neutral` and `PASS: Single preview snapshot succeeds`.

## Gotchas

- Raster inputs (`input.type: "raster"`) require `edits.exposure.mode: "sensor"` and `edits.white_balance.mode: "none"` (or omitted); camera WB modes fail validation on raster recipes.
- `rawlab_mcp` refuses to overwrite existing files in `@EXPORTS`; always give each positive render step a fresh filename.
- Integer JSON fields (such as `schema_version`, `jpeg_quality`, and `processing.version`) reject float literals like `5.0`.
