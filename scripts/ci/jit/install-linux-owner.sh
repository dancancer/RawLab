#!/bin/bash
#   git archive --format=tar -o ~/rawlab-jit-linux.tar <commit> scripts/ci/jit_launcher.py \
#     scripts/ci/runner_job_guard.py scripts/ci/jit/job-started.sh \
#     scripts/ci/jit/rawlab-jit-launcher.service scripts/ci/jit/install-linux-owner.sh \
#     scripts/ci/prepare-rust.sh
#
#   tar -xOf ~/rawlab-jit-linux.tar scripts/ci/jit/install-linux-owner.sh | \
#     sudo bash -s -- --provision --commit <40-hex commit> --archive ~/rawlab-jit-linux.tar
set -euo pipefail
umask 022

ACCOUNT=rawlab-ci
LIBEXEC=/usr/local/libexec/rawlab-jit
SHELL_DIR=$LIBEXEC/shell
SHIMS="bash /bin/bash
tar /usr/bin/tar"
UNIT=/etc/systemd/system/rawlab-jit-launcher.service
SERVICE=rawlab-jit-launcher
CONFIG=/srv/rawlab-ci/jit/launcher.json
PYTHON=/usr/bin/python3
RUNUSER=/usr/sbin/runuser
RUST_ROOT=/opt/rust
UV_VERSION=0.9.5
FILES="scripts/ci/jit_launcher.py $LIBEXEC/jit_launcher.py 644
scripts/ci/runner_job_guard.py $LIBEXEC/runner_job_guard.py 644
scripts/ci/jit/job-started.sh $LIBEXEC/job-started.sh 755
scripts/ci/jit/rawlab-jit-launcher.service $UNIT 644
scripts/ci/prepare-rust.sh - -"

say() { printf '%s\n' "$*"; }
die() { printf 'install-linux-owner: %s\n' "$*" >&2; exit 1; }
check_account_unprivileged() {
  if id -nG "$ACCOUNT" | tr ' ' '\n' | grep -qxE 'sudo|docker|wheel|admin'; then
    die "$ACCOUNT belongs to a privileged group; remove it from sudo/docker/wheel/admin"
  fi
}
account_can_write() {
  local rc=0
  "$RUNUSER" -u "$ACCOUNT" -- test -w "$1" || rc=$?
  case "$rc" in
    0) return 0 ;;
    1) return 1 ;;
    *) die "$RUNUSER check failed for $1 (exit $rc)" ;;
  esac
}

commit='' archive='' dry_run=0 provision=0 start=1
while [ $# -gt 0 ]; do
  case "$1" in
    --commit) [ $# -ge 2 ] || die "--commit requires a value"; commit="$2"; shift 2 ;;
    --archive) [ $# -ge 2 ] || die "--archive requires a value"; archive="$2"; shift 2 ;;
    --provision) provision=1; shift ;;
    --dry-run) dry_run=1; shift ;;
    --no-start) start=0; shift ;;
    *) die "usage: sudo bash install-linux-owner.sh --commit <40-hex commit> --archive <tar> [--provision] [--no-start] [--dry-run]" ;;
  esac
done
[[ "$commit" =~ ^[0-9a-f]{40}$ ]] || die "--commit must be the full 40-character commit id"
[ -x "$PYTHON" ] || die "$PYTHON is missing (apt-get install python3)"
[ -x "$RUNUSER" ] || die "$RUNUSER is missing"
[ ! -L "$archive" ] || die "--archive $archive is a symbolic link; pass the archive itself"
[ -f "$archive" ] || die "--archive $archive is not a file"
if [ "$dry_run" = 0 ] && [ "$(id -u)" != 0 ]; then die "run it with sudo or as root"; fi

archive_real="$("$PYTHON" -I -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$archive")"
[ -f "$archive_real" ] && [ ! -L "$archive_real" ] || die "$archive_real is not a regular file"
if [ "$dry_run" = 0 ] && id "$ACCOUNT" >/dev/null 2>&1; then
  check_account_unprivileged
  path="$archive_real"
  while :; do
    if account_can_write "$path"; then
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
cp "$archive_real" "$copy"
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

prepare_rust_file="$stage/4"
rust_toolchain="$(sed -n 's/^rustup toolchain install \([0-9][0-9.]*\) .*/\1/p' "$prepare_rust_file")"
[ -n "$rust_toolchain" ] || die "could not read pinned Rust toolchain from scripts/ci/prepare-rust.sh"
rust_target="$(uname -m)-unknown-linux-gnu"

if [ "$provision" = 1 ]; then
  say "== provision"
  if [ "$dry_run" = 1 ]; then
    say "would apt-get install headless core + Qt6/Xvfb runtime dependencies"
    say "would install root-owned Rust $rust_toolchain ($rust_target + rust-docs) under $RUST_ROOT"
    say "would install uv $UV_VERSION to /usr/local/bin/uv"
    say "would ensure unprivileged account $ACCOUNT and /srv/rawlab-ci/{jit,work,cache,tmp} (0700)"
  else
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends \
      build-essential ca-certificates clang cmake curl git glslang-tools \
      libclang-dev libegl-dev libgbm-dev libgl1-mesa-dri libgles2-mesa-dev \
      libglib2.0-dev libjpeg-turbo8-dev liblcms2-dev liblensfun-dev \
      libsqlite3-dev nasm ninja-build pkg-config python3 python3-pip \
      python3-venv unzip xz-utils zlib1g-dev \
      xauth xvfb fonts-dejavu-core libdbus-1-3 libfontconfig1 libfreetype6 \
      libice6 libsm6 libxcb-cursor0 libxcb-icccm4 libxcb-image0 \
      libxcb-keysyms1 libxcb-render-util0 libxcb-render0 libxcb-shape0 \
      libxcb-xkb1 libxkbcommon-x11-0 libxkbcommon0 >/dev/null

    install -d -o root -g root -m 755 "$RUST_ROOT"
    if [ ! -x "$RUST_ROOT/cargo/bin/rustup" ]; then
      rustup_url="https://static.rust-lang.org/rustup/dist/$rust_target/rustup-init"
      curl --fail --location --silent --show-error --retry 3 "$rustup_url" --output "$stage/rustup-init"
      curl --fail --location --silent --show-error --retry 3 "$rustup_url.sha256" --output "$stage/rustup-init.sha256"
      expected_rustup="$(awk '{print $1}' "$stage/rustup-init.sha256")"
      actual_rustup="$(sha256 "$stage/rustup-init")"
      [ "$expected_rustup" = "$actual_rustup" ] || die "rustup-init SHA-256 mismatch"
      chmod 755 "$stage/rustup-init"
      RUSTUP_HOME="$RUST_ROOT/rustup" CARGO_HOME="$RUST_ROOT/cargo" \
        "$stage/rustup-init" -y --no-modify-path --profile minimal --default-toolchain none
    fi
    RUSTUP_HOME="$RUST_ROOT/rustup" CARGO_HOME="$RUST_ROOT/cargo" \
      "$RUST_ROOT/cargo/bin/rustup" toolchain install "$rust_toolchain" --profile minimal --component rust-docs
    RUSTUP_HOME="$RUST_ROOT/rustup" CARGO_HOME="$RUST_ROOT/cargo" \
      "$RUST_ROOT/cargo/bin/rustup" target add --toolchain "$rust_toolchain" "$rust_target"
    chown -R root:root "$RUST_ROOT"
    chmod -R a+rX,go-w "$RUST_ROOT"
    say "provisioned Rust $rust_toolchain ($rust_target + rust-docs) under $RUST_ROOT"

    if [ ! -x /usr/local/bin/uv ]; then
      curl --fail --location --silent --show-error --retry 3 "https://astral.sh/uv/$UV_VERSION/install.sh" \
        | env UV_INSTALL_DIR=/usr/local/bin UV_NO_MODIFY_PATH=1 sh
    fi
    chown root:root /usr/local/bin/uv
    chmod 755 /usr/local/bin/uv
    say "provisioned /usr/local/bin/uv"

    id "$ACCOUNT" >/dev/null 2>&1 || useradd --create-home --shell /bin/bash "$ACCOUNT"
    check_account_unprivileged
    install -d -o "$ACCOUNT" -g "$ACCOUNT" -m 700 \
      /srv/rawlab-ci /srv/rawlab-ci/jit /srv/rawlab-ci/work /srv/rawlab-ci/cache /srv/rawlab-ci/tmp
    say "provisioned $ACCOUNT and /srv/rawlab-ci/{jit,work,cache,tmp}"
  fi
fi

say "== install"
if [ "$dry_run" = 1 ]; then
  say "would create $LIBEXEC (root:root 755)"
else
  [ ! -L "$LIBEXEC" ] || die "$LIBEXEC is a symbolic link; remove it before installing"
  [ ! -L "$SHELL_DIR" ] || die "$SHELL_DIR is a symbolic link; remove it before installing"
  install -d -o root -g root -m 755 /usr/local/libexec "$LIBEXEC"
fi
index=0
while read -r member target mode; do
  source="$stage/$index"
  index=$((index + 1))
  [ "$target" = - ] && continue
  if [ -f "$target" ] && [ "$(sha256 "$source")" = "$(sha256 "$target")" ]; then
    state=unchanged
  else
    state=changed
  fi
  if [ "$dry_run" = 1 ]; then
    say "would install $member -> $target (root:root $mode, $state)"
    continue
  fi
  # GNU install unlinks the target before copying; a rename leaves no moment without the file.
  install -o root -g root -m "$mode" "$source" "$target.new"
  mv -fT "$target.new" "$target"
  say "$state $target"
done <<< "$FILES"
if [ "$dry_run" = 0 ]; then
  [ ! -L "$SHELL_DIR" ] || die "$SHELL_DIR is a symbolic link; remove it before installing"
  install -d -o root -g root -m 755 "$SHELL_DIR"
fi
while read -r tool target; do
  link=$SHELL_DIR/$tool
  if [ "$(readlink "$link" 2>/dev/null || true)" = "$target" ]; then state=unchanged; else state=changed; fi
  if [ "$dry_run" = 1 ]; then
    say "would link $link -> $target (root:root, $state)"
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
  chown -h root:root "$link"
  say "$state $link -> $target"
done <<< "$SHIMS"
if [ "$dry_run" = 1 ]; then
  say "dry run: nothing changed"
  exit 0
fi
printf '%s\n' "$commit" > "$stage/commit"
install -o root -g root -m 644 "$stage/commit" "$LIBEXEC/installed-commit.new"
mv -fT "$LIBEXEC/installed-commit.new" "$LIBEXEC/installed-commit"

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
owner="$(stat -c '%U:%G' "$SHELL_DIR")"
[ "$owner" = root:root ] || die "$SHELL_DIR is $owner, expected root:root"
while read -r tool target; do
  link=$SHELL_DIR/$tool
  [ "$(readlink "$link")" = "$target" ] || die "$link does not point at $target"
  owner="$(stat -c '%U:%G' "$link")"
  [ "$owner" = root:root ] || die "$link is $owner, expected root:root"
  say "$link -> $target (root:root)"
done <<< "$SHIMS"
[ ! -L "$LIBEXEC" ] || die "$LIBEXEC is a symbolic link"
[ ! -L "$SHELL_DIR" ] || die "$SHELL_DIR is a symbolic link"
id "$ACCOUNT" >/dev/null 2>&1 || die "there is no account $ACCOUNT (pass --provision to create it)"
check_account_unprivileged
for path in /usr /usr/local /usr/local/libexec "$LIBEXEC" "$LIBEXEC/jit_launcher.py" \
            "$LIBEXEC/runner_job_guard.py" "$LIBEXEC/job-started.sh" \
            "$SHELL_DIR" "$SHELL_DIR/bash" "$SHELL_DIR/tar" \
            /etc /etc/systemd /etc/systemd/system "$UNIT"; do
  if account_can_write "$path"; then
    die "$ACCOUNT can write $path; it must not be able to change the launcher or its hook"
  fi
done
for path in "$LIBEXEC/jit_launcher.py" "$LIBEXEC/runner_job_guard.py" "$LIBEXEC/job-started.sh"; do
  "$RUNUSER" -u "$ACCOUNT" -- test -r "$path" || die "$ACCOUNT cannot read $path"
done
for path in /opt "$RUST_ROOT" "$RUST_ROOT/rustup" "$RUST_ROOT/cargo" "$RUST_ROOT/cargo/bin" \
            /usr/local/bin /usr/local/bin/uv; do
  if [ -e "$path" ] && account_can_write "$path"; then
    die "$ACCOUNT can write $path"
  fi
done
say "$ACCOUNT can read but not change the installed files"

if [ "$start" = 0 ]; then
  say "installed; not started (--no-start)"
  exit 0
fi

say "== service"
if [ ! -f "$CONFIG" ]; then
  say "warning: $CONFIG is missing; the launcher will exit until it exists"
  systemctl daemon-reload
  systemctl enable "$SERVICE" >/dev/null 2>&1
  say "installed and enabled; write $CONFIG then run 'systemctl start $SERVICE'"
  exit 0
fi
systemctl daemon-reload
systemctl enable "$SERVICE" >/dev/null 2>&1
systemctl restart "$SERVICE"
sleep 3
if ! systemctl is-active --quiet "$SERVICE"; then
  systemctl status --no-pager "$SERVICE" || true
  journalctl -u "$SERVICE" -n 30 --no-pager || true
  die "$SERVICE is not running"
fi
say "$SERVICE is running; recent log:"
journalctl -u "$SERVICE" -n 10 --no-pager || true
say "done: commit $commit installed"
