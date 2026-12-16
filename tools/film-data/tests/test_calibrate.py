import math
import tempfile
import unittest
from pathlib import Path

from film_data.calibrate import AxisSpec, CalibrationError, calibrate
from film_data.pdfvec import read_page_paths
from pdfgen import Chart, build_pdf, with_changes


def paths_of(*charts: Chart, extra: str = ""):
    content = "\n".join(c.content() for c in charts) + "\n" + extra
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "t.pdf"
        path.write_bytes(build_pdf([content]))
        return read_page_paths(path, 1)


def run(chart: Chart, *others: Chart, extra: str = ""):
    spec = chart.spec()
    return calibrate(
        paths_of(chart, *others, extra=extra),
        spec["approx_frame"],
        AxisSpec.from_json(spec["x"]),
        AxisSpec.from_json(spec["y"]),
    )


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

    def test_neighbour_chart_on_the_same_baseline_is_ignored(self):
        neighbour = Chart(frame=(420.0, 399.4, 560.0, 600.0), x_range=(0.0, 1.0), x_step=0.5)
        calib = run(Chart(), neighbour)
        self.assertEqual(calib.frame.y0, 400)

    def test_missing_frame_edge_fails(self):
        chart = Chart()
        spec = chart.spec()
        spec["approx_frame"][0] -= 10
        with self.assertRaisesRegex(CalibrationError, "left"):
            calibrate(paths_of(chart), spec["approx_frame"], AxisSpec.from_json(spec["x"]), AxisSpec.from_json(spec["y"]))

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
            calibrate(paths, spec["approx_frame"], AxisSpec.from_json(spec["x"]), AxisSpec.from_json(spec["y"]))

    def test_log_axis_with_explicit_ticks(self):
        ticks = [1, 2, 5, 10, 20, 50, 100]
        fx0, fx1 = 100.0, 400.0

        def pos(v):
            return fx0 + math.log10(v) / 2 * (fx1 - fx0)

        lines = [f"0.5 w {pos(v):.4f} 400 m {pos(v):.4f} 405 l S" for v in ticks[1:-1]]
        lines += ["0.5 w 100 500 m 105 500 l S"]
        content = "0 0 0 RG 1 w 100 400 300 200 re S\n" + "\n".join(lines)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t.pdf"
            path.write_bytes(build_pdf([content]))
            paths = read_page_paths(path, 1)
        x = AxisSpec.from_json({"quantity": "spatial_frequency", "unit": "cycles/mm", "scale": "log", "range": [1, 100], "ticks": ticks})
        y = AxisSpec.from_json({"quantity": "response", "unit": "%", "range": [0, 2], "tick_step": 1})
        calib = calibrate(paths, [100, 400, 400, 600], x, y)
        self.assertLess(calib.x.max_residual, 1e-6)
        self.assertAlmostEqual(float(calib.x.to_value(pos(20))), math.log10(20), places=6)
        shifted = content.replace(f"{pos(20):.4f} 400 m {pos(20):.4f}", f"{pos(20) + 2:.4f} 400 m {pos(20) + 2:.4f}")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t.pdf"
            path.write_bytes(build_pdf([shifted]))
            paths = read_page_paths(path, 1)
        with self.assertRaises(CalibrationError):
            calibrate(paths, [100, 400, 400, 600], x, y)

    def test_axis_spec_needs_ticks(self):
        with self.assertRaises(ValueError):
            AxisSpec.from_json({"quantity": "density", "unit": "d", "range": [0, 1]})
        with self.assertRaises(ValueError):
            AxisSpec.from_json({"quantity": "x", "unit": "u", "scale": "log", "range": [1, 10], "tick_step": 1})


if __name__ == "__main__":
    unittest.main()
