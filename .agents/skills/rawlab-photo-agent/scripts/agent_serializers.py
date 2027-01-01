"""Serializers from canonical UI Norm to Edit JSON v25/v5/v7, sync_photo_edit, presets, and macOS PhotoEditState."""

from __future__ import annotations

import os
import tempfile
from pathlib import Path
from typing import Any

from agent_discovery import HSL_CHANNELS, AgentError
from agent_spec_norm import (
    _has_channel_curves,
    _has_v25_features,
    _is_bw_active,
    _is_curve_shape_default,
    _is_parametric_default,
    _is_selective_color_active,
)


def _build_tone_and_fx_edits(norm: dict[str, Any], use_v25: bool) -> tuple[dict[str, Any], dict[str, Any], dict[str, Any]]:
    curve = norm["curve"]
    curve_out: dict[str, Any] = {"mode": curve["master"]["mode"], "points": curve["master"]["points"]}
    if _has_channel_curves(curve):
        curve_out["channels"] = {c: curve["channels"][c] for c in ("red", "green", "blue") if not _is_curve_shape_default(curve["channels"][c])}
    if use_v25:
        if curve.get("apply_to_luminosity"):
            curve_out["apply_to_luminosity"] = True
        if not _is_parametric_default(curve.get("parametric")):
            curve_out["parametric"] = curve["parametric"]
    tone_out: dict[str, Any] = {
        "contrast": round(1.0 + norm["contrast"] / 100.0, 6),
        "saturation": round(1.0 + norm["saturation"] / 100.0, 6),
        "highlights": round(-norm["highlights"] / 100.0, 6),
        "shadows": round(norm["shadows"] / 100.0, 6),
        "s_curve": 0.0 if curve["master"]["mode"] == "custom" else round(norm["s_curve"] / 100.0, 6),
        "curve": curve_out,
    }
    if norm["black_point"] != 0.0:
        tone_out["black_point"] = round(norm["black_point"] / 100.0, 6)
    if norm["white_point"] != 0.0:
        tone_out["white_point"] = round(norm["white_point"] / 100.0, 6)

    vig, grn = norm["vignette"], norm["grain"]
    fx_out: dict[str, Any] = {
        "vignette_amount": round(vig["amount"], 2), "vignette_midpoint": round(vig["midpoint"], 2),
        "vignette_roundness": round(vig["roundness"], 2), "vignette_feather": round(vig["feather"], 2),
        "vignette_highlights": round(vig["highlights"], 2), "grain_amount": round(grn["amount"], 2),
        "grain_size": round(grn["size"], 2), "grain_roughness": round(grn["roughness"], 2),
    }
    if norm["clarity"] != 0.0:
        fx_out["clarity"] = round(norm["clarity"] / 100.0, 6)
    if norm["dehaze"] != 0.0:
        fx_out["dehaze"] = round(norm["dehaze"] / 100.0, 6)
    if use_v25:
        if norm["texture"] != 0.0:
            fx_out["texture"] = round(norm["texture"] / 100.0, 6)
        if grn["tone_curve"] != "legacy":
            fx_out["grain_tone_curve"] = grn["tone_curve"]
        if grn["format_preset"] != "custom":
            fx_out["grain_format_preset"] = grn["format_preset"]
        if norm["halation"]["amount"] != 0.0:
            fx_out["halation"] = norm["halation"]
        if norm["bloom"]["amount"] != 0.0:
            fx_out["bloom"] = norm["bloom"]

    detail_out: dict[str, Any] = {"sharpening": round(norm["sharpening"] / 100.0, 6)}
    if use_v25:
        sv2 = norm["sharpen_v2"]
        if sv2["luminance_v2"] or sv2["radius"] != 1.0 or sv2["detail"] != 25.0 or sv2["masking"] != 0.0:
            detail_out.update({"luminance_v2": bool(sv2["luminance_v2"]), "sharpening_radius": sv2["radius"], "sharpening_detail": sv2["detail"], "sharpening_masking": sv2["masking"]})
    return tone_out, fx_out, detail_out


def _build_color_and_grading_edits(norm: dict[str, Any], use_v25: bool) -> dict[str, Any]:
    extra: dict[str, Any] = {}
    color_out: dict[str, Any] = {}
    if norm["vibrance"] != 0.0:
        color_out["vibrance"] = round(norm["vibrance"] / 100.0, 6)
    if use_v25:
        if any(v != 0.0 for v in norm["calibration"].values()):
            color_out["calibration"] = norm["calibration"]
        if norm["point_color"]["swatches"]:
            color_out["point_color"] = norm["point_color"]
        if _is_selective_color_active(norm["selective_color"]):
            color_out["selective_color"] = norm["selective_color"]
        if _is_bw_active(norm["bw"]):
            color_out["bw"] = norm["bw"]
    if color_out:
        extra["color"] = color_out
    cg = norm["color_grading"]
    has_cg = any(cg[z]["hue"] != 0.0 or cg[z]["saturation"] != 0.0 or (use_v25 and cg[z].get("luminance", 0.0) != 0.0) for z in ("shadows", "midtones", "highlights", "global")) or (use_v25 and (cg["blending"] != 50.0 or cg["balance"] != 0.0))
    if has_cg:
        if use_v25:
            cg_out: dict[str, Any] = {z: {"hue": cg[z]["hue"], "saturation": cg[z]["saturation"], "luminance": cg[z]["luminance"]} for z in ("shadows", "midtones", "highlights")}
            if cg["global"]["saturation"] != 0.0 or cg["global"]["luminance"] != 0.0:
                cg_out["global"] = cg["global"]
            if cg["blending"] != 50.0:
                cg_out["blending"] = cg["blending"]
            if cg["balance"] != 0.0:
                cg_out["balance"] = cg["balance"]
            extra["color_grading"] = cg_out
        else:
            extra["color_grading"] = {z: {"hue": cg[z]["hue"], "saturation": cg[z]["saturation"]} for z in ("shadows", "midtones", "highlights")}
    if use_v25 and norm["local_masks"]["layers"]:
        extra["local_masks"] = norm["local_masks"]
    return extra


def recipe_schema_version(norm: dict[str, Any], allow_v25: bool = True) -> int:
    if norm["exposure_mode"] == "preview_display":
        return 29
    if allow_v25 and _has_v25_features(norm):
        return 25
    return 7 if norm["is_x3f"] else 5


def to_edit_json(
    norm: dict[str, Any],
    output_path: str,
    fmt: str = "jpeg",
    jpeg_quality: int = 95,
    long_edge: int | None = None,
    schema_version: int | None = None,
) -> dict[str, Any]:
    if not norm["input_path"]:
        raise AgentError("missing_input", "Input photo path is required (--input or spec.input.path).")
    has_v25 = _has_v25_features(norm)
    eff_schema = recipe_schema_version(norm) if schema_version is None else int(schema_version)
    use_v25 = eff_schema >= 25
    if has_v25 and not use_v25:
        norm.setdefault("warnings", []).append(f"Target CLI schema v{eff_schema} does not support v25 fields; downgraded safely.")

    ov = norm.get("recipe_overlay")
    ov_scale = round(norm["strength_pct"] / 100.0, 6)
    eff_exp = norm["exposure_ev"]
    eff_hl_canon = -norm["highlights"] / 100.0
    eff_sh_canon = norm["shadows"] / 100.0
    if isinstance(ov, dict):
        eff_exp = max(-20.0, min(20.0, eff_exp + float(ov.get("exposure", 0.0)) * ov_scale))
        eff_hl_canon = max(-1.0, min(1.0, eff_hl_canon + float(ov.get("highlights", 0.0)) * ov_scale))
        eff_sh_canon = max(-1.0, min(1.0, eff_sh_canon + float(ov.get("shadows", 0.0)) * ov_scale))

    tone_out, fx_out, detail_out = _build_tone_and_fx_edits(norm, use_v25)
    tone_out["highlights"] = round(eff_hl_canon, 6)
    tone_out["shadows"] = round(eff_sh_canon, 6)
    if norm["input_type"] == "raster":
        bt = norm["temperature_kelvin"] if norm["wb_mode"] == "relative" else 6500.0
        bn = norm["tint"] if norm["wb_mode"] == "relative" else 0.0
        if isinstance(ov, dict):
            bn = max(-150.0, min(150.0, bn + float(ov.get("tint", 0.0)) * ov_scale))
        if abs(bt - 6500.0) > 1e-6 or abs(bn) > 1e-6:
            wb_out = {"mode": "relative", "relative_temperature": round(bt, 2), "relative_tint": round(bn, 2)}
        else:
            wb_out = {"mode": "none"}
    else:
        wb_out = {"mode": norm["wb_mode"]}
        if norm["wb_mode"] == "temperature":
            eff_tint = norm["tint"]
            if isinstance(ov, dict):
                eff_tint = max(-150.0, min(150.0, eff_tint + float(ov.get("tint", 0.0)) * ov_scale))
            wb_out.update({"temperature_kelvin": round(norm["temperature_kelvin"], 2), "tint": round(eff_tint, 2)})
    wv = norm["denoise"]["wavelet"]
    lc, geom = norm["lens_correction"], norm["geometry"]
    lens_out: dict[str, Any] = {"distortion": bool(lc["distortion"]), "tca": bool(lc["tca"]), "auto_crop": bool(lc["auto_crop"]), "profile_id": lc["profile_id"]}
    if lc.get("vignetting"):
        lens_out["vignetting"] = True
    if use_v25:
        if lc["defringe_purple_amount"] != 0.0:
            lens_out.update({"defringe_purple_amount": lc["defringe_purple_amount"], "defringe_purple_hue": lc["defringe_purple_hue"]})
        if lc["defringe_green_amount"] != 0.0:
            lens_out.update({"defringe_green_amount": lc["defringe_green_amount"], "defringe_green_hue": lc["defringe_green_hue"]})
    edits_out: dict[str, Any] = {
        "exposure": {"mode": norm["exposure_mode"], "ev": round(eff_exp, 6), "brightness": float(norm["brightness"])},
        "white_balance": wb_out,
        "look": {"path": norm["look_path"], "strength": round(norm["strength_pct"] / 100.0, 6)},
        "tone": tone_out, "detail": detail_out, "hsl": norm["hsl"], "effects": fx_out,
        "denoise": {"raw_level": int(norm["denoise"]["raw_level"]), "chroma_mode": int(norm["denoise"]["chroma_mode"]), "wavelet": {"enabled": bool(wv["enabled"]), "luma": round(wv["luma"], 2), "chroma": round(wv["chroma"], 2), "coarse": round(wv["coarse"], 2)}},
        "lens_correction": lens_out,
        "geometry": {
            "crop": {k: round(geom["crop"][k], 6) for k in ("x", "y", "width", "height")},
            "quarter_turns": int(geom["quarter_turns"]), "flip_horizontal": bool(geom["flip_horizontal"]), "flip_vertical": bool(geom["flip_vertical"]),
            "straighten_degrees": round(geom["straighten_degrees"], 4),
            "perspective": {k: round(geom["perspective"][k], 6) for k in ("horizontal", "vertical")},
        },
    }
    edits_out.update(_build_color_and_grading_edits(norm, use_v25))
    if eff_schema >= 21:
        if isinstance(norm.get("optical_diffusion"), dict) and norm["optical_diffusion"].get("enabled"):
            edits_out["optical_diffusion"] = norm["optical_diffusion"]
        if isinstance(norm.get("film_emulsion"), dict) and norm["film_emulsion"].get("enabled"):
            edits_out["film_emulsion"] = norm["film_emulsion"]
    size_obj: dict[str, Any] = {"mode": "limit_long_edge", "long_edge": int(long_edge)} if long_edge is not None else {"mode": "native"}
    doc: dict[str, Any] = {
        "schema_version": eff_schema,
        "processing": {"family": "rawlab", "version": int(norm["processing_version"]), "quality": "standard"},
        "input": {"path": os.path.abspath(norm["input_path"]), "type": norm["input_type"]},
        "edits": edits_out,
        "output": {"path": os.path.abspath(output_path), "format": fmt, "size": size_obj},
    }
    if fmt == "jpeg":
        doc["output"]["jpeg_quality"] = int(max(1, min(100, jpeg_quality)))
    if norm["is_x3f"]:
        doc["x3f_mode"] = norm["x3f_mode"]
    return doc


def _build_transfer_curve(curve: dict[str, Any], *, include_v2: bool = True) -> dict[str, Any]:
    out: dict[str, Any] = {"mode": curve["master"]["mode"], "points": curve["master"]["points"]}
    if _has_channel_curves(curve):
        out["channels"] = {c: curve["channels"][c] for c in ("red", "green", "blue")}
    if include_v2:
        if curve.get("apply_to_luminosity"):
            out["apply_to_luminosity"] = True
        if not _is_parametric_default(curve.get("parametric")):
            out["parametric"] = curve["parametric"]
    return out


def _attach_sync_v25_blocks(adj: dict[str, Any], norm: dict[str, Any]) -> None:
    sv2, curve, cg = norm["sharpen_v2"], norm["curve"], norm["color_grading"]
    if sv2["luminance_v2"] or sv2["radius"] != 1.0 or sv2["detail"] != 25.0 or sv2["masking"] != 0.0:
        adj["sharpen_v2"] = sv2
    if not _is_curve_shape_default(curve["master"]) or _has_channel_curves(curve) or curve.get("apply_to_luminosity") or not _is_parametric_default(curve.get("parametric")):
        adj["tone_curve"] = _build_transfer_curve(curve)
    if any(cg[z]["hue"] != 0.0 or cg[z]["saturation"] != 0.0 or cg[z]["luminance"] != 0.0 for z in ("shadows", "midtones", "highlights", "global")) or cg["blending"] != 50.0 or cg["balance"] != 0.0:
        adj["color_grading"] = cg
    if any(v != 0.0 for v in norm["calibration"].values()):
        adj["calibration"] = norm["calibration"]
    if norm["point_color"]["swatches"]:
        adj["point_color"] = norm["point_color"]
    if _is_selective_color_active(norm["selective_color"]):
        adj["selective_color"] = norm["selective_color"]
    if _is_bw_active(norm["bw"]):
        adj["bw"] = norm["bw"]
    vig, grn = norm["vignette"], norm["grain"]
    if vig["amount"] != 0.0 or vig["midpoint"] != 50.0 or vig["roundness"] != 0.0 or vig["feather"] != 50.0 or vig["highlights"] != 0.0 or grn["amount"] != 0.0 or grn["size"] != 25.0 or grn["roughness"] != 50.0 or grn["tone_curve"] != "legacy" or grn["format_preset"] != "custom":
        adj["photo_effects"] = {
            "vignette_amount": round(vig["amount"], 2), "vignette_midpoint": round(vig["midpoint"], 2),
            "vignette_roundness": round(vig["roundness"], 2), "vignette_feather": round(vig["feather"], 2),
            "vignette_highlights": round(vig["highlights"], 2), "grain_amount": round(grn["amount"], 2),
            "grain_size": round(grn["size"], 2), "grain_roughness": round(grn["roughness"], 2),
            "grain_tone_curve": grn["tone_curve"], "grain_format_preset": grn["format_preset"],
        }
    hal, blm = norm["halation"], norm["bloom"]
    if hal["amount"] != 0.0 or blm["amount"] != 0.0:
        adj["film_optics"] = {
            "halation_amount": hal["amount"], "halation_threshold": hal["threshold"], "halation_radius": hal["radius"], "halation_hue": hal["hue"],
            "bloom_amount": blm["amount"], "bloom_threshold": blm["threshold"], "bloom_radius": blm["radius"],
        }
    lc, geom = norm["lens_correction"], norm["geometry"]
    if lc["distortion"] or lc["tca"] or lc["vignetting"] or not lc["auto_crop"] or lc["profile_id"] or lc["defringe_purple_amount"] != 0.0 or lc["defringe_green_amount"] != 0.0:
        adj["lens_correction"] = {
            "distortion": bool(lc["distortion"]), "tca": bool(lc["tca"]), "vignetting": bool(lc["vignetting"]),
            "auto_crop": bool(lc["auto_crop"]), "profile_id": lc["profile_id"],
            "defringe_purple_amount": lc["defringe_purple_amount"], "defringe_purple_hue": lc["defringe_purple_hue"],
            "defringe_green_amount": lc["defringe_green_amount"], "defringe_green_hue": lc["defringe_green_hue"],
        }
    if geom["quarter_turns"] != 0 or geom["flip_horizontal"] or geom["flip_vertical"] or geom["straighten_degrees"] != 0.0 or geom["perspective"]["horizontal"] != 0.0 or geom["perspective"]["vertical"] != 0.0 or geom["crop"] != {"x": 0.0, "y": 0.0, "width": 1.0, "height": 1.0}:
        adj["geometry"] = {
            "crop_x": round(geom["crop"]["x"], 6), "crop_y": round(geom["crop"]["y"], 6), "crop_width": round(geom["crop"]["width"], 6), "crop_height": round(geom["crop"]["height"], 6),
            "quarter_turns": int(geom["quarter_turns"]), "flip_horizontal": bool(geom["flip_horizontal"]), "flip_vertical": bool(geom["flip_vertical"]),
            "straighten_degrees": round(geom["straighten_degrees"], 4), "perspective_horizontal": round(geom["perspective"]["horizontal"], 6), "perspective_vertical": round(geom["perspective"]["vertical"], 6),
        }
    if norm["local_masks"]["layers"]:
        adj["local_masks"] = norm["local_masks"]


def _recipe_sync_view(norm: dict[str, Any]) -> dict[str, Any]:
    unscaled = norm.get("recipe_unscaled")
    if not isinstance(unscaled, dict):
        return norm
    merged = dict(norm)
    merged.update(unscaled)
    return merged


def to_sync_adjustments(norm: dict[str, Any]) -> dict[str, Any]:
    """Build exact gui_store_validation.cpp adjustments object for --sync-photo-edit.

    Unwritten start values (version, exposure baseline, wavelet) are left out: sony2fuji keeps those of a
    saved photo and gives an unsaved one the new-photo start.
    """
    src = _recipe_sync_view(norm)
    stated = norm["stated"]
    base_stated = norm.get("base_stated", set())
    is_raw = norm["input_type"] == "raw"
    has_recipe = bool(norm.get("master_recipe_id"))
    adj: dict[str, Any] = {
        "contrast": round(src["contrast"], 4), "s_curve": 0.0 if src["curve"]["master"]["mode"] == "custom" else round(src["s_curve"], 4),
        "saturation": round(src["saturation"], 4), "vibrance": round(src["vibrance"], 4), "black_point": round(src["black_point"], 4),
        "white_point": round(src["white_point"], 4), "clarity": round(src["clarity"], 4), "dehaze": round(src["dehaze"], 4),
        "texture": round(src["texture"], 4), "sharpening": round(src["sharpening"], 4), "strength": round(norm["strength_pct"] / 100.0, 6), "hsl": src["hsl"],
    }
    if not has_recipe or "exposure" in base_stated:
        adj["exposure"] = round(norm["exposure_ev"], 6)
    if not has_recipe or "highlights" in base_stated:
        adj["highlights"] = round(norm["highlights"], 4)
    if not has_recipe or "shadows" in base_stated:
        adj["shadows"] = round(norm["shadows"], 4)
    if has_recipe:
        adj["master_recipe_settings_version"] = int(norm.get("master_recipe_settings_version") or 6)
        if isinstance(norm.get("recipe_overlay"), dict):
            adj["recipe_overlay"] = norm["recipe_overlay"]
        od_val = norm.get("optical_diffusion_raw")
        fe_val = norm.get("film_emulsion_raw")
        adj["optical_diffusion"] = od_val if (isinstance(od_val, dict) and od_val.get("enabled")) else None
        adj["film_emulsion"] = fe_val if (isinstance(fe_val, dict) and fe_val.get("enabled")) else None
    else:
        if isinstance(norm.get("optical_diffusion"), dict) and norm["optical_diffusion"].get("enabled"):
            adj["optical_diffusion"] = norm["optical_diffusion"]
        if isinstance(norm.get("film_emulsion"), dict) and norm["film_emulsion"].get("enabled"):
            adj["film_emulsion"] = norm["film_emulsion"]
    if "processing_version" in stated:
        adj["processing_version"] = int(norm["processing_version"])
    if not is_raw or "exposure_mode" in stated:
        adj["exposure_mode"] = norm["exposure_mode"] if is_raw else "sensor"
    if norm["is_x3f"]:
        adj["x3f_mode"] = norm["x3f_mode"]
    if not has_recipe or "white_balance" in base_stated:
        if not is_raw:
            if norm["wb_mode"] == "relative":
                adj.update({"white_balance_mode": "relative", "temperature": round(norm["temperature_kelvin"], 2), "tint": round(norm["tint"], 2)})
            else:
                adj["white_balance_mode"] = "none"
        elif norm["wb_mode"] == "temperature":
            adj.update({"white_balance_mode": "temperature", "temperature": round(norm["temperature_kelvin"], 2), "tint": round(norm["tint"], 2)})
        else:
            adj["white_balance_mode"] = "camera"
    if is_raw and not (norm["is_x3f"] and norm["x3f_mode"] == "normal-v1"):
        adj["raw_noise_reduction"] = int(norm["denoise"]["raw_level"])
    if norm["denoise"]["chroma_mode"]:
        adj["chroma_noise_reduction"] = int(norm["denoise"]["chroma_mode"])
    wv = norm["denoise"]["wavelet"]
    if "wavelet" in stated:
        adj["wavelet"] = {"enabled": bool(wv["enabled"]), "luma": round(wv["luma"], 2), "chroma": round(wv["chroma"], 2), "coarse": round(wv["coarse"], 2), "preset": wv["preset"]}
    _attach_sync_v25_blocks(adj, src)
    return adj


def to_preset_values(norm: dict[str, Any], include_geometry: bool = False) -> tuple[dict[str, Any], list[str]]:
    src = _recipe_sync_view(norm)
    notes: list[str] = []
    is_raw = norm["input_type"] == "raw"
    if norm.get("master_recipe_id"):
        look_ref = {"kind": "recipe", "id": norm["master_recipe_id"]}
    elif not norm["film_id"]:
        look_ref = {"kind": "neutral", "id": None}
    elif norm["film_id"].startswith("builtin:"):
        look_ref = {"kind": "builtin", "id": norm["film_id"].split(":", 1)[1]}
    elif norm["film_id"].startswith("recipe-lut:"):
        look_ref = {"kind": "recipe_lut", "id": norm["film_id"].split(":", 1)[1]}
    else:
        look_ref = {"kind": "neutral", "id": None}
        notes.append(f"Unmanaged custom LUT '{norm['film_id']}' saved as neutral.")

    values: dict[str, Any] = {
        "looks.reference": look_ref, "looks.strength": round(norm["strength_pct"] / 100.0, 6),
        "light.exposure": round(norm["exposure_ev"], 6), "light.exposure_mode": norm["exposure_mode"] if is_raw else "sensor",
        "light.contrast": round(1.0 + src["contrast"] / 100.0, 6), "light.highlights": round(-norm["highlights"] / 100.0, 6),
        "light.shadows": round(norm["shadows"] / 100.0, 6), "light.s_curve": 0.0 if src["curve"]["master"]["mode"] == "custom" else round(src["s_curve"] / 100.0, 6),
        "light.curve": _build_transfer_curve(src["curve"], include_v2=False), "tone.black_point": round(src["black_point"], 4), "tone.white_point": round(src["white_point"], 4),
        "color.vibrance": round(src["vibrance"], 4), "color.saturation": round(1.0 + src["saturation"] / 100.0, 6),
        "color.grading.shadows": src["color_grading"]["shadows"], "color.grading.midtones": src["color_grading"]["midtones"], "color.grading.highlights": src["color_grading"]["highlights"],
        "effects.clarity": round(src["clarity"], 4), "effects.dehaze": round(src["dehaze"], 4), "effects.texture": round(src["texture"], 4),
        "effects.vignette.amount": round(src["vignette"]["amount"], 2), "effects.vignette.midpoint": round(src["vignette"]["midpoint"], 2),
        "effects.vignette.roundness": round(src["vignette"]["roundness"], 2), "effects.vignette.feather": round(src["vignette"]["feather"], 2),
        "effects.vignette.highlights": round(src["vignette"]["highlights"], 2), "effects.grain.amount": round(src["grain"]["amount"], 2),
        "effects.grain.size": round(src["grain"]["size"], 2), "effects.grain.roughness": round(src["grain"]["roughness"], 2),
        "detail.sharpening": round(src["sharpening"] / 100.0, 6), "detail.denoise.raw_level": int(norm["denoise"]["raw_level"]) if is_raw else 0,
        "detail.denoise.post_rgb": 0.0, "detail.denoise.chroma_mode": int(norm["denoise"]["chroma_mode"]),
        "detail.denoise.wavelet": {"enabled": bool(norm["denoise"]["wavelet"]["enabled"]), "luma": round(norm["denoise"]["wavelet"]["luma"], 2), "chroma": round(norm["denoise"]["wavelet"]["chroma"], 2), "coarse": round(norm["denoise"]["wavelet"]["coarse"], 2), "preset": norm["denoise"]["wavelet"]["preset"]},
    }
    if not is_raw:
        if norm["wb_mode"] == "relative":
            values.update({"color.white_balance.mode": "relative", "color.white_balance.temperature_kelvin": round(norm["temperature_kelvin"], 2), "color.white_balance.tint": round(norm["tint"], 2)})
        else:
            values.update({"color.white_balance.mode": "none", "color.white_balance.temperature_kelvin": None, "color.white_balance.tint": None})
    elif norm["wb_mode"] == "temperature":
        values.update({"color.white_balance.mode": "temperature", "color.white_balance.temperature_kelvin": round(norm["temperature_kelvin"], 2), "color.white_balance.tint": round(norm["tint"], 2)})
    else:
        values.update({"color.white_balance.mode": "camera", "color.white_balance.temperature_kelvin": None, "color.white_balance.tint": None})
    if isinstance(norm.get("optical_diffusion_raw"), dict) and norm["optical_diffusion_raw"].get("enabled"):
        values["looks.optical_diffusion"] = norm["optical_diffusion_raw"]
    if isinstance(norm.get("film_emulsion_raw"), dict) and norm["film_emulsion_raw"].get("enabled"):
        values["looks.film_emulsion"] = norm["film_emulsion_raw"]
    for axis in ("hue", "saturation", "lightness"):
        for idx, (cname, _) in enumerate(HSL_CHANNELS):
            values[f"color.hsl.{axis}.{cname}"] = round(src["hsl"][axis][idx], 4)
    if _has_v25_features(src):
        _attach_preset_v25_values(values, src)
    if include_geometry:
        g, lc = norm["geometry"], norm["lens_correction"]
        values.update({
            "geometry.crop.x": round(g["crop"]["x"], 6), "geometry.crop.y": round(g["crop"]["y"], 6),
            "geometry.crop.width": round(g["crop"]["width"], 6), "geometry.crop.height": round(g["crop"]["height"], 6),
            "geometry.quarter_turns": int(g["quarter_turns"]), "geometry.flip_horizontal": bool(g["flip_horizontal"]), "geometry.flip_vertical": bool(g["flip_vertical"]),
            "geometry.straighten_degrees": round(g["straighten_degrees"], 4), "geometry.perspective.horizontal": round(g["perspective"]["horizontal"], 6),
            "geometry.perspective.vertical": round(g["perspective"]["vertical"], 6), "geometry.lens.distortion": bool(lc["distortion"]),
            "geometry.lens.tca": bool(lc["tca"]), "geometry.lens.vignetting": bool(lc["vignetting"]), "geometry.lens.auto_crop": bool(lc["auto_crop"]),
            "geometry.lens.profile_id": lc["profile_id"], "geometry.lens.defringe_purple_amount": lc["defringe_purple_amount"],
            "geometry.lens.defringe_purple_hue": lc["defringe_purple_hue"], "geometry.lens.defringe_green_amount": lc["defringe_green_amount"], "geometry.lens.defringe_green_hue": lc["defringe_green_hue"],
        })
    return values, notes


def _attach_preset_v25_values(values: dict[str, Any], norm: dict[str, Any]) -> None:
    cg = norm["color_grading"]
    if cg["global"]["saturation"] != 0.0 or cg["global"]["luminance"] != 0.0:
        values["color.grading.global"] = cg["global"]
    if cg["blending"] != 50.0:
        values["color.grading.blending"] = cg["blending"]
    if cg["balance"] != 0.0:
        values["color.grading.balance"] = cg["balance"]
    if any(v != 0.0 for v in norm["calibration"].values()):
        for ck, cv in norm["calibration"].items():
            values[f"color.calibration.{ck}"] = cv
    if norm["point_color"]["swatches"]:
        values["color.point_color"] = norm["point_color"]
    if _is_selective_color_active(norm["selective_color"]):
        values["color.selective_color"] = norm["selective_color"]
    if _is_bw_active(norm["bw"]):
        values["color.bw.enabled"] = bool(norm["bw"]["enabled"])
        values["color.bw.mixer"] = norm["bw"]["mixer"]
    if norm["curve"].get("apply_to_luminosity"):
        values["light.curve.apply_to_luminosity"] = True
    if not _is_parametric_default(norm["curve"].get("parametric")):
        values["light.curve.parametric"] = norm["curve"]["parametric"]
    if norm["grain"]["tone_curve"] != "legacy":
        values["effects.grain.tone_curve"] = norm["grain"]["tone_curve"]
    if norm["grain"]["format_preset"] != "custom":
        values["effects.grain.format_preset"] = norm["grain"]["format_preset"]
    if norm["halation"]["amount"] != 0.0:
        for hk, hv in norm["halation"].items():
            values[f"effects.halation.{hk}"] = hv
    if norm["bloom"]["amount"] != 0.0:
        for bk, bv in norm["bloom"].items():
            values[f"effects.bloom.{bk}"] = bv
    sv2 = norm["sharpen_v2"]
    if sv2["luminance_v2"] or sv2["radius"] != 1.0 or sv2["detail"] != 25.0 or sv2["masking"] != 0.0:
        values.update({"detail.sharpening.luminance_v2": bool(sv2["luminance_v2"]), "detail.sharpening.radius": sv2["radius"], "detail.sharpening.detail": sv2["detail"], "detail.sharpening.masking": sv2["masking"]})


def to_mac_photo_edit_state(norm: dict[str, Any], existing_settings: dict[str, Any] | None = None) -> dict[str, Any]:
    exp_mode_map = {"preview_display": "preview_display", "preview": "匹配内嵌预览", "scene": "标准显影", "sensor": "传感器基准"}
    is_raster = norm["input_type"] == "raster"
    settings: dict[str, Any] = {
        "processing": {"family": "rawlab", "quality": "standard", "version": int(norm["processing_version"])},
        "x3fMode": norm["x3f_mode"] if norm["is_x3f"] else "normal-v1",
        "exposureMode": exp_mode_map.get(norm["exposure_mode"], "匹配内嵌预览"),
        "exposure": round(norm["exposure_ev"], 6),
        "temperature": round(norm["temperature_kelvin"], 2) if (norm["wb_mode"] == "temperature" and not is_raster) else 6500.0,
        "tint": round(norm["tint"], 2) if (norm["wb_mode"] == "temperature" and not is_raster) else 0.0,
        "whiteBalanceMode": "拍摄时设置" if (is_raster or norm["wb_mode"] != "temperature") else "自定义",
        "strength": round(norm["strength_pct"] / 100.0, 6), "contrast": round(norm["contrast"], 4),
        "highlights": round(norm["highlights"], 4), "shadows": round(norm["shadows"], 4),
        "toneCurve": 0.0 if norm["curve"]["master"]["mode"] == "custom" else round(norm["s_curve"], 4),
        "saturation": round(norm["saturation"], 4), "sharpening": round(norm["sharpening"], 4),
        "rawNoiseReduction": float(int(norm["denoise"]["raw_level"])), "aiDenoiseEnabled": False,
        "supportsRawNoiseReduction": not is_raster and not (norm["is_x3f"] and norm["x3f_mode"] == "normal-v1"),
        "masterRecipeSettingsVersion": 3,
    }
    if norm["denoise"]["chroma_mode"]:
        settings["chromaNoiseReduction"] = float(int(norm["denoise"]["chroma_mode"]))
    wv = norm["denoise"]["wavelet"]
    if wv["enabled"] or wv["luma"] != 0.0 or wv["chroma"] != 46.0 or wv["coarse"] != 50.0 or wv["preset"] != "detail":
        settings["waveletNoiseReduction"] = {"enabled": bool(wv["enabled"]), "luma": round(wv["luma"], 2), "chroma": round(wv["chroma"], 2), "coarse": round(wv["coarse"], 2), "preset": wv["preset"]}
    if norm["black_point"] != 0.0 or norm["white_point"] != 0.0 or norm["vibrance"] != 0.0:
        settings["toneControls"] = {"blackPoint": round(norm["black_point"], 4), "whitePoint": round(norm["white_point"], 4), "vibrance": round(norm["vibrance"], 4)}
    if norm["clarity"] != 0.0 or norm["dehaze"] != 0.0:
        settings["atmosphere"] = {"clarity": round(norm["clarity"], 4), "dehaze": round(norm["dehaze"], 4)}
    curve = norm["curve"]
    if not (_is_curve_shape_default(curve["master"]) and not _has_channel_curves(curve)):
        settings["toneCurveConfig"] = _build_transfer_curve(curve)
    cg = norm["color_grading"]
    if any(cg[z]["hue"] != 0.0 or cg[z]["saturation"] != 0.0 for z in ("shadows", "midtones", "highlights")):
        settings["colorGrading"] = cg
    if any(any(v != 0.0 for v in norm["hsl"][ax]) for ax in ("hue", "saturation", "lightness")):
        settings["hsl"] = norm["hsl"]
    vig, grn = norm["vignette"], norm["grain"]
    if vig["amount"] != 0.0 or vig["midpoint"] != 50.0 or vig["roundness"] != 0.0 or vig["feather"] != 50.0 or vig["highlights"] != 0.0 or grn["amount"] != 0.0 or grn["size"] != 25.0 or grn["roughness"] != 50.0:
        settings["photoEffects"] = {
            "vignetteAmount": round(vig["amount"], 2), "vignetteMidpoint": round(vig["midpoint"], 2), "vignetteRoundness": round(vig["roundness"], 2),
            "vignetteFeather": round(vig["feather"], 2), "vignetteHighlights": round(vig["highlights"], 2), "grainAmount": round(grn["amount"], 2),
            "grainSize": round(grn["size"], 2), "grainRoughness": round(grn["roughness"], 2),
        }
    if existing_settings is not None:
        # This path replaces the whole record; start values the spec did not write stay as saved.
        for stated_key, key in (("processing_version", "processing"), ("exposure_mode", "exposureMode"), ("wavelet", "waveletNoiseReduction")):
            if stated_key not in norm["stated"]:
                settings.pop(key, None)
                if key in existing_settings:
                    settings[key] = existing_settings[key]
    return {"filmID": norm["film_id"], "masterRecipeID": None, "settings": settings}


def atomic_write_bytes(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
            fh.flush()
            os.fsync(fh.fileno())
        os.replace(tmp_name, path)
    except Exception:
        if os.path.exists(tmp_name):
            os.unlink(tmp_name)
        raise
