"""Built-in B->S->H darkroom grading skill knowledge & custom Markdown loader.

Shared prompt rules and scene profiles for RawLab's MCP darkroom agent.
Zero third-party dependencies.
"""

from __future__ import annotations

from pathlib import Path
import re
from typing import Any, Callable
from urllib.parse import urlsplit, urlunsplit

SKILL_PROFILES: tuple[str, ...] = (
    "auto",
    "portrait_skin",
    "landscape_depth",
    "japanese_airy",
    "analog_film",
    "night_cinema",
    "monochrome_zen",
)

MAX_CUSTOM_SKILL_CHARS = 12000

_CORE_RULES = (
    "CORE B->S->H DARKROOM RULES (v25):\n"
    "1. Tone is bone, color is skin: lock exposure, black/white points, highlights/shadows, and curve BEFORE saturation, HSL, calibration, selective_color, or color_grading.\n"
    "2. Brightening lowers perceptual saturation; compensate with gentle vibrance (+4..+14) or contrast instead of excessive global saturation.\n"
    "3. Perceived luminance is green-channel dominant (red secondary, blue minor). A dark red histogram tail reads as cyan-blue shadows.\n"
    "4. Visual Fuse rescue: for extreme under/overexposure, restore luminance separation first using exposure, highlights, shadows, black/white points, and curve.apply_to_luminosity=true.\n"
    "5. Weber-Fechner grayness paradox: lifting shadows blindly without a true dark toe anchor creates washed-out haze. For midtone-clumped flat histograms, apply a 4-corner stretch (black_point + white_point) before gentle dehaze.\n"
    "6. Skin anchor window (when skin is present): target H 16-38 deg, S 18-48%, B 42-78% (East Asian natural: H 20-30, S 22-36, B 58-72; Cold-White airy: H 18-26, S 14-26, B 68-80). Prefer point_color variance (+15..+35) over blurring.\n"
    "7. Hard anti-patterns: NEVER subtract yellow from selective_color blacks (turns deep shadows blue-purple); keep selective_color whites tweaks gentle (<=+-6, relative mode); avoid heavy negative clarity (< -20) for softness (use subtle bloom instead); protect smooth skin/sky with detail.sharpening.luminance_v2=true and masking 60-85; avoid slamming blue HSL luminance to prevent edge halos; never rely on extreme negative color_grading.shadows.luminance (keep within -8..+8); keep custom curves mutually exclusive with s_curve.\n"
    "8. Use UI units strictly (negative highlights RECOVER highlights; positive shadows LIFT shadows). In mode='diff', every numeric value is a signed DELTA added to current_ui_state: for color.white_balance.temperature_kelvin pass either a signed delta in -1800..+1800 (gentle -350..+350 for intentional twilight/sunset mood; decisive shift plus color.white_balance.tint -25..+35 for severe unwanted casts) OR an exact target Kelvin >= 2000 (e.g. 3500 or 8800; note: protocol always uses Kelvin even though non-RAW SDR v5 UI displays -100..100 mapped via K = 1e6 / (1e6/6500 - 1.3*u)), and omit non-zero-default thresholds (halation.threshold default 75, bloom.threshold default 70) unless shifting by a small delta (-5..+5). On step >= 2 in mode='diff', inspect current_ui_state first and omit (or pass 0) levers already adjusted on earlier steps so you never double-apply deltas. Prefer 3-6 targeted levers per pass and stop when converged.\n"
    "9. Composition & Geometry rescue: when the preview image shows a visibly crooked horizon, leaning architectural verticals, or distracting edge obstructions/clutter (or when the user asks to fix composition), apply geometry.straighten_degrees (-45..+45 deg: POSITIVE +deg rotates CLOCKWISE, lowering the right side to level a horizon sloping UP toward the right; NEGATIVE -deg rotates COUNTER-CLOCKWISE, raising the right side to level a horizon sloping DOWN toward the right), geometry.perspective.vertical (-100..+100: NEGATIVE -10..-45 widens upward-converging building tops; POSITIVE +10..+45 widens downward-converging bottoms), geometry.perspective.horizontal (-100..+100), and/or geometry.crop.{x,y,width,height} (UI % 0..100, top-left origin, x+width<=100, y+height<=100; in mode='diff' width/height start at 100 so pass negative deltas like -28 or use mode='absolute'). When making major >5 deg rotation or >15% crop, set done=false so you can inspect the next preview step and verify level alignment and clean subject framing."
)

_PROFILE_PLAYBOOKS: dict[str, str] = {
    "portrait_skin": (
        "SCENE PROFILE [portrait_skin]: Clean film portrait.\n"
        "- Exposure for cheek B 62-72%, highlights -25..-45, shadows +15..+30, curve.apply_to_luminosity=true.\n"
        "- HSL: red h:+4..+8 s:-8..-14 l:+2..+6; orange h:-2..+2 s:-4..-10 l:+6..+12; yellow/green slightly muted.\n"
        "- Optional point_color on skin anchor with variance +15..+30; gentle shadows cool (205 deg, sat 2-4), highlights warm (42 deg, sat 2-4).\n"
        "- Use bloom (amount +6..+12; default threshold 70 is already ideal, omit threshold in diff mode or shift -4..+6) and detail.sharpening.luminance_v2=true with masking 65-80."
    ),
    "landscape_depth": (
        "SCENE PROFILE [landscape_depth]: Atmospheric landscape & spatial depth.\n"
        "- Protect sky/canopy highlights (-40..-70), lift shadows (+20..+45), 4-corner stretch (black_point -6..-14, white_point +8..+18).\n"
        "- Keep global dehaze restrained on mist (<= +6 for foggy forests; +6..+16 clear golden hour).\n"
        "- Calibration gold-teal separation: red_hue +6..+14, blue_hue -10..-20, blue_saturation +8..+20.\n"
        "- Near warm/sharp vs far cool/soft: cool shadows (210-222 deg), warm highlights (40-48 deg). Add local_masks (linear_gradient sky or luminance_range mist) and defringe_purple_amount 2-5 on backlit trees."
    ),
    "japanese_airy": (
        "SCENE PROFILE [japanese_airy]: High-key Japanese airy daylight.\n"
        "- Exposure +0.20..+0.55 EV, contrast -6..-14, highlights -20..-38, shadows +22..+40, mild matte toe (black_point +2..+6 while preserving clean shadow anchor), curve.apply_to_luminosity=true.\n"
        "- Calibration: green_hue +8..+16, green_saturation -6..-12, blue_hue -12..-22.\n"
        "- HSL/Selective Color: shift blue toward cyan-azure (-16..-24), soft aqua (+6..+12), muted yellows; cool shadow whisper (200 deg, sat 2-4), creamy highlights (44 deg, sat 3-5).\n"
        "- Subtle bloom (amount 8-12) and 120 negative_asymmetric grain (amount 5-10)."
    ),
    "analog_film": (
        "SCENE PROFILE [analog_film]: Analog emulsion & optical film character.\n"
        "- Contrast +6..+16, highlights -25..-45, shadows +8..+20, matte curve toe [0, 0.025] and soft shoulder [1, 0.96].\n"
        "- Selective Color (relative): subtle warm whites (yellow +4..+8), cool cyan blacks (+3..+6, NEVER -yellow).\n"
        "- Film optics: halation (amount +10..+22; default threshold 75 is already set, omit threshold in diff mode or shift -5..+5), bloom (+6..+14), grain (amount +12..+24, tone_curve=negative_asymmetric, format_preset=135)."
    ),
    "night_cinema": (
        "SCENE PROFILE [night_cinema]: Night cinema & neon mood.\n"
        "- Clamp neon highlight cores (-50..-80), keep deep ambiance rich (black_point -4..0, contrast +10..+22, shadows +10..+30).\n"
        "- Calibration: blue_hue -18..-32, blue_saturation +10..+24, green_hue +10..+25.\n"
        "- Grading: cyan shadows (195-215 deg, sat 10-18), tungsten or magenta highlights (28-48 or 320-340 deg, sat 8-14), balance -15.\n"
        "- Iconic halation (+10..+24; default threshold 75 is already set, omit threshold in diff mode or shift -5..+5) and restrained shadow lift (+12..+28) keeping dusk/night depth grounded."
    ),
    "monochrome_zen": (
        "SCENE PROFILE [monochrome_zen]: Minimalist monochrome silver & Song/Wabi-Sabi tone discipline.\n"
        "- Enable color.bw.enabled=true and shape tonality with color.bw.mixer (darken blue -30..-55 & aqua -20..-35 for skies; lift orange/red +10..+28 for portraits).\n"
        "- Anchor deep blacks (12-25% in 0-10% bin) and crisp luminous highlights, contrast +14..+28, curve.apply_to_luminosity=true.\n"
        "- Fine silver grain (amount 12-22, tone_curve=negative_asymmetric, format_preset=135)."
    ),
}

_V25_OUTPUT_CONTRACT = (
    "RESPONSE CONTRACT:\n"
    "Respond strictly with ONE JSON object describing the next action:\n"
    "- apply_edits: {action: 'apply_edits', mode: 'diff'|'absolute', units: 'ui', changes: {<field_id>: <value>}, mask_stack?: [...], source_note?: string}\n"
    "- render_preview: {action: 'render_preview', adjustments_override: {units: 'ui', changes: {<field_id>: <value>}, mask_stack?: [...]}}, where the values are read as in mode='diff'\n"
    "- done: {action: 'done'}\n"
    "Supported v25 field families in changes: looks.*, light.{exposure,contrast,highlights,shadows,s_curve,curve,curve.apply_to_luminosity,curve.parametric}, "
    "tone.{black_point,white_point}, color.{white_balance.*,vibrance,saturation,hsl.*,calibration.*,grading.{shadows,midtones,highlights,global,blending,balance},point_color,selective_color,bw.enabled,bw.mixer}, "
    "effects.{clarity,dehaze,texture,vignette.*,grain.*,halation.*,bloom.*}, "
    "detail.{sharpening,sharpening.luminance_v2,sharpening.radius,sharpening.detail,sharpening.masking,denoise.enabled,denoise.luma,denoise.chroma,denoise.coarse}, "
    "geometry.{straighten_degrees,crop.x,crop.y,crop.width,crop.height,perspective.horizontal,perspective.vertical,quarter_turns,flip_horizontal,flip_vertical,lens.defringe_*}.\n"
    "LOCAL MASKS RULE: current_ui_state lists the masks as local.masks; edit them only through mask_stack, never in changes. mask_stack is a differential list of layer changes — unnamed layers, components, sliders, and curves stay untouched, unknown or omitted ids add a new layer at the end, and deleting requires {'id':'...','remove':true}. "
    "Examples — change: [{'id':'mask-1','adjustments':{'light.exposure':-0.4}}]; add: [{'id':'sky','kind':'linear_gradient','adjustments':{'light.exposure':-0.5}}]; remove: [{'id':'mask-1','remove':true}].\n"
    "Do not emit raw prose outside JSON."
)


def _normalize_profile(profile: str | None) -> str:
    val = (profile or "auto").strip().lower()
    return val if val in SKILL_PROFILES else "auto"


def infer_effective_skill_profile(
    requested_profile: str | None,
    intent: str | None = None,
    region_anchors: list[Any] | None = None,
) -> str:
    req = _normalize_profile(requested_profile)
    if req != "auto":
        return req
    text = (intent or "").lower()
    if any(k in text for k in ("黑白", "银盐", "单色", "monochrome", "black and white", "b&w", "acros", "禅意", "zen")):
        return "monochrome_zen"
    if any(k in text for k in ("夜景", "霓虹", "赛博", "电影感", "night", "neon", "cyberpunk", "cinestill", "tungsten")):
        return "night_cinema"
    if any(k in text for k in ("日系", "青空", "滨田", "空气感", "通透", "japanese", "airy", "high-key", "hamada", "sakai")):
        return "japanese_airy"
    if any(k in text for k in ("人像", "肤色", "皮肤", "冷白", "portrait", "skin", "face", "cheek")):
        return "portrait_skin"
    if any(k in text for k in ("复古", "胶片", "怀旧", "portra", "kodachrome", "ektar", "analog", "vintage", "film", "halation")):
        return "analog_film"
    if any(k in text for k in ("风光", "风景", "雪山", "日落", "黄昏", "森林", "迷雾", "landscape", "sunset", "golden", "forest", "mist", "sky")):
        return "landscape_depth"
    for anchor in region_anchors or []:
        label = (anchor.get("label") if isinstance(anchor, dict) else getattr(anchor, "label", "")) or ""
        if any(k in str(label).lower() for k in ("skin", "face", "cheek", "肤")):
            return "portrait_skin"
    return "portrait_skin" if region_anchors else "landscape_depth"


def compute_scope_cues(scopes: dict[str, Any] | None) -> list[str]:
    if not isinstance(scopes, dict):
        return []
    cues: list[str] = []
    clip_hi = float(scopes.get("highlight_clip_pct", scopes.get("white_clip_pct", 0.0)) or 0.0)
    clip_lo = float(scopes.get("shadow_clip_pct", scopes.get("black_clip_pct", 0.0)) or 0.0)
    oversat = float(scopes.get("oversat_pct", 0.0) or 0.0)
    blacks = scopes.get("blacks_0_10_pct")
    whites = scopes.get("whites_90_100_pct")
    mids = scopes.get("midtones_25_75_pct")
    if clip_hi > 1.0:
        cues.append(f"Highlights clipping ({clip_hi:.2f}%): recover highlights (-25..-65) before EV shift.")
    if clip_lo > 2.5:
        cues.append(f"Shadows clipping ({clip_lo:.2f}%): lift shadows carefully while keeping a clean toe anchor.")
    if oversat > 1.0:
        cues.append(f"Oversaturation detected ({oversat:.2f}%): prefer vibrance/curve.apply_to_luminosity over saturation push.")
    if isinstance(mids, (int, float)) and mids > 78.0:
        cues.append("Midtone clump detected: apply 4-corner stretch (black_point/white_point) before gentle dehaze.")
    if isinstance(blacks, (int, float)) and blacks < 1.0 and isinstance(whites, (int, float)) and whites < 2.0:
        cues.append("Flat low-contrast haze (Weber-Fechner grayness): anchor blacks & whites before creative color.")
    cast = scopes.get("cast_hint")
    if isinstance(cast, str) and cast not in ("", "balanced", "insufficient_neutrals"):
        cues.append(f"Color balance reading: {cast}. For intentional twilight/sunset/neon scenes keep WB shifts gentle (<= +-400K) to preserve mood; if white/neutral surfaces show a clear unwanted indoor tungsten-yellow, fluorescent-green, or heavy blue cast, neutralize decisively (-1800..+1800K delta + tint, or exact Kelvin in mode='absolute').")
    skin = scopes.get("skin_anchor")
    if isinstance(skin, dict) and (skin.get("in_window") is False or (skin.get("detected") is True and skin.get("in_target_window") is False)):
        cues.append("Warm/skin probe outside portrait HSB window (H:16-38, S:18-48%, B:42-78%): ONLY recover into portrait cheek brightness if a real human face/skin is visible in the preview image; for non-portrait scenes (streetlights, architecture, sunset), ignore portrait cheek brightness targets.")
    return cues


def strip_yaml_frontmatter(markdown: str) -> str:
    if not markdown.startswith("---"):
        return markdown
    lines = markdown.splitlines(keepends=True)
    if not lines or lines[0].strip() != "---":
        return markdown
    for idx in range(1, len(lines)):
        if lines[idx].strip() == "---":
            return "".join(lines[idx + 1:]).lstrip()
    return markdown


def load_custom_skill_markdown(path: Path | str, *, max_chars: int = MAX_CUSTOM_SKILL_CHARS) -> str:
    p = Path(path)
    raw_bytes = p.read_bytes()
    if b"\x00" in raw_bytes:
        raise ValueError("Custom skill file must not contain NUL bytes.")
    text = raw_bytes.decode("utf-8", errors="replace").strip()
    text = strip_yaml_frontmatter(text).strip()
    if not text:
        raise ValueError("Custom skill Markdown file is empty.")
    if len(text) > max_chars:
        text = text[:max_chars].rstrip() + "\n[...truncated]"
    return text


def resolve_custom_skill_markdown(custom_skill_path: str | None, read_path_fn: Any) -> str | None:
    if not custom_skill_path:
        return None
    from .errors import AdapterError

    checked = read_path_fn(custom_skill_path)
    try:
        return load_custom_skill_markdown(checked.canonical)
    except (OSError, ValueError) as exc:
        raise AdapterError(f"Invalid custom skill file: {exc}", "invalid_argument") from exc


def build_darkroom_system_prompt(
    *,
    requested_profile: str | None = "auto",
    intent: str | None = None,
    region_anchors: list[Any] | None = None,
    custom_skill_markdown: str | None = None,
    convergence_requested: bool = False,
) -> str:
    effective = infer_effective_skill_profile(requested_profile, intent, region_anchors)
    sections = [
        "You are RawLab Natural-Language Darkroom Assistant.",
        _CORE_RULES,
        _PROFILE_PLAYBOOKS.get(effective, _PROFILE_PLAYBOOKS["landscape_depth"]),
    ]
    custom = (custom_skill_markdown or "").strip()
    if custom:
        clean = strip_yaml_frontmatter(custom).strip()
        if len(clean) > MAX_CUSTOM_SKILL_CHARS:
            clean = clean[:MAX_CUSTOM_SKILL_CHARS].rstrip() + "\n[...truncated]"
        sections.append(f"USER CUSTOM SKILL OVERRIDE:\n{clean}")
    if convergence_requested:
        sections.append(
            "CONVERGENCE PASS: Previous pass left clipping, oversaturation, or a warm/skin probe out of window. "
            "Make small surgical corrections (do not restart the grade). If no human face/skin is visible in the preview image, "
            "do NOT brighten the scene just to satisfy portrait cheek targets — only fix real highlight clipping or oversaturation."
        )
    sections.append(_V25_OUTPUT_CONTRACT)
    return "\n\n".join(sections)


def mentions_raster(value: Any) -> bool:
    """Whether a mask list or edit contains an image mask, or a field of one."""
    if isinstance(value, list):
        return any(mentions_raster(item) for item in value)
    return isinstance(value, dict) and ("raster" in value or value.get("kind") == "raster" or mentions_raster(list(value.values())))


def without_raster_data(value: Any) -> Any:
    """Describe image masks without their pixel data, which is 30-190 KB of base64 a model cannot use."""
    if isinstance(value, list):
        return [without_raster_data(item) for item in value]
    if not isinstance(value, dict):
        return value
    return {
        key: {k: v for k, v in item.items() if k != "data"} if key == "raster" and isinstance(item, dict) else without_raster_data(item)
        for key, item in value.items()
    }


def settle_image_masks(
    apply_resp: dict[str, Any],
    *,
    current_ui: dict[str, Any],
    next_ui: dict[str, Any],
    mask_stack: list[dict[str, Any]] | None,
    read_state: Callable[[], dict[str, Any]],
) -> tuple[dict[str, Any], list[dict[str, Any]] | None, list[str]]:
    """After an edit that touches masks or returns mask_edit, sync local.masks from the window reply and report refusals."""
    state_ui = apply_resp.get("state_ui")
    mask_edit = apply_resp.get("mask_edit")
    if isinstance(mask_edit, dict) and mask_edit.get("reason") == "changed_since_read":
        # The window accepts edits of these layers again only after a new get_state.
        state_ui = read_state().get("state_ui")
    held = state_ui.get("local.masks") if isinstance(state_ui, dict) else None
    has_mask_part = isinstance(mask_edit, dict) or mentions_raster([current_ui.get("local.masks"), next_ui.get("local.masks"), mask_stack, held])
    if not has_mask_part:
        return next_ui, mask_stack, []
    refused = [str(fid) for fid in apply_resp.get("clamped_fields") or []]
    if isinstance(mask_edit, dict) and mask_edit.get("status") == "refused" and "local.masks" not in refused:
        refused.append("local.masks")
    if isinstance(state_ui, dict):
        next_ui = {key: value for key, value in next_ui.items() if key != "local.masks"} | ({"local.masks": held} if held else {})
        if isinstance(mask_edit, dict) and mask_stack is not None:
            # The edit only lists changes; the finished masks are the ones the window reports back.
            mask_stack = held.get("layers", []) if isinstance(held, dict) else list(held or [])
    return next_ui, None if "local.masks" in refused else mask_stack, refused


def enrich_telemetry_with_skill(
    telemetry: dict[str, Any],
    *,
    requested_profile: str | None = "auto",
    intent: str | None = None,
    region_anchors: list[Any] | None = None,
) -> dict[str, Any]:
    effective = infer_effective_skill_profile(requested_profile, intent, region_anchors)
    telemetry["skill_profile"] = effective
    cues = compute_scope_cues(telemetry.get("scopes"))
    if cues:
        telemetry["scope_hints"] = cues
    return telemetry


_THINK_BLOCK_RE = re.compile(r"(?is)<think\b[^>]*>.*?</think>")
_HTTP_STATUS_RE = re.compile(r"^VLM HTTP (400|422):\s*(.*)$", re.DOTALL)
_TEXT_ONLY_HINTS = ("image_url", "multimodal", "vision", "expected a string", "image input")


def normalize_openai_chat_url(endpoint: str) -> str:
    """Normalize an OpenAI-compatible base or full endpoint URL to .../chat/completions."""
    raw = (endpoint or "").strip()
    parts = urlsplit(raw)
    path = parts.path.rstrip("/")
    if not path:
        path = "/v1/chat/completions"
    elif not path.lower().endswith("/chat/completions"):
        path = f"{path}/chat/completions"
    return urlunsplit((parts.scheme, parts.netloc, path, parts.query, parts.fragment))


def is_reasoning_openai_model(model: str | None) -> bool:
    """Return True for DeepSeek reasoning models that reject temperature/response_format."""
    m = (model or "").strip().lower()
    return "deepseek-reasoner" in m or "deepseek-r1" in m


def is_text_only_image_rejection(error_message: str) -> bool:
    """Return True when an HTTP 400/422 error indicates the server rejected image_url input."""
    match = _HTTP_STATUS_RE.match((error_message or "").strip())
    if not match:
        return False
    body_lower = match.group(2).lower()
    return any(hint in body_lower for hint in _TEXT_ONLY_HINTS)


def strip_thinking_blocks(raw: str) -> str:
    """Remove <think>...</think> reasoning blocks emitted by reasoning models."""
    return _THINK_BLOCK_RE.sub("", raw or "").strip()


_THRESHOLD_MASK_TARGET_FIELDS = frozenset({
    "effects.halation.threshold",
    "effects.bloom.threshold",
    "detail.sharpening.masking",
})


_CROP_EXTENT_TARGET_FIELDS = frozenset({
    "geometry.crop.width",
    "geometry.crop.height",
})


def resolve_diff_numeric_target(field_id: str, current_val: float, input_val: float) -> float:
    """Resolve target numeric value in diff mode, disambiguating unambiguous absolute targets from LLMs."""
    if field_id == "color.white_balance.temperature_kelvin":
        if current_val >= 2000.0 and 2000.0 <= input_val <= 50000.0:
            return input_val
    elif field_id in _THRESHOLD_MASK_TARGET_FIELDS:
        if current_val >= 50.0 and 40.0 <= input_val <= 98.0 and (current_val + input_val) > 99.0:
            return input_val
    elif field_id in _CROP_EXTENT_TARGET_FIELDS:
        if current_val >= 50.0 and 10.0 <= input_val <= 99.5 and (current_val + input_val) > 100.5:
            return input_val
    return current_val + input_val


def wrap_quarter_turns(field_id: str, target: float) -> float:
    """Quarter turns go round: one more after 3 is 0, one less than 0 is 3. Other fields stay as they are."""
    return float(round(target) % 4) if field_id == "geometry.quarter_turns" else target
