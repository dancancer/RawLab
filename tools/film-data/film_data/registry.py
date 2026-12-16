"""Source registry (sources.json): format and validation."""

from __future__ import annotations

import datetime as _dt
import json
import re
from pathlib import Path
from typing import Any

KINDS = ("manufacturer-datasheet", "standard-dataset", "secondary")
REQUIRED_FIELDS = (
    "id",
    "publisher",
    "document_number",
    "title",
    "revision",
    "url",
    "mirror",
    "sha256",
    "bytes",
    "retrieved",
    "kind",
    "license_note",
    "used_for",
)
ID_PATTERN = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)*$")
SHA256_PATTERN = re.compile(r"^[0-9a-f]{64}$")


class RegistryError(ValueError):
    pass


def _is_date(value: Any) -> bool:
    if not isinstance(value, str):
        return False
    try:
        _dt.date.fromisoformat(value)
    except ValueError:
        return False
    return len(value) == 10


def _nonempty_str(value: Any) -> bool:
    return isinstance(value, str) and value.strip() != ""


def validate_document(doc: Any) -> list[str]:
    """Return the problems of one registry entry; an empty list means valid."""
    if not isinstance(doc, dict):
        return ["entry is not an object"]
    name = doc.get("id", "<missing id>")
    errors = [f"{name}: missing field '{field}'" for field in REQUIRED_FIELDS if field not in doc]
    if errors:
        return errors
    if not isinstance(doc["id"], str) or not ID_PATTERN.match(doc["id"]):
        errors.append(f"{name}: id must be lowercase words joined by '-'")
    for field in ("publisher", "document_number", "title", "revision", "license_note"):
        if not _nonempty_str(doc[field]):
            errors.append(f"{name}: '{field}' must be a non-empty string")
    if not isinstance(doc["url"], str) or not doc["url"].startswith("https://"):
        errors.append(f"{name}: url must be an https:// address")
    if not isinstance(doc["mirror"], bool):
        errors.append(f"{name}: mirror must be true or false")
    elif doc["mirror"] and not _nonempty_str(doc.get("mirror_reason")):
        errors.append(f"{name}: a mirror needs 'mirror_reason'")
    if not isinstance(doc["sha256"], str) or not SHA256_PATTERN.match(doc["sha256"]):
        errors.append(f"{name}: sha256 must be 64 lowercase hex digits")
    if not isinstance(doc["bytes"], int) or isinstance(doc["bytes"], bool) or doc["bytes"] <= 0:
        errors.append(f"{name}: bytes must be a positive integer")
    if not _is_date(doc["retrieved"]):
        errors.append(f"{name}: retrieved must be a YYYY-MM-DD date")
    if doc["kind"] not in KINDS:
        errors.append(f"{name}: kind must be one of {', '.join(KINDS)}")
    elif doc["kind"] == "secondary":
        # 二手数据必须有人明确批准，批准记录随条目保存
        if not _nonempty_str(doc.get("approved_by")):
            errors.append(f"{name}: a secondary source needs 'approved_by'")
        if not _is_date(doc.get("approved_on")):
            errors.append(f"{name}: a secondary source needs 'approved_on' (YYYY-MM-DD)")
    used_for = doc["used_for"]
    if not isinstance(used_for, list) or not all(_nonempty_str(m) and ID_PATTERN.match(m) for m in used_for):
        errors.append(f"{name}: used_for must be a list of material ids")
    return errors


def validate_registry(data: Any) -> list[str]:
    if not isinstance(data, dict) or not isinstance(data.get("documents"), list):
        return ["sources.json must be an object with a 'documents' list"]
    if data.get("schema_version") != 1:
        return ["sources.json: schema_version must be 1"]
    errors: list[str] = []
    seen: set[str] = set()
    for doc in data["documents"]:
        errors += validate_document(doc)
        if isinstance(doc, dict) and isinstance(doc.get("id"), str):
            if doc["id"] in seen:
                errors.append(f"{doc['id']}: duplicate id")
            seen.add(doc["id"])
    return errors


def load_registry(path: Path) -> dict[str, dict]:
    """Load and validate sources.json; return the documents by id."""
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    errors = validate_registry(data)
    if errors:
        raise RegistryError("invalid source registry:\n  " + "\n  ".join(errors))
    return {doc["id"]: doc for doc in data["documents"]}
