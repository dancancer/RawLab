#!/usr/bin/env python3
"""把 lutools/tools/subject_mask/export.py 导出的模型打成固定字节的下载包，并登记到 Shared/ai-models/catalog.json。

    python3 scripts/assets/package_subject_models.py --source packages --output-dir archives [--catalog Shared/ai-models/catalog.json]
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys
import tempfile

import package_ai_models as archives

PROTOCOL = "rawlab-subject-mask-v1"
RUNTIMES = ("webgpu", "directml")
SIZES = (512, 768, 1024)
FILES = frozenset({"BiRefNet-LICENSE.txt", "BiRefNet-NOTICE.txt", "manifest.json", "model.onnx"})


def catalog_key(runtime: str, size: int) -> str:
    """与 sony2fuji_subject_mask_catalog_key 一致。"""
    return f"subject-mask-{runtime}-{size}"


def validate_tree(tree: Path, runtime: str, size: int) -> None:
    files, directories = archives._walk_model_tree(tree)
    if set(files) != FILES or directories:
        raise ValueError(f"Unexpected files in {tree}")
    manifest = archives._read_manifest(tree)
    if (manifest.get("protocol"), manifest.get("runtime"), manifest.get("input_size")) != (PROTOCOL, runtime, size):
        raise ValueError(f"{tree} is not the {runtime} model for {size}")
    records = archives._manifest_file_records(manifest)
    if set(records) != {"model.onnx"}:
        raise ValueError(f"Unexpected files in the manifest of {tree}")
    digest, count = archives._sha256_file(files["model.onnx"])
    if records["model.onnx"] != (count, digest):
        raise ValueError(f"Manifest digest mismatch for {tree / 'model.onnx'}")
    if any(files[name].stat().st_size == 0 for name in FILES):
        raise ValueError(f"Empty file in {tree}")


def build(source: Path, output_dir: Path, runtime: str, size: int) -> dict:
    tree = source / f"{runtime}-{size}"
    validate_tree(tree, runtime, size)
    return describe_archive(tree, output_dir, catalog_key(runtime, size))


def describe_archive(tree: Path, output_dir: Path, key: str) -> dict:
    """打包已经核对过的目录，返回目录里的一条。选择物体的模型也用它。"""
    with tempfile.TemporaryDirectory(prefix=f".{key}-", dir=output_dir) as temporary:
        staged = archives.create_model_archive(tree, Path(temporary) / "staged.tar.gz")
        digest, count = archives._sha256_file(staged)
        archive = output_dir / f"rawlab-ai-{key}-{digest[:12]}.tar.gz"
        os.replace(staged, archive)
    entries, unpacked, manifest_sha = archives._archive_inventory(archive)
    return {
        "schemaVersion": 1,
        "platform": key,
        "url": f"{archives.ASSETS_RELEASE_URL_PREFIX}/{archive.name}",
        "archiveName": archive.name,
        "archiveSha256": digest,
        "archiveBytes": count,
        "manifestSha256": manifest_sha,
        "unpackedBytes": unpacked,
        "entries": entries,
    }


def update_catalog(path: Path, descriptions: list[dict]) -> None:
    catalog = json.loads(path.read_text(encoding="utf-8"))
    for description in descriptions:
        catalog["platforms"][description["platform"]] = description
    archives._write_description(path, catalog)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", type=Path, required=True, help="output directory of export.py")
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--catalog", type=Path, help="catalog to update")
    args = parser.parse_args(argv)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    try:
        descriptions = [build(args.source, args.output_dir, runtime, size) for runtime in RUNTIMES for size in SIZES]
        if args.catalog:
            update_catalog(args.catalog, descriptions)
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    for description in descriptions:
        print(f"{description['archiveSha256']}  {description['archiveName']}  {description['archiveBytes']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
