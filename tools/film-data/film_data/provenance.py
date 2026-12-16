"""Provenance rules for the committed data (plan section 6)."""

from __future__ import annotations

import json
from pathlib import Path

from .calibrate import DEFAULT_TOLERANCE, WAVELENGTH_TOLERANCE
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


def _tolerance(quantity: str) -> float:
    return WAVELENGTH_TOLERANCE if quantity == "wavelength" else DEFAULT_TOLERANCE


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
        x_tol = _tolerance(chart.get("x", {}).get("quantity", ""))
        y_tol = _tolerance(chart.get("y", {}).get("quantity", ""))
        for curve in chart.get("curves", []):
            where = f"{name}: {cid}/{curve.get('label', '?')}"
            prov = curve.get("provenance")
            if not isinstance(prov, dict):
                errors.append(f"{where}: missing provenance")
                continue
            missing = [k for k in ("doc_id", "page", "chart_id", "max_tick_residual", "method", "tool_version") if k not in prov]
            if missing:
                errors.append(f"{where}: provenance lacks {', '.join(missing)}")
                continue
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
