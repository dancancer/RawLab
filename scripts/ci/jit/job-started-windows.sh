#!/bin/bash
# Job-started hook of RawLab's local JIT runners on Windows (docs/process/ci.md, "Local runner
# pools"). Installed admin-owned next to runner_job_guard.py and its interpreter
# (install-jit-launcher.ps1); the launcher puts C:\Program Files\Git\bin first on every runner's
# PATH and points ACTIONS_RUNNER_HOOK_JOB_STARTED here and RAWLAB_JIT_EXPECTATION at this runner's
# expectation. Unlike a .ps1 hook (where runner v2.339.1 invokes `pwsh -command` without
# `-NoProfile`, loading CI-writable PowerShell profiles), non-interactive Git bash reads no startup
# files when BASH_ENV/ENV are unset (stripped by the launcher).
# The guard runs with a cleared environment and stops the runner itself when it refuses the job;
# if it cannot run or returns without stopping the runner, this script stops it, because a failed
# hook alone does not stop later `if: always()` steps or action `pre:` scripts.
# Must stay pure ASCII with LF line endings.
set +e
expectation="${RAWLAB_JIT_EXPECTATION-}"
script_path="${0//\\//}"
script_dir="${script_path%/*}"
if [ "$script_dir" = "$script_path" ]; then
  script_dir=.
fi
python="$script_dir/python/python.exe"
guard="$script_dir/runner_job_guard.py"
system_root='C:\Windows'
taskkill='C:/Windows/System32/taskkill.exe'

guard_win="$guard"
expectation_win="$expectation"
if [ -x /usr/bin/cygpath ]; then
  converted="$(/usr/bin/cygpath -w "$guard" 2>/dev/null)"
  if [ -n "$converted" ]; then
    guard_win="$converted"
  fi
  if [ -n "$expectation" ]; then
    converted="$(/usr/bin/cygpath -w "$expectation" 2>/dev/null)"
    if [ -n "$converted" ]; then
      expectation_win="$converted"
    fi
  fi
fi

status=1
if [ -x "$python" ] && [ -f "$guard" ]; then
  status=0
  /usr/bin/env -i \
    SystemRoot="$system_root" \
    GITHUB_REPOSITORY="${GITHUB_REPOSITORY-}" \
    GITHUB_RUN_ID="${GITHUB_RUN_ID-}" \
    GITHUB_EVENT_NAME="${GITHUB_EVENT_NAME-}" \
    GITHUB_EVENT_PATH="${GITHUB_EVENT_PATH-}" \
    GITHUB_WORKFLOW_REF="${GITHUB_WORKFLOW_REF-}" \
    "$python" -I -E "$guard_win" "$expectation_win" || status=$?
fi
if [ "$status" -eq 0 ]; then
  exit 0
fi

echo "::error::Local runner guard did not accept this job (exit $status); stopping this runner."

# Same targets and order as runner_job_guard.py: Runner.Worker first (it runs the job's steps),
# then the chain from the launcher's process (pid file) down to this script's parent. One process
# per taskkill and no /T: every target is an ancestor of this script, so a tree kill would end
# this script (and taskkill) before the list is done.
export MSYS_NO_PATHCONV=1
export MSYS2_ARG_CONV_EXCL='*'

runner_pid=0
if [ -n "$expectation" ]; then
  expectation_path="${expectation//\\//}"
  pid_file="${expectation_path%/*}/pid"
  if [ "$pid_file" != "$expectation_path/pid" ] && [ -r "$pid_file" ]; then
    read -r raw_pid < "$pid_file"
    raw_pid="${raw_pid%$'\r'}"
    case "$raw_pid" in
      ''|*[!0-9]*) ;;
      *)
        if [ "$raw_pid" -gt 4 ] 2>/dev/null; then
          runner_pid="$raw_pid"
        fi
        ;;
    esac
  fi
fi

self_pid=0
if [ -r "/proc/$$/winpid" ]; then
  read -r raw_self < "/proc/$$/winpid"
  raw_self="${raw_self%$'\r'}"
  case "$raw_self" in
    ''|*[!0-9]*) ;;
    *)
      if [ "$raw_self" -gt 4 ] 2>/dev/null; then
        self_pid="$raw_self"
      fi
      ;;
  esac
fi

ps_exe='C:/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'
ps_modules='C:\Windows\System32\WindowsPowerShell\v1.0\Modules'
if [ -x 'C:/Program Files/PowerShell/7/pwsh.exe' ]; then
  ps_exe='C:/Program Files/PowerShell/7/pwsh.exe'
  ps_modules='C:\Program Files\PowerShell\7\Modules;C:\Windows\System32\WindowsPowerShell\v1.0\Modules'
fi

# Single-line, single-quoted PowerShell (no double quotes or newlines) so Win32 argv parsing passes
# it verbatim to both pwsh 7 and Windows PowerShell 5.1. Runs with -NoProfile and a locked system
# PSModulePath so CI-writable profiles and user module folders never load.
ps_script=$'$ErrorActionPreference = \'SilentlyContinue\'; '
ps_script+=$'$self = 0; $runner = 0; '
ps_script+=$'[void][int]::TryParse([string]$env:RAWLAB_SELF_PID, [ref]$self); '
ps_script+=$'[void][int]::TryParse([string]$env:RAWLAB_RUNNER_PID, [ref]$runner); '
ps_script+=$'$start = if ($self -gt 4) { $self } else { $PID }; '
ps_script+=$'$table = @{}; '
ps_script+=$'try { foreach ($item in Get-CimInstance Win32_Process) { $table[[int]$item.ProcessId] = @([int]$item.ParentProcessId, [string]$item.Name) } } catch {}; '
ps_script+=$'if ($table.Count -eq 0) { $id = $start; while ($table.Count -lt 64) { try { $item = Get-Process -Id $id -ErrorAction Stop } catch { break }; $parentId = 0; try { if ($null -ne $item.Parent) { $parentId = [int]$item.Parent.Id } } catch {}; $table[$id] = @($parentId, [string]$item.ProcessName); if ($parentId -le 4 -or $table.ContainsKey($parentId)) { break }; $id = $parentId } }; '
ps_script+=$'$chain = New-Object \'System.Collections.Generic.List[int]\'; '
ps_script+=$'$current = $start; '
ps_script+=$'while ($table.ContainsKey($current) -and $chain.Count -lt 64) { $parent = $table[$current][0]; if ($parent -le 4 -or $parent -eq $start -or $parent -eq $PID -or $chain.Contains($parent)) { break }; $chain.Add($parent); if ($runner -gt 4 -and $parent -eq $runner) { break }; $current = $parent }; '
ps_script+=$'$targets = New-Object \'System.Collections.Generic.List[int]\'; '
ps_script+=$'if ($runner -gt 4 -and $chain.Contains($runner)) { foreach ($id in $chain) { $targets.Add($id) } } else { for ($index = 0; $index -lt $chain.Count; $index++) { $id = $chain[$index]; if (-not $table.ContainsKey($id)) { continue }; if ($table[$id][1] -match \'^Runner\\.Listener(\\.exe)?$\') { $targets.Add($id); break }; if ($table[$id][1] -match \'^Runner\\.Worker(\\.exe)?$\') { $targets.Add($id); if ($index + 1 -lt $chain.Count) { $above = $chain[$index + 1]; if ($table.ContainsKey($above) -and $table[$above][1] -match \'^Runner\\.Listener(\\.exe)?$\') { $targets.Add($above) } }; break } }; if ($runner -gt 4) { $targets.Add($runner) } }; '
ps_script+=$'$ordered = New-Object \'System.Collections.Generic.List[int]\'; '
ps_script+=$'foreach ($id in $targets) { if ($table.ContainsKey($id) -and $table[$id][1] -match \'^Runner\\.Worker(\\.exe)?$\' -and $id -ne $self -and $id -ne $PID -and -not $ordered.Contains($id)) { $ordered.Add($id) } }; '
ps_script+=$'for ($index = $targets.Count - 1; $index -ge 0; $index--) { $id = $targets[$index]; if ($id -gt 4 -and $id -ne $self -and $id -ne $PID -and -not $ordered.Contains($id)) { $ordered.Add($id) } }; '
ps_script+=$'$procs = @(); foreach ($id in $ordered) { try { $procs += [System.Diagnostics.Process]::GetProcessById($id) } catch {} }; '
ps_script+=$'foreach ($p in $procs) { try { $p.Kill() } catch {} }; '
ps_script+=$'foreach ($id in $ordered) { Write-Output $id }'

targets=""
if [ -x "$ps_exe" ]; then
  sys_posix='/c/Windows'
  if [ -x /usr/bin/cygpath ]; then
    converted="$(/usr/bin/cygpath -u "$system_root" 2>/dev/null)"
    if [ -n "$converted" ]; then
      sys_posix="$converted"
    fi
  fi
  targets="$(
    /usr/bin/env -i \
      SystemRoot="$system_root" \
      WINDIR="$system_root" \
      PATH="$sys_posix/System32:$sys_posix" \
      PSModulePath="$ps_modules" \
      MSYS_NO_PATHCONV=1 \
      MSYS2_ARG_CONV_EXCL='*' \
      RAWLAB_SELF_PID="$self_pid" \
      RAWLAB_RUNNER_PID="$runner_pid" \
      "$ps_exe" -NoLogo -NoProfile -NonInteractive -Command "$ps_script" 2>/dev/null
  )"
fi

kill_args=()
killed_runner=0
for raw_id in $targets; do
  id="${raw_id%$'\r'}"
  case "$id" in
    ''|*[!0-9]*) continue ;;
  esac
  if [ "$id" -le 4 ] 2>/dev/null || [ "$id" = "$self_pid" ]; then
    continue
  fi
  kill_args+=(/PID "$id")
  if [ "$id" = "$runner_pid" ]; then
    killed_runner=1
  fi
done
if [ "${#kill_args[@]}" -gt 0 ]; then
  "$taskkill" /F "${kill_args[@]}" >/dev/null 2>&1
fi

if [ "$killed_runner" -eq 0 ] && [ "$runner_pid" -gt 4 ] 2>/dev/null; then
  "$taskkill" /F /PID "$runner_pid" >/dev/null 2>&1
fi

exit "$status"
