import json
import math
import os
from pathlib import Path
from typing import Any


BUNDLED_SNAPSHOT_PATH = Path(__file__).resolve().with_name("catalog_data.json")
_DIFFUSION_EDGE_MODES = frozenset({"mirrored", "repeated", "vignette"})
_FILM_FORMATS = frozenset({"8mm", "16mm", "35mm", "135", "120", "645", "65mm", "6x7", "4x5"})
_FILM_OUTPUT_MODES = frozenset({"print", "negative_scan"})
_DIFFUSION_KEYS = frozenset({
    "enabled", "family", "preset", "intensity", "focal_mm",
    "edge_mode", "edge_gain", "highlight_boost_ev", "highlight_recovery",
})
_FILM_KEYS = frozenset({
    "enabled", "stock", "print_profile", "format", "strength", "exposure_ev",
    "output_mode", "halation", "grain", "lab", "acutance", "negative_scan",
})


def _check_num(val: Any, name: str, lo: float, hi: float) -> None:
    if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(val):
        raise ValueError(f"{name} must be a finite number")
    if val < lo or val > hi:
        raise ValueError(f"{name} must be in [{lo}, {hi}], got {val}")


def _validate_optical_diffusion(
    obj: Any,
    prefix: str,
    valid_presets: set[tuple[str, str]] | None,
) -> None:
    if not isinstance(obj, dict):
        raise ValueError(f"{prefix} must be an object")
    unknown = set(obj) - _DIFFUSION_KEYS
    if unknown:
        raise ValueError(f"{prefix} has unexpected keys: {sorted(unknown)}")
    if not isinstance(obj.get("enabled"), bool):
        raise ValueError(f"{prefix}.enabled must be a boolean")
    for k in ("family", "preset"):
        if k in obj and (not isinstance(obj[k], str) or not obj[k].strip()):
            raise ValueError(f"{prefix}.{k} must be a non-empty string")
    if valid_presets is not None and "family" in obj and "preset" in obj:
        if (obj["family"], obj["preset"]) not in valid_presets:
            raise ValueError(f"{prefix} unknown preset ({obj['family']!r}, {obj['preset']!r})")
    if "intensity" in obj:
        _check_num(obj["intensity"], f"{prefix}.intensity", 0.0, 3.0)
    if "focal_mm" in obj and obj["focal_mm"] is not None:
        _check_num(obj["focal_mm"], f"{prefix}.focal_mm", 12.0, 300.0)
    if "edge_mode" in obj and obj["edge_mode"] not in _DIFFUSION_EDGE_MODES:
        raise ValueError(f"{prefix}.edge_mode must be one of {sorted(_DIFFUSION_EDGE_MODES)}")
    if "edge_gain" in obj:
        _check_num(obj["edge_gain"], f"{prefix}.edge_gain", 0.0, 3.0)
    if "highlight_boost_ev" in obj:
        _check_num(obj["highlight_boost_ev"], f"{prefix}.highlight_boost_ev", 0.0, 4.0)
    if "highlight_recovery" in obj:
        hr = obj["highlight_recovery"]
        if not isinstance(hr, dict) or (set(hr) - {"enabled", "radius", "saturation", "clip_start"}):
            raise ValueError(f"{prefix}.highlight_recovery invalid")
        if "enabled" in hr and not isinstance(hr["enabled"], bool):
            raise ValueError(f"{prefix}.highlight_recovery.enabled must be boolean")
        for k, lo, hi in (("radius", 1.0, 32.0), ("saturation", 0.0, 3.0), ("clip_start", 0.5, 8.0)):
            if k in hr:
                _check_num(hr[k], f"{prefix}.highlight_recovery.{k}", lo, hi)


def _validate_film_emulsion(
    obj: Any,
    prefix: str,
    valid_stocks: set[str] | None,
    valid_prints: set[str] | None,
) -> None:
    if not isinstance(obj, dict):
        raise ValueError(f"{prefix} must be an object")
    unknown = set(obj) - _FILM_KEYS
    if unknown:
        raise ValueError(f"{prefix} has unexpected keys: {sorted(unknown)}")
    if not isinstance(obj.get("enabled"), bool):
        raise ValueError(f"{prefix}.enabled must be a boolean")
    if "stock" in obj:
        if not isinstance(obj["stock"], str) or not obj["stock"].strip():
            raise ValueError(f"{prefix}.stock must be a non-empty string")
        if valid_stocks is not None and obj["stock"] not in valid_stocks:
            raise ValueError(f"{prefix}.stock unknown: {obj['stock']!r}")
    if "print_profile" in obj:
        if not isinstance(obj["print_profile"], str) or not obj["print_profile"].strip():
            raise ValueError(f"{prefix}.print_profile must be a non-empty string")
        if valid_prints is not None and obj["print_profile"] not in valid_prints:
            raise ValueError(f"{prefix}.print_profile unknown: {obj['print_profile']!r}")
    if "format" in obj and obj["format"] not in _FILM_FORMATS:
        raise ValueError(f"{prefix}.format invalid: {obj['format']!r}")
    if "output_mode" in obj and obj["output_mode"] not in _FILM_OUTPUT_MODES:
        raise ValueError(f"{prefix}.output_mode invalid: {obj['output_mode']!r}")
    if "strength" in obj:
        _check_num(obj["strength"], f"{prefix}.strength", 0.0, 1.0)
    if "exposure_ev" in obj:
        _check_num(obj["exposure_ev"], f"{prefix}.exposure_ev", -4.0, 4.0)
    if "halation" in obj:
        h = obj["halation"]
        if not isinstance(h, dict) or (set(h) - {"enabled", "amount", "threshold_ev", "radius_scale", "amber_ratio"}):
            raise ValueError(f"{prefix}.halation invalid")
        if "enabled" in h and not isinstance(h["enabled"], bool):
            raise ValueError(f"{prefix}.halation.enabled must be boolean")
        for k, lo, hi in (("amount", 0.0, 2.5), ("threshold_ev", -1.0, 5.0), ("radius_scale", 0.25, 4.0), ("amber_ratio", 0.0, 1.0)):
            if k in h:
                _check_num(h[k], f"{prefix}.halation.{k}", lo, hi)
    if "grain" in obj:
        g = obj["grain"]
        if not isinstance(g, dict) or (set(g) - {"enabled", "amount", "iso", "chroma_coupling", "exposure_coupling", "seed"}):
            raise ValueError(f"{prefix}.grain invalid")
        if "enabled" in g and not isinstance(g["enabled"], bool):
            raise ValueError(f"{prefix}.grain.enabled must be boolean")
        for k, lo, hi, allow_null in (("amount", 0.0, 2.5, False), ("iso", 0.0, 6400.0, True), ("chroma_coupling", 0.0, 1.0, True), ("exposure_coupling", 0.0, 2.0, False)):
            if k in g and not (allow_null and g[k] is None):
                _check_num(g[k], f"{prefix}.grain.{k}", lo, hi)
        if "seed" in g and g["seed"] is not None and (isinstance(g["seed"], bool) or not isinstance(g["seed"], int) or g["seed"] < 0 or g["seed"] > 0xFFFFFFFF):
            raise ValueError(f"{prefix}.grain.seed must be a uint32 integer")


def validate_master_recipes(master_recipes: Any, shared: Path | None = None) -> None:
    if not isinstance(master_recipes, list) or not master_recipes:
        raise ValueError("master-recipes.json must be a non-empty array")
    valid_stocks: set[str] | None = None
    valid_prints: set[str] | None = None
    valid_presets: set[tuple[str, str]] | None = None
    if shared is not None:
        pack_path = shared / "AnalogAssets" / "pack_manifest.json"
        diff_path = shared / "AnalogAssets" / "diffusion_manifest.json"
        if pack_path.is_file():
            pack = json.loads(pack_path.read_text(encoding="utf-8"))
            valid_stocks = {s["stock"] for s in pack.get("stocks", []) if isinstance(s.get("stock"), str)}
            valid_prints = {p["print_id"] for p in pack.get("prints", []) if isinstance(p.get("print_id"), str)}
        if diff_path.is_file():
            diff = json.loads(diff_path.read_text(encoding="utf-8"))
            valid_presets = {
                (p["family"], p["preset"])
                for p in diff.get("presets", [])
                if isinstance(p.get("family"), str) and isinstance(p.get("preset"), str)
            }
    seen_ids: set[str] = set()
    for idx, entry in enumerate(master_recipes):
        if not isinstance(entry, dict):
            raise ValueError(f"master_recipes[{idx}] must be an object")
        rid = entry.get("id")
        if not isinstance(rid, str) or not rid or rid in seen_ids:
            raise ValueError(f"master_recipes[{idx}] invalid or duplicate id: {rid!r}")
        seen_ids.add(rid)
        sv = entry.get("settingsVersion")
        if isinstance(sv, bool) or not isinstance(sv, int) or sv not in (2, 3, 4, 5, 6):
            raise ValueError(f"master_recipes[{rid}].settingsVersion must be 2..6, got {sv!r}")
        if "retired" in entry and not isinstance(entry["retired"], bool):
            raise ValueError(f"master_recipes[{rid}].retired must be a boolean")
        if entry.get("opticalDiffusion") is not None:
            _validate_optical_diffusion(entry["opticalDiffusion"], f"master_recipes[{rid}].opticalDiffusion", valid_presets)
        if entry.get("filmEmulsion") is not None:
            _validate_film_emulsion(entry["filmEmulsion"], f"master_recipes[{rid}].filmEmulsion", valid_stocks, valid_prints)


def _discover_repo_shared() -> Path | None:
    env_repo = os.environ.get("RAWLAB_REPO")
    candidates: list[Path] = []
    if env_repo:
        candidates.append(Path(env_repo))
    here = Path(__file__).resolve()
    if len(here.parents) >= 5:
        candidates.append(here.parents[4])
    for candidate in candidates:
        shared = candidate / "Shared"
        if (
            (shared / "master-recipes.json").is_file()
            and (shared / "BundledLooks" / "catalog.json").is_file()
            and (shared / "assets-manifest.json").is_file()
        ):
            return shared
    return None


def _derive_fuji_looks(manifest: dict[str, Any]) -> list[dict[str, Any]]:
    fuji_looks: list[dict[str, Any]] = []
    files = manifest.get("groups", {}).get("luts", {}).get("files", [])
    for entry in files:
        rel = entry.get("path", "")
        if rel.startswith("lutools/flog-2-new/"):
            name = Path(rel).name
            if name.startswith("FLog2_to_") and "_65grid_" in name:
                short = name[len("FLog2_to_"):].split("_65grid_", 1)[0]
                fuji_looks.append({
                    "id": f"fuji:{short}",
                    "name": short,
                    "fileName": name,
                    "path": rel,
                    "sha256": entry.get("sha256"),
                    "grid": 65,
                })
        elif rel.startswith("lutools/F-Log2/"):
            name = Path(rel).name
            short = name
            if "_to_" in name and "_BT.709_" in name:
                short = name.split("_to_", 1)[1].split("_BT.709_", 1)[0]
            fuji_looks.append({
                "id": f"fuji33:{short}",
                "name": f"{short} (33)",
                "fileName": name,
                "path": rel,
                "sha256": entry.get("sha256"),
                "grid": 33,
            })
    return fuji_looks


def build_catalog(shared: Path) -> dict[str, Any]:
    """Derive the catalog from a repo `Shared/` dir; scripts/catalog/generate.py writes catalog_data.json from it."""
    master_recipes = json.loads((shared / "master-recipes.json").read_text(encoding="utf-8"))
    validate_master_recipes(master_recipes, shared=shared)
    bundled_looks = json.loads((shared / "BundledLooks" / "catalog.json").read_text(encoding="utf-8"))
    manifest = json.loads((shared / "assets-manifest.json").read_text(encoding="utf-8"))
    hdr_dir = shared / "BundledLooks" / "HDR"
    hdr_looks: list[dict[str, Any]] = []
    for master_json in sorted(hdr_dir.glob("* Master.json")):
        payload = json.loads(master_json.read_text(encoding="utf-8"))
        look_val = payload.get("values", {}).get("hdr.look", {})
        look_name = look_val.get("name") or master_json.stem.removesuffix(" Master")
        cube_name = f"{look_name}.cube"
        hdr_looks.append({
            "id": f"hdr:{look_name}",
            "name": look_name,
            "fileName": cube_name,
            "path": f"Shared/BundledLooks/HDR/{cube_name}",
            "masterRecipePath": f"Shared/BundledLooks/HDR/{master_json.name}",
            "sha256": look_val.get("sha256"),
            "transferPreset": payload,
        })
    return {
        "master_recipes": master_recipes,
        "bundled_looks": bundled_looks,
        "fuji_flog2_looks": _derive_fuji_looks(manifest),
        "hdr_looks": hdr_looks,
    }


def load_catalog() -> dict[str, Any]:
    shared = _discover_repo_shared()
    if shared is not None:
        return {"source": "repo", **build_catalog(shared)}

    data = json.loads(BUNDLED_SNAPSHOT_PATH.read_text(encoding="utf-8"))
    return {"source": "bundled", **data}


def _find_on_disk(filename: str, read_roots: tuple[Path, ...]) -> str | None:
    if not filename:
        return None
    for root in read_roots:
        direct = root / filename
        if direct.is_file():
            resolved = Path(os.path.realpath(direct))
            if resolved == root or root in resolved.parents:
                return str(direct)
        for sub in (
            "Shared/BundledLooks",
            "Shared/BundledLooks/HDR",
            "RawLabMac/Resources/MasterRecipes",
            "lutools/flog-2-new",
            "lutools/F-Log2",
            "MasterRecipes",
            "LUTs",
        ):
            candidate = root / sub / filename
            if candidate.is_file():
                resolved = Path(os.path.realpath(candidate))
                if resolved == root or root in resolved.parents:
                    return str(candidate)
    return None


def find_master_recipe(recipe_id: str | None, catalog_data: dict[str, Any] | None = None) -> dict[str, Any] | None:
    if not recipe_id:
        return None
    data = catalog_data if catalog_data is not None else load_catalog()
    for entry in data.get("master_recipes", []):
        if entry.get("id") == recipe_id:
            return entry
    return None


def master_recipe_overlay(entry: dict[str, Any]) -> dict[str, Any]:
    def _norm(v: float, digits: int) -> float:
        r = round(v, digits)
        return 0.0 if r == 0.0 else r

    return {
        "id": entry["id"],
        "exposure": _norm(float(entry.get("exposureDelta", 0.0)), 6),
        "highlights": _norm(-float(entry.get("highlightsDelta", 0.0)) / 100.0, 6),
        "shadows": _norm(float(entry.get("shadowsDelta", 0.0)) / 100.0, 6),
        "tint": _norm(float(entry.get("tintDelta", 0.0)), 4),
    }


def is_retired_master_recipe(recipe_id: str | None, catalog_data: dict[str, Any] | None = None) -> bool:
    entry = find_master_recipe(recipe_id, catalog_data=catalog_data)
    return bool(entry and entry.get("retired") is True)


def list_looks(
    category: str = "all",
    query: str | None = None,
    read_roots: tuple[Path, ...] = (),
) -> dict[str, Any]:
    catalog = load_catalog()
    q = (query or "").strip().lower()

    def matches(entry: dict[str, Any], extra_fields: tuple[str, ...] = ()) -> bool:
        if not q:
            return True
        fields = [
            str(entry.get("id") or ""),
            str(entry.get("name") or ""),
            str(entry.get("fileName") or ""),
            str(entry.get("lutFileName") or ""),
            *(str(entry.get(k) or "") for k in extra_fields),
        ]
        return any(q in field.lower() for field in fields)

    items: list[dict[str, Any]] = []

    if category in ("all", "master_recipe"):
        for r in catalog["master_recipes"]:
            if r.get("retired"):
                continue
            if not matches(r, ("subtitle", "summary", "legacyLutFileName")):
                continue
            fname = r.get("lutFileName") or ""
            legacy_fname = r.get("legacyLutFileName") or ""
            version = r.get("settingsVersion", 4)
            resolved = _find_on_disk(fname, read_roots) if fname else None
            parametric = (not fname) and (version >= 5)
            item: dict[str, Any] = {
                "category": "master_recipe",
                "id": r["id"],
                "name": r["name"],
                "subtitle": r.get("subtitle", ""),
                "summary": r.get("summary", ""),
                "file_name": fname or None,
                "legacy_file_name": legacy_fname or None,
                "look_reference": {"kind": "recipe", "id": r["id"]},
                "settings_version": version,
                "available_on_disk": True if parametric else (resolved is not None),
                "resolved_path": resolved,
            }
            if version >= 6:
                item["recipe_overlay"] = master_recipe_overlay(r)
            items.append(item)

    if category in ("all", "fuji_flog2"):
        for f in catalog["fuji_flog2_looks"]:
            if not matches(f, ("path",)):
                continue
            fname = f["fileName"]
            resolved = _find_on_disk(fname, read_roots)
            items.append({
                "category": "fuji_flog2",
                "id": f["id"],
                "name": f["name"],
                "file_name": fname,
                "repo_path": f["path"],
                "sha256": f.get("sha256"),
                "grid": f.get("grid"),
                "look_reference": {"kind": "builtin", "id": fname},
                "available_on_disk": resolved is not None,
                "resolved_path": resolved,
            })

    if category in ("all", "bundled"):
        for b in catalog["bundled_looks"]:
            if not matches(b, ("artworkName", "input", "output")):
                continue
            fname = b["fileName"]
            resolved = _find_on_disk(fname, read_roots)
            items.append({
                "category": "bundled",
                "id": b["id"],
                "name": b["name"],
                "file_name": fname,
                "sha256": b.get("sha256"),
                "input_space": b.get("input"),
                "output_space": b.get("output"),
                "license": b.get("license"),
                "look_reference": {"kind": "builtin", "id": fname},
                "available_on_disk": resolved is not None,
                "resolved_path": resolved,
            })

    if category in ("all", "hdr"):
        for h in catalog["hdr_looks"]:
            if not matches(h, ("path",)):
                continue
            fname = h["fileName"]
            resolved = _find_on_disk(fname, read_roots)
            items.append({
                "category": "hdr",
                "id": h["id"],
                "name": h["name"],
                "file_name": fname,
                "sha256": h.get("sha256"),
                "transfer_preset": h.get("transferPreset"),
                "available_on_disk": resolved is not None,
                "resolved_path": resolved,
            })

    counts: dict[str, int] = {}
    for entry in items:
        cat = entry["category"]
        counts[cat] = counts.get(cat, 0) + 1

    return {
        "source": catalog["source"],
        "category": category,
        "query": query,
        "total_count": len(items),
        "counts": counts,
        "looks": items,
    }
