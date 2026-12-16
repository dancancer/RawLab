import hashlib
import io
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import numpy as np

from film_data import crosscheck
from film_data.__main__ import main
from film_data.crosscheck import check_out_dir, clone_revision, compare, run_crosscheck


def git(cwd: Path, *args: str) -> str:
    command = ["git", "-c", "user.name=test", "-c", "user.email=test@example.com", "-c", "commit.gpgsign=false", *args]
    return subprocess.run(command, cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


def make_repo(path: Path, commits: int = 1) -> list[str]:
    path.mkdir(parents=True, exist_ok=True)
    git(path, "init", "-q")
    shas = []
    for i in range(commits):
        (path / "f.txt").write_text(str(i), encoding="utf-8")
        git(path, "add", "f.txt")
        git(path, "commit", "-q", "-m", f"c{i}")
        shas.append(git(path, "rev-parse", "HEAD"))
    return shas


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
            # film-lab 只有青染料：黄染料没比上，要留记录
            self.assertIn(
                {"material_id": "kodak-endura-premier", "chart_id": "c1", "label": "yellow_dye",
                 "upstream": "alcedo-film-lab", "reason": "no upstream curve with this chart kind and label"},
                report["unmatched"],
            )
            self.assertEqual(len(report["warnings"]), 2)
            markdown = (out / "crosscheck.md").read_text(encoding="utf-8")
            self.assertIn("## 没有比上的曲线", markdown)
            self.assertIn("## 警告", markdown)

    def test_mtf_fraction_scaled_to_percent_and_push_skipped(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            data = root / "data"
            data.mkdir()
            mat = {
                "schema_version": 1,
                "material_id": "kodak-portra-800",
                "charts": [
                    {
                        "chart_id": "kodak-e4040-2025-01-characteristic-ei1600",
                        "kind": "characteristic_curve",
                        "y": {"quantity": "density"},
                        "curves": [{"label": "red", "x_start": -1.0, "x_step": 1.0, "values": [0.5, 1.5]}],
                    },
                    {
                        "chart_id": "kodak-e4040-2025-01-mtf",
                        "kind": "mtf",
                        "y": {"quantity": "response"},
                        "curves": [{"label": "red", "x_start": 1.0, "x_step": 1.0, "values": [100.0, 95.0, 90.0]}],
                    },
                ],
            }
            (data / "kodak-portra-800.json").write_text(json.dumps(mat), encoding="utf-8")
            film_lab = root / "film-lab"
            (film_lab / "profiles").mkdir(parents=True)
            profile = {
                "source_document": "E-4040",
                "charts": {
                    "characteristic": {"curves": {"red": {"x": [-1.0, 0.0], "y": [0.2, 1.0]}}},
                    "modulation_transfer": {"curves": {"red": {"x": [1.0, 2.0, 3.0], "y": [1.0, 0.95, 0.90]}}},
                },
            }
            (film_lab / "profiles" / "kodak_portra_800.json").write_text(json.dumps(profile), encoding="utf-8")
            sfl = root / "sfl"
            sfl.mkdir()
            report = run_crosscheck(data, film_lab, sfl, root / "out")
            self.assertEqual(len(report["rows"]), 1)
            self.assertFalse(report["rows"][0]["flagged"])
            self.assertLess(report["rows"][0]["max_abs_diff"], 1e-6)
            self.assertTrue(any("push-process" in u["reason"] for u in report["unmatched"]))


class RevisionTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_plain_directory_inside_another_repository_is_not_a_clone(self):
        make_repo(self.root / "outer")
        inner = self.root / "outer" / "copy-of-upstream"
        inner.mkdir()
        revision, warnings = clone_revision(inner, "spectral_film_lut")
        self.assertEqual(revision, "unknown")
        self.assertIn("not the root of a git clone", warnings[0])

    def test_pinned_revisions_are_checked(self):
        first, second = make_repo(self.root / "clone", commits=2)
        clone = self.root / "clone"
        revision, warnings = clone_revision(clone, "spectral_film_lut")
        self.assertEqual(revision, second[:7])
        self.assertIn("the plan pins e6e94c4", warnings[0])
        self.assertIn("not 12137cd or newer", clone_revision(clone, "alcedo-film-lab")[1][0])
        with mock.patch.dict(crosscheck.PINNED, {"alcedo-film-lab": (first[:7], "or-newer"), "spectral_film_lut": (second[:7], "exact")}):
            self.assertEqual(clone_revision(clone, "alcedo-film-lab"), (second[:7], []))
            self.assertEqual(clone_revision(clone, "spectral_film_lut"), (second[:7], []))
            git(clone, "checkout", "-q", first)
            self.assertIn("the plan pins", clone_revision(clone, "spectral_film_lut")[1][0])

    def test_report_directory_must_stay_under_cache_tmp(self):
        allowed = self.root / "repo" / ".cache" / "tmp"
        allowed.mkdir(parents=True)
        self.assertEqual(check_out_dir(allowed / "crosscheck", allowed), (allowed / "crosscheck").resolve())
        for out in (self.root / "repo" / "tools", allowed / ".." / "escape"):
            with self.assertRaisesRegex(ValueError, "outside"):
                check_out_dir(out, allowed)
        outside = self.root / "report"
        with mock.patch("sys.stderr", new_callable=io.StringIO) as err:
            status = main(["crosscheck", "--film-lab", str(self.root), "--spectral-film-lut", str(self.root), "--out", str(outside)])
        self.assertEqual(status, 1)
        self.assertIn("outside", err.getvalue())
        self.assertFalse(outside.exists())


if __name__ == "__main__":
    unittest.main()
