"""Synthetic regression tests for pdf-bitmap extraction, calibration, curve separation, and provenance."""

from __future__ import annotations

import hashlib
import io
import json
import tempfile
import unittest
import zlib
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

from film_data.bitmap import (
    BITMAP_MAX_TOL,
    BITMAP_MONOTONIC_CAP,
    bitmap_tolerance,
    digitize_bitmap_chart,
    render_bitmap_svg,
)
from film_data.bitmap_extract import extract_page_images
from film_data.digitize import digitize_document, write_material_files
from film_data.provenance import check_project


def _build_image_pdf(
    images: list[dict],
    page_size: tuple[float, float] = (612.0, 792.0),
) -> bytes:
    """Build a valid single-page PDF containing arbitrary raster Image XObjects.

    Each item in ``images`` has:
      name, width, height, bpc, colorspace (bytes/str PDF entry), data (raw bytes),
      filter, decode (optional list[int]), imagemask (optional bool), rect (x, y, w_pt, h_pt).
    """
    objects: list[bytes] = []
    # 1: Catalog, 2: Pages, 3: Page, 4: Content, 5+: Images (with optional palette objects inline)
    objects.append(b"<< /Type /Catalog /Pages 2 0 R >>")
    objects.append(b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>")

    xobj_entries: list[str] = []
    stream_cmds: list[str] = []
    extra_objs: list[bytes] = []
    next_id = 5
    for spec in images:
        obj_id = next_id
        next_id += 1
        xobj_entries.append(f"/{spec['name']} {obj_id} 0 R")
        rx, ry, rw, rh = spec.get("rect", (72.0, 400.0, 200.0, 150.0))
        stream_cmds.append(f"q {rw:g} 0 0 {rh:g} {rx:g} {ry:g} cm /{spec['name']} Do Q")

        header = [
            "/Type /XObject",
            "/Subtype /Image",
            f"/Width {spec['width']}",
            f"/Height {spec['height']}",
            f"/BitsPerComponent {spec['bpc']}",
        ]
        if spec.get("imagemask"):
            header.append("/ImageMask true")
        elif spec.get("colorspace"):
            header.append(f"/ColorSpace {spec['colorspace']}")
        if spec.get("decode") is not None:
            header.append("/Decode [" + " ".join(str(v) for v in spec["decode"]) + "]")
        if spec.get("filter"):
            header.append(f"/Filter /{spec['filter']}")
        raw = spec["data"]
        header.append(f"/Length {len(raw)}")
        dict_bytes = ("<< " + " ".join(header) + " >>\nstream\n").encode("ascii")
        extra_objs.append(dict_bytes + raw + b"\nendstream")

    content = "\n".join(stream_cmds).encode("ascii")
    res = "/XObject << " + " ".join(xobj_entries) + " >>"
    objects.append(
        f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {page_size[0]:g} {page_size[1]:g}] "
        f"/Contents 4 0 R /Resources << {res} >> >>".encode("ascii")
    )
    objects.append(f"<< /Length {len(content)} >>\nstream\n".encode("ascii") + content + b"\nendstream")
    objects.extend(extra_objs)

    out = bytearray(b"%PDF-1.4\n")
    offsets: list[int] = []
    for num, body in enumerate(objects, start=1):
        offsets.append(len(out))
        out += f"{num} 0 obj\n".encode("ascii") + body + b"\nendobj\n"
    xref = len(out)
    out += f"xref\n0 {len(objects) + 1}\n0000000000 65535 f \n".encode("ascii")
    for off in offsets:
        out += f"{off:010d} 00000 n \n".encode("ascii")
    out += (
        f"trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n".encode("ascii")
    )
    return bytes(out)


def _pack_bits(ink_mask: np.ndarray, invert: bool = False) -> bytes:
    """Pack a boolean (H, W) ink mask into padded 1-bit rows.

    Default PDF [0 1] puts 0 on ink; when ``invert=True`` (used with /Decode [1 0]),
    1 marks ink and 0 marks transparent/white.
    """
    bits = ink_mask.astype(np.uint8) if invert else (~ink_mask).astype(np.uint8)
    packed = np.packbits(bits, axis=1)
    return zlib.compress(packed.tobytes())


def _chart_meta(
    chart_id: str,
    kind: str,
    bitmap: dict,
    x_spec: dict,
    y_spec: dict,
    curves: list[dict],
    order_by: dict | None = None,
) -> dict:
    no_text = {"enabled": False, "reason": "synthetic bitmap test image"}
    ch = {
        "chart_id": chart_id,
        "material_id": "test-film",
        "page": 1,
        "kind": kind,
        "title": chart_id,
        "bitmap": bitmap,
        "x": {**x_spec, "label_check": no_text},
        "y": {**y_spec, "label_check": no_text},
        "curves": curves,
        "conditions": {"printed": "Synthetic Test"},
    }
    if order_by is not None:
        ch["order_by"] = order_by
    return ch


class BitmapDigitizeTests(unittest.TestCase):
    # ------------------------------------------------------------------
    # Group 1: RGB curve color separation + gray grid + linear/log axes
    # ------------------------------------------------------------------
    def test_group1_rgb_color_curves_and_log_calibration(self):
        w, h = 640, 480
        fx0, fy0, fx1, fy1 = 70, 50, 590, 410
        img = Image.new("RGB", (w, h), (255, 255, 255))
        draw = ImageDraw.Draw(img)
        # Frame + light gray internal grid lines on linear wavelength (350..750 step 50) & linear density (0..2.0 step 0.5)
        x_ticks = [350, 400, 450, 500, 550, 600, 650, 700, 750]
        y_ticks = [0.0, 0.5, 1.0, 1.5, 2.0]
        for xv in x_ticks[1:-1]:
            px = fx0 + (xv - 350.0) / 400.0 * (fx1 - fx0)
            draw.line([(px, fy0), (px, fy1)], fill=(140, 140, 140), width=1)
        for yv in y_ticks[1:-1]:
            py = fy1 - (yv - 0.0) / 2.0 * (fy1 - fy0)
            draw.line([(fx0, py), (fx1, py)], fill=(140, 140, 140), width=1)
        draw.rectangle([fx0, fy0, fx1, fy1], outline=(0, 0, 0), width=2)

        # Draw 3 distinct RGB curves crossing gray grid lines: Yellow (blue-ish peak at 450), Magenta (540), Cyan (650)
        xs = np.linspace(380.0, 720.0, 400)
        gt_y = 1.4 * np.exp(-0.5 * ((xs - 450.0) / 28.0) ** 2)
        gt_m = 1.1 * np.exp(-0.5 * ((xs - 540.0) / 30.0) ** 2)
        gt_c = 1.6 * np.exp(-0.5 * ((xs - 650.0) / 32.0) ** 2)

        def draw_curve(vals: np.ndarray, rgb: tuple[int, int, int]):
            pts = [
                (fx0 + (xv - 350.0) / 400.0 * (fx1 - fx0), fy1 - (yv / 2.0) * (fy1 - fy0))
                for xv, yv in zip(xs, vals)
            ]
            draw.line(pts, fill=rgb, width=3)

        draw_curve(gt_y, (0, 60, 230))
        draw_curve(gt_m, (0, 190, 60))
        draw_curve(gt_c, (220, 40, 40))

        raw_rgb = zlib.compress(np.asarray(img, dtype=np.uint8).tobytes())
        pdf_bytes = _build_image_pdf(
            [
                {
                    "name": "Im0",
                    "width": w,
                    "height": h,
                    "bpc": 8,
                    "colorspace": "/DeviceRGB",
                    "filter": "FlateDecode",
                    "data": raw_rgb,
                    "rect": (72.0, 400.0, w * 72.0 / 300.0, h * 72.0 / 300.0),
                }
            ]
        )

        with tempfile.TemporaryDirectory() as tmp:
            pdf_path = Path(tmp) / "g1.pdf"
            pdf_path.write_bytes(pdf_bytes)
            chart = _chart_meta(
                "g1-dye",
                "spectral_dye_density",
                {"image": "Im0", "approx_frame_px": [fx0, fy0, fx1, fy1], "grid_mode": "full", "curve_mode": "color"},
                {"quantity": "wavelength", "unit": "nm", "scale": "linear", "range": [350.0, 750.0], "tick_step": 50.0},
                {"quantity": "spectral_density", "unit": "D", "scale": "linear", "range": [0.0, 2.0], "tick_step": 0.5},
                [
                    {"label": "yellow_dye", "match": {"rgb": [0, 60, 230]}},
                    {"label": "magenta_dye", "match": {"rgb": [0, 190, 60]}},
                    {"label": "cyan_dye", "match": {"rgb": [220, 40, 40]}},
                ],
            )
            res = digitize_bitmap_chart(chart, pdf_path, "test-doc")
            self.assertLess(res.calibration.x.max_residual, 1.0)
            self.assertLess(res.calibration.y.max_residual, 0.015)
            # Check recovered Gaussian peaks against ground truth
            by_lbl = {c.label: c for c in res.curves}
            for lbl, true_fn in [("yellow_dye", gt_y), ("magenta_dye", gt_m), ("cyan_dye", gt_c)]:
                c = by_lbl[lbl]
                grid_x = c.x_start + c.x_step * np.arange(len(c.values))
                expected = np.interp(grid_x, xs, true_fn)
                err = np.abs(np.asarray(c.values) - expected)
                self.assertLess(float(np.max(err)), 0.045, f"{lbl} max err={np.max(err)}")
            svg = render_bitmap_svg(res)
            self.assertIn("polyline", svg)

        # Verify bitmap_tolerance always honors BITMAP_MAX_TOL ceiling
        self.assertLessEqual(bitmap_tolerance("x", "wavelength", 1.5, (150.0, 150.0), 600), BITMAP_MAX_TOL["wavelength"])
        self.assertLessEqual(bitmap_tolerance("y", "density", 0.05, (100.0, 100.0), 400), BITMAP_MAX_TOL["density"])

    # ------------------------------------------------------------------
    # Group 2: Multi-layer 1-bit ImageMask (/Decode [0 1] & [1 0]) + coalesce_onto
    # ------------------------------------------------------------------
    def test_group2_multilayer_imagemask_decode_and_coalesce(self):
        w, h = 560, 420
        fx0, fy0, fx1, fy1 = 60, 40, 500, 360

        # Frame + ticks (1-bit mask with default /Decode [0 1]: 0=ink)
        im_frame = Image.new("L", (w, h), 255)
        df = ImageDraw.Draw(im_frame)
        df.rectangle([fx0, fy0, fx1, fy1], outline=0, width=2)
        for i in range(1, 5):
            px = fx0 + i / 5.0 * (fx1 - fx0)
            df.line([(px, fy1 - 8), (px, fy1)], fill=0, width=2)
            df.line([(px, fy0), (px, fy0 + 8)], fill=0, width=2)
        for i in range(1, 5):
            py = fy1 - i / 5.0 * (fy1 - fy0)
            df.line([(fx0, py), (fx0 + 8, py)], fill=0, width=2)
            df.line([(fx1 - 8, py), (fx1, py)], fill=0, width=2)

        # Curve layer A: monotonic rising curve across x=[0..2.5] drawn with inverted Decode [1 0]
        im_a = Image.new("L", (w, h), 255)
        da = ImageDraw.Draw(im_a)
        xs = np.linspace(0.1, 2.4, 240)
        ys_a = 0.2 + 1.8 / (1.0 + np.exp(-2.6 * (xs - 1.2)))
        pts_a = [(fx0 + (x / 2.5) * (fx1 - fx0), fy1 - (y / 2.5) * (fy1 - fy0)) for x, y in zip(xs, ys_a)]
        da.line(pts_a, fill=0, width=3)

        # Curve layer B: separate below 1.2, then coalesces onto A for x > 1.3 (drawn only up to x=1.3!)
        im_b = Image.new("L", (w, h), 255)
        db = ImageDraw.Draw(im_b)
        xs_b = xs[xs <= 1.3]
        split_y = ys_a[xs <= 1.3] - 0.15 * np.maximum(0.0, 1.3 - xs_b)
        pts_b = [(fx0 + (x / 2.5) * (fx1 - fx0), fy1 - (y / 2.5) * (fy1 - fy0)) for x, y in zip(xs_b, split_y)]
        db.line(pts_b, fill=0, width=3)

        pdf_bytes = _build_image_pdf(
            [
                {
                    "name": "Im0",
                    "width": w,
                    "height": h,
                    "bpc": 1,
                    "imagemask": True,
                    "decode": [0, 1],
                    "filter": "FlateDecode",
                    "data": _pack_bits(np.asarray(im_frame) < 128, invert=False),
                    "rect": (72.0, 400.0, w * 72.0 / 300.0, h * 72.0 / 300.0),
                },
                {
                    "name": "Im1",
                    "width": w,
                    "height": h,
                    "bpc": 1,
                    "imagemask": True,
                    "decode": [1, 0],  # Inverted polarity: bit 1 = ink
                    "filter": "FlateDecode",
                    "data": _pack_bits(np.asarray(im_a) < 128, invert=True),
                    "rect": (72.0, 400.0, w * 72.0 / 300.0, h * 72.0 / 300.0),
                },
                {
                    "name": "Im2",
                    "width": w,
                    "height": h,
                    "bpc": 1,
                    "imagemask": True,
                    "decode": [0, 1],
                    "filter": "FlateDecode",
                    "data": _pack_bits(np.asarray(im_b) < 128, invert=False),
                    "rect": (72.0, 400.0, w * 72.0 / 300.0, h * 72.0 / 300.0),
                },
            ]
        )

        with tempfile.TemporaryDirectory() as tmp:
            pdf_path = Path(tmp) / "g2.pdf"
            pdf_path.write_bytes(pdf_bytes)
            ims = {im.name: im for im in extract_page_images(pdf_path, 1)}
            self.assertTrue(ims["Im1"].image_mask)
            self.assertIsNotNone(ims["Im1"].mask)
            # Invert check: frame interior shouldn't be mostly foreground ink
            self.assertLess(float(ims["Im1"].mask.mean()), 0.05)

            chart = _chart_meta(
                "g2-char",
                "characteristic_curve",
                {
                    "layers": {"frame": "Im0", "curves": {"grade_4": "Im1", "grade_2": "Im2"}},
                    "approx_frame_px": [fx0, fy0, fx1, fy1],
                    "grid_mode": "ticks",
                },
                {"quantity": "log_exposure", "unit": "log H", "scale": "linear", "range": [0.0, 2.5], "tick_step": 0.5},
                {"quantity": "density", "unit": "D", "scale": "linear", "range": [0.0, 2.5], "tick_step": 0.5},
                [
                    {"label": "grade_4"},
                    {"label": "grade_2", "coalesce_onto": {"target": "grade_4"}},
                ],
            )
            res = digitize_bitmap_chart(chart, pdf_path, "test-doc")
            by_lbl = {c.label: c for c in res.curves}
            # Coalesced grade_2 should extend all the way to x >= 2.3 just like grade_4
            g2_end = by_lbl["grade_2"].x_start + by_lbl["grade_2"].x_step * (len(by_lbl["grade_2"].values) - 1)
            self.assertGreater(g2_end, 2.30)
            self.assertLess(abs(by_lbl["grade_2"].values[-1] - by_lbl["grade_4"].values[-1]), 0.025)

    # ------------------------------------------------------------------
    # Group 3: 1-bit monochrome dashed curve separation + bundle mode shared toe
    # ------------------------------------------------------------------
    def test_group3_monochrome_dashed_and_bundle_shared_toe(self):
        w, h = 620, 440
        fx0, fy0, fx1, fy1 = 60, 40, 560, 380

        # Case 3a: Solid + dashed crossing monochrome curves on ticks grid
        im_dash = Image.new("L", (w, h), 255)
        dd = ImageDraw.Draw(im_dash)
        dd.rectangle([fx0, fy0, fx1, fy1], outline=0, width=2)
        for i in range(1, 5):
            px = fx0 + i / 5.0 * (fx1 - fx0)
            dd.line([(px, fy1 - 7), (px, fy1)], fill=0, width=2)
            py = fy1 - i / 5.0 * (fy1 - fy0)
            dd.line([(fx0, py), (fx0 + 7, py)], fill=0, width=2)

        xs = np.linspace(400.0, 700.0, 450)
        y_solid = 0.25 + 1.15 * np.exp(-0.5 * ((xs - 550.0) / 48.0) ** 2)
        y_dash = 0.10 + 0.90 * ((xs - 400.0) / 300.0)  # linearly crosses the solid Gaussian
        pts_solid = [(fx0 + (x - 400.0) / 300.0 * (fx1 - fx0), fy1 - (y / 2.0) * (fy1 - fy0)) for x, y in zip(xs, y_solid)]
        dd.line(pts_solid, fill=0, width=3)
        # Draw dashed segments with clean ~13px ink, ~11px gap (duty ~0.55) up to x=700
        for k in range(0, len(xs) - 1, 22):
            hi = min(len(xs), k + 12)
            seg = [(fx0 + (x - 400.0) / 300.0 * (fx1 - fx0), fy1 - (y / 2.0) * (fy1 - fy0)) for x, y in zip(xs[k:hi], y_dash[k:hi])]
            if len(seg) >= 2:
                dd.line(seg, fill=0, width=3)

        # Case 3b: Monochrome bundled characteristic curves sharing toe (log H = -3..+1)
        im_bun = Image.new("L", (w, h), 255)
        db = ImageDraw.Draw(im_bun)
        db.rectangle([fx0, fy0, fx1, fy1], outline=0, width=2)
        for i in range(1, 4):
            px = fx0 + i / 4.0 * (fx1 - fx0)
            db.line([(px, fy1 - 7), (px, fy1)], fill=0, width=2)
            py = fy1 - i / 4.0 * (fy1 - fy0)
            db.line([(fx0, py), (fx0 + 7, py)], fill=0, width=2)
        hx = np.linspace(-2.9, 0.9, 320)
        # Toe stays tight together for hx < -1.5, fans out to 3 slopes for hx > -1.0
        for gamma in (1.15, 0.85, 0.60):
            hy = 0.22 + gamma * np.logaddexp(0.0, 2.2 * (hx + 1.2)) / 2.2
            pts_h = [(fx0 + (x + 3.0) / 4.0 * (fx1 - fx0), fy1 - (y / 3.0) * (fy1 - fy0)) for x, y in zip(hx, hy)]
            db.line(pts_h, fill=0, width=2)

        pdf_bytes = _build_image_pdf(
            [
                {
                    "name": "Im0",
                    "width": w,
                    "height": h,
                    "bpc": 1,
                    "colorspace": "/DeviceGray",
                    "decode": [0, 1],
                    "filter": "FlateDecode",
                    "data": _pack_bits(np.asarray(im_dash) < 128, invert=False),
                    "rect": (72.0, 400.0, w * 72.0 / 300.0, h * 72.0 / 300.0),
                },
                {
                    "name": "Im1",
                    "width": w,
                    "height": h,
                    "bpc": 1,
                    "colorspace": "/DeviceGray",
                    "decode": [0, 1],
                    "filter": "FlateDecode",
                    "data": _pack_bits(np.asarray(im_bun) < 128, invert=False),
                    "rect": (72.0, 200.0, w * 72.0 / 300.0, h * 72.0 / 300.0),
                },
            ]
        )

        with tempfile.TemporaryDirectory() as tmp:
            pdf_path = Path(tmp) / "g3.pdf"
            pdf_path.write_bytes(pdf_bytes)

            c_dash = _chart_meta(
                "g3-dash",
                "spectral_dye_density",
                {"image": "Im0", "approx_frame_px": [fx0, fy0, fx1, fy1], "grid_mode": "ticks", "max_gap_px": 28},
                {"quantity": "wavelength", "unit": "nm", "scale": "linear", "range": [400.0, 700.0], "tick_step": 60.0},
                {"quantity": "spectral_density", "unit": "D", "scale": "linear", "range": [0.0, 2.0], "tick_step": 0.4},
                [
                    {"label": "midscale_neutral", "match": {"style": "solid"}},
                    {"label": "minimum_density", "match": {"style": "dashed"}},
                ],
            )
            res_dash = digitize_bitmap_chart(c_dash, pdf_path, "test-doc")
            by_d = {c.label: c for c in res_dash.curves}
            self.assertGreater(max(by_d["midscale_neutral"].values), 1.30)
            self.assertLess(by_d["minimum_density"].values[0], 0.20)
            self.assertGreater(by_d["minimum_density"].values[-1], 0.90)

            c_bun = _chart_meta(
                "g3-bundle",
                "characteristic_curve",
                {"image": "Im1", "approx_frame_px": [fx0, fy0, fx1, fy1], "grid_mode": "ticks", "trace_mode": "bundle"},
                {"quantity": "log_exposure", "unit": "log H", "scale": "linear", "range": [-3.0, 1.0], "tick_step": 1.0},
                {"quantity": "density", "unit": "D", "scale": "linear", "range": [0.0, 3.0], "tick_step": 0.75},
                [{"label": "blue"}, {"label": "green"}, {"label": "red"}],
                order_by={"key": "max_y", "descending": True, "reason": "B highest Dmax, G middle, R lowest"},
            )
            res_bun = digitize_bitmap_chart(c_bun, pdf_path, "test-doc")
            by_b = {c.label: c for c in res_bun.curves}
            self.assertGreater(by_b["blue"].values[-1], by_b["green"].values[-1])
            self.assertGreater(by_b["green"].values[-1], by_b["red"].values[-1])
            # All 3 must still span back into the shared toe
            self.assertLess(by_b["blue"].x_start, -2.7)
            self.assertLess(by_b["red"].x_start, -2.7)

    # ------------------------------------------------------------------
    # Group 4: Blurred DCTDecode JPEG + ticks_out + Indexed 4-bit palette + Provenance rules
    # ------------------------------------------------------------------
    def test_group4_blurred_dct_ticks_out_indexed_and_provenance(self):
        w, h = 500, 380
        fx0, fy0, fx1, fy1 = 60, 40, 440, 320

        # 4a: Slightly blurred JPEG RGB with outward ticks (ticks_out) and box inside frame masked via mask_boxes
        im_dct = Image.new("RGB", (w, h), (255, 255, 255))
        dj = ImageDraw.Draw(im_dct)
        dj.rectangle([fx0, fy0, fx1, fy1], outline=(0, 0, 0), width=2)
        for i in range(1, 4):
            px = fx0 + i / 4.0 * (fx1 - fx0)
            dj.line([(px, fy1), (px, fy1 + 8)], fill=(0, 0, 0), width=2)
            dj.line([(px, fy0 - 8), (px, fy0)], fill=(0, 0, 0), width=2)
        for i in range(1, 4):
            py = fy1 - i / 4.0 * (fy1 - fy0)
            dj.line([(fx0 - 8, py), (fx0, py)], fill=(0, 0, 0), width=2)
            dj.line([(fx1, py), (fx1 + 8, py)], fill=(0, 0, 0), width=2)
        # Annotation bar inside chart masked out by mask_boxes
        dj.rectangle([90, 60, 240, 95], outline=(0, 0, 0), width=2)
        # Characteristic curve (monotonic)
        hx = np.linspace(-2.9, 0.9, 250)
        hy = 0.25 + 1.8 / (1.0 + np.exp(-2.2 * (hx + 1.0)))
        pts_j = [(fx0 + (x + 3.0) / 4.0 * (fx1 - fx0), fy1 - (y / 2.4) * (fy1 - fy0)) for x, y in zip(hx, hy)]
        dj.line(pts_j, fill=(10, 10, 10), width=3)
        im_dct = im_dct.filter(ImageFilter.GaussianBlur(radius=0.7))
        jpg_buf = io.BytesIO()
        im_dct.save(jpg_buf, format="JPEG", quality=82)

        # 4b: Indexed 4-bit DeviceRGB palette image (Ilford MG RC style)
        # Palette index 0=white, 1=black, 2=red
        pal_bytes = bytes([255, 255, 255, 0, 0, 0, 210, 30, 30] + [0] * (16 - 3) * 3)
        idx_arr = np.zeros((h, w), dtype=np.uint8)
        idx_arr[fy0 : fy0 + 2, fx0 : fx1 + 1] = 1
        idx_arr[fy1 - 1 : fy1 + 1, fx0 : fx1 + 1] = 1
        idx_arr[fy0 : fy1 + 1, fx0 : fx0 + 2] = 1
        idx_arr[fy0 : fy1 + 1, fx1 - 1 : fx1 + 1] = 1
        # Ticks inside
        for i in range(1, 4):
            px = int(round(fx0 + i / 4.0 * (fx1 - fx0)))
            idx_arr[fy1 - 7 : fy1, px : px + 2] = 1
            py = int(round(fy1 - i / 4.0 * (fy1 - fy0)))
            idx_arr[py : py + 2, fx0 : fx0 + 7] = 1
        for px in range(fx0 + 8, fx1 - 8):
            xval = 380.0 + (px - fx0) / (fx1 - fx0) * 320.0
            yval = 1.4 * np.exp(-0.5 * ((xval - 540.0) / 45.0) ** 2)
            py = int(round(fy1 - (yval / 2.0) * (fy1 - fy0)))
            idx_arr[py - 1 : py + 2, px] = 2
        row_bytes = (w * 4 + 7) // 8
        nib = np.zeros((h, row_bytes), dtype=np.uint8)
        padded_w = row_bytes * 2
        idx_pad = np.zeros((h, padded_w), dtype=np.uint8)
        idx_pad[:, :w] = idx_arr
        nib[:] = (idx_pad[:, 0::2] << 4) | idx_pad[:, 1::2]

        pdf_bytes = _build_image_pdf(
            [
                {
                    "name": "Im0",
                    "width": w,
                    "height": h,
                    "bpc": 8,
                    "colorspace": "/DeviceRGB",
                    "filter": "DCTDecode",
                    "data": jpg_buf.getvalue(),
                    "rect": (72.0, 420.0, w * 72.0 / 150.0, h * 72.0 / 150.0),
                },
                {
                    "name": "Im1",
                    "width": w,
                    "height": h,
                    "bpc": 4,
                    "colorspace": f"[/Indexed /DeviceRGB 15 <{pal_bytes.hex()}>]",
                    "filter": "FlateDecode",
                    "data": zlib.compress(nib.tobytes()),
                    "rect": (72.0, 200.0, w * 72.0 / 150.0, h * 72.0 / 150.0),
                },
            ]
        )

        with tempfile.TemporaryDirectory() as tmp_s:
            tmp = Path(tmp_s)
            pdf_path = tmp / "g4.pdf"
            pdf_path.write_bytes(pdf_bytes)
            ims = {im.name: im for im in extract_page_images(pdf_path, 1)}
            self.assertEqual(ims["Im0"].pdf_filter, "DCTDecode")
            self.assertEqual(ims["Im1"].colorspace, "Indexed")

            # Full end-to-end digitize_document producing material file & validating with check_project
            c_dct = _chart_meta(
                "g4-dct-char",
                "characteristic_curve",
                {
                    "image": "Im0",
                    "approx_frame_px": [fx0, fy0, fx1, fy1],
                    "grid_mode": "ticks_out",
                    "mask_boxes": [{"box": [85, 55, 245, 100], "reason": "annotation box inside top-left"}],
                },
                {"quantity": "log_exposure", "unit": "log H", "scale": "linear", "range": [-3.0, 1.0], "tick_step": 1.0},
                {"quantity": "density", "unit": "D", "scale": "linear", "range": [0.0, 2.4], "tick_step": 0.6},
                [{"label": "neutral"}],
            )
            c_idx = _chart_meta(
                "g4-idx-dye",
                "spectral_dye_density",
                {"image": "Im1", "approx_frame_px": [fx0, fy0, fx1, fy1], "grid_mode": "ticks", "curve_mode": "color"},
                {"quantity": "wavelength", "unit": "nm", "scale": "linear", "range": [380.0, 700.0], "tick_step": 80.0},
                {"quantity": "spectral_density", "unit": "D", "scale": "linear", "range": [0.0, 2.0], "tick_step": 0.5},
                [{"label": "magenta_dye", "match": {"rgb": [210, 30, 30]}}],
            )
            proj = tmp / "proj"
            (proj / "charts").mkdir(parents=True)
            (proj / "data").mkdir()
            (proj / "overlays").mkdir()
            chart_file_dict = {
                "schema_version": 1,
                "doc_id": "test-doc",
                "materials": {
                    "test-film": {
                        "manufacturer": "Test",
                        "product": "Test Bitmap Film",
                        "type": "black_and_white_negative",
                        "density_type": "diffuse",
                    }
                },
                "charts": [c_dct, c_idx],
            }
            doc_entry = {
                "id": "test-doc",
                "publisher": "Test",
                "document_number": "T-1",
                "title": "Test",
                "revision": "1",
                "url": "https://example.com/t1.pdf",
                "mirror": False,
                "sha256": hashlib.sha256(pdf_bytes).hexdigest(),
                "bytes": len(pdf_bytes),
                "retrieved": "2026-12-16",
                "kind": "manufacturer-datasheet",
                "license_note": "n",
                "used_for": ["test-film"],
            }
            (proj / "sources.json").write_text(json.dumps({"schema_version": 1, "documents": [doc_entry]}), encoding="utf-8")

            results = digitize_document(chart_file_dict, doc_entry, pdf_path)
            written = write_material_files(chart_file_dict, results, proj / "data")
            self.assertEqual(len(written), 1)
            svg_out = proj / "overlays" / f"{results[0].chart['chart_id']}.svg"
            svg_out.write_text(render_bitmap_svg(results[0]), encoding="utf-8")
            self.assertEqual(check_project(proj), [])
            self.assertTrue(svg_out.exists())

            # Negative provenance assertions for pdf-bitmap limits:
            bad = json.loads((proj / "data" / "test-film.json").read_text(encoding="utf-8"))
            # 1) Above BITMAP_MAX_TOL must fail check_project
            bad_tol = json.loads(json.dumps(bad))
            bad_tol["charts"][0]["curves"][0]["provenance"]["max_tick_residual"]["y"] = BITMAP_MAX_TOL["density"] + 0.01
            (proj / "data" / "test-film.json").write_text(json.dumps(bad_tol), encoding="utf-8")
            self.assertTrue(any("above tolerance" in e for e in check_project(proj)))

            # 2) Missing source_image must fail check_project
            bad_img = json.loads(json.dumps(bad))
            del bad_img["charts"][0]["curves"][0]["provenance"]["source_image"]
            (proj / "data" / "test-film.json").write_text(json.dumps(bad_img), encoding="utf-8")
            self.assertTrue(any("source_image" in e for e in check_project(proj)))

            # 3) Monotonic drop larger than BITMAP_MONOTONIC_CAP must fail check_project
            bad_mono = json.loads(json.dumps(bad))
            vals = bad_mono["charts"][0]["curves"][0]["values"]
            vals[20] = round(vals[19] - (BITMAP_MONOTONIC_CAP + 0.03), 4)
            (proj / "data" / "test-film.json").write_text(json.dumps(bad_mono), encoding="utf-8")
            self.assertTrue(any("falls" in e or "rises" in e for e in check_project(proj)), check_project(proj))


if __name__ == "__main__":
    unittest.main()
