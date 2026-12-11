[CmdletBinding()]
param([string]$BuildScript, [string]$RumTargets, [string]$SmokeScript)
$ErrorActionPreference='Stop'
if(!$BuildScript){$BuildScript=Join-Path (Split-Path $PSScriptRoot -Parent) 'build.ps1'}
if(!$RumTargets){$RumTargets=Join-Path (Split-Path $PSScriptRoot -Parent) 'RumSdk.targets'}
if(!$SmokeScript){$SmokeScript=Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'scripts/release/smoke-windows-gpu.ps1'}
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
# Official Pro packages: the engine build marker is checked after the output layout and before vpk.exe packs it.
$engineAssertFn=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Assert-ReleaseAnalogEngine'},$true))
if($engineAssertFn.Count -ne 1){throw 'build.ps1 must define Assert-ReleaseAnalogEngine exactly once.'}
$engineAssertCall=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'Assert-ReleaseAnalogEngine'},$true))
if($engineAssertCall.Count -ne 1){throw 'build.ps1 must invoke Assert-ReleaseAnalogEngine exactly once.'}
if($engineAssertCall[0].Extent.StartOffset -le $analogAssertCall[0].Extent.StartOffset -or $engineAssertCall[0].Extent.StartOffset -ge $vpkCall[0].Extent.StartOffset){
    throw 'Assert-ReleaseAnalogEngine must run after Assert-ReleaseAnalogOutput and before vpk.exe packs the release output.'
}
# A Pro release package without root keys must fail before anything is built (CMake included).
if('AnalogRootPubkeys' -notin $params){throw 'build.ps1 must expose -AnalogRootPubkeys.'}
$keysFn=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Assert-AnalogRootPubkeys'},$true))
if($keysFn.Count -ne 1){throw 'build.ps1 must define Assert-AnalogRootPubkeys exactly once.'}
$keysCall=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'Assert-AnalogRootPubkeys'},$true))
$checkedCalls=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'Invoke-Checked'},$true) | Sort-Object { $_.Extent.StartOffset })
if($keysCall.Count -ne 1 -or $keysCall[0].Extent.StartOffset -ge $checkedCalls[0].Extent.StartOffset){
    throw 'build.ps1 must invoke Assert-AnalogRootPubkeys once, before the first Invoke-Checked (and so before CMake).'
}
$optionsFn=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Get-AnalogCMakeOptions'},$true))
if($optionsFn.Count -ne 1){throw 'build.ps1 must define Get-AnalogCMakeOptions exactly once.'}
$optionsCall=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'Get-AnalogCMakeOptions'},$true))
if($optionsCall.Count -ne 1){throw 'build.ps1 must build the Analog CMake options with Get-AnalogCMakeOptions.'}
Write-Output 'PASS build.ps1 checks Analog root keys before building and the engine marker before packing.'

# Execute the actual Assert-ReleaseAIOutput and Analog implementations against temporary directories.
. ([scriptblock]::Create($assertFn[0].Extent.Text))
. ([scriptblock]::Create($analogAssertFn[0].Extent.Text))
. ([scriptblock]::Create($engineAssertFn[0].Extent.Text))
. ([scriptblock]::Create($keysFn[0].Extent.Text))
. ([scriptblock]::Create($optionsFn[0].Extent.Text))
function Assert-Throws([scriptblock]$Action, [string]$Expected, [string]$Failure) {
    $message=$null
    try { & $Action } catch { $message=$_.Exception.Message }
    if($null -eq $message -or !$message.Contains($Expected)){throw "$Failure (got: $message)"}
}
function New-FakeEngine([string]$Path, [string[]]$Markers) {
    # A PE-like header, then each marker as a NUL-terminated string between unrelated bytes.
    $bytes=New-Object 'System.Collections.Generic.List[byte]'
    $bytes.AddRange([byte[]](0x4D,0x5A,0x90,0x00,0xFF))
    foreach($marker in $Markers){
        $bytes.AddRange([Text.Encoding]::ASCII.GetBytes($marker))
        $bytes.AddRange([byte[]](0x00,0xC3,0x00,0x10))
    }
    [IO.File]::WriteAllBytes($Path,$bytes.ToArray())
}
# Synthetic root keys only.
$fakeRoots='root-a:' + ('a' * 64) + ',root-b:' + ('b' * 64)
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

    $ossCleanDir=Join-Path $tempRoot 'analog-oss-clean'
    New-Item -ItemType Directory -Force $ossCleanDir | Out-Null
    Assert-ReleaseAnalogOutput $ossCleanDir $false

    $ossPoisonedDir=Join-Path $tempRoot 'analog-oss-poisoned'
    New-Item -ItemType Directory -Force (Join-Path $ossPoisonedDir 'AnalogAssets') | Out-Null
    $threw=$false
    try { Assert-ReleaseAnalogOutput $ossPoisonedDir $false } catch { $threw=$true }
    if(!$threw){throw 'Assert-ReleaseAnalogOutput failed to reject AnalogAssets in an OSS release directory.'}

    $ossEngineDir=Join-Path $tempRoot 'analog-oss-engine'
    New-Item -ItemType Directory -Force $ossEngineDir | Out-Null
    [IO.File]::WriteAllText((Join-Path $ossEngineDir 'rawlab_analog.dll'),'engine')
    Assert-Throws { Assert-ReleaseAnalogOutput $ossEngineDir $false } 'rawlab_analog.dll' 'Assert-ReleaseAnalogOutput failed to reject rawlab_analog.dll in an OSS release directory.'

    # Every Pro case below carries the engine unless it tests the engine itself, so each rule is checked on its own.
    $proValidDir=Join-Path $tempRoot 'analog-pro-valid'
    New-Item -ItemType Directory -Force (Join-Path $proValidDir 'AnalogAssets') | Out-Null
    [IO.File]::WriteAllText((Join-Path $proValidDir 'rawlab_analog.dll'),'engine')
    [IO.File]::WriteAllText((Join-Path $proValidDir 'AnalogAssets/diffusion_catalog.roptics'),'roptics')
    [IO.File]::WriteAllText((Join-Path $proValidDir 'AnalogAssets/film_pack_v3.rfilm'),'rfilm')
    Assert-ReleaseAnalogOutput $proValidDir $true

    $proMissingDir=Join-Path $tempRoot 'analog-pro-missing'
    New-Item -ItemType Directory -Force (Join-Path $proMissingDir 'AnalogAssets') | Out-Null
    [IO.File]::WriteAllText((Join-Path $proMissingDir 'rawlab_analog.dll'),'engine')
    [IO.File]::WriteAllText((Join-Path $proMissingDir 'AnalogAssets/diffusion_catalog.roptics'),'roptics')
    $threw=$false
    try { Assert-ReleaseAnalogOutput $proMissingDir $true } catch { $threw=$true }
    if(!$threw){throw 'Assert-ReleaseAnalogOutput failed to reject a Pro release directory missing film_pack_v3.rfilm.'}

    $proEmptyDir=Join-Path $tempRoot 'analog-pro-empty'
    New-Item -ItemType Directory -Force (Join-Path $proEmptyDir 'AnalogAssets') | Out-Null
    [IO.File]::WriteAllText((Join-Path $proEmptyDir 'rawlab_analog.dll'),'engine')
    [IO.File]::WriteAllText((Join-Path $proEmptyDir 'AnalogAssets/diffusion_catalog.roptics'),'')
    [IO.File]::WriteAllText((Join-Path $proEmptyDir 'AnalogAssets/film_pack_v3.rfilm'),'rfilm')
    $threw=$false
    try { Assert-ReleaseAnalogOutput $proEmptyDir $true } catch { $threw=$true }
    if(!$threw){throw 'Assert-ReleaseAnalogOutput failed to reject an empty Analog asset in a Pro release directory.'}

    $proNoEngineDir=Join-Path $tempRoot 'analog-pro-no-engine'
    New-Item -ItemType Directory -Force (Join-Path $proNoEngineDir 'AnalogAssets') | Out-Null
    [IO.File]::WriteAllText((Join-Path $proNoEngineDir 'AnalogAssets/diffusion_catalog.roptics'),'roptics')
    [IO.File]::WriteAllText((Join-Path $proNoEngineDir 'AnalogAssets/film_pack_v3.rfilm'),'rfilm')
    Assert-Throws { Assert-ReleaseAnalogOutput $proNoEngineDir $true } 'rawlab_analog.dll' 'Assert-ReleaseAnalogOutput failed to reject a Pro release directory missing rawlab_analog.dll.'
    [IO.File]::WriteAllBytes((Join-Path $proNoEngineDir 'rawlab_analog.dll'),[byte[]]@())
    Assert-Throws { Assert-ReleaseAnalogOutput $proNoEngineDir $true } 'rawlab_analog.dll' 'Assert-ReleaseAnalogOutput failed to reject an empty rawlab_analog.dll in a Pro release directory.'
    Write-Output 'PASS build.ps1 enforces Pro vs OSS rawlab_analog.dll and AnalogAssets release output.'

    # Same rules and messages as scripts/release/check_analog_engine.py --expect official.
    $engine=Join-Path $tempRoot 'rawlab_analog.dll'
    New-FakeEngine $engine @("RAWLAB-ANALOG-BUILD-V1|official=1|roots=$fakeRoots|")
    Assert-ReleaseAnalogEngine $engine $fakeRoots
    New-FakeEngine $engine @("RAWLAB-ANALOG-BUILD-V1|official=0|roots=$fakeRoots|")
    Assert-Throws { Assert-ReleaseAnalogEngine $engine $fakeRoots } 'expected an official build, found official=0' 'Assert-ReleaseAnalogEngine accepted a dev engine.'
    New-FakeEngine $engine @("RAWLAB-ANALOG-BUILD-V1|official=1|roots=root-a:$('c' * 64),root-b:$('b' * 64)|")
    Assert-Throws { Assert-ReleaseAnalogEngine $engine $fakeRoots } 'root keys differ from RAWLAB_ANALOG_ROOT_PUBKEYS' 'Assert-ReleaseAnalogEngine accepted different root keys.'
    New-FakeEngine $engine @("RAWLAB-ANALOG-BUILD-V1|official=1|roots=$($fakeRoots.ToUpperInvariant())|")
    Assert-Throws { Assert-ReleaseAnalogEngine $engine $fakeRoots } 'root keys differ from RAWLAB_ANALOG_ROOT_PUBKEYS' 'Assert-ReleaseAnalogEngine compared root keys case-insensitively.'
    New-FakeEngine $engine @('no marker here')
    Assert-Throws { Assert-ReleaseAnalogEngine $engine $fakeRoots } 'no Analog build marker' 'Assert-ReleaseAnalogEngine accepted an engine without a marker.'
    New-FakeEngine $engine @("RAWLAB-ANALOG-BUILD-V1|official=1|roots=$fakeRoots|", "RAWLAB-ANALOG-BUILD-V1|official=1|roots=$fakeRoots|")
    Assert-Throws { Assert-ReleaseAnalogEngine $engine $fakeRoots } 'multiple Analog build markers' 'Assert-ReleaseAnalogEngine accepted two markers.'
    New-FakeEngine $engine @('RAWLAB-ANALOG-BUILD-V1|official=1|')
    Assert-Throws { Assert-ReleaseAnalogEngine $engine $fakeRoots } 'malformed Analog build marker' 'Assert-ReleaseAnalogEngine accepted a marker without roots.'
    New-FakeEngine $engine @('RAWLAB-ANALOG-BUILD-V1|official=1|roots=|')
    Assert-Throws { Assert-ReleaseAnalogEngine $engine '  ' } 'AnalogRootPubkeys (or RAWLAB_ANALOG_ROOT_PUBKEYS) is required' 'Assert-ReleaseAnalogEngine accepted blank expected root keys.'
    Write-Output 'PASS build.ps1 checks the official Analog engine marker like check_analog_engine.py.'

    $keysMessage='AnalogRootPubkeys (or RAWLAB_ANALOG_ROOT_PUBKEYS) is required for a Pro release package'
    Assert-Throws { Assert-AnalogRootPubkeys $true 'C:/analog' '' } $keysMessage 'A Pro release package without root keys was not rejected.'
    Assert-Throws { Assert-AnalogRootPubkeys $true 'C:/analog' '   ' } $keysMessage 'A Pro release package with blank root keys was not rejected.'
    Assert-AnalogRootPubkeys $true 'C:/analog' $fakeRoots
    Assert-AnalogRootPubkeys $true '' ''
    Assert-AnalogRootPubkeys $false 'C:/analog' ''
    # Pro builds always state official/dev explicitly; OSS builds pass only the empty engine directory.
    $cases=@(
        @{ Dir=''; Release=$true; Expected=@('-DRAWLAB_ANALOG_DIR=') },
        @{ Dir='C:\analog\src'; Release=$true; Expected=@('-DRAWLAB_ANALOG_DIR=C:/analog/src','-DRAWLAB_ANALOG_OFFICIAL_BUILD=ON',"-DRAWLAB_ANALOG_ROOT_PUBKEYS=$fakeRoots") },
        @{ Dir='C:\analog\src'; Release=$false; Expected=@('-DRAWLAB_ANALOG_DIR=C:/analog/src','-DRAWLAB_ANALOG_OFFICIAL_BUILD=OFF','-DRAWLAB_ANALOG_ROOT_PUBKEYS=') }
    )
    foreach($case in $cases){
        $actual=@(Get-AnalogCMakeOptions $case.Dir $case.Release $fakeRoots)
        if(($actual -join "`n") -cne ($case.Expected -join "`n")){
            throw "Get-AnalogCMakeOptions('$($case.Dir)', $($case.Release)) returned: $($actual -join ' ')"
        }
    }
    Write-Output 'PASS build.ps1 requires root keys for Pro release packages and passes explicit official/dev CMake flags.'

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
