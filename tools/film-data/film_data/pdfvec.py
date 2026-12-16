"""Read vector paths from a PDF page with pdfminer.six.

Coordinates are PDF default user space of the page (points, y up, origin at the MediaBox
lower-left corner), with the current transformation matrix already applied.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
from pdfminer.casting import safe_float
from pdfminer.converter import PDFPageAggregator
from pdfminer.layout import LAParams, LTChar, LTTextLine
from pdfminer.pdfinterp import PDFPageInterpreter, PDFResourceManager
from pdfminer.pdfpage import PDFPage
from pdfminer.pdftypes import dict_value, list_value, resolve1
from pdfminer.psparser import literal_name
from pdfminer.utils import apply_matrix_pt

BEZIER_SAMPLES = 64


class DigitizeError(RuntimeError):
    """数字化失败。定义在最底层的模块里，digitize 从这里导入，避免循环导入。"""


@dataclass
class Segment:
    kind: str  # "l" 直线 或 "c" 三次贝塞尔
    points: np.ndarray  # 直线 2 个点，贝塞尔 4 个点（起点、两个控制点、终点）

    def is_axis_aligned(self, tol: float = 1e-3) -> bool:
        if self.kind != "l":
            return False
        (x0, y0), (x1, y1) = self.points
        return abs(x0 - x1) < tol or abs(y0 - y1) < tol

    def sample(self, samples: int = BEZIER_SAMPLES) -> np.ndarray:
        if self.kind == "l":
            return self.points.copy()
        t = np.linspace(0.0, 1.0, samples + 1)[:, None]
        p0, p1, p2, p3 = self.points
        return (1 - t) ** 3 * p0 + 3 * (1 - t) ** 2 * t * p1 + 3 * (1 - t) * t**2 * p2 + t**3 * p3


@dataclass
class VectorPath:
    stroke: bool
    fill: bool
    stroke_color: tuple[float, ...] | None
    fill_color: tuple[float, ...] | None
    line_width: float
    dash: tuple[tuple[float, ...], float]
    subpaths: list[list[Segment]] = field(default_factory=list)
    order: int = 0  # 在页面内容流中的绘制顺序

    @property
    def segments(self) -> list[Segment]:
        return [s for sub in self.subpaths for s in sub]

    def bbox(self) -> tuple[float, float, float, float]:
        """Extent of the drawn path; Bézier control points can lie outside it and do not count."""
        lines = self.polylines()
        pts = np.concatenate(lines) if lines else np.zeros((1, 2))
        return float(pts[:, 0].min()), float(pts[:, 1].min()), float(pts[:, 0].max()), float(pts[:, 1].max())

    def polylines(self, samples: int = BEZIER_SAMPLES) -> list[np.ndarray]:
        """每个子路径展开成一条稠密折线；贝塞尔段按 samples 等分 t 取点。"""
        out = []
        for sub in self.subpaths:
            if not sub:
                continue
            parts = [sub[0].sample(samples)]
            parts += [seg.sample(samples)[1:] for seg in sub[1:]]
            out.append(np.concatenate(parts))
        return out


def _color(value) -> tuple[float, ...] | None:
    if value is None:
        return None
    if isinstance(value, (int, float)):
        return (round(float(value), 4),)
    try:
        return tuple(round(float(v), 4) for v in value)
    except (TypeError, ValueError):
        # 图案（Pattern）等非数值颜色不参与曲线识别
        return None


def _dash(value, scale: float) -> tuple[tuple[float, ...], float]:
    """虚线数组和相位按用户空间记录，这里按描边时的 CTM 换算到页面空间。"""
    if not value:
        return (), 0.0
    array, phase = value
    try:
        array = [resolve1(v) for v in list_value(resolve1(array) or [])]
        return tuple(round(float(v) * scale, 4) for v in array), round(float(resolve1(phase) or 0) * scale, 4)
    except (TypeError, ValueError):
        return (), 0.0


def _ctm_scale(ctm) -> float:
    # 线宽、虚线是用户空间长度；非等比缩放时没有唯一的页面线宽，取面积缩放的平方根
    a, b, c, d = ctm[:4]
    return math.sqrt(abs(a * d - b * c))


@dataclass
class TextToken:
    """A whitespace-separated piece of a text line, with the box of its glyphs in page points."""

    text: str
    x0: float
    y0: float
    x1: float
    y1: float


@dataclass
class Page:
    paths: list[VectorPath]
    texts: list[TextToken]


class _Interpreter(PDFPageInterpreter):
    """pdfminer's interpreter with Form XObjects and graphics state handled as the PDF spec says.

    - A Form XObject inherits the graphics state at the ``Do`` (colors, line width, dash); pdfminer
      starts the form from the default state.
    - pdfminer lets the form's sub-interpreter change the device CTM and does not restore it, so
      every path after ``Do`` would be drawn through the form's matrix.
    - Line width and dash stay in user space until the path is stroked (pdfminer converts the width
      with the CTM in force at ``w``), and ``gs`` applies ``LW`` and ``D``.
    """

    def __init__(self, rsrcmgr: PDFResourceManager, device) -> None:
        super().__init__(rsrcmgr, device)
        self._inherited = None

    def subinterp(self) -> "_Interpreter":
        interp = super().subinterp()
        interp._inherited = (self.textstate.copy(), self.graphicstate.copy())
        return interp

    def init_state(self, ctm) -> None:
        super().init_state(ctm)
        if self._inherited is not None:
            self.textstate, self.graphicstate = self._inherited[0].copy(), self._inherited[1].copy()

    def do_Do(self, xobjid_arg) -> None:
        try:
            super().do_Do(xobjid_arg)
        finally:
            self.device.set_ctm(self.ctm)

    def do_w(self, linewidth) -> None:
        value = safe_float(linewidth)
        if value is not None:
            self.graphicstate.linewidth = value

    def do_gs(self, name) -> None:
        resources = dict_value(self.resources) if self.resources else {}
        states = dict_value(resolve1(resources.get("ExtGState"))) if "ExtGState" in resources else {}
        params = dict_value(resolve1(states.get(literal_name(name))))
        # 只取会影响曲线识别（match 规则）的线宽和虚线；其余参数与取点无关
        if "LW" in params:
            value = safe_float(resolve1(params["LW"]))
            if value is not None:
                self.graphicstate.linewidth = value
        if "D" in params:
            dash = list_value(resolve1(params["D"]))
            if len(dash) == 2:
                self.graphicstate.dash = (dash[0], dash[1])


class _PathRecorder(PDFPageAggregator):
    """Records painted paths itself and leaves text to pdfminer's layout analysis."""

    def __init__(self, rsrcmgr: PDFResourceManager) -> None:
        # all_texts：Form XObject 里的文字也要组成文本行
        super().__init__(rsrcmgr, laparams=LAParams(all_texts=True))
        self.paths: list[VectorPath] = []

    def paint_path(self, graphicstate, stroke, fill, evenodd, path) -> None:
        ctm = self.ctm
        scale = _ctm_scale(ctm)

        def tr(x: float, y: float) -> np.ndarray:
            return np.array(apply_matrix_pt(ctm, (x, y)), dtype=float)

        subpaths: list[list[Segment]] = []
        current: list[Segment] = []
        start = point = None
        for op in path:
            kind = op[0]
            if kind in ("l", "c", "v", "y") and point is None:
                raise DigitizeError(f"path segment '{kind}' before any 'm' (moveto); the content stream is malformed")
            if kind == "m":
                if current:
                    subpaths.append(current)
                current = []
                start = point = tr(op[1], op[2])
            elif kind == "l":
                end = tr(op[1], op[2])
                current.append(Segment("l", np.stack([point, end])))
                point = end
            elif kind == "c":
                p1, p2, p3 = tr(op[1], op[2]), tr(op[3], op[4]), tr(op[5], op[6])
                current.append(Segment("c", np.stack([point, p1, p2, p3])))
                point = p3
            elif kind == "v":
                # v：第一个控制点与当前点重合
                p2, p3 = tr(op[1], op[2]), tr(op[3], op[4])
                current.append(Segment("c", np.stack([point, point, p2, p3])))
                point = p3
            elif kind == "y":
                # y：第二个控制点与终点重合
                p1, p3 = tr(op[1], op[2]), tr(op[3], op[4])
                current.append(Segment("c", np.stack([point, p1, p3, p3])))
                point = p3
            elif kind == "h":
                if point is not None and start is not None and np.hypot(*(point - start)) > 1e-9:
                    current.append(Segment("l", np.stack([point, start])))
                point = start
        if current:
            subpaths.append(current)
        if not subpaths:
            return
        self.paths.append(
            VectorPath(
                stroke=bool(stroke),
                fill=bool(fill),
                stroke_color=_color(graphicstate.scolor),
                fill_color=_color(graphicstate.ncolor),
                line_width=round(float(graphicstate.linewidth or 0.0) * scale, 4),
                dash=_dash(graphicstate.dash, scale),
                subpaths=subpaths,
                order=len(self.paths),
            )
        )


def _text_tokens(layout) -> list[TextToken]:
    """Split every text line at spaces; a token's box is the union of its glyph boxes."""
    tokens: list[TextToken] = []

    def flush(chars: list[LTChar]) -> None:
        if chars:
            tokens.append(
                TextToken(
                    "".join(c.get_text() for c in chars),
                    min(c.x0 for c in chars),
                    min(c.y0 for c in chars),
                    max(c.x1 for c in chars),
                    max(c.y1 for c in chars),
                )
            )

    def walk(item) -> None:
        if isinstance(item, LTTextLine):
            chars: list[LTChar] = []
            for child in item:
                # 版面分析插入的空格（LTAnno）和真正的空格字符都算分隔
                if isinstance(child, LTChar) and child.get_text().strip():
                    chars.append(child)
                else:
                    flush(chars)
                    chars = []
            flush(chars)
        elif hasattr(item, "__iter__"):
            for child in item:
                walk(child)

    walk(layout)
    return tokens


def read_page(pdf_path: Path, page_number: int) -> Page:
    """Return all painted paths and text tokens of a page. ``page_number`` starts at 1."""
    with open(pdf_path, "rb") as fh:
        for index, page in enumerate(PDFPage.get_pages(fh)):
            if index + 1 != page_number:
                continue
            rotate = int(page.rotate or 0) % 360
            if rotate:
                raise ValueError(f"{pdf_path}: page {page_number} is rotated by {rotate} degrees; not supported")
            rsrcmgr = PDFResourceManager()
            device = _PathRecorder(rsrcmgr)
            _Interpreter(rsrcmgr, device).process_page(page)
            return Page(paths=device.paths, texts=_text_tokens(device.get_result()))
    raise ValueError(f"{pdf_path}: page {page_number} not found")


def read_page_paths(pdf_path: Path, page_number: int) -> list[VectorPath]:
    """Return all painted paths of a page. ``page_number`` starts at 1."""
    return read_page(pdf_path, page_number).paths
