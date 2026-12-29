<#
.SYNOPSIS
  RawLab AI models one-click downloader & offline installer for Windows (x64).

.DESCRIPTION
  Covers AI Denoise v2 (windows-x64), Select Object (SAM 2.1 small, object-mask-onnx-mixed),
  and Select Subject (BiRefNet lite, subject-mask-directml-1024/768/512).
  Supports automatic China GitHub Release mirror fallback, direct GitHub download,
  and offline installation from a local .tar.gz file or folder (e.g. Baidu Pan / Quark Pan).

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1 -Model object

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1 -Model subject-all

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1 -Archive "$env:USERPROFILE\Downloads\rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz"

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1 -Archive "$env:USERPROFILE\Downloads\RawLabModels"

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1 -Model denoise -Dest "D:\Models\RawLabAI"
#>
[CmdletBinding()]
param(
  [string]$Model = "",
  [string]$Archive = "",
  [string]$Mirror = "",
  [string]$Url = "",
  [switch]$Direct,
  [string]$Dest = "",
  [string]$AiRoot = "",
  [string]$StorageRoot = "",
  [string]$Catalog = "",
  [switch]$Check,
  [switch]$Force,
  [switch]$DryRun,
  [switch]$AllowHttp,
  [switch]$Help
)

$ErrorActionPreference = "Stop"

if ($Help) {
  Get-Help $MyInvocation.MyCommand.Path -Detailed
  exit 0
}

$DefaultMirrors = @(
  "https://gh-proxy.org/",
  "https://hk.gh-proxy.org/",
  "https://gh-proxy.com/",
  "https://ghproxy.net/"
)

$AllWindowsKeys = @(
  "windows-x64",
  "object-mask-onnx-mixed",
  "subject-mask-directml-1024",
  "subject-mask-directml-768",
  "subject-mask-directml-512"
)

# Pinned defaults from Shared/ai-models/catalog.json (Windows x64)
$BuiltinDescriptors = [ordered]@{
  "windows-x64" = [ordered]@{
    Key = "windows-x64"
    Label = "AI Denoise (DualDn v2 DirectML)"
    Subdir = "DualDn"
    Url = "https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-windows-x64-1b821f236e91.tar.gz"
    ArchiveName = "rawlab-ai-windows-x64-1b821f236e91.tar.gz"
    ArchiveSha256 = "1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd"
    ArchiveBytes = [uint64]248803849
    ManifestSha256 = "2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
    UnpackedBytes = [uint64]269209881
  }
  "object-mask-onnx-mixed" = [ordered]@{
    Key = "object-mask-onnx-mixed"
    Label = "Select Object (SAM 2.1 small ONNX)"
    Subdir = "ObjectMask"
    Url = "https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz"
    ArchiveName = "rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz"
    ArchiveSha256 = "18eb3d2d600815bf7fa75bf6c0b041d3ef6d7d53e5535a8bc632899094714117"
    ArchiveBytes = [uint64]73439778
    ManifestSha256 = "b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd"
    UnpackedBytes = [uint64]79629093
  }
  "subject-mask-directml-1024" = [ordered]@{
    Key = "subject-mask-directml-1024"
    Label = "Select Subject (BiRefNet lite Detailed 1024)"
    Subdir = "SubjectMask\subject-mask-directml-1024"
    Url = "https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-1024-0ccd8d9c202b.tar.gz"
    ArchiveName = "rawlab-ai-subject-mask-directml-1024-0ccd8d9c202b.tar.gz"
    ArchiveSha256 = "0ccd8d9c202bfec9e1c272793bb3294c72b314aece3a20adb2a46c412c1d43c4"
    ArchiveBytes = [uint64]81908012
    ManifestSha256 = "722f009b906004ae076b6cd4a50a8a1a50572afb9648ebae904a734629b33b28"
    UnpackedBytes = [uint64]102659194
  }
  "subject-mask-directml-768" = [ordered]@{
    Key = "subject-mask-directml-768"
    Label = "Select Subject (BiRefNet lite Balanced 768)"
    Subdir = "SubjectMask\subject-mask-directml-768"
    Url = "https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-768-62eda36a8ef3.tar.gz"
    ArchiveName = "rawlab-ai-subject-mask-directml-768-62eda36a8ef3.tar.gz"
    ArchiveSha256 = "62eda36a8ef37581a5ae8b6f6ad809fbeaad22e338a24c13948d5d2d75cde1c0"
    ArchiveBytes = [uint64]81902106
    ManifestSha256 = "97f5705b36829f7f0d4448b244e29997d7d6c7c5501665eb8093ffad80ccd022"
    UnpackedBytes = [uint64]97658720
  }
  "subject-mask-directml-512" = [ordered]@{
    Key = "subject-mask-directml-512"
    Label = "Select Subject (BiRefNet lite Fast 512)"
    Subdir = "SubjectMask\subject-mask-directml-512"
    Url = "https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-512-5107ab72a566.tar.gz"
    ArchiveName = "rawlab-ai-subject-mask-directml-512-5107ab72a566.tar.gz"
    ArchiveSha256 = "5107ab72a566b0f5b1cb86db27e71469cddab8a7f641372ff936cf53c7bacf61"
    ArchiveBytes = [uint64]81895661
    ManifestSha256 = "6600411a7068c61e6b77507584023e2c34b1c169ad70c22c17d984cf67f5e3ec"
    UnpackedBytes = [uint64]94401817
  }
}

function Write-Info([string]$Message) { Write-Host "[RawLab AI] $Message" }
function Write-Warn([string]$Message) { Write-Warning "[RawLab AI] $Message" }
function Fail([string]$Message) { throw "[RawLab AI] Error: $Message" }

function Test-UrlAllowed([string]$CandidateUrl) {
  if ($CandidateUrl.StartsWith("https://", [StringComparison]::OrdinalIgnoreCase)) { return }
  if ($AllowHttp -and $CandidateUrl.StartsWith("http://", [StringComparison]::OrdinalIgnoreCase)) { return }
  Fail "Rejected insecure download URL (HTTPS required): $CandidateUrl"
}

function Resolve-CatalogPath {
  if (-not [string]::IsNullOrWhiteSpace($Catalog)) {
    if (-not (Test-Path -LiteralPath $Catalog -PathType Leaf)) {
      Fail "Catalog file not found: $Catalog"
    }
    return (Resolve-Path -LiteralPath $Catalog).Path
  }
  $candidates = @()
  if ($PSScriptRoot) {
    $candidates += (Join-Path $PSScriptRoot "..\..\Shared\ai-models\catalog.json")
  }
  if ($env:LOCALAPPDATA) {
    $candidates += (Join-Path $env:LOCALAPPDATA "RawLab.Desktop\current\ai-model-catalog.json")
  }
  $candidates += (Join-Path (Get-Location).Path "ai-model-catalog.json")

  foreach ($c in $candidates) {
    if (Test-Path -LiteralPath $c -PathType Leaf) {
      return (Resolve-Path -LiteralPath $c).Path
    }
  }
  return $null
}

function Load-AllDescriptors {
  $map = [ordered]@{}
  $found = Resolve-CatalogPath
  $json = $null
  if ($found) {
    try {
      $json = Get-Content -LiteralPath $found -Raw -Encoding UTF8 | ConvertFrom-Json
      Write-Info "Loaded model catalog: $found"
    } catch {
      Write-Warn "Failed to parse $found ($_), falling back to built-in metadata."
      $json = $null
    }
  } else {
    Write-Info "Local catalog.json not found; using built-in model metadata."
  }

  foreach ($key in $AllWindowsKeys) {
    $base = $BuiltinDescriptors[$key]
    $desc = [ordered]@{
      Key = $base.Key
      Label = $base.Label
      Subdir = $base.Subdir
      Url = $base.Url
      ArchiveName = $base.ArchiveName
      ArchiveSha256 = $base.ArchiveSha256
      ArchiveBytes = $base.ArchiveBytes
      ManifestSha256 = $base.ManifestSha256
      UnpackedBytes = $base.UnpackedBytes
      Entries = @()
      CatalogFile = $null
    }
    if ($null -ne $json -and $null -ne $json.platforms) {
      $prop = $json.platforms.PSObject.Properties[$key]
      if ($null -ne $prop -and $null -ne $prop.Value) {
        $p = $prop.Value
        $desc.Url = [string]$p.url
        $desc.ArchiveName = [string]$p.archiveName
        $desc.ArchiveSha256 = ([string]$p.archiveSha256).ToLowerInvariant()
        $desc.ArchiveBytes = [uint64]$p.archiveBytes
        $desc.ManifestSha256 = ([string]$p.manifestSha256).ToLowerInvariant()
        $desc.UnpackedBytes = [uint64]$p.unpackedBytes
        $desc.Entries = @($p.entries)
        $desc.CatalogFile = $found
      }
    }
    $map[$key] = $desc
  }
  return $map
}

function Get-Sha256Hex([string]$Path) {
  return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Test-ReparsePoint([System.IO.FileSystemInfo]$Item) {
  return (($Item.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -ne 0)
}

function Add-UniqueKey([System.Collections.Generic.List[string]]$List, [string]$Key) {
  if (-not $List.Contains($Key)) {
    $List.Add($Key)
  }
}

function Resolve-ModelSpec([string]$Spec) {
  $keys = New-Object System.Collections.Generic.List[string]
  $parts = $Spec.Split(',')
  foreach ($raw in $parts) {
    $token = $raw.Trim().ToLowerInvariant()
    if ([string]::IsNullOrWhiteSpace($token)) { continue }
    switch ($token) {
      "all" {
        Add-UniqueKey $keys "windows-x64"
        Add-UniqueKey $keys "object-mask-onnx-mixed"
        Add-UniqueKey $keys "subject-mask-directml-1024"
      }
      "all-tiers" {
        foreach ($k in $AllWindowsKeys) { Add-UniqueKey $keys $k }
      }
      "denoise" { Add-UniqueKey $keys "windows-x64" }
      "object" { Add-UniqueKey $keys "object-mask-onnx-mixed" }
      "subject" { Add-UniqueKey $keys "subject-mask-directml-1024" }
      "subject-1024" { Add-UniqueKey $keys "subject-mask-directml-1024" }
      "subject-768" { Add-UniqueKey $keys "subject-mask-directml-768" }
      "subject-512" { Add-UniqueKey $keys "subject-mask-directml-512" }
      "subject-all" {
        Add-UniqueKey $keys "subject-mask-directml-1024"
        Add-UniqueKey $keys "subject-mask-directml-768"
        Add-UniqueKey $keys "subject-mask-directml-512"
      }
      "windows-x64" { Add-UniqueKey $keys "windows-x64" }
      "object-mask-onnx-mixed" { Add-UniqueKey $keys "object-mask-onnx-mixed" }
      "subject-mask-directml-1024" { Add-UniqueKey $keys "subject-mask-directml-1024" }
      "subject-mask-directml-768" { Add-UniqueKey $keys "subject-mask-directml-768" }
      "subject-mask-directml-512" { Add-UniqueKey $keys "subject-mask-directml-512" }
      default {
        Fail "Unknown -Model value: $raw (valid: all, all-tiers, denoise, object, subject, subject-1024, subject-768, subject-512, subject-all)"
      }
    }
  }
  return $keys
}

function Resolve-KeyForArchiveFile([string]$Path, $Descriptors) {
  $fi = Get-Item -LiteralPath $Path -Force
  if (Test-ReparsePoint $fi) { Fail "Archive must not be a symlink: $Path" }
  $base = $fi.Name
  foreach ($key in $AllWindowsKeys) {
    if ($base -eq $Descriptors[$key].ArchiveName) {
      return $key
    }
  }
  $actualBytes = [uint64]$fi.Length
  $actualSha = $null
  foreach ($key in $AllWindowsKeys) {
    if ($actualBytes -eq $Descriptors[$key].ArchiveBytes) {
      if ($null -eq $actualSha) { $actualSha = Get-Sha256Hex $Path }
      if ($actualSha -eq $Descriptors[$key].ArchiveSha256) {
        return $key
      }
    }
  }
  Fail "Could not identify which Windows model package matches archive: $Path. Verify the file or specify -Model explicitly."
}

function Resolve-KeysForArchiveDir([string]$DirPath, $Descriptors) {
  $keys = New-Object System.Collections.Generic.List[string]
  foreach ($key in $AllWindowsKeys) {
    $candidate = Join-Path $DirPath $Descriptors[$key].ArchiveName
    if (Test-Path -LiteralPath $candidate -PathType Leaf) {
      $fi = Get-Item -LiteralPath $candidate -Force
      if (-not (Test-ReparsePoint $fi)) {
        Add-UniqueKey $keys $key
      }
    }
  }
  if ($keys.Count -eq 0) {
    Fail "No Windows model .tar.gz archives found in directory: $DirPath"
  }
  return $keys
}

function Resolve-KeyForCustomUrl([string]$CandidateUrl, $Descriptors) {
  $clean = $CandidateUrl.Split('?')[0].Split('#')[0]
  $parts = $clean.Split('/')
  $base = $parts[$parts.Length - 1]
  foreach ($key in $AllWindowsKeys) {
    if ($base -eq $Descriptors[$key].ArchiveName) {
      return $key
    }
  }
  Fail "Could not infer model from -Url filename; please pass -Model (e.g. -Model denoise or -Model object)."
}

function Test-InstalledDirectory([string]$Dir, $Desc, [bool]$VerifyHashes = $false) {
  if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { return $false }
  $rootItem = Get-Item -LiteralPath $Dir -Force
  if (Test-ReparsePoint $rootItem) { return $false }

  $manifest = Join-Path $Dir "manifest.json"
  if (-not (Test-Path -LiteralPath $manifest -PathType Leaf)) { return $false }
  if ((Get-Sha256Hex $manifest) -ne $Desc.ManifestSha256) { return $false }

  $allItems = @(Get-ChildItem -LiteralPath $Dir -Recurse -Force)
  foreach ($item in $allItems) {
    if (Test-ReparsePoint $item) {
      Write-Warn "Symlink/junction detected; directory fails verification: $($item.FullName)"
      return $false
    }
    if ($item.Name -in @(".DS_Store", "Thumbs.db", "desktop.ini") -or $item.Name.StartsWith("._")) {
      Write-Warn "Unexpected OS junk file ($($item.Name)) detected; RawLab will reject: $Dir"
      return $false
    }
  }

  if ($Desc.Entries.Count -gt 0) {
    if ($allItems.Count -ne $Desc.Entries.Count) {
      Write-Warn "Entry count mismatch (actual $($allItems.Count), expected $($Desc.Entries.Count)): $Dir"
      return $false
    }
    foreach ($entry in $Desc.Entries) {
      $rel = ([string]$entry.path).Replace('/', [System.IO.Path]::DirectorySeparatorChar)
      $full = Join-Path $Dir $rel
      if ($entry.kind -eq "directory") {
        if (-not (Test-Path -LiteralPath $full -PathType Container)) { return $false }
      } else {
        if (-not (Test-Path -LiteralPath $full -PathType Leaf)) { return $false }
        $fi = Get-Item -LiteralPath $full -Force
        if ([uint64]$fi.Length -ne [uint64]$entry.bytes) { return $false }
        if ($VerifyHashes -and $entry.sha256) {
          if ((Get-Sha256Hex $full) -ne ([string]$entry.sha256).ToLowerInvariant()) { return $false }
        }
      }
    }
  }
  return $true
}

function Test-ArchiveFile([string]$Path, $Desc) {
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
    Fail "Archive file not found: $Path"
  }
  $fi = Get-Item -LiteralPath $Path -Force
  if (Test-ReparsePoint $fi) { Fail "Archive must not be a symlink: $Path" }
  if ([uint64]$fi.Length -ne $Desc.ArchiveBytes) {
    Write-Warn "Archive size mismatch: actual $($fi.Length) B, expected $($Desc.ArchiveBytes) B"
    return $false
  }
  Write-Info "Verifying archive SHA-256..."
  $actualSha = Get-Sha256Hex $Path
  if ($actualSha -ne $Desc.ArchiveSha256) {
    Write-Warn "Archive SHA-256 mismatch: actual $actualSha, expected $($Desc.ArchiveSha256)"
    return $false
  }
  Write-Info "Archive SHA-256 verified."
  return $true
}

function Build-CandidateUrls($Desc) {
  $urls = New-Object System.Collections.Generic.List[string]
  if (-not [string]::IsNullOrWhiteSpace($Url)) {
    Test-UrlAllowed $Url
    $urls.Add($Url)
    return $urls
  }
  Test-UrlAllowed $Desc.Url
  if (-not $Direct) {
    if (-not [string]::IsNullOrWhiteSpace($Mirror)) {
      $prefix = $Mirror.TrimEnd('/') + '/'
      Test-UrlAllowed $prefix
      $urls.Add($prefix + $Desc.Url)
    }
    foreach ($m in $DefaultMirrors) {
      $urls.Add($m + $Desc.Url)
    }
  }
  $urls.Add($Desc.Url)
  return $urls
}

function Invoke-DownloadArchive([string]$PartPath, $Desc) {
  $candidates = Build-CandidateUrls $Desc
  $curlExe = Get-Command "curl.exe" -ErrorAction SilentlyContinue

  foreach ($candidate in $candidates) {
    Write-Info "Downloading: $candidate"
    if (Test-Path -LiteralPath $PartPath) { Remove-Item -LiteralPath $PartPath -Force -ErrorAction SilentlyContinue }
    $ok = $false
    if ($curlExe) {
      $prevEap = $ErrorActionPreference
      $ErrorActionPreference = "Continue"
      try {
        & $curlExe.Source -fL --connect-timeout 15 --speed-limit 10240 --speed-time 20 --retry 1 --progress-bar -o $PartPath $candidate
        $ok = ($LASTEXITCODE -eq 0)
      } catch {
        $ok = $false
      } finally {
        $ErrorActionPreference = $prevEap
      }
    } else {
      try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $candidate -OutFile $PartPath -UseBasicParsing -TimeoutSec 120
        $ok = $true
      } catch {
        $ok = $false
      }
    }
    if ($ok -and (Test-Path -LiteralPath $PartPath -PathType Leaf)) {
      if (Test-ArchiveFile $PartPath $Desc) { return }
      Write-Warn "Mirror content failed verification; trying next source..."
    } else {
      Write-Warn "Download failed or timed out; trying next source..."
    }
  }

  if (Test-Path -LiteralPath $PartPath) { Remove-Item -LiteralPath $PartPath -Force -ErrorAction SilentlyContinue }
  Fail "All online download sources failed. Download $($Desc.ArchiveName) from Baidu Pan / Quark Pan and pass -Archive <path>."
}

$descriptors = Load-AllDescriptors

if ([string]::IsNullOrWhiteSpace($AiRoot)) {
  if (-not [string]::IsNullOrWhiteSpace($env:RAWLAB_APPDATA_ROOT)) {
    $AiRoot = Join-Path $env:RAWLAB_APPDATA_ROOT "AI"
  } elseif (-not [string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) {
    $AiRoot = Join-Path $env:LOCALAPPDATA "RawLab\AI"
  } else {
    Fail "Cannot determine LOCALAPPDATA; please specify -AiRoot or -Dest."
  }
}

$hasArchive = -not [string]::IsNullOrWhiteSpace($Archive)
$archiveIsDir = $false
if ($hasArchive) {
  if (Test-Path -LiteralPath $Archive -PathType Container) {
    $archiveIsDir = $true
  } elseif (-not (Test-Path -LiteralPath $Archive -PathType Leaf)) {
    Fail "Archive path not found: $Archive"
  }
}

$isCustomDest = -not [string]::IsNullOrWhiteSpace($Dest)
$hasStorageRoot = -not [string]::IsNullOrWhiteSpace($StorageRoot)
$hasUrl = -not [string]::IsNullOrWhiteSpace($Url)

$selectedKeys = New-Object System.Collections.Generic.List[string]
if (-not [string]::IsNullOrWhiteSpace($Model)) {
  $selectedKeys = Resolve-ModelSpec $Model
} elseif ($isCustomDest) {
  $selectedKeys = Resolve-ModelSpec "denoise"
} elseif ($hasArchive) {
  if ($archiveIsDir) {
    $selectedKeys = Resolve-KeysForArchiveDir $Archive $descriptors
  } else {
    $selectedKeys.Add((Resolve-KeyForArchiveFile $Archive $descriptors))
  }
} elseif ($hasUrl) {
  $selectedKeys.Add((Resolve-KeyForCustomUrl $Url $descriptors))
} else {
  $selectedKeys = Resolve-ModelSpec "all"
}

if ($selectedKeys.Count -eq 0) {
  Fail "No models selected."
}

if ($isCustomDest) {
  if ($selectedKeys.Count -ne 1 -or $selectedKeys[0] -ne "windows-x64") {
    Fail "-Dest (RAWLAB_AI_MODEL_OVERRIDE) is supported only for AI Denoise (-Model denoise); Select Subject and Select Object must be installed to the standard application data directory."
  }
}

if ($hasStorageRoot -and $selectedKeys.Count -gt 1) {
  Fail "-StorageRoot applies to a single model only; use -AiRoot when installing multiple models."
}

if ($hasUrl -and $selectedKeys.Count -gt 1) {
  Fail "-Url targets a single archive; please specify one model via -Model."
}

if ($hasArchive -and (-not $archiveIsDir) -and $selectedKeys.Count -gt 1) {
  Fail "Passing a single archive file requires a single model; pass a folder containing multiple .tar.gz archives to -Archive to install multiple models."
}

$tarExe = $null
if (-not $DryRun -and -not $Check) {
  $tarExe = Get-Command "tar.exe" -ErrorAction SilentlyContinue
  if (-not $tarExe) {
    Fail "Built-in tar.exe not found (requires Windows 10 1803+ / Windows 11)."
  }
}

$anyMissing = $false
foreach ($key in $selectedKeys) {
  $desc = $descriptors[$key]
  if ($isCustomDest) {
    $targetDir = [System.IO.Path]::GetFullPath($Dest)
    $parentDir = Split-Path -Parent $targetDir
  } elseif ($hasStorageRoot) {
    $parentDir = [System.IO.Path]::GetFullPath($StorageRoot)
    $targetDir = Join-Path $parentDir $desc.ManifestSha256
  } else {
    $parentDir = [System.IO.Path]::GetFullPath((Join-Path $AiRoot $desc.Subdir))
    $targetDir = Join-Path $parentDir $desc.ManifestSha256
  }

  $resolvedArchive = ""
  if ($hasArchive) {
    if ($archiveIsDir) {
      $resolvedArchive = Join-Path $Archive $desc.ArchiveName
      if (-not (Test-Path -LiteralPath $resolvedArchive -PathType Leaf)) {
        Fail "Archive $($desc.ArchiveName) for model $key not found in directory: $Archive"
      }
    } else {
      $resolvedArchive = $Archive
    }
  }

  if ($DryRun) {
    $urls = Build-CandidateUrls $desc
    Write-Info "=== $($desc.Label) ($key) ==="
    Write-Info "Archive: $($desc.ArchiveName) ($($desc.ArchiveBytes) bytes)"
    Write-Info "Archive SHA-256: $($desc.ArchiveSha256)"
    Write-Info "Manifest SHA-256: $($desc.ManifestSha256)"
    Write-Info "Target directory: $targetDir"
    if (-not [string]::IsNullOrWhiteSpace($resolvedArchive)) {
      Write-Info "Source: local archive $resolvedArchive"
    } else {
      Write-Info "Candidate URLs:"
      foreach ($u in $urls) { Write-Host "  - $u" }
    }
    continue
  }

  if ($Check) {
    if (Test-InstalledDirectory $targetDir $desc $false) {
      Write-Info "[$key] Installed and verified: $targetDir"
    } else {
      Write-Info "[$key] Not installed or failed check: $targetDir"
      $anyMissing = $true
    }
    continue
  }

  if (-not $Force -and (Test-InstalledDirectory $targetDir $desc $false)) {
    Write-Info "[$key] $($desc.Label) is already installed: $targetDir"
    Write-Info "Skipping download (use -Force to reinstall)."
    continue
  }

  Write-Info "Installing [$key] $($desc.Label)..."
  New-Item -ItemType Directory -Force -Path $parentDir | Out-Null
  $token = [Guid]::NewGuid().ToString("N")
  $partFile = Join-Path $parentDir ".download-$token.part"
  $stagingDir = Join-Path $parentDir ".staging-$token"
  $backupDir = $null

  try {
    $archiveToExtract = ""
    if (-not [string]::IsNullOrWhiteSpace($resolvedArchive)) {
      Write-Info "Using local archive: $resolvedArchive"
      if (-not (Test-ArchiveFile $resolvedArchive $desc)) {
        Fail "Local archive failed verification; expected $($desc.ArchiveName)."
      }
      $archiveToExtract = (Resolve-Path -LiteralPath $resolvedArchive).Path
    } else {
      Invoke-DownloadArchive $partFile $desc
      $archiveToExtract = $partFile
    }

    Write-Info "Extracting to staging directory..."
    New-Item -ItemType Directory -Force -Path $stagingDir | Out-Null
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
      & $tarExe.Source -xzf $archiveToExtract -C $stagingDir
      $tarExit = $LASTEXITCODE
    } finally {
      $ErrorActionPreference = $prevEap
    }
    if ($tarExit -ne 0) {
      Fail "tar.exe extraction failed (exit code $tarExit)."
    }

    Write-Info "Verifying extracted files and SHA-256 hashes..."
    if (-not (Test-InstalledDirectory $stagingDir $desc $true)) {
      Fail "Post-extraction verification failed; installation aborted."
    }

    if (Test-Path -LiteralPath $targetDir) {
      $backupDir = Join-Path $parentDir ".replacing-$token"
      Move-Item -LiteralPath $targetDir -Destination $backupDir
    }
    try {
      Move-Item -LiteralPath $stagingDir -Destination $targetDir
    } catch {
      if ($backupDir -and (Test-Path -LiteralPath $backupDir) -and -not (Test-Path -LiteralPath $targetDir)) {
        Move-Item -LiteralPath $backupDir -Destination $targetDir -ErrorAction SilentlyContinue
      }
      throw
    }
    if ($backupDir -and (Test-Path -LiteralPath $backupDir)) {
      Remove-Item -LiteralPath $backupDir -Recurse -Force -ErrorAction SilentlyContinue
    }

    Write-Info "[$key] Installed: $targetDir"
    if ($isCustomDest) {
      Write-Host ""
      Write-Info "Custom directory (Method 2, AI Denoise only): set RAWLAB_AI_MODEL_OVERRIDE before starting RawLab:"
      Write-Host "  setx RAWLAB_AI_MODEL_OVERRIDE `"$targetDir`""
      Write-Host "  # Or for the current PowerShell session only:"
      Write-Host "  `$env:RAWLAB_AI_MODEL_OVERRIDE = `"$targetDir`""
    }
  } finally {
    if (Test-Path -LiteralPath $partFile) { Remove-Item -LiteralPath $partFile -Force -ErrorAction SilentlyContinue }
    if (Test-Path -LiteralPath $stagingDir) { Remove-Item -LiteralPath $stagingDir -Recurse -Force -ErrorAction SilentlyContinue }
  }
}

if ($Check) {
  if ($anyMissing) { exit 1 }
  exit 0
}

if (-not $DryRun -and -not $isCustomDest) {
  Write-Info "All selected models are ready. Restart RawLab to use them."
}
