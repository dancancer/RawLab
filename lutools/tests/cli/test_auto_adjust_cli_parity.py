#!/usr/bin/env python3
"""Verify that the auto-adjust C ABI produces the exact same edits as `sony2fuji --auto-adjust`."""

import argparse
import json
import pathlib
import subprocess
import sys


def run_cli_auto_adjust(cli: str, image: pathlib.Path, scene: str) -> dict:
    cmd = [cli, "--auto-adjust", str(image), "--json"]
    if scene != "auto":
        cmd.extend(["--scene", scene])
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", timeout=120)
    if proc.returncode != 0:
        raise AssertionError(f"CLI failed for {image} ({scene}): rc={proc.returncode} stderr={proc.stderr}")
    envelope = json.loads(proc.stdout)
    if not envelope.get("ok"):
        raise AssertionError(f"CLI returned error for {image}: {envelope}")
    return envelope["result"]


def run_abi_auto_adjust(abi_tool: str, image: pathlib.Path, scene: str) -> dict:
    proc = subprocess.run(
        [abi_tool, "--dump-json", str(image), scene],
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=120,
    )
    if proc.returncode != 0:
        raise AssertionError(f"C ABI tool failed for {image} ({scene}): rc={proc.returncode} stderr={proc.stderr}")
    return json.loads(proc.stdout)


def check_parity(image: pathlib.Path, scene: str, cli: str, abi_tool: str) -> None:
    cli_result = run_cli_auto_adjust(cli, image, scene)
    abi_result = run_abi_auto_adjust(abi_tool, image, scene)
    edits = cli_result["edits"]

    cli_ev = round(float(edits.get("exposure", {}).get("ev", 0.0)), 2)
    abi_ev = round(float(abi_result["exposure_ev"]), 2)
    assert cli_ev == abi_ev, f"{image.name} ({scene}) exposure mismatch: cli={cli_ev} abi={abi_ev}"

    wb_edit = edits.get("white_balance")
    abi_wb = abi_result["white_balance"]
    if abi_wb == "temperature":
        assert wb_edit and wb_edit["mode"] == "temperature", f"{image.name}: expected temperature WB, got {wb_edit}"
        assert wb_edit["temperature_kelvin"] == round(abi_result["temperature"]), (wb_edit, abi_result)
        assert wb_edit["tint"] == round(abi_result["tint"]), (wb_edit, abi_result)
    elif abi_wb == "relative":
        abi_temp = round(abi_result["temperature"])
        abi_tint = round(abi_result["tint"])
        if abi_temp != 6500 or abi_tint != 0:
            assert wb_edit and wb_edit["mode"] == "relative", f"{image.name}: expected relative WB, got {wb_edit}"
            assert wb_edit["relative_temperature"] == abi_temp, (wb_edit, abi_result)
            assert wb_edit["relative_tint"] == abi_tint, (wb_edit, abi_result)
        else:
            assert wb_edit is None, f"{image.name}: expected unchanged WB, got {wb_edit}"
    else:
        assert wb_edit is None, f"{image.name}: expected no WB edit for {abi_wb}, got {wb_edit}"

    tone = edits.get("tone", {})
    cli_contrast = round(float(tone.get("contrast", 1.0)) - 1.0, 2)
    abi_contrast = round(float(abi_result["contrast"]), 2)
    assert cli_contrast == abi_contrast, f"{image.name} contrast mismatch: cli={cli_contrast} abi={abi_contrast}"

    # 配方 tone.highlights 取反存储，C ABI 输出界面方向（负值压暗）。
    cli_highlights_ui = round(-float(tone.get("highlights", 0.0)), 2)
    abi_highlights_ui = round(float(abi_result["highlights"]), 2)
    assert cli_highlights_ui == abi_highlights_ui, (
        f"{image.name} highlights mismatch: cli={cli_highlights_ui} abi={abi_highlights_ui}"
    )

    for key in ("shadows", "black_point", "white_point"):
        cli_val = round(float(tone.get(key, 0.0)), 2)
        abi_val = round(float(abi_result[key]), 2)
        assert cli_val == abi_val, f"{image.name} {key} mismatch: cli={cli_val} abi={abi_val}"

    cli_vibrance = round(float(edits.get("color", {}).get("vibrance", 0.0)), 2)
    abi_vibrance = round(float(abi_result["vibrance"]), 2)
    assert cli_vibrance == abi_vibrance, f"{image.name} vibrance mismatch: cli={cli_vibrance} abi={abi_vibrance}"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", required=True)
    parser.add_argument("--abi-tool", required=True)
    parser.add_argument("--fixtures", required=True)
    args = parser.parse_args()

    fixtures = pathlib.Path(args.fixtures)
    cases = [
        (fixtures / "bayer-demosaic.dng", "auto"),
        (fixtures / "bayer-demosaic.dng", "stage"),
        (fixtures / "linear-uncompressed.dng", "auto"),
        (fixtures / "golden-raster.png", "auto"),
        (fixtures / "golden-raster.png", "sunset"),
    ]
    for image, scene in cases:
        check_parity(image, scene, args.cli, args.abi_tool)
    print(f"auto adjust CLI/ABI parity passed ({len(cases)} cases)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
