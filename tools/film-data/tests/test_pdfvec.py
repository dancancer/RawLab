import tempfile
import unittest
from pathlib import Path

import numpy as np

from film_data.pdfvec import BEZIER_SAMPLES, DigitizeError, read_page_paths
from pdfgen import build_pdf


def read(content: str, page: int = 1, pages: list[str] | None = None, **pdf_options):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "t.pdf"
        path.write_bytes(build_pdf(pages or [content], **pdf_options))
        return read_page_paths(path, page)


class PathReadingTests(unittest.TestCase):
    def test_line_rectangle_and_style(self):
        paths = read("1 0 0 RG 2 w [3 1] 0.5 d 10 20 m 110 20 l S 0.5 G 0 w [] 0 d 5 5 50 40 re S")
        self.assertEqual(len(paths), 2)
        line, rect = paths
        self.assertEqual(line.stroke_color, (1.0, 0.0, 0.0))
        self.assertEqual(line.line_width, 2.0)
        self.assertEqual(line.dash, ((3.0, 1.0), 0.5))
        np.testing.assert_allclose(line.segments[0].points, [[10, 20], [110, 20]])
        self.assertEqual(rect.stroke_color, (0.5,))
        self.assertEqual(len(rect.segments), 4)
        self.assertEqual(rect.bbox(), (5.0, 5.0, 55.0, 45.0))
        self.assertTrue(all(s.is_axis_aligned() for s in rect.segments))

    def test_ctm_is_applied_and_restored(self):
        paths = read("q 2 0 0 3 100 200 cm 0 0 m 10 10 l S Q 0 0 m 10 10 l S")
        np.testing.assert_allclose(paths[0].segments[0].points, [[100, 200], [120, 230]])
        np.testing.assert_allclose(paths[1].segments[0].points, [[0, 0], [10, 10]])

    def test_bezier_sampling_matches_the_cubic(self):
        paths = read("0 0 m 30 90 60 -30 90 60 c S")
        seg = paths[0].segments[0]
        self.assertEqual(seg.kind, "c")
        pts = seg.sample()
        self.assertEqual(len(pts), BEZIER_SAMPLES + 1)
        t = 0.5
        expected_y = 3 * (1 - t) ** 2 * t * 90 + 3 * (1 - t) * t**2 * (-30) + t**3 * 60
        np.testing.assert_allclose(pts[BEZIER_SAMPLES // 2], [45.0, expected_y])
        np.testing.assert_allclose(pts[[0, -1]], [[0, 0], [90, 60]])

    def test_v_and_y_operators_replicate_end_points(self):
        paths = read("0 0 m 20 30 40 0 v 60 10 80 0 y S")
        first, second = paths[0].segments
        np.testing.assert_allclose(first.points, [[0, 0], [0, 0], [20, 30], [40, 0]])
        np.testing.assert_allclose(second.points, [[40, 0], [60, 10], [80, 0], [80, 0]])

    def test_polyline_joins_segments_of_a_subpath(self):
        paths = read("0 0 m 10 0 l 20 10 l 30 10 l S")
        (poly,) = paths[0].polylines()
        np.testing.assert_allclose(poly, [[0, 0], [10, 0], [20, 10], [30, 10]])

    def test_page_selection(self):
        paths = read("", page=2, pages=["0 0 m 1 1 l S", "5 5 m 6 6 l S"])
        np.testing.assert_allclose(paths[0].segments[0].points, [[5, 5], [6, 6]])
        with self.assertRaises(ValueError):
            read("", page=3, pages=["0 0 m 1 1 l S", "5 5 m 6 6 l S"])


class FormXObjectTests(unittest.TestCase):
    def test_form_matrix_does_not_leak_into_the_page(self):
        paths = read("/Fm0 Do 0 0 m 10 10 l S", forms={"Fm0": ("0 0 m 10 10 l S", "[2 0 0 2 0 0]")})
        form, outer = paths
        np.testing.assert_allclose(form.segments[0].points, [[0, 0], [20, 20]])
        np.testing.assert_allclose(outer.segments[0].points, [[0, 0], [10, 10]])

    def test_cm_inside_a_form_does_not_leak_into_the_page(self):
        paths = read("/Fm0 Do 0 0 m 10 10 l S", forms={"Fm0": ("3 0 0 3 50 50 cm 0 0 m 10 10 l S", "[1 0 0 1 0 0]")})
        form, outer = paths
        np.testing.assert_allclose(form.segments[0].points, [[50, 50], [80, 80]])
        np.testing.assert_allclose(outer.segments[0].points, [[0, 0], [10, 10]])

    def test_form_inherits_the_graphics_state(self):
        (path,) = read("1 0 0 RG 3 w [4 2] 0 d /Fm0 Do", forms={"Fm0": ("0 0 m 10 10 l S", "[1 0 0 1 0 0]")})
        self.assertEqual(path.stroke_color, (1.0, 0.0, 0.0))
        self.assertEqual(path.line_width, 3.0)
        self.assertEqual(path.dash, ((4.0, 2.0), 0.0))

    def test_inherited_width_is_scaled_by_the_form_matrix(self):
        # 线宽是用户空间长度：外层 3 w，在 2 倍的 Form 里描边，页面上是 6
        (path,) = read("1 0 0 RG 3 w /Fm0 Do", forms={"Fm0": ("0 0 m 10 10 l S", "[2 0 0 2 0 0]")})
        self.assertEqual(path.line_width, 6.0)

    def test_state_set_inside_a_form_does_not_leak(self):
        paths = read("0 0 1 RG 1 w /Fm0 Do 0 0 m 10 10 l S", forms={"Fm0": ("1 0 0 RG 5 w 0 0 m 10 10 l S", "[1 0 0 1 0 0]")})
        form, outer = paths
        self.assertEqual(form.stroke_color, (1.0, 0.0, 0.0))
        self.assertEqual(outer.stroke_color, (0.0, 0.0, 1.0))
        self.assertEqual(outer.line_width, 1.0)


class LineStyleTests(unittest.TestCase):
    def test_width_and_dash_use_the_ctm_at_stroke_time(self):
        (path,) = read("1 w [6 2] 1 d q 0.5 0 0 0.5 0 0 cm 0 0 m 10 10 l S Q")
        self.assertEqual(path.line_width, 0.5)
        self.assertEqual(path.dash, ((3.0, 1.0), 0.5))

    def test_extgstate_sets_width_and_dash(self):
        (path,) = read("/GS0 gs 0 0 m 10 10 l S", extgstates={"GS0": "<< /Type /ExtGState /LW 3 /D [[4 2] 1] >>"})
        self.assertEqual(path.line_width, 3.0)
        self.assertEqual(path.dash, ((4.0, 2.0), 1.0))

    def test_segment_before_moveto_is_a_digitize_error(self):
        for content in ("10 10 l 20 20 l S", "0 0 10 10 20 0 c S"):
            with self.assertRaisesRegex(DigitizeError, "before any 'm'"):
                read(content)


if __name__ == "__main__":
    unittest.main()
