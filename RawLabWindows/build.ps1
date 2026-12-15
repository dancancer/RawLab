[CmdletBinding()]
param([switch]$Test, [switch]$SelfContained, [string]$DotNet, [string]$CMake, [string]$Python,
    [string]$RawPath, [string]$RawDirectory = 'Z:\Photo\2019\2019-02-02',
    [string]$RumSdkZip, [switch]$NoRumSdk, [switch]$AIDenoise, [string]$DualDnModel, [string]$OnnxRuntimeRoot,
    [switch]$ReleasePackage, [string]$ReleaseVersion, [int]$ReleaseBuild, [string]$UpdateTrustFile,
    [string]$DualDnManifestSha256, [string]$ReleaseOutput, [string]$AnalogDir, [string]$AnalogRootPubkeys)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$native = Join-Path $repo 'build/windows-native'
$output = Join-Path $repo 'build/RawLab-Windows'
if ($ReleasePackage) {
    $versionSource = Get-Content -LiteralPath (Join-Path $repo 'Shared/version.json') -Raw | ConvertFrom-Json
    if (!$PSBoundParameters.ContainsKey('ReleaseVersion')) { $ReleaseVersion = [string]$versionSource.version }
    if (!$PSBoundParameters.ContainsKey('ReleaseBuild')) { $ReleaseBuild = [int]$versionSource.build }
    if (!$UpdateTrustFile) { throw 'Release packages require -UpdateTrustFile with the permanent public key.' }
    if ($ReleaseVersion -notmatch '^\d+\.\d+\.\d+$' -or $ReleaseBuild -lt 1) { throw 'Supply the authorized -ReleaseVersion and positive -ReleaseBuild.' }
    if ($ReleaseVersion -ne [string]$versionSource.version -or $ReleaseBuild -ne [int]$versionSource.build) {
        throw "ReleaseVersion/ReleaseBuild ($ReleaseVersion/$ReleaseBuild) must match Shared/version.json ($($versionSource.version)/$($versionSource.build))."
    }
    $SelfContained = $true
    $UpdateTrustFile = (Resolve-Path -LiteralPath $UpdateTrustFile).Path
    if (!$ReleaseOutput) { $ReleaseOutput = Join-Path $repo "build/release-$ReleaseVersion-windows-x64" }
    if (Test-Path -LiteralPath $ReleaseOutput) { throw 'Release output already exists; choose a new output directory.' }
    $output = Join-Path $ReleaseOutput 'publish'
}
if (!$DotNet) {
    $localSdk = Join-Path $repo 'build/tools/dotnet/dotnet.exe'
    $DotNet = if (Test-Path $localSdk) { $localSdk } else { 'dotnet' }
}
if (!$CMake) {
    $command = Get-Command cmake -ErrorAction SilentlyContinue
    if ($command) { $CMake = $command.Source }
    else {
        $vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
        if (!(Test-Path $vswhere)) { throw 'Install Visual Studio 2022 Build Tools with Desktop development with C++ and CMake.' }
        $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        $CMake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
    }
}
function Invoke-Checked([string]$Executable, [string[]]$Arguments) {
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Executable failed with exit code $LASTEXITCODE" }
}
function Assert-ReleaseAIOutput([string]$PublishDir) {
    $bundled = Join-Path $PublishDir 'AI/DualDn'
    if (Test-Path -LiteralPath $bundled) {
        throw "Release output must not contain bundled AI models: $bundled"
    }
    $catalog = Join-Path $PublishDir 'ai-model-catalog.json'
    if (!(Test-Path -LiteralPath $catalog -PathType Leaf)) {
        throw "Release output is missing ai-model-catalog.json: $catalog"
    }
}
function Assert-ReleaseAnalogOutput([string]$PublishDir, [bool]$ExpectAnalog) {
    $analogDir = Join-Path $PublishDir 'AnalogAssets'
    $engine = Join-Path $PublishDir 'rawlab_analog.dll'
    if ($ExpectAnalog) {
        if (!(Test-Path -LiteralPath $engine -PathType Leaf) -or (Get-Item -LiteralPath $engine).Length -le 0) {
            throw "Release output is missing or empty Analog engine: $engine"
        }
        foreach ($asset in @('diffusion_catalog.roptics','film_pack_v3.rfilm')) {
            $path = Join-Path $analogDir $asset
            if (!(Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -le 0) {
                throw "Release output is missing or empty Analog asset: $path"
            }
        }
    } else {
        if (Test-Path -LiteralPath $engine) {
            throw "OSS release output must not contain rawlab_analog.dll: $engine"
        }
        if (Test-Path -LiteralPath $analogDir) {
            throw "OSS release output must not contain AnalogAssets: $analogDir"
        }
    }
}
function Assert-AnalogRootPubkeys([bool]$Release, [string]$EngineDir, [string]$RootPubkeys) {
    # Official Pro packages compile the root public keys into the engine; without them nothing may be built.
    if ($Release -and $EngineDir -and [string]::IsNullOrWhiteSpace($RootPubkeys)) {
        throw 'AnalogRootPubkeys (or RAWLAB_ANALOG_ROOT_PUBKEYS) is required for a Pro release package'
    }
}
function Get-AnalogCMakeOptions([string]$EngineDir, [bool]$Release, [string]$RootPubkeys) {
    if (!$EngineDir) { return @('-DRAWLAB_ANALOG_DIR=') }
    # Pro builds always pass both flags, so a stale CMake cache never decides official versus dev.
    if ($Release) { $official = 'ON' } else { $official = 'OFF'; $RootPubkeys = '' }
    @("-DRAWLAB_ANALOG_DIR=$($EngineDir.Replace('\','/'))", "-DRAWLAB_ANALOG_OFFICIAL_BUILD=$official", "-DRAWLAB_ANALOG_ROOT_PUBKEYS=$RootPubkeys")
}
function Assert-ReleaseAnalogEngine([string]$DllPath, [string]$ExpectedRoots) {
    # Same rules and messages as scripts/release/check_analog_engine.py --expect official;
    # the Windows release host packages with Windows PowerShell and has no guaranteed Python.
    if ([string]::IsNullOrWhiteSpace($ExpectedRoots)) {
        throw 'AnalogRootPubkeys (or RAWLAB_ANALOG_ROOT_PUBKEYS) is required for a Pro release package'
    }
    # ISO-8859-1 maps each byte to one character, so ordinal string offsets are byte offsets.
    $data = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($DllPath))
    $prefix = 'RAWLAB-ANALOG-BUILD-V1|'
    $first = $data.IndexOf($prefix, [StringComparison]::Ordinal)
    if ($first -lt 0) { throw "FAIL ${DllPath}: no Analog build marker" }
    if ($data.IndexOf($prefix, $first + 1, [StringComparison]::Ordinal) -ge 0) { throw "FAIL ${DllPath}: multiple Analog build markers" }
    $end = $data.IndexOf([char]0, $first)
    if ($end -lt 0) { throw "FAIL ${DllPath}: malformed Analog build marker" }
    # Ordinal keys, as in the Python dict; a PowerShell hashtable would ignore case.
    $fields = New-Object 'System.Collections.Generic.Dictionary[string,string]'
    foreach ($part in $data.Substring($first + $prefix.Length, $end - $first - $prefix.Length).Split('|')) {
        $separator = $part.IndexOf('=')
        if ($separator -ge 0) { $fields[$part.Substring(0, $separator)] = $part.Substring($separator + 1) }
    }
    if (!$fields.ContainsKey('official') -or !$fields.ContainsKey('roots')) { throw "FAIL ${DllPath}: malformed Analog build marker" }
    if ($fields['official'] -cne '1') { throw "FAIL ${DllPath}: expected an official build, found official=$($fields['official'])" }
    if ($fields['roots'] -cne $ExpectedRoots) { throw "FAIL ${DllPath}: root keys differ from RAWLAB_ANALOG_ROOT_PUBKEYS" }
    $keyIds = @($fields['roots'].Split(',') | Where-Object { $_ } | ForEach-Object { $_.Split(':')[0] }) -join ','
    Write-Host "PASS ${DllPath}: official=1 roots=$keyIds"
}
# ---------------------------------------------------------------------------
# Aliyun RUM PC SDK 0.4.4 (usage analytics). Release packages carry it by
# default and report env=PROD. -NoRumSdk builds an offline package without
# analytics; -RumSdkZip uses a local copy of the vendor archive. Otherwise the
# archive comes from the main worktree's .cache/shared, downloaded once from
# the vendor URL. The archive and DLL SHA-256 are pinned; a mismatch fails.
# ---------------------------------------------------------------------------
$rumSdkUrl = 'https://rum-sdk.oss-cn-hangzhou.aliyuncs.com/native/AlibabaCloud_RUM_Windows_0.4.4.zip'
$rumSdkSha256 = 'bfa05c0718a57eb7e94c9494499bd3c84305a3cc39b76d6a9096667553928994'
function Get-SharedCache {
    # Native stderr must not stop the build when this is not a git checkout.
    $ErrorActionPreference = 'Continue'
    $git = Get-Command git -ErrorAction SilentlyContinue
    if ($git) {
        $common = & $git.Source -C $repo rev-parse --path-format=absolute --git-common-dir 2>$null
        if ($LASTEXITCODE -eq 0 -and $common) { return Join-Path (Split-Path $common -Parent) '.cache/shared' }
    }
    Join-Path $repo '.cache/shared'
}
function Get-RumSdkZip {
    if ($RumSdkZip) {
        if (!(Test-Path -LiteralPath $RumSdkZip -PathType Leaf)) { throw "RUM SDK archive not found: $RumSdkZip" }
        $archive = (Resolve-Path -LiteralPath $RumSdkZip).Path
    } else {
        $archive = Join-Path (Get-SharedCache) 'aliyun-rum/windows/0.4.4/sdk.zip'
        if (!(Test-Path -LiteralPath $archive)) {
            New-Item -ItemType Directory -Force (Split-Path $archive) | Out-Null
            $partial = "$archive.download"
            try { Invoke-WebRequest $rumSdkUrl -OutFile $partial -UseBasicParsing }
            catch { throw "Cannot download the RUM SDK from $rumSdkUrl. Pass -RumSdkZip <AlibabaCloud_RUM_Windows_0.4.4.zip>, or -NoRumSdk for an offline package without analytics." }
            if ((Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash -ne $rumSdkSha256) {
                Remove-Item -LiteralPath $partial
                throw "Downloaded RUM SDK archive has an unexpected SHA-256: $rumSdkUrl"
            }
            Move-Item -LiteralPath $partial -Destination $archive
        }
    }
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $rumSdkSha256) { throw "Unexpected RUM SDK archive SHA-256: $archive" }
    $archive
}
if (!$AnalogDir -and $env:RAWLAB_ANALOG_DIR) { $AnalogDir = $env:RAWLAB_ANALOG_DIR }
if (!$AnalogRootPubkeys) { $AnalogRootPubkeys = $env:RAWLAB_ANALOG_ROOT_PUBKEYS }
Assert-AnalogRootPubkeys ([bool]$ReleasePackage) $AnalogDir $AnalogRootPubkeys
if ($ReleasePackage) {
    Invoke-Checked $DotNet @('run','--project',"$repo/scripts/release/update-manifest/UpdateManifest.csproj",'-c','Release','--','config',$UpdateTrustFile)
}
$rumProperty = if ($NoRumSdk) { '-p:RawLabRumSdk=false' } else { "-p:RawLabRumSdkZip=$(Get-RumSdkZip)" }
$enableAi = [bool]($AIDenoise -or $DualDnModel -or $ReleasePackage)
$bundleAiModel = [bool]($DualDnModel -and !$ReleasePackage)
$aiOptions = @('-DSONY2FUJI_ENABLE_AI_DENOISE=OFF','-DSONY2FUJI_ENABLE_DIRECTML=OFF')
if ($enableAi) {
    if (!$OnnxRuntimeRoot) {
        $aiCacheRoot = if ($env:RAWLAB_AI_SHARED_CACHE) { $env:RAWLAB_AI_SHARED_CACHE } else { Get-SharedCache }
        $aiCache = Join-Path $aiCacheRoot 'onnxruntime/windows-directml-1.23.0'
        $OnnxRuntimeRoot = & "$PSScriptRoot/build-ai-dependencies.ps1" -CacheDirectory $aiCache -Output (Join-Path $aiCache 'installed')
    }
    $OnnxRuntimeRoot = (Resolve-Path -LiteralPath $OnnxRuntimeRoot).Path
    if ((Get-Content -LiteralPath "$OnnxRuntimeRoot/VERSION_NUMBER" -Raw).Trim() -ne '1.23.0') { throw 'Windows DualDn requires ONNX Runtime DirectML 1.23.0.' }
    $runtimePins = @{
        'onnxruntime.dll' = 'f5131591edac6b0a8090d0e329040a49319d7a689cb5b465235fbf7030fa8027'
        'onnxruntime_providers_shared.dll' = '3b27e1417d12b73a6a34d80414c083e359e092d2f0ce572d7e67be8cdbe9e825'
        'DirectML.dll' = '9c9e6d822561c6c41b90e6994b3e8857cf1d66dbfb1e0c4c799c7c89b4e92da1'
    }
    foreach ($name in $runtimePins.Keys) {
        if ((Get-FileHash -LiteralPath "$OnnxRuntimeRoot/lib/$name" -Algorithm SHA256).Hash -ne $runtimePins[$name]) { throw "Unexpected AI runtime: $name" }
    }
    $testPackage = ''
    if ($DualDnModel) {
        $DualDnModel = (Resolve-Path -LiteralPath $DualDnModel).Path
        $testPackage = $DualDnModel.Replace('\','/')
    }
    # Clear cached RAWLAB_DUALDN_TEST_PACKAGE on incremental builds when no model dir is supplied.
    $aiOptions = @('-DSONY2FUJI_ENABLE_AI_DENOISE=ON','-DSONY2FUJI_ENABLE_DIRECTML=ON',"-DONNXRUNTIME_ROOT=$($OnnxRuntimeRoot.Replace('\','/'))","-DRAWLAB_DUALDN_TEST_PACKAGE=$testPackage")
}
$vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$environment = & cmd.exe /d /s /c "`"$vs/VC/Auxiliary/Build/vcvars64.bat`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'Cannot initialize the MSVC x64 build environment.' }
foreach ($line in $environment) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
}
if (!$Python) { $Python = & "$PSScriptRoot/build-host-python.ps1" -Directory "$repo/build/tools/python-lens" }
Invoke-Checked $Python @((Join-Path $repo 'scripts/assets/prepare.py'), '--group', 'luts')
$fixture = ''
if ($Test) {
    & "$PSScriptRoot/tests/BuildScriptChecks.ps1"
    Invoke-Checked $DotNet @('test',"$PSScriptRoot/tests/RawLabWindows.Tests.csproj",'-c','Release','--filter','Suite=updates')
    if (!$RawPath) { $RawPath = (Get-ChildItem -LiteralPath $RawDirectory -File -Filter '*.ARW' | Sort-Object Name | Select-Object -First 1).FullName }
    if (!$RawPath -or !(Test-Path -LiteralPath $RawPath)) { throw 'Supply -RawPath pointing to an external RAW fixture.' }
    # Test only a local copy; the external photo directory is read-only input.
    $fixtureDir = Join-Path $repo 'build/windows-fixtures'
    New-Item -ItemType Directory -Force $fixtureDir | Out-Null
    $fixture = Join-Path $fixtureDir ('primary' + [IO.Path]::GetExtension($RawPath))
    Copy-Item -LiteralPath $RawPath -Destination $fixture -Force
    Write-Host "Test fixture: $RawPath"
}
if ($AnalogDir) {
    $AnalogDir = (Resolve-Path -LiteralPath $AnalogDir).Path
    if (!(Test-Path -LiteralPath "$AnalogDir/CMakeLists.txt" -PathType Leaf)) {
        throw "AnalogDir does not contain CMakeLists.txt: $AnalogDir"
    }
}
$analogOptions = @(Get-AnalogCMakeOptions $AnalogDir ([bool]$ReleasePackage) $AnalogRootPubkeys)
Invoke-Checked $CMake (@('-S',"$PSScriptRoot/native",'-B',$native,'-A','x64','-DBUILD_TESTING=ON','-DSONY2FUJI_TEST_PORTABLE_HDR=ON',"-DPython3_EXECUTABLE=$Python","-DSONY2FUJI_TEST_RAW=$($fixture.Replace('\','/'))") + $aiOptions + $analogOptions)
Invoke-Checked $CMake @('--build',$native,'--config','Release','--parallel')
$iconPath=Join-Path $native 'RawLab.ico'
& "$PSScriptRoot/build-icon.ps1" -Source "$repo/RawLabMac/Resources/AppIcon.png" -Output $iconPath
$publish = @('publish',"$PSScriptRoot/RawLabWindows.csproj",'-c','Release','-r','win-x64','-o',$output,'--self-contained',([bool]$SelfContained).ToString().ToLowerInvariant(),"-p:ApplicationIcon=$iconPath",$rumProperty)
if ($ReleasePackage) {
    $publish += @("-p:RawLabUpdateTrustFile=$UpdateTrustFile", "-p:Version=$ReleaseVersion", "-p:FileVersion=$ReleaseVersion.$ReleaseBuild", "-p:InformationalVersion=$ReleaseVersion+build.$ReleaseBuild")
}
Invoke-Checked $DotNet $publish
if ((Test-Path -LiteralPath "$output/alibabacloud_rum.dll") -eq [bool]$NoRumSdk) { throw 'The package RUM SDK presence does not match -NoRumSdk.' }
& "$PSScriptRoot/build-exiftool.ps1" -Output $output
Copy-Item "$native/core/Release/sony2fuji.dll", "$native/cli/Release/sony2fuji.exe", "$native/Release/raw.dll" $output -Force
Copy-Item "$native/hdr-display/Release/rawlab-hdr-display.dll" $output -Force
$analogDest = Join-Path $output 'AnalogAssets'
if (Test-Path -LiteralPath $analogDest) { Remove-Item -LiteralPath $analogDest -Recurse -Force }
$analogEngine = Join-Path $output 'rawlab_analog.dll'
if (Test-Path -LiteralPath $analogEngine) { Remove-Item -LiteralPath $analogEngine -Force }
if ($AnalogDir) {
    # The core loads the engine from the directory that holds sony2fuji.dll; the main program never links it.
    $builtEngine = "$native/core/rawlab_analog/Release/rawlab_analog.dll"
    if (!(Test-Path -LiteralPath $builtEngine -PathType Leaf)) { throw "Missing Analog engine: $builtEngine" }
    Copy-Item -LiteralPath $builtEngine -Destination $output -Force
    New-Item -ItemType Directory -Force $analogDest | Out-Null
    foreach ($asset in @('diffusion_catalog.roptics','film_pack_v3.rfilm')) {
        $srcAsset = Join-Path "$AnalogDir/assets" $asset
        if (!(Test-Path -LiteralPath $srcAsset -PathType Leaf)) { throw "Missing Analog asset: $srcAsset" }
        Copy-Item -LiteralPath $srcAsset -Destination $analogDest -Force
    }
}
$aiDestination = Join-Path $output 'AI/DualDn'
if (Test-Path -LiteralPath $aiDestination) { Remove-Item -LiteralPath $aiDestination -Recurse -Force }
if ($enableAi) {
    foreach ($name in $runtimePins.Keys) { Copy-Item -LiteralPath "$OnnxRuntimeRoot/lib/$name" $output -Force }
    if ($DualDnModel) {
        $env:PATH = "$output;$env:PATH"
        $probe = "$native/bin/Release/dualdn_probe.exe"
        Invoke-Checked $probe @('--validate',$DualDnModel)
        # Release packages validate -DualDnModel at build time only and never copy weights into the product.
        if ($bundleAiModel) {
            New-Item -ItemType Directory -Force $aiDestination | Out-Null
            $aiManifest = Get-Content -LiteralPath "$DualDnModel/manifest.json" -Raw | ConvertFrom-Json
            $isV2 = ($aiManifest.PSObject.Properties.Name -contains 'format_version') -and ($aiManifest.format_version -eq 2)
            if ($isV2) {
                foreach ($name in @('ansel_coarse_bayer.onnx','ansel_coarse_xtrans.onnx','ansel_fine.onnx','raw.onnx','blind_rgb.onnx','Ansel-LICENSE.txt','DualDn-LICENSE.txt','NAFNet-LICENSE.txt')) {
                    Copy-Item -LiteralPath "$DualDnModel/$name" $aiDestination -Force
                }
                # Windows ships ONNX/DirectML only; omit unbundled Apple Core ML resources from the manifest.
                foreach ($section in @('ansel','dualdn_raw','blind_rgb')) {
                    if ($aiManifest.PSObject.Properties.Name -contains $section) {
                        $aiManifest.$section.PSObject.Properties.Remove('coreml')
                    }
                }
            } else {
                foreach ($name in @('raw.onnx','isp.onnx','rgb.onnx','DualDn-LICENSE.txt')) { Copy-Item -LiteralPath "$DualDnModel/$name" $aiDestination -Force }
                foreach ($name in @('blind_rgb.onnx','Restormer-LICENSE.txt')) {
                    if (Test-Path -LiteralPath "$DualDnModel/$name") { Copy-Item -LiteralPath "$DualDnModel/$name" $aiDestination -Force }
                }
                $aiManifest.PSObject.Properties.Remove('coreml')
                if ($aiManifest.PSObject.Properties.Name -contains 'blind_rgb') { $aiManifest.blind_rgb.PSObject.Properties.Remove('coreml') }
            }
            [System.IO.File]::WriteAllText((Join-Path $aiDestination 'manifest.json'), ($aiManifest | ConvertTo-Json -Depth 100), [System.Text.UTF8Encoding]::new($false))
            Invoke-Checked $probe @('--validate',$aiDestination)
        }
    }
} else {
    foreach ($name in @('onnxruntime.dll','onnxruntime_providers_shared.dll','DirectML.dll')) {
        if (Test-Path -LiteralPath "$output/$name") { Remove-Item -LiteralPath "$output/$name" }
    }
}
$schemas = Join-Path $output 'AgentSchemas'
New-Item -ItemType Directory -Force $schemas | Out-Null
Copy-Item "$repo/lutools/docs/edit-json-v*.schema.json", "$repo/lutools/examples/edit-recipes/complete-v4.json" $schemas -Force
# Package the compiler runtime app-locally; users do not need Visual Studio.
$vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$redist = Get-ChildItem "$vs/VC/Redist/MSVC" -Directory | Where-Object Name -Match '^\d+\.' | Sort-Object Name -Descending | Select-Object -First 1
$crt = Get-ChildItem "$($redist.FullName)/x64" -Directory -Filter '*.CRT' | Select-Object -First 1
if (!$crt) { throw 'Cannot locate the Visual C++ redistributable runtime.' }
Copy-Item "$($crt.FullName)/*.dll" $output -Force
$openmp = Get-ChildItem "$($redist.FullName)/x64" -Directory -Filter '*.OpenMP' | Select-Object -First 1
if (!$openmp) { throw 'Cannot locate the Visual C++ OpenMP runtime.' }
Copy-Item "$($openmp.FullName)/*.dll" $output -Force
$licenses = Join-Path $output 'Licenses'
New-Item -ItemType Directory -Force $licenses | Out-Null
$aiLicenses = Join-Path $licenses 'DualDn'
if (Test-Path -LiteralPath $aiLicenses) { Remove-Item -LiteralPath $aiLicenses -Recurse -Force }
if ($enableAi) {
    New-Item -ItemType Directory -Force $aiLicenses | Out-Null
    if ($bundleAiModel) {
        Copy-Item -LiteralPath "$DualDnModel/DualDn-LICENSE.txt" "$aiLicenses/LICENSE" -Force
        foreach ($extraLicense in @('Ansel-LICENSE.txt','NAFNet-LICENSE.txt','Restormer-LICENSE.txt')) {
            if (Test-Path -LiteralPath "$DualDnModel/$extraLicense") {
                Copy-Item -LiteralPath "$DualDnModel/$extraLicense" $aiLicenses -Force
            }
        }
    }
    Copy-Item -LiteralPath "$OnnxRuntimeRoot/LICENSE" "$aiLicenses/ONNX-Runtime-LICENSE" -Force
    Copy-Item -LiteralPath "$OnnxRuntimeRoot/ThirdPartyNotices.txt" "$aiLicenses/ONNX-Runtime-ThirdPartyNotices.txt" -Force
    Copy-Item -LiteralPath "$OnnxRuntimeRoot/licenses/DirectML" $aiLicenses -Recurse -Force
}
$libtiffLicense = Join-Path $native 'licenses/libtiff/LICENSE.md'
if (!(Test-Path $libtiffLicense)) { throw 'The native build did not export the libtiff license.' }
Copy-Item "$native/licenses/*" $licenses -Recurse -Force
Copy-Item "$native/core/x3f-licenses.txt" "$licenses/X3F-Dependencies.txt" -Force
New-Item -ItemType Directory -Force "$licenses/x3f-rust" | Out-Null
Copy-Item "$native/core/x3f-rust-licenses/*" "$licenses/x3f-rust" -Recurse -Force
Copy-Item "$repo/lutools/third_party/Adobe-DNG-SDK-LICENSE.txt", "$repo/lutools/third_party/rawspeed-camera-calibration.inc", "$repo/RawLabMac/Resources/Licenses/libspng-LICENSE.txt" $licenses -Force
Copy-Item "$PSScriptRoot/Licenses/*" $licenses -Force
Copy-Item "$PSScriptRoot/ThirdPartyNotices.md", "$PSScriptRoot/README.md" $output -Force
Copy-Item "$repo/LICENSE" $output -Force
Copy-Item "$repo/LICENSE" "$licenses/RawLab-GPL-3.0.txt" -Force
Copy-Item "$repo/LICENSE-ALIYUN-RUM-EXCEPTION" "$licenses/RawLab-Aliyun-RUM-Exception.txt" -Force
Copy-Item "$repo/LICENSE-RAWLAB-ANALOG-EXCEPTION" "$licenses/RawLab-Analog-Exception.txt" -Force
Copy-Item "$repo/docs/reference/licensing.md" "$licenses/RawLab-Licensing.md" -Force
Copy-Item "$repo/lutools/flog-2-new/F-Log2_LUT_overview_Ver.2.0E.pdf" "$output/LUTs" -Force
if ($Test) {
    Copy-Item "$native/Release/raw.dll", "$($openmp.FullName)/*.dll" "$native/core/Release" -Force
    $env:PATH = "$output;$env:PATH"
    $ctest = Join-Path (Split-Path $CMake) 'ctest.exe'
    Invoke-Checked $ctest @('--test-dir',$native,'-C','Release','--output-on-failure','--no-tests=error')
    # Archives preserve timestamps; force a fresh managed test assembly.
    Invoke-Checked $DotNet @('build',"$PSScriptRoot/tests/RawLabWindows.Tests.csproj",'-c','Release','--no-incremental')
    $testOut = (& $DotNet msbuild "$PSScriptRoot/tests/RawLabWindows.Tests.csproj" -getProperty:TargetDir -p:Configuration=Release).Trim()
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $testOut)) { throw 'Cannot resolve the WPF test output directory.' }
    Copy-Item "$native/core/Release/sony2fuji.dll", "$native/Release/raw.dll", "$($crt.FullName)/*.dll", "$($openmp.FullName)/*.dll" $testOut -Force
    Copy-Item "$native/hdr-display/Release/rawlab-hdr-display.dll" $testOut -Force
    # An OSS test run must not pick up the engine or assets a previous Pro run left in the test output.
    foreach ($stale in @("$testOut/rawlab_analog.dll", "$testOut/AnalogAssets")) {
        if (Test-Path -LiteralPath $stale) { Remove-Item -LiteralPath $stale -Recurse -Force }
    }
    if ($AnalogDir) {
        Copy-Item "$output/rawlab_analog.dll" $testOut -Force
        Copy-Item "$output/AnalogAssets" $testOut -Recurse -Force
    }
    Copy-Item "$output/ExifTool" $testOut -Recurse -Force
    $env:RAWLAB_TEST_REPO = $repo
    $env:RAWLAB_TEST_RAW = $fixture
    $env:RAWLAB_TEST_RESULTS = "$repo/build/windows-v08-results"
    if ($enableAi) {
        foreach ($name in $runtimePins.Keys) { Copy-Item -LiteralPath "$output/$name" $testOut -Force }
    }
    if ($bundleAiModel) {
        Copy-Item "$output/AI" $testOut -Recurse -Force
        $env:RAWLAB_TEST_AI_RAW = "$repo/lutools/tests/fixtures/bayer-demosaic.dng"
        Invoke-Checked $DotNet @('test',"$PSScriptRoot/tests/RawLabWindows.Tests.csproj",'-c','Release','--no-build','--filter','Suite=ai-window')
    }
    Invoke-Checked $DotNet @('test',"$PSScriptRoot/tests/RawLabWindows.Tests.csproj",'-c','Release','--no-build','--filter','Suite=ai-panel')
    Invoke-Checked $DotNet @('test',"$PSScriptRoot/tests/RawLabWindows.Tests.csproj",'-c','Release','--no-build','--filter','Suite=about')
    Invoke-Checked $DotNet @('test',"$PSScriptRoot/tests/RawLabWindows.Tests.csproj",'-c','Release','--no-build','--filter','Suite=default')
}
if ($ReleasePackage) {
    # Release packages must never bundle AI model weights and must ship the download catalog.
    Assert-ReleaseAIOutput $output
    Assert-ReleaseAnalogOutput $output ([bool]$AnalogDir)
    if ($AnalogDir) { Assert-ReleaseAnalogEngine (Join-Path $output 'rawlab_analog.dll') $AnalogRootPubkeys }
    # Package only after native libraries, runtimes, notices and compiler runtimes are copied.
    $tools = Join-Path (Get-SharedCache) 'velopack/1.2.161/tools'
    if (!(Test-Path -LiteralPath "$tools/vpk.exe")) { Invoke-Checked $DotNet @('tool','install','vpk','--version','1.2.161','--tool-path',$tools) }
    $installed = & $DotNet tool list --tool-path $tools
    if ($LASTEXITCODE -ne 0 -or -not ($installed -match 'vpk\s+1\.2\.161\s')) { throw 'Unexpected vpk version.' }
    Invoke-Checked "$tools/vpk.exe" @('pack','--packId','RawLab.Desktop','--packVersion',$ReleaseVersion,'--runtime','win-x64','--packDir',$output,
        '--mainExe','RawLab.exe','--channel','stable','--outputDir',$ReleaseOutput)
    if (!(Get-ChildItem -LiteralPath $ReleaseOutput -Filter '*Setup.exe')) { throw 'Velopack did not produce a current-user Setup.' }
    if (!(Get-ChildItem -LiteralPath $ReleaseOutput -Filter '*-full.nupkg')) { throw 'Velopack did not produce an update package.' }
    $minZipUtc = New-Object System.DateTime 1980, 1, 2, 0, 0, 0, ([System.DateTimeKind]::Utc)
    Get-ChildItem -LiteralPath $output -Recurse -File | Where-Object { $_.LastWriteTimeUtc -lt $minZipUtc } | ForEach-Object {
        $_.LastWriteTimeUtc = $minZipUtc
    }
    Compress-Archive -Path "$output/*" -DestinationPath "$ReleaseOutput/RawLab-Windows-$ReleaseVersion-x64.zip"
    Get-ChildItem -LiteralPath $ReleaseOutput -File | Get-FileHash -Algorithm SHA256
}
Write-Host "Built: $output/RawLab.exe"
