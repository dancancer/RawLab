#!/usr/bin/env python3
"""Automated A6 provenance, license, binary header, and trademark audit for Shared/AnalogAssets."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]

ALLOWED_ANALOG_ASSET_FILES = frozenset({
    "film_pack_v4.rfilm",
    "diffusion_catalog.roptics",
    "pack_manifest.json",
    "diffusion_manifest.json",
})

APPROVED_FILM_PACK_SHA256 = "24bf6aae31adbad3462b9abe3a8d86e78facdb890a2439ea3f94df96edc1f6e9"
APPROVED_DIFFUSION_SHA256 = "b6749c9bb7f1bdc96bbae541e7b92d32497786cedf105588b0acecd3f8d9d082"

EXPECTED_FILM_PACK_BYTES = 25_238_312
EXPECTED_DIFFUSION_BYTES = 3_360

EXPECTED_DIFFUSION_FAMILIES = (
    "Shadow-Retaining Mist",
    "Pure Veil Mist",
    "Sparkle Highlight Veil",
    "Classic Soft Focus",
    "Warm Edge Soft",
)

EXPECTED_HALATION_FREE_DISPLAY_NAMES = {
    "CineStill 800T": "800T Halation-Free",
    "CineStill 400D": "400D Halation-Free",
}

BANNED_ASSET_SHA256S: dict[str, str] = {
    "df105f0033e2e98c4200430f3dbe6b751e8dafefb3858514bdf32f33e4c09e63": "legacy diffusion_catalog.roptics",
    "7e7f4279d1494d73960916e4c50cae182aa8da0e4e1a44a9221d4319afdb0f2c": "legacy film_pack_v3.rfilm",
    "65f8f54b17abdfdf46ec0d1b6bbb682a3a734ddc7a11678ba7cb4906ba311cf1": "legacy analog manifest.json",
}

FORBIDDEN_SOURCES_IN_PROVENANCE = (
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

TRADEMARK_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("Black Pro-Mist", re.compile(r"black\s+pro[\s-]?mist", re.IGNORECASE)),
    ("Pro-Mist", re.compile(r"pro[\s-]?mist", re.IGNORECASE)),
    ("Glimmerglass", re.compile(r"glimmer\s*glass", re.IGNORECASE)),
    ("Tiffen", re.compile(r"\btiffen\b", re.IGNORECASE)),
    ("fispec", re.compile(r"\bfispec\b", re.IGNORECASE)),
    ("fotufilm", re.compile(r"\bfotufilm\b", re.IGNORECASE)),
)

CINESTILL_RE = re.compile(r"cinestill", re.IGNORECASE)


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _parse_rflm_v4(path: Path) -> dict:
    data = path.read_bytes()
    if len(data) < 28:
        raise ValueError(f"{path.name}: file too short ({len(data)} bytes)")
    magic, version, n_stocks, n_luts, n_prints, lut_size, pack_flags = struct.unpack_from("<4s6I", data, 0)
    if magic != b"RFLM" or version != 4:
        raise ValueError(f"{path.name}: expected RFLM v4 header, got {magic!r} v{version}")
    offset = 28
    stocks = []
    for _ in range(n_stocks):
        if offset + 188 > len(data):
            raise ValueError(f"{path.name}: truncated stock table")
        n_b, d_b, sys_b, prn_b, lut_idx, flags, base_ev, native_iso, grain_factor, hal_amt, hal_amb = struct.unpack_from(
            "<48s48s32s32sII5f", data, offset
        )
        offset += 188
        stocks.append({
            "stock": n_b.split(b"\x00", 1)[0].decode("utf-8"),
            "display_name": d_b.split(b"\x00", 1)[0].decode("utf-8"),
            "system": sys_b.split(b"\x00", 1)[0].decode("utf-8"),
            "default_print": prn_b.split(b"\x00", 1)[0].decode("utf-8"),
            "lut_index": lut_idx,
            "flags": flags,
            "base_ev": base_ev,
            "native_iso": native_iso,
            "grain_factor": grain_factor,
            "hal_default_amount": hal_amt,
            "hal_default_amber": hal_amb,
        })
    lut_bytes = lut_size * lut_size * lut_size * 3 * 2
    offset += n_luts * lut_bytes
    print_lut_size = 65 if (pack_flags & 4) else lut_size
    print_lut_bytes = print_lut_size * print_lut_size * print_lut_size * 3 * 2
    prints = []
    for _ in range(n_prints):
        if offset + 32 + print_lut_bytes > len(data):
            raise ValueError(f"{path.name}: truncated print table")
        pid = struct.unpack_from("<32s", data, offset)[0].split(b"\x00", 1)[0].decode("utf-8")
        prints.append(pid)
        offset += 32 + print_lut_bytes

    if (pack_flags & 2) == 0 or offset + 24 > len(data):
        raise ValueError(f"{path.name}: missing EXT1 spatial/grain extension block")
    emagic, ever, uv_grid_n, uv_table_count, uv_scale_max, grain_anchor = struct.unpack_from("<4s3I2f", data, offset)
    if emagic != b"EXT1" or ever != 1:
        raise ValueError(f"{path.name}: expected EXT1 v1 header, got {emagic!r} v{ever}")

    return {
        "bytes": len(data),
        "n_stocks": n_stocks,
        "n_luts": n_luts,
        "n_prints": n_prints,
        "lut_size": lut_size,
        "print_lut_size": print_lut_size,
        "pack_flags": pack_flags,
        "uv_grid_n": uv_grid_n,
        "uv_table_count": uv_table_count,
        "uv_scale_max": uv_scale_max,
        "grain_physical_anchor_48um": grain_anchor,
        "stocks": stocks,
        "prints": prints,
    }


def _parse_ropt_v3(path: Path) -> list[dict]:
    data = path.read_bytes()
    if len(data) < 16:
        raise ValueError(f"{path.name}: file too short ({len(data)} bytes)")
    magic, version, count, _reserved = struct.unpack_from("<4s3I", data, 0)
    if magic != b"ROPT" or version != 3:
        raise ValueError(f"{path.name}: expected ROPT v3 header, got {magic!r} v{version}")
    expected_len = 16 + count * 152
    if len(data) != expected_len:
        raise ValueError(f"{path.name}: size {len(data)} != expected {expected_len} for {count} presets")
    offset = 16
    presets = []
    for _ in range(count):
        fam_b, pre_b, scale_count, packed_flags = struct.unpack_from("<48s32sII", data, offset)
        offset += 88
        sigmas = struct.unpack_from("<4f", data, offset)
        offset += 16
        weights = [struct.unpack_from("<3f", data, offset + 12 * k) for k in range(4)]
        offset += 48
        if scale_count != 4:
            raise ValueError(f"{path.name}: unexpected scale_count {scale_count}")
        for ch in range(3):
            total_scatter = sum(weights[k][ch] for k in range(4))
            if total_scatter > 0.90:
                raise ValueError(f"{path.name}: scatter energy {total_scatter:.4f} > 0.90")
        presets.append({
            "family": fam_b.split(b"\x00", 1)[0].decode("utf-8"),
            "preset": pre_b.split(b"\x00", 1)[0].decode("utf-8"),
            "sigmas": sigmas,
            "weights": weights,
            "packed_flags": packed_flags,
        })
    return presets


def audit_a6_assets(repo_root: Path = ROOT) -> list[str]:
    repo_root = Path(repo_root).resolve()
    errors: list[str] = []
    assets_dir = repo_root / "Shared/AnalogAssets"
    if not assets_dir.is_dir():
        return ["Missing Shared/AnalogAssets directory"]

    actual_names = {p.name for p in assets_dir.iterdir() if not p.name.startswith(".")}
    unexpected = sorted(actual_names - ALLOWED_ANALOG_ASSET_FILES)
    missing = sorted(ALLOWED_ANALOG_ASSET_FILES - actual_names)
    if unexpected:
        errors.append(f"Unexpected file(s) in Shared/AnalogAssets: {unexpected}")
    if missing:
        errors.append(f"Missing file(s) in Shared/AnalogAssets: {missing}")
    if errors:
        return errors

    for fname in sorted(ALLOWED_ANALOG_ASSET_FILES):
        fpath = assets_dir / fname
        digest = _sha256(fpath)
        if digest in BANNED_ASSET_SHA256S:
            errors.append(f"Shared/AnalogAssets/{fname} matches banned legacy hash ({BANNED_ASSET_SHA256S[digest]})")

    film_pack = assets_dir / "film_pack_v4.rfilm"
    diffusion_pack = assets_dir / "diffusion_catalog.roptics"
    pack_manifest_path = assets_dir / "pack_manifest.json"
    diff_manifest_path = assets_dir / "diffusion_manifest.json"

    pack_manifest = json.loads(pack_manifest_path.read_text(encoding="utf-8"))
    diff_manifest = json.loads(diff_manifest_path.read_text(encoding="utf-8"))

    # 1. Exact byte size & SHA-256 verification
    if film_pack.stat().st_size != EXPECTED_FILM_PACK_BYTES:
        errors.append(
            f"film_pack_v4.rfilm byte size {film_pack.stat().st_size} != expected {EXPECTED_FILM_PACK_BYTES}"
        )
    if pack_manifest.get("bytes") != EXPECTED_FILM_PACK_BYTES:
        errors.append(
            f"pack_manifest.json bytes {pack_manifest.get('bytes')} != expected {EXPECTED_FILM_PACK_BYTES}"
        )
    film_sha = _sha256(film_pack)
    if film_sha != APPROVED_FILM_PACK_SHA256:
        errors.append(f"film_pack_v4.rfilm SHA-256 {film_sha} != approved {APPROVED_FILM_PACK_SHA256}")

    if diffusion_pack.stat().st_size != EXPECTED_DIFFUSION_BYTES:
        errors.append(
            f"diffusion_catalog.roptics byte size {diffusion_pack.stat().st_size} != expected {EXPECTED_DIFFUSION_BYTES}"
        )
    diff_sha = _sha256(diffusion_pack)
    if diff_sha != APPROVED_DIFFUSION_SHA256:
        errors.append(f"diffusion_catalog.roptics SHA-256 {diff_sha} != approved {APPROVED_DIFFUSION_SHA256}")

    # 2. Binary header & content parity
    try:
        rflm = _parse_rflm_v4(film_pack)
        expected_meta = {
            "n_stocks": 20,
            "n_luts": 20,
            "n_prints": 10,
            "lut_size": 33,
            "print_lut_size": 65,
            "pack_flags": 7,
            "uv_grid_n": 192,
            "uv_table_count": 20,
        }
        for key, exp in expected_meta.items():
            if rflm[key] != exp:
                errors.append(f"film_pack_v4.rfilm {key}={rflm[key]} != {exp}")
        if abs(rflm["uv_scale_max"] - 32.0) > 1e-4:
            errors.append(f"film_pack_v4.rfilm uv_scale_max={rflm['uv_scale_max']} != 32.0")
        if abs(rflm["grain_physical_anchor_48um"] - 0.00705) > 1e-6:
            errors.append(
                f"film_pack_v4.rfilm grain_physical_anchor_48um={rflm['grain_physical_anchor_48um']} != 0.00705"
            )
    except ValueError as exc:
        errors.append(str(exc))
        rflm = None

    try:
        ropt_presets = _parse_ropt_v3(diffusion_pack)
        if len(ropt_presets) != 22:
            errors.append(f"diffusion_catalog.roptics preset count {len(ropt_presets)} != 22")
        families = tuple(dict.fromkeys(p["family"] for p in ropt_presets))
        if families != EXPECTED_DIFFUSION_FAMILIES:
            errors.append(f"diffusion_catalog.roptics families {families} != {EXPECTED_DIFFUSION_FAMILIES}")
    except ValueError as exc:
        errors.append(str(exc))
        ropt_presets = None

    if ropt_presets is not None:
        manifest_presets = diff_manifest.get("presets", [])
        if diff_manifest.get("format") != "ROPT" or diff_manifest.get("version") != 3:
            errors.append("diffusion_manifest.json must declare format ROPT v3")
        if len(manifest_presets) != len(ropt_presets):
            errors.append("diffusion_manifest.json preset count mismatches diffusion_catalog.roptics")
        else:
            for bin_p, man_p in zip(ropt_presets, manifest_presets):
                if (bin_p["family"], bin_p["preset"]) != (man_p.get("family"), man_p.get("preset")):
                    errors.append(
                        f"diffusion_manifest.json mismatch: {(man_p.get('family'), man_p.get('preset'))} != {(bin_p['family'], bin_p['preset'])}"
                    )

    if rflm is not None:
        man_stocks = pack_manifest.get("stocks", [])
        man_prints = pack_manifest.get("prints", [])
        if len(man_stocks) != len(rflm["stocks"]) or len(man_prints) != len(rflm["prints"]):
            errors.append("pack_manifest.json stock/print counts mismatch film_pack_v4.rfilm")
        else:
            for bin_s, man_s in zip(rflm["stocks"], man_stocks):
                if bin_s["stock"] != man_s.get("stock") or bin_s["display_name"] != man_s.get("display_name"):
                    errors.append(
                        f"Stock table mismatch: binary={(bin_s['stock'], bin_s['display_name'])} manifest={(man_s.get('stock'), man_s.get('display_name'))}"
                    )
            for bin_p, man_p in zip(rflm["prints"], man_prints):
                if bin_p != man_p.get("print_id"):
                    errors.append(f"Print table mismatch: binary={bin_p} manifest={man_p.get('print_id')}")

    # 3. Manifest -> tools/film-data/{sources.json, engine_constants.json, data/} provenance traceability
    sources_path = repo_root / "tools/film-data/sources.json"
    constants_path = repo_root / "tools/film-data/engine_constants.json"
    data_dir = repo_root / "tools/film-data/data"
    if not sources_path.is_file() or not constants_path.is_file():
        errors.append("Missing tools/film-data/sources.json or engine_constants.json")
    else:
        sources_data = json.loads(sources_path.read_text(encoding="utf-8"))
        docs = sources_data.get("documents", [])
        material_to_docs: dict[str, list[dict]] = {}
        for doc in docs:
            doc_blob = " ".join(str(doc.get(k, "")) for k in ("id", "publisher", "document_number", "title", "url")).lower()
            for forbidden in FORBIDDEN_SOURCES_IN_PROVENANCE:
                if forbidden in doc_blob:
                    errors.append(f"sources.json doc {doc.get('id')} references forbidden source {forbidden!r}")
            for mat in doc.get("used_for", []):
                material_to_docs.setdefault(mat, []).append(doc)

        for required_doc_id in (
            "rawtoaces-training-spectra-2017",
            "luce-develop-iso5-3-status-am",
            "cie-ds-xvudnb9b",
            "cie-ds-hjfjmt59",
            "cie-ds-8jsxjrsn",
            "cie-ds-w7zunnny",
        ):
            if not any(d.get("id") == required_doc_id for d in docs):
                errors.append(f"sources.json missing required standard/secondary attribution doc: {required_doc_id}")

        for entry_kind, entries in (("stock", pack_manifest.get("stocks", [])), ("print", pack_manifest.get("prints", []))):
            for item in entries:
                mat_id = item.get("source_material")
                item_id = item.get("stock") or item.get("print_id")
                if not mat_id or mat_id not in material_to_docs:
                    errors.append(f"pack_manifest.json {entry_kind} {item_id!r} source_material {mat_id!r} not in sources.json")
                elif data_dir.is_dir() and not (data_dir / f"{mat_id}.json").is_file():
                    errors.append(f"pack_manifest.json {entry_kind} {item_id!r} missing digitized data file {mat_id}.json")

        constants_data = json.loads(constants_path.read_text(encoding="utf-8"))
        constants_by_id = {c.get("id"): c for c in constants_data.get("constants", []) if isinstance(c, dict)}
        for req_const in (
            "acescct_log_transform",
            "diffusion_clip_start",
            "diffusion_sigma_factor",
            "diffusion_scatter_knees",
            "grain_neutral_iso_ref",
            "a3_negative_scan_spectral_cineon",
            "a2_emulsion_halation_mm",
            "a2_mtf_and_dir_spatial",
            "a2_raw_shooting_wb_metamerism",
            "a2_uv_chromaticity_and_print_lut",
        ):
            c = constants_by_id.get(req_const)
            if c is None:
                errors.append(f"engine_constants.json missing required constant {req_const!r}")
            elif c.get("classification") not in ("public-standard", "calibrated"):
                errors.append(f"engine_constants.json {req_const!r} has non-final classification {c.get('classification')!r}")

    # 4. Zero trademark & forbidden identifier scan across manifests, binary strings, and Shared/strings/**
    def scan_text_for_trademarks(label: str, text: str, forbid_cinestill: bool) -> None:
        for tm_label, pat in TRADEMARK_PATTERNS:
            if pat.search(text):
                errors.append(f"Forbidden trademark/token {tm_label!r} found in {label}")
        if forbid_cinestill and CINESTILL_RE.search(text):
            errors.append(f"Forbidden manufacturer trademark 'CineStill' exposed in {label}")

    scan_text_for_trademarks("diffusion_manifest.json", diff_manifest_path.read_text(encoding="utf-8"), forbid_cinestill=True)
    for stock in pack_manifest.get("stocks", []):
        sid = stock.get("stock", "")
        dname = stock.get("display_name", "")
        scan_text_for_trademarks(f"pack_manifest.json display_name({sid})", dname, forbid_cinestill=True)
        if sid in EXPECTED_HALATION_FREE_DISPLAY_NAMES and dname != EXPECTED_HALATION_FREE_DISPLAY_NAMES[sid]:
            errors.append(
                f"pack_manifest.json {sid} display_name={dname!r} != expected {EXPECTED_HALATION_FREE_DISPLAY_NAMES[sid]!r}"
            )
    if rflm is not None:
        for bin_s in rflm["stocks"]:
            scan_text_for_trademarks(
                f"film_pack_v4.rfilm display_name({bin_s['stock']})",
                bin_s["display_name"],
                forbid_cinestill=True,
            )
    if ropt_presets is not None:
        for bin_p in ropt_presets:
            scan_text_for_trademarks(
                f"diffusion_catalog.roptics({bin_p['family']}/{bin_p['preset']})",
                f"{bin_p['family']} {bin_p['preset']}",
                forbid_cinestill=True,
            )

    strings_dir = repo_root / "Shared/strings"
    if strings_dir.is_dir():
        common_path = strings_dir / "common/catalog.json"
        if common_path.is_file():
            common_data = json.loads(common_path.read_text(encoding="utf-8"))
            for src_key, lang_map in common_data.items():
                scan_text_for_trademarks(f"Shared/strings/common/catalog.json[{src_key!r}]", src_key, forbid_cinestill=True)
                if isinstance(lang_map, dict):
                    for lang, val in lang_map.items():
                        scan_text_for_trademarks(
                            f"Shared/strings/common/catalog.json[{src_key!r}][{lang}]",
                            str(val),
                            forbid_cinestill=True,
                        )
        platforms_dir = strings_dir / "platforms"
        if platforms_dir.is_dir():
            for spath in sorted(platforms_dir.glob("*.json")):
                rel_s = spath.relative_to(repo_root).as_posix()
                pdata = json.loads(spath.read_text(encoding="utf-8"))
                for entry_key, entry_val in pdata.get("entries", {}).items():
                    if spath.name != "android.json":
                        scan_text_for_trademarks(f"{rel_s}:entries[{entry_key!r}]", entry_key, forbid_cinestill=True)
                    if isinstance(entry_val, dict):
                        scan_text_for_trademarks(
                            f"{rel_s}:entries[{entry_key!r}].source",
                            str(entry_val.get("source", "")),
                            forbid_cinestill=True,
                        )
                for src_key, lang_map in pdata.get("unique", {}).items():
                    scan_text_for_trademarks(f"{rel_s}:unique[{src_key!r}]", src_key, forbid_cinestill=True)
                    if isinstance(lang_map, dict):
                        for lang, val in lang_map.items():
                            scan_text_for_trademarks(f"{rel_s}:unique[{src_key!r}][{lang}]", str(val), forbid_cinestill=True)
                for src_key, ov_obj in pdata.get("overrides", {}).items():
                    scan_text_for_trademarks(f"{rel_s}:overrides[{src_key!r}]", src_key, forbid_cinestill=True)
                    if isinstance(ov_obj, dict) and isinstance(ov_obj.get("values"), dict):
                        for lang, val in ov_obj["values"].items():
                            scan_text_for_trademarks(f"{rel_s}:overrides[{src_key!r}][{lang}]", str(val), forbid_cinestill=True)

    return errors


class A6LicenseAuditTests(unittest.TestCase):
    def test_committed_a6_assets_and_strings_pass_audit(self) -> None:
        errors = audit_a6_assets(ROOT)
        self.assertEqual(errors, [], "A6 provenance/license audit failures:\n  - " + "\n  - ".join(errors))

    def test_negative_audit_catches_tampered_size_trademark_and_banned_hash(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-a6-audit-") as tmp:
            root = Path(tmp)
            shutil.copytree(ROOT / "Shared/AnalogAssets", root / "Shared/AnalogAssets")
            shutil.copytree(ROOT / "tools/film-data", root / "tools/film-data")
            shutil.copytree(ROOT / "Shared/strings", root / "Shared/strings")
            self.assertEqual(audit_a6_assets(root), [])

            # 1) Tampered display_name with CineStill trademark in pack_manifest.json
            man_path = root / "Shared/AnalogAssets/pack_manifest.json"
            orig_man = man_path.read_text(encoding="utf-8")
            man_path.write_text(orig_man.replace("800T Halation-Free", "CineStill 800T"), encoding="utf-8")
            errs = audit_a6_assets(root)
            self.assertTrue(any("CineStill" in e for e in errs), errs)
            man_path.write_text(orig_man, encoding="utf-8")

            # 2) Tampered Shared/strings with Pro-Mist trademark
            common_str = root / "Shared/strings/common/catalog.json"
            orig_str = common_str.read_text(encoding="utf-8")
            common_str.write_text(orig_str.replace("物理柔光镜", "Black Pro-Mist"), encoding="utf-8")
            errs = audit_a6_assets(root)
            self.assertTrue(any("Pro-Mist" in e for e in errs), errs)
            common_str.write_text(orig_str, encoding="utf-8")

            # 3) Tampered binary size / checksum
            pack_path = root / "Shared/AnalogAssets/film_pack_v4.rfilm"
            orig_bytes = pack_path.read_bytes()
            pack_path.write_bytes(orig_bytes + b"\x00")
            errs = audit_a6_assets(root)
            self.assertTrue(any("byte size" in e for e in errs), errs)
            pack_path.write_bytes(orig_bytes)

            # 4) Banned legacy hash
            (root / "Shared/AnalogAssets/extra.bin").write_bytes(b"banned")
            errs = audit_a6_assets(root)
            self.assertTrue(any("Unexpected file" in e for e in errs), errs)


if __name__ == "__main__":
    failures = audit_a6_assets(ROOT)
    if failures:
        for item in failures:
            print(f"[FAIL] {item}")
        raise SystemExit(1)
    print("test_a6_license_audit: ALL PASSED")
