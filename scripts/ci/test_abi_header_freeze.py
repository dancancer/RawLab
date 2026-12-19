"""Enforce public C ABI header freeze and AI-denoise hardware-GPU-only rejection."""

from __future__ import annotations

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
INCLUDE_DIR = ROOT / "lutools/include"
FFI_DIR = INCLUDE_DIR / "sony2fuji/ffi"
PIPELINE_AI_CPP = ROOT / "lutools/src/pipeline/sdr/pipeline_ai.cpp"

# Legacy sticky setters + runtime setters currently declared in lutools/include/sony2fuji/ffi/.
# Adding new edit-state sticky setters is forbidden: route new render parameters through CanonicalEditRecipe JSON.
FROZEN_SESSION_SETTERS = frozenset({
    "sony2fuji_session_set_ai_denoise",
    "sony2fuji_session_set_ai_denoise_blend",
    "sony2fuji_session_set_ai_device",
    "sony2fuji_session_set_atmosphere",
    "sony2fuji_session_set_cancellation_callback",
    "sony2fuji_session_set_chroma_denoise",
    "sony2fuji_session_set_color_grading",
    "sony2fuji_session_set_color_grading_v2",
    "sony2fuji_session_set_display_lens_metadata",
    "sony2fuji_session_set_geometry",
    "sony2fuji_session_set_gpu_config",
    "sony2fuji_session_set_hdr_progress_callback",
    "sony2fuji_session_set_hsl",
    "sony2fuji_session_set_interactive_preview",
    "sony2fuji_session_set_lens_correction",
    "sony2fuji_session_set_lens_correction_v2",
    "sony2fuji_session_set_lens_database",
    "sony2fuji_session_set_perspective",
    "sony2fuji_session_set_photo_effects",
    "sony2fuji_session_set_processing_version",
    "sony2fuji_session_set_raw_exposure_mode",
    "sony2fuji_session_set_raw_noise_reduction",
    "sony2fuji_session_set_tone_controls",
    "sony2fuji_session_set_tone_curve",
    "sony2fuji_session_set_tone_curves",
    "sony2fuji_session_set_tone_curves_v2",
    "sony2fuji_session_set_viewport_preview",
    "sony2fuji_session_set_viewport_roi",
    "sony2fuji_session_set_wavelet_denoise",
    "sony2fuji_session_set_x3f_mode",
})

MAX_FROZEN_HDR_REQUEST_VERSION = 9
HDR_REQUEST_VER_RE = re.compile(r"\bsony2fuji_hdr_request_v(\d+)\b")
SETTER_DECL_RE = re.compile(r"\b(sony2fuji_session_set_[A-Za-z0-9_]+)\s*\(")
_AI_ENABLED_EXPR = r"config\.enabled"
_AI_CPU_EQ_EXPR = (
    r"(?:config\.backend\s*==\s*AiBackendPreference::Cpu"
    r"|AiBackendPreference::Cpu\s*==\s*config\.backend)"
)
AI_CPU_REJECT_RE = re.compile(
    rf"\bif\s*\(\s*(?:{_AI_ENABLED_EXPR}\s*&&\s*{_AI_CPU_EQ_EXPR}|{_AI_CPU_EQ_EXPR}\s*&&\s*{_AI_ENABLED_EXPR})\s*\)\s*"
    r"(?:\{\s*return\s+RenderStatus::Unsupported\s*;\s*\}|return\s+RenderStatus::Unsupported\s*;)",
    re.S,
)


def strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*[\s\S]*?\*/", "", text)
    return re.sub(r"//.*", "", text)


def find_header_freeze_violations(rel_path: str, header_text: str) -> list[str]:
    cleaned = strip_c_comments(header_text)
    violations: list[str] = []
    for match in HDR_REQUEST_VER_RE.finditer(cleaned):
        version = int(match.group(1))
        if version > MAX_FROZEN_HDR_REQUEST_VERSION:
            violations.append(
                f"{rel_path}: forbidden nested struct `{match.group(0)}` (v1..v{MAX_FROZEN_HDR_REQUEST_VERSION} frozen; use CanonicalEditRecipe JSON)"
            )
    for match in SETTER_DECL_RE.finditer(cleaned):
        symbol = match.group(1)
        if symbol not in FROZEN_SESSION_SETTERS:
            violations.append(
                f"{rel_path}: unapproved new sticky setter `{symbol}` (frozen; route edit params via CanonicalEditRecipe JSON)"
            )
    return sorted(set(violations))


def has_ai_cpu_rejection(cpp_text: str) -> bool:
    return AI_CPU_REJECT_RE.search(strip_c_comments(cpp_text)) is not None


class AbiHeaderFreezeTests(unittest.TestCase):
    def test_public_headers_do_not_add_hdr_request_v10_or_new_sticky_setters(self) -> None:
        headers = sorted(INCLUDE_DIR.rglob("*.h"))
        self.assertGreaterEqual(len(headers), 5)
        violations: list[str] = []
        for path in headers:
            rel = path.relative_to(ROOT).as_posix()
            violations.extend(find_header_freeze_violations(rel, path.read_text(encoding="utf-8")))
        self.assertEqual(violations, [], "\n".join(violations))

    def test_ai_denoise_explicitly_rejects_enabled_cpu_backend(self) -> None:
        c_header = (FFI_DIR / "sony2fuji_c.h").read_text(encoding="utf-8")
        self.assertRegex(c_header, r"\bSONY2FUJI_AI_CPU\s*=\s*0\b")
        pipeline_ai = PIPELINE_AI_CPP.read_text(encoding="utf-8")
        self.assertTrue(
            has_ai_cpu_rejection(pipeline_ai),
            "pipeline_ai.cpp must reject enabled AiBackendPreference::Cpu with RenderStatus::Unsupported",
        )

    def test_negative_detectors_catch_hdr_v10_new_setter_and_missing_ai_guard(self) -> None:
        v10 = find_header_freeze_violations("hdr.h", "typedef struct sony2fuji_hdr_request_v10 { int x; } sony2fuji_hdr_request_v10;")
        self.assertEqual(len(v10), 1)
        self.assertIn("sony2fuji_hdr_request_v10", v10[0])

        new_setter = find_header_freeze_violations(
            "c.h",
            "sony2fuji_status sony2fuji_session_set_new_magic(sony2fuji_session* s, float v);",
        )
        self.assertEqual(len(new_setter), 1)
        self.assertIn("sony2fuji_session_set_new_magic", new_setter[0])

        # Comments mentioning hypothetical v10 stay ignored.
        comment_only = find_header_freeze_violations("c.h", "// Do not add sony2fuji_hdr_request_v10\n")
        self.assertEqual(comment_only, [])

        self.assertTrue(
            has_ai_cpu_rejection(
                "if (AiBackendPreference::Cpu == config.backend &&\n    config.enabled)\n    return RenderStatus::Unsupported;\n"
            )
        )
        self.assertFalse(has_ai_cpu_rejection("if (config.enabled) { return RenderStatus::Ok; }"))


if __name__ == "__main__":
    unittest.main()
