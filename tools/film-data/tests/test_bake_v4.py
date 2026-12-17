import tempfile
import unittest
from pathlib import Path

import numpy as np

from film_data import DATA_DIR
from film_data.diffusion_bake import (
    ROPT_VERSION,
    DiffusionPresetSpec,
    assert_zero_trademarks,
    bake_diffusion_catalog,
    build_clean_diffusion_presets,
    read_roptics,
    write_roptics_v3,
)
from film_data.pack_v4 import (
    HAL_SIGMA_MM_35MM,
    PACK_FLAG_EXT_SPATIAL_GRAIN,
    PACK_FLAG_PRINT_LINEAR_SRGB,
    PACK_FLAG_PRINT_LUT_65,
    PRINT_LUT_SIZE,
    RFLM_VERSION_V4,
    BakedStockEntry,
    compute_layer_h_halation_ext,
    read_film_pack_v4,
    write_film_pack_v4,
)
from film_data.spectral_model import (
    D_PRINT_MID,
    D_PRINT_SPAN,
    GRAIN_PHYSICAL_ANCHOR_48UM,
    UV_TABLE_SCALE_MAX,
    StockBakeConfig,
    bake_bw_print_lut,
    bake_bw_stock_lut,
    bake_color_negative_stock_lut,
    bake_color_print_lut,
    bake_reversal_lightbox_lut,
    bake_reversal_stock_lut,
    bake_uv_exposure_table,
    compute_grain_ext_from_material,
    compute_mtf_and_dir_from_material,
    compute_scan_ext_from_material,
    load_bw_material,
    load_color_material,
)
from film_data.spectral_prior import ReflectancePriorTable
from film_data.standards import WL_GRID, StandardTables


def make_synthetic_tables() -> StandardTables:
    """Build deterministic in-memory CIE/Status standard tables for cache-free CI tests."""
    wl = WL_GRID.copy()
    # Smooth Gaussian approximation of CIE 1931 2-deg CMFs normalized to D65 Y=100
    xbar = 1.05 * np.exp(-0.5 * ((wl - 595.0) / 38.0) ** 2) + 0.35 * np.exp(-0.5 * ((wl - 445.0) / 22.0) ** 2)
    ybar = 1.00 * np.exp(-0.5 * ((wl - 555.0) / 42.0) ** 2)
    zbar = 1.75 * np.exp(-0.5 * ((wl - 445.0) / 24.0) ** 2)
    cmf = np.stack([xbar, ybar, zbar], axis=-1)

    d65 = 100.0 + 18.0 * np.exp(-0.5 * ((wl - 460.0) / 70.0) ** 2)
    d65 *= 100.0 / np.sum(d65 * ybar)
    # Match CIE D65 chromaticity (0.3127, 0.3290) -> XYZ ratio [0.95045593, 1.0, 1.08905775]
    xbar *= 0.95045593 * 100.0 / np.sum(d65 * xbar)
    zbar *= 1.08905775 * 100.0 / np.sum(d65 * zbar)
    cmf = np.stack([xbar, ybar, zbar], axis=-1)
    illum_a = 40.0 * np.exp((wl - 380.0) / 260.0)
    illum_a *= 100.0 / np.sum(illum_a * ybar)

    s0 = d65 / np.mean(d65)
    s1 = -0.35 * np.cos((wl - 380.0) / 400.0 * np.pi)
    s2 = 0.12 * np.sin((wl - 380.0) / 400.0 * 2.0 * np.pi)
    daylight_s = np.stack([s0, s1, s2], axis=-1)

    sa_b = np.exp(-0.5 * ((wl - 445.0) / 14.0) ** 2)
    sa_g = np.exp(-0.5 * ((wl - 540.0) / 14.0) ** 2)
    sa_r = np.exp(-0.5 * ((wl - 650.0) / 14.0) ** 2)
    status_a = np.stack([sa_b, sa_g, sa_r], axis=-1)
    status_a /= np.sum(status_a, axis=0, keepdims=True)

    sm_b = np.exp(-0.5 * ((wl - 435.0) / 14.0) ** 2)
    sm_g = np.exp(-0.5 * ((wl - 545.0) / 14.0) ** 2)
    sm_r = np.exp(-0.5 * ((wl - 645.0) / 14.0) ** 2)
    status_m = np.stack([sm_b, sm_g, sm_r], axis=-1)
    status_m /= np.sum(status_m, axis=0, keepdims=True)

    rng = np.random.default_rng(12345)
    spectra = []
    for _ in range(80):
        base = 0.25 + 0.35 * rng.random()
        amp = 0.20 * rng.random()
        center = 420.0 + 300.0 * rng.random()
        width = 45.0 + 70.0 * rng.random()
        spec = np.clip(base + amp * np.exp(-0.5 * ((wl - center) / width) ** 2), 0.02, 0.96)
        spectra.append(spec)
    return StandardTables(
        wl=wl,
        cmf_xyz=cmf,
        illum_d65=d65,
        illum_a=illum_a,
        daylight_s=daylight_s,
        status_a=status_a,
        status_m=status_m,
        training_spectra=np.asarray(spectra, dtype=np.float64),
    )


class BakeV4Tests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tables = make_synthetic_tables()
        cls.prior = ReflectancePriorTable(cls.tables, grid_n=32)

    def test_diffusion_bake_energy_conservation_and_zero_trademarks(self):
        presets = build_clean_diffusion_presets()
        self.assertEqual(len(presets), 22)
        families = {p.family for p in presets}
        self.assertEqual(
            families,
            {
                "Shadow-Retaining Mist",
                "Pure Veil Mist",
                "Sparkle Highlight Veil",
                "Classic Soft Focus",
                "Warm Edge Soft",
            },
        )
        free_presets = [(p.family, p.preset) for p in presets if p.is_free]
        self.assertIn(("Shadow-Retaining Mist", "Light 1/4"), free_presets)

        for p in presets:
            for c in range(3):
                scatter_sum = sum(p.weights[k][c] for k in range(4))
                self.assertGreater(scatter_sum, 0.0)
                self.assertLessEqual(scatter_sum, 0.88)

        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp)
            ropt_path, summary = bake_diffusion_catalog(out_dir)
            self.assertEqual(len(summary), 22)
            ver, loaded = read_roptics(ropt_path)
            self.assertEqual(ver, ROPT_VERSION)
            self.assertEqual(len(loaded), 22)
            self.assertEqual(loaded[1].family, presets[1].family)
            self.assertEqual(loaded[1].preset, presets[1].preset)
            self.assertEqual(loaded[1].is_free, presets[1].is_free)
            for orig, back in zip(presets, loaded):
                for s0, s1 in zip(orig.sigmas, back.sigmas):
                    self.assertAlmostEqual(s0, s1, places=5)

    def test_diffusion_trademark_guard_rejects_banned_names(self):
        with self.assertRaises(ValueError):
            assert_zero_trademarks(["Black Pro-Mist 1/4"])
        with self.assertRaises(ValueError):
            bad = DiffusionPresetSpec(
                family="Glimmerglass",
                preset="1/4",
                sigmas=(1.0, 2.0, 4.0, 8.0),
                weights=((0.02, 0.02, 0.02),) * 4,
            )
            with tempfile.TemporaryDirectory() as tmp:
                write_roptics_v3(Path(tmp) / "bad.roptics", [bad])

    def test_spectral_prior_neutral_gray_accuracy(self):
        gray = np.array([[0.18, 0.18, 0.18]], dtype=np.float64)
        spec = self.prior.reconstruct_rec2020(gray)[0]
        self.assertTrue(np.all(spec >= 0.0))
        self.assertAlmostEqual(float(np.mean(spec)), 0.18, delta=0.01)

    def test_committed_materials_and_inferred_rules_round_trip(self):
        v5207 = load_color_material("kodak-vision3-250d-5207", self.tables, data_dir=DATA_DIR)
        v5219 = load_color_material("kodak-vision3-500t-5219", self.tables, data_dir=DATA_DIR)
        gold = load_color_material(
            "kodak-gold-200", self.tables, data_dir=DATA_DIR, template_dyes=v5207.dyes
        )
        endura = load_color_material("kodak-endura-premier", self.tables, data_dir=DATA_DIR)
        ca = load_color_material(
            "fujifilm-crystal-archive",
            self.tables,
            data_dir=DATA_DIR,
            char_override_from="kodak-endura-premier",
            extra_rules=("crystal_archive_characteristic_inferred_from_endura_premier",),
        )
        self.assertIn("crystal_archive_characteristic_inferred_from_endura_premier", ca.inferred_rules)

        # D1 800T unbacked halation + D2 ColorPlus Option A softer contrast check
        cfg_gold = StockBakeConfig(
            stock_id="Gold 200",
            display_name="Gold 200",
            system="PhotoColor",
            default_print="photocolor_std",
            material_id=gold.material_id,
            native_iso=200.0,
            grain_factor=0.90,
            gamma_scale=1.05,
        )
        cfg_cp = StockBakeConfig(
            stock_id="ColorPlus 200",
            display_name="ColorPlus 200",
            system="PhotoColor",
            default_print="photocolor_std",
            material_id=gold.material_id,
            native_iso=200.0,
            grain_factor=1.02,
            gamma_scale=0.92,
            toe_lift=0.055,
            extra_rules=("d2_option_a_derived_from_kodak_gold_200",),
        )
        cfg_800t = StockBakeConfig(
            stock_id="CineStill 800T",
            display_name="800T Halation-Free",
            system="PhotoColor",
            default_print="photocolor_std",
            material_id=v5219.material_id,
            native_iso=800.0,
            grain_factor=1.15,
            unbacked_halation=True,
            hal_default_amount=1.35,
            hal_default_amber=0.22,
            illuminant_cct=3200.0,
            extra_rules=("d1_derived_from_vision3_500t_5219_remjet_removed",),
        )

        lut_gold, meta_gold = bake_color_negative_stock_lut(
            cfg_gold, gold, self.tables, self.prior, canonical_paper=endura, lut_size=9
        )
        lut_cp, meta_cp = bake_color_negative_stock_lut(
            cfg_cp, gold, self.tables, self.prior, canonical_paper=endura, lut_size=9
        )
        lut_800t, meta_800t = bake_color_negative_stock_lut(
            cfg_800t, v5219, self.tables, self.prior, canonical_paper=endura, lut_size=9
        )
        self.assertIn("d2_option_a_derived_from_kodak_gold_200", meta_cp["inferred_rules"])
        self.assertIn("d1_derived_from_vision3_500t_5219_remjet_removed", meta_800t["inferred_rules"])
        # Softer ColorPlus gamma compresses highlight-to-shadow slope relative to Gold 200
        gold_span = float(np.mean(lut_gold[7, 7, 7] - lut_gold[1, 1, 1]))
        cp_span = float(np.mean(lut_cp[7, 7, 7] - lut_cp[1, 1, 1]))
        self.assertLess(cp_span, gold_span)

        # Print LUT & B&W & Reversal synthetic round-trip
        plut, _ = bake_color_print_lut("photocolor_std", endura, self.tables, v5207, lut_size=9)
        self.assertEqual(plut.shape, (9, 9, 9, 3))

        velvia = load_color_material("fujifilm-velvia-50", self.tables, data_dir=DATA_DIR)
        cfg_rev = StockBakeConfig(
            stock_id="Velvia 50",
            display_name="Velvia 50",
            system="PhotoReversal",
            default_print="reversal_velvia50",
            material_id=velvia.material_id,
            native_iso=50.0,
            grain_factor=0.55,
        )
        rev_lut, rev_meta = bake_reversal_stock_lut(cfg_rev, velvia, self.tables, self.prior, lut_size=9)
        rev_print, _ = bake_reversal_lightbox_lut(
            "reversal_velvia50", velvia, rev_meta["max_dyes_rgb"], self.tables, lut_size=9
        )
        self.assertEqual(rev_lut.shape, (9, 9, 9, 3))
        self.assertEqual(rev_print.shape, (9, 9, 9, 3))

        trix = load_bw_material(
            "kodak-tri-x-400",
            self.tables,
            data_dir=DATA_DIR,
            char_chart_substr="35mm-d76",
            char_curve_label="8_min",
            sens_curve_label="d_1_0_above_fog",
        )
        mg = load_bw_material(
            "ilford-multigrade-fb-classic",
            self.tables,
            data_dir=DATA_DIR,
            char_chart_substr="grades-00-3",
            char_curve_label="grade_2",
        )
        cfg_bw = StockBakeConfig(
            stock_id="Tri-X 400",
            display_name="Tri-X 400",
            system="PhotoBW",
            default_print="photobw_std",
            material_id=trix.material_id,
            native_iso=400.0,
            grain_factor=1.15,
            is_free=True,
        )
        bw_lut, _ = bake_bw_stock_lut(cfg_bw, trix, self.tables, self.prior, lut_size=9)
        bw_print, _ = bake_bw_print_lut("photobw_std", mg, lut_size=9)
        # B&W LUTs must remain strictly achromatic
        self.assertTrue(np.allclose(bw_lut[..., 0], bw_lut[..., 1]))
        self.assertTrue(np.allclose(bw_lut[..., 1], bw_lut[..., 2]))
        self.assertTrue(np.allclose(bw_print[..., 0], bw_print[..., 1]))
        self.assertGreater(D_PRINT_MID / D_PRINT_SPAN, 0.3)

        # Binary v4 pack round-trip
        entries = [
            BakedStockEntry(
                stock_id="Portra 160",
                display_name="Portra 160",
                system="PhotoColor",
                default_print="photocolor_std",
                lut_index=0,
                use_c2c=False,
                is_bw=False,
                is_reversal=False,
                is_free=True,
                unbacked_halation=False,
                since_major=1,
                base_ev=0.0,
                native_iso=160.0,
                grain_factor=0.70,
                hal_default_amount=0.60,
                hal_default_amber=0.26,
            ),
            BakedStockEntry(
                stock_id="CineStill 800T",
                display_name="800T Halation-Free",
                system="PhotoColor",
                default_print="photocolor_std",
                lut_index=1,
                use_c2c=False,
                is_bw=False,
                is_reversal=False,
                is_free=False,
                unbacked_halation=True,
                since_major=1,
                base_ev=0.0,
                native_iso=800.0,
                grain_factor=1.15,
                hal_default_amount=1.35,
                hal_default_amber=0.22,
            ),
            BakedStockEntry(
                stock_id="Tri-X 400",
                display_name="Tri-X 400",
                system="PhotoBW",
                default_print="photobw_std",
                lut_index=2,
                use_c2c=False,
                is_bw=True,
                is_reversal=False,
                is_free=True,
                unbacked_halation=False,
                since_major=1,
                base_ev=0.0,
                native_iso=400.0,
                grain_factor=1.15,
                hal_default_amount=0.40,
                hal_default_amber=0.18,
            ),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            p = write_film_pack_v4(
                Path(tmp) / "test.rfilm",
                entries,
                [lut_gold, lut_800t, bw_lut],
                [("photocolor_std", plut), ("photobw_std", bw_print)],
                lut_size=9,
            )
            loaded = read_film_pack_v4(p)
            self.assertEqual(loaded["version"], RFLM_VERSION_V4)
            self.assertEqual(loaded["pack_flags"], PACK_FLAG_PRINT_LINEAR_SRGB)
            self.assertEqual(len(loaded["stocks"]), 3)
            self.assertEqual(loaded["stocks"][1].stock_id, "CineStill 800T")
            self.assertEqual(loaded["stocks"][1].display_name, "800T Halation-Free")
            self.assertTrue(loaded["stocks"][1].unbacked_halation)
            self.assertAlmostEqual(loaded["stocks"][1].hal_default_amount, 1.35, places=4)
            self.assertTrue(loaded["stocks"][2].is_bw)
            self.assertIn("photocolor_std", loaded["prints"])
            self.assertIn("photobw_std", loaded["prints"])

            with self.assertRaises(ValueError):
                bad_entry = BakedStockEntry(
                    stock_id="CineStill 800T",
                    display_name="CineStill 800T",
                    system="PhotoColor",
                    default_print="photocolor_std",
                    lut_index=0,
                    use_c2c=False,
                    is_bw=False,
                    is_reversal=False,
                    is_free=False,
                    unbacked_halation=True,
                    since_major=1,
                    base_ev=0.0,
                    native_iso=800.0,
                    grain_factor=1.15,
                    hal_default_amount=1.35,
                    hal_default_amber=0.22,
                )
                write_film_pack_v4(
                    Path(tmp) / "bad.rfilm", [bad_entry], [lut_gold], [("photocolor_std", plut)], lut_size=9
                )

    def test_calibrated_spectral_matrices_and_highlight_shoulder(self) -> None:
        endura = load_color_material("kodak-endura-premier", self.tables, data_dir=DATA_DIR)
        v5207 = load_color_material("kodak-vision3-250d-5207", self.tables, data_dir=DATA_DIR)
        prior = ReflectancePriorTable(self.tables)
        cfg_plain = StockBakeConfig(
            stock_id="TestNeg",
            display_name="TestNeg",
            system="PhotoColor",
            default_print="photocolor_std",
            material_id=v5207.material_id,
            native_iso=250.0,
            grain_factor=0.85,
        )
        cfg_mat = StockBakeConfig(
            stock_id="TestNegMat",
            display_name="TestNegMat",
            system="PhotoColor",
            default_print="photocolor_std",
            material_id=v5207.material_id,
            native_iso=250.0,
            grain_factor=0.85,
            exposure_matrix=((1.0, 0.12, 0.08), (0.0, 1.0, 0.0), (0.10, 0.18, 1.0)),
            log_h_matrix=((1.25, -0.15, -0.10), (-0.08, 1.30, -0.05), (-0.12, -0.18, 1.32)),
        )
        lut_plain, _ = bake_color_negative_stock_lut(cfg_plain, v5207, self.tables, prior, endura, lut_size=9)
        lut_mat, _ = bake_color_negative_stock_lut(cfg_mat, v5207, self.tables, prior, endura, lut_size=9)
        self.assertGreater(float(np.max(np.abs(lut_mat - lut_plain))), 0.01)

        plut_flat, _ = bake_color_print_lut(
            "p_flat", endura, self.tables, v5207,
            contrast_scale=0.68, flare=0.018, highlight_shoulder=0.0, crosstalk_blend=0.22, lut_size=9,
        )
        plut_sh, _ = bake_color_print_lut(
            "p_sh", endura, self.tables, v5207,
            contrast_scale=0.68, flare=0.018, highlight_shoulder=1.0, crosstalk_blend=0.22, lut_size=9,
        )
        # Highlight shoulder retains continuous gradation between grid nodes 6 and 8 (upper highlight density)
        hi_diff = float(np.mean(plut_sh[8, 8, 8] - plut_sh[6, 6, 6]))
        self.assertGreater(hi_diff, 0.02)

    def test_shadow_retaining_mist_inner_halo_weight(self) -> None:
        presets = build_clean_diffusion_presets()
        srm = [p for p in presets if p.family == "Shadow-Retaining Mist" and p.preset == "Light 1/4"]
        self.assertEqual(len(srm), 1)
        spec = srm[0]
        total_r = sum(w[0] for w in spec.weights)
        inner_mid_r = spec.weights[0][0] + spec.weights[1][0]
        self.assertGreater(inner_mid_r / max(total_r, 1e-6), 0.58)
        self.assertLess(spec.sigmas[1], 12.0)

    def test_ext1_a4_grain_curves_and_anchor_round_trip(self) -> None:
        endura = load_color_material("kodak-endura-premier", self.tables, data_dir=DATA_DIR)
        v5207 = load_color_material("kodak-vision3-250d-5207", self.tables, data_dir=DATA_DIR)
        trix = load_bw_material(
            "kodak-tri-x-400",
            self.tables,
            data_dir=DATA_DIR,
            char_chart_substr="35mm-d76",
            char_curve_label="8_min",
            sens_curve_label="d_1_0_above_fog",
        )
        cfg_250d = StockBakeConfig(
            stock_id="250D",
            display_name="250D",
            system="Vision3",
            default_print="photocolor_std",
            material_id=v5207.material_id,
            native_iso=250.0,
            grain_factor=0.77,
        )
        cfg_bw = StockBakeConfig(
            stock_id="Tri-X 400",
            display_name="Tri-X 400",
            system="PhotoBW",
            default_print="photobw_std",
            material_id=trix.material_id,
            native_iso=400.0,
            grain_factor=1.78,
            is_free=True,
        )
        lut_250d, _ = bake_color_negative_stock_lut(cfg_250d, v5207, self.tables, self.prior, endura, lut_size=9)
        lut_bw, _ = bake_bw_stock_lut(cfg_bw, trix, self.tables, self.prior, lut_size=9)
        plut, _ = bake_color_print_lut("photocolor_std", endura, self.tables, v5207, lut_size=9)

        g_250d = compute_grain_ext_from_material(cfg_250d, v5207)
        g_bw = compute_grain_ext_from_material(cfg_bw, trix)
        self.assertGreater(g_250d["grain_rms_48um"], 4.0)
        self.assertGreater(g_250d["grain_chroma"], 0.1)
        self.assertEqual(g_bw["grain_chroma"], 0.0)
        self.assertEqual(g_bw["grain_ch_mul"], [1.0, 1.0, 1.0])
        self.assertEqual(len(g_250d["grain_curves_rgb"]), 3)
        self.assertEqual(len(g_250d["grain_curves_rgb"][0]), 16)

        entries = [
            BakedStockEntry(
                stock_id="250D",
                display_name="250D",
                system="Vision3",
                default_print="photocolor_std",
                lut_index=0,
                use_c2c=False,
                is_bw=False,
                is_reversal=False,
                is_free=True,
                unbacked_halation=False,
                since_major=1,
                base_ev=0.0,
                native_iso=250.0,
                grain_factor=0.77,
                hal_default_amount=0.64,
                hal_default_amber=0.26,
            ),
            BakedStockEntry(
                stock_id="Tri-X 400",
                display_name="Tri-X 400",
                system="PhotoBW",
                default_print="photocolor_std",
                lut_index=1,
                use_c2c=False,
                is_bw=True,
                is_reversal=False,
                is_free=True,
                unbacked_halation=False,
                since_major=1,
                base_ev=0.0,
                native_iso=400.0,
                grain_factor=1.78,
                hal_default_amount=0.40,
                hal_default_amber=0.18,
            ),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            p = write_film_pack_v4(
                Path(tmp) / "ext1_a4.rfilm",
                entries,
                [lut_250d, lut_bw],
                [("photocolor_std", plut)],
                lut_size=9,
                pack_flags=PACK_FLAG_PRINT_LINEAR_SRGB | PACK_FLAG_EXT_SPATIAL_GRAIN,
                uv_tables=[],
                stock_exts=[{"uv_table_index": 0, **g_250d}, {"uv_table_index": 0, **g_bw}],
            )
            loaded = read_film_pack_v4(p)
            self.assertEqual(loaded["pack_flags"], PACK_FLAG_PRINT_LINEAR_SRGB | PACK_FLAG_EXT_SPATIAL_GRAIN)
            self.assertAlmostEqual(loaded["grain_scale_base"], GRAIN_PHYSICAL_ANCHOR_48UM, places=6)
            self.assertEqual(loaded["uv_tables"], [])
            self.assertEqual(len(loaded["stock_exts"]), 2)
            ext_c, ext_bw = loaded["stock_exts"]
            self.assertAlmostEqual(ext_c["grain_rms_48um"], g_250d["grain_rms_48um"], places=4)
            self.assertGreater(ext_c["grain_curves_rgb"][1][-1], 0.1)
            self.assertEqual(ext_bw["grain_chroma"], 0.0)
            self.assertEqual(ext_bw["hal_weights_r"], [1.0, 0.0, 0.0])

    def test_ext1_a3_scan_spectra_dual_gamma_and_round_trip(self) -> None:
        endura = load_color_material("kodak-endura-premier", self.tables, data_dir=DATA_DIR)
        v5207 = load_color_material("kodak-vision3-250d-5207", self.tables, data_dir=DATA_DIR)
        trix = load_bw_material(
            "kodak-tri-x-400",
            self.tables,
            data_dir=DATA_DIR,
            char_chart_substr="35mm-d76",
            char_curve_label="8_min",
            sens_curve_label="d_1_0_above_fog",
        )
        cfg_250d = StockBakeConfig(
            stock_id="250D",
            display_name="250D",
            system="Vision3",
            default_print="photocolor_std",
            material_id=v5207.material_id,
            native_iso=250.0,
            grain_factor=0.77,
            print_balance_rgb=(0.08, -0.14, 0.02),
        )
        cfg_bw = StockBakeConfig(
            stock_id="Tri-X 400",
            display_name="Tri-X 400",
            system="PhotoBW",
            default_print="photobw_std",
            material_id=trix.material_id,
            native_iso=400.0,
            grain_factor=1.78,
            is_free=True,
        )
        lut_250d, meta_250d = bake_color_negative_stock_lut(cfg_250d, v5207, self.tables, self.prior, endura, lut_size=9)
        lut_bw, meta_bw = bake_bw_stock_lut(cfg_bw, trix, self.tables, self.prior, lut_size=9)
        plut, _ = bake_color_print_lut("photocolor_std", endura, self.tables, v5207, lut_size=9)

        g_250d = compute_grain_ext_from_material(cfg_250d, v5207)
        s_250d = compute_scan_ext_from_material(v5207, meta_250d, baked_lut=lut_250d, base_ev=0.0)
        g_bw = compute_grain_ext_from_material(cfg_bw, trix)
        s_bw = compute_scan_ext_from_material(trix, meta_bw, baked_lut=lut_bw, base_ev=0.0)

        # Asymmetric print_balance_rgb must be captured in scan_gray_norm_d (Root Cause A regression anchor)
        self.assertGreater(s_250d["scan_gray_norm_d"][0], s_250d["scan_gray_norm_d"][1] + 0.04)
        self.assertEqual(len(s_250d["d_min_41"]), 41)
        self.assertEqual(len(s_250d["dye_c_41"]), 41)
        self.assertTrue(all(0.25 <= v <= 2.20 for v in s_250d["scan_gamma_sh_rgb"]))
        self.assertTrue(all(0.25 <= v <= 2.20 for v in s_250d["scan_gamma_rgb"]))
        self.assertTrue(all(s_250d["scan_black_norm_d"][k] < s_250d["scan_gray_norm_d"][k] for k in range(3)))
        # B&W stock must stay strictly achromatic across all scan parameters
        self.assertAlmostEqual(s_bw["scan_gray_norm_d"][0], s_bw["scan_gray_norm_d"][1], places=6)
        self.assertAlmostEqual(s_bw["scan_gray_norm_d"][1], s_bw["scan_gray_norm_d"][2], places=6)
        self.assertAlmostEqual(s_bw["scan_gamma_sh_rgb"][0], s_bw["scan_gamma_sh_rgb"][2], places=6)

        entries = [
            BakedStockEntry(
                stock_id="250D", display_name="250D", system="Vision3", default_print="photocolor_std",
                lut_index=0, use_c2c=False, is_bw=False, is_reversal=False, is_free=True, unbacked_halation=False,
                since_major=1, base_ev=0.0, native_iso=250.0, grain_factor=0.77, hal_default_amount=0.64, hal_default_amber=0.26,
            ),
            BakedStockEntry(
                stock_id="Tri-X 400", display_name="Tri-X 400", system="PhotoBW", default_print="photocolor_std",
                lut_index=1, use_c2c=False, is_bw=True, is_reversal=False, is_free=True, unbacked_halation=False,
                since_major=1, base_ev=0.0, native_iso=400.0, grain_factor=1.78, hal_default_amount=0.40, hal_default_amber=0.18,
            ),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            p = write_film_pack_v4(
                Path(tmp) / "ext1_a3.rfilm",
                entries,
                [lut_250d, lut_bw],
                [("photocolor_std", plut)],
                lut_size=9,
                pack_flags=PACK_FLAG_PRINT_LINEAR_SRGB | PACK_FLAG_EXT_SPATIAL_GRAIN,
                uv_tables=[],
                stock_exts=[
                    {"uv_table_index": 0, **g_250d, **s_250d},
                    {"uv_table_index": 0, **g_bw, **s_bw},
                ],
            )
            loaded = read_film_pack_v4(p)
            ec, ebw = loaded["stock_exts"]
            # A4 grain preserved untouched alongside A3 f[77..255]
            self.assertAlmostEqual(ec["grain_rms_48um"], g_250d["grain_rms_48um"], places=4)
            for k in range(3):
                self.assertAlmostEqual(ec["scan_gray_norm_d"][k], s_250d["scan_gray_norm_d"][k], places=5)
                self.assertAlmostEqual(ec["scan_black_norm_d"][k], s_250d["scan_black_norm_d"][k], places=5)
                self.assertAlmostEqual(ec["scan_gamma_sh_rgb"][k], s_250d["scan_gamma_sh_rgb"][k], places=5)
                self.assertAlmostEqual(ec["scan_gamma_rgb"][k], s_250d["scan_gamma_rgb"][k], places=5)
            self.assertAlmostEqual(ebw["scan_gray_norm_d"][0], ebw["scan_gray_norm_d"][2], places=6)
            self.assertEqual(ec["dye_c_41"][0], s_250d["dye_c_41"][0])

    def test_ext1_a2_uv_table_mired_slope_bw_mtf_and_print65_round_trip(self) -> None:
        endura = load_color_material("kodak-endura-premier", self.tables, data_dir=DATA_DIR)
        v5207 = load_color_material("kodak-vision3-250d-5207", self.tables, data_dir=DATA_DIR)
        portra400 = load_color_material("kodak-portra-400", self.tables, data_dir=DATA_DIR, template_dyes=v5207.dyes)
        trix = load_bw_material(
            "kodak-tri-x-400",
            self.tables,
            data_dir=DATA_DIR,
            char_chart_substr="35mm-d76",
            char_curve_label="8_min",
            sens_curve_label="d_1_0_above_fog",
        )
        cfg_p400 = StockBakeConfig(
            stock_id="Portra 400",
            display_name="Portra 400",
            system="PhotoColor",
            default_print="photocolor_std",
            material_id=portra400.material_id,
            native_iso=400.0,
            grain_factor=0.90,
        )
        cfg_bw = StockBakeConfig(
            stock_id="Tri-X 400",
            display_name="Tri-X 400",
            system="PhotoBW",
            default_print="photobw_std",
            material_id=trix.material_id,
            native_iso=400.0,
            grain_factor=1.78,
            is_free=True,
        )
        uv_p400, slope_p400 = bake_uv_exposure_table(cfg_p400, portra400, self.tables, self.prior)
        uv_bw, slope_bw = bake_uv_exposure_table(cfg_bw, trix, self.tables, self.prior)

        self.assertEqual(uv_p400.shape, (self.prior.grid_n, self.prior.grid_n, 3))
        self.assertEqual(uv_p400.dtype, np.float16)
        self.assertTrue(np.all(np.isfinite(uv_p400)))
        self.assertGreaterEqual(float(np.min(uv_p400)), 0.0)
        self.assertLessEqual(float(np.max(uv_p400)), UV_TABLE_SCALE_MAX)
        # Physical film-vs-camera metamerism slope: G anchored at 0, tungsten warms R relative to B (no magenta cast)
        self.assertAlmostEqual(float(slope_p400[1]), 0.0, places=6)
        self.assertGreater(float(slope_p400[0]), 0.05)
        self.assertGreater(float(slope_p400[0]), float(slope_p400[2]) + 0.05)
        # B&W slope strictly zero and table strictly achromatic
        self.assertEqual(slope_bw.tolist(), [0.0, 0.0, 0.0])
        self.assertTrue(np.allclose(uv_bw[..., 0], uv_bw[..., 1]))
        self.assertTrue(np.allclose(uv_bw[..., 1], uv_bw[..., 2]))

        mtf_p400 = compute_mtf_and_dir_from_material(cfg_p400, portra400)
        mtf_bw = compute_mtf_and_dir_from_material(cfg_bw, trix)
        # Color bottom-to-top scatter ordering R >= G >= B
        self.assertGreaterEqual(mtf_p400["mtf_sigma_mm"][0], mtf_p400["mtf_sigma_mm"][1])
        self.assertGreaterEqual(mtf_p400["mtf_sigma_mm"][1], mtf_p400["mtf_sigma_mm"][2])
        # B&W MTF must be strictly symmetric across RGB (no asymmetric clamp distortion)
        self.assertEqual(mtf_bw["mtf_sigma_mm"][0], mtf_bw["mtf_sigma_mm"][1])
        self.assertEqual(mtf_bw["mtf_sigma_mm"][1], mtf_bw["mtf_sigma_mm"][2])
        self.assertEqual(mtf_bw["dir_interlayer"], [1.0, 0.0, 0.0])

        # Verify A2 external u'v' LUT + A3 scan sync + 65^3 print LUT round-trip
        lut_p400, meta_p400 = bake_color_negative_stock_lut(
            cfg_p400, portra400, self.tables, self.prior, endura, lut_size=9, use_external_uv_exposure=True
        )
        # Regression: dark ACEScct toe nodes (0..2) with non-diagonal log_h_matrix must NEVER explode into bright speckles
        cfg_shadow_guard = StockBakeConfig(
            stock_id="ShadowGuard200T",
            display_name="ShadowGuard200T",
            system="Vision3",
            default_print="vv83_v3_std",
            material_id=portra400.material_id,
            native_iso=200.0,
            grain_factor=0.75,
            log_h_matrix=((1.45, -0.30, -0.15), (-0.15, 1.35, -0.20), (-0.20, -0.25, 1.45)),
        )
        lut_sg, _ = bake_color_negative_stock_lut(
            cfg_shadow_guard, portra400, self.tables, self.prior, endura, lut_size=17, use_external_uv_exposure=True
        )
        self.assertLess(
            float(lut_sg[:2, :2, :2].max()),
            0.45,
            "ACEScct dark-toe corner nodes must stay dark without negative-matrix explosion",
        )
        self.assertAlmostEqual(mtf_p400["mtf_strength"], 0.32, places=4)
        lut_bw, meta_bw = bake_bw_stock_lut(
            cfg_bw, trix, self.tables, self.prior, lut_size=9, use_external_uv_exposure=True
        )
        plut65, _ = bake_color_print_lut("photocolor_std", endura, self.tables, v5207, lut_size=PRINT_LUT_SIZE)
        self.assertEqual(plut65.shape, (PRINT_LUT_SIZE, PRINT_LUT_SIZE, PRINT_LUT_SIZE, 3))

        hal_p400 = compute_layer_h_halation_ext(cfg_p400, False, uv_p400)
        hal_bw = compute_layer_h_halation_ext(cfg_bw, True, uv_bw)
        self.assertEqual(hal_p400["hal_sigma_mm"], list(HAL_SIGMA_MM_35MM))
        # W1-3 linear-sRGB -> Rec.2020 red halation energy (~0.71 for amb=0.26)
        self.assertAlmostEqual(sum(hal_p400["hal_weights_r"]), 0.6274039 + 0.3292830 * 0.26 + 0.0433131 * (0.26 * 0.06), places=4)
        self.assertGreaterEqual(sum(hal_p400["hal_weights_g"]) / sum(hal_p400["hal_weights_r"]), 0.12)
        self.assertLessEqual(sum(hal_p400["hal_weights_g"]) / sum(hal_p400["hal_weights_r"]), 0.72)
        self.assertGreaterEqual(hal_p400["hal_blue_leak"], 0.06)
        # Broadband R->G emulsion coupling must strictly raise baked layer-H halation green weights
        cfg_p400_broad = StockBakeConfig(
            stock_id="Portra 400 Broad",
            display_name="Portra 400 Broad",
            system="PhotoColor",
            default_print="photocolor_std",
            material_id=portra400.material_id,
            native_iso=400.0,
            grain_factor=0.90,
            exposure_matrix=((1.0, 0.05, 0.02), (0.05, 1.0, 0.25), (0.0, 0.05, 1.0)),
        )
        uv_broad, _ = bake_uv_exposure_table(cfg_p400_broad, portra400, self.tables, self.prior)
        hal_broad = compute_layer_h_halation_ext(cfg_p400_broad, False, uv_broad)
        self.assertGreater(sum(hal_broad["hal_weights_g"]), sum(hal_p400["hal_weights_g"]) + 0.03)
        self.assertEqual(hal_bw["hal_sigma_g_mul"], 1.0)
        self.assertAlmostEqual(sum(hal_bw["hal_weights_r"]), 1.0, places=6)
        self.assertEqual(hal_bw["hal_weights_g"], hal_bw["hal_weights_r"])
        self.assertEqual(hal_bw["hal_blue_leak"], 1.0)

        ext_p400 = {
            "uv_table_index": 0,
            **mtf_p400,
            **hal_p400,
            **compute_grain_ext_from_material(cfg_p400, portra400),
            "cct_mired_slope": slope_p400.tolist(),
            **compute_scan_ext_from_material(portra400, meta_p400, baked_lut=lut_p400, base_ev=0.0),
        }
        ext_bw = {
            "uv_table_index": 1,
            **mtf_bw,
            **hal_bw,
            **compute_grain_ext_from_material(cfg_bw, trix),
            "cct_mired_slope": slope_bw.tolist(),
            **compute_scan_ext_from_material(trix, meta_bw, baked_lut=lut_bw, base_ev=0.0),
        }
        entries = [
            BakedStockEntry(
                stock_id="Portra 400", display_name="Portra 400", system="PhotoColor", default_print="photocolor_std",
                lut_index=0, use_c2c=False, is_bw=False, is_reversal=False, is_free=True, unbacked_halation=False,
                since_major=1, base_ev=0.0, native_iso=400.0, grain_factor=0.90, hal_default_amount=0.65, hal_default_amber=0.26,
            ),
            BakedStockEntry(
                stock_id="Tri-X 400", display_name="Tri-X 400", system="PhotoBW", default_print="photocolor_std",
                lut_index=1, use_c2c=False, is_bw=True, is_reversal=False, is_free=True, unbacked_halation=False,
                since_major=1, base_ev=0.0, native_iso=400.0, grain_factor=1.78, hal_default_amount=0.40, hal_default_amber=0.18,
            ),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            p = write_film_pack_v4(
                Path(tmp) / "ext1_a2.rfilm",
                entries,
                [lut_p400, lut_bw],
                [("photocolor_std", plut65)],
                lut_size=9,
                pack_flags=PACK_FLAG_PRINT_LINEAR_SRGB | PACK_FLAG_EXT_SPATIAL_GRAIN | PACK_FLAG_PRINT_LUT_65,
                uv_tables=[uv_p400, uv_bw],
                stock_exts=[ext_p400, ext_bw],
            )
            loaded = read_film_pack_v4(p)
            self.assertEqual(loaded["print_lut_size"], PRINT_LUT_SIZE)
            self.assertEqual(loaded["prints"]["photocolor_std"].shape, (PRINT_LUT_SIZE, PRINT_LUT_SIZE, PRINT_LUT_SIZE, 3))
            self.assertAlmostEqual(loaded["uv_scale_max"], UV_TABLE_SCALE_MAX, places=5)
            self.assertEqual(len(loaded["uv_tables"]), 2)
            self.assertEqual(loaded["stock_exts"][0]["uv_table_index"], 0)
            self.assertEqual(loaded["stock_exts"][1]["uv_table_index"], 1)
            self.assertAlmostEqual(loaded["stock_exts"][0]["hal_sigma_mm"][0], HAL_SIGMA_MM_35MM[0], places=5)
            self.assertAlmostEqual(loaded["stock_exts"][0]["cct_mired_slope"][1], 0.0, places=6)
            self.assertEqual(loaded["stock_exts"][1]["cct_mired_slope"], [0.0, 0.0, 0.0])
            self.assertEqual(loaded["stock_exts"][1]["hal_blue_leak"], 1.0)
            self.assertAlmostEqual(loaded["stock_exts"][0]["grain_rms_48um"], ext_p400["grain_rms_48um"], places=4)
            self.assertAlmostEqual(loaded["stock_exts"][0]["scan_gamma_sh_rgb"][1], ext_p400["scan_gamma_sh_rgb"][1], places=5)


if __name__ == "__main__":
    unittest.main()
