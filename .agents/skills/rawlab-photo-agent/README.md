# rawlab-photo-agent

A portable, zero-dependency Agent Skill for color-grading, diagnosing, exporting, and GUI-syncing photographs with **RawLab** (`sony2fuji` CLI, Edit JSON `v5`/`v7`, 54 built-in Master Recipes & Film Looks, `Presets/presets.json`, and macOS `Edits/edits.json`).

Rooted in a 141-video computational color-grading knowledge base (`B -> S -> H` quantitative diagnosis, Tone-before-Color iron law, monotone PCHIP curve sculpting, East Asian skin benchmarks, and aerial perspective depth separation).

---

## Features

- **Look-first correction** (`scripts/photo_tune.py`): the agent judges by eye on side-by-side sheets, the program solves white balance from real white objects and writes the recipe. Needs an agent that can view images, and Pillow. `level --building` and `level --far-edge` also need numpy.
- **Everything else without third-party Python packages**: built strictly on Python 3.9+ standard library (`scripts/rawlab_agent.py`), using native C++ `sony2fuji --analyze` when available with a pure-stdlib 8/16-bit PNG decoder fallback.
- **Exact RawLab Engine Alignment**: Automatically handles UI-to-Core sign/scale conversions (`highlights` sign inversion, `black_point`/`clarity`/`vibrance`/`dehaze` `-100..100` vs `-1..1` differences, fixed `[0,0]`/`[1,1]` PCHIP tone curves, `camera` WB schema rules, Sigma `.x3f` schema `v7`).
- **Quantitative `B -> S -> H` Diagnostics**: Computes 5-zone luma percentages, clipping/crush risk, midtone color balance ratios (`R/G`, `B/G`), "Visual Fuse" melting saturation risk, 8-band HSL distribution, and exact pixel-patch HSB probing (`--sample x,y,label` with portrait cheek check).
- **GUI Interoperability**:
  - `sync-preset` writes valid locked `Presets/presets.json` entries (preserving NFC trimming, lowercase UUIDs, integer timestamps, and `AdjustmentTransferPayload` units).
  - `sync-edit` writes macOS `Edits/edits.json` records with bit-exact CF-reference-date timestamps so opening the photo in RawLab Mac restores all Agent slider positions immediately.

---

## Repository Structure

```text
rawlab-photo-agent/
├── SKILL.md                             # Look-first tuning loop, measured slider table, series and stop rules
├── README.md                            # Installation & CLI usage documentation
├── .gitignore
├── assets/
│   └── catalog_metadata.json            # Metadata for 14 Master Recipes, 11 Fuji F-Log2, 29 Bundled Looks
├── scripts/
│   ├── photo_tune.py                    # Look, option sheets, white balance from neutrals, compare, recipe (needs Pillow)
│   ├── photo_upright.py                 # Tilt from all upright edges of buildings or a far shore (needs numpy)
│   └── rawlab_agent.py                  # Main CLI bridge & PNG BSH analyzer (Python >= 3.9)
├── references/
│   ├── 01-rawlab-parameter-mapping.md   # UI <-> Edit JSON v25/v5/v7 <-> presets.json <-> sync_photo_edit
│   ├── 02-seeing-and-measuring.md       # Judging scene, light, white balance and skin by eye, with numbers as support
│   ├── 03-genre-grading-playbooks.md    # 7 genre grading recipes & curve blueprints
│   ├── 04-looks-and-master-recipes.md   # Reference guide for all 54 built-in looks
│   ├── 05-pitfalls-and-anti-patterns.md # Traps seen on RawLab output
│   └── strengths-v4.md                  # How strongly each slider acts, one file per processing version
└── examples/
    ├── japanese-airy-daylight-spec.json
    ├── portrait-clean-film-spec.json
    └── landscape-golden-hour-spec.json
```

---

## When RawLab gets a new processing version

The guide says what to do, `references/strengths-v<version>.md` says how much. A new version needs a new table, not a new guide:

1. Measure every slider again on real photos and on step wedges.
2. Copy the newest table to `strengths-v<new>.md`. Keep the headings, the row names and the column order, because programs read them. Replace the numbers, and delete advice that no longer holds.
3. If the new version needs a newer Edit JSON schema, set it in `Session.recipe` in `scripts/photo_tune.py`. `start` then picks the new version by itself on every RawLab that accepts it, and older ones keep their table.
4. Tune the same photos with the old and the new table, in all kinds of light, and compare them side by side.
5. The style recipes in references 03 and 04 are written for version 4. Adapt or mark them.

---

## Installation

### Prerequisites
- Python `>= 3.9`
- **RawLab** (`sony2fuji` CLI binary) — bundled with RawLab Mac, RawLab CLI builds, or compiled from source (`lutools/build-macos/sony2fuji`).

### Install as an Agent Skill

Install directly via `skills` CLI, or clone the repository and symlink/copy `skills/rawlab-photo-agent` into your AI coding agent's skill root:

```bash
# Option 1: skills CLI
npx skills add dancancer/rawlab-photo-agent

# Option 2: Clone monorepo & symlink
git clone git@github.com:dancancer/rawlab-photo-agent.git ~/mycode/rawlab-photo-agent

# Google Antigravity (global)
ln -s ~/mycode/rawlab-photo-agent/skills/rawlab-photo-agent ~/.gemini/config/skills/rawlab-photo-agent

# Claude Code (personal)
ln -s ~/mycode/rawlab-photo-agent/skills/rawlab-photo-agent ~/.claude/skills/rawlab-photo-agent

# Codex / Project-local standard
ln -s ~/mycode/rawlab-photo-agent/skills/rawlab-photo-agent .agents/skills/rawlab-photo-agent
```

### Environment Variables (Optional Overrides)

`rawlab_agent.py` auto-discovers `sony2fuji` and LUT folders across standard macOS/Linux/Windows install paths, `PATH`, and active RawLab checkouts. Override any path explicitly via environment variables or CLI flags:

| Variable | CLI Flag | Purpose |
| :--- | :--- | :--- |
| `RAWLAB_CLI` | `--cli` | Explicit path to `sony2fuji` executable |
| `RAWLAB_LOOKS_DIR` | `--looks-dir` | Extra `os.pathsep`-delimited LUT directories |
| `RAWLAB_DATA_DIR` | `--data-dir` | Override RawLab `Application Support/RawLab` directory |
| `RAWLAB_REPO` | — | Hint path to a RawLab source checkout containing `lutools/` and `Shared/` |

---

## Quick CLI Cheatsheet

```bash
# 1. Verify CLI, look files, and RawLab data store
python3 scripts/rawlab_agent.py doctor --json

# 2. Diagnose original photo + inspect before.png visually
python3 scripts/rawlab_agent.py diagnose \
  --input photo.DNG \
  --preview-out /tmp/before.png \
  --sample 0.5,0.35,skin

# 3. Render preview & BSH diagnostics from a UI spec JSON
python3 scripts/rawlab_agent.py render \
  --input photo.DNG \
  --spec examples/japanese-airy-daylight-spec.json \
  --recipe-out /tmp/recipe.json \
  --preview-out /tmp/after.png

# 4. Export full-resolution JPEG
python3 scripts/rawlab_agent.py render \
  --input photo.DNG \
  --spec examples/japanese-airy-daylight-spec.json \
  --export-out /tmp/graded.jpg \
  --jpeg-quality 95

# 5. Save preset & sync per-photo edits to RawLab Mac GUI
python3 scripts/rawlab_agent.py sync-preset --name "Japanese Airy" --input photo.DNG --spec examples/japanese-airy-daylight-spec.json
python3 scripts/rawlab_agent.py sync-edit --photo photo.DNG --spec examples/japanese-airy-daylight-spec.json
python3 scripts/rawlab_agent.py read-edit --photo photo.DNG
```

---

## MCP Integration Note

RawLab also provides an official lightweight stdio MCP wrapper (`tools/mcp/rawlab_mcp.py` in the RawLab repository) exposing `capabilities`, `validate_recipe`, `image_info`, `render_preview`, and `export_photo`. This skill works seamlessly alongside or independently of `rawlab_mcp`, adding `B -> S -> H` quantitative PNG diagnostics, Master Recipe expansion, and `presets.json` / `edits.json` GUI synchronization.
