"""Compare our digitized curves with local upstream clones. Report only.

The upstream numbers are read from local clones at run time and never written into the
repository: the report goes to the output directory given on the command line (default
.cache/tmp/film-data/crosscheck/). spectral_film_lut data files are Python modules; they are read
with ast.literal_eval and never imported or executed.
"""

from __future__ import annotations

import ast
import json
import subprocess
from dataclasses import dataclass
from pathlib import Path

import numpy as np

# 提示阈值（计划第 5 节）：超过就要人工看
DENSITY_THRESHOLD = 0.05
LOG_SENSITIVITY_THRESHOLD = 0.1
THRESHOLD = {"density": DENSITY_THRESHOLD, "spectral_density": DENSITY_THRESHOLD, "log_sensitivity": LOG_SENSITIVITY_THRESHOLD}

# 我们的材料 ID → 上游文件
FILM_LAB_PROFILES = {
    "kodak-portra-400": "profiles/kodak_portra_400.json",
    "kodak-endura-premier": "profiles/kodak_endura_premier.json",
}
FILM_LAB_CHARTS = {
    "characteristic_curve": "characteristic",
    "spectral_sensitivity": "spectral_sensitivity",
    "spectral_dye_density": "spectral_dye_density",
}
SFL_FILES = {
    "kodak-portra-400": "src/spectral_film_lut/data/negative_film/kodak_portra_400.py",
    "kodak-endura-premier": "src/spectral_film_lut/data/print_film/kodak_endura_premier.py",
}
# spectral_film_lut 的三通道列表按红、绿、蓝（青、品、黄）排列
SFL_RGB = {
    "characteristic_curve": ("sensiometric_curve", ["red", "green", "blue"]),
    "spectral_sensitivity": ("log_sensitivity", ["cyan_forming_layer", "magenta_forming_layer", "yellow_forming_layer"]),
    "spectral_dye_density": ("spectral_density", ["cyan_dye", "magenta_dye", "yellow_dye"]),
}
SFL_SINGLE = {"midscale_neutral": "d_ref_sd", "minimum_density": "d_min_sd"}


@dataclass
class Upstream:
    name: str
    revision: str
    source_note: str
    curves: dict  # (chart kind, label) → (x array, y array)


def _git_head(path: Path) -> str:
    try:
        return subprocess.check_output(
            ["git", "-C", str(path), "rev-parse", "--short", "HEAD"], text=True, stderr=subprocess.DEVNULL
        ).strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def load_film_lab(clone: Path, material_id: str) -> Upstream | None:
    rel = FILM_LAB_PROFILES.get(material_id)
    if rel is None or not (clone / rel).is_file():
        return None
    profile = json.loads((clone / rel).read_text(encoding="utf-8"))
    curves = {}
    for kind, key in FILM_LAB_CHARTS.items():
        for label, data in profile.get("charts", {}).get(key, {}).get("curves", {}).items():
            curves[(kind, label)] = (np.asarray(data["x"], float), np.asarray(data["y"], float))
    return Upstream("alcedo-film-lab", _git_head(clone), f"{rel}: {profile.get('source_document', '?')}", curves)


def _film_data_keywords(path: Path) -> dict:
    tree = ast.parse(path.read_text(encoding="utf-8"))
    for node in ast.walk(tree):
        if isinstance(node, ast.Call) and getattr(node.func, "id", None) == "FilmData":
            out = {}
            for kw in node.keywords:
                try:
                    out[kw.arg] = ast.literal_eval(kw.value)
                except (ValueError, TypeError, SyntaxError):
                    # 非字面量的参数（函数调用等）不读，也绝不执行
                    continue
            return out
    raise ValueError(f"{path}: no FilmData(...) call")


def _xy(points: dict) -> tuple[np.ndarray, np.ndarray]:
    xs = np.array(sorted(points), dtype=float)
    return xs, np.array([points[x] for x in sorted(points)], dtype=float)


def load_spectral_film_lut(clone: Path, material_id: str) -> Upstream | None:
    rel = SFL_FILES.get(material_id)
    if rel is None or not (clone / rel).is_file():
        return None
    kw = _film_data_keywords(clone / rel)
    curves = {}
    for kind, (key, labels) in SFL_RGB.items():
        for label, points in zip(labels, kw.get(key) or []):
            curves[(kind, label)] = _xy(points)
    for label, key in SFL_SINGLE.items():
        if kw.get(key):
            curves[("spectral_dye_density", label)] = _xy(kw[key])
    return Upstream("spectral_film_lut", _git_head(clone), rel, curves)


def compare(ours_x: np.ndarray, ours_y: np.ndarray, their_x: np.ndarray, their_y: np.ndarray) -> dict | None:
    """Differences on the overlap; the upstream curve is linearly interpolated at our grid points."""
    lo, hi = max(ours_x[0], their_x.min()), min(ours_x[-1], their_x.max())
    inside = (ours_x >= lo - 1e-9) & (ours_x <= hi + 1e-9)
    if inside.sum() < 2:
        return None
    order = np.argsort(their_x)
    theirs = np.interp(ours_x[inside], their_x[order], their_y[order])
    diff = ours_y[inside] - theirs
    worst = int(np.argmax(np.abs(diff)))
    return {
        "overlap": [float(ours_x[inside][0]), float(ours_x[inside][-1])],
        "points": int(inside.sum()),
        "max_abs_diff": float(np.abs(diff).max()),
        "mean_abs_diff": float(np.abs(diff).mean()),
        "mean_signed_diff": float(diff.mean()),
        "x_at_max": float(ours_x[inside][worst]),
        "ours_span": [float(ours_x[0]), float(ours_x[-1])],
        "their_span": [float(their_x.min()), float(their_x.max())],
    }


def run_crosscheck(data_dir: Path, film_lab: Path, sfl: Path, out_dir: Path) -> dict:
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    rows = []
    upstream_info = {}
    for data_path in sorted(Path(data_dir).glob("*.json")):
        material = json.loads(data_path.read_text(encoding="utf-8"))
        mid = material["material_id"]
        sources = [u for u in (load_film_lab(film_lab, mid), load_spectral_film_lut(sfl, mid)) if u is not None]
        for up in sources:
            upstream_info[f"{up.name} / {mid}"] = {"revision": up.revision, "source": up.source_note}
        for chart in material["charts"]:
            quantity = chart["y"]["quantity"]
            threshold = THRESHOLD.get(quantity)
            for curve in chart["curves"]:
                x = curve["x_start"] + curve["x_step"] * np.arange(len(curve["values"]))
                y = np.asarray(curve["values"], float)
                for up in sources:
                    key = (chart["kind"], curve["label"])
                    if key not in up.curves:
                        continue
                    result = compare(x, y, *up.curves[key])
                    if result is None:
                        continue
                    flagged = threshold is not None and result["max_abs_diff"] > threshold
                    rows.append(
                        {
                            "material_id": mid,
                            "chart_id": chart["chart_id"],
                            "kind": chart["kind"],
                            "label": curve["label"],
                            "upstream": up.name,
                            "upstream_revision": up.revision,
                            "quantity": quantity,
                            "threshold": threshold,
                            "flagged": flagged,
                            **result,
                        }
                    )
    report = {"upstreams": upstream_info, "rows": rows}
    json_path = out_dir / "crosscheck.json"
    json_path.write_text(json.dumps(report, indent=1) + "\n", encoding="utf-8")
    md_path = out_dir / "crosscheck.md"
    md_path.write_text(render_markdown(report), encoding="utf-8")
    flagged = sum(r["flagged"] for r in rows)
    report["summary_text"] = f"{len(rows)} comparisons, {flagged} above threshold"
    report["markdown_path"] = str(md_path)
    return report


def render_markdown(report: dict) -> str:
    lines = [
        "# 数字化结果与上游的核对（只作参考，不进仓库）",
        "",
        "差值 = 我们 − 上游，在两条曲线重叠的横轴区间、我们的网格点上比较；上游曲线按线性插值取值。",
        f"提示阈值：密度 {DENSITY_THRESHOLD}，对数感光度 {LOG_SENSITIVITY_THRESHOLD}。",
        "",
        "## 上游版本",
        "",
    ]
    for name, info in report["upstreams"].items():
        lines.append(f"- {name}: `{info['revision']}`，{info['source']}")
    lines += [
        "",
        "## 逐条曲线",
        "",
        "| 材料 | 图表 | 曲线 | 上游 | 重叠区间 | 最大差 | 平均差 | 平均带符号差 | 最大差位置 | 超阈值 |",
        "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |",
    ]
    for r in report["rows"]:
        lines.append(
            f"| {r['material_id']} | {r['kind']} | {r['label']} | {r['upstream']} | "
            f"{r['overlap'][0]:g}–{r['overlap'][1]:g} | {r['max_abs_diff']:.4f} | {r['mean_abs_diff']:.4f} | "
            f"{r['mean_signed_diff']:+.4f} | {r['x_at_max']:g} | {'是' if r['flagged'] else ''} |"
        )
    return "\n".join(lines) + "\n"
