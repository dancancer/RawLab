#!/usr/bin/env python3
"""把 lutools/tools/object_mask 导出的模型打成固定字节的下载包，并登记到 Shared/ai-models/catalog.json。

    python3 scripts/assets/package_object_models.py --source packages --output-dir archives [--catalog Shared/ai-models/catalog.json]
"""
from __future__ import annotations

import argparse
from pathlib import Path
import sys

import package_ai_models as archives
import package_subject_models as subjects

PROTOCOL = "rawlab-object-mask-v1"
INPUT_SIZE = 1024
NOTICES = frozenset({"SAM2-LICENSE.txt", "SAM2-NOTICE.txt"})
PARTS = {
    "coreml": ("encoder.mlmodelc", "decoder.mlmodelc"),
    "onnx-mixed": ("encoder.onnx", "decoder.onnx"),
}


def catalog_key(form: str) -> str:
    """与 sony2fuji_object_mask_catalog_key 一致。"""
    return f"object-mask-{form}"


def validate_tree(tree: Path, form: str) -> None:
    files, _ = archives._walk_model_tree(tree)
    manifest = archives._read_manifest(tree)
    if (manifest.get("protocol"), manifest.get("form"), manifest.get("input_size")) != (PROTOCOL, form, INPUT_SIZE):
        raise ValueError(f"{tree} is not the {form} model")
    for name, expected in zip(("encoder", "decoder"), PARTS[form]):
        part = manifest.get(name, {})
        if part.get("directory" if form == "coreml" else "file") != expected:
            raise ValueError(f"The {name} of {tree} must be {expected}")
    records = archives._manifest_file_records(manifest)
    if set(files) != {"manifest.json", *NOTICES, *records}:
        raise ValueError(f"Unexpected or missing files in {tree}")
    for name, (size, digest) in records.items():
        if archives._sha256_file(files[name]) != (digest, size):
            raise ValueError(f"Manifest digest mismatch for {tree / name}")
    if any(files[name].stat().st_size == 0 for name in NOTICES):
        raise ValueError(f"Empty file in {tree}")


def build(source: Path, output_dir: Path, form: str) -> dict:
    tree = source / form
    validate_tree(tree, form)
    return subjects.describe_archive(tree, output_dir, catalog_key(form))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", type=Path, required=True, help="output directory of export.py and coreml.py")
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--catalog", type=Path, help="catalog to update")
    args = parser.parse_args(argv)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    try:
        descriptions = [build(args.source, args.output_dir, form) for form in PARTS]
        if args.catalog:
            subjects.update_catalog(args.catalog, descriptions)
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    for description in descriptions:
        print(f"{description['archiveSha256']}  {description['archiveName']}  {description['archiveBytes']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
