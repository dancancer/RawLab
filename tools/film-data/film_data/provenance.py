"""Provenance rules for the committed data (plan section 6)."""

from __future__ import annotations

import filecmp
import json
import re
import tempfile
from pathlib import Path

from .bitmap import BITMAP_MAX_TOL, BITMAP_MONOTONIC_CAP
from .calibrate import LABEL_MIN_MATCHED, axis_tolerance
from .digitize import MONOTONIC_NOISE, VALUE_DECIMALS, axis_quantity_errors, monotonic_check, monotonic_exception_errors
from .registry import ID_PATTERN, validate_registry

# 上游项目、fispec 与 SMPTE ST 2065 的数值不能作为出处；在来源清单和数据文件里出现都算违规
FORBIDDEN_SOURCES = (
    "alcedo-film-lab",
    "film-lab",
    "film_lab",
    "spectral_film_lut",
    "spectral-film-lut",
    "fotufilm",
    "spektrafilm",
    "agx-emulsion",
    "agx_emulsion",
    "fispec",
)
# 只拦 ST 2065（ACES 的 APD、ADX 等），SMPTE 的其他标准可以提到。
# 数据文件里满是数值，"0.2065" 这类小数不能算成 2065，所以前面不能是数字或小数点
ST_2065_PATTERNS = (
    re.compile(r"\bst[\s_.-]*2065(?!\d)"),
    re.compile(r"(?<![\d.])2065-\d"),
)
BARE_2065 = re.compile(r"(?<![\d.])2065(?![\d.]?\d)")
ALLOWED_METHODS = ("pdf-vector", "pdf-bitmap")
SKIP_DIRS = {".venv", "__pycache__", ".git"}


def forbidden_match(text: str) -> str | None:
    lowered = text.lower()
    for pattern in FORBIDDEN_SOURCES:
        if pattern in lowered:
            return pattern
    for pattern in ST_2065_PATTERNS:
        found = pattern.search(lowered)
        if found:
            return found.group(0)
    if "smpte" in lowered and BARE_2065.search(lowered):
        return "smpte ... 2065"
    return None


def find_pdfs(project_dir: Path) -> list[Path]:
    """PDF files by name or by content (a renamed PDF still starts with %PDF-)."""
    found = []
    for path in Path(project_dir).rglob("*"):
        if any(part in SKIP_DIRS for part in path.relative_to(project_dir).parts):
            continue
        if not path.is_file():
            continue
        if path.suffix.lower() == ".pdf":
            found.append(path)
            continue
        with open(path, "rb") as fh:
            if fh.read(5) == b"%PDF-":
                found.append(path)
    return sorted(found)


def _tick_label_errors(check) -> list[str]:
    """Each axis either had its printed tick labels confirmed, or records why it was not checked."""
    if not isinstance(check, dict) or set(check) != {"x", "y"}:
        return ["tick_labels must have exactly the axes x and y"]
    errors = []
    for axis in ("x", "y"):
        entry = check[axis]
        if isinstance(entry, dict) and set(entry) == {"skipped"}:
            if not (isinstance(entry["skipped"], str) and entry["skipped"].strip()):
                errors.append(f"tick_labels.{axis}: a skipped check needs a reason")
            continue
        ok = (
            isinstance(entry, dict)
            and set(entry) == {"matched", "observations"}
            and isinstance(entry["matched"], int)
            and isinstance(entry["observations"], int)
            and LABEL_MIN_MATCHED <= entry["matched"] <= entry["observations"]
        )
        if not ok:
            errors.append(
                f"tick_labels.{axis}: needs matched >= {LABEL_MIN_MATCHED} printed labels out of observations, "
                f"or skipped with a reason"
            )
    return errors


def _monotonic_errors(kind: str, curve: dict, decreasing: bool = False, noise_floor: float | None = None) -> list[str]:
    """Re-check the shape rule on the stored values, including any exception's cap and reason."""
    exception = curve.get("monotonic_exception")
    if exception is not None:
        errors = monotonic_exception_errors(kind, exception)
        if errors:
            return errors
    if kind != "characteristic_curve":
        return []
    try:
        _, errors = monotonic_check(
            curve["values"],
            curve["x_start"],
            curve["x_step"],
            exception,
            allowance=10.0**-VALUE_DECIMALS,
            decreasing=decreasing,
            noise_floor=noise_floor,
        )
    except (KeyError, TypeError, ValueError) as exc:
        return [f"cannot re-check the curve shape: {exc}"]
    return errors


def check_data_file(path: Path, registry: dict[str, dict]) -> list[str]:
    name = path.name
    text = path.read_text(encoding="utf-8")
    hit = forbidden_match(text)
    if hit:
        return [f"{name}: mentions '{hit}'; upstream projects, fispec and SMPTE ST 2065 are not allowed as sources"]
    data = json.loads(text)
    errors = []
    if data.get("schema_version") != 1:
        errors.append(f"{name}: schema_version must be 1")
    material_id = data.get("material_id")
    if material_id != path.stem:
        errors.append(f"{name}: material_id {material_id!r} must equal the file name")
    if data.get("inferred_rules") != []:
        errors.append(f"{name}: inferred_rules must stay empty in A0")
    for chart in data.get("charts", []):
        cid = chart.get("chart_id", "?")
        quantity_errors = axis_quantity_errors(chart.get("kind"), chart.get("x", {}), chart.get("y", {}))
        if quantity_errors:
            errors += [f"{name}: {cid}: {e}" for e in quantity_errors]
            continue
        x_tol = axis_tolerance("x", chart["x"]["quantity"])
        y_tol = axis_tolerance("y", chart["y"]["quantity"])
        if "monotonic_exception" in chart:
            errors.append(f"{name}: {cid}: monotonic_exception belongs on a curve, not on the chart")
        for curve in chart.get("curves", []):
            where = f"{name}: {cid}/{curve.get('label', '?')}"
            prov = curve.get("provenance")
            is_bitmap = isinstance(prov, dict) and prov.get("method") == "pdf-bitmap"
            errors += [
                f"{where}: {e}"
                for e in _monotonic_errors(
                    chart["kind"],
                    curve,
                    decreasing=(data.get("type") == "color_reversal"),
                    noise_floor=(BITMAP_MONOTONIC_CAP if is_bitmap else MONOTONIC_NOISE),
                )
            ]
            if not isinstance(prov, dict):
                errors.append(f"{where}: missing provenance")
                continue
            missing = [k for k in ("doc_id", "page", "chart_id", "max_tick_residual", "tick_labels", "method", "tool_version") if k not in prov]
            if missing:
                errors.append(f"{where}: provenance lacks {', '.join(missing)}")
                continue
            errors += [f"{where}: {e}" for e in _tick_label_errors(prov["tick_labels"])]
            doc = registry.get(prov["doc_id"])
            if doc is None:
                errors.append(f"{where}: source {prov['doc_id']!r} is not in sources.json")
                continue
            if prov["method"] not in ALLOWED_METHODS:
                errors.append(f"{where}: method {prov['method']!r} is not one of {ALLOWED_METHODS}")
            if material_id not in doc["used_for"]:
                errors.append(f"{where}: {prov['doc_id']} does not list {material_id} in used_for")
            if prov["chart_id"] != cid:
                errors.append(f"{where}: provenance chart_id {prov['chart_id']!r} differs from the chart")
            residual = prov["max_tick_residual"]
            if is_bitmap:
                simg = prov.get("source_image")
                req_img = ("page", "image_name", "width_px", "height_px", "dpi", "filter")
                if not isinstance(simg, dict) or any(k not in simg for k in req_img):
                    errors.append(f"{where}: pdf-bitmap provenance requires source_image with {req_img}")
                cal = chart.get("calibration") or {}
                bx_tol = min(BITMAP_MAX_TOL[chart["x"]["quantity"]], float(cal.get("x_tolerance", x_tol)))
                by_tol = min(BITMAP_MAX_TOL[chart["y"]["quantity"]], float(cal.get("y_tolerance", y_tol)))
                if not (residual.get("x", 1e9) <= bx_tol and residual.get("y", 1e9) <= by_tol):
                    errors.append(f"{where}: bitmap tick residual {residual} is above tolerance ({bx_tol}, {by_tol})")
            elif not (residual.get("x", 1e9) <= x_tol and residual.get("y", 1e9) <= y_tol):
                errors.append(f"{where}: tick residual {residual} is above the tolerance")
    return errors


def check_project(project_dir: Path) -> list[str]:
    project_dir = Path(project_dir)
    errors: list[str] = []
    raw = json.loads((project_dir / "sources.json").read_text(encoding="utf-8"))
    errors += [f"sources.json: {e}" for e in validate_registry(raw)]
    registry = {d["id"]: d for d in raw.get("documents", []) if isinstance(d, dict) and "id" in d}
    for doc in registry.values():
        fields = " ".join(str(doc.get(k, "")) for k in ("id", "publisher", "document_number", "title", "url"))
        hit = forbidden_match(fields)
        if hit:
            errors.append(f"sources.json: {doc['id']} refers to '{hit}'; not allowed as a source")
    data_dir = project_dir / "data"
    for path in sorted(data_dir.iterdir()) if data_dir.is_dir() else []:
        # data/ 只放 digitize 生成的 <material_id>.json；别的文件不受出处检查，不能混进来
        if path.is_dir():
            errors.append(f"data/{path.name}/: subdirectories are not allowed in data/")
        elif path.suffix != ".json" or not ID_PATTERN.match(path.stem):
            errors.append(f"data/{path.name}: only <material_id>.json files are allowed in data/")
        else:
            errors += check_data_file(path, registry)
    for pdf in find_pdfs(project_dir):
        errors.append(f"{pdf.relative_to(project_dir)}: PDF files must not be committed; keep them in the local cache")
    constants_path = project_dir / "engine_constants.json"
    if constants_path.is_file():
        errors += check_engine_constants(constants_path)
    return errors


def check_engine_constants(path: Path) -> list[str]:
    errors: list[str] = []
    text = path.read_text(encoding="utf-8")
    hit = forbidden_match(text)
    if hit:
        errors.append(f"{path.name}: refers to forbidden source '{hit}'")
    try:
        data = json.loads(text)
    except json.JSONDecodeError as exc:
        return [f"{path.name}: invalid JSON ({exc})"]
    if not isinstance(data, dict) or data.get("schema_version") != 1:
        errors.append(f"{path.name}: schema_version must be 1")
    entries = data.get("constants")
    if not isinstance(entries, list) or not entries:
        errors.append(f"{path.name}: constants must be a non-empty list")
        return errors
    seen_ids: set[str] = set()
    for idx, entry in enumerate(entries):
        if not isinstance(entry, dict):
            errors.append(f"{path.name}: constants[{idx}] must be an object")
            continue
        cid = entry.get("id")
        if not isinstance(cid, str) or not cid.strip():
            errors.append(f"{path.name}: constants[{idx}] missing id")
            continue
        if cid in seen_ids:
            errors.append(f"{path.name}: duplicate constant id {cid!r}")
        seen_ids.add(cid)
        for req in ("location", "classification", "provenance", "value"):
            if req not in entry:
                errors.append(f"{path.name}: {cid} missing field '{req}'")
        cls = entry.get("classification")
        if cls not in ("public-standard", "calibrated", "placeholder"):
            errors.append(f"{path.name}: {cid} classification {cls!r} invalid")
        prov = str(entry.get("provenance", ""))
        if not prov.strip():
            errors.append(f"{path.name}: {cid} provenance must be non-empty")
        elif cls == "placeholder" and "TODO(A" not in prov:
            errors.append(f"{path.name}: placeholder constant {cid} must include TODO(A...) recalibration tag")
    return errors


def reproduce_data(charts_dir: Path, data_dir: Path, cache_dir: Path, registry: dict[str, dict]) -> tuple[list[str], int]:
    """Digitize every chart definition from the cached PDFs again and compare with data/ byte for byte.

    A document missing from the cache is an error, not a silent skip. Material files that depend on a
    document that could not be digitized are not compared. Returns the errors and the number of
    files compared.
    """
    from .digitize import DigitizeError, digitize_document, load_chart_file, write_material_files
    from .fetch import FetchError, cached_path, verify_cached

    errors: list[str] = []
    unchecked: set[str] = set()
    with tempfile.TemporaryDirectory(prefix="film-data-reproduce-") as tmp:
        fresh_dir = Path(tmp)
        for chart_path in sorted(Path(charts_dir).glob("*.json")):
            try:
                chart_file = load_chart_file(chart_path, registry)
            except (DigitizeError, ValueError) as exc:
                errors.append(f"reproduce: {exc}")
                continue
            doc_id = chart_file["doc_id"]
            materials = set(chart_file["materials"])
            pdf = cached_path(registry[doc_id], cache_dir)
            if not pdf.is_file():
                errors.append(f"reproduce: {doc_id}: PDF is not in the cache ({pdf}); run 'fetch {doc_id}' first")
                unchecked |= materials
                continue
            try:
                verify_cached(registry[doc_id], cache_dir)
                results = digitize_document(chart_file, registry[doc_id], pdf)
            except (DigitizeError, FetchError, ValueError) as exc:
                errors.append(f"reproduce: {doc_id}: {exc}")
                unchecked |= materials
                continue
            write_material_files(chart_file, results, fresh_dir)
        fresh = {p.name for p in fresh_dir.glob("*.json")}
        committed = {p.name for p in Path(data_dir).glob("*.json")}
        compared = 0
        for name in sorted(fresh | committed):
            if Path(name).stem in unchecked:
                continue
            if name not in committed:
                errors.append(f"reproduce: data/{name} is missing; run digitize")
            elif name not in fresh:
                errors.append(f"reproduce: data/{name} is not produced by any chart definition")
            else:
                compared += 1
                if not filecmp.cmp(fresh_dir / name, Path(data_dir) / name, shallow=False):
                    errors.append(f"reproduce: data/{name} differs from a fresh digitization of the cached PDFs")
    return errors, compared
