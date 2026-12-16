"""Provenance rules for the committed data (plan section 6)."""

from __future__ import annotations

import json
from pathlib import Path

from .calibrate import LABEL_MIN_MATCHED, axis_tolerance
from .digitize import VALUE_DECIMALS, axis_quantity_errors, monotonic_check, monotonic_exception_errors
from .registry import validate_registry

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
    "smpte",
    "st 2065",
    "st2065",
    "st-2065",
)
ALLOWED_METHODS = ("pdf-vector",)
SKIP_DIRS = {".venv", "__pycache__", ".git"}


def forbidden_match(text: str) -> str | None:
    lowered = text.lower()
    for pattern in FORBIDDEN_SOURCES:
        if pattern in lowered:
            return pattern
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


def _monotonic_errors(kind: str, curve: dict) -> list[str]:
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
            curve["values"], curve["x_start"], curve["x_step"], exception, allowance=10.0**-VALUE_DECIMALS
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
            errors += [f"{where}: {e}" for e in _monotonic_errors(chart["kind"], curve)]
            prov = curve.get("provenance")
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
            if not (residual.get("x", 1e9) <= x_tol and residual.get("y", 1e9) <= y_tol):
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
    for path in sorted((project_dir / "data").glob("*.json")):
        errors += check_data_file(path, registry)
    for pdf in find_pdfs(project_dir):
        errors.append(f"{pdf.relative_to(project_dir)}: PDF files must not be committed; keep them in the local cache")
    return errors
