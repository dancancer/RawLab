"""Contract test: RFB1 binary TLV tag tables and wire constants must match across C++/C#/Kotlin/Swift.

`lutools/src/core/params_binary_tlv.h` is the single source of truth for the RFB1 binary
parameter wire protocol. Client implementations hand-maintain parallel tag tables and wire
constants:
  - C#     (`RawLabWindows/Core/ParamsBinaryTlv.cs`)
  - Kotlin (`RawLabAndroid/app/src/main/java/com/rawlab/android/engine/ParamsBinaryTlv.kt`)
  - Swift  (`Shared/RawLabNativeTypes/RFB1ParamEncoder.swift`, shared by macOS and iOS)

This contract fails if any client introduces:
  - a conflicting tag ID or tag meaning vs `params_binary_tlv.h`
  - an unknown tag ID not defined in `params_binary_tlv.h`
  - a duplicate tag ID or duplicate tag name within any language table
  - an unexpected missing tag, OR a stale omission allowlist entry that a client already added
  - a mismatched wire enum (`FrameOp`, `FrameMode`, `ValueType`) or wire constant (magic,
    wire version, header sizes, payload limits, mode bit, null flag)
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
CPP_HEADER = ROOT / "lutools/src/domain/recipe/params_binary_tlv.h"
CS_FILE = ROOT / "RawLabWindows/Core/ParamsBinaryTlv.cs"
KT_FILE = ROOT / "RawLabAndroid/app/src/main/java/com/rawlab/android/engine/ParamsBinaryTlv.kt"
SWIFT_FILE = ROOT / "Shared/RawLabNativeTypes/RFB1ParamEncoder.swift"

HSL_CHANNELS = ("Red", "Orange", "Yellow", "Green", "Aqua", "Blue", "Purple", "Magenta")
HSL_AXES = ("HslHue", "HslSat", "HslLum")

# Kotlin indexes per-channel HSL tags via `HSL_{HUE,SAT,LUM}_RED + (idx % 8)` in
# `ParamsBinaryTlv.encodeIncrementalPatch`, and Android has no hardware GPU AI denoise
# (`supports_ai_denoise = false`), so `AI_DENOISE_MODE` is intentionally omitted.
KOTLIN_ALLOWED_OMISSIONS: frozenset[str] = frozenset(
    {
        *(f"{axis}{channel}" for axis in HSL_AXES for channel in HSL_CHANNELS[1:]),
        "AiDenoiseMode",
    }
)

# Swift encodes HSL exclusively via the `hslAll` (`0x0328`) blob tag.
SWIFT_ALLOWED_OMISSIONS: frozenset[str] = frozenset(
    f"{axis}{channel}" for axis in HSL_AXES for channel in HSL_CHANNELS
)

CSHARP_ALLOWED_OMISSIONS: frozenset[str] = frozenset()

_COMMENT_OR_LITERAL_RE = re.compile(
    r'"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\u[0-9A-Fa-f]{4}|\\x[0-9A-Fa-f]+|\\.|[^'\\\n])'"
    r"|/\*[\s\S]*?\*/"
    r"|//[^\n]*"
)
_INT_LITERAL_RE = re.compile(r"^(?:0[xX][0-9A-Fa-f_']+|\d[\d_']*)(?:[uU](?:[lL]{1,2})?|[lL]{1,2})?$")
_ENUM_ASSIGN_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+)$")
_KT_ENUM_ENTRY_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*([^)]+?)\s*\)$")
_KT_VAL_LINE_RE = re.compile(
    r"^\s*(?:(?:public|internal|private)\s+)?(?:const\s+)?val\s+"
    r"([A-Za-z_][A-Za-z0-9_]*)(?:\s*:\s*[A-Za-z0-9_]+)?\s*=\s*(.+?)\s*;?\s*$"
)


@dataclass(frozen=True)
class TagEntry:
    name: str
    value: int


def normalize_name(name: str) -> str:
    """Normalize PascalCase / camelCase / UPPER_SNAKE_CASE identifiers for cross-language matching."""
    return re.sub(r"[^a-z0-9]", "", name.lower())


def strip_comments(text: str) -> str:
    """Strip C/C#/Kotlin/Swift line and block comments while preserving string/char literals."""

    def _replace(match: re.Match[str]) -> str:
        token = match.group(0)
        if token.startswith("/*"):
            return "\n" * token.count("\n")
        if token.startswith("//"):
            return ""
        return token

    return _COMMENT_OR_LITERAL_RE.sub(_replace, text)


def extract_brace_block(text: str, header_pattern: str) -> str:
    """Extract the contents inside the matched `{ ... }` block, respecting nested braces and literals."""
    matches = list(re.finditer(header_pattern, text))
    if len(matches) != 1:
        raise ValueError(f"Expected exactly 1 match for {header_pattern!r}, found {len(matches)}")
    open_brace = text.find("{", matches[0].start(), matches[0].end())
    if open_brace == -1:
        raise ValueError(f"Opening brace not found for {header_pattern!r}")

    depth = 0
    i = open_brace
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == '"':
            i += 1
            while i < n and text[i] != '"':
                if text[i] == "\\":
                    i += 1
                i += 1
        elif ch == "'":
            m = _COMMENT_OR_LITERAL_RE.match(text, i)
            if m and m.group(0).startswith("'"):
                i = m.end() - 1
        elif ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[open_brace + 1 : i]
        i += 1
    raise ValueError(f"Unclosed brace block for {header_pattern!r}")


def parse_int_expr(expr: str) -> int:
    """Parse an integer literal or simple integer product (e.g. `0x0004u`, `1024u * 1024u`)."""
    cleaned = expr.strip()
    if not cleaned:
        raise ValueError("Empty integer expression")
    result = 1
    for part in cleaned.split("*"):
        token = part.strip()
        if not _INT_LITERAL_RE.match(token):
            raise ValueError(f"Unsupported integer expression: {expr!r}")
        token = re.sub(r"(?:[uU](?:[lL]{1,2})?|[lL]{1,2})$", "", token)
        token = token.replace("_", "").replace("'", "")
        result *= int(token, 0)
    return result


def parse_c_style_enum(text: str, header_pattern: str) -> list[TagEntry]:
    """Parse a C++ `enum class` or C# `enum` whose members all have explicit integer initializers."""
    body = extract_brace_block(strip_comments(text), header_pattern)
    entries: list[TagEntry] = []
    for raw_item in body.split(","):
        item = raw_item.strip()
        if not item:
            continue
        match = _ENUM_ASSIGN_RE.match(item)
        if not match:
            raise ValueError(f"Enum item missing explicit integer initializer: {item!r}")
        entries.append(TagEntry(match.group(1), parse_int_expr(match.group(2))))
    if not entries:
        raise ValueError(f"No enum entries parsed for {header_pattern!r}")
    return entries


def parse_cpp_tags(text: str) -> list[TagEntry]:
    return parse_c_style_enum(text, r"\benum\s+class\s+Tag\s*:\s*uint16_t\s*\{")


def parse_csharp_tags(text: str) -> list[TagEntry]:
    return parse_c_style_enum(text, r"\b(?:internal|public|private)?\s*enum\s+Tag\s*:\s*ushort\s*\{")


def parse_kotlin_tags(text: str) -> list[TagEntry]:
    cleaned = strip_comments(text)
    body = extract_brace_block(cleaned, r"\bobject\s+TlvTag\s*\{")
    const_val_count = len(re.findall(r"\bconst\s+val\b", body))
    entries: list[TagEntry] = []
    depth = 0
    for line in body.splitlines():
        if depth == 0 and re.match(r"^\s*(?:(?:public|internal|private)\s+)?(?:const\s+)?val\b", line):
            match = _KT_VAL_LINE_RE.match(line)
            if not match:
                raise ValueError(f"Unparseable Kotlin TlvTag declaration: {line.strip()!r}")
            entries.append(TagEntry(match.group(1), parse_int_expr(match.group(2))))
        depth += line.count("{") - line.count("}")
    if len(entries) != const_val_count:
        raise ValueError(
            f"Parsed {len(entries)} Kotlin TlvTag entries, but found {const_val_count} `const val` declarations"
        )
    if not entries:
        raise ValueError("No Kotlin TlvTag entries parsed")
    return entries


def parse_swift_enum(text: str, enum_name: str) -> list[TagEntry]:
    cleaned = strip_comments(text)
    body = extract_brace_block(cleaned, rf"\benum\s+{re.escape(enum_name)}\s*:\s*[^{{]+\{{")
    case_keyword_count = len(re.findall(r"\bcase\b", body))
    case_stmt_count = 0
    entries: list[TagEntry] = []
    for raw_stmt in re.split(r"[\n;]", body):
        stmt = raw_stmt.strip()
        if not stmt:
            continue
        if not re.match(r"^case\b", stmt):
            raise ValueError(f"Unexpected statement in Swift enum {enum_name}: {stmt!r}")
        case_stmt_count += 1
        rest = re.sub(r"^case\s+", "", stmt)
        for raw_item in rest.split(","):
            item = raw_item.strip()
            if not item:
                continue
            match = _ENUM_ASSIGN_RE.match(item)
            if not match:
                raise ValueError(f"Swift enum {enum_name} case missing explicit rawValue: {item!r}")
            entries.append(TagEntry(match.group(1), parse_int_expr(match.group(2))))
    if case_stmt_count != case_keyword_count:
        raise ValueError(
            f"Parsed {case_stmt_count} `case` statements in Swift {enum_name}, found {case_keyword_count} `case` keywords"
        )
    if not entries:
        raise ValueError(f"No entries parsed for Swift enum {enum_name}")
    return entries


def parse_swift_tags(text: str) -> list[TagEntry]:
    return parse_swift_enum(text, "RFB1Tag")


def parse_kotlin_enum_class(text: str, enum_name: str) -> list[TagEntry]:
    cleaned = strip_comments(text)
    body = extract_brace_block(cleaned, rf"\benum\s+class\s+{re.escape(enum_name)}\b[^{{]*\{{")
    entries_section = body.split(";", 1)[0]
    entries: list[TagEntry] = []
    for raw_item in entries_section.split(","):
        item = raw_item.strip()
        if not item:
            continue
        match = _KT_ENUM_ENTRY_RE.match(item)
        if not match:
            raise ValueError(f"Kotlin enum {enum_name} entry missing integer code: {item!r}")
        entries.append(TagEntry(match.group(1), parse_int_expr(match.group(2))))
    if not entries:
        raise ValueError(f"No entries parsed for Kotlin enum {enum_name}")
    return entries


def parse_cpp_wire_enums(text: str) -> dict[str, list[TagEntry]]:
    return {
        "FrameOp": parse_c_style_enum(text, r"\benum\s+class\s+FrameOp\s*:\s*uint16_t\s*\{"),
        "FrameMode": parse_c_style_enum(text, r"\benum\s+class\s+FrameMode\s*:\s*uint16_t\s*\{"),
        "ValueType": parse_c_style_enum(text, r"\benum\s+class\s+ValueType\s*:\s*uint8_t\s*\{"),
    }


def parse_csharp_wire_enums(text: str) -> dict[str, list[TagEntry]]:
    return {
        "FrameOp": parse_c_style_enum(text, r"\b(?:internal|public|private)?\s*enum\s+FrameOp\s*:\s*ushort\s*\{"),
        "FrameMode": parse_c_style_enum(text, r"\b(?:internal|public|private)?\s*enum\s+FrameMode\s*:\s*ushort\s*\{"),
        "ValueType": parse_c_style_enum(text, r"\b(?:internal|public|private)?\s*enum\s+ValueType\s*:\s*byte\s*\{"),
    }


def parse_kotlin_wire_enums(text: str) -> dict[str, list[TagEntry]]:
    return {
        "FrameOp": parse_kotlin_enum_class(text, "TlvOp"),
        "FrameMode": parse_kotlin_enum_class(text, "TlvMode"),
        "ValueType": parse_kotlin_enum_class(text, "TlvValueType"),
    }


def parse_swift_wire_enums(text: str) -> dict[str, list[TagEntry]]:
    return {
        "FrameOp": parse_swift_enum(text, "RFB1Op"),
        "FrameMode": parse_swift_enum(text, "RFB1Mode"),
        "ValueType": parse_swift_enum(text, "RFB1ValueType"),
    }


def _extract_single_int(text: str, pattern: str, label: str) -> int:
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise ValueError(f"Expected 1 match for {label}, found {len(matches)}")
    return parse_int_expr(matches[0].group(1))


def parse_cpp_wire_constants(text: str) -> dict[str, int | bytes]:
    cleaned = strip_comments(text)
    magic_m = re.search(
        r"\bkFrameMagic\s*\[\s*4\s*\]\s*=\s*\{\s*'([^'])'\s*,\s*'([^'])'\s*,\s*'([^'])'\s*,\s*'([^'])'\s*\}",
        cleaned,
    )
    if not magic_m:
        raise ValueError("Could not parse C++ kFrameMagic")
    magic = "".join(magic_m.groups()).encode("ascii")
    mode_op_mask = _extract_single_int(cleaned, r"\bkModeOpMask\s*=\s*([^;]+);", "kModeOpMask")
    mode_kind_bit = _extract_single_int(cleaned, r"\bkModeKindBit\s*=\s*([^;]+);", "kModeKindBit")
    mode_allowed_mask = _extract_single_int(cleaned, r"\bkModeAllowedMask\s*=\s*([^;]+);", "kModeAllowedMask")
    if mode_allowed_mask != (mode_op_mask | mode_kind_bit):
        raise ValueError(
            f"C++ kModeAllowedMask (0x{mode_allowed_mask:04X}) != kModeOpMask | kModeKindBit "
            f"(0x{mode_op_mask | mode_kind_bit:04X})"
        )
    return {
        "frame_magic": magic,
        "wire_version": _extract_single_int(cleaned, r"\bkWireVersion\s*=\s*([^;]+);", "kWireVersion"),
        "frame_header_bytes": _extract_single_int(cleaned, r"\bkFrameHeaderBytes\s*=\s*([^;]+);", "kFrameHeaderBytes"),
        "record_header_bytes": _extract_single_int(cleaned, r"\bkRecordHeaderBytes\s*=\s*([^;]+);", "kRecordHeaderBytes"),
        "max_frame_bytes": _extract_single_int(cleaned, r"\bkMaxFrameBytes\s*=\s*([^;]+);", "kMaxFrameBytes"),
        "max_string_bytes": _extract_single_int(cleaned, r"\bkMaxStringBytes\s*=\s*([^;]+);", "kMaxStringBytes"),
        "mode_kind_bit": mode_kind_bit,
        "flag_is_null": _extract_single_int(cleaned, r"\bkFlagIsNull\s*=\s*([^;]+);", "kFlagIsNull"),
    }


def parse_csharp_wire_constants(text: str) -> dict[str, int | bytes]:
    cleaned = strip_comments(text)
    magic_bytes: dict[int, str] = {}
    for match in re.finditer(r"\bframe\s*\[\s*([0-3])\s*\]\s*=\s*\(byte\)\s*'([^'])'\s*;", cleaned):
        idx = int(match.group(1))
        if idx in magic_bytes:
            raise ValueError(f"Duplicate C# magic byte assignment for frame[{idx}]")
        magic_bytes[idx] = match.group(2)
    if sorted(magic_bytes) != [0, 1, 2, 3]:
        raise ValueError(f"Could not parse all 4 C# magic bytes (found indices {sorted(magic_bytes)})")
    magic = "".join(magic_bytes[i] for i in range(4)).encode("ascii")
    return {
        "frame_magic": magic,
        "wire_version": _extract_single_int(cleaned, r"\bconst\s+ushort\s+WireVersion\s*=\s*([^;]+);", "WireVersion"),
        "frame_header_bytes": _extract_single_int(
            cleaned, r"\bconst\s+int\s+FrameHeaderBytes\s*=\s*([^;]+);", "FrameHeaderBytes"
        ),
        "record_header_bytes": _extract_single_int(
            cleaned, r"\bconst\s+int\s+RecordHeaderBytes\s*=\s*([^;]+);", "RecordHeaderBytes"
        ),
        "max_frame_bytes": _extract_single_int(
            cleaned, r"\bconst\s+int\s+MaxFrameBytes\s*=\s*([^;]+);", "MaxFrameBytes"
        ),
        "max_string_bytes": _extract_single_int(
            cleaned, r"\bconst\s+int\s+MaxStringBytes\s*=\s*([^;]+);", "MaxStringBytes"
        ),
        "mode_kind_bit": _extract_single_int(
            cleaned, r"\bconst\s+ushort\s+ModeKindHdrBit\s*=\s*([^;]+);", "ModeKindHdrBit"
        ),
        "flag_is_null": _extract_single_int(cleaned, r"\bconst\s+byte\s+FlagIsNull\s*=\s*([^;]+);", "FlagIsNull"),
    }


def parse_kotlin_wire_constants(text: str) -> dict[str, int | bytes]:
    cleaned = strip_comments(text)
    body = extract_brace_block(cleaned, r"\bobject\s+ParamsBinaryTlv\s*\{")
    magic_m = re.search(r"\bval\s+MAGIC\s*=\s*byteArrayOf\s*\(((?:[^()]|\([^()]*\))*)\)", body)
    if not magic_m:
        raise ValueError("Could not parse Kotlin ParamsBinaryTlv.MAGIC")
    chars = re.findall(r"'([^'])'\.code\.toByte\(\)", magic_m.group(1))
    if len(chars) != 4:
        raise ValueError(f"Expected 4 magic bytes in Kotlin MAGIC, found {chars!r}")
    magic = "".join(chars).encode("ascii")
    return {
        "frame_magic": magic,
        "wire_version": _extract_single_int(body, r"\bconst\s+val\s+WIRE_VERSION\s*=\s*([^\n;]+)", "WIRE_VERSION"),
        "frame_header_bytes": _extract_single_int(
            body, r"\bconst\s+val\s+FRAME_HEADER_BYTES\s*=\s*([^\n;]+)", "FRAME_HEADER_BYTES"
        ),
        "record_header_bytes": _extract_single_int(
            body, r"\bconst\s+val\s+RECORD_HEADER_BYTES\s*=\s*([^\n;]+)", "RECORD_HEADER_BYTES"
        ),
        "max_frame_bytes": _extract_single_int(
            body, r"\bconst\s+val\s+MAX_FRAME_BYTES\s*=\s*([^\n;]+)", "MAX_FRAME_BYTES"
        ),
        "max_string_bytes": _extract_single_int(
            body, r"\bconst\s+val\s+MAX_STRING_BYTES\s*=\s*([^\n;]+)", "MAX_STRING_BYTES"
        ),
        "mode_kind_bit": _extract_single_int(body, r"\bconst\s+val\s+MODE_KIND_HDR\s*=\s*([^\n;]+)", "MODE_KIND_HDR"),
        "flag_is_null": _extract_single_int(body, r"\bconst\s+val\s+FLAG_IS_NULL\s*=\s*([^\n;]+)", "FLAG_IS_NULL"),
    }


def parse_swift_wire_constants(text: str) -> dict[str, int | bytes]:
    cleaned = strip_comments(text)
    writer_body = extract_brace_block(cleaned, r"\bstruct\s+FrameWriter\s*\{")
    add_null_body = extract_brace_block(writer_body, r"\bfunc\s+addNull\s*\([^)]*\)\s*\{")
    build_body = extract_brace_block(writer_body, r"\bfunc\s+build\s*\(\s*\)\s*->\s*Data\s*\{")

    magic_m = re.search(r"out\.append\(contentsOf:\s*\[\s*([^\]]+)\s*\]\)", build_body)
    if not magic_m:
        raise ValueError("Could not parse Swift FrameWriter.build() magic bytes")
    magic_ints = [parse_int_expr(part) for part in magic_m.group(1).split(",")]
    if len(magic_ints) != 4 or any(not (0 <= b <= 0xFF) for b in magic_ints):
        raise ValueError(f"Invalid Swift magic bytes: {magic_ints!r}")

    after_magic = build_body[magic_m.end() :]
    ver_m = re.search(r"appendU16\(&out,\s*([^)]+)\)", after_magic)
    if not ver_m:
        raise ValueError("Could not parse Swift FrameWriter.build() wire version")

    return {
        "frame_magic": bytes(magic_ints),
        "wire_version": parse_int_expr(ver_m.group(1)),
        "mode_kind_bit": _extract_single_int(
            build_body, r"mode\s*==\s*\.hdr\s*\?\s*([^:]+?)\s*:\s*0", "Swift HDR mode bit"
        ),
        "flag_is_null": _extract_single_int(add_null_body, r"\bflags:\s*([^,\s)]+)", "Swift IS_NULL flag"),
    }


def _check_table_internal(
    entries: list[TagEntry],
    table_label: str,
    *,
    min_value: int,
    max_value: int,
) -> list[str]:
    violations: list[str] = []
    seen_ids: dict[int, str] = {}
    seen_norms: dict[str, TagEntry] = {}
    for entry in entries:
        if not (min_value <= entry.value <= max_value):
            violations.append(
                f"{table_label}: `{entry.name}` value 0x{entry.value:04X} outside valid range "
                f"0x{min_value:04X}..0x{max_value:04X}"
            )
        if entry.value in seen_ids:
            violations.append(
                f"{table_label}: duplicate ID 0x{entry.value:04X} shared by "
                f"`{seen_ids[entry.value]}` and `{entry.name}`"
            )
        else:
            seen_ids[entry.value] = entry.name

        norm = normalize_name(entry.name)
        if norm in seen_norms:
            prev = seen_norms[norm]
            violations.append(
                f"{table_label}: duplicate name `{entry.name}` (0x{entry.value:04X}) collides with "
                f"`{prev.name}` (0x{prev.value:04X})"
            )
        else:
            seen_norms[norm] = entry
    return violations


def validate_table_against_canonical(
    canonical: list[TagEntry],
    client: list[TagEntry],
    client_label: str,
    allowed_omissions: frozenset[str] = frozenset(),
    *,
    min_value: int = 0x0001,
    max_value: int = 0xFFFF,
) -> list[str]:
    """Compare a client tag/enum table against the canonical C++ table."""
    violations: list[str] = []
    violations.extend(_check_table_internal(canonical, "C++ canonical", min_value=min_value, max_value=max_value))
    violations.extend(_check_table_internal(client, client_label, min_value=min_value, max_value=max_value))

    canonical_by_id: dict[int, TagEntry] = {}
    canonical_by_norm: dict[str, TagEntry] = {}
    canonical_names: set[str] = set()
    for entry in canonical:
        canonical_by_id.setdefault(entry.value, entry)
        canonical_by_norm.setdefault(normalize_name(entry.name), entry)
        canonical_names.add(entry.name)

    for omitted_name in sorted(allowed_omissions):
        if omitted_name not in canonical_names:
            violations.append(
                f"{client_label}: allowlisted omission `{omitted_name}` does not exist in params_binary_tlv.h"
            )

    client_ids = {entry.value for entry in client}
    client_norms = {normalize_name(entry.name) for entry in client}

    for entry in client:
        norm = normalize_name(entry.name)
        c_by_id = canonical_by_id.get(entry.value)
        c_by_norm = canonical_by_norm.get(norm)
        if c_by_id is None:
            if c_by_norm is not None:
                violations.append(
                    f"{client_label}: conflicting ID for `{entry.name}` — got 0x{entry.value:04X}, "
                    f"expected 0x{c_by_norm.value:04X} (C++ `{c_by_norm.name}`)"
                )
            else:
                violations.append(
                    f"{client_label}: unknown tag `{entry.name}` = 0x{entry.value:04X} "
                    f"not present in params_binary_tlv.h"
                )
        elif normalize_name(c_by_id.name) != norm:
            extra = (
                f" (C++ defines `{c_by_norm.name}` as 0x{c_by_norm.value:04X})"
                if c_by_norm is not None
                else ""
            )
            violations.append(
                f"{client_label}: conflicting tag meaning for ID 0x{entry.value:04X} — "
                f"client has `{entry.name}`, C++ has `{c_by_id.name}`{extra}"
            )

    for c_entry in canonical:
        c_norm = normalize_name(c_entry.name)
        present = c_entry.value in client_ids or c_norm in client_norms
        if c_entry.name in allowed_omissions:
            if present:
                violations.append(
                    f"{client_label}: allowlisted omitted tag `{c_entry.name}` (0x{c_entry.value:04X}) "
                    f"is now defined — remove it from the omission allowlist"
                )
        elif not present:
            violations.append(
                f"{client_label}: missing tag `{c_entry.name}` (0x{c_entry.value:04X}) from params_binary_tlv.h"
            )

    return violations


def validate_hsl_contiguity(canonical: list[TagEntry]) -> list[str]:
    """Verify per-channel HSL tags remain contiguous (`Red + 0..7`) as relied on by Kotlin."""
    by_name = {entry.name: entry.value for entry in canonical}
    violations: list[str] = []
    for axis in HSL_AXES:
        base_name = f"{axis}{HSL_CHANNELS[0]}"
        if base_name not in by_name:
            violations.append(f"C++ canonical: missing HSL base tag `{base_name}`")
            continue
        base_id = by_name[base_name]
        for offset, channel in enumerate(HSL_CHANNELS):
            tag_name = f"{axis}{channel}"
            expected_id = base_id + offset
            actual_id = by_name.get(tag_name)
            if actual_id != expected_id:
                actual_str = f"0x{actual_id:04X}" if actual_id is not None else "missing"
                violations.append(
                    f"C++ canonical: HSL tag `{tag_name}` must equal `{base_name} + {offset}` "
                    f"(expected 0x{expected_id:04X}, got {actual_str})"
                )
    return violations


def validate_wire_constants(
    canonical: dict[str, int | bytes],
    client: dict[str, int | bytes],
    client_label: str,
) -> list[str]:
    """Verify every wire constant declared by a client matches `params_binary_tlv.h`."""
    violations: list[str] = []
    for key, actual in sorted(client.items()):
        if key not in canonical:
            violations.append(f"{client_label}: unknown wire constant `{key}` = {actual!r}")
            continue
        expected = canonical[key]
        if actual != expected:
            violations.append(
                f"{client_label}: wire constant `{key}` mismatch — got {actual!r}, expected {expected!r}"
            )
    return violations


class TlvTagTableContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.cpp_text = CPP_HEADER.read_text(encoding="utf-8")
        cls.cs_text = CS_FILE.read_text(encoding="utf-8")
        cls.kt_text = KT_FILE.read_text(encoding="utf-8")
        cls.swift_text = SWIFT_FILE.read_text(encoding="utf-8")
        cls.cpp_tags = parse_cpp_tags(cls.cpp_text)

    def test_cpp_canonical_tag_table_integrity(self) -> None:
        self.assertGreaterEqual(len(self.cpp_tags), 172)
        violations = _check_table_internal(self.cpp_tags, "C++ canonical", min_value=0x0001, max_value=0xFFFF)
        violations.extend(validate_hsl_contiguity(self.cpp_tags))
        self.assertEqual(violations, [], "\n".join(violations))

    def test_csharp_tag_table_matches_cpp(self) -> None:
        cs_tags = parse_csharp_tags(self.cs_text)
        violations = validate_table_against_canonical(
            self.cpp_tags, cs_tags, "C# (ParamsBinaryTlv.cs)", CSHARP_ALLOWED_OMISSIONS
        )
        self.assertEqual(violations, [], "\n".join(violations))

    def test_kotlin_tag_table_matches_cpp(self) -> None:
        kt_tags = parse_kotlin_tags(self.kt_text)
        violations = validate_table_against_canonical(
            self.cpp_tags, kt_tags, "Kotlin (ParamsBinaryTlv.kt)", KOTLIN_ALLOWED_OMISSIONS
        )
        self.assertEqual(violations, [], "\n".join(violations))

    def test_swift_tag_table_matches_cpp(self) -> None:
        swift_tags = parse_swift_tags(self.swift_text)
        violations = validate_table_against_canonical(
            self.cpp_tags, swift_tags, "Swift (RFB1ParamEncoder.swift)", SWIFT_ALLOWED_OMISSIONS
        )
        self.assertEqual(violations, [], "\n".join(violations))

    def test_wire_enums_match_cpp_across_all_clients(self) -> None:
        cpp_enums = parse_cpp_wire_enums(self.cpp_text)
        client_enums = (
            ("C# (ParamsBinaryTlv.cs)", parse_csharp_wire_enums(self.cs_text)),
            ("Kotlin (ParamsBinaryTlv.kt)", parse_kotlin_wire_enums(self.kt_text)),
            ("Swift (RFB1ParamEncoder.swift)", parse_swift_wire_enums(self.swift_text)),
        )
        violations: list[str] = []
        for client_label, enums in client_enums:
            for enum_name, canonical_entries in cpp_enums.items():
                violations.extend(
                    validate_table_against_canonical(
                        canonical_entries,
                        enums[enum_name],
                        f"{client_label} {enum_name}",
                        min_value=0,
                        max_value=0xFF,
                    )
                )
        self.assertEqual(violations, [], "\n".join(violations))

    def test_wire_constants_match_cpp_across_all_clients(self) -> None:
        cpp_consts = parse_cpp_wire_constants(self.cpp_text)
        clients = (
            ("C# (ParamsBinaryTlv.cs)", parse_csharp_wire_constants(self.cs_text)),
            ("Kotlin (ParamsBinaryTlv.kt)", parse_kotlin_wire_constants(self.kt_text)),
            ("Swift (RFB1ParamEncoder.swift)", parse_swift_wire_constants(self.swift_text)),
        )
        violations: list[str] = []
        for client_label, client_consts in clients:
            violations.extend(validate_wire_constants(cpp_consts, client_consts, client_label))
        self.assertEqual(violations, [], "\n".join(violations))

SYNTHETIC_CPP = """\
namespace sony2fuji::tlv {
inline constexpr uint8_t kFrameMagic[4] = {'R', 'F', 'B', '1'};
inline constexpr uint16_t kWireVersion = 1u;
inline constexpr size_t kFrameHeaderBytes = 16u;
inline constexpr size_t kRecordHeaderBytes = 8u;
inline constexpr size_t kMaxFrameBytes = 1024u * 1024u;
inline constexpr size_t kMaxStringBytes = 4096u;
inline constexpr uint16_t kModeOpMask = 0x0003u;
inline constexpr uint16_t kModeKindBit = 0x0004u;
inline constexpr uint16_t kModeAllowedMask = 0x0007u;
inline constexpr uint8_t kFlagIsNull = 0x01u;

enum class FrameOp : uint16_t { FullSnapshot = 0, IncrementalPatch = 1 };
enum class FrameMode : uint16_t { Sdr = 0, Hdr = 1 };
enum class ValueType : uint8_t { Bool = 0, U32 = 1, Blob = 6 };

enum class Tag : uint16_t {
    SchemaVersion = 0x0001,
    ExposureEv = 0x0200,
    ExposureMode = 0x0201,
    HslHueRed = 0x0310,
    HslHueOrange = 0x0311,
    HslHueYellow = 0x0312,
    HslHueGreen = 0x0313,
    HslHueAqua = 0x0314,
    HslHueBlue = 0x0315,
    HslHuePurple = 0x0316,
    HslHueMagenta = 0x0317,
    HslSatRed = 0x0318,
    HslSatOrange = 0x0319,
    HslSatYellow = 0x031A,
    HslSatGreen = 0x031B,
    HslSatAqua = 0x031C,
    HslSatBlue = 0x031D,
    HslSatPurple = 0x031E,
    HslSatMagenta = 0x031F,
    HslLumRed = 0x0320,
    HslLumOrange = 0x0321,
    HslLumYellow = 0x0322,
    HslLumGreen = 0x0323,
    HslLumAqua = 0x0324,
    HslLumBlue = 0x0325,
    HslLumPurple = 0x0326,
    HslLumMagenta = 0x0327,
    AiDenoiseMode = 0x0509,
    LocalMasks = 0x0A00,
    SpotHeal = 0x0A01
};
}
"""

SYNTHETIC_CS = """\
internal static class ParamsBinaryTlv {
    internal const ushort WireVersion = 1;
    internal const int FrameHeaderBytes = 16;
    internal const int RecordHeaderBytes = 8;
    internal const int MaxFrameBytes = 1024 * 1024;
    internal const int MaxStringBytes = 4096;
    internal const byte FlagIsNull = 0x01;
    private const ushort ModeKindHdrBit = 0x0004;
    internal enum FrameOp : ushort { FullSnapshot = 0, IncrementalPatch = 1 }
    internal enum FrameMode : ushort { Sdr = 0, Hdr = 1 }
    internal enum ValueType : byte { Bool = 0, U32 = 1, Blob = 6 }
    internal enum Tag : ushort {
        SchemaVersion = 0x0001,
        ExposureEv = 0x0200,
        ExposureMode = 0x0201,
        HslHueRed = 0x0310,
        HslHueOrange = 0x0311,
        HslHueYellow = 0x0312,
        HslHueGreen = 0x0313,
        HslHueAqua = 0x0314,
        HslHueBlue = 0x0315,
        HslHuePurple = 0x0316,
        HslHueMagenta = 0x0317,
        HslSatRed = 0x0318,
        HslSatOrange = 0x0319,
        HslSatYellow = 0x031A,
        HslSatGreen = 0x031B,
        HslSatAqua = 0x031C,
        HslSatBlue = 0x031D,
        HslSatPurple = 0x031E,
        HslSatMagenta = 0x031F,
        HslLumRed = 0x0320,
        HslLumOrange = 0x0321,
        HslLumYellow = 0x0322,
        HslLumGreen = 0x0323,
        HslLumAqua = 0x0324,
        HslLumBlue = 0x0325,
        HslLumPurple = 0x0326,
        HslLumMagenta = 0x0327,
        AiDenoiseMode = 0x0509,
        LocalMasks = 0x0A00,
        SpotHeal = 0x0A01
    }
    public byte[] Build() {
        frame[0] = (byte)'R';
        frame[1] = (byte)'F';
        frame[2] = (byte)'B';
        frame[3] = (byte)'1';
    }
}
"""

SYNTHETIC_KT = """\
internal enum class TlvOp(val code: Int) { FULL_SNAPSHOT(0), INCREMENTAL_PATCH(1), }
internal enum class TlvMode(val code: Int) { SDR(0), HDR(1), }
internal enum class TlvValueType(val code: Int) { BOOL(0), U32(1), BLOB(6), }
internal object TlvTag {
    const val SCHEMA_VERSION = 0x0001
    const val EXPOSURE_EV = 0x0200
    const val EXPOSURE_MODE = 0x0201
    const val HSL_HUE_RED = 0x0310
    const val HSL_SAT_RED = 0x0318
    const val HSL_LUM_RED = 0x0320
    const val LOCAL_MASKS = 0x0A00
    const val SPOT_HEAL = 0x0A01
    fun helper(tag: Int): Boolean {
        val localTemp = tag == EXPOSURE_EV
        return localTemp
    }
}
internal object ParamsBinaryTlv {
    val MAGIC = byteArrayOf('R'.code.toByte(), 'F'.code.toByte(), 'B'.code.toByte(), '1'.code.toByte())
    const val WIRE_VERSION = 1
    const val FRAME_HEADER_BYTES = 16
    const val RECORD_HEADER_BYTES = 8
    const val MAX_FRAME_BYTES = 1024 * 1024
    const val MAX_STRING_BYTES = 4096
    const val MODE_KIND_HDR = 0x0004
    const val FLAG_IS_NULL = 0x01
}
"""

SYNTHETIC_SWIFT = """\
public enum RFB1Mode: UInt16, Equatable {
    case sdr = 0
    case hdr = 1
}
public enum RFB1Op: UInt16 {
    case fullSnapshot = 0
    case incrementalPatch = 1
}
private enum RFB1ValueType: UInt8 {
    case bool = 0
    case u32 = 1
    case blob = 6
}
private enum RFB1Tag: UInt16 {
    case schemaVersion = 0x0001
    case exposureEv = 0x0200
    case exposureMode = 0x0201
    case aiDenoiseMode = 0x0509
    case localMasks = 0x0A00
    case spotHeal = 0x0A01
}
private struct FrameWriter {
    mutating func addNull(_ tag: RFB1Tag, _ type: RFB1ValueType) {
        addRawRecord(tag: tag, type: type, flags: 0x01, bytes: nil)
    }
    func build() -> Data {
        out.append(contentsOf: [0x52, 0x46, 0x42, 0x31])
        appendU16(&out, 1)
        let modeFlags = op.rawValue | (mode == .hdr ? 0x0004 : 0)
        return out
    }
}
"""


class TlvTagTableNegativeSelfTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.cpp_tags = parse_cpp_tags(SYNTHETIC_CPP)

    def test_synthetic_baseline_passes(self) -> None:
        self.assertEqual(validate_hsl_contiguity(self.cpp_tags), [])
        self.assertEqual(
            validate_table_against_canonical(self.cpp_tags, parse_csharp_tags(SYNTHETIC_CS), "C#", CSHARP_ALLOWED_OMISSIONS),
            [],
        )
        self.assertEqual(
            validate_table_against_canonical(self.cpp_tags, parse_kotlin_tags(SYNTHETIC_KT), "Kotlin", KOTLIN_ALLOWED_OMISSIONS),
            [],
        )
        self.assertEqual(
            validate_table_against_canonical(self.cpp_tags, parse_swift_tags(SYNTHETIC_SWIFT), "Swift", SWIFT_ALLOWED_OMISSIONS),
            [],
        )

    def test_negative_wrong_tag_id_detected(self) -> None:
        mutated_cs = SYNTHETIC_CS.replace("ExposureEv = 0x0200,", "ExposureEv = 0x0299,", 1)
        cs_violations = validate_table_against_canonical(
            self.cpp_tags, parse_csharp_tags(mutated_cs), "C#", CSHARP_ALLOWED_OMISSIONS
        )
        self.assertEqual(len(cs_violations), 1)
        self.assertIn("conflicting ID", cs_violations[0])
        self.assertIn("ExposureEv", cs_violations[0])

        mutated_kt = SYNTHETIC_KT.replace("const val EXPOSURE_EV = 0x0200", "const val EXPOSURE_EV = 0x0299", 1)
        kt_violations = validate_table_against_canonical(
            self.cpp_tags, parse_kotlin_tags(mutated_kt), "Kotlin", KOTLIN_ALLOWED_OMISSIONS
        )
        self.assertEqual(len(kt_violations), 1)
        self.assertIn("conflicting ID", kt_violations[0])

        # Swapping two existing tag IDs must flag both conflicting meanings.
        swapped_swift = SYNTHETIC_SWIFT.replace(
            "case exposureEv = 0x0200\n    case exposureMode = 0x0201",
            "case exposureEv = 0x0201\n    case exposureMode = 0x0200",
            1,
        )
        sw_violations = validate_table_against_canonical(
            self.cpp_tags, parse_swift_tags(swapped_swift), "Swift", SWIFT_ALLOWED_OMISSIONS
        )
        self.assertEqual(len(sw_violations), 2)
        self.assertTrue(all("conflicting tag meaning" in v for v in sw_violations))

    def test_negative_duplicate_tag_id_detected(self) -> None:
        dup_cs = SYNTHETIC_CS.replace("SpotHeal = 0x0A01", "SpotHeal = 0x0A00", 1)
        cs_violations = validate_table_against_canonical(
            self.cpp_tags, parse_csharp_tags(dup_cs), "C#", CSHARP_ALLOWED_OMISSIONS
        )
        self.assertTrue(any("duplicate ID 0x0A00" in v for v in cs_violations), cs_violations)

        dup_cpp = SYNTHETIC_CPP.replace("SpotHeal = 0x0A01", "SpotHeal = 0x0A00", 1)
        cpp_violations = _check_table_internal(parse_cpp_tags(dup_cpp), "C++", min_value=0x0001, max_value=0xFFFF)
        self.assertTrue(any("duplicate ID 0x0A00" in v for v in cpp_violations), cpp_violations)

        dup_kt = SYNTHETIC_KT.replace(
            "const val SPOT_HEAL = 0x0A01",
            "const val SPOT_HEAL = 0x0A01\n    const val SPOT_HEAL_ALIAS = 0x0A01",
            1,
        )
        kt_violations = validate_table_against_canonical(
            self.cpp_tags, parse_kotlin_tags(dup_kt), "Kotlin", KOTLIN_ALLOWED_OMISSIONS
        )
        self.assertTrue(any("duplicate ID 0x0A01" in v for v in kt_violations), kt_violations)

    def test_negative_unknown_client_tag_detected(self) -> None:
        extra_kt = SYNTHETIC_KT.replace(
            "const val SPOT_HEAL = 0x0A01",
            "const val SPOT_HEAL = 0x0A01\n    const val UNKNOWN_EXTRA_TAG = 0x0FFF",
            1,
        )
        kt_violations = validate_table_against_canonical(
            self.cpp_tags, parse_kotlin_tags(extra_kt), "Kotlin", KOTLIN_ALLOWED_OMISSIONS
        )
        self.assertEqual(len(kt_violations), 1)
        self.assertIn("unknown tag", kt_violations[0])
        self.assertIn("0x0FFF", kt_violations[0])

        extra_swift = SYNTHETIC_SWIFT.replace(
            "case spotHeal = 0x0A01",
            "case spotHeal = 0x0A01\n    case unknownExtraTag = 0x0FFF",
            1,
        )
        sw_violations = validate_table_against_canonical(
            self.cpp_tags, parse_swift_tags(extra_swift), "Swift", SWIFT_ALLOWED_OMISSIONS
        )
        self.assertEqual(len(sw_violations), 1)
        self.assertIn("unknown tag", sw_violations[0])

    def test_negative_unexpected_missing_tag_detected(self) -> None:
        missing_swift = SYNTHETIC_SWIFT.replace("    case spotHeal = 0x0A01\n", "", 1)
        sw_violations = validate_table_against_canonical(
            self.cpp_tags, parse_swift_tags(missing_swift), "Swift", SWIFT_ALLOWED_OMISSIONS
        )
        self.assertEqual(len(sw_violations), 1)
        self.assertIn("missing tag `SpotHeal`", sw_violations[0])

        # New C++ tag absent from all clients must also fail.
        cpp_with_new = SYNTHETIC_CPP.replace(
            "SpotHeal = 0x0A01",
            "SpotHeal = 0x0A01,\n    AnalogStrength = 0x0900",
            1,
        )
        new_cpp_tags = parse_cpp_tags(cpp_with_new)
        cs_violations = validate_table_against_canonical(
            new_cpp_tags, parse_csharp_tags(SYNTHETIC_CS), "C#", CSHARP_ALLOWED_OMISSIONS
        )
        self.assertEqual(len(cs_violations), 1)
        self.assertIn("missing tag `AnalogStrength`", cs_violations[0])

    def test_negative_stale_allowlist_entry_detected(self) -> None:
        kt_added = SYNTHETIC_KT.replace(
            "const val LOCAL_MASKS = 0x0A00",
            "const val AI_DENOISE_MODE = 0x0509\n    const val LOCAL_MASKS = 0x0A00",
            1,
        )
        kt_violations = validate_table_against_canonical(
            self.cpp_tags, parse_kotlin_tags(kt_added), "Kotlin", KOTLIN_ALLOWED_OMISSIONS
        )
        self.assertEqual(len(kt_violations), 1)
        self.assertIn("allowlisted omitted tag `AiDenoiseMode`", kt_violations[0])

        stale_allowlist_violations = validate_table_against_canonical(
            self.cpp_tags,
            parse_csharp_tags(SYNTHETIC_CS),
            "C#",
            frozenset({"NonExistentTag"}),
        )
        self.assertEqual(len(stale_allowlist_violations), 1)
        self.assertIn("does not exist in params_binary_tlv.h", stale_allowlist_violations[0])

    def test_negative_non_contiguous_hsl_range_detected(self) -> None:
        broken_cpp = SYNTHETIC_CPP.replace("HslHueOrange = 0x0311,", "HslHueOrange = 0x0350,", 1)
        violations = validate_hsl_contiguity(parse_cpp_tags(broken_cpp))
        self.assertEqual(len(violations), 1)
        self.assertIn("HslHueOrange", violations[0])

    def test_negative_wire_constant_and_enum_drift_detected(self) -> None:
        cpp_consts = parse_cpp_wire_constants(SYNTHETIC_CPP)

        bad_swift_magic = SYNTHETIC_SWIFT.replace("[0x52, 0x46, 0x42, 0x31]", "[0x52, 0x46, 0x42, 0x32]", 1)
        sw_const_violations = validate_wire_constants(cpp_consts, parse_swift_wire_constants(bad_swift_magic), "Swift")
        self.assertEqual(len(sw_const_violations), 1)
        self.assertIn("frame_magic", sw_const_violations[0])

        bad_swift_hdr = SYNTHETIC_SWIFT.replace("mode == .hdr ? 0x0004 : 0", "mode == .hdr ? 0x0008 : 0", 1)
        sw_hdr_violations = validate_wire_constants(cpp_consts, parse_swift_wire_constants(bad_swift_hdr), "Swift")
        self.assertEqual(len(sw_hdr_violations), 1)
        self.assertIn("mode_kind_bit", sw_hdr_violations[0])

        bad_swift_null = SYNTHETIC_SWIFT.replace("flags: 0x01, bytes: nil", "flags: 0x02, bytes: nil", 1)
        sw_null_violations = validate_wire_constants(cpp_consts, parse_swift_wire_constants(bad_swift_null), "Swift")
        self.assertEqual(len(sw_null_violations), 1)
        self.assertIn("flag_is_null", sw_null_violations[0])

        bad_kt_ver = SYNTHETIC_KT.replace("const val WIRE_VERSION = 1", "const val WIRE_VERSION = 2", 1)
        kt_const_violations = validate_wire_constants(cpp_consts, parse_kotlin_wire_constants(bad_kt_ver), "Kotlin")
        self.assertEqual(len(kt_const_violations), 1)
        self.assertIn("wire_version", kt_const_violations[0])

        bad_kt_magic = SYNTHETIC_KT.replace("'1'.code.toByte()", "'2'.code.toByte()", 1)
        kt_magic_violations = validate_wire_constants(cpp_consts, parse_kotlin_wire_constants(bad_kt_magic), "Kotlin")
        self.assertEqual(len(kt_magic_violations), 1)
        self.assertIn("frame_magic", kt_magic_violations[0])

        bad_cs_flag = SYNTHETIC_CS.replace(
            "internal const byte FlagIsNull = 0x01;", "internal const byte FlagIsNull = 0x02;", 1
        )
        cs_const_violations = validate_wire_constants(cpp_consts, parse_csharp_wire_constants(bad_cs_flag), "C#")
        self.assertEqual(len(cs_const_violations), 1)
        self.assertIn("flag_is_null", cs_const_violations[0])

        cpp_enums = parse_cpp_wire_enums(SYNTHETIC_CPP)
        bad_cs_type = SYNTHETIC_CS.replace("Blob = 6", "Blob = 7", 1)
        cs_enums = parse_csharp_wire_enums(bad_cs_type)
        enum_violations = validate_table_against_canonical(
            cpp_enums["ValueType"], cs_enums["ValueType"], "C# ValueType", min_value=0, max_value=0xFF
        )
        self.assertEqual(len(enum_violations), 1)
        self.assertIn("Blob", enum_violations[0])

        bad_kt_op = SYNTHETIC_KT.replace("INCREMENTAL_PATCH(1)", "INCREMENTAL_PATCH(2)", 1)
        kt_enums = parse_kotlin_wire_enums(bad_kt_op)
        kt_enum_violations = validate_table_against_canonical(
            cpp_enums["FrameOp"], kt_enums["FrameOp"], "Kotlin FrameOp", min_value=0, max_value=0xFF
        )
        self.assertEqual(len(kt_enum_violations), 1)
        self.assertIn("INCREMENTAL_PATCH", kt_enum_violations[0])

    def test_negative_uninitialized_enum_entry_rejected(self) -> None:
        bad_cpp = SYNTHETIC_CPP.replace("SpotHeal = 0x0A01", "SpotHeal", 1)
        with self.assertRaises(ValueError):
            parse_cpp_tags(bad_cpp)

        bad_swift = SYNTHETIC_SWIFT.replace("case spotHeal = 0x0A01", "case spotHeal", 1)
        with self.assertRaises(ValueError):
            parse_swift_tags(bad_swift)


if __name__ == "__main__":
    unittest.main()
