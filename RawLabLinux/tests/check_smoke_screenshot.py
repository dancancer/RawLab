#!/usr/bin/env python3
"""Check the RawLabLinux smoke screenshot: the first frame must be the empty dark canvas."""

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
    # Qt 把窗口截图存成 8 位 RGB 或 RGBA、不交错；其他格式说明截图路径变了，直接报错而不是猜。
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


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("png")
    parser.add_argument("--background", required=True, help="expected canvas colour as RRGGBB")
    parser.add_argument("--tolerance", type=int, default=2, help="per-channel tolerance in 8-bit steps")
    parser.add_argument("--min-coverage", type=float, default=0.99)
    args = parser.parse_args()

    bg = args.background
    if len(bg) != 6 or any(ch not in "0123456789abcdefABCDEF" for ch in bg):
        parser.error("--background must be exactly 6 hex characters (RRGGBB)")
    width, height, channels, pixels = read_png_rgb(args.png)
    expected = bytes.fromhex(bg)
    tol = args.tolerance
    matching = sum(
        1
        for i in range(0, len(pixels), channels)
        if abs(pixels[i] - expected[0]) <= tol
        and abs(pixels[i + 1] - expected[1]) <= tol
        and abs(pixels[i + 2] - expected[2]) <= tol
        and (channels == 3 or pixels[i + 3] >= 255 - tol)
    )
    coverage = matching / (width * height) if width and height else 0.0
    print(f"smoke screenshot {width}x{height}: {coverage:.2%} of pixels within {tol} of #{args.background}")
    if coverage < args.min_coverage:
        print(f"expected at least {args.min_coverage:.0%} canvas-coloured pixels", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
