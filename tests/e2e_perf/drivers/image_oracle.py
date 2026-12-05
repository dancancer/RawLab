"""Opaque-box image decoding, pixel-difference metrics, hashes, and GainMap/EXIF checks."""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import math
from pathlib import Path
import struct
from typing import Sequence


@dataclass(frozen=True)
class PixelCompareResult:
    width: int
    height: int
    channels: int
    max_diff: int
    rmse_u8: float
    rmse_norm: float
    psnr_db: float
    mean_abs_diff: float


def fnv1a64(data: bytes) -> int:
    h = 14695981039346656037
    for b in data:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def decode_image_rgb8(path: Path) -> tuple[int, int, bytes]:
    """Decode PNG/JPEG/TIFF/PPM/WEBP to packed RGB8 bytes `(width, height, rgb_bytes)`."""
    if path.suffix.lower() == ".ppm":
        return _decode_ppm(path)
    from PIL import Image

    with Image.open(path) as img:
        rgb = img.convert("RGB")
        w, h = rgb.size
        return w, h, rgb.tobytes()


def _decode_ppm(path: Path) -> tuple[int, int, bytes]:
    raw = path.read_bytes()
    if not raw.startswith(b"P6"):
        raise ValueError(f"Unsupported PPM magic in {path}")
    idx = 2
    tokens: list[bytes] = []
    n = len(raw)
    while len(tokens) < 3 and idx < n:
        while idx < n and raw[idx] in b" \t\r\n":
            idx += 1
        if idx < n and raw[idx] == ord("#"):
            while idx < n and raw[idx] != ord("\n"):
                idx += 1
            continue
        start = idx
        while idx < n and raw[idx] not in b" \t\r\n":
            idx += 1
        if idx > start:
            tokens.append(raw[start:idx])
    if len(tokens) != 3:
        raise ValueError(f"Malformed PPM header in {path}")
    w, h, maxval = int(tokens[0]), int(tokens[1]), int(tokens[2])
    if maxval != 255:
        raise ValueError(f"Unsupported PPM maxval={maxval} in {path}")
    idx += 1  # single whitespace byte after maxval
    expected = w * h * 3
    pixels = raw[idx : idx + expected]
    if len(pixels) != expected:
        raise ValueError(f"Truncated PPM payload in {path}: expected {expected}, got {len(pixels)}")
    return w, h, pixels


def decode_raw_buffer(
    path: Path,
    width: int,
    height: int,
    channels: int = 4,
    bits_per_channel: int = 8,
    stride_bytes: int | None = None,
) -> list[int]:
    """Read tightly packed or strided raw 8-bit/16-bit buffer into flat sample list."""
    data = path.read_bytes()
    bpp = channels * (bits_per_channel // 8)
    stride = stride_bytes if stride_bytes is not None else width * bpp
    expected_min = (height - 1) * stride + width * bpp
    if len(data) < expected_min:
        raise ValueError(f"Buffer {path} too small: {len(data)} < {expected_min}")
    fmt = f"<{width * channels}{'H' if bits_per_channel == 16 else 'B'}"
    out: list[int] = []
    row_bytes = width * bpp
    for y in range(height):
        off = y * stride
        out.extend(struct.unpack(fmt, data[off : off + row_bytes]))
    return out


def compare_rgb8(
    a_bytes: bytes,
    b_bytes: bytes,
    width: int,
    height: int,
    channels: int = 3,
) -> PixelCompareResult:
    expected = width * height * channels
    if len(a_bytes) != expected or len(b_bytes) != expected:
        raise ValueError(
            f"Buffer size mismatch for {width}x{height}x{channels}: "
            f"a={len(a_bytes)}, b={len(b_bytes)}, expected={expected}"
        )
    max_diff = 0
    sq_sum = 0
    abs_sum = 0
    for av, bv in zip(a_bytes, b_bytes):
        d = abs(av - bv)
        if d > max_diff:
            max_diff = d
        sq_sum += d * d
        abs_sum += d
    rmse_u8 = math.sqrt(sq_sum / expected) if expected else 0.0
    rmse_norm = rmse_u8 / 255.0
    psnr_db = float("inf") if sq_sum == 0 else (20.0 * math.log10(255.0 / rmse_u8))
    return PixelCompareResult(
        width=width,
        height=height,
        channels=channels,
        max_diff=max_diff,
        rmse_u8=rmse_u8,
        rmse_norm=rmse_norm,
        psnr_db=psnr_db,
        mean_abs_diff=(abs_sum / expected) if expected else 0.0,
    )


def compare_image_files(path_a: Path, path_b: Path) -> PixelCompareResult:
    wa, ha, ba = decode_image_rgb8(path_a)
    wb, hb, bb = decode_image_rgb8(path_b)
    if (wa, ha) != (wb, hb):
        raise ValueError(f"Dimension mismatch: {path_a} ({wa}x{ha}) vs {path_b} ({wb}x{hb})")
    return compare_rgb8(ba, bb, wa, ha, channels=3)


def compute_histogram_rgb8(rgb_bytes: bytes) -> tuple[list[int], list[int], list[int]]:
    r_bins = [0] * 256
    g_bins = [0] * 256
    b_bins = [0] * 256
    mv = memoryview(rgb_bytes)
    for i in range(0, len(mv), 3):
        r_bins[mv[i]] += 1
        g_bins[mv[i + 1]] += 1
        b_bins[mv[i + 2]] += 1
    return r_bins, g_bins, b_bins


def compute_mean_and_rms_rgb8(rgb_bytes: bytes) -> tuple[list[float], list[float]]:
    n_px = len(rgb_bytes) // 3
    if n_px == 0:
        return [0.0, 0.0, 0.0], [0.0, 0.0, 0.0]
    sums = [0, 0, 0]
    sq_sums = [0, 0, 0]
    mv = memoryview(rgb_bytes)
    for i in range(0, len(mv), 3):
        for c in range(3):
            v = mv[i + c]
            sums[c] += v
            sq_sums[c] += v * v
    means = [s / n_px for s in sums]
    rms = [math.sqrt(sq / n_px) for sq in sq_sums]
    return means, rms


def inspect_exif_tags(path: Path) -> dict[int, object]:
    from PIL import Image

    with Image.open(path) as img:
        exif = img.getexif()
        return dict(exif.items())


def inspect_jpeg_markers(path: Path) -> dict[str, object]:
    """Scan JPEG segments for EXIF APP1, XMP APP1, GainMap/GContainer tags, and MPF APP2."""
    data = path.read_bytes()
    if len(data) < 4 or data[:2] != b"\xFF\xD8":
        raise ValueError(f"Not a JPEG file: {path}")
    pos = 2
    has_exif = False
    has_mpf = False
    xmp_packets: list[str] = []
    app_markers: list[str] = []

    while pos + 4 <= len(data):
        if data[pos] != 0xFF:
            break
        while pos < len(data) and data[pos] == 0xFF:
            pos += 1
        if pos >= len(data):
            break
        marker = data[pos]
        pos += 1
        if marker in (0xD8, 0xD9) or (0xD0 <= marker <= 0xD7):
            continue
        if marker == 0xDA:  # SOS: image scan data starts
            break
        if pos + 2 > len(data):
            break
        seg_len = int.from_bytes(data[pos : pos + 2], "big")
        if seg_len < 2 or pos + seg_len > len(data):
            break
        payload = data[pos + 2 : pos + seg_len]
        app_markers.append(f"0xFF{marker:02X}")
        if marker == 0xE1:
            if payload.startswith(b"Exif\x00\x00"):
                has_exif = True
            elif payload.startswith(b"http://ns.adobe.com/xap/1.0/\x00"):
                xmp_packets.append(payload[29:].decode("utf-8", errors="replace"))
        elif marker == 0xE2 and payload.startswith(b"MPF\x00"):
            has_mpf = True
        pos += seg_len

    joined_xmp = "\n".join(xmp_packets)
    has_gainmap_xmp = any(
        tok in joined_xmp
        for tok in ("hdrgm:", "GainMap", "GContainer", "HDRGainMap", "Item:Semantic=\"GainMap\"")
    )
    return {
        "has_exif": has_exif,
        "has_mpf": has_mpf,
        "has_xmp": bool(xmp_packets),
        "has_gainmap_xmp": has_gainmap_xmp,
        "markers": app_markers,
        "xmp_preview": joined_xmp[:2048],
    }


def has_gainmap_metadata(path: Path) -> bool:
    info = inspect_jpeg_markers(path)
    return bool(info["has_gainmap_xmp"] or info["has_mpf"])
