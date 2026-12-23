<#
.SYNOPSIS
  RawLab AI Denoise v2 one-click downloader & offline installer for Windows (x64).

.DESCRIPTION
  Supports automatic China GitHub Release mirror fallback, direct GitHub download,
  and offline installation from a local .tar.gz archive (e.g. Baidu Pan / Quark Pan).

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1 -Archive "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz"

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1 -Dest "D:\Models\RawLabAI"
#>
[CmdletBinding()]
param(
  [string]$Archive = "",
  [string]$Mirror = "",
  [string]$Url = "",
  [switch]$Direct,
  [string]$Dest = "",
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

# Pinned defaults from Shared/ai-models/catalog.json (windows-x64)
$DefaultPlatform = "windows-x64"
$DefaultUrl = "https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-windows-x64-1b821f236e91.tar.gz"
$DefaultArchiveName = "rawlab-ai-windows-x64-1b821f236e91.tar.gz"
$DefaultArchiveSha256 = "1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd"
$DefaultArchiveBytes = [uint64]248803849
$DefaultManifestSha256 = "2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
$DefaultUnpackedBytes = [uint64]269209881

$DefaultMirrors = @(
  "https://gh-proxy.org/",
  "https://hk.gh-proxy.org/",
  "https://gh-proxy.com/",
  "https://ghproxy.net/"
)

function Write-Info([string]$Message) { Write-Host "[RawLab AI] $Message" }
function Write-Warn([string]$Message) { Write-Warning "[RawLab AI] $Message" }
function Fail([string]$Message) { throw "[RawLab AI] 错误: $Message" }

function Test-UrlAllowed([string]$CandidateUrl) {
  if ($CandidateUrl.StartsWith("https://", [StringComparison]::OrdinalIgnoreCase)) { return }
  if ($AllowHttp -and $CandidateUrl.StartsWith("http://", [StringComparison]::OrdinalIgnoreCase)) { return }
  Fail "拒绝不安全的下载地址（仅允许 HTTPS）: $CandidateUrl"
}

function Resolve-CatalogPath {
  if (-not [string]::IsNullOrWhiteSpace($Catalog)) {
    if (-not (Test-Path -LiteralPath $Catalog -PathType Leaf)) {
      Fail "找不到指定的 catalog 文件: $Catalog"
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

function Load-Descriptor {
  $desc = [ordered]@{
    Url = $DefaultUrl
    ArchiveName = $DefaultArchiveName
    ArchiveSha256 = $DefaultArchiveSha256
    ArchiveBytes = $DefaultArchiveBytes
    ManifestSha256 = $DefaultManifestSha256
    UnpackedBytes = $DefaultUnpackedBytes
    Entries = @()
    CatalogFile = $null
  }
  $found = Resolve-CatalogPath
  if (-not $found) {
    Write-Info "未发现本地 catalog.json，使用内置模型元数据（$($desc.ArchiveName)）。"
    return $desc
  }
  try {
    $json = Get-Content -LiteralPath $found -Raw -Encoding UTF8 | ConvertFrom-Json
    $prop = $json.platforms.PSObject.Properties[$DefaultPlatform]
    if ($null -eq $prop -or $null -eq $prop.Value) { throw "Missing platform $DefaultPlatform" }
    $p = $prop.Value
    $desc.Url = [string]$p.url
    $desc.ArchiveName = [string]$p.archiveName
    $desc.ArchiveSha256 = ([string]$p.archiveSha256).ToLowerInvariant()
    $desc.ArchiveBytes = [uint64]$p.archiveBytes
    $desc.ManifestSha256 = ([string]$p.manifestSha256).ToLowerInvariant()
    $desc.UnpackedBytes = [uint64]$p.unpackedBytes
    $desc.Entries = @($p.entries)
    $desc.CatalogFile = $found
    Write-Info "已读取模型清单: $found"
  } catch {
    Write-Warn "解析 $found 失败（$_），回退至内置模型元数据。"
  }
  return $desc
}

function Get-Sha256Hex([string]$Path) {
  return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Test-ReparsePoint([System.IO.FileSystemInfo]$Item) {
  return (($Item.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -ne 0)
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
      Write-Warn "检测到符号链接/联接点，目录不符合校验要求: $($item.FullName)"
      return $false
    }
    if ($item.Name -in @(".DS_Store", "Thumbs.db", "desktop.ini") -or $item.Name.StartsWith("._")) {
      Write-Warn "检测到多余系统文件（$($item.Name)），RawLab 会拒绝加载: $Dir"
      return $false
    }
  }

  if ($Desc.Entries.Count -gt 0) {
    if ($allItems.Count -ne $Desc.Entries.Count) {
      Write-Warn "目录条目数量不符（实际 $($allItems.Count)，期望 $($Desc.Entries.Count)）: $Dir"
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
    Fail "压缩包不存在: $Path"
  }
  $fi = Get-Item -LiteralPath $Path -Force
  if (Test-ReparsePoint $fi) { Fail "压缩包不能是符号链接: $Path" }
  if ([uint64]$fi.Length -ne $Desc.ArchiveBytes) {
    Write-Warn "压缩包大小不匹配: 实际 $($fi.Length) B，期望 $($Desc.ArchiveBytes) B"
    return $false
  }
  Write-Info "正在校验压缩包 SHA-256..."
  $actualSha = Get-Sha256Hex $Path
  if ($actualSha -ne $Desc.ArchiveSha256) {
    Write-Warn "压缩包 SHA-256 不匹配: 实际 $actualSha，期望 $($Desc.ArchiveSha256)"
    return $false
  }
  Write-Info "压缩包 SHA-256 校验通过。"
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
    Write-Info "尝试下载: $candidate"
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
      Write-Warn "该下载源返回内容校验失败，切换下一个源..."
    } else {
      Write-Warn "该下载源连接失败或中断，切换下一个源..."
    }
  }

  if (Test-Path -LiteralPath $PartPath) { Remove-Item -LiteralPath $PartPath -Force -ErrorAction SilentlyContinue }
  Fail "所有在线下载源均失败。可从百度网盘 / 夸克网盘手动下载 $($Desc.ArchiveName) 后，使用 -Archive <路径> 离线安装。"
}

$desc = Load-Descriptor

if ([string]::IsNullOrWhiteSpace($StorageRoot)) {
  if (-not [string]::IsNullOrWhiteSpace($env:RAWLAB_APPDATA_ROOT)) {
    $StorageRoot = Join-Path $env:RAWLAB_APPDATA_ROOT "AI\DualDn"
  } elseif (-not [string]::IsNullOrWhiteSpace($env:LOCALAPPDATA)) {
    $StorageRoot = Join-Path $env:LOCALAPPDATA "RawLab\AI\DualDn"
  } else {
    Fail "无法确定 LOCALAPPDATA 路径，请通过 -StorageRoot 或 -Dest 手动指定。"
  }
}

$isCustomDest = -not [string]::IsNullOrWhiteSpace($Dest)
if ($isCustomDest) {
  $targetDir = [System.IO.Path]::GetFullPath($Dest)
  $parentDir = Split-Path -Parent $targetDir
} else {
  $parentDir = [System.IO.Path]::GetFullPath($StorageRoot)
  $targetDir = Join-Path $parentDir $desc.ManifestSha256
}

if ($DryRun) {
  $urls = Build-CandidateUrls $desc
  Write-Info "平台: $DefaultPlatform"
  Write-Info "压缩包: $($desc.ArchiveName) ($($desc.ArchiveBytes) bytes)"
  Write-Info "Archive SHA-256: $($desc.ArchiveSha256)"
  Write-Info "Manifest SHA-256: $($desc.ManifestSha256)"
  Write-Info "目标目录: $targetDir"
  if (-not [string]::IsNullOrWhiteSpace($Archive)) {
    Write-Info "来源: 本地离线包 $Archive"
  } else {
    Write-Info "候选下载源:"
    foreach ($u in $urls) { Write-Host "  - $u" }
  }
  exit 0
}

if ($Check) {
  if (Test-InstalledDirectory $targetDir $desc $false) {
    Write-Info "已安装且校验通过: $targetDir"
    exit 0
  }
  Write-Info "未安装或校验未通过: $targetDir"
  exit 1
}

if (-not $Force -and (Test-InstalledDirectory $targetDir $desc $false)) {
  Write-Info "检测到 AI 降噪模型已安装且完整: $targetDir"
  Write-Info "无需重复下载（如需强制重装请加 -Force）。"
  exit 0
}

$tarExe = Get-Command "tar.exe" -ErrorAction SilentlyContinue
if (-not $tarExe) {
  Fail "未找到系统内置 tar.exe（需 Windows 10 1803+ / Windows 11）。"
}

New-Item -ItemType Directory -Force -Path $parentDir | Out-Null
$token = [Guid]::NewGuid().ToString("N")
$partFile = Join-Path $parentDir ".download-$token.part"
$stagingDir = Join-Path $parentDir ".staging-$token"
$backupDir = $null

try {
  $archiveToExtract = ""
  if (-not [string]::IsNullOrWhiteSpace($Archive)) {
    Write-Info "使用本地离线包: $Archive"
    if (-not (Test-ArchiveFile $Archive $desc)) {
      Fail "本地离线包校验失败，请确认文件完整且与当前版本匹配（应为 $($desc.ArchiveName)）。"
    }
    $archiveToExtract = (Resolve-Path -LiteralPath $Archive).Path
  } else {
    Invoke-DownloadArchive $partFile $desc
    $archiveToExtract = $partFile
  }

  Write-Info "正在解压到临时目录..."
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
    Fail "tar.exe 解压失败（退出码 $tarExit）。"
  }

  Write-Info "正在校验解压目录结构与文件哈希..."
  if (-not (Test-InstalledDirectory $stagingDir $desc $true)) {
    Fail "解压后文件校验失败，已中止安装。"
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

  Write-Info "安装完成！"
  Write-Info "模型目录: $targetDir"
  if ($isCustomDest) {
    Write-Host ""
    Write-Info "你使用了自定义目录（方法 2），请设置环境变量 RAWLAB_AI_MODEL_OVERRIDE 后启动 RawLab："
    Write-Host "  setx RAWLAB_AI_MODEL_OVERRIDE `"$targetDir`""
    Write-Host "  # 或仅在当前 PowerShell 会话生效："
    Write-Host "  `$env:RAWLAB_AI_MODEL_OVERRIDE = `"$targetDir`""
  } else {
    Write-Info "请重启 RawLab，即可在「细节 → 降噪」或「设置 → 性能与 AI」中直接使用 AI 降噪。"
  }
} finally {
  if (Test-Path -LiteralPath $partFile) { Remove-Item -LiteralPath $partFile -Force -ErrorAction SilentlyContinue }
  if (Test-Path -LiteralPath $stagingDir) { Remove-Item -LiteralPath $stagingDir -Recurse -Force -ErrorAction SilentlyContinue }
}
