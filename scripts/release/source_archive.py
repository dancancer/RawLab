#!/usr/bin/env python3
"""Write RawLab-<version>-source.tar.gz: the checked-out commit and the source of the libraries in the packages.

Usage: source_archive.py <out-dir>, in the checkout of the release tag. GitHub's automatic source archives and a plain
`git archive` hold only the project itself. Downloads are kept in the shared cache that the macOS build uses.
"""

from __future__ import annotations

import argparse
import gzip
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "RawLabLinux/Packaging"), str(ROOT / "lutools/cmake")]
from collect_sources import digest, fetch  # noqa: E402
from hdr_sources import shared_cache  # noqa: E402

FOLDER = "dependency-sources"


class Pin(NamedTuple):
    url: str
    sha256: str


# File name -> pin, for the archives that CMake and shell scripts name themselves. The other pins are in JSON files.
# test_source_archive.py fails when a build script pins an archive that is not listed.
SCRIPT_PINS = {
    "opencv-4.12.0.tar.gz": Pin(
        "https://github.com/opencv/opencv/archive/refs/tags/4.12.0.tar.gz",
        "44c106d5bb47efec04e531fd93008b3fcd1d27138985c5baf4eafac0e1ec9e9d"),
    "opencv_contrib-4.12.0.tar.gz": Pin(
        "https://github.com/opencv/opencv_contrib/archive/refs/tags/4.12.0.tar.gz",
        "4197722b4c5ed42b476d42e29beb29a52b6b25c34ec7b4d589c3ae5145fee98e"),
    "wavelib-7f61bf592f3c470b2a7d8199431fde821d7253ac.tar.gz": Pin(
        "https://github.com/rafat/wavelib/archive/7f61bf592f3c470b2a7d8199431fde821d7253ac.tar.gz",
        "62247c314bc98d395b0558882b37254b653753f0e1635cd5bd9807b27c79f96e"),
    "libspng-0.7.4.tar.gz": Pin(
        "https://github.com/randy408/libspng/archive/refs/tags/v0.7.4.tar.gz",
        "47ec02be6c0a6323044600a9221b049f63e1953faf816903e7383d4dc4234487"),
    "tiff-4.7.1.tar.gz": Pin(
        "https://download.osgeo.org/libtiff/tiff-4.7.1.tar.gz",
        "f698d94f3103da8ca7438d84e0344e453fe0ba3b7486e04c5bf7a9a3fabe9b69"),
    # macOS only.
    "lcms2.17.tar.gz": Pin(
        "https://github.com/mm2/Little-CMS/archive/refs/tags/lcms2.17.tar.gz",
        "6e6f6411db50e85ae8ff7777f01b2da0614aac13b7b9fcbea66dc56a1bc71418"),
    "openmp-21.1.8.src.tar.xz": Pin(
        "https://github.com/llvm/llvm-project/releases/download/llvmorg-21.1.8/openmp-21.1.8.src.tar.xz",
        "856b023748b41ac7b2c83fd8e9f765ff48a4df2fe6777d2811ef7c7ed8f2f977"),
    "cmake-21.1.8.src.tar.xz": Pin(
        "https://github.com/llvm/llvm-project/releases/download/llvmorg-21.1.8/cmake-21.1.8.src.tar.xz",
        "85735f20fd8c81ecb0a09abb0c267018475420e93b65050cc5b7634eab744de9"),
    # Windows only. The lens libraries use the release archive of the same version, which has other bytes.
    "zlib-v1.3.1.tar.gz": Pin(
        "https://github.com/madler/zlib/archive/refs/tags/v1.3.1.tar.gz",
        "17e88863f3600672ab49182f217281b6fc4d3c762bde361935e436a95214d05c"),
    # Linux AppImage 在 Ubuntu 22.04 隔离打包环境中从固定上游源码编译。
    "libgphoto2-2.5.31.tar.xz": Pin(
        "https://github.com/gphoto/libgphoto2/releases/download/v2.5.31/libgphoto2-2.5.31.tar.xz",
        "8fc7bf40f979459509b87dd4ff1aae9b6c1c2b4724d37db576081eec15406ace"),
}
# About 100 files in its XMP folder, which we do not compile, say that passing them on is strictly forbidden. The README names
# Adobe's own download instead.
DNG_SDK = Pin("https://download.adobe.com/pub/adobe/dng/dng_sdk_1_7_1_2724_20260908.zip",
              "740fbe95c69e09e9cd17654a5e4fef2d7021254b06fd2b8c5557b79a1496b50c")


def binary_pins() -> dict[str, Pin]:
    """The GPL, LGPL and MPL sources of programs that we do not build from the archives in pins(), in a folder for each."""
    groups = json.loads((ROOT / "scripts/release/binary-sources.json").read_text())
    return {f"{folder}/{url.rsplit('/', 1)[1]}": Pin(url, sha256)
            for folder, group in groups.items() for url, sha256 in group["sources"].items()}


def pins() -> dict[str, Pin]:
    """Every archive that a build script downloads and compiles, under the name that the script gives it."""
    libraw = json.loads((ROOT / "lutools/cmake/libraw/manifest.json").read_text())
    lens = json.loads((ROOT / "lutools/cmake/lens-dependencies.json").read_text())
    codecs = json.loads((ROOT / "lutools/cmake/hdr-codec-dependencies.json").read_text())
    names = {"libultrahdr": "libultrahdr-v{version}.tar.gz", "libjpeg_turbo": "libjpeg-turbo-{version}.tar.gz"}
    found = dict(SCRIPT_PINS)
    found |= {part["archive"]: Pin(part["url"], part["sha256"]) for part in (libraw["libraw"], libraw["libraw_cmake"])}
    # "tools" holds Meson and Ninja, which only run during the build.
    found |= {part["file"]: Pin(part["url"], part["sha256"]) for name, part in lens.items() if name != "tools"}
    found |= {part.get("archive") or names[name].format(**part): Pin(part["url"], part["sha256"])
              for name, part in codecs.items() if isinstance(part, dict)}
    return dict(sorted(found.items()))


def readme(version: str, archives: dict[str, Pin]) -> str:
    rows = "\n".join(f"| `{name}` | `{pin.sha256}` | {pin.url} |" for name, pin in archives.items())
    groups = json.loads((ROOT / "scripts/release/binary-sources.json").read_text())
    binaries = "\n".join(f"- `{folder}`: {group['binary']}." for folder, group in groups.items())
    return f"""# Source code of the libraries in RawLab {version}

These are the unchanged source archives of the libraries that RawLab's build scripts compile. They are for all platforms
together; no platform uses every one. The build scripts download the same files and check the same SHA-256. RawLab's
changes to them, such as `lutools/cmake/patch-libraw.cmake`, and the build scripts are in the project folders next to
this one. The licence texts are in each archive; `cmake-21.1.8.src.tar.xz` has the licence of
`openmp-21.1.8.src.tar.xz`.

Some packages also contain larger programs, mostly ready-made ones. The source of their GPL, LGPL and MPL parts is in a
folder for each:

{binaries}

Not in this folder:

- The Adobe DNG SDK. Some of its files do not allow passing them on. Get it from Adobe:
  {DNG_SDK.url}
  SHA-256 `{DNG_SDK.sha256}`
- Libraries whose source is part of the project, in `lutools/third_party` and `lutools/x3f-bridge/vendor`.
- Packages under permissive licences that the build tools fetch in fixed versions: Rust crates
  (`lutools/x3f-bridge/Cargo.lock`), Swift packages (`Package.resolved`), Gradle and NuGet packages.
- The other parts of these programs, and the ready-made parts that are not open source. The third-party notices of each
  platform name them and link to the source where it is public.
- The LGPL, GPL and MPL parts that only the Linux AppImage contains, such as Qt. They are in
  `RawLab-Linux-{version}-third-party-sources.tar`, on the same release page.

| File | SHA-256 | From |
| --- | --- | --- |
{rows}
"""


def git(*args: str, **options) -> str:
    return subprocess.run(["git", "-C", str(ROOT), *args], check=True, text=True, stdout=subprocess.PIPE,
                          **options).stdout.strip()


def write_archive(out: Path, version: str, files: dict[str, Path]) -> None:
    """The bytes depend only on the commit and the files: fixed order, owner and times, and no gzip time stamp."""
    top = f"RawLab-{version}"
    with tempfile.TemporaryDirectory(dir=out.parent) as work:
        tar_file = Path(work, "source.tar")
        git("archive", "--format=tar", f"--prefix={top}/", f"--output={tar_file}", "HEAD")
        with tarfile.open(tar_file, "a") as tar:
            for name, path in files.items():
                entry = tarfile.TarInfo(f"{top}/{FOLDER}/{name}")
                entry.size, entry.mtime = path.stat().st_size, int(git("log", "-1", "--format=%ct"))
                with path.open("rb") as content:
                    tar.addfile(entry, content)
        partial = Path(work, out.name)
        with tar_file.open("rb") as source, partial.open("wb") as raw, \
                gzip.GzipFile("", "wb", compresslevel=6, fileobj=raw, mtime=0) as target:
            shutil.copyfileobj(source, target, 1 << 20)
        partial.replace(out)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    if git("status", "--porcelain", "--untracked-files=no"):
        sys.exit("this checkout has changed files; the archive would not match the commit")

    version = json.loads((ROOT / "Shared/version.json").read_text())["version"]
    cache = shared_cache()
    archives = pins() | binary_pins()
    files = {name: fetch(pin.url, pin.sha256, [cache / "macos-sources", cache / "hdr-codecs", cache], name)
             for name, pin in archives.items()}
    args.out.mkdir(parents=True, exist_ok=True)
    out = args.out.resolve() / f"RawLab-{version}-source.tar.gz"
    with tempfile.TemporaryDirectory() as work:
        notes = Path(work, "README.md")
        notes.write_text(readme(version, archives), encoding="utf-8")
        write_archive(out, version, {"README.md": notes, **files})
    print(f"{git('rev-parse', 'HEAD')} and {len(files)} dependency archives, "
          f"{sum(path.stat().st_size for path in files.values()) / 1e6:.1f} MB")
    print(f"{digest(out)}  {out.name}  {out.stat().st_size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
