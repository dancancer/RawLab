#!/usr/bin/env python3
"""核对 Analog 引擎产物里的构建标记：官方构建且根公钥与发布配置一致。

TARGET 是文件路径，或 "<zip/apk 路径>!<成员路径>"。
"""
import argparse
import sys
import zipfile

# 与 lutools/include/sony2fuji/ffi/analog_extension.h 的 RAWLAB_ANALOG_BUILD_MARKER_PREFIX 同值，测试会比对。
MARKER_PREFIX = b"RAWLAB-ANALOG-BUILD-V1|"


class MarkerError(Exception):
    pass


def read_marker(data: bytes) -> dict[str, str]:
    first = data.find(MARKER_PREFIX)
    if first < 0:
        raise MarkerError("no Analog build marker")
    if data.find(MARKER_PREFIX, first + 1) >= 0:
        raise MarkerError("multiple Analog build markers")
    end = data.find(b"\0", first)
    if end < 0:
        raise MarkerError("malformed Analog build marker")
    body = data[first + len(MARKER_PREFIX):end].decode("utf-8", errors="replace")
    fields = {}
    for part in body.split("|"):
        key, sep, value = part.partition("=")
        if sep:
            fields[key] = value
    if "official" not in fields or "roots" not in fields:
        raise MarkerError("malformed Analog build marker")
    return fields


def check_marker(fields: dict[str, str], expect: str, roots: str | None) -> None:
    official = fields["official"]
    if expect == "official":
        if roots is None or not roots.strip():
            raise MarkerError("--roots is required with --expect official")
        if official != "1":
            raise MarkerError(f"expected an official build, found official={official}")
        if fields["roots"] != roots:
            raise MarkerError("root keys differ from RAWLAB_ANALOG_ROOT_PUBKEYS")
    elif official != "0":
        raise MarkerError(f"expected a dev build, found official={official}")


def key_ids(roots: str) -> str:
    return ",".join(item.partition(":")[0] for item in roots.split(",") if item)


def load_target(target: str) -> bytes:
    archive, sep, member = target.partition("!")
    if not sep:
        with open(target, "rb") as handle:
            return handle.read()
    with zipfile.ZipFile(archive) as bundle:
        try:
            return bundle.read(member)
        except KeyError:
            raise MarkerError(f"missing {member} in {archive}") from None


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--expect", required=True, choices=("official", "dev"))
    parser.add_argument("--roots")
    parser.add_argument("targets", nargs="+", metavar="TARGET")
    args = parser.parse_args(argv)
    if args.expect == "official" and (args.roots is None or not args.roots.strip()):
        print("FAIL: --roots is required with --expect official", file=sys.stderr)
        return 1
    for target in args.targets:
        try:
            fields = read_marker(load_target(target))
            check_marker(fields, args.expect, args.roots)
        except (MarkerError, OSError, zipfile.BadZipFile) as error:
            print(f"FAIL {target}: {error}", file=sys.stderr)
            return 1
        print(f"PASS {target}: official={fields['official']} roots={key_ids(fields['roots'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
