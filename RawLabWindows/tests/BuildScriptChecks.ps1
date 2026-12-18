[CmdletBinding()]
param([string]$BuildScript, [string]$RumTargets, [string]$SmokeScript, [string]$GateScript)
$ErrorActionPreference='Stop'
if(!$BuildScript){$BuildScript=Join-Path (Split-Path $PSScriptRoot -Parent) 'build.ps1'}
if(!$RumTargets){$RumTargets=Join-Path (Split-Path $PSScriptRoot -Parent) 'RumSdk.targets'}
if(!$SmokeScript){$SmokeScript=Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'scripts/release/smoke-windows-gpu.ps1'}
if(!$GateScript){$GateScript=Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'scripts/release/gate-windows-vram.ps1'}
$tokens=$null
$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($BuildScript,[ref]$tokens,[ref]$errors)
if($errors.Count -gt 0){throw "Build script parsing failed: $errors"}
$buildCommands=@($ast.FindAll({param($node)
    $node -is [Management.Automation.Language.CommandAst] -and
    $node.GetCommandName() -eq 'Invoke-Checked' -and
    $node.CommandElements.Count -ge 3 -and
    $node.CommandElements[2].Extent.Text.Contains("'build'") -and
    $node.CommandElements[2].Extent.Text.Contains('RawLabWindows.Tests.csproj')
},$true))
if($buildCommands.Count -ne 1){throw "Expected one executable managed-test build command; parsed $($buildCommands.Count) with code page $([Text.Encoding]::Default.CodePage)."}
if(@([IO.File]::ReadAllBytes($BuildScript) | Where-Object {$_ -gt 127}).Count -gt 0){throw 'Keep build.ps1 ASCII-safe for Windows PowerShell 5.1 ANSI decoding.'}
Write-Output 'PASS Windows PowerShell parses the managed-test build before output discovery.'
# The 8 GB GPU memory gate (#909) runs under Windows PowerShell 5.1 on the release test host, like the smoke script.
$gateTokens=$null; $gateErrors=$null
[void][Management.Automation.Language.Parser]::ParseFile($GateScript,[ref]$gateTokens,[ref]$gateErrors)
if($gateErrors.Count -gt 0){throw "gate-windows-vram.ps1 parsing failed: $gateErrors"}
if(@([IO.File]::ReadAllBytes($GateScript) | Where-Object {$_ -gt 127}).Count -gt 0){throw 'Keep gate-windows-vram.ps1 ASCII-safe for Windows PowerShell 5.1.'}
Write-Output 'PASS gate-windows-vram.ps1 parses and stays ASCII-safe.'
# The release package carries the pinned RUM SDK: build.ps1 and the project must pin the same archive.
$pins=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.AssignmentStatementAst] -and $node.Left.Extent.Text -eq '$rumSdkSha256'},$true))
$projectPin=([xml](Get-Content -LiteralPath $RumTargets -Raw)).Project.PropertyGroup.RawLabRumSdkZipSha256 | Where-Object { $_ } | Select-Object -First 1
if($pins.Count -ne 1 -or $pins[0].Right.Extent.Text.Trim("'") -ne $projectPin){throw "build.ps1 and RumSdk.targets must pin the same RUM SDK archive SHA-256."}
$publish=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.AssignmentStatementAst] -and $node.Left.Extent.Text -eq '$publish' -and $node.Operator -eq 'Equals'},$true))
if($publish.Count -ne 1 -or !$publish[0].Right.Extent.Text.Contains('$rumProperty')){throw 'The release publish must pass the RUM SDK property.'}
Write-Output 'PASS build.ps1 publishes with the RUM SDK archive pinned by RumSdk.targets.'

# Verify AI runtime decoupling and unbundled release checks in build.ps1 and smoke-windows-gpu.ps1.
$params=@($ast.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath })
if('AIDenoise' -notin $params){throw 'build.ps1 must expose -AIDenoise to compile the AI runtime without a model directory.'}
$buildText=Get-Content -LiteralPath $BuildScript -Raw
if($buildText.Contains('Release packages require -DualDnModel')){throw 'build.ps1 -ReleasePackage must no longer require -DualDnModel.'}
$assertFn=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Assert-ReleaseAIOutput'},$true))
if($assertFn.Count -ne 1){throw 'build.ps1 must define Assert-ReleaseAIOutput.'}
$assertCall=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'Assert-ReleaseAIOutput'},$true))
if($assertCall.Count -ne 1){throw 'build.ps1 must invoke Assert-ReleaseAIOutput before release packaging.'}
$analogAssertFn=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Assert-ReleaseAnalogOutput'},$true))
if($analogAssertFn.Count -ne 1){throw 'build.ps1 must define Assert-ReleaseAnalogOutput.'}
$analogAssertCall=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'Assert-ReleaseAnalogOutput'},$true))
if($analogAssertCall.Count -ne 1){throw 'build.ps1 must invoke Assert-ReleaseAnalogOutput before release packaging.'}
$vpkCall=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'Invoke-Checked' -and $node.Extent.Text.Contains('vpk.exe')},$true))
if($vpkCall.Count -ne 1 -or $assertCall[0].Extent.StartOffset -ge $vpkCall[0].Extent.StartOffset){throw 'Assert-ReleaseAIOutput must run before vpk.exe packs the release output.'}
if($analogAssertCall[0].Extent.StartOffset -ge $vpkCall[0].Extent.StartOffset){throw 'Assert-ReleaseAnalogOutput must run before vpk.exe packs the release output.'}
Write-Output 'PASS build.ps1 checks the Analog release output before packing.'

# Execute the actual Assert-ReleaseAIOutput and Analog implementations against temporary directories.
. ([scriptblock]::Create($assertFn[0].Extent.Text))
. ([scriptblock]::Create($analogAssertFn[0].Extent.Text))
function Assert-Throws([scriptblock]$Action, [string]$Expected, [string]$Failure) {
    $message=$null
    try { & $Action } catch { $message=$_.Exception.Message }
    if($null -eq $message -or !$message.Contains($Expected)){throw "$Failure (got: $message)"}
}
$tempRoot=Join-Path ([IO.Path]::GetTempPath()) ('rawlab-build-checks-' + [guid]::NewGuid().ToString('N'))
try {
    $validDir=Join-Path $tempRoot 'valid'
    New-Item -ItemType Directory -Force $validDir | Out-Null
    [IO.File]::WriteAllText((Join-Path $validDir 'ai-model-catalog.json'),'{}')
    Assert-ReleaseAIOutput $validDir

    $poisonedDir=Join-Path $tempRoot 'poisoned'
    New-Item -ItemType Directory -Force (Join-Path $poisonedDir 'AI/DualDn') | Out-Null
    [IO.File]::WriteAllText((Join-Path $poisonedDir 'ai-model-catalog.json'),'{}')
    $threw=$false
    try { Assert-ReleaseAIOutput $poisonedDir } catch { $threw=$true }
    if(!$threw){throw 'Assert-ReleaseAIOutput failed to reject a release directory containing AI/DualDn.'}

    $noCatalogDir=Join-Path $tempRoot 'no-catalog'
    New-Item -ItemType Directory -Force $noCatalogDir | Out-Null
    $threw=$false
    try { Assert-ReleaseAIOutput $noCatalogDir } catch { $threw=$true }
    if(!$threw){throw 'Assert-ReleaseAIOutput failed to reject a release directory missing ai-model-catalog.json.'}
    Write-Output 'PASS build.ps1 enforces unbundled release AI output and catalog presence.'

    $cleanDir=Join-Path $tempRoot 'analog-clean'
    New-Item -ItemType Directory -Force (Join-Path $cleanDir 'AnalogAssets') | Out-Null
    [IO.File]::WriteAllText((Join-Path $cleanDir 'AnalogAssets/film_pack_v4.rfilm'),'v4')
    [IO.File]::WriteAllText((Join-Path $cleanDir 'AnalogAssets/diffusion_catalog.roptics'),'v3')
    Assert-ReleaseAnalogOutput $cleanDir

    $missingAssetsDir=Join-Path $tempRoot 'analog-missing'
    New-Item -ItemType Directory -Force $missingAssetsDir | Out-Null
    Assert-Throws { Assert-ReleaseAnalogOutput $missingAssetsDir } 'AnalogAssets' 'Assert-ReleaseAnalogOutput failed to reject missing AnalogAssets in a release directory.'

    $legacyV3Dir=Join-Path $tempRoot 'analog-v3'
    New-Item -ItemType Directory -Force (Join-Path $legacyV3Dir 'AnalogAssets') | Out-Null
    [IO.File]::WriteAllText((Join-Path $legacyV3Dir 'AnalogAssets/film_pack_v4.rfilm'),'v4')
    [IO.File]::WriteAllText((Join-Path $legacyV3Dir 'AnalogAssets/diffusion_catalog.roptics'),'v3')
    [IO.File]::WriteAllText((Join-Path $legacyV3Dir 'AnalogAssets/film_pack_v3.rfilm'),'v3')
    Assert-Throws { Assert-ReleaseAnalogOutput $legacyV3Dir } 'film_pack_v3.rfilm' 'Assert-ReleaseAnalogOutput failed to reject legacy film_pack_v3.rfilm in a release directory.'

    $engineDir=Join-Path $tempRoot 'analog-engine'
    New-Item -ItemType Directory -Force (Join-Path $engineDir 'AnalogAssets') | Out-Null
    [IO.File]::WriteAllText((Join-Path $engineDir 'AnalogAssets/film_pack_v4.rfilm'),'v4')
    [IO.File]::WriteAllText((Join-Path $engineDir 'AnalogAssets/diffusion_catalog.roptics'),'v3')
    [IO.File]::WriteAllText((Join-Path $engineDir 'rawlab_analog.dll'),'engine')
    Assert-Throws { Assert-ReleaseAnalogOutput $engineDir } 'rawlab_analog.dll' 'Assert-ReleaseAnalogOutput failed to reject rawlab_analog.dll in a release directory.'
    Write-Output 'PASS build.ps1 enforces A6 AnalogAssets v4/v3 and rejects film_pack_v3.rfilm and rawlab_analog.dll in release output.'

    # Parse and verify smoke-windows-gpu.ps1 (ASCII-safe, external -ModelDir, rejects bundled AI\DualDn).
    $smokeTokens=$null; $smokeErrors=$null
    $smokeAst=[Management.Automation.Language.Parser]::ParseFile($SmokeScript,[ref]$smokeTokens,[ref]$smokeErrors)
    if($smokeErrors.Count -gt 0){throw "smoke-windows-gpu.ps1 parsing failed: $smokeErrors"}
    if(@([IO.File]::ReadAllBytes($SmokeScript) | Where-Object {$_ -gt 127}).Count -gt 0){throw 'Keep smoke-windows-gpu.ps1 ASCII-safe for Windows PowerShell 5.1.'}
    $smokeParams=@($smokeAst.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath })
    if('ModelDir' -notin $smokeParams){throw 'smoke-windows-gpu.ps1 must accept an external -ModelDir parameter.'}
    $smokeText=Get-Content -LiteralPath $SmokeScript -Raw
    if(!$smokeText.Contains(".TrimEnd('\', '/')")){throw 'smoke-windows-gpu.ps1 must trim trailing path separators before quoting native arguments.'}

    $extModel=Join-Path $tempRoot 'ext-model'
    New-Item -ItemType Directory -Force $extModel | Out-Null
    [IO.File]::WriteAllText((Join-Path $extModel 'manifest.json'),'{}')
    $stubFile=Join-Path $tempRoot 'stub.bin'
    [IO.File]::WriteAllText($stubFile,'stub')

    $badPkgDir=Join-Path $tempRoot 'pkg-with-model'
    New-Item -ItemType Directory -Force (Join-Path $badPkgDir 'AI/DualDn'), (Join-Path $badPkgDir 'ExifTool') | Out-Null
    foreach($f in @('RawLab.exe','sony2fuji.dll','sony2fuji.exe','onnxruntime.dll','DirectML.dll','ai-model-catalog.json','ExifTool/ExifTool.exe','AI/DualDn/manifest.json')) {
        [IO.File]::WriteAllText((Join-Path $badPkgDir $f),'x')
    }
    $badZip=Join-Path $tempRoot 'bad-model.zip'
    Compress-Archive -Path "$badPkgDir/*" -DestinationPath $badZip
    function Invoke-SmokeProbe([string[]]$Arguments, [hashtable]$EnvOverrides = $null) {
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = 'powershell.exe'
        $psi.Arguments = ($Arguments | ForEach-Object {
            $a = $_ -replace '(\\*)"','$1$1\"'
            if($a.EndsWith('\')){ $a = $a -replace '(\\+)$','$1$1' }
            '"' + $a + '"'
        }) -join ' '
        $psi.UseShellExecute = $false
        # Hosted CI runs this file under PowerShell 7, whose PSModulePath makes the child Windows PowerShell 5.1
        # load the PowerShell 7 Archive module (Expand-Archive then fails on .NET Framework). Let the child rebuild its own.
        $psi.EnvironmentVariables.Remove('PSModulePath')
        if($null -ne $EnvOverrides){
            foreach($k in $EnvOverrides.Keys){
                $v = $EnvOverrides[$k]
                if($null -eq $v){ $psi.EnvironmentVariables.Remove($k) }
                else { $psi.EnvironmentVariables[$k] = [string]$v }
            }
        }
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $p = [System.Diagnostics.Process]::Start($psi)
        try {
            $errTask = $p.StandardError.ReadToEndAsync()
            $out = $p.StandardOutput.ReadToEnd()
            $p.WaitForExit()
            [pscustomobject]@{ Code = $p.ExitCode; Output = ($out + "`n" + $errTask.Result) }
        } finally { $p.Dispose() }
    }

    $smokeWork=Join-Path $tempRoot 'smoke-work-1'
    # Pass trailing backslash on -ModelDir to exercise Tab-completed directory paths.
    $r1=Invoke-SmokeProbe @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$SmokeScript,
        '-PackageZip',$badZip,'-DualDnProbe',$stubFile,'-ModelDir',($extModel + '\'),'-ProbeRaw',$stubFile,'-CliRaw',$stubFile,'-WorkRoot',$smokeWork)
    $flat1=$r1.Output -replace '\r?\n',''
    if($r1.Code -eq 0 -or $flat1 -notmatch 'must not contain bundled AI\\DualDn'){
        throw "smoke-windows-gpu.ps1 did not reject a release ZIP containing AI\DualDn (exit=$($r1.Code)): $($r1.Output)"
    }
    if(Test-Path -LiteralPath $smokeWork){throw "smoke-windows-gpu.ps1 leaked WorkRoot: $smokeWork"}

    $noCatPkgDir=Join-Path $tempRoot 'pkg-no-catalog'
    New-Item -ItemType Directory -Force (Join-Path $noCatPkgDir 'ExifTool') | Out-Null
    foreach($f in @('RawLab.exe','sony2fuji.dll','sony2fuji.exe','onnxruntime.dll','DirectML.dll','ExifTool/ExifTool.exe')) {
        [IO.File]::WriteAllText((Join-Path $noCatPkgDir $f),'x')
    }
    $noCatZip=Join-Path $tempRoot 'bad-nocat.zip'
    Compress-Archive -Path "$noCatPkgDir/*" -DestinationPath $noCatZip
    $smokeWork2=Join-Path $tempRoot 'smoke-work-2'
    $r2=Invoke-SmokeProbe @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$SmokeScript,
        '-PackageZip',$noCatZip,'-DualDnProbe',$stubFile,'-ModelDir',$extModel,'-ProbeRaw',$stubFile,'-CliRaw',$stubFile,'-WorkRoot',$smokeWork2)
    $flat2=$r2.Output -replace '\r?\n',''
    if($r2.Code -eq 0 -or $flat2 -notmatch 'Package is missing ai-model-catalog\.json'){
        throw "smoke-windows-gpu.ps1 did not reject a release ZIP missing ai-model-catalog.json (exit=$($r2.Code)): $($r2.Output)"
    }
    if(Test-Path -LiteralPath $smokeWork2){throw "smoke-windows-gpu.ps1 leaked WorkRoot: $smokeWork2"}
    Write-Output 'PASS smoke-windows-gpu.ps1 rejects bundled AI\DualDn and missing ai-model-catalog.json.'

    # Verify default RAWLAB_APPDATA_ROOT isolation, shader-cache cleanup, caller override, and env restoration.
    $validPkgDir=Join-Path $tempRoot 'pkg-valid-layout'
    New-Item -ItemType Directory -Force (Join-Path $validPkgDir 'ExifTool') | Out-Null
    foreach($f in @('RawLab.exe','sony2fuji.dll','sony2fuji.exe','onnxruntime.dll','DirectML.dll','ai-model-catalog.json','ExifTool/ExifTool.exe')) {
        [IO.File]::WriteAllText((Join-Path $validPkgDir $f),'x')
    }
    $validZip=Join-Path $tempRoot 'valid-layout.zip'
    Compress-Archive -Path "$validPkgDir/*" -DestinationPath $validZip

    $probeSrc=Join-Path $tempRoot 'EnvProbe.cs'
    $probeExe=Join-Path $tempRoot 'EnvProbe.exe'
    [IO.File]::WriteAllText($probeSrc,@'
using System;
using System.IO;
public static class RawLabEnvProbe {
    public static int Main(string[] args) {
        string root = Environment.GetEnvironmentVariable("RAWLAB_APPDATA_ROOT");
        bool cached = false;
        if (!string.IsNullOrWhiteSpace(root)) {
            string dir = Path.Combine(root, "shader-cache");
            Directory.CreateDirectory(dir);
            string file = Path.Combine(dir, "smoke.dxbc");
            File.WriteAllText(file, "dxbc");
            cached = File.Exists(file);
        }
        string line = "PROBE_APPDATA=" + (root == null ? "<null>" : "[" + root + "]") + ";CACHED=" + cached;
        string reportPath = Environment.GetEnvironmentVariable("RAWLAB_TEST_PROBE_OUT");
        if (!string.IsNullOrEmpty(reportPath)) {
            File.WriteAllText(reportPath, line);
        }
        Console.WriteLine(line);
        return 1;
    }
}
'@)
    $compileScript=Join-Path $tempRoot 'compile-probe.ps1'
    [IO.File]::WriteAllText($compileScript,@'
param([string]$Src,[string]$Out)
$ErrorActionPreference='Stop'
Add-Type -TypeDefinition ([IO.File]::ReadAllText($Src)) -OutputType ConsoleApplication -OutputAssembly $Out
'@)
    $comp=Invoke-SmokeProbe @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$compileScript,$probeSrc,$probeExe)
    if($comp.Code -ne 0 -or !(Test-Path -LiteralPath $probeExe -PathType Leaf)){
        throw "Failed to compile EnvProbe.exe (exit=$($comp.Code)): $($comp.Output)"
    }

    $invokeInProc=Join-Path $tempRoot 'invoke-smoke.ps1'
    [IO.File]::WriteAllText($invokeInProc,@'
param([string]$Smoke,[string]$Zip,[string]$Probe,[string]$Model,[string]$Raw,[string]$Work,[string]$StateOut)
$ErrorActionPreference='Continue'
& $Smoke -PackageZip $Zip -DualDnProbe $Probe -ModelDir $Model -ProbeRaw $Raw -CliRaw $Raw -WorkRoot $Work
$code=$LASTEXITCODE
$after=[Environment]::GetEnvironmentVariable('RAWLAB_APPDATA_ROOT','Process')
$afterTag=$(if($null -eq $after){'<null>'}else{'[' + $after + ']'})
# Write exact values to a sidecar file so Windows PowerShell 5.1 80/120-column console wrapping cannot split long paths.
[IO.File]::WriteAllText($StateOut, "SMOKE_EXIT=$code`nAFTER_APPDATA=$afterTag")
'@)

    $smokeWork3=Join-Path $tempRoot 'smoke-work-unset'
    $probeReport3=Join-Path $tempRoot 'probe-unset.txt'
    $stateReport3=Join-Path $tempRoot 'state-unset.txt'
    $expectedIso3=[IO.Path]::GetFullPath((Join-Path $smokeWork3 'appdata'))
    $r3=Invoke-SmokeProbe @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$invokeInProc,
        $SmokeScript,$validZip,$probeExe,$extModel,$stubFile,$smokeWork3,$stateReport3) @{ RAWLAB_APPDATA_ROOT = $null; RAWLAB_TEST_PROBE_OUT = $probeReport3 }
    $rep3=$(if(Test-Path -LiteralPath $probeReport3 -PathType Leaf){[IO.File]::ReadAllText($probeReport3).Trim()}else{'<missing>'})
    $st3=$(if(Test-Path -LiteralPath $stateReport3 -PathType Leaf){[IO.File]::ReadAllText($stateReport3)}else{'<missing>'})
    if($r3.Code -ne 0 -or $st3 -ne "SMOKE_EXIT=1`nAFTER_APPDATA=<null>" -or
       $rep3 -ne "PROBE_APPDATA=[$expectedIso3];CACHED=True"){
        throw "smoke-windows-gpu.ps1 did not isolate or restore unset RAWLAB_APPDATA_ROOT (exit=$($r3.Code), probe=$rep3, state=$st3): $($r3.Output)"
    }
    if(Test-Path -LiteralPath $smokeWork3){throw "smoke-windows-gpu.ps1 leaked isolated WorkRoot: $smokeWork3"}

    $smokeWork4=Join-Path $tempRoot 'smoke-work-blank'
    $probeReport4=Join-Path $tempRoot 'probe-blank.txt'
    $stateReport4=Join-Path $tempRoot 'state-blank.txt'
    $expectedIso4=[IO.Path]::GetFullPath((Join-Path $smokeWork4 'appdata'))
    $r4=Invoke-SmokeProbe @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$invokeInProc,
        $SmokeScript,$validZip,$probeExe,$extModel,$stubFile,$smokeWork4,$stateReport4) @{ RAWLAB_APPDATA_ROOT = '   '; RAWLAB_TEST_PROBE_OUT = $probeReport4 }
    $rep4=$(if(Test-Path -LiteralPath $probeReport4 -PathType Leaf){[IO.File]::ReadAllText($probeReport4).Trim()}else{'<missing>'})
    $st4=$(if(Test-Path -LiteralPath $stateReport4 -PathType Leaf){[IO.File]::ReadAllText($stateReport4)}else{'<missing>'})
    if($r4.Code -ne 0 -or $st4 -ne "SMOKE_EXIT=1`nAFTER_APPDATA=[   ]" -or
       $rep4 -ne "PROBE_APPDATA=[$expectedIso4];CACHED=True"){
        throw "smoke-windows-gpu.ps1 did not isolate or restore whitespace RAWLAB_APPDATA_ROOT (exit=$($r4.Code), probe=$rep4, state=$st4): $($r4.Output)"
    }
    if(Test-Path -LiteralPath $smokeWork4){throw "smoke-windows-gpu.ps1 leaked isolated WorkRoot (blank env): $smokeWork4"}

    $customAppData=Join-Path $tempRoot 'custom-appdata'
    New-Item -ItemType Directory -Force $customAppData | Out-Null
    $smokeWork5=Join-Path $tempRoot 'smoke-work-explicit'
    $probeReport5=Join-Path $tempRoot 'probe-explicit.txt'
    $stateReport5=Join-Path $tempRoot 'state-explicit.txt'
    $r5=Invoke-SmokeProbe @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$invokeInProc,
        $SmokeScript,$validZip,$probeExe,$extModel,$stubFile,$smokeWork5,$stateReport5) @{ RAWLAB_APPDATA_ROOT = $customAppData; RAWLAB_TEST_PROBE_OUT = $probeReport5 }
    $rep5=$(if(Test-Path -LiteralPath $probeReport5 -PathType Leaf){[IO.File]::ReadAllText($probeReport5).Trim()}else{'<missing>'})
    $st5=$(if(Test-Path -LiteralPath $stateReport5 -PathType Leaf){[IO.File]::ReadAllText($stateReport5)}else{'<missing>'})
    if($r5.Code -ne 0 -or $st5 -ne "SMOKE_EXIT=1`nAFTER_APPDATA=[$customAppData]" -or
       $rep5 -ne "PROBE_APPDATA=[$customAppData];CACHED=True"){
        throw "smoke-windows-gpu.ps1 did not preserve explicit RAWLAB_APPDATA_ROOT (exit=$($r5.Code), probe=$rep5, state=$st5): $($r5.Output)"
    }
    if(!(Test-Path -LiteralPath (Join-Path $customAppData 'shader-cache/smoke.dxbc') -PathType Leaf)){
        throw "smoke-windows-gpu.ps1 deleted or skipped explicit RAWLAB_APPDATA_ROOT shader-cache file."
    }
    if(Test-Path -LiteralPath $smokeWork5){throw "smoke-windows-gpu.ps1 leaked WorkRoot (explicit env): $smokeWork5"}
    Write-Output 'PASS smoke-windows-gpu.ps1 isolates unset/blank RAWLAB_APPDATA_ROOT, restores env in finally, and preserves explicit overrides.'
} finally {
    if(Test-Path -LiteralPath $tempRoot){Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue}
}
