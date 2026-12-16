import hashlib
import json
import tempfile
import unittest
from pathlib import Path

import numpy as np

from film_data.crosscheck import compare, run_crosscheck


def our_material():
    x = np.arange(400, 701, 1.0)
    return {
        "schema_version": 1,
        "material_id": "kodak-endura-premier",
        "charts": [
            {
                "chart_id": "c1",
                "kind": "spectral_dye_density",
                "y": {"quantity": "spectral_density"},
                "curves": [
                    {"label": "cyan_dye", "x_start": 400.0, "x_step": 1.0, "values": list(np.sin(x / 50.0) + 1.0)},
                    {"label": "yellow_dye", "x_start": 400.0, "x_step": 1.0, "values": list(np.zeros_like(x) + 0.5)},
                ],
            }
        ],
    }


SFL_SOURCE = '''
raise RuntimeError("this data file must never be executed")
from spectral_film_lut.data.film_data import FilmData
KODAK = FilmData(
    name="x",
    spectral_density=[{CYAN}, {400.0: 0.0}, {450.0: 0.5, 600.0: 0.5}],
    year=len("not a literal"),
)
'''


class CrosscheckTests(unittest.TestCase):
    def test_compare_on_overlap_only(self):
        ours_x = np.arange(0.0, 11.0)
        result = compare(ours_x, ours_x * 0.1, np.array([2.0, 8.0]), np.array([0.2, 0.9]))
        self.assertEqual(result["overlap"], [2.0, 8.0])
        self.assertEqual(result["points"], 7)
        self.assertAlmostEqual(result["max_abs_diff"], 0.1)
        self.assertIsNone(compare(ours_x, ours_x, np.array([20.0, 30.0]), np.array([0.0, 1.0])))

    def test_report_flags_large_differences_and_writes_only_to_out_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            data = root / "data"
            data.mkdir()
            data_file = data / "kodak-endura-premier.json"
            data_file.write_text(json.dumps(our_material()), encoding="utf-8")
            before = hashlib.sha256(data_file.read_bytes()).hexdigest()

            film_lab = root / "film-lab"
            (film_lab / "profiles").mkdir(parents=True)
            xs = list(np.arange(400, 701, 1.0))
            profile = {
                "source_document": "E-4070",
                "charts": {"spectral_dye_density": {"curves": {"cyan_dye": {"x": xs, "y": [float(np.sin(v / 50.0) + 1.0) for v in xs]}}}},
            }
            (film_lab / "profiles" / "kodak_endura_premier.json").write_text(json.dumps(profile), encoding="utf-8")

            sfl = root / "sfl"
            target = sfl / "src/spectral_film_lut/data/print_film/kodak_endura_premier.py"
            target.parent.mkdir(parents=True)
            cyan = ", ".join(f"{v}: {np.sin(v / 50.0) + 1.1}" for v in xs)
            target.write_text(SFL_SOURCE.replace("{CYAN}", "{" + cyan + "}"), encoding="utf-8")

            out = root / "report"
            report = run_crosscheck(data, film_lab, sfl, out)
            rows = {(r["upstream"], r["label"]): r for r in report["rows"]}
            self.assertFalse(rows[("alcedo-film-lab", "cyan_dye")]["flagged"])
            self.assertLess(rows[("alcedo-film-lab", "cyan_dye")]["max_abs_diff"], 1e-9)
            self.assertTrue(rows[("spectral_film_lut", "cyan_dye")]["flagged"])
            self.assertAlmostEqual(rows[("spectral_film_lut", "cyan_dye")]["mean_signed_diff"], -0.1, places=6)
            self.assertFalse(rows[("spectral_film_lut", "yellow_dye")]["flagged"])
            self.assertEqual(sorted(p.name for p in out.iterdir()), ["crosscheck.json", "crosscheck.md"])
            self.assertEqual(hashlib.sha256(data_file.read_bytes()).hexdigest(), before)
            self.assertEqual(sorted(p.name for p in data.iterdir()), ["kodak-endura-premier.json"])


if __name__ == "__main__":
    unittest.main()
