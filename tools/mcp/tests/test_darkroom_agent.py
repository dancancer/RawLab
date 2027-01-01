"""Tests for #784 Darkroom Agent orchestrator, VLM adapters, 4-fold guardrails, and offline replay fixture."""

from __future__ import annotations

from fnmatch import filter as matching
from http.server import BaseHTTPRequestHandler, HTTPServer
import io
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

from mcp import Client, StdioServerParameters

SRC = Path(__file__).resolve().parents[1] / "src"
sys.path.insert(0, str(SRC))

import test_adapter  # noqa: E402
import test_ipc_takeover  # noqa: E402
from rawlab_mcp.adapter import load_takeover_agent_spec_v25  # noqa: E402
from rawlab_mcp.darkroom_agent import (  # noqa: E402
    DarkroomAgentOrchestrator,
    HttpVlmClient,
    RegionAnchor,
    VlmProviderConfig,
    load_agent_spec_v25,
    needs_auto_convergence,
    pack_darkroom_telemetry,
    redact_secrets,
    sanitize_and_clamp_changes,
)
from rawlab_mcp.darkroom_skill import (  # noqa: E402
    SKILL_PROFILES,
    build_darkroom_system_prompt,
    enrich_telemetry_with_skill,
    infer_effective_skill_profile,
    is_reasoning_openai_model,
    is_text_only_image_rejection,
    load_custom_skill_markdown,
    normalize_openai_chat_url,
    strip_thinking_blocks,
    strip_yaml_frontmatter,
)
from rawlab_mcp.errors import AdapterError  # noqa: E402
from rawlab_mcp.ipc_client import IpcClientError  # noqa: E402
from rawlab_mcp.server import SavePresetArguments, TakeoverApplyEditsArguments  # noqa: E402

ROOT = Path(__file__).resolve().parents[3]
ADJUSTMENT_FIELDS_SPEC_PATH = ROOT / "Shared/specs/adjustment-fields-v1.json"
REPLAY_FIXTURE_PATH = ROOT / "Shared/fixtures/agent-darkroom-replay-v1.json"
SERVER_MODULE = "mcp_test_server_runner" if os.name == "nt" else "rawlab_mcp"
TEST_PYTHONPATH = os.pathsep.join((str(SRC), str(Path(__file__).parent)))


class _ReplayVlmClient:
    def __init__(self, turns: list[dict]):
        self._turns = list(turns)
        self._idx = 0
        self.observed_telemetry: list[dict] = []

    def next_turn(self, telemetry: dict, step_index: int, *, convergence_requested: bool) -> dict:
        self.observed_telemetry.append(telemetry)
        if self._idx >= len(self._turns):
            return {"action": "done"}
        turn = dict(self._turns[self._idx])
        self._idx += 1
        return turn


class _ReplayMockBackend:
    def __init__(self, case: dict):
        self.photo = case["photo"]
        self.ui_state = dict(self.photo.get("initial_ui_state") or {})
        self.scopes = dict(self.photo.get("initial_scopes") or {})
        self.session_id = case["session_id"]
        self.baseline_snapshot_count = 0
        self.baseline_snapshot_id: str | None = None
        self.notify_delta = 0
        self.undo_transactions: list[dict] = []
        self.mask_stack = None
        self.post_scopes_queue = [
            t["post_scopes"]
            for t in case["mock_vlm_turns"]
            if t.get("action") == "apply_edits" and "post_scopes" in t
        ]
        self.revoke_on_apply = False

    def capabilities(self) -> dict:
        return {"protocol_version": 1, "recipe_schema_version": 25}

    def get_state(self) -> dict:
        return {
            "photo_path": self.photo["photo_path"],
            "is_raw": self.photo.get("is_raw", True),
            "rendition": self.photo.get("rendition", "sdr"),
            "state_ui": dict(self.ui_state),
        }

    def render_preview(self, *, target_photo_path=None, max_edge_px=None, format=None, adjustments_override=None) -> dict:
        return {"preview_path": "/tmp/replay-preview.png", "width": 800, "height": 600, "zero_write": True}

    def apply_edits(
        self,
        *,
        session_id=None,
        target_photo_path=None,
        mode="diff",
        units="ui",
        changes,
        mask_stack=None,
        confirm_large_jump=False,
        provenance=None,
        undo_group_label=None,
    ) -> dict:
        if self.revoke_on_apply:
            raise IpcClientError("User clicked Stop", "user_revoked", rpc_code=-32010, data={"reason": "user_revoked"})
        if self.baseline_snapshot_count == 0:
            self.baseline_snapshot_count = 1
            self.baseline_snapshot_id = f"baseline-{session_id or self.session_id}"
        self.notify_delta += 1
        for fid, val in changes.items():
            if mode == "diff":
                cur = float(self.ui_state.get(fid) or 0.0)
                self.ui_state[fid] = round(cur + float(val), 6)
            else:
                self.ui_state[fid] = val
        if mask_stack is not None:
            self.mask_stack = mask_stack
        self.undo_transactions.append({"changes": changes, "mask_stack": mask_stack})
        if self.post_scopes_queue:
            self.scopes = dict(self.post_scopes_queue.pop(0))
        return {
            "applied": True,
            "baseline_snapshot_id": self.baseline_snapshot_id,
            "undo_transaction_id": f"undo-{len(self.undo_transactions)}",
            "clamped_fields": [],
            "provenance": provenance,
        }

    def get_scopes(self, *, target_photo_path=None, roi_normalized=None, include_histogram=True, include_skin_anchor=True) -> dict:
        return dict(self.scopes)


class DarkroomAgentTests(unittest.IsolatedAsyncioTestCase):
    def test_offline_replay_fixture_v1_zero_outbound_network(self) -> None:
        fixture = json.loads(REPLAY_FIXTURE_PATH.read_text(encoding="utf-8"))

        def forbid_network(*args, **kwargs):
            raise AssertionError("Outbound network call is forbidden during offline replay")

        with patch("urllib.request.urlopen", side_effect=forbid_network):
            for case in fixture["replay_cases"]:
                with self.subTest(case=case["id"]):
                    turns = case["mock_vlm_turns"]
                    if case["id"] == "mask_stack_v1_and_large_jump_guardrail":
                        backend_reject = _ReplayMockBackend(case)
                        orch_reject = DarkroomAgentOrchestrator(
                            vlm_client=_ReplayVlmClient([turns[0]]),
                            backend=backend_reject,
                        )
                        res_reject = orch_reject.run(intent=case["description"], session_id=case["session_id"])
                        self.assertFalse(res_reject.ok)
                        self.assertEqual(res_reject.error_code, turns[0]["expect_error"]["reason"])
                        self.assertEqual(backend_reject.baseline_snapshot_count, 0)
                        self.assertEqual(backend_reject.notify_delta, 0)

                        backend = _ReplayMockBackend(case)
                        orch = DarkroomAgentOrchestrator(
                            vlm_client=_ReplayVlmClient([turns[1]]),
                            backend=backend,
                        )
                        res = orch.run(intent=case["description"], session_id=case["session_id"])
                    else:
                        backend = _ReplayMockBackend(case)
                        orch = DarkroomAgentOrchestrator(
                            vlm_client=_ReplayVlmClient(turns),
                            backend=backend,
                        )
                        res = orch.run(intent=case["description"], session_id=case["session_id"])

                    self.assertTrue(res.ok, f"{case['id']} failed: {res.error_code}: {res.error_message}")
                    exp = case["expected"]
                    self.assertEqual(backend.baseline_snapshot_count, exp["baseline_snapshot_count"])
                    self.assertEqual(res.baseline_snapshot_count, exp["baseline_snapshot_count"])
                    if "convergence_steps_executed" in exp:
                        self.assertEqual(res.convergence_steps_executed, exp["convergence_steps_executed"])
                    self.assertLessEqual(res.convergence_steps_executed, 1)
                    if "undo_steps_to_initial" in exp:
                        self.assertEqual(res.undo_steps_to_initial, exp["undo_steps_to_initial"])
                    if exp.get("undo_reverts_mask_stack_v1"):
                        self.assertTrue(res.undo_reverts_mask_stack_v1)
                        self.assertIsNotNone(res.final_mask_stack)
                    if "final_source_kind" in exp:
                        self.assertEqual(res.final_source_kind, exp["final_source_kind"])
                    for fid, exp_val in exp["final_ui_state"].items():
                        self.assertAlmostEqual(res.final_ui_state[fid], exp_val, places=6)
                    if "clamped_or_scrubbed_fields" in exp:
                        self.assertEqual(
                            sorted(set(res.clamped_or_scrubbed_fields)),
                            sorted(exp["clamped_or_scrubbed_fields"]),
                        )
                    if "zero_write_preview_notify_delta" in exp:
                        self.assertEqual(res.zero_write_previews_executed, 1)
                        self.assertEqual(backend.notify_delta, 1)

    def test_max_one_convergence_enforced_even_if_scopes_stay_out_of_bounds(self) -> None:
        case = {
            "session_id": "conv-bound",
            "photo": {
                "photo_path": "/Fixtures/Overblown.ARW",
                "is_raw": True,
                "rendition": "sdr",
                "initial_ui_state": {"light.exposure": 0.0, "light.highlights": 0.0},
                "initial_scopes": {"highlight_clip_pct": 0.5, "oversat_pct": 0.2, "skin_anchor": {"detected": False}},
            },
            "mock_vlm_turns": [
                {
                    "action": "apply_edits",
                    "mode": "diff",
                    "units": "ui",
                    "changes": {"light.exposure": 1.0},
                    "post_scopes": {"highlight_clip_pct": 3.5, "oversat_pct": 0.4, "skin_anchor": {"detected": False}},
                },
                {
                    "action": "apply_edits",
                    "is_convergence_step": True,
                    "mode": "diff",
                    "units": "ui",
                    "changes": {"light.highlights": -25.0},
                    "post_scopes": {"highlight_clip_pct": 2.1, "oversat_pct": 0.4, "skin_anchor": {"detected": False}},
                },
                {
                    "action": "apply_edits",
                    "is_convergence_step": True,
                    "mode": "diff",
                    "units": "ui",
                    "changes": {"light.highlights": -25.0},
                },
            ],
        }
        backend = _ReplayMockBackend(case)
        vlm = _ReplayVlmClient(case["mock_vlm_turns"])
        res = DarkroomAgentOrchestrator(vlm_client=vlm, backend=backend).run(intent="Brighten", session_id="conv-bound")
        self.assertTrue(res.ok)
        self.assertEqual(res.plan_steps_executed, 1)
        self.assertEqual(res.convergence_steps_executed, 1)
        self.assertAlmostEqual(res.final_ui_state["light.highlights"], -25.0, places=6)

    def test_image_masks_stay_described_without_data_and_refusals_are_reported(self) -> None:
        def masks(*ids: str) -> dict:
            return {"layers": [{"id": layer, "components": [{"id": "c", "kind": "raster", "raster": {
                "width": 8, "height": 4, "encoding": "zlib-r8", "data": "MASKDATA" * 4000}}]} for layer in ids]}

        case = {
            "session_id": "masks",
            "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {"light.exposure": 0.0, "local.masks": masks("subject")},
                      "initial_scopes": {}},
            "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 9.0}}],
        }

        class MaskBackend(_ReplayMockBackend):
            def __init__(self, reply: dict):
                super().__init__(case)
                self.reply = reply

            def apply_edits(self, **arguments) -> dict:
                return {**super().apply_edits(**arguments), **self.reply}

        turns = [{"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 0.1},
                  "mask_stack": masks("subject", "sky")["layers"]}]
        client = _ReplayVlmClient(turns)
        applied = DarkroomAgentOrchestrator(vlm_client=client, backend=MaskBackend({"state_ui": {"local.masks": masks("subject", "sky")}})).run(
            intent="Darken the sky", session_id="masks")
        self.assertTrue(applied.ok, applied.error_message)
        self.assertNotIn("MASKDATA", json.dumps([client.observed_telemetry, applied.as_dict()]))
        listed = [[layer["id"] for layer in seen["current_ui_state"]["local.masks"]["layers"]] for seen in client.observed_telemetry]
        self.assertEqual(listed, [["subject"], ["subject", "sky"]], "the next turn starts from the masks the window holds")
        self.assertEqual(client.observed_telemetry[0]["current_ui_state"]["local.masks"]["layers"][0]["components"][0]["raster"],
                         {"width": 8, "height": 4, "encoding": "zlib-r8"})
        self.assertEqual(len(applied.as_dict()["final_mask_stack"]), 2)

        refused = DarkroomAgentOrchestrator(
            vlm_client=_ReplayVlmClient(turns),
            backend=MaskBackend({"clamped_fields": ["local.masks"], "state_ui": {"local.masks": masks("subject")}}),
        ).run(intent="Darken the sky", session_id="masks").as_dict()
        self.assertEqual(refused["clamped_or_scrubbed_fields"], ["local.masks"])
        self.assertEqual(refused["turns"][0]["clamped_fields"], ["local.masks"])
        self.assertIsNone(refused["final_mask_stack"])

    def test_an_image_mask_the_user_adds_during_a_session_is_kept(self) -> None:
        subject = {"id": "subject", "components": [{"id": "c", "kind": "raster", "raster": {
            "width": 8, "height": 4, "encoding": "zlib-r8"}}], "adjustments": {}}
        sky = {"id": "sky", "components": [{"id": "sky-c1", "kind": "linear_gradient"}], "adjustments": {}}
        case = {
            "session_id": "added",
            "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {"light.exposure": 0.0}, "initial_scopes": {}},
            "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 9.0}}],
        }

        class Window(_ReplayMockBackend):
            """A window whose user selects the subject while the model plans its first turn."""

            layers = [subject]

            def apply_edits(self, **arguments) -> dict:
                self.layers = self.layers if arguments.get("mask_stack") is None else arguments["mask_stack"]
                return {**super().apply_edits(**arguments), "state_ui": {"local.masks": {"layers": self.layers}}}

        class AddSky(_ReplayVlmClient):
            """Adds a sky layer to the masks it was shown, on the second turn."""

            def next_turn(self, telemetry, step_index, **arguments):
                turn = super().next_turn(telemetry, step_index, **arguments)
                listed = (telemetry["current_ui_state"].get("local.masks") or {}).get("layers", [])
                return {**turn, "mask_stack": [*listed, sky]} if step_index > 1 else turn

        window = Window(case)
        client = AddSky([{"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 0.1}}] * 2)
        result = DarkroomAgentOrchestrator(vlm_client=client, backend=window).run(intent="Darken the sky", session_id="added")
        self.assertTrue(result.ok, result.error_message)
        self.assertEqual([seen["current_ui_state"].get("local.masks") for seen in client.observed_telemetry], [None, {"layers": [subject]}])
        self.assertEqual(window.layers, [subject, sky], "the next turn must build on the image mask the user added")
        self.assertEqual(result.final_ui_state["local.masks"], {"layers": [subject, sky]})

    def test_sessions_without_image_masks_ignore_what_the_window_reports(self) -> None:
        shape = [{"id": "a", "components": [], "adjustments": {}}]
        case = {
            "session_id": "plain",
            "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {"light.exposure": 0.0}, "initial_scopes": {}},
            "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 9.0}}],
        }

        class Window(_ReplayMockBackend):
            reply: dict = {}

            def apply_edits(self, **arguments) -> dict:
                return {**super().apply_edits(**arguments), **self.reply}

        for reply in ({}, {"state_ui": {"light.exposure": 0.1}}, {"state_ui": {"local.masks": None}, "clamped_fields": ["local.masks", "nope"]}):
            for mask_stack in (None, shape):
                with self.subTest(reply=reply, mask_stack=mask_stack):
                    window = Window(case)
                    window.reply = reply
                    turn = {"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 0.1}, "mask_stack": mask_stack}
                    client = _ReplayVlmClient([turn])
                    result = DarkroomAgentOrchestrator(vlm_client=client, backend=window).run(intent="Brighten", session_id="plain").as_dict()
                    self.assertEqual(result["final_ui_state"], {"light.exposure": 0.1})
                    self.assertEqual([seen["current_ui_state"] for seen in client.observed_telemetry], [{"light.exposure": 0.0}, {"light.exposure": 0.1}])
                    self.assertEqual(result["clamped_or_scrubbed_fields"], [])
                    self.assertEqual(result["final_mask_stack"], mask_stack)

    def test_mask_edit_reply_passthrough_and_prompt_contract(self) -> None:
        from rawlab_mcp.darkroom_skill import build_darkroom_system_prompt
        from rawlab_mcp.server import TakeoverApplyEditsArguments

        schema = TakeoverApplyEditsArguments.model_json_schema()
        mask_desc = schema["properties"]["mask_stack"]["description"]
        self.assertIn("differential", mask_desc.lower())
        self.assertIn('"remove":true', mask_desc)
        self.assertNotIn("send them back as listed", mask_desc.lower())

        prompt = build_darkroom_system_prompt(requested_profile="landscape_depth")
        self.assertIn("LOCAL MASKS RULE", prompt)
        self.assertIn('"remove":true', prompt.replace("'", '"'))

        case = {
            "session_id": "mask-edit-meta",
            "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {"light.exposure": 0.0}, "initial_scopes": {}},
            "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 0.0}}],
        }
        mask_edit_reply = {"status": "refused", "reason": "unknown_kind", "detail": "Unknown mask kind", "added": 0, "changed": 0, "removed": 0}

        class MaskEditWindow(_ReplayMockBackend):
            def apply_edits(self, **arguments) -> dict:
                return {
                    **super().apply_edits(**arguments),
                    "clamped_fields": ["local.masks"],
                    "mask_edit": mask_edit_reply,
                    "state_ui": {"light.exposure": 0.1},
                }

        turn = {"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 0.1}, "mask_stack": [{"id": "x", "kind": "bogus"}]}
        res = DarkroomAgentOrchestrator(vlm_client=_ReplayVlmClient([turn]), backend=MaskEditWindow(case)).run(intent="Test", session_id="mask-edit-meta").as_dict()
        self.assertIn("local.masks", res["clamped_or_scrubbed_fields"])
        self.assertIsNone(res["final_mask_stack"])
        self.assertEqual(res["turns"][-1]["mask_edit"], mask_edit_reply)

    def test_masks_the_user_changed_meanwhile_are_read_again(self) -> None:
        case = {
            "session_id": "read-again",
            "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {"local.masks": {"layers": [{"id": "face", "amount": 100.0}]}}, "initial_scopes": {}},
            "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 9.0}}] * 2,
        }
        held = {"local.masks": {"layers": [{"id": "face", "amount": 60.0}]}}
        refusal = {"status": "refused", "reason": "changed_since_read", "detail": "call get_state", "added": 0, "changed": 0, "removed": 0}
        applied = {"status": "applied", "reason": "ok", "detail": "", "added": 0, "changed": 1, "removed": 0}

        class Window(_ReplayMockBackend):
            """The user moves the face mask between the read and the first edit."""

            reads = 0

            def get_state(self) -> dict:
                self.reads += 1
                state = super().get_state()
                return state if self.reads == 1 else {**state, "state_ui": held}

            def apply_edits(self, **arguments) -> dict:
                accepted = self.reads > 1
                return {**super().apply_edits(**arguments), "clamped_fields": [] if accepted else ["local.masks"],
                        "mask_edit": applied if accepted else refusal, "state_ui": held}

        turn = {"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {}, "mask_stack": [{"id": "face", "amount": 40}]}
        window = Window(case)
        result = DarkroomAgentOrchestrator(vlm_client=_ReplayVlmClient([turn, turn]), backend=window).run(intent="Face", session_id="read-again").as_dict()
        self.assertTrue(result["ok"], result["error_message"])
        self.assertEqual([step["mask_edit"]["reason"] for step in result["turns"]], ["changed_since_read", "ok"])
        self.assertEqual(window.reads, 2)
        self.assertIn("local.masks", result["clamped_or_scrubbed_fields"])
        self.assertEqual(result["final_ui_state"], held)

    def test_quarter_turns_go_round(self) -> None:
        for mode, current, value, sent, after in (
            ("diff", 3, 1, -3, 0), ("diff", 0, -1, 3, 3), ("diff", 1, 2, 2, 3), ("diff", 2, 4, 0, 2), ("absolute", 1, 4, 0, 0), ("absolute", 1, -1, 3, 3),
        ):
            with self.subTest(mode=mode, current=current, value=value):
                sanitized, next_ui, clamped = sanitize_and_clamp_changes(
                    changes={"geometry.quarter_turns": value}, mode=mode, current_ui_state={"geometry.quarter_turns": current})
                self.assertEqual((sanitized["geometry.quarter_turns"], next_ui["geometry.quarter_turns"], clamped), (sent, after, []))

    def test_a_model_that_follows_the_prompt_is_not_refused(self) -> None:
        prompt = build_darkroom_system_prompt(requested_profile="landscape_depth")

        def spelled_out(name: str) -> list[str]:
            braces = re.search(r"\{([^{}]*)\}", name)
            if braces is None:
                return [name]
            return [full for part in braces[1].split(",") for full in spelled_out(name[:braces.start()] + part + name[braces.end():])]

        parameters = load_takeover_agent_spec_v25()["parameters"]
        offered = prompt.split("field families in changes: ", 1)[1].split(".\n", 1)[0].split(", ")
        for name in [full for family in offered for full in spelled_out(family)]:
            with self.subTest(field=name):
                self.assertTrue(matching(parameters, name), "the session refuses this field in changes")

        examples = re.findall(r"(?:change|add|remove): (\[\{.*?\}\])(?=[;.])", prompt)
        self.assertEqual(len(examples), 3)
        case = {"session_id": "prompt", "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {"light.exposure": 0.0}, "initial_scopes": {}},
                "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 0.0}}]}
        for example in examples:
            with self.subTest(example=example):
                masks = json.loads(example.replace("'", '"'))
                backend = _ReplayMockBackend(case)
                turn = {"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 0.1}, "mask_stack": masks}
                result = DarkroomAgentOrchestrator(vlm_client=_ReplayVlmClient([turn]), backend=backend).run(intent="Sky", session_id="prompt")
                self.assertTrue(result.ok, result.error_message)
                self.assertEqual(backend.mask_stack, masks)

    def test_result_reports_the_first_real_snapshot_and_the_finished_masks(self) -> None:
        layers = [{"id": "a", "components": [{"id": "a-c1", "kind": "radial_gradient"}], "adjustments": {}},
                  {"id": "b", "components": [{"id": "b-c1", "kind": "brush"}], "adjustments": {}}]
        case = {
            "session_id": "snap",
            "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {"light.exposure": 0.0, "local.masks": {"layers": layers}},
                      "initial_scopes": {}},
            "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 9.0}}] * 2,
        }

        class Window(_ReplayMockBackend):
            """A window that changes nothing on the first edit and one layer on the second."""

            def __init__(self, held):
                super().__init__(case)
                self.held, self.edits = held, 0

            def apply_edits(self, **arguments) -> dict:
                self.edits += 1
                changed = int(self.edits > 1)
                return {
                    **super().apply_edits(**arguments), "baseline_snapshot_id": "real" if changed else None,
                    "mask_edit": {"status": "applied", "reason": "ok", "detail": "", "added": 0, "changed": changed, "removed": 0},
                    "state_ui": {"light.exposure": 0.0, "local.masks": self.held},
                }

        turn = {"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {}, "mask_stack": [{"id": "a", "adjustments": {"light.exposure": 0.2}}]}
        for held in ({"layers": layers}, layers):  # Mac and Windows wrap the list, Linux does not.
            for turns, snapshot in ((1, None), (2, "real")):
                with self.subTest(held=type(held), turns=turns):
                    result = DarkroomAgentOrchestrator(vlm_client=_ReplayVlmClient([turn] * turns), backend=Window(held)).run(
                        intent="Lift the subject", session_id="snap").as_dict()
                    self.assertEqual(result["baseline_snapshot_id"], snapshot)
                    self.assertEqual([result["baseline_snapshot_count"], result["undo_steps_to_initial"]], [turns - 1, turns - 1])
                    self.assertEqual(result["undo_reverts_mask_stack_v1"], snapshot is not None)
                    self.assertEqual(result["final_mask_stack"], layers)

    def test_guardrails_telemetry_anchors_cancellation_and_user_revoked(self) -> None:
        anchors = [RegionAnchor(0.1 * i, 0.2 * i, f"a{i}") for i in range(1, 5)]
        packed = pack_darkroom_telemetry(intent="Balance skin", photo_path="/tmp/a.ARW", region_anchors=anchors)
        self.assertEqual(len(packed["region_anchors"]), 4)
        with self.assertRaises(AdapterError):
            pack_darkroom_telemetry(
                intent="Too many",
                photo_path="/tmp/a.ARW",
                region_anchors=[*anchors, RegionAnchor(0.5, 0.5, "extra")],
            )
        with self.assertRaises(AdapterError):
            RegionAnchor(float("nan"), 0.5).as_dict()

        sanitized, next_ui, clamped = sanitize_and_clamp_changes(
            changes={"light.exposure": float("inf"), "light.contrast": 999.0, "light.shadows": -500.0},
            mode="diff",
            current_ui_state={"light.exposure": 1.0, "light.contrast": 20.0, "light.shadows": -10.0},
        )
        self.assertNotIn("light.exposure", sanitized)
        self.assertEqual(next_ui["light.exposure"], 1.0)
        self.assertEqual(next_ui["light.contrast"], 100.0)
        self.assertEqual(next_ui["light.shadows"], -100.0)
        self.assertEqual(sorted(clamped), ["light.contrast", "light.exposure", "light.shadows"])

        case = {
            "session_id": "jump-decline",
            "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {"light.exposure": 0.0}},
            "mock_vlm_turns": [{"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 2.5}}],
        }
        backend = _ReplayMockBackend(case)
        declined = DarkroomAgentOrchestrator(
            vlm_client=_ReplayVlmClient(case["mock_vlm_turns"]),
            backend=backend,
            confirm_callback=lambda ev, sh, ch: False,
        ).run(intent="Big lift", session_id="jump-decline")
        self.assertFalse(declined.ok)
        self.assertEqual(declined.error_code, "user_declined_jump")
        self.assertEqual(backend.baseline_snapshot_count, 0)

        backend.revoke_on_apply = True
        revoked = DarkroomAgentOrchestrator(
            vlm_client=_ReplayVlmClient([{"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 0.5}}]),
            backend=backend,
        ).run(intent="Lift", session_id="rev-1")
        self.assertFalse(revoked.ok)
        self.assertEqual(revoked.error_code, "user_revoked")

        cancelled = DarkroomAgentOrchestrator(
            vlm_client=_ReplayVlmClient([{"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 0.5}}]),
            backend=backend,
            cancel_check=lambda: True,
        ).run(intent="Lift", session_id="cancel-1")
        self.assertFalse(cancelled.ok)
        self.assertEqual(cancelled.error_code, "user_revoked")

        self.assertFalse(needs_auto_convergence({"highlight_clip_pct": 1.5, "oversat_pct": 2.0, "skin_anchor": {"detected": True, "in_target_window": True}})[0])
        self.assertTrue(needs_auto_convergence({"highlight_clip_pct": 1.6})[0])
        self.assertTrue(needs_auto_convergence({"oversat_pct": 2.1})[0])
        self.assertTrue(needs_auto_convergence({"skin_anchor": {"detected": True, "in_target_window": False}})[0])

    def test_vlm_provider_offline_consent_and_secret_redaction(self) -> None:
        for provider in ("openai_compatible", "anthropic", "gemini"):
            cfg = VlmProviderConfig(
                provider=provider,
                endpoint="https://api.example.com/v1",
                model="test-model",
                api_key="sk-supersecretkey123456",
                offline_only=True,
                upload_consent_granted=True,
            )
            with self.assertRaises(AdapterError) as ctx:
                cfg.validate()
            self.assertEqual(ctx.exception.code, "permission_denied")

            cfg_no_consent = VlmProviderConfig(
                provider=provider,
                endpoint="https://api.example.com/v1",
                model="test-model",
                api_key="sk-supersecretkey123456",
                offline_only=False,
                upload_consent_granted=False,
            )
            with self.assertRaises(AdapterError) as ctx2:
                cfg_no_consent.validate()
            self.assertEqual(ctx2.exception.code, "permission_denied")

        with self.assertRaises(AdapterError) as bad_local:
            VlmProviderConfig(
                provider="local_vlm",
                endpoint="https://remote.example.com/v1/chat/completions",
                offline_only=True,
            ).validate()
        self.assertEqual(bad_local.exception.code, "permission_denied")

        redacted = redact_secrets(
            "Authorization: Bearer tok_secret_999 failed with sk-abc123456789 and AIzaSyDummyKey123456",
            extra_secrets=("my-custom-key",),
        )
        self.assertNotIn("tok_secret_999", redacted)
        self.assertNotIn("sk-abc123456789", redacted)
        self.assertNotIn("AIzaSyDummyKey123456", redacted)
        self.assertEqual(redact_secrets("key=my-custom-key", extra_secrets=("my-custom-key",)), "key=[REDACTED]")

        def fake_urlopen(req, timeout=60):
            url = req.full_url
            if "anthropic" in url:
                payload = {"content": [{"type": "text", "text": '{"action":"done"}'}]}
            elif "generativelanguage" in url:
                payload = {"candidates": [{"content": {"parts": [{"text": '{"action":"done"}'}]}}]}
            else:
                payload = {"choices": [{"message": {"content": '{"action":"done"}'}}]}
            resp = io.BytesIO(json.dumps(payload).encode("utf-8"))
            resp.__enter__ = lambda s=resp: s
            resp.__exit__ = lambda *a: None
            return resp

        telemetry = pack_darkroom_telemetry(intent="test", photo_path="/tmp/a.ARW", preview_image_base64="AAAA")
        with patch("urllib.request.urlopen", side_effect=fake_urlopen):
            for provider, endpoint in (
                ("openai_compatible", "https://api.openai.com/v1/chat/completions"),
                ("anthropic", "https://api.anthropic.com/v1/messages"),
                ("gemini", "https://generativelanguage.googleapis.com/v1beta/models/{model}:generateContent"),
            ):
                client = HttpVlmClient(VlmProviderConfig(
                    provider=provider,
                    endpoint=endpoint,
                    model="vision-1",
                    api_key="sk-secret-value-1234",
                    offline_only=False,
                    upload_consent_granted=True,
                ))
                turn = client.next_turn(telemetry, 1, convergence_requested=False)
                self.assertEqual(turn["action"], "done")

    @unittest.skipUnless(os.name == "posix", "UDS + localhost VLM end-to-end test runs on POSIX")
    async def test_mcp_darkroom_assist_end_to_end_with_local_vlm_and_uds(self) -> None:
        fixture = test_adapter.AdapterTests()
        fixture.setUp()
        self.addCleanup(fixture.temporary.cleanup)

        short_tmp = tempfile.TemporaryDirectory(prefix="rl-drk-", dir="/tmp")
        self.addCleanup(short_tmp.cleanup)
        ipc_dir = Path(short_tmp.name) / "ipc"
        ipc_dir.mkdir(mode=0o700)
        os.chmod(ipc_dir, 0o700)

        win = test_ipc_takeover._MockUdsWindowServer(ipc_dir, "win-drk", active_photo=str(fixture.input_path))
        win.start(write_discovery=True, write_active=True)
        self.addCleanup(win.close)

        vlm_turns = [
            {"action": "render_preview", "adjustments_override": {"units": "ui", "changes": {"light.exposure": 0.6}}},
            {"action": "apply_edits", "mode": "diff", "units": "ui", "changes": {"light.exposure": 0.6, "light.shadows": 24.0}},
        ]
        turn_idx = {"i": 0}

        class _LocalVlmHandler(BaseHTTPRequestHandler):
            def do_POST(self) -> None:
                length = int(self.headers.get("Content-Length", "0"))
                _ = self.rfile.read(length)
                i = turn_idx["i"]
                turn_idx["i"] += 1
                action = vlm_turns[i] if i < len(vlm_turns) else {"action": "done"}
                body = json.dumps({"choices": [{"message": {"content": json.dumps(action)}}]}).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, format: str, *args) -> None:
                return

        httpd = HTTPServer(("127.0.0.1", 0), _LocalVlmHandler)
        port = httpd.server_address[1]
        http_thread = threading.Thread(target=httpd.serve_forever, daemon=True)
        http_thread.start()
        self.addCleanup(lambda: (httpd.shutdown(), httpd.server_close(), http_thread.join(timeout=2)))

        params = StdioServerParameters(
            command=sys.executable,
            args=[
                "-m", SERVER_MODULE,
                "--cli", str(fixture.cli),
                "--read-root", str(fixture.read_root),
                "--write-root", str(fixture.write_root),
                "--enable-takeover",
                "--ipc-dir", str(ipc_dir),
            ],
            env={
                **os.environ,
                "PYTHONPATH": TEST_PYTHONPATH,
                "RAWLAB_MCP_TEST_CLI_SCRIPT": str(fixture.cli),
                "FAKE_ARGV_LOG": str(fixture.argv_log),
                "FAKE_RECIPE_LOG": str(fixture.recipe_log),
            },
        )
        async with Client(params) as client:
            res = await client.call_tool("darkroom_assist", {
                "intent": "Lift shadows gently and brighten portrait",
                "session_id": "mcp-drk-1",
                "provider": "local_vlm",
                "endpoint": f"http://127.0.0.1:{port}/v1/chat/completions",
                "offline_only": True,
            })
            self.assertFalse(res.is_error, str(res))
            payload = res.structured_content["result"]
            self.assertTrue(payload["ok"])
            self.assertEqual(payload["baseline_snapshot_count"], 1)
            self.assertEqual(payload["zero_write_previews_executed"], 1)
            self.assertEqual(payload["undo_steps_to_initial"], 1)
            self.assertAlmostEqual(payload["final_ui_state"]["light.exposure"], 0.6, places=6)

    async def test_darkroom_skill_profiles_prompts_and_custom_markdown(self) -> None:
        self.assertEqual(len(SKILL_PROFILES), 7)
        self.assertEqual(infer_effective_skill_profile("auto", "黑白禅意风光"), "monochrome_zen")
        self.assertEqual(infer_effective_skill_profile("auto", "Night neon street"), "night_cinema")
        self.assertEqual(infer_effective_skill_profile("auto", "日系青空通透"), "japanese_airy")
        self.assertEqual(infer_effective_skill_profile("auto", "Vintage Portra grain"), "analog_film")
        self.assertEqual(infer_effective_skill_profile("auto", "Soft portrait cheek skin"), "portrait_skin")
        self.assertEqual(infer_effective_skill_profile("auto", "雪山日落"), "landscape_depth")
        self.assertEqual(
            infer_effective_skill_profile("auto", "adjust gently", [RegionAnchor(0.5, 0.5, "face")]),
            "portrait_skin",
        )
        self.assertEqual(infer_effective_skill_profile("night_cinema", "portrait"), "night_cinema")

        frontmatter_md = "---\nname: my-skill\ndescription: demo\n---\n\n# Keep Highlights Soft\nUse bloom 8."
        self.assertEqual(strip_yaml_frontmatter(frontmatter_md), "# Keep Highlights Soft\nUse bloom 8.")
        prompt = build_darkroom_system_prompt(
            requested_profile="portrait_skin",
            custom_skill_markdown=frontmatter_md,
            convergence_requested=True,
        )
        self.assertIn("CORE B->S->H DARKROOM RULES", prompt)
        self.assertIn("SCENE PROFILE [portrait_skin]", prompt)
        self.assertIn("NEVER subtract yellow from selective_color blacks", prompt)
        self.assertIn("# Keep Highlights Soft", prompt)
        self.assertNotIn("description: demo", prompt)
        self.assertIn("CONVERGENCE PASS", prompt)

        telemetry = {"scopes": {"highlight_clip_pct": 2.4, "oversat_pct": 1.8, "mids_pct": 80.0, "cast_hint": "cool", "skin_anchor": {"in_window": False}}}
        enriched = enrich_telemetry_with_skill(telemetry, requested_profile="auto", intent="日系青空")
        self.assertEqual(enriched["skill_profile"], "japanese_airy")
        self.assertTrue(len(enriched["scope_hints"]) >= 3)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            nul_file = root / "bad.md"
            nul_file.write_bytes(b"# title\x00bad")
            with self.assertRaises(ValueError):
                load_custom_skill_markdown(nul_file)
            empty_file = root / "empty.md"
            empty_file.write_text("---\nname: empty\n---\n   ", encoding="utf-8")
            with self.assertRaises(ValueError):
                load_custom_skill_markdown(empty_file)
            good_file = root / "style.md"
            good_file.write_text(frontmatter_md, encoding="utf-8")
            self.assertIn("Use bloom 8.", load_custom_skill_markdown(good_file))

            # Validate custom_skill_path read-root enforcement through CliAdapter.darkroom_assist
            from rawlab_mcp.adapter import CliAdapter
            from rawlab_mcp.config import ServerConfig

            read_root = root / "read"
            write_root = root / "write"
            read_root.mkdir()
            write_root.mkdir()
            outside = root / "outside.md"
            outside.write_text("# Outside\nrule", encoding="utf-8")
            fake_cli = root / "cli.py"
            fake_cli.write_text("#!/usr/bin/env python3\n", encoding="utf-8")
            os.chmod(fake_cli, 0o755)
            cfg = ServerConfig(cli=fake_cli, read_roots=(read_root,), write_roots=(write_root,), enable_takeover=True)
            adapter = CliAdapter(cfg)
            env_res = await adapter.darkroom_assist(
                intent="test",
                endpoint="http://127.0.0.1:11434/v1/chat/completions",
                custom_skill_path=str(outside),
            )
            self.assertFalse(env_res.ok)
            self.assertIsNotNone(env_res.error)
            self.assertEqual(env_res.error.code, "invalid_argument")
            self.assertIn("allowed read root", env_res.error.message)

    def test_deepseek_url_normalization_think_stripping_and_text_only_retry(self) -> None:
        self.assertEqual(normalize_openai_chat_url("https://api.deepseek.com"), "https://api.deepseek.com/v1/chat/completions")
        self.assertEqual(normalize_openai_chat_url("https://api.deepseek.com/"), "https://api.deepseek.com/v1/chat/completions")
        self.assertEqual(normalize_openai_chat_url("https://api.deepseek.com/v1"), "https://api.deepseek.com/v1/chat/completions")
        self.assertEqual(normalize_openai_chat_url("https://api.deepseek.com/v1/"), "https://api.deepseek.com/v1/chat/completions")
        self.assertEqual(
            normalize_openai_chat_url("https://api.deepseek.com/v1/chat/completions"),
            "https://api.deepseek.com/v1/chat/completions",
        )
        self.assertEqual(
            normalize_openai_chat_url("http://127.0.0.1:11434/v1"),
            "http://127.0.0.1:11434/v1/chat/completions",
        )
        self.assertTrue(is_reasoning_openai_model("deepseek-reasoner"))
        self.assertTrue(is_reasoning_openai_model("DeepSeek-R1-Distill"))
        self.assertFalse(is_reasoning_openai_model("deepseek-chat"))
        self.assertTrue(is_text_only_image_rejection('VLM HTTP 400: {"error":"image_url is not supported"}'))
        self.assertTrue(is_text_only_image_rejection("VLM HTTP 422: expected a string for messages[1].content"))
        self.assertFalse(is_text_only_image_rejection("VLM HTTP 401: invalid api key"))
        self.assertEqual(
            strip_thinking_blocks("<think>\nstep {not json}\n</think>\n```json\n{\"action\":\"done\"}\n```"),
            "```json\n{\"action\":\"done\"}\n```",
        )

        seen: list[tuple[str, dict]] = []

        def fake_urlopen(req, timeout=60):
            payload = json.loads(req.data.decode("utf-8"))
            seen.append((req.full_url, payload))
            if len(seen) == 1:
                raise urllib.error.HTTPError(
                    req.full_url,
                    400,
                    "Bad Request",
                    hdrs=None,
                    fp=io.BytesIO(b'{"error":{"message":"image_url is not supported"}}'),
                )
            body = {
                "choices": [{
                    "message": {
                        "content": '<think>draft {"wrong":1}</think>\n```json\n{"action":"done","changes":{"light.highlights":-20}}\n```'
                    }
                }]
            }
            resp = io.BytesIO(json.dumps(body).encode("utf-8"))
            resp.__enter__ = lambda s=resp: s
            resp.__exit__ = lambda *a: None
            return resp

        import urllib.error

        telemetry = pack_darkroom_telemetry(intent="recover sky", photo_path="/tmp/a.ARW", preview_image_base64="AAAA")
        client = HttpVlmClient(VlmProviderConfig(
            provider="openai_compatible",
            endpoint="https://api.deepseek.com/v1",
            model="deepseek-reasoner",
            api_key="sk-test-deepseek-1234",
            offline_only=False,
            upload_consent_granted=True,
        ))
        with patch("urllib.request.urlopen", side_effect=fake_urlopen):
            turn = client.next_turn(telemetry, 1, convergence_requested=False)

        self.assertEqual(turn["action"], "done")
        self.assertEqual(turn["changes"]["light.highlights"], -20)
        self.assertEqual(len(seen), 2)
        self.assertEqual(seen[0][0], "https://api.deepseek.com/v1/chat/completions")
        self.assertNotIn("temperature", seen[0][1])
        self.assertIsInstance(seen[0][1]["messages"][1]["content"], list)
        self.assertIsInstance(seen[1][1]["messages"][1]["content"], str)

    def test_diff_mode_disambiguates_absolute_kelvin_and_threshold_targets(self) -> None:
        sanitized, next_ui, clamped = sanitize_and_clamp_changes(
            changes={
                "color.white_balance.temperature_kelvin": 6350.0,
                "effects.halation.threshold": 76.0,
                "effects.bloom.threshold": 72.0,
                "detail.sharpening.masking": 72.0,
            },
            mode="diff",
            current_ui_state={
                "color.white_balance.temperature_kelvin": 6046.0,
                "effects.halation.threshold": 75.0,
                "effects.bloom.threshold": 70.0,
                "detail.sharpening.masking": 72.0,
            },
        )
        self.assertEqual(clamped, [])
        self.assertAlmostEqual(next_ui["color.white_balance.temperature_kelvin"], 6350.0, places=4)
        self.assertAlmostEqual(sanitized["color.white_balance.temperature_kelvin"], 304.0, places=4)
        self.assertAlmostEqual(next_ui["effects.halation.threshold"], 76.0, places=4)
        self.assertAlmostEqual(sanitized["effects.halation.threshold"], 1.0, places=4)
        self.assertAlmostEqual(next_ui["effects.bloom.threshold"], 72.0, places=4)
        self.assertAlmostEqual(sanitized["effects.bloom.threshold"], 2.0, places=4)
        self.assertAlmostEqual(next_ui["detail.sharpening.masking"], 72.0, places=4)
        self.assertAlmostEqual(sanitized["detail.sharpening.masking"], 0.0, places=4)

        # Signed small deltas and genuine out-of-range clamps remain intact.
        delta_san, delta_next, delta_clamped = sanitize_and_clamp_changes(
            changes={
                "color.white_balance.temperature_kelvin": 700.0,
                "effects.halation.threshold": -8.0,
                "effects.bloom.threshold": 120.0,
            },
            mode="diff",
            current_ui_state={
                "color.white_balance.temperature_kelvin": 5400.0,
                "effects.halation.threshold": 75.0,
                "effects.bloom.threshold": 70.0,
            },
        )
        self.assertAlmostEqual(delta_next["color.white_balance.temperature_kelvin"], 6100.0, places=4)
        self.assertAlmostEqual(delta_san["color.white_balance.temperature_kelvin"], 700.0, places=4)
        self.assertAlmostEqual(delta_next["effects.halation.threshold"], 67.0, places=4)
        self.assertAlmostEqual(delta_next["effects.bloom.threshold"], 100.0, places=4)
        self.assertEqual(delta_clamped, ["effects.bloom.threshold"])

    def test_large_warm_kelvin_shift_sends_target_for_window_backends_and_two_steps(self) -> None:
        from rawlab_mcp.darkroom_skill import resolve_diff_numeric_target

        # 5200 -> 9000、8800、恰好差 2000（7200）必须传目标值；+1800、+300、-300 保持差值；模拟桌面窗口用同一套规则解包后均落到正确色温。
        cases = [
            (5200.0, 9000.0, 9000.0, 9000.0),
            (5200.0, 8800.0, 8800.0, 8800.0),
            (5200.0, 7200.0, 7200.0, 7200.0),
            (5200.0, 1800.0, 1800.0, 7000.0),
            (5200.0, 300.0, 300.0, 5500.0),
            (5200.0, -300.0, -300.0, 4900.0),
            (7200.0, 5200.0, -2000.0, 5200.0),
        ]
        for cur, requested, expected_wire, expected_final in cases:
            with self.subTest(cur=cur, requested=requested):
                san, nxt, clamped = sanitize_and_clamp_changes(
                    changes={"color.white_balance.temperature_kelvin": requested},
                    mode="diff",
                    current_ui_state={"color.white_balance.temperature_kelvin": cur},
                )
                self.assertEqual(clamped, [])
                self.assertAlmostEqual(nxt["color.white_balance.temperature_kelvin"], expected_final, places=4)
                self.assertAlmostEqual(san["color.white_balance.temperature_kelvin"], expected_wire, places=4)
                window_final = resolve_diff_numeric_target(
                    "color.white_balance.temperature_kelvin", cur, san["color.white_balance.temperature_kelvin"]
                )
                self.assertAlmostEqual(window_final, expected_final, places=4)

        # 连续两步（先 5200 -> 9000 触发收敛，再 +300 -> 9300），含 render_preview，窗口与编排器状态完全一致。
        class _WindowBackend:
            def __init__(self) -> None:
                self.ui: dict[str, Any] = {"color.white_balance.temperature_kelvin": 5200.0}
                self.preview_temps: list[float] = []
                self.scope_calls = 0

            def capabilities(self) -> dict[str, Any]:
                return {"recipe_schema_version": 25}

            def get_state(self) -> dict[str, Any]:
                return {"photo_path": "/p.png", "is_raw": False, "rendition": "sdr", "state_ui": dict(self.ui)}

            def get_scopes(self, **_kw: Any) -> dict[str, Any]:
                self.scope_calls += 1
                # 第二次（第一步 apply 之后）触发 1 次收敛步，第三步收敛后结束。
                return {"highlight_clip_pct": 5.0 if self.scope_calls == 2 else 0.0, "oversat_pct": 0.0}

            def render_preview(self, *, adjustments_override: dict[str, Any] | None = None, **_kw: Any) -> dict[str, Any]:
                ch = (adjustments_override or {}).get("changes") or {}
                t = resolve_diff_numeric_target(
                    "color.white_balance.temperature_kelvin",
                    self.ui["color.white_balance.temperature_kelvin"],
                    ch["color.white_balance.temperature_kelvin"],
                )
                self.preview_temps.append(t)
                return {"image_base64": "e30=", "format": "jpeg", "zero_write": True}

            def apply_edits(self, *, changes: dict[str, Any], **_kw: Any) -> dict[str, Any]:
                self.ui["color.white_balance.temperature_kelvin"] = resolve_diff_numeric_target(
                    "color.white_balance.temperature_kelvin",
                    self.ui["color.white_balance.temperature_kelvin"],
                    changes["color.white_balance.temperature_kelvin"],
                )
                return {"applied": True, "baseline_snapshot_id": "snap-1"}

        class _TwoStepVlm:
            def __init__(self) -> None:
                self.turns = [
                    {"action": "render_preview", "adjustments_override": {"changes": {"color.white_balance.temperature_kelvin": 9000.0}}},
                    {"action": "apply_edits", "mode": "diff", "changes": {"color.white_balance.temperature_kelvin": 9000.0}},
                    {"action": "apply_edits", "mode": "diff", "changes": {"color.white_balance.temperature_kelvin": 300.0}},
                ]

            def next_turn(self, telemetry: dict[str, Any], step_index: int, *, convergence_requested: bool) -> dict[str, Any]:
                return self.turns.pop(0)

        backend = _WindowBackend()
        res = DarkroomAgentOrchestrator(vlm_client=_TwoStepVlm(), backend=backend).run(intent="暖一点", session_id="s-warm")
        self.assertTrue(res.ok, res.error_message)
        self.assertEqual(backend.preview_temps, [9000.0])
        self.assertAlmostEqual(backend.ui["color.white_balance.temperature_kelvin"], 9300.0, places=4)
        self.assertAlmostEqual(res.final_ui_state["color.white_balance.temperature_kelvin"], 9300.0, places=4)

    def test_geometry_crop_diff_disambiguation_and_prompt_rules(self) -> None:
        from rawlab_mcp.darkroom_skill import build_darkroom_system_prompt

        # Both target percentage (width=72 when current=100) and negative delta (height=-12) resolve cleanly.
        san, nxt, clamped = sanitize_and_clamp_changes(
            changes={
                "geometry.straighten_degrees": 18.5,
                "geometry.perspective.vertical": -22.0,
                "geometry.crop.x": 28.0,
                "geometry.crop.width": 72.0,
                "geometry.crop.height": -12.0,
            },
            mode="diff",
            current_ui_state={},
        )
        self.assertEqual(clamped, [])
        self.assertAlmostEqual(nxt["geometry.straighten_degrees"], 18.5, places=4)
        self.assertAlmostEqual(nxt["geometry.perspective.vertical"], -22.0, places=4)
        self.assertAlmostEqual(nxt["geometry.crop.x"], 28.0, places=4)
        self.assertAlmostEqual(nxt["geometry.crop.width"], 72.0, places=4)
        self.assertAlmostEqual(san["geometry.crop.width"], -28.0, places=4)
        self.assertAlmostEqual(nxt["geometry.crop.height"], 88.0, places=4)
        self.assertAlmostEqual(san["geometry.crop.height"], -12.0, places=4)

        prompt = build_darkroom_system_prompt(requested_profile="auto", intent="fix crooked horizon and crop scaffolding")
        self.assertIn("geometry.straighten_degrees", prompt)
        self.assertIn("POSITIVE +deg rotates CLOCKWISE", prompt)
        self.assertIn("geometry.crop.{x,y,width,height}", prompt)

    def test_ui_spec_for_platform_fallback_and_empty_dict_handling(self) -> None:
        from rawlab_mcp.darkroom_agent import _ui_bounds, _ui_spec_for_platform

        mac_only_desc = {
            "protocol": {"min": -5.0, "max": 5.0},
            "ui": {"macos": {"exposed": True, "min": -2.0, "max": 2.0, "default": 0.5}},
        }
        self.assertEqual(_ui_spec_for_platform(mac_only_desc, platform="windows"), {})
        self.assertEqual(_ui_bounds(mac_only_desc, platform="windows"), (-5.0, 5.0))
        self.assertEqual(_ui_spec_for_platform(mac_only_desc, platform="linux"), mac_only_desc["ui"]["macos"])
        self.assertEqual(_ui_bounds(mac_only_desc, platform="linux"), (-2.0, 2.0))

        explicit_empty_desc = {
            "protocol": {"min": -5.0, "max": 5.0},
            "ui": {
                "macos": {"exposed": True, "min": -2.0, "max": 2.0},
                "windows": {},
                "linux": {},
            },
        }
        self.assertEqual(_ui_spec_for_platform(explicit_empty_desc, platform="windows"), {})
        self.assertEqual(_ui_spec_for_platform(explicit_empty_desc, platform="linux"), {})
        self.assertEqual(_ui_bounds(explicit_empty_desc, platform="linux"), (-5.0, 5.0))

        linux_hidden_desc = {
            "protocol": {"min": 0.0, "max": 100.0},
            "ui": {
                "macos": {"exposed": True, "min": 0.0, "max": 50.0},
                "linux": {"exposed": False, "min": 0.0, "max": 25.0},
            },
        }
        self.assertFalse(_ui_spec_for_platform(linux_hidden_desc, platform="linux")["exposed"])
        self.assertEqual(_ui_bounds(linux_hidden_desc, platform="linux"), (0.0, 25.0))

    async def test_takeover_denoise_individual_fields_spec_and_flow(self) -> None:
        new_fields = (
            "detail.denoise.enabled",
            "detail.denoise.luma",
            "detail.denoise.chroma",
            "detail.denoise.coarse",
        )
        legacy_fields = (
            "detail.denoise.raw_level",
            "detail.denoise.post_rgb",
            "detail.denoise.chroma_mode",
            "detail.denoise.wavelet",
        )

        # 1. 同时传 detail.denoise.enabled 和 detail.denoise.luma，经编排器原样到达后端。
        for mode in ("absolute", "diff"):
            with self.subTest(mode=mode):
                case = {
                    "session_id": f"denoise-{mode}",
                    "photo": {
                        "photo_path": "/tmp/a.ARW",
                        "initial_ui_state": {"detail.denoise.enabled": False, "detail.denoise.luma": 0.0},
                        "initial_scopes": {},
                    },
                    "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 0.0}}],
                }

                class _DenoiseBackend(_ReplayMockBackend):
                    def __init__(self, c: dict):
                        super().__init__(c)
                        self.received_changes: list[dict] = []

                    def apply_edits(self, **kwargs) -> dict:
                        sent = dict(kwargs["changes"])
                        self.received_changes.append(sent)
                        for fid, val in sent.items():
                            if isinstance(val, bool) or kwargs.get("mode") != "diff":
                                self.ui_state[fid] = val
                            else:
                                cur = float(self.ui_state.get(fid) or 0.0)
                                self.ui_state[fid] = round(cur + float(val), 6)
                        self.undo_transactions.append({"changes": sent, "mask_stack": kwargs.get("mask_stack")})
                        if self.post_scopes_queue:
                            self.scopes = dict(self.post_scopes_queue.pop(0))
                        return {
                            "applied": True,
                            "baseline_snapshot_id": "baseline-denoise",
                            "undo_transaction_id": f"undo-{len(self.undo_transactions)}",
                            "clamped_fields": [],
                            "provenance": kwargs.get("provenance"),
                        }

                backend = _DenoiseBackend(case)
                turn = {
                    "action": "apply_edits",
                    "mode": mode,
                    "units": "ui",
                    "changes": {"detail.denoise.enabled": True, "detail.denoise.luma": 30},
                }
                res = DarkroomAgentOrchestrator(
                    vlm_client=_ReplayVlmClient([turn]),
                    backend=backend,
                ).run(intent="降低暗部噪点", session_id=f"denoise-{mode}")
                self.assertTrue(res.ok, res.error_message)
                self.assertEqual(len(backend.received_changes), 1)
                self.assertIs(backend.received_changes[0]["detail.denoise.enabled"], True)
                self.assertEqual(backend.received_changes[0]["detail.denoise.luma"], 30.0)
                self.assertEqual(res.clamped_or_scrubbed_fields, [])

        # 2. diff 以现值为基准，超出范围夹紧并记录在 clamped_or_scrubbed_fields 中。
        sanitized, next_ui, clamped = sanitize_and_clamp_changes(
            changes={"detail.denoise.luma": 15.0, "detail.denoise.chroma": 40.0, "detail.denoise.coarse": -30.0},
            mode="diff",
            current_ui_state={"detail.denoise.luma": 20.0, "detail.denoise.chroma": 80.0, "detail.denoise.coarse": 10.0},
        )
        self.assertEqual(sanitized, {"detail.denoise.luma": 15.0, "detail.denoise.chroma": 20.0, "detail.denoise.coarse": -10.0})
        self.assertEqual(next_ui, {"detail.denoise.luma": 35.0, "detail.denoise.chroma": 100.0, "detail.denoise.coarse": 0.0})
        self.assertEqual(sorted(clamped), ["detail.denoise.chroma", "detail.denoise.coarse"])

        clamp_case = {
            "session_id": "denoise-clamp",
            "photo": {
                "photo_path": "/tmp/a.ARW",
                "initial_ui_state": {"detail.denoise.luma": 85.0, "detail.denoise.chroma": 10.0},
                "initial_scopes": {},
            },
            "mock_vlm_turns": [{"action": "apply_edits", "post_scopes": {"highlight_clip_pct": 0.0}}],
        }
        clamp_backend = _ReplayMockBackend(clamp_case)
        clamp_turn = {
            "action": "apply_edits",
            "mode": "diff",
            "units": "ui",
            "changes": {"detail.denoise.luma": 50.0, "detail.denoise.chroma": -25.0},
        }
        clamp_res = DarkroomAgentOrchestrator(
            vlm_client=_ReplayVlmClient([clamp_turn]),
            backend=clamp_backend,
        ).run(intent="强力降噪", session_id="denoise-clamp")
        self.assertTrue(clamp_res.ok, clamp_res.error_message)
        self.assertEqual(sorted(clamp_res.clamped_or_scrubbed_fields), ["detail.denoise.chroma", "detail.denoise.luma"])
        self.assertEqual(clamp_res.final_ui_state["detail.denoise.luma"], 100.0)
        self.assertEqual(clamp_res.final_ui_state["detail.denoise.chroma"], 0.0)

        # 3. 传整块 detail.denoise.wavelet 必须明确报错，不能被当成生效。
        with self.assertRaises(AdapterError) as ctx:
            sanitize_and_clamp_changes(
                changes={"detail.denoise.wavelet": {"enabled": True, "luma": 30.0}},
                mode="absolute",
                current_ui_state={},
            )
        self.assertEqual(ctx.exception.code, "invalid_argument")
        self.assertIn("detail.denoise.wavelet", str(ctx.exception))

        bad_backend = _ReplayMockBackend({
            "session_id": "denoise-wavelet-bad",
            "photo": {"photo_path": "/tmp/a.ARW", "initial_ui_state": {}, "initial_scopes": {}},
            "mock_vlm_turns": [],
        })
        bad_res = DarkroomAgentOrchestrator(
            vlm_client=_ReplayVlmClient([{
                "action": "apply_edits",
                "mode": "absolute",
                "units": "ui",
                "changes": {"detail.denoise.wavelet": {"enabled": True, "luma": 30.0}},
            }]),
            backend=bad_backend,
        ).run(intent="降噪", session_id="denoise-wavelet-bad")
        self.assertFalse(bad_res.ok)
        self.assertEqual(bad_res.error_code, "invalid_argument")
        self.assertIn("detail.denoise.wavelet", bad_res.error_message)
        self.assertEqual(bad_backend.undo_transactions, [])

        # 4. ui_parameters、x_v25_parameters 与 takeover_capabilities(include_local_spec=True) 使用四单项；
        #    x_v25_transfer_fields 与完整规范表逐项一致。
        packed = pack_darkroom_telemetry(intent="降噪", photo_path="/tmp/a.ARW")
        ui_params = packed["ui_parameters"]
        x_v25_params = TakeoverApplyEditsArguments.model_json_schema()["properties"]["changes"]["x_v25_parameters"]
        for fid in new_fields:
            self.assertIn(fid, ui_params)
            self.assertIn(fid, x_v25_params)
        for fid in legacy_fields:
            self.assertNotIn(fid, ui_params)
            self.assertNotIn(fid, x_v25_params)

        base_spec = load_agent_spec_v25()
        expected_transfer_fields = [
            fid for fid, desc in base_spec["parameters"].items() if desc.get("transferable")
        ]
        actual_transfer_fields = SavePresetArguments.model_json_schema()["properties"]["values"]["x_v25_transfer_fields"]
        self.assertEqual(actual_transfer_fields, expected_transfer_fields)
        self.assertIn("detail.denoise.wavelet", actual_transfer_fields)
        for fid in new_fields:
            self.assertNotIn(fid, actual_transfer_fields)

        fixture = test_adapter.AdapterTests()
        fixture.setUp()
        self.addCleanup(fixture.temporary.cleanup)
        local_caps_env = await fixture.adapter().takeover_capabilities(include_local_spec=True)
        self.assertTrue(local_caps_env.ok)
        local_spec = local_caps_env.result
        local_params = local_spec["parameters"]
        for fid in new_fields:
            self.assertIn(fid, local_params)
            self.assertIs(local_params[fid]["transferable"], False)
        for fid in legacy_fields:
            self.assertNotIn(fid, local_params)
        expected_transferable_count = sum(1 for desc in local_params.values() if desc.get("transferable"))
        self.assertEqual(local_spec["capabilities"]["total_parameters"], len(local_params))
        self.assertEqual(local_spec["capabilities"]["transferable_parameters"], expected_transferable_count)
        self.assertEqual(
            local_spec["capabilities"]["local_only_parameters"],
            len(local_params) - expected_transferable_count,
        )

        # 5. 单项的类型、范围、默认值与步进与 Shared/specs/adjustment-fields-v1.json 的 wavelet 规范一致。
        source_spec = json.loads(ADJUSTMENT_FIELDS_SPEC_PATH.read_text(encoding="utf-8"))
        wavelet_entry = next(f for f in source_spec["fields"] if f["field_id"] == "detail.denoise.wavelet")
        sub_fields = wavelet_entry["protocol"]["sub_fields"]
        takeover_params = load_takeover_agent_spec_v25()["parameters"]
        for sub_key in ("enabled", "luma", "chroma", "coarse"):
            fid = f"detail.denoise.{sub_key}"
            desc = takeover_params[fid]
            expected_sub = sub_fields[sub_key]
            self.assertEqual(desc["value_type"], expected_sub["value_type"])
            self.assertEqual(desc["protocol"]["min"], expected_sub.get("min"))
            self.assertEqual(desc["protocol"]["max"], expected_sub.get("max"))
            for plat in ("macos", "windows"):
                self.assertEqual(desc["ui"][plat]["min"], expected_sub.get("min"))
                self.assertEqual(desc["ui"][plat]["max"], expected_sub.get("max"))
                self.assertEqual(desc["ui"][plat]["default"], wavelet_entry["ui"][plat]["default"][sub_key])
                self.assertEqual(desc["ui"][plat]["step"], wavelet_entry["ui"][plat]["step"].get(sub_key))
                self.assertEqual(desc["model"][plat]["default"], wavelet_entry["model"][plat]["default"][sub_key])


if __name__ == "__main__":
    unittest.main()
