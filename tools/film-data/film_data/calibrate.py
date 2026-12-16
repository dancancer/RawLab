"""Find the chart frame and ticks, and calibrate each axis with a linear fit.

Every tick mark or grid line, and both frame edges, is an observation of a labeled axis value.
A least-squares line maps PDF points to the axis value (log10 of it on a log axis). Each
observation must map back within the tolerance of its label; otherwise the chart fails.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field

import numpy as np

from .pdfvec import VectorPath

# 容差写死在代码里，图表定义不能放宽
WAVELENGTH_TOLERANCE = 0.5
DEFAULT_TOLERANCE = 0.005
AXIS_ALIGNED_EPS = 1e-3
TOUCH_PT = 1.0
FRAME_SNAP_PT = 3.0
FRAME_EDGE_SPREAD_PT = 0.5


class CalibrationError(RuntimeError):
    pass


@dataclass
class AxisSpec:
    quantity: str
    unit: str
    scale: str  # "linear" 或 "log"
    range: tuple[float, float]  # 坐标框两端（左、右或下、上）的标注值
    tick_step: float | None = None
    ticks: list[float] | None = None

    @classmethod
    def from_json(cls, data: dict) -> "AxisSpec":
        scale = data.get("scale", "linear")
        if scale not in ("linear", "log"):
            raise ValueError(f"axis scale must be linear or log, not {scale!r}")
        ticks = data.get("ticks")
        step = data.get("tick_step")
        if ticks is None and step is None:
            raise ValueError("axis needs 'tick_step' or 'ticks'")
        if scale == "log" and ticks is None:
            raise ValueError("a log axis needs an explicit 'ticks' list")
        lo, hi = data["range"]
        return cls(
            quantity=data["quantity"],
            unit=data["unit"],
            scale=scale,
            range=(float(lo), float(hi)),
            tick_step=None if step is None else float(step),
            ticks=None if ticks is None else [float(t) for t in ticks],
        )

    @property
    def tolerance(self) -> float:
        return WAVELENGTH_TOLERANCE if self.quantity == "wavelength" else DEFAULT_TOLERANCE

    def to_fit_space(self, value: float) -> float:
        return math.log10(value) if self.scale == "log" else value

    def label_values(self) -> np.ndarray:
        """All labeled tick values in fit space (log10 on a log axis)."""
        if self.ticks is not None:
            return np.array([self.to_fit_space(v) for v in self.ticks])
        lo, hi = sorted(self.range)
        count = int(round((hi - lo) / self.tick_step))
        if abs(lo + count * self.tick_step - hi) > 1e-9 * max(1.0, abs(hi)):
            raise ValueError(f"range {self.range} is not a whole number of tick steps {self.tick_step}")
        return lo + self.tick_step * np.arange(count + 1)


@dataclass
class AxisMap:
    slope: float
    intercept: float
    positions: list[float]
    labels: list[float]
    residuals: list[float]
    tolerance: float
    scale: str

    @property
    def max_residual(self) -> float:
        return float(max(self.residuals))

    def to_value(self, pos: np.ndarray) -> np.ndarray:
        """PDF point → axis value in fit space."""
        return self.slope * np.asarray(pos, dtype=float) + self.intercept

    def to_position(self, value: np.ndarray) -> np.ndarray:
        return (np.asarray(value, dtype=float) - self.intercept) / self.slope


@dataclass
class Frame:
    x0: float
    y0: float
    x1: float
    y1: float
    edge_spread: dict = field(default_factory=dict)

    def contains_bbox(self, bbox, margin: float) -> bool:
        bx0, by0, bx1, by1 = bbox
        return (
            bx0 >= self.x0 - margin
            and bx1 <= self.x1 + margin
            and by0 >= self.y0 - margin
            and by1 <= self.y1 + margin
        )


def straight_segments(paths: list[VectorPath]) -> list[tuple[float, float, float, float]]:
    """Segments of stroked paths made only of axis-aligned lines (frames, ticks, grid lines).

    A curve path can contain a horizontal or vertical piece; it is skipped as a whole so that the
    piece is never taken for a tick.
    """
    out = []
    for path in paths:
        if not path.stroke or not is_structural(path):
            continue
        for seg in path.segments:
            (x0, y0), (x1, y1) = seg.points
            out.append((float(x0), float(y0), float(x1), float(y1)))
    return out


def is_structural(path: VectorPath) -> bool:
    return all(seg.is_axis_aligned(AXIS_ALIGNED_EPS) for seg in path.segments)


def find_frame(segments, approx_frame, snap: float = FRAME_SNAP_PT) -> Frame:
    """Snap the approximate frame (x0, y0, x1, y1 in PDF points, y up) to drawn edges."""
    ax0, ay0, ax1, ay1 = approx_frame
    width, height = ax1 - ax0, ay1 - ay0

    def overlap(a0, a1, b0, b1):
        return min(max(a0, a1), b1) - max(min(a0, a1), b0)

    # 边线必须覆盖近似框的大部分，否则同一水平线上的相邻图表会被误认成这张图的边
    vertical = [
        s for s in segments if abs(s[0] - s[2]) < AXIS_ALIGNED_EPS and overlap(s[1], s[3], ay0, ay1) > 0.6 * height
    ]
    horizontal = [
        s for s in segments if abs(s[1] - s[3]) < AXIS_ALIGNED_EPS and overlap(s[0], s[2], ax0, ax1) > 0.6 * width
    ]
    spread = {}

    def snap_edge(values, target, name):
        close = [v for v in values if abs(v - target) <= snap]
        if not close:
            raise CalibrationError(f"no frame edge '{name}' within {snap} pt of {target}")
        spread[name] = float(max(close) - min(close))
        # 同一条边被画了几次时取中位数；几次之间差得太多说明找错了线
        if spread[name] > FRAME_EDGE_SPREAD_PT:
            raise CalibrationError(f"frame edge '{name}' is ambiguous: candidates {sorted(close)}")
        return float(np.median(close))

    frame = Frame(
        snap_edge([s[0] for s in vertical], ax0, "left"),
        snap_edge([s[1] for s in horizontal], ay0, "bottom"),
        snap_edge([s[0] for s in vertical], ax1, "right"),
        snap_edge([s[1] for s in horizontal], ay1, "top"),
    )
    frame.edge_spread = spread
    return frame


def find_ticks(segments, frame: Frame) -> tuple[list[float], list[float]]:
    """Tick marks and grid lines: segments perpendicular to an axis that touch a frame edge."""
    xs, ys = [], []
    for x0, y0, x1, y1 in segments:
        if abs(x0 - x1) < AXIS_ALIGNED_EPS and frame.x0 + TOUCH_PT < x0 < frame.x1 - TOUCH_PT:
            ends = (y0, y1)
            if any(abs(e - frame.y0) < TOUCH_PT or abs(e - frame.y1) < TOUCH_PT for e in ends):
                xs.append(round((x0 + x1) / 2, 4))
        if abs(y0 - y1) < AXIS_ALIGNED_EPS and frame.y0 + TOUCH_PT < y0 < frame.y1 - TOUCH_PT:
            ends = (x0, x1)
            if any(abs(e - frame.x0) < TOUCH_PT or abs(e - frame.x1) < TOUCH_PT for e in ends):
                ys.append(round((y0 + y1) / 2, 4))
    # 同一位置画了两次（例如上下两边都有刻度）只算一个观测
    return sorted(set(xs)), sorted(set(ys))


def fit_axis(axis: AxisSpec, edge_lo: float, edge_hi: float, tick_positions: list[float], name: str) -> AxisMap:
    """Fit position → value from the frame edges and the ticks; check every residual."""
    if not tick_positions:
        raise CalibrationError(f"{name} axis: no tick marks or grid lines inside the frame")
    lo_val, hi_val = axis.to_fit_space(axis.range[0]), axis.to_fit_space(axis.range[1])
    labels_available = axis.label_values()
    # 先用坐标框两端粗略换算，再把每个刻度归到最近的标注值
    rough_slope = (hi_val - lo_val) / (edge_hi - edge_lo)
    positions = [edge_lo, edge_hi] + list(tick_positions)
    labels = [lo_val, hi_val]
    for pos in tick_positions:
        rough = lo_val + (pos - edge_lo) * rough_slope
        labels.append(float(labels_available[np.argmin(np.abs(labels_available - rough))]))
    pos_arr = np.array(positions)
    lab_arr = np.array(labels)
    slope, intercept = np.polyfit(pos_arr, lab_arr, 1)
    residuals = np.abs(slope * pos_arr + intercept - lab_arr)
    axis_map = AxisMap(
        slope=float(slope),
        intercept=float(intercept),
        positions=[float(p) for p in positions],
        labels=[float(v) for v in labels],
        residuals=[float(r) for r in residuals],
        tolerance=axis.tolerance,
        scale=axis.scale,
    )
    worst = int(np.argmax(residuals))
    if residuals[worst] > axis.tolerance:
        raise CalibrationError(
            f"{name} axis: tick at {positions[worst]:.3f} pt maps {residuals[worst]:.4f} from its label "
            f"{labels[worst]:g} (tolerance {axis.tolerance})"
        )
    return axis_map


@dataclass
class Calibration:
    frame: Frame
    x: AxisMap
    y: AxisMap


def calibrate(paths: list[VectorPath], approx_frame, x_axis: AxisSpec, y_axis: AxisSpec) -> Calibration:
    segments = straight_segments(paths)
    frame = find_frame(segments, approx_frame)
    tick_xs, tick_ys = find_ticks(segments, frame)
    return Calibration(
        frame=frame,
        x=fit_axis(x_axis, frame.x0, frame.x1, tick_xs, "x"),
        y=fit_axis(y_axis, frame.y0, frame.y1, tick_ys, "y"),
    )
