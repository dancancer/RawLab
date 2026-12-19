from __future__ import annotations

import ast
from pathlib import Path
import plistlib
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]

CANONICAL_RAW_EXTENSIONS = frozenset({
    "3fr", "arq", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "fff",
    "iiq", "kdc", "mos", "mrw", "nef", "nrw", "orf", "pef", "raf", "raw",
    "rw2", "rwl", "sr2", "srf", "srw", "x3f",
})
CANONICAL_RASTER_EXTENSIONS = frozenset({
    "jpg", "jpeg", "png", "tif", "tiff", "heic", "heif", "hif",
})
CANONICAL_PHOTO_EXTENSIONS = CANONICAL_RAW_EXTENSIONS | CANONICAL_RASTER_EXTENSIONS
CANONICAL_MEDIA_TEXT_EXTENSIONS = CANONICAL_PHOTO_EXTENSIONS | frozenset({"cube", "dcp"})
CANONICAL_GAIN_MAP_HDR_EXTENSIONS = frozenset({
    "jpg", "jpeg", "heic", "heif", "hif",
})
CANONICAL_HEIF_FTYP_BRANDS = frozenset({
    "heic", "heix", "hevc", "hevx", "mif1", "msf1",
})
REQUIRED_ANDROID_RASTER_MIMES = frozenset({
    "image/jpeg", "image/png", "image/tiff", "image/heic", "image/heif",
})
REQUIRED_APPLE_REFERENCE_CONTENT_TYPES = frozenset({
    ".jpeg", ".png", ".tiff", ".heic", ".heif",
})
REQUIRED_ANDROID_STORE_RETENTION_SUFFIXES = frozenset({
    "raw", "x3f", "jpg", "png", "heic", "tif",
})

CPP_RAW_STRING_OPEN_RE = re.compile(r'R"([A-Za-z0-9_]{0,16})\(')


def read_repo_text(rel_path: str) -> str:
    return (ROOT / rel_path).read_text(encoding="utf-8")


def _scan_string_token(text: str, start: int) -> int:
    n = len(text)
    if text[start] == "R" and (start == 0 or not (text[start - 1].isalnum() or text[start - 1] == "_")):
        match = CPP_RAW_STRING_OPEN_RE.match(text, start)
        if match:
            closing = f'){match.group(1)}"'
            end = text.find(closing, match.end())
            if end == -1:
                raise ValueError("Unterminated C++ raw string literal")
            return end + len(closing)
    if text.startswith('"""', start):
        i = start + 3
        while i < n:
            end = text.find('"""', i)
            if end == -1:
                raise ValueError("Unterminated triple-quoted string literal")
            j = end + 3
            while j < n and text[j] == '"':
                j += 1
            return j
    if text.startswith('@"', start):
        i = start + 2
        while i < n:
            if text[i] == '"':
                if i + 1 < n and text[i + 1] == '"':
                    i += 2
                    continue
                return i + 1
            i += 1
        raise ValueError("Unterminated C# verbatim string literal")
    quote = text[start]
    i = start + 1
    while i < n:
        ch = text[i]
        if ch == "\\":
            i += 2
            continue
        if ch == quote:
            return i + 1
        i += 1
    raise ValueError(f"Unterminated {quote} literal")


def strip_c_comments(text: str) -> str:
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        if text.startswith("//", i):
            nl = text.find("\n", i + 2)
            if nl == -1:
                break
            i = nl
            continue
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            if end == -1:
                raise ValueError("Unterminated /* block comment")
            out.append("\n" * text.count("\n", i, end + 2))
            i = end + 2
            continue
        if (
            text.startswith('"""', i)
            or text.startswith('@"', i)
            or text[i] in ('"', "'")
            or (
                text[i] == "R"
                and i + 1 < n
                and text[i + 1] == '"'
                and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_"))
                and CPP_RAW_STRING_OPEN_RE.match(text, i) is not None
            )
        ):
            end = _scan_string_token(text, i)
            out.append(text[i:end])
            i = end
            continue
        out.append(text[i])
        i += 1
    return "".join(out)


def _extract_delimited_block(clean_text: str, anchor_pattern: str, open_ch: str, close_ch: str) -> str:
    match = re.search(anchor_pattern, clean_text)
    if not match:
        raise ValueError(f"Anchor not found: {anchor_pattern}")
    n = len(clean_text)
    i = clean_text.find(open_ch, match.end() - (1 if clean_text[match.end() - 1 : match.end()] == open_ch else 0))
    if i == -1:
        raise ValueError(f"Opening {open_ch!r} not found after {anchor_pattern}")
    depth = 0
    start = i + 1
    while i < n:
        if (
            clean_text.startswith('"""', i)
            or clean_text.startswith('@"', i)
            or clean_text[i] in ('"', "'")
            or (
                clean_text[i] == "R"
                and i + 1 < n
                and clean_text[i + 1] == '"'
                and (i == 0 or not (clean_text[i - 1].isalnum() or clean_text[i - 1] == "_"))
                and CPP_RAW_STRING_OPEN_RE.match(clean_text, i) is not None
            )
        ):
            i = _scan_string_token(clean_text, i)
            continue
        ch = clean_text[i]
        if ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return clean_text[start:i]
        i += 1
    raise ValueError(f"Unbalanced {open_ch}{close_ch} after {anchor_pattern}")


def extract_brace_block(clean_text: str, anchor_pattern: str) -> str:
    return _extract_delimited_block(clean_text, anchor_pattern, "{", "}")


def extract_paren_block(clean_text: str, anchor_pattern: str) -> str:
    return _extract_delimited_block(clean_text, anchor_pattern, "(", ")")


def extract_function_body(clean_text: str, sig_pattern: str) -> str:
    match = re.search(sig_pattern, clean_text)
    if not match:
        raise ValueError(f"Function signature not found: {sig_pattern}")
    n = len(clean_text)
    paren_open = clean_text.find("(", match.end() - (1 if clean_text[match.end() - 1 : match.end()] == "(" else 0))
    if paren_open == -1:
        raise ValueError(f"Parameter '(' not found after {sig_pattern}")
    i = paren_open
    depth = 0
    while i < n:
        if (
            clean_text.startswith('"""', i)
            or clean_text.startswith('@"', i)
            or clean_text[i] in ('"', "'")
            or (
                clean_text[i] == "R"
                and i + 1 < n
                and clean_text[i + 1] == '"'
                and (i == 0 or not (clean_text[i - 1].isalnum() or clean_text[i - 1] == "_"))
                and CPP_RAW_STRING_OPEN_RE.match(clean_text, i) is not None
            )
        ):
            i = _scan_string_token(clean_text, i)
            continue
        if clean_text[i] == "(":
            depth += 1
        elif clean_text[i] == ")":
            depth -= 1
            if depth == 0:
                i += 1
                break
        i += 1
    else:
        raise ValueError(f"Unbalanced parameter list after {sig_pattern}")
    return _extract_delimited_block(clean_text[i:], r"^", "{", "}")


def extract_quoted_strings(snippet: str) -> list[str]:
    results: list[str] = []
    i = 0
    n = len(snippet)
    while i < n:
        if snippet.startswith('"""', i):
            end = _scan_string_token(snippet, i)
            results.append(snippet[i + 3 : end - 3])
            i = end
            continue
        if snippet.startswith('@"', i):
            end = _scan_string_token(snippet, i)
            results.append(snippet[i + 2 : end - 1].replace('""', '"'))
            i = end
            continue
        if snippet[i] == '"':
            end = _scan_string_token(snippet, i)
            raw = snippet[i + 1 : end - 1]
            results.append(re.sub(r"\\(.)", r"\1", raw))
            i = end
            continue
        if snippet[i] == "'":
            i = _scan_string_token(snippet, i)
            continue
        i += 1
    return results


def parse_mac_file_library_extensions(text: str) -> tuple[set[str], set[str]]:
    clean = strip_c_comments(text)
    block = extract_brace_block(clean, r"\bstruct\s+DirectoryContents\b")
    raw_match = re.search(
        r"\bstatic\s+let\s+rawExtensions\b[^=]*=\s*\[([^\]]+)\]",
        block,
        re.DOTALL,
    )
    if not raw_match:
        raise ValueError("DirectoryContents.rawExtensions not found")
    raster_match = re.search(
        r"\bstatic\s+let\s+supportedExtensions\b[^=]*=\s*rawExtensions\.union\(\s*\[([^\]]+)\]\s*\)",
        block,
        re.DOTALL,
    )
    if not raster_match:
        raise ValueError("DirectoryContents.supportedExtensions union literal not found")
    raw_exts = {s.lower() for s in extract_quoted_strings(raw_match.group(1))}
    raster_exts = {s.lower() for s in extract_quoted_strings(raster_match.group(1))}
    return raw_exts, raster_exts


def parse_apple_info_plist_extensions(xml_text: str) -> tuple[set[str], set[str]]:
    plist = plistlib.loads(xml_text.encode("utf-8"))
    documents = plist.get("CFBundleDocumentTypes", [])
    if not documents:
        raise ValueError("CFBundleDocumentTypes is empty")
    doc_exts: set[str] = set()
    for doc in documents:
        for ext in doc.get("CFBundleTypeExtensions", []):
            doc_exts.add(ext.lower())

    declarations = plist.get("UTImportedTypeDeclarations", [])
    by_id: dict[str, set[str]] = {}
    for decl in declarations:
        ut_id = decl.get("UTTypeIdentifier")
        if ut_id in {"com.rawlab.camera-raw", "com.rawlab.x3f"}:
            exts = decl.get("UTTypeTagSpecification", {}).get("public.filename-extension", [])
            by_id[ut_id] = {e.lower() for e in exts}
    missing_ids = {"com.rawlab.camera-raw", "com.rawlab.x3f"} - set(by_id)
    if missing_ids:
        raise ValueError(f"Missing UTImportedTypeDeclarations: {sorted(missing_ids)}")
    if "x3f" not in by_id["com.rawlab.x3f"]:
        raise ValueError("com.rawlab.x3f must declare x3f filename extension")
    ut_raw_exts = by_id["com.rawlab.camera-raw"] | by_id["com.rawlab.x3f"]
    return doc_exts, ut_raw_exts


def check_apple_info_plist(label: str, xml_text: str) -> list[str]:
    doc_exts, ut_raw_exts = parse_apple_info_plist_extensions(xml_text)
    violations: list[str] = []
    doc_raw = doc_exts - CANONICAL_RASTER_EXTENSIONS
    if doc_raw != CANONICAL_RAW_EXTENSIONS:
        missing = sorted(CANONICAL_RAW_EXTENSIONS - doc_raw)
        extra = sorted(doc_raw - CANONICAL_RAW_EXTENSIONS)
        violations.append(f"{label} CFBundleTypeExtensions RAW mismatch: missing={missing}, extra={extra}")
    if ut_raw_exts != CANONICAL_RAW_EXTENSIONS:
        missing = sorted(CANONICAL_RAW_EXTENSIONS - ut_raw_exts)
        extra = sorted(ut_raw_exts - CANONICAL_RAW_EXTENSIONS)
        violations.append(f"{label} UTImportedTypeDeclarations RAW mismatch: missing={missing}, extra={extra}")
    doc_raster = doc_exts - CANONICAL_RAW_EXTENSIONS
    if doc_raster != CANONICAL_RASTER_EXTENSIONS:
        missing = sorted(CANONICAL_RASTER_EXTENSIONS - doc_raster)
        extra = sorted(doc_raster - CANONICAL_RASTER_EXTENSIONS)
        violations.append(f"{label} CFBundleTypeExtensions Raster mismatch: missing={missing}, extra={extra}")
    return violations


def parse_ios_reference_raw_extensions(text: str) -> set[str]:
    clean = strip_c_comments(text)
    block = extract_function_body(clean, r"\bfunc\s+isLikelyRawURL\s*(?=\()")
    match = re.search(r"\blet\s+rawExtensions\b[^=]*=\s*\[([^\]]+)\]", block, re.DOTALL)
    if not match:
        raise ValueError("rawExtensions literal not found in isLikelyRawURL")
    return {s.lower() for s in extract_quoted_strings(match.group(1))}


def _parse_csharp_string_set(block: str, field_name: str) -> set[str]:
    split_match = re.search(
        rf"\bHashSet<string>\s+{re.escape(field_name)}\s*=\s*new\s*\(\s*\"([^\"]+)\"\.Split\(",
        block,
    )
    if split_match:
        return {part.strip().lower() for part in split_match.group(1).split() if part.strip()}
    brace_match = re.search(
        rf"\bHashSet<string>\s+{re.escape(field_name)}\s*=\s*new[^{{;]*\{{([^}}]+)\}}",
        block,
        re.DOTALL,
    )
    if brace_match:
        return {s.lower() for s in extract_quoted_strings(brace_match.group(1))}
    raise ValueError(f"HashSet<string> {field_name} not found")


def parse_windows_photo_input(text: str) -> tuple[set[str], set[str], set[str]]:
    clean = strip_c_comments(text)
    block = extract_brace_block(clean, r"\bclass\s+PhotoInput\b")
    raw_exts = _parse_csharp_string_set(block, "RawExtensions")
    raster_exts = _parse_csharp_string_set(block, "RasterExtensions")
    hdr_expr_match = re.search(r"\bbool\s+IsHDRContainer\s*\([^)]*\)\s*=>\s*([^;]+);", block, re.DOTALL)
    if hdr_expr_match:
        hdr_body = hdr_expr_match.group(1)
    else:
        hdr_body = extract_brace_block(block, r"\bbool\s+IsHDRContainer\s*\([^)]*\)")
    hdr_exts = {s.lstrip(".").lower() for s in extract_quoted_strings(hdr_body) if s.lstrip(".")}
    if not hdr_exts:
        field_ref = re.search(r"\b([A-Za-z_][A-Za-z0-9_]*)\.Contains\(", hdr_body)
        if field_ref:
            hdr_exts = _parse_csharp_string_set(block, field_ref.group(1))
    if not hdr_exts:
        raise ValueError("Could not extract HDR container extensions from PhotoInput.IsHDRContainer")
    return raw_exts, raster_exts, hdr_exts


def parse_android_photo_files(text: str) -> tuple[set[str], set[str], set[str]]:
    clean = strip_c_comments(text)
    raw_block = extract_brace_block(clean, r"\bobject\s+RawFiles\b")
    raster_block = extract_brace_block(clean, r"\bobject\s+RasterFiles\b")
    raw_exts = {
        s.lower()
        for s in extract_quoted_strings(extract_paren_block(raw_block, r"\bval\s+extensions\b[^=]*=\s*setOf"))
    }
    raster_exts = {
        s.lower()
        for s in extract_quoted_strings(extract_paren_block(raster_block, r"\bval\s+extensions\b[^=]*=\s*setOf"))
    }
    raster_mimes = {
        s.lower()
        for s in extract_quoted_strings(extract_paren_block(raster_block, r"\bval\s+mimes\b[^=]*=\s*setOf"))
    }
    return raw_exts, raster_exts, raster_mimes


def parse_cli_agent_commands(text: str) -> tuple[set[str], set[str], set[str], set[str]]:
    clean = strip_c_comments(text)
    raw_block = extract_function_body(clean, r"\bbool\s+rawPath\s*(?=\()")
    raster_block = extract_function_body(clean, r"\bbool\s+rasterPath\s*(?=\()")
    hdr_block = extract_function_body(clean, r"\bbool\s+hdrCandidatePath\s*(?=\()")
    sniff_block = extract_function_body(clean, r"\bvoid\s+sniffImageSignature\s*(?=\()")

    raw_exts = {s.lstrip(".").lower() for s in extract_quoted_strings(raw_block) if s.startswith(".")}
    raster_exts = {s.lstrip(".").lower() for s in extract_quoted_strings(raster_block) if s.startswith(".")}
    hdr_exts = {s.lstrip(".").lower() for s in extract_quoted_strings(hdr_block) if s.startswith(".")}

    heif_stmt = re.search(r"\bconst\s+bool\s+heif\s*=\s*(.*?);", sniff_block, re.DOTALL)
    if not heif_stmt:
        raise ValueError("const bool heif statement not found in sniffImageSignature")
    heif_brands = {s for s in extract_quoted_strings(heif_stmt.group(1)) if s != "ftyp"}
    return raw_exts, raster_exts, hdr_exts, heif_brands


def parse_mcp_raster_suffixes(text: str) -> set[str]:
    tree = ast.parse(text)
    for node in tree.body:
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if isinstance(target, ast.Name) and target.id == "_RASTER_SUFFIXES":
                    raw_value = ast.literal_eval(node.value)
                    return {str(item).lstrip(".").lower() for item in raw_value}
    raise ValueError("_RASTER_SUFFIXES assignment not found in adapter.py")


def parse_core_diagnostics_extensions(text: str) -> tuple[set[str], set[str]]:
    clean = strip_c_comments(text)
    allowed_block = extract_brace_block(clean, r"\ballowedPhotoExtensions\w*\s*\(\s*\)")
    media_block = extract_brace_block(clean, r"\bmediaTextExtensions\w*\s*\(\s*\)")
    allowed_exts = {s.lower() for s in extract_quoted_strings(allowed_block)}
    media_exts = {s.lower() for s in extract_quoted_strings(media_block)}
    return allowed_exts, media_exts


def _extract_bare_filename_alternation(regex_pattern: str) -> set[str]:
    match = re.search(r"\\\.\((?:\?:)?([A-Za-z0-9_|]+)\)\\b", regex_pattern)
    if not match:
        raise ValueError(f"Could not find bare-filename extension alternation in regex: {regex_pattern!r}")
    return {token.lower() for token in match.group(1).split("|") if token}


def parse_android_diagnostics(text: str) -> tuple[set[str], set[str]]:
    clean = strip_c_comments(text)
    block = extract_brace_block(clean, r"\bobject\s+DiagnosticRedactor\b")
    allowed_args = extract_paren_block(block, r"\bval\s+allowedExtensions\b[^=]*=\s*setOf")
    allowed_exts = {s.lower() for s in extract_quoted_strings(allowed_args)}
    regex_args = extract_paren_block(block, r"\bval\s+bareMediaFilenameRegex\b[^=]*=\s*Regex")
    patterns = extract_quoted_strings(regex_args)
    if len(patterns) != 1:
        raise ValueError("Expected single string literal in DiagnosticRedactor.bareMediaFilenameRegex")
    bare_exts = _extract_bare_filename_alternation(patterns[0])
    return allowed_exts, bare_exts


def parse_windows_diagnostics(text: str) -> tuple[set[str], set[str]]:
    clean = strip_c_comments(text)
    block = extract_brace_block(clean, r"\bclass\s+DiagnosticSessionStore\b")
    allowed_exts = _parse_csharp_string_set(block, "AllowedExtensions")
    regex_args = extract_paren_block(block, r"\bRegex\s+BareMediaFilenameRegex\s*=\s*new\b")
    patterns = extract_quoted_strings(regex_args)
    if not patterns:
        raise ValueError("BareMediaFilenameRegex pattern string not found")
    bare_exts = _extract_bare_filename_alternation(patterns[0])
    return allowed_exts, bare_exts


def parse_apple_hdr_source_extensions(text: str) -> set[str]:
    clean = strip_c_comments(text)
    block = extract_function_body(clean, r"\bstatic\s+func\s+probe\s*(?=\(\s*_\s+url\s*:\s*URL\b)")
    match = re.search(
        r"\bguard\s+\[([^\]]+)\]\.contains\(\s*url\.pathExtension\.lowercased\(\)\s*\)",
        block,
        re.DOTALL,
    )
    if not match:
        raise ValueError("Extension guard not found in HDRSourceInfo.probe")
    return {s.lower() for s in extract_quoted_strings(match.group(1))}


def parse_android_hdr_source_extensions(text: str) -> set[str]:
    clean = strip_c_comments(text)
    args = extract_paren_block(clean, r"\bval\s+extensions\b[^=]*=\s*setOf")
    return {s.lower() for s in extract_quoted_strings(args)}


def parse_windows_display_heif_brands(text: str) -> set[str]:
    clean = strip_c_comments(text)
    block = extract_function_body(clean, r"\bContainerKind\s+containerKind\s*(?=\(\s*BinaryReader\s*&)")
    ftyp_block = extract_brace_block(block, r'"ftyp"')
    return {s for s in extract_quoted_strings(ftyp_block) if s != "ftyp"}


def parse_focus_point_heif_brands(text: str) -> set[str]:
    clean = strip_c_comments(text)
    block = extract_function_body(clean, r"\bbool\s+sniffReadableRasterSignature\s*(?=\()")
    heif_stmt = re.search(r"\bconst\s+bool\s+heif\s*=\s*(.*?);", block, re.DOTALL)
    if not heif_stmt:
        raise ValueError("const bool heif statement not found in sniffReadableRasterSignature")
    return {s for s in extract_quoted_strings(heif_stmt.group(1)) if s != "ftyp"}


def _extract_kotlin_fun_snippet(clean_text: str, fun_name: str) -> str:
    sig_match = re.search(rf"\bfun\s+{re.escape(fun_name)}\s*\([^)]*\)\s*(?::\s*[A-Za-z0-9_<>?]+)?\s*([={{])", clean_text)
    if not sig_match:
        raise ValueError(f"Kotlin function {fun_name} not found")
    if sig_match.group(1) == "{":
        return extract_brace_block(clean_text[sig_match.start() :], rf"\bfun\s+{re.escape(fun_name)}\b")
    tail = clean_text[sig_match.end() :]
    next_decl = re.search(r"\n\s*(?:private\s+|internal\s+|override\s+|@\w+\s+)*(?:fun|val|var|class|object)\b", tail)
    return tail[: next_decl.start()] if next_decl else tail


def parse_android_system_photo_store_heif_brands(
    system_store_text: str,
    photo_files_text: str | None = None,
) -> set[str]:
    clean = strip_c_comments(system_store_text)
    snippet = _extract_kotlin_fun_snippet(clean, "isHeif")
    if "setOf" in snippet:
        args = extract_paren_block(snippet, r"\bsetOf\b")
        return {s for s in extract_quoted_strings(args) if s != "ftyp"}
    const_ref = re.search(r"\bin\s+([A-Za-z_][A-Za-z0-9_]*)\b", snippet)
    if const_ref:
        name = const_ref.group(1)
        args = extract_paren_block(clean, rf"\bval\s+{re.escape(name)}\b[^=]*=\s*setOf")
        return {s for s in extract_quoted_strings(args) if s != "ftyp"}
    delegate_ref = re.search(r"\bPhotoFiles\.([A-Za-z_][A-Za-z0-9_]*)\s*\(", snippet)
    if delegate_ref and photo_files_text is not None:
        clean_pf = strip_c_comments(photo_files_text)
        pf_snippet = _extract_kotlin_fun_snippet(clean_pf, delegate_ref.group(1))
        if "setOf" in pf_snippet:
            args = extract_paren_block(pf_snippet, r"\bsetOf\b")
            return {s for s in extract_quoted_strings(args) if s != "ftyp"}
        pf_const = re.search(r"\bin\s+([A-Za-z_][A-Za-z0-9_]*)\b", pf_snippet)
        if pf_const:
            args = extract_paren_block(clean_pf, rf"\bval\s+{re.escape(pf_const.group(1))}\b[^=]*=\s*setOf")
            return {s for s in extract_quoted_strings(args) if s != "ftyp"}
    raise ValueError("Could not extract HEIF brands from SystemPhotoStore.isHeif")


def parse_apple_lut_reference_content_types(text: str) -> set[str]:
    clean = strip_c_comments(text)
    match = re.search(
        r"\.fileImporter\(\s*isPresented:\s*\$pickingReference\s*,\s*allowedContentTypes:\s*\[([^\]]+)\]",
        clean,
        re.DOTALL,
    )
    if not match:
        raise ValueError("pickingReference .fileImporter allowedContentTypes not found")
    return {f".{token}" for token in re.findall(r"\.([A-Za-z0-9_]+)", match.group(1))}


def _split_top_level_commas(initializer_body: str) -> list[str]:
    parts: list[str] = []
    start = 0
    depth = 0
    i = 0
    n = len(initializer_body)
    while i < n:
        if (
            initializer_body.startswith('@"', i)
            or initializer_body[i] in ('"', "'")
        ):
            i = _scan_string_token(initializer_body, i)
            continue
        ch = initializer_body[i]
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            parts.append(initializer_body[start:i].strip())
            start = i + 1
        i += 1
    tail = initializer_body[start:].strip()
    if tail:
        parts.append(tail)
    return parts


def check_windows_lut_reference_picker(text: str) -> list[str]:
    clean = strip_c_comments(text)
    init_block = extract_brace_block(
        clean,
        r'"look\.compatibility\.reference"[^{]*\{[^}]*?new\s+OpenFileDialog\b',
    )
    filter_expr: str | None = None
    for prop in _split_top_level_commas(init_block):
        match = re.match(r"^Filter\s*=\s*(.+)$", prop, re.DOTALL)
        if match:
            filter_expr = match.group(1).strip()
            break
    if not filter_expr:
        return ["LUTCompatibilityDialog.cs: reference OpenFileDialog Filter property not found"]
    violations: list[str] = []
    if not re.search(r"\b(?:PhotoInput|LibraryEntry)\.RasterExtensions\b", filter_expr):
        violations.append(
            f"LUTCompatibilityDialog.cs: reference picker Filter must derive from PhotoInput.RasterExtensions "
            f"(or LibraryEntry.RasterExtensions), got: {filter_expr}"
        )
    if re.search(r"\*\.(?:jpg|jpeg|png|tif|tiff|heic|heif|hif)\b", filter_expr, re.IGNORECASE):
        violations.append(
            f"LUTCompatibilityDialog.cs: reference picker Filter must not hardcode raster extensions: {filter_expr}"
        )
    return violations


def check_android_lut_reference_picker(text: str) -> list[str]:
    clean = strip_c_comments(text)
    launch_arg = extract_paren_block(clean, r"\bchooseReference\.launch\b").strip()
    mimes = {s.lower() for s in extract_quoted_strings(launch_arg)}
    if "*/*" in mimes:
        return []
    if "RasterFiles.mimes" in launch_arg:
        return []
    if "image/tiff" in mimes and {"image/jpeg", "image/png", "image/heic", "image/heif"}.issubset(mimes):
        return []
    return [
        f"LUTCompatibilityDialog.kt: chooseReference.launch(...) excludes TIFF "
        f"(expected '*/*' or 'image/tiff' inclusion, got {launch_arg})"
    ]


def check_android_system_photo_store_retention(text: str) -> list[str]:
    clean = strip_c_comments(text)
    retained_args = extract_paren_block(clean, r"\bval\s+RETAINED_COPY_NAME\b[^=]*=\s*Regex")
    retained_literals = extract_quoted_strings(retained_args)
    if len(retained_literals) != 1:
        return ["SystemPhotoStore.kt: expected single pattern literal in RETAINED_COPY_NAME"]
    retained_re = re.compile(f"^(?:{retained_literals[0]})$")

    cleanup_block = extract_brace_block(clean, r"\bfun\s+cleanupTemporary\s*\(")
    cleanup_patterns: list[re.Pattern[str]] = []
    pos = 0
    while True:
        match = re.search(r"\bRegex\s*\(", cleanup_block[pos:])
        if not match:
            break
        sub = cleanup_block[pos + match.start() :]
        arg = extract_paren_block(sub, r"\bRegex\b")
        literals = extract_quoted_strings(arg)
        if len(literals) == 1:
            cleanup_patterns.append(re.compile(f"^(?:{literals[0]})$"))
        pos += match.end()

    for const_match in re.finditer(r"\b([A-Z][A-Z0-9_]+)\.matches\(", cleanup_block):
        const_name = const_match.group(1)
        if const_name == "RETAINED_COPY_NAME":
            continue
        const_arg = extract_paren_block(clean, rf"\bval\s+{re.escape(const_name)}\b[^=]*=\s*Regex")
        literals = extract_quoted_strings(const_arg)
        if len(literals) == 1:
            cleanup_patterns.append(re.compile(f"^(?:{literals[0]})$"))

    if not cleanup_patterns:
        return ["SystemPhotoStore.kt: no Regex patterns found in cleanupTemporary"]

    violations: list[str] = []
    sample_hash = "a" * 64
    missing_retained = sorted(
        ext for ext in REQUIRED_ANDROID_STORE_RETENTION_SUFFIXES if not retained_re.match(f"{sample_hash}.{ext}")
    )
    if missing_retained:
        violations.append(
            f"SystemPhotoStore.kt: RETAINED_COPY_NAME rejects retained suffixes {missing_retained}"
        )
    missing_part = sorted(
        ext
        for ext in REQUIRED_ANDROID_STORE_RETENTION_SUFFIXES
        if not any(pat.match(f".{sample_hash}.{ext}.part") for pat in cleanup_patterns)
    )
    if missing_part:
        violations.append(
            f"SystemPhotoStore.kt: cleanupTemporary .part regex rejects suffixes {missing_part}"
        )
    return violations


class InputFormatParityTests(unittest.TestCase):
    def test_canonical_sets_are_disjoint_and_sized(self) -> None:
        self.assertEqual(len(CANONICAL_RAW_EXTENSIONS), 26)
        self.assertEqual(len(CANONICAL_RASTER_EXTENSIONS), 8)
        self.assertEqual(len(CANONICAL_GAIN_MAP_HDR_EXTENSIONS), 5)
        self.assertEqual(len(CANONICAL_HEIF_FTYP_BRANDS), 6)
        self.assertEqual(CANONICAL_RAW_EXTENSIONS & CANONICAL_RASTER_EXTENSIONS, frozenset())
        self.assertTrue(CANONICAL_GAIN_MAP_HDR_EXTENSIONS.issubset(CANONICAL_RASTER_EXTENSIONS))

    def test_raw_mac_file_library(self) -> None:
        mac_raw, _ = parse_mac_file_library_extensions(read_repo_text("RawLabMac/Sources/Library/FileLibrary.swift"))
        self.assertEqual(mac_raw, CANONICAL_RAW_EXTENSIONS)

    def test_raw_mac_info_plist(self) -> None:
        doc_exts, ut_raw_exts = parse_apple_info_plist_extensions(read_repo_text("RawLabMac/Info.plist"))
        violations: list[str] = []
        doc_raw = doc_exts - CANONICAL_RASTER_EXTENSIONS
        if doc_raw != CANONICAL_RAW_EXTENSIONS:
            violations.append(
                f"CFBundleTypeExtensions RAW missing={sorted(CANONICAL_RAW_EXTENSIONS - doc_raw)} "
                f"extra={sorted(doc_raw - CANONICAL_RAW_EXTENSIONS)}"
            )
        if ut_raw_exts != CANONICAL_RAW_EXTENSIONS:
            violations.append(
                f"UTImportedTypeDeclarations RAW missing={sorted(CANONICAL_RAW_EXTENSIONS - ut_raw_exts)} "
                f"extra={sorted(ut_raw_exts - CANONICAL_RAW_EXTENSIONS)}"
            )
        self.assertEqual(violations, [], "; ".join(violations))

    def test_raw_ios_info_plist(self) -> None:
        doc_exts, ut_raw_exts = parse_apple_info_plist_extensions(read_repo_text("RawLab/RawLab/Resources/Info.plist"))
        violations: list[str] = []
        doc_raw = doc_exts - CANONICAL_RASTER_EXTENSIONS
        if doc_raw != CANONICAL_RAW_EXTENSIONS:
            violations.append(
                f"CFBundleTypeExtensions RAW missing={sorted(CANONICAL_RAW_EXTENSIONS - doc_raw)} "
                f"extra={sorted(doc_raw - CANONICAL_RAW_EXTENSIONS)}"
            )
        if ut_raw_exts != CANONICAL_RAW_EXTENSIONS:
            violations.append(
                f"UTImportedTypeDeclarations RAW missing={sorted(CANONICAL_RAW_EXTENSIONS - ut_raw_exts)} "
                f"extra={sorted(ut_raw_exts - CANONICAL_RAW_EXTENSIONS)}"
            )
        self.assertEqual(violations, [], "; ".join(violations))

    def test_raw_ios_reference_view(self) -> None:
        ios_ref_raw = parse_ios_reference_raw_extensions(
            read_repo_text("RawLab/RawLab/Core/ViewModel/RawEditorViewModel+ReferenceView.swift")
        )
        self.assertEqual(ios_ref_raw, CANONICAL_RAW_EXTENSIONS)

    def test_raw_windows_photo_input(self) -> None:
        win_raw, _, _ = parse_windows_photo_input(read_repo_text("RawLabWindows/Core/PhotoInput.cs"))
        self.assertEqual(win_raw, CANONICAL_RAW_EXTENSIONS)

    def test_raw_android_photo_files(self) -> None:
        android_raw, _, _ = parse_android_photo_files(
            read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/format/PhotoFiles.kt")
        )
        self.assertEqual(android_raw, CANONICAL_RAW_EXTENSIONS)

    def test_raw_cli_agent_commands(self) -> None:
        cli_raw, _, _, _ = parse_cli_agent_commands(read_repo_text("lutools/src/cli/agent_commands.cpp"))
        self.assertEqual(cli_raw, CANONICAL_RAW_EXTENSIONS)

    def test_raster_mac_file_library(self) -> None:
        _, mac_raster = parse_mac_file_library_extensions(
            read_repo_text("RawLabMac/Sources/Library/FileLibrary.swift")
        )
        self.assertEqual(mac_raster, CANONICAL_RASTER_EXTENSIONS)

    def test_raster_mac_info_plist(self) -> None:
        doc_exts, _ = parse_apple_info_plist_extensions(read_repo_text("RawLabMac/Info.plist"))
        self.assertEqual(doc_exts - CANONICAL_RAW_EXTENSIONS, CANONICAL_RASTER_EXTENSIONS)

    def test_raster_ios_info_plist(self) -> None:
        doc_exts, _ = parse_apple_info_plist_extensions(read_repo_text("RawLab/RawLab/Resources/Info.plist"))
        self.assertEqual(doc_exts - CANONICAL_RAW_EXTENSIONS, CANONICAL_RASTER_EXTENSIONS)

    def test_raster_windows_photo_input(self) -> None:
        _, win_raster, _ = parse_windows_photo_input(read_repo_text("RawLabWindows/Core/PhotoInput.cs"))
        self.assertEqual(win_raster, CANONICAL_RASTER_EXTENSIONS)

    def test_raster_android_photo_files(self) -> None:
        _, android_raster, android_mimes = parse_android_photo_files(
            read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/format/PhotoFiles.kt")
        )
        violations: list[str] = []
        if android_raster != CANONICAL_RASTER_EXTENSIONS:
            violations.append(
                f"RasterFiles.extensions missing={sorted(CANONICAL_RASTER_EXTENSIONS - android_raster)} "
                f"extra={sorted(android_raster - CANONICAL_RASTER_EXTENSIONS)}"
            )
        if not REQUIRED_ANDROID_RASTER_MIMES.issubset(android_mimes):
            violations.append(
                f"RasterFiles.mimes missing={sorted(REQUIRED_ANDROID_RASTER_MIMES - android_mimes)}"
            )
        self.assertEqual(violations, [], "; ".join(violations))

    def test_raster_cli_agent_commands(self) -> None:
        _, cli_raster, _, _ = parse_cli_agent_commands(read_repo_text("lutools/src/cli/agent_commands.cpp"))
        self.assertEqual(cli_raster, CANONICAL_RASTER_EXTENSIONS)

    def test_raster_mcp_adapter(self) -> None:
        mcp_raster = parse_mcp_raster_suffixes(read_repo_text("tools/mcp/src/rawlab_mcp/adapter.py"))
        self.assertTrue(
            CANONICAL_RASTER_EXTENSIONS.issubset(mcp_raster),
            f"MCP _RASTER_SUFFIXES missing {sorted(CANONICAL_RASTER_EXTENSIONS - mcp_raster)}",
        )

    def test_diagnostics_core_lutools(self) -> None:
        core_allowed, core_media = parse_core_diagnostics_extensions(
            read_repo_text("lutools/src/domain/store/diagnostics.cpp")
        )
        violations: list[str] = []
        if core_allowed != CANONICAL_PHOTO_EXTENSIONS:
            violations.append(
                f"allowedPhotoExtensions missing={sorted(CANONICAL_PHOTO_EXTENSIONS - core_allowed)} "
                f"extra={sorted(core_allowed - CANONICAL_PHOTO_EXTENSIONS)}"
            )
        if core_media != CANONICAL_MEDIA_TEXT_EXTENSIONS:
            violations.append(
                f"mediaTextExtensions missing={sorted(CANONICAL_MEDIA_TEXT_EXTENSIONS - core_media)} "
                f"extra={sorted(core_media - CANONICAL_MEDIA_TEXT_EXTENSIONS)}"
            )
        self.assertEqual(violations, [], "; ".join(violations))

    def test_diagnostics_android(self) -> None:
        android_allowed, android_bare = parse_android_diagnostics(
            read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/diagnostics/DiagnosticCenter.kt")
        )
        violations: list[str] = []
        if android_allowed != CANONICAL_PHOTO_EXTENSIONS:
            violations.append(
                f"DiagnosticCenter.allowedExtensions missing={sorted(CANONICAL_PHOTO_EXTENSIONS - android_allowed)} "
                f"extra={sorted(android_allowed - CANONICAL_PHOTO_EXTENSIONS)}"
            )
        if not CANONICAL_PHOTO_EXTENSIONS.issubset(android_bare):
            violations.append(
                f"DiagnosticCenter.bareMediaFilenameRegex missing={sorted(CANONICAL_PHOTO_EXTENSIONS - android_bare)}"
            )
        self.assertEqual(violations, [], "; ".join(violations))

    def test_diagnostics_windows(self) -> None:
        win_allowed, win_bare = parse_windows_diagnostics(
            read_repo_text("RawLabWindows/Core/DiagnosticSessionStore.cs")
        )
        violations: list[str] = []
        if win_allowed != CANONICAL_PHOTO_EXTENSIONS:
            violations.append(
                f"DiagnosticSessionStore.AllowedExtensions missing={sorted(CANONICAL_PHOTO_EXTENSIONS - win_allowed)} "
                f"extra={sorted(win_allowed - CANONICAL_PHOTO_EXTENSIONS)}"
            )
        if not CANONICAL_PHOTO_EXTENSIONS.issubset(win_bare):
            violations.append(
                f"DiagnosticSessionStore.BareMediaFilenameRegex missing={sorted(CANONICAL_PHOTO_EXTENSIONS - win_bare)}"
            )
        self.assertEqual(violations, [], "; ".join(violations))

    def test_hdr_container_apple(self) -> None:
        apple_hdr = parse_apple_hdr_source_extensions(read_repo_text("Shared/RawLabAppleUI/HDRSource.swift"))
        self.assertEqual(apple_hdr, CANONICAL_GAIN_MAP_HDR_EXTENSIONS)

    def test_hdr_container_windows(self) -> None:
        _, _, win_hdr = parse_windows_photo_input(read_repo_text("RawLabWindows/Core/PhotoInput.cs"))
        self.assertEqual(win_hdr, CANONICAL_GAIN_MAP_HDR_EXTENSIONS)

    def test_hdr_container_android(self) -> None:
        android_hdr = parse_android_hdr_source_extensions(
            read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/photo/HDRSourceInfo.kt")
        )
        self.assertEqual(android_hdr, CANONICAL_GAIN_MAP_HDR_EXTENSIONS)

    def test_hdr_container_cli(self) -> None:
        _, _, cli_hdr, _ = parse_cli_agent_commands(read_repo_text("lutools/src/cli/agent_commands.cpp"))
        self.assertEqual(cli_hdr, CANONICAL_GAIN_MAP_HDR_EXTENSIONS)

    def test_heif_ftyp_brands_windows_display(self) -> None:
        win_brands = parse_windows_display_heif_brands(
            read_repo_text("lutools/src/codecs/raster/display_image_windows.cpp")
        )
        self.assertEqual(win_brands, CANONICAL_HEIF_FTYP_BRANDS)

    def test_heif_ftyp_brands_cli(self) -> None:
        _, _, _, cli_brands = parse_cli_agent_commands(read_repo_text("lutools/src/cli/agent_commands.cpp"))
        self.assertTrue(
            CANONICAL_HEIF_FTYP_BRANDS.issubset(cli_brands),
            f"agent_commands.cpp sniffImageSignature missing {sorted(CANONICAL_HEIF_FTYP_BRANDS - cli_brands)}",
        )
        self.assertTrue(cli_brands.issubset(CANONICAL_HEIF_FTYP_BRANDS | {"heif"}))

    def test_heif_ftyp_brands_core_focus_point(self) -> None:
        focus_brands = parse_focus_point_heif_brands(read_repo_text("lutools/src/domain/geometry/raw_focus_point.cpp"))
        self.assertTrue(
            CANONICAL_HEIF_FTYP_BRANDS.issubset(focus_brands),
            f"raw_focus_point.cpp HEIF check missing {sorted(CANONICAL_HEIF_FTYP_BRANDS - focus_brands)}",
        )
        self.assertTrue(focus_brands.issubset(CANONICAL_HEIF_FTYP_BRANDS | {"heif"}))

    def test_heif_ftyp_brands_android_store(self) -> None:
        android_brands = parse_android_system_photo_store_heif_brands(
            read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/photo/SystemPhotoStore.kt"),
            read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/format/PhotoFiles.kt"),
        )
        self.assertTrue(
            CANONICAL_HEIF_FTYP_BRANDS.issubset(android_brands),
            f"SystemPhotoStore.isHeif missing {sorted(CANONICAL_HEIF_FTYP_BRANDS - android_brands)}",
        )
        self.assertTrue(android_brands.issubset(CANONICAL_HEIF_FTYP_BRANDS | {"heif"}))

    def test_secondary_picker_apple_lut_reference(self) -> None:
        apple_types = parse_apple_lut_reference_content_types(read_repo_text("Shared/RawLabAppleUI/LUTCompatibilityView.swift"))
        self.assertTrue(
            REQUIRED_APPLE_REFERENCE_CONTENT_TYPES.issubset(apple_types),
            f"LUTCompatibilityView.swift pickingReference missing "
            f"{sorted(REQUIRED_APPLE_REFERENCE_CONTENT_TYPES - apple_types)}",
        )

    def test_secondary_picker_windows_lut_reference(self) -> None:
        win_violations = check_windows_lut_reference_picker(read_repo_text("RawLabWindows/Features/PresetsAndLooks/LUTCompatibilityDialog.cs"))
        self.assertEqual(win_violations, [], "\n".join(win_violations))

    def test_secondary_picker_android_lut_reference(self) -> None:
        picker_violations = check_android_lut_reference_picker(
            read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/editor/ui/LUTCompatibilityDialog.kt")
        )
        self.assertEqual(picker_violations, [], "\n".join(picker_violations))

    def test_secondary_store_android_system_photo_store(self) -> None:
        store_violations = check_android_system_photo_store_retention(
            read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/photo/SystemPhotoStore.kt")
        )
        self.assertEqual(store_violations, [], "\n".join(store_violations))

    def test_negative_mutation_self_tests(self) -> None:
        raw_tags = "".join(f"<string>{e}</string>" for e in sorted(CANONICAL_RAW_EXTENSIONS - {"x3f"}))
        all_tags = "".join(f"<string>{e}</string>" for e in sorted(CANONICAL_PHOTO_EXTENSIONS))
        valid_plist = (
            '<?xml version="1.0" encoding="UTF-8"?>'
            '<plist version="1.0"><dict>'
            "<key>CFBundleDocumentTypes</key><array><dict>"
            f"<key>CFBundleTypeExtensions</key><array>{all_tags}</array>"
            "</dict></array>"
            "<key>UTImportedTypeDeclarations</key><array>"
            "<dict><key>UTTypeIdentifier</key><string>com.rawlab.camera-raw</string>"
            "<key>UTTypeTagSpecification</key><dict>"
            f"<key>public.filename-extension</key><array>{raw_tags}</array>"
            "</dict></dict>"
            "<dict><key>UTTypeIdentifier</key><string>com.rawlab.x3f</string>"
            "<key>UTTypeTagSpecification</key><dict>"
            "<key>public.filename-extension</key><array><string>x3f</string></array>"
            "</dict></dict>"
            "</array></dict></plist>"
        )
        self.assertEqual(check_apple_info_plist("synthetic.plist", valid_plist), [])
        mutated_plist = valid_plist.replace("<string>srf</string>", "")
        plist_violations = check_apple_info_plist("synthetic.plist", mutated_plist)
        self.assertTrue(any("srf" in v for v in plist_violations), plist_violations)

        raw_kt = ", ".join(f'"{e}"' for e in sorted(CANONICAL_RAW_EXTENSIONS))
        raster_kt = ", ".join(f'"{e}"' for e in sorted(CANONICAL_RASTER_EXTENSIONS))
        valid_photo_files_kt = (
            "internal object RasterFiles {\n"
            f"    private val extensions = setOf({raster_kt})\n"
            '    private val mimes = setOf("image/jpeg", "image/png", "image/tiff", "image/heic", "image/heif")\n'
            "}\n"
            "object RawFiles {\n"
            f"    private val extensions = setOf({raw_kt})\n"
            "}\n"
        )
        _, parsed_raster_kt, _ = parse_android_photo_files(valid_photo_files_kt)
        self.assertEqual(parsed_raster_kt, CANONICAL_RASTER_EXTENSIONS)
        mutated_photo_files_kt = valid_photo_files_kt.replace('"tif", ', "")
        _, mutated_raster_kt, _ = parse_android_photo_files(mutated_photo_files_kt)
        self.assertNotEqual(mutated_raster_kt, CANONICAL_RASTER_EXTENSIONS)
        self.assertNotIn("tif", mutated_raster_kt)

        valid_lut_swift = (
            "struct V {\n"
            "    var body: some View {\n"
            "        EmptyView()\n"
            "            .fileImporter(isPresented: $pickingReference, allowedContentTypes: [.jpeg, .png, .tiff, .heic, .heif]) { _ in }\n"
            "    }\n"
            "}\n"
        )
        self.assertTrue(
            REQUIRED_APPLE_REFERENCE_CONTENT_TYPES.issubset(parse_apple_lut_reference_content_types(valid_lut_swift))
        )
        mutated_lut_swift = valid_lut_swift.replace(", .heic", "")
        self.assertFalse(
            REQUIRED_APPLE_REFERENCE_CONTENT_TYPES.issubset(parse_apple_lut_reference_content_types(mutated_lut_swift))
        )

        valid_lut_cs = (
            'class D { void M() { Btn("选择参考图", "look.compatibility.reference", () => {\n'
            '    var picker = new OpenFileDialog { Title = Loc.Text("选择参考图"), '
            'Filter = Loc.Text("照片|") + string.Join(\';\', PhotoInput.RasterExtensions.Select(x => "*." + x)) };\n'
            "}); } }\n"
        )
        self.assertEqual(check_windows_lut_reference_picker(valid_lut_cs), [])
        mutated_lut_cs = (
            'class D { void M() { Btn("选择参考图", "look.compatibility.reference", () => {\n'
            '    var picker = new OpenFileDialog { Title = Loc.Text("选择参考图"), '
            'Filter = Loc.Text("照片|") + "*.jpg;*.jpeg;*.png;*.tif;*.tiff" };\n'
            "}); } }\n"
        )
        cs_violations = check_windows_lut_reference_picker(mutated_lut_cs)
        self.assertNotEqual(cs_violations, [])

        valid_hdr_swift = (
            "struct HDRSourceInfo {\n"
            "    static func probe(_ url: URL, onSDRFallback: () -> Void = {}) throws -> HDRSourceInfo? {\n"
            '        guard ["jpg", "jpeg", "heic", "heif", "hif"].contains(url.pathExtension.lowercased()) else { return nil }\n'
            "        return nil\n"
            "    }\n"
            "}\n"
        )
        self.assertEqual(parse_apple_hdr_source_extensions(valid_hdr_swift), CANONICAL_GAIN_MAP_HDR_EXTENSIONS)
        mutated_hdr_swift = valid_hdr_swift.replace(', "hif"', "")
        self.assertNotEqual(parse_apple_hdr_source_extensions(mutated_hdr_swift), CANONICAL_GAIN_MAP_HDR_EXTENSIONS)

        store_text = read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/photo/SystemPhotoStore.kt")
        self.assertNotEqual(
            check_android_system_photo_store_retention(store_text.replace("|tif|name)", "|name)")),
            [],
        )
        lut_kt = read_repo_text("RawLabAndroid/app/src/main/java/com/rawlab/android/editor/ui/LUTCompatibilityDialog.kt")
        self.assertNotEqual(
            check_android_lut_reference_picker(lut_kt.replace('arrayOf("*/*")', 'arrayOf("image/jpeg", "image/png")')),
            [],
        )
        diag_cpp = read_repo_text("lutools/src/domain/store/diagnostics.cpp")
        allowed_mut, _ = parse_core_diagnostics_extensions(diag_cpp.replace('"hif",', ""))
        self.assertNotEqual(allowed_mut, CANONICAL_PHOTO_EXTENSIONS)


if __name__ == "__main__":
    unittest.main()
