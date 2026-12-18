# Job-started hook of RawLab's local JIT runners on Windows (docs/process/ci.md). Installed
# admin-owned next to runner_job_guard.py and its interpreter (install-jit-launcher.ps1); the
# launcher points ACTIONS_RUNNER_HOOK_JOB_STARTED here and RAWLAB_JIT_EXPECTATION at this runner's
# expectation. The guard runs with a cleared environment and stops the runner itself when it
# refuses the job; if it cannot run or returns without stopping the runner, this script stops it,
# because a failed hook alone does not stop later `if: always()` steps. ASCII only: Windows
# PowerShell 5.1 reads BOM-less files in the system code page.
$python = Join-Path $PSScriptRoot 'python\python.exe'
$guard = Join-Path $PSScriptRoot 'runner_job_guard.py'
$expectation = [string]$env:RAWLAB_JIT_EXPECTATION
$status = 1
try {
  $info = New-Object System.Diagnostics.ProcessStartInfo
  $info.FileName = $python
  $info.Arguments = '-I -E "' + $guard + '" "' + $expectation + '"'
  $info.UseShellExecute = $false
  $info.EnvironmentVariables.Clear()
  foreach ($name in @('SystemRoot', 'GITHUB_REPOSITORY', 'GITHUB_RUN_ID', 'GITHUB_EVENT_NAME', 'GITHUB_EVENT_PATH', 'GITHUB_WORKFLOW_REF')) {
    $value = [Environment]::GetEnvironmentVariable($name)
    if ($null -ne $value) { $info.EnvironmentVariables[$name] = $value }
  }
  $process = [System.Diagnostics.Process]::Start($info)
  $process.WaitForExit()
  $status = $process.ExitCode
} catch {
  $status = 1
}
if ($status -eq 0) { exit 0 }
Write-Output "::error::Local runner guard did not accept this job (exit $status); stopping this runner."
$taskkill = Join-Path $env:SystemRoot 'System32\taskkill.exe'
try {
  $parent = (Get-CimInstance Win32_Process -Filter "ProcessId=$PID").ParentProcessId
  & $taskkill /T /F /PID $parent | Out-Null
} catch {}
try {
  $runner = [int](Get-Content -LiteralPath (Join-Path (Split-Path -Parent $expectation) 'pid') -TotalCount 1)
  & $taskkill /T /F /PID $runner | Out-Null
} catch {}
exit $status
