"""Offline spectral film baker producing ``film_pack_v4.rfilm`` (A1).

Bakes all 20 film stocks and 10 print LUTs from self-digitized A0a/A0b/A0c
primary curves, CIE standards, luce-develop Status A/M, and Apache-2.0 reflectance
priors. Zero proprietary LUTs or external closed assets are referenced.
"""

from __future__ import annotations

import json
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import numpy as np

from . import DATA_DIR
from .calibration_tables import (
    BW_CALIBRATION,
    CNEG_CALIBRATION,
    PRINT_CALIBRATION,
    REVERSAL_CALIBRATION,
)
from .diffusion_bake import assert_zero_trademarks
from .spectral_model import (
    StockBakeConfig,
    bake_bw_print_lut,
    bake_bw_stock_lut,
    bake_color_negative_stock_lut,
    bake_color_print_lut,
    bake_reversal_lightbox_lut,
    bake_reversal_stock_lut,
    load_bw_material,
    load_color_material,
)
from .spectral_prior import ReflectancePriorTable
from .standards import load_standard_tables

RFLM_MAGIC = b"RFLM"
RFLM_VERSION_V4 = 4
PACK_FLAG_PRINT_LINEAR_SRGB = 1
LUT_SIZE = 33

# Baseline previous v3 pack size (bytes); v4 pack must stay <= 2x this size.
PREVIOUS_V3_PACK_BYTES = 8_196_912
MAX_V4_PACK_BYTES = PREVIOUS_V3_PACK_BYTES * 2


@dataclass(frozen=True)
class BakedStockEntry:
    stock_id: str
    display_name: str
    system: str
    default_print: str
    lut_index: int
    use_c2c: bool
    is_bw: bool
    is_reversal: bool
    is_free: bool
    unbacked_halation: bool
    since_major: int
    base_ev: float
    native_iso: float
    grain_factor: float
    hal_default_amount: float
    hal_default_amber: float


def _stock_flags(e: BakedStockEntry) -> int:
    flags = 0
    if e.use_c2c:
        flags |= 1
    if e.is_bw:
        flags |= 2
    if e.is_reversal:
        flags |= 4
    if e.is_free:
        flags |= 8
    if e.unbacked_halation:
        flags |= 16
    flags |= (e.since_major & 0xFF) << 8
    return flags


def write_film_pack_v4(
    out_path: Path,
    stocks: list[BakedStockEntry],
    stock_luts: list[np.ndarray],
    prints: list[tuple[str, np.ndarray]],
    lut_size: int = LUT_SIZE,
    pack_flags: int = PACK_FLAG_PRINT_LINEAR_SRGB,
) -> Path:
    assert_zero_trademarks([s.display_name for s in stocks])
    # Display names must also never expose raw trademarked cine-still names.
    for s in stocks:
        if "cinestill" in s.display_name.lower():
            raise ValueError(f"Stock display_name must not expose trademark: {s.display_name!r}")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    buf = bytearray()
    buf += struct.pack(
        "<4s6I",
        RFLM_MAGIC,
        RFLM_VERSION_V4,
        len(stocks),
        len(stock_luts),
        len(prints),
        lut_size,
        pack_flags,
    )
    for s in stocks:
        n_b = s.stock_id.encode("utf-8")
        d_b = s.display_name.encode("utf-8")
        sys_b = s.system.encode("utf-8")
        prn_b = s.default_print.encode("utf-8")
        if len(n_b) >= 48 or len(d_b) >= 48 or len(sys_b) >= 32 or len(prn_b) >= 32:
            raise ValueError(f"Stock string field overflow for {s.stock_id!r}")
        buf += struct.pack(
            "<48s48s32s32sII5f",
            n_b,
            d_b,
            sys_b,
            prn_b,
            s.lut_index,
            _stock_flags(s),
            float(s.base_ev),
            float(s.native_iso),
            float(s.grain_factor),
            float(s.hal_default_amount),
            float(s.hal_default_amber),
        )

    expected_shape = (lut_size, lut_size, lut_size, 3)
    for lut in stock_luts:
        if lut.shape != expected_shape:
            raise ValueError(f"Unexpected stock LUT shape {lut.shape}")
        buf += np.asarray(lut, dtype=np.float16).tobytes(order="C")

    for pid, plut in prints:
        pid_b = pid.encode("utf-8")
        if len(pid_b) >= 32:
            raise ValueError(f"Print name overflow: {pid!r}")
        if plut.shape != expected_shape:
            raise ValueError(f"Unexpected print LUT shape {plut.shape} for {pid!r}")
        buf += struct.pack("<32s", pid_b)
        buf += np.asarray(plut, dtype=np.float16).tobytes(order="C")

    out_path.write_bytes(buf)
    size_bytes = out_path.stat().st_size
    if size_bytes > MAX_V4_PACK_BYTES:
        raise RuntimeError(
            f"{out_path} size {size_bytes} bytes exceeds 2x v3 pack budget ({MAX_V4_PACK_BYTES} bytes)"
        )
    return out_path


def read_film_pack_v4(path: Path) -> dict[str, Any]:
    data = path.read_bytes()
    magic, version, n_stocks, n_luts, n_prints, lut_size, pack_flags = struct.unpack_from("<4s6I", data, 0)
    if magic != RFLM_MAGIC or version != RFLM_VERSION_V4:
        raise ValueError(f"Invalid RFLM v4 header in {path}: {magic!r} v{version}")
    offset = 28
    stocks: list[BakedStockEntry] = []
    for _ in range(n_stocks):
        (
            n_b,
            d_b,
            sys_b,
            prn_b,
            lut_idx,
            flags,
            base_ev,
            native_iso,
            grain_factor,
            hal_amt,
            hal_amb,
        ) = struct.unpack_from("<48s48s32s32sII5f", data, offset)
        offset += 188
        since_major = (flags >> 8) & 0xFF
        if since_major == 0:
            since_major = 1
        stocks.append(
            BakedStockEntry(
                stock_id=n_b.split(b"\x00", 1)[0].decode("utf-8"),
                display_name=d_b.split(b"\x00", 1)[0].decode("utf-8"),
                system=sys_b.split(b"\x00", 1)[0].decode("utf-8"),
                default_print=prn_b.split(b"\x00", 1)[0].decode("utf-8"),
                lut_index=lut_idx,
                use_c2c=bool(flags & 1),
                is_bw=bool(flags & 2),
                is_reversal=bool(flags & 4),
                is_free=bool(flags & 8),
                unbacked_halation=bool(flags & 16),
                since_major=since_major,
                base_ev=base_ev,
                native_iso=native_iso,
                grain_factor=grain_factor,
                hal_default_amount=hal_amt,
                hal_default_amber=hal_amb,
            )
        )
    count = lut_size * lut_size * lut_size * 3
    lut_bytes = count * 2
    stock_luts: list[np.ndarray] = []
    for _ in range(n_luts):
        arr = np.frombuffer(data, dtype=np.float16, count=count, offset=offset).astype(np.float32)
        stock_luts.append(arr.reshape(lut_size, lut_size, lut_size, 3))
        offset += lut_bytes
    prints: dict[str, np.ndarray] = {}
    for _ in range(n_prints):
        pid_b = struct.unpack_from("<32s", data, offset)[0]
        offset += 32
        pid = pid_b.split(b"\x00", 1)[0].decode("utf-8")
        arr = np.frombuffer(data, dtype=np.float16, count=count, offset=offset).astype(np.float32)
        prints[pid] = arr.reshape(lut_size, lut_size, lut_size, 3)
        offset += lut_bytes
    return {
        "version": version,
        "pack_flags": pack_flags,
        "lut_size": lut_size,
        "stocks": stocks,
        "stock_luts": stock_luts,
        "prints": prints,
    }


def _parse_tone_knots(raw: Any) -> tuple[float, ...] | tuple[tuple[float, ...], ...] | None:
    if raw is None:
        return None
    if raw and isinstance(raw[0], (list, tuple)):
        return tuple(tuple(float(v) for v in row) for row in raw)
    return tuple(float(v) for v in raw)


def bake_film_pack(
    out_dir: Path,
    cache_dir: Path | None = None,
    data_dir: Path = DATA_DIR,
    lut_size: int = LUT_SIZE,
) -> tuple[Path, dict[str, Any]]:
    tables = load_standard_tables(cache_dir=cache_dir)
    prior = ReflectancePriorTable(tables)

    # Canonical templates and printing papers
    v5207 = load_color_material("kodak-vision3-250d-5207", tables, data_dir=data_dir)
    v5219 = load_color_material("kodak-vision3-500t-5219", tables, data_dir=data_dir)
    v5203 = load_color_material("kodak-vision3-50d-5203", tables, data_dir=data_dir)
    v5213 = load_color_material("kodak-vision3-200t-5213", tables, data_dir=data_dir)

    portra_160 = load_color_material(
        "kodak-portra-160", tables, data_dir=data_dir, template_dyes=v5207.dyes
    )
    portra_400 = load_color_material(
        "kodak-portra-400", tables, data_dir=data_dir, template_dyes=v5207.dyes
    )
    portra_800 = load_color_material(
        "kodak-portra-800",
        tables,
        data_dir=data_dir,
        char_chart_substr="ei800",
        template_dyes=v5207.dyes,
    )
    gold_200 = load_color_material(
        "kodak-gold-200", tables, data_dir=data_dir, template_dyes=v5207.dyes
    )
    ektar_100 = load_color_material(
        "kodak-ektar-100", tables, data_dir=data_dir, template_dyes=v5207.dyes
    )

    endura = load_color_material("kodak-endura-premier", tables, data_dir=data_dir)
    crystal_archive = load_color_material(
        "fujifilm-crystal-archive",
        tables,
        data_dir=data_dir,
        char_override_from="kodak-endura-premier",
        extra_rules=("crystal_archive_characteristic_inferred_from_endura_premier",),
    )
    print_2383 = load_color_material("kodak-vision-2383", tables, data_dir=data_dir)
    print_2393 = load_color_material("kodak-vision-premier-2393", tables, data_dir=data_dir)

    velvia_50 = load_color_material("fujifilm-velvia-50", tables, data_dir=data_dir)
    velvia_100 = load_color_material("fujifilm-velvia-100", tables, data_dir=data_dir)
    provia_100f = load_color_material("fujifilm-provia-100f", tables, data_dir=data_dir)
    ektachrome_e100 = load_color_material("kodak-ektachrome-e100", tables, data_dir=data_dir)

    delta_400 = load_bw_material("ilford-delta-400", tables, data_dir=data_dir)
    trix_400 = load_bw_material(
        "kodak-tri-x-400",
        tables,
        data_dir=data_dir,
        char_chart_substr="35mm-d76",
        char_curve_label="8_min",
        sens_curve_label="d_1_0_above_fog",
    )
    hp5_400 = load_bw_material("ilford-hp5-plus", tables, data_dir=data_dir)
    acros_100ii = load_bw_material(
        "fujifilm-acros-100-ii",
        tables,
        data_dir=data_dir,
        char_chart_substr="characteristic-d76",
        char_curve_label="7_min",
    )
    mg_paper = load_bw_material(
        "ilford-multigrade-fb-classic",
        tables,
        data_dir=data_dir,
        char_chart_substr="grades-00-3",
        char_curve_label="grade_2",
    )

    stocks: list[BakedStockEntry] = []
    stock_luts: list[np.ndarray] = []
    stock_meta: list[dict[str, Any]] = []
    reversal_meta: dict[str, dict[str, Any]] = {}

    # All 20 v21 stock IDs organized cleanly across PhotoColor, Vision3, PhotoReversal, PhotoBW
    cneg_defs = [
        ("Portra 160", "Portra 160", "PhotoColor", "photocolor_std", portra_160, endura, 160.0, 0.87, True, False, 0.60, 0.26, ()),
        ("Portra 400", "Portra 400", "PhotoColor", "photocolor_std", portra_400, endura, 400.0, 0.90, False, False, 0.65, 0.26, ()),
        ("Portra 800", "Portra 800", "PhotoColor", "photocolor_std", portra_800, endura, 800.0, 1.03, False, False, 0.68, 0.26, ()),
        ("Gold 200", "Gold 200", "PhotoColor", "photocolor_std", gold_200, endura, 200.0, 1.04, False, False, 0.65, 0.26, ()),
        ("Ektar 100", "Ektar 100", "PhotoColor", "photocolor_std", ektar_100, endura, 100.0, 0.76, False, False, 0.62, 0.26, ()),
        # D2 Option A: ColorPlus 200 derived from digitized Gold 200 (E-7022) with independent
        # parametric tone/color calibration.
        ("ColorPlus 200", "ColorPlus 200", "PhotoColor", "photocolor_std", gold_200, endura, 200.0, 1.11, False, False, 0.65, 0.26,
         ("d2_option_a_derived_from_kodak_gold_200", "colorplus_calibrated_interlayer_and_warm_highlight_print_balance")),
        # D1: Halation-free stocks derived from Vision3 500T / 250D with enhanced unbacked halation defaults
        ("CineStill 800T", "800T Halation-Free", "PhotoColor", "photocolor_std", v5219, endura, 800.0, 1.06, False, True, 1.35, 0.22,
         ("d1_derived_from_vision3_500t_5219_remjet_removed", "d5_preserve_v21_stock_id_descriptive_display_name", "unbacked_emulsion_enhanced_halation_default_1_35")),
        ("CineStill 400D", "400D Halation-Free", "PhotoColor", "photocolor_std", v5207, endura, 400.0, 0.97, False, True, 1.30, 0.24,
         ("d1_derived_from_vision3_250d_5207_remjet_removed", "d5_preserve_v21_stock_id_descriptive_display_name", "unbacked_emulsion_enhanced_halation_default_1_30")),
        ("50D", "50D", "Vision3", "vv83_v3_std", v5203, print_2383, 50.0, 0.71, False, False, 0.60, 0.26, ()),
        ("200T", "200T", "Vision3", "vv83_v3_std", v5213, print_2383, 200.0, 0.73, False, False, 0.62, 0.26, ()),
        ("250D", "250D", "Vision3", "vv83_v3_std", v5207, print_2383, 250.0, 0.77, False, False, 0.64, 0.26, ()),
        ("500T", "500T", "Vision3", "vv83_v3_std", v5219, print_2383, 500.0, 0.82, False, False, 0.68, 0.26, ()),
    ]
    color_neg_specs: list[tuple[StockBakeConfig, Any, Any]] = []
    for sid, dname, sys_name, def_prn, mat, def_paper, iso, grain_f, is_free, unbacked, hal_amt, hal_amb, xrules in cneg_defs:
        cal = CNEG_CALIBRATION[sid]
        color_neg_specs.append((
            StockBakeConfig(
                stock_id=sid,
                display_name=dname,
                system=sys_name,
                default_print=def_prn,
                material_id=mat.material_id,
                native_iso=iso,
                grain_factor=grain_f,
                is_free=is_free,
                unbacked_halation=unbacked,
                hal_default_amount=hal_amt,
                hal_default_amber=hal_amb,
                dir_strength=float(cal["dir_strength"]),
                gamma_scale=1.0,
                illuminant_cct=float(cal["cct"]),
                exposure_offset_ev=float(cal["exposure_offset_ev"]),
                exposure_matrix=tuple(tuple(float(v) for v in r) for r in cal["exposure_matrix"]),
                log_h_matrix=tuple(tuple(float(v) for v in r) for r in cal["log_h_matrix"]),
                print_balance_rgb=tuple(float(v) for v in cal["print_balance_rgb"]),
                tone_knots_lh=_parse_tone_knots(cal["tone_knots_lh"]),
                chroma_interlayer=tuple(tuple(float(v) for v in r) for r in cal["chroma_interlayer"]),
                extra_rules=xrules,
            ),
            mat,
            def_paper,
        ))

    for cfg, mat, def_paper in color_neg_specs:
        lut, meta = bake_color_negative_stock_lut(
            cfg, mat, tables, prior, canonical_paper=def_paper, lut_size=lut_size
        )
        lut_idx = len(stock_luts)
        stock_luts.append(lut)
        stock_meta.append(meta)
        stocks.append(
            BakedStockEntry(
                stock_id=cfg.stock_id,
                display_name=cfg.display_name,
                system=cfg.system,
                default_print=cfg.default_print,
                lut_index=lut_idx,
                use_c2c=False,
                is_bw=False,
                is_reversal=False,
                is_free=cfg.is_free,
                unbacked_halation=cfg.unbacked_halation,
                since_major=cfg.since_major,
                base_ev=0.0,
                native_iso=cfg.native_iso,
                grain_factor=cfg.grain_factor,
                hal_default_amount=cfg.hal_default_amount,
                hal_default_amber=cfg.hal_default_amber,
            )
        )

    # Reversal Slide line (calibrated spectral overlap, interlayer matrices, and D50 lightbox gray point)
    reversal_defs = [
        ("Velvia 50", velvia_50, "reversal_velvia50", 50.0, 1.16),
        ("Velvia 100", velvia_100, "reversal_velvia100", 100.0, 1.01),
        ("Provia 100F", provia_100f, "reversal_provia100f", 100.0, 1.11),
        ("Ektachrome 100", ektachrome_e100, "reversal_ektachrome", 100.0, 1.12),
    ]
    for sid, mat, def_print, iso, grain_f in reversal_defs:
        cal = REVERSAL_CALIBRATION[sid]
        cfg = StockBakeConfig(
            stock_id=sid,
            display_name=sid,
            system="PhotoReversal",
            default_print=def_print,
            material_id=mat.material_id,
            native_iso=iso,
            grain_factor=grain_f,
            hal_default_amount=0.45,
            hal_default_amber=0.22,
            dir_strength=float(cal["dir_strength"]),
            gamma_scale=1.0,
            illuminant_cct=5500.0,
            exposure_offset_ev=float(cal["exposure_offset_ev"]),
            target_gray_y=float(cal["target_gray_y"]),
            exposure_matrix=tuple(tuple(float(v) for v in r) for r in cal["exposure_matrix"]),
            log_h_matrix=tuple(tuple(float(v) for v in r) for r in cal["log_h_matrix"]),
            channel_offset=tuple(float(v) for v in cal["channel_offset"]),
            tone_knots_lh=_parse_tone_knots(cal["tone_knots_lh"]),
            chroma_interlayer=tuple(tuple(float(v) for v in r) for r in cal["chroma_interlayer"]),
        )
        lut, meta = bake_reversal_stock_lut(cfg, mat, tables, prior, lut_size=lut_size)
        lut_idx = len(stock_luts)
        stock_luts.append(lut)
        stock_meta.append(meta)
        reversal_meta[def_print] = {
            "stock_id": sid,
            "mat": mat,
            "max_dyes_rgb": meta["max_dyes_rgb"],
            "black_floor_flare": float(cal["black_floor_flare"]),
            "surround_power": float(cal["surround_power"]),
        }
        stocks.append(
            BakedStockEntry(
                stock_id=sid,
                display_name=sid,
                system=cfg.system,
                default_print=cfg.default_print,
                lut_index=lut_idx,
                use_c2c=False,
                is_bw=False,
                is_reversal=True,
                is_free=False,
                unbacked_halation=False,
                since_major=1,
                base_ev=0.0,
                native_iso=iso,
                grain_factor=grain_f,
                hal_default_amount=cfg.hal_default_amount,
                hal_default_amber=cfg.hal_default_amber,
            )
        )

    # B&W Negative line (calibrated per-stock characteristic speed, contrast gamma, and latitude)
    bw_defs = [
        ("Delta 400", delta_400, 400.0, 1.30, False),
        ("Tri-X 400", trix_400, 400.0, 1.78, True),
        ("HP5 400", hp5_400, 400.0, 1.72, False),
        ("Acros 100II", acros_100ii, 100.0, 0.88, False),
    ]
    for sid, mat, iso, grain_f, is_free in bw_defs:
        cal = BW_CALIBRATION[sid]
        bw_mix = cal.get("bw_rgb_mix")
        cfg = StockBakeConfig(
            stock_id=sid,
            display_name=sid,
            system="PhotoBW",
            default_print="photobw_std",
            material_id=mat.material_id,
            native_iso=iso,
            grain_factor=grain_f,
            is_free=is_free,
            hal_default_amount=0.40,
            hal_default_amber=0.18,
            illuminant_cct=5500.0,
            exposure_offset_ev=float(cal["exposure_offset_ev"]),
            gamma_scale=float(cal["gamma_scale"]),
            toe_lift=float(cal["toe_lift"]),
            tone_knots_lh=tuple(float(v) for v in cal["tone_knots_lh"]),
            bw_rgb_mix=(
                (float(bw_mix[0]), (float(bw_mix[1][0]), float(bw_mix[1][1]), float(bw_mix[1][2])))
                if bw_mix is not None
                else None
            ),
        )
        lut, meta = bake_bw_stock_lut(cfg, mat, tables, prior, lut_size=lut_size)
        lut_idx = len(stock_luts)
        stock_luts.append(lut)
        stock_meta.append(meta)
        stocks.append(
            BakedStockEntry(
                stock_id=sid,
                display_name=sid,
                system="PhotoBW",
                default_print="photobw_std",
                lut_index=lut_idx,
                use_c2c=False,
                is_bw=True,
                is_reversal=False,
                is_free=is_free,
                unbacked_halation=False,
                since_major=1,
                base_ev=0.0,
                native_iso=iso,
                grain_factor=grain_f,
                hal_default_amount=0.40,
                hal_default_amber=0.18,
            )
        )

    # Bake 10 Prints (calibrated contrast_scale, optical flare, highlight shoulder, and filter balance)
    prints_list: list[tuple[str, np.ndarray]] = []
    print_meta: list[dict[str, Any]] = []

    color_print_papers = [
        ("photocolor_std", endura, v5207),
        ("photocolor_ext", crystal_archive, v5207),
        ("vv83_v3_std", print_2383, v5207),
        ("vv83_v3_ext", print_2393, v5207),
        ("vv83_v3_neutral", print_2383, v5207),
    ]
    for pid, paper, canon_neg in color_print_papers:
        pc = PRINT_CALIBRATION[pid]
        plut, pmeta = bake_color_print_lut(
            pid,
            paper,
            tables,
            canon_neg,
            view_cct=float(pc["view_cct"]),
            neutral_balance=bool(pc["neutral_balance"]),
            contrast_scale=float(pc["contrast_scale"]),
            flare=float(pc["flare"]),
            target_gray_status_a=float(pc["target_gray_status_a"]),
            crosstalk_blend=float(pc["crosstalk_blend"]),
            highlight_shoulder=float(pc["highlight_shoulder"]),
            gray_balance_log_h=tuple(float(v) for v in pc["gray_balance_log_h"]),
            shadow_knee=float(pc["shadow_knee"]),
            shadow_span=float(pc["shadow_span"]),
            lut_size=lut_size,
        )
        prints_list.append((pid, plut))
        print_meta.append(pmeta)

    for pid in ("reversal_velvia50", "reversal_velvia100", "reversal_provia100f", "reversal_ektachrome"):
        rm = reversal_meta[pid]
        plut, pmeta = bake_reversal_lightbox_lut(
            pid,
            rm["mat"],
            rm["max_dyes_rgb"],
            tables,
            black_floor_flare=rm["black_floor_flare"],
            surround_power=rm["surround_power"],
            lut_size=lut_size,
        )
        prints_list.append((pid, plut))
        print_meta.append(pmeta)

    bw_plut, bw_pmeta = bake_bw_print_lut("photobw_std", mg_paper, lut_size=lut_size)
    prints_list.append(("photobw_std", bw_plut))
    print_meta.append(bw_pmeta)

    out_path = write_film_pack_v4(out_dir / "film_pack_v4.rfilm", stocks, stock_luts, prints_list, lut_size=lut_size)
    manifest = {
        "format": "RFLM",
        "version": RFLM_VERSION_V4,
        "pack_flags": PACK_FLAG_PRINT_LINEAR_SRGB,
        "lut_size": lut_size,
        "bytes": out_path.stat().st_size,
        "previous_v3_bytes": PREVIOUS_V3_PACK_BYTES,
        "size_ratio_vs_v3": round(out_path.stat().st_size / PREVIOUS_V3_PACK_BYTES, 4),
        "stock_count": len(stocks),
        "print_count": len(prints_list),
        "stocks": stock_meta,
        "prints": print_meta,
    }
    (out_dir / "pack_manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return out_path, manifest
