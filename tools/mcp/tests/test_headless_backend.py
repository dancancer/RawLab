"""无窗口暗房后端：模型响应全部是假的，不联网；设置 RAWLAB_MCP_CLI 后再对真实命令行核对。"""

from __future__ import annotations

import base64
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

SRC = Path(__file__).resolve().parents[1] / "src"
sys.path.insert(0, str(SRC))

from rawlab_mcp.darkroom_agent import load_agent_spec_v25  # noqa: E402
from rawlab_mcp.errors import AdapterError  # noqa: E402
from rawlab_mcp.headless_backend import (  # noqa: E402
    SUPPORTED_FIELDS,
    HeadlessTakeoverBackend,
    headless_spec,
    run_headless_darkroom,
)

CLI = os.environ.get("RAWLAB_MCP_CLI")
WB = "color.white_balance."


class FakeModel:
    def __init__(self, *turns):
        self.turns, self.telemetry, self.convergence = list(turns), [], []

    def next_turn(self, telemetry, step_index, *, convergence_requested):
        self.telemetry.append(telemetry)
        self.convergence.append(convergence_requested)
        return self.turns.pop(0) if self.turns else {"action": "done"}


class FakeCli:
    """只模拟命令行信封；曝光越高，高光溢出越多，用来触发自检。"""

    def __init__(self, *, raw=True, edits=None):
        self.edits = edits or {"exposure": {"mode": "preview", "ev": 0.4}}
        self.raw, self.recipes, self.reject = raw, [], None

    def __call__(self, backend, command, arguments):
        if command == "auto_adjust":
            return {
                "as_shot_white_balance": {"temperature_kelvin": 5200.0, "tint": 7.0} if self.raw else None,
                "recipe": {"schema_version": 24, "input": {"path": "photo", "type": "raw" if self.raw else "raster"},
                           "edits": self.edits},
            }
        recipe = json.loads(Path(arguments[1]).read_text(encoding="utf-8"))
        self.recipes.append((command, recipe))
        if self.reject and command == "validate_recipe":
            raise AdapterError(self.reject, "invalid_recipe")
        if command == "preview":
            Path(arguments[arguments.index("--preview") + 1]).write_bytes(b"png-bytes")
            return {"width": 12, "height": 8}
        if command == "analyze":
            clipped = max(0.0, recipe["edits"]["exposure"].get("ev", 0) - 1) * 4
            return {"agent_scopes": {"highlight_clip_pct": clipped, "oversat_pct": 0.0, "histogram": [1] * 256,
                                     "skin_anchor": {"detected": False, "in_target_window": True}}}
        return recipe


class HeadlessBackendTests(unittest.TestCase):
    def backend(self, fake=None, **options):
        self.fake = fake or FakeCli()
        patcher = patch.object(HeadlessTakeoverBackend, "_run", lambda b, c, a: self.fake(b, c, a))
        patcher.start()
        self.addCleanup(patcher.stop)
        return HeadlessTakeoverBackend("/cli", "/photos/a.ARW", **options)

    def test_starts_from_auto_adjust_or_from_defaults(self):
        self.assertEqual(self.backend().get_state()["state_ui"]["light.exposure"], 0.4)
        plain = self.backend(start_from_auto=False)
        self.assertEqual(plain.get_state()["state_ui"]["light.exposure"], 0)
        self.assertEqual(plain.recipe()["edits"], {"exposure": {"mode": "preview"}})
        denoise = {"wavelet": {"enabled": True, "luma": 0, "chroma": 10, "coarse": 0}}
        fake = FakeCli(edits={"exposure": {"mode": "preview", "ev": 0.4}, "denoise": denoise})
        self.assertEqual(self.backend(fake, start_from_auto=False).recipe()["edits"],
                         {"exposure": {"mode": "preview"}, "denoise": denoise})

    def test_ui_units_round_trip_through_the_recipe(self):
        backend = self.backend()
        changes = {field: 12.0 for field in SUPPORTED_FIELDS if not field.startswith(WB) and field != "light.exposure"}
        backend.apply_edits(changes=changes, mode="absolute")
        state = backend.get_state()["state_ui"]
        self.assertEqual({field: state[field] for field in changes}, changes)
        self.assertEqual(backend.recipe()["edits"]["tone"]["highlights"], -0.12)

    def test_white_balance_diff_starts_from_the_as_shot_value(self):
        backend = self.backend()
        self.assertEqual(backend.get_state()["state_ui"][WB + "mode"], "camera")
        backend.apply_edits(changes={WB + "temperature_kelvin": 300})
        self.assertEqual(backend.recipe()["edits"]["white_balance"],
                         {"mode": "temperature", "temperature_kelvin": 5500.0, "tint": 7.0})
        backend.apply_edits(changes={WB + "mode": "camera"}, mode="absolute")
        self.assertNotIn("white_balance", backend.recipe()["edits"])
        raster = self.backend(FakeCli(raw=False))
        raster.apply_edits(changes={WB + "tint": 4})
        self.assertEqual(raster.recipe()["edits"]["white_balance"],
                         {"mode": "relative", "relative_temperature": 6500.0, "relative_tint": 4.0})

    def test_rejected_edits_leave_the_state_untouched(self):
        backend = self.backend()
        before = backend.recipe()
        self.fake.reject = "bad combination"
        with self.assertRaises(AdapterError):
            backend.apply_edits(changes={"light.shadows": 20})
        self.fake.reject = None
        for request in ({"changes": {"geometry.crop.x": 0.1}}, {"changes": {}, "mask_stack": [{"id": "m"}]},
                        {"changes": {}, "units": "protocol"}):
            with self.subTest(request=request), self.assertRaises(AdapterError) as caught:
                backend.apply_edits(**request)
            self.assertEqual(caught.exception.code, "unsupported")
        with self.assertRaises(AdapterError):
            backend.apply_edits(changes={"light.shadows": 5}, target_photo_path="/photos/other.ARW")
        self.assertEqual(backend.recipe(), before)
        self.assertFalse(backend.undo())

    def test_preview_override_does_not_write_and_undo_restores(self):
        backend = self.backend()
        before = backend.recipe()
        preview = backend.render_preview(adjustments_override={"units": "ui", "changes": {"light.exposure": 0.5}})
        self.assertEqual(base64.b64decode(preview["image_base64"]), b"png-bytes")
        self.assertTrue(preview["zero_write"])
        self.assertEqual(self.fake.recipes[-1][1]["edits"]["exposure"]["ev"], 0.9)
        self.assertEqual(backend.recipe(), before)
        first = backend.apply_edits(changes={"light.shadows": 20}, session_id="s")
        second = backend.apply_edits(changes={"light.shadows": 10}, session_id="s")
        self.assertEqual(first["baseline_snapshot_id"], second["baseline_snapshot_id"])
        self.assertTrue(backend.undo() and backend.undo())
        self.assertEqual(backend.recipe(), before)

    def test_orchestrator_guardrails_still_apply(self):
        fake = FakeCli()
        with patch.object(HeadlessTakeoverBackend, "_run", lambda b, c, a: fake(b, c, a)):
            jump = FakeModel({"action": "apply_edits", "changes": {"light.exposure": 2.5}})
            result, recipe = run_headless_darkroom(cli="/cli", photo_path="/photos/a.ARW", vlm_client=jump,
                                                   intent="更亮", session_id="s1")
            self.assertEqual((result.ok, result.error_code), (False, "jump_confirmation_required"))
            self.assertEqual(recipe["edits"], fake.edits)

            approved = FakeModel({"action": "apply_edits", "changes": {"light.exposure": 2.5}},
                                 {"action": "apply_edits", "changes": {"light.exposure": -2.2}})
            result, recipe = run_headless_darkroom(cli="/cli", photo_path="/photos/a.ARW", vlm_client=approved,
                                                   intent="更亮", session_id="s2", confirm_callback=lambda *_: True)
            self.assertTrue(result.ok, result.error_message)
            self.assertEqual((result.plan_steps_executed, result.convergence_steps_executed), (1, 1))

            # 第一步造成高光溢出，自检允许且只允许再收一次。
            clipping = FakeModel({"action": "apply_edits", "changes": {"light.exposure": 1.5, "light.shadows": 500},
                                  "confirm_large_jump": True},
                                 {"action": "apply_edits", "changes": {"light.exposure": -1.2}},
                                 {"action": "apply_edits", "changes": {"light.exposure": -1}})
            result, recipe = run_headless_darkroom(cli="/cli", photo_path="/photos/a.ARW", vlm_client=clipping,
                                                   intent="更亮", session_id="s3")
            self.assertTrue(result.ok, result.error_message)
            self.assertEqual(result.convergence_steps_executed, 1)
            self.assertEqual(clipping.convergence, [False, True])
            self.assertEqual(result.clamped_or_scrubbed_fields, ["light.shadows"])
            self.assertEqual(recipe["edits"]["tone"]["shadows"], 1.0)
            self.assertAlmostEqual(recipe["edits"]["exposure"]["ev"], 0.7)

    def test_model_only_sees_supported_parameters(self):
        full = load_agent_spec_v25()
        self.assertEqual(set(headless_spec()["parameters"]), SUPPORTED_FIELDS)
        self.assertLessEqual(SUPPORTED_FIELDS, set(full["parameters"]))
        self.assertGreater(len(load_agent_spec_v25()["parameters"]), len(SUPPORTED_FIELDS))

    def session(self, fake, *turns):
        model = FakeModel(*turns)
        with patch.object(HeadlessTakeoverBackend, "_run", lambda b, c, a: fake(b, c, a)):
            return model, *run_headless_darkroom(cli="/cli", photo_path="/photos/a.ARW", vlm_client=model, intent="更暖", session_id="s")

    def test_far_temperature_target_is_not_read_twice(self):
        for raw, start, key in ((True, 5200.0, "temperature_kelvin"), (False, 6500.0, "relative_temperature")):
            for target in (9000, 2600, start + 300):
                with self.subTest(raw=raw, target=target):
                    fake = FakeCli(raw=raw)
                    _, result, recipe = self.session(
                        fake, {"action": "render_preview", "adjustments_override": {"changes": {WB + "temperature_kelvin": target}}},
                        {"action": "apply_edits", "changes": {WB + "temperature_kelvin": target}})
                    self.assertTrue(result.ok, result.error_message)
                    previewed = next(r for c, r in fake.recipes if c == "preview")
                    self.assertEqual(previewed["edits"]["white_balance"][key], target)
                    self.assertEqual(recipe["edits"]["white_balance"][key], target)
                    self.assertEqual(result.final_ui_state[WB + "temperature_kelvin"], target)
                    self.assertEqual(result.final_ui_state[WB + "mode"], "temperature" if raw else "relative")

    def test_large_warm_shift_deltas_boundary_and_two_steps_headless(self):
        # 5200 -> 9000、8800、恰好差 2000（7200）、+1800、+300、-300 在无窗口后端全部落到准确色温。
        for raw, start, key in ((True, 5200.0, "temperature_kelvin"), (False, 6500.0, "relative_temperature")):
            cases = [
                (9000.0, 9000.0),
                (8800.0, 8800.0),
                (start + 2000.0, start + 2000.0),
                (1800.0, start + 1800.0),
                (300.0, start + 300.0),
                (-300.0, start - 300.0),
            ]
            for requested, expected in cases:
                with self.subTest(raw=raw, requested=requested):
                    fake = FakeCli(raw=raw)
                    _, result, recipe = self.session(
                        fake,
                        {"action": "render_preview", "adjustments_override": {"changes": {WB + "temperature_kelvin": requested}}},
                        {"action": "apply_edits", "changes": {WB + "temperature_kelvin": requested}},
                    )
                    self.assertTrue(result.ok, result.error_message)
                    previewed = next(r for c, r in fake.recipes if c == "preview")
                    self.assertAlmostEqual(previewed["edits"]["white_balance"][key], expected, places=4)
                    self.assertAlmostEqual(recipe["edits"]["white_balance"][key], expected, places=4)
                    self.assertAlmostEqual(result.final_ui_state[WB + "temperature_kelvin"], expected, places=4)

        # 连续两步（第一步高光触发收敛：5200 -> 9000，第二步收敛 +300 -> 9300），以及后端直接收目标值 9000（diff 模式）。
        fake = FakeCli(raw=True)
        _, result, recipe = self.session(
            fake,
            {"action": "apply_edits", "changes": {"light.exposure": 1.5, WB + "temperature_kelvin": 9000.0}},
            {"action": "apply_edits", "changes": {"light.exposure": -1.2, WB + "temperature_kelvin": 300.0}},
        )
        self.assertTrue(result.ok, result.error_message)
        self.assertEqual(result.convergence_steps_executed, 1)
        self.assertAlmostEqual(recipe["edits"]["white_balance"]["temperature_kelvin"], 9300.0, places=4)
        self.assertAlmostEqual(result.final_ui_state[WB + "temperature_kelvin"], 9300.0, places=4)

        with patch.object(HeadlessTakeoverBackend, "_run", lambda b, c, a: FakeCli(raw=True)(b, c, a)):
            backend = HeadlessTakeoverBackend("/cli", "/photos/a.ARW")
            backend.apply_edits(mode="diff", changes={WB + "temperature_kelvin": 9000.0})
            self.assertAlmostEqual(backend.recipe()["edits"]["white_balance"]["temperature_kelvin"], 9000.0, places=4)

    def test_unsupported_suggestions_are_dropped_and_reported(self):
        model, result, recipe = self.session(
            FakeCli(), {"action": "render_preview", "adjustments_override": {"changes": {"light.shadows": 5}, "mask_stack": [{"id": "m"}]}},
            {"action": "apply_edits", "changes": {"light.exposure": 0.3, "color.calibration.blue_hue": -10}})
        self.assertTrue(result.ok, result.error_message)
        self.assertAlmostEqual(recipe["edits"]["exposure"]["ev"], 0.7)
        self.assertEqual(result.clamped_or_scrubbed_fields, ["mask_stack", "color.calibration.blue_hue"])
        self.assertIn("execution_limits", model.telemetry[0])
        fake = FakeCli()
        _, result, recipe = self.session(fake, {"action": "apply_edits", "changes": {}, "mask_stack": [{"id": "m"}]})
        self.assertTrue(result.ok, result.error_message)
        self.assertEqual((recipe["edits"], result.clamped_or_scrubbed_fields), (fake.edits, ["mask_stack"]))

    @unittest.skipUnless(os.name == "posix", "uses a shell script as the CLI")
    def test_crash_and_timeout_keep_the_reason(self):
        with tempfile.TemporaryDirectory(prefix="rawlab-headless-test-") as directory:
            cli = Path(directory) / "cli"
            for body, options, expected in (("echo boom >&2; exit 7", {}, r"exit code 7.*boom"), ("exec sleep 5", {"timeout": 0.3}, "timed out")):
                cli.write_text(f"#!/bin/sh\n{body}\n", encoding="utf-8")
                cli.chmod(0o755)
                with self.subTest(body=body), self.assertRaisesRegex(AdapterError, expected):
                    HeadlessTakeoverBackend(cli, "/photos/a.ARW", **options)

    def test_cli_failures_become_adapter_errors(self):
        with self.assertRaises(AdapterError) as caught:
            HeadlessTakeoverBackend("/definitely/missing/cli", "/photos/a.ARW")
        self.assertEqual(caught.exception.code, "processing_error")


def write_png(path: Path) -> None:
    rows = b"".join(b"\0" + b"".join(bytes([30 + x, 25 + x, 20 + x]) for x in range(96)) for _ in range(64))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 96, 64, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


@unittest.skipUnless(CLI, "Set RAWLAB_MCP_CLI to run real CLI compatibility checks")
class HeadlessRealCliTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="rawlab-headless-test-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.photo = self.root / "照片.png"
        write_png(self.photo)

    def test_units_match_the_core_transfer_payload(self):
        backend = HeadlessTakeoverBackend(CLI, self.photo, start_from_auto=False)
        spec = load_agent_spec_v25()["parameters"]
        changes = {field: 10.0 for field in SUPPORTED_FIELDS if not field.startswith(WB)}
        changes["light.exposure"] = 1.0
        backend.apply_edits(changes=changes, mode="absolute")
        path = self.root / "recipe.json"
        path.write_text(json.dumps(backend.recipe(self.root / "out.jpg")), encoding="utf-8")
        values = backend._run("print_transfer", ["--recipe", str(path), "--print-transfer"])["values"]
        for field, ui in changes.items():
            protocol = spec[field]["protocol"]
            span = protocol["max"] - protocol["min"]
            neutral = (protocol["max"] + protocol["min"]) / 2
            if field == "light.exposure":
                expected = ui
            else:
                sign = -1 if spec[field]["model"]["macos"].get("hdr_scale_from_protocol", "").startswith("-") else 1
                expected = neutral + sign * ui * span / 200
            with self.subTest(field=field):
                self.assertAlmostEqual(values[field], expected, places=4)

    def test_full_session_edits_only_in_memory(self):
        original = self.photo.read_bytes()
        model = FakeModel({"action": "render_preview", "adjustments_override": {"changes": {"light.exposure": 0.3}}},
                          {"action": "apply_edits", "changes": {"light.exposure": 0.3, "color.vibrance": 5}})
        result, recipe = run_headless_darkroom(cli=CLI, photo_path=self.photo, vlm_client=model,
                                               intent="通透一点", session_id="real")
        self.assertTrue(result.ok, result.error_message)
        self.assertEqual(result.zero_write_previews_executed, 1)
        self.assertTrue(base64.b64decode(model.telemetry[1]["preview_image_base64"]).startswith(b"\x89PNG"))
        self.assertEqual(len(result.final_scopes["histogram"]), 256)
        self.assertIn("detected", result.final_scopes["skin_anchor"])
        self.assertAlmostEqual(recipe["edits"]["exposure"]["ev"], result.final_ui_state["light.exposure"])
        self.assertEqual(self.photo.read_bytes(), original)
        self.assertEqual([p.name for p in self.root.iterdir()], [self.photo.name])


if __name__ == "__main__":
    unittest.main()
