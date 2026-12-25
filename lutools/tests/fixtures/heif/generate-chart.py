#!/usr/bin/env python3
"""写出一张算出来的 HEIF 色块图，用来测试 HEIF 解码；不含任何照片。

容器照索尼相机的写法：主图是网格，带旋转、nclx 颜色说明和 Exif。
用法见 README.md；需要 x265。
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

TILE, COLUMNS, ROWS = 64, 2, 2
WIDTH, HEIGHT = TILE * COLUMNS, 96
# 每格 32x32，按存储方向从左到右、从上到下；数值是 sRGB 的 8 位编码。
PATCHES = [
    [(16, 16, 16), (90, 90, 90), (170, 170, 170), (245, 245, 245)],
    [(200, 40, 40), (40, 160, 50), (40, 60, 200), (220, 190, 40)],
    [(120, 60, 150), (30, 150, 160), (230, 150, 120), (60, 80, 60)],
]
# 自带缩略图的行序故意颠倒，测试由此看出用的是哪一张。
THUMBNAIL_PATCHES = PATCHES[::-1]


def box(kind, payload=b""):
    return struct.pack(">I4s", 8 + len(payload), kind) + payload


def full(kind, version, flags, payload=b""):
    return box(kind, struct.pack(">I", version << 24 | flags) + payload)


def ycc(rgb, depth):
    r, g, b = (v / 255 for v in rgb)
    y = 0.299 * r + 0.587 * g + 0.114 * b
    top = (1 << depth) - 1
    return round(y * top), round((b - y) / 1.772 * top) + (1 << depth - 1), round((r - y) / 1.402 * top) + (1 << depth - 1)


def plane(x0, y0, width, height, component, sx, sy, depth, patches, cell):
    out = bytearray()
    for y in range(0, height, sy):
        for x in range(0, width, sx):
            row = min((y0 + y) // cell, len(patches) - 1)
            column = min((x0 + x) // cell, len(patches[0]) - 1)
            value = ycc(patches[row][column], depth)[component]
            out += struct.pack("<H", value) if depth > 8 else bytes([value])
    return bytes(out)


def encode(x0, y0, width, height, chroma, depth, patches=PATCHES, cell=32):
    sx, sy = {"420": (2, 2), "422": (2, 1), "444": (1, 1)}[chroma]
    raw = b"".join(plane(x0, y0, width, height, component, *step, depth, patches, cell)
                   for component, step in enumerate([(1, 1), (sx, sy), (sx, sy)]))
    with tempfile.TemporaryDirectory() as folder:
        source, target = os.path.join(folder, "in.yuv"), os.path.join(folder, "out.hevc")
        with open(source, "wb") as handle:
            handle.write(raw)
        subprocess.run(["x265", "--input", source, "--input-res", f"{width}x{height}", "--fps", "1", "--input-csp", f"i{chroma}",
                        "--input-depth", str(depth), "--output-depth", str(depth), "--frames", "1", "--keyint", "1", "--qp", "4",
                        "--ctu", "16", "--no-info", "--no-wpp", "--range", "full", "--colorprim", "bt709", "--colormatrix", "smpte170m",
                        "--transfer", "iec61966-2-1", "-o", target], check=True, capture_output=True)
        with open(target, "rb") as handle:
            stream = handle.read()
    units = [u.rstrip(b"\0") if i else u for i, u in enumerate(stream.replace(b"\0\0\0\1", b"\0\0\1").split(b"\0\0\1"))][1:]
    return units


def bits_of(unit):
    return unit.replace(b"\0\0\3", b"\0\0")


def config(units, chroma, depth):
    sets = {kind: [u for u in units if (u[0] >> 1 & 63) == kind] for kind in (32, 33, 34)}
    general = bits_of(sets[33][0])[3:15]  # SPS 里的 profile_tier_level
    payload = b"\1" + general + struct.pack(">HBBBB", 0xF000, 0xFC, 0xFC | {"420": 1, "422": 2, "444": 3}[chroma],
                                            0xF8 | depth - 8, 0xF8 | depth - 8) + struct.pack(">HB", 0, 0x0F) + b"\3"
    for kind, found in sets.items():
        payload += struct.pack(">BH", 0x80 | kind, len(found)) + b"".join(struct.pack(">H", len(u)) + u for u in found)
    data = b"".join(struct.pack(">I", len(u)) + u for u in units if (u[0] >> 1 & 63) < 32)
    return box(b"hvcC", payload), data


def exif():
    def ascii_entry(tag, text):
        return tag, 2, text.encode() + b"\0"
    entries = [ascii_entry(0x10F, "RawLab"), ascii_entry(0x110, "Chart"), (0x112, 3, struct.pack(">HH", 8, 0)),
               ascii_entry(0x132, "2026:01:02 03:04:05")]
    at = 8 + 2 + 12 * len(entries) + 4
    table, extra = b"", b""
    for tag, kind, value in entries:
        count = len(value) if kind == 2 else 1
        if len(value) > 4:
            table += struct.pack(">HHII", tag, kind, count, at + len(extra))
            extra += value + b"\0" * (len(value) & 1)
        else:
            table += struct.pack(">HHI", tag, kind, count) + value.ljust(4, b"\0")
    tiff = b"MM\0*" + struct.pack(">IH", 8, len(entries)) + table + b"\0\0\0\0" + extra
    return struct.pack(">I", 6) + b"Exif\0\0" + tiff


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output")
    parser.add_argument("--chroma", default="422", choices=("420", "422", "444"))
    parser.add_argument("--depth", type=int, default=10, choices=(8, 10, 12))
    parser.add_argument("--single", action="store_true", help="主图不用网格")
    parser.add_argument("--transfer", type=int, default=13, help="nclx 传递函数：13 sRGB，16 PQ，18 HLG")
    parser.add_argument("--thumbnail", choices=("exact", "padded"),
                        help="附一张 4:2:0 缩略图；padded 照索尼的写法补齐到 64 的倍数而不写裁剪")
    options = parser.parse_args()
    chroma, depth = options.chroma, options.depth

    properties, items, references, associations = [], [], [], []

    def prop(data):
        properties.append(data)
        return len(properties)

    irot = prop(box(b"irot", b"\1"))
    colr = prop(box(b"colr", b"nclx" + struct.pack(">HHHB", 1, options.transfer, 5, 0x80)))
    pixi = prop(full(b"pixi", 0, 0, bytes([3, depth, depth, depth])))
    size = prop(full(b"ispe", 0, 0, struct.pack(">II", WIDTH, HEIGHT)))

    def coded(identifier, x0, y0, width, height, extra, hidden=0, chroma=chroma, pad=1, **source):
        padded = [-(-edge // pad) * pad for edge in (width, height)]
        hvcc, data = config(encode(x0, y0, *padded, chroma, depth, **source), chroma, depth)
        config_index = next((i + 1 for i, p in enumerate(properties) if p == hvcc), None) or prop(hvcc)
        ispe = full(b"ispe", 0, 0, struct.pack(">II", width, height))
        size_index = next((i + 1 for i, p in enumerate(properties) if p == ispe), None) or prop(ispe)
        items.append((identifier, b"hvc1", hidden, data))
        associations.append((identifier, [config_index | 0x80, size_index] + extra))

    primary = 20
    if options.single:
        coded(primary, 0, 0, WIDTH, HEIGHT, [colr, pixi, irot | 0x80])
    else:
        for index in range(COLUMNS * ROWS):
            coded(index + 1, index % COLUMNS * TILE, index // COLUMNS * TILE, TILE, TILE, [colr, pixi], hidden=1)
        grid = struct.pack(">BBBBHH", 0, 0, ROWS - 1, COLUMNS - 1, WIDTH, HEIGHT)
        items.append((primary, b"grid", 0, grid))
        associations.append((primary, [size, colr, pixi, irot | 0x80]))
        references.append((b"dimg", primary, list(range(1, COLUMNS * ROWS + 1))))
    if options.thumbnail:
        cell, pad = (12, 64) if options.thumbnail == "padded" else (16, 1)
        coded(21, 0, 0, 4 * cell, 3 * cell, [colr, irot | 0x80], chroma="420", pad=pad, patches=THUMBNAIL_PATCHES, cell=cell)
        references.append((b"thmb", 21, [primary]))
    items.append((22, b"Exif", 1, exif()))
    references.append((b"cdsc", 22, [primary]))

    infe = b"".join(full(b"infe", 2, hidden, struct.pack(">HH4s", identifier, 0, kind) + b"\0")
                    for identifier, kind, hidden, _ in items)
    iprp = box(b"iprp", box(b"ipco", b"".join(properties)) + full(b"ipma", 0, 0, struct.pack(">I", len(associations)) + b"".join(
        struct.pack(">HB", identifier, len(list_)) + bytes(list_) for identifier, list_ in sorted(associations))))
    iref = full(b"iref", 0, 0, b"".join(
        box(kind, struct.pack(">HH", source, len(targets)) + b"".join(struct.pack(">H", t) for t in targets))
        for kind, source, targets in references))
    # 品牌（heic/heix）与像素格式/位深都会影响安卓系统解码器：heix 在读文件头时被拒，heic 配 4:2:2/10 位在取像素时失败。
    ftyp = box(b"ftyp", (b"heix" if depth > 8 or chroma != "420" else b"heic") + b"\0\0\0\0mif1heixmiaf")

    def meta(start):
        locations, at = b"", start
        for identifier, _, _, data in items:
            locations += struct.pack(">HHHII", identifier, 0, 1, at, len(data))
            at += len(data)
        return full(b"meta", 0, 0, full(b"hdlr", 0, 0, b"\0\0\0\0pict" + b"\0" * 13) + full(b"pitm", 0, 0, struct.pack(">H", primary)) +
                    full(b"iinf", 0, 0, struct.pack(">H", len(items)) + infe) + iref + iprp +
                    full(b"iloc", 0, 0, struct.pack(">HH", 0x4400, len(items)) + locations))

    start = len(ftyp) + len(meta(0)) + 8
    with open(options.output, "wb") as handle:
        handle.write(ftyp + meta(start) + box(b"mdat", b"".join(data for *_, data in items)))


if __name__ == "__main__":
    sys.exit(main())
