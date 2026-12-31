"""Spec normalization and v25 parameter validation for rawlab_agent."""

from __future__ import annotations

import math
from pathlib import Path
from typing import Any

from agent_discovery import (
    BW_MIXER_CHANNELS,
    HSL_CHANNELS,
    RASTER_EXTENSIONS,
    SELECTIVE_COLOR_BANDS,
    X3F_EXTENSIONS,
    AgentError,
    resolve_look,
)


def _clamp(val: float, lo: float, hi: float) -> float:
    v = float(val)
    if not math.isfinite(v):
        raise AgentError("invalid_number", f"Nonfinite numeric value: {val}")
    return max(lo, min(hi, v))


def _pick(*candidates: Any) -> Any:
    for c in candidates:
        if c is not None:
            return c
    return None


def _default_hsl() -> dict[str, list[float]]:
    return {"hue": [0.0] * 8, "saturation": [0.0] * 8, "lightness": [0.0] * 8}


def _parse_hsl(raw_hsl: Any, base: dict[str, list[float]] | None = None) -> dict[str, list[float]]:
    hsl = {k: list(v) for k, v in (base or _default_hsl()).items()}
    if not raw_hsl:
        return hsl
    if not isinstance(raw_hsl, dict):
        raise AgentError("invalid_spec", "hsl must be an object")
    if any(k in raw_hsl for k in ("hue", "saturation", "lightness")):
        for axis in ("hue", "saturation", "lightness"):
            if axis in raw_hsl:
                arr = raw_hsl[axis]
                if not isinstance(arr, list) or len(arr) != 8:
                    raise AgentError("invalid_spec", f"hsl.{axis} must be a list of 8 numbers")
                hsl[axis] = [_clamp(x, -100.0, 100.0) for x in arr]
        return hsl
    channel_index = {name: idx for idx, (name, _) in enumerate(HSL_CHANNELS)}
    channel_index["cyan"] = channel_index["aqua"]
    axis_aliases = {"h": "hue", "hue": "hue", "s": "saturation", "sat": "saturation", "saturation": "saturation", "l": "lightness", "lum": "lightness", "lightness": "lightness"}
    for ch_key, ch_val in raw_hsl.items():
        low_ch = ch_key.lower()
        if low_ch not in channel_index or not isinstance(ch_val, dict):
            raise AgentError("invalid_spec", f"Unknown HSL channel '{ch_key}' or invalid object")
        idx = channel_index[low_ch]
        for ax_key, num in ch_val.items():
            ax = axis_aliases.get(ax_key.lower())
            if not ax:
                raise AgentError("invalid_spec", f"Unknown HSL axis '{ax_key}' on channel '{ch_key}'")
            hsl[ax][idx] = _clamp(num, -100.0, 100.0)
    return hsl


def _validate_curve_shape(shape: dict[str, Any], name: str, allow_free_endpoints: bool = True) -> dict[str, Any]:
    if not isinstance(shape, dict):
        raise AgentError("invalid_spec", f"{name} must be an object")
    mode = str(shape.get("mode", "legacy"))
    pts_raw = shape.get("points", [])
    if mode == "legacy":
        if pts_raw:
            raise AgentError("invalid_spec", f"{name} in legacy mode must have empty points")
        return {"mode": "legacy", "points": []}
    if mode != "custom":
        raise AgentError("invalid_spec", f"Invalid curve mode '{mode}' on {name}")
    if not isinstance(pts_raw, list) or not (2 <= len(pts_raw) <= 33):
        raise AgentError("invalid_spec", f"{name}.points must contain 2..33 pairs")
    pts: list[list[float]] = []
    for pair in pts_raw:
        if not isinstance(pair, (list, tuple)) or len(pair) != 2:
            raise AgentError("invalid_spec", f"Invalid point {pair} in {name}")
        x, y = float(pair[0]), float(pair[1])
        if not (0.0 <= x <= 1.0 and 0.0 <= y <= 1.0):
            raise AgentError("invalid_spec", f"Curve point {[x, y]} out of [0,1] in {name}")
        if pts and (x <= pts[-1][0] or y < pts[-1][1]):
            raise AgentError("invalid_spec", f"Curve points must have strictly increasing x and nondecreasing y in {name}: {pts[-1]} -> {[x, y]}")
        pts.append([round(x, 6), round(y, 6)])
    if not allow_free_endpoints and (pts[0] != [0.0, 0.0] or pts[-1] != [1.0, 1.0]):
        raise AgentError("invalid_spec", f"{name} endpoints must be fixed at [0,0] and [1,1]")
    return {"mode": "custom", "points": pts}


def _default_parametric_curve() -> dict[str, float]:
    return {"highlights": 0.0, "lights": 0.0, "darks": 0.0, "shadows": 0.0, "split_shadow": 0.25, "split_midtone": 0.50, "split_highlight": 0.75}


def _is_parametric_default(param: dict[str, float] | None) -> bool:
    if not param:
        return True
    d = _default_parametric_curve()
    return all(abs(float(param.get(k, d[k])) - d[k]) < 1e-6 for k in d)


def _parse_parametric_curve(raw_p: Any) -> dict[str, float]:
    p = _default_parametric_curve()
    if not isinstance(raw_p, dict):
        return p
    for k, lo, hi in [
        ("highlights", -100.0, 100.0), ("lights", -100.0, 100.0), ("darks", -100.0, 100.0), ("shadows", -100.0, 100.0),
        ("split_shadow", 0.05, 0.45), ("split_midtone", 0.25, 0.75), ("split_highlight", 0.55, 0.95),
    ]:
        if k in raw_p and raw_p[k] is not None:
            p[k] = round(_clamp(raw_p[k], lo, hi), 4)
    if p["split_shadow"] + 0.02 > p["split_midtone"]:
        p["split_midtone"] = round(min(0.75, p["split_shadow"] + 0.02), 4)
    if p["split_midtone"] + 0.02 > p["split_highlight"]:
        p["split_highlight"] = round(min(0.95, p["split_midtone"] + 0.02), 4)
    return p


def _default_curve() -> dict[str, Any]:
    return {
        "master": {"mode": "legacy", "points": []},
        "channels": {c: {"mode": "legacy", "points": []} for c in ("red", "green", "blue")},
        "apply_to_luminosity": False,
        "parametric": _default_parametric_curve(),
    }


def _parse_curve(raw_curve: Any) -> dict[str, Any]:
    res = _default_curve()
    if not raw_curve:
        return res
    res["master"] = _validate_curve_shape({"mode": raw_curve.get("mode", "legacy"), "points": raw_curve.get("points", [])}, "curve")
    raw_ch = raw_curve.get("channels") or {}
    if raw_ch:
        if not isinstance(raw_ch, dict):
            raise AgentError("invalid_spec", "curve.channels must be an object")
        for cname in ("red", "green", "blue"):
            if cname in raw_ch and raw_ch[cname] is not None:
                res["channels"][cname] = _validate_curve_shape(raw_ch[cname], f"curve.channels.{cname}")
    if "apply_to_luminosity" in raw_curve and raw_curve["apply_to_luminosity"] is not None:
        res["apply_to_luminosity"] = bool(raw_curve["apply_to_luminosity"])
    if isinstance(raw_curve.get("parametric"), dict):
        res["parametric"] = _parse_parametric_curve(raw_curve["parametric"])
    return res


def _is_curve_shape_default(shape: dict[str, Any]) -> bool:
    return shape["mode"] == "legacy" and not shape["points"]


def _is_curve_shape_identity(shape: dict[str, Any]) -> bool:
    return shape["mode"] == "legacy" or all(abs(p[0] - p[1]) == 0.0 for p in shape["points"])


def _has_channel_curves(curve: dict[str, Any]) -> bool:
    return any(not _is_curve_shape_default(curve["channels"][c]) for c in ("red", "green", "blue"))


def _scale_curve_shape(shape: dict[str, Any], strength: float) -> dict[str, Any]:
    if shape["mode"] != "custom" or strength == 1.0:
        return shape
    if strength == 0.0:
        return {"mode": "custom", "points": [[0.0, 0.0], [1.0, 1.0]]}
    pts: list[list[float]] = []
    prev_y = 0.0
    for x, y in shape["points"]:
        ny = min(1.0, max(prev_y, x + (y - x) * strength))
        pts.append([x, round(ny, 6)])
        prev_y = ny
    return {"mode": "custom", "points": pts}


def _default_grading() -> dict[str, Any]:
    return {
        "shadows": {"hue": 0.0, "saturation": 0.0, "luminance": 0.0},
        "midtones": {"hue": 0.0, "saturation": 0.0, "luminance": 0.0},
        "highlights": {"hue": 0.0, "saturation": 0.0, "luminance": 0.0},
        "global": {"hue": 0.0, "saturation": 0.0, "luminance": 0.0},
        "blending": 50.0,
        "balance": 0.0,
    }


def _parse_grading_wheel(zobj: dict[str, Any]) -> dict[str, float]:
    hue = _clamp(zobj.get("hue", 0.0), 0.0, 360.0)
    return {
        "hue": round(0.0 if hue >= 360.0 else hue, 4),
        "saturation": round(_clamp(zobj.get("saturation", 0.0), 0.0, 100.0), 4),
        "luminance": round(_clamp(zobj.get("luminance", 0.0), -100.0, 100.0), 4),
    }


def _parse_grading(raw_grading: Any, base: dict[str, Any] | None = None) -> dict[str, Any]:
    src = base or _default_grading()
    res: dict[str, Any] = {z: dict(src.get(z, {"hue": 0.0, "saturation": 0.0, "luminance": 0.0})) for z in ("shadows", "midtones", "highlights", "global")}
    res["blending"] = float(src.get("blending", 50.0))
    res["balance"] = float(src.get("balance", 0.0))
    if not raw_grading:
        return res
    for zone in ("shadows", "midtones", "highlights", "global"):
        if zone in raw_grading and isinstance(raw_grading[zone], dict):
            res[zone] = _parse_grading_wheel(raw_grading[zone])
    if "blending" in raw_grading and raw_grading["blending"] is not None:
        res["blending"] = round(_clamp(raw_grading["blending"], 0.0, 100.0), 4)
    if "balance" in raw_grading and raw_grading["balance"] is not None:
        res["balance"] = round(_clamp(raw_grading["balance"], -100.0, 100.0), 4)
    return res


def _default_calibration() -> dict[str, float]:
    return {k: 0.0 for k in ("shadow_tint", "red_hue", "red_saturation", "green_hue", "green_saturation", "blue_hue", "blue_saturation")}


def _parse_calibration(raw_cal: Any, base: dict[str, float] | None = None) -> dict[str, float]:
    cal = dict(base or _default_calibration())
    if not isinstance(raw_cal, dict):
        return cal
    aliases = {
        "shadow_tint": ("shadow_tint", "shadowTint"), "red_hue": ("red_hue", "redHue"),
        "red_saturation": ("red_saturation", "redSaturation"), "green_hue": ("green_hue", "greenHue"),
        "green_saturation": ("green_saturation", "greenSaturation"), "blue_hue": ("blue_hue", "blueHue"),
        "blue_saturation": ("blue_saturation", "blueSaturation"),
    }
    for key, names in aliases.items():
        for nm in names:
            if nm in raw_cal and raw_cal[nm] is not None:
                cal[key] = round(_clamp(raw_cal[nm], -100.0, 100.0), 4)
                break
    return cal


def _default_selective_color() -> dict[str, Any]:
    return {"method": "relative", "bands": {b: {"cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0} for b in SELECTIVE_COLOR_BANDS}}


def _parse_selective_color(raw_sc: Any, base: dict[str, Any] | None = None) -> dict[str, Any]:
    cur = base or _default_selective_color()
    out: dict[str, Any] = {"method": cur.get("method", "relative"), "bands": {b: dict(cur["bands"][b]) for b in SELECTIVE_COLOR_BANDS}}
    if not isinstance(raw_sc, dict):
        return out
    if raw_sc.get("method") in ("relative", "absolute"):
        out["method"] = str(raw_sc["method"])
    bands_in = raw_sc.get("bands") if isinstance(raw_sc.get("bands"), dict) else raw_sc
    for band in SELECTIVE_COLOR_BANDS:
        bobj = bands_in.get(band)
        if isinstance(bobj, dict):
            for comp in ("cyan", "magenta", "yellow", "black"):
                if comp in bobj and bobj[comp] is not None:
                    out["bands"][band][comp] = round(_clamp(bobj[comp], -100.0, 100.0), 4)
    return out


def _is_selective_color_active(sc: dict[str, Any]) -> bool:
    return sc.get("method", "relative") != "relative" or any(
        sc["bands"][b][c] != 0.0 for b in SELECTIVE_COLOR_BANDS for c in ("cyan", "magenta", "yellow", "black")
    )


def _parse_point_color(raw_pc: Any) -> dict[str, Any]:
    if not isinstance(raw_pc, dict) or not isinstance(raw_pc.get("swatches"), list):
        return {"swatches": []}
    swatches: list[dict[str, Any]] = []
    for sw in raw_pc["swatches"][:8]:
        if not isinstance(sw, dict):
            continue
        sh, ss, sl = sw.get("src_hue", sw.get("srcHue")), sw.get("src_saturation", sw.get("srcSaturation")), sw.get("src_luminance", sw.get("srcLuminance"))
        if sh is None or ss is None or sl is None:
            continue
        hue = _clamp(sh, 0.0, 360.0)
        swatches.append({
            "src_hue": round(0.0 if hue >= 360.0 else hue, 4),
            "src_saturation": round(_clamp(ss, 0.0, 1.0), 6),
            "src_luminance": round(_clamp(sl, 0.0, 1.0), 6),
            "hue_shift": round(_clamp(sw.get("hue_shift", sw.get("hueShift", 0.0)), -100.0, 100.0), 4),
            "saturation_shift": round(_clamp(sw.get("saturation_shift", sw.get("saturationShift", 0.0)), -100.0, 100.0), 4),
            "luminance_shift": round(_clamp(sw.get("luminance_shift", sw.get("luminanceShift", 0.0)), -100.0, 100.0), 4),
            "variance": round(_clamp(sw.get("variance", 0.0), -100.0, 100.0), 4),
            "range": round(_clamp(sw.get("range", 50.0), 0.0, 100.0), 4),
            "hue_range": round(_clamp(sw.get("hue_range", sw.get("hueRange", 50.0)), 0.0, 100.0), 4),
            "sat_range": round(_clamp(sw.get("sat_range", sw.get("satRange", 50.0)), 0.0, 100.0), 4),
            "lum_range": round(_clamp(sw.get("lum_range", sw.get("lumRange", 50.0)), 0.0, 100.0), 4),
            "enabled": bool(sw.get("enabled", True)),
        })
    return {"swatches": swatches}


def _default_bw() -> dict[str, Any]:
    return {"enabled": False, "mixer": {c: 0.0 for c in BW_MIXER_CHANNELS}}


def _parse_bw(raw_bw: Any) -> dict[str, Any]:
    out = _default_bw()
    if not isinstance(raw_bw, dict):
        return out
    if "enabled" in raw_bw and raw_bw["enabled"] is not None:
        out["enabled"] = bool(raw_bw["enabled"])
    mx = raw_bw.get("mixer") if isinstance(raw_bw.get("mixer"), dict) else {}
    for ch in BW_MIXER_CHANNELS:
        if ch in mx and mx[ch] is not None:
            out["mixer"][ch] = round(_clamp(mx[ch], -100.0, 100.0), 4)
    return out


def _is_bw_active(bw: dict[str, Any]) -> bool:
    return bool(bw.get("enabled")) or any(bw["mixer"][c] != 0.0 for c in BW_MIXER_CHANNELS)


def _scale_analog_obj(kind: str, obj: dict[str, Any] | None, scale: float) -> dict[str, Any] | None:
    if not isinstance(obj, dict):
        return None
    out = {k: (dict(v) if isinstance(v, dict) else v) for k, v in obj.items()}
    if not out.get("enabled") or scale == 1.0:
        return out
    if scale == 0.0:
        out["enabled"] = False
        if kind == "optical_diffusion" and "intensity" in out:
            out["intensity"] = 0.0
        if kind == "film_emulsion":
            if "strength" in out:
                out["strength"] = 0.0
            if "exposure_ev" in out:
                out["exposure_ev"] = 0.0
        return out
    if kind == "optical_diffusion" and "intensity" in out:
        out["intensity"] = round(_clamp(float(out["intensity"]) * scale, 0.0, 3.0), 4)
    elif kind == "film_emulsion":
        if "strength" in out:
            out["strength"] = round(_clamp(float(out["strength"]) * scale, 0.0, 1.0), 4)
        if "exposure_ev" in out:
            out["exposure_ev"] = round(_clamp(float(out["exposure_ev"]) * scale, -4.0, 4.0), 4)
        for sub, hi in (("halation", 2.5), ("grain", 2.5)):
            if isinstance(out.get(sub), dict) and "amount" in out[sub]:
                out[sub]["amount"] = round(_clamp(float(out[sub]["amount"]) * scale, 0.0, hi), 4)
    return out


def _has_v25_features(norm: dict[str, Any]) -> bool:
    cg, grain, sv2, hal, blm, lc = norm["color_grading"], norm["grain"], norm["sharpen_v2"], norm["halation"], norm["bloom"], norm["lens_correction"]
    return bool(
        norm["texture"] != 0.0 or any(v != 0.0 for v in norm["calibration"].values())
        or norm["point_color"]["swatches"] or _is_selective_color_active(norm["selective_color"]) or _is_bw_active(norm["bw"])
        or norm["curve"].get("apply_to_luminosity") or not _is_parametric_default(norm["curve"].get("parametric"))
        or any(cg[z].get("luminance", 0.0) != 0.0 for z in ("shadows", "midtones", "highlights"))
        or cg["global"]["saturation"] != 0.0 or cg["global"]["luminance"] != 0.0 or cg["blending"] != 50.0 or cg["balance"] != 0.0
        or grain["tone_curve"] != "legacy" or grain["format_preset"] != "custom"
        or hal["amount"] != 0.0 or blm["amount"] != 0.0
        or sv2["luminance_v2"] or sv2["radius"] != 1.0 or sv2["detail"] != 25.0 or sv2["masking"] != 0.0
        or lc["defringe_purple_amount"] != 0.0 or lc["defringe_green_amount"] != 0.0 or norm["local_masks"]["layers"]
        or (isinstance(norm.get("optical_diffusion"), dict) and norm["optical_diffusion"].get("enabled"))
        or (isinstance(norm.get("film_emulsion"), dict) and norm["film_emulsion"].get("enabled"))
    )


def _detect_input_kind(input_path: str | None, explicit_type: str | None) -> tuple[str, bool]:
    ext = Path(input_path).suffix.lower() if input_path else ""
    is_x3f = ext in X3F_EXTENSIONS
    if explicit_type in ("raw", "raster"):
        return (explicit_type, is_x3f)
    return ("raster", False) if ext in RASTER_EXTENSIONS else ("raw", is_x3f)


NEW_PHOTO_PROCESSING_VERSION = 5
# Same values as new_raw_default in Shared/specs/adjustment-fields-v1.json.
_NEW_RAW_WAVELET = {"enabled": True, "luma": 0.0, "chroma": 10.0, "coarse": 0.0, "preset": "custom"}
_WAVELET_OFF = {"enabled": False, "luma": 0.0, "chroma": 46.0, "coarse": 50.0, "preset": "detail"}


def _stated_processing_version(spec: dict[str, Any]) -> int | None:
    processing = spec.get("processing")
    value = _pick(spec.get("processing_version"), processing.get("version") if isinstance(processing, dict) else None)
    if value is None:
        return None
    if type(value) is not int or not 1 <= value <= NEW_PHOTO_PROCESSING_VERSION:
        raise AgentError("invalid_spec", f"processing_version must be 1..{NEW_PHOTO_PROCESSING_VERSION}")
    return value


def use_pre_v5_start(norm: dict[str, Any]) -> None:
    """Fall back to the start of a sony2fuji that predates processing version 5."""
    norm["processing_version"] = 3
    if norm["input_type"] == "raw" and "exposure_mode" not in norm["stated"]:
        norm["exposure_mode"] = "preview"
    if "wavelet" not in norm["stated"]:
        norm["denoise"]["wavelet"] = dict(_WAVELET_OFF)
    norm["warnings"].append("This sony2fuji does not accept processing version 5; used version 3. Update RawLab to match the editors.")


def _initial_state(eff_input_path: str | None, input_type: str, is_x3f: bool, x3f_mode: str, stated_version: int | None) -> dict[str, Any]:
    version = NEW_PHOTO_PROCESSING_VERSION if stated_version is None else stated_version
    new_raw = input_type == "raw" and not is_x3f and version >= NEW_PHOTO_PROCESSING_VERSION
    return {
        # Start values the spec really wrote. sync-edit sends only these, so a saved photo keeps its own.
        "stated": set() if stated_version is None else {"processing_version"},
        "base_stated": set(),
        "input_path": eff_input_path, "input_type": input_type, "is_x3f": is_x3f,
        "x3f_mode": x3f_mode if x3f_mode in ("normal-v1", "legacy") else "normal-v1",
        "processing_version": version, "look_ref": None, "look_path": None, "film_id": "", "look_kind": "neutral",
        "master_recipe_id": None, "master_recipe_settings_version": None, "recipe_overlay": None, "from_original": False,
        "optical_diffusion": None, "film_emulsion": None, "optical_diffusion_raw": None, "film_emulsion_raw": None,
        "strength_pct": 100.0, "exposure_mode": "sensor" if input_type == "raster" else "preview_display",
        "exposure_ev": 0.0, "brightness": 1.0, "wb_mode": "none" if input_type == "raster" else "camera",
        "temperature_kelvin": 6500.0, "tint": 0.0, "contrast": 0.0, "highlights": 0.0, "shadows": 0.0,
        "black_point": 0.0, "white_point": 0.0, "s_curve": 0.0, "curve": _default_curve(),
        "saturation": 0.0, "vibrance": 0.0, "hsl": _default_hsl(), "color_grading": _default_grading(),
        "calibration": _default_calibration(), "point_color": {"swatches": []},
        "selective_color": _default_selective_color(), "bw": _default_bw(),
        "clarity": 0.0, "dehaze": 0.0, "texture": 0.0,
        "vignette": {"amount": 0.0, "midpoint": 50.0, "roundness": 0.0, "feather": 50.0, "highlights": 0.0},
        "grain": {"amount": 0.0, "size": 25.0, "roughness": 50.0, "tone_curve": "legacy", "format_preset": "custom"},
        "halation": {"amount": 0.0, "threshold": 75.0, "radius": 35.0, "hue": 0.0},
        "bloom": {"amount": 0.0, "threshold": 70.0, "radius": 40.0},
        "sharpening": 0.0, "sharpen_v2": {"luminance_v2": False, "radius": 1.0, "detail": 25.0, "masking": 0.0},
        "denoise": {"raw_level": 0, "chroma_mode": 0, "wavelet": dict(_NEW_RAW_WAVELET if new_raw else _WAVELET_OFF)},
        "lens_correction": {"distortion": False, "tca": False, "vignetting": False, "auto_crop": True, "profile_id": None, "defringe_purple_amount": 0.0, "defringe_purple_hue": 50.0, "defringe_green_amount": 0.0, "defringe_green_hue": 50.0},
        "local_masks": {"layers": []},
        "geometry": {"quarter_turns": 0, "flip_horizontal": False, "flip_vertical": False, "straighten_degrees": 0.0, "perspective": {"horizontal": 0.0, "vertical": 0.0}, "crop": {"x": 0.0, "y": 0.0, "width": 1.0, "height": 1.0}},
        "warnings": [],
    }


def _populate_recipe_styles(dst: dict[str, Any], rec: dict[str, Any], scale: float) -> None:
    dst["contrast"] = _clamp(rec.get("contrastDelta", 0.0) * scale, -100.0, 100.0)
    dst["saturation"] = _clamp(rec.get("saturationDelta", 0.0) * scale, -100.0, 100.0)
    dst["hsl"] = {ax: [_clamp(v * scale, -100.0, 100.0) for v in rec["hsl"][ax]] for ax in ("hue", "saturation", "lightness")}
    tone_rec, atmo_rec = rec.get("tone") or {}, rec.get("atmosphere") or {}
    dst["black_point"] = _clamp(tone_rec.get("blackPoint", 0.0) * scale, -100.0, 100.0)
    dst["white_point"] = _clamp(tone_rec.get("whitePoint", 0.0) * scale, -100.0, 100.0)
    dst["vibrance"] = _clamp(tone_rec.get("vibrance", 0.0) * scale, -100.0, 100.0)
    dst["clarity"] = _clamp(atmo_rec.get("clarity", 0.0) * scale, -100.0, 100.0)
    dst["dehaze"] = _clamp(atmo_rec.get("dehaze", 0.0) * scale, -100.0, 100.0)
    dst["texture"] = _clamp(atmo_rec.get("texture", 0.0) * scale, -100.0, 100.0)
    if rec.get("curve"):
        parsed_rc = _parse_curve(rec["curve"])
        parsed_rc["master"] = _scale_curve_shape(parsed_rc["master"], scale)
        for cname in ("red", "green", "blue"):
            parsed_rc["channels"][cname] = _scale_curve_shape(parsed_rc["channels"][cname], scale)
        dst["curve"] = parsed_rc
    if rec.get("grading"):
        gr = _parse_grading(rec["grading"])
        for z in ("shadows", "midtones", "highlights", "global"):
            gr[z]["saturation"] = round(_clamp(gr[z]["saturation"] * scale, 0.0, 100.0), 4)
            gr[z]["luminance"] = round(_clamp(gr[z]["luminance"] * scale, -100.0, 100.0), 4)
        dst["color_grading"] = gr
    if isinstance(rec.get("calibration"), dict):
        dst["calibration"] = {k: round(_clamp(v * scale, -100.0, 100.0), 4) for k, v in _parse_calibration(rec["calibration"]).items()}
    if isinstance(rec.get("selectiveColor"), dict):
        sc = _parse_selective_color(rec["selectiveColor"])
        for b in SELECTIVE_COLOR_BANDS:
            for c in ("cyan", "magenta", "yellow", "black"):
                sc["bands"][b][c] = round(_clamp(sc["bands"][b][c] * scale, -100.0, 100.0), 4)
        dst["selective_color"] = sc
    if isinstance(rec.get("grain"), dict):
        rg = rec["grain"]
        dst["grain"]["amount"] = round(_clamp(rg.get("amount", 0.0) * scale, 0.0, 100.0), 4)
        if rg.get("size") is not None:
            dst["grain"]["size"] = round(_clamp(rg["size"], 0.0, 100.0), 4)
        if rg.get("roughness") is not None:
            dst["grain"]["roughness"] = round(_clamp(rg["roughness"], 0.0, 100.0), 4)
        if rg.get("toneCurve") in ("legacy", "negative_asymmetric"):
            dst["grain"]["tone_curve"] = rg["toneCurve"]
        if rg.get("formatPreset") in ("custom", "135", "120"):
            dst["grain"]["format_preset"] = rg["formatPreset"]
    if isinstance(rec.get("filmOptics"), dict):
        fo = rec["filmOptics"]
        dst["halation"]["amount"] = round(_clamp(fo.get("halationAmount", 0.0) * scale, 0.0, 100.0), 4)
        for sk, dk, lo, hi in [("halationThreshold", "threshold", 0.0, 100.0), ("halationRadius", "radius", 0.0, 100.0), ("halationHue", "hue", -100.0, 100.0)]:
            if fo.get(sk) is not None:
                dst["halation"][dk] = round(_clamp(fo[sk], lo, hi), 4)
        dst["bloom"]["amount"] = round(_clamp(fo.get("bloomAmount", 0.0) * scale, 0.0, 100.0), 4)
        for sk, dk in [("bloomThreshold", "threshold"), ("bloomRadius", "radius")]:
            if fo.get(sk) is not None:
                dst["bloom"][dk] = round(_clamp(fo[sk], 0.0, 100.0), 4)


def _apply_master_recipe(state: dict[str, Any], master_id: str, recipe_scale: float, catalog: dict[str, Any]) -> None:
    recipes = {r["id"]: r for r in catalog["master_recipes"]}
    if master_id not in recipes:
        raise AgentError("unknown_recipe", f"Unknown master_recipe '{master_id}'.")
    rec = recipes[master_id]
    state["look_ref"] = master_id
    state["master_recipe_id"] = master_id
    state["master_recipe_settings_version"] = int(rec.get("settingsVersion", 6))
    state["recipe_overlay"] = {
        "id": master_id,
        "exposure": round(_clamp(rec.get("exposureDelta", 0.0), -5.0, 5.0), 6),
        "highlights": round(_clamp(-float(rec.get("highlightsDelta", 0.0)) / 100.0, -1.0, 1.0), 6),
        "shadows": round(_clamp(float(rec.get("shadowsDelta", 0.0)) / 100.0, -1.0, 1.0), 6),
        "tint": round(_clamp(rec.get("tintDelta", 0.0), -150.0, 150.0), 4),
    }
    if rec.get("tintDelta", 0.0) != 0.0 and state["input_type"] == "raw":
        state["warnings"].append(f"Master recipe '{master_id}' defines tintDelta={rec['tintDelta']}; stored in recipe_overlay (SessionState resolves camera/auto WB + tintDelta).")
    _populate_recipe_styles(state, rec, recipe_scale)
    if recipe_scale != 1.0:
        unscaled = {
            "grain": dict(state["grain"]), "halation": dict(state["halation"]), "bloom": dict(state["bloom"]),
            "curve": _default_curve(), "color_grading": _default_grading(), "calibration": _default_calibration(),
            "selective_color": _default_selective_color(), "hsl": _default_hsl(),
        }
        _populate_recipe_styles(unscaled, rec, 1.0)
        state["recipe_unscaled"] = unscaled
    raw_od = rec.get("opticalDiffusion") if isinstance(rec.get("opticalDiffusion"), dict) else None
    raw_fe = rec.get("filmEmulsion") if isinstance(rec.get("filmEmulsion"), dict) else None
    state["optical_diffusion_raw"] = raw_od
    state["film_emulsion_raw"] = raw_fe
    state["optical_diffusion"] = _scale_analog_obj("optical_diffusion", raw_od, recipe_scale)
    state["film_emulsion"] = _scale_analog_obj("film_emulsion", raw_fe, recipe_scale)


def _apply_tone_and_wb(state: dict[str, Any], spec: dict[str, Any], input_type: str) -> None:
    light, tone, color, effects, detail = (spec.get(k) or {} for k in ("light", "tone", "color", "effects", "detail"))
    exp_mode = _pick(spec.get("exposure_mode"), light.get("exposure_mode"))
    if exp_mode is not None:
        if input_type == "raster" and exp_mode != "sensor":
            state["warnings"].append(f"Raster input forces exposure_mode='sensor' (ignored '{exp_mode}').")
        elif exp_mode in ("preview_display", "preview", "scene", "sensor"):
            state["exposure_mode"] = exp_mode
            state["stated"].add("exposure_mode")
        else:
            raise AgentError("invalid_spec", f"Invalid exposure_mode '{exp_mode}'")
    for field, lo, hi, src in [
        ("exposure_ev", -20.0, 20.0, _pick(spec.get("exposure_ev"), light.get("exposure_ev"), light.get("ev"), spec.get("ev"))),
        ("contrast", -100.0, 100.0, _pick(spec.get("contrast"), light.get("contrast"), tone.get("contrast"))),
        ("highlights", -100.0, 100.0, _pick(spec.get("highlights"), light.get("highlights"), tone.get("highlights"))),
        ("shadows", -100.0, 100.0, _pick(spec.get("shadows"), light.get("shadows"), tone.get("shadows"))),
        ("black_point", -100.0, 100.0, _pick(spec.get("black_point"), light.get("black_point"), tone.get("black_point"))),
        ("white_point", -100.0, 100.0, _pick(spec.get("white_point"), light.get("white_point"), tone.get("white_point"))),
        ("s_curve", -100.0, 100.0, _pick(spec.get("s_curve"), light.get("s_curve"), tone.get("s_curve"))),
        ("saturation", -100.0, 100.0, _pick(spec.get("saturation"), color.get("saturation"), tone.get("saturation"))),
        ("vibrance", -100.0, 100.0, _pick(spec.get("vibrance"), color.get("vibrance"))),
        ("clarity", -100.0, 100.0, _pick(spec.get("clarity"), effects.get("clarity"))),
        ("dehaze", -100.0, 100.0, _pick(spec.get("dehaze"), effects.get("dehaze"))),
        ("texture", -100.0, 100.0, _pick(spec.get("texture"), effects.get("texture"))),
        ("sharpening", 0.0, 200.0, _pick(spec.get("sharpening"), detail.get("sharpening"))),
    ]:
        if src is not None:
            state[field] = _clamp(src, lo, hi)
            if field in ("exposure_ev", "highlights", "shadows"):
                state["base_stated"].add("exposure" if field == "exposure_ev" else field)
    raw_curve = _pick(spec.get("curve"), light.get("curve"), tone.get("curve"))
    if raw_curve is not None:
        state["curve"] = _parse_curve(raw_curve)
    if state["curve"]["master"]["mode"] == "custom" and state["s_curve"] != 0.0:
        state["warnings"].append("s_curve forced to 0 because custom tone curve is active.")
        state["s_curve"] = 0.0
    wb_obj = _pick(spec.get("white_balance"), color.get("white_balance"))
    wb_mode = wb_obj.get("mode") if isinstance(wb_obj, dict) else _pick(spec.get("wb_mode"), color.get("wb_mode"))
    wb_temp = _pick(wb_obj.get("temperature_kelvin") if isinstance(wb_obj, dict) else None, wb_obj.get("relative_temperature") if isinstance(wb_obj, dict) else None, wb_obj.get("temperature") if isinstance(wb_obj, dict) else None, spec.get("temperature_kelvin"), spec.get("temperature"), color.get("temperature_kelvin"))
    wb_tint = _pick(wb_obj.get("tint") if isinstance(wb_obj, dict) else None, wb_obj.get("relative_tint") if isinstance(wb_obj, dict) else None, spec.get("tint"), color.get("tint"))
    if wb_mode is not None or wb_temp is not None or wb_tint is not None:
        state["base_stated"].add("white_balance")
    if input_type == "raster":
        if wb_mode in ("none", "relative"):
            state["wb_mode"] = wb_mode
        elif wb_mode is None and (wb_temp is not None or wb_tint is not None):
            state["wb_mode"] = "relative"
        else:
            state["wb_mode"] = "none"
            if wb_mode is not None:
                state["warnings"].append(f"Raster input supports white_balance.mode 'none' or 'relative' (ignored '{wb_mode}').")
        if state["wb_mode"] == "relative":
            state["temperature_kelvin"] = _clamp(wb_temp if wb_temp is not None else 6500.0, 2000.0, 50000.0)
            state["tint"] = _clamp(wb_tint if wb_tint is not None else 0.0, -150.0, 150.0)
    else:
        if wb_mode is not None:
            if wb_mode not in ("camera", "auto", "temperature"):
                raise AgentError("invalid_spec", f"Invalid RAW white_balance mode '{wb_mode}'")
            state["wb_mode"] = wb_mode
        elif wb_temp is not None or wb_tint is not None:
            state["wb_mode"] = "temperature"
        if state["wb_mode"] == "temperature":
            state["temperature_kelvin"] = _clamp(wb_temp if wb_temp is not None else 6500.0, 2000.0, 50000.0)
            state["tint"] = _clamp(wb_tint if wb_tint is not None else 0.0, -150.0, 150.0)


def _apply_v25_color_and_fx(state: dict[str, Any], spec: dict[str, Any]) -> None:
    color, effects, detail = (spec.get(k) or {} for k in ("color", "effects", "detail"))
    for key, fn, arg in [
        ("hsl", lambda r: _parse_hsl(r, state["hsl"]), _pick(spec.get("hsl"), color.get("hsl"))),
        ("color_grading", lambda r: _parse_grading(r, state["color_grading"]), _pick(spec.get("color_grading"), color.get("color_grading"))),
        ("calibration", lambda r: _parse_calibration(r, state["calibration"]), _pick(spec.get("calibration"), color.get("calibration"))),
        ("point_color", _parse_point_color, _pick(spec.get("point_color"), color.get("point_color"))),
        ("selective_color", lambda r: _parse_selective_color(r, state["selective_color"]), _pick(spec.get("selective_color"), color.get("selective_color"))),
        ("bw", _parse_bw, _pick(spec.get("bw"), color.get("bw"))),
    ]:
        if arg is not None:
            state[key] = fn(arg)
    raw_sv2 = _pick(spec.get("sharpen_v2"), detail.get("sharpen_v2"))
    if isinstance(raw_sv2, dict):
        if raw_sv2.get("luminance_v2") is not None:
            state["sharpen_v2"]["luminance_v2"] = bool(raw_sv2["luminance_v2"])
        for k, lo, hi in [("radius", 0.5, 3.0), ("detail", 0.0, 100.0), ("masking", 0.0, 100.0)]:
            if raw_sv2.get(k) is not None:
                state["sharpen_v2"][k] = round(_clamp(raw_sv2[k], lo, hi), 4)
    raw_masks = _pick(spec.get("local_masks"), spec.get("masks"))
    if isinstance(raw_masks, dict) and isinstance(raw_masks.get("layers"), list):
        state["local_masks"] = {"layers": list(raw_masks["layers"][:16])}
    elif isinstance(raw_masks, list):
        state["local_masks"] = {"layers": list(raw_masks[:16])}
    raw_vig = _pick(spec.get("vignette"), effects.get("vignette"))
    if isinstance(raw_vig, dict):
        for k, lo, hi in [("amount", -100.0, 100.0), ("midpoint", 0.0, 100.0), ("roundness", -100.0, 100.0), ("feather", 0.0, 100.0), ("highlights", 0.0, 100.0)]:
            if raw_vig.get(k) is not None:
                state["vignette"][k] = _clamp(raw_vig[k], lo, hi)
    raw_grain = _pick(spec.get("grain"), effects.get("grain"))
    if isinstance(raw_grain, dict):
        for k in ("amount", "size", "roughness"):
            if raw_grain.get(k) is not None:
                state["grain"][k] = _clamp(raw_grain[k], 0.0, 100.0)
        if raw_grain.get("tone_curve") in ("legacy", "negative_asymmetric"):
            state["grain"]["tone_curve"] = str(raw_grain["tone_curve"])
        if raw_grain.get("format_preset") in ("custom", "135", "120"):
            state["grain"]["format_preset"] = str(raw_grain["format_preset"])
    raw_hal = _pick(spec.get("halation"), effects.get("halation"))
    if isinstance(raw_hal, dict):
        for k, lo, hi in [("amount", 0.0, 100.0), ("threshold", 0.0, 100.0), ("radius", 0.0, 100.0), ("hue", -100.0, 100.0)]:
            if raw_hal.get(k) is not None:
                state["halation"][k] = round(_clamp(raw_hal[k], lo, hi), 4)
    raw_bloom = _pick(spec.get("bloom"), effects.get("bloom"))
    if isinstance(raw_bloom, dict):
        for k in ("amount", "threshold", "radius"):
            if raw_bloom.get(k) is not None:
                state["bloom"][k] = round(_clamp(raw_bloom[k], 0.0, 100.0), 4)
    if "optical_diffusion" in spec:
        state["optical_diffusion"] = dict(spec["optical_diffusion"]) if isinstance(spec["optical_diffusion"], dict) else None
        state["optical_diffusion_raw"] = state["optical_diffusion"]
    if "film_emulsion" in spec:
        state["film_emulsion"] = dict(spec["film_emulsion"]) if isinstance(spec["film_emulsion"], dict) else None
        state["film_emulsion_raw"] = state["film_emulsion"]


def _apply_denoise_lens_geom(state: dict[str, Any], spec: dict[str, Any], input_type: str, is_x3f: bool) -> None:
    detail = spec.get("detail") or {}
    raw_dn = _pick(spec.get("denoise"), detail.get("denoise"))
    if isinstance(raw_dn, dict):
        if raw_dn.get("raw_level") is not None:
            lvl = int(raw_dn["raw_level"])
            if lvl not in (0, 1, 2):
                raise AgentError("invalid_spec", "denoise.raw_level must be 0, 1, or 2")
            state["denoise"]["raw_level"] = 0 if (input_type == "raster" or (is_x3f and state["x3f_mode"] == "normal-v1")) else lvl
        if raw_dn.get("chroma_mode") is not None:
            cm = int(raw_dn["chroma_mode"])
            if cm not in (0, 1, 2):
                raise AgentError("invalid_spec", "denoise.chroma_mode must be 0, 1, or 2")
            state["denoise"]["chroma_mode"] = cm
        wv = raw_dn.get("wavelet")
        if isinstance(wv, dict):
            state["stated"].add("wavelet")
            state["denoise"]["wavelet"] = dict(_WAVELET_OFF)
            if "enabled" in wv:
                state["denoise"]["wavelet"]["enabled"] = bool(wv["enabled"])
            for k in ("luma", "chroma", "coarse"):
                if wv.get(k) is not None:
                    state["denoise"]["wavelet"][k] = _clamp(wv[k], 0.0, 100.0)
            if wv.get("preset") in ("detail", "clean", "custom"):
                state["denoise"]["wavelet"]["preset"] = str(wv["preset"])
    raw_lens = spec.get("lens_correction")
    if isinstance(raw_lens, dict):
        if input_type == "raster" or (is_x3f and state["x3f_mode"] == "normal-v1"):
            if any(raw_lens.get(k) for k in ("distortion", "tca", "vignetting")):
                state["warnings"].append("Lens correction disabled for raster or normal-v1 X3F input.")
        else:
            for bk in ("distortion", "tca", "vignetting", "auto_crop"):
                if raw_lens.get(bk) is not None:
                    state["lens_correction"][bk] = bool(raw_lens[bk])
            if "profile_id" in raw_lens:
                state["lens_correction"]["profile_id"] = raw_lens["profile_id"]
        for dk, lo, hi in [("defringe_purple_amount", 0.0, 20.0), ("defringe_purple_hue", 0.0, 100.0), ("defringe_green_amount", 0.0, 20.0), ("defringe_green_hue", 0.0, 100.0)]:
            if raw_lens.get(dk) is not None:
                state["lens_correction"][dk] = round(_clamp(raw_lens[dk], lo, hi), 4)
    raw_geom = spec.get("geometry")
    if isinstance(raw_geom, dict):
        g = state["geometry"]
        if raw_geom.get("quarter_turns") is not None:
            g["quarter_turns"] = int(raw_geom["quarter_turns"]) % 4
        for bk in ("flip_horizontal", "flip_vertical"):
            if raw_geom.get(bk) is not None:
                g[bk] = bool(raw_geom[bk])
        if raw_geom.get("straighten_degrees") is not None:
            g["straighten_degrees"] = _clamp(raw_geom["straighten_degrees"], -45.0, 45.0)
        if isinstance(raw_geom.get("perspective"), dict):
            for pk in ("horizontal", "vertical"):
                if raw_geom["perspective"].get(pk) is not None:
                    g["perspective"][pk] = _clamp(raw_geom["perspective"][pk], -1.0, 1.0)
        if isinstance(raw_geom.get("crop"), dict):
            c = raw_geom["crop"]
            cx, cy = _clamp(c.get("x", 0.0), 0.0, 0.999999), _clamp(c.get("y", 0.0), 0.0, 0.999999)
            g["crop"] = {"x": cx, "y": cy, "width": _clamp(c.get("width", 1.0 - cx), 1e-6, 1.0 - cx), "height": _clamp(c.get("height", 1.0 - cy), 1e-6, 1.0 - cy)}


def normalize_spec(spec: dict[str, Any], input_path: str | None, look_dirs: list[Path], catalog: dict[str, Any]) -> dict[str, Any]:
    spec_input = spec.get("input") or {}
    eff_input_path = input_path or (spec_input.get("path") if isinstance(spec_input, dict) else spec.get("input_path"))
    input_type, is_x3f = _detect_input_kind(eff_input_path, spec_input.get("type") if isinstance(spec_input, dict) else None)
    x3f_mode = str(spec.get("x3f_mode") or (spec_input.get("x3f_mode") if isinstance(spec_input, dict) else None) or "normal-v1")
    state = _initial_state(eff_input_path, input_type, is_x3f, x3f_mode, _stated_processing_version(spec))

    if "from_original" in spec:
        state["from_original"] = bool(spec["from_original"])
    if "strength_pct" in spec:
        state["strength_pct"] = _clamp(spec["strength_pct"], 0.0, 200.0)
    elif "strength" in spec:
        st_val = float(spec["strength"])
        state["strength_pct"] = _clamp(st_val * 100.0 if st_val <= 2.0 else st_val, 0.0, 200.0)
    if spec.get("master_recipe"):
        _apply_master_recipe(state, spec["master_recipe"], state["strength_pct"] / 100.0, catalog)
    if "look" in spec:
        state["look_ref"] = spec["look"]
    if state["look_ref"]:
        state["look_path"], state["film_id"], state["look_kind"] = resolve_look(state["look_ref"], look_dirs, catalog)

    _apply_tone_and_wb(state, spec, input_type)
    _apply_v25_color_and_fx(state, spec)
    _apply_denoise_lens_geom(state, spec, input_type, is_x3f)
    return state


def norm_from_edit_recipe(recipe: dict[str, Any], input_path: str | None, look_dirs: list[Path], catalog: dict[str, Any]) -> dict[str, Any]:
    sv = int(recipe.get("schema_version", 5))
    if sv in (6, 8, 9, 10, 11, 12, 13, 14, 15):
        raise AgentError("unsupported_hdr_sync", "HDR schema recipes (v6/v8..v15) should be passed directly via --recipe to render/export.")
    edits, rec_in = recipe.get("edits") or {}, recipe.get("input") or {}
    eff_input = input_path or rec_in.get("path")
    exp, look, tone, col, fx, det = (edits.get(k) or {} for k in ("exposure", "look", "tone", "color", "effects", "detail"))
    spec: dict[str, Any] = {
        "input": {"path": eff_input, "type": rec_in.get("type")},
        "exposure_mode": exp.get("mode", "preview"),
        "exposure_ev": exp.get("ev", 0.0),
        "white_balance": edits.get("white_balance") or {},
        "strength_pct": float(look.get("strength", 1.0)) * 100.0,
    }
    if isinstance(recipe.get("processing"), dict):
        spec["processing"] = recipe["processing"]
    if "x3f_mode" in recipe:
        spec["x3f_mode"] = recipe["x3f_mode"]
    if look.get("path"):
        spec["look"] = str(look["path"])
    for key, src, mult, offset in [("contrast", tone, 100.0, -1.0), ("saturation", tone, 100.0, -1.0), ("highlights", tone, -100.0, 0.0), ("shadows", tone, 100.0, 0.0), ("s_curve", tone, 100.0, 0.0), ("black_point", tone, 100.0, 0.0), ("white_point", tone, 100.0, 0.0)]:
        if key in src:
            spec[key] = (float(src[key]) + offset) * mult
    if "curve" in tone:
        spec["curve"] = tone["curve"]
    for key, src in [("vibrance", col), ("clarity", fx), ("dehaze", fx), ("texture", fx), ("sharpening", det)]:
        if key in src:
            spec[key] = float(src[key]) * 100.0
    for ck in ("calibration", "point_color", "selective_color", "bw"):
        if ck in col:
            spec[ck] = col[ck]
    for ek in ("hsl", "color_grading", "lens_correction", "geometry", "local_masks", "optical_diffusion", "film_emulsion"):
        if ek in edits:
            spec[ek] = edits[ek]
    # A recipe without wavelet settings renders without them, so the new-photo default must not slip in.
    spec["denoise"] = {**(edits.get("denoise") or {})}
    spec["denoise"].setdefault("wavelet", {"enabled": False})
    spec["vignette"] = {k: fx.get(f"vignette_{k}", d) for k, d in [("amount", 0.0), ("midpoint", 50.0), ("roundness", 0.0), ("feather", 50.0), ("highlights", 0.0)]}
    spec["grain"] = {"amount": fx.get("grain_amount", 0.0), "size": fx.get("grain_size", 25.0), "roughness": fx.get("grain_roughness", 50.0), "tone_curve": fx.get("grain_tone_curve", "legacy"), "format_preset": fx.get("grain_format_preset", "custom")}
    if isinstance(fx.get("halation"), dict):
        spec["halation"] = fx["halation"]
    if isinstance(fx.get("bloom"), dict):
        spec["bloom"] = fx["bloom"]
    if any(k in det for k in ("luminance_v2", "sharpening_radius", "sharpening_detail", "sharpening_masking")):
        spec["sharpen_v2"] = {"luminance_v2": det.get("luminance_v2", False), "radius": det.get("sharpening_radius", 1.0), "detail": det.get("sharpening_detail", 25.0), "masking": det.get("sharpening_masking", 0.0)}
    norm = normalize_spec(spec, eff_input, look_dirs, catalog)
    norm["brightness"] = float(exp.get("brightness", 1.0))
    return norm
