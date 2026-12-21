<#
.SYNOPSIS
  Windows 8 GB GPU release gate (#909): runs heavy full-resolution flows with RawLab sizing itself
  for an 8 GB card and fails when the process's peak dedicated GPU memory passes the ceiling.
  Windows PowerShell 5.1 compatible; keep this file ASCII.

.DESCRIPTION
  A ballast process cannot shrink a large card: WDDM pages idle allocations to system memory and
  every process keeps seeing nearly the whole DXGI budget. The gate therefore has two parts:
    1. SONY2FUJI_SIMULATED_VRAM_BYTES (default 8 GiB) makes the native core size the D3D11 photo and
       HDR resident budgets as if the card had that much; the core logs one stderr line when the
       switch is active, and the gate requires it. The DirectML budget it also caps is only reported
       (device list, diagnostics, out-of-memory messages): no AI allocation depends on it, so ai-*
       peaks are the AI flows' real allocations on any card.
    2. While each flow runs, the gate samples this host's
       \GPU Process Memory(pid_<pid>_*)\Dedicated Usage and \Shared Usage counters (PDH, English
       names, every -SampleMilliseconds) and records the peaks. A fresh query per sample picks up
       the instances that appear once the process creates a device; a sample costs about 4 ms and
       the loop subtracts it. The default is 50 ms because resident 36 MP renders hold their peak
       for well under 250 ms: at 250 ms the same K-1 heal read 0.83 or 1.23 GiB and Auto runs read
       0.01 GiB, at 50 ms every repeat read the same peak (DESKTOP-216, 2026-12-18; the 15.6 ms
       timer tick makes the real interval median 63 ms, max 85 ms). A peak shorter than one
       interval can still be missed.
  Flows (one process each, windows_vram_gate_host.exe from the same build tree as the package,
  copied beside the packaged DLLs so it binds the packaged sony2fuji.dll and AI runtime):
    photo : full-resolution SDR JPEG export, GPU Force (D3D11 photo pipeline);
    hdr   : full-resolution HDR decode, HDR render under GPU Force, ISO/XMP HDR JPEG export;
    ai-fast, ai-quality : DirectML AI denoise preparation in the app's fast (Ansel, the default) or
            quality (DualDn RAW) mode on the external -ModelDir, then the full-resolution SDR export
            under GPU Force.
    mask, heal : full-resolution SDR JPEG export under GPU Force of the edit state RawLab for
            Windows commits for an export with one linear-gradient local mask, or one auto-source
            heal spot (the JSON below is CanonicalEditRecipe.EncodeState output, passed through
            sony2fuji_apply_params_json exactly as the app's non-interactive CommitSdr does).
    photo-auto, mask-auto, heal-auto : the same photo, mask, and heal exports under GPU Auto. Each
            runs with the switch (gated) and once more without it (ref, paired by run pair and full
            input path); the gate records the backend that really ran and compares the two JPEGs
            (dimensions, mean absolute difference, share of pixels off by more than 4).
  Pass criteria (matching docs/process/release-packaging-guide.md):
    - Force flows (photo, hdr, ai-fast, ai-quality, mask, heal with the switch) pass when the run
      succeeds without timing out (result.ok is true), the host process exits with code 0, the GPU
      really executed it (D3D11 backend with no fallback; for ai-* also a DirectML-only producer
      with no CPU), SDR photo-planned flows report execution_tier in -ExpectedTiers (default
      T0/T1/T2, never T3 or not_planned), the switch line was logged to stderr, at least one sample
      saw the process on the GPU, peak dedicated GPU memory is greater than 0 for GPU-executed runs,
      and peak dedicated usage is at most -CeilingBytes.
    - Auto flows (photo-auto, mask-auto, heal-auto with the switch) pass when the run succeeds
      without timing out (result.ok is true), the host process exits with code 0, execution_tier is
      in -ExpectedTiers (default T0/T1/T2; silent T3 CPU fallback fails the gate), and its output
      matches its paired un-switched reference run (reference succeeds with exit code 0, identical
      dimensions, mean absolute difference <= 0.5/255, and share of pixels off by >4 <= 0.1%).
      Dedicated-memory sampling, switch-line, and VRAM ceiling assertions apply strictly to Force
      flows; hdr is exempt from execution_tier checks until HDR uses the shared tier planner.
  A failure on a Force mask/heal flow that matches a known issue (falling off D3D11, #928) is
  labelled [known issue #928] in the output and results.json only when the frame's pixels * 12 B
  exceeds the simulated resident budget (clamp(SimulatedVramBytes / 16, 16 MiB, 1 GiB), 512 MiB at
  8 GiB), so smaller frames such as the K-1 control cannot be mislabelled; the label never changes
  the verdict.
  Default ceiling: the simulated size times the DXGI budget share measured on DESKTOP-216
  (47860 / 48628 MiB), minus the idle desktop's 0.86 GiB, rounded down to 0.25 GiB; 7.0 GiB at 8 GiB
  (see docs/process/release-packaging-guide.md). An explicit -CeilingBytes wins.
  -BaselineRaw runs each non-auto flow once more without the switch, reported for reference, not
  gated.
  -Physical (#1038) runs on a card that really has at most -MaxPhysicalVramBytes (default 8 GiB)
  instead of simulating one: the switch is never set and its line must not appear, the gate host
  lists the hardware adapters in RawLab's own order (dedicated memory, first with a D3D11 device)
  and the gate refuses a larger card, and the default ceiling is that adapter's DXGI local budget
  minus the desktop's dedicated usage on it before the runs, rounded down to 0.25 GiB. Auto flows
  pair with a GPU Off run of the same edit (the CPU reference) instead of an un-switched run, so
  banding seams and driver paging artefacts show as pixel differences. The same pass criteria
  apply otherwise; -BaselineRaw is rejected because every run is already un-switched. The
  simulated mode stays the release gate.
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
    [string[]]$ExpectedTiers = @('T0', 'T1', 'T2'),
    [uint64]$SimulatedVramBytes = 8589934592,
    [uint64]$CeilingBytes = 0,
    [string]$BaselineRaw = '',
    [switch]$Physical,
    [uint64]$MaxPhysicalVramBytes = 8589934592,
    [int]$SampleMilliseconds = 50,
    [int]$TimeoutMinutes = 30,
    [string]$WorkRoot = ''
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

function Split-List([string[]]$values) {
    return @($values | ForEach-Object { $_ -split ';' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}

function Get-LocalStateSnapshot {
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
    const uint PDH_CSTATUS_VALID_DATA = 0, PDH_CSTATUS_NEW_DATA = 1;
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
                if (item.Value.Status == PDH_CSTATUS_VALID_DATA || item.Value.Status == PDH_CSTATUS_NEW_DATA)
                    total += item.Value.Large;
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

    public static long[] AdapterDedicated(string instance) {
        IntPtr query;
        if (PdhOpenQueryW(null, IntPtr.Zero, out query) != 0) return new long[] { 0, 0 };
        try {
            IntPtr counter;
            if (PdhAddEnglishCounterW(query, @"\GPU Adapter Memory(" + instance + @")\Dedicated Usage", IntPtr.Zero, out counter) != 0 ||
                PdhCollectQueryData(query) != 0)
                return new long[] { 0, 0 };
            return Sum(counter);
        } finally { PdhCloseQuery(query); }
    }

    // {peakDedicated, peakShared, samples, samplesOnGpu, timedOut, peakAtMs}; one CSV line per sample.
    // samplesOnGpu counts samples with a valid, non-zero dedicated reading.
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
                if (value[0] > 0) onGpu++;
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

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
public static class RawLabImageCompare {
    // {meanAbsDiff (0-255), fractionOfPixelsOffByMoreThan4, widthA, heightA, widthB, heightB};
    // the first two are -1 when the sizes differ.
    public static double[] Compare(string pathA, string pathB) {
        using (Bitmap a = new Bitmap(pathA))
        using (Bitmap b = new Bitmap(pathB)) {
            if (a.Width != b.Width || a.Height != b.Height)
                return new double[] { -1, -1, a.Width, a.Height, b.Width, b.Height };
            Rectangle rect = new Rectangle(0, 0, a.Width, a.Height);
            BitmapData da = a.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format24bppRgb);
            BitmapData db = b.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format24bppRgb);
            try {
                int rowBytes = a.Width * 3;
                byte[] ra = new byte[rowBytes], rb = new byte[rowBytes];
                long sum = 0, over = 0;
                for (int y = 0; y < a.Height; y++) {
                    Marshal.Copy(new IntPtr(da.Scan0.ToInt64() + (long)y * da.Stride), ra, 0, rowBytes);
                    Marshal.Copy(new IntPtr(db.Scan0.ToInt64() + (long)y * db.Stride), rb, 0, rowBytes);
                    for (int x = 0; x < rowBytes; x += 3) {
                        int d0 = Math.Abs(ra[x] - rb[x]), d1 = Math.Abs(ra[x + 1] - rb[x + 1]), d2 = Math.Abs(ra[x + 2] - rb[x + 2]);
                        sum += d0 + d1 + d2;
                        if (d0 > 4 || d1 > 4 || d2 > 4) over++;
                    }
                }
                double pixels = (double)a.Width * a.Height;
                return new double[] { sum / (3 * pixels), over / pixels, a.Width, a.Height, b.Width, b.Height };
            } finally { a.UnlockBits(da); b.UnlockBits(db); }
        }
    }
}
'@

function ConvertTo-JsonPath([string]$path) { return $path.Replace('\', '/') }

$script:editStates = @{
    mask = '{"schema_version":22,"x3f_mode":"normal-v1","processing":{"family":"rawlab","version":4,"quality":"standard"},"input":{"type":"raw"},"edits":{"exposure":{"mode":"preview","ev":0,"brightness":1},"white_balance":{"mode":"camera"},"look":{"path":null,"strength":1},"geometry":{"crop":{"x":0,"y":0,"width":1,"height":1},"quarter_turns":0,"flip_horizontal":false,"flip_vertical":false,"straighten_degrees":0,"perspective":{"horizontal":0,"vertical":0}},"tone":{"contrast":1,"saturation":1,"highlights":0,"shadows":0,"s_curve":0,"black_point":0,"white_point":0,"curve":{"mode":"legacy","points":[]}},"color":{"vibrance":0},"color_grading":{"shadows":{"hue":0,"saturation":0},"midtones":{"hue":0,"saturation":0},"highlights":{"hue":0,"saturation":0}},"detail":{"sharpening":0},"hsl":{"hue":[0,0,0,0,0,0,0,0],"saturation":[0,0,0,0,0,0,0,0],"lightness":[0,0,0,0,0,0,0,0]},"effects":{"vignette_amount":0,"vignette_midpoint":50,"vignette_roundness":0,"vignette_feather":50,"vignette_highlights":0,"grain_amount":0,"grain_size":25,"grain_roughness":50,"clarity":0,"dehaze":0},"denoise":{"raw_level":0,"chroma_mode":0,"wavelet":{"enabled":false,"luma":0,"chroma":46,"coarse":50}},"lens_correction":{"distortion":false,"tca":false,"vignetting":false,"auto_crop":true},"ai_denoise_blend":1,"local_masks":{"layers":[{"id":"gate-sky","name":"Sky","enabled":true,"inverted":false,"amount":100,"components":[{"id":"gate-linear","kind":"linear_gradient","op":"add","enabled":true,"inverted":false,"opacity":100,"linear":{"start":{"x":0.5,"y":0},"end":{"x":0.5,"y":0.6},"feather":80}}],"adjustments":{"exposure_ev":-0.4,"contrast":0,"highlights":0,"shadows":0,"black_point":0,"white_point":0,"temperature":0,"tint":0,"saturation":0,"hue_shift":0,"texture":0,"clarity":0,"dehaze":0.2,"sharpening":0,"denoise":0,"tone_curve":{"mode":"legacy","points":[]}}}]}}}'
    heal = '{"schema_version":22,"x3f_mode":"normal-v1","processing":{"family":"rawlab","version":4,"quality":"standard"},"input":{"type":"raw"},"edits":{"exposure":{"mode":"preview","ev":0,"brightness":1},"white_balance":{"mode":"camera"},"look":{"path":null,"strength":1},"geometry":{"crop":{"x":0,"y":0,"width":1,"height":1},"quarter_turns":0,"flip_horizontal":false,"flip_vertical":false,"straighten_degrees":0,"perspective":{"horizontal":0,"vertical":0}},"tone":{"contrast":1,"saturation":1,"highlights":0,"shadows":0,"s_curve":0,"black_point":0,"white_point":0,"curve":{"mode":"legacy","points":[]}},"color":{"vibrance":0},"color_grading":{"shadows":{"hue":0,"saturation":0},"midtones":{"hue":0,"saturation":0},"highlights":{"hue":0,"saturation":0}},"detail":{"sharpening":0},"hsl":{"hue":[0,0,0,0,0,0,0,0],"saturation":[0,0,0,0,0,0,0,0],"lightness":[0,0,0,0,0,0,0,0]},"effects":{"vignette_amount":0,"vignette_midpoint":50,"vignette_roundness":0,"vignette_feather":50,"vignette_highlights":0,"grain_amount":0,"grain_size":25,"grain_roughness":50,"clarity":0,"dehaze":0},"denoise":{"raw_level":0,"chroma_mode":0,"wavelet":{"enabled":false,"luma":0,"chroma":46,"coarse":50}},"lens_correction":{"distortion":false,"tca":false,"vignetting":false,"auto_crop":true},"ai_denoise_blend":1,"spot_heal":{"items":[{"id":"gate-spot","mode":"heal","shape":"circle","source_mode":"auto","enabled":true,"radius":0.03,"feather":50,"opacity":100,"target":{"x":0.7,"y":0.5}}]}}}'
}
$script:autoMaxMeanAbsDiff = 0.5
$script:autoMaxPixelsOver4Fraction = 0.001

$script:knownIssues = @(
    @{
        flows = @('mask', 'heal')
        issue = '#928'
        pattern = 'Pre-look linear stages require full Direct3D 11 resident buffers|Local masks workspace exceeds Direct3D 11 resident budget'
        requires_resident_budget_exceeded = $true
    }
)

function Get-SimulatedResidentBudget([uint64]$simulatedVramBytes) {
    $floor = [uint64]16MB
    $cap = [uint64]1GB
    $share = [uint64](([decimal]$simulatedVramBytes - ([decimal]$simulatedVramBytes % 16)) / 16)
    if ($share -lt $floor) { return $floor }
    if ($share -gt $cap) { return $cap }
    return $share
}

function Get-HostInt64($hostObj, [string]$name) {
    if ($null -eq $hostObj) { return [int64]0 }
    if ($hostObj -is [Collections.IDictionary]) {
        if ($hostObj.Contains($name) -and $null -ne $hostObj[$name]) { return [int64]$hostObj[$name] }
        return [int64]0
    }
    $prop = $hostObj.PSObject.Properties[$name]
    if ($prop -and $null -ne $prop.Value) { return [int64]$prop.Value }
    return [int64]0
}

function Get-HostString($hostObj, [string]$name) {
    if ($null -eq $hostObj) { return '' }
    if ($hostObj -is [Collections.IDictionary]) {
        if ($hostObj.Contains($name) -and $null -ne $hostObj[$name]) { return [string]$hostObj[$name] }
        return ''
    }
    $prop = $hostObj.PSObject.Properties[$name]
    if ($prop -and $null -ne $prop.Value) { return [string]$prop.Value }
    return ''
}

function Get-RowPixels($row) {
    if (-not $row -or -not $row.host) { return [uint64]0 }
    $sw = Get-HostInt64 $row.host 'source_width'
    $sh = Get-HostInt64 $row.host 'source_height'
    if ($sw -gt 0 -and $sh -gt 0) { return ([uint64]$sw * [uint64]$sh) }
    $ow = Get-HostInt64 $row.host 'output_width'
    $oh = Get-HostInt64 $row.host 'output_height'
    if ($ow -gt 0 -and $oh -gt 0) { return ([uint64]$ow * [uint64]$oh) }
    return [uint64]0
}

function Resolve-KnownIssue($row, [uint64]$framePixels) {
    if (-not $row -or -not $row.gated -or $row.pass -or -not $row.host) { return '' }
    $text = '{0} {1}' -f $row.host.error, $row.host.gpu_error
    $planning = Get-HostInt64 $row 'planning_vram_bytes'
    if ($planning -le 0) { $planning = Get-HostInt64 $row 'simulated_vram_bytes' }
    if ($planning -le 0) { return '' }
    $residentBudget = Get-SimulatedResidentBudget ([uint64]$planning)
    $frameRgbBytes = [decimal]$framePixels * 12
    foreach ($known in $script:knownIssues) {
        if ($known.flows -notcontains $row.flow) { continue }
        if ($text -notmatch $known.pattern) { continue }
        if ($known.requires_resident_budget_exceeded) {
            if ($framePixels -eq 0 -or $frameRgbBytes -le [decimal]$residentBudget) { continue }
        }
        return $known.issue
    }
    return ''
}

function Find-AutoReference($row, $allResults) {
    if (-not $row -or -not $allResults) { return $null }
    if ($row.pair_id -gt 0) {
        return ($allResults | Where-Object {
            $_.label -eq 'ref' -and $_.pair_id -eq $row.pair_id -and $_.flow -eq $row.flow -and $_.raw_path -eq $row.raw_path
        } | Select-Object -First 1)
    }
    return ($allResults | Where-Object {
        $_.label -eq 'ref' -and $_.flow -eq $row.flow -and $_.raw_path -eq $row.raw_path
    } | Select-Object -First 1)
}

function New-Recipe([string]$flow, [string]$rawPath, [string]$output) {
    $edit = $flow -replace '-auto$', ''
    if ($script:editStates.ContainsKey($edit)) { return $script:editStates[$edit] }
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

function Invoke-GateRun([string]$flow, [string]$rawPath, [uint64]$simulated, [string]$label, [int]$pairId = 0) {
    $index = $script:runIndex
    $runDir = Join-Path $WorkRoot ("run-" + $index)
    $script:runIndex++
    New-Item -ItemType Directory -Force $runDir | Out-Null
    $output = Join-Path $runDir 'out.jpg'
    $recipePath = Join-Path $runDir 'recipe.json'
    [IO.File]::WriteAllText($recipePath, (New-Recipe $flow $rawPath $output), (New-Object Text.UTF8Encoding $false))
    $hostFlow = if ($flow -like 'ai-*') { 'ai' } elseif ($flow -like '*-auto' -and $Physical -and $label -eq 'ref') { 'photo-cpu' }
        elseif ($flow -like '*-auto') { 'photo-auto' } elseif ($script:editStates.ContainsKey($flow)) { 'photo' } else { $flow }
    $arguments = '{0} "{1}" "{2}" "{3}"' -f $hostFlow, $recipePath, $rawPath, $output
    if ($hostFlow -eq 'ai') { $arguments += (' "{0}" "{1}"' -f $script:model, (Join-Path $runDir 'ai-cache')) }
    $name = '{0:D2}-{1}-{2}-{3}' -f $index, $flow, [IO.Path]::GetFileNameWithoutExtension($rawPath), $label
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
    } finally {
        if (-not $process.HasExited) { try { $process.Kill(); $process.WaitForExit() } catch { } }
        $process.Dispose()
    }
    $wall = ((Get-Date) - $started).TotalSeconds
    [IO.File]::WriteAllText((Join-Path $OutDir "$name.stderr.log"), $stderr, (New-Object Text.UTF8Encoding $false))
    $hostLine = @($stdout -split "`r?`n" | Where-Object { $_.StartsWith('{') }) | Select-Object -Last 1
    $result = $null
    if ($hostLine) { $result = $hostLine | ConvertFrom-Json }
    $switchLogged = $stderr -match ('SONY2FUJI_SIMULATED_VRAM_BYTES={0} active' -f $simulated)
    $isAuto = $hostFlow -eq 'photo-auto' -or $hostFlow -eq 'photo-cpu'
    $gated = $simulated -gt 0 -or $label -eq 'real'
    $problems = @()
    if ($watch[4] -eq 1) { $problems += "timed out after $TimeoutMinutes min" }
    if (-not $result) { $problems += "no result line (exit $exitCode)" }
    elseif (-not $result.ok) { $problems += "failed at $($result.stage): $($result.error) $($result.gpu_error)".Trim() }
    elseif (-not $isAuto -and -not $result.gpu_executed) {
        $problems += "GPU did not execute (backend=$($result.backend), fallback=$($result.gpu_fallback_reason), ai=$($result.ai_backend))"
    }
    elseif (-not $isAuto -and [uint64]$watch[0] -eq 0) {
        $problems += 'the GPU executed but no valid dedicated-memory sample was read'
    }
    if ($result -and $result.ok -and $exitCode -ne 0) { $problems += "host exited with $exitCode after reporting success" }
    $execTier = Get-HostString $result 'execution_tier'
    $plannedTier = Get-HostString $result 'planned_tier'
    $tierRetries = Get-HostInt64 $result 'tier_retries'
    $bandHeight = Get-HostInt64 $result 'band_height'
    $haloRows = Get-HostInt64 $result 'halo_rows'
    $plannedPeakBytes = Get-HostInt64 $result 'planned_peak_bytes'
    $budgetBytes = Get-HostInt64 $result 'budget_bytes'
    $isPhotoPlanned = $flow -ne 'hdr' -and $hostFlow -ne 'photo-cpu'
    if ($isPhotoPlanned -and $result -and $result.ok) {
        if (-not $execTier) {
            $problems += 'missing execution_tier from host report'
        } elseif ($execTier -eq 'T3') {
            $problems += "unexpected execution tier T3 (silent CPU fallback; expected $($ExpectedTiers -join '/'), fallback=$($result.gpu_fallback_reason), retries=$tierRetries)"
        } elseif ($execTier -notin @('T0', 'T1', 'T2')) {
            $problems += "unexpected execution tier $execTier (expected T0/T1/T2, planned=$plannedTier, retries=$tierRetries)"
        } elseif ($gated -and ($ExpectedTiers -notcontains $execTier)) {
            $problems += "unexpected execution tier $execTier (expected $($ExpectedTiers -join '/'), planned=$plannedTier, retries=$tierRetries)"
        }
    }
    if (-not $isAuto) {
        if ($simulated -gt 0 -and -not $switchLogged) { $problems += 'switch line missing from stderr' }
        if ($Physical -and $stderr -match 'SONY2FUJI_SIMULATED_VRAM_BYTES=\d+ active') { $problems += 'switch active in physical mode' }
        if ($watch[3] -eq 0) { $problems += 'no GPU memory sample saw the process' }
        if ($gated -and [uint64]$watch[0] -gt $CeilingBytes) {
            $problems += ('peak dedicated {0:N2} GiB above ceiling {1:N2} GiB' -f ($watch[0] / 1GB), ($CeilingBytes / 1GB))
        }
    }
    $outputPath = $(if ($result -and $result.ok -and $exitCode -eq 0 -and (Test-Path -LiteralPath $output -PathType Leaf)) { $output } else { '' })
    $row = [ordered]@{
        name = $name; flow = $flow; raw = [IO.Path]::GetFileName($rawPath); raw_path = $rawPath
        run_index = $index; pair_id = $pairId; simulated_vram_bytes = $simulated
        planning_vram_bytes = $(if ($simulated -gt 0) { $simulated } else { $script:physicalDedicated })
        gated = $gated; pass = ($problems.Count -eq 0); problems = $problems; known_issue = ''; exit_code = $exitCode
        label = $label; output_path = $outputPath; compare = $null
        gpu_executed = [bool]($result -and $result.gpu_executed); backend = $(if ($result) { $result.backend } else { '' })
        execution_tier = $execTier; planned_tier = $plannedTier; tier_retries = $tierRetries
        band_height = $bandHeight; halo_rows = $haloRows
        planned_peak_bytes = $plannedPeakBytes; budget_bytes = $budgetBytes
        ai_backend = $(if ($result) { $result.ai_backend } else { '' }); switch_logged = [bool]$switchLogged
        wall_seconds = [math]::Round($wall, 1); host = $result
        output_megapixels = $(if ($result -and $result.output_width) { [math]::Round($result.output_width * $result.output_height / 1e6, 1) } else { 0 })
        peak_dedicated_bytes = $watch[0]; peak_shared_bytes = $watch[1]; peak_at_ms = $watch[5]
        samples = $watch[2]; samples_on_gpu = $watch[3]
    }
    $rowPixels = Get-RowPixels $row
    if ($rowPixels -gt 0) {
        $script:framePixelsByPath[$rawPath] = $rowPixels
    } elseif ($script:framePixelsByPath.ContainsKey($rawPath)) {
        $rowPixels = [uint64]$script:framePixelsByPath[$rawPath]
    }
    $row.known_issue = Resolve-KnownIssue $row $rowPixels
    return $row
}

$stateBefore = Get-LocalStateSnapshot
if (-not $WorkRoot) { $WorkRoot = Join-Path ([IO.Path]::GetTempPath()) ('rawlab-vram-gate-' + [Guid]::NewGuid().ToString('N')) }
$savedAppDataRoot = [Environment]::GetEnvironmentVariable('RAWLAB_APPDATA_ROOT', 'Process')
$failure = $null
$results = @()
$script:runIndex = 0
$script:framePixelsByPath = @{}
$script:physicalDedicated = [uint64]0
$adapter = $null
try {
    if ([bool]$PackageZip -eq [bool]$PackageDir) { throw 'Pass exactly one of -PackageZip or -PackageDir.' }
    if (-not [Environment]::Is64BitProcess) { throw 'Run the gate from 64-bit PowerShell.' }
    $Raw = Split-List $Raw
    $Flows = Split-List $Flows
    $ExpectedTiers = Split-List $ExpectedTiers
    $known = @('photo', 'photo-auto', 'hdr', 'ai-fast', 'ai-quality', 'mask', 'heal', 'mask-auto', 'heal-auto')
    foreach ($flow in $Flows) { if ($flow -notin $known) { throw "Unknown flow: $flow" } }
    if ($ExpectedTiers.Count -eq 0) { throw 'ExpectedTiers must contain at least one of T0, T1, T2.' }
    $validTiers = @('T0', 'T1', 'T2')
    foreach ($tier in $ExpectedTiers) { if ($tier -notin $validTiers) { throw "Unsupported ExpectedTiers entry: $tier (allowed: T0, T1, T2)" } }
    foreach ($required in @($GateHost) + $Raw + @($BaselineRaw | Where-Object { $_ })) {
        if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "Input not found: $required" }
    }
    if (@($Flows | Where-Object { $_ -like 'ai-*' }).Count -gt 0) {
        if (-not $ModelDir -or -not (Test-Path -LiteralPath (Join-Path $ModelDir 'manifest.json') -PathType Leaf)) {
            throw "The ai-* flows need -ModelDir with manifest.json: $ModelDir"
        }
        $script:model = (Resolve-Path -LiteralPath $ModelDir).Path.TrimEnd('\', '/')
    }
    if ($Physical -and $BaselineRaw) { throw '-BaselineRaw has no meaning with -Physical: every run is un-switched.' }
    if (-not $Physical -and $SimulatedVramBytes -eq 0) { throw 'The gate needs a simulated size.' }
    if (-not $Physical -and $CeilingBytes -eq 0) {
        # DXGI budget share and idle desktop usage measured on DESKTOP-216 (2026-12-17).
        $quarter = [uint64]256MB
        $derived = [double]$SimulatedVramBytes * 47860 / 48628 - 0.86 * 1GB
        if ($derived -lt $quarter) { throw "-SimulatedVramBytes $SimulatedVramBytes leaves no room for a ceiling; pass -CeilingBytes." }
        $CeilingBytes = [uint64]([math]::Floor($derived / $quarter)) * $quarter
    }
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
        Get-ChildItem -LiteralPath $PackageDir -Filter '*.dll' -File | Copy-Item -Destination $package
    }
    # Beside the packaged DLLs: Windows searches the system directory before PATH.
    $script:hostExe = Join-Path $package 'windows_vram_gate_host.exe'
    Copy-Item -LiteralPath $GateHost -Destination $script:hostExe -Force

    $gpu = (Get-CimInstance Win32_VideoController | Where-Object { $_.Name -match 'NVIDIA|AMD|Radeon|Intel\(R\) Arc' } |
        ForEach-Object { "$($_.Name) driver $($_.DriverVersion)" }) -join '; '
    if ($Physical) {
        $listing = @(& $script:hostExe adapters 2>&1 | ForEach-Object { "$_" })
        $listLine = @($listing | Where-Object { $_.StartsWith('{') }) | Select-Object -Last 1
        if (-not $listLine) { throw "Gate host listed no adapters: $($listing -join ' ')" }
        $adapter = @(($listLine | ConvertFrom-Json).adapters | Where-Object { $_.selected }) | Select-Object -First 1
        if (-not $adapter) { throw "No hardware adapter creates a Direct3D 11 device: $listLine" }
        if (-not $adapter.has_budget -or [uint64]$adapter.budget_bytes -eq 0) { throw "No DXGI local budget for $($adapter.name)" }
        if ([uint64]$adapter.dedicated_bytes -gt $MaxPhysicalVramBytes) {
            throw ('{0} has {1:N2} GiB dedicated, above -MaxPhysicalVramBytes {2:N2} GiB; RawLab would plan against this card.' -f
                $adapter.name, ([uint64]$adapter.dedicated_bytes / 1GB), ($MaxPhysicalVramBytes / 1GB))
        }
        $script:physicalDedicated = [uint64]$adapter.dedicated_bytes
        $desktop = [RawLabGpuMemory]::AdapterDedicated(('luid_0x{0:X8}_0x{1:X8}_phys_*' -f [uint32]$adapter.luid_high, [uint32]$adapter.luid_low))
        if ($CeilingBytes -eq 0) {
            $quarter = [uint64]256MB
            $derived = [double]$adapter.budget_bytes - [double]$desktop[0]
            if ($derived -lt $quarter) { throw ('DXGI budget {0:N2} GiB leaves no room for a ceiling; pass -CeilingBytes.' -f ($adapter.budget_bytes / 1GB)) }
            $CeilingBytes = [uint64]([math]::Floor($derived / $quarter)) * $quarter
        }
        Write-Output ('GATE: {0}, {1}; physical adapter {2}, {3:N2} GiB dedicated, DXGI budget {4:N2} GiB; desktop dedicated usage on it before runs {5:N2} GiB; ceiling {6:N2} GiB' -f
            $env:COMPUTERNAME, $gpu, $adapter.name, ($adapter.dedicated_bytes / 1GB), ($adapter.budget_bytes / 1GB),
            ($desktop[0] / 1GB), ($CeilingBytes / 1GB))
    } else {
        $desktop = [RawLabGpuMemory]::AdapterDedicated('*')
        Write-Output ('GATE: {0}, {1}; desktop dedicated usage before runs {2:N2} GiB; switch {3:N2} GiB; ceiling {4:N2} GiB' -f
            $env:COMPUTERNAME, $gpu, ($desktop[0] / 1GB), ($SimulatedVramBytes / 1GB), ($CeilingBytes / 1GB))
    }
    $gatedSize = $(if ($Physical) { [uint64]0 } else { $SimulatedVramBytes })
    $gatedLabel = $(if ($Physical) { 'real' } else { 'sim' })

    $plan = @()
    $pairId = 0
    foreach ($rawPath in $Raw) {
        $fullRawPath = [IO.Path]::GetFullPath($rawPath)
        foreach ($flow in $Flows) {
            if ($flow -like '*-auto') {
                $pairId++
                $plan += ,@($flow, $fullRawPath, $gatedSize, $gatedLabel, $pairId)
                $plan += ,@($flow, $fullRawPath, [uint64]0, 'ref', $pairId)
            } else {
                $plan += ,@($flow, $fullRawPath, $gatedSize, $gatedLabel, 0)
            }
        }
    }
    if ($BaselineRaw) {
        $fullBaseline = [IO.Path]::GetFullPath($BaselineRaw)
        foreach ($flow in @($Flows | Where-Object { $_ -notlike '*-auto' })) { $plan += ,@($flow, $fullBaseline, [uint64]0, 'baseline', 0) }
    }
    foreach ($entry in $plan) {
        $row = Invoke-GateRun $entry[0] $entry[1] $entry[2] $entry[3] $entry[4]
        $results += $row
        $verdict = if (-not $row.gated) { 'INFO' } elseif ($row.pass) { 'PASS' } else { 'FAIL' }
        $note = ($row.problems -join '; ')
        if ($row.known_issue) { $note = "[known issue $($row.known_issue)] $note" }
        Write-Output ('{0}: {1,-10} {2,-60} {3,-8} {4,6:N1}MP gpu={5} backend={6} tier={7} {8,7:N1}s dedicated={9:N2}GiB shared={10:N2}GiB samples={11} {12}' -f
            $verdict, $row.flow, $row.raw, $row.label, $row.output_megapixels, $row.gpu_executed, $row.backend,
            $(if ($row.execution_tier) { $row.execution_tier } else { 'none' }), $row.wall_seconds,
            ($row.peak_dedicated_bytes / 1GB), ($row.peak_shared_bytes / 1GB), $row.samples, $note)
    }
    foreach ($row in $results) {
        if (-not $row.gated -or $row.pass -or $row.known_issue) { continue }
        $pixels = Get-RowPixels $row
        if ($pixels -eq 0 -and $script:framePixelsByPath.ContainsKey($row.raw_path)) {
            $pixels = [uint64]$script:framePixelsByPath[$row.raw_path]
        }
        $known = Resolve-KnownIssue $row $pixels
        if ($known) {
            $row.known_issue = $known
            $planning = Get-HostInt64 $row 'planning_vram_bytes'
            if ($planning -le 0) { $planning = Get-HostInt64 $row 'simulated_vram_bytes' }
            $budgetMiB = (Get-SimulatedResidentBudget ([uint64]$planning)) / 1MB
            Write-Output ('KNOWN-ISSUE: {0,-10} {1,-60} {2,-8} [known issue {3}] (frame {4:N1}MP, {5:N1} MiB/buf > {6:N1} MiB budget)' -f
                $row.flow, $row.raw, $row.label, $known, ($pixels / 1e6), (([decimal]$pixels * 12) / 1MB), $budgetMiB)
        }
    }
    foreach ($row in @($results | Where-Object { $_.label -eq $gatedLabel -and $_.flow -like '*-auto' })) {
        $reference = Find-AutoReference $row $results
        $row.compare = [ordered]@{
            reference_name = $(if ($reference) { $reference.name } else { '' })
            reference_run_index = $(if ($reference) { $reference.run_index } else { -1 })
            reference_raw_path = $(if ($reference) { $reference.raw_path } else { '' })
            reference_backend = $(if ($reference) { $reference.backend } else { '' })
        }
        if (-not $reference) {
            $row.compare.error = 'reference run is missing'
        } elseif (-not $reference.pass) {
            $row.compare.error = 'reference run failed: ' + ($reference.problems -join '; ')
        } elseif (-not $row.output_path -or -not $reference.output_path) {
            $row.compare.error = 'an export is missing'
        } else {
            try {
                $diff = [RawLabImageCompare]::Compare($row.output_path, $reference.output_path)
                $row.compare.mean_abs_diff = [math]::Round($diff[0], 4)
                $row.compare.pixels_over_4_fraction = [math]::Round($diff[1], 5)
                $row.compare.size = '{0}x{1} vs {2}x{3}' -f $diff[2], $diff[3], $diff[4], $diff[5]
                if ($diff[0] -lt 0 -or $diff[1] -lt 0) {
                    $row.compare.error = "output size mismatch ($($row.compare.size))"
                } elseif ($diff[0] -gt $script:autoMaxMeanAbsDiff -or $diff[1] -gt $script:autoMaxPixelsOver4Fraction) {
                    $row.compare.error = ('output mismatch vs reference (mean |diff| {0:N4}/255 limit {1:N4}, {2:P2} pixels off by >4 limit {3:P2})' -f
                        $diff[0], $script:autoMaxMeanAbsDiff, $diff[1], $script:autoMaxPixelsOver4Fraction)
                }
            } catch { $row.compare.error = $_.Exception.Message }
        }
        $row.compare.pass = (-not $row.compare.Contains('error'))
        if (-not $row.compare.pass) {
            $row.problems += ('reference compare failed: {0}' -f $row.compare.error)
            $row.pass = $false
        }
        $cmpVerdict = if ($row.compare.pass) { 'PASS' } else { 'FAIL' }
        Write-Output ('COMPARE: {0} {1,-10} {2,-60} {3} {4} {5:N1}s vs reference {6} {7:N1}s: {8}' -f $cmpVerdict, $row.flow, $row.raw, $gatedLabel, $row.backend,
            $row.wall_seconds, $row.compare.reference_backend, $(if ($reference) { $reference.wall_seconds } else { 0 }),
            $(if ($row.compare.Contains('error')) { $row.compare.error } else {
                'mean |diff| {0}/255, {1:P2} of pixels off by more than 4, {2}' -f $row.compare.mean_abs_diff,
                $row.compare.pixels_over_4_fraction, $row.compare.size }))
    }
    $summary = [ordered]@{
        computer = $env:COMPUTERNAME; gpu = $gpu; desktop_dedicated_bytes = $desktop[0]
        mode = $(if ($Physical) { 'physical' } else { 'simulated' }); adapter = $adapter
        simulated_vram_bytes = $gatedSize; ceiling_bytes = $CeilingBytes; sample_ms = $SampleMilliseconds
        runs = $results
    }
    [IO.File]::WriteAllText((Join-Path $OutDir 'results.json'), ($summary | ConvertTo-Json -Depth 12), (New-Object Text.UTF8Encoding $false))
    $failed = @($results | Where-Object { $_.gated -and -not $_.pass })
    if ($failed.Count -gt 0) {
        $knownCount = @($failed | Where-Object { $_.known_issue }).Count
        $failure = "$($failed.Count) gated run(s) failed ($knownCount labelled with a known issue): " +
            (($failed | ForEach-Object { if ($_.known_issue) { "$($_.name) [$($_.known_issue)]" } else { $_.name } }) -join ', ')
    }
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
Write-Output "PASS: all gated runs passed (ceiling $('{0:N2}' -f ($CeilingBytes / 1GB)) GiB dedicated); results in $OutDir"
