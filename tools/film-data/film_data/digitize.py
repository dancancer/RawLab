"""Chart definitions → digitized curves (data/<material_id>.json) and SVG overlays."""

from __future__ import annotations

import json
import math
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

from . import __version__
from .calibrate import AxisSpec, Calibration, calibrate, is_structural
from .fetch import sha256_file
from .pdfvec import BEZIER_SAMPLES, DigitizeError, Page, Segment, VectorPath, read_page
from .registry import ID_PATTERN

CHART_KINDS = ("spectral_sensitivity", "characteristic_curve", "spectral_dye_density", "mtf", "granularity")
MATERIAL_TYPES = ("color_negative", "color_reversal", "bw_negative", "print_film", "paper")
# 只在这两种横轴上定义了重采样网格；其他图表（MTF、颗粒度）在 A0b 再定
GRID_STEP = {"wavelength": 1.0, "log_exposure": 0.01}
# 每种图表两根轴允许的物理量。容差由轴和物理量决定，名字不能随意写，否则换个名字就能放宽容差；
# MTF、颗粒度还没有定义，在 A0b 补上
AXIS_QUANTITIES = {
    "spectral_sensitivity": {"x": ("wavelength",), "y": ("log_sensitivity",)},
    "characteristic_curve": {"x": ("log_exposure",), "y": ("density",)},
    "spectral_dye_density": {"x": ("wavelength",), "y": ("spectral_density",)},
}
ORDER_KEYS = ("mean_y", "max_y", "min_y", "x_at_max_y", "y_at_min_x", "min_x", "max_x")
CURVE_FRAME_MARGIN_PT = 1.5
CURVE_MIN_EXTENT = 0.05
# 特性曲线允许的回落：画线本身的抖动，与坐标校准的容差同量级
MONOTONIC_NOISE = 0.01
# 图表定义里为某条曲线肩部真实回落开的口子，最多到这个值，并且必须写明原因
MONOTONIC_EXCEPTION_CAP = 0.05
# 例外只管曲线最大值之后的回落：x_from 不能早于最大值所在位置超过这个余量（两个 0.01 的网格步长）
MONOTONIC_EXCEPTION_X_SLACK = 0.02
VALUE_DECIMALS = 4
METHOD = "pdf-vector"
# 图表定义各层允许的键；写错的键会被悄悄忽略（例如 match 里拼错就匹配所有曲线），所以一律拒绝。
# conditions 照抄手册原文，键不固定
FILE_KEYS = {"schema_version", "doc_id", "materials", "charts", "notes"}
MATERIAL_KEYS = {"manufacturer", "product", "type", "density_type", "notes"}
CHART_KEYS = {
    "chart_id", "material_id", "page", "kind", "title", "approx_frame", "x", "y", "curves", "order_by",
    "conditions", "notes",
}
CURVE_KEYS = {"label", "printed_label", "match", "monotonic_exception", "notes"}
MATCH_KEYS = {"stroke_color", "line_width", "dash"}
ORDER_KEYS_ALLOWED = {"key", "descending", "reason"}


def _unknown(where: str, data, allowed: set[str]) -> list[str]:
    if not isinstance(data, dict):
        return [f"{where} must be an object"]
    unknown = set(data) - allowed
    return [f"{where}: unknown keys {sorted(unknown)}; allowed: {sorted(allowed)}"] if unknown else []


def _is_number(value) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def match_errors(match) -> list[str]:
    """A match rule must name at least one known property with a value of the right shape."""
    if not isinstance(match, dict) or not match:
        return ["match must be a non-empty object"]
    errors = _unknown("match", match, MATCH_KEYS)
    if "stroke_color" in match and not (
        isinstance(match["stroke_color"], list) and match["stroke_color"] and all(_is_number(v) for v in match["stroke_color"])
    ):
        errors.append("match.stroke_color must be a list of numbers")
    if "line_width" in match and not _is_number(match["line_width"]):
        errors.append("match.line_width must be a number")
    if "dash" in match:
        dash = match["dash"]
        if not (isinstance(dash, list) and len(dash) == 2 and isinstance(dash[0], list) and all(_is_number(v) for v in dash[0]) and _is_number(dash[1])):
            errors.append("match.dash must be [[dash lengths], phase]")
    return errors


# ---------------------------------------------------------------- chart definitions


def validate_chart_file(data: dict, registry: dict[str, dict] | None = None) -> list[str]:
    errors: list[str] = _unknown("chart file", data, FILE_KEYS)
    if data.get("schema_version") != 1:
        errors.append("schema_version must be 1")
    doc_id = data.get("doc_id")
    if not isinstance(doc_id, str):
        errors.append("doc_id missing")
    elif registry is not None and doc_id not in registry:
        errors.append(f"doc_id {doc_id!r} is not in sources.json")
    materials = data.get("materials")
    if not isinstance(materials, dict) or not materials:
        errors.append("materials must be a non-empty object")
        materials = {}
    for mid, info in materials.items():
        errors += _unknown(f"material {mid}", info, MATERIAL_KEYS)
        if not isinstance(info, dict):
            continue
        for key in ("manufacturer", "product", "type", "density_type"):
            if not isinstance(info.get(key), str) or not info.get(key):
                errors.append(f"material {mid}: missing '{key}'")
        if info.get("type") not in MATERIAL_TYPES:
            errors.append(f"material {mid}: type must be one of {', '.join(MATERIAL_TYPES)}")
        if registry is not None and doc_id in registry and mid not in registry[doc_id]["used_for"]:
            errors.append(f"material {mid}: not listed in used_for of {doc_id}")
    charts = data.get("charts")
    if not isinstance(charts, list) or not charts:
        return errors + ["charts must be a non-empty list"]
    seen = set()
    for chart in charts:
        if not isinstance(chart, dict):
            errors.append("every chart must be an object")
            continue
        cid = chart.get("chart_id", "<missing chart_id>")
        # chart_id 会拼进叠图的文件名，只允许小写字母、数字和连字符
        if not (isinstance(cid, str) and ID_PATTERN.match(cid)):
            errors.append(f"{cid!r}: chart_id must be lowercase letters, digits and single hyphens")
            continue
        if cid in seen:
            errors.append(f"{cid}: duplicate chart_id")
        seen.add(cid)
        errors += _unknown(cid, chart, CHART_KEYS)
        missing = [k for k in ("material_id", "page", "kind", "title", "approx_frame", "x", "y", "curves", "conditions") if k not in chart]
        if missing:
            errors += [f"{cid}: missing '{k}'" for k in missing]
            continue
        if chart["material_id"] not in materials:
            errors.append(f"{cid}: material_id {chart['material_id']!r} is not under materials")
        if chart["kind"] not in CHART_KINDS:
            errors.append(f"{cid}: kind must be one of {', '.join(CHART_KINDS)}")
        if not isinstance(chart["page"], int) or chart["page"] < 1:
            errors.append(f"{cid}: page must be an integer from 1")
        frame = chart["approx_frame"]
        if not (isinstance(frame, list) and len(frame) == 4 and frame[0] < frame[2] and frame[1] < frame[3]):
            errors.append(f"{cid}: approx_frame must be [x0, y0, x1, y1] with x0 < x1 and y0 < y1")
        for axis in ("x", "y"):
            try:
                AxisSpec.from_json(chart[axis]).label_values()
            except (KeyError, TypeError, ValueError) as exc:
                errors.append(f"{cid}: axis {axis}: {exc}")
        errors += [f"{cid}: {e}" for e in axis_quantity_errors(chart["kind"], chart["x"], chart["y"])]
        if not isinstance(chart["curves"], list) or not all(isinstance(c, dict) for c in chart["curves"]):
            errors.append(f"{cid}: curves must be a list of objects")
            continue
        labels = [c.get("label") for c in chart["curves"]]
        if not labels or len(set(labels)) != len(labels) or not all(isinstance(l, str) and l for l in labels):
            errors.append(f"{cid}: curves need unique labels")
        for curve in chart["curves"]:
            errors += _unknown(f"{cid}/{curve.get('label')}", curve, CURVE_KEYS)
            if "match" in curve:
                errors += [f"{cid}/{curve.get('label')}: {e}" for e in match_errors(curve["match"])]
        unmatched = [c for c in chart["curves"] if "match" not in c]
        order = chart.get("order_by")
        if order is not None:
            errors += _unknown(f"{cid}: order_by", order, ORDER_KEYS_ALLOWED)
        if unmatched and not (isinstance(order, dict) and order.get("key") in ORDER_KEYS and order.get("reason")):
            errors.append(f"{cid}: curves without 'match' need order_by with key in {ORDER_KEYS} and a reason")
        if not isinstance(chart["conditions"], dict) or not chart["conditions"]:
            errors.append(f"{cid}: conditions must record the chart's test conditions")
        if "monotonic_exception" in chart:
            errors.append(f"{cid}: monotonic_exception belongs on the curve that needs it, not on the chart")
        for curve in chart["curves"]:
            if "monotonic_exception" in curve:
                errors += [
                    f"{cid}/{curve.get('label')}: {e}"
                    for e in monotonic_exception_errors(chart["kind"], curve["monotonic_exception"])
                ]
    return errors


def monotonic_exception_errors(kind, exception) -> list[str]:
    ok = (
        kind == "characteristic_curve"
        and isinstance(exception, dict)
        and set(exception) == {"max_drop", "x_from", "reason"}
        and isinstance(exception["max_drop"], (int, float))
        and 0 < exception["max_drop"] <= MONOTONIC_EXCEPTION_CAP
        and isinstance(exception["x_from"], (int, float))
        and isinstance(exception["reason"], str)
        and exception["reason"].strip()
    )
    if ok:
        return []
    return [
        f"monotonic_exception needs a characteristic chart and exactly max_drop in (0, {MONOTONIC_EXCEPTION_CAP}], "
        f"x_from and a reason"
    ]


def axis_quantity_errors(kind, x: dict, y: dict) -> list[str]:
    allowed = AXIS_QUANTITIES.get(kind)
    if allowed is None:
        return [f"no axis quantities are defined for kind {kind!r} yet"]
    errors = []
    for name, axis in (("x", x), ("y", y)):
        quantity = axis.get("quantity") if isinstance(axis, dict) else None
        if quantity not in allowed[name]:
            errors.append(f"{kind} chart: {name} quantity must be one of {allowed[name]}, not {quantity!r}")
    return errors


def load_chart_file(path: Path, registry: dict[str, dict] | None = None) -> dict:
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    errors = validate_chart_file(data, registry)
    if errors:
        raise DigitizeError(f"{path}: invalid chart definition:\n  " + "\n  ".join(errors))
    return data


# ---------------------------------------------------------------- curve extraction


def _segment_key(seg: Segment) -> tuple:
    pts = np.round(seg.points, 4)
    forward = tuple(map(tuple, pts))
    backward = tuple(map(tuple, pts[::-1]))
    return min(forward, backward)


def dense_points(path: VectorPath, samples: int = BEZIER_SAMPLES) -> tuple[np.ndarray, dict]:
    """Sample a curve path into one dense polyline in PDF points.

    Segments drawn twice are kept once. Several subpaths are joined in order of x; they must not
    overlap in x, because then the curve would not be a function of x. The widest x gap between
    subpaths is recorded; resampling would bridge it with a straight line, so the caller rejects a
    gap wider than the x tolerance.
    """
    seen: set = set()
    duplicates = 0
    pieces = []
    for sub in path.subpaths:
        parts: list[np.ndarray] = []
        for seg in sub:
            key = _segment_key(seg)
            if key in seen:
                duplicates += 1
                continue
            seen.add(key)
            pts = seg.sample(samples)
            if parts and np.allclose(parts[-1][-1], pts[0], atol=1e-6):
                pts = pts[1:]
            parts.append(pts)
        if parts:
            piece = np.concatenate(parts)
            if piece[-1, 0] < piece[0, 0]:
                piece = piece[::-1]
            pieces.append(piece)
    if not pieces:
        raise DigitizeError("curve path has no segments")
    pieces.sort(key=lambda p: p[:, 0].min())
    gap = 0.0
    for a, b in zip(pieces, pieces[1:]):
        if b[:, 0].min() < a[:, 0].max() - 1e-6:
            raise DigitizeError("curve subpaths overlap in x")
        gap = max(gap, float(b[:, 0].min() - a[:, 0].max()))
    info = {
        "line_segments": sum(1 for s in path.segments if s.kind == "l"),
        "bezier_segments": sum(1 for s in path.segments if s.kind == "c"),
        "subpaths": len(pieces),
        "max_subpath_gap_pt": gap,
        "duplicate_segments_removed": duplicates,
        "stroke_color": list(path.stroke_color) if path.stroke_color else None,
        "line_width_pt": path.line_width,
        "dash": [list(path.dash[0]), path.dash[1]],
    }
    return np.concatenate(pieces), info


def curve_candidates(paths: list[VectorPath], calib: Calibration) -> list[VectorPath]:
    frame = calib.frame
    fw, fh = frame.x1 - frame.x0, frame.y1 - frame.y0
    out = []
    for path in paths:
        if not path.stroke or is_structural(path):
            continue
        bbox = path.bbox()
        if not frame.contains_bbox(bbox, CURVE_FRAME_MARGIN_PT):
            continue
        # 太小的路径是文字里的符号（如度数圈），不是曲线
        if max((bbox[2] - bbox[0]) / fw, (bbox[3] - bbox[1]) / fh) < CURVE_MIN_EXTENT:
            continue
        out.append(path)
    return out


def _matches(path: VectorPath, rule: dict) -> bool:
    if "stroke_color" in rule:
        want = rule["stroke_color"]
        have = path.stroke_color or ()
        if len(want) != len(have) or any(abs(a - b) > 0.01 for a, b in zip(want, have)):
            return False
    if "line_width" in rule and abs(path.line_width - rule["line_width"]) > 0.05:
        return False
    if "dash" in rule:
        array, phase = rule["dash"]
        have_array, have_phase = path.dash
        if len(array) != len(have_array) or any(abs(a - b) > 0.01 for a, b in zip(array, have_array)):
            return False
        if abs(phase - have_phase) > 0.01:
            return False
    return True


def _order_value(points: np.ndarray, key: str) -> float:
    x, y = points[:, 0], points[:, 1]
    return {
        "mean_y": lambda: float(y.mean()),
        "max_y": lambda: float(y.max()),
        "min_y": lambda: float(y.min()),
        "x_at_max_y": lambda: float(x[np.argmax(y)]),
        "y_at_min_x": lambda: float(y[np.argmin(x)]),
        "min_x": lambda: float(x.min()),
        "max_x": lambda: float(x.max()),
    }[key]()


def assign_curves(chart: dict, candidates: list[VectorPath], chart_points: dict[int, np.ndarray]) -> dict[str, VectorPath]:
    curves = chart["curves"]
    if len(candidates) != len(curves):
        raise DigitizeError(f"{chart['chart_id']}: found {len(candidates)} curve paths, expected {len(curves)}")
    assigned: dict[str, VectorPath] = {}
    free = list(candidates)
    for curve in curves:
        if "match" not in curve:
            continue
        bad = match_errors(curve["match"])
        if bad:
            raise DigitizeError(f"{chart['chart_id']}: curve {curve['label']!r}: " + "; ".join(bad))
        hits = [p for p in free if _matches(p, curve["match"])]
        if len(hits) != 1:
            raise DigitizeError(f"{chart['chart_id']}: curve {curve['label']!r} matches {len(hits)} paths, expected 1")
        assigned[curve["label"]] = hits[0]
        free.remove(hits[0])
    rest = [c for c in curves if "match" not in c]
    if rest:
        order = chart["order_by"]
        free.sort(key=lambda p: _order_value(chart_points[p.order], order["key"]), reverse=bool(order.get("descending")))
        for curve, path in zip(rest, free):
            assigned[curve["label"]] = path
    return assigned


# ---------------------------------------------------------------- resampling


def equal_x_jump(x: np.ndarray, y: np.ndarray) -> tuple[float, float]:
    """Largest spread of y among points that share one x, and that x.

    A vertical piece of the drawn line gives two y at one x. Resampling keeps one point per x, so a
    jump there would silently take one side and interpolate across the other.
    """
    x = np.asarray(x, dtype=float)
    y = np.asarray(y, dtype=float)
    order = np.argsort(x, kind="stable")
    xs, ys = x[order], y[order]
    starts = np.concatenate([[True], np.diff(xs) > 1e-9])
    group = np.cumsum(starts) - 1
    high = np.full(group[-1] + 1, -np.inf)
    low = np.full(group[-1] + 1, np.inf)
    np.maximum.at(high, group, ys)
    np.minimum.at(low, group, ys)
    spread = high - low
    worst = int(np.argmax(spread))
    return float(spread[worst]), float(xs[starts][worst])


def resample(x: np.ndarray, y: np.ndarray, step: float) -> tuple[float, np.ndarray, dict]:
    """Linear interpolation on a uniform grid that stays inside the curve's x span.

    No smoothing and no extrapolation: the grid starts at the first multiple of ``step`` at or after
    the curve start and ends at the last one at or before the curve end.
    """
    x = np.asarray(x, dtype=float)
    y = np.asarray(y, dtype=float)
    # 近乎竖直的地方画线会往回退一点；记录回退量，排序后对同一 x 只保留第一个点。
    # 同一 x 上的 y 差别超过纵轴容差时调用方已经报错（equal_x_jump），这里留下的只是同一个点
    backtrack = float(np.max(np.maximum.accumulate(x) - x)) if len(x) else 0.0
    order = np.argsort(x, kind="stable")
    xs, ys = x[order], y[order]
    keep = np.concatenate([[True], np.diff(xs) > 1e-9])
    xs, ys = xs[keep], ys[keep]
    # 端点离网格点不到百万分之一步时算作落在网格点上（浮点误差），插值端点处取的就是曲线端点
    start_index = math.ceil(xs[0] / step - 1e-6)
    stop_index = math.floor(xs[-1] / step + 1e-6)
    if stop_index < start_index:
        raise DigitizeError("curve is shorter than one grid step")
    grid = np.arange(start_index, stop_index + 1) * step
    values = np.interp(grid, xs, ys)
    inside = (xs >= grid[0]) & (xs <= grid[-1])
    grid_error = float(np.abs(np.interp(xs[inside], grid, values) - ys[inside]).max()) if inside.any() else 0.0
    info = {
        "x_min": float(xs[0]),
        "x_max": float(xs[-1]),
        "backtrack_x": backtrack,
        "grid_interpolation_max_error": grid_error,
    }
    return float(start_index * step), values, info


def monotonic_check(values, x_start: float, step: float, exception: dict | None, allowance: float = 0.0) -> tuple[dict, list[str]]:
    """A characteristic curve must not fall by more than the drawing noise.

    A curve's definition may allow a larger fall from ``x_from`` on (a real shoulder roll-off). The
    exception covers only the fall after the curve's maximum: ``x_from`` must lie on the curve and
    not before the maximum (less a small slack), and the part before ``x_from`` still has to meet
    the noise limit. ``allowance`` absorbs the rounding of values read back from a data file.
    """
    values = np.asarray(values, dtype=float)
    drop = np.maximum.accumulate(values) - values
    grid = x_start + step * np.arange(len(values))
    check = {"max_drop": float(drop.max())}
    if exception is None:
        if check["max_drop"] > MONOTONIC_NOISE + allowance:
            return check, [f"characteristic curve falls by {check['max_drop']:.4f}"]
        return check, []
    errors = []
    x_from = exception["x_from"]
    x_at_max = float(grid[int(np.argmax(values))])
    check["x_at_max"] = x_at_max
    if not grid[0] - 1e-9 <= x_from <= grid[-1] + 1e-9:
        errors.append(f"x_from {x_from:g} is outside the curve ({grid[0]:g} to {grid[-1]:g})")
    if x_from < x_at_max - MONOTONIC_EXCEPTION_X_SLACK - 1e-9:
        errors.append(
            f"x_from {x_from:g} is before the curve's maximum at {x_at_max:g} (slack {MONOTONIC_EXCEPTION_X_SLACK}); "
            f"the exception only covers the fall after the maximum"
        )
    before = drop[grid < x_from - 1e-9]
    check["max_drop_before_exception"] = float(before.max()) if len(before) else 0.0
    if check["max_drop_before_exception"] > MONOTONIC_NOISE + allowance:
        errors.append(f"characteristic curve falls by {check['max_drop_before_exception']:.4f} before x_from")
    if check["max_drop"] > exception["max_drop"] + allowance:
        errors.append(f"characteristic curve falls by {check['max_drop']:.4f}, above the allowed {exception['max_drop']}")
    return check, errors


def check_monotonic(values: np.ndarray, x_start: float, step: float, exception: dict | None, name: str) -> dict:
    check, errors = monotonic_check(values, x_start, step, exception)
    if errors:
        raise DigitizeError(f"{name}: " + "; ".join(errors))
    return check


# ---------------------------------------------------------------- one chart


@dataclass
class CurveResult:
    label: str
    path: VectorPath
    x_start: float
    x_step: float
    values: np.ndarray
    check: dict


@dataclass
class ChartResult:
    chart: dict
    doc_id: str
    calibration: Calibration
    curves: list[CurveResult] = field(default_factory=list)
    other_paths: list[VectorPath] = field(default_factory=list)


def digitize_chart(chart: dict, page: Page, doc_id: str) -> ChartResult:
    cid = chart["chart_id"]
    paths = page.paths
    quantity_errors = axis_quantity_errors(chart["kind"], chart["x"], chart["y"])
    if quantity_errors:
        raise DigitizeError(f"{cid}: " + "; ".join(quantity_errors))
    x_axis = AxisSpec.from_json(chart["x"])
    y_axis = AxisSpec.from_json(chart["y"])
    try:
        calib = calibrate(paths, chart["approx_frame"], x_axis, y_axis, page.texts)
    except RuntimeError as exc:
        raise DigitizeError(f"{cid}: {exc}") from exc
    candidates = curve_candidates(paths, calib)
    dense: dict[int, np.ndarray] = {}
    chart_points: dict[int, np.ndarray] = {}
    infos: dict[int, dict] = {}
    for path in candidates:
        try:
            pts, info = dense_points(path)
        except DigitizeError as exc:
            raise DigitizeError(f"{cid}: {exc}") from exc
        dense[path.order] = pts
        infos[path.order] = info
        chart_points[path.order] = np.stack([calib.x.to_value(pts[:, 0]), calib.y.to_value(pts[:, 1])], axis=1)
    assigned = assign_curves(chart, candidates, chart_points)
    step = GRID_STEP[x_axis.quantity]
    result = ChartResult(chart=chart, doc_id=doc_id, calibration=calib)
    for curve in chart["curves"]:
        path = assigned[curve["label"]]
        cx, cy = chart_points[path.order][:, 0], chart_points[path.order][:, 1]
        if x_axis.scale == "log":
            raise DigitizeError(f"{cid}: resampling on a log x axis is not defined")
        # 竖直的一段和子路径之间的空隙都会被插值悄悄抹平，所以在拟合空间里先查
        jump, jump_x = equal_x_jump(cx, cy)
        if jump > calib.y.tolerance:
            raise DigitizeError(
                f"{cid}/{curve['label']}: the drawn curve jumps by {jump:.4f} at x = {jump_x:g} (a vertical "
                f"piece), above the y tolerance {calib.y.tolerance}"
            )
        gap_x = abs(calib.x.slope) * infos[path.order]["max_subpath_gap_pt"]
        if gap_x > calib.x.tolerance:
            raise DigitizeError(
                f"{cid}/{curve['label']}: gap of {gap_x:.4f} in x between subpaths, above the x tolerance "
                f"{calib.x.tolerance}; interpolation would bridge it"
            )
        if y_axis.scale == "log":
            cy = 10.0**cy
        try:
            x_start, values, check = resample(cx, cy, step)
        except DigitizeError as exc:
            raise DigitizeError(f"{cid}/{curve['label']}: {exc}") from exc
        # 回退超过横轴容差说明这条线不是 x 的函数，取点会出错
        if check["backtrack_x"] > calib.x.tolerance:
            raise DigitizeError(f"{cid}/{curve['label']}: curve steps back by {check['backtrack_x']:.4f} in x")
        if chart["kind"] == "characteristic_curve":
            check.update(check_monotonic(values, x_start, step, curve.get("monotonic_exception"), f"{cid}/{curve['label']}"))
        check.update(infos[path.order])
        check["max_jump_at_equal_x"] = jump
        check["max_subpath_gap_x"] = gap_x
        check["dense_points"] = int(len(cx))
        result.curves.append(CurveResult(curve["label"], path, x_start, step, values, check))
    used = {id(c.path) for c in result.curves}
    result.other_paths = [p for p in paths if id(p) not in used]
    return result


# ---------------------------------------------------------------- data files


def _round(value: float, decimals: int = 6) -> float:
    return float(round(value, decimals)) + 0.0


def chart_record(result: ChartResult) -> dict:
    chart, calib = result.chart, result.calibration
    residual = {"x": _round(calib.x.max_residual, 6), "y": _round(calib.y.max_residual, 6)}
    curves = []
    definitions = {c["label"]: c for c in chart["curves"]}
    for curve in result.curves:
        exception = definitions[curve.label].get("monotonic_exception")
        curves.append(
            {
                "label": curve.label,
                **({"monotonic_exception": exception} if exception is not None else {}),
                "x_start": _round(curve.x_start),
                "x_step": curve.x_step,
                "values": [_round(v, VALUE_DECIMALS) for v in curve.values],
                "provenance": {
                    "doc_id": result.doc_id,
                    "page": chart["page"],
                    "chart_id": chart["chart_id"],
                    "max_tick_residual": residual,
                    "tick_labels": {"x": calib.x.label_check, "y": calib.y.label_check},
                    "method": METHOD,
                    "tool_version": __version__,
                },
            }
        )
    frame = calib.frame
    return {
        "chart_id": chart["chart_id"],
        "kind": chart["kind"],
        "title": chart["title"],
        "x": {"quantity": chart["x"]["quantity"], "unit": chart["x"]["unit"]},
        "y": {"quantity": chart["y"]["quantity"], "unit": chart["y"]["unit"]},
        "conditions": chart["conditions"],
        "calibration": {
            "frame_pt": [_round(v, 3) for v in (frame.x0, frame.y0, frame.x1, frame.y1)],
            "x_observations": len(calib.x.positions),
            "y_observations": len(calib.y.positions),
            "x_tolerance": calib.x.tolerance,
            "y_tolerance": calib.y.tolerance,
            "bezier_samples_per_segment": BEZIER_SAMPLES,
        },
        "curves": curves,
    }


def material_record(material_id: str, info: dict, charts: list[dict]) -> dict:
    return {
        "schema_version": 1,
        "material_id": material_id,
        "manufacturer": info["manufacturer"],
        "product": info["product"],
        "type": info["type"],
        "density_type": info["density_type"],
        "note": "Values digitized by RawLab from the manufacturer data sheet named in each curve's provenance.",
        "inferred_rules": [],
        "charts": charts,
    }


def dump_json(obj, indent: int = 0, wrap: int = 12) -> str:
    """JSON with numeric arrays wrapped a few numbers per line, so diffs stay readable."""
    pad = "  " * indent
    inner = "  " * (indent + 1)
    if isinstance(obj, dict):
        if not obj:
            return "{}"
        items = [f"{inner}{json.dumps(k, ensure_ascii=False)}: {dump_json(v, indent + 1, wrap)}" for k, v in obj.items()]
        return "{\n" + ",\n".join(items) + "\n" + pad + "}"
    if isinstance(obj, list):
        if not obj:
            return "[]"
        if all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in obj):
            text = [json.dumps(v) for v in obj]
            if len(text) <= wrap:
                return "[" + ", ".join(text) + "]"
            rows = [", ".join(text[i : i + wrap]) for i in range(0, len(text), wrap)]
            return "[\n" + ",\n".join(inner + r for r in rows) + "\n" + pad + "]"
        items = [inner + dump_json(v, indent + 1, wrap) for v in obj]
        return "[\n" + ",\n".join(items) + "\n" + pad + "]"
    return json.dumps(obj, ensure_ascii=False)


def digitize_document(chart_file: dict, doc: dict, pdf_path: Path) -> list[ChartResult]:
    if Path(pdf_path).suffix.lower() != ".pdf":
        raise DigitizeError(f"{doc['id']}: {Path(pdf_path).name} is not a PDF; only PDF documents can be digitized")
    actual = sha256_file(pdf_path)
    if actual != doc["sha256"]:
        raise DigitizeError(f"{doc['id']}: {pdf_path} has sha256 {actual}, expected {doc['sha256']}")
    pages: dict[int, Page] = {}
    results = []
    for chart in chart_file["charts"]:
        if chart["page"] not in pages:
            pages[chart["page"]] = read_page(pdf_path, chart["page"])
        results.append(digitize_chart(chart, pages[chart["page"]], doc["id"]))
    return results


def write_material_files(chart_file: dict, results: list[ChartResult], data_dir: Path) -> list[Path]:
    """Write data/<material_id>.json; charts from other documents already in the file are kept."""
    data_dir = Path(data_dir)
    data_dir.mkdir(parents=True, exist_ok=True)
    written = []
    doc_id = chart_file["doc_id"]
    for material_id, info in chart_file["materials"].items():
        records = [chart_record(r) for r in results if r.chart["material_id"] == material_id]
        target = data_dir / f"{material_id}.json"
        kept = []
        if target.is_file():
            old = json.loads(target.read_text(encoding="utf-8"))
            kept = [c for c in old.get("charts", []) if any(cv["provenance"]["doc_id"] != doc_id for cv in c["curves"])]
        target.write_text(dump_json(material_record(material_id, info, kept + records)) + "\n", encoding="utf-8")
        written.append(target)
    return written
