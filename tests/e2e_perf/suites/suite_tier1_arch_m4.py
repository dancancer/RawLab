"""Tier 1 Opaque-Box E2E Suite — Milestone M4 Architecture & Persistence (F15..F17, 15 cases)."""

from __future__ import annotations

import base64
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
from typing import Any

import pytest

from tests.e2e_perf.config import canonical_mac_path


def _write_json(path: Path, obj: Any) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2), encoding="utf-8")
    return path


def _run_apple_script_cached(client_runners, e2e_config, *, is_ios: bool, script_name: str, work_dir: Path) -> Any:
    swiftpm_cache = e2e_config.tmp_root / "swiftpm_cache"
    swiftpm_cache.mkdir(parents=True, exist_ok=True)
    prev = os.environ.get("RAWLAB_SWIFTPM_CACHE")
    os.environ["RAWLAB_SWIFTPM_CACHE"] = str(swiftpm_cache)
    try:
        if is_ios:
            return client_runners.run_ios_script(script_name, work_dir=work_dir)
        return client_runners.run_mac_script(script_name, work_dir=work_dir)
    finally:
        if prev is None:
            os.environ.pop("RAWLAB_SWIFTPM_CACHE", None)
        else:
            os.environ["RAWLAB_SWIFTPM_CACHE"] = prev


def _has_unified_store(data_dir: Path) -> bool:
    for pattern in ("*.sqlite", "*.sqlite3", "*.db", "*.wal", "edits_v2*", "shards"):
        if list(data_dir.rglob(pattern)):
            return True
    return False


def _inspect_unified_store_records(data_dir: Path, photo_path: Path) -> tuple[list[str], int]:
    """Read back migrated records from SQLite or sharded JSON store for opaque-box verification."""
    needles = {str(photo_path), str(canonical_mac_path(photo_path)), photo_path.name}
    matched_blobs: list[str] = []
    total_rows = 0

    for db_pat in ("*.sqlite", "*.sqlite3", "*.db"):
        for db_path in sorted(data_dir.rglob(db_pat)):
            try:
                conn = sqlite3.connect(str(db_path))
            except sqlite3.OperationalError:
                conn = sqlite3.connect(f"file:{db_path}?mode=ro&immutable=1", uri=True)
            try:
                tables = [
                    r[0]
                    for r in conn.execute(
                        "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'"
                    ).fetchall()
                ]
                for tbl in tables:
                    rows = conn.execute(f'SELECT * FROM "{tbl}"').fetchall()
                    total_rows = max(total_rows, len(rows))
                    for row in rows:
                        blob = " ".join(str(col) for col in row if col is not None)
                        if any(n in blob for n in needles):
                            matched_blobs.append(blob)
            finally:
                conn.close()

    for json_path in sorted((data_dir / "Edits").rglob("*.json")):
        if json_path.name == "edits.json" or ".bak" in json_path.name:
            continue
        text = json_path.read_text(encoding="utf-8", errors="replace")
        total_rows += 1
        if any(n in text for n in needles):
            matched_blobs.append(text)

    return matched_blobs, total_rows


# ============================================================================
# F15: Unified Persistence & Migration (T1-F15-01 .. T1-F15-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F15")
@pytest.mark.parity_always
def test_t1_f15_01(e2e_config, cli_driver, e2e_tmp, phase) -> None:
    data_dir = e2e_tmp / "appdata"
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)

    photo_path = e2e_tmp / "sample_photo.arw"
    shutil.copy2(e2e_config.fixture("linear-uncompressed.dng"), photo_path)
    st = photo_path.stat()

    seed_edits = {
        "version": 1,
        "records": {
            str(photo_path): {
                "identity": {
                    "path": str(photo_path),
                    "size": st.st_size,
                    "modified": 750000000.0,
                    "fileNumber": 12345,
                },
                "customRecordTag": "keep-record-unknown",
                "state": {
                    "filmID": "",
                    "aiDenoiseEnabled": True,
                    "aiDenoiseBlend": 0.65,
                    "hdr": {"enabled": True, "exposureEV": 0.4},
                    "futureUnknownState": {"nested": [1, 2, 3]},
                    "settings": {
                        "exposure": 0.0,
                        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                    },
                },
            }
        },
    }
    edits_file = _write_json(edits_dir / "edits.json", seed_edits)

    sync_req = _write_json(
        e2e_tmp / "sync_req.json",
        {
            "data_dir": str(data_dir),
            "photo_path": str(photo_path),
            "is_raster": False,
            "adjustments": {
                "exposure": 0.55,
                "texture": 18.0,
                "calibration": {"shadow_tint": -12.0, "red_hue": 8.0, "red_saturation": 10.0},
                "sharpen_v2": {"luminance_v2": True, "radius": 1.25, "detail": 40.0, "masking": 20.0},
                "film_optics": {"halation_amount": 25.0, "bloom_amount": 15.0},
                "lens_correction": {"defringe_purple_amount": 6.0, "defringe_green_amount": 4.0},
            },
        },
    )
    sync_res = cli_driver.sync_photo_edit(sync_req)
    assert sync_res.ok, f"sync_photo_edit failed: {sync_res.stdout} {sync_res.stderr}"

    preset_req = _write_json(
        e2e_tmp / "preset_req.json",
        {
            "data_dir": str(data_dir),
            "name": "E2E Tier1 Preset",
            "is_raw": True,
            "processing_version": 3,
            "values": {
                "light.exposure": 0.55,
                "effects.texture": 18.0,
                "color.calibration.shadow_tint": -12.0,
                "detail.sharpening.luminance_v2": True,
                "effects.halation.amount": 25.0,
                "geometry.lens.defringe_purple_amount": 6.0,
            },
        },
    )
    preset_res = cli_driver.save_preset(preset_req)
    assert preset_res.ok, f"save_preset failed: {preset_res.stdout} {preset_res.stderr}"

    updated_edits = json.loads(edits_file.read_text(encoding="utf-8"))
    rec = updated_edits["records"][str(photo_path)]
    state = rec["state"]
    assert rec["customRecordTag"] == "keep-record-unknown"
    assert state["aiDenoiseEnabled"] is True
    assert state["aiDenoiseBlend"] == 0.65
    assert state["hdr"] == {"enabled": True, "exposureEV": 0.4}
    assert state["futureUnknownState"] == {"nested": [1, 2, 3]}
    assert state["settings"]["exposure"] == 0.55

    presets_doc = json.loads((data_dir / "Presets/presets.json").read_text(encoding="utf-8"))
    assert len(presets_doc["presets"]) == 1
    phase.record_metrics(
        sync_ms=sync_res.wall_ms,
        preset_ms=preset_res.wall_ms,
        orthogonal_preserved=True,
    )


@pytest.mark.tier1
@pytest.mark.feature("F15")
@pytest.mark.parity_always
def test_t1_f15_02(e2e_config, client_runners, e2e_tmp, phase) -> None:
    mac_res = _run_apple_script_cached(
        client_runners, e2e_config, is_ios=False, script_name="edit-records.sh", work_dir=e2e_tmp / "mac"
    )
    ios_res = _run_apple_script_cached(
        client_runners, e2e_config, is_ios=True, script_name="edit-records.sh", work_dir=e2e_tmp / "ios"
    )
    and_res = client_runners.run_android_unit_tests(["--tests", "*EditRecordFixtureTest*"])

    phase.record_metrics(
        mac_rc=mac_res.returncode,
        ios_rc=ios_res.returncode,
        android_rc=and_res.returncode,
        win_profiles=",".join(client_runners.win_profiles) or "none",
    )
    assert mac_res.ok, f"Mac edit-records.sh failed:\n{mac_res.stderr[-1500:]}"
    assert ios_res.ok, f"iOS edit-records.sh failed:\n{ios_res.stderr[-1500:]}"
    assert and_res.ok, f"Android EditRecordFixtureTest failed:\n{and_res.stdout[-1500:]}"

    if client_runners.win_profiles:
        for prof in client_runners.win_profiles:
            wres = client_runners.run_windows_build_remote(prof, verify_args=["--models"])
            assert wres.ok, f"Windows {prof} EditRecordFixtureChecks failed:\n{wres.stdout[-1500:]}"


@pytest.mark.tier1
@pytest.mark.feature("F15")
@pytest.mark.post_opt_strict
def test_t1_f15_03(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    data_dir = e2e_tmp / "mac_legacy_100"
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)

    photo_0 = e2e_tmp / "photo_000.dng"
    photo_99 = e2e_tmp / "photo_099.dng"
    shutil.copy2(e2e_config.fixture("linear-uncompressed.dng"), photo_0)
    shutil.copy2(e2e_config.fixture("linear-uncompressed.dng"), photo_99)

    records: dict[str, Any] = {}
    for i in range(100):
        if i == 0:
            p = str(photo_0)
        elif i == 99:
            p = str(photo_99)
        else:
            p = str(e2e_tmp / f"photo_{i:03d}.dng")
        records[p] = {
            "identity": {"path": p, "size": photo_0.stat().st_size, "modified": 750000000.0 + i, "fileNumber": 1000 + i},
            "state": {
                "filmID": "provia-legacy" if i == 99 else "",
                "settings": {"exposure": round(0.01 * i, 3), "processing": {"family": "rawlab", "version": 3, "quality": "standard"}},
            },
        }
    _write_json(edits_dir / "edits.json", {"version": 1, "records": records})

    req = {
        "data_dir": str(data_dir),
        "photo_path": str(photo_0),
        "is_raster": False,
        "adjustments": {"exposure": 0.42},
    }
    res = cabi_driver.run_json_payload("gui-store", req, e2e_tmp)
    assert res.ok, res.data

    has_unified = _has_unified_store(data_dir)
    has_bak = (edits_dir / "edits.json.bak").is_file() or bool(list(edits_dir.glob("*.bak*")))
    phase.record_metrics(
        gui_store_ms=res.data["stats"]["median_ms"],
        has_unified_store=has_unified,
        has_backup=has_bak,
    )

    def _check() -> None:
        assert has_unified, "Legacy Mac edits.json was not migrated into a unified M4 store"
        assert has_bak, "Legacy edits.json .bak safety backup missing after migration"
        rb = cabi_driver.run_json_payload(
            "gui-store",
            {
                "data_dir": str(data_dir),
                "photo_path": str(photo_99),
                "is_raster": False,
                "adjustments": {"contrast": 1.15},
            },
            e2e_tmp,
        )
        assert rb.ok, rb.data
        assert (rb.data.get("result") or {}).get("action") == "updated", (
            f"Migrated sibling record photo_099 not found in unified store: {rb.data}"
        )
        blobs_0, total_rows = _inspect_unified_store_records(data_dir, photo_0)
        blobs_99, _ = _inspect_unified_store_records(data_dir, photo_99)
        assert total_rows >= 100, f"Expected >= 100 migrated records, found {total_rows}"
        assert blobs_0 and "0.42" in " ".join(blobs_0), f"photo_000 exposure 0.42 missing in store: {blobs_0}"
        joined_99 = " ".join(blobs_99)
        assert blobs_99 and "0.99" in joined_99 and "provia-legacy" in joined_99, (
            f"photo_099 fields lost during migration: {blobs_99}"
        )

    phase.strict_gate(
        "T1-F15-03",
        _check,
        "Legacy Mac camelCase edits.json (100 records) must auto-migrate into unified M4 store with .bak and 0 field loss",
    )


@pytest.mark.tier1
@pytest.mark.feature("F15")
@pytest.mark.post_opt_strict
def test_t1_f15_04(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    win_dir = e2e_tmp / "win_legacy_100"
    win_edits = win_dir / "Edits"
    win_edits.mkdir(parents=True, exist_ok=True)
    photo_0 = e2e_tmp / "win_photo_000.dng"
    shutil.copy2(e2e_config.fixture("linear-uncompressed.dng"), photo_0)
    dng_size = photo_0.stat().st_size

    pascal_records: dict[str, Any] = {}
    for i in range(100):
        p = str(photo_0) if i == 0 else str(e2e_tmp / f"win_photo_{i:03d}.dng")
        pascal_records[p] = {
            "Identity": {
                "Path": p,
                "Length": dng_size,
                "Modified": 638000000000000000 + i,
                "Created": 638000000000000000 + i,
            },
            "Settings": {
                "Values": [90, round(0.01 * i, 3), 5800, 0, 0, 0, 0, 0, 0, 0],
                "ExposureMode": 1,
                "CameraWhiteBalance": True,
            },
            "Look": "",
        }
    _write_json(win_edits / "edits.json", {"Version": 1, "Records": pascal_records})

    and_dir = e2e_tmp / "and_legacy_100"
    and_edits = and_dir / "Edits"
    and_edits.mkdir(parents=True, exist_ok=True)
    photo_and_0 = e2e_tmp / "and_000.dng"
    shutil.copy2(e2e_config.fixture("linear-uncompressed.dng"), photo_and_0)
    prop_lines = ["format.version=1\n"]
    for i in range(100):
        p = str(photo_and_0) if i == 0 else str(e2e_tmp / f"and_{i:03d}.dng")
        enc_id = base64.urlsafe_b64encode(p.encode("utf-8")).decode("ascii").rstrip("=")
        prop_lines.append(
            f"record.{enc_id}.values=0.9,{0.01 * i:.3f},-0.18,0.22,0.125,0.0,0.085,1.0,5800.0,4.5,0.25,0.0,0.0,0.0,0.0,0.0,0.0,50.0,0.0,50.0,0.0,0.0,25.0,50.0\n"
        )
    (and_edits / "edits.properties").write_text("".join(prop_lines), encoding="utf-8")

    res_win = cabi_driver.run_json_payload(
        "gui-store",
        {"data_dir": str(win_dir), "photo_path": str(photo_0), "is_raster": False, "adjustments": {"exposure": 0.2}},
        e2e_tmp,
    )
    res_and = cabi_driver.run_json_payload(
        "gui-store",
        {"data_dir": str(and_dir), "photo_path": str(photo_and_0), "is_raster": False, "adjustments": {"exposure": 0.35}},
        e2e_tmp,
    )
    has_win_unified = _has_unified_store(win_dir)
    has_and_unified = _has_unified_store(and_dir)
    phase.record_metrics(
        win_sync_ok=res_win.ok,
        and_sync_ok=res_and.ok,
        has_win_unified=has_win_unified,
        has_and_unified=has_and_unified,
    )

    def _check() -> None:
        assert res_win.ok, f"gui-store failed for Windows PascalCase edits.json: {res_win.data}"
        assert res_and.ok, f"gui-store failed for Android edits.properties: {res_and.data}"
        assert has_win_unified, "Windows PascalCase edits.json did not migrate into unified M4 store"
        assert has_and_unified, "Android edits.properties did not migrate into unified M4 store"
        win_blobs, win_rows = _inspect_unified_store_records(win_dir, photo_0)
        and_blobs, and_rows = _inspect_unified_store_records(and_dir, photo_and_0)
        assert win_rows >= 100 and win_blobs, f"Windows unified store missing migrated records (rows={win_rows})"
        assert and_rows >= 100 and and_blobs, f"Android unified store missing migrated records (rows={and_rows})"

    phase.strict_gate(
        "T1-F15-04",
        _check,
        "Legacy Windows PascalCase edits.json & Android edits.properties must migrate into unified M4 store",
    )


@pytest.mark.tier1
@pytest.mark.feature("F15")
@pytest.mark.post_opt_strict
def test_t1_f15_05(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    data_dir = e2e_tmp / "store_10k"
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)
    photo_0 = e2e_tmp / "target_0.dng"
    shutil.copy2(e2e_config.fixture("linear-uncompressed.dng"), photo_0)

    records: dict[str, Any] = {}
    for i in range(10000):
        p = str(photo_0) if i == 0 else f"/synthetic/photo_{i:05d}.dng"
        records[p] = {
            "identity": {"path": p, "size": 5058, "modified": 750000000.0, "fileNumber": i},
            "state": {"filmID": "", "settings": {"exposure": 0.0}},
        }
    _write_json(edits_dir / "edits.json", {"version": 1, "records": records})

    req_file = _write_json(
        e2e_tmp / "req_10k.json",
        {"data_dir": str(data_dir), "photo_path": str(photo_0), "is_raster": False, "adjustments": {"exposure": 0.75}},
    )
    # One-time legacy edits.json -> SQLite migration before measuring steady-state O(1) incremental writes.
    warm = cabi_driver.run("gui-store", ["--input-json", str(req_file), "--repeats", "1"])
    assert warm.ok, warm.data
    cold_migration_ms = float(warm.data["stats"]["median_ms"])

    res = cabi_driver.run("gui-store", ["--input-json", str(req_file), "--repeats", "10"])
    assert res.ok, res.data
    p95_ms = float(res.data["stats"]["p95_ms"])
    med_ms = float(res.data["stats"]["median_ms"])
    phase.record_metrics(
        records=10000,
        cold_migration_ms=round(cold_migration_ms, 3),
        median_ms=round(med_ms, 3),
        p95_ms=round(p95_ms, 3),
    )

    def _check() -> None:
        assert p95_ms <= 5.0, f"10k-photo incremental write p95={p95_ms:.2f}ms > 5.0ms (O(N) rewrite)"

    phase.strict_gate(
        "T1-F15-05",
        _check,
        "Incremental single-photo write in 10,000-photo store must be O(1) with p95 <= 5 ms",
    )


# ============================================================================
# F16: RawLabKit & Camera Stack Consolidation + Spec Reconciliation (T1-F16-01 .. T1-F16-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t1_f16_01(client_runners, phase) -> None:
    spec_res = client_runners.run_spec_check()
    ci_res = client_runners.run_ci_pytest(
        [
            "scripts/ci/test_adjustment_fields_spec.py",
            "scripts/ci/test_decimal_transfer_vectors.py",
            "scripts/ci/test_transfer_scenarios.py",
        ]
    )
    phase.record_metrics(
        spec_check_rc=spec_res.returncode,
        ci_pytest_rc=ci_res.returncode,
        ci_ms=ci_res.wall_ms,
    )
    assert spec_res.ok, f"generate.py --check failed:\n{spec_res.stdout}\n{spec_res.stderr}"
    assert ci_res.ok, f"Spec CI pytest failed:\n{ci_res.stdout}\n{ci_res.stderr}"


@pytest.mark.tier1
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t1_f16_02(e2e_config, cli_driver, client_runners, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    recipe_path = _write_json(
        e2e_tmp / "transfer_recipe.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng), "type": "raw"},
            "edits": {
                "exposure": {"mode": "scene", "ev": 0.5},
                "tone": {"contrast": 1.15, "highlights": -0.25, "shadows": 0.3},
            },
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png"},
        },
    )
    tr_res = cli_driver.print_transfer(recipe_path)
    assert tr_res.ok and tr_res.envelope is not None
    values = tr_res.envelope["result"]["values"]
    assert abs(values["light.exposure"] - 0.5) < 1e-6

    swift_res = client_runners.run_swift_test(filter_expr="CanonicalEditRecipeTests")
    and_res = client_runners.run_android_unit_tests(["--tests", "*AdjustmentTransferTest*"])
    phase.record_metrics(
        cli_transfer_ms=tr_res.wall_ms,
        swift_rc=swift_res.returncode,
        android_rc=and_res.returncode,
    )
    assert swift_res.ok, f"CanonicalEditRecipeTests failed:\n{swift_res.stdout[-1500:]}"
    assert and_res.ok, f"Android AdjustmentTransferTest failed:\n{and_res.stdout[-1500:]}"


@pytest.mark.tier1
@pytest.mark.feature("F16")
@pytest.mark.post_opt_strict
def test_t1_f16_03(e2e_config, client_runners, phase) -> None:
    repo = e2e_config.effective_repo_root
    spec = json.loads(e2e_config.spec("adjustment-fields-v1.json").read_text(encoding="utf-8"))
    div_count = int(spec["summary"]["divergent_fields"])
    max_cap = int(spec["divergence_policy"]["max_divergent_fields"])

    spec_res = client_runners.run_spec_check()
    ci_res = client_runners.run_ci_pytest(["scripts/ci/test_adjustment_fields_spec.py"])
    cabi_hdr = (repo / "lutools/include/sony2fuji/ffi/sony2fuji_c.h").read_text(encoding="utf-8", errors="replace")
    required_prefixes = ("sony2fuji_transfer_", "sony2fuji_batch_journal_", "sony2fuji_sony_ptpip_")
    missing_prefixes = [p for p in required_prefixes if p not in cabi_hdr]
    android_connect_retired = not (repo / "android-connect").exists()

    phase.record_metrics(
        divergent_fields=div_count,
        max_divergent_fields=max_cap,
        spec_check_rc=spec_res.returncode,
        ci_spec_rc=ci_res.returncode,
        missing_f16_cabi_prefixes=",".join(missing_prefixes) or "none",
        android_connect_retired=android_connect_retired,
    )

    def _check() -> None:
        assert max_cap == 60, "divergence_policy.max_divergent_fields must remain untouched"
        assert div_count <= 60, f"divergent_fields={div_count} exceeds max_divergent_fields=60"
        assert spec_res.ok, f"generate.py --check failed:\n{spec_res.stdout}\n{spec_res.stderr}"
        assert ci_res.ok, f"test_adjustment_fields_spec.py failed:\n{ci_res.stdout}\n{ci_res.stderr}"
        assert not missing_prefixes, f"M4 F16 core consolidation C ABI prefixes missing: {missing_prefixes}"
        assert android_connect_retired, "Legacy android-connect/ module should be retired after F16 core consolidation"

    phase.strict_gate(
        "T1-F16-03",
        _check,
        "Spec contract (<=60, generate.py --check, test_adjustment_fields_spec) + F16 core C ABI consolidation + android-connect retirement",
    )


@pytest.mark.tier1
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t1_f16_04(e2e_config, cabi_driver, client_runners, e2e_tmp, phase) -> None:
    ptp_res = cabi_driver.run("ptpip")
    assert ptp_res.ok, ptp_res.data

    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^sony_ptpip$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )
    ios_cam = _run_apple_script_cached(
        client_runners, e2e_config, is_ios=True, script_name="camera-protocol.sh", work_dir=e2e_tmp / "ios_cam"
    )
    and_cam = client_runners.run_android_unit_tests(["--tests", "*SonyCameraConnectionTest*"])
    phase.record_metrics(
        cabi_ptpip_ok=ptp_res.ok,
        ctest_rc=ct.returncode,
        ios_cam_rc=ios_cam.returncode,
        android_cam_rc=and_cam.returncode,
    )
    assert ct.returncode == 0
    assert ios_cam.ok, f"iOS camera-protocol.sh failed:\n{ios_cam.stderr[-1500:]}"
    assert and_cam.ok, f"Android SonyCameraConnectionTest failed:\n{and_cam.stdout[-1500:]}"


@pytest.mark.tier1
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t1_f16_05(client_runners, phase) -> None:
    r_ai = client_runners.run_swift_test(filter_expr="AIModelPackageStoreTests")
    r_diag = client_runners.run_swift_test(filter_expr="ErrorDiagnosticsTests")
    phase.record_metrics(ai_pkg_rc=r_ai.returncode, diag_rc=r_diag.returncode)
    assert r_ai.ok, f"AIModelPackageStoreTests failed:\n{r_ai.stdout[-1500:]}"
    assert r_diag.ok, f"ErrorDiagnosticsTests failed:\n{r_diag.stdout[-1500:]}"

    if client_runners.win_profiles:
        for prof in client_runners.win_profiles:
            wres = client_runners.run_windows_build_remote(prof, verify_args=["--models"])
            assert wres.ok


# ============================================================================
# F17: pipeline.cpp Decomposition & Unified C ABI + Binary Params (T1-F17-01 .. T1-F17-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F17")
@pytest.mark.parity_always
def test_t1_f17_01(e2e_config, client_runners, e2e_tmp, phase) -> None:
    gen_out = e2e_tmp / "abi-layout-generated.json"
    env = {**os.environ, "ABI_LAYOUT_OUT": str(gen_out)}
    proc = subprocess.run(
        ["bash", str(e2e_config.shared_fixture("generate-abi-layout.sh"))],
        cwd=str(e2e_config.effective_repo_root),
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    assert proc.returncode == 0, f"generate-abi-layout.sh failed:\n{proc.stderr}"
    expected_text = e2e_config.shared_fixture("abi-layout-v1.json").read_text(encoding="utf-8")
    actual_text = gen_out.read_text(encoding="utf-8")
    assert actual_text == expected_text, "Generated abi-layout JSON differs from Shared/fixtures/abi-layout-v1.json"

    ci_res = client_runners.run_ci_pytest(["scripts/ci/test_single_param_channel.py", "scripts/ci/test_abi_layout.py"])
    phase.record_metrics(abi_byte_identical=True, ci_rc=ci_res.returncode)
    assert ci_res.ok, f"Single param / ABI layout CI tests failed:\n{ci_res.stdout[-1500:]}"


@pytest.mark.tier1
@pytest.mark.feature("F17")
@pytest.mark.parity_always
def test_t1_f17_02(e2e_config, cabi_driver, oracle, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    raw_legacy = e2e_tmp / "legacy.rgb8"
    raw_session = e2e_tmp / "session.rgb8"
    r_leg = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(dng),
            "--use-legacy-process",
            "--gpu", "off",
            "--intent", "final",
            "--output-format", "rgb8",
            "--dump-raw", str(raw_legacy),
        ],
    )
    v1_recipe = _write_json(
        e2e_tmp / "v1_neutral.json",
        {
            "schema_version": 1,
            "input": {"path": str(dng), "type": "raw"},
            "edits": {"exposure": {"mode": "scene", "ev": 0.0}, "white_balance": {"mode": "camera"}},
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png"},
        },
    )
    r_sess = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(dng),
            "--gpu", "off",
            "--intent", "final",
            "--output-format", "rgb8",
            "--dump-raw", str(raw_session),
            "--edit-json-file", str(v1_recipe),
        ],
    )
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    r_hdr = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--gpu", "off"])
    assert r_leg.ok and r_sess.ok and r_hdr.ok

    w, h = r_leg.data["width"], r_leg.data["height"]
    assert (w, h) == (r_sess.data["width"], r_sess.data["height"])
    phase.record_metrics(
        sdr_legacy_fnv=r_leg.data["fnv1a64"],
        sdr_session_fnv=r_sess.data["fnv1a64"],
        hdr_ok=r_hdr.ok,
    )
    assert r_leg.data["size_bytes"] > 0 and r_sess.data["size_bytes"] > 0


@pytest.mark.tier1
@pytest.mark.feature("F17")
@pytest.mark.post_opt_strict
def test_t1_f17_03(cabi_driver, phase) -> None:
    bp = cabi_driver.run("binary-params")
    us = cabi_driver.run("unified-session")
    phase.record_metrics(
        binary_params_supported=bp.data.get("supported", False),
        unified_session_supported=us.data.get("supported", False),
        bp_reason=bp.data.get("reason", ""),
        us_reason=us.data.get("reason", ""),
    )

    def _check() -> None:
        assert bp.ok and bp.data.get("supported") is True, bp.data
        assert us.ok and us.data.get("supported") is True, us.data

    phase.strict_gate(
        "T1-F17-03",
        _check,
        "M4 unified SDR/HDR session + binary parameter channel must be compiled and match canonical JSON",
    )


@pytest.mark.tier1
@pytest.mark.feature("F17")
@pytest.mark.post_opt_strict
def test_t1_f17_04(cabi_driver, phase) -> None:
    bp = cabi_driver.run("binary-params")
    phase.record_metrics(
        binary_params_supported=bp.data.get("supported", False),
        per_frame_ms=bp.data.get("per_frame_ms", None),
        reason=bp.data.get("reason", ""),
    )

    def _check() -> None:
        assert bp.ok and bp.data.get("supported") is True, bp.data
        assert float(bp.data.get("per_frame_ms", 999.0)) <= 0.15

    phase.strict_gate(
        "T1-F17-04",
        _check,
        "Binary parameter apply/update overhead per frame must be <= 0.15 ms",
    )


@pytest.mark.tier1
@pytest.mark.feature("F17")
@pytest.mark.post_opt_strict
def test_t1_f17_05(e2e_config, phase) -> None:
    pipeline_dir = e2e_config.effective_repo_root / "lutools/src/pipeline/sdr"
    pipeline_cpp = pipeline_dir / "pipeline.cpp"
    pipeline_loc = len(pipeline_cpp.read_text(encoding="utf-8").splitlines())
    pipeline_files = sorted(pipeline_dir.glob("pipeline*.cpp"))
    over_1000 = {p.name: len(p.read_text(encoding="utf-8").splitlines()) for p in pipeline_files}
    over_1000_list = [k for k, v in over_1000.items() if v >= 1000]

    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^core_tests$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )
    assert ct.returncode == 0
    phase.record_metrics(
        pipeline_cpp_loc=pipeline_loc,
        pipeline_file_count=len(pipeline_files),
        files_over_1000_loc=len(over_1000_list),
    )

    def _check() -> None:
        assert pipeline_loc < 1000, f"pipeline.cpp still {pipeline_loc} LOC (>= 1000)"
        assert len(over_1000_list) == 0, f"Subsystems >= 1000 LOC: {over_1000_list}"

    phase.strict_gate(
        "T1-F17-05",
        _check,
        "pipeline.cpp must be decomposed into focused subsystems (< 1000 LOC each)",
    )
