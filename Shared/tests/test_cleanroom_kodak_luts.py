"""Unit, sensitometric physics, and contract tests for clean-room Kodak 33^3 LUTs."""

import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

import numpy as np


ROOT = Path(__file__).resolve().parents[2]
GEN_PATH = ROOT / "scripts/luts/generate-cleanroom-kodak-luts.py"
AUDIT_PATH = ROOT / "scripts/luts/audit-lut-sources.py"

_gen_spec = importlib.util.spec_from_file_location("cleanroom_kodak", GEN_PATH)
GEN = importlib.util.module_from_spec(_gen_spec)
_gen_spec.loader.exec_module(GEN)

_audit_spec = importlib.util.spec_from_file_location("lut_audit", AUDIT_PATH)
AUDIT = importlib.util.module_from_spec(_audit_spec)
_audit_spec.loader.exec_module(AUDIT)


def _display_luma(srgb: np.ndarray) -> np.ndarray:
    return GEN.srgb_decode(srgb) @ GEN.REC709_LUMA


def _mean_patch_chroma(spec, patches: np.ndarray) -> float:
    out_srgb = GEN.evaluate_stock(spec, patches)
    lab = GEN.linear_to_oklab(GEN.srgb_decode(out_srgb))
    return float(np.mean(np.hypot(lab[..., 1], lab[..., 2])))


class CleanRoomKodakLutTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tables: dict[str, np.ndarray] = {}
        cls.payloads: dict[str, bytes] = {}
        for spec in GEN.KODAK_STOCKS:
            payload, table = GEN.format_cube_bytes(spec, size=33)
            cls.payloads[spec.id] = payload
            cls.tables[spec.id] = table

    def test_neutral_sensitometric_baseline_is_exact_identity(self) -> None:
        neutral_spec = GEN.KodakStockSpec(
            id="neutral_probe",
            name="Neutral Probe",
            artwork_name="none",
            family="test",
            datasheet_ref="identity",
            summary="identity verification",
            s_contrast=0.0,
            s_pivot=0.47,
            mid_power=1.0,
            dmax_floor=0.0,
            dmin_ceil=1.0,
            layer_mix=1.0,
            overall_chroma=1.0,
        )
        gray = np.repeat(np.linspace(0.0, 1.0, 129)[:, None], 3, axis=1)
        np.testing.assert_allclose(GEN.evaluate_stock(neutral_spec, gray), gray, atol=1e-7)

    def test_all_23_stocks_pass_format_audit_and_discretization_gates(self) -> None:
        self.assertEqual(len(GEN.KODAK_STOCKS), 23)
        self.assertEqual(len({s.id for s in GEN.KODAK_STOCKS}), 23)
        self.assertEqual(len({s.name for s in GEN.KODAK_STOCKS}), 23)
        self.assertEqual(GEN.STOCKS_BY_ID["RawLab_look_ektar_100_sRGB_v1"].name, "Kodak Ektar 100")

        with tempfile.TemporaryDirectory(prefix="rawlab-kodak-ut-") as tmp:
            out_dir = Path(tmp)
            reports = GEN.generate_all(out_dir)
            self.assertEqual(len(reports), 23)
            self.assertEqual(GEN.check_existing(out_dir), [])

            # Re-running without --force must refuse overwriting.
            with self.assertRaises(FileExistsError):
                GEN.generate_all(out_dir, force=False)

            # Run full shlex CUBE parser audit on representative families; check all 23 reports & headers.
            representative_ids = {
                "RawLab_look_2383_sRGB_v1",
                "RawLab_look_portra_400_sRGB_v1",
                "RawLab_look_ektachrome_100_vs_sRGB_v1",
                "RawLab_look_hie_sRGB_v1",
            }
            self.assertEqual(len({r["sha256"] for r in reports}), 23)
            for report in reports:
                with self.subTest(look=report["id"]):
                    cube_path = out_dir / report["fileName"]
                    header_head = cube_path.read_bytes()[:512].decode("utf-8")
                    self.assertIn("#Gamma:sRGB to sRGB\n", header_head)
                    self.assertIn("#Gamut:ITU-R BT.709 to ITU-R BT.709\n", header_head)
                    self.assertIn("LUT_3D_SIZE 33\n", header_head)
                    self.assertEqual(report["size"], 33)
                    self.assertEqual(report["license"], "GPL-3.0-only")
                    self.assertLessEqual(report["discretizationError"]["max"], 0.030)
                    self.assertLessEqual(report["discretizationError"]["p99"], 0.008)
                    if report["id"] in representative_ids:
                        entry = AUDIT.inspect(cube_path, out_dir)
                        self.assertEqual(entry["size"], 33)
                        self.assertEqual(entry["rows"], 33 ** 3)
                        self.assertTrue(entry["finite"])
                        self.assertEqual(entry["declarations"].get("Gamma"), "sRGB to sRGB")
                        self.assertEqual(entry["declarations"].get("Gamut"), "ITU-R BT.709 to ITU-R BT.709")
                        self.assertEqual(entry["sha256"], report["sha256"])

    def test_every_stock_has_monotonic_neutral_grayscale_luminance(self) -> None:
        ramp = np.repeat(np.linspace(0.0, 1.0, 257)[:, None], 3, axis=1)
        for spec in GEN.KODAK_STOCKS:
            with self.subTest(look=spec.id):
                sampled = GEN.trilinear_sample(self.tables[spec.id], ramp)
                luma = _display_luma(sampled)
                diffs = np.diff(luma)
                self.assertGreaterEqual(
                    float(diffs.min()),
                    -1e-7,
                    f"Grayscale luminance inversion in {spec.id}: min step {diffs.min()}",
                )
                self.assertLess(float(luma[0]), 0.01)
                # Print/C-41 paper D-min highlight roll-off (sRGB ~0.93..0.98) maps to linear Rec.709 ~0.84..0.95.
                self.assertGreater(float(luma[-1]), 0.84)

    def test_monochrome_and_infrared_stocks_obey_spectral_physics(self) -> None:
        pure_mono_ids = (
            "RawLab_look_tmax_100_sRGB_v1",
            "RawLab_look_tmax_400_sRGB_v1",
            "RawLab_look_tmax_3200_sRGB_v1",
            "RawLab_look_trix_400_sRGB_v1",
            "RawLab_look_hie_sRGB_v1",
        )
        for look_id in pure_mono_ids:
            table = self.tables[look_id]
            with self.subTest(look=look_id):
                np.testing.assert_array_equal(table[..., 0], table[..., 1])
                np.testing.assert_array_equal(table[..., 1], table[..., 2])

        # BW 400 CN is C-41 chromogenic with a subtle warm RA-4 ivory tone in midtones and clean poles.
        bw400cn = GEN.trilinear_sample(
            self.tables["RawLab_look_bw_400_cn_sRGB_v1"],
            np.array([[0.0, 0.0, 0.0], [0.5, 0.5, 0.5], [1.0, 1.0, 1.0]]),
        )
        self.assertGreater(float(bw400cn[1, 0]), float(bw400cn[1, 2]) + 0.008)
        self.assertLess(float(np.ptp(bw400cn[1])), 0.025)
        self.assertLess(float(np.ptp(bw400cn[0])), 0.003)
        self.assertLess(float(np.ptp(bw400cn[2])), 0.003)

        # Kodak HIE Infrared Wood Effect: chlorophyll foliage glows bright, clear blue sky drops dark.
        foliage_and_sky = np.array([[0.26, 0.58, 0.16], [0.16, 0.42, 0.86]])
        hie_out = GEN.evaluate_stock(GEN.STOCKS_BY_ID["RawLab_look_hie_sRGB_v1"], foliage_and_sky)
        tmx_out = GEN.evaluate_stock(GEN.STOCKS_BY_ID["RawLab_look_tmax_100_sRGB_v1"], foliage_and_sky)
        self.assertGreater(float(hie_out[0, 0]), float(tmx_out[0, 0]) + 0.12, "HIE Wood effect must brighten foliage")
        self.assertLess(float(hie_out[1, 0]), float(tmx_out[1, 0]) - 0.12, "HIE red-IR response must darken blue sky")

    def test_sensitometric_family_progressions_and_xpro_signature(self) -> None:
        patches = np.array(
            [
                [0.78, 0.24, 0.22],  # red
                [0.76, 0.56, 0.46],  # skin
                [0.82, 0.74, 0.22],  # yellow
                [0.28, 0.60, 0.26],  # foliage green
                [0.22, 0.62, 0.72],  # cyan
                [0.22, 0.42, 0.78],  # sky blue
            ]
        )
        p160 = GEN.STOCKS_BY_ID["RawLab_look_portra_160_sRGB_v1"]
        p400 = GEN.STOCKS_BY_ID["RawLab_look_portra_400_sRGB_v1"]
        p800 = GEN.STOCKS_BY_ID["RawLab_look_portra_800_sRGB_v1"]
        ektar = GEN.STOCKS_BY_ID["RawLab_look_ektar_100_sRGB_v1"]
        e100gx = GEN.STOCKS_BY_ID["RawLab_look_e100_gx_sRGB_v1"]
        e100vs = GEN.STOCKS_BY_ID["RawLab_look_ektachrome_100_vs_sRGB_v1"]
        ec200 = GEN.STOCKS_BY_ID["RawLab_look_elite_chrome_200_sRGB_v1"]
        extra100 = GEN.STOCKS_BY_ID["RawLab_look_elite_extracolor_100_sRGB_v1"]
        k2383 = GEN.STOCKS_BY_ID["RawLab_look_2383_sRGB_v1"]
        k2393 = GEN.STOCKS_BY_ID["RawLab_look_2393_sRGB_v1"]
        kr64 = GEN.STOCKS_BY_ID["RawLab_look_kodachrome_64_sRGB_v1"]

        # Chroma ordering across negative & reversal families.
        self.assertLess(_mean_patch_chroma(p160, patches), _mean_patch_chroma(p400, patches))
        self.assertLess(_mean_patch_chroma(p400, patches), _mean_patch_chroma(ektar, patches))
        self.assertLess(_mean_patch_chroma(e100gx, patches), _mean_patch_chroma(e100vs, patches))
        self.assertLess(_mean_patch_chroma(ec200, patches), _mean_patch_chroma(extra100, patches))
        self.assertLess(_mean_patch_chroma(k2383, patches), _mean_patch_chroma(k2393, patches))

        # Midtone contrast ordering on neutral gray [0.28, 0.72].
        def mid_span(spec) -> float:
            out = GEN.evaluate_stock(spec, np.array([[0.28, 0.28, 0.28], [0.72, 0.72, 0.72]]))
            y = _display_luma(out)
            return float(y[1] - y[0])

        self.assertLess(mid_span(p160), mid_span(p400))
        self.assertLess(mid_span(p400), mid_span(ektar))
        self.assertLess(mid_span(p400), mid_span(e100vs))
        self.assertLess(mid_span(e100gx), mid_span(e100vs))
        self.assertLess(mid_span(k2383), mid_span(k2393))

        # Deep shadow D-max & ISO base-fog floor progressions.
        dark = np.array([[0.0, 0.0, 0.0], [0.06, 0.06, 0.06]])
        self.assertLess(
            float(_display_luma(GEN.evaluate_stock(k2393, dark))[1]),
            float(_display_luma(GEN.evaluate_stock(k2383, dark))[1]),
        )
        self.assertLess(
            float(_display_luma(GEN.evaluate_stock(p160, dark))[0]),
            float(_display_luma(GEN.evaluate_stock(p800, dark))[0]),
        )
        tmx100 = GEN.STOCKS_BY_ID["RawLab_look_tmax_100_sRGB_v1"]
        tmy400 = GEN.STOCKS_BY_ID["RawLab_look_tmax_400_sRGB_v1"]
        tmz3200 = GEN.STOCKS_BY_ID["RawLab_look_tmax_3200_sRGB_v1"]
        self.assertLess(
            float(_display_luma(GEN.evaluate_stock(tmx100, dark))[0]),
            float(_display_luma(GEN.evaluate_stock(tmy400, dark))[0]),
        )
        self.assertLess(
            float(_display_luma(GEN.evaluate_stock(tmy400, dark))[0]),
            float(_display_luma(GEN.evaluate_stock(tmz3200, dark))[0]),
        )

        # Kodachrome K-14 has more restrained earthy foliage chroma than Ektachrome 100 VS,
        # and shifts blue skies toward steel-cerulean cyan-blue rather than royal-violet.
        foliage = patches[3:4]
        self.assertLess(_mean_patch_chroma(kr64, foliage), _mean_patch_chroma(e100vs, foliage) - 0.02)
        sky = patches[5:6]
        sky_in_lab = GEN.linear_to_oklab(GEN.srgb_decode(sky))[0]
        sky_kr_lab = GEN.linear_to_oklab(GEN.srgb_decode(GEN.evaluate_stock(kr64, sky)))[0]
        sky_in_hue = float(np.rad2deg(np.arctan2(sky_in_lab[2], sky_in_lab[1])) % 360.0)
        sky_kr_hue = float(np.rad2deg(np.arctan2(sky_kr_lab[2], sky_kr_lab[1])) % 360.0)
        self.assertLess(sky_kr_hue, sky_in_hue - 2.0)

        # Portra characteristic subtle film color-cast crossover:
        # cool cyan-slate/indigo matte shadow fog (B > R) -> celadon-cream midtone (G >= R > B) -> warm ivory highlight (R, G > B).
        p400_gray = GEN.evaluate_stock(p400, np.array([[0.0, 0.0, 0.0], [0.62, 0.62, 0.62], [0.95, 0.95, 0.95]]))
        self.assertGreater(float(p400_gray[0, 2]), float(p400_gray[0, 0]) + 0.008)
        self.assertGreater(float(p400_gray[1, 1]), float(p400_gray[1, 2]) + 0.010)
        self.assertGreater(float(p400_gray[2, 0]), float(p400_gray[2, 2]) + 0.012)

        # Ektar 100 (calibrated to 120 medium-format scans & analog color bias) deepens sky & foliage chroma
        # above Portra 400 while restraining orange-yellow skin chroma, imparting 120 Ektar's subtle Prussian-cyan
        # bluish shadow tint (B > G > R in shadows), and rolling highlights into warm film ivory.
        skin = patches[1:2]
        self.assertGreater(_mean_patch_chroma(ektar, sky), _mean_patch_chroma(p400, sky) + 0.012)
        self.assertGreater(_mean_patch_chroma(ektar, foliage), _mean_patch_chroma(p400, foliage) + 0.012)
        skin_in_lab = GEN.linear_to_oklab(GEN.srgb_decode(skin))[0]
        skin_ek_lab = GEN.linear_to_oklab(GEN.srgb_decode(GEN.evaluate_stock(ektar, skin)))[0]
        skin_hue_delta = abs(float(np.rad2deg(np.angle(np.exp(1j * (
            np.arctan2(skin_ek_lab[2], skin_ek_lab[1]) - np.arctan2(skin_in_lab[2], skin_in_lab[1])
        ))))))
        self.assertLess(skin_hue_delta, 7.5)
        ektar_gray = GEN.evaluate_stock(
            ektar,
            np.array([[0.12, 0.12, 0.12], [0.55, 0.55, 0.55], [0.95, 0.95, 0.95]]),
        )
        self.assertGreater(float(ektar_gray[0, 2]), float(ektar_gray[0, 0]) + 0.010)
        self.assertGreater(float(ektar_gray[1, 1]), float(ektar_gray[1, 0]) + 0.015)
        self.assertGreater(float(ektar_gray[2, 1]), float(ektar_gray[2, 2]) + 0.008)
        self.assertLess(float(ektar_gray[2].max()), 0.97)

        # Kodak Elite 100 XPRO cross-process: indigo-teal shadows (B > G > R) and warm golden-apricot highlights (R >= G > B).
        xpro = GEN.evaluate_stock(
            GEN.STOCKS_BY_ID["RawLab_look_elite_100_xpro_sRGB_v1"],
            np.array([[0.18, 0.18, 0.18], [0.85, 0.85, 0.85]]),
        )
        self.assertGreater(float(xpro[0, 2]), float(xpro[0, 1]))
        self.assertGreater(float(xpro[0, 1]), float(xpro[0, 0]) + 0.012)
        self.assertGreaterEqual(float(xpro[1, 0]), float(xpro[1, 1]))
        self.assertGreater(float(xpro[1, 1]), float(xpro[1, 2]) + 0.020)

    def test_all_23_tables_are_pairwise_distinct_and_match_bundled_catalog(self) -> None:
        ids = [s.id for s in GEN.KODAK_STOCKS]
        for i in range(len(ids)):
            for j in range(i + 1, len(ids)):
                diff = np.abs(self.tables[ids[i]] - self.tables[ids[j]])
                rms = float(np.sqrt(np.mean(diff * diff)))
                self.assertGreater(
                    rms,
                    0.004,
                    f"Tables {ids[i]} and {ids[j]} are too close (rms={rms:.6f})",
                )

        folder = ROOT / "Shared/BundledLooks"
        catalog_path = folder / "catalog.json"
        report_path = ROOT / "docs/luts/cleanroom-kodak-report.json"
        catalog = {entry["id"]: entry for entry in json.loads(catalog_path.read_text(encoding="utf-8"))}
        reports = {entry["id"]: entry for entry in json.loads(report_path.read_text(encoding="utf-8"))}
        self.assertEqual(GEN.check_existing(folder), [])
        for spec in GEN.KODAK_STOCKS:
            with self.subTest(look=spec.id):
                self.assertIn(spec.id, catalog)
                self.assertIn(spec.id, reports)
                entry = catalog[spec.id]
                self.assertEqual(entry["name"], spec.name)
                self.assertEqual(entry["license"], "GPL-3.0-only")
                self.assertEqual(entry["source"], "Shared/generate-cleanroom-kodak-luts.py")
                self.assertEqual(entry["sha256"], reports[spec.id]["sha256"])
                cube_path = folder / entry["fileName"]
                self.assertTrue(
                    cube_path.is_file(),
                    f"Missing externalized LUT {cube_path}; run 'python3 scripts/assets/prepare.py --group luts'",
                )
                self.assertEqual(hashlib.sha256(cube_path.read_bytes()).hexdigest(), entry["sha256"])

    def test_check_existing_tolerates_cross_arch_1ulp_decimal_rounding_and_rejects_drift(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-kodak-tol-") as tmp:
            out_dir = Path(tmp)
            GEN.generate_all(out_dir)
            target = out_dir / "RawLab_look_portra_160_sRGB_v1.cube"
            original = target.read_text(encoding="utf-8")
            token = "0.25901156" if "0.25901156" in original else "0.25901155"
            flipped = "0.25901155" if token == "0.25901156" else "0.25901156"
            self.assertIn(f"0.71812160 {token} 0.08980057", original)

            # 1e-8 midpoint flip (.55 on glibc x86_64 <-> .56 on libm arm64) must pass.
            target.write_text(original.replace(token, flipped, 1), encoding="utf-8")
            self.assertEqual(GEN.check_existing(out_dir), [])

            # >=3e-8 value drift must fail check_existing.
            target.write_text(original.replace(token, "0.25901159", 1), encoding="utf-8")
            problems = GEN.check_existing(out_dir)
            self.assertEqual(len(problems), 1)
            self.assertIn("Table drift in RawLab_look_portra_160_sRGB_v1.cube", problems[0])

            # CRLF line-ending drift must fail check_existing.
            target.write_bytes(original.replace("\n", "\r\n").encode("utf-8"))
            crlf_problems = GEN.check_existing(out_dir)
            self.assertEqual(len(crlf_problems), 1)
            self.assertIn("LF line endings", crlf_problems[0])

            # Header drift must fail check_existing even when float table is untouched.
            target.write_text(original.replace("#Gamma:sRGB to sRGB", "#Gamma:2.2 to 2.2", 1), encoding="utf-8")
            header_problems = GEN.check_existing(out_dir)
            self.assertEqual(len(header_problems), 1)
            self.assertIn("Header drift in RawLab_look_portra_160_sRGB_v1.cube", header_problems[0])


if __name__ == "__main__":
    unittest.main()
