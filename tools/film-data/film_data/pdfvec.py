"""Read vector paths from a PDF page with pdfminer.six.

Coordinates are PDF default user space of the page (points, y up, origin at the MediaBox
lower-left corner), with the current transformation matrix already applied.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
from pdfminer.pdfdevice import PDFDevice
from pdfminer.pdfinterp import PDFPageInterpreter, PDFResourceManager
from pdfminer.pdfpage import PDFPage
from pdfminer.utils import apply_matrix_pt

BEZIER_SAMPLES = 64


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


def _dash(value) -> tuple[tuple[float, ...], float]:
    if not value:
        return (), 0.0
    array, phase = value
    try:
        return tuple(round(float(v), 4) for v in (array or [])), round(float(phase or 0), 4)
    except (TypeError, ValueError):
        return (), 0.0


class _PathRecorder(PDFDevice):
    def __init__(self, rsrcmgr: PDFResourceManager) -> None:
        super().__init__(rsrcmgr)
        self.paths: list[VectorPath] = []

    def paint_path(self, graphicstate, stroke, fill, evenodd, path) -> None:
        ctm = self.ctm

        def tr(x: float, y: float) -> np.ndarray:
            return np.array(apply_matrix_pt(ctm, (x, y)), dtype=float)

        subpaths: list[list[Segment]] = []
        current: list[Segment] = []
        start = point = None
        for op in path:
            kind = op[0]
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
                line_width=round(float(graphicstate.linewidth or 0.0), 4),
                dash=_dash(graphicstate.dash),
                subpaths=subpaths,
                order=len(self.paths),
            )
        )


def read_page_paths(pdf_path: Path, page_number: int) -> list[VectorPath]:
    """Return all painted paths of a page. ``page_number`` starts at 1."""
    with open(pdf_path, "rb") as fh:
        for index, page in enumerate(PDFPage.get_pages(fh)):
            if index + 1 != page_number:
                continue
            rotate = int(page.rotate or 0) % 360
            if rotate:
                raise ValueError(f"{pdf_path}: page {page_number} is rotated by {rotate} degrees; not supported")
            rsrcmgr = PDFResourceManager()
            device = _PathRecorder(rsrcmgr)
            PDFPageInterpreter(rsrcmgr, device).process_page(page)
            return device.paths
    raise ValueError(f"{pdf_path}: page {page_number} not found")
