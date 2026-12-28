#!/usr/bin/env python3
"""Look-first tuning loop for an agent that can see images.

One work directory per photo. Every command writes a JPEG to look at and prints short JSON, so the agent decides by eye
and the program does the arithmetic (white balance from a neutral patch, side-by-side sheets, recipe output).
Only the camera original is read; nothing is written to RawLab's own data.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import struct
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from agent_discovery import AgentError, discover_cli, load_catalog, probe_cli_capabilities, run_cli_json  # noqa: E402
from agent_serializers import to_edit_json  # noqa: E402
from agent_spec_norm import normalize_spec  # noqa: E402

try:
    from PIL import Image, ImageDraw
except ImportError:
    Image = ImageDraw = None

PARALLEL = 3        # one render already uses several cores
WORK_EDGE = 1024
KEYS = {"exposure": "exposure_ev", "temp": "temperature_kelvin", "blacks": "black_point", "whites": "white_point"}


def _linear(v: float) -> float:
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


LINEAR = [_linear(i / 255) for i in range(256)]


class Session:
    def __init__(self, work: str, cli: str | None = None, new: bool = False):
        self.dir = Path(work)
        self.path = self.dir / "session.json"
        self.data = json.loads(self.path.read_text("utf-8")) if self.path.exists() else {}
        if not new and "edits" not in self.data:
            raise AgentError("not_started", f"Nothing in {work} yet. Run start first.")
        self.cli = discover_cli(cli or self.data.get("cli"))
        if not self.cli:
            raise AgentError("missing_cli", "sony2fuji not found. Pass --cli or set RAWLAB_CLI.")

    def save(self) -> None:
        self.dir.mkdir(parents=True, exist_ok=True)
        self.path.write_text(json.dumps(self.data, ensure_ascii=False, indent=2) + "\n", "utf-8")

    def recipe(self, spec: dict) -> dict:
        """UI-unit spec -> Edit JSON on the newest exposure mode and pipeline this RawLab supports."""
        spec = dict(spec)
        spec.setdefault("exposure_mode", "preview")
        doc = to_edit_json(normalize_spec(spec, self.data["input"], [], load_catalog()), "/unused.jpg", schema_version=25)
        doc["processing"]["version"] = self.data["processing_version"]
        if self.data["exposure_mode"] == "preview_display" and doc["input"]["type"] == "raw":
            doc["schema_version"] = 29
            doc["edits"]["exposure"]["mode"] = "preview_display"
        return doc

    def render(self, spec: dict, edge: int = WORK_EDGE) -> Image.Image:
        with tempfile.TemporaryDirectory(prefix="rawlab-tune-") as tmp:
            recipe, out = os.path.join(tmp, "r.json"), os.path.join(tmp, "p.png")
            Path(recipe).write_text(json.dumps(self.recipe(spec)), "utf-8")
            run_cli_json(self.cli, ["--recipe", recipe, "--preview", out, "--long-edge", str(edge), "--json"])
            with Image.open(out) as im:
                return im.convert("RGB")

    def render_many(self, specs: list[dict], edge: int = WORK_EDGE) -> list[Image.Image]:
        with ThreadPoolExecutor(PARALLEL) as pool:
            return list(pool.map(lambda s: self.render(s, edge), specs))


def stats(im: Image.Image) -> dict:
    """The few numbers worth reading next to the picture."""
    small = im.copy()
    small.thumbnail((400, 400))
    px = list(small.get_flattened_data())
    lum = sorted(0.2126 * r + 0.7152 * g + 0.0722 * b for r, g, b in px)
    n = len(lum)
    at = lambda q: round(lum[min(n - 1, int(q * n))])
    return {"p5": at(0.05), "median": at(0.5), "p95": at(0.95), "p99": at(0.99),
            "white_clip_pct": round(100 * sum(min(p) >= 252 for p in px) / n, 2),
            "black_clip_pct": round(100 * sum(max(p) <= 3 for p in px) / n, 2)}


def sheet(images: list[Image.Image], labels: list[str], path: Path, width: int = 1600) -> None:
    w0, h0 = images[0].size
    cols = min(len(images), 2 if len(images) <= 2 and w0 < 1.2 * h0 or len(images) == 4 else 3 if w0 >= h0 else 4)
    if len(images) == 2 and w0 >= 1.2 * h0:
        cols = 1
        width = 1100
    w = (width - 8 * (cols - 1)) // cols
    shapes = {round(im.height / im.width, 1) for im in images}
    h = round(h0 * w / w0) if len(shapes) == 1 else round(w * min(1.0, max(shapes)))
    rows = -(-len(images) // cols)
    out = Image.new("RGB", (width, rows * (h + 26)), (118, 118, 118))
    d = ImageDraw.Draw(out)
    for i, (im, label) in enumerate(zip(images, labels)):
        x, y = (i % cols) * (w + 8), (i // cols) * (h + 26)
        size = 17
        while size > 10 and d.textlength(label, font_size=size) > w - 12:
            size -= 1
        while d.textlength(label, font_size=size) > w - 12:
            label = label[:-2]
        d.text((x + 6, y + 4), label, fill="white", font_size=size)
        k = min(w / im.width, h / im.height)
        fit = im.resize((max(1, round(im.width * k)), max(1, round(im.height * k))), Image.LANCZOS)
        out.paste(fit, (x + (w - fit.width) // 2, y + 26 + (h - fit.height) // 2))
    out.save(path, quality=90)


def parse_edits(items: list[str]) -> dict:
    out: dict = {}
    for item in items:
        key, sep, value = item.partition("=")
        if not sep:
            raise AgentError("bad_edit", f"Expected name=value, got '{item}'.")
        target = out
        *parents, leaf = KEYS.get(key, key).split(".")
        for p in parents:
            target = target.setdefault(p, {})
        target[leaf] = json.loads(value)
    return out


def merge(base: dict, change: dict) -> dict:
    out = dict(base)
    for k, v in change.items():
        out[k] = merge(out[k], v) if isinstance(v, dict) and isinstance(out.get(k), dict) else v
    return out


def patch(im: Image.Image, box: tuple[float, ...], kind: str) -> tuple[float, float, float, int]:
    """Mean linear RGB of a normalized box: brightest trustworthy quarter for 'white', the middle half for 'gray'.

    Near-white pixels are left out: one sensor channel may already be full there, so their color is not real.
    """
    w, h = im.size
    x0, y0, x1, y1 = box
    crop = im.crop((int(x0 * w), int(y0 * h), max(int(x1 * w), int(x0 * w) + 2), max(int(y1 * h), int(y0 * h) + 2)))
    px = sorted((p for p in crop.get_flattened_data() if 12 < max(p) < 236), key=sum)
    if len(px) < 4:
        raise AgentError("bad_patch", f"Box {box} is nearly white or black in camera, so its color cannot be trusted; choose another neutral.")
    n = len(px)
    px = px[-max(4, n // 4):] if kind == "white" else px[n // 4:max(n // 4 + 4, 3 * n // 4)]
    return tuple(sum(LINEAR[p[c]] for p in px) / len(px) for c in range(3)) + (len(px),)


def parse_box(raw: str) -> tuple[float, float, float, float]:
    try:
        x0, y0, x1, y1 = (float(v) for v in raw.split(","))
    except ValueError:
        x0 = y0 = x1 = y1 = -1.0
    if not (0 <= x0 < x1 <= 1 and 0 <= y0 < y1 <= 1):
        raise AgentError("bad_box", f"'{raw}' is not a box. Use x0,y0,x1,y1 as fractions of the image (0 to 1, from the top left), one box per flag.")
    return x0, y0, x1, y1


def taken_at(path: str) -> str | None:
    """Camera clock time from TIFF-based RAW files (ARW, NEF, DNG, PEF, CR2 ...); None for other containers."""
    try:
        with open(path, "rb") as fh:
            head = fh.read(8)
            order = {b"II": "<", b"MM": ">"}[head[:2]]

            def entries(offset):
                fh.seek(offset)
                count = struct.unpack(order + "H", fh.read(2))[0]
                raw = fh.read(12 * count)
                return {struct.unpack_from(order + "H", raw, 12 * i)[0]: struct.unpack_from(order + "I", raw, 12 * i + 8)[0] for i in range(count)}

            exif = entries(entries(struct.unpack(order + "I", head[4:])[0])[0x8769])
            fh.seek(exif[0x9003])
            return time.strftime("%Y-%m-%d %H:%M", time.strptime(fh.read(19).decode("ascii"), "%Y:%m:%d %H:%M:%S"))
    except (OSError, KeyError, ValueError, struct.error):
        return None


def cmd_start(a) -> dict:
    s = Session(a.work, a.cli, new=True)
    cap = probe_cli_capabilities(s.cli)
    caps = run_cli_json(s.cli, ["--capabilities", "--json"])["result"]
    modes = caps.get("exposure_modes") or []
    info = run_cli_json(s.cli, ["--info", os.path.abspath(a.input), "--json"])["result"]
    s.data = {"input": os.path.abspath(a.input), "cli": s.cli, "edits": {},
              "exposure_mode": "preview_display" if "preview_display" in modes else "preview",
              "processing_version": 4 if "auto_adjust" in cap["commands"] else 3}
    auto = None
    if "auto_adjust" in cap["commands"]:
        auto = run_cli_json(s.cli, ["--auto-adjust", s.data["input"], "--json"])["result"]
        wb = auto.get("as_shot_white_balance")
    else:
        wb = info.get("as_shot_white_balance")
    wb = wb or {}
    s.data["as_shot"] = {"temp": wb.get("temperature_kelvin") or 5500, "tint": wb.get("tint") or 0}
    s.data["as_shot_known"] = bool(wb.get("temperature_kelvin"))
    cap_i = info.get("capture") or {}
    ev100 = None
    if cap_i.get("aperture") and cap_i.get("shutter_seconds") and cap_i.get("iso"):
        ev100 = round(math.log2(cap_i["aperture"] ** 2 / cap_i["shutter_seconds"]) - math.log2(cap_i["iso"] / 100), 1)
    s.data["scene_ev100"] = ev100
    s.data["camera"] = " ".join(v for v in ((info.get("camera") or {}).get(k) for k in ("make", "model")) if v) or None
    s.dir.mkdir(parents=True, exist_ok=True)
    im = s.render({})
    im.save(s.dir / "start.jpg", quality=92)
    s.save()
    return {"look_at": str(s.dir / "start.jpg"), "as_shot": s.data["as_shot"], "as_shot_known": s.data["as_shot_known"], "scene_ev100": ev100,
            "camera": s.data["camera"], "taken_at": taken_at(s.data["input"]), "capture": cap_i, "size": im.size, "stats": stats(im)}


def lightness(im: Image.Image, box: tuple[float, float, float, float]) -> int:
    """Display value of the lit part of one surface (upper quartile, so gaps and small shadows inside the box do not count)."""
    w, h = im.size
    x0, y0 = int(box[0] * w), int(box[1] * h)
    part = im.crop((x0, y0, max(x0 + 1, round(box[2] * w)), max(y0 + 1, round(box[3] * h)))).convert("L")
    values = sorted(part.tobytes())
    return values[len(values) * 3 // 4]


def cmd_sheet(a) -> dict:
    s = Session(a.work, a.cli)
    surfaces = [parse_box(b) for b in a.read or []]
    specs, labels = [], []
    for v in a.values:
        change = parse_edits(v.split(",")) if "=" in v else parse_edits([f"{a.name}={v}"])
        specs.append(merge(s.data["edits"], change))
        labels.append(f"{chr(65 + len(labels))}  " + (v if "=" in v else f"{a.name} {v}"))
    ims = s.render_many(specs)
    out = s.dir / f"sheet-{a.name}.jpg"
    sheet(ims, labels, out)
    return {"look_at": str(out), "cells": [{"label": l, **({"read": [lightness(i, b) for b in surfaces]} if surfaces else {}), **stats(i)}
                                           for l, i in zip(labels, ims)]}


def cmd_neutral(a) -> dict:
    s = Session(a.work, a.cli)
    boxes = [(kind, parse_box(b)) for kind, bs in (("white", a.white), ("gray", a.gray)) for b in bs or []]
    if not boxes:
        raise AgentError("no_patch", "Give at least one --white or --gray box: x0,y0,x1,y1 in 0..1.")
    current = {k: v for k, v in s.data["edits"].items() if k not in ("temperature_kelvin", "tint")}
    t0, g0 = s.data["as_shot"]["temp"], s.data["as_shot"]["tint"]

    def wb(m, g, base={}):  # solved at the camera's brightness, so sliders set so far cannot distort the color
        return {**base, "temperature_kelvin": max(2200, min(20000, 1e6 / m)), "tint": max(-100, min(100, g))}

    def cast(im):
        rs = [patch(im, b, k) for k, b in boxes]
        return [sum(math.log(r[0] / r[1]) for r in rs) / len(rs), sum(math.log(r[2] / r[1]) for r in rs) / len(rs)], rs

    m, g = 1e6 / t0, g0
    first, dm, dg = s.render_many([wb(m, g), wb(m - 25, g), wb(m, g + 15)])
    (c0, p0), (cm, _), (cg, _) = cast(first), cast(dm), cast(dg)
    j = [[(cm[i] - c0[i]) / -25, (cg[i] - c0[i]) / 15] for i in (0, 1)]
    det = j[0][0] * j[1][1] - j[0][1] * j[1][0]
    c = c0
    for _ in range(3):
        if max(map(abs, c)) < 0.012:
            break
        m -= (c[0] * j[1][1] - c[1] * j[0][1]) / det
        g -= (c[1] * j[0][0] - c[0] * j[1][0]) / det
        m = max(50.0, min(450.0, m))
        g = max(-100.0, min(100.0, g))
        c, _ = cast(s.render(wb(m, g)))
    spread = max((abs(math.log(p[0] / p[1]) - math.log(q[0] / q[1])) + abs(math.log(p[2] / p[1]) - math.log(q[2] / q[1])) for p in p0 for q in p0), default=0)
    def toward(k):
        return {"temp": round(1e6 / (1e6 / t0 + k * (m - 1e6 / t0))), "tint": round(g0 + k * (g - g0), 1)}

    options = {"as_shot": {"temp": t0, "tint": g0}, "half": toward(0.5), "most": toward(0.75), "neutral": toward(1)}
    ims = s.render_many([current if k == "as_shot" and not s.data.get("as_shot_known", True) else wb(1e6 / o["temp"], o["tint"], current)
                         for k, o in options.items()])
    out = s.dir / "sheet-neutral.jpg"
    sheet(ims, [f"{chr(65 + i)}  {k.replace('_', ' ')} {o['temp']:.0f}K tint {o['tint']:g}" for i, (k, o) in enumerate(options.items())], out)
    s.data["neutral"] = {"tint_shift": round(g - g0, 1), "boxes": len(boxes), "disagree": round(spread, 3)}
    s.save()
    return {"look_at": str(out), **options, "residual_cast": [round(v, 3) for v in c],
            "patches_disagree": round(spread, 3) if len(boxes) > 1 else None}


def cmd_set(a) -> dict:
    s = Session(a.work, a.cli)
    before = dict(s.data["edits"])
    s.data["edits"] = {} if a.reset else before
    s.data["edits"] = merge(s.data["edits"], parse_edits(a.edits))
    old, new = s.render_many([{} if a.versus == "start" else before, s.data["edits"]])
    s.save()
    out = s.dir / "compare.jpg"
    sheet([old, new], ["A  " + ("camera brightness and color" if a.versus == "start" else "previous"), "B  now"], out)
    new.save(s.dir / "now.jpg", quality=92)
    return {"look_at": str(out), "edits": s.data["edits"], "stats_before": stats(old), "stats_now": stats(new)}


def cmd_bias(a) -> dict:
    """Is the tint error of a camera the same in every light? Groups by camera, so one body never corrects another."""
    groups: dict[str, list] = {}
    for w in a.works:
        s = Session(w, a.cli)
        n = s.data.get("neutral")
        if not n:
            raise AgentError("no_neutral", f"Run neutral on {w} first.")
        groups.setdefault(s.data.get("camera") or "unknown camera", []).append((w, n["tint_shift"], n["disagree"], s.data["as_shot"]["temp"]))
    report = {}
    for camera, rows in groups.items():
        used = [r for r in rows if r[2] <= 0.1]
        good = sorted(r[1] for r in used)
        temps = [r[3] for r in used]
        spread = good[-1] - good[0] if good else None
        constant = len(good) >= 3 and spread <= 6 and camera != "unknown camera"
        report[camera] = {"frames": len(good), "ignored_because_boxes_disagree": len(rows) - len(good), "tint_shift": good[len(good) // 2] if good else None,
                          "spread": round(spread, 1) if good else None, "as_shot_temps": [min(temps), max(temps)] if temps else None, "constant": constant,
                          "next": "use this tint_shift for frames of this shoot from this camera whose as_shot temp is near this range" if constant
                          else "solve each group on its own" if len(good) >= 3 else "measure at least three frames in different light"}
    return report


def cmd_series(a) -> dict:
    """Finished frames of one place side by side, to catch the one that does not match."""
    ims, labels = [], []
    for w in a.works:
        s = Session(w, a.cli)
        now = s.dir / "now.jpg"
        with Image.open(now if now.exists() else s.dir / "start.jpg") as im:
            ims.append(im.convert("RGB"))
        e = s.data["edits"]
        labels.append(f"{s.dir.name}  EV {e.get('exposure_ev', 0):g}  {e.get('temperature_kelvin', 'as shot')}K tint {e.get('tint', 'as shot')}")
    sheet(ims, labels, Path(a.out))
    return {"look_at": str(a.out)}


def cmd_finish(a) -> dict:
    s = Session(a.work, a.cli)
    doc = s.recipe(s.data["edits"])
    doc.pop("output")
    s.data.update({"verdict": a.verdict, "why": a.why})
    s.save()
    out = s.dir / "recipe.json"
    out.write_text(json.dumps(doc, ensure_ascii=False, indent=2) + "\n", "utf-8")
    return {"recipe": str(out), "edits": s.data["edits"], "verdict": a.verdict}


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cli", help="sony2fuji path")
    sub = p.add_subparsers(dest="command", required=True)

    def add(name, fn, text):
        q = sub.add_parser(name, help=text)
        q.add_argument("--work", required=True, help="one directory per photo")
        q.set_defaults(fn=fn)
        return q

    add("start", cmd_start, "render the camera's brightness and color, print capture facts").add_argument("input")
    q = add("sheet", cmd_sheet, "render several values side by side")
    q.add_argument("name", help="exposure, temp, tint, highlights, shadows, blacks, whites, contrast, vibrance ...")
    q.add_argument("values", nargs="+", help="values, or name=v,name=v combinations")
    q.add_argument("--read", action="append", help="box on a surface you know, same format as neutral; prints its display value in every cell")
    q = add("neutral", cmd_neutral, "solve white balance from things that are really white or gray")
    q.add_argument("--white", action="append", help="box around a white object: x0,y0,x1,y1 as fractions 0 to 1; repeat the flag for more boxes")
    q.add_argument("--gray", action="append", help="box inside an even gray surface, same format")
    q = add("set", cmd_set, "change values, keep the rest, compare")
    q.add_argument("edits", nargs="+", help="name=value in RawLab's own slider units")
    q.add_argument("--reset", action="store_true", help="drop earlier edits first")
    q.add_argument("--versus", choices=("start", "previous"), default="start")
    q = sub.add_parser("bias", help="compare neutral results per camera: is the color error constant?")
    q.add_argument("works", nargs="+", help="work directories on which neutral was run")
    q.set_defaults(fn=cmd_bias)
    q = sub.add_parser("series", help="finished frames side by side")
    q.add_argument("works", nargs="+", help="work directories of one series, at most 12")
    q.add_argument("--out", required=True)
    q.set_defaults(fn=cmd_series)
    q = add("finish", cmd_finish, "write recipe.json")
    q.add_argument("--verdict", choices=("tuned", "keep", "unsure"), default="tuned")
    q.add_argument("--why", default="")
    return p


def main() -> int:
    a = build_parser().parse_args()
    try:
        if Image is None:
            raise AgentError("missing_pillow", "photo_tune.py needs Pillow: pip install pillow")
        print(json.dumps({"ok": True, **a.fn(a)}, ensure_ascii=False))
        return 0
    except AgentError as exc:
        print(json.dumps({"ok": False, "error": str(exc)}, ensure_ascii=False))
        return 1


if __name__ == "__main__":
    sys.exit(main())
