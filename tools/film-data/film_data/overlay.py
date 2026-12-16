"""SVG overlay: the original PDF paths with the resampled points mapped back onto the page."""

from __future__ import annotations

from html import escape

import numpy as np

from .digitize import ChartResult
from .pdfvec import VectorPath

SCALE = 4.0
MARGIN_PT = 14.0
CURVE_COLORS = ("#1f5fd6", "#0f9d58", "#d0021b", "#8e44ad", "#e67e22")
# 标签里带颜色名时用对应的颜色画，免得蓝线标成 red 之类的误读
NAMED_COLORS = {"red": "#d0021b", "green": "#0f9d58", "blue": "#1f5fd6", "cyan": "#0097a7", "magenta": "#c2185b", "yellow": "#b8860b"}


def curve_color(label: str, index: int) -> str:
    for name, color in NAMED_COLORS.items():
        if name in label:
            return color
    return CURVE_COLORS[index % len(CURVE_COLORS)]


def label_summary(check: dict) -> str:
    if "skipped" in check:
        return f"not checked ({check['skipped']})"
    return f"{check['matched']} of {check['observations']} observations match"


def _path_d(path: VectorPath, tx, ty) -> str:
    out = []
    for sub in path.subpaths:
        if not sub:
            continue
        x, y = sub[0].points[0]
        out.append(f"M{tx(x):.2f},{ty(y):.2f}")
        for seg in sub:
            pts = seg.points[1:]
            cmd = "L" if seg.kind == "l" else "C"
            out.append(cmd + " ".join(f"{tx(px):.2f},{ty(py):.2f}" for px, py in pts))
    return " ".join(out)


def render_svg(result) -> str:
    if hasattr(result, "source_image"):
        from .bitmap import render_bitmap_svg

        return render_bitmap_svg(result)
    calib = result.calibration
    frame = calib.frame
    left, bottom = frame.x0 - MARGIN_PT, frame.y0 - MARGIN_PT
    right, top = frame.x1 + MARGIN_PT, frame.y1 + MARGIN_PT
    width, height = (right - left) * SCALE, (top - bottom) * SCALE + 54

    def tx(x):
        return (x - left) * SCALE

    def ty(y):
        return (top - y) * SCALE + 54

    chart = result.chart
    parts = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width:.0f}" height="{height:.0f}" '
        f'viewBox="0 0 {width:.0f} {height:.0f}" font-family="Helvetica, Arial, sans-serif">',
        f'<rect width="100%" height="100%" fill="white"/>',
        f'<text x="8" y="16" font-size="13">{escape(result.doc_id)} p{chart["page"]} {escape(chart["chart_id"])}: '
        f"lines = PDF paths, dots = resampled points mapped back</text>",
        f'<text x="8" y="32" font-size="11">max tick residual x {calib.x.max_residual:.4g} '
        f"(tol {calib.x.tolerance}), y {calib.y.max_residual:.4g} (tol {calib.y.tolerance})</text>",
        f'<text x="8" y="46" font-size="11">printed tick labels: x {escape(label_summary(calib.x.label_check))}, '
        f"y {escape(label_summary(calib.y.label_check))}</text>",
    ]
    # 框内其他路径（网格、刻度、文字轮廓）画成浅灰，便于对照原图
    for path in result.other_paths:
        bx0, by0, bx1, by1 = path.bbox()
        if bx1 < left or bx0 > right or by1 < bottom or by0 > top:
            continue
        stroke = "#bbbbbb" if path.stroke else "none"
        fill = "#e4e4e4" if path.fill and not path.stroke else "none"
        parts.append(f'<path d="{_path_d(path, tx, ty)}" stroke="{stroke}" fill="{fill}" stroke-width="1"/>')
    for pos, label, res in zip(calib.x.positions, calib.x.labels, calib.x.residuals):
        parts.append(f'<line x1="{tx(pos):.2f}" y1="{ty(frame.y0):.2f}" x2="{tx(pos):.2f}" y2="{ty(frame.y0) + 14:.2f}" stroke="#d0021b"/>')
        parts.append(f'<text x="{tx(pos) + 2:.2f}" y="{ty(frame.y0) + 26:.2f}" font-size="10" fill="#d0021b">{label:g} ({res:.2g})</text>')
    for pos, label, res in zip(calib.y.positions, calib.y.labels, calib.y.residuals):
        parts.append(f'<line x1="{tx(frame.x0) - 14:.2f}" y1="{ty(pos):.2f}" x2="{tx(frame.x0):.2f}" y2="{ty(pos):.2f}" stroke="#d0021b"/>')
        parts.append(f'<text x="{tx(frame.x0) - 54:.2f}" y="{ty(pos) - 2:.2f}" font-size="10" fill="#d0021b">{label:g} ({res:.2g})</text>')
    for index, curve in enumerate(result.curves):
        color = curve_color(curve.label, index)
        parts.append(f'<path d="{_path_d(curve.path, tx, ty)}" stroke="{color}" stroke-width="{max(curve.path.line_width, 0.5) * SCALE:.2f}" stroke-opacity="0.35" fill="none"/>')
        parts.append(f'<path d="{_path_d(curve.path, tx, ty)}" stroke="{color}" stroke-width="0.8" fill="none"/>')
        xs = curve.x_start + curve.x_step * np.arange(len(curve.values))
        if calib.x.scale == "log":
            xs = np.log10(xs)
        vals = np.asarray(curve.values, dtype=float)
        if calib.y.scale == "log":
            vals = np.log10(vals)
        px = calib.x.to_position(xs)
        py = calib.y.to_position(vals)
        dots = "".join(f'<circle cx="{tx(a):.2f}" cy="{ty(b):.2f}" r="1.1"/>' for a, b in zip(px, py))
        parts.append(f'<g fill="#ff8c00">{dots}</g>')
        parts.append(f'<text x="{tx(px[-1]) + 4:.2f}" y="{ty(py[-1]):.2f}" font-size="11" fill="{color}">{escape(curve.label)}</text>')
    parts.append("</svg>")
    return "\n".join(parts) + "\n"
