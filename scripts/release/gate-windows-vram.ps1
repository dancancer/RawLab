<#
.SYNOPSIS
  Windows 8 GB GPU release gate (#909): runs heavy full-resolution flows with RawLab sizing itself
  for an 8 GB card and fails when the process's peak dedicated GPU memory passes the ceiling.
  Windows PowerShell 5.1 compatible; keep this file ASCII.

.DESCRIPTION
  A ballast process cannot shrink a large card: WDDM pages idle allocations to system memory and
  every process keeps seeing nearly the whole DXGI budget. The gate therefore has two parts:
    1. SONY2FUJI_SIMULATED_VRAM_BYTES (default 8 GiB) makes the native core size every VRAM-dependent
       decision (D3D11 photo/HDR resident budgets, DirectML budget) as if the card had that much;
       the core logs one stderr line when the switch is active, and the gate requires it.
    2. While each flow runs, the gate samples this host's
       \GPU Process Memory(pid_<pid>_*)\Dedicated Usage and \Shared Usage counters (PDH, English
       names, every -SampleMilliseconds) and records the peaks.
  Flows (one process each, windows_vram_gate_host.exe from the same build tree as the package,
  copied beside the packaged DLLs so it binds the packaged sony2fuji.dll and AI runtime):
    photo : full-resolution SDR JPEG export, GPU Force (D3D11 photo pipeline);
    hdr   : full-resolution HDR decode, HDR render under GPU Force, ISO/XMP HDR JPEG export;
    ai-fast, ai-quality : DirectML AI denoise preparation in the app's fast (Ansel, the default) or
            quality (DualDn RAW) mode on the external -ModelDir, then the full-resolution SDR export
            under GPU Force.
  A flow passes when it succeeds, the GPU really executed it (D3D11 backend with no fallback; for
  ai-* also a DirectML-only producer), the switch line was logged, at least one sample saw the
  process on the GPU, and the peak dedicated usage is at most -CeilingBytes.
  Default ceiling 7.0 GiB: an 8 GB card leaves the desktop compositor, display surfaces and other
  applications about 1 GiB (see docs/process/release-packaging-guide.md for the measured basis).
  -BaselineRaw runs each flow once more without the switch, reported for reference, not gated.
  Results go to -OutDir: results.json, one samples CSV and one stderr log per run. The work
  directory is removed in finally; RAWLAB_APPDATA_ROOT is isolated inside it and
  %LOCALAPPDATA%\RawLab is fingerprinted before and after. The GUI is never launched.

  Array parameters may be passed as one ';'-separated string (powershell -File passes a single
  string; quote it with double quotes, cmd.exe and -File keep single quotes literally). Example
  from the release Mac (native Windows OpenSSH on port 2222):
    ssh -p 2222 -i $K $H "powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $S/gate-windows-vram.ps1 \
        -PackageZip $S/RawLab-Windows-$VERSION-x64.zip -GateHost $S/windows_vram_gate_host.exe \
        -ModelDir $S/model -Raw \"$S/a.RW2;$S/b.iiq\" -BaselineRaw $S/a.RW2 -OutDir $S/vram-gate"
#>
[CmdletBinding()]
param(
    [string]$PackageZip = '',
    [string]$PackageDir = '',
    [Parameter(Mandatory)][string]$GateHost,
    [Parameter(Mandatory)][string[]]$Raw,
    [Parameter(Mandatory)][string]$OutDir,
    [string]$ModelDir = '',
    [string[]]$Flows = @('photo', 'hdr', 'ai-fast', 'ai-quality'),
    [uint64]$SimulatedVramBytes = 8589934592,
    [uint64]$CeilingBytes = 7516192768,
    [string]$BaselineRaw = '',
    [int]$SampleMilliseconds = 250,
    [int]$TimeoutMinutes = 30,
    [string]$WorkRoot = ''
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

function Split-List([string[]]$values) {
    return @($values | ForEach-Object { $_ -split ';' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}

function Get-LocalStateSnapshot {
    # Same fingerprint as smoke-windows-gpu.ps1: directories by presence, files by size and write time.
    $state = Join-Path $env:LOCALAPPDATA 'RawLab'
    if (-not (Test-Path -LiteralPath $state)) { return @('<absent>') }
    $lines = @(Get-ChildItem -LiteralPath $state -Recurse -Force -ErrorAction Stop | Sort-Object FullName | ForEach-Object {
        $relative = $_.FullName.Substring($state.Length)
        if ($_.PSIsContainer) { '{0}|dir' -f $relative } else {
            $file = New-Object IO.FileInfo $_.FullName
            '{0}|{1}|{2}' -f $relative, $file.Length, $file.LastWriteTimeUtc.ToString('o')
        }
    })
    if ($lines.Count -eq 0) { return @('<empty>') }
    return $lines
}

Add-Type -TypeDefinition @'
using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
public static class RawLabGpuMemory {
    [DllImport("pdh.dll", CharSet = CharSet.Unicode)]
    static extern uint PdhOpenQueryW(string source, IntPtr user, out IntPtr query);
    [DllImport("pdh.dll", CharSet = CharSet.Unicode)]
    static extern uint PdhAddEnglishCounterW(IntPtr query, string path, IntPtr user, out IntPtr counter);
    [DllImport("pdh.dll")]
    static extern uint PdhCollectQueryData(IntPtr query);
    [DllImport("pdh.dll", CharSet = CharSet.Unicode)]
    static extern uint PdhGetFormattedCounterArrayW(IntPtr counter, uint format, ref uint bytes, out uint count, IntPtr items);
    [DllImport("pdh.dll")]
    static extern uint PdhCloseQuery(IntPtr query);
    const uint PDH_FMT_LARGE = 0x400, PDH_FMT_NOSCALE = 0x1000, PDH_MORE_DATA = 0x800007D2;
    [StructLayout(LayoutKind.Sequential)]
    struct Value { public uint Status; public long Large; }
    [StructLayout(LayoutKind.Sequential)]
    struct Item { public IntPtr Name; public Value Value; }

    static long[] Sum(IntPtr counter) {
        uint bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_LARGE | PDH_FMT_NOSCALE, ref bytes, out count, IntPtr.Zero) != PDH_MORE_DATA)
            return new long[] { 0, 0 };
        IntPtr buffer = Marshal.AllocHGlobal((int)bytes);
        try {
            if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_LARGE | PDH_FMT_NOSCALE, ref bytes, out count, buffer) != 0)
                return new long[] { 0, 0 };
            long total = 0;
            int size = Marshal.SizeOf(typeof(Item));
            for (int i = 0; i < count; i++) {
                Item item = (Item)Marshal.PtrToStructure(new IntPtr(buffer.ToInt64() + (long)i * size), typeof(Item));
                if (item.Value.Status == 0) total += item.Value.Large;
            }
            return new long[] { total, count };
        } finally { Marshal.FreeHGlobal(buffer); }
    }

    // {dedicated, shared, instances} summed over the instances matching the wildcard. A fresh query
    // per sample picks up the per-adapter instances that appear once the process creates a device.
    public static long[] Sample(string instance) {
        IntPtr query;
        if (PdhOpenQueryW(null, IntPtr.Zero, out query) != 0) return new long[] { 0, 0, 0 };
        try {
            IntPtr dedicated, shared;
            if (PdhAddEnglishCounterW(query, @"\GPU Process Memory(" + instance + @")\Dedicated Usage", IntPtr.Zero, out dedicated) != 0 ||
                PdhAddEnglishCounterW(query, @"\GPU Process Memory(" + instance + @")\Shared Usage", IntPtr.Zero, out shared) != 0 ||
                PdhCollectQueryData(query) != 0)
                return new long[] { 0, 0, 0 };
            long[] d = Sum(dedicated), s = Sum(shared);
            return new long[] { d[0], s[0], d[1] };
        } finally { PdhCloseQuery(query); }
    }

    public static long[] AdapterDedicated() {
        IntPtr query;
        if (PdhOpenQueryW(null, IntPtr.Zero, out query) != 0) return new long[] { 0, 0 };
        try {
            IntPtr counter;
            if (PdhAddEnglishCounterW(query, @"\GPU Adapter Memory(*)\Dedicated Usage", IntPtr.Zero, out counter) != 0 ||
                PdhCollectQueryData(query) != 0)
                return new long[] { 0, 0 };
            return Sum(counter);
        } finally { PdhCloseQuery(query); }
    }

    // {peakDedicated, peakShared, samples, samplesOnGpu, timedOut, peakAtMs}; one CSV line per sample.
    public static long[] Watch(Process process, int intervalMs, int timeoutMs, string csvPath) {
        long peakDedicated = 0, peakShared = 0, samples = 0, onGpu = 0, peakAt = 0, timedOut = 0;
        string instance = "pid_" + process.Id + "_*";
        Stopwatch clock = Stopwatch.StartNew();
        using (StreamWriter csv = new StreamWriter(csvPath)) {
            csv.WriteLine("ms,dedicated_bytes,shared_bytes,instances");
            while (!process.HasExited) {
                long started = clock.ElapsedMilliseconds;
                long[] value = Sample(instance);
                if (process.HasExited) break;
                samples++;
                if (value[2] > 0) onGpu++;
                if (value[0] > peakDedicated) { peakDedicated = value[0]; peakAt = started; }
                if (value[1] > peakShared) peakShared = value[1];
                csv.WriteLine(started + "," + value[0] + "," + value[1] + "," + value[2]);
                if (started > timeoutMs) {
                    timedOut = 1;
                    try { process.Kill(); } catch (InvalidOperationException) { }
                    break;
                }
                int wait = intervalMs - (int)(clock.ElapsedMilliseconds - started);
                if (wait > 0) process.WaitForExit(wait);
            }
        }
        process.WaitForExit();
        return new long[] { peakDedicated, peakShared, samples, onGpu, timedOut, peakAt };
    }
}
'@

function ConvertTo-JsonPath([string]$path) { return $path.Replace('\', '/') }

function New-Recipe([string]$flow, [string]$rawPath, [string]$output) {
    $source = [ordered]@{ path = (ConvertTo-JsonPath $rawPath); type = 'raw' }
    $out = [ordered]@{ path = (ConvertTo-JsonPath $output); format = 'jpeg'; jpeg_quality = 90; size = [ordered]@{ mode = 'native' } }
    if ($flow -eq 'hdr') {
        $out.format = 'hdr_jpeg'
        $out.base_color = 'display_p3'
        $recipe = [ordered]@{
            schema_version = 16
            processing = [ordered]@{ family = 'rawlab_hdr'; version = 9; quality = 'standard' }
            input = $source
            edits = [ordered]@{
                exposure = [ordered]@{ ev = 0.3 }
                white_balance = [ordered]@{ mode = 'relative' }
                tone = [ordered]@{ contrast = 1.1; saturation = 1.05; highlights = -0.3; shadows = 0.25 }
                color = [ordered]@{ vibrance = 0.2 }
                detail = [ordered]@{ sharpening = 0.8; clarity = 0.3; dehaze = 0.2; denoise = 0.4 }
                effects = [ordered]@{ vignette_amount = -15; grain_amount = 10 }
            }
            output = $out
        }
    } else {
        $denoise = [ordered]@{ chroma_mode = 1 }
        if ($flow -like 'ai-*') { $denoise.ai_denoise_mode = $flow.Substring(3) }
        $recipe = [ordered]@{
            schema_version = 24
            processing = [ordered]@{ family = 'rawlab'; version = 4; quality = 'standard' }
            input = $source
            edits = [ordered]@{
                exposure = [ordered]@{ mode = 'scene'; ev = 0.3; brightness = 1 }
                white_balance = [ordered]@{ mode = 'camera' }
                tone = [ordered]@{ contrast = 1.15; saturation = 1.05; highlights = -0.3; shadows = 0.3 }
                color = [ordered]@{ vibrance = 0.2 }
                detail = [ordered]@{ sharpening = 0.6 }
                effects = [ordered]@{ clarity = 0.3; dehaze = 0.2; texture = 0.2; vignette_amount = -15; grain_amount = 10 }
                denoise = $denoise
            }
            output = $out
        }
    }
    return ($recipe | ConvertTo-Json -Depth 10 -Compress)
}

function Invoke-GateRun([string]$flow, [string]$rawPath, [uint64]$simulated, [string]$label) {
    $runDir = Join-Path $WorkRoot ("run-" + $script:runIndex)
    $script:runIndex++
    New-Item -ItemType Directory -Force $runDir | Out-Null
    $output = Join-Path $runDir 'out.jpg'
    $recipePath = Join-Path $runDir 'recipe.json'
    [IO.File]::WriteAllText($recipePath, (New-Recipe $flow $rawPath $output), (New-Object Text.UTF8Encoding $false))
    $hostFlow = if ($flow -like 'ai-*') { 'ai' } else { $flow }
    $arguments = '{0} "{1}" "{2}" "{3}"' -f $hostFlow, $recipePath, $rawPath, $output
    if ($hostFlow -eq 'ai') { $arguments += (' "{0}" "{1}"' -f $script:model, (Join-Path $runDir 'ai-cache')) }
    $name = '{0}-{1}-{2}' -f $flow, [IO.Path]::GetFileNameWithoutExtension($rawPath), $label
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = $script:hostExe
    $psi.Arguments = $arguments
    $psi.WorkingDirectory = $runDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    if ($simulated -gt 0) { $psi.EnvironmentVariables['SONY2FUJI_SIMULATED_VRAM_BYTES'] = [string]$simulated }
    elseif ($psi.EnvironmentVariables.ContainsKey('SONY2FUJI_SIMULATED_VRAM_BYTES')) { $psi.EnvironmentVariables.Remove('SONY2FUJI_SIMULATED_VRAM_BYTES') }
    $process = New-Object Diagnostics.Process
    $process.StartInfo = $psi
    $started = Get-Date
    $process.Start() | Out-Null
    try {
        $stdoutTask = $process.StandardOutput.ReadToEndAsync()
        $stderrTask = $process.StandardError.ReadToEndAsync()
        $watch = [RawLabGpuMemory]::Watch($process, $SampleMilliseconds, $TimeoutMinutes * 60000, (Join-Path $OutDir "$name.samples.csv"))
        $stdout = $stdoutTask.Result
        $stderr = $stderrTask.Result
        $exitCode = $process.ExitCode
    } finally { $process.Dispose() }
    $wall = ((Get-Date) - $started).TotalSeconds
    [IO.File]::WriteAllText((Join-Path $OutDir "$name.stderr.log"), $stderr, (New-Object Text.UTF8Encoding $false))
    $hostLine = @($stdout -split "`r?`n" | Where-Object { $_.StartsWith('{') }) | Select-Object -Last 1
    $result = $null
    if ($hostLine) { $result = $hostLine | ConvertFrom-Json }
    $switchLogged = $stderr -match ('SONY2FUJI_SIMULATED_VRAM_BYTES={0} active' -f $simulated)
    $problems = @()
    if ($watch[4] -eq 1) { $problems += "timed out after $TimeoutMinutes min" }
    if (-not $result) { $problems += "no result line (exit $exitCode)" }
    elseif (-not $result.ok) { $problems += "failed at $($result.stage): $($result.error) $($result.gpu_error)".Trim() }
    elseif (-not $result.gpu_executed) { $problems += "GPU did not execute (backend=$($result.backend), fallback=$($result.gpu_fallback_reason), ai=$($result.ai_backend))" }
    if ($simulated -gt 0 -and -not $switchLogged) { $problems += 'switch line missing from stderr' }
    if ($watch[3] -eq 0) { $problems += 'no GPU memory sample saw the process' }
    if ($simulated -gt 0 -and [uint64]$watch[0] -gt $CeilingBytes) {
        $problems += ('peak dedicated {0:N2} GiB above ceiling {1:N2} GiB' -f ($watch[0] / 1GB), ($CeilingBytes / 1GB))
    }
    $gated = $simulated -gt 0
    return [ordered]@{
        name = $name; flow = $flow; raw = [IO.Path]::GetFileName($rawPath); simulated_vram_bytes = $simulated
        gated = $gated; pass = ($problems.Count -eq 0); problems = $problems; exit_code = $exitCode
        gpu_executed = [bool]($result -and $result.gpu_executed); backend = $(if ($result) { $result.backend } else { '' })
        ai_backend = $(if ($result) { $result.ai_backend } else { '' }); switch_logged = [bool]$switchLogged
        wall_seconds = [math]::Round($wall, 1); host = $result
        output_megapixels = $(if ($result -and $result.output_width) { [math]::Round($result.output_width * $result.output_height / 1e6, 1) } else { 0 })
        peak_dedicated_bytes = $watch[0]; peak_shared_bytes = $watch[1]; peak_at_ms = $watch[5]
        samples = $watch[2]; samples_on_gpu = $watch[3]
    }
}

$stateBefore = Get-LocalStateSnapshot
if (-not $WorkRoot) { $WorkRoot = Join-Path ([IO.Path]::GetTempPath()) ('rawlab-vram-gate-' + [Guid]::NewGuid().ToString('N')) }
$savedAppDataRoot = [Environment]::GetEnvironmentVariable('RAWLAB_APPDATA_ROOT', 'Process')
$failure = $null
$results = @()
$script:runIndex = 0
try {
    if ([bool]$PackageZip -eq [bool]$PackageDir) { throw 'Pass exactly one of -PackageZip or -PackageDir.' }
    if (-not [Environment]::Is64BitProcess) { throw 'Run the gate from 64-bit PowerShell.' }
    $Raw = Split-List $Raw
    $Flows = Split-List $Flows
    foreach ($flow in $Flows) { if ($flow -notin @('photo', 'hdr', 'ai-fast', 'ai-quality')) { throw "Unknown flow: $flow" } }
    foreach ($required in @($GateHost) + $Raw + @($BaselineRaw | Where-Object { $_ })) {
        if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "Input not found: $required" }
    }
    if (@($Flows | Where-Object { $_ -like 'ai-*' }).Count -gt 0) {
        if (-not $ModelDir -or -not (Test-Path -LiteralPath (Join-Path $ModelDir 'manifest.json') -PathType Leaf)) {
            throw "The ai-* flows need -ModelDir with manifest.json: $ModelDir"
        }
        $script:model = (Resolve-Path -LiteralPath $ModelDir).Path.TrimEnd('\', '/')
    }
    if ($CeilingBytes -eq 0 -or $SimulatedVramBytes -eq 0) { throw 'The gate needs a simulated size and a ceiling.' }
    New-Item -ItemType Directory -Force $OutDir | Out-Null
    $OutDir = (Resolve-Path -LiteralPath $OutDir).Path
    $package = Join-Path $WorkRoot 'pkg'
    New-Item -ItemType Directory -Force $package | Out-Null
    $isolatedAppData = (New-Item -ItemType Directory -Force (Join-Path $WorkRoot 'appdata')).FullName
    [Environment]::SetEnvironmentVariable('RAWLAB_APPDATA_ROOT', $isolatedAppData, 'Process')
    if ($PackageZip) {
        Expand-Archive -LiteralPath $PackageZip -DestinationPath $package -Force
        $dll = Get-ChildItem -LiteralPath $package -Recurse -Filter 'sony2fuji.dll' | Select-Object -First 1
        if (-not $dll) { throw 'sony2fuji.dll not found in the package ZIP.' }
        $package = $dll.DirectoryName
    } else {
        if (-not (Test-Path -LiteralPath (Join-Path $PackageDir 'sony2fuji.dll'))) { throw "sony2fuji.dll not found in $PackageDir" }
        # Native DLLs only; the managed app is not needed and the source directory stays untouched.
        Get-ChildItem -LiteralPath $PackageDir -Filter '*.dll' -File | Copy-Item -Destination $package
    }
    # Beside the packaged DLLs: Windows searches the system directory before PATH.
    $script:hostExe = Join-Path $package 'windows_vram_gate_host.exe'
    Copy-Item -LiteralPath $GateHost -Destination $script:hostExe -Force

    $gpu = (Get-CimInstance Win32_VideoController | Where-Object { $_.Name -match 'NVIDIA|AMD|Radeon|Intel\(R\) Arc' } |
        ForEach-Object { "$($_.Name) driver $($_.DriverVersion)" }) -join '; '
    $desktop = [RawLabGpuMemory]::AdapterDedicated()
    Write-Output ('GATE: {0}, {1}; desktop dedicated usage before runs {2:N2} GiB; switch {3:N2} GiB; ceiling {4:N2} GiB' -f
        $env:COMPUTERNAME, $gpu, ($desktop[0] / 1GB), ($SimulatedVramBytes / 1GB), ($CeilingBytes / 1GB))

    $plan = @()
    foreach ($rawPath in $Raw) { foreach ($flow in $Flows) { $plan += ,@($flow, $rawPath, $SimulatedVramBytes, 'sim') } }
    if ($BaselineRaw) { foreach ($flow in $Flows) { $plan += ,@($flow, $BaselineRaw, [uint64]0, 'baseline') } }
    foreach ($entry in $plan) {
        $row = Invoke-GateRun $entry[0] $entry[1] $entry[2] $entry[3]
        $results += $row
        $verdict = if (-not $row.gated) { 'INFO' } elseif ($row.pass) { 'PASS' } else { 'FAIL' }
        Write-Output ('{0}: {1,-10} {2,-60} {3,6:N1}MP gpu={4} {5,7:N1}s dedicated={6:N2}GiB shared={7:N2}GiB samples={8} {9}' -f
            $verdict, $row.flow, $row.raw, $row.output_megapixels, $row.gpu_executed, $row.wall_seconds,
            ($row.peak_dedicated_bytes / 1GB), ($row.peak_shared_bytes / 1GB), $row.samples, ($row.problems -join '; '))
    }
    $summary = [ordered]@{
        computer = $env:COMPUTERNAME; gpu = $gpu; desktop_dedicated_bytes = $desktop[0]
        simulated_vram_bytes = $SimulatedVramBytes; ceiling_bytes = $CeilingBytes; sample_ms = $SampleMilliseconds
        runs = $results
    }
    [IO.File]::WriteAllText((Join-Path $OutDir 'results.json'), ($summary | ConvertTo-Json -Depth 12), (New-Object Text.UTF8Encoding $false))
    $failed = @($results | Where-Object { $_.gated -and -not $_.pass })
    if ($failed.Count -gt 0) { $failure = "$($failed.Count) gated run(s) failed: " + (($failed | ForEach-Object { $_.name }) -join ', ') }
} catch {
    $failure = $_
} finally {
    [Environment]::SetEnvironmentVariable('RAWLAB_APPDATA_ROOT', $savedAppDataRoot, 'Process')
    for ($attempt = 1; (Test-Path -LiteralPath $WorkRoot) -and $attempt -le 3; $attempt++) {
        if ($attempt -gt 1) { Start-Sleep -Seconds 2 }
        Remove-Item -LiteralPath $WorkRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path -LiteralPath $WorkRoot) {
        $message = "Cleanup failed; remove $WorkRoot manually."
        if ($failure) { Write-Error $message -ErrorAction Continue } else { $failure = $message }
    }
}
$stateDiff = @(Compare-Object -ReferenceObject $stateBefore -DifferenceObject @(Get-LocalStateSnapshot) |
    ForEach-Object { '{0} {1}' -f $(if ($_.SideIndicator -eq '<=') { 'before' } else { 'after ' }), $_.InputObject })
if ($stateDiff.Count -gt 0) {
    $failure = "$env:LOCALAPPDATA\RawLab changed during the gate:`n  $(($stateDiff | Select-Object -First 20) -join "`n  ")`n$failure"
}
if ($failure) {
    Write-Error "FAIL: $failure" -ErrorAction Continue
    exit 1
}
Write-Output "PASS: all gated runs within $('{0:N2}' -f ($CeilingBytes / 1GB)) GiB dedicated; results in $OutDir"
