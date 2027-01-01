---
name: rawlab-photo-agent
description: Operate RawLab (sony2fuji CLI, Edit JSON v25/v5/v7, native --analyze, SQLite WAL sync/snapshots, live desktop window takeover IPC, 54 built-in looks/master recipes, Presets/presets.json, and Edits/edits.db) to inspect, quantitatively diagnose (B->S->H), grade, export, and GUI-sync RAW/DNG/ARW/CR3/RAF/NEF/X3F and raster photos. Use whenever the user asks to tune, color-grade, fix exposure/skin/highlights, apply Japanese/film/landscape/night/monochrome/Song-Wabi-Sabi looks, create RawLab presets, or batch-process photos with RawLab.
---

# RawLab Photo Agent (`v25` Edition)

Drive RawLab's exact C++17 rendering engine (`lutools`/`sony2fuji`) using the 141-video photography post-processing knowledge base (`B -> S -> H`: Brightness -> Saturation -> Hue, light/shadow hierarchy first, color grading second).

## KB Iron Law

1. **Tone is bone, color is skin (影调为骨、色调为皮)**: Always lock **Exposure / Black-White Endpoints / Highlights-Shadows / Curve** before touching saturation, HSL, Calibration, Selective Color, or Split Toning.
2. **Never skip quantitative diagnosis**: Measure first (never guess from memory). Anchor key pixels (`skin`, `sky`, `neutral_gray`, `backdrop`) using `--sample x,y,label` or IPC `region_anchors`.
3. **Subtract before adding (视觉减法)**: Fix color casts, blown highlights, muddy shadows, and competing high-saturation distractions before stacking creative film looks or halation/bloom.
4. **Never fight RGB/HSB physics**: Brightening lowers perceptual saturation; dark-red histogram tails read as cyan-blue shadows; Visual Fuse requires lightness-first rescue; `Selective Color -> Blacks` never uses negative Yellow (`-Y` pollutes deep blacks blue-purple).

## Three Execution Modes

Pick the highest-fidelity mode available:

| Mode | When to Use | Entry Point | Store / Undo Policy |
| :--- | :--- | :--- | :--- |
| **1. Live Takeover (`window_takeover`)** | RawLab Desktop is open on the target photo and the user wants interactive tuning | `sony2fuji --takeover` (or `rawlab_agent.py takeover`) / MCP `darkroom_assist` & `takeover_*` | JSON-RPC 2.0 over local UDS/Named Pipe; explicit confirmation modal; 1 baseline snapshot per session; `source_kind = agent_assistant` / `agent_cli` / `agent_mcp` |
| **2. Headless Native SQLite / CLI** | Batch/background edits, presets, snapshots, or GUI hot-reload without window takeover | `rawlab_agent.py sync-edit` / `sync-preset` (delegates to `--sync-photo-edit` / `--save-preset`) or MCP `sync_photo_edit` | SQLite WAL (`edits.db`) + `.edits.notify` hot-reload fence + automatic pre-apply snapshot |
| **3. Spec Compiler (`rawlab_agent.py --spec`)** | Compiling UI-unit JSON recipes to Edit JSON `v25` (with `v5`/`v7` fallback) for preview/export/verify | `rawlab_agent.py doctor`, `diagnose`, `render` | Emits SDR `v25` automatically when CLI supports `max_edit_schema_version >= 25` |

> **CLI Discovery**: `scripts/rawlab_agent.py` auto-discovers `sony2fuji` via `--cli`, `RAWLAB_CLI`, `PATH`, `/Applications/RawLab*`, or active RawLab checkouts (`lutools/build-macos/sony2fuji`).

## 6-Step Closed-Loop SOP

1. **Doctor / Capability Check**:
   ```bash
   python3 scripts/rawlab_agent.py doctor --json
   ```
   Verify `max_edit_schema_version` (`25` enables full v25 grading), `native_commands` (`analyze`, `save_preset`, `sync_photo_edit`, `takeover`), and `hdr_looks_count`.
2. **Baseline Quantitative Diagnosis (`--analyze` preferred)**:
   ```bash
   python3 scripts/rawlab_agent.py diagnose --input <photo> --preview-out /tmp/before.png --sample 0.50,0.38,skin --sample 0.50,0.12,sky
   ```
   Uses native C++ `sony2fuji --analyze` when supported (falls back to pure-stdlib 16-bit PNG `analyze_png` on older CLIs). Read `blacks_0_10_pct`, `shadows_10_25_pct`, `midtones_25_75_pct`, `highlights_75_90_pct`, `whites_90_100_pct`, clipping percentages, `cast_hint`, and per-sample `HSB` / `skin_anchor` metrics.
3. **Select Scene Playbook & Compile `v25` Spec**:
   - Read [references/02-quantitative-diagnosis-bsh.md](references/02-quantitative-diagnosis-bsh.md) for diagnosis rules & East Asian / Cold-White skin windows.
   - Read [references/03-genre-grading-playbooks.md](references/03-genre-grading-playbooks.md) (8 playbooks: Portrait Clean Film, Japanese Airy Daylight, Landscape Golden Hour, Vintage Analog Film, Night Cinema/Cyberpunk, Minimalist Monochrome Zen, Song/Wabi-Sabi/Morandi, Misty Forest 5-Stage Spatial Depth).
   - Read [references/04-looks-and-master-recipes.md](references/04-looks-and-master-recipes.md) for the exact 54-look selectable catalog (13 active v6 master recipes, 16 F-Log2, 24 bundled, 1 HDR Silver).
   - Read [references/01-rawlab-parameter-mapping.md](references/01-rawlab-parameter-mapping.md) for exact UI ↔ Edit JSON v25 ↔ `sync_photo_edit` ↔ `presets.json` units and sign inversions (`highlights`!).
4. **Render Preview & Validate Recipe**:
   ```bash
   python3 scripts/rawlab_agent.py render --input <photo> --spec <spec.json> --recipe-out /tmp/recipe.json --preview-out /tmp/after.png --diagnose
   ```
   `render` validates via `sony2fuji --recipe <file> --print-recipe --json` before preview/export. Check `warnings` for any downgraded fields or raster constraints.
5. **Re-Diagnose & Pitfall Audit**:
   Compare `/tmp/before.png` vs `/tmp/after.png` metrics (never stop at a blind single shot). Audit against [references/05-pitfalls-and-anti-patterns.md](references/05-pitfalls-and-anti-patterns.md). If `|ΔEV| > 2.0` or `|Δshadows| > 55.0`, confirm intent before committing large jumps.
6. **Persist / Sync / Export**:
   - Export final file: `render --export-out <out.jpg|png|dng> [--jpeg-quality 95]`
   - Sync to photo record (SQLite WAL + `.edits.notify` + auto-snapshot):
     `python3 scripts/rawlab_agent.py sync-edit --photo <photo> --spec <spec.json> --source-kind agent_cli --source-note "..."`
   - Save reusable preset:
     `python3 scripts/rawlab_agent.py sync-preset --name "<Name>" --input <photo> --spec <spec.json> --overwrite`
   - Live window takeover call:
     `python3 scripts/rawlab_agent.py takeover --method get_scopes [--window-id <id>]`

## References & Examples

- [references/01-rawlab-parameter-mapping.md](references/01-rawlab-parameter-mapping.md) — Full `v25` Rosetta Stone (including `calibration`, `color_grading` v2 `luminance`/`global`/`blending`/`balance`, `curve` `apply_to_luminosity`/`parametric`, `point_color`, `selective_color`, `bw.mixer`, `halation`/`bloom`, `grain`, `sharpen_v2`, `defringe`, `local_masks`).
- [references/02-quantitative-diagnosis-bsh.md](references/02-quantitative-diagnosis-bsh.md) — KB Vol 01–04 rules, RGB↔HSB physics, Weber-Fechner grayness paradox, Visual Fuse rescue, skin & Cold-White anchors.
- [references/03-genre-grading-playbooks.md](references/03-genre-grading-playbooks.md) — 8 scene grading playbooks (`v25`).
- [references/04-looks-and-master-recipes.md](references/04-looks-and-master-recipes.md) — Exact 54-look selectable catalog (13 active v6 master recipes + 16 F-Log2 + 24 bundled + 1 HDR Silver).
- [references/05-pitfalls-and-anti-patterns.md](references/05-pitfalls-and-anti-patterns.md) — Top 20 KB pitfalls & anti-patterns.
- `examples/` — `japanese-airy-daylight-spec.json`, `landscape-golden-hour-spec.json`, `portrait-clean-film-spec.json` (v25 ready).
