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
# Same targets and order as runner_job_guard.py: Runner.Worker first (it runs the job's steps), then
# the chain from the launcher's process (pid file) down to this script's parent. One process per
# taskkill and no /T: every target is an ancestor of this script, so a tree kill would end this
# script (and taskkill) before the list is done.
$taskkill = Join-Path $env:SystemRoot 'System32\taskkill.exe'
$runner = 0
try {
  $runner = [int](Get-Content -LiteralPath (Join-Path (Split-Path -Parent $expectation) 'pid') -TotalCount 1)
} catch {}
$table = @{}
try {
  foreach ($item in Get-CimInstance Win32_Process) {
    $table[[int]$item.ProcessId] = @([int]$item.ParentProcessId, [string]$item.Name)
  }
} catch {}
if ($table.Count -eq 0) {
  # Get-CimInstance can fail (WMI stopped or broken). Walk up from this script with PowerShell 7's
  # Process.Parent instead, so the chain still reaches Runner.Worker and the launcher's process
  # rather than only the recorded pid.
  $id = $PID
  while ($table.Count -lt 64) {
    try { $item = Get-Process -Id $id -ErrorAction Stop } catch { break }
    $parentId = 0
    try { if ($null -ne $item.Parent) { $parentId = [int]$item.Parent.Id } } catch {}
    $table[$id] = @($parentId, [string]$item.ProcessName)
    if ($parentId -le 4 -or $table.ContainsKey($parentId)) { break }
    $id = $parentId
  }
}
$chain = New-Object 'System.Collections.Generic.List[int]'
$current = $PID
while ($table.ContainsKey($current) -and $chain.Count -lt 64) {
  $parent = $table[$current][0]
  if ($parent -le 4 -or $parent -eq $PID -or $chain.Contains($parent)) { break }
  $chain.Add($parent)
  if ($parent -eq $runner) { break }
  $current = $parent
}
$targets = New-Object 'System.Collections.Generic.List[int]'
if ($runner -gt 4 -and $chain.Contains($runner)) {
  foreach ($id in $chain) { $targets.Add($id) }
} else {
  # Without a usable pid file: up to the nearest Runner.* ancestor only, a Runner.Worker with the
  # Runner.Listener that started it (its parent) or a Runner.Listener alone, plus the recorded pid;
  # never a runner further up, which belongs to someone else.
  for ($index = 0; $index -lt $chain.Count; $index++) {
    $id = $chain[$index]
    if (-not $table.ContainsKey($id)) { continue }
    if ($table[$id][1] -match '^Runner\.Listener') { $targets.Add($id); break }
    if ($table[$id][1] -match '^Runner\.Worker') {
      $targets.Add($id)
      if ($index + 1 -lt $chain.Count) {
        $above = $chain[$index + 1]
        if ($table.ContainsKey($above) -and $table[$above][1] -match '^Runner\.Listener') { $targets.Add($above) }
      }
      break
    }
  }
  if ($runner -gt 4) { $targets.Add($runner) }
}
$ordered = New-Object 'System.Collections.Generic.List[int]'
foreach ($id in $targets) {
  if ($table.ContainsKey($id) -and $table[$id][1] -match '^Runner\.Worker' -and -not $ordered.Contains($id)) {
    $ordered.Add($id)
  }
}
for ($index = $targets.Count - 1; $index -ge 0; $index--) {
  $id = $targets[$index]
  if ($id -ne $PID -and -not $ordered.Contains($id)) { $ordered.Add($id) }
}
foreach ($id in $ordered) {
  try { & $taskkill /F /PID $id | Out-Null } catch {}
}
exit $status
