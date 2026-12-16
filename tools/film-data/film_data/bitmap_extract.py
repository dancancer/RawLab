"""Extract raw embedded raster images from PDF pages using pdfminer.six + Pillow.

Only MIT/BSD/HPND-compatible libraries are used; whole-page rasterization is avoided so each
embedded chart image retains its exact native pixel grid, filter, and bit-mask layers.
"""

from __future__ import annotations

import io
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image
from pdfminer.high_level import extract_pages
from pdfminer.layout import LTImage
from pdfminer.pdftypes import resolve1
from pdfminer.psparser import literal_name


@dataclass
class ExtractedImage:
    name: str
    page: int
    bbox: tuple[float, float, float, float]
    width: int
    height: int
    dpi: tuple[float, float]
    pdf_filter: str
    colorspace: str
    bits_per_component: int
    image_mask: bool
    rgb: np.ndarray  # (H, W, 3) uint8, white background
    mask: np.ndarray | None = None  # (H, W) bool True = ink foreground for 1-bit layers

    def metadata(self) -> dict:
        return {
            "page": self.page,
            "image_name": self.name,
            "width_px": self.width,
            "height_px": self.height,
            "dpi": [round(self.dpi[0], 1), round(self.dpi[1], 1)],
            "filter": self.pdf_filter,
        }


def _walk_images(obj):
    if isinstance(obj, LTImage):
        yield obj
    elif hasattr(obj, "__iter__"):
        for child in obj:
            yield from _walk_images(child)


def _resolve_colorspace(cs):
    cs = resolve1(cs)
    if cs is None:
        return ("DeviceGray", None)
    if isinstance(cs, list):
        head = literal_name(cs[0])
        if head == "Indexed":
            base_name, _ = _resolve_colorspace(cs[1])
            hival = int(cs[2])
            pal_obj = resolve1(cs[3])
            pal_bytes = pal_obj.get_data() if hasattr(pal_obj, "get_data") else bytes(pal_obj)
            return ("Indexed", (base_name, hival, pal_bytes))
        if head == "ICCBased":
            n = int(resolve1(cs[1]).attrs.get("N", 3))
            return ({1: "DeviceGray", 3: "DeviceRGB", 4: "DeviceCMYK"}.get(n, "DeviceRGB"), None)
        return (head, None)
    return (literal_name(cs), None)


def _cmyk_to_rgb_uint8(cmyk: np.ndarray) -> np.ndarray:
    arr = cmyk.astype(np.float64) / 255.0
    c, m, y, k = arr[..., 0], arr[..., 1], arr[..., 2], arr[..., 3]
    rgb = np.stack([(1.0 - c) * (1.0 - k), (1.0 - m) * (1.0 - k), (1.0 - y) * (1.0 - k)], axis=-1)
    return np.clip(np.round(rgb * 255.0), 0, 255).astype(np.uint8)


def decode_ltimage(im: LTImage, page_no: int) -> ExtractedImage:
    w, h = int(im.srcsize[0]), int(im.srcsize[1])
    bpc = int(im.bits)
    stream = im.stream
    attrs = stream.attrs
    flts = [literal_name(f[0]) if isinstance(f, tuple) else literal_name(f) for f in stream.get_filters()]
    filter_str = "+".join(flts) if flts else "Raw"
    decode_arr = resolve1(attrs.get("Decode")) if attrs.get("Decode") is not None else None
    imagemask = bool(attrs.get("ImageMask", False))
    cs_kind, pal_info = _resolve_colorspace(attrs.get("ColorSpace"))
    pw, ph = im.bbox[2] - im.bbox[0], im.bbox[3] - im.bbox[1]
    dpi = (w / (pw / 72.0) if pw > 0 else 0.0, h / (ph / 72.0) if ph > 0 else 0.0)

    mask: np.ndarray | None = None
    if flts == ["DCTDecode"]:
        pil = Image.open(io.BytesIO(stream.get_rawdata()))
        if pil.mode == "CMYK" and decode_arr is not None and list(decode_arr)[:2] == [1, 0]:
            arr = 255 - np.asarray(pil, dtype=np.uint8)
            rgb = _cmyk_to_rgb_uint8(arr)
        else:
            rgb = np.asarray(pil.convert("RGB"), dtype=np.uint8)
    else:
        data = stream.get_data()
        if imagemask or (bpc == 1 and cs_kind in ("DeviceGray", "Separation")):
            row_bytes = (w + 7) // 8
            buf = np.frombuffer(data[: row_bytes * h], dtype=np.uint8).reshape(h, row_bytes)
            bits = np.unpackbits(buf, axis=1)[:, :w]
            if decode_arr is not None and len(decode_arr) >= 2 and list(decode_arr)[:2] == [1, 0]:
                bits = 1 - bits
            # PDF spec [0, 1] default: 0 = ink/black, 1 = white/transparent
            mask = bits == 0
            gray = (bits * 255).astype(np.uint8)
            rgb = np.repeat(gray[..., None], 3, axis=-1)
        elif cs_kind == "Indexed":
            base_name, hival, pal_bytes = pal_info
            ncomp = 3 if base_name == "DeviceRGB" else (4 if base_name == "DeviceCMYK" else 1)
            pal = np.frombuffer(pal_bytes[: (hival + 1) * ncomp], dtype=np.uint8).reshape(hival + 1, ncomp)
            if bpc == 8:
                idx = np.frombuffer(data[: w * h], dtype=np.uint8).reshape(h, w)
            elif bpc == 4:
                row_bytes = (w * 4 + 7) // 8
                raw = np.frombuffer(data[: row_bytes * h], dtype=np.uint8).reshape(h, row_bytes)
                idx = np.empty((h, row_bytes * 2), dtype=np.uint8)
                idx[:, 0::2] = (raw >> 4) & 0xF
                idx[:, 1::2] = raw & 0xF
                idx = idx[:, :w]
            elif bpc == 1:
                row_bytes = (w + 7) // 8
                raw = np.frombuffer(data[: row_bytes * h], dtype=np.uint8).reshape(h, row_bytes)
                idx = np.unpackbits(raw, axis=1)[:, :w]
            else:
                raise ValueError(f"unsupported Indexed bits={bpc}")
            mapped = pal[idx]
            if ncomp == 4:
                rgb = _cmyk_to_rgb_uint8(mapped)
            elif ncomp == 1:
                rgb = np.repeat(mapped, 3, axis=-1)
            else:
                rgb = mapped
        elif cs_kind == "DeviceRGB" and bpc == 8:
            rgb = np.frombuffer(data[: w * h * 3], dtype=np.uint8).reshape(h, w, 3).copy()
        elif cs_kind == "DeviceCMYK" and bpc == 8:
            cmyk = np.frombuffer(data[: w * h * 4], dtype=np.uint8).reshape(h, w, 4)
            rgb = _cmyk_to_rgb_uint8(cmyk)
        elif cs_kind == "DeviceGray" and bpc == 8:
            gray = np.frombuffer(data[: w * h], dtype=np.uint8).reshape(h, w)
            rgb = np.repeat(gray[..., None], 3, axis=-1)
        else:
            raise ValueError(f"unsupported image colorspace={cs_kind!r}, bpc={bpc}, filters={flts}")

    return ExtractedImage(
        name=str(im.name),
        page=page_no,
        bbox=(float(im.bbox[0]), float(im.bbox[1]), float(im.bbox[2]), float(im.bbox[3])),
        width=w,
        height=h,
        dpi=dpi,
        pdf_filter=filter_str,
        colorspace=cs_kind,
        bits_per_component=bpc,
        image_mask=imagemask,
        rgb=rgb,
        mask=mask,
    )


def extract_page_images(pdf_path: Path, page_no: int) -> list[ExtractedImage]:
    """Decode every LTImage on 1-based ``page_no`` of ``pdf_path``."""
    out: list[ExtractedImage] = []
    for layout in extract_pages(pdf_path, page_numbers=[page_no - 1]):
        for im in _walk_images(layout):
            out.append(decode_ltimage(im, page_no))
    return out
