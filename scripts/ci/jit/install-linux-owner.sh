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
export PATH=/usr/sbin:/usr/bin:/sbin:/bin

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
USERADD=/usr/sbin/useradd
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
  local uid primary_gid all_gids primary_group
  uid="$(id -u "$ACCOUNT")" || die "cannot look up $ACCOUNT"
  [ "$uid" != 0 ] || die "$ACCOUNT must not have UID 0"
  primary_gid="$(id -g "$ACCOUNT")"
  [ "$primary_gid" != 0 ] || die "$ACCOUNT must not have GID 0"
  all_gids="$(id -G "$ACCOUNT")"
  primary_group="$(id -gn "$ACCOUNT")"
  if [ "$primary_group" != "$ACCOUNT" ] || [ "$all_gids" != "$primary_gid" ]; then
    die "$ACCOUNT must belong only to its own unprivileged primary group (got groups: $(id -nG "$ACCOUNT"))"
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
account_owns_or_writes() {
  local target="$1" account_uid owner_uid
  account_uid="$(id -u "$ACCOUNT")"
  owner_uid="$(stat -c '%u' "$target")" || die "cannot stat $target"
  [ "$owner_uid" = "$account_uid" ] && return 0
  if [ -L "$target" ]; then
    owner_uid="$(stat -L -c '%u' "$target")" || die "cannot stat target of $target"
    [ "$owner_uid" = "$account_uid" ] && return 0
  fi
  account_can_write "$target"
}
require_root_path() {
  local target="$1" owner
  owner="$(stat -c '%u:%g' "$target")" || die "cannot stat $target"
  [ "$owner" = "0:0" ] || die "$target is owned by uid:gid $owner, expected 0:0"
  if [ -L "$target" ]; then
    owner="$(stat -L -c '%u:%g' "$target")" || die "cannot stat target of $target"
    [ "$owner" = "0:0" ] || die "$target points to uid:gid $owner, expected 0:0"
  fi
  if account_owns_or_writes "$target"; then
    die "$ACCOUNT can write or owns $target"
  fi
}
require_root_unwritable_entry() {
  local target="$1" kind="$2"
  "$PYTHON" -I -c '
import os, stat, sys
path, kind = sys.argv[1], sys.argv[2]
lst = os.lstat(path)
if stat.S_ISLNK(lst.st_mode):
    sys.exit(f"{path} must not be a symbolic link")
if kind == "dir" and not stat.S_ISDIR(lst.st_mode):
    sys.exit(f"{path} is not a directory")
if kind == "file" and not stat.S_ISREG(lst.st_mode):
    sys.exit(f"{path} is not a regular file")
if lst.st_uid != 0 or lst.st_gid != 0:
    sys.exit(f"{path} is owned by uid:gid {lst.st_uid}:{lst.st_gid}, expected 0:0")
if (lst.st_mode & 0o022) != 0:
    sys.exit(f"{path} has group/world-writable mode {oct(lst.st_mode & 0o777)}")
' "$target" "$kind" || die "unsafe host path: $target"
}
verify_rust_tree() {
  local mode="$1"
  "$PYTHON" -I -c '
import os, stat, sys
root, mode = sys.argv[1], sys.argv[2]
if os.path.islink(root) or not os.path.isdir(root):
    sys.exit(f"{root} is not a real directory")
real_root = os.path.realpath(root)
if real_root != root:
    sys.exit(f"{root} resolves through a symbolic link ({real_root})")
if mode == "strict":
    rustup = os.path.join(root, "cargo", "bin", "rustup")
    if os.path.islink(rustup) or not os.path.isfile(rustup) or not os.access(rustup, os.X_OK):
        sys.exit(f"{rustup} must be a regular executable file")
for cur, dirs, files in os.walk(root, followlinks=False):
    for name in [None, *dirs, *files]:
        p = cur if name is None else os.path.join(cur, name)
        lst = os.lstat(p)
        if lst.st_uid != 0 or lst.st_gid != 0:
            sys.exit(f"{p} is owned by {lst.st_uid}:{lst.st_gid}, expected 0:0")
        if stat.S_ISLNK(lst.st_mode):
            if name in dirs:
                sys.exit(f"{p} is a directory symbolic link")
            raw_target = os.readlink(p)
            if not raw_target or ".." in raw_target.split(os.sep):
                sys.exit(f"{p} link target {raw_target!r} must not contain '..'")
            hop = os.path.normpath(raw_target if os.path.isabs(raw_target) else os.path.join(os.path.dirname(p), raw_target))
            if not hop.startswith(real_root + os.sep):
                sys.exit(f"{p} link target {raw_target} leaves {real_root} ({hop})")
            if not os.path.exists(p) or not os.path.lexists(hop):
                sys.exit(f"{p} is a broken symbolic link ({hop})")
            hst = os.lstat(hop)
            if not stat.S_ISREG(hst.st_mode) or hst.st_uid != 0 or hst.st_gid != 0 or (hst.st_mode & 0o022) != 0:
                sys.exit(f"{p} link target {hop} is not a root:root read-only regular file")
            if os.path.realpath(p) != hop or os.path.realpath(hop) != hop:
                sys.exit(f"{p} resolves differently from {hop} ({os.path.realpath(p)})")
        else:
            if (lst.st_mode & 0o022) != 0:
                sys.exit(f"{p} has group/world-writable mode {oct(lst.st_mode & 0o777)}")
' "$RUST_ROOT" "$mode" || die "unsafe Rust tree under $RUST_ROOT"
}
check_archive_not_world_writable() {
  "$PYTHON" -I -c '
import os, sys
p = sys.argv[1]
while True:
    st = os.lstat(p)
    if (st.st_mode & 0o002) != 0:
        sys.exit(f"{p} is world-writable: build the archive in a folder only you can write, such as your home folder")
    parent = os.path.dirname(p)
    if parent == p:
        break
    p = parent
' "$archive_real" || die "unsafe archive path $archive_real"
}
check_archive_isolation() {
  check_archive_not_world_writable
  local path="$archive_real"
  while :; do
    if account_owns_or_writes "$path"; then
      die "$ACCOUNT can write or owns $path: build the archive in a folder only you can write, such as your home folder"
    fi
    [ "$path" = / ] && break
    path="$(dirname "$path")"
  done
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
if [ "$dry_run" = 0 ]; then
  check_archive_not_world_writable
  if id "$ACCOUNT" >/dev/null 2>&1; then
    check_account_unprivileged
    check_archive_isolation
  fi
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
      libxcb-xkb1 libxkbcommon-x11-0 libxkbcommon0 \
      libgphoto2-dev squashfs-tools libwayland-cursor0 libwayland-egl1 >/dev/null

    for sys_dir in / /usr /usr/local; do
      require_root_unwritable_entry "$sys_dir" dir
    done
    for sys_dir in /opt /usr/local/bin; do
      if [ -e "$sys_dir" ] || [ -L "$sys_dir" ]; then
        require_root_unwritable_entry "$sys_dir" dir
      else
        install -d -o root -g root -m 755 "$sys_dir"
      fi
    done

    if [ -e "$RUST_ROOT" ] || [ -L "$RUST_ROOT" ]; then
      if [ -e "$RUST_ROOT/cargo/bin/rustup" ] || [ -L "$RUST_ROOT/cargo/bin/rustup" ]; then
        verify_rust_tree strict
      else
        verify_rust_tree preexisting
      fi
    else
      install -d -o root -g root -m 755 "$RUST_ROOT"
    fi
    if [ ! -x "$RUST_ROOT/cargo/bin/rustup" ]; then
      rustup_url="https://static.rust-lang.org/rustup/dist/$rust_target/rustup-init"
      curl --proto '=https' --tlsv1.2 --fail --location --silent --show-error --retry 3 "$rustup_url" --output "$stage/rustup-init"
      curl --proto '=https' --tlsv1.2 --fail --location --silent --show-error --retry 3 "$rustup_url.sha256" --output "$stage/rustup-init.sha256"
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

    for uv_bin in /usr/local/bin/uv /usr/local/bin/uvx; do
      if [ -e "$uv_bin" ] || [ -L "$uv_bin" ]; then
        require_root_unwritable_entry "$uv_bin" file
        "$PYTHON" -I -c 'import os, sys
st = os.lstat(sys.argv[1])
if (st.st_mode & 0o111) != 0o111:
    sys.exit(f"{sys.argv[1]} must be world-executable (got {oct(st.st_mode & 0o777)})")
' "$uv_bin" || die "unsafe permissions on $uv_bin"
      fi
    done
    if [ ! -e /usr/local/bin/uv ]; then
      install -d -o root -g root -m 700 "$stage/uv"
      curl --proto '=https' --tlsv1.2 --fail --location --silent --show-error --retry 3 "https://astral.sh/uv/$UV_VERSION/install.sh" \
        | env UV_INSTALL_DIR="$stage/uv" UV_NO_MODIFY_PATH=1 sh
      [ -f "$stage/uv/uv" ] && [ ! -L "$stage/uv/uv" ] || die "uv installer did not produce regular file $stage/uv/uv"
      for uv_name in uv uvx; do
        if [ -e "$stage/uv/$uv_name" ] || [ -L "$stage/uv/$uv_name" ]; then
          [ -f "$stage/uv/$uv_name" ] && [ ! -L "$stage/uv/$uv_name" ] || die "$stage/uv/$uv_name must be a regular file"
          install -o root -g root -m 755 "$stage/uv/$uv_name" "/usr/local/bin/$uv_name.new"
          mv -fT "/usr/local/bin/$uv_name.new" "/usr/local/bin/$uv_name"
        fi
      done
    fi
    say "provisioned /usr/local/bin/uv"

    [ -x "$USERADD" ] || die "$USERADD is missing"
    id "$ACCOUNT" >/dev/null 2>&1 || "$USERADD" --create-home --shell /bin/bash "$ACCOUNT"
    check_account_unprivileged
    check_archive_isolation
    [ ! -L /srv ] || die "/srv is a symbolic link"
    [ -d /srv ] || install -d -o root -g root -m 755 /srv
    require_root_path /srv
    [ ! -L /srv/rawlab-ci ] || die "/srv/rawlab-ci is a symbolic link"
    if [ ! -e /srv/rawlab-ci ]; then
      install -d -o "$ACCOUNT" -g "$ACCOUNT" -m 700 /srv/rawlab-ci
    fi
    [ -d /srv/rawlab-ci ] && [ ! -L /srv/rawlab-ci ] || die "/srv/rawlab-ci is not a regular directory"
    [ "$(stat -c '%U:%G' /srv/rawlab-ci)" = "$ACCOUNT:$ACCOUNT" ] || die "/srv/rawlab-ci must be owned by $ACCOUNT:$ACCOUNT"
    "$RUNUSER" -u "$ACCOUNT" -- "$PYTHON" -I -c '
import os, stat, sys
base = "/srv/rawlab-ci"
st = os.lstat(base)
if not stat.S_ISDIR(st.st_mode):
    sys.exit(f"{base} is not a directory")
os.chmod(base, 0o700)
for sub in ("jit", "work", "cache", "tmp"):
    path = os.path.join(base, sub)
    if os.path.lexists(path):
        pst = os.lstat(path)
        if not stat.S_ISDIR(pst.st_mode):
            sys.exit(f"{path} is a symlink or non-directory")
    else:
        os.mkdir(path, 0o700)
    os.chmod(path, 0o700)
' || die "failed to prepare /srv/rawlab-ci subdirectories as $ACCOUNT"
    say "provisioned $ACCOUNT and /srv/rawlab-ci/{jit,work,cache,tmp}"
  fi
fi

say "== install"
if [ "$dry_run" = 1 ]; then
  say "would create $LIBEXEC (root:root 755)"
else
  for sys_dir in / /usr /usr/local /etc /etc/systemd /etc/systemd/system; do
    require_root_unwritable_entry "$sys_dir" dir
  done
  for opt_dir in /usr/local/libexec "$LIBEXEC" "$SHELL_DIR"; do
    if [ -e "$opt_dir" ] || [ -L "$opt_dir" ]; then
      require_root_unwritable_entry "$opt_dir" dir
    fi
  done
  if [ -e "$UNIT" ] || [ -L "$UNIT" ]; then
    require_root_unwritable_entry "$UNIT" file
  fi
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
for path in / /usr /usr/local /usr/local/libexec "$LIBEXEC" "$LIBEXEC/jit_launcher.py" \
            "$LIBEXEC/runner_job_guard.py" "$LIBEXEC/job-started.sh" "$LIBEXEC/installed-commit" \
            "$SHELL_DIR" "$SHELL_DIR/bash" "$SHELL_DIR/tar" \
            /etc /etc/systemd /etc/systemd/system "$UNIT"; do
  require_root_path "$path"
done
for path in "$LIBEXEC/jit_launcher.py" "$LIBEXEC/runner_job_guard.py" "$LIBEXEC/job-started.sh"; do
  "$RUNUSER" -u "$ACCOUNT" -- test -r "$path" || die "$ACCOUNT cannot read $path"
done
"$PYTHON" -I -c '
import os, sys
libexec, shell_dir = sys.argv[1], sys.argv[2]
want_shell = {"bash", "tar"}
got_shell = set(os.listdir(shell_dir))
if got_shell != want_shell:
    sys.exit(f"unexpected entries in {shell_dir}: extra={sorted(got_shell - want_shell)} missing={sorted(want_shell - got_shell)}")
want_libexec = {"jit_launcher.py", "runner_job_guard.py", "job-started.sh", "installed-commit", "shell"}
got_libexec = set(os.listdir(libexec))
if got_libexec != want_libexec:
    sys.exit(f"unexpected entries in {libexec}: extra={sorted(got_libexec - want_libexec)} missing={sorted(want_libexec - got_libexec)}")
' "$LIBEXEC" "$SHELL_DIR" || die "unexpected files under $LIBEXEC"
for path in /srv /opt /usr/local/bin /usr/local/bin/uv /usr/local/bin/uvx; do
  if [ -e "$path" ] || [ -L "$path" ]; then
    [ ! -L "$path" ] || die "$path must not be a symbolic link"
    require_root_path "$path"
  fi
done
for uv_bin in /usr/local/bin/uv /usr/local/bin/uvx; do
  if [ -e "$uv_bin" ]; then
    "$RUNUSER" -u "$ACCOUNT" -- test -x "$uv_bin" || die "$ACCOUNT cannot execute $uv_bin"
  fi
done
if [ -e "$RUST_ROOT" ] || [ -L "$RUST_ROOT" ]; then
  require_root_path "$RUST_ROOT"
  verify_rust_tree strict
  "$RUNUSER" -u "$ACCOUNT" -- test -x "$RUST_ROOT/cargo/bin/rustup" || die "$ACCOUNT cannot execute $RUST_ROOT/cargo/bin/rustup"
fi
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
