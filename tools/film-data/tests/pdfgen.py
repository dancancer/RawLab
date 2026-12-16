"""Small hand-written PDFs for the tests: a chart frame, ticks and curves of known shape."""

from __future__ import annotations

import copy
from dataclasses import dataclass, field

import numpy as np


FONT = "/Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >> >>"


def build_pdf(
    pages: list[str],
    size: tuple[float, float] = (612, 792),
    forms: dict[str, tuple[str, str]] | None = None,
    extgstates: dict[str, str] | None = None,
) -> bytes:
    """A minimal PDF with one content stream per page.

    ``forms`` maps a name to (content stream, /Matrix) of a Form XObject; ``extgstates`` maps a name
    to an ExtGState dictionary. Both, and the Helvetica font /F1, are in every page's resources.
    """
    objects: list[bytes] = []
    n_pages = len(pages)
    forms = forms or {}
    objects.append(b"<< /Type /Catalog /Pages 2 0 R >>")
    page_ids = [3 + 2 * i for i in range(n_pages)]
    form_ids = {name: 3 + 2 * n_pages + i for i, name in enumerate(forms)}
    kids = " ".join(f"{pid} 0 R" for pid in page_ids)
    objects.append(f"<< /Type /Pages /Kids [{kids}] /Count {n_pages} >>".encode())
    resources = [FONT]
    if forms:
        resources.append("/XObject << " + " ".join(f"/{n} {i} 0 R" for n, i in form_ids.items()) + " >>")
    if extgstates:
        resources.append("/ExtGState << " + " ".join(f"/{n} {d}" for n, d in extgstates.items()) + " >>")
    for i, content in enumerate(pages):
        stream = content.encode("latin-1")
        objects.append(
            f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {size[0]} {size[1]}] "
            f"/Contents {page_ids[i] + 1} 0 R /Resources << {' '.join(resources)} >> >>".encode()
        )
        objects.append(b"<< /Length %d >>\nstream\n" % len(stream) + stream + b"\nendstream")
    for content, matrix in forms.values():
        stream = content.encode("latin-1")
        head = f"<< /Type /XObject /Subtype /Form /BBox [0 0 {size[0]} {size[1]}] /Matrix {matrix} /Resources << {FONT} >> /Length {len(stream)} >>"
        objects.append(head.encode() + b"\nstream\n" + stream + b"\nendstream")
    out = bytearray(b"%PDF-1.4\n")
    offsets = []
    for number, body in enumerate(objects, start=1):
        offsets.append(len(out))
        out += b"%d 0 obj\n" % number + body + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    for off in offsets:
        out += b"%010d 00000 n \n" % off
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, xref)
    return bytes(out)


@dataclass
class Curve:
    """A curve in chart units: a list of cubic Bézier control-point quadruples or polyline points."""

    beziers: list[list[tuple[float, float]]] = field(default_factory=list)
    polyline: list[tuple[float, float]] = field(default_factory=list)
    pieces: list[list[tuple[float, float]]] = field(default_factory=list)  # 一条路径里的几个折线子路径
    rgb: tuple[float, float, float] = (0.0, 0.0, 0.0)
    width: float = 0.96
    dash: str = "[] 0"
    repeat_first_segment: bool = False


@dataclass
class Chart:
    frame: tuple[float, float, float, float] = (100.0, 400.0, 400.0, 600.0)  # x0, y0, x1, y1（PDF 点）
    x_range: tuple[float, float] = (400.0, 700.0)
    x_step: float = 50.0
    y_range: tuple[float, float] = (0.0, 2.5)
    y_step: float = 0.5
    grid: bool = False
    x_shift: dict = field(default_factory=dict)  # 刻度序号 → 平移（点）
    y_shift: dict = field(default_factory=dict)
    curves: list[Curve] = field(default_factory=list)
    labels: bool = True  # 在框边和每个刻度旁印出数值（Helvetica 文字）
    label_offset: tuple[float, float] = (0.0, 0.0)  # 印出的 x、y 数值整体加上这个量，模拟标注错位

    def pt(self, x: float, y: float) -> tuple[float, float]:
        fx0, fy0, fx1, fy1 = self.frame
        (x0, x1), (y0, y1) = self.x_range, self.y_range
        return fx0 + (x - x0) / (x1 - x0) * (fx1 - fx0), fy0 + (y - y0) / (y1 - y0) * (fy1 - fy0)

    def x_ticks(self) -> list[float]:
        x0, x1 = self.x_range
        n = int(round((x1 - x0) / self.x_step))
        return [x0 + i * self.x_step for i in range(1, n)]

    def y_ticks(self) -> list[float]:
        y0, y1 = self.y_range
        n = int(round((y1 - y0) / self.y_step))
        return [y0 + i * self.y_step for i in range(1, n)]

    def label_ops(self) -> list[str]:
        """Tick labels as text: centered under the x ticks, right-aligned left of the y ticks."""
        fx0, fy0, _, _ = self.frame
        size = 7.0
        ops = ["0 g"]
        for value in [self.x_range[0], *self.x_ticks(), self.x_range[1]]:
            text = f"{value + self.label_offset[0]:g}"
            px = self.pt(value, self.y_range[0])[0] - text_width(text, size) / 2
            ops.append(f"BT /F1 {size} Tf {px:.3f} {fy0 - 10:.3f} Td ({text}) Tj ET")
        for value in [self.y_range[0], *self.y_ticks(), self.y_range[1]]:
            text = f"{value + self.label_offset[1]:g}"
            py = self.pt(self.x_range[0], value)[1]
            ops.append(f"BT /F1 {size} Tf {fx0 - 4 - text_width(text, size):.3f} {py - 2.5:.3f} Td ({text}) Tj ET")
        return ops

    def content(self) -> str:
        fx0, fy0, fx1, fy1 = self.frame
        ops = ["q", "0 0 0 RG 1 w [] 0 d", f"{fx0} {fy0} {fx1 - fx0} {fy1 - fy0} re S"]
        for i, value in enumerate(self.x_ticks()):
            px = self.pt(value, self.y_range[0])[0] + self.x_shift.get(i, 0.0)
            top = fy1 if self.grid else fy0 + 5
            ops.append(f"0.5 w {px:.4f} {fy0} m {px:.4f} {top} l S")
        for i, value in enumerate(self.y_ticks()):
            py = self.pt(self.x_range[0], value)[1] + self.y_shift.get(i, 0.0)
            right = fx1 if self.grid else fx0 + 5
            ops.append(f"0.5 w {fx0} {py:.4f} m {right} {py:.4f} l S")
        if self.labels:
            ops += self.label_ops()
        for curve in self.curves:
            ops.append(f"{curve.rgb[0]} {curve.rgb[1]} {curve.rgb[2]} RG {curve.width} w {curve.dash} d")
            if curve.beziers:
                start = self.pt(*curve.beziers[0][0])
                parts = [f"{start[0]:.4f} {start[1]:.4f} m"]
                for index, quad in enumerate(curve.beziers):
                    pts = [self.pt(*p) for p in quad[1:]]
                    seg = " ".join(f"{a:.4f} {b:.4f}" for a, b in pts) + " c"
                    parts.append(seg)
                    if index == 0 and curve.repeat_first_segment:
                        back = self.pt(*quad[0])
                        parts.append(f"{back[0]:.4f} {back[1]:.4f} m")
                        parts.append(seg)
                ops.append(" ".join(parts) + " S")
            else:
                parts = []
                for piece in curve.pieces or [curve.polyline]:
                    pts = [self.pt(*p) for p in piece]
                    parts += [f"{pts[0][0]:.4f} {pts[0][1]:.4f} m"] + [f"{a:.4f} {b:.4f} l" for a, b in pts[1:]]
                ops.append(" ".join(parts) + " S")
        ops.append("Q")
        return "\n".join(ops)

    def spec(self, chart_id: str = "test-chart", labels=("a",), order_key: str = "mean_y", kind: str = "spectral_dye_density") -> dict:
        fx0, fy0, fx1, fy1 = self.frame
        x_quantity = "wavelength" if kind != "characteristic_curve" else "log_exposure"
        y_quantity = {"characteristic_curve": "density", "spectral_sensitivity": "log_sensitivity"}.get(kind, "spectral_density")
        return {
            "chart_id": chart_id,
            "material_id": "test-material",
            "page": 1,
            "kind": kind,
            "title": "Test chart",
            "approx_frame": [fx0 + 0.7, fy0 - 0.6, fx1 - 0.5, fy1 + 0.8],
            "x": {"quantity": x_quantity, "unit": "nm", "scale": "linear", "range": list(self.x_range), "tick_step": self.x_step},
            "y": {"quantity": y_quantity, "unit": "density", "scale": "linear", "range": list(self.y_range), "tick_step": self.y_step},
            "curves": [{"label": label} for label in labels],
            "order_by": {"key": order_key, "descending": True, "reason": "test"},
            "conditions": {"printed": "test"},
        }


def text_width(text: str, size: float) -> float:
    # Helvetica 的字宽（千分之一字号）：数字 556，减号 333，小数点 278
    widths = {"-": 333, ".": 278}
    return sum(widths.get(ch, 556) for ch in text) * size / 1000


def bezier_y(quad: list[tuple[float, float]], x: np.ndarray) -> np.ndarray:
    """y(x) of a cubic Bézier whose control points are equally spaced in x (so x is linear in t)."""
    (x0, y0), (_, y1), (_, y2), (x3, y3) = quad
    t = (np.asarray(x, float) - x0) / (x3 - x0)
    return (1 - t) ** 3 * y0 + 3 * (1 - t) ** 2 * t * y1 + 3 * (1 - t) * t**2 * y2 + t**3 * y3


def even_quad(x0: float, x3: float, ys: tuple[float, float, float, float]) -> list[tuple[float, float]]:
    step = (x3 - x0) / 3
    return [(x0 + i * step, ys[i]) for i in range(4)]


def with_changes(chart: Chart, **changes) -> Chart:
    out = copy.deepcopy(chart)
    for key, value in changes.items():
        setattr(out, key, value)
    return out
