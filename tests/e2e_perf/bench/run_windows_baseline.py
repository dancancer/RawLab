#!/usr/bin/env python3
"""Isolated remote Windows BEFORE/AFTER benchmark runner for profiles 207 (WARP) & 125 (RTX 4090 D)."""

import argparse
from datetime import datetime
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile


def load_build_remote(repo_root: Path):
    spec = importlib.util.spec_from_file_location("build_remote", repo_root / "RawLabWindows/build-remote.py")
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


def zip_dir(src_dir: Path, dst_zip: Path) -> None:
    with zipfile.ZipFile(dst_zip, "w", zipfile.ZIP_DEFLATED) as zf:
        for item in sorted(src_dir.rglob("*")):
            if item.is_file():
                zf.write(item, item.relative_to(src_dir))


def build_bench_ps(
    br,
    settings: dict,
    incoming: str,
    profile_name: str,
    has_ai: bool,
    run_warp_d3d11: bool,
    run_wpf_bench: bool,
) -> str:
    env_block = br.environment_block(settings)
    ws_q = br.ps_quote(settings["workspace"])
    inc_q = br.ps_quote(incoming)
    prof_q = br.ps_quote(profile_name)
    warp_parent = settings["workspace"].replace("\\", "/").rstrip("/")
    warp_parent = warp_parent.rsplit("/", 1)[0] if "/" in warp_parent else "C:/RawLabBuild/e2e-perf-after"
    warp_dir_q = br.ps_quote(f"{warp_parent}/d3d11-warp-build")

    return f"""
$ErrorActionPreference = 'Stop'
{env_block}
$workspace = {ws_q}
$incoming = {inc_q}
$profileName = {prof_q}
$warpBuildDir = {warp_dir_q}
{br.STATE_FUNCTION}
$stateBefore = Get-RawLabState
$failure = $null
$workspaceLock = $null

function Invoke-TimedProcess([string]$FilePath, [string[]]$ArgumentList, [string]$WorkingDirectory, [int]$Repeats = 1) {{
    $samples = @()
    $peakBytes = [int64]0
    $lastStdout = ''
    for ($i = 0; $i -lt $Repeats; $i++) {{
        $psi = [System.Diagnostics.ProcessStartInfo]::new()
        $psi.FileName = $FilePath
        $psi.WorkingDirectory = $WorkingDirectory
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        if ($ArgumentList -and $ArgumentList.Count -gt 0) {{
            $escaped = $ArgumentList | ForEach-Object {{
                if ($_ -match '[\\s"]') {{ '"' + ($_ -replace '"', '\\"') + '"' }} else {{ $_ }}
            }}
            $psi.Arguments = ($escaped -join ' ')
        }}
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $proc = [System.Diagnostics.Process]::Start($psi)
        $outTask = $proc.StandardOutput.ReadToEndAsync()
        $errTask = $proc.StandardError.ReadToEndAsync()
        $iterPeak = [int64]0
        while (-not $proc.HasExited) {{
            try {{
                $proc.Refresh()
                if ($proc.PeakWorkingSet64 -gt $iterPeak) {{ $iterPeak = $proc.PeakWorkingSet64 }}
            }} catch {{}}
            Start-Sleep -Milliseconds 5
        }}
        $proc.WaitForExit()
        $sw.Stop()
        try {{
            $proc.Refresh()
            if ($proc.PeakWorkingSet64 -gt $iterPeak) {{ $iterPeak = $proc.PeakWorkingSet64 }}
        }} catch {{}}
        $code = $proc.ExitCode
        $proc.Dispose()
        $stdout = $outTask.GetAwaiter().GetResult()
        $stderr = $errTask.GetAwaiter().GetResult()
        if ($code -ne 0) {{
            throw "Process failed ($code): $FilePath $($psi.Arguments)`nSTDOUT: $stdout`nSTDERR: $stderr"
        }}
        $samples += [Math]::Round($sw.Elapsed.TotalMilliseconds, 3)
        if ($iterPeak -gt $peakBytes) {{ $peakBytes = $iterPeak }}
        $lastStdout = $stdout
    }}
    $sorted = @($samples | Sort-Object)
    $n = $sorted.Count
    $median = if ($n % 2 -eq 1) {{ $sorted[[int]($n / 2)] }} else {{ 0.5 * ($sorted[$n/2 - 1] + $sorted[$n/2]) }}
    $p95Idx = [Math]::Min($n - 1, [Math]::Max(0, [int][Math]::Ceiling(0.95 * $n) - 1))
    $mean = ($sorted | Measure-Object -Average).Average
    return [ordered]@{{
        n = $n
        min_ms = $sorted[0]
        median_ms = [Math]::Round($median, 3)
        p95_ms = $sorted[$p95Idx]
        max_ms = $sorted[$n - 1]
        mean_ms = [Math]::Round($mean, 3)
        samples_ms = $samples
        peak_working_set_mib = [Math]::Round($peakBytes / 1048576.0, 2)
        last_stdout = $lastStdout.Trim()
    }}
}}

try {{
{br.LOCK_BLOCK}
    $origTemp = $env:TEMP
    $env:RAWLAB_APPDATA_ROOT = Join-Path $incoming 'appdata'
    $tmpDir = Join-Path $incoming 'tmp'
    New-Item -ItemType Directory -Force $env:RAWLAB_APPDATA_ROOT, $tmpDir | Out-Null
    $env:TEMP = $tmpDir
    $env:TMP = $tmpDir
    Set-Location $workspace

    # Check PreferSystem32Images mitigation status (ensure not WSL/Compat-polluted)
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class RawLabBenchMitigation {{
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetProcessMitigationPolicy(IntPtr process, int policy, out uint flags, UIntPtr length);
    [DllImport("kernel32.dll")]
    static extern IntPtr GetCurrentProcess();
    public static bool PreferSystem32Images() {{
        uint flags;
        if (!GetProcessMitigationPolicy(GetCurrentProcess(), 10, out flags, (UIntPtr)4))
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        return (flags & 4u) != 0;
    }}
}}
'@
    if (-not [Environment]::Is64BitProcess) {{ throw 'Must run from 64-bit PowerShell' }}
    $preferSys32 = [RawLabBenchMitigation]::PreferSystem32Images()
    if ($preferSys32) {{
        throw 'PreferSystem32Images is active (WSL port 22 entry); reconnect via native Windows OpenSSH port 2222.'
    }}
    $compat = [Environment]::GetEnvironmentVariable('__COMPAT_LAYER')
    $gpuNames = @(Get-CimInstance Win32_VideoController | ForEach-Object {{ $_.Name }})

    $cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
    if (-not $cmake) {{
        $vs = & "${{env:ProgramFiles(x86)}}/Microsoft Visual Studio/Installer/vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        $cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
    }}
    $ctest = Join-Path (Split-Path $cmake) 'ctest.exe'

    $nativeBuild = Join-Path $workspace 'build/windows-native'
    $appBinDir = Join-Path $workspace 'build/RawLab-Windows'
    $binDir = Join-Path $nativeBuild 'bin/Release'
    $coreReleaseDir = Join-Path $nativeBuild 'core/Release'
    $rootReleaseDir = Join-Path $nativeBuild 'Release'
    $env:PATH = "$appBinDir;$binDir;$coreReleaseDir;$rootReleaseDir;$env:PATH"

    function Resolve-BenchExe([string]$name) {{
        foreach ($d in @($binDir, $coreReleaseDir, $rootReleaseDir, $appBinDir)) {{
            $cand = Join-Path $d $name
            if (Test-Path -LiteralPath $cand -PathType Leaf) {{ return $cand }}
        }}
        throw "Executable not found: $name (checked $binDir, $coreReleaseDir, $rootReleaseDir, $appBinDir)"
    }}

    Write-Output 'PHASE build_exclude_benchmarks'
    & $cmake --build $nativeBuild --config Release --parallel --target render_benchmark raw_decode_benchmark geometry_benchmark
    if ($LASTEXITCODE -ne 0) {{ throw 'Failed building EXCLUDE_FROM_ALL benchmarks' }}
    $rawArw = Join-Path $incoming 'DSC06251.ARW'
    $lutPath = Join-Path $workspace 'lutools/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube'
    $prorawPath = Join-Path $incoming 'iphone12pro-12.dng'

    $results = [ordered]@{{
        profile = $profileName
        prefer_system32_images = $preferSys32
        compat_layer = $compat
        gpu_adapters = $gpuNames
        benchmarks = [ordered]@{{}}
    }}

    Write-Output 'PHASE render_benchmark_json_overhead'
    $results.benchmarks['render_benchmark_json_overhead'] = Invoke-TimedProcess (Resolve-BenchExe 'render_benchmark.exe') @('--json-overhead') $workspace 1

    Write-Output 'PHASE render_benchmark_arw'
    $results.benchmarks['render_benchmark_arw'] = Invoke-TimedProcess (Resolve-BenchExe 'render_benchmark.exe') @($rawArw, $lutPath) $workspace 3

    Write-Output 'PHASE raw_decode_benchmark_vng'
    $results.benchmarks['raw_decode_benchmark_vng'] = Invoke-TimedProcess (Resolve-BenchExe 'raw_decode_benchmark.exe') @($rawArw, '1', '3') $workspace 1

    Write-Output 'PHASE raw_decode_benchmark_legacy'
    $results.benchmarks['raw_decode_benchmark_legacy'] = Invoke-TimedProcess (Resolve-BenchExe 'raw_decode_benchmark.exe') @($rawArw, '-1', '3') $workspace 1

    Write-Output 'PHASE geometry_benchmark'
    $results.benchmarks['geometry_benchmark'] = Invoke-TimedProcess (Resolve-BenchExe 'geometry_benchmark.exe') @() $workspace 1

    Write-Output 'PHASE sony2fuji_cli_legacy'
    $cliOut = Join-Path $incoming 'cli_out.jpg'
    $cliPath = Resolve-BenchExe 'sony2fuji.exe'
    $results.benchmarks['sony2fuji_cli_legacy'] = Invoke-TimedProcess $cliPath @($rawArw, '-l', $lutPath, '-o', $cliOut) $workspace 3
    if (Test-Path $cliOut) {{ Remove-Item -LiteralPath $cliOut -Force }}

    $capsOut = & $cliPath --capabilities --json
    $results.benchmarks['cli_capabilities'] = ($capsOut | ConvertFrom-Json).result

    if ({'$true' if has_ai else '$false'}) {{
        Write-Output 'PHASE ai_dualdn_directml'
        $aiModelZip = Join-Path $incoming 'ai-model.zip'
        $aiModelDir = Join-Path $incoming 'ai-model'
        if (Test-Path $aiModelZip) {{
            Expand-Archive -LiteralPath $aiModelZip -DestinationPath $aiModelDir -Force
            $probeExe = Resolve-BenchExe 'dualdn_probe.exe'
            $results.benchmarks['dualdn_validate'] = Invoke-TimedProcess $probeExe @('--validate', $aiModelDir) $workspace 1
            $probeOut = Join-Path $incoming 'dualdn_probe_out'
            $results.benchmarks['dualdn_probe_directml'] = Invoke-TimedProcess $probeExe @($rawArw, $aiModelDir, $probeOut, 'pipeline', 'directml') $workspace 1
            if (Test-Path $probeOut) {{ Remove-Item -LiteralPath $probeOut -Recurse -Force }}
            try {{
                $dmlTestExe = Resolve-BenchExe 'dualdn_directml_tests.exe'
                $env:RAWLAB_DUALDN_TEST_PACKAGE = $aiModelDir
                $env:RAWLAB_DUALDN_TEST_RAW = $rawArw
                $results.benchmarks['dualdn_directml_tests'] = Invoke-TimedProcess $dmlTestExe @($aiModelDir) $workspace 1
            }} catch {{
                Write-Output "WARN: dualdn_directml_tests skipped: $_"
            }}
        }}
    }}

    if ({'$true' if run_warp_d3d11 else '$false'}) {{
        Write-Output 'PHASE d3d11_warp_suite'
        & $cmake -S "$workspace/RawLabWindows/tests/native/d3d11" -B $warpBuildDir -DLUTOOLS_BUILD="$nativeBuild"
        if ($LASTEXITCODE -ne 0) {{ throw 'd3d11 WARP configure failed' }}
        & $cmake --build $warpBuildDir --config Release --parallel
        if ($LASTEXITCODE -ne 0) {{ throw 'd3d11 WARP build failed' }}
        $results.benchmarks['d3d11_warp_ctest'] = Invoke-TimedProcess $ctest @('--test-dir', $warpBuildDir, '-C', 'Release', '--output-on-failure') $workspace 1
    }}

    if ({'$true' if run_wpf_bench else '$false'}) {{
        Write-Output 'PHASE wpf_suite_benchmark'
        if (Test-Path 'RawLabWindows/tests/bin') {{ Remove-Item -LiteralPath 'RawLabWindows/tests/bin' -Recurse -Force }}
        & $dotnet build RawLabWindows/tests/RawLabWindows.Tests.csproj -c Release --no-incremental --disable-build-servers -m:1
        if ($LASTEXITCODE -ne 0) {{ throw 'RawLabWindows.Tests.csproj build failed' }}
        $testOut = (& $dotnet msbuild RawLabWindows/tests/RawLabWindows.Tests.csproj -getProperty:TargetDir -p:Configuration=Release --disable-build-servers).Trim()
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $testOut)) {{ throw 'Cannot resolve WPF test output dir' }}
        foreach ($dllName in @('sony2fuji.dll', 'raw.dll', 'rawlab-hdr-display.dll', 'onnxruntime.dll', 'onnxruntime_providers_shared.dll', 'DirectML.dll')) {{
            $srcDll = Join-Path $appBinDir $dllName
            if (Test-Path -LiteralPath $srcDll -PathType Leaf) {{ Copy-Item -LiteralPath $srcDll -Destination $testOut -Force }}
        }}
        Get-ChildItem -LiteralPath $appBinDir -File -Filter '*.dll' |
            Where-Object {{ $_.Name -match '^(vcruntime|msvcp|vcomp|concrt)' }} |
            Copy-Item -Destination $testOut -Force
        if (Test-Path -LiteralPath (Join-Path $appBinDir 'ExifTool')) {{
            Copy-Item (Join-Path $appBinDir 'ExifTool') -Destination $testOut -Recurse -Force
        }}
        if (Test-Path -LiteralPath (Join-Path $appBinDir 'AI')) {{
            Copy-Item (Join-Path $appBinDir 'AI') -Destination $testOut -Recurse -Force
        }}
        $env:RAWLAB_TEST_REPO = $workspace
        $env:RAWLAB_TEST_RAW = $rawArw
        $env:RAWLAB_TEST_RESULTS = Join-Path $incoming 'v08-results'
        New-Item -ItemType Directory -Force $env:RAWLAB_TEST_RESULTS | Out-Null
        $env:RAWLAB_NATIVE_DIR = $appBinDir
        $results.benchmarks['wpf_suite_benchmark'] = Invoke-TimedProcess $dotnet @('test', 'RawLabWindows/tests/RawLabWindows.Tests.csproj', '-c', 'Release', '--no-build', '--disable-build-servers', '--filter', 'Suite=benchmark', '--logger', 'console;verbosity=normal') $workspace 1
    }}

    $jsonPath = Join-Path $incoming 'bench_results.json'
    ($results | ConvertTo-Json -Depth 8) | Set-Content -LiteralPath $jsonPath -Encoding utf8
    Write-Output "BENCH_JSON_BEGIN"
    Get-Content -LiteralPath $jsonPath -Raw
    Write-Output "BENCH_JSON_END"
}} catch {{
    $failure = $_
}} finally {{
    if ($workspaceLock) {{ $workspaceLock.Dispose() }}
    $env:TEMP = $origTemp
    $env:TMP = $origTemp
    Set-Location $origTemp
    for ($attempt = 1; (Test-Path -LiteralPath $incoming) -and $attempt -le 3; $attempt++) {{
        if ($attempt -gt 1) {{ Start-Sleep -Seconds 2 }}
        Remove-Item -LiteralPath $incoming -Recurse -Force -ErrorAction SilentlyContinue
    }}
}}
$diff = @(Compare-Object -ReferenceObject $stateBefore -DifferenceObject @(Get-RawLabState) | ForEach-Object {{ '{{0}} {{1}}' -f $_.SideIndicator, $_.InputObject }})
if ($diff.Count -gt 0) {{ $failure = "%LOCALAPPDATA%\\RawLab changed during benchmark: $($diff -join '; ') $failure" }}
if (Test-Path -LiteralPath $incoming) {{ $failure = "Remote temporary directory was not removed: $incoming $failure" }}
if ($failure) {{ Write-Output "FAIL: $failure"; exit 1 }}
Write-Output 'PASS: isolated Windows benchmark complete'
"""


def run_profile(
    repo_root: Path,
    shared_cache: Path,
    br,
    profile_name: str,
    workspace: str,
    skip_verify_build: bool,
    mode: str = "baseline",
) -> dict:
    profiles_file = Path(os.environ.get("RAWLAB_WINDOWS_VERIFY_HOSTS", str(br.DEFAULT_PROFILES)))
    profile = br.load_profile(profiles_file, profile_name)
    ns = argparse.Namespace(
        host=None, port=None, proxy_jump=None, identity=None, known_hosts=None,
        pwsh=None, dotnet_dir=None, python=None, workspace=workspace, env=[],
    )
    if profile_name == "125":
        ns.env = ["RAWLAB_AI_SHARED_CACHE=C:/RawLabBuild/verify/rawtools/.cache/shared"]
    settings = br.resolve_settings(ns, profile)

    raw_arw = repo_root / "lutools/examples/DSC06251.ARW"
    if not raw_arw.exists():
        raw_arw = shared_cache / "raw/dc280884db9e0d2e1e7389dca1370958ea8fde749cef8169702f64237d98763f.arw"
    raw_arw = raw_arw.resolve()

    verify_summary = {}
    if not skip_verify_build:
        cmd = [sys.executable, str(repo_root / "RawLabWindows/build-remote.py"),
               "--profile", profile_name, "--workspace", workspace, "--verify"]
        if profile_name == "207":
            cmd += [
                "--models",
                "--ctest-filter",
                "^(d3d11_shader|d3d11_shader_cache|core_tests|color_contracts|processing_session|canonical_edit_state|gui_store|wavelet_denoise|chroma_denoise|lens_correction)$",
            ]
        elif profile_name == "125":
            cmd += [
                "--env", "RAWLAB_AI_SHARED_CACHE=C:/RawLabBuild/verify/rawtools/.cache/shared",
                "--ai-denoise",
                "--raw", str(raw_arw),
                "--ctest-filter",
                "^(d3d11_shader|gpu_photo|acceleration_sony_windows|acceleration_sony_bundled_2383|acceleration_DJI_20250602164503_0444_D)$",
            ]
        print(f"[Win:{profile_name}] Running build-remote.py --verify...", flush=True)
        t0 = time.perf_counter()
        proc = subprocess.Popen(cmd, cwd=str(repo_root), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        tail_lines = []
        assert proc.stdout is not None
        for line in proc.stdout:
            sys.stdout.write(line)
            sys.stdout.flush()
            tail_lines.append(line.rstrip("\r\n"))
            if len(tail_lines) > 60:
                tail_lines.pop(0)
        rc = proc.wait(timeout=3600)
        verify_summary = {
            "returncode": rc,
            "wall_ms": (time.perf_counter() - t0) * 1000.0,
            "tail": "\n".join(tail_lines[-35:]),
        }
        if rc != 0 and mode == "strict":
            raise RuntimeError(f"build-remote.py --verify failed for {profile_name} (rc={rc})")
        elif rc != 0:
            print(f"[Win:{profile_name}] WARNING: build-remote.py --verify exited {rc} in baseline mode; continuing to benchmark capture...", flush=True)

    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    incoming = f"C:/RawLabBuild/incoming/e2e-bench-{profile_name}-{stamp}-{os.getpid()}"
    mkdir_cmd = br.ssh_command(settings, br.encode(f"New-Item -ItemType Directory -Force {br.ps_quote(incoming)} | Out-Null"))
    subprocess.run(mkdir_cmd, check=True)

    with tempfile.TemporaryDirectory(prefix=f"rawlab-win-{profile_name}-") as tmp:
        tmp_dir = Path(tmp)
        dest = f"{settings['host']}:{incoming}"
        raw_arw = (repo_root / "lutools/examples/DSC06251.ARW").resolve() if (repo_root / "lutools/examples/DSC06251.ARW").exists() else (shared_cache / "raw/dc280884db9e0d2e1e7389dca1370958ea8fde749cef8169702f64237d98763f.arw").resolve()
        subprocess.run(br.scp_command(settings, raw_arw, f"{dest}/DSC06251.ARW"), check=True)
        proraw = (shared_cache / "proraw-hdr/iphone12pro-12.dng").resolve()
        if proraw.is_file():
            subprocess.run(br.scp_command(settings, proraw, f"{dest}/iphone12pro-12.dng"), check=True)

        has_ai = False
        if profile_name == "125":
            ai_dir = shared_cache / "ai-models/dualdn-v1-9bd36c18-640-release-20261026/complete"
            if ai_dir.is_dir():
                ai_zip = tmp_dir / "ai-model.zip"
                zip_dir(ai_dir, ai_zip)
                subprocess.run(br.scp_command(settings, ai_zip, f"{dest}/ai-model.zip"), check=True)
                has_ai = True

        ps_script = build_bench_ps(
            br, settings, incoming, profile_name,
            has_ai=has_ai,
            run_warp_d3d11=(profile_name == "207"),
            run_wpf_bench=(profile_name == "125"),
        )
        log_path = tmp_dir / f"win_{profile_name}.log"
        print(f"[Win:{profile_name}] Running isolated remote benchmarks...", flush=True)
        status = br.run_remote(settings, ps_script, log_path, incoming)
        log_text = log_path.read_text(encoding="utf-8", errors="replace")
        if status != 0:
            raise RuntimeError(f"Remote benchmark script failed on {profile_name} ({status}):\n{log_text}")

        start_marker = "BENCH_JSON_BEGIN"
        end_marker = "BENCH_JSON_END"
        i0 = log_text.find(start_marker)
        i1 = log_text.find(end_marker)
        if i0 == -1 or i1 == -1:
            raise RuntimeError(f"Missing BENCH_JSON markers in {profile_name} output")
        bench_data = json.loads(log_text[i0 + len(start_marker):i1].strip())
        bench_data["build_remote_verify"] = verify_summary
        return bench_data


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--profiles", nargs="+", default=["207", "125"])
    parser.add_argument("--workspace", default="C:/RawLabBuild/e2e-perf-baseline/rawtools")
    parser.add_argument("--skip-verify-build", action="store_true")
    parser.add_argument("--mode", choices=["baseline", "strict"], default="baseline")
    parser.add_argument("--json-out", required=True)
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parents[3]
    common = subprocess.run(
        ["git", "-C", str(repo_root), "rev-parse", "--path-format=absolute", "--git-common-dir"],
        capture_output=True, text=True, check=False,
    )
    shared_cache = (Path(common.stdout.strip()).parent if common.returncode == 0 else repo_root) / ".cache/shared"
    br = load_build_remote(repo_root)

    out = {"schema_version": 1, "mode": args.mode, "profiles": {}}
    for p in args.profiles:
        out["profiles"][p] = run_profile(repo_root, shared_cache, br, p, args.workspace, args.skip_verify_build, args.mode)

    out_path = Path(args.json_out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")
    print(f"[DONE] Saved Windows baseline report to {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
