# Installs the Windows pool's JIT launcher (docs/process/ci.md, "Local runner pools"; a later pool,
# not phase 1). Run from an elevated PowerShell on the pool host. -Source is a directory holding
# a `git archive` of the commit to install, unpacked (scripts\ci\jit_launcher.py,
# scripts\ci\runner_job_guard.py, scripts\ci\jit\job-started.ps1). The files go to C:\RawLabJIT,
# where Administrators and SYSTEM have full control and the CI account may only read and run, so
# a job cannot change what checks the next job. The hook and the launcher run on a Python 3.12
# installed for all users into C:\RawLabJIT\python beforehand, and PowerShell 7 must be installed
# for all users (C:\Program Files\PowerShell\7): the launcher puts that folder first on every
# runner's PATH, so the runner runs the hook with that pwsh. Prints the SHA-256 of every
# installed file, then registers the launcher as a startup task of the CI account.
# The launcher never sees the dispatcher token: job documents arrive through the ssh forced command.
# ASCII only: Windows PowerShell 5.1 reads BOM-less files in the system code page.
param(
  [Parameter(Mandatory = $true)][string]$Source,
  [string]$Account = 'rawlab-ci',
  [string]$Root = 'C:\RawLabJIT',
  [string]$Config = 'C:\RawLabCI\jit\launcher.json'
)
$ErrorActionPreference = 'Stop'
$python = Join-Path $Root 'python\python.exe'
$pwsh = 'C:\Program Files\PowerShell\7\pwsh.exe'
$files = [ordered]@{
  'scripts\ci\jit_launcher.py' = 'jit_launcher.py'
  'scripts\ci\runner_job_guard.py' = 'runner_job_guard.py'
  'scripts\ci\jit\job-started.ps1' = 'job-started.ps1'
}
foreach ($path in @($python, $Config, $pwsh)) {
  if (!(Test-Path -LiteralPath $path)) { throw "Missing $path" }
}
& icacls $Root /inheritance:r /grant:r 'Administrators:(OI)(CI)F' 'SYSTEM:(OI)(CI)F' "${Account}:(OI)(CI)RX" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "icacls failed on $Root" }
foreach ($entry in $files.GetEnumerator()) {
  $from = Join-Path $Source $entry.Key
  $to = Join-Path $Root $entry.Value
  Copy-Item -LiteralPath $from -Destination $to -Force
  $want = (Get-FileHash -Algorithm SHA256 -LiteralPath $from).Hash
  $got = (Get-FileHash -Algorithm SHA256 -LiteralPath $to).Hash
  if ($want -ne $got) { throw "$to does not match $from" }
  Write-Output ('{0}  {1}' -f $got.ToLower(), $to)
}
# Task Scheduler stores the password to start the task without a logon; RawLab never sees it.
$credential = Get-Credential -UserName $Account -Message 'Password of the CI account'
$launcher = Join-Path $Root 'jit_launcher.py'
$action = New-ScheduledTaskAction -Execute $python -Argument "-I `"$launcher`" serve --config `"$Config`""
$trigger = New-ScheduledTaskTrigger -AtStartup
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 999 `
  -RestartInterval (New-TimeSpan -Minutes 1) -StartWhenAvailable -AllowStartIfOnBatteries `
  -DontStopIfGoingOnBatteries -MultipleInstances IgnoreNew
Register-ScheduledTask -TaskName 'RawLab JIT launcher' -Action $action -Trigger $trigger -Settings $settings `
  -User $credential.UserName -Password $credential.GetNetworkCredential().Password -RunLevel Limited -Force | Out-Null
Start-ScheduledTask -TaskName 'RawLab JIT launcher'
Write-Output 'Registered and started the RawLab JIT launcher task.'
