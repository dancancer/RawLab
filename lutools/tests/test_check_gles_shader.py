#!/usr/bin/env python3
"""Unit tests for the GLES shader inventory scan in lutools/tests/check_gles_shader.py (#958)."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest import mock


LUTOOLS_DIR = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("check_gles_shader", Path(__file__).with_name("check_gles_shader.py"))
check_gles_shader = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(check_gles_shader)


def _write_sources(root: Path, files: dict[str, str]) -> None:
    for relative, content in files.items():
        path = root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")


class GlesShaderInventoryTests(unittest.TestCase):
    def _run_inventory(
        self,
        files: dict[str, str],
        programs: dict[str, tuple[str, str, str | None]],
        *,
        shader_source_helpers: dict[str, str] | None = None,
        variable_calls: dict[str, str] | None = None,
        shared_preambles: dict[str, str] | None = None,
        cpp_literal_programs: dict[str, tuple[str, str, str]] | None = None,
        filter_programs: dict[str, tuple[str, str]] | None = None,
    ) -> tuple[list[str], int, int]:
        with tempfile.TemporaryDirectory(prefix="rawlab-gles-inv-test-") as directory:
            root = Path(directory)
            _write_sources(root, files)
            with mock.patch.object(check_gles_shader, "SHADER_SOURCE_HELPERS", shader_source_helpers or {}), \
                    mock.patch.object(check_gles_shader, "VARIABLE_CALLS", variable_calls or {}), \
                    mock.patch.object(check_gles_shader, "SHARED_PREAMBLES", shared_preambles or {}), \
                    mock.patch.object(check_gles_shader, "CPP_LITERAL_PROGRAMS", cpp_literal_programs or {}), \
                    mock.patch.object(check_gles_shader, "FILTER_PROGRAMS", filter_programs or {}):
                return check_gles_shader.check_inventory(root, programs)

    # --- Item 1: Allowlist match count ---

    def test_variable_calls_allowlist_rejects_duplicate_wrapper_with_same_call_text(self) -> None:
        base_source = (
            'const char* kDemoShader = R"glsl(#version 310 es\n'
            'void main() {}\n'
            ')glsl";\n'
            'GLuint makeProgram(const char* label, const std::string& sourceText) {\n'
            '    return compileAndLinkComputeProgramCached(label, sourceText.c_str(), nullptr, nullptr);\n'
            '}\n'
            'void init() {\n'
            '    makeProgram("demo", kDemoShader);\n'
            '}\n'
        )
        allowlist = {
            'src/backends/gpu/gles/gles_photo_context.cpp: compileAndLinkComputeProgramCached(label, sourceText.c_str())':
                'body of makeProgram(), whose call sites are inventoried',
        }
        programs = {"demo": ("#version 310 es\nvoid main() {}\n", "comp", "kDemoShader")}

        errors, call_sites, version_sources = self._run_inventory(
            {"src/backends/gpu/gles/gles_photo_context.cpp": base_source},
            programs,
            variable_calls=allowlist,
        )
        self.assertEqual(errors, [])
        self.assertEqual(call_sites, 2)
        self.assertEqual(version_sources, 1)

        # Adding a second wrapper with the same call text must not silently reuse the allowlist entry.
        duplicate_wrapper = (
            base_source
            + 'GLuint makePreludeProgram(const char* label, const std::string& sourceText) {\n'
            + '    return compileAndLinkComputeProgramCached(label, sourceText.c_str(), nullptr, nullptr);\n'
            + '}\n'
        )
        errors, _, _ = self._run_inventory(
            {"src/backends/gpu/gles/gles_photo_context.cpp": duplicate_wrapper},
            programs,
            variable_calls=allowlist,
        )
        self.assertEqual(len(errors), 1)
        self.assertIn("VARIABLE_CALLS entry matched 2 times (expected 1)", errors[0])
        self.assertIn("src/backends/gpu/gles/gles_photo_context.cpp:5", errors[0])
        self.assertIn("src/backends/gpu/gles/gles_photo_context.cpp:11", errors[0])

    def test_variable_calls_allowlist_rejects_duplicate_literal_label_call(self) -> None:
        source = (
            'const char* kFilterPrefix = R"glsl(#version 310 es\n'
            'void main() {}\n'
            ')glsl";\n'
            'void initFilter(const std::string& source) {\n'
            '    makeProgram("photo_filter", source);\n'
            '}\n'
            'void initExtra(const std::string& source) {\n'
            '    makeProgram("photo_filter", source);\n'
            '}\n'
        )
        errors, _, _ = self._run_inventory(
            {"src/backends/gpu/gles/gles_photo_context.cpp": source},
            {"photo_filter": ("#version 310 es\nvoid main() {}\n", "comp", None)},
            variable_calls={'src/backends/gpu/gles/gles_photo_context.cpp: makeProgram("photo_filter", source)': "filter"},
            filter_programs={"photo_filter": ("src/backends/gpu/gles/gles_photo_context.cpp", "kFilterPrefix")},
        )
        self.assertEqual(len(errors), 1)
        self.assertIn("VARIABLE_CALLS entry matched 2 times (expected 1)", errors[0])
        self.assertIn("src/backends/gpu/gles/gles_photo_context.cpp:5", errors[0])
        self.assertIn("src/backends/gpu/gles/gles_photo_context.cpp:8", errors[0])

    def test_shared_preambles_allowlist_rejects_duplicate_owner(self) -> None:
        source = (
            'void a() {\n'
            '    static const char* kCommon = R"glsl(#version 310 es\n'
            '    void main() {}\n'
            '    )glsl";\n'
            '}\n'
            'void b() {\n'
            '    static const char* kCommon = R"glsl(#version 310 es\n'
            '    void main() {}\n'
            '    )glsl";\n'
            '}\n'
        )
        errors, _, _ = self._run_inventory(
            {"src/backends/gpu/gles/gles_eaw_shader.h": source},
            {},
            shared_preambles={"src/backends/gpu/gles/gles_eaw_shader.h: kCommon": "shared preamble"},
        )
        self.assertEqual(len(errors), 1)
        self.assertIn("SHARED_PREAMBLES entry matched 2 times (expected 1)", errors[0])
        self.assertIn("src/backends/gpu/gles/gles_eaw_shader.h:2", errors[0])
        self.assertIn("src/backends/gpu/gles/gles_eaw_shader.h:7", errors[0])

    def test_stale_allowlist_entry_still_fails(self) -> None:
        source = (
            'const char* kDemoShader = R"glsl(#version 310 es\n'
            'void main() {}\n'
            ')glsl";\n'
            'void init() { makeProgram("demo", kDemoShader); }\n'
        )
        errors, _, _ = self._run_inventory(
            {"src/backends/gpu/gles/gles_photo_context.cpp": source},
            {"demo": ("#version 310 es\nvoid main() {}\n", "comp", "kDemoShader")},
            variable_calls={'src/backends/gpu/gles/gles_photo_context.cpp: makeProgram("missing", source)': "stale"},
        )
        self.assertEqual(errors, ['stale VARIABLE_CALLS entry: src/backends/gpu/gles/gles_photo_context.cpp: makeProgram("missing", source)'])

    # --- Item 2: Function-returned #version sources ---

    def test_function_returned_version_source_matches_expression_key(self) -> None:
        header = (
            'inline std::string glesStandaloneShaderSource() {\n'
            '    return std::string(R"glsl(#version 310 es\n'
            'layout(local_size_x = 64) in;\n'
            'void main() {}\n'
            ')glsl");\n'
            '}\n'
            'inline std::string glesParameterizedShaderSource(int mode) noexcept {\n'
            '    return R"glsl(#version 310 es\n'
            'layout(local_size_x = 64) in;\n'
            'void main() {}\n'
            ')glsl";\n'
            '}\n'
        )
        runner = (
            'void init(int mode) {\n'
            '    compileProgram("standalone", glesStandaloneShaderSource());\n'
            '    compileProgram("parameterized", glesParameterizedShaderSource(mode));\n'
            '}\n'
        )
        programs = {
            "standalone": (
                "#version 310 es\nvoid main() {}\n",
                "comp",
                check_gles_shader.expression_key("glesStandaloneShaderSource()"),
            ),
            "parameterized": (
                "#version 310 es\nvoid main() {}\n",
                "comp",
                check_gles_shader.expression_key("glesParameterizedShaderSource(0)"),
            ),
        }
        errors, call_sites, version_sources = self._run_inventory(
            {"src/backends/gpu/gles/func_shader.h": header, "src/backends/gpu/gles/func_runner.cpp": runner},
            programs,
        )
        self.assertEqual(errors, [])
        self.assertEqual(call_sites, 2)
        self.assertEqual(version_sources, 2)

    def test_unregistered_function_returned_version_source_still_fails(self) -> None:
        header = (
            'inline std::string glesUncheckedShaderSource() {\n'
            '    return R"glsl(#version 310 es\n'
            'void main() {}\n'
            ')glsl";\n'
            '}\n'
        )
        errors, _, version_sources = self._run_inventory({"src/backends/gpu/gles/unchecked.h": header}, {})
        self.assertEqual(version_sources, 1)
        self.assertEqual(
            errors,
            ["src/backends/gpu/gles/unchecked.h:2: GLES source glesUncheckedShaderSource() is not compiled by this check"],
        )

    def test_constant_does_not_collide_with_same_named_function_origin(self) -> None:
        source = (
            'const char* glesMyShader = R"glsl(#version 310 es\n'
            'void main() {}\n'
            ')glsl";\n'
            'void init() { compileProgram("prog", glesMyShader()); }\n'
        )
        errors, _, _ = self._run_inventory(
            {"src/backends/gpu/gles/collide.cpp": source},
            {"prog": ("#version 310 es\nvoid main() {}\n", "comp", "glesMyShader()")},
        )
        self.assertEqual(
            errors,
            ["src/backends/gpu/gles/collide.cpp:1: GLES source glesMyShader is not compiled by this check"],
        )

    def test_control_flow_return_is_not_treated_as_function_owner(self) -> None:
        source = (
            'inline std::string glesBranch(bool fast) {\n'
            '    if (fast) { return R"glsl(#version 310 es\n'
            'void main() {}\n'
            ')glsl"; }\n'
            '}\n'
        )
        errors, _, _ = self._run_inventory({"src/backends/gpu/gles/branch.h": source}, {})
        self.assertEqual(
            errors,
            ["src/backends/gpu/gles/branch.h:2: cannot tell which constant or function owns this #version source"],
        )

    # --- Item 3: Comments and string literals ---

    def test_comments_and_string_literals_do_not_trigger_false_positives(self) -> None:
        base = (
            'const char* kRawShader = R"glsl(#version 310 es\n'
            '// GLSL comment mentioning #version 310 es and makeProgram()\n'
            'void main() {}\n'
            ')glsl";\n'
            'const char* kEscapedShader =\n'
            '    "#version 310 es\\n"\n'
            '    "void main() {}\\n";\n'
        )
        programs = {
            "raw_prog": ("#version 310 es\nvoid main() {}\n", "comp", "kRawShader"),
            "escaped_prog": ("#version 310 es\nvoid main() {}\n", "comp", "kEscapedShader"),
        }
        cases = [
            (
                "line_comment_call",
                '// makeProgram() builds the shader\n'
                'void init() {\n'
                '    makeProgram("raw_prog", kRawShader);\n'
                '    compileProgram("escaped_prog", kEscapedShader);\n'
                '}\n',
            ),
            (
                "block_comment_call_and_gl_helper",
                '/* compileProgram("fake", kFake); glShaderSource(s, 1, &p, nullptr); */\n'
                'void init() {\n'
                '    makeProgram("raw_prog", kRawShader);\n'
                '    compileProgram("escaped_prog", kEscapedShader);\n'
                '}\n',
            ),
            (
                "string_literal_call",
                'void init() {\n'
                '    const char* err = "compileProgram() failed";\n'
                '    const char* err2 = "makeProgram(\\"bad\\", x) and glCreateShaderProgramv()";\n'
                '    const char* rawDoc = R"makeProgram(compileProgram() doc)makeProgram";\n'
                '    makeProgram("raw_prog", kRawShader);\n'
                '    compileProgram("escaped_prog", kEscapedShader);\n'
                '}\n',
            ),
            (
                "block_comment_inside_call",
                'void init() {\n'
                '    makeProgram(/* static */ "raw_prog", /* shader */ kRawShader);\n'
                '    compileProgram /* note */ ("escaped_prog", kEscapedShader);\n'
                '}\n',
            ),
            (
                "version_in_comments_and_diagnostic_strings",
                '// #version 310 es\n'
                '/*\n'
                ' * Targets #version 310 es\n'
                ' */\n'
                'void init() {\n'
                '    const char* err = "shader missing #version 310 es";\n'
                '    const char* probe = "#version 310 es";\n'
                '    const char* msg = "#version 310 es required\\n";\n'
                '    makeProgram("raw_prog", kRawShader);\n'
                '    compileProgram("escaped_prog", kEscapedShader);\n'
                '}\n',
            ),
            (
                "digit_separators_and_apostrophe_in_comment",
                '// don\'t break lexing on apostrophes or digit separators\n'
                'constexpr unsigned long long kLimit = 4\'000\'000;\n'
                'constexpr unsigned int kHalf = 1\'000;\n'
                'constexpr char kQuote = \'"\';\n'
                'void init() {\n'
                '    makeProgram("raw_prog", kRawShader);\n'
                '    compileProgram("escaped_prog", kEscapedShader);\n'
                '}\n',
            ),
        ]
        for name, snippet in cases:
            with self.subTest(case=name):
                errors, call_sites, version_sources = self._run_inventory(
                    {"src/backends/gpu/gles/clean.cpp": base + snippet},
                    programs,
                )
                self.assertEqual(errors, [])
                self.assertEqual(call_sites, 2)
                self.assertEqual(version_sources, 2)

    def test_line_numbers_preserved_after_multiline_comments_and_strings(self) -> None:
        source = (
            '/* line 1\n'                                               # line 1
            ' * line 2: #version 310 es\n'                              # line 2
            ' * line 3: makeProgram("ignored", kIgnored);\n'            # line 3
            ' */\n'                                                     # line 4
            'const char* kDoc = R"doc(\n'                               # line 5
            'compileProgram() inside raw string\n'                      # line 6
            ')doc";\n'                                                  # line 7
            '// don\'t drop line numbers\n'                             # line 8
            'void init() {\n'                                           # line 9
            '    makeProgram("unchecked_prog", kUnchecked);\n'          # line 10
            '}\n'                                                       # line 11
            'const char* kUncheckedRaw = R"glsl(#version 310 es\n'      # line 12
            'void main() {}\n'                                          # line 13
            ')glsl";\n'                                                 # line 14
            'const char* kUncheckedEscaped =\n'                         # line 15
            '    "#version 310 es\\n"\n'                                # line 16
            '    "void main() {}\\n";\n'                                # line 17
        )
        errors, call_sites, version_sources = self._run_inventory(
            {"src/backends/gpu/gles/lines.cpp": source},
            {},
        )
        self.assertEqual(call_sites, 1)
        self.assertEqual(version_sources, 2)
        self.assertEqual(
            errors,
            [
                "src/backends/gpu/gles/lines.cpp:10: makeProgram() compiles GLES program 'unchecked_prog', which this check skips",
                "src/backends/gpu/gles/lines.cpp:12: GLES source kUncheckedRaw is not compiled by this check",
                "src/backends/gpu/gles/lines.cpp:16: GLES source kUncheckedEscaped is not compiled by this check",
            ],
        )

    def test_string_array_in_separate_header_and_commented_enclosing_helper(self) -> None:
        names_header = (
            '// const char* kStageNames[] = {"commented_out"};\n'
            'inline constexpr const char* kStageNames[] = {\n'
            '    /* stage 0 */ "stage_a",\n'
            '    "stage_b",\n'
            '};\n'
        )
        shader_header = (
            'inline std::string stagePreamble(/* comment */) {\n'
            '    // returns shared preamble\n'
            '    return std::string(R"glsl(#version 310 es\n'
            'void main() {}\n'
            ')glsl");\n'
            '}\n'
        )
        runner = (
            'GLuint compileComputeProgram(const char* src) {\n'
            '    // GLuint fakeHelper(const char* src) {\n'
            '    glShaderSource(sh, 1, &src, nullptr);\n'
            '    return 0;\n'
            '}\n'
            'void init(int stage) {\n'
            '    makeProgram(kStageNames[stage], stageShader(stage));\n'
            '}\n'
        )
        programs = {
            "stage_a": ("#version 310 es\nvoid main() {}\n", "comp", "stageShader()"),
            "stage_b": ("#version 310 es\nvoid main() {}\n", "comp", "stageShader()"),
        }
        errors, call_sites, version_sources = self._run_inventory(
            {
                "src/backends/gpu/gles/stage_names.h": names_header,
                "src/backends/gpu/gles/stage_shader.h": shader_header,
                "src/backends/gpu/gles/stage_runner.cpp": runner,
            },
            programs,
            shader_source_helpers={"src/backends/gpu/gles/stage_runner.cpp": "compileComputeProgram"},
            shared_preambles={"src/backends/gpu/gles/stage_shader.h: stagePreamble()": "stage preamble"},
        )
        self.assertEqual(errors, [])
        self.assertEqual(call_sites, 1)
        self.assertEqual(version_sources, 1)

    def test_scan_cpp_preserves_lengths_and_newlines_across_gles_sources(self) -> None:
        gles_files = sorted((LUTOOLS_DIR / "src").rglob("gles_*"))
        self.assertGreater(len(gles_files), 0)
        for path in gles_files:
            if path.suffix not in check_gles_shader.SOURCE_SUFFIXES or not path.is_file():
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            no_comments, masked, _ = check_gles_shader.scan_cpp(text)
            self.assertEqual(len(no_comments), len(text), path.name)
            self.assertEqual(len(masked), len(text), path.name)
            self.assertEqual(no_comments.count("\n"), text.count("\n"), path.name)
            self.assertEqual(masked.count("\n"), text.count("\n"), path.name)


if __name__ == "__main__":
    unittest.main()
