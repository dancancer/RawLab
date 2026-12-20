#!/bin/bash
#   git archive --format=tar -o ~/rawlab-jit-mini.tar <commit> scripts/ci/jit_launcher.py \
#     scripts/ci/runner_job_guard.py scripts/ci/jit/job-started.sh \
#     scripts/ci/jit/com.rawlab.jit-launcher.plist scripts/ci/jit/install-mini-owner.sh
#
#   tar -xOf ~/rawlab-jit-mini.tar scripts/ci/jit/install-mini-owner.sh | \
#     sudo bash -s -- --commit <40-hex commit> --archive ~/rawlab-jit-mini.tar
set -euo pipefail
umask 022

ACCOUNT=rawlab-ci
LIBEXEC=/usr/local/libexec/rawlab-jit
SHELL_DIR=$LIBEXEC/shell
SHIMS="bash /bin/bash
tar /usr/bin/tar"
AGENT=/Library/LaunchAgents/com.rawlab.jit-launcher.plist
LABEL=com.rawlab.jit-launcher
LAUNCHCTL=/bin/launchctl
CONFIG=/Volumes/RawLabCI/jit/launcher.json
PYTHON=/Library/Developer/CommandLineTools/usr/bin/python3
FILES="scripts/ci/jit_launcher.py $LIBEXEC/jit_launcher.py 644
scripts/ci/runner_job_guard.py $LIBEXEC/runner_job_guard.py 644
scripts/ci/jit/job-started.sh $LIBEXEC/job-started.sh 755
scripts/ci/jit/com.rawlab.jit-launcher.plist $AGENT 644"

say() { printf '%s\n' "$*"; }
die() { printf 'install-mini-owner: %s\n' "$*" >&2; exit 1; }

# (Re)load the agent into gui/<uid>. launchd removes a booted-out service asynchronously, and a
# bootstrap issued while the old one is still there fails ("Bootstrap failed: 5: Input/output
# error"); on the mini that left the agent unloaded. So wait until the old service is gone, retry
# the bootstrap, and only report success once launchd shows it running.
load_agent() {
  local domain="gui/$1" bootout_ok=0 gone=0 _wait _try _poll out pid prev_pid=''
  if "$LAUNCHCTL" bootout "$domain/$LABEL" 2>/dev/null; then
    bootout_ok=1
    say "stopped the running agent"
  fi
  for _wait in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
    if ! "$LAUNCHCTL" print "$domain/$LABEL" >/dev/null 2>&1; then
      gone=1
      break
    fi
    sleep 1
  done
  for _try in 1 2 3 4 5; do
    if "$LAUNCHCTL" bootstrap "$domain" "$AGENT"; then
      prev_pid=''
      for _poll in 1 2 3 4 5 6 7 8 9 10; do
        out="$("$LAUNCHCTL" print "$domain/$LABEL" 2>/dev/null || true)"
        pid="$(printf '%s\n' "$out" | /usr/bin/awk '
          BEGIN { depth = 0; saw_open = 0; closed = 0 }
          {
            if (!closed && (depth == 1 || (!saw_open && depth == 0 && /^\t[^\t]/))) {
              if (!seen_state && $1 == "state" && $2 == "=") {
                seen_state = 1
                running = ($3 == "running" && NF == 3)
              }
              if (pid == "" && $1 == "pid" && $2 == "=" && NF == 3 && $3 ~ /^[0-9]+$/) {
                pid = $3
              }
            }
            line = $0
            opens = gsub(/\{/, "{", line)
            closes = gsub(/\}/, "}", line)
            if (opens > 0) saw_open = 1
            depth += opens - closes
            if (saw_open && depth <= 0) { closed = 1; depth = 0 }
          }
          END { if (running && pid != "") print pid }
        ')"
        if [ -n "$pid" ]; then
          if [ "$pid" = "$prev_pid" ]; then
            say "loaded $LABEL into $ACCOUNT's login session ($domain): state = running (pid $pid)"
            return 0
          fi
          prev_pid="$pid"
        else
          prev_pid=''
        fi
        sleep 1
      done
      "$LAUNCHCTL" print "$domain/$LABEL" 2>/dev/null | /usr/bin/grep -E '^[[:space:]]*(state|pid|last exit code) =' >&2 || true
      printf 'install-mini-owner: %s is loaded but not running with a stable pid; see /Volumes/RawLabCI/jit/logs/launcher.log\n' "$LABEL" >&2
      return 1
    fi
    sleep 2
  done
  if [ "$bootout_ok" = 1 ] && [ "$gone" = 1 ]; then
    printf 'install-mini-owner: could not load %s into %s. As %s, run:\n  launchctl bootstrap gui/$(id -u) %s\n' \
      "$LABEL" "$domain" "$ACCOUNT" "$AGENT" >&2
  else
    printf 'install-mini-owner: could not load %s into %s (old service state may still be loaded or ambiguous). As %s, run:\n  launchctl bootout gui/$(id -u)/%s 2>/dev/null || true\n  launchctl bootstrap gui/$(id -u) %s\n' \
      "$LABEL" "$domain" "$ACCOUNT" "$LABEL" "$AGENT" >&2
  fi
  return 1
}

commit='' archive='' dry_run=0
while [ $# -gt 0 ]; do
  case "$1" in
    --commit) commit="${2-}"; shift 2 ;;
    --archive) archive="${2-}"; shift 2 ;;
    --dry-run) dry_run=1; shift ;;
    *) die "usage: sudo bash install-mini-owner.sh --commit <40-hex commit> --archive <tar> [--dry-run]" ;;
  esac
done
[[ "$commit" =~ ^[0-9a-f]{40}$ ]] || die "--commit must be the full 40-character commit id"
[ -x "$PYTHON" ] || die "$PYTHON is missing: install the Command Line Tools (xcode-select --install)"
[ ! -L "$archive" ] || die "--archive $archive is a symbolic link; pass the archive itself"
[ -f "$archive" ] || die "--archive $archive is not a file"
if [ "$dry_run" = 0 ] && [ "$(id -u)" != 0 ]; then die "run it with sudo"; fi
archive_real="$("$PYTHON" -I -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$archive")"
[ -f "$archive_real" ] && [ ! -L "$archive_real" ] || die "$archive_real is not a regular file"
if [ "$dry_run" = 0 ] && id "$ACCOUNT" >/dev/null 2>&1; then
  path="$archive_real"
  while :; do
    if /usr/bin/sudo -u "$ACCOUNT" /bin/test -w "$path"; then
      die "$ACCOUNT can write $path: build the archive in a folder only you can write, such as your home folder"
    fi
    [ "$path" = / ] && break
    path="$(dirname "$path")"
  done
fi

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
copy="$stage/archive.tar"
say "== archive $archive_real (copied to $copy)"
/bin/cp "$archive_real" "$copy"
printf '%s\n' "$FILES" | "$PYTHON" -I -c '
import hashlib, os, sys, tarfile
archive, commit, stage = sys.argv[1:4]
with tarfile.open(archive) as tar:
    made_from = tar.pax_headers.get("comment", "") or "an unknown commit"
    if made_from != commit:
        sys.exit(f"the archive was made from {made_from}, not {commit}")
    for index, line in enumerate(sys.stdin.read().splitlines()):
        member = line.split()[0]
        try:
            info = tar.getmember(member)
        except KeyError:
            sys.exit(f"the archive has no {member}")
        if not info.isfile():
            sys.exit(f"{member} is not a regular file in the archive")
        data = tar.extractfile(info).read()
        with open(os.path.join(stage, str(index)), "wb") as stream:
            stream.write(data)
        print(f"{hashlib.sha256(data).hexdigest()}  {member} (commit {commit[:12]})")
' "$copy" "$commit" "$stage" || die "the archive does not hold commit $commit"

sha256() { "$PYTHON" -I -c 'import hashlib, sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' "$1"; }

say "== install"
if [ "$dry_run" = 1 ]; then
  say "would create $LIBEXEC (root:wheel 755)"
else
  /usr/bin/install -d -o root -g wheel -m 755 /usr/local/libexec "$LIBEXEC"
fi
index=0
while read -r member target mode; do
  source="$stage/$index"
  index=$((index + 1))
  if [ -f "$target" ] && [ "$(sha256 "$source")" = "$(sha256 "$target")" ]; then
    state=unchanged
  else
    state=changed
  fi
  if [ "$dry_run" = 1 ]; then
    say "would install $member -> $target (root:wheel $mode, $state)"
    continue
  fi
  # -S: never a moment without the file (older macOS install unlinks the target first; newer ones
  # always copy to a temporary file and rename it, and -S adds a flush). A runner's hook may start
  # while this runs.
  /usr/bin/install -S -o root -g wheel -m "$mode" "$source" "$target"
  say "$state $target"
done <<< "$FILES"
[ "$dry_run" = 1 ] || /usr/bin/install -d -o root -g wheel -m 755 "$SHELL_DIR"
while read -r tool target; do
  link=$SHELL_DIR/$tool
  if [ "$(/usr/bin/readlink "$link" 2>/dev/null || true)" = "$target" ]; then state=unchanged; else state=changed; fi
  if [ "$dry_run" = 1 ]; then
    say "would link $link -> $target (root:wheel, $state)"
    continue
  fi
  if [ "$state" = changed ]; then
    "$PYTHON" -I -c 'import os, sys
link, target = sys.argv[1], sys.argv[2]
new = link + ".new"
if os.path.lexists(new):
    os.unlink(new)
os.symlink(target, new)
os.replace(new, link)' "$link" "$target" < /dev/null || die "cannot link $link"
  fi
  /usr/sbin/chown -h root:wheel "$link"
  say "$state $link -> $target"
done <<< "$SHIMS"
if [ "$dry_run" = 1 ]; then
  say "dry run: nothing changed"
  exit 0
fi
printf '%s\n' "$commit" > "$stage/commit"
/usr/bin/install -S -o root -g wheel -m 644 "$stage/commit" "$LIBEXEC/installed-commit"

say "== verify"
index=0
while read -r member target mode; do
  want="$(sha256 "$stage/$index")"
  index=$((index + 1))
  got="$(sha256 "$target")"
  [ "$want" = "$got" ] || die "$target does not match $member of $commit"
  owner="$(/usr/bin/stat -f '%Su:%Sg %Lp' "$target")"
  [ "$owner" = "root:wheel $mode" ] || die "$target is $owner, expected root:wheel $mode"
  say "$got  $target ($owner)"
done <<< "$FILES"
owner="$(/usr/bin/stat -f '%Su:%Sg' "$SHELL_DIR")"
[ "$owner" = root:wheel ] || die "$SHELL_DIR is $owner, expected root:wheel"
while read -r tool target; do
  link=$SHELL_DIR/$tool
  [ "$(/usr/bin/readlink "$link")" = "$target" ] || die "$link does not point at $target"
  owner="$(/usr/bin/stat -f '%Su:%Sg' "$link")"
  [ "$owner" = root:wheel ] || die "$link is $owner, expected root:wheel"
  say "$link -> $target (root:wheel)"
done <<< "$SHIMS"
id "$ACCOUNT" >/dev/null 2>&1 || die "there is no account $ACCOUNT"
for path in /usr/local /usr/local/libexec "$LIBEXEC" "$LIBEXEC/jit_launcher.py" "$LIBEXEC/runner_job_guard.py" \
            "$LIBEXEC/job-started.sh" "$SHELL_DIR" "$SHELL_DIR/bash" "$SHELL_DIR/tar" /Library/LaunchAgents "$AGENT"; do
  if /usr/bin/sudo -u "$ACCOUNT" /bin/test -w "$path"; then
    die "$ACCOUNT can write $path; it must not be able to change the launcher or its hook"
  fi
done
for path in "$LIBEXEC/jit_launcher.py" "$LIBEXEC/runner_job_guard.py" "$LIBEXEC/job-started.sh"; do
  /usr/bin/sudo -u "$ACCOUNT" /bin/test -r "$path" || die "$ACCOUNT cannot read $path"
done
say "$ACCOUNT can read but not change the installed files"

say "== launch agent"
uid="$(id -u "$ACCOUNT")"
home="$("$PYTHON" -I -c 'import pwd, sys; print(pwd.getpwnam(sys.argv[1]).pw_dir)' "$ACCOUNT")"
if [ -e "$home/Library/LaunchAgents/$LABEL.plist" ]; then
  die "remove $home/Library/LaunchAgents/$LABEL.plist first: that copy is $ACCOUNT's own and starts the launcher from a path $ACCOUNT can change"
fi
[ -f "$CONFIG" ] || say "warning: $CONFIG is missing; the launcher will exit until it exists"
if "$LAUNCHCTL" print "gui/$uid" >/dev/null 2>&1; then
  load_agent "$uid" || exit 1
else
  say "$ACCOUNT has no login session now: log in as $ACCOUNT (or restart with automatic login) and the agent starts by itself"
fi
say "done: commit $commit installed"
