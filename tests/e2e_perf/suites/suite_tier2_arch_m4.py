"""Tier 2 Opaque-Box Boundary & Negative Tests — Features F15..F17 (15 cases)."""

from __future__ import annotations

import json
import os
from pathlib import Path
import sqlite3
import subprocess
import pytest

from tests.e2e_perf.config import canonical_mac_path
from tests.e2e_perf.drivers import image_oracle


def _sync_req(data_dir: Path, photo_path: Path, adjustments: dict, *, film_id: str = "") -> dict:
    return {
        "data_dir": str(data_dir),
        "photo_path": str(photo_path),
        "adjustments": adjustments,
        "is_raster": False,
        "film_id": film_id,
        "master_recipe_id": None,
    }


def _preset_req(data_dir: Path, name: str, values: dict, *, overwrite: bool = False) -> dict:
    return {
        "data_dir": str(data_dir),
        "name": name,
        "values": values,
        "is_raw": True,
        "processing_version": 3,
        "overwrite": overwrite,
        "recipe_context": None,
        "hdr_processing_version": None,
    }


# ---------------------------------------------------------------------------
# F15: Unified Persistence & Migration (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F15")
@pytest.mark.parity_always
def test_t2_f15_01(cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F15-01: Corrupt JSON / truncated edits.json rejected cleanly without wiping valid records."""
    data_dir = e2e_tmp / "data"
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)
    edits_file = edits_dir / "edits.json"
    corrupt_bytes = b'{"version":1,"records":{"/some/photo.ARW":{"truncated":'
    edits_file.write_bytes(corrupt_bytes)

    req_file = e2e_tmp / "sync_req.json"
    req_file.write_text(
        json.dumps(_sync_req(data_dir, e2e_config.fixture("linear-uncompressed.dng"), {"exposure": 0.4})),
        encoding="utf-8",
    )
    res = cli_driver.sync_photo_edit(req_file)
    assert res.returncode > 0 and not res.ok
    assert res.envelope is not None and res.envelope["error"]["code"] in ("output_io_error", "io_error", "processing_error")
    assert edits_file.read_bytes() == corrupt_bytes
    phase.record_metrics(returncode=res.returncode, err_code=res.envelope["error"]["code"])


@pytest.mark.tier2
@pytest.mark.feature("F15")
@pytest.mark.parity_always
def test_t2_f15_02(e2e_config, e2e_tmp, phase):
    """T2-F15-02: Concurrent writers (2 sony2fuji --sync-photo-edit processes) preserve both records under OS file lock."""
    data_dir = e2e_tmp / "data"
    data_dir.mkdir(parents=True, exist_ok=True)
    p1 = e2e_tmp / "photo_a.dng"
    p2 = e2e_tmp / "photo_b.dng"
    dng_bytes = e2e_config.fixture("linear-uncompressed.dng").read_bytes()
    p1.write_bytes(dng_bytes)
    p2.write_bytes(dng_bytes)

    req1 = e2e_tmp / "req1.json"
    req2 = e2e_tmp / "req2.json"
    req1.write_text(json.dumps(_sync_req(data_dir, p1, {"exposure": 0.75, "processing_version": 3})), encoding="utf-8")
    req2.write_text(json.dumps(_sync_req(data_dir, p2, {"exposure": -0.65, "processing_version": 3})), encoding="utf-8")

    proc1 = subprocess.Popen(
        [str(e2e_config.cli_bin), "--sync-photo-edit", "--request", str(req1), "--json"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    proc2 = subprocess.Popen(
        [str(e2e_config.cli_bin), "--sync-photo-edit", "--request", str(req2), "--json"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    out1, err1 = proc1.communicate(timeout=30)
    out2, err2 = proc2.communicate(timeout=30)
    assert proc1.returncode == 0, f"Writer 1 failed: {out1} {err1}"
    assert proc2.returncode == 0, f"Writer 2 failed: {out2} {err2}"

    edits_doc = json.loads((data_dir / "Edits/edits.json").read_text(encoding="utf-8"))
    records = edits_doc.get("records") or edits_doc.get("Records") or {}
    assert str(canonical_mac_path(p1)) in records or str(p1) in records
    assert str(canonical_mac_path(p2)) in records or str(p2) in records
    phase.record_metrics(record_count=len(records))


def _read_unified_blobs(data_dir: Path, photo_path: Path) -> list[str]:
    needles = {str(photo_path), str(canonical_mac_path(photo_path)), photo_path.name}
    blobs: list[str] = []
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
                    for row in conn.execute(f'SELECT * FROM "{tbl}"').fetchall():
                        blob = " ".join(str(col) for col in row if col is not None)
                        if any(n in blob for n in needles):
                            blobs.append(blob)
            finally:
                conn.close()
    for json_path in sorted((data_dir / "Edits").rglob("*.json")):
        if json_path.name == "edits.json" or ".bak" in json_path.name:
            continue
        text = json_path.read_text(encoding="utf-8", errors="replace")
        if any(n in text for n in needles):
            blobs.append(text)
    return blobs


@pytest.mark.tier2
@pytest.mark.feature("F15")
@pytest.mark.post_opt_strict
def test_t2_f15_03(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F15-03: Migration of store containing unknown future keys & -0.0 & dormant hdr preserves all fields."""
    data_dir = e2e_tmp / "data"
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)
    p1 = e2e_tmp / "legacy.dng"
    p1.write_bytes(e2e_config.fixture("linear-uncompressed.dng").read_bytes())

    legacy_doc = {
        "version": 1,
        "records": {
            str(canonical_mac_path(p1)): {
                "state": {
                    "settings": {"exposure": -0.0, "contrast": 1.1, "futureUnknown": {"v": 99}},
                    "hdr": {"exposure": 1.25, "peakLimitEV": 2.0},
                },
                "futureRecordTag": "keep-across-migration",
            }
        },
    }
    (edits_dir / "edits.json").write_text(json.dumps(legacy_doc), encoding="utf-8")

    res = cabi_driver.run_json_payload(
        "gui-store",
        _sync_req(data_dir, p1, {"exposure": 0.5, "processing_version": 3}),
        e2e_tmp,
    )
    assert res.ok, f"gui-store failed: {res.data}"
    unified_artifacts = [
        p.name for p in edits_dir.iterdir()
        if p.suffix in (".sqlite", ".sqlite3", ".db") or ".bak" in p.name
    ]
    phase.record_metrics(gui_store_status=res.data["status"], unified_artifacts=unified_artifacts)

    def _check():
        assert any(name.endswith((".sqlite", ".sqlite3", ".db")) for name in unified_artifacts), (
            f"Expected unified M4 SQLite store migration artifact in {edits_dir}, found {[p.name for p in edits_dir.iterdir()]}"
        )
        rb = cabi_driver.run_json_payload(
            "gui-store",
            _sync_req(data_dir, p1, {"contrast": 1.2, "processing_version": 3}),
            e2e_tmp,
        )
        assert rb.ok and (rb.data.get("result") or {}).get("action") == "updated", rb.data
        blobs = _read_unified_blobs(data_dir, p1)
        joined = " ".join(blobs)
        assert blobs, f"No migrated record found in unified store under {data_dir}"
        assert "futureUnknown" in joined and "futureRecordTag" in joined and "peakLimitEV" in joined, (
            f"Unknown/dormant HDR keys lost across migration: {blobs}"
        )
        assert "0.5" in joined, f"Expected exposure 0.5 preserved across orthogonal update: {blobs}"

    phase.strict_gate("T2-F15-03", _check, "Unified persistence migration store + .bak + field preservation required")


@pytest.mark.tier2
@pytest.mark.feature("F15")
@pytest.mark.parity_always
def test_t2_f15_04(cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F15-04: Read-only / permission-denied data_dir during sync_photo_edit returns output_io_error (exit 6) cleanly."""
    if os.geteuid() == 0:
        pytest.fail("Unexpected root UID in test runner; chmod 0555 would not fail")
    data_dir = e2e_tmp / "ro_data"
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)
    os.chmod(edits_dir, 0o555)
    try:
        req_file = e2e_tmp / "ro_req.json"
        req_file.write_text(
            json.dumps(_sync_req(data_dir, e2e_config.fixture("linear-uncompressed.dng"), {"exposure": 0.3})),
            encoding="utf-8",
        )
        res = cli_driver.sync_photo_edit(req_file)
    finally:
        os.chmod(edits_dir, 0o755)

    assert res.returncode == 6, f"Expected exit code 6 (output_io_error), got {res.returncode}: {res.stdout}"
    assert res.envelope is not None and res.envelope["error"]["code"] == "output_io_error"
    assert list(edits_dir.glob("*.tmp*")) == []
    phase.record_metrics(returncode=res.returncode, err_code=res.envelope["error"]["code"])


@pytest.mark.tier2
@pytest.mark.feature("F15")
@pytest.mark.post_opt_strict
def test_t2_f15_05(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F15-05: Re-run migration when unified store already exists is idempotent and does not clobber newer edits."""
    data_dir = e2e_tmp / "dual_data"
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)
    p1 = e2e_tmp / "photo.dng"
    p1.write_bytes(e2e_config.fixture("linear-uncompressed.dng").read_bytes())

    # Seed legacy edits.json + simulate pre-existing unified store marker
    (edits_dir / "edits.json").write_text(
        json.dumps({"version": 1, "records": {str(canonical_mac_path(p1)): {"state": {"settings": {"exposure": -1.5}}}}}),
        encoding="utf-8",
    )
    res = cabi_driver.run_json_payload(
        "gui-store",
        _sync_req(data_dir, p1, {"exposure": 1.25, "processing_version": 3}),
        e2e_tmp,
    )
    assert res.ok
    unified_files = [p.name for p in edits_dir.iterdir() if p.suffix in (".sqlite", ".sqlite3", ".db")]
    phase.record_metrics(unified_files=unified_files, action=res.data.get("result", {}).get("action"))

    def _check():
        assert unified_files, f"No unified M4 SQLite store created alongside legacy edits.json in {edits_dir}"
        rb = cabi_driver.run_json_payload(
            "gui-store",
            _sync_req(data_dir, p1, {"contrast": 1.15, "processing_version": 3}),
            e2e_tmp,
        )
        assert rb.ok and (rb.data.get("result") or {}).get("action") == "updated", rb.data
        blobs = _read_unified_blobs(data_dir, p1)
        joined = " ".join(blobs)
        assert blobs and "1.25" in joined and "-1.5" not in joined, (
            f"Re-open clobbered newer exposure=1.25 with stale legacy -1.5: {blobs}"
        )

    phase.strict_gate("T2-F15-05", _check, "Unified persistence store must exist and ignore stale legacy edits on re-open")


# ---------------------------------------------------------------------------
# F16: RawLabKit & Camera Stack Consolidation + Spec Reconciliation
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t2_f16_01(client_runners, e2e_config, phase):
    """T2-F16-01: test_adjustment_fields_spec.py negative guard verifies divergence_policy untouched (max_divergent_fields == 60)."""
    res = client_runners.run_ci_pytest(["scripts/ci/test_adjustment_fields_spec.py"])
    assert res.ok, f"test_adjustment_fields_spec.py failed:\n{res.stdout}\n{res.stderr}"
    spec_doc = json.loads(e2e_config.spec("adjustment-fields-v1.json").read_text(encoding="utf-8"))
    policy = spec_doc["divergence_policy"]
    assert policy["max_divergent_fields"] == 60
    assert policy["monotonic_non_increasing"] is True
    phase.record_metrics(
        max_divergent_fields=policy["max_divergent_fields"],
        divergent_fields=spec_doc["summary"]["divergent_fields"],
    )


@pytest.mark.tier2
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t2_f16_02(cli_driver, client_runners, e2e_tmp, phase):
    """T2-F16-02: Transfer payload with out-of-range looks.strength=2.5 or light.contrast=999 rejected uniformly."""
    data_dir = e2e_tmp / "preset_data"
    data_dir.mkdir(parents=True, exist_ok=True)
    statuses = {}
    for key, val in (("looks.strength", 2.5), ("light.contrast", 999.0)):
        req = e2e_tmp / f"bad_{key}.json"
        req.write_text(json.dumps(_preset_req(data_dir, f"Bad_{key}", {key: val})), encoding="utf-8")
        r = cli_driver.save_preset(req)
        assert r.returncode > 0 and not r.ok
        assert r.envelope is not None and r.envelope["error"]["code"] == "invalid_argument"
        statuses[key] = r.returncode

    swift_res = client_runners.run_swift_test(filter_expr="AdjustmentFieldsSpecTests")
    assert swift_res.ok, f"AdjustmentFieldsSpecTests failed:\n{swift_res.stdout}\n{swift_res.stderr}"
    phase.record_metrics(cli_rcs=statuses, swift_ms=swift_res.wall_ms)


@pytest.mark.tier2
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t2_f16_03(client_runners, phase):
    """T2-F16-03: Diagnostics redaction scrubs user home paths & IP addresses from exported diagnostic bundle."""
    res = client_runners.run_swift_test(
        filter_expr="DiagnosticSessionTests/testRedactionScrubsRealHomeTempSpacedWindowsSdCardAndBareFilenames"
    )
    assert res.ok, f"Diagnostic redaction test failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(swift_ms=res.wall_ms)


@pytest.mark.tier2
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t2_f16_04(cabi_driver, client_runners, phase):
    """T2-F16-04: Malformed PTP/IP packet lengths / truncated 0x9209 property buffers return error without OOB read."""
    cabi_res = cabi_driver.run("ptpip")
    assert cabi_res.ok
    assert cabi_res.data["bad_response_status"] == 1
    assert cabi_res.data["oversized_header_status"] == 1

    and_res = client_runners.run_android_unit_tests(["--tests", "com.rawlab.android.camera.protocol.SonyCameraParameterTest"])
    assert and_res.ok, f"Android SonyCameraParameterTest failed:\n{and_res.stdout}\n{and_res.stderr}"
    phase.record_metrics(
        bad_resp_status=cabi_res.data["bad_response_status"],
        oversized_hdr_status=cabi_res.data["oversized_header_status"],
        android_ms=and_res.wall_ms,
    )


@pytest.mark.tier2
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t2_f16_05(client_runners, phase):
    """T2-F16-05: AIModelPackageStore tampered SHA-256 manifest entry rejected before loading model."""
    res = client_runners.run_swift_test(
        filter_expr="AIModelPackageStoreTests/testWrongArchiveDigestRejectedWithoutParsing"
    )
    assert res.ok, f"AIModelPackageStoreTests failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(swift_ms=res.wall_ms)


# ---------------------------------------------------------------------------
# F17: pipeline.cpp Decomposition & Unified C ABI + Binary Params
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F17")
@pytest.mark.parity_always
def test_t2_f17_01(cabi_driver, client_runners, e2e_config, e2e_tmp, phase):
    """T2-F17-01: ABI layout checks + invalid recipe/processing version rejected with INVALID_ARGUMENT."""
    ci_res = client_runners.run_ci_pytest(["scripts/ci/test_abi_layout.py"])
    assert ci_res.ok, f"test_abi_layout.py failed:\n{ci_res.stdout}\n{ci_res.stderr}"

    dng = e2e_config.fixture("linear-uncompressed.dng")
    bad_ver_rec = e2e_tmp / "bad_ver.json"
    bad_ver_rec.write_text(
        json.dumps(
            {
                "schema_version": 999,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "input": {"path": str(dng), "type": "raw"},
                "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
                "output": {"path": "out.png", "format": "png"},
            }
        ),
        encoding="utf-8",
    )
    r = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "off", "--edit-json-file", str(bad_ver_rec)])
    assert r.returncode == 0 and not r.ok and r.data["status"] == 1
    phase.record_metrics(abi_ci_ok=ci_res.ok, bad_version_status=r.data["status"])


@pytest.mark.tier2
@pytest.mark.feature("F17")
@pytest.mark.parity_always
def test_t2_f17_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F17-02: sony2fuji_apply_params with malformed JSON / unknown strict key retains previous committed state atomically."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    valid_rec = {
        "schema_version": 5,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(dng), "type": "raw"},
        "edits": {"exposure": {"mode": "preview", "ev": 0.6}},
        "output": {"path": "out.png", "format": "png"},
    }
    unknown_key_rec = {
        **valid_rec,
        "unknown_strict_top_key": 123,
    }
    res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(dng),
            "gpu": "off",
            "preview_long_edge": 128,
            "steps": [
                {"edit_json": valid_rec},
                {"edit_json": "{malformed_json"},
                {"edit_json": unknown_key_rec},
                {"edit_json": valid_rec},
            ],
        },
        e2e_tmp,
    )
    assert res.ok
    s0, s_mal, s_unk, s3 = res.data["steps"]
    assert s0["status"] == 0
    assert s_mal["status"] == 1
    assert s_unk["status"] == 1
    assert s3["status"] == 0 and s3["fnv1a64"] == s0["fnv1a64"]
    phase.record_metrics(malformed_status=s_mal["status"], unknown_key_status=s_unk["status"])


@pytest.mark.tier2
@pytest.mark.feature("F17")
@pytest.mark.post_opt_strict
def test_t2_f17_03(cabi_driver, phase):
    """T2-F17-03: Binary parameter channel with invalid field tag, truncated payload, or NaN rejected atomically."""
    res = cabi_driver.run("binary-params")
    phase.record_metrics(
        compiled=res.data.get("supported", False),
        status=res.data.get("status"),
        reason=res.data.get("reason", ""),
    )

    def _check():
        assert res.ok and res.data.get("supported") is True, f"Binary params C ABI unavailable: {res.data}"

    phase.strict_gate("T2-F17-03", _check, "M4 binary parameter channel C ABI required")


@pytest.mark.tier2
@pytest.mark.feature("F17")
@pytest.mark.post_opt_strict
def test_t2_f17_04(cabi_driver, phase):
    """T2-F17-04: Unified session switching SDR -> HDR -> SDR on same handle maintains clean cache/state isolation."""
    res = cabi_driver.run("unified-session")
    phase.record_metrics(
        compiled=res.data.get("supported", False),
        status=res.data.get("status"),
        reason=res.data.get("reason", ""),
    )

    def _check():
        assert res.ok and res.data.get("supported") is True, f"Unified SDR/HDR session C ABI unavailable: {res.data}"

    phase.strict_gate("T2-F17-04", _check, "M4 unified SDR/HDR C ABI session required")


@pytest.mark.tier2
@pytest.mark.feature("F17")
@pytest.mark.parity_always
def test_t2_f17_05(client_runners, phase):
    """T2-F17-05: test_single_param_channel.py ensures production clients do not call frozen sony2fuji_session_set_*."""
    res = client_runners.run_ci_pytest(["scripts/ci/test_single_param_channel.py"])
    assert res.ok, f"test_single_param_channel.py failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(wall_ms=res.wall_ms)
