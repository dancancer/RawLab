"""Load and verify standard colorimetric, illuminant, densitometry, and reflectance prior datasets."""

from __future__ import annotations

import csv
import json
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Sequence

import numpy as np

from . import PDF_CACHE_DIR, REPO_ROOT, SOURCES_FILE
from .fetch import verify_cached
from .registry import load_registry

# Working spectral grid: 380–780 nm at 5 nm step (81 bands).
WL_MIN = 380.0
WL_MAX = 780.0
WL_STEP = 5.0
WL_GRID = np.arange(WL_MIN, WL_MAX + 0.1, WL_STEP, dtype=np.float64)  # shape (81,)

STATUS_WL_10NM = np.arange(400.0, 771.0, 10.0, dtype=np.float64)  # 38 points


@dataclass(frozen=True)
class StandardTables:
    wl: np.ndarray              # (81,) 380..780 nm
    cmf_xyz: np.ndarray         # (81, 3) CIE 1931 2-deg xbar, ybar, zbar
    illum_d65: np.ndarray       # (81,) normalized so sum(D65 * ybar) * dlam = 100
    illum_a: np.ndarray         # (81,) normalized so sum(A * ybar) * dlam = 100
    daylight_s: np.ndarray      # (81, 3) S0, S1, S2
    status_a: np.ndarray        # (81, 3) R, G, B weights summing to 1 per channel
    status_m: np.ndarray        # (81, 3) R, G, B weights summing to 1 per channel
    training_spectra: np.ndarray  # (N, 81) measured reflectance spectra in [0, 1]


def resolve_cache_dir(cache_dir: Path | None = None) -> Path:
    if cache_dir is not None and Path(cache_dir).is_dir():
        return Path(cache_dir)
    if PDF_CACHE_DIR.is_dir():
        return PDF_CACHE_DIR
    # In a git worktree, fall back to the shared primary checkout cache if present.
    git_file = REPO_ROOT / ".git"
    if git_file.is_file():
        text = git_file.read_text(encoding="utf-8", errors="ignore").strip()
        if text.startswith("gitdir:"):
            gitdir = Path(text.split(":", 1)[1].strip())
            if not gitdir.is_absolute():
                gitdir = (REPO_ROOT / gitdir).resolve()
            # gitdir is <main_repo>/.git/worktrees/<name>
            main_root = gitdir.parent.parent.parent
            candidate = main_root / ".cache" / "shared" / "film-data" / "pdfs"
            if candidate.is_dir():
                return candidate
    return PDF_CACHE_DIR


def _load_csv_columns(path: Path) -> tuple[np.ndarray, np.ndarray]:
    wls: list[float] = []
    cols: list[list[float]] = []
    with open(path, "r", encoding="utf-8") as fh:
        reader = csv.reader(fh)
        for row in reader:
            if not row:
                continue
            try:
                wl = float(row[0])
                vals = [float(v) for v in row[1:]]
            except ValueError:
                continue
            wls.append(wl)
            cols.append(vals)
    return np.asarray(wls, dtype=np.float64), np.asarray(cols, dtype=np.float64)


def _resample_to_grid(src_wl: np.ndarray, src_vals: np.ndarray, dst_wl: np.ndarray = WL_GRID) -> np.ndarray:
    if src_vals.ndim == 1:
        return np.interp(dst_wl, src_wl, src_vals, left=src_vals[0], right=src_vals[-1])
    out = np.empty((len(dst_wl), src_vals.shape[1]), dtype=np.float64)
    for k in range(src_vals.shape[1]):
        out[:, k] = np.interp(dst_wl, src_wl, src_vals[:, k], left=src_vals[0, k], right=src_vals[-1, k])
    return out


def _parse_lucb_array(text: str, name: str) -> np.ndarray:
    m = re.search(rf"let\s+{re.escape(name)}\s*:[^=]*=\s*\[(.*?)\]", text, re.DOTALL)
    if not m:
        raise ValueError(f"Missing array {name!r} in luce-develop densitometry.lucb")
    nums = [float(tok) for tok in re.findall(r"[-+]?\d+(?:\.\d+)?(?:[eE][-+]?\d+)?", m.group(1))]
    return np.asarray(nums, dtype=np.float64)


def _status_table_from_lucb(text: str, prefix: str, dst_wl: np.ndarray = WL_GRID) -> np.ndarray:
    """Reconstruct normalized Status A or M spectral products from ISO 5-3 log10 tables + tail slopes."""
    tails = _parse_lucb_array(text, "tails")
    if len(tails) != 12:
        raise ValueError(f"Expected 12 tail slopes in densitometry.lucb, got {len(tails)}")
    base_idx = 0 if prefix == "iso_a" else 3
    out = np.zeros((len(dst_wl), 3), dtype=np.float64)
    for c_idx, ch in enumerate(("red", "green", "blue")):
        vals = _parse_lucb_array(text, f"{prefix}_{ch}")
        if len(vals) != len(STATUS_WL_10NM):
            raise ValueError(f"Unexpected length for {prefix}_{ch} in densitometry.lucb")
        valid = np.where(vals > -50.0)[0]
        i0, i1 = int(valid[0]), int(valid[-1])
        band = base_idx + c_idx
        slope_lo, slope_hi = float(tails[band * 2]), float(tails[band * 2 + 1])
        log_grid = np.empty(len(dst_wl), dtype=np.float64)
        wl_lo = STATUS_WL_10NM[i0]
        wl_hi = STATUS_WL_10NM[i1]
        v_lo = vals[i0]
        v_hi = vals[i1]
        for wi, w in enumerate(dst_wl):
            if w < wl_lo:
                log_grid[wi] = v_lo - abs(slope_lo) * (wl_lo - w)
            elif w > wl_hi:
                log_grid[wi] = v_hi - abs(slope_hi) * (w - wl_hi)
            else:
                log_grid[wi] = float(np.interp(w, STATUS_WL_10NM[i0 : i1 + 1], vals[i0 : i1 + 1]))
        lin = np.power(10.0, log_grid - 5.0)
        lin[log_grid < -15.0] = 0.0
        s = float(np.sum(lin))
        if s <= 0.0:
            raise ValueError(f"Zero sum for {prefix}_{ch}")
        out[:, c_idx] = lin / s
    return out


def daylight_illuminant(tables: StandardTables, cct_kelvin: float) -> np.ndarray:
    """CIE 015:2018 daylight illuminant SPD at correlated color temperature T (4000..25000 K)."""
    t = float(np.clip(cct_kelvin, 4000.0, 25000.0))
    if t <= 7000.0:
        xd = -4.6070e9 / (t**3) + 2.9678e6 / (t**2) + 0.09911e3 / t + 0.244063
    else:
        xd = -2.0064e9 / (t**3) + 1.9018e6 / (t**2) + 0.24748e3 / t + 0.237040
    yd = -3.000 * (xd**2) + 2.870 * xd - 0.275
    denom = 0.0241 + 0.2562 * xd - 0.7341 * yd
    m1 = (-1.3515 - 1.7703 * xd + 5.9114 * yd) / denom
    m2 = (0.0300 - 31.4424 * xd + 30.0717 * yd) / denom
    spd = np.maximum(0.0, tables.daylight_s[:, 0] + m1 * tables.daylight_s[:, 1] + m2 * tables.daylight_s[:, 2])
    y_norm = float(np.sum(spd * tables.cmf_xyz[:, 1]))
    return spd * (100.0 / max(y_norm, 1e-12))


def planckian_illuminant(tables: StandardTables, cct_kelvin: float) -> np.ndarray:
    """Normalized Planckian blackbody radiator SPD on tables.wl."""
    lam_m = tables.wl * 1e-9
    c2 = 1.438776877e-2  # m*K (CODATA)
    t = float(max(cct_kelvin, 1000.0))
    spd = (1.0 / (lam_m**5)) / np.expm1(c2 / (lam_m * t))
    y_norm = float(np.sum(spd * tables.cmf_xyz[:, 1]))
    return spd * (100.0 / max(y_norm, 1e-12))


def load_standard_tables(
    cache_dir: Path | None = None,
    sources_file: Path = SOURCES_FILE,
) -> StandardTables:
    cdir = resolve_cache_dir(cache_dir)
    registry = load_registry(sources_file)

    cmf_path = verify_cached(registry["cie-ds-xvudnb9b"], cdir)
    d65_path = verify_cached(registry["cie-ds-hjfjmt59"], cdir)
    ill_a_path = verify_cached(registry["cie-ds-8jsxjrsn"], cdir)
    dxx_path = verify_cached(registry["cie-ds-w7zunnny"], cdir)
    lucb_path = verify_cached(registry["luce-develop-iso5-3-status-am"], cdir)
    rta_path = verify_cached(registry["rawtoaces-training-spectra-2017"], cdir)

    cmf_wl, cmf_vals = _load_csv_columns(cmf_path)
    cmf_xyz = _resample_to_grid(cmf_wl, cmf_vals[:, :3], WL_GRID)

    d65_wl, d65_vals = _load_csv_columns(d65_path)
    d65 = _resample_to_grid(d65_wl, d65_vals[:, 0], WL_GRID)
    d65 *= 100.0 / float(np.sum(d65 * cmf_xyz[:, 1]))

    a_wl, a_vals = _load_csv_columns(ill_a_path)
    ill_a = _resample_to_grid(a_wl, a_vals[:, 0], WL_GRID)
    ill_a *= 100.0 / float(np.sum(ill_a * cmf_xyz[:, 1]))

    s_wl, s_vals = _load_csv_columns(dxx_path)
    daylight_s = _resample_to_grid(s_wl, s_vals[:, :3], WL_GRID)

    lucb_text = lucb_path.read_text(encoding="utf-8")
    status_a = _status_table_from_lucb(lucb_text, "iso_a", WL_GRID)
    status_m = _status_table_from_lucb(lucb_text, "iso_m", WL_GRID)

    rta_json = json.loads(rta_path.read_text(encoding="utf-8"))
    data_map = rta_json["spectral_data"]["data"]["main"]
    rta_wls = np.asarray(sorted(float(k) for k in data_map.keys()), dtype=np.float64)
    rows = np.asarray([data_map[str(int(w))] for w in rta_wls], dtype=np.float64).T  # (190, 81)
    if np.allclose(rta_wls, WL_GRID):
        training_spectra = np.clip(rows, 0.0, 1.0)
    else:
        training_spectra = np.clip(
            np.asarray([np.interp(WL_GRID, rta_wls, row) for row in rows], dtype=np.float64),
            0.0,
            1.0,
        )

    return StandardTables(
        wl=WL_GRID.copy(),
        cmf_xyz=cmf_xyz,
        illum_d65=d65,
        illum_a=ill_a,
        daylight_s=daylight_s,
        status_a=status_a,
        status_m=status_m,
        training_spectra=training_spectra,
    )
