"""Tone curve schema v30 protocol descriptors and tool documentation strings."""

from __future__ import annotations

MAX_RECIPE_SCHEMA_VERSION = 30
TONE_CURVE_ALGORITHMS = ("per_channel", "hue_preserving")
TONE_CURVE_V30_OPTIONAL_KEYS = ("algorithm", "refine_saturation")
TONE_CURVE_REFINE_SATURATION_RANGE = (0.0, 100.0)

TONE_CURVE_BY_ALGORITHM: dict[str, dict[str, object]] = {
    "per_channel": {
        "recipe_min_version": 5,
        "interpolation": "pchip",
        "monotone": True,
        "allows_decreasing": False,
        "apply_to_luminosity": True,
        "refine_saturation": False,
    },
    "hue_preserving": {
        "recipe_min_version": 30,
        "interpolation": "natural_cubic_spline",
        "monotone": False,
        "allows_decreasing": True,
        "apply_to_luminosity": False,
        "refine_saturation": True,
        "refine_saturation_range": [0, 100],
    },
}

TONE_CURVE_PRESET_DOC_SUFFIX = (
    " Also supports v30 tone curve optional keys on light.curve "
    "(algorithm: 'per_channel'|'hue_preserving' — per_channel uses monotone PCHIP and supports "
    "light.curve.apply_to_luminosity; hue_preserving uses natural cubic spline allowing decreasing y, "
    "does not allow apply_to_luminosity=true, and supports refine_saturation: 0..100) "
    "and light.curve.parametric (algorithm: 'per_channel'|'hue_preserving')."
)

TONE_CURVE_SYNC_DOC_SUFFIX = (
    " tone_curve supports optional v30 keys algorithm ('per_channel'|'hue_preserving'; per_channel uses monotone "
    "PCHIP with apply_to_luminosity, whereas hue_preserving uses natural cubic spline allowing decreasing y, "
    "disallows apply_to_luminosity=true, and adds refine_saturation 0..100). When algorithm is omitted: if the "
    "photo's existing curve block is at default, non-zero s_curve selects 'per_channel' and otherwise the core "
    "new-curve switch is used; if the photo already has a non-default curve, its current algorithm is kept. "
    "Omitting algorithm with apply_to_luminosity=true on a hue_preserving curve (new or existing) converts to "
    "refine_saturation=0 with a note."
)
