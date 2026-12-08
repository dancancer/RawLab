"""读取经典 X3F 2.x 文件头中保存的显影参数，不改写源文件。"""

from dataclasses import asdict, dataclass
import math
from pathlib import Path
import struct


@dataclass(frozen=True)
class SavedSettings:
    width: int
    height: int
    rotation: int
    white_balance: str
    exposure: float = 0.0
    contrast: float = 0.0
    shadow: float = 0.0
    highlight: float = 0.0
    saturation: float = 0.0
    sharpness: float = 0.0
    fill_light: float = 0.0
    color_adjustment: tuple[float, float, float] = (1.0, 1.0, 1.0)
    unknown_adjustments: tuple[tuple[int, float], ...] = ()

    def to_dict(self):
        return asdict(self)


def parse_saved_settings(data: bytes) -> SavedSettings:
    if len(data) < 232 or data[:4] != b"FOVb":
        raise ValueError("Truncated or invalid X3F header")
    version = struct.unpack_from("<I", data, 4)[0]
    if version not in (0x00020001, 0x00020002):
        raise ValueError("Only the classic X3F 2.1/2.2 extended header is supported")
    width, height, rotation = struct.unpack_from("<III", data, 28)
    if not width or not height or width * height > 128_000_000:
        raise ValueError("Invalid image dimensions")
    if rotation not in (0, 90, 180, 270):
        raise ValueError("Invalid image rotation")
    try:
        wb = data[40:72].split(b"\0", 1)[0].decode("ascii")
    except UnicodeDecodeError as error:
        raise ValueError("Invalid white-balance name") from error
    if not wb:
        raise ValueError("Missing saved white balance")

    names = {1: "exposure", 2: "contrast", 3: "shadow", 4: "highlight",
             5: "saturation", 6: "sharpness", 10: "fill_light"}
    values = {}
    color = [0.0, 0.0, 0.0]
    unknown = []
    for index, kind in enumerate(data[72:104]):
        if kind == 0:
            continue
        value = struct.unpack_from("<f", data, 104 + 4 * index)[0]
        if not math.isfinite(value):
            raise ValueError("Nonfinite saved adjustment")
        if kind in names:
            values[names[kind]] = value
        elif kind in (7, 8, 9):
            color[kind - 7] = value
        elif value != 0:
            unknown.append((kind, value))

    # 未经 SPP 调整的文件使用全零槽位；其渲染含义是无颜色调整。
    if color == [0.0, 0.0, 0.0]:
        color = [1.0, 1.0, 1.0]
    elif any(value <= 0 for value in color):
        raise ValueError("Invalid saved color adjustment")
    return SavedSettings(width, height, rotation, wb,
                         color_adjustment=tuple(color), unknown_adjustments=tuple(unknown), **values)


def read_saved_settings(path: str | Path) -> SavedSettings:
    with Path(path).open("rb") as source:
        return parse_saved_settings(source.read(232))


def _parse_secp_iso(section: bytes) -> float | None:
    if len(section) < 24 or section[:4] != b"SECp":
        return None
    _, count, fmt, _, _ = struct.unpack_from("<IIIII", section, 4)
    table_end = 24 + count * 8
    if fmt != 0 or table_end > len(section):
        return None
    strings = section[table_end:]

    def read_utf16z(char_offset: int) -> str | None:
        pos = char_offset * 2
        if pos < 0 or pos >= len(strings):
            return None
        raw = bytearray()
        while pos + 2 <= len(strings):
            unit = strings[pos:pos + 2]
            if unit == b"\x00\x00":
                return raw.decode("utf-16-le", errors="replace")
            raw.extend(unit)
            pos += 2
        return None

    for index in range(count):
        name_off, val_off = struct.unpack_from("<II", section, 24 + index * 8)
        if read_utf16z(name_off) == "ISO":
            text = read_utf16z(val_off)
            if text is None:
                return None
            try:
                parsed = float(text.strip())
            except ValueError:
                return None
            return parsed if math.isfinite(parsed) and parsed > 0.0 else None
    return None


def read_capture_iso(path: str | Path) -> float | None:
    with Path(path).open("rb") as source:
        header = source.read(40)
        if len(header) < 8 or header[:4] != b"FOVb":
            return None
        source.seek(0, 2)
        file_size = source.tell()
        if file_size < 44:
            return None
        source.seek(file_size - 4)
        dir_offset = struct.unpack("<I", source.read(4))[0]
        if dir_offset < 24 or dir_offset + 12 > file_size - 4:
            return None
        source.seek(dir_offset)
        dir_header = source.read(12)
        if len(dir_header) < 12 or dir_header[:4] != b"SECd":
            return None
        _, count = struct.unpack_from("<II", dir_header, 4)
        if count > (file_size - 4 - (dir_offset + 12)) // 12:
            return None
        entries = source.read(count * 12)
        for index in range(count):
            sec_offset, sec_size, tag = struct.unpack_from("<II4s", entries, index * 12)
            if tag != b"PROP":
                continue
            if sec_size < 24 or sec_offset < 24 or sec_offset + sec_size > dir_offset:
                continue
            source.seek(sec_offset)
            iso = _parse_secp_iso(source.read(sec_size))
            if iso is not None:
                return iso
    return None
