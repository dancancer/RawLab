"""Find the chart frame and ticks, and calibrate each axis with a linear fit.

Every tick mark or grid line, and both frame edges, is an observation of a labeled axis value.
A least-squares line maps PDF points to the axis value (log10 of it on a log axis). Each
observation must map back within the tolerance of its label; otherwise the chart fails.

The labels come from the chart definition, so the numbers printed next to the ticks are read from
the page's text layer and must agree with them; a definition shifted by a whole tick step would
otherwise calibrate cleanly.
"""

from __future__ import annotations

import math
import re
from dataclasses import dataclass, field

import numpy as np

from .pdfvec import TextToken, VectorPath

# 容差写死在代码里，图表定义不能放宽
WAVELENGTH_TOLERANCE = 0.5
DEFAULT_TOLERANCE = 0.005
AXIS_ALIGNED_EPS = 1e-3
TOUCH_PT = 1.0
FRAME_SNAP_PT = 3.0
FRAME_EDGE_SPREAD_PT = 0.5
# 刻度文字：x 轴的数字整个在框下方、y 轴的数字整个在框左侧，离框边不超过这个距离（点）
LABEL_GAP_PT = 15.0
LABEL_EDGE_PT = 1.0
# 文字中心离观测位置不超过相邻观测最小间距的这个比例，才算这个刻度的标注；
# 只标了隔一个刻度的图，没标的刻度离最近的文字一整个间距，不会被算上
LABEL_NEAR_FRACTION = 0.35
# 至少两个观测的文字对上，轴的平移和缩放才都被印出的数字确认
LABEL_MIN_MATCHED = 2
NUMBER_RE = re.compile(r"[+-]?(?:\d+(?:\.\d*)?|\.\d+)")
PIECEWISE_AFFINE_CAP_FACTOR = 3.0
SMALL_RECT_MIN_SIDE_PT = 20.0
TICK_DEDUP_PT = 0.1


class CalibrationError(RuntimeError):
    pass


def axis_tolerance(axis: str, quantity: str) -> float:
    """The tolerance follows from the axis and its quantity only.

    Wavelength gets the wide 0.5 nm tolerance, so it is allowed on the x axis only; otherwise
    naming a y axis "wavelength" would loosen its tolerance a hundredfold.
    """
    if quantity == "wavelength":
        if axis != "x":
            raise ValueError(f"{axis} axis: quantity 'wavelength' is only allowed on the x axis")
        return WAVELENGTH_TOLERANCE
    return DEFAULT_TOLERANCE


AXIS_KEYS = {
    "quantity", "unit", "scale", "range", "tick_step", "ticks",
    "label_check", "edge_ticks", "piecewise", "tick_side",
}


@dataclass
class AxisSpec:
    quantity: str
    unit: str
    scale: str  # "linear" 或 "log"
    range: tuple[float, float]  # 坐标框两端（左、右或下、上）的标注值
    tick_step: float | None = None
    ticks: list[float] | None = None
    # 不为 None 时不核对刻度文字，值是原因（例如手册把文字转成了轮廓，没有文本层）
    label_check_off_reason: str | None = None
    # 已知的出版物印刷错字（例如把 2.0 印成 20），只放行指定刻度与指定印字，其余刻度照常严格检查
    label_check_ignore: list[dict] = field(default_factory=list)
    edge_ticks: tuple[bool, bool] = (True, True)
    piecewise: bool = False
    tick_side: str = "both"  # "both", "lo", "hi"

    @classmethod
    def from_json(cls, data: dict) -> "AxisSpec":
        # 未知键一律拒绝：写了 "tolerance" 之类以为能生效的键，其实会被悄悄忽略
        unknown = set(data) - AXIS_KEYS
        if unknown:
            raise ValueError(f"unknown keys {sorted(unknown)}; allowed: {sorted(AXIS_KEYS)}")
        scale = data.get("scale", "linear")
        if scale not in ("linear", "log"):
            raise ValueError(f"axis scale must be linear or log, not {scale!r}")
        ticks = data.get("ticks")
        step = data.get("tick_step")
        if ticks is None and step is None:
            raise ValueError("axis needs 'tick_step' or 'ticks'")
        if scale == "log" and ticks is None:
            raise ValueError("a log axis needs an explicit 'ticks' list")
        edge_ticks_raw = data.get("edge_ticks", [True, True])
        if not (
            isinstance(edge_ticks_raw, (list, tuple))
            and len(edge_ticks_raw) == 2
            and all(isinstance(v, bool) for v in edge_ticks_raw)
        ):
            raise ValueError("edge_ticks must be a 2-element list of booleans [lo, hi]")
        edge_ticks = (edge_ticks_raw[0], edge_ticks_raw[1])
        piecewise = data.get("piecewise", False)
        if not isinstance(piecewise, bool):
            raise ValueError("piecewise must be a boolean")
        tick_side = data.get("tick_side", "both")
        if tick_side not in ("both", "lo", "hi"):
            raise ValueError("tick_side must be 'both', 'lo', or 'hi'")
        off_reason = None
        ignore_rules: list[dict] = []
        if "label_check" in data:
            check = data["label_check"]
            if (
                isinstance(check, dict)
                and set(check) == {"enabled", "reason"}
                and check["enabled"] is False
                and isinstance(check["reason"], str)
                and check["reason"].strip()
            ):
                off_reason = check["reason"].strip()
            elif (
                isinstance(check, dict)
                and set(check) == {"ignore"}
                and isinstance(check["ignore"], list)
                and check["ignore"]
            ):
                for item in check["ignore"]:
                    ok_item = (
                        isinstance(item, dict)
                        and set(item) == {"value", "printed", "reason"}
                        and isinstance(item["value"], (int, float))
                        and not isinstance(item["value"], bool)
                        and isinstance(item["printed"], str)
                        and item["printed"].strip()
                        and isinstance(item["reason"], str)
                        and item["reason"].strip()
                    )
                    if not ok_item:
                        raise ValueError(
                            'label_check.ignore entries need {"value": number, "printed": "...", "reason": "..."}'
                        )
                    ignore_rules.append(
                        {"value": float(item["value"]), "printed": item["printed"].strip(), "reason": item["reason"].strip()}
                    )
            else:
                raise ValueError(
                    'label_check can only turn the printed-label check off: {"enabled": false, "reason": "..."} '
                    'or ignore documented misprints: {"ignore": [{"value": ..., "printed": "...", "reason": "..."}]}'
                )
        if "range" in data:
            lo, hi = data["range"]
        elif edge_ticks == (False, False) and ticks is not None:
            lo, hi = ticks[0], ticks[-1]
        else:
            raise ValueError("axis needs 'range' unless edge_ticks is [false, false] with explicit 'ticks'")
        return cls(
            quantity=data["quantity"],
            unit=data["unit"],
            scale=scale,
            range=(float(lo), float(hi)),
            tick_step=None if step is None else float(step),
            ticks=None if ticks is None else [float(t) for t in ticks],
            label_check_off_reason=off_reason,
            label_check_ignore=ignore_rules,
            edge_ticks=edge_ticks,
            piecewise=piecewise,
            tick_side=tick_side,
        )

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
    # 刻度文字核对的结果：{"matched": n, "observations": m} 或 {"skipped": 原因}
    label_check: dict = field(default_factory=dict)
    knots_pos: list[float] | None = None
    knots_val: list[float] | None = None
    affine_max_residual: float | None = None

    @property
    def max_residual(self) -> float:
        return float(max(self.residuals))

    @staticmethod
    def _interp_extrap(arr: np.ndarray, xp: np.ndarray, fp: np.ndarray) -> np.ndarray:
        if len(xp) >= 2 and xp[0] > xp[-1]:
            xp, fp = xp[::-1], fp[::-1]
        out = np.interp(arr, xp, fp)
        if len(xp) >= 2:
            lo_mask = arr < xp[0]
            if np.any(lo_mask):
                s_lo = (fp[1] - fp[0]) / (xp[1] - xp[0])
                out[lo_mask] = fp[0] + s_lo * (arr[lo_mask] - xp[0])
            hi_mask = arr > xp[-1]
            if np.any(hi_mask):
                s_hi = (fp[-1] - fp[-2]) / (xp[-1] - xp[-2])
                out[hi_mask] = fp[-1] + s_hi * (arr[hi_mask] - xp[-1])
        return out

    def to_value(self, pos: np.ndarray) -> np.ndarray:
        """PDF point → axis value in fit space."""
        arr = np.asarray(pos, dtype=float)
        if self.knots_pos is not None and self.knots_val is not None:
            return self._interp_extrap(arr, np.asarray(self.knots_pos, dtype=float), np.asarray(self.knots_val, dtype=float))
        return self.slope * arr + self.intercept

    def to_position(self, value: np.ndarray) -> np.ndarray:
        arr = np.asarray(value, dtype=float)
        if self.knots_pos is not None and self.knots_val is not None:
            return self._interp_extrap(arr, np.asarray(self.knots_val, dtype=float), np.asarray(self.knots_pos, dtype=float))
        return (arr - self.intercept) / self.slope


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
    piece is never taken for a tick. Tiny closed rectangles (cover-up masks) are also ignored.
    """
    out = []
    for path in paths:
        if not path.stroke or not is_structural(path):
            continue
        if len(path.segments) == 4:
            bx0, by0, bx1, by1 = path.bbox()
            if min(bx1 - bx0, by1 - by0) < SMALL_RECT_MIN_SIDE_PT:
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


def _touches_side(ends: tuple[float, float], lo: float, hi: float, side: str) -> bool:
    if side == "lo":
        return any(abs(e - lo) < TOUCH_PT for e in ends)
    if side == "hi":
        return any(abs(e - hi) < TOUCH_PT for e in ends)
    return any(abs(e - lo) < TOUCH_PT or abs(e - hi) < TOUCH_PT for e in ends)


def _dedup_ticks(values: list[float], tol: float = TICK_DEDUP_PT) -> list[float]:
    if not values:
        return []
    ordered = sorted(values)
    clusters: list[list[float]] = [[ordered[0]]]
    for v in ordered[1:]:
        if v - clusters[-1][-1] <= tol:
            clusters[-1].append(v)
        else:
            clusters.append([v])
    return [round(float(np.median(c)), 4) for c in clusters]


def find_ticks(segments, frame: Frame, x_side: str = "both", y_side: str = "both") -> tuple[list[float], list[float]]:
    """Tick marks and grid lines: segments perpendicular to an axis that touch a frame edge."""
    xs, ys = [], []
    for x0, y0, x1, y1 in segments:
        if abs(x0 - x1) < AXIS_ALIGNED_EPS and frame.x0 + TOUCH_PT < x0 < frame.x1 - TOUCH_PT:
            if _touches_side((y0, y1), frame.y0, frame.y1, x_side):
                xs.append(round((x0 + x1) / 2, 4))
        if abs(y0 - y1) < AXIS_ALIGNED_EPS and frame.y0 + TOUCH_PT < y0 < frame.y1 - TOUCH_PT:
            if _touches_side((x0, x1), frame.x0, frame.x1, y_side):
                ys.append(round((y0 + y1) / 2, 4))
    # 同一位置画了两次（可能差 0.001–0.05 pt）只算一个观测
    return _dedup_ticks(xs), _dedup_ticks(ys)


def fit_axis(axis: AxisSpec, edge_lo: float, edge_hi: float, tick_positions: list[float], name: str) -> AxisMap:
    """Fit position → value from the frame edges and the ticks; check every residual."""
    try:
        tolerance = axis_tolerance(name, axis.quantity)
    except ValueError as exc:
        raise CalibrationError(str(exc)) from exc
    if not tick_positions:
        raise CalibrationError(f"{name} axis: no tick marks or grid lines inside the frame")
    labels_available = axis.label_values()
    if axis.edge_ticks == (False, False):
        if axis.ticks is None:
            raise CalibrationError(f"{name} axis: edge_ticks=[false, false] requires explicit 'ticks'")
        if len(tick_positions) != len(labels_available):
            raise CalibrationError(
                f"{name} axis: found {len(tick_positions)} interior ticks ({tick_positions}), "
                f"expected {len(labels_available)} for {axis.ticks}"
            )
        positions = list(tick_positions)
        labels = [float(v) for v in labels_available]
    else:
        lo_val, hi_val = axis.to_fit_space(axis.range[0]), axis.to_fit_space(axis.range[1])
        # 先用坐标框两端粗略换算，再把每个刻度归到最近的标注值
        rough_slope = (hi_val - lo_val) / (edge_hi - edge_lo)
        positions = []
        labels = []
        if axis.edge_ticks[0]:
            positions.append(edge_lo)
            labels.append(lo_val)
        if axis.edge_ticks[1]:
            positions.append(edge_hi)
            labels.append(hi_val)
        for pos in tick_positions:
            rough = lo_val + (pos - edge_lo) * rough_slope
            positions.append(pos)
            labels.append(float(labels_available[np.argmin(np.abs(labels_available - rough))]))
    pos_arr = np.array(positions, dtype=float)
    lab_arr = np.array(labels, dtype=float)
    slope, intercept = np.polyfit(pos_arr, lab_arr, 1)
    residuals = np.abs(slope * pos_arr + intercept - lab_arr)
    max_affine = float(residuals.max())
    if axis.piecewise:
        cap = PIECEWISE_AFFINE_CAP_FACTOR * tolerance
        if max_affine > cap:
            worst = int(np.argmax(residuals))
            raise CalibrationError(
                f"{name} axis: piecewise grid deviates by {max_affine:.4f} at {positions[worst]:.3f} pt "
                f"from linear fit (cap {cap:.4f})"
            )
        order = np.argsort(pos_arr)
        k_pos = pos_arr[order]
        k_val = lab_arr[order]
        if np.any(np.diff(k_pos) <= 0) or np.any(np.diff(k_val) <= 0):
            raise CalibrationError(f"{name} axis: piecewise tick positions and values must be strictly increasing")
        return AxisMap(
            slope=float(slope),
            intercept=float(intercept),
            positions=[float(p) for p in positions],
            labels=[float(v) for v in labels],
            residuals=[0.0 for _ in positions],
            tolerance=tolerance,
            scale=axis.scale,
            knots_pos=[float(p) for p in k_pos],
            knots_val=[float(v) for v in k_val],
            affine_max_residual=max_affine,
        )
    axis_map = AxisMap(
        slope=float(slope),
        intercept=float(intercept),
        positions=[float(p) for p in positions],
        labels=[float(v) for v in labels],
        residuals=[float(r) for r in residuals],
        tolerance=tolerance,
        scale=axis.scale,
    )
    worst = int(np.argmax(residuals))
    if residuals[worst] > tolerance:
        raise CalibrationError(
            f"{name} axis: tick at {positions[worst]:.3f} pt maps {residuals[worst]:.4f} from its label "
            f"{labels[worst]:g} (tolerance {tolerance})"
        )
    return axis_map


def parse_number(text: str) -> float | None:
    """A printed tick label as a number; the typographic minus and en dash count as minus."""
    cleaned = text.strip().replace("\u2212", "-").replace("\u2013", "-")
    return float(cleaned) if NUMBER_RE.fullmatch(cleaned) else None


def _has_overbar(token: TextToken, segments: list[tuple[float, float, float, float]] | None) -> bool:
    """Detect Kodak's historical negative bar notation (e.g., 1̄.0 for -1.0) drawn as a vector stroke above the digit."""
    if not segments:
        return False
    for x0, y0, x1, y1 in segments:
        if abs(y0 - y1) > 0.2:
            continue
        length = abs(x1 - x0)
        if not (1.5 <= length <= 10.0):
            continue
        if not (0.0 < y0 - token.y1 <= 4.0):
            continue
        lo_x, hi_x = min(x0, x1), max(x0, x1)
        if hi_x >= token.x0 - 1.5 and lo_x <= token.x1 + 1.5:
            return True
    return False


def check_tick_labels(
    axis_map: AxisMap,
    axis: AxisSpec,
    frame: Frame,
    texts: list[TextToken],
    name: str,
    segments: list[tuple[float, float, float, float]] | None = None,
) -> dict:
    """Compare the numbers printed next to the ticks with the labels the fit assigned to them."""
    if axis.label_check_off_reason is not None:
        return {"skipped": axis.label_check_off_reason}
    if name == "x":
        band = [
            t
            for t in texts
            if frame.y0 - LABEL_GAP_PT <= t.y1 <= frame.y0 + LABEL_EDGE_PT and t.x1 > frame.x0 and t.x0 < frame.x1
        ]

        def center(t: TextToken) -> float:
            return (t.x0 + t.x1) / 2

    else:
        band = [
            t
            for t in texts
            if frame.x0 - LABEL_GAP_PT <= t.x1 <= frame.x0 + LABEL_EDGE_PT and t.y1 > frame.y0 and t.y0 < frame.y1
        ]

        def center(t: TextToken) -> float:
            return (t.y0 + t.y1) / 2

    numbers = [(t, value) for t in band if (value := parse_number(t.text)) is not None]
    reach = LABEL_NEAR_FRACTION * float(np.min(np.diff(sorted(axis_map.positions))))
    matched = 0
    for pos, label in zip(axis_map.positions, axis_map.labels):
        near = [(abs(center(t) - pos), t, value) for t, value in numbers if abs(center(t) - pos) <= reach]
        if not near:
            continue
        _, token, printed = min(near, key=lambda item: item[0])
        if printed > 0 and _has_overbar(token, segments):
            printed = -printed
        expected = 10.0**label if axis_map.scale == "log" else label
        ignored = any(
            abs(expected - rule["value"]) <= 1e-6 * max(1.0, abs(expected)) and token.text.strip() == rule["printed"]
            for rule in axis.label_check_ignore
        )
        if ignored:
            continue
        if abs(printed - expected) > 1e-6 * max(1.0, abs(expected)):
            raise CalibrationError(
                f"{name} axis: the observation at {pos:.3f} pt is printed as {token.text!r} on the page, "
                f"but the chart definition gives it {expected:g}"
            )
        matched += 1
    if matched < LABEL_MIN_MATCHED:
        raise CalibrationError(
            f"{name} axis: found printed labels for {matched} of {len(axis_map.positions)} ticks, need at least "
            f"{LABEL_MIN_MATCHED}; if the page has no text layer, turn the check off with label_check and a reason"
        )
    return {"matched": matched, "observations": len(axis_map.positions)}


@dataclass
class Calibration:
    frame: Frame
    x: AxisMap
    y: AxisMap


def calibrate(
    paths: list[VectorPath], approx_frame, x_axis: AxisSpec, y_axis: AxisSpec, texts: list[TextToken]
) -> Calibration:
    segments = straight_segments(paths)
    frame = find_frame(segments, approx_frame)
    tick_xs, tick_ys = find_ticks(segments, frame, x_side=x_axis.tick_side, y_side=y_axis.tick_side)
    x = fit_axis(x_axis, frame.x0, frame.x1, tick_xs, "x")
    y = fit_axis(y_axis, frame.y0, frame.y1, tick_ys, "y")
    x.label_check = check_tick_labels(x, x_axis, frame, texts, "x", segments=segments)
    y.label_check = check_tick_labels(y, y_axis, frame, texts, "y", segments=segments)
    return Calibration(frame=frame, x=x, y=y)
