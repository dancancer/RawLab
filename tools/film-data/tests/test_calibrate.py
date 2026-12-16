import math
import tempfile
import unittest
from pathlib import Path

from film_data.calibrate import AxisSpec, CalibrationError, calibrate, parse_number
from film_data.pdfvec import read_page, read_page_paths
from pdfgen import Chart, build_pdf, text_width, with_changes


def page_of(*charts: Chart, extra: str = ""):
    content = "\n".join(c.content() for c in charts) + "\n" + extra
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "t.pdf"
        path.write_bytes(build_pdf([content]))
        return read_page(path, 1)


def run(chart: Chart, *others: Chart, extra: str = "", spec: dict | None = None):
    spec = spec or chart.spec()
    page = page_of(chart, *others, extra=extra)
    return calibrate(
        page.paths,
        spec["approx_frame"],
        AxisSpec.from_json(spec["x"]),
        AxisSpec.from_json(spec["y"]),
        page.texts,
    )


NO_TEXT = {"enabled": False, "reason": "test page without a text layer"}


class CalibrationTests(unittest.TestCase):
    def test_clean_chart_maps_ticks_onto_labels(self):
        calib = run(Chart())
        self.assertEqual((calib.frame.x0, calib.frame.y0, calib.frame.x1, calib.frame.y1), (100, 400, 400, 600))
        self.assertEqual(len(calib.x.positions), 7)  # 两条边 + 5 个刻度
        self.assertEqual(len(calib.y.positions), 6)
        self.assertLess(calib.x.max_residual, 1e-6)
        self.assertLess(calib.y.max_residual, 1e-6)
        self.assertAlmostEqual(float(calib.x.to_value(250.0)), 550.0, places=6)
        self.assertAlmostEqual(float(calib.y.to_value(500.0)), 1.25, places=6)

    def test_grid_lines_count_as_ticks(self):
        calib = run(Chart(grid=True))
        self.assertEqual(len(calib.x.positions), 7)
        self.assertLess(calib.x.max_residual, 1e-6)

    def test_wavelength_tick_moved_beyond_tolerance_fails(self):
        # 300 pt 对应 300 nm：挪 1.5 pt 就是 1.5 nm，超过 0.5 nm 的容差
        with self.assertRaisesRegex(CalibrationError, "x axis"):
            run(Chart(x_shift={2: 1.5}))

    def test_wavelength_tick_moved_within_tolerance_passes(self):
        calib = run(Chart(x_shift={2: 0.2}))
        self.assertLess(calib.x.max_residual, 0.5)
        self.assertGreater(calib.x.max_residual, 0.1)

    def test_density_tick_moved_beyond_tolerance_fails(self):
        # 200 pt 对应 2.5：挪 1 pt 约 0.0125，超过 0.005 的容差
        with self.assertRaisesRegex(CalibrationError, "y axis"):
            run(Chart(y_shift={1: 1.0}))

    def test_wavelength_on_the_y_axis_is_rejected(self):
        # 挪 20 点约是 0.25 的密度；纵轴若借到波长的 0.5 容差，这个错位就会被放过
        chart = Chart(y_shift={1: 20.0})
        spec = chart.spec()
        spec["y"]["quantity"] = "wavelength"
        with self.assertRaisesRegex(CalibrationError, "only allowed on the x axis"):
            run(chart, spec=spec)

    def test_neighbour_chart_on_the_same_baseline_is_ignored(self):
        neighbour = Chart(frame=(420.0, 399.4, 560.0, 600.0), x_range=(0.0, 1.0), x_step=0.5)
        calib = run(Chart(), neighbour)
        self.assertEqual(calib.frame.y0, 400)

    def test_missing_frame_edge_fails(self):
        chart = Chart()
        spec = chart.spec()
        spec["approx_frame"][0] -= 10
        with self.assertRaisesRegex(CalibrationError, "left"):
            run(chart, spec=spec)

    def test_chart_without_ticks_fails(self):
        chart = Chart()
        content = chart.content()
        bare = "\n".join(line for line in content.splitlines() if not line.startswith("0.5 w"))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t.pdf"
            path.write_bytes(build_pdf([bare]))
            paths = read_page_paths(path, 1)
        spec = chart.spec()
        with self.assertRaisesRegex(CalibrationError, "no tick"):
            calibrate(paths, spec["approx_frame"], AxisSpec.from_json(spec["x"]), AxisSpec.from_json(spec["y"]), [])

    def test_log_axis_with_explicit_ticks(self):
        ticks = [1, 2, 5, 10, 20, 50, 100]
        fx0, fx1 = 100.0, 400.0

        def pos(v):
            return fx0 + math.log10(v) / 2 * (fx1 - fx0)

        lines = [f"0.5 w {pos(v):.4f} 400 m {pos(v):.4f} 405 l S" for v in ticks[1:-1]]
        lines += ["0.5 w 100 500 m 105 500 l S"]
        # 印出的刻度数值：x 轴按对数位置，y 轴 0、1、2
        lines += [f"BT /F1 7 Tf {pos(v) - text_width(str(v), 7) / 2:.4f} 390 Td ({v}) Tj ET" for v in ticks]
        lines += [f"BT /F1 7 Tf 88 {400 + 100 * v - 2.5} Td ({v}) Tj ET" for v in (0, 1, 2)]
        content = "0 0 0 RG 1 w 100 400 300 200 re S\n" + "\n".join(lines)

        def page(text):
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "t.pdf"
                path.write_bytes(build_pdf([text]))
                return read_page(path, 1)

        x = AxisSpec.from_json({"quantity": "spatial_frequency", "unit": "cycles/mm", "scale": "log", "range": [1, 100], "ticks": ticks})
        y = AxisSpec.from_json({"quantity": "response", "unit": "%", "range": [0, 2], "tick_step": 1})
        good = page(content)
        calib = calibrate(good.paths, [100, 400, 400, 600], x, y, good.texts)
        self.assertLess(calib.x.max_residual, 1e-6)
        self.assertEqual(calib.x.label_check, {"matched": 7, "observations": 7})
        self.assertAlmostEqual(float(calib.x.to_value(pos(20))), math.log10(20), places=6)
        shifted = page(content.replace(f"{pos(20):.4f} 400 m {pos(20):.4f}", f"{pos(20) + 2:.4f} 400 m {pos(20) + 2:.4f}"))
        with self.assertRaises(CalibrationError):
            calibrate(shifted.paths, [100, 400, 400, 600], x, y, shifted.texts)
        misprinted = page(content.replace("(20) Tj", "(30) Tj"))
        with self.assertRaisesRegex(CalibrationError, "printed as '30'"):
            calibrate(misprinted.paths, [100, 400, 400, 600], x, y, misprinted.texts)

    def test_printed_labels_confirm_both_axes(self):
        calib = run(Chart())
        self.assertEqual(calib.x.label_check, {"matched": 7, "observations": 7})
        self.assertEqual(calib.y.label_check, {"matched": 6, "observations": 6})

    def test_axis_range_shifted_by_a_tick_step_fails(self):
        # 图上印的是 400–700，图表定义写成 450–750：刻度位置照样能拟合，只有印出的数字能发现
        chart = Chart()
        spec = chart.spec()
        spec["x"]["range"] = [450.0, 750.0]
        with self.assertRaisesRegex(CalibrationError, "x axis: .* printed as '400'"):
            run(chart, spec=spec)

    def test_misprinted_labels_fail(self):
        with self.assertRaisesRegex(CalibrationError, "y axis: .* printed as '0.5'"):
            run(Chart(label_offset=(0.0, 0.5)))

    def test_neighbour_chart_labels_are_not_read(self):
        neighbour = Chart(frame=(420.0, 399.4, 560.0, 600.0), x_range=(0.0, 1.0), x_step=0.5)
        calib = run(Chart(), neighbour)
        self.assertEqual(calib.x.label_check, {"matched": 7, "observations": 7})

    def test_missing_labels_fail_unless_turned_off_with_a_reason(self):
        chart = Chart(labels=False)
        with self.assertRaisesRegex(CalibrationError, "found printed labels for 0 of 7"):
            run(chart)
        spec = chart.spec()
        spec["x"]["label_check"] = NO_TEXT
        spec["y"]["label_check"] = NO_TEXT
        calib = run(chart, spec=spec)
        self.assertEqual(calib.x.label_check, {"skipped": NO_TEXT["reason"]})
        self.assertEqual(calib.y.label_check, {"skipped": NO_TEXT["reason"]})

    def test_label_check_can_only_be_turned_off_with_a_reason(self):
        base = Chart().spec()["x"]
        for check in ({"enabled": False}, {"enabled": False, "reason": " "}, {"enabled": True, "reason": "x"}, False):
            with self.assertRaises(ValueError, msg=check):
                AxisSpec.from_json(dict(base, label_check=check))

    def test_parse_number(self):
        self.assertEqual(parse_number("\u22121.0"), -1.0)
        self.assertEqual(parse_number("-4.0"), -4.0)
        self.assertEqual(parse_number(".5"), 0.5)
        self.assertIsNone(parse_number("E4040C"))
        self.assertIsNone(parse_number("0.2>D-min"))

    def test_axis_spec_needs_ticks(self):
        with self.assertRaises(ValueError):
            AxisSpec.from_json({"quantity": "density", "unit": "d", "range": [0, 1]})
        with self.assertRaises(ValueError):
            AxisSpec.from_json({"quantity": "x", "unit": "u", "scale": "log", "range": [1, 10], "tick_step": 1})


if __name__ == "__main__":
    unittest.main()
