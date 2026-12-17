"""Command line: python -m film_data <check|fetch|digitize|crosscheck>."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from . import CHARTS_DIR, DATA_DIR, PDF_CACHE_DIR, PROJECT_DIR, SOURCES_FILE, TMP_DIR


def _select(registry: dict, ids: list[str]) -> list[dict]:
    unknown = [i for i in ids if i not in registry]
    if unknown:
        raise SystemExit(f"unknown document id(s): {', '.join(unknown)}")
    return [registry[i] for i in ids] if ids else list(registry.values())


def cmd_check(args) -> int:
    from .digitize import validate_chart_file
    from .provenance import check_project
    from .registry import load_registry

    registry = load_registry(args.sources)
    errors = []
    for chart_path in sorted(Path(args.charts).glob("*.json")):
        data = json.loads(chart_path.read_text(encoding="utf-8"))
        errors += [f"{chart_path.name}: {e}" for e in validate_chart_file(data, registry)]
        if chart_path.stem != data.get("doc_id"):
            errors.append(f"{chart_path.name}: file name must be <doc_id>.json")
    errors += check_project(args.project)
    compared = None
    if args.reproduce:
        from .provenance import reproduce_data

        reproduce_errors, compared = reproduce_data(args.charts, Path(args.project) / "data", args.cache_dir, registry)
        errors += reproduce_errors
    for error in errors:
        print(f"error: {error}", file=sys.stderr)
    if not errors:
        print(f"ok: {len(registry)} documents, charts and data provenance valid")
        if compared is not None:
            print(f"ok: {compared} data files reproduced byte for byte from the cached PDFs")
    return 1 if errors else 0


def cmd_fetch(args) -> int:
    from .fetch import FetchError, fetch_document
    from .registry import load_registry

    registry = load_registry(args.sources)
    status = 0
    for doc in _select(registry, args.doc):
        try:
            path, downloaded = fetch_document(doc, args.cache_dir)
        except (FetchError, OSError) as exc:
            print(f"error: {doc['id']}: {exc}", file=sys.stderr)
            status = 1
            continue
        print(f"{'downloaded' if downloaded else 'cached'}: {doc['id']} -> {path}")
    return status


def cmd_digitize(args) -> int:
    from .digitize import DigitizeError, digitize_document, load_chart_file, write_material_files
    from .fetch import FetchError, verify_cached
    from .overlay import render_svg
    from .registry import load_registry

    registry = load_registry(args.sources)
    chart_files = {p.stem: p for p in sorted(Path(args.charts).glob("*.json"))}
    ids = args.doc or sorted(chart_files)
    overlay_dir = Path(args.overlay_dir)
    overlay_dir.mkdir(parents=True, exist_ok=True)
    for doc_id in ids:
        if doc_id not in chart_files:
            raise SystemExit(f"no chart definition charts/{doc_id}.json")
        chart_file = load_chart_file(chart_files[doc_id], registry)
        doc = registry[doc_id]
        try:
            pdf = verify_cached(doc, args.cache_dir)
            results = digitize_document(chart_file, doc, pdf)
        except (DigitizeError, FetchError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1
        for result in results:
            calib = result.calibration
            svg = overlay_dir / f"{result.chart['chart_id']}.svg"
            svg.write_text(render_svg(result), encoding="utf-8")
            print(
                f"{result.chart['chart_id']}: page {result.chart['page']}, {len(result.curves)} curves, "
                f"max tick residual x {calib.x.max_residual:.2e} ({len(calib.x.positions)} obs), "
                f"y {calib.y.max_residual:.2e} ({len(calib.y.positions)} obs); overlay {svg}"
            )
        for path in write_material_files(chart_file, results, args.data_dir):
            print(f"wrote {path}")
    return 0


def cmd_crosscheck(args) -> int:
    from .crosscheck import check_out_dir, run_crosscheck

    try:
        out = check_out_dir(Path(args.out), TMP_DIR.parent)
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    report = run_crosscheck(Path(args.data_dir), Path(args.film_lab), Path(args.spectral_film_lut), out)
    for warning in report["warnings"]:
        print(f"warning: {warning}", file=sys.stderr)
    print(report["summary_text"])
    print(f"report: {report['markdown_path']}")
    return 0


def _default_assets_out_dir(cache_dir: Path | None) -> Path:
    from .standards import resolve_cache_dir

    resolved = resolve_cache_dir(cache_dir)
    if resolved.name == "pdfs" and resolved.parent.name == "film-data":
        return resolved.parent.parent / "analog-v18-assets"
    return TMP_DIR / "analog-v18-assets"


def cmd_bake_diffusion(args) -> int:
    from .diffusion_bake import bake_diffusion_catalog

    out_dir = Path(args.out_dir) if args.out_dir else _default_assets_out_dir(args.cache_dir)
    out_path, summary = bake_diffusion_catalog(out_dir)
    print(f"wrote {out_path} ({out_path.stat().st_size} bytes, {len(summary)} diffusion presets)")
    return 0


def cmd_bake_film(args) -> int:
    from .pack_v4 import bake_film_pack

    out_dir = Path(args.out_dir) if args.out_dir else _default_assets_out_dir(args.cache_dir)
    out_path, manifest = bake_film_pack(
        out_dir=out_dir,
        cache_dir=Path(args.cache_dir) if args.cache_dir else None,
        data_dir=Path(args.data_dir),
        lut_size=args.lut_size,
    )
    print(
        f"wrote {out_path} ({manifest['bytes']} bytes, ratio {manifest['size_ratio_vs_v3']}x vs v3, "
        f"{manifest['stock_count']} stocks, {manifest['print_count']} prints)"
    )
    return 0


def cmd_bake_all(args) -> int:
    rc_diff = cmd_bake_diffusion(args)
    if rc_diff != 0:
        return rc_diff
    return cmd_bake_film(args)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="film_data", description=__doc__)
    parser.add_argument("--sources", type=Path, default=SOURCES_FILE)
    parser.add_argument("--charts", type=Path, default=CHARTS_DIR)
    parser.add_argument("--data-dir", type=Path, default=DATA_DIR)
    parser.add_argument("--cache-dir", type=Path, default=PDF_CACHE_DIR)
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("check", help="validate sources.json, chart definitions and data provenance")
    p.add_argument("--project", type=Path, default=PROJECT_DIR)
    p.add_argument(
        "--reproduce",
        action="store_true",
        help="also digitize every chart again from the PDF cache and compare with data/ byte for byte "
        "(local only: needs the cached PDFs, fails if one is missing)",
    )
    p.set_defaults(func=cmd_check)

    p = sub.add_parser("fetch", help="download registered documents into the cache, verified by SHA-256")
    p.add_argument("doc", nargs="*", help="document ids (default: all)")
    p.set_defaults(func=cmd_fetch)

    p = sub.add_parser("digitize", help="digitize the charts of cached documents")
    p.add_argument("doc", nargs="*", help="document ids (default: every charts/<doc_id>.json)")
    p.add_argument("--overlay-dir", type=Path, default=TMP_DIR / "overlays")
    p.set_defaults(func=cmd_digitize)

    p = sub.add_parser("crosscheck", help="compare our data with local upstream clones (report only)")
    p.add_argument("--film-lab", required=True, help="local clone of alcedo-film-lab")
    p.add_argument("--spectral-film-lut", required=True, help="local clone of spectral_film_lut")
    p.add_argument("--out", default=str(TMP_DIR / "crosscheck"), help="report directory; must be under .cache/tmp/")
    p.set_defaults(func=cmd_crosscheck)

    p = sub.add_parser("bake-diffusion", help="bake clean A5 diffusion_catalog.roptics v3")
    p.add_argument("--out-dir", help="output directory (default: .cache/shared/analog-v18-assets)")
    p.set_defaults(func=cmd_bake_diffusion)

    p = sub.add_parser("bake-film", help="bake clean A1 film_pack_v4.rfilm v4")
    p.add_argument("--out-dir", help="output directory (default: .cache/shared/analog-v18-assets)")
    p.add_argument("--lut-size", type=int, default=33, help="3D LUT grid size (default: 33)")
    p.set_defaults(func=cmd_bake_film)

    p = sub.add_parser("bake-all", help="bake both diffusion_catalog.roptics v3 and film_pack_v4.rfilm v4")
    p.add_argument("--out-dir", help="output directory (default: .cache/shared/analog-v18-assets)")
    p.add_argument("--lut-size", type=int, default=33, help="3D LUT grid size (default: 33)")
    p.set_defaults(func=cmd_bake_all)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
