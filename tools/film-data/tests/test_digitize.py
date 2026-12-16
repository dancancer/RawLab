import hashlib
import json
import math
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

import numpy as np

from film_data import CHARTS_DIR, SOURCES_FILE
from film_data.digitize import (
    DigitizeError,
    chart_record,
    digitize_chart,
    digitize_document,
    load_chart_file,
    equal_x_jump,
    resample,
    validate_chart_file,
    write_material_files,
)
from film_data.overlay import render_svg
from film_data.pdfvec import read_page
from film_data.registry import load_registry
from pdfgen import Chart, Curve, bezier_y, build_pdf, even_quad

HIGH = [even_quad(400.3, 550.0, (1.0, 2.2, 0.4, 1.5)), even_quad(550.0, 699.6, (1.5, 2.6, 1.9, 2.0))]
LOW = [even_quad(400.3, 699.6, (0.2, 0.9, 0.1, 0.5))]


def curve_y(quads, x):
    out = np.empty_like(x)
    for quad in quads:
        sel = (x >= quad[0][0] - 1e-9) & (x <= quad[-1][0] + 1e-9)
        out[sel] = bezier_y(quad, x[sel])
    return out


def page_paths(chart: Chart):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "t.pdf"
        path.write_bytes(build_pdf([chart.content()]))
        return read_page(path, 1)


def two_curve_chart(**kw) -> Chart:
    return Chart(curves=[Curve(beziers=LOW, rgb=(0, 0, 1)), Curve(beziers=HIGH, rgb=(1, 0, 0), **kw)])


class ResampleTests(unittest.TestCase):
    def test_grid_stays_inside_the_curve(self):
        x = np.array([400.3, 500.0, 699.6])
        y = np.array([1.0, 2.0, 0.0])
        start, values, info = resample(x, y, 1.0)
        self.assertEqual(start, 401.0)
        self.assertEqual(len(values), 699 - 401 + 1)
        self.assertAlmostEqual(values[0], 1.0 + 0.7 / 99.7, places=9)
        self.assertAlmostEqual(values[99], 2.0, places=9)
        self.assertEqual(info["backtrack_x"], 0.0)

    def test_reversed_input_and_backtrack_are_recorded(self):
        x = np.array([0.0, 0.10, 0.09, 0.30])
        start, values, info = resample(x, np.array([0.0, 1.0, 1.0, 3.0]), 0.01)
        self.assertAlmostEqual(info["backtrack_x"], 0.01, places=9)
        self.assertEqual(start, 0.0)
        self.assertEqual(len(values), 31)

    def test_equal_x_jump(self):
        self.assertEqual(equal_x_jump(np.array([0.0, 10.0, 10.0, 20.0]), np.array([0.0, 0.0, 1.0, 1.0])), (1.0, 10.0))
        self.assertEqual(equal_x_jump(np.array([0.0, 10.0, 20.0]), np.array([0.0, 0.5, 1.0])), (0.0, 0.0))

    def test_shorter_than_one_step_fails(self):
        with self.assertRaises(DigitizeError):
            resample(np.array([400.2, 400.8]), np.array([1.0, 1.0]), 1.0)


class DigitizeChartTests(unittest.TestCase):
    def test_bezier_curves_are_recovered(self):
        chart = two_curve_chart()
        spec = chart.spec(labels=("high", "low"))
        result = digitize_chart(spec, page_paths(chart), "doc-1")
        by_label = {c.label: c for c in result.curves}
        for label, quads in (("high", HIGH), ("low", LOW)):
            curve = by_label[label]
            self.assertEqual(curve.x_start, 401.0)
            xs = curve.x_start + np.arange(len(curve.values))
            self.assertEqual(xs[-1], 699.0)
            # 64 段折线逼近三次曲线的误差远小于 0.001
            np.testing.assert_allclose(curve.values, curve_y(quads, xs), atol=1e-3)
        self.assertEqual(by_label["high"].check["bezier_segments"], 2)

    def test_polyline_curve(self):
        pts = [(-3.0, 0.2), (-2.0, 0.3), (-1.0, 1.2), (0.0, 2.1), (0.5, 2.3)]
        chart = Chart(x_range=(-4.0, 1.0), x_step=1.0, y_range=(0.0, 3.0), y_step=1.0, curves=[Curve(polyline=pts)])
        spec = chart.spec(labels=("red",), kind="characteristic_curve")
        result = digitize_chart(spec, page_paths(chart), "doc-1")
        curve = result.curves[0]
        self.assertAlmostEqual(curve.x_start, -3.0)
        self.assertAlmostEqual(curve.x_step, 0.01)
        xs = curve.x_start + 0.01 * np.arange(len(curve.values))
        np.testing.assert_allclose(curve.values, np.interp(xs, *zip(*pts)), atol=1e-6)

    def test_order_rule_assigns_labels(self):
        chart = two_curve_chart()
        result = digitize_chart(chart.spec(labels=("high", "low")), page_paths(chart), "doc-1")
        means = {c.label: float(np.mean(c.values)) for c in result.curves}
        self.assertGreater(means["high"], means["low"])

    def test_match_rule_assigns_by_stroke_color(self):
        chart = two_curve_chart()
        spec = chart.spec(labels=("red_one", "blue_one"))
        spec["curves"] = [
            {"label": "blue_one", "match": {"stroke_color": [0, 0, 1]}},
            {"label": "red_one", "match": {"stroke_color": [1, 0, 0]}},
        ]
        result = digitize_chart(spec, page_paths(chart), "doc-1")
        by_label = {c.label: c for c in result.curves}
        self.assertEqual(by_label["red_one"].path.stroke_color, (1.0, 0.0, 0.0))
        self.assertGreater(np.mean(by_label["red_one"].values), np.mean(by_label["blue_one"].values))

    def test_y_axis_named_wavelength_is_rejected(self):
        chart = two_curve_chart()
        spec = chart.spec(labels=("high", "low"))
        spec["y"]["quantity"] = "wavelength"
        with self.assertRaisesRegex(DigitizeError, "y quantity"):
            digitize_chart(spec, page_paths(chart), "doc-1")

    def test_misspelled_match_rule_does_not_match_every_curve(self):
        chart = two_curve_chart()
        spec = chart.spec(labels=("red_one", "blue_one"))
        spec["curves"] = [{"label": "red_one", "match": {"stroke_colour": [1, 0, 0]}}, {"label": "blue_one"}]
        with self.assertRaisesRegex(DigitizeError, "unknown keys"):
            digitize_chart(spec, page_paths(chart), "doc-1")
        spec["x"]["tolerance"] = 5.0
        with self.assertRaisesRegex(ValueError, "unknown keys"):
            digitize_chart(spec, page_paths(chart), "doc-1")

    def test_curve_count_must_match(self):
        chart = two_curve_chart()
        with self.assertRaisesRegex(DigitizeError, "found 2 curve paths, expected 3"):
            digitize_chart(chart.spec(labels=("a", "b", "c")), page_paths(chart), "doc-1")

    def test_duplicate_segment_is_dropped(self):
        chart = two_curve_chart(repeat_first_segment=True)
        result = digitize_chart(chart.spec(labels=("high", "low")), page_paths(chart), "doc-1")
        high = next(c for c in result.curves if c.label == "high")
        self.assertEqual(high.check["duplicate_segments_removed"], 1)
        xs = high.x_start + np.arange(len(high.values))
        np.testing.assert_allclose(high.values, curve_y(HIGH, xs), atol=1e-3)

    def test_vertical_riser_fails(self):
        # 竖直的一段：同一 x 上有两个 y；只留一个点会在 x=550 取到 1.4，而图上是 1.65
        chart = Chart(curves=[Curve(polyline=[(420.0, 1.0), (500.0, 1.1), (500.0, 1.6), (600.0, 1.7)])])
        with self.assertRaisesRegex(DigitizeError, "jumps by 0.5"):
            digitize_chart(chart.spec(labels=("a",)), page_paths(chart), "doc-1")

    def test_vertical_piece_within_the_y_tolerance_passes(self):
        chart = Chart(curves=[Curve(polyline=[(420.0, 1.0), (500.0, 1.0), (500.0, 1.003), (600.0, 1.5)])])
        result = digitize_chart(chart.spec(labels=("a",)), page_paths(chart), "doc-1")
        self.assertAlmostEqual(result.curves[0].check["max_jump_at_equal_x"], 0.003, places=6)

    def test_gap_between_subpaths_wider_than_the_x_tolerance_fails(self):
        wide = Chart(curves=[Curve(pieces=[[(420.0, 1.0), (500.0, 1.2)], [(502.0, 1.3), (600.0, 1.5)]])])
        with self.assertRaisesRegex(DigitizeError, "gap of 2.0000 in x"):
            digitize_chart(wide.spec(labels=("a",)), page_paths(wide), "doc-1")
        narrow = Chart(curves=[Curve(pieces=[[(420.0, 1.0), (500.0, 1.2)], [(500.2, 1.2), (600.0, 1.5)]])])
        result = digitize_chart(narrow.spec(labels=("a",)), page_paths(narrow), "doc-1")
        self.assertAlmostEqual(result.curves[0].check["max_subpath_gap_x"], 0.2, places=3)
        self.assertEqual(result.curves[0].check["subpaths"], 2)

    def test_curve_that_turns_back_fails(self):
        loop = [[(420.0, 1.0), (520.0, 1.5), (380.0, 2.0), (480.0, 2.3)]]
        chart = Chart(curves=[Curve(beziers=loop)])
        with self.assertRaisesRegex(DigitizeError, "steps back"):
            digitize_chart(chart.spec(labels=("a",)), page_paths(chart), "doc-1")

    def falling_chart(self):
        pts = [(-3.0, 0.2), (-1.0, 2.0), (-0.5, 2.5), (0.0, 2.48)]
        return Chart(x_range=(-4.0, 1.0), x_step=1.0, y_range=(0.0, 3.0), y_step=1.0, curves=[Curve(polyline=pts)])

    def test_falling_characteristic_curve_fails(self):
        chart = self.falling_chart()
        with self.assertRaisesRegex(DigitizeError, "falls by 0.02"):
            digitize_chart(chart.spec(labels=("red",), kind="characteristic_curve"), page_paths(chart), "doc-1")

    def test_shoulder_exception_applies_only_after_x_from(self):
        chart = self.falling_chart()
        spec = chart.spec(labels=("red",), kind="characteristic_curve")
        exception = {"max_drop": 0.025, "x_from": -0.5, "reason": "drawn shoulder"}
        spec["curves"][0]["monotonic_exception"] = exception
        result = digitize_chart(spec, page_paths(chart), "doc-1")
        self.assertAlmostEqual(result.curves[0].check["max_drop"], 0.02, places=4)
        self.assertAlmostEqual(result.curves[0].check["x_at_max"], -0.5)
        exception["x_from"] = -0.2
        with self.assertRaisesRegex(DigitizeError, "before x_from"):
            digitize_chart(spec, page_paths(chart), "doc-1")
        exception["x_from"] = 0.5
        with self.assertRaisesRegex(DigitizeError, "outside the curve"):
            digitize_chart(spec, page_paths(chart), "doc-1")

    def test_exception_cannot_cover_a_dip_before_the_maximum(self):
        # 趾部下凹 0.04：x_from 写在曲线之前或最大值之前都不能放行
        pts = [(-3.0, 0.2), (-2.5, 1.0), (-2.0, 0.96), (-1.0, 2.0), (0.0, 2.5)]
        chart = Chart(x_range=(-4.0, 1.0), x_step=1.0, y_range=(0.0, 3.0), y_step=1.0, curves=[Curve(polyline=pts)])
        spec = chart.spec(labels=("red",), kind="characteristic_curve")
        for x_from, message in ((-100, "outside the curve"), (-2.5, "before the curve's maximum")):
            spec["curves"][0]["monotonic_exception"] = {"max_drop": 0.05, "x_from": x_from, "reason": "x"}
            with self.assertRaisesRegex(DigitizeError, message):
                digitize_chart(spec, page_paths(chart), "doc-1")

    def test_exception_covers_only_its_own_curve(self):
        high = [(-3.0, 0.2), (-1.0, 2.0), (-0.5, 2.5), (0.0, 2.48)]
        low = [(-3.0, 0.1), (-1.0, 1.0), (-0.5, 1.5), (0.0, 1.48)]
        chart = Chart(
            x_range=(-4.0, 1.0), x_step=1.0, y_range=(0.0, 3.0), y_step=1.0,
            curves=[Curve(polyline=high, rgb=(1, 0, 0)), Curve(polyline=low, rgb=(0, 0, 1))],
        )
        spec = chart.spec(labels=("red", "blue"), kind="characteristic_curve")
        spec["curves"][0]["monotonic_exception"] = {"max_drop": 0.025, "x_from": -0.5, "reason": "drawn shoulder"}
        with self.assertRaisesRegex(DigitizeError, "/blue: characteristic curve falls by 0.02"):
            digitize_chart(spec, page_paths(chart), "doc-1")
        spec["curves"][1]["monotonic_exception"] = {"max_drop": 0.025, "x_from": -0.5, "reason": "drawn shoulder"}
        result = digitize_chart(spec, page_paths(chart), "doc-1")
        record = chart_record(result)
        self.assertNotIn("monotonic_exception", record)
        self.assertEqual([c["monotonic_exception"]["x_from"] for c in record["curves"]], [-0.5, -0.5])


class DocumentTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        chart = two_curve_chart()
        self.pdf = self.dir / "doc.pdf"
        self.pdf.write_bytes(build_pdf([chart.content()]))
        self.doc = {"id": "doc-1", "sha256": hashlib.sha256(self.pdf.read_bytes()).hexdigest(), "used_for": ["test-material"]}
        self.chart_file = {
            "schema_version": 1,
            "doc_id": "doc-1",
            "materials": {"test-material": {"manufacturer": "M", "product": "P", "type": "paper", "density_type": "Status A"}},
            "charts": [chart.spec(labels=("high", "low"))],
        }

    def tearDown(self):
        self.tmp.cleanup()

    def test_hash_mismatch_stops(self):
        doc = dict(self.doc, sha256="0" * 64)
        with self.assertRaisesRegex(DigitizeError, "expected"):
            digitize_document(self.chart_file, doc, self.pdf)

    def test_material_file_has_provenance_per_curve(self):
        results = digitize_document(self.chart_file, self.doc, self.pdf)
        (path,) = write_material_files(self.chart_file, results, self.dir / "data")
        data = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(data["material_id"], "test-material")
        self.assertEqual(data["inferred_rules"], [])
        (chart,) = data["charts"]
        for curve in chart["curves"]:
            prov = curve["provenance"]
            self.assertEqual(prov["doc_id"], "doc-1")
            self.assertEqual(prov["page"], 1)
            self.assertEqual(prov["method"], "pdf-vector")
            self.assertLess(prov["max_tick_residual"]["x"], 0.5)
            self.assertEqual(prov["tick_labels"], {"x": {"matched": 7, "observations": 7}, "y": {"matched": 6, "observations": 6}})
            self.assertEqual(curve["x_step"], 1.0)

    def test_other_documents_charts_are_kept(self):
        results = digitize_document(self.chart_file, self.doc, self.pdf)
        other = chart_record(results[0])
        other["chart_id"] = "from-other-doc"
        for curve in other["curves"]:
            curve["provenance"]["doc_id"] = "doc-2"
        target = self.dir / "data" / "test-material.json"
        target.parent.mkdir()
        target.write_text(json.dumps({"charts": [other]}), encoding="utf-8")
        write_material_files(self.chart_file, results, self.dir / "data")
        ids = [c["chart_id"] for c in json.loads(target.read_text(encoding="utf-8"))["charts"]]
        self.assertEqual(ids, ["from-other-doc", "test-chart"])

    def test_overlay_draws_every_resampled_point(self):
        (result,) = digitize_document(self.chart_file, self.doc, self.pdf)
        root = ET.fromstring(render_svg(result))
        circles = root.findall(".//{http://www.w3.org/2000/svg}circle")
        self.assertEqual(len(circles), sum(len(c.values) for c in result.curves))


class ChartDefinitionTests(unittest.TestCase):
    def base(self):
        return {
            "schema_version": 1,
            "doc_id": "doc-1",
            "materials": {"m": {"manufacturer": "M", "product": "P", "type": "paper", "density_type": "Status A"}},
            "charts": [dict(Chart().spec(labels=("a",)), material_id="m")],
        }

    def test_valid_definition(self):
        self.assertEqual(validate_chart_file(self.base()), [])

    def test_missing_conditions_and_reason(self):
        data = self.base()
        del data["charts"][0]["conditions"]
        self.assertTrue(any("conditions" in e for e in validate_chart_file(data)))
        data = self.base()
        del data["charts"][0]["order_by"]["reason"]
        self.assertTrue(any("order_by" in e for e in validate_chart_file(data)))

    def characteristic(self, exception, on_chart=False):
        data = self.base()
        chart = data["charts"][0]
        chart["kind"] = "characteristic_curve"
        chart["x"]["quantity"] = "log_exposure"
        chart["y"]["quantity"] = "density"
        (chart if on_chart else chart["curves"][0])["monotonic_exception"] = exception
        return validate_chart_file(data)

    def test_shoulder_exception_rules(self):
        self.assertEqual(self.characteristic({"max_drop": 0.025, "x_from": 0, "reason": "drawn shoulder"}), [])
        for bad in (
            {"max_drop": 0.2, "x_from": 0, "reason": "too loose"},
            {"max_drop": 0.02, "x_from": 0, "reason": " "},
            {"max_drop": 0.02, "reason": "no x_from"},
            {"max_drop": 0.02, "x_from": 0, "reason": "r", "curves": "all"},
        ):
            self.assertTrue(any("monotonic_exception" in e for e in self.characteristic(bad)), bad)
        on_chart = self.characteristic({"max_drop": 0.02, "x_from": 0, "reason": "r"}, on_chart=True)
        self.assertTrue(any("belongs on the curve" in e for e in on_chart), on_chart)

    def test_shoulder_exception_only_on_characteristic_curves(self):
        data = self.base()
        data["charts"][0]["curves"][0]["monotonic_exception"] = {"max_drop": 0.02, "x_from": 500, "reason": "r"}
        self.assertTrue(any("monotonic_exception" in e for e in validate_chart_file(data)))

    def test_axis_quantities_are_fixed_per_chart_kind(self):
        for kind, axis, quantity in (
            ("spectral_dye_density", "y", "wavelength"),
            ("spectral_dye_density", "y", "log_sensitivity"),
            ("characteristic_curve", "x", "wavelength"),
            ("mtf", "y", "density"),
            ("granularity", "x", "log_exposure"),
        ):
            data = self.base()
            chart = data["charts"][0]
            chart["kind"] = kind
            chart[axis]["quantity"] = quantity
            errors = validate_chart_file(data)
            self.assertTrue(any("quantit" in e for e in errors), (kind, axis, quantity, errors))

    def test_unknown_keys_are_rejected(self):
        def edit(where, key, value):
            data = self.base()
            chart = data["charts"][0]
            target = {"file": data, "material": data["materials"]["m"], "chart": chart, "x": chart["x"],
                      "curve": chart["curves"][0], "order_by": chart["order_by"]}[where]
            target[key] = value
            return validate_chart_file(data)

        for where, key in (("file", "version"), ("material", "iso"), ("chart", "monotonic_exceptoin"),
                           ("x", "tolerance"), ("curve", "colour"), ("order_by", "descnding")):
            errors = edit(where, key, 5)
            self.assertTrue(any("unknown keys" in e and key in e for e in errors), (where, key, errors))

    def test_match_rules_must_be_well_formed(self):
        for match, fragment in (
            ({"stroke_colour": [1, 0, 0]}, "stroke_colour"),
            ({}, "non-empty"),
            ({"stroke_color": "red"}, "list of numbers"),
            ({"dash": [3, 1]}, "dash"),
        ):
            data = self.base()
            data["charts"][0]["curves"][0]["match"] = match
            errors = validate_chart_file(data)
            self.assertTrue(any(fragment in e for e in errors), (match, errors))

    def test_chart_id_is_safe_for_file_names(self):
        for cid in ("../escape", "Test_Chart", "a--b", "", 7):
            data = self.base()
            data["charts"][0]["chart_id"] = cid
            self.assertTrue(any("chart_id must be" in e for e in validate_chart_file(data)), cid)

    def test_committed_chart_definitions_are_valid(self):
        registry = load_registry(SOURCES_FILE)
        files = sorted(CHARTS_DIR.glob("*.json"))
        self.assertTrue(files)
        for path in files:
            data = load_chart_file(path, registry)
            self.assertEqual(path.stem, data["doc_id"])



class NonPdfDocumentTests(unittest.TestCase):
    def test_only_pdf_documents_can_be_digitized(self):
        with tempfile.TemporaryDirectory() as tmp:
            csv = Path(tmp) / "cie-ds-x.csv"
            csv.write_text("380,0.1\n", encoding="utf-8")
            doc = {"id": "cie-ds-x", "sha256": hashlib.sha256(csv.read_bytes()).hexdigest()}
            with self.assertRaisesRegex(DigitizeError, "not a PDF"):
                digitize_document({"charts": []}, doc, csv)


class AdvancedVectorFeaturesTests(unittest.TestCase):
    def test_mtf_log_log_resamples_and_renders_overlay(self):
        # Log-x 1..100, log-y 1..100 chart rendered manually in PDF points
        x0, y0, x1, y1 = 100.0, 200.0, 300.0, 360.0
        px = lambda v: x0 + (math.log10(v) / 2.0) * (x1 - x0)
        py = lambda v: y0 + (math.log10(v) / 2.0) * (y1 - y0)
        ticks_x = [1, 2, 5, 10, 20, 50, 100]
        ticks_y = [1, 2, 5, 10, 20, 50, 100]
        ops = [
            f"0 0 0 RG 0.5 w {x0} {y0} {x1 - x0} {y1 - y0} re S",
            *[f"{px(v):.3f} {y0} m {px(v):.3f} {y1} l S" for v in ticks_x[1:-1]],
            *[f"{x0} {py(v):.3f} m {x1} {py(v):.3f} l S" for v in ticks_y[1:-1]],
            *[f"BT /F1 8 Tf {px(v) - 3:.3f} {y0 - 10} Td ({v}) Tj ET" for v in ticks_x],
            *[f"BT /F1 8 Tf {x0 - 16} {py(v) - 3:.3f} Td ({v}) Tj ET" for v in ticks_y],
            f"0.2 0.2 0.8 RG 1.0 w {px(1):.3f} {py(100):.3f} m {px(10):.3f} {py(80):.3f} l {px(100):.3f} {py(20):.3f} l S",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            pdf = Path(tmp) / "mtf.pdf"
            pdf.write_bytes(build_pdf(["\n".join(ops)]))
            page = read_page(pdf, 1)
        spec = {
            "chart_id": "mtf-test",
            "material_id": "m",
            "page": 1,
            "kind": "mtf",
            "title": "MTF",
            "approx_frame": [x0, y0, x1, y1],
            "x": {"quantity": "spatial_frequency", "unit": "cycles/mm", "scale": "log", "range": [1.0, 100.0], "ticks": ticks_x},
            "y": {"quantity": "response", "unit": "%", "scale": "log", "range": [1.0, 100.0], "ticks": ticks_y},
            "curves": [{"label": "visual"}],
            "order_by": {"key": "mean_y", "descending": True, "reason": "single"},
            "conditions": {"printed": "test"},
        }
        res = digitize_chart(spec, page, "doc-1")
        self.assertEqual(res.curves[0].x_step, 1.0)
        self.assertAlmostEqual(res.curves[0].values[0], 100.0, delta=0.5)
        self.assertAlmostEqual(res.curves[0].values[-1], 20.0, delta=0.5)
        svg = render_svg(res)
        self.assertIn("<circle", svg)

    def test_split_subpaths_stitch_fragments_and_ignore_curves(self):
        # Single vector path containing two subpaths + a split fragment + secondary UV lobe
        chart = Chart(x_range=(300.0, 700.0), x_step=100.0, y_range=(0.0, 3.0), y_step=1.0)
        p400, p500, p600, p320, p360 = (
            chart.pt(400, 0.5),
            chart.pt(500, 2.0),
            chart.pt(600, 2.5),
            chart.pt(320, 0.1),
            chart.pt(360, 0.4),
        )
        p500b = chart.pt(500, 0.2)
        main_1 = f"{p400[0]:.2f} {p400[1]:.2f} m {p500[0]:.2f} {p500[1]:.2f} l"
        main_2a = f"{p500b[0]:.2f} {p500b[1]:.2f} m {p600[0]:.2f} {p600[1]:.2f} l"
        main_2b_flat = f"{p600[0]:.2f} {p600[1]:.2f} m {p600[0] + 2.0:.2f} {p600[1]:.2f} l"
        lobe = f"{p320[0]:.2f} {p320[1]:.2f} m {p360[0]:.2f} {p360[1]:.2f} l"
        ops = [
            chart.content(),
            f"0 0 0 RG 1.0 w {main_1} {main_2a} S",
            f"0 0 0 RG 1.0 w {main_2b_flat} S",
            f"0 0 0 RG 1.0 w {lobe} S",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            pdf = Path(tmp) / "split.pdf"
            pdf.write_bytes(build_pdf(["\n".join(ops)]))
            page = read_page(pdf, 1)
        spec = chart.spec(labels=("magenta_forming_layer", "cyan_forming_layer"), kind="spectral_sensitivity")
        spec["split_subpaths"] = True
        spec["stitch_fragments"] = True
        spec["ignore_curves"] = [{"x_range": [310.0, 370.0], "y_range": [0.0, 0.5], "reason": "secondary UV lobe"}]
        spec["order_by"] = {"key": "x_at_max_y", "descending": False, "reason": "peaks L to R"}
        res = digitize_chart(spec, page, "doc-1")
        self.assertEqual([c.label for c in res.curves], ["magenta_forming_layer", "cyan_forming_layer"])
        self.assertGreater(res.curves[1].values[-1], 2.49)

    def test_reversal_characteristic_decreases_and_supports_toe_and_window_exceptions(self):
        rev_pts = [(-3.0, 3.0), (-2.0, 2.0), (-1.0, 0.5), (0.0, 0.2)]
        chart = Chart(x_range=(-3.0, 1.0), x_step=1.0, y_range=(0.0, 3.5), y_step=0.5, curves=[Curve(polyline=rev_pts)])
        spec = chart.spec(labels=("red",), kind="characteristic_curve")
        res = digitize_chart(spec, page_paths(chart), "doc-1", material_type="color_reversal")
        self.assertLess(res.curves[0].check["max_drop"], 0.01)

        toe_dip = [(-3.0, 0.99), (-2.9, 0.96), (-2.0, 1.5), (0.0, 2.5)]
        toe_chart = Chart(x_range=(-3.0, 1.0), x_step=1.0, y_range=(0.0, 3.0), y_step=1.0, curves=[Curve(polyline=toe_dip)])
        toe_spec = toe_chart.spec(labels=("blue",), kind="characteristic_curve")
        toe_spec["curves"][0]["monotonic_exception"] = {"max_drop": 0.035, "x_to": -2.5, "reason": "toe bow"}
        res_toe = digitize_chart(toe_spec, page_paths(toe_chart), "doc-1", material_type="color_negative")
        self.assertAlmostEqual(res_toe.curves[0].check["max_drop"], 0.03, places=3)

        plateau = [(-3.0, 0.2), (-1.0, 2.0), (-0.8, 1.98), (-0.5, 2.02), (0.0, 2.0)]
        p_chart = Chart(x_range=(-3.0, 1.0), x_step=1.0, y_range=(0.0, 3.0), y_step=1.0, curves=[Curve(polyline=plateau)])
        p_spec = p_chart.spec(labels=("g",), kind="characteristic_curve")
        p_spec["curves"][0]["monotonic_exception"] = {"max_drop": 0.025, "x_from": -1.0, "x_to": 0.0, "reason": "plateau"}
        res_win = digitize_chart(p_spec, page_paths(p_chart), "doc-1")
        self.assertAlmostEqual(res_win.curves[0].check["max_drop"], 0.02, places=3)


if __name__ == "__main__":
    unittest.main()
