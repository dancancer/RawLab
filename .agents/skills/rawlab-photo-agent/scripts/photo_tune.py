#!/usr/bin/env python3
"""Look-first tuning loop for an agent that can see images.

One work directory per photo. Every command writes a JPEG to look at and prints short JSON, so the agent decides by eye
and the program does the arithmetic (white balance from a neutral patch, side-by-side sheets, recipe output).
Only the camera original is read; nothing is written to RawLab's own data.
"""
from __future__ import annotations

import argparse
import array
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
    from PIL import Image, ImageDraw, ImageFilter
except ImportError:
    Image = ImageDraw = None

PARALLEL = 3        # one render already uses several cores
WORK_EDGE = 1024
TABLES = Path(__file__).resolve().parent.parent / "references"
KEYS = {"exposure": "exposure_ev", "temp": "temperature_kelvin", "blacks": "black_point", "whites": "white_point",
        "straighten": "geometry.straighten_degrees"}


def _linear(v: float) -> float:
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


LINEAR = [_linear(i / 255) for i in range(256)]


def pixels(im: Image.Image) -> list:
    return list((getattr(im, "get_flattened_data", None) or im.getdata)())   # Pillow before 12.1 only has getdata


def discover_lens_database(cli: str) -> str | None:
    """RawLab's lens profiles: RAWLAB_LENS_DATABASE, else next to the CLI, in this repository or in an installed app."""
    env = os.environ.get("RAWLAB_LENS_DATABASE")
    places = [Path(env).expanduser()] if env else []
    for start in (Path(cli).resolve(), Path(__file__).resolve()):
        for up in start.parents:
            places += [up / "third_party/lensfun/version_1", up / "lutools/third_party/lensfun/version_1", up / "Resources/Lensfun"]
    places += sorted(Path("/Applications").glob("RawLab*.app/Contents/Resources/Lensfun"))
    return next((str(d) for d in places if d.is_dir() and any(d.glob("*.xml"))), None)


def strength_tables() -> dict[int, Path]:
    """How strongly each slider acts, measured once per processing version: references/strengths-v<version>.md."""
    return {int(p.stem.rpartition("-v")[2]): p for p in TABLES.glob("strengths-v*.md") if p.stem.rpartition("-v")[2].isdigit()}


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
        if self.data.get("lens_database"):
            doc["edits"].setdefault("lens_correction", {}).update({"distortion": True, "tca": True})
        return doc

    def accepts(self, version: int) -> bool:
        with tempfile.TemporaryDirectory(prefix="rawlab-tune-") as tmp:
            doc, recipe = self.recipe({}), os.path.join(tmp, "r.json")
            doc["processing"]["version"] = version
            Path(recipe).write_text(json.dumps(doc), "utf-8")
            return bool(run_cli_json(self.cli, ["--recipe", recipe, "--print-recipe", "--json"], allow_error=True).get("ok"))

    def render(self, spec: dict, edge: int = WORK_EDGE) -> Image.Image:
        with tempfile.TemporaryDirectory(prefix="rawlab-tune-") as tmp:
            recipe, out = os.path.join(tmp, "r.json"), os.path.join(tmp, "p.png")
            Path(recipe).write_text(json.dumps(self.recipe(spec)), "utf-8")
            lens = ["--lens-database", self.data["lens_database"]] if self.data.get("lens_database") else []
            done = run_cli_json(self.cli, ["--recipe", recipe, "--preview", out, "--long-edge", str(edge), *lens, "--json"])
            self.lens = (done.get("result") or {}).get("lens_correction") or {}
            with Image.open(out) as im:
                return im.convert("RGB")

    def render_many(self, specs: list[dict], edge: int = WORK_EDGE) -> list[Image.Image]:
        with ThreadPoolExecutor(PARALLEL) as pool:
            return list(pool.map(lambda s: self.render(s, edge), specs))


def stats(im: Image.Image) -> dict:
    """The few numbers worth reading next to the picture."""
    small = im.copy()
    small.thumbnail((400, 400))
    px = pixels(small)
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
    px = sorted((p for p in pixels(crop) if 12 < max(p) < 236), key=sum)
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
    x3f = s.data["input"].lower().endswith(".x3f")   # RawLab's own X3F rendering counts from 6500 / 0, whatever the light was
    s.data["as_shot"] = {"temp": wb.get("temperature_kelvin") or (6500 if x3f else 5500), "tint": wb.get("tint") or 0}
    s.data["as_shot_known"] = x3f or bool(wb.get("temperature_kelvin"))
    cap_i = info.get("capture") or {}
    ev100 = None
    if cap_i.get("aperture") and cap_i.get("shutter_seconds") and cap_i.get("iso"):
        ev100 = round(math.log2(cap_i["aperture"] ** 2 / cap_i["shutter_seconds"]) - math.log2(cap_i["iso"] / 100), 1)
    s.data["scene_ev100"] = ev100
    # a newer processing version is used as soon as this RawLab accepts it and its strengths have been measured
    tables = strength_tables()
    version = next((v for v in sorted(tables, reverse=True) if v > s.data["processing_version"] and s.accepts(v)), s.data["processing_version"])
    s.data["processing_version"] = version
    table = tables.get(version) or tables[min(tables, key=lambda v: abs(v - version))]
    s.data["camera"] = " ".join(v for v in ((info.get("camera") or {}).get(k) for k in ("make", "model")) if v) or None
    s.dir.mkdir(parents=True, exist_ok=True)
    # distortion and color fringes come from the lens, not from taste: correct them before anything is judged or boxed
    s.data["lens_database"] = None if x3f or a.no_lens else discover_lens_database(s.cli)
    try:
        im = s.render({})
    except AgentError:
        if not s.data["lens_database"]:
            raise
        s.data["lens_database"] = None   # this input cannot take lens correction
        im = s.render({})
    lens = s.lens.get("state", "off")
    im.save(s.dir / "start.jpg", quality=92)
    s.save()
    return {"look_at": str(s.dir / "start.jpg"), "as_shot": s.data["as_shot"], "as_shot_known": s.data["as_shot_known"], "scene_ev100": ev100,
            "processing_version": version, "strengths": str(table),
            "camera": s.data["camera"], "lens": lens, "taken_at": taken_at(s.data["input"]), "capture": cap_i, "size": im.size, "stats": stats(im)}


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


def natural_green(red_blue: float) -> float:
    """Where sun, sky, fire and filament light lie: ln(G / sqrt(RB)) for a given ln(R / B), in linear sRGB (Kim et al. fit of the Planckian locus)."""
    line = []
    for mired in range(40, 330, 4):
        t = 1e6 / mired
        x = (-3.0258469e9 / t**3 + 2.1070379e6 / t**2 + 222.6347 / t + 0.24039 if t > 4000 else -0.2661239e9 / t**3 - 0.234358e6 / t**2 + 877.6956 / t + 0.17991)
        a = (3.081758, -5.8733867, 3.75112997, -0.37001483) if t > 4000 else (-0.9549476, -1.37418593, 2.09137015, -0.16748867)
        y = a[0] * x**3 + a[1] * x**2 + a[2] * x + a[3]
        big_x, big_z = x / y, (1 - x - y) / y
        r, g, b = 3.2406 * big_x - 1.5372 - 0.4986 * big_z, -0.9689 * big_x + 1.8758 + 0.0415 * big_z, 0.0557 * big_x - 0.2040 + 1.0570 * big_z
        if min(r, g, b) > 0:
            line.append((math.log(r / b), math.log(g / math.sqrt(r * b))))
    zero = min(line, key=lambda p: abs(p[0]))[1]
    red_blue = max(line[0][0], min(line[-1][0], red_blue))
    for (a, u), (b, v) in zip(line, line[1:]):
        if a <= red_blue <= b:
            return u + (v - u) * (red_blue - a) / (b - a) - zero
    return 0.0


def cmd_glow(a) -> dict:
    """Tint at sunset or at night, where nothing is neutral: clouds lit by a low sun, or walls lit by lamps, must lie on the line of natural light."""
    s = Session(a.work, a.cli)
    box = parse_box(a.box) if a.box else (0.0, 0.0, 1.0, 1.0)
    t0, g0 = s.data["as_shot"]["temp"], s.data["as_shot"]["tint"]
    temp = t0 if a.lamps else 5500

    def read(im):
        w, h = im.size
        part = im.crop((int(box[0] * w), int(box[1] * h), math.ceil(box[2] * w), math.ceil(box[3] * h)))
        part.thumbnail((300, 300))
        px = sorted((p for p in pixels(part) if max(p) < 240 and min(p) > 6), key=lambda p: 0.21 * p[0] + 0.72 * p[1] + 0.07 * p[2])
        if len(px) < 200:
            raise AgentError("no_glow", "Too few usable bright pixels; keep the camera's tint.")
        rows = []
        for p in px[int(0.8 * len(px)):int(0.985 * len(px))]:
            r, g, b = (LINEAR[c] for c in p)
            rows.append((math.log(g / math.sqrt(r * b)) - natural_green(math.log(r / b)), math.log(r / b)))
        return sorted(rows)[len(rows) // 2][0], sorted(v for _, v in rows)[len(rows) // 2]

    low, mid, high = (read(im) for im in s.render_many([{"temperature_kelvin": temp, "tint": g0 + d} for d in (-14, 0, 14)], 400))
    slope = (high[0] - low[0]) / 28
    if mid[1] < 0.1 or slope > -1e-4:
        return {"tint": g0, "warm": round(mid[1], 2), "usable": False, "next": "the bright part is not lit warm (blue sky, haze, snow in shade): keep the camera's tint, or box the glow"}
    full, limit = -mid[0] / slope, 8 if a.lamps else 12
    sure = min(1, mid[1] / 0.6)   # a faint glow is mixed with skylight and proves less
    half = max(-limit, min(limit, full / 2 * sure))   # clouds and stone have some color of their own
    return {"tint": round(g0 + half, 1), "change": round(half, 1), "full_change": round(full, 1), "warm": round(mid[1], 2), "usable": True, "next": f"compare tint {g0:g} and {g0 + half:.1f}"}


def line_angle(im: Image.Image, line: tuple[float, float, float, float]) -> tuple[float, float]:
    """Exact slope in degrees of a roughly marked, nearly horizontal edge (down to the right is positive), and how clear it is.

    Turns a band around the edge in small steps. When the edge lies level, the average of each row changes most abruptly.
    """
    w, h = im.size
    x0, y0, x1, y1 = line[0] * w, line[1] * h, line[2] * w, line[3] * h
    rough = math.degrees(math.atan2(y1 - y0, x1 - x0))
    length = math.hypot(x1 - x0, y1 - y0)
    pad = round(max(8, min(0.022 * h, 0.1 * length)))
    reach = min(4.0, max(1.5, math.degrees(math.atan2(0.006 * h, length))))   # a short line is marked less exactly
    cx, cy, half = (x0 + x1) / 2, (y0 + y1) / 2, math.ceil(length / 2 * math.sin(math.radians(abs(rough) + reach))) + pad + 4
    left, top = max(0, int(cx - length / 2) - 4), max(0, int(cy - half))
    band = im.crop((left, top, min(w, int(cx + length / 2) + 4), min(h, int(cy + half)))).convert("L")
    band = band.filter(ImageFilter.GaussianBlur(1.6)).convert("F")   # turning softens the picture a little; without this, "not turned" always wins
    cx, cy = cx - left, cy - top
    scores = []
    for k in range(-round(reach / 0.05), round(reach / 0.05) + 1):
        angle = rough + k * 0.05
        turned = band.rotate(angle, Image.BILINEAR, center=(cx, cy))
        cut = 0.47 * length * math.cos(math.radians(angle))
        rows = array.array("f", turned.crop((int(cx - cut), int(cy - pad), int(cx + cut), int(cy + pad))).resize((1, 2 * pad), Image.BOX).tobytes())
        scores.append((sum((b - a) ** 2 for a, b in zip(rows, rows[1:])), angle))
    best, angle = max(scores)
    clear = best / max(1e-6, sorted(s for s, _ in scores)[len(scores) // 2])
    return angle, 0.0 if abs(angle - rough) > reach - 0.06 else clear


def show_level(s: Session, edits: dict, im: Image.Image, found: dict) -> dict:
    degrees = found["straighten"]
    after = s.render(merge(edits, {"geometry": {"straighten_degrees": degrees}}), WORK_EDGE)
    before = im.resize(after.size, Image.LANCZOS)
    for frame in (before, after):   # thin level and upright guides to judge by eye
        d = ImageDraw.Draw(frame)
        for k in (0.2, 0.4, 0.6, 0.8):
            d.line([(0, k * frame.height), (frame.width, k * frame.height)], fill=(255, 70, 70))
            d.line([(k * frame.width, 0), (k * frame.width, frame.height)], fill=(255, 70, 70))
    out = s.dir / "sheet-level.jpg"
    sheet([before, after], ["A  as taken", f"B  straighten {degrees:+g}"], out)
    return {"look_at": str(out), **found,
            "next": "already level, leave it" if abs(degrees) < 0.25 else f"if B looks right: set straighten={degrees}" if found["trust"] else "the lines disagree: look which one is not level or upright in reality"}


def cmd_level(a) -> dict:
    """The agent marks lines that are level or upright in reality, the program measures them and shows the result.

    A camera pointed up or down makes uprights lean toward or away from the middle, more the farther out they stand.
    That is perspective, not tilt. With several uprights the lean is fitted over the width and read at the middle.
    """
    if not (a.line or a.building or a.far_edge):
        raise AgentError("bad_line", "Give --building, --far-edge or --line.")
    s = Session(a.work, a.cli)
    edits = {k: v for k, v in s.data["edits"].items() if k != "geometry"}
    if a.building or a.far_edge:
        try:
            import photo_upright
        except ImportError:
            raise AgentError("missing_numpy", "--building and --far-edge need numpy: pip install numpy. Or mark lines with --line.") from None
        im = s.render(edits, 2000)
        found = photo_upright.building_tilt(im, [parse_box(b) for b in a.building]) if a.building else photo_upright.far_edge_tilt(im, parse_box(a.far_edge))
        if not found["trust"]:
            return {**found, "next": "not enough proof: add boxes on the other side of the picture, or mark lines with --line"}
        return show_level(s, edits, im, found)
    im = s.render(edits, 3000)
    flat = im.transpose(Image.TRANSPOSE)
    level, upright, report, strong = [], [], [], False
    for raw in a.line:
        try:
            x0, y0, x1, y1 = (float(v) for v in raw.split(","))
        except ValueError:
            raise AgentError("bad_line", "Give --line x0,y0,x1,y1: the two ends of the line as fractions of the image.") from None
        if math.hypot((x1 - x0) * im.width, (y1 - y0) * im.height) < 60:
            raise AgentError("bad_line", f"'{raw}' is too short to measure. Mark a longer line.")
        stands = abs(y1 - y0) * im.height > abs(x1 - x0) * im.width
        picture, line = (flat, (y0, x0, y1, x1)) if stands else (im, (x0, y0, x1, y1))
        if line[0] > line[2]:
            line = line[2:] + line[:2]
        slope, clear = line_angle(picture, line)
        good, why = clear >= 1.25, "" if clear >= 1.25 else "no clear edge here"
        edge = 0.006 + min(0.022, 0.1 * (line[2] - line[0]) * picture.width / picture.height)
        if min(line[1], line[3]) < edge or max(line[1], line[3]) > 1 - edge:   # the border of the picture itself would be measured
            good, why = False, "too close to the border of the picture"
        if good and not stands and line[2] - line[0] > 0.3:   # one straight edge has the same slope in both halves
            xm, ym = (line[0] + line[2]) / 2, (line[1] + line[3]) / 2
            halves = [line_angle(picture, part)[0] for part in ((*line[:2], xm, ym), (xm, ym, *line[2:]))]
            if max(abs(v - slope) for v in halves) > 0.5:
                good, why = False, "runs over several edges, mark only the clean part"
        slope = slope if stands else -slope
        report.append({"line": raw, "upright": stands, "needs": round(slope, 2), "clear": round(clear, 1), "used": good, **({"why": why} if why else {})})
        if good:
            (upright if stands else level).append(((x0 + x1) / 2 - 0.5, slope))
            strong = strong or line[2] - line[0] > 0.3 and clear >= 1.5
    agree = True
    if len(upright) >= 3:   # one line on a leaning thing or on the wrong edge must not decide: drop the one that fits worst
        def misfit(rows):
            n, mx, mv = len(rows), sum(x for x, _ in rows) / len(rows), sum(v for _, v in rows) / len(rows)
            wide = sum((x - mx) ** 2 for x, _ in rows)
            lean = sum((x - mx) * (v - mv) for x, v in rows) / wide if wide > 0.01 else 0.0
            return [abs(v - mv - lean * (x - mx)) for x, v in rows]
        while len(upright) > 3 and max(misfit(upright)) > 0.6:
            trials = [upright[:k] + upright[k + 1:] for k in range(len(upright))]
            keep = min(trials, key=lambda rows: max(misfit(rows)))
            gone = next(row for row in upright if row not in keep)
            next(row for row in report if row["upright"] and row["used"] and row["needs"] == round(gone[1], 2)).update(used=False, why="does not fit the other uprights")
            upright = keep
        agree = max(misfit(upright)) <= 0.6
    parts = []
    if level:
        slopes = [v for _, v in level]
        group = max(([v for v in slopes if abs(v - m) <= 0.4] for m in slopes), key=len)
        if len(group) * 2 <= len(slopes):   # a pier or shore seen at an angle was marked as well, and nothing tells which line is the true one
            return {"straighten": 0.0, "trust": False, "lines": report, "next": "the level lines disagree. A pier, shore or roof running away from the camera is not level in the picture. Mark the true horizon, in two separate clean parts"}
        parts.append(sum(group) / len(group))
    if upright:
        n, mx, mv = len(upright), sum(x for x, _ in upright) / len(upright), sum(v for _, v in upright) / len(upright)
        wide = sum((x - mx) ** 2 for x, _ in upright)
        lean = sum((x - mx) * (v - mv) for x, v in upright) / wide if n > 1 and wide > 0.01 else 0.0
        if n > 1 and wide > 0.01 or abs(mx) < 0.06:
            parts.append(mv - lean * mx)
        elif not parts:
            return {"straighten": 0.0, "trust": False, "lines": report, "next": "uprights only on one side: perspective and tilt cannot be told apart. Mark one near the middle or on the other side"}
    if not parts:
        return {"straighten": 0.0, "trust": False, "lines": report, "next": "mark a longer or clearer line, uprights on both sides of the middle, or leave it"}
    if len(level) + len(upright) == 1 and not strong:
        return {"straighten": 0.0, "trust": False, "lines": report, "next": "one short or faint line proves nothing. Mark a second one elsewhere in the picture, or a longer one, or leave it"}
    degrees = round(sum(parts) / len(parts), 2)
    trust = agree and abs(degrees) <= 6 and max(parts) - min(parts) <= 0.6
    return show_level(s, edits, im, {"straighten": degrees, "trust": trust, "lines": report})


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

    q = add("start", cmd_start, "render the camera's brightness and color, print capture facts")
    q.add_argument("input")
    q.add_argument("--no-lens", action="store_true", help="leave distortion and color fringes of the lens uncorrected")
    q = add("sheet", cmd_sheet, "render several values side by side")
    q.add_argument("name", help="exposure, temp, tint, highlights, shadows, blacks, whites, contrast, vibrance ...")
    q.add_argument("values", nargs="+", help="values, or name=v,name=v combinations")
    q.add_argument("--read", action="append", help="box on a surface you know, same format as neutral; prints its display value in every cell")
    q = add("neutral", cmd_neutral, "solve white balance from things that are really white or gray")
    q.add_argument("--white", action="append", help="box around a white object: x0,y0,x1,y1 as fractions 0 to 1; repeat the flag for more boxes")
    q.add_argument("--gray", action="append", help="box inside an even gray surface, same format")
    q = add("glow", cmd_glow, "tint at sunset or at night, from what the low sun or the lamps light")
    q.add_argument("--box", help="only look here, same format as neutral; default is the brightest part of the picture")
    q.add_argument("--lamps", action="store_true", help="night scene lit by lamps")
    q = add("level", cmd_level, "measure a tilted horizon or upright edge")
    q.add_argument("--building", action="append", help="box around a building, wall, fence or pillar: x0,y0,x1,y1 as fractions 0 to 1; repeat for more, near and far (needs numpy)")
    q.add_argument("--far-edge", help="flat box around the far edge of open water or a plain, same format (needs numpy)")
    q.add_argument("--line", action="append", help="x0,y0,x1,y1: both ends of a line that is level or upright in reality, as fractions 0 to 1; repeat for more lines")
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
