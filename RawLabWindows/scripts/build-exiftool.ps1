[CmdletBinding()]
param([Parameter(Mandatory)][string]$Output)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
function Resolve-ExifToolCacheDir([string]$RepoRoot, [string]$EnvCacheDir) {
    if ([string]::IsNullOrWhiteSpace($EnvCacheDir)) {
        return Join-Path $RepoRoot 'build/tools'
    }
    return $EnvCacheDir.Trim()
}
function Test-ExifToolArchive([string]$Path, [string]$ExpectedSha256) {
    try {
        return (Test-Path -LiteralPath $Path -PathType Leaf) -and
            ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -eq $ExpectedSha256)
    } catch {
        return $false
    }
}
function Enter-ExifToolArchiveLock([string]$LockPath, [int]$TimeoutSeconds = 90) {
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    while ($true) {
        try {
            return [System.IO.File]::Open(
                $LockPath,
                [System.IO.FileMode]::OpenOrCreate,
                [System.IO.FileAccess]::ReadWrite,
                [System.IO.FileShare]::None
            )
        } catch [System.IO.IOException] {
            if ([DateTime]::UtcNow -ge $deadline) {
                throw "Timed out waiting for ExifTool cache lock: $LockPath"
            }
            Start-Sleep -Milliseconds 250
        }
    }
}
function Remove-ExifToolNonRuntimeFiles([string]$ExifToolRoot) {
    $filesDir = Join-Path $ExifToolRoot 'exiftool_files'
    if (!(Test-Path -LiteralPath $filesDir -PathType Container)) {
        throw "ExifTool runtime directory missing: $filesDir"
    }
    foreach ($dirName in @('t', 'html', 'arg_files', 'config_files', 'fmt_files')) {
        $dirPath = Join-Path $filesDir $dirName
        if (Test-Path -LiteralPath $dirPath) {
            Remove-Item -LiteralPath $dirPath -Recurse -Force
        }
    }
    foreach ($fileName in @('Changes', 'README', 'windows_exiftool.txt', 'selftest.pl', '.pre-commit-hooks.yaml', 'build_geolocation', 'exiftool')) {
        $filePath = Join-Path $filesDir $fileName
        if (Test-Path -LiteralPath $filePath) {
            Remove-Item -LiteralPath $filePath -Force
        }
    }
    $libDir = Join-Path $filesDir 'lib'
    if (Test-Path -LiteralPath $libDir -PathType Container) {
        Get-ChildItem -LiteralPath $libDir -Recurse -File -Filter '*.pod' | ForEach-Object {
            Remove-Item -LiteralPath $_.FullName -Force
        }
    }
    foreach ($required in @('ExifTool.exe', 'exiftool_files/perl.exe', 'exiftool_files/exiftool.pl',
                            'exiftool_files/LICENSE', 'exiftool_files/Licenses_Strawberry_Perl.zip',
                            'exiftool_files/readme_windows.txt')) {
        $reqPath = Join-Path $ExifToolRoot $required
        if (!(Test-Path -LiteralPath $reqPath -PathType Leaf) -or (Get-Item -LiteralPath $reqPath).Length -le 0) {
            throw "Required ExifTool runtime or license file missing after pruning: $reqPath"
        }
    }
}
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$cache = Resolve-ExifToolCacheDir $repo $env:RAWLAB_SOURCE_ARCHIVE_CACHE
$archive = Join-Path $cache 'exiftool-13.59_64.zip'
$sha256 = '577257dd22baebe77157d905792d6ed2c5916cd03aa627f40b2175db12110ac6'
New-Item -ItemType Directory -Force $cache | Out-Null
# This is the Windows packager linked by exiftool.org. Its ZIP differs from
# the SourceForge distribution, so pin this archive's own SHA-256.
if (!(Test-ExifToolArchive $archive $sha256)) {
    $lock = Enter-ExifToolArchiveLock "$archive.lock"
    try {
        if (!(Test-ExifToolArchive $archive $sha256)) {
            # The packager's host times out now and then (it failed hosted checks more than once), so an
            # unmodified copy on the project's asset release is tried next; the checksum below gates either one.
            $sources = @(
                'https://oliverbetz.de/cms/files/Artikel/ExifTool-for-Windows/exiftool-13.59_64.zip',
                'https://github.com/dancancer/RawLab/releases/download/assets-v1/exiftool-13.59_64.zip'
            )
            $downloaded = $false
            $tempArchive = "$archive.tmp.$PID"
            try {
                foreach ($attempt in 1..3) {
                    foreach ($source in $sources) {
                        try {
                            Remove-Item -LiteralPath $tempArchive -Force -ErrorAction SilentlyContinue
                            Invoke-WebRequest $source -OutFile $tempArchive -TimeoutSec 60 -UseBasicParsing
                            if ((Get-FileHash -LiteralPath $tempArchive -Algorithm SHA256).Hash -ne $sha256) {
                                throw "ExifTool archive checksum mismatch from $source."
                            }
                            if (!(Test-ExifToolArchive $archive $sha256)) {
                                if (Test-Path -LiteralPath $archive) {
                                    Remove-Item -LiteralPath $archive -Force
                                }
                                [System.IO.File]::Move($tempArchive, $archive)
                            }
                            $downloaded = $true
                            break
                        } catch {
                            Remove-Item -LiteralPath $tempArchive -Force -ErrorAction SilentlyContinue
                            $failure = $_
                        }
                    }
                    if ($downloaded) { break }
                    if ($attempt -eq 3) { throw $failure }
                    Start-Sleep -Seconds (5 * $attempt)
                }
            } finally {
                Remove-Item -LiteralPath $tempArchive -Force -ErrorAction SilentlyContinue
            }
        }
    } finally {
        if ($null -ne $lock) { $lock.Dispose() }
    }
}
if (!(Test-ExifToolArchive $archive $sha256)) { throw 'ExifTool archive checksum mismatch.' }
$destination = Join-Path $Output 'ExifTool'
New-Item -ItemType Directory -Force $destination | Out-Null
Expand-Archive -LiteralPath $archive -DestinationPath $destination -Force
Remove-ExifToolNonRuntimeFiles $destination
# Preserve -config "": Windows PowerShell 5.1 drops empty native arguments.
$process = New-Object System.Diagnostics.Process
$process.StartInfo.FileName = Join-Path $destination 'ExifTool.exe'
$process.StartInfo.Arguments = '-config "" -ver'
$process.StartInfo.UseShellExecute = $false
$process.StartInfo.RedirectStandardOutput = $true
try {
    $process.Start() | Out-Null
    $version = $process.StandardOutput.ReadToEnd()
    $process.WaitForExit()
    if ($process.ExitCode -ne 0 -or $version.Trim() -ne '13.59') { throw 'Unexpected ExifTool version.' }
} finally {
    $process.Dispose()
}
