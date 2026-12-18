#!/bin/bash
# Installs or updates RawLab's JIT dispatcher in its container (docs/process/ci.md, "Local runner
# pools"). Phase 1 host: the Proxmox container rawlab-jit (unprivileged Debian 12, never runs CI,
# no sshd). Run as root inside the container, for example from the Proxmox host:
#
#   pct push 104 rawlab-jit-dispatcher.tar /root/rawlab-jit-dispatcher.tar
#   pct exec 104 -- bash -c 'tar -xOf /root/rawlab-jit-dispatcher.tar \
#       scripts/ci/jit/install-lxc-dispatcher.sh | bash -s -- --commit <commit> \
#       --archive /root/rawlab-jit-dispatcher.tar'
#
# Build the archive from the commit to install (any checkout of this repository):
#
#   git archive --format=tar -o rawlab-jit-dispatcher.tar <commit> scripts/ci/jit_dispatch.py \
#     scripts/ci/jit_launcher.py scripts/ci/jit/rawlab-jit-dispatcher.service \
#     scripts/ci/jit/dispatcher.example.json scripts/ci/jit/install-lxc-dispatcher.sh
#
# It checks that the archive was made from that commit (git archive records the commit id),
# installs jit_dispatch.py root-owned in /usr/local/libexec/rawlab-jit (with jit_launcher.py, whose
# runner config check `jit_dispatch.py --probe-jit-config` runs; the service never loads it) and the
# unit in /etc/systemd/system, verifies them against the archive by SHA-256, writes the example config as
# ~rawlab-jit/.config/rawlab/jit-dispatcher.json only when there is none, validates the setup as
# the service account without network (jit_dispatch.py --check: config, token file mode and owner,
# ssh files; the token is never printed), then enables and restarts the service. Every action is
# printed; running it again is harmless. --no-start stops before the service is (re)started;
# --dry-run checks the archive and prints the plan without changing anything (no root needed).
set -euo pipefail
umask 022

ACCOUNT=rawlab-jit
LIBEXEC=/usr/local/libexec/rawlab-jit
UNIT=/etc/systemd/system/rawlab-jit-dispatcher.service
SERVICE=rawlab-jit-dispatcher
PYTHON=/usr/bin/python3
# archive member -> installed path and mode (root-owned)
FILES="scripts/ci/jit_dispatch.py $LIBEXEC/jit_dispatch.py 644
scripts/ci/jit_launcher.py $LIBEXEC/jit_launcher.py 644
scripts/ci/jit/rawlab-jit-dispatcher.service $UNIT 644
scripts/ci/jit/dispatcher.example.json - -"

say() { printf '%s\n' "$*"; }
die() { printf 'install-lxc-dispatcher: %s\n' "$*" >&2; exit 1; }

commit='' archive='' dry_run=0 start=1
while [ $# -gt 0 ]; do
  case "$1" in
    --commit) commit="${2-}"; shift 2 ;;
    --archive) archive="${2-}"; shift 2 ;;
    --dry-run) dry_run=1; shift ;;
    --no-start) start=0; shift ;;
    *) die "usage: install-lxc-dispatcher.sh --commit <40-hex commit> --archive <tar> [--no-start] [--dry-run]" ;;
  esac
done
[[ "$commit" =~ ^[0-9a-f]{40}$ ]] || die "--commit must be the full 40-character commit id"
[ -f "$archive" ] || die "--archive $archive is not a file"
[ -x "$PYTHON" ] || die "$PYTHON is missing (apt-get install python3)"
if [ "$dry_run" = 0 ]; then
  [ "$(id -u)" = 0 ] || die "run it as root"
  [ -x /usr/bin/ssh ] || die "/usr/bin/ssh is missing (apt-get install openssh-client)"
  getent passwd "$ACCOUNT" >/dev/null || die "there is no account $ACCOUNT (adduser --system --group --home /var/lib/$ACCOUNT $ACCOUNT)"
fi

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
say "== archive $archive"
# Unpack only the listed members, by name, after checking the commit the archive was made from.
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
' "$archive" "$commit" "$stage" || die "the archive does not hold commit $commit"

sha256() { "$PYTHON" -I -c 'import hashlib, sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' "$1"; }

home="/var/lib/$ACCOUNT"
if [ "$dry_run" = 0 ]; then
  home="$(getent passwd "$ACCOUNT" | cut -d: -f6)"
fi
config="$home/.config/rawlab/jit-dispatcher.json"

say "== install"
[ "$dry_run" = 1 ] && say "would create $LIBEXEC (root:root 755)"
[ "$dry_run" = 1 ] || install -d -o root -g root -m 755 "$LIBEXEC"
index=0
while read -r member target mode; do
  source="$stage/$index"
  index=$((index + 1))
  if [ "$target" = - ]; then
    example="$source"
    continue
  fi
  state=changed
  if [ -f "$target" ] && [ "$(sha256 "$source")" = "$(sha256 "$target")" ]; then
    state=unchanged
  fi
  if [ "$dry_run" = 1 ]; then
    say "would install $member -> $target (root:root $mode, $state)"
  else
    # GNU install unlinks the target before copying; a rename leaves no moment without the file.
    install -o root -g root -m "$mode" "$source" "$target.new"
    mv -fT "$target.new" "$target"
    say "$state $target"
  fi
done <<< "$FILES"
if [ -e "$config" ]; then
  say "kept $config"
elif [ "$dry_run" = 1 ]; then
  say "would write $config from dispatcher.example.json ($ACCOUNT, 600)"
else
  install -d -o "$ACCOUNT" -g "$ACCOUNT" -m 700 "$home/.config" "$home/.config/rawlab"
  install -o "$ACCOUNT" -g "$ACCOUNT" -m 600 "$example" "$config"
  say "wrote $config from dispatcher.example.json: review the pool hosts in it"
fi
[ "$dry_run" = 1 ] && { say "dry run: nothing changed"; exit 0; }
printf '%s\n' "$commit" > "$stage/commit"
install -o root -g root -m 644 "$stage/commit" "$LIBEXEC/installed-commit"

say "== verify"
index=0
while read -r member target mode; do
  want="$(sha256 "$stage/$index")"
  index=$((index + 1))
  [ "$target" = - ] && continue
  got="$(sha256 "$target")"
  [ "$want" = "$got" ] || die "$target does not match $member of $commit"
  owner="$(stat -c '%U:%G %a' "$target")"
  [ "$owner" = "root:root $mode" ] || die "$target is $owner, expected root:root $mode"
  say "$got  $target ($owner)"
done <<< "$FILES"
[ "$(stat -c '%U %a' "$home")" = "$ACCOUNT 700" ] || die "$home must be $ACCOUNT's, mode 700"
if runuser -u "$ACCOUNT" -- test -w "$LIBEXEC/jit_dispatch.py"; then
  die "$ACCOUNT can write $LIBEXEC/jit_dispatch.py"
fi
runuser -u "$ACCOUNT" -- "$PYTHON" -I "$LIBEXEC/jit_dispatch.py" --check \
  || die "the dispatcher's own check failed (config, token file or ssh files above)"

if [ "$start" = 0 ]; then
  say "installed; not started (--no-start)"
  exit 0
fi
say "== service"
systemctl daemon-reload
systemctl enable "$SERVICE" >/dev/null 2>&1
systemctl restart "$SERVICE"
sleep 5
if ! systemctl is-active --quiet "$SERVICE"; then
  systemctl status --no-pager "$SERVICE" || true
  journalctl -u "$SERVICE" -n 30 --no-pager || true
  if systemctl status --no-pager "$SERVICE" 2>/dev/null | grep -q NAMESPACE; then
    say "the unit's sandboxing needs namespaces: on the Proxmox host run 'pct set 104 --features nesting=1' and restart the container"
  fi
  die "$SERVICE is not running"
fi
say "$SERVICE is running; recent log:"
journalctl -u "$SERVICE" -n 10 --no-pager || true
say "done: commit $commit installed"
