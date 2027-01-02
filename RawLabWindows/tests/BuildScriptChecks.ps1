[CmdletBinding()]
param([string]$BuildScript, [string]$RumTargets, [string]$SmokeScript, [string]$GateScript)
$ErrorActionPreference='Stop'
if(!$BuildScript){$BuildScript=Join-Path (Split-Path $PSScriptRoot -Parent) 'build.ps1'}
if(!$RumTargets){$RumTargets=Join-Path (Split-Path $PSScriptRoot -Parent) 'RumSdk.targets'}
if(!$SmokeScript){$SmokeScript=Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'scripts/release/smoke-windows-gpu.ps1'}
if(!$GateScript){$GateScript=Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'scripts/release/gate-windows-vram.ps1'}
function Invoke-WindowsPowerShell([string[]]$Arguments, [hashtable]$EnvOverrides = $null) {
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

function Assert-WindowsPowerShell51Parse([string]$Path, [string]$Label) {
    if($PSVersionTable.PSEdition -ne 'Core' -or [Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT){return}
    $fullPath = (Resolve-Path -LiteralPath $Path).Path
    $cmd = '$ErrorActionPreference=''Stop'';if($PSVersionTable.PSEdition -ne ''Desktop''){throw ''Expected Windows PowerShell 5.1 Desktop edition.''};$t=$null;$e=$null;[void][System.Management.Automation.Language.Parser]::ParseFile($env:RAWLAB_PS51_PARSE_PATH,[ref]$t,[ref]$e);if($e.Count -gt 0){[Console]::Error.WriteLine(($e -join [Environment]::NewLine));exit 1}'
    $r = Invoke-WindowsPowerShell @('-NoProfile','-NonInteractive','-Command',$cmd) @{ RAWLAB_PS51_PARSE_PATH = $fullPath }
    if($r.Code -ne 0){
        throw "$Label Windows PowerShell 5.1 parsing failed (exit=$($r.Code)): $($r.Output)"
    }
}

$tokens=$null
$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($BuildScript,[ref]$tokens,[ref]$errors)
if($errors.Count -gt 0){throw "Build script parsing failed: $errors"}
Assert-WindowsPowerShell51Parse $BuildScript 'build.ps1'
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
$gateTokens=$null; $gateErrors=$null
$gateAst=[Management.Automation.Language.Parser]::ParseFile($GateScript,[ref]$gateTokens,[ref]$gateErrors)
if($gateErrors.Count -gt 0){throw "gate-windows-vram.ps1 parsing failed: $gateErrors"}
Assert-WindowsPowerShell51Parse $GateScript 'gate-windows-vram.ps1'
if(@([IO.File]::ReadAllBytes($GateScript) | Where-Object {$_ -gt 127}).Count -gt 0){throw 'Keep gate-windows-vram.ps1 ASCII-safe for Windows PowerShell 5.1.'}
Write-Output 'PASS gate-windows-vram.ps1 parses under Windows PowerShell 5.1 and stays ASCII-safe.'
$smokeTokens=$null; $smokeErrors=$null
$smokeAst=[Management.Automation.Language.Parser]::ParseFile($SmokeScript,[ref]$smokeTokens,[ref]$smokeErrors)
if($smokeErrors.Count -gt 0){throw "smoke-windows-gpu.ps1 parsing failed: $smokeErrors"}
Assert-WindowsPowerShell51Parse $SmokeScript 'smoke-windows-gpu.ps1'
if(@([IO.File]::ReadAllBytes($SmokeScript) | Where-Object {$_ -gt 127}).Count -gt 0){throw 'Keep smoke-windows-gpu.ps1 ASCII-safe for Windows PowerShell 5.1.'}
if($PSCommandPath){
    Assert-WindowsPowerShell51Parse $PSCommandPath 'BuildScriptChecks.ps1'
    if(@([IO.File]::ReadAllBytes($PSCommandPath) | Where-Object {$_ -gt 127}).Count -gt 0){throw 'Keep BuildScriptChecks.ps1 ASCII-safe for Windows PowerShell 5.1.'}
}
$exifToolScript = Join-Path (Split-Path $BuildScript -Parent) 'scripts/build-exiftool.ps1'
if(!(Test-Path -LiteralPath $exifToolScript -PathType Leaf)){throw "Missing build-exiftool.ps1: $exifToolScript"}
$etTokens=$null; $etErrors=$null
$etAst=[Management.Automation.Language.Parser]::ParseFile($exifToolScript,[ref]$etTokens,[ref]$etErrors)
if($etErrors.Count -gt 0){throw "build-exiftool.ps1 parsing failed: $etErrors"}
Assert-WindowsPowerShell51Parse $exifToolScript 'build-exiftool.ps1'
if(@([IO.File]::ReadAllBytes($exifToolScript) | Where-Object {$_ -gt 127}).Count -gt 0){throw 'Keep build-exiftool.ps1 ASCII-safe for Windows PowerShell 5.1.'}
foreach($etFnName in @('Resolve-ExifToolCacheDir','Test-ExifToolArchive','Enter-ExifToolArchiveLock','Remove-ExifToolNonRuntimeFiles')){
    $etFn=@($etAst.FindAll({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $etFnName},$true))
    if($etFn.Count -ne 1){throw "build-exiftool.ps1 must define $etFnName once."}
    . ([scriptblock]::Create($etFn[0].Extent.Text))
}
$etPruneCall=@($etAst.FindAll({param($n) $n -is [Management.Automation.Language.CommandAst] -and $n.GetCommandName() -eq 'Remove-ExifToolNonRuntimeFiles'},$true))
if($etPruneCall.Count -ne 1){throw 'build-exiftool.ps1 must invoke Remove-ExifToolNonRuntimeFiles after extraction.'}
$defaultCache = Resolve-ExifToolCacheDir 'C:\repo' ''
if($defaultCache -ne (Join-Path 'C:\repo' 'build/tools')){throw "Default ExifTool cache dir mismatch: $defaultCache"}
$blankCache = Resolve-ExifToolCacheDir 'C:\repo' '   '
if($blankCache -ne (Join-Path 'C:\repo' 'build/tools')){throw "Blank ExifTool cache dir mismatch: $blankCache"}
$customCache = Resolve-ExifToolCacheDir 'C:\repo' '  E:\RawLabCI\source-archives  '
if($customCache -ne 'E:\RawLabCI\source-archives'){throw "Custom RAWLAB_SOURCE_ARCHIVE_CACHE dir mismatch: $customCache"}
$iwrCalls=@($etAst.FindAll({param($n) $n -is [Management.Automation.Language.CommandAst] -and $n.GetCommandName() -eq 'Invoke-WebRequest'},$true))
if($iwrCalls.Count -ne 1 -or !$iwrCalls[0].Extent.Text.Contains('-TimeoutSec')){throw 'build-exiftool.ps1 Invoke-WebRequest must bound network hangs with -TimeoutSec.'}
$etTryFinally=@($etAst.FindAll({param($n) $n -is [Management.Automation.Language.TryStatementAst] -and $null -ne $n.Finally},$true))
if($etTryFinally.Count -lt 2){throw 'build-exiftool.ps1 must release its archive lock and clean up temp downloads in finally blocks.'}
$etProbeDir = Join-Path ([IO.Path]::GetTempPath()) ('rawlab-exiftool-check-' + [guid]::NewGuid().ToString('N'))
try {
    New-Item -ItemType Directory -Force $etProbeDir | Out-Null
    $probeArchive = Join-Path $etProbeDir 'sample.zip'
    if(Test-ExifToolArchive $probeArchive '0000'){throw 'Test-ExifToolArchive must return false for missing files.'}
    [IO.File]::WriteAllText($probeArchive, 'sample-payload')
    $goodHash = (Get-FileHash -LiteralPath $probeArchive -Algorithm SHA256).Hash
    if(!(Test-ExifToolArchive $probeArchive $goodHash)){throw 'Test-ExifToolArchive must return true for matching SHA-256.'}
    if(Test-ExifToolArchive $probeArchive ('0' * 64)){throw 'Test-ExifToolArchive must reject mismatched SHA-256.'}
    $probeLockPath = Join-Path $etProbeDir 'sample.zip.lock'
    $heldLock = Enter-ExifToolArchiveLock $probeLockPath 5
    try {
        $contended = $false
        try { [void](Enter-ExifToolArchiveLock $probeLockPath 0) } catch { $contended = $true }
        if(!$contended){throw 'Enter-ExifToolArchiveLock must block concurrent acquisition while held.'}
    } finally {
        $heldLock.Dispose()
    }
    $reacquired = Enter-ExifToolArchiveLock $probeLockPath 5
    $reacquired.Dispose()
    $etSample = Join-Path $etProbeDir 'ExifTool'
    foreach($rel in @('ExifTool.exe','exiftool_files/perl.exe','exiftool_files/exiftool.pl',
                      'exiftool_files/LICENSE','exiftool_files/Licenses_Strawberry_Perl.zip',
                      'exiftool_files/readme_windows.txt','exiftool_files/lib/Image/ExifTool.pm',
                      'exiftool_files/lib/Image/ExifTool/TagNames.pod','exiftool_files/t/images/test.jpg',
                      'exiftool_files/html/index.html','exiftool_files/arg_files/a.args',
                      'exiftool_files/config_files/c.config','exiftool_files/fmt_files/f.fmt',
                      'exiftool_files/Changes','exiftool_files/README','exiftool_files/windows_exiftool.txt',
                      'exiftool_files/selftest.pl','exiftool_files/.pre-commit-hooks.yaml',
                      'exiftool_files/build_geolocation','exiftool_files/exiftool')){
        $p = Join-Path $etSample $rel
        New-Item -ItemType Directory -Force (Split-Path $p -Parent) | Out-Null
        [IO.File]::WriteAllText($p, 'x')
    }
    Remove-ExifToolNonRuntimeFiles $etSample
    foreach($gone in @('exiftool_files/t','exiftool_files/html','exiftool_files/arg_files','exiftool_files/config_files',
                       'exiftool_files/fmt_files','exiftool_files/Changes','exiftool_files/README',
                       'exiftool_files/windows_exiftool.txt','exiftool_files/selftest.pl',
                       'exiftool_files/.pre-commit-hooks.yaml','exiftool_files/build_geolocation',
                       'exiftool_files/exiftool','exiftool_files/lib/Image/ExifTool/TagNames.pod')){
        if(Test-Path -LiteralPath (Join-Path $etSample $gone)){throw "Remove-ExifToolNonRuntimeFiles left behind $gone"}
    }
    foreach($kept in @('ExifTool.exe','exiftool_files/perl.exe','exiftool_files/exiftool.pl',
                       'exiftool_files/LICENSE','exiftool_files/Licenses_Strawberry_Perl.zip',
                       'exiftool_files/readme_windows.txt','exiftool_files/lib/Image/ExifTool.pm')){
        if(!(Test-Path -LiteralPath (Join-Path $etSample $kept) -PathType Leaf)){throw "Remove-ExifToolNonRuntimeFiles removed required file $kept"}
    }
} finally {
    Remove-Item -LiteralPath $etProbeDir -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Output 'PASS smoke-windows-gpu.ps1, BuildScriptChecks.ps1, and build-exiftool.ps1 parse under Windows PowerShell 5.1 and stay ASCII-safe.'
$pins=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.AssignmentStatementAst] -and $node.Left.Extent.Text -eq '$rumSdkSha256'},$true))
$projectPin=([xml](Get-Content -LiteralPath $RumTargets -Raw)).Project.PropertyGroup.RawLabRumSdkZipSha256 | Where-Object { $_ } | Select-Object -First 1
if($pins.Count -ne 1 -or $pins[0].Right.Extent.Text.Trim("'") -ne $projectPin){throw "build.ps1 and RumSdk.targets must pin the same RUM SDK archive SHA-256."}
$publish=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.AssignmentStatementAst] -and $node.Left.Extent.Text -eq '$publish' -and $node.Operator -eq 'Equals'},$true))
if($publish.Count -ne 1 -or !$publish[0].Right.Extent.Text.Contains('$rumProperty')){throw 'The release publish must pass the RUM SDK property.'}
Write-Output 'PASS build.ps1 publishes with the RUM SDK archive pinned by RumSdk.targets.'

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
foreach($extraAssert in @('Assert-ReleaseExifToolOutput','Assert-ReleaseCliVersion','Assert-ReleaseNoBuildPaths')){
    $fnDef=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $extraAssert},$true))
    if($fnDef.Count -ne 1){throw "build.ps1 must define $extraAssert."}
    $fnCall=@($ast.FindAll({param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq $extraAssert},$true))
    if($fnCall.Count -ne 1 -or $fnCall[0].Extent.StartOffset -ge $vpkCall[0].Extent.StartOffset){throw "$extraAssert must run before vpk.exe packs the release output."}
    . ([scriptblock]::Create($fnDef[0].Extent.Text))
}
Write-Output 'PASS build.ps1 checks Analog, ExifTool, CLI version, and build paths before packing.'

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

    $cleanExifDir=Join-Path $tempRoot 'exif-clean'
    foreach($rel in @('ExifTool/ExifTool.exe','ExifTool/exiftool_files/perl.exe','ExifTool/exiftool_files/exiftool.pl',
                      'ExifTool/exiftool_files/LICENSE','ExifTool/exiftool_files/Licenses_Strawberry_Perl.zip',
                      'ExifTool/exiftool_files/readme_windows.txt')){
        $p=Join-Path $cleanExifDir $rel
        New-Item -ItemType Directory -Force (Split-Path $p -Parent) | Out-Null
        [IO.File]::WriteAllText($p,'ok')
    }
    Assert-ReleaseExifToolOutput $cleanExifDir
    New-Item -ItemType Directory -Force (Join-Path $cleanExifDir 'ExifTool/exiftool_files/t/images') | Out-Null
    [IO.File]::WriteAllText((Join-Path $cleanExifDir 'ExifTool/exiftool_files/t/images/sample.jpg'),'img')
    Assert-Throws { Assert-ReleaseExifToolOutput $cleanExifDir } 'non-runtime ExifTool item' 'Assert-ReleaseExifToolOutput failed to reject ExifTool t/ test images.'
    Remove-Item -LiteralPath (Join-Path $cleanExifDir 'ExifTool/exiftool_files/t') -Recurse -Force
    [IO.File]::WriteAllText((Join-Path $cleanExifDir 'ExifTool/exiftool_files/TagNames.pod'),'pod')
    Assert-Throws { Assert-ReleaseExifToolOutput $cleanExifDir } 'POD documentation' 'Assert-ReleaseExifToolOutput failed to reject ExifTool POD files.'
    Remove-Item -LiteralPath (Join-Path $cleanExifDir 'ExifTool/exiftool_files/TagNames.pod') -Force
    Remove-Item -LiteralPath (Join-Path $cleanExifDir 'ExifTool/exiftool_files/LICENSE') -Force
    Assert-Throws { Assert-ReleaseExifToolOutput $cleanExifDir } 'LICENSE' 'Assert-ReleaseExifToolOutput failed to require ExifTool LICENSE.'

    $pathBinDir=Join-Path $tempRoot 'path-bins'
    New-Item -ItemType Directory -Force $pathBinDir | Out-Null
    [IO.File]::WriteAllText((Join-Path $pathBinDir 'sony2fuji.dll'),'clean /rawlab/lutools/src/main.cpp')
    Assert-ReleaseNoBuildPaths $pathBinDir @('E:\RawLabRelease\0.20.0\src','C:\RawLabBuild\tools\x3f-rust')
    [IO.File]::WriteAllText((Join-Path $pathBinDir 'sony2fuji.dll'),'leaked E:\RawLabRelease\0.20.0\src\lutools\file.cpp')
    Assert-Throws { Assert-ReleaseNoBuildPaths $pathBinDir @('E:\RawLabRelease\0.20.0\src') } 'build-machine path prefix' 'Assert-ReleaseNoBuildPaths failed to reject leaked build path.'
    Write-Output 'PASS build.ps1 rejects ExifTool leftovers, missing licenses, and build-machine paths.'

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
        return (Invoke-WindowsPowerShell $Arguments $EnvOverrides)
    }

    $smokeWork=Join-Path $tempRoot 'smoke-work-1'
    $r1=Invoke-SmokeProbe @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$SmokeScript,
        '-PackageZip',$badZip,'-DualDnProbe',$stubFile,'-ModelDir',($extModel + '\'),'-ProbeRaw',$stubFile,'-CliRaw',$stubFile,'-WorkRoot',$smokeWork)
    $flat1=$r1.Output -replace '\r?\n',''
    if($r1.Code -eq 0 -or $flat1 -notmatch 'must not contain bundled AI\\DualDn'){
        throw "smoke-windows-gpu.ps1 did not reject a release ZIP containing AI\DualDn (exit=$($r1.Code)): $($r1.Output)"
    }
    if(Test-Path -LiteralPath $smokeWork){throw "smoke-windows-gpu.ps1 leaked WorkRoot: $smokeWork"}

    $noCatPkgDir=Join-Path $tempRoot 'pkg-no-catalog'
    New-Item -ItemType Directory -Force (Join-Path $noCatPkgDir 'ExifTool/exiftool_files') | Out-Null
    foreach($f in @('RawLab.exe','sony2fuji.dll','sony2fuji.exe','onnxruntime.dll','DirectML.dll',
                    'ExifTool/ExifTool.exe','ExifTool/exiftool_files/LICENSE',
                    'ExifTool/exiftool_files/Licenses_Strawberry_Perl.zip','ExifTool/exiftool_files/readme_windows.txt')) {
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

    $validPkgDir=Join-Path $tempRoot 'pkg-valid-layout'
    New-Item -ItemType Directory -Force (Join-Path $validPkgDir 'ExifTool/exiftool_files') | Out-Null
    foreach($f in @('RawLab.exe','sony2fuji.dll','sony2fuji.exe','onnxruntime.dll','DirectML.dll','ai-model-catalog.json',
                    'ExifTool/ExifTool.exe','ExifTool/exiftool_files/LICENSE',
                    'ExifTool/exiftool_files/Licenses_Strawberry_Perl.zip','ExifTool/exiftool_files/readme_windows.txt')) {
        [IO.File]::WriteAllText((Join-Path $validPkgDir $f),'x')
    }
    $validZip=Join-Path $tempRoot 'valid-layout.zip'
    Compress-Archive -Path "$validPkgDir/*" -DestinationPath $validZip

    $badExifPkgDir=Join-Path $tempRoot 'pkg-bad-exif'
    Copy-Item -LiteralPath $validPkgDir -Destination $badExifPkgDir -Recurse -Force
    New-Item -ItemType Directory -Force (Join-Path $badExifPkgDir 'ExifTool/exiftool_files/t/images') | Out-Null
    [IO.File]::WriteAllText((Join-Path $badExifPkgDir 'ExifTool/exiftool_files/t/images/a.jpg'),'x')
    $badExifZip=Join-Path $tempRoot 'bad-exif.zip'
    Compress-Archive -Path "$badExifPkgDir/*" -DestinationPath $badExifZip
    $smokeWorkExif=Join-Path $tempRoot 'smoke-work-exif'
    $rExif=Invoke-SmokeProbe @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$SmokeScript,
        '-PackageZip',$badExifZip,'-DualDnProbe',$stubFile,'-ModelDir',$extModel,'-ProbeRaw',$stubFile,'-CliRaw',$stubFile,'-WorkRoot',$smokeWorkExif)
    $flatExif=$rExif.Output -replace '\r?\n',''
    if($rExif.Code -eq 0 -or $flatExif -notmatch 'non-runtime ExifTool item'){
        throw "smoke-windows-gpu.ps1 did not reject ExifTool test files (exit=$($rExif.Code)): $($rExif.Output)"
    }
    if(Test-Path -LiteralPath $smokeWorkExif){throw "smoke-windows-gpu.ps1 leaked WorkRoot: $smokeWorkExif"}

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

    $ps7Probes = @(
        @{ name = 'ternary'; code = '$v = $true ? 1 : 2' }
        @{ name = 'null-coalesce'; code = '$v = $null ?? 3' }
        @{ name = 'pipeline-chain'; code = "Write-Output 'a' && Write-Output 'b'" }
    )
    foreach($probe in $ps7Probes){
        $probeFile = Join-Path $tempRoot ("ps7-" + $probe.name + ".ps1")
        [IO.File]::WriteAllText($probeFile, $probe.code)
        $pt = $null; $pe = $null
        [void][Management.Automation.Language.Parser]::ParseFile($probeFile, [ref]$pt, [ref]$pe)
        if($PSVersionTable.PSEdition -eq 'Core' -and [Environment]::OSVersion.Platform -eq [PlatformID]::Win32NT){
            if($pe.Count -ne 0){throw "Expected PowerShell Core to parse $($probe.name) probe without errors, got: $pe"}
            Assert-Throws { Assert-WindowsPowerShell51Parse $probeFile $probe.name } 'Windows PowerShell 5.1 parsing failed' "Assert-WindowsPowerShell51Parse failed to reject PS 7-only syntax ($($probe.name))."
        } elseif($PSVersionTable.PSEdition -eq 'Desktop'){
            if($pe.Count -eq 0){throw "Expected Windows PowerShell 5.1 to reject PS 7-only syntax ($($probe.name))."}
        }
    }
    Write-Output 'PASS Windows PowerShell 5.1 parser check rejects PS 7-only syntax (? :, ??, &&).'

    $gateText = Get-Content -LiteralPath $GateScript -Raw
    $descMatch = [regex]::Match($gateText, '(?s)\.DESCRIPTION\b(.*?)#>')
    if(!$descMatch.Success){throw 'gate-windows-vram.ps1 is missing a .DESCRIPTION comment block.'}
    $descText = $descMatch.Groups[1].Value
    foreach($requiredPhrase in @(
        'exits with code 0',
        'greater than 0 for GPU-executed runs',
        'Auto flows',
        'pixels * 12'
    )){
        if(!$descText.Contains($requiredPhrase)){
            throw "gate-windows-vram.ps1 .DESCRIPTION is missing required pass-criteria text: $requiredPhrase"
        }
    }
    Write-Output 'PASS gate-windows-vram.ps1 .DESCRIPTION documents exit code 0, peak VRAM > 0, Auto gating, and #928 budget rules.'

    $knownAssign = @($gateAst.FindAll({param($n) $n -is [Management.Automation.Language.AssignmentStatementAst] -and $n.Left.Extent.Text -eq '$script:knownIssues'}, $true))
    if($knownAssign.Count -ne 1){throw 'gate-windows-vram.ps1 must define $script:knownIssues once.'}
    . ([scriptblock]::Create($knownAssign[0].Extent.Text))
    foreach($fnName in @('Get-SimulatedResidentBudget','Get-HostInt64','Get-RowPixels','Resolve-KnownIssue','Find-AutoReference')){
        $fnAst = @($gateAst.FindAll({param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $fnName}, $true))
        if($fnAst.Count -ne 1){throw "gate-windows-vram.ps1 must define $fnName once."}
        . ([scriptblock]::Create($fnAst[0].Extent.Text))
    }
    if((Get-SimulatedResidentBudget ([uint64]8GB)) -ne [uint64]512MB){throw '8 GiB simulated resident budget must be 512 MiB.'}
    if((Get-SimulatedResidentBudget ([uint64]4GB)) -ne [uint64]256MB){throw '4 GiB simulated resident budget must be 256 MiB.'}
    if((Get-SimulatedResidentBudget ([uint64]32GB)) -ne [uint64]1GB){throw '32 GiB simulated resident budget must clamp to 1 GiB.'}
    if((Get-SimulatedResidentBudget ([uint64]128MB)) -ne [uint64]16MB){throw '128 MiB simulated resident budget must clamp to 16 MiB.'}
    $fakeMaskRow = [ordered]@{
        flow = 'mask'; gated = $true; pass = $false; simulated_vram_bytes = [uint64]8GB
        host = [ordered]@{ error = 'Unsupported'; gpu_error = 'Pre-look linear stages require full Direct3D 11 resident buffers' }
    }
    if((Resolve-KnownIssue $fakeMaskRow ([uint64]7392 * [uint64]4950)) -ne ''){throw 'K-1 frame (pixels * 12 <= 512 MiB) must not be labelled #928.'}
    if((Resolve-KnownIssue $fakeMaskRow ([uint64]44739242)) -ne ''){throw 'Frame at or below 512 MiB resident budget must not be labelled #928.'}
    if((Resolve-KnownIssue $fakeMaskRow ([uint64]0)) -ne ''){throw 'Unknown pixel count must fail closed and not be labelled #928.'}
    if((Resolve-KnownIssue $fakeMaskRow ([uint64]11552 * [uint64]8672)) -ne '#928'){throw 'G9M2 frame (pixels * 12 > 512 MiB) must be labelled #928.'}
    $pairRows = @(
        [ordered]@{ label = 'sim'; flow = 'mask-auto'; raw = 'same.raw'; raw_path = 'C:\a\same.raw'; run_index = 0; pair_id = 1 }
        [ordered]@{ label = 'ref'; flow = 'mask-auto'; raw = 'same.raw'; raw_path = 'C:\a\same.raw'; run_index = 1; pair_id = 1 }
        [ordered]@{ label = 'sim'; flow = 'mask-auto'; raw = 'same.raw'; raw_path = 'C:\b\same.raw'; run_index = 2; pair_id = 2 }
        [ordered]@{ label = 'ref'; flow = 'mask-auto'; raw = 'same.raw'; raw_path = 'C:\b\same.raw'; run_index = 3; pair_id = 2 }
    )
    $refB = Find-AutoReference $pairRows[2] $pairRows
    if($null -eq $refB -or $refB.run_index -ne 3 -or $refB.raw_path -ne 'C:\b\same.raw'){throw 'Find-AutoReference must pair duplicate-basename inputs by pair_id and full path.'}
    Write-Output 'PASS gate-windows-vram.ps1 known-issue and pairing helpers enforce budget and full-path rules.'

    $gateStubSrc = Join-Path $tempRoot 'GateHostStub.cs'
    $gateStubExe = Join-Path $tempRoot 'GateHostStub.exe'
    [IO.File]::WriteAllText($gateStubSrc, @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;

public static class RawLabGateHostStub {
    static string Escape(string s) {
        return (s ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"");
    }

    static void WriteSolidJpeg(string path, int width, int height, int gray) {
        using (Bitmap bmp = new Bitmap(width, height)) {
            Color c = Color.FromArgb(gray, gray, gray);
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < width; x++) {
                    bmp.SetPixel(x, y, c);
                }
            }
            bmp.Save(path, ImageFormat.Jpeg);
        }
    }

    public static int Main(string[] args) {
        if (args.Length < 4) return 2;
        string flow = args[0];
        string input = args[2];
        string output = args[3];
        string sim = Environment.GetEnvironmentVariable("SONY2FUJI_SIMULATED_VRAM_BYTES") ?? "";
        bool isSim = !string.IsNullOrEmpty(sim) && sim != "0";
        string scenario = Environment.GetEnvironmentVariable("RAWLAB_GATE_STUB_SCENARIO") ?? "";
        if (isSim) {
            Console.Error.WriteLine("RawLab: SONY2FUJI_SIMULATED_VRAM_BYTES=" + sim + " active; GPU memory sizing capped (test only)");
        }
        bool ok = true;
        bool gpuExecuted = true;
        string backend = "d3d11";
        int fallbackReason = 0;
        string executionTier = isSim ? "T2" : "T0";
        string plannedTier = isSim ? "T2" : "T0";
        int tierRetries = 0;
        int bandHeight = isSim ? 1365 : 0;
        int haloRows = isSim ? 32 : 0;
        long plannedPeakBytes = isSim ? 104857600L : 536870912L;
        long budgetBytes = 6871947673L;
        string error = "";
        string gpuError = "";
        int outW = 16;
        int outH = 16;
        int jpgW = 16;
        int jpgH = 16;
        int gray = 128;
        int exitCode = 0;

        string dirName = Path.GetFileName(Path.GetDirectoryName(input) ?? "").ToLowerInvariant();
        string fileName = Path.GetFileName(input).ToLowerInvariant();

        if (scenario == "known-issue") {
            if (fileName.Contains("k1")) { outW = 7392; outH = 4950; }
            else { outW = 11552; outH = 8672; }
            if (flow == "photo" && isSim) {
                ok = false;
                gpuExecuted = false;
                backend = "none";
                fallbackReason = 15;
                executionTier = "T3";
                plannedTier = "T3";
                error = "Unsupported operation";
                gpuError = "Pre-look linear stages require full Direct3D 11 resident buffers";
                outW = 0;
                outH = 0;
                exitCode = 1;
            }
        } else if (scenario == "auto-pass") {
            gray = 96;
        } else if (scenario == "auto-silent-t3") {
            gray = 96;
            if (isSim) {
                gpuExecuted = false;
                backend = "cpu";
                fallbackReason = 15;
                executionTier = "T3";
                plannedTier = "T0";
                tierRetries = 2;
                bandHeight = 0;
                haloRows = 0;
            }
        } else if (scenario == "auto-not-planned") {
            gray = 96;
            if (isSim) {
                executionTier = "not_planned";
                plannedTier = "not_planned";
            }
        } else if (scenario == "auto-nonzero-exit") {
            gray = 96;
            if (isSim) { exitCode = 3; }
        } else if (scenario == "auto-fail-ok") {
            if (isSim) {
                ok = false;
                error = "cpu fallback failed";
                outW = 0;
                outH = 0;
                exitCode = 1;
            }
        } else if (scenario == "auto-mismatch") {
            gray = isSim ? 40 : 210;
        } else if (scenario == "auto-size-mismatch") {
            jpgW = isSim ? 16 : 24;
            jpgH = isSim ? 16 : 24;
            outW = jpgW;
            outH = jpgH;
        } else if (scenario == "auto-ref-fail") {
            if (!isSim) {
                ok = false;
                error = "reference crashed";
                outW = 0;
                outH = 0;
                exitCode = 1;
            }
        } else if (scenario == "pair-same-name-match") {
            gray = dirName == "dira" ? 40 : 210;
        } else if (scenario == "pair-same-name-cross") {
            if (dirName == "dira") { gray = 40; }
            else { gray = isSim ? 40 : 210; }
        }

        if (ok) {
            WriteSolidJpeg(output, jpgW, jpgH, gray);
        }
        Console.WriteLine(
            "{\"flow\":\"" + Escape(flow) +
            "\",\"ok\":" + (ok ? "true" : "false") +
            ",\"stage\":\"" + (ok ? "done" : "render") +
            "\",\"status\":" + (ok ? "0" : "1") +
            ",\"error\":\"" + Escape(error) +
            "\",\"gpu_executed\":" + (gpuExecuted ? "true" : "false") +
            ",\"backend\":\"" + Escape(backend) +
            "\",\"gpu_fallback_reason\":" + fallbackReason +
            ",\"gpu_error\":\"" + Escape(gpuError) +
            "\",\"execution_tier\":\"" + Escape(executionTier) +
            "\",\"planned_tier\":\"" + Escape(plannedTier) +
            "\",\"tier_retries\":" + tierRetries +
            ",\"band_height\":" + bandHeight +
            ",\"halo_rows\":" + haloRows +
            ",\"planned_peak_bytes\":" + plannedPeakBytes +
            ",\"budget_bytes\":" + budgetBytes +
            ",\"ai_backend\":\"\",\"ai_diagnostics\":null" +
            ",\"prepare_seconds\":0,\"render_seconds\":0.01,\"total_seconds\":0.01" +
            ",\"output_bytes\":" + (ok ? new FileInfo(output).Length : -1) +
            ",\"output_width\":" + outW +
            ",\"output_height\":" + outH + "}");
        return exitCode;
    }
}
'@)
    $compileGateStub = Join-Path $tempRoot 'compile-gate-stub.ps1'
    [IO.File]::WriteAllText($compileGateStub, @'
param([string]$Src,[string]$Out)
$ErrorActionPreference='Stop'
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition ([IO.File]::ReadAllText($Src)) -OutputType ConsoleApplication -OutputAssembly $Out
'@)
    $gcomp = Invoke-WindowsPowerShell @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$compileGateStub,$gateStubSrc,$gateStubExe)
    if($gcomp.Code -ne 0 -or !(Test-Path -LiteralPath $gateStubExe -PathType Leaf)){
        throw "Failed to compile GateHostStub.exe (exit=$($gcomp.Code)): $($gcomp.Output)"
    }

    $gatePkgDir = Join-Path $tempRoot 'gate-pkg'
    New-Item -ItemType Directory -Force $gatePkgDir | Out-Null
    [IO.File]::WriteAllText((Join-Path $gatePkgDir 'sony2fuji.dll'), 'stub')
    $k1Raw = Join-Path $tempRoot 'k1.raw'
    $g9m2Raw = Join-Path $tempRoot 'g9m2.raw'
    [IO.File]::WriteAllText($k1Raw, 'k1')
    [IO.File]::WriteAllText($g9m2Raw, 'g9m2')
    $dirA = Join-Path $tempRoot 'dirA'
    $dirB = Join-Path $tempRoot 'dirB'
    New-Item -ItemType Directory -Force $dirA, $dirB | Out-Null
    $sameA = Join-Path $dirA 'same.raw'
    $sameB = Join-Path $dirB 'same.raw'
    [IO.File]::WriteAllText($sameA, 'a')
    [IO.File]::WriteAllText($sameB, 'b')

    function Invoke-GateScenario([string]$Tag, [string]$Scenario, [string]$RawArg, [string]$FlowsArg, [string]$ExpectedTiersArg = '') {
        $gOut = Join-Path $tempRoot ("gate-out-" + $Tag)
        $gWork = Join-Path $tempRoot ("gate-work-" + $Tag)
        $gateArgs = @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',$GateScript,
            '-PackageDir',$gatePkgDir,'-GateHost',$gateStubExe,'-Raw',$RawArg,'-Flows',$FlowsArg,
            '-OutDir',$gOut,'-WorkRoot',$gWork,'-SampleMilliseconds','10')
        if($ExpectedTiersArg){ $gateArgs += @('-ExpectedTiers', $ExpectedTiersArg) }
        $res = Invoke-WindowsPowerShell $gateArgs @{ RAWLAB_GATE_STUB_SCENARIO = $Scenario }
        if(Test-Path -LiteralPath $gWork){throw "gate-windows-vram.ps1 leaked WorkRoot for scenario ${Tag}: $gWork"}
        $jsonPath = Join-Path $gOut 'results.json'
        $parsed = $(if(Test-Path -LiteralPath $jsonPath -PathType Leaf){ (Get-Content -LiteralPath $jsonPath -Raw) | ConvertFrom-Json } else { $null })
        [pscustomobject]@{ Code = $res.Code; Output = $res.Output; Json = $parsed }
    }

    $sKnown = Invoke-GateScenario 'known' 'known-issue' "$k1Raw;$g9m2Raw" 'mask;mask-auto'
    if($sKnown.Code -eq 0 -or $null -eq $sKnown.Json){throw "known-issue scenario must fail with results.json (exit=$($sKnown.Code)): $($sKnown.Output)"}
    $k1Mask = @($sKnown.Json.runs | Where-Object { $_.flow -eq 'mask' -and $_.raw -eq 'k1.raw' })
    $g9Mask = @($sKnown.Json.runs | Where-Object { $_.flow -eq 'mask' -and $_.raw -eq 'g9m2.raw' })
    if($k1Mask.Count -ne 1 -or $k1Mask[0].known_issue -ne ''){throw "K-1 mask regression must not be labelled #928 (got: '$($k1Mask[0].known_issue)')."}
    if($g9Mask.Count -ne 1 -or $g9Mask[0].known_issue -ne '#928'){throw "G9M2 mask failure must be labelled #928 (got: '$($g9Mask[0].known_issue)')."}
    $flatKnownNoNl = ($sKnown.Output -replace '\r?\n', '') -replace '\s+', ' '
    $flatKnownSpNl = ($sKnown.Output -replace '\r?\n', ' ') -replace '\s+', ' '
    $expectedSummary = '2 gated run(s) failed (1 labelled with a known issue): 00-mask-k1-sim, 03-mask-g9m2-sim [#928]'
    if(!$flatKnownNoNl.Contains($expectedSummary) -and !$flatKnownSpNl.Contains($expectedSummary)){
        throw "Expected summary '$expectedSummary', got: $($sKnown.Output)"
    }
    $knownAutoSims = @($sKnown.Json.runs | Where-Object { $_.flow -eq 'mask-auto' -and $_.label -eq 'sim' })
    if($knownAutoSims.Count -ne 2 -or (@($knownAutoSims | Where-Object { $_.gated -and $_.pass -and $_.compare.pass }).Count -ne 2)){
        throw 'Expected both mask-auto sim rows in known-issue scenario to pass gated comparison.'
    }
    $sKnownAlone = Invoke-GateScenario 'known-alone' 'known-issue' $g9m2Raw 'mask'
    if($sKnownAlone.Code -eq 0 -or $null -eq $sKnownAlone.Json){throw "known-alone scenario must fail with results.json."}
    $aloneMask = @($sKnownAlone.Json.runs)
    if($aloneMask.Count -ne 1 -or $aloneMask[0].known_issue -ne ''){throw "Mask failure without known frame dimensions must not be labelled #928 (got: '$($aloneMask[0].known_issue)')."}

    $sAutoPass = Invoke-GateScenario 'auto-pass' 'auto-pass' $k1Raw 'mask-auto;heal-auto;photo-auto'
    if($sAutoPass.Code -ne 0 -or $null -eq $sAutoPass.Json){throw "auto-pass scenario must pass on T2 GPU tier (exit=$($sAutoPass.Code)): $($sAutoPass.Output)"}
    $autoSims = @($sAutoPass.Json.runs | Where-Object { $_.label -eq 'sim' })
    if($autoSims.Count -ne 3){throw "Expected 3 gated Auto sim runs, got $($autoSims.Count)."}
    foreach($row in $autoSims){
        if(!$row.gated -or !$row.pass -or !$row.compare.pass -or $row.execution_tier -ne 'T2'){
            throw "Expected gated passing T2 Auto row for $($row.flow) (gated=$($row.gated), pass=$($row.pass), cmp=$($row.compare.pass), tier=$($row.execution_tier))."
        }
    }
    foreach($failCase in @(
        @{ tag = 'auto-t3'; scenario = 'auto-silent-t3'; flows = 'mask-auto' }
        @{ tag = 'auto-unplanned'; scenario = 'auto-not-planned'; flows = 'photo-auto' }
        @{ tag = 'auto-exit'; scenario = 'auto-nonzero-exit'; flows = 'mask-auto' }
        @{ tag = 'auto-ok'; scenario = 'auto-fail-ok'; flows = 'heal-auto' }
        @{ tag = 'auto-diff'; scenario = 'auto-mismatch'; flows = 'mask-auto' }
        @{ tag = 'auto-size'; scenario = 'auto-size-mismatch'; flows = 'photo-auto' }
        @{ tag = 'auto-ref'; scenario = 'auto-ref-fail'; flows = 'mask-auto' }
    )){
        $sf = Invoke-GateScenario $failCase.tag $failCase.scenario $k1Raw $failCase.flows
        if($sf.Code -eq 0 -or $null -eq $sf.Json){throw "Auto failure scenario $($failCase.tag) must fail the gate (exit=$($sf.Code)): $($sf.Output)"}
        $fSim = @($sf.Json.runs | Where-Object { $_.label -eq 'sim' })
        if($fSim.Count -ne 1 -or !$fSim[0].gated -or $fSim[0].pass){
            throw "Auto failure scenario $($failCase.tag) must record gated=true, pass=false."
        }
    }

    $sNarrowPass = Invoke-GateScenario 'auto-narrow-t2' 'auto-pass' $k1Raw 'mask-auto;photo-auto' 'T2'
    if($sNarrowPass.Code -ne 0 -or $null -eq $sNarrowPass.Json){
        throw "Narrowed -ExpectedTiers T2 on *-auto must pass when sim=T2 and ref=T0 (exit=$($sNarrowPass.Code)): $($sNarrowPass.Output)"
    }
    $sNarrowFail = Invoke-GateScenario 'auto-narrow-t1' 'auto-pass' $k1Raw 'photo-auto' 'T1'
    if($sNarrowFail.Code -eq 0 -or $null -eq $sNarrowFail.Json){
        throw "Narrowed -ExpectedTiers T1 on *-auto must fail when sim=T2 (exit=$($sNarrowFail.Code)): $($sNarrowFail.Output)"
    }
    $narrowSim = @($sNarrowFail.Json.runs | Where-Object { $_.label -eq 'sim' })
    $narrowRef = @($sNarrowFail.Json.runs | Where-Object { $_.label -eq 'ref' })
    if($narrowSim.Count -ne 1 -or $narrowSim[0].pass -or $narrowRef.Count -ne 1 -or !$narrowRef[0].pass){
        throw "Narrowed -ExpectedTiers T1 must fail sim (T2) without failing ref (T0)."
    }

    $sPairOk = Invoke-GateScenario 'pair-ok' 'pair-same-name-match' "$sameA;$sameB" 'mask-auto'
    if($sPairOk.Code -ne 0 -or $null -eq $sPairOk.Json){throw "pair-same-name-match must pass when each input matches its own reference (exit=$($sPairOk.Code)): $($sPairOk.Output)"}
    $pairSims = @($sPairOk.Json.runs | Where-Object { $_.label -eq 'sim' })
    if($pairSims.Count -ne 2){throw "Expected 2 sim runs for duplicate-basename pairing test."}
    foreach($row in $pairSims){
        if(!$row.pass -or !$row.compare.pass -or $row.compare.reference_raw_path -ne $row.raw_path -or $row.compare.reference_run_index -ne ($row.run_index + 1)){
            throw "Duplicate-basename Auto row paired with wrong reference: row=$($row.raw_path)#$($row.run_index), ref=$($row.compare.reference_raw_path)#$($row.compare.reference_run_index)."
        }
    }
    $sPairCross = Invoke-GateScenario 'pair-cross' 'pair-same-name-cross' "$sameA;$sameB" 'mask-auto'
    if($sPairCross.Code -eq 0 -or $null -eq $sPairCross.Json){throw "pair-same-name-cross must fail when dirB sim matches dirA ref instead of dirB ref."}
    $crossB = @($sPairCross.Json.runs | Where-Object { $_.label -eq 'sim' -and $_.raw_path -eq [IO.Path]::GetFullPath($sameB) })
    if($crossB.Count -ne 1 -or $crossB[0].pass -or $crossB[0].compare.pass){
        throw "dirB sim row must fail comparison against dirB ref."
    }
    Write-Output 'PASS gate-windows-vram.ps1 enforces #928 resident-budget labelling, Auto gating, and full-path reference pairing.'
} finally {
    if(Test-Path -LiteralPath $tempRoot){Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue}
}
