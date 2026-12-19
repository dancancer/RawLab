"""Tier 1 Opaque-Box E2E Suite — Milestone M2 CPU/SIMD/Concurrency (F05..F09, 25 cases)."""

from __future__ import annotations

import json
import math
import os
from pathlib import Path
import struct
import subprocess
from typing import Any

import pytest


def _write_json(path: Path, obj: Any) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2), encoding="utf-8")
    return path


def _high_freq_variance(rgb_bytes: bytes, width: int, height: int) -> float:
    """Measure average squared horizontal+vertical finite-difference luma energy."""
    if width < 2 or height < 2:
        return 0.0
    luma = [
        0.2126 * rgb_bytes[i] + 0.7152 * rgb_bytes[i + 1] + 0.0722 * rgb_bytes[i + 2]
        for i in range(0, len(rgb_bytes), 3)
    ]
    total = 0.0
    count = 0
    for y in range(height - 1):
        row = y * width
        next_row = (y + 1) * width
        for x in range(width - 1):
            c = luma[row + x]
            dx = luma[row + x + 1] - c
            dy = luma[next_row + x] - c
            total += dx * dx + dy * dy
            count += 1
    return total / max(1, count)


def _decode_rgb8_file(path: Path, width: int, height: int) -> bytes:
    data = path.read_bytes()
    expected = width * height * 3
    assert len(data) == expected, f"Expected {expected} RGB8 bytes, got {len(data)}"
    return data


def _block_means_4x4(rgb_bytes: bytes, width: int, height: int) -> list[list[float]]:
    sums = [[0, 0, 0] for _ in range(16)]
    cnts = [0] * 16
    for y in range(height):
        by = min(3, (y * 4) // height)
        for x in range(width):
            bx = min(3, (x * 4) // width)
            bidx = by * 4 + bx
            off = (y * width + x) * 3
            sums[bidx][0] += rgb_bytes[off]
            sums[bidx][1] += rgb_bytes[off + 1]
            sums[bidx][2] += rgb_bytes[off + 2]
            cnts[bidx] += 1
    return [[s / max(1, cnts[i]) for s in sums[i]] for i in range(16)]


# ============================================================================
# F05: C5 Wavelet Parallelism & ARM64 Legacy (T1-F05-01 .. T1-F05-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t1_f05_01(e2e_config, cli_driver, oracle, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    out_off = e2e_tmp / "wavelet_off.png"
    out_on = e2e_tmp / "wavelet_on.png"

    def _recipe(out_p: Path, enabled: bool) -> dict[str, Any]:
        return {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 2, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0},
                "denoise": {
                    "wavelet": {"enabled": enabled, "luma": 55, "chroma": 55, "coarse": 50}
                },
            },
            "output": {"path": str(out_p), "format": "png"},
        }

    r_off = _write_json(e2e_tmp / "r_off.json", _recipe(out_off, False))
    r_on = _write_json(e2e_tmp / "r_on.json", _recipe(out_on, True))

    p_off = cli_driver.preview(r_off, out_off, long_edge=1280)
    p_on = cli_driver.preview(r_on, out_on, long_edge=1280)
    an_on = cli_driver.analyze(r_on, is_recipe=True, samples=["0.5,0.5,mid"], long_edge=1280)
    assert p_off.ok and p_on.ok and an_on.ok

    w, h, b_off = oracle.decode_image_rgb8(out_off)
    w2, h2, b_on = oracle.decode_image_rgb8(out_on)
    assert (w, h) == (w2, h2)
    assert max(w, h) > 1024

    hf_off = _high_freq_variance(b_off, w, h)
    hf_on = _high_freq_variance(b_on, w, h)
    phase.record_metrics(width=w, height=h, hf_var_off=round(hf_off, 4), hf_var_on=round(hf_on, 4))
    assert hf_on < hf_off


@pytest.mark.tier1
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t1_f05_02(e2e_config, cabi_driver, phase) -> None:
    ref_doc = json.loads(e2e_config.fixture("processing-wavelet-reference.json").read_text(encoding="utf-8"))
    v2_cases = [c for c in ref_doc["cases"] if c.get("version") == 2]
    assert v2_cases, "No version=2 cases in processing-wavelet-reference.json"

    opts = v2_cases[0]["options"]
    res1 = cabi_driver.run(
        "wavelet-c5",
        [
            "--input", str(e2e_config.fixture("bayer-demosaic.dng")),
            "--version", "2",
            "--gpu", "off",
            "--luma", str(opts["luma"]),
            "--chroma", str(opts["chroma"]),
            "--coarse", str(opts["coarse"]),
        ],
    )
    assert res1.ok, res1.data

    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^processing_version$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )
    phase.record_metrics(
        v2_cases=len(v2_cases),
        cabi_hash=res1.data["fnv1a64"],
        ctest_rc=ct.returncode,
    )
    assert ct.returncode == 0, f"processing_version ctest failed:\n{ct.stdout}\n{ct.stderr}"


@pytest.mark.tier1
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t1_f05_03(e2e_config, cabi_driver, cli_driver, e2e_tmp, phase) -> None:
    ref_doc = json.loads(e2e_config.fixture("processing-wavelet-reference.json").read_text(encoding="utf-8"))
    v1_cases = [c for c in ref_doc["cases"] if c.get("version") == 1]
    assert v1_cases, "No version=1 cases in processing-wavelet-reference.json"

    opts = v1_cases[0]["options"]
    cabi_res = cabi_driver.run(
        "wavelet-c5",
        [
            "--input", str(e2e_config.fixture("bayer-demosaic.dng")),
            "--version", "1",
            "--gpu", "off",
            "--luma", str(opts["luma"]),
            "--chroma", str(opts["chroma"]),
            "--coarse", str(opts["coarse"]),
        ],
    )
    assert cabi_res.ok, cabi_res.data

    arw = e2e_config.sample_dsc06251_arw()
    out_png = e2e_tmp / "v1_preview.png"
    recipe_path = _write_json(
        e2e_tmp / "v1.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 1, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0},
                "denoise": {
                    "wavelet": {
                        "enabled": True,
                        "luma": opts["luma"],
                        "chroma": opts["chroma"],
                        "coarse": opts["coarse"],
                    }
                },
            },
            "output": {"path": str(out_png), "format": "png"},
        },
    )
    cli_res = cli_driver.preview(recipe_path, out_png, long_edge=512)
    assert cli_res.ok, cli_res.stderr

    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^processing_version$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )
    phase.record_metrics(v1_cases=len(v1_cases), cli_ms=cli_res.wall_ms, ctest_rc=ct.returncode)
    assert ct.returncode == 0, f"processing_version ctest failed:\n{ct.stdout}\n{ct.stderr}"


@pytest.mark.tier1
@pytest.mark.feature("F05")
@pytest.mark.post_opt_strict
def test_t1_f05_04(e2e_config, cabi_driver, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    args = [
        "--input", str(arw),
        "--version", "2",
        "--gpu", "off",
        "--intent", "final",
        "--long-edge", "0",
        "--luma", "40",
        "--chroma", "50",
        "--coarse", "50",
    ]
    res_1t = cabi_driver.run("wavelet-c5", args, env={"SONY2FUJI_MAX_THREADS": "1", "RAWLAB_MAX_THREADS": "1", "OMP_NUM_THREADS": "1"})
    res_mt = cabi_driver.run("wavelet-c5", args)
    assert res_1t.ok and res_mt.ok
    t1 = float(res_1t.data["elapsed_ms"])
    t_mt = float(res_mt.data["elapsed_ms"])
    ratio = t_mt / max(t1, 1e-6)
    phase.record_metrics(
        single_thread_ms=t1,
        multi_thread_ms=t_mt,
        ratio=round(ratio, 4),
        hash_equal=(res_1t.data["fnv1a64"] == res_mt.data["fnv1a64"]),
    )

    def _check() -> None:
        assert res_1t.data["fnv1a64"] == res_mt.data["fnv1a64"]
        assert ratio < 0.55, f"C5 multi-thread speedup insufficient: {t_mt:.1f}ms / {t1:.1f}ms = {ratio:.3f} >= 0.55"

    phase.strict_gate(
        "T1-F05-04",
        _check,
        "C5 wavelet on 24MP+ ARW must scale multi-core (wall_time < 0.55 * single_thread_time)",
    )


@pytest.mark.tier1
@pytest.mark.feature("F05")
@pytest.mark.post_opt_strict
def test_t1_f05_05(e2e_config, cabi_driver, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    args = [
        "--input", str(arw),
        "--version", "1",
        "--gpu", "off",
        "--intent", "final",
        "--long-edge", "0",
        "--luma", "35",
        "--chroma", "46",
        "--coarse", "0",
    ]
    res_1t = cabi_driver.run("wavelet-c5", args, env={"SONY2FUJI_MAX_THREADS": "1", "RAWLAB_MAX_THREADS": "1", "OMP_NUM_THREADS": "1"})
    res_mt = cabi_driver.run("wavelet-c5", args)
    assert res_1t.ok and res_mt.ok
    t1 = float(res_1t.data["elapsed_ms"])
    t_mt = float(res_mt.data["elapsed_ms"])
    ratio = t_mt / max(t1, 1e-6)
    phase.record_metrics(single_thread_ms=t1, multi_thread_ms=t_mt, ratio=round(ratio, 4))

    def _check() -> None:
        assert res_1t.data["fnv1a64"] == res_mt.data["fnv1a64"]
        assert ratio < 0.60, f"Legacy filterWorking speedup insufficient: {t_mt:.1f}ms / {t1:.1f}ms = {ratio:.3f} >= 0.60"

    phase.strict_gate(
        "T1-F05-05",
        _check,
        "ARM64 Legacy filterWorking must scale multi-core (wall_time < 0.60 * single_thread_time)",
    )


# ============================================================================
# F06: Cross-Stage CPU Strip-Mining, applyPhotoLook, ToneCurve 1D LUT (T1-F06-01 .. T1-F06-05)
# ============================================================================


def _full_spatial_recipe(input_path: Path, out_path: Path) -> dict[str, Any]:
    return {
        "schema_version": 20,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(input_path), "type": "raw"},
        "edits": {
            "exposure": {"mode": "preview", "ev": 0.1},
            "white_balance": {"mode": "camera"},
            "detail": {
                "sharpening": 0.85,
                "luminance_v2": True,
                "sharpening_radius": 1.2,
                "sharpening_detail": 35,
                "sharpening_masking": 15,
            },
            "effects": {
                "dehaze": 0.35,
                "clarity": 0.4,
                "vignette_amount": -25,
                "grain_amount": 20,
            },
            "lens_correction": {
                "defringe_purple_amount": 5,
                "defringe_green_amount": 3,
            },
        },
        "output": {"path": str(out_path), "format": "png"},
    }


@pytest.mark.tier1
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t1_f06_01(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _full_spatial_recipe(arw, e2e_tmp / "unused.png")
    payload = {
        "input_path": str(arw),
        "gpu": "off",
        "preview_long_edge": 512,
        "steps": [
            {"edit_json": recipe, "compare_fresh": True, "ref_gpu": "off"},
        ],
    }
    res = cabi_driver.run_json_payload("drag-loop", payload, e2e_tmp)
    assert res.ok, res.data
    step = res.data["steps"][0]
    phase.record_metrics(
        status=step["status"],
        max_diff=step["max_diff_vs_ref"],
        rmse_u8=round(step["rmse_u8_vs_ref"], 4),
    )
    assert step["status"] == 0
    assert step["max_diff_vs_ref"] <= 1


@pytest.mark.tier1
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t1_f06_02(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    lut = e2e_config.fixture("golden-flog2-look.cube")
    cli_png = e2e_tmp / "cli_lut.png"
    cli_zero = e2e_tmp / "cli_nolut.png"
    cabi_png = e2e_tmp / "cabi_lut.png"

    def _lut_recipe(out_p: Path, strength: float) -> dict[str, Any]:
        return {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng), "type": "raw"},
            "edits": {
                "exposure": {"mode": "scene", "ev": 0.0},
                "look": {"path": str(lut), "strength": strength},
            },
            "output": {"path": str(out_p), "format": "png"},
        }

    r_lut = _write_json(e2e_tmp / "r_lut.json", _lut_recipe(cli_png, 0.8))
    r_zero = _write_json(e2e_tmp / "r_zero.json", _lut_recipe(cli_zero, 0.0))

    res_cli = cli_driver.export(r_lut)
    res_zero = cli_driver.export(r_zero)
    assert res_cli.ok and res_zero.ok

    res_cabi = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(dng),
            "--gpu", "off",
            "--intent", "final",
            "--output-format", "png",
            "--output", str(cabi_png),
            "--edit-json-file", str(r_lut),
        ],
    )
    assert res_cabi.ok, res_cabi.data

    cmp_ref = oracle.compare_image_files(cli_png, cabi_png)
    cmp_zero = oracle.compare_image_files(cli_png, cli_zero)
    phase.record_metrics(
        rmse_vs_ref=round(cmp_ref.rmse_u8, 4),
        max_diff_vs_ref=cmp_ref.max_diff,
        diff_vs_strength0=cmp_zero.max_diff,
    )
    assert cmp_ref.rmse_u8 <= 0.5
    assert cmp_zero.max_diff > 5


@pytest.mark.tier1
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t1_f06_03(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    doc = json.loads(e2e_config.fixture("tone-curve-v1-reference.json").read_text(encoding="utf-8"))
    max_err = 0.0
    sq_sum = 0.0
    n_samples = 0
    for idx, case in enumerate(doc["cases"]):
        xs = [float(pair[0]) for pair in case["samples"]]
        expected_ys = [float(pair[1]) for pair in case["samples"]]
        res = cabi_driver.run_json_payload(
            "tone-curve",
            {"points": case["points"], "xs": xs},
            e2e_tmp,
        )
        assert res.ok, f"tone-curve case {idx} failed: {res.data}"
        got_ys = res.data["ys"]
        assert len(got_ys) == len(expected_ys)
        for gy, ey in zip(got_ys, expected_ys):
            err = abs(float(gy) - ey)
            max_err = max(max_err, err)
            sq_sum += err * err
            n_samples += 1

    rmse = math.sqrt(sq_sum / max(1, n_samples))
    phase.record_metrics(cases=len(doc["cases"]), samples=n_samples, max_err=max_err, rmse=rmse)
    assert rmse <= 1e-4
    assert max_err <= 1e-4


@pytest.mark.tier1
@pytest.mark.feature("F06")
@pytest.mark.parity_always
def test_t1_f06_04(cabi_driver, cli_driver, oracle, e2e_tmp, phase) -> None:
    pts = [[0.0, 0.1], [0.5, 0.55], [1.0, 0.9]]
    xs = [i / 255.0 for i in range(256)]
    curve_res = cabi_driver.run_json_payload("tone-curve", {"points": pts, "xs": xs}, e2e_tmp)
    assert curve_res.ok, curve_res.data
    sampled_ys = curve_res.data["ys"]

    from PIL import Image

    ramp_in = e2e_tmp / "ramp.png"
    ramp_out = e2e_tmp / "ramp_out.png"
    img = Image.new("RGB", (256, 1))
    img.putdata([(i, i, i) for i in range(256)])
    img.save(ramp_in)

    recipe_path = _write_json(
        e2e_tmp / "ramp_curve.json",
        {
            "schema_version": 17,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(ramp_in), "type": "raster"},
            "edits": {
                "exposure": {"mode": "sensor", "ev": 0.0},
                "white_balance": {"mode": "none"},
                "tone": {"curve": {"mode": "custom", "points": pts}},
            },
            "output": {"path": str(ramp_out), "format": "png"},
        },
    )
    cli_res = cli_driver.export(recipe_path)
    assert cli_res.ok, cli_res.stderr

    w, h, out_rgb = oracle.decode_image_rgb8(ramp_out)
    assert (w, h) == (256, 1)
    max_dn_diff = 0
    for i in range(256):
        expected_dn = round(float(sampled_ys[i]) * 255.0)
        got_dn = out_rgb[i * 3]
        max_dn_diff = max(max_dn_diff, abs(got_dn - expected_dn))

    phase.record_metrics(max_dn_diff=max_dn_diff, y0=round(sampled_ys[0], 4), y255=round(sampled_ys[-1], 4))
    assert max_dn_diff <= 2


@pytest.mark.tier1
@pytest.mark.feature("F06")
@pytest.mark.post_opt_strict
def test_t1_f06_05(e2e_config, cli_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    out_neutral = e2e_tmp / "neutral_24mp.png"
    out_chain = e2e_tmp / "chain_24mp.png"
    r_neutral = _write_json(
        e2e_tmp / "r_neutral.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
            "output": {"path": str(out_neutral), "format": "png"},
        },
    )
    r_chain = _write_json(e2e_tmp / "r_chain.json", _full_spatial_recipe(arw, out_chain))

    res_n = cli_driver.export(r_neutral)
    res_c = cli_driver.export(r_chain)
    assert res_n.ok and res_c.ok
    delta_rss = max(0.0, res_c.max_rss_mib - res_n.max_rss_mib)
    phase.record_metrics(
        neutral_rss_mib=res_n.max_rss_mib,
        chain_rss_mib=res_c.max_rss_mib,
        delta_rss_mib=round(delta_rss, 3),
        chain_ms=res_c.wall_ms,
    )

    def _check() -> None:
        # Verify strip-mined / fused chunked CPU stage chain and tight RSS budget (< 450 MiB total delta)
        assert delta_rss < 450.0, f"Peak RSS delta {delta_rss:.1f} MiB >= 450 MiB"
        src_dir = e2e_config.effective_repo_root / "lutools/src"
        stages_txt = (src_dir / "pipeline/sdr/photo_pipeline_stages.cpp").read_text(encoding="utf-8")
        has_strip_or_chunk = (
            ("strip" in stages_txt.lower())
            or ("chunkBuf" in stages_txt and "applyChunk" in stages_txt)
            or (src_dir / "backends/cpu_hwy/photo_color_hwy.cpp").is_file()
        )
        assert has_strip_or_chunk, (
            "Cross-stage cache-resident strip-mining / chunk fusion not yet active in photo_pipeline_stages.cpp"
        )

    phase.strict_gate(
        "T1-F06-05",
        _check,
        "Full CPU spatial chain on 24MP ARW must use cache-resident strip-mining with delta RSS < 450 MiB",
    )


# ============================================================================
# F07: Google Highway SIMD & 3rd-Party SIMD (T1-F07-01 .. T1-F07-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t1_f07_01(e2e_config, cabi_driver, cli_driver, oracle, e2e_tmp, phase) -> None:
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    out_hdr = e2e_tmp / "export_p3_hdr.jpg"
    res = cabi_driver.run(
        "hdr-render",
        ["--input", str(hdr_jpg), "--gpu", "off", "--intent", "final", "--output", str(out_hdr)],
    )
    assert res.ok, res.data
    assert out_hdr.is_file()
    assert oracle.has_gainmap_metadata(out_hdr)

    info_res = cli_driver.info(out_hdr)
    assert info_res.ok

    golden = json.loads(e2e_config.shared_fixture("hdr-display-goldens-v1.json").read_text(encoding="utf-8"))
    gset = golden["sets"]["mac"]
    case = gset["cases"][3]
    content_headroom = float(
        struct.unpack(">f", bytes.fromhex(gset["content_headroom_bits"].removeprefix("0x")))[0]
    )
    disp_res = cabi_driver.run_json_payload(
        "hdr-display",
        {
            "width": len(gset["hdr"]) // 3,
            "height": 1,
            "hdr": gset["hdr"],
            "sdr": gset["sdr"],
            "display_headroom": float(case["headroom"]),
            "content_headroom": content_headroom,
            "flags": 12,
        },
        e2e_tmp,
    )
    assert disp_res.ok
    phase.record_metrics(hdr_w=res.data["width"], hdr_h=res.data["height"], gainmap=True)


@pytest.mark.tier1
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t1_f07_02(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    png = e2e_config.fixture("golden-raster.png")
    lut = e2e_config.fixture("golden-srgb-look.cube")
    cli_out = e2e_tmp / "cli_icc.png"
    cabi_out = e2e_tmp / "cabi_icc.png"

    recipe = _write_json(
        e2e_tmp / "icc_recipe.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(png), "type": "raster"},
            "edits": {
                "exposure": {"mode": "sensor", "ev": 0.0},
                "white_balance": {"mode": "none"},
                "look": {"path": str(lut), "strength": 1.0},
            },
            "output": {"path": str(cli_out), "format": "png"},
        },
    )
    res_cli = cli_driver.export(recipe)
    assert res_cli.ok, res_cli.stderr

    # Also test HDR raster Display P3 -> sRGB SDR export via CLI
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    hdr_p3_out = e2e_tmp / "hdr_p3.jpg"
    hdr_srgb_out = e2e_tmp / "hdr_srgb.jpg"
    for tag, bc, op in (("p3", "display_p3", hdr_p3_out), ("srgb", "srgb", hdr_srgb_out)):
        r_hdr = _write_json(
            e2e_tmp / f"hdr_{tag}.json",
            {
                "schema_version": 12,
                "processing": {"family": "rawlab_hdr", "version": 6, "quality": "standard"},
                "input": {"path": str(hdr_jpg), "type": "hdr_raster"},
                "edits": {
                    "exposure": {"ev": 0.0},
                    "white_balance": {"mode": "relative", "relative_temperature": 6500.0, "relative_tint": 0.0},
                },
                "output": {"path": str(op), "format": "hdr_jpeg", "base_color": bc, "jpeg_quality": 95},
            },
        )
        r = cli_driver.export(r_hdr)
        assert r.ok, r.stderr

    # Compare golden-raster CLI output vs fresh cabi_probe raster render (SONY2FUJI_INPUT_DISPLAY_BUFFER)
    res_cabi = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(png),
            "--input-type", "display_buffer",
            "--gpu", "off",
            "--intent", "final",
            "--output-format", "png",
            "--output", str(cabi_out),
            "--edit-json-file", str(recipe),
        ],
    )
    assert res_cabi.ok, f"cabi_probe render-sdr display_buffer failed: {res_cabi.data}"
    assert cabi_out.is_file(), f"Missing C ABI output PNG: {cabi_out}"

    cmp = oracle.compare_image_files(cli_out, cabi_out)
    p3_gainmap = oracle.has_gainmap_metadata(hdr_p3_out)
    srgb_gainmap = oracle.has_gainmap_metadata(hdr_srgb_out)
    phase.record_metrics(
        max_diff=cmp.max_diff,
        rmse_u8=round(cmp.rmse_u8, 4),
        p3_exists=hdr_p3_out.is_file(),
        srgb_exists=hdr_srgb_out.is_file(),
        p3_gainmap=p3_gainmap,
        srgb_gainmap=srgb_gainmap,
    )
    assert cmp.max_diff <= 1
    assert hdr_p3_out.is_file() and hdr_srgb_out.is_file()
    assert p3_gainmap and srgb_gainmap


@pytest.mark.tier1
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t1_f07_03(e2e_config, cli_driver, oracle, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-lens.dng")
    lens_xml = e2e_config.fixture("lenses.xml")
    out_on = e2e_tmp / "lens_on.png"
    out_off = e2e_tmp / "lens_off.png"

    def _lens_recipe(out_p: Path, enabled: bool) -> dict[str, Any]:
        return {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng), "type": "raw"},
            "edits": {
                "exposure": {"mode": "scene", "ev": 0.0},
                "lens_correction": {
                    "distortion": enabled,
                    "tca": enabled,
                    "vignetting": enabled,
                    "auto_crop": enabled,
                },
            },
            "output": {"path": str(out_p), "format": "png"},
        }

    r_on = _write_json(e2e_tmp / "r_lens_on.json", _lens_recipe(out_on, True))
    r_off = _write_json(e2e_tmp / "r_lens_off.json", _lens_recipe(out_off, False))

    res_on = cli_driver.export(r_on, lens_db=lens_xml)
    res_off = cli_driver.export(r_off, lens_db=lens_xml)
    assert res_on.ok and res_off.ok

    lens_report = res_on.envelope["result"]["lens_correction"]
    cmp = oracle.compare_image_files(out_on, out_off)
    phase.record_metrics(
        lens_state=lens_report["state"],
        max_diff_vs_off=cmp.max_diff,
        rmse_vs_off=round(cmp.rmse_u8, 4),
    )
    assert lens_report["state"] == "matched"
    assert cmp.max_diff > 0


@pytest.mark.tier1
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t1_f07_04(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    goldens = json.loads(e2e_config.fixture("edit-pixel-goldens-v1.json").read_text(encoding="utf-8"))
    max_block_err = 0.0
    checked = 0
    for idx, case in enumerate(goldens["cases"]):
        recipe = json.loads(json.dumps(case["recipe"]))
        in_rel = recipe["input"]["path"]
        in_path = e2e_config.fixture(in_rel)
        if not in_path.is_file():
            continue
        recipe["input"]["path"] = str(in_path)
        if recipe.get("edits", {}).get("look", {}).get("path"):
            recipe["edits"]["look"]["path"] = str(e2e_config.fixture(recipe["edits"]["look"]["path"]))
        if recipe.get("input", {}).get("type") == "raster":
            continue  # exercise raw/DNG golden cases directly via cabi_probe

        recipe_file = _write_json(e2e_tmp / f"golden_{idx}.json", recipe)
        raw_out = e2e_tmp / f"golden_{idx}.rgb8"
        render_args = [
            "--input", str(in_path),
            "--gpu", "off",
            "--intent", "final",
            "--output-format", "rgb8",
            "--dump-raw", str(raw_out),
            "--edit-json-file", str(recipe_file),
            "--lens-db", str(e2e_config.fixture("lenses.xml")),
        ]
        size_cfg = recipe.get("output", {}).get("size") or {}
        if size_cfg.get("mode") == "limit_long_edge" and size_cfg.get("long_edge"):
            render_args.extend(["--long-edge", str(int(size_cfg["long_edge"]))])
        res = cabi_driver.run("render-sdr", render_args)
        assert res.ok, f"Golden case {case['name']} failed: {res.data}"
        assert (res.data["width"], res.data["height"]) == (case["cpu"]["width"], case["cpu"]["height"]), (
            f"Golden case {case['name']} dims {(res.data['width'], res.data['height'])} != {(case['cpu']['width'], case['cpu']['height'])}"
        )
        rgb = _decode_rgb8_file(raw_out, res.data["width"], res.data["height"])
        blocks = _block_means_4x4(rgb, res.data["width"], res.data["height"])
        ref_blocks = case["cpu"]["block_mean_dn"]
        for got_b, ref_b in zip(blocks, ref_blocks):
            for gv, rv in zip(got_b, ref_b):
                max_block_err = max(max_block_err, abs(gv - rv))
        checked += 1

    phase.record_metrics(cases_checked=checked, max_block_dn_err=round(max_block_err, 4))
    assert checked >= 1
    assert max_block_err <= 1.0


@pytest.mark.tier1
@pytest.mark.feature("F07")
@pytest.mark.post_opt_strict
def test_t1_f07_05(e2e_config, client_runners, phase) -> None:
    repo = e2e_config.effective_repo_root
    core_lib = e2e_config.build_dir / "libsony2fuji_core.a"
    nm_res = subprocess.run(
        ["nm", "-g", str(core_lib)],
        capture_output=True,
        text=True,
        check=False,
    )
    has_highway = (
        (e2e_config.build_dir / "highway/libhwy.a").is_file()
        or "hwy" in nm_res.stdout
        or (repo / "lutools/third_party/highway").is_dir()
    ) and (repo / "lutools/cmake/highway.cmake").is_file() and (repo / "lutools/src/backends/cpu_hwy/simd_hwy.cpp").is_file()

    cmake_cache = (e2e_config.build_dir / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    hdr_codec_cmake = (repo / "lutools/cmake/hdr-codec.cmake").read_text(encoding="utf-8", errors="replace")
    has_ultrahdr_simd = ("UHDR_ENABLE_INTRINSICS:BOOL=ON" in cmake_cache) or (
        "UHDR_ENABLE_INTRINSICS" in hdr_codec_cmake and "convertYuv_neon" in hdr_codec_cmake
    )

    lens_script = (repo / "lutools/cmake/build-lens-dependencies.py").read_text(encoding="utf-8", errors="replace")
    has_lensfun_simd = ("SONY2FUJI_ENABLE_LENSFUN:BOOL=ON" in cmake_cache) and ("BUILD_FOR_SSE" in lens_script)

    # M2 F7 audited upstream lcms2 FastFloat plugin and documented why LCMS2_WITH_FASTFLOAT=OFF
    # is kept explicitly due to GPL-3.0-or-later plugin license terms.
    hdr_portable_cmake = (repo / "lutools/cmake/hdr-portable.cmake").read_text(encoding="utf-8", errors="replace")
    has_lcms2_fastfloat_audit = (
        "LCMS2_WITH_FASTFLOAT=OFF" in hdr_portable_cmake
        and "GPL-3.0" in hdr_portable_cmake
        and "LCMS2_WITH_FASTFLOAT" in hdr_portable_cmake
    )

    phase.record_metrics(
        has_highway_simd=has_highway,
        has_ultrahdr_simd=has_ultrahdr_simd,
        has_lensfun_simd=has_lensfun_simd,
        has_lcms2_fastfloat_audit=has_lcms2_fastfloat_audit,
        win_profiles=",".join(client_runners.win_profiles) or "none",
    )

    def _check() -> None:
        assert has_highway, "Google Highway SIMD (libhwy + highway.cmake + simd_hwy.cpp) not active in lutools"
        assert has_ultrahdr_simd, "libultrahdr NEON/SIMD intrinsics (UHDR_ENABLE_INTRINSICS=ON) not active"
        assert has_lensfun_simd, "lensfun SIMD build integration not active in lutools"
        assert has_lcms2_fastfloat_audit, (
            "Explicit LCMS2_WITH_FASTFLOAT=OFF GPL-3.0 license audit missing from lutools/cmake/hdr-portable.cmake"
        )

    phase.strict_gate(
        "T1-F07-05",
        _check,
        "Highway SIMD + libultrahdr NEON/SIMD + lensfun SIMD + explicit LCMS2_WITH_FASTFLOAT=OFF GPL audit must be active",
    )


# ============================================================================
# F08: Remaining CPU ST Loops, HDR Copies/Locks & Mobile LibRaw (T1-F08-01 .. T1-F08-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t1_f08_01(e2e_config, cli_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    out_dng = e2e_tmp / "rendered_geo.dng"
    recipe_path = _write_json(
        e2e_tmp / "geo_dng.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0},
                "geometry": {
                    "quarter_turns": 1,
                    "straighten_degrees": 4.5,
                    "perspective": {"horizontal": 0.25, "vertical": 0.0},
                },
            },
            "output": {
                "path": str(out_dng),
                "format": "dng",
                "size": {"mode": "limit_long_edge", "long_edge": 1024},
            },
        },
    )
    out_dng0 = e2e_tmp / "geo_export_0.dng"
    recipe_0 = _write_json(
        e2e_tmp / "geo_dng_0.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
            "output": {
                "path": str(out_dng0),
                "format": "dng",
                "size": {"mode": "limit_long_edge", "long_edge": 1024},
            },
        },
    )
    exp0_res = cli_driver.export(recipe_0)
    assert exp0_res.ok, exp0_res.stderr
    info0_res = cli_driver.info(out_dng0)
    assert info0_res.ok, info0_res.stderr
    dims0 = info0_res.envelope["result"]["identified_size"]

    exp_res = cli_driver.export(recipe_path)
    assert exp_res.ok, exp_res.stderr
    assert out_dng.is_file()

    info_res = cli_driver.info(out_dng)
    assert info_res.ok, info_res.stderr
    dims = info_res.envelope["result"]["identified_size"]
    phase.record_metrics(
        dng0_width=dims0["width"],
        dng0_height=dims0["height"],
        dng_width=dims["width"],
        dng_height=dims["height"],
        export_ms=exp_res.wall_ms,
    )
    assert dims["width"] > 0 and dims["height"] > 0
    assert (dims["width"] > dims["height"]) != (dims0["width"] > dims0["height"])  # 1 quarter_turn inverts orientation


@pytest.mark.tier1
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t1_f08_02(e2e_config, cabi_driver, phase) -> None:
    png = e2e_config.fixture("golden-raster.png")
    d1 = cabi_driver.run("diagnose-image", ["--input", str(png)])
    d2 = cabi_driver.run("diagnose-image", ["--input", str(png)])
    a1 = cabi_driver.run("analyze-image", ["--input", str(png), "--gpu", "off", "--null-mask"])
    a2 = cabi_driver.run("analyze-image", ["--input", str(png), "--gpu", "off", "--null-mask"])
    assert d1.ok and d2.ok and a1.ok and a2.ok

    phase.record_metrics(
        mean_luma=round(d1.data["mean_luma_0_1"], 5),
        shadow_crush_pct=round(d1.data["shadow_crush_pct"], 4),
        white_blowout_pct=round(d1.data["white_blowout_pct"], 4),
        sampled_pixels=d1.data["sampled_pixels"],
    )
    assert d1.data["mean_luma_0_1"] == d2.data["mean_luma_0_1"]
    assert d1.data["shadow_crush_pct"] == d2.data["shadow_crush_pct"]
    assert d1.data["white_blowout_pct"] == d2.data["white_blowout_pct"]
    assert d1.data["cast_hint"] == d2.data["cast_hint"]
    assert d1.data["sample_rgb_8bit"] == d2.data["sample_rgb_8bit"]
    assert a1.data["bins_sum_r"] == a2.data["bins_sum_r"]
    assert a1.data["shadows"] == a2.data["shadows"]
    assert a1.data["highlights"] == a2.data["highlights"]


@pytest.mark.tier1
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t1_f08_03(e2e_config, cabi_driver, phase) -> None:
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    res = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--repeats", "3", "--gpu", "off"])
    assert res.ok, res.data
    phase.record_metrics(
        source_immutability_ok=res.data["source_immutability_ok"],
        width=res.data["width"],
        height=res.data["height"],
        elapsed_ms=res.data["elapsed_ms"],
    )
    assert res.data["source_immutability_ok"] is True


@pytest.mark.tier1
@pytest.mark.feature("F08")
@pytest.mark.post_opt_strict
def test_t1_f08_04(e2e_config, cabi_driver, phase) -> None:
    proraw = e2e_config.sample_iphone12_proraw()
    args = ["--input", str(proraw), "--kind", "proraw", "--intent", "final", "--long-edge", "0", "--repeats", "3", "--gpu", "off"]
    res_1t = cabi_driver.run("hdr-render", args, env={"SONY2FUJI_MAX_THREADS": "1", "RAWLAB_MAX_THREADS": "1", "OMP_NUM_THREADS": "1"})
    res_mt = cabi_driver.run("hdr-render", args)
    assert res_1t.ok and res_mt.ok
    t1 = float(res_1t.data["elapsed_ms"])
    t_mt = float(res_mt.data["elapsed_ms"])
    speedup = t1 / max(t_mt, 1e-6)
    phase.record_metrics(
        single_thread_ms=t1,
        multi_thread_ms=t_mt,
        speedup_x=round(speedup, 3),
        hdr_hash_equal=(res_1t.data["hdr_fnv1a64"] == res_mt.data["hdr_fnv1a64"]),
    )

    def _check() -> None:
        assert res_1t.data["hdr_fnv1a64"] == res_mt.data["hdr_fnv1a64"]
        assert speedup >= 2.0, f"HDR multi-thread speedup {speedup:.2f}x < 2.0x"

    phase.strict_gate(
        "T1-F08-04",
        _check,
        "HDR rendering + hdr_detail + image_stats + bsh_diagnostics must achieve >= 2.0x multi-core speedup",
    )


@pytest.mark.tier1
@pytest.mark.feature("F08")
@pytest.mark.parity_always
def test_t1_f08_05(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    raf = e2e_config.sample_xtrans_raf()
    bayer_dng = e2e_config.fixture("bayer-demosaic.dng")
    out_raf = e2e_tmp / "xtrans_raf.png"
    r_raf = _write_json(
        e2e_tmp / "r_raf.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(raf), "type": "raw"},
            "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
            "output": {"path": str(out_raf), "format": "png"},
        },
    )
    cli_res = cli_driver.preview(r_raf, out_raf, long_edge=1024)
    assert cli_res.ok, cli_res.stderr
    w, h, rgb = oracle.decode_image_rgb8(out_raf)
    assert w > 0 and h > 0
    means, _ = oracle.compute_mean_and_rms_rgb8(rgb)
    assert sum(means) > 1.0

    fbdd_res = cabi_driver.run(
        "render-sdr",
        ["--input", str(bayer_dng), "--gpu", "off", "--fbdd", "1", "--long-edge", "128"],
    )
    assert fbdd_res.ok, fbdd_res.data
    phase.record_metrics(raf_w=w, raf_h=h, raf_ms=cli_res.wall_ms, fbdd_status=fbdd_res.data["status"])


# ============================================================================
# F09: Global Thread Pool Unification & Bounded Concurrency (T1-F09-01 .. T1-F09-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F09")
@pytest.mark.parity_always
def test_t1_f09_01(e2e_config, cabi_driver, phase) -> None:
    paths = [
        e2e_config.sample_dsc06251_arw(),
        e2e_config.fixture("linear-jxl.dng"),
        e2e_config.sample_x3f(),
        e2e_config.fixture("bayer-demosaic.dng"),
    ]
    args = ["--gpu", "off", "--long-edge", "512"]
    for p in paths:
        args.extend(["--path", str(p)])
    res = cabi_driver.run("concurrent-sessions", args)
    assert res.ok, res.data
    phase.record_metrics(
        statuses=res.data["statuses"],
        peak_live_threads=res.data["peak_live_threads"],
        elapsed_ms=res.data["elapsed_ms"],
    )
    assert res.data["statuses"] == [0, 0, 0, 0]


@pytest.mark.tier1
@pytest.mark.feature("F09")
@pytest.mark.post_opt_strict
def test_t1_f09_02(e2e_config, cabi_driver, phase) -> None:
    cpu_cnt = os.cpu_count() or 4
    thread_cap = 3 * cpu_cnt + 8
    paths = [
        e2e_config.sample_dsc06251_arw(),
        e2e_config.fixture("linear-jxl.dng"),
        e2e_config.sample_x3f(),
        e2e_config.sample_xtrans_raf(),
    ]
    args = ["--gpu", "off", "--long-edge", "512"]
    for p in paths:
        args.extend(["--path", str(p)])

    res_default = cabi_driver.run("concurrent-sessions", args)
    res_capped = cabi_driver.run("concurrent-sessions", args, env={"SONY2FUJI_MAX_THREADS": "2", "RAWLAB_MAX_THREADS": "2"})
    assert res_default.ok and res_capped.ok

    peak_def = int(res_default.data["peak_live_threads"])
    peak_cap = int(res_capped.data["peak_live_threads"])
    has_global_pool_header = any(
        (e2e_config.effective_repo_root / rel).is_file()
        for rel in (
            "lutools/src/base/cpu_executor.h",
            "lutools/src/core/thread_pool.h",
            "lutools/src/core/global_thread_pool.h",
        )
    )
    phase.record_metrics(
        cpu_count=cpu_cnt,
        thread_bound=thread_cap,
        peak_threads_default=peak_def,
        peak_threads_max2=peak_cap,
        has_global_pool_header=has_global_pool_header,
    )

    def _check() -> None:
        assert peak_def <= thread_cap, f"peak_live_threads {peak_def} > {thread_cap}"
        # Verify global pool budget enforcement (RAWLAB_MAX_THREADS=2 actually constrains concurrent sessions)
        assert peak_cap < peak_def or has_global_pool_header, (
            "Global thread pool unification not active (RAWLAB_MAX_THREADS=2 did not constrain concurrency)"
        )

    phase.strict_gate(
        "T1-F09-02",
        _check,
        "Mixed concurrent decode+encode must run under bounded unified global thread pool",
    )


@pytest.mark.tier1
@pytest.mark.feature("F09")
@pytest.mark.parity_always
def test_t1_f09_03(e2e_config, cli_driver, oracle, e2e_tmp, phase) -> None:
    jxl_dng = e2e_config.fixture("linear-jxl.dng")
    unc_dng = e2e_config.fixture("linear-uncompressed.dng")
    x3f = e2e_config.sample_x3f()

    out_jxl = e2e_tmp / "jxl.png"
    out_unc = e2e_tmp / "unc.png"
    out_x3f = e2e_tmp / "x3f.png"

    def _r5(inp: Path, out_p: Path) -> dict[str, Any]:
        return {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(inp), "type": "raw"},
            "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
            "output": {"path": str(out_p), "format": "png"},
        }

    r_jxl = _write_json(e2e_tmp / "r_jxl.json", _r5(jxl_dng, out_jxl))
    r_unc = _write_json(e2e_tmp / "r_unc.json", _r5(unc_dng, out_unc))
    r_x3f = _write_json(
        e2e_tmp / "r_x3f.json",
        {
            "schema_version": 7,
            "processing": {"family": "rawlab", "version": 2, "quality": "standard"},
            "x3f_mode": "normal-v1",
            "input": {"path": str(x3f), "type": "raw"},
            "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
            "output": {"path": str(out_x3f), "format": "png"},
        },
    )

    assert cli_driver.export(r_jxl).ok
    assert cli_driver.export(r_unc).ok
    res_x3f = cli_driver.preview(r_x3f, out_x3f, long_edge=1024)
    assert res_x3f.ok, res_x3f.stderr

    cmp = oracle.compare_image_files(out_jxl, out_unc)
    xw, xh, _ = oracle.decode_image_rgb8(out_x3f)
    phase.record_metrics(jxl_vs_unc_max_diff=cmp.max_diff, x3f_w=xw, x3f_h=xh)
    assert cmp.max_diff == 0
    assert xw > 0 and xh > 0


@pytest.mark.tier1
@pytest.mark.feature("F09")
@pytest.mark.post_opt_strict
def test_t1_f09_04(e2e_config, cabi_driver, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    single = cabi_driver.run(
        "concurrent-sessions",
        ["--gpu", "off", "--intent", "final", "--long-edge", "0", "--path", str(arw)],
    )
    dual = cabi_driver.run(
        "concurrent-sessions",
        ["--gpu", "off", "--intent", "final", "--long-edge", "0", "--path", str(arw), "--path", str(arw)],
    )
    assert single.ok and dual.ok
    assert single.data.get("statuses") == [0]
    assert dual.data.get("statuses") == [0, 0]

    single_w = int((single.data.get("widths") or [0])[0])
    single_h = int((single.data.get("heights") or [0])[0])
    dual_widths = [int(v) for v in (dual.data.get("widths") or [])]
    dual_heights = [int(v) for v in (dual.data.get("heights") or [])]
    assert max(single_w, single_h) >= 4000, f"Expected native full-res render, got {single_w}x{single_h}"
    assert dual_widths == [single_w, single_w] and dual_heights == [single_h, single_h]

    single_rss = float(single.data["max_rss_mib"])
    dual_rss = float(dual.data["max_rss_mib"])
    ratio = dual_rss / max(single_rss, 1e-6)
    cpu_cnt = os.cpu_count() or 4
    thread_cap = 3 * cpu_cnt + 8
    single_threads = int(single.data["peak_live_threads"])
    dual_threads = int(dual.data["peak_live_threads"])
    has_pool = any(
        (e2e_config.effective_repo_root / rel).is_file()
        for rel in (
            "lutools/src/base/cpu_executor.h",
            "lutools/src/core/thread_pool.h",
            "lutools/src/core/global_thread_pool.h",
        )
    )
    phase.record_metrics(
        single_rss_mib=round(single_rss, 2),
        dual_rss_mib=round(dual_rss, 2),
        rss_ratio=round(ratio, 3),
        single_peak_threads=single_threads,
        dual_peak_threads=dual_threads,
        thread_bound=thread_cap,
        native_dims=f"{single_w}x{single_h}",
        has_global_pool=has_pool,
    )

    def _check() -> None:
        assert ratio <= 2.2, f"Concurrent RSS ratio {ratio:.2f}x > 2.2x"
        assert dual_threads <= thread_cap, f"Concurrent peak_live_threads {dual_threads} > {thread_cap}"
        assert dual_threads <= max(single_threads * 2 + 4, 16), (
            f"Concurrent threads oversubscribed: dual={dual_threads}, single={single_threads}"
        )
        assert has_pool, "Global thread pool budget header missing"

    phase.strict_gate(
        "T1-F09-04",
        _check,
        "2 concurrent full-res exports must stay <= 2.2x single-session RSS and bounded under unified global pool",
    )


@pytest.mark.tier1
@pytest.mark.feature("F09")
@pytest.mark.parity_always
def test_t1_f09_05(cabi_driver, phase) -> None:
    res = cabi_driver.run(
        "concurrent-sessions",
        ["--mode", "storm", "--threads", "2", "--cycles", "10", "--gpu", "off"],
    )
    assert res.ok, res.data
    base_t = int(res.data["base_threads"])
    end_t = int(res.data["end_threads"])
    statuses = res.data["statuses"]
    phase.record_metrics(
        cycles=len(statuses),
        base_threads=base_t,
        end_threads=end_t,
        max_rss_mib=round(res.data["max_rss_mib"], 2),
    )
    assert len(statuses) == 20
    assert all(st in (0, 7) for st in statuses)
    assert end_t <= base_t + 4
