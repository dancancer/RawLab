# Registers the Windows pool's JIT launcher as a startup task of the CI account
# (docs/process/ci.md, "Local runner pools"). Run once from an elevated PowerShell on the pool host.
# The launcher never sees the dispatcher token: job files arrive through the ssh forced command.
# ASCII only: Windows PowerShell 5.1 reads BOM-less files in the system code page.
param(
  [string]$Account = 'rawlab-ci',
  [string]$Python = 'C:\RawLabCI\python\python.exe',
  [string]$Launcher = 'C:\RawLabCI\jit\bin\jit_launcher.py',
  [string]$Config = 'C:\RawLabCI\jit\launcher.json'
)
$ErrorActionPreference = 'Stop'
foreach ($path in @($Python, $Launcher, $Config)) {
  if (!(Test-Path $path)) { throw "Missing $path" }
}
# Task Scheduler stores the password to start the task without a logon; RawLab never sees it.
$credential = Get-Credential -UserName $Account -Message 'Password of the CI account'
$action = New-ScheduledTaskAction -Execute $Python -Argument "-I `"$Launcher`" serve --config `"$Config`""
$trigger = New-ScheduledTaskTrigger -AtStartup
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 999 `
  -RestartInterval (New-TimeSpan -Minutes 1) -StartWhenAvailable -AllowStartIfOnBatteries `
  -DontStopIfGoingOnBatteries -MultipleInstances IgnoreNew
Register-ScheduledTask -TaskName 'RawLab JIT launcher' -Action $action -Trigger $trigger -Settings $settings `
  -User $credential.UserName -Password $credential.GetNetworkCredential().Password -RunLevel Limited -Force | Out-Null
Start-ScheduledTask -TaskName 'RawLab JIT launcher'
Write-Output 'Registered and started the RawLab JIT launcher task.'
