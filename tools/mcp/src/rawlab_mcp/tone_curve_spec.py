"""Tone curve schema v30 protocol descriptors and tool documentation strings."""

from __future__ import annotations

MAX_RECIPE_SCHEMA_VERSION = 30
TONE_CURVE_ALGORITHMS = ("per_channel", "hue_preserving")
TONE_CURVE_V30_OPTIONAL_KEYS = ("algorithm", "refine_saturation")
TONE_CURVE_REFINE_SATURATION_RANGE = (0.0, 100.0)

TONE_CURVE_PRESET_DOC_SUFFIX = (
    " Also supports v30 tone curve optional keys on light.curve "
    "(algorithm: 'per_channel'|'hue_preserving', refine_saturation: 0..100 when algorithm='hue_preserving') "
    "and light.curve.parametric (algorithm: 'per_channel'|'hue_preserving')."
)

TONE_CURVE_SYNC_DOC_SUFFIX = (
    " tone_curve supports optional v30 keys algorithm ('per_channel'|'hue_preserving'; omitted selects the core "
    "new-curve switch when the photo's existing curve block is at default, otherwise keeps the photo's current "
    "algorithm) and refine_saturation (0..100, hue_preserving only; apply_to_luminosity=true on a new hue_preserving "
    "curve maps to refine_saturation=0 with a note)."
)
