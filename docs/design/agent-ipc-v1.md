# RawLab Local Agent IPC v1 & Natural-Language Darkroom (#784) Contract

- Status: Protocol Locked (`v0.18.0` / Track A `W0-4`)
- Implementations:
  - Desktop IPC & orchestrator: `RawLabMac/Sources/Agent/`, `RawLabWindows/Agent/`
  - MCP client & darkroom loop: `tools/mcp/src/rawlab_mcp/ipc_client.py`, `tools/mcp/src/rawlab_mcp/darkroom_agent.py`
  - Single-source scopes derivation: `lutools/src/domain/recipe/agent_scopes.cpp` (`sony2fuji_derive_agent_scopes`)
- Machine fixtures:
  - [`Shared/fixtures/agent-ipc-v1.json`](../../Shared/fixtures/agent-ipc-v1.json)
  - [`Shared/fixtures/agent-darkroom-replay-v1.json`](../../Shared/fixtures/agent-darkroom-replay-v1.json)
  - [`Shared/fixtures/agent-scope-metrics-v1.json`](../../Shared/fixtures/agent-scope-metrics-v1.json)
  - [`Shared/fixtures/agent-mask-edits-v1.json`](../../Shared/fixtures/agent-mask-edits-v1.json)
- Single-source parameter spec:
  - [`Shared/specs/adjustment-fields-v1.json`](../../Shared/specs/adjustment-fields-v1.json)
  - [`Shared/specs/agent-policy-v1.json`](../../Shared/specs/agent-policy-v1.json)
  - [`tools/mcp/src/rawlab_mcp/agent_spec_v25.json`](../../tools/mcp/src/rawlab_mcp/agent_spec_v25.json)

## 1. Execution Modes

| Mode | Path | UI Interaction | Provenance `source_kind` | Auto-Snapshot Policy |
| :--- | :--- | :--- | :--- | :--- |
| `batch` | CLI / `rawlab-mcp` direct SQLite WAL (`edits.db` + `.edits.notify`) | None (background; GUI hot-reloads via `.edits.notify` epoch fence) | `agent_mcp` \| `agent_cli` | 1 pre-apply snapshot before each mutating apply (`"Before agent edit"`) |
| `window_takeover` | Live desktop window JSON-RPC 2.0 over UDS (macOS) / Named Pipe (Windows) | Explicit first-takeover confirmation sheet, then locked edit sliders + retained view/scope/stop controls | `agent_assistant` (or authenticated `agent_cli` / `agent_mcp` takeover) | Exactly 1 pre-session baseline snapshot on the first mutating `apply_edits` in the session (`snapshot_session_id`) |

Manual desktop edits write `source_kind = "user"`, `source_note = ""`, and do not trigger agent auto-snapshots.

## 2. Transport, Discovery & Liveness

All local IPC traffic uses **newline-delimited UTF-8 JSON-RPC 2.0** messages (`max_frame_bytes = 16777216`, localhost-only IPC; no TCP socket is opened).

### 2.1 Discovery Directory & Permissions

- **macOS**:
  - Default directory: `~/Library/Application Support/RawLab/Agent/` (overridable via `RAWLAB_AGENT_IPC_DIR` for isolated testing).
  - Directory mode: `0700`.
  - Socket path: `rawlab-agent-v1-<pid>-<window_id>.sock` (`0600`).
  - Per-window discovery file: `window-<window_id>.json` (`0600`).
  - Foreground window pointer: `active.json` (`0600`, atomic rename replace).
- **Windows**:
  - Named Pipe: `\\.\pipe\RawLab-Agent-v1-<pid>-<window_id>` created with `FILE_FLAG_FIRST_PIPE_INSTANCE` and an explicit current-user-only DACL.
  - Discovery directory: `%LOCALAPPDATA%\RawLab\Agent\` (overridable via `RAWLAB_AGENT_IPC_DIR`), per-window discovery file `window-<window_id>.json` and `active.json` restricted to the current Windows user SID.

### 2.2 Discovery Payload Schema (`version == 1`)

```json
{
  "version": 1,
  "pid": 48210,
  "endpoint": "~/Library/Application Support/RawLab/Agent/rawlab-agent-v1-48210-main-1.sock",
  "token": "base64url-256bit-ephemeral-secret",
  "window_id": "win-1a2b3c4d",
  "active_photo_path": "/Pictures/Import/DSC01042.ARW",
  "started_at_ms": 1765800000000
}
```

Required fields on every `window-<window_id>.json` and `active.json`:
1. `pid` (positive integer OS process ID)
2. `endpoint` (nonempty UDS filesystem path or Windows Named Pipe path)
3. `token` (nonempty CSPRNG session token, `>= 32` characters, compared constant-time on every RPC call)
4. `window_id` (nonempty stable window identifier)
5. `active_photo_path` (`string | null`, canonical UTF-8 path of the currently open photo in that window)
6. `started_at_ms` (non-negative Unix millisecond timestamp of discovery registration)

### 2.3 Stale Cleanup & Multi-Window Disambiguation

1. **PID Liveness Check**: Before connecting, a client verifies PID liveness (`kill(pid, 0)` on macOS; `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)` + exit code `STILL_ACTIVE` on Windows) and probes the endpoint (`connect()` / pipe connect). Dead or unreachable discovery files are treated as stale and unlinked cleanly.
2. **Startup Sweeper**: On launch, RawLab Desktop sweeps stale `window-*.json`, orphan `.sock` files, and stale `active.json` entries whose PIDs are no longer live or whose `started_at_ms` predates process start.
3. **Target Resolution**:
   - If the client specifies `--window-id <id>` (or `window_id`), resolve `window-<id>.json` directly (error `-32004` `window_not_found` if absent/stale).
   - If `window_id` is omitted, resolve `active.json` when present and matching a live window.
   - If multiple live windows exist and `active.json` is absent or ambiguous, fail closed with `-32004` (`ambiguous_window`) returning candidate `{window_id, active_photo_path}` entries rather than guessing.

## 3. Takeover Authorization, Revocation & UI Lock Contract

### 3.1 First-Takeover Modal Confirmation

Before any mutating `window_takeover` operation (or explicit takeover lock acquisition) executes on a window session, RawLab Desktop displays a modal confirmation prompt showing:
- Client application / caller label and `source_kind` (`agent_assistant`, `agent_cli`, `agent_mcp`)
- Target `active_photo_path` and summary of requested intent
- Two actions: **Allow for Session** and **Deny** (auto-declines on 60s timeout)

State transitions and error semantics:
- **Allow** -> creates scoped `takeover_session_id`, enters `window_takeover` mode, shows persistent top takeover banner with **Stop Agent** control.
- **Deny** / **Modal Timeout** / **User clicks Stop Agent during session** -> immediately revokes `takeover_session_id`, unlocks UI controls, and returns JSON-RPC error **`user_revoked` (`-32010`)**.
  - `user_revoked` MUST NEVER be reported as `permission_denied` or `unsupported`.
  - After a timeout the window says that the edit was not applied, because the user may not have seen the prompt. After **Deny** it says nothing.
- Invalid/missing `token` or unauthorized workspace path -> **`permission_denied` (`-32011`)**.
- Unsupported capability, rendition (`hdr` on SDR-only session), or unknown method/schema -> **`unsupported` (`-32012`)**.

### 3.2 Control Locking Matrix During `window_takeover`

- **Locked controls**:
  - Adjustment inspector sliders, tone curves, color grading wheels, point/selective color, film emulsion / optical diffusion, local masks (`Mask Stack v1`), and crop/perspective mutations
  - Preset apply / overwrite / delete and manual snapshot apply / restore / delete
  - Photo export and switching/closing the active photo while an agent step is executing
- **Retained responsive controls**:
  - Viewport **Pan & Zoom**
  - **Before / After (A/B)** preview comparison toggle
  - **Scopes & Diagnostics** (`Histogram`, `RGB Parade`, `Vectorscope`, clipping indicators, `Skin Anchor`)
  - **Stop / Revoke Agent** button (triggers `user_revoked` immediately and releases lock)
- The mask and spot-heal tools on the canvas belong to the locked controls. When the lock begins, a stroke or drag in progress is ended as if the user had let go, and is saved before the agent's edit is merged.

### 3.3 The Photo and the Masks an Edit Was Made For

A user change made after the agent looked at the photo always wins.

1. **Photo of a request.** The target of `apply_edits` is `target_photo_path`; when it is omitted or empty, the photo last read with `get_state` or edited with `apply_edits`, whichever came last; when there is none, the open photo. If another photo is open, the request fails with `-32602`, `data.reason = "photo_mismatch"`, before any prompt is shown. The open photo is remembered when the request arrives. If it is no longer open when the edit is about to run, the request fails with `-32602`, `data.reason = "photo_changed"`, and the takeover this request has started is released without revoking the session; switching or closing the photo ends a waiting prompt in the same way. An explicit `target_photo_path` of `render_preview` and `get_scopes` is checked for `photo_mismatch` too. Paths are compared after resolving links (on Windows without regard to case).
2. **Masks the agent has seen.** A window keeps one record: the photo and its complete masks as last returned by `get_state`. The mask part of an edit is compared with it by the core (Mask Edit Rule 9). A `get_state` whose reply lists no masks although the photo has some (macOS in HDR) counts as not having read them.
   - After an edit (or an agent `undo` on Windows), the layers the agent has written or reverted are recorded as they are now. A layer that was not as recorded just before the edit or `undo` was changed, added or deleted by the user, and the agent has not read that: its old entry stays, or it stays without one. So the agent can go on editing its own layers, and a change of the user stays protected.
   - A refused mask part, `render_preview` and `get_scopes` leave the masks in the record alone, so sending a refused edit again is refused again until `get_state` has been called.
   - The record belongs to the window, not to a session: `get_state` does not say who asks. With two agents on one window, a read by one also counts for the other.
   - When the takeover ends (`release`, `stop`, or the user stops the agent), the masks are forgotten and the next agent has to read them; the photo stays recorded until the next `get_state` or edit, so a late edit without a target does not land on another photo. The record ends with the window. For another photo than the recorded one the masks count as never read.
3. **Order of checks in `apply_edits`.** Before the prompt: takeover enabled, token, session not revoked; a photo is open; its path is the target; parameters are readable; the editor is not busy. Then the prompt, if the session is not approved yet. After it, without giving up the UI thread in between: session still not revoked; same photo; not busy; end and save a stroke in progress; merge the masks held now; large-jump check; baseline snapshot; write. A failure before the write changes nothing. If it is `busy` before the merge (on Windows also at the write), the takeover this request has started is released without revoking the session. What another process has saved for this photo in the meantime is loaded before the merge, or the edit fails with `busy`. Two gaps are left: on macOS and Linux the check comes right before the write, not in it, so a save that lands exactly between the two is overwritten; on Windows an unsaved change of the user is saved first, over what the other process wrote.
4. **Baseline.** The pre-session baseline belongs to one session and one photo. It is created before the first actual change and forgotten when the takeover ends, so a session id that is used again starts a new one. "Restore to before takeover" is only possible on the photo of the snapshot.

## 4. JSON-RPC 2.0 Methods (`agent-ipc-v1`)

Every request passes `params._auth = { "token": "<token>" }` (or top-level transport auth handshake) plus `window_id` when targeting a specific window.

1. **`capabilities`**:
   - Returns `{ protocol_version: 1, recipe_schema_version: 25, platform, window_id, active_photo_path, supported_modes, guardrails, total_parameters, transferable_parameters, local_only_parameters, provenance_sources, parameters }` sourced directly from `AdjustmentFieldSpec.v25Capabilities` / `agent_spec_v25.json`.
   - Every parameter descriptor includes `field_id`, `group`, `readonly`, `transferable`, `value_type`, `wire_precision`, `nullable`, `hdr_only`, `protocol` ranges, `model` scaling, and `ui` (`exposed`, `modes`, `unit`, `min`, `max`, `default`, `step`, `sub_steps`).
2. **`get_state`**:
   - Reading the state is what allows an agent to edit existing mask layers (section 3.3).
   - Returns `{ photo_path, is_raw, rendition, processing_version, schema_version, provenance, state_protocol, state_ui, active_session_id, baseline_snapshot_id }`.
3. **`apply_edits`**:
   - Params: `{ session_id?, target_photo_path?, mode: "diff" | "absolute", units: "ui" | "protocol", changes: { <field_id>: <value> }, mask_stack?: [...], confirm_large_jump?: bool, provenance: { source_kind, source_note, source_timestamp_ms? }, undo_group_label?: string }`.
   - On the first mutating call for `session_id` and this photo that produces at least one actual state change, atomically records **1** pre-session baseline snapshot (`"Before agent edit"`) BEFORE mutating `edit_records`, commits provenance (`source_kind`, `source_note <= 512 chars`, `source_timestamp_ms >= 0`), and pushes **1** atomic Undo transaction (including any `Mask Stack v1` mutations). If nothing in the edit actually changes the photo's state (e.g. a no-op mask edit or refused mask edit with no other changing fields), no baseline snapshot is created and no Undo step is pushed; until the first actual change, `baseline_snapshot_id` in the reply is `null`.
   - Returns `{ applied: true, baseline_snapshot_id, undo_transaction_id, applied_fields, clamped_fields, mask_edit?, state_protocol, state_ui, provenance }`. `applied: true` means the request was carried out; when nothing in the photo changed, `applied_fields` is empty. The window never tells the user "applied" in that case, and names a left-out mask part in the step and in the status line in the language of the app.
   - `geometry.quarter_turns` goes round: the target is taken modulo 4 before the range check, in every mode, so `+1` from `3` gives `0` and `-1` from `0` gives `3`. This is not a clamp.
   - **`mask_edit` (optional)**: Present only when the edit included a mask part (`local.masks`, `mask_stack`, `masks`, or `local_masks`). Shape: `{ "status": "applied" | "refused", "reason": "<lowercase reason code>", "detail": "<English diagnostic notes or empty>", "added": n, "changed": n, "removed": n }`. Reason codes: `ok`, `hdr_unsupported`, `multiple_lists`, `malformed`, `duplicate_id`, `limit_exceeded`, `unknown_kind`, `missing_data`, `raster_mismatch`, `changed_since_read`. `clamped_fields` includes `"local.masks"` only when `status == "refused"`.
   - **Mask Edit Rules (single-source in `lutools` `sony2fuji_apply_agent_mask_edit`, verified by [`Shared/fixtures/agent-mask-edits-v1.json`](../../Shared/fixtures/agent-mask-edits-v1.json))**:
     1. A mask edit is a list of changes, one entry per layer. Any stored layer that is not named stays as it is, where it is (including fields unknown to the current version). Layers and components stored without an `id` by an older version are listed, and can be named, by first-free ids.
     2. Known layer `id`: only the named fields change. Sliders and `tone_curve` are always merged into the stored ones, however complete the entry looks. Dotted UI names (`light.contrast`, `light.highlights`, etc.) are always percent (`/ 100`, with `light.highlights` negated; `light.exposure` is EV); plain names are canonical (`-1..1` / `0..1`); specifying both spellings of the same slider with different values in one entry is refused (`malformed`).
     3. Components work the same way: known `id` patches only named fields; unnamed components stay untouched; an unknown or omitted `id` appends a new component with deterministic first-free id. A new `brush` requires non-empty `strokes`; changing a component's `kind` requires the complete new shape (linear `start` and `end`; radial `center` and both radii; brush `strokes`; luminance `low` and `high`; colour `src_hue`, `src_saturation` and `src_luminance`); removing the last component of a layer is refused (`missing_data`, detail `"remove the layer instead"`).
     4. Unknown or omitted layer `id` appends a new layer at the end of the list with deterministic first-free id. Default geometry for new linear (`(0.5,0)-(0.5,1)`, feather `100`) and radial (`(0.5,0.5)`, `r=0.25`, feather `50`, midpoint `50`) layers stays as today.
     5. Deleting is explicit: `{"id": "...", "remove": true}`, for both layers and components. An empty list (`[]`, `{"layers": []}`) or `null` changes nothing; removing an unknown `id` is a no-op noted in `detail`.
     6. Refused as a whole mask part (with `mask_edit.status = "refused"`, `reason`, `detail`, and `"local.masks"` in `clamped_fields`), while the other non-mask changes of the edit are still applied: duplicate `id`, more than one non-`null` mask list in one edit, passing a non-slider limit (counts, lengths, points, radii, rotation, luminance or sampled colour outside `0..1`, hue outside `0..360`, `low > high`, nesting depth, raster budget), a list or entry that cannot be read, an unknown `kind`, missing shape data, a known `id` with a mismatched or undecodable image (`raster`) mask, a named layer that is not as the agent last read it (Rule 9), or non-zero mask changes while in HDR mode. User sliders (`adjustments`, `amount`, `opacity`, `feather`, `flow`, `density`, `midpoint`, strength and tolerance values) are clamped and reported in `detail`.
     7. The rules above are identical in `diff`, `absolute`, and `replace` modes. Sending back what `get_state` returned (including image masks without `raster.data`) changes nothing (`added=0, changed=0, removed=0`, harmless in HDR too). Changing layer order is not offered.
     8. In a multi-step plan (built-in assistant or MCP loop), each step sees the masks as the previous step left them. The built-in assistant's proposal is one list from the masks before the plan to the masks after it, matched by `id`: a layer or component that one step deletes and a later step adds under the same `id` is listed as changed and takes the old place in the order. Preview and applied result are the same.
     9. A layer the edit names must still be as the agent last saw it (section 3.3; for a proposal of the built-in assistant, as it was when the plan began). If it was changed, deleted or added since then, or the agent has never read the masks, the whole mask part is refused with `changed_since_read`; the agent calls `get_state` and bases the edit on the masks it returns. In HDR mode reading again does not help, so the check is left out and the answer is `hdr_unsupported` (Rule 6). The whole layer is compared: every field, also unknown ones and image data; missing ids are filled in first by Rule 1; numbers within single precision are equal. The order of the layers does not count, and neither does any change of a layer that is not named. New layers can always be added.
4. **`render_preview`**:
   - Params: `{ target_photo_path?, max_edge_px?, format?: "png" | "jpeg", adjustments_override?: { units: "ui" | "protocol", changes: {...}, mask_stack?: [...] } }`.
   - The mask part is shown on top of the masks held now, without the check of Rule 9: nothing is written.
   - **Zero-write guarantee**: never modifies `edits.db`, `edits.json`, `.edits.notify`, or the Undo stack. If the mask part in `adjustments_override` is refused, `render_preview` returns an `InvalidParams` error with the refusal reason rather than silently rendering unchanged masks.
   - Returns `{ preview_path | image_base64, width, height, color_space, rendition, zero_write: true }`.
5. **`get_scopes`**:
   - Params: `{ target_photo_path?, roi_normalized?: { x, y, w, h }, include_histogram?: bool, include_skin_anchor?: bool }`.
   - Returns `{ highlight_clip_pct, shadow_clip_pct, oversat_pct, luma_mean, channel_clip_high_any_pct, skin_anchor: { detected, source, anchor_index, hue_deg, saturation_pct, lightness_pct, luma, in_target_window }, histogram }`. Clients may add platform telemetry fields, but never re-derive these.
   - **Single derivation (`lutools` `sony2fuji_derive_agent_scopes`)**: macOS and Windows feed the core `sony2fuji_bsh_diagnosis`, the sampled probes and the `sony2fuji_analyze_image` channel histogram into this one C ABI and pass its result through unchanged. Machine cases: [`Shared/fixtures/agent-scope-metrics-v1.json`](../../Shared/fixtures/agent-scope-metrics-v1.json), consumed by the `lutools`, macOS and Windows tests.
     - `highlight_clip_pct` = `white_blowout_pct` (all three channels `>= 254/255`), symmetric with `shadow_clip_pct` = `shadow_crush_pct` (all three channels `<= 1/255`). `channel_clip_high_any_pct` (any channel `>= 0.996`) is informational only and never triggers convergence. `oversat_pct` = `melting_saturation_pct`, `luma_mean` = `mean_luma_0_1`.
     - Skin anchor source, first match wins: (1) the first probe the caller marks `kind == "skin"` (`source: "explicit_anchor"`; macOS canvas probes carry no kind and never take this path); (2) the first plain probe inside the skin gate — HSB hue `10..48°`, saturation `12..68%`, brightness `>= 25%` (`"probe_sample"`); (3) the orange HSL channel when `active`, coverage `>= 2%` and mean hue `12..45°` (`"orange_hsl"`, `luma` = mean brightness / 100); otherwise `detected: false`, `source: "none"`, `anchor_index: -1`, `in_target_window: true` and null hue/saturation/lightness. `anchor_index` is the zero-based position in the caller's probe list; probes that fail to sample are skipped before the core runs, and clients map the core's index back so a failed probe never shifts later indexes.
     - Skin target window: hue `16..38°` **and** saturation `18..48%` **and** HSB brightness `42..78%` (inclusive). `lightness_pct` is HSB brightness. Gate and window are evaluated on the reported values (hue/saturation/lightness rounded to 0.1, `luma` to 0.001); the clip and saturation percentages are rounded to 0.01 and `luma_mean` to 0.0001.
     - `histogram`: 256 bins of the core channel histogram, each `(2126·R[i] + 7152·G[i] + 722·B[i] + 5000) / 10000` in unsigned 64-bit integer math (Rec.709 weights, exact half up, saturating at `UINT32_MAX`), so every platform gets identical counts; `[]` when no channel histogram is available (no synthetic fallback).
6. **`undo`** (Windows):
   - Params: `{ session_id? }`.
   - Without prompting the user, reverts the latest Undo step of the currently open photo if and only if that step was written during the active takeover session (matching `session_id` when given). User steps, steps from an ended takeover, and steps on other photos are never undone. When `undone` is `true`, renews the seen-masks record in the same way as `apply_edits` (section 3.3) so layers reverted by the agent remain editable without re-reading while layers changed by the user in between remain protected.
   - Returns `{ ok: true, undone: bool }`.
7. **`release`** / **`stop`**:
   - Ends `window_takeover`, unlocks editing controls, preserves baseline snapshot + Undo history entries, and returns `{ released: true, session_id }`.

## 5. `#784` Natural-Language Darkroom Protocol & Guardrails

1. **UI-Unit Diff Payload (`mode: "diff"`, `units: "ui"`)**:
   - Models express edits in the desktop inspector's UI units (`exposure` in `EV`, `contrast`/`highlights`/`shadows`/`saturation`/`vibrance` in `-100..+100`, WB temperature in `Kelvin`, etc.) rather than internal normalized storage multipliers.
2. **4-Fold Guardrails**:
   - **Finite & Schema Clamping**: `NaN` / `±Infinity` values are scrubbed/rejected before entering `lutools`; finite values outside `ui.min..ui.max` are clamped to spec bounds and reported in `clamped_fields`.
   - **Large-Jump Confirmation**: `|Δexposure_ev| > 2.0` OR `|Δshadows| > 55.0` returns `-32013` (`jump_confirmation_required`) until the user explicitly confirms (`confirm_large_jump: true`).
   - **Zero-Write Preview**: `render_preview` exploration passes `adjustments_override` without writing persistent state or history.
   - **Single-Step Atomic Undo**: multi-slider + `Mask Stack v1` changes from one turn revert completely in a single `Cmd+Z` / `Ctrl+Z`, backed by the pre-session `"Before agent edit"` baseline snapshot.
3. **Proposals of the built-in assistant (macOS, Windows)**:
   - A proposal knows its photo. When another photo is opened, the card, the preview and a running plan are gone; a plan that was stopped, or whose photo is no longer open, returns no proposal, and a proposal cannot be applied to another photo.
   - Its mask part is merged into the masks held now, by Rule 9 with the masks from the start of the plan. If it is left out, the card says so before and after applying, and the other changes are applied.
   - Closing the assistant sidebar turns the preview off; the card comes back when the sidebar is opened again.
4. **Bounded Self-Inspection Auto-Convergence (`max_convergence_steps = 1`)**:
   - Standard turn sequence: `Diagnose -> Plan -> Apply (UI-unit diff) -> Scope Check`.
   - If and only if `get_scopes` reports `highlight_clip_pct > 1.5`, `oversat_pct > 2.0`, or `skin_anchor.detected && !skin_anchor.in_target_window`, the assistant may perform **at most 1** corrective adjustment step before yielding control back to the user.
