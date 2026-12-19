# Installs the Windows pool's JIT launcher on a Windows pool host (docs/process/ci.md, "Local
# runner pools"). Run from an elevated PowerShell on the pool host. -Source is a directory holding
# a `git archive` of the commit to install, unpacked (scripts\ci\jit_launcher.py,
# scripts\ci\runner_job_guard.py, scripts\ci\jit\job-started-windows.sh). The files go to
# C:\RawLabJIT (no whitespace: runner v2.339.1 invokes .sh hooks as `-e {0}` without quotes), where
# Administrators and SYSTEM have full control and the CI account may only read and run, so a job
# cannot change what checks the next job. The hook and the launcher run on a Python 3.12 installed
# for all users into C:\RawLabJIT\python beforehand, and Git for Windows must be installed for all
# users (C:\Program Files\Git\bin\bash.exe and C:\Program Files\Git\usr\bin\bash.exe): the launcher
# puts C:\Program Files\Git\bin first on every runner's PATH, so the runner runs the .sh hook with
# admin-owned non-interactive Git bash (which loads no startup or PowerShell profile scripts).
# Prints the SHA-256 of every installed file, removes any retired job-started.ps1, then registers
# the launcher as a startup task of the CI account.
# The launcher never sees the dispatcher token: job documents arrive through the ssh forced command.
# ASCII only: Windows PowerShell 5.1 reads BOM-less files in the system code page.
param(
  [Parameter(Mandatory = $true)][string]$Source,
  [string]$Account = 'rawlab-ci',
  [string]$Root = 'C:\RawLabJIT',
  [string]$Config = 'C:\RawLabCI\jit\launcher.json',
  [string]$Log = ''
)
$ErrorActionPreference = 'Stop'
if ($Root -match '\s') { throw "Root path must not contain whitespace: $Root" }
if ([string]::IsNullOrWhiteSpace($Log)) {
  $Log = Join-Path (Split-Path -Parent $Config) 'logs\launcher.log'
}
if ($Log -match '[\r\n"]') { throw "Log path must not contain quotes or line breaks: $Log" }
$python = Join-Path $Root 'python\python.exe'
$bash = 'C:\Program Files\Git\bin\bash.exe'
$realBash = 'C:\Program Files\Git\usr\bin\bash.exe'
$files = [ordered]@{
  'scripts\ci\jit_launcher.py' = 'jit_launcher.py'
  'scripts\ci\runner_job_guard.py' = 'runner_job_guard.py'
  'scripts\ci\jit\job-started-windows.sh' = 'job-started-windows.sh'
}
foreach ($path in @($python, $Config, $bash, $realBash)) {
  if (!(Test-Path -LiteralPath $path)) { throw "Missing $path" }
}
foreach ($dir in @($Root, (Join-Path $Root 'python'))) {
  if ((Get-Item -LiteralPath $dir -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw "$dir must not be a symbolic link or junction"
  }
}
# Replace $Root's DACL cleanly first (stripping inherited and any stale explicit non-admin ACEs)
# using locale-independent SIDs (*S-1-5-32-544 Administrators, *S-1-5-18 SYSTEM), then copy files,
# reset inherited ACLs across all children (including pre-existing $Root\python), and finally set
# ownership on $Root and every installed file to Administrators.
$adminSid = New-Object System.Security.Principal.SecurityIdentifier 'S-1-5-32-544'
$inherit = [System.Security.AccessControl.InheritanceFlags]'ContainerInherit, ObjectInherit'
$cleanAcl = New-Object System.Security.AccessControl.DirectorySecurity
$cleanAcl.SetAccessRuleProtection($true, $false)
$cleanAcl.AddAccessRule((New-Object System.Security.AccessControl.FileSystemAccessRule(
  $adminSid, 'FullControl', $inherit, 'None', 'Allow')))
Set-Acl -LiteralPath $Root -AclObject $cleanAcl
& icacls $Root /inheritance:r /grant:r '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-18:(OI)(CI)F' "${Account}:(OI)(CI)RX" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "icacls failed on $Root" }
$retired = Join-Path $Root 'job-started.ps1'
if (Test-Path -LiteralPath $retired) {
  Remove-Item -LiteralPath $retired -Force
  Write-Output "Removed retired $retired"
}
foreach ($entry in $files.GetEnumerator()) {
  $from = Join-Path $Source $entry.Key
  $to = Join-Path $Root $entry.Value
  Copy-Item -LiteralPath $from -Destination $to -Force
  $want = (Get-FileHash -Algorithm SHA256 -LiteralPath $from).Hash
  $got = (Get-FileHash -Algorithm SHA256 -LiteralPath $to).Hash
  if ($want -ne $got) { throw "$to does not match $from" }
  Write-Output ('{0}  {1}' -f $got.ToLower(), $to)
}
$hookBytes = [System.IO.File]::ReadAllBytes((Join-Path $Root 'job-started-windows.sh'))
if ($hookBytes -contains 13) { throw 'job-started-windows.sh must use LF line endings, not CRLF' }
& icacls "$Root\*" /reset /T /C | Out-Null
if ($LASTEXITCODE -ne 0) { throw "icacls /reset failed under $Root" }
& icacls $Root /setowner '*S-1-5-32-544' /T /C | Out-Null
if ($LASTEXITCODE -ne 0) { throw "icacls /setowner failed on $Root" }
# Task Scheduler stores the password to start the task without a logon; RawLab never sees it.
$credential = Get-Credential -UserName $Account -Message 'Password of the CI account'
$launcher = Join-Path $Root 'jit_launcher.py'
$action = New-ScheduledTaskAction -Execute $python -Argument "-I `"$launcher`" serve --config `"$Config`" --log `"$Log`""
$trigger = New-ScheduledTaskTrigger -AtStartup
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 999 `
  -RestartInterval (New-TimeSpan -Minutes 1) -StartWhenAvailable -AllowStartIfOnBatteries `
  -DontStopIfGoingOnBatteries -MultipleInstances IgnoreNew
Register-ScheduledTask -TaskName 'RawLab JIT launcher' -Action $action -Trigger $trigger -Settings $settings `
  -User $credential.UserName -Password $credential.GetNetworkCredential().Password -RunLevel Limited -Force | Out-Null
Start-ScheduledTask -TaskName 'RawLab JIT launcher'
Write-Output 'Registered and started the RawLab JIT launcher task.'
