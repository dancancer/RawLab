# Diagnose and inspect images

Diagnose and inspect lets a user or agent query format/dimension/color metadata and run quantitative B→S→H (Brightness → Saturation → Hue) histogram, clipping, and normalized region sampling on either a source image or an edited recipe before deciding grading adjustments.

## Sub-features

- `inspect-info` reads image dimensions, format, and pipeline compatibility metadata via CLI and MCP.
- `diagnose-source` computes B→S→H exposure/clipping/chroma metrics and normalized `(x,y[,label])` region probes on an unedited image.
- `diagnose-recipe` runs B→S→H diagnosis after applying a v5 recipe so exposure shifts are reflected quantitatively.

## How to get to it (user POV)

- Run `sony2fuji --info <image> --json` or `sony2fuji --input <image> --analyze [--sample x,y,label] --json`.
- Run `sony2fuji --recipe <recipe.json> --analyze [--sample x,y,label] --json`.
- Call MCP tools `image_info` and `diagnose_image` on `rawlab_mcp`.

## Driving it with control-rawlab

Preconditions:

- `control-rawlab doctor --run-id "$RUN_ID"` returns `ok: true`.
- `@FIXTURES/bayer-demosaic.dng` and `@FIXTURES/golden-raster.png` exist.

- **Inspect RAW metadata via MCP.** Call `image_info` on `@FIXTURES/bayer-demosaic.dng`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "diagnose/mcp-info" --tool image_info --args '{"image_path":"@FIXTURES/bayer-demosaic.dng"}'`. `structured_content.ok` is `true` and `result` reports dimensions and RAW format details.
- **Diagnose baseline image with region sample via CLI.** Probe center region `(0.5,0.5,center)`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab cli --run-id "$RUN_ID" --artifact "diagnose/cli-baseline" -- --input "@FIXTURES/bayer-demosaic.dng" --analyze --sample "0.5,0.5,center" --long-edge 512 --json`. `envelope.ok` is `true` and `result` contains B→S→H summary metrics plus the `center` sample entry.
- **Stage +1.2 EV recipe and diagnose via MCP.** Write a brightened recipe and run `diagnose_image`. Run `.agents/skills/verify-rawlab/scripts/control-rawlab write-json --run-id "$RUN_ID" --dest "@WORK/bright-v5.json" --json '{"schema_version":5,"processing":{"family":"rawlab","version":3,"quality":"standard"},"input":{"path":"@FIXTURES/bayer-demosaic.dng","type":"raw"},"edits":{"exposure":{"mode":"scene","ev":1.2}},"output":{"path":"@EXPORTS/unused-bright.png","format":"png"}}'` and `.agents/skills/verify-rawlab/scripts/control-rawlab mcp --run-id "$RUN_ID" --artifact "diagnose/mcp-bright" --tool diagnose_image --args '{"recipe_path":"@WORK/bright-v5.json","samples":["0.5,0.5,center"],"long_edge":512}'`. `structured_content.ok` is `true` and the `center` probe luminance exceeds the baseline run's luminance.

## Gotchas

- `diagnose_image` accepts **either** `image_path` **or** `recipe_path`, never both in the same call.
- Region sample coordinates are normalized floats in `[0, 1]`, not pixel coordinates, and at most 16 samples are accepted per call.
- `diagnose_image` on a recipe does not write `output.path`, so `output.path` only needs to sit inside an allowed write root (`@EXPORTS/...`).
