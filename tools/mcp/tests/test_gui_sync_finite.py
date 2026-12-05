import asyncio
import json
from pathlib import Path
import tempfile
import unittest

from rawlab_mcp.errors import AdapterError
from rawlab_mcp.gui_sync import _encode_request_json, save_preset, sync_photo_edit, sync_photo_edit_async


class GuiSyncRequestEncodingTests(unittest.TestCase):
    def test_encodes_valid_nested_json_values(self) -> None:
        encoded = _encode_request_json({
            "exposure": 0.25,
            "enabled": True,
            "count": 3,
            "name": "ok",
            "empty": None,
            "nested": [{"x": -1.5}, [0.0, 2]],
        })
        self.assertEqual(json.loads(encoded)["exposure"], 0.25)

    def test_rejects_nonfinite_values_and_keys(self) -> None:
        cases = (
            {"exposure": float("nan")},
            {"exposure": float("inf")},
            {"exposure": float("-inf")},
            {"nested": [1.0, {"deep": (0.0, float("inf"))}]},
            {"points": [[0.0, float("-inf")]]},
            {float("nan"): 1},
            {float("inf"): "x"},
        )
        for bad in cases:
            with self.subTest(bad=bad):
                with self.assertRaises(AdapterError) as ctx:
                    _encode_request_json(bad)
                self.assertEqual(ctx.exception.code, "invalid_argument")

    def test_rejects_circular_references_as_adapter_error_not_recursion_error(self) -> None:
        cyclic_dict: dict[str, object] = {}
        cyclic_dict["self"] = cyclic_dict
        cyclic_list: list[object] = []
        cyclic_list.append(cyclic_list)
        for bad in (cyclic_dict, {"items": cyclic_list}):
            with self.subTest(kind=type(bad).__name__):
                with self.assertRaises(AdapterError) as ctx:
                    _encode_request_json(bad)
                self.assertEqual(ctx.exception.code, "invalid_argument")

    def test_sync_and_preset_reject_nonfinite_and_cyclic_before_invoking_cli(self) -> None:
        calls: list[tuple[str, list[str]]] = []

        def fake_runner(cmd: str, args: list[str]) -> dict:
            calls.append((cmd, args))
            return {"ok": True, "result": {}}

        async def fake_async_runner(cmd: str, args: list[str]) -> dict:
            calls.append((cmd, args))
            return {"ok": True, "result": {}}

        cyclic: dict[str, object] = {}
        cyclic["loop"] = cyclic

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

            with self.assertRaises(AdapterError) as ctx4:
                sync_photo_edit(
                    data_dir=root,
                    photo_canonical=photo,
                    adjustments=cyclic,
                    is_raster=False,
                    cli_runner=fake_runner,
                )
            self.assertEqual(ctx4.exception.code, "invalid_argument")

        self.assertEqual(calls, [], "CLI must never be invoked on non-finite or circular payloads")


if __name__ == "__main__":
    unittest.main()
