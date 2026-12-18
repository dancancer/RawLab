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
    GRAIN_PHYSICAL_ANCHOR_48UM,
    UV_TABLE_SCALE_MAX,
    StockBakeConfig,
    bake_bw_print_lut,
    bake_bw_stock_lut,
    bake_color_negative_stock_lut,
    bake_color_print_lut,
    bake_reversal_lightbox_lut,
    bake_reversal_stock_lut,
    bake_uv_exposure_table,
    compute_grain_ext_from_material,
    compute_mtf_and_dir_from_material,
    compute_scan_ext_from_material,
    load_bw_material,
    load_color_material,
)
from .spectral_prior import M_REC2020_TO_XYZ, UV_GRID_N, UV_MAX, UV_MIN, ReflectancePriorTable, xyz_to_uv
from .standards import load_standard_tables

RFLM_MAGIC = b"RFLM"
RFLM_VERSION_V4 = 4
PACK_FLAG_PRINT_LINEAR_SRGB = 1
PACK_FLAG_EXT_SPATIAL_GRAIN = 2
PACK_FLAG_PRINT_LUT_65 = 4
EXT1_MAGIC = b"EXT1"
EXT1_VERSION = 1
LUT_SIZE = 33
PRINT_LUT_SIZE = 65

# Baseline v3 pack size (8.2 MB); A2 adds 65^3 print LUTs (~16.5 MB) and 192x192 u'v' tables (~4.0 MB).
PREVIOUS_V3_PACK_BYTES = 8_196_912
MAX_V4_PACK_BYTES = 26_000_000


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
    uv_tables: list[np.ndarray] | None = None,
    stock_exts: list[dict[str, Any]] | None = None,
    uv_scale_max: float = UV_TABLE_SCALE_MAX,
) -> Path:
    assert_zero_trademarks([s.display_name for s in stocks])
    # Display names must also never expose raw trademarked cine-still names.
    for s in stocks:
        if "cinestill" in s.display_name.lower():
            raise ValueError(f"Stock display_name must not expose trademark: {s.display_name!r}")

    if stock_exts is not None:
        pack_flags |= PACK_FLAG_EXT_SPATIAL_GRAIN

    print_lut_size = PRINT_LUT_SIZE if (pack_flags & PACK_FLAG_PRINT_LUT_65) else lut_size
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

    expected_print_shape = (print_lut_size, print_lut_size, print_lut_size, 3)
    for pid, plut in prints:
        pid_b = pid.encode("utf-8")
        if len(pid_b) >= 32:
            raise ValueError(f"Print name overflow: {pid!r}")
        if plut.shape != expected_print_shape:
            raise ValueError(f"Unexpected print LUT shape {plut.shape} for {pid!r}")
        buf += struct.pack("<32s", pid_b)
        buf += np.asarray(plut, dtype=np.float16).tobytes(order="C")

    if (pack_flags & PACK_FLAG_EXT_SPATIAL_GRAIN) != 0:
        if stock_exts is None or len(stock_exts) != len(stocks):
            raise ValueError("EXT1 requires one stock_ext per stock")
        uv_list = uv_tables or []
        uv_n = int(uv_list[0].shape[0]) if uv_list else 0
        buf += struct.pack(
            "<4s3I2f",
            EXT1_MAGIC,
            EXT1_VERSION,
            uv_n,
            len(uv_list),
            float(uv_scale_max),
            float(GRAIN_PHYSICAL_ANCHOR_48UM),
        )
        for uvt in uv_list:
            if uvt.shape != (uv_n, uv_n, 3):
                raise ValueError(f"Unexpected u'v' table shape {uvt.shape}, expected ({uv_n}, {uv_n}, 3)")
            buf += np.asarray(uvt, dtype=np.float16).tobytes(order="C")
        for ext in stock_exts:
            buf += struct.pack("<I", int(ext.get("uv_table_index", 0)))
            floats: list[float] = []
            floats.extend(float(v) for v in ext.get("mtf_sigma_mm", [0.0, 0.0, 0.0])[:3])
            floats.append(float(ext.get("mtf_strength", 0.0)))
            floats.extend(float(v) for v in ext.get("hal_sigma_mm", [0.0, 0.0, 0.0])[:3])
            floats.extend(float(v) for v in ext.get("hal_weights_r", [1.0, 0.0, 0.0])[:3])
            floats.append(float(ext.get("hal_sigma_g_mul", 1.0)))
            floats.extend(float(v) for v in ext.get("hal_weights_g", [0.0, 0.0, 0.0])[:3])
            floats.append(float(ext.get("hal_blue_leak", 0.0)))
            floats.append(float(ext.get("dir_strength", 0.0)))
            floats.append(float(ext.get("dir_radius_mm", 0.0)))
            floats.extend(float(v) for v in ext.get("dir_interlayer", [1.0, 0.0, 0.0])[:3])
            floats.append(float(ext["grain_rms_48um"]))
            floats.extend(float(v) for v in ext["grain_ch_mul"][:3])
            floats.append(float(ext["grain_clump"]))
            floats.append(float(ext["grain_chroma"]))
            for c_idx in range(3):
                floats.extend(float(v) for v in ext["grain_curves_rgb"][c_idx][:16])
            floats.extend(float(v) for v in ext.get("cct_mired_slope", [0.0, 0.0, 0.0])[:3])
            floats.extend(float(v) for v in ext.get("d_min_41", [0.0] * 41)[:41])
            floats.extend(float(v) for v in ext.get("dye_y_41", [0.0] * 41)[:41])
            floats.extend(float(v) for v in ext.get("dye_m_41", [0.0] * 41)[:41])
            floats.extend(float(v) for v in ext.get("dye_c_41", [0.0] * 41)[:41])
            floats.extend(float(v) for v in ext.get("scan_gray_dyes_rgb", [0.0, 0.0, 0.0])[:3])
            floats.extend(
                float(v) for v in ext.get("scan_gamma_sh_rgb", ext.get("scan_dye_slope_rgb", [0.0, 0.0, 0.0]))[:3]
            )
            floats.extend(float(v) for v in ext.get("scan_gamma_rgb", [0.0, 0.0, 0.0])[:3])
            floats.extend(float(v) for v in ext.get("scan_gray_norm_d", [0.0, 0.0, 0.0])[:3])
            floats.extend(float(v) for v in ext.get("scan_black_norm_d", [0.0, 0.0, 0.0])[:3])
            if len(floats) != 256:
                raise AssertionError(f"Expected 256 floats in StockExtV1, got {len(floats)}")
            buf += struct.pack("<256f", *floats)

    out_path.write_bytes(buf)
    size_bytes = out_path.stat().st_size
    if size_bytes > MAX_V4_PACK_BYTES:
        raise RuntimeError(
            f"{out_path} size {size_bytes} bytes exceeds v4 pack budget ({MAX_V4_PACK_BYTES} bytes)"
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
    print_lut_size = PRINT_LUT_SIZE if (pack_flags & PACK_FLAG_PRINT_LUT_65) else lut_size
    p_count = print_lut_size * print_lut_size * print_lut_size * 3
    p_lut_bytes = p_count * 2
    prints: dict[str, np.ndarray] = {}
    for _ in range(n_prints):
        pid_b = struct.unpack_from("<32s", data, offset)[0]
        offset += 32
        pid = pid_b.split(b"\x00", 1)[0].decode("utf-8")
        arr = np.frombuffer(data, dtype=np.float16, count=p_count, offset=offset).astype(np.float32)
        prints[pid] = arr.reshape(print_lut_size, print_lut_size, print_lut_size, 3)
        offset += p_lut_bytes
    uv_tables: list[np.ndarray] = []
    stock_exts: list[dict[str, Any]] = []
    uv_scale_max = float(UV_TABLE_SCALE_MAX)
    grain_scale_base = float(GRAIN_PHYSICAL_ANCHOR_48UM)
    if (pack_flags & PACK_FLAG_EXT_SPATIAL_GRAIN) != 0 and offset + 24 <= len(data):
        emagic, ever, uv_n, uv_cnt, uv_scale_max, grain_scale_base = struct.unpack_from("<4s3I2f", data, offset)
        if emagic != EXT1_MAGIC or ever != EXT1_VERSION:
            raise ValueError(f"Invalid EXT1 header in {path}: {emagic!r} v{ever}")
        offset += 24
        if uv_cnt > 0:
            uv_elems = uv_n * uv_n * 3
            uv_bytes = uv_elems * 2
            for _ in range(uv_cnt):
                uvarr = np.frombuffer(data, dtype=np.float16, count=uv_elems, offset=offset).astype(np.float32)
                uv_tables.append(uvarr.reshape(uv_n, uv_n, 3))
                offset += uv_bytes
        for _ in range(n_stocks):
            uv_idx = struct.unpack_from("<I", data, offset)[0]
            offset += 4
            vals = struct.unpack_from("<256f", data, offset)
            offset += 1024
            stock_exts.append({
                "uv_table_index": uv_idx,
                "mtf_sigma_mm": list(vals[0:3]),
                "mtf_strength": vals[3],
                "hal_sigma_mm": list(vals[4:7]),
                "hal_weights_r": list(vals[7:10]),
                "hal_sigma_g_mul": vals[10],
                "hal_weights_g": list(vals[11:14]),
                "hal_blue_leak": vals[14],
                "dir_strength": vals[15],
                "dir_radius_mm": vals[16],
                "dir_interlayer": list(vals[17:20]),
                "grain_rms_48um": vals[20],
                "grain_ch_mul": list(vals[21:24]),
                "grain_clump": vals[24],
                "grain_chroma": vals[25],
                "grain_curves_rgb": [list(vals[26:42]), list(vals[42:58]), list(vals[58:74])],
                "cct_mired_slope": list(vals[74:77]),
                "d_min_41": list(vals[77:118]),
                "dye_y_41": list(vals[118:159]),
                "dye_m_41": list(vals[159:200]),
                "dye_c_41": list(vals[200:241]),
                "scan_gray_dyes_rgb": list(vals[241:244]),
                "scan_gamma_sh_rgb": list(vals[244:247]),
                "scan_gamma_rgb": list(vals[247:250]),
                "scan_gray_norm_d": list(vals[250:253]),
                "scan_black_norm_d": list(vals[253:256]),
            })
    return {
        "version": version,
        "pack_flags": pack_flags,
        "lut_size": lut_size,
        "print_lut_size": print_lut_size,
        "uv_scale_max": uv_scale_max,
        "grain_scale_base": grain_scale_base,
        "stocks": stocks,
        "stock_luts": stock_luts,
        "prints": prints,
        "uv_tables": uv_tables,
        "stock_exts": stock_exts,
    }


# Approved W1-3 1080p/24mm reference halation radii converted to 35mm physical mm (45 px/mm = 1080 / 24).
HAL_SIGMA_MM_35MM: tuple[float, float, float] = (
    round(2.4 / 45.0, 6),
    round(6.8 / 45.0, 6),
    round(17.5 / 45.0, 6),
)


def _sample_uv_table_rec2020(uv_tbl: np.ndarray, rgb2020: np.ndarray) -> np.ndarray:
    """Evaluate Rec.2020 linear RGB -> layer exposure [H_R, H_G, H_B] through a baked (N, N, 3) u'v' table."""
    xyz = np.asarray(rgb2020, dtype=np.float64) @ M_REC2020_TO_XYZ.T
    y = max(float(xyz[1]), 0.0)
    u, v = xyz_to_uv(xyz)
    n = uv_tbl.shape[0]
    scale = (n - 1) / (UV_MAX - UV_MIN)
    fx = float(np.clip((float(u) - UV_MIN) * scale, 0.0, n - 1.000001))
    fy = float(np.clip((float(v) - UV_MIN) * scale, 0.0, n - 1.000001))
    x0, y0 = int(fx), int(fy)
    x1, y1 = min(x0 + 1, n - 1), min(y0 + 1, n - 1)
    tx, ty = fx - x0, fy - y0
    q = (
        (1.0 - tx) * (1.0 - ty) * uv_tbl[y0, x0]
        + tx * (1.0 - ty) * uv_tbl[y0, x1]
        + (1.0 - tx) * ty * uv_tbl[y1, x0]
        + tx * ty * uv_tbl[y1, x1]
    )
    return y * q


# IEC 61966-2-1 linear sRGB -> ITU-R BT.2020 matrix matching runtime linearSrgbToRec2020().
M_SRGB_TO_REC2020 = np.array(
    [
        [0.6274039, 0.3292830, 0.0433131],
        [0.0690973, 0.9195404, 0.0113623],
        [0.0163914, 0.0880133, 0.8955953],
    ],
    dtype=np.float64,
)


def compute_layer_h_halation_ext(
    cfg: StockBakeConfig,
    is_bw: bool,
    uv_tbl: np.ndarray,
) -> dict[str, Any]:
    """Map approved W1-3 linear-sRGB halation delta [1, amb, amb*0.06] -> Rec.2020 -> per-stock layer-H exposure."""
    hal_sigmas_mm = list(HAL_SIGMA_MM_35MM)
    base_w = (0.50, 0.34, 0.16)
    if is_bw:
        return {
            "hal_sigma_mm": hal_sigmas_mm,
            "hal_weights_r": list(base_w),
            "hal_sigma_g_mul": 1.0,
            "hal_weights_g": list(base_w),
            "hal_blue_leak": 1.0,
        }

    uv_f64 = np.asarray(uv_tbl, dtype=np.float64)
    amb = float(cfg.hal_default_amber)
    delta_2020 = M_SRGB_TO_REC2020 @ np.array([1.0, amb, amb * 0.06], dtype=np.float64)
    h_hal = np.maximum(_sample_uv_table_rec2020(uv_f64, delta_2020), 0.0)
    # Preserve W1-3 broadband Rec.2020 red energy (~0.71) while matching each stock's spectral green/blue co-exposure.
    r_w = float(np.clip(delta_2020[0], 0.45, 1.0))
    g_w = float(np.clip(float(h_hal[1]) * np.sqrt(r_w / max(float(h_hal[0]), 1e-6)), 0.12 * r_w, 0.72 * r_w))
    b_over_g = float(np.clip(float(h_hal[2]) / max(float(h_hal[1]), 1e-6), 0.06, 0.45))
    return {
        "hal_sigma_mm": hal_sigmas_mm,
        "hal_weights_r": [round(r_w * w, 6) for w in base_w],
        "hal_sigma_g_mul": 1.58,
        "hal_weights_g": [round(g_w * w, 6) for w in base_w],
        "hal_blue_leak": round(b_over_g, 6),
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
    uv_tables: list[np.ndarray] = []
    uv_cache: dict[tuple[Any, ...], tuple[int, np.ndarray]] = {}
    stock_exts: list[dict[str, Any]] = []
    reversal_meta: dict[str, dict[str, Any]] = {}

    def _register_ext(
        cfg: StockBakeConfig,
        mat: Any,
        meta: dict[str, Any],
        baked_lut: np.ndarray,
        base_ev: float = 0.0,
    ) -> None:
        uv_key = (
            cfg.material_id,
            round(cfg.illuminant_cct, 1),
            cfg.exposure_matrix,
            cfg.bw_rgb_mix,
        )
        if uv_key in uv_cache:
            uv_idx, mired_slope = uv_cache[uv_key]
        else:
            uv_tbl, mired_slope = bake_uv_exposure_table(cfg, mat, tables, prior)
            uv_idx = len(uv_tables)
            uv_tables.append(uv_tbl)
            uv_cache[uv_key] = (uv_idx, mired_slope)
        mtf_dir = compute_mtf_and_dir_from_material(cfg, mat)
        grain = compute_grain_ext_from_material(cfg, mat)
        scan = compute_scan_ext_from_material(mat, meta, baked_lut=baked_lut, base_ev=base_ev)
        hal = compute_layer_h_halation_ext(cfg, mat.is_bw, uv_tables[uv_idx])
        stock_exts.append({
            "uv_table_index": uv_idx,
            **mtf_dir,
            **hal,
            **grain,
            "cct_mired_slope": mired_slope.tolist(),
            **scan,
        })
        meta["grain_rms_48um"] = grain["grain_rms_48um"]
        meta["mtf_sigma_mm"] = mtf_dir["mtf_sigma_mm"]
        meta["dir_strength"] = mtf_dir["dir_strength"]
        meta["hal_g_over_r"] = round(float(sum(hal["hal_weights_g"])), 6)
        meta["hal_blue_leak"] = hal["hal_blue_leak"]
        meta["cct_mired_slope"] = [round(float(x), 6) for x in mired_slope.tolist()]
        meta["scan_gray_norm_d"] = scan["scan_gray_norm_d"]
        meta["scan_black_norm_d"] = scan["scan_black_norm_d"]
        meta["scan_gamma_sh_rgb"] = scan["scan_gamma_sh_rgb"]
        meta["scan_gamma_rgb"] = scan["scan_gamma_rgb"]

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
            cfg, mat, tables, prior, canonical_paper=def_paper, lut_size=lut_size, use_external_uv_exposure=True
        )
        _register_ext(cfg, mat, meta, lut, base_ev=0.0)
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
        lut, meta = bake_reversal_stock_lut(cfg, mat, tables, prior, lut_size=lut_size, use_external_uv_exposure=True)
        _register_ext(cfg, mat, meta, lut, base_ev=0.0)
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
        lut, meta = bake_bw_stock_lut(cfg, mat, tables, prior, lut_size=lut_size, use_external_uv_exposure=True)
        _register_ext(cfg, mat, meta, lut, base_ev=0.0)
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

    # Bake 10 Prints at 65^3 (calibrated contrast_scale, optical flare, highlight shoulder, and filter balance)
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
            lut_size=PRINT_LUT_SIZE,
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
            lut_size=PRINT_LUT_SIZE,
        )
        prints_list.append((pid, plut))
        print_meta.append(pmeta)

    bw_plut, bw_pmeta = bake_bw_print_lut("photobw_std", mg_paper, lut_size=PRINT_LUT_SIZE)
    prints_list.append(("photobw_std", bw_plut))
    print_meta.append(bw_pmeta)

    pack_flags = PACK_FLAG_PRINT_LINEAR_SRGB | PACK_FLAG_EXT_SPATIAL_GRAIN | PACK_FLAG_PRINT_LUT_65
    out_path = write_film_pack_v4(
        out_dir / "film_pack_v4.rfilm",
        stocks,
        stock_luts,
        prints_list,
        lut_size=lut_size,
        pack_flags=pack_flags,
        uv_tables=uv_tables,
        stock_exts=stock_exts,
    )
    manifest = {
        "format": "RFLM",
        "version": RFLM_VERSION_V4,
        "pack_flags": pack_flags,
        "lut_size": lut_size,
        "print_lut_size": PRINT_LUT_SIZE,
        "uv_grid_n": UV_GRID_N,
        "uv_table_count": len(uv_tables),
        "uv_scale_max": UV_TABLE_SCALE_MAX,
        "grain_physical_anchor_48um": GRAIN_PHYSICAL_ANCHOR_48UM,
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
