"""D3D11 backends in lutools allocate GPU memory only through gpu/d3d11_allocator.cpp (#933).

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
ALLOCATOR = "lutools/src/gpu/d3d11_allocator.cpp"
# RawLab Analog is a separate static library behind a C ABI (lutools/src/analog, own include roots).
# Its D3D11 textures are declared in gpu/stage_footprint.h (AnalogEngine) but not yet routed (#933 G1).
NOT_YET_ROUTED = {
    "lutools/src/analog/gpu/d3d11_analog.cpp": "Analog engine module boundary",
}
ROUTED_BACKENDS = (
    "lutools/src/gpu/d3d11_photo.cpp",
    "lutools/src/gpu/d3d11_hdr.cpp",
    "lutools/src/gpu/d3d11_denoise.cpp",
)

DIRECT_CREATE_RE = re.compile(r"(?:->|\.)\s*Create(?:Buffer|Texture1D|Texture2D|Texture3D)\s*\(")


def direct_allocations(rel_path: str, text: str) -> list[str]:
    violations: list[str] = []
    for lineno, line in enumerate(text.splitlines(), start=1):
        code = line.split("//", 1)[0]
        if DIRECT_CREATE_RE.search(code):
            violations.append(f"{rel_path}:{lineno}: direct D3D11 allocation; use d3d11CreateBuffer/d3d11CreateTexture2D")
    return violations


def scan(root: Path) -> list[str]:
    violations: list[str] = []
    for path in sorted((root / "lutools/src").rglob("*")):
        if not path.is_file() or path.suffix not in SOURCE_SUFFIXES:
            continue
        rel = path.relative_to(root).as_posix()
        if rel == ALLOCATOR or rel in NOT_YET_ROUTED:
            continue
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
        )
        for sample in samples:
            self.assertTrue(direct_allocations("x.cpp", sample), sample)
        allowed = (
            "checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &buffer));",
            "// device->CreateBuffer(&desc) in a comment",
            "device->CreateShaderResourceView(buffer.Get(), &srv, &view);",
        )
        for sample in allowed:
            self.assertFalse(direct_allocations("x.cpp", sample), sample)


if __name__ == "__main__":
    unittest.main()
