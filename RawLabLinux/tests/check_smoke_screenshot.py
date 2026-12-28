#!/usr/bin/env python3
"""Check RawLabLinux smoke screenshots: empty dark canvas or rendered photo viewport."""

from __future__ import annotations

import argparse
import struct
import sys
import zlib


def read_png_rgb(path: str) -> tuple[int, int, int, bytes]:
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a PNG file")
    pos = 8
    idat = bytearray()
    saw_ihdr = False
    saw_iend = False
    width = height = bit_depth = color_type = interlace = 0
    while pos < len(data):
        if pos + 8 > len(data):
            raise ValueError(f"{path} has a truncated PNG chunk header")
        length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
        if pos + 12 + length > len(data):
            raise ValueError(f"{path} has a truncated PNG chunk payload ({ctype!r})")
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            if len(chunk) != 13:
                raise ValueError(f"{path} has invalid IHDR length {len(chunk)}")
            width, height, bit_depth, color_type = struct.unpack(">IIBB", chunk[:10])
            interlace = chunk[12]
            saw_ihdr = True
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            saw_iend = True
            break
    if not saw_ihdr or not saw_iend or width <= 0 or height <= 0 or not idat:
        raise ValueError(f"{path} is missing required PNG chunks or has empty dimensions")
    # Qt saves grabWindow() as non-interlaced 8-bit RGB or RGBA.
    if bit_depth != 8 or color_type not in (2, 6) or interlace != 0:
        raise ValueError(f"unexpected PNG layout: depth={bit_depth} color={color_type} interlace={interlace}")
    channels = 3 if color_type == 2 else 4
    stride = width * channels
    raw = zlib.decompress(bytes(idat))
    expected_len = height * (1 + stride)
    if len(raw) != expected_len:
        raise ValueError(f"unexpected decompressed PNG size: got {len(raw)}, expected {expected_len}")
    out = bytearray(height * stride)
    prev = bytearray(stride)
    src = 0
    for row in range(height):
        ftype = raw[src]
        line = bytearray(raw[src + 1:src + 1 + stride])
        src += 1 + stride
        if ftype == 0:
            pass
        elif ftype in (1, 2, 3, 4):
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = prev[i]
                c = prev[i - channels] if i >= channels else 0
                if ftype == 1:
                    line[i] = (line[i] + a) & 0xFF
                elif ftype == 2:
                    line[i] = (line[i] + b) & 0xFF
                elif ftype == 3:
                    line[i] = (line[i] + ((a + b) >> 1)) & 0xFF
                else:
                    p = a + b - c
                    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                    line[i] = (line[i] + (a if pa <= pb and pa <= pc else (b if pb <= pc else c))) & 0xFF
        else:
            raise ValueError(f"unsupported PNG filter type {ftype} at row {row}")
        out[row * stride:(row + 1) * stride] = line
        prev = line
    return width, height, channels, bytes(out)


def check_photo_region(
    width: int,
    height: int,
    channels: int,
    pixels: bytes,
    bg_rgb: bytes,
    tol: int,
) -> int:
    # Crop inside the central photo canvas, adapting cleanly to wide (>=1180 px)
    # docked 3-column layouts, compact (<1180 px) layouts, and small windows.
    if height > 140:
        top = min(height - 1, max(82, int(height * 0.09)))
        bottom = max(top + 1, min(height, height - max(46, int(height * 0.05))))
    else:
        top = 0
        bottom = height

    if width >= 1180:
        left = min(width - 1, max(240, int(width * 0.18)))
        right = max(left + 1, min(width, width - max(312, int(width * 0.22))))
    elif width >= 600:
        left = min(width - 1, 16)
        right = max(left + 1, min(width, width - 290))
    else:
        left = 0
        right = width

    total = 0
    non_bg = 0
    non_opaque = 0
    distinct_samples: set[tuple[int, int, int]] = set()
    min_rgb = [255, 255, 255]
    max_rgb = [0, 0, 0]

    stride = width * channels
    diff_thresh = max(tol + 8, 10)
    for y in range(top, bottom):
        row_off = y * stride
        for x in range(left, right):
            idx = row_off + x * channels
            r, g, b = pixels[idx], pixels[idx + 1], pixels[idx + 2]
            total += 1
            if channels == 4 and pixels[idx + 3] < 255 - tol:
                non_opaque += 1
            if (
                abs(r - bg_rgb[0]) > diff_thresh
                or abs(g - bg_rgb[1]) > diff_thresh
                or abs(b - bg_rgb[2]) > diff_thresh
            ):
                non_bg += 1
                if len(distinct_samples) < 256:
                    distinct_samples.add((r >> 2, g >> 2, b >> 2))
                min_rgb[0] = min(min_rgb[0], r)
                min_rgb[1] = min(min_rgb[1], g)
                min_rgb[2] = min(min_rgb[2], b)
                max_rgb[0] = max(max_rgb[0], r)
                max_rgb[1] = max(max_rgb[1], g)
                max_rgb[2] = max(max_rgb[2], b)

    ratio = non_bg / total if total else 0.0
    print(
        f"photo smoke screenshot {width}x{height} (canvas {right - left}x{bottom - top}): "
        f"{ratio:.2%} photo pixels, {len(distinct_samples)} quantized tones, "
        f"rgb min={tuple(min_rgb)} max={tuple(max_rgb)}, non_opaque={non_opaque}"
    )
    if non_opaque > 0:
        print(f"expected opaque photo canvas, found {non_opaque} translucent pixels", file=sys.stderr)
        return 1
    if ratio < 0.05:
        print(f"expected >= 5% non-background photo pixels, got {ratio:.2%}", file=sys.stderr)
        return 1
    if len(distinct_samples) < 4:
        print(f"expected non-uniform photo content (>= 4 tones), got {len(distinct_samples)}", file=sys.stderr)
        return 1
    return 0


def check_histogram(width: int, channels: int, pixels: bytes) -> int:
    # The histogram sits at the top of the right-hand panel. Qt 6.10.3 once painted it as a grey
    # triangle while its data and signals were fine, so only the pixels on screen can prove it.
    coloured = 0
    for y in range(140, 210):
        for x in range(width - 294, width - 10):
            idx = (y * width + x) * channels
            rgb = pixels[idx:idx + 3]
            coloured += max(rgb) - min(rgb) > 30
    print(f"histogram: {coloured} coloured pixels")
    if coloured < 300:
        print(f"expected the RGB histogram curves, got {coloured} coloured pixels", file=sys.stderr)
        return 1
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("png")
    parser.add_argument("--background", required=True, help="expected canvas colour as RRGGBB")
    parser.add_argument("--tolerance", type=int, default=2, help="per-channel tolerance in 8-bit steps")
    parser.add_argument("--min-coverage", type=float, default=0.99)
    parser.add_argument(
        "--max-bright-ratio",
        type=float,
        default=1.0,
        help="maximum allowed fraction of bright pixels (max channel > 96) in empty darkroom checks",
    )
    parser.add_argument(
        "--expect-photo",
        action="store_true",
        help="verify the central viewport contains non-uniform opaque photo pixels distinct from --background "
             "and the histogram is drawn",
    )
    args = parser.parse_args()

    bg = args.background
    if len(bg) != 6 or any(ch not in "0123456789abcdefABCDEF" for ch in bg):
        parser.error("--background must be exactly 6 hex characters (RRGGBB)")
    width, height, channels, pixels = read_png_rgb(args.png)
    expected = bytes.fromhex(bg)
    tol = args.tolerance

    if args.expect_photo:
        return (check_photo_region(width, height, channels, pixels, expected, tol)
                or check_histogram(width, channels, pixels))

    matching = 0
    bright = 0
    for i in range(0, len(pixels), channels):
        r, g, b = pixels[i], pixels[i + 1], pixels[i + 2]
        if (
            abs(r - expected[0]) <= tol
            and abs(g - expected[1]) <= tol
            and abs(b - expected[2]) <= tol
            and (channels == 3 or pixels[i + 3] >= 255 - tol)
        ):
            matching += 1
        if max(r, g, b) > 96:
            bright += 1
    total_px = width * height
    coverage = matching / total_px if total_px else 0.0
    bright_ratio = bright / total_px if total_px else 0.0
    print(
        f"smoke screenshot {width}x{height}: {coverage:.2%} of pixels within {tol} of #{args.background}, "
        f"{bright_ratio:.2%} bright (>96)"
    )
    if coverage < args.min_coverage:
        print(f"expected at least {args.min_coverage:.0%} canvas-coloured pixels", file=sys.stderr)
        return 1
    if bright_ratio > args.max_bright_ratio:
        print(
            f"expected at most {args.max_bright_ratio:.0%} bright pixels in darkroom shell, got {bright_ratio:.2%}",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
