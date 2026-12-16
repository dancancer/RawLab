"""Parametric energy-conserving multi-Gaussian optical diffusion baker (A5).

Generates ``diffusion_catalog.roptics`` (ROPT v3) using clean physical scatter
models without trademarked filter brand names or external asset constants.
"""

from __future__ import annotations

import json
import struct
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Iterable, Sequence

ROPT_MAGIC = b"ROPT"
ROPT_VERSION = 3

FORBIDDEN_OPTICAL_TRADEMARKS: tuple[str, ...] = (
    "tiffen",
    "pro-mist",
    "promist",
    "glimmerglass",
    "glimmer glass",
    "black satin",
    "hollywood black magic",
    "pearlescent",
    "soft fx",
    "black frost",
    "dream fx",
    "cinebloom",
)


@dataclass(frozen=True)
class DiffusionPresetSpec:
    family: str
    preset: str
    sigmas: tuple[float, float, float, float]
    weights: tuple[
        tuple[float, float, float],
        tuple[float, float, float],
        tuple[float, float, float],
        tuple[float, float, float],
    ]
    is_free: bool = False
    since_major: int = 1
    flags: int = 0


def assert_zero_trademarks(names: Iterable[str]) -> None:
    for item in names:
        low = item.lower()
        for tm in FORBIDDEN_OPTICAL_TRADEMARKS:
            if tm in low:
                raise ValueError(f"Trademark string {tm!r} forbidden in clean catalog entry {item!r}")


def _build_preset(
    family: str,
    preset: str,
    sigmas: tuple[float, float, float, float],
    base_weights: tuple[float, float, float, float],
    total_scatter: float,
    rgb_tint: tuple[float, float, float],
    is_free: bool = False,
) -> DiffusionPresetSpec:
    bw_sum = sum(base_weights)
    if bw_sum <= 0.0:
        raise ValueError("base_weights must sum > 0")
    weights: list[tuple[float, float, float]] = []
    for k in range(4):
        frac = total_scatter * (base_weights[k] / bw_sum)
        weights.append(
            (
                round(frac * rgb_tint[0], 6),
                round(frac * rgb_tint[1], 6),
                round(frac * rgb_tint[2], 6),
            )
        )
    # Strict energy conservation invariant enforced in diffusion_cpu/gpu (<= 0.90 per channel).
    for c in range(3):
        ch_sum = sum(weights[k][c] for k in range(4))
        if ch_sum > 0.88:
            raise ValueError(f"{family}/{preset} ch {c} scatter {ch_sum:.4f} exceeds safety limit")
    return DiffusionPresetSpec(
        family=family,
        preset=preset,
        sigmas=sigmas,
        weights=(weights[0], weights[1], weights[2], weights[3]),
        is_free=is_free,
    )


def build_clean_diffusion_presets() -> list[DiffusionPresetSpec]:
    """Construct 22 physically parameterized optical diffusion presets across 5 families."""
    presets: list[DiffusionPresetSpec] = []

    # 1. Shadow-Retaining Mist: wide optical bloom around highlights while keeping blacks deep.
    sr_sigmas = (2.20, 8.50, 30.00, 105.00)
    sr_shape = (0.14, 0.24, 0.34, 0.28)
    sr_tint = (1.04, 1.00, 0.94)
    for label, eta, free in (
        ("Subtle 1/8", 0.065, False),
        ("Light 1/4", 0.135, True),
        ("Medium 1/2", 0.245, False),
        ("Strong 1", 0.390, False),
        ("Heavy 2", 0.550, False),
    ):
        presets.append(
            _build_preset("Shadow-Retaining Mist", label, sr_sigmas, sr_shape, eta, sr_tint, is_free=free)
        )

    # 2. Pure Veil Mist: broad atmospheric haze lifting midtones and shadows evenly.
    pv_sigmas = (3.50, 14.00, 48.00, 155.00)
    pv_shape = (0.12, 0.22, 0.34, 0.32)
    pv_tint = (1.01, 1.00, 0.99)
    for label, eta in (
        ("Subtle 1/8", 0.085),
        ("Light 1/4", 0.175),
        ("Medium 1/2", 0.305),
        ("Strong 1", 0.465),
        ("Heavy 2", 0.625),
    ):
        presets.append(_build_preset("Pure Veil Mist", label, pv_sigmas, pv_shape, eta, pv_tint))

    # 3. Sparkle Highlight Veil: crisp crystalline specular glint with minimal veil on skin/shadows.
    sp_sigmas = (0.85, 3.00, 12.00, 48.00)
    sp_shape = (0.34, 0.34, 0.20, 0.12)
    sp_tint = (0.94, 1.00, 1.12)
    for label, eta in (
        ("Subtle 1/8", 0.100),
        ("Light 1/4", 0.200),
        ("Medium 1/2", 0.340),
        ("Strong 1", 0.480),
    ):
        presets.append(_build_preset("Sparkle Highlight Veil", label, sp_sigmas, sp_shape, eta, sp_tint))

    # 4. Classic Soft Focus: optical lenslet / spherical-aberration micro-bloom smoothing skin texture.
    sf_sigmas = (1.80, 5.20, 15.00, 45.00)
    sf_shape = (0.42, 0.32, 0.18, 0.08)
    sf_tint = (1.06, 1.00, 0.92)
    for label, eta in (
        ("Subtle 1/8", 0.120),
        ("Light 1/4", 0.240),
        ("Medium 1/2", 0.400),
        ("Strong 1", 0.580),
    ):
        presets.append(_build_preset("Classic Soft Focus", label, sf_sigmas, sf_shape, eta, sf_tint))

    # 5. Warm Edge Soft: unmistakable golden-amber atmospheric glow around highlights & silhouettes.
    we_sigmas = (2.50, 10.00, 36.00, 125.00)
    we_shape = (0.16, 0.26, 0.32, 0.26)
    we_tint = (1.42, 1.02, 0.42)
    for label, eta in (
        ("Subtle 1/8", 0.110),
        ("Light 1/4", 0.220),
        ("Medium 1/2", 0.360),
        ("Strong 1", 0.520),
    ):
        presets.append(_build_preset("Warm Edge Soft", label, we_sigmas, we_shape, eta, we_tint))

    assert_zero_trademarks([p.family for p in presets] + [p.preset for p in presets])
    return presets


def write_roptics_v3(out_path: Path, presets: Sequence[DiffusionPresetSpec]) -> Path:
    assert_zero_trademarks([p.family for p in presets] + [p.preset for p in presets])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    buf = bytearray()
    buf += struct.pack("<4s3I", ROPT_MAGIC, ROPT_VERSION, len(presets), 0)
    for p in presets:
        fam_b = p.family.encode("utf-8")
        pre_b = p.preset.encode("utf-8")
        if len(fam_b) >= 48 or len(pre_b) >= 32:
            raise ValueError(f"Diffusion name exceeds fixed buffer: {p.family!r} / {p.preset!r}")
        packed_flags = (
            ((1 << 31) if p.is_free else 0)
            | ((p.since_major & 0x7F) << 24)
            | (p.flags & 0x00FFFFFF)
        )
        buf += struct.pack("<48s32sII", fam_b, pre_b, 4, packed_flags)
        buf += struct.pack("<4f", *p.sigmas)
        for k in range(4):
            buf += struct.pack("<3f", *p.weights[k])
    out_path.write_bytes(buf)
    return out_path


def read_roptics(path: Path) -> tuple[int, list[DiffusionPresetSpec]]:
    data = path.read_bytes()
    if len(data) < 16:
        raise ValueError(f"{path} too short")
    magic, version, count, _reserved = struct.unpack_from("<4s3I", data, 0)
    if magic != ROPT_MAGIC or version not in (1, 2, 3):
        raise ValueError(f"Unexpected ROPT header in {path}: magic={magic!r}, version={version}")
    offset = 16
    presets: list[DiffusionPresetSpec] = []
    for _ in range(count):
        fam_raw, pre_raw, scale_count, packed_flags = struct.unpack_from("<48s32sII", data, offset)
        offset += 88
        sigmas = struct.unpack_from("<4f", data, offset)
        offset += 16
        w_list: list[tuple[float, float, float]] = []
        for _k in range(4):
            w_list.append(struct.unpack_from("<3f", data, offset))
            offset += 12
        is_free = version >= 2 and bool(packed_flags & (1 << 31))
        since_major = (packed_flags >> 24) & 0x7F
        if since_major == 0:
            since_major = 1
        presets.append(
            DiffusionPresetSpec(
                family=fam_raw.split(b"\x00", 1)[0].decode("utf-8"),
                preset=pre_raw.split(b"\x00", 1)[0].decode("utf-8"),
                sigmas=sigmas,  # type: ignore[arg-type]
                weights=(w_list[0], w_list[1], w_list[2], w_list[3]),
                is_free=is_free,
                since_major=since_major,
                flags=packed_flags & 0x00FFFFFF,
            )
        )
    return version, presets


def bake_diffusion_catalog(out_dir: Path) -> tuple[Path, list[dict]]:
    presets = build_clean_diffusion_presets()
    out_path = write_roptics_v3(out_dir / "diffusion_catalog.roptics", presets)
    summary = [asdict(p) for p in presets]
    (out_dir / "diffusion_manifest.json").write_text(
        json.dumps(
            {
                "format": "ROPT",
                "version": ROPT_VERSION,
                "preset_count": len(presets),
                "presets": summary,
            },
            indent=2,
            sort_keys=True,
        )
        + "\n",
        encoding="utf-8",
    )
    return out_path, summary
