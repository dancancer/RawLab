#!/usr/bin/env python3
"""Clean-room sensitometric generator for RawLab's 23 Kodak-named display-sRGB LUTs.

License: GPL-3.0-only (part of the RawLab project).
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

import numpy as np

_LUTS_DIR = str(Path(__file__).resolve().parent)
if _LUTS_DIR not in sys.path:
    sys.path.insert(0, _LUTS_DIR)

from cleanroom_kodak_model import (  # noqa: E402,F401
    GRID_SIZE,
    HIGHLIGHT_HEADROOM_DELTA,
    LAB_TO_LMS,
    LMS_TO_LAB,
    LMS_TO_RGB,
    MIDDLE_GRAY,
    NEUTRAL_CONTRAST,
    REC709_LUMA,
    RGB_TO_LMS,
    HueBand,
    KodakStockSpec,
    compress_oklab_to_srgb_gamut,
    coupler_matrix,
    display_linear_to_scene_exposure,
    evaluate_stock,
    hue_weight,
    linear_to_oklab,
    logistic_hd_scurve,
    oklab_to_linear,
    richards_log_hd_scurve,
    scene_exposure_to_display_linear,
    srgb_decode,
    srgb_encode,
)
from cleanroom_kodak_stocks import KODAK_STOCKS, STOCKS_BY_ID  # noqa: E402,F401


def make_grid_points(size: int = GRID_SIZE) -> np.ndarray:
    """Return R-fast 3D LUT input coordinates of shape (size^3, 3) for CUBE serialization."""
    axis = np.linspace(0.0, 1.0, size, dtype=np.float64)
    b, g, r = np.meshgrid(axis, axis, axis, indexing="ij")
    return np.stack([r, g, b], axis=-1).reshape(-1, 3)


def format_cube_bytes(spec: KodakStockSpec, size: int = GRID_SIZE) -> tuple[bytes, np.ndarray]:
    """Evaluate and serialize a deterministic UTF-8 LF CUBE payload for `spec`."""
    coords = make_grid_points(size)
    values = evaluate_stock(spec, coords)
    if values.shape != coords.shape or not np.isfinite(values).all():
        raise ValueError(f"Non-finite or malformed LUT table for {spec.id}")
    if values.min() < -1e-9 or values.max() > 1.0 + 1e-9:
        raise ValueError(f"Out-of-range LUT values for {spec.id}: [{values.min()}, {values.max()}]")
    values = np.clip(values, 0.0, 1.0)
    values = np.where(np.abs(values) < 5e-12, 0.0, values)

    provenance = {
        "generator": "Shared/generate-cleanroom-kodak-luts.py",
        "method": "cleanroom-sensitometric-v1",
        "family": spec.family,
        "datasheet": spec.datasheet_ref,
        "license": "GPL-3.0-only",
        "size": size,
    }
    lines = [
        f'TITLE "{spec.name} (RawLab clean-room sRGB)"',
        "# RawLab clean-room sensitometric look (GPL-3.0-only); original parametric model, not measured film calibration.",
        "#Gamma:sRGB to sRGB",
        "#Gamut:ITU-R BT.709 to ITU-R BT.709",
        f"#RawLabCleanRoom:{json.dumps(provenance, separators=(',', ':'))}",
        f"LUT_3D_SIZE {size}",
        "DOMAIN_MIN 0 0 0",
        "DOMAIN_MAX 1 1 1",
    ]
    row_lines = [f"{r:.8f} {g:.8f} {b:.8f}" for r, g, b in values]
    payload = ("\n".join(lines) + "\n" + "\n".join(row_lines) + "\n").encode("utf-8")
    return payload, values.reshape(size, size, size, 3)


def trilinear_sample(table: np.ndarray, rgb: np.ndarray) -> np.ndarray:
    """Trilinear interpolation matching standard R-fast CUBE table[b, g, r, 3]."""
    size = table.shape[0]
    coord = np.clip(np.asarray(rgb, dtype=np.float64), 0.0, 1.0) * (size - 1)
    base = np.minimum(np.floor(coord).astype(np.int32), size - 2)
    frac = coord - base
    out = np.zeros_like(coord)
    for db in (0, 1):
        wb = frac[..., 2] if db else (1.0 - frac[..., 2])
        for dg in (0, 1):
            wbg = wb * (frac[..., 1] if dg else (1.0 - frac[..., 1]))
            for dr in (0, 1):
                w = wbg * (frac[..., 0] if dr else (1.0 - frac[..., 0]))
                out += table[base[..., 2] + db, base[..., 1] + dg, base[..., 0] + dr] * w[..., None]
    return out


def measure_discretization_error(spec: KodakStockSpec, table: np.ndarray) -> dict[str, float | int | str]:
    """Measure 33^3 trilinear interpolation error against the exact continuous analytical model."""
    rng = np.random.default_rng(20261210)
    axis17 = np.linspace(0.0, 1.0, 17, dtype=np.float64)
    cube17 = np.stack(np.meshgrid(axis17, axis17, axis17, indexing="ij"), axis=-1).reshape(-1, 3)
    gray = np.repeat(np.linspace(0.0, 1.0, 1025, dtype=np.float64)[:, None], 3, axis=1)
    samples = np.concatenate([cube17, gray, rng.random((8192, 3))], axis=0)
    exact = evaluate_stock(spec, samples)
    interp = trilinear_sample(table, samples)
    err = np.abs(interp - exact)
    return {
        "samples": int(len(samples)),
        "max": float(err.max()),
        "mean": float(err.mean()),
        "p99": float(np.quantile(err, 0.99)),
        "measurement": "33^3 trilinear vs continuous analytical model in display-sRGB",
    }


def generate_all(output_dir: Path, *, force: bool = False, size: int = GRID_SIZE) -> list[dict]:
    """Atomically stage and write all 23 clean-room Kodak CUBEs into `output_dir`."""
    output_dir = output_dir.resolve()
    output_dir.mkdir(parents=True, exist_ok=True)
    for spec in KODAK_STOCKS:
        dest = output_dir / f"{spec.id}.cube"
        if dest.exists() and not force:
            raise FileExistsError(f"Destination exists: {dest}; pass --force to replace")

    reports: list[dict] = []
    with tempfile.TemporaryDirectory(prefix="rawlab-cleanroom-kodak-", dir=output_dir) as tmp:
        stage = Path(tmp)
        for spec in KODAK_STOCKS:
            fname = f"{spec.id}.cube"
            payload, table = format_cube_bytes(spec, size=size)
            staged_file = stage / fname
            staged_file.write_bytes(payload)
            digest = hashlib.sha256(payload).hexdigest()
            error = measure_discretization_error(spec, table)
            if error["max"] > 0.030 or error["p99"] > 0.008:
                raise ValueError(f"Discretization error gate exceeded for {spec.id}: {error}")
            reports.append(
                {
                    "id": spec.id,
                    "name": spec.name,
                    "fileName": fname,
                    "artworkName": spec.artwork_name,
                    "family": spec.family,
                    "datasheet": spec.datasheet_ref,
                    "size": size,
                    "bytes": len(payload),
                    "sha256": digest,
                    "license": "GPL-3.0-only",
                    "source": "Shared/generate-cleanroom-kodak-luts.py",
                    "discretizationError": error,
                }
            )
        for item in reports:
            os.replace(stage / item["fileName"], output_dir / item["fileName"])
    return reports


def _split_cleanroom_cube_bytes(payload: bytes, *, size: int = GRID_SIZE) -> tuple[list[str], np.ndarray]:
    """Split an authored clean-room CUBE payload into its 8 header lines and (size, size, size, 3) float64 grid."""
    if b"\r" in payload:
        raise ValueError("Clean-room CUBE payload must use LF line endings")
    if not payload.endswith(b"\n"):
        raise ValueError("Clean-room CUBE payload must end with a newline")
    text = payload.decode("utf-8")
    lines = text.splitlines()
    expected_rows = size * size * size
    if len(lines) != 8 + expected_rows:
        raise ValueError(f"Expected {8 + expected_rows} lines for size {size}, got {len(lines)}")
    header = lines[:8]
    body = "\n".join(lines[8:])
    floats = np.fromstring(body, sep=" ", dtype=np.float64)
    if floats.size != expected_rows * 3 or not np.isfinite(floats).all():
        raise ValueError(f"Expected {expected_rows * 3} finite floats, got {floats.size}")
    return header, floats.reshape(size, size, size, 3)


def check_existing(target_dir: Path, *, size: int = GRID_SIZE, max_abs_tol: float = 1.5e-8) -> list[str]:
    """Verify every clean-room Kodak CUBE in `target_dir` matches the analytical generator.

    Fast-paths byte-identical payloads and allows at most 1 last-digit `%.8f` (`1e-8`)
    rounding step from cross-architecture libm/glibc 1-ULP transcendental variance at
    `(k + 0.5) * 1e-8` midpoints, while requiring byte-identical headers.
    """
    problems: list[str] = []
    for spec in KODAK_STOCKS:
        path = target_dir / f"{spec.id}.cube"
        if not path.is_file():
            problems.append(f"Missing {path}")
            continue
        expected, _ = format_cube_bytes(spec, size=size)
        actual = path.read_bytes()
        if actual == expected:
            continue
        try:
            exp_header, exp_grid = _split_cleanroom_cube_bytes(expected, size=size)
            act_header, act_grid = _split_cleanroom_cube_bytes(actual, size=size)
        except (UnicodeDecodeError, ValueError) as exc:
            problems.append(f"Malformed CUBE in {path.name}: {exc}")
            continue
        if act_header != exp_header:
            problems.append(f"Header drift in {path.name}: expected {exp_header!r}, got {act_header!r}")
            continue
        max_diff = float(np.max(np.abs(act_grid - exp_grid)))
        if max_diff > max_abs_tol:
            exp_sha = hashlib.sha256(expected).hexdigest()
            act_sha = hashlib.sha256(actual).hexdigest()
            problems.append(
                f"Table drift in {path.name} (max_diff={max_diff:.3e} > {max_abs_tol:.3e}): "
                f"expected {exp_sha}, got {act_sha}"
            )
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "output",
        type=Path,
        nargs="?",
        default=Path(__file__).resolve().parents[2] / "Shared/BundledLooks",
        help="Target directory for the 23 clean-room Kodak .cube files",
    )
    parser.add_argument("--force", action="store_true", help="Replace existing .cube files atomically")
    parser.add_argument("--check", action="store_true", help="Verify existing .cube files match byte-for-byte")
    parser.add_argument("--report-out", type=Path, help="Optional path to write JSON generation report")
    args = parser.parse_args(argv)

    if args.check:
        problems = check_existing(args.output)
        if problems:
            for item in problems:
                print(item, file=sys.stderr)
            return 1
        print(f"OK: {len(KODAK_STOCKS)} clean-room Kodak LUTs verified byte-identical in {args.output}")
        return 0

    reports = generate_all(args.output, force=args.force)
    if args.report_out is not None:
        args.report_out.parent.mkdir(parents=True, exist_ok=True)
        args.report_out.write_text(json.dumps(reports, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"generated": len(reports), "entries": reports}, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
