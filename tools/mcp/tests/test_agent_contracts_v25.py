import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[3]
SPEC_PATH = ROOT / "Shared/specs/adjustment-fields-v1.json"
AGENT_SPEC_PATH = ROOT / "tools/mcp/src/rawlab_mcp/agent_spec_v25.json"
AGENT_POLICY_SPEC_PATH = ROOT / "Shared/specs/agent-policy-v1.json"
AGENT_POLICY_BUNDLE_PATH = ROOT / "tools/mcp/src/rawlab_mcp/agent_policy.json"
AGENT_POLICY_GENERATOR = ROOT / "scripts/specs/generate_agent_policy.py"
IPC_FIXTURE_PATH = ROOT / "Shared/fixtures/agent-ipc-v1.json"
REPLAY_FIXTURE_PATH = ROOT / "Shared/fixtures/agent-darkroom-replay-v1.json"


class AgentContractsV25Tests(unittest.TestCase):
    def test_agent_spec_v25_matches_single_source_spec(self) -> None:
        source = json.loads(SPEC_PATH.read_text(encoding="utf-8"))
        generated = json.loads(AGENT_SPEC_PATH.read_text(encoding="utf-8"))

        self.assertEqual(generated["recipe_schema_version"], 25)
        self.assertEqual(generated["ipc_protocol_version"], 1)
        caps = generated["capabilities"]
        self.assertEqual(caps["total_parameters"], 120)
        self.assertEqual(caps["transferable_parameters"], 117)
        self.assertEqual(caps["local_only_parameters"], 3)
        self.assertEqual(
            caps["provenance_sources"],
            ["user", "agent_mcp", "agent_cli", "agent_assistant"],
        )

        params = generated["parameters"]
        self.assertEqual(len(params), len(source["fields"]))
        for entry in source["fields"]:
            fid = entry["field_id"]
            desc = params[fid]
            self.assertEqual(desc["group"], entry["group"])
            self.assertIs(desc["readonly"], False)
            self.assertEqual(desc["transferable"], entry["protocol"]["transferable"])
            self.assertEqual(desc["ui"]["macos"], entry["ui"]["macos"])
            self.assertEqual(desc["ui"]["windows"], entry["ui"]["windows"])
            self.assertEqual(desc["model"]["macos"], entry["model"]["macos"])
            self.assertEqual(desc["model"]["windows"], entry["model"]["windows"])

        wb_spec = next(f for f in source["fields"] if f["field_id"] == "color.white_balance.temperature_kelvin")
        self.assertEqual(params["color.white_balance.temperature_kelvin"]["display_v5_relative_scale"],
                         wb_spec["display_v5_relative_scale"])
        fixture_wb = json.loads((ROOT / "Shared/fixtures/display-v5-wb-scale-v1.json").read_text(encoding="utf-8"))
        self.assertEqual(params["color.white_balance.temperature_kelvin"]["display_v5_relative_scale"], fixture_wb["scale"])
        note = params["color.white_balance.temperature_kelvin"].get("display_v5_relative_note", "")
        self.assertIn("Kelvin", note)
        self.assertIn("-100..100", note)
        self.assertIn("1.3", note)

    def test_ipc_v1_fixture_contracts(self) -> None:
        ipc = json.loads(IPC_FIXTURE_PATH.read_text(encoding="utf-8"))
        self.assertEqual(ipc["schema_version"], 1)
        self.assertEqual(ipc["protocol"], "jsonrpc-2.0")
        self.assertEqual(ipc["ipc_protocol_version"], 1)
        self.assertEqual(ipc["recipe_schema_version"], 25)

        self.assertEqual(
            ipc["discovery_schema"]["required_keys"],
            ["version", "pid", "endpoint", "token", "window_id", "active_photo_path", "started_at_ms"],
        )
        codes = ipc["authorization"]["error_codes"]
        self.assertNotEqual(codes["user_revoked"], codes["permission_denied"])
        self.assertNotEqual(codes["user_revoked"], codes["unsupported"])
        for reason in ("deny", "timeout", "stop_button"):
            self.assertEqual(ipc["authorization"]["outcomes"][reason]["error_name"], "user_revoked")
            self.assertEqual(ipc["authorization"]["outcomes"][reason]["jsonrpc_code"], codes["user_revoked"])

        self.assertEqual(
            set(ipc["methods"].keys()),
            {"capabilities", "get_state", "apply_edits", "render_preview", "get_scopes", "release", "stop"},
        )
        self.assertTrue(ipc["methods"]["render_preview"]["zero_write"])
        self.assertIn("viewport_pan_and_zoom", ipc["ui_controls_during_takeover"]["retained"])
        self.assertIn("before_after_ab_toggle", ipc["ui_controls_during_takeover"]["retained"])
        self.assertIn("scopes_histogram_parade_vectorscope", ipc["ui_controls_during_takeover"]["retained"])
        self.assertIn("stop_revoke_agent_button", ipc["ui_controls_during_takeover"]["retained"])
        self.assertIn("adjustment_sliders", ipc["ui_controls_during_takeover"]["locked"])

    def test_darkroom_replay_v1_fixtures_and_guardrails(self) -> None:
        agent_spec = json.loads(AGENT_SPEC_PATH.read_text(encoding="utf-8"))
        params = agent_spec["parameters"]
        replay = json.loads(REPLAY_FIXTURE_PATH.read_text(encoding="utf-8"))

        self.assertEqual(replay["schema_version"], 1)
        self.assertEqual(replay["feature_id"], 784)
        self.assertEqual(replay["convergence_policy"]["max_auto_convergence_steps"], 1)
        ev_limit = replay["guardrails"]["jump_confirm_thresholds"]["abs_delta_exposure_ev"]
        shadows_limit = replay["guardrails"]["jump_confirm_thresholds"]["abs_delta_shadows"]

        for case in replay["replay_cases"]:
            with self.subTest(case=case["id"]):
                state = dict(case["photo"]["initial_ui_state"])
                convergence_count = 0
                notify_bumps = 0
                baseline_created = False
                clamped_fields: list[str] = []

                for turn in case["mock_vlm_turns"]:
                    action = turn["action"]
                    if action == "render_preview":
                        self.assertTrue(turn["expect_zero_write"])
                        continue

                    self.assertEqual(action, "apply_edits")
                    changes = turn["changes"]
                    for fid in changes:
                        self.assertIn(fid, params)

                    delta_ev = (
                        abs(float(changes["light.exposure"]))
                        if turn["mode"] == "diff" and "light.exposure" in changes
                        else abs(float(changes.get("light.exposure", state.get("light.exposure", 0.0))) - float(state.get("light.exposure", 0.0)))
                    )
                    delta_sh = (
                        abs(float(changes["light.shadows"]))
                        if turn["mode"] == "diff" and "light.shadows" in changes
                        else abs(float(changes.get("light.shadows", state.get("light.shadows", 0.0))) - float(state.get("light.shadows", 0.0)))
                    )
                    needs_confirm = delta_ev > ev_limit or delta_sh > shadows_limit
                    if needs_confirm and not turn.get("confirm_large_jump", False):
                        self.assertEqual(turn["expect_error"]["reason"], "jump_confirmation_required")
                        continue

                    self.assertNotIn("expect_error", turn)
                    if not baseline_created:
                        baseline_created = True
                    if turn.get("is_convergence_step"):
                        convergence_count += 1
                    notify_bumps += 1

                    for fid, raw_val in changes.items():
                        ui_mac = params[fid]["ui"]["macos"]
                        lo, hi = ui_mac.get("min"), ui_mac.get("max")
                        if isinstance(raw_val, str) and raw_val == "NaN":
                            clamped_fields.append(fid)
                            continue
                        val = float(raw_val)
                        if not math.isfinite(val):
                            clamped_fields.append(fid)
                            continue
                        new_val = (float(state.get(fid, 0.0)) + val) if turn["mode"] == "diff" else val
                        if lo is not None and new_val < lo:
                            new_val = float(lo)
                            clamped_fields.append(fid)
                        elif hi is not None and new_val > hi:
                            new_val = float(hi)
                            clamped_fields.append(fid)
                        state[fid] = round(new_val, 6)

                exp = case["expected"]
                self.assertLessEqual(convergence_count, replay["convergence_policy"]["max_auto_convergence_steps"])
                self.assertEqual(convergence_count, exp.get("convergence_steps_executed", convergence_count))
                self.assertTrue(baseline_created)
                self.assertEqual(exp["baseline_snapshot_count"], 1)
                for fid, exp_val in exp["final_ui_state"].items():
                    self.assertAlmostEqual(state[fid], exp_val, places=6)
                if "clamped_or_scrubbed_fields" in exp:
                    self.assertEqual(sorted(set(clamped_fields)), sorted(exp["clamped_or_scrubbed_fields"]))
                if "zero_write_preview_notify_delta" in exp:
                    self.assertEqual(notify_bumps, 1)

    def test_agent_policy_single_source_freshness_and_no_drift(self) -> None:
        check = subprocess.run(
            [sys.executable, str(AGENT_POLICY_GENERATOR), "--check"],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(check.returncode, 0, check.stdout + check.stderr)

        policy = json.loads(AGENT_POLICY_SPEC_PATH.read_text(encoding="utf-8"))
        bundled = json.loads(AGENT_POLICY_BUNDLE_PATH.read_text(encoding="utf-8"))
        replay = json.loads(REPLAY_FIXTURE_PATH.read_text(encoding="utf-8"))
        self.assertEqual(bundled, policy)
        self.assertEqual(policy["convergence_policy"], replay["convergence_policy"])

        import importlib.util
        from rawlab_mcp import darkroom_agent

        triggers = policy["convergence_policy"]["triggers"]
        self.assertEqual(darkroom_agent.PROBE_RADIUS_NORM, policy["probe_radius_norm"])
        self.assertEqual(darkroom_agent.NOMINAL_MAX_PLAN_STEPS, policy["convergence_policy"]["nominal_max_plan_steps"])
        self.assertEqual(darkroom_agent.MAX_AUTO_CONVERGENCE_STEPS, policy["convergence_policy"]["max_auto_convergence_steps"])
        self.assertEqual(darkroom_agent.CONVERGENCE_HIGHLIGHT_CLIP_PCT_GT, triggers["highlight_clip_pct_gt"])
        self.assertEqual(darkroom_agent.CONVERGENCE_OVERSAT_PCT_GT, triggers["oversat_pct_gt"])

        with tempfile.TemporaryDirectory(prefix="rawlab-agent-policy-") as tmp:
            mutated = json.loads(json.dumps(policy))
            mutated["convergence_policy"]["triggers"]["highlight_clip_pct_gt"] = 3.25
            mutated["convergence_policy"]["triggers"]["oversat_pct_gt"] = 4.5
            mutated_path = Path(tmp) / "agent_policy.json"
            mutated_path.write_text(json.dumps(mutated), encoding="utf-8")
            orig_with_name = Path.with_name

            def _patched_with_name(path_self: Path, name: str) -> Path:
                if name == "agent_policy.json":
                    return mutated_path
                return orig_with_name(path_self, name)

            spec = importlib.util.spec_from_file_location(
                "rawlab_mcp._darkroom_agent_policy_probe",
                Path(darkroom_agent.__file__),
            )
            assert spec is not None and spec.loader is not None
            probe = importlib.util.module_from_spec(spec)
            probe.__package__ = "rawlab_mcp"
            sys.modules[spec.name] = probe
            try:
                with mock.patch.object(Path, "with_name", _patched_with_name):
                    spec.loader.exec_module(probe)
            finally:
                sys.modules.pop(spec.name, None)
            self.assertEqual(probe.CONVERGENCE_HIGHLIGHT_CLIP_PCT_GT, 3.25)
            self.assertEqual(probe.CONVERGENCE_OVERSAT_PCT_GT, 4.5)
            self.assertFalse(probe.needs_auto_convergence({"highlight_clip_pct": 2.0, "oversat_pct": 3.0})[0])
            self.assertTrue(probe.needs_auto_convergence({"highlight_clip_pct": 3.3, "oversat_pct": 4.6})[0])


if __name__ == "__main__":
    unittest.main()
