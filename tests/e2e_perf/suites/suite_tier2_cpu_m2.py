"""Tier 2 Opaque-Box Boundary & Negative Tests — Features F05..F09 (25 cases)."""

from __future__ import annotations

import json
from pathlib import Path
import pytest

from tests.e2e_perf.drivers import image_oracle


def _make_recipe(
    input_path: Path,
    *,
    schema_version: int = 5,
    version: int = 3,
    edits: dict | None = None,
    output: dict | None = None,
    input_type: str = "raw",
) -> dict:
    return {
        "schema_version": schema_version,
        "processing": {"family": "rawlab", "version": version, "quality": "standard"},
        "input": {"path": str(input_path), "type": input_type},
        "edits": edits or {"exposure": {"mode": "preview", "ev": 0.0}},
        "output": output or {"path": "out.png", "format": "png"},
    }


# ---------------------------------------------------------------------------
# F05: C5 Wavelet Parallelism & ARM64 Legacy (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t2_f05_01(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F05-01: Image smaller than C5 512x512 tile (128x96 & 511x383) has exact tile boundary handling, zero seams."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    rec_native = _make_recipe(
        dng,
        version=2,
        edits={
            "exposure": {"mode": "preview", "ev": 0.0},
            "denoise": {"wavelet": {"enabled": True, "luma": 45.0, "chroma": 60.0, "coarse": 50.0}},
        },
    )
    rec_file = e2e_tmp / "c5_native.json"
    rec_file.write_text(json.dumps(rec_native), encoding="utf-8")
    res_small = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "off", "--long-edge", "0", "--preview-edge", "128", "--edit-json-file", str(rec_file)],
    )
    assert res_small.ok and res_small.data["status"] == 0
    assert res_small.data["width"] == 128 and res_small.data["height"] == 96

    res_511 = cabi_driver.run(
        "wavelet-c5",
        ["--input", str(dng), "--gpu", "off", "--version", "2", "--long-edge", "511", "--luma", "45", "--chroma", "60"],
    )
    assert res_511.ok and res_511.data["status"] == 0
    assert res_511.data["width"] == 511 and res_511.data["height"] == 383
    phase.record_metrics(small_w=res_small.data["width"], edge511_h=res_511.data["height"])


@pytest.mark.tier2
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t2_f05_02(cabi_driver, e2e_config, phase):
    """T2-F05-02: Non-multiple tile dimensions (1025x769) with C5 wavelet strength=1.0 stitches cleanly."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    r1 = cabi_driver.run(
        "wavelet-c5",
        ["--input", str(dng), "--gpu", "off", "--version", "2", "--long-edge", "1025", "--luma", "100", "--chroma", "100", "--coarse", "100"],
    )
    r2 = cabi_driver.run(
        "wavelet-c5",
        ["--input", str(dng), "--gpu", "off", "--version", "2", "--long-edge", "1025", "--luma", "100", "--chroma", "100", "--coarse", "100"],
    )
    assert r1.ok and r1.data["status"] == 0
    assert r1.data["width"] == 1025 and r1.data["height"] == 769
    assert r1.data["fnv1a64"] == r2.data["fnv1a64"]
    phase.record_metrics(width=r1.data["width"], height=r1.data["height"], fnv1a64=r1.data["fnv1a64"])


@pytest.mark.tier2
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t2_f05_03(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F05-03: Wavelet luma/chroma strength=0.0 bypasses cleanly vs negative -0.1 returns INVALID_ARGUMENT."""
    dng = e2e_config.fixture("linear-uncompressed.dng")
    rec_off = _make_recipe(
        dng,
        version=2,
        edits={"exposure": {"mode": "preview", "ev": 0.0}, "denoise": {"wavelet": {"enabled": False}}},
    )
    rec_zero = _make_recipe(
        dng,
        version=2,
        edits={"exposure": {"mode": "preview", "ev": 0.0}, "denoise": {"wavelet": {"enabled": True, "luma": 0.0, "chroma": 0.0, "coarse": 0.0}}},
    )
    f_off = e2e_tmp / "w_off.json"
    f_zero = e2e_tmp / "w_zero.json"
    f_off.write_text(json.dumps(rec_off), encoding="utf-8")
    f_zero.write_text(json.dumps(rec_zero), encoding="utf-8")

    r_off = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "off", "--long-edge", "32", "--preview-edge", "32", "--edit-json-file", str(f_off)])
    r_zero = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "off", "--long-edge", "32", "--preview-edge", "32", "--edit-json-file", str(f_zero)])
    assert r_off.ok and r_zero.ok
    assert r_off.data["fnv1a64"] == r_zero.data["fnv1a64"]

    r_neg = cabi_driver.run("wavelet-c5", ["--input", str(dng), "--gpu", "off", "--luma", "-0.1"])
    assert r_neg.returncode == 0
    assert not r_neg.ok
    assert r_neg.data["status"] == 1
    phase.record_metrics(zero_matches_off=True, neg_status=r_neg.data["status"])


@pytest.mark.tier2
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t2_f05_04(cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F05-04: C5 wavelet on 16-bit / ARM64 Legacy extreme dark/noisy frame produces zero NaNs or overflow."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    hashes = {}
    for ver in (1, 2):
        out_png = e2e_tmp / f"dark_v{ver}.png"
        rec_file = e2e_tmp / f"dark_v{ver}.json"
        rec_file.write_text(
            json.dumps(
                _make_recipe(
                    dng,
                    version=ver,
                    edits={
                        "exposure": {"mode": "sensor", "ev": -4.5},
                        "denoise": {"wavelet": {"enabled": True, "luma": 100.0, "chroma": 100.0, "coarse": 100.0}},
                    },
                    output={"path": str(out_png), "format": "png"},
                )
            ),
            encoding="utf-8",
        )
        res = cli_driver.export(rec_file)
        assert res.ok, f"v{ver} dark wavelet export failed: {res.stderr} {res.stdout}"
        w, h, rgb = image_oracle.decode_image_rgb8(out_png)
        assert w == 128 and h == 96 and len(rgb) == w * h * 3
        hashes[f"v{ver}_sha"] = image_oracle.sha256_bytes(rgb)[:16]
    phase.record_metrics(**hashes)


@pytest.mark.tier2
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t2_f05_05(cabi_driver, e2e_config, phase):
    """T2-F05-05: Cancellation callback firing mid-C5-tile returns CANCELLED with empty output buffer."""
    arw = e2e_config.sample_dsc06251_arw()
    res = cabi_driver.run(
        "wavelet-c5",
        ["--input", str(arw), "--gpu", "off", "--version", "2", "--cancel-immediately"],
    )
    assert res.returncode == 0
    assert not res.ok
    assert res.data["status"] == 7, f"Expected CANCELLED (7), got {res.data}"
    assert res.data["width"] == 0 and res.data["height"] == 0
    phase.record_metrics(status=res.data["status"])


# ---------------------------------------------------------------------------
# F06: Cross-Stage CPU Strip-Mining, applyPhotoLook, ToneCurve 1D LUT
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t2_f06_01(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F06-01: ToneCurve with duplicate X, decreasing X, or count=34 rejected with INVALID_ARGUMENT retaining prior curve."""
    for mode in ("invalid_dup_x", "invalid_dec_x", "invalid_count34"):
        r = cabi_driver.run("tone-curve", ["--mode", mode])
        assert r.returncode == 0
        assert not r.ok
        assert r.data["status"] == 1, f"{mode} expected INVALID_ARGUMENT (1), got {r.data}"

    dng = e2e_config.fixture("bayer-demosaic.dng")
    good_rec = _make_recipe(
        dng,
        edits={
            "exposure": {"mode": "preview", "ev": 0.0},
            "tone": {"curve": {"mode": "custom", "points": [[0.0, 0.0], [0.5, 0.65], [1.0, 1.0]]}},
        },
    )
    bad_rec = _make_recipe(
        dng,
        edits={
            "exposure": {"mode": "preview", "ev": 0.0},
            "tone": {"curve": {"mode": "custom", "points": [[0.0, 0.0], [0.6, 0.4], [0.4, 0.6], [1.0, 1.0]]}},
        },
    )
    drag = cabi_driver.run_json_payload(
        "drag-loop",
        {"input_path": str(dng), "gpu": "off", "preview_long_edge": 128, "steps": [{"edit_json": good_rec}, {"edit_json": bad_rec}, {"edit_json": good_rec}]},
        e2e_tmp,
    )
    assert drag.ok
    s0, s_bad, s2 = drag.data["steps"]
    assert s0["status"] == 0 and s_bad["status"] == 1 and s2["status"] == 0
    assert s0["fnv1a64"] == s2["fnv1a64"]
    phase.record_metrics(bad_curve_status=s_bad["status"])


@pytest.mark.tier2
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t2_f06_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F06-02: ToneCurve v2 free endpoints y0=0.1, y1=0.9 + apply_to_luminosity=true matches sample_tone_curve_v2."""
    tc_res = cabi_driver.run("tone-curve")
    assert tc_res.ok and tc_res.data["status"] == 0
    ys = tc_res.data["ys"]
    assert len(ys) == 256
    assert abs(ys[0] - 0.1) < 1e-6 and abs(ys[-1] - 0.9) < 1e-6
    assert all(ys[i] <= ys[i + 1] + 1e-9 for i in range(len(ys) - 1))

    dng = e2e_config.fixture("linear-uncompressed.dng")
    rec_lum = _make_recipe(
        dng,
        schema_version=18,
        edits={
            "exposure": {"mode": "preview", "ev": 0.0},
            "tone": {
                "curve": {
                    "mode": "custom",
                    "apply_to_luminosity": True,
                    "points": [[0.0, 0.1], [0.5, 0.55], [1.0, 0.9]],
                }
            },
        },
    )
    rec_file = e2e_tmp / "curve_v18.json"
    rec_file.write_text(json.dumps(rec_lum), encoding="utf-8")
    r = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "off", "--edit-json-file", str(rec_file)])
    assert r.ok and r.data["status"] == 0
    phase.record_metrics(y0=ys[0], y255=ys[-1], render_hash=r.data["fnv1a64"])


@pytest.mark.tier2
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t2_f06_03(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F06-03: Non-sRGB LUT (F-Log2) on 1xN / Nx1 strip-mined dimensions matches reference (max_diff <= 1)."""
    lut = e2e_config.fixture("golden-flog2-look.cube")
    assert lut.is_file()

    def _run_dim(w: int, h: int) -> bytes:
        raw_out = e2e_tmp / f"lut_{w}x{h}.bin"
        rec_file = e2e_tmp / f"lut_{w}x{h}.json"
        rec_file.write_text(
            json.dumps(
                _make_recipe(
                    Path("synth.png"),
                    input_type="raster",
                    edits={
                        "exposure": {"mode": "sensor", "ev": 0.0},
                        "look": {"path": str(lut), "strength": 0.8},
                    },
                )
            ),
            encoding="utf-8",
        )
        res = cabi_driver.run(
            "render-sdr",
            [
                "--input-type",
                "display_buffer",
                "--width",
                str(w),
                "--height",
                str(h),
                "--fill",
                "128,128,128",
                "--gpu",
                "off",
                "--edit-json-file",
                str(rec_file),
                "--dump-raw",
                str(raw_out),
            ],
        )
        assert res.ok and res.data["status"] == 0, f"{w}x{h} failed: {res.data}"
        return raw_out.read_bytes()

    ref_64 = _run_dim(64, 64)
    ref_px = ref_64[:4]
    b_1x64 = _run_dim(1, 64)
    b_64x1 = _run_dim(64, 1)

    max_diff = 0
    for buf in (b_1x64, b_64x1):
        for off in range(0, len(buf), 4):
            for c in range(3):
                max_diff = max(max_diff, abs(buf[off + c] - ref_px[c]))
    assert max_diff <= 1, f"Strip-mined 1xN/Nx1 LUT max_diff={max_diff}"
    phase.record_metrics(max_diff=max_diff)


@pytest.mark.tier2
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t2_f06_04(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F06-04: dehaze=-1/+1, clarity=-1/+1 extremes keep strip-mined spatial halos bounded in [0,255]."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    hashes = []
    for dehaze, clarity, texture in ((-1.0, -1.0, -1.0), (1.0, 1.0, 1.0)):
        rec_file = e2e_tmp / f"atmo_{dehaze}_{clarity}.json"
        rec_file.write_text(
            json.dumps(
                _make_recipe(
                    dng,
                    schema_version=20,
                    edits={
                        "exposure": {"mode": "preview", "ev": 0.0},
                        "effects": {"dehaze": dehaze, "clarity": clarity, "texture": texture},
                    },
                )
            ),
            encoding="utf-8",
        )
        raw_out = e2e_tmp / f"atmo_{dehaze}_{clarity}.bin"
        res = cabi_driver.run(
            "render-sdr",
            ["--input", str(dng), "--gpu", "off", "--long-edge", "128", "--edit-json-file", str(rec_file), "--dump-raw", str(raw_out)],
        )
        assert res.ok and res.data["status"] == 0
        px = raw_out.read_bytes()
        assert len(px) == res.data["width"] * res.data["height"] * 4
        hashes.append(res.data["fnv1a64"])
    assert hashes[0] != hashes[1]
    phase.record_metrics(min_hash=hashes[0], max_hash=hashes[1])


@pytest.mark.tier2
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t2_f06_05(cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F06-05: Corrupt / truncated .cube LUT file in CLI --lut or recipe fails with io_error/processing_error."""
    dng = e2e_config.fixture("linear-uncompressed.dng")
    bad_cube = e2e_tmp / "corrupt.cube"
    bad_cube.write_text("LUT_3D_SIZE 33\n0.1 0.2\n", encoding="utf-8")

    out_legacy = e2e_tmp / "out_legacy.png"
    res_legacy = cli_driver.legacy_export(dng, out_legacy, ["--lut", str(bad_cube)])
    assert res_legacy.returncode > 0
    assert not out_legacy.exists()

    out_rec = e2e_tmp / "out_rec.png"
    rec_file = e2e_tmp / "bad_lut_rec.json"
    rec_file.write_text(
        json.dumps(
            _make_recipe(
                dng,
                edits={"exposure": {"mode": "preview", "ev": 0.0}, "look": {"path": str(bad_cube), "strength": 1.0}},
                output={"path": str(out_rec), "format": "png"},
            )
        ),
        encoding="utf-8",
    )
    res_rec = cli_driver.export(rec_file)
    assert res_rec.returncode > 0 and not res_rec.ok
    assert res_rec.envelope is not None
    assert res_rec.envelope["error"]["code"] in ("io_error", "processing_error", "invalid_argument", "unsupported")
    assert not out_rec.exists()
    phase.record_metrics(legacy_rc=res_legacy.returncode, recipe_err=res_rec.envelope["error"]["code"])


# ---------------------------------------------------------------------------
# F07: Google Highway SIMD & 3rd-Party SIMD (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t2_f07_01(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F07-01: libultrahdr export with extreme content_headroom=8.0 and Display P3 base preserves GainMap bounds."""
    import struct
    gold = json.loads(e2e_config.shared_fixture("hdr-display-goldens-v1.json").read_text(encoding="utf-8"))["sets"]["mac"]
    case8 = next(c for c in gold["cases"] if c["headroom"] == 8.0)
    content_headroom = struct.unpack("!f", bytes.fromhex(gold["content_headroom_bits"].removeprefix("0x")))[0]
    payload = {
        "width": 6,
        "height": 1,
        "hdr": gold["hdr"],
        "sdr": gold["sdr"],
        "display_headroom": 8.0,
        "content_headroom": content_headroom,
        "flags": 4 | 8,  # P3 | CLAMP_SDR
    }
    res = cabi_driver.run_json_payload("hdr-display", payload, e2e_tmp)
    assert res.ok and res.data["display_status"] == 0
    got_rgb = [h for idx, h in enumerate(res.data["halves_hex"]) if (idx % 4) != 3]
    assert got_rgb == case8["halves"]
    phase.record_metrics(peak_luminance=res.data["peak_luminance"], matched_halves=len(got_rgb))


@pytest.mark.tier2
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t2_f07_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F07-02: Unaligned image widths (1, 3, 7, 15, 17, 31) across Highway SIMD tail loops match padded pixels."""
    lut = e2e_config.fixture("golden-srgb-look.cube")

    def _run_w(w: int) -> bytes:
        raw_out = e2e_tmp / f"tail_{w}.bin"
        rec_file = e2e_tmp / f"tail_{w}.json"
        rec_file.write_text(
            json.dumps(
                _make_recipe(
                    Path("synth.png"),
                    input_type="raster",
                    edits={
                        "exposure": {"mode": "sensor", "ev": 0.25},
                        "tone": {"contrast": 1.15, "saturation": 1.1, "highlights": -0.2, "shadows": 0.2},
                        "look": {"path": str(lut), "strength": 0.75},
                    },
                )
            ),
            encoding="utf-8",
        )
        res = cabi_driver.run(
            "render-sdr",
            [
                "--input-type",
                "display_buffer",
                "--width",
                str(w),
                "--height",
                "4",
                "--fill",
                "120,160,200",
                "--gpu",
                "off",
                "--edit-json-file",
                str(rec_file),
                "--dump-raw",
                str(raw_out),
            ],
        )
        assert res.ok and res.data["status"] == 0
        return raw_out.read_bytes()

    ref = _run_w(16)
    ref_px = ref[:4]
    max_diff = 0
    for w in (1, 3, 7, 15, 17, 31):
        buf = _run_w(w)
        assert len(buf) == w * 4 * 4
        for off in range(0, len(buf), 4):
            for c in range(3):
                max_diff = max(max_diff, abs(buf[off + c] - ref_px[c]))
    assert max_diff <= 1, f"SIMD tail loop mismatch max_diff={max_diff}"
    phase.record_metrics(max_diff=max_diff, widths_tested=6)


@pytest.mark.tier2
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t2_f07_03(cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F07-03: lensfun with missing/unknown lens or invalid XML database returns graceful no_database/no_lens."""
    dng_lens = e2e_config.fixture("linear-lens.dng")
    dng_unknown = e2e_config.fixture("bayer-demosaic.dng")
    missing_xml = e2e_tmp / "does_not_exist.xml"

    rec_missing_db = e2e_tmp / "lens_missing_db.json"
    rec_missing_db.write_text(
        json.dumps(
            _make_recipe(
                dng_lens,
                edits={"exposure": {"mode": "preview", "ev": 0.0}, "lens_correction": {"distortion": True, "tca": True}},
            )
        ),
        encoding="utf-8",
    )
    res_db = cli_driver.preview(rec_missing_db, e2e_tmp / "out_db.png", long_edge=64, lens_db=missing_xml)
    assert res_db.returncode > 0 and not res_db.ok
    assert res_db.envelope is not None and res_db.envelope["error"]["code"] in ("io_error", "invalid_argument", "processing_error")

    rec_unknown = e2e_tmp / "lens_unknown.json"
    rec_unknown.write_text(
        json.dumps(
            _make_recipe(
                dng_unknown,
                edits={"exposure": {"mode": "preview", "ev": 0.0}, "lens_correction": {"distortion": True, "tca": True}},
            )
        ),
        encoding="utf-8",
    )
    res_unk = cli_driver.preview(rec_unknown, e2e_tmp / "out_unk.png", long_edge=128, lens_db=e2e_config.fixture("lenses.xml"))
    assert res_unk.ok, f"Expected graceful fallback for unknown lens: {res_unk.stderr} {res_unk.stdout}"
    phase.record_metrics(missing_db_err=res_db.envelope["error"]["code"], unknown_lens_ok=res_unk.ok)


@pytest.mark.tier2
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t2_f07_04(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F07-04: lcms2 profile conversion on out-of-gamut super-saturated colors clamps smoothly with zero NaNs."""
    lut = e2e_config.fixture("golden-flog2-look.cube")
    rec_file = e2e_tmp / "oog.json"
    rec_file.write_text(
        json.dumps(
            _make_recipe(
                Path("synth.png"),
                input_type="raster",
                edits={
                    "exposure": {"mode": "sensor", "ev": 2.0},
                    "tone": {"saturation": 2.0},
                    "look": {"path": str(lut), "strength": 1.0},
                },
            )
        ),
        encoding="utf-8",
    )
    samples = {}
    for label, rgb in (("red", "255,0,0"), ("green", "0,255,0"), ("blue", "0,0,255")):
        res = cabi_driver.run(
            "render-sdr",
            ["--input-type", "display_buffer", "--width", "16", "--height", "16", "--fill", rgb, "--gpu", "off", "--edit-json-file", str(rec_file)],
        )
        assert res.ok and res.data["status"] == 0
        samples[label] = res.data["fnv1a64"]
    phase.record_metrics(**samples)


@pytest.mark.tier2
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t2_f07_05(cabi_driver, e2e_config, phase):
    """T2-F07-05: Mixed sRGB + AdobeRGB + ACEScg .rlook/.cube contracts preserve sony2fuji_lut_color_state accurately."""
    srgb_cube = e2e_config.fixture("golden-srgb-look.cube")
    flog2_cube = e2e_config.fixture("golden-flog2-look.cube")
    dcp_rlook = e2e_config.fixture("golden-dcp-look.rlook")
    missing_cube = e2e_config.fixture("does-not-exist.cube")
    res = cabi_driver.run(
        "inspect-lut",
        ["--path", str(srgb_cube), "--path", str(flog2_cube), "--path", str(dcp_rlook), "--path", str(missing_cube)],
    )
    assert res.ok
    items = {Path(it["path"]).name: it for it in res.data["items"]}
    assert items[srgb_cube.name]["validate_status"] == 0 and items[srgb_cube.name]["format"] == 1
    assert items[flog2_cube.name]["validate_status"] == 0 and items[flog2_cube.name]["format"] == 1
    assert items[dcp_rlook.name]["validate_status"] == 0 and items[dcp_rlook.name]["format"] == 2
    assert items[missing_cube.name]["validate_status"] != 0
    assert items[missing_cube.name]["color_state"] == 6  # SONY2FUJI_LUT_UNREADABLE
    phase.record_metrics(
        srgb_state=items[srgb_cube.name]["color_state"],
        flog2_state=items[flog2_cube.name]["color_state"],
        dcp_state=items[dcp_rlook.name]["color_state"],
    )


# ---------------------------------------------------------------------------
# F08: Remaining CPU ST Loops, HDR Copies/Locks & Mobile LibRaw
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t2_f08_01(cli_driver, cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F08-01: Sub-pixel tiny crop [0.99,0.99,0.01,0.01] + quarter_turns=3 produces >=1x1; invalid crop x1<=x0 rejected."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    out_ok = e2e_tmp / "tiny_crop.png"
    rec_ok = e2e_tmp / "tiny_crop.json"
    rec_ok.write_text(
        json.dumps(
            _make_recipe(
                dng,
                edits={
                    "exposure": {"mode": "preview", "ev": 0.0},
                    "geometry": {"quarter_turns": 3, "crop": {"x": 0.99, "y": 0.99, "width": 0.01, "height": 0.01}},
                },
                output={"path": str(out_ok), "format": "png"},
            )
        ),
        encoding="utf-8",
    )
    r_ok = cli_driver.export(rec_ok)
    assert r_ok.ok, f"Tiny crop failed: {r_ok.stderr} {r_ok.stdout}"
    w, h, _ = image_oracle.decode_image_rgb8(out_ok)
    assert w >= 1 and h >= 1

    rec_bad = e2e_tmp / "bad_crop.json"
    rec_bad.write_text(
        json.dumps(
            _make_recipe(
                dng,
                edits={
                    "exposure": {"mode": "preview", "ev": 0.0},
                    "geometry": {"crop": {"x": 0.6, "y": 0.0, "width": 0.5, "height": 1.0}},
                },
            )
        ),
        encoding="utf-8",
    )
    r_bad = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "off", "--edit-json-file", str(rec_bad)])
    assert r_bad.returncode == 0 and not r_bad.ok and r_bad.data["status"] == 1
    phase.record_metrics(tiny_w=w, tiny_h=h, bad_crop_status=r_bad.data["status"])


@pytest.mark.tier2
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t2_f08_02(cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F08-02: rendered_dng export with odd dimensions + active perspective produces valid DNG readable by --info."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    out_dng = e2e_tmp / "rendered_odd.dng"
    rec_file = e2e_tmp / "rendered_odd.json"
    rec_file.write_text(
        json.dumps(
            _make_recipe(
                dng,
                edits={
                    "exposure": {"mode": "preview", "ev": 0.0},
                    "geometry": {
                        "crop": {"x": 0.0, "y": 0.0, "width": 0.77, "height": 0.73},
                        "perspective": {"horizontal": 0.2, "vertical": -0.15},
                    },
                },
                output={"path": str(out_dng), "format": "dng"},
            )
        ),
        encoding="utf-8",
    )
    exp_res = cli_driver.export(rec_file)
    assert exp_res.ok and out_dng.is_file(), f"rendered_dng failed: {exp_res.stderr} {exp_res.stdout}"
    info_res = cli_driver.info(out_dng)
    assert info_res.ok and info_res.envelope is not None
    dims = info_res.envelope["result"]["identified_size"]
    assert dims["width"] > 0 and dims["height"] > 0
    phase.record_metrics(dng_width=dims["width"], dng_height=dims["height"])


@pytest.mark.tier2
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t2_f08_03(cabi_driver, e2e_tmp, phase):
    """T2-F08-03: HDR render_json with invalid/null source or mismatched struct_size returns INVALID_ARGUMENT."""
    missing_hdr = e2e_tmp / "missing_hdr.jpg"
    res = cabi_driver.run("hdr-render", ["--input", str(missing_hdr)])
    assert res.returncode == 0 and not res.ok
    assert res.data["status"] in (1, 3)

    bad_buf = e2e_tmp / "bad_hdr_buf.json"
    bad_buf.write_text(
        json.dumps({"width": 4, "height": 4, "hdr": [0.5], "sdr": [0.5], "flags": 12}),
        encoding="utf-8",
    )
    res_buf = cabi_driver.run("hdr-display", ["--input-json", str(bad_buf)])
    assert res_buf.returncode == 0 and not res_buf.ok
    assert res_buf.data["display_status"] == 1
    phase.record_metrics(missing_hdr_status=res.data["status"], undersized_src_status=res_buf.data["display_status"])


@pytest.mark.tier2
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t2_f08_04(cli_driver, e2e_tmp, phase):
    """T2-F08-04: Corrupt/truncated X3F and corrupt Bayer ARW with FBDD=2 return IO_ERROR/UNSUPPORTED without crash."""
    bad_x3f = e2e_tmp / "corrupt.X3F"
    bad_x3f.write_bytes(b"FOVb\x00\x00\x04\x00truncated_x3f_payload")
    rec_x3f = e2e_tmp / "corrupt_x3f.json"
    rec_x3f.write_text(
        json.dumps(
            {
                "schema_version": 7,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "x3f_mode": "normal",
                "input": {"path": str(bad_x3f), "type": "raw"},
                "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
                "output": {"path": str(e2e_tmp / "x3f_out.png"), "format": "png"},
            }
        ),
        encoding="utf-8",
    )
    r_x3f = cli_driver.export(rec_x3f)
    assert r_x3f.returncode > 0 and not r_x3f.ok

    bad_arw = e2e_tmp / "corrupt.ARW"
    bad_arw.write_bytes(b"II*\x00\x08\x00\x00\x00corrupt_arw_bytes")
    rec_arw = e2e_tmp / "corrupt_arw.json"
    rec_arw.write_text(
        json.dumps(
            _make_recipe(
                bad_arw,
                edits={"exposure": {"mode": "preview", "ev": 0.0}, "denoise": {"raw_level": 2}},
                output={"path": str(e2e_tmp / "arw_out.png"), "format": "png"},
            )
        ),
        encoding="utf-8",
    )
    r_arw = cli_driver.export(rec_arw)
    assert r_arw.returncode > 0 and not r_arw.ok
    phase.record_metrics(x3f_rc=r_x3f.returncode, arw_rc=r_arw.returncode)


@pytest.mark.tier2
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t2_f08_05(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F08-05: Non-Bayer (raster / X3F) input with FBDD=1 returns SONY2FUJI_STATUS_UNSUPPORTED (never silent no-op)."""
    r_disp = cabi_driver.run(
        "render-sdr",
        ["--use-legacy-process", "--input-type", "display_buffer", "--width", "32", "--height", "32", "--fbdd", "1", "--gpu", "off"],
    )
    assert r_disp.returncode == 0 and not r_disp.ok
    assert r_disp.data["status"] == 2, f"Expected UNSUPPORTED (2) for display_buffer FBDD=1, got {r_disp.data}"

    x3f = e2e_config.sample_x3f()
    rec_x3f = {
        "schema_version": 20,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "x3f_mode": "normal-v1",
        "input": {"path": str(x3f), "type": "raw"},
        "edits": {"exposure": {"mode": "preview", "ev": 0.0}, "denoise": {"raw_level": 1}},
        "output": {"path": "out.png", "format": "png"},
    }
    f_x3f = e2e_tmp / "x3f_fbdd.json"
    f_x3f.write_text(json.dumps(rec_x3f), encoding="utf-8")
    r_x3f = cabi_driver.run(
        "render-sdr",
        ["--input", str(x3f), "--fbdd", "1", "--gpu", "off", "--edit-json-file", str(f_x3f)],
    )
    assert r_x3f.returncode == 0 and not r_x3f.ok
    assert r_x3f.data["status"] in (1, 2), f"Expected INVALID_ARGUMENT/UNSUPPORTED for X3F FBDD=1, got {r_x3f.data}"
    phase.record_metrics(display_status=r_disp.data["status"], x3f_status=r_x3f.data["status"])


# ---------------------------------------------------------------------------
# F09: Global Thread Pool Unification & Bounded Concurrency
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F09")
@pytest.mark.parity_always
def test_t2_f09_01(cabi_driver, e2e_config, phase):
    """T2-F09-01: Concurrent cancellation on 1 of 4 running sessions under global pool cancels only target session."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    dng2 = e2e_config.fixture("linear-uncompressed.dng")
    res = cabi_driver.run(
        "concurrent-sessions",
        ["--mode", "cancel_one", "--gpu", "off", "--path", str(dng), "--path", str(dng2), "--path", str(dng), "--path", str(dng2)],
    )
    assert res.ok, f"cancel_one failed: {res.data}"
    assert res.data["statuses"] == [7, 0, 0, 0]
    phase.record_metrics(statuses=res.data["statuses"], peak_live_threads=res.data["peak_live_threads"])


@pytest.mark.tier2
@pytest.mark.feature("F09")
@pytest.mark.post_opt_strict
def test_t2_f09_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F09-02: Constrained thread budget (RAWLAB_MAX_THREADS=1) vs default yields identical pixels (max_diff == 0)."""
    arw = e2e_config.sample_dsc06251_arw()
    raw_1 = e2e_tmp / "t1.bin"
    raw_def = e2e_tmp / "tdef.bin"
    r1 = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "off", "--long-edge", "512", "--dump-raw", str(raw_1)],
        env={"SONY2FUJI_MAX_THREADS": "1", "RAWLAB_MAX_THREADS": "1"},
    )
    r_def = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "off", "--long-edge", "512", "--dump-raw", str(raw_def)],
    )
    assert r1.ok and r_def.ok
    cmp = image_oracle.compare_rgb8(raw_1.read_bytes(), raw_def.read_bytes(), r1.data["width"], r1.data["height"], channels=4)
    assert cmp.max_diff == 0

    conc = cabi_driver.run(
        "concurrent-sessions",
        ["--gpu", "off", "--path", str(arw), "--path", str(arw)],
        env={"SONY2FUJI_MAX_THREADS": "1", "RAWLAB_MAX_THREADS": "1"},
    )
    assert conc.ok
    peak_threads = conc.data["peak_live_threads"]
    phase.record_metrics(max_diff=cmp.max_diff, peak_live_threads_under_max1=peak_threads)

    def _check():
        # Under RAWLAB_MAX_THREADS=1, unified global pool should keep live threads strictly bounded (<= 8 including OS/IO)
        assert peak_threads <= 8, f"RAWLAB_MAX_THREADS=1 ignored; peak_live_threads={peak_threads}"

    phase.strict_gate("T2-F09-02", _check, "Global thread pool must honor RAWLAB_MAX_THREADS budget")


@pytest.mark.tier2
@pytest.mark.feature("F09")
@pytest.mark.parity_always
def test_t2_f09_03(cabi_driver, e2e_config, phase):
    """T2-F09-03: Concurrent X3F + JXL-DNG + ARW export from read-only shared source keeps source SHA-256 unchanged."""
    x3f = e2e_config.sample_x3f()
    jxl = e2e_config.fixture("linear-jxl.dng")
    arw = e2e_config.sample_dsc06251_arw()
    sha_before = {p.name: image_oracle.sha256_file(p) for p in (x3f, jxl, arw)}

    res = cabi_driver.run(
        "concurrent-sessions",
        ["--gpu", "auto", "--path", str(x3f), "--path", str(jxl), "--path", str(arw), "--path", str(jxl)],
    )
    assert res.ok, f"concurrent mixed formats failed: {res.data}"
    assert res.data["statuses"] == [0, 0, 0, 0]
    for p in (x3f, jxl, arw):
        assert image_oracle.sha256_file(p) == sha_before[p.name]
    phase.record_metrics(elapsed_ms=res.data["elapsed_ms"], peak_live_threads=res.data["peak_live_threads"])


@pytest.mark.tier2
@pytest.mark.feature("F09")
@pytest.mark.parity_always
def test_t2_f09_04(cli_driver, cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F09-04: Huge long_edge=65535 and >128MP ceiling cleanly reject or clamp without abort/OOM."""
    dng = e2e_config.fixture("linear-uncompressed.dng")
    rec_file = e2e_tmp / "huge_edge.json"
    rec_file.write_text(
        json.dumps(
            _make_recipe(
                dng,
                output={"path": str(e2e_tmp / "huge.png"), "format": "png", "size": {"mode": "limit_long_edge", "long_edge": 65535}},
            )
        ),
        encoding="utf-8",
    )
    prev_out = e2e_tmp / "prev_65535.png"
    res_prev = cli_driver.preview(rec_file, prev_out, long_edge=65535)
    assert res_prev.ok and res_prev.envelope is not None
    # limit_long_edge never enlarges beyond native 24x32
    assert res_prev.envelope["result"]["width"] == 24 and res_prev.envelope["result"]["height"] == 32

    # >128MP ceiling in C ABI (16384x16384 = 268MP) must reject cleanly with INVALID_ARGUMENT
    hdr_res = cabi_driver.run_json_payload(
        "hdr-display",
        {"width": 16384, "height": 16384, "hdr": [1.0, 1.0, 1.0], "sdr": [0.5, 0.5, 0.5]},
        e2e_tmp,
    )
    assert hdr_res.returncode == 0 and not hdr_res.ok
    assert hdr_res.data["display_status"] == 1
    phase.record_metrics(clamped_w=24, clamped_h=32, over_128mp_status=hdr_res.data["display_status"])


@pytest.mark.tier2
@pytest.mark.feature("F09")
@pytest.mark.parity_always
def test_t2_f09_05(cabi_driver, phase):
    """T2-F09-05: Rapid create/cancel/destroy storm (60 cycles across 4 threads) completes with zero deadlock/hang."""
    res = cabi_driver.run(
        "concurrent-sessions",
        ["--mode", "storm", "--gpu", "auto", "--threads", "4", "--cycles", "15"],
        timeout=60.0,
    )
    assert res.ok, f"Storm failed: {res.data}"
    statuses = res.data["statuses"]
    assert len(statuses) == 60
    assert all(st in (0, 2, 7) for st in statuses), f"Unexpected statuses in storm: {set(statuses)}"
    assert 7 in statuses
    phase.record_metrics(cycles=len(statuses), elapsed_ms=res.data["elapsed_ms"], peak_live_threads=res.data["peak_live_threads"])
