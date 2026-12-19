"""D3D11 backends in lutools allocate GPU memory only through backends/gpu/common/d3d11_allocator.cpp (#933).

The allocator records every buffer and texture in a per-device ledger so the execution planner's
peak can be checked against what the backend really allocated. A direct ID3D11Device::Create*
call would bypass that ledger.
"""

from __future__ import annotations

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
LUTOOLS_SRC = ROOT / "lutools/src"
SOURCE_SUFFIXES = {".h", ".hpp", ".c", ".cc", ".cpp", ".mm"}
ALLOCATOR = "lutools/src/backends/gpu/common/d3d11_allocator.cpp"
NOT_YET_ROUTED: dict[str, str] = {}
EXTRA_ROUTED_FILES = (
    "RawLabWindows/Rendering/HDR/Native.cpp",
)
ROUTED_BACKENDS = (
    "lutools/src/backends/gpu/d3d11/d3d11_denoise.cpp",
    "lutools/src/backends/gpu/d3d11/d3d11_hdr_context.cpp",
    "lutools/src/backends/gpu/d3d11/d3d11_hdr_surface.cpp",
    "lutools/src/backends/gpu/d3d11/d3d11_photo_context.cpp",
    "lutools/src/backends/gpu/d3d11/d3d11_photo_dispatch.cpp",
    "lutools/src/backends/gpu/d3d11/d3d11_photo_surface.cpp",
    "lutools/src/analog/gpu/d3d11_analog.cpp",
    "RawLabWindows/Rendering/HDR/Native.cpp",
)

# Any reference to a D3D11 allocation method counts, not only "->Create...(" on one line: the method name
# may be split from its "(" by a newline, called through a member pointer, or be a newer interface's
# CreateTexture2D1/CreateTexture3D1.
DIRECT_CREATE_RE = re.compile(r"(?<![A-Za-z0-9_])Create(?:Buffer|Texture[123]D1?)\b")
_IDENT = re.compile(r"[A-Za-z0-9_]")


def _raw_string_start(text: str, quote: int) -> bool:
    """True when the '"' at `quote` opens a raw string literal (R, u8R, LR, uR, UR prefixes)."""
    if quote == 0 or text[quote - 1] != "R":
        return False
    start = quote - 1
    for prefix in ("u8", "L", "u", "U"):
        if text.startswith(prefix, start - len(prefix)):
            start -= len(prefix)
            break
    return start == 0 or not _IDENT.match(text[start - 1])


def code_only(text: str) -> str:
    """Blank out comments, string and character literals; keep newlines so offsets map to line numbers."""
    out: list[str] = []
    i, n = 0, len(text)

    def blank(segment: str) -> str:
        return "".join("\n" if ch == "\n" else " " for ch in segment)

    while i < n:
        ch = text[i]
        if text.startswith("//", i):
            end = text.find("\n", i)
            end = n if end < 0 else end
            out.append(blank(text[i:end]))
            i = end
        elif text.startswith("/*", i):
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            out.append(blank(text[i:end]))
            i = end
        elif ch == '"' and _raw_string_start(text, i):
            paren = text.find("(", i + 1)
            delimiter = text[i + 1:paren] if paren >= 0 else ""
            end = text.find(")" + delimiter + '"', paren + 1) if paren >= 0 else -1
            end = n if end < 0 else end + len(delimiter) + 2
            out.append(blank(text[i:end]))
            i = end
        elif ch == '"' or (ch == "'" and not (i > 0 and text[i - 1].isalnum())):
            # Ordinary string or character literal; a ' after a digit is a C++14 digit separator.
            j = i + 1
            while j < n and text[j] != ch and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            end = min(j + 1, n)
            out.append(blank(text[i:end]))
            i = end
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def direct_allocations(rel_path: str, text: str) -> list[str]:
    code = code_only(text)
    return [
        f"{rel_path}:{code.count(chr(10), 0, match.start()) + 1}: direct D3D11 allocation; "
        "use d3d11CreateBuffer/d3d11CreateTexture2D"
        for match in DIRECT_CREATE_RE.finditer(code)
    ]


def scan(root: Path) -> list[str]:
    violations: list[str] = []
    for path in sorted((root / "lutools/src").rglob("*")):
        if not path.is_file() or path.suffix not in SOURCE_SUFFIXES:
            continue
        rel = path.relative_to(root).as_posix()
        if rel == ALLOCATOR or rel in NOT_YET_ROUTED:
            continue
        violations.extend(direct_allocations(rel, path.read_text(encoding="utf-8", errors="replace")))
    for rel in EXTRA_ROUTED_FILES:
        path = root / rel
        if path.is_file():
            violations.extend(direct_allocations(rel, path.read_text(encoding="utf-8", errors="replace")))
    return violations


class D3D11VramAllocatorTests(unittest.TestCase):
    def test_backends_allocate_through_the_allocator(self) -> None:
        self.assertEqual(scan(ROOT), [])

    def test_routed_backends_use_the_allocator(self) -> None:
        for rel in ROUTED_BACKENDS:
            text = (ROOT / rel).read_text(encoding="utf-8")
            self.assertRegex(text, r"\bd3d11Create(?:Buffer|Texture2D)\(", rel)

    def test_exemptions_still_exist(self) -> None:
        # A stale exemption would silently widen the contract once the file is routed or moved.
        for rel in NOT_YET_ROUTED:
            text = (ROOT / rel).read_text(encoding="utf-8")
            self.assertTrue(direct_allocations(rel, text), f"{rel} no longer allocates directly; drop the exemption")

    def test_scanner_catches_direct_calls(self) -> None:
        samples = (
            "checked(device->CreateBuffer(&desc, nullptr, &buffer));",
            "dev->CreateTexture2D(&desc, nullptr, &tex)",
            "device.Get()->CreateTexture3D (&d, &init, &t);",
            "ctx.device->CreateBuffer(&desc, nullptr, &cb);",
            # Newer device interfaces.
            "device3->CreateTexture2D1(&desc1, nullptr, &tex);",
            "device3->CreateTexture3D1(&desc1, nullptr, &vol);",
            # The call split across lines.
            "checked(device->CreateBuffer\n    (&desc, nullptr, &buffer));",
            "checked(device->\n    CreateTexture2D(&desc, nullptr, &tex));",
            # A // inside a string literal does not start a comment.
            'log("see http://example"); device->CreateBuffer(&desc, nullptr, &buffer);',
            "const char* hlsl = R\"(// shader)\"; device->CreateBuffer(&desc, nullptr, &buffer);",
            "/* sized below */ device->CreateTexture2D(&desc, nullptr, &tex);",
            "constexpr int kBytes = 1'024; device->CreateBuffer(&desc, nullptr, &buffer);",
            "auto create = &ID3D11Device::CreateBuffer;",
        )
        for sample in samples:
            self.assertTrue(direct_allocations("x.cpp", sample), sample)
        allowed = (
            "checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &buffer));",
            "// device->CreateBuffer(&desc) in a comment",
            "/* device->CreateTexture2D(&desc)\n   spans lines */",
            "device->CreateShaderResourceView(buffer.Get(), &srv, &view);",
            'throw D3D11Failure("CreateBuffer failed");',
            "const char* hlsl = R\"hlsl(device->CreateBuffer(x); )\" still inside)hlsl\";",
        )
        for sample in allowed:
            self.assertFalse(direct_allocations("x.cpp", sample), sample)

    def test_reported_line_numbers(self) -> None:
        text = "// header\nint a;\nchecked(device->\n    CreateBuffer(&d, nullptr, &b));\n"
        self.assertEqual(direct_allocations("x.cpp", text), [
            "x.cpp:4: direct D3D11 allocation; use d3d11CreateBuffer/d3d11CreateTexture2D"])

    def test_texture3d_wrapper_is_used(self) -> None:
        allocator = (ROOT / ALLOCATOR).read_text(encoding="utf-8")
        analog = (ROOT / "lutools/src/analog/gpu/d3d11_analog.cpp").read_text(encoding="utf-8")
        self.assertRegex(allocator, r"\bd3d11CreateTexture3D\(")
        self.assertRegex(analog, r"\bd3d11CreateTexture3D\(")


if __name__ == "__main__":
    unittest.main()
