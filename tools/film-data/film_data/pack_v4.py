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
    color_neg_specs: list[tuple[StockBakeConfig, Any, Any]] = [
        (
            StockBakeConfig(
                stock_id="Portra 160",
                display_name="Portra 160",
                system="PhotoColor",
                default_print="photocolor_std",
                material_id=portra_160.material_id,
                native_iso=160.0,
                grain_factor=0.94,
                is_free=True,
                hal_default_amount=0.60,
                dir_strength=0.015,
                gamma_scale=1.0,
                illuminant_cct=5500.0,
                exposure_offset_ev=-0.50,
                exposure_matrix=(
                    (1.0, 0.3451, 0.1137),
                    (0.0, 1.0, 0.0),
                    (0.031, 0.0208, 1.0),
                ),
                log_h_matrix=(
                    (1.7566, -0.4712, -0.2476),
                    (-0.1232, 1.5252, -0.1887),
                    (0.1635, -0.2129, 1.1470),
                ),
                print_balance_rgb=(-0.0346, -0.0475, -0.0186),
            ),
            portra_160,
            endura,
        ),
        (
            StockBakeConfig(
                stock_id="Portra 400",
                display_name="Portra 400",
                system="PhotoColor",
                default_print="photocolor_std",
                material_id=portra_400.material_id,
                native_iso=400.0,
                grain_factor=1.10,
                hal_default_amount=0.65,
                dir_strength=0.002,
                gamma_scale=1.0,
                illuminant_cct=5500.0,
                exposure_offset_ev=-0.358,
                exposure_matrix=(
                    (1.0, 0.1816, 0.0874),
                    (0.0, 1.0, 0.0),
                    (0.1510, 0.1633, 1.0),
                ),
                log_h_matrix=(
                    (1.3256, -0.2392, -0.1999),
                    (-0.0890, 1.3816, -0.1525),
                    (-0.2297, -0.1423, 1.4539),
                ),
                print_balance_rgb=(-0.0428, -0.0531, -0.0197),
            ),
            portra_400,
            endura,
        ),
        (
            StockBakeConfig(
                stock_id="Portra 800",
                display_name="Portra 800",
                system="PhotoColor",
                default_print="photocolor_std",
                material_id=portra_800.material_id,
                native_iso=800.0,
                grain_factor=1.29,
                hal_default_amount=0.68,
                dir_strength=0.036,
                gamma_scale=1.0,
                illuminant_cct=5500.0,
                exposure_offset_ev=-0.261,
                exposure_matrix=(
                    (1.0, 0.0483, 0.0526),
                    (0.0, 1.0, 0.0),
                    (0.1733, 0.3020, 1.0),
                ),
                log_h_matrix=(
                    (1.2659, -0.1550, -0.1986),
                    (-0.0692, 1.3636, -0.1173),
                    (-0.1325, -0.3435, 1.5867),
                ),
                print_balance_rgb=(-0.0303, -0.0438, -0.0159),
            ),
            portra_800,
            endura,
        ),
        (
            StockBakeConfig(
                stock_id="Gold 200",
                display_name="Gold 200",
                system="PhotoColor",
                default_print="photocolor_std",
                material_id=gold_200.material_id,
                native_iso=200.0,
                grain_factor=1.27,
                hal_default_amount=0.65,
                dir_strength=0.448,
                gamma_scale=1.0,
                illuminant_cct=5500.0,
                exposure_offset_ev=0.187,
                exposure_matrix=(
                    (1.0, 0.1101, 0.0994),
                    (0.0, 1.0, 0.0),
                    (0.0830, 0.2187, 1.0),
                ),
                log_h_matrix=(
                    (1.4213, -0.3126, -0.1849),
                    (-0.2301, 1.3468, 0.0239),
                    (-0.1462, -0.3337, 1.4919),
                ),
                print_balance_rgb=(-0.0269, -0.0489, -0.0119),
            ),
            gold_200,
            endura,
        ),
        (
            StockBakeConfig(
                stock_id="Ektar 100",
                display_name="Ektar 100",
                system="PhotoColor",
                default_print="photocolor_std",
                material_id=ektar_100.material_id,
                native_iso=100.0,
                grain_factor=0.82,
                hal_default_amount=0.62,
                dir_strength=0.048,
                gamma_scale=1.0,
                illuminant_cct=5500.0,
                exposure_offset_ev=-0.464,
                exposure_matrix=(
                    (1.0, 0.1159, 0.2018),
                    (0.0, 1.0, 0.0),
                    (0.0982, 0.0002, 1.0),
                ),
                log_h_matrix=(
                    (1.5984, -0.0251, -0.4353),
                    (-0.1123, 1.6359, -0.0983),
                    (-0.0991, -0.1064, 1.4601),
                ),
                print_balance_rgb=(-0.0287, -0.0415, -0.0234),
            ),
            ektar_100,
            endura,
        ),
        # D2 Option A: ColorPlus 200 derived from digitized Gold 200 (E-7022) with independent
        # parametric tone/color calibration (softer shadow toe, gentler contrast, warmer highlight print balance).
        (
            StockBakeConfig(
                stock_id="ColorPlus 200",
                display_name="ColorPlus 200",
                system="PhotoColor",
                default_print="photocolor_std",
                material_id=gold_200.material_id,
                native_iso=200.0,
                grain_factor=1.29,
                hal_default_amount=0.65,
                dir_strength=0.448,
                gamma_scale=1.0,
                illuminant_cct=5500.0,
                exposure_offset_ev=0.230,
                exposure_matrix=(
                    (1.0, 0.1263, 0.1182),
                    (0.0, 1.0, 0.0),
                    (0.0748, 0.1875, 1.0),
                ),
                log_h_matrix=(
                    (1.5331, -0.3124, -0.2670),
                    (-0.2425, 1.4168, 0.0005),
                    (-0.1352, -0.3053, 1.5136),
                ),
                print_balance_rgb=(-0.0210, -0.0368, 0.0028),
                extra_rules=(
                    "d2_option_a_derived_from_kodak_gold_200",
                    "colorplus_calibrated_interlayer_and_warm_highlight_print_balance",
                ),
            ),
            gold_200,
            endura,
        ),
        # D1: Halation-free stocks derived from Vision3 500T / 250D with enhanced unbacked halation defaults
        (
            StockBakeConfig(
                stock_id="CineStill 800T",
                display_name="800T Halation-Free",
                system="PhotoColor",
                default_print="photocolor_std",
                material_id=v5219.material_id,
                native_iso=800.0,
                grain_factor=1.31,
                unbacked_halation=True,
                hal_default_amount=1.35,
                hal_default_amber=0.22,
                dir_strength=0.054,
                gamma_scale=1.0,
                illuminant_cct=3200.0,
                exposure_offset_ev=0.0,
                exposure_matrix=(
                    (1.0, 0.0360, 0.0960),
                    (0.0, 1.0, 0.0),
                    (0.0440, 0.1880, 1.0),
                ),
                log_h_matrix=(
                    (1.4376, 0.1378, -0.4177),
                    (0.0306, 1.4365, -0.0916),
                    (-0.0395, -0.2568, 1.5769),
                ),
                print_balance_rgb=(-0.0331, -0.0423, -0.0105),
                extra_rules=(
                    "d1_derived_from_vision3_500t_5219_remjet_removed",
                    "d5_preserve_v21_stock_id_descriptive_display_name",
                    "unbacked_emulsion_enhanced_halation_default_1_35",
                ),
            ),
            v5219,
            endura,
        ),
        (
            StockBakeConfig(
                stock_id="CineStill 400D",
                display_name="400D Halation-Free",
                system="PhotoColor",
                default_print="photocolor_std",
                material_id=v5207.material_id,
                native_iso=400.0,
                grain_factor=1.14,
                unbacked_halation=True,
                hal_default_amount=1.30,
                hal_default_amber=0.24,
                dir_strength=0.094,
                gamma_scale=1.0,
                illuminant_cct=5500.0,
                exposure_offset_ev=0.383,
                exposure_matrix=(
                    (1.0, 0.1327, 0.0997),
                    (0.0, 1.0, 0.0),
                    (0.0735, 0.2132, 1.0),
                ),
                log_h_matrix=(
                    (1.5401, -0.0725, -0.2750),
                    (-0.0195, 1.4464, -0.0005),
                    (-0.1228, -0.1586, 1.6008),
                ),
                print_balance_rgb=(-0.0327, -0.0473, -0.0064),
                extra_rules=(
                    "d1_derived_from_vision3_250d_5207_remjet_removed",
                    "d5_preserve_v21_stock_id_descriptive_display_name",
                    "unbacked_emulsion_enhanced_halation_default_1_30",
                ),
            ),
            v5207,
            endura,
        ),
        # Vision3 Cinema line (printed on Vision 2383 by default; tungsten 3200K for T-stocks, daylight 5500K for D-stocks)
        (
            StockBakeConfig(
                stock_id="50D",
                display_name="50D",
                system="Vision3",
                default_print="vv83_v3_std",
                material_id=v5203.material_id,
                native_iso=50.0,
                grain_factor=0.72,
                hal_default_amount=0.60,
                dir_strength=0.145,
                gamma_scale=1.0,
                toe_lift=0.141,
                illuminant_cct=5500.0,
                exposure_offset_ev=-0.030,
                exposure_matrix=(
                    (1.0, 0.0, 0.0010),
                    (0.0291, 1.0, 0.0),
                    (0.0012, 0.0065, 1.0),
                ),
                log_h_matrix=(
                    (1.1096, -0.0488, 0.1273),
                    (-0.0908, 1.2998, -0.0287),
                    (-0.0671, -0.0290, 1.2541),
                ),
                print_balance_rgb=(-0.0341, -0.0591, -0.0597),
            ),
            v5203,
            print_2383,
        ),
        (
            StockBakeConfig(
                stock_id="200T",
                display_name="200T",
                system="Vision3",
                default_print="vv83_v3_std",
                material_id=v5213.material_id,
                native_iso=200.0,
                grain_factor=0.94,
                hal_default_amount=0.62,
                dir_strength=0.013,
                gamma_scale=1.0,
                toe_lift=0.150,
                illuminant_cct=3200.0,
                exposure_offset_ev=-0.500,
                exposure_matrix=(
                    (1.0, 0.0, 0.0702),
                    (0.0235, 1.0, 0.0),
                    (0.0, 0.0, 1.0),
                ),
                log_h_matrix=(
                    (1.2733, -0.0552, -0.0105),
                    (-0.1044, 1.3805, -0.0598),
                    (-0.0163, -0.0947, 1.1462),
                ),
                print_balance_rgb=(-0.0122, -0.0581, -0.0614),
            ),
            v5213,
            print_2383,
        ),
        (
            StockBakeConfig(
                stock_id="250D",
                display_name="250D",
                system="Vision3",
                default_print="vv83_v3_std",
                material_id=v5207.material_id,
                native_iso=250.0,
                grain_factor=0.96,
                hal_default_amount=0.64,
                dir_strength=0.009,
                gamma_scale=1.0,
                toe_lift=0.149,
                illuminant_cct=5500.0,
                exposure_offset_ev=0.189,
                exposure_matrix=(
                    (1.0, 0.0, 0.0422),
                    (0.0004, 1.0, 0.0),
                    (0.0, 0.0, 1.0),
                ),
                log_h_matrix=(
                    (1.1379, -0.0366, 0.0551),
                    (-0.0323, 1.2394, -0.0115),
                    (-0.1091, 0.0417, 1.1526),
                ),
                print_balance_rgb=(-0.0193, -0.0615, -0.0545),
            ),
            v5207,
            print_2383,
        ),
        (
            StockBakeConfig(
                stock_id="500T",
                display_name="500T",
                system="Vision3",
                default_print="vv83_v3_std",
                material_id=v5219.material_id,
                native_iso=500.0,
                grain_factor=1.14,
                hal_default_amount=0.68,
                dir_strength=0.0,
                gamma_scale=1.0,
                toe_lift=0.150,
                illuminant_cct=3200.0,
                exposure_offset_ev=-0.500,
                exposure_matrix=(
                    (1.0, 0.0, 0.1374),
                    (0.0029, 1.0, 0.0),
                    (0.0018, 0.0, 1.0),
                ),
                log_h_matrix=(
                    (1.4478, -0.1356, -0.0514),
                    (-0.0508, 1.4402, -0.1049),
                    (-0.0227, -0.0414, 1.1581),
                ),
                print_balance_rgb=(-0.0172, -0.0687, -0.0735),
            ),
            v5219,
            print_2383,
        ),
    ]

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
    reversal_specs = [
        (
            "Velvia 50", velvia_50, "reversal_velvia50", 0.002, 1.0, 50.0, 0.61, 0.1365, -0.1379,
            ((1.0, 0.0089, 0.0494), (0.0, 1.0, 0.0), (0.1592, 0.3183, 1.0)),
            ((0.8499, 0.2949, -0.2041), (0.0275, 1.1989, -0.2758), (-0.1252, -0.1580, 1.2199)),
            (0.0224, -0.0127, -0.0169),
        ),
        (
            "Velvia 100", velvia_100, "reversal_velvia100", 0.0, 1.0, 100.0, 0.69, 0.1402, -0.1462,
            ((1.0, 0.0, 0.0), (0.0071, 1.0, 0.0), (0.0109, 0.4023, 1.0)),
            ((0.5751, 0.1439, -0.0233), (-0.0469, 1.0944, -0.2203), (-0.0371, -0.2573, 1.0232)),
            (-0.0048, 0.0035, -0.0133),
        ),
        (
            "Provia 100F", provia_100f, "reversal_provia100f", 0.001, 1.0, 100.0, 0.66, 0.1497, -0.1654,
            ((1.0, 0.0300, 0.0530), (0.0, 1.0, 0.0), (0.0553, 0.4800, 1.0)),
            ((0.6341, 0.2158, -0.0826), (-0.0460, 1.0006, -0.1721), (-0.0556, -0.3524, 1.2268)),
            (-0.0045, -0.0085, -0.0088),
        ),
        (
            "Ektachrome 100", ektachrome_e100, "reversal_ektachrome", 0.0, 1.0, 100.0, 0.71, 0.1410, -0.0983,
            ((1.0, 0.0012, 0.0), (0.0, 1.0, 0.0), (0.0871, 0.4541, 1.0)),
            ((0.7385, 0.3243, -0.1161), (0.0102, 1.1433, -0.1892), (-0.0253, -0.1739, 1.1440)),
            (0.0171, -0.0138, -0.0149),
        ),
    ]
    for sid, mat, def_print, dir_s, gamma, iso, grain_f, tgy, ev_off, m_exp, m_lh, ch_off in reversal_specs:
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
            dir_strength=dir_s,
            gamma_scale=gamma,
            illuminant_cct=5500.0,
            exposure_offset_ev=ev_off,
            target_gray_y=tgy,
            exposure_matrix=m_exp,
            log_h_matrix=m_lh,
            channel_offset=ch_off,
        )
        lut, meta = bake_reversal_stock_lut(cfg, mat, tables, prior, lut_size=lut_size)
        lut_idx = len(stock_luts)
        stock_luts.append(lut)
        stock_meta.append(meta)
        reversal_meta[def_print] = {"mat": mat, "max_dyes_rgb": meta["max_dyes_rgb"]}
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
    bw_specs = [
        ("Delta 400", delta_400, 400.0, 1.35, False, 0.502, 1.093, 0.001),
        ("Tri-X 400", trix_400, 400.0, 1.76, True, 0.800, 1.094, 0.0),
        ("HP5 400", hp5_400, 400.0, 1.65, False, 0.130, 1.204, 0.0),
        ("Acros 100II", acros_100ii, 100.0, 0.84, False, -0.598, 1.849, 0.076),
    ]
    for sid, mat, iso, grain_f, is_free, ev_off, bw_gamma, bw_toe in bw_specs:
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
            exposure_offset_ev=ev_off,
            gamma_scale=bw_gamma,
            toe_lift=bw_toe,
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

    color_print_specs = [
        ("photocolor_std", endura, v5207, 5000.0, False, 0.6381, 0.0200, 0.8454, 0.550, 1.0965, (0.0091, -0.0098, -0.0008)),
        ("photocolor_ext", crystal_archive, v5207, 5000.0, False, 0.5047, 0.0200, 0.8594, 0.550, 1.1771, (0.0102, -0.0066, -0.0052)),
        ("vv83_v3_std", print_2383, v5207, 6500.0, False, 0.8232, 0.0005, 0.8962, 0.500, 0.0500, (0.0281, 0.0010, 0.0033)),
        ("vv83_v3_ext", print_2393, v5207, 6500.0, False, 0.7405, 0.0005, 0.9385, 0.500, 0.0500, (0.0134, -0.0063, -0.0045)),
        ("vv83_v3_neutral", print_2383, v5207, 6500.0, True, 0.8354, 0.0005, 0.8885, 0.454, 0.4018, (0.0389, 0.0054, 0.0211)),
    ]
    for pid, paper, canon_neg, vcct, neut, cscale, flare, tg_sa, cb, sh, gb in color_print_specs:
        plut, pmeta = bake_color_print_lut(
            pid,
            paper,
            tables,
            canon_neg,
            view_cct=vcct,
            neutral_balance=neut,
            contrast_scale=cscale,
            flare=flare,
            target_gray_status_a=tg_sa,
            crosstalk_blend=cb,
            highlight_shoulder=sh,
            gray_balance_log_h=gb,
            lut_size=lut_size,
        )
        prints_list.append((pid, plut))
        print_meta.append(pmeta)

    for pid in ("reversal_velvia50", "reversal_velvia100", "reversal_provia100f", "reversal_ektachrome"):
        rm = reversal_meta[pid]
        plut, pmeta = bake_reversal_lightbox_lut(
            pid, rm["mat"], rm["max_dyes_rgb"], tables, lut_size=lut_size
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
