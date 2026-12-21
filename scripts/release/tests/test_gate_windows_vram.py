"""Regression contracts and PowerShell 5.1 hygiene checks for Windows 8 GB gate follow-ups (#937)."""

from __future__ import annotations

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[3]
GATE_SCRIPT = ROOT / "scripts/release/gate-windows-vram.ps1"
SMOKE_SCRIPT = ROOT / "scripts/release/smoke-windows-gpu.ps1"
BUILD_SCRIPT = ROOT / "RawLabWindows/build.ps1"
BUILD_CHECKS = ROOT / "RawLabWindows/tests/BuildScriptChecks.ps1"
GATE_HOST_CPP = ROOT / "RawLabWindows/tests/native/vram_gate_host.cpp"
SIMULATED_VRAM_H = ROOT / "lutools/src/base/simulated_vram.h"

CHECKED_PS1_SCRIPTS = (BUILD_SCRIPT, GATE_SCRIPT, SMOKE_SCRIPT, BUILD_CHECKS)


def strip_ps_non_code(source: str) -> str:
    """Return executable PowerShell text with comments, strings, and here-strings blanked out.

    This preserves line structure so PowerShell 7-only operator checks and bracket balance checks
    do not trip on embedded C# code inside @'...'@ here-strings or prose inside <# ... #> comments.
    """
    out: list[str] = []
    i = 0
    n = len(source)
    while i < n:
        ch = source[i]
        if ch == "<" and i + 1 < n and source[i + 1] == "#":
            end = source.find("#>", i + 2)
            if end == -1:
                raise AssertionError("Unterminated PowerShell block comment <# ... #>")
            out.append("\n" * source[i : end + 2].count("\n"))
            i = end + 2
            continue
        if ch == "#":
            end = source.find("\n", i)
            if end == -1:
                break
            out.append("\n")
            i = end + 1
            continue
        if ch == "@" and i + 1 < n and source[i + 1] in ("'", '"'):
            quote = source[i + 1]
            line_end = source.find("\n", i + 2)
            if line_end != -1 and source[i + 2 : line_end].strip() == "":
                marker = "\n" + quote + "@"
                end = source.find(marker, line_end)
                if end == -1:
                    raise AssertionError(f"Unterminated PowerShell here-string @{quote}")
                span = source[i : end + len(marker)]
                out.append(" " + "\n" * span.count("\n"))
                i = end + len(marker)
                continue
        if ch == "'":
            i += 1
            newlines = 0
            while i < n:
                if source[i] == "'":
                    if i + 1 < n and source[i + 1] == "'":
                        i += 2
                        continue
                    i += 1
                    break
                if source[i] == "\n":
                    newlines += 1
                i += 1
            out.append("''" + "\n" * newlines)
            continue
        if ch == '"':
            i += 1
            newlines = 0
            while i < n:
                if source[i] == "`" and i + 1 < n:
                    if source[i + 1] == "\n":
                        newlines += 1
                    i += 2
                    continue
                if source[i] == '"':
                    if i + 1 < n and source[i + 1] == '"':
                        i += 2
                        continue
                    i += 1
                    break
                if source[i] == "\n":
                    newlines += 1
                i += 1
            out.append('""' + "\n" * newlines)
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def find_ps7_only_operators(source: str) -> list[tuple[int, str]]:
    """Detect PowerShell 7-only operators (? :, ??, ??=, &&, ||) in executable PowerShell code."""
    code = strip_ps_non_code(source)
    hits: list[tuple[int, str]] = []
    patterns = (
        ("null-coalesce", re.compile(r"\?\?=|\?\?")),
        ("pipeline-chain", re.compile(r"&&|\|\|")),
        ("ternary", re.compile(r"(?:^|[\s\)\w\]])\s+\?\s+[^=\r\n]+?\s+:\s+")),
    )
    for lineno, line in enumerate(code.splitlines(), start=1):
        for kind, pat in patterns:
            if pat.search(line):
                hits.append((lineno, f"{kind}: {line.strip()}"))
    return hits


def check_balanced_delimiters(source: str) -> list[str]:
    """Verify (), {}, and [] are balanced in executable PowerShell code."""
    code = strip_ps_non_code(source)
    pairs = {")": "(", "}": "{", "]": "["}
    stack: list[tuple[str, int]] = []
    errors: list[str] = []
    lineno = 1
    for ch in code:
        if ch == "\n":
            lineno += 1
        elif ch in "({[":
            stack.append((ch, lineno))
        elif ch in pairs:
            if not stack or stack[-1][0] != pairs[ch]:
                errors.append(f"line {lineno}: unmatched closing '{ch}'")
            else:
                stack.pop()
    for ch, line in stack:
        errors.append(f"line {line}: unclosed '{ch}'")
    return errors


def extract_ps_block(source: str, header: str) -> str:
    """Extract a braced PowerShell block following `header` using string-aware balanced braces."""
    idx = source.find(header)
    if idx == -1:
        raise AssertionError(f"Block header not found: {header}")
    brace = source.find("{", idx + len(header))
    if brace == -1:
        raise AssertionError(f"Opening brace not found after {header}")
    depth = 0
    i = brace
    in_single = False
    in_double = False
    while i < len(source):
        ch = source[i]
        if in_single:
            if ch == "'":
                if i + 1 < len(source) and source[i + 1] == "'":
                    i += 2
                    continue
                in_single = False
        elif in_double:
            if ch == "`" and i + 1 < len(source):
                i += 2
                continue
            if ch == '"':
                in_double = False
        else:
            if ch == "'":
                in_single = True
            elif ch == '"':
                in_double = True
            elif ch == "#":
                nl = source.find("\n", i)
                if nl == -1:
                    break
                i = nl
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return source[idx : i + 1]
        i += 1
    raise AssertionError(f"Unclosed block after {header}")


def extract_ps_function(source: str, name: str) -> str:
    """Extract a top-level PowerShell function body by balanced braces."""
    match = re.search(rf"(?m)^function\s+{re.escape(name)}\b[^{{]*\{{", source)
    if not match:
        raise AssertionError(f"Function {name} not found")
    start = match.start()
    depth = 0
    i = match.end() - 1
    in_single = False
    in_double = False
    while i < len(source):
        ch = source[i]
        if in_single:
            if ch == "'":
                if i + 1 < len(source) and source[i + 1] == "'":
                    i += 2
                    continue
                in_single = False
        elif in_double:
            if ch == "`" and i + 1 < len(source):
                i += 2
                continue
            if ch == '"':
                in_double = False
        else:
            if ch == "'":
                in_single = True
            elif ch == '"':
                in_double = True
            elif ch == "#":
                nl = source.find("\n", i)
                if nl == -1:
                    break
                i = nl
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return source[start : i + 1]
        i += 1
    raise AssertionError(f"Unclosed function {name}")


class PowerShell51CompatibilityTests(unittest.TestCase):
    def test_checked_windows_scripts_are_pure_ascii_lf_without_bom(self) -> None:
        for path in CHECKED_PS1_SCRIPTS:
            with self.subTest(script=path.name):
                raw = path.read_bytes()
                self.assertFalse(raw.startswith(b"\xef\xbb\xbf"), f"{path.name} must not have a UTF-8 BOM")
                self.assertNotIn(b"\r\n", raw, f"{path.name} must keep LF line endings")
                non_ascii = [idx for idx, b in enumerate(raw) if b > 127]
                self.assertEqual(non_ascii, [], f"{path.name} contains non-ASCII byte(s) at {non_ascii[:5]}")

    def test_checked_windows_scripts_have_no_ps7_only_syntax_and_balanced_delimiters(self) -> None:
        for path in CHECKED_PS1_SCRIPTS:
            with self.subTest(script=path.name):
                text = path.read_text(encoding="ascii")
                self.assertEqual(check_balanced_delimiters(text), [], f"{path.name} has unbalanced delimiters")
                self.assertEqual(find_ps7_only_operators(text), [], f"{path.name} contains PS 7-only syntax")

    def test_embedded_csharp_blocks_are_balanced_and_csharp5_compatible(self) -> None:
        for path in (GATE_SCRIPT, BUILD_CHECKS):
            text = path.read_text(encoding="ascii")
            for idx, match in enumerate(re.finditer(r"@'\n(.*?)\n'@", text, re.S)):
                block = match.group(1)
                if "public static class " not in block:
                    continue
                with self.subTest(script=path.name, block=idx):
                    stripped = re.sub(r"//[^\n]*", "", block)
                    stripped = re.sub(r'@"[^"]*"', '""', stripped)
                    stripped = re.sub(r'"(?:\\.|[^"\\])*"', '""', stripped)
                    self.assertEqual(stripped.count("{"), stripped.count("}"), f"{path.name} C# block #{idx} unbalanced braces")
                    self.assertEqual(stripped.count("("), stripped.count(")"), f"{path.name} C# block #{idx} unbalanced parens")
                    self.assertNotIn('$"', block, f"{path.name} C# block #{idx} uses C# 6 interpolated string")
                    self.assertNotIn("?.", stripped, f"{path.name} C# block #{idx} uses C# 6 null-conditional operator")
                    self.assertNotIn("nameof(", stripped, f"{path.name} C# block #{idx} uses C# 6 nameof")

    def test_ps7_syntax_detector_rejects_ternary_null_coalesce_and_chains_but_allows_csharp_herestrings(self) -> None:
        self.assertTrue(find_ps7_only_operators("$x = $true ? 1 : 2"))
        self.assertTrue(find_ps7_only_operators("$x = $a ?? $b"))
        self.assertTrue(find_ps7_only_operators("$x ??= 1"))
        self.assertTrue(find_ps7_only_operators("Write-Output 'a' && Write-Output 'b'"))
        self.assertTrue(find_ps7_only_operators("Write-Output 'a' || Write-Output 'b'"))
        csharp_herestring = (
            "Add-Type -TypeDefinition @'\n"
            "public static class Demo { public static int F(bool a, bool b) { return (a && b) || !a ? 1 : 2; } }\n"
            "'@\n"
            "# Comment mentioning ? :, ??, and && is fine.\n"
        )
        self.assertEqual(find_ps7_only_operators(csharp_herestring), [])


class GateWindowsVramFollowUpTests(unittest.TestCase):
    def setUp(self) -> None:
        self.gate = GATE_SCRIPT.read_text(encoding="ascii")
        self.checks = BUILD_CHECKS.read_text(encoding="ascii")

    def test_item1_build_script_checks_reparses_via_windows_powershell_51_on_core(self) -> None:
        fn = extract_ps_function(self.checks, "Assert-WindowsPowerShell51Parse")
        self.assertIn("$PSVersionTable.PSEdition -ne 'Core'", fn)
        self.assertIn("Win32NT", fn)
        self.assertIn("Invoke-WindowsPowerShell", fn)
        self.assertIn("-NoProfile", fn)
        self.assertIn("-NonInteractive", fn)
        self.assertIn("-Command", fn)
        self.assertIn("[System.Management.Automation.Language.Parser]::ParseFile", fn)
        self.assertIn("Desktop", fn)

        helper = extract_ps_function(self.checks, "Invoke-WindowsPowerShell")
        self.assertIn("powershell.exe", helper)
        self.assertIn("PSModulePath", helper)

        for script_var in ("$BuildScript", "$GateScript", "$SmokeScript", "$PSCommandPath"):
            self.assertRegex(
                self.checks,
                rf"Assert-WindowsPowerShell51Parse\s+{re.escape(script_var)}\b",
                f"BuildScriptChecks.ps1 must re-parse {script_var} through Windows PowerShell 5.1",
            )
        for operator in ("? 1 : 2", "?? 3", "&&"):
            self.assertIn(operator, self.checks)
        # Write-Error output from Windows PowerShell 5.1 wraps at 80/120 columns; summary checks must unwrap newlines.
        self.assertNotIn("$sKnown.Output.Contains(", self.checks)
        self.assertIn("2 gated run(s) failed (1 labelled with a known issue): 00-mask-k1-sim, 03-mask-g9m2-sim [#928]", self.checks)

    def test_item2_known_issue_928_requires_pixels_times_12_exceeding_simulated_resident_budget(self) -> None:
        cpp = SIMULATED_VRAM_H.read_text(encoding="utf-8")
        self.assertIn("vram) / 16u, floorBytes, size_t(1024) * 1024 * 1024", cpp)

        budget_fn = extract_ps_function(self.gate, "Get-SimulatedResidentBudget")
        self.assertIn("16MB", budget_fn)
        self.assertIn("1GB", budget_fn)
        self.assertIn("/ 16", budget_fn)

        resolve_fn = extract_ps_function(self.gate, "Resolve-KnownIssue")
        self.assertIn("Get-SimulatedResidentBudget", resolve_fn)
        self.assertIn("* 12", resolve_fn)
        self.assertIn("requires_resident_budget_exceeded", resolve_fn)
        self.assertIn("$framePixels -eq 0", resolve_fn)
        self.assertIn("-le [decimal]$residentBudget", resolve_fn)

        self.assertRegex(
            self.gate,
            r"(?s)\$script:knownIssues\s*=\s*@\(.*?issue\s*=\s*'#928'.*?requires_resident_budget_exceeded\s*=\s*\$true",
        )
        self.assertIn("$script:framePixelsByPath", self.gate)
        self.assertIn("$script:framePixelsByPath.ContainsKey($row.raw_path)", self.gate)

    def test_item3_auto_rows_are_gated_on_execution_success_and_reference_match_only(self) -> None:
        known_match = re.search(r"\$known\s*=\s*@\(([^)]+)\)", self.gate)
        self.assertIsNotNone(known_match)
        for flow in ("'photo-auto'", "'mask-auto'", "'heal-auto'"):
            self.assertIn(flow, known_match.group(1))

        invoke_fn = extract_ps_function(self.gate, "Invoke-GateRun")
        self.assertNotIn("$hostFlow -ne 'photo-auto'", invoke_fn)
        self.assertRegex(invoke_fn, r"\$gated\s*=\s*\$simulated\s*-gt\s*0\b")
        self.assertIn("$isAuto = $hostFlow -eq 'photo-auto'", invoke_fn)

        self.assertRegex(invoke_fn, r"-not\s+\$isAuto\s+-and\s+-not\s+\$result\.gpu_executed")
        self.assertRegex(invoke_fn, r"-not\s+\$isAuto\s+-and\s+\[uint64\]\$watch\[0\]\s*-eq\s*0")
        force_only_block = extract_ps_block(invoke_fn, "if (-not $isAuto)")
        self.assertIn("switchLogged", force_only_block)
        self.assertIn("$watch[3] -eq 0", force_only_block)
        self.assertIn("$CeilingBytes", force_only_block)
        self.assertIn("if ($result -and $result.ok -and $exitCode -ne 0)", invoke_fn)
        self.assertNotIn("if ($result -and $result.ok -and $exitCode -ne 0)", force_only_block)

        compare_idx = self.gate.index("Find-AutoReference $row $results")
        compare_block = self.gate[compare_idx : self.gate.index("$summary = [ordered]@{")]
        self.assertIn("-not $reference.pass", compare_block)
        self.assertIn("output size mismatch", compare_block)
        self.assertIn("$script:autoMaxMeanAbsDiff", compare_block)
        self.assertIn("$script:autoMaxPixelsOver4Fraction", compare_block)
        self.assertIn("$row.compare.pass = (-not $row.compare.Contains('error'))", compare_block)
        fail_compare_block = extract_ps_block(compare_block, "if (-not $row.compare.pass)")
        self.assertIn("$row.problems +=", fail_compare_block)
        self.assertIn("$row.pass = $false", fail_compare_block)

    def test_item4_comparator_pairs_by_pair_id_and_full_path_not_basename(self) -> None:
        self.assertNotIn("$_.raw -eq $row.raw", self.gate, "Must not pair Auto reference by bare basename")
        find_fn = extract_ps_function(self.gate, "Find-AutoReference")
        self.assertIn("$_.pair_id -eq $row.pair_id", find_fn)
        self.assertIn("$_.raw_path -eq $row.raw_path", find_fn)
        self.assertNotIn("$_.raw -eq", find_fn)

        self.assertIn("[IO.Path]::GetFullPath($rawPath)", self.gate)
        self.assertIn("reference_run_index", self.gate)
        self.assertIn("reference_raw_path", self.gate)

    def test_item5_header_description_documents_all_pass_criteria(self) -> None:
        match = re.search(r"(?s)\.DESCRIPTION\b(.*?)#>", self.gate)
        self.assertIsNotNone(match, "gate-windows-vram.ps1 must have a .DESCRIPTION header")
        desc = match.group(1)
        self.assertNotIn("never gated", desc, ".DESCRIPTION must not still claim Auto flows are never gated")
        for expected in (
            "exits with code 0",
            "greater than 0 for GPU-executed runs",
            "photo-auto",
            "mask-auto",
            "heal-auto",
            "pixels * 12",
            "simulated resident budget",
            "execution_tier",
            "silent T3 CPU fallback",
        ):
            self.assertIn(expected, desc, f".DESCRIPTION missing pass-criteria clause: {expected}")

    def test_g5_execution_tier_c_abi_and_gate_assertions(self) -> None:
        host_cpp = GATE_HOST_CPP.read_text(encoding="utf-8")
        self.assertIn("sony2fuji_session_get_gpu_execution_report", host_cpp)
        for field in (
            "execution_tier",
            "planned_tier",
            "tier_retries",
            "band_height",
            "halo_rows",
            "planned_peak_bytes",
            "budget_bytes",
        ):
            self.assertIn(f'\\"{field}\\"', host_cpp, f"vram_gate_host.cpp missing JSON field {field}")

        self.assertRegex(self.gate, r"\$ExpectedTiers\s*=\s*@\('T0',\s*'T1',\s*'T2'\)")
        invoke_fn = extract_ps_function(self.gate, "Invoke-GateRun")
        self.assertIn("$isPhotoPlanned = $flow -ne 'hdr'", invoke_fn)
        tier_block = extract_ps_block(invoke_fn, "if ($isPhotoPlanned -and $result -and $result.ok)")
        self.assertIn("missing execution_tier from host report", tier_block)
        self.assertIn("$execTier -eq 'T3'", tier_block)
        self.assertIn("silent CPU fallback", tier_block)
        self.assertIn("$execTier -notin @('T0', 'T1', 'T2')", tier_block)
        self.assertIn("$gated -and ($ExpectedTiers -notcontains $execTier)", tier_block)
        self.assertIn("$gated = $simulated -gt 0 -or $label -eq 'real'", invoke_fn)
        force_only_block = extract_ps_block(invoke_fn, "if (-not $isAuto)")
        self.assertNotIn("$ExpectedTiers -notcontains", force_only_block)

        self.assertIn("auto-silent-t3", self.checks)
        self.assertIn("auto-not-planned", self.checks)
        self.assertIn("auto-narrow-t2", self.checks)
        self.assertIn("auto-narrow-t1", self.checks)
        self.assertIn("$row.execution_tier -ne 'T2'", self.checks)



class GateWindowsVramPhysicalModeTests(unittest.TestCase):
    def setUp(self) -> None:
        self.gate = GATE_SCRIPT.read_text(encoding="ascii")
        self.host = GATE_HOST_CPP.read_text(encoding="utf-8")
        self.invoke = extract_ps_function(self.gate, "Invoke-GateRun")

    def test_host_lists_adapters_in_d3d11_order_and_renders_a_cpu_reference(self) -> None:
        listing = self.host[self.host.index("int listAdapters()"):self.host.index("template <class T> T hdrStruct()")]
        self.assertIn("(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0", listing)
        self.assertIn("a.second.DedicatedVideoMemory > b.second.DedicatedVideoMemory", listing)
        self.assertIn("D3D_FEATURE_LEVEL_11_0", listing)
        self.assertIn("DXGI_MEMORY_SEGMENT_GROUP_LOCAL", listing)
        for field in ("luid_high", "luid_low", "dedicated_bytes", "budget_bytes", "selected"):
            self.assertIn(f'\\"{field}\\"', listing)
        self.assertIn('if (flow == "adapters" && argc == 2) return listAdapters();', self.host)
        self.assertIn("cpuMode ? SONY2FUJI_GPU_OFF", self.host)

    def test_physical_mode_never_simulates_and_refuses_larger_cards(self) -> None:
        self.assertRegex(self.gate, r"\[switch\]\$Physical")
        self.assertRegex(self.gate, r"\[uint64\]\$MaxPhysicalVramBytes = 8589934592")
        self.assertIn("if ($Physical -and $stderr -match 'SONY2FUJI_SIMULATED_VRAM_BYTES=\\d+ active')", self.invoke)
        self.assertIn("[uint64]$adapter.dedicated_bytes -gt $MaxPhysicalVramBytes", self.gate)
        self.assertIn("if ($Physical -and $BaselineRaw) { throw", self.gate)
        self.assertIn("$gatedSize = $(if ($Physical) { [uint64]0 } else { $SimulatedVramBytes })", self.gate)

    def test_physical_ceiling_comes_from_the_selected_adapters_budget(self) -> None:
        self.assertIn("luid_0x{0:X8}_0x{1:X8}_phys_*", self.gate)
        self.assertIn("$derived = [double]$adapter.budget_bytes - [double]$desktop[0]", self.gate)
        self.assertIn("if ($gated -and [uint64]$watch[0] -gt $CeilingBytes)", self.invoke)

    def test_physical_auto_rows_compare_against_the_cpu_reference(self) -> None:
        self.assertIn("$flow -like '*-auto' -and $Physical -and $label -eq 'ref') { 'photo-cpu' }", self.invoke)
        self.assertIn("$isPhotoPlanned = $flow -ne 'hdr' -and $hostFlow -ne 'photo-cpu'", self.invoke)
        self.assertIn("$_.label -eq $gatedLabel -and $_.flow -like '*-auto'", self.gate)


if __name__ == "__main__":
    unittest.main()
