import copy
import hashlib
import io
import json
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from film_data import PROJECT_DIR
from film_data.__main__ import main
from film_data.provenance import check_project, forbidden_match
from pdfgen import Chart, Curve, build_pdf

DOC = {
    "id": "maker-x100-2024-01",
    "publisher": "Maker Inc.",
    "document_number": "X-100",
    "title": "Film X",
    "revision": "1",
    "url": "https://example.com/x100.pdf",
    "mirror": False,
    "sha256": "a" * 64,
    "bytes": 10,
    "retrieved": "2026-12-16",
    "kind": "manufacturer-datasheet",
    "license_note": "n",
    "used_for": ["maker-film-x"],
}


def curve(doc_id="maker-x100-2024-01", **prov):
    provenance = {
        "doc_id": doc_id,
        "page": 4,
        "chart_id": "c1",
        "max_tick_residual": {"x": 0.04, "y": 0.0004},
        "tick_labels": {"x": {"matched": 7, "observations": 7}, "y": {"skipped": "no text layer"}},
        "method": "pdf-vector",
        "tool_version": "0.1.0",
    }
    provenance.update(prov)
    return {"label": "red", "x_start": 400.0, "x_step": 1.0, "values": [0.1, 0.2], "provenance": provenance}


def material(*curves, **changes):
    data = {
        "schema_version": 1,
        "material_id": "maker-film-x",
        "inferred_rules": [],
        "charts": [{"chart_id": "c1", "kind": "spectral_dye_density", "x": {"quantity": "wavelength"}, "y": {"quantity": "spectral_density"}, "curves": list(curves)}],
    }
    data.update(changes)
    return data


class ProvenanceTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        (self.root / "data").mkdir()
        self.write_sources([DOC])
        self.write_data(material(curve()))

    def tearDown(self):
        self.tmp.cleanup()

    def write_sources(self, docs):
        (self.root / "sources.json").write_text(json.dumps({"schema_version": 1, "documents": docs}), encoding="utf-8")

    def write_data(self, data, name="maker-film-x.json"):
        (self.root / "data" / name).write_text(json.dumps(data), encoding="utf-8")

    def assert_error(self, fragment):
        errors = check_project(self.root)
        self.assertTrue(any(fragment in e for e in errors), errors)

    def test_committed_project_passes(self):
        self.assertEqual(check_project(PROJECT_DIR), [])
        with mock.patch("sys.stdout", new_callable=io.StringIO):
            self.assertEqual(main(["check"]), 0)

    def test_clean_temp_project_passes(self):
        self.assertEqual(check_project(self.root), [])

    def test_upstream_project_as_source_fails(self):
        # 即使把上游项目登记成已批准的二手来源，也不能作为出处
        upstream = dict(
            DOC,
            id="spectral-film-lut-e6e94c4",
            publisher="JanLohse",
            title="spectral_film_lut data",
            url="https://github.com/JanLohse/spectral_film_lut",
            kind="secondary",
            approved_by="someone",
            approved_on="2026-12-16",
        )
        self.write_sources([DOC, upstream])
        self.write_data(material(curve(doc_id="spectral-film-lut-e6e94c4")))
        self.assert_error("spectral_film_lut")

    def test_fispec_and_smpte_fail(self):
        for title in ("fispec film profiles", "SMPTE ST 2065-2 ADX", "st2065-3 ADX", "ST-2065 APD", "ADX per 2065-3", "SMPTE 2065 APD"):
            self.write_sources([DOC, dict(DOC, id="other-doc", title=title, used_for=["maker-film-x"])])
            self.write_data(material(curve(doc_id="other-doc")))
            errors = check_project(self.root)
            self.assertTrue(any("not allowed" in e for e in errors), (title, errors))

    def test_other_smpte_standards_and_numbers_are_allowed(self):
        for text in ("SMPTE RP 180 densitometry", "SMPTE ST 2084", "values 0.2065, -0.2065, 12065, 2065.5"):
            self.assertIsNone(forbidden_match(text), text)
        # SMPTE 和 2065 同时出现仍然拦下，但数据里的小数 0.2065 不算 2065
        self.assertIsNotNone(forbidden_match("SMPTE ... [2065, 2066]"))
        self.assertIsNone(forbidden_match("SMPTE RP 180; values 0.2065"))
        self.write_sources([DOC, dict(DOC, id="other-doc", title="Densitometry per SMPTE RP 180", used_for=["maker-film-x"])])
        self.assertEqual(check_project(self.root), [])

    def test_only_material_files_in_data(self):
        for name in ("notes.txt", "Maker_Film.json", ".DS_Store"):
            (self.root / "data" / name).write_text("{}", encoding="utf-8")
            self.assert_error(f"data/{name}: only <material_id>.json")
            (self.root / "data" / name).unlink()
        (self.root / "data" / "old").mkdir()
        self.assert_error("data/old/: subdirectories")

    def test_upstream_named_inside_a_data_file_fails(self):
        data = material(curve())
        data["charts"][0]["note"] = "values copied from alcedo-film-lab"
        self.write_data(data)
        self.assert_error("alcedo-film-lab")

    def test_unregistered_source_fails(self):
        self.write_data(material(curve(doc_id="unknown-doc")))
        self.assert_error("not in sources.json")

    def test_secondary_without_approval_fails(self):
        self.write_sources([dict(DOC, kind="secondary")])
        self.assert_error("approved_by")

    def test_other_methods_and_residuals_fail(self):
        self.write_data(material(curve(method="hand-traced")))
        self.assert_error("method")
        self.write_data(material(curve(max_tick_residual={"x": 0.6, "y": 0.0})))
        self.assert_error("tolerance")

    def test_tick_label_check_must_be_recorded(self):
        data = material(curve())
        del data["charts"][0]["curves"][0]["provenance"]["tick_labels"]
        self.write_data(data)
        self.assert_error("provenance lacks tick_labels")
        for bad in (
            {"x": {"skipped": ""}, "y": {"matched": 6, "observations": 6}},
            {"x": {"matched": 1, "observations": 7}, "y": {"matched": 6, "observations": 6}},
            {"x": {"matched": 8, "observations": 7}, "y": {"matched": 6, "observations": 6}},
            {"x": {"matched": 7, "observations": 7}},
        ):
            self.write_data(material(curve(tick_labels=bad)))
            self.assert_error("tick_labels")

    def test_tolerance_cannot_be_widened_by_renaming_a_quantity(self):
        data = material(curve(max_tick_residual={"x": 0.04, "y": 0.3}))
        data["charts"][0]["y"]["quantity"] = "wavelength"
        self.write_data(data)
        self.assert_error("y quantity")
        data["charts"][0]["y"]["quantity"] = "spectral_density"
        self.write_data(data)
        self.assert_error("tolerance")
        data["charts"][0]["kind"] = "unknown"
        self.write_data(data)
        self.assert_error("no axis quantities")

    def characteristic(self, values, exception=None, on_chart=False):
        data = material(curve(max_tick_residual={"x": 0.001, "y": 0.001}))
        chart = data["charts"][0]
        chart.update(kind="characteristic_curve", x={"quantity": "log_exposure"}, y={"quantity": "density"})
        target = chart if on_chart else chart["curves"][0]
        chart["curves"][0].update(x_start=-1.0, x_step=0.01, values=values)
        if exception is not None:
            target["monotonic_exception"] = exception
        self.write_data(data)
        return check_project(self.root)

    def test_curve_shape_is_rechecked_from_the_values(self):
        self.assertEqual(self.characteristic([0.1, 0.2, 0.3, 0.4]), [])
        errors = self.characteristic([0.1, 0.3, 0.5, 0.48])
        self.assertTrue(any("falls by 0.0200" in e for e in errors), errors)
        shoulder = {"max_drop": 0.025, "x_from": -0.98, "reason": "drawn shoulder"}
        self.assertEqual(self.characteristic([0.1, 0.3, 0.5, 0.48], shoulder), [])
        # color_reversal must decrease monotonically
        data = material(curve(max_tick_residual={"x": 0.001, "y": 0.001}))
        data["type"] = "color_reversal"
        chart = data["charts"][0]
        chart.update(kind="characteristic_curve", x={"quantity": "log_exposure"}, y={"quantity": "density"})
        chart["curves"][0].update(x_start=-1.0, x_step=0.01, values=[0.4, 0.3, 0.32, 0.1])
        self.write_data(data)
        self.assertTrue(any("rises by 0.0200" in e for e in check_project(self.root)))

    def test_exception_in_a_data_file_is_rechecked(self):
        falling = [0.1, 0.3, 0.5, 0.48]
        for exception, fragment in (
            ({"max_drop": 0.2, "x_from": -0.98, "reason": "too loose"}, "monotonic_exception needs"),
            ({"max_drop": 0.025, "x_from": -0.98, "reason": ""}, "monotonic_exception needs"),
            ({"max_drop": 0.015, "x_from": -0.98, "reason": "r"}, "above the allowed"),
        ):
            errors = self.characteristic(falling, exception)
            self.assertTrue(any(fragment in e for e in errors), (exception, errors))
        # 趾部下凹 0.03，例外从最大值之前开始
        dip = [0.1, 0.3, 0.27, 0.5, 0.6, 0.7, 0.68]
        errors = self.characteristic(dip, {"max_drop": 0.05, "x_from": -1.0, "reason": "r"})
        self.assertTrue(any("before the curve's maximum" in e for e in errors), errors)
        errors = self.characteristic(falling, {"max_drop": 0.025, "x_from": -0.98, "reason": "r"}, on_chart=True)
        self.assertTrue(any("belongs on a curve" in e for e in errors), errors)

    def test_material_must_be_listed_in_used_for(self):
        self.write_sources([dict(DOC, used_for=["another-film"])])
        self.assert_error("used_for")

    def test_inferred_rules_stay_empty(self):
        self.write_data(material(curve(), inferred_rules=[{"from": "x"}]))
        self.assert_error("inferred_rules")

    def test_pdf_files_fail_by_name_or_content(self):
        (self.root / "charts").mkdir()
        (self.root / "charts" / "sheet.PDF").write_bytes(b"x")
        self.assert_error("sheet.PDF")
        (self.root / "charts" / "sheet.PDF").unlink()
        (self.root / "charts" / "renamed.bin").write_bytes(b"%PDF-1.7 ...")
        self.assert_error("renamed.bin")

    def test_pdfs_inside_the_virtualenv_are_ignored(self):
        venv = self.root / ".venv" / "lib"
        venv.mkdir(parents=True)
        (venv / "fixture.pdf").write_bytes(b"%PDF-1.4")
        self.assertEqual(check_project(self.root), [])


class ReproduceTests(unittest.TestCase):
    """check --reproduce digitizes the cached PDFs again and compares with data/ byte for byte."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        tmp = Path(self.tmp.name)
        # 缓存放在项目目录外面，否则项目里会有 PDF 文件
        self.root, self.cache = tmp / "project", tmp / "cache"
        (self.root / "charts").mkdir(parents=True)
        self.cache.mkdir()
        chart = Chart(curves=[Curve(polyline=[(420.0, 1.0), (600.0, 2.0)])])
        pdf = build_pdf([chart.content()])
        self.pdf = self.cache / f"{DOC['id']}.pdf"
        self.pdf.write_bytes(pdf)
        doc = dict(DOC, sha256=hashlib.sha256(pdf).hexdigest(), bytes=len(pdf), used_for=["test-material"])
        (self.root / "sources.json").write_text(json.dumps({"schema_version": 1, "documents": [doc]}), encoding="utf-8")
        chart_file = {
            "schema_version": 1,
            "doc_id": DOC["id"],
            "materials": {"test-material": {"manufacturer": "M", "product": "P", "type": "paper", "density_type": "Status A"}},
            "charts": [chart.spec(labels=("a",))],
        }
        (self.root / "charts" / f"{DOC['id']}.json").write_text(json.dumps(chart_file), encoding="utf-8")
        self.base = ["--sources", str(self.root / "sources.json"), "--charts", str(self.root / "charts"),
                     "--data-dir", str(self.root / "data"), "--cache-dir", str(self.cache)]
        with mock.patch("sys.stdout", new_callable=io.StringIO):
            self.assertEqual(main(self.base + ["digitize", "--overlay-dir", str(tmp / "overlays")]), 0)
        self.data_file = self.root / "data" / "test-material.json"

    def tearDown(self):
        self.tmp.cleanup()

    def check(self, *extra):
        with mock.patch("sys.stdout", new_callable=io.StringIO) as out, mock.patch("sys.stderr", new_callable=io.StringIO) as err:
            status = main(self.base + ["check", "--project", str(self.root), *extra])
        return status, out.getvalue() + err.getvalue()

    def test_unchanged_data_is_reproduced(self):
        status, output = self.check("--reproduce")
        self.assertEqual(status, 0, output)
        self.assertIn("1 data files reproduced", output)

    def test_edited_data_is_reported(self):
        data = json.loads(self.data_file.read_text(encoding="utf-8"))
        data["charts"][0]["curves"][0]["values"][10] += 0.001
        from film_data.digitize import dump_json

        self.data_file.write_text(dump_json(data) + "\n", encoding="utf-8")
        self.assertEqual(self.check()[0], 0)
        status, output = self.check("--reproduce")
        self.assertEqual(status, 1)
        self.assertIn("data/test-material.json differs from a fresh digitization", output)

    def test_missing_pdf_names_the_document_and_fails(self):
        self.pdf.unlink()
        self.assertEqual(self.check()[0], 0)
        status, output = self.check("--reproduce")
        self.assertEqual(status, 1)
        self.assertIn(f"{DOC['id']}: PDF is not in the cache", output)

    def test_data_file_without_chart_definition_is_reported(self):
        (self.root / "charts" / f"{DOC['id']}.json").unlink()
        status, output = self.check("--reproduce")
        self.assertEqual(status, 1)
        self.assertIn("data/test-material.json is not produced by any chart definition", output)


if __name__ == "__main__":
    unittest.main()
