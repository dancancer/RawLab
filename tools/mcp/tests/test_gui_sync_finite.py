import asyncio
from pathlib import Path
import tempfile
import unittest

from rawlab_mcp.errors import AdapterError
from rawlab_mcp.gui_sync import require_finite_json, save_preset, sync_photo_edit, sync_photo_edit_async


class GuiSyncFiniteJsonTests(unittest.TestCase):
    def test_accepts_valid_nested_json_values(self) -> None:
        require_finite_json({
            "exposure": 0.25,
            "enabled": True,
            "count": 3,
            "name": "ok",
            "empty": None,
            "nested": [{"x": -1.5}, (0.0, 2)],
        })

    def test_rejects_top_level_and_nested_nonfinite_floats(self) -> None:
        cases = (
            float("nan"),
            float("inf"),
            float("-inf"),
            {"exposure": float("nan")},
            {"nested": [1.0, {"deep": (0.0, float("inf"))}]},
            {"points": [[0.0, float("-inf")]]},
        )
        for bad in cases:
            with self.subTest(bad=bad):
                with self.assertRaises(AdapterError) as ctx:
                    require_finite_json(bad, label="adjustments")
                self.assertEqual(ctx.exception.code, "invalid_argument")

    def test_sync_and_preset_reject_nonfinite_before_invoking_cli(self) -> None:
        calls: list[tuple[str, list[str]]] = []

        def fake_runner(cmd: str, args: list[str]) -> dict:
            calls.append((cmd, args))
            return {"ok": True, "result": {}}

        async def fake_async_runner(cmd: str, args: list[str]) -> dict:
            calls.append((cmd, args))
            return {"ok": True, "result": {}}

        with tempfile.TemporaryDirectory(prefix="rawlab-finite-") as tmp:
            root = Path(tmp)
            photo = root / "a.ARW"
            photo.write_bytes(b"raw")
            with self.assertRaises(AdapterError) as ctx1:
                sync_photo_edit(
                    data_dir=root,
                    photo_canonical=photo,
                    adjustments={"nested": [{"v": float("nan")}]},
                    is_raster=False,
                    cli_runner=fake_runner,
                )
            self.assertEqual(ctx1.exception.code, "invalid_argument")

            with self.assertRaises(AdapterError) as ctx2:
                save_preset(
                    data_dir=root,
                    name="bad",
                    values={"light.exposure": float("inf")},
                    cli_runner=fake_runner,
                )
            self.assertEqual(ctx2.exception.code, "invalid_argument")

            with self.assertRaises(AdapterError) as ctx3:
                asyncio.run(
                    sync_photo_edit_async(
                        data_dir=root,
                        photo_canonical=photo,
                        adjustments={"exposure": float("-inf")},
                        is_raster=False,
                        cli_runner=fake_async_runner,
                    )
                )
            self.assertEqual(ctx3.exception.code, "invalid_argument")

        self.assertEqual(calls, [], "CLI must never be invoked when payload contains non-finite floats")


if __name__ == "__main__":
    unittest.main()
